// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_test_macros.hpp>

#include <iso15118/detail/d20/state/ac_charge_parameter_discovery.hpp>

#include <iso15118/d20/ac_powers.hpp>
#include <iso15118/d20/limits.hpp>
#include <iso15118/session/config.hpp>

#include <utility>

using namespace iso15118;

namespace dt = message_20::datatypes;

using AC_ModeReq = dt::AC_CPDReqEnergyTransferMode;
using BPT_AC_ModeReq = dt::BPT_AC_CPDReqEnergyTransferMode;

using AC_ModeRes = dt::AC_CPDResEnergyTransferMode;
using BPT_AC_ModeRes = dt::BPT_AC_CPDResEnergyTransferMode;

namespace {

// All five scenarios below share the same setup, so a single factory serves them.
session::EvseSetupConfig make_evse_setup() {
    const auto evse_id = std::string("everest se");
    const std::vector<dt::ServiceCategory> supported_energy_services = {dt::ServiceCategory::AC};
    const auto cert_install{false};
    const std::vector<dt::Authorization> auth_services = {dt::Authorization::EIM};
    const std::vector<uint16_t> vas_services{};
    const d20::DcTransferLimits dc_limits;
    const d20::AcTransferLimits ac_limits;
    const d20::DcTransferLimits powersupply_limits;
    const std::vector<d20::ControlMobilityNeedsModes> control_mobility_modes = {
        {dt::ControlMode::Scheduled, dt::MobilityNeedsMode::ProvidedByEvcc}};

    session::EvseSetupConfig setup{};
    setup.evse_id = evse_id;
    setup.supported_energy_services = supported_energy_services;
    setup.authorization_services = auth_services;
    setup.supported_vas_services = vas_services;
    setup.enable_certificate_install_service = cert_install;
    setup.dc_limits = dc_limits;
    setup.ac_limits = ac_limits;
    setup.der_iec_limits = std::nullopt;
    setup.der_sae_limits = std::nullopt;
    setup.control_mobility_modes = control_mobility_modes;
    setup.powersupply_limits = powersupply_limits;
    return setup;
}

} // namespace

