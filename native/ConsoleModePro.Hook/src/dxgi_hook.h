#pragma once

namespace consolemode::dxgi_hook {

// Initializes MinHook and installs DX11/DX12 IDXGISwapChain Present/Present1/ResizeBuffers hooks.
bool Initialize();

// Cleanly removes all installed DXGI hooks and disconnects IPC.
void Shutdown();

} // namespace consolemode::dxgi_hook
