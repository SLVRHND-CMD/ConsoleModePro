#pragma once

#include "consolemode/ipc_protocol.h"

#include <d3d12.h>
#include <dxgi1_4.h>

#include <cstdint>

namespace consolemode::swapchain_processor {

enum class MidFrameResult {
    Unsupported = 0,
    Priming = 1,
    Generated = 2,
};

void RegisterD3D12CommandQueue(ID3D12Device* device, ID3D12CommandQueue* queue);
void OnBeforeResizeBuffers(IDXGISwapChain* swap_chain);
void InvalidateHistory();
void Shutdown();

bool ApplyCasOnly(
    IDXGISwapChain* swap_chain,
    ipc::GraphicsApi api,
    uint32_t sharpness_percent);

MidFrameResult PrepareFrameGenMidFrame(
    IDXGISwapChain* swap_chain,
    ipc::GraphicsApi api,
    bool cas_enabled,
    uint32_t sharpness_percent);

bool PresentFrameGenRealFrame(
    IDXGISwapChain* swap_chain,
    ipc::GraphicsApi api,
    bool cas_enabled,
    uint32_t sharpness_percent);

} // namespace consolemode::swapchain_processor
