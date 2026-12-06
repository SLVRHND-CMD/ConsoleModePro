#pragma once

#include "consolemode/ipc_protocol.h"

#include <cstdint>

namespace consolemode::policy {

enum class BackbufferFormatClass {
    Unsupported = 0,
    Rgba8Unorm,
    Rgba8Srgb,
    Bgra8Unorm,
    Bgra8Srgb,
    Rgb10A2Unorm,
    Rgba16Float,
};

BackbufferFormatClass ClassifyDxgiFormat(uint32_t dxgi_format);

bool IsBackbufferEligibleForPostProcess(
    uint32_t dxgi_format,
    uint32_t width,
    uint32_t height,
    uint32_t sample_count);

uint32_t ClampSharpnessPercent(uint32_t raw);

bool ShouldRunFrameGen2x(
    ipc::GraphicsApi api,
    uint32_t flags,
    bool is_present_test,
    int depth_before);

bool ShouldRunSpatialSharpen(
    ipc::GraphicsApi api,
    uint32_t flags,
    uint32_t sharpness_percent,
    bool is_present_test,
    int depth_before);

int64_t ComputeMidFrameWaitNs(
    int64_t target_interval_ns,
    int64_t measured_real_interval_ns,
    int64_t last_game_work_ns);

uint32_t ComputePresentedFpsX100(uint32_t real_avg_fps_x100, bool fg_x2_active);

} // namespace consolemode::policy
