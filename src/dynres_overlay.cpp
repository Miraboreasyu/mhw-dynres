#include "dynres_overlay.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "mhw_overlay_api.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dynres::overlay {
namespace {

HostBridge             g_bridge{};
std::atomic<bool>      g_initialized{false};
std::atomic<bool>      g_shuttingDown{false};
std::atomic<bool>      g_acquired{false};
std::atomic<uint32_t>  g_acquirePollCounter{0U};

HMODULE                g_overlayMod   = nullptr;
const MhwOverlayApi*   g_api          = nullptr;
MhwOverlayTabHandle    g_tabHandle    = MHW_OVERLAY_INVALID_HANDLE;
MhwOverlayLayerHandle  g_layerHandle  = MHW_OVERLAY_INVALID_HANDLE;

struct TabFeedbackState {
    char  message[96]{};
    bool  isError = false;
    float timer   = 0.0f;
};

TabFeedbackState g_feedback{};

constexpr const char* kModeLabels[5] = {
    "Menu (Follow Game)",
    "Dynamic (Always On)",
    "Fixed 85%",
    "Fixed 75%",
    "Fixed (Custom)"
};

const char* MenuQualityShortName(GameMenuDynResState s) noexcept {
    switch (s) {
        case GameMenuDynResState::PrioritizeResolution: return "Variable (Prioritize Res.)";
        case GameMenuDynResState::PrioritizeFramerate:  return "Variable (Prioritize FPS)";
        case GameMenuDynResState::Off:
        default:                                        return "Static / Off";
    }
}

MhwOvlCol32 ScaleTextColor(float scale) noexcept {
    if (scale >= 0.99f) return MHW_OVL_COL32(115, 232, 155, 255);
    if (scale >= 0.80f) return MHW_OVL_COL32(248, 206, 92, 255);
    return MHW_OVL_COL32(248, 138, 86, 255);
}

MhwOvlCol32 StatusDotColor(const LiveStats& s, uint8_t alpha) noexcept {
    if (!s.enabled) {
        return MHW_OVL_COL32(150, 156, 168, alpha);
    }
    if (s.waitingForFpsCap) {
        return MHW_OVL_COL32(238, 188, 72, alpha);
    }
    if (!s.controllerActive) {
        return MHW_OVL_COL32(118, 178, 224, alpha);
    }
    if (s.currentScale >= 0.99f) {
        return MHW_OVL_COL32(82, 224, 132, alpha);
    }
    if (s.currentScale >= 0.80f) {
        return MHW_OVL_COL32(248, 202, 76, alpha);
    }
    return MHW_OVL_COL32(246, 128, 74, alpha);
}

MhwOvlCol32 GpuLoadColor(float gpuMs, float budgetMs, float recoverPct, float dropPct) noexcept {
    if (!(budgetMs > 0.0f) || !(gpuMs > 0.0f)) {
        return MHW_OVL_COL32(180, 188, 200, 255);
    }
    const float pct = (gpuMs / budgetMs) * 100.0f;
    if (pct >= dropPct) {
        return MHW_OVL_COL32(245, 112, 92, 255);
    }
    if (pct >= recoverPct) {
        return MHW_OVL_COL32(246, 202, 84, 255);
    }
    return MHW_OVL_COL32(96, 222, 140, 255);
}

void SetFeedback(const char* msg, bool isError) noexcept {
    if (!msg) return;
    std::snprintf(g_feedback.message, sizeof(g_feedback.message), "%s", msg);
    g_feedback.isError = isError;
    g_feedback.timer   = 2.6f;
}

void DrawDynResTabImpl(const MhwOverlayTabCtx* ctx) {
    if (!ctx || !ctx->api || !ctx->api->ui || !g_bridge.getState) return;
    const MhwOverlayUiApi* ui = ctx->api->ui;

    Config cfg{};
    LiveStats stats{};
    g_bridge.getState(cfg, stats);

    const float uiScale = (ctx->display.uiScale > 0.1f) ? ctx->display.uiScale : 1.0f;
    const float dt      = (ctx->display.deltaSec > 0.0f && ctx->display.deltaSec < 0.5f)
                              ? ctx->display.deltaSec
                              : (1.0f / 60.0f);
    if (g_feedback.timer > 0.0f) {
        g_feedback.timer = std::max(0.0f, g_feedback.timer - dt);
    }

    const float availW = ui->GetContentRegionAvail().x;
    const float ctrlW  = std::clamp(availW * 0.55f, 100.0f, 210.0f * uiScale);

    // ---- 1. Header Status Pill + Resolution Summary ----
    if (!stats.enabled) {
        ui->StatusPill("DISABLED",
                       MHW_OVL_COL32(78, 42, 46, 220),
                       MHW_OVL_COL32(180, 96, 102, 255),
                       MHW_OVL_COL32(242, 200, 204, 255));
    } else if (stats.waitingForFpsCap) {
        ui->StatusPill("STANDBY",
                       MHW_OVL_COL32(84, 66, 24, 220),
                       MHW_OVL_COL32(236, 186, 68, 255),
                       MHW_OVL_COL32(252, 228, 152, 255));
    } else if (!stats.controllerActive) {
        ui->StatusPill("IDLE (MENU)",
                       MHW_OVL_COL32(34, 54, 78, 220),
                       MHW_OVL_COL32(110, 168, 218, 255),
                       MHW_OVL_COL32(204, 228, 248, 255));
    } else {
        ui->StatusPill("ACTIVE",
                       MHW_OVL_COL32(26, 76, 48, 220),
                       MHW_OVL_COL32(86, 216, 134, 255),
                       MHW_OVL_COL32(198, 250, 216, 255));
    }

    ui->SameLine(0.0f, 8.0f * uiScale);
    const int scalePctInt = static_cast<int>(std::lround(stats.currentScale * 100.0f));
    char hdrRes[64]{};
    if (stats.vpW > 0U && stats.vpH > 0U) {
        std::snprintf(hdrRes, sizeof(hdrRes), "%d%% (%ux%u)", scalePctInt, stats.scaledW, stats.scaledH);
    } else {
        std::snprintf(hdrRes, sizeof(hdrRes), "%d%%", scalePctInt);
    }
    ui->TextColored(ScaleTextColor(stats.currentScale), hdrRes);

    // ---- 2. Live Telemetry (Top of Tab for Pinned Read-Only Monitoring) ----
    ui->SeparatorText("Live Telemetry");

    const uint32_t tblFlags = kMhwOvlTableRowBg |
                              kMhwOvlTableSizingStretchProp |
                              kMhwOvlTableNoHostExtendX;
    if (ui->BeginTable("dynres_live_tbl", 2, tblFlags, MhwOvlVec2{0.0f, 0.0f})) {
        ui->TableSetupColumn("Key", kMhwOvlTableColWidthFixed, 68.0f * uiScale);
        ui->TableSetupColumn("Val", kMhwOvlTableColWidthStretch, 1.0f);

        // Scale & Resolution
        ui->TableNextRow(0.0f);
        ui->TableNextColumn();
        ui->TextDisabled("Render");
        ui->TableNextColumn();
        char valBuf[128]{};
        if (stats.vpW > 0U && stats.vpH > 0U) {
            if (stats.casActive) {
                std::snprintf(valBuf, sizeof(valBuf), "%.1f%% (CAS)  %ux%u / %ux%u",
                              stats.currentScale * 100.0f,
                              stats.scaledW, stats.scaledH,
                              stats.vpW, stats.vpH);
            } else if (stats.scaledW != stats.vpW || stats.scaledH != stats.vpH) {
                std::snprintf(valBuf, sizeof(valBuf), "%.1f%%  %ux%u / %ux%u",
                              stats.currentScale * 100.0f,
                              stats.scaledW, stats.scaledH,
                              stats.vpW, stats.vpH);
            } else {
                std::snprintf(valBuf, sizeof(valBuf), "%.1f%%  %ux%u (Native)",
                              stats.currentScale * 100.0f,
                              stats.vpW, stats.vpH);
            }
        } else {
            std::snprintf(valBuf, sizeof(valBuf), "%.1f%%", stats.currentScale * 100.0f);
        }
        ui->TextColored(ScaleTextColor(stats.currentScale), valBuf);

        // FPS & Target
        ui->TableNextRow(0.0f);
        ui->TableNextColumn();
        ui->TextDisabled("FPS");
        ui->TableNextColumn();
        if (cfg.mode == DynResMode::Fixed85 || cfg.mode == DynResMode::Fixed75 || cfg.mode == DynResMode::FixedCustom) {
            std::snprintf(valBuf, sizeof(valBuf), "%.1f fps  (Fixed)", stats.currentFps);
        } else if (stats.effectiveTargetFps >= 30.0f) {
            std::snprintf(valBuf, sizeof(valBuf), "%.1f fps  (Tgt %.0f / %.1fms)",
                          stats.currentFps, stats.effectiveTargetFps, 1000.0f / stats.effectiveTargetFps);
        } else if (stats.waitingForFpsCap) {
            std::snprintf(valBuf, sizeof(valBuf), "%.1f fps  (No Limit Standby)", stats.currentFps);
        } else {
            std::snprintf(valBuf, sizeof(valBuf), "%.1f fps  (Cap %.0f)", stats.currentFps, stats.engineFpsCap);
        }
        ui->Text(valBuf);

        // GPU Timing (EMA / Avg / Max)
        ui->TableNextRow(0.0f);
        ui->TableNextColumn();
        ui->TextDisabled("GPU ms");
        ui->TableNextColumn();
        if (stats.hasValidGpu) {
            std::snprintf(valBuf, sizeof(valBuf), "EMA %.1f | Avg %.1f | Max %.1f",
                          stats.emaGpuMs, stats.avgGpuMs, stats.maxGpuMs);
            const float budgetMs = (stats.effectiveTargetFps >= 30.0f) ? (1000.0f / stats.effectiveTargetFps) : 0.0f;
            ui->TextColored(GpuLoadColor(stats.emaGpuMs, budgetMs, cfg.recoverThresholdPct, cfg.dropThresholdPct), valBuf);
        } else {
            ui->TextDisabled("Waiting for GPU timestamp...");
        }

        // Source / Lag
        ui->TableNextRow(0.0f);
        ui->TableNextColumn();
        ui->TextDisabled("Timing");
        ui->TableNextColumn();
        if (stats.usedFreshD3D12) {
            std::snprintf(valBuf, sizeof(valBuf), "DX12 Ring (lag %uF)", stats.gpuLagFrames);
        } else {
            std::snprintf(valBuf, sizeof(valBuf), "Engine Ring (~%uF, Med5)", stats.gpuLagFrames);
        }
        ui->TextDisabled(valBuf);

        // Scale Events
        ui->TableNextRow(0.0f);
        ui->TableNextColumn();
        ui->TextDisabled("Events");
        ui->TableNextColumn();
        std::snprintf(valBuf, sizeof(valBuf), "Drops %llu (Sev %llu) | Rec %llu | Min %.0f%%",
                      static_cast<unsigned long long>(stats.totalDrops),
                      static_cast<unsigned long long>(stats.totalSevereDrops),
                      static_cast<unsigned long long>(stats.totalRecovers),
                      stats.sessionMinScale * 100.0f);
        ui->Text(valBuf);

        ui->EndTable();
    }

    // Compact live progress bars
    char scaleBarLabel[64]{};
    std::snprintf(scaleBarLabel, sizeof(scaleBarLabel), "Scale %d%%", scalePctInt);
    ui->ProgressBar(std::clamp(stats.currentScale, 0.0f, 1.0f),
                    MhwOvlVec2{-1.0f, 0.0f},
                    scaleBarLabel,
                    ScaleTextColor(stats.currentScale));

    if (stats.effectiveTargetFps >= 30.0f && stats.hasValidGpu) {
        const float budgetMs = 1000.0f / stats.effectiveTargetFps;
        const float loadFrac = std::clamp(stats.emaGpuMs / budgetMs, 0.0f, 1.0f);
        const int   loadPct  = static_cast<int>(std::lround((stats.emaGpuMs / budgetMs) * 100.0f));
        char gpuBarLabel[64]{};
        std::snprintf(gpuBarLabel, sizeof(gpuBarLabel), "GPU %.1f / %.1f ms (%d%%)",
                      stats.emaGpuMs, budgetMs, loadPct);
        ui->ProgressBar(loadFrac,
                        MhwOvlVec2{-1.0f, 0.0f},
                        gpuBarLabel,
                        GpuLoadColor(stats.emaGpuMs, budgetMs, cfg.recoverThresholdPct, cfg.dropThresholdPct));
    }

    // ---- 3. Core Controls ----
    ui->SeparatorText("Controls");

    bool cfgDirty = false;
    const char* logReason = nullptr;

    if (ui->Checkbox("Enable DynRes", &cfg.enabled)) {
        cfgDirty  = true;
        logReason = cfg.enabled ? "overlay: enabled" : "overlay: disabled (restoring 1.00)";
    }

    int32_t modeIdx = static_cast<int32_t>(cfg.mode);
    if (modeIdx < 0 || modeIdx > 4) modeIdx = 0;
    ui->SetNextItemWidth(ctrlW);
    if (ui->Combo("Mode", &modeIdx, kModeLabels, 5)) {
        cfg.mode  = static_cast<DynResMode>(modeIdx);
        cfgDirty  = true;
        logReason = "overlay: changed mode";
    }
    if (cfg.mode == DynResMode::Menu) {
        char menuHint[96]{};
        std::snprintf(menuHint, sizeof(menuHint), "In-Game Quality: %s", MenuQualityShortName(stats.menuState));
        ui->TextDisabled(menuHint);
        if (stats.casActive && stats.menuState == GameMenuDynResState::Off) {
            ui->TextDisabled("CAS locks menu to High; use Dynamic mode to scale");
        }
    }

    // Target FPS: 0 = Auto (Game Cap), 30..240 = Explicit
    const int32_t prevTargetFps = (cfg.targetFps >= 30.0f) ? static_cast<int32_t>(std::lround(cfg.targetFps)) : 0;
    int32_t targetFpsInt = prevTargetFps;
    const char* targetFmt = (targetFpsInt == 0) ? "Auto (Game Cap)" : "%d FPS";
    ui->SetNextItemWidth(ctrlW);
    if (ui->SliderInt("Target FPS", &targetFpsInt, 0, 240, targetFmt)) {
        if (targetFpsInt > 0 && targetFpsInt < 30) {
            targetFpsInt = (prevTargetFps == 0) ? 30 : 0;
        }
        cfg.targetFps = static_cast<float>(targetFpsInt);
        cfgDirty = true;
    }

    // Min / Max / Fixed Scale sliders (displayed as integer %, backed by 0.50..1.00 float)
    float minPct = cfg.minScale * 100.0f;
    ui->SetNextItemWidth(ctrlW);
    if (ui->SliderFloat("Min Scale", &minPct, 50.0f, 100.0f, "%.0f%%")) {
        cfg.minScale = std::round(minPct) * 0.01f;
        if (cfg.maxScale < cfg.minScale) cfg.maxScale = cfg.minScale;
        cfgDirty = true;
    }

    if (cfg.mode == DynResMode::Menu) {
        float minResPct = cfg.minScaleResolution * 100.0f;
        ui->SetNextItemWidth(ctrlW);
        if (ui->SliderFloat("Min Scale (Res)", &minResPct, 50.0f, 100.0f, "%.0f%%")) {
            cfg.minScaleResolution = std::round(minResPct) * 0.01f;
            if (cfg.maxScale < cfg.minScaleResolution) cfg.maxScale = cfg.minScaleResolution;
            cfgDirty = true;
        }
    }

    float maxPct = cfg.maxScale * 100.0f;
    ui->SetNextItemWidth(ctrlW);
    if (ui->SliderFloat("Max Scale", &maxPct, 50.0f, 100.0f, "%.0f%%")) {
        cfg.maxScale = std::round(maxPct) * 0.01f;
        if (cfg.minScale > cfg.maxScale) cfg.minScale = cfg.maxScale;
        if (cfg.minScaleResolution > cfg.maxScale) cfg.minScaleResolution = cfg.maxScale;
        cfgDirty = true;
    }

    float fixedPct = cfg.fixedScale * 100.0f;
    ui->SetNextItemWidth(ctrlW);
    if (ui->SliderFloat("Fixed Scale", &fixedPct, 50.0f, 100.0f, "%.0f%%")) {
        cfg.fixedScale = std::round(fixedPct) * 0.01f;
        cfgDirty = true;
    }

    // ---- 4. HUD & INI Persistence ----
    ui->SeparatorText("HUD & Config");

    const bool hasLayerVisRead = (ctx->api->layers &&
                                  ctx->api->layers->IsLayerVisible &&
                                  g_layerHandle != MHW_OVERLAY_INVALID_HANDLE);
    bool showPillUi = hasLayerVisRead
        ? ctx->api->layers->IsLayerVisible(g_layerHandle)
        : cfg.showHudPill;
    if (ui->Checkbox("Show Corner HUD Pill", &showPillUi)) {
        cfg.showHudPill = showPillUi;
        cfgDirty        = true;
        if (ctx->api->layers &&
            ctx->api->layers->SetLayerVisible &&
            g_layerHandle != MHW_OVERLAY_INVALID_HANDLE) {
            ctx->api->layers->SetLayerVisible(g_layerHandle, showPillUi);
        }
        logReason = cfg.showHudPill ? "overlay: HUD pill ON" : "overlay: HUD pill OFF";
    }

    if (ui->Button("Save INI", MhwOvlVec2{0.0f, 0.0f})) {
        if (hasLayerVisRead) {
            cfg.showHudPill = showPillUi;
        }
        FinalizeConfigBounds(cfg);
        if (g_bridge.applyConfig) {
            g_bridge.applyConfig(cfg, nullptr);
        }
        const bool ok = g_bridge.saveIni ? g_bridge.saveIni(cfg) : false;
        SetFeedback(ok ? "Saved mhw_dynres.ini" : "Failed to save mhw_dynres.ini", !ok);
    }
    ui->SameLine(0.0f, 6.0f * uiScale);
    if (ui->Button("Reload INI", MhwOvlVec2{0.0f, 0.0f})) {
        if (g_bridge.reloadIni) {
            const bool prevIniShowHud = cfg.showHudPill;
            Config reloaded{};
            if (g_bridge.reloadIni(reloaded)) {
                cfg = reloaded;
                if (reloaded.showHudPill != prevIniShowHud) {
                    SyncHudLayerVisibility(cfg.showHudPill);
                }
                SetFeedback("Reloaded mhw_dynres.ini", false);
            } else {
                SetFeedback("Reload failed", true);
            }
        }
    }
    ui->SameLineOrWrap(92.0f * uiScale, false);
    if (ui->Button("Reset Stats", MhwOvlVec2{0.0f, 0.0f})) {
        if (g_bridge.resetStats) {
            g_bridge.resetStats();
            SetFeedback("Session stats reset", false);
        }
    }

    if (g_feedback.timer > 0.0f && g_feedback.message[0] != '\0') {
        const MhwOvlCol32 col = g_feedback.isError
            ? MHW_OVL_COL32(246, 118, 112, 255)
            : MHW_OVL_COL32(118, 232, 156, 255);
        ui->TextColored(col, g_feedback.message);
    }

    // ---- 5. Advanced Tuning (Collapsed by Default) ----
    if (ui->CollapsingHeader("Advanced Tuning", kMhwOvlTreeNodeNone)) {
        ui->SetNextItemWidth(ctrlW);
        if (ui->SliderFloat("Drop Thr.", &cfg.dropThresholdPct, 70.0f, 99.0f, "%.0f%%")) {
            cfg.dropThresholdPct = std::round(cfg.dropThresholdPct);
            cfgDirty = true;
        }
        ui->SetNextItemWidth(ctrlW);
        if (ui->SliderFloat("Recover Thr.", &cfg.recoverThresholdPct, 50.0f, 95.0f, "%.0f%%")) {
            cfg.recoverThresholdPct = std::round(cfg.recoverThresholdPct);
            cfgDirty = true;
        }
        ui->SetNextItemWidth(ctrlW);
        if (ui->SliderFloat("Severe Thr.", &cfg.severeThresholdPct, 100.0f, 200.0f, "%.0f%%")) {
            cfg.severeThresholdPct = std::round(cfg.severeThresholdPct);
            cfgDirty = true;
        }

        float maxDropPct = cfg.maxDropStep * 100.0f;
        ui->SetNextItemWidth(ctrlW);
        if (ui->SliderFloat("Max Drop Step", &maxDropPct, 2.0f, 25.0f, "%.0f%%")) {
            cfg.maxDropStep = std::round(maxDropPct) * 0.01f;
            cfgDirty = true;
        }

        float recStepPct = cfg.recoverStep * 100.0f;
        ui->SetNextItemWidth(ctrlW);
        if (ui->SliderFloat("Recover Step", &recStepPct, 1.0f, 10.0f, "%.0f%%")) {
            cfg.recoverStep = std::round(recStepPct) * 0.01f;
            cfgDirty = true;
        }

        float sevDropPct = cfg.severeMaxDropStep * 100.0f;
        ui->SetNextItemWidth(ctrlW);
        if (ui->SliderFloat("Severe Step", &sevDropPct, 4.0f, 35.0f, "%.0f%%")) {
            cfg.severeMaxDropStep = std::round(sevDropPct) * 0.01f;
            cfgDirty = true;
        }

        int32_t dropConfirm = static_cast<int32_t>(cfg.dropConfirmFrames);
        ui->SetNextItemWidth(ctrlW);
        if (ui->SliderInt("Drop Confirm", &dropConfirm, 1, 15, "%d F")) {
            cfg.dropConfirmFrames = static_cast<std::uint32_t>(dropConfirm);
            cfgDirty = true;
        }

        int32_t dropCool = static_cast<int32_t>(cfg.dropCooldownFrames);
        ui->SetNextItemWidth(ctrlW);
        if (ui->SliderInt("Drop Cooldown", &dropCool, 2, 30, "%d F")) {
            cfg.dropCooldownFrames = static_cast<std::uint32_t>(dropCool);
            cfgDirty = true;
        }

        int32_t recCool = static_cast<int32_t>(cfg.recoverCooldownFrames);
        ui->SetNextItemWidth(ctrlW);
        if (ui->SliderInt("Rec. Cooldown", &recCool, 4, 180, "%d F")) {
            cfg.recoverCooldownFrames = static_cast<std::uint32_t>(recCool);
            cfgDirty = true;
        }

        int32_t logSec = static_cast<int32_t>(cfg.telemetryLogSec);
        ui->SetNextItemWidth(ctrlW);
        if (ui->SliderInt("Log Interval", &logSec, 0, 300, (logSec == 0) ? "Manual" : "%d s")) {
            cfg.telemetryLogSec = static_cast<std::uint32_t>(logSec);
            cfgDirty = true;
        }
    }

    if (cfgDirty) {
        FinalizeConfigBounds(cfg);
        if (g_bridge.applyConfig) {
            g_bridge.applyConfig(cfg, logReason);
        }
    }

    // ---- 6. Hotkey Coexistence Footer ----
    ui->Separator();
    char kToggle[16]{};
    char kCycle[16]{};
    char kReload[16]{};
    VirtualKeyShortLabel(cfg.vkTogglePlugin, kToggle);
    VirtualKeyShortLabel(cfg.vkCycleMode, kCycle);
    VirtualKeyShortLabel(cfg.vkReloadIni, kReload);

    if (cfg.vkCycleMode == kOverlayPanelDefaultVk) {
        ui->PushStyleColor(kMhwOvlColText, MHW_OVL_COL32(236, 198, 108, 255));
        ui->TextWrapped("Mode hotkey managed via DynRes tab (F10 opens Overlay)");
        ui->PopStyleColor(1);

        char hkLine[96]{};
        std::snprintf(hkLine, sizeof(hkLine), "Hotkeys: Toggle=%s | Reload/Log=%s", kToggle, kReload);
        ui->TextDisabled(hkLine);
    } else {
        char hkLine[128]{};
        std::snprintf(hkLine, sizeof(hkLine), "Hotkeys: Toggle=%s | Cycle=%s | Reload=%s", kToggle, kCycle, kReload);
        ui->TextDisabled(hkLine);
    }
}

void DrawDynResHudImpl(const MhwOverlayFrameCtx* ctx) {
    if (!ctx || !ctx->api || !ctx->api->ui || !g_bridge.getState) return;
    const MhwOverlayUiApi* ui = ctx->api->ui;
    if (!ui->BeginHudWidget || !ui->EndHudWidget) return;

    Config cfg{};
    LiveStats stats{};
    g_bridge.getState(cfg, stats);
    // Layer visibility is owned solely by mhw_overlay's layer registry (`dynres.hud`).

    const float uiScale = (ctx->display.uiScale > 0.1f) ? ctx->display.uiScale : 1.0f;
    const float screenW = (ctx->display.width > 0U) ? static_cast<float>(ctx->display.width) : 1920.0f;
    const float margin  = 12.0f * uiScale;
    const MhwOvlVec2 pos   = { screenW - margin, margin };
    const MhwOvlVec2 pivot = { 1.0f, 0.0f };

    if (ui->BeginHudWidget("dynres_pill", pos, pivot, 0.68f, MHW_OVL_HUD_COMPACT_PADDING)) {
        const float opacity  = std::clamp(ctx->layerOpacity, 0.0f, 1.0f);
        const uint8_t alpha8 = static_cast<uint8_t>(std::lround(opacity * 255.0f));
        const float fontSize = ui->GetFontSize();
        const float dotRad   = std::max(3.5f, fontSize * 0.25f);
        const float dotStep  = dotRad * 2.0f + 6.0f * uiScale;

        const MhwOvlVec2 cur = ui->GetCursorScreenPos();
        if (ctx->api->draw && ctx->api->draw->AddCircleFilled) {
            ctx->api->draw->AddCircleFilled(
                kMhwOverlayDrawTargetWindow,
                MhwOvlVec2{ cur.x + dotRad, cur.y + fontSize * 0.50f },
                dotRad,
                StatusDotColor(stats, alpha8),
                12);
        }

        char pillText[128]{};
        FormatHudPillText(stats, pillText, sizeof(pillText));
        ui->Indent(dotStep);
        ui->Text(pillText);
        ui->Unindent(dotStep);

        ui->EndHudWidget();
    }
}

void MHW_OVERLAY_CALL OnDrawDynResTab(const MhwOverlayTabCtx* ctx, void*) {
    if (g_shuttingDown.load(std::memory_order_acquire)) return;
    try {
        DrawDynResTabImpl(ctx);
    } catch (...) {}
}

void MHW_OVERLAY_CALL OnRenderDynResHud(const MhwOverlayFrameCtx* ctx, void*) {
    if (g_shuttingDown.load(std::memory_order_acquire)) return;
    try {
        DrawDynResHudImpl(ctx);
    } catch (...) {}
}

bool TryAcquireNow(bool initialShowHudPill) noexcept {
    if (g_shuttingDown.load(std::memory_order_acquire)) return false;
    if (g_acquired.load(std::memory_order_acquire)) return true;

    HMODULE mod = ::GetModuleHandleW(MHW_OVERLAY_DLL_NAME_W);
    if (!mod) return false;

    const MhwOverlayApi* api = MhwOverlay_TryAcquire();
    if (!api || !api->layers || !api->layers->RegisterTab || !api->layers->RegisterLayer) {
        return false;
    }

    MhwOverlayTabDesc tabDesc{};
    tabDesc.structSize = static_cast<uint32_t>(sizeof(MhwOverlayTabDesc));
    tabDesc.id         = "dynres.main";
    tabDesc.ownerMod   = "mhw_dynres";
    tabDesc.label      = "DynRes";
    tabDesc.sortOrder  = 30;
    tabDesc.onDrawTab  = &OnDrawDynResTab;
    tabDesc.userData   = nullptr;

    MhwOverlayTabHandle tabH = api->layers->RegisterTab(&tabDesc);
    if (tabH == MHW_OVERLAY_INVALID_HANDLE) {
        return false;
    }

    MhwOverlayLayerDesc layerDesc{};
    layerDesc.structSize  = static_cast<uint32_t>(sizeof(MhwOverlayLayerDesc));
    layerDesc.id          = "dynres.hud";
    layerDesc.ownerMod    = "mhw_dynres";
    layerDesc.displayName = "DynRes Status Pill";
    layerDesc.bucket      = kMhwOverlayBucketHud;
    layerDesc.zOrder      = 30;
    layerDesc.flags       = ComputeHudLayerFlags(initialShowHudPill);
    layerDesc.onRender    = &OnRenderDynResHud;
    layerDesc.userData    = nullptr;

    MhwOverlayLayerHandle layerH = api->layers->RegisterLayer(&layerDesc);

    g_overlayMod  = mod;
    g_api         = api;
    g_tabHandle   = tabH;
    g_layerHandle = layerH;
    g_acquired.store(true, std::memory_order_release);

    const bool effectiveHudVis =
        (layerH != MHW_OVERLAY_INVALID_HANDLE && api->layers->IsLayerVisible)
            ? api->layers->IsLayerVisible(layerH)
            : initialShowHudPill;

    dynres::Log("overlay: acquired mhw_overlay.dll (abi=%u build=%u tab=%llu layer=%llu hudVis=%d iniShowHud=%d)",
                api->abiVersion,
                api->runtimeBuild,
                static_cast<unsigned long long>(tabH),
                static_cast<unsigned long long>(layerH),
                effectiveHudVis ? 1 : 0,
                initialShowHudPill ? 1 : 0);
    return true;
}

} // namespace

