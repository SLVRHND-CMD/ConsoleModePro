#include "consolemode/frame_pacer.h"

#include <chrono>
#include <thread>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <immintrin.h>
#define CM_CPU_PAUSE() _mm_pause()
#elif defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#define CM_CPU_PAUSE() _mm_pause()
#else
#define CM_CPU_PAUSE() std::this_thread::yield()
#endif

namespace consolemode {

namespace {
constexpr int64_t kNsPerSecond = 1'000'000'000LL;
constexpr int64_t kSpinMarginNs = 1'500'000LL; // 1.5 ms hybrid spin-wait margin
} // namespace

FramePacer::FramePacer()
    : clock_fn_(DefaultClockNs), sleep_fn_(DefaultSleepNs) {}

FramePacer::FramePacer(ClockFn clock_fn, SleepFn sleep_fn)
    : clock_fn_(std::move(clock_fn)), sleep_fn_(std::move(sleep_fn)) {}

int64_t FramePacer::ComputeTargetIntervalNs(uint32_t fps_num, uint32_t fps_den) {
    if (fps_num == 0 || fps_den == 0) {
        return 0;
    }

    // Use 64-bit integer arithmetic with rounding to nearest nanosecond.
    const uint64_t numerator = static_cast<uint64_t>(kNsPerSecond) * static_cast<uint64_t>(fps_den);
    const uint64_t interval = (numerator + (fps_num / 2u)) / static_cast<uint64_t>(fps_num);
    return static_cast<int64_t>(interval);
}

void FramePacer::Configure(uint32_t fps_num, uint32_t fps_den, ipc::PacingMode mode) {
    const int64_t new_interval = ComputeTargetIntervalNs(fps_num, fps_den);
    if (new_interval != target_interval_ns_ || mode != mode_) {
        target_interval_ns_ = new_interval;
        mode_ = mode;
        next_deadline_ns_ = 0;
    }
}

void FramePacer::Reset() {
    next_deadline_ns_ = 0;
    last_present_ns_ = 0;
    frame_count_ = 0;
    last_frametime_us_ = 0;
    frametime_window_ns_.fill(0);
    window_index_ = 0;
    window_count_ = 0;
}

void FramePacer::Pace() {
    int64_t now = clock_fn_();

    if (target_interval_ns_ > 0) {
        if (next_deadline_ns_ == 0) {
            next_deadline_ns_ = now + target_interval_ns_;
        } else {
            // If we fell behind by more than 1 full frame (e.g., loading screen or hitch),
            // re-anchor the deadline instead of bursting catch-up frames.
            if (now > next_deadline_ns_ + target_interval_ns_) {
                next_deadline_ns_ = now;
            }

            if (now < next_deadline_ns_) {
                if (mode_ != ipc::PacingMode::BusyWait) {
                    const int64_t remaining = next_deadline_ns_ - now;
                    if (remaining > kSpinMarginNs) {
                        sleep_fn_(remaining - kSpinMarginNs);
                        now = clock_fn_();
                    }
                }

                // Sub-millisecond spin-wait finish for flat frame pacing.
                while (now < next_deadline_ns_) {
                    CM_CPU_PAUSE();
                    now = clock_fn_();
                }
            }

            next_deadline_ns_ += target_interval_ns_;
        }
    } else {
        next_deadline_ns_ = 0;
    }

    if (last_present_ns_ != 0 && now >= last_present_ns_) {
        const int64_t delta_ns = now - last_present_ns_;
        last_frametime_us_ = static_cast<uint64_t>(delta_ns / 1000LL);
        frametime_window_ns_[window_index_] = delta_ns;
        window_index_ = (window_index_ + 1) % kWindowSize;
        if (window_count_ < kWindowSize) {
            ++window_count_;
        }
    }

    last_present_ns_ = now;
    ++frame_count_;
}

PacerTelemetry FramePacer::Telemetry() const {
    PacerTelemetry t{};
    t.frame_count = frame_count_;
    t.last_frametime_us = last_frametime_us_;

    if (window_count_ > 0) {
        int64_t total_ns = 0;
        for (size_t i = 0; i < window_count_; ++i) {
            total_ns += frametime_window_ns_[i];
        }
        if (total_ns > 0) {
            const double avg_fps =
                (static_cast<double>(window_count_) * static_cast<double>(kNsPerSecond)) /
                static_cast<double>(total_ns);
            t.avg_fps_x100 = static_cast<uint32_t>(avg_fps * 100.0 + 0.5);
        }
    }

    return t;
}

int64_t FramePacer::DefaultClockNs() {
    using Clock = std::chrono::steady_clock;
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               Clock::now().time_since_epoch())
        .count();
}

void FramePacer::DefaultSleepNs(int64_t ns) {
    if (ns > 0) {
        std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
    }
}

} // namespace consolemode
