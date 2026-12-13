// ============================================================================
//  Offline Regression & Binary Verification Suite for `mhw_dynres`
// ============================================================================
#include "dynres_config.h"
#include "dynres_controller.h"
#include "dynres_hook.h"
#include "dynres_overlay.h"
#include "mhw_addresses.h"
#include "mhw_overlay_api.h"

#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

namespace {

int g_pass = 0;
int g_fail = 0;

#define EXPECT_TRUE(cond)                                                          \
    do {                                                                           \
        if (cond) {                                                                \
            ++g_pass;                                                              \
        } else {                                                                   \
            ++g_fail;                                                              \
            std::printf("FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                          \
    } while (0)

#define EXPECT_EQ(a, b)                                                            \
    do {                                                                           \
        if ((a) == (b)) {                                                          \
            ++g_pass;                                                              \
        } else {                                                                   \
            ++g_fail;                                                              \
            std::printf("FAIL [%s:%d]: %s != %s (%lld vs %lld)\n",                \
                        __FILE__, __LINE__, #a, #b,                                \
                        static_cast<long long>(a), static_cast<long long>(b));     \
        }                                                                          \
    } while (0)

#define EXPECT_NEAR(a, b, eps)                                                     \
    do {                                                                           \
        const double va = static_cast<double>(a);                                  \
        const double vb = static_cast<double>(b);                                  \
        if (std::fabs(va - vb) <= static_cast<double>(eps)) {                      \
            ++g_pass;                                                              \
        } else {                                                                   \
            ++g_fail;                                                              \
            std::printf("FAIL [%s:%d]: %s != %s (%.4f vs %.4f)\n",                 \
                        __FILE__, __LINE__, #a, #b, va, vb);                       \
        }                                                                          \
    } while (0)

void TestProloguesAgainstTextBin() {
    const char* textPath = std::getenv("MHW_TEXT_BIN");
    if (!textPath || textPath[0] == '\0') {
        std::printf("[SKIP] MHW_TEXT_BIN not set; skipping 15.23 .text prologue check\n");
        return;
    }

    FILE* f = std::fopen(textPath, "rb");
    EXPECT_TRUE(f != nullptr);
    if (!f) return;

    constexpr std::uint64_t kTextBaseRva = 0x1000ULL;
    std::size_t verified = 0U;
    for (std::size_t i = 0U; i < dynres::addr::kPrologueCheckCount; ++i) {
        const auto& sp = dynres::addr::kPrologueChecks[i];
        if (sp.rva < kTextBaseRva) {
            EXPECT_TRUE(false);
            continue;
        }
        const long fileOff = static_cast<long>(sp.rva - kTextBaseRva);
        EXPECT_TRUE(std::fseek(f, fileOff, SEEK_SET) == 0);
        std::uint8_t buf[16]{};
        EXPECT_TRUE(std::fread(buf, 1, 16, f) == 16U);
        const bool match = (std::memcmp(buf, sp.prologue, 16) == 0);
        if (!match) {
            std::printf("  Prologue mismatch on %s @ RVA 0x%08X\n", sp.name, sp.rva);
        }
        EXPECT_TRUE(match);
        ++verified;
    }
    std::fclose(f);
    std::printf("[PASS] Verified %zu/%zu hook/helper prologues byte-for-byte against %s\n",
                verified, dynres::addr::kPrologueCheckCount, textPath);
}

void TestConfigParsing() {
    const std::string ini =
        "\xEF\xBB\xBF"
        "; DynRes config\n"
        "Enabled=1\n"
        "Mode=fixed_85\n"
        "TargetFps=120\n"
        "MinScale=0.80\n"
        "MaxScale=0.72 ; clamped up to MinScale (0.80)\n"
        "FixedScale=0.75\n"
        "DropThresholdPct=88\n"
        "RecoverThresholdPct=87 ; clamped to DropThresholdPct - 4 (84)\n"
        "MaxDropStep=0.08\n"
        "RecoverStep=0.03\n"
        "SevereThresholdPct=120\n"
        "SevereMaxDropStep=0.20\n"
        "DropConfirmFrames=3\n"
        "DropCooldownFrames=8\n"
        "RecoverCooldownFrames=30\n"
        "KeyToggle=F8\n"
        "KeyCycleMode=F10\n"
        "KeyReload=F11\n"
        "TelemetryLogSec=15\n";

    const dynres::Config c = dynres::ParseConfigContent(ini);
    EXPECT_TRUE(c.enabled);
    EXPECT_EQ(static_cast<int>(c.mode), static_cast<int>(dynres::DynResMode::Fixed85));
    EXPECT_NEAR(c.targetFps, 120.0f, 0.001);
    EXPECT_NEAR(c.minScale, 0.80f, 0.001);
    EXPECT_NEAR(c.maxScale, 0.80f, 0.001);
    EXPECT_NEAR(c.fixedScale, 0.75f, 0.001);
    EXPECT_NEAR(c.dropThresholdPct, 88.0f, 0.001);
    EXPECT_NEAR(c.recoverThresholdPct, 84.0f, 0.001);
    EXPECT_NEAR(c.maxDropStep, 0.08f, 0.001);
    EXPECT_NEAR(c.recoverStep, 0.03f, 0.001);
    EXPECT_NEAR(c.severeThresholdPct, 120.0f, 0.001);
    EXPECT_NEAR(c.severeMaxDropStep, 0.20f, 0.001);
    EXPECT_EQ(c.dropConfirmFrames, 3U);
    EXPECT_EQ(c.dropCooldownFrames, 8U);
    EXPECT_EQ(c.recoverCooldownFrames, 30U);
    EXPECT_EQ(c.vkTogglePlugin, VK_F8);
    EXPECT_EQ(c.vkCycleMode, VK_F10);
    EXPECT_EQ(c.vkReloadIni, VK_F11);
    EXPECT_EQ(c.telemetryLogSec, 15U);

    // Clamping invariants on SevereThresholdPct & SevereMaxDropStep
    const dynres::Config clamped = dynres::ParseConfigContent(
        "DropThresholdPct=95\n"
        "SevereThresholdPct=90\n"
        "MaxDropStep=0.15\n"
        "SevereMaxDropStep=0.10\n");
    EXPECT_NEAR(clamped.severeThresholdPct, 100.0f, 0.001);
    EXPECT_NEAR(clamped.severeMaxDropStep, 0.15f, 0.001);

    // Mode=menu & MinScaleResolution parsing + clamping to MaxScale
    const dynres::Config menuCfg = dynres::ParseConfigContent(
        "Mode=menu\n"
        "MaxScale=0.80\n"
        "MinScale=0.70\n"
        "MinScaleResolution=0.84\n");
    EXPECT_EQ(static_cast<int>(menuCfg.mode), static_cast<int>(dynres::DynResMode::Menu));
    EXPECT_NEAR(menuCfg.minScaleResolution, 0.80f, 0.001);

    const dynres::Config menuCfg2 = dynres::ParseConfigContent(
        "Mode=menu\n"
        "MinScaleResolution=0.84\n");
    EXPECT_EQ(static_cast<int>(menuCfg2.mode), static_cast<int>(dynres::DynResMode::Menu));
    EXPECT_NEAR(menuCfg2.minScaleResolution, 0.84f, 0.001);

    // NaN / Inf safety guard in ClampF & TargetFps
    const dynres::Config nonFinite = dynres::ParseConfigContent(
        "TargetFps=inf\n"
        "MinScale=nan\n"
        "MinScaleResolution=inf\n"
        "MaxScale=nan\n"
        "FixedScale=-inf\n"
        "MaxDropStep=nan\n");
    EXPECT_TRUE(std::isfinite(nonFinite.targetFps));
    EXPECT_TRUE(std::isfinite(nonFinite.minScale));
    EXPECT_TRUE(std::isfinite(nonFinite.minScaleResolution));
    EXPECT_TRUE(std::isfinite(nonFinite.maxScale));
    EXPECT_TRUE(std::isfinite(nonFinite.fixedScale));
    EXPECT_TRUE(std::isfinite(nonFinite.maxDropStep));
    EXPECT_NEAR(nonFinite.targetFps, 0.0f, 0.001);
    EXPECT_NEAR(nonFinite.minScale, 0.50f, 0.001);
    EXPECT_NEAR(nonFinite.maxScale, 0.50f, 0.001);
    EXPECT_TRUE(!nonFinite.showHudPill); // default OFF

    // ShowHudPill default OFF, opt-in toggle & FormatConfigContent -> ParseConfigContent lossless round-trip
    const dynres::Config defCfg{};
    EXPECT_TRUE(!defCfg.showHudPill);
    const std::string defFormatted = dynres::FormatConfigContent(defCfg);
    EXPECT_TRUE(defFormatted.find("ShowHudPill=0") != std::string::npos);
    EXPECT_TRUE(!dynres::ParseConfigContent(defFormatted).showHudPill);

    const dynres::Config hudOff = dynres::ParseConfigContent("ShowHudPill=0\n");
    EXPECT_TRUE(!hudOff.showHudPill);
    const dynres::Config hudOn = dynres::ParseConfigContent("ShowHudPill=true\n");
    EXPECT_TRUE(hudOn.showHudPill);
    const dynres::Config hudOn1 = dynres::ParseConfigContent("ShowHudPill=1\n");
    EXPECT_TRUE(hudOn1.showHudPill);

    dynres::Config rt{};
    rt.enabled               = false;
    rt.mode                  = dynres::DynResMode::FixedCustom;
    rt.targetFps             = 120.0f;
    rt.minScale              = 0.68f;
    rt.minScaleResolution    = 0.84f;
    rt.maxScale              = 0.96f;
    rt.fixedScale            = 0.77f;
    rt.dropThresholdPct      = 91.0f;
    rt.recoverThresholdPct   = 74.0f;
    rt.maxDropStep           = 0.09f;
    rt.recoverStep           = 0.03f;
    rt.severeThresholdPct    = 125.0f;
    rt.severeMaxDropStep     = 0.22f;
    rt.dropConfirmFrames     = 3U;
    rt.dropCooldownFrames    = 7U;
    rt.recoverCooldownFrames = 32U;
    rt.vkTogglePlugin        = VK_INSERT;
    rt.vkCycleMode           = 0; // NONE
    rt.vkReloadIni           = VK_F12;
    rt.telemetryLogSec       = 25U;
    rt.showHudPill           = true;

    const std::string formatted = dynres::FormatConfigContent(rt);
    EXPECT_TRUE(formatted.find("ShowHudPill=1") != std::string::npos);
    EXPECT_TRUE(formatted.find("KeyCycleMode=NONE") != std::string::npos);
    EXPECT_TRUE(formatted.find("KeyToggle=INSERT") != std::string::npos);

    const dynres::Config parsedRt = dynres::ParseConfigContent(formatted);
    EXPECT_EQ(parsedRt.enabled ? 1 : 0, rt.enabled ? 1 : 0);
    EXPECT_EQ(static_cast<int>(parsedRt.mode), static_cast<int>(rt.mode));
    EXPECT_NEAR(parsedRt.targetFps, rt.targetFps, 0.001);
    EXPECT_NEAR(parsedRt.minScale, rt.minScale, 0.001);
    EXPECT_NEAR(parsedRt.minScaleResolution, rt.minScaleResolution, 0.001);
    EXPECT_NEAR(parsedRt.maxScale, rt.maxScale, 0.001);
    EXPECT_NEAR(parsedRt.fixedScale, rt.fixedScale, 0.001);
    EXPECT_NEAR(parsedRt.dropThresholdPct, rt.dropThresholdPct, 0.001);
    EXPECT_NEAR(parsedRt.recoverThresholdPct, rt.recoverThresholdPct, 0.001);
    EXPECT_NEAR(parsedRt.maxDropStep, rt.maxDropStep, 0.001);
    EXPECT_NEAR(parsedRt.recoverStep, rt.recoverStep, 0.001);
    EXPECT_NEAR(parsedRt.severeThresholdPct, rt.severeThresholdPct, 0.001);
    EXPECT_NEAR(parsedRt.severeMaxDropStep, rt.severeMaxDropStep, 0.001);
    EXPECT_EQ(parsedRt.dropConfirmFrames, rt.dropConfirmFrames);
    EXPECT_EQ(parsedRt.dropCooldownFrames, rt.dropCooldownFrames);
    EXPECT_EQ(parsedRt.recoverCooldownFrames, rt.recoverCooldownFrames);
    EXPECT_EQ(parsedRt.vkTogglePlugin, rt.vkTogglePlugin);
    EXPECT_EQ(parsedRt.vkCycleMode, rt.vkCycleMode);
    EXPECT_EQ(parsedRt.vkReloadIni, rt.vkReloadIni);
    EXPECT_EQ(parsedRt.telemetryLogSec, rt.telemetryLogSec);
    EXPECT_EQ(parsedRt.showHudPill ? 1 : 0, rt.showHudPill ? 1 : 0);
}

void TestOverlayIntegrationHelpers() {
    // 1. ABI v1 header sanity
    static_assert(MHW_OVERLAY_API_VERSION == 1U, "Expected mhw_overlay ABI v1");
    static_assert(offsetof(MhwOverlayUiApi, BeginHudWidget) > 0, "BeginHudWidget present");
    static_assert(offsetof(MhwOverlayUiApi, EndHudWidget) > offsetof(MhwOverlayUiApi, BeginHudWidget), "EndHudWidget follows BeginHudWidget");
    EXPECT_TRUE(!MhwOverlay_ValidateApi(nullptr));

    // 2. F10 hotkey coexistence matrix
    // Standalone (mhw_overlay absent): F9, F10, F11 all active
    EXPECT_TRUE(!dynres::overlay::ShouldSuppressRawHotkey(VK_F9, false, false));
    EXPECT_TRUE(!dynres::overlay::ShouldSuppressRawHotkey(VK_F10, false, false));
    EXPECT_TRUE(!dynres::overlay::ShouldSuppressRawHotkey(VK_F11, false, false));
    EXPECT_TRUE(dynres::overlay::ShouldSuppressRawHotkey(0, false, false));

    // Overlay active, panel closed: F10 MUST be suppressed; F9, F11 & custom non-F10 binding still work
    EXPECT_TRUE(dynres::overlay::ShouldSuppressRawHotkey(VK_F10, true, false));
    EXPECT_TRUE(!dynres::overlay::ShouldSuppressRawHotkey(VK_F9, true, false));
    EXPECT_TRUE(!dynres::overlay::ShouldSuppressRawHotkey(VK_F11, true, false));
    EXPECT_TRUE(!dynres::overlay::ShouldSuppressRawHotkey(VK_F8, true, false));

    // Overlay panel open (capturing keyboard): all raw hotkeys suppressed
    EXPECT_TRUE(dynres::overlay::ShouldSuppressRawHotkey(VK_F8, true, true));
    EXPECT_TRUE(dynres::overlay::ShouldSuppressRawHotkey(VK_F9, true, true));
    EXPECT_TRUE(dynres::overlay::ShouldSuppressRawHotkey(VK_F10, true, true));
    EXPECT_TRUE(dynres::overlay::ShouldSuppressRawHotkey(VK_F11, true, true));

    // 3. Corner HUD pill text formatting
    char buf[128]{};
    dynres::overlay::LiveStats s{};
    s.enabled          = true;
    s.controllerActive = true;
    s.currentScale     = 1.00f;
    s.vpW              = 3840U;
    s.vpH              = 2160U;
    s.scaledW          = 3840U;
    s.scaledH          = 2160U;
    s.hasValidGpu      = true;
    s.emaGpuMs         = 8.1f;
    dynres::overlay::FormatHudPillText(s, buf, sizeof(buf));
    EXPECT_TRUE(std::strcmp(buf, "DynRes 100% (3840x2160) | GPU 8.1ms") == 0);

    s.currentScale = 0.85f;
    s.scaledW      = 3264U;
    s.scaledH      = 1836U;
    s.emaGpuMs     = 9.4f;
    dynres::overlay::FormatHudPillText(s, buf, sizeof(buf));
    EXPECT_TRUE(std::strcmp(buf, "DynRes 85% (3264x1836) | GPU 9.4ms") == 0);

    s.controllerActive = false;
    s.waitingForFpsCap = true;
    s.currentScale     = 1.00f;
    s.scaledW          = 3840U;
    s.scaledH          = 2160U;
    dynres::overlay::FormatHudPillText(s, buf, sizeof(buf));
    EXPECT_TRUE(std::strcmp(buf, "DynRes STBY 100% (3840x2160) | GPU 9.4ms") == 0);

    s.enabled     = false;
    s.hasValidGpu = false;
    dynres::overlay::FormatHudPillText(s, buf, sizeof(buf));
    EXPECT_TRUE(std::strcmp(buf, "DynRes OFF (3840x2160) | GPU --.-ms") == 0);

    // 4. HUD layer registration flags: default OFF (opt-in only)
    const std::uint32_t defaultFlags = dynres::overlay::ComputeHudLayerFlags(false);
    EXPECT_EQ(defaultFlags,
              static_cast<std::uint32_t>(kMhwOverlayLayerFlagHideInCleanShot |
                                         kMhwOverlayLayerFlagAllowOpacity));
    EXPECT_EQ(defaultFlags & kMhwOverlayLayerFlagVisibleByDefault, 0U);

    const std::uint32_t optInFlags = dynres::overlay::ComputeHudLayerFlags(true);
    EXPECT_EQ(optInFlags,
              static_cast<std::uint32_t>(kMhwOverlayLayerFlagHideInCleanShot |
                                         kMhwOverlayLayerFlagAllowOpacity |
                                         kMhwOverlayLayerFlagVisibleByDefault));
    EXPECT_TRUE((optInFlags & kMhwOverlayLayerFlagVisibleByDefault) != 0U);

    // 5. Graceful standalone fallback when mhw_overlay.dll is absent
    dynres::overlay::HostBridge emptyBridge{};
    dynres::overlay::Initialize(emptyBridge);
    for (int i = 0; i < 65; ++i) {
        dynres::overlay::TickLazyAcquire(false);
    }
    EXPECT_TRUE(!dynres::overlay::IsOverlayAcquired());
    EXPECT_TRUE(!dynres::overlay::IsOverlayCapturingKeyboard());
    dynres::overlay::SyncHudLayerVisibility(true);
    dynres::overlay::SyncHudLayerVisibility(false);
    dynres::overlay::Shutdown();
    EXPECT_TRUE(!dynres::overlay::IsOverlayAcquired());
}

void TestDynResController() {
    // 0. Verified 15.23 sMain timing/cap & menu state offsets
    static_assert(dynres::addr::kOffSMainBaseFps == 0x0058U, "sMain+0x58 is mBaseFps");
    static_assert(dynres::addr::kOffSMainMaxFps == 0x005CU, "sMain+0x5C is mMaxFps");
    static_assert(dynres::addr::kOffRenderDynResActive == 0x7B3B0U, "sMhRender+0x7B3B0 is active");
    static_assert(dynres::addr::kOffRenderDynResUpThr == 0x7B3C0U, "sMhRender+0x7B3C0 is upThr");
    ++g_pass;
    ++g_pass;
    ++g_pass;
    ++g_pass;

    // 1. Auto target FPS resolution
    EXPECT_NEAR(dynres::ResolveTargetFps(0.0f, 90.0f),  90.0f,  0.001);
    EXPECT_NEAR(dynres::ResolveTargetFps(0.0f, 60.0f),  60.0f,  0.001);
    EXPECT_NEAR(dynres::ResolveTargetFps(0.0f, 144.0f), 144.0f, 0.001);
    EXPECT_NEAR(dynres::ResolveTargetFps(0.0f, 300.0f), 0.0f,   0.001); // No Limit (300) -> 0.0f (unlimited/standby)
    EXPECT_NEAR(dynres::ResolveTargetFps(0.0f, 0.0f),   0.0f,   0.001);
    EXPECT_NEAR(dynres::ResolveTargetFps(120.0f, 90.0f),  120.0f, 0.001);
    EXPECT_NEAR(dynres::ResolveTargetFps(120.0f, 300.0f), 120.0f, 0.001);
    EXPECT_NEAR(dynres::ResolveTargetFps(std::numeric_limits<float>::quiet_NaN(), 90.0f), 90.0f, 0.001);

    // 2. 16-pixel alignment math matching sMhRender::setContentScale @ 0x14229BD70
    EXPECT_NEAR(dynres::QuantizeScale16px(0.80f, 3840U, 1.0f), 0.80f, 0.001);
    EXPECT_NEAR(dynres::QuantizeScale16px(0.85f, 3840U, 1.0f), 0.85f, 0.001);
    EXPECT_NEAR(dynres::QuantizeScale16px(0.30f, 3840U, 1.0f), 0.50f, 0.001);
    const float q1080 = dynres::QuantizeScale16px(0.77f, 1920U, 1.0f);
    const std::uint32_t px1080 = static_cast<std::uint32_t>(std::lround(q1080 * 1920.0f));
    EXPECT_EQ(px1080 % 16U, 0U);

    // 3. Warmup, steady native 4K, Fatalis GPU spike drop, cooldown, deadband, recovery
    dynres::Config cfg{};
    cfg.enabled               = true;
    cfg.mode                  = dynres::DynResMode::Dynamic;
    cfg.targetFps             = 0.0f; // auto -> 90 FPS (11.111ms budget, drop>10.0ms, rec<8.44ms)
    cfg.minScale              = 0.70f;
    cfg.maxScale              = 1.00f;
    cfg.dropThresholdPct      = 90.0f;
    cfg.recoverThresholdPct   = 76.0f;
    cfg.maxDropStep           = 0.06f;
    cfg.recoverStep           = 0.02f;
    cfg.dropConfirmFrames     = 2U;
    cfg.dropCooldownFrames    = 6U;
    cfg.recoverCooldownFrames = 24U;

    dynres::DynResController ctrl;
    ctrl.Reset();

    auto stepFrame = [&](float gpuMs, bool invalid = false, float cap = 90.0f) {
        return ctrl.Update(dynres::DynResController::StepInput{ gpuMs, invalid, cap, 1.0f }, cfg);
    };

    // First 8 frames (even with high GPU spike) must only observe during warmup
    for (int i = 0; i < 8; ++i) {
        const auto o = stepFrame(15.0f);
        EXPECT_NEAR(o.desiredScale, 1.00f, 0.001);
        EXPECT_TRUE(!o.shouldApply);
    }

    // Invalid / NaN GPU samples must not alter scale
    {
        const auto o1 = stepFrame(25.0f, true);
        const auto o2 = stepFrame(0.01f, false);
        const auto o3 = stepFrame(std::numeric_limits<float>::quiet_NaN(), false);
        EXPECT_NEAR(o1.desiredScale, 1.00f, 0.001);
        EXPECT_NEAR(o2.desiredScale, 1.00f, 0.001);
        EXPECT_NEAR(o3.desiredScale, 1.00f, 0.001);
    }

    // Normal GPU load (8.0 ms < 10.0 ms) keeps 100% native 4K (and stays 1.00 if CPU-bound)
    for (int i = 0; i < 10; ++i) {
        const auto o = stepFrame(8.0f);
        EXPECT_NEAR(o.desiredScale, 1.00f, 0.001);
    }

    // Mild Fatalis flame GPU spike (12.5 ms, in [10.0 .. 12.78]): 1st frame builds confirmation, 2nd triggers drop
    const auto d0 = stepFrame(12.5f);
    EXPECT_NEAR(d0.desiredScale, 1.00f, 0.001);
    EXPECT_TRUE(!d0.shouldApply);
    const auto d1 = stepFrame(12.5f);
    EXPECT_TRUE(d1.shouldApply);
    EXPECT_TRUE(d1.desiredScale < 0.99f);
    EXPECT_TRUE(d1.desiredScale >= 0.94f - 0.0001f); // capped by maxDropStep=0.06

    // Immediate next 6 frames are inside 6-frame query-ring settling cooldown -> zero overshoot!
    for (int i = 0; i < 6; ++i) {
        const auto hold = stepFrame(12.5f);
        EXPECT_NEAR(hold.desiredScale, d1.desiredScale, 0.0001);
        EXPECT_TRUE(!hold.shouldApply);
    }

    // Deadband check (~9.2 ms, inside [8.44..10.0]) holds rock-steady with zero drops/recovers
    for (int i = 0; i < 20; ++i) {
        const auto db = stepFrame(9.2f);
        EXPECT_NEAR(db.desiredScale, d1.desiredScale, 0.0001);
        EXPECT_TRUE(!db.shouldApply);
    }

    // Clear sky (7.0 ms < 8.44 ms) recovers cleanly back to 1.00
    for (int i = 0; i < 160; ++i) {
        stepFrame(7.0f);
    }
    EXPECT_NEAR(ctrl.CurrentScale(), 1.00f, 0.001);

    // 4. Fixed mode & disable restore-to-1.00 transition
    cfg.mode = dynres::DynResMode::Fixed75;
    const auto f75 = stepFrame(8.0f);
    EXPECT_NEAR(f75.desiredScale, 0.75f, 0.001);
    EXPECT_TRUE(f75.shouldApply);

    cfg.enabled = false;
    const auto dis1 = stepFrame(8.0f);
    EXPECT_NEAR(dis1.desiredScale, 1.00f, 0.001);
    EXPECT_TRUE(dis1.shouldApply); // Restores 1.00 once

    const auto dis2 = stepFrame(8.0f);
    EXPECT_NEAR(dis2.desiredScale, 1.00f, 0.001);
    EXPECT_TRUE(!dis2.shouldApply); // No redundant calls afterwards

    // 5. Realistic 90 FPS Fatalis nova simulation & exact 1.000 recovery snap (no 0.996 / 3824x2151 residue)
    dynres::Config defCfg{};
    defCfg.mode = dynres::DynResMode::Dynamic;
    dynres::DynResController novaCtrl;
    novaCtrl.Reset();
    auto stepDefault90 = [&](float gpuMs, std::uint32_t lag = 6U, bool dup = false) {
        dynres::DynResController::StepInput in{};
        in.gpuMs             = gpuMs;
        in.queryInvalid      = false;
        in.engineFpsCap      = 90.0f;
        in.baseImageScale    = 1.0f;
        in.gpuLagFrames      = lag;
        in.isDuplicateSample = dup;
        return novaCtrl.Update(in, defCfg);
    };
    for (int i = 0; i < 8; ++i) {
        stepDefault90(7.4f); // warmup
    }
    for (int i = 0; i < 15; ++i) {
        const auto o = stepDefault90(7.4f);
        EXPECT_NEAR(o.effectiveTargetFps, 90.0f, 0.001);
        EXPECT_NEAR(o.desiredScale, 1.00f, 0.001);
    }
    for (int i = 0; i < 20; ++i) {
        stepDefault90(16.6f);
    }
    EXPECT_TRUE(novaCtrl.CurrentScale() <= 0.78f);
    EXPECT_TRUE(novaCtrl.CurrentScale() >= 0.70f - 0.0001f);
    // Recover all the way back to exact 1.000000f (15 steps * 30F = 450F)
    for (int i = 0; i < 500; ++i) {
        stepDefault90(7.4f);
    }
    EXPECT_TRUE(novaCtrl.CurrentScale() == 1.00f);
    EXPECT_TRUE(dynres::QuantizeScale16px(novaCtrl.CurrentScale(), 3840U, 1.0f) == 1.00f);

    // Explicitly verify fractional recovery near 0.9996 snaps cleanly to exact 1.000
    {
        dynres::DynResController snapCtrl;
        snapCtrl.Reset();
        for (int i = 0; i < 8; ++i) {
            snapCtrl.Update({ 7.4f, false, 90.0f, 1.0f, 2U, false }, defCfg);
        }
        // Mild frames build EMA above 10.0ms and trigger a single off-grid drop (~0.94..0.95)
        for (int i = 0; i < 4; ++i) {
            snapCtrl.Update({ 11.2f, false, 90.0f, 1.0f, 2U, false }, defCfg);
        }
        EXPECT_TRUE(snapCtrl.CurrentScale() < 0.99f);
        for (int i = 0; i < 200; ++i) {
            snapCtrl.Update({ 7.0f, false, 90.0f, 1.0f, 2U, false }, defCfg);
        }
        EXPECT_TRUE(snapCtrl.CurrentScale() == 1.00f);
        EXPECT_TRUE(dynres::QuantizeScale16px(snapCtrl.CurrentScale(), 3840U, 1.0f) == 1.00f);
    }

    // 6. Severe 18.1 ms spike fast-path with lag=2 + duplicate sample suppression
    {
        dynres::DynResController sevCtrl;
        sevCtrl.Reset();
        for (int i = 0; i < 8; ++i) {
            sevCtrl.Update({ 7.4f, false, 90.0f, 1.0f, 2U, false }, defCfg);
        }
        (void)sevCtrl.ConsumeTelemetry();

        // 1st severe frame triggers immediate single-frame drop capped at severeMaxDropStep (0.18 -> 0.82)
        const auto s0 = sevCtrl.Update({ 18.1f, false, 90.0f, 1.0f, 2U, false }, defCfg);
        EXPECT_TRUE(s0.shouldApply);
        EXPECT_NEAR(s0.desiredScale, 0.82f, 0.001);

        // Duplicate readback sample must not advance cooldown or pollute counters
        const auto dupOut = sevCtrl.Update({ 18.1f, false, 90.0f, 1.0f, 2U, true }, defCfg);
        EXPECT_NEAR(dupOut.desiredScale, 0.82f, 0.0001);
        EXPECT_TRUE(!dupOut.shouldApply);

        // With lag=2 -> settleFrames = 3: 3 fresh frames settle, 4th follow-up frame drops further cleanly
        for (int i = 0; i < 3; ++i) {
            const auto settle = sevCtrl.Update({ 18.1f, false, 90.0f, 1.0f, 2U, false }, defCfg);
            EXPECT_NEAR(settle.desiredScale, 0.82f, 0.0001);
            EXPECT_TRUE(!settle.shouldApply);
        }
        const auto s1 = sevCtrl.Update({ 18.1f, false, 90.0f, 1.0f, 2U, false }, defCfg);
        EXPECT_TRUE(s1.shouldApply);
        EXPECT_TRUE(s1.desiredScale <= 0.74f);
        EXPECT_TRUE(s1.desiredScale >= 0.70f - 0.0001f);

        const auto tele = sevCtrl.ConsumeTelemetry();
        EXPECT_EQ(tele.validGpuSamples, 5ULL); // 1 + 3 + 1 valid (duplicate excluded)
        EXPECT_EQ(tele.invalidGpuSamples, 0ULL);
        EXPECT_EQ(tele.severeDrops, 2ULL);
        EXPECT_EQ(tele.scaleDrops, 2ULL);
        EXPECT_EQ(tele.lagSamples, 5ULL);
        EXPECT_EQ(tele.sumLagFrames, 10ULL);

        // 15 steps * (24 + 3) = 405 frames to recover from ~0.70 back to exact 1.000
        for (int i = 0; i < 450; ++i) {
            sevCtrl.Update({ 7.4f, false, 90.0f, 1.0f, 2U, false }, defCfg);
        }
        EXPECT_TRUE(sevCtrl.CurrentScale() == 1.00f);
    }

    // 7. SelectFreshestD3D12Timestamp ring validation & lag calculation
    {
        constexpr std::uint64_t kFreq = 10000000ULL; // 10 MHz -> 10,000 ticks/ms
        constexpr std::uint64_t kRef  = 1000000ULL;
        dynres::FreshTimestampSlot slots[6]{};

        // Case A: All stale/invalid/half-written -> found=false, fallback lag=6
        slots[0] = { kRef - 50000ULL, kRef - 40000ULL, true }; // old
        slots[1] = { kRef,            kRef + 80000ULL, true }; // begin == ref (not strictly newer)
        slots[2] = { kRef + 20000ULL, kRef + 10000ULL, true }; // half-written (end < begin)
        slots[3] = { kRef + 30000ULL, kRef + 30100ULL, true }; // 0.01ms <= 0.1ms rejected
        slots[4] = { kRef + 40000ULL, kRef + 120000ULL, false }; // invalid flag
        const auto none = dynres::SelectFreshestD3D12Timestamp(slots, kRef, kFreq);
        EXPECT_TRUE(!none.found);
        EXPECT_EQ(none.lagFrames, 6U);

        // Case B: 4 newer slots -> picks largest endTs (slots[4]: 12.5 ms) and lagFrames = 6 - 4 = 2
        slots[1] = { kRef + 100000ULL, kRef + 180000ULL, true };  // 8.0 ms
        slots[2] = { kRef + 200000ULL, kRef + 290000ULL, true };  // 9.0 ms
        slots[3] = { kRef + 300000ULL, kRef + 410000ULL, true };  // 11.0 ms
        slots[4] = { kRef + 420000ULL, kRef + 545000ULL, true };  // 12.5 ms (freshest)
        slots[5] = { kRef + 550000ULL, kRef + 400000ULL, true };  // end not written yet
        const auto best = dynres::SelectFreshestD3D12Timestamp(slots, kRef, kFreq);
        EXPECT_TRUE(best.found);
        EXPECT_NEAR(best.gpuMs, 12.5f, 0.001);
        EXPECT_EQ(best.endTs, kRef + 545000ULL);
        EXPECT_EQ(best.lagFrames, 2U);

        // Zero ref / zero freq rejected
        EXPECT_TRUE(!dynres::SelectFreshestD3D12Timestamp(slots, 0ULL, kFreq).found);
        EXPECT_TRUE(!dynres::SelectFreshestD3D12Timestamp(slots, kRef, 0ULL).found);
    }

    // 8. Vanilla menu integration (Option B): ClassifyGameMenuDynRes & Mode=menu transitions
    {
        EXPECT_EQ(static_cast<int>(dynres::ClassifyGameMenuDynRes(
                      false, 38.0f, 42.0f, 1.15f,
                      38.0f, 42.0f, 1.15f, 34.0f, 36.0f, 1.25f)),
                  static_cast<int>(dynres::GameMenuDynResState::Off));
        EXPECT_EQ(static_cast<int>(dynres::ClassifyGameMenuDynRes(
                      true, 38.0f, 42.0f, 1.15f,
                      38.0f, 42.0f, 1.15f, 34.0f, 36.0f, 1.25f)),
                  static_cast<int>(dynres::GameMenuDynResState::PrioritizeResolution));
        EXPECT_EQ(static_cast<int>(dynres::ClassifyGameMenuDynRes(
                      true, 34.0f, 36.0f, 1.25f,
                      38.0f, 42.0f, 1.15f, 34.0f, 36.0f, 1.25f)),
                  static_cast<int>(dynres::GameMenuDynResState::PrioritizeFramerate));
        // Unknown active thresholds safely fall back to PrioritizeFramerate
        EXPECT_EQ(static_cast<int>(dynres::ClassifyGameMenuDynRes(
                      true, 20.0f, 25.0f, 1.10f,
                      38.0f, 42.0f, 1.15f, 34.0f, 36.0f, 1.25f)),
                  static_cast<int>(dynres::GameMenuDynResState::PrioritizeFramerate));

        dynres::Config menuIni{};
        menuIni.mode = dynres::DynResMode::Menu;
        dynres::DynResController menuCtrl;
        menuCtrl.Reset();

        auto stepMenu = [&](float gpuMs, dynres::GameMenuDynResState st) {
            dynres::DynResController::StepInput in{};
            in.gpuMs             = gpuMs;
            in.queryInvalid      = false;
            in.engineFpsCap      = 90.0f;
            in.baseImageScale    = 1.0f;
            in.gpuLagFrames      = 3U;
            in.isDuplicateSample = false;
            in.menuState         = st;
            return menuCtrl.Update(in, menuIni);
        };

        // In-game menu = Low/Mid/High (Off) -> stays idle at 1.00 even under 18ms spike
        for (int i = 0; i < 12; ++i) {
            const auto o = stepMenu(18.0f, dynres::GameMenuDynResState::Off);
            EXPECT_TRUE(!o.controllerActive);
            EXPECT_TRUE(!o.shouldApply);
            EXPECT_NEAR(o.desiredScale, 1.00f, 0.001);
        }

        // Switch to Variable (Prioritize Framerate): activates and drops down to MinScale (0.70)
        for (int i = 0; i < 8; ++i) {
            const auto w = stepMenu(7.4f, dynres::GameMenuDynResState::PrioritizeFramerate);
            EXPECT_TRUE(w.controllerActive);
        }
        for (int i = 0; i < 20; ++i) {
            stepMenu(18.0f, dynres::GameMenuDynResState::PrioritizeFramerate);
        }
        EXPECT_NEAR(menuCtrl.CurrentScale(), 0.70f, 0.001);

        // Switch to Variable (Prioritize Resolution): immediately clamps floor up to MinScaleResolution (0.82)
        const auto toRes = stepMenu(18.0f, dynres::GameMenuDynResState::PrioritizeResolution);
        EXPECT_TRUE(toRes.controllerActive);
        EXPECT_TRUE(toRes.shouldApply);
        EXPECT_NEAR(toRes.desiredScale, 0.82f, 0.001);

        // Menu-driven Variable -> Low/Mid/High (Off): becomes inactive WITHOUT clobbering engine static scale
        const auto off1 = stepMenu(10.0f, dynres::GameMenuDynResState::Off);
        EXPECT_TRUE(!off1.controllerActive);
        EXPECT_TRUE(!off1.shouldApply);
        EXPECT_TRUE(off1.desiredScale == 1.00f);

        const auto off2 = stepMenu(18.0f, dynres::GameMenuDynResState::Off);
        EXPECT_TRUE(!off2.controllerActive);
        EXPECT_TRUE(!off2.shouldApply);
        EXPECT_TRUE(off2.desiredScale == 1.00f);

        // F9 disable (enabled = false) while actively scaled in Variable MUST restore 1.00 once
        for (int i = 0; i < 8; ++i) {
            stepMenu(7.4f, dynres::GameMenuDynResState::PrioritizeFramerate);
        }
        for (int i = 0; i < 8; ++i) {
            stepMenu(18.0f, dynres::GameMenuDynResState::PrioritizeFramerate);
        }
        EXPECT_TRUE(menuCtrl.CurrentScale() < 0.90f);

        menuIni.enabled = false;
        const auto f9Off1 = stepMenu(10.0f, dynres::GameMenuDynResState::PrioritizeFramerate);
        EXPECT_TRUE(!f9Off1.controllerActive);
        EXPECT_TRUE(f9Off1.shouldApply);
        EXPECT_TRUE(f9Off1.desiredScale == 1.00f);
        const auto f9Off2 = stepMenu(10.0f, dynres::GameMenuDynResState::PrioritizeFramerate);
        EXPECT_TRUE(!f9Off2.controllerActive);
        EXPECT_TRUE(!f9Off2.shouldApply);

        // F10 cycle Fixed75 -> Menu(Off) MUST also restore 1.00 once (user-initiated mode switch, not game menu)
        menuIni.enabled = true;
        menuIni.mode    = dynres::DynResMode::Fixed75;
        const auto fixedOn = stepMenu(8.0f, dynres::GameMenuDynResState::Off);
        EXPECT_TRUE(fixedOn.controllerActive);
        EXPECT_TRUE(fixedOn.shouldApply);
        EXPECT_NEAR(fixedOn.desiredScale, 0.75f, 0.001);

        menuIni.mode = dynres::DynResMode::Menu;
        const auto f10ToMenuOff1 = stepMenu(8.0f, dynres::GameMenuDynResState::Off);
        EXPECT_TRUE(!f10ToMenuOff1.controllerActive);
        EXPECT_TRUE(f10ToMenuOff1.shouldApply);
        EXPECT_TRUE(f10ToMenuOff1.desiredScale == 1.00f);
        const auto f10ToMenuOff2 = stepMenu(8.0f, dynres::GameMenuDynResState::Off);
        EXPECT_TRUE(!f10ToMenuOff2.controllerActive);
        EXPECT_TRUE(!f10ToMenuOff2.shouldApply);
    }

    // 9. In-game FrameRate = No Limit (300.0f) standby & restore behavior
    {
        dynres::Config unlCfg{};
        unlCfg.targetFps = 0.0f;

        dynres::DynResController unlCtrl;
        unlCtrl.Reset();

        auto stepCap = [&](float gpuMs, float cap, dynres::DynResMode mode, dynres::GameMenuDynResState st) {
            unlCfg.mode = mode;
            dynres::DynResController::StepInput in{};
            in.gpuMs             = gpuMs;
            in.queryInvalid      = false;
            in.engineFpsCap      = cap;
            in.baseImageScale    = 1.0f;
            in.gpuLagFrames      = 3U;
            in.isDuplicateSample = false;
            in.menuState         = st;
            return unlCtrl.Update(in, unlCfg);
        };

        // Case 1: Mode=dynamic, TargetFps=0, No Limit (300.0f) -> idle standby at 1.00 even under 18ms spike
        for (int i = 0; i < 15; ++i) {
            const auto o = stepCap(18.0f, 300.0f, dynres::DynResMode::Dynamic, dynres::GameMenuDynResState::Off);
            EXPECT_TRUE(!o.controllerActive);
            EXPECT_TRUE(o.waitingForFpsCap);
            EXPECT_TRUE(!o.shouldApply);
            EXPECT_TRUE(o.desiredScale == 1.00f);
            EXPECT_NEAR(o.effectiveTargetFps, 0.0f, 0.001);
        }

        // Case 2: Mode=menu(PrioritizeFramerate), TargetFps=0, No Limit (300.0f) -> idle standby at 1.00
        for (int i = 0; i < 15; ++i) {
            const auto o = stepCap(18.0f, 300.0f, dynres::DynResMode::Menu, dynres::GameMenuDynResState::PrioritizeFramerate);
            EXPECT_TRUE(!o.controllerActive);
            EXPECT_TRUE(o.waitingForFpsCap);
            EXPECT_TRUE(!o.shouldApply);
            EXPECT_TRUE(o.desiredScale == 1.00f);
        }

        // Case 3: Switch engine cap 300 -> 90 (activates, drops < 0.90), then back 90 -> 300 (restores 1.00 ONCE)
        for (int i = 0; i < 8; ++i) {
            const auto w = stepCap(7.4f, 90.0f, dynres::DynResMode::Menu, dynres::GameMenuDynResState::PrioritizeFramerate);
            EXPECT_TRUE(w.controllerActive);
            EXPECT_TRUE(!w.waitingForFpsCap);
            EXPECT_NEAR(w.effectiveTargetFps, 90.0f, 0.001);
        }
        for (int i = 0; i < 10; ++i) {
            stepCap(18.0f, 90.0f, dynres::DynResMode::Menu, dynres::GameMenuDynResState::PrioritizeFramerate);
        }
        EXPECT_TRUE(unlCtrl.CurrentScale() < 0.90f);

        const auto toUnl1 = stepCap(18.0f, 300.0f, dynres::DynResMode::Menu, dynres::GameMenuDynResState::PrioritizeFramerate);
        EXPECT_TRUE(!toUnl1.controllerActive);
        EXPECT_TRUE(toUnl1.waitingForFpsCap);
        EXPECT_TRUE(toUnl1.shouldApply);
        EXPECT_TRUE(toUnl1.desiredScale == 1.00f);
        EXPECT_NEAR(toUnl1.effectiveTargetFps, 0.0f, 0.001);

        const auto toUnl2 = stepCap(18.0f, 300.0f, dynres::DynResMode::Menu, dynres::GameMenuDynResState::PrioritizeFramerate);
        EXPECT_TRUE(!toUnl2.controllerActive);
        EXPECT_TRUE(toUnl2.waitingForFpsCap);
        EXPECT_TRUE(!toUnl2.shouldApply);
        EXPECT_TRUE(toUnl2.desiredScale == 1.00f);

        // Case 4: Explicit TargetFps=120 with No Limit (300.0f) stays active and drops below 0.95 under 12ms spike
        unlCtrl.Reset();
        unlCfg.targetFps = 120.0f;
        for (int i = 0; i < 8; ++i) {
            const auto w = stepCap(6.0f, 300.0f, dynres::DynResMode::Dynamic, dynres::GameMenuDynResState::Off);
            EXPECT_TRUE(w.controllerActive);
            EXPECT_TRUE(!w.waitingForFpsCap);
            EXPECT_NEAR(w.effectiveTargetFps, 120.0f, 0.001);
        }
        for (int i = 0; i < 10; ++i) {
            stepCap(12.0f, 300.0f, dynres::DynResMode::Dynamic, dynres::GameMenuDynResState::Off);
        }
        EXPECT_TRUE(unlCtrl.CurrentScale() < 0.95f);

        // Case 5: Fixed modes still operate normally while FrameRate = No Limit & TargetFps = 0,
        // and cycling fixed_75 -> menu(PrioritizeFramerate) restores 1.00 ONCE
        unlCtrl.Reset();
        unlCfg.targetFps = 0.0f;
        const auto f85Unl = stepCap(18.0f, 300.0f, dynres::DynResMode::Fixed85, dynres::GameMenuDynResState::Off);
        EXPECT_TRUE(f85Unl.controllerActive);
        EXPECT_TRUE(!f85Unl.waitingForFpsCap);
        EXPECT_TRUE(f85Unl.shouldApply);
        EXPECT_NEAR(f85Unl.desiredScale, 0.85f, 0.001);

        const auto f75Unl = stepCap(18.0f, 300.0f, dynres::DynResMode::Fixed75, dynres::GameMenuDynResState::Off);
        EXPECT_TRUE(f75Unl.controllerActive);
        EXPECT_TRUE(!f75Unl.waitingForFpsCap);
        EXPECT_TRUE(f75Unl.shouldApply);
        EXPECT_NEAR(f75Unl.desiredScale, 0.75f, 0.001);

        const auto f75ToMenuVar1 = stepCap(18.0f, 300.0f, dynres::DynResMode::Menu, dynres::GameMenuDynResState::PrioritizeFramerate);
        EXPECT_TRUE(!f75ToMenuVar1.controllerActive);
        EXPECT_TRUE(f75ToMenuVar1.waitingForFpsCap);
        EXPECT_TRUE(f75ToMenuVar1.shouldApply);
        EXPECT_TRUE(f75ToMenuVar1.desiredScale == 1.00f);

        const auto f75ToMenuVar2 = stepCap(18.0f, 300.0f, dynres::DynResMode::Menu, dynres::GameMenuDynResState::PrioritizeFramerate);
        EXPECT_TRUE(!f75ToMenuVar2.controllerActive);
        EXPECT_TRUE(f75ToMenuVar2.waitingForFpsCap);
        EXPECT_TRUE(!f75ToMenuVar2.shouldApply);
    }

    // 10. FidelityFX CAS / DLSS UpscaleOut double-crop guard & actual render dimension math
    {
        static_assert(dynres::addr::kRvaCDrawDrawScene == 0x023C3790U, "cDraw::drawScene RVA");
        static_assert(dynres::addr::kPatchLenCDrawDrawScene == 5U, "cDraw::drawScene 5B prologue");
        static_assert(dynres::addr::kOffRenderUseCas == 0x00BCU, "sMhRender+0xBC is mUseCAS");
        static_assert(dynres::addr::kOffSceneUpscaleOut == 0x06A0U, "cScene+0x6A0 is mpUpscaleOut");
        static_assert(dynres::addr::kOffSceneHasUpscaleOut == 0x06A8U, "cScene+0x6A8 is mHasUpscaleOut");
        static_assert(dynres::addr::kOffSceneContentScale == 0x06B0U, "cScene+0x6B0 is mContentScale");
        static_assert(dynres::addr::kOffSceneContentScaleActual == 0x06B8U, "cScene+0x6B8 is mContentScaleActual");
        ++g_pass;

        // Baseline: FidelityFX CAS ON (mUseCAS=1, base=0.80f), dynamic scale S=0.75f -> MUST normalize +0x6B0
        dynres::UpscaleCopyState casOnScaled{};
        casOnScaled.hasPostTarget          = true;
        casOnScaled.temporalUpsampleActive = false;
        casOnScaled.sceneHasUpscaleOut     = true;
        casOnScaled.useCas                 = true;
        casOnScaled.renderBaseScale        = 0.8000000119f;
        casOnScaled.sceneContentScale      = 0.75f;
        EXPECT_TRUE(dynres::ShouldNormalizeSceneScaleForUpscaleOut(casOnScaled));

        // FidelityFX CAS ON at native S=1.00f -> already 1.0f, zero writes needed
        dynres::UpscaleCopyState casOnNative = casOnScaled;
        casOnNative.sceneContentScale = 1.0f;
        EXPECT_TRUE(!dynres::ShouldNormalizeSceneScaleForUpscaleOut(casOnNative));

        // FidelityFX CAS OFF & DLSS OFF at S=0.75f -> MUST NOT normalize (System_Copy needs S=0.75 sub-rect!)
        dynres::UpscaleCopyState casOffScaled = casOnScaled;
        casOffScaled.useCas             = false;
        casOffScaled.sceneHasUpscaleOut = false;
        casOffScaled.renderBaseScale    = 1.0f;
        EXPECT_TRUE(!dynres::ShouldNormalizeSceneScaleForUpscaleOut(casOffScaled));

        // CAS byte set, but scene has no UpscaleOut (e.g. secondary Water_Reflection cScene) -> MUST NOT touch
        dynres::UpscaleCopyState reflectionScene = casOnScaled;
        reflectionScene.sceneHasUpscaleOut = false;
        EXPECT_TRUE(!dynres::ShouldNormalizeSceneScaleForUpscaleOut(reflectionScene));

        // CSTemporalUpsample (bit 23) active -> bypasses 0x1423C7691..0x1423C782E, MUST NOT touch +0x6B0
        dynres::UpscaleCopyState temporalUpsample = casOnScaled;
        temporalUpsample.temporalUpsampleActive = true;
        EXPECT_TRUE(!dynres::ShouldNormalizeSceneScaleForUpscaleOut(temporalUpsample));

        // Missing RTPostTarget (+0x420 == nullptr) -> drawScene skips pass 0x10, MUST NOT touch +0x6B0
        dynres::UpscaleCopyState noPost = casOnScaled;
        noPost.hasPostTarget = false;
        EXPECT_TRUE(!dynres::ShouldNormalizeSceneScaleForUpscaleOut(noPost));

        // DLSS active with baseScale=0.667f & S=0.85f -> outputs to UpscaleOut, MUST normalize +0x6B0
        dynres::UpscaleCopyState dlssScaled{};
        dlssScaled.hasPostTarget      = true;
        dlssScaled.sceneHasUpscaleOut = true;
        dlssScaled.dlssOuterActive    = true;
        dlssScaled.dlssHandleValid    = true;
        dlssScaled.renderBaseScale    = 0.6666667f;
        dlssScaled.sceneContentScale  = 0.85f;
        EXPECT_TRUE(dynres::ShouldNormalizeSceneScaleForUpscaleOut(dlssScaled));

        // DLSS outer guard active, but baseScale==1.0f or handle null -> jumps to 0x1423C7831 without UpscaleOut
        dynres::UpscaleCopyState dlssBypassed = dlssScaled;
        dlssBypassed.useCas          = true; // even if CAS bit were lingering, 0x1423C76D8 skips 0x1423C7816!
        dlssBypassed.renderBaseScale = 1.0f;
        EXPECT_TRUE(!dynres::ShouldNormalizeSceneScaleForUpscaleOut(dlssBypassed));

        dlssBypassed.renderBaseScale = 0.6666667f;
        dlssBypassed.dlssHandleValid = false;
        EXPECT_TRUE(!dynres::ShouldNormalizeSceneScaleForUpscaleOut(dlssBypassed));

        // Verify controller floor with CAS baseScale=0.80f clamps ContentScale >= 0.625f (0.625 * 0.80 = 0.50f)
        dynres::Config casCtrlCfg{};
        casCtrlCfg.mode       = dynres::DynResMode::FixedCustom;
        casCtrlCfg.minScale   = 0.50f;
        casCtrlCfg.fixedScale = 0.50f;
        dynres::DynResController casCtrl;
        casCtrl.Reset();
        const auto casStep = casCtrl.Update(
            { 16.0f, false, 60.0f, 0.8000000119f, 6U, false, dynres::GameMenuDynResState::Off },
            casCtrlCfg);
        EXPECT_TRUE(casStep.controllerActive);
        EXPECT_NEAR(casStep.desiredScale, 0.625f, 0.001);
        EXPECT_NEAR(dynres::QuantizeScale16px(casStep.desiredScale, 1920U, 0.8000000119f), 0.625f, 0.001);

        // Verify ComputeScaledRenderDimensions with base=1.00f vs CAS base=0.80f
        std::uint32_t sw = 0U, sh = 0U;
        dynres::ComputeScaledRenderDimensions(3840U, 2160U, 0.85f, 1.0f, sw, sh);
        EXPECT_EQ(sw, 3264U);
        EXPECT_EQ(sh, 1836U);

        dynres::ComputeScaledRenderDimensions(1920U, 1080U, 1.00f, 0.8000000119f, sw, sh);
        EXPECT_EQ(sw, 1536U);
        EXPECT_EQ(sh, 864U);

        dynres::ComputeScaledRenderDimensions(1920U, 1080U, 0.75f, 0.8000000119f, sw, sh);
        EXPECT_EQ(sw, 1152U);
        EXPECT_EQ(sh, 648U);

        dynres::ComputeScaledRenderDimensions(1920U, 1080U, 0.625f, 0.8000000119f, sw, sh);
        EXPECT_EQ(sw, 960U);
        EXPECT_EQ(sh, 540U);
    }

    // 14. DX11 Engine-Ring 5-sample median spike filter & deadband safe-headroom probe recovery:
    //     Eliminates periodic 1-frame DX11 stalls AND 2-frame startup shader-compile bursts, while
    //     breaking GPU-downclock deadband traps (~76-82% budget) without oscillating at real GPU limits.
    {
        // Median3 & MedianUpTo5 checks
        EXPECT_NEAR(dynres::Median3(1.0f, 2.0f, 3.0f), 2.0f, 1e-6);
        EXPECT_NEAR(dynres::Median3(1.0f, 3.0f, 2.0f), 2.0f, 1e-6);
        EXPECT_NEAR(dynres::Median3(2.0f, 1.0f, 3.0f), 2.0f, 1e-6);
        EXPECT_NEAR(dynres::Median3(2.0f, 3.0f, 1.0f), 2.0f, 1e-6);
        EXPECT_NEAR(dynres::Median3(3.0f, 1.0f, 2.0f), 2.0f, 1e-6);
        EXPECT_NEAR(dynres::Median3(3.0f, 2.0f, 1.0f), 2.0f, 1e-6);
        EXPECT_NEAR(dynres::Median3(4.8f, 12.2f, 4.8f), 4.8f, 1e-6);
        EXPECT_NEAR(dynres::Median3(15.0f, 15.0f, 4.8f), 15.0f, 1e-6);

        const float burst2[5] = { 6.5f, 20.9f, 21.0f, 6.5f, 6.5f };
        EXPECT_NEAR(dynres::MedianUpTo5(burst2, 5U), 6.5f, 1e-6);
        const float burst3[5] = { 6.5f, 15.5f, 15.5f, 15.5f, 6.5f };
        EXPECT_NEAR(dynres::MedianUpTo5(burst3, 5U), 15.5f, 1e-6);

        dynres::Config dx11Cfg{};
        dx11Cfg.enabled  = true;
        dx11Cfg.mode     = dynres::DynResMode::Dynamic;
        dx11Cfg.minScale = 0.70f;
        dx11Cfg.maxScale = 1.00f;

        dynres::DynResController dx11Ctrl;
        dx11Ctrl.Reset();

        auto mkDx11 = [](float ms) {
            dynres::DynResController::StepInput in{};
            in.gpuMs             = ms;
            in.queryInvalid      = false;
            in.engineFpsCap      = 90.0f;
            in.baseImageScale    = 1.0f;
            in.gpuLagFrames      = 6U;
            in.isDuplicateSample = false;
            in.menuState         = dynres::GameMenuDynResState::PrioritizeFramerate;
            in.enableSpikeFilter = true;
            return in;
        };

        // Startup sample-1 isolated spike (18ms) followed by 4.8ms should not poison EMA or drop
        dx11Ctrl.Update(mkDx11(18.0f), dx11Cfg);
        dx11Ctrl.Update(mkDx11(4.8f), dx11Cfg);
        EXPECT_NEAR(dx11Ctrl.PeekTelemetry().lastEmaGpuMs, 4.8f, 0.05);
        for (int i = 0; i < 10; ++i) {
            dx11Ctrl.Update(mkDx11(4.8f), dx11Cfg);
        }
        EXPECT_NEAR(dx11Ctrl.CurrentScale(), 1.00f, 0.001);

        // Simulate 120 frames with periodic 1F DX11 stalls AND 2F startup shader-compile bursts (20.9, 21.0ms)
        float maxFilteredSeen = 0.0f;
        for (int i = 0; i < 120; ++i) {
            float rawMs = 4.8f;
            if ((i % 10) == 5) rawMs = (i == 55) ? 84.7f : 18.5f;
            if (i == 30 || i == 31) rawMs = 21.0f; // 2-frame shader-compile burst
            const auto st = dx11Ctrl.Update(mkDx11(rawMs), dx11Cfg);
            EXPECT_NEAR(st.desiredScale, 1.00f, 0.001);
            if (dx11Ctrl.PeekTelemetry().lastGpuMs > maxFilteredSeen) {
                maxFilteredSeen = dx11Ctrl.PeekTelemetry().lastGpuMs;
            }
            EXPECT_TRUE(dx11Ctrl.PeekTelemetry().lastEmaGpuMs < 5.2f);
        }
        EXPECT_TRUE(maxFilteredSeen < 5.0f);
        EXPECT_EQ(dx11Ctrl.PeekTelemetry().scaleDrops, 0ULL);

        // Genuine sustained GPU overload (3+ consecutive frames at 15.5ms @ 90fps) MUST fast-drop on 3rd frame!
        const auto s1 = dx11Ctrl.Update(mkDx11(15.5f), dx11Cfg); // 1st frame: held by Med5
        EXPECT_NEAR(s1.desiredScale, 1.00f, 0.001);
        const auto s2 = dx11Ctrl.Update(mkDx11(15.5f), dx11Cfg); // 2nd frame: held by Med5
        EXPECT_NEAR(s2.desiredScale, 1.00f, 0.001);
        const auto s3 = dx11Ctrl.Update(mkDx11(15.5f), dx11Cfg); // 3rd frame: Med5=15.5 -> severe drop!
        EXPECT_TRUE(s3.desiredScale < 0.85f);
        EXPECT_EQ(dx11Ctrl.PeekTelemetry().severeDrops, 1ULL);

        // GPU-downclock deadband trap test:
        // GPU parks at 8.50ms (76.5% of 11.11ms, just above RecoverThresholdPct=76% = 8.44ms)
        // with periodic 12.6ms DX11 spikes -> slow deadband probe MUST recover smoothly back to 1.000!
        for (int i = 0; i < 900; ++i) {
            const float rawMs = ((i % 10) == 4) ? 12.6f : 8.50f;
            dx11Ctrl.Update(mkDx11(rawMs), dx11Cfg);
        }
        EXPECT_NEAR(dx11Ctrl.CurrentScale(), 1.00f, 0.001);
        EXPECT_EQ(dx11Ctrl.PeekTelemetry().scaleDrops, 1ULL); // zero extra drops during deadband climb
        EXPECT_TRUE(dx11Ctrl.PeekTelemetry().scaleRecovers >= 5ULL);

        // Genuine GPU limit ceiling backoff test:
        // If scale <= 0.825 yields 8.8ms (in deadband) but scale > 0.825 yields 10.3ms (> 90% drop threshold),
        // exponential backoff must keep probes infrequent (<= 5 drops over 20 seconds @ 90fps).
        dynres::DynResController ceilCtrl;
        ceilCtrl.Reset();
        for (int i = 0; i < 8; ++i) ceilCtrl.Update(mkDx11(7.0f), dx11Cfg);
        for (int i = 0; i < 5; ++i) ceilCtrl.Update(mkDx11(15.5f), dx11Cfg); // drop to 0.82
        (void)ceilCtrl.ConsumeTelemetry();
        for (int i = 0; i < 1800; ++i) {
            const float rawMs = (ceilCtrl.CurrentScale() <= 0.825f) ? 8.80f : 10.30f;
            ceilCtrl.Update(mkDx11(rawMs), dx11Cfg);
        }
        const auto ceilTele = ceilCtrl.ConsumeTelemetry();
        EXPECT_TRUE(ceilTele.scaleDrops <= 5ULL);
        EXPECT_TRUE(ceilCtrl.CurrentScale() >= 0.78f && ceilCtrl.CurrentScale() <= 0.84f);
    }
}

int g_chainedCalls = 0;

int __fastcall Target6ArgOriginal(int x) {
    return x + 10;
}

using HookStubFn = int(__fastcall*)(int);
using Hook5ArgFn = int(__fastcall*)(int, int, int, int, std::uint8_t);
HookStubFn g_origA = nullptr;
HookStubFn g_origB = nullptr;
HookStubFn g_prevB = nullptr;
Hook5ArgFn g_origC = nullptr;

int __fastcall DetourA(int x) {
    return g_origA ? g_origA(x + 3) : x;
}

int __fastcall DetourB(int x) {
    g_chainedCalls += 1;
    return g_origB ? g_origB(x * 2) : x;
}

int __fastcall PreinstalledHookB(int x) {
    g_chainedCalls += 100;
    return g_prevB ? g_prevB(x + 1) : (x + 1);
}

int __fastcall DetourC5Arg(int a, int b, int c, int d, std::uint8_t e) {
    return g_origC ? g_origC(a + 1, b + 2, c + 3, d + 4, static_cast<std::uint8_t>(e + 5U)) : 0;
}

void TestAtomicHook6AndChaining() {
    auto* stubMem = reinterpret_cast<std::uint8_t*>(
        ::VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    EXPECT_TRUE(stubMem != nullptr);
    if (!stubMem) return;

    const auto base = reinterpret_cast<std::uintptr_t>(stubMem);
    EXPECT_TRUE(dynres::hook::InitArena(base, base + 4096));

    // Stub A at +0x100 (8B aligned): 6-byte prologue (40 53 48 83 EC 20 = push rbx; sub rsp, 0x20)
    // followed by `lea eax, [rcx + 7]; add rsp, 0x20; pop rbx; ret`
    std::uint8_t* siteA = stubMem + 0x100;
    const std::uint8_t orig6A[6] = { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x20 };
    std::memcpy(siteA, orig6A, 6);
    const std::uint8_t bodyA[] = { 0x8D, 0x41, 0x07, 0x48, 0x83, 0xC4, 0x20, 0x5B, 0xC3 };
    std::memcpy(siteA + 6, bodyA, sizeof(bodyA));

    EXPECT_TRUE(dynres::hook::PrepareDetour(
        reinterpret_cast<std::uintptr_t>(siteA),
        6U,
        reinterpret_cast<void*>(&DetourA),
        reinterpret_cast<void**>(&g_origA),
        orig6A));

    // Stub B at +0x200: E9 -> in-page FF25 relay -> PreinstalledHookB -> Target6ArgOriginal
    std::uint8_t* relayB = stubMem + 0x400;
    relayB[0] = 0xFF; relayB[1] = 0x25;
    relayB[2] = 0x00; relayB[3] = 0x00; relayB[4] = 0x00; relayB[5] = 0x00;
    const auto prevAddr = reinterpret_cast<std::uint64_t>(&PreinstalledHookB);
    std::memcpy(relayB + 6, &prevAddr, 8);

    std::uint8_t* siteB = stubMem + 0x200;
    std::memcpy(siteB, orig6A, 6);
    g_prevB = &Target6ArgOriginal;
    siteB[0] = 0xE9;
    const auto relB = static_cast<std::int32_t>(
        reinterpret_cast<std::intptr_t>(relayB) -
        reinterpret_cast<std::intptr_t>(siteB + 5));
    std::memcpy(siteB + 1, &relB, 4);

    EXPECT_TRUE(dynres::hook::PrepareDetour(
        reinterpret_cast<std::uintptr_t>(siteB),
        6U,
        reinterpret_cast<void*>(&DetourB),
        reinterpret_cast<void**>(&g_origB),
        orig6A));

    // Stub C at +0x300 (16B aligned): exact 5-byte prologue of cDraw::drawScene @ 0x1423C3790
    // (`44 89 44 24 18` = `mov [rsp+0x18], r8d`), verifying 5-arg stack forwarding (`[rsp+0x28]`).
    std::uint8_t* siteC = stubMem + 0x300;
    const std::uint8_t orig5C[5] = { 0x44, 0x89, 0x44, 0x24, 0x18 };
    const std::uint8_t bodyC[] = {
        0x8B, 0x44, 0x24, 0x18,       // mov eax, [rsp+0x18] (stored r8d)
        0x03, 0xC1,                   // add eax, ecx
        0x03, 0xC2,                   // add eax, edx
        0x41, 0x03, 0xC1,             // add eax, r9d
        0x0F, 0xB6, 0x4C, 0x24, 0x28, // movzx ecx, byte ptr [rsp+0x28] (5th arg)
        0x03, 0xC1,                   // add eax, ecx
        0xC3                          // ret
    };
    std::memcpy(siteC, orig5C, sizeof(orig5C));
    std::memcpy(siteC + sizeof(orig5C), bodyC, sizeof(bodyC));

    EXPECT_TRUE(dynres::hook::PrepareDetour(
        reinterpret_cast<std::uintptr_t>(siteC),
        5U,
        reinterpret_cast<void*>(&DetourC5Arg),
        reinterpret_cast<void**>(&g_origC),
        orig5C));

    EXPECT_TRUE(dynres::hook::FinalizeAndInstallAll());

    // Verify 6th byte at siteA was NOP-padded cleanly & DetourA(5) -> origA(8) = 15
    EXPECT_EQ(siteA[5], 0x90U);
    const auto callA = reinterpret_cast<HookStubFn>(siteA);
    EXPECT_EQ(callA(5), 15);

    // Verify chained callB(5): DetourB(5) -> PreinstalledHookB(10) -> Target6ArgOriginal(11) = 21
    g_chainedCalls = 0;
    const auto callB = reinterpret_cast<HookStubFn>(siteB);
    EXPECT_EQ(callB(5), 21);
    EXPECT_EQ(g_chainedCalls, 101);

    // Verify 5-byte drawScene prologue hook & 5-arg stack preservation:
    // DetourC5Arg(10, 20, 30, 40, 50) -> origC(11, 22, 33, 44, 55) = 165
    const auto callC = reinterpret_cast<Hook5ArgFn>(siteC);
    EXPECT_EQ(callC(10, 20, 30, 40, 50U), 165);

    dynres::hook::RemoveAllHooks();
    EXPECT_TRUE(std::memcmp(siteA, orig6A, 6) == 0);
    EXPECT_TRUE(std::memcmp(siteC, orig5C, 5) == 0);
    ::VirtualFree(stubMem, 0, MEM_RELEASE);
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestProloguesAgainstTextBin();
    TestConfigParsing();
    TestOverlayIntegrationHelpers();
    TestDynResController();
    TestAtomicHook6AndChaining();

    std::printf("\nSummary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
