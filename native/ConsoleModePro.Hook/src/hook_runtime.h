#pragma once

#include "ipc_client.h"
#include "consolemode/frame_pacer.h"
#include "consolemode/ipc_protocol.h"
#include "consolemode/overlay_state.h"

#include <cstdint>

namespace consolemode::hook_runtime {

using OverlayRenderCallback = void (*)(
    const PacerTelemetry& telemetry,
    uint32_t active_flags,
    OverlayState& state,
    bool& out_config_changed,
    void* user_data);

struct ScopedPresentScope {
    ScopedPresentScope();
    ~ScopedPresentScope();

    ScopedPresentScope(const ScopedPresentScope&) = delete;
    ScopedPresentScope& operator=(const ScopedPresentScope&) = delete;

    int DepthBefore() const { return depth_before_; }

private:
    int depth_before_;
};

bool Initialize();
void DisableAllHooks();
void Shutdown();

bool CreateAndEnableHook(void* target, void* detour, void** original);

HookConfigSnapshot ReadConfigSnapshot();
void ResetPacer();

void AddActiveFlags(uint32_t mask);
void ClearActiveFlags(uint32_t mask);
uint32_t ActiveFlags();

ipc::PacingMode CurrentPacingMode();
bool WantAllowTearing();

struct PresentBoundaryState {
    bool should_process = false;
    PacerTelemetry telemetry{};
    int64_t target_interval_ns = 0;
    bool fg_x2_enabled = false;
    bool cas_enabled = false;
    uint32_t sharpness_percent = 50;
};

PresentBoundaryState BeginPresentBoundary(ipc::GraphicsApi api, int depth_before);

void DrawOverlayStep(
    const PacerTelemetry& telemetry,
    OverlayRenderCallback overlay_cb,
    void* overlay_user_data,
    bool allow_config_write = true);

void FinishPresentBoundary(
    ipc::GraphicsApi api,
    const PacerTelemetry& telemetry,
    uint32_t presented_fps_x100,
    uint32_t generated_frame_delta,
    uint32_t post_process_state_flags);

void PrecisionWaitNs(int64_t wait_ns);

bool ProcessPresentBoundary(
    ipc::GraphicsApi api,
    int depth_before,
    OverlayRenderCallback overlay_cb,
    void* overlay_user_data);

} // namespace consolemode::hook_runtime
