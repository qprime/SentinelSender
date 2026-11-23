#ifndef SENTINEL_MACHINE_POWER_POLICY_HPP
#define SENTINEL_MACHINE_POWER_POLICY_HPP

#include <vector>

#include "sentinel/core/power.hpp"
#include "sentinel/core/program.hpp"

namespace sentinel::machine {

// The Pi-only supply trips the motion gate on input loss, independently of battery urgency.
[[nodiscard]] std::vector<core::PowerEvent> apply_power_reading(
    core::PowerStatus& status, const core::NutSettings& settings,
    const core::Result<core::UpsReading>& result);

}  // namespace sentinel::machine

#endif  // SENTINEL_MACHINE_POWER_POLICY_HPP
