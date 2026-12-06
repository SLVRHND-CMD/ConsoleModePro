using ConsoleModePro.Models;
using ConsoleModePro.Services;
using ConsoleModePro.Services.Interfaces;
using Xunit;

namespace ConsoleModePro.Tests;

public sealed class SessionOrchestratorTests
{
    private sealed class FakeDisplayService : IDisplayService
    {
        public DisplayCapabilities Caps { get; set; } = new()
        {
            Width = 2560,
            Height = 1440,
            CurrentRefreshRateHz = 144,
            SupportedRefreshRatesHz = [60, 120, 144]
        };

        public List<int> SetRefreshCalls { get; } = [];

        public DisplayCapabilities GetPrimaryDisplayCapabilities() => Caps;

        public bool SetRefreshRate(int refreshRateHz)
        {
            SetRefreshCalls.Add(refreshRateHz);
            Caps = new DisplayCapabilities
            {
                Width = Caps.Width,
                Height = Caps.Height,
                CurrentRefreshRateHz = refreshRateHz,
                SupportedRefreshRatesHz = Caps.SupportedRefreshRatesHz,
                ExactRefreshRatesByNominalHz = Caps.ExactRefreshRatesByNominalHz
            };
            return true;
        }
    }

    private sealed class FakeNativeEngine : INativeEngineService
    {
        public List<(string Exe, RationalFps Fps, NativePacingMode Mode, NativeFeatureFlags Flags, uint Sharpness)> AttachCalls { get; } = [];
        public List<(RationalFps Fps, NativePacingMode Mode, NativeFeatureFlags Flags, uint Sharpness)> UpdateCalls { get; } = [];
        public int ClearCalls { get; private set; }
        public bool ShouldFailAttach { get; set; }

        public bool IsProtectedExecutable(string? exeName) => NativeEngineService.CheckProtectedExecutable(exeName);

        public NativeEngineStatus GetStatus() => new(true, "ConsoleModePro.Hook.x64.dll", true, 0, NativeGraphicsApi.DirectX12, 40.0, 25.0, false, NativeFeatureFlags.ForceFlipModel);

        public NativeAttachResult AttachAndConfigure(string exeName, RationalFps targetFps, NativePacingMode pacingMode, NativeFeatureFlags flags, uint sharpnessPercent = 50)
        {
            AttachCalls.Add((exeName, targetFps, pacingMode, flags, sharpnessPercent));
            return ShouldFailAttach
                ? new NativeAttachResult(false, 0, "Simulated attach failure")
                : new NativeAttachResult(true, 1234, "Attached");
        }

        public bool UpdateActiveConfig(RationalFps targetFps, NativePacingMode pacingMode, NativeFeatureFlags flags, uint sharpnessPercent = 50)
        {
            UpdateCalls.Add((targetFps, pacingMode, flags, sharpnessPercent));
            return true;
        }

        public void ClearActiveConfig() => ClearCalls++;
        public void Dispose() { }
    }

    private sealed class FakeProcessWatcher : IProcessWatcher
    {
        public event EventHandler<string>? ProfileProcessStarted;
        public event EventHandler<string>? ProfileProcessExited;
        public List<string> Watched { get; private set; } = [];

        public void UpdateWatchedExecutables(IEnumerable<string> exeNames) => Watched = exeNames.ToList();
        public void Start() { }
        public void Stop() { }
        public IReadOnlyList<RunningAppInfo> GetRunningWindowedApps() => [];
        public void TriggerStart(string exe) => ProfileProcessStarted?.Invoke(this, exe);
        public void TriggerExit(string exe) => ProfileProcessExited?.Invoke(this, exe);
        public void Dispose() { }
    }

    private sealed class InMemoryConfigStore : IConfigStore
    {
        public string DataDirectory => string.Empty;
        public AppConfig Config { get; set; } = new();
        public RecoveryState? Recovery { get; set; }

        public AppConfig LoadConfig() => Config;
        public void SaveConfig(AppConfig config) => Config = config;
        public RecoveryState? LoadRecoveryState() => Recovery;
        public void SaveRecoveryStateAtomic(RecoveryState state) => Recovery = state;
        public void ClearRecoveryState() => Recovery = null;
    }

