// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <optional>

#include <iso15118/d20/limits.hpp>
#include <iso15118/message/ac_charge_parameter_discovery.hpp>
#include <iso15118/message/common_types.hpp>

#include "der_setup.hpp"
#include "utils.hpp"

namespace dt = iso15118::message_20::datatypes;
using module::charger::ac_phase_count;
using module::charger::AcLimitBound;
using module::charger::AcPhaseSigns;
using module::charger::apply_ac_limits;
using module::charger::apply_ac_power_bound;
using module::charger::split_ac_power;
using module::charger::to_ac_target_power;
using module::charger::total_ac_charge_power;

namespace {

constexpr float PHASE_W = 7360.0f; // 32 A at 230 V
constexpr float TOTAL_W = 3 * PHASE_W;

types::units::Power three_phase(float per_phase) {
    return {3 * per_phase, per_phase, per_phase, per_phase};
}

types::units::Power single_phase(float per_phase) {
    return {per_phase, per_phase, std::nullopt, std::nullopt};
}

float value(const dt::RationalNumber& number) {
    return dt::from_RationalNumber(number);
}

iso15118::d20::AcTransferLimits apply(const types::units::Power& max, const types::units::Power& min) {
    iso15118::d20::AcTransferLimits limits{};
    apply_ac_power_bound(limits.charge_power, limits.charge_power_L2, limits.charge_power_L3,
                         split_ac_power(max, 1, AcPhaseSigns::FollowTotal), AcLimitBound::Max);
    apply_ac_power_bound(limits.charge_power, limits.charge_power_L2, limits.charge_power_L3,
                         split_ac_power(min, 1, AcPhaseSigns::FollowTotal), AcLimitBound::Min);
    return limits;
}

} // namespace

TEST(AcPhaseLimitsTest, three_phase_input_maps_l1_into_the_unsuffixed_limit) {
    const auto limits = apply(three_phase(PHASE_W), three_phase(1380.0f));

    EXPECT_FLOAT_EQ(value(limits.charge_power.max), PHASE_W);
    EXPECT_FLOAT_EQ(value(limits.charge_power.min), 1380.0f);
    ASSERT_TRUE(limits.charge_power_L2.has_value());
    ASSERT_TRUE(limits.charge_power_L3.has_value());
    EXPECT_FLOAT_EQ(value(limits.charge_power_L2->max), PHASE_W);
    EXPECT_FLOAT_EQ(value(limits.charge_power_L2->min), 1380.0f);
    EXPECT_FLOAT_EQ(value(limits.charge_power_L3->max), PHASE_W);
    EXPECT_FLOAT_EQ(value(limits.charge_power_L3->min), 1380.0f);
    EXPECT_FLOAT_EQ(total_ac_charge_power(limits), TOTAL_W);
}

TEST(AcPhaseLimitsTest, single_phase_input_has_no_l2_l3) {
    const auto limits = apply(single_phase(PHASE_W), single_phase(1380.0f));

    EXPECT_FLOAT_EQ(value(limits.charge_power.max), PHASE_W);
    EXPECT_FALSE(limits.charge_power_L2.has_value());
    EXPECT_FALSE(limits.charge_power_L3.has_value());
    EXPECT_FLOAT_EQ(total_ac_charge_power(limits), PHASE_W);
}

TEST(AcPhaseLimitsTest, maximum_without_phases_drops_stale_l2_l3) {
    auto limits = apply(three_phase(PHASE_W), three_phase(0.0f));
    apply_ac_power_bound(limits.charge_power, limits.charge_power_L2, limits.charge_power_L3,
                         split_ac_power(single_phase(PHASE_W), 1, AcPhaseSigns::FollowTotal), AcLimitBound::Max);

    EXPECT_FALSE(limits.charge_power_L2.has_value());
    EXPECT_FALSE(limits.charge_power_L3.has_value());
}

