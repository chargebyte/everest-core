// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "generated/types/evse_manager.hpp"
#include <gtest/gtest.h>

#include <Charger.hpp>
#include <FakeDcAttempt.hpp>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace module {
std::vector<std::string> observed_cp_state_commands;
int connector_lock_confirmation_timeouts_raised{0};
int connector_lock_confirmation_timeouts_cleared{0};
std::vector<bool> observed_power_on_commands;
} // namespace module

namespace {
using namespace module;
using namespace types::evse_manager;

// ----------------------------------------------------------------------------
// test classes

// class that provides access to internal state from the Charger class
struct ChargerDerived : public Charger {
    using Charger::Charger;
    using Charger::get_config_context;
    using Charger::get_enable_disable_source_table;
    using Charger::get_hlc_use_5percent_current_session;
    using Charger::get_internal_context;
    using Charger::get_shared_context;
    using Charger::process_bsp_events;
    using Charger::process_event;
    using Charger::process_raw_cp_state;
    using Charger::run_state_machine;

    // updated when a non-zero connector is used to enable_disable()
    constexpr const auto& connector_enabled() {
        return get_shared_context().connector_enabled;
    }

    constexpr const auto& current_state() {
        return get_shared_context().current_state;
    }

    constexpr void current_state(EvseState state) {
        get_shared_context().current_state = state;
    }

    void set_active_ac_session(EvseState state) {
        auto& context = get_shared_context();
        context.current_state = state;
        context.connector_enabled = true;
        context.flag_ev_plugged_in = true;
        context.session_active = true;
        context.flag_transaction_active = true;
        context.flag_authorized = true;
        context.hlc_charging_terminate_pause = HlcTerminatePause::Unknown;
    }

    void set_active_dc_session(EvseState state) {
        set_active_ac_session(state);
        configure_reinit(ChargeMode::DC, 0);
    }

    void configure_reinit(ChargeMode charge_mode, int reinit_duration_ms = 3000) {
        setup({true,
               charge_mode,
               false,
               false,
               false,
               false,
               false,
               10.,
               0.5,
               10,
               "X1",
               7000,
               300,
               0,
               reinit_duration_ms,
               ReinitStateEnum::CPStateE,
               false,
               false,
               0,
               utils::SessionIdType::UUID,
               300});
        set_supports_cp_state_E(true);
    }

    constexpr const auto& flag_disable_requested() {
        return get_shared_context().flag_disable_requested;
    }
};

// class that creates a consistent starting state for tests
struct ChargerTest : public testing::Test {
    // charger requirements
    std::unique_ptr<IECStateMachine> charger_bsp;
    std::unique_ptr<ErrorHandling> charger_error_handling;
    std::vector<std::unique_ptr<powermeterIntf>> charger_powermeter_billing;
    std::unique_ptr<PersistentStore> charger_store;

    // error handling requirements
    std::unique_ptr<evse_board_supportIntf> error_handler_bsp;
    std::vector<std::unique_ptr<ISO15118_chargerIntf>> error_handler_hlc;
    std::vector<std::unique_ptr<connector_lockIntf>> error_handler_connector_lock;
    std::vector<std::unique_ptr<ac_rcdIntf>> error_handler_ac_rcd;
    std::unique_ptr<evse_managerImplBase> error_handler_evse;
    std::vector<std::unique_ptr<isolation_monitorIntf>> error_handler_imd;
    std::vector<std::unique_ptr<power_supply_DCIntf>> error_handler_powersupply;
    std::vector<std::unique_ptr<powermeterIntf>> error_handler_powermeter;
    std::vector<std::unique_ptr<slacIntf>> error_handler_slac;
    std::vector<std::unique_ptr<over_voltage_monitorIntf>> error_handler_over_voltage_monitor;

    std::unique_ptr<ChargerDerived> charger;

    ChargerTest() :
        charger_error_handling(std::make_unique<ErrorHandling>(
            error_handler_bsp, error_handler_hlc, error_handler_connector_lock, error_handler_ac_rcd,
            error_handler_evse, error_handler_imd, error_handler_powersupply, error_handler_powermeter,
            error_handler_slac, error_handler_over_voltage_monitor, false)) {
    }

    void SetUp() override {
        reset_last_event();
        observed_cp_state_commands.clear();
        observed_power_on_commands.clear();
        charger = std::make_unique<ChargerDerived>(
            charger_bsp, charger_error_handling, charger_powermeter_billing, charger_store,
            types::evse_board_support::Connector_type::IEC62196Type2Socket, "EVSETEST");
        charger->signal_simple_event.connect(&ChargerTest::session_event, this);
    }

    void TearDown() override {
        charger.reset(nullptr);
    }

    void session_event(SessionEventEnum event) {
        last_event = event;
    }

    static constexpr SessionEventEnum default_event{SessionEventEnum::SessionFinished};
    static constexpr EnableDisableSource default_source{Enable_source::Unspecified, Enable_state::Unassigned, 10000};

    SessionEventEnum last_event{default_event};

    constexpr void reset_last_event() {
        last_event = default_event;
    }
};

// ----------------------------------------------------------------------------
// tests for enable_disable()
// interesting variables:
// - enable_disable_source_table        (not directly available)
// - shared_context.connector_enabled - charger->connector_enabled()
// - shared_context.current_state     - charger->current_state()
// - signal_simple_event              - last_event

TEST_F(ChargerTest, EnableDisableSourceInit) {
    // check the default values on startup
    // this is the starting point for all tests
    const auto last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);
    EXPECT_EQ(last_event, default_event);
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
}

TEST_F(ChargerTest, AcWithSocTimeoutStartsOnDemandAndCanBeCancelled) {
    auto& context = charger->get_shared_context();
    context.ac_with_soc_timeout = true;

    const auto first_generation = charger->start_ac_with_soc_timeout();
    ASSERT_TRUE(context.ac_with_soc_deadline.has_value());
    EXPECT_GE(context.ac_with_soc_deadline.value(), std::chrono::steady_clock::now() + std::chrono::seconds(59));
    EXPECT_LE(context.ac_with_soc_deadline.value(), std::chrono::steady_clock::now() + std::chrono::seconds(60));

    charger->cancel_ac_with_soc_timeout();
    EXPECT_FALSE(context.ac_with_soc_deadline.has_value());
    EXPECT_NE(charger->start_ac_with_soc_timeout(), first_generation);
}

TEST_F(ChargerTest, FakeDcAttemptStartsTimeoutBeforeProtocolSelection) {
    auto& context = charger->get_shared_context();
    context.ac_with_soc_timeout = true;

    bool attempt_consumed = false;
    std::atomic_bool attempt_active{false};
    std::uint64_t attempt_generation = 0;
    std::atomic_bool soc_received{false};
    std::atomic_bool timeout_stop_requested{false};
    std::atomic<std::uint64_t> timeout_generation{0};
    int timeout_start_count = 0;

    const auto start_timeout = [this, &timeout_start_count] {
        ++timeout_start_count;
        return charger->start_ac_with_soc_timeout();
    };

    EXPECT_TRUE(detail::begin_fake_dc_attempt_on_dlink_ready(true, true, attempt_consumed, attempt_active,
                                                             attempt_generation, soc_received, timeout_stop_requested,
                                                             timeout_generation, start_timeout));

    EXPECT_TRUE(attempt_consumed);
    EXPECT_TRUE(attempt_active);
    EXPECT_EQ(attempt_generation, 1);
    EXPECT_FALSE(soc_received);
    EXPECT_FALSE(timeout_stop_requested);
    EXPECT_EQ(timeout_start_count, 1);
    ASSERT_TRUE(context.ac_with_soc_deadline.has_value());
    EXPECT_GE(context.ac_with_soc_deadline.value(), std::chrono::steady_clock::now() + std::chrono::seconds(59));
    EXPECT_LE(context.ac_with_soc_deadline.value(), std::chrono::steady_clock::now() + std::chrono::seconds(60));

    EXPECT_FALSE(detail::begin_fake_dc_attempt(attempt_consumed, attempt_active, attempt_generation, soc_received,
                                               timeout_stop_requested, timeout_generation, start_timeout));
    EXPECT_EQ(timeout_start_count, 1);
}

TEST_F(ChargerTest, FakeDcAttemptIsConsumedAfterSlacRetriesWithoutAnActiveLink) {
    EXPECT_TRUE(detail::should_consume_fake_dc_after_slac_retry_exhaustion(true, false, true, true, false, false));
    EXPECT_FALSE(detail::should_consume_fake_dc_after_slac_retry_exhaustion(true, false, false, true, false, false));
    EXPECT_FALSE(detail::should_consume_fake_dc_after_slac_retry_exhaustion(true, false, true, false, false, false));
    EXPECT_FALSE(detail::should_consume_fake_dc_after_slac_retry_exhaustion(true, false, true, true, true, false));
    EXPECT_FALSE(detail::should_consume_fake_dc_after_slac_retry_exhaustion(true, false, true, true, false, true));
    EXPECT_FALSE(detail::should_consume_fake_dc_after_slac_retry_exhaustion(true, true, true, true, false, false));
}

TEST_F(ChargerTest, HlcPauseAllowsProtocolSelectionForResumeOnlyOnActiveOrdinaryLink) {
    EXPECT_TRUE(detail::expect_protocol_selection_after_pause(true, false, false, false));
    EXPECT_FALSE(detail::expect_protocol_selection_after_pause(false, false, false, false));
    EXPECT_FALSE(detail::expect_protocol_selection_after_pause(true, true, false, false));
    EXPECT_FALSE(detail::expect_protocol_selection_after_pause(true, false, true, false));
    EXPECT_FALSE(detail::expect_protocol_selection_after_pause(true, false, false, true));
}

TEST_F(ChargerTest, FakeDcUsesDcSignalingRulesWithAcHardwareMode) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_hlc_enabled = true;
    setup.ac_hlc_use_5percent = false;
    setup.ac_enforce_hlc = false;
    setup.ac_with_soc_timeout = true;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::WaitingForAuthentication);
    auto& context = charger->get_shared_context();
    context.max_current_cable = 32.0f;

    charger->run_state_machine();

    EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

TEST_F(ChargerTest, FakeDcKeepsFivePercentForPncWithAcHardwareMode) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_hlc_enabled = true;
    setup.ac_hlc_use_5percent = false;
    setup.ac_enforce_hlc = false;
    setup.ac_with_soc_timeout = true;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::WaitingForAuthentication);
    auto& context = charger->get_shared_context();
    context.authorized_pnc = true;
    context.max_current_cable = 32.0f;

    charger->run_state_machine();

    EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

TEST_F(ChargerTest, FakeDcFallsBackAfterSlacRetryLimitWithoutSelectedProtocol) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_hlc_enabled = true;
    setup.ac_hlc_use_5percent = false;
    setup.ac_with_soc_timeout = true;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::WaitingForAuthentication);
    auto& context = charger->get_shared_context();
    context.max_current_cable = 32.0f;
    charger->get_internal_context().slac_retries_exhausted = true;

    charger->run_state_machine();

    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

TEST_F(ChargerTest, ExplicitFakeDcReinitResetsSlacRetryState) {
    charger->get_internal_context().slac_retries = 2;
    charger->get_internal_context().slac_retries_exhausted = true;

    charger->reset_slac_retry_state();

    EXPECT_EQ(charger->get_internal_context().slac_retries, 0);
    EXPECT_FALSE(charger->has_slac_retries_exhausted());
}

TEST_F(ChargerTest, FakeDcErrorSequenceIgnoresAcSlacRetryLimit) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_hlc_enabled = true;
    setup.ac_with_soc_timeout = true;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::PrepareCharging);
    charger->notify_hlc_session_started_by_ev(true);
    auto& context = charger->get_shared_context();
    context.max_current_cable = 32.0f;
    charger->get_hlc_use_5percent_current_session() = true;
    charger->get_internal_context().slac_retries = 100;

    charger->request_error_sequence();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
    EXPECT_GT(charger->get_internal_context().t_step_EF_return_pwm, 0.0f);
    EXPECT_FALSE(charger->get_internal_context().slac_retries_exhausted);
}

TEST_F(ChargerTest, SlacRetryExhaustionSignalsOnlyOnce) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_hlc_enabled = true;
    setup.ac_with_soc_timeout = true;
    setup.ac_limit_slac_init_retries = true;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::WaitingForAuthentication);
    charger->get_hlc_use_5percent_current_session() = true;
    charger->get_internal_context().slac_retries = 2;

    int exhausted_signals = 0;
    charger->signal_slac_retries_exhausted.connect([&] { ++exhausted_signals; });

    charger->request_error_sequence();
    charger->request_error_sequence();

    EXPECT_EQ(exhausted_signals, 1);
    EXPECT_TRUE(charger->get_internal_context().slac_retries_exhausted);
}

TEST_F(ChargerTest, SlacRetryExhaustionIsNotLimitedDuringFakeDcLink) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_hlc_enabled = true;
    setup.ac_with_soc_timeout = true;
    setup.ac_limit_slac_init_retries = true;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::WaitingForAuthentication);
    charger->get_hlc_use_5percent_current_session() = true;
    charger->get_internal_context().slac_retries = 2;
    charger->get_internal_context().fake_dc_hlc_link_active = true;

    int exhausted_signals = 0;
    charger->signal_slac_retries_exhausted.connect([&] { ++exhausted_signals; });

    charger->request_error_sequence();

    EXPECT_EQ(exhausted_signals, 0);
    EXPECT_FALSE(charger->get_internal_context().slac_retries_exhausted);
}

TEST_F(ChargerTest, FakeDcDoesNotUseAcLegacyWakeup) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_hlc_enabled = true;
    setup.ac_with_soc_timeout = true;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::PrepareCharging);
    auto& context = charger->get_shared_context();
    context.max_current_cable = 32.0f;
    context.dlink_established = false;
    charger->get_hlc_use_5percent_current_session() = true;
    auto& internal = charger->get_internal_context();
    internal.current_state_started = std::chrono::system_clock::now() - std::chrono::minutes(1);

    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_FALSE(context.legacy_wakeup_done);
}

TEST_F(ChargerTest, DisabledFakeDcAttemptDoesNotStartTimeout) {
    bool attempt_consumed = false;
    std::atomic_bool attempt_active{false};
    std::uint64_t attempt_generation = 0;
    std::atomic_bool soc_received{false};
    std::atomic_bool timeout_stop_requested{false};
    std::atomic<std::uint64_t> timeout_generation{0};
    int timeout_start_count = 0;

    EXPECT_FALSE(detail::begin_fake_dc_attempt_on_dlink_ready(true, false, attempt_consumed, attempt_active,
                                                              attempt_generation, soc_received, timeout_stop_requested,
                                                              timeout_generation, [&timeout_start_count] {
                                                                  ++timeout_start_count;
                                                                  return std::uint64_t{1};
                                                              }));
    EXPECT_FALSE(attempt_active);
    EXPECT_EQ(timeout_start_count, 0);
}

TEST_F(ChargerTest, FakeDcFallbackTerminatesSlacWhenNoHlcLinkWasSelected) {
    EXPECT_TRUE(detail::should_terminate_fake_dc_slac_link(false, false, false));
    EXPECT_FALSE(detail::should_terminate_fake_dc_slac_link(false, true, false));
    EXPECT_FALSE(detail::should_terminate_fake_dc_slac_link(true, false, false));
    EXPECT_FALSE(detail::should_terminate_fake_dc_slac_link(false, false, true));
}

TEST_F(ChargerTest, FakeDcLinkLossStartsFallbackBeforeChargerAndSlacTeardown) {
    std::vector<std::string> calls;
    detail::handle_fake_dc_link_loss(
        true, [&] { calls.emplace_back("fake_dc_fallback"); }, [&] { calls.emplace_back("charger_link_loss"); },
        [&] { calls.emplace_back("slac_link_loss"); });

    EXPECT_EQ(calls, (std::vector<std::string>{"fake_dc_fallback", "charger_link_loss", "slac_link_loss"}));

    calls.clear();
    detail::handle_fake_dc_link_loss(
        false, [&] { calls.emplace_back("fake_dc_fallback"); }, [&] { calls.emplace_back("charger_link_loss"); },
        [&] { calls.emplace_back("slac_link_loss"); });

    EXPECT_EQ(calls, (std::vector<std::string>{"charger_link_loss", "slac_link_loss"}));
}

TEST_F(ChargerTest, RejectedFakeDcReinitAppliesBasicAcOnlyAfterSlacUnmatched) {
    int basic_ac_apply_count = 0;
    const auto apply_basic_ac = [&] { ++basic_ac_apply_count; };

    EXPECT_FALSE(detail::apply_basic_ac_after_rejected_fake_dc_reinit(false, true, true, apply_basic_ac));
    EXPECT_FALSE(detail::apply_basic_ac_after_rejected_fake_dc_reinit(true, false, true, apply_basic_ac));
    EXPECT_FALSE(detail::apply_basic_ac_after_rejected_fake_dc_reinit(true, true, false, apply_basic_ac));
    EXPECT_EQ(basic_ac_apply_count, 0);

    EXPECT_TRUE(detail::apply_basic_ac_after_rejected_fake_dc_reinit(true, true, true, apply_basic_ac));
    EXPECT_EQ(basic_ac_apply_count, 1);
}

TEST_F(ChargerTest, FakeDcTimeoutCanBeClaimedOnlyOnceForAnActiveAttempt) {
    std::atomic_bool fake_dc_enabled{true};
    std::atomic_bool attempt_active{true};
    std::atomic_bool soc_received{false};
    std::atomic_bool timeout_stop_requested{false};
    std::atomic<std::uint64_t> timeout_generation{17};

    EXPECT_TRUE(detail::claim_fake_dc_timeout(fake_dc_enabled, attempt_active, soc_received, timeout_stop_requested,
                                              timeout_generation, 17));
    EXPECT_EQ(timeout_generation, 0);
    EXPECT_TRUE(timeout_stop_requested);
    EXPECT_FALSE(detail::claim_fake_dc_timeout(fake_dc_enabled, attempt_active, soc_received, timeout_stop_requested,
                                               timeout_generation, 17));

    timeout_generation = 18;
    EXPECT_FALSE(detail::claim_fake_dc_timeout(fake_dc_enabled, attempt_active, soc_received, timeout_stop_requested,
                                               timeout_generation, 17));
    EXPECT_EQ(timeout_generation, 18);
}

TEST_F(ChargerTest, AcWithSocTimeoutEmitsOnceAfterReleasingStateLock) {
    auto& context = charger->get_shared_context();
    context.ac_with_soc_timeout = true;
    context.ac_with_soc_timeout_generation = 23;
    context.ac_with_soc_deadline = std::chrono::steady_clock::now() - std::chrono::seconds(1);

    int timeout_count = 0;
    std::uint64_t notified_generation = 0;
    charger->signal_ac_with_soc_timeout.connect([&](std::uint64_t generation) {
        charger->get_current_state();
        notified_generation = generation;
        ++timeout_count;
    });

    charger->check_ac_with_soc_timeout();
    charger->check_ac_with_soc_timeout();

    EXPECT_EQ(timeout_count, 1);
    EXPECT_EQ(notified_generation, 23);
    EXPECT_FALSE(context.ac_with_soc_deadline.has_value());
}

TEST_F(ChargerTest, ReinitRejectsDisconnectedSessionAndUnsupportedCpStateE) {
    const ReinitConfiguration state_e{ReinitStateEnum::CPStateE, 100};
    const ReinitConfiguration state_x1{ReinitStateEnum::CPStateX1, 100};
    const ReinitConfiguration negative_duration{ReinitStateEnum::CPStateX1, -1};
    std::vector<SessionEventEnum> events;
    charger->signal_simple_event.connect([&events](SessionEventEnum event) { events.push_back(event); });

    EXPECT_FALSE(charger->start_reinit(state_x1));
    EXPECT_TRUE(events.empty());

    charger->set_active_ac_session(Charger::EvseState::Charging);
    EXPECT_FALSE(charger->start_reinit(negative_duration));
    charger->set_supports_cp_state_E(false);
    EXPECT_FALSE(charger->start_reinit(state_e));
    EXPECT_TRUE(events.empty());
    charger->set_supports_cp_state_E(true);
    EXPECT_TRUE(charger->start_reinit(state_x1));
    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit}));
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_FALSE(charger->start_reinit(state_x1));
}

TEST_F(ChargerTest, ReinitAllowsConnectedFinishedSessionWithoutTransaction) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    const ReinitConfiguration configuration{ReinitStateEnum::CPStateX1, 0};
    EXPECT_TRUE(charger->start_reinit(configuration));
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);

    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    EXPECT_EQ(last_event, SessionEventEnum::Reinit);

    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_EQ(last_event, SessionEventEnum::AuthRequired);
}

