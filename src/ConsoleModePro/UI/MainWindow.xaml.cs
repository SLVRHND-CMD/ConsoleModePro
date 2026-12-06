using System.Collections.ObjectModel;
using System.ComponentModel;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Threading;
using ConsoleModePro.Models;
using ConsoleModePro.Services;
using ConsoleModePro.Services.Interfaces;
using Microsoft.Win32;
using Brush = System.Windows.Media.Brush;
using MessageBox = System.Windows.MessageBox;
using OpenFileDialog = Microsoft.Win32.OpenFileDialog;

namespace ConsoleModePro.UI;

public partial class MainWindow : Window
{
    private sealed class ProfileItemViewModel
    {
        public required GameProfile Profile { get; init; }
        public string DisplayName => Profile.DisplayName;
        public string ExeName => Profile.ExeName;
        public string ModeLabel => Profile.TargetFpsMode switch
        {
            TargetFpsMode.Performance60 => "60 FPS",
            TargetFpsMode.Balanced40 => "40 FPS",
            TargetFpsMode.Cinematic30 => "30 FPS",
            TargetFpsMode.Custom => $"{Profile.CustomTargetFps} FPS",
            _ => "Off"
        };
    }

    private sealed class PreflightItemViewModel
    {
        public required string Glyph { get; init; }
        public required string Name { get; init; }
        public required string Detail { get; init; }
        public required Brush StatusBrush { get; init; }
    }

    private sealed class ActivityItemViewModel
    {
        public required string Text { get; init; }
        public required Brush LevelBrush { get; init; }
    }

    private const int MaxActivityItems = 400;
    private const int PreflightRefreshEveryTicks = 3;

    private readonly IDisplayService _displayService;
    private readonly INativeEngineService _nativeEngine;
    private readonly IProcessWatcher _processWatcher;
    private readonly IVrrProvider _vrrProvider;
    private readonly IConfigStore _configStore;
    private readonly IStartupService _startupService;
    private readonly SessionOrchestrator _orchestrator;
    private readonly IAppLogger _logger;
    private readonly Action _openLogsAction;
    private readonly ObservableCollection<ProfileItemViewModel> _profileItems = [];
    private readonly DispatcherTimer _telemetryTimer;
    private readonly IGameLauncher _gameLauncher;
    private readonly PrerequisiteChecker _preflight;
    private readonly ObservableCollection<PreflightItemViewModel> _preflightItems = [];
    private readonly ObservableCollection<ActivityItemViewModel> _activityItems = [];
    private int _timerTicks;
    private bool _lastTelemetryOnline;
    private bool _launchInProgress;
    private CancellationTokenSource? _launchCts;

    private AppConfig _config;
    private bool _suppressUiEvents;
    private bool _allowRealClose;

    public MainWindow(
        IDisplayService displayService,
        INativeEngineService nativeEngine,
        IProcessWatcher processWatcher,
        IVrrProvider vrrProvider,
        IConfigStore configStore,
        IStartupService startupService,
        SessionOrchestrator orchestrator,
        IAppLogger logger,
        IGameLauncher gameLauncher,
        Action openLogsAction)
    {
        InitializeComponent();

        _displayService = displayService;
        _nativeEngine = nativeEngine;
        _processWatcher = processWatcher;
        _vrrProvider = vrrProvider;
        _configStore = configStore;
        _startupService = startupService;
        _orchestrator = orchestrator;
        _logger = logger;
        _openLogsAction = openLogsAction;
        _gameLauncher = gameLauncher;
        _preflight = new PrerequisiteChecker(_nativeEngine, _displayService, _vrrProvider, _gameLauncher);

        _config = _configStore.LoadConfig();
        ProfilesListBox.ItemsSource = _profileItems;
        PreflightList.ItemsSource = _preflightItems;
        ActivityLogList.ItemsSource = _activityItems;

        foreach (LogEntry entry in _logger.GetRecentEntries().TakeLast(100))
        {
            AppendActivity(entry);
        }
        _logger.EntryLogged += OnLogEntryLogged;

        _orchestrator.StateChanged += OnOrchestratorStateChanged;
        SystemEvents.DisplaySettingsChanged += OnDisplaySettingsChanged;

        _telemetryTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
        _telemetryTimer.Tick += (_, _) =>
        {
            RefreshEngineStatus();
            if (++_timerTicks % PreflightRefreshEveryTicks == 0)
            {
                RefreshPreflight();
            }
        };
        _telemetryTimer.Start();

        RefreshDisplayCapabilities();
        RefreshEngineStatus();
        LoadGlobalSettingsUi();
        ReloadProfilesList(selectIndex: 0);
        UpdateSessionBanner(_orchestrator.State, _orchestrator.StatusMessage);
    }