    [Fact]
    public void AutoApply_Balanced40_SwitchesTo120Hz_AttachesHook_AndRestoresOnExit()
    {
        var display = new FakeDisplayService();
        var engine = new FakeNativeEngine();
        var watcher = new FakeProcessWatcher();
        var store = new InMemoryConfigStore();
        store.Config.Profiles.Add(new GameProfile
        {
            ExeName = "game.exe",
            DisplayName = "Test Game",
            TargetFpsMode = TargetFpsMode.Balanced40,
            SyncStrategy = SyncStrategy.FixedIntegerRefresh,
            AutoApply = true
        });

        using var orchestrator = new SessionOrchestrator(display, engine, watcher, new NoOpVrrProvider(), store);
        orchestrator.SyncWatchedProcesses();

        watcher.TriggerStart("game.exe");

        Assert.Equal(SessionState.ActiveAuto, orchestrator.State);
        Assert.Single(engine.AttachCalls);
        Assert.Equal(new RationalFps(40, 1), engine.AttachCalls[0].Fps);
        Assert.Equal([120], display.SetRefreshCalls);
        Assert.NotNull(store.Recovery);

        watcher.TriggerExit("game.exe");

        Assert.Equal(SessionState.Idle, orchestrator.State);
        Assert.Equal(1, engine.ClearCalls);
        Assert.Equal([120, 144], display.SetRefreshCalls);
        Assert.Null(store.Recovery);
    }

    [Fact]
    public void Balanced40_OnNtsc119_88Hz_AppliesExactRational3996Over100()
    {
        var display = new FakeDisplayService
        {
            Caps = new DisplayCapabilities
            {
                Width = 3840,
                Height = 2160,
                CurrentRefreshRateHz = 119,
                ExactRefreshRateHz = 119.88,
                SupportedRefreshRatesHz = [59, 119],
                ExactRefreshRatesByNominalHz = new Dictionary<int, double> { [119] = 119.88 }
            }
        };
        var engine = new FakeNativeEngine();
        var watcher = new FakeProcessWatcher();
        var store = new InMemoryConfigStore();

        using var orchestrator = new SessionOrchestrator(display, engine, watcher, new NoOpVrrProvider(), store);
        bool ok = orchestrator.ActivateProfile(new GameProfile
        {
            ExeName = "ntsc_game.exe",
            DisplayName = "NTSC Game",
            TargetFpsMode = TargetFpsMode.Balanced40,
            SyncStrategy = SyncStrategy.FixedIntegerRefresh
        }, isManual: true);

        Assert.True(ok);
        Assert.Equal(new RationalFps(3996, 100), engine.AttachCalls[0].Fps);
    }

    [Fact]
    public void RecoverIfNeeded_ClearsNativeConfig_AndRestoresDisplayHz()
    {
        var display = new FakeDisplayService();
        display.SetRefreshRate(120);
        display.SetRefreshCalls.Clear();

        var engine = new FakeNativeEngine();
        var watcher = new FakeProcessWatcher();
        var store = new InMemoryConfigStore
        {
            Recovery = new RecoveryState
            {
                OriginalRefreshRateHz = 144,
                AppliedRefreshRateHz = 120,
                ActiveExeName = "crashed.exe",
                RefreshRateWasChanged = true,
                NativeEngineWasActive = true
            }
        };

        using var orchestrator = new SessionOrchestrator(display, engine, watcher, new NoOpVrrProvider(), store);
        orchestrator.RecoverIfNeeded();

        Assert.Equal(1, engine.ClearCalls);
        Assert.Equal([144], display.SetRefreshCalls);
        Assert.Null(store.Recovery);
    }

