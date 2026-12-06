#include "adlx_vrr_backend.h"

#include "SDK/Include/IDisplaySettings.h"
#include "SDK/Include/IDisplays.h"

namespace consolemode::vrr {

AdlxVrrBackend::~AdlxVrrBackend() {
    Shutdown();
}

bool AdlxVrrBackend::Initialize() {
    if (initialized_) {
        return true;
    }

    if (ADLX_SUCCEEDED(helper_.Initialize())) {
        initialized_ = true;
        return true;
    }

    return false;
}

void AdlxVrrBackend::Shutdown() {
    if (initialized_) {
        helper_.Terminate();
        initialized_ = false;
    }
}

bool AdlxVrrBackend::QueryOrMutatePrimaryFreeSync(
    bool mutate,
    bool desired_enabled,
    bool& out_supported,
    bool& out_enabled) const {
    out_supported = false;
    out_enabled = false;
    if (!initialized_) {
        return false;
    }

    adlx::IADLXSystem* system_services = helper_.GetSystemServices();
    if (system_services == nullptr) {
        return false;
    }

    // All ADLX smart pointers remain strictly scoped here so zero COM interfaces outlive Terminate().
    adlx::IADLXDisplayServicesPtr display_services;
    if (ADLX_FAILED(system_services->GetDisplaysServices(&display_services)) || !display_services) {
        return false;
    }

    adlx::IADLXDisplayListPtr display_list;
    if (ADLX_FAILED(display_services->GetDisplays(&display_list)) || !display_list) {
        return false;
    }

    const adlx_uint count = display_list->Size();
    for (adlx_uint i = 0; i < count; ++i) {
        adlx::IADLXDisplayPtr display;
        if (ADLX_FAILED(display_list->At(i, &display)) || !display) {
            continue;
        }

        adlx::IADLXDisplayFreeSyncPtr free_sync;
        if (ADLX_FAILED(display_services->GetFreeSync(display, &free_sync)) || !free_sync) {
            continue;
        }

        adlx_bool supported = false;
        if (ADLX_SUCCEEDED(free_sync->IsSupported(&supported)) && supported) {
            out_supported = true;
            if (mutate) {
                if (ADLX_SUCCEEDED(free_sync->SetEnabled(desired_enabled ? true : false))) {
                    out_enabled = desired_enabled;
                    return true;
                }
                return false;
            }

            adlx_bool enabled = false;
            if (ADLX_SUCCEEDED(free_sync->IsEnabled(&enabled))) {
                out_enabled = (enabled != false);
            }
            return true;
        }
    }

    return false;
}

bool AdlxVrrBackend::IsSupported() const {
    bool supported = false;
    bool enabled = false;
    QueryOrMutatePrimaryFreeSync(false, false, supported, enabled);
    return supported;
}

bool AdlxVrrBackend::IsEnabled() const {
    bool supported = false;
    bool enabled = false;
    if (QueryOrMutatePrimaryFreeSync(false, false, supported, enabled) && supported) {
        return enabled;
    }
    return false;
}

bool AdlxVrrBackend::SetEnabled(bool enabled) {
    bool supported = false;
    bool out_enabled = false;
    return QueryOrMutatePrimaryFreeSync(true, enabled, supported, out_enabled);
}

} // namespace consolemode::vrr
