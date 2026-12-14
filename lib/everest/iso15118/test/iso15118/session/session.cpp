// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <algorithm>
#include <array>
#include <cbv2g/din/din_msgDefDecoder.h>
#include <cbv2g/iso_2/iso2_msgDefDecoder.h>
#include <chrono>
#include <iso15118/detail/message_2/decode_response.hpp>
#include <iso15118/detail/message_din/decode_response.hpp>
#include <memory>
#include <optional>
#include <type_traits>

#include <sys/syscall.h>
#include <unistd.h>

#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <iso15118/message/authorization.hpp>
#include <iso15118/message/authorization_setup.hpp>
#include <iso15118/message/decode.hpp>
#include <iso15118/message/service_discovery.hpp>
#include <iso15118/message/session_setup.hpp>
#include <iso15118/message/session_stop.hpp>
#include <iso15118/message/variant.hpp>
#include <iso15118/message_2/authorization.hpp>
#include <iso15118/message_2/charge_parameter_discovery.hpp>
#include <iso15118/message_2/payment_service_selection.hpp>
#include <iso15118/message_2/power_delivery.hpp>
#include <iso15118/message_2/service_discovery.hpp>
#include <iso15118/message_2/session_setup.hpp>
#include <iso15118/message_2/session_stop.hpp>
#include <iso15118/message_2/variant.hpp>
#include <iso15118/message_din/charge_parameter_discovery.hpp>
#include <iso15118/message_din/contract_authentication.hpp>
#include <iso15118/message_din/service_discovery.hpp>
#include <iso15118/message_din/service_payment_selection.hpp>
#include <iso15118/message_din/session_setup.hpp>
#include <iso15118/message_din/session_stop.hpp>
#include <iso15118/message_din/variant.hpp>
#include <iso15118/session/iso.hpp>
#include <iso15118/tbd_controller.hpp>

#include "mock_connection.hpp"

namespace {
auto now = iso15118::TimePoint{} + std::chrono::seconds(1);
}

// Interpose the monotonic clock only in this executable; certificate wall time stays real.
extern "C" int clock_gettime(clockid_t clock, timespec* value) noexcept {
    if (clock != CLOCK_MONOTONIC) {
        return static_cast<int>(syscall(SYS_clock_gettime, clock, value));
    }
    const auto elapsed = now.time_since_epoch();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(elapsed);
    value->tv_sec = seconds.count();
    value->tv_nsec = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed - seconds).count();
    return 0;
}

namespace {
using namespace std::chrono_literals;
namespace dt = iso15118::message_20::datatypes;
using iso15118::test::MockConnection;

iso15118::session::SessionConfig make_eim_session_config() {
    iso15118::session::EvseSetupConfig setup{};
    setup.authorization_services = {dt::Authorization::EIM};
    setup.control_mobility_modes = {{dt::ControlMode::Scheduled, dt::MobilityNeedsMode::ProvidedByEvcc}};
    return iso15118::session::SessionConfig{setup};
}

struct SessionFixture {
    iso15118::session::feedback::Callbacks callbacks;
    std::optional<iso15118::d20::PauseContext> pause_ctx;
    std::optional<iso15118::d2::PauseContext> d2_pause_ctx;
    std::unique_ptr<MockConnection> connection = std::make_unique<MockConnection>();
    MockConnection* conn = connection.get();

    SessionFixture() {
        callbacks.signal = [](auto) {};
    }

