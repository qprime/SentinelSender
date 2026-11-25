#include "sentinel/machine/controller_commands.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <type_traits>

namespace sentinel::machine {
namespace {

constexpr int kCoordinateDecimals = 6;
constexpr int kFirstWorkSystem = 54;
constexpr int kLastWorkSystem = 59;
constexpr double kMetricPerInch = 25.4;

std::ostringstream gcode_numbers() {
    std::ostringstream line;
    line.imbue(std::locale::classic());
    line << std::fixed << std::setprecision(kCoordinateDecimals);
    return line;
}

constexpr char axis_letter(Axis axis) {
    switch (axis) {
        case Axis::x:
            return 'X';
        case Axis::y:
            return 'Y';
        case Axis::z:
            return 'Z';
        case Axis::all:
            return '\0';
    }
    return '\0';
}

std::optional<std::string> encode_jog(const Jog& jog) {
    const auto axis = axis_letter(jog.axis);
    if (axis == '\0' || !std::isfinite(jog.distance_mm) || !std::isfinite(jog.feed_mm_per_min) ||
        jog.distance_mm == 0 || jog.feed_mm_per_min <= 0) {
        return std::nullopt;
    }
    auto line = gcode_numbers();
    line << "$J=G91G21" << axis << jog.distance_mm << 'F' << jog.feed_mm_per_min;
    return line.str();
}

std::optional<std::string> encode_zero(Axis axis) {
    if (axis == Axis::all) {
        return "G10L20P0X0Y0Z0";
    }
    const auto letter = axis_letter(axis);
    if (letter == '\0') {
        return std::nullopt;
    }
    return std::string{"G10L20P0"} + letter + '0';
}

std::optional<std::string> encode_context(const RecoveryContext& context) {
    if (context.work_system < kFirstWorkSystem || context.work_system > kLastWorkSystem) {
        return std::nullopt;
    }
    return "M5G21G90G17G91.1G94G" + std::to_string(context.work_system);
}

std::optional<std::string> encode_move(const RecoveryMove& move, std::string_view prefix) {
    const auto& target = move.target;
    if (!std::isfinite(target.x_mm) || !std::isfinite(target.y_mm) || !std::isfinite(target.z_mm) ||
        !std::isfinite(move.feed_mm_per_min) || move.feed_mm_per_min <= 0) {
        return std::nullopt;
    }
    auto line = gcode_numbers();
    line << prefix;
    if (move.axes == RecoveryAxes::xy) {
        line << 'X' << target.x_mm << 'Y' << target.y_mm;
    } else {
        line << 'Z' << target.z_mm;
    }
    line << 'F' << move.feed_mm_per_min;
    return line.str();
}

std::optional<std::string> encode_work_xy(const SetWorkXy& offset) {
    if (!std::isfinite(offset.work_x_mm) || !std::isfinite(offset.work_y_mm)) {
        return std::nullopt;
    }
    const bool metric = offset.units == core::Units::mm;
    const double scale = metric ? 1 : kMetricPerInch;
    auto line = gcode_numbers();
    line << (metric ? "G21" : "G20") << "G10L20P1X" << offset.work_x_mm / scale << 'Y'
         << offset.work_y_mm / scale;
    return line.str();
}

std::optional<std::string> encode_probe(const ProbeZ& probe) {
    if (!std::isfinite(probe.travel_mm) || !std::isfinite(probe.feed_mm_per_min) ||
        probe.travel_mm <= 0 || probe.feed_mm_per_min <= 0) {
        return std::nullopt;
    }
    auto line = gcode_numbers();
    line << "M5G21G91G94G38.2Z-" << probe.travel_mm << 'F' << probe.feed_mm_per_min;
    return line.str();
}

std::optional<std::string> encode_probe_offset(const SetProbeOffset& offset) {
    if (!std::isfinite(offset.settled_work_z_mm)) {
        return std::nullopt;
    }
    auto line = gcode_numbers();
    line << "G21G90G10L20P0Z" << offset.settled_work_z_mm;
    return line.str();
}

std::optional<std::string> encode_spindle(const RecoverySpindle& spindle) {
    if (spindle.direction == core::Spindle::off || !std::isfinite(spindle.rpm) ||
        spindle.rpm <= 0) {
        return std::nullopt;
    }
    auto line = gcode_numbers();
    line << (spindle.direction == core::Spindle::clockwise ? "M3S" : "M4S") << spindle.rpm;
    return line.str();
}

std::optional<std::string> encode_restore(const RestoreProgramModes& restore) {
    const auto& modes = restore.modes;
    if (!core::is_recovery_modal(modes)) {
        return std::nullopt;
    }
    auto line = gcode_numbers();
    const bool inches = modes.units == core::Units::inch;
    // Arc motion is restored on the first block with geometry. GRBL rejects a bare G2/G3.
    std::string_view plane = "G17";
    if (modes.plane == core::Plane::zx) {
        plane = "G18";
    } else if (modes.plane == core::Plane::yz) {
        plane = "G19";
    }
    line << "G0" << plane << "G91.1G94" << (inches ? "G20" : "G21")
         << (modes.distance == core::DistanceMode::incremental ? "G91" : "G90") << 'G'
         << modes.work_system.value_or(kFirstWorkSystem);
    if (modes.feed_mm_per_min) {
        line << 'F' << *modes.feed_mm_per_min / (inches ? kMetricPerInch : 1);
    }
    if (modes.spindle == core::Spindle::off) {
        line << 'S' << modes.spindle_rpm.value_or(0);
    }
    return line.str();
}

bool default_report_word(std::string_view word) {
    return word == "M9" || word == "M0" || word == "M2" || word == "M30" || word == "G40" ||
           word == "G49" || word == "T0" ||
           (word.starts_with('F') && word.size() > 1 &&
            word.find_first_not_of("0.", 1) == std::string_view::npos);
}

}  // namespace

std::optional<std::string> encode_command(const ControllerCommand& command) {
    return std::visit(
        [](const auto& item) -> std::optional<std::string> {
            using Command = std::remove_cvref_t<decltype(item)>;
            if constexpr (std::is_same_v<Command, Home>) {
                return "$H";
            } else if constexpr (std::is_same_v<Command, Unlock>) {
                return "$X";
            } else if constexpr (std::is_same_v<Command, Jog>) {
                return encode_jog(item);
            } else if constexpr (std::is_same_v<Command, WorkZero>) {
                return encode_zero(item.axis);
            } else if constexpr (std::is_same_v<Command, SetWorkXy>) {
                return encode_work_xy(item);
            } else if constexpr (std::is_same_v<Command, ProbeZ>) {
                return encode_probe(item);
            } else if constexpr (std::is_same_v<Command, SetProbeOffset>) {
                return encode_probe_offset(item);
            } else if constexpr (std::is_same_v<Command, LeaveProbeMode>) {
                return "G21G90G94G0";
            } else if constexpr (std::is_same_v<Command, SpindleOff>) {
                return "M5";
            } else if constexpr (std::is_same_v<Command, ReadModes>) {
                return "$G";
            } else if constexpr (std::is_same_v<Command, ReadToolLength>) {
                return "$#";
            } else if constexpr (std::is_same_v<Command, ReadSettings>) {
                return "$$";
            } else if constexpr (std::is_same_v<Command, WriteSetting>) {
                return '$' + std::to_string(item.setting_id) + '=' + std::to_string(item.value);
            } else if constexpr (std::is_same_v<Command, RecoveryContext>) {
                return encode_context(item);
            } else if constexpr (std::is_same_v<Command, RecoveryMove>) {
                return encode_move(item, "G53G1");
            } else if constexpr (std::is_same_v<Command, ClearanceJog>) {
                return encode_move(item.move, "$J=G21G90G53");
            } else if constexpr (std::is_same_v<Command, RecoverySpindle>) {
                return encode_spindle(item);
            } else {
                return encode_restore(item);
            }
        },
        command);
}

bool requires_idle_proof(const ControllerCommand& command) {
    return std::holds_alternative<WriteSetting>(command) ||
           std::holds_alternative<ProbeZ>(command) || std::holds_alternative<SetWorkXy>(command) ||
           std::holds_alternative<SetProbeOffset>(command) ||
           std::holds_alternative<LeaveProbeMode>(command) ||
           std::holds_alternative<SpindleOff>(command) ||
           std::holds_alternative<ClearanceJog>(command);
}

bool controller_allows(const ControllerCommand& command, ControllerState state) {
    if (std::holds_alternative<Unlock>(command)) {
        return state == ControllerState::alarm;
    }
    if (std::holds_alternative<Home>(command) || std::holds_alternative<ReadSettings>(command) ||
        std::holds_alternative<ReadModes>(command)) {
        return state == ControllerState::idle || state == ControllerState::alarm;
    }
    return state == ControllerState::idle;
}

core::ModalState parse_modes(ModalReport source) {
    std::string report{source.words};
    if (source.firmware == "GD32 V2.1.20220827:" &&
        std::count(report.begin(), report.end(), 'M') == 3) {
        const auto slot = report.find(" M5 M M9 ");
        if (slot != std::string::npos) {
            // This observed OEM report omits the program-flow number between M5 and M9.
            report.erase(slot + std::string_view{" M5 "}.size(), std::string_view{"M "}.size());
        }
    }
    std::string_view words = report;
    core::ModalState modes;
    std::string block;
    while (!words.empty()) {
        const auto end = words.find(' ');
        const auto word = words.substr(0, end);
        if (!default_report_word(word)) {
            block += word;
        }
        words = end == std::string_view::npos ? std::string_view{} : words.substr(end + 1);
    }
    core::apply_program_modes(modes, block);
    return modes;
}

double axis_position(const core::Coordinates& point, Axis axis) {
    switch (axis) {
        case Axis::x:
            return point.x_mm;
        case Axis::y:
            return point.y_mm;
        case Axis::z:
            return point.z_mm;
        case Axis::all:
            return 0;
    }
    return 0;
}

}  // namespace sentinel::machine