TEST_F(ChargerTest, NegativeManifestReinitDurationRetainsImmediateTransition) {
    charger->configure_reinit(Charger::ChargeMode::AC, -1);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ReinitConfiguration configuration;
    configuration.state_transition = ReinitStateEnum::CPStateF;
    ASSERT_TRUE(charger->start_reinit(configuration));
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);

    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    EXPECT_EQ(observed_cp_state_commands, (std::vector<std::string>{"F"}));

    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_EQ(observed_cp_state_commands, (std::vector<std::string>{"F", "X1"}));
}

TEST_F(ChargerTest, ReinitRejectsFinishedSessionWithActiveTransaction) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = true;
    context.flag_transaction_active = true;
    context.flag_authorized = true;

    EXPECT_FALSE(charger->start_reinit({ReinitStateEnum::CPStateX1, 0}));
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);
}

TEST_F(ChargerTest, ReinitClearsPendingTStepX1UnmatchedTransition) {
    charger->set_active_ac_session(Charger::EvseState::Charging);
    auto& context = charger->get_shared_context();
    context.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Terminate;
    context.hlc_d20_active = true;
    auto& internal = charger->get_internal_context();
    internal.t_step_X1_until_unmatched = true;
    internal.t_step_X1_return_state = Charger::EvseState::T_step_EF;
    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 0}));
    charger->run_state_machine();

    EXPECT_EQ(context.hlc_charging_terminate_pause, Charger::HlcTerminatePause::Unknown);
    EXPECT_FALSE(context.hlc_d20_active);
    EXPECT_FALSE(internal.t_step_X1_until_unmatched);
    EXPECT_EQ(internal.t_step_X1_return_state, Charger::EvseState::Idle);
    EXPECT_EQ(internal.t_step_EF_return_state, Charger::EvseState::Idle);
    EXPECT_EQ(internal.t_step_EF_return_pwm, 0.);
    EXPECT_EQ(internal.t_step_EF_return_ampere, 0.);
    EXPECT_FALSE(internal.session_stop_pwm_off_deadline.has_value());
}

TEST_F(ChargerTest, ReinitUsesDefaultsForEmptyAndPartialConfiguration) {
    charger->configure_reinit(Charger::ChargeMode::AC);
    charger->set_active_ac_session(Charger::EvseState::Charging);

    EXPECT_TRUE(charger->start_reinit());
    EXPECT_EQ(charger->get_shared_context().reinit_configuration.state_transition, ReinitStateEnum::CPStateE);
    EXPECT_EQ(charger->get_shared_context().reinit_configuration.duration, 3000);

    charger->current_state(Charger::EvseState::Charging);
    ReinitConfiguration partial_configuration;
    partial_configuration.duration = 100;
    EXPECT_TRUE(charger->start_reinit(partial_configuration));
    EXPECT_EQ(charger->get_shared_context().reinit_configuration.state_transition, ReinitStateEnum::CPStateE);
    EXPECT_EQ(charger->get_shared_context().reinit_configuration.duration, 100);
}

TEST_F(ChargerTest, ReinitCanHoldZeroDurationUntilReadyNotification) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 0}, true));
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    EXPECT_TRUE(charger->get_internal_context().reinit_ready_notification_pending);

    charger->get_internal_context().reinit_ready_notification_pending = false;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
}

TEST_F(ChargerTest, OrdinaryZeroDurationReinitWaitsUntilNextStateMachinePass) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 0}));
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    EXPECT_EQ(observed_cp_state_commands, (std::vector<std::string>{"F"}));

    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_EQ(observed_cp_state_commands, (std::vector<std::string>{"F", "X1"}));
}

TEST_F(ChargerTest, ReinitX1ResumesBasicAcWhenEvRemainsInStateC) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 0}));
    charger->process_raw_cp_state(RawCPState::C);
    charger->run_state_machine();
    charger->run_state_machine();

    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_TRUE(context.iec_allow_close_contactor);
    EXPECT_TRUE(observed_power_on_commands.empty() || !observed_power_on_commands.back());

    context.session_active = true;
    context.flag_transaction_active = true;
    context.flag_authorized = true;
    context.max_current_cable = 32.0f;
    charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
    ASSERT_FALSE(observed_power_on_commands.empty());
    EXPECT_TRUE(observed_power_on_commands.back());
}

TEST_F(ChargerTest, BspQueueProcessesRawStateBeforeDerivedEvents) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::WaitingForAuthentication;
    context.flag_ev_plugged_in = true;
    context.iec_allow_close_contactor = true;
    charger->bsp_event_queue.push(RawCPState::B);
    charger->bsp_event_queue.push(CPEvent::CarRequestedStopPower);
    charger->process_bsp_events(charger->bsp_event_queue.get_events());
    EXPECT_EQ(context.last_observed_cp_state, RawCPState::B);
    EXPECT_FALSE(context.iec_allow_close_contactor);

    charger->bsp_event_queue.push(RawCPState::A);
    charger->bsp_event_queue.push(CPEvent::CarUnplugged);
    charger->process_bsp_events(charger->bsp_event_queue.get_events());
    EXPECT_FALSE(context.flag_ev_plugged_in);
    EXPECT_FALSE(context.last_observed_cp_state.has_value());
}

TEST_F(ChargerTest, ReinitFromChargingResumesAfterContactorOpens) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    charger->set_active_ac_session(Charger::EvseState::Charging);
    auto& context = charger->get_shared_context();
    context.iec_allow_close_contactor = true;
    context.contactor_open = false;
    context.max_current_cable = 32.0f;
    charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
    charger->process_raw_cp_state(RawCPState::C);

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 10000}));
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    charger->process_event(CPEvent::PowerOff);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    ASSERT_TRUE(charger->get_internal_context().reinit_deadline.has_value());
    charger->get_internal_context().reinit_deadline.value() -= std::chrono::seconds(11);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
    ASSERT_FALSE(observed_power_on_commands.empty());
    EXPECT_TRUE(observed_power_on_commands.back());
}

TEST_F(ChargerTest, ReinitX1ResumesWithSupportedStateD) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 0}));
    charger->process_raw_cp_state(RawCPState::D);
    charger->run_state_machine();
    charger->run_state_machine();

    EXPECT_TRUE(context.iec_allow_close_contactor);
}

TEST_F(ChargerTest, FakeDcFallbackReinitResumesWhenEvRemainsInStateC) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 0}));
    charger->get_internal_context().fake_dc_reinit = true;
    charger->process_raw_cp_state(RawCPState::C);
    charger->run_state_machine();
    charger->run_state_machine();

    EXPECT_TRUE(context.iec_allow_close_contactor);
    EXPECT_FALSE(charger->get_internal_context().fake_dc_reinit);
}

TEST_F(ChargerTest, ReinitEFRequiresObservedCpRecoveryBeforeResumingStateC) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 0}));
    charger->run_state_machine();
    charger->process_raw_cp_state(RawCPState::F);
    charger->run_state_machine();

    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(context.iec_allow_close_contactor);
    EXPECT_TRUE(charger->get_internal_context().reinit_resume_waiting_for_cp_state);

    charger->process_raw_cp_state(RawCPState::C);
    EXPECT_TRUE(context.iec_allow_close_contactor);
}

TEST_F(ChargerTest, ReinitERequiresObservedCpRecoveryBeforeResumingStateC) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateE, 0}));
    charger->run_state_machine();
    charger->process_raw_cp_state(RawCPState::E);
    charger->run_state_machine();

    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(context.iec_allow_close_contactor);
    EXPECT_TRUE(charger->get_internal_context().reinit_resume_waiting_for_cp_state);

    charger->process_raw_cp_state(RawCPState::C);
    EXPECT_TRUE(context.iec_allow_close_contactor);
}

TEST_F(ChargerTest, ReinitEFDoesNotCarryStateCAcrossForcedStateWithoutFreshRecovery) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 0}));
    charger->process_raw_cp_state(RawCPState::C);
    charger->run_state_machine();
    charger->process_raw_cp_state(RawCPState::F);
    charger->run_state_machine();

    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(context.iec_allow_close_contactor);
    EXPECT_TRUE(charger->get_internal_context().reinit_resume_waiting_for_cp_state);

    charger->process_raw_cp_state(RawCPState::B);
    EXPECT_FALSE(charger->get_internal_context().reinit_resume_waiting_for_cp_state);
    EXPECT_FALSE(context.iec_allow_close_contactor);

    charger->process_event(CPEvent::CarRequestedPower);
    EXPECT_TRUE(context.iec_allow_close_contactor);
}

TEST_F(ChargerTest, ReinitEFWithoutObservedForcedStateRequiresFreshCpRequest) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 0}));
    charger->process_raw_cp_state(RawCPState::C);
    charger->run_state_machine();
    charger->run_state_machine();

    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(context.iec_allow_close_contactor);
    EXPECT_FALSE(charger->get_internal_context().reinit_resume_waiting_for_cp_state);

    charger->process_raw_cp_state(RawCPState::D);
    EXPECT_FALSE(context.iec_allow_close_contactor);

    charger->process_raw_cp_state(RawCPState::B);
    charger->process_event(CPEvent::CarRequestedPower);
    EXPECT_TRUE(context.iec_allow_close_contactor);
}

TEST_F(ChargerTest, ReinitWithInvalidCpStateDoesNotResumeFromLaterStateC) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    charger->get_config_context().has_ventilation = false;
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 0}));
    charger->process_raw_cp_state(RawCPState::D);
    charger->run_state_machine();
    charger->run_state_machine();

    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(context.iec_allow_close_contactor);
    EXPECT_FALSE(charger->get_internal_context().reinit_resume_waiting_for_cp_state);

    charger->process_raw_cp_state(RawCPState::C);
    EXPECT_FALSE(context.iec_allow_close_contactor);
}

TEST_F(ChargerTest, ReinitStateCDoesNotResumeWithFatalError) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 0}));
    charger->process_raw_cp_state(RawCPState::C);
    charger->run_state_machine();
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);

    context.session_active = true;
    context.flag_transaction_active = true;
    context.flag_authorized = true;
    context.shutdown_type = ShutdownType::ErrorShutdown;
    charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);
    EXPECT_TRUE(observed_power_on_commands.empty() || !observed_power_on_commands.back());
}

TEST_F(ChargerTest, ReinitAcceptsStateCAfterTheCpSequenceHasCompleted) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 0}));
    charger->run_state_machine();
    charger->process_raw_cp_state(RawCPState::F);
    charger->run_state_machine();

    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(context.iec_allow_close_contactor);

    context.session_active = true;
    context.flag_transaction_active = true;
    context.flag_authorized = true;
    context.max_current_cable = 32.0f;
    charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    charger->process_raw_cp_state(RawCPState::C);
    EXPECT_TRUE(context.iec_allow_close_contactor);
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
    ASSERT_FALSE(observed_power_on_commands.empty());
    EXPECT_TRUE(observed_power_on_commands.back());
}

TEST_F(ChargerTest, ReinitWithStateCDoesNotResumeAfterUnplug) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 0}));
    charger->process_raw_cp_state(RawCPState::C);
    charger->run_state_machine();
    charger->process_event(CPEvent::CarUnplugged);

    EXPECT_FALSE(context.flag_ev_plugged_in);
    EXPECT_FALSE(context.last_observed_cp_state.has_value());
    EXPECT_FALSE(context.iec_allow_close_contactor);
    EXPECT_FALSE(charger->get_internal_context().reinit_resume_waiting_for_cp_state);

    charger->process_raw_cp_state(RawCPState::C);
    EXPECT_FALSE(context.iec_allow_close_contactor);
}

TEST_F(ChargerTest, ReinitWithLateCpStateAfterCancellationDoesNotResume) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 0}));
    charger->run_state_machine();
    context.flag_externally_cancelled = true;
    charger->run_state_machine();
    EXPECT_NE(charger->current_state(), Charger::EvseState::Charging);

    charger->process_raw_cp_state(RawCPState::C);
    EXPECT_FALSE(context.iec_allow_close_contactor);
    EXPECT_FALSE(charger->get_internal_context().reinit_resume_waiting_for_cp_state);
}

TEST_F(ChargerTest, ReinitWaitsForANewRequestWhenEvReturnsInStateB) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 0}));
    charger->process_raw_cp_state(RawCPState::B);
    charger->run_state_machine();
    charger->run_state_machine();

    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(context.iec_allow_close_contactor);

    context.session_active = true;
    context.flag_transaction_active = true;
    context.flag_authorized = true;
    context.max_current_cable = 32.0f;
    charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(observed_power_on_commands.empty() || !observed_power_on_commands.back());

    charger->process_event(CPEvent::CarRequestedPower);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
    ASSERT_FALSE(observed_power_on_commands.empty());
    EXPECT_TRUE(observed_power_on_commands.back());
}

TEST_F(ChargerTest, ReinitStateCDoesNotCloseContactorWithoutEnergy) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.session_active = false;
    context.flag_transaction_active = false;
    context.flag_authorized = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 0}));
    charger->process_raw_cp_state(RawCPState::C);
    charger->run_state_machine();
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    ASSERT_TRUE(context.iec_allow_close_contactor);

    context.session_active = true;
    context.flag_transaction_active = true;
    context.flag_authorized = true;
    context.max_current_cable = 32.0f;
    charger->set_max_current(5.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
    charger->run_state_machine();

    EXPECT_NE(charger->current_state(), Charger::EvseState::Charging);
    EXPECT_TRUE(observed_power_on_commands.empty() || !observed_power_on_commands.back());
}

TEST_F(ChargerTest, FakeDcReinitUsesRuntimeConfigurationAndWaitsForHlcAndContactor) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_with_soc_timeout = true;
    setup.reinit_method = ReinitStateEnum::CPStateF;
    setup.reinit_duration_ms = 3000;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::Charging);
    charger->set_matching_started(true);
    charger->set_slac_matched(true);
    auto& context = charger->get_shared_context();
    context.contactor_open = false;

    int hlc_stop_calls = 0;
    int slac_reset_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { ++hlc_stop_calls; });
    charger->signal_slac_reset.connect([&] { ++slac_reset_calls; });
    ASSERT_TRUE(charger->start_fake_dc_reinit(true));
    EXPECT_EQ(context.reinit_configuration.state_transition, ReinitStateEnum::CPStateF);
    EXPECT_EQ(context.reinit_configuration.duration, 3000);
    charger->run_state_machine();
    EXPECT_EQ(hlc_stop_calls, 1);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    charger->dlink_terminate();
    charger->set_matching_started(false);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    context.contactor_open = true;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    charger->set_slac_matched(false);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    charger->get_internal_context().current_state_started = std::chrono::system_clock::now() - std::chrono::minutes(2);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(slac_reset_calls, 1);
    EXPECT_TRUE(observed_cp_state_commands.empty());
    charger->set_slac_unmatched(true);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    EXPECT_EQ(observed_cp_state_commands, (std::vector<std::string>{"F"}));
}

TEST_F(ChargerTest, FakeDcReinitRequestsHlcStopWhenAlreadyStopping) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_with_soc_timeout = true;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::StoppingCharging);
    int stop_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { ++stop_calls; });

    EXPECT_TRUE(charger->start_fake_dc_reinit(true));

    EXPECT_EQ(stop_calls, 1);
    EXPECT_EQ(charger->get_shared_context().stopping_charging_target_state, Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, FakeDcExternalStopRequestsHlcStopBeforePowerDelivery) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_with_soc_timeout = true;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::StoppingCharging);
    charger->notify_hlc_session_started_by_ev(true);
    int stop_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { ++stop_calls; });

    charger->run_state_machine();

    EXPECT_EQ(stop_calls, 1);
    EXPECT_TRUE(charger->get_internal_context().fake_dc_hlc_link_active);
}

TEST_F(ChargerTest, ExplicitReinitWaitsForFakeDcSessionStopBeforeResettingSlac) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_with_soc_timeout = true;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::PrepareCharging);
    auto& context = charger->get_shared_context();
    context.matching_started = true;
    context.contactor_open = true;
    charger->notify_hlc_session_started_by_ev(true);

    int stop_calls = 0;
    int slac_reset_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { ++stop_calls; });
    charger->signal_slac_reset.connect([&] { ++slac_reset_calls; });

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    charger->run_state_machine();

    EXPECT_EQ(stop_calls, 1);
    EXPECT_EQ(slac_reset_calls, 0);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Terminate);
    EXPECT_TRUE(charger->get_internal_context().session_stop_pwm_off_deadline.has_value());
    charger->get_internal_context().session_stop_pwm_off_deadline =
        std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    charger->run_state_machine();

    EXPECT_EQ(slac_reset_calls, 0);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    charger->dlink_terminate();
    charger->run_state_machine();
    EXPECT_EQ(slac_reset_calls, 1);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
}

TEST_F(ChargerTest, FakeDcReinitWaitsForHlcTeardownAfterSlacUnmatched) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_with_soc_timeout = true;
    setup.reinit_method = ReinitStateEnum::CPStateF;
    setup.reinit_duration_ms = 100;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::PrepareCharging);
    charger->get_shared_context().contactor_open = true;
    charger->notify_hlc_session_started_by_ev(true);
    ASSERT_TRUE(charger->start_fake_dc_reinit(true));
    charger->set_slac_unmatched(true);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    charger->dlink_terminate();
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, FakeDcSessionStopArmsRetainTimerBeforePowerDelivery) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_with_soc_timeout = true;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::WaitingForAuthentication);
    charger->notify_hlc_session_started_by_ev(true);

    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Terminate);

    EXPECT_EQ(charger->get_shared_context().hlc_charging_terminate_pause, Charger::HlcTerminatePause::Terminate);
    EXPECT_TRUE(charger->get_internal_context().session_stop_pwm_off_deadline.has_value());
}

TEST_F(ChargerTest, FakeDcDlinkErrorKeepsConfiguredFallbackReinitActive) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_with_soc_timeout = true;
    setup.reinit_method = ReinitStateEnum::CPStateF;
    setup.reinit_duration_ms = 3000;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::Charging);
    auto& context = charger->get_shared_context();
    context.contactor_open = true;

    ASSERT_TRUE(charger->start_fake_dc_reinit(true));
    ASSERT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    ASSERT_EQ(context.stopping_charging_target_state, Charger::EvseState::Reinit);
    int hlc_stop_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { ++hlc_stop_calls; });

    charger->dlink_error();
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Reinit);
    EXPECT_EQ(context.reinit_configuration.state_transition, ReinitStateEnum::CPStateF);
    EXPECT_EQ(context.reinit_configuration.duration, 3000);
    EXPECT_FALSE(context.hlc_charging_active);
    EXPECT_TRUE(charger->get_internal_context().fake_dc_reinit);
    EXPECT_EQ(hlc_stop_calls, 0);
    EXPECT_TRUE(observed_cp_state_commands.empty());
}

TEST_F(ChargerTest, FakeDcReinitWithoutHlcLinkDoesNotSendStopOrCpTransitionEarly) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_with_soc_timeout = true;
    setup.reinit_method = ReinitStateEnum::CPStateF;
    setup.reinit_duration_ms = 3000;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::Charging);
    auto& context = charger->get_shared_context();
    context.contactor_open = true;
    int hlc_stop_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { ++hlc_stop_calls; });

    ASSERT_TRUE(charger->start_fake_dc_reinit(false));
    charger->run_state_machine();

    EXPECT_FALSE(context.hlc_charging_active);
    EXPECT_EQ(hlc_stop_calls, 0);
    EXPECT_TRUE(observed_cp_state_commands.empty());
}

TEST_F(ChargerTest, FakeDcReinitWithoutSlacMatchingDoesNotWaitForUnmatchedEvent) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_with_soc_timeout = true;
    setup.reinit_method = ReinitStateEnum::CPStateX1;
    setup.reinit_duration_ms = 0;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::Charging);
    auto& context = charger->get_shared_context();
    context.contactor_open = true;
    context.matching_started = false;
    context.slac_matched = false;
    charger->get_internal_context().slac_retries_exhausted = true;

    ASSERT_TRUE(charger->start_fake_dc_reinit(false));
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, RejectedFakeDcReinitPreservesHlcState) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.reinit_method = ReinitStateEnum::CPStateE;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::PrepareCharging);
    charger->set_hlc_charging_active();
    charger->set_supports_cp_state_E(false);
    auto& context = charger->get_shared_context();
    auto& internal = charger->get_internal_context();
    context.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Unknown;
    internal.stopping_hlc_stop_requested = false;

    EXPECT_FALSE(charger->start_fake_dc_reinit(false));
    EXPECT_TRUE(context.hlc_charging_active);
    EXPECT_EQ(context.hlc_charging_terminate_pause, Charger::HlcTerminatePause::Unknown);
    EXPECT_FALSE(internal.stopping_hlc_stop_requested);
}