    template <typename... Options>
    std::unique_ptr<iso15118::Session> make_session(iso15118::session::SessionConfig config, Options... options) {
        return std::make_unique<iso15118::Session>(std::move(connection), std::move(config), callbacks, pause_ctx,
                                                   d2_pause_ctx, options...);
    }
};

template <typename Request>
void queue_request(MockConnection& conn, const Request& req,
                   iso15118::v2gtp::PayloadType payload = iso15118::v2gtp::PayloadType::Part20Main) {
    std::array<uint8_t, 256> buffer{};
    const auto size = serialize(req, iso15118::io::StreamOutputView{buffer.data(), buffer.size()});
    conn.written.clear();
    conn.queue_v2gtp_packet(payload, buffer.data(), size);
    conn.fire(iso15118::io::ConnectionEvent::NEW_DATA);
}

void queue_sap(MockConnection& conn, iso15118::ProtocolId protocol) {
    iso15118::message_20::SupportedAppProtocolRequest sap;
    const auto protocol_namespace = protocol == iso15118::ProtocolId::ISO15118_20
                                        ? iso15118::ISO20_AC_PROTOCOL_NAMESPACE
                                    : protocol == iso15118::ProtocolId::ISO15118_2 ? iso15118::ISO2_NAMESPACE
                                                                                   : iso15118::DIN70121_NAMESPACE;
    sap.app_protocol.push_back({protocol_namespace, protocol == iso15118::ProtocolId::ISO15118_20 ? 1u : 2u, 0, 1, 1});
    queue_request(conn, sap, iso15118::v2gtp::PayloadType::SAP);
}

void queue_setup(MockConnection& conn, iso15118::ProtocolId protocol) {
    if (protocol == iso15118::ProtocolId::ISO15118_2) {
        queue_request(conn, iso15118::message_2::SessionSetupRequest{}, iso15118::v2gtp::PayloadType::SAP);
    } else if (protocol == iso15118::ProtocolId::DIN70121) {
        queue_request(conn, iso15118::message_din::SessionSetupRequest{}, iso15118::v2gtp::PayloadType::SAP);
    } else {
        queue_request(conn, iso15118::message_20::SessionSetupRequest{});
    }
}

template <typename Response>
Response response_from_wire(const MockConnection& conn,
                            iso15118::v2gtp::PayloadType payload_type = iso15118::v2gtp::PayloadType::Part20Main) {
    const auto header_size = iso15118::io::SdpPacket::V2GTP_HEADER_SIZE;
    REQUIRE(conn.written.size() > header_size);
    const auto response = iso15118::message_20::decode<Response>(
        payload_type,
        iso15118::io::StreamInputView{conn.written.data() + header_size, conn.written.size() - header_size});
    REQUIRE(response.has_value());
    return *response;
}

dt::SessionId start_session(iso15118::Session& session, MockConnection& conn) {
    conn.fire(iso15118::io::ConnectionEvent::ACCEPTED);
    iso15118::message_20::SessionSetupRequest setup{};
    setup.evccid = "EVCC";
    queue_request(conn, setup);
    session.poll();
    const auto session_id = response_from_wire<iso15118::message_20::SessionSetupResponse>(conn).header.session_id;
    now += 100ms;
    queue_request(conn, iso15118::message_20::AuthorizationSetupRequest{{session_id, 0}});
    session.poll();
    REQUIRE(response_from_wire<iso15118::message_20::AuthorizationSetupResponse>(conn).response_code ==
            dt::ResponseCode::OK);
    return session_id;
}

void queue_authorization(MockConnection& conn, const dt::SessionId& session_id) {
    iso15118::message_20::AuthorizationRequest req{};
    req.header = {session_id, 0};
    req.selected_authorization_service = dt::Authorization::EIM;
    req.authorization_mode = dt::EIM_ASReqAuthorizationMode{};
    queue_request(conn, req);
}

struct Iso2Messages {
    static constexpr auto protocol = iso15118::ProtocolId::ISO15118_2;
    using Document = iso2_exiDocument;
    static constexpr auto decode = decode_iso2_exiDocument;
    using SetupRequest = iso15118::message_2::SessionSetupRequest;
    using SetupResponse = iso15118::message_2::SessionSetupResponse;
    using DiscoveryRequest = iso15118::message_2::ServiceDiscoveryRequest;
    using DiscoveryResponse = iso15118::message_2::ServiceDiscoveryResponse;
    using SelectionRequest = iso15118::message_2::PaymentServiceSelectionRequest;
    using SelectionResponse = iso15118::message_2::PaymentServiceSelectionResponse;
    using AuthRequest = iso15118::message_2::AuthorizationRequest;
    using AuthResponse = iso15118::message_2::AuthorizationResponse;
    using ParametersRequest = iso15118::message_2::ChargeParameterDiscoveryRequest;
    using ParametersResponse = iso15118::message_2::ChargeParameterDiscoveryResponse;
    using StopRequest = iso15118::message_2::SessionStopRequest;
    using StopResponse = iso15118::message_2::SessionStopResponse;
};

struct DinMessages {
    static constexpr auto protocol = iso15118::ProtocolId::DIN70121;
    using Document = din_exiDocument;
    static constexpr auto decode = decode_din_exiDocument;
    using SetupRequest = iso15118::message_din::SessionSetupRequest;
    using SetupResponse = iso15118::message_din::SessionSetupResponse;
    using DiscoveryRequest = iso15118::message_din::ServiceDiscoveryRequest;
    using DiscoveryResponse = iso15118::message_din::ServiceDiscoveryResponse;
    using SelectionRequest = iso15118::message_din::ServicePaymentSelectionRequest;
    using SelectionResponse = iso15118::message_din::ServicePaymentSelectionResponse;
    using AuthRequest = iso15118::message_din::ContractAuthenticationRequest;
    using AuthResponse = iso15118::message_din::ContractAuthenticationResponse;
    using ParametersRequest = iso15118::message_din::ChargeParameterDiscoveryRequest;
    using ParametersResponse = iso15118::message_din::ChargeParameterDiscoveryResponse;
    using StopRequest = iso15118::message_din::SessionStopRequest;
    using StopResponse = iso15118::message_din::SessionStopResponse;
};

template <typename Messages> struct Pre20Session : SessionFixture {
    std::unique_ptr<iso15118::Session> session;
    iso15118::message_2::datatypes::SessionId session_id{};
    std::vector<iso15118::session::feedback::Signal> signals;
    std::vector<iso15118::session::feedback::SessionStopAction> stop_actions;
    bool transport_closed_on_dlink{false};
    const bool same_type_only;
    const bool fake_dc;
    int dc_max_limit_callbacks{0};
    int ac_limit_callbacks{0};
    int ev_charge_parameter_callbacks{0};
    std::optional<iso15118::session::feedback::EvChargeParameters> charge_parameters;
    int dc_ev_status_callbacks{0};
    std::optional<int8_t> reported_soc;

    explicit Pre20Session(bool enabled, bool fake_dc_ = false,
                          iso15118::d20::NoEnergyPauseMode fake_dc_pause = iso15118::d20::NoEnergyPauseMode::None,
                          std::vector<iso15118::shared_datatypes::EnergyTransferMode> pre20_modes = {}) :
        same_type_only(enabled), fake_dc(fake_dc_) {
        callbacks.signal = [this](auto signal) {
            signals.push_back(signal);
            using Signal = iso15118::session::feedback::Signal;
            if (signal == Signal::DLINK_TERMINATE or signal == Signal::DLINK_PAUSE or signal == Signal::DLINK_ERROR) {
                transport_closed_on_dlink = conn->closed;
            }
        };
        callbacks.session_stop_res_sent = [this](auto action) { stop_actions.push_back(action); };
        callbacks.dc_max_limits = [this](const auto&) { ++dc_max_limit_callbacks; };
        callbacks.ac_limits = [this](const auto&) { ++ac_limit_callbacks; };
        callbacks.ev_charge_parameters = [this](const auto& parameters) {
            ++ev_charge_parameter_callbacks;
            charge_parameters = parameters;
        };
        callbacks.dc_ev_status = [this](const auto& status) {
            ++dc_ev_status_callbacks;
            reported_soc = status.ress_soc;
        };
        auto config = make_eim_session_config();
        config.evse_id = "DE*EVR*E00000*1";
        config.evse_id_din = "49A00001";
        config.supported_energy_transfer_services = {(Messages::protocol == iso15118::ProtocolId::ISO15118_2 or fake_dc)
                                                         ? dt::ServiceCategory::AC
                                                         : dt::ServiceCategory::DC};
        config.selecting_sap_based_on_energy_service = fake_dc;
        config.ac_limits.charge_power.max = dt::from_float(11000);
        config.dc_limits.voltage.max = dt::from_float(500);
        config.dc_limits.charge_limits.current.max = dt::from_float(200);
        config.dc_limits.charge_limits.power.max = dt::from_float(50000);
        config.supported_protocols = {Messages::protocol};
        config.fake_dc_enabled = fake_dc;
        config.no_energy_pause = fake_dc_pause;
        if constexpr (Messages::protocol == iso15118::ProtocolId::ISO15118_2) {
            if (fake_dc and pre20_modes.empty()) {
                pre20_modes = {iso15118::shared_datatypes::EnergyTransferMode::DC_core,
                               iso15118::shared_datatypes::EnergyTransferMode::DC_extended};
            }
        } else if constexpr (Messages::protocol == iso15118::ProtocolId::DIN70121) {
            if (fake_dc and pre20_modes.empty()) {
                pre20_modes = {iso15118::shared_datatypes::EnergyTransferMode::DC_core};
            }
        }
        config.pre20_energy_transfer_modes = std::move(pre20_modes);
        session = make_session(config, false, enabled);
        conn->fire(iso15118::io::ConnectionEvent::ACCEPTED);
        queue_sap(*conn, Messages::protocol);
        poll_response();
        const auto sap_response = response_from_wire<iso15118::message_20::SupportedAppProtocolResponse>(
            *conn, iso15118::v2gtp::PayloadType::SAP);
        REQUIRE(sap_response.response_code ==
                iso15118::message_20::SupportedAppProtocolResponse::ResponseCode::OK_SuccessfulNegotiation);
        queue(typename Messages::SetupRequest{});
        poll_response();
        session_id = response<typename Messages::SetupResponse>().header.session_id;
    }

    template <typename Request> void queue(const Request& req) {
        queue_request(*conn, req, iso15118::v2gtp::PayloadType::SAP);
    }

    template <typename Response> Response response() {
        const auto header_size = iso15118::io::SdpPacket::V2GTP_HEADER_SIZE;
        REQUIRE(conn->written.size() > header_size);
        exi_bitstream_t stream;
        exi_bitstream_init(&stream, conn->written.data() + header_size, conn->written.size() - header_size, 0, nullptr);
        typename Messages::Document doc{};
        REQUIRE(Messages::decode(&stream, &doc) == 0);
        Response result{};
        convert(doc.V2G_Message.Header, result.header);
        const auto& body = doc.V2G_Message.Body;
        if constexpr (std::is_same_v<Response, typename Messages::SetupResponse>) {
            REQUIRE(body.SessionSetupRes_isUsed);
            convert(body.SessionSetupRes, result);
        } else if constexpr (std::is_same_v<Response, typename Messages::DiscoveryResponse>) {
            REQUIRE(body.ServiceDiscoveryRes_isUsed);
            convert(body.ServiceDiscoveryRes, result);
        } else if constexpr (std::is_same_v<Response, typename Messages::ParametersResponse>) {
            REQUIRE(body.ChargeParameterDiscoveryRes_isUsed);
            convert(body.ChargeParameterDiscoveryRes, result);
        } else if constexpr (std::is_same_v<Response, iso15118::message_2::PowerDeliveryResponse>) {
            REQUIRE(body.PowerDeliveryRes_isUsed);
            convert(body.PowerDeliveryRes, result);
        } else if constexpr (std::is_same_v<Response, typename Messages::StopResponse>) {
            REQUIRE(body.SessionStopRes_isUsed);
            convert(body.SessionStopRes, result);
        } else if constexpr (std::is_same_v<Response, typename Messages::SelectionResponse>) {
            if constexpr (Messages::protocol == iso15118::ProtocolId::ISO15118_2) {
                REQUIRE(body.PaymentServiceSelectionRes_isUsed);
                convert(body.PaymentServiceSelectionRes, result);
            } else {
                REQUIRE(body.ServicePaymentSelectionRes_isUsed);
                convert(body.ServicePaymentSelectionRes, result);
            }
        } else if constexpr (std::is_same_v<Response, typename Messages::AuthResponse>) {
            if constexpr (Messages::protocol == iso15118::ProtocolId::ISO15118_2) {
                REQUIRE(body.AuthorizationRes_isUsed);
                convert(body.AuthorizationRes, result);
            } else {
                REQUIRE(body.ContractAuthenticationRes_isUsed);
                convert(body.ContractAuthenticationRes, result);
            }
        }
        return result;
    }

    void poll_response() {
        session->poll();
        if (not same_type_only) {
            REQUIRE(conn->written.empty());
            now += 100ms;
            session->poll();
        }
    }

    void finish_session_after_shutdown() {
        now += 2500ms;
        session->poll();
        now += 500ms;
        session->poll();
    }

    void start_authorization() {
        typename Messages::DiscoveryRequest discovery{};
        discovery.header.session_id = session_id;
        queue(discovery);
        poll_response();
        REQUIRE(response<typename Messages::DiscoveryResponse>().response_code ==
                decltype(typename Messages::DiscoveryResponse{}.response_code)::OK);
        typename Messages::SelectionRequest selection{};
        selection.header.session_id = session_id;
        selection.selected_payment_option = decltype(selection.selected_payment_option)::ExternalPayment;
        selection.selected_service_list.push_back({1, std::nullopt});
        queue(selection);
        poll_response();
        REQUIRE(response<typename Messages::SelectionResponse>().response_code ==
                decltype(typename Messages::SelectionResponse{}.response_code)::OK);
        queue_auth();
        poll_response();
        REQUIRE(response<typename Messages::AuthResponse>().response_code ==
                decltype(typename Messages::AuthResponse{}.response_code)::OK);
        if (fake_dc) {
            now += 100ms;
            session->push_control_event(iso15118::d20::AuthorizationResponse{true});
            queue_auth();
            poll_response();
            REQUIRE(response<typename Messages::AuthResponse>().evse_processing ==
                    decltype(typename Messages::AuthResponse{}.evse_processing)::Finished);
        }
    }

    void queue_parameters(bool use_core_for_fake_dc = true) {
        typename Messages::ParametersRequest req{};
        req.header.session_id = session_id;
        if constexpr (Messages::protocol == iso15118::ProtocolId::ISO15118_2) {
            namespace mdt = iso15118::message_2::datatypes;
            if (fake_dc) {
                req.requested_energy_transfer_mode =
                    use_core_for_fake_dc ? mdt::EnergyTransferMode::DC_core : mdt::EnergyTransferMode::DC_extended;
                auto& params = req.dc_ev_charge_parameter.emplace();
                params.dc_ev_status.ev_ress_soc = 42;
                params.ev_maximum_current_limit = mdt::to_physical_value(200, mdt::Unit::A);
                params.ev_maximum_voltage_limit = mdt::to_physical_value(400, mdt::Unit::V);
                params.ev_energy_capacity = mdt::to_physical_value(50000, mdt::Unit::Wh);
                params.ev_energy_request = mdt::to_physical_value(20000, mdt::Unit::Wh);
                params.full_soc = 90;
                params.bulk_soc = 80;
            } else {
                req.requested_energy_transfer_mode = mdt::EnergyTransferMode::AC_three_phase_core;
                auto& params = req.ac_ev_charge_parameter.emplace();
                params.ev_max_voltage = mdt::to_physical_value(230, mdt::Unit::V);
                params.ev_max_current = mdt::to_physical_value(32, mdt::Unit::A);
                params.ev_min_current = mdt::to_physical_value(6, mdt::Unit::A);
            }
        } else {
            req.ev_requested_energy_transfer_type =
                fake_dc && use_core_for_fake_dc ? iso15118::message_din::datatypes::EnergyTransferMode::DC_core
                                                : iso15118::message_din::datatypes::EnergyTransferMode::DC_extended;
            auto& params = req.dc_ev_charge_parameter.emplace();
            params.dc_ev_status.ev_ress_soc = 42;
            params.ev_maximum_current_limit = 200;
            params.ev_maximum_voltage_limit = 400;
            params.ev_energy_capacity = 50000;
            params.ev_energy_request = 20000;
            params.full_soc = 90;
            params.bulk_soc = 80;
        }
        queue(req);
    }

    void queue_invalid_fake_dc_parameters() {
        static_assert(Messages::protocol == iso15118::ProtocolId::ISO15118_2);
        namespace mdt = iso15118::message_2::datatypes;
        iso15118::message_2::ChargeParameterDiscoveryRequest req{};
        req.header.session_id = session_id;
        req.requested_energy_transfer_mode = mdt::EnergyTransferMode::DC_core;
        auto& params = req.dc_ev_charge_parameter.emplace();
        params.dc_ev_status.ev_ress_soc = 42;
        params.ev_maximum_current_limit = mdt::to_physical_value(0, mdt::Unit::A);
        params.ev_maximum_voltage_limit = mdt::to_physical_value(400, mdt::Unit::V);
        queue(req);
    }

    void queue_invalid_fake_dc_ac_parameters() {
        static_assert(Messages::protocol == iso15118::ProtocolId::ISO15118_2);
        namespace mdt = iso15118::message_2::datatypes;
        iso15118::message_2::ChargeParameterDiscoveryRequest req{};
        req.header.session_id = session_id;
        req.requested_energy_transfer_mode = mdt::EnergyTransferMode::AC_three_phase_core;
        queue(req);
    }

    void queue_invalid_fake_dc_din_parameters() {
        static_assert(Messages::protocol == iso15118::ProtocolId::DIN70121);
        namespace ddt = iso15118::message_din::datatypes;
        iso15118::message_din::ChargeParameterDiscoveryRequest req{};
        req.header.session_id = session_id;
        req.ev_requested_energy_transfer_type = ddt::EnergyTransferMode::DC_core;
        auto& params = req.dc_ev_charge_parameter.emplace();
        params.dc_ev_status.ev_ress_soc = 42;
        params.ev_maximum_current_limit = -1;
        params.ev_maximum_voltage_limit = 400;
        queue(req);
    }

    void queue_fake_dc_mode(iso15118::message_2::datatypes::EnergyTransferMode mode) {
        static_assert(Messages::protocol == iso15118::ProtocolId::ISO15118_2);
        namespace mdt = iso15118::message_2::datatypes;
        iso15118::message_2::ChargeParameterDiscoveryRequest req{};
        req.header.session_id = session_id;
        req.requested_energy_transfer_mode = mode;
        auto& params = req.dc_ev_charge_parameter.emplace();
        params.dc_ev_status.ev_ress_soc = 42;
        params.ev_maximum_current_limit = mdt::to_physical_value(200, mdt::Unit::A);
        params.ev_maximum_voltage_limit = mdt::to_physical_value(400, mdt::Unit::V);
        queue(req);
    }

    void queue_ac_parameters() {
        if constexpr (Messages::protocol == iso15118::ProtocolId::ISO15118_2) {
            namespace mdt = iso15118::message_2::datatypes;
            iso15118::message_2::ChargeParameterDiscoveryRequest req{};
            req.header.session_id = session_id;
            req.requested_energy_transfer_mode = mdt::EnergyTransferMode::AC_three_phase_core;
            auto& params = req.ac_ev_charge_parameter.emplace();
            params.ev_max_voltage = mdt::to_physical_value(230, mdt::Unit::V);
            params.ev_max_current = mdt::to_physical_value(32, mdt::Unit::A);
            params.ev_min_current = mdt::to_physical_value(6, mdt::Unit::A);
            queue(req);
        }
    }

    void queue_auth() {
        typename Messages::AuthRequest auth{};
        auth.header.session_id = session_id;
        queue(auth);
    }
};
} // namespace

