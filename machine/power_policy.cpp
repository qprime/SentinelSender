#include "sentinel/machine/power_policy.hpp"

namespace sentinel::machine {
namespace {

using core::PowerLevel;
using core::UpsSupply;

PowerLevel level(const core::UpsReading& reading, const core::NutSettings& settings) {
    if (reading.forced_shutdown || reading.supply == UpsSupply::off) {
        return PowerLevel::critical;
    }
    if (reading.supply == UpsSupply::mains) {
        return PowerLevel::normal;
    }
    const bool runtime_low = reading.runtime && settings.critical_runtime &&
                             *reading.runtime <= *settings.critical_runtime;
    const bool charge_low =
        reading.charge_percent && settings.critical_charge_percent &&
        *reading.charge_percent <= static_cast<double>(*settings.critical_charge_percent);
    return reading.low_battery || runtime_low || charge_low ? PowerLevel::critical
                                                            : PowerLevel::warning;
}

core::PowerEvent transition(PowerLevel next) {
    switch (next) {
        case PowerLevel::normal:
            return core::PowerEvent::normal;
        case PowerLevel::warning:
            return core::PowerEvent::warning;
        case PowerLevel::critical:
            return core::PowerEvent::critical;
    }
    return core::PowerEvent::normal;
}

}  // namespace

std::vector<core::PowerEvent> apply_power_reading(core::PowerStatus& status,
                                                  const core::NutSettings& settings,
                                                  const core::Result<core::UpsReading>& result) {
    using core::MonitorHealth;
    using core::PowerEvent;
    std::vector<PowerEvent> events;
    if (const auto* failure = std::get_if<core::Failure>(&result)) {
        if (status.health != MonitorHealth::unavailable) {
            events.push_back(PowerEvent::monitor_unavailable);
        }
        status.health = MonitorHealth::unavailable;
        status.error = failure->detail;
        return events;
    }
    if (status.health != MonitorHealth::available) {
        events.push_back(PowerEvent::monitor_available);
    }
    const auto& reading = std::get<core::UpsReading>(result);
    const auto next = level(reading, settings);
    const bool blocks = reading.supply != UpsSupply::mains || reading.forced_shutdown;
    const bool supply_changed =
        status.last_reading && status.last_reading->supply != reading.supply;
    if (status.blocks_motion && !blocks) {
        events.push_back(PowerEvent::restored);
    } else if (status.level != next || status.blocks_motion != blocks || supply_changed) {
        events.push_back(transition(next));
    }
    status = {MonitorHealth::available, reading, next, {}, blocks};
    return events;
}

}  // namespace sentinel::machine