TEST_F(ChargerTest, FakeDcDlinkTerminateKeepsFallbackReinitInsteadOfSetupRecovery) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_with_soc_timeout = true;
    setup.reinit_method = ReinitStateEnum::CPStateF;
    setup.reinit_duration_ms = 3000;
    charger->setup(setup);
    charger->set_active_ac_session(Charger::EvseState::PrepareCharging);
    auto& context = charger->get_shared_context();
    context.contactor_open = true;
    int slac_reset_calls = 0;
    int hlc_stop_calls = 0;
    charger->signal_slac_reset.connect([&] { ++slac_reset_calls; });
    charger->signal_hlc_stop_charging.connect([&] { ++hlc_stop_calls; });

    ASSERT_TRUE(charger->start_fake_dc_reinit(true));
    ASSERT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_FALSE(charger->dlink_terminate());

    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Reinit);
    EXPECT_TRUE(charger->get_internal_context().fake_dc_reinit);
    EXPECT_EQ(slac_reset_calls, 0);
    EXPECT_EQ(hlc_stop_calls, 0);
    EXPECT_TRUE(observed_cp_state_commands.empty());

    charger->set_slac_unmatched(true);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, FakeDcReinitUsesUpdatedRuntimeConfiguration) {
    Charger::SetupConfig setup;
    setup.charge_mode = Charger::ChargeMode::AC;
    setup.ac_with_soc_timeout = true;
    setup.reinit_method = ReinitStateEnum::CPStateF;
    setup.reinit_duration_ms = 3000;
    charger->setup(setup);
    setup.reinit_method = ReinitStateEnum::CPStateX1;
    setup.reinit_duration_ms = 0;
    charger->update_runtime_session_configuration(setup);
    charger->set_active_ac_session(Charger::EvseState::Charging);

    ASSERT_TRUE(charger->start_fake_dc_reinit(false));
    EXPECT_EQ(charger->get_shared_context().reinit_configuration.state_transition, ReinitStateEnum::CPStateX1);
    EXPECT_EQ(charger->get_shared_context().reinit_configuration.duration, 0);
}

TEST_F(ChargerTest, FakeDcReinitWithZeroDurationWaitsForReadyNotification) {
    charger->configure_reinit(Charger::ChargeMode::AC, 0);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Reinit;
    context.flag_ev_plugged_in = true;
    context.reinit_configuration = {ReinitStateEnum::CPStateX1, 0};
    auto& internal = charger->get_internal_context();
    internal.last_state_detect_state_change = Charger::EvseState::Reinit;
    internal.fake_dc_reinit = true;
    internal.reinit_ready_notification_pending = true;
    internal.reinit_ready_hold = true;
    internal.reinit_deadline = std::chrono::steady_clock::now();

    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    EXPECT_TRUE(internal.reinit_ready_notification_pending);

    internal.reinit_ready_notification_pending = false;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
}

TEST_F(ChargerTest, DcReinitFromPrepareChargingStopsHlcAndWaitsForOpenContactor) {
    int hlc_stop_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { ++hlc_stop_calls; });
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    charger->set_active_dc_session(Charger::EvseState::PrepareCharging);
    auto& context = charger->get_shared_context();
    context.contactor_open = false;
    charger->set_hlc_charging_active();

    EXPECT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 100}));
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Reinit);

    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(hlc_stop_calls, 1);

    context.hlc_charging_active = false;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    context.contactor_open = true;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, ReinitRetargetsExistingHlcStopWithoutDuplicateRequest) {
    std::vector<SessionEventEnum> events;
    charger->signal_simple_event.connect([&events](SessionEventEnum event) { events.push_back(event); });
    charger->set_active_ac_session(Charger::EvseState::StoppingCharging);
    auto& context = charger->get_shared_context();
    context.hlc_charging_active = true;
    context.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Unknown;
    auto& internal = charger->get_internal_context();
    internal.stopping_hlc_stop_requested = true;
    int hlc_stop_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { hlc_stop_calls++; });
    internal.current_state_started = std::chrono::system_clock::now() - std::chrono::seconds(1);
    const auto stop_started = internal.current_state_started;

    EXPECT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 0}));

    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit}));

    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Reinit);
    EXPECT_EQ(internal.current_state_started, stop_started);
    EXPECT_EQ(hlc_stop_calls, 0);
}

TEST_F(ChargerTest, ReinitIsReportedWhenReinitializationStarts) {
    charger->set_active_ac_session(Charger::EvseState::Charging);
    charger->set_matching_started(true);
    std::vector<SessionEventEnum> events;
    charger->signal_simple_event.connect([&events](SessionEventEnum event) { events.push_back(event); });
    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 3000}));
    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit}));
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit}));
    charger->run_state_machine();
    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit}));
}

TEST_F(ChargerTest, ReinitRetargetingDynamicPauseCancelsPendingPauseRequest) {
    std::vector<SessionEventEnum> events;
    charger->signal_simple_event.connect([&events](SessionEventEnum event) { events.push_back(event); });
    charger->set_active_dc_session(Charger::EvseState::StoppingCharging);
    auto& context = charger->get_shared_context();
    charger->notify_hlc_session_started_by_ev(false);
    context.hlc_charging_active = true;
    context.hlc_d20_active = true;
    context.hlc_d20_dynamic_mode = true;
    context.contactor_open = false;
    auto& internal = charger->get_internal_context();
    internal.last_state_detect_state_change = Charger::EvseState::StoppingCharging;
    internal.d20_pause_ramp_start = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    internal.stopping_charging_timeout_ms = 999999;
    internal.current_state_started = std::chrono::system_clock::now() - std::chrono::seconds(1);
    int pause_calls = 0;
    int stop_calls = 0;
    charger->signal_hlc_pause_charging.connect([&] { pause_calls++; });
    charger->signal_hlc_stop_charging.connect([&] { stop_calls++; });

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));

    ASSERT_TRUE(internal.d20_pause_ramp_start.has_value());
    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit}));
    EXPECT_TRUE(internal.d20_pause_cancelled_for_stop);
    EXPECT_FALSE(internal.d20_pause_notified);
    EXPECT_FALSE(internal.stopping_for_evse_pause);
    EXPECT_LT(internal.stopping_charging_timeout_ms, 120000);
    charger->run_state_machine();
    EXPECT_EQ(pause_calls, 0);
    EXPECT_EQ(stop_calls, 1);
    EXPECT_TRUE(charger->get_dc_pause_ramp_start().has_value());

    const auto stop_timeout_ms = internal.stopping_charging_timeout_ms;
    context.flag_externally_cancelled = true;
    charger->run_state_machine();

    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Finished);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(pause_calls, 0);
    EXPECT_EQ(internal.stopping_charging_timeout_ms, stop_timeout_ms);
    EXPECT_TRUE(internal.d20_pause_ramp_start.has_value());

    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Finished);
    EXPECT_EQ(pause_calls, 0);
    EXPECT_FALSE(internal.d20_pause_notified);
    EXPECT_EQ(internal.stopping_charging_timeout_ms, stop_timeout_ms);
    EXPECT_TRUE(internal.d20_pause_ramp_start.has_value());

    context.contactor_open = true;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);
    EXPECT_EQ(pause_calls, 0);

    EXPECT_TRUE(internal.d20_pause_cancelled_for_stop);
    context.current_state = Charger::EvseState::Idle;
    charger->run_state_machine();
    EXPECT_FALSE(internal.d20_pause_cancelled_for_stop);
}

TEST_F(ChargerTest, ReinitFromEvsePausedHlcRequestsStopInsteadOfPause) {
    charger->configure_reinit(Charger::ChargeMode::AC, 100);
    charger->set_active_ac_session(Charger::EvseState::ChargingPausedEVSE);
    auto& context = charger->get_shared_context();
    context.hlc_charging_active = true;
    context.hlc_d20_active = true;
    context.flag_paused_by_evse = true;
    context.contactor_open = true;
    std::vector<SessionEventEnum> events;
    charger->signal_simple_event.connect([&events](SessionEventEnum event) { events.push_back(event); });
    int stop_calls = 0;
    int pause_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { stop_calls++; });
    charger->signal_hlc_pause_charging.connect([&] { pause_calls++; });

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Reinit);
    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit}));
    EXPECT_EQ(stop_calls, 1);
    EXPECT_EQ(pause_calls, 0);
}

TEST_F(ChargerTest, OrdinaryStoppingTimeoutDoesNotChangeCpState) {
    charger->set_active_ac_session(Charger::EvseState::StoppingCharging);
    int dc_supply_off_calls = 0;
    charger->signal_dc_supply_off.connect([&] { dc_supply_off_calls++; });
    auto& context = charger->get_shared_context();
    context.hlc_charging_active = true;
    context.contactor_open = false;
    charger->run_state_machine();
    auto& internal = charger->get_internal_context();
    internal.stopping_charging_timeout_ms = 1;
    internal.current_state_started = std::chrono::system_clock::now() - std::chrono::seconds(1);

    charger->run_state_machine();

    EXPECT_TRUE(observed_cp_state_commands.empty());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(dc_supply_off_calls, 1);

    charger->run_state_machine();
    EXPECT_EQ(dc_supply_off_calls, 2);
}

TEST_F(ChargerTest, ReinitFromHlcPausedByEvDoesNotWaitForAnotherHlcStop) {
    charger->configure_reinit(Charger::ChargeMode::AC, 100);
    charger->set_active_ac_session(Charger::EvseState::ChargingPausedEV);
    auto& context = charger->get_shared_context();
    context.hlc_charging_active = true;
    context.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Pause;
    context.matching_started = true;
    context.contactor_open = true;
    context.pwm_running = true;
    auto& internal = charger->get_internal_context();
    internal.session_stop_pwm_off_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    int hlc_stop_calls = 0;
    int slac_reset_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { hlc_stop_calls++; });
    charger->signal_slac_reset.connect([&] {
        slac_reset_calls++;
        context.matching_started = false;
    });

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    charger->run_state_machine();

    EXPECT_EQ(hlc_stop_calls, 0);
    EXPECT_EQ(slac_reset_calls, 0);
    EXPECT_TRUE(observed_cp_state_commands.empty());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    internal.session_stop_pwm_off_deadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    charger->run_state_machine();

    EXPECT_EQ(slac_reset_calls, 1);
    EXPECT_EQ(observed_cp_state_commands.front(), "X1");
    EXPECT_NE(charger->current_state(), Charger::EvseState::StoppingCharging);
}

TEST_F(ChargerTest, ReinitPreservesCpDuringSessionStopRetainWindow) {
    charger->set_active_dc_session(Charger::EvseState::Charging);
    auto& context = charger->get_shared_context();
    context.hlc_charging_active = true;
    context.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Terminate;
    context.contactor_open = true;
    context.pwm_running = true;
    auto& internal = charger->get_internal_context();
    internal.session_stop_pwm_off_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    charger->run_state_machine();

    EXPECT_TRUE(observed_cp_state_commands.empty());
    EXPECT_TRUE(internal.session_stop_pwm_off_deadline.has_value());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    charger->dlink_error();
    EXPECT_TRUE(observed_cp_state_commands.empty());
    EXPECT_TRUE(internal.session_stop_pwm_off_deadline.has_value());

    internal.session_stop_pwm_off_deadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    charger->run_state_machine();

    ASSERT_FALSE(observed_cp_state_commands.empty());
    EXPECT_EQ(observed_cp_state_commands.front(), "X1");
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, ReinitStopTimeoutDefersAcSlacResetUntilRetainExpires) {
    charger->configure_reinit(Charger::ChargeMode::AC, 100);
    charger->set_active_ac_session(Charger::EvseState::StoppingCharging);
    auto& context = charger->get_shared_context();
    context.stopping_charging_target_state = Charger::EvseState::Reinit;
    context.matching_started = true;
    context.contactor_open = true;
    auto& internal = charger->get_internal_context();
    internal.last_state_detect_state_change = Charger::EvseState::StoppingCharging;
    internal.session_stop_pwm_off_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    internal.stopping_charging_timeout_ms = 1;
    internal.current_state_started = std::chrono::system_clock::now() - std::chrono::seconds(1);
    int slac_reset_calls = 0;
    charger->signal_slac_reset.connect([&] { slac_reset_calls++; });

    charger->run_state_machine();

    EXPECT_TRUE(internal.stopping_charging_timeout_handled);
    EXPECT_EQ(slac_reset_calls, 0);
    EXPECT_TRUE(observed_cp_state_commands.empty());

    internal.current_state_started = std::chrono::system_clock::now();
    internal.stopping_charging_timeout_ms = 100000;
    internal.session_stop_pwm_off_deadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    charger->run_state_machine();

    EXPECT_EQ(slac_reset_calls, 1);
    charger->run_state_machine();
    EXPECT_EQ(slac_reset_calls, 1);
}

TEST_F(ChargerTest, ReinitFromFinishedRoutesThroughRetainWindow) {
    charger->configure_reinit(Charger::ChargeMode::AC, 100);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Finished;
    context.connector_enabled = true;
    context.flag_ev_plugged_in = true;
    context.flag_transaction_active = false;
    context.flag_authorized = false;
    context.matching_started = true;
    context.contactor_open = true;
    context.pwm_running = true;
    auto& internal = charger->get_internal_context();
    internal.session_stop_pwm_off_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    int slac_reset_calls = 0;
    charger->signal_slac_reset.connect([&] {
        slac_reset_calls++;
        context.matching_started = false;
    });

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(slac_reset_calls, 0);
    EXPECT_TRUE(observed_cp_state_commands.empty());

    internal.session_stop_pwm_off_deadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    charger->run_state_machine();

    EXPECT_EQ(slac_reset_calls, 1);
    EXPECT_EQ(observed_cp_state_commands.front(), "X1");
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, ReinitRejectsStopAlreadyTargetedToFinished) {
    charger->set_active_ac_session(Charger::EvseState::StoppingCharging);
    auto& context = charger->get_shared_context();
    context.stopping_charging_target_state = Charger::EvseState::Finished;

    EXPECT_FALSE(charger->start_reinit({ReinitStateEnum::CPStateF, 0}));
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Finished);
}

TEST_F(ChargerTest, ReinitStopTimeoutHardStopsWithoutFinishingRecoverableSession) {
    int dc_supply_off_calls = 0;
    charger->signal_dc_supply_off.connect([&] { dc_supply_off_calls++; });
    charger->set_active_dc_session(Charger::EvseState::Charging);
    auto& context = charger->get_shared_context();
    context.contactor_open = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 0}));
    charger->run_state_machine();
    auto& internal = charger->get_internal_context();
    internal.stopping_charging_timeout_ms = 1;
    internal.current_state_started = std::chrono::system_clock::now() - std::chrono::seconds(1);

    charger->run_state_machine();

    EXPECT_EQ(dc_supply_off_calls, 1);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, ReinitRemoteCancellationKeepsGracefulStopPath) {
    int dc_supply_off_calls = 0;
    charger->signal_dc_supply_off.connect([&] { dc_supply_off_calls++; });
    charger->set_active_dc_session(Charger::EvseState::Charging);
    auto& context = charger->get_shared_context();
    charger->notify_hlc_session_started_by_ev(false);
    context.contactor_open = false;
    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateX1, 0}));
    charger->run_state_machine();

    context.flag_externally_cancelled = true;
    charger->run_state_machine();

    EXPECT_EQ(dc_supply_off_calls, 0);
    EXPECT_FALSE(context.contactor_open);
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Finished);
    EXPECT_TRUE(observed_cp_state_commands.empty());
}

TEST_F(ChargerTest, ReinitFinishesIfAcSlacDoesNotUnmatchAfterTimeout) {
    charger->configure_reinit(Charger::ChargeMode::AC, 100);
    charger->set_active_ac_session(Charger::EvseState::StoppingCharging);
    auto& context = charger->get_shared_context();
    context.matching_started = true;
    context.contactor_open = true;
    std::vector<SessionEventEnum> events;
    charger->signal_simple_event.connect([&events](SessionEventEnum event) { events.push_back(event); });
    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit}));
    auto& internal = charger->get_internal_context();
    int slac_reset_calls = 0;
    charger->signal_slac_reset.connect([&] { slac_reset_calls++; });
    charger->run_state_machine();
    internal.stopping_charging_timeout_handled = true;
    internal.stopping_charging_timeout_ms = 1;
    internal.current_state_started = std::chrono::system_clock::now() - std::chrono::hours(1);

    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);
    EXPECT_FALSE(context.stopping_charging_target_state.has_value());
    EXPECT_EQ(slac_reset_calls, 1);

    charger->run_state_machine();
    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit, SessionEventEnum::ChargingFinished}));
    context.flag_ev_plugged_in = false;
    charger->run_state_machine();
    EXPECT_EQ(events.back(), SessionEventEnum::SessionFinished);
}

TEST_F(ChargerTest, UnplugDuringReinitFinishesSessionAfterReinitEvent) {
    charger->configure_reinit(Charger::ChargeMode::AC, 100);
    charger->set_active_ac_session(Charger::EvseState::Charging);
    auto& context = charger->get_shared_context();
    context.contactor_open = true;
    std::vector<SessionEventEnum> events;
    charger->signal_simple_event.connect([&events](SessionEventEnum event) { events.push_back(event); });

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    charger->run_state_machine();
    context.flag_ev_plugged_in = false;
    charger->run_state_machine();

    EXPECT_EQ(events,
              (std::vector<SessionEventEnum>{SessionEventEnum::Reinit, SessionEventEnum::StoppingCharging,
                                             SessionEventEnum::ChargingFinished, SessionEventEnum::SessionFinished}));
}

TEST_F(ChargerTest, DcCpStateX1ReinitRestartsSlacAfterStopAndContactorOpen) {
    int slac_reset_calls = 0;
    int slac_start_calls = 0;
    charger->signal_slac_reset.connect([&] { slac_reset_calls++; });
    charger->signal_slac_start.connect([&] { slac_start_calls++; });
    charger->set_active_dc_session(Charger::EvseState::Charging);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    auto& context = charger->get_shared_context();
    context.contactor_open = false;

    ReinitConfiguration configuration;
    configuration.state_transition = ReinitStateEnum::CPStateX1;
    configuration.duration = 100;
    EXPECT_TRUE(charger->start_reinit(configuration));

    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    context.hlc_charging_active = false;
    context.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Terminate;
    context.contactor_open = true;
    charger->run_state_machine();

    EXPECT_EQ(slac_reset_calls, 0);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);

    ASSERT_TRUE(charger->get_internal_context().reinit_deadline.has_value());
    charger->get_internal_context().reinit_deadline.value() -= std::chrono::seconds(1);
    charger->run_state_machine();
    EXPECT_EQ(slac_start_calls, 1);
    EXPECT_EQ(last_event, SessionEventEnum::AuthRequired);
    EXPECT_TRUE(charger->get_shared_context().hlc_charging_active);
    EXPECT_TRUE(charger->get_shared_context().session_active);
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
    EXPECT_TRUE(charger->get_shared_context().flag_authorized);
}

TEST_F(ChargerTest, DcReinitResetsAndWaitsForStaleSlacMatch) {
    int slac_reset_calls = 0;
    charger->signal_slac_reset.connect([&] { slac_reset_calls++; });
    charger->set_active_dc_session(Charger::EvseState::Charging);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    charger->set_matching_started(true);
    charger->set_slac_matched(true);

    const ReinitConfiguration configuration{ReinitStateEnum::CPStateX1, 100};
    EXPECT_TRUE(charger->start_reinit(configuration));
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    auto& context = charger->get_shared_context();
    context.hlc_charging_active = false;
    context.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Terminate;
    context.contactor_open = true;
    charger->run_state_machine();

    EXPECT_EQ(slac_reset_calls, 1);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    charger->set_matching_started(false);
    charger->set_slac_matched(false);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, AcCpStateX1ReinitRestartsSlacNegotiation) {
    int slac_start_calls = 0;
    std::vector<SessionEventEnum> events;
    charger->signal_simple_event.connect([&events](SessionEventEnum event) { events.push_back(event); });
    charger->signal_slac_start.connect([&] { slac_start_calls++; });
    charger->set_active_ac_session(Charger::EvseState::Charging);

    ReinitConfiguration configuration;
    configuration.state_transition = ReinitStateEnum::CPStateX1;
    configuration.duration = 0;
    EXPECT_TRUE(charger->start_reinit(configuration));
    charger->run_state_machine();

    EXPECT_EQ(slac_start_calls, 0);
    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit}));
    EXPECT_EQ(last_event, SessionEventEnum::Reinit);

    charger->run_state_machine();

    EXPECT_EQ(slac_start_calls, 1);
    EXPECT_EQ(last_event, SessionEventEnum::AuthRequired);
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.front(), SessionEventEnum::Reinit);
}

