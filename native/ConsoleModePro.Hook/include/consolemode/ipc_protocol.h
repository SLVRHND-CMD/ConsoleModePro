#pragma once

#include <cstddef>
#include <cstdint>

namespace consolemode::ipc {

inline constexpr uint32_t kIpcMagic = 0x434D5031u; // "CMP1"
inline constexpr uint32_t kIpcVersion = 1u;
inline constexpr const wchar_t* kSharedMemoryName = L"Local\\ConsoleModePro_IPC_v1";

enum class PacingMode : uint32_t {
    HybridWait = 0,
    WaitableSwapChain = 1,
    BusyWait = 2,
};

enum class OverlayHudMode : uint32_t {
    Mini = 0,
    Graph = 1,
    Hidden = 2,
};

enum class GraphicsApi : uint32_t {
    Unknown = 0,
    DirectX11 = 1,
    DirectX12 = 2,
    Vulkan = 3,
    OpenGL = 4,
};

enum FeatureFlags : uint32_t {
    FlagNone = 0,
    FlagForceFlipModel = 1u << 0,
    FlagAllowTearing = 1u << 1,
    FlagEnableOverlay = 1u << 2,
    FlagFrameGenX2 = 1u << 3,
    FlagFrameGenX3 = 1u << 4,
    FlagOverlayStartHidden = 1u << 5,
    FlagOverlayGraphMode = 1u << 6,
    FlagSpatialSharpen = 1u << 7,
};

enum PostProcessStateFlags : uint32_t {
    PostProcessNone = 0,
    PostProcessFg2xActive = 1u << 0,
    PostProcessCasActive = 1u << 1,
    PostProcessUnsupported = 1u << 2,
};

#pragma pack(push, 8)
struct IpcBlock {
    // Host-written configuration (bytes 0..31)
    uint32_t magic;
    uint32_t version;
    uint32_t config_sequence;
    uint32_t target_pid;
    uint32_t target_fps_num;
    uint32_t target_fps_den;
    uint32_t pacing_mode;
    uint32_t flags;

    // Hook-written live telemetry (bytes 32..71)
    uint32_t hooked_pid;
    uint32_t graphics_api;
    uint64_t frame_count;
    uint64_t last_frametime_us;
    uint32_t avg_fps_x100;
    uint32_t active_flags;
    uint64_t heartbeat_ms;

    // Overlay -> Host live override commands (bytes 72..95)
    uint32_t overlay_command_sequence;
    uint32_t overlay_target_fps_num;
    uint32_t overlay_target_fps_den;
    uint32_t overlay_pacing_mode;
    uint32_t overlay_hud_mode;
    uint32_t overlay_visible;

    // Milestone 3B: Spatial sharpening & 2x Frame Generation telemetry (bytes 96..115)
    uint32_t sharpness_percent;
    uint32_t presented_fps_x100;
    uint32_t generated_frame_count;
    uint32_t post_process_state_flags;
    uint32_t overlay_feature_flags;

    // Reserved for future milestones
    uint8_t reserved[140];
};
#pragma pack(pop)

static_assert(sizeof(IpcBlock) == 256, "IpcBlock must be exactly 256 bytes");
static_assert(offsetof(IpcBlock, magic) == 0);
static_assert(offsetof(IpcBlock, config_sequence) == 8);
static_assert(offsetof(IpcBlock, target_fps_num) == 16);
static_assert(offsetof(IpcBlock, hooked_pid) == 32);
static_assert(offsetof(IpcBlock, frame_count) == 40);
static_assert(offsetof(IpcBlock, last_frametime_us) == 48);
static_assert(offsetof(IpcBlock, avg_fps_x100) == 56);
static_assert(offsetof(IpcBlock, heartbeat_ms) == 64);
static_assert(offsetof(IpcBlock, overlay_command_sequence) == 72);
static_assert(offsetof(IpcBlock, overlay_target_fps_num) == 76);
static_assert(offsetof(IpcBlock, overlay_target_fps_den) == 80);
static_assert(offsetof(IpcBlock, overlay_pacing_mode) == 84);
static_assert(offsetof(IpcBlock, overlay_hud_mode) == 88);
static_assert(offsetof(IpcBlock, overlay_visible) == 92);
static_assert(offsetof(IpcBlock, sharpness_percent) == 96);
static_assert(offsetof(IpcBlock, presented_fps_x100) == 100);
static_assert(offsetof(IpcBlock, generated_frame_count) == 104);
static_assert(offsetof(IpcBlock, post_process_state_flags) == 108);
static_assert(offsetof(IpcBlock, overlay_feature_flags) == 112);

} // namespace consolemode::ipc
