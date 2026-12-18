// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>

#include "helper.hpp"

#include <iso15118/d20/limits.hpp>
#include <iso15118/d20/state/dc_charge_parameter_discovery.hpp>
#include <iso15118/d20/state/schedule_exchange.hpp>

#include <iso15118/message/dc_charge_parameter_discovery.hpp>
#include <iso15118/message/schedule_exchange.hpp>
#include <iso15118/message/session_stop.hpp>

using namespace iso15118;

namespace dt = message_20::datatypes;

namespace {
d20::DcCompatibilityLimits compatibility_limits(const d20::DcTransferLimits& limits) {
    return {dt::from_RationalNumber(limits.charge_limits.current.max),
            dt::from_RationalNumber(limits.charge_limits.power.max),
            dt::from_RationalNumber(limits.voltage.max),
            dt::from_RationalNumber(limits.charge_limits.current.min),
            dt::from_RationalNumber(limits.charge_limits.power.min),
            dt::from_RationalNumber(limits.voltage.min)};
}
} // namespace

SCENARIO("ISO15118-20 scheduled DC schedule exchange state transitions") {

    auto evse_setup = create_default_evse_setup();
    evse_setup.dc_limits.charge_limits.power.max = {22, 3};

    std::optional<d20::PauseContext> pause_ctx{std::nullopt};
    session::feedback::Callbacks callbacks{};

    auto state_helper = FsmStateHelper(session::SessionConfig(evse_setup), pause_ctx, callbacks);
    auto& ctx = state_helper.get_context();

    GIVEN("Good case - Scheduled control mode") {
        ctx.session = d20::Session(d20::SelectedServiceParameters(
            dt::ServiceCategory::DC, dt::DcConnector::Extended, dt::ControlMode::Scheduled,
            dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing));

        // The FSM constructor enters the initial state, so the session has to be set up before it.
        fsm::v2::FSM<d20::StateBase> fsm{ctx.create_state<d20::state::ScheduleExchange>()};

        message_20::ScheduleExchangeRequest req;
        req.header.session_id = ctx.session.get_id();
        req.header.timestamp = 1691411798;
        req.max_supporting_points = 12;
        req.control_mode.emplace<dt::Scheduled_SEReqControlMode>();

        state_helper.handle_request(req);
        const auto result = fsm.feed(d20::Event::V2GTP_MESSAGE);

        THEN("Check state transition and response") {
            REQUIRE(result.transitioned() == true);
            REQUIRE(fsm.get_current_state_id() == d20::StateID::DC_CableCheck);
            REQUIRE(ctx.session_stopped == false);

            const auto response_message = ctx.get_response<message_20::ScheduleExchangeResponse>();
            REQUIRE(response_message.has_value());

            const auto& res = response_message.value();
            REQUIRE(res.response_code == dt::ResponseCode::OK);
            REQUIRE(res.processing == dt::Processing::Finished);

            REQUIRE(std::holds_alternative<dt::Scheduled_SEResControlMode>(res.control_mode));
            const auto& schedules = std::get<dt::Scheduled_SEResControlMode>(res.control_mode).schedule_tuple;
            REQUIRE(schedules.size() == 1);

            const auto& schedule = schedules.front();
            REQUIRE(schedule.schedule_tuple_id == 1);
            REQUIRE_FALSE(schedule.discharging_schedule.has_value());

            const auto& charging_schedule = schedule.charging_schedule;
            REQUIRE(std::holds_alternative<dt::PriceLevelSchedule>(charging_schedule.price_schedule));
            const auto& price_schedule = std::get<dt::PriceLevelSchedule>(charging_schedule.price_schedule);
            REQUIRE(price_schedule.number_of_price_levels == 0);
            REQUIRE(price_schedule.price_level_schedule_entries.size() == 1);
            REQUIRE(price_schedule.price_level_schedule_entries.front().duration == dt::SCHEDULED_POWER_DURATION_S);
            REQUIRE(price_schedule.price_level_schedule_entries.front().price_level == 0);
            REQUIRE(charging_schedule.power_schedule.entries.size() == 1);

            const auto& entry = charging_schedule.power_schedule.entries.front();
            REQUIRE(dt::from_RationalNumber(entry.power) == 22000);
            REQUIRE(entry.duration == dt::SCHEDULED_POWER_DURATION_S);
        }
    }
}

