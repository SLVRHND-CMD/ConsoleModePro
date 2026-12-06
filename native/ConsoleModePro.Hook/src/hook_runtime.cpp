#include "hook_runtime.h"
#include "consolemode/present_arbiter.h"

#include <windows.h>
#include <MinHook.h>

#include <atomic>
#include <mutex>
#include <unordered_set>

namespace consolemode::hook_runtime {

namespace {

thread_local int t_present_depth = 0;

std::mutex g_init_mutex;
std::mutex g_hook_mutex;
std::mutex g_ipc_mutex;
std::mutex g_pacer_mutex;

std::unordered_set<void*> g_hooked_targets;
IpcClient g_ipc;
FramePacer g_pacer;
OverlayState g_overlay_state;
arbiter::PresentArbiter g_arbiter;
uint32_t g_last_config_seq = 0;

std::atomic<bool> g_initialized{false};
std::atomic<uint32_t> g_active_flags{0};
std::atomic<uint32_t> g_current_pacing_mode{static_cast<uint32_t>(ipc::PacingMode::HybridWait)};
std::atomic<bool> g_want_allow_tearing{false};
std::atomic<uint32_t> g_generated_frame_count{0};

void SyncConfigLocked(const HookConfigSnapshot& cfg) {
    if (cfg.config_sequence == g_last_config_seq) {
        return;
    }

    g_last_config_seq = cfg.config_sequence;
    if (cfg.applies_to_this_process) {
        g_pacer.Configure(cfg.target_fps_num, cfg.target_fps_den, cfg.pacing_mode);
        g_current_pacing_mode.store(static_cast<uint32_t>(cfg.pacing_mode), std::memory_order_relaxed);
        g_want_allow_tearing.store((cfg.flags & ipc::FlagAllowTearing) != 0u, std::memory_order_relaxed);

        const bool overlay_enabled = (cfg.flags & ipc::FlagEnableOverlay) != 0u;
        const bool fg_2x = (cfg.flags & ipc::FlagFrameGenX2) != 0u;
        const bool cas_enabled = (cfg.flags & ipc::FlagSpatialSharpen) != 0u;

        ipc::OverlayHudMode initial_hud = ipc::OverlayHudMode::Mini;
        if ((cfg.flags & ipc::FlagOverlayStartHidden) != 0u) {
            initial_hud = ipc::OverlayHudMode::Hidden;
        } else if ((cfg.flags & ipc::FlagOverlayGraphMode) != 0u) {
            initial_hud = ipc::OverlayHudMode::Graph;
        }

        g_overlay_state.SyncFromHostConfig(
            cfg.config_sequence,
            cfg.target_fps_num,
            cfg.target_fps_den,
            cfg.pacing_mode,
            overlay_enabled,
            initial_hud,
            fg_2x,
            cas_enabled,
            cfg.sharpness_percent);

        if (overlay_enabled) {
            g_active_flags.fetch_or(ipc::FlagEnableOverlay, std::memory_order_relaxed);
        } else {
            g_active_flags.fetch_and(~ipc::FlagEnableOverlay, std::memory_order_relaxed);
        }

        if (fg_2x) {
            g_active_flags.fetch_or(ipc::FlagFrameGenX2, std::memory_order_relaxed);
        } else {
            g_active_flags.fetch_and(~ipc::FlagFrameGenX2, std::memory_order_relaxed);
        }

        if (cas_enabled) {
            g_active_flags.fetch_or(ipc::FlagSpatialSharpen, std::memory_order_relaxed);
        } else {
            g_active_flags.fetch_and(~ipc::FlagSpatialSharpen, std::memory_order_relaxed);
        }
    } else {
        g_pacer.Configure(0, 1, ipc::PacingMode::HybridWait);
        g_current_pacing_mode.store(static_cast<uint32_t>(ipc::PacingMode::HybridWait), std::memory_order_relaxed);
        g_want_allow_tearing.store(false, std::memory_order_relaxed);
        g_overlay_state.SyncFromHostConfig(cfg.config_sequence, 0, 1, ipc::PacingMode::HybridWait, false);
        g_active_flags.fetch_and(
            ~(ipc::FlagEnableOverlay | ipc::FlagFrameGenX2 | ipc::FlagSpatialSharpen),
            std::memory_order_relaxed);
    }
}

} // namespace

ScopedPresentScope::ScopedPresentScope()
    : depth_before_(t_present_depth++) {
}

ScopedPresentScope::~ScopedPresentScope() {
    --t_present_depth;
}

bool Initialize() {
    std::lock_guard<std::mutex> init_lock(g_init_mutex);
    if (g_initialized.load(std::memory_order_acquire)) {
        return true;
    }

    {
        std::lock_guard<std::mutex> ipc_lock(g_ipc_mutex);
        g_ipc.Connect();
    }

    if (MH_Initialize() != MH_OK) {
        std::lock_guard<std::mutex> ipc_lock(g_ipc_mutex);
        g_ipc.Disconnect();
        return false;
    }

    {
        std::lock_guard<std::mutex> pacer_lock(g_pacer_mutex);
        g_pacer.Reset();
        g_overlay_state = OverlayState{};
        g_last_config_seq = 0;
    }

    g_arbiter.Reset();
    g_active_flags.store(0, std::memory_order_relaxed);
    g_current_pacing_mode.store(static_cast<uint32_t>(ipc::PacingMode::HybridWait), std::memory_order_relaxed);
    g_want_allow_tearing.store(false, std::memory_order_relaxed);
    g_generated_frame_count.store(0, std::memory_order_relaxed);

    g_initialized.store(true, std::memory_order_release);
    return true;
}

void DisableAllHooks() {
    if (!g_initialized.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard<std::mutex> hook_lock(g_hook_mutex);
    MH_DisableHook(MH_ALL_HOOKS);
}

void Shutdown() {
    std::lock_guard<std::mutex> init_lock(g_init_mutex);
    if (!g_initialized.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    {
        std::lock_guard<std::mutex> hook_lock(g_hook_mutex);
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        g_hooked_targets.clear();
    }

    {
        std::lock_guard<std::mutex> ipc_lock(g_ipc_mutex);
        g_ipc.Disconnect();
    }

    g_arbiter.Reset();
}

bool CreateAndEnableHook(void* target, void* detour, void** original) {
    if (target == nullptr || detour == nullptr || !g_initialized.load(std::memory_order_acquire)) {
        return false;
    }

    std::lock_guard<std::mutex> hook_lock(g_hook_mutex);
    if (!g_initialized.load(std::memory_order_acquire)) {
        return false;
    }

    if (g_hooked_targets.find(target) != g_hooked_targets.end()) {
        return false;
    }

    if (MH_CreateHook(target, detour, original) != MH_OK) {
        return false;
    }

    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        return false;
    }

    g_hooked_targets.insert(target);
    return true;
}

HookConfigSnapshot ReadConfigSnapshot() {
    std::lock_guard<std::mutex> ipc_lock(g_ipc_mutex);
    return g_ipc.ReadConfig();
}

void ResetPacer() {
    std::lock_guard<std::mutex> pacer_lock(g_pacer_mutex);
    g_pacer.Reset();
}

void AddActiveFlags(uint32_t mask) {
    if (mask != 0u) {
        g_active_flags.fetch_or(mask, std::memory_order_relaxed);
    }
}

void ClearActiveFlags(uint32_t mask) {
    if (mask != 0u) {
        g_active_flags.fetch_and(~mask, std::memory_order_relaxed);
    }
}

uint32_t ActiveFlags() {
    return g_active_flags.load(std::memory_order_relaxed);
}

ipc::PacingMode CurrentPacingMode() {
    return static_cast<ipc::PacingMode>(g_current_pacing_mode.load(std::memory_order_relaxed));
}

bool WantAllowTearing() {
    return g_want_allow_tearing.load(std::memory_order_relaxed);
}

void PrecisionWaitNs(int64_t wait_ns) {
    if (wait_ns <= 0) {
        return;
    }

    LARGE_INTEGER freq{};
    LARGE_INTEGER start{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    if (freq.QuadPart <= 0) {
        Sleep(static_cast<DWORD>(wait_ns / 1'000'000));
        return;
    }

    const int64_t start_ns = (start.QuadPart * 1'000'000'000LL) / freq.QuadPart;
    const int64_t deadline_ns = start_ns + wait_ns;

    for (;;) {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const int64_t now_ns = (now.QuadPart * 1'000'000'000LL) / freq.QuadPart;
        const int64_t remaining = deadline_ns - now_ns;
        if (remaining <= 0) {
            break;
        }
        if (remaining > 2'000'000) {
            Sleep(1);
        } else {
            YieldProcessor();
        }
    }
}

PresentBoundaryState BeginPresentBoundary(ipc::GraphicsApi api, int depth_before) {
    PresentBoundaryState out{};
    if (!g_initialized.load(std::memory_order_acquire)) {
        return out;
    }

    if (!g_arbiter.ShouldProcessPresent(api, GetTickCount64(), depth_before)) {
        return out;
    }

    std::lock_guard<std::mutex> pacer_lock(g_pacer_mutex);

    HookConfigSnapshot cfg{};
    {
        std::lock_guard<std::mutex> ipc_lock(g_ipc_mutex);
        cfg = g_ipc.ReadConfig();
    }

    SyncConfigLocked(cfg);
    g_pacer.Pace();

    out.should_process = true;
    out.telemetry = g_pacer.Telemetry();
    out.target_interval_ns = g_pacer.TargetIntervalNs();
    if (out.telemetry.last_frametime_us > 0) {
        g_overlay_state.PushFrameTimeMs(static_cast<float>(out.telemetry.last_frametime_us) / 1000.0f);
    }

    out.fg_x2_enabled = g_overlay_state.FrameGen2xEnabled();
    out.cas_enabled = g_overlay_state.SpatialSharpenEnabled();
    out.sharpness_percent = g_overlay_state.SharpnessPercent();
    return out;
}

void DrawOverlayStep(
    const PacerTelemetry& telemetry,
    OverlayRenderCallback overlay_cb,
    void* overlay_user_data,
    bool allow_config_write) {
    if (overlay_cb == nullptr || !g_initialized.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard<std::mutex> pacer_lock(g_pacer_mutex);
    if (!g_overlay_state.IsOverlayEnabled()) {
        return;
    }

    const uint32_t flags_snapshot = g_active_flags.load(std::memory_order_relaxed);
    bool config_changed = false;
    overlay_cb(telemetry, flags_snapshot, g_overlay_state, config_changed, overlay_user_data);

    if (allow_config_write && config_changed) {
        g_pacer.Configure(
            g_overlay_state.TargetFpsNum(),
            g_overlay_state.TargetFpsDen(),
            g_overlay_state.PacingMode());
        g_current_pacing_mode.store(
            static_cast<uint32_t>(g_overlay_state.PacingMode()),
            std::memory_order_relaxed);

        if (g_overlay_state.FrameGen2xEnabled()) {
            g_active_flags.fetch_or(ipc::FlagFrameGenX2, std::memory_order_relaxed);
        } else {
            g_active_flags.fetch_and(~ipc::FlagFrameGenX2, std::memory_order_relaxed);
        }
        if (g_overlay_state.SpatialSharpenEnabled()) {
            g_active_flags.fetch_or(ipc::FlagSpatialSharpen, std::memory_order_relaxed);
        } else {
            g_active_flags.fetch_and(~ipc::FlagSpatialSharpen, std::memory_order_relaxed);
        }

        std::lock_guard<std::mutex> ipc_lock(g_ipc_mutex);
        g_ipc.WriteOverlayOverride(
            g_overlay_state.OverlayCommandSeq(),
            g_overlay_state.TargetFpsNum(),
            g_overlay_state.TargetFpsDen(),
            g_overlay_state.PacingMode(),
            g_overlay_state.HudMode(),
            g_overlay_state.IsMenuOpen(),
            g_overlay_state.OverlayFeatureFlags());
    }
}

void FinishPresentBoundary(
    ipc::GraphicsApi api,
    const PacerTelemetry& telemetry,
    uint32_t presented_fps_x100,
    uint32_t generated_frame_delta,
    uint32_t post_process_state_flags) {
    if (!g_initialized.load(std::memory_order_acquire)) {
        return;
    }

    const uint32_t total_gen = generated_frame_delta > 0u
        ? g_generated_frame_count.fetch_add(generated_frame_delta, std::memory_order_relaxed) + generated_frame_delta
        : g_generated_frame_count.load(std::memory_order_relaxed);

    if (telemetry.frame_count == 1 || (telemetry.frame_count % 8) == 0) {
        const uint32_t flags_snapshot = g_active_flags.load(std::memory_order_relaxed);
        std::lock_guard<std::mutex> ipc_lock(g_ipc_mutex);
        g_ipc.WriteTelemetry(
            api,
            telemetry.frame_count,
            telemetry.last_frametime_us,
            telemetry.avg_fps_x100,
            flags_snapshot,
            presented_fps_x100,
            total_gen,
            post_process_state_flags);
    }
}

bool ProcessPresentBoundary(
    ipc::GraphicsApi api,
    int depth_before,
    OverlayRenderCallback overlay_cb,
    void* overlay_user_data) {
    PresentBoundaryState boundary = BeginPresentBoundary(api, depth_before);
    if (!boundary.should_process) {
        return false;
    }

    boundary.telemetry.presented_fps_x100 = boundary.telemetry.avg_fps_x100;
    boundary.telemetry.post_process_state_flags = ipc::PostProcessNone;

    DrawOverlayStep(boundary.telemetry, overlay_cb, overlay_user_data, true);
    FinishPresentBoundary(api, boundary.telemetry, boundary.telemetry.avg_fps_x100, 0u, ipc::PostProcessNone);
    return true;
}

} // namespace consolemode::hook_runtime
