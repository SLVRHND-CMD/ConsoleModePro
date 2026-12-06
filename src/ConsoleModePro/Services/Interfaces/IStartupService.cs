namespace ConsoleModePro.Services.Interfaces;

public interface IStartupService
{
    bool IsStartWithWindowsEnabled();
    bool SetStartWithWindows(bool enabled);
}