SCENARIO("ISO15118-20 DC compatibility stages the maximum from its capability snapshot") {

    auto evse_setup = create_default_evse_setup();
    evse_setup.powersupply_limits.charge_limits.power.max = {50, 3};
    evse_setup.dc_limits.charge_limits.power.max = {50, 3};
    evse_setup.powersupply_limits.charge_limits.current = {{200, 0}, {0, 0}};
    evse_setup.powersupply_limits.charge_limits.power.min = {0, 0};
    evse_setup.powersupply_limits.voltage = {{800, 0}, {0, 0}};

    std::optional<d20::PauseContext> pause_ctx{std::nullopt};
    session::feedback::Callbacks callbacks{};
    std::optional<session::feedback::DcCompatibilityRequest> compatibility_request;
    callbacks.dc_compatibility_check = [&compatibility_request](const auto& request) {
        compatibility_request = request;
    };

    auto state_helper = FsmStateHelper(session::SessionConfig(evse_setup), pause_ctx, callbacks);
    auto& ctx = state_helper.get_context();

    GIVEN("the EVSE limits change between ChargeParameterDiscovery and ScheduleExchange") {
        ctx.session = d20::Session(d20::SelectedServiceParameters(
            dt::ServiceCategory::DC, dt::DcConnector::Extended, dt::ControlMode::Scheduled,
            dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing));

        fsm::v2::FSM<d20::StateBase> fsm{ctx.create_state<d20::state::DC_ChargeParameterDiscovery>()};

        message_20::DC_ChargeParameterDiscoveryRequest cpd_req;
        cpd_req.header.session_id = ctx.session.get_id();
        cpd_req.header.timestamp = 1691411798;
        auto& mode = cpd_req.transfer_mode.emplace<message_20::datatypes::DC_CPDReqEnergyTransferMode>();
        mode.max_charge_power = {50, 3};
        mode.min_charge_power = {0, 0};
        mode.max_charge_current = {125, 0};
        mode.min_charge_current = {0, 0};
        mode.max_voltage = {400, 0};
        mode.min_voltage = {0, 0};
        state_helper.handle_request(cpd_req);
        REQUIRE_FALSE(fsm.feed(d20::Event::V2GTP_MESSAGE).transitioned());
        REQUIRE(fsm.get_current_state_id() == d20::StateID::DC_ChargeParameterDiscovery);
        REQUIRE(compatibility_request.has_value());
        REQUIRE_FALSE(state_helper.get_message_exchange().has_response());

        auto accepted_limits = evse_setup.powersupply_limits;
        accepted_limits.charge_limits.current.max = {125, 0};
        accepted_limits.charge_limits.power.max = {50, 3};
        accepted_limits.voltage.max = {450, 0};
        // A later config update does not replace the callback-time HLC snapshot used for this request.
        ctx.session_config.powersupply_limits.charge_limits.current.max = {80, 0};
        ctx.session_config.powersupply_limits.charge_limits.power.max = {40, 3};
        ctx.session_config.powersupply_limits.voltage.max = {350, 0};
        state_helper.set_active_control_event(d20::ControlEvent{
            d20::DcCompatibilityResponse{compatibility_request->request_id, d20::DcCompatibilityStatus::Accepted,
                                         compatibility_limits(accepted_limits)}});
        REQUIRE(fsm.feed(d20::Event::CONTROL_MESSAGE).transitioned());
        REQUIRE(fsm.get_current_state_id() == d20::StateID::ScheduleExchange);
        const auto cpd_response = ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>();
        REQUIRE(cpd_response.has_value());
        REQUIRE(cpd_response->response_code == dt::ResponseCode::OK);
        REQUIRE(dt::from_RationalNumber(
                    std::get<dt::DC_CPDResEnergyTransferMode>(cpd_response->transfer_mode).max_charge_power) ==
                50000.0f);
        state_helper.get_message_exchange().check_and_clear_response();
        REQUIRE_FALSE(state_helper.get_message_exchange().has_response());

        state_helper.set_active_control_event(d20::ControlEvent{
            d20::DcCompatibilityResponse{compatibility_request->request_id, d20::DcCompatibilityStatus::Accepted,
                                         compatibility_limits(accepted_limits)}});
        fsm.feed(d20::Event::CONTROL_MESSAGE);
        REQUIRE_FALSE(state_helper.get_message_exchange().has_response());
    }
}

