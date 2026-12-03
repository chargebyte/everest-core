// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <thread>
#include <utility>

namespace module {

// State changes are ordered under mutex. Publishing runs on a separate thread,
// because callers can hold the Charger state lock or the Fake DC mode lock.
// Consumers receive an ordered, last-value-wins stream; it is not synchronized
// with publications on other topics.
class SelectedProtocol {
public:
    ~SelectedProtocol() {
        stop();
    }

    void subscribe(std::function<void(const std::string&)> callback) {
        std::lock_guard<std::mutex> lock(mutex);
        this->callback = std::move(callback);
    }

    void start() {
        std::lock_guard<std::mutex> lock(mutex);
        if (started or stopping) {
            return;
        }
        started = true;
        pending.push(value);
        worker = std::thread([this] { run(); });
    }

    void set(const std::string& protocol) {
        std::lock_guard<std::mutex> lock(mutex);
        if (value == protocol) {
            return;
        }
        value = protocol;
        if (started and not stopping) {
            pending.push(value);
            condition.notify_one();
        }
    }

    std::string get() const {
        std::lock_guard<std::mutex> lock(mutex);
        return value;
    }

    void publish_current() {
        std::lock_guard<std::mutex> lock(mutex);
        if (not started or stopping) {
            return;
        }
        pending.push(value);
        condition.notify_one();
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
            condition.notify_one();
        }
        if (worker.joinable()) {
            worker.join();
        }
    }

private:
    void run() {
        std::unique_lock<std::mutex> lock(mutex);
        for (;;) {
            condition.wait(lock, [this] { return stopping or not pending.empty(); });
            if (pending.empty() and stopping) {
                return;
            }
            auto next = std::move(pending.front());
            pending.pop();
            auto notify = callback;
            lock.unlock();
            if (notify) {
                notify(next);
            }
            lock.lock();
        }
    }

    mutable std::mutex mutex;
    std::condition_variable condition;
    std::string value{"Unknown"};
    std::queue<std::string> pending;
    std::function<void(const std::string&)> callback;
    std::thread worker;
    bool started{false};
    bool stopping{false};
};

// Keep the latest early HLC value until its dependent Charger state exists.
// The handler must perform the usual D-LINK validity checks before setting it.
class SelectedProtocolInput {
public:
    template <typename Handler> void receive(const std::string& value, Handler&& handler) {
        std::lock_guard<std::mutex> lock(mutex);
        if (not ready) {
            pending = value;
            return;
        }
        std::forward<Handler>(handler)(value);
    }

    template <typename Handler> void start(Handler&& handler) {
        std::lock_guard<std::mutex> lock(mutex);
        ready = true;
        if (pending.has_value()) {
            std::forward<Handler>(handler)(*pending);
            pending.reset();
        }
    }

private:
    std::mutex mutex;
    std::optional<std::string> pending;
    bool ready{false};
};

} // namespace module
