// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "DcCompatibilityCheck.hpp"

#include <algorithm>
#include <cmath>

namespace module::dc_compatibility {
namespace {

bool greater_abs(const double maximum, const double minimum) {
    return std::abs(maximum) > std::abs(minimum);
}

bool valid_iso20_limits(const types::iso15118::DcChargeParameterLimits& limits) {
    const bool charge = greater_abs(limits.max_charge_power, limits.min_charge_power) and
                        greater_abs(limits.max_charge_current, limits.min_charge_current) and
                        greater_abs(limits.max_voltage, limits.min_voltage);
    if (not charge) {
        return false;
    }
    const bool has_discharge_limits =
        limits.max_discharge_power.has_value() or limits.min_discharge_power.has_value() or
        limits.max_discharge_current.has_value() or limits.min_discharge_current.has_value();
    if (not has_discharge_limits) {
        return true;
    }
    return limits.max_discharge_power.has_value() and limits.min_discharge_power.has_value() and
           limits.max_discharge_current.has_value() and limits.min_discharge_current.has_value() and
           greater_abs(*limits.max_discharge_power, *limits.min_discharge_power) and
           greater_abs(*limits.max_discharge_current, *limits.min_discharge_current);
}

bool is_mcs(const types::iso15118::EnergyTransferMode mode) {
    return mode == types::iso15118::EnergyTransferMode::MCS or mode == types::iso15118::EnergyTransferMode::MCS_BPT;
}

} // namespace

types::iso15118::DcCompatibilityCheckResult check(const types::iso15118::DcCompatibilityCheckRequest& request) {
    auto adjusted = request.evse_limits;
    bool compatible = valid_iso20_limits(request.ev_limits);

    if (is_mcs(request.energy_transfer_mode)) {
        // IEC 61851-23-3:2026, CC.5.6, step e).
        constexpr float voltage_threshold = 500.f;
        constexpr float voltage_offset = 50.f;
        constexpr float voltage_factor = 1.1f;

        const auto& ev = request.ev_limits;

        adjusted.max_voltage =
            std::min(adjusted.max_voltage, ev.max_voltage <= voltage_threshold
                                               ? std::min(ev.max_voltage + voltage_offset, voltage_threshold)
                                               : ev.max_voltage * voltage_factor);
        adjusted.max_charge_current = std::min(adjusted.max_charge_current, ev.max_charge_current);
        adjusted.max_charge_power = std::min(adjusted.max_charge_power, ev.max_charge_power);

        compatible = compatible and adjusted.min_voltage < ev.max_voltage and
                     adjusted.min_charge_current < ev.max_charge_current and
                     adjusted.min_charge_power < ev.max_charge_power;
    }

    return {compatible, adjusted};
}

} // namespace module::dc_compatibility