SCENARIO("ISO15118-20 DC runtime ranges stay consistent with accepted bounds") {
    d20::DcTransferLimits bounds;
    bounds.charge_limits.current = {{100, 0}, {10, 0}};
    bounds.charge_limits.power = {{100, 3}, {10, 3}};
    bounds.voltage = {{800, 0}, {100, 0}};

    auto runtime = bounds;
    runtime.charge_limits.current = {{5, 0}, {5, 0}};
    runtime.charge_limits.power = {{5, 3}, {5, 3}};
    runtime.voltage = {{50, 0}, {50, 0}};
    d20::apply_dc_limits_bounds(bounds, runtime);
    REQUIRE(dt::from_RationalNumber(runtime.charge_limits.current.max) == 5.0f);
    REQUIRE(dt::from_RationalNumber(runtime.charge_limits.current.min) == 5.0f);
    REQUIRE(dt::from_RationalNumber(runtime.charge_limits.power.max) == 5000.0f);
    REQUIRE(dt::from_RationalNumber(runtime.charge_limits.power.min) == 5000.0f);
    REQUIRE(dt::from_RationalNumber(runtime.voltage.max) == 50.0f);
    REQUIRE(dt::from_RationalNumber(runtime.voltage.min) == 50.0f);

    WHEN("the runtime allocation is zero") {
        runtime.charge_limits.current = {{0, 0}, {0, 0}};
        runtime.charge_limits.power = {{0, 0}, {0, 0}};
        runtime.voltage = {{0, 0}, {0, 0}};
        d20::apply_dc_limits_bounds(bounds, runtime);
        REQUIRE(dt::from_RationalNumber(runtime.charge_limits.current.max) == 0.0f);
        REQUIRE(dt::from_RationalNumber(runtime.charge_limits.current.min) == 0.0f);
        REQUIRE(dt::from_RationalNumber(runtime.charge_limits.power.max) == 0.0f);
        REQUIRE(dt::from_RationalNumber(runtime.charge_limits.power.min) == 0.0f);
        REQUIRE(dt::from_RationalNumber(runtime.voltage.max) == 0.0f);
        REQUIRE(dt::from_RationalNumber(runtime.voltage.min) == 0.0f);
    }

    WHEN("a later runtime allocation rises within the accepted maximum") {
        runtime.charge_limits.current = {{30, 0}, {0, 0}};
        runtime.charge_limits.power = {{30, 3}, {0, 0}};
        runtime.voltage = {{300, 0}, {50, 0}};
        d20::apply_dc_limits_bounds(bounds, runtime);
        REQUIRE(dt::from_RationalNumber(runtime.charge_limits.current.max) == 30.0f);
        REQUIRE(dt::from_RationalNumber(runtime.charge_limits.current.min) == 10.0f);
        REQUIRE(dt::from_RationalNumber(runtime.charge_limits.power.max) == 30000.0f);
        REQUIRE(dt::from_RationalNumber(runtime.charge_limits.power.min) == 10000.0f);
        REQUIRE(dt::from_RationalNumber(runtime.voltage.max) == 300.0f);
        REQUIRE(dt::from_RationalNumber(runtime.voltage.min) == 100.0f);
    }

    WHEN("the accepted maximum is below the runtime minimum") {
        runtime.charge_limits.current = {{150, 0}, {120, 0}};
        runtime.charge_limits.power = {{150, 3}, {120, 3}};
        runtime.voltage = {{1000, 0}, {900, 0}};
        d20::apply_dc_limits_bounds(bounds, runtime);
        REQUIRE(dt::from_RationalNumber(runtime.charge_limits.current.max) == 100.0f);
        REQUIRE(dt::from_RationalNumber(runtime.charge_limits.current.min) == 100.0f);
        REQUIRE(dt::from_RationalNumber(runtime.charge_limits.power.max) == 100000.0f);
        REQUIRE(dt::from_RationalNumber(runtime.charge_limits.power.min) == 100000.0f);
        REQUIRE(dt::from_RationalNumber(runtime.voltage.max) == 800.0f);
        REQUIRE(dt::from_RationalNumber(runtime.voltage.min) == 800.0f);
    }

    REQUIRE(dt::from_RationalNumber(bounds.charge_limits.current.min) == 10.0f);
    REQUIRE(dt::from_RationalNumber(bounds.charge_limits.current.max) == 100.0f);
    REQUIRE(dt::from_RationalNumber(bounds.charge_limits.power.min) == 10000.0f);
    REQUIRE(dt::from_RationalNumber(bounds.charge_limits.power.max) == 100000.0f);
    REQUIRE(dt::from_RationalNumber(bounds.voltage.min) == 100.0f);
    REQUIRE(dt::from_RationalNumber(bounds.voltage.max) == 800.0f);
}

