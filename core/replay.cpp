#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <locale>
#include <numbers>
#include <sstream>
#include <utility>

#include "sentinel/core/recovery.hpp"

namespace sentinel::core {
namespace {

constexpr auto kMetricPerInch = 25.4;
constexpr auto kPercent = 100.0;
constexpr auto kFeedDecimals = 6;
constexpr auto kMinimumWireFeed = 0.000001;
constexpr auto kXAxis = 0;
constexpr auto kYAxis = 1;
constexpr auto kZAxis = 2;
constexpr auto kCenterX = 3;
constexpr auto kCenterY = 4;
constexpr auto kFullCircle = 2 * std::numbers::pi;
constexpr auto kArcAbsoluteToleranceMm = 0.002;
constexpr auto kArcRelativeTolerance = 0.001;
constexpr auto kMaximumRadiusErrorMm = 0.5;
constexpr auto kArcSmallSweep = 0.0000005;
constexpr std::string_view kLetters = "XYZIJ";

struct Shape {
    std::array<std::optional<double>, kLetters.size()> values;
    bool explicit_motion = false;
    bool explicit_feed = false;
    bool invalid = false;
};

std::optional<double> number(std::string_view word) {
    std::istringstream input{std::string{word}};
    input.imbue(std::locale::classic());
    double value{};
    if (!(input >> std::noskipws >> value) || !input.eof() || !std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

bool motion_word(std::string_view code) {
    const auto digit = code.find_first_not_of('0');
    if (digit == std::string_view::npos) {
        return !code.empty();
    }
    const auto rest = code.substr(digit);
    return rest == "1" || rest == "2" || rest == "3";
}

Shape shape(std::string_view line) {
    Shape result;
    while (!line.empty()) {
        const auto letter = line.front();
        line.remove_prefix(1);
        const auto end = line.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ");
        const auto word = line.substr(0, end);
        const auto index = kLetters.find(letter);
        if (index != std::string_view::npos) {
            auto& value = result.values.at(index);
            if (value) {
                result.invalid = true;
            }
            value = number(word);
            result.invalid = result.invalid || !value;
        } else if (letter == 'G' && motion_word(word)) {
            result.invalid = result.invalid || result.explicit_motion;
            result.explicit_motion = true;
        } else if (letter == 'F') {
            result.invalid = result.invalid || result.explicit_feed;
            result.explicit_feed = true;
        }
        line.remove_prefix(word.size());
    }
    return result;
}

std::string_view motion_word(MotionMode mode) {
    switch (mode) {
        case MotionMode::rapid:
            return "G0";
        case MotionMode::linear:
            return "G1";
        case MotionMode::clockwise:
            return "G2";
        case MotionMode::counterclockwise:
            return "G3";
    }
    return {};
}

bool has_axes(const Shape& block) {
    return block.values.at(kXAxis) || block.values.at(kYAxis) || block.values.at(kZAxis);
}

double endpoint(double from, const std::optional<double>& value, const ModalState& modes) {
    if (!value) {
        return from;
    }
    const auto scaled = *value * (modes.units == Units::inch ? kMetricPerInch : 1);
    return modes.distance == DistanceMode::incremental ? from + scaled : scaled;
}

Coordinates endpoint(const Coordinates& from, const Shape& block, const ModalState& modes) {
    return {endpoint(from.x_mm, block.values.at(kXAxis), modes),
            endpoint(from.y_mm, block.values.at(kYAxis), modes),
            endpoint(from.z_mm, block.values.at(kZAxis), modes), std::nullopt};
}

std::optional<double> arc_distance(const Coordinates& from, const Coordinates& destination,
                                   const Shape& block, const ModalState& modes) {
    const auto& center_x = block.values.at(kCenterX);
    const auto& center_y = block.values.at(kCenterY);
    if (modes.plane != Plane::xy || block.values.at(kZAxis) || (!center_x && !center_y)) {
        return std::nullopt;
    }
    const auto scale = modes.units == Units::inch ? kMetricPerInch : 1;
    const auto start_x = -center_x.value_or(0) * scale;
    const auto start_y = -center_y.value_or(0) * scale;
    const auto end_x = destination.x_mm - from.x_mm + start_x;
    const auto end_y = destination.y_mm - from.y_mm + start_y;
    const auto radius = std::hypot(start_x, start_y);
    const auto error = std::abs(std::hypot(end_x, end_y) - radius);
    if (radius <= 0 || error > kMaximumRadiusErrorMm ||
        error > std::max(kArcAbsoluteToleranceMm, radius * kArcRelativeTolerance)) {
        return std::nullopt;
    }
    const auto start = std::atan2(start_y, start_x);
    const auto end = std::atan2(end_y, end_x);
    auto sweep = modes.motion == MotionMode::clockwise ? start - end : end - start;
    if (sweep < kArcSmallSweep) {
        sweep += kFullCircle;
    }
    return sweep * radius;
}

std::string feed_command(std::string_view line, double feed) {
    std::string text;
    while (!line.empty()) {
        const auto end = line.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ", 1);
        const auto word = line.substr(0, end);
        if (!word.starts_with('F')) {
            text += word;
        }
        line.remove_prefix(word.size());
    }
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << text << 'F' << std::fixed << std::setprecision(kFeedDecimals) << feed;
    return output.str();
}

struct Reentry {
    ModalState modes;
    Coordinates position;
    double traveled_mm = 0;
    bool restore_feed = false;
    bool inherit_motion = true;
};

std::optional<Failure> reentry_block(Reentry& replay, const ProgramLine& line, const Shape& block,
                                     const SoftResume& soft, std::string& replacement) {
    if (replay.traveled_mm >= soft.distance_mm && !replay.restore_feed) {
        return std::nullopt;
    }
    if (!has_axes(block)) {
        return std::nullopt;
    }
    const auto target = endpoint(replay.position, block, replay.modes);
    const auto mode = replay.modes.motion.value_or(MotionMode::rapid);
    const auto moved_from = std::exchange(replay.position, target);
    if (mode == MotionMode::rapid) {
        return std::nullopt;
    }
    const auto length = mode == MotionMode::linear
                            ? std::optional{distance_mm(moved_from, target)}
                            : arc_distance(moved_from, target, block, replay.modes);
    const auto programmed = replay.modes.feed_mm_per_min.value_or(0);
    if (!length || !std::isfinite(*length) || programmed <= 0) {
        return Failure{"missing feed or unsupported geometry at source line " +
                           std::to_string(line.source_line),
                       {}};
    }
    const bool reduced = replay.traveled_mm < soft.distance_mm;
    const auto scale = reduced ? soft.feed_percent / kPercent : 1;
    const auto units = replay.modes.units == Units::inch ? kMetricPerInch : 1;
    const auto wire =
        replacement.empty() ? std::string_view(line.text) : std::string_view(replacement);
    const auto feed = programmed * scale / units;
    if (feed < kMinimumWireFeed) {
        return Failure{
            "soft-resume feed is too small at source line " + std::to_string(line.source_line), {}};
    }
    replacement = feed_command(wire, feed);
    replay.restore_feed = reduced;
    replay.traveled_mm += *length;
    return std::nullopt;
}

std::optional<Failure> plan_block(Reentry& replay, const ProgramLine& line,
                                  const std::optional<SoftResume>& soft, std::string& replacement) {
    const auto expected_work_system = replay.modes.work_system;
    const auto block = shape(line.text);
    apply_program_modes(replay.modes, line.text);
    if (!replay.modes.supported || block.invalid ||
        replay.modes.work_system != expected_work_system ||
        (!has_axes(block) && (block.values.at(kCenterX) || block.values.at(kCenterY)))) {
        return Failure{
            "unsupported replay block at source line " + std::to_string(line.source_line), {}};
    }
    if (replay.inherit_motion && !block.explicit_motion && has_axes(block)) {
        replacement =
            std::string(motion_word(replay.modes.motion.value_or(MotionMode::rapid))) + line.text;
    }
    replay.inherit_motion = replay.inherit_motion && !block.explicit_motion && !has_axes(block);
    if (soft) {
        return reentry_block(replay, line, block, *soft, replacement);
    }
    return std::nullopt;
}

}  // namespace

std::optional<Failure> prepare_replay(Program& program, const ReplayStart& start,
                                      const std::optional<SoftResume>& soft,
                                      std::size_t line_limit) {
    if (start.completed >= program.lines.size() || !is_recovery_modal(start.modes)) {
        return Failure{"checkpoint has no replayable suffix or modal state", {}};
    }
    program.wire_overrides.clear();
    Reentry replay{start.modes, start.work};
    for (std::size_t index = start.completed; index < program.lines.size(); ++index) {
        const auto& line = program.lines.at(index);
        if (line.text.size() > line_limit) {
            return Failure{"recovery source line exceeds the controller line limit", {}};
        }
        if (index + 1 == program.lines.size() && (line.text == "M2" || line.text == "M30")) {
            continue;
        }
        std::string replacement;
        if (auto failure = plan_block(replay, line, soft, replacement)) {
            return failure;
        }
        if (replacement.size() > line_limit) {
            return Failure{"recovery command exceeds the controller line limit", {}};
        }
        if (!replacement.empty()) {
            program.wire_overrides.emplace(index, std::move(replacement));
        }
    }
    return std::nullopt;
}

}  // namespace sentinel::core