    [Fact]
    public void UpdateActiveProfileIfMatching_PushesLiveConfigWithoutRestart()
    {
        var display = new FakeDisplayService();
        var engine = new FakeNativeEngine();
        var watcher = new FakeProcessWatcher();
        var store = new InMemoryConfigStore();

        using var orchestrator = new SessionOrchestrator(display, engine, watcher, new NoOpVrrProvider(), store);
        var profile = new GameProfile
        {
            ExeName = "live_game.exe",
            DisplayName = "Live Game",
            TargetFpsMode = TargetFpsMode.Balanced40,
            SyncStrategy = SyncStrategy.FixedIntegerRefresh
        };

        Assert.True(orchestrator.ActivateProfile(profile, isManual: true));
        Assert.Single(engine.AttachCalls);

        profile.TargetFpsMode = TargetFpsMode.Custom;
        profile.CustomTargetFps = 48;
        profile.PacingMode = NativePacingMode.BusyWait;
        profile.ForceFlipModel = true;
        profile.AllowTearing = false;

        Assert.True(orchestrator.UpdateActiveProfileIfMatching(profile));
        Assert.Single(engine.AttachCalls); // No re-attach or restart
        Assert.Single(engine.UpdateCalls);
        Assert.Equal(new RationalFps(48, 1), engine.UpdateCalls[0].Fps);
        Assert.Equal(NativePacingMode.BusyWait, engine.UpdateCalls[0].Mode);
        Assert.Equal(NativeFeatureFlags.ForceFlipModel | NativeFeatureFlags.EnableOverlay, engine.UpdateCalls[0].Flags);
        Assert.Equal(SessionState.ActiveManual, orchestrator.State);
    }

    [Fact]
    public void EnableOverlay_AndSyncFromOverlayIfChanged_UpdatesActiveSession()
    {
        var display = new FakeDisplayService();
        var engine = new FakeNativeEngine();
        var watcher = new FakeProcessWatcher();
        var store = new InMemoryConfigStore();

        using var orchestrator = new SessionOrchestrator(display, engine, watcher, new NoOpVrrProvider(), store);
        var profile = new GameProfile
        {
            ExeName = "overlay_game.exe",
            DisplayName = "Overlay Game",
            TargetFpsMode = TargetFpsMode.Balanced40,
            SyncStrategy = SyncStrategy.FixedIntegerRefresh,
            EnableOverlay = true
        };

        Assert.True(orchestrator.ActivateProfile(profile, isManual: true));
        Assert.True(engine.AttachCalls[0].Flags.HasFlag(NativeFeatureFlags.EnableOverlay));

        var status = new NativeEngineStatus(
            true,
            "ConsoleModePro.Hook.x64.dll",
            true,
            1234,
            NativeGraphicsApi.DirectX12,
            60.0,
            16.67,
            true,
            NativeFeatureFlags.EnableOverlay,
            new OverlayOverrideSnapshot(
                CommandSequence: 1,
                TargetFps: new RationalFps(60, 1),
                PacingMode: NativePacingMode.BusyWait,
                HudMode: NativeOverlayHudMode.Graph,
                MenuVisible: true));

        Assert.True(orchestrator.SyncFromOverlayIfChanged(status));
        Assert.Equal(TargetFpsMode.Performance60, orchestrator.ActiveProfile!.TargetFpsMode);
        Assert.Equal(NativePacingMode.BusyWait, orchestrator.ActiveProfile.PacingMode);
        Assert.Contains("60 FPS", orchestrator.StatusMessage);

        // Same sequence number is idempotent
        Assert.False(orchestrator.SyncFromOverlayIfChanged(status));
    }

    private sealed class FakeVrrProvider : IVrrProvider
    {
        public GpuVrrVendor Vendor { get; set; } = GpuVrrVendor.Nvidia;
        public string ProviderSummary => Vendor == GpuVrrVendor.Amd ? "AMD FreeSync (ADLX)" : "NVIDIA G-Sync (NVAPI)";
        public bool IsSupported { get; set; } = true;
        public bool Enabled { get; set; }
        public List<bool> SetCalls { get; } = [];

        public bool IsVrrEnabled() => Enabled;

        public bool TrySetVrrEnabled(bool enabled)
        {
            if (!IsSupported) return false;
            SetCalls.Add(enabled);
            Enabled = enabled;
            return true;
        }

        public void Dispose() { }
    }

