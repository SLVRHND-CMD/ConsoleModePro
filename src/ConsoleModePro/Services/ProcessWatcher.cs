using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using ConsoleModePro.Services.Interfaces;

namespace ConsoleModePro.Services;

public sealed class ProcessWatcher : IProcessWatcher
{
    private static readonly HashSet<string> ExcludedWindowExes = new(StringComparer.OrdinalIgnoreCase)
    {
        "ConsoleModePro.exe",
        "LosslessScaling.exe",
        "explorer.exe",
        "ApplicationFrameHost.exe",
        "TextInputHost.exe",
        "SystemSettings.exe",
        "ShellExperienceHost.exe",
        "SearchHost.exe",
        "StartMenuExperienceHost.exe"
    };

    private readonly TimeSpan _pollInterval;
    private readonly TimeSpan _exitDebounce;
    private readonly Func<IReadOnlyCollection<string>> _runningProcessNamesProvider;
    private readonly Func<DateTimeOffset> _clock;
    private readonly IAppLogger _logger;
    private readonly object _sync = new();

    private readonly HashSet<string> _runningWatchedExes = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, DateTimeOffset> _missingSinceByExe = new(StringComparer.OrdinalIgnoreCase);
    private HashSet<string> _watchedExes = new(StringComparer.OrdinalIgnoreCase);
    private CancellationTokenSource? _cts;
    private Task? _pollTask;
    private bool _disposed;

    public ProcessWatcher(IAppLogger? logger = null)
        : this(
            TimeSpan.FromMilliseconds(350),
            TimeSpan.FromSeconds(3),
            GetRunningProcessExeNames,
            () => DateTimeOffset.UtcNow,
            logger)
    {
    }

    public ProcessWatcher(
        TimeSpan pollInterval,
        TimeSpan exitDebounce,
        Func<IReadOnlyCollection<string>> runningProcessNamesProvider,
        Func<DateTimeOffset> clock,
        IAppLogger? logger = null)
    {
        _pollInterval = pollInterval;
        _exitDebounce = exitDebounce;
        _runningProcessNamesProvider = runningProcessNamesProvider;
        _clock = clock;
        _logger = logger ?? NullAppLogger.Instance;
    }

    public event EventHandler<string>? ProfileProcessStarted;
    public event EventHandler<string>? ProfileProcessExited;

    public void UpdateWatchedExecutables(IEnumerable<string> exeNames)
    {
        HashSet<string> updated;
        lock (_sync)
        {
            _watchedExes = exeNames
                .Where(name => !string.IsNullOrWhiteSpace(name))
                .Select(name => Path.GetFileName(name.Trim()))
                .Where(name => !NativeEngineService.CheckProtectedExecutable(name))
                .ToHashSet(StringComparer.OrdinalIgnoreCase);

            _runningWatchedExes.RemoveWhere(exe => !_watchedExes.Contains(exe));
            foreach (string staleExe in _missingSinceByExe.Keys.Where(exe => !_watchedExes.Contains(exe)).ToList())
            {
                _missingSinceByExe.Remove(staleExe);
            }

            updated = new HashSet<string>(_watchedExes, StringComparer.OrdinalIgnoreCase);
        }

        _logger.Info(
            "Watcher",
            updated.Count == 0
                ? "Updated watched executables: (none)."
                : $"Updated watched executables ({updated.Count}): {string.Join(", ", updated.OrderBy(x => x, StringComparer.OrdinalIgnoreCase))}");
    }

    public void Start()
    {
        ObjectDisposedException.ThrowIf(_disposed, this);

        lock (_sync)
        {
            if (_pollTask is not null)
            {
                return;
            }

            _cts = new CancellationTokenSource();
            CancellationToken token = _cts.Token;
            _pollTask = Task.Run(() => PollLoopAsync(token), token);
        }

        _logger.Info("Watcher", $"ProcessWatcher started (poll={_pollInterval.TotalSeconds:0.#}s, exitDebounce={_exitDebounce.TotalSeconds:0.#}s).");
    }

