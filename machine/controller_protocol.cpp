#include "sentinel/machine/controller_protocol.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <locale>
#include <memory>
#include <sstream>
#include <utility>

namespace sentinel::machine {
namespace {

constexpr std::size_t kMaximumFrameBytes = 4096;

std::string_view take_field(std::string_view& text, char separator) {
    const auto end = text.find(separator);
    const auto field = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    return field;
}

template <typename Number>
std::optional<Number> parse_integer(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    Number number{};
    const auto* begin = std::to_address(text.begin());
    const auto* end = std::to_address(text.end());
    const auto parsed = std::from_chars(begin, end, number);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
        return std::nullopt;
    }
    return number;
}

std::optional<double> parse_coordinate(std::string_view text) {
    std::istringstream input{std::string{text}};
    input.imbue(std::locale::classic());
    double coordinate{};
    if (!(input >> std::noskipws >> coordinate) || !input.eof() || !std::isfinite(coordinate)) {
        return std::nullopt;
    }
    return coordinate;
}

std::optional<ReportedPosition> parse_position(std::string_view text) {
    if (text.ends_with(',')) {
        return std::nullopt;
    }
    const auto x_axis = parse_coordinate(take_field(text, ','));
    const auto y_axis = parse_coordinate(take_field(text, ','));
    const auto z_axis = parse_coordinate(take_field(text, ','));
    const auto a_axis = parse_coordinate(text);
    if (!x_axis || !y_axis || !z_axis || (!text.empty() && !a_axis)) {
        return std::nullopt;
    }
    return ReportedPosition{*x_axis, *y_axis, *z_axis, a_axis};
}

std::optional<BufferReport> parse_buffer(std::string_view text) {
    const auto planner = parse_integer<std::size_t>(take_field(text, ','));
    const auto receive = parse_integer<std::size_t>(text);
    if (!planner || !receive) {
        return std::nullopt;
    }
    return BufferReport{*planner, *receive};
}

ControllerState parse_state(std::string_view name) {
    using Entry = std::pair<std::string_view, ControllerState>;
    constexpr std::array states{
        Entry{"Idle", ControllerState::idle},   Entry{"Run", ControllerState::run},
        Entry{"Hold", ControllerState::hold},   Entry{"Jog", ControllerState::jog},
        Entry{"Alarm", ControllerState::alarm}, Entry{"Door", ControllerState::door},
        Entry{"Home", ControllerState::home},   Entry{"Check", ControllerState::check},
        Entry{"Sleep", ControllerState::sleep},
    };
    for (const auto& [label, state] : states) {
        if (name == label) {
            return state;
        }
    }
    return ControllerState::unknown;
}

StatusReport parse_status(std::string_view raw) {
    auto text = raw.substr(1, raw.size() - 2);
    auto state_text = take_field(text, '|');
    StatusReport report;
    report.raw = raw;
    report.state_text = state_text;
    report.state = parse_state(take_field(state_text, ':'));
    report.substate = parse_integer<unsigned>(state_text);
    while (!text.empty()) {
        auto field = take_field(text, '|');
        const auto key = take_field(field, ':');
        if (key == "MPos") {
            report.machine_position = parse_position(field);
        } else if (key == "WPos") {
            report.work_position = parse_position(field);
        } else if (key == "WCO") {
            report.work_offset = parse_position(field);
        } else if (key == "Pn") {
            report.probe_triggered =
                report.probe_triggered || field.find('P') != std::string_view::npos;
        } else if (key == "Bf") {
            report.free_buffer = parse_buffer(field);
        }
    }
    return report;
}

}  // namespace

std::optional<ProbeReport> parse_probe_report(std::string_view text) {
    const auto position = parse_position(take_field(text, ':'));
    if (!position || (text != "0" && text != "1")) {
        return std::nullopt;
    }
    return ProbeReport{*position, text == "1"};
}

ControllerReply parse_controller_reply(std::string_view text) {
    if (text == "ok") {
        return Acknowledgment{};
    }
    if (text.starts_with("error:")) {
        if (const auto code =
                parse_integer<unsigned>(text.substr(std::string_view{"error:"}.size()))) {
            return Acknowledgment{code};
        }
    }
    if (text.starts_with("ALARM:")) {
        if (const auto code =
                parse_integer<unsigned>(text.substr(std::string_view{"ALARM:"}.size()))) {
            return Alarm{*code};
        }
    }
    if (text.size() > 2 && text.front() == '<' && text.back() == '>') {
        return parse_status(text);
    }
    if (text.starts_with("Grbl ") || text.starts_with("grblHAL ")) {
        return Startup{std::string{text}};
    }
    if (text.size() > 2 && text.front() == '[' && text.back() == ']') {
        auto contents = text.substr(1, text.size() - 2);
        const auto key = take_field(contents, ':');
        return BuildInfo{std::string{key}, std::string{contents}};
    }
    return ControllerMessage{std::string{text}};
}

void update_capabilities(ControllerCapabilities& capabilities, const BuildInfo& info) {
    if (info.key == "FIRMWARE" && info.value == "grblHAL") {
        capabilities.dialect = ControllerDialect::grblhal;
    } else if (info.key == "VER") {
        capabilities.version = info.value;
        if (capabilities.dialect == ControllerDialect::unknown &&
            (info.value.starts_with("1.1") || info.value.starts_with("GD32 V2.1.20220827"))) {
            capabilities.dialect = ControllerDialect::grbl_1_1;
        }
    } else if (info.key == "OPT") {
        std::string_view fields{info.value};
        capabilities.options = take_field(fields, ',');
        const auto planner = parse_integer<std::size_t>(take_field(fields, ','));
        const auto receive = parse_integer<std::size_t>(take_field(fields, ','));
        capabilities.advertised_buffer =
            planner && receive ? std::optional{BufferReport{*planner, *receive}} : std::nullopt;
    }
}

std::vector<ControllerReply> ControllerFramer::parse(std::string_view bytes) {
    std::vector<ControllerReply> replies;
    for (const char byte : bytes) {
        if (byte == '\n') {
            if (!discarding_ && !frame_.empty()) {
                if (frame_.back() == '\r') {
                    frame_.pop_back();
                }
                if (!frame_.empty()) {
                    replies.push_back(parse_controller_reply(frame_));
                }
            }
            reset();
        } else if (frame_.size() == kMaximumFrameBytes) {
            frame_.clear();
            discarding_ = true;
            replies.emplace_back(ControllerMessage{"controller reply exceeded frame limit"});
        } else if (!discarding_) {
            frame_.push_back(byte);
        }
    }
    return replies;
}

void ControllerFramer::reset() {
    frame_.clear();
    discarding_ = false;
}

}  // namespace sentinel::machine