bool ShouldSuppressRawHotkey(int vk, bool overlayActive, bool overlayCapturingKeyboard) noexcept {
    if (vk <= 0 || vk >= 256) return true;
    if (overlayCapturingKeyboard) return true;
    if (overlayActive && vk == kOverlayPanelDefaultVk) return true;
    return false;
}

std::uint32_t ComputeHudLayerFlags(bool showHudPill) noexcept {
    std::uint32_t flags = kMhwOverlayLayerFlagHideInCleanShot |
                          kMhwOverlayLayerFlagAllowOpacity;
    if (showHudPill) {
        flags |= kMhwOverlayLayerFlagVisibleByDefault;
    }
    return flags;
}

void FormatHudPillText(const LiveStats& stats, char* outBuf, std::size_t bufCap) noexcept {
    if (!outBuf || bufCap == 0U) return;

    const int scalePct = static_cast<int>(std::lround(stats.currentScale * 100.0f));
    const bool hasRes  = (stats.vpW > 0U && stats.vpH > 0U);
    const std::uint32_t dispW = (stats.scaledW > 0U) ? stats.scaledW : stats.vpW;
    const std::uint32_t dispH = (stats.scaledH > 0U) ? stats.scaledH : stats.vpH;

    char left[80]{};
    if (!stats.enabled) {
        if (hasRes) {
            std::snprintf(left, sizeof(left), "DynRes OFF (%ux%u)", stats.vpW, stats.vpH);
        } else {
            std::snprintf(left, sizeof(left), "DynRes OFF");
        }
    } else if (stats.waitingForFpsCap) {
        if (hasRes) {
            std::snprintf(left, sizeof(left), "DynRes STBY %d%% (%ux%u)", scalePct, dispW, dispH);
        } else {
            std::snprintf(left, sizeof(left), "DynRes STBY %d%%", scalePct);
        }
    } else if (!stats.controllerActive) {
        if (hasRes) {
            std::snprintf(left, sizeof(left), "DynRes IDLE %d%% (%ux%u)", scalePct, dispW, dispH);
        } else {
            std::snprintf(left, sizeof(left), "DynRes IDLE %d%%", scalePct);
        }
    } else {
        if (hasRes) {
            std::snprintf(left, sizeof(left), "DynRes %d%% (%ux%u)", scalePct, dispW, dispH);
        } else {
            std::snprintf(left, sizeof(left), "DynRes %d%%", scalePct);
        }
    }

    if (stats.hasValidGpu && std::isfinite(stats.emaGpuMs) && stats.emaGpuMs > 0.0f) {
        std::snprintf(outBuf, bufCap, "%s | GPU %.1fms", left, stats.emaGpuMs);
    } else {
        std::snprintf(outBuf, bufCap, "%s | GPU --.-ms", left);
    }
}