SCENARIO("ISO15118-20 DC runtime bounds intersect positive and negative BPT discharge limits") {
    d20::DcTransferLimits bounds;
    bounds.discharge_limits.emplace();
    bounds.discharge_limits->current.max = dt::from_float(40.0f);
    bounds.discharge_limits->current.min = dt::from_float(5.0f);
    bounds.discharge_limits->power.max = dt::from_float(30000.0f);
    bounds.discharge_limits->power.min = dt::from_float(5000.0f);

    auto positive_runtime = bounds;
    positive_runtime.discharge_limits->current.max = dt::from_float(10.0f);
    positive_runtime.discharge_limits->power.max = dt::from_float(10000.0f);
    positive_runtime.discharge_limits->current.min = dt::from_float(10.0f);
    positive_runtime.discharge_limits->power.min = dt::from_float(10000.0f);
    d20::apply_dc_limits_bounds(bounds, positive_runtime);
    REQUIRE(dt::from_RationalNumber(positive_runtime.discharge_limits->current.max) == 10.0f);
    REQUIRE(dt::from_RationalNumber(positive_runtime.discharge_limits->power.max) == 10000.0f);
    REQUIRE(dt::from_RationalNumber(positive_runtime.discharge_limits->current.min) == 10.0f);
    REQUIRE(dt::from_RationalNumber(positive_runtime.discharge_limits->power.min) == 10000.0f);

    bounds.discharge_limits->current.max = dt::from_float(-40.0f);
    bounds.discharge_limits->current.min = dt::from_float(-5.0f);
    bounds.discharge_limits->power.max = dt::from_float(-30000.0f);
    bounds.discharge_limits->power.min = dt::from_float(-5000.0f);
    auto negative_runtime = bounds;
    negative_runtime.discharge_limits->current.max = dt::from_float(-10.0f);
    negative_runtime.discharge_limits->power.max = dt::from_float(-10000.0f);
    negative_runtime.discharge_limits->current.min = dt::from_float(-10.0f);
    negative_runtime.discharge_limits->power.min = dt::from_float(-10000.0f);
    d20::apply_dc_limits_bounds(bounds, negative_runtime);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->current.max) == -10.0f);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->power.max) == -10000.0f);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->current.min) == -10.0f);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->power.min) == -10000.0f);

    negative_runtime.discharge_limits->current.max = dt::from_float(0.0f);
    negative_runtime.discharge_limits->power.max = dt::from_float(0.0f);
    d20::apply_dc_limits_bounds(bounds, negative_runtime);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->current.max) == 0.0f);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->power.max) == 0.0f);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->current.min) == 0.0f);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->power.min) == 0.0f);

    negative_runtime.discharge_limits->current.max = dt::from_float(-40.0f);
    negative_runtime.discharge_limits->power.max = dt::from_float(-30000.0f);
    negative_runtime.discharge_limits->current.min = dt::from_float(-1.0f);
    negative_runtime.discharge_limits->power.min = dt::from_float(-1000.0f);
    d20::apply_dc_limits_bounds(bounds, negative_runtime);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->current.min) == -5.0f);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->power.min) == -5000.0f);

    negative_runtime.discharge_limits->current.max = dt::from_float(-5.0f);
    negative_runtime.discharge_limits->power.max = dt::from_float(-5000.0f);
    negative_runtime.discharge_limits->current.min = dt::from_float(-10.0f);
    negative_runtime.discharge_limits->power.min = dt::from_float(-10000.0f);
    d20::apply_dc_limits_bounds(bounds, negative_runtime);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->current.max) == -5.0f);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->current.min) == -5.0f);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->power.max) == -5000.0f);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->power.min) == -5000.0f);

    negative_runtime.discharge_limits->current.max = dt::from_float(-50.0f);
    negative_runtime.discharge_limits->power.max = dt::from_float(-50000.0f);
    d20::apply_dc_limits_bounds(bounds, negative_runtime);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->current.max) == -40.0f);
    REQUIRE(dt::from_RationalNumber(negative_runtime.discharge_limits->power.max) == -30000.0f);

    auto no_runtime_discharge = d20::DcTransferLimits{};
    d20::apply_dc_limits_bounds(bounds, no_runtime_discharge);
    REQUIRE_FALSE(no_runtime_discharge.discharge_limits.has_value());
}

