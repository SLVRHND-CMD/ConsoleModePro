<div align="center">

# ConsoleMode Pro

**Standalone, all-in-one console-grade frame pacing, display orchestration, and native graphics hook engine (DX11 / DX12 / Vulkan / OpenGL) for Windows PC gaming — zero RTSS required.**

[![Platform](https://img.shields.io/badge/Windows-x64-0078D4?style=flat-square&logo=windows)](https://dotnet.microsoft.com/)
[![Engine](https://img.shields.io/badge/Engine-C%2B%2B20%20DX11%20%7C%20DX12%20%7C%20Vulkan%20%7C%20OpenGL-00599C?style=flat-square&logo=cplusplus)](./native/ConsoleModePro.Hook)
[![Overlay](https://img.shields.io/badge/Overlay-Dear%20ImGui%20HUD%20%2B%20Menu-8B5CF6?style=flat-square)](./native/ConsoleModePro.Hook)
[![VRR](https://img.shields.io/badge/VRR-NVAPI%20%2B%20ADLX-10B981?style=flat-square)](./native/ConsoleModePro.Drivers)
[![UI](https://img.shields.io/badge/UI-.NET%208.0%20WPF-512BD4?style=flat-square&logo=dotnet)](./src/ConsoleModePro)
[![License](https://img.shields.io/badge/License-MIT-10B981?style=flat-square)](./LICENSE)

</div>

---

### ConsoleMode Pro vs. ConsoleMode Lite

| Feature | **ConsoleMode Pro** *(this repo)* | **[ConsoleMode Lite](https://github.com/SLVRHND-CMD/ConsoleMode)** |
| :--- | :--- | :--- |
| **External Dependencies** | **None** — built-in native C++20 hook & driver DLLs | Requires RTSS (+ optional Lossless Scaling) |
| **Frame Pacing** | In-process DX11 / DX12 / Vulkan / OpenGL present hooks + sub-ms pacer | Orchestrates `RTSSHooks64.dll` |
| **Swapchain Upgrades** | DX11 Flip Model (`FLIP_DISCARD` + `ALLOW_TEARING` + waitable object) | None |
| **In-Game Overlay** | Built-in Dear ImGui Quick Access menu + HUD across DX11, DX12, Vulkan & OpenGL (`Alt+Insert` / `Guide+A` / `LB+RB+Back`) | External RTSS OSD |
| **Hardware VRR** | Direct NVIDIA NVAPI & AMD ADLX G-Sync / FreeSync control | Manual / OS default |
| **Control Center & Launch** | Pre-Flight Readiness monitor, per-game profiles, one-click **Launch & Inject**, Live Activity console | Profile selector + tray app |
| **Custom FPS Targets** | 60 / 40 / 30 / **Custom FPS** + exact NTSC rational pacing | 60 / 40 / 30 / LSFG 3x |
| **Anti-Cheat / Multiplayer** | **Single-player / offline focused** (uses DLL injection) | **Anti-cheat safe** (zero injection) |

---

## Implemented Capabilities

- **Desktop Control Center (`ConsoleModePro.exe`):** Manages per-game FPS/sync profiles, runs live **Pre-Flight Readiness** checks (native DLLs, Shared-Memory IPC, Administrator elevation, display Hz capability, GPU VRR status, game path & process status), launches and injects via one-click **Launch & Inject** or attaches automatically on launch, and streams real-time FPS/frametime/API telemetry alongside a **Live Activity** log console.
- **M1 / M1.5 — Native C++20 DX11 & DX12 Hook (`ConsoleModePro.Hook.x64.dll`):** Hooks `IDXGISwapChain::Present`, `Present1`, `ResizeBuffers`, and swapchain creation via MinHook, upgrading DX11 games to Flip Model (`FLIP_DISCARD`, `ALLOW_TEARING`, waitable swapchains) with sub-millisecond hybrid/waitable/busy-wait pacing and exact NTSC rational targets (`5994/100`, `3996/100`, `2997/100`).
- **M2A — In-Game Quick Access Overlay:** Dear ImGui overlay rendered directly in DX11, DX12, Vulkan, and OpenGL games (telemetry HUD modes + live FPS/pacing overrides via `Alt+Insert`, `Guide+A`, or `LB+RB+Back`).
- **M2B — Hardware VRR Driver Control (`ConsoleModePro.Drivers.x64.dll`):** Direct NVIDIA G-Sync (NVAPI) and AMD FreeSync (ADLX v2.0) driver interrogation and crash-safe state toggling/restoration.
- **M2C — Vulkan & OpenGL Hook Support:** Non-intrusive late-load hooks for `vulkan-1.dll` (+ direct ICD driver entrypoints) and `opengl32.dll` (`wglSwapBuffers` / `wglDeleteContext`), plus `PresentArbiter` protection against DXGI-interop double-pacing.

See [spec.md](./spec.md) for the full roadmap (including M3 built-in swapchain Frame Generation & M4 Console-Grade Dynamic Automation).

---

## Download & Run (Windows x64)

Every push to `main` builds a self-contained Windows bundle on GitHub Actions (no `.NET 8 SDK` or `Visual Studio 2022` needed to run):

1. Open the [**GitHub Actions CI**](https://github.com/SLVRHND-CMD/ConsoleModePro/actions) tab and select the latest green **`CI`** workflow run.
2. Scroll to **Artifacts** and download **`ConsoleModePro-win-x64`**.
3. Extract the `.zip` into any folder and keep these three files together:
   - `ConsoleModePro.exe`
   - `ConsoleModePro.Hook.x64.dll`
   - `ConsoleModePro.Drivers.x64.dll`
4. Run `ConsoleModePro.exe` (use *Run as administrator* only if a specific game itself runs elevated), check **Pre-Flight Readiness**, add your game profile, and click **Launch & Inject** or **Activate Selected**.

---

## Building from Source (Windows x64)

### Prerequisites
- **Windows 10 / 11 (x64)**
- **Visual Studio 2022** (Desktop development with C++ + CMake)
- **.NET 8 SDK (x64)**

### 1. Build the Native C++20 Hook & Driver DLLs
```powershell
cmake -B build-native -A x64
cmake --build build-native --config Release
ctest --test-dir build-native -C Release --output-on-failure
```

### 2. Build, Test, or Publish a Self-Contained Bundle
```powershell
dotnet build ConsoleModePro.sln -c Release
dotnet test ConsoleModePro.sln -c Release

# Optional: publish self-contained ConsoleModePro.exe + DLLs into .\releases\
.\publish-release.ps1
```

The build copies `ConsoleModePro.Hook.x64.dll` and `ConsoleModePro.Drivers.x64.dll` alongside `ConsoleModePro.exe` so the app can inject and pace DX11/DX12 games and toggle hardware VRR out of the box.

---

## License

Licensed under the [MIT License](./LICENSE).

