// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "../../EvseManager/dc_compatibility.hpp"
#include "dc_compatibility.hpp"

#include <everest/util/fsm/fsm.hpp>
#include <gtest/gtest.h>
#include <tests/mock_mqtt_abstraction.hpp>
#include <utils/config.hpp>

#include <iso15118/d20/context.hpp>
#include <iso15118/d20/state/dc_charge_parameter_discovery.hpp>
#include <iso15118/message/decode.hpp>
#include <iso15118/message/variant.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>

namespace {
namespace dt = iso15118::message_20::datatypes;
namespace api = types::iso15118;
using json = nlohmann::json;

// Exercise the real framework command handlers without a broker or network thread.
class LoopbackMqtt : public Everest::tests::MockMQTTAbstraction {
public:
    using MockMQTTAbstraction::publish;
    bool drop_results{false};
    std::optional<json> late_result;

    void publish(const std::string& topic, const json& payload) override {
        publish(topic, payload, Everest::QOS::QOS2);
    }

    void publish(const std::string& topic, const json& payload, Everest::QOS qos, bool retain = false,
                 bool record_retained = true) override {
        MockMQTTAbstraction::publish(topic, payload, qos, retain, record_retained);
        const auto found = registered_handlers().find(topic);
        if (found == registered_handlers().end()) {
            return;
        }
        const auto handler = found->second;
        if (handler->type == HandlerType::Call) {
            (*handler->handler)(topic, payload.at("data"));
        } else if (handler->type == HandlerType::Result) {
            const auto data = payload.at("data").at("data");
            if (drop_results) {
                late_result = data;
            } else {
                (*handler->handler)(topic, data);
            }
        }
    }
};

json serialized_config() {
    const json command = {{"timeout_ms", 20},
                          {"arguments",
                           {{"protocol", {{"type", "string"}}},
                            {"service", {{"type", "string"}}},
                            {"ev_limits", {{"type", "object"}}},
                            {"maximum_limits", {{"type", "object"}}},
                            {"minimum_limits", {{"type", "object"}}}}},
                          {"result", {{"type", "object"}}}};
    const json interface = {
        {"cmds", {{"check_dc_charge_parameters", command}}}, {"vars", json::object()}, {"errors", json::object()}};
    const json manifest = {{"provides", {{"main", {{"interface", "evse_manager"}}}}},
                           {"requires", {{"r", {{"interface", "evse_manager"}}}}}};
    return {
        {"module_config",
         {{"standalone", false},
          {"module_name", "TestModule"},
          {"module_id", "test_module"},
          {"configuration_parameters", json::object()},
          {"telemetry_enabled", false},
          {"connections",
           {{"r", {{{"module_id", "test_module"}, {"implementation_id", "main"}, {"requirement", {{"id", "r"}}}}}}}},
          {"mapping", nullptr}}},
        {"manifests", {{"TestModule", manifest}}},
        {"interface_definitions", {{"evse_manager", interface}}},
        {"module_names", {{"test_module", "TestModule"}}}};
}

class DcCompatibilityCommandTest : public testing::Test {
protected:
    std::shared_ptr<LoopbackMqtt> mqtt = std::make_shared<LoopbackMqtt>();
    Everest::Config config{Everest::MQTTSettings{}, serialized_config()};
    Everest::Everest runtime{"test_module", config, true, mqtt, "telemetry/", false, true};
    Everest::ModuleAdapter adapter;
    std::unique_ptr<evse_managerIntf> manager;
    iso15118::d20::DcTransferLimits limits{};
    iso15118::session::feedback::DcMaximumLimits ev;
    std::optional<json> result_override;
    std::function<void()> during_command;
    json received;
    bool handler_fails{false};

    std::array<uint8_t, 16384> output{};
    iso15118::d20::MessageExchange exchange{iso15118::io::StreamOutputView{output.data(), output.size()}};
    std::optional<iso15118::d20::PauseContext> pause;
    std::optional<iso15118::d20::ControlEvent> active_event;
    iso15118::d20::Timeouts timeouts;
    std::unique_ptr<iso15118::d20::Context> ctx;
    bool published{false};
    bool connected{true};

