# DualGPU-NeuralBridge (Windows / D3D12 & Vulkan Cross-Process Multi-GPU DLSS 5 + MFG)

**English** | [简体中文](README_CN.md)

[Architecture](#architecture) · [Benchmarks](#benchmarks-dual-rtx-5090--4k-path-tracing) · [Backend & Modes](#backend--mode-overview) · [Verified Games](#tested--verified-games) · [Quick Start](#quick-start) · [Hotkeys](#in-game-global-hotkeys) · [Building](#building-from-source) · [Third-Party Notices](THIRD_PARTY_NOTICES.txt) · [License](LICENSE)

A **Windows DirectX 12 & Vulkan cross-process dual-GPU bridge** that offloads **NVIDIA DLSS 5 Neural Rendering** and **2x / 3x / 4x Multi-Frame Generation (MFG)** onto a dedicated secondary RTX GPU.

No SLI or NVLink bridge is required. **Process A (Game GPU)** focuses purely on rasterization, ray tracing, and DLSS Super Resolution, capturing the rendered frame alongside the engine's native **3D Depth buffer, per-pixel Motion Vectors, camera jitter, and cut/reset signals** before Present. Those planes stream over PCIe via Async COPY DMA and a ~475 MB 3-slot cross-adapter shared heap to **Process B (Display Worker GPU)**, which runs 4K DLSS 5 (`Full-FP8` / `Light-FP8`, 1-pass or 2-pass) and 2x/3x/4x MFG directly to the primary display with a single-file desktop controller.

> [!IMPORTANT]
> **Open-Source Compliance Notice**
>
> This repository and its compiled releases **do NOT contain or distribute any NVIDIA proprietary closed-source binaries** (such as `nvngx_dlssnr.dll`, `nvngx_dlssg.dll`, `nvngx_dlss.dll`, `nvngx_dlssd.dll`, or `sl.*.dll`).
> All neural rendering and frame-generation workloads dynamically load **your own locally installed** NVIDIA driver / SDK libraries at runtime.

---

## Key Features

- **Native Engine Data Capture (Not 2D Video Post-Processing)**: Hooks directly into D3D12 (`version.dll` / `xinput1_4.dll` transparent proxy) or Vulkan (`VK_LAYER_DGNB_xproc_bridge` implicit layer, zero external Vulkan SDK dependency) and NVIDIA NGX (`NVSDK_NGX_D3D12_*` / `NVSDK_NGX_VULKAN_*`). Passes real 3D Depth, Motion Vectors, and Jitter to native DLSS 5 & DLSS-G—preserving clean HUD/UI and fast-motion stability without screen-space optical-flow warping.
- **Zero-Race Cross-Adapter Transport**: Uses a ~475 MB 3-slot ring `DEFAULT` cross-adapter shared heap (`XProcSharedMemory`, supporting 4K `RGBA16F` 8-Bpp Motion Vectors and 4K scRGB/HDR10) and cross-adapter `ID3D12Fence` signaling. On Vulkan, uses same-GPU `VK_KHR_external_memory_win32` + `VK_KHR_external_semaphore_win32` (Timeline Semaphore ↔ `ID3D12Fence`) into a lightweight D3D12 `COPY` queue so Process B stays 100% unified.
- **3-Queue Concurrent Worker & Low-Latency Sync**: Dedicated Async COPY DMA pull queue, Tensor Core 4K **DLSS 5** (1-pass or 2-pass cascade) + **2x / 3x / 4x MFG** inference queue, and high-priority presentation queue (`Vsync=0` default for G-Sync/VRR; `Vsync=1` with `ALLOW_TEARING` disabled for tear-free fixed-refresh displays). Paired with symmetric pacing EMA and Game-GPU `LowLatencyMode` (`0=Off` / `1=Reflex JIT` / `2=Ultra 0-Queue`).
- **Identical-GPU Safe Topology**: Automatically assigns the headless GPU to Process A and the display-attached GPU to Process B via `WorkerGpuLuidLow` → `SubSysId` → Display Output matching (and Vulkan `vkEnumeratePhysicalDevices` reordering), preventing dual identical-model GPUs (e.g., dual RTX 5090) from colliding on the same adapter.
- **Single-File Dashboard & ~50 ms Live Hot-Reload**: Native Win32 + statically linked WebView2 controller (`DualGPU-Bridge.exe`) with bilingual UI (`EN / 中文`), real-time NVML dual-GPU telemetry, nested game binary detection (`bin\x64`, `Binaries\Win64`), 5-item deployment health check, 1-click deploy/uninstall, and diagnostics ZIP export.

---

## Architecture

Process A captures color and NGX auxiliary buffers inside the game process and transfers them asynchronously to Process B over PCIe shared VRAM:

```mermaid
flowchart LR
    subgraph ProcA["Process A · Game Process (Headless Game GPU)"]
        A1["D3D12 Proxy<br/>(version.dll / xinput1_4.dll)<br/>Present + NGX D3D12"] --> A3["Same-GPU VRAM Stage<br/>Color + Depth + MVec"]
        A2["Vulkan Implicit Layer<br/>(xproc_vk_layer.dll)<br/>vkQueuePresent + NGX VK"] -->|"Win32 ExtMem + Timeline Sem"| A3
        A3 --> A4["Async COPY DMA Queue"]
    end

    A4 -- "PCIe Cross-Adapter Shared Heap (~475 MB, 3-Slot Ring)<br/>+ Cross-Adapter ID3D12Fence" --> B1

    subgraph ProcB["Process B · nvngx.dll_xproc_worker.exe (Display GPU)"]
        B1["Queue 3 · Async COPY DMA Pull"] --> B2["Queue 1 · Tensor Core<br/>4K DLSS 5 (1/2-Pass) + 2x/3x/4x MFG"]
        B2 --> B3["Queue 2 · High-Priority Present<br/>Topmost Click-Through Overlay"]
    end

    B3 --> D["Primary Display (G-Sync / VRR or VSync)"]
    UI["DualGPU-Bridge.exe Dashboard"] <-->|"XProcSharedMemory<br/>1 Hz Telemetry + ~50 ms Hot-Reload"| ProcB
```

- **Unified Worker Across APIs**: Both D3D12 and Vulkan games feed the exact same `Local\DualGpuNeuralBridgeShm_v2` / `Heap_v2` / `Fence_v2` IPC protocol, reusing Process B without duplicating AI inference code.
- **2D Menu Auto-Bypass**: When a game enters 2D menus or loading screens (no NGX Depth/MVec evaluation), Process B seamlessly bypasses neural rendering and MFG with minimal power draw, then re-engages automatically when 3D gameplay resumes.

---

## Benchmarks (Dual RTX 5090 · 4K Path Tracing)

> **Testbed**: Windows 11, Dual NVIDIA RTX 5090 (PCIe 5.0 ×8 + ×8, driver `621.47`), AMD Ryzen 9 9950X, *Cyberpunk 2077* (v2.51) built-in benchmark at **3840×2160**, Path Tracing, DLSS Quality (`2227×1253`), Ray Reconstruction.

| Configuration | DLSS 5 Model | Frame Gen | Base FPS | **Effective Output FPS** | Gain vs. Single-GPU Full-FP8 |
| :--- | :---: | :---: | ---: | ---: | :---: |
| Single GPU (Baseline, No DLSS 5) | None | Off | 79.30 fps | **79.30 fps** | *(reference)* |
| Single GPU + Native 2x FG (No DLSS 5) | None | Game 2x | ~69.2 fps | **138.39 fps** | *(reference)* |
| Single GPU (`OptiScaler_DLSSNR`, No FG) | **Full-FP8** | Off | 47.53 fps | **47.53 fps** | Baseline |
| **Dual GPU · DualGPU-NeuralBridge (No FG)** | **Full-FP8** | Off | **67.88 fps** | **67.88 fps** | **+42.8% (+20.35 fps)** |
| Single GPU (`OptiScaler_DLSSNR` + 2x FG) | **Full-FP8** | Game 2x | ~46.4 fps | **92.75 fps** | Baseline |
| **Dual GPU · DualGPU-NeuralBridge + 2x FG** | **Full-FP8** | Worker 2x | **67.89 fps** *(paced @ 70)* | **~135.6 fps** *(140 Hz cap)* | **+46.2% (+42.85 fps)** |

- Enabling 4K **Full-FP8** on a single RTX 5090 cuts native FPS by **-40.1%** (`79.30 → 47.53 fps`) and drags 2x FG down to `92.75 fps` (~46.4 base fps).
- Offloading 4K **Full-FP8 + 2x FG** to the second RTX 5090 delivers **+46.2% higher output FPS** (`~135.6` vs. `92.75 fps`) and **+21.5 higher base FPS**, virtually matching single-GPU 2x FG *without* DLSS 5 (`138.39 fps`).

---

## Backend & Mode Overview

### Capture Backends (Auto-Detected on Scan)

| Backend | Deployed Artifact | Injection Mechanism | Target Games |
| :--- | :--- | :--- | :--- |
| **D3D12 (`version.dll`)** | `version.dll` + `xproc\` | Transparent proxy + DXGI vtable hook | Streamline 2.x / AAA D3D12 games without XInput 1.4 import |
| **D3D12 (`xinput1_4.dll`)** | `xinput1_4.dll` + `xproc\` | Transparent proxy + IAT/vtable hook | D3D12 games directly importing `xinput1_4.dll` |
| **Vulkan (`vulkan_layer`)** | `xproc\xproc_vk_layer.dll` + `.json` | Khronos `HKCU\...\Vulkan\ImplicitLayers` (non-target processes pass through with zero overhead) | Native Vulkan + DLSS games |

### Key Tuning & Compatibility Switches

| Setting | Options | Notes |
| :--- | :--- | :--- |
| **DLSS 5 Model (`Preset`)** | `1 = Full-FP8` / `2 = Light-FP8` | Optional 2-pass cascade (`NRPasses=2`, `NRPass2Preset`, `NRPass2Intensity`) |
| **Multi-Frame Gen (`FGMulti`)** | `1x (Off)` / `2x` / `3x` / `4x` | RTX 50 supports up to `4x`; RTX 40 supports up to `2x` |
| **Low-Latency Pacing (`LowLatencyMode`)** | `0 = Off` / `1 = Reflex JIT` (default) / `2 = Ultra 0-Queue` | Bounds Game-GPU frame queue backlog; hot-reloads live |
| **Barrier Mode (`EnhancedBarriers`)** | `-1 = Auto` / `0 = Legacy` / `1 = Enhanced` | Supports both legacy D3D12 states and `ID3D12GraphicsCommandList7::Barrier` |
| **In-Game FG Shield (`BlockInGameDlssG`)** | `1 = On` (default) / `0 = Off` | Prevents Game GPU from loading `nvngx_dlssg`/`sl.dlss_g`; turn off if a Streamline title requires intact init (while keeping in-game FG off) |
| **VSync (`Vsync`)** | `0 = Off` (default for VRR) / `1 = On` | Use `0` with G-Sync/VRR to avoid 2x FG beat judder; use `1` for tear-free fixed-refresh |

---

## Tested & Verified Games

> **Verification Scope**: Entries below confirm that the bridge successfully hooks into the title and delivers DLSS 5 / MFG in tested gameplay scenes; this does not imply full-playthrough completion or guaranteed stability across every mission, cutscene, or edge-case scene.

| Game | API | Status | Notes |
| :--- | :---: | :---: | :--- |
| **Cyberpunk 2077** | D3D12 | ✅ Verified | `DLSS 5 + 2x/3x/4x MFG` (4K Path Tracing benchmarked) |
| **Black Myth: Wukong** | D3D12 | ✅ Verified | `DLSS 5 + 2x/3x/4x MFG` (in-game benchmark tested; use `nvngx_dlssg.dll v310.9+`) |
| **Phantom Blade Zero** | D3D12 | ✅ Verified | `DLSS 5 + MFG` |
| **Control Resonant** | D3D12 | ✅ Verified | `DLSS 5 + MFG` |
| **Darner v2026.12.25.01** | D3D12 | ✅ Verified | `DLSS 5 + MFG` (targets the `native\` D3D12 binary folder) |
| **Tequila 0.8.1** | D3D12 | ✅ Verified | `DLSS 5 + 2x/3x/4x MFG` (4K tested on dual RTX 5090; set `LARP_PRESENT_QUEUE=0` if the game's end-of-frame overlap queue hits TDR) |
| **Longshot** | Vulkan | ✅ Verified | 4K `DLSS 5 + 2x FG` on dual RTX 5090; set `DepthInverted=0` |

---

## Quick Start

### Prerequisites

- **OS & Runtime**: Windows 10 / 11 64-bit (Windows 11 with **Hardware-Accelerated GPU Scheduling / HAGS** recommended) and Microsoft Edge WebView2 Runtime (built into Windows 11).
- **Dual-GPU Hardware & PCIe**:
  - **Game GPU (Process A)**: NVIDIA RTX GPU (RTX 20 / 30 / 40 / 50) supporting D3D12 / Vulkan + DLSS SR, kept **headless** (no monitor plugged in).
  - **Worker / Display GPU (Process B)**: Connected to your primary monitor — **RTX 50** up to **4x MFG**, **RTX 40** up to **2x FG**, other DLSS 5-capable GPUs run `1x` NR.
  - **PCIe Link**: **PCIe 4.0 ×8 / 5.0 ×8** or higher on both slots recommended to minimize DMA transfer latency.
- **NVIDIA Driver & Local Libraries (User-Provided)**:
  - **NVIDIA Driver `621.47+`** (DLSS 5-capable branch providing NGXCore `_nvngx.dll`).
  - Local `nvngx_dlssnr.dll` (required for DLSS 5) and `nvngx_dlssg.dll` (required for `2x/3x/4x` MFG; **`v310.9+` recommended**—older builds such as `310.1` may fail `DLSS-G CreateFeature` with `0xBAD00005`).

> [!TIP]
> **Display Cabling & GPU Role Rule (Important!)**
>
> Always plug your primary monitor (**DP / HDMI**) into the **Worker / Display GPU (Process B)** and leave the **Game GPU (Process A)** headless.
> Swapping their roles forces Windows DWM to perform a **second cross-GPU PCIe copy** of every 4K frame (~4–5 GB/s extra bidirectional traffic), disables hardware **Independent Flip**, increases latency/judder, and can break **G-Sync / VRR**. To swap roles, physically move the monitor cable first—the dashboard detects the topology automatically.

### Deployment & Tuning Steps

1. **Launch `dist\DualGPU-Bridge.exe`** and verify the **Game GPU** (headless) and **DLSS 5 + MFG GPU** (primary display) on **Quick Deploy**.
2. **Select the Game Folder**:
   - Pick the game root folder (nested folders like `bin\x64` / `Binaries\Win64` are resolved automatically), or click **Scan Deployed Games** to reload an existing deployment.
   - Click **Rescan** to confirm `TargetExe`, auto-detected backend (`version.dll` / `xinput1_4.dll` / `Vulkan Layer`), and the 5-item health check.
3. **Verify Local NVIDIA Libraries**: Confirm `nvngx_dlssnr.dll` and `nvngx_dlssg.dll` show green checkmarks (browse manually if needed).
4. **In-Game Settings & Deploy**:
   - Inside the game, **enable DLSS Super Resolution / DLAA** and **disable built-in Frame Generation (FG)**.
   - Click **One-Click Deploy**, then **Launch Game**.
5. **Live Tuning & Clean Removal**:
   - Adjust DLSS 5 sliders, 1/2-pass mode, `FGMulti`, `LowLatencyMode`, and `RefreshLimitHz` (`0 = Unlimited` or `Display Hz - 4`) with **~50 ms live hot-reload**.
   - Click **Uninstall & Restore** at any time to cleanly remove injected files, restore `.orig_bak` backups, and revert Windows `UserGpuPreferences` and Vulkan `ImplicitLayers` registry entries.

---

## In-Game Global Hotkeys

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

---

## Building from Source

Requires Visual Studio 2022 / Build Tools (MSVC x64 `cl`, `ml64`, `rc`) and Windows 10/11 SDK. **No external Vulkan SDK installation is required.**

Run from the repository root:

```bat
rem Full build (core proxies + Vulkan layer + worker + desktop dashboard)
build_all.bat

rem Core binaries only
build_all.bat core
```

Clean artifacts are emitted to `dist\`:
- `dist\DualGPU-Bridge.exe` — Single-file desktop dashboard (statically linked CRT + WebView2LoaderStatic)
- `dist\core\nvngx.dll_xproc_worker.exe` — Process B unified 3-queue worker
- `dist\core\xproc_proxy_version.dll` — Process A D3D12 `version.dll` proxy
- `dist\core\xproc_proxy_xinput.dll` — Process A D3D12 `xinput1_4.dll` proxy
- `dist\core\xproc_vk_layer.dll` — Process A Vulkan Implicit Layer (`VK_LAYER_DGNB_xproc_bridge`)

### Built-In Self-Tests

```bat
rem Worker NVML dual-GPU telemetry check
dist\core\nvngx.dll_xproc_worker.exe --nvml-test

rem Desktop JSON hardware probe & end-to-end deploy/uninstall self-test
dist\DualGPU-Bridge.exe --self-test-json selftest.json
dist\DualGPU-Bridge.exe --e2e-test %TEMP%\dgnb_e2e e2e_report.json
```

---

## Known Limitations

- **Single-Player Only**: Designed exclusively for single-player D3D12 / Vulkan games with native DLSS SR/DLAA. **Do NOT use in online competitive games with kernel-level anti-cheat.**
- **Game-Specific Depth / MV Polarity**: Some engines (especially Vulkan titles or custom renderers) use non-reversed depth (`DepthInverted=0`) or inverted motion-vector signs (`FGInvertMV=1` / `Ctrl+Alt+F4`).
- **Streamline-Sensitive Titles**: Blocking `nvngx_dlssg.dll` (`BlockInGameDlssG=1`) can cause certain Streamline titles to fall back to alternate render paths; disable `BlockInGameDlssG` in **Advanced Compatibility** while keeping in-game FG off.
- **Hardware Coverage**: Primary benchmarks and soak tests have been validated on dual RTX 5090 systems; heterogeneous dual-GPU pairings (e.g., RTX 50 + RTX 40) are supported architecturally but may exhibit different PCIe/pacing characteristics.

---

## Repository Layout

```text
DualGPU-NeuralBridge/
├── build_all.bat                  # One-click MSVC x64 build script (all / core)
├── src/
│   ├── common/
│   │   ├── xproc_shared.h         # Cross-process SHM, 3-slot ring layout & NGX ABI
│   │   ├── vk_minimal.h           # Zero-SDK minimal Vulkan 1.0–1.3 + Win32 interop C ABI
│   │   ├── frame_flow.h           # Frame pacing & pipeline flow helpers
│   │   └── gpu_stage_time.h       # Per-stage GPU/DMA timing utilities
│   ├── core/
│   │   ├── xproc_producer.cpp     # Process A unified D3D12 Producer (version / xinput1_4)
│   │   ├── xproc_vk_layer.cpp     # Process A Vulkan Implicit Layer Producer
│   │   ├── xproc_worker.cpp       # Process B 3-queue DLSS 5 + 2x/3x/4x MFG Worker
│   │   └── *.def / *_tramp.asm    # Proxy & Vulkan layer export definitions / x64 trampolines
│   └── app/
│       ├── main.cpp               # Native Win32 + WebView2 backend, deployer & E2E self-tests
│       ├── ui.html                # Embedded bilingual Dark Glass dashboard UI
│       └── app.rc / resource.h    # Version metadata & embedded UI resource
├── tests/                         # Standalone D3D12 & Vulkan regression / lifetime tests
├── third_party/webview2/          # Microsoft Edge WebView2 static loader headers & lib
├── THIRD_PARTY_NOTICES.txt        # Third-party license notices
└── LICENSE                        # MIT License
```

---

## Acknowledgments, License & Legal Notice

- **[maohgad-web/Neural-coprocessor](https://github.com/maohgad-web/Neural-coprocessor) (MGPU Bridge)**: While `DualGPU-NeuralBridge` is a clean-room, ReShade-free native cross-process implementation (with its own D3D12 proxies, Vulkan Implicit Layer, 3-queue worker, and desktop dashboard), we acknowledge Marcelo Guibout's pioneering work in offloading DLSS Neural Rendering to a secondary GPU via cross-adapter shared heaps and the `nvngx.dll_` module-naming approach.

Original source code, build scripts, tests, and documentation in this repository are released under the **[MIT License](LICENSE)**. Third-party components (Microsoft Edge WebView2 SDK) remain subject to their respective licenses — see [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt). No NVIDIA closed-source DLLs are included or distributed.

---

## Development Credits

Codebase and documentation authored by **Google Neon**.