SCENARIO("ISO15118-20 DC ChargeParameterDiscovery waits for its correlated EVSE result") {
    auto evse_setup = create_default_evse_setup();
    std::optional<d20::PauseContext> pause_ctx{std::nullopt};
    session::feedback::Callbacks callbacks{};
    std::optional<session::feedback::DcCompatibilityRequest> compatibility_request;
    callbacks.dc_compatibility_check = [&compatibility_request](const auto& request) {
        compatibility_request = request;
    };
    auto state_helper = FsmStateHelper(session::SessionConfig(evse_setup), pause_ctx, callbacks);
    auto& ctx = state_helper.get_context();
    ctx.session = d20::Session(
        d20::SelectedServiceParameters(dt::ServiceCategory::DC, dt::DcConnector::Extended, dt::ControlMode::Scheduled,
                                       dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing));
    fsm::v2::FSM<d20::StateBase> fsm{ctx.create_state<d20::state::DC_ChargeParameterDiscovery>()};

    message_20::DC_ChargeParameterDiscoveryRequest cpd_req;
    cpd_req.header.session_id = ctx.session.get_id();
    auto& mode = cpd_req.transfer_mode.emplace<dt::DC_CPDReqEnergyTransferMode>();
    mode.max_charge_current = {100, 0};
    mode.max_charge_power = {100, 3};
    mode.max_voltage = {400, 0};
    state_helper.handle_request(cpd_req);
    REQUIRE_FALSE(fsm.feed(d20::Event::V2GTP_MESSAGE).transitioned());
    REQUIRE(compatibility_request.has_value());
    REQUIRE_FALSE(state_helper.get_message_exchange().has_response());

    GIVEN("a response with a different token arrives") {
        state_helper.set_active_control_event(
            d20::ControlEvent{d20::DcCompatibilityResponse{"foreign-token", d20::DcCompatibilityStatus::Accepted,
                                                           compatibility_limits(evse_setup.powersupply_limits)}});
        fsm.feed(d20::Event::CONTROL_MESSAGE);
        REQUIRE(fsm.get_current_state_id() == d20::StateID::DC_ChargeParameterDiscovery);
        REQUIRE_FALSE(state_helper.get_message_exchange().has_response());
    }

    WHEN("the matching result rejects the EV limits") {
        state_helper.set_active_control_event(d20::ControlEvent{
            d20::DcCompatibilityResponse{compatibility_request->request_id, d20::DcCompatibilityStatus::Rejected,
                                         compatibility_limits(evse_setup.powersupply_limits)}});
        fsm.feed(d20::Event::CONTROL_MESSAGE);
        THEN("the held request receives WrongChargeParameter and the session stops") {
            const auto response = ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>();
            REQUIRE(response.has_value());
            REQUIRE(response->response_code == dt::ResponseCode::FAILED_WrongChargeParameter);
            REQUIRE(ctx.session_stopped);
            state_helper.set_active_control_event(d20::ControlEvent{
                d20::DcCompatibilityResponse{compatibility_request->request_id, d20::DcCompatibilityStatus::Accepted,
                                             compatibility_limits(evse_setup.powersupply_limits)}});
            fsm.feed(d20::Event::CONTROL_MESSAGE);
            fsm.feed(d20::Event::TIMEOUT);
            const auto duplicate_response = ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>();
            REQUIRE(duplicate_response.has_value());
            REQUIRE(duplicate_response->response_code == dt::ResponseCode::FAILED_WrongChargeParameter);
            state_helper.get_message_exchange().check_and_clear_response();
            REQUIRE_FALSE(state_helper.get_message_exchange().has_response());
        }
    }
}

SCENARIO("ISO15118-20 DC compatibility timeout sends one generic FAILED response") {
    auto evse_setup = create_default_evse_setup();
    std::optional<d20::PauseContext> pause_ctx{std::nullopt};
    session::feedback::Callbacks callbacks{};
    auto state_helper = FsmStateHelper(session::SessionConfig(evse_setup), pause_ctx, callbacks);
    auto& ctx = state_helper.get_context();
    ctx.session = d20::Session(
        d20::SelectedServiceParameters(dt::ServiceCategory::DC, dt::DcConnector::Extended, dt::ControlMode::Scheduled,
                                       dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing));
    fsm::v2::FSM<d20::StateBase> fsm{ctx.create_state<d20::state::DC_ChargeParameterDiscovery>()};
    message_20::DC_ChargeParameterDiscoveryRequest cpd_req;
    cpd_req.header.session_id = ctx.session.get_id();
    auto& mode = cpd_req.transfer_mode.emplace<dt::DC_CPDReqEnergyTransferMode>();
    mode.max_charge_current = {100, 0};
    mode.max_charge_power = {100, 3};
    mode.max_voltage = {400, 0};
    state_helper.handle_request(cpd_req);
    fsm.feed(d20::Event::V2GTP_MESSAGE);

    ctx.set_active_timeout(d20::TimeoutType::DC_COMPATIBILITY);
    fsm.feed(d20::Event::TIMEOUT);
    fsm.feed(d20::Event::TIMEOUT);
    const auto response = ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>();
    REQUIRE(response.has_value());
    REQUIRE(response->response_code == dt::ResponseCode::FAILED);
    REQUIRE(ctx.session_stopped);
    state_helper.get_message_exchange().check_and_clear_response();
    REQUIRE_FALSE(state_helper.get_message_exchange().has_response());
}