    public void AllowRealClose() => _allowRealClose = true;

    private void Window_Closing(object? sender, CancelEventArgs e)
    {
        if (!_allowRealClose)
        {
            e.Cancel = true;
            Hide();
        }
    }

    private void Window_Closed(object? sender, EventArgs e)
    {
        _launchCts?.Cancel();
        _launchCts?.Dispose();
        _launchCts = null;
        _telemetryTimer.Stop();
        _orchestrator.StateChanged -= OnOrchestratorStateChanged;
        _logger.EntryLogged -= OnLogEntryLogged;
        SystemEvents.DisplaySettingsChanged -= OnDisplaySettingsChanged;
    }

    private void OnLogEntryLogged(object? sender, LogEntry entry)
    {
        if (Dispatcher.HasShutdownStarted)
        {
            return;
        }

        Dispatcher.BeginInvoke(() => AppendActivity(entry));
    }

    private void AppendActivity(LogEntry entry)
    {
        string brushKey = entry.Level switch
        {
            LogLevel.Error => "DangerBrush",
            LogLevel.Warn => "WarningBrush",
            _ => "TextSecondaryBrush"
        };

        _activityItems.Add(new ActivityItemViewModel
        {
            Text = $"{entry.Timestamp:HH:mm:ss.fff}  [{entry.Category}]  {entry.Message}",
            LevelBrush = (Brush)FindResource(brushKey)
        });

        while (_activityItems.Count > MaxActivityItems)
        {
            _activityItems.RemoveAt(0);
        }

        if (AutoScrollCheck.IsChecked == true && _activityItems.Count > 0)
        {
            ActivityLogList.ScrollIntoView(_activityItems[^1]);
        }
    }

    private void ClearActivityButton_Click(object sender, RoutedEventArgs e) => _activityItems.Clear();

    private void RecheckButton_Click(object sender, RoutedEventArgs e)
    {
        RefreshDisplayCapabilities();
        RefreshEngineStatus();
        RefreshPreflight();
    }

    private void RefreshPreflight()
    {
        GameProfile? profile = SelectedProfile;
        PrerequisiteReport report;
        try
        {
            report = _preflight.Run(profile);
        }
        catch (Exception ex)
        {
            _logger.Error("PreFlight", "Pre-flight check failed.", ex);
            return;
        }

        _preflightItems.Clear();
        foreach (PrerequisiteCheck check in report.Checks)
        {
            _preflightItems.Add(new PreflightItemViewModel
            {
                Glyph = check.Status switch
                {
                    PrerequisiteStatus.Pass => "✓",
                    PrerequisiteStatus.Warn => "!",
                    _ => "✕"
                },
                Name = check.Name,
                Detail = check.Detail,
                StatusBrush = (Brush)FindResource(StatusBrushKey(check.Status))
            });
        }

        PrerequisiteStatus overall = report.FailureCount > 0
            ? PrerequisiteStatus.Fail
            : report.WarningCount > 0 ? PrerequisiteStatus.Warn : PrerequisiteStatus.Pass;
        PreflightSummaryDot.Fill = (Brush)FindResource(StatusBrushKey(overall));
        PreflightSummaryText.Text = overall switch
        {
            PrerequisiteStatus.Pass => "All systems go — ready to launch.",
            PrerequisiteStatus.Warn => $"Ready with {report.WarningCount} warning(s).",
            _ => $"{report.FailureCount} blocking issue(s) — fix before launching."
        };

        SetGamePathButton.IsEnabled = profile is not null;
        LaunchGameButton.IsEnabled = _launchInProgress || (
            profile is not null &&
            profile.TargetFpsMode != TargetFpsMode.Off &&
            !string.IsNullOrWhiteSpace(profile.ExePath) &&
            report.IsReady &&
            _orchestrator.State == SessionState.Idle);
    }