    void SetUp() override {
        limits.voltage = {{1000, 0}, {100, 0}};
        limits.charge_limits.current = {{500, 0}, {5, 0}};
        limits.charge_limits.power = {{300, 3}, {1, 3}};
        limits.power_ramp_limit = dt::RationalNumber{10, 3};
        ev.voltage = 400.0f;
        ev.current = 125.0f;
        ev.power = 50000.0f;
        adapter.call = [this](const auto& req, const auto& name, const auto& args) {
            return runtime.call_cmd(req, name, args);
        };
        adapter.get_error_manager_req = [this](const auto& req) { return runtime.get_error_manager_req(req); };
        adapter.get_error_state_monitor_req = [this](const auto& req) {
            return runtime.get_error_state_monitor_req(req);
        };
        manager = std::make_unique<evse_managerIntf>(&adapter, Requirement{"r", 0}, "test_module", std::nullopt);
        runtime.provide_cmd("main", "check_dc_charge_parameters", [this](const json& args) -> json {
            received = args;
            if (during_command) {
                during_command();
            }
            if (handler_fails) {
                throw std::runtime_error("calculation failed");
            }
            if (result_override) {
                return *result_override;
            }
            return module::check_dc_charge_parameters(args.at("protocol").get<api::SupportedAppProtocol>(),
                                                      args.at("service").get<api::ServiceCategory>(),
                                                      args.at("ev_limits").get<api::DcEvMaximumLimits>(),
                                                      args.at("maximum_limits").get<api::DcEvseMaximumLimits>(),
                                                      args.at("minimum_limits").get<api::DcEvseMinimumLimits>());
        });
    }

    auto call(dt::ServiceCategory service = dt::ServiceCategory::DC) {
        return module::charger::check_dc_charge_parameters(connected ? manager.get() : nullptr, service, ev, limits);
    }

    void prepare_cpd(dt::ServiceCategory service = dt::ServiceCategory::DC) {
        iso15118::session::EvseSetupConfig setup{};
        setup.powersupply_limits = limits;
        setup.dc_limits = limits;
        iso15118::session::feedback::Callbacks callbacks;
        callbacks.check_dc_charge_parameters = [this](auto selected, const auto& values, const auto& snapshot) {
            return module::charger::check_dc_charge_parameters(connected ? manager.get() : nullptr, selected, values,
                                                               snapshot);
        };
        callbacks.dc_evse_adjusted_limits = [this](const auto&) { published = true; };
        ctx = std::make_unique<iso15118::d20::Context>(callbacks, iso15118::session::SessionConfig{setup}, pause,
                                                       active_event, exchange, timeouts);
        ctx->session = iso15118::d20::Session(
            iso15118::d20::SelectedServiceParameters(service, dt::DcConnector::Extended, dt::ControlMode::Scheduled,
                                                     dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing));
    }