TEST_CASE_METHOD(SessionFixture, "ISO 15118-20 opt-in paces only consecutive responses of the same type") {
    auto session = make_session(make_eim_session_config(), true, true);
    const auto session_id = start_session(*session, *conn);

    now += 10ms;
    queue_authorization(*conn, session_id);
    session->poll();
    REQUIRE(response_from_wire<iso15118::message_20::AuthorizationResponse>(*conn).evse_processing ==
            dt::Processing::Ongoing);
    const auto sent = now;

    now += 10ms;
    queue_authorization(*conn, session_id);
    REQUIRE(session->poll() == sent + 100ms);
    REQUIRE(conn->written.empty());
    SECTION("a session with a held response can be closed") {
        session->close();
        REQUIRE(session->is_finished());
        REQUIRE(conn->closed);
        return;
    }
    SECTION("a changed response type releases the held deadline") {
        session->push_control_event(iso15118::d20::AuthorizationResponse{true});
        now += 10ms;
        queue_authorization(*conn, session_id);
        session->poll();
        REQUIRE(conn->written.empty());
        iso15118::message_20::ServiceDiscoveryRequest discovery{};
        discovery.header = {session_id, 0};
        queue_request(*conn, discovery);
        session->poll();
        const auto response = response_from_wire<iso15118::message_20::ServiceDiscoveryResponse>(*conn);
        REQUIRE(response.response_code == dt::ResponseCode::OK);
    }
    SECTION("a terminal response releases the held deadline") {
        now += 10ms;
        iso15118::message_20::SessionStopRequest stop{};
        stop.header = {session_id, 0};
        stop.charging_session = dt::ChargingSession::Terminate;
        queue_request(*conn, stop);
        session->poll();
        const auto response = response_from_wire<iso15118::message_20::SessionStopResponse>(*conn);
        REQUIRE(response.response_code == dt::ResponseCode::OK);
    }
    SECTION("the response is sent at its original deadline") {
        now = sent + 99ms;
        REQUIRE(session->poll() == sent + 100ms);
        REQUIRE(conn->written.empty());
        now = sent + 100ms;
        session->poll();
        REQUIRE(response_from_wire<iso15118::message_20::AuthorizationResponse>(*conn).evse_processing ==
                dt::Processing::Ongoing);
    }
}

