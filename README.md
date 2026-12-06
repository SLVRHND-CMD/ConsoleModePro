<div align="center">

# ConsoleMode Pro

**Standalone, all-in-one console-grade frame pacing, display orchestration, and native DirectX hook engine for Windows PC gaming — zero RTSS required.**

[![Platform](https://img.shields.io/badge/Windows-x64-0078D4?style=flat-square&logo=windows)](https://dotnet.microsoft.com/)
[![Engine](https://img.shields.io/badge/Engine-C%2B%2B20%20DX11%20%7C%20DX12-00599C?style=flat-square&logo=cplusplus)](./native/ConsoleModePro.Hook)
[![UI](https://img.shields.io/badge/UI-.NET%208.0%20WPF-512BD4?style=flat-square&logo=dotnet)](./src/ConsoleModePro)
[![License](https://img.shields.io/badge/License-MIT-10B981?style=flat-square)](./LICENSE)

</div>

---

### ConsoleMode Pro vs. ConsoleMode Lite

| Feature | **ConsoleMode Pro** *(this repo)* | **[ConsoleMode Lite](https://github.com/SLVRHND-CMD/ConsoleMode)** |
| :--- | :--- | :--- |
| **External Dependencies** | **None** — built-in native C++20 hook engine | Requires RTSS (+ optional Lossless Scaling) |
| **Frame Pacing** | In-process DX11/DX12 `Present` hook + sub-ms hybrid pacer | Orchestrates `RTSSHooks64.dll` |
| **Swapchain Upgrades** | DX11 Flip Model (`FLIP_DISCARD` + `ALLOW_TEARING`) | None |
| **Custom FPS Targets** | 60 / 40 / 30 / **Custom FPS** + exact NTSC rational pacing | 60 / 40 / 30 / LSFG 3x |
| **Live Telemetry** | Real-time API detection (`DX11`/`DX12`), FPS, frametime via Shared Memory IPC | RTSS readback verification |
| **Anti-Cheat / Multiplayer** | **Single-player / offline focused** (uses DLL injection) | **Anti-cheat safe** (zero injection) |

---

## Current Milestone (M1: DX11 + DX12 Native Pacer)

- **Native C++20 Hook (`ConsoleModePro.Hook.x64.dll`):** Hooks `IDXGISwapChain::Present`, `Present1`, `ResizeBuffers`, and swapchain creation via MinHook for both **DirectX 11** and **DirectX 12**.
- **Sub-Millisecond Hybrid Frame Pacer:** Combines OS sleep with spin-wait finish (`_mm_pause`) and hitch-safe deadline recovery for flat 16.67 ms (60 FPS), 25.00 ms (40 FPS), 33.33 ms (30 FPS), or custom frame times — including exact NTSC rational pacing (`5994/100`, `3996/100`, `2997/100`).
- **Zero-Lock Shared-Memory IPC:** Real-time binary IPC (`Local\ConsoleModePro_IPC_v1`) between the .NET 8 WPF control app and the injected native hook.
- **Crash-Safe Display Switching:** Exact rational refresh-rate detection (`EnumDisplaySettingsW` + `QueryDisplayConfig`) with automatic desktop restoration on exit or crash.

See [spec.md](./spec.md) for the full 4-milestone roadmap (In-game ImGui Quick Access overlay, NVAPI/ADLX VRR, Vulkan/OpenGL, and built-in swapchain Frame Generation).

---

## Building from Source (Windows x64)

### Prerequisites
- **Windows 10 / 11 (x64)**
- **Visual Studio 2022** (Desktop development with C++ + CMake)
- **.NET 8 SDK (x64)**

### 1. Build the Native C++20 Hook Engine
```powershell
cmake -B build-native -A x64
cmake --build build-native --config Release
ctest --test-dir build-native -C Release --output-on-failure
```

### 2. Build & Test the .NET 8 WPF App
```powershell
dotnet build ConsoleModePro.sln -c Release
dotnet test ConsoleModePro.sln -c Release
```

The build copies `ConsoleModePro.Hook.x64.dll` alongside `ConsoleModePro.exe` so the app can inject and pace DX11/DX12 games out of the box.

---

## License

Licensed under the [MIT License](./LICENSE).