    std::optional<iso15118::message_20::DC_ChargeParameterDiscoveryResponse> run_cpd(bool bpt = false) {
        iso15118::message_20::DC_ChargeParameterDiscoveryRequest request{};
        request.header = {ctx->session.get_id(), 1691411798};
        if (bpt) {
            request.transfer_mode.emplace<dt::BPT_DC_CPDReqEnergyTransferMode>();
        }
        auto& mode =
            std::visit([](auto& value) -> dt::DC_CPDReqEnergyTransferMode& { return value; }, request.transfer_mode);
        mode.max_voltage = dt::from_float(ev.voltage);
        mode.max_charge_current = dt::from_float(ev.current);
        mode.max_charge_power = dt::from_float(ev.power.value_or(0.0f));
        exchange.set_request(std::make_unique<iso15118::message_20::RequestVariant>(request));
        fsm::v2::FSM<iso15118::d20::StateBase> state{
            ctx->create_state<iso15118::d20::state::DC_ChargeParameterDiscovery>()};
        state.feed(iso15118::d20::Event::V2GTP_MESSAGE);
        const auto [available, size, payload, type] = exchange.check_and_clear_response();
        if (not available or size == 0) {
            ADD_FAILURE() << "No encoded CPD response";
            return std::nullopt;
        }
        return iso15118::message_20::decode<iso15118::message_20::DC_ChargeParameterDiscoveryResponse>(
            payload, iso15118::io::StreamInputView{output.data(), size});
    }
};

TEST_F(DcCompatibilityCommandTest, CompleteCpdPathUsesProtocolServiceAndSnapshot) {
    for (const auto service : {dt::ServiceCategory::DC, dt::ServiceCategory::DC_BPT, dt::ServiceCategory::MCS,
                               dt::ServiceCategory::MCS_BPT}) {
        SCOPED_TRACE(static_cast<int>(service));
        const bool bpt = service == dt::ServiceCategory::DC_BPT or service == dt::ServiceCategory::MCS_BPT;
        if (bpt) {
            limits.discharge_limits = iso15118::d20::Limits{{{-100, 3}, {-1, 3}}, {{-250, 0}, {-5, 0}}};
        }
        published = false;
        prepare_cpd(service);
        const auto response = run_cpd(bpt);
        ASSERT_TRUE(response);
        EXPECT_EQ(response->response_code, dt::ResponseCode::OK);
        ASSERT_TRUE(received.is_object());
        EXPECT_EQ(received.at("protocol"), "ISO15118D20");
        const auto expected_service = service == dt::ServiceCategory::DC       ? api::ServiceCategory::DC
                                      : service == dt::ServiceCategory::DC_BPT ? api::ServiceCategory::DC_BPT
                                      : service == dt::ServiceCategory::MCS    ? api::ServiceCategory::MCS
                                                                               : api::ServiceCategory::MCS_BPT;
        EXPECT_EQ(received.at("service").get<api::ServiceCategory>(), expected_service);
        EXPECT_EQ(received.at("ev_limits").get<api::DcEvMaximumLimits>().dc_ev_maximum_power_limit, 50000.0);
        EXPECT_EQ(received.at("maximum_limits").get<api::DcEvseMaximumLimits>().evse_maximum_voltage_limit, 1000.0);
        EXPECT_EQ(received.at("minimum_limits").get<api::DcEvseMinimumLimits>().evse_minimum_voltage_limit, 100.0);
        const auto& mode = std::visit([](const auto& value) -> const dt::DC_CPDResEnergyTransferMode& { return value; },
                                      response->transfer_mode);
        EXPECT_FLOAT_EQ(dt::from_RationalNumber(mode.max_voltage), 450.0f);
        EXPECT_FLOAT_EQ(dt::from_RationalNumber(mode.max_charge_current), 125.0f);
        EXPECT_FLOAT_EQ(dt::from_RationalNumber(mode.max_charge_power), 50000.0f);
        EXPECT_FLOAT_EQ(dt::from_RationalNumber(mode.min_charge_power), 1000.0f);
        EXPECT_TRUE(published);
        EXPECT_FALSE(ctx->session_stopped);
        EXPECT_TRUE(ctx->dc_limits_locked_after_charge_param);
        if (bpt) {
            const auto& bpt_mode = std::get<dt::BPT_DC_CPDResEnergyTransferMode>(response->transfer_mode);
            EXPECT_FLOAT_EQ(dt::from_RationalNumber(bpt_mode.max_discharge_current), -250.0f);
        }
    }
}

TEST_F(DcCompatibilityCommandTest, RejectionStopsWithoutPublishingOrLocking) {
    ev.voltage = 100.0f;
    prepare_cpd();
    const auto response = run_cpd();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->response_code, dt::ResponseCode::FAILED_WrongChargeParameter);
    EXPECT_TRUE(ctx->session_stopped);
    EXPECT_FALSE(published);
    EXPECT_FALSE(ctx->dc_limits_locked_after_charge_param);
}

TEST_F(DcCompatibilityCommandTest, MissingConnectionHandlerErrorAndMalformedResultFailClosed) {
    for (const auto failure : {0, 1, 2, 3, 4}) {
        SCOPED_TRACE(failure);
        connected = failure != 0;
        handler_fails = failure == 1;
        result_override.reset();
        if (failure == 2) {
            result_override = json{{"status", "Unavailable"}};
        } else if (failure == 3) {
            result_override = json{{"status", "Accepted"}};
        } else if (failure == 4) {
            result_override = json{{"status", "unknown status"}};
        }
        published = false;
        prepare_cpd();
        const auto response = run_cpd();
        ASSERT_TRUE(response);
        EXPECT_EQ(response->response_code, dt::ResponseCode::FAILED);
        EXPECT_TRUE(ctx->session_stopped);
        EXPECT_FALSE(published);
        EXPECT_FALSE(ctx->dc_limits_locked_after_charge_param);
    }
}

TEST_F(DcCompatibilityCommandTest, TimeoutAndLateResultDoNotAcceptOrPublishLimits) {
    mqtt->drop_results = true;
    prepare_cpd();
    const auto start = std::chrono::steady_clock::now();
    const auto response = run_cpd();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    ASSERT_TRUE(response);
    EXPECT_EQ(response->response_code, dt::ResponseCode::FAILED);
    EXPECT_GE(elapsed, std::chrono::milliseconds(20));
    EXPECT_LT(elapsed, std::chrono::milliseconds(900));
    EXPECT_TRUE(ctx->session_stopped);
    EXPECT_FALSE(published);
    EXPECT_FALSE(ctx->dc_limits_locked_after_charge_param);
    ASSERT_TRUE(mqtt->late_result);
    bool found_result = false;
    for (const auto& [topic, handler] : mqtt->handler_history()) {
        if (handler->type == HandlerType::Result) {
            found_result = true;
            EXPECT_EQ(mqtt->registered_handlers().count(topic), 0u);
            EXPECT_NO_THROW((*handler->handler)(topic, *mqtt->late_result));
        }
    }
    EXPECT_TRUE(found_result);
    EXPECT_FALSE(published);
    EXPECT_FALSE(ctx->dc_limits_locked_after_charge_param);
}

