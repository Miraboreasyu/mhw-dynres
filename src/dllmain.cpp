// ============================================================================
//  MHW:I 15.23 Standalone GPU-Driven Dynamic Resolution (`mhw_dynres.dll`)
//  Stracker's Loader Plugin: nativePC\plugins\mhw_dynres.dll + mhw_dynres.ini
//
//  Two-hook implementation driving `sMhRender::setContentScale` (`+0x1F0`)
//  from hardware GPU timestamps (`cD3DRender+0x1670` DX12 ring / `+0x1F518`),
//  plus `cDraw::drawScene` (`+0x6B0` post-upscale copy fix for FidelityFX CAS & DLSS).
//  Zero changes to shadows, VFX, SSR, RT allocation, or gameplay/TAS determinism.
//
//  Hotkeys (when MHW window is focused and chat/text input is closed):
//    F9  : Toggle ON / OFF (OFF restores native 1.00 scale cleanly)
//    F10 : Cycle Mode in standalone mode (suppressed when mhw_overlay.dll owns F10)
//    F11 : Reload mhw_dynres.ini & log current GPU / resolution telemetry
// ============================================================================
#include "dynres_config.h"
#include "dynres_controller.h"
#include "dynres_hook.h"
#include "dynres_overlay.h"
#include "mhw_addresses.h"

#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace {

using UpdateDynResFn    = void(__fastcall*)(std::uintptr_t sMhRender);
using SetContentScaleFn = void(__fastcall*)(std::uintptr_t sMhRender, float scale);
using DrawSceneFn       = void(__fastcall*)(std::uintptr_t cDraw,
                                            std::uintptr_t cScene,
                                            std::uint32_t  passFlags,
                                            const char*    passName,
                                            std::uint8_t   arg5);

std::uintptr_t           g_exeBase          = 0;
std::uintptr_t           g_exeEnd           = 0;
UpdateDynResFn           g_origUpdateDynRes = nullptr;
DrawSceneFn              g_origDrawScene    = nullptr;
SetContentScaleFn        g_setContentScale  = nullptr;

std::mutex                  g_stateMx;
dynres::Config              g_cfg{};
dynres::DynResController    g_dynRes{};
dynres::overlay::LiveStats  g_liveStats{};
std::atomic<bool>           g_showHudPillAtomic{false};

constexpr std::size_t       kGpuWindowSize       = 60U;
float                       g_gpuWindow[kGpuWindowSize]{};
std::size_t                 g_gpuWindowCount     = 0U;
std::size_t                 g_gpuWindowCursor    = 0U;

std::uint64_t               g_frameCount         = 0ULL;
std::uint32_t               g_iniPollDiv         = 0U;
std::uint8_t                g_prevHotkeyState    = 0U;
std::uint64_t               g_lastTelemetryTick  = 0ULL;
std::uint64_t               g_lastTelemetryFrame = 0ULL;
std::uint64_t               g_fpsWindowTick      = 0ULL;
std::uint64_t               g_fpsWindowFrame     = 0ULL;
float                       g_smoothedFps        = 0.0f;
std::uint64_t               g_lastFreshEndTs     = 0ULL;
std::uint64_t               g_lastEngineEndTs    = 0ULL;
bool                        g_hasMenuState       = false;
dynres::GameMenuDynResState g_lastMenuState      = dynres::GameMenuDynResState::Off;
bool                        g_loggedUnlimitedHint = false;
bool                        g_loggedF10OverlaySuppress = false;

void ResetLiveStatsLocked() noexcept {
    g_gpuWindowCount  = 0U;
    g_gpuWindowCursor = 0U;
    g_liveStats.sessionMinScale  = g_liveStats.currentScale;
    g_liveStats.totalDrops       = 0ULL;
    g_liveStats.totalSevereDrops = 0ULL;
    g_liveStats.totalRecovers    = 0ULL;
    g_liveStats.avgGpuMs         = 0.0f;
    g_liveStats.maxGpuMs         = 0.0f;
    g_liveStats.hasValidGpu      = false;
}

void PushGpuWindowSampleLocked(float gpuMs) noexcept {
    g_gpuWindow[g_gpuWindowCursor] = gpuMs;
    g_gpuWindowCursor = (g_gpuWindowCursor + 1U) % kGpuWindowSize;
    if (g_gpuWindowCount < kGpuWindowSize) {
        ++g_gpuWindowCount;
    }
    double sum = 0.0;
    float mx = 0.0f;
    for (std::size_t i = 0U; i < g_gpuWindowCount; ++i) {
        const float v = g_gpuWindow[i];
        sum += static_cast<double>(v);
        if (v > mx) mx = v;
    }
    g_liveStats.avgGpuMs    = (g_gpuWindowCount > 0U) ? static_cast<float>(sum / static_cast<double>(g_gpuWindowCount)) : 0.0f;
    g_liveStats.maxGpuMs    = mx;
    g_liveStats.hasValidGpu = (g_gpuWindowCount > 0U);
}

void BridgeGetState(dynres::Config& outCfg, dynres::overlay::LiveStats& outStats) {
    std::lock_guard<std::mutex> lk(g_stateMx);
    outCfg   = g_cfg;
    outStats = g_liveStats;
}

void BridgeApplyConfig(const dynres::Config& newCfg, const char* logReason) {
    dynres::Config clean = newCfg;
    dynres::FinalizeConfigBounds(clean);
    {
        std::lock_guard<std::mutex> lk(g_stateMx);
        g_cfg = clean;
        g_liveStats.enabled = clean.enabled;
        g_liveStats.mode    = clean.mode;
    }
    g_showHudPillAtomic.store(clean.showHudPill, std::memory_order_relaxed);
    if (logReason && logReason[0] != '\0') {
        dynres::Log("%s (enabled=%d mode=%s)",
                    logReason,
                    clean.enabled ? 1 : 0,
                    dynres::DynResModeName(clean.mode));
    }
}

