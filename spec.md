# ConsoleMode Pro — Technical Specification

## 1. Overview
**ConsoleMode Pro** is a standalone, all-in-one x64 Windows desktop & native-hook engine that delivers console-grade **60 FPS (Performance)**, **40 FPS (Balanced)**, **30 FPS (Cinematic)**, and **Custom FPS** frame pacing with automatic display refresh-rate switching — **with zero external dependencies** (no RTSS, no Lossless Scaling required).

Built on the clean dark-mode UX and crash-safe display orchestration of **[ConsoleMode Lite](https://github.com/SLVRHND-CMD/ConsoleMode)**, ConsoleMode Pro replaces external RTSS orchestration with its own native **C++20 DirectX hook DLL** (`ConsoleModePro.Hook.x64.dll`), shared-memory IPC, and high-precision frame pacer.

> **Anti-Cheat Notice:** Because ConsoleMode Pro injects a native graphics hook DLL into target game processes, it is designed for **single-player, offline, and non-anti-cheat PC games**. For multiplayer games protected by kernel anti-cheat (Vanguard, EAC, BattlEye, Ricochet), use **[ConsoleMode Lite](https://github.com/SLVRHND-CMD/ConsoleMode)** instead.

---

## 2. Roadmap & Milestones

### Milestone 1 — Foundation & Native DX11/DX12 Frame Pacer *(Current)*
- Port Lite's clean WPF dark UI, system tray, crash-safe display recovery, and session state machine.
- Build **C++20 `ConsoleModePro.Hook.x64.dll`** with **DX11 + DX12** swapchain hooking via MinHook (`IDXGISwapChain::Present`, `Present1`, `ResizeBuffers`, `CreateSwapChain*`).
- Sub-millisecond **Hybrid Sleep + Spin-Wait Frame Pacer** with exact rational NTSC pacing (`5994/100`, `3996/100`, `2997/100`) and hitch-safe deadline recovery.
- Optional **DX11 Flip Model upgrade** (`DXGI_SWAP_EFFECT_FLIP_DISCARD` + `ALLOW_TEARING`) and waitable swapchain latency control.
- Lock-free **Shared-Memory IPC** (`Local\ConsoleModePro_IPC_v1`) between the WPF UI and injected hook DLL with live telemetry (detected graphics API, live FPS, frame time ms).
- Native x64 DLL injector service (`NativeEngineService`) + automated Windows CI (MSVC + .NET 8).

### Milestone 2 — In-Game Console UX & Hardware VRR Control
- In-game **ImGui Quick Access Overlay** rendered directly onto the game's swapchain (controller chord + hotkey toggle for 30/40/60/Custom FPS & live frametime graph).
- Direct GPU driver integration (**NVAPI**, **AMD ADLX**, **Intel IGCL**) implementing `IVrrProvider` for automatic per-game G-Sync/FreeSync and HDR control.
- Expand graphics API support to **Vulkan** (`vkQueuePresentKHR`) and **OpenGL** (`wglSwapBuffers`).

### Milestone 3 — Steam Library Auto-Discovery, Console UX & Upscaler Ecosystem
- Auto-discover installed Steam games (`libraryfolders.vdf` + `appmanifest_*.acf` + Unreal `-Win64-Shipping.exe` resolution + anti-cheat warnings) and launch via `steam://rungameid/<AppId>`.
- Console-first WPF workspace with collapsible **Ready Check** pill, **Advanced Settings** drawer, nested **Recent Activity**, and GPU-aware **AMD FSR 4 / OptiScaler** management.
- Fast 350ms Toolhelp process detection with immediate launch attachment and automatic display/VRR restoration on exit.

### Milestone 4 — Console-Grade Dynamic Automation
- ETW (Event Tracing for Windows) zero-delay process interception before first swapchain creation.
- Dynamic auto-tiering (graceful 60 FPS → 40 FPS @ 120Hz fallback when GPU frametimes exceed budget).
- Custom EDID / display timing synthesis and per-game P-core / timer-resolution optimization.

---

## 3. Architecture

```text
ConsoleModePro/
├── ConsoleModePro.sln
├── CMakeLists.txt                       # Builds native C++20 hook DLL & C++ unit tests
├── native/
│   ├── ConsoleModePro.Hook/
│   │   ├── include/consolemode/
│   │   │   ├── ipc_protocol.h           # Packed binary shared-memory IPC layout (C++ <-> C#)
│   │   │   └── frame_pacer.h            # Sub-ms rational frame pacer & telemetry tracker
│   │   └── src/
│   │       ├── frame_pacer.cpp          # Platform-independent pacing & hitch recovery
│   │       ├── ipc_client.h/.cpp        # Windows Memory-Mapped File IPC client
│   │       ├── dxgi_hook.h/.cpp         # DX11 & DX12 IDXGISwapChain Present/Create hooks
│   │       └── dllmain.cpp              # Hook bootstrap, timer resolution, clean unload
│   └── tests/
│       └── frame_pacer_tests.cpp        # C++20 unit tests (CTest, runs on Windows & Linux)
├── src/
│   ├── ConsoleModePro/                  # .NET 8 WPF x64 App (UI, Tray, Orchestrator, Injector)
│   │   ├── Models/                      # AppConfig, GameProfile, DisplayCapabilities, RecoveryState
│   │   ├── Services/
│   │   │   ├── Interfaces/              # IDisplayService, INativeEngineService, IProcessWatcher, IVrrProvider, IConfigStore
│   │   │   ├── NativeIpcProtocol.cs     # StructLayout-matched C# mirror of ipc_protocol.h
│   │   │   ├── NativeEngineService.cs   # Shared-memory host + x64 DLL injector + telemetry reader
│   │   │   ├── DisplayService.cs        # Win32 EnumDisplaySettingsW + QueryDisplayConfig
│   │   │   ├── ProcessWatcher.cs        # Running process monitor & window enumerator
│   │   │   ├── SessionOrchestrator.cs   # Crash-safe Idle / ActiveAuto / ActiveManual state machine
│   │   │   ├── ConfigStore.cs           # Atomic JSON config & recovery state in %AppData%\ConsoleModePro\
│   │   │   ├── StartupService.cs        # Windows HKCU Run startup registration
│   │   │   └── AppLogger.cs             # 7-day rotating diagnostic logger
│   │   └── UI/                          # Dark-mode WPF MainWindow, AddGameDialog, TrayManager, DarkTheme
│   └── ConsoleModePro.Tests/            # xUnit test suite (mocked hardware/injection interfaces)
└── .github/workflows/ci.yml             # Windows (MSVC + .NET 8) & Linux (C++ core tests) CI
```

---

## 4. Shared-Memory IPC Contract (`Local\ConsoleModePro_IPC_v1`)
The C# host owns the memory-mapped file (`ConsoleModeProIpcBlock`, 256 bytes, 8-byte aligned) and writes configuration updates with an incrementing `ConfigSequence` counter. The injected C++ hook polls `ConfigSequence` on every `Present` call (zero locks, single atomic read) and publishes telemetry back (`HookedPid`, `GraphicsApi`, `LastFrameTimeUs`, `AvgFpsX100`, `HeartbeatMs`).

---

## 5. Safety Guardrails
- **Protected Executable Blocklist:** `""`, `Global`, `ConsoleModePro.exe`, `ConsoleMode.exe`, `explorer.exe`, `dwm.exe`, `csrss.exe`, `lsass.exe` are permanently blocked from injection and frame pacing.
- **Crash-Safe Display Restoration:** `%AppData%\ConsoleModePro\recovery.json` is written atomically before any display refresh-rate switch and verified on startup.
- **Zero-Touch Tests:** All automated tests in `ConsoleModePro.Tests` mock `IDisplayService`, `INativeEngineService`, `IProcessWatcher`, `IVrrProvider`, and `IConfigStore`.
