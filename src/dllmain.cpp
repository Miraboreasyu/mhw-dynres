// ============================================================================
//  MHW:I 15.23 Standalone GPU-Driven Dynamic Resolution (`mhw_dynres.dll`)
//  Stracker's Loader Plugin: nativePC\plugins\mhw_dynres.dll + mhw_dynres.ini
//
//  Single-hook implementation driving `sMhRender::setContentScale` (`+0x1F0`)
//  from hardware GPU timestamps (`cD3DRender+0x1670` DX12 ring / `+0x1F518`).
//  Zero changes to shadows, VFX, SSR, RT allocation, or gameplay/TAS determinism.
//
//  Hotkeys (when MHW window is focused and chat/text input is closed):
//    F9  : Toggle ON / OFF (OFF restores native 1.00 scale cleanly)
//    F10 : Cycle Mode (menu -> dynamic -> fixed_85 -> fixed_75 -> menu)
//    F11 : Reload mhw_dynres.ini & log current GPU / resolution telemetry
// ============================================================================
#include "dynres_config.h"
#include "dynres_controller.h"
#include "dynres_hook.h"
#include "mhw_addresses.h"

#include <windows.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace {

using UpdateDynResFn    = void(__fastcall*)(std::uintptr_t sMhRender);
using SetContentScaleFn = void(__fastcall*)(std::uintptr_t sMhRender, float scale);

std::uintptr_t           g_exeBase          = 0;
std::uintptr_t           g_exeEnd           = 0;
UpdateDynResFn           g_origUpdateDynRes = nullptr;
SetContentScaleFn        g_setContentScale  = nullptr;

std::mutex               g_stateMx;
dynres::Config           g_cfg{};
dynres::DynResController g_dynRes{};

std::uint64_t            g_frameCount         = 0ULL;
std::uint32_t            g_iniPollDiv         = 0U;
std::uint8_t             g_prevHotkeyState    = 0U;
std::uint64_t            g_lastTelemetryTick  = 0ULL;
std::uint64_t            g_lastTelemetryFrame = 0ULL;
std::uint64_t            g_lastFreshEndTs     = 0ULL;
bool                     g_hasMenuState       = false;
dynres::GameMenuDynResState g_lastMenuState   = dynres::GameMenuDynResState::Off;
bool                     g_loggedUnlimitedHint = false;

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
    float                       gpuMs           = 0.0f;
    float                       baseScale       = 1.0f;
    float                       curApplied      = 1.0f;
    std::uint32_t               vpW             = 0U;
    std::uint32_t               vpH             = 0U;
    std::uint32_t               gpuLagFrames    = 6U;
    std::uint64_t               freshEndTs      = 0ULL;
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
        s.gpuMs           = gpuSec * 1000.0f;
        s.baseScale       = *reinterpret_cast<const float*>(
            sMhRender + dynres::addr::kOffRenderBaseImageScale);
        s.curApplied      = *reinterpret_cast<const float*>(
            sMhRender + dynres::addr::kOffRenderAppliedScale);
        s.vpW             = *reinterpret_cast<const std::uint32_t*>(
            sMhRender + dynres::addr::kOffRenderViewportW);
        s.vpH             = *reinterpret_cast<const std::uint32_t*>(
            sMhRender + dynres::addr::kOffRenderViewportH);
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
    const std::uint32_t scaledW = (vpW >= 16U)
        ? (static_cast<std::uint32_t>(static_cast<float>(vpW) * shownScale) & ~15U)
        : vpW;
    const std::uint32_t scaledH = (vpH > 0U)
        ? static_cast<std::uint32_t>(static_cast<float>(vpH) * shownScale)
        : vpH;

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
        "scale{cur=%.3f min=%.3f res=%ux%u/%ux%u drops=%llu(sev=%llu) rec=%llu}",
        cfg.enabled ? 1 : 0,
        modeLabel,
        targetLabel,
        fps, avgMs, static_cast<unsigned long long>(dFrames),
        avgGpuMs, tele.maxGpuMs, tele.lastEmaGpuMs, avgLag,
        static_cast<unsigned long long>(tele.validGpuSamples),
        static_cast<unsigned long long>(tele.invalidGpuSamples),
        shownScale, tele.minScaleSeen,
        scaledW, scaledH, vpW, vpH,
        static_cast<unsigned long long>(tele.scaleDrops),
        static_cast<unsigned long long>(tele.severeDrops),
        static_cast<unsigned long long>(tele.scaleRecovers));
}

