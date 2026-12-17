// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <generated/types/evse_manager.hpp>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>

namespace module {
inline std::optional<types::evse_manager::ReinitConfiguration>
parse_reinit_configuration(const nlohmann::json& payload) {
    if (!payload.is_object()) {
        return std::nullopt;
    }
    for (auto it = payload.begin(); it != payload.end(); ++it) {
        if (it.key() != "state_transition" && it.key() != "duration") {
            return std::nullopt;
        }
    }
    auto duration = payload.find("duration");
    if (duration != payload.end()) {
        if (!duration->is_number_integer() || *duration < 100 || *duration > std::numeric_limits<int32_t>::max()) {
            return std::nullopt;
        }
    }
    try {
        return payload.get<types::evse_manager::ReinitConfiguration>();
    } catch (const std::exception&) {
        return std::nullopt;
    }
}
} // namespace module