SCENARIO("ISO15118-20 DC compatibility result cannot accept a session stopped by emergency shutdown") {
    auto evse_setup = create_default_evse_setup();
    std::optional<d20::PauseContext> pause_ctx{std::nullopt};
    session::feedback::Callbacks callbacks{};
    std::optional<session::feedback::DcCompatibilityRequest> compatibility_request;
    callbacks.dc_compatibility_check = [&compatibility_request](const auto& request) {
        compatibility_request = request;
    };
    auto state_helper = FsmStateHelper(session::SessionConfig(evse_setup), pause_ctx, callbacks);
    auto& ctx = state_helper.get_context();
    ctx.session = d20::Session(
        d20::SelectedServiceParameters(dt::ServiceCategory::DC, dt::DcConnector::Extended, dt::ControlMode::Scheduled,
                                       dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing));
    fsm::v2::FSM<d20::StateBase> fsm{ctx.create_state<d20::state::DC_ChargeParameterDiscovery>()};
    message_20::DC_ChargeParameterDiscoveryRequest cpd_req;
    cpd_req.header.session_id = ctx.session.get_id();
    auto& mode = cpd_req.transfer_mode.emplace<dt::DC_CPDReqEnergyTransferMode>();
    mode.max_charge_current = {100, 0};
    mode.max_charge_power = {100, 3};
    mode.max_voltage = {400, 0};
    state_helper.handle_request(cpd_req);
    fsm.feed(d20::Event::V2GTP_MESSAGE);
    REQUIRE(compatibility_request.has_value());

    ctx.session_stopped = true;
    state_helper.set_active_control_event(d20::ControlEvent{
        d20::DcCompatibilityResponse{compatibility_request->request_id, d20::DcCompatibilityStatus::Accepted,
                                     compatibility_limits(evse_setup.powersupply_limits)}});
    fsm.feed(d20::Event::CONTROL_MESSAGE);
    const auto response = ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>();
    REQUIRE(response.has_value());
    REQUIRE(response->response_code == dt::ResponseCode::FAILED);
    state_helper.get_message_exchange().check_and_clear_response();
    fsm.feed(d20::Event::CONTROL_MESSAGE);
    REQUIRE_FALSE(state_helper.get_message_exchange().has_response());
}

SCENARIO("ISO15118-20 DC compatibility results at the deadline fail even before timeout dispatch") {
    auto evse_setup = create_default_evse_setup();
    std::optional<d20::PauseContext> pause_ctx{std::nullopt};
    session::feedback::Callbacks callbacks{};
    std::optional<session::feedback::DcCompatibilityRequest> compatibility_request;
    callbacks.dc_compatibility_check = [&compatibility_request](const auto& request) {
        compatibility_request = request;
    };
    auto now = get_current_time_point();
    auto state_helper =
        FsmStateHelper(session::SessionConfig(evse_setup), pause_ctx, callbacks, [&now] { return now; });
    auto& ctx = state_helper.get_context();
    ctx.session = d20::Session(
        d20::SelectedServiceParameters(dt::ServiceCategory::DC, dt::DcConnector::Extended, dt::ControlMode::Scheduled,
                                       dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing));
    fsm::v2::FSM<d20::StateBase> fsm{ctx.create_state<d20::state::DC_ChargeParameterDiscovery>()};
    message_20::DC_ChargeParameterDiscoveryRequest cpd_req;
    cpd_req.header.session_id = ctx.session.get_id();
    auto& mode = cpd_req.transfer_mode.emplace<dt::DC_CPDReqEnergyTransferMode>();
    mode.max_charge_current = {100, 0};
    mode.max_charge_power = {100, 3};
    mode.max_voltage = {400, 0};
    state_helper.handle_request(cpd_req);
    fsm.feed(d20::Event::V2GTP_MESSAGE);
    REQUIRE(compatibility_request.has_value());

    now += std::chrono::milliseconds(d20::TIMEOUT_DC_COMPATIBILITY);
    state_helper.set_active_control_event(d20::ControlEvent{
        d20::DcCompatibilityResponse{compatibility_request->request_id, d20::DcCompatibilityStatus::Accepted,
                                     compatibility_limits(evse_setup.powersupply_limits)}});
    fsm.feed(d20::Event::CONTROL_MESSAGE);
    const auto response = ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>();
    REQUIRE(response.has_value());
    REQUIRE(response->response_code == dt::ResponseCode::FAILED);
    REQUIRE(ctx.session_stopped);
    state_helper.get_message_exchange().check_and_clear_response();
    REQUIRE_FALSE(state_helper.get_message_exchange().has_response());
}

