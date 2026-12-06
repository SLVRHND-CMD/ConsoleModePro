using ConsoleModePro.Models;

namespace ConsoleModePro.Services.Interfaces;

public sealed record NativeEngineStatus(
    bool HookDllPresent,
    string HookDllPath,
    bool IpcInitialized,
    uint HookedPid,
    NativeGraphicsApi DetectedApi,
    double LiveFps,
    double LastFrameTimeMs,
    bool IsReceivingTelemetry);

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
        NativeFeatureFlags flags);
    void ClearActiveConfig();
}