TEST_CASE_METHOD(SessionFixture, "ISO 15118-20 defaults to pacing different response types") {
    REQUIRE_FALSE(iso15118::TbdConfig{}.throttle_same_type_only);
    auto session = make_session(make_eim_session_config(), true);
    const auto session_id = start_session(*session, *conn);
    const auto sent = now;

    now += 10ms;
    queue_authorization(*conn, session_id);
    REQUIRE(session->poll() == sent + 100ms);
    REQUIRE(conn->written.empty());
    now = sent + 99ms;
    REQUIRE(session->poll() == sent + 100ms);
    REQUIRE(conn->written.empty());
    now = sent + 100ms;
    session->poll();
    REQUIRE(response_from_wire<iso15118::message_20::AuthorizationResponse>(*conn).evse_processing ==
            dt::Processing::Ongoing);
}

TEST_CASE_METHOD(SessionFixture, "ISO 15118-20 terminal responses bypass pacing only with the opt-in") {
    const bool same_type_only = GENERATE(false, true);
    CAPTURE(same_type_only);
    auto session = make_session(make_eim_session_config(), true, same_type_only);
    const auto session_id = start_session(*session, *conn);
    now += 100ms;
    queue_authorization(*conn, session_id);
    session->poll();
    REQUIRE(response_from_wire<iso15118::message_20::AuthorizationResponse>(*conn).evse_processing ==
            dt::Processing::Ongoing);
    auto sent = now;

    SECTION("an ongoing authorization times out just after its last response") {
        now += std::chrono::milliseconds(iso15118::d20::TIMEOUT_ONGOING) - 50ms;
        queue_authorization(*conn, session_id);
        session->poll();
        REQUIRE(response_from_wire<iso15118::message_20::AuthorizationResponse>(*conn).evse_processing ==
                dt::Processing::Ongoing);
        sent = now;

        now += 10ms;
        queue_authorization(*conn, session_id);
        session->poll();
        REQUIRE(conn->written.empty());
        now += 40ms;
        queue_authorization(*conn, session_id);
        session->poll();
        if (not same_type_only) {
            REQUIRE(conn->written.empty());
            now = sent + 100ms;
            session->poll();
        }
        REQUIRE(response_from_wire<iso15118::message_20::AuthorizationResponse>(*conn).response_code ==
                dt::ResponseCode::WARNING_EIMAuthorizationFailure);
        REQUIRE(response_from_wire<iso15118::message_20::AuthorizationResponse>(*conn).evse_processing ==
                dt::Processing::Finished);
    }

    SECTION("the EV terminates while waiting for authorization") {
        now += 10ms;
        iso15118::message_20::SessionStopRequest stop{};
        stop.header = {session_id, 0};
        stop.charging_session = dt::ChargingSession::Terminate;
        queue_request(*conn, stop);
        session->poll();
        if (not same_type_only) {
            REQUIRE(conn->written.empty());
            now = sent + 100ms;
            session->poll();
        }
        REQUIRE(response_from_wire<iso15118::message_20::SessionStopResponse>(*conn).response_code ==
                dt::ResponseCode::OK);
    }
}

TEST_CASE_METHOD(SessionFixture, "SAP and pre-20 default to request pacing") {
    const bool same_type_only = false;
    const auto protocol =
        GENERATE(iso15118::ProtocolId::ISO15118_20, iso15118::ProtocolId::ISO15118_2, iso15118::ProtocolId::DIN70121);
    CAPTURE(same_type_only, protocol);
    auto config = make_eim_session_config();
    config.supported_protocols = {protocol};
    auto session = make_session(config, false);
    conn->fire(iso15118::io::ConnectionEvent::ACCEPTED);

    queue_sap(*conn, protocol);
    const auto received = now;
    REQUIRE(session->poll() == received + 100ms);
    REQUIRE(conn->written.empty());
    now = received + 99ms;
    session->poll();
    REQUIRE(conn->written.empty());
    now = received + 100ms;
    session->poll();
    REQUIRE(
        response_from_wire<iso15118::message_20::SupportedAppProtocolResponse>(*conn, iso15118::v2gtp::PayloadType::SAP)
            .response_code ==
        iso15118::message_20::SupportedAppProtocolResponse::ResponseCode::OK_SuccessfulNegotiation);

    // Let the last response's gap expire: pre-20 must still wait after the next request.
    now += 200ms;
    if (protocol == iso15118::ProtocolId::ISO15118_20) {
        return;
    }
    queue_setup(*conn, protocol);
    const auto setup_received = now;
    REQUIRE(session->poll() == setup_received + 100ms);
    REQUIRE(conn->written.empty());
    now = setup_received + 99ms;
    session->poll();
    REQUIRE(conn->written.empty());
    now = setup_received + 100ms;
    session->poll();
    REQUIRE_FALSE(conn->written.empty());
}

TEST_CASE_METHOD(SessionFixture, "Opt-in sends SAP and protocol handover responses immediately") {
    const bool same_type_only = true;
    const auto protocol =
        GENERATE(iso15118::ProtocolId::ISO15118_20, iso15118::ProtocolId::ISO15118_2, iso15118::ProtocolId::DIN70121);
    CAPTURE(same_type_only, protocol);
    auto config = make_eim_session_config();
    config.supported_protocols = {protocol};
    auto session = make_session(config, false, same_type_only);
    conn->fire(iso15118::io::ConnectionEvent::ACCEPTED);

    queue_sap(*conn, protocol);
    session->poll();
    const auto sap_response = response_from_wire<iso15118::message_20::SupportedAppProtocolResponse>(
        *conn, iso15118::v2gtp::PayloadType::SAP);
    REQUIRE(sap_response.response_code ==
            iso15118::message_20::SupportedAppProtocolResponse::ResponseCode::OK_SuccessfulNegotiation);

    now += 10ms;
    queue_setup(*conn, protocol);
    session->poll();
    REQUIRE_FALSE(conn->written.empty());
}

TEMPLATE_TEST_CASE("Pre-20 opt-in repeats wait from the last wire response", "", Iso2Messages, DinMessages) {
    Pre20Session<TestType> fixture{true};
    fixture.start_authorization();
    const auto sent = now;
    now += 10ms;
    fixture.queue_auth();
    REQUIRE(fixture.session->poll() == sent + 100ms);
    REQUIRE(fixture.conn->written.empty());
    now = sent + 99ms;
    REQUIRE(fixture.session->poll() == sent + 100ms);
    REQUIRE(fixture.conn->written.empty());
    now = sent + 100ms;
    fixture.session->poll();
    const auto response = fixture.template response<typename TestType::AuthResponse>();
    REQUIRE(response.response_code == decltype(response.response_code)::OK);
}

