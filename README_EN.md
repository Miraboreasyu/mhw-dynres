# mhw-dynres (`mhw_dynres.dll`)

> [中文说明](README.md)

A **GPU-hardware-timestamp-driven dynamic resolution plugin** for **Monster Hunter: World — Iceborne (Steam 15.23, Build `15539686`)** (Stracker's Loader plugin, **2 hooks total**, **DX12 + DX11**, **SDR + HDR**, **FidelityFX CAS / DLSS compatible**, **0-ULP TAS-safe**).

---

## Why This Exists: MHW's Built-in "Variable" Resolution Is Hardcoded for Console 30/60 FPS

Disassembly of `sMhRender::updateDynamicResolution` (`0x14229ED30`) and the graphics-option applier (`FUN_14043EEB0`) in 15.23 reveals why vanilla Variable Resolution fails on modern PC setups:

| Aspect | Vanilla MHW "Variable" Resolution | `mhw-dynres` |
| :--- | :--- | :--- |
| **Framerate Target** | Ignores your PC FPS cap (defaults to hardcoded ~`38 / 42 ms` console-era thresholds; only swaps static constant pairs) | Automatically reads in-game `mMaxFps` (`sMain + 0x5C`, `30..240 FPS`; stays idle at `1.00` when set to "No Limit" unless manual `TargetFps` is configured) |
| **Scaling Granularity** | 6 coarse discrete integer levels (`±1` step at a time) | Continuous **square-root proportional scaling** with engine-native **16-pixel width alignment** and exact `1.000` recovery snap |
| **CPU / GPU Separation** | Mixes GPU time with `mActualFps` and present-stall timing | Driven **strictly by hardware GPU frame time** — never drops resolution during CPU-bound stalls |
| **Timestamp Latency** | Reads a **6-frame-stale** query slot (`+0x1F518`) | On DX12, reads directly from MHW's persistently mapped timestamp readback ring (`cD3DRender + 0x1670`) with strict monotonicity validation (~**3 frames lag**; clean fallback to `+0x1F518` on DX11) |
| **Sudden VFX Spikes** | Slow single-step reaction during Fatalis / Lunastra breath explosions | **1-frame severe-spike fast drop** (`>= 115%` budget triggers up to `-0.18` immediately) + hysteresis deadband |
| **Customizability** | No floor, no threshold tuning, locked behind losing `Image Quality = High` | Natively hijacks in-game **Variable** presets (`Mode=menu`) + `0.5s` hot-reloadable `mhw_dynres.ini` + hotkeys + optional **[`mhw-overlay`](https://github.com/Miraboreasyu/mhw-overlay)** live UI & telemetry |

---

## Observed 4K HDR DX12 Performance (Fatalis Combat)

Tested on **RX 9070 XT, 3840×2160 HDR, DirectX 12, 90 FPS cap** during full Fatalis hunts:

- Locked **`89.6 ~ 90.0 FPS`** across 7+ minutes of continuous combat (40+ consecutive 10-second telemetry windows);
- Even when sudden close-range flame breath spiked raw GPU frame time to **`18.89 ms`**, the severe-spike fast path caught it in 1 frame (`0.820` scale) and held **`89.6 FPS` (`11.16 ms`)**;
- Typical combat stays at **`92% ~ 100%`** (`3520x1980 ~ 3840x2160`), recovering smoothly to exact native `3840x2160` as soon as the GPU clears up, while keeping all UI/HUD at native 4K.

> **DX11 & deadband recovery note (v1.1.2)**: On **DX12**, the plugin achieves ~3-frame readback lag without touching any D3D API. On **DX11**, timestamps live behind driver-managed `ID3D11Query` objects read on the render thread (`ID3D11DeviceContext::GetData`), so to stay race-free it safely falls back to the 6-frame `+0x1F518` ring with `endTs` deduplication and a **5-sample median spike filter (`Med5`)** that eliminates periodic 1-frame DX11 stalls and 2-frame startup shader-compile bursts without delaying sustained overload drops. Both DX11 and DX12 also include a **lower-deadband safe-headroom probe** (`[RecoverThreshold, midpoint]`) with exponential ceiling backoff so dynamic GPU downclocking under an FPS cap never traps render scale below `1.000`.

---

## Installation & Usage

### Requirements
- *Monster Hunter: World — Iceborne* Steam **15.23** (`Build 15539686`)
- **Stracker's Loader** (`dinput8.dll`) or compatible plugin loader

### Install
1. Copy **`mhw_dynres.dll`** and **`mhw_dynres.ini`** to:
   ```text
   <GameDir>\nativePC\plugins\
   ```
2. Runtime telemetry and rotated previous logs are written alongside the DLL as `mhw_dynres.log` / `mhw_dynres.prev.log`.

### Usage Modes

1. **Default (`Mode=menu`): Native In-Game Menu Integration**
   No `.gui` or asset mods needed — simply use **Options -> Display -> Image Quality**:
   - **Low / Mid / High**: Plugin stays idle and passes through cleanly (preserving static `Low`/`Mid`/`High` scales).
   - **Variable (Prioritize Resolution)**: Sharp GPU DynRes (`MinScaleResolution=0.82`–`1.00`, gentler thresholds & step size).
   - **Variable (Prioritize Framerate)**: Full framerate-lock GPU DynRes (`MinScale=0.70`–`1.00`).

2. **Always-On Override (`Mode=dynamic`, compatible with `Image Quality = High` + `FidelityFX CAS`)**
   To pair dynamic scaling with MHW's built-in **High** preset and **FidelityFX CAS** sharpening:
   - Press **`F10`** in-game (or use the `DynRes` tab when `mhw_overlay.dll` is loaded) to switch to `dynamic`, or set `Mode=dynamic` in `mhw_dynres.ini`.
   - **v1.1.1 Engine Bug Fix**: Vanilla MHW locks `ContentScale = 1.00` whenever `FidelityFX CAS` (`0.80x` base render scale) or `DLSS` is active, and `cDraw::drawScene` (`0x1423C7946` / `0x1423C7A49`) erroneously checks `cScene->mContentScale == 1.0f` even after `CSCASFilter` / `DLSS` has already upscaled `PostTarget` into full-resolution `UpscaleOut` (`cScene + 0x6A0`) — causing `System_Copy` to crop `[0..S, 0..S]` a second time and push the viewport offscreen. v1.1.1 fixes this in `cDraw::drawScene` so `CSCASFilter` upscales the dynamic sub-rect (`0.50x..0.80x`) cleanly to full screen in a single pass via 1:1 `CopyTextureRegion`.

### Optional: `mhw-overlay` Unified Overlay Integration (v1.1.0+)

`mhw-dynres` works **100% standalone**, with zero hard dependency on any overlay DLL. When **[`Miraboreasyu/mhw-overlay`](https://github.com/Miraboreasyu/mhw-overlay)** (`mhw_overlay.dll`, ABI v1) is also installed, `mhw_dynres.dll` discovers it dynamically at runtime (keeping its minimal `KERNEL32.dll` + `USER32.dll` import table unchanged):

- **`DynRes` Tab** (open the unified panel with `F10` or gamepad `LB + Start`):
  - **Live Telemetry**: status pill (`ACTIVE` / `IDLE (MENU)` / `STANDBY` / `DISABLED`), real-time render scale & internal resolution, current FPS & target budget, hardware GPU timing (`EMA` / `Avg` / `Max` ms + DX12 / engine timestamp lag), session counters (`Drops`, `Severe Drops`, `Recovers`, `Min Scale`), plus live scale & GPU load progress bars.
  - **Live Controls**: `Enable DynRes` toggle, `Mode` selector (`Menu (Follow Game)`, `Dynamic (Always On)`, `Fixed 85%`, `Fixed 75%`, `Fixed (Custom)`), `Target FPS` / `Min Scale` / `Min Scale (Res)` / `Max Scale` / `Fixed Scale` sliders, and collapsible `Advanced Tuning` (thresholds, steps, cooldowns, log interval).
  - **INI & Session Actions**: **`Save INI`** (preserves existing comments/formatting in `mhw_dynres.ini`), **`Reload INI`**, and **`Reset Stats`**.
- **Opt-In Corner HUD Widget (`DynRes Status Pill`)**:
  - Hidden by default (`ShowHudPill=0`) to keep the screen uncluttered; when enabled, shows a compact top-right status pill (status dot, render scale & internal resolution, GPU EMA ms).
  - Toggleable from **`DynRes`** (`Show Corner HUD Pill`) or **`Overlay -> HUD Widgets -> DynRes Status Pill`**, with full layer opacity and Clean Screenshot support.
- **Automatic `F10` Hotkey Coexistence**:
  - When `mhw_overlay.dll` is loaded, raw `F10` (`KeyCycleMode=F10`) is automatically suppressed so it never conflicts with `mhw-overlay`'s **`F10` panel toggle** (switch modes via the `DynRes` tab, or rebind `KeyCycleMode` in `mhw_dynres.ini` to a non-`F10` key).
  - When `mhw_overlay.dll` is absent, `mhw-dynres` falls back seamlessly to standalone mode with full `F9` / `F10` / `F11` hotkey support.

---

## Hotkeys & Configuration (`mhw_dynres.ini`)

Edits to `nativePC\plugins\mhw_dynres.ini` auto-reload within ~0.5s. Hotkeys trigger only while the MHW window has foreground focus, chat/text input is closed, and no overlay panel is capturing keyboard input:

| Hotkey | Action |
| :--- | :--- |
| **`F9`** | Master toggle ON / OFF (OFF cleanly restores `1.000` scale and passes through) |
| **`F10`** | Cycle mode: `menu -> dynamic -> fixed_85 -> fixed_75 -> menu` (automatically suppressed when `mhw_overlay.dll` is loaded to avoid colliding with the `F10` panel toggle; switch mode in the `DynRes` tab or rebind `KeyCycleMode`) |
| **`F11`** | Force-reload `mhw_dynres.ini` & flush live telemetry to `mhw_dynres.log` |

### Key Settings

| Key | Default | Description |
| :--- | :--- | :--- |
| `Enabled` | `1` | Master switch (`1` active, `0` vanilla passthrough) |
| `Mode` | `menu` | `menu` (follow in-game Image Quality), `dynamic` (always-on), `fixed_85`, `fixed_75`, or `fixed` |
| `TargetFps` | `0` | Target FPS budget (`0` = auto-match in-game Frame Rate cap `30..240`; if set to `No Limit` with `TargetFps=0`, dynamic modes stay idle at `1.00`; fixed modes and explicit `TargetFps` still apply) |
| `MinScale` | `0.70` | Minimum scale in `dynamic` / `Variable (Prioritize Framerate)` mode (`>= 0.50`) |
| `MinScaleResolution` | `0.82` | Minimum scale in `Variable (Prioritize Resolution)` mode |
| `MaxScale` | `1.00` | Maximum render scale ceiling |
| `FixedScale` | `0.80` | Locked scale when `Mode=fixed` |
| `DropThresholdPct` | `90` | Percentage of frame budget that triggers normal step-down |
| `RecoverThresholdPct` | `76` | Percentage of frame budget below which scale steps back up |
| `MaxDropStep` / `RecoverStep` | `0.08` / `0.02` | Normal down / up adjustment step size |
| `SevereThresholdPct` / `SevereMaxDropStep` | `115` / `0.18` | 1-frame immediate fast-drop threshold & max step for sudden GPU spikes |
| `DropConfirmFrames` / `DropCooldownFrames` / `RecoverCooldownFrames` | `2` / `6` / `24` | Confirmation streak, settle window cap (`clamp(lag+1, 2, 6)`), and recovery stability window |
| `TelemetryLogSec` | `10` | Periodic stats interval in `mhw_dynres.log` (`0` = manual `F11` only) |
| `ShowHudPill` | `0` | Default visibility of the `mhw-overlay` corner widget `DynRes Status Pill` (`0` hidden, `1` visible; also toggleable in `DynRes` or `Overlay -> HUD Widgets`) |

---

## Architecture & Safety

- **Minimal Two-Hook Design**: Hooks only **`sMhRender::updateDynamicResolution` (`RVA 0x0229ED30`)** and **`cDraw::drawScene` (`RVA 0x023C3790`, fixing vanilla's post-CAS/DLSS `UpscaleOut` double-crop bug)** via atomic 64-bit CAS over aligned prologues, sealing its single 4 KB trampoline page as `PAGE_EXECUTE_READ` (zero permanent RWX memory).
- **Hook-Chaining Friendly**: Cleanly chains over pre-existing canonical `E9` / `FF 25` detours.
- **Zero Visual / Gameplay Side Effects**: Calls the engine's own `sMhRender::setContentScale` (`RVA 0x0229BD70`); allocates zero render targets, touches zero shadow/particle/SSR passes, and preserves 0-ULP TAS determinism.
- **Minimal Dependencies**: `mhw_dynres.dll` imports strictly `KERNEL32.dll` and `USER32.dll`.

---

## Building & Testing

Requires Visual Studio 2022 / Build Tools with the x64 MSVC toolchain:

```bat
:: Build build\mhw_dynres.dll
build.bat

:: Build and deploy to Steam MHW directory (or set MHW_GAME_DIR for custom install paths)
build.bat --deploy

:: Run offline unit tests (controller math, hysteresis, spike defense, DX12 ring selection, hook engine)
run_tests.bat
```

If you have an unpacked Steam 15.23 `.text` binary, set `MHW_TEXT_BIN` before running `run_tests.bat` to also verify the 16-byte function prologues byte-for-byte:

```bat
set MHW_TEXT_BIN=path\to\text_1523.bin
run_tests.bat
```

---

## License

[MIT License](LICENSE)