SCENARIO("AC charge parameter discovery state handling") {
    GIVEN("Bad Case - Unknown session") {

        auto session = d20::Session();

        const auto evse_setup = make_evse_setup();

        message_20::AC_ChargeParameterDiscoveryRequest req;
        req.header.session_id = session.get_id();
        req.header.timestamp = 1691411798;

        auto& req_out = req.transfer_mode.emplace<AC_ModeReq>();
        req_out.max_charge_power = {11, 3};
        req_out.min_charge_power = {23, 2};

        const auto res = d20::state::handle_request(req, d20::Session(), session::SessionConfig(evse_setup).ac_limits,
                                                    iso15118::d20::AcPresentPower{});

        THEN("ResponseCode: FAILED_UnknownSession, mandatory fields should be set") {
            REQUIRE(res.response_code == dt::ResponseCode::FAILED_UnknownSession);

            REQUIRE(std::holds_alternative<AC_ModeRes>(res.transfer_mode));
            const auto& transfer_mode = std::get<AC_ModeRes>(res.transfer_mode);
            REQUIRE(dt::from_RationalNumber(transfer_mode.max_charge_power) == 0.0f);
            REQUIRE(dt::from_RationalNumber(transfer_mode.min_charge_power) == 0.0f);
            REQUIRE(dt::from_RationalNumber(transfer_mode.nominal_frequency) == 0.0f);
        }
    }

    GIVEN("Bad Case: e.g. ac transfer mod instead of ac_bpt transfer mod - FAILED_WrongChargeParameter") {

        const auto service_parameters = d20::SelectedServiceParameters(
            dt::ServiceCategory::AC_BPT, dt::AcConnector::ThreePhase, dt::ControlMode::Scheduled,
            dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing, dt::BptChannel::Unified,
            dt::GeneratorMode::GridFollowing, 230, dt::GridCodeIslandingDetectionMethod::Passive);

        const auto evse_setup = make_evse_setup();

        auto session = d20::Session(service_parameters);

        message_20::AC_ChargeParameterDiscoveryRequest req;
        req.header.session_id = session.get_id();
        req.header.timestamp = 1691411798;

        auto& req_out = req.transfer_mode.emplace<AC_ModeReq>();
        req_out.max_charge_power = {11, 3};
        req_out.min_charge_power = {23, 2};

        const auto res = d20::state::handle_request(req, session, session::SessionConfig(evse_setup).ac_limits,
                                                    iso15118::d20::AcPresentPower{});

        THEN("ResponseCode: FAILED_WrongChargeParameter, mandatory fields should be set") {
            REQUIRE(res.response_code == dt::ResponseCode::FAILED_WrongChargeParameter);

            REQUIRE(std::holds_alternative<AC_ModeRes>(res.transfer_mode));
            const auto& transfer_mode = std::get<AC_ModeRes>(res.transfer_mode);
            REQUIRE(dt::from_RationalNumber(transfer_mode.max_charge_power) == 0.0f);
            REQUIRE(dt::from_RationalNumber(transfer_mode.min_charge_power) == 0.0f);
            REQUIRE(dt::from_RationalNumber(transfer_mode.nominal_frequency) == 0.0f);
        }
    }

    GIVEN("Bad Case: e.g. AC_BPT transfer mod instead of ac transfer mod - FAILED_WrongChargeParameter") {

        const auto service_parameters = d20::SelectedServiceParameters(
            dt::ServiceCategory::AC, dt::AcConnector::ThreePhase, dt::ControlMode::Scheduled,
            dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing, 230);

        const auto evse_setup = make_evse_setup();

        auto session = d20::Session(service_parameters);

        message_20::AC_ChargeParameterDiscoveryRequest req;
        req.header.session_id = session.get_id();
        req.header.timestamp = 1691411798;

        auto& req_out = req.transfer_mode.emplace<BPT_AC_ModeReq>();
        req_out.max_charge_power = {11, 3};
        req_out.min_charge_power = {23, 2};
        req_out.max_discharge_power = {11, 3};
        req_out.min_discharge_power = {23, 2};

        const auto res = d20::state::handle_request(req, session, session::SessionConfig(evse_setup).ac_limits,
                                                    iso15118::d20::AcPresentPower{});

        THEN("ResponseCode: FAILED_WrongChargeParameter, mandatory fields should be set") {
            REQUIRE(res.response_code == dt::ResponseCode::FAILED_WrongChargeParameter);

            REQUIRE(std::holds_alternative<AC_ModeRes>(res.transfer_mode));
            const auto& transfer_mode = std::get<AC_ModeRes>(res.transfer_mode);
            REQUIRE(dt::from_RationalNumber(transfer_mode.max_charge_power) == 0.0f);
            REQUIRE(dt::from_RationalNumber(transfer_mode.min_charge_power) == 0.0f);
            REQUIRE(dt::from_RationalNumber(transfer_mode.nominal_frequency) == 0.0f);
        }
    }

    GIVEN("Good Case: AC") {

        const auto service_parameters = d20::SelectedServiceParameters(
            dt::ServiceCategory::AC, dt::AcConnector::ThreePhase, dt::ControlMode::Scheduled,
            dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing, 230);

        auto session = d20::Session(service_parameters);

        const auto evse_setup = make_evse_setup();

        session::SessionConfig config = session::SessionConfig(evse_setup);

        float max_charge_power = 11000.0f;
        float min_charge_power = 11000.0f;
        float nominal_frequency = 50.0f;
        float power_ramp_limitation = 2.0f;

        config.ac_limits.charge_power.max = dt::from_float(max_charge_power);
        config.ac_limits.charge_power.min = dt::from_float(min_charge_power);
        config.ac_limits.nominal_frequency = dt::from_float(nominal_frequency);
        config.ac_limits.power_ramp_limitation = dt::from_float(power_ramp_limitation);

        message_20::AC_ChargeParameterDiscoveryRequest req;
        req.header.session_id = session.get_id();
        req.header.timestamp = 1691411798;

        auto& req_out = req.transfer_mode.emplace<AC_ModeReq>();
        req_out.max_charge_power = {11, 3};
        req_out.min_charge_power = {23, 2};

        const auto res = d20::state::handle_request(req, session, config.ac_limits, iso15118::d20::AcPresentPower{});

        THEN("ResponseCode: OK") {
            REQUIRE(res.response_code == dt::ResponseCode::OK);

            REQUIRE(std::holds_alternative<AC_ModeRes>(res.transfer_mode));
            const auto& transfer_mode = std::get<AC_ModeRes>(res.transfer_mode);

            REQUIRE(dt::from_RationalNumber(transfer_mode.max_charge_power) == max_charge_power);
            REQUIRE(dt::from_RationalNumber(transfer_mode.min_charge_power) == min_charge_power);
            REQUIRE(dt::from_RationalNumber(transfer_mode.nominal_frequency) == nominal_frequency);
            REQUIRE(transfer_mode.power_ramp_limitation.has_value() == true);
            REQUIRE(dt::from_RationalNumber(transfer_mode.power_ramp_limitation.value()) == power_ramp_limitation);
        }
    }

    GIVEN("Good Case: AC_BPT") {

        const auto service_parameters = d20::SelectedServiceParameters(
            dt::ServiceCategory::AC_BPT, dt::AcConnector::ThreePhase, dt::ControlMode::Scheduled,
            dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing, dt::BptChannel::Unified,
            dt::GeneratorMode::GridFollowing, 230, dt::GridCodeIslandingDetectionMethod::Passive);

        auto session = d20::Session(service_parameters);

        const auto evse_setup = make_evse_setup();

        auto config = session::SessionConfig(evse_setup);

        float max_charge_power = 11000.0f;
        float min_charge_power = 11000.0f;
        float nominal_frequency = 50.0f;
        float power_ramp_limitation = 2.0f;
        float max_discharge_power = 6000.0f;
        float min_discharge_power = 3000.0f;

        config.ac_limits.charge_power.max = dt::from_float(max_charge_power);
        config.ac_limits.charge_power.min = dt::from_float(min_charge_power);
        config.ac_limits.nominal_frequency = dt::from_float(nominal_frequency);
        config.ac_limits.power_ramp_limitation = dt::from_float(power_ramp_limitation);

        d20::Limit<dt::RationalNumber> discharge_power;
        discharge_power.max = dt::from_float(max_discharge_power);
        discharge_power.min = dt::from_float(min_discharge_power);
        config.ac_limits.discharge_power = discharge_power;

        message_20::AC_ChargeParameterDiscoveryRequest req;
        req.header.session_id = session.get_id();
        req.header.timestamp = 1691411798;

        auto& req_out = req.transfer_mode.emplace<BPT_AC_ModeReq>();
        req_out.max_charge_power = {11, 3};
        req_out.min_charge_power = {23, 2};
        req_out.max_discharge_power = {11, 3};
        req_out.min_discharge_power = {23, 2};

        const auto res = d20::state::handle_request(req, session, config.ac_limits, iso15118::d20::AcPresentPower{});

        THEN("ResponseCode: OK") {
            REQUIRE(res.response_code == dt::ResponseCode::OK);

            REQUIRE(std::holds_alternative<BPT_AC_ModeRes>(res.transfer_mode));
            const auto& transfer_mode = std::get<BPT_AC_ModeRes>(res.transfer_mode);

            REQUIRE(dt::from_RationalNumber(transfer_mode.max_charge_power) == max_charge_power);
            REQUIRE(dt::from_RationalNumber(transfer_mode.min_charge_power) == min_charge_power);
            REQUIRE(dt::from_RationalNumber(transfer_mode.nominal_frequency) == nominal_frequency);
            REQUIRE(transfer_mode.power_ramp_limitation.has_value() == true);
            REQUIRE(dt::from_RationalNumber(transfer_mode.power_ramp_limitation.value()) == power_ramp_limitation);
            REQUIRE(dt::from_RationalNumber(transfer_mode.max_discharge_power) == max_discharge_power);
            REQUIRE(dt::from_RationalNumber(transfer_mode.min_discharge_power) == min_discharge_power);
        }
    }

    GIVEN("Bad Case: EV Parameter does not fit in evse parameters - FAILED_WrongChargeParameter") {
    }

    // GIVEN("Bad Case - sequence error") {} // todo(sl): not here

    // GIVEN("Bad Case - Performance Timeout") {} // todo(sl): not here

    // GIVEN("Bad Case - Sequence Timeout") {} // todo(sl): not here
}

