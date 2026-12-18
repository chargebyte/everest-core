// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "dc_setpoint.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace {

namespace dt = types::iso15118;

class DcCompatibilityTest : public testing::Test {
protected:
    dt::DcEvMaximumLimits ev{100.0, 0.0, 400.0};
    dt::DcEvseMaximumLimits maximum{500.0, 300000.0, 1000.0};
    dt::DcEvseMinimumLimits minimum{5.0, 10.0, 100000.0};

    dt::DcCompatibilityResult check(dt::ServiceCategory service = dt::ServiceCategory::DC,
                                    dt::SupportedAppProtocol protocol = dt::SupportedAppProtocol::ISO15118D20) {
        return module::check_dc_charge_parameters(protocol, service, ev, maximum, minimum);
    }
};

TEST_F(DcCompatibilityTest, LegacyZeroOrMissingPowerFallback) {
    for (const auto protocol : {dt::SupportedAppProtocol::DIN70121, dt::SupportedAppProtocol::ISO15118D2}) {
        for (const bool missing : {false, true}) {
            ev = dt::DcEvMaximumLimits{100.0, 0.0, 400.0};
            maximum.evse_maximum_power_limit = 300000.0;
            minimum.evse_minimum_power_limit = 100000.0;
            if (missing) {
                ev.dc_ev_maximum_power_limit.reset();
            }
            const auto result = check(dt::ServiceCategory::DC, protocol);
            ASSERT_EQ(result.status, dt::DcCompatibilityStatus::Accepted);
            ASSERT_TRUE(result.maximum_limits);
            EXPECT_DOUBLE_EQ(result.maximum_limits->evse_maximum_power_limit, 200000.0);
            minimum.evse_minimum_power_limit = 210000.0;
            EXPECT_EQ(check(dt::ServiceCategory::DC, protocol).status, dt::DcCompatibilityStatus::Rejected);
            ev.dc_ev_maximum_current_limit = 1000.0;
            const auto higher = check(dt::ServiceCategory::DC, protocol);
            ASSERT_EQ(higher.status, dt::DcCompatibilityStatus::Accepted);
            ASSERT_TRUE(higher.maximum_limits);
            EXPECT_DOUBLE_EQ(higher.maximum_limits->evse_maximum_power_limit, 300000.0);
        }
    }
}

TEST_F(DcCompatibilityTest, D20UsesReportedPowerForEveryDcService) {
    for (const auto service : {dt::ServiceCategory::DC, dt::ServiceCategory::DC_BPT, dt::ServiceCategory::MCS,
                               dt::ServiceCategory::MCS_BPT}) {
        ev.dc_ev_maximum_power_limit = 0.0;
        minimum.evse_minimum_power_limit = 0.0;
        const auto zero = check(service);
        ASSERT_EQ(zero.status, dt::DcCompatibilityStatus::Rejected);
        ASSERT_TRUE(zero.maximum_limits);
        EXPECT_DOUBLE_EQ(zero.maximum_limits->evse_maximum_power_limit, 0.0);
        ev.dc_ev_maximum_power_limit.reset();
        EXPECT_EQ(check(service).status, dt::DcCompatibilityStatus::Unavailable);
        ev.dc_ev_maximum_power_limit = 2000000.0;
        maximum.evse_maximum_power_limit = 3000000.0;
        const auto positive = check(service);
        ASSERT_EQ(positive.status, dt::DcCompatibilityStatus::Accepted);
        ASSERT_TRUE(positive.maximum_limits);
        EXPECT_DOUBLE_EQ(positive.maximum_limits->evse_maximum_power_limit, 2000000.0);
        maximum.evse_maximum_power_limit = 300000.0;
        EXPECT_DOUBLE_EQ(check(service).maximum_limits->evse_maximum_power_limit, 300000.0);
    }
}