    private static string StatusBrushKey(PrerequisiteStatus status) => status switch
    {
        PrerequisiteStatus.Pass => "SuccessBrush",
        PrerequisiteStatus.Warn => "WarningBrush",
        _ => "DangerBrush"
    };

    private void SetGamePathButton_Click(object sender, RoutedEventArgs e)
    {
        GameProfile? profile = SelectedProfile;
        if (profile is null)
        {
            return;
        }

        var dialog = new OpenFileDialog
        {
            Title = $"Locate {profile.ExeName}",
            Filter = $"{profile.ExeName}|{profile.ExeName}|Executable files (*.exe)|*.exe",
            CheckFileExists = true
        };

        string? existingDir = string.IsNullOrWhiteSpace(profile.ExePath) ? null : Path.GetDirectoryName(profile.ExePath);
        if (!string.IsNullOrWhiteSpace(existingDir) && Directory.Exists(existingDir))
        {
            dialog.InitialDirectory = existingDir;
        }

        if (dialog.ShowDialog(this) != true)
        {
            return;
        }

        string chosenExe = Path.GetFileName(dialog.FileName);
        if (!string.Equals(chosenExe, NativeEngineService.NormalizeExeName(profile.ExeName), StringComparison.OrdinalIgnoreCase))
        {
            MessageBox.Show(
                $"The selected file '{chosenExe}' does not match this profile's executable '{profile.ExeName}'.",
                "ConsoleMode Pro",
                MessageBoxButton.OK,
                MessageBoxImage.Warning);
            return;
        }

        profile.ExePath = dialog.FileName;
        _configStore.SaveConfig(_config);
        _logger.Info("PreFlight", $"Game path for {profile.DisplayName} set to '{profile.ExePath}'.");
        RefreshPreflight();
    }

    private async void LaunchGameButton_Click(object sender, RoutedEventArgs e)
    {
        if (_launchInProgress)
        {
            _launchCts?.Cancel();
            return;
        }

        GameProfile? profile = SelectedProfile;
        if (profile is null)
        {
            return;
        }

        _launchCts?.Dispose();
        _launchCts = new CancellationTokenSource();
        CancellationToken token = _launchCts.Token;

        _launchInProgress = true;
        LaunchGameButton.Content = "Cancel Launch";
        LaunchGameButton.IsEnabled = true;
        try
        {
            bool ok = await _orchestrator.LaunchAndActivateAsync(profile.Clone(), _gameLauncher, TimeSpan.FromSeconds(90), token);
            if (!ok)
            {
                _logger.Warn("Launcher", $"Launch & Inject did not complete for {profile.DisplayName}: {_orchestrator.StatusMessage}");
            }
        }
        catch (OperationCanceledException)
        {
            _logger.Info("Launcher", $"Launch & Inject cancelled for {profile.DisplayName}.");
        }
        catch (Exception ex)
        {
            _logger.Error("Launcher", $"Launch & Inject failed for {profile.DisplayName}.", ex);
        }
        finally
        {
            _launchCts?.Dispose();
            _launchCts = null;
            _launchInProgress = false;
            LaunchGameButton.Content = "▶ Launch & Inject";
            if (!Dispatcher.HasShutdownStarted && IsLoaded)
            {
                RefreshEngineStatus();
                RefreshPreflight();
            }
        }
    }

    private void OnDisplaySettingsChanged(object? sender, EventArgs e)
    {
        Dispatcher.BeginInvoke(() =>
        {
            RefreshDisplayCapabilities();
            RefreshPreflight();
        });
    }