TEST(AcPhaseLimitsTest, minimum_does_not_create_a_phase_the_maximum_lacks) {
    const auto limits = apply(single_phase(PHASE_W), three_phase(1380.0f));

    EXPECT_FLOAT_EQ(value(limits.charge_power.min), 1380.0f);
    EXPECT_FALSE(limits.charge_power_L2.has_value());
    EXPECT_FALSE(limits.charge_power_L3.has_value());
}

TEST(AcPhaseLimitsTest, minimum_does_not_overwrite_maximum) {
    iso15118::d20::Limit<dt::RationalNumber> discharge{dt::from_float(0.0f), dt::from_float(0.0f)};
    std::optional<iso15118::d20::Limit<dt::RationalNumber>> l2;
    std::optional<iso15118::d20::Limit<dt::RationalNumber>> l3;
    apply_ac_power_bound(discharge, l2, l3, split_ac_power(single_phase(PHASE_W), 1, AcPhaseSigns::FollowTotal),
                         AcLimitBound::Max);
    apply_ac_power_bound(discharge, l2, l3, split_ac_power(single_phase(500.0f), 1, AcPhaseSigns::FollowTotal),
                         AcLimitBound::Min);

    EXPECT_FLOAT_EQ(value(discharge.max), PHASE_W);
    EXPECT_FLOAT_EQ(value(discharge.min), 500.0f);
}

TEST(AcPhaseLimitsTest, missing_l1_falls_back_to_total) {
    const auto phases =
        split_ac_power({TOTAL_W, std::nullopt, std::nullopt, std::nullopt}, 1, AcPhaseSigns::FollowTotal);
    EXPECT_FLOAT_EQ(phases.l1, TOTAL_W);
    EXPECT_FALSE(phases.l2.has_value());
    EXPECT_FALSE(phases.l3.has_value());
}

TEST(AcPhaseLimitsTest, missing_l1_is_the_total_minus_given_phases) {
    const auto phases = split_ac_power({TOTAL_W, std::nullopt, PHASE_W, PHASE_W}, 1, AcPhaseSigns::FollowTotal);
    EXPECT_FLOAT_EQ(phases.l1, PHASE_W);
}

TEST(AcPhaseLimitsTest, missing_l1_with_inconsistent_phases_is_zero) {
    EXPECT_FLOAT_EQ(split_ac_power({PHASE_W, std::nullopt, PHASE_W, PHASE_W}, 1, AcPhaseSigns::FollowTotal).l1, 0.0f);
    EXPECT_FLOAT_EQ(split_ac_power({-PHASE_W, std::nullopt, -PHASE_W, -PHASE_W}, 1, AcPhaseSigns::FollowTotal).l1,
                    0.0f);
}

TEST(AcPhaseLimitsTest, target_conversion_uses_follow_total_for_active_and_mixed_for_reactive) {
    types::iso15118::AcTargetValues values{};
    values.target_active_power = {1000.0f, std::nullopt, 1000.0f, 1000.0f};
    values.target_reactive_power = types::units::ReactivePower{1000.0f, std::nullopt, 1000.0f, 1000.0f};

    const auto targets = to_ac_target_power(values, 3);

    EXPECT_FLOAT_EQ(value(*targets.target_active_power), 0.0f);
    EXPECT_FLOAT_EQ(value(*targets.target_active_power_L2), 1000.0f);
    EXPECT_FLOAT_EQ(value(*targets.target_active_power_L3), 1000.0f);
    EXPECT_FLOAT_EQ(value(*targets.target_reactive_power), -1000.0f);
    EXPECT_FLOAT_EQ(value(*targets.target_reactive_power_L2), 1000.0f);
    EXPECT_FLOAT_EQ(value(*targets.target_reactive_power_L3), 1000.0f);
    EXPECT_FLOAT_EQ(value(*targets.target_active_power_total), 1000.0f);
}

