// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>

#include <generated/types/iso15118.hpp>
#include <generated/types/power_supply_DC.hpp>

namespace module {

/// \brief Minimum charging current offered to the EV in ChargeParameterDiscovery: the nominal minimum in
///        \p hlc_caps if reported, else the minimum. Evse15118D20 selects the same value.
float offered_min_export_current_A(const types::power_supply_DC::Capabilities& hlc_caps);

/// \brief Minimum discharging current offered to the EV, selected like offered_min_export_current_A().
std::optional<float> offered_min_import_current_A(const types::power_supply_DC::Capabilities& hlc_caps);

/// \brief EVSE maximum current limit at \p present_voltage: \p evse_max_current lowered so that \p evse_max_power
///        is not exceeded. Without a present voltage \p evse_max_current is kept.
double evse_max_current_at(double evse_max_current, double evse_max_power, double present_voltage);

/// \brief Charging current to set on the power supply for the ramped \p current towards \p ev_target_current.
///        \p evse_max_current is the EVSE maximum current limit from energy management, \p caps are the power
///        supply capabilities, \p hlc_caps the capabilities offered to the EV.
///        During current demand: 0 A if \p ev_target_current is more than 0.1 A (the HLC encoding resolution) or
///        \p evse_max_current is at all below the offered minimum (IEC 61851-23:2023 CC.5.5.7), otherwise at least
///        the offered minimum and the power supply minimum.
///        Otherwise: at least the power supply minimum.
double dc_export_setpoint_current(double current, double ev_target_current, double evse_max_current,
                                  bool current_demand_active, const types::power_supply_DC::Capabilities& caps,
                                  const types::power_supply_DC::Capabilities& hlc_caps);

/// \brief Discharging current to set on the power supply during current demand, same rules as
///        dc_export_setpoint_current() with the EVSE maximum discharge current limit \p evse_max_current.
double dc_import_setpoint_current(double current, double ev_target_current, double evse_max_current,
                                  const types::power_supply_DC::Capabilities& caps,
                                  const types::power_supply_DC::Capabilities& hlc_caps);

types::iso15118::DcCompatibilityResult
check_dc_charge_parameters(types::iso15118::SupportedAppProtocol protocol, types::iso15118::ServiceCategory service,
                           const types::iso15118::DcEvMaximumLimits& ev_limits,
                           const types::iso15118::DcEvseMaximumLimits& maximum_limits,
                           const types::iso15118::DcEvseMinimumLimits& minimum_limits);

std::optional<std::pair<types::iso15118::DcEvseMaximumLimits, types::iso15118::DcEvseMinimumLimits>>
get_dc_charge_limits(const types::power_supply_DC::Capabilities& capabilities);

class DcSessionLimits {
public:
    void set_ev_maximum_charge_power(float power) {
        if (std::isfinite(power) and power > 0.0f) {
            m_ev_maximum_charge_power_W = power;
        }
    }

    void begin_compatibility_request(std::string request_id) {
        m_expected_compatibility_request_id = std::move(request_id);
        m_hlc_adjusted_maximum_charge_power_W.reset();
    }

    void set_hlc_adjusted_maximum_charge_power(const std::string& request_id, float power) {
        if (not m_expected_compatibility_request_id.has_value() or
            m_expected_compatibility_request_id.value() != request_id) {
            return;
        }
        if (std::isfinite(power) and power > 0.0f) {
            m_hlc_adjusted_maximum_charge_power_W = std::fabs(power);
        }
        m_expected_compatibility_request_id.reset();
    }

    std::optional<float> maximum_charge_power() const {
        if (m_ev_maximum_charge_power_W and m_hlc_adjusted_maximum_charge_power_W) {
            return std::min(*m_ev_maximum_charge_power_W, *m_hlc_adjusted_maximum_charge_power_W);
        }
        return m_ev_maximum_charge_power_W ? m_ev_maximum_charge_power_W : m_hlc_adjusted_maximum_charge_power_W;
    }

    void reset() {
        m_ev_maximum_charge_power_W.reset();
        m_hlc_adjusted_maximum_charge_power_W.reset();
        m_expected_compatibility_request_id.reset();
    }

private:
    std::optional<float> m_ev_maximum_charge_power_W;
    std::optional<float> m_hlc_adjusted_maximum_charge_power_W;
    std::optional<std::string> m_expected_compatibility_request_id;
};

} // namespace module
