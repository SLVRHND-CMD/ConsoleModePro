#pragma once

#include <d3d12.h>
#include <dxgi.h>

namespace consolemode::dxgi_hook {

// Initializes MinHook and installs DX11/DX12 IDXGISwapChain Present/Present1/ResizeBuffers hooks.
bool Initialize();

// Cleanly removes all installed DXGI hooks and disconnects IPC.
void Shutdown();

// RAII guard preventing HookedExecuteCommandLists from observing internal ConsoleMode Pro submits.
struct ScopedInternalDx12ExecuteGuard {
    ScopedInternalDx12ExecuteGuard();
    ~ScopedInternalDx12ExecuteGuard();

    ScopedInternalDx12ExecuteGuard(const ScopedInternalDx12ExecuteGuard&) = delete;
    ScopedInternalDx12ExecuteGuard& operator=(const ScopedInternalDx12ExecuteGuard&) = delete;

private:
    bool active_ = false;
};

// Resolves the authoritative DX12 presentation queue (or present-thread fallback) for a swapchain/device.
ID3D12CommandQueue* ResolveD3D12CommandQueue(IDXGISwapChain* swap_chain, ID3D12Device* device);

} // namespace consolemode::dxgi_hook