SCENARIO("ISO15118-20 DC ChargeParameterDiscovery waiting accepts SessionStop and ignores the late result") {
    auto evse_setup = create_default_evse_setup();
    std::optional<d20::PauseContext> pause_ctx{std::nullopt};
    session::feedback::Callbacks callbacks{};
    std::optional<session::feedback::DcCompatibilityRequest> compatibility_request;
    callbacks.dc_compatibility_check = [&compatibility_request](const auto& request) {
        compatibility_request = request;
    };
    auto state_helper = FsmStateHelper(session::SessionConfig(evse_setup), pause_ctx, callbacks);
    auto& ctx = state_helper.get_context();
    ctx.session = d20::Session(
        d20::SelectedServiceParameters(dt::ServiceCategory::DC, dt::DcConnector::Extended, dt::ControlMode::Scheduled,
                                       dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing));
    fsm::v2::FSM<d20::StateBase> fsm{ctx.create_state<d20::state::DC_ChargeParameterDiscovery>()};
    message_20::DC_ChargeParameterDiscoveryRequest cpd_req;
    cpd_req.header.session_id = ctx.session.get_id();
    auto& mode = cpd_req.transfer_mode.emplace<dt::DC_CPDReqEnergyTransferMode>();
    mode.max_charge_current = {100, 0};
    mode.max_charge_power = {100, 3};
    mode.max_voltage = {400, 0};
    state_helper.handle_request(cpd_req);
    fsm.feed(d20::Event::V2GTP_MESSAGE);
    REQUIRE(compatibility_request.has_value());

    message_20::SessionStopRequest stop;
    stop.header.session_id = ctx.session.get_id();
    stop.charging_session = dt::ChargingSession::Terminate;
    state_helper.handle_request(stop);
    fsm.feed(d20::Event::V2GTP_MESSAGE);
    const auto stop_response = ctx.get_response<message_20::SessionStopResponse>();
    REQUIRE(stop_response.has_value());
    REQUIRE(stop_response->response_code == dt::ResponseCode::OK);
    REQUIRE(ctx.session_stopped);
    state_helper.get_message_exchange().check_and_clear_response();

    state_helper.set_active_control_event(d20::ControlEvent{
        d20::DcCompatibilityResponse{compatibility_request->request_id, d20::DcCompatibilityStatus::Accepted,
                                     compatibility_limits(evse_setup.powersupply_limits)}});
    fsm.feed(d20::Event::CONTROL_MESSAGE);
    REQUIRE_FALSE(state_helper.get_message_exchange().has_response());
    REQUIRE_FALSE(state_helper.get_message_exchange().has_response());
}

SCENARIO("ISO15118-20 DC ChargeParameterDiscovery waiting rejects a second CPD request") {
    auto evse_setup = create_default_evse_setup();
    std::optional<d20::PauseContext> pause_ctx{std::nullopt};
    session::feedback::Callbacks callbacks{};
    auto state_helper = FsmStateHelper(session::SessionConfig(evse_setup), pause_ctx, callbacks);
    auto& ctx = state_helper.get_context();
    ctx.session = d20::Session(
        d20::SelectedServiceParameters(dt::ServiceCategory::DC, dt::DcConnector::Extended, dt::ControlMode::Scheduled,
                                       dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing));
    fsm::v2::FSM<d20::StateBase> fsm{ctx.create_state<d20::state::DC_ChargeParameterDiscovery>()};
    message_20::DC_ChargeParameterDiscoveryRequest cpd_req;
    cpd_req.header.session_id = ctx.session.get_id();
    auto& mode = cpd_req.transfer_mode.emplace<dt::DC_CPDReqEnergyTransferMode>();
    mode.max_charge_current = {100, 0};
    mode.max_charge_power = {100, 3};
    mode.max_voltage = {400, 0};
    state_helper.handle_request(cpd_req);
    fsm.feed(d20::Event::V2GTP_MESSAGE);

    state_helper.handle_request(cpd_req);
    fsm.feed(d20::Event::V2GTP_MESSAGE);
    const auto response = ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>();
    REQUIRE(response.has_value());
    REQUIRE(response->response_code == dt::ResponseCode::FAILED_SequenceError);
    REQUIRE(ctx.session_stopped);
}

