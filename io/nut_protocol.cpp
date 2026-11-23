#include <charconv>
#include <cmath>
#include <locale>
#include <memory>
#include <sstream>
#include <string>

#include "sentinel/io/nut_monitor.hpp"

namespace sentinel::io {
namespace {

constexpr double kFullCharge = 100;
constexpr std::size_t kMaximumDiagnosticBytes = 128;

std::string_view take_line(std::string_view& text) {
    const auto end = text.find('\n');
    auto line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    if (line.ends_with('\r')) {
        line.remove_suffix(1);
    }
    return line;
}

std::string_view take_word(std::string_view& text) {
    const auto end = text.find(' ');
    const auto word = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    return word;
}

std::string_view value_text(std::string_view text) {
    if (text.size() >= 2 && text.starts_with('"') && text.ends_with('"')) {
        text.remove_prefix(1);
        text.remove_suffix(1);
    }
    return text;
}

template <typename Count>
std::optional<Count> count_value(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    const auto* end = std::to_address(text.end());
    Count result{};
    const auto parsed = std::from_chars(std::to_address(text.begin()), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
        return std::nullopt;
    }
    return result;
}

std::optional<double> parse_charge(std::string_view text) {
    std::istringstream input{std::string{text}};
    input.imbue(std::locale::classic());
    double charge = 0;
    if (!(input >> std::noskipws >> charge) || !input.eof() || !std::isfinite(charge) ||
        charge < 0 || charge > kFullCharge) {
        return std::nullopt;
    }
    return charge;
}

std::optional<core::UpsSupply> parse_status(core::UpsReading& reading, std::string_view value) {
    bool mains = false;
    bool battery = false;
    bool off = false;
    while (!value.empty()) {
        const auto word = take_word(value);
        mains = mains || word == "OL";
        battery = battery || word == "OB";
        off = off || word == "OFF";
        reading.low_battery = reading.low_battery || word == "LB";
        reading.forced_shutdown = reading.forced_shutdown || word == "FSD";
    }
    if (off) {
        return core::UpsSupply::off;
    }
    if (battery || (reading.forced_shutdown && !mains)) {
        return core::UpsSupply::battery;
    }
    if (mains) {
        return core::UpsSupply::mains;
    }
    return std::nullopt;
}

struct NutValues {
    core::UpsReading reading;
    std::optional<core::UpsSupply> supply;
    bool status_seen = false;
};

bool read_variable(std::string_view line, std::string_view ups, NutValues& values) {
    if (take_word(line) != "VAR" || take_word(line) != ups) {
        return false;
    }
    const auto variable = take_word(line);
    line = value_text(line);
    if (variable == "ups.status") {
        if (values.status_seen) {
            return false;
        }
        values.status_seen = true;
        values.supply = parse_status(values.reading, line);
    } else if (variable == "battery.runtime") {
        if (const auto seconds = count_value<std::chrono::seconds::rep>(line);
            seconds && *seconds >= 0) {
            values.reading.runtime = std::chrono::seconds{*seconds};
        }
    } else if (variable == "battery.charge") {
        values.reading.charge_percent = parse_charge(line);
    }
    return !variable.empty();
}

}  // namespace

core::Result<core::UpsReading> parse_nut_list(NutListReply list) {
    auto reply = list.bytes;
    const auto first = take_line(reply);
    if (first.starts_with("ERR ")) {
        return core::Failure{"NUT " + std::string(first.substr(0, kMaximumDiagnosticBytes)), {}};
    }
    const auto target = "LIST VAR " + std::string(list.ups);
    if (first != "BEGIN " + target) {
        return core::Failure{"invalid NUT list header", {}};
    }
    const auto end = "END " + target;
    NutValues values;
    while (!reply.empty()) {
        const auto line = take_line(reply);
        if (line == end && reply.empty() && values.supply) {
            values.reading.supply = *values.supply;
            return values.reading;
        }
        if (!read_variable(line, list.ups, values)) {
            break;
        }
    }
    return core::Failure{"NUT response has no complete UPS supply reading", {}};
}

}  // namespace sentinel::io