TEMPLATE_TEST_CASE("Pre-20 terminal responses release a held deadline only with the opt-in", "", Iso2Messages,
                   DinMessages) {
    const bool enabled = GENERATE(false, true);
    Pre20Session<TestType> fixture{enabled};
    fixture.start_authorization();
    now += 10ms;
    fixture.queue_auth();
    fixture.session->poll();
    REQUIRE(fixture.conn->written.empty());
    const auto due = now + 100ms;
    now += 10ms;
    fixture.session->push_control_event(iso15118::d20::AuthorizationResponse{false});
    fixture.queue_auth();
    fixture.session->poll();
    if (not enabled) {
        REQUIRE(fixture.conn->written.empty());
        now = due;
        fixture.session->poll();
    }
    const auto response = fixture.template response<typename TestType::AuthResponse>();
    REQUIRE(response.response_code == decltype(response.response_code)::FAILED);
    REQUIRE(fixture.stop_actions == std::vector{iso15118::session::feedback::SessionStopAction::FailedTermination});
    REQUIRE(fixture.conn->closed);
    now += 300ms;
    fixture.session->poll();
    REQUIRE(fixture.session->is_finished());
}

TEST_CASE_METHOD(SessionFixture, "Failed SAP responses bypass pacing only with the opt-in") {
    const bool enabled = GENERATE(false, true);
    auto session = make_session(make_eim_session_config(), false, enabled);
    conn->fire(iso15118::io::ConnectionEvent::ACCEPTED);
    iso15118::message_20::SupportedAppProtocolRequest sap;
    sap.app_protocol.push_back({"unsupported", 1, 0, 1, 1});
    queue_request(*conn, sap, iso15118::v2gtp::PayloadType::SAP);
    session->poll();
    if (not enabled) {
        REQUIRE(conn->written.empty());
        now += 100ms;
        session->poll();
    }
    const auto response = response_from_wire<iso15118::message_20::SupportedAppProtocolResponse>(
        *conn, iso15118::v2gtp::PayloadType::SAP);
    REQUIRE(response.response_code ==
            iso15118::message_20::SupportedAppProtocolResponse::ResponseCode::Failed_NoNegotiation);
    REQUIRE(conn->closed);
    REQUIRE(session->is_finished());
}

TEMPLATE_TEST_CASE("Fake DC CPD reports SoC and requests shutdown without provisioning power", "", Iso2Messages,
                   DinMessages) {
    namespace mdt = iso15118::message_2::datatypes;
    namespace ddt = iso15118::message_din::datatypes;
    Pre20Session<TestType> fixture{true, true};
    fixture.start_authorization();

    fixture.queue_parameters();
    fixture.poll_response();
    const auto response = fixture.template response<typename TestType::ParametersResponse>();
    REQUIRE(response.response_code == decltype(response.response_code)::OK);
    REQUIRE(response.evse_processing == decltype(response.evse_processing)::Ongoing);
    REQUIRE_FALSE(response.sa_schedule_list.has_value());
    if constexpr (TestType::protocol == iso15118::ProtocolId::ISO15118_2) {
        REQUIRE(response.dc_evse_charge_parameter.has_value());
        REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.notification == mdt::EVSENotification::StopCharging);
        REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.notification_max_delay == 0);
        REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.status_code == mdt::DC_EVSEStatusCode::EVSE_Shutdown);
    } else {
        REQUIRE(response.dc_evse_charge_parameter.has_value());
        REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.evse_notification ==
                ddt::EvseNotification::StopCharging);
        REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.notification_max_delay == 0);
        REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.evse_status_code ==
                ddt::DcEvseStatusCode::EVSE_Shutdown);
    }
    REQUIRE(fixture.reported_soc == 42);
    REQUIRE(fixture.dc_ev_status_callbacks == 1);
    REQUIRE(fixture.dc_max_limit_callbacks == 0);
    REQUIRE(fixture.ac_limit_callbacks == 0);
    REQUIRE(fixture.ev_charge_parameter_callbacks == 1);
    REQUIRE(fixture.charge_parameters->fake_dc);
    REQUIRE(fixture.charge_parameters->dc.has_value());
    REQUIRE(fixture.charge_parameters->dc->max_current == 200);
    REQUIRE(fixture.charge_parameters->dc->max_voltage == 400);
    REQUIRE(fixture.charge_parameters->dc->energy_capacity == 50000);
    REQUIRE(fixture.charge_parameters->dc->energy_request == 20000);
    REQUIRE(fixture.charge_parameters->dc->ress_soc == 42);
    REQUIRE(fixture.charge_parameters->dc->full_soc == 90);
    REQUIRE(fixture.charge_parameters->dc->bulk_soc == 80);
    REQUIRE(std::find(fixture.signals.begin(), fixture.signals.end(),
                      iso15118::session::feedback::Signal::START_CABLE_CHECK) == fixture.signals.end());
    REQUIRE(std::find(fixture.signals.begin(), fixture.signals.end(),
                      iso15118::session::feedback::Signal::PRE_CHARGE_STARTED) == fixture.signals.end());
    REQUIRE_FALSE(fixture.session->is_finished());

    fixture.queue_parameters();
    fixture.poll_response();
    const auto repeated = fixture.template response<typename TestType::ParametersResponse>();
    REQUIRE(repeated.response_code == decltype(repeated.response_code)::FAILED);
    REQUIRE_FALSE(repeated.sa_schedule_list.has_value());
    if constexpr (TestType::protocol == iso15118::ProtocolId::ISO15118_2) {
        REQUIRE(repeated.dc_evse_charge_parameter->dc_evse_status.notification == mdt::EVSENotification::StopCharging);
        REQUIRE(repeated.dc_evse_charge_parameter->dc_evse_status.notification_max_delay == 0);
        REQUIRE(repeated.dc_evse_charge_parameter->dc_evse_status.status_code == mdt::DC_EVSEStatusCode::EVSE_Shutdown);
    } else {
        REQUIRE(repeated.dc_evse_charge_parameter->dc_evse_status.evse_notification ==
                ddt::EvseNotification::StopCharging);
        REQUIRE(repeated.dc_evse_charge_parameter->dc_evse_status.notification_max_delay == 0);
        REQUIRE(repeated.dc_evse_charge_parameter->dc_evse_status.evse_status_code ==
                ddt::DcEvseStatusCode::EVSE_Shutdown);
    }
    REQUIRE(fixture.dc_ev_status_callbacks == 1);
    REQUIRE(fixture.dc_max_limit_callbacks == 0);
    REQUIRE(fixture.ev_charge_parameter_callbacks == 1);
    fixture.finish_session_after_shutdown();
    REQUIRE(fixture.session->is_finished());
}

TEMPLATE_TEST_CASE("Fake DC CPD accepts SessionStop after the shutdown request", "", Iso2Messages, DinMessages) {
    Pre20Session<TestType> fixture{true, true};
    fixture.start_authorization();
    fixture.queue_parameters();
    fixture.poll_response();
    if constexpr (TestType::protocol == iso15118::ProtocolId::ISO15118_2) {
        namespace mdt = iso15118::message_2::datatypes;
        REQUIRE(fixture.template response<iso15118::message_2::ChargeParameterDiscoveryResponse>().evse_processing ==
                mdt::EVSEProcessing::Ongoing);
        iso15118::message_2::SessionStopRequest stop{};
        stop.header.session_id = fixture.session_id;
        stop.charging_session = mdt::ChargingSession::Terminate;
        fixture.queue(stop);
        fixture.poll_response();
        REQUIRE(fixture.template response<iso15118::message_2::SessionStopResponse>().response_code ==
                mdt::ResponseCode::OK);
    } else {
        iso15118::message_din::SessionStopRequest stop{};
        stop.header.session_id = fixture.session_id;
        fixture.queue(stop);
        fixture.poll_response();
        REQUIRE(fixture.template response<iso15118::message_din::SessionStopResponse>().response_code ==
                iso15118::message_din::datatypes::ResponseCode::OK);
    }
    REQUIRE(fixture.stop_actions == std::vector{iso15118::session::feedback::SessionStopAction::Terminate});
}

TEMPLATE_TEST_CASE("Fake DC takes precedence over a before-cable-check pause", "", Iso2Messages, DinMessages) {
    Pre20Session<TestType> fixture{true, true, iso15118::d20::NoEnergyPauseMode::BeforeCableCheck};
    fixture.start_authorization();
    fixture.queue_parameters();
    fixture.poll_response();

    const auto response = fixture.template response<typename TestType::ParametersResponse>();
    REQUIRE(response.response_code == decltype(response.response_code)::OK);
    REQUIRE(response.evse_processing == decltype(response.evse_processing)::Ongoing);
    REQUIRE_FALSE(response.sa_schedule_list.has_value());
    REQUIRE(std::find(fixture.signals.begin(), fixture.signals.end(),
                      iso15118::session::feedback::Signal::START_CABLE_CHECK) == fixture.signals.end());
    REQUIRE(std::find(fixture.signals.begin(), fixture.signals.end(),
                      iso15118::session::feedback::Signal::PRE_CHARGE_STARTED) == fixture.signals.end());
    REQUIRE_FALSE(fixture.session->is_finished());
}