TEST_F(ChargerTest, ReinitUsesStoppingChargingForHlcTermination) {
    int hlc_stop_calls = 0;
    int hlc_pause_calls = 0;
    std::vector<SessionEventEnum> events;
    charger->signal_simple_event.connect([&events](SessionEventEnum event) { events.push_back(event); });
    charger->signal_hlc_stop_charging.connect([&] { hlc_stop_calls++; });
    charger->signal_hlc_pause_charging.connect([&] { hlc_pause_calls++; });
    const ReinitConfiguration configuration{ReinitStateEnum::CPStateF, 100};
    charger->set_active_ac_session(Charger::EvseState::Charging);
    charger->set_hlc_charging_active();
    charger->set_matching_started(true);

    EXPECT_TRUE(charger->start_reinit(configuration));
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit}));
    EXPECT_EQ(hlc_stop_calls, 1);
    EXPECT_EQ(hlc_pause_calls, 0);

    charger->dlink_terminate();
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    charger->set_matching_started(false);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    EXPECT_EQ(last_event, SessionEventEnum::Reinit);
}

TEST_F(ChargerTest, ReinitDurationUsesMonotonicClock) {
    charger->set_active_ac_session(Charger::EvseState::Charging);
    charger->get_shared_context().contactor_open = true;
    const ReinitConfiguration configuration{ReinitStateEnum::CPStateF, 10000};

    ASSERT_TRUE(charger->start_reinit(configuration));
    charger->run_state_machine();
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    charger->run_state_machine();

    charger->get_internal_context().current_state_started = std::chrono::system_clock::now() - std::chrono::hours(1);
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, ReinitContinuesAfterDlinkError) {
    const ReinitConfiguration configuration{ReinitStateEnum::CPStateF, 100};
    charger->set_active_ac_session(Charger::EvseState::Charging);
    charger->set_hlc_charging_active();
    charger->set_matching_started(true);
    std::vector<SessionEventEnum> events;
    charger->signal_simple_event.connect([&events](SessionEventEnum event) { events.push_back(event); });

    EXPECT_TRUE(charger->start_reinit(configuration));
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    charger->dlink_error();
    auto& context = charger->get_shared_context();
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Reinit);
    EXPECT_FALSE(context.hlc_charging_active);

    // The SLAC layer reports UNMATCHED after it receives D-LINK_ERROR.req.
    charger->set_matching_started(false);
    context.contactor_open = true;
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.front(), SessionEventEnum::Reinit);
    EXPECT_TRUE(context.session_active);
    EXPECT_TRUE(context.flag_transaction_active);
    EXPECT_TRUE(context.flag_authorized);
}

TEST_F(ChargerTest, ActiveReinitIgnoresDlinkError) {
    charger->configure_reinit(Charger::ChargeMode::AC, 100);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Reinit;
    context.reinit_configuration = {ReinitStateEnum::CPStateF, 100};

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    EXPECT_FALSE(context.stopping_charging_target_state.has_value());
}

TEST_F(ChargerTest, ActiveReinitIgnoresLatePauseAndTerminate) {
    charger->configure_reinit(Charger::ChargeMode::AC, 100);
    auto& context = charger->get_shared_context();
    context.current_state = Charger::EvseState::Reinit;
    context.reinit_configuration = {ReinitStateEnum::CPStateF, 100};
    charger->notify_hlc_session_started_by_ev(false);

    charger->dlink_pause();
    charger->dlink_terminate();

    EXPECT_EQ(context.hlc_charging_terminate_pause, Charger::HlcTerminatePause::Unknown);
    EXPECT_FALSE(charger->get_internal_context().hlc_session_teardown_pending);
    EXPECT_TRUE(observed_cp_state_commands.empty());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, DcReinitWithoutKnownHlcSessionDoesNotWaitForStop) {
    int hlc_stop_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { ++hlc_stop_calls; });
    charger->set_active_dc_session(Charger::EvseState::PrepareCharging);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    charger->set_hlc_charging_active();
    charger->get_shared_context().contactor_open = true;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    charger->run_state_machine();

    EXPECT_EQ(hlc_stop_calls, 0);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, DcReinitWithoutKnownHlcSessionWaitsWhenLinkIsActive) {
    int hlc_stop_calls = 0;
    int slac_reset_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { ++hlc_stop_calls; });
    charger->signal_slac_reset.connect([&] { ++slac_reset_calls; });
    charger->set_active_dc_session(Charger::EvseState::PrepareCharging);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    charger->set_hlc_charging_active();
    charger->set_matching_started(true);
    charger->get_shared_context().contactor_open = true;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    charger->run_state_machine();
    EXPECT_EQ(hlc_stop_calls, 1);
    EXPECT_EQ(slac_reset_calls, 0);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    charger->dlink_terminate();
    charger->run_state_machine();
    EXPECT_EQ(slac_reset_calls, 1);
}

TEST_F(ChargerTest, DcReinitWithClosedContactorRequestsHlcStopWithoutKnownLink) {
    int hlc_stop_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { ++hlc_stop_calls; });
    charger->set_active_dc_session(Charger::EvseState::PrepareCharging);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    charger->set_hlc_charging_active();
    auto& context = charger->get_shared_context();
    context.contactor_open = false;

    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    charger->run_state_machine();

    EXPECT_EQ(hlc_stop_calls, 1);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    context.contactor_open = true;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    charger->dlink_terminate();
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, ReinitEndsSessionWhenKnownHlcTeardownTimesOut) {
    int dc_supply_off_calls = 0;
    int hlc_stop_calls = 0;
    charger->signal_dc_supply_off.connect([&] { ++dc_supply_off_calls; });
    charger->signal_hlc_stop_charging.connect([&] { ++hlc_stop_calls; });
    charger->set_active_dc_session(Charger::EvseState::Charging);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    charger->set_hlc_charging_active();
    auto& context = charger->get_shared_context();
    context.contactor_open = false;
    charger->notify_hlc_session_started_by_ev(false);
    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    charger->get_internal_context().current_state_started = std::chrono::system_clock::now() - std::chrono::seconds(21);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Finished);
    EXPECT_EQ(dc_supply_off_calls, 1);
    ASSERT_FALSE(observed_power_on_commands.empty());
    EXPECT_FALSE(observed_power_on_commands.back());
    EXPECT_TRUE(charger->get_internal_context().hlc_session_teardown_pending);

    charger->dlink_error();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Finished);
    context.contactor_open = true;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);
    EXPECT_FALSE(context.flag_transaction_active);
    EXPECT_EQ(context.last_stop_transaction_reason, StopTransactionReason::Other);
    EXPECT_EQ(hlc_stop_calls, 1);
}

TEST_F(ChargerTest, ReinitTeardownTimeoutPreservesExistingStopReason) {
    charger->set_active_dc_session(Charger::EvseState::Charging);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    charger->set_hlc_charging_active();
    auto& context = charger->get_shared_context();
    context.contactor_open = false;
    context.last_stop_transaction_reason = StopTransactionReason::Remote;
    charger->notify_hlc_session_started_by_ev(false);
    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    charger->get_internal_context().current_state_started = std::chrono::system_clock::now() - std::chrono::seconds(21);
    charger->run_state_machine();
    context.contactor_open = true;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);
    EXPECT_EQ(context.last_stop_transaction_reason, StopTransactionReason::Remote);
}

TEST_F(ChargerTest, ReinitContinuesAfterHlcTeardownAcknowledgedBeforeTimeout) {
    charger->set_active_dc_session(Charger::EvseState::Charging);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    charger->set_hlc_charging_active();
    auto& context = charger->get_shared_context();
    context.contactor_open = false;
    charger->notify_hlc_session_started_by_ev(false);
    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    charger->dlink_terminate();
    EXPECT_FALSE(charger->get_internal_context().hlc_session_teardown_pending);
    charger->get_internal_context().current_state_started = std::chrono::system_clock::now() - std::chrono::seconds(21);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    context.contactor_open = true;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, DcReinitWaitsForDlinkAfterSessionStopAndRetainTime) {
    charger->set_active_dc_session(Charger::EvseState::Charging);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    charger->set_hlc_charging_active();
    charger->get_shared_context().contactor_open = true;
    charger->notify_hlc_session_started_by_ev(false);
    ASSERT_TRUE(charger->start_reinit({ReinitStateEnum::CPStateF, 100}));
    charger->run_state_machine();

    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Pause);
    charger->get_internal_context().session_stop_pwm_off_deadline =
        std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    charger->dlink_pause();
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

TEST_F(ChargerTest, DcReinitStopsHlcBeforeCpReinit) {
    int hlc_stop_calls = 0;
    int dc_supply_off_calls = 0;
    charger->signal_hlc_stop_charging.connect([&] { hlc_stop_calls++; });
    charger->signal_dc_supply_off.connect([&] { dc_supply_off_calls++; });
    const ReinitConfiguration configuration{ReinitStateEnum::CPStateX1, 100};
    charger->set_active_dc_session(Charger::EvseState::Charging);
    charger->set_hlc_charging_active();
    charger->notify_hlc_session_started_by_ev(false);

    EXPECT_TRUE(charger->start_reinit(configuration));
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(hlc_stop_calls, 1);
    EXPECT_EQ(dc_supply_off_calls, 0);
}

TEST_F(ChargerTest, ReinitRoutesThroughStoppingChargingWhenSlacIsActive) {
    const ReinitConfiguration configuration{ReinitStateEnum::CPStateF, 100};
    charger->set_active_ac_session(Charger::EvseState::Charging);
    charger->set_matching_started(true);

    EXPECT_TRUE(charger->start_reinit(configuration));
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
}

TEST_F(ChargerTest, EnableDisableSourceInitPlusStateEnabled) {
    charger->current_state(Charger::EvseState::Idle);

    // check the default values on startup
    // this is the starting point for all tests
    auto last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);
    EXPECT_EQ(last_event, default_event);
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);

    reset_last_event();
    constexpr EnableDisableSource enable_default{Enable_source::Unspecified, Enable_state::Enable, 10000};
    charger->enable_disable_initial_state_publish();
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_default);
    EXPECT_EQ(last_event, SessionEventEnum::Enabled);
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);

    // already enabled so no event
    reset_last_event();
    constexpr EnableDisableSource enable_source{Enable_source::CSMS, Enable_state::Enable, 100};
    EXPECT_TRUE(charger->enable_disable(0, enable_source));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source);
    EXPECT_EQ(last_event, default_event);
}

TEST_F(ChargerTest, EnableDisableSourceInitPlusStateDisabled) {
    charger->current_state(Charger::EvseState::Disabled);

    // check the default values on startup
    // this is the starting point for all tests
    auto last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);
    EXPECT_EQ(last_event, default_event);
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    reset_last_event();
    constexpr EnableDisableSource disable_default{Enable_source::Unspecified, Enable_state::Disable, 10000};
    charger->enable_disable_initial_state_publish();
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_default);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    // already disabled so no event
    reset_last_event();
    constexpr EnableDisableSource disable_source{Enable_source::CSMS, Enable_state::Disable, 100};
    EXPECT_FALSE(charger->enable_disable(0, disable_source));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source);
    EXPECT_EQ(last_event, default_event);
}

TEST_F(ChargerTest, EnableDisableSourceConnectorEnabled0) {
    // connector_enabled must only change when a non-zero connector ID is used
    ASSERT_TRUE(charger->connector_enabled());

    constexpr EnableDisableSource enable_source{Enable_source::CSMS, Enable_state::Enable, 100};
    constexpr EnableDisableSource disable_source{Enable_source::CSMS, Enable_state::Disable, 100};

    // test with connector ID 0: connector_enabled must not change
    EXPECT_FALSE(charger->enable_disable(0, disable_source));
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    EXPECT_TRUE(charger->enable_disable(0, enable_source));
    EXPECT_TRUE(charger->connector_enabled());
    // tricky case, connector_enabled is true but the change was to connector 0
    // this is what the original code does ...
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);

    // force connector_enabled false
    EXPECT_FALSE(charger->enable_disable(1, disable_source));
    EXPECT_FALSE(charger->connector_enabled());

    // test with connector ID 0: connector_enabled must not change
    EXPECT_FALSE(charger->enable_disable(0, disable_source));
    EXPECT_FALSE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    EXPECT_TRUE(charger->enable_disable(0, enable_source));
    EXPECT_FALSE(charger->connector_enabled());
    // enable on connector 0 does not change state to Idle
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
}

TEST_F(ChargerTest, EnableDisableSourceConnectorEnabled1) {
    // connector_enabled must only change when a non-zero connector ID is used
    ASSERT_TRUE(charger->connector_enabled());

    constexpr EnableDisableSource enable_source{Enable_source::CSMS, Enable_state::Enable, 100};
    constexpr EnableDisableSource disable_source{Enable_source::CSMS, Enable_state::Disable, 100};

    // test with connector ID 1: connector_enabled must change
    EXPECT_FALSE(charger->enable_disable(1, disable_source));
    EXPECT_FALSE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    EXPECT_TRUE(charger->enable_disable(1, enable_source));
    EXPECT_TRUE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
    EXPECT_FALSE(charger->enable_disable(1, disable_source));
    EXPECT_FALSE(charger->connector_enabled());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
}

constexpr EnableDisableSource enable_source_10{Enable_source::CSMS, Enable_state::Enable, 10};
constexpr EnableDisableSource enable_source_100{Enable_source::CSMS, Enable_state::Enable, 100};
constexpr EnableDisableSource enable_source_1000{Enable_source::CSMS, Enable_state::Enable, 1000};
constexpr EnableDisableSource disable_source_10{Enable_source::CSMS, Enable_state::Disable, 10};
constexpr EnableDisableSource disable_source_100{Enable_source::CSMS, Enable_state::Disable, 100};
constexpr EnableDisableSource disable_source_1000{Enable_source::CSMS, Enable_state::Disable, 1000};
constexpr EnableDisableSource unassigned_source_10{Enable_source::CSMS, Enable_state::Unassigned, 10};
constexpr EnableDisableSource unassigned_source_100{Enable_source::CSMS, Enable_state::Unassigned, 100};
constexpr EnableDisableSource unassigned_source_1000{Enable_source::CSMS, Enable_state::Unassigned, 1000};

TEST_F(ChargerTest, EnableDisableTableSingleSource) {
    // enable_disable settings are added to a table
    // parse_enable_disable_source_table() processes the table and updates
    // active_enable_disable_source which is available via get_last_enable_disable_source()
    // enable_disable() updates the table and calls parse_enable_disable_source_table()

    // EnableDisableTable
    // Evaluation will be done based on priorities. 0 is the highest priority, 10000 the lowest
    // If all sources are unassigned, the connector is enabled
    // If two sources have the same priority, "disabled" has priority over "enabled"

    const int connector_id = 1; // use a consistent value

    const auto& enable_disable_source_table = charger->get_enable_disable_source_table();

    EXPECT_TRUE(enable_disable_source_table.empty());
    EXPECT_EQ(enable_disable_source_table.size(), 0);
    auto last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);

    // check source change of state

    EXPECT_TRUE(charger->enable_disable(connector_id, enable_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_100);

    EXPECT_FALSE(charger->enable_disable(connector_id, disable_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_100);

    EXPECT_TRUE(charger->enable_disable(connector_id, unassigned_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    // unexpected
    EXPECT_EQ(last_source, default_source);

    // check source change of priority

    EXPECT_TRUE(charger->enable_disable(connector_id, enable_source_1000));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_1000);

    EXPECT_TRUE(charger->enable_disable(connector_id, enable_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_100);

    EXPECT_TRUE(charger->enable_disable(connector_id, enable_source_10));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_FALSE(charger->enable_disable(connector_id, disable_source_1000));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_1000);

    EXPECT_FALSE(charger->enable_disable(connector_id, disable_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_100);

    EXPECT_FALSE(charger->enable_disable(connector_id, disable_source_10));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_10);

    // last_source is always the default since Unassigned
    // entries are ignored

    EXPECT_TRUE(charger->enable_disable(connector_id, unassigned_source_1000));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);

    EXPECT_TRUE(charger->enable_disable(connector_id, unassigned_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);

    EXPECT_TRUE(charger->enable_disable(connector_id, unassigned_source_10));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);
}

TEST_F(ChargerTest, EnableDisableTableSourceMulti) {
    // enable_disable settings are added to a table
    // parse_enable_disable_source_table() processes the table and updates
    // active_enable_disable_source which is available via get_last_enable_disable_source()
    // enable_disable() updates the table and calls parse_enable_disable_source_table()

    // EnableDisableTable
    // Evaluation will be done based on priorities. 0 is the highest priority, 10000 the lowest
    // If all sources are unassigned, the connector is enabled
    // If two sources have the same priority, "disabled" has priority over "enabled"

    const int connector_id = 1; // use a consistent value

    const auto& enable_disable_source_table = charger->get_enable_disable_source_table();

    EXPECT_TRUE(enable_disable_source_table.empty());
    EXPECT_EQ(enable_disable_source_table.size(), 0);
    auto last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);

    // check multiple sources are added to the table

    EXPECT_TRUE(charger->enable_disable(connector_id, enable_source_10));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_TRUE(charger->enable_disable(connector_id, {Enable_source::FirmwareUpdate, Enable_state::Enable, 11}));
    EXPECT_EQ(enable_disable_source_table.size(), 2);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_TRUE(charger->enable_disable(connector_id, {Enable_source::LocalAPI, Enable_state::Enable, 11}));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_TRUE(charger->enable_disable(connector_id, {Enable_source::LocalKeyLock, Enable_state::Enable, 11}));
    EXPECT_EQ(enable_disable_source_table.size(), 4);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_TRUE(charger->enable_disable(connector_id, {Enable_source::MobileApp, Enable_state::Enable, 11}));
    EXPECT_EQ(enable_disable_source_table.size(), 5);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_TRUE(charger->enable_disable(connector_id, {Enable_source::RemoteKeyLock, Enable_state::Enable, 11}));
    EXPECT_EQ(enable_disable_source_table.size(), 6);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    const EnableDisableSource disable_source{Enable_source::ServiceTechnician, Enable_state::Disable, 11};
    EXPECT_TRUE(charger->enable_disable(connector_id, disable_source));
    EXPECT_EQ(enable_disable_source_table.size(), 7);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    EXPECT_TRUE(charger->enable_disable(connector_id, {Enable_source::Unspecified, Enable_state::Enable, 11}));
    EXPECT_EQ(enable_disable_source_table.size(), 8);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, enable_source_10);

    // update CSMS - next highest expected - disable_source
    EXPECT_FALSE(charger->enable_disable(connector_id, enable_source_100));
    EXPECT_EQ(enable_disable_source_table.size(), 8);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source);
}

TEST_F(ChargerTest, EnableDisableTablePriority) {
    // enable_disable settings are added to a table
    // parse_enable_disable_source_table() processes the table and updates
    // active_enable_disable_source which is available via get_last_enable_disable_source()
    // enable_disable() updates the table and calls parse_enable_disable_source_table()

    // EnableDisableTable
    // Evaluation will be done based on priorities. 0 is the highest priority, 10000 the lowest
    // If all sources are unassigned, the connector is enabled
    // If two sources have the same priority, "disabled" has priority over "enabled"

    const int connector_id = 1; // use a consistent value

    const auto& enable_disable_source_table = charger->get_enable_disable_source_table();

    EXPECT_TRUE(enable_disable_source_table.empty());
    EXPECT_EQ(enable_disable_source_table.size(), 0);
    auto last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, default_source);

    // check priority is being respected (via different sources)
    // base priority is 10 - higher values must be ignored

    EXPECT_FALSE(charger->enable_disable(connector_id, disable_source_10));
    EXPECT_EQ(enable_disable_source_table.size(), 1);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_10);

    // ignored because disable has higher priority over enabled
    const EnableDisableSource next_expected{Enable_source::FirmwareUpdate, Enable_state::Enable, 10};
    EXPECT_FALSE(charger->enable_disable(connector_id, next_expected));
    EXPECT_EQ(enable_disable_source_table.size(), 2);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_10);

    // ignored because unassigned is ignored
    EXPECT_FALSE(charger->enable_disable(connector_id, {Enable_source::LocalAPI, Enable_state::Unassigned, 9}));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_10);

    // ignored because priority is lower
    EXPECT_FALSE(charger->enable_disable(connector_id, {Enable_source::LocalAPI, Enable_state::Disable, 12}));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_10);

    // ignored because priority is even lower
    EXPECT_FALSE(charger->enable_disable(connector_id, {Enable_source::LocalAPI, Enable_state::Enable, 200}));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, disable_source_10);

    // overrides CSMS so it is ignored - expected is
    EXPECT_TRUE(charger->enable_disable(connector_id, unassigned_source_10));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, next_expected);

    // disabled takes priority
    const EnableDisableSource last_expected{Enable_source::LocalAPI, Enable_state::Disable, 10};
    EXPECT_FALSE(charger->enable_disable(connector_id, last_expected));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, last_expected);

    // higher priority
    const EnableDisableSource higher_expected{Enable_source::FirmwareUpdate, Enable_state::Enable, 5};
    EXPECT_TRUE(charger->enable_disable(connector_id, higher_expected));
    EXPECT_EQ(enable_disable_source_table.size(), 3);
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, higher_expected);
}

