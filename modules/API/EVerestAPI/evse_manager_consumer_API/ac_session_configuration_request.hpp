// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <generated/types/evse_manager.hpp>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <string_view>

namespace module {
namespace detail {

inline bool has_only_keys(const nlohmann::json& object, std::initializer_list<std::string_view> allowed_keys) {
    if (!object.is_object()) {
        return false;
    }
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (std::find(allowed_keys.begin(), allowed_keys.end(), it.key()) == allowed_keys.end()) {
            return false;
        }
    }
    return true;
}

inline bool valid_reinit_configuration_request(const nlohmann::json& configuration) {
    if (!has_only_keys(configuration, {"state_transition", "duration"})) {
        return false;
    }
    const auto duration = configuration.find("duration");
    if (duration == configuration.end()) {
        return true;
    }
    if (!duration->is_number_integer()) {
        return false;
    }
    if (duration->is_number_unsigned()) {
        const auto value = duration->get<std::uint64_t>();
        return value >= 100 && value <= static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max());
    }
    const auto value = duration->get<std::int64_t>();
    return value >= 100 && value <= std::numeric_limits<std::int32_t>::max();
}

inline bool valid_phase_switch_configuration_request(const nlohmann::json& configuration) {
    return has_only_keys(configuration, {"reinit_configuration"}) && configuration.contains("reinit_configuration") &&
           valid_reinit_configuration_request(configuration.at("reinit_configuration"));
}

} // namespace detail

inline std::optional<types::evse_manager::ACChargingSessionConfiguration>
parse_ac_session_configuration_request(const nlohmann::json& payload) {
    if (!detail::has_only_keys(payload, {"allow_isod20", "allow_isod2", "ac_with_soc", "reinit_configuration",
                                         "phase_switch_configuration", "mac_filter"}) ||
        !payload.contains("allow_isod20") || !payload.at("allow_isod20").is_boolean() ||
        !payload.contains("allow_isod2") || !payload.at("allow_isod2").is_boolean() ||
        !payload.contains("ac_with_soc") || !payload.at("ac_with_soc").is_boolean()) {
        return std::nullopt;
    }
    if ((payload.contains("reinit_configuration") &&
         !detail::valid_reinit_configuration_request(payload.at("reinit_configuration"))) ||
        (payload.contains("phase_switch_configuration") &&
         !detail::valid_phase_switch_configuration_request(payload.at("phase_switch_configuration")))) {
        return std::nullopt;
    }
    if (payload.contains("mac_filter")) {
        const auto& filters = payload.at("mac_filter");
        if (!filters.is_array() ||
            !std::all_of(filters.begin(), filters.end(), [](const auto& filter) { return filter.is_string(); })) {
            return std::nullopt;
        }
    }

    try {
        return payload.get<types::evse_manager::ACChargingSessionConfiguration>();
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

} // namespace module
