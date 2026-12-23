// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <iso15118/d20/state/dc_charge_parameter_discovery.hpp>
#include <iso15118/d20/state/schedule_exchange.hpp>

#include <iso15118/d20/limits.hpp>
#include <iso15118/detail/d20/context_helper.hpp>
#include <iso15118/detail/d20/state/dc_charge_parameter_discovery.hpp>
#include <iso15118/detail/d20/state/session_stop.hpp>
#include <iso15118/detail/helper.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>

namespace iso15118::d20::state {

namespace dt = message_20::datatypes;

namespace {
std::atomic<uint64_t> next_compatibility_request_id{1};

std::string compatibility_request_id(const message_20::datatypes::SessionId& session_id) {
    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (const auto byte : session_id) {
        stream << std::setw(2) << static_cast<unsigned int>(byte);
    }
    stream << ':' << std::dec << next_compatibility_request_id.fetch_add(1, std::memory_order_relaxed);
    return stream.str();
}
} // namespace

using DC_ModeReq = dt::DC_CPDReqEnergyTransferMode;
using BPT_DC_ModeReq = dt::BPT_DC_CPDReqEnergyTransferMode;

using DC_ModeRes = dt::DC_CPDResEnergyTransferMode;
using BPT_DC_ModeRes = dt::BPT_DC_CPDResEnergyTransferMode;

template <typename In, typename Out> void convert(Out& out, const In& in);

template <> void convert(DC_ModeRes& out, const d20::DcTransferLimits& in) {
    out.max_charge_power = in.charge_limits.power.max;
    out.min_charge_power = in.charge_limits.power.min;
    out.max_charge_current = in.charge_limits.current.max;
    out.min_charge_current = in.charge_limits.current.min;
    out.max_voltage = in.voltage.max;
    out.min_voltage = in.voltage.min;
    out.power_ramp_limit = in.power_ramp_limit;
}

template <> void convert(BPT_DC_ModeRes& out, const d20::DcTransferLimits& in) {
    convert(static_cast<DC_ModeRes&>(out), in);

    if (in.discharge_limits.has_value()) {
        auto& discharge_limits = in.discharge_limits.value();
        out.max_discharge_power = discharge_limits.power.max;
        out.min_discharge_power = discharge_limits.power.min;
        out.max_discharge_current = discharge_limits.current.max;
        out.min_discharge_current = discharge_limits.current.min;
    }
}

message_20::DC_ChargeParameterDiscoveryResponse
handle_request(const message_20::DC_ChargeParameterDiscoveryRequest& req, const d20::Session& session,
               const d20::DcTransferLimits& dc_limits) {

    message_20::DC_ChargeParameterDiscoveryResponse res;

    if (validate_and_setup_header(res.header, session, req.header.session_id) == false) {
        set_response_code(res, dt::ResponseCode::FAILED_UnknownSession);
        return res;
    }

    const auto selected_energy_service = session.get_selected_services().selected_energy_service;

    if (std::holds_alternative<DC_ModeReq>(req.transfer_mode)) {
        if (not(selected_energy_service == dt::ServiceCategory::DC or
                selected_energy_service == dt::ServiceCategory::MCS)) {
            set_response_code(res, dt::ResponseCode::FAILED_WrongChargeParameter);
            return res;
        }

        auto& mode = res.transfer_mode.emplace<DC_ModeRes>();
        convert(mode, dc_limits);

    } else if (std::holds_alternative<BPT_DC_ModeReq>(req.transfer_mode)) {
        if (not(selected_energy_service == dt::ServiceCategory::DC_BPT or
                selected_energy_service == dt::ServiceCategory::MCS_BPT)) {
            set_response_code(res, dt::ResponseCode::FAILED_WrongChargeParameter);
            return res;
        }

        if (not dc_limits.discharge_limits.has_value()) {
            logf_error("Transfer mode is BPT, but only dc limits without discharge limits are provided!");
            set_response_code(res, dt::ResponseCode::FAILED);
            return res;
        }

        auto& mode = res.transfer_mode.emplace<BPT_DC_ModeRes>();
        convert(mode, dc_limits);

    } else {
        // Not supported transfer_mode
        set_response_code(res, dt::ResponseCode::FAILED_WrongChargeParameter);
        return res;
    }

    set_response_code(res, dt::ResponseCode::OK);
    return res;
}

void DC_ChargeParameterDiscovery::enter() {
    logf_debug("Enter state: DC_ChargeParameterDiscovery");
}

void DC_ChargeParameterDiscovery::leave() {
    m_ctx.clear_timeout(d20::TimeoutType::DC_COMPATIBILITY);
}

Result DC_ChargeParameterDiscovery::fail(dt::ResponseCode code) {
    if (not m_pending_compatibility.has_value()) {
        return {};
    }

    auto response =
        handle_request(m_pending_compatibility->request, m_ctx.session, m_pending_compatibility->base_limits);
    set_response_code(response, code);
    m_ctx.respond_and_publish_response_code(response);
    m_ctx.clear_timeout(d20::TimeoutType::DC_COMPATIBILITY);
    m_pending_compatibility.reset();
    m_ctx.session_stopped = true;
    m_ctx.session_stop_res_pending = session::feedback::SessionStopAction::FailedTermination;
    return {};
}

Result DC_ChargeParameterDiscovery::handle_compatibility_result(const d20::DcCompatibilityResponse& response) {
    if (not m_pending_compatibility.has_value() or response.request_id != m_pending_compatibility->request_id) {
        return {};
    }
    if (m_ctx.current_time() >= m_pending_compatibility->deadline) {
        return fail(dt::ResponseCode::FAILED);
    }
    if (response.status == d20::DcCompatibilityStatus::Unavailable) {
        return fail(dt::ResponseCode::FAILED);
    }
    if (response.status == d20::DcCompatibilityStatus::Rejected) {
        return fail(dt::ResponseCode::FAILED_WrongChargeParameter);
    }
    if (response.status != d20::DcCompatibilityStatus::Accepted) {
        return fail(dt::ResponseCode::FAILED);
    }

    const auto& adjusted = response.limits;
    for (const auto value : {adjusted.maximum_current, adjusted.maximum_power, adjusted.maximum_voltage,
                             adjusted.minimum_current, adjusted.minimum_power, adjusted.minimum_voltage}) {
        if (not std::isfinite(value) or value < 0.0 or value > std::numeric_limits<float>::max()) {
            return fail(dt::ResponseCode::FAILED);
        }
    }
    const auto encode_maximum = [](double value) {
        auto encoded = dt::from_float(static_cast<float>(value));
        const auto decoded_value = static_cast<double>(encoded.value) * std::pow(10.0, encoded.exponent);
        if (decoded_value > value) {
            --encoded.value;
        }
        return encoded;
    };
    auto limits = m_pending_compatibility->base_limits;
    limits.charge_limits.current.max = encode_maximum(adjusted.maximum_current);
    limits.charge_limits.current.min = dt::from_float(static_cast<float>(adjusted.minimum_current));
    limits.charge_limits.power.max = encode_maximum(adjusted.maximum_power);
    limits.charge_limits.power.min = dt::from_float(static_cast<float>(adjusted.minimum_power));
    limits.voltage.max = encode_maximum(adjusted.maximum_voltage);
    limits.voltage.min = dt::from_float(static_cast<float>(adjusted.minimum_voltage));
    const auto rational_number_to_double = [](const dt::RationalNumber& value) {
        return static_cast<double>(value.value) * std::pow(10.0, value.exponent);
    };
    if (rational_number_to_double(limits.charge_limits.current.max) <=
            rational_number_to_double(limits.charge_limits.current.min) or
        rational_number_to_double(limits.charge_limits.power.max) <=
            rational_number_to_double(limits.charge_limits.power.min) or
        rational_number_to_double(limits.voltage.max) <= rational_number_to_double(limits.voltage.min)) {
        return fail(dt::ResponseCode::FAILED);
    }

    const auto result = handle_request(m_pending_compatibility->request, m_ctx.session, limits);
    if (result.response_code >= dt::ResponseCode::FAILED) {
        return fail(dt::ResponseCode::FAILED);
    }
    m_ctx.respond(result);
    const auto effective_response = m_ctx.get_response<message_20::DC_ChargeParameterDiscoveryResponse>();
    const auto response_code =
        effective_response.has_value() ? effective_response->response_code : result.response_code;
    if (response_code >= dt::ResponseCode::FAILED) {
        m_ctx.feedback.response_code(response_code);
        m_ctx.session_stopped = true;
        m_ctx.session_stop_res_pending = session::feedback::SessionStopAction::FailedTermination;
        m_ctx.clear_timeout(d20::TimeoutType::DC_COMPATIBILITY);
        m_pending_compatibility.reset();
        return {};
    }
    m_ctx.dc_compatibility_applied_after_write =
        d20::Context::DcCompatibilityApplied{m_pending_compatibility->request_id, limits, response_code};
    m_ctx.clear_timeout(d20::TimeoutType::DC_COMPATIBILITY);
    m_pending_compatibility.reset();
    return m_ctx.create_state<ScheduleExchange>();
}

Result DC_ChargeParameterDiscovery::feed(Event ev) {
    if (m_ctx.session_stopped) {
        return m_pending_compatibility.has_value() ? fail(dt::ResponseCode::FAILED) : Result{};
    }

    if (ev == Event::CONTROL_MESSAGE) {
        if (const auto* response = m_ctx.get_control_event<d20::DcCompatibilityResponse>()) {
            return handle_compatibility_result(*response);
        }
        return {};
    }

    if (ev == Event::TIMEOUT) {
        const auto* timeout = m_ctx.get_active_timeout();
        if (m_pending_compatibility.has_value() and timeout != nullptr and
            *timeout == d20::TimeoutType::DC_COMPATIBILITY) {
            return fail(dt::ResponseCode::FAILED);
        }
        return {};
    }

    if (ev != Event::V2GTP_MESSAGE) {
        return {};
    }

    const auto variant = m_ctx.pull_request();

    if (m_pending_compatibility.has_value()) {
        if (const auto req = variant->get_if<message_20::SessionStopRequest>()) {
            const auto response = handle_request(*req, m_ctx.session);
            const auto response_code = m_ctx.respond_and_publish_response_code(response);
            mark_session_stop_response(m_ctx, *req, response_code);
            m_ctx.clear_timeout(d20::TimeoutType::DC_COMPATIBILITY);
            m_pending_compatibility.reset();
            m_ctx.session_stopped = true;
            return {};
        }
        const auto type = variant->get_type();
        send_sequence_error(type, m_ctx);
        m_ctx.clear_timeout(d20::TimeoutType::DC_COMPATIBILITY);
        m_pending_compatibility.reset();
        m_ctx.session_stopped = true;
        return {};
    }

    if (const auto req = variant->get_if<message_20::DC_ChargeParameterDiscoveryRequest>()) {
        auto dc_max_limits = session::feedback::DcMaximumLimits{};
        const auto selected_energy_service = m_ctx.session.get_selected_services().selected_energy_service;

        if (const auto* mode = std::get_if<DC_ModeReq>(&req->transfer_mode)) {
            dc_max_limits.current = dt::from_RationalNumber(mode->max_charge_current);
            dc_max_limits.voltage = dt::from_RationalNumber(mode->max_voltage);
            dc_max_limits.power = dt::from_RationalNumber(mode->max_charge_power);

            logf_info("Max charge current %fA", dt::from_RationalNumber(mode->max_charge_current));

        } else if (const auto* mode = std::get_if<BPT_DC_ModeReq>(&req->transfer_mode)) {
            dc_max_limits.current = dt::from_RationalNumber(mode->max_charge_current);
            dc_max_limits.voltage = dt::from_RationalNumber(mode->max_voltage);
            dc_max_limits.power = dt::from_RationalNumber(mode->max_charge_power);

            logf_info("Max charge current %fA", dt::from_RationalNumber(mode->max_charge_current));
            logf_info("Max discharge current %fA", dt::from_RationalNumber(mode->max_discharge_current));
        }

        const auto base_limits = m_ctx.session_config.powersupply_limits;
        const auto res = handle_request(*req, m_ctx.session, base_limits);
        if (res.response_code >= dt::ResponseCode::FAILED) {
            m_ctx.respond_and_publish_response_code(res);
            m_ctx.session_stopped = true;
            return {};
        }
        if (std::holds_alternative<DC_ModeReq>(req->transfer_mode)) {
            m_ctx.session_ev_info.ev_transfer_limits.emplace<DC_ModeReq>(std::get<DC_ModeReq>(req->transfer_mode));
        } else if (std::holds_alternative<BPT_DC_ModeReq>(req->transfer_mode)) {
            m_ctx.session_ev_info.ev_transfer_limits.emplace<BPT_DC_ModeReq>(
                std::get<BPT_DC_ModeReq>(req->transfer_mode));
        }
        const auto request_id = compatibility_request_id(m_ctx.session.get_id());
        m_pending_compatibility.emplace(
            PendingCompatibility{*req, base_limits, request_id,
                                 m_ctx.current_time() + std::chrono::milliseconds(d20::TIMEOUT_DC_COMPATIBILITY)});
        m_ctx.start_timeout(d20::TimeoutType::DC_COMPATIBILITY, d20::TIMEOUT_DC_COMPATIBILITY);
        m_ctx.feedback.dc_max_limits(dc_max_limits);
        m_ctx.feedback.dc_compatibility_check(
            {request_id, ProtocolId::ISO15118_20, selected_energy_service, dc_max_limits});
        return {};
    } else if (const auto req = variant->get_if<message_20::SessionStopRequest>()) {
        const auto res = handle_request(*req, m_ctx.session);

        const auto response_code = m_ctx.respond_and_publish_response_code(res);
        mark_session_stop_response(m_ctx, *req, response_code);
        m_ctx.session_stopped = true;

        return {};
    } else {
        logf_warning("Expected DC_ChargeParameterDiscovery! But code type id: %d", variant->get_type());
        m_ctx.session_stopped = true;

        // Sequence Error
        const message_20::Type req_type = variant->get_type();
        send_sequence_error(req_type, m_ctx);

        return {};
    }
}

} // namespace iso15118::d20::state
