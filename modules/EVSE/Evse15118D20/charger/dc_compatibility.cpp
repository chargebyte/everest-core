// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "dc_compatibility.hpp"

#include <cmath>
#include <exception>

namespace module::charger {

namespace dt = iso15118::message_20::datatypes;
namespace feedback = iso15118::session::feedback;

types::iso15118::DcEvseMaximumLimits to_adjusted_evse_maximum_limits(const iso15118::d20::DcTransferLimits& limits) {
    types::iso15118::DcEvseMaximumLimits out;
    out.evse_maximum_current_limit = dt::from_RationalNumber(limits.charge_limits.current.max);
    out.evse_maximum_power_limit = dt::from_RationalNumber(limits.charge_limits.power.max);
    out.evse_maximum_voltage_limit = dt::from_RationalNumber(limits.voltage.max);

    if (limits.discharge_limits.has_value()) {
        const auto& discharge_limits = limits.discharge_limits.value();
        out.evse_maximum_discharge_current_limit = std::fabs(dt::from_RationalNumber(discharge_limits.current.max));
        out.evse_maximum_discharge_power_limit = std::fabs(dt::from_RationalNumber(discharge_limits.power.max));
    }

    return out;
}

std::optional<feedback::DcCompatibilityResult>
check_dc_charge_parameters(evse_managerIntf* manager, dt::ServiceCategory service,
                           const feedback::DcMaximumLimits& ev_limits,
                           const iso15118::d20::DcTransferLimits& evse_limits) {
    if (manager == nullptr) {
        EVLOG_error << "DC ChargeParameterDiscovery requires an evse_manager connection";
        return std::nullopt;
    }
    const auto maximum_limits = to_adjusted_evse_maximum_limits(evse_limits);
    const types::iso15118::DcEvseMinimumLimits minimum_limits{
        dt::from_RationalNumber(evse_limits.charge_limits.current.min),
        dt::from_RationalNumber(evse_limits.voltage.min), dt::from_RationalNumber(evse_limits.charge_limits.power.min)};
    types::iso15118::ServiceCategory converted_service;
    switch (service) {
    case dt::ServiceCategory::DC:
        converted_service = types::iso15118::ServiceCategory::DC;
        break;
    case dt::ServiceCategory::DC_BPT:
        converted_service = types::iso15118::ServiceCategory::DC_BPT;
        break;
    case dt::ServiceCategory::MCS:
        converted_service = types::iso15118::ServiceCategory::MCS;
        break;
    case dt::ServiceCategory::MCS_BPT:
        converted_service = types::iso15118::ServiceCategory::MCS_BPT;
        break;
    default:
        return std::nullopt;
    }
    try {
        const auto result = manager->call_check_dc_charge_parameters(
            types::iso15118::SupportedAppProtocol::ISO15118D20, converted_service,
            {ev_limits.current, ev_limits.power, ev_limits.voltage}, maximum_limits, minimum_limits);
        if (result.status == types::iso15118::DcCompatibilityStatus::Unavailable or not result.maximum_limits) {
            EVLOG_error << "DC compatibility calculation is unavailable";
            return std::nullopt;
        }
        auto limits = evse_limits;
        const auto& adjusted = *result.maximum_limits;
        for (const auto value : {adjusted.evse_maximum_voltage_limit, adjusted.evse_maximum_current_limit,
                                 adjusted.evse_maximum_power_limit}) {
            if (not std::isfinite(value) or value < 0.0) {
                EVLOG_error << "Invalid DC compatibility result limits";
                return std::nullopt;
            }
        }
        const auto encode_maximum = [](double value) {
            auto encoded = dt::from_float(static_cast<float>(value));
            // Compare the wire value in double precision before rounding down.
            if (static_cast<double>(encoded.value) * std::pow(10.0, encoded.exponent) > value) {
                --encoded.value;
            }
            return encoded;
        };
        limits.voltage.max = encode_maximum(adjusted.evse_maximum_voltage_limit);
        limits.charge_limits.current.max = encode_maximum(adjusted.evse_maximum_current_limit);
        limits.charge_limits.power.max = encode_maximum(adjusted.evse_maximum_power_limit);
        if (result.status == types::iso15118::DcCompatibilityStatus::Accepted) {
            const auto wire_value = [](const auto& value) {
                return static_cast<double>(value.value) * std::pow(10.0, value.exponent);
            };
            if (wire_value(limits.voltage.max) > maximum_limits.evse_maximum_voltage_limit or
                wire_value(limits.charge_limits.current.max) > maximum_limits.evse_maximum_current_limit or
                wire_value(limits.charge_limits.power.max) > maximum_limits.evse_maximum_power_limit or
                wire_value(limits.voltage.max) <= wire_value(limits.voltage.min) or
                wire_value(limits.charge_limits.current.max) <= wire_value(limits.charge_limits.current.min) or
                wire_value(limits.charge_limits.power.max) <= wire_value(limits.charge_limits.power.min)) {
                EVLOG_error << "DC compatibility result cannot be encoded within the capability bounds";
                return std::nullopt;
            }
        }
        return feedback::DcCompatibilityResult{result.status == types::iso15118::DcCompatibilityStatus::Accepted,
                                               limits};
    } catch (const std::exception& e) {
        EVLOG_error << "DC compatibility command failed: " << e.what();
        return std::nullopt;
    }
}

} // namespace module::charger
