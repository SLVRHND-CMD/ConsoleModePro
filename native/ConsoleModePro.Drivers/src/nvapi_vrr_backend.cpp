#include "nvapi_vrr_backend.h"

#include <windows.h>
#include <nvapi.h>
#include <NvApiDriverSettings.h>

#include <cstring>

namespace consolemode::vrr {

namespace {

struct DrsSessionGuard {
    NvDRSSessionHandle handle = nullptr;

    ~DrsSessionGuard() {
        if (handle != nullptr) {
            NvAPI_DRS_DestroySession(handle);
            handle = nullptr;
        }
    }
};

} // namespace

NvapiVrrBackend::~NvapiVrrBackend() {
    Shutdown();
}

bool NvapiVrrBackend::Initialize() {
    if (initialized_) {
        return true;
    }

    if (NvAPI_Initialize() != NVAPI_OK) {
        return false;
    }

    initialized_ = true;
    has_display_id_ = ResolvePrimaryDisplayId();
    return true;
}

void NvapiVrrBackend::Shutdown() {
    if (initialized_) {
        NvAPI_Unload();
        initialized_ = false;
        has_display_id_ = false;
        display_id_ = 0;
    }
}

bool NvapiVrrBackend::ResolvePrimaryDisplayId() {
    DISPLAY_DEVICEA dev{};
    dev.cb = sizeof(dev);
    for (DWORD i = 0; EnumDisplayDevicesA(nullptr, i, &dev, 0); ++i) {
        if ((dev.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0 &&
            (dev.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0) {
            NvU32 id = 0;
            if (NvAPI_DISP_GetDisplayIdByDisplayName(dev.DeviceName, &id) == NVAPI_OK) {
                display_id_ = id;
                return true;
            }
        }
        std::memset(&dev, 0, sizeof(dev));
        dev.cb = sizeof(dev);
    }

    NvDisplayHandle h_disp = nullptr;
    if (NvAPI_EnumNvidiaDisplayHandle(0, &h_disp) == NVAPI_OK && h_disp != nullptr) {
        NvAPI_ShortString disp_name{};
        if (NvAPI_GetAssociatedNvidiaDisplayName(h_disp, disp_name) == NVAPI_OK) {
            NvU32 id = 0;
            if (NvAPI_DISP_GetDisplayIdByDisplayName(disp_name, &id) == NVAPI_OK) {
                display_id_ = id;
                return true;
            }
        }
    }

    return false;
}

bool NvapiVrrBackend::TryQueryAdaptiveSync(bool& out_enabled) const {
    if (!initialized_ || !has_display_id_) {
        return false;
    }

    NV_GET_ADAPTIVE_SYNC_DATA data{};
    data.version = NV_GET_ADAPTIVE_SYNC_DATA_VER;
    if (NvAPI_DISP_GetAdaptiveSyncData(display_id_, &data) != NVAPI_OK) {
        return false;
    }

    out_enabled = (data.bDisableAdaptiveSync == 0);
    return true;
}

bool NvapiVrrBackend::TrySetAdaptiveSync(bool enabled) {
    if (!initialized_ || !has_display_id_) {
        return false;
    }

    NV_SET_ADAPTIVE_SYNC_DATA data{};
    data.version = NV_SET_ADAPTIVE_SYNC_DATA_VER;
    data.bDisableAdaptiveSync = enabled ? 0u : 1u;
    data.maxFrameIntervalNs = 0;
    return NvAPI_DISP_SetAdaptiveSyncData(display_id_, &data) == NVAPI_OK;
}

bool NvapiVrrBackend::TryQueryDrsVrrMode(bool& out_enabled) const {
    if (!initialized_) {
        return false;
    }

    DrsSessionGuard session;
    if (NvAPI_DRS_CreateSession(&session.handle) != NVAPI_OK || session.handle == nullptr) {
        return false;
    }
    if (NvAPI_DRS_LoadSettings(session.handle) != NVAPI_OK) {
        return false;
    }

    NvDRSProfileHandle base_profile = nullptr;
    if (NvAPI_DRS_GetBaseProfile(session.handle, &base_profile) != NVAPI_OK || base_profile == nullptr) {
        return false;
    }

    NVDRS_SETTING setting{};
    setting.version = NVDRS_SETTING_VER;
    const NvAPI_Status st = NvAPI_DRS_GetSetting(session.handle, base_profile, VRR_MODE_ID, &setting);
    if (st == NVAPI_OK) {
        out_enabled = (setting.u32CurrentValue != VRR_MODE_DISABLED);
        return true;
    }
    if (st == NVAPI_SETTING_NOT_FOUND) {
        out_enabled = true; // Driver default is VRR_MODE_DEFAULT (fullscreen enabled)
        return true;
    }

    return false;
}

bool NvapiVrrBackend::TrySetDrsVrrMode(bool enabled) {
    if (!initialized_) {
        return false;
    }

    DrsSessionGuard session;
    if (NvAPI_DRS_CreateSession(&session.handle) != NVAPI_OK || session.handle == nullptr) {
        return false;
    }
    if (NvAPI_DRS_LoadSettings(session.handle) != NVAPI_OK) {
        return false;
    }

    NvDRSProfileHandle base_profile = nullptr;
    if (NvAPI_DRS_GetBaseProfile(session.handle, &base_profile) != NVAPI_OK || base_profile == nullptr) {
        return false;
    }

    NVDRS_SETTING setting{};
    setting.version = NVDRS_SETTING_VER;
    setting.settingId = VRR_MODE_ID;
    setting.settingType = NVDRS_DWORD_TYPE;
    setting.u32CurrentValue = enabled ? VRR_MODE_FULLSCREEN_AND_WINDOWED : VRR_MODE_DISABLED;

    if (NvAPI_DRS_SetSetting(session.handle, base_profile, &setting) != NVAPI_OK) {
        return false;
    }

    return NvAPI_DRS_SaveSettings(session.handle) == NVAPI_OK;
}

bool NvapiVrrBackend::IsSupported() const {
    if (!initialized_) {
        return false;
    }

    bool dummy = false;
    return TryQueryAdaptiveSync(dummy) || TryQueryDrsVrrMode(dummy);
}

bool NvapiVrrBackend::IsEnabled() const {
    if (!initialized_) {
        return false;
    }

    bool enabled = false;
    if (TryQueryAdaptiveSync(enabled)) {
        return enabled;
    }
    if (TryQueryDrsVrrMode(enabled)) {
        return enabled;
    }
    return false;
}

bool NvapiVrrBackend::SetEnabled(bool enabled) {
    if (!initialized_) {
        return false;
    }

    const bool adaptive_ok = TrySetAdaptiveSync(enabled);
    const bool drs_ok = TrySetDrsVrrMode(enabled);
    return adaptive_ok || drs_ok;
}

} // namespace consolemode::vrr
