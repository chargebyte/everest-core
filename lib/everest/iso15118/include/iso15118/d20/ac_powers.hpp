// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <initializer_list>
#include <optional>

#include <iso15118/message/common_types.hpp>

namespace iso15118::d20 {

namespace dt = message_20::datatypes;

struct AcTargetPower {
    std::optional<dt::RationalNumber> target_active_power;
    std::optional<dt::RationalNumber> target_active_power_L2;
    std::optional<dt::RationalNumber> target_active_power_L3;
    std::optional<dt::RationalNumber> target_reactive_power;
    std::optional<dt::RationalNumber> target_reactive_power_L2;
    std::optional<dt::RationalNumber> target_reactive_power_L3;
    std::optional<dt::RationalNumber> target_frequency;
    // Original aggregate target, retained for responses that send only the sum in the base field.
    std::optional<dt::RationalNumber> target_active_power_total;
};

/// \brief The targets as advertised for the selected connector: the _L2 and _L3 peers only on a three-phase
/// connector.
inline AcTargetPower targets_for_connector(AcTargetPower targets, bool three_phase) {
    if (not three_phase) {
        targets.target_active_power_total = targets.target_active_power;
        targets.target_active_power_L2.reset();
        targets.target_active_power_L3.reset();
        targets.target_reactive_power_L2.reset();
        targets.target_reactive_power_L3.reset();
    }
    return targets;
}

/// \brief The active power target of all phases, for a response that carries the base field alone, which then
/// stands for the sum.
inline std::optional<dt::RationalNumber> total_target_active_power(const AcTargetPower& targets) {
    if (targets.target_active_power_total.has_value()) {
        return targets.target_active_power_total;
    }
    if (not targets.target_active_power.has_value()) {
        return std::nullopt;
    }
    auto total = dt::from_RationalNumber(*targets.target_active_power);
    for (const auto& phase : {targets.target_active_power_L2, targets.target_active_power_L3}) {
        if (phase.has_value()) {
            total += dt::from_RationalNumber(*phase);
        }
    }
    return dt::from_float(total);
}

struct AcPresentPower {
    std::optional<dt::RationalNumber> present_active_power;
    std::optional<dt::RationalNumber> present_active_power_L2;
    std::optional<dt::RationalNumber> present_active_power_L3;
};

} // namespace iso15118::d20