    private void OnOrchestratorStateChanged(SessionState state, string message)
    {
        Dispatcher.BeginInvoke(() =>
        {
            UpdateSessionBanner(state, message);
            RefreshDisplayCapabilities();
            RefreshEngineStatus();
        });
    }

    private void RefreshDisplayCapabilities()
    {
        DisplayCapabilities caps = _displayService.GetPrimaryDisplayCapabilities();
        MonitorSummaryText.Text = $"Display: {caps.Width}×{caps.Height} @ {caps.CurrentRefreshRateHz}Hz";
        string fpsSummary = caps.Supports40Fps
            ? $"Max {caps.MaxRefreshRateHz}Hz • 60 / 40 / 30 / Custom FPS ready"
            : $"Max {caps.MaxRefreshRateHz}Hz • 60 / 30 / Custom FPS ready (120Hz+ needed for 40 FPS)";
        string vrrSummary = _vrrProvider.IsSupported
            ? $"{_vrrProvider.ProviderSummary}: {(_vrrProvider.IsVrrEnabled() ? "On" : "Off")}"
            : _vrrProvider.ProviderSummary;
        MonitorCapabilityText.Text = $"{fpsSummary}\n{vrrSummary}";
    }

    private void RefreshEngineStatus()
    {
        NativeEngineStatus status = _nativeEngine.GetStatus();
        _orchestrator.SyncFromOverlayIfChanged(status);

        if (!status.HookDllPresent)
        {
            _lastTelemetryOnline = false;
            EngineStatusDot.Fill = (Brush)FindResource("WarningBrush");
            EngineStatusDetail.Text = "ConsoleModePro.Hook.x64.dll missing — build native C++ hook first.";
            EngineTelemetryText.Text = "Telemetry: Unavailable";
            return;
        }

        EngineStatusDot.Fill = status.IsReceivingTelemetry
            ? (Brush)FindResource("SuccessBrush")
            : (Brush)FindResource("AccentBrush");

        string featureLabel = string.Empty;
        if (status.IsReceivingTelemetry && status.ActiveFlags != NativeFeatureFlags.None)
        {
            List<string> active = [];
            if (status.ActiveFlags.HasFlag(NativeFeatureFlags.ForceFlipModel)) active.Add("Flip Model");
            if (status.ActiveFlags.HasFlag(NativeFeatureFlags.AllowTearing)) active.Add("Tearing");
            if (status.ActiveFlags.HasFlag(NativeFeatureFlags.EnableOverlay)) active.Add("Overlay");
            if (active.Count > 0)
            {
                featureLabel = $" • {string.Join(" + ", active)}";
            }
        }

        if (status.IsReceivingTelemetry != _lastTelemetryOnline)
        {
            _lastTelemetryOnline = status.IsReceivingTelemetry;
            if (status.IsReceivingTelemetry)
            {
                _logger.Info("Engine", $"Hook telemetry online — PID {status.HookedPid}, API {status.DetectedApi}{featureLabel}.");
            }
            else
            {
                _logger.Info("Engine", "Hook telemetry stopped (game exited or session cleared).");
            }
        }

        EngineStatusDetail.Text = status.IsReceivingTelemetry
            ? $"Hook attached (PID {status.HookedPid}) • API: {status.DetectedApi}{featureLabel}"
            : "Hook DLL ready (DX11 / DX12 / Vulkan / OpenGL) • Shared-Memory IPC online";

        EngineTelemetryText.Text = status.IsReceivingTelemetry
            ? $"Live: {status.LiveFps:0.0} FPS ({status.LastFrameTimeMs:0.00} ms)"
            : "Telemetry: Waiting for game";
    }

    private void LoadGlobalSettingsUi()
    {
        _suppressUiEvents = true;
        StartWithWindowsCheck.IsChecked = _startupService.IsStartWithWindowsEnabled();
        RestoreRefreshCheck.IsChecked = _config.Global.RestoreRefreshRateOnExit;
        _suppressUiEvents = false;
    }

