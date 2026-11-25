#ifndef SENTINEL_CORE_COMMANDS_HPP
#define SENTINEL_CORE_COMMANDS_HPP

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace sentinel::core {

inline constexpr unsigned kCommandSchema = 1;

enum class Command : std::uint8_t {
    discover,
    status,
    settings,
    settings_write,
    operation,
    events,
    checkpoints,
    home,
    unlock,
    jog,
    jog_cancel,
    zero,
    work_xy,
    probe_z,
    run,
    hold,
    resume,
    stop,
    abort,
    recover_plan,
    recover_setup,
    recover,
    recover_spindle
};

enum class CommandClass : std::uint8_t { read, system, jog, stream, realtime, recovery };

struct CommandSpec {
    Command command;
    std::string_view name;
    CommandClass kind;
    std::string_view precondition;
    std::string_view result;
    std::string_view arguments;
};

inline constexpr std::array kCommands{
    CommandSpec{Command::discover, "discover", CommandClass::read, "none",
                "versioned command catalog", ""},
    CommandSpec{Command::status, "status", CommandClass::read, "none", "current service snapshot",
                ""},
    CommandSpec{Command::settings, "settings", CommandClass::read,
                "GRBL 1.1 in Idle or Alarm; no active operation",
                "fresh controller settings report", ""},
    CommandSpec{Command::settings_write, "settings-write", CommandClass::system,
                "supported Genmitsu in fresh Idle; no active operation",
                "same-session settings readback", "setting_id,value"},
    CommandSpec{Command::operation, "operation", CommandClass::read, "service operation ID",
                "current or terminal result", "operation_id"},
    CommandSpec{Command::events, "events", CommandClass::read, "none", "events and current cursor",
                "after?"},
    CommandSpec{Command::checkpoints, "checkpoints", CommandClass::read, "durable run ID",
                "eligible checkpoint records", "run_id,before_sequence?"},
    CommandSpec{Command::home, "home", CommandClass::system, "Idle or Alarm; homing enabled",
                "fresh Idle and machine position", ""},
    CommandSpec{Command::unlock, "unlock", CommandClass::system, "Alarm", "fresh Idle", ""},
    CommandSpec{Command::jog, "jog", CommandClass::jog,
                "Idle; verified machine reference and bounds", "fresh Idle and target readback",
                "axis,distance_mm,feed_mm_per_min?"},
    CommandSpec{Command::jog_cancel, "jog-cancel", CommandClass::realtime, "active jog",
                "confirmed Idle after cancellation", ""},
    CommandSpec{Command::zero, "zero", CommandClass::system, "Idle",
                "selected work coordinates read back as zero", "axis?"},
    CommandSpec{Command::work_xy, "work-xy", CommandClass::system,
                "homed Idle; verified bounds; active G54", "fresh stationary G54 XY readback",
                "x_mm?,y_mm?,restore?"},
    CommandSpec{Command::probe_z, "probe-z", CommandClass::system,
                "homed Idle; verified bounds; untriggered probe",
                "fresh trigger coordinate and verified work Z offset",
                "travel_mm,feed_mm_per_min,plate_offset_mm"},
    CommandSpec{Command::run, "run", CommandClass::stream, "Idle; explicit request",
                "durable result after final controller observation",
                "file,managed?,entry_x_mm?,entry_y_mm?,retract_z_mm?"},
    CommandSpec{Command::hold, "hold", CommandClass::realtime, "running job", "confirmed Hold:0",
                ""},
    CommandSpec{Command::resume, "resume", CommandClass::realtime, "confirmed held job",
                "confirmed Run or completed job", ""},
    CommandSpec{Command::stop, "stop", CommandClass::realtime, "active job",
                "Idle with no queued motion or uncertainty", ""},
    CommandSpec{Command::abort, "abort", CommandClass::realtime, "connected controller",
                "controller restart observed", ""},
    CommandSpec{Command::recover_plan, "recover-plan", CommandClass::recovery, "saved checkpoint",
                "checkpoint and setup plan", "run_id,checkpoint?,soft?"},
    CommandSpec{Command::recover_setup, "recover-setup", CommandClass::recovery,
                "fresh home and restored original work zero", "approved setup and planned path",
                "plan_id"},
    CommandSpec{Command::recover, "recover", CommandClass::recovery, "approved setup and path",
                "repositioned at clearance with spindle off", "plan_id"},
    CommandSpec{Command::recover_spindle, "recover-spindle", CommandClass::recovery,
                "positioned at clearance", "authorized spindle and replay result", "plan_id"},
};

[[nodiscard]] bool needs_request_id(const CommandSpec& spec);
[[nodiscard]] std::string new_identifier();
[[nodiscard]] std::string_view class_name(CommandClass kind);

}  // namespace sentinel::core

#endif  // SENTINEL_CORE_COMMANDS_HPP
