#pragma once
// ============================================================================
//  MHW:I 15.23 (Steam Build 15539686, ImageBase 0x140000000) Verified RVAs,
//  Prologues & Offsets for `mhw_dynres` (GPU-Driven Dynamic Resolution)
// ============================================================================
#include <cstddef>
#include <cstdint>

namespace dynres::addr {

// ============================================================================
//  1. Verified Function RVAs & 16-Byte Prologues (ImageBase 0x140000000)
// ============================================================================
// Called unconditionally once per frame from `sRender::endFrameAndPresent @ 0x1422982E2`
// right before `0x142298322..0x142298373` pushes `[sMhRender+0x1F0]` into mRenderTarget.
constexpr std::uint32_t kRvaUpdateDynamicResolution = 0x0229ED30U; // patchLen = 6 (40 53 48 83 EC 20)
constexpr std::size_t   kPatchLenUpdateDynRes       = 6U;

// `sMhRender::setContentScale(sMhRender* rcx, float xmm1)`:
// enforces `0.5f / [rcx+0x204]` floor, `<= 1.0f` ceiling, and 16-pixel width alignment
// (`and eax, 0xFFFFFFF0`), then stores `[rcx+0x1F0]` with zero RT reallocation.
constexpr std::uint32_t kRvaSetContentScale         = 0x0229BD70U;

// `cDraw::drawScene(cDraw* rcx, cScene* rdx, uint32_t r8d, const char* r9, uint8_t stackArg5)`:
// records 3D/post passes and DrawPass 0x10 upscale (DLSS @ 0x1423C7691 / FidelityFX CAS @ 0x1423C7816)
// followed by final copy into RTScreen @ 0x1423C7831..0x1423C7B08.
// Vanilla bug: 0x1423C7946 & 0x1423C7A49 compare `1.0f == [cScene+0x6B0]` without checking whether
// CAS or DLSS already upscaled `PostTarget` into full-screen `UpscaleOut` (`[cScene+0x6A0]`), causing
// `System_Copy` to re-crop `[0..S, 0..S]` of `UpscaleOut` (pushing the rendered scene offscreen).
constexpr std::uint32_t kRvaCDrawDrawScene          = 0x023C3790U; // patchLen = 5 (44 89 44 24 18)
constexpr std::size_t   kPatchLenCDrawDrawScene     = 5U;

struct PrologueSpec {
    const char*   name;
    std::uint32_t rva;
    std::size_t   patchLen;
    std::uint8_t  prologue[16];
};

inline constexpr PrologueSpec kPrologueChecks[] = {
    {
        "sMhRender::updateDynamicResolution",
        kRvaUpdateDynamicResolution,
        kPatchLenUpdateDynRes,
        { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x80, 0xB9, 0xF4, 0xB3, 0x07, 0x00, 0x00, 0x48, 0x8B, 0xD9 }
    },
    {
        "sMhRender::setContentScale",
        kRvaSetContentScale,
        0U,
        { 0xF3, 0x0F, 0x10, 0x15, 0xDC, 0x40, 0xBB, 0x00, 0xF3, 0x0F, 0x5E, 0x91, 0x04, 0x02, 0x00, 0x00 }
    },
    {
        "cDraw::drawScene",
        kRvaCDrawDrawScene,
        kPatchLenCDrawDrawScene,
        { 0x44, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x54, 0x24, 0x10, 0x55, 0x53, 0x41, 0x54, 0x41, 0x55 }
    }
};
inline constexpr std::size_t kPrologueCheckCount = sizeof(kPrologueChecks) / sizeof(kPrologueChecks[0]);

// ============================================================================
//  2. Global Singletons & Struct Offsets
// ============================================================================
constexpr std::uint32_t kRvaSMainInstance           = 0x051C4148U; // sMain*
constexpr std::uint32_t kRvaSMhRenderInstance       = 0x051C4480U; // sMhRender*
constexpr std::uint32_t kRvaSMhInputTextInstance    = 0x04CB8498U; // sMhInputText*
constexpr std::uint32_t kRvaCD3DRenderInstance      = 0x051C7050U; // cD3DRender*
constexpr std::uint32_t kRvaIsD3D12Byte             = 0x051CC080U; // uint8_t: 0=DX11, !=0=DX12

// Vanilla Variable Resolution threshold triples in .rdata (`FUN_14043EEB0`)
constexpr std::uint32_t kRvaVarResUpThr             = 0x02F74AE4U; // Case 3: Prioritize Resolution
constexpr std::uint32_t kRvaVarResDownThr           = 0x02F74AE8U;
constexpr std::uint32_t kRvaVarResRatio             = 0x02F74AD0U;
constexpr std::uint32_t kRvaVarFpsUpThr             = 0x02F20354U; // Case 4: Prioritize Framerate
constexpr std::uint32_t kRvaVarFpsDownThr           = 0x02F74AE0U;
constexpr std::uint32_t kRvaVarFpsRatio             = 0x02F74ACCU;

// sMain offsets (`sMain::populatePropertyList @ 0x14225D5D0`, `FUN_14043E160`)
constexpr std::size_t   kOffSMainBaseFps            = 0x0058U; // float: fixed 60.0 simulation base rate
constexpr std::size_t   kOffSMainMaxFps             = 0x005CU; // float: mMaxFps (30/60/90/120/144/165/240; 300=No Limit)
constexpr std::size_t   kOffSMainActualFps          = 0x0064U; // float: mActualFps

// sMhRender offsets (`0x142293480`, `0x1422982E2..0x142298373`, `0x14229BD70`, `0x1423C6BB6..0x1423C76C9`)
constexpr std::size_t   kOffRenderCD3D              = 0x0078U; // cD3DRender*
constexpr std::size_t   kOffRenderDlssReady         = 0x00A6U; // uint8_t: DLSS enabled/ready flag
constexpr std::size_t   kOffRenderUpscaleFlags      = 0x00B4U; // uint8_t: bit 1 (0x02) = DLSS scene upscale active
constexpr std::size_t   kOffRenderUseCas            = 0x00BCU; // uint8_t: mUseCAS (0=Off, 1=FidelityFX CAS On)
constexpr std::size_t   kOffRenderViewportW         = 0x0198U; // uint32_t full output width
constexpr std::size_t   kOffRenderViewportH         = 0x019CU; // uint32_t full output height
constexpr std::size_t   kOffRenderContentScale      = 0x01F0U; // float pending render scale
constexpr std::size_t   kOffRenderAppliedScale      = 0x01F4U; // float last applied render scale
constexpr std::size_t   kOffRenderBaseImageScale    = 0x0204U; // float base Image Quality / CAS (0.80) / DLSS scale
constexpr std::size_t   kOffRenderActualScale       = 0x0208U; // float clamp(appliedScale * baseImageScale, 0.5, 1.0)
constexpr std::size_t   kOffRenderGpuFreq           = 0x1F510U; // uint64_t GPU timestamp frequency
constexpr std::size_t   kOffRenderGpuTimeSec        = 0x1F518U; // float GPU frame time in seconds (~6F ring)
constexpr std::size_t   kOffRenderGpuBeginQueries   = 0x1F468U; // void*[6] begin timestamp query wrappers
constexpr std::size_t   kOffRenderGpuEndQueries     = 0x1F498U; // void*[6] end timestamp query wrappers
constexpr std::size_t   kOffRenderGpuBeginTs        = 0x1F500U; // uint64_t 6F-old reference begin timestamp
constexpr std::size_t   kOffRenderGpuEndTs          = 0x1F508U; // uint64_t 6F-old reference end timestamp
constexpr std::size_t   kOffRenderDynResActive      = 0x7B3B0U; // uint8_t: 0=Static/Off, 1=Variable(Res/FPS)
constexpr std::size_t   kOffRenderDynResUpThr       = 0x7B3C0U; // float: vanilla up threshold
constexpr std::size_t   kOffRenderDynResDownThr     = 0x7B3C4U; // float: vanilla down threshold
constexpr std::size_t   kOffRenderDynResRatio       = 0x7B3C8U; // float: vanilla rfps ratio
constexpr std::size_t   kOffRenderGpuQueryInvalid   = 0x7B3F4U; // uint8_t query/freq invalid skip flag

// cScene offsets (`0x1423C38A8..0x1423C7A49`, `0x14255BA70`, `0x14255CFB0`, `0x14255D700`)
constexpr std::size_t   kOffSceneFlags              = 0x0058U; // uint32_t scene feature flags
constexpr std::uint32_t kSceneFlagTemporalUpsample  = 0x00800000U; // bit 23: CSTemporalUpsample active
constexpr std::size_t   kOffScenePostTarget         = 0x0420U; // void* RTPostTarget wrapper
constexpr std::size_t   kOffSceneUpscaleOut         = 0x06A0U; // nDraw::Texture* full-screen UpscaleOut (CAS/DLSS)
constexpr std::size_t   kOffSceneHasUpscaleOut      = 0x06A8U; // uint8_t UpscaleOut allocated/enabled flag
constexpr std::size_t   kOffSceneContentScale       = 0x06B0U; // float mContentScale
constexpr std::size_t   kOffSceneContentScaleBase   = 0x06B4U; // float mContentScaleBase (0.80 when CAS is On)
constexpr std::size_t   kOffSceneContentScaleActual = 0x06B8U; // float mContentScaleActual

// cD3DRender & DX12 timestamp ring offsets (`0x1423A70C2`, `0x1424E94B0`, `0x1425A09D0`, `0x1423C76AF..DE`)
constexpr std::size_t   kOffD3DSwapHwnd             = 0x01460U; // HWND swapchain window
constexpr std::size_t   kOffD3DTimestampReadback    = 0x01670U; // uint64_t[1024] mapped DX12 timestamp readback buffer
constexpr std::size_t   kOffD3DPresentWaitMs        = 0x01680U; // float present stall ms
constexpr std::size_t   kOffD3DNgxContext           = 0x42700U; // void* NGX/DLSS context pointer
constexpr std::size_t   kOffD3DNgxReady             = 0x42718U; // uint8_t NGX/DLSS active byte
constexpr std::uint32_t kD3DTimestampRingSize       = 1024U;
constexpr std::size_t   kOffGpuQueryInner           = 0x0060U;  // query wrapper -> DX12 query inner
constexpr std::size_t   kOffGpuQueryD3D12SlotIdx    = 0x0010U;  // int32_t index into [cD3DRender+0x1670]

// Text input focus guard (`0x1404810F0` / `0x1423AF770`)
constexpr std::size_t   kOffInputTextEditor         = 0x1D9E8U;
constexpr std::size_t   kOffMhInputTextUnfocused    = 0x1DA00U;
constexpr std::size_t   kOffInputEditorState        = 0x0188U;

} // namespace dynres::addr