TEST_F(ChargerTest, EnableDisableSourceEnable0) {
    constexpr EnableDisableSource sourceA{Enable_source::CSMS, Enable_state::Unassigned, 100};
    constexpr EnableDisableSource sourceB{Enable_source::FirmwareUpdate, Enable_state::Enable, 90};

    // enable from default state

    EXPECT_TRUE(charger->enable_disable(0, sourceA));
    auto last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, default_source);
    // There should not be an update event - default state is enabled
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
    EXPECT_TRUE(charger->connector_enabled()); // default state

    reset_last_event();
    EXPECT_TRUE(charger->enable_disable(0, sourceB));
    last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, sourceB);
    // There should not be an update event - enabled -> enabled
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
    EXPECT_TRUE(charger->connector_enabled()); // default state
}

TEST_F(ChargerTest, EnableDisableSourceEnable1A) {
    constexpr EnableDisableSource sourceA{Enable_source::CSMS, Enable_state::Disable, 100};
    constexpr EnableDisableSource sourceB{Enable_source::FirmwareUpdate, Enable_state::Enable, 90};

    // force a complete disable state
    EXPECT_FALSE(charger->enable_disable(1, sourceA));
    auto last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, sourceA);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    EXPECT_FALSE(charger->connector_enabled());

    // enable on connector 1
    reset_last_event();
    EXPECT_TRUE(charger->enable_disable(1, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    EXPECT_EQ(last_event, SessionEventEnum::Enabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
    EXPECT_TRUE(charger->connector_enabled());
}

TEST_F(ChargerTest, EnableDisableSourceEnable1B) {
    constexpr EnableDisableSource sourceA{Enable_source::CSMS, Enable_state::Disable, 100};
    constexpr EnableDisableSource sourceB{Enable_source::FirmwareUpdate, Enable_state::Enable, 90};

    // force a complete disable state
    EXPECT_FALSE(charger->enable_disable(1, sourceA));
    auto last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, sourceA);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    EXPECT_FALSE(charger->connector_enabled());

    // enable on connector 0
    reset_last_event();
    EXPECT_TRUE(charger->enable_disable(0, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    EXPECT_EQ(last_event, SessionEventEnum::Enabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    EXPECT_FALSE(charger->connector_enabled());

    // enable on connector 1
    reset_last_event();
    EXPECT_TRUE(charger->enable_disable(1, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    // enable -> enable so no event
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
    EXPECT_TRUE(charger->connector_enabled());
}

TEST_F(ChargerTest, EnableDisableSourceDisable0) {
    constexpr EnableDisableSource sourceA{Enable_source::CSMS, Enable_state::Unassigned, 100};
    constexpr EnableDisableSource sourceB{Enable_source::FirmwareUpdate, Enable_state::Disable, 100};

    // disable from default state

    EXPECT_TRUE(charger->enable_disable(0, sourceA));
    auto last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, default_source);
    // This is possibly an error
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);

    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(0, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
}

TEST_F(ChargerTest, EnableDisableSourceDisable1) {
    constexpr EnableDisableSource sourceA{Enable_source::CSMS, Enable_state::Unassigned, 100};
    constexpr EnableDisableSource sourceB{Enable_source::FirmwareUpdate, Enable_state::Disable, 100};

    // disable from default state

    EXPECT_TRUE(charger->enable_disable(0, sourceA));
    auto last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, default_source);
    // This is possibly an error
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);

    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(0, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(1, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    // disable -> disable so no event
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);
}

TEST_F(ChargerTest, EnableDisableSourceDisableEnable) {
    constexpr EnableDisableSource sourceA{Enable_source::CSMS, Enable_state::Unassigned, 100};
    constexpr EnableDisableSource sourceB{Enable_source::FirmwareUpdate, Enable_state::Disable, 100};
    constexpr EnableDisableSource sourceC{Enable_source::LocalAPI, Enable_state::Enable, 90};

    // default state
    EXPECT_TRUE(charger->enable_disable(0, sourceA));
    auto last_source = charger->get_last_enable_disable_source();
    // Unassigned updates do not change the result from get_last_enable_disable_source()
    EXPECT_EQ(last_source, default_source);
    // This is possibly an error
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);

    // disable 0
    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(0, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    // disable 1
    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(1, sourceB));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceB);
    // no event: disable -> disable
    EXPECT_EQ(last_event, default_event);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    // enable 0
    reset_last_event();
    EXPECT_TRUE(charger->enable_disable(0, sourceC));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceC);
    EXPECT_EQ(last_event, SessionEventEnum::Enabled);
    // remains disabled because the enable was on connector 0
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    // enable 1
    reset_last_event();
    EXPECT_TRUE(charger->enable_disable(1, sourceC));
    last_source = charger->get_last_enable_disable_source();
    EXPECT_EQ(last_source, sourceC);
    // enable->enable hence no event
    EXPECT_EQ(last_event, default_event);
    // updated because not connector 0
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
}

// tests for cancel_transaction() / authorize() interaction
TEST_F(ChargerTest, DelayedAuthorizeAfterCancelTransactionIsIgnored) {
    auto& ctx = charger->get_shared_context();

    // Simulate an active charging session
    ctx.flag_transaction_active = true;
    ctx.session_active = true;
    ctx.flag_authorized = true;

    // External cancellation (e.g. OCPP RemoteStop)
    types::evse_manager::StopTransactionRequest stop_request;
    stop_request.reason = types::evse_manager::StopTransactionReason::Remote;
    EXPECT_TRUE(charger->cancel_transaction(stop_request));

    EXPECT_FALSE(ctx.flag_authorized);
    EXPECT_TRUE(ctx.flag_externally_cancelled);

    // Delayed authorization response arrives after the cancellation
    types::authorization::ProvidedIdToken token;
    token.id_token.value = "DELAYED_TOKEN";
    token.id_token.type = types::authorization::IdTokenType::Central;
    token.authorization_type = types::authorization::AuthorizationType::OCPP;

    types::authorization::ValidationResult validation_result;
    validation_result.authorization_status = types::authorization::AuthorizationStatus::Accepted;

    EXPECT_FALSE(charger->authorize(true, token, validation_result));

    // The delayed response must not restore authorization
    EXPECT_FALSE(ctx.flag_authorized);
    EXPECT_TRUE(ctx.flag_externally_cancelled);
}

TEST_F(ChargerTest, AuthorizeWhileDisableRequestedIsIgnored) {
    auto& ctx = charger->get_shared_context();
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    ctx.session_active = true;
    ctx.flag_ev_plugged_in = true;
    ctx.flag_disable_requested = true;

    types::authorization::ProvidedIdToken token;
    token.id_token.value = "TOKEN";
    token.id_token.type = types::authorization::IdTokenType::ISO14443;
    token.authorization_type = types::authorization::AuthorizationType::RFID;
    types::authorization::ValidationResult validation_result;
    validation_result.authorization_status = types::authorization::AuthorizationStatus::Accepted;

    EXPECT_FALSE(charger->authorize(true, token, validation_result));
    EXPECT_FALSE(ctx.flag_authorized);
}

TEST_F(ChargerTest, AuthorizeAppliesToken) {
    auto& ctx = charger->get_shared_context();
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    ctx.session_active = true;
    ctx.flag_ev_plugged_in = true;

    types::authorization::ProvidedIdToken token;
    token.id_token.value = "TOKEN";
    token.id_token.type = types::authorization::IdTokenType::ISO14443;
    token.authorization_type = types::authorization::AuthorizationType::RFID;
    types::authorization::ValidationResult validation_result;
    validation_result.authorization_status = types::authorization::AuthorizationStatus::Accepted;

    reset_last_event();
    EXPECT_TRUE(charger->authorize(true, token, validation_result));
    EXPECT_TRUE(ctx.flag_authorized);
    EXPECT_EQ(last_event, SessionEventEnum::Authorized);
}

// Test that disabling while a transaction is active goes through the proper
// StoppingCharging->Finished->Disabled sequence instead of jumping directly.
TEST_F(ChargerTest, DisableDuringActiveTransaction) {
    constexpr EnableDisableSource disable_source{Enable_source::CSMS, Enable_state::Disable, 100};

    auto& ctx = charger->get_shared_context();

    // Simulate an active charging session with contactors closed
    ctx.current_state = Charger::EvseState::Charging;
    ctx.flag_transaction_active = true;
    ctx.session_active = true;
    ctx.flag_authorized = true;
    ctx.contactor_open = false;

    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(1, disable_source));

    // enable_disable calls run_state_machine synchronously: Charging->StoppingCharging.
    // Must NOT immediately jump to Disabled — session needs proper teardown.
    EXPECT_EQ(ctx.current_state, Charger::EvseState::StoppingCharging);
    EXPECT_TRUE(charger->flag_disable_requested());
    EXPECT_EQ(ctx.last_stop_transaction_reason, StopTransactionReason::EVSEDisabled);

    // Simulate relay opening and transaction already stopped
    ctx.contactor_open = true;
    ctx.flag_transaction_active = false;

    // State machine: StoppingCharging->Finished->Disabled (all in one loop)
    reset_last_event();
    charger->run_state_machine();
    EXPECT_EQ(ctx.current_state, Charger::EvseState::Disabled);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
}

// Test that disabling while in WaitingForAuthentication (no transaction yet)
// ends the session and transitions to Disabled without going through StoppingCharging.
TEST_F(ChargerTest, DisableDuringWaitingForAuthentication) {
    constexpr EnableDisableSource disable_source{Enable_source::CSMS, Enable_state::Disable, 100};

    auto& ctx = charger->get_shared_context();

    // Simulate EV plugged in, waiting for auth — no transaction started yet
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    ctx.session_active = true;
    ctx.flag_ev_plugged_in = true;
    ctx.flag_transaction_active = false;
    ctx.flag_authorized = false;

    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(1, disable_source));

    // run_state_machine is called synchronously inside enable_disable, so by
    // the time enable_disable returns the state machine has already driven
    // WaitingForAuthentication -> Finished -> Disabled.
    EXPECT_EQ(ctx.current_state, Charger::EvseState::Disabled);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
}

// Test that disabling while in Idle (no session) immediately transitions to Disabled
TEST_F(ChargerTest, DisableDuringIdle) {
    constexpr EnableDisableSource disable_source{Enable_source::CSMS, Enable_state::Disable, 100};

    auto& ctx = charger->get_shared_context();

    // Simulate EV plugged in, no session active
    ctx.current_state = Charger::EvseState::Idle;
    ctx.session_active = false;
    ctx.flag_ev_plugged_in = true;
    ctx.flag_transaction_active = false;
    ctx.flag_authorized = false;

    reset_last_event();
    EXPECT_FALSE(charger->enable_disable(1, disable_source));

    // Must immediately transition to Disabled
    EXPECT_EQ(ctx.current_state, Charger::EvseState::Disabled);
    EXPECT_EQ(last_event, SessionEventEnum::Disabled);
}

// ----------------------------------------------------------------------------
// tests for dlink_error()
// A D-LINK_ERROR normally restarts SLAC matching according to the ISO 15118-3
// error recovery sequence ([V2G3-M07-05]): CP X1 at once; during the session
// setup the state machine then holds X1 until the node left the logical network
// and applies E/F for T_step_EF (T_step_X1 -> T_step_EF); in the charging loop
// or while stopping it starts the configured reinitialization instead.
// When the session is being stopped for good or is already finished, the
// D-LINK_ERROR is just the consequence of the HLC session shutting down and
// matching must NOT be restarted, so the session can end in
// StoppingCharging -> Finished.

struct ChargerDlinkErrorTest : public ChargerTest {
    // never dereferenced: the IECStateMachine used here is the no-op stub below
    std::unique_ptr<evse_board_supportIntf> bsp_if;

    void SetUp() override {
        charger_bsp = std::make_unique<IECStateMachine>(bsp_if, true, false, false, 0);
        ChargerTest::SetUp();
    }

    void setup_hlc_session_in(Charger::EvseState state) {
        auto& ctx = charger->get_shared_context();
        ctx.current_state = state;
        ctx.pwm_running = true;
        ctx.hlc_charging_active = true;
        ctx.flag_transaction_active = true;
        ctx.flag_authorized = true;
        ctx.flag_ev_plugged_in = true;
        ctx.connector_enabled = true;
        ctx.session_active = true;
        charger->get_hlc_use_5percent_current_session() = true;
    }
};

TEST_F(ChargerDlinkErrorTest, NoMatchingRestartWhenStoppingDeauthorized) {
    // Transaction stopped on request during cable check: auth is withdrawn and the
    // charger is in StoppingCharging when the dying HLC session reports D-LINK_ERROR
    setup_hlc_session_in(Charger::EvseState::StoppingCharging);
    auto& ctx = charger->get_shared_context();
    ctx.flag_authorized = false;

    charger->dlink_error();

    // Matching must not be restarted; PWM is switched off so the state machine can
    // proceed to Finished
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_FALSE(ctx.pwm_running);
}

TEST_F(ChargerDlinkErrorTest, NoMatchingRestartWhenStoppingWithoutTransaction) {
    setup_hlc_session_in(Charger::EvseState::StoppingCharging);
    auto& ctx = charger->get_shared_context();
    ctx.flag_transaction_active = false;

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_FALSE(ctx.pwm_running);
}

TEST_F(ChargerDlinkErrorTest, NoMatchingRestartWhenStoppingForDisable) {
    setup_hlc_session_in(Charger::EvseState::StoppingCharging);
    auto& ctx = charger->get_shared_context();
    ctx.flag_disable_requested = true;

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_FALSE(ctx.pwm_running);
}

TEST_F(ChargerDlinkErrorTest, NoMatchingRestartWhenFinished) {
    // The EV may drop to state B quickly after a requested stop, in which case the
    // charger reaches Finished (with PWM still running) before the dying HLC session
    // reports D-LINK_ERROR. This must not resurrect the finished session.
    setup_hlc_session_in(Charger::EvseState::Finished);
    auto& ctx = charger->get_shared_context();
    ctx.flag_transaction_active = false;
    ctx.flag_authorized = false;

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);
    EXPECT_FALSE(ctx.pwm_running);
}

TEST_F(ChargerDlinkErrorTest, MatchingRestartDuringActiveSession) {
    // A D-LINK_ERROR during the session setup (e.g. a FAILED response of the HLC
    // stack with the transaction still running) switches CP to X1 at once and runs
    // the ISO 15118-3 error sequence: X1 until the node left the logical network,
    // then E/F for T_step_EF ([V2G3-M07-05]..[V2G3-M07-08]), back to
    // WaitingForAuthentication -- not the configured reinitialization, whose
    // duration is not bound to T_step_EF.
    setup_hlc_session_in(Charger::EvseState::PrepareCharging);
    charger->get_shared_context().flag_ev_plugged_in = true;
    int slac_resets{0};
    charger->signal_slac_reset.connect([&slac_resets] { ++slac_resets; });

    charger->dlink_error();

    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(charger->get_shared_context().pwm_running);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    const auto& internal = charger->get_internal_context();
    EXPECT_TRUE(internal.t_step_X1_until_unmatched);
    EXPECT_EQ(internal.t_step_EF_return_state, Charger::EvseState::WaitingForAuthentication);
    EXPECT_EQ(internal.t_step_EF_return_pwm, 0.);

    charger->run_state_machine();

    // X1 is held for the node to leave the network (TP_match_leave) before E/F.
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    EXPECT_EQ(slac_resets, 1);
}

TEST_F(ChargerDlinkErrorTest, DcLinkErrorStopsPowerBeforeReinitStopWait) {
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    std::vector<SessionEventEnum> events;
    charger->signal_simple_event.connect([&events](SessionEventEnum event) { events.push_back(event); });
    int dc_supply_off_calls = 0;
    int hlc_stop_calls = 0;
    charger->signal_dc_supply_off.connect([&] { ++dc_supply_off_calls; });
    charger->signal_hlc_stop_charging.connect([&] { ++hlc_stop_calls; });

    charger->dlink_error();

    EXPECT_EQ(dc_supply_off_calls, 1);
    EXPECT_EQ(hlc_stop_calls, 0);
    EXPECT_FALSE(charger->get_shared_context().hlc_charging_active);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(charger->get_shared_context().stopping_charging_target_state, Charger::EvseState::Reinit);
    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit}));
}

TEST_F(ChargerDlinkErrorTest, DcLinkErrorDuringPauseDoesNotStopOverDeadHlcLink) {
    setup_hlc_session_in(Charger::EvseState::ChargingPausedEV);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    std::vector<SessionEventEnum> events;
    charger->signal_simple_event.connect([&events](SessionEventEnum event) { events.push_back(event); });
    int dc_supply_off_calls = 0;
    int hlc_stop_calls = 0;
    charger->signal_dc_supply_off.connect([&] { ++dc_supply_off_calls; });
    charger->signal_hlc_stop_charging.connect([&] { ++hlc_stop_calls; });

    charger->dlink_error();

    EXPECT_EQ(dc_supply_off_calls, 0);
    EXPECT_EQ(hlc_stop_calls, 0);
    EXPECT_FALSE(charger->get_shared_context().hlc_charging_active);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(charger->get_shared_context().stopping_charging_target_state, Charger::EvseState::Reinit);
    EXPECT_EQ(events, (std::vector<SessionEventEnum>{SessionEventEnum::Reinit}));
}

TEST_F(ChargerDlinkErrorTest, DcLinkErrorDuringResumableStopCutsPowerWithoutExtendingTimeout) {
    setup_hlc_session_in(Charger::EvseState::StoppingCharging);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    auto& context = charger->get_shared_context();
    context.flag_paused_by_evse = true;
    int dc_supply_off_calls = 0;
    int hlc_stop_calls = 0;
    charger->signal_dc_supply_off.connect([&] { ++dc_supply_off_calls; });
    charger->signal_hlc_stop_charging.connect([&] { ++hlc_stop_calls; });
    auto& internal = charger->get_internal_context();
    internal.stopping_charging_timeout_ms = 10000;
    internal.current_state_started = std::chrono::system_clock::now() - std::chrono::seconds(1);
    const auto stop_started = internal.current_state_started;

    charger->dlink_error();

    EXPECT_EQ(dc_supply_off_calls, 1);
    EXPECT_EQ(hlc_stop_calls, 0);
    EXPECT_FALSE(context.hlc_charging_active);
    EXPECT_EQ(context.stopping_charging_target_state, Charger::EvseState::Reinit);
    EXPECT_EQ(internal.stopping_charging_timeout_ms, 10000);
    EXPECT_EQ(internal.current_state_started, stop_started);
}

TEST_F(ChargerDlinkErrorTest, DcLinkErrorEndsSessionWhenConfiguredReinitIsUnsupported) {
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->configure_reinit(Charger::ChargeMode::DC, 100);
    charger->get_config_context().reinit_method = ReinitStateEnum::CPStateE;
    charger->set_supports_cp_state_E(false);
    int dc_supply_off_calls = 0;
    charger->signal_dc_supply_off.connect([&] { ++dc_supply_off_calls; });

    charger->dlink_error();

    EXPECT_EQ(dc_supply_off_calls, 1);
    EXPECT_FALSE(charger->get_shared_context().hlc_charging_active);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(charger->get_shared_context().stopping_charging_target_state, Charger::EvseState::Finished);
}

TEST_F(ChargerDlinkErrorTest, MatchingRestartWhileWaitingForAuthentication) {
    // Same sequence when the HLC session fails before the charger left WaitingForAuthentication.
    setup_hlc_session_in(Charger::EvseState::WaitingForAuthentication);

    charger->dlink_error();

    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    EXPECT_TRUE(charger->get_internal_context().t_step_X1_until_unmatched);
    EXPECT_EQ(charger->get_internal_context().t_step_EF_return_state, Charger::EvseState::WaitingForAuthentication);
}

