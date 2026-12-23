// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "dc_compatibility.hpp"

#include <cmath>
#include <cstdlib>

namespace module::charger {

std::optional<types::iso15118::DcCompatibilityRequest>
to_everest_request(const iso15118::session::feedback::DcCompatibilityRequest& request) {
    types::iso15118::DcCompatibilityRequest out;
    out.request_id = request.request_id;
    switch (request.protocol) {
    case iso15118::ProtocolId::DIN70121:
        out.protocol = types::iso15118::SupportedAppProtocol::DIN70121;
        break;
    case iso15118::ProtocolId::ISO15118_2:
        out.protocol = types::iso15118::SupportedAppProtocol::ISO15118D2;
        break;
    case iso15118::ProtocolId::ISO15118_20:
        out.protocol = types::iso15118::SupportedAppProtocol::ISO15118D20;
        break;
    default:
        return std::nullopt;
    }
    using In = iso15118::message_20::datatypes::ServiceCategory;
    using Out = types::iso15118::ServiceCategory;
    switch (request.service) {
    case In::DC:
        out.service = Out::DC;
        break;
    case In::DC_BPT:
        out.service = Out::DC_BPT;
        break;
    case In::MCS:
        out.service = Out::MCS;
        break;
    case In::MCS_BPT:
        out.service = Out::MCS_BPT;
        break;
    default:
        return std::nullopt;
    }
    if (std::isfinite(request.ev_limits.current))
        out.ev_limits.dc_ev_maximum_current_limit = request.ev_limits.current;
    if (std::isfinite(request.ev_limits.voltage))
        out.ev_limits.dc_ev_maximum_voltage_limit = request.ev_limits.voltage;
    if (request.ev_limits.power and std::isfinite(*request.ev_limits.power)) {
        out.ev_limits.dc_ev_maximum_power_limit = *request.ev_limits.power;
    }
    return out;
}

iso15118::d20::DcCompatibilityResponse to_control_event(const types::iso15118::DcCompatibilityResponse& response) {
    using In = types::iso15118::DcCompatibilityStatus;
    using Out = iso15118::d20::DcCompatibilityStatus;
    iso15118::d20::DcCompatibilityResponse out;
    out.request_id = response.request_id;
    if (response.result.status != In::Accepted and response.result.status != In::Rejected)
        return out;
    if (not response.result.maximum_limits or not response.result.minimum_limits)
        return out;
    const auto& max = *response.result.maximum_limits;
    const auto& min = *response.result.minimum_limits;
    const auto values = {max.evse_maximum_current_limit, max.evse_maximum_power_limit, max.evse_maximum_voltage_limit,
                         min.evse_minimum_current_limit, min.evse_minimum_power_limit, min.evse_minimum_voltage_limit};
    for (const auto value : values) {
        if (not std::isfinite(value) or value < 0.0)
            return out;
    }
    out.status = response.result.status == In::Accepted ? Out::Accepted : Out::Rejected;
    out.limits = {max.evse_maximum_current_limit, max.evse_maximum_power_limit, max.evse_maximum_voltage_limit,
                  min.evse_minimum_current_limit, min.evse_minimum_power_limit, min.evse_minimum_voltage_limit};
    return out;
}

types::iso15118::DcEvseMaximumLimits to_everest_adjusted_limits(const iso15118::d20::DcTransferLimits& limits) {
    namespace dt = iso15118::message_20::datatypes;
    types::iso15118::DcEvseMaximumLimits out;
    out.evse_maximum_current_limit = dt::from_RationalNumber(limits.charge_limits.current.max);
    out.evse_maximum_power_limit = dt::from_RationalNumber(limits.charge_limits.power.max);
    out.evse_maximum_voltage_limit = dt::from_RationalNumber(limits.voltage.max);
    if (limits.discharge_limits.has_value()) {
        out.evse_maximum_discharge_current_limit =
            std::fabs(dt::from_RationalNumber(limits.discharge_limits->current.max));
        out.evse_maximum_discharge_power_limit = std::fabs(dt::from_RationalNumber(limits.discharge_limits->power.max));
    }
    return out;
}

types::iso15118::DcCompatibilityApplied
to_everest_applied(const iso15118::session::feedback::DcCompatibilityApplied& applied) {
    namespace dt = iso15118::message_20::datatypes;
    types::iso15118::DcCompatibilityApplied out;
    out.request_id = applied.request_id;
    out.maximum_limits = to_everest_adjusted_limits(applied.limits);
    auto& minimum = out.minimum_limits;
    minimum.evse_minimum_current_limit = dt::from_RationalNumber(applied.limits.charge_limits.current.min);
    minimum.evse_minimum_power_limit = dt::from_RationalNumber(applied.limits.charge_limits.power.min);
    minimum.evse_minimum_voltage_limit = dt::from_RationalNumber(applied.limits.voltage.min);
    if (applied.limits.discharge_limits.has_value()) {
        minimum.evse_minimum_discharge_current_limit =
            std::fabs(dt::from_RationalNumber(applied.limits.discharge_limits->current.min));
        minimum.evse_minimum_discharge_power_limit =
            std::fabs(dt::from_RationalNumber(applied.limits.discharge_limits->power.min));
    }
    return out;
}

} // namespace module::charger