void Initialize(const HostBridge& bridge) noexcept {
    g_bridge = bridge;
    g_shuttingDown.store(false, std::memory_order_release);
    g_acquirePollCounter.store(0U, std::memory_order_relaxed);
    g_initialized.store(true, std::memory_order_release);
}

void TickLazyAcquire(bool initialShowHudPill) noexcept {
    if (!g_initialized.load(std::memory_order_acquire) ||
        g_shuttingDown.load(std::memory_order_acquire) ||
        g_acquired.load(std::memory_order_acquire)) {
        return;
    }
    const uint32_t tick = g_acquirePollCounter.fetch_add(1U, std::memory_order_relaxed);
    if ((tick % 30U) != 0U) {
        return;
    }
    TryAcquireNow(initialShowHudPill);
}

void SyncHudLayerVisibility(bool visible) noexcept {
    if (!g_acquired.load(std::memory_order_acquire) ||
        g_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    const MhwOverlayApi* api = g_api;
    const MhwOverlayLayerHandle h = g_layerHandle;
    if (!api || !api->layers || !api->layers->SetLayerVisible || h == MHW_OVERLAY_INVALID_HANDLE) {
        return;
    }
    if (::GetModuleHandleW(MHW_OVERLAY_DLL_NAME_W) != g_overlayMod) {
        return;
    }
    api->layers->SetLayerVisible(h, visible);
}

bool IsOverlayAcquired() noexcept {
    return g_acquired.load(std::memory_order_acquire);
}

bool IsOverlayCapturingKeyboard() noexcept {
    if (!g_acquired.load(std::memory_order_acquire) ||
        g_shuttingDown.load(std::memory_order_acquire)) {
        return false;
    }
    const MhwOverlayApi* api = g_api;
    if (!api || !api->input || !api->input->IsCapturingKeyboard) {
        return false;
    }
    if (::GetModuleHandleW(MHW_OVERLAY_DLL_NAME_W) != g_overlayMod) {
        return false;
    }
    return api->input->IsCapturingKeyboard();
}

void Shutdown() noexcept {
    g_shuttingDown.store(true, std::memory_order_release);
    if (!g_acquired.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    const MhwOverlayApi* api = g_api;
    const MhwOverlayTabHandle tabH = g_tabHandle;
    const MhwOverlayLayerHandle layerH = g_layerHandle;
    const HMODULE expectedMod = g_overlayMod;

    g_api         = nullptr;
    g_tabHandle   = MHW_OVERLAY_INVALID_HANDLE;
    g_layerHandle = MHW_OVERLAY_INVALID_HANDLE;
    g_overlayMod  = nullptr;

    if (api && api->layers && expectedMod && ::GetModuleHandleW(MHW_OVERLAY_DLL_NAME_W) == expectedMod) {
        if (layerH != MHW_OVERLAY_INVALID_HANDLE && api->layers->UnregisterLayer) {
            api->layers->UnregisterLayer(layerH);
        }
        if (tabH != MHW_OVERLAY_INVALID_HANDLE && api->layers->UnregisterTab) {
            api->layers->UnregisterTab(tabH);
        }
        dynres::Log("overlay: unregistered DynRes tab & HUD layer cleanly");
    }
}

} // namespace dynres::overlay
