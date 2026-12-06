using ConsoleModePro.Models;

namespace ConsoleModePro.Services.Interfaces;

public sealed record OverlayOverrideSnapshot(
    uint CommandSequence,
    RationalFps TargetFps,
    NativePacingMode PacingMode,
    NativeOverlayHudMode HudMode,
    bool MenuVisible,
    NativeFeatureFlags OverlayFeatureFlags = NativeFeatureFlags.None);

public sealed record NativeEngineStatus(
    bool HookDllPresent,
    string HookDllPath,
    bool IpcInitialized,
    uint HookedPid,
    NativeGraphicsApi DetectedApi,
    double LiveFps,
    double LastFrameTimeMs,
    bool IsReceivingTelemetry,
    NativeFeatureFlags ActiveFlags = NativeFeatureFlags.None,
    OverlayOverrideSnapshot? LatestOverlayOverride = null,
    double PresentedFps = 0,
    uint GeneratedFrameCount = 0,
    NativePostProcessStateFlags PostProcessState = NativePostProcessStateFlags.None);

public sealed record NativeAttachResult(
    bool Succeeded,
    uint TargetPid,
    string Message);

public interface INativeEngineService : IDisposable
{
    bool IsProtectedExecutable(string? exeName);
    NativeEngineStatus GetStatus();
    NativeAttachResult AttachAndConfigure(
        string exeName,
        RationalFps targetFps,
        NativePacingMode pacingMode,
        NativeFeatureFlags flags,
        uint sharpnessPercent = 50);
    bool UpdateActiveConfig(
        RationalFps targetFps,
        NativePacingMode pacingMode,
        NativeFeatureFlags flags,
        uint sharpnessPercent = 50);
    void ClearActiveConfig();
}
