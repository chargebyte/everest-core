// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "dc_compatibility.hpp"

#include <algorithm>
#include <cmath>

namespace module {

types::iso15118::DcCompatibilityResult
check_dc_charge_parameters(types::iso15118::SupportedAppProtocol protocol, types::iso15118::ServiceCategory service,
                           const types::iso15118::DcEvMaximumLimits& ev_limits,
                           const types::iso15118::DcEvseMaximumLimits& maximum_limits,
                           const types::iso15118::DcEvseMinimumLimits& minimum_limits) {
    namespace dt = types::iso15118;
    dt::DcCompatibilityResult result;
    result.status = dt::DcCompatibilityStatus::Unavailable;
    const bool legacy =
        protocol == dt::SupportedAppProtocol::DIN70121 or protocol == dt::SupportedAppProtocol::ISO15118D2;
    if ((not legacy and protocol != dt::SupportedAppProtocol::ISO15118D20) or
        (legacy and service != dt::ServiceCategory::DC)) {
        return result;
    }
    if (service != dt::ServiceCategory::DC and service != dt::ServiceCategory::DC_BPT and
        service != dt::ServiceCategory::MCS and service != dt::ServiceCategory::MCS_BPT) {
        return result;
    }
    if (not ev_limits.dc_ev_maximum_current_limit or not ev_limits.dc_ev_maximum_voltage_limit or
        (not legacy and not ev_limits.dc_ev_maximum_power_limit)) {
        return result;
    }

    const auto ev_current = *ev_limits.dc_ev_maximum_current_limit;
    const auto ev_voltage = *ev_limits.dc_ev_maximum_voltage_limit;
    const auto ev_power = ev_limits.dc_ev_maximum_power_limit.value_or(0.0f);
    for (const auto value : {ev_current, ev_voltage, ev_power, maximum_limits.evse_maximum_current_limit,
                             maximum_limits.evse_maximum_voltage_limit, maximum_limits.evse_maximum_power_limit,
                             minimum_limits.evse_minimum_current_limit, minimum_limits.evse_minimum_voltage_limit,
                             minimum_limits.evse_minimum_power_limit}) {
        if (not std::isfinite(value) or value < 0.0) {
            return result;
        }
    }

    if (minimum_limits.evse_minimum_voltage_limit >= maximum_limits.evse_maximum_voltage_limit or
        minimum_limits.evse_minimum_current_limit >= maximum_limits.evse_maximum_current_limit or
        minimum_limits.evse_minimum_power_limit >= maximum_limits.evse_maximum_power_limit) {
        return result;
    }

    // IEC 61851-23:2023 CC.5.6 2) a), IEC 61851-23-3:2026 CC.5.6 e) 1).
    const auto voltage_ceiling = ev_voltage <= 500.0f ? std::min(ev_voltage + 50.0f, 500.0f) : ev_voltage * 1.1f;

    // IEC 61851-23:2023 CC.5.6 2) c): fallback for DIN SPEC 70121 / ISO 15118-2 only.
    // ISO 15118-20 uses the reported power; IEC 61851-23-3:2026 CC.5.6 e) 3) has no fallback.
    const auto power_ceiling = legacy and ev_power == 0.0 ? std::max(ev_voltage * ev_current, 200000.0f) : ev_power;
    if (not std::isfinite(voltage_ceiling) or not std::isfinite(power_ceiling)) {
        return result;
    }
    auto& adjusted = result.maximum_limits.emplace(maximum_limits);
    adjusted.evse_maximum_voltage_limit = std::min(maximum_limits.evse_maximum_voltage_limit, voltage_ceiling);
    adjusted.evse_maximum_current_limit = std::min(maximum_limits.evse_maximum_current_limit, ev_current);
    adjusted.evse_maximum_power_limit = std::min(maximum_limits.evse_maximum_power_limit, power_ceiling);

    const bool compatible = minimum_limits.evse_minimum_voltage_limit < ev_voltage and
                            minimum_limits.evse_minimum_current_limit < ev_current and
                            minimum_limits.evse_minimum_power_limit < power_ceiling;
    result.status = compatible ? dt::DcCompatibilityStatus::Accepted : dt::DcCompatibilityStatus::Rejected;
    return result;
}

} // namespace module
