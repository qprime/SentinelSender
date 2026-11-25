#include "sentinel/core/preflight.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <string_view>
#include <utility>

#include "sentinel/core/recovery.hpp"

namespace sentinel::core {
namespace {

constexpr double kIncrementalArcCenters = 91.1;
constexpr int kFirstWorkSystem = 54;
constexpr int kLastWorkSystem = 59;
constexpr int kPlaneXY = 17;
constexpr int kPlaneZX = 18;
constexpr int kPlaneYZ = 19;
constexpr int kInches = 20;
constexpr int kMillimeters = 21;
constexpr int kCancelCutterCompensation = 40;
constexpr int kAbsolute = 90;
constexpr int kIncremental = 91;
constexpr int kFeedPerMinute = 94;
constexpr int kProgramEnd = 2;
constexpr int kSpindleClockwise = 3;
constexpr int kSpindleCounterclockwise = 4;
constexpr int kSpindleOff = 5;
constexpr int kMistCoolant = 7;
constexpr int kFloodCoolant = 8;
constexpr int kCoolantOff = 9;
constexpr int kProgramEndAndReset = 30;
constexpr int kMaxLineNumber = 9'999'999;
constexpr std::size_t kWordLetters = 26;
constexpr double kHalfStep = 0.5;
constexpr double kGeneratedWireErrorMm = 0.0000005;
constexpr std::size_t kZAxis = 2;
constexpr double kRotationErrorDivisor = 8;
constexpr double kRotationStepSquaredFactor = 18;
constexpr double kMillimetersPerInch = 25.4;
constexpr double kArcAngleEpsilon = 0.0000005;
constexpr double kArcAbsoluteToleranceMm = 0.005;
constexpr double kArcRelativeTolerance = 0.001;
constexpr double kArcMaximumErrorMm = 0.5;
constexpr double kFullTurn = 2 * std::numbers::pi;
constexpr std::size_t kMaxSignificantDigits = 8;
constexpr double kControllerRoundoff = 8 * std::numeric_limits<float>::epsilon();
constexpr double kMaxArcToleranceRatio = 0.05;
constexpr double kMaxRotationStepsWithoutCorrection = 256;
constexpr double kArcRotationRoundoff = kMaxRotationStepsWithoutCorrection * kControllerRoundoff;

using Point = std::array<double, 3>;
using AxisWords = std::array<std::optional<double>, 3>;

constexpr Point xyz(const Coordinates& point) { return {point.x_mm, point.y_mm, point.z_mm}; }

struct Bounds {
    Point minimum;
    Point maximum;
    Point half_step;