    [Fact]
    public void VrrStrategy_EnablesVrrWhenOff_SavesRecovery_AndRestoresOffOnExit()
    {
        var display = new FakeDisplayService();
        var engine = new FakeNativeEngine();
        var watcher = new FakeProcessWatcher();
        var vrr = new FakeVrrProvider { Enabled = false };
        var store = new InMemoryConfigStore();

        using var orchestrator = new SessionOrchestrator(display, engine, watcher, vrr, store);
        bool ok = orchestrator.ActivateProfile(new GameProfile
        {
            ExeName = "vrr_game.exe",
            DisplayName = "VRR Game",
            TargetFpsMode = TargetFpsMode.Balanced40,
            SyncStrategy = SyncStrategy.Vrr
        }, isManual: true);

        Assert.True(ok);
        Assert.True(vrr.Enabled);
        Assert.Equal([true], vrr.SetCalls);
        Assert.NotNull(store.Recovery);
        Assert.True(store.Recovery!.VrrWasChanged);
        Assert.False(store.Recovery.OriginalVrrEnabled);

        orchestrator.Deactivate();

        Assert.False(vrr.Enabled);
        Assert.Equal([true, false], vrr.SetCalls);
        Assert.Null(store.Recovery);
    }

    [Fact]
    public void FixedIntegerStrategy_DisablesVrrWhenOn_AndRestoresOnExit()
    {
        var display = new FakeDisplayService();
        var engine = new FakeNativeEngine();
        var watcher = new FakeProcessWatcher();
        var vrr = new FakeVrrProvider { Vendor = GpuVrrVendor.Amd, Enabled = true };
        var store = new InMemoryConfigStore();

        using var orchestrator = new SessionOrchestrator(display, engine, watcher, vrr, store);
        bool ok = orchestrator.ActivateProfile(new GameProfile
        {
            ExeName = "fixed_game.exe",
            DisplayName = "Fixed Refresh Game",
            TargetFpsMode = TargetFpsMode.Balanced40,
            SyncStrategy = SyncStrategy.FixedIntegerRefresh
        }, isManual: true);

        Assert.True(ok);
        Assert.False(vrr.Enabled);
        Assert.Equal([false], vrr.SetCalls);
        Assert.True(store.Recovery!.VrrWasChanged);
        Assert.True(store.Recovery.OriginalVrrEnabled);

        orchestrator.Deactivate();

        Assert.True(vrr.Enabled);
        Assert.Equal([false, true], vrr.SetCalls);
    }

    [Fact]
    public void RecoverIfNeeded_RestoresOriginalVrrStateAfterCrash()
    {
        var display = new FakeDisplayService();
        var engine = new FakeNativeEngine();
        var watcher = new FakeProcessWatcher();
        var vrr = new FakeVrrProvider { Enabled = false };
        var store = new InMemoryConfigStore
        {
            Recovery = new RecoveryState
            {
                OriginalRefreshRateHz = 144,
                ActiveExeName = "crashed_vrr.exe",
                NativeEngineWasActive = true,
                VrrWasChanged = true,
                OriginalVrrEnabled = true
            }
        };

        using var orchestrator = new SessionOrchestrator(display, engine, watcher, vrr, store);
        orchestrator.RecoverIfNeeded();

        Assert.True(vrr.Enabled);
        Assert.Equal([true], vrr.SetCalls);
        Assert.Null(store.Recovery);
    }

    [Fact]
    public void NativeVrrProvider_InitializesGracefullyWithoutHardwareGpus()
    {
        using var provider = new NativeVrrProvider();
        // Should never throw on CI runners lacking NVIDIA/AMD GPUs; queries remain safe read-only calls.
        _ = provider.Vendor;
        _ = provider.IsSupported;
        _ = provider.IsVrrEnabled();
        Assert.False(string.IsNullOrWhiteSpace(provider.ProviderSummary));
    }

