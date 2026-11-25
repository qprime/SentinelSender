#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

#include "machine_service.hpp"

namespace sentinel::service {
namespace {

constexpr std::size_t kMaximumIdLength = 128;
constexpr std::size_t kMaximumPathLength = 4096;

bool identifier(std::string_view value) {
    return !value.empty() && value.size() <= kMaximumIdLength &&
           value.find_first_not_of(
               "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
               std::string_view::npos;
}

bool valid_id(const Json& args, std::string_view name) {
    const auto field = args.find(name);
    return field != args.end() && field->is_string() &&
           identifier(field->get_ref<const std::string&>());
}

bool valid_axis(const Json& field, bool all) {
    return field == "x" || field == "y" || field == "z" || (all && field == "all");
}

bool finite_number(const Json& field) {
    return field.is_number() && std::isfinite(field.get<double>());
}

bool valid_jog(const Json& args) {
    if (args.size() < 2 || args.size() > 3 || !args.contains("axis") ||
        !args.contains("distance_mm")) {
        return false;
    }
    const auto feed = args.find("feed_mm_per_min");
    const auto distance = args.find("distance_mm");
    return valid_axis(args.at("axis"), false) && finite_number(*distance) &&
           (args.size() == 2 || (feed != args.end() && finite_number(*feed)));
}

bool valid_path(const Json& args) {
    const auto field = args.find("file");
    if (field == args.end() || !field->is_string()) {
        return false;
    }
    const auto& name = field->get_ref<const std::string&>();
    return !name.empty() && name.front() == '/' && name.size() <= kMaximumPathLength &&
           name.find('\0') == std::string::npos;
}

bool valid_run(const Json& args) {
    if (!valid_path(args)) {
        return false;
    }
    const auto kind = args.find("managed");
    if (kind == args.end()) {
        return args.size() == 1;
    }
    const auto retract = args.find("retract_z_mm");
    return (*kind == "marker" || *kind == "carve") && args.contains("entry_x_mm") &&
           args.contains("entry_y_mm") && finite_number(args.at("entry_x_mm")) &&
           finite_number(args.at("entry_y_mm")) && args.size() == 4U + args.count("retract_z_mm") &&
           (retract == args.end() || (finite_number(*retract) && retract->get<double>() > 0));
}

bool optional_count(const Json& args, const char* field) {
    const auto value = args.find(field);
    return value == args.end() || value->is_number_unsigned();
}

bool valid_arguments(Command command, const Json& args) {
    switch (command) {
        case Command::settings_write:
            return args.size() == 2 && args.contains("setting_id") && args.contains("value") &&
                   args.at("setting_id").is_number_unsigned() &&
                   args.at("setting_id").get<std::uint64_t>() <=
                       std::numeric_limits<unsigned>::max() &&
                   finite_number(args.at("value"));
        case Command::jog:
            return valid_jog(args);
        case Command::zero:
            return args.empty() ||
                   (args.size() == 1 && args.contains("axis") && valid_axis(args.at("axis"), true));
        case Command::work_xy:
            return args.empty() ||
                   (args.size() == 2U + args.count("restore") && args.contains("x_mm") &&
                    args.contains("y_mm") && finite_number(args.at("x_mm")) &&
                    finite_number(args.at("y_mm")) &&
                    (!args.contains("restore") || args.at("restore").is_boolean()));
        case Command::probe_z:
            return args.size() == 3 && args.contains("travel_mm") &&
                   args.contains("feed_mm_per_min") && args.contains("plate_offset_mm") &&
                   finite_number(args.at("travel_mm")) &&
                   finite_number(args.at("feed_mm_per_min")) &&
                   finite_number(args.at("plate_offset_mm"));
        case Command::run:
            return valid_run(args);
        case Command::operation:
            return args.size() == 1 && valid_id(args, "operation_id");
        case Command::events:
            return args.empty() ||
                   (args.size() == 1 && args.contains("after") && optional_count(args, "after"));
        case Command::recover_plan:
            return valid_id(args, "run_id") && optional_count(args, "checkpoint") &&
                   (!args.contains("soft") || args.at("soft").is_boolean()) &&
                   args.size() == 1U + args.count("checkpoint") + args.count("soft");
        case Command::recover_setup:
        case Command::recover:
        case Command::recover_spindle:
            return args.size() == 1 && valid_id(args, "plan_id");
        case Command::checkpoints:
            return valid_id(args, "run_id") &&
                   (args.size() == 1 || (args.size() == 2 && args.contains("before_sequence") &&
                                         optional_count(args, "before_sequence")));
        default:
            return args.empty();
    }
}

template <typename Value>
Json nullable(const std::optional<Value>& val) {
    return val ? Json(*val) : Json(nullptr);
}

}  // namespace

core::Result<Request> parse_request(std::string_view bytes) {
    const auto input = Json::parse(bytes, nullptr, false);
    if (!input.is_object() || !input.contains("schema_version") ||
        input.at("schema_version") != core::kCommandSchema || !input.contains("command") ||
        !input.at("command").is_string()) {
        return core::Failure{"expected a command request using schema version 1", {}};
    }
    const auto& name = input.at("command").get_ref<const std::string&>();
    const auto* const spec =
        std::to_address(std::ranges::find(core::kCommands, name, &core::CommandSpec::name));
    if (spec == std::to_address(core::kCommands.end())) {
        return core::Failure{"unknown command", {}};
    }
    const auto args = input.value("arguments", Json::object());
    if (!args.is_object() || !valid_arguments(spec->command, args)) {
        return core::Failure{"invalid arguments for " + name, {}};
    }
    if (!core::needs_request_id(*spec)) {
        return Request{spec, {}, {}, args};
    }
    if (!valid_id(input, "request_id") || !valid_id(input, "service_id")) {
        return core::Failure{"request_id and service_id must be nonempty identifiers", {}};
    }
    return Request{spec, input.at("request_id").get<std::string>(),
                   input.at("service_id").get<std::string>(), args};
}

Json catalog() {
    auto result = Json::array();
    for (const auto& spec : core::kCommands) {
        result.push_back({{"command", spec.name},
                          {"class", core::class_name(spec.kind)},
                          {"preconditions", spec.precondition},
                          {"completion", spec.result},
                          {"arguments", spec.arguments},
                          {"available", spec.kind != core::CommandClass::recovery}});
    }
    return result;
}

Json position_json(const std::optional<core::Coordinates>& position) {
    if (!position) {
        return nullptr;
    }
    return {{"x_mm", position->x_mm},
            {"y_mm", position->y_mm},
            {"z_mm", position->z_mm},
            {"a", nullable(position->a)}};
}

Json progress_json(const core::JobProgress& progress) {
    return {{"transmitted", progress.transmitted},
            {"accepted", progress.accepted},
            {"completed", progress.completed},
            {"source_line", progress.source_line}};
}

Json checkpoint_json(const io::SavedCheckpoint& checkpoint) {
    const auto& record = checkpoint.record;
    const auto& modes = record.modes;
    return {{"sequence", checkpoint.sequence},
            {"epoch", record.epoch},
            {"progress", progress_json(record.snapshot.progress)},
            {"position",
             {{"machine", position_json(record.position.machine)},
              {"work", position_json(record.position.work)},
              {"offset", position_json(record.position.offset)},
              {"verified", record.position.verified}}},
            {"modes",
             {{"units", nullable(modes.units)},
              {"distance", nullable(modes.distance)},
              {"motion", nullable(modes.motion)},
              {"plane", nullable(modes.plane)},
              {"work_system", nullable(modes.work_system)},
              {"feed_mm_per_min", nullable(modes.feed_mm_per_min)},
              {"spindle", nullable(modes.spindle)},
              {"spindle_rpm", nullable(modes.spindle_rpm)}}}};
}

std::string_view link_state(machine::SessionState state) {
    using machine::SessionState;
    switch (state) {
        case SessionState::disconnected:
            return "disconnected";
        case SessionState::probing:
            return "probing";
        case SessionState::ready:
            return "ready";
        case SessionState::suspended:
            return "suspended";
        case SessionState::faulted:
            return "faulted";
    }
    return "unknown";
}

std::string_view link_reason(machine::SessionReason reason) {
    using machine::SessionReason;
    switch (reason) {
        case SessionReason::none:
            return "";
        case SessionReason::stopped:
            return "connection closed";
        case SessionReason::io_error:
            return "controller I/O error";
        case SessionReason::timeout:
            return "controller response timeout";
        case SessionReason::status_timeout:
            return "status response timeout";
        case SessionReason::reply_timeout:
            return "command response timeout";
        case SessionReason::controller_reset:
            return "controller restarted";
        case SessionReason::controller_alarm:
            return "controller alarm";
        case SessionReason::program_error:
            return "program line rejected";
        case SessionReason::unsupported_firmware:
            return "unsupported controller firmware";
        case SessionReason::control_unavailable:
            return "controller control queue unavailable";
    }
    return "unknown";
}

std::string_view outcome_name(Outcome outcome) {
    switch (outcome) {
        case Outcome::completed:
            return "completed";
        case Outcome::failed:
            return "failed";
        case Outcome::unavailable:
            return "unavailable";
        case Outcome::uncertain:
            return "uncertain";
        case Outcome::interrupted:
            return "interrupted";
        case Outcome::cancelled:
            return "cancelled";
        case Outcome::stopped:
            return "stopped";
        case Outcome::aborted:
            return "aborted";
    }
    return "uncertain";
}

Outcome job_outcome(core::JobState state) {
    using core::JobState;
    switch (state) {
        case JobState::completed:
            return Outcome::completed;
        case JobState::failed:
            return Outcome::failed;
        case JobState::interrupted:
            return Outcome::interrupted;
        case JobState::stopped:
            return Outcome::stopped;
        case JobState::aborted:
            return Outcome::aborted;
        default:
            return Outcome::uncertain;
    }
}

bool terminal(core::JobState state) {
    using core::JobState;
    switch (state) {
        case JobState::completed:
        case JobState::stopped:
        case JobState::aborted:
        case JobState::interrupted:
        case JobState::failed:
        case JobState::uncertain:
            return true;
        default:
            return false;
    }
}

machine::Axis axis_argument(const Json& args) {
    const auto field = args.value("axis", "all");
    if (field == "x") {
        return machine::Axis::x;
    }
    if (field == "y") {
        return machine::Axis::y;
    }
    if (field == "z") {
        return machine::Axis::z;
    }
    return machine::Axis::all;
}

}  // namespace sentinel::service
