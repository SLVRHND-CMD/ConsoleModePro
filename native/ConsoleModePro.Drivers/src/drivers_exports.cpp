#include "adlx_vrr_backend.h"
#include "nvapi_vrr_backend.h"
#include "consolemode/vrr_controller.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace {

std::mutex g_vrr_mutex;
std::unique_ptr<consolemode::vrr::VrrController> g_vrr_controller;

} // namespace

extern "C" {

__declspec(dllexport) bool __cdecl cm_vrr_initialize() {
    std::lock_guard<std::mutex> lock(g_vrr_mutex);
    if (!g_vrr_controller) {
        std::vector<std::unique_ptr<consolemode::vrr::IVrrBackend>> backends;
        backends.push_back(std::make_unique<consolemode::vrr::NvapiVrrBackend>());
        backends.push_back(std::make_unique<consolemode::vrr::AdlxVrrBackend>());
        g_vrr_controller = std::make_unique<consolemode::vrr::VrrController>(std::move(backends));
    }
    return g_vrr_controller->Initialize();
}

__declspec(dllexport) void __cdecl cm_vrr_shutdown() {
    std::lock_guard<std::mutex> lock(g_vrr_mutex);
    if (g_vrr_controller) {
        g_vrr_controller->Shutdown();
        g_vrr_controller.reset();
    }
}

__declspec(dllexport) uint32_t __cdecl cm_vrr_get_vendor() {
    std::lock_guard<std::mutex> lock(g_vrr_mutex);
    if (!g_vrr_controller) {
        return static_cast<uint32_t>(consolemode::vrr::GpuVendor::None);
    }
    return static_cast<uint32_t>(g_vrr_controller->QueryStatus().vendor);
}

__declspec(dllexport) bool __cdecl cm_vrr_is_supported() {
    std::lock_guard<std::mutex> lock(g_vrr_mutex);
    if (!g_vrr_controller) {
        return false;
    }
    return g_vrr_controller->QueryStatus().supported;
}

__declspec(dllexport) bool __cdecl cm_vrr_is_enabled() {
    std::lock_guard<std::mutex> lock(g_vrr_mutex);
    if (!g_vrr_controller) {
        return false;
    }
    return g_vrr_controller->QueryStatus().enabled;
}

__declspec(dllexport) bool __cdecl cm_vrr_set_enabled(bool enabled) {
    std::lock_guard<std::mutex> lock(g_vrr_mutex);
    if (!g_vrr_controller) {
        return false;
    }
    return g_vrr_controller->SetEnabled(enabled);
}

} // extern "C"
