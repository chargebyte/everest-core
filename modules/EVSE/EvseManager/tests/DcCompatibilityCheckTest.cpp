// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "../DcCompatibilityCheck.hpp"

#include <gtest/gtest.h>

namespace {

types::iso15118::DcCompatibilityCheckRequest request(types::iso15118::EnergyTransferMode mode) {
    types::iso15118::DcCompatibilityCheckRequest value;
    value.energy_transfer_mode = mode;
    value.ev_limits.max_charge_power = 150000.;
    value.ev_limits.min_charge_power = 1000.;
    value.ev_limits.max_charge_current = 200.;
    value.ev_limits.min_charge_current = 1.;
    value.ev_limits.max_voltage = 400.;
    value.ev_limits.min_voltage = 200.;
    value.evse_limits.max_charge_power = 300000.;
    value.evse_limits.min_charge_power = 1000.;
    value.evse_limits.max_charge_current = 500.;
    value.evse_limits.min_charge_current = 5.;
    value.evse_limits.max_voltage = 1000.;
    value.evse_limits.min_voltage = 10.;
    return value;
}

TEST(DcCompatibilityCheck, RegularDcValidatesWithoutMcsClamping) {
    const auto result = module::dc_compatibility::check(request(types::iso15118::EnergyTransferMode::DC));

    EXPECT_TRUE(result.compatible);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_charge_power, 300000.);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_charge_current, 500.);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_voltage, 1000.);
}

TEST(DcCompatibilityCheck, RegularDcRejectsInvalidIso20MinMaxPair) {
    auto input = request(types::iso15118::EnergyTransferMode::DC);
    input.ev_limits.min_charge_current = input.ev_limits.max_charge_current;

    EXPECT_FALSE(module::dc_compatibility::check(input).compatible);
}

TEST(DcCompatibilityCheck, McsAppliesIecCompatibilityLimits) {
    const auto result = module::dc_compatibility::check(request(types::iso15118::EnergyTransferMode::MCS));

    EXPECT_TRUE(result.compatible);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_charge_power, 150000.);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_charge_current, 200.);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_voltage, 450.);
}

TEST(DcCompatibilityCheck, McsRejectsMissingOperatingRange) {
    auto input = request(types::iso15118::EnergyTransferMode::MCS);
    input.evse_limits.min_voltage = input.ev_limits.max_voltage;

    EXPECT_FALSE(module::dc_compatibility::check(input).compatible);
}

TEST(DcCompatibilityCheck, McsAcceptsOperatingRangeWithStrictlyLowerMinimums) {
    auto input = request(types::iso15118::EnergyTransferMode::MCS);
    input.evse_limits.min_voltage = input.ev_limits.max_voltage - 1.;
    input.evse_limits.min_charge_current = input.ev_limits.max_charge_current - 1.;
    input.evse_limits.min_charge_power = input.ev_limits.max_charge_power - 1.;

    EXPECT_TRUE(module::dc_compatibility::check(input).compatible);
}

TEST(DcCompatibilityCheck, McsRejectsEqualMinimumCurrent) {
    auto input = request(types::iso15118::EnergyTransferMode::MCS);
    input.evse_limits.min_charge_current = input.ev_limits.max_charge_current;

    EXPECT_FALSE(module::dc_compatibility::check(input).compatible);
}

TEST(DcCompatibilityCheck, McsRejectsEqualMinimumPower) {
    auto input = request(types::iso15118::EnergyTransferMode::MCS);
    input.evse_limits.min_charge_power = input.ev_limits.max_charge_power;

    EXPECT_FALSE(module::dc_compatibility::check(input).compatible);
}

TEST(DcCompatibilityCheck, McsRejectsZeroMaximumPower) {
    auto input = request(types::iso15118::EnergyTransferMode::MCS);
    input.ev_limits.max_charge_power = 0.;
    input.ev_limits.min_charge_power = 0.;

    const auto result = module::dc_compatibility::check(input);

    EXPECT_FALSE(result.compatible);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_charge_power, 0.);
}

TEST(DcCompatibilityCheck, McsUsesVoltageFactorAbove500Volts) {
    auto input = request(types::iso15118::EnergyTransferMode::MCS);
    input.ev_limits.max_voltage = 700.;

    const auto result = module::dc_compatibility::check(input);

    EXPECT_TRUE(result.compatible);
    EXPECT_FLOAT_EQ(result.adjusted_evse_limits.max_voltage, 770.f);
}

TEST(DcCompatibilityCheck, McsCapsVoltageAt500VoltsAtThreshold) {
    auto input = request(types::iso15118::EnergyTransferMode::MCS);
    input.ev_limits.max_voltage = 500.;

    const auto result = module::dc_compatibility::check(input);

    EXPECT_TRUE(result.compatible);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_voltage, 500.);
}

TEST(DcCompatibilityCheck, McsKeepsLowerEvseRatedLimits) {
    auto input = request(types::iso15118::EnergyTransferMode::MCS);
    input.evse_limits.max_voltage = 420.;
    input.evse_limits.max_charge_current = 180.;
    input.evse_limits.max_charge_power = 140000.;

    const auto result = module::dc_compatibility::check(input);

    EXPECT_TRUE(result.compatible);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_voltage, 420.);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_charge_current, 180.);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_charge_power, 140000.);
}

TEST(DcCompatibilityCheck, McsBptUsesTheSameCompatibilityPolicy) {
    auto input = request(types::iso15118::EnergyTransferMode::MCS_BPT);
    input.ev_limits.max_discharge_power = 50000.;
    input.ev_limits.min_discharge_power = 1000.;
    input.ev_limits.max_discharge_current = 100.;
    input.ev_limits.min_discharge_current = 1.;

    const auto result = module::dc_compatibility::check(input);

    EXPECT_TRUE(result.compatible);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_charge_power, 150000.);
    EXPECT_DOUBLE_EQ(result.adjusted_evse_limits.max_voltage, 450.);
}

TEST(DcCompatibilityCheck, BptValidatesDischargePairs) {
    auto input = request(types::iso15118::EnergyTransferMode::DC_BPT);
    input.ev_limits.max_discharge_power = 50000.;
    input.ev_limits.min_discharge_power = 50000.;
    input.ev_limits.max_discharge_current = 100.;
    input.ev_limits.min_discharge_current = 1.;

    EXPECT_FALSE(module::dc_compatibility::check(input).compatible);
}

TEST(DcCompatibilityCheck, BptRejectsPartiallyPresentDischargeLimits) {
    auto input = request(types::iso15118::EnergyTransferMode::DC_BPT);
    input.ev_limits.min_discharge_power = 1000.;
    input.ev_limits.max_discharge_current = 100.;
    input.ev_limits.min_discharge_current = 1.;

    EXPECT_FALSE(module::dc_compatibility::check(input).compatible);
}

} // namespace