TEST(AcPhaseLimitsTest, iec_der_nominals_follow_the_phases) {
    auto limits = apply(three_phase(PHASE_W), three_phase(0.0f));
    auto& discharge = limits.discharge_power.emplace(
        iso15118::d20::Limit<dt::RationalNumber>{dt::from_float(0.0f), dt::from_float(0.0f)});
    apply_ac_power_bound(discharge, limits.discharge_power_L2, limits.discharge_power_L3,
                         split_ac_power(three_phase(-3680.0f), 1, AcPhaseSigns::FollowTotal), AcLimitBound::Max);

    const auto der = module::build_iec_der_transfer_limits(limits);

    EXPECT_FLOAT_EQ(value(der.nominal_charge_power), PHASE_W);
    ASSERT_TRUE(der.nominal_charge_power_L2.has_value());
    ASSERT_TRUE(der.nominal_charge_power_L3.has_value());
    EXPECT_FLOAT_EQ(value(*der.nominal_charge_power_L2), PHASE_W);
    EXPECT_FLOAT_EQ(value(*der.nominal_charge_power_L3), PHASE_W);
    EXPECT_FLOAT_EQ(value(der.max_discharge_power), -3680.0f);
    ASSERT_TRUE(der.max_discharge_power_L2.has_value());
    ASSERT_TRUE(der.nominal_discharge_power_L3.has_value());
    EXPECT_FLOAT_EQ(value(*der.max_discharge_power_L2), -3680.0f);
    EXPECT_FLOAT_EQ(value(*der.nominal_discharge_power_L3), -3680.0f);
}

TEST(AcPhaseLimitsTest, sae_der_nominals_follow_the_phases) {
    const auto limits = apply(three_phase(PHASE_W), three_phase(0.0f));

    const auto der = module::build_sae_der_transfer_limits(limits, std::nullopt, 230u);

    EXPECT_FLOAT_EQ(value(der.nominal_charge_power.value()), PHASE_W);
    ASSERT_TRUE(der.nominal_charge_power_L2.has_value());
    ASSERT_TRUE(der.nominal_charge_power_L3.has_value());
    EXPECT_FLOAT_EQ(value(*der.nominal_charge_power_L2), PHASE_W);
    EXPECT_FLOAT_EQ(value(*der.nominal_charge_power_L3), PHASE_W);
}

TEST(AcPhaseLimitsTest, minimum_before_maximum_keeps_the_phase_minimum) {
    const std::optional<types::iso15118::AcEvseMinimumPower> minimum{{three_phase(1380.0f), std::nullopt}};
    const std::optional<types::iso15118::AcEvseMaximumPower> maximum{{three_phase(PHASE_W), std::nullopt}};

    iso15118::d20::AcTransferLimits limits{};
    apply_ac_limits(limits, std::nullopt, minimum, 3, true);
    apply_ac_limits(limits, maximum, minimum, 3, true);

    ASSERT_TRUE(limits.charge_power_L2.has_value());
    ASSERT_TRUE(limits.charge_power_L3.has_value());
    EXPECT_FLOAT_EQ(value(limits.charge_power_L2->min), 1380.0f);
    EXPECT_FLOAT_EQ(value(limits.charge_power_L3->min), 1380.0f);
    EXPECT_FLOAT_EQ(value(limits.charge_power_L2->max), PHASE_W);
}

TEST(AcPhaseLimitsTest, readded_phase_gets_its_minimum_back) {
    const std::optional<types::iso15118::AcEvseMinimumPower> minimum{{three_phase(1380.0f), std::nullopt}};

    iso15118::d20::AcTransferLimits limits{};
    apply_ac_limits(limits, types::iso15118::AcEvseMaximumPower{single_phase(PHASE_W), std::nullopt}, minimum, 3, true);
    EXPECT_FALSE(limits.charge_power_L2.has_value());
    apply_ac_limits(limits, types::iso15118::AcEvseMaximumPower{three_phase(PHASE_W), std::nullopt}, minimum, 3, true);

    ASSERT_TRUE(limits.charge_power_L2.has_value());
    EXPECT_FLOAT_EQ(value(limits.charge_power_L2->min), 1380.0f);
}