    public void Stop()
    {
        Task? taskToWait;
        lock (_sync)
        {
            if (_cts is null)
            {
                return;
            }

            _cts.Cancel();
            taskToWait = _pollTask;
            _cts = null;
            _pollTask = null;
        }

        try
        {
            taskToWait?.Wait(TimeSpan.FromSeconds(2));
        }
        catch
        {
            // Ignore task cancellation exceptions during shutdown.
        }

        _logger.Info("Watcher", "ProcessWatcher stopped.");
    }

    public void PollOnce()
    {
        lock (_sync)
        {
            if (_watchedExes.Count == 0)
            {
                _runningWatchedExes.Clear();
                _missingSinceByExe.Clear();
                return;
            }
        }

        IReadOnlyCollection<string> runningProcesses;
        try
        {
            runningProcesses = _runningProcessNamesProvider();
        }
        catch (Exception ex)
        {
            _logger.Error("Watcher", "Failed to enumerate running processes during poll.", ex);
            return;
        }

        var runningSet = runningProcesses as HashSet<string>
            ?? new HashSet<string>(runningProcesses, StringComparer.OrdinalIgnoreCase);

        var startedExes = new List<string>();
        var exitedExes = new List<string>();
        var missingStartedExes = new List<string>();
        var recoveredBeforeDebounceExes = new List<string>();
        DateTimeOffset now = _clock();

        lock (_sync)
        {
            foreach (string trackedExe in _runningWatchedExes.ToList())
            {
                if (!_watchedExes.Contains(trackedExe))
                {
                    _runningWatchedExes.Remove(trackedExe);
                    _missingSinceByExe.Remove(trackedExe);
                    continue;
                }

                if (runningSet.Contains(trackedExe))
                {
                    if (_missingSinceByExe.Remove(trackedExe))
                    {
                        recoveredBeforeDebounceExes.Add(trackedExe);
                    }
                }
                else
                {
                    if (!_missingSinceByExe.TryGetValue(trackedExe, out DateTimeOffset missingSince))
                    {
                        missingSince = now;
                        _missingSinceByExe[trackedExe] = missingSince;
                        missingStartedExes.Add(trackedExe);
                    }

                    if (now - missingSince >= _exitDebounce)
                    {
                        _runningWatchedExes.Remove(trackedExe);
                        _missingSinceByExe.Remove(trackedExe);
                        missingStartedExes.Remove(trackedExe);
                        exitedExes.Add(trackedExe);
                    }
                }
            }

            foreach (string watchedExe in _watchedExes.OrderBy(x => x, StringComparer.OrdinalIgnoreCase))
            {
                if (!_runningWatchedExes.Contains(watchedExe) && runningSet.Contains(watchedExe))
                {
                    _runningWatchedExes.Add(watchedExe);
                    _missingSinceByExe.Remove(watchedExe);
                    startedExes.Add(watchedExe);
                }
            }
        }

        foreach (string exe in recoveredBeforeDebounceExes)
        {
            _logger.Info("Watcher", $"Process '{exe}' reappeared before exit debounce elapsed.");
        }

        foreach (string exe in missingStartedExes)
        {
            _logger.Info("Watcher", $"Process '{exe}' is no longer running; starting {_exitDebounce.TotalSeconds:0.#}s exit debounce.");
        }

        foreach (string exe in exitedExes)
        {
            _logger.Info("Watcher", $"Confirmed exit for '{exe}'.");
            ProfileProcessExited?.Invoke(this, exe);
        }

        foreach (string exe in startedExes)
        {
            _logger.Info("Watcher", $"Detected launch of watched executable '{exe}'.");
            ProfileProcessStarted?.Invoke(this, exe);
        }
    }

