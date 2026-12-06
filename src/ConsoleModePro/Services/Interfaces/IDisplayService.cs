using ConsoleModePro.Models;

namespace ConsoleModePro.Services.Interfaces;

public interface IDisplayService
{
    DisplayCapabilities GetPrimaryDisplayCapabilities();
    bool SetRefreshRate(int refreshRateHz);
}
