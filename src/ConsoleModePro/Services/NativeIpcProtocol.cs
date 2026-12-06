using System.Runtime.InteropServices;

namespace ConsoleModePro.Services;

public enum NativeGraphicsApi : uint
{
    Unknown = 0,
    DirectX11 = 1,
    DirectX12 = 2,
    Vulkan = 3,
    OpenGL = 4
}

public enum NativeOverlayHudMode : uint
{
    Mini = 0,
    Graph = 1,
    Hidden = 2
}

[Flags]
public enum NativeFeatureFlags : uint
{
    None = 0,
    ForceFlipModel = 1u << 0,
    AllowTearing = 1u << 1,
    EnableOverlay = 1u << 2,
    FrameGenX2 = 1u << 3,
    FrameGenX3 = 1u << 4,
    OverlayStartHidden = 1u << 5,
    OverlayGraphMode = 1u << 6,
    SpatialSharpen = 1u << 7
}

[Flags]
public enum NativePostProcessStateFlags : uint
{
    None = 0,
    FrameGen2xActive = 1u << 0,
    CasActive = 1u << 1,
    Unsupported = 1u << 2
}

/// <summary>
/// Binary-compatible C# mirror of consolemode::ipc::IpcBlock in native/ConsoleModePro.Hook/include/consolemode/ipc_protocol.h.
/// Must remain exactly 256 bytes with matching field offsets.
/// </summary>
[StructLayout(LayoutKind.Explicit, Size = 256, Pack = 8)]
public unsafe struct NativeIpcBlock
{
    public const uint IpcMagic = 0x434D5031u; // "CMP1"
    public const uint IpcVersion = 1u;
    public const string SharedMemoryName = @"Local\ConsoleModePro_IPC_v1";

    [FieldOffset(0)] public uint Magic;
    [FieldOffset(4)] public uint Version;
    [FieldOffset(8)] public uint ConfigSequence;
    [FieldOffset(12)] public uint TargetPid;
    [FieldOffset(16)] public uint TargetFpsNum;
    [FieldOffset(20)] public uint TargetFpsDen;
    [FieldOffset(24)] public uint PacingMode;
    [FieldOffset(28)] public uint Flags;

    [FieldOffset(32)] public uint HookedPid;
    [FieldOffset(36)] public uint GraphicsApi;
    [FieldOffset(40)] public ulong FrameCount;
    [FieldOffset(48)] public ulong LastFrameTimeUs;
    [FieldOffset(56)] public uint AvgFpsX100;
    [FieldOffset(60)] public uint ActiveFlags;
    [FieldOffset(64)] public ulong HeartbeatMs;

    [FieldOffset(72)] public uint OverlayCommandSequence;
    [FieldOffset(76)] public uint OverlayTargetFpsNum;
    [FieldOffset(80)] public uint OverlayTargetFpsDen;
    [FieldOffset(84)] public uint OverlayPacingMode;
    [FieldOffset(88)] public uint OverlayHudMode;
    [FieldOffset(92)] public uint OverlayVisible;

    [FieldOffset(96)] public uint SharpnessPercent;
    [FieldOffset(100)] public uint PresentedFpsX100;
    [FieldOffset(104)] public uint GeneratedFrameCount;
    [FieldOffset(108)] public uint PostProcessStateFlags;
    [FieldOffset(112)] public uint OverlayFeatureFlags;

    [FieldOffset(116)] public fixed byte Reserved[140];
}