TEST(AcPhaseLimitsTest, discharge_limits_keep_the_configured_sign) {
    const std::optional<types::iso15118::AcEvseMaximumPower> maximum{{three_phase(PHASE_W), three_phase(3680.0f)}};

    iso15118::d20::AcTransferLimits limits{};
    apply_ac_limits(limits, maximum, std::nullopt, 3, true);

    ASSERT_TRUE(limits.discharge_power.has_value());
    ASSERT_TRUE(limits.discharge_power_L3.has_value());
    EXPECT_FLOAT_EQ(value(limits.discharge_power->max), -3680.0f);
    EXPECT_FLOAT_EQ(value(limits.discharge_power_L3->max), -3680.0f);
}

namespace {

types::iso15118::V2XChargingParameters charging_needs(const iso15118::d20::AcTransferLimits& evse,
                                                      const dt::AC_CPDReqEnergyTransferMode& ev) {
    types::iso15118::V2XChargingParameters out{};
    module::charger::fill_v2x_charging_parameters(out, evse, ev);
    return out;
}

dt::AC_CPDReqEnergyTransferMode ev_total(float max, float min) {
    dt::AC_CPDReqEnergyTransferMode ev{};
    ev.max_charge_power = dt::from_float(max);
    ev.min_charge_power = dt::from_float(min);
    return ev;
}

} // namespace

TEST(AcPhaseLimitsTest, charging_needs_compare_sums_when_the_ev_sends_no_phases) {
    const auto evse = apply(three_phase(PHASE_W), three_phase(1380.0f));

    const auto out = charging_needs(evse, ev_total(11000.0f, 1000.0f));

    EXPECT_FLOAT_EQ(out.max_charge_power.value(), 11000.0f);
    EXPECT_FLOAT_EQ(out.min_charge_power.value(), 3 * 1380.0f);
    EXPECT_FALSE(out.max_charge_power_l2.has_value());
    EXPECT_FALSE(out.max_charge_power_l3.has_value());
}

TEST(AcPhaseLimitsTest, charging_needs_cap_the_ev_sum_at_the_evse_sum) {
    const auto evse = apply(three_phase(PHASE_W), three_phase(0.0f));

    EXPECT_FLOAT_EQ(charging_needs(evse, ev_total(30000.0f, 0.0f)).max_charge_power.value(), TOTAL_W);
}

TEST(AcPhaseLimitsTest, charging_needs_merge_per_phase_when_both_sides_send_phases) {
    const auto evse = apply(three_phase(PHASE_W), three_phase(0.0f));
    auto ev = ev_total(3700.0f, 100.0f);
    ev.max_charge_power_L2 = dt::from_float(8000.0f);
    ev.min_charge_power_L2 = dt::from_float(100.0f);
    ev.max_charge_power_L3 = dt::from_float(3600.0f);
    ev.min_charge_power_L3 = dt::from_float(100.0f);

    const auto out = charging_needs(evse, ev);

    EXPECT_FLOAT_EQ(out.max_charge_power.value(), 3700.0f);
    EXPECT_FLOAT_EQ(out.max_charge_power_l2.value(), PHASE_W);
    EXPECT_FLOAT_EQ(out.max_charge_power_l3.value(), 3600.0f);
}

TEST(AcPhaseLimitsTest, charging_needs_of_a_single_phase_session_use_l1) {
    const auto evse = iso15118::d20::limits_for_connector(apply(three_phase(PHASE_W), three_phase(0.0f)), false);

    EXPECT_FLOAT_EQ(charging_needs(evse, ev_total(11000.0f, 0.0f)).max_charge_power.value(), PHASE_W);
}

TEST(AcPhaseLimitsTest, total_only_power_is_spread_over_three_phases) {
    const auto phases =
        split_ac_power({TOTAL_W, std::nullopt, std::nullopt, std::nullopt}, 3, AcPhaseSigns::FollowTotal);
    EXPECT_FLOAT_EQ(phases.l1, PHASE_W);
    EXPECT_FLOAT_EQ(phases.l2.value(), PHASE_W);
    EXPECT_FLOAT_EQ(phases.l3.value(), PHASE_W);
}

