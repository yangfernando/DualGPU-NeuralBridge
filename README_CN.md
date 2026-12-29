# DualGPU-NeuralBridge（Windows / D3D12 与 Vulkan 跨进程双卡 DLSS 5 + MFG 桥接套件）

[English](README.md) | **简体中文**

[管线架构](#管线架构) · [实测性能](#实测性能总览双-rtx-5090--4k-路径追踪) · [后端与模式](#后端与同步模式速查) · [已测试游戏](#已测试通过的游戏) · [快速开始](#快速开始) · [全局热键](#内置全局热键速查) · [源码构建](#从源码编译) · [第三方声明](THIRD_PARTY_NOTICES.txt) · [开源许可](LICENSE)

面向 **Windows DirectX 12 与 Vulkan 单机游戏** 的跨进程双 GPU 神经渲染桥接工具，可将 **NVIDIA DLSS 5 神经渲染（Neural Rendering）** 与 **2x / 3x / 4x 多帧生成（MFG）** 完整卸载至独立副卡运行。

无需 SLI 或 NVLink。**Process A（主渲染卡 · Game GPU）** 专注负责游戏光栅化、光线追踪与 DLSS 超分辨率，在 Present 前捕获渲染画面以及引擎原生的 **3D 深度缓冲（Depth）、逐像素运动矢量（Motion Vectors）、相机抖动（Jitter）与切镜头 Reset 信号**；随后通过 PCIe Async COPY DMA 与约 475 MB 的三槽跨适配器共享堆异步传给 **Process B（副输出卡 · Display Worker GPU）**，由副卡独立完成 4K DLSS 5（`Full-FP8` / `Light-FP8`，支持单 Pass / 双 Pass 级联）与 2x/3x/4x MFG 推理并直出主显示器，配合单文件桌面控制端实时调参。

> [!IMPORTANT]
> **开源合规声明**
>
> 本项目仓库及编译分发包**不包含、亦不分发任何 NVIDIA 专有闭源二进制文件**（例如 `nvngx_dlssnr.dll`、`nvngx_dlssg.dll`、`nvngx_dlss.dll`、`nvngx_dlssd.dll`、`sl.*.dll` 等）。
> 所有神经渲染与帧生成推理均在运行时动态加载**您本机已安装**的合规驱动 / SDK 运行库。

---

## 核心特性

- **引擎原生 3D 数据采集（非 2D 视频后处理）**：直接挂载至游戏的 D3D12（`version.dll` / `xinput1_4.dll` 透明代理）或 Vulkan（`VK_LAYER_DGNB_xproc_bridge` 隐式层，零外部 Vulkan SDK 依赖）与 NVIDIA NGX（`NVSDK_NGX_D3D12_*` / `NVSDK_NGX_VULKAN_*`）管线，将真实 3D Depth、Motion Vectors 与 Jitter 喂给原生 DLSS 5 与 DLSS-G，避免纯屏幕光流带来的 HUD/UI 拉扯与快速转身伪影。
- **低开销跨适配器异步传输**：基于约 475 MB 三槽环跨卡 `DEFAULT` 共享堆（`XProcSharedMemory`，支持 4K `RGBA16F` 8-Bpp 运动矢量与 4K scRGB/HDR10）及跨适配器 `ID3D12Fence` 同步；Vulkan 路径采用同卡 `VK_KHR_external_memory_win32` + `VK_KHR_external_semaphore_win32`（Timeline Semaphore ↔ `ID3D12Fence`）对接轻量级 D3D12 `COPY` 队列，与副卡 Process B 100% 协议统一。
- **三队列并发 Worker 与低延迟节拍同步**：副卡并行运行 `Async COPY DMA` 拉取队列、Tensor Core 4K **DLSS 5**（支持 1-Pass / 2-Pass）+ **2x / 3x / 4x MFG** 推理队列与高优先级呈递队列（G-Sync / VRR 显示器默认推荐 `Vsync=0` 消除 `2x FG` 拍频抖动；无 VRR 时开启 `Vsync=1` 禁用 `ALLOW_TEARING` 实现零撕裂），配合对称帧间隔 EMA 与主卡 `LowLatencyMode`（`0=Off` / `1=Reflex JIT` / `2=Ultra 0-Queue`）低延迟限流。
- **同型号双卡安全分工**：按 `WorkerGpuLuidLow` → `SubSysId` → 主显示器输出逐级识别副卡并排除 `gameGpuLuidLow`（Vulkan 下同步在 `vkEnumeratePhysicalDevices` 自动将无显示器主渲染卡重排至首位），即使两张显卡同型号（如双 RTX 5090）也不会撞车。
- **单文件控制端与 ~50 ms 实时热重载**：原生 Win32 + 静态链接 WebView2 单文件仪表盘（`DualGPU-Bridge.exe`），支持中英实时切换、NVML 双卡遥测、嵌套目录自动定位（`bin\x64` / `Binaries\Win64`）、5 项部署健康体检、一键部署/无痕卸载与诊断 ZIP 导出。

---

## 管线架构

Process A 在游戏进程内完成画面与 NGX 辅助缓冲采集，并通过跨卡共享显存异步投递至 Process B：

```mermaid
flowchart LR
    subgraph ProcA["Process A · 游戏进程（无显示器主渲染卡）"]
        A1["D3D12 透明代理<br/>(version.dll / xinput1_4.dll)<br/>Present + NGX D3D12"] --> A3["同卡 VRAM 暂存<br/>Color + Depth + MVec"]
        A2["Vulkan 隐式层<br/>(xproc_vk_layer.dll)<br/>vkQueuePresent + NGX VK"] -->|"Win32 ExtMem + Timeline Sem"| A3
        A3 --> A4["Async COPY DMA 队列"]
    end

    A4 -- "PCIe 跨适配器共享堆 (~475 MB, 3-Slot Ring)<br/>+ 跨卡 ID3D12Fence 同步" --> B1

    subgraph ProcB["Process B · nvngx.dll_xproc_worker.exe（副输出卡）"]
        B1["Queue 3 · 异步 COPY DMA 拉取"] --> B2["Queue 1 · Tensor Core<br/>4K DLSS 5 (1/2-Pass) + 2x/3x/4x MFG"]
        B2 --> B3["Queue 2 · 高优先级呈递<br/>置顶穿透叠加窗口"]
    end

    B3 --> D["主显示器直出（G-Sync / VRR 或 VSync）"]
    UI["DualGPU-Bridge.exe 控制端"] <-->|"XProcSharedMemory<br/>1 Hz 遥测 + ~50 ms 热重载"| ProcB
```

- **双 API 统一后端**：D3D12 与 Vulkan 游戏共享同一套 `Local\DualGpuNeuralBridgeShm_v2` / `Heap_v2` / `Fence_v2` 跨进程协议，Process B 副卡推理管线完全复用。
- **2D 菜单自动旁路（Menu Bypass）**：当游戏处于 2D 菜单或加载界面（无 NGX Depth/MVec 评估）时，副卡自动切换至低功耗旁路直出，进入 3D 画面后即时恢复神经渲染与帧生成。

---

## 实测性能总览（双 RTX 5090 · 4K 路径追踪）

> **测试环境**：Windows 11、双 NVIDIA RTX 5090（PCIe 5.0 ×8 + ×8，驱动 `621.47`）、AMD Ryzen 9 9950X，*Cyberpunk 2077*（v2.51）内置 Benchmark，统一画质：**3840×2160**、路径追踪（Path Tracing）、DLSS Quality（`2227×1253`）、光线重构（Ray Reconstruction）。

| 测试方案 | DLSS 5 模型 | 帧生成 (FG) | 真实底帧 | **实际输出平均帧** | 相对单卡同配置 Full-FP8 提升 |
| :--- | :---: | :---: | ---: | ---: | :---: |
| 单卡基准（无 DLSS 5） | 无 | 关闭 | 79.30 fps | **79.30 fps** | *(参考基线)* |
| 单卡基准 + 游戏内置 2x FG（无 DLSS 5） | 无 | 游戏 2x | ~69.2 fps | **138.39 fps** | *(参考基线)* |
| 单卡 `OptiScaler_DLSSNR`（无 FG） | **Full-FP8** | 关闭 | 47.53 fps | **47.53 fps** | 基准 |
| **双卡 · DualGPU-NeuralBridge（无 FG）** | **Full-FP8** | 关闭 | **67.88 fps** | **67.88 fps** | **+42.8% (+20.35 fps)** |
| 单卡 `OptiScaler_DLSSNR` + 2x FG | **Full-FP8** | 游戏 2x | ~46.4 fps | **92.75 fps** | 基准 |
| **双卡 · DualGPU-NeuralBridge + 2x FG** | **Full-FP8** | 副卡 2x | **67.89 fps** *(锁 70)* | **~135.6 fps** *(140 Hz 上限)* | **+46.2% (+42.85 fps)** |

- 单卡 RTX 5090 开启 4K **Full-FP8** 后，原生帧率直接下降 **-40.1%**（`79.30 → 47.53 fps`），叠加 2x FG 也仅 `92.75 fps`（底帧跌至 ~46.4 fps）。
- 通过 **DualGPU-NeuralBridge** 将 4K **Full-FP8 + 2x FG** 卸载至副卡 RTX 5090 后，输出帧率领先单卡 **+46.2%**（`~135.6` vs `92.75 fps`），真实底帧高出 **+21.5 fps**，几乎追平单卡**不开 DLSS 5** 时的 `138.39 fps`。

---

## 后端与同步模式速查

### 采集后端（扫描游戏目录自动识别）

| 后端类型 | 部署文件 | 挂载机制 | 适用游戏 |
| :--- | :--- | :--- | :--- |
| **D3D12（`version.dll`）** | `version.dll` + `xproc\` | 透明代理 + DXGI vtable Hook | Streamline 2.x / 不直接导入 XInput 1.4 的 3A D3D12 游戏 |
| **D3D12（`xinput1_4.dll`）** | `xinput1_4.dll` + `xproc\` | 透明代理 + IAT/vtable Hook | 直接导入 `xinput1_4.dll` 的 D3D12 游戏 |
| **Vulkan（`vulkan_layer`）** | `xproc\xproc_vk_layer.dll` + `.json` | Khronos `HKCU\...\Vulkan\ImplicitLayers`（非目标进程零开销原样透传） | 原生 Vulkan + DLSS 游戏 |

### 关键画质与兼容参数

| 参数 | 可选值 | 说明 |
| :--- | :--- | :--- |
| **DLSS 5 模型（`Preset`）** | `1 = Full-FP8` / `2 = Light-FP8` | 可选 2-Pass 级联增强（`NRPasses=2`、`NRPass2Preset`、`NRPass2Intensity`） |
| **多帧生成（`FGMulti`）** | `1x (关)` / `2x` / `3x` / `4x` | RTX 50 系最高支持 `4x`；RTX 40 系最高支持 `2x` |
| **主卡低延迟（`LowLatencyMode`）** | `0 = Off` / `1 = Reflex JIT`（默认）/ `2 = Ultra 0-Queue` | 限制主卡 GPU 帧排队堆积，支持运行中实时热切换 |
| **资源屏障模式（`EnhancedBarriers`）** | `-1 = 自动` / `0 = Legacy` / `1 = Enhanced` | 同时兼容传统 D3D12 状态屏障与 `ID3D12GraphicsCommandList7::Barrier` |
| **屏蔽游戏内置 FG（`BlockInGameDlssG`）** | `1 = 开启`（默认）/ `0 = 关闭` | 防止主卡加载游戏自带 `nvngx_dlssg`/`sl.dlss_g` 冲突；若 Streamline 游戏对拦截敏感，可在游戏内手动关闭 FG 后关闭此项 |
| **垂直同步（`Vsync`）** | `0 = 关闭`（VRR 默认）/ `1 = 开启` | G-Sync / VRR 显示器推荐 `0` 避免 2x FG 拍频抖动；定频显示器选 `1` 防撕裂 |

---

## 已测试通过的游戏

> **验证范围说明**：以下列表仅代表已在部分游戏场景中证实可正常挂载并实现 DLSS 5 / 多帧生成等目标功能，并不代表已使用本方案完成全流程通关，也不保证在所有关卡、过场动画或极端场景下均无异常。

| 游戏 | 图形 API | 状态 | 备注 |
| :--- | :---: | :---: | :--- |
| **赛博朋克 2077（Cyberpunk 2077）** | D3D12 | ✅ 已通过 | `DLSS 5 + 2x/3x/4x MFG`（4K 路径追踪实测） |
| **黑神话：悟空（Black Myth: Wukong）** | D3D12 | ✅ 已通过 | `DLSS 5 + 2x/3x/4x MFG`（游戏内 Benchmark 实测；建议使用 `nvngx_dlssg.dll v310.9+`） |
| **影之刃零（Phantom Blade Zero）** | D3D12 | ✅ 已通过 | `DLSS 5 + MFG` |
| **控制：共振（Control Resonant）** | D3D12 | ✅ 已通过 | `DLSS 5 + MFG` |
| **Darner v2026.12.25.01** | D3D12 | ✅ 已通过 | `DLSS 5 + MFG`（部署至 `native\` D3D12 主程序子目录） |
| **Tequila 0.8.1** | D3D12 | ✅ 已通过 | `DLSS 5 + 2x/3x/4x MFG`（双 RTX 5090 4K 实测通过；若游戏帧尾并行队列触发 TDR，可设置环境变量 `LARP_PRESENT_QUEUE=0`） |
| **Longshot** | Vulkan | ✅ 已通过 | 双 RTX 5090 实测 4K `DLSS 5 + 2x FG`；该游戏需设置 `DepthInverted=0` |

---

## 快速开始

### 前置条件

- **系统与运行环境**：Windows 10 / 11 64 位（推荐 Windows 11 并开启 **硬件加速 GPU 计划 / HAGS**），需安装 Microsoft Edge WebView2 Runtime（Win11 默认自带）。
- **双显卡与 PCIe 带宽**：
  - **主渲染卡（Process A · Game GPU）**：支持 D3D12 / Vulkan 与 DLSS 超分的 NVIDIA RTX 显卡（RTX 20 / 30 / 40 / 50 系），**不接显示器**；
  - **副输出卡（Process B · Display GPU）**：连接主显示器 —— **RTX 50 系**最高支持 **4x MFG**，**RTX 40 系**最高支持 **2x FG**，其他支持 DLSS 5 的显卡运行 `1x` 神经渲染；
  - **PCIe 带宽**：建议双卡均工作在 **PCIe 4.0 ×8 / 5.0 ×8** 及以上，以降低跨卡 DMA 延迟。
- **NVIDIA 驱动与本地自备运行库**：
  - **推荐驱动**：**NVIDIA `621.47+`**（支持 DLSS 5 的驱动分支，提供 NGXCore `_nvngx.dll`）。
  - 本机自备 `nvngx_dlssnr.dll`（必填，DLSS 5）与 `nvngx_dlssg.dll`（开启 `2x/3x/4x` MFG 所需；**推荐 `v310.9+`**，旧版如 `310.1` 可能导致副卡 `DLSS-G CreateFeature` 报 `0xBAD00005`）。

> [!TIP]
> **显示器接线与主/副卡分工铁律（重要！）**
>
> 请务必将主显示器线（**DP / HDMI**）插在 **副输出卡（Process B · DLSS 5 + MFG GPU）** 上，让 **主渲染卡（Process A · Game GPU）** 不接显示器。
> 如果反过来让接显示器的卡跑游戏、没接显示器的卡跑副卡 Worker，会迫使 Windows DWM 在每帧输出时额外走**第二次跨卡 PCIe 回传**（4K 140Hz 下多占 ~4–5 GB/s 双向带宽），同时失去硬件独立翻转（Independent Flip），增大延迟抖动并可能使 **G-Sync / VRR** 失效。如需调换两张卡分工，请先物理换插显示器线，控制端会自动识别更新。

### 一键部署与调参步骤

1. **运行 `dist\DualGPU-Bridge.exe`**，在 **快速部署** 页面确认左侧 **Game GPU（无显示器主卡）** 与右侧 **DLSS 5 + MFG GPU（接主显示器副卡）** 拓扑无误。
2. **选择目标游戏目录**：
   - 选中游戏根目录（自动向下定位 `bin\x64` / `Binaries\Win64` 等主程序目录），或点击 **检测已部署游戏** 直接载入已部署清单；
   - 点击 **重新扫描**，核对识别出的 `TargetExe`、代理类型（`version.dll` / `xinput1_4.dll` / `Vulkan Layer`）与 5 项健康体检状态。
3. **确认本地运行库**：确保 `nvngx_dlssnr.dll` 与 `nvngx_dlssg.dll` 显示绿勾（如未自动找到，点击 **浏览文件** 手动指定）。
4. **游戏内设置与一键部署**：
   - 在游戏设置中**开启 DLSS 超分辨率 / DLAA**，并**关闭游戏内置帧生成（FG）**；
   - 点击 **【一键部署】**，随后点击 **【启动游戏】**。
5. **实时调参与无痕卸载**：
   - 在 **画质与帧生成** 页面拖动滑块、点击 `-/+` 或切换开关即可 **~50 ms 实时热重载**（支持 `RefreshLimitHz = 0` 无限制或一键匹配 `显示器 Hz - 4`）；
   - 随时可点击 **【卸载并还原】** 彻底清理注入文件、恢复 `.orig_bak` 备份并还原 `UserGpuPreferences` 与 Vulkan `ImplicitLayers` 注册表项。

---

## 内置全局热键速查

| 快捷键 | 功能说明 |
| :--- | :--- |
| `Ctrl + Alt + F4` | 实时翻转 DLSS-G 运动矢量方向（`FGInvertMV`） |
| `Ctrl + Alt + F5` | 循环切换帧生成倍数（`1x 关闭 → 2x → 3x → 4x`） |
| `Ctrl + Alt + F6` | 隐藏 / 显示副卡输出叠加层 |
| `Ctrl + Alt + F7` | 循环切换对比视图（`DLSS 5 + FG → 分屏 Split → 原始输入`） |
| `Ctrl + Alt + F8` | 热切换 DLSS 5 模型（`Full-FP8 ↔ Light-FP8`） |
| `Ctrl + Alt + F9` / `F11` | 微调神经渲染强度（`Intensity -0.05 / +0.05`） |
| `Ctrl + Alt + F10` | 激活 / 暂停双卡桥接（`Arm / Disarm`） |
| `Ctrl + Alt + F12` | 手动重载 `xproc_mgpu.ini` |

---

## 从源码编译

需要 Visual Studio 2022 / Build Tools（MSVC x64 `cl`、`ml64`、`rc`）与 Windows 10/11 SDK。**无需安装外部 Vulkan SDK。**

在仓库根目录运行：

```bat
rem 全量编译（核心代理 + Vulkan 层 + 副卡 Worker + 桌面控制端）
build_all.bat

rem 仅编译核心组件
build_all.bat core
```

编译产物输出至 `dist\` 目录：
- `dist\DualGPU-Bridge.exe` — 单文件桌面控制端（静态链接 CRT 与 WebView2LoaderStatic）
- `dist\core\nvngx.dll_xproc_worker.exe` — Process B 统一三队列 Worker
- `dist\core\xproc_proxy_version.dll` — Process A D3D12 `version.dll` 代理
- `dist\core\xproc_proxy_xinput.dll` — Process A D3D12 `xinput1_4.dll` 代理
- `dist\core\xproc_vk_layer.dll` — Process A Vulkan 隐式层（`VK_LAYER_DGNB_xproc_bridge`）

### 内置离线自检命令

```bat
rem Worker 双卡 NVML 遥测自检
dist\core\nvngx.dll_xproc_worker.exe --nvml-test

rem 控制端硬件探测与端到端部署/卸载自动化自检
dist\DualGPU-Bridge.exe --self-test-json selftest.json
dist\DualGPU-Bridge.exe --e2e-test %TEMP%\dgnb_e2e e2e_report.json
```

---

## 已知限制与当前边界

- **仅限单机游戏**：专为支持原生 DLSS SR/DLAA 的 D3D12 / Vulkan 单机游戏设计，**请勿用于带内核级反作弊的联机竞技游戏**。
- **引擎深度 / 运动矢量极性差异**：部分引擎（特别是 Vulkan 或自定义渲染器）采用非反转深度（需设 `DepthInverted=0`）或相反运动矢量方向（需开 `FGInvertMV=1` 或按 `Ctrl+Alt+F4`）。
- **对 Streamline 拦截敏感的游戏**：默认 `BlockInGameDlssG=1` 在个别 Streamline 游戏中可能导致 Streamline 回退到其他渲染路径；可在「高级兼容参数」中关闭 `BlockInGameDlssG` 并确保游戏内已手动关闭内置 FG。
- **硬件验证范围**：目前主要基准与长跑验证均基于双 RTX 5090 平台；异构双卡组合（如 RTX 50 + RTX 40）架构上支持，但 PCIe 带宽与节拍表现可能因主板拓扑而异。

---

## 仓库结构

```text
DualGPU-NeuralBridge/
├── build_all.bat                  # MSVC x64 一键构建脚本（all / core）
├── src/
│   ├── common/
│   │   ├── xproc_shared.h         # 跨进程共享内存、三槽环布局与 NGX 接口定义
│   │   ├── vk_minimal.h           # 零外部 SDK 的最小 Vulkan 1.0–1.3 + Win32 互操作 C ABI
│   │   ├── frame_flow.h           # 帧节拍与流水线流控辅助
│   │   └── gpu_stage_time.h       # 分阶段 GPU / DMA 耗时统计工具
│   ├── core/
│   │   ├── xproc_producer.cpp     # Process A 统一 D3D12 Producer（version / xinput1_4）
│   │   ├── xproc_vk_layer.cpp     # Process A Vulkan 隐式层 Producer
│   │   ├── xproc_worker.cpp       # Process B 三队列 DLSS 5 + 2x/3x/4x MFG Worker
│   │   └── *.def / *_tramp.asm    # 代理与 Vulkan 层导出表 / x64 跳板汇编
│   └── app/
│       ├── main.cpp               # 原生 Win32 + WebView2 后端、部署器与 E2E 自检
│       ├── ui.html                # 内嵌中英双语暗色玻璃仪表盘界面
│       └── app.rc / resource.h    # 版本资源与内嵌 UI 定义
├── tests/                         # D3D12 与 Vulkan 独立回归及生命周期测试
├── third_party/webview2/          # Microsoft Edge WebView2 静态加载器头文件与库
├── THIRD_PARTY_NOTICES.txt        # 第三方依赖许可声明
└── LICENSE                        # MIT 许可证
```

---

## 致谢、开源许可与法律声明

- **[maohgad-web/Neural-coprocessor](https://github.com/maohgad-web/Neural-coprocessor)（MGPU Bridge）**：虽然 `DualGPU-NeuralBridge` 是完全独立编写、不依赖 ReShade 的原生跨进程实现（自研 D3D12 代理、Vulkan 隐式层、三队列 Worker 与桌面控制端），但谨此致谢 Marcelo Guibout 在利用跨卡共享堆将 DLSS 神经渲染卸载至副卡以及 `nvngx.dll_` 模块命名思路上的先行探索。

本仓库中的原创源码、构建脚本、测试与文档均采用 **[MIT 许可证](LICENSE)** 开源。第三方组件（Microsoft Edge WebView2 SDK）继续受各自原有许可证约束，详见 [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt)。本仓库不包含亦不分发任何 NVIDIA 闭源 DLL。

---

## 开发说明

本项目代码与文档由 **Google Neon** 完成编写。