bool PollHotkeysAndIni(dynres::Config& outCfg, bool& outForceLog) {
    outForceLog = false;
    if ((++g_iniPollDiv % 30U) == 0U) {
        dynres::HotReloadConfigIfChanged(g_cfg);
    }

    const HWND hwnd = GetGameSwapHwnd();
    if (!hwnd || ::GetForegroundWindow() != hwnd || IsGameTextInputActive()) {
        g_prevHotkeyState = 0U;
        outCfg = g_cfg;
        return false;
    }

    auto keyDown = [](int vk) noexcept -> bool {
        return vk > 0 && vk < 256 && ((::GetAsyncKeyState(vk) & 0x8000) != 0);
    };

    std::uint8_t curState = 0U;
    if (keyDown(g_cfg.vkTogglePlugin)) curState |= 0x01U;
    if (keyDown(g_cfg.vkCycleMode))    curState |= 0x02U;
    if (keyDown(g_cfg.vkReloadIni))    curState |= 0x04U;

    const std::uint8_t rising = static_cast<std::uint8_t>(curState & ~g_prevHotkeyState);
    g_prevHotkeyState = curState;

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
        outForceLog = true;
    }

    outCfg = g_cfg;
    return rising != 0U;
}

void __fastcall Hook_UpdateDynRes(std::uintptr_t sMhRender) {
    const RenderSnapshot snap = ReadRenderStateSEH(sMhRender);
    const float engineCap = ReadEngineFpsCapSEH();

    dynres::Config cfgCopy{};
    bool forceLog = false;
    dynres::DynResTelemetry teleSnap{};
    dynres::DynResController::StepOutput step{};

    {
        std::lock_guard<std::mutex> lk(g_stateMx);
        const std::uint64_t frameNow = ++g_frameCount;
        PollHotkeysAndIni(cfgCopy, forceLog);

        dynres::DynResController::StepInput in{};
        in.gpuMs          = snap.gpuMs;
        in.queryInvalid   = !snap.ok || snap.queryInvalid;
        in.engineFpsCap   = engineCap;
        in.baseImageScale = snap.ok ? snap.baseScale : 1.0f;
        in.gpuLagFrames   = snap.gpuLagFrames;
        in.menuState      = snap.menuState;
        if (snap.usedFreshD3D12) {
            if (snap.freshEndTs == g_lastFreshEndTs) {
                in.isDuplicateSample = true;
            } else {
                g_lastFreshEndTs     = snap.freshEndTs;
                in.isDuplicateSample = false;
            }
        } else {
            g_lastFreshEndTs     = 0ULL;
            in.isDuplicateSample = false;
        }

        if (snap.ok && (!g_hasMenuState || snap.menuState != g_lastMenuState)) {
            g_hasMenuState  = true;
            g_lastMenuState = snap.menuState;
            dynres::Log("menu: Image Quality -> %s (mode=%s)",
                        GameMenuStatePrettyName(snap.menuState),
                        dynres::DynResModeName(cfgCopy.mode));
        }

        step = g_dynRes.Update(in, cfgCopy);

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

        const std::uint64_t nowMs = ::GetTickCount64();
        if (forceLog ||
            (cfgCopy.telemetryLogSec > 0U &&
             (nowMs - g_lastTelemetryTick) >= static_cast<std::uint64_t>(cfgCopy.telemetryLogSec) * 1000ULL)) {
            teleSnap = g_dynRes.ConsumeTelemetry();
            FlushTelemetryLog(cfgCopy, teleSnap, snap.menuState, step.effectiveTargetFps, engineCap,
                              step.waitingForFpsCap, snap.vpW, snap.vpH, snap.curApplied, nowMs, frameNow);
        }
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
        g_lastTelemetryTick  = ::GetTickCount64();
        g_lastTelemetryFrame = 0ULL;
        g_lastFreshEndTs     = 0ULL;
        g_hasMenuState        = false;
        g_lastMenuState       = dynres::GameMenuDynResState::Off;
        g_loggedUnlimitedHint = false;
    }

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

    if (!dynres::hook::FinalizeAndInstallAll()) {
        dynres::Log("ERROR: FinalizeAndInstallAll failed");
        dynres::hook::RemoveAllHooks();
        return false;
    }

    char k1[16]{}, k2[16]{}, k3[16]{};
    std::lock_guard<std::mutex> lk(g_stateMx);
    dynres::Log("READY: 1 hook active (%s @ RVA 0x%08X) | Toggle=%s CycleMode=%s Reload/Stats=%s",
                hookSpec.name, hookSpec.rva,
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
        dynres::hook::RemoveAllHooks();
        dynres::Log("mhw_dynres unloaded");
        dynres::CloseLog();
    }
    return TRUE;
}