TEMPLATE_TEST_CASE("Fake DC accepts an offered DC_extended mode", "", Iso2Messages, DinMessages) {
    Pre20Session<TestType> fixture{true,
                                   true,
                                   iso15118::d20::NoEnergyPauseMode::None,
                                   {iso15118::shared_datatypes::EnergyTransferMode::DC_extended}};
    fixture.start_authorization();
    fixture.queue_parameters(false);
    fixture.poll_response();
    REQUIRE(fixture.template response<typename TestType::ParametersResponse>().response_code ==
            decltype(typename TestType::ParametersResponse{}.response_code)::OK);
}

TEST_CASE("ISO 15118-2 Fake DC terminates a CPD that switches to AC") {
    namespace mdt = iso15118::message_2::datatypes;
    Pre20Session<Iso2Messages> fixture{true, true};
    fixture.start_authorization();
    fixture.queue_parameters();
    fixture.poll_response();
    REQUIRE(fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>().response_code ==
            mdt::ResponseCode::OK);

    fixture.queue_ac_parameters();
    fixture.poll_response();
    REQUIRE(fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>().response_code ==
            mdt::ResponseCode::FAILED_WrongEnergyTransferMode);
    const auto response = fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>();
    REQUIRE(response.ac_evse_charge_parameter->ac_evse_status.notification == mdt::EVSENotification::StopCharging);
    REQUIRE(response.ac_evse_charge_parameter->ac_evse_status.notification_max_delay == 0);
    fixture.finish_session_after_shutdown();
    REQUIRE(fixture.session->is_finished());
    REQUIRE(fixture.dc_max_limit_callbacks == 0);
    REQUIRE(fixture.ev_charge_parameter_callbacks == 1);
}

TEMPLATE_TEST_CASE("Fake DC rejects invalid initial parameters without reporting charge parameters", "", Iso2Messages,
                   DinMessages) {
    Pre20Session<TestType> fixture{true, true};
    fixture.start_authorization();
    if constexpr (TestType::protocol == iso15118::ProtocolId::ISO15118_2) {
        fixture.queue_invalid_fake_dc_parameters();
    } else {
        fixture.queue_invalid_fake_dc_din_parameters();
    }
    fixture.poll_response();
    const auto response = fixture.template response<typename TestType::ParametersResponse>();
    REQUIRE(response.response_code == decltype(response.response_code)::FAILED_WrongChargeParameter);
    REQUIRE(fixture.ev_charge_parameter_callbacks == 0);
    REQUIRE(fixture.dc_max_limit_callbacks == 0);
    REQUIRE(fixture.ac_limit_callbacks == 0);
}

TEST_CASE("ISO 15118-2 Fake DC preserves the validation failure and stop notification") {
    namespace mdt = iso15118::message_2::datatypes;
    Pre20Session<Iso2Messages> fixture{true, true};
    fixture.start_authorization();
    fixture.queue_parameters();
    fixture.poll_response();
    REQUIRE(fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>().response_code ==
            mdt::ResponseCode::OK);

    fixture.queue_invalid_fake_dc_parameters();
    fixture.poll_response();
    const auto response = fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>();
    REQUIRE(response.response_code == mdt::ResponseCode::FAILED_WrongChargeParameter);
    REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.notification == mdt::EVSENotification::StopCharging);
    REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.notification_max_delay == 0);
    fixture.finish_session_after_shutdown();
    REQUIRE(fixture.session->is_finished());
}

TEST_CASE("ISO 15118-2 Fake DC accepts additional DC energy transfer modes") {
    namespace mdt = iso15118::message_2::datatypes;
    const auto mode = GENERATE(mdt::EnergyTransferMode::DC_combo_core, mdt::EnergyTransferMode::DC_unique);
    CAPTURE(mode);
    Pre20Session<Iso2Messages> fixture{true, true, iso15118::d20::NoEnergyPauseMode::None, {mode}};
    fixture.start_authorization();
    fixture.queue_fake_dc_mode(mode);
    fixture.poll_response();
    const auto response = fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>();
    REQUIRE(response.response_code == mdt::ResponseCode::OK);
    REQUIRE(response.dc_evse_charge_parameter.has_value());
    REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.notification == mdt::EVSENotification::StopCharging);
    REQUIRE(response.evse_processing == mdt::EVSEProcessing::Ongoing);
    REQUIRE(fixture.reported_soc == 42);
    REQUIRE(fixture.dc_ev_status_callbacks == 1);
    REQUIRE(std::find(fixture.signals.begin(), fixture.signals.end(),
                      iso15118::session::feedback::Signal::START_CABLE_CHECK) == fixture.signals.end());
    fixture.queue_fake_dc_mode(mode);
    fixture.poll_response();
    REQUIRE(fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>().response_code ==
            mdt::ResponseCode::FAILED);
    fixture.finish_session_after_shutdown();
    REQUIRE(fixture.session->is_finished());
}

TEST_CASE("ISO 15118-2 Fake DC rejects DC energy transfer modes that were not offered") {
    namespace mdt = iso15118::message_2::datatypes;
    const auto mode = GENERATE(mdt::EnergyTransferMode::DC_core, mdt::EnergyTransferMode::DC_extended,
                               mdt::EnergyTransferMode::DC_combo_core, mdt::EnergyTransferMode::DC_unique);
    CAPTURE(mode);
    const auto offered = mode == mdt::EnergyTransferMode::DC_core ? mdt::EnergyTransferMode::DC_extended
                                                                  : mdt::EnergyTransferMode::DC_core;
    Pre20Session<Iso2Messages> fixture{true, true, iso15118::d20::NoEnergyPauseMode::None, {offered}};
    fixture.start_authorization();
    fixture.queue_fake_dc_mode(mode);
    fixture.poll_response();
    REQUIRE(fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>().response_code ==
            mdt::ResponseCode::FAILED_WrongEnergyTransferMode);
    REQUIRE_FALSE(fixture.reported_soc.has_value());
    REQUIRE(std::find(fixture.signals.begin(), fixture.signals.end(),
                      iso15118::session::feedback::Signal::START_CABLE_CHECK) == fixture.signals.end());
    fixture.finish_session_after_shutdown();
    REQUIRE(fixture.session->is_finished());
}

TEST_CASE("ISO 15118-2 Fake DC preserves a wrong transfer mode error after shutdown starts") {
    namespace mdt = iso15118::message_2::datatypes;
    Pre20Session<Iso2Messages> fixture{true, true};
    fixture.start_authorization();
    fixture.queue_parameters();
    fixture.poll_response();
    REQUIRE(fixture.reported_soc == 42);
    fixture.queue_fake_dc_mode(mdt::EnergyTransferMode::DC_unique);
    fixture.poll_response();
    const auto response = fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>();
    REQUIRE(response.response_code == mdt::ResponseCode::FAILED_WrongEnergyTransferMode);
    REQUIRE(response.dc_evse_charge_parameter.has_value());
    REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.notification == mdt::EVSENotification::StopCharging);
    REQUIRE(fixture.dc_ev_status_callbacks == 1);
    fixture.finish_session_after_shutdown();
    REQUIRE(fixture.session->is_finished());
}

TEST_CASE("ISO 15118-2 Fake DC rejects an AC CPD before the stop is pending") {
    namespace mdt = iso15118::message_2::datatypes;
    Pre20Session<Iso2Messages> fixture{true, true};
    fixture.start_authorization();
    fixture.queue_ac_parameters();
    fixture.poll_response();

    REQUIRE(fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>().response_code ==
            mdt::ResponseCode::FAILED_WrongEnergyTransferMode);
    REQUIRE(fixture.dc_max_limit_callbacks == 0);
    REQUIRE(fixture.ev_charge_parameter_callbacks == 0);
    REQUIRE(std::find(fixture.signals.begin(), fixture.signals.end(),
                      iso15118::session::feedback::Signal::START_CABLE_CHECK) == fixture.signals.end());
    REQUIRE(std::find(fixture.signals.begin(), fixture.signals.end(),
                      iso15118::session::feedback::Signal::PRE_CHARGE_STARTED) == fixture.signals.end());
    fixture.finish_session_after_shutdown();
    REQUIRE(fixture.session->is_finished());
}

