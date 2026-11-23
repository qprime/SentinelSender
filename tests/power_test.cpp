#include <fstream>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "sentinel/io/job_config.hpp"
#include "sentinel/io/journal.hpp"
#include "sentinel/io/nut_monitor.hpp"
#include "sentinel/machine/power_policy.hpp"
#include "temporary_directory.hpp"

namespace sentinel::tests {
namespace {

using namespace std::chrono_literals;
using core::MonitorHealth;
using core::PowerEvent;
using core::PowerLevel;
using core::UpsSupply;

constexpr std::string_view kOnBattery =
    "BEGIN LIST VAR cncpi\r\n"
    "VAR cncpi battery.charge \"67.5\"\r\n"
    "VAR cncpi ups.status \"OB DISCHRG\"\r\n"
    "VAR cncpi battery.runtime \"84\"\r\n"
    "END LIST VAR cncpi\r\n";

TEST_CASE("NUT reports input supply independently of optional battery telemetry") {
    const auto result = io::parse_nut_list({.ups = "cncpi", .bytes = kOnBattery});
    const auto& reading = std::get<core::UpsReading>(result);
    constexpr auto kCharge = 67.5;
    CHECK(reading.supply == UpsSupply::battery);
    CHECK(reading.runtime == 84s);
    CHECK(reading.charge_percent == kCharge);
    CHECK_FALSE(reading.low_battery);
    const auto mains = io::parse_nut_list(
        {.ups = "hat",
         .bytes = "BEGIN LIST VAR hat\nVAR hat ups.status \"OL CHRG\"\nEND LIST VAR hat\n"});
    const auto& line = std::get<core::UpsReading>(mains);
    CHECK(line.supply == UpsSupply::mains);
    CHECK_FALSE(line.runtime.has_value());
}

TEST_CASE("NUT replies require the configured UPS identity and a complete known status") {
    CHECK(std::holds_alternative<core::Failure>(
        io::parse_nut_list({.ups = "another-ups", .bytes = kOnBattery})));
    CHECK(std::holds_alternative<core::Failure>(
        io::parse_nut_list({.ups = "cncpi", .bytes = "ERR DATA-STALE\n"})));
    CHECK(std::holds_alternative<core::Failure>(io::parse_nut_list(
        {.ups = "hat",
         .bytes = "BEGIN LIST VAR hat\nVAR hat ups.status \"WAIT\"\nEND LIST VAR hat\n"})));
    CHECK(std::holds_alternative<core::Failure>(io::parse_nut_list(
        {.ups = "hat", .bytes = "BEGIN LIST VAR hat\nVAR hat ups.status \"OB\"\n"})));
}

TEST_CASE("Pi-only power policy gates on battery and preserves evidence through a monitor outage") {
    const core::NutSettings settings;
    core::PowerStatus status;
    const auto online = core::UpsReading{};
    const auto battery =
        std::get<core::UpsReading>(io::parse_nut_list({.ups = "cncpi", .bytes = kOnBattery}));
    CHECK(machine::apply_power_reading(status, settings, online) ==
          std::vector{PowerEvent::monitor_available, PowerEvent::normal});
    CHECK(machine::apply_power_reading(status, settings, battery) ==
          std::vector{PowerEvent::warning});
    CHECK(status.blocks_motion);

    const core::Failure timeout{"NUT query deadline expired", {}};
    CHECK(machine::apply_power_reading(status, settings, timeout) ==
          std::vector{PowerEvent::monitor_unavailable});
    CHECK(status.health == MonitorHealth::unavailable);
    CHECK(status.level == PowerLevel::warning);
    CHECK(status.blocks_motion);
    CHECK(machine::apply_power_reading(status, settings, online) ==
          std::vector{PowerEvent::monitor_available, PowerEvent::restored});
    CHECK_FALSE(status.blocks_motion);
}

TEST_CASE("Low battery, runtime, and forced shutdown are critical power readings") {
    core::NutSettings settings;
    settings.critical_runtime = 60s;
    core::PowerStatus status;
    core::UpsReading reading{UpsSupply::battery, 60s, std::nullopt, false, false};
    CHECK(machine::apply_power_reading(status, settings, reading) ==
          std::vector{PowerEvent::monitor_available, PowerEvent::critical});

    reading.runtime.reset();
    reading.low_battery = true;
    status = {};
    CHECK(machine::apply_power_reading(status, settings, reading).back() == PowerEvent::critical);
    reading = {};
    reading.forced_shutdown = true;
    status = {};
    CHECK(machine::apply_power_reading(status, settings, reading).back() == PowerEvent::critical);
    CHECK(status.blocks_motion);
}

TEST_CASE("Optional UPS settings validate the UPS name, timing, thresholds, and endpoint") {
    TemporaryDirectory directory;
    const auto file = directory.path() / "settings.toml";
    constexpr std::string_view job = "[job]\nmachine_profile='machine.toml'\njournal_root='runs'\n";
    std::ofstream(file) << job
                        << "[power]\nups='pi-hat'\npoll_ms=500\ncritical_charge_percent=15\n";
    const auto settings = std::get<core::JobSettings>(io::load_job_settings(file));
    CHECK(settings.power.value_or(core::NutSettings{}).ups == "pi-hat");
    CHECK(settings.power.value_or(core::NutSettings{}).critical_charge_percent.has_value());
    std::ofstream(file) << job << "[power]\nups='pi hat'\n";
    CHECK(std::holds_alternative<core::Failure>(io::load_job_settings(file)));
    std::ofstream(file) << job << "[power]\nups='hat'\nquery_timeout_ms=0\n";
    CHECK(std::holds_alternative<core::Failure>(io::load_job_settings(file)));
    std::ofstream(file) << job << "[power]\nups='hat'\naddress='ups.local'\n";
    CHECK(std::holds_alternative<core::Failure>(io::load_job_settings(file)));
}

TEST_CASE("Power events remain readable after a failed atomic publication") {
    TemporaryDirectory directory;
    core::JobSettings settings;
    settings.journal_root = directory.path() / "journal";
    io::Journal log(settings);
    const auto now = std::chrono::system_clock::now();
    const core::PowerRecord outage{PowerEvent::warning, now, "genmitsu", "relief", {}};
    REQUIRE_FALSE(log.append_power(outage));
    io::Journal failing(settings,
                        [](const std::filesystem::path&, std::string_view) -> io::WriteResult {
                            return core::Failure{"disk full", {}};
                        });
    const core::PowerRecord restored{PowerEvent::restored, now, "genmitsu", "relief", {}};
    CHECK(failing.append_power(restored).has_value());
    std::ifstream file(settings.journal_root / "power-events.json");
    const auto history = nlohmann::json::parse(file);
    REQUIRE(history.size() == 1);
    CHECK(history.at(0).at("event") == "warning");
    CHECK(history.at(0).at("run_id") == "relief");
}

}  // namespace
}  // namespace sentinel::tests
