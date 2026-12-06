#include "dxgi_hook.h"

#include <mmsystem.h>
#include <windows.h>

namespace {

HANDLE g_init_thread = nullptr;
bool g_timer_boosted = false;

DWORD WINAPI HookInitThread(LPVOID) {
    if (timeBeginPeriod(1) == TIMERR_NOERROR) {
        g_timer_boosted = true;
    }

    consolemode::dxgi_hook::Initialize();
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            DisableThreadLibraryCalls(module);
            g_init_thread = CreateThread(nullptr, 0, HookInitThread, nullptr, 0, nullptr);
            break;

        case DLL_PROCESS_DETACH:
            if (g_init_thread != nullptr) {
                WaitForSingleObject(g_init_thread, 1500);
                CloseHandle(g_init_thread);
                g_init_thread = nullptr;
            }
            consolemode::dxgi_hook::Shutdown();
            if (g_timer_boosted) {
                timeEndPeriod(1);
                g_timer_boosted = false;
            }
            break;

        default:
            break;
    }

    return TRUE;
}
