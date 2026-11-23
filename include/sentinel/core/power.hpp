#ifndef SENTINEL_CORE_POWER_HPP
#define SENTINEL_CORE_POWER_HPP

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace sentinel::core {

struct NutSettings {
    static constexpr std::uint16_t kPort = 3493;
    static constexpr std::chrono::milliseconds kPollInterval{500};
    static constexpr std::chrono::milliseconds kBatteryInterval{250};
    static constexpr std::chrono::milliseconds kQueryTimeout{350};

    std::string ups;
    std::string address = "127.0.0.1";
    std::uint16_t port = kPort;
    std::chrono::milliseconds poll_interval = kPollInterval;
    std::chrono::milliseconds battery_interval = kBatteryInterval;
    std::chrono::milliseconds query_timeout = kQueryTimeout;
    std::optional<std::chrono::seconds> critical_runtime;
    std::optional<unsigned> critical_charge_percent;
};

enum class UpsSupply : std::uint8_t { mains, battery, off };
enum class MonitorHealth : std::uint8_t { waiting, available, unavailable };
enum class PowerLevel : std::uint8_t { normal, warning, critical };
enum class PowerEvent : std::uint8_t {
    normal,
    warning,
    critical,
    restored,
    monitor_available,
    monitor_unavailable
};
enum class PowerHold : std::uint8_t {
    confirmed,
    idle_reported,
    controller_unavailable,
    unconfirmed
};

struct UpsReading {
    UpsSupply supply = UpsSupply::mains;
    std::optional<std::chrono::seconds> runtime;
    std::optional<double> charge_percent;
    bool low_battery = false;
    bool forced_shutdown = false;
};

struct PowerStatus {
    MonitorHealth health = MonitorHealth::waiting;
    std::optional<UpsReading> last_reading;
    std::optional<PowerLevel> level;
    std::string error;
    bool blocks_motion = false;
};

struct PreviousOutage {
    std::string run_id;
};

struct PowerRecord {
    PowerEvent event = PowerEvent::normal;
    std::chrono::system_clock::time_point observed_at;
    std::string machine_id;
    std::string run_id;
    PowerStatus status;
};

[[nodiscard]] std::string_view name(UpsSupply supply);
[[nodiscard]] std::string_view name(MonitorHealth health);
[[nodiscard]] std::string_view name(PowerLevel level);
[[nodiscard]] std::string_view name(PowerEvent event);
[[nodiscard]] std::string_view name(PowerHold hold);

}  // namespace sentinel::core

#endif  // SENTINEL_CORE_POWER_HPP