    private void ReloadProfilesList(int selectIndex = -1)
    {
        _suppressUiEvents = true;
        _profileItems.Clear();
        foreach (GameProfile profile in _config.Profiles)
        {
            _profileItems.Add(new ProfileItemViewModel { Profile = profile });
        }

        if (_profileItems.Count > 0)
        {
            int idx = Math.Clamp(selectIndex, 0, _profileItems.Count - 1);
            ProfilesListBox.SelectedIndex = idx;
        }
        _suppressUiEvents = false;

        LoadSelectedProfileIntoEditor();
        RefreshPreflight();
    }

    private GameProfile? SelectedProfile => (ProfilesListBox.SelectedItem as ProfileItemViewModel)?.Profile;

    private void LoadSelectedProfileIntoEditor()
    {
        _suppressUiEvents = true;
        GameProfile? profile = SelectedProfile;
        RemoveGameButton.IsEnabled = profile is not null;

        if (profile is null)
        {
            _suppressUiEvents = false;
            return;
        }

        Mode60Radio.IsChecked = profile.TargetFpsMode == TargetFpsMode.Performance60;
        Mode40Radio.IsChecked = profile.TargetFpsMode == TargetFpsMode.Balanced40;
        Mode30Radio.IsChecked = profile.TargetFpsMode == TargetFpsMode.Cinematic30;
        ModeCustomRadio.IsChecked = profile.TargetFpsMode == TargetFpsMode.Custom;
        ModeOffRadio.IsChecked = profile.TargetFpsMode == TargetFpsMode.Off;

        CustomFpsPanel.Visibility = profile.TargetFpsMode == TargetFpsMode.Custom
            ? Visibility.Visible
            : Visibility.Collapsed;
        CustomFpsTextBox.Text = profile.CustomTargetFps.ToString();

        SyncFixedRadio.IsChecked = profile.SyncStrategy == SyncStrategy.FixedIntegerRefresh;
        SyncVrrRadio.IsChecked = profile.SyncStrategy == SyncStrategy.Vrr;

        PacingModeCombo.SelectedIndex = (int)profile.PacingMode;
        ForceFlipModelCheck.IsChecked = profile.ForceFlipModel;
        AllowTearingCheck.IsChecked = profile.AllowTearing;
        EnableOverlayCheck.IsChecked = profile.EnableOverlay;
        AutoApplyCheck.IsChecked = profile.AutoApply;

        _suppressUiEvents = false;
    }

