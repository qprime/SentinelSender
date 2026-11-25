#include <cmath>
#include <utility>

#include "machine_service.hpp"

namespace sentinel::service {
namespace {

constexpr double kMaximumProbeFeedMmPerMin = 120;
constexpr double kMaximumProbeMinutes = 0.5;
constexpr double kProbeToleranceMm = 0.0254;
constexpr double kWireScale = 1'000'000;
constexpr auto kProbeDeadline = std::chrono::seconds{42};
constexpr auto kReadbackDeadline = std::chrono::seconds{12};
constexpr std::uint8_t kZeroZ = 4;

double wire_value(double value) { return std::round(value * kWireScale) / kWireScale; }

bool same_xy(const core::Coordinates& left, const core::Coordinates& right) {
    return std::hypot(left.x_mm - right.x_mm, left.y_mm - right.y_mm) <= kProbeToleranceMm;
}

}  // namespace

core::PositionFrames MachineService::observed_frames(
    const machine::StatusObservation& status) const {
    if (!report_units_ || status.position != machine::PositionEvidence::reported) {
        return {};
    }
    const auto normalize = [units =
                                *report_units_](const std::optional<machine::ReportedPosition>& raw)
        -> std::optional<core::Coordinates> {
        if (!raw) {
            return std::nullopt;
        }
        return core::normalize_coordinates({raw->x, raw->y, raw->z, raw->a}, units);
    };
    const auto& report = status.report;
    return core::resolve_frames(
        {normalize(report.machine_position), normalize(report.work_position),
         normalize(report.work_offset), false},
        true);
}

Json MachineService::probe_z(const Request& request, ClientId client) {
    const auto travel = wire_value(request.arguments.at("travel_mm").get<double>());
    const auto feed = wire_value(request.arguments.at("feed_mm_per_min").get<double>());
    const auto plate_offset = wire_value(request.arguments.at("plate_offset_mm").get<double>());
    if (!std::isfinite(travel) || !std::isfinite(feed) || !std::isfinite(plate_offset) ||
        travel <= kProbeToleranceMm || feed <= 0 || feed > kMaximumProbeFeedMmPerMin ||
        travel / feed > kMaximumProbeMinutes || plate_offset < 0) {
        return response("rejected",
                        "probe needs positive travel and feed, at most 120 mm/min and 30 seconds, "
                        "with a nonnegative plate offset");
    }
    if (!homed_ || !status_ || status_->report.state != machine::ControllerState::idle ||
        !profile_.envelope_verified || !profile_.envelope || !report_units_) {
        return response("rejected",
                        "probe needs homed Idle and verified position units and bounds");
    }
    auto result = accept(request, client);
    begin_controller(Command::probe_z, result.at("operation_id").get<std::string>());
    probe_.emplace(ProbeOperation{{travel, feed}, plate_offset});
    if (controller_operation_) {
        controller_operation_->proof_after = next_status_;
    }
    next_poll_ = Clock::now();
    return result;
}

void MachineService::submit_probe_command(machine::ControllerCommand command, ProbePhase phase,
                                          const machine::StatusObservation& status) {
    if (!probe_ || !controller_operation_) {
        return;
    }
    auto& probe = *probe_;
    probe.phase = phase;
    probe.line = machine::LineId{next_generated_line_++};
    auto& operation = *controller_operation_;
    operation.deadline =
        Clock::now() + (phase == ProbePhase::probing ? kProbeDeadline : kReadbackDeadline);
    session_.submit_verified_command(
        probe.line, command, {status.epoch, status.sequence, status.observed_at + kFreshStatus},
        probe.cancellation.get_token());
}

void MachineService::observe_probe(const machine::StatusObservation& status) {
    if (!probe_ || !controller_operation_ || !profile_.envelope) {
        return;
    }
    auto& probe = *probe_;
    if (status.epoch != epoch_ || !homed_ || !power_allows_motion() ||
        status.report.state == machine::ControllerState::alarm ||
        status.report.state == machine::ControllerState::door) {
        fail_probe(Outcome::interrupted, "Z probe lost the verified machine reference");
        return;
    }
    if (!status.request || status.request->value < controller_operation_->proof_after ||
        status.report.state != machine::ControllerState::idle ||
        probe.phase == ProbePhase::probing || probe.phase == ProbePhase::setting_offset ||
        probe.phase == ProbePhase::leaving_probe_mode) {
        return;
    }
    if (probe.phase == ProbePhase::awaiting_start && status.report.probe_triggered) {
        fail_probe(Outcome::failed, "probe input already triggered");
        return;
    }
    if (status.position != machine::PositionEvidence::reported) {
        fail_probe(Outcome::failed, "Z probe position is missing");
        return;
    }
    const auto current = observed_frames(status);
    if (!current.verified || !current.machine || !current.work || !current.offset) {
        return;
    }
    if (probe.phase == ProbePhase::awaiting_start) {
        if (const auto failure =
                core::check_probe_travel(*current.machine, probe.command.travel_mm,
                                         *profile_.envelope, travel_precision(status))) {
            fail_probe(Outcome::failed, failure->detail);
            return;
        }
        probe.start = current.machine;
        probe.old_offset = current.offset;
        ++setup_revision_;
        zero_axes_ &= static_cast<std::uint8_t>(~kZeroZ);
        zero_verified_ = false;
        recovery_offset_.reset();
        submit_probe_command(probe.command, ProbePhase::probing, status);
        return;
    }
    if (!probe.trigger || !probe.old_offset || !probe.start ||
        !same_xy(*current.machine, *probe.trigger) ||
        !same_xy(*current.offset, *probe.old_offset) ||
        !core::inside_envelope(*current.machine, *profile_.envelope)) {
        fail_probe(Outcome::uncertain,
                   "live position or offset disagrees with the Z probe evidence");
        return;
    }
    const double expected_zero = probe.trigger->z_mm - probe.plate_offset_mm;
    if (probe.phase == ProbePhase::awaiting_trigger) {
        const auto minimum_z = probe.start->z_mm - probe.command.travel_mm;
        if (core::distance_mm(*current.offset, *probe.old_offset) > kProbeToleranceMm ||
            current.machine->z_mm > probe.trigger->z_mm + kProbeToleranceMm ||
            current.machine->z_mm < minimum_z - kProbeToleranceMm ||
            expected_zero < profile_.envelope->minimum.z_mm) {
            fail_probe(Outcome::uncertain,
                       "settled probe position or work zero does not match the bounded stroke");
            return;
        }
        probe.settled = current.machine;
        const auto settled_work_z = probe.settled->z_mm - expected_zero;
        submit_probe_command(machine::SetProbeOffset{settled_work_z}, ProbePhase::setting_offset,
                             status);
        return;
    }
    if (!probe.settled || core::distance_mm(*current.machine, *probe.settled) > kProbeToleranceMm ||
        std::abs(current.offset->z_mm - expected_zero) > kProbeToleranceMm ||
        std::abs(current.work->z_mm - (probe.settled->z_mm - expected_zero)) > kProbeToleranceMm) {
        fail_probe(Outcome::uncertain, "work Z offset readback did not match the probe result");
        return;
    }
    if (probe.phase == ProbePhase::awaiting_offset) {
        submit_probe_command(machine::LeaveProbeMode{}, ProbePhase::leaving_probe_mode, status);
        return;
    }
    record_work_zero(machine::Axis::z, *current.offset);
    recovery_offset_ = OffsetObservation{*current.offset, status.observed_at};
    complete_controller(Outcome::completed, {},
                        {{"epoch", status.epoch},
                         {"trigger_machine", position_json(probe.trigger)},
                         {"plate_offset_mm", probe.plate_offset_mm},
                         {"work_position", position_json(current.work)},
                         {"work_offset", position_json(current.offset)}});
}

void MachineService::on_probe_report(const machine::ProbeObservation& observation) {
    if (!probe_ || probe_->line != observation.line || observation.epoch != epoch_ ||
        probe_->phase != ProbePhase::probing || !probe_->start || !report_units_ ||
        !profile_.envelope || !observation.result.triggered) {
        return;
    }
    const auto& raw = observation.result.machine;
    const auto trigger = core::normalize_coordinates({raw.x, raw.y, raw.z, raw.a}, *report_units_);
    const auto& start = *probe_->start;
    if (core::inside_envelope(trigger, *profile_.envelope) && same_xy(trigger, start) &&
        trigger.z_mm <= start.z_mm &&
        trigger.z_mm >= start.z_mm - probe_->command.travel_mm - kProbeToleranceMm) {
        probe_->trigger = trigger;
    }
}

void MachineService::on_probe_line(const machine::LineEvent& line) {
    if (!probe_ || !controller_operation_) {
        return;
    }
    if (line.result == machine::LineResult::queued ||
        line.result == machine::LineResult::transmitted) {
        return;
    }
    if (line.result != machine::LineResult::acknowledged) {
        fail_probe(Outcome::uncertain, "Z probe or offset command was not confirmed");
        return;
    }
    switch (probe_->phase) {
        case ProbePhase::probing:
            if (!probe_->trigger) {
                fail_probe(Outcome::failed,
                           "controller did not report a fresh successful Z trigger");
                return;
            }
            probe_->phase = ProbePhase::awaiting_trigger;
            break;
        case ProbePhase::setting_offset:
            probe_->phase = ProbePhase::awaiting_offset;
            break;
        case ProbePhase::leaving_probe_mode:
            probe_->phase = ProbePhase::confirming_offset;
            break;
        default:
            return;
    }
    controller_operation_->proof_after = next_status_;
    controller_operation_->deadline = Clock::now() + kReadbackDeadline;
    next_poll_ = Clock::now();
}

void MachineService::fail_probe(Outcome outcome, std::string reason) {
    if (!probe_) {
        return;
    }
    if (probe_->phase != ProbePhase::awaiting_start) {
        needs_reset_ = true;
        invalidate_reference();
        if (probe_->phase == ProbePhase::probing && link_ == machine::SessionState::ready) {
            session_.send_realtime(machine::RealtimeCommand::hold);
        }
    }
    complete_controller(outcome, std::move(reason));
}

}  // namespace sentinel::service
