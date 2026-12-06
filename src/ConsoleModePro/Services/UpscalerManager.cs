using System.IO;
using System.Security.Cryptography;
using System.Text.Json;
using ConsoleModePro.Models;
using ConsoleModePro.Services.Interfaces;

namespace ConsoleModePro.Services;

public sealed class UpscalerManager : IUpscalerManager
{
    public const string ManifestFileName = ".consolemode-upscaler-manifest.json";
    public const string BackupSuffix = ".cmpro.orig";
    public const string FidelityFxUpscalerDllName = "amd_fidelityfx_upscaler_dx12.dll";
    private const int MaxScanDepth = 3;

    private static readonly JsonSerializerOptions JsonOptions = new() { WriteIndented = true };

    private static readonly string[] AntiCheatTokens =
    [
        "easyanticheat",
        "battleye",
        "beservice",
        "beclient",
        "gameguard",
        "pnkbstr",
        "xigncode",
        "vgk",
        "vgc",
        "equ8",
        "anticheat"
    ];

    private static readonly string[] OptionalOptiScalerFiles =
    [
        "OptiScaler.ini",
        "nvngx_dlssg.dll",
        "dlssg_to_fsr3_amd_is_better.dll",
        "fakenvapi.dll"
    ];

    private readonly IAppLogger _logger;
    private readonly Func<bool> _amdDriverFsr4Probe;

    public UpscalerManager(IAppLogger? logger = null, Func<bool>? amdDriverFsr4Probe = null)
    {
        _logger = logger ?? NullAppLogger.Instance;
        _amdDriverFsr4Probe = amdDriverFsr4Probe ?? ProbeSystemAmdFsr4Driver;
    }

