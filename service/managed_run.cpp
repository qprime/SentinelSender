#include <cmath>
#include <utility>

#include "machine_service.hpp"

namespace sentinel::service {
namespace {

using core::ClearanceMoveKind;
using machine::ControllerState;

constexpr auto kReadbackDeadline = std::chrono::seconds{12};
constexpr auto kTravelDeadline = std::chrono::minutes{5};

bool matches(const core::Coordinates& left, const core::Coordinates& right) {
    return core::distance_mm(left, right) <= core::kManagedPositionToleranceMm;
}

bool needs_move(ClearanceMoveKind kind, const core::Coordinates& start,
                const core::Coordinates& target) {
    if (kind == ClearanceMoveKind::traverse) {
        return start.x_mm != target.x_mm || start.y_mm != target.y_mm;
    }
    return kind == ClearanceMoveKind::raise ? start.z_mm < target.z_mm : start.z_mm != target.z_mm;
}

}  // namespace

void MachineService::publish_managed_plan() {
    if (!controller_operation_ || !managed_run_) {
        return;
    }
    controller_operation_->phase = Phase::saving_managed_plan;
    const auto queued =
        writer_.try_record_managed_plan(*managed_run_, [this](const io::WriteResult& failure) {
            if (!controller_operation_ ||
                controller_operation_->phase != Phase::saving_managed_plan) {
                return;
            }
            controller_operation_->phase = Phase::checking_travel;
            if (failure || !stage_failure_.empty()) {
                fail_prepared(failure ? "managed plan journal update failed: " + failure->detail
                                      : stage_failure_);
            } else {
                read_run_modes(*controller_operation_);
            }
        });
    if (!queued) {
        controller_operation_->phase = Phase::checking_travel;
        fail_prepared("managed plan journal update unavailable");
    }
}

void MachineService::begin_managed_entry(const machine::StatusObservation& status) {
    if (!managed_run_ || !preflight_start_ || !controller_operation_ || !prepared_ ||
        !status.request || !homed_ || !zero_verified_ || !power_allows_motion() || shutting_down_) {
        fail_prepared("managed entry requires verified setup and staged program evidence");
        return;
    }
    controller_operation_->phase = Phase::managed_entry;
    controller_operation_->deadline = Clock::time_point::max();
    auto& motion = managed_motion_.emplace(
        ManagedMotion{true, Clock::now() + kReadbackDeadline, preflight_start_->machine});
    motion.proof_after = status.request->value;
    next_poll_ = Clock::now();
}

void MachineService::begin_managed_finish(const machine::StatusObservation& status) {
    if (!managed_run_ || !job_ || !homed_ || !zero_verified_ || !power_allows_motion() ||
        shutting_down_ || status.epoch != epoch_ || link_ != machine::SessionState::ready) {
        if (job_) {
            job_->fail_managed_finish(
                "managed finish requires a confirmed program boundary and verified setup");
        }
        return;
    }
    auto& motion = managed_motion_.emplace(
        ManagedMotion{false, Clock::now() + kReadbackDeadline, managed_run_->program_end_machine});
    motion.spindle_needs_stop = true;
    motion.proof_after = next_status_;
    next_poll_ = Clock::now();
}

void MachineService::observe_managed_motion(const machine::StatusObservation& status) {
    if (!managed_motion_ || !managed_run_ || !profile_.envelope) {
        return;
    }
    auto& motion = *managed_motion_;
    if (!homed_ || !zero_verified_ || !power_allows_motion() || shutting_down_ ||
        link_ != machine::SessionState::ready || status.epoch != staging_epoch_ ||
        status.report.state == ControllerState::alarm ||
        status.report.state == ControllerState::door ||
        status.report.state == ControllerState::hold) {
        fail_managed_motion("managed motion lost Idle readiness or the verified setup");
        return;
    }
    if (motion.phase == ManagedMotionPhase::awaiting_reply || !status.request ||
        status.request->value < motion.proof_after ||
        status.report.state != ControllerState::idle) {
        return;
    }
    if (motion.spindle_needs_stop) {
        send_managed_step(motion, machine::SpindleOff{}, status);
        return;
    }
    if (status.position != machine::PositionEvidence::reported) {
        fail_managed_motion("managed motion position is missing");
        return;
    }
    const auto current = observed_frames(status);
    if (!current.verified || !current.machine || !current.offset || !current.work) {
        return;
    }
    if (core::distance_mm(*current.offset, managed_run_->work_offset) != 0 ||
        !core::inside_envelope(*current.machine, *profile_.envelope)) {
        fail_managed_motion(
            "managed motion work offset changed or machine position left the verified envelope");
        return;
    }
    advance_managed_motion(motion, status, current);
}

void MachineService::advance_managed_motion(ManagedMotion& motion,
                                            const machine::StatusObservation& status,
                                            const core::PositionFrames& current) {
    if (!managed_run_ || !current.machine || !profile_.envelope) {
        return;
    }
    auto& moves = motion.entering ? managed_run_->entry : managed_run_->finish;
    if (motion.phase == ManagedMotionPhase::checking_target) {
        auto& move = moves.at(motion.step);
        if (!matches(*current.machine, move.target_machine)) {
            fail_managed_motion("controller did not reach the planned managed target");
            return;
        }
        move.confirmed_machine = current.machine;
        motion.start_machine = *current.machine;
        ++motion.step;
        motion.phase = ManagedMotionPhase::awaiting_idle;
    } else if (!matches(*current.machine, motion.start_machine)) {
        fail_managed_motion("controller position changed before managed motion");
        return;
    }
    while (motion.step < moves.size()) {
        auto& move = moves.at(motion.step);
        const auto precision = travel_precision(status);
        if (move.kind == ClearanceMoveKind::traverse &&
            current.machine->z_mm <
                move.target_machine.z_mm -
                    core::clearance_readback_tolerance_mm(precision, move.target_machine.z_mm)) {
            fail_managed_motion("controller did not reach the required clearance before XY motion");
            return;
        }
        if (needs_move(move.kind, *current.machine, move.target_machine)) {
            if (const auto failure = core::check_clearance_move(*current.machine, move,
                                                                *profile_.envelope, precision)) {
                fail_managed_motion(failure->detail);
                return;
            }
            const auto axes = move.kind == ClearanceMoveKind::traverse ? machine::RecoveryAxes::xy
                                                                       : machine::RecoveryAxes::z;
            send_managed_step(
                motion, machine::ClearanceJog{{axes, move.target_machine, move.feed_mm_per_min}},
                status);
            return;
        }
        if (!matches(*current.machine, move.target_machine)) {
            fail_managed_motion("controller position is not at the planned managed clearance");
            return;
        }
        move.confirmed_machine = current.machine;
        ++motion.step;
    }
    complete_managed_position(motion.entering, status, current);
}

void MachineService::complete_managed_position(bool entering,
                                               const machine::StatusObservation& status,
                                               const core::PositionFrames& current) {
    cancel_managed_motion();
    if (entering && current.machine && preflight_start_ && controller_operation_ && prepared_ &&
        profile_.envelope) {
        managed_entry_position_ = current.machine;
        auto start = *preflight_start_;
        start.machine = *current.machine;
        start.position_uncertainty_mm = status.report.machine_position
                                            ? start.offset_uncertainty_mm
                                            : 2 * start.offset_uncertainty_mm;
        check_run_travel(*controller_operation_, *prepared_, *profile_.envelope, start);
    } else if (!entering && job_ && managed_run_ && current.work) {
        const auto retract = managed_run_->options.settings.retract_z_mm;
        const core::Coordinates expected{
            0,
            0,
            managed_run_->finish.back().target_machine.z_mm - managed_run_->work_offset.z_mm,
            {}};
        if (!matches(*current.work, expected) ||
            current.work->z_mm < retract - core::kManagedPositionToleranceMm) {
            job_->fail_managed_finish("final work-zero return and raised Z could not be verified");
            return;
        }
        managed_final_position_ = current;
        job_->complete_managed_finish(current);
    }
}

void MachineService::send_managed_step(ManagedMotion& motion, machine::ControllerCommand command,
                                       const machine::StatusObservation& status) {
    motion.line = machine::LineId{next_generated_line_++};
    motion.deadline = Clock::now() + kReadbackDeadline;
    motion.phase = ManagedMotionPhase::awaiting_reply;
    session_.submit_verified_command(
        motion.line, command, {status.epoch, status.sequence, status.observed_at + kFreshStatus},
        motion.cancellation.get_token());
}

void MachineService::on_managed_line(const machine::LineEvent& line) {
    if (!managed_motion_) {
        return;
    }
    if (line.result == machine::LineResult::queued ||
        line.result == machine::LineResult::transmitted) {
        return;
    }
    if (line.result != machine::LineResult::acknowledged) {
        fail_managed_motion("managed move or spindle stop was not acknowledged");
        return;
    }
    auto& motion = *managed_motion_;
    if (motion.spindle_needs_stop) {
        motion.spindle_needs_stop = false;
        motion.phase = ManagedMotionPhase::awaiting_idle;
        motion.deadline = Clock::now() + kReadbackDeadline;
    } else {
        motion.phase = ManagedMotionPhase::checking_target;
        motion.deadline = Clock::now() + kTravelDeadline;
    }
    motion.proof_after = next_status_;
    next_poll_ = Clock::now();
}

void MachineService::fail_managed_motion(std::string reason) {
    if (!managed_motion_) {
        return;
    }
    if (managed_motion_->entering) {
        fail_prepared(std::move(reason));
    } else {
        cancel_managed_motion();
        session_.send_realtime(machine::RealtimeCommand::jog_cancel);
        if (job_) {
            job_->fail_managed_finish(std::move(reason));
        }
    }
}

void MachineService::cancel_managed_motion() {
    if (managed_motion_) {
        managed_motion_->cancellation.request_stop();
        managed_motion_.reset();
    }
}

void MachineService::clear_managed_run() {
    cancel_managed_motion();
    managed_options_.reset();
    managed_run_.reset();
    managed_entry_position_.reset();
    managed_final_position_.reset();
    managed_finish_cancelled_ = false;
}

void MachineService::settle_entry_abort(Outcome outcome, std::string reason) {
    if (auto pending = std::exchange(pending_entry_abort_, std::nullopt)) {
        finish(pending->operation_id, outcome, std::move(reason));
    }
}

Json MachineService::managed_result() const {
    if (!managed_run_) {
        return nullptr;
    }
    return {
        {"managed",
         managed_run_->options.kind == core::ManagedRunKind::marker ? "marker" : "carve"},
        {"retract_z_mm", managed_run_->options.settings.retract_z_mm},
        {"entry_work", position_json(managed_run_->options.entry_work)},
        {"entry_machine", position_json(managed_entry_position_)},
        {"final_machine",
         managed_final_position_ ? position_json(managed_final_position_->machine) : Json(nullptr)},
        {"final_work",
         managed_final_position_ ? position_json(managed_final_position_->work) : Json(nullptr)}};
}

}  // namespace sentinel::service
