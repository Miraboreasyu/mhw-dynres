#pragma once
// ============================================================================
//  Unified 2D Overlay Integration (`mhw_overlay.dll`) for `mhw_dynres`
//  - Lazy acquisition (handles alphabetical load before `mhw_overlay.dll`)
//  - Graceful standalone fallback when `mhw_overlay.dll` is absent
//  - Registers `"DynRes"` tab (sortOrder 30) & `"DynRes Status Pill"` layer (zOrder 30, OFF by default)
//  - Suppresses raw `F10` mode cycling when `mhw_overlay.dll` owns `F10`
// ============================================================================
#include "dynres_config.h"
#include "dynres_controller.h"

#include <cstddef>
#include <cstdint>

namespace dynres::overlay {

constexpr int kOverlayPanelDefaultVk = 0x79; // VK_F10

struct LiveStats {
    bool                enabled            = true;
    DynResMode          mode               = DynResMode::Menu;
    GameMenuDynResState menuState          = GameMenuDynResState::Off;
    bool                controllerActive   = false;
    bool                waitingForFpsCap   = false;
    bool                usedFreshD3D12     = false;
    bool                hasValidGpu        = false;
    bool                casActive          = false;
    float               baseScale          = 1.0f;
    float               currentScale       = 1.0f;
    float               desiredScale       = 1.0f;
    float               sessionMinScale    = 1.0f;
    std::uint32_t       vpW                = 0U;
    std::uint32_t       vpH                = 0U;
    std::uint32_t       scaledW            = 0U;
    std::uint32_t       scaledH            = 0U;
    float               effectiveTargetFps = 0.0f;
    float               engineFpsCap       = 0.0f;
    float               currentFps         = 0.0f;
    float               lastGpuMs          = 0.0f;
    float               emaGpuMs           = 0.0f;
    float               avgGpuMs           = 0.0f;
    float               maxGpuMs           = 0.0f;
    std::uint32_t       gpuLagFrames       = 6U;
    std::uint64_t       totalDrops         = 0ULL;
    std::uint64_t       totalSevereDrops   = 0ULL;
    std::uint64_t       totalRecovers      = 0ULL;
};

struct HostBridge {
    void (*getState)(Config& outCfg, LiveStats& outStats) = nullptr;
    void (*applyConfig)(const Config& newCfg, const char* logReason) = nullptr;
    bool (*saveIni)(const Config& cfg) = nullptr;
    bool (*reloadIni)(Config& outCfg) = nullptr;
    void (*resetStats)() = nullptr;
};

// Pure testable helpers (usable without mhw_overlay.dll)
bool ShouldSuppressRawHotkey(int vk, bool overlayActive, bool overlayCapturingKeyboard) noexcept;
void FormatHudPillText(const LiveStats& stats, char* outBuf, std::size_t bufCap) noexcept;
std::uint32_t ComputeHudLayerFlags(bool showHudPill) noexcept;

// Runtime lifecycle (called from dllmain.cpp; never call while holding g_stateMx)
void Initialize(const HostBridge& bridge) noexcept;
void TickLazyAcquire(bool initialShowHudPill) noexcept;
void SyncHudLayerVisibility(bool visible) noexcept;
bool IsOverlayAcquired() noexcept;
bool IsOverlayCapturingKeyboard() noexcept;
void Shutdown() noexcept;

} // namespace dynres::overlay
