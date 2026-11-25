#ifndef SENTINEL_MACHINE_CONTROLLER_COMMANDS_HPP
#define SENTINEL_MACHINE_CONTROLLER_COMMANDS_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "sentinel/core/program.hpp"
#include "sentinel/machine/controller_protocol.hpp"

namespace sentinel::machine {

enum class Axis : std::uint8_t { x, y, z, all };

struct Home {};
struct Unlock {};
struct Jog {
    Axis axis = Axis::x;
    double distance_mm = 0;
    double feed_mm_per_min = 0;
};
struct WorkZero {
    Axis axis = Axis::all;
};
struct SetWorkXy {
    double work_x_mm;
    double work_y_mm;
    core::Units units;
};
struct ProbeZ {
    double travel_mm;
    double feed_mm_per_min;
};
struct SetProbeOffset {
    double settled_work_z_mm;
};
struct LeaveProbeMode {};
struct SpindleOff {};
struct ReadModes {};
struct ReadToolLength {};
struct ReadSettings {
    bool full_report = false;
};
struct WriteSetting {
    unsigned setting_id = 0;
    unsigned value = 0;
};
struct RecoveryContext {
    int work_system = 0;
};
enum class RecoveryAxes : std::uint8_t { z, xy };
struct RecoveryMove {
    RecoveryAxes axes = RecoveryAxes::z;
    core::Coordinates target;
    double feed_mm_per_min = 0;
};
struct ClearanceJog {
    RecoveryMove move;
};
struct RecoverySpindle {
    core::Spindle direction = core::Spindle::off;
    double rpm = 0;
};
struct RestoreProgramModes {
    core::ModalState modes;
};
using ControllerCommand =
    std::variant<Home, Unlock, Jog, WorkZero, SetWorkXy, ProbeZ, SetProbeOffset, LeaveProbeMode,
                 SpindleOff, ReadModes, ReadToolLength, ReadSettings, WriteSetting, RecoveryContext,
                 RecoveryMove, ClearanceJog, RecoverySpindle, RestoreProgramModes>;

[[nodiscard]] std::optional<std::string> encode_command(const ControllerCommand& command);
[[nodiscard]] bool requires_idle_proof(const ControllerCommand& command);
[[nodiscard]] bool controller_allows(const ControllerCommand& command, ControllerState state);
struct ModalReport {
    std::string_view words;
    std::string_view firmware;
};
[[nodiscard]] core::ModalState parse_modes(ModalReport source);
[[nodiscard]] double axis_position(const core::Coordinates& point, Axis axis);

}  // namespace sentinel::machine

#endif  // SENTINEL_MACHINE_CONTROLLER_COMMANDS_HPP