TEST_F(ChargerDlinkErrorTest, MatchingRestartWhenStoppingToPause) {
    // StoppingCharging is also a transit state for EVSE-initiated pause: the session
    // continues afterwards, so the error recovery must still restart matching
    setup_hlc_session_in(Charger::EvseState::StoppingCharging);
    charger->configure_reinit(Charger::ChargeMode::AC, 100);
    auto& ctx = charger->get_shared_context();
    ctx.flag_paused_by_evse = true;
    ctx.contactor_open = true;

    charger->dlink_error();

    // A pause continues the session: X1 at once, then the reinit sequence (the
    // energy transfer is stopped first; the T_step_X1/T_step_EF sequence is for
    // the session setup states).
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(ctx.pwm_running);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(ctx.stopping_charging_target_state, Charger::EvseState::Reinit);

    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
}

// ----------------------------------------------------------------------------
// An EVSE-initiated HLC pause that is lifted resumes in PrepareCharging and restarts SLAC. Not when the
// pause is lifted by the unplug itself: the CP event's facts (flag_ev_plugged_in) are applied before the
// state machine runs, so the pass sees the EV gone and stops instead. Bench-found on MCS, where the
// resume restarted the data link on an empty wire and spent its whole restart budget there.

struct ChargerEvsePauseTest : public ChargerDlinkErrorTest {
    int slac_starts{0};

    /// Settled in ChargingPausedEVSE on an EVSE-initiated pause that is still held by NoEnergy.
    void setup_held_evse_pause() {
        setup_hlc_session_in(Charger::EvseState::ChargingPausedEVSE);
        auto& ctx = charger->get_shared_context();
        ctx.flag_ev_plugged_in = true;
        ctx.hlc_session_paused_by_evse = true;
        ctx.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Terminate;
        charger->signal_slac_start.connect([this] { ++slac_starts; });
        charger->run_state_machine();
        ASSERT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
        slac_starts = 0;
    }

    /// Energy is back: the next pass resumes, unless the EV is gone.
    void lift_pause() {
        // The socket caps at the cable rating, which is unset in this fixture.
        charger->get_shared_context().max_current_cable = 32.0f;
        charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
    }
};

TEST_F(ChargerEvsePauseTest, LiftedPauseResumesAndRestartsSlacWhilePluggedIn) {
    setup_held_evse_pause();
    lift_pause();

    // PowerOff only records the open contactor; the pass itself does the resuming.
    charger->process_event(CPEvent::PowerOff);

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_GE(slac_starts, 1);
}

TEST_F(ChargerEvsePauseTest, UnplugWhilePausedStopsInsteadOfResuming) {
    setup_held_evse_pause();
    lift_pause();

    charger->process_event(CPEvent::CarUnplugged);

    EXPECT_FALSE(charger->get_shared_context().flag_ev_plugged_in);
    EXPECT_NE(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_EQ(slac_starts, 0) << "no SLAC restart for a car that left";
}

// [V2G3-M07-27]: after a wake-up from an EV pause the PLC link has to be detected within T_conn_max_comm,
// else the EVSE applies E/F for T_step_EF and lets a new matching process start. The link lost during the
// sleep (reported by the matched-state link polling, dlink_established cleared) is the bench case:
// ISO 15118-5 PLCLinkStatus_003 / AC_004 re-key the tester's node while the SUT sleeps.
struct ChargerWakeupLinkTest : public ChargerDlinkErrorTest {
    /// Settled in ChargingPausedEV after an EV pause (PWM off), the link state as given.
    void setup_ev_pause(bool link_established) {
        setup_hlc_session_in(Charger::EvseState::ChargingPausedEV);
        auto& ctx = charger->get_shared_context();
        ctx.flag_ev_plugged_in = true;
        ctx.pwm_running = false;
        ctx.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Pause;
        ctx.dlink_established = link_established;
    }

    /// The EV wakes the EVSE (the reconnect path arms the same watchdog as the BCB toggle).
    void wake_up() {
        charger->get_internal_context().hlc_session_restarted_by_ev = true;
        charger->run_state_machine();
        ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    }

    void expire_watchdog() {
        charger->get_internal_context().wakeup_link_deadline =
            std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
        charger->run_state_machine();
    }
};

TEST_F(ChargerWakeupLinkTest, NoLinkAfterWakeupRunsErrorSequenceWhenTConnMaxCommExpires) {
    setup_ev_pause(/*link_established=*/false);
    wake_up();
    ASSERT_TRUE(charger->get_internal_context().wakeup_link_deadline.has_value());

    // Still inside T_conn_max_comm: waiting for the link in PrepareCharging.
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    expire_watchdog();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
    EXPECT_FALSE(charger->get_internal_context().wakeup_link_deadline.has_value());
    EXPECT_EQ(charger->get_internal_context().t_step_EF_return_state, Charger::EvseState::PrepareCharging);
    EXPECT_GT(charger->get_internal_context().t_step_EF_return_pwm, 0.f) << "5 percent again after the E/F step";
}

// [V2G3-M07-27] holds for every duty cycle: an X1 / nominal PWM session (no 5 percent, e.g. a dc100 AC charger)
// gets the E/F step as well, although [V2G3-A09-13] rules out a SLAC retry after a failed matching there.
TEST_F(ChargerWakeupLinkTest, NoLinkAfterWakeupAtNominalPwmStillRunsTheEfStep) {
    setup_ev_pause(/*link_established=*/false);
    charger->get_hlc_use_5percent_current_session() = false;
    int slac_resets{0};
    charger->signal_slac_reset.connect([&slac_resets] { ++slac_resets; });
    wake_up();

    expire_watchdog();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
    EXPECT_EQ(charger->get_internal_context().t_step_EF_return_state, Charger::EvseState::PrepareCharging);
    EXPECT_EQ(charger->get_internal_context().t_step_EF_return_pwm, 0.f) << "nominal PWM after the E/F step";
    EXPECT_EQ(slac_resets, 1) << "the E/F step lets a new matching process start";
}

TEST_F(ChargerWakeupLinkTest, LeavingPrepareChargingDisarmsTheWatchdog) {
    setup_ev_pause(/*link_established=*/false);
    charger->get_hlc_use_5percent_current_session() = false;
    wake_up();
    ASSERT_TRUE(charger->get_internal_context().wakeup_link_deadline.has_value());

    // The EV charges basic at nominal PWM without a PLC link, past T_conn_max_comm.
    charger->get_shared_context().current_state = Charger::EvseState::Charging;
    charger->get_internal_context().wakeup_link_deadline =
        std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    charger->run_state_machine();
    EXPECT_FALSE(charger->get_internal_context().wakeup_link_deadline.has_value());

    // A later PrepareCharging, e.g. after an EVSE pause, follows no wake-up: no E/F step.
    charger->get_shared_context().current_state = Charger::EvseState::PrepareCharging;
    charger->run_state_machine();
    EXPECT_NE(charger->current_state(), Charger::EvseState::T_step_EF);
}

// An EV that toggles B->C->B once more while it waits for the link passes through ChargingPausedEVSE.
TEST_F(ChargerWakeupLinkTest, SecondToggleWithoutLinkKeepsTheWatchdog) {
    setup_ev_pause(/*link_established=*/false);
    // The socket caps at the cable rating, which is unset in this fixture.
    charger->get_shared_context().max_current_cable = 32.0f;
    charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
    wake_up();

    charger->process_event(CPEvent::CarRequestedPower);
    charger->process_event(CPEvent::CarRequestedStopPower);
    for (int i = 0; i < 5 and charger->current_state() != Charger::EvseState::PrepareCharging; ++i) {
        charger->run_state_machine();
    }
    ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(charger->get_internal_context().wakeup_link_deadline.has_value());

    expire_watchdog();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
}

TEST_F(ChargerWakeupLinkTest, LinkAfterWakeupDisarmsTheWatchdog) {
    setup_ev_pause(/*link_established=*/true);
    wake_up();

    // The link is there: PrepareCharging disarms the watchdog on its first pass and stays.
    EXPECT_FALSE(charger->get_internal_context().wakeup_link_deadline.has_value());
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

// [V2G3-M06-07]: with ac_limit_slac_init_retries (default), the 5% matching sequence (E/F, back to 5%) is
// retried C_sequ_retry = 2 times; the next timeout ends in X1 and later error routines are ignored.
TEST_F(ChargerDlinkErrorTest, SlacInitRetriesLimitedThenX1) {
    auto& ctx = charger->get_shared_context();
    charger->get_hlc_use_5percent_current_session() = true;
    int slac_resets{0};
    charger->signal_slac_reset.connect([&slac_resets] { ++slac_resets; });

    for (int retry = 0; retry < 2; retry++) {
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->request_error_sequence();
        EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
        EXPECT_TRUE(charger->get_hlc_use_5percent_current_session()) << "retry " << retry << " returns to 5%";
        EXPECT_EQ(slac_resets, retry + 1) << "every E/F resets SLAC";
    }

    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->request_error_sequence();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session()) << "last timeout returns to X1";
    EXPECT_EQ(slac_resets, 3);

    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->request_error_sequence();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_EQ(slac_resets, 3) << "no SLAC reset once the retries are exhausted";
}

TEST_F(ChargerDlinkErrorTest, NoFivePercentAfterLastSlacRetry) {
    // The final T_step_EF returns to WaitingForAuthentication, whose initialization must keep 5% off
    auto& ctx = charger->get_shared_context();
    auto& cfg = charger->get_config_context();
    cfg.ac_hlc_enabled = true;
    cfg.ac_hlc_use_5percent = true;
    cfg.sleep_before_enabling_pwm_hlc_mode_ms = 0;
    ctx.flag_ev_plugged_in = true;
    charger->get_hlc_use_5percent_current_session() = true;

    for (int timeout = 0; timeout < 3; timeout++) {
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->request_error_sequence();
    }
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerDlinkErrorTest, FivePercentAfterEarlierSlacRetry) {
    auto& ctx = charger->get_shared_context();
    auto& cfg = charger->get_config_context();
    cfg.ac_hlc_enabled = true;
    cfg.ac_hlc_use_5percent = true;
    cfg.sleep_before_enabling_pwm_hlc_mode_ms = 0;
    ctx.flag_ev_plugged_in = true;
    charger->get_hlc_use_5percent_current_session() = true;

    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->request_error_sequence();
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->run_state_machine();

    EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerDlinkErrorTest, NoSlacRetryWithNominalPwm) {
    // [V2G3-A09-13]: with nominal PWM the EVSE considers that no SLAC will be performed. SLAC is not reset
    // either: it is not relaunched before the next plug-in.
    auto& ctx = charger->get_shared_context();
    charger->get_hlc_use_5percent_current_session() = false;
    ctx.current_state = Charger::EvseState::PrepareCharging;
    ctx.pwm_running = true;
    int slac_resets{0};
    charger->signal_slac_reset.connect([&slac_resets] { ++slac_resets; });

    charger->request_error_sequence();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(ctx.pwm_running) << "the PWM stays as it is";
    EXPECT_EQ(slac_resets, 0);
}

// A PnC authorization in a 5% session whose EV never starts the charging loop: the end of the data link switches
// to nominal PWM for basic charging with the authorization kept (ISO 15118-3 6.4.2.1, 7.5.2), instead of a return to
// WaitingForAuthentication.
struct ChargerPncWithoutChargingLoopTest : public ChargerDlinkErrorTest {
    void setup_pnc_authorized_waiting_for_charging_loop() {
        auto& ctx = charger->get_shared_context();
        auto& cfg = charger->get_config_context();
        cfg.charge_mode = Charger::ChargeMode::AC;
        cfg.ac_hlc_enabled = true;
        cfg.ac_hlc_use_5percent = true;
        setup_hlc_session_in(Charger::EvseState::WaitingForAuthentication);
        ctx.authorized_pnc = true;
        ctx.hlc_charging_active = false;
        ctx.flag_ev_plugged_in = true;
    }
};

TEST_F(ChargerPncWithoutChargingLoopTest, DlinkErrorFallsBackToNominalThroughX1AndEF) {
    setup_pnc_authorized_waiting_for_charging_loop();
    auto& ctx = charger->get_shared_context();
    auto& ictx = charger->get_internal_context();

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    EXPECT_TRUE(ictx.t_step_X1_until_unmatched) << "[V2G3-M07-05]: X1 first, E/F once unmatched";
    EXPECT_EQ(ictx.t_step_EF_return_state, Charger::EvseState::PrepareCharging);
    EXPECT_EQ(ictx.t_step_EF_return_pwm, 0.) << "nominal PWM is enabled by PrepareCharging";
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
    EXPECT_TRUE(ctx.flag_authorized) << "the PnC authorization is kept";
    EXPECT_TRUE(ctx.flag_transaction_active);
}

TEST_F(ChargerPncWithoutChargingLoopTest, TerminateFallsBackToNominalThroughEF) {
    setup_pnc_authorized_waiting_for_charging_loop();
    auto& ctx = charger->get_shared_context();
    auto& ictx = charger->get_internal_context();
    ctx.hlc_charging_terminate_pause = Charger::HlcTerminatePause::Terminate;

    EXPECT_FALSE(charger->dlink_terminate()) << "a clean terminate, not a link loss";

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
    EXPECT_EQ(ictx.t_step_EF_return_state, Charger::EvseState::PrepareCharging);
    EXPECT_EQ(ictx.t_step_EF_return_pwm, 0.) << "nominal PWM is enabled by PrepareCharging";
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
    EXPECT_TRUE(ctx.flag_authorized) << "the PnC authorization is kept";
}

// Outside the PnC fallback, a D-LINK_ERROR on 5 percent during session setup runs the generic -3 sequence and returns
// to WaitingForAuthentication: X2 -> X1 -> E/F -> X1/X2 [V2G3-M07-05], Unmatched within X1 [V2G3-M07-06], E/F once
// Unmatched [V2G3-M07-07] for at least T_step_EF [V2G3-M07-08], then X1/X2 ready for matching [V2G3-M07-09].
TEST_F(ChargerPncWithoutChargingLoopTest, DlinkErrorAfterChargingLoopRunsGenericX1AndEF) {
    setup_pnc_authorized_waiting_for_charging_loop();
    auto& ctx = charger->get_shared_context();
    auto& ictx = charger->get_internal_context();
    ctx.current_state = Charger::EvseState::PrepareCharging;
    ctx.hlc_charging_active = true;

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1) << "[V2G3-M07-05]";
    EXPECT_TRUE(ictx.t_step_X1_until_unmatched) << "[V2G3-M07-06], [V2G3-M07-07]";
    EXPECT_EQ(ictx.t_step_EF_return_state, Charger::EvseState::WaitingForAuthentication)
        << "the charging loop started: no PnC fallback to PrepareCharging";
}

TEST_F(ChargerPncWithoutChargingLoopTest, EimDlinkErrorRunsGenericX1AndEF) {
    setup_pnc_authorized_waiting_for_charging_loop();
    auto& ctx = charger->get_shared_context();
    auto& ictx = charger->get_internal_context();
    ctx.authorized_pnc = false;

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1) << "[V2G3-M07-05]";
    EXPECT_TRUE(ictx.t_step_X1_until_unmatched) << "[V2G3-M07-06], [V2G3-M07-07]";
    EXPECT_EQ(ictx.t_step_EF_return_state, Charger::EvseState::WaitingForAuthentication)
        << "EIM: no PnC fallback to PrepareCharging";
}

// A PnC authorization in WaitingForAuthentication before the EV started the charging loop
struct ChargerPncAuthorizationTest : public ChargerDlinkErrorTest {
    void setup_plugged_in(bool use_5percent) {
        auto& ctx = charger->get_shared_context();
        auto& cfg = charger->get_config_context();
        cfg.charge_mode = Charger::ChargeMode::AC;
        cfg.ac_hlc_enabled = true;
        cfg.ac_hlc_use_5percent = use_5percent;
        cfg.sleep_before_enabling_pwm_hlc_mode_ms = 0;
        ctx.flag_ev_plugged_in = true;
        ctx.max_current_cable = 32.0f;
        ctx.session_active = true;
        ctx.flag_authorized = false;
        ctx.flag_transaction_active = true;
        ctx.hlc_charging_active = false;
    }

    void authorize_pnc() {
        auto& ctx = charger->get_shared_context();
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->run_state_machine();
        ctx.flag_authorized = true;
        ctx.authorized_pnc = true;
        charger->run_state_machine();
    }
};

TEST_F(ChargerPncAuthorizationTest, FivePercentKeptUntilDataLinkEnds) {
    setup_plugged_in(true);

    authorize_pnc();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerPncAuthorizationTest, X1WithoutDataLinkGoesToNominalPwm) {
    setup_plugged_in(false);

    authorize_pnc();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerPncAuthorizationTest, X1StartKeptUntilDataLinkEnds) {
    // Figures 4 and 6 of ISO15118-3, branch a): X1 until V2G setup finished
    setup_plugged_in(false);
    charger->set_dlink_ready(true);

    authorize_pnc();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerPncAuthorizationTest, X1StartDlinkErrorFallsBackToNominalThroughEF) {
    setup_plugged_in(false);
    charger->set_dlink_ready(true);
    authorize_pnc();
    auto& ictx = charger->get_internal_context();

    charger->dlink_error();

    // [V2G3-M07-04]: X1 -> E/F -> X1/X2
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    EXPECT_TRUE(ictx.t_step_X1_until_unmatched);
    EXPECT_EQ(ictx.t_step_EF_return_state, Charger::EvseState::PrepareCharging);
    EXPECT_EQ(ictx.t_step_EF_return_pwm, 0.);
    EXPECT_TRUE(charger->get_shared_context().flag_authorized);
}

TEST_F(ChargerPncAuthorizationTest, X1StartTerminateFallsBackToNominal) {
    setup_plugged_in(false);
    charger->set_dlink_ready(true);
    authorize_pnc();

    EXPECT_FALSE(charger->dlink_terminate());

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
    EXPECT_EQ(charger->get_internal_context().t_step_EF_return_state, Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(charger->get_shared_context().flag_authorized);
}

TEST_F(ChargerPncAuthorizationTest, NominalPwmAfterLastSlacRetry) {
    // The last matching retry ends 5 percent for the session ([V2G3-M06-07]): no data link end follows
    setup_plugged_in(true);
    charger->get_hlc_use_5percent_current_session() = true;
    auto& ctx = charger->get_shared_context();
    for (int timeout = 0; timeout < 3; timeout++) {
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->request_error_sequence();
    }

    authorize_pnc();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
}

// ac_enforce_hlc keeps 5% on after an EIM, unless the matching retries are exhausted before any HLC session was
// set up: then the session ends in nominal PWM like without the option
struct ChargerEnforceHlcTest : public ChargerDlinkErrorTest {
    void setup_eim_in_waiting_for_authentication() {
        auto& ctx = charger->get_shared_context();
        auto& cfg = charger->get_config_context();
        cfg.ac_hlc_enabled = true;
        cfg.ac_hlc_use_5percent = true;
        cfg.ac_enforce_hlc = true;
        cfg.sleep_before_enabling_pwm_hlc_mode_ms = 0;
        ctx.flag_ev_plugged_in = true;
        ctx.max_current_cable = 32.0f;
        // The initialization starts a session, which clears the authorization, unless one is active
        ctx.session_active = true;
        ctx.flag_authorized = true;
        ctx.authorized_pnc = false;
        ctx.flag_transaction_active = true;
        charger->get_hlc_use_5percent_current_session() = true;
    }

    void slac_init_timeouts(int count) {
        auto& ctx = charger->get_shared_context();
        for (int timeout = 0; timeout < count; timeout++) {
            ctx.current_state = Charger::EvseState::WaitingForAuthentication;
            charger->request_error_sequence();
        }
    }

    void authorize() {
        charger->get_shared_context().current_state = Charger::EvseState::WaitingForAuthentication;
        charger->run_state_machine();
    }
};

TEST_F(ChargerEnforceHlcTest, FivePercentKeptAfterEim) {
    setup_eim_in_waiting_for_authentication();
    slac_init_timeouts(1);

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerEnforceHlcTest, NominalPwmAfterLastSlacRetry) {
    setup_eim_in_waiting_for_authentication();
    slac_init_timeouts(3);

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_FALSE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerEnforceHlcTest, FivePercentKeptAfterEimWhenMatched) {
    // A match resets the count, so a later EIM in a session that matched keeps 5%
    setup_eim_in_waiting_for_authentication();
    slac_init_timeouts(2);
    charger->set_slac_matched(true);
    charger->set_slac_matched(false);
    slac_init_timeouts(1);

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
}

TEST_F(ChargerDlinkErrorTest, SlacRetryWithNominalPwmWhenNotLimited) {
    auto& ctx = charger->get_shared_context();
    charger->get_config_context().ac_limit_slac_init_retries = false;
    charger->get_hlc_use_5percent_current_session() = false;
    ctx.current_state = Charger::EvseState::PrepareCharging;

    charger->request_error_sequence();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
}

TEST_F(ChargerDlinkErrorTest, SlacInitRetriesUnlimitedWhenNotLimited) {
    auto& ctx = charger->get_shared_context();
    charger->get_config_context().ac_limit_slac_init_retries = false;
    charger->get_hlc_use_5percent_current_session() = true;

    for (int retry = 0; retry < 5; retry++) {
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->request_error_sequence();
        EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
        EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
    }
}

TEST_F(ChargerDlinkErrorTest, SlacMatchResetsRetryCount) {
    auto& ctx = charger->get_shared_context();
    charger->get_hlc_use_5percent_current_session() = true;

    for (int retry = 0; retry < 4; retry++) {
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->request_error_sequence();
        charger->set_slac_matched(true);
        charger->set_slac_matched(false);
        EXPECT_TRUE(charger->get_hlc_use_5percent_current_session());
    }
}

TEST_F(ChargerDlinkErrorTest, NoMatchingRestartWithNominalPwm) {
    // [V2G3-M07-12]: in nominal PWM mode (AC with HLC on nominal duty cycle), basic
    // charging continues and matching is not restarted on a D-LINK_ERROR
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->get_hlc_use_5percent_current_session() = false;

    charger->dlink_error();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
}

// request_error_sequence() is the SLAC module's error routine. Without an established data link, e.g. after
// TT_EVSE_SLAC_init expired, the EVSE goes to E/F directly ([V2G3-M06-07]). After a lost data link it goes through X1
// first and leaves the network there ([V2G3-M07-05..07]).
TEST_F(ChargerDlinkErrorTest, ErrorRoutineWithoutDataLinkGoesToStepEF) {
    auto& ctx = charger->get_shared_context();
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->get_hlc_use_5percent_current_session() = true;

    charger->request_error_sequence();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
}

// [V2G3-M07-08]: state F lasts at least T_step_EF (4 s) on the CP line. The BSP shows F later than it returns to
// X1, so T_step_EF holds F for T_step_EF plus a margin (200 ms) before the X1 pause.
TEST_F(ChargerDlinkErrorTest, StepEfHoldsStateFBeyondTStepEf) {
    constexpr int t_step_ef_ms = 4000;
    constexpr int margin_ms = 200;
    auto& ctx = charger->get_shared_context();
    ctx.flag_ev_plugged_in = true;
    charger->get_internal_context().t_step_EF_return_state = Charger::EvseState::WaitingForAuthentication;
    charger->current_state(Charger::EvseState::T_step_EF);
    charger->run_state_machine();
    ASSERT_EQ(observed_cp_state_commands, std::vector<std::string>{"F"});

    const auto in_state_for = [this](int ms) {
        charger->get_internal_context().current_state_started =
            std::chrono::system_clock::now() - std::chrono::milliseconds(ms);
        charger->run_state_machine();
    };
    in_state_for(t_step_ef_ms + margin_ms / 2);
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"F"}) << "F still held after exactly T_step_EF";

    in_state_for(t_step_ef_ms + margin_ms);
    EXPECT_EQ(observed_cp_state_commands, (std::vector<std::string>{"F", "X1"})) << "X1 pause after the margin";
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
}

