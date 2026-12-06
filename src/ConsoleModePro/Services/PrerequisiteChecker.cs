using System.IO;
using System.Security.Principal;
using ConsoleModePro.Models;
using ConsoleModePro.Services.Interfaces;

namespace ConsoleModePro.Services;

public enum PrerequisiteStatus
{
    Pass,
    Warn,
    Fail
}

public sealed record PrerequisiteCheck(string Name, PrerequisiteStatus Status, string Detail);

public sealed record PrerequisiteReport(IReadOnlyList<PrerequisiteCheck> Checks)
{
    /// <summary>True when no check is a hard failure (warnings are allowed).</summary>
    public bool IsReady => Checks.All(c => c.Status != PrerequisiteStatus.Fail);
    public int WarningCount => Checks.Count(c => c.Status == PrerequisiteStatus.Warn);
    public int FailureCount => Checks.Count(c => c.Status == PrerequisiteStatus.Fail);
}

/// <summary>
/// Pre-Flight readiness checks shown in the Control Center before launching or attaching to a game.
/// All environment probes are injectable so tests never touch real hardware, files, or processes.
/// </summary>
public sealed class PrerequisiteChecker
{
    private readonly INativeEngineService _nativeEngine;
    private readonly IDisplayService _displayService;
    private readonly IVrrProvider _vrrProvider;
    private readonly IGameLauncher _launcher;
    private readonly Func<string, bool> _fileExists;
    private readonly Func<bool> _isElevated;
    private readonly string _driversDllPath;

    public PrerequisiteChecker(
        INativeEngineService nativeEngine,
        IDisplayService displayService,
        IVrrProvider vrrProvider,
        IGameLauncher launcher,
        Func<string, bool>? fileExists = null,
        Func<bool>? isElevated = null,
        string? driversDllPath = null)
    {
        _nativeEngine = nativeEngine;
        _displayService = displayService;
        _vrrProvider = vrrProvider;
        _launcher = launcher;
        _fileExists = fileExists ?? File.Exists;
        _isElevated = isElevated ?? IsCurrentProcessElevated;
        _driversDllPath = driversDllPath ?? Path.Combine(AppContext.BaseDirectory, NativeVrrProvider.DriversDllFileName);
    }