TEST_F(DcCompatibilityTest, LegacyPositivePowerDoesNotUseFallback) {
    ev.dc_ev_maximum_power_limit = 50000.0;
    minimum.evse_minimum_power_limit = 0.0;
    for (const auto protocol : {dt::SupportedAppProtocol::DIN70121, dt::SupportedAppProtocol::ISO15118D2}) {
        const auto result = check(dt::ServiceCategory::DC, protocol);
        ASSERT_EQ(result.status, dt::DcCompatibilityStatus::Accepted);
        ASSERT_TRUE(result.maximum_limits);
        EXPECT_DOUBLE_EQ(result.maximum_limits->evse_maximum_power_limit, 50000.0);
    }
}

TEST_F(DcCompatibilityTest, LegacyRejectsBptAndMcsServices) {
    for (const auto protocol : {dt::SupportedAppProtocol::DIN70121, dt::SupportedAppProtocol::ISO15118D2}) {
        for (const auto service : {dt::ServiceCategory::DC_BPT, dt::ServiceCategory::MCS, dt::ServiceCategory::MCS_BPT,
                                   dt::ServiceCategory::AC}) {
            const auto result = check(service, protocol);
            EXPECT_EQ(result.status, dt::DcCompatibilityStatus::Unavailable);
            EXPECT_FALSE(result.maximum_limits);
        }
    }
}

TEST_F(DcCompatibilityTest, VoltageAndCurrentCeilings) {
    ev.dc_ev_maximum_power_limit = 250000.0;
    for (const auto& pair :
         {std::pair{400.0f, 450.0f}, std::pair{450.0f, 500.0f}, std::pair{500.0f, 500.0f}, std::pair{700.0f, 770.0f}}) {
        ev.dc_ev_maximum_voltage_limit = pair.first;
        const auto result = check(dt::ServiceCategory::MCS);
        ASSERT_EQ(result.status, dt::DcCompatibilityStatus::Accepted);
        EXPECT_NEAR(result.maximum_limits->evse_maximum_voltage_limit, pair.second, 1e-9);
        EXPECT_DOUBLE_EQ(result.maximum_limits->evse_maximum_current_limit, 100.0);
    }
    maximum.evse_maximum_voltage_limit = 600.0;
    EXPECT_DOUBLE_EQ(check().maximum_limits->evse_maximum_voltage_limit, 600.0);
    maximum.evse_maximum_current_limit = 50.0;
    EXPECT_DOUBLE_EQ(check().maximum_limits->evse_maximum_current_limit, 50.0);
}

TEST_F(DcCompatibilityTest, EqualityWithMinimumLimitsIsRejected) {
    ev.dc_ev_maximum_power_limit = 200000.0;
    minimum.evse_minimum_voltage_limit = 400.0;
    EXPECT_EQ(check().status, dt::DcCompatibilityStatus::Rejected);
    minimum.evse_minimum_voltage_limit = 10.0;
    minimum.evse_minimum_current_limit = 100.0;
    EXPECT_EQ(check().status, dt::DcCompatibilityStatus::Rejected);
    minimum.evse_minimum_current_limit = 5.0;
    minimum.evse_minimum_power_limit = 200000.0;
    EXPECT_EQ(check().status, dt::DcCompatibilityStatus::Rejected);
}

TEST_F(DcCompatibilityTest, DischargeLimitsArePreserved) {
    ev.dc_ev_maximum_power_limit = 250000.0;
    maximum.evse_maximum_discharge_current_limit = 250.0;
    maximum.evse_maximum_discharge_power_limit = 11000.0;
    const auto result = check(dt::ServiceCategory::MCS_BPT);
    ASSERT_TRUE(result.maximum_limits);
    EXPECT_EQ(result.maximum_limits->evse_maximum_discharge_current_limit,
              maximum.evse_maximum_discharge_current_limit);
    EXPECT_EQ(result.maximum_limits->evse_maximum_discharge_power_limit, maximum.evse_maximum_discharge_power_limit);
}