TEST_F(DcCompatibilityCommandTest, SnapshotSurvivesCapabilityChangesDuringCommand) {
    prepare_cpd();
    during_command = [this] {
        ctx->session_config.powersupply_limits.voltage.max = {800, 0};
        ctx->session_config.powersupply_limits.charge_limits.power.max = {20, 3};
    };
    const auto response = run_cpd();
    ASSERT_TRUE(response);
    ASSERT_EQ(response->response_code, dt::ResponseCode::OK);
    EXPECT_EQ(received.at("maximum_limits").get<api::DcEvseMaximumLimits>().evse_maximum_power_limit, 300000.0);
    EXPECT_FLOAT_EQ(dt::from_RationalNumber(ctx->session_config.powersupply_limits.charge_limits.power.max), 20000.0f);
    EXPECT_FLOAT_EQ(dt::from_RationalNumber(ctx->session_config.dc_limits.charge_limits.power.max), 50000.0f);
    EXPECT_FLOAT_EQ(dt::from_RationalNumber(ctx->dc_limits_after_charge_param_bounds->charge_limits.power.max),
                    50000.0f);
}

TEST_F(DcCompatibilityCommandTest, MaximumEncodingNeverRoundsAboveResultForAnyDcService) {
    for (const auto service : {dt::ServiceCategory::DC, dt::ServiceCategory::DC_BPT, dt::ServiceCategory::MCS,
                               dt::ServiceCategory::MCS_BPT}) {
        for (const auto value : {439.96f, 499.99f, 999.96f}) {
            api::DcCompatibilityResult decision;
            decision.status = api::DcCompatibilityStatus::Accepted;
            decision.maximum_limits = api::DcEvseMaximumLimits{99.996f, 199996.0f, value};
            result_override = decision;
            const auto result = call(service);
            ASSERT_TRUE(result);
            ASSERT_TRUE(result->compatible);
            const auto wire_value = [](const auto& number) {
                return static_cast<double>(number.value) * std::pow(10.0, number.exponent);
            };
            EXPECT_LE(wire_value(result->limits.voltage.max), value);
            EXPECT_LE(wire_value(result->limits.charge_limits.current.max), 99.996f);
            EXPECT_LE(wire_value(result->limits.charge_limits.power.max), 199996.0f);
            EXPECT_FLOAT_EQ(dt::from_RationalNumber(result->limits.voltage.min), 100.0f);
            ASSERT_TRUE(result->limits.power_ramp_limit);
            EXPECT_FLOAT_EQ(dt::from_RationalNumber(*result->limits.power_ramp_limit), 10000.0f);
        }
    }
}

TEST_F(DcCompatibilityCommandTest, InvalidOrUnencodableResultIsUnavailable) {
    for (const auto field : {0, 1, 2}) {
        const float minimum = field == 0 ? 100.0f : field == 1 ? 5.0f : 1000.0f;
        const float above_capability = field == 0 ? 1100.0f : field == 1 ? 600.0f : 400000.0f;
        for (const auto invalid : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                                   -1.0f, std::numeric_limits<float>::max(), above_capability,
                                   std::nextafter(minimum, std::numeric_limits<float>::infinity())}) {
            SCOPED_TRACE(field);
            SCOPED_TRACE(invalid);
            api::DcCompatibilityResult decision;
            decision.status = api::DcCompatibilityStatus::Accepted;
            auto& maximum = decision.maximum_limits.emplace(api::DcEvseMaximumLimits{100.0f, 200000.0f, 450.0f});
            if (field == 0) {
                maximum.evse_maximum_voltage_limit = invalid;
            } else if (field == 1) {
                maximum.evse_maximum_current_limit = invalid;
            } else {
                maximum.evse_maximum_power_limit = invalid;
            }
            result_override = decision;
            EXPECT_FALSE(call());
        }
    }
}

TEST_F(DcCompatibilityCommandTest, UnsupportedServiceDoesNotSendACommand) {
    EXPECT_FALSE(call(dt::ServiceCategory::AC));
    EXPECT_TRUE(received.is_null());
}

} // namespace