    [Fact]
    public void OverlayFlags_RespectGlobalMasterSwitch_StartingHudMode_AndLiveRefresh()
    {
        var display = new FakeDisplayService();
        var engine = new FakeNativeEngine();
        var watcher = new FakeProcessWatcher();
        var store = new InMemoryConfigStore();
        store.Config.Global.EnableInGameOverlay = false;

        using var orchestrator = new SessionOrchestrator(display, engine, watcher, new NoOpVrrProvider(), store);
        var profile = new GameProfile
        {
            ExeName = "hud_test.exe",
            DisplayName = "HUD Test",
            TargetFpsMode = TargetFpsMode.Balanced40,
            SyncStrategy = SyncStrategy.FixedIntegerRefresh,
            EnableOverlay = true,
            DefaultOverlayHudMode = NativeOverlayHudMode.Graph
        };

        Assert.True(orchestrator.ActivateProfile(profile, isManual: true));
        Assert.False(engine.AttachCalls[0].Flags.HasFlag(NativeFeatureFlags.EnableOverlay));
        Assert.False(engine.AttachCalls[0].Flags.HasFlag(NativeFeatureFlags.OverlayGraphMode));
        Assert.False(engine.AttachCalls[0].Flags.HasFlag(NativeFeatureFlags.OverlayStartHidden));

        // Flip global switch on live while session is running
        store.Config.Global.EnableInGameOverlay = true;
        Assert.True(orchestrator.RefreshActiveGlobalSettings());
        Assert.Single(engine.UpdateCalls);
        Assert.True(engine.UpdateCalls[0].Flags.HasFlag(NativeFeatureFlags.EnableOverlay));
        Assert.True(engine.UpdateCalls[0].Flags.HasFlag(NativeFeatureFlags.OverlayGraphMode));
        Assert.False(engine.UpdateCalls[0].Flags.HasFlag(NativeFeatureFlags.OverlayStartHidden));

        // Switching profile default HUD bar to Hidden sets OverlayStartHidden
        profile.DefaultOverlayHudMode = NativeOverlayHudMode.Hidden;
        Assert.True(orchestrator.UpdateActiveProfileIfMatching(profile));
        Assert.Equal(2, engine.UpdateCalls.Count);
        Assert.True(engine.UpdateCalls[1].Flags.HasFlag(NativeFeatureFlags.EnableOverlay));
        Assert.True(engine.UpdateCalls[1].Flags.HasFlag(NativeFeatureFlags.OverlayStartHidden));
        Assert.False(engine.UpdateCalls[1].Flags.HasFlag(NativeFeatureFlags.OverlayGraphMode));
    }

    [Fact]
    public void BuiltInFrameGen2xAndSharpening_PropagateFlagsSharpness_AndOverlayToggles()
    {
        var display = new FakeDisplayService();
        var engine = new FakeNativeEngine();
        var watcher = new FakeProcessWatcher();
        var store = new InMemoryConfigStore();

        using var orchestrator = new SessionOrchestrator(display, engine, watcher, new NoOpVrrProvider(), store);
        var profile = new GameProfile
        {
            ExeName = "m3b_game.exe",
            DisplayName = "M3B Game",
            TargetFpsMode = TargetFpsMode.Balanced40,
            SyncStrategy = SyncStrategy.FixedIntegerRefresh,
            EnableFrameGen2x = true,
            EnableImageSharpening = true,
            SharpeningStrengthPercent = 75
        };

        Assert.True(orchestrator.ActivateProfile(profile, isManual: true));
        Assert.Single(engine.AttachCalls);
        Assert.True(engine.AttachCalls[0].Flags.HasFlag(NativeFeatureFlags.FrameGenX2));
        Assert.True(engine.AttachCalls[0].Flags.HasFlag(NativeFeatureFlags.SpatialSharpen));
        Assert.Equal(75u, engine.AttachCalls[0].Sharpness);

        // Zero sharpness suppresses SpatialSharpen flag cleanly
        profile.SharpeningStrengthPercent = 0;
        Assert.True(orchestrator.UpdateActiveProfileIfMatching(profile));
        Assert.False(engine.UpdateCalls[0].Flags.HasFlag(NativeFeatureFlags.SpatialSharpen));
        Assert.Equal(0u, engine.UpdateCalls[0].Sharpness);

        // Overlay turning off FrameGenX2 and leaving SpatialSharpen on syncs back to active profile
        var status = new NativeEngineStatus(
            true,
            "ConsoleModePro.Hook.x64.dll",
            true,
            1234,
            NativeGraphicsApi.DirectX11,
            40.0,
            25.0,
            true,
            NativeFeatureFlags.EnableOverlay | NativeFeatureFlags.SpatialSharpen,
            new OverlayOverrideSnapshot(
                CommandSequence: 5,
                TargetFps: new RationalFps(40, 1),
                PacingMode: NativePacingMode.HybridWait,
                HudMode: NativeOverlayHudMode.Mini,
                MenuVisible: true,
                OverlayFeatureFlags: NativeFeatureFlags.SpatialSharpen));

        Assert.True(orchestrator.SyncFromOverlayIfChanged(status));
        Assert.False(orchestrator.ActiveProfile!.EnableFrameGen2x);
        Assert.True(orchestrator.ActiveProfile.EnableImageSharpening);
    }
}
