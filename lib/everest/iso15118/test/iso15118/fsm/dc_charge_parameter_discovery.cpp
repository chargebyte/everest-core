// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Pionix GmbH and Contributors to EVerest
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "helper.hpp"

#include <iso15118/d20/state/dc_charge_parameter_discovery.hpp>

#include <iso15118/message/dc_charge_parameter_discovery.hpp>

using namespace iso15118;

namespace dt = message_20::datatypes;

SCENARIO("ISO15118-20 dc charge parameter discovery state transitions") {

    auto evse_setup = create_default_evse_setup();
    evse_setup.powersupply_limits.voltage.min = {450, 0};

    std::optional<d20::PauseContext> pause_ctx{std::nullopt};
    session::feedback::Callbacks callbacks{};

    auto state_helper = FsmStateHelper(session::SessionConfig(evse_setup), pause_ctx, callbacks);
    auto& ctx = state_helper.get_context();
    ctx.session = d20::Session();

    GIVEN("Bad case - incompatible limits must not override unknown session") {
        fsm::v2::FSM<d20::StateBase> fsm{ctx.create_state<d20::state::DC_ChargeParameterDiscovery>()};

        message_20::DC_ChargeParameterDiscoveryRequest req;
        req.header.session_id = d20::Session().get_id();
        req.header.timestamp = 1691411798;

        auto& req_out = req.transfer_mode.emplace<dt::DC_CPDReqEnergyTransferMode>();
        req_out.max_charge_power = {50, 3};
        req_out.min_charge_power = {0, 0};
        req_out.max_charge_current = {125, 0};
        req_out.min_charge_current = {0, 0};
        req_out.max_voltage = {400, 0};
        req_out.min_voltage = {0, 0};

        state_helper.handle_request(req);
        const auto result = fsm.feed(d20::Event::V2GTP_MESSAGE);

        THEN("FAILED_UnknownSession is preserved") {
            REQUIRE(result.transitioned() == false);
            REQUIRE(fsm.get_current_state_id() == d20::StateID::DC_ChargeParameterDiscovery);
            REQUIRE(ctx.session_stopped == true);

            const auto response_message = ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>();
            REQUIRE(response_message.has_value());
            REQUIRE(response_message->response_code == dt::ResponseCode::FAILED_UnknownSession);
        }
    }
}

TEST_CASE("DC charge parameter discovery uses the application compatibility result") {
    const auto service = GENERATE(dt::ServiceCategory::DC, dt::ServiceCategory::DC_BPT, dt::ServiceCategory::MCS,
                                  dt::ServiceCategory::MCS_BPT);
    const bool bpt = service == dt::ServiceCategory::DC_BPT or service == dt::ServiceCategory::MCS_BPT;
    auto setup = create_default_evse_setup();
    auto& limits = setup.powersupply_limits;
    limits.voltage = {{900, 0}, {100, 0}};
    limits.charge_limits.current = {{500, 0}, {5, 0}};
    limits.charge_limits.power = {{300, 3}, {0, 0}};
    if (bpt) {
        auto& discharge = limits.discharge_limits.emplace();
        discharge.current = {{-250, 0}, {-5, 0}};
        discharge.power = {{-100, 3}, {0, 0}};
    }
    auto adjusted = limits;
    adjusted.voltage.max = {450, 0};
    adjusted.charge_limits.current.max = {125, 0};
    adjusted.charge_limits.power.max = {50, 3};
    std::optional<session::feedback::DcCompatibilityResult> decision =
        session::feedback::DcCompatibilityResult{true, adjusted};
    auto expected = dt::ResponseCode::OK;
    bool install_callback = true;
    bool unknown_session = false;
    bool wrong_mode = false;
    SECTION("accepted") {
    }
    SECTION("incompatible") {
        decision->compatible = false;
        expected = dt::ResponseCode::FAILED_WrongChargeParameter;
    }
    SECTION("calculation unavailable") {
        decision.reset();
        expected = dt::ResponseCode::FAILED;
    }
    SECTION("callback absent") {
        install_callback = false;
        expected = dt::ResponseCode::FAILED;
    }
    SECTION("unknown session is rejected before the callback") {
        unknown_session = true;
        expected = dt::ResponseCode::FAILED_UnknownSession;
    }
    SECTION("wrong transfer mode is rejected before the callback") {
        wrong_mode = true;
        expected = dt::ResponseCode::FAILED_WrongChargeParameter;
    }

    bool called = false;
    bool published = false;
    session::feedback::Callbacks callbacks{};
    if (install_callback) {
        callbacks.check_dc_charge_parameters = [&](auto selected, const auto& ev, const auto& snapshot) {
            called = true;
            REQUIRE(selected == service);
            REQUIRE(ev.current == 125.0f);
            REQUIRE(ev.voltage == 400.0f);
            REQUIRE(ev.power == 50000.0f);
            REQUIRE(dt::from_RationalNumber(snapshot.voltage.max) == 900.0f);
            return decision;
        };
    }
    callbacks.dc_evse_adjusted_limits = [&](const auto&) { published = true; };
    std::optional<d20::PauseContext> pause;
    FsmStateHelper helper(session::SessionConfig(setup), pause, callbacks);
    auto& ctx = helper.get_context();
    ctx.session =
        d20::Session(d20::SelectedServiceParameters(service, dt::DcConnector::Extended, dt::ControlMode::Scheduled,
                                                    dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing));
    message_20::DC_ChargeParameterDiscoveryRequest request;
    request.header.timestamp = 1691411798;
    request.header.session_id = unknown_session ? d20::Session().get_id() : ctx.session.get_id();
    if (bpt != wrong_mode) {
        request.transfer_mode.emplace<dt::BPT_DC_CPDReqEnergyTransferMode>();
    }
    auto& mode =
        std::visit([](auto& value) -> dt::DC_CPDReqEnergyTransferMode& { return value; }, request.transfer_mode);
    mode.max_voltage = {400, 0};
    mode.max_charge_current = {125, 0};
    mode.max_charge_power = {50, 3};
    helper.handle_request(request);
    fsm::v2::FSM<d20::StateBase> state{ctx.create_state<d20::state::DC_ChargeParameterDiscovery>()};
    const auto result = state.feed(d20::Event::V2GTP_MESSAGE);
    const auto response = ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>();
    REQUIRE(response);
    REQUIRE(response->response_code == expected);
    REQUIRE(called == (install_callback and not unknown_session and not wrong_mode));
    REQUIRE(published == (expected == dt::ResponseCode::OK));
    REQUIRE(ctx.session_stopped == (expected != dt::ResponseCode::OK));
    REQUIRE(result.transitioned() == (expected == dt::ResponseCode::OK));
    REQUIRE(ctx.dc_limits_locked_after_charge_param == (expected == dt::ResponseCode::OK));
    if (expected == dt::ResponseCode::OK) {
        REQUIRE(dt::from_RationalNumber(ctx.session_config.dc_limits.voltage.max) == 450.0f);
        REQUIRE(dt::from_RationalNumber(ctx.session_config.dc_limits.charge_limits.power.max) == 50000.0f);
        if (bpt) {
            REQUIRE(ctx.session_config.dc_limits.discharge_limits);
            REQUIRE(dt::from_RationalNumber(ctx.session_config.dc_limits.discharge_limits->current.max) == -250.0f);
        }
    }
}