    [[nodiscard]] bool contains(std::size_t axis, double value, double uncertainty = 0) const {
        return std::isfinite(value) && value - uncertainty >= minimum.at(axis) &&
               value + uncertainty <= maximum.at(axis);
    }
};

struct Range {
    double minimum;
    double maximum;
};

Range starting_position_range(double position, double report_error, Range steps_per_mm) {
    const double low = position - report_error;
    const double high = position + report_error;
    if (steps_per_mm.minimum <= 0) {
        return {low, high};
    }
    // Intersect the report's precision interval with the possible whole-step positions.
    const double first_step =
        std::ceil(std::min(low * steps_per_mm.minimum, low * steps_per_mm.maximum));
    const double last_step =
        std::floor(std::max(high * steps_per_mm.minimum, high * steps_per_mm.maximum));
    return {std::max(low, std::min(first_step / steps_per_mm.minimum,
                                   first_step / steps_per_mm.maximum)),
            std::min(high,
                     std::max(last_step / steps_per_mm.minimum, last_step / steps_per_mm.maximum))};
}

Range step_calibration(const TravelPrecision& precision, std::size_t axis) {
    const auto steps = precision.steps_per_mm.at(axis);
    return {steps - precision.step_setting_uncertainty, steps + precision.step_setting_uncertainty};
}

Range rounded_position_range(Range target, Range calibration) {
    const auto low = std::round(
        std::min(target.minimum * calibration.minimum, target.minimum * calibration.maximum));
    const auto high = std::round(
        std::max(target.maximum * calibration.minimum, target.maximum * calibration.maximum));
    return {std::min(low / calibration.minimum, low / calibration.maximum),
            std::max(high / calibration.minimum, high / calibration.maximum)};
}

bool contains_range(const Bounds& bounds, std::size_t axis, Range range) {
    return range.minimum <= range.maximum && bounds.contains(axis, range.minimum) &&
           bounds.contains(axis, range.maximum);
}

Range measured_position_range(double position, const TravelPrecision& precision, std::size_t axis) {
    return starting_position_range(
        position, precision.position_uncertainty_mm + kControllerRoundoff * std::abs(position),
        step_calibration(precision, axis));
}

struct Block {
    AxisWords target;
    AxisWords center;
    std::optional<MotionMode> motion;
    std::optional<DistanceMode> distance;
    std::optional<Plane> plane;
    std::optional<Units> units;
    std::optional<int> work_system;
    std::optional<double> dwell_seconds;
    bool dwell = false;
    bool program_end = false;
    bool starts_spindle = false;
};

template <typename Value>
bool set_word(std::optional<Value>& field, Value value) {
    if (field) {
        return false;
    }
    field = value;
    return true;
}

std::optional<double> read_number(std::string_view text) {
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.starts_with('-')) {
            return std::nullopt;
        }
    }
    if (text.empty()) {
        return std::nullopt;
    }
    // GRBL can drop digits after the eighth. Reject values whose meaning would change.
    std::size_t digits = 0;
    bool fractional = false;
    for (const char byte : text) {
        if (byte == '.') {
            fractional = true;
        } else if (byte >= '0' && byte <= '9' && ++digits > kMaxSignificantDigits &&
                   (!fractional || byte != '0')) {
            return std::nullopt;
        }
    }
    double value{};
    const auto* end = std::to_address(text.end());
    const auto parsed = std::from_chars(text.data(), end, value, std::chars_format::fixed);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

bool accept_g_word(Block& block, double value) {
    if (value == kIncrementalArcCenters) {
        return true;
    }
    if (value < 0 || value > kFeedPerMinute || value != std::trunc(value)) {
        return false;
    }
    const auto code = static_cast<int>(value);
    if (code >= kFirstWorkSystem && code <= kLastWorkSystem) {
        return set_word(block.work_system, code);
    }
    switch (code) {
        case 0:
            return set_word(block.motion, MotionMode::rapid);
        case 1:
            return set_word(block.motion, MotionMode::linear);
        case 2:
            return set_word(block.motion, MotionMode::clockwise);
        case 3:
            return set_word(block.motion, MotionMode::counterclockwise);
        case 4:
            return !std::exchange(block.dwell, true);
        case kPlaneXY:
            return set_word(block.plane, Plane::xy);
        case kPlaneZX:
            return set_word(block.plane, Plane::zx);
        case kPlaneYZ:
            return set_word(block.plane, Plane::yz);
        case kInches:
            return set_word(block.units, Units::inch);
        case kMillimeters:
            return set_word(block.units, Units::mm);
        case kCancelCutterCompensation:
        case kFeedPerMinute:
            return true;
        case kAbsolute:
            return set_word(block.distance, DistanceMode::absolute);
        case kIncremental:
            return set_word(block.distance, DistanceMode::incremental);
        default:
            return false;
    }
}

bool accept_word(Block& block, char letter, double value) {
    switch (letter) {
        case 'G':
            return accept_g_word(block, value);
        case 'M':
            if (value == kProgramEnd || value == kProgramEndAndReset) {
                return !std::exchange(block.program_end, true);
            }
            if (value == kSpindleClockwise || value == kSpindleCounterclockwise) {
                block.starts_spindle = true;
                return true;
            }
            return value == kSpindleOff || value == kMistCoolant || value == kFloodCoolant ||
                   value == kCoolantOff;
        case 'X':
        case 'Y':
        case 'Z':
            return set_word(block.target.at(static_cast<std::size_t>(letter - 'X')), value);
        case 'I':
        case 'J':
        case 'K':
            return set_word(block.center.at(static_cast<std::size_t>(letter - 'I')), value);
        case 'P':
            return value >= 0 && set_word(block.dwell_seconds, value);
        case 'F':
        case 'S':
            return value >= 0;
        case 'N':
            return value >= 0 && value <= kMaxLineNumber && value == std::trunc(value);
        default:
            return false;
    }
}

Result<Block> read_block(std::string_view text) {
    Block block{};
    std::array<bool, kWordLetters> seen{};
    while (!text.empty()) {
        const char letter = text.front();
        if (letter < 'A' || letter > 'Z') {
            return Failure{"expected a G-code word", {}};
        }
        const auto end = text.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ", 1);
        const auto word = text.substr(0, end);
        const auto number = read_number(word.substr(1));
        if (!number ||
            (letter != 'G' && letter != 'M' &&
             std::exchange(seen.at(static_cast<std::size_t>(letter - 'A')), true)) ||
            !accept_word(block, letter, *number)) {
            return Failure{"cannot evaluate word " + std::string{word}, {}};
        }
        text.remove_prefix(word.size());
    }
    return block;
}

bool has_word(const AxisWords& values) {
    return std::ranges::any_of(values, [](const auto& value) { return value.has_value(); });
}

std::pair<std::size_t, std::size_t> plane_axes(Plane plane) {
    switch (plane) {
        case Plane::xy:
            return {0, 1};
        case Plane::zx:
            return {2, 0};
        case Plane::yz:
            return {1, 2};
    }
    return {0, 1};
}

double positive_turn(double angle) { return angle < 0 ? angle + kFullTurn : angle; }

std::string outside_axis(std::size_t axis) {
    return "axis " + std::string(1, std::string_view{"XYZ"}.at(axis)) +
           " outside the verified machine envelope";
}

struct Path {
    Point machine;
    Point uncertainty;
    Point offset;
    double offset_uncertainty;
    double tool_length_mm;
    double arc_tolerance_mm;
    double arc_tolerance_uncertainty_mm;
    Units units;
    DistanceMode distance;
    MotionMode motion;
    Plane plane;
    int work_system;
};

struct Target {
    Point machine;
    Point uncertainty;
};

double angular_error(double length, double uncertainty) {
    return uncertainty >= length ? std::numbers::pi : std::asin(uncertainty / length);
}

std::optional<Failure> check_arc(const Path& path, const Target& target, const Block& block,
                                 const Bounds& bounds) {
    const auto [u, v] = plane_axes(path.plane);
    const auto perpendicular = path.machine.size() - u - v;
    if (block.target.at(perpendicular)) {
        return Failure{"cannot verify helical arc interpolation", {}};
    }
    if ((!block.target.at(u) && !block.target.at(v)) || block.center.at(perpendicular) ||
        (!block.center.at(u) && !block.center.at(v))) {
        return Failure{"arc requires incremental center words in its active plane", {}};
    }
    const double scale = path.units == Units::inch ? kMillimetersPerInch : 1;
    const double start_u = -block.center.at(u).value_or(0) * scale;
    const double start_v = -block.center.at(v).value_or(0) * scale;
    const double end_u = (target.machine.at(u) - path.machine.at(u)) + start_u;
    const double end_v = (target.machine.at(v) - path.machine.at(v)) + start_v;
    const double radius = std::hypot(start_u, start_v);
    const double end_radius = std::hypot(end_u, end_v);
    const double error = std::abs(end_radius - radius);
    if (radius <= 0 || error > kArcMaximumErrorMm ||
        error > std::max(kArcAbsoluteToleranceMm, radius * kArcRelativeTolerance)) {
        return Failure{"invalid arc radius", {}};
    }
    const double radius_uncertainty = kControllerRoundoff * radius;
    const double tolerance_ratio =
        (path.arc_tolerance_mm + path.arc_tolerance_uncertainty_mm) / (radius - radius_uncertainty);
    const double minimum_ratio =
        (path.arc_tolerance_mm - path.arc_tolerance_uncertainty_mm) / (radius + radius_uncertainty);
    constexpr auto interpolation_failure =
        "cannot verify arc interpolation at the controller's arc tolerance ($12)";
    if (minimum_ratio <= 0 || tolerance_ratio > kMaxArcToleranceRatio) {
        return Failure{interpolation_failure, {}};
    }
    const double max_segments =
        (kFullTurn + kArcAngleEpsilon) / (2 * std::sqrt(minimum_ratio * (2 - minimum_ratio)));
    if (max_segments * (1 + kControllerRoundoff) >= std::numeric_limits<std::uint16_t>::max()) {
        return Failure{interpolation_failure, {}};
    }
    // With at least two segments, flooring the segment count bounds the rotation step
    // by 3*sqrt(2*tolerance/radius). The firmware's polynomial rotation contracts at
    // that angle in exact arithmetic. Allow for its accumulated angular deviation.
    const double rotation_step_squared = kRotationStepSquaredFactor * tolerance_ratio;
    const double rotation_step = std::sqrt(rotation_step_squared);
    const double interpolation_angle_error =
        kFullTurn * rotation_step_squared * rotation_step_squared / kRotationErrorDivisor +
        kArcRotationRoundoff;
    const double radial_error =
        radius *
        (std::min(1.0, kFullTurn * rotation_step_squared * rotation_step / kRotationErrorDivisor) +
         kArcRotationRoundoff);
    const double direction = path.motion == MotionMode::clockwise ? -1 : 1;
    const double start_angle = std::atan2(start_v, start_u);
    const double signed_turn =
        std::atan2(start_u * end_v - start_v * end_u, start_u * end_u + start_v * end_v);
    const double directed_turn = direction * signed_turn;
    const double start_error = angular_error(radius, radius_uncertainty);
    const auto displacement_error = [&path, &target, &block](std::size_t axis) {
        return block.target.at(axis) ? path.uncertainty.at(axis) + target.uncertainty.at(axis) : 0;
    };
    const double turn_error =
        start_error +
        angular_error(end_radius, std::hypot(displacement_error(u), displacement_error(v)) +
                                      radius_uncertainty) +
        kArcAngleEpsilon;
    // A sweep that might wrap at GRBL's direction threshold can cover the entire circle.
    const bool might_wrap = std::abs(directed_turn - kArcAngleEpsilon) <= turn_error;
    const double sweep =
        directed_turn <= kArcAngleEpsilon ? directed_turn + kFullTurn : directed_turn;
    struct Extremum {
        std::size_t axis;
        double angle;
        double center_relative;
        double radial_sign;
    };
    constexpr double quarter_turn = std::numbers::pi / 2;
    const std::array extrema{Extremum{u, 0, start_u, 1}, Extremum{v, quarter_turn, start_v, 1},
                             Extremum{u, 2 * quarter_turn, start_u, -1},
                             Extremum{v, 3 * quarter_turn, start_v, -1}};
    const double angular_margin = start_error + interpolation_angle_error;
    const double sector_start = start_angle - direction * angular_margin;
    const double sector_end = start_angle + direction * (sweep + turn_error + angular_margin);
    for (const auto& extremum : extrema) {
        const double travel =
            positive_turn(std::remainder(direction * (extremum.angle - start_angle), kFullTurn));
        const bool reaches_cardinal = might_wrap || travel <= sweep + turn_error + angular_margin ||
                                      travel >= kFullTurn - angular_margin;
        const double projection = reaches_cardinal
                                      ? 1
                                      : std::max(std::cos(extremum.angle - sector_start),
                                                 std::cos(extremum.angle - sector_end));
        const double coordinate = path.machine.at(extremum.axis) - extremum.center_relative +
                                  extremum.radial_sign * radius * projection;
        const double uncertainty = path.uncertainty.at(extremum.axis) + 2 * radius_uncertainty +
                                   kControllerRoundoff * std::abs(coordinate) + radial_error;
        if (!bounds.contains(extremum.axis, coordinate,
                             uncertainty + bounds.half_step.at(extremum.axis))) {
            return Failure{outside_axis(extremum.axis) + " during arc sweep", {}};
        }
    }
    return std::nullopt;
}

Result<Target> resolve_target(const Path& path, const Block& block, const Bounds& bounds) {
    const double scale = path.units == Units::inch ? kMillimetersPerInch : 1;
    Target target{path.machine, path.uncertainty};
    for (std::size_t axis = 0; axis < target.machine.size(); ++axis) {
        if (const auto value = block.target.at(axis)) {
            const bool absolute = path.distance == DistanceMode::absolute;
            const double origin = absolute ? path.offset.at(axis) : path.machine.at(axis);
            const double uncertainty =
                absolute ? path.offset_uncertainty : path.uncertainty.at(axis);
            const double delta = *value * scale;
            const double tool_roundoff =
                absolute && axis == 2 ? 2 * std::abs(path.tool_length_mm) : 0;
            target.machine.at(axis) = origin + delta;
            target.uncertainty.at(axis) =
                uncertainty +
                kControllerRoundoff * (std::abs(origin) + std::abs(delta) + tool_roundoff);
            if (!bounds.contains(axis, target.machine.at(axis),
                                 target.uncertainty.at(axis) + bounds.half_step.at(axis))) {
                return Failure{outside_axis(axis), {}};
            }
        }
    }
    return target;
}

std::optional<Failure> advance_path(Path& path, const Block& block, const Bounds& bounds,
                                    bool last) {
    const bool has_target = has_word(block.target);
    const bool has_center = has_word(block.center);
    if (block.dwell != block.dwell_seconds.has_value() ||
        (block.dwell && (has_target || has_center || block.motion)) ||
        (block.program_end && (!last || has_target || has_center || block.motion || block.dwell))) {
        return Failure{"cannot evaluate dwell or program end block", {}};
    }
    if (block.work_system && *block.work_system != path.work_system) {
        return Failure{"cannot verify offset for selected work coordinate system", {}};
    }
    path.units = block.units.value_or(path.units);
    path.distance = block.distance.value_or(path.distance);
    path.motion = block.motion.value_or(path.motion);
    path.plane = block.plane.value_or(path.plane);
    const bool arc =
        path.motion == MotionMode::clockwise || path.motion == MotionMode::counterclockwise;
    if (!has_target && !has_center) {
        if (arc && block.motion) {
            return Failure{"arc has no geometry", {}};
        }
        return std::nullopt;
    }
    const auto resolved = resolve_target(path, block, bounds);
    if (const auto* failure = std::get_if<Failure>(&resolved)) {
        return *failure;
    }
    const auto& target = std::get<Target>(resolved);
    if (arc) {
        if (auto failure = check_arc(path, target, block, bounds)) {
            return failure;
        }
    } else if (has_center) {
        return Failure{"center words require arc motion", {}};
    }
    path.machine = target.machine;
    path.uncertainty = target.uncertainty;
    return std::nullopt;
}

std::optional<Failure> check_measured_travel_start(const Coordinates& start, const Bounds& bounds,
                                                   const TravelPrecision& precision) {
    const auto position = xyz(start);
    for (std::size_t axis = 0; axis < position.size(); ++axis) {
        if (step_calibration(precision, axis).minimum <= 0 ||
            !contains_range(bounds, axis,
                            measured_position_range(position.at(axis), precision, axis))) {
            return Failure{"cannot verify starting machine position: " + outside_axis(axis), {}};
        }
    }
    return std::nullopt;
}

std::optional<Failure> check_clearance_target(const ClearanceMoveEvidence& move,
                                              const Bounds& bounds,
                                              const TravelPrecision& precision) {
    const auto target = xyz(move.target_machine);
    const bool traverse = move.kind == ClearanceMoveKind::traverse;
    for (std::size_t axis = 0; axis < target.size(); ++axis) {
        if (traverse == (axis == kZAxis)) {
            continue;
        }
        const auto value = target.at(axis);
        const auto uncertainty = kGeneratedWireErrorMm + kControllerRoundoff * std::abs(value);
        const auto calibration = step_calibration(precision, axis);
        if (calibration.minimum <= 0 ||
            !contains_range(
                bounds, axis,
                rounded_position_range({value - uncertainty, value + uncertainty}, calibration))) {
            return Failure{"generated clearance move: " + outside_axis(axis), {}};
        }
    }
    return std::nullopt;
}

double rounded_to_step(double position, double steps_per_mm) {
    return std::round(position * steps_per_mm) / steps_per_mm;
}

Failure at_line(const ProgramLine& line, const Failure& failure) {
    return {"source line " + std::to_string(line.source_line) + ": " + failure.detail, {}};
}

bool changes_marker_step(const Path& before, const Path& after, const TravelPrecision& precision) {
    for (std::size_t axis = 0; axis < kZAxis; ++axis) {
        const auto range = [axis, &precision](const Path& path) {
            const auto position = path.machine.at(axis);
            const auto uncertainty = path.uncertainty.at(axis);
            return rounded_position_range({position - uncertainty, position + uncertainty},
                                          step_calibration(precision, axis));
        };
        const auto before_steps = range(before);
        const auto after_steps = range(after);
        if (before_steps.maximum < after_steps.minimum ||
            after_steps.maximum < before_steps.minimum) {
            return true;
        }
    }
    return false;
}

std::optional<Failure> check_marker_block(const Block& block, const Path& before, const Path& after,
                                          const PreflightStart& start, bool& drawing) {
    if (block.starts_spindle) {
        return Failure{"marker program requests spindle motion", {}};
    }
    constexpr double kToleranceMm = 0.001;
    const auto work_zero = after.offset.at(2);
    if (after.machine.at(2) < work_zero - kManagedPositionToleranceMm ||
        (after.plane != Plane::xy && has_word(block.center))) {
        return Failure{"marker program may move below work Z zero", {}};
    }
    if (drawing) {
        return std::nullopt;
    }
    const auto xy_from_entry = [&start](const Path& point) {
        return std::hypot(point.machine.at(0) - start.machine.x_mm,
                          point.machine.at(1) - start.machine.y_mm);
    };
    const auto xy_delta = std::hypot(after.machine.at(0) - before.machine.at(0),
                                     after.machine.at(1) - before.machine.at(1));
    const bool has_center = has_word(block.center);
    constexpr std::string_view kEntryFailure =
        "first marker stroke must start at the declared entry at work Z zero";
    if (after.motion == MotionMode::rapid || (xy_delta <= kToleranceMm && !has_center)) {
        if (xy_from_entry(after) > kManagedPositionToleranceMm) {
            return Failure{std::string{kEntryFailure}, {}};
        }
        return std::nullopt;
    }
    if (xy_from_entry(before) > kManagedPositionToleranceMm ||
        std::abs(before.machine.at(2) - work_zero) > kManagedPositionToleranceMm ||
        std::abs(after.machine.at(2) - work_zero) > kManagedPositionToleranceMm) {
        return Failure{std::string{kEntryFailure}, {}};
    }
    const auto xy_steps = std::min(start.steps_per_mm.at(0), start.steps_per_mm.at(1));
    const auto minimum_stroke =
        1 / (xy_steps - start.steps_per_mm_uncertainty) + 2 * start.position_uncertainty_mm;
    const auto scale = after.units == Units::inch ? kMillimetersPerInch : 1;
    const auto full_circle_radius =
        has_center && xy_delta == 0
            ? scale * std::hypot(block.center.at(0).value_or(0), block.center.at(1).value_or(0))
            : 0;
    const TravelPrecision precision{start.steps_per_mm, start.steps_per_mm_uncertainty,
                                    start.position_uncertainty_mm};
    if (full_circle_radius <= minimum_stroke && !changes_marker_step(before, after, precision)) {
        return Failure{"first marker stroke is too small to verify at controller step resolution",
                       {}};
    }
    drawing = true;
    return std::nullopt;
}

}  // namespace

