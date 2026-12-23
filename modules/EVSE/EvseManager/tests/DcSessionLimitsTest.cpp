// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "dc_setpoint.hpp"

#include <gtest/gtest.h>

TEST(DcSessionLimitsTest, applies_only_a_correlated_positive_hlc_cap) {
    module::DcSessionLimits limits;
    limits.set_ev_maximum_charge_power(0.0f);
    limits.set_ev_maximum_charge_power(-1.0f);
    EXPECT_FALSE(limits.maximum_charge_power().has_value());

    limits.set_ev_maximum_charge_power(72000.0f);
    limits.set_ev_maximum_charge_power(-2.0f);
    EXPECT_FLOAT_EQ(*limits.maximum_charge_power(), 72000.0f);

    limits.begin_compatibility_request("request-1");
    limits.set_hlc_adjusted_maximum_charge_power("stale-request", 90000.0f);
    EXPECT_FLOAT_EQ(*limits.maximum_charge_power(), 72000.0f);
    limits.set_hlc_adjusted_maximum_charge_power("request-1", 68000.0f);
    EXPECT_FLOAT_EQ(*limits.maximum_charge_power(), 68000.0f);

    limits.begin_compatibility_request("request-2");
    limits.set_hlc_adjusted_maximum_charge_power("request-1", 50000.0f);
    EXPECT_FLOAT_EQ(*limits.maximum_charge_power(), 72000.0f);
}

TEST(DcSessionLimitsTest, idle_reset_clears_ev_and_accepted_hlc_caps) {
    module::DcSessionLimits limits;
    limits.set_ev_maximum_charge_power(72000.0f);
    limits.begin_compatibility_request("request-1");
    limits.set_hlc_adjusted_maximum_charge_power("request-1", 68000.0f);
    limits.reset();
    EXPECT_FALSE(limits.maximum_charge_power().has_value());
}
