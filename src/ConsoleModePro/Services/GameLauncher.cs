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

    public static bool IsValidSteamAppId(string? appId) =>
        !string.IsNullOrWhiteSpace(appId) && appId.Trim().All(char.IsAsciiDigit);

    /// <summary>
    /// Validates a profile's executable path or Steam App ID without touching the file system beyond an existence probe.
    /// </summary>
    public static (bool IsValid, string Message) ValidateLaunchPath(
        GameProfile profile,
        Func<string, bool> fileExists)
    {
        string exeName = NativeEngineService.NormalizeExeName(profile.ExeName);
        if (NativeEngineService.CheckProtectedExecutable(exeName) ||
            (!string.IsNullOrWhiteSpace(profile.ExePath) &&
             NativeEngineService.CheckProtectedExecutable(Path.GetFileName(profile.ExePath))))
        {
            return (false, $"'{exeName}' is protected and cannot be launched by ConsoleMode Pro.");
        }

        if (IsValidSteamAppId(profile.SteamAppId))
        {
            string appId = profile.SteamAppId.Trim();
            if (!string.IsNullOrWhiteSpace(profile.ExePath))
            {
                if (!string.Equals(Path.GetFileName(profile.ExePath), exeName, StringComparison.OrdinalIgnoreCase))
                {
                    return (false, $"Game path '{Path.GetFileName(profile.ExePath)}' does not match profile executable '{exeName}'.");
                }

                if (!fileExists(profile.ExePath))
                {
                    return (false, $"Game executable not found at '{profile.ExePath}'.");
                }

                return (true, $"Game found — launches via Steam (App {appId}).");
            }

            return (true, $"Launches via Steam (App {appId}).");
        }

        if (string.IsNullOrWhiteSpace(profile.ExePath))
        {
            return (false, "No game path set. Use 'Locate Game…' or add via Steam to enable Launch Game.");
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

        if (IsValidSteamAppId(profile.SteamAppId))
        {
            string appId = profile.SteamAppId.Trim();
            string steamUri = $"steam://rungameid/{appId}";
            try
            {
                Process.Start(new ProcessStartInfo
                {
                    FileName = steamUri,
                    UseShellExecute = true
                })?.Dispose();

                _logger.Info("Launcher", $"Launching '{profile.DisplayName}' via '{steamUri}'.");
                return new GameLaunchResult(true, 0, $"Launching {profile.DisplayName} via Steam...");
            }
            catch (Exception ex)
            {
                _logger.Error("Launcher", $"Failed to launch '{steamUri}'.", ex);
                return new GameLaunchResult(false, 0, $"Failed to launch via Steam: {ex.Message}");
            }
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
