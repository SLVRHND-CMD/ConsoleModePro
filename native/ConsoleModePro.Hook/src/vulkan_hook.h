#pragma once

namespace consolemode::vulkan_hook {

bool TryInstall();
bool IsHooked();
void Shutdown();

} // namespace consolemode::vulkan_hook
