// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "dc_compatibility.hpp"

#include <gtest/gtest.h>

#include <limits>
#include <utility>

namespace {

namespace dt = types::iso15118;

class DcCompatibilityTest : public testing::Test {
protected:
    dt::DcEvMaximumLimits ev{100.0, 0.0, 400.0};
    dt::DcEvseMaximumLimits maximum{500.0, 300000.0, 1000.0};
    dt::DcEvseMinimumLimits minimum{5.0, 10.0, 100000.0};

    dt::DcCompatibilityResult check(dt::ServiceCategory service = dt::ServiceCategory::DC) {
        return module::check_dc_charge_parameters(service, ev, maximum, minimum);
    }
};

TEST_F(DcCompatibilityTest, LegacyZeroPowerFallback) {
    for (const auto service : {dt::ServiceCategory::DC, dt::ServiceCategory::DC_BPT, dt::ServiceCategory::MCS_BPT}) {
        const auto result = check(service);
        ASSERT_EQ(result.status, dt::DcCompatibilityStatus::Accepted);
        ASSERT_TRUE(result.maximum_limits);
        EXPECT_DOUBLE_EQ(result.maximum_limits->evse_maximum_power_limit, 200000.0);
    }
    minimum.evse_minimum_power_limit = 210000.0;
    EXPECT_EQ(check().status, dt::DcCompatibilityStatus::Rejected);
    ev.dc_ev_maximum_current_limit = 1000.0;
    EXPECT_EQ(check().status, dt::DcCompatibilityStatus::Accepted);
    EXPECT_DOUBLE_EQ(check().maximum_limits->evse_maximum_power_limit, 300000.0);
}

TEST_F(DcCompatibilityTest, McsUsesTheReportedPowerIncludingZero) {
    minimum.evse_minimum_power_limit = 0.0;
    EXPECT_EQ(check(dt::ServiceCategory::MCS).status, dt::DcCompatibilityStatus::Rejected);
    ev.dc_ev_maximum_power_limit = 2000000.0;
    maximum.evse_maximum_power_limit = 3000000.0;
    const auto result = check(dt::ServiceCategory::MCS);
    ASSERT_EQ(result.status, dt::DcCompatibilityStatus::Accepted);
    EXPECT_DOUBLE_EQ(result.maximum_limits->evse_maximum_power_limit, 2000000.0);
}

TEST_F(DcCompatibilityTest, VoltageAndCurrentCeilings) {
    ev.dc_ev_maximum_power_limit = 250000.0;
    for (const auto& pair :
         {std::pair{400.0, 450.0}, std::pair{450.0, 500.0}, std::pair{500.0, 500.0}, std::pair{700.0, 770.0}}) {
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
    ev.dc_ev_maximum_power_limit = std::numeric_limits<double>::quiet_NaN();
    EXPECT_EQ(check().status, dt::DcCompatibilityStatus::Unavailable);
}

} // namespace
