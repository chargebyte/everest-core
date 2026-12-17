// SPDX-License-Identifier: Apache-2.0
// Copyright chargebyte GmbH and Contributors to EVerest

#include "RequestHandlerDummy.hpp"

using namespace types::json_rpc_api;

bool RequestHandlerDummy::reinit_result = true;
std::string RequestHandlerDummy::last_removed_mac_filter;
types::evse_manager::ReinitConfiguration RequestHandlerDummy::last_reinit_configuration;
types::evse_manager::ACChargingSessionConfiguration RequestHandlerDummy::last_ac_session_configuration;

types::json_rpc_api::ErrorResObj RequestHandlerDummy::set_ac_session_configuration(
    int32_t, const types::evse_manager::ACChargingSessionConfiguration& configuration) {
    last_ac_session_configuration = configuration;
    return {types::json_rpc_api::ResponseErrorEnum::NoError};
}

types::json_rpc_api::ErrorResObj RequestHandlerDummy::remove_ac_session_configuration(int32_t,
                                                                                      const std::string& mac_filter) {
    last_removed_mac_filter = mac_filter;
    return {types::json_rpc_api::ResponseErrorEnum::NoError};
}

RequestHandlerDummy::RequestHandlerDummy(data::DataStoreCharger& dataobj) : data_store(dataobj) {
}

types::json_rpc_api::ErrorResObj RequestHandlerDummy::set_charging_allowed(const int32_t evse_index,
                                                                           bool charging_allowed) {
    ErrorResObj res{};

    auto evse_store = data_store.get_evse_store(evse_index);
    evse_store->evsestatus.set_charging_allowed(charging_allowed);
    return res;
}
types::json_rpc_api::ErrorResObj RequestHandlerDummy::set_ac_charging(const int32_t evse_index, bool charging_allowed,
                                                                      bool max_current,
                                                                      std::optional<int> phase_count) {
    types::json_rpc_api::ErrorResObj res{types::json_rpc_api::ResponseErrorEnum::NoError};
    return res;
}
types::json_rpc_api::ErrorResObj RequestHandlerDummy::set_ac_charging_current(const int32_t evse_index,
                                                                              float max_current) {
    ErrorResObj res{};

    auto evse_store = data_store.get_evse_store(evse_index);

    // Skipping applying limits if charging is not allowed.
    // In this case, the zero limit is already applied to prevent charging. This value should not be overridden.
    if (evse_store->evsestatus.get_data()->charging_allowed == false) {
        res.error = ResponseErrorEnum::NoError;
        return res;
    }

    // Wait until the limits are applied or timeout occurs
    if (evse_store->evsestatus.wait_until_current_limit_applied(max_current, std::chrono::milliseconds(100))) {
        res.error = ResponseErrorEnum::NoError;
    } else {
        res.error = ResponseErrorEnum::ErrorValuesNotApplied;
    }

    return res;
}
types::json_rpc_api::ErrorResObj RequestHandlerDummy::set_ac_charging_phase_count(const int32_t evse_index,
                                                                                  int phase_count) {
    types::json_rpc_api::ErrorResObj res{types::json_rpc_api::ResponseErrorEnum::NoError};
    return res;
}
types::json_rpc_api::ErrorResObj RequestHandlerDummy::set_dc_charging(const int32_t evse_index, bool charging_allowed,
                                                                      float max_power) {
    types::json_rpc_api::ErrorResObj res{types::json_rpc_api::ResponseErrorEnum::NoError};
    return res;
}
types::json_rpc_api::ErrorResObj RequestHandlerDummy::set_dc_charging_power(const int32_t evse_index, float max_power) {
    types::json_rpc_api::ErrorResObj res{types::json_rpc_api::ResponseErrorEnum::NoError};
    return res;
}
types::json_rpc_api::ErrorResObj RequestHandlerDummy::enable_connector(const int32_t evse_index, int connector_id,
                                                                       bool enable, int priority) {
    types::json_rpc_api::ErrorResObj res{types::json_rpc_api::ResponseErrorEnum::NoError};
    return res;
}

types::json_rpc_api::ErrorResObj
RequestHandlerDummy::reinit_charging_session(int32_t evse_index,
                                             const types::evse_manager::ReinitConfiguration& reinit_configuration) {
    last_reinit_configuration = reinit_configuration;
    ErrorResObj res{};
    res.error = reinit_result ? ResponseErrorEnum::NoError : ResponseErrorEnum::ErrorValuesNotApplied;
    return res;
}

void RequestHandlerDummy::set_reinit_result(bool result) {
    reinit_result = result;
}
