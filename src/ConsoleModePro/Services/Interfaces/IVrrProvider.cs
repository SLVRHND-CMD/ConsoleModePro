namespace ConsoleModePro.Services.Interfaces;

public interface IVrrProvider
{
    bool IsSupported { get; }
    bool IsVrrEnabled();
    bool TrySetVrrEnabled(bool enabled);
}

public sealed class NoOpVrrProvider : IVrrProvider
{
    public bool IsSupported => false;
    public bool IsVrrEnabled() => false;
    public bool TrySetVrrEnabled(bool enabled) => false;
}
