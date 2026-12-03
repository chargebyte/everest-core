// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "FakeDcAttempt.hpp"

#include <gtest/gtest.h>

namespace module::detail {
namespace {

TEST(FakeDcAttemptTest, StartsOnlyOnceAndRejectsLateTimeoutAfterSoc) {
    FakeDcAttempt attempt;
    std::atomic_bool enabled{true};
    int timer_starts = 0;
    auto start_timer = [&] {
        ++timer_starts;
        return std::uint64_t{41};
    };

    EXPECT_FALSE(attempt.begin_on_dlink_ready(false, true, start_timer));
    ASSERT_TRUE(attempt.begin_on_dlink_ready(true, true, start_timer));
    EXPECT_FALSE(attempt.begin(start_timer));
    EXPECT_EQ(timer_starts, 1);
    EXPECT_TRUE(attempt.receive_soc(true));
    EXPECT_FALSE(attempt.receive_soc(true));
    EXPECT_FALSE(attempt.claim_timeout(enabled, 41));
}

TEST(FakeDcAttemptTest, RejectsPreviousTimerAndClaimsCurrentTimerOnce) {
    FakeDcAttempt attempt;
    std::atomic_bool enabled{true};
    ASSERT_TRUE(attempt.begin([] { return std::uint64_t{12}; }));
    EXPECT_FALSE(attempt.claim_timeout(enabled, 11));
    EXPECT_TRUE(attempt.claim_timeout(enabled, 12));
    EXPECT_FALSE(attempt.claim_timeout(enabled, 12));
    EXPECT_FALSE(attempt.begin([] { return std::uint64_t{13}; }));
}

TEST(FakeDcAttemptTest, NewModeInvalidatesAttemptAndKeepsConsumedUntilRearmed) {
    FakeDcAttempt attempt;
    std::atomic_bool enabled{true};
    ASSERT_TRUE(attempt.begin([] { return std::uint64_t{12}; }));
    const auto old_generation = attempt.current_generation();
    attempt.prepare_fake_dc_mode();
    EXPECT_GT(attempt.current_generation(), old_generation);
    EXPECT_FALSE(attempt.is_active());
    EXPECT_FALSE(attempt.claim_timeout(enabled, 12));
    EXPECT_FALSE(attempt.begin([] { return std::uint64_t{13}; }));
    attempt.set_consumed(false);
    ASSERT_TRUE(attempt.begin([] { return std::uint64_t{13}; }));
    EXPECT_FALSE(attempt.claim_timeout(enabled, 12));
    EXPECT_TRUE(attempt.claim_timeout(enabled, 13));
}

TEST(FakeDcAttemptTest, IgnoresSocAndReadyWhenDisabled) {
    FakeDcAttempt attempt;
    EXPECT_FALSE(attempt.begin_on_dlink_ready(true, false, [] { return std::uint64_t{1}; }));
    EXPECT_FALSE(attempt.receive_soc(false));
    EXPECT_FALSE(attempt.has_received_soc());
}

} // namespace
} // namespace module::detail