TEST_F(DcCompatibilityTest, IncompleteOrUnsupportedInputIsUnavailable) {
    EXPECT_EQ(check(dt::ServiceCategory::AC).status, dt::DcCompatibilityStatus::Unavailable);
    ev.dc_ev_maximum_power_limit.reset();
    EXPECT_EQ(check().status, dt::DcCompatibilityStatus::Unavailable);
    ev.dc_ev_maximum_power_limit = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(check().status, dt::DcCompatibilityStatus::Unavailable);
}

TEST_F(DcCompatibilityTest, VoltageThresholdUsesTheCorrectSideOf500Volts) {
    ev.dc_ev_maximum_power_limit = 250000.0;
    for (const auto& pair : {std::pair{std::nextafter(500.0f, 0.0f), 500.0f}, std::pair{500.0f, 500.0f},
                             std::pair{std::nextafter(500.0f, 1000.0f), std::nextafter(500.0f, 1000.0f) * 1.1f}}) {
        SCOPED_TRACE(pair.first);
        ev.dc_ev_maximum_voltage_limit = pair.first;
        const auto result = check(dt::ServiceCategory::MCS);
        ASSERT_EQ(result.status, dt::DcCompatibilityStatus::Accepted);
        ASSERT_TRUE(result.maximum_limits);
        EXPECT_DOUBLE_EQ(result.maximum_limits->evse_maximum_voltage_limit, pair.second);
    }
}

TEST_F(DcCompatibilityTest, MinimumComparisonsAreStrictForEveryService) {
    ev.dc_ev_maximum_power_limit = 200000.0;
    for (const auto service : {dt::ServiceCategory::DC, dt::ServiceCategory::DC_BPT, dt::ServiceCategory::MCS,
                               dt::ServiceCategory::MCS_BPT}) {
        for (const auto offset : {-1.0, 0.0, 1.0}) {
            SCOPED_TRACE(static_cast<int>(service));
            SCOPED_TRACE(offset);
            const auto expected =
                offset < 0.0 ? dt::DcCompatibilityStatus::Accepted : dt::DcCompatibilityStatus::Rejected;
            minimum = {5.0, 10.0, 100000.0};
            minimum.evse_minimum_voltage_limit = 400.0 + offset;
            EXPECT_EQ(check(service).status, expected);
            minimum = {5.0, 10.0, 100000.0};
            minimum.evse_minimum_current_limit = 100.0 + offset;
            EXPECT_EQ(check(service).status, expected);
            minimum = {5.0, 10.0, 100000.0};
            minimum.evse_minimum_power_limit = 200000.0 + offset;
            EXPECT_EQ(check(service).status, expected);
        }
    }
}

TEST_F(DcCompatibilityTest, MissingVoltageOrCurrentIsUnavailableForEveryProtocol) {
    for (const auto protocol : {dt::SupportedAppProtocol::DIN70121, dt::SupportedAppProtocol::ISO15118D2,
                                dt::SupportedAppProtocol::ISO15118D20}) {
        for (const bool missing_voltage : {false, true}) {
            ev = {100.0, 200000.0, 400.0};
            if (missing_voltage) {
                ev.dc_ev_maximum_voltage_limit.reset();
            } else {
                ev.dc_ev_maximum_current_limit.reset();
            }
            const auto result = check(dt::ServiceCategory::DC, protocol);
            EXPECT_EQ(result.status, dt::DcCompatibilityStatus::Unavailable);
            EXPECT_FALSE(result.maximum_limits);
        }
    }
}