std::optional<Failure> check_probe_travel(const Coordinates& start, double travel_mm,
                                          const Envelope& envelope,
                                          const TravelPrecision& precision) {
    const Bounds bounds{xyz(envelope.minimum), xyz(envelope.maximum), {}};
    if (const auto failure = check_measured_travel_start(start, bounds, precision)) {
        return failure;
    }
    const auto range = measured_position_range(start.z_mm, precision, kZAxis);
    const auto rounding =
        kGeneratedWireErrorMm + kControllerRoundoff * (std::abs(start.z_mm) + travel_mm);
    const auto target = rounded_position_range(
        {range.minimum - travel_mm - rounding, range.maximum - travel_mm + rounding},
        step_calibration(precision, kZAxis));
    if (!contains_range(bounds, kZAxis, target)) {
        return Failure{"Z probe stroke: " + outside_axis(kZAxis), {}};
    }
    return std::nullopt;
}

std::optional<Failure> check_clearance_move(const Coordinates& start,
                                            const ClearanceMoveEvidence& move,
                                            const Envelope& envelope,
                                            const TravelPrecision& precision) {
    const Bounds bounds{xyz(envelope.minimum), xyz(envelope.maximum), {}};
    if (const auto failure = check_measured_travel_start(start, bounds, precision)) {
        return failure;
    }
    return check_clearance_target(move, bounds, precision);
}