    public GameUpscalerInspection InspectGame(GameProfile profile)
    {
        bool amdFsr4 = _amdDriverFsr4Probe();
        string? gameDir = GetValidGameDirectory(profile);
        if (string.IsNullOrEmpty(gameDir))
        {
            string driverNote = amdFsr4
                ? "AMD FSR 4.1 driver detected."
                : "No AMD FSR 4.1 driver file found.";
            return new GameUpscalerInspection(
                false,
                string.Empty,
                amdFsr4,
                string.Empty,
                false,
                false,
                false,
                [],
                false,
                $"Locate the game's .exe first to check upscaler files ({driverNote}).");
        }

        string upscalerDll = string.Empty;
        string altFfxDll = string.Empty;
        bool hasDlss = false;
        bool hasXeSs = false;
        bool optiInstalled = false;
        List<string> antiCheat = [];
        HashSet<string> antiCheatSeen = new(StringComparer.OrdinalIgnoreCase);

        foreach (string filePath in EnumerateFilesBounded(gameDir, MaxScanDepth))
        {
            string name = Path.GetFileName(filePath);
            if (name.EndsWith(BackupSuffix, StringComparison.OrdinalIgnoreCase) ||
                string.Equals(name, ManifestFileName, StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }

            if (string.Equals(name, FidelityFxUpscalerDllName, StringComparison.OrdinalIgnoreCase))
            {
                if (string.IsNullOrEmpty(upscalerDll) || filePath.Length < upscalerDll.Length)
                {
                    upscalerDll = filePath;
                }
            }
            else if (string.Equals(name, "amd_fidelityfx_dx12.dll", StringComparison.OrdinalIgnoreCase) ||
                     string.Equals(name, "amd_fidelityfx_loader_dx12.dll", StringComparison.OrdinalIgnoreCase))
            {
                if (string.IsNullOrEmpty(altFfxDll) || filePath.Length < altFfxDll.Length)
                {
                    altFfxDll = filePath;
                }
            }
            else if (string.Equals(name, "nvngx_dlss.dll", StringComparison.OrdinalIgnoreCase))
            {
                hasDlss = true;
            }
            else if (string.Equals(name, "libxess.dll", StringComparison.OrdinalIgnoreCase))
            {
                hasXeSs = true;
            }
            else if (string.Equals(name, "OptiScaler.ini", StringComparison.OrdinalIgnoreCase) ||
                     string.Equals(name, "OptiScaler.dll", StringComparison.OrdinalIgnoreCase))
            {
                optiInstalled = true;
            }

            string rel = Path.GetRelativePath(gameDir, filePath);
            if (ContainsAntiCheatToken(rel) && antiCheatSeen.Add(rel))
            {
                antiCheat.Add(rel);
            }
        }

        string manifestPath = Path.Combine(gameDir, ManifestFileName);
        bool hasManagedDeployment = File.Exists(manifestPath);
        if (hasManagedDeployment && TryLoadManifest(manifestPath) is { OptiScalerDeployed: true })
        {
            optiInstalled = true;
        }

        string nativeFfx = !string.IsNullOrEmpty(upscalerDll) ? upscalerDll : altFfxDll;
        string summary = BuildSummary(
            amdFsr4,
            !string.IsNullOrEmpty(nativeFfx),
            hasDlss,
            hasXeSs,
            optiInstalled,
            antiCheat,
            hasManagedDeployment);

        return new GameUpscalerInspection(
            true,
            gameDir,
            amdFsr4,
            nativeFfx,
            hasDlss,
            hasXeSs,
            optiInstalled,
            antiCheat,
            hasManagedDeployment,
            summary);
    }

    public string? ResolveOverrideDllPath(GameProfile profile, GlobalSettings global)
    {
        if (profile.Fsr4OverrideVariant == Fsr4OverrideVariant.None)
        {
            return null;
        }

        if (profile.Fsr4OverrideVariant == Fsr4OverrideVariant.CustomFile)
        {
            return !string.IsNullOrWhiteSpace(profile.CustomFsr4DllPath) &&
                   File.Exists(profile.CustomFsr4DllPath) &&
                   profile.CustomFsr4DllPath.EndsWith(".dll", StringComparison.OrdinalIgnoreCase)
                ? profile.CustomFsr4DllPath
                : null;
        }

        if (string.IsNullOrWhiteSpace(global.Fsr4OverrideLibraryDirectory) ||
            !Directory.Exists(global.Fsr4OverrideLibraryDirectory))
        {
            return null;
        }

        string root = global.Fsr4OverrideLibraryDirectory;
        List<string> candidates = EnumerateFilesBounded(root, MaxScanDepth)
            .Where(p => string.Equals(Path.GetFileName(p), FidelityFxUpscalerDllName, StringComparison.OrdinalIgnoreCase))
            .ToList();

        foreach (string candidate in candidates)
        {
            string relDir = Path.GetDirectoryName(Path.GetRelativePath(root, candidate)) ?? string.Empty;
            if (MatchesVariantFolder(relDir, profile.Fsr4OverrideVariant))
            {
                return candidate;
            }
        }

        return null;
    }

    public UpscalerActionResult ApplyToGame(GameProfile profile, GlobalSettings global)
    {
        if (profile is null)
        {
            return new UpscalerActionResult(false, "Select a game profile first.");
        }

        string exeName = NativeEngineService.NormalizeExeName(profile.ExeName);
        if (NativeEngineService.CheckProtectedExecutable(exeName))
        {
            return new UpscalerActionResult(false, $"Blocked: '{exeName}' cannot be modified.");
        }

        string? gameDir = GetValidGameDirectory(profile);
        if (string.IsNullOrEmpty(gameDir))
        {
            return new UpscalerActionResult(false, "Locate the game's .exe first before applying FSR 4 files.");
        }

        if (!profile.EnableOptiScaler && profile.Fsr4OverrideVariant == Fsr4OverrideVariant.None)
        {
            return new UpscalerActionResult(false, "Turn on OptiScaler or select an FSR 4 speed profile first.");
        }

        GameUpscalerInspection inspection = InspectGame(profile);
        if (inspection.DetectedAntiCheatFiles.Count > 0)
        {
            string sample = string.Join(", ", inspection.DetectedAntiCheatFiles.Take(2));
            return new UpscalerActionResult(
                false,
                $"Blocked: anti-cheat files were found in this game folder ({sample}). Only use FSR 4 / OptiScaler in offline or single-player games.");
        }

        string? optiSourceDir = null;
        string? optiMainSourceFile = null;
        if (profile.EnableOptiScaler)
        {
            if (string.IsNullOrWhiteSpace(global.OptiScalerLibraryDirectory) ||
                !Directory.Exists(global.OptiScalerLibraryDirectory))
            {
                return new UpscalerActionResult(false, "Choose your downloaded OptiScaler folder first.");
            }

            (string? resolvedOptiDir, string? mainFile) = ResolveOptiScalerSource(global.OptiScalerLibraryDirectory);
            optiSourceDir = resolvedOptiDir;
            optiMainSourceFile = mainFile;
            if (optiSourceDir is null || optiMainSourceFile is null)
            {
                return new UpscalerActionResult(
                    false,
                    $"Could not find OptiScaler.dll (or dxgi.dll) in '{global.OptiScalerLibraryDirectory}'.");
            }
        }

        string? overrideDllSource = null;
        if (profile.Fsr4OverrideVariant != Fsr4OverrideVariant.None)
        {
            overrideDllSource = ResolveOverrideDllPath(profile, global);
            if (string.IsNullOrEmpty(overrideDllSource))
            {
                return new UpscalerActionResult(
                    false,
                    profile.Fsr4OverrideVariant == Fsr4OverrideVariant.CustomFile
                        ? "Custom FSR 4 DLL file was not found."
                        : "Could not find matching RX 6000 shader override DLL in your FSR 4 Overrides folder.");
            }
        }

        if (inspection.HasManagedDeployment)
        {
            UpscalerActionResult restore = RestoreGame(profile);
            if (!restore.Succeeded)
            {
                return restore;
            }
            inspection = InspectGame(profile);
        }

        var manifest = new UpscalerDeploymentManifest
        {
            InstalledAtUtc = DateTime.UtcNow,
            OptiScalerDeployed = profile.EnableOptiScaler,
            OverrideVariant = profile.Fsr4OverrideVariant
        };

        try
        {
            if (profile.EnableOptiScaler && optiSourceDir is not null && optiMainSourceFile is not null)
            {
                DeployFileWithBackup(optiMainSourceFile, Path.Combine(gameDir, "dxgi.dll"), gameDir, manifest);

                bool copiedIni = false;
                foreach (string optionalFile in OptionalOptiScalerFiles)
                {
                    string src = Path.Combine(optiSourceDir, optionalFile);
                    if (File.Exists(src))
                    {
                        DeployFileWithBackup(src, Path.Combine(gameDir, optionalFile), gameDir, manifest);
                        if (string.Equals(optionalFile, "OptiScaler.ini", StringComparison.OrdinalIgnoreCase))
                        {
                            copiedIni = true;
                        }
                    }
                }

                string targetIni = Path.Combine(gameDir, "OptiScaler.ini");
                if (!copiedIni && !File.Exists(targetIni))
                {
                    const string defaultIni = "[Upscalers]\r\nDx12Upscaler=fsr31\r\n[FSR]\r\nFsr4Update=true\r\n";
                    File.WriteAllText(targetIni, defaultIni);
                    manifest.Files.Add(new UpscalerManagedFileEntry
                    {
                        RelativePath = "OptiScaler.ini",
                        HadOriginal = false,
                        DeployedSha256 = ComputeSha256Hex(targetIni)
                    });
                }
            }

            if (!string.IsNullOrEmpty(overrideDllSource))
            {
                string targetOverridePath =
                    !string.IsNullOrEmpty(inspection.NativeFidelityFxDllPath) &&
                    string.Equals(
                        Path.GetFileName(inspection.NativeFidelityFxDllPath),
                        FidelityFxUpscalerDllName,
                        StringComparison.OrdinalIgnoreCase)
                        ? inspection.NativeFidelityFxDllPath
                        : Path.Combine(gameDir, FidelityFxUpscalerDllName);

                DeployFileWithBackup(overrideDllSource, targetOverridePath, gameDir, manifest);
            }

            string manifestPath = Path.Combine(gameDir, ManifestFileName);
            string tmpPath = manifestPath + ".tmp";
            File.WriteAllText(tmpPath, JsonSerializer.Serialize(manifest, JsonOptions));
            File.Move(tmpPath, manifestPath, overwrite: true);

            _logger.Info("Upscaler", $"Applied FSR 4 settings ({manifest.Files.Count} file(s)) to {profile.DisplayName}.");
            return new UpscalerActionResult(true, $"Applied FSR 4 settings ({manifest.Files.Count} file(s)) cleanly with backup.");
        }
        catch (Exception ex)
        {
            _logger.Error("Upscaler", $"Failed while applying FSR 4 files for {profile.DisplayName}.", ex);
            return new UpscalerActionResult(false, $"Could not apply FSR 4 files: {ex.Message}");
        }
    }

    public UpscalerActionResult RestoreGame(GameProfile profile)
    {
        string? gameDir = GetValidGameDirectory(profile);
        if (string.IsNullOrEmpty(gameDir))
        {
            return new UpscalerActionResult(false, "Locate the game's .exe first before restoring files.");
        }

        string manifestPath = Path.Combine(gameDir, ManifestFileName);
        if (!File.Exists(manifestPath))
        {
            return new UpscalerActionResult(true, "No ConsoleMode Pro FSR 4 changes found in this game folder.");
        }

        UpscalerDeploymentManifest? manifest = TryLoadManifest(manifestPath);
        if (manifest is null)
        {
            return new UpscalerActionResult(false, "Saved backup manifest could not be read.");
        }

        try
        {
            string normalizedRoot = Path.GetFullPath(gameDir)
                .TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar) + Path.DirectorySeparatorChar;

            for (int i = manifest.Files.Count - 1; i >= 0; i--)
            {
                UpscalerManagedFileEntry entry = manifest.Files[i];
                string targetPath = Path.GetFullPath(Path.Combine(gameDir, entry.RelativePath));
                if (!targetPath.StartsWith(normalizedRoot, StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }

                if (entry.HadOriginal && !string.IsNullOrWhiteSpace(entry.BackupRelativePath))
                {
                    string backupPath = Path.GetFullPath(Path.Combine(gameDir, entry.BackupRelativePath));
                    if (backupPath.StartsWith(normalizedRoot, StringComparison.OrdinalIgnoreCase) &&
                        File.Exists(backupPath))
                    {
                        File.Copy(backupPath, targetPath, overwrite: true);
                        File.Delete(backupPath);
                    }
                }
                else if (File.Exists(targetPath) && !string.IsNullOrWhiteSpace(entry.DeployedSha256))
                {
                    string currentSha = ComputeSha256Hex(targetPath);
                    if (string.Equals(currentSha, entry.DeployedSha256, StringComparison.OrdinalIgnoreCase))
                    {
                        File.Delete(targetPath);
                    }
                }
            }

            File.Delete(manifestPath);
            _logger.Info("Upscaler", $"Restored original upscaler files for {profile.DisplayName}.");
            return new UpscalerActionResult(true, $"Restored original files for {profile.DisplayName}.");
        }
        catch (Exception ex)
        {
            _logger.Error("Upscaler", $"Failed restoring files for {profile.DisplayName}.", ex);
            return new UpscalerActionResult(false, $"Could not restore all files: {ex.Message}");
        }
    }

    private static bool ProbeSystemAmdFsr4Driver()
    {
        try
        {
            string sysDir = Environment.GetFolderPath(Environment.SpecialFolder.System);
            return !string.IsNullOrEmpty(sysDir) && File.Exists(Path.Combine(sysDir, "amdxcffx64.dll"));
        }
        catch
        {
            return false;
        }
    }

    private static string? GetValidGameDirectory(GameProfile? profile)
    {
        if (profile is null || string.IsNullOrWhiteSpace(profile.ExePath))
        {
            return null;
        }

        string? dir = Path.GetDirectoryName(profile.ExePath);
        return !string.IsNullOrEmpty(dir) && Directory.Exists(dir) ? dir : null;
    }

    private static bool ContainsAntiCheatToken(string relativePath)
    {
        foreach (string token in AntiCheatTokens)
        {
            if (relativePath.Contains(token, StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }
        }
        return false;
    }

    private static bool MatchesVariantFolder(string relDir, Fsr4OverrideVariant variant)
    {
        bool isLite = relDir.Contains("4.1.2l", StringComparison.OrdinalIgnoreCase) ||
                      relDir.Contains("lite", StringComparison.OrdinalIgnoreCase);
        bool isExact = relDir.Contains("exact", StringComparison.OrdinalIgnoreCase);
        bool isLossy = relDir.Contains("lossy", StringComparison.OrdinalIgnoreCase);

        return variant switch
        {
            Fsr4OverrideVariant.R2Exact => isExact && !isLite,
            Fsr4OverrideVariant.R2Lossy => isLossy && !isLite,
            Fsr4OverrideVariant.LiteExact => isExact && isLite,
            Fsr4OverrideVariant.LiteLossy => isLossy && isLite,
            _ => false
        };
    }

    private static string BuildSummary(
        bool amdDriverFsr4,
        bool hasNativeFfx,
        bool hasDlss,
        bool hasXeSs,
        bool optiInstalled,
        List<string> antiCheat,
        bool hasManaged)
    {
        if (antiCheat.Count > 0)
        {
            return $"Warning: Anti-cheat detected ({string.Join(", ", antiCheat.Take(2))}). Do not use DLL mods online.";
        }

        List<string> detected = [];
        if (hasNativeFfx) detected.Add("FSR 3.1/4 DLL");
        if (hasDlss) detected.Add("DLSS");
        if (hasXeSs) detected.Add("XeSS");
        string upscalerText = detected.Count > 0 ? $"Found: {string.Join(", ", detected)}" : "No game upscaler DLL found";

        string driverText = amdDriverFsr4 ? "AMD FSR 4.1 driver ready" : "AMD FSR 4.1 driver not detected";
        string statusText = hasManaged
            ? "Managed FSR 4 active (backup saved)"
            : (optiInstalled ? "OptiScaler detected" : "Ready to configure");

        return $"{driverText} • {upscalerText} • {statusText}";
    }

    private static IEnumerable<string> EnumerateFilesBounded(string rootDir, int maxDepth)
    {
        var stack = new Stack<(string Dir, int Depth)>();
        stack.Push((rootDir, 0));

        while (stack.Count > 0)
        {
            (string currentDir, int depth) = stack.Pop();

            string[] files = [];
            try
            {
                files = Directory.GetFiles(currentDir);
            }
            catch
            {
                // Skip unreadable folders cleanly.
            }

            foreach (string file in files)
            {
                yield return file;
            }

            if (depth >= maxDepth)
            {
                continue;
            }

            string[] subDirs = [];
            try
            {
                subDirs = Directory.GetDirectories(currentDir);
            }
            catch
            {
                // Skip unreadable subdirectories cleanly.
            }

            foreach (string sub in subDirs)
            {
                stack.Push((sub, depth + 1));
            }
        }
    }

    private static void DeployFileWithBackup(
        string sourcePath,
        string targetPath,
        string gameDir,
        UpscalerDeploymentManifest manifest)
    {
        string? parent = Path.GetDirectoryName(targetPath);
        if (!string.IsNullOrEmpty(parent))
        {
            Directory.CreateDirectory(parent);
        }

        string relTarget = Path.GetRelativePath(gameDir, targetPath);
        bool hadOriginal = File.Exists(targetPath);
        string backupRel = string.Empty;
        string originalSha = string.Empty;

        if (hadOriginal)
        {
            string backupPath = targetPath + BackupSuffix;
            if (!File.Exists(backupPath))
            {
                File.Copy(targetPath, backupPath, overwrite: false);
            }
            backupRel = Path.GetRelativePath(gameDir, backupPath);
            originalSha = ComputeSha256Hex(backupPath);
        }

        File.Copy(sourcePath, targetPath, overwrite: true);

        manifest.Files.Add(new UpscalerManagedFileEntry
        {
            RelativePath = relTarget,
            DeployedSha256 = ComputeSha256Hex(targetPath),
            HadOriginal = hadOriginal,
            BackupRelativePath = backupRel,
            OriginalSha256 = originalSha
        });
    }

    private static string ComputeSha256Hex(string filePath)
    {
        using FileStream stream = File.OpenRead(filePath);
        byte[] hash = SHA256.HashData(stream);
        return Convert.ToHexString(hash);
    }

    private static UpscalerDeploymentManifest? TryLoadManifest(string manifestPath)
    {
        try
        {
            string json = File.ReadAllText(manifestPath);
            return JsonSerializer.Deserialize<UpscalerDeploymentManifest>(json, JsonOptions);
        }
        catch
        {
            return null;
        }
    }

    private static (string? SourceDir, string? MainDllPath) ResolveOptiScalerSource(string libraryDir)
    {
        string dllRoot = Path.Combine(libraryDir, "OptiScaler.dll");
        if (File.Exists(dllRoot))
        {
            return (libraryDir, dllRoot);
        }

        string dxgiRoot = Path.Combine(libraryDir, "dxgi.dll");
        if (File.Exists(dxgiRoot))
        {
            return (libraryDir, dxgiRoot);
        }

        List<string> nested = EnumerateFilesBounded(libraryDir, 2)
            .Where(p => string.Equals(Path.GetFileName(p), "OptiScaler.dll", StringComparison.OrdinalIgnoreCase) ||
                        string.Equals(Path.GetFileName(p), "dxgi.dll", StringComparison.OrdinalIgnoreCase))
            .OrderBy(p => p.Length)
            .ToList();

        if (nested.Count == 0)
        {
            return (null, null);
        }

        return (Path.GetDirectoryName(nested[0]), nested[0]);
    }
}