SCENARIO("AC charge parameter discovery advertises the phases of the selected connector") {
    constexpr float phase_w = 7360.0f;

    const auto make_limits = [] {
        d20::AcTransferLimits limits{};
        limits.charge_power = {dt::from_float(phase_w), dt::from_float(1380.0f)};
        limits.charge_power_L2 = d20::Limit<dt::RationalNumber>{dt::from_float(phase_w), dt::from_float(1380.0f)};
        limits.charge_power_L3 = d20::Limit<dt::RationalNumber>{dt::from_float(phase_w), dt::from_float(1380.0f)};
        limits.discharge_power_L2 = d20::Limit<dt::RationalNumber>{dt::from_float(phase_w), dt::from_float(0.0f)};
        limits.discharge_power_L3 = d20::Limit<dt::RationalNumber>{dt::from_float(phase_w), dt::from_float(0.0f)};
        limits.nominal_frequency = dt::from_float(50.0f);
        return limits;
    };

    const auto respond = [&make_limits](dt::AcConnector connector) {
        const auto session = d20::Session(
            d20::SelectedServiceParameters(dt::ServiceCategory::AC, connector, dt::ControlMode::Scheduled,
                                           dt::MobilityNeedsMode::ProvidedByEvcc, dt::Pricing::NoPricing, 230));

        message_20::AC_ChargeParameterDiscoveryRequest req;
        req.header.session_id = session.get_id();
        req.header.timestamp = 1691411798;
        auto& req_out = req.transfer_mode.emplace<AC_ModeReq>();
        req_out.max_charge_power = dt::from_float(11000.0f);
        req_out.min_charge_power = dt::from_float(1000.0f);

        const auto limits = d20::limits_for_connector(make_limits(), session.is_three_phase());
        return std::make_pair(d20::state::handle_request(req, session, limits, d20::AcPresentPower{}),
                              d20::max_charge_power(limits));
    };

    GIVEN("A single-phase connector") {
        const auto [res, max_power] = respond(dt::AcConnector::SinglePhase);

        THEN("Only the L1 limit is advertised, in the response and for the schedule") {
            REQUIRE(res.response_code == dt::ResponseCode::OK);
            const auto& mode = std::get<AC_ModeRes>(res.transfer_mode);
            REQUIRE(dt::from_RationalNumber(mode.max_charge_power) == phase_w);
            REQUIRE_FALSE(mode.max_charge_power_L2.has_value());
            REQUIRE_FALSE(mode.max_charge_power_L3.has_value());
            REQUIRE(dt::from_RationalNumber(max_power.power) == phase_w);
            REQUIRE_FALSE(max_power.power_L2.has_value());
            REQUIRE_FALSE(max_power.power_L3.has_value());
        }
    }

    GIVEN("A three-phase connector") {
        const auto [res, max_power] = respond(dt::AcConnector::ThreePhase);

        THEN("L1, L2 and L3 are advertised") {
            REQUIRE(res.response_code == dt::ResponseCode::OK);
            const auto& mode = std::get<AC_ModeRes>(res.transfer_mode);
            REQUIRE(dt::from_RationalNumber(mode.max_charge_power) == phase_w);
            REQUIRE(dt::from_RationalNumber(mode.max_charge_power_L2.value()) == phase_w);
            REQUIRE(dt::from_RationalNumber(mode.max_charge_power_L3.value()) == phase_w);
            REQUIRE(dt::from_RationalNumber(max_power.power_L2.value()) == phase_w);
            REQUIRE(dt::from_RationalNumber(max_power.power_L3.value()) == phase_w);
        }
    }

    GIVEN("Single-phase filtering") {
        const auto limits = d20::limits_for_connector(make_limits(), false);
        d20::IecDerTransferLimits der{};
        der.nominal_charge_power_L2 = dt::from_float(phase_w);
        der.max_discharge_power_L3 = dt::from_float(phase_w);
        der.dso_discharge_power_L2 = dt::from_float(phase_w);
        const auto filtered_der = d20::limits_for_connector(std::make_optional(der), false);
        d20::SaeDerTransferLimits sae{};
        sae.nominal_charge_power_L3 = dt::from_float(phase_w);
        sae.max_discharge_power_L2 = dt::from_float(phase_w);
        sae.reactive_power_limits.maximum_var_injection_during_charging_L2 = dt::from_float(-1000.0f);
        const auto filtered_sae = d20::limits_for_connector(std::make_optional(sae), false);
        const auto kept_sae = d20::limits_for_connector(sae, true);

        THEN("Every _L2/_L3 limit is dropped") {
            REQUIRE_FALSE(limits.discharge_power_L2.has_value());
            REQUIRE_FALSE(limits.discharge_power_L3.has_value());
            REQUIRE(filtered_der.has_value());
            REQUIRE_FALSE(filtered_der->nominal_charge_power_L2.has_value());
            REQUIRE_FALSE(filtered_der->max_discharge_power_L3.has_value());
            REQUIRE_FALSE(filtered_der->dso_discharge_power_L2.has_value());
            REQUIRE(filtered_sae.has_value());
            REQUIRE_FALSE(filtered_sae->nominal_charge_power_L3.has_value());
            REQUIRE_FALSE(filtered_sae->max_discharge_power_L2.has_value());
            REQUIRE_FALSE(filtered_sae->reactive_power_limits.maximum_var_injection_during_charging_L2.has_value());
            REQUIRE(kept_sae.nominal_charge_power_L3.has_value());
        }
    }
}

