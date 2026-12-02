// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <generated/types/iso15118.hpp>

namespace module::dc_compatibility {

types::iso15118::DcCompatibilityCheckResult check(const types::iso15118::DcCompatibilityCheckRequest& request);

} // namespace module::dc_compatibility