TEST_F(ChargerDlinkErrorTest, ErrorRoutineAfterLostDataLinkGoesThroughX1) {
    auto& ctx = charger->get_shared_context();
    ctx.current_state = Charger::EvseState::WaitingForAuthentication;
    charger->get_hlc_use_5percent_current_session() = true;
    charger->set_dlink_ready(true);
    charger->set_dlink_ready(false);

    charger->request_error_sequence();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    EXPECT_FALSE(ctx.dlink_established);
}

TEST_F(ChargerDlinkErrorTest, ErrorRoutineAfterHlcDlinkErrorGoesToStepEF) {
    // The HLC D-LINK_ERROR runs the X1 / E/F sequence itself: an error routine arriving during it changes
    // nothing, one after it is a new matching failure without a data link and goes to E/F directly.
    setup_hlc_session_in(Charger::EvseState::WaitingForAuthentication);
    charger->set_dlink_ready(true);

    charger->dlink_error();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
    charger->request_error_sequence();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);

    charger->current_state(Charger::EvseState::WaitingForAuthentication); // the sequence ended
    charger->request_error_sequence();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
}

// A link lost during an EV pause: the error routine meets a state it does not act in and no HLC session is left to
// report the loss. The matching failure on the resume is a new one and goes to E/F directly.
TEST_F(ChargerDlinkErrorTest, ErrorRoutineIgnoredDuringPauseStillClearsDataLink) {
    auto& ctx = charger->get_shared_context();
    ctx.current_state = Charger::EvseState::ChargingPausedEV;
    charger->get_hlc_use_5percent_current_session() = true;
    charger->set_dlink_ready(true);

    charger->request_error_sequence();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEV);

    ctx.current_state = Charger::EvseState::PrepareCharging;
    charger->request_error_sequence();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
}

// A link lost while basic charging at nominal PWM is paused runs the same sequence as in PrepareCharging
// ([V2G3-M07-05]) and returns to the pause.
TEST_F(ChargerDlinkErrorTest, ErrorRoutineDuringBasicPauseAtNominalPwmGoesThroughX1) {
    for (const auto paused : {Charger::EvseState::ChargingPausedEV, Charger::EvseState::ChargingPausedEVSE}) {
        auto& ctx = charger->get_shared_context();
        charger->get_config_context().charge_mode = Charger::ChargeMode::AC;
        ctx.current_state = paused;
        ctx.hlc_charging_active = false;
        charger->get_hlc_use_5percent_current_session() = false;
        charger->set_dlink_ready(true);

        charger->request_error_sequence();

        EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);
        EXPECT_TRUE(charger->get_internal_context().t_step_X1_until_unmatched);
        EXPECT_EQ(charger->get_internal_context().t_step_EF_return_state, paused);
        EXPECT_FALSE(ctx.dlink_established);
    }
}

// CM_VALIDATE at a nominal duty cycle: the EV toggles B-C-B while the matching runs. These edges are no charge
// requests; taken as such they closed the contactor and left the charger paused, where a lost link went unnoticed
// (ISO 15118-5 TC_SECC_AC_VTB_PLCLinkStatus_006).
struct ChargerValidationToggleTest : public ChargerDlinkErrorTest {
    void setup_authorized_at_nominal_pwm() {
        auto& ctx = charger->get_shared_context();
        auto& cfg = charger->get_config_context();
        cfg.charge_mode = Charger::ChargeMode::AC;
        cfg.ac_hlc_enabled = true;
        ctx.current_state = Charger::EvseState::PrepareCharging;
        ctx.flag_ev_plugged_in = true;
        ctx.flag_transaction_active = true;
        ctx.flag_authorized = true;
        ctx.hlc_charging_active = false;
        ctx.max_current_cable = 32.0f;
        charger->get_hlc_use_5percent_current_session() = false;
        charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
        charger->run_state_machine();
        ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    }

    void bcb_toggle() {
        charger->process_event(CPEvent::CarRequestedPower);
        EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
        charger->process_event(CPEvent::CarRequestedStopPower);
        EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    }
};

TEST_F(ChargerValidationToggleTest, TogglesDuringMatchingStayInPrepareCharging) {
    setup_authorized_at_nominal_pwm();
    charger->set_matching_started(true);

    bcb_toggle();
    bcb_toggle();

    charger->set_slac_matched(true);
    charger->set_dlink_ready(true);
    charger->request_error_sequence();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::T_step_X1) << "[V2G3-M07-05]";
}

// IEC 61851-1 Table A.6 sequence 4: a state C that outlasts a toggle is a charge request, also during the matching.
TEST_F(ChargerValidationToggleTest, StateCLongerThanAToggleStartsChargingDuringMatching) {
    setup_authorized_at_nominal_pwm();
    charger->set_matching_started(true);
    charger->process_event(CPEvent::CarRequestedPower);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    charger->get_internal_context().car_requested_power_at -= std::chrono::seconds(1);
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
}

TEST_F(ChargerValidationToggleTest, StateCStartsChargingOnceMatched) {
    setup_authorized_at_nominal_pwm();
    charger->set_matching_started(true);
    charger->process_event(CPEvent::CarRequestedPower);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    charger->set_slac_matched(true);
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
}

TEST_F(ChargerValidationToggleTest, StateCWithoutMatchingStartsChargingAtOnce) {
    setup_authorized_at_nominal_pwm();

    charger->process_event(CPEvent::CarRequestedPower);

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
}

// The HLC reports the lost link while the EVSE is still in the X1 of the error sequence; the reinit it requests
// replaces T_step_X1 without running its exit. The next ordinary T_step_X1 must not inherit the link-loss handling.
TEST_F(ChargerDlinkErrorTest, LinkLossX1DoesNotOutliveReinit) {
    setup_hlc_session_in(Charger::EvseState::WaitingForAuthentication);
    charger->configure_reinit(Charger::ChargeMode::AC, 100);
    charger->set_dlink_ready(true);
    charger->request_error_sequence();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);

    charger->dlink_error();
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Reinit);

    int slac_resets = 0;
    charger->signal_slac_reset.connect([&slac_resets] { ++slac_resets; });
    charger->current_state(Charger::EvseState::T_step_X1);
    charger->run_state_machine();

    EXPECT_EQ(slac_resets, 0);
}

// ----------------------------------------------------------------------------
// X1 timer after a positive SessionStopRes: [V2G-DC-968] retain time, except after a terminate on an MCS
// connector, where IEC 61851-23-3 Table CC.111 t109 lets the EVSE open S S3 only 5 s after the Res.

struct ChargerSessionStopX1Test : public ChargerDlinkErrorTest {
    std::chrono::milliseconds armed_hold() {
        const auto& deadline = charger->get_internal_context().session_stop_pwm_off_deadline;
        EXPECT_TRUE(deadline.has_value());
        if (not deadline.has_value()) {
            return std::chrono::milliseconds{0};
        }
        return std::chrono::ceil<std::chrono::milliseconds>(deadline.value() - std::chrono::steady_clock::now());
    }

    void expire_x1_timer() {
        charger->get_internal_context().session_stop_pwm_off_deadline =
            std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
    }
};

TEST_F(ChargerSessionStopX1Test, CcsTerminateUsesRetainTime) {
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Terminate);

    EXPECT_GT(armed_hold(), std::chrono::milliseconds(1450));
    EXPECT_LE(armed_hold(), std::chrono::milliseconds(1550));
}

TEST_F(ChargerSessionStopX1Test, McsTerminateHoldsSS3ForFiveSeconds) {
    charger->set_mcs_connector(true);
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Terminate);

    EXPECT_GT(armed_hold(), std::chrono::milliseconds(4900));
    EXPECT_LE(armed_hold(), std::chrono::milliseconds(5000));
}

TEST_F(ChargerSessionStopX1Test, McsPauseUsesRetainTime) {
    charger->set_mcs_connector(true);
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Pause);

    EXPECT_GT(armed_hold(), std::chrono::milliseconds(1450));
    EXPECT_LE(armed_hold(), std::chrono::milliseconds(1550));
}

TEST_F(ChargerSessionStopX1Test, McsFailedTerminationSwitchesToX1AtOnce) {
    charger->set_mcs_connector(true);
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::FailedTermination);

    EXPECT_FALSE(charger->get_internal_context().session_stop_pwm_off_deadline.has_value());
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
}

TEST_F(ChargerSessionStopX1Test, McsTerminateKeepsSS3ClosedUntilTheHoldExpires) {
    charger->set_mcs_connector(true);
    setup_hlc_session_in(Charger::EvseState::Charging);
    charger->get_shared_context().flag_ev_plugged_in = true;

    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Terminate);
    // The data link goes down with the EV's TCP close and the EV leaves C, long before the hold has run out.
    EXPECT_FALSE(charger->dlink_terminate());
    charger->current_state(Charger::EvseState::ChargingPausedEV);
    charger->run_state_machine();
    charger->run_state_machine();
    EXPECT_TRUE(observed_cp_state_commands.empty());
    EXPECT_TRUE(charger->get_shared_context().pwm_running);

    expire_x1_timer();
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(charger->get_internal_context().session_stop_pwm_off_deadline.has_value());
}

} // namespace

// ----------------------------------------------------------------------------
// the following code is stubs to enable testing Charger in isolation.
// If these stubs are needed elsewhere then they could go into separate files

// ----------------------------------------------------------------------------
// backtrace stub
namespace Everest {
void signal_handler(int signo) {
}
void install_backtrace_handler() {
}
void request_backtrace(pthread_t id) {
}
} // namespace Everest

namespace module {

// ----------------------------------------------------------------------------
// Minimum time in X1 before PWM is enabled again (basic AC charging)
// IEC 61851-1:2017 Table A.6 sequence 9.2: the EVSE may stop the PWM at any
// time, but if it enables it again (sequence 3.1) it shall have waited at
// least 3 s in X1. Energy management toggling around the 6 A minimum must not
// make the PWM flicker faster than that.

struct ChargerMinX1Test : public ChargerTest {
    // never dereferenced: the IECStateMachine used here is the no-op stub below
    std::unique_ptr<evse_board_supportIntf> bsp_if;

    void SetUp() override {
        charger_bsp = std::make_unique<IECStateMachine>(bsp_if, true, false, false, 0);
        ChargerTest::SetUp();
        // basic AC session, EV plugged in and authorized, 32 A cable
        auto& ctx = charger->get_shared_context();
        ctx.flag_transaction_active = true;
        ctx.flag_authorized = true;
        ctx.flag_ev_plugged_in = true;
        ctx.max_current_cable = 32.;
        ctx.hlc_charging_active = false;
        set_power(16.);
    }

    void set_power(float ampere) {
        charger->set_max_current(ampere, std::chrono::steady_clock::now() + std::chrono::hours(1));
    }

    // pretend the PWM has been off for the given time
    void pwm_off_since(std::chrono::milliseconds ago) {
        charger->get_internal_context().pwm_switched_off_at = std::chrono::steady_clock::now() - ago;
    }

    bool pwm_on() {
        auto& ctx = charger->get_shared_context();
        return ctx.pwm_running and charger->get_internal_context().update_pwm_last_duty_cycle < 1.;
    }
};

TEST_F(ChargerMinX1Test, ResumeFromPausedEvseWaitsInX1) {
    // Charging with PWM on; the energy manager drops below 6 A: pause by EVSE
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.1;
    set_power(0.);
    charger->current_state(Charger::EvseState::ChargingPausedEVSE);
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);

    // Energy is back right away: still no PWM, we have to stay in X1 for 3 s
    set_power(16.);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_FALSE(pwm_on());

    // Just before the 3 s are over: still waiting
    pwm_off_since(std::chrono::milliseconds(2900));
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    EXPECT_FALSE(pwm_on());

    // 3 s in X1: resume, PrepareCharging enables the PWM
    pwm_off_since(std::chrono::milliseconds(3000));
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(pwm_on());
}

TEST_F(ChargerMinX1Test, ResumeFromPausedEvseIsImmediateWhenPwmWasOffLongEnough) {
    // PWM already off for a long time (e.g. pause started minutes ago)
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = false;
    pwm_off_since(std::chrono::minutes(5));
    charger->current_state(Charger::EvseState::ChargingPausedEVSE);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(pwm_on());
}

TEST_F(ChargerMinX1Test, RepeatedX1DoesNotRestartTheTimer) {
    // The pause switches to X1 once; a later X1 while PWM is already off (as StoppingCharging does on entry)
    // must not restart the 3 s
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.1;
    set_power(0.);
    charger->current_state(Charger::EvseState::ChargingPausedEVSE);
    charger->run_state_machine();
    ASSERT_TRUE(charger->get_internal_context().pwm_switched_off_at.has_value());
    EXPECT_FALSE(pwm_on());

    pwm_off_since(std::chrono::milliseconds(2000));
    const auto backdated = charger->get_internal_context().pwm_switched_off_at.value();
    charger->current_state(Charger::EvseState::StoppingCharging);
    charger->run_state_machine();
    EXPECT_GE(observed_cp_state_commands.size(), 2u);
    EXPECT_EQ(charger->get_internal_context().pwm_switched_off_at.value(), backdated);
}

TEST_F(ChargerMinX1Test, PrepareChargingPowerToggleWaitsInX1) {
    // EV in state B waiting in PrepareCharging, PWM on with 16 A
    auto& ctx = charger->get_shared_context();
    charger->current_state(Charger::EvseState::PrepareCharging);
    charger->run_state_machine();
    ASSERT_TRUE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    // Energy drops below 6 A: duty cycle goes to 100 % (X1) immediately, that is allowed
    set_power(0.);
    charger->run_state_machine();
    EXPECT_FALSE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    // Energy is back 1 s later: PWM must stay off
    pwm_off_since(std::chrono::milliseconds(1000));
    set_power(16.);
    charger->run_state_machine();
    EXPECT_FALSE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    // After 3 s in X1 the PWM comes back
    pwm_off_since(std::chrono::milliseconds(3000));
    charger->run_state_machine();
    EXPECT_TRUE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

TEST_F(ChargerMinX1Test, ReplugAfterUnplugEnablesPwmImmediately) {
    // Charging with PWM on; the EV is unplugged: Idle switches to X1
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.27;
    ctx.flag_ev_plugged_in = false;
    charger->get_internal_context().last_state_detect_state_change = Charger::EvseState::Finished;
    charger->current_state(Charger::EvseState::Idle);
    charger->run_state_machine();
    ASSERT_FALSE(pwm_on());
    EXPECT_FALSE(charger->get_internal_context().pwm_switched_off_at.has_value());

    // Replug within 3 s: the new session enables PWM at once, seq. 9.2 does not apply after state A
    ctx.flag_ev_plugged_in = true;
    ctx.max_current_cable = 32.;
    ctx.flag_authorized = true;
    ctx.flag_transaction_active = true;
    charger->current_state(Charger::EvseState::PrepareCharging);
    charger->run_state_machine();
    EXPECT_TRUE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

TEST_F(ChargerMinX1Test, EvPauseKeepsNominalPwm) {
    // Charging with PWM on and the relays closed
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.27;
    ctx.contactor_open = false;
    ctx.iec_allow_close_contactor = true;
    charger->current_state(Charger::EvseState::Charging);
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Charging);
    ASSERT_TRUE(pwm_on());

    // EV goes C->B (CPEvent::CarRequestedStopPower) because it is full: the PWM stays on, X1 followed by PWM would
    // wake it up again
    ctx.iec_allow_close_contactor = false;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_TRUE(pwm_on());

    // Relays are open (CPEvent::PowerOff): the pause was initiated by the EV
    ctx.contactor_open = true;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEV);
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEV);
    EXPECT_TRUE(pwm_on());
    EXPECT_TRUE(observed_cp_state_commands.empty());
}

TEST_F(ChargerMinX1Test, EvPauseSwitchesToX1WhenTheTransactionStopsBeforeTheRelaysOpen) {
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.27;
    ctx.contactor_open = false;
    ctx.iec_allow_close_contactor = false;
    charger->current_state(Charger::EvseState::StoppingCharging);
    charger->run_state_machine();
    ASSERT_TRUE(pwm_on());

    ctx.flag_transaction_active = false;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(pwm_on());

    ctx.contactor_open = true;
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);
    EXPECT_FALSE(pwm_on());
}

TEST_F(ChargerMinX1Test, EvseStopInStoppingChargingSwitchesToX1) {
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.27;
    ctx.contactor_open = false;
    ctx.flag_paused_by_evse = true;
    charger->current_state(Charger::EvseState::StoppingCharging);
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"X1"});
    EXPECT_FALSE(pwm_on());
}

// CP states E and F switch the PWM off as well. cp_state_E()/cp_state_F() are private, so they are reached through
// the Reinit state, whose configured method is in shared_context. Reinit ends with cp_state_X1(), which must not
// restart the timer: the time in E/F counts towards the 3 s.
TEST_F(ChargerMinX1Test, CpStateFArmsTheTimer) {
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.27;
    ctx.reinit_configuration = {ReinitStateEnum::CPStateF, 3000};
    charger->current_state(Charger::EvseState::Reinit);
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"F"});
    EXPECT_FALSE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    ASSERT_TRUE(charger->get_internal_context().pwm_switched_off_at.has_value());

    // Reinit ends after its configured pulse duration with X1: the original switch-off time is kept
    pwm_off_since(std::chrono::milliseconds(2000));
    const auto backdated = charger->get_internal_context().pwm_switched_off_at.value();
    charger->get_internal_context().reinit_deadline = std::chrono::steady_clock::now();
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, (std::vector<std::string>{"F", "X1"}));
    EXPECT_NE(charger->current_state(), Charger::EvseState::Reinit);
    EXPECT_EQ(charger->get_internal_context().pwm_switched_off_at.value(), backdated);
    EXPECT_FALSE(pwm_on());
}

