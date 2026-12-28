# DualGPU-NeuralBridge

**Cross-Process Dual-GPU Neural Rendering (DLSS 5) & Multi-Frame Generation (MFG) Bridge for Windows D3D12 and Vulkan Games**

[English](#english) | [简体中文](#简体中文)

---

> [!IMPORTANT]
> **Open-Source Compliance Notice / 开源合规声明**
>
> This repository and its compiled releases **do NOT contain or distribute any NVIDIA proprietary closed-source binaries** (such as `nvngx_dlssnr.dll`, `nvngx_dlssg.dll`, `nvngx_dlss.dll`, `nvngx_dlssd.dll`, or `sl.*.dll`).
> All neural rendering and frame-generation workloads dynamically load **your own locally installed** NVIDIA driver / SDK libraries at runtime.
>
> 本项目仓库及编译分发包**不包含、亦不分发任何 NVIDIA 专有闭源二进制文件**（例如 `nvngx_dlssnr.dll`、`nvngx_dlssg.dll`、`nvngx_dlss.dll`、`nvngx_dlssd.dll`、`sl.*.dll` 等）。所有神经渲染与帧生成推理均在运行时动态加载**您本机已安装**的合规运行库。

---

<a id="english"></a>

## English

### Highlights

- **Cross-Process Dual-GPU Offloading**: Decouples game rasterization (**Process A · Game GPU**) from AI post-processing & frame generation (**Process B · Display Worker GPU**) over PCIe Async COPY DMA and a ~475 MB 3-Slot Ring shared heap (`XProcSharedMemory`, supporting 4K `RGBA16F` 8-Bpp MotionVectors and 4K scRGB HDR).
- **3-Queue Concurrent Worker & Low-Latency Sync**: Dedicated Async COPY DMA pull queue, Tensor Core 4K **DLSS 5** (`Full-FP8` / `Light-FP8`) + **2x / 3x / 4x MFG** compute queue, and high-priority presentation queue (`Vsync=0` default for G-Sync / VRR to eliminate `2x FG` beat judder, or `Vsync=1` with `ALLOW_TEARING` disabled for tear-free fixed-refresh output). Plus `LowLatencyMode` (`0=Off` / `1=Reflex JIT` / `2=Ultra 0-Queue`) pacing on the Game GPU.
- **Universal D3D12 + DLSS Compatibility (Streamline 2.x / Native NGX)**: Automatically resolves nested game binary subfolders (such as `bin\x64` or `Binaries\Win64`) from the game root, inspects the target EXE's import table to automatically deploy `version.dll` or `xinput1_4.dll` as the transparent proxy, and supports both `Legacy` and `Enhanced` D3D12 resource barriers.
- **Identical-GPU Safe Selection**: Resolves adapters via `WorkerGpuLuidLow` → `SubSysId` → Display Output while excluding `gameGpuLuidLow`, preventing dual identical-model GPUs (e.g., dual RTX 5090) from colliding on the same adapter.
- **50ms Live Hot-Reload & Dark Glass Dashboard**: Native Win32 + statically linked WebView2 single-file controller (`DualGPU-Bridge.exe`) with bilingual UI (`中文 / EN`), NVML dual-GPU telemetry, 1-click deployment & clean uninstall, and diagnostics ZIP export.

### Architecture

```mermaid
flowchart LR
    A["Process A: Game Process (Game GPU)"] -->|"DIRECT Queue ~0.02ms VRAM Stage"| B["Async COPY DMA Queue"]
    B -->|"PCIe Cross-GPU Shared Heap (~475MB, 3-Slot Ring)"| C["Process B: nvngx.dll_xproc_worker.exe (Display GPU)"]
    C -->|"Queue 3: Async COPY DMA Pull"| D["Queue 1: Tensor Core 4K DLSS 5 + 2x/3x/4x MFG"]
    D -->|"Queue 2: High-Priority Present (Zero-Tearing VSync)"| E["Topmost Click-Through Overlay -> Primary Display"]
    F["DualGPU-Bridge.exe Dashboard"] <-->|"XProcSharedMemory (1Hz Telemetry + reloadSeq Hot-Reload)"| C
```

### Benchmarks (Cyberpunk 2077 · 4K Path Tracing)

Measured with the built-in Cyberpunk 2077 (v2.51) benchmark on **Dual RTX 5090 + Ryzen 9 9950X** (`NVIDIA 621.47`, **3840×2160**, Path Tracing, DLSS Quality `2227×1253`, Ray Reconstruction):

| Configuration | DLSS 5 Model | Frame Gen | Base FPS | **Effective Output FPS** | Gain vs. Single-GPU Full-FP8 |
| :--- | :---: | :---: | ---: | ---: | :---: |
| Single GPU (Baseline, No DLSS 5) | None | Off | 79.30 fps | **79.30 fps** | *(reference)* |
| Single GPU + Native 2x FG (No DLSS 5) | None | Game 2x | ~69.2 fps | **138.39 fps** | *(reference)* |
| Single GPU (OptiScaler_DLSSNR, No FG) | **Full-FP8** | Off | 47.53 fps | **47.53 fps** | Baseline |
| **Dual GPU · DualGPU-NeuralBridge (No FG)** | **Full-FP8** | Off | **67.88 fps** | **67.88 fps** | **+42.8% (+20.35 fps)** |
| Single GPU (OptiScaler_DLSSNR + 2x FG) | **Full-FP8** | Game 2x | ~46.4 fps | **92.75 fps** | Baseline |
| **Dual GPU · DualGPU-NeuralBridge + 2x FG** | **Full-FP8** | Worker 2x | **67.89 fps** *(paced @ 70)* | **~135.6 fps** *(capped @ 140Hz)* | **+46.2% (+42.85 fps)** |

- Running 4K **Full-FP8** on a single RTX 5090 drops native performance by **-40.1%** (`79.30 → 47.53 fps`) and drags 2x FG down to `92.75 fps` (~46.4 base fps).
- Offloading 4K **Full-FP8 + 2x FG** to the secondary RTX 5090 delivers **+46.2% higher output FPS** (`~135.6` vs `92.75 fps`) and **+21.5 higher base FPS**, virtually matching single-GPU 2x FG *without* DLSS 5 (`138.39 fps`).

### Tested & Verified Games

| Game | Status | Notes |
| :--- | :---: | :--- |
| **Cyberpunk 2077** | ✅ Verified | `DLSS 5 + 2x/3x/4x MFG` (4K Path Tracing tested) |
| **Black Myth: Wukong** | ✅ Verified | `DLSS 5 + 2x/3x/4x MFG` (use `nvngx_dlssg.dll v310.9+`) |
| **Phantom Blade Zero** | ✅ Verified | `DLSS 5 + MFG` |
| **Control Resonant** | ✅ Verified | `DLSS 5 + MFG` |
| **Darner v2026.12.25.01** | ✅ Verified | `DLSS 5 + MFG` (targets the `native\` D3D12 binary folder) |
| **Longshot** | ✅ Verified | Vulkan, 4K DLSS 5 + 2x FG on dual RTX 5090 GPUs. Set `DepthInverted=0` for this game. |

### Hardware & Software Requirements

- **OS & Runtime**: Windows 10 / Windows 11 64-bit (Windows 11 with **Hardware-Accelerated GPU Scheduling / HAGS** recommended) and Microsoft Edge WebView2 Runtime (pre-installed on Windows 11).
- **Dual-GPU & PCIe Bandwidth**:
  - **Game GPU (Process A)**: NVIDIA RTX GPU supporting D3D12 and DLSS SR / DLAA (RTX 20 / 30 / 40 / 50 series), kept headless (no display attached).
  - **Worker / Display GPU (Process B)**: Connected to your primary monitor — **RTX 50 Series** supports up to **4x MFG**, **RTX 40 Series** supports up to **2x FG**, and other DLSS 5-capable GPUs run in `1x` neural rendering mode.
  - **PCIe Link**: **PCIe 4.0 x8 / 5.0 x8** or higher on both slots is recommended to minimize cross-adapter DMA copy latency.
- **NVIDIA Driver & Local Libraries (User-Provided)**:
  - **Recommended Driver**: **NVIDIA `621.47+`** (DLSS 5-capable driver branch, providing NGXCore `_nvngx.dll`) with full Windows `D3DSCache` stability.
  - Locally installed `nvngx_dlssnr.dll` (required for DLSS 5) and `nvngx_dlssg.dll` (required for `2x/3x/4x` MFG; **`v310.9+` recommended**, as older builds such as `310.1` may cause worker `DLSS-G CreateFeature` to fail with `0xBAD00005`).
- **Target Games & In-Game Settings**:
  - Designed for **single-player** games built on **DirectX 12 (D3D12)** or **Vulkan (experimental)** with native **DLSS Super Resolution / DLAA**. **Do NOT use in online competitive games with kernel-level anti-cheat.**
  - Inside the game, **enable DLSS Super Resolution / DLAA** (to supply Depth & MotionVectors) and **disable built-in Frame Generation (FG)**.
- **Build Tools (Source Builds Only)**: Visual Studio 2022 / Build Tools (MSVC x64 `cl`, `ml64`, `rc`) and Windows 10/11 SDK (not needed when using prebuilt `dist\` binaries).

> [!TIP]
> **Display Cabling & GPU Role Rule (Important!)**
>
> Always plug your primary monitor cable (**DP / HDMI**) into the **Worker / Display GPU (Process B)** and leave the **Game GPU (Process A)** headless.
> Swapping their roles (rendering on the display-attached GPU while running DLSS 5 + MFG on a headless GPU) still runs without crashing, but forces Windows DWM to perform a **second cross-GPU PCIe copy** of every finished 4K frame back to the display GPU (~4–5 GB/s extra bidirectional PCIe traffic), disables hardware **Independent Flip**, adds latency/judder, and can break **G-Sync / VRR**. If you want to swap which GPU renders the game, physically move the monitor cable to the other GPU first.

### Quick Start

1. **Launch `dist\DualGPU-Bridge.exe`**.
2. **Verify Dual-GPU Topology**: On the **Quick Deploy** page, confirm your **Game GPU** (headless render card) and **DLSS 5 + MFG GPU** (connected to Primary Display).
3. **Select Target Game Directory**:
   - Browse to the game root folder (for titles with nested binaries such as **Cyberpunk 2077**, selecting the root automatically resolves into `bin\x64` / `Binaries\Win64`), or click **Scan Deployed Games** to inspect and load already-deployed DGNB titles in one click.
   - Click **Rescan** to detect `TargetExe`, the auto-selected proxy DLL (`version.dll` or `xinput1_4.dll`), barrier mode, and the 5-item DGNB deployment health check (proxy, worker, INI, GPU binding, Streamline FG shield).
   - **In-Game Settings**: Enable **DLSS Super Resolution / DLAA** inside the game (so the engine supplies Depth & Motion Vectors) and **disable the game's built-in Frame Generation (FG)** so the secondary GPU uniformly handles `2x/3x/4x` MFG.
4. **Locate NVIDIA Libraries**: Ensure `nvngx_dlssnr.dll` (and `nvngx_dlssg.dll` for MFG) show green checkmarks; browse manually if needed.
5. **One-Click Deploy & Launch**: Click **One-Click Deploy** (writes `xproc_mgpu.ini`, bridge binaries, `bridge_manifest.json`, and Windows `UserGpuPreferences`), then click **Launch Game**.
6. **Live Tuning**:
   - Sliders, steppers (`-/+`), toggles, and segmented buttons on **Live Tuning** support **instant ~50ms live hot-reload** on drag or click (can also be toggled off or saved manually via **Save & Reload Now**).
   - Adjust `Preset (Full-FP8 / Light-FP8)`, `Intensity`, `ToneStrength`, `FGMulti`, and `RefreshLimitHz` (supports **`0 = Unlimited`** as well as `Display Hz - 4`).
   - **VSync & VRR**: `Vsync=0` is recommended by default on G-Sync / VRR monitors (with windowed+fullscreen G-Sync enabled in NVCP) to avoid `2x FG` + 144Hz beat-frequency judder and ~3–4 ms extra latency; switch to `Vsync=1` if tearing appears without VRR.
   - **Low-Latency Pacing (`LowLatencyMode`)**: Choose `0 = Off`, `1 = Reflex JIT` (default, bounds queued frames with JIT sleep for low latency without stalling), or `2 = Ultra 0-Queue` (strict 0-frame backlog).
7. **Clean Removal**: Click **Uninstall & Restore** at any time to revert injected DLLs (restoring `.orig_bak` if any), temporary files, and `UserGpuPreferences` registry entries.

### In-Game Global Hotkeys

| Hotkey | Action |
| :--- | :--- |
| `Ctrl + Alt + F4` | Flip DLSS-G motion vector sign live (`FGInvertMV`) |
| `Ctrl + Alt + F5` | Cycle MFG multiplier (`1x Off → 2x → 3x → 4x`) |
| `Ctrl + Alt + F6` | Hide / Show worker output overlay |
| `Ctrl + Alt + F7` | Cycle comparison view (`DLSS 5 + FG → Split → Raw Input`) |
| `Ctrl + Alt + F8` | Hot-swap DLSS 5 model (`Full-FP8 ↔ Light-FP8`) |
| `Ctrl + Alt + F9` / `F11` | Decrease / Increase `Intensity` by `0.05` |
| `Ctrl + Alt + F10` | Arm / Disarm the dual-GPU bridge |
| `Ctrl + Alt + F12` | Manually reload `xproc_mgpu.ini` |

### Building from Source

Run `build_all.bat` from the repository root (or an x64 Native Tools Command Prompt):

```bat
build_all.bat
```

Clean artifacts are emitted to `dist\`:
- `dist\DualGPU-Bridge.exe` — Single-file desktop dashboard (statically linked CRT + WebView2LoaderStatic)
- `dist\core\nvngx.dll_xproc_worker.exe` — Process B worker executable
- `dist\core\xproc_proxy_version.dll` — Process A `version.dll` proxy (auto-selected for Streamline 2.x / AAA D3D12 games like Cyberpunk 2077 that do not import `xinput1_4.dll`)
- `dist\core\xproc_proxy_xinput.dll` — Process A XInput 1.4 proxy (deployed as `xinput1_4.dll` for D3D12 games importing XInput 1.4)
- `dist\core\xproc_vk_layer.dll` — Vulkan layer for native NGX games. The dashboard generates the layer manifest on deployment.

### Acknowledgments & References

- **[maohgad-web/Neural-coprocessor](https://github.com/maohgad-web/Neural-coprocessor) (MGPU Bridge)**: While `DualGPU-NeuralBridge` is a clean-room, ReShade-free native cross-process implementation (with its own `version.dll` / XInput proxy, 3-queue worker, and desktop controller), we acknowledge Marcelo Guibout's pioneering work in offloading DLSS Neural Rendering to a secondary GPU via cross-adapter shared heaps and the `nvngx.dll_` module-naming approach.

---

<a id="简体中文"></a>

## 简体中文

### 项目亮点

- **跨进程双卡算力卸载**：通过 PCIe Async COPY DMA 与约 475 MB 的 3-Slot Ring 跨卡共享堆（`XProcSharedMemory`，支持 4K `RGBA16F` 8-Bpp 运动矢量与 4K scRGB HDR），将游戏光栅化渲染（**Process A · 主渲染卡**）与 AI 神经渲染 / 多帧生成（**Process B · 副输出卡**）彻底解耦。
- **三队列并发 Worker 与低延迟同步**：副卡独立运行 `Async COPY DMA` 拉取队列、Tensor Core 4K **DLSS 5**（`Full-FP8` / `Light-FP8`）+ **2x / 3x / 4x MFG** 推理队列，以及高优先级呈递队列（G-Sync / VRR 显示器默认推荐 `Vsync=0` 避免 `2x FG` 拍频抖动；无 VRR 时开启 `Vsync=1` 禁用 `ALLOW_TEARING` 实现零撕裂）。配合主卡 `LowLatencyMode`（`0=Off / 1=Reflex JIT / 2=Ultra 0-Queue`）低延迟限流。
- **通用 D3D12 + DLSS 游戏全兼容（Streamline 2.x / 原生 NGX）**：支持从游戏根目录自动定位 `bin\x64` / `Binaries\Win64` 等主程序子目录，根据目标 EXE 导入表自动部署 `version.dll` 或 `xinput1_4.dll` 透明代理，同时支持 `Legacy` 与 `Enhanced` 资源屏障模式。
- **同型号双卡防撞车选卡**：按 `WorkerGpuLuidLow` → `SubSysId` → 主显示器输出逐级匹配副卡并排除 `gameGpuLuidLow`，即使两张显卡同型号（如双 RTX 5090）也能精准分工。
- **50ms 实时热重载与暗色玻璃仪表盘**：原生 Win32 + 静态链接 WebView2 单文件控制端（`DualGPU-Bridge.exe`），支持中英实时切换、NVML 双卡实时遥测、一键部署与无痕卸载还原以及诊断 ZIP 一键导出。

### 跨进程数据流架构

```mermaid
flowchart LR
    A["Process A: 游戏进程 (主卡 Game GPU)"] -->|"DIRECT 队列 ~0.02ms VRAM 暂存"| B["Async COPY DMA 队列"]
    B -->|"PCIe 跨卡共享堆 (~475MB, 3-Slot Ring)"| C["Process B: nvngx.dll_xproc_worker.exe (副卡 DLSS GPU)"]
    C -->|"Queue 3: 异步 COPY DMA 拉取"| D["Queue 1: Tensor Core 4K DLSS 5 + 2x/3x/4x MFG"]
    D -->|"Queue 2: 高优先级 Present 队列 (VSync 零撕裂)"| E["Topmost Click-Through Overlay 窗口直出主显示器"]
    F["DualGPU-Bridge.exe 桌面控制端"] <-->|"XProcSharedMemory (1Hz 遥测 + reloadSeq 热重载)"| C
```

### 实机性能对比（Cyberpunk 2077 · 4K 路径追踪）

测试平台：**双 RTX 5090 + Ryzen 9 9950X**，驱动 `NVIDIA 621.47`，Cyberpunk 2077 (v2.51) 内置 Benchmark，统一画质：**3840×2160**、路径追踪（Path Tracing）、DLSS Quality（`2227×1253`）、光线重构（Ray Reconstruction）：

| 测试方案 | DLSS 5 模型 | 帧生成 (FG) | 真实底帧 | **实际输出平均帧** | 相对单卡同配置 Full-FP8 提升 |
| :--- | :---: | :---: | ---: | ---: | :---: |
| 单卡基准（无 DLSS 5） | 无 | 关闭 | 79.30 fps | **79.30 fps** | *(参考基线)* |
| 单卡基准 + 游戏内置 2x FG（无 DLSS 5） | 无 | 游戏 2x | ~69.2 fps | **138.39 fps** | *(参考基线)* |
| 单卡 OptiScaler_DLSSNR（无 FG） | **Full-FP8** | 关闭 | 47.53 fps | **47.53 fps** | 基准 |
| **双卡 DualGPU-NeuralBridge（无 FG）** | **Full-FP8** | 关闭 | **67.88 fps** | **67.88 fps** | **+42.8% (+20.35 fps)** |
| 单卡 OptiScaler_DLSSNR + 2x FG | **Full-FP8** | 游戏 2x | ~46.4 fps | **92.75 fps** | 基准 |
| **双卡 DualGPU-NeuralBridge + 2x FG** | **Full-FP8** | 副卡 2x | **67.89 fps** *(锁 70)* | **~135.6 fps** *(140Hz 上限)* | **+46.2% (+42.85 fps)** |

- 单卡 RTX 5090 开启 4K **Full-FP8** 后，原生帧率直接下降 **-40.1%**（`79.30 → 47.53 fps`），叠加 2x FG 也仅 `92.75 fps`（底帧跌至 ~46.4 fps）。
- 通过 **DualGPU-NeuralBridge** 将 4K **Full-FP8 + 2x FG** 卸载至副卡 RTX 5090，输出帧率大幅领先单卡 **+46.2%**（`~135.6` vs `92.75 fps`），真实底帧高出 **+21.5 fps**，几乎追平单卡**不开 DLSS 5** 时的 `138.39 fps`。

### 已测试通过的游戏

| 游戏 | 状态 | 备注 |
| :--- | :---: | :--- |
| **赛博朋克 2077（Cyberpunk 2077）** | ✅ 已通过 | `DLSS 5 + 2x/3x/4x MFG`（4K 路径追踪实测通过） |
| **黑神话：悟空（Black Myth: Wukong）** | ✅ 已通过 | `DLSS 5 + 2x/3x/4x MFG`（建议使用 `nvngx_dlssg.dll v310.9+`） |
| **影之刃零（Phantom Blade Zero）** | ✅ 已通过 | `DLSS 5 + MFG` |
| **控制：共振（Control Resonant）** | ✅ 已通过 | `DLSS 5 + MFG` |
| **Darner v2026.12.25.01** | ✅ 已通过 | `DLSS 5 + MFG`（部署至 `native\` D3D12 主程序子目录） |
| **Longshot** | ✅ 已通过 | Vulkan，双 RTX 5090 实测 4K DLSS 5 + 2x 插帧。该游戏请设置 `DepthInverted=0`。 |

### 硬件与软件要求

- **操作系统与运行环境**：Windows 10 / Windows 11 64 位（推荐 Windows 11 并开启 **「硬件加速 GPU 计划 / HAGS」**），需安装 Microsoft Edge WebView2 Runtime（Win11 默认自带）。
- **双显卡与主板带宽**：
  - **主渲染卡（Process A · Game GPU）**：支持 D3D12 与 DLSS 超分辨率 / DLAA 的 NVIDIA RTX 显卡（RTX 20 / 30 / 40 / 50 系均可），无需接显示器；
  - **副输出卡（Process B · Worker / Display GPU）**：需连接主显示器 —— **RTX 50 系**最高支持 **4x MFG**，**RTX 40 系**最高支持 **2x FG**，其他支持 DLSS 5 的显卡支持 `1x` 神经渲染；
  - **PCIe 带宽建议**：建议双卡均工作在 **PCIe 4.0 x8 / 5.0 x8** 及以上带宽，以降低跨卡 DMA 传输延迟。
- **NVIDIA 驱动与本地自备运行库**：
  - **推荐驱动**：**NVIDIA `621.47+`**（支持 DLSS 5 的驱动分支，含 NGXCore `_nvngx.dll`），Windows `D3DSCache` 缓存工作稳定；
  - 本机自备 `nvngx_dlssnr.dll`（必填，DLSS 5 神经渲染）与 `nvngx_dlssg.dll`（开启 `2x/3x/4x` MFG 所需；**推荐 `v310.9+`**，旧版如 `310.1` 可能导致副卡 `DLSS-G CreateFeature` 报 `0xBAD00005` 失败）。
- **目标游戏与游戏内设置**：
  - 适用于使用 **DirectX 12（D3D12）** 或 **Vulkan（实验性支持）** 且原生支持 **DLSS 超分辨率 / DLAA** 的**单机游戏**；**请勿用于带内核级反作弊的联机竞技游戏**；
  - 游戏内必须**开启 DLSS 超分辨率 / DLAA**（提供 Depth 与 MotionVectors）并**关闭游戏内置帧生成（FG）**。
- **源码编译环境（仅从源码编译需要）**：Visual Studio 2022 / Build Tools（MSVC x64 `cl`、`ml64`、`rc`）与 Windows 10/11 SDK（直接使用 `dist\` 成品可忽略）。

> [!TIP]
> **显示器接线与主/副卡分工铁律（重要！）**
>
> 请务必将主显示器线（**DP / HDMI**）插在 **副输出卡（Process B · DLSS 5 + MFG GPU）** 上，让 **主渲染卡（Process A · Game GPU）** 不接显示器。
> 如果反过来让接显示器的卡跑游戏、没接显示器的卡跑副卡 Worker，虽然不会崩溃，但会迫使 Windows DWM 在每帧输出时额外走**第二次跨卡 PCIe 回传**（4K 140Hz 下多占 ~4–5 GB/s 双向带宽），同时失去硬件独立翻转（Independent Flip），导致延迟和帧时间抖动增大，并可能使 **G-Sync / VRR** 失效。如需调换两张卡的分工，请直接将显示器线改插到目标副卡上，控制端会自动识别并更新推荐。

### 快速上手指南

1. **运行 `dist\DualGPU-Bridge.exe`**。
2. **确认双卡拓扑**：在 **快速部署** 页面确认左侧为 **Game GPU（主渲染卡）**，右侧为接主显示器的 **DLSS 5 + MFG GPU（副卡）**。
3. **选择目标游戏目录**：
   - 浏览并选中游戏根目录（对于 **Cyberpunk 2077** 等主程序位于子目录的游戏，选择根目录即可自动定位至 `bin\x64` / `Binaries\Win64`），也可点击 **检测已部署游戏** 一键扫描本机已部署 DGNB 的游戏清单并载入。
   - 点击 **重新扫描**，确认识别出的 `TargetExe`、代理文件（`version.dll` / `xinput1_4.dll`）、资源屏障模式以及 5 项 DGNB 部署深度体检状态（代理 / Worker / INI / 主卡绑定 / Streamline FG 屏蔽）。
   - **游戏内设置要求**：请在游戏内开启 **DLSS 超分辨率 / DLAA**（以提供 Depth 与运动矢量），并**关闭游戏内置帧生成（FG）**，由副卡统一执行 `2x/3x/4x` MFG。
4. **检查闭源运行库**：确认 `nvngx_dlssnr.dll` 与 `nvngx_dlssg.dll` 均为绿勾状态；如未自动定位，点击 **浏览文件** 手动指定。
5. **一键部署与启动**：点击 **【一键部署】**（自动写入 `xproc_mgpu.ini`、核心桥接组件、`bridge_manifest.json` 及 `UserGpuPreferences` 注册表），随后点击 **【启动游戏】**。
6. **实时调参**：
   - 在 **画质与帧生成** 页面，所有滑动条、微调按钮（`-/+`）、开关与分段按钮均默认支持**拖动/点击 ~50ms 即时自动热重载**（也可关闭开关改用 **立即保存并重载** 手动提交）。
   - 可实时调节 `Full-FP8 / Light-FP8`、`Intensity`、`ToneStrength`、`FGMulti` 与 `RefreshLimitHz`（支持 **`0 = 无限制`** 及一键匹配显示器 `Hz - 4`）。
   - **VSync 与 VRR**：接 G-Sync / VRR 显示器时推荐默认 **`Vsync=0`**（配合 NVCP 开启「窗口和全屏模式 G-Sync」），可避免 `2x FG` + 144Hz 拍频抖动及额外 ~3–4 ms 延迟；无 VRR 出现撕裂时再切换为 **`Vsync=1`**。
   - **主卡低延迟限流（`LowLatencyMode`）**：支持 `0 = Off`、`1 = Reflex JIT`（默认，动态节流兼顾吞吐与低延迟）、`2 = Ultra 0-Queue`（极限零排队）。
7. **无痕卸载**：点击 **【卸载并还原】** 即可自动清理注入文件（恢复 `.orig_bak` 备份）、临时文件与 GPU 偏好注册表项。

### 内置全局热键速查

| 快捷键 | 功能说明 |
| :--- | :--- |
| `Ctrl + Alt + F4` | 实时翻转 DLSS-G 运动矢量方向 (`FGInvertMV`) |
| `Ctrl + Alt + F5` | 循环切换帧生成倍数 (`1x Off → 2x → 3x → 4x`) |
| `Ctrl + Alt + F6` | 隐藏 / 显示副卡输出叠加层 |
| `Ctrl + Alt + F7` | 循环切换对比视图 (`DLSS 5 + FG → 分屏 Split → 原始输入`) |
| `Ctrl + Alt + F8` | 热切换 DLSS 5 模型 (`Full-FP8 ↔ Light-FP8`) |
| `Ctrl + Alt + F9` / `F11` | 微调神经渲染强度 (`Intensity -0.05 / +0.05`) |
| `Ctrl + Alt + F10` | 激活 / 暂停双卡桥接 (`Arm / Disarm`) |
| `Ctrl + Alt + F12` | 手动重载 `xproc_mgpu.ini` |

### 从源码编译

在项目根目录运行一键构建脚本（自动调用 VS BuildTools `vcvars64.bat`）：

```bat
build_all.bat
```

编译产物将输出至 `dist\` 目录：
- `dist\DualGPU-Bridge.exe` — 单文件桌面控制端（静态链接 CRT 与 WebView2LoaderStatic）
- `dist\core\nvngx.dll_xproc_worker.exe` — Process B 通用化 Worker
- `dist\core\xproc_proxy_version.dll` — Process A `version.dll` 代理（为 Cyberpunk 2077 等 Streamline 2.x / 不直接导入 XInput 的 3A D3D12 游戏自动选用）
- `dist\core\xproc_proxy_xinput.dll` — Process A XInput 1.4 代理（部署为 `xinput1_4.dll`，用于直接导入 XInput 1.4 的 D3D12 游戏）
- `dist\core\xproc_vk_layer.dll` — 适用于原生 NGX 游戏的 Vulkan 层，控制端部署时自动生成层清单。

### 致谢与参考

- **[maohgad-web/Neural-coprocessor](https://github.com/maohgad-web/Neural-coprocessor)（MGPU Bridge）**：虽然 `DualGPU-NeuralBridge` 是完全独立编写、不依赖 ReShade 的原生跨进程实现（自研 `version.dll` / XInput 代理、三队列 Worker 与桌面控制端），但谨此致谢 Marcelo Guibout 在利用跨卡共享堆将 DLSS 神经渲染卸载至副卡以及 `nvngx.dll_` 模块命名思路上的先行探索。

---

## License

Released under the [MIT License](LICENSE).

---

*Codebase authored by **Google Neon** · 本项目代码由 **Google Neon** 完成编写。*