TEST(AcPhaseLimitsTest, total_only_maximum_is_not_offered_to_a_single_phase_session) {
    const std::optional<types::iso15118::AcEvseMaximumPower> maximum{
        {{TOTAL_W, std::nullopt, std::nullopt, std::nullopt}, std::nullopt}};

    iso15118::d20::AcTransferLimits limits{};
    apply_ac_limits(limits, maximum, std::nullopt, ac_phase_count(maximum, true), true);
    const auto single_phase_session = iso15118::d20::limits_for_connector(limits, false);

    EXPECT_FLOAT_EQ(value(single_phase_session.charge_power.max), PHASE_W);
    EXPECT_FLOAT_EQ(total_ac_charge_power(limits), TOTAL_W);
}

TEST(AcPhaseLimitsTest, total_only_minimum_is_spread_over_the_phases_of_the_maximum) {
    const std::optional<types::iso15118::AcEvseMaximumPower> maximum{{three_phase(PHASE_W), std::nullopt}};
    const std::optional<types::iso15118::AcEvseMinimumPower> minimum{
        {{4140.0f, std::nullopt, std::nullopt, std::nullopt}, std::nullopt}};

    iso15118::d20::AcTransferLimits limits{};
    apply_ac_limits(limits, maximum, minimum, ac_phase_count(maximum, false), true);

    EXPECT_FLOAT_EQ(value(limits.charge_power.min), 1380.0f);
    EXPECT_FLOAT_EQ(value(limits.charge_power_L2->min), 1380.0f);
    EXPECT_FLOAT_EQ(value(limits.charge_power_L3->min), 1380.0f);
}

TEST(AcPhaseLimitsTest, phase_count_follows_connectors_and_maximum) {
    const std::optional<types::iso15118::AcEvseMaximumPower> total_only{
        {{TOTAL_W, std::nullopt, std::nullopt, std::nullopt}, std::nullopt}};
    const std::optional<types::iso15118::AcEvseMaximumPower> phases{{three_phase(PHASE_W), std::nullopt}};

    EXPECT_EQ(ac_phase_count(std::nullopt, false), 1u);
    EXPECT_EQ(ac_phase_count(total_only, false), 1u);
    EXPECT_EQ(ac_phase_count(total_only, true), 3u);
    EXPECT_EQ(ac_phase_count(phases, false), 3u);
}

TEST(AcPhaseLimitsTest, charging_needs_bound_an_even_ev_draw_by_the_weakest_evse_phase) {
    iso15118::d20::AcTransferLimits evse{};
    evse.charge_power = {dt::from_float(2000.0f), dt::from_float(100.0f)};
    evse.charge_power_L2 = iso15118::d20::Limit<dt::RationalNumber>{dt::from_float(7000.0f), dt::from_float(500.0f)};
    evse.charge_power_L3 = iso15118::d20::Limit<dt::RationalNumber>{dt::from_float(7000.0f), dt::from_float(100.0f)};

    const auto out = charging_needs(evse, ev_total(15000.0f, 600.0f));

    EXPECT_FLOAT_EQ(out.max_charge_power.value(), 6000.0f);
    EXPECT_FLOAT_EQ(out.min_charge_power.value(), 1500.0f);
}

TEST(AcPhaseLimitsTest, reactive_phases_may_carry_opposite_signs) {
    const types::units::Power reactive{0.0f, std::nullopt, 1000.0f, 0.0f};

    EXPECT_FLOAT_EQ(split_ac_power(reactive, 3, AcPhaseSigns::Mixed).l1, -1000.0f);
    EXPECT_FLOAT_EQ(split_ac_power(reactive, 3, AcPhaseSigns::FollowTotal).l1, 0.0f);
}
