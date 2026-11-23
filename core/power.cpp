#include "sentinel/core/power.hpp"

namespace sentinel::core {

std::string_view name(UpsSupply supply) {
    switch (supply) {
        case UpsSupply::mains:
            return "mains";
        case UpsSupply::battery:
            return "battery";
        case UpsSupply::off:
            return "off";
    }
    return "unknown";
}

std::string_view name(MonitorHealth health) {
    switch (health) {
        case MonitorHealth::waiting:
            return "waiting";
        case MonitorHealth::available:
            return "available";
        case MonitorHealth::unavailable:
            return "unavailable";
    }
    return "unknown";
}

std::string_view name(PowerLevel level) {
    switch (level) {
        case PowerLevel::normal:
            return "normal";
        case PowerLevel::warning:
            return "warning";
        case PowerLevel::critical:
            return "critical";
    }
    return "unknown";
}

std::string_view name(PowerEvent event) {
    switch (event) {
        case PowerEvent::normal:
            return "normal";
        case PowerEvent::warning:
            return "warning";
        case PowerEvent::critical:
            return "critical";
        case PowerEvent::restored:
            return "restored";
        case PowerEvent::monitor_available:
            return "monitor_available";
        case PowerEvent::monitor_unavailable:
            return "monitor_unavailable";
    }
    return "unknown";
}

std::string_view name(PowerHold hold) {
    switch (hold) {
        case PowerHold::confirmed:
            return "confirmed";
        case PowerHold::idle_reported:
            return "idle_reported";
        case PowerHold::controller_unavailable:
            return "controller_unavailable";
        case PowerHold::unconfirmed:
            return "unconfirmed";
    }
    return "unknown";
}

}  // namespace sentinel::core
