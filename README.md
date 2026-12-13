# mhw-dynres (`mhw_dynres.dll`)

> [English README](README_EN.md)

面向 **Monster Hunter: World — Iceborne（Steam 15.23，Build `15539686`）** 的 **GPU 硬件时间戳驱动动态分辨率插件**（Stracker's Loader 原生插件，**极简 2-Hook 架构**，完整支持 **DX12 + DX11**、**SDR + HDR**、**FidelityFX CAS / DLSS 联动缩放** 与 **0-ULP TAS 确定性**）。

---

## 为什么做它：MHW 原版“可变分辨率”基本上是个主机时代硬编码遗留物

反汇编 15.23 的 `sMhRender::updateDynamicResolution`（`0x14229ED30`）与选项初始化函数后，原版动态分辨率掉链子的原因非常明确：

| 对比项 | MHW 原版「可变」分辨率 | `mhw-dynres` |
| :--- | :--- | :--- |
| **帧率目标来源** | 忽略你的帧率设置（默认硬编码约 `38 / 42 ms`，针对主机 30/60 FPS 时代调参） | 自动读取游戏内实际帧率上限 `mMaxFps`（`sMain + 0x5C`，支持 `30..240 FPS`；游戏设为“无上限”时自动待机不缩放，也可在 INI 中手动指定 `TargetFps`） |
| **缩放精度** | 仅 6 档离散整数台阶（每次硬跳 ±1 档） | **连续平方根比例计算** + 引擎原生 **16 像素宽度对齐**，平稳无明显突变，空闲精确贴合回 `1.000` |
| **CPU / GPU 解耦** | 把硬件 GPU 时间与 `mActualFps`、`Present` 等待混在一起判断 | 严格只看 **GPU 硬件帧耗时**，CPU 瓶颈帧绝不误伤画质 |
| **时间戳延迟** | 只读 6 帧前已完成的查询结果（`+0x1F518`） | DX12 下直接读取映射回读环形区（`cD3DRender + 0x1670`），经严格单调性校验把延迟从 **6 帧压到 ~3 帧**（DX11 自动安全回退 `+0x1F518`） |
| **突发特效尖峰** | 无快速通道，遇到炎妃/黑龙突然贴脸吐火掉帧明显 | **重度尖峰 1 帧快降通道**（默认 `>= 115%` 预算当帧直降最多 `0.18`）+ 滞回死区防抖 |
| **可控性** | 无下限/阈值可调，绑定画质选项 | 原生接管游戏「可变」两档 + `mhw_dynres.ini` **0.5 秒热重载** + 热键即时开关/切档 + 可选 **[`mhw-overlay`](https://github.com/Miraboreasyu/mhw-overlay)** 统一面板实时调参与遥测 |

---

## 实机测试表现（4K HDR DX12 / 90 FPS 上限）

在 **RX 9070 XT、3840×2160 HDR、DirectX 12、90 FPS 帧率上限、黑龙战** 的实测日志中：

- 连续 **7 分钟高强度战斗**（超过 40 个 10 秒采样窗口）基本死锁在 **`89.6 ~ 90.0 FPS`**；
- 遇到黑龙近身喷火把单帧 GPU 耗时猛拉到 **`18.89 ms`** 时，尖峰通道 1 帧介入直降到 `0.820`，整段依然稳在 **`89.6 FPS（11.16 ms）`**；
- 绝大多数常态交战时间画面仍保持 **`92% ~ 100%`（`3520x1980 ~ 3840x2160`）**，高负载过去后自动平滑恢复至精确 `3840x2160`，UI/HUD 全程保持原生 4K 清晰度。

> 小提示：在 **DX12** 下可获得 ~3 帧低延迟回读；**DX11** 因 `ID3D11DeviceContext::GetData` 线程模型限制，插件不触碰任何 D3D API，安全回退到原版 `+0x1F518`（6 帧前 GPU 时间戳），并自 **v1.1.2** 起启用时间戳去重 + **5 帧中值尖峰滤波（`Med5`）** 屏蔽 DX11 周期性单帧卡顿与启动期 2 帧着色器编译突发；同时全后端新增 **死区下半段缓慢上探恢复**（附真极限指数退避），解决现代显卡在锁帧降分辨率时动态降频导致耗时停在死区（`~76%~83%`）无法自动回到 `1.000` 的问题。

---

## 安装与使用

### 前置依赖
- *Monster Hunter: World — Iceborne* Steam **15.23**（Build `15539686`）
- **Stracker's Loader**（`dinput8.dll`）或兼容插件加载器

### 安装步骤
1. 将编译产物 **`mhw_dynres.dll`** 与配置文件 **`mhw_dynres.ini`** 复制到：
   ```text
   <GameDir>\nativePC\plugins\
   ```
2. 运行日志与上一会话轮转日志会自动生成在同一目录：
   `mhw_dynres.log` / `mhw_dynres.prev.log`。

### 两种用法（菜单联动 / 强制常驻）

1. **推荐默认（`Mode=menu`）：直接用游戏自带「影像品质」菜单控制**
   无需安装任何 `.gui` 资源包——在游戏内打开 **设置 -> 显示 -> 影像品质**：
   - **低 / 中 / 高**：插件自动待机透传，保持静态画质（且从可变切回低/中时不会误覆盖引擎缩放）。
   - **可变（解像度优先）**：启用高清晰度动态分辨率（默认最低 `MinScaleResolution=0.82`，触发阈值略宽松，追求尽可能接近原生 4K）。
   - **可变（帧率优先）**：启用完整稳帧动态分辨率（默认最低 `MinScale=0.70`，全力保 90/120+ FPS）。

2. **高画质 + FidelityFX CAS 联动（`Mode=dynamic`）**
   如果你想在 **影像品质 = 高**（以便开启游戏自带 **`FidelityFX CAS`** 锐化抵消降分辨率微糊）下使用动态分辨率：
   - 游戏内按 **`F10`**（若同时安装了 `mhw_overlay.dll` 则在 `DynRes` 面板中）切到 `dynamic`，或在 `mhw_dynres.ini` 中设置 `Mode=dynamic`，即可在任意静态画质档位上运行 GPU 动态分辨率。
   - **v1.1.1 引擎 Bug 修复**：原版 MHW 在开启 `FidelityFX CAS`（`0.80x` 基础渲染倍率）或 `DLSS` 时强制锁死 `ContentScale = 1.00`，导致 `cDraw::drawScene` 在 `CSCASFilter` / `DLSS` 已经输出全分辨率 `UpscaleOut` 纹理后，仍按 `cScene + 0x6B0 != 1.0f` 走 `System_Copy` 二次裁切 `[0..S, 0..S]`（引发画面放大偏移出屏幕）。v1.1.1 已通过 `cDraw::drawScene` 钩子无损修复该二次裁切问题，使 `CSCASFilter` 单趟直接从动态子视口（`0.50x ~ 0.80x`）锐化上采样至原生全屏并通过 1:1 `CopyTextureRegion` 输出。

### 可选：`mhw-overlay` 统一叠加层集成（v1.1.0+）

本插件完全支持独立运行；如果同时安装了 **[`Miraboreasyu/mhw-overlay`](https://github.com/Miraboreasyu/mhw-overlay)**（`mhw_overlay.dll`，ABI v1），`mhw_dynres.dll` 会在运行时自动动态发现并接入统一叠加层（无硬依赖，未安装时 **100% 独立回退**，DLL 导入表仍保持零新增）：

- **`DynRes` 面板标签页**（按 `F10` 或手柄 `LB + Start` 打开统一面板）：
  - **实时遥测**：当前状态徽章（`ACTIVE` / `IDLE (MENU)` / `STANDBY` / `DISABLED`）、实时渲染缩放比例与内部渲染分辨率、当前帧率与目标预算、硬件 GPU 耗时（`EMA` / `Avg` / `Max` ms 及 DX12 / 引擎时间戳延迟帧数）、本次会话统计（`Drops` / `Severe Drops` / `Recovers` / `Min Scale`），以及缩放与 GPU 负载进度条。
  - **实时调参**：总开关（`Enable DynRes`）、模式切换下拉框（`Menu` / `Dynamic` / `Fixed 85%` / `Fixed 75%` / `Fixed (Custom)`）、`Target FPS` / `Min Scale` / `Min Scale (Res)` / `Max Scale` / `Fixed Scale` 滑块，以及折叠式 `Advanced Tuning`（阈值、步长、冷却帧数、日志间隔）。
  - **配置与统计操作**：一键 **`Save INI`**（保留原 `mhw_dynres.ini` 注释结构）、**`Reload INI`** 与 **`Reset Stats`**。
- **可选角落 HUD 小组件（`DynRes Status Pill`）**：
  - 默认关闭（`ShowHudPill=0`），避免无故遮挡游戏画面；开启后在右上角显示紧凑状态胶囊（状态灯 + 缩放百分比/分辨率 + GPU EMA 耗时）。
  - 可在 **`DynRes`** 标签页的 `Show Corner HUD Pill` 或 **`Overlay -> HUD Widgets -> DynRes Status Pill`** 中随时开关，并支持透明度与 Clean Screenshot 隐藏。
- **自动 `F10` 热键避让**：
  - 当检测到已加载 `mhw_overlay.dll` 时，插件会自动抑制默认 `KeyCycleMode=F10` 的原始按键触发，避免与 `mhw-overlay` 的 **`F10` 面板开关**冲突（此时可直接在 `DynRes` 标签页切模式，或在 `mhw_dynres.ini` 中把 `KeyCycleMode` 改为其他按键）。
  - 未安装 `mhw_overlay.dll` 时，`F9` / `F10` / `F11` 保持完整独立热键行为。

---

## 热键与配置（`mhw_dynres.ini`）

修改 `nativePC\plugins\mhw_dynres.ini` 后约 **0.5 秒自动热重载**；热键仅在 **MHW 窗口处于前台焦点、未打开聊天输入框且叠加层未接管键盘输入** 时生效：

| 热键 | 功能 |
| :--- | :--- |
| **`F9`** | 总开关 ON / OFF（关闭时干净恢复 `1.000` 并透传原版逻辑） |
| **`F10`** | 循环切换模式：`menu -> dynamic -> fixed_85 -> fixed_75 -> menu`（当加载 `mhw_overlay.dll` 时自动抑制原始 `F10` 以避免与面板开关冲突；可在 `DynRes` 标签页切换或改绑 `KeyCycleMode`） |
| **`F11`** | 立即重载 `mhw_dynres.ini` 并向 `mhw_dynres.log` 写入一条当前实时遥测 |

### 主要配置项

| 配置项 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `Enabled` | `1` | 主开关（`1` 启用，`0` 原版直通） |
| `Mode` | `menu` | `menu`（跟随游戏内影像品质菜单）/ `dynamic`（常驻）/ `fixed_85` / `fixed_75` / `fixed` |
| `TargetFps` | `0` | 目标帧率预算；`0` = 自动匹配游戏帧率上限（`30..240`）；若游戏设为“无上限”且此处为 `0`，动态模式自动待机保持 `1.00`（固定缩放模式与手动指定的 `TargetFps` 不受影响） |
| `MinScale` | `0.70` | 常规/帧率优先模式下最低缩放比例（引擎硬件下限 `0.50`） |
| `MinScaleResolution` | `0.82` | 菜单设为「可变（解像度优先）」时的最低缩放比例 |
| `MaxScale` | `1.00` | 最高缩放上限 |
| `FixedScale` | `0.80` | `Mode=fixed` 时锁定的固定缩放比例 |
| `DropThresholdPct` | `90` | 触发温和降分辨率的 GPU 耗时阈值（帧预算百分比，90 FPS 下为 `10.0 ms`） |
| `RecoverThresholdPct` | `76` | 触发恢复分辨率的 GPU 耗时阈值（帧预算百分比） |
| `MaxDropStep` / `RecoverStep` | `0.08` / `0.02` | 常规每次调整步长 |
| `SevereThresholdPct` / `SevereMaxDropStep` | `115` / `0.18` | 突发重度尖峰 1 帧快降阈值与单步最大降幅 |
| `DropConfirmFrames` / `DropCooldownFrames` / `RecoverCooldownFrames` | `2` / `6` / `24` | 连续超预算确认帧数、缩放稳定冷却上限（自适应 `clamp(lag+1, 2, 6)`）与恢复稳定观察帧数 |
| `TelemetryLogSec` | `10` | `mhw_dynres.log` 自动记录间隔（秒；`0` 为仅 `F11` 手动记录） |
| `ShowHudPill` | `0` | 是否默认显示 `mhw-overlay` 角落状态胶囊 `DynRes Status Pill`（`0` 隐藏，`1` 显示；也可在 `DynRes` 或 `Overlay -> HUD Widgets` 中切换） |

---

## 技术架构与安全性

- **极简双 Hook 设计**：仅 Hook **`sMhRender::updateDynamicResolution`（`RVA 0x0229ED30`）** 与 **`cDraw::drawScene`（`RVA 0x023C3790`，修复开启 FidelityFX CAS / DLSS 时的 `UpscaleOut` 二次裁切视口出屏 Bug）**，通过原子 64 位 CAS 写入对齐序言，并在初始化完成后将单个 4 KB Trampoline 页密封为 `PAGE_EXECUTE_READ`（无常驻 RWX 内存）。
- **兼容其他 Mod**：内置 canonical `E9` / `FF 25` detour 链式挂载（chaining），可与其他挂同一位置的 Mod 共存。
- **零额外渲染开销**：直接调用引擎自带的 `sMhRender::setContentScale`（`RVA 0x0229BD70`），不额外分配 Render Target，不修改阴影、粒子、SSR 或游戏确定性（0-ULP TAS 安全）。
- **零外部依赖**：`mhw_dynres.dll` 仅导入 `KERNEL32.dll` 与 `USER32.dll`。

---

## 从源码构建与测试

需要 Visual Studio 2022 / Build Tools（x64 C++ 工具链）：

```bat
:: 编译构建：输出 build\mhw_dynres.dll
build.bat

:: 编译并部署到游戏目录（可通过 MHW_GAME_DIR 指定自定义安装路径）
build.bat --deploy

:: 运行离线单元测试（控制律、滞回、尖峰快降、DX12 环选择与 Hook 链式测试）
run_tests.bat
```

若本机有解壳后的 Steam 15.23 `.text` 段文件，可先设置环境变量再跑 `run_tests.bat`，额外执行 16 字节函数序言全字节校验：

```bat
set MHW_TEXT_BIN=path\to\text_1523.bin
run_tests.bat
```

---

## License

[MIT License](LICENSE)