TEST_CASE("ISO 15118-2 Fake DC rejects AC even when it is offered") {
    namespace mdt = iso15118::message_2::datatypes;
    Pre20Session<Iso2Messages> fixture{
        true, true, iso15118::d20::NoEnergyPauseMode::None, {mdt::EnergyTransferMode::AC_three_phase_core}};
    fixture.start_authorization();
    fixture.queue_ac_parameters();
    fixture.poll_response();
    REQUIRE(fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>().response_code ==
            mdt::ResponseCode::FAILED_WrongEnergyTransferMode);
    REQUIRE_FALSE(fixture.reported_soc.has_value());
    fixture.finish_session_after_shutdown();
    REQUIRE(fixture.session->is_finished());
}

TEST_CASE("ISO 15118-2 Fake DC preserves StopCharging on invalid AC renegotiation") {
    namespace mdt = iso15118::message_2::datatypes;
    Pre20Session<Iso2Messages> fixture{true, true};
    fixture.start_authorization();
    fixture.queue_parameters();
    fixture.poll_response();

    fixture.queue_invalid_fake_dc_ac_parameters();
    fixture.poll_response();
    const auto response = fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>();
    REQUIRE(response.response_code == mdt::ResponseCode::FAILED_WrongEnergyTransferMode);
    REQUIRE(response.ac_evse_charge_parameter->ac_evse_status.notification == mdt::EVSENotification::StopCharging);
    REQUIRE(response.ac_evse_charge_parameter->ac_evse_status.notification_max_delay == 0);
    fixture.finish_session_after_shutdown();
    REQUIRE(fixture.session->is_finished());
}

TEST_CASE("DIN Fake DC preserves StopCharging on invalid repeated CPD") {
    namespace ddt = iso15118::message_din::datatypes;
    Pre20Session<DinMessages> fixture{true, true};
    fixture.start_authorization();
    fixture.queue_parameters();
    fixture.poll_response();

    fixture.queue_invalid_fake_dc_din_parameters();
    fixture.poll_response();
    const auto response = fixture.response<iso15118::message_din::ChargeParameterDiscoveryResponse>();
    REQUIRE(response.response_code == ddt::ResponseCode::FAILED_WrongChargeParameter);
    REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.evse_notification == ddt::EvseNotification::StopCharging);
    REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.notification_max_delay == 0);
    fixture.finish_session_after_shutdown();
    REQUIRE(fixture.session->is_finished());
}

TEST_CASE("DIN Fake DC rejects a mode that was not offered, including after shutdown starts") {
    namespace ddt = iso15118::message_din::datatypes;
    const bool after_shutdown = GENERATE(false, true);
    Pre20Session<DinMessages> fixture{true, true};
    fixture.start_authorization();
    if (after_shutdown) {
        fixture.queue_parameters();
        fixture.poll_response();
        REQUIRE(fixture.reported_soc == 42);
    }
    fixture.queue_parameters(false);
    fixture.poll_response();
    const auto response = fixture.response<iso15118::message_din::ChargeParameterDiscoveryResponse>();
    REQUIRE(response.response_code == ddt::ResponseCode::FAILED_WrongEnergyTransferType);
    REQUIRE(fixture.dc_ev_status_callbacks == (after_shutdown ? 1 : 0));
    if (after_shutdown) {
        REQUIRE(response.dc_evse_charge_parameter.has_value());
        REQUIRE(response.dc_evse_charge_parameter->dc_evse_status.evse_notification ==
                ddt::EvseNotification::StopCharging);
    }
    fixture.finish_session_after_shutdown();
    REQUIRE(fixture.session->is_finished());
}

TEST_CASE("ISO 15118-2 Fake DC treats SessionStop Pause as termination") {
    namespace mdt = iso15118::message_2::datatypes;
    Pre20Session<Iso2Messages> fixture{true, true};
    fixture.start_authorization();
    fixture.queue_parameters();
    fixture.poll_response();

    iso15118::message_2::SessionStopRequest stop{};
    stop.header.session_id = fixture.session_id;
    stop.charging_session = mdt::ChargingSession::Pause;
    fixture.queue(stop);
    fixture.poll_response();

    REQUIRE(fixture.response<iso15118::message_2::SessionStopResponse>().response_code == mdt::ResponseCode::OK);
    REQUIRE(fixture.stop_actions == std::vector{iso15118::session::feedback::SessionStopAction::Terminate});
    REQUIRE_FALSE(fixture.d2_pause_ctx.has_value());
}

TEMPLATE_TEST_CASE("Pre-20 changed responses release a held deadline", "", Iso2Messages, DinMessages) {
    Pre20Session<TestType> fixture{true};
    fixture.start_authorization();
    now += 10ms;
    fixture.queue_auth();
    fixture.session->poll();
    REQUIRE(fixture.conn->written.empty());
    fixture.session->push_control_event(iso15118::d20::AuthorizationResponse{true});
    now += 10ms;
    fixture.queue_auth();
    fixture.session->poll();
    REQUIRE(fixture.conn->written.empty());
    fixture.queue_parameters();
    fixture.session->poll();
    const auto response = fixture.template response<typename TestType::ParametersResponse>();
    REQUIRE(response.response_code == decltype(response.response_code)::OK);
    REQUIRE_FALSE(fixture.conn->closed);
}

TEST_CASE("ISO 15118-2 pause and terminate responses after power delivery stops") {
    namespace mdt = iso15118::message_2::datatypes;
    const bool enabled = GENERATE(false, true);
    const auto action = GENERATE(mdt::ChargingSession::Pause, mdt::ChargingSession::Terminate);
    const bool unplugged = GENERATE(false, true);
    Pre20Session<Iso2Messages> fixture{enabled};
    fixture.start_authorization();
    fixture.session->push_control_event(iso15118::d20::AuthorizationResponse{true});
    now += 100ms;
    fixture.queue_auth();
    fixture.poll_response();
    REQUIRE(fixture.response<iso15118::message_2::AuthorizationResponse>().evse_processing ==
            mdt::EVSEProcessing::Finished);
    fixture.queue_parameters();
    fixture.poll_response();
    const auto parameters = fixture.response<iso15118::message_2::ChargeParameterDiscoveryResponse>();
    REQUIRE(parameters.response_code == mdt::ResponseCode::OK);
    REQUIRE(parameters.sa_schedule_list.has_value());
    iso15118::message_2::PowerDeliveryRequest power{};
    power.header.session_id = fixture.session_id;
    power.sa_schedule_tuple_id = parameters.sa_schedule_list->front().sa_schedule_tuple_id;
    power.charge_progress = mdt::ChargeProgress::Stop;
    fixture.queue(power);
    fixture.poll_response();
    REQUIRE(fixture.response<iso15118::message_2::PowerDeliveryResponse>().response_code == mdt::ResponseCode::OK);
    now += 10ms;
    iso15118::message_2::SessionStopRequest stop{};
    stop.header.session_id = fixture.session_id;
    stop.charging_session = action;
    fixture.queue(stop);
    fixture.poll_response();
    REQUIRE(fixture.response<iso15118::message_2::SessionStopResponse>().response_code == mdt::ResponseCode::OK);
    const bool paused = action == mdt::ChargingSession::Pause;
    REQUIRE(fixture.d2_pause_ctx.has_value() == paused);
    REQUIRE(fixture.stop_actions == std::vector{paused ? iso15118::session::feedback::SessionStopAction::Pause
                                                       : iso15118::session::feedback::SessionStopAction::Terminate});
    REQUIRE_FALSE(fixture.conn->closed);
    REQUIRE_FALSE(fixture.session->is_finished());
    now += 2000ms;
    fixture.session->poll();
    REQUIRE(fixture.conn->half_closed);
    REQUIRE_FALSE(fixture.conn->closed);
    REQUIRE_FALSE(fixture.session->is_finished());
    if (unplugged) {
        fixture.session->mark_unplugged();
    }
    now += 500ms;
    fixture.session->poll();
    REQUIRE(fixture.conn->closed);
    REQUIRE(fixture.session->is_finished());
    REQUIRE(fixture.signals.back() == (paused ? iso15118::session::feedback::Signal::DLINK_PAUSE
                                              : iso15118::session::feedback::Signal::DLINK_TERMINATE));
    // Only a pause with the EV still plugged in can be resumed
    REQUIRE(fixture.d2_pause_ctx.has_value() == (paused and not unplugged));
}