SCENARIO("ISO15118-20 DC compatibility rejects limits that collapse at the encoded boundary") {
    auto evse_setup = create_default_evse_setup();
    std::optional<d20::PauseContext> pause_ctx{std::nullopt};
    session::feedback::Callbacks callbacks{};
    std::optional<session::feedback::DcCompatibilityRequest> compatibility_request;
    callbacks.dc_compatibility_check = [&compatibility_request](const auto& request) {
        compatibility_request = request;
    };
    auto state_helper = FsmStateHelper(session::SessionConfig(evse_setup), pause_ctx, callbacks);
    auto& ctx = state_helper.get_context();
    ctx.session = d20::Session(
        d20::SelectedServiceParameters(dt::ServiceCategory::DC, dt::DcConnector::Extended, dt::ControlMode::Scheduled,
                                       dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing));
    fsm::v2::FSM<d20::StateBase> fsm{ctx.create_state<d20::state::DC_ChargeParameterDiscovery>()};
    message_20::DC_ChargeParameterDiscoveryRequest cpd_req;
    cpd_req.header.session_id = ctx.session.get_id();
    auto& mode = cpd_req.transfer_mode.emplace<dt::DC_CPDReqEnergyTransferMode>();
    mode.max_charge_current = {100, 0};
    mode.max_charge_power = {100, 3};
    mode.max_voltage = {400, 0};
    state_helper.handle_request(cpd_req);
    fsm.feed(d20::Event::V2GTP_MESSAGE);
    REQUIRE(compatibility_request.has_value());

    d20::DcCompatibilityLimits collapsed;
    collapsed.maximum_current = 12.3456;
    collapsed.minimum_current = 12.3456;
    collapsed.maximum_power = 10000.0;
    collapsed.minimum_power = 10000.0;
    collapsed.maximum_voltage = 400.0;
    collapsed.minimum_voltage = 400.0;
    state_helper.set_active_control_event(d20::ControlEvent{d20::DcCompatibilityResponse{
        compatibility_request->request_id, d20::DcCompatibilityStatus::Accepted, collapsed}});
    fsm.feed(d20::Event::CONTROL_MESSAGE);
    const auto response = ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>();
    REQUIRE(response.has_value());
    REQUIRE(response->response_code == dt::ResponseCode::FAILED);
    REQUIRE(ctx.session_stopped);
}

SCENARIO("ISO15118-20 compatibility encodes a fractional minimum with the normal rational representation") {
    auto evse_setup = create_default_evse_setup();
    evse_setup.powersupply_limits.charge_limits.current = {{100, 0}, {0, 0}};
    evse_setup.powersupply_limits.charge_limits.power = {{100, 3}, {0, 0}};
    evse_setup.powersupply_limits.voltage = {{400, 0}, {0, 0}};
    evse_setup.dc_limits = evse_setup.powersupply_limits;
    std::optional<d20::PauseContext> pause_ctx{std::nullopt};
    session::feedback::Callbacks callbacks{};
    std::optional<session::feedback::DcCompatibilityRequest> compatibility_request;
    callbacks.dc_compatibility_check = [&compatibility_request](const auto& request) {
        compatibility_request = request;
    };
    auto state_helper = FsmStateHelper(session::SessionConfig(evse_setup), pause_ctx, callbacks);
    auto& ctx = state_helper.get_context();
    ctx.session = d20::Session(
        d20::SelectedServiceParameters(dt::ServiceCategory::DC, dt::DcConnector::Extended, dt::ControlMode::Scheduled,
                                       dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing));
    fsm::v2::FSM<d20::StateBase> fsm{ctx.create_state<d20::state::DC_ChargeParameterDiscovery>()};
    message_20::DC_ChargeParameterDiscoveryRequest cpd_req;
    cpd_req.header.session_id = ctx.session.get_id();
    auto& mode = cpd_req.transfer_mode.emplace<dt::DC_CPDReqEnergyTransferMode>();
    mode.max_charge_current = {100, 0};
    mode.max_charge_power = {100, 3};
    mode.max_voltage = {400, 0};
    state_helper.handle_request(cpd_req);
    fsm.feed(d20::Event::V2GTP_MESSAGE);
    REQUIRE(compatibility_request.has_value());

    auto accepted = compatibility_limits(evse_setup.powersupply_limits);
    accepted.minimum_current = static_cast<double>(1.2f);
    state_helper.set_active_control_event(d20::ControlEvent{d20::DcCompatibilityResponse{
        compatibility_request->request_id, d20::DcCompatibilityStatus::Accepted, accepted}});
    fsm.feed(d20::Event::CONTROL_MESSAGE);

    const auto response = ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>();
    REQUIRE(response.has_value());
    REQUIRE(response->response_code == dt::ResponseCode::OK);
    const auto minimum = std::get<dt::DC_CPDResEnergyTransferMode>(response->transfer_mode).min_charge_current;
    REQUIRE(static_cast<double>(minimum.value) * std::pow(10.0, minimum.exponent) ==
            static_cast<double>(dt::from_float(1.2f).value) * std::pow(10.0, dt::from_float(1.2f).exponent));
}
