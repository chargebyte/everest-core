// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "utils.hpp"

#include <atomic>
#include <cmath>

#include <everest/logging.hpp>

#include <iso15118/d20/limits.hpp>
#include <iso15118/message/common_types.hpp>
#include <iso15118/message/dc_charge_parameter_discovery.hpp>
#include <iso15118/message/schedule_exchange.hpp>
#include <iso15118/message/service_detail.hpp>

namespace module::charger {

namespace dt = iso15118::message_20::datatypes;

namespace {
// [V2G20-1035]: the EV sends its discharge limits as <=0, and negative_bidirectional_limits stores
// the EVSE's as <=0. V2XChargingParameters wants >=0, so both merge by magnitude.
float discharge_magnitude(const dt::RationalNumber& value) {
    return std::fabs(dt::from_RationalNumber(value));
}

struct PowerRange {
    float min{0.0f};
    float max{0.0f};
};

struct AcPowerRange {
    PowerRange l1;
    std::optional<PowerRange> l2;
    std::optional<PowerRange> l3;

    PowerRange total() const {
        PowerRange sum = l1;
        for (const auto& phase : {l2, l3}) {
            if (phase.has_value()) {
                sum.min += phase->min;
                sum.max += phase->max;
            }
        }
        return sum;
    }
};

using AcLimit = iso15118::d20::Limit<dt::RationalNumber>;

template <typename Magnitude>
AcPowerRange evse_range(const AcLimit& l1, const std::optional<AcLimit>& l2, const std::optional<AcLimit>& l3,
                        Magnitude magnitude) {
    const auto range = [&magnitude](const std::optional<AcLimit>& limit) -> std::optional<PowerRange> {
        if (not limit.has_value()) {
            return std::nullopt;
        }
        return PowerRange{magnitude(limit->min), magnitude(limit->max)};
    };
    return {{magnitude(l1.min), magnitude(l1.max)}, range(l2), range(l3)};
}

template <typename Magnitude>
AcPowerRange ev_range(const dt::RationalNumber& min, const dt::RationalNumber& max,
                      const std::optional<dt::RationalNumber>& min_l2, const std::optional<dt::RationalNumber>& max_l2,
                      const std::optional<dt::RationalNumber>& min_l3, const std::optional<dt::RationalNumber>& max_l3,
                      Magnitude magnitude) {
    const auto range = [&magnitude](const std::optional<dt::RationalNumber>& phase_min,
                                    const std::optional<dt::RationalNumber>& phase_max) -> std::optional<PowerRange> {
        if (not phase_min.has_value() or not phase_max.has_value()) {
            return std::nullopt;
        }
        return PowerRange{magnitude(*phase_min), magnitude(*phase_max)};
    };
    return {{magnitude(min), magnitude(max)}, range(min_l2, max_l2), range(min_l3, max_l3)};
}

// V2XChargingParameters carries the sum of all phases in the unsuffixed field unless both L2 and L3 are given,
// so the phases are merged one by one only when both sides provide all three. An EV total is assumed to be
// drawn evenly from the EVSE phases, so the most restrictive phase bounds every share.
AcPowerRange merge_ac_ranges(const AcPowerRange& evse, const AcPowerRange& ev) {
    const auto merge = [](const PowerRange& a, const PowerRange& b) {
        return PowerRange{std::max(a.min, b.min), std::min(a.max, b.max)};
    };
    const auto per_phase = evse.l2.has_value() and evse.l3.has_value() and ev.l2.has_value() and ev.l3.has_value();
    if (per_phase) {
        return {merge(evse.l1, ev.l1), merge(*evse.l2, *ev.l2), merge(*evse.l3, *ev.l3)};
    }
    if (ev.l2.has_value() or ev.l3.has_value()) {
        return {merge(evse.total(), ev.total()), std::nullopt, std::nullopt};
    }

    const auto phase_count = 1.0f + (evse.l2.has_value() ? 1.0f : 0.0f) + (evse.l3.has_value() ? 1.0f : 0.0f);
    auto share = merge(evse.l1, PowerRange{ev.l1.min / phase_count, ev.l1.max / phase_count});
    for (const auto& phase : {evse.l2, evse.l3}) {
        if (phase.has_value()) {
            share = merge(*phase, share);
        }
    }
    return {{share.min * phase_count, share.max * phase_count}, std::nullopt, std::nullopt};
}

dt::Parameter convert_parameter(const types::iso15118_vas::Parameter& parameter) {
    dt::Parameter out;
    out.name = parameter.name;

    if (parameter.value.bool_value.has_value()) {
        out.value = parameter.value.bool_value.value();
    } else if (parameter.value.int_value.has_value()) {
        out.value = static_cast<int32_t>(parameter.value.int_value.value());
    } else if (parameter.value.short_value.has_value()) {
        out.value = static_cast<int16_t>(parameter.value.short_value.value());
    } else if (parameter.value.byte_value.has_value()) {
        out.value = static_cast<int8_t>(parameter.value.byte_value.value());
    } else if (parameter.value.rational_number.has_value()) {
        out.value = dt::from_float(parameter.value.rational_number.value());
    } else if (parameter.value.finite_string.has_value()) {
        out.value = parameter.value.finite_string.value();
    } else {
        throw std::invalid_argument("Invalid ParameterValue in convert_parameter: " + parameter.name +
                                    " has no value set");
    }

    return out;
}

dt::ParameterSet convert_parameter_set(const types::iso15118_vas::ParameterSet& parameter_set) {
    dt::ParameterSet out;
    out.id = parameter_set.set_id;

    for (const auto& parameter : parameter_set.parameters) {
        const auto* ptr = out.parameter.try_emplace_back(convert_parameter(parameter));

        if (ptr == nullptr) {
            EVLOG_warning << "VAS parameter set is bigger then 32";
            break;
        }
    }

    return out;
}
} // namespace

std::string to_hex_string(const iso15118::io::StreamInputView& frame) {
    static constexpr char HEX_DIGITS[] = "0123456789abcdef";

    std::string out;
    if (frame.payload == nullptr) {
        return out;
    }
    out.reserve(frame.payload_len * 2);
    for (std::size_t i = 0; i < frame.payload_len; ++i) {
        out.push_back(HEX_DIGITS[frame.payload[i] >> 4]);
        out.push_back(HEX_DIGITS[frame.payload[i] & 0x0f]);
    }
    return out;
}

std::string to_base64_string(const iso15118::io::StreamInputView& frame) {
    static constexpr char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    std::string out;
    if (frame.payload == nullptr) {
        return out;
    }
    out.reserve(((frame.payload_len + 2) / 3) * 4);

    std::size_t i = 0;
    for (; i + 2 < frame.payload_len; i += 3) {
        const uint32_t triple = (static_cast<uint32_t>(frame.payload[i]) << 16) |
                                (static_cast<uint32_t>(frame.payload[i + 1]) << 8) |
                                static_cast<uint32_t>(frame.payload[i + 2]);
        out.push_back(ALPHABET[(triple >> 18) & 0x3f]);
        out.push_back(ALPHABET[(triple >> 12) & 0x3f]);
        out.push_back(ALPHABET[(triple >> 6) & 0x3f]);
        out.push_back(ALPHABET[triple & 0x3f]);
    }

    const auto remaining = frame.payload_len - i;
    if (remaining == 1) {
        const uint32_t triple = static_cast<uint32_t>(frame.payload[i]) << 16;
        out.push_back(ALPHABET[(triple >> 18) & 0x3f]);
        out.push_back(ALPHABET[(triple >> 12) & 0x3f]);
        out.append("==");
    } else if (remaining == 2) {
        const uint32_t triple =
            (static_cast<uint32_t>(frame.payload[i]) << 16) | (static_cast<uint32_t>(frame.payload[i + 1]) << 8);
        out.push_back(ALPHABET[(triple >> 18) & 0x3f]);
        out.push_back(ALPHABET[(triple >> 12) & 0x3f]);
        out.push_back(ALPHABET[(triple >> 6) & 0x3f]);
        out.push_back('=');
    }
    return out;
}

types::iso15118::AppProtocol convert_app_protocol(const iso15118::message_20::SupportedAppProtocol& app_protocol) {
    types::iso15118::AppProtocol result;
    result.protocol_namespace = app_protocol.protocol_namespace;
    result.priority = app_protocol.priority;
    result.schema_id = app_protocol.schema_id;
    result.version_number_major = static_cast<int32_t>(app_protocol.version_number_major);
    result.version_number_minor = static_cast<int32_t>(app_protocol.version_number_minor);
    return result;
}

types::iso15118::EvInformation convert_ev_info(const iso15118::d20::EVInformation& ev_info) {
    types::iso15118::EvInformation result;
    result.evcc_id = ev_info.evcc_id;
    result.selected_protocol = convert_app_protocol(ev_info.selected_app_protocol);
    result.supported_protocols.Protocols.reserve(ev_info.ev_supported_app_protocols.size());
    for (const auto& supported_app : ev_info.ev_supported_app_protocols) {
        result.supported_protocols.Protocols.push_back(convert_app_protocol(supported_app));
    }
    result.tls_leaf_certificate = ev_info.ev_tls_leaf_cert;
    result.tls_sub_ca_1_certificate = ev_info.ev_tls_sub_ca_1_cert;
    result.tls_sub_ca_2_certificate = ev_info.ev_tls_sub_ca_2_cert;
    result.tls_root_certificate = ev_info.ev_tls_root_cert;
    return result;
}

types::iso15118::DcChargeDynamicModeValues convert_dynamic_values(const dt::Dynamic_DC_CLReqControlMode& in) {
    return {dt::from_RationalNumber(in.target_energy_request),
            dt::from_RationalNumber(in.max_energy_request),
            dt::from_RationalNumber(in.min_energy_request),
            dt::from_RationalNumber(in.max_charge_power),
            dt::from_RationalNumber(in.min_charge_power),
            dt::from_RationalNumber(in.max_charge_current),
            dt::from_RationalNumber(in.max_voltage),
            dt::from_RationalNumber(in.min_voltage),
            convert_from_optional(in.departure_time),
            std::nullopt,
            std::nullopt,
            std::nullopt,
            std::nullopt,
            std::nullopt};
}

types::iso15118::DcChargeDynamicModeValues convert_dynamic_values(const dt::BPT_Dynamic_DC_CLReqControlMode& in) {
    return {dt::from_RationalNumber(in.target_energy_request), dt::from_RationalNumber(in.max_energy_request),
            dt::from_RationalNumber(in.min_energy_request),    dt::from_RationalNumber(in.max_charge_power),
            dt::from_RationalNumber(in.min_charge_power),      dt::from_RationalNumber(in.max_charge_current),
            dt::from_RationalNumber(in.max_voltage),           dt::from_RationalNumber(in.min_voltage),
            convert_from_optional(in.departure_time),          dt::from_RationalNumber(in.max_discharge_power),
            dt::from_RationalNumber(in.min_discharge_power),   dt::from_RationalNumber(in.max_discharge_current),
            convert_from_optional(in.max_v2x_energy_request),  convert_from_optional(in.min_v2x_energy_request)};
}

template <>
void fill_v2x_charging_parameters(types::iso15118::V2XChargingParameters& out_params,
                                  const iso15118::d20::DcTransferLimits& evse_limits,
                                  const dt::DC_CPDReqEnergyTransferMode& ev_limits) {
    // As per the OCPP 2.1 spec (2.109) we should use the MIN/MAX function between EV and EVSE
    out_params.min_charge_power = std::max(dt::from_RationalNumber(evse_limits.charge_limits.power.min),
                                           dt::from_RationalNumber(ev_limits.min_charge_power));
    out_params.max_charge_power = std::min(dt::from_RationalNumber(evse_limits.charge_limits.power.max),
                                           dt::from_RationalNumber(ev_limits.max_charge_power));

    out_params.min_charge_current = std::max(dt::from_RationalNumber(evse_limits.charge_limits.current.min),
                                             dt::from_RationalNumber(ev_limits.min_charge_current));
    out_params.max_charge_current = std::min(dt::from_RationalNumber(evse_limits.charge_limits.current.max),
                                             dt::from_RationalNumber(ev_limits.max_charge_current));

    out_params.min_voltage =
        std::max(dt::from_RationalNumber(evse_limits.voltage.min), dt::from_RationalNumber(ev_limits.min_voltage));
    out_params.max_voltage =
        std::min(dt::from_RationalNumber(evse_limits.voltage.max), dt::from_RationalNumber(ev_limits.max_voltage));

    out_params.target_soc = ev_limits.target_soc;
}

template <>
void fill_v2x_charging_parameters(types::iso15118::V2XChargingParameters& out_params,
                                  const iso15118::d20::DcTransferLimits& evse_limits,
                                  const dt::BPT_DC_CPDReqEnergyTransferMode& ev_limits) {
    // Fill in the common data
    fill_v2x_charging_parameters<iso15118::d20::DcTransferLimits, dt::DC_CPDReqEnergyTransferMode>(
        out_params, evse_limits, static_cast<const dt::DC_CPDReqEnergyTransferMode&>(ev_limits));

    // Fill in the bidi data
    if (evse_limits.discharge_limits.has_value()) {
        const auto& evse_discharge_limits = evse_limits.discharge_limits.value();

        out_params.min_discharge_power = std::max(discharge_magnitude(evse_discharge_limits.power.min),
                                                  discharge_magnitude(ev_limits.min_discharge_power));
        out_params.max_discharge_power = std::min(discharge_magnitude(evse_discharge_limits.power.max),
                                                  discharge_magnitude(ev_limits.max_discharge_power));

        out_params.min_discharge_current = std::max(discharge_magnitude(evse_discharge_limits.current.min),
                                                    discharge_magnitude(ev_limits.min_discharge_current));
        out_params.max_discharge_current = std::min(discharge_magnitude(evse_discharge_limits.current.max),
                                                    discharge_magnitude(ev_limits.max_discharge_current));
    }
}

template <>
void fill_v2x_charging_parameters(types::iso15118::V2XChargingParameters& out_params,
                                  const iso15118::d20::AcTransferLimits& evse_limits,
                                  const dt::AC_CPDReqEnergyTransferMode& ev_limits) {
    // As per the OCPP 2.1 spec (2.109) we should use the MIN/MAX function between EV and EVSE
    const auto value = [](const dt::RationalNumber& number) { return dt::from_RationalNumber(number); };
    const auto merged = merge_ac_ranges(
        evse_range(evse_limits.charge_power, evse_limits.charge_power_L2, evse_limits.charge_power_L3, value),
        ev_range(ev_limits.min_charge_power, ev_limits.max_charge_power, ev_limits.min_charge_power_L2,
                 ev_limits.max_charge_power_L2, ev_limits.min_charge_power_L3, ev_limits.max_charge_power_L3, value));

    out_params.min_charge_power = merged.l1.min;
    out_params.max_charge_power = merged.l1.max;
    if (merged.l2.has_value() and merged.l3.has_value()) {
        out_params.min_charge_power_l2 = merged.l2->min;
        out_params.max_charge_power_l2 = merged.l2->max;
        out_params.min_charge_power_l3 = merged.l3->min;
        out_params.max_charge_power_l3 = merged.l3->max;
    }
}

template <>
void fill_v2x_charging_parameters(types::iso15118::V2XChargingParameters& out_params,
                                  const iso15118::d20::AcTransferLimits& evse_limits,
                                  const dt::BPT_AC_CPDReqEnergyTransferMode& ev_limits) {
    // Fill in the common data
    fill_v2x_charging_parameters<iso15118::d20::AcTransferLimits, dt::AC_CPDReqEnergyTransferMode>(
        out_params, evse_limits, static_cast<const dt::AC_CPDReqEnergyTransferMode&>(ev_limits));

    if (evse_limits.discharge_power.has_value()) {
        const auto merged = merge_ac_ranges(
            evse_range(evse_limits.discharge_power.value(), evse_limits.discharge_power_L2,
                       evse_limits.discharge_power_L3, discharge_magnitude),
            ev_range(ev_limits.min_discharge_power, ev_limits.max_discharge_power, ev_limits.min_discharge_power_L2,
                     ev_limits.max_discharge_power_L2, ev_limits.min_discharge_power_L3,
                     ev_limits.max_discharge_power_L3, discharge_magnitude));

        out_params.min_discharge_power = merged.l1.min;
        out_params.max_discharge_power = merged.l1.max;
        if (merged.l2.has_value() and merged.l3.has_value()) {
            out_params.min_discharge_power_l2 = merged.l2->min;
            out_params.max_discharge_power_l2 = merged.l2->max;
            out_params.min_discharge_power_l3 = merged.l3->min;
            out_params.max_discharge_power_l3 = merged.l3->max;
        }
    }
}

template <>
void fill_v2x_charging_parameters(types::iso15118::V2XChargingParameters& out_params,
                                  const dt::Scheduled_SEReqControlMode& ev_control_mode) {
    out_params.ev_target_energy_request = convert_from_optional(ev_control_mode.target_energy);
    out_params.ev_min_energy_request = convert_from_optional(ev_control_mode.min_energy);
    out_params.ev_max_energy_request = convert_from_optional(ev_control_mode.max_energy);
}

template <>
void fill_v2x_charging_parameters(types::iso15118::V2XChargingParameters& out_params,
                                  const dt::Dynamic_SEReqControlMode& ev_control_mode) {
    out_params.ev_target_energy_request = dt::from_RationalNumber(ev_control_mode.target_energy);
    out_params.ev_min_energy_request = dt::from_RationalNumber(ev_control_mode.min_energy);
    out_params.ev_max_energy_request = dt::from_RationalNumber(ev_control_mode.max_energy);

    out_params.ev_min_v2xenergy_request = convert_from_optional(ev_control_mode.min_v2x_energy);
    out_params.ev_max_v2xenergy_request = convert_from_optional(ev_control_mode.max_v2x_energy);
}

everest::lib::util::fixed_vector<dt::ParameterSet, 32>
convert_parameter_set_list(const std::vector<types::iso15118_vas::ParameterSet>& parameter_set_list) {
    everest::lib::util::fixed_vector<dt::ParameterSet, 32> out;
    for (const auto& parameter_set : parameter_set_list) {
        const auto* ptr = out.try_emplace_back(convert_parameter_set(parameter_set));

        if (ptr == nullptr) {
            EVLOG_warning << "VAS parameter set list is bigger then 32";
            break;
        }
    }
    return out;
}

AcPhasePower split_ac_power(const types::units::Power& power, std::size_t phase_count, AcPhaseSigns signs) {
    AcPhasePower out{power.total, power.L2, power.L3};
    if (power.L1.has_value()) {
        out.l1 = power.L1.value();
        return out;
    }

    if (not power.L2.has_value() and not power.L3.has_value()) {
        if (phase_count == 3) {
            // The total does not tell how it is split, so an asymmetric source must send its phases.
            static std::atomic_flag warned = ATOMIC_FLAG_INIT;
            if (not warned.test_and_set()) {
                EVLOG_warning << "AC power " << power.total
                              << " W without phase values, assuming an even split over three phases";
            }
            const auto share = power.total / 3.0f;
            return {share, share, share};
        }
        return out;
    }

    out.l1 = power.total - out.l2.value_or(0.0f) - out.l3.value_or(0.0f);
    const auto sign_flipped = (power.total >= 0.0f) ? out.l1 < 0.0f : out.l1 > 0.0f;
    if (signs == AcPhaseSigns::FollowTotal and sign_flipped) {
        EVLOG_warning << "AC power without L1: total " << power.total
                      << " W is inconsistent with the given phases, using 0 W for L1";
        out.l1 = 0.0f;
    }
    return out;
}

iso15118::d20::AcTargetPower to_ac_target_power(const types::iso15118::AcTargetValues& target_values,
                                               std::size_t phase_count) {
    iso15118::d20::AcTargetPower out;
    const auto active = split_ac_power(target_values.target_active_power, phase_count, AcPhaseSigns::FollowTotal);
    out.target_active_power = dt::from_float(active.l1);
    out.target_active_power_total = dt::from_float(target_values.target_active_power.total);
    out.target_active_power_L2 = convert_from_optional(active.l2);
    out.target_active_power_L3 = convert_from_optional(active.l3);
    if (target_values.target_reactive_power.has_value()) {
        const auto& reactive_in = target_values.target_reactive_power.value();
        const auto reactive = split_ac_power({reactive_in.total, reactive_in.L1, reactive_in.L2, reactive_in.L3},
                                             phase_count, AcPhaseSigns::Mixed);
        out.target_reactive_power = dt::from_float(reactive.l1);
        out.target_reactive_power_L2 = convert_from_optional(reactive.l2);
        out.target_reactive_power_L3 = convert_from_optional(reactive.l3);
    }
    out.target_frequency = convert_from_optional(target_values.target_frequency);
    return out;
}

void apply_ac_power_bound(iso15118::d20::Limit<dt::RationalNumber>& l1,
                          std::optional<iso15118::d20::Limit<dt::RationalNumber>>& l2,
                          std::optional<iso15118::d20::Limit<dt::RationalNumber>>& l3, const AcPhasePower& power,
                          AcLimitBound bound) {
    const auto set = [bound](iso15118::d20::Limit<dt::RationalNumber>& limit, float value) {
        auto& field = (bound == AcLimitBound::Max) ? limit.max : limit.min;
        field = dt::from_float(value);
    };
    const auto apply_phase = [&](std::optional<iso15118::d20::Limit<dt::RationalNumber>>& limit,
                                 const std::optional<float>& value) {
        if (bound == AcLimitBound::Max) {
            if (not value.has_value()) {
                limit.reset();
                return;
            }
            if (not limit.has_value()) {
                limit.emplace(iso15118::d20::Limit<dt::RationalNumber>{dt::from_float(0.0f), dt::from_float(0.0f)});
            }
        }
        if (limit.has_value() and value.has_value()) {
            set(*limit, *value);
        }
    };

    set(l1, power.l1);
    apply_phase(l2, power.l2);
    apply_phase(l3, power.l3);
}

namespace {
AcPhasePower discharge_phase_power(const types::units::Power& power, std::size_t phase_count,
                                   bool negative_bidirectional_limits) {
    auto phases = split_ac_power(power, phase_count, AcPhaseSigns::FollowTotal);
    if (negative_bidirectional_limits) {
        phases.l1 = -std::fabs(phases.l1);
        if (phases.l2.has_value()) {
            phases.l2 = -std::fabs(*phases.l2);
        }
        if (phases.l3.has_value()) {
            phases.l3 = -std::fabs(*phases.l3);
        }
    }
    return phases;
}

void apply_ac_bound(iso15118::d20::AcTransferLimits& limits, const types::units::Power& charge,
                    const std::optional<types::units::Power>& discharge, std::size_t phase_count,
                    bool negative_bidirectional_limits, AcLimitBound bound) {
    apply_ac_power_bound(limits.charge_power, limits.charge_power_L2, limits.charge_power_L3,
                         split_ac_power(charge, phase_count, AcPhaseSigns::FollowTotal), bound);
    if (discharge.has_value()) {
        auto& discharge_power =
            limits.discharge_power.has_value() ? limits.discharge_power.value() : limits.discharge_power.emplace();
        apply_ac_power_bound(discharge_power, limits.discharge_power_L2, limits.discharge_power_L3,
                             discharge_phase_power(discharge.value(), phase_count, negative_bidirectional_limits),
                             bound);
    }
}
} // namespace

std::size_t ac_phase_count(const std::optional<types::iso15118::AcEvseMaximumPower>& maximum,
                           bool three_phase_connector) {
    const auto has_phases = [](const types::units::Power& power) {
        return power.L2.has_value() and power.L3.has_value();
    };
    if (three_phase_connector or (maximum.has_value() and has_phases(maximum->charge_power))) {
        return 3;
    }
    return 1;
}

void apply_ac_limits(iso15118::d20::AcTransferLimits& limits,
                     const std::optional<types::iso15118::AcEvseMaximumPower>& maximum,
                     const std::optional<types::iso15118::AcEvseMinimumPower>& minimum, std::size_t phase_count,
                     bool negative_bidirectional_limits) {
    if (maximum.has_value()) {
        apply_ac_bound(limits, maximum->charge_power, maximum->discharge_power, phase_count,
                       negative_bidirectional_limits, AcLimitBound::Max);
    }
    if (minimum.has_value()) {
        apply_ac_bound(limits, minimum->charge_power, minimum->discharge_power, phase_count,
                       negative_bidirectional_limits, AcLimitBound::Min);
    }
}

float total_ac_charge_power(const iso15118::d20::AcTransferLimits& limits) {
    const auto phase_max = [](const std::optional<iso15118::d20::Limit<dt::RationalNumber>>& limit) {
        return limit.has_value() ? dt::from_RationalNumber(limit->max) : 0.0f;
    };
    return dt::from_RationalNumber(limits.charge_power.max) + phase_max(limits.charge_power_L2) +
           phase_max(limits.charge_power_L3);
}

namespace {
// Sum the per-phase AC power components (L1 mandatory) into a Power carrying the total and per-phase breakdown.
types::units::Power make_ac_power(const dt::RationalNumber& l1, const std::optional<dt::RationalNumber>& l2,
                                  const std::optional<dt::RationalNumber>& l3) {
    const auto v1 = dt::from_RationalNumber(l1);
    const auto v2 = convert_from_optional(l2);
    const auto v3 = convert_from_optional(l3);
    return {v1 + v2.value_or(0.0) + v3.value_or(0.0), std::make_optional<float>(v1), v2, v3};
}

// Same, but every phase is optional: returns nullopt unless at least one phase is present.
std::optional<types::units::Power> make_ac_power(const std::optional<dt::RationalNumber>& l1,
                                                 const std::optional<dt::RationalNumber>& l2,
                                                 const std::optional<dt::RationalNumber>& l3) {
    const auto v1 = convert_from_optional(l1);
    const auto v2 = convert_from_optional(l2);
    const auto v3 = convert_from_optional(l3);
    if (not v1.has_value() and not v2.has_value() and not v3.has_value()) {
        return std::nullopt;
    }
    return types::units::Power{v1.value_or(0.0) + v2.value_or(0.0) + v3.value_or(0.0), v1, v2, v3};
}
} // namespace

types::iso15118::AcEvPowerLimits fill_ac_ev_power_limits(const dt::AC_CPDReqEnergyTransferMode& mode) {
    types::iso15118::AcEvPowerLimits limits;
    limits.max_charge_power = make_ac_power(mode.max_charge_power, mode.max_charge_power_L2, mode.max_charge_power_L3);
    limits.min_charge_power = make_ac_power(mode.min_charge_power, mode.min_charge_power_L2, mode.min_charge_power_L3);
    return limits;
}

types::iso15118::AcEvPowerLimits fill_ac_ev_power_limits(const dt::BPT_AC_CPDReqEnergyTransferMode& mode) {
    types::iso15118::AcEvPowerLimits limits;
    limits.max_charge_power = make_ac_power(mode.max_charge_power, mode.max_charge_power_L2, mode.max_charge_power_L3);
    limits.min_charge_power = make_ac_power(mode.min_charge_power, mode.min_charge_power_L2, mode.min_charge_power_L3);
    limits.max_discharge_power =
        make_ac_power(mode.max_discharge_power, mode.max_discharge_power_L2, mode.max_discharge_power_L3);
    limits.min_discharge_power =
        make_ac_power(mode.min_discharge_power, mode.min_discharge_power_L2, mode.min_discharge_power_L3);
    return limits;
}

types::iso15118::AcEvPowerLimits fill_ac_ev_power_limits(const dt::Dynamic_AC_CLReqControlMode& mode) {
    types::iso15118::AcEvPowerLimits limits;
    limits.max_charge_power = make_ac_power(mode.max_charge_power, mode.max_charge_power_L2, mode.max_charge_power_L3);
    limits.min_charge_power = make_ac_power(mode.min_charge_power, mode.min_charge_power_L2, mode.min_charge_power_L3);
    return limits;
}

types::iso15118::AcEvPowerLimits fill_ac_ev_power_limits(const dt::BPT_Dynamic_AC_CLReqControlMode& mode) {
    types::iso15118::AcEvPowerLimits limits;
    limits.max_charge_power = make_ac_power(mode.max_charge_power, mode.max_charge_power_L2, mode.max_charge_power_L3);
    limits.min_charge_power = make_ac_power(mode.min_charge_power, mode.min_charge_power_L2, mode.min_charge_power_L3);
    limits.max_discharge_power =
        make_ac_power(mode.max_discharge_power, mode.max_discharge_power_L2, mode.max_discharge_power_L3);
    limits.min_discharge_power =
        make_ac_power(mode.min_discharge_power, mode.min_discharge_power_L2, mode.min_discharge_power_L3);
    return limits;
}

types::iso15118::AcEvPowerLimits fill_ac_ev_power_limits(const dt::Scheduled_AC_CLReqControlMode& mode) {
    types::iso15118::AcEvPowerLimits limits;
    limits.max_charge_power = make_ac_power(mode.max_charge_power, mode.max_charge_power_L2, mode.max_charge_power_L3);
    limits.min_charge_power = make_ac_power(mode.min_charge_power, mode.min_charge_power_L2, mode.min_charge_power_L3);
    return limits;
}

types::iso15118::AcEvPowerLimits fill_ac_ev_power_limits(const dt::BPT_Scheduled_AC_CLReqControlMode& mode) {
    types::iso15118::AcEvPowerLimits limits;
    limits.max_charge_power = make_ac_power(mode.max_charge_power, mode.max_charge_power_L2, mode.max_charge_power_L3);
    limits.min_charge_power = make_ac_power(mode.min_charge_power, mode.min_charge_power_L2, mode.min_charge_power_L3);
    limits.max_discharge_power =
        make_ac_power(mode.max_discharge_power, mode.max_discharge_power_L2, mode.max_discharge_power_L3);
    limits.min_discharge_power =
        make_ac_power(mode.min_discharge_power, mode.min_discharge_power_L2, mode.min_discharge_power_L3);
    return limits;
}

types::iso15118::AcEvPowerLimits fill_ac_ev_power_limits(const dt::DER_AC_CPDReqEnergyTransferMode& mode) {
    // TODO(ml): surface the DER-only fields (processing, session_total_discharge_energy_available,
    // reactive_power_limits) once needed.
    types::iso15118::AcEvPowerLimits limits;
    limits.max_charge_power = make_ac_power(mode.max_charge_power, mode.max_charge_power_L2, mode.max_charge_power_L3);
    limits.min_charge_power = make_ac_power(mode.min_charge_power, mode.min_charge_power_L2, mode.min_charge_power_L3);
    limits.max_discharge_power =
        make_ac_power(mode.max_discharge_power, mode.max_discharge_power_L2, mode.max_discharge_power_L3);
    limits.min_discharge_power =
        make_ac_power(mode.min_discharge_power, mode.min_discharge_power_L2, mode.min_discharge_power_L3);
    return limits;
}

types::iso15118::AcEvPowerLimits fill_ac_ev_power_limits(const dt::DER_Scheduled_AC_CLReqControlMode& mode) {
    // Charge fields are optional (Scheduled base); discharge L1 is mandatory in the DER variant.
    types::iso15118::AcEvPowerLimits limits;
    limits.max_charge_power = make_ac_power(mode.max_charge_power, mode.max_charge_power_L2, mode.max_charge_power_L3);
    limits.min_charge_power = make_ac_power(mode.min_charge_power, mode.min_charge_power_L2, mode.min_charge_power_L3);
    limits.max_discharge_power =
        make_ac_power(mode.max_discharge_power, mode.max_discharge_power_L2, mode.max_discharge_power_L3);
    limits.min_discharge_power =
        make_ac_power(mode.min_discharge_power, mode.min_discharge_power_L2, mode.min_discharge_power_L3);
    return limits;
}

types::iso15118::AcEvPowerLimits fill_ac_ev_power_limits(const dt::DER_Dynamic_AC_CLReqControlMode& mode) {
    types::iso15118::AcEvPowerLimits limits;
    limits.max_charge_power = make_ac_power(mode.max_charge_power, mode.max_charge_power_L2, mode.max_charge_power_L3);
    limits.min_charge_power = make_ac_power(mode.min_charge_power, mode.min_charge_power_L2, mode.min_charge_power_L3);
    limits.max_discharge_power =
        make_ac_power(mode.max_discharge_power, mode.max_discharge_power_L2, mode.max_discharge_power_L3);
    limits.min_discharge_power =
        make_ac_power(mode.min_discharge_power, mode.min_discharge_power_L2, mode.min_discharge_power_L3);
    return limits;
}

types::iso15118::AcEvPowerLimits fill_ac_ev_power_limits(const dt::sae::DER_SAE_AC_CPDReqEnergyTransferMode& mode) {
    // The apparent, reactive and excitation limits have no AcEvPowerLimits counterpart and are not surfaced.
    types::iso15118::AcEvPowerLimits limits;
    limits.max_charge_power = make_ac_power(mode.max_charge_power, mode.max_charge_power_L2, mode.max_charge_power_L3);
    limits.min_charge_power = make_ac_power(mode.min_charge_power, mode.min_charge_power_L2, mode.min_charge_power_L3);
    limits.max_discharge_power =
        make_ac_power(mode.maximum_discharge_power, mode.maximum_discharge_power_L2, mode.maximum_discharge_power_L3);
    limits.min_discharge_power =
        make_ac_power(mode.minimum_discharge_power, mode.minimum_discharge_power_L2, mode.minimum_discharge_power_L3);
    return limits;
}

types::iso15118::AcEvPowerLimits fill_ac_ev_power_limits(const dt::sae::DER_Scheduled_AC_CLReqControlMode& mode) {
    types::iso15118::AcEvPowerLimits limits;
    limits.max_charge_power = make_ac_power(mode.max_charge_power, mode.max_charge_power_L2, mode.max_charge_power_L3);
    limits.min_charge_power = make_ac_power(mode.min_charge_power, mode.min_charge_power_L2, mode.min_charge_power_L3);
    limits.max_discharge_power =
        make_ac_power(mode.maximum_discharge_power, mode.maximum_discharge_power_L2, mode.maximum_discharge_power_L3);
    limits.min_discharge_power =
        make_ac_power(mode.minimum_discharge_power, mode.minimum_discharge_power_L2, mode.minimum_discharge_power_L3);
    return limits;
}

types::iso15118::AcEvPowerLimits fill_ac_ev_power_limits(const dt::sae::DER_Dynamic_AC_CLReqControlMode& mode) {
    types::iso15118::AcEvPowerLimits limits;
    limits.max_charge_power = make_ac_power(mode.max_charge_power, mode.max_charge_power_L2, mode.max_charge_power_L3);
    limits.min_charge_power = make_ac_power(mode.min_charge_power, mode.min_charge_power_L2, mode.min_charge_power_L3);
    limits.max_discharge_power =
        make_ac_power(mode.maximum_discharge_power, mode.maximum_discharge_power_L2, mode.maximum_discharge_power_L3);
    limits.min_discharge_power =
        make_ac_power(mode.minimum_discharge_power, mode.minimum_discharge_power_L2, mode.minimum_discharge_power_L3);
    return limits;
}

types::iso15118::AcEvPresentPowerValues fill_ac_ev_present_power_values(const dt::Dynamic_AC_CLReqControlMode& mode) {
    types::iso15118::AcEvPresentPowerValues present_values{};

    const auto present_active_power_L1 = dt::from_RationalNumber(mode.present_active_power);
    const auto present_active_power_L2 = convert_from_optional(mode.present_active_power_L2);
    const auto present_active_power_L3 = convert_from_optional(mode.present_active_power_L3);
    const auto present_active_power_total =
        present_active_power_L1 + present_active_power_L2.value_or(0.0) + present_active_power_L3.value_or(0.0);

    const auto present_reactive_power_L1 = dt::from_RationalNumber(mode.present_reactive_power);
    const auto present_reactive_power_L2 = convert_from_optional(mode.present_reactive_power_L2);
    const auto present_reactive_power_L3 = convert_from_optional(mode.present_reactive_power_L3);
    const auto present_reactive_power_total =
        present_reactive_power_L1 + present_reactive_power_L2.value_or(0.0) + present_reactive_power_L3.value_or(0.0);

    present_values.present_active_power = {present_active_power_total, present_active_power_L1, present_active_power_L2,
                                           present_active_power_L3};

    present_values.present_reactive_power = {present_reactive_power_total, present_reactive_power_L1,
                                             present_reactive_power_L2, present_reactive_power_L3};

    return present_values;
}

types::iso15118::AcEvPresentPowerValues fill_ac_ev_present_power_values(const dt::Scheduled_AC_CLReqControlMode& mode) {
    types::iso15118::AcEvPresentPowerValues present_values{};

    const auto present_active_power_L1 = dt::from_RationalNumber(mode.present_active_power);
    const auto present_active_power_L2 = convert_from_optional(mode.present_active_power_L2);
    const auto present_active_power_L3 = convert_from_optional(mode.present_active_power_L3);
    const auto present_active_power_total =
        present_active_power_L1 + present_active_power_L2.value_or(0.0) + present_active_power_L3.value_or(0.0);

    const auto present_reactive_power_L1 = convert_from_optional(mode.present_reactive_power);
    const auto present_reactive_power_L2 = convert_from_optional(mode.present_reactive_power_L2);
    const auto present_reactive_power_L3 = convert_from_optional(mode.present_reactive_power_L3);
    const auto present_reactive_power_total = present_reactive_power_L1.value_or(0.0) +
                                              present_reactive_power_L2.value_or(0.0) +
                                              present_reactive_power_L3.value_or(0.0);

    present_values.present_active_power = {present_active_power_total, present_active_power_L1, present_active_power_L2,
                                           present_active_power_L3};

    present_values.present_reactive_power =
        (present_reactive_power_L1.has_value() or present_reactive_power_L2.has_value() or
         present_reactive_power_L3.has_value())
            ? std::make_optional<types::units::Power>({present_reactive_power_total, present_reactive_power_L1,
                                                       present_reactive_power_L2, present_reactive_power_L3})
            : std::nullopt;

    return present_values;
}

} // namespace module::charger
