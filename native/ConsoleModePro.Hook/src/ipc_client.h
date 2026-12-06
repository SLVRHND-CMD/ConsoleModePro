#pragma once

#include "consolemode/ipc_protocol.h"

#include <windows.h>

namespace consolemode {

struct HookConfigSnapshot {
    uint32_t config_sequence = 0;
    uint32_t target_fps_num = 0;
    uint32_t target_fps_den = 1;
    ipc::PacingMode pacing_mode = ipc::PacingMode::HybridWait;
    uint32_t flags = ipc::FlagNone;
    uint32_t sharpness_percent = 50;
    bool applies_to_this_process = false;
};

class IpcClient {
public:
    IpcClient() = default;
    ~IpcClient();

    IpcClient(const IpcClient&) = delete;
    IpcClient& operator=(const IpcClient&) = delete;

    bool Connect();
    void Disconnect();
    bool IsConnected() const { return block_ != nullptr; }

    HookConfigSnapshot ReadConfig();
    void WriteTelemetry(
        ipc::GraphicsApi api,
        uint64_t frame_count,
        uint64_t last_frametime_us,
        uint32_t avg_fps_x100,
        uint32_t active_flags,
        uint32_t presented_fps_x100 = 0,
        uint32_t generated_frame_count = 0,
        uint32_t post_process_state_flags = 0);
    void WriteOverlayOverride(
        uint32_t seq,
        uint32_t fps_num,
        uint32_t fps_den,
        ipc::PacingMode mode,
        ipc::OverlayHudMode hud_mode,
        bool visible,
        uint32_t overlay_feature_flags = 0);

private:
    HANDLE mapping_handle_ = nullptr;
    volatile ipc::IpcBlock* block_ = nullptr;
    uint32_t current_pid_ = 0;
};

} // namespace consolemode
