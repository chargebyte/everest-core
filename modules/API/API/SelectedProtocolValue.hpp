// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <mutex>
#include <string>
#include <utility>

namespace module {

class SelectedProtocolValue {
public:
    void set(std::string protocol) {
        std::lock_guard<std::mutex> lock(mutex);
        value = std::move(protocol);
    }

    std::string get() const {
        std::lock_guard<std::mutex> lock(mutex);
        return value;
    }

private:
    mutable std::mutex mutex;
    std::string value{"Unknown"};
};

} // namespace module
