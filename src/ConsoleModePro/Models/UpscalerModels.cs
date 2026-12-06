namespace ConsoleModePro.Models;

public enum Fsr4OverrideVariant
{
    None,
    R2Exact,
    R2Lossy,
    LiteExact,
    LiteLossy,
    CustomFile
}

public sealed record GameUpscalerInspection(
    bool HasGameDirectory,
    string GameDirectory,
    bool AmdDriverFsr4Detected,
    string NativeFidelityFxDllPath,
    bool HasDlssDll,
    bool HasXeSsDll,
    bool OptiScalerInstalled,
    IReadOnlyList<string> DetectedAntiCheatFiles,
    bool HasManagedDeployment,
    string Summary);

public sealed record UpscalerActionResult(bool Succeeded, string Message);

public sealed class UpscalerManagedFileEntry
{
    public string RelativePath { get; set; } = string.Empty;
    public string DeployedSha256 { get; set; } = string.Empty;
    public bool HadOriginal { get; set; }
    public string BackupRelativePath { get; set; } = string.Empty;
    public string OriginalSha256 { get; set; } = string.Empty;
}

public sealed class UpscalerDeploymentManifest
{
    public int Version { get; set; } = 1;
    public DateTime InstalledAtUtc { get; set; } = DateTime.UtcNow;
    public bool OptiScalerDeployed { get; set; }
    public Fsr4OverrideVariant OverrideVariant { get; set; } = Fsr4OverrideVariant.None;
    public List<UpscalerManagedFileEntry> Files { get; set; } = [];
}
