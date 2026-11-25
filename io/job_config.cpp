#include "sentinel/io/job_config.hpp"

#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <boost/asio/ip/address.hpp>
#include <toml++/toml.hpp>

namespace sentinel::io {
namespace {

constexpr unsigned kDefaultBaud = 115200;
constexpr std::size_t kMaximumRetention = 10000;
constexpr auto kMaximumCheckpointInterval = std::chrono::hours{24};
constexpr std::size_t kMaximumUpsName = 64;
constexpr std::uint16_t kMaximumPort = 65535;
constexpr std::int64_t kMinimumPowerIntervalMs = 50;
constexpr std::int64_t kMaximumPowerIntervalMs = 60000;
constexpr std::int64_t kMaximumRuntimeSeconds = 86400;
constexpr std::int64_t kMaximumChargePercent = 100;

template <typename Value>
Value get_or(const toml::table& table, std::string_view key, Value fallback) {
    if (const auto* node = table.get(key); node != nullptr) {
        if (const auto value = node->value<Value>()) {
            return *value;
        }
        throw std::invalid_argument("invalid " + std::string(key));
    }
    return fallback;
}

std::string require_text(const toml::table& table, std::string_view key) {
    const auto value = table[key].value<std::string>();
    if (!value || value->empty() || value->find('\0') != std::string::npos) {
        throw std::invalid_argument("missing or invalid " + std::string(key));
    }
    return *value;
}

double require_bound(const toml::table& table, std::string_view key) {
    const auto value = table[key].value<double>();
    if (!value || !std::isfinite(*value)) {
        throw std::invalid_argument("missing or invalid bound " + std::string(key));
    }
    return *value;
}

const toml::table& require_table(const toml::table& table, std::string_view key) {
    const auto* section = table[key].as_table();
    if (section == nullptr) {
        throw std::invalid_argument("missing or invalid section " + std::string(key));
    }
    return *section;
}

std::filesystem::path resolve(const std::filesystem::path& settings, const std::string& value) {
    return (settings.parent_path() / value).lexically_normal();
}

struct PowerRange {
    std::int64_t minimum;
    std::int64_t maximum;
};

std::int64_t bounded(const toml::table& section, std::string_view field, std::int64_t fallback,
                     PowerRange range) {
    const auto value = get_or(section, field, fallback);
    if (value < range.minimum || value > range.maximum) {
        throw std::invalid_argument("power setting out of range: " + std::string(field));
    }
    return value;
}

core::NutSettings read_power(const toml::table& section) {
    core::NutSettings power;
    power.ups = require_text(section, "ups");
    constexpr std::string_view characters =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-";
    if (power.ups.size() > kMaximumUpsName ||
        power.ups.find_first_not_of(characters) != std::string::npos) {
        throw std::invalid_argument("invalid NUT UPS name");
    }
    power.address = get_or(section, "address", power.address);
    boost::system::error_code error;
    static_cast<void>(boost::asio::ip::make_address(power.address, error));
    if (error) {
        throw std::invalid_argument("power address must be a numeric IP address");
    }
    power.port =
        static_cast<std::uint16_t>(bounded(section, "port", power.port, {1, kMaximumPort}));
    power.poll_interval =
        std::chrono::milliseconds{bounded(section, "poll_ms", power.poll_interval.count(),
                                          {kMinimumPowerIntervalMs, kMaximumPowerIntervalMs})};
    power.battery_interval = std::chrono::milliseconds{
        bounded(section, "battery_poll_ms", power.battery_interval.count(),
                {kMinimumPowerIntervalMs, kMaximumPowerIntervalMs})};
    power.query_timeout =
        std::chrono::milliseconds{bounded(section, "query_timeout_ms", power.query_timeout.count(),
                                          {kMinimumPowerIntervalMs, kMaximumPowerIntervalMs})};
    if (section.contains("critical_runtime_seconds")) {
        power.critical_runtime = std::chrono::seconds{
            bounded(section, "critical_runtime_seconds", 0, {1, kMaximumRuntimeSeconds})};
    }
    if (section.contains("critical_charge_percent")) {
        power.critical_charge_percent = static_cast<unsigned>(
            bounded(section, "critical_charge_percent", 0, {1, kMaximumChargePercent}));
    }
    return power;
}

core::Envelope read_envelope(const toml::table& input) {
    const core::Envelope bounds{
        {require_bound(input, "x_min"), require_bound(input, "y_min"),
         require_bound(input, "z_min"), std::nullopt},
        {require_bound(input, "x_max"), require_bound(input, "y_max"),
         require_bound(input, "z_max"), std::nullopt},
    };
    if (bounds.minimum.x_mm >= bounds.maximum.x_mm || bounds.minimum.y_mm >= bounds.maximum.y_mm ||
        bounds.minimum.z_mm >= bounds.maximum.z_mm) {
        throw std::invalid_argument("each minimum must be below its maximum");
    }
    return bounds;
}

}  // namespace

core::Result<core::JobSettings> load_job_settings(const std::filesystem::path& path) {
    try {
        const auto config = toml::parse_file(path.string());
        const auto& job = require_table(config, "job");
        core::JobSettings settings;
        settings.journal_root = resolve(path, require_text(job, "journal_root"));
        settings.machine_profile = resolve(path, require_text(job, "machine_profile"));
        const auto interval =
            get_or<std::int64_t>(job, "checkpoint_seconds", settings.checkpoint_interval.count());
        const auto retained = get_or<std::int64_t>(
            job, "retained_records", static_cast<std::int64_t>(settings.retained_records));
        const auto file_bytes =
            get_or<std::int64_t>(job, "maximum_program_bytes",
                                 static_cast<std::int64_t>(settings.maximum_program_bytes));
        if (interval < 0 || std::chrono::seconds{interval} > kMaximumCheckpointInterval ||
            retained <= 0 || retained > static_cast<std::int64_t>(kMaximumRetention) ||
            file_bytes <= 0 || !std::in_range<std::size_t>(file_bytes)) {
            return core::Failure{"job timing, retention, or size is out of range", {}};
        }
        settings.checkpoint_interval = std::chrono::seconds{interval};
        settings.retained_records = static_cast<std::size_t>(retained);
        settings.maximum_program_bytes = static_cast<std::size_t>(file_bytes);
        if (config.contains("power")) {
            settings.power = read_power(require_table(config, "power"));
        }
        return settings;
    } catch (const toml::parse_error& error) {
        return core::Failure{std::string(error.description()), {}};
    } catch (const std::invalid_argument& error) {
        return core::Failure{error.what(), {}};
    }
}

namespace {

core::ManagedRunSettings read_managed_run(const toml::table& table) {
    core::ManagedRunSettings settings;
    settings.retract_z_mm = get_or(table, "retract_z_mm", settings.retract_z_mm);
    settings.traverse_feed_mm_per_min =
        get_or(table, "traverse_feed_mm_per_min", settings.traverse_feed_mm_per_min);
    settings.approach_feed_mm_per_min =
        get_or(table, "approach_feed_mm_per_min", settings.approach_feed_mm_per_min);
    constexpr double kMaximumFeed = 10'000;
    constexpr double kMinimumFeed = 0.001;
    if (!std::isfinite(settings.retract_z_mm) || settings.retract_z_mm <= 0 ||
        !std::isfinite(settings.traverse_feed_mm_per_min) ||
        settings.traverse_feed_mm_per_min < kMinimumFeed ||
        settings.traverse_feed_mm_per_min > kMaximumFeed ||
        !std::isfinite(settings.approach_feed_mm_per_min) ||
        settings.approach_feed_mm_per_min < kMinimumFeed ||
        settings.approach_feed_mm_per_min > settings.traverse_feed_mm_per_min) {
        throw std::invalid_argument("managed run retract height or feeds are out of range");
    }
    return settings;
}

core::RecoverySettings read_recovery(const toml::table& table) {
    constexpr auto kMaximumWarmup = std::chrono::minutes{10};
    constexpr auto kMinimumFeed = 0.001;
    constexpr auto kMaximumFeed = 100'000.0;
    constexpr auto kMinimumTolerance = 0.001;
    constexpr auto kMaximumTolerance = 1.0;
    constexpr auto kMaximumPercent = 100.0;
    core::RecoverySettings settings;
    settings.clearance_z_mm = require_bound(table, "clearance_z_mm");
    settings.traverse_feed_mm_per_min = require_bound(table, "traverse_feed_mm_per_min");
    settings.approach_feed_mm_per_min = require_bound(table, "approach_feed_mm_per_min");
    settings.tolerance_mm = require_bound(table, "tolerance_mm");
    settings.spindle_warmup =
        std::chrono::milliseconds{get_or<std::int64_t>(table, "spindle_warmup_ms", -1)};
    if (settings.traverse_feed_mm_per_min < kMinimumFeed ||
        settings.traverse_feed_mm_per_min > kMaximumFeed ||
        settings.approach_feed_mm_per_min < kMinimumFeed ||
        settings.approach_feed_mm_per_min > settings.traverse_feed_mm_per_min ||
        settings.tolerance_mm < kMinimumTolerance || settings.tolerance_mm > kMaximumTolerance ||
        settings.spindle_warmup.count() < 0 || settings.spindle_warmup > kMaximumWarmup) {
        throw std::invalid_argument("recovery feeds, tolerance, or warm-up are out of range");
    }
    if (table.contains("spindle_off_min_z_mm")) {
        settings.spindle_off_min_z_mm = require_bound(table, "spindle_off_min_z_mm");
    }
    if (table.contains("soft_feed_percent") || table.contains("soft_distance_mm")) {
        const auto percent = require_bound(table, "soft_feed_percent");
        const auto distance = require_bound(table, "soft_distance_mm");
        if (percent <= 0 || percent >= kMaximumPercent || distance <= 0) {
            throw std::invalid_argument(
                "soft resume requires a feed percentage below 100 and positive distance");
        }
        settings.soft = core::SoftResume{percent, distance};
    }
    return settings;
}

}  // namespace

core::Result<core::MachineProfile> load_machine_profile(const std::filesystem::path& path) {
    try {
        const auto config = toml::parse_file(path.string());
        const auto& machine = require_table(config, "machine");
        core::MachineProfile profile;
        profile.id = require_text(machine, "id");
        profile.name = require_text(machine, "name");
        profile.controller = require_text(machine, "controller");
        if (profile.controller != "grbl" && profile.controller != "grblhal") {
            return core::Failure{"controller must be grbl or grblhal", {}};
        }
        const auto baud = get_or<std::int64_t>(machine, "baud", kDefaultBaud);
        if (baud <= 0 || !std::in_range<unsigned>(baud)) {
            return core::Failure{"invalid baud rate", {}};
        }
        profile.baud = static_cast<unsigned>(baud);
        if (machine.contains("port")) {
            profile.port = require_text(machine, "port");
            if (!profile.port->is_absolute()) {
                return core::Failure{"serial device path must be absolute", {}};
            }
        }
        if (config.contains("envelope")) {
            const auto& envelope = require_table(config, "envelope");
            profile.envelope = read_envelope(envelope);
            profile.envelope_verified = get_or<bool>(envelope, "verified", false);
        }
        if (config.contains("recovery")) {
            profile.recovery = read_recovery(require_table(config, "recovery"));
        }
        if (config.contains("managed_run")) {
            profile.managed_run = read_managed_run(require_table(config, "managed_run"));
        }
        return profile;
    } catch (const toml::parse_error& error) {
        return core::Failure{std::string(error.description()), {}};
    } catch (const std::invalid_argument& error) {
        return core::Failure{error.what(), {}};
    }
}

}  // namespace sentinel::io