    public PrerequisiteReport Run(GameProfile? profile)
    {
        List<PrerequisiteCheck> checks = [];
        NativeEngineStatus status = _nativeEngine.GetStatus();

        // 1. Native hook DLL (required for any frame pacing).
        checks.Add(status.HookDllPresent
            ? new("Hook Engine DLL", PrerequisiteStatus.Pass, $"{NativeEngineService.HookDllFileName} found.")
            : new("Hook Engine DLL", PrerequisiteStatus.Fail, $"{NativeEngineService.HookDllFileName} missing next to ConsoleModePro.exe."));

        // 2. VRR drivers DLL (optional — only hardware VRR toggling depends on it).
        checks.Add(_fileExists(_driversDllPath)
            ? new("GPU Drivers DLL", PrerequisiteStatus.Pass, $"{NativeVrrProvider.DriversDllFileName} found.")
            : new("GPU Drivers DLL", PrerequisiteStatus.Warn, $"{NativeVrrProvider.DriversDllFileName} missing — hardware VRR control disabled."));

        // 3. Shared-memory IPC channel.
        checks.Add(status.IpcInitialized
            ? new("Shared-Memory IPC", PrerequisiteStatus.Pass, "IPC channel online.")
            : new("Shared-Memory IPC", PrerequisiteStatus.Warn, "IPC not initialized yet — will retry on first attach."));

        // 4. Elevation.
        checks.Add(_isElevated()
            ? new("Administrator", PrerequisiteStatus.Pass, "Running elevated — can attach to elevated games.")
            : new("Administrator", PrerequisiteStatus.Warn, "Not elevated — games running as Administrator cannot be injected."));

        // 5. Display capability.
        DisplayCapabilities caps = _displayService.GetPrimaryDisplayCapabilities();
        checks.Add(caps.MaxRefreshRateHz >= 119
            ? new("Display", PrerequisiteStatus.Pass, $"{caps.Width}×{caps.Height}, max {caps.MaxRefreshRateHz}Hz — 60/40/30 FPS ready.")
            : new("Display", PrerequisiteStatus.Warn, $"Max {caps.MaxRefreshRateHz}Hz — 120Hz+ needed for even 40 FPS pacing."));

        // 6. Hardware VRR.
        bool wantsVrr = profile?.SyncStrategy == SyncStrategy.Vrr;
        if (_vrrProvider.IsSupported)
        {
            checks.Add(new("Hardware VRR", PrerequisiteStatus.Pass,
                $"{_vrrProvider.ProviderSummary} ({(_vrrProvider.IsVrrEnabled() ? "On" : "Off")})."));
        }
        else
        {
            checks.Add(new("Hardware VRR",
                wantsVrr ? PrerequisiteStatus.Warn : PrerequisiteStatus.Pass,
                wantsVrr
                    ? $"{_vrrProvider.ProviderSummary} — profile requests VRR; toggle it manually in your GPU panel."
                    : $"{_vrrProvider.ProviderSummary} — not needed for Fixed Integer Refresh."));
        }

        if (profile is null)
        {
            checks.Add(new("Game Profile", PrerequisiteStatus.Warn, "Select or add a game profile."));
            return new PrerequisiteReport(checks);
        }

        // 7. Profile sanity.
        string exeName = NativeEngineService.NormalizeExeName(profile.ExeName);
        if (_nativeEngine.IsProtectedExecutable(exeName))
        {
            checks.Add(new("Game Profile", PrerequisiteStatus.Fail, $"'{exeName}' is a protected executable."));
        }
        else if (profile.TargetFpsMode == TargetFpsMode.Off)
        {
            checks.Add(new("Game Profile", PrerequisiteStatus.Warn, "Target FPS is Off — nothing will be applied."));
        }
        else if (!caps.IsModeSupported(profile.TargetFpsMode, profile.SyncStrategy))
        {
            checks.Add(new("Game Profile", PrerequisiteStatus.Fail,
                $"Display cannot run {profile.TargetFpsMode} with {profile.SyncStrategy}."));
        }
        else
        {
            checks.Add(new("Game Profile", PrerequisiteStatus.Pass, $"{profile.DisplayName} profile is valid."));
        }

        // 8. Game executable path (needed only for Launch & Inject).
        if (string.IsNullOrWhiteSpace(profile.ExePath))
        {
            checks.Add(new("Game Path", PrerequisiteStatus.Warn, "Not set — launch the game yourself or use 'Set Game Path…'."));
        }
        else
        {
            (bool pathOk, string pathMessage) = GameLauncher.ValidateLaunchPath(profile, _fileExists);
            checks.Add(new("Game Path", pathOk ? PrerequisiteStatus.Pass : PrerequisiteStatus.Fail, pathMessage));
        }

        // 9. Game process state.
        bool running = _launcher.IsProcessRunning(exeName);
        bool attached = running && status.IsReceivingTelemetry;
        checks.Add(new("Game Process", PrerequisiteStatus.Pass,
            attached ? $"{exeName} running — hook attached ({status.DetectedApi})."
            : running ? $"{exeName} running — press Activate to inject."
            : $"{exeName} not running — ready to launch."));

        return new PrerequisiteReport(checks);
    }

    public static bool IsCurrentProcessElevated()
    {
        try
        {
            using WindowsIdentity identity = WindowsIdentity.GetCurrent();
            return new WindowsPrincipal(identity).IsInRole(WindowsBuiltInRole.Administrator);
        }
        catch
        {
            return false;
        }
    }
}
