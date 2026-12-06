using System.IO;
using ConsoleModePro.Models;
using ConsoleModePro.Services;
using Xunit;

namespace ConsoleModePro.Tests;

public sealed class UpscalerManagerTests : IDisposable
{
    private readonly string _tempRoot;

    public UpscalerManagerTests()
    {
        _tempRoot = Path.Combine(Path.GetTempPath(), $"cmpro-upscaler-{Guid.NewGuid():N}");
        Directory.CreateDirectory(_tempRoot);
    }

    public void Dispose()
    {
        try
        {
            if (Directory.Exists(_tempRoot))
            {
                Directory.Delete(_tempRoot, recursive: true);
            }
        }
        catch
        {
            // Ignore temp cleanup failure on locked handle.
        }
    }

    private string CreateSubDir(params string[] parts)
    {
        string path = Path.Combine([_tempRoot, .. parts]);
        Directory.CreateDirectory(path);
        return path;
    }

    [Fact]
    public void InspectGame_DetectsUpscalers_AndFlagsAntiCheat()
    {
        string gameDir = CreateSubDir("game_inspect");
        string exePath = Path.Combine(gameDir, "SinglePlayerGame.exe");
        File.WriteAllText(exePath, "exe");
        File.WriteAllText(Path.Combine(gameDir, "nvngx_dlss.dll"), "dlss");
        File.WriteAllText(Path.Combine(gameDir, "libxess.dll"), "xess");
        string binDir = CreateSubDir("game_inspect", "Engine", "Binaries");
        string ffxPath = Path.Combine(binDir, UpscalerManager.FidelityFxUpscalerDllName);
        File.WriteAllText(ffxPath, "orig-ffx");

        var manager = new UpscalerManager(amdDriverFsr4Probe: () => true);
        var profile = new GameProfile { ExeName = "SinglePlayerGame.exe", ExePath = exePath, DisplayName = "SP Game" };

        GameUpscalerInspection clean = manager.InspectGame(profile);
        Assert.True(clean.HasGameDirectory);
        Assert.True(clean.AmdDriverFsr4Detected);
        Assert.True(clean.HasDlssDll);
        Assert.True(clean.HasXeSsDll);
        Assert.Equal(ffxPath, clean.NativeFidelityFxDllPath);
        Assert.Empty(clean.DetectedAntiCheatFiles);

        string acDir = CreateSubDir("game_inspect", "EasyAntiCheat");
        File.WriteAllText(Path.Combine(acDir, "EasyAntiCheat_EOS.dll"), "eac");

        GameUpscalerInspection blocked = manager.InspectGame(profile);
        Assert.NotEmpty(blocked.DetectedAntiCheatFiles);
        Assert.Contains("Anti-cheat detected", blocked.Summary, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void ResolveOverrideDllPath_MatchesRx6000VariantsAndCustomDll()
    {
        string overridesRoot = CreateSubDir("fsr4_overrides");
        string r2Exact = Path.Combine(CreateSubDir("fsr4_overrides", "r2", "exact"), UpscalerManager.FidelityFxUpscalerDllName);
        string r2Lossy = Path.Combine(CreateSubDir("fsr4_overrides", "r2", "lossy"), UpscalerManager.FidelityFxUpscalerDllName);
        string liteExact = Path.Combine(CreateSubDir("fsr4_overrides", "4.1.2l", "exact"), UpscalerManager.FidelityFxUpscalerDllName);
        string liteLossy = Path.Combine(CreateSubDir("fsr4_overrides", "4.1.2l", "lossy"), UpscalerManager.FidelityFxUpscalerDllName);
        string customDll = Path.Combine(CreateSubDir("custom"), "custom_fsr4.dll");

        File.WriteAllText(r2Exact, "r2e");
        File.WriteAllText(r2Lossy, "r2l");
        File.WriteAllText(liteExact, "le");
        File.WriteAllText(liteLossy, "ll");
        File.WriteAllText(customDll, "custom");

        var global = new GlobalSettings { Fsr4OverrideLibraryDirectory = overridesRoot };
        var manager = new UpscalerManager(amdDriverFsr4Probe: () => true);
        var profile = new GameProfile { ExeName = "game.exe" };

        profile.Fsr4OverrideVariant = Fsr4OverrideVariant.R2Exact;
        Assert.Equal(r2Exact, manager.ResolveOverrideDllPath(profile, global));

        profile.Fsr4OverrideVariant = Fsr4OverrideVariant.R2Lossy;
        Assert.Equal(r2Lossy, manager.ResolveOverrideDllPath(profile, global));

        profile.Fsr4OverrideVariant = Fsr4OverrideVariant.LiteExact;
        Assert.Equal(liteExact, manager.ResolveOverrideDllPath(profile, global));

        profile.Fsr4OverrideVariant = Fsr4OverrideVariant.LiteLossy;
        Assert.Equal(liteLossy, manager.ResolveOverrideDllPath(profile, global));

        profile.Fsr4OverrideVariant = Fsr4OverrideVariant.CustomFile;
        profile.CustomFsr4DllPath = customDll;
        Assert.Equal(customDll, manager.ResolveOverrideDllPath(profile, global));
    }

    [Fact]
    public void ResolveOverrideDllPath_MatchesFlatUpstreamRx6000ArchiveLayout()
    {
        string archiveRoot = CreateSubDir("fsr4.1.2-cyboman-rx6000");
        string exact = Path.Combine(CreateSubDir("fsr4.1.2-cyboman-rx6000", "exact"), UpscalerManager.FidelityFxUpscalerDllName);
        string lossy = Path.Combine(CreateSubDir("fsr4.1.2-cyboman-rx6000", "lossy"), UpscalerManager.FidelityFxUpscalerDllName);
        string liteExact = Path.Combine(CreateSubDir("fsr4.1.2-cyboman-rx6000", "4.1.2l-exact"), UpscalerManager.FidelityFxUpscalerDllName);
        string liteLossy = Path.Combine(CreateSubDir("fsr4.1.2-cyboman-rx6000", "4.1.2l-lossy"), UpscalerManager.FidelityFxUpscalerDllName);

        File.WriteAllText(exact, "e");
        File.WriteAllText(lossy, "l");
        File.WriteAllText(liteExact, "le");
        File.WriteAllText(liteLossy, "ll");

        var global = new GlobalSettings { Fsr4OverrideLibraryDirectory = archiveRoot };
        var manager = new UpscalerManager(amdDriverFsr4Probe: () => true);
        var profile = new GameProfile { ExeName = "game.exe" };

        profile.Fsr4OverrideVariant = Fsr4OverrideVariant.R2Exact;
        Assert.Equal(exact, manager.ResolveOverrideDllPath(profile, global));

        profile.Fsr4OverrideVariant = Fsr4OverrideVariant.R2Lossy;
        Assert.Equal(lossy, manager.ResolveOverrideDllPath(profile, global));

        profile.Fsr4OverrideVariant = Fsr4OverrideVariant.LiteExact;
        Assert.Equal(liteExact, manager.ResolveOverrideDllPath(profile, global));

        profile.Fsr4OverrideVariant = Fsr4OverrideVariant.LiteLossy;
        Assert.Equal(liteLossy, manager.ResolveOverrideDllPath(profile, global));
    }

    [Fact]
    public void ApplyToGame_BlocksAntiCheatAndProtectedExecutables()
    {
        string gameDir = CreateSubDir("ac_game");
        string exePath = Path.Combine(gameDir, "acgame.exe");
        File.WriteAllText(exePath, "exe");
        File.WriteAllText(Path.Combine(CreateSubDir("ac_game", "BattlEye"), "BEClient_x64.dll"), "be");

        string optiDir = CreateSubDir("opti");
        File.WriteAllText(Path.Combine(optiDir, "OptiScaler.dll"), "opti");

        var manager = new UpscalerManager(amdDriverFsr4Probe: () => true);
        var global = new GlobalSettings { OptiScalerLibraryDirectory = optiDir };

        UpscalerActionResult acResult = manager.ApplyToGame(new GameProfile
        {
            ExeName = "acgame.exe",
            ExePath = exePath,
            DisplayName = "AC Game",
            EnableOptiScaler = true
        }, global);

        Assert.False(acResult.Succeeded);
        Assert.Contains("anti-cheat", acResult.Message, StringComparison.OrdinalIgnoreCase);
        Assert.False(File.Exists(Path.Combine(gameDir, "dxgi.dll")));

        UpscalerActionResult protectedResult = manager.ApplyToGame(new GameProfile
        {
            ExeName = "ConsoleModePro.exe",
            ExePath = Path.Combine(gameDir, "ConsoleModePro.exe"),
            EnableOptiScaler = true
        }, global);

        Assert.False(protectedResult.Succeeded);
    }

    [Fact]
    public void ApplyToGame_ReApply_AndRestoreGame_PreserveOriginalsAndRollBackCleanly()
    {
        string gameDir = CreateSubDir("sp_game");
        string exePath = Path.Combine(gameDir, "eldenring.exe");
        File.WriteAllText(exePath, "exe");

        string binDir = CreateSubDir("sp_game", "bin");
        string targetFfx = Path.Combine(binDir, UpscalerManager.FidelityFxUpscalerDllName);
        File.WriteAllText(targetFfx, "ORIG-FFX-BYTES");

        string optiDir = CreateSubDir("opti_lib");
        File.WriteAllText(Path.Combine(optiDir, "OptiScaler.dll"), "OPTISCALER-DLL");

        string overridesRoot = CreateSubDir("ovr_lib");
        File.WriteAllText(
            Path.Combine(CreateSubDir("ovr_lib", "r2", "lossy"), UpscalerManager.FidelityFxUpscalerDllName),
            "FSR4-R2-LOSSY");
        File.WriteAllText(
            Path.Combine(CreateSubDir("ovr_lib", "r2", "exact"), UpscalerManager.FidelityFxUpscalerDllName),
            "FSR4-R2-EXACT");

        var global = new GlobalSettings
        {
            OptiScalerLibraryDirectory = optiDir,
            Fsr4OverrideLibraryDirectory = overridesRoot
        };
        var profile = new GameProfile
        {
            ExeName = "eldenring.exe",
            ExePath = exePath,
            DisplayName = "Elden Ring",
            EnableOptiScaler = true,
            Fsr4OverrideVariant = Fsr4OverrideVariant.R2Lossy
        };
        var manager = new UpscalerManager(amdDriverFsr4Probe: () => true);

        UpscalerActionResult apply1 = manager.ApplyToGame(profile, global);
        Assert.True(apply1.Succeeded);
        Assert.Equal("OPTISCALER-DLL", File.ReadAllText(Path.Combine(gameDir, "dxgi.dll")));
        Assert.True(File.Exists(Path.Combine(gameDir, "OptiScaler.ini")));
        Assert.Contains("Fsr4Update=true", File.ReadAllText(Path.Combine(gameDir, "OptiScaler.ini")));
        Assert.Equal("FSR4-R2-LOSSY", File.ReadAllText(targetFfx));
        Assert.Equal("ORIG-FFX-BYTES", File.ReadAllText(targetFfx + UpscalerManager.BackupSuffix));
        Assert.True(File.Exists(Path.Combine(gameDir, UpscalerManager.ManifestFileName)));

        // Re-applying another variant must keep original backup intact!
        profile.Fsr4OverrideVariant = Fsr4OverrideVariant.R2Exact;
        UpscalerActionResult apply2 = manager.ApplyToGame(profile, global);
        Assert.True(apply2.Succeeded);
        Assert.Equal("FSR4-R2-EXACT", File.ReadAllText(targetFfx));
        Assert.Equal("ORIG-FFX-BYTES", File.ReadAllText(targetFfx + UpscalerManager.BackupSuffix));

        // Restore rolls back original DLL and cleans added OptiScaler/manifest/backup files.
        UpscalerActionResult restore = manager.RestoreGame(profile);
        Assert.True(restore.Succeeded);
        Assert.Equal("ORIG-FFX-BYTES", File.ReadAllText(targetFfx));
        Assert.False(File.Exists(targetFfx + UpscalerManager.BackupSuffix));
        Assert.False(File.Exists(Path.Combine(gameDir, "dxgi.dll")));
        Assert.False(File.Exists(Path.Combine(gameDir, "OptiScaler.ini")));
        Assert.False(File.Exists(Path.Combine(gameDir, UpscalerManager.ManifestFileName)));
    }

    [Fact]
    public void ApplyToGame_FindsOptiScalerInNestedWrapperFolder()
    {
        string gameDir = CreateSubDir("nested_game");
        string exePath = Path.Combine(gameDir, "nested.exe");
        File.WriteAllText(exePath, "exe");

        string optiRoot = CreateSubDir("opti_nested");
        string innerDir = CreateSubDir("opti_nested", "OptiScaler_Release");
        File.WriteAllText(Path.Combine(innerDir, "OptiScaler.dll"), "OPTI-NESTED");

        var manager = new UpscalerManager(amdDriverFsr4Probe: () => true);
        var profile = new GameProfile
        {
            ExeName = "nested.exe",
            ExePath = exePath,
            DisplayName = "Nested Game",
            EnableOptiScaler = true
        };

        UpscalerActionResult res = manager.ApplyToGame(profile, new GlobalSettings { OptiScalerLibraryDirectory = optiRoot });
        Assert.True(res.Succeeded);
        Assert.Equal("OPTI-NESTED", File.ReadAllText(Path.Combine(gameDir, "dxgi.dll")));
    }
}
