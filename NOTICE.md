# Third-Party Notices & Attribution

`ConsoleMode Pro` is licensed under the MIT License.

---

## Community FSR 4 & Upscaler Ecosystem (Supported, Not Bundled)

In **Milestone 3A**, `ConsoleMode Pro` includes an optional **FSR 4 & Upscaler Boost** file manager that helps users safely deploy, back up (`.cmpro.orig`), and one-click restore **user-supplied** upscaler files inside single-player game directories—especially helpful for AMD RDNA 2 GPUs such as the **Radeon RX 6600**.

Because the upstream projects below use copyleft or vendor-shader licenses that cannot be relicensed under MIT, **ConsoleMode Pro never bundles or redistributes their binaries**. Users can either use the in-app one-click downloader (which fetches directly from upstream GitHub releases with SHA-256 verification) or point ConsoleMode Pro to their own local folders:

- **OptiScaler** (`https://github.com/optiscaler/OptiScaler`) & **OptiScaler-BC250** (`https://github.com/tuncer-scout24/OptiScaler-BC250`)  
  Licensed under **GNU GPL-3.0**. Provides the universal `dxgi.dll` upscaler bridge so FSR 3.1 / XeSS / DLSS inputs can route to FSR 4.

- **FSR 4 Shader Performance Overrides** (`https://github.com/zgauthier2000/fsr4-shader-performance-overrides`)  
  Licensed under **GNU GPL-2.0+** (modified AMD FidelityFX shaders). Provides optimized `r2` (`exact` / `lossy`) and `4.1.2l` (`exact` / `lossy`) `amd_fidelityfx_upscaler_dx12.dll` shader overrides for RDNA 2 / RX 6000 GPUs (alongside read-only Windows `System32\amdxcffx64.dll` driver detection).

- **Rayekkk/FSR4Injector** (`https://github.com/Rayekkk/FSR4Injector`)  
  Inspiration for safe per-game FSR 4 DLL deployment, clean variant organization, and safe game-folder rollback patterns.

---

## Bundled / Native MIT-Compatible Dependencies

- **Dear ImGui** — MIT License (in-game Quick Access overlay menu & FPS telemetry bar in `ConsoleModePro.Hook.x64.dll`).
- **MinHook** — BSD 2-Clause License (x64 API detours for DX11 / DX12 / Vulkan / OpenGL present hooks).
