#pragma once
// ============================================================================
//  Pure Zero-<windows.h> GPU-Timestamp Dynamic Resolution Controller
//  - Driven strictly by hardware GPU frame duration (`sMhRender + 0x1F518`)
//  - Immune to CPU bottlenecks & FPS-cap sleep idle time
//  - Hysteresis + 6-frame query-ring settling cooldown eliminates oscillation
// ============================================================================
#include "dynres_config.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace dynres {

inline float ClampFloat(float v, float lo, float hi) noexcept {
    if (!std::isfinite(v)) return lo;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

inline float Median3(float a, float b, float c) noexcept {
    if (a > b) std::swap(a, b);
    if (b > c) std::swap(b, c);
    if (a > b) std::swap(a, b);
    return b;
}

inline float MedianUpTo5(const float* v, std::uint32_t count) noexcept {
    if (!v || count == 0U) return 0.0f;
    if (count == 1U) return v[0];
    if (count == 2U) return std::min(v[0], v[1]);
    if (count == 3U) return Median3(v[0], v[1], v[2]);
    const std::uint32_t n = (count > 5U) ? 5U : count;
    float tmp[5]{};
    for (std::uint32_t i = 0U; i < n; ++i) {
        tmp[i] = v[i];
    }
    for (std::uint32_t i = 1U; i < n; ++i) {
        const float key = tmp[i];
        std::uint32_t j = i;
        while (j > 0U && tmp[j - 1U] > key) {
            tmp[j] = tmp[j - 1U];
            --j;
        }
        tmp[j] = key;
    }
    return tmp[(n - 1U) / 2U];
}

inline float ResolveTargetFps(float configuredTargetFps, float engineFpsCap) noexcept {
    if (std::isfinite(configuredTargetFps) && configuredTargetFps >= 30.0f) {
        return ClampFloat(configuredTargetFps, 30.0f, 240.0f);
    }
    if (std::isfinite(engineFpsCap) && engineFpsCap >= 30.0f && engineFpsCap <= 240.0f) {
        return engineFpsCap;
    }
    return 0.0f;
}

inline float QuantizeScale16px(float         desiredScale,
                               std::uint32_t viewportWidth,
                               float         baseImageScale) noexcept {
    if (viewportWidth < 16U) return 1.0f;
    const float safeBase = (std::isfinite(baseImageScale) && baseImageScale >= 0.5f && baseImageScale <= 2.0f)
        ? baseImageScale
        : 1.0f;
    const float floorScale = std::min(1.0f, 0.5f / safeBase);
    const float clamped = ClampFloat(desiredScale, floorScale, 1.0f);
    const auto rawPx = static_cast<std::uint32_t>(static_cast<float>(viewportWidth) * clamped);
    const std::uint32_t alignedPx = rawPx & ~15U;
    if (alignedPx < 16U) return floorScale;
    return static_cast<float>(alignedPx) / static_cast<float>(viewportWidth);
}

inline void ComputeScaledRenderDimensions(std::uint32_t  viewportWidth,
                                          std::uint32_t  viewportHeight,
                                          float          contentScale,
                                          float          baseImageScale,
                                          std::uint32_t& outScaledW,
                                          std::uint32_t& outScaledH) noexcept {
    if (viewportWidth == 0U || viewportHeight == 0U) {
        outScaledW = viewportWidth;
        outScaledH = viewportHeight;
        return;
    }
    const float safeContent = (std::isfinite(contentScale) && contentScale >= 0.45f && contentScale <= 1.0f)
        ? contentScale
        : 1.0f;
    const float safeBase = (std::isfinite(baseImageScale) && baseImageScale >= 0.5f && baseImageScale <= 2.0f)
        ? baseImageScale
        : 1.0f;
    if (std::fabs(safeBase - 1.0f) <= 1e-4f) {
        outScaledW = (viewportWidth >= 16U)
            ? (static_cast<std::uint32_t>(static_cast<float>(viewportWidth) * safeContent + 0.5f) & ~15U)
            : viewportWidth;
        outScaledH = static_cast<std::uint32_t>(static_cast<float>(viewportHeight) * safeContent + 0.5f);
        return;
    }
    // Matches `cScene::setContentScale @ 0x14255D700` + `cDraw::drawScene @ 0x1423C38A8..FA` (`cvttss2si`).
    const float actualScale = ClampFloat(safeContent * safeBase, 0.50f, 1.00f);
    outScaledW = static_cast<std::uint32_t>(static_cast<float>(viewportWidth) * actualScale);
    outScaledH = static_cast<std::uint32_t>(static_cast<float>(viewportHeight) * actualScale);
}

struct UpscaleCopyState {
    bool  hasPostTarget          = false; // cScene + 0x420 != nullptr
    bool  temporalUpsampleActive = false; // (cScene->0x58 & 0x800000) != 0
    bool  sceneHasUpscaleOut     = false; // cScene->0x6A8 != 0 && cScene->0x6A0 != nullptr
    bool  useCas                 = false; // sMhRender->0xBC != 0
    bool  dlssOuterActive        = false; // sMhRender->0xA6 != 0 && (sMhRender->0xB4 & 2) != 0 && d3d->0x42718 != 0
    bool  dlssHandleValid        = false; // d3d->0x42700 != nullptr
    float renderBaseScale        = 1.0f;  // sMhRender->0x204
    float sceneContentScale      = 1.0f;  // cScene->0x6B0
};

// Exact iff predicate for `cDraw::drawScene @ 0x1423C69E4..0x1423C782E` producing full-resolution
// `UpscaleOut` (`*(cScene + 0x6A0)`) via FidelityFX CAS (`0x1423C2620`) or DLSS (`0x1423C780C`)
// while `cScene->mContentScale (+0x6B0) != 1.0f`.
// Without normalizing `[cScene + 0x6B0]` to `1.0f` during `cDraw::drawScene` (leaving `[cScene + 0x6B8]`
// untouched so 3D/post passes and CAS/DLSS still render & upscale from the exact dynamic sub-rect),
// `0x1423C7946` & `0x1423C7A49` fall through to `System_Copy` with `UV = [0..S, 0..S]`, cropping the
// already-upscaled `UpscaleOut` a second time and pushing the rendered scene offscreen.
inline bool ShouldNormalizeSceneScaleForUpscaleOut(const UpscaleCopyState& st) noexcept {
    if (!st.hasPostTarget || st.temporalUpsampleActive || !st.sceneHasUpscaleOut) {
        return false;
    }
    if (!std::isfinite(st.sceneContentScale) || st.sceneContentScale == 1.0f) {
        return false;
    }
    if (st.dlssOuterActive) {
        // When dlssOuterActive holds, 0x1423C76C9..0x1423C76F1 either runs DLSS into UpscaleOut
        // or jumps directly to 0x1423C7831 (skipping CAS at 0x1423C7816).
        return st.dlssHandleValid && std::isfinite(st.renderBaseScale) && (st.renderBaseScale != 1.0f);
    }
    return st.useCas;
}

struct FreshTimestampSlot {
    std::uint64_t beginTs = 0ULL;
    std::uint64_t endTs   = 0ULL;
    bool          valid   = false;
};

struct FreshTimestampResult {
    bool          found     = false;
    float         gpuMs     = 0.0f;
    std::uint64_t endTs     = 0ULL;
    std::uint32_t lagFrames = 6U;
};

inline FreshTimestampResult SelectFreshestD3D12Timestamp(const FreshTimestampSlot slots[6],
                                                         std::uint64_t            refBeginTs,
                                                         std::uint64_t            gpuFreq) noexcept {
    FreshTimestampResult res{};
    if (!slots || refBeginTs == 0ULL || gpuFreq == 0ULL) {
        return res;
    }

    std::uint32_t newerCount = 0U;
    std::uint64_t bestEndTs  = 0ULL;
    float         bestDurMs  = 0.0f;

    for (std::size_t i = 0U; i < 6U; ++i) {
        const auto& sl = slots[i];
        if (!sl.valid || sl.beginTs <= refBeginTs || sl.endTs <= sl.beginTs) {
            continue;
        }
        const double durMs =
            static_cast<double>(sl.endTs - sl.beginTs) * 1000.0 / static_cast<double>(gpuFreq);
        if (!std::isfinite(durMs) || durMs <= 0.1 || durMs > 100.0) {
            continue;
        }
        ++newerCount;
        if (sl.endTs >= bestEndTs) {
            bestEndTs = sl.endTs;
            bestDurMs = static_cast<float>(durMs);
        }
    }

    if (newerCount > 0U) {
        res.found     = true;
        res.gpuMs     = bestDurMs;
        res.endTs     = bestEndTs;
        res.lagFrames = (newerCount >= 5U) ? 1U : (6U - newerCount);
    }
    return res;
}

enum class GameMenuDynResState : std::uint8_t {
    Off                  = 0,
    PrioritizeResolution = 1,
    PrioritizeFramerate  = 2
};

inline const char* GameMenuStateTag(GameMenuDynResState s) noexcept {
    switch (s) {
        case GameMenuDynResState::PrioritizeResolution: return "var_res";
        case GameMenuDynResState::PrioritizeFramerate:  return "var_fps";
        case GameMenuDynResState::Off:
        default:                                        return "off";
    }
}

inline GameMenuDynResState ClassifyGameMenuDynRes(bool  dynResActive,
                                                  float curUp,
                                                  float curDown,
                                                  float curRatio,
                                                  float resUp,
                                                  float resDown,
                                                  float resRatio,
                                                  float fpsUp,
                                                  float fpsDown,
                                                  float fpsRatio) noexcept {
    if (!dynResActive) {
        return GameMenuDynResState::Off;
    }
    auto nearTriple = [](float a0, float a1, float a2,
                         float b0, float b1, float b2) noexcept -> bool {
        return std::isfinite(a0) && std::isfinite(a1) && std::isfinite(a2) &&
               std::fabs(a0 - b0) < 1e-4f &&
               std::fabs(a1 - b1) < 1e-4f &&
               std::fabs(a2 - b2) < 1e-4f;
    };
    const bool matchesRes = nearTriple(curUp, curDown, curRatio, resUp, resDown, resRatio);
    const bool matchesFps = nearTriple(curUp, curDown, curRatio, fpsUp, fpsDown, fpsRatio);
    if (matchesRes && !matchesFps) {
        return GameMenuDynResState::PrioritizeResolution;
    }
    return GameMenuDynResState::PrioritizeFramerate;
}

inline Config ResolveMenuProfile(const Config&       base,
                                 GameMenuDynResState menuState,
                                 bool&               outControllerActive) noexcept {
    if (!base.enabled) {
        outControllerActive = false;
        return base;
    }
    if (base.mode != DynResMode::Menu) {
        outControllerActive = true;
        return base;
    }
    if (menuState == GameMenuDynResState::Off) {
        outControllerActive = false;
        return base;
    }

    outControllerActive = true;
    Config eff = base;
    eff.mode = DynResMode::Dynamic;
    if (menuState == GameMenuDynResState::PrioritizeResolution) {
        eff.minScale            = ClampFloat(base.minScaleResolution, 0.50f, base.maxScale);
        eff.dropThresholdPct    = ClampFloat(base.dropThresholdPct + 3.0f, 70.0f, 98.0f);
        eff.recoverThresholdPct = ClampFloat(base.recoverThresholdPct + 4.0f, 50.0f, eff.dropThresholdPct - 4.0f);
        eff.severeThresholdPct  = ClampFloat(base.severeThresholdPct + 5.0f, eff.dropThresholdPct + 5.0f, 200.0f);
        eff.maxDropStep         = ClampFloat(base.maxDropStep * 0.75f, 0.02f, 0.25f);
        eff.severeMaxDropStep   = ClampFloat(base.severeMaxDropStep * 0.75f, eff.maxDropStep, 0.35f);
    }
    return eff;
}

struct DynResTelemetry {
    std::uint64_t frames            = 0ULL;
    std::uint64_t validGpuSamples   = 0ULL;
    std::uint64_t invalidGpuSamples = 0ULL;
    std::uint64_t scaleDrops        = 0ULL;
    std::uint64_t severeDrops       = 0ULL;
    std::uint64_t scaleRecovers     = 0ULL;
    std::uint64_t lagSamples        = 0ULL;
    std::uint64_t sumLagFrames      = 0ULL;
    double        sumGpuMs          = 0.0;
    float         maxGpuMs          = 0.0f;
    float         minScaleSeen      = 1.0f;
    float         lastGpuMs         = 0.0f;
    float         lastEmaGpuMs      = 0.0f;
    float         lastAppliedScale  = 1.0f;
};

class DynResController {
public:
    struct StepInput {
        float               gpuMs             = 0.0f;
        bool                queryInvalid      = false;
        float               engineFpsCap      = 0.0f;
        float               baseImageScale    = 1.0f;
        std::uint32_t       gpuLagFrames      = 6U;
        bool                isDuplicateSample = false;
        GameMenuDynResState menuState         = GameMenuDynResState::Off;
        bool                enableSpikeFilter = false; // 5-sample median filter for DX11 engine-ring timestamps
    };

    struct StepOutput {
        float desiredScale       = 1.0f;
        bool  shouldApply        = false;
        bool  controllerActive   = false;
        bool  waitingForFpsCap   = false;
        float effectiveTargetFps = 0.0f;
    };

    void Reset() noexcept {
        currentScale_         = 1.0f;
        emaGpuMs_             = 0.0f;
        hasEma_               = false;
        wasEnabled_           = false;
        wasMenuDriven_        = false;
        lastActionWasDrop_    = false;
        warmupFrames_         = 8U;
        cooldownFrames_       = 0U;
        overBudgetStreak_     = 0U;
        underBudgetStreak_    = 0U;
        deadbandSafeStreak_   = 0U;
        probeBackoff_         = 1U;
        probeCeilingScale_    = 2.0f;
        lastRecoveryWasProbe_ = false;
        for (float& s : spikeWindow_) s = 0.0f;
        spikeWindowCount_     = 0U;
        spikeWindowCursor_    = 0U;
        tele_                 = DynResTelemetry{};
    }

    StepOutput Update(const StepInput& in, const Config& cfg) noexcept {
        bool active = false;
        Config effCfg = ResolveMenuProfile(cfg, in.menuState, active);
        const float targetFps = ResolveTargetFps(effCfg.targetFps, in.engineFpsCap);
        const bool unlimitedStandby =
            (active && effCfg.mode == DynResMode::Dynamic && targetFps < 30.0f);
        if (unlimitedStandby) {
            active = false;
        }
        effCfg.enabled = active;

        StepOutput out{};
        out.controllerActive   = active;
        out.waitingForFpsCap   = unlimitedStandby;
        out.effectiveTargetFps = targetFps;
        ++tele_.frames;

        const std::uint32_t effLag = (in.gpuLagFrames >= 1U && in.gpuLagFrames <= 6U)
            ? in.gpuLagFrames
            : 6U;
        bool  validGpu    = false;
        float sampleGpuMs = 0.0f;
        if (!in.isDuplicateSample) {
            validGpu = !in.queryInvalid && std::isfinite(in.gpuMs) &&
                       in.gpuMs > 0.1f && in.gpuMs <= 100.0f;
            if (validGpu) {
                spikeWindow_[spikeWindowCursor_] = in.gpuMs;
                spikeWindowCursor_ = (spikeWindowCursor_ + 1U) % 5U;
                if (spikeWindowCount_ < 5U) {
                    ++spikeWindowCount_;
                }
                if (in.enableSpikeFilter) {
                    sampleGpuMs = MedianUpTo5(spikeWindow_, spikeWindowCount_);
                } else {
                    sampleGpuMs = in.gpuMs;
                }

                ++tele_.validGpuSamples;
                ++tele_.lagSamples;
                tele_.sumLagFrames += effLag;
                tele_.sumGpuMs += static_cast<double>(sampleGpuMs);
                if (sampleGpuMs > tele_.maxGpuMs) tele_.maxGpuMs = sampleGpuMs;
                tele_.lastGpuMs = sampleGpuMs;
                if (!hasEma_) {
                    emaGpuMs_ = sampleGpuMs;
                    hasEma_   = true;
                } else if (in.enableSpikeFilter && spikeWindowCount_ <= 3U && sampleGpuMs < emaGpuMs_) {
                    emaGpuMs_ = sampleGpuMs;
                } else {
                    const float alpha = (sampleGpuMs > emaGpuMs_) ? 0.45f : 0.30f;
                    emaGpuMs_ += alpha * (sampleGpuMs - emaGpuMs_);
                }
                tele_.lastEmaGpuMs = emaGpuMs_;
            } else {
                ++tele_.invalidGpuSamples;
            }
        }

        if (!effCfg.enabled) {
            const bool menuDrivenOff = (!unlimitedStandby && cfg.enabled && cfg.mode == DynResMode::Menu &&
                                        wasMenuDriven_ && in.menuState == GameMenuDynResState::Off);
            const bool needRestore   = (wasEnabled_ && currentScale_ < 0.9999f && !menuDrivenOff);
            currentScale_      = 1.0f;
            wasEnabled_        = false;
            wasMenuDriven_     = false;
            lastActionWasDrop_ = false;
            warmupFrames_         = 8U;
            cooldownFrames_       = 0U;
            overBudgetStreak_     = 0U;
            underBudgetStreak_    = 0U;
            deadbandSafeStreak_   = 0U;
            probeBackoff_         = 1U;
            probeCeilingScale_    = 2.0f;
            lastRecoveryWasProbe_ = false;
            tele_.lastAppliedScale = 1.0f;
            out.desiredScale   = 1.0f;
            out.shouldApply    = needRestore;
            return out;
        }
        wasEnabled_    = true;
        wasMenuDriven_ = (cfg.mode == DynResMode::Menu);

        const float safeBase = (std::isfinite(in.baseImageScale) && in.baseImageScale >= 0.5f && in.baseImageScale <= 2.0f)
            ? in.baseImageScale
            : 1.0f;
        const float floorBase = std::min(1.0f, 0.5f / safeBase);
        const float effMin    = std::max(floorBase, ClampFloat(effCfg.minScale, 0.50f, 1.00f));
        const float effMax    = std::max(effMin, ClampFloat(effCfg.maxScale, 0.50f, 1.00f));

        if (effCfg.mode != DynResMode::Dynamic) {
            float targetFixed = effCfg.fixedScale;
            if (effCfg.mode == DynResMode::Fixed85) targetFixed = 0.85f;
            else if (effCfg.mode == DynResMode::Fixed75) targetFixed = 0.75f;
            const float clamped = ClampFloat(targetFixed, effMin, effMax);
            const bool changed  = std::fabs(clamped - currentScale_) > 0.002f;
            currentScale_         = clamped;
            lastActionWasDrop_    = false;
            deadbandSafeStreak_   = 0U;
            probeBackoff_         = 1U;
            probeCeilingScale_    = 2.0f;
            lastRecoveryWasProbe_ = false;
            RecordAppliedScale();
            out.desiredScale = currentScale_;
            out.shouldApply  = changed;
            return out;
        }

        bool changed = false;
        const float clampedCur = ClampFloat(currentScale_, effMin, effMax);
        if (std::fabs(clampedCur - currentScale_) > 0.001f) {
            currentScale_ = clampedCur;
            changed = true;
        }
        if (effMax - currentScale_ > 0.0f && effMax - currentScale_ < 0.0005f) {
            currentScale_ = effMax;
            changed = true;
        }

        if (in.isDuplicateSample) {
            RecordAppliedScale();
            out.desiredScale = currentScale_;
            out.shouldApply  = changed;
            return out;
        }

        if (!validGpu || warmupFrames_ > 0U) {
            if (validGpu && warmupFrames_ > 0U) --warmupFrames_;
            RecordAppliedScale();
            out.desiredScale = currentScale_;
            out.shouldApply  = changed;
            return out;
        }

        if (cooldownFrames_ > 0U) {
            --cooldownFrames_;
            RecordAppliedScale();
            out.desiredScale = currentScale_;
            out.shouldApply  = changed;
            return out;
        }

        const float budgetMs      = 1000.0f / out.effectiveTargetFps;
        const float dropHighMs    = budgetMs * (effCfg.dropThresholdPct * 0.01f);
        const float severeDropMs  = budgetMs * (effCfg.severeThresholdPct * 0.01f);
        const float recoverLowMs  = budgetMs * (effCfg.recoverThresholdPct * 0.01f);
        const float probeCapMs    = budgetMs * (0.5f * (effCfg.recoverThresholdPct + effCfg.dropThresholdPct) * 0.01f);
        const float targetMidMs   = budgetMs * 0.84f;
        const std::uint32_t settleFrames =
            std::min(effCfg.dropCooldownFrames, std::max(2U, effLag + 1U));

        const bool isSevere   = (sampleGpuMs >= severeDropMs);
        const bool isMildOver = (emaGpuMs_ > dropHighMs && sampleGpuMs > dropHighMs);

        if (isSevere || isMildOver) {
            underBudgetStreak_  = 0U;
            deadbandSafeStreak_ = 0U;
            ++overBudgetStreak_;
            const std::uint32_t neededConfirm =
                (isSevere || lastActionWasDrop_) ? 1U : effCfg.dropConfirmFrames;
            if (overBudgetStreak_ >= neededConfirm && currentScale_ > effMin + 0.0005f) {
                if (isSevere && sampleGpuMs > emaGpuMs_) {
                    emaGpuMs_ = sampleGpuMs;
                    tele_.lastEmaGpuMs = emaGpuMs_;
                }
                const float prevScale    = currentScale_;
                const float effectiveGpu = isSevere ? std::max(emaGpuMs_, sampleGpuMs) : emaGpuMs_;
                const float maxStep      = isSevere ? effCfg.severeMaxDropStep : effCfg.maxDropStep;
                const float ratio        = std::sqrt(targetMidMs / effectiveGpu);
                const float desired      = currentScale_ * ratio;
                const float rawStep      = currentScale_ - desired;
                const float step         = ClampFloat(rawStep, 0.02f, maxStep);
                currentScale_            = std::max(effMin, currentScale_ - step);
                if (lastRecoveryWasProbe_ || prevScale >= probeCeilingScale_ - 0.005f) {
                    probeCeilingScale_ = std::min(probeCeilingScale_, prevScale);
                    probeBackoff_      = std::min(8U, probeBackoff_ * 2U);
                }
                lastRecoveryWasProbe_    = false;
                overBudgetStreak_        = 0U;
                cooldownFrames_          = settleFrames;
                lastActionWasDrop_       = true;
                ++tele_.scaleDrops;
                if (isSevere) {
                    ++tele_.severeDrops;
                }
                changed = true;
            }
        } else if (emaGpuMs_ < recoverLowMs && sampleGpuMs < recoverLowMs) {
            overBudgetStreak_     = 0U;
            deadbandSafeStreak_   = 0U;
            probeBackoff_         = 1U;
            probeCeilingScale_    = 2.0f;
            lastRecoveryWasProbe_ = false;
            ++underBudgetStreak_;
            if (underBudgetStreak_ >= effCfg.recoverCooldownFrames && currentScale_ < effMax - 0.00001f) {
                currentScale_ = std::min(effMax, currentScale_ + effCfg.recoverStep);
                if (effMax - currentScale_ <= 0.006f) {
                    currentScale_ = effMax;
                }
                underBudgetStreak_ = 0U;
                cooldownFrames_    = settleFrames;
                lastActionWasDrop_ = false;
                ++tele_.scaleRecovers;
                changed = true;
            }
        } else if (emaGpuMs_ < probeCapMs && sampleGpuMs < probeCapMs) {
            // Lower half of the deadband ([recoverLowMs, midpoint]):
            // Modern GPUs dynamically downclock under an FPS cap when scale < 1.0, parking GPU
            // frame time around 76-82% of budget even though native 1.000 runs at the same ms.
            // Gently decay fast-recovery streak and slowly probe upward with exponential ceiling
            // backoff if a probe ever hits a real GPU limit.
            overBudgetStreak_  = 0U;
            lastActionWasDrop_ = false;
            if (underBudgetStreak_ > 0U) {
                --underBudgetStreak_;
            }
            if (currentScale_ < effMax - 0.00001f) {
                ++deadbandSafeStreak_;
                if (lastRecoveryWasProbe_ && deadbandSafeStreak_ >= 45U &&
                    currentScale_ >= probeCeilingScale_ - 0.005f) {
                    probeBackoff_         = 1U;
                    probeCeilingScale_    = 2.0f;
                    lastRecoveryWasProbe_ = false;
                }
                const std::uint32_t baseProbeFrames = std::max(effCfg.recoverCooldownFrames * 3U, 72U);
                const std::uint32_t effBackoff =
                    (currentScale_ + effCfg.recoverStep + 0.005f >= probeCeilingScale_) ? probeBackoff_ : 1U;
                if (deadbandSafeStreak_ >= baseProbeFrames * effBackoff) {
                    currentScale_ = std::min(effMax, currentScale_ + effCfg.recoverStep);
                    if (effMax - currentScale_ <= 0.006f) {
                        currentScale_ = effMax;
                    }
                    underBudgetStreak_  = 0U;
                    deadbandSafeStreak_ = 0U;
                    cooldownFrames_     = settleFrames;
                    const bool reachedMax = (currentScale_ >= effMax - 0.00001f);
                    lastRecoveryWasProbe_ = !reachedMax;
                    if (reachedMax) {
                        probeBackoff_      = 1U;
                        probeCeilingScale_ = 2.0f;
                    }
                    ++tele_.scaleRecovers;
                    changed = true;
                }
            } else {
                deadbandSafeStreak_   = 0U;
                probeBackoff_         = 1U;
                probeCeilingScale_    = 2.0f;
                lastRecoveryWasProbe_ = false;
            }
        } else {
            overBudgetStreak_   = 0U;
            underBudgetStreak_  = 0U;
            deadbandSafeStreak_ = 0U;
            lastActionWasDrop_  = false;
        }

        RecordAppliedScale();
        out.desiredScale = currentScale_;
        out.shouldApply  = changed;
        return out;
    }

    DynResTelemetry ConsumeTelemetry() noexcept {
        const DynResTelemetry snap = tele_;
        tele_.frames            = 0ULL;
        tele_.validGpuSamples   = 0ULL;
        tele_.invalidGpuSamples = 0ULL;
        tele_.scaleDrops        = 0ULL;
        tele_.severeDrops       = 0ULL;
        tele_.scaleRecovers     = 0ULL;
        tele_.lagSamples        = 0ULL;
        tele_.sumLagFrames      = 0ULL;
        tele_.sumGpuMs          = 0.0;
        tele_.maxGpuMs          = 0.0f;
        tele_.minScaleSeen      = currentScale_;
        return snap;
    }

    const DynResTelemetry& PeekTelemetry() const noexcept { return tele_; }
    float CurrentScale() const noexcept { return currentScale_; }

private:
    void RecordAppliedScale() noexcept {
        tele_.lastAppliedScale = currentScale_;
        if (currentScale_ < tele_.minScaleSeen) {
            tele_.minScaleSeen = currentScale_;
        }
    }

    float         currentScale_      = 1.0f;
    float         emaGpuMs_          = 0.0f;
    bool          hasEma_            = false;
    bool          wasEnabled_        = false;
    bool          wasMenuDriven_     = false;
    bool          lastActionWasDrop_ = false;
    std::uint32_t warmupFrames_      = 8U;
    std::uint32_t cooldownFrames_    = 0U;
    std::uint32_t overBudgetStreak_     = 0U;
    std::uint32_t underBudgetStreak_    = 0U;
    std::uint32_t deadbandSafeStreak_   = 0U;
    std::uint32_t probeBackoff_         = 1U;
    float         probeCeilingScale_    = 2.0f;
    bool          lastRecoveryWasProbe_ = false;
    float         spikeWindow_[5]{};
    std::uint32_t spikeWindowCount_     = 0U;
    std::uint32_t spikeWindowCursor_    = 0U;
    DynResTelemetry tele_{};
};

} // namespace dynres
