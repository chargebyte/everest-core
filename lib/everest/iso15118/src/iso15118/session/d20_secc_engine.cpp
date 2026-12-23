// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <iso15118/session/config.hpp>
#include <iso15118/session/d20_secc_engine.hpp>

#include <algorithm>
#include <memory>
#include <utility>

#include <iso15118/d20/limits.hpp>
#include <iso15118/d20/state/session_setup.hpp>

#include <iso15118/detail/d20/config_validation.hpp>
#include <iso15118/detail/d20/context_helper.hpp>
#include <iso15118/detail/helper.hpp>
#include <iso15118/detail/received_message_type.hpp>
#include <iso15118/message/variant.hpp>

namespace iso15118 {

namespace {
// An unsecured ISO 15118-20 session (a bring-up deviation from [V2G20-2356]) offers EIM only: the contract
// certificate, eMAID and certificate installation must never cross the PLC link in plaintext.
session::SessionConfig make_d20_config(session::SessionConfig config, bool tls_active) {
    if (tls_active) {
        return config;
    }
    auto& services = config.authorization_services;
    const auto pnc_end = std::remove(services.begin(), services.end(), message_20::datatypes::Authorization::PnC);
    const bool pnc_offered = pnc_end != services.end();
    services.erase(pnc_end, services.end());
    if (pnc_offered or config.cert_install_service) {
        logf_warning("ISO 15118-20 session without TLS: offering EIM only, PnC and certificate installation are "
                     "disabled for this session");
    }
    config.cert_install_service = false;
    return config;
}
} // namespace

D20SeccEngine::D20SeccEngine(io::StreamOutputView output_view, session::SessionConfig config,
                             std::optional<d20::PauseContext>& pause_ctx, session::feedback::Callbacks callbacks,
                             d20::Timeouts& timeouts, const d20::EVSupportedAppProtocols& offered_protocols,
                             const message_20::SupportedAppProtocol& selected_protocol,
                             std::optional<io::sha512_hash_t> vehicle_cert_hash, bool tls_active,
                             bool skip_app_protocol_negotiation) :
    message_exchange(output_view),
    ctx(std::move(callbacks), make_d20_config(std::move(config), tls_active), pause_ctx, active_control_event,
        message_exchange, timeouts),
    // With an external SAP the application already has that information.
    fsm(ctx.create_state<d20::state::SessionSetup>(skip_app_protocol_negotiation)) {
    // The negotiation ran in the driver before this engine existed, so hand its result to the context.
    ctx.ev_info.ev_supported_app_protocols = offered_protocols;
    ctx.ev_info.selected_app_protocol = selected_protocol;
    ctx.set_new_vehicle_cert_hash(vehicle_cert_hash);
}

bool D20SeccEngine::on_packet(v2gtp::PayloadType payload_type, const io::StreamInputView& view) {
    auto request = std::make_unique<message_20::RequestVariant>(payload_type, view);
    if (request->is_undecodable()) {
        // [V2G20-800]: a frame that does not decode, e.g. after a wrong V2GTP payload length, is ignored. The
        // session and its timers carry on as if it never arrived. A decoded message of an unhandled type is
        // passed on and answered with a sequence error.
        logf_warning("Ignoring an ISO 15118-20 message that could not be decoded [V2G20-800]");
        return false;
    }
    const auto type = message_20::received_message_type(*request, payload_type, view);
    message_exchange.set_request(std::move(request));

    ctx.feedback.v2g_message(type);

    fsm.feed(d20::Event::V2GTP_MESSAGE);
    return true;
}

void D20SeccEngine::on_control_event(const d20::ControlEvent& event) {
    active_control_event = event;

    const auto fail_staged_compatibility = [this]() {
        if (not ctx.dc_compatibility_applied_after_write.has_value()) {
            return;
        }
        if (auto response = ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>()) {
            d20::set_response_code(*response, message_20::datatypes::ResponseCode::FAILED);
            ctx.respond_and_publish_response_code(*response);
        }
        ctx.dc_compatibility_applied_after_write.reset();
        ctx.session_stopped = true;
        ctx.session_stop_res_pending = session::feedback::SessionStopAction::FailedTermination;
    };

    if (const auto control_data = ctx.get_control_event<d20::DcTransferLimits>()) {
        auto updated_limits = *control_data;
        if (ctx.dc_limits_after_charge_param_bounds.has_value()) {
            d20::apply_dc_limits_bounds(*ctx.dc_limits_after_charge_param_bounds, updated_limits);
        }
        ctx.session_config.dc_limits = updated_limits;
    } else if (const auto control_data = ctx.get_control_event<d20::UpdatePowersupplyLimits>()) {
        // They feed the DC_ChargeParameterDiscoveryRes offer, which a renegotiation re-sends mid-session.
        ctx.session_config.powersupply_limits = control_data->limits;
    } else if (const auto control_data = ctx.get_control_event<d20::EnergyServices>()) {
        ctx.session_config.set_supported_energy_transfer_services(*control_data);
    } else if (const auto control_data = ctx.get_control_event<d20::SupportedVASs>()) {
        ctx.session_config.supported_vas_services = *control_data;
    } else if (const auto control_data = ctx.get_control_event<d20::DerSaeSetupConfig>()) {
        d20::install_der_sae_setup_config(ctx.session_config, *control_data);
    } else if (const auto control_data = ctx.get_control_event<d20::AcTransferLimits>()) {
        ctx.session_config.ac_limits = *control_data;
    } else if (const auto control_data = ctx.get_control_event<d20::UpdateDynamicModeParameters>()) {
        ctx.cache_dynamic_mode_parameters.emplace(*control_data);
    } else if (const auto control_data = ctx.get_control_event<d20::AcTargetPower>()) {
        ctx.cache_ac_target_power.emplace(*control_data);
    } else if (const auto control_data = ctx.get_control_event<d20::AcPresentPower>()) {
        ctx.cache_ac_present_power.emplace(*control_data);
    } else if (const auto control_data = ctx.get_control_event<d20::PresentVoltageCurrent>()) {
        ctx.cache_present_values.emplace(*control_data);
        ctx.welding_detection.observe(*control_data);
    } else if (const auto control_data = ctx.get_control_event<d20::EvseError>()) {
        if (control_data->code == d20::EvseErrorCode::ErrorShutdown) {
            logf_error("EVSE error shutdown reported; failing the next ISO 15118-20 response");
            ctx.request_forced_failed_response();
            fail_staged_compatibility();
        } else if (control_data->code == d20::EvseErrorCode::EmergencyShutdown) {
            logf_error("EVSE emergency shutdown reported; aborting the ISO 15118-20 session");
            ctx.session_stopped = true;
            fail_staged_compatibility();
        }
    }
    // These events can arrive before the state that consumes them, so they are stored temporarily.

    [[maybe_unused]] const auto res = fsm.feed(d20::Event::CONTROL_MESSAGE);
    active_control_event.reset();
}

void D20SeccEngine::on_response_sent(message_20::Type response_type) {
    if (response_type != message_20::Type::DC_ChargeParameterDiscoveryRes or
        not ctx.dc_compatibility_applied_after_write.has_value()) {
        return;
    }
    auto applied = std::move(ctx.dc_compatibility_applied_after_write.value());
    ctx.dc_compatibility_applied_after_write.reset();
    ctx.feedback.response_code(applied.response_code);
    auto runtime_limits = ctx.session_config.dc_limits;
    d20::apply_dc_limits_bounds(applied.limits, runtime_limits);
    ctx.session_config.dc_limits = runtime_limits;
    ctx.dc_limits_after_charge_param_bounds = applied.limits;
    ctx.session.cpd_max_charge_power =
        d20::MaxChargePower{applied.limits.charge_limits.power.max, std::nullopt, std::nullopt};
    ctx.feedback.dc_evse_adjusted_limits(applied.limits);
    ctx.feedback.dc_compatibility_check_applied({applied.request_id, applied.limits});
}

bool D20SeccEngine::has_staged_dc_compatibility_response() const {
    return message_exchange.has_response() and
           message_exchange.peek_response_type() == message_20::Type::DC_ChargeParameterDiscoveryRes;
}

std::optional<TimePoint> D20SeccEngine::get_dc_compatibility_deadline() const {
    return ctx.get_timeout_point(d20::TimeoutType::DC_COMPATIBILITY);
}

void D20SeccEngine::on_timeout(d20::TimeoutType timeout) {
    if (timeout == d20::TimeoutType::SEQUENCE) {
        logf_error("Sequence Timeout 40secs is reached. Stopping the session");
        ctx.session_stopped = true;
        return;
    }

    ctx.set_active_timeout(timeout);
    [[maybe_unused]] const auto res = fsm.feed(d20::Event::TIMEOUT);
}

bool D20SeccEngine::has_outgoing() const {
    return message_exchange.has_response();
}

std::optional<SeccOutgoing> D20SeccEngine::take_outgoing() {
    const auto [got_response, payload_size, payload_type, message_type] = message_exchange.check_and_clear_response();
    if (not got_response) {
        return std::nullopt;
    }
    return SeccOutgoing{payload_size, payload_type, message_type};
}

bool D20SeccEngine::is_finished() const {
    return (ctx.session_stopped or ctx.session_paused) and not message_exchange.has_response();
}

bool D20SeccEngine::is_paused() const {
    return ctx.session_paused;
}

std::optional<session::feedback::SessionStopAction> D20SeccEngine::pop_session_stop_res_pending() {
    return std::exchange(ctx.session_stop_res_pending, std::nullopt);
}

void D20SeccEngine::request_shutdown() {
    ctx.request_shutdown();
}

} // namespace iso15118
