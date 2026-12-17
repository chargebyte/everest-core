// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "reinit_request.hpp"
#include <gtest/gtest.h>

using nlohmann::json;

TEST(ReinitRequest, AcceptsDefaultsAndExplicitConfiguration) {
    auto defaults = module::parse_reinit_configuration(json::object());
    ASSERT_TRUE(defaults);
    EXPECT_FALSE(defaults->state_transition);
    EXPECT_FALSE(defaults->duration);
    auto explicit_config = module::parse_reinit_configuration({{"state_transition", "CPStateF"}, {"duration", 100}});
    ASSERT_TRUE(explicit_config);
    EXPECT_EQ(explicit_config->state_transition, types::evse_manager::ReinitStateEnum::CPStateF);
    EXPECT_EQ(explicit_config->duration, 100);
}

TEST(ReinitRequest, RejectsInvalidConfiguration) {
    for (const auto& value :
         {json::array(), json{{"duration", 99}}, json{{"duration", 100.5}}, json{{"duration", 2147483648LL}},
          json{{"duration", nullptr}}, json{{"state_transition", "invalid"}}, json{{"extra", true}}}) {
        EXPECT_FALSE(module::parse_reinit_configuration(value)) << value;
    }
}