TEST_F(ChargerMinX1Test, CpStateEArmsTheTimer) {
    auto& ctx = charger->get_shared_context();
    ctx.pwm_running = true;
    charger->get_internal_context().update_pwm_last_duty_cycle = 0.27;
    charger->set_supports_cp_state_E(true);
    ctx.reinit_configuration = {ReinitStateEnum::CPStateE, 3000};
    charger->current_state(Charger::EvseState::Reinit);
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, std::vector<std::string>{"E"});
    EXPECT_FALSE(pwm_on());
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Reinit);
    ASSERT_TRUE(charger->get_internal_context().pwm_switched_off_at.has_value());

    // Reinit ends after its configured pulse duration with X1: the original switch-off time is kept
    pwm_off_since(std::chrono::milliseconds(2000));
    const auto backdated = charger->get_internal_context().pwm_switched_off_at.value();
    charger->get_internal_context().reinit_deadline = std::chrono::steady_clock::now();
    charger->run_state_machine();
    EXPECT_EQ(observed_cp_state_commands, (std::vector<std::string>{"E", "X1"}));
    EXPECT_NE(charger->current_state(), Charger::EvseState::Reinit);
    EXPECT_EQ(charger->get_internal_context().pwm_switched_off_at.value(), backdated);
    EXPECT_FALSE(pwm_on());
}

// ----------------------------------------------------------------------------
// tests for waiting on the connector lock confirmation in WaitingForAuthentication

struct ChargerConnectorLockTest : public ChargerDlinkErrorTest {
    using LockState = types::connector_lock::LockState;

    int hlc_plug_in_timeouts{0};
    int deauthorized_events{0};

    void SetUp() override {
        ChargerDlinkErrorTest::SetUp();
        connector_lock_confirmation_timeouts_raised = 0;
        connector_lock_confirmation_timeouts_cleared = 0;
        charger->signal_hlc_plug_in_timeout.connect([this]() { ++hlc_plug_in_timeouts; });
        charger->signal_simple_event.connect([this](types::evse_manager::SessionEventEnum e) {
            if (e == types::evse_manager::SessionEventEnum::Deauthorized) {
                ++deauthorized_events;
            }
        });
    }

    ConnectorLockConfirmation& lock() {
        return charger->get_connector_lock_confirmation();
    }

    void setup_plugged_in(int timeout_ms) {
        auto& ctx = charger->get_shared_context();
        auto& cfg = charger->get_config_context();
        cfg.charge_mode = Charger::ChargeMode::AC;
        cfg.ac_hlc_enabled = false;
        lock().set_timeout(std::chrono::milliseconds(timeout_ms));
        ctx.flag_ev_plugged_in = true;
        ctx.max_current_cable = 32.0f;
        ctx.session_active = true;
        ctx.flag_authorized = false;
        ctx.flag_transaction_active = false;
        ctx.current_state = Charger::EvseState::WaitingForAuthentication;
        charger->run_state_machine();
    }

    void authorize(bool pnc = false) {
        auto& ctx = charger->get_shared_context();
        ctx.flag_authorized = true;
        ctx.authorized_pnc = pnc;
        charger->run_state_machine();
    }

    // A lock command the lock did not confirm in time.
    void expired_lock_command() {
        lock().lock_commanded(std::chrono::steady_clock::now() - std::chrono::seconds(10));
    }

    void unplug_and_replug() {
        charger->process_event(CPEvent::CarUnplugged);
        charger->run_state_machine();
        charger->get_shared_context().shutdown_type = ShutdownType::None;
        charger->process_event(CPEvent::CarPluggedIn);
        charger->run_state_machine();
        // Idle resets the cable ampacity; the BSP stub does not report one.
        charger->get_shared_context().max_current_cable = 32.0f;
    }
};

TEST_F(ChargerConnectorLockTest, NoWaitWhenDisabled) {
    setup_plugged_in(0);

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

TEST_F(ChargerConnectorLockTest, WaitsForLockBeforeStartingTransaction) {
    setup_plugged_in(5000);

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
}

TEST_F(ChargerConnectorLockTest, ContinuesOnceLocked) {
    setup_plugged_in(5000);
    authorize();

    lock().lock_state_reported(LockState::Locked);
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
}

TEST_F(ChargerConnectorLockTest, NoWaitWhenAlreadyLocked) {
    setup_plugged_in(5000);
    lock().lock_state_reported(LockState::Locked);

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

TEST_F(ChargerConnectorLockTest, LockStateIsKeptAcrossSessions) {
    setup_plugged_in(5000);
    lock().lock_state_reported(LockState::Locked);
    authorize();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);

    charger->process_event(CPEvent::CarUnplugged);
    charger->run_state_machine();
    charger->run_state_machine();

    setup_plugged_in(5000);
    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

TEST_F(ChargerConnectorLockTest, LockedBeforeUnlockCommandDoesNotConfirmTheNextLock) {
    setup_plugged_in(5000);
    lock().lock_state_reported(LockState::Locked);
    lock().unlock_commanded();
    lock().lock_commanded();

    authorize();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
}

TEST_F(ChargerConnectorLockTest, PncAuthorizationWaitsForLock) {
    setup_plugged_in(5000);

    authorize(true);

    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
}

TEST_F(ChargerConnectorLockTest, NoWaitInDcMode) {
    Charger::SetupConfig cfg;
    cfg.charge_mode = Charger::ChargeMode::DC;
    cfg.connector_lock_confirmation_timeout_ms = 5000;
    charger->setup(cfg);

    EXPECT_TRUE(lock().confirmed());

    cfg.charge_mode = Charger::ChargeMode::AC;
    charger->setup(cfg);

    EXPECT_FALSE(lock().confirmed());
}

TEST_F(ChargerConnectorLockTest, TimeoutEndsTheAuthorizationOnce) {
    setup_plugged_in(5000);
    expired_lock_command();

    authorize();

    EXPECT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    EXPECT_EQ(hlc_plug_in_timeouts, 0);
    EXPECT_EQ(deauthorized_events, 1);
    EXPECT_FALSE(charger->get_shared_context().flag_authorized);
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);

    charger->run_state_machine();
    EXPECT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    EXPECT_EQ(deauthorized_events, 1);

    // The raised error shuts the session down, so a late confirmation or a repeated authorization does not resume it.
    charger->get_shared_context().shutdown_type = ShutdownType::ErrorShutdown;
    lock().lock_state_reported(LockState::Locked);
    authorize();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
    EXPECT_EQ(connector_lock_confirmation_timeouts_cleared, 0);
}

TEST_F(ChargerConnectorLockTest, LockCommandTimesOutWithoutAuthorization) {
    setup_plugged_in(5000);
    expired_lock_command();

    charger->run_state_machine();

    EXPECT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    EXPECT_EQ(deauthorized_events, 0);
}

TEST_F(ChargerConnectorLockTest, SecondSessionTimesOutWithoutAuthorization) {
    setup_plugged_in(5000);
    expired_lock_command();
    authorize();
    ASSERT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    charger->get_shared_context().shutdown_type = ShutdownType::ErrorShutdown;
    charger->run_state_machine();
    lock().unlock_commanded();

    unplug_and_replug();
    EXPECT_GE(connector_lock_confirmation_timeouts_cleared, 1);
    expired_lock_command();
    charger->run_state_machine();

    EXPECT_EQ(connector_lock_confirmation_timeouts_raised, 2);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
}

TEST_F(ChargerConnectorLockTest, LateLockedOutsideSessionClearsTheError) {
    setup_plugged_in(5000);
    expired_lock_command();
    charger->run_state_machine();
    ASSERT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    charger->get_shared_context().session_active = false;

    lock().lock_state_reported(LockState::Locked);
    charger->run_state_machine();

    EXPECT_EQ(connector_lock_confirmation_timeouts_cleared, 1);
}

TEST_F(ChargerConnectorLockTest, TimeoutOutsideSessionSurvivesTheErrorShutdown) {
    auto& ctx = charger->get_shared_context();
    lock().set_timeout(std::chrono::milliseconds(5000));
    ctx.current_state = Charger::EvseState::Idle;
    ctx.session_active = false;
    ctx.flag_ev_plugged_in = false;
    expired_lock_command();
    charger->run_state_machine();
    ASSERT_EQ(connector_lock_confirmation_timeouts_raised, 1);

    // As the error handling does for the raised error: Idle initializes again.
    ctx.shutdown_type = ShutdownType::ErrorShutdown;
    charger->run_state_machine();

    EXPECT_EQ(connector_lock_confirmation_timeouts_cleared, 0);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
}

TEST_F(ChargerConnectorLockTest, UnplugClearsTheError) {
    setup_plugged_in(5000);
    expired_lock_command();
    charger->run_state_machine();
    ASSERT_EQ(connector_lock_confirmation_timeouts_raised, 1);

    charger->process_event(CPEvent::CarUnplugged);

    EXPECT_GE(connector_lock_confirmation_timeouts_cleared, 1);
}

TEST_F(ChargerConnectorLockTest, TimeoutOutsideWaitingForAuthenticationEndsTheAuthorization) {
    setup_plugged_in(5000);
    auto& ctx = charger->get_shared_context();
    ctx.flag_authorized = true;
    // A data link error moves a waiting session through T_step_EF.
    ctx.current_state = Charger::EvseState::T_step_EF;
    expired_lock_command();

    charger->run_state_machine();

    EXPECT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    EXPECT_EQ(deauthorized_events, 1);
    EXPECT_FALSE(ctx.flag_authorized);
}

TEST_F(ChargerConnectorLockTest, TimeoutBeforePlugInKeepsTheAuthorization) {
    auto& ctx = charger->get_shared_context();
    lock().set_timeout(std::chrono::milliseconds(5000));
    ctx.current_state = Charger::EvseState::Idle;
    ctx.flag_ev_plugged_in = false;
    ctx.flag_authorized = true;
    expired_lock_command();

    charger->run_state_machine();

    EXPECT_EQ(connector_lock_confirmation_timeouts_raised, 1);
    EXPECT_EQ(deauthorized_events, 0);
    EXPECT_TRUE(ctx.flag_authorized);
}

// ----------------------------------------------------------------------------
// IECStateMachine stub
IECStateMachine::IECStateMachine(const std::unique_ptr<evse_board_supportIntf>& r_bsp_, bool lock_connector_in_state_b_,
                                 bool use_authorized_, bool keep_cable_locked_, int keep_cable_locked_lock_delay_ms_) :
    r_bsp(r_bsp_) {
}
void IECStateMachine::process_bsp_event(const types::board_support_common::BspEvent& bsp_event) {
}
void IECStateMachine::allow_power_on(bool value, types::evse_board_support::Reason reason) {
    observed_power_on_commands.push_back(value);
}

std::optional<double> IECStateMachine::read_pp_ampacity() {
    return std::nullopt;
}
void IECStateMachine::switch_three_phases_while_charging(bool n) {
}
void IECStateMachine::setup(bool has_ventilation) {
}

void IECStateMachine::set_overcurrent_limit(double amps) {
}

void IECStateMachine::set_pwm(double value) {
}
void IECStateMachine::set_cp_state_X1() {
    observed_cp_state_commands.emplace_back("X1");
}

void IECStateMachine::set_cp_state_E() {
    observed_cp_state_commands.emplace_back("E");
}

void IECStateMachine::set_cp_state_F() {
    observed_cp_state_commands.emplace_back("F");
}

void IECStateMachine::enable(bool en) {
}

void IECStateMachine::connector_force_unlock() {
}

void IECStateMachine::set_authorized(bool a) {
}

const std::string cpevent_to_string(CPEvent e) {
    switch (e) {
    case CPEvent::CarPluggedIn:
        return "CarPluggedIn";
    case CPEvent::CarRequestedPower:
        return "CarRequestedPower";
    case CPEvent::PowerOn:
        return "PowerOn";
    case CPEvent::PowerOff:
        return "PowerOff";
    case CPEvent::CarRequestedStopPower:
        return "CarRequestedStopPower";
    case CPEvent::CarUnplugged:
        return "CarUnplugged";
    case CPEvent::EFtoBCD:
        return "EFtoBCD";
    case CPEvent::BCDtoEF:
        return "BCDtoEF";
    case CPEvent::BCDtoE:
        return "BCDtoE";
    }
    throw std::out_of_range("No known string conversion for provided enum of type CPEvent");
}

// ----------------------------------------------------------------------------
//  ErrorHandling stub
ErrorHandling::ErrorHandling(const std::unique_ptr<evse_board_supportIntf>& r_bsp,
                             const std::vector<std::unique_ptr<ISO15118_chargerIntf>>& r_hlc,
                             const std::vector<std::unique_ptr<connector_lockIntf>>& r_connector_lock,
                             const std::vector<std::unique_ptr<ac_rcdIntf>>& r_ac_rcd,
                             const std::unique_ptr<evse_managerImplBase>& _p_evse,
                             const std::vector<std::unique_ptr<isolation_monitorIntf>>& _r_imd,
                             const std::vector<std::unique_ptr<power_supply_DCIntf>>& _r_powersupply,
                             const std::vector<std::unique_ptr<powermeterIntf>>& _r_powermeter,
                             const std::vector<std::unique_ptr<slacIntf>>& _r_slac,
                             const std::vector<std::unique_ptr<over_voltage_monitorIntf>>& _r_over_voltage_monitor,
                             bool _inoperative_error_use_vendor_id) :
    r_bsp(r_bsp),
    r_hlc(r_hlc),
    r_connector_lock(r_connector_lock),
    r_ac_rcd(r_ac_rcd),
    p_evse(p_evse),
    r_imd(_r_imd),
    r_powersupply(r_powersupply),
    r_powermeter(_r_powermeter),
    r_slac(_r_slac),
    r_over_voltage_monitor(_r_over_voltage_monitor),
    inoperative_error_use_vendor_id(_inoperative_error_use_vendor_id) {
}

void ErrorHandling::raise_overcurrent_error(const std::string& description) {
}
void ErrorHandling::clear_overcurrent_error() {
}

void ErrorHandling::raise_over_voltage_error(Everest::error::Severity severity, const std::string& description) {
}
void ErrorHandling::clear_over_voltage_error() {
}

void ErrorHandling::raise_internal_error(const std::string& description) {
}
void ErrorHandling::clear_internal_error() {
}

void ErrorHandling::raise_authorization_timeout_error(const std::string& description) {
}
void ErrorHandling::clear_authorization_timeout_error() {
}

void ErrorHandling::raise_connector_lock_confirmation_timeout_error(const std::string& description) {
    ++connector_lock_confirmation_timeouts_raised;
}
void ErrorHandling::clear_connector_lock_confirmation_timeout_error() {
    ++connector_lock_confirmation_timeouts_cleared;
}

void ErrorHandling::raise_powermeter_transaction_start_failed_error(const std::string& description) {
}
void ErrorHandling::clear_powermeter_transaction_start_failed_error() {
}

void ErrorHandling::raise_isolation_resistance_fault(const std::string& description, const std::string& sub_type) {
}
void ErrorHandling::clear_isolation_resistance_fault(const std::string& sub_type) {
}

void ErrorHandling::raise_cable_check_fault(const std::string& description) {
}
void ErrorHandling::clear_cable_check_fault() {
}
void ErrorHandling::clear_voltage_plausibility_fault() {
}

// ----------------------------------------------------------------------------
// SessionLog stub
SessionLog::SessionLog() {
}
SessionLog::~SessionLog() {
}

void SessionLog::setPath(const std::string& path) {
}
void SessionLog::setMqtt(const std::function<void(const nlohmann::json& data)>& mqtt_provider) {
}
void SessionLog::enable() {
}
std::optional<std::filesystem::path> SessionLog::startSession(const std::string& suffix_string) {
    return {};
}
void SessionLog::stopSession() {
}

void SessionLog::car(bool iso15118, const std::string& msg) {
}
void SessionLog::car(bool iso15118, const std::string& msg, const std::string& xml, const std::string& xml_hex,
                     const std::string& xml_base64, const std::string& json_str) {
}

void SessionLog::evse(bool iso15118, const std::string& msg) {
}
void SessionLog::evse(bool iso15118, const std::string& msg, const std::string& xml, const std::string& xml_hex,
                      const std::string& xml_base64, const std::string& json_str) {
}

void SessionLog::xmlOutput(bool e) {
}

void SessionLog::sys(const std::string& msg) {
}

SessionLog session_log;

// ----------------------------------------------------------------------------
// PersistentStore stub
PersistentStore::PersistentStore(const std::vector<std::unique_ptr<kvsIntf>>& r_store, const std::string module_id) :
    r_store(r_store) {
}

void PersistentStore::store_session(const std::string& session_uuid) {
}
void PersistentStore::clear_session() {
}
std::string PersistentStore::get_session() {
    return {};
}

} // namespace module

// DC current demand: the EVSE limits are re-applied to the power supply periodically, and at once on request.
struct ChargerDcEnforceLimitsTest : public ChargerTest {
    std::unique_ptr<evse_board_supportIntf> bsp_if;
    int enforce_count{0};

    void SetUp() override {
        charger_bsp = std::make_unique<IECStateMachine>(bsp_if, true, false, false, 0);
        ChargerTest::SetUp();
        charger->signal_dc_enforce_target_limits.connect([this](const auto&) { ++enforce_count; });
        charger->get_config_context().charge_mode = Charger::ChargeMode::DC;
        auto& ctx = charger->get_shared_context();
        ctx.current_state = Charger::EvseState::Charging;
        ctx.session_active = true;
        ctx.flag_ev_plugged_in = true;
        ctx.flag_transaction_active = true;
        ctx.flag_authorized = true;
        ctx.iec_allow_close_contactor = true;
        ctx.hlc_charging_active = true;
        ctx.contactor_open = false;
        ctx.max_current_valid_until = std::chrono::steady_clock::now() + std::chrono::hours(1);
        ctx.current_evse_max_limits.evse_maximum_current_limit = 100.;
        ctx.current_evse_max_limits.evse_maximum_power_limit = 50000.;
        charger->reset_dc_enforce_target_limits_timer();
    }
};

TEST_F(ChargerDcEnforceLimitsTest, PeriodicEnforcementWaitsForTheInterval) {
    charger->run_state_machine();

    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
    EXPECT_EQ(enforce_count, 0);
}

TEST_F(ChargerDcEnforceLimitsTest, RequestedEnforcementFiresOnTheNextIterationOnce) {
    charger->request_dc_enforce_target_limits();

    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Charging);
    EXPECT_EQ(enforce_count, 1);

    charger->run_state_machine();
    EXPECT_EQ(enforce_count, 1);
}

// Finished stops the powermeter transaction, but not while welding detection holds the meter.
struct ChargerTransactionStopTest : public ChargerTest {
    std::unique_ptr<evse_board_supportIntf> bsp_if;
    std::vector<std::unique_ptr<kvsIntf>> kvs;

    void SetUp() override {
        charger_bsp = std::make_unique<IECStateMachine>(bsp_if, true, false, false, 0);
        charger_store = std::make_unique<PersistentStore>(kvs, "EVSETEST");
        ChargerTest::SetUp();
    }

    void finished_with_open_transaction() {
        auto& ctx = charger->get_shared_context();
        ctx.current_state = Charger::EvseState::Finished;
        ctx.session_active = true;
        ctx.flag_ev_plugged_in = true;
        ctx.flag_transaction_active = true;
    }
};

TEST_F(ChargerTransactionStopTest, FinishedStopsTheTransactionAtOnceWithoutAHold) {
    finished_with_open_transaction();

    charger->run_state_machine();

    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
    EXPECT_EQ(last_event, SessionEventEnum::ChargingFinished);
}

TEST_F(ChargerTransactionStopTest, FinishedWaitsForWeldingDetectionBeforeStoppingTheTransaction) {
    bool welding_detection_running = true;
    charger->set_transaction_stop_hold([&welding_detection_running] { return welding_detection_running; });
    finished_with_open_transaction();

    charger->run_state_machine();
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Finished);

    welding_detection_running = false;
    charger->run_state_machine();
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
    EXPECT_EQ(last_event, SessionEventEnum::ChargingFinished);
}

TEST_F(ChargerTransactionStopTest, UnplugStopsTheTransactionDespiteTheHold) {
    charger->set_transaction_stop_hold([] { return true; });
    finished_with_open_transaction();
    charger->run_state_machine();
    EXPECT_TRUE(charger->get_shared_context().flag_transaction_active);

    charger->get_shared_context().flag_ev_plugged_in = false;
    charger->run_state_machine();
    EXPECT_FALSE(charger->get_shared_context().flag_transaction_active);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::Idle);
}
