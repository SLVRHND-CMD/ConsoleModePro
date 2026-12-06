using System.Runtime.InteropServices;
using ConsoleModePro.Services;
using Xunit;

namespace ConsoleModePro.Tests;

public sealed class NativeIpcProtocolTests
{
    [Fact]
    public void NativeIpcBlock_MatchesCppLayoutExactly()
    {
        Assert.Equal(256, Marshal.SizeOf<NativeIpcBlock>());
        Assert.Equal(0, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.Magic)).ToInt32());
        Assert.Equal(8, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.ConfigSequence)).ToInt32());
        Assert.Equal(16, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.TargetFpsNum)).ToInt32());
        Assert.Equal(32, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.HookedPid)).ToInt32());
        Assert.Equal(40, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.FrameCount)).ToInt32());
        Assert.Equal(48, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.LastFrameTimeUs)).ToInt32());
        Assert.Equal(56, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.AvgFpsX100)).ToInt32());
        Assert.Equal(64, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.HeartbeatMs)).ToInt32());
        Assert.Equal(72, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.OverlayCommandSequence)).ToInt32());
        Assert.Equal(76, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.OverlayTargetFpsNum)).ToInt32());
        Assert.Equal(80, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.OverlayTargetFpsDen)).ToInt32());
        Assert.Equal(84, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.OverlayPacingMode)).ToInt32());
        Assert.Equal(88, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.OverlayHudMode)).ToInt32());
        Assert.Equal(92, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.OverlayVisible)).ToInt32());
        Assert.Equal(96, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.SharpnessPercent)).ToInt32());
        Assert.Equal(100, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.PresentedFpsX100)).ToInt32());
        Assert.Equal(104, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.GeneratedFrameCount)).ToInt32());
        Assert.Equal(108, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.PostProcessStateFlags)).ToInt32());
        Assert.Equal(112, Marshal.OffsetOf<NativeIpcBlock>(nameof(NativeIpcBlock.OverlayFeatureFlags)).ToInt32());
    }

    [Theory]
    [InlineData("")]
    [InlineData("Global")]
    [InlineData("ConsoleModePro.exe")]
    [InlineData(@"C:\Games\Tools\ConsoleModePro.exe")]
    [InlineData("ConsoleMode.exe")]
    [InlineData("explorer.exe")]
    [InlineData("dwm.exe")]
    public void ProtectedExecutables_AreBlocked(string exe)
    {
        Assert.True(NativeEngineService.CheckProtectedExecutable(exe));
    }

    [Theory]
    [InlineData("eldenring.exe")]
    [InlineData(@"D:\Steam\Cyberpunk2077.exe")]
    public void NormalGameExecutables_AreAllowed(string exe)
    {
        Assert.False(NativeEngineService.CheckProtectedExecutable(exe));
    }

    [Fact]
    public void NativeGraphicsApi_MatchesCppValues()
    {
        Assert.Equal(0u, (uint)NativeGraphicsApi.Unknown);
        Assert.Equal(1u, (uint)NativeGraphicsApi.DirectX11);
        Assert.Equal(2u, (uint)NativeGraphicsApi.DirectX12);
        Assert.Equal(3u, (uint)NativeGraphicsApi.Vulkan);
        Assert.Equal(4u, (uint)NativeGraphicsApi.OpenGL);
    }

    [Fact]
    public void NativeFeatureFlags_MatchCppBitmasks()
    {
        Assert.Equal(0u, (uint)NativeFeatureFlags.None);
        Assert.Equal(1u << 0, (uint)NativeFeatureFlags.ForceFlipModel);
        Assert.Equal(1u << 1, (uint)NativeFeatureFlags.AllowTearing);
        Assert.Equal(1u << 2, (uint)NativeFeatureFlags.EnableOverlay);
        Assert.Equal(1u << 3, (uint)NativeFeatureFlags.FrameGenX2);
        Assert.Equal(1u << 5, (uint)NativeFeatureFlags.OverlayStartHidden);
        Assert.Equal(1u << 6, (uint)NativeFeatureFlags.OverlayGraphMode);
        Assert.Equal(1u << 7, (uint)NativeFeatureFlags.SpatialSharpen);
    }
}
