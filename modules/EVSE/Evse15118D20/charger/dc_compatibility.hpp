// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <generated/types/iso15118.hpp>
#include <iso15118/d20/control_event.hpp>
#include <iso15118/session/feedback.hpp>

#include <optional>

namespace module::charger {

std::optional<types::iso15118::DcCompatibilityRequest>
to_everest_request(const iso15118::session::feedback::DcCompatibilityRequest& request);

iso15118::d20::DcCompatibilityResponse to_control_event(const types::iso15118::DcCompatibilityResponse& response);

types::iso15118::DcEvseMaximumLimits to_everest_adjusted_limits(const iso15118::d20::DcTransferLimits& limits);
types::iso15118::DcCompatibilityApplied to_everest_applied(const iso15118::session::feedback::DcCompatibilityApplied& applied);

} // namespace module::charger
