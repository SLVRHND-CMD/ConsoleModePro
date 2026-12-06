#include "consolemode/frame_gen_policy.h"

#include <algorithm>

namespace consolemode::policy {

namespace {

constexpr uint32_t kDxgiFormatR16G16B16A16Float = 10u;
constexpr uint32_t kDxgiFormatR10G10B10A2Unorm = 24u;
constexpr uint32_t kDxgiFormatR8G8B8A8Unorm = 28u;
constexpr uint32_t kDxgiFormatR8G8B8A8UnormSrgb = 29u;
constexpr uint32_t kDxgiFormatB8G8R8A8Unorm = 87u;
constexpr uint32_t kDxgiFormatB8G8R8A8UnormSrgb = 91u;

constexpr int64_t kMinIntervalNs = 4'000'000;   // 250 FPS ceiling
constexpr int64_t kMaxIntervalNs = 100'000'000; // 10 FPS floor
constexpr int64_t kMinWaitNs = 2'000'000;       // 2 ms minimum midpoint wait
constexpr int64_t kMaxWaitNs = 25'000'000;      // 25 ms maximum midpoint wait (30->60 = 16.67 ms)

bool IsDx11OrDx12(ipc::GraphicsApi api) {
    return api == ipc::GraphicsApi::DirectX11 || api == ipc::GraphicsApi::DirectX12;
}

} // namespace

BackbufferFormatClass ClassifyDxgiFormat(uint32_t dxgi_format) {
    switch (dxgi_format) {
        case kDxgiFormatR8G8B8A8Unorm:
            return BackbufferFormatClass::Rgba8Unorm;
        case kDxgiFormatR8G8B8A8UnormSrgb:
            return BackbufferFormatClass::Rgba8Srgb;
        case kDxgiFormatB8G8R8A8Unorm:
            return BackbufferFormatClass::Bgra8Unorm;
        case kDxgiFormatB8G8R8A8UnormSrgb:
            return BackbufferFormatClass::Bgra8Srgb;
        case kDxgiFormatR10G10B10A2Unorm:
            return BackbufferFormatClass::Rgb10A2Unorm;
        case kDxgiFormatR16G16B16A16Float:
            return BackbufferFormatClass::Rgba16Float;
        default:
            return BackbufferFormatClass::Unsupported;
    }
}

bool IsBackbufferEligibleForPostProcess(
    uint32_t dxgi_format,
    uint32_t width,
    uint32_t height,
    uint32_t sample_count) {
    return sample_count == 1u &&
           width >= 64u &&
           height >= 64u &&
           ClassifyDxgiFormat(dxgi_format) != BackbufferFormatClass::Unsupported;
}

uint32_t ClampSharpnessPercent(uint32_t raw) {
    return std::min(raw, 100u);
}

bool ShouldRunFrameGen2x(
    ipc::GraphicsApi api,
    uint32_t flags,
    bool is_present_test,
    int depth_before) {
    return IsDx11OrDx12(api) &&
           (flags & ipc::FlagFrameGenX2) != 0u &&
           !is_present_test &&
           depth_before == 0;
}

bool ShouldRunSpatialSharpen(
    ipc::GraphicsApi api,
    uint32_t flags,
    uint32_t sharpness_percent,
    bool is_present_test,
    int depth_before) {
    return IsDx11OrDx12(api) &&
           (flags & ipc::FlagSpatialSharpen) != 0u &&
           ClampSharpnessPercent(sharpness_percent) > 0u &&
           !is_present_test &&
           depth_before == 0;
}

int64_t ComputeMidFrameWaitNs(
    int64_t target_interval_ns,
    int64_t measured_real_interval_ns,
    int64_t last_game_work_ns) {
    int64_t raw_interval = target_interval_ns > 0 ? target_interval_ns : measured_real_interval_ns;
    if (raw_interval <= 0) {
        return 8'333'333; // Default ~120 Hz midpoint (~8.33 ms)
    }

    const int64_t base_interval = std::clamp(raw_interval, kMinIntervalNs, kMaxIntervalNs);
    int64_t wait_ns = base_interval / 2;

    if (target_interval_ns > 0 && last_game_work_ns > 0) {
        const int64_t headroom = target_interval_ns - ((last_game_work_ns * 9) / 10);
        const int64_t guarded_wait = std::max<int64_t>(kMinWaitNs, headroom);
        wait_ns = std::min(wait_ns, guarded_wait);
    }

    return std::clamp(wait_ns, kMinWaitNs, kMaxWaitNs);
}

uint32_t ComputePresentedFpsX100(uint32_t real_avg_fps_x100, bool fg_x2_active) {
    if (!fg_x2_active) {
        return real_avg_fps_x100;
    }
    const uint64_t doubled = static_cast<uint64_t>(real_avg_fps_x100) * 2ull;
    return static_cast<uint32_t>(std::min<uint64_t>(doubled, 100000ull));
}

} // namespace consolemode::policy
