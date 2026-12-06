#include "consolemode/frame_pacer.h"
#include "consolemode/ipc_protocol.h"
#include "consolemode/swapchain_policy.h"

#include <cmath>
#include <cstdint>
#include <iostream>

namespace {

int g_failures = 0;

void Expect(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++g_failures;
    }
}

void TestRationalIntervals() {
    using consolemode::FramePacer;

    // 60 FPS = 16,666,667 ns
    Expect(FramePacer::ComputeTargetIntervalNs(60, 1) == 16'666'667LL, "60 FPS interval");
    // 40 FPS = 25,000,000 ns
    Expect(FramePacer::ComputeTargetIntervalNs(40, 1) == 25'000'000LL, "40 FPS interval");
    // 30 FPS = 33,333,333 ns
    Expect(FramePacer::ComputeTargetIntervalNs(30, 1) == 33'333'333LL, "30 FPS interval");
    // NTSC 39.96 FPS (3996/100) = 25,025,025 ns
    Expect(FramePacer::ComputeTargetIntervalNs(3996, 100) == 25'025'025LL, "39.96 NTSC interval");
    // NTSC 59.94 FPS (5994/100) = 16,683,350 ns
    Expect(FramePacer::ComputeTargetIntervalNs(5994, 100) == 16'683'350LL, "59.94 NTSC interval");
    // Uncapped
    Expect(FramePacer::ComputeTargetIntervalNs(0, 1) == 0, "Uncapped interval");
}

void TestHybridPacingAndTelemetry() {
    int64_t fake_now = 1'000'000'000LL;
    int64_t slept_total = 0;

    consolemode::FramePacer pacer(
        [&]() {
            // Advance slightly during spin-wait checks so the loop terminates deterministically.
            fake_now += 100'000LL;
            return fake_now;
        },
        [&](int64_t ns) {
            slept_total += ns;
            fake_now += ns;
        });

    pacer.Configure(40, 1, consolemode::ipc::PacingMode::HybridWait);

    // First frame sets anchor deadline
    pacer.Pace();
    // Simulate fast 5ms GPU frame, then pace 4 frames at 40 FPS (25ms)
    for (int i = 0; i < 4; ++i) {
        fake_now += 5'000'000LL;
        pacer.Pace();
    }

    const auto telemetry = pacer.Telemetry();
    Expect(slept_total > 0, "HybridWait invoked sleep");
    Expect(telemetry.frame_count == 5, "Frame count tracked");
    Expect(telemetry.avg_fps_x100 >= 3900 && telemetry.avg_fps_x100 <= 4100,
           "Average FPS near 40.00");
}

void TestHitchRecovery() {
    int64_t fake_now = 1'000'000'000LL;
    int64_t sleep_calls = 0;

    consolemode::FramePacer pacer(
        [&]() { return fake_now; },
        [&](int64_t ns) {
            ++sleep_calls;
            fake_now += ns;
        });

    pacer.Configure(60, 1, consolemode::ipc::PacingMode::HybridWait);
    pacer.Pace(); // Anchor

    // Simulate a 200ms loading-screen hitch
    fake_now += 200'000'000LL;
    pacer.Pace();
    Expect(sleep_calls == 0, "No sleep during hitch");

    // Next frame after hitch (5ms render) should pace normally instead of bursting
    fake_now += 5'000'000LL;
    int64_t before = fake_now;
    // Allow spin loop to advance cleanly
    consolemode::FramePacer pacer2(
        [&]() {
            fake_now += 500'000LL;
            return fake_now;
        },
        [&](int64_t ns) { fake_now += ns; });
    pacer2.Configure(60, 1, consolemode::ipc::PacingMode::HybridWait);
    pacer2.Pace();
    fake_now += 200'000'000LL;
    pacer2.Pace();
    before = fake_now;
    fake_now += 5'000'000LL;
    pacer2.Pace();
    Expect(fake_now - before >= 16'000'000LL, "Resumes normal 60 FPS pacing right after hitch");
}

