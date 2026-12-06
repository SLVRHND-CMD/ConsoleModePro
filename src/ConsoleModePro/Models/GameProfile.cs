namespace ConsoleModePro.Models;

public enum TargetFpsMode
{
    Off,
    Performance60,
    Balanced40,
    Cinematic30,
    Custom
}

public enum SyncStrategy
{
    FixedIntegerRefresh,
    Vrr
}

public enum NativePacingMode : uint
{
    HybridWait = 0,
    WaitableSwapChain = 1,
    BusyWait = 2
}

public sealed class GameProfile
{
    public string Id { get; set; } = Guid.NewGuid().ToString("N");
    public string ExeName { get; set; } = string.Empty;
    public string DisplayName { get; set; } = string.Empty;

    /// <summary>
    /// Optional full path to the game executable. When set, ConsoleMode Pro can launch the
    /// game directly ("Launch &amp; Inject") and verify it exists during Pre-Flight checks.
    /// </summary>
    public string ExePath { get; set; } = string.Empty;
    public TargetFpsMode TargetFpsMode { get; set; } = TargetFpsMode.Balanced40;
    public int CustomTargetFps { get; set; } = 45;
    public SyncStrategy SyncStrategy { get; set; } = SyncStrategy.FixedIntegerRefresh;
    public NativePacingMode PacingMode { get; set; } = NativePacingMode.HybridWait;
    public bool ForceFlipModel { get; set; } = true;
    public bool AllowTearing { get; set; } = true;
    public bool EnableOverlay { get; set; } = true;
    public Services.NativeOverlayHudMode DefaultOverlayHudMode { get; set; } = Services.NativeOverlayHudMode.Mini;
    public bool AutoApply { get; set; } = true;
    public bool EnableOptiScaler { get; set; } = false;
    public Fsr4OverrideVariant Fsr4OverrideVariant { get; set; } = Fsr4OverrideVariant.None;
    public string CustomFsr4DllPath { get; set; } = string.Empty;
    public bool EnableFrameGen2x { get; set; } = false;
    public bool EnableImageSharpening { get; set; } = false;
    public int SharpeningStrengthPercent { get; set; } = 50;

    public GameProfile Clone() => new()
    {
        Id = Id,
        ExeName = ExeName,
        DisplayName = DisplayName,
        ExePath = ExePath,
        TargetFpsMode = TargetFpsMode,
        CustomTargetFps = CustomTargetFps,
        SyncStrategy = SyncStrategy,
        PacingMode = PacingMode,
        ForceFlipModel = ForceFlipModel,
        AllowTearing = AllowTearing,
        EnableOverlay = EnableOverlay,
        DefaultOverlayHudMode = DefaultOverlayHudMode,
        AutoApply = AutoApply,
        EnableOptiScaler = EnableOptiScaler,
        Fsr4OverrideVariant = Fsr4OverrideVariant,
        CustomFsr4DllPath = CustomFsr4DllPath,
        EnableFrameGen2x = EnableFrameGen2x,
        EnableImageSharpening = EnableImageSharpening,
        SharpeningStrengthPercent = SharpeningStrengthPercent
    };
}
