#include <cmath>
#include <limits>
#include <utility>

#include "machine_service.hpp"

namespace sentinel::service {
namespace {

using machine::Axis;
using machine::ControllerState;
using machine::LineResult;

constexpr auto kReplyDeadline = std::chrono::seconds{12};
constexpr auto kHomingDeadline = std::chrono::seconds{95};
constexpr auto kJogDeadline = std::chrono::seconds{42};
constexpr auto kCancelDeadline = std::chrono::seconds{4};
constexpr double kDefaultJogFeed = 300;
constexpr double kMaximumJogFeed = 600;
constexpr double kMaximumJogSeconds = 30;
constexpr double kSecondsPerMinute = 60;
constexpr double kPositionToleranceMm = 0.0254;
constexpr double kWireScale = 1'000'000;
constexpr machine::LineId kManualLine{std::numeric_limits<std::uint64_t>::max()};
constexpr std::uint8_t kZeroX = 1;
constexpr std::uint8_t kZeroY = 2;
constexpr std::uint8_t kZeroZ = 4;
constexpr std::uint8_t kZeroAll = kZeroX | kZeroY | kZeroZ;

std::uint8_t zero_mask(Axis axis) {
    switch (axis) {
        case Axis::x:
            return kZeroX;
        case Axis::y:
            return kZeroY;
        case Axis::z:
            return kZeroZ;
        case Axis::all:
            return kZeroAll;
    }
    return 0;
}

core::Coordinates jog_destination(core::Coordinates start, const machine::Jog& jog) {
    switch (jog.axis) {
        case Axis::x:
            start.x_mm += jog.distance_mm;
            break;
        case Axis::y:
            start.y_mm += jog.distance_mm;
            break;
        case Axis::z:
            start.z_mm += jog.distance_mm;
            break;
        case Axis::all:
            break;
    }
    return start;
}

std::optional<core::Coordinates> reported_coordinates(
    const std::optional<machine::ReportedPosition>& point, core::Units units) {
    if (!point) {
        return std::nullopt;
    }
    return core::normalize_coordinates({point->x, point->y, point->z, point->a}, units);
}

bool is_zero(const core::Coordinates& point, Axis axis) {
    if (axis == Axis::all) {
        return std::abs(point.x_mm) <= kPositionToleranceMm &&
               std::abs(point.y_mm) <= kPositionToleranceMm &&
               std::abs(point.z_mm) <= kPositionToleranceMm;
    }
    return std::abs(machine::axis_position(point, axis)) <= kPositionToleranceMm;
}

std::string_view line_failure(LineResult result) {
    switch (result) {
        case LineResult::rejected:
            return "controller rejected command";
        case LineResult::unavailable:
            return "controller state changed before dispatch";
        case LineResult::invalid:
            return "invalid controller command encoding";
        case LineResult::backpressure:
            return "controller receive window unavailable";
        case LineResult::uncertain:
            return "controller command execution uncertain";
        case LineResult::cancelled:
            return "controller command cancelled before transmission";
        default:
            return {};
    }
}

}  // namespace

void MachineService::begin_controller(Command command, const std::string& operation_id) {
    auto deadline = kReplyDeadline;
    if (command == Command::home) {
        deadline = kHomingDeadline;
    } else if (command == Command::jog) {
        deadline = kJogDeadline;
    }
    controller_operation_ =
        ControllerOperation{command, operation_id, Phase::reply, Clock::now() + deadline,
                            0,       Axis::all,    std::nullopt, {}};
}

Json MachineService::manual(const Request& request, ClientId client) {
    const auto command = request.spec->command;
    if (!status_) {
        return admission_error(command, {.outcome = "unavailable",
                                         .reason = "no current controller status",
                                         .reason_code = "stale_status"});
    }
    const auto axis = axis_argument(request.arguments);
    machine::ControllerCommand action = machine::WorkZero{axis};
    if (command == Command::home) {
        if (!homing_enabled_.value_or(false) || !report_units_) {
            return admission_error(
                command, {.outcome = "unavailable",
                          .reason = "controller homing and position units must be verified",
                          .reason_code = homing_enabled_ == false ? "homing_disabled"
                                                                  : "settings_unverified"});
        }
        action = machine::Home{};
    } else if (command == Command::unlock) {
        action = machine::Unlock{};
    } else if (!report_units_) {
        return response("unavailable", "controller position units are unknown");
    }
    if (!machine::controller_allows(action, status_->report.state)) {
        return admission_error(command,
                               {.outcome = "rejected",
                                .reason = "command is unavailable in the current controller state",
                                .reason_code = "invalid_controller_state"});
    }
    auto result = accept(request, client);
    begin_controller(command, result.at("operation_id").get<std::string>());
    if (controller_operation_) {
        controller_operation_->axis = axis;
    }
    if (command == Command::home || command == Command::unlock) {
        invalidate_reference();
    } else {
        invalidate_work_zero(axis);
    }
    session_.submit_command(kManualLine, action);
    return result;
}

Json MachineService::jog(const Request& request, ClientId client) {
    const auto position = frames().machine;
    if (!position || !homed_ || !profile_.envelope_verified || !profile_.envelope || !status_ ||
        status_->report.state != ControllerState::idle) {
        return response("rejected",
                        "jog needs Idle, a homed machine position, and verified travel bounds");
    }
    const auto axis = axis_argument(request.arguments);
    const auto distance =
        std::round(request.arguments.at("distance_mm").get<double>() * kWireScale) / kWireScale;
    const auto feed =
        std::round(request.arguments.value("feed_mm_per_min", kDefaultJogFeed) * kWireScale) /
        kWireScale;
    if (!std::isfinite(distance) || distance == 0 || feed <= 0 || feed > kMaximumJogFeed ||
        std::abs(distance) / feed * kSecondsPerMinute > kMaximumJogSeconds) {
        return response(
            "rejected",
            "jog requires nonzero distance, at most 600 mm/min, and at most 30 seconds");
    }
    const machine::Jog motion{axis, distance, feed};
    const auto target = jog_destination(*position, motion);
    const auto& bounds = *profile_.envelope;
    if (!core::inside_envelope(*position, bounds) || !core::inside_envelope(target, bounds)) {
        return response("rejected", "jog would leave the verified machine envelope");
    }
    auto result = accept(request, client);
    ++setup_revision_;
    begin_controller(Command::jog, result.at("operation_id").get<std::string>());
    if (controller_operation_) {
        controller_operation_->axis = axis;
        controller_operation_->jog_target = machine::axis_position(target, axis);
    }
    session_.submit_command(kManualLine, motion);
    return result;
}

Json MachineService::cancel(const Request& request, ClientId client) {
    if (!controller_operation_ || controller_operation_->command != Command::jog ||
        controller_operation_->phase == Phase::cancelling) {
        return response("rejected", "no cancellable jog is active");
    }
    auto result = accept(request, client);
    cancel_jog(result.at("operation_id").get<std::string>());
    return result;
}

void MachineService::cancel_jog(std::string operation_id) {
    if (!controller_operation_ || controller_operation_->phase == Phase::cancelling) {
        return;
    }
    controller_operation_->phase = Phase::cancelling;
    controller_operation_->cancellation_id = std::move(operation_id);
    controller_operation_->deadline = Clock::now() + kCancelDeadline;
    controller_operation_->proof_after = next_status_;
    next_poll_ = Clock::now();
    session_.send_realtime(machine::RealtimeCommand::jog_cancel);
}

void MachineService::disconnected(ClientId client) {
    if (!controller_operation_ || controller_operation_->command != Command::jog) {
        return;
    }
    const auto& key = operation_requests_.at(controller_operation_->operation_id);
    if (requests_.at(key).owner == client) {
        cancel_jog();
    }
}

Json MachineService::abort_controller(const Request& request, ClientId client) {
    const bool active_home = controller_operation_ &&
                             controller_operation_->command == Command::home && usable_controller();
    const bool active_settings_write = settings_write_ && usable_controller();
    const bool active_probe = probe_ && usable_controller();
    if ((!fresh_status() && !active_home && !active_settings_write && !active_probe) || !status_ ||
        status_->report.state == ControllerState::unknown || profile_.controller != "grbl") {
        return response("unavailable", "no recognized live GRBL controller for abort");
    }
    if (controller_operation_) {
        if (controller_operation_->command == Command::run ||
            controller_operation_->phase == Phase::resetting) {
            return response("unavailable", "job staging or an abort is already pending");
        }
        complete_controller(Outcome::interrupted, "operator requested controller reset");
    }
    auto result = accept(request, client);
    begin_controller(Command::abort, result.at("operation_id").get<std::string>());
    if (controller_operation_) {
        controller_operation_->phase = Phase::resetting;
        controller_operation_->deadline = Clock::now() + kCancelDeadline;
    }
    invalidate_reference();
    finish_settings(Outcome::unavailable,
                    "operator requested controller reset during settings read");
    interrupt_settings_write(Outcome::interrupted,
                             "operator requested controller reset during settings write");
    session_.send_realtime(machine::RealtimeCommand::reset);
    return result;
}

void MachineService::on_line(const machine::LineEvent& line) {
    if (recovery_.active()) {
        apply_recovery(recovery_.line(line, machine::StatusRequestId{next_status_}, Clock::now()));
    }
    if (line.epoch != epoch_) {
        return;
    }
    if (dispatch_manual_readback(line)) {
        return;
    }
    if (!controller_operation_) {
        return;
    }
    const bool run = controller_operation_->command == Command::run;
    if (line.line != (run ? run_readback_line_ : kManualLine)) {
        return;
    }
    if (controller_operation_->phase == Phase::cancelling) {
        if (line.result == LineResult::acknowledged || line.result == LineResult::cancelled ||
            line.result == LineResult::rejected || line.result == LineResult::unavailable ||
            line.result == LineResult::invalid || line.result == LineResult::backpressure) {
            controller_operation_->jog_reply_settled = true;
            controller_operation_->proof_after = next_status_;
            session_.send_realtime(machine::RealtimeCommand::jog_cancel);
        }
        return;
    }
    if (controller_operation_->phase != Phase::reply &&
        controller_operation_->phase != Phase::run_tool_length) {
        return;
    }
    if (line.result == LineResult::acknowledged) {
        if (run && controller_operation_->phase == Phase::reply) {
            read_run_tool_length(*controller_operation_);
            return;
        }
        controller_operation_->jog_reply_settled = true;
        controller_operation_->phase = Phase::observation;
        controller_operation_->proof_after = next_status_;
        next_poll_ = Clock::now();
        return;
    }
    const auto failure = line_failure(line.result);
    if (failure.empty()) {
        return;
    }
    auto detail = std::string(failure);
    if (line.controller_error) {
        detail += " " + std::to_string(*line.controller_error);
    }
    if (run) {
        fail_prepared(std::move(detail));
    } else {
        const bool uncertain = line.result == LineResult::uncertain;
        needs_reset_ = needs_reset_ || uncertain;
        complete_controller(uncertain ? Outcome::uncertain : Outcome::failed, std::move(detail));
    }
}

bool MachineService::dispatch_manual_readback(const machine::LineEvent& line) {
    if (line.line == kSettingsLine) {
        on_settings_line(line);
        return true;
    }
    if (settings_write_ && line.line == kSettingsWriteLine) {
        on_settings_write_line(*settings_write_, line);
        return true;
    }
    if (managed_motion_ && line.line == managed_motion_->line) {
        on_managed_line(line);
        return true;
    }
    if (work_xy_ && line.line == work_xy_->line) {
        on_work_xy_line(line);
        return true;
    }
    if (probe_ && line.line == probe_->line) {
        on_probe_line(line);
        return true;
    }
    return false;
}

bool MachineService::position_reached(const machine::StatusObservation& status) const {
    if (!controller_operation_ || !report_units_) {
        return false;
    }
    const auto& operation = *controller_operation_;
    if (operation.command == Command::unlock) {
        return true;
    }
    const auto units = *report_units_;
    const auto& report = status.report;
    const auto position =
        core::resolve_frames({reported_coordinates(report.machine_position, units),
                              reported_coordinates(report.work_position, units),
                              reported_coordinates(report.work_offset, units), false},
                             true);
    if (operation.command == Command::home) {
        return position.machine.has_value();
    }
    if (operation.command == Command::jog && operation.jog_target) {
        return position.machine &&
               std::abs(machine::axis_position(*position.machine, operation.axis) -
                        *operation.jog_target) <= kPositionToleranceMm;
    }
    return position.work && is_zero(*position.work, operation.axis);
}

void MachineService::consider_controller_result(const machine::StatusObservation& status) {
    if (!controller_operation_ || status.epoch != epoch_ ||
        status.report.state != ControllerState::idle) {
        return;
    }
    const auto phase = controller_operation_->phase;
    const auto command = controller_operation_->command;
    if (phase == Phase::cancelling) {
        if (controller_operation_->jog_reply_settled) {
            finish(controller_operation_->cancellation_id, Outcome::completed);
            complete_controller(Outcome::cancelled, "controller Idle after jog cancellation");
        }
        return;
    }
    if (phase != Phase::observation) {
        return;
    }
    if (command == Command::unlock || position_reached(status)) {
        if (command == Command::home) {
            homed_ = true;
            latest_home_ = setup_revision_;
        } else if (command == Command::zero) {
            const auto position = observed_frames(status);
            if (!position.verified || !position.offset) {
                return;
            }
            record_work_zero(controller_operation_->axis, *position.offset);
            recovery_offset_ = OffsetObservation{*position.offset, status.observed_at};
        }
        complete_controller(Outcome::completed);
    }
}

void MachineService::invalidate_work_zero(Axis axis) {
    ++setup_revision_;
    recovery_offset_.reset();
    zero_axes_ &= static_cast<std::uint8_t>(~zero_mask(axis));
    zero_verified_ = false;
}

void MachineService::record_work_zero(Axis axis, const core::Coordinates& offset) {
    const auto mask = zero_mask(axis);
    if ((mask & kZeroX) != 0) {
        verified_work_offset_.x_mm = offset.x_mm;
    }
    if ((mask & kZeroY) != 0) {
        verified_work_offset_.y_mm = offset.y_mm;
    }
    if ((mask & kZeroZ) != 0) {
        verified_work_offset_.z_mm = offset.z_mm;
    }
    zero_axes_ |= mask;
    zero_verified_ = homed_ && zero_axes_ == kZeroAll;
}

void MachineService::complete_controller(Outcome outcome, std::string reason, Json details) {
    if (!controller_operation_) {
        return;
    }
    if (work_xy_) {
        work_xy_->cancellation.request_stop();
        work_xy_.reset();
    }
    if (probe_) {
        probe_->cancellation.request_stop();
        probe_.reset();
    }
    const auto operation = std::exchange(controller_operation_, std::nullopt);
    if (operation) {
        if (!operation->cancellation_id.empty() && outcome != Outcome::cancelled) {
            finish(operation->cancellation_id, outcome, reason);
        }
        finish(operation->operation_id, outcome, std::move(reason), std::move(details));
        if (operation->command == Command::run) {
            clear_managed_run();
        }
    }
}

}  // namespace sentinel::service
