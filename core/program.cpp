#include "sentinel/core/program.hpp"

#include <charconv>
#include <cmath>
#include <locale>
#include <memory>
#include <sstream>
#include <utility>

namespace sentinel::core {
namespace {

constexpr double kMillimetersPerInch = 25.4;
constexpr double kFrameAgreementMm = 0.01;
constexpr int kFirstWorkSystem = 54;
constexpr int kLastWorkSystem = 59;
constexpr int kRapid = 0;
constexpr int kLinear = 1;
constexpr int kClockwise = 2;
constexpr int kCounterclockwise = 3;
constexpr int kPlaneXY = 17;
constexpr int kPlaneZX = 18;
constexpr int kPlaneYZ = 19;
constexpr int kInches = 20;
constexpr int kMillimeters = 21;
constexpr int kAbsolute = 90;
constexpr int kIncremental = 91;
constexpr int kCancelCutterCompensation = 40;
constexpr int kFeedPerMinute = 94;

bool valid_program_byte(char byte) {
    if (byte == '$' || byte == '!' || byte == '?' || byte == '~') {
        return false;
    }
    return byte >= ' ' && byte <= '~';
}

Result<std::string> strip_comments(std::string_view line) {
    std::string command;
    bool comment = false;
    for (char byte : line) {
        if (byte == '(' || byte == ')') {
            const bool opening = byte == '(';
            if (opening == comment) {
                return Failure{
                    opening ? "nested parenthesis comment" : "unmatched closing parenthesis", {}};
            }
            comment = opening;
            continue;
        }
        if (comment || byte == ' ' || byte == '\t') {
            continue;
        }
        if (byte == ';') {
            break;
        }
        if (!valid_program_byte(byte)) {
            return Failure{"unsupported byte in program line", {}};
        }
        command += byte >= 'a' && byte <= 'z' ? static_cast<char>(byte - 'a' + 'A') : byte;
    }
    if (comment) {
        return Failure{"unterminated parenthesis comment", {}};
    }
    return command;
}

constexpr bool is_word_letter(char byte) { return byte >= 'A' && byte <= 'Z'; }

std::optional<double> parse_word_value(std::string_view text) {
    if (text.starts_with('+')) {
        text.remove_prefix(1);
    }
    std::istringstream input{std::string{text}};
    input.imbue(std::locale::classic());
    double value = 0;
    if (!(input >> std::noskipws >> value) || !input.eof() || !std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

bool apply_g_code(ModalState& modes, std::string_view code) {
    if (code == "91.1") {
        return true;
    }
    int number = 0;
    if (code.empty()) {
        return false;
    }
    const auto* end = std::to_address(code.end());
    const auto parsed = std::from_chars(std::to_address(code.begin()), end, number);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
        return false;
    }
    switch (number) {
        case kCancelCutterCompensation:
            break;
        case kRapid:
            modes.motion = MotionMode::rapid;
            break;
        case kLinear:
            modes.motion = MotionMode::linear;
            break;
        case kClockwise:
            modes.motion = MotionMode::clockwise;
            break;
        case kCounterclockwise:
            modes.motion = MotionMode::counterclockwise;
            break;
        case kPlaneXY:
            modes.plane = Plane::xy;
            break;
        case kPlaneZX:
            modes.plane = Plane::zx;
            break;
        case kPlaneYZ:
            modes.plane = Plane::yz;
            break;
        case kInches:
            modes.units = Units::inch;
            break;
        case kMillimeters:
            modes.units = Units::mm;
            break;
        case kAbsolute:
            modes.distance = DistanceMode::absolute;
            break;
        case kIncremental:
            modes.distance = DistanceMode::incremental;
            break;
        case kFeedPerMinute:
            modes.feed_per_minute = true;
            break;
        default:
            if (number < kFirstWorkSystem || number > kLastWorkSystem) {
                return false;
            }
            modes.work_system = number;
            break;
    }
    return true;
}

bool apply_m_code(ModalState& state, std::string_view code) {
    if (code == "3" || code == "03") {
        state.spindle = Spindle::clockwise;
    } else if (code == "4" || code == "04") {
        state.spindle = Spindle::counterclockwise;
    } else if (code == "5" || code == "05") {
        state.spindle = Spindle::off;
    } else if (code != "9" && code != "09") {
        return false;
    }
    return true;
}

struct BlockWords {
    std::optional<double> feed;
    bool x_or_y = false;
    bool z = false;
    bool arc_center = false;
    bool radius = false;
};

bool apply_word(ModalState& state, BlockWords& block, char letter, std::string_view digits) {
    if (letter == 'G') {
        return apply_g_code(state, digits);
    }
    if (letter == 'M') {
        return apply_m_code(state, digits);
    }
    switch (letter) {
        case 'X':
        case 'Y':
            block.x_or_y = true;
            break;
        case 'Z':
            block.z = true;
            break;
        case 'I':
        case 'J':
            block.arc_center = true;
            break;
        case 'R':
            block.radius = true;
            break;
        case 'F':
            block.feed = parse_word_value(digits);
            return block.feed.has_value();
        case 'S':
            state.spindle_rpm = parse_word_value(digits);
            return state.spindle_rpm.has_value();
        case 'N':
            break;
        default:
            return false;
    }
    return true;
}

bool is_arc(std::optional<MotionMode> mode) {
    return mode == MotionMode::clockwise || mode == MotionMode::counterclockwise;
}

Coordinates translate(const Coordinates& point, const Coordinates& offset, double sign) {
    Coordinates result{point.x_mm + sign * offset.x_mm, point.y_mm + sign * offset.y_mm,
                       point.z_mm + sign * offset.z_mm, std::nullopt};
    if (point.a && offset.a) {
        result.a = *point.a + sign * *offset.a;
    }
    return result;
}

bool agrees(const Coordinates& left, const Coordinates& right) {
    return std::abs(left.x_mm - right.x_mm) <= kFrameAgreementMm &&
           std::abs(left.y_mm - right.y_mm) <= kFrameAgreementMm &&
           std::abs(left.z_mm - right.z_mm) <= kFrameAgreementMm;
}

}  // namespace

Result<Program> parse_program(std::string_view bytes, std::size_t line_limit) {
    constexpr std::string_view utf8_bom{"\xEF\xBB\xBF"};
    if (bytes.starts_with(utf8_bom)) {
        bytes.remove_prefix(utf8_bom.size());
    }
    Program program;
    std::size_t number = 0;
    while (!bytes.empty()) {
        ++number;
        const auto end = bytes.find('\n');
        auto line = bytes.substr(0, end);
        bytes = end == std::string_view::npos ? std::string_view{} : bytes.substr(end + 1);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        auto stripped = strip_comments(line);
        if (const auto* failure = std::get_if<Failure>(&stripped)) {
            return Failure{"source line " + std::to_string(number) + ": " + failure->detail, {}};
        }
        auto command = std::get<std::string>(std::move(stripped));
        if (command.size() > line_limit) {
            return Failure{"source line " + std::to_string(number) + " exceeds the line limit", {}};
        }
        if (!command.empty()) {
            program.lines.push_back({number, std::move(command)});
        }
    }
    if (program.lines.empty()) {
        return Failure{"program contains no sendable lines", {}};
    }
    return program;
}

void apply_program_modes(ModalState& state, std::string_view line) {
    BlockWords block;
    while (!line.empty()) {
        const char letter = line.front();
        line.remove_prefix(1);
        const auto end = line.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ");
        if (!is_word_letter(letter) || !apply_word(state, block, letter, line.substr(0, end))) {
            state.supported = false;
        }
        line = end == std::string_view::npos ? std::string_view{} : line.substr(end);
    }
    if (block.feed) {
        if (!state.units || !state.feed_per_minute || *block.feed <= 0) {
            state.supported = false;
        } else {
            state.feed_mm_per_min =
                *block.feed * (state.units == Units::inch ? kMillimetersPerInch : 1.0);
        }
    }
    if (is_arc(state.motion) && (block.x_or_y || block.z || block.arc_center || block.radius)) {
        if (state.plane != Plane::xy || block.radius || block.z || !block.arc_center) {
            state.supported = false;
        }
    }
}

bool is_recovery_modal(const ModalState& state) {
    if (!state.supported || !state.units || !state.distance || !state.motion || !state.plane ||
        !state.work_system || !state.spindle || !state.feed_per_minute) {
        return false;
    }
    const bool valid_modes =
        (*state.units == Units::mm || *state.units == Units::inch) &&
        (*state.distance == DistanceMode::absolute ||
         *state.distance == DistanceMode::incremental) &&
        (*state.motion == MotionMode::rapid || *state.motion == MotionMode::linear ||
         is_arc(state.motion)) &&
        (*state.plane == Plane::xy || *state.plane == Plane::zx || *state.plane == Plane::yz) &&
        *state.work_system >= kFirstWorkSystem && *state.work_system <= kLastWorkSystem;
    const bool has_feed = state.motion == MotionMode::rapid ||
                          (state.feed_mm_per_min && std::isfinite(*state.feed_mm_per_min) &&
                           *state.feed_mm_per_min > 0);
    const bool has_spindle =
        state.spindle == Spindle::off ||
        ((state.spindle == Spindle::clockwise || state.spindle == Spindle::counterclockwise) &&
         state.spindle_rpm && std::isfinite(*state.spindle_rpm) && *state.spindle_rpm > 0);
    return valid_modes && has_feed && has_spindle;
}

Coordinates normalize_coordinates(const ExtendedCoordinates& positions, Units units) {
    const auto factor = units == Units::inch ? kMillimetersPerInch : 1.0;
    return {positions.x * factor, positions.y * factor, positions.z * factor, positions.a};
}

PositionFrames resolve_frames(PositionFrames observed, bool setup_verified) {
    observed.verified = false;
    if (!setup_verified || !observed.offset) {
        return observed;
    }
    if (observed.machine && !observed.work) {
        observed.work = translate(*observed.machine, *observed.offset, -1.0);
    } else if (observed.work && !observed.machine) {
        observed.machine = translate(*observed.work, *observed.offset, 1.0);
    }
    if (observed.machine && observed.work) {
        observed.verified =
            agrees(*observed.work, translate(*observed.machine, *observed.offset, -1.0));
    }
    return observed;
}

std::string_view job_status(JobState state) {
    switch (state) {
        case JobState::running:
        case JobState::draining:
        case JobState::hold_requested:
        case JobState::resuming:
        case JobState::stopping:
        case JobState::finishing:
        case JobState::finalizing:
            return "running";
        case JobState::power_interrupting:
            return "power_interrupting";
        case JobState::held:
            return "paused";
        case JobState::completed:
            return "completed";
        case JobState::stopped:
            return "stopped";
        case JobState::aborted:
            return "aborted";
        case JobState::interrupted:
            return "interrupted";
        case JobState::failed:
            return "failed";
        case JobState::uncertain:
            return "uncertain";
    }
    return "uncertain";
}

}  // namespace sentinel::core