TEST_CASE("DIN terminates with an authorization response held") {
    const bool enabled = GENERATE(false, true);
    Pre20Session<DinMessages> fixture{enabled};
    fixture.start_authorization();
    now += 10ms;
    fixture.queue_auth();
    fixture.session->poll();
    REQUIRE(fixture.conn->written.empty());
    now += 10ms;
    iso15118::message_din::SessionStopRequest stop{};
    stop.header.session_id = fixture.session_id;
    fixture.queue(stop);
    fixture.poll_response();
    const auto response = fixture.response<iso15118::message_din::SessionStopResponse>();
    REQUIRE(response.response_code == decltype(response.response_code)::OK);
    REQUIRE(fixture.stop_actions == std::vector{iso15118::session::feedback::SessionStopAction::Terminate});
    REQUIRE_FALSE(fixture.conn->closed);
    const bool pending_shutdown = GENERATE(false, true);
    fixture.conn->half_close_ready = not pending_shutdown;
    now += 1999ms;
    fixture.session->poll();
    REQUIRE(fixture.conn->half_close_calls == 0);
    now += 1ms;
    fixture.session->poll();
    REQUIRE(fixture.conn->half_closed == (not pending_shutdown));
    REQUIRE(fixture.conn->half_close_calls == 1);
    REQUIRE_FALSE(fixture.conn->closed);
    REQUIRE_FALSE(fixture.session->is_finished());
    for (int tick = 1; tick <= 9; ++tick) {
        now += 50ms;
        fixture.session->poll();
        REQUIRE(fixture.conn->half_close_calls == tick + 1);
        REQUIRE_FALSE(fixture.conn->closed);
        REQUIRE_FALSE(fixture.session->is_finished());
    }
    now += 50ms;
    fixture.session->poll();
    REQUIRE(fixture.conn->half_close_calls == 10);
    REQUIRE(fixture.session->is_finished());
    REQUIRE(fixture.conn->closed);
    REQUIRE(fixture.signals.back() == iso15118::session::feedback::Signal::DLINK_TERMINATE);
    REQUIRE(fixture.transport_closed_on_dlink);
    fixture.session->poll();
    REQUIRE(fixture.conn->half_close_calls == 10);
}

TEST_CASE_METHOD(SessionFixture, "SAP handover waits for its paced wire response") {
    const auto protocol =
        GENERATE(iso15118::ProtocolId::ISO15118_20, iso15118::ProtocolId::ISO15118_2, iso15118::ProtocolId::DIN70121);
    auto config = make_eim_session_config();
    config.supported_protocols = {protocol};
    auto session = make_session(config);
    conn->fire(iso15118::io::ConnectionEvent::ACCEPTED);
    queue_sap(*conn, protocol);
    const auto received = now;
    REQUIRE(session->poll() == received + 100ms);
    REQUIRE(conn->written.empty());
    now += 10ms;
    queue_setup(*conn, protocol);
    REQUIRE(session->poll() == received + 100ms);
    REQUIRE_FALSE(session->is_v2g_session_established());
    REQUIRE(conn->written.empty());
    now = received + 99ms;
    session->poll();
    REQUIRE(conn->written.empty());
    now = received + 100ms;
    REQUIRE(session->poll() == now);
    const auto response = response_from_wire<iso15118::message_20::SupportedAppProtocolResponse>(
        *conn, iso15118::v2gtp::PayloadType::SAP);
    REQUIRE(response.response_code ==
            iso15118::message_20::SupportedAppProtocolResponse::ResponseCode::OK_SuccessfulNegotiation);
    REQUIRE_FALSE(session->is_v2g_session_established());
    conn->written.clear();
    REQUIRE(session->poll() == now + 100ms);
    REQUIRE(session->is_v2g_session_established());
    REQUIRE(conn->written.empty());
    now += 100ms;
    session->poll();
    REQUIRE_FALSE(conn->written.empty());
    REQUIRE_FALSE(conn->closed);
}

namespace {
iso15118::session::SessionConfig make_pnc_session_config() {
    iso15118::session::EvseSetupConfig setup{};
    setup.authorization_services = {dt::Authorization::EIM, dt::Authorization::PnC};
    setup.enable_certificate_install_service = true;
    setup.control_mobility_modes = {{dt::ControlMode::Scheduled, dt::MobilityNeedsMode::ProvidedByEvcc}};
    return iso15118::session::SessionConfig{setup};
}

void require_eim_only(const iso15118::message_20::AuthorizationSetupResponse& res) {
    REQUIRE(res.response_code == dt::ResponseCode::OK);
    REQUIRE(res.authorization_services.size() == 1);
    REQUIRE(res.authorization_services[0] == dt::Authorization::EIM);
    REQUIRE_FALSE(res.certificate_installation_service);
}
} // namespace

TEST_CASE_METHOD(SessionFixture, "ISO 15118-20 without TLS offers neither PnC nor certificate installation") {
    SECTION("negotiated with SupportedAppProtocol") {
        auto config = make_pnc_session_config();
        config.supported_protocols = {iso15118::ProtocolId::ISO15118_20};
        auto session = make_session(config, false);
        conn->fire(iso15118::io::ConnectionEvent::ACCEPTED);

        const auto exchange = [&](const auto& request, iso15118::v2gtp::PayloadType payload) {
            queue_request(*conn, request, payload);
            session->poll();
            now += 200ms;
            session->poll();
        };
        iso15118::message_20::SupportedAppProtocolRequest sap;
        sap.app_protocol.push_back({iso15118::ISO20_AC_PROTOCOL_NAMESPACE, 1, 0, 1, 1});
        exchange(sap, iso15118::v2gtp::PayloadType::SAP);
        iso15118::message_20::SessionSetupRequest setup{};
        setup.evccid = "EVCC";
        exchange(setup, iso15118::v2gtp::PayloadType::Part20Main);
        const auto session_id = response_from_wire<iso15118::message_20::SessionSetupResponse>(*conn).header.session_id;
        exchange(iso15118::message_20::AuthorizationSetupRequest{{session_id, 0}},
                 iso15118::v2gtp::PayloadType::Part20Main);

        require_eim_only(response_from_wire<iso15118::message_20::AuthorizationSetupResponse>(*conn));
    }

    SECTION("handed over after an external SupportedAppProtocol") {
        auto session = make_session(make_pnc_session_config(), true);
        start_session(*session, *conn);

        require_eim_only(response_from_wire<iso15118::message_20::AuthorizationSetupResponse>(*conn));
    }
}

TEST_CASE_METHOD(SessionFixture, "ISO 15118-20 over TLS keeps PnC and certificate installation") {
    conn->secure = true;
    auto session = make_session(make_pnc_session_config(), true);
    start_session(*session, *conn);

    const auto res = response_from_wire<iso15118::message_20::AuthorizationSetupResponse>(*conn);
    REQUIRE(res.response_code == dt::ResponseCode::OK);
    REQUIRE(res.authorization_services.size() == 2);
    REQUIRE(std::find(res.authorization_services.begin(), res.authorization_services.end(), dt::Authorization::PnC) !=
            res.authorization_services.end());
    REQUIRE(res.certificate_installation_service);
}

TEST_CASE_METHOD(SessionFixture, "An ISO 15118-20 session that ends without pausing leaves nothing to resume") {
    conn->vehicle_cert_hash.emplace().fill(0x42);
    auto session = make_session(make_eim_session_config(), true);
    start_session(*session, *conn);
    REQUIRE(pause_ctx.has_value());

    conn->fire(iso15118::io::ConnectionEvent::CLOSED);
    session->poll();
    REQUIRE(session->is_finished());
    REQUIRE_FALSE(pause_ctx.has_value());
}