void TestSwapChainPolicy() {
    using namespace consolemode::policy;

    // 1. DX11 windowed non-MSAA compatible format gets Flip Model + 2 buffers + Tearing + Waitable
    SwapChainUpgradeRequest req{};
    req.is_dx11 = true;
    req.windowed = true;
    req.sample_count = 1;
    req.buffer_count = 1;
    req.is_srgb_format = false;
    req.is_flip_compatible_format = true;
    req.current_swap_effect_is_flip = false;
    req.current_flags = 0;
    req.tearing_supported = true;
    req.want_flip_model = true;
    req.want_allow_tearing = true;
    req.want_waitable_object = true;

    auto dec = EvaluateSwapChainUpgrade(req);
    Expect(dec.should_upgrade, "DX11 eligible swapchain upgrades");
    Expect(dec.use_flip_discard, "Uses FLIP_DISCARD");
    Expect(dec.target_buffer_count == 2u, "Clamps buffer count 1 -> 2");
    Expect(dec.add_allow_tearing, "Enables allow tearing");
    Expect(dec.add_waitable_object, "Enables waitable object");
    Expect((dec.injected_flags_mask & kDxgiFlagAllowTearing) != 0u, "Injects ALLOW_TEARING mask");
    Expect((dec.injected_flags_mask & kDxgiFlagFrameLatencyWaitableObject) != 0u, "Injects WAITABLE_OBJECT mask");

    // 2. MSAA rejected
    auto msaa_req = req;
    msaa_req.sample_count = 4;
    Expect(!EvaluateSwapChainUpgrade(msaa_req).should_upgrade, "Rejects MSAA swapchain");

    // 3. sRGB rejected
    auto srgb_req = req;
    srgb_req.is_srgb_format = true;
    Expect(!EvaluateSwapChainUpgrade(srgb_req).should_upgrade, "Rejects sRGB swapchain");

    // 4. DX12 skipped (already flip model)
    auto dx12_req = req;
    dx12_req.is_dx11 = false;
    Expect(!EvaluateSwapChainUpgrade(dx12_req).should_upgrade, "Skips non-DX11 swapchain");

    // 5. Existing flags aren't marked as newly injected
    auto existing_flags_req = req;
    existing_flags_req.current_swap_effect_is_flip = true;
    existing_flags_req.buffer_count = 3;
    existing_flags_req.current_flags = kDxgiFlagAllowTearing | kDxgiFlagFrameLatencyWaitableObject;
    auto existing_dec = EvaluateSwapChainUpgrade(existing_flags_req);
    Expect(!existing_dec.should_upgrade, "No redundant upgrade when already configured");
    Expect(existing_dec.injected_flags_mask == 0u, "No newly injected flags when already present");

    // 6. ResizeBuffers preserves injected flags
    Expect(ComputeResizeBuffersFlags(0x2u, kDxgiFlagAllowTearing | kDxgiFlagFrameLatencyWaitableObject) ==
               (0x2u | kDxgiFlagAllowTearing | kDxgiFlagFrameLatencyWaitableObject),
           "ComputeResizeBuffersFlags preserves injected flags");

    // 7. Present tearing injection edge cases
    Expect(ShouldInjectPresentTearing(0, 0, true, false, true), "Injects tearing on windowed sync=0");
    Expect(!ShouldInjectPresentTearing(1, 0, true, false, true), "No tearing when sync=1");
    Expect(!ShouldInjectPresentTearing(0, 0, true, true, true), "No tearing in exclusive fullscreen");
    Expect(!ShouldInjectPresentTearing(0, kDxgiPresentTest, true, false, true), "No tearing on DXGI_PRESENT_TEST");
    Expect(!ShouldInjectPresentTearing(0, kDxgiPresentAllowTearing, true, false, true), "No redundant tearing flag");
    Expect(!ShouldInjectPresentTearing(0, 0, false, false, true), "No tearing if swapchain lacks flag");
}

} // namespace

int main() {
    TestRationalIntervals();
    TestHybridPacingAndTelemetry();
    TestHitchRecovery();
    TestSwapChainPolicy();

    if (g_failures == 0) {
        std::cout << "All ConsoleModePro C++ native tests passed!\n";
        return 0;
    }
    return 1;
}
