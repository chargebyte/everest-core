// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "dc_setpoint.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace module {

namespace {
// The EV sees the offered minimum truncated by the HLC encoding (by up to 0.1 A): a target that much below it is
// the minimum, not a request below it.
constexpr double OFFERED_MINIMUM_ENCODING_RESOLUTION_A = 0.1;

double current_demand_current(double current, double ev_target_current, double evse_max_current,
                              std::optional<float> offered_minimum, std::optional<float> psu_minimum) {
    if (not offered_minimum.has_value()) {
        return current;
    }
    if (ev_target_current < offered_minimum.value() - OFFERED_MINIMUM_ENCODING_RESOLUTION_A or
        evse_max_current < offered_minimum.value()) {
        return 0.0;
    }
    const double minimum = std::max(offered_minimum.value(), psu_minimum.value_or(0.0f));
    return std::max(current, minimum);
}
} // namespace

double evse_max_current_at(double evse_max_current, double evse_max_power, double present_voltage) {
    if (present_voltage <= 0.0) {
        return evse_max_current;
    }
    return std::min(evse_max_current, evse_max_power / present_voltage);
}

float offered_min_export_current_A(const types::power_supply_DC::Capabilities& hlc_caps) {
    return hlc_caps.nominal_min_export_current_A.value_or(hlc_caps.min_export_current_A);
}

std::optional<float> offered_min_import_current_A(const types::power_supply_DC::Capabilities& hlc_caps) {
    if (hlc_caps.nominal_min_import_current_A.has_value()) {
        return hlc_caps.nominal_min_import_current_A;
    }
    return hlc_caps.min_import_current_A;
}

double dc_export_setpoint_current(double current, double ev_target_current, double evse_max_current,
                                  bool current_demand_active, const types::power_supply_DC::Capabilities& caps,
                                  const types::power_supply_DC::Capabilities& hlc_caps) {
    current = std::min(current, static_cast<double>(caps.max_export_current_A));
    if (current_demand_active) {
        return current_demand_current(current, ev_target_current, evse_max_current,
                                      offered_min_export_current_A(hlc_caps), caps.min_export_current_A);
    }
    return std::max(current, static_cast<double>(caps.min_export_current_A));
}

double dc_import_setpoint_current(double current, double ev_target_current, double evse_max_current,
                                  const types::power_supply_DC::Capabilities& caps,
                                  const types::power_supply_DC::Capabilities& hlc_caps) {
    if (caps.max_import_current_A.has_value()) {
        current = std::min(current, static_cast<double>(caps.max_import_current_A.value()));
    }
    return current_demand_current(current, ev_target_current, evse_max_current, offered_min_import_current_A(hlc_caps),
                                  caps.min_import_current_A);
}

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

    const auto ev_current = static_cast<float>(*ev_limits.dc_ev_maximum_current_limit);
    const auto ev_voltage = static_cast<float>(*ev_limits.dc_ev_maximum_voltage_limit);
    const auto ev_power = static_cast<float>(ev_limits.dc_ev_maximum_power_limit.value_or(0.0));
    const auto max_current = static_cast<float>(maximum_limits.evse_maximum_current_limit);
    const auto max_voltage = static_cast<float>(maximum_limits.evse_maximum_voltage_limit);
    const auto max_power = static_cast<float>(maximum_limits.evse_maximum_power_limit);
    const auto min_current = static_cast<float>(minimum_limits.evse_minimum_current_limit);
    const auto min_voltage = static_cast<float>(minimum_limits.evse_minimum_voltage_limit);
    const auto min_power = static_cast<float>(minimum_limits.evse_minimum_power_limit);
    for (const auto value :
         {ev_current, ev_voltage, ev_power, max_current, max_voltage, max_power, min_current, min_voltage, min_power}) {
        if (not std::isfinite(value) or value < 0.0f) {
            return result;
        }
    }
    if (min_voltage >= max_voltage or min_current >= max_current or min_power >= max_power) {
        return result;
    }

    const auto voltage_ceiling = ev_voltage <= 500.0f ? std::min(ev_voltage + 50.0f, 500.0f) : ev_voltage * 1.1f;
    const auto power_ceiling = legacy and ev_power == 0.0f ? std::max(ev_voltage * ev_current, 200000.0f) : ev_power;
    if (not std::isfinite(voltage_ceiling) or not std::isfinite(power_ceiling)) {
        return result;
    }
    auto& adjusted = result.maximum_limits.emplace(maximum_limits);
    result.minimum_limits = minimum_limits;
    adjusted.evse_maximum_voltage_limit = std::min(max_voltage, voltage_ceiling);
    adjusted.evse_maximum_current_limit = std::min(max_current, ev_current);
    adjusted.evse_maximum_power_limit = std::min(max_power, power_ceiling);
    const bool compatible = min_voltage < ev_voltage and min_current < ev_current and min_power < power_ceiling;
    result.status = compatible ? dt::DcCompatibilityStatus::Accepted : dt::DcCompatibilityStatus::Rejected;
    return result;
}

