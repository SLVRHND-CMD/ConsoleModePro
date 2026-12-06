#pragma once

#include "consolemode/vrr_controller.h"

#include <windows.h>
#include "SDK/ADLXHelper/Windows/Cpp/ADLXHelper.h"

namespace consolemode::vrr {

class AdlxVrrBackend final : public IVrrBackend {
public:
    AdlxVrrBackend() = default;
    ~AdlxVrrBackend() override;

    GpuVendor Vendor() const override { return GpuVendor::Amd; }
    bool Initialize() override;
    void Shutdown() override;
    bool IsSupported() const override;
    bool IsEnabled() const override;
    bool SetEnabled(bool enabled) override;

private:
    bool QueryOrMutatePrimaryFreeSync(
        bool mutate,
        bool desired_enabled,
        bool& out_supported,
        bool& out_enabled) const;

    mutable ADLXHelper helper_;
    bool initialized_ = false;
};

} // namespace consolemode::vrr
