#pragma once

#include "consolemode/frame_pacer.h"
#include "consolemode/ipc_protocol.h"
#include "consolemode/overlay_state.h"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>

namespace consolemode::overlay {

void RegisterD3D12CommandQueue(ID3D12Device* device, ID3D12CommandQueue* queue);
void OnBeforeResizeBuffers(IDXGISwapChain* swap_chain);
void RenderFrame(
    IDXGISwapChain* swap_chain,
    ipc::GraphicsApi api,
    const PacerTelemetry& telemetry,
    uint32_t active_flags,
    OverlayState& state,
    bool& out_config_changed);
void Shutdown();

} // namespace consolemode::overlay
