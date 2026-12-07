// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <optional>

#include <generated/interfaces/evse_manager/Interface.hpp>
#include <iso15118/session/feedback.hpp>

namespace module::charger {

types::iso15118::DcEvseMaximumLimits to_adjusted_evse_maximum_limits(const iso15118::d20::DcTransferLimits& limits);

std::optional<iso15118::session::feedback::DcCompatibilityResult>
check_dc_charge_parameters(evse_managerIntf* manager, iso15118::message_20::datatypes::ServiceCategory service,
                           const iso15118::session::feedback::DcMaximumLimits& ev_limits,
                           const iso15118::d20::DcTransferLimits& evse_limits);

} // namespace module::charger
