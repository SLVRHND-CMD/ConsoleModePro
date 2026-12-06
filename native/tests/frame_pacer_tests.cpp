#include "consolemode/frame_pacer.h"
#include "consolemode/ipc_protocol.h"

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

} // namespace

int main() {
    TestRationalIntervals();
    TestHybridPacingAndTelemetry();
    TestHitchRecovery();

    if (g_failures == 0) {
        std::cout << "All ConsoleModePro C++ frame_pacer_tests passed!\n";
        return 0;
    }
    return 1;
}
