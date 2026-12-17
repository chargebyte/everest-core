// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <ac_session_configuration_request.hpp>

namespace module {
namespace {

nlohmann::json base_configuration() {
    return {{"allow_isod20", false}, {"allow_isod2", true}, {"ac_with_soc", false}};
}

TEST(AcSessionConfigurationRequestTest, ParsesSupportedConfiguration) {
    auto request = base_configuration();
    request["mac_filter"] = {"AA:BB:CC"};
    request["reinit_configuration"] = {{"state_transition", "CPStateF"}, {"duration", 100}};
    request["phase_switch_configuration"] = {
        {"reinit_configuration", {{"state_transition", "CPStateX1"}, {"duration", 250}}}};

    const auto parsed = parse_ac_session_configuration_request(request);

    ASSERT_TRUE(parsed.has_value());
    EXPECT_TRUE(parsed->allow_isod2);
    ASSERT_TRUE(parsed->reinit_configuration.has_value());
    EXPECT_EQ(parsed->reinit_configuration->duration, 100);
    ASSERT_TRUE(parsed->phase_switch_configuration.has_value());
    EXPECT_EQ(parsed->phase_switch_configuration->reinit_configuration.duration, 250);
}

TEST(AcSessionConfigurationRequestTest, RejectsUnknownTopLevelFields) {
    auto request = base_configuration();
    request["allow_isod22"] = true;

    EXPECT_FALSE(parse_ac_session_configuration_request(request).has_value());
}

TEST(AcSessionConfigurationRequestTest, RejectsUnknownNestedFields) {
    auto request = base_configuration();
    request["reinit_configuration"] = {{"duration_ms", 100}};
    EXPECT_FALSE(parse_ac_session_configuration_request(request).has_value());

    request = base_configuration();
    request["phase_switch_configuration"] = {{"unexpected", true}, {"reinit_configuration", nlohmann::json::object()}};
    EXPECT_FALSE(parse_ac_session_configuration_request(request).has_value());

    request = base_configuration();
    request["reinit_configuration"] = {{"state_transition", "NotAState"}};
    EXPECT_FALSE(parse_ac_session_configuration_request(request).has_value());
}

TEST(AcSessionConfigurationRequestTest, RejectsInvalidDurationAndFilterTypes) {
    auto request = base_configuration();
    request["reinit_configuration"] = {{"duration", 99}};
    EXPECT_FALSE(parse_ac_session_configuration_request(request).has_value());

    request = base_configuration();
    request["mac_filter"] = {"AA:BB:CC", 7};
    EXPECT_FALSE(parse_ac_session_configuration_request(request).has_value());
}

} // namespace
} // namespace module
