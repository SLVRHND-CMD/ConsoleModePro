#pragma once

#include "consolemode/vrr_controller.h"

#include <cstdint>

namespace consolemode::vrr {

class NvapiVrrBackend final : public IVrrBackend {
public:
    NvapiVrrBackend() = default;
    ~NvapiVrrBackend() override;

    GpuVendor Vendor() const override { return GpuVendor::Nvidia; }
    bool Initialize() override;
    void Shutdown() override;
    bool IsSupported() const override;
    bool IsEnabled() const override;
    bool SetEnabled(bool enabled) override;

private:
    bool ResolvePrimaryDisplayId();
    bool TryQueryAdaptiveSync(bool& out_enabled) const;
    bool TrySetAdaptiveSync(bool enabled);
    bool TryQueryDrsVrrMode(bool& out_enabled) const;
    bool TrySetDrsVrrMode(bool enabled);

    bool initialized_ = false;
    bool has_display_id_ = false;
    uint32_t display_id_ = 0;
};

} // namespace consolemode::vrr
