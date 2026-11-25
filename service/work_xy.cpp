#include <cmath>
#include <utility>

#include "machine_service.hpp"

namespace sentinel::service {
namespace {

using machine::Axis;
using machine::ControllerState;
using machine::LineResult;

constexpr int kG54 = 54;
constexpr double kWorkXyToleranceMm = 0.01;
constexpr auto kWorkXyDeadline = std::chrono::seconds{12};
constexpr std::uint8_t kVerifiedXy = 3;

bool same_xy(const core::Coordinates& left, const core::Coordinates& right) {
    return std::hypot(left.x_mm - right.x_mm, left.y_mm - right.y_mm) <= kWorkXyToleranceMm;
}

bool within_xy(const core::Coordinates& point, const core::Envelope& bounds) {
    return point.x_mm >= bounds.minimum.x_mm && point.x_mm <= bounds.maximum.x_mm &&
           point.y_mm >= bounds.minimum.y_mm && point.y_mm <= bounds.maximum.y_mm;
}

Json xy_json(const core::Coordinates& offset) {
    return {{"x_mm", offset.x_mm}, {"y_mm", offset.y_mm}};
}

}  // namespace

Json MachineService::work_xy(const Request& request, ClientId client) {
    if (!homed_ || !status_ || status_->report.state != ControllerState::idle || !report_units_ ||
        !profile_.envelope_verified || !profile_.envelope) {
        return response("rejected",
                        "work-xy needs homed Idle and verified position units and bounds");
    }
    std::optional<core::Coordinates> target;
    if (request.arguments.contains("x_mm")) {
        target = core::Coordinates{request.arguments.at("x_mm").get<double>(),
                                   request.arguments.at("y_mm").get<double>(),
                                   0,
                                   {}};
        if (!within_xy(*target, *profile_.envelope)) {
            return response("rejected", "G54 origin is outside the verified machine XY envelope");
        }
    } else if ((zero_axes_ & kVerifiedXy) != kVerifiedXy) {
        return response("rejected", "set work X and Y zero in this session before capturing them");
    }
    auto result = accept(request, client);
    begin_controller(Command::work_xy, result.at("operation_id").get<std::string>());
    work_xy_.emplace(
        WorkXyOperation{.target = target, .restore = request.arguments.value("restore", false)});
    read_work_xy_modes(*work_xy_);
    return result;
}

void MachineService::interrupt_work_xy(std::string reason) {
    if (!work_xy_) {
        return;
    }
    const bool write_may_have_applied = work_xy_->before.has_value();
    needs_reset_ = needs_reset_ || write_may_have_applied;
    complete_controller(write_may_have_applied ? Outcome::uncertain : Outcome::interrupted,
                        std::move(reason));
}

void MachineService::read_work_xy_modes(WorkXyOperation& work) {
    work.phase = WorkXyPhase::modes;
    work.line = machine::LineId{next_generated_line_++};
    work.modes.reset();
    session_.submit_command(work.line, machine::ReadModes{});
}

void MachineService::on_work_xy_line(const machine::LineEvent& line) {
    if (!work_xy_ || !controller_operation_ || line.result == LineResult::queued ||
        line.result == LineResult::transmitted) {
        return;
    }
    auto& work = *work_xy_;
    if (line.result != LineResult::acknowledged) {
        const bool write_may_have_applied = work.before && (work.phase != WorkXyPhase::writing ||
                                                            line.result == LineResult::uncertain);
        needs_reset_ = needs_reset_ || write_may_have_applied;
        complete_controller(write_may_have_applied ? Outcome::uncertain : Outcome::failed,
                            "controller did not confirm G54 XY command");
        return;
    }
    if (work.phase == WorkXyPhase::writing) {
        read_work_xy_modes(work);
        return;
    }
    if (!work.modes || !work.modes->supported || work.modes->work_system != kG54 ||
        !work.modes->units) {
        needs_reset_ = needs_reset_ || work.before.has_value();
        complete_controller(work.before ? Outcome::uncertain : Outcome::failed,
                            "work-xy requires a fresh active G54 modal report");
        return;
    }
    work.phase = WorkXyPhase::observation;
    controller_operation_->proof_after = next_status_;
    next_poll_ = Clock::now();
}

void MachineService::observe_work_xy(const machine::StatusObservation& status) {
    if (!work_xy_ || !controller_operation_ || !profile_.envelope) {
        return;
    }
    auto& work = *work_xy_;
    if (work.phase != WorkXyPhase::observation || !status.request ||
        status.request->value < controller_operation_->proof_after) {
        return;
    }
    const bool wrote = work.before.has_value();
    if (!homed_ || status.epoch != epoch_ || status.report.state != ControllerState::idle) {
        needs_reset_ = needs_reset_ || wrote;
        complete_controller(wrote ? Outcome::uncertain : Outcome::failed,
                            "homed Idle evidence changed while checking the G54 offset");
        return;
    }
    const auto current = observed_frames(status);
    if (!current.verified || !current.machine || !current.offset) {
        return;
    }
    const auto& offset = *current.offset;
    const auto& target = work.target ? *work.target : verified_work_offset_;
    Json details{{"work_system", kG54}, {"observed_xy_mm", xy_json(offset)}, {"restored", false}};
    if (!within_xy(offset, *profile_.envelope) && !work.target) {
        complete_controller(Outcome::failed, "measured G54 origin is outside the XY envelope",
                            std::move(details));
        return;
    }
    if (work.before &&
        (core::distance_mm(*current.machine, work.before->machine) > kWorkXyToleranceMm ||
         std::abs(offset.z_mm - work.before->offset.z_mm) > kWorkXyToleranceMm)) {
        invalidate_reference();
        needs_reset_ = true;
        complete_controller(Outcome::uncertain, "machine position or work Z changed during restore",
                            std::move(details));
        return;
    }
    const bool matches = same_xy(offset, target);
    if (!matches && !wrote && work.restore) {
        restore_work_xy(work, target, current, status);
        return;
    }
    if (!matches) {
        details["expected_xy_mm"] = xy_json(target);
        if (!work.target) {
            invalidate_work_zero(Axis::all);
        }
        complete_controller(Outcome::failed, "observed G54 XY differs from the requested origin",
                            std::move(details));
        return;
    }
    if (!same_xy(offset, verified_work_offset_) ||
        std::abs(offset.z_mm - verified_work_offset_.z_mm) > kWorkXyToleranceMm) {
        invalidate_work_zero(Axis::z);
    }
    record_work_zero(Axis::x, offset);
    record_work_zero(Axis::y, offset);
    recovery_offset_ = OffsetObservation{offset, status.observed_at};
    details["restored"] = wrote;
    complete_controller(Outcome::completed, {}, std::move(details));
}

void MachineService::restore_work_xy(WorkXyOperation& work, const core::Coordinates& target,
                                     const core::PositionFrames& current,
                                     const machine::StatusObservation& status) {
    if (!controller_operation_ || !current.machine || !current.offset || !work.modes ||
        !work.modes->units) {
        complete_controller(Outcome::failed, "G54 restore lacks the verified starting coordinates");
        return;
    }
    work.before = WorkXyCoordinates{*current.machine, *current.offset};
    work.phase = WorkXyPhase::writing;
    work.line = machine::LineId{next_generated_line_++};
    controller_operation_->deadline = Clock::now() + kWorkXyDeadline;
    invalidate_work_zero(Axis::all);
    const machine::SetWorkXy offset{current.machine->x_mm - target.x_mm,
                                    current.machine->y_mm - target.y_mm, *work.modes->units};
    session_.submit_verified_command(
        work.line, offset, {status.epoch, status.sequence, status.observed_at + kFreshStatus},
        work.cancellation.get_token());
}

}  // namespace sentinel::service
