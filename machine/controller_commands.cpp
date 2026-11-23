#include "sentinel/machine/controller_commands.hpp"

#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <type_traits>

namespace sentinel::machine {
namespace {

constexpr int kJogDecimals = 6;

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
    std::ostringstream line;
    line.imbue(std::locale::classic());
    line << "$J=G91G21" << axis << std::fixed << std::setprecision(kJogDecimals) << jog.distance_mm
         << 'F' << jog.feed_mm_per_min;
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
            } else if constexpr (std::is_same_v<Command, ReadModes>) {
                return "$G";
            } else {
                return "$$";
            }
        },
        command);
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

core::ModalState parse_modes(std::string_view words) {
    core::ModalState modes;
    std::string block;
    while (!words.empty()) {
        const auto end = words.find(' ');
        const auto word = words.substr(0, end);
        if (word != "M9" && word != "T0" && word != "F0") {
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