double clearance_readback_tolerance_mm(const TravelPrecision& precision, double z_mm) {
    const auto calibration = step_calibration(precision, kZAxis);
    const auto step_error = calibration.minimum > 0 ? kHalfStep / calibration.minimum : 0;
    return precision.position_uncertainty_mm + kGeneratedWireErrorMm +
           kControllerRoundoff * std::abs(z_mm) + step_error;
}

Result<Coordinates> preflight_program(const Program& program, const PreflightStart& start,
                                      const Envelope& envelope, bool marker,
                                      const std::stop_token& stop) {
    const auto& modes = start.modes;
    if (!modes.supported || !modes.units || !modes.distance || !modes.motion || !modes.plane ||
        !modes.work_system || !modes.feed_per_minute) {
        return Failure{"run requires verified controller modal state", {}};
    }
    Bounds bounds{xyz(envelope.minimum), xyz(envelope.maximum), {}};
    Path path{xyz(start.machine),
              {},
              xyz(start.work_offset),
              start.offset_uncertainty_mm,
              start.tool_length_mm,
              start.arc_tolerance_mm,
              start.arc_tolerance_uncertainty_mm,
              *modes.units,
              *modes.distance,
              *modes.motion,
              *modes.plane,
              *modes.work_system};
    for (std::size_t axis = 0; axis < path.machine.size(); ++axis) {
        const double position = path.machine.at(axis);
        const double report_error =
            start.position_uncertainty_mm + kControllerRoundoff * std::abs(position);
        const double steps = start.steps_per_mm.at(axis);
        const Range calibration{steps - start.steps_per_mm_uncertainty,
                                steps + start.steps_per_mm_uncertainty};
        const auto range = starting_position_range(position, report_error, calibration);
        if (range.minimum > range.maximum || !bounds.contains(axis, range.minimum) ||
            !bounds.contains(axis, range.maximum)) {
            return Failure{"starting machine position: " + outside_axis(axis), {}};
        }
        const double half_step = calibration.minimum > 0 ? kHalfStep / calibration.minimum : 0;
        bounds.half_step.at(axis) = half_step;
        path.uncertainty.at(axis) =
            std::max(std::abs(position - range.minimum), std::abs(range.maximum - position)) +
            half_step;
    }
    bool drawing = false;
    for (std::size_t index = 0; index < program.lines.size(); ++index) {
        if (stop.stop_requested()) {
            return Failure{"program travel check cancelled", {}};
        }
        const auto& line = program.lines.at(index);
        const auto block = read_block(line.text);
        if (const auto* failure = std::get_if<Failure>(&block)) {
            return at_line(line, *failure);
        }
        const auto& parsed = std::get<Block>(block);
        const auto before = path;
        if (const auto failure =
                advance_path(path, parsed, bounds, index + 1 == program.lines.size())) {
            return at_line(line, *failure);
        }
        if (marker) {
            if (const auto failure = check_marker_block(parsed, before, path, start, drawing)) {
                return at_line(line, *failure);
            }
        }
    }
    if (marker && !drawing) {
        return Failure{"marker program has no XY stroke at the declared entry", {}};
    }
    return Coordinates{path.machine.at(0), path.machine.at(1), path.machine.at(2), {}};
}