std::optional<std::pair<types::iso15118::DcEvseMaximumLimits, types::iso15118::DcEvseMinimumLimits>>
get_dc_charge_limits(const types::power_supply_DC::Capabilities& caps) {
    using Limits = std::pair<types::iso15118::DcEvseMaximumLimits, types::iso15118::DcEvseMinimumLimits>;
    const auto max_voltage = static_cast<float>(caps.nominal_max_export_voltage_V.value_or(caps.max_export_voltage_V));
    const auto min_voltage = static_cast<float>(caps.nominal_min_export_voltage_V.value_or(caps.min_export_voltage_V));
    const auto max_current = static_cast<float>(caps.nominal_max_export_current_A.value_or(caps.max_export_current_A));
    const auto min_current = static_cast<float>(caps.nominal_min_export_current_A.value_or(caps.min_export_current_A));
    const auto max_power = static_cast<float>(caps.nominal_max_export_power_W.value_or(caps.max_export_power_W));
    const auto min_power = min_current * min_voltage;
    for (const auto value : {max_voltage, min_voltage, max_current, min_current, max_power, min_power}) {
        if (not std::isfinite(value) or value < 0.0f) {
            return std::nullopt;
        }
    }

    const auto normalize = [](float input) {
        if (input == 0.0f) {
            return 0.0f;
        }
        auto exponent = static_cast<int8_t>(std::floor(std::log10(std::fabs(input))) - 3);
        auto rounded = std::round(input * std::pow(10.0, -exponent));
        if (std::fabs(rounded) >= 10000.0) {
            rounded /= 10.0;
            ++exponent;
        }
        const auto rational_value = static_cast<int16_t>(rounded);
        const auto decoded = static_cast<double>(rational_value) * std::pow(10.0, exponent);
        return static_cast<float>(std::clamp(decoded, static_cast<double>(std::numeric_limits<float>::lowest()),
                                             static_cast<double>(std::numeric_limits<float>::max())));
    };
    const auto normalized_max_voltage = normalize(max_voltage);
    const auto normalized_min_voltage = normalize(min_voltage);
    const auto normalized_max_current = normalize(max_current);
    const auto normalized_min_current = normalize(min_current);
    const auto normalized_max_power = normalize(max_power);
    const auto normalized_min_power = normalize(min_power);

    Limits limits;
    limits.first.evse_maximum_voltage_limit = normalized_max_voltage;
    limits.first.evse_maximum_current_limit = normalized_max_current;
    limits.first.evse_maximum_power_limit = normalized_max_power;
    limits.second.evse_minimum_voltage_limit = normalized_min_voltage;
    limits.second.evse_minimum_current_limit = normalized_min_current;
    limits.second.evse_minimum_power_limit = normalized_min_power;
    if (limits.second.evse_minimum_voltage_limit >= limits.first.evse_maximum_voltage_limit or
        limits.second.evse_minimum_current_limit >= limits.first.evse_maximum_current_limit or
        limits.second.evse_minimum_power_limit >= limits.first.evse_maximum_power_limit) {
        return std::nullopt;
    }
    return limits;
}

} // namespace module
