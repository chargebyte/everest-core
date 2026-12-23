// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "dc_compatibility.hpp"

#include <gtest/gtest.h>

namespace {

TEST(DcCompatibilityBridgeTest, maps_protocol_service_and_request_token) {
    using namespace iso15118;
    const auto service_cases = {
        std::pair{message_20::datatypes::ServiceCategory::DC, types::iso15118::ServiceCategory::DC},
        std::pair{message_20::datatypes::ServiceCategory::DC_BPT, types::iso15118::ServiceCategory::DC_BPT},
        std::pair{message_20::datatypes::ServiceCategory::MCS, types::iso15118::ServiceCategory::MCS},
        std::pair{message_20::datatypes::ServiceCategory::MCS_BPT, types::iso15118::ServiceCategory::MCS_BPT},
    };
    for (const auto& [service, expected] : service_cases) {
        session::feedback::DcCompatibilityRequest request;
        request.request_id = "opaque/session:42";
        request.protocol = ProtocolId::ISO15118_20;
        request.service = service;
        request.ev_limits.current = 80.0f;
        request.ev_limits.voltage = 920.0f;
        request.ev_limits.power = 72000.0f;
        const auto mapped = module::charger::to_everest_request(request);
        ASSERT_TRUE(mapped.has_value());
        EXPECT_EQ(mapped->request_id, request.request_id);
        EXPECT_EQ(mapped->protocol, types::iso15118::SupportedAppProtocol::ISO15118D20);
        EXPECT_EQ(mapped->service, expected);
        EXPECT_EQ(mapped->ev_limits.dc_ev_maximum_current_limit, 80.0);
        EXPECT_EQ(mapped->ev_limits.dc_ev_maximum_voltage_limit, 920.0);
        EXPECT_EQ(mapped->ev_limits.dc_ev_maximum_power_limit, 72000.0);
    }
}

TEST(DcCompatibilityBridgeTest, rejects_unsupported_service_and_preserves_response_bounds) {
    iso15118::session::feedback::DcCompatibilityRequest request;
    request.service = iso15118::message_20::datatypes::ServiceCategory::AC;
    EXPECT_FALSE(module::charger::to_everest_request(request).has_value());

    types::iso15118::DcCompatibilityResponse response;
    response.request_id = "opaque/session:43";
    response.result.status = types::iso15118::DcCompatibilityStatus::Accepted;
    response.result.maximum_limits.emplace();
    response.result.minimum_limits.emplace();
    response.result.maximum_limits->evse_maximum_current_limit = 90.0;
    response.result.maximum_limits->evse_maximum_power_limit = 81000.0;
    response.result.maximum_limits->evse_maximum_voltage_limit = 900.0;
    response.result.minimum_limits->evse_minimum_current_limit = 2.0;
    response.result.minimum_limits->evse_minimum_power_limit = 300.0;
    response.result.minimum_limits->evse_minimum_voltage_limit = 150.0;
    const auto event = module::charger::to_control_event(response);
    EXPECT_EQ(event.request_id, response.request_id);
    EXPECT_EQ(event.status, iso15118::d20::DcCompatibilityStatus::Accepted);
    EXPECT_EQ(event.limits.minimum_voltage, 150.0);
    EXPECT_EQ(event.limits.minimum_current, 2.0);
    EXPECT_EQ(event.limits.minimum_power, 300.0);
    EXPECT_EQ(event.limits.maximum_voltage, 900.0);
}

TEST(DcCompatibilityBridgeTest, missing_accepted_bounds_become_unavailable) {
    types::iso15118::DcCompatibilityResponse response;
    response.request_id = "opaque/session:44";
    response.result.status = types::iso15118::DcCompatibilityStatus::Accepted;
    const auto event = module::charger::to_control_event(response);
    EXPECT_EQ(event.status, iso15118::d20::DcCompatibilityStatus::Unavailable);
}

TEST(DcCompatibilityBridgeTest, adjusted_limits_publish_bpt_discharge_magnitudes_when_present) {
    namespace dt = iso15118::message_20::datatypes;
    iso15118::d20::DcTransferLimits limits;
    limits.discharge_limits.emplace();
    limits.discharge_limits->current.max = dt::from_float(-45.0f);
    limits.discharge_limits->power.max = dt::from_float(-36000.0f);
    const auto mapped = module::charger::to_everest_adjusted_limits(limits);
    ASSERT_TRUE(mapped.evse_maximum_discharge_current_limit.has_value());
    ASSERT_TRUE(mapped.evse_maximum_discharge_power_limit.has_value());
    EXPECT_FLOAT_EQ(*mapped.evse_maximum_discharge_current_limit, 45.0f);
    EXPECT_FLOAT_EQ(*mapped.evse_maximum_discharge_power_limit, 36000.0f);

    limits.discharge_limits.reset();
    const auto no_discharge = module::charger::to_everest_adjusted_limits(limits);
    EXPECT_FALSE(no_discharge.evse_maximum_discharge_current_limit.has_value());
    EXPECT_FALSE(no_discharge.evse_maximum_discharge_power_limit.has_value());
}

} // namespace
