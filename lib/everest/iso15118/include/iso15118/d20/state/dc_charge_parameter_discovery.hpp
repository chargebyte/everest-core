// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <optional>
#include <string>

#include <iso15118/message/dc_charge_parameter_discovery.hpp>

#include "../states.hpp"

namespace iso15118::d20::state {

struct DC_ChargeParameterDiscovery : public StateBase {
    DC_ChargeParameterDiscovery(Context& ctx) : StateBase(ctx, StateID::DC_ChargeParameterDiscovery) {
    }

    void enter() final;
    void leave() final;

    Result feed(Event) final;

private:
    struct PendingCompatibility {
        message_20::DC_ChargeParameterDiscoveryRequest request;
        d20::DcTransferLimits base_limits;
        std::string request_id;
        TimePoint deadline;
    };

    Result fail(message_20::datatypes::ResponseCode code);
    Result handle_compatibility_result(const d20::DcCompatibilityResponse& response);

    std::optional<PendingCompatibility> m_pending_compatibility;
};

} // namespace iso15118::d20::state