TEST(DcChargeLimitsTest, PrefersNominalValuesAndNormalizesToFourSignificantDigits) {
    types::power_supply_DC::Capabilities caps;
    caps.max_export_voltage_V = 850.0;
    caps.nominal_max_export_voltage_V = 799.96;
    caps.min_export_voltage_V = 10.0;
    caps.nominal_min_export_voltage_V = 12.345;
    caps.max_export_current_A = 200.0;
    caps.nominal_max_export_current_A = 99.996;
    caps.min_export_current_A = 2.0;
    caps.nominal_min_export_current_A = 1.23456;
    caps.max_export_power_W = 300000.0;
    caps.nominal_max_export_power_W = 250123.0;

    const auto limits = module::get_dc_charge_limits(caps);
    ASSERT_TRUE(limits);
    EXPECT_FLOAT_EQ(limits->first.evse_maximum_voltage_limit, 800.0f);
    EXPECT_FLOAT_EQ(limits->first.evse_maximum_current_limit, 100.0f);
    EXPECT_FLOAT_EQ(limits->first.evse_maximum_power_limit, 250100.0f);
    EXPECT_FLOAT_EQ(limits->second.evse_minimum_voltage_limit, 12.35f);
    EXPECT_FLOAT_EQ(limits->second.evse_minimum_current_limit, 1.235f);
    EXPECT_FLOAT_EQ(limits->second.evse_minimum_power_limit, 15.24f);
}

TEST(DcChargeLimitsTest, FallsBackToRegularValuesAndRequiresEveryChargeCapability) {
    types::power_supply_DC::Capabilities caps;
    caps.max_export_voltage_V = 800.0;
    caps.min_export_voltage_V = 10.0;
    caps.max_export_current_A = 200.0;
    caps.min_export_current_A = 2.0;
    caps.max_export_power_W = 300000.0;

    const auto limits = module::get_dc_charge_limits(caps);
    ASSERT_TRUE(limits);
    EXPECT_FLOAT_EQ(limits->first.evse_maximum_voltage_limit, 800.0f);
    EXPECT_FLOAT_EQ(limits->first.evse_maximum_current_limit, 200.0f);
    EXPECT_FLOAT_EQ(limits->first.evse_maximum_power_limit, 300000.0f);
    EXPECT_FLOAT_EQ(limits->second.evse_minimum_voltage_limit, 10.0f);
    EXPECT_FLOAT_EQ(limits->second.evse_minimum_current_limit, 2.0f);
    EXPECT_FLOAT_EQ(limits->second.evse_minimum_power_limit, 20.0f);
    EXPECT_FALSE(module::get_dc_charge_limits({}));
}

TEST(DcChargeLimitsTest, RejectsInvalidNominalValuesAndRangesThatCollapseAfterNormalization) {
    types::power_supply_DC::Capabilities caps;
    caps.max_export_voltage_V = 800.0;
    caps.min_export_voltage_V = 10.0;
    caps.max_export_current_A = 200.0;
    caps.min_export_current_A = 2.0;
    caps.max_export_power_W = 300000.0;
    caps.nominal_max_export_power_W = std::numeric_limits<double>::quiet_NaN();
    EXPECT_FALSE(module::get_dc_charge_limits(caps));

    caps.nominal_max_export_power_W.reset();
    caps.nominal_min_export_current_A = 100.04;
    caps.nominal_max_export_current_A = 100.02;
    EXPECT_FALSE(module::get_dc_charge_limits(caps));
}

TEST(DcChargeLimitsTest, NormalizationKeepsLargeFiniteCapabilitiesFinite) {
    types::power_supply_DC::Capabilities caps;
    caps.max_export_voltage_V = std::numeric_limits<float>::max();
    caps.min_export_voltage_V = 1.0;
    caps.max_export_current_A = 1.0e30;
    caps.min_export_current_A = 1.0;
    caps.max_export_power_W = std::numeric_limits<float>::max();

    const auto limits = module::get_dc_charge_limits(caps);
    ASSERT_TRUE(limits);
    EXPECT_TRUE(std::isfinite(limits->first.evse_maximum_voltage_limit));
    EXPECT_TRUE(std::isfinite(limits->first.evse_maximum_current_limit));
    EXPECT_TRUE(std::isfinite(limits->first.evse_maximum_power_limit));
}

