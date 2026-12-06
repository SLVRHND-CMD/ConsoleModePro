using ConsoleModePro.Models;

namespace ConsoleModePro.Services.Interfaces;

public interface IUpscalerManager
{
    GameUpscalerInspection InspectGame(GameProfile profile);
    string? ResolveOverrideDllPath(GameProfile profile, GlobalSettings global);
    UpscalerActionResult ApplyToGame(GameProfile profile, GlobalSettings global);
    UpscalerActionResult RestoreGame(GameProfile profile);
}