SCENARIO("AC targets follow the phases of the selected connector") {
    d20::AcTargetPower targets{};
    targets.target_active_power = dt::from_float(7360.0f);
    targets.target_active_power_L2 = dt::from_float(7360.0f);
    targets.target_active_power_L3 = dt::from_float(7360.0f);
    targets.target_reactive_power_L2 = dt::from_float(100.0f);
    targets.target_frequency = dt::from_float(50.0f);

    GIVEN("A single-phase connector") {
        const auto filtered = d20::targets_for_connector(targets, false);
        THEN("Only the L1 target and the frequency remain") {
            REQUIRE(dt::from_RationalNumber(filtered.target_active_power.value()) == 7360.0f);
            REQUIRE_FALSE(filtered.target_active_power_L2.has_value());
            REQUIRE_FALSE(filtered.target_active_power_L3.has_value());
            REQUIRE_FALSE(filtered.target_reactive_power_L2.has_value());
            REQUIRE(filtered.target_frequency.has_value());
        }
    }

    GIVEN("A three-phase connector") {
        const auto kept = d20::targets_for_connector(targets, true);
        THEN("All phases remain") {
            REQUIRE(kept.target_active_power_L2.has_value());
            REQUIRE(kept.target_active_power_L3.has_value());
            REQUIRE(kept.target_reactive_power_L2.has_value());
        }
    }
}
