#include "sentinel/io/job_config.hpp"

#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <toml++/toml.hpp>

namespace sentinel::io {
namespace {

constexpr unsigned kDefaultBaud = 115200;
constexpr std::size_t kMaximumRetention = 10000;
constexpr auto kMaximumCheckpointInterval = std::chrono::hours{24};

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
        return settings;
    } catch (const toml::parse_error& error) {
        return core::Failure{std::string(error.description()), {}};
    } catch (const std::invalid_argument& error) {
        return core::Failure{error.what(), {}};
    }
}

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
        return profile;
    } catch (const toml::parse_error& error) {
        return core::Failure{std::string(error.description()), {}};
    } catch (const std::invalid_argument& error) {
        return core::Failure{error.what(), {}};
    }
}

}  // namespace sentinel::io