Result<ManagedRunEvidence> plan_managed_run(const Program& program, const PreflightStart& start,
                                            const Envelope& envelope,
                                            const ManagedRunOptions& options,
                                            const std::stop_token& stop) {
    constexpr int kManagedWorkSystem = 54;
    if (start.modes.work_system != kManagedWorkSystem || start.modes.spindle != Spindle::off) {
        return Failure{"managed entry requires G54 with the spindle off", {}};
    }
    const TravelPrecision precision{start.steps_per_mm, start.steps_per_mm_uncertainty,
                                    start.position_uncertainty_mm};
    const Bounds bounds{xyz(envelope.minimum), xyz(envelope.maximum), {}};
    if (const auto failure = check_measured_travel_start(start.machine, bounds, precision)) {
        return *failure;
    }
    const ClearanceSettings clearance{options.settings.retract_z_mm, kManagedPositionToleranceMm};
    const auto entry = plan_clearance(envelope, {start.machine, {}, start.work_offset, true},
                                      options.entry_work, clearance);
    if (const auto* failure = std::get_if<Failure>(&entry)) {
        return Failure{"managed entry: " + failure->detail, {}};
    }
    const bool marker = options.kind == ManagedRunKind::marker;
    const auto& path = std::get<ClearancePath>(entry);
    auto program_start = start;
    const auto& target = marker ? path.target : path.above_target;
    program_start.machine = {rounded_to_step(target.x_mm, start.steps_per_mm.at(0)),
                             rounded_to_step(target.y_mm, start.steps_per_mm.at(1)),
                             rounded_to_step(target.z_mm, start.steps_per_mm.at(kZAxis)),
                             {}};
    const auto checked = preflight_program(program, program_start, envelope, marker, stop);
    if (const auto* failure = std::get_if<Failure>(&checked)) {
        return *failure;
    }
    const auto& program_end = std::get<Coordinates>(checked);
    const auto finish =
        plan_clearance(envelope, {program_end, {}, start.work_offset, true}, {}, clearance);
    if (const auto* failure = std::get_if<Failure>(&finish)) {
        return Failure{"managed finish: " + failure->detail, {}};
    }
    const auto& park = std::get<ClearancePath>(finish);
    const auto traverse = options.settings.traverse_feed_mm_per_min;
    const auto approach = options.settings.approach_feed_mm_per_min;
    ManagedRunEvidence result{options,
                              start.work_offset,
                              program_end,
                              {{ClearanceMoveKind::raise, path.raised, traverse},
                               {ClearanceMoveKind::traverse, path.above_target, traverse}},
                              {{ClearanceMoveKind::raise, park.raised, traverse},
                               {ClearanceMoveKind::traverse, park.above_target, traverse}}};
    if (marker) {
        result.entry.push_back({ClearanceMoveKind::approach, path.target, approach});
    }
    for (const auto* moves : {&result.entry, &result.finish}) {
        for (const auto& move : *moves) {
            if (const auto failure = check_clearance_target(move, bounds, precision)) {
                return *failure;
            }
        }
    }
    return result;
}

std::optional<Failure> check_program_travel(const Program& program, const PreflightStart& start,
                                            const Envelope& envelope, const std::stop_token& stop) {
    const auto result = preflight_program(program, start, envelope, false, stop);
    if (const auto* failure = std::get_if<Failure>(&result)) {
        return *failure;
    }
    return std::nullopt;
}

}  // namespace sentinel::core