    private void ProfilesListBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_suppressUiEvents)
        {
            LoadSelectedProfileIntoEditor();
            RefreshPreflight();
        }
    }

    private void AddGameButton_Click(object sender, RoutedEventArgs e)
    {
        var dialog = new AddGameDialog(_processWatcher, _nativeEngine) { Owner = this };
        if (dialog.ShowDialog() != true || string.IsNullOrWhiteSpace(dialog.SelectedExeName))
        {
            return;
        }

        string exe = NativeEngineService.NormalizeExeName(dialog.SelectedExeName);
        if (_config.Profiles.Any(p => string.Equals(p.ExeName, exe, StringComparison.OrdinalIgnoreCase)))
        {
            MessageBox.Show($"'{exe}' is already in your game list.", "ConsoleMode Pro", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }

        _config.Profiles.Add(new GameProfile
        {
            ExeName = exe,
            DisplayName = string.IsNullOrWhiteSpace(dialog.SelectedDisplayName) ? exe : dialog.SelectedDisplayName,
            ExePath = dialog.SelectedExePath,
            TargetFpsMode = TargetFpsMode.Balanced40,
            SyncStrategy = _config.Global.DefaultSyncStrategy
        });

        _configStore.SaveConfig(_config);
        _orchestrator.SyncWatchedProcesses();
        ReloadProfilesList(_config.Profiles.Count - 1);
    }

    private void RemoveGameButton_Click(object sender, RoutedEventArgs e)
    {
        GameProfile? profile = SelectedProfile;
        if (profile is null)
        {
            return;
        }

        _config.Profiles.Remove(profile);
        _configStore.SaveConfig(_config);
        _orchestrator.SyncWatchedProcesses();
        ReloadProfilesList(0);
    }

    private void ProfileOptionChanged(object sender, RoutedEventArgs e) => SaveEditorToSelectedProfile();
    private void PacingModeCombo_SelectionChanged(object sender, SelectionChangedEventArgs e) => SaveEditorToSelectedProfile();
    private void CustomFpsTextBox_LostFocus(object sender, RoutedEventArgs e) => SaveEditorToSelectedProfile();

    private void SaveEditorToSelectedProfile()
    {
        if (_suppressUiEvents)
        {
            return;
        }

        GameProfile? profile = SelectedProfile;
        if (profile is null)
        {
            return;
        }

        if (Mode60Radio.IsChecked == true) profile.TargetFpsMode = TargetFpsMode.Performance60;
        else if (Mode40Radio.IsChecked == true) profile.TargetFpsMode = TargetFpsMode.Balanced40;
        else if (Mode30Radio.IsChecked == true) profile.TargetFpsMode = TargetFpsMode.Cinematic30;
        else if (ModeCustomRadio.IsChecked == true) profile.TargetFpsMode = TargetFpsMode.Custom;
        else if (ModeOffRadio.IsChecked == true) profile.TargetFpsMode = TargetFpsMode.Off;

        CustomFpsPanel.Visibility = profile.TargetFpsMode == TargetFpsMode.Custom
            ? Visibility.Visible
            : Visibility.Collapsed;

        if (int.TryParse(CustomFpsTextBox.Text, out int customFps))
        {
            profile.CustomTargetFps = Math.Clamp(customFps, 15, 360);
        }

        profile.SyncStrategy = SyncVrrRadio.IsChecked == true
            ? SyncStrategy.Vrr
            : SyncStrategy.FixedIntegerRefresh;

        if (PacingModeCombo.SelectedIndex >= 0)
        {
            profile.PacingMode = (NativePacingMode)PacingModeCombo.SelectedIndex;
        }

        profile.ForceFlipModel = ForceFlipModelCheck.IsChecked == true;
        profile.AllowTearing = AllowTearingCheck.IsChecked == true;
        profile.EnableOverlay = EnableOverlayCheck.IsChecked == true;
        profile.AutoApply = AutoApplyCheck.IsChecked == true;

        _configStore.SaveConfig(_config);
        _orchestrator.SyncWatchedProcesses();
        _orchestrator.UpdateActiveProfileIfMatching(profile);

        int selectedIdx = ProfilesListBox.SelectedIndex;
        ReloadProfilesList(selectedIdx);
    }

    private void GlobalOptionChanged(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents)
        {
            return;
        }

        _startupService.SetStartWithWindows(StartWithWindowsCheck.IsChecked == true);
        _config.Global.RestoreRefreshRateOnExit = RestoreRefreshCheck.IsChecked == true;
        _configStore.SaveConfig(_config);
    }

    private void ActivateToggleButton_Click(object sender, RoutedEventArgs e)
    {
        if (_orchestrator.State != SessionState.Idle)
        {
            _orchestrator.Deactivate();
            return;
        }

        GameProfile? profile = SelectedProfile;
        if (profile is null)
        {
            MessageBox.Show("Select a game profile first.", "ConsoleMode Pro", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }

        _orchestrator.ActivateProfile(profile, isManual: true);
    }

    private void OpenLogsButton_Click(object sender, RoutedEventArgs e) => _openLogsAction();

    private void UpdateSessionBanner(SessionState state, string message)
    {
        SessionHeadlineText.Text = state == SessionState.Idle ? "Ready" : "Session Active";
        SessionDetailText.Text = message;
        ActivateToggleButton.Content = state == SessionState.Idle ? "Activate Selected" : "Deactivate";
        RefreshPreflight();
    }
}
