using System.Diagnostics;
using System.IO;
using ConsoleModePro.Models;
using ConsoleModePro.Services.Interfaces;

namespace ConsoleModePro.Services;

public sealed class GameLauncher : IGameLauncher
{
    private readonly IAppLogger _logger;

    public GameLauncher(IAppLogger? logger = null)
    {
        _logger = logger ?? NullAppLogger.Instance;
    }

    /// <summary>
    /// Validates a profile's executable path without touching the file system beyond an existence probe.
    /// </summary>
    public static (bool IsValid, string Message) ValidateLaunchPath(
        GameProfile profile,
        Func<string, bool> fileExists)
    {
        if (string.IsNullOrWhiteSpace(profile.ExePath))
        {
            return (false, "No game path set. Use 'Set Game Path…' to enable Launch & Inject.");
        }

        string exeName = NativeEngineService.NormalizeExeName(profile.ExeName);
        if (NativeEngineService.CheckProtectedExecutable(exeName) ||
            NativeEngineService.CheckProtectedExecutable(Path.GetFileName(profile.ExePath)))
        {
            return (false, $"'{exeName}' is protected and cannot be launched by ConsoleMode Pro.");
        }

        if (!string.Equals(Path.GetFileName(profile.ExePath), exeName, StringComparison.OrdinalIgnoreCase))
        {
            return (false, $"Game path '{Path.GetFileName(profile.ExePath)}' does not match profile executable '{exeName}'.");
        }

        if (!fileExists(profile.ExePath))
        {
            return (false, $"Game executable not found at '{profile.ExePath}'.");
        }

        return (true, "Game executable found.");
    }

    public GameLaunchResult Launch(GameProfile profile)
    {
        (bool isValid, string message) = ValidateLaunchPath(profile, File.Exists);
        if (!isValid)
        {
            return new GameLaunchResult(false, 0, message);
        }

        try
        {
            var startInfo = new ProcessStartInfo
            {
                FileName = profile.ExePath,
                WorkingDirectory = Path.GetDirectoryName(profile.ExePath) ?? string.Empty,
                UseShellExecute = true
            };

            using Process? proc = Process.Start(startInfo);
            int pid = 0;
            try
            {
                pid = proc?.Id ?? 0;
            }
            catch (InvalidOperationException)
            {
                // Process may have exited immediately (e.g. launcher stubs that re-spawn via Steam).
            }

            _logger.Info("Launcher", $"Launched '{profile.ExePath}' (PID {pid}).");
            return new GameLaunchResult(true, pid, $"Launched {profile.DisplayName}.");
        }
        catch (Exception ex)
        {
            _logger.Error("Launcher", $"Failed to launch '{profile.ExePath}'.", ex);
            return new GameLaunchResult(false, 0, $"Failed to launch: {ex.Message}");
        }
    }

    public bool IsProcessRunning(string exeName)
    {
        string normalized = NativeEngineService.NormalizeExeName(exeName);
        if (string.IsNullOrWhiteSpace(normalized))
        {
            return false;
        }

        Process[] procs = [];
        try
        {
            procs = Process.GetProcessesByName(Path.GetFileNameWithoutExtension(normalized));
            return procs.Length > 0;
        }
        catch
        {
            return false;
        }
        finally
        {
            foreach (Process p in procs)
            {
                p.Dispose();
            }
        }
    }
}
