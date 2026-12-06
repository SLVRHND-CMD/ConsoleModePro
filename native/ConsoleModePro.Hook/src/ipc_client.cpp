#include "ipc_client.h"

namespace consolemode {

IpcClient::~IpcClient() {
    Disconnect();
}

bool IpcClient::Connect() {
    if (block_ != nullptr) {
        return true;
    }

    current_pid_ = GetCurrentProcessId();
    mapping_handle_ = OpenFileMappingW(
        FILE_MAP_READ | FILE_MAP_WRITE,
        FALSE,
        ipc::kSharedMemoryName);
    if (mapping_handle_ == nullptr) {
        return false;
    }

    void* view = MapViewOfFile(
        mapping_handle_,
        FILE_MAP_READ | FILE_MAP_WRITE,
        0,
        0,
        sizeof(ipc::IpcBlock));
    if (view == nullptr) {
        CloseHandle(mapping_handle_);
        mapping_handle_ = nullptr;
        return false;
    }

    auto* candidate = static_cast<volatile ipc::IpcBlock*>(view);
    if (candidate->magic != ipc::kIpcMagic || candidate->version != ipc::kIpcVersion) {
        UnmapViewOfFile(view);
        CloseHandle(mapping_handle_);
        mapping_handle_ = nullptr;
        return false;
    }

    block_ = candidate;
    return true;
}

void IpcClient::Disconnect() {
    if (block_ != nullptr) {
        if (block_->hooked_pid == current_pid_) {
            block_->hooked_pid = 0;
            block_->graphics_api = static_cast<uint32_t>(ipc::GraphicsApi::Unknown);
            block_->avg_fps_x100 = 0;
            block_->last_frametime_us = 0;
            block_->active_flags = 0;
            block_->presented_fps_x100 = 0;
            block_->generated_frame_count = 0;
            block_->post_process_state_flags = 0;
        }
        UnmapViewOfFile(const_cast<ipc::IpcBlock*>(block_));
        block_ = nullptr;
    }

    if (mapping_handle_ != nullptr) {
        CloseHandle(mapping_handle_);
        mapping_handle_ = nullptr;
    }
}

HookConfigSnapshot IpcClient::ReadConfig() {
    HookConfigSnapshot snapshot{};
    if (block_ == nullptr && !Connect()) {
        return snapshot;
    }

    const uint32_t target_pid = block_->target_pid;
    snapshot.applies_to_this_process = (target_pid == 0 || target_pid == current_pid_);
    snapshot.config_sequence = block_->config_sequence;
    if (snapshot.applies_to_this_process) {
        snapshot.target_fps_num = block_->target_fps_num;
        snapshot.target_fps_den = block_->target_fps_den == 0 ? 1u : block_->target_fps_den;
        snapshot.pacing_mode = static_cast<ipc::PacingMode>(block_->pacing_mode);
        snapshot.flags = block_->flags;
        snapshot.sharpness_percent = block_->sharpness_percent > 100u ? 100u : block_->sharpness_percent;
    }
    return snapshot;
}

void IpcClient::WriteTelemetry(
    ipc::GraphicsApi api,
    uint64_t frame_count,
    uint64_t last_frametime_us,
    uint32_t avg_fps_x100,
    uint32_t active_flags,
    uint32_t presented_fps_x100,
    uint32_t generated_frame_count,
    uint32_t post_process_state_flags) {
    if (block_ == nullptr && !Connect()) {
        return;
    }

    block_->hooked_pid = current_pid_;
    block_->graphics_api = static_cast<uint32_t>(api);
    block_->frame_count = frame_count;
    block_->last_frametime_us = last_frametime_us;
    block_->avg_fps_x100 = avg_fps_x100;
    block_->active_flags = active_flags;
    block_->presented_fps_x100 = presented_fps_x100;
    block_->generated_frame_count = generated_frame_count;
    block_->post_process_state_flags = post_process_state_flags;
    block_->heartbeat_ms = GetTickCount64();
}

void IpcClient::WriteOverlayOverride(
    uint32_t seq,
    uint32_t fps_num,
    uint32_t fps_den,
    ipc::PacingMode mode,
    ipc::OverlayHudMode hud_mode,
    bool visible,
    uint32_t overlay_feature_flags) {
    if (block_ == nullptr && !Connect()) {
        return;
    }

    block_->overlay_target_fps_num = fps_num;
    block_->overlay_target_fps_den = fps_den == 0u ? 1u : fps_den;
    block_->overlay_pacing_mode = static_cast<uint32_t>(mode);
    block_->overlay_hud_mode = static_cast<uint32_t>(hud_mode);
    block_->overlay_visible = visible ? 1u : 0u;
    block_->overlay_feature_flags = overlay_feature_flags;
    block_->overlay_command_sequence = seq;
}

} // namespace consolemode
