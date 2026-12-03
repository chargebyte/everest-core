// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "SelectedProtocol.hpp"

#include <chrono>
#include <condition_variable>
#include <gtest/gtest.h>
#include <mutex>
#include <thread>
#include <vector>

using module::SelectedProtocol;
using module::SelectedProtocolInput;

namespace {
class Observer {
public:
    void record(const std::string& value) {
        std::lock_guard<std::mutex> lock(mutex);
        values.push_back(value);
        condition.notify_all();
    }
    bool wait_for(std::size_t count) {
        std::unique_lock<std::mutex> lock(mutex);
        return condition.wait_for(lock, std::chrono::seconds(2), [&] { return values.size() >= count; });
    }
    std::vector<std::string> snapshot() {
        std::lock_guard<std::mutex> lock(mutex);
        return values;
    }

private:
    std::mutex mutex;
    std::condition_variable condition;
    std::vector<std::string> values;
};
} // namespace

TEST(SelectedProtocolTest, PublishesInitialValueAndChangesOnce) {
    Observer observer;
    SelectedProtocol protocol;
    protocol.subscribe([&](const std::string& value) { observer.record(value); });
    EXPECT_TRUE(observer.snapshot().empty());
    protocol.start();
    protocol.set("ISO15118-2");
    protocol.set("ISO15118-2");
    protocol.set("Unknown");
    ASSERT_TRUE(observer.wait_for(3));
    EXPECT_EQ(observer.snapshot(), (std::vector<std::string>{"Unknown", "ISO15118-2", "Unknown"}));
    protocol.stop();
}

TEST(SelectedProtocolTest, InstancesAndUpdatesBeforeReadyAreIndependent) {
    Observer first_values;
    Observer second_values;
    SelectedProtocol first;
    SelectedProtocol second;
    first.subscribe([&](const std::string& value) { first_values.record(value); });
    second.subscribe([&](const std::string& value) { second_values.record(value); });
    first.set("IEC61851-1");
    EXPECT_TRUE(first_values.snapshot().empty());
    first.start();
    second.start();
    first.set("ISO15118-2");
    ASSERT_TRUE(first_values.wait_for(2));
    ASSERT_TRUE(second_values.wait_for(1));
    EXPECT_EQ(first_values.snapshot(), (std::vector<std::string>{"IEC61851-1", "ISO15118-2"}));
    EXPECT_EQ(second_values.snapshot(), (std::vector<std::string>{"Unknown"}));
    first.stop();
    second.stop();
}

TEST(SelectedProtocolTest, ReentrantChangeIsDeliveredAfterCurrentCallback) {
    Observer observer;
    SelectedProtocol protocol;
    protocol.subscribe([&](const std::string& value) {
        observer.record(value);
        if (value == "Unknown") {
            protocol.set("IEC61851-1");
        }
    });
    protocol.start();
    ASSERT_TRUE(observer.wait_for(2));
    EXPECT_EQ(observer.snapshot(), (std::vector<std::string>{"Unknown", "IEC61851-1"}));
    protocol.stop();
}

TEST(SelectedProtocolTest, ConcurrentChangesAreDeliveredInOrderWithoutCallerLock) {
    Observer observer;
    std::mutex caller_mutex;
    std::mutex callback_mutex;
    std::condition_variable condition;
    bool callback_entered = false;
    bool release_callback = false;
    SelectedProtocol protocol;
    protocol.subscribe([&](const std::string& value) {
        if (value == "IEC61851-1") {
            std::unique_lock<std::mutex> lock(callback_mutex);
            callback_entered = true;
            condition.notify_one();
            condition.wait(lock, [&] { return release_callback; });
        }
        observer.record(value);
    });
    protocol.start();
    ASSERT_TRUE(observer.wait_for(1));
    {
        std::lock_guard<std::mutex> lock(caller_mutex);
        protocol.set("IEC61851-1");
    }
    {
        std::unique_lock<std::mutex> lock(callback_mutex);
        ASSERT_TRUE(condition.wait_for(lock, std::chrono::seconds(2), [&] { return callback_entered; }));
    }
    protocol.set("ISO15118-2");
    protocol.set("Unknown");
    {
        std::lock_guard<std::mutex> lock(callback_mutex);
        release_callback = true;
    }
    condition.notify_one();
    ASSERT_TRUE(observer.wait_for(4));
    EXPECT_EQ(observer.snapshot(), (std::vector<std::string>{"Unknown", "IEC61851-1", "ISO15118-2", "Unknown"}));
    protocol.stop();
}

TEST(SelectedProtocolTest, EarlyHlcValueIsValidatedBeforeInitialPublication) {
    Observer observer;
    SelectedProtocol protocol;
    SelectedProtocolInput input;
    protocol.subscribe([&](const std::string& value) { observer.record(value); });
    bool dlink_ready = false;
    auto accept_if_ready = [&](const std::string& value) {
        if (dlink_ready) {
            protocol.set(value);
        }
    };
    input.receive("ISO15118-2", accept_if_ready);
    EXPECT_TRUE(observer.snapshot().empty());
    input.start(accept_if_ready);
    protocol.start();
    ASSERT_TRUE(observer.wait_for(1));
    EXPECT_EQ(observer.snapshot(), (std::vector<std::string>{"Unknown"}));
    dlink_ready = true;
    input.receive("DIN70121", accept_if_ready);
    ASSERT_TRUE(observer.wait_for(2));
    EXPECT_EQ(observer.snapshot(), (std::vector<std::string>{"Unknown", "DIN70121"}));
    protocol.stop();
}

TEST(SelectedProtocolTest, AcceptedEarlyHlcValueBecomesInitialPublication) {
    Observer observer;
    SelectedProtocol protocol;
    SelectedProtocolInput input;
    protocol.subscribe([&](const std::string& value) { observer.record(value); });
    const auto accept = [&](const std::string& value) { protocol.set(value); };
    input.receive("ISO15118-2", accept);
    input.start(accept);
    EXPECT_TRUE(observer.snapshot().empty());
    protocol.start();
    ASSERT_TRUE(observer.wait_for(1));
    EXPECT_EQ(observer.snapshot(), (std::vector<std::string>{"ISO15118-2"}));
    protocol.stop();
}