bool BridgeSaveIni(const dynres::Config& cfg) {
    return dynres::SaveConfig(cfg);
}

bool BridgeReloadIni(dynres::Config& outCfg) {
    dynres::Config loaded = dynres::LoadConfig();
    {
        std::lock_guard<std::mutex> lk(g_stateMx);
        g_cfg = loaded;
        g_liveStats.enabled = loaded.enabled;
        g_liveStats.mode    = loaded.mode;
    }
    g_showHudPillAtomic.store(loaded.showHudPill, std::memory_order_relaxed);
    outCfg = loaded;
    return true;
}

void BridgeResetStats() {
    std::lock_guard<std::mutex> lk(g_stateMx);
    ResetLiveStatsLocked();
}

inline bool IsCanonicalPtr(std::uintptr_t p) noexcept {
    return p >= 0x100000ULL && p <= 0x00007FFFFFFF0000ULL;
}

bool ValidateCodePtrSEH(std::uintptr_t p, const std::uint8_t* expected, std::size_t n) noexcept {
    if (!IsCanonicalPtr(p) || !expected || n == 0U) return false;
    __try {
        return std::memcmp(reinterpret_cast<const void*>(p), expected, n) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsGameTextInputActive() noexcept {
    if (!g_exeBase) return false;
    __try {
        const std::uintptr_t mhInputText = *reinterpret_cast<const std::uintptr_t*>(
            g_exeBase + dynres::addr::kRvaSMhInputTextInstance);
        if (!IsCanonicalPtr(mhInputText) || (mhInputText & 0x7ULL) != 0ULL) return false;
        if (*reinterpret_cast<const std::uint8_t*>(mhInputText + dynres::addr::kOffMhInputTextUnfocused) != 0U) {
            return false;
        }
        const std::uintptr_t editor = *reinterpret_cast<const std::uintptr_t*>(
            mhInputText + dynres::addr::kOffInputTextEditor);
        if (!IsCanonicalPtr(editor) || (editor & 0x7ULL) != 0ULL) return false;
        return *reinterpret_cast<const std::int32_t*>(editor + dynres::addr::kOffInputEditorState) == 2;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

HWND GetGameSwapHwnd() noexcept {
    if (!g_exeBase) return nullptr;
    __try {
        const std::uintptr_t d3d = *reinterpret_cast<const std::uintptr_t*>(
            g_exeBase + dynres::addr::kRvaCD3DRenderInstance);
        if (!IsCanonicalPtr(d3d) || (d3d & 0x7ULL) != 0ULL) return nullptr;
        return *reinterpret_cast<const HWND*>(d3d + dynres::addr::kOffD3DSwapHwnd);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

float ReadEngineFpsCapSEH() noexcept {
    if (!g_exeBase) return 0.0f;
    __try {
        const std::uintptr_t sMain = *reinterpret_cast<const std::uintptr_t*>(
            g_exeBase + dynres::addr::kRvaSMainInstance);
        if (!IsCanonicalPtr(sMain) || (sMain & 0x7ULL) != 0ULL) return 0.0f;
        return *reinterpret_cast<const float*>(sMain + dynres::addr::kOffSMainMaxFps);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0.0f;
    }
}

struct RenderSnapshot {
    bool                        ok              = false;
    bool                        queryInvalid    = true;
    bool                        rawQueryInvalid = false;
    bool                        usedFreshD3D12  = false;
    bool                        casActive       = false;
    float                       gpuMs           = 0.0f;
    float                       baseScale       = 1.0f;
    float                       curApplied      = 1.0f;
    std::uint32_t               vpW             = 0U;
    std::uint32_t               vpH             = 0U;
    std::uint32_t               gpuLagFrames    = 6U;
    std::uint64_t               freshEndTs      = 0ULL;
    std::uint64_t               engineEndTs     = 0ULL;
    dynres::GameMenuDynResState menuState       = dynres::GameMenuDynResState::Off;
};

dynres::GameMenuDynResState ReadGameMenuDynResStateSEH(std::uintptr_t sMhRender) noexcept {
    if (!g_exeBase || !IsCanonicalPtr(sMhRender) || (sMhRender & 0x7ULL) != 0ULL) {
        return dynres::GameMenuDynResState::Off;
    }
    __try {
        const std::uint8_t active = *reinterpret_cast<const std::uint8_t*>(
            sMhRender + dynres::addr::kOffRenderDynResActive);
        if (active == 0U) {
            return dynres::GameMenuDynResState::Off;
        }
        const float curUp = *reinterpret_cast<const float*>(
            sMhRender + dynres::addr::kOffRenderDynResUpThr);
        const float curDown = *reinterpret_cast<const float*>(
            sMhRender + dynres::addr::kOffRenderDynResDownThr);
        const float curRatio = *reinterpret_cast<const float*>(
            sMhRender + dynres::addr::kOffRenderDynResRatio);

        const float resUp    = *reinterpret_cast<const float*>(g_exeBase + dynres::addr::kRvaVarResUpThr);
        const float resDown  = *reinterpret_cast<const float*>(g_exeBase + dynres::addr::kRvaVarResDownThr);
        const float resRatio = *reinterpret_cast<const float*>(g_exeBase + dynres::addr::kRvaVarResRatio);
        const float fpsUp    = *reinterpret_cast<const float*>(g_exeBase + dynres::addr::kRvaVarFpsUpThr);
        const float fpsDown  = *reinterpret_cast<const float*>(g_exeBase + dynres::addr::kRvaVarFpsDownThr);
        const float fpsRatio = *reinterpret_cast<const float*>(g_exeBase + dynres::addr::kRvaVarFpsRatio);

        return dynres::ClassifyGameMenuDynRes(
            true, curUp, curDown, curRatio,
            resUp, resDown, resRatio,
            fpsUp, fpsDown, fpsRatio);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return dynres::GameMenuDynResState::Off;
    }
}

void TryReadFreshD3D12TimestampSEH(std::uintptr_t sMhRender, RenderSnapshot& s) noexcept {
    if (!g_exeBase || !IsCanonicalPtr(sMhRender) || (sMhRender & 0x7ULL) != 0ULL) return;
    __try {
        if (*reinterpret_cast<const std::uint8_t*>(g_exeBase + dynres::addr::kRvaIsD3D12Byte) == 0U) {
            return;
        }
        const std::uintptr_t d3d = *reinterpret_cast<const std::uintptr_t*>(
            g_exeBase + dynres::addr::kRvaCD3DRenderInstance);
        if (!IsCanonicalPtr(d3d) || (d3d & 0x7ULL) != 0ULL) return;

        const std::uintptr_t rbAddr = *reinterpret_cast<const std::uintptr_t*>(
            d3d + dynres::addr::kOffD3DTimestampReadback);
        if (!IsCanonicalPtr(rbAddr) || (rbAddr & 0x7ULL) != 0ULL) return;

        const std::uint64_t t0Ref = *reinterpret_cast<const std::uint64_t*>(
            sMhRender + dynres::addr::kOffRenderGpuBeginTs);
        const std::uint64_t gpuFreq = *reinterpret_cast<const std::uint64_t*>(
            sMhRender + dynres::addr::kOffRenderGpuFreq);
        if (t0Ref == 0ULL || gpuFreq == 0ULL) return;

        const auto* const readback = reinterpret_cast<const std::uint64_t*>(rbAddr);
        const auto* const beginQ = reinterpret_cast<const std::uintptr_t*>(
            sMhRender + dynres::addr::kOffRenderGpuBeginQueries);
        const auto* const endQ = reinterpret_cast<const std::uintptr_t*>(
            sMhRender + dynres::addr::kOffRenderGpuEndQueries);

        dynres::FreshTimestampSlot slots[6]{};
        for (std::size_t i = 0U; i < 6U; ++i) {
            const std::uintptr_t bw = beginQ[i];
            const std::uintptr_t ew = endQ[i];
            if (!IsCanonicalPtr(bw) || (bw & 0x7ULL) != 0ULL ||
                !IsCanonicalPtr(ew) || (ew & 0x7ULL) != 0ULL) {
                continue;
            }
            const std::uintptr_t bi = *reinterpret_cast<const std::uintptr_t*>(
                bw + dynres::addr::kOffGpuQueryInner);
            const std::uintptr_t ei = *reinterpret_cast<const std::uintptr_t*>(
                ew + dynres::addr::kOffGpuQueryInner);
            if (!IsCanonicalPtr(bi) || (bi & 0x7ULL) != 0ULL ||
                !IsCanonicalPtr(ei) || (ei & 0x7ULL) != 0ULL) {
                continue;
            }
            const std::int32_t bIdx = *reinterpret_cast<const std::int32_t*>(
                bi + dynres::addr::kOffGpuQueryD3D12SlotIdx);
            const std::int32_t eIdx = *reinterpret_cast<const std::int32_t*>(
                ei + dynres::addr::kOffGpuQueryD3D12SlotIdx);
            if (bIdx < 0 || eIdx < 0 || bIdx == eIdx ||
                bIdx >= static_cast<std::int32_t>(dynres::addr::kD3DTimestampRingSize) ||
                eIdx >= static_cast<std::int32_t>(dynres::addr::kD3DTimestampRingSize)) {
                continue;
            }
            slots[i].beginTs = readback[bIdx];
            slots[i].endTs   = readback[eIdx];
            slots[i].valid   = true;
        }

        const dynres::FreshTimestampResult res =
            dynres::SelectFreshestD3D12Timestamp(slots, t0Ref, gpuFreq);
        if (res.found) {
            s.usedFreshD3D12 = true;
            s.freshEndTs     = res.endTs;
            s.gpuMs          = res.gpuMs;
            s.gpuLagFrames   = res.lagFrames;
            s.queryInvalid   = false;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

RenderSnapshot ReadRenderStateSEH(std::uintptr_t sMhRender) noexcept {
    RenderSnapshot s{};
    if (!IsCanonicalPtr(sMhRender) || (sMhRender & 0x7ULL) != 0ULL) return s;
    __try {
        const std::uint8_t inv = *reinterpret_cast<const std::uint8_t*>(
            sMhRender + dynres::addr::kOffRenderGpuQueryInvalid);
        const float gpuSec = *reinterpret_cast<const float*>(
            sMhRender + dynres::addr::kOffRenderGpuTimeSec);
        s.rawQueryInvalid = (inv != 0U);
        s.queryInvalid    = s.rawQueryInvalid;
        s.casActive       = (*reinterpret_cast<const std::uint8_t*>(
                                 sMhRender + dynres::addr::kOffRenderUseCas) != 0U);
        s.gpuMs           = gpuSec * 1000.0f;
        s.baseScale       = *reinterpret_cast<const float*>(
            sMhRender + dynres::addr::kOffRenderBaseImageScale);
        s.curApplied      = *reinterpret_cast<const float*>(
            sMhRender + dynres::addr::kOffRenderAppliedScale);
        s.vpW             = *reinterpret_cast<const std::uint32_t*>(
            sMhRender + dynres::addr::kOffRenderViewportW);
        s.vpH             = *reinterpret_cast<const std::uint32_t*>(
            sMhRender + dynres::addr::kOffRenderViewportH);
        s.engineEndTs     = *reinterpret_cast<const std::uint64_t*>(
            sMhRender + dynres::addr::kOffRenderGpuEndTs);
        s.ok              = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s.ok = false;
    }
    if (s.ok) {
        s.menuState = ReadGameMenuDynResStateSEH(sMhRender);
        TryReadFreshD3D12TimestampSEH(sMhRender, s);
    }
    return s;
}

void ClearGpuQueryInvalidSEH(std::uintptr_t sMhRender) noexcept {
    if (!IsCanonicalPtr(sMhRender) || (sMhRender & 0x7ULL) != 0ULL) return;
    __try {
        *reinterpret_cast<std::uint8_t*>(
            sMhRender + dynres::addr::kOffRenderGpuQueryInvalid) = 0U;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void ApplyContentScaleSEH(std::uintptr_t sMhRender, float scale) noexcept {
    if (!g_setContentScale || !IsCanonicalPtr(sMhRender)) return;
    __try {
        g_setContentScale(sMhRender, scale);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

const char* GameMenuStatePrettyName(dynres::GameMenuDynResState s) noexcept {
    switch (s) {
        case dynres::GameMenuDynResState::PrioritizeResolution:
            return "Variable (Prioritize Resolution)";
        case dynres::GameMenuDynResState::PrioritizeFramerate:
            return "Variable (Prioritize Framerate)";
        case dynres::GameMenuDynResState::Off:
        default:
            return "Static/Off";
    }
}

void FlushTelemetryLog(const dynres::Config&          cfg,
                       const dynres::DynResTelemetry& tele,
                       dynres::GameMenuDynResState    menuState,
                       float                          effectiveTargetFps,
                       float                          engineCap,
                       bool                           waitingForFpsCap,
                       std::uint32_t                  vpW,
                       std::uint32_t                  vpH,
                       float                          curApplied,
                       float                          baseScale,
                       bool                           casActive,
                       std::uint64_t                  nowMs,
                       std::uint64_t                  frameNow) {
    const std::uint64_t dtMs    = (nowMs > g_lastTelemetryTick) ? (nowMs - g_lastTelemetryTick) : 1ULL;
    const std::uint64_t dFrames = (frameNow > g_lastTelemetryFrame) ? (frameNow - g_lastTelemetryFrame) : 0ULL;
    const double fps   = (dFrames > 0ULL) ? (static_cast<double>(dFrames) * 1000.0 / static_cast<double>(dtMs)) : 0.0;
    const double avgMs = (dFrames > 0ULL) ? (static_cast<double>(dtMs) / static_cast<double>(dFrames)) : 0.0;
    const double avgGpuMs = (tele.validGpuSamples > 0ULL)
        ? (tele.sumGpuMs / static_cast<double>(tele.validGpuSamples))
        : 0.0;
    const double avgLag = (tele.lagSamples > 0ULL)
        ? (static_cast<double>(tele.sumLagFrames) / static_cast<double>(tele.lagSamples))
        : 6.0;

    const float shownScale = (std::isfinite(curApplied) && curApplied >= 0.45f && curApplied <= 1.0f)
        ? curApplied
        : tele.lastAppliedScale;
    std::uint32_t scaledW = vpW;
    std::uint32_t scaledH = vpH;
    dynres::ComputeScaledRenderDimensions(vpW, vpH, shownScale, baseScale, scaledW, scaledH);

    char modeLabel[32]{};
    if (cfg.mode == dynres::DynResMode::Menu) {
        std::snprintf(modeLabel, sizeof(modeLabel), "menu(%s)", dynres::GameMenuStateTag(menuState));
    } else {
        std::snprintf(modeLabel, sizeof(modeLabel), "%s", dynres::DynResModeName(cfg.mode));
    }

    char targetLabel[32]{};
    if (effectiveTargetFps >= 30.0f) {
        std::snprintf(targetLabel, sizeof(targetLabel), "%.0ffps(cap=%.0f)", effectiveTargetFps, engineCap);
    } else if (waitingForFpsCap) {
        std::snprintf(targetLabel, sizeof(targetLabel), "standby(cap=%.0f)", engineCap);
    } else {
        std::snprintf(targetLabel, sizeof(targetLabel), "unlimited(cap=%.0f)", engineCap);
    }

    g_lastTelemetryTick  = nowMs;
    g_lastTelemetryFrame = frameNow;

    dynres::Log(
        "stats: on=%d mode=%s target=%s | %.1f fps (%.2f ms, %lluF) | "
        "gpu{avg=%.2fms max=%.2fms ema=%.2fms lag=%.1fF valid=%llu inv=%llu} | "
        "scale{cur=%.3f base=%.2f cas=%d min=%.3f res=%ux%u/%ux%u drops=%llu(sev=%llu) rec=%llu}",
        cfg.enabled ? 1 : 0,
        modeLabel,
        targetLabel,
        fps, avgMs, static_cast<unsigned long long>(dFrames),
        avgGpuMs, tele.maxGpuMs, tele.lastEmaGpuMs, avgLag,
        static_cast<unsigned long long>(tele.validGpuSamples),
        static_cast<unsigned long long>(tele.invalidGpuSamples),
        shownScale, baseScale, casActive ? 1 : 0, tele.minScaleSeen,
        scaledW, scaledH, vpW, vpH,
        static_cast<unsigned long long>(tele.scaleDrops),
        static_cast<unsigned long long>(tele.severeDrops),
        static_cast<unsigned long long>(tele.scaleRecovers));
}

bool PollHotkeysAndIni(dynres::Config& outCfg,
                       bool&           outForceLog,
                       bool            overlayActive,
                       bool            overlayCapturingKb,
                       bool&           outShowHudChanged) {
    outForceLog       = false;
    outShowHudChanged = false;
    const bool prevShowHud = g_cfg.showHudPill;

    if ((++g_iniPollDiv % 30U) == 0U) {
        if (dynres::HotReloadConfigIfChanged(g_cfg)) {
            if (g_cfg.showHudPill != prevShowHud) {
                outShowHudChanged = true;
            }
        }
    }

    const HWND hwnd = GetGameSwapHwnd();
    if (!hwnd || ::GetForegroundWindow() != hwnd || IsGameTextInputActive()) {
        g_prevHotkeyState = 0U;
        outCfg = g_cfg;
        return false;
    }

    auto keyDownAllowed = [overlayActive](int vk) noexcept -> bool {
        if (dynres::overlay::ShouldSuppressRawHotkey(vk, overlayActive, false)) {
            return false;
        }
        return (::GetAsyncKeyState(vk) & 0x8000) != 0;
    };

    std::uint8_t curState = 0U;
    if (keyDownAllowed(g_cfg.vkTogglePlugin)) curState |= 0x01U;
    if (keyDownAllowed(g_cfg.vkCycleMode))    curState |= 0x02U;
    if (keyDownAllowed(g_cfg.vkReloadIni))    curState |= 0x04U;

    const std::uint8_t rising = static_cast<std::uint8_t>(curState & ~g_prevHotkeyState);
    g_prevHotkeyState = curState;

    // While the unified overlay panel is open and capturing keyboard input,
    // keep edge state synced without firing raw background hotkeys.
    if (overlayCapturingKb) {
        outCfg = g_cfg;
        return false;
    }

    if ((rising & 0x01U) != 0U) {
        g_cfg.enabled = !g_cfg.enabled;
        dynres::Log("hotkey: dynamic resolution -> %s (mode=%s)",
                    g_cfg.enabled ? "ENABLED" : "DISABLED (restoring 1.00)",
                    dynres::DynResModeName(g_cfg.mode));
    }

    if ((rising & 0x02U) != 0U) {
        if (g_cfg.mode == dynres::DynResMode::Menu) {
            g_cfg.mode = dynres::DynResMode::Dynamic;
        } else if (g_cfg.mode == dynres::DynResMode::Dynamic) {
            g_cfg.mode = dynres::DynResMode::Fixed85;
        } else if (g_cfg.mode == dynres::DynResMode::Fixed85) {
            g_cfg.mode = dynres::DynResMode::Fixed75;
        } else {
            g_cfg.mode = dynres::DynResMode::Menu;
        }
        dynres::Log("hotkey: cycled mode -> %s", dynres::DynResModeName(g_cfg.mode));
    }

    if ((rising & 0x04U) != 0U) {
        g_cfg = dynres::LoadConfig();
        if (g_cfg.showHudPill != prevShowHud) {
            outShowHudChanged = true;
        }
        outForceLog = true;
    }

    outCfg = g_cfg;
    return rising != 0U;
}

void __fastcall Hook_UpdateDynRes(std::uintptr_t sMhRender) {
    // Lazy overlay acquisition runs outside g_stateMx to prevent lock-order inversions.
    dynres::overlay::TickLazyAcquire(g_showHudPillAtomic.load(std::memory_order_relaxed));
    const bool overlayActive      = dynres::overlay::IsOverlayAcquired();
    const bool overlayCapturingKb = overlayActive ? dynres::overlay::IsOverlayCapturingKeyboard() : false;

    const RenderSnapshot snap = ReadRenderStateSEH(sMhRender);
    const float engineCap = ReadEngineFpsCapSEH();

    dynres::Config cfgCopy{};
    bool forceLog       = false;
    bool showHudChanged = false;
    dynres::DynResTelemetry teleSnap{};
    dynres::DynResController::StepOutput step{};

    {
        std::lock_guard<std::mutex> lk(g_stateMx);
        const std::uint64_t frameNow = ++g_frameCount;

        if (overlayActive && !g_loggedF10OverlaySuppress &&
            g_cfg.vkCycleMode == dynres::overlay::kOverlayPanelDefaultVk) {
            g_loggedF10OverlaySuppress = true;
            dynres::Log("hotkey: mhw_overlay active -> raw F10 CycleMode suppressed "
                        "(use DynRes tab or rebind KeyCycleMode to a non-F10 key)");
        }

        PollHotkeysAndIni(cfgCopy, forceLog, overlayActive, overlayCapturingKb, showHudChanged);
        g_showHudPillAtomic.store(cfgCopy.showHudPill, std::memory_order_relaxed);

        dynres::DynResController::StepInput in{};
        in.gpuMs          = snap.gpuMs;
        in.queryInvalid   = !snap.ok || snap.queryInvalid;
        in.engineFpsCap   = engineCap;
        in.baseImageScale = snap.ok ? snap.baseScale : 1.0f;
        in.gpuLagFrames   = snap.gpuLagFrames;
        in.menuState      = snap.menuState;
        if (snap.usedFreshD3D12) {
            g_lastEngineEndTs    = 0ULL;
            in.enableSpikeFilter = false;
            if (snap.freshEndTs == g_lastFreshEndTs) {
                in.isDuplicateSample = true;
            } else {
                g_lastFreshEndTs     = snap.freshEndTs;
                in.isDuplicateSample = false;
            }
        } else {
            g_lastFreshEndTs     = 0ULL;
            in.enableSpikeFilter = true;
            if (snap.ok && !snap.queryInvalid && snap.engineEndTs != 0ULL) {
                if (snap.engineEndTs == g_lastEngineEndTs) {
                    in.isDuplicateSample = true;
                } else {
                    g_lastEngineEndTs    = snap.engineEndTs;
                    in.isDuplicateSample = false;
                }
            } else {
                in.isDuplicateSample = false;
            }
        }

        if (snap.ok && (!g_hasMenuState || snap.menuState != g_lastMenuState)) {
            g_hasMenuState  = true;
            g_lastMenuState = snap.menuState;
            dynres::Log("menu: Image Quality -> %s (mode=%s)",
                        GameMenuStatePrettyName(snap.menuState),
                        dynres::DynResModeName(cfgCopy.mode));
        }

        const dynres::DynResTelemetry preTele = g_dynRes.PeekTelemetry();
        step = g_dynRes.Update(in, cfgCopy);
        const dynres::DynResTelemetry postTele = g_dynRes.PeekTelemetry();

        if (postTele.scaleDrops > preTele.scaleDrops) {
            g_liveStats.totalDrops += (postTele.scaleDrops - preTele.scaleDrops);
        }
        if (postTele.severeDrops > preTele.severeDrops) {
            g_liveStats.totalSevereDrops += (postTele.severeDrops - preTele.severeDrops);
        }
        if (postTele.scaleRecovers > preTele.scaleRecovers) {
            g_liveStats.totalRecovers += (postTele.scaleRecovers - preTele.scaleRecovers);
        }
        if (postTele.validGpuSamples > preTele.validGpuSamples) {
            PushGpuWindowSampleLocked(postTele.lastGpuMs);
        }

        const std::uint64_t nowMs = ::GetTickCount64();
        if (g_fpsWindowTick == 0ULL) {
            g_fpsWindowTick  = nowMs;
            g_fpsWindowFrame = frameNow;
        } else if (nowMs >= g_fpsWindowTick + 350ULL) {
            const std::uint64_t dtMs = nowMs - g_fpsWindowTick;
            const std::uint64_t dF   = (frameNow > g_fpsWindowFrame) ? (frameNow - g_fpsWindowFrame) : 0ULL;
            if (dtMs > 0ULL && dF > 0ULL) {
                g_smoothedFps = static_cast<float>(static_cast<double>(dF) * 1000.0 / static_cast<double>(dtMs));
            }
            g_fpsWindowTick  = nowMs;
            g_fpsWindowFrame = frameNow;
        }

        const float shownScale = (snap.ok && std::isfinite(snap.curApplied) &&
                                  snap.curApplied >= 0.45f && snap.curApplied <= 1.0f)
            ? snap.curApplied
            : step.desiredScale;
        const float effBaseScale = snap.ok ? snap.baseScale : g_liveStats.baseScale;
        const std::uint32_t vpW = snap.ok ? snap.vpW : g_liveStats.vpW;
        const std::uint32_t vpH = snap.ok ? snap.vpH : g_liveStats.vpH;
        std::uint32_t scaledW = vpW;
        std::uint32_t scaledH = vpH;
        dynres::ComputeScaledRenderDimensions(vpW, vpH, shownScale, effBaseScale, scaledW, scaledH);

        g_liveStats.enabled            = cfgCopy.enabled;
        g_liveStats.mode               = cfgCopy.mode;
        g_liveStats.menuState          = snap.menuState;
        g_liveStats.controllerActive   = step.controllerActive;
        g_liveStats.waitingForFpsCap   = step.waitingForFpsCap;
        g_liveStats.usedFreshD3D12     = snap.usedFreshD3D12;
        g_liveStats.casActive          = snap.ok ? snap.casActive : g_liveStats.casActive;
        g_liveStats.baseScale          = effBaseScale;
        g_liveStats.currentScale       = shownScale;
        g_liveStats.desiredScale       = step.desiredScale;
        if (shownScale < g_liveStats.sessionMinScale) {
            g_liveStats.sessionMinScale = shownScale;
        }
        g_liveStats.vpW                = vpW;
        g_liveStats.vpH                = vpH;
        g_liveStats.scaledW            = scaledW;
        g_liveStats.scaledH            = scaledH;
        g_liveStats.effectiveTargetFps = step.effectiveTargetFps;
        g_liveStats.engineFpsCap       = engineCap;
        g_liveStats.currentFps         = g_smoothedFps;
        g_liveStats.lastGpuMs          = postTele.lastGpuMs;
        g_liveStats.emaGpuMs           = postTele.lastEmaGpuMs;
        g_liveStats.gpuLagFrames       = snap.gpuLagFrames;

        if (step.waitingForFpsCap) {
            if (!g_loggedUnlimitedHint) {
                g_loggedUnlimitedHint = true;
                dynres::Log(
                    "standby: in-game FrameRate is No Limit (cap=%.0f) and TargetFps=0; "
                    "dynamic scaling idle at 1.00 (set an in-game FPS cap 30..240 or TargetFps in mhw_dynres.ini)",
                    engineCap);
            }
        } else {
            g_loggedUnlimitedHint = false;
        }

        if (forceLog ||
            (cfgCopy.telemetryLogSec > 0U &&
             (nowMs - g_lastTelemetryTick) >= static_cast<std::uint64_t>(cfgCopy.telemetryLogSec) * 1000ULL)) {
            teleSnap = g_dynRes.ConsumeTelemetry();
            FlushTelemetryLog(cfgCopy, teleSnap, snap.menuState, step.effectiveTargetFps, engineCap,
                              step.waitingForFpsCap, snap.vpW, snap.vpH, snap.curApplied,
                              snap.ok ? snap.baseScale : 1.0f, snap.ok && snap.casActive,
                              nowMs, frameNow);
        }
    }

    if (showHudChanged) {
        dynres::overlay::SyncHudLayerVisibility(cfgCopy.showHudPill);
    }

    if (!step.controllerActive) {
        if (step.shouldApply && snap.ok) {
            ApplyContentScaleSEH(sMhRender, 1.0f);
        }
        if (step.waitingForFpsCap) {
            if (snap.ok && snap.rawQueryInvalid) {
                ClearGpuQueryInvalidSEH(sMhRender);
            }
            return;
        }
        if (g_origUpdateDynRes) {
            g_origUpdateDynRes(sMhRender);
        }
        return;
    }

    if (snap.ok) {
        if (snap.rawQueryInvalid) {
            ClearGpuQueryInvalidSEH(sMhRender);
        }
        const float expectedQuantized =
            dynres::QuantizeScale16px(step.desiredScale, snap.vpW, snap.baseScale);
        if (step.shouldApply || std::fabs(snap.curApplied - expectedQuantized) > 0.001f) {
            ApplyContentScaleSEH(sMhRender, step.desiredScale);
        }
    }
}

bool TryNormalizeSceneScaleForUpscaleOutSEH(std::uintptr_t cScene, float& outSavedScale) noexcept {
    outSavedScale = 1.0f;
    if (!g_exeBase || !IsCanonicalPtr(cScene) || (cScene & 0x7ULL) != 0ULL) {
        return false;
    }
    __try {
        const std::uintptr_t sMhRender = *reinterpret_cast<const std::uintptr_t*>(
            g_exeBase + dynres::addr::kRvaSMhRenderInstance);
        if (!IsCanonicalPtr(sMhRender) || (sMhRender & 0x7ULL) != 0ULL) {
            return false;
        }

        dynres::UpscaleCopyState st{};
        st.hasPostTarget = (*reinterpret_cast<const std::uintptr_t*>(
                                cScene + dynres::addr::kOffScenePostTarget) != 0ULL);
        st.temporalUpsampleActive = ((*reinterpret_cast<const std::uint32_t*>(
                                          cScene + dynres::addr::kOffSceneFlags) &
                                      dynres::addr::kSceneFlagTemporalUpsample) != 0U);
        const bool hasUpscaleFlag = (*reinterpret_cast<const std::uint8_t*>(
                                         cScene + dynres::addr::kOffSceneHasUpscaleOut) != 0U);
        const std::uintptr_t upscaleTex = *reinterpret_cast<const std::uintptr_t*>(
            cScene + dynres::addr::kOffSceneUpscaleOut);
        st.sceneHasUpscaleOut = hasUpscaleFlag && IsCanonicalPtr(upscaleTex);

        st.useCas = (*reinterpret_cast<const std::uint8_t*>(
                         sMhRender + dynres::addr::kOffRenderUseCas) != 0U);
        st.renderBaseScale = *reinterpret_cast<const float*>(
            sMhRender + dynres::addr::kOffRenderBaseImageScale);
        st.sceneContentScale = *reinterpret_cast<const float*>(
            cScene + dynres::addr::kOffSceneContentScale);

        const bool dlssByte = (*reinterpret_cast<const std::uint8_t*>(
                                   sMhRender + dynres::addr::kOffRenderDlssReady) != 0U);
        const bool dlssFlag = ((*reinterpret_cast<const std::uint8_t*>(
                                    sMhRender + dynres::addr::kOffRenderUpscaleFlags) & 0x02U) != 0U);
        if (dlssByte && dlssFlag) {
            const std::uintptr_t d3d = *reinterpret_cast<const std::uintptr_t*>(
                sMhRender + dynres::addr::kOffRenderCD3D);
            if (IsCanonicalPtr(d3d) && (d3d & 0x7ULL) == 0ULL &&
                *reinterpret_cast<const std::uint8_t*>(d3d + dynres::addr::kOffD3DNgxReady) != 0U) {
                st.dlssOuterActive = true;
                st.dlssHandleValid = (*reinterpret_cast<const std::uintptr_t*>(
                                          d3d + dynres::addr::kOffD3DNgxContext) != 0ULL);
            }
        }

        if (!dynres::ShouldNormalizeSceneScaleForUpscaleOut(st)) {
            return false;
        }
        outSavedScale = st.sceneContentScale;
        *reinterpret_cast<float*>(cScene + dynres::addr::kOffSceneContentScale) = 1.0f;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void RestoreSceneScaleSEH(std::uintptr_t cScene, float savedScale) noexcept {
    if (!IsCanonicalPtr(cScene) || (cScene & 0x7ULL) != 0ULL) return;
    __try {
        *reinterpret_cast<float*>(cScene + dynres::addr::kOffSceneContentScale) = savedScale;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall Hook_DrawScene(std::uintptr_t cDraw,
                               std::uintptr_t cScene,
                               std::uint32_t  passFlags,
                               const char*    passName,
                               std::uint8_t   arg5) {
    if (!g_origDrawScene) return;
    float savedScale = 1.0f;
    const bool normalized = TryNormalizeSceneScaleForUpscaleOutSEH(cScene, savedScale);
    __try {
        g_origDrawScene(cDraw, cScene, passFlags, passName, arg5);
    } __finally {
        if (normalized) {
            RestoreSceneScaleSEH(cScene, savedScale);
        }
    }
}

void ResolveExeBounds(HMODULE exeMod) noexcept {
    g_exeBase = reinterpret_cast<std::uintptr_t>(exeMod);
    g_exeEnd  = g_exeBase + 0x05200000ULL;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_exeBase);
    if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_exeBase + dos->e_lfanew);
        if (nt->Signature == IMAGE_NT_SIGNATURE) {
            g_exeEnd = g_exeBase + nt->OptionalHeader.SizeOfImage;
        }
    }
}

bool InitializePlugin() {
    dynres::InitLog();

    HMODULE exeMod = ::GetModuleHandleW(nullptr);
    if (!exeMod) {
        dynres::Log("ERROR: GetModuleHandleW(nullptr) failed");
        return false;
    }
    ResolveExeBounds(exeMod);
    dynres::Log("exe base=0x%llX end=0x%llX",
                static_cast<unsigned long long>(g_exeBase),
                static_cast<unsigned long long>(g_exeEnd));

    {
        std::lock_guard<std::mutex> lk(g_stateMx);
        g_cfg = dynres::LoadConfig();
        g_dynRes.Reset();
        g_liveStats                  = dynres::overlay::LiveStats{};
        g_liveStats.enabled          = g_cfg.enabled;
        g_liveStats.mode             = g_cfg.mode;
        g_showHudPillAtomic.store(g_cfg.showHudPill, std::memory_order_relaxed);
        g_gpuWindowCount             = 0U;
        g_gpuWindowCursor            = 0U;
        g_lastTelemetryTick          = ::GetTickCount64();
        g_lastTelemetryFrame         = 0ULL;
        g_fpsWindowTick              = 0ULL;
        g_fpsWindowFrame             = 0ULL;
        g_smoothedFps                = 0.0f;
        g_lastFreshEndTs             = 0ULL;
        g_lastEngineEndTs            = 0ULL;
        g_hasMenuState               = false;
        g_lastMenuState              = dynres::GameMenuDynResState::Off;
        g_loggedUnlimitedHint        = false;
        g_loggedF10OverlaySuppress   = false;
    }

    dynres::overlay::HostBridge bridge{};
    bridge.getState    = &BridgeGetState;
    bridge.applyConfig = &BridgeApplyConfig;
    bridge.saveIni     = &BridgeSaveIni;
    bridge.reloadIni   = &BridgeReloadIni;
    bridge.resetStats  = &BridgeResetStats;
    dynres::overlay::Initialize(bridge);

    const auto& scaleSpec = dynres::addr::kPrologueChecks[1];
    const std::uintptr_t scaleAddr = g_exeBase + scaleSpec.rva;
    if (!ValidateCodePtrSEH(scaleAddr, scaleSpec.prologue, sizeof(scaleSpec.prologue))) {
        dynres::Log("ERROR: SetContentScale prologue mismatch @ RVA 0x%08X", scaleSpec.rva);
        return false;
    }
    g_setContentScale = reinterpret_cast<SetContentScaleFn>(scaleAddr);

    if (!dynres::hook::InitArena(g_exeBase, g_exeEnd)) {
        dynres::Log("ERROR: hook::InitArena failed");
        return false;
    }

    const auto& hookSpec = dynres::addr::kPrologueChecks[0];
    if (!dynres::hook::PrepareDetour(
            g_exeBase + hookSpec.rva,
            hookSpec.patchLen,
            reinterpret_cast<void*>(&Hook_UpdateDynRes),
            reinterpret_cast<void**>(&g_origUpdateDynRes),
            hookSpec.prologue)) {
        dynres::Log("ERROR: PrepareDetour failed for %s @ RVA 0x%08X", hookSpec.name, hookSpec.rva);
        return false;
    }

    const auto& drawSceneSpec = dynres::addr::kPrologueChecks[2];
    if (!dynres::hook::PrepareDetour(
            g_exeBase + drawSceneSpec.rva,
            drawSceneSpec.patchLen,
            reinterpret_cast<void*>(&Hook_DrawScene),
            reinterpret_cast<void**>(&g_origDrawScene),
            drawSceneSpec.prologue)) {
        dynres::Log("ERROR: PrepareDetour failed for %s @ RVA 0x%08X", drawSceneSpec.name, drawSceneSpec.rva);
        return false;
    }

    if (!dynres::hook::FinalizeAndInstallAll()) {
        dynres::Log("ERROR: FinalizeAndInstallAll failed");
        dynres::hook::RemoveAllHooks();
        return false;
    }

    char k1[16]{}, k2[16]{}, k3[16]{};
    std::lock_guard<std::mutex> lk(g_stateMx);
    dynres::Log("READY: 2 hooks active (%s @ RVA 0x%08X, %s @ RVA 0x%08X) | Toggle=%s CycleMode=%s Reload/Stats=%s",
                hookSpec.name, hookSpec.rva,
                drawSceneSpec.name, drawSceneSpec.rva,
                dynres::VirtualKeyShortLabel(g_cfg.vkTogglePlugin, k1),
                dynres::VirtualKeyShortLabel(g_cfg.vkCycleMode, k2),
                dynres::VirtualKeyShortLabel(g_cfg.vkReloadIni, k3));
    return true;
}

DWORD WINAPI InitThreadProc(LPVOID) {
    InitializePlugin();
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        ::DisableThreadLibraryCalls(hModule);
        HANDLE h = ::CreateThread(nullptr, 0, &InitThreadProc, nullptr, 0, nullptr);
        if (h) ::CloseHandle(h);
    } else if (reason == DLL_PROCESS_DETACH && lpReserved == nullptr) {
        dynres::overlay::Shutdown();
        dynres::hook::RemoveAllHooks();
        dynres::Log("mhw_dynres unloaded");
        dynres::CloseLog();
    }
    return TRUE;
}
