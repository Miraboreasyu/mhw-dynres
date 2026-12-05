#pragma once
// ============================================================================
//  Configuration, Hotkeys & Session Logging for `mhw_dynres`
// ============================================================================
#include <cstdint>
#include <string>

namespace dynres {

enum class DynResMode : std::uint8_t {
    Menu        = 0,
    Dynamic     = 1,
    Fixed85     = 2,
    Fixed75     = 3,
    FixedCustom = 4
};

struct Config {
    bool          enabled               = true;
    DynResMode    mode                  = DynResMode::Menu;
    float         targetFps             = 0.0f;   // 0 = auto-match game FrameRate cap (30..240; No Limit = dynamic standby at 1.00)
    float         minScale              = 0.70f;  // Lower scale limit [0.50 .. 1.00]
    float         minScaleResolution    = 0.82f;  // Lower scale limit when Menu=Variable (Prioritize Resolution)
    float         maxScale              = 1.00f;  // Upper scale limit [minScale .. 1.00]
    float         fixedScale            = 0.80f;  // Used when Mode=fixed
    float         dropThresholdPct      = 90.0f;  // GPU ms > budget * pct/100 triggers drop
    float         recoverThresholdPct   = 76.0f;  // GPU ms < budget * pct/100 triggers recover
    float         maxDropStep           = 0.08f;  // Max scale drop per adjustment step
    float         recoverStep           = 0.02f;  // Step size when recovering back to MaxScale
    float         severeThresholdPct    = 115.0f; // GPU ms >= budget * pct/100 triggers 1F fast drop
    float         severeMaxDropStep     = 0.18f;  // Max single-step drop during severe spikes
    std::uint32_t dropConfirmFrames     = 2U;     // Consecutive over-budget samples before drop
    std::uint32_t dropCooldownFrames    = 6U;     // Settle window matching MHW 6-slot GPU query ring
    std::uint32_t recoverCooldownFrames = 24U;    // Stable under-budget frames before step up
    int           vkTogglePlugin        = 0x78;   // VK_F9
    int           vkCycleMode           = 0x79;   // VK_F10 (suppressed when mhw_overlay is active)
    int           vkReloadIni           = 0x7A;   // VK_F11
    std::uint32_t telemetryLogSec       = 10U;    // Periodic log interval (0 = manual F11 only)
    bool          showHudPill           = false;  // Compact corner HUD pill in mhw_overlay (opt-in; default OFF)
};

const char* DynResModeName(DynResMode m) noexcept;
void   FinalizeConfigBounds(Config& cfg) noexcept;
Config ParseConfigContent(const std::string& content);
std::string FormatConfigContent(const Config& cfg);
int    ParseVirtualKey(const std::string& raw, int fallback);
const char* VirtualKeyShortLabel(int vk, char outBuf[16]) noexcept;

// Runtime Win32 file/log helpers (implemented in dynres_config.cpp)
void InitLog();
void CloseLog();
void Log(const char* fmt, ...);
std::string DllDirectory();
Config LoadConfig();
bool SaveConfig(const Config& cfg);
bool HotReloadConfigIfChanged(Config& ioCfg);

} // namespace dynres