    public IReadOnlyList<RunningAppInfo> GetRunningWindowedApps()
    {
        var results = new List<RunningAppInfo>();
        var seenExes = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        EnumWindows((hwnd, _) =>
        {
            if (!IsWindowVisible(hwnd))
            {
                return true;
            }

            int titleLength = GetWindowTextLengthW(hwnd);
            if (titleLength <= 0)
            {
                return true;
            }

            var titleBuilder = new StringBuilder(titleLength + 1);
            if (GetWindowTextW(hwnd, titleBuilder, titleBuilder.Capacity) <= 0)
            {
                return true;
            }

            string title = titleBuilder.ToString().Trim();
            if (string.IsNullOrWhiteSpace(title))
            {
                return true;
            }

            GetWindowThreadProcessId(hwnd, out uint pid);
            if (pid == 0)
            {
                return true;
            }

            try
            {
                using Process proc = Process.GetProcessById((int)pid);
                string exeName = proc.ProcessName.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)
                    ? proc.ProcessName
                    : $"{proc.ProcessName}.exe";

                if (ExcludedWindowExes.Contains(exeName) || NativeEngineService.CheckProtectedExecutable(exeName))
                {
                    return true;
                }

                if (seenExes.Add(exeName))
                {
                    results.Add(new RunningAppInfo(exeName, title, (int)pid));
                }
            }
            catch
            {
                // Process exited or access denied (elevated/system process).
            }

            return true;
        }, IntPtr.Zero);

        return results.OrderBy(app => app.WindowTitle, StringComparer.OrdinalIgnoreCase).ToList();
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        _disposed = true;
        Stop();
    }

    private async Task PollLoopAsync(CancellationToken token)
    {
        using var timer = new PeriodicTimer(_pollInterval);
        try
        {
            SafePollOnce();
            while (await timer.WaitForNextTickAsync(token).ConfigureAwait(false))
            {
                SafePollOnce();
            }
        }
        catch (OperationCanceledException)
        {
            // Normal cancellation on Stop().
        }
    }

    private void SafePollOnce()
    {
        try
        {
            PollOnce();
        }
        catch (Exception ex) when (ex is not OperationCanceledException)
        {
            _logger.Error("Watcher", "Unhandled error in ProcessWatcher poll tick.", ex);
        }
    }

    private static IReadOnlyCollection<string> GetRunningProcessExeNames()
    {
        if (OperatingSystem.IsWindows() && TryGetProcessNamesViaToolhelp(out HashSet<string> fastNames))
        {
            return fastNames;
        }

        var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (Process proc in Process.GetProcesses())
        {
            try
            {
                if (!string.IsNullOrWhiteSpace(proc.ProcessName))
                {
                    names.Add($"{proc.ProcessName}.exe");
                }
            }
            catch
            {
                // Ignore transient errors.
            }
            finally
            {
                proc.Dispose();
            }
        }

        return names;
    }

    private static bool TryGetProcessNamesViaToolhelp(out HashSet<string> names)
    {
        names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        nint snapshot = CreateToolhelp32Snapshot(Th32csSnapProcess, 0u);
        if (snapshot == 0 || snapshot == -1)
        {
            return false;
        }

        try
        {
            var entry = new ProcessEntry32W
            {
                dwSize = (uint)Marshal.SizeOf<ProcessEntry32W>()
            };

            if (!Process32FirstW(snapshot, ref entry))
            {
                return false;
            }

            do
            {
                if (!string.IsNullOrWhiteSpace(entry.szExeFile))
                {
                    string exe = entry.szExeFile.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)
                        ? entry.szExeFile
                        : $"{entry.szExeFile}.exe";
                    names.Add(exe);
                }
            }
            while (Process32NextW(snapshot, ref entry));

            return names.Count > 0;
        }
        finally
        {
            CloseHandle(snapshot);
        }
    }

    private const uint Th32csSnapProcess = 0x00000002u;

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct ProcessEntry32W
    {
        public uint dwSize;
        public uint cntUsage;
        public uint th32ProcessID;
        public nint th32DefaultHeapID;
        public uint th32ModuleID;
        public uint cntThreads;
        public uint th32ParentProcessID;
        public int pcPriClassBase;
        public uint dwFlags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)]
        public string szExeFile;
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern nint CreateToolhelp32Snapshot(uint dwFlags, uint th32ProcessID);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool Process32FirstW(nint hSnapshot, ref ProcessEntry32W lppe);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool Process32NextW(nint hSnapshot, ref ProcessEntry32W lppe);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CloseHandle(nint hObject);

    private delegate bool EnumWindowsProc(IntPtr hwnd, IntPtr lParam);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool IsWindowVisible(IntPtr hwnd);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetWindowTextLengthW(IntPtr hwnd);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetWindowTextW(IntPtr hwnd, StringBuilder lpString, int nMaxCount);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint lpdwProcessId);
}
