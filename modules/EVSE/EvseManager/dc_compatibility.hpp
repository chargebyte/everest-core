// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <generated/types/iso15118.hpp>

namespace module {

types::iso15118::DcCompatibilityResult
check_dc_charge_parameters(types::iso15118::SupportedAppProtocol protocol, types::iso15118::ServiceCategory service,
                           const types::iso15118::DcEvMaximumLimits& ev_limits,
                           const types::iso15118::DcEvseMaximumLimits& maximum_limits,
                           const types::iso15118::DcEvseMinimumLimits& minimum_limits);

} // namespace module