TEST_F(DcCompatibilityTest, InvalidNumericValuesInAnyInputAreUnavailable) {
    ev.dc_ev_maximum_power_limit = 200000.0;
    const std::array<float*, 9> fields{
        &*ev.dc_ev_maximum_current_limit,    &*ev.dc_ev_maximum_voltage_limit,    &*ev.dc_ev_maximum_power_limit,
        &maximum.evse_maximum_current_limit, &maximum.evse_maximum_voltage_limit, &maximum.evse_maximum_power_limit,
        &minimum.evse_minimum_current_limit, &minimum.evse_minimum_voltage_limit, &minimum.evse_minimum_power_limit};
    for (const auto protocol : {dt::SupportedAppProtocol::DIN70121, dt::SupportedAppProtocol::ISO15118D2,
                                dt::SupportedAppProtocol::ISO15118D20}) {
        for (std::size_t i = 0; i < fields.size(); ++i) {
            SCOPED_TRACE(i);
            const auto saved = *fields[i];
            for (const auto invalid : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                                       -std::numeric_limits<float>::infinity(), -1.0f}) {
                *fields[i] = invalid;
                const auto result = check(dt::ServiceCategory::DC, protocol);
                EXPECT_EQ(result.status, dt::DcCompatibilityStatus::Unavailable);
                EXPECT_FALSE(result.maximum_limits);
            }
            *fields[i] = saved;
        }
    }
}

TEST_F(DcCompatibilityTest, EmptyOrInvertedEvseRangesAreUnavailable) {
    ev.dc_ev_maximum_power_limit = 200000.0;
    for (const auto offset : {0.0f, 1.0f}) {
        for (const auto field : {0, 1, 2}) {
            minimum = {5.0, 10.0, 100000.0};
            if (field == 0) {
                minimum.evse_minimum_voltage_limit = maximum.evse_maximum_voltage_limit + offset;
            } else if (field == 1) {
                minimum.evse_minimum_current_limit = maximum.evse_maximum_current_limit + offset;
            } else {
                minimum.evse_minimum_power_limit = maximum.evse_maximum_power_limit + offset;
            }
            const auto result = check();
            EXPECT_EQ(result.status, dt::DcCompatibilityStatus::Unavailable);
            EXPECT_FALSE(result.maximum_limits);
        }
    }
}

TEST_F(DcCompatibilityTest, OverflowInLegacyFallbackIsUnavailable) {
    ev = {std::numeric_limits<float>::max(), 0.0, 400.0};
    const auto result = check(dt::ServiceCategory::DC, dt::SupportedAppProtocol::ISO15118D2);
    EXPECT_EQ(result.status, dt::DcCompatibilityStatus::Unavailable);
    EXPECT_FALSE(result.maximum_limits);
}

TEST_F(DcCompatibilityTest, LegacyFallbackBoundaryAndEvseCap) {
    ev.dc_ev_maximum_power_limit = 0.0;
    minimum.evse_minimum_power_limit = 0.0;
    for (const auto current : {499.0, 500.0, 501.0}) {
        ev.dc_ev_maximum_current_limit = current;
        const auto result = check(dt::ServiceCategory::DC, dt::SupportedAppProtocol::ISO15118D2);
        ASSERT_EQ(result.status, dt::DcCompatibilityStatus::Accepted);
        ASSERT_TRUE(result.maximum_limits);
        EXPECT_DOUBLE_EQ(result.maximum_limits->evse_maximum_power_limit, current <= 500.0 ? 200000.0 : 200400.0);
    }
    maximum.evse_maximum_power_limit = 150000.0;
    EXPECT_DOUBLE_EQ(
        check(dt::ServiceCategory::DC, dt::SupportedAppProtocol::ISO15118D2).maximum_limits->evse_maximum_power_limit,
        150000.0);
}

} // namespace
