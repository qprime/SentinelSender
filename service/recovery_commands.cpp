#include <cassert>
#include <limits>
#include <utility>

#include "machine_service.hpp"

namespace sentinel::service {
namespace {

using core::Failure;
using machine::ControllerState;
using machine::RecoveryAxes;

constexpr auto kControllerDeadline = std::chrono::seconds{12};
constexpr auto kOffsetAge = std::chrono::seconds{5};
constexpr auto kClearanceApprovalAge = std::chrono::minutes{10};
constexpr auto kMaximumMove = std::chrono::hours{1};
constexpr auto kSecondsPerMinute = 60.0;
constexpr auto kMoveTimeMargin = 1.5;
constexpr auto kJobRequestBlock = std::uint64_t{1} << 32;
constexpr machine::LineId kRecoveryLine{std::numeric_limits<std::uint64_t>::max() - 1};
constexpr auto kLineLimit = machine::SessionOptions::kDefaultLineBytes;

Json path_json(const core::ClearancePath& path) {
    return {{"raise", position_json(path.raised)},
            {"traverse", position_json(path.above_target)},
            {"approach", position_json(path.target)}};
}

bool matches_offset(const core::PositionFrames& frames, const io::RecoveryCandidate& candidate,
                    double tolerance) {
    return frames.verified && frames.offset && candidate.chosen.record.position.offset &&
           core::distance_mm(*frames.offset, *candidate.chosen.record.position.offset) <= tolerance;
}

bool is_live(RecoveryPhase phase) {
    return phase != RecoveryPhase::staging && phase != RecoveryPhase::closing;
}

}  // namespace

void MachineService::invalidate_reference() {
    homed_ = false;
    zero_verified_ = false;
    zero_axes_ = 0;
    ++setup_revision_;
    recovery_offset_.reset();
}

bool MachineService::recovery_ready() const {
    return !shutting_down_ && !needs_reset_ && !job_ && !controller_operation_ &&
           !settings_pending_ && power_allows_motion() && usable_controller() &&
           link_ == machine::SessionState::ready && fresh_status() && status_ &&
           status_->epoch == epoch_ && status_->request &&
           status_->report.state == ControllerState::idle;
}

core::PositionFrames MachineService::recovery_frames() const {
    auto current = frames();
    if (current.verified || !homed_ || !zero_verified_ || !recovery_offset_ || current.offset ||
        Clock::now() - recovery_offset_->time >= kOffsetAge) {
        return current;
    }
    current.offset = recovery_offset_->offset;
    return core::resolve_frames(current, true);
}

Json MachineService::recovery_details(const RecoveryPlan& plan) const {
    const auto& selected = plan.candidate;
    const auto current = recovery_frames();
    assert(profile_.recovery);
    const auto& settings = *profile_.recovery;
    const auto& saved = selected.chosen.record.position;
    const bool same_offset = matches_offset(current, selected, settings.tolerance_mm);
    return {
        {"plan_id", plan.id},
        {"source_run", selected.source_run},
        {"file_hash", selected.file_hash},
        {"checkpoint", checkpoint_json(selected.chosen)},
        {"next_source_line", selected.chosen.next_source_line},
        {"last_source_line", selected.last_source_line},
        {"total_sendable_lines", selected.total_lines},
        {"controller_idle", recovery_ready()},
        {"live_position_verified", current.verified},
        {"work_offset_matches", same_offset},
        {"work_drift_mm", same_offset && current.work && saved.work
                              ? Json(core::distance_mm(*current.work, *saved.work))
                              : Json(nullptr)},
        {"clearance_z_mm", settings.clearance_z_mm},
        {"spindle_warmup_ms", settings.spindle_warmup.count()},
        {"setup", plan.setup ? Json("confirmed") : Json("fresh home and manual XYZ zero required")},
        {"path_machine_mm", plan.setup ? path_json(plan.setup->path) : Json(nullptr)},
        {"soft", selected.soft ? Json{{"feed_percent", selected.soft->feed_percent},
                                      {"distance_mm", selected.soft->distance_mm}}
                               : Json(nullptr)}};
}

Json MachineService::recovery_plan(const Request& request, ClientId client) {
    if (recovery_ || job_ || controller_operation_ || shutting_down_) {
        return response("rejected", "finish current machine work before planning recovery");
    }
    if (!profile_.recovery || !profile_.envelope || !profile_.envelope_verified ||
        profile_.controller != "grbl") {
        return response(
            "unavailable",
            "recovery requires a GRBL profile with verified bounds and recovery settings");
    }
    const auto soft = request.arguments.value("soft", false);
    if (soft && !profile_.recovery->soft) {
        return response("unavailable", "the machine profile has no soft-resume settings");
    }
    const auto run_id = request.arguments.at("run_id").get<std::string>();
    const io::RecoverySelection selection{request.arguments.value("checkpoint", std::size_t{}),
                                          kLineLimit,
                                          soft ? profile_.recovery->soft : std::nullopt};
    const auto result = accept(request, client);
    const auto plan_id = result.at("operation_id").get<std::string>();
    const auto revision = setup_revision_;
    if (!reader_.try_assess(run_id, selection, [this, plan_id, revision](auto assessed) {
            if (const auto* failure = std::get_if<Failure>(&assessed)) {
                finish(plan_id, Outcome::failed, failure->detail);
            } else if (recovery_ || job_ || controller_operation_ || shutting_down_) {
                finish(plan_id, Outcome::interrupted, "machine work changed during assessment");
            } else {
                recovery_plan_ =
                    RecoveryPlan{plan_id, std::get<io::RecoveryCandidate>(std::move(assessed)),
                                 revision, std::nullopt};
                finish(plan_id, Outcome::completed, {}, recovery_details(*recovery_plan_));
            }
        })) {
        finish(plan_id, Outcome::unavailable, "checkpoint reader is busy");
    }
    return requests_.at(request.id).result;
}

Json MachineService::recovery_command(const Request& request, ClientId client) {
    if (!recovery_plan_ || request.arguments.at("plan_id") != recovery_plan_->id) {
        return response("rejected", "unknown or superseded recovery plan");
    }
    if (!recovery_ready()) {
        return response("rejected",
                        "recovery requires a fresh Idle GRBL controller and available power");
    }
    if (request.spec->command == Command::recover_spindle) {
        return authorize_recovery_spindle(request, client);
    }
    if (recovery_) {
        return response("rejected", "recovery is already in progress");
    }
    if (request.spec->command == Command::recover_setup) {
        return confirm_recovery_setup(request, client);
    }
    return begin_recovery(request, client);
}

Json MachineService::confirm_recovery_setup(const Request& request, ClientId client) {
    assert(recovery_plan_ && profile_.envelope);
    auto& plan = *recovery_plan_;
    if (!homed_ || !zero_verified_ || latest_home_ <= plan.home_after) {
        return response("rejected",
                        "home and manually restore the original X, Y, and Z work zero after "
                        "requesting recovery");
    }
    const auto current = recovery_frames();
    assert(profile_.recovery);
    const auto& settings = *profile_.recovery;
    if (!current.verified || !current.machine) {
        return response("rejected", "current machine position and work offset are unknown");
    }
    if (!matches_offset(current, plan.candidate, settings.tolerance_mm)) {
        return response(
            "rejected",
            "restored work offset differs from the checkpoint; verify the original work zero");
    }
    const auto& checkpoint = plan.candidate.chosen.record;
    if (!checkpoint.position.work) {
        return response("rejected", "checkpoint work position is missing");
    }
    auto planned =
        core::plan_clearance(*profile_.envelope, current, *checkpoint.position.work, settings);
    if (const auto* failure = std::get_if<Failure>(&planned)) {
        return response("rejected", failure->detail);
    }
    const auto& path = std::get<core::ClearancePath>(planned);
    if (checkpoint.modes.spindle == core::Spindle::off &&
        checkpoint.position.work->z_mm <
            settings.spindle_off_min_z_mm.value_or(settings.clearance_z_mm)) {
        return response(
            "rejected",
            "checkpoint requires a spindle-off approach below the configured safe height");
    }
    auto result = accept(request, client);
    const auto operation = result.at("operation_id").get<std::string>();
    plan.setup = RecoverySetup{operation, setup_revision_, epoch_, *current.machine, path};
    finish(operation, Outcome::completed, {}, recovery_details(plan));
    return requests_.at(request.id).result;
}

Json MachineService::begin_recovery(const Request& request, ClientId client) {
    assert(recovery_plan_);
    const auto& plan = *recovery_plan_;
    if (!plan.setup || plan.setup->revision != setup_revision_ || plan.setup->epoch != epoch_ ||
        !recovery_at(plan.setup->start)) {
        return response("rejected",
                        "the recovery setup must be freshly confirmed at the current position");
    }
    auto result = accept(request, client);
    const auto operation = result.at("operation_id").get<std::string>();
    recovery_.emplace();
    recovery_->run_id = operation;
    recovery_->plan_id = plan.id;
    recovery_->active_operation = operation;
    run_operation_ = operation;
    if (!writer_.try_prepare_recovery(
            operation, {plan.candidate, plan.id, plan.setup->approval}, kLineLimit,
            [this](auto prepared) { recovery_prepared(std::move(prepared)); })) {
        finish_recovery_failure(Failure{"job journal is busy", {}});
    }
    return requests_.at(request.id).result;
}

void MachineService::recovery_prepared(core::Result<core::PreparedJob> result) {
    if (!recovery_) {
        return;
    }
    if (const auto* failure = std::get_if<Failure>(&result)) {
        finish_recovery_failure(*failure);
        return;
    }
    recovery_->journal_ready = true;
    prepared_ = std::get<core::PreparedJob>(std::move(result));
    assert(recovery_plan_);
    const auto& plan = *recovery_plan_;
    assert(plan.setup);
    const auto& setup = *plan.setup;
    if (!recovery_->failure.empty() || !recovery_ready() || !recovery_at(setup.start)) {
        fail_recovery("controller or setup changed before positioning");
        return;
    }
    modes_.reset();
    recovery_send(RecoveryPhase::check_modes, machine::ReadModes{});
}

bool MachineService::recovery_at(const core::Coordinates& target) const {
    const auto current = recovery_frames();
    assert(profile_.recovery && profile_.envelope && recovery_plan_);
    const auto tolerance = profile_.recovery->tolerance_mm;
    return current.machine && core::inside_envelope(*current.machine, *profile_.envelope) &&
           matches_offset(current, recovery_plan_->candidate, tolerance) &&
           core::distance_mm(*current.machine, target) <= tolerance;
}

void MachineService::recovery_send(RecoveryPhase phase, machine::ControllerCommand command) {
    assert(recovery_);
    recovery_->phase = phase;
    recovery_->proof_after = 0;
    recovery_->deadline = Clock::now() + kControllerDeadline;
    session_.submit_command(kRecoveryLine, command);
}

void MachineService::recovery_move(RecoveryPhase phase, RecoveryAxes axes,
                                   const core::Coordinates& point) {
    const auto current = recovery_frames();
    assert(profile_.recovery);
    const auto& settings = *profile_.recovery;
    const auto feed = phase == RecoveryPhase::approach ? settings.approach_feed_mm_per_min
                                                       : settings.traverse_feed_mm_per_min;
    assert(recovery_plan_ && recovery_);
    if (!current.machine ||
        !matches_offset(current, recovery_plan_->candidate, settings.tolerance_mm)) {
        fail_recovery("position or original work offset became unavailable before movement");
        return;
    }
    const auto travel = core::distance_mm(*current.machine, point) / feed * kSecondsPerMinute;
    if (travel > std::chrono::duration<double>(kMaximumMove).count()) {
        fail_recovery("planned recovery movement exceeds the time limit");
        return;
    }
    recovery_send(phase, machine::RecoveryMove{axes, point, feed});
    recovery_->deadline +=
        std::chrono::ceil<Clock::duration>(std::chrono::duration<double>{travel * kMoveTimeMargin});
}

void MachineService::recovery_line(const machine::LineEvent& line) {
    if (!recovery_ || !recovery_->failure.empty() || line.line != kRecoveryLine ||
        line.epoch != epoch_) {
        return;
    }
    using machine::LineResult;
    if (line.result == LineResult::acknowledged) {
        recovery_->proof_after = next_status_;
        next_poll_ = Clock::now();
    } else if (line.result != LineResult::queued && line.result != LineResult::transmitted) {
        auto reason = std::string{"controller did not acknowledge the recovery command"};
        if (line.controller_error) {
            reason += " (error " + std::to_string(*line.controller_error) + ')';
        }
        fail_recovery(std::move(reason));
    }
}

void MachineService::verify_recovery_context(const RecoverySetup& setup,
                                             const core::ModalState& modes) {
    if (!modes_ || !modes_->supported || !modes_->spindle || !modes.work_system ||
        modes_->work_system != modes.work_system) {
        fail_recovery(
            "controller did not verify the checkpoint's active work system and modal context");
        return;
    }
    if (recovery_at(setup.start)) {
        assert(recovery_);
        recovery_->may_have_moved = true;
        recovery_send(RecoveryPhase::context, machine::RecoveryContext{*modes.work_system});
    }
}

void MachineService::recovery_status(const machine::StatusObservation& observed) {
    if (!recovery_ || recovery_->proof_after == 0 || !observed.request ||
        observed.request->value < recovery_->proof_after || !recovery_ready()) {
        return;
    }
    auto& run = *recovery_;
    assert(recovery_plan_);
    const auto& plan = *recovery_plan_;
    assert(plan.setup && profile_.recovery);
    const auto& setup = *plan.setup;
    const auto& path = setup.path;
    const auto& modes = plan.candidate.chosen.record.modes;
    switch (run.phase) {
        case RecoveryPhase::check_modes:
            verify_recovery_context(setup, modes);
            break;
        case RecoveryPhase::context:
            if (recovery_at(setup.start)) {
                recovery_move(RecoveryPhase::raise, RecoveryAxes::z, path.raised);
            }
            break;
        case RecoveryPhase::raise:
            if (recovery_at(path.raised)) {
                recovery_move(RecoveryPhase::traverse, RecoveryAxes::xy, path.above_target);
            }
            break;
        case RecoveryPhase::traverse:
            if (recovery_at(path.above_target)) {
                run.phase = RecoveryPhase::at_clearance;
                run.proof_after = 0;
                run.deadline = Clock::now() + kClearanceApprovalAge;
                finish(run.active_operation, Outcome::completed, {}, recovery_details(plan));
                run.active_operation.clear();
            }
            break;
        case RecoveryPhase::spindle:
            if (recovery_at(path.above_target)) {
                run.phase = RecoveryPhase::warmup;
                run.proof_after = 0;
                run.deadline = Clock::now() + profile_.recovery->spindle_warmup;
            }
            break;
        case RecoveryPhase::approach:
            if (recovery_at(path.target)) {
                recovery_send(RecoveryPhase::restore, machine::RestoreProgramModes{modes});
            }
            break;
        case RecoveryPhase::restore:
            if (observed.report.work_offset && recovery_at(path.target)) {
                recovery_start_job(observed);
            }
            break;
        default:
            break;
    }
}

Json MachineService::authorize_recovery_spindle(const Request& request, ClientId client) {
    assert(recovery_plan_);
    if (!recovery_ || !recovery_plan_->setup || recovery_->phase != RecoveryPhase::at_clearance ||
        !recovery_at(recovery_plan_->setup->path.above_target)) {
        return response("rejected", "position at the approved clearance has not been verified");
    }
    const auto result = accept(request, client);
    recovery_->active_operation = result.at("operation_id").get<std::string>();
    recovery_->phase = RecoveryPhase::save_approval;
    recovery_->deadline = Clock::time_point::max();
    if (!writer_.try_approve_spindle(recovery_->active_operation, [this](const auto& failure) {
            recovery_spindle_saved(failure);
        })) {
        recovery_->phase = RecoveryPhase::at_clearance;
        fail_recovery("could not save spindle authorization");
    }
    return requests_.at(request.id).result;
}

void MachineService::recovery_spindle_saved(const io::WriteResult& failure) {
    assert(recovery_ && recovery_plan_);
    const auto& plan = *recovery_plan_;
    assert(plan.setup);
    const auto& path = plan.setup->path;
    recovery_->phase = RecoveryPhase::at_clearance;
    if (!recovery_->failure.empty() || failure || !recovery_ready() ||
        !recovery_at(path.above_target)) {
        fail_recovery(failure ? failure->detail
                              : "clearance or controller changed before spindle start");
        return;
    }
    const auto& modes = plan.candidate.chosen.record.modes;
    if (!modes.spindle) {
        fail_recovery("checkpoint spindle state is missing");
    } else if (*modes.spindle == core::Spindle::off) {
        recovery_move(RecoveryPhase::approach, RecoveryAxes::z, path.target);
    } else if (modes.spindle_rpm) {
        recovery_send(RecoveryPhase::spindle,
                      machine::RecoverySpindle{*modes.spindle, *modes.spindle_rpm});
    } else {
        fail_recovery("checkpoint spindle speed is missing");
    }
}

void MachineService::recovery_tick(Clock::time_point now) {
    if (!recovery_ || !is_live(recovery_->phase)) {
        return;
    }
    if (!power_allows_motion() || link_ != machine::SessionState::ready) {
        fail_recovery("controller or power became unavailable during recovery");
        return;
    }
    if (now < recovery_->deadline) {
        return;
    }
    assert(recovery_plan_);
    const auto& plan = *recovery_plan_;
    assert(plan.setup);
    const auto& path = plan.setup->path;
    if (recovery_->phase == RecoveryPhase::warmup && recovery_ready() &&
        recovery_at(path.above_target)) {
        recovery_move(RecoveryPhase::approach, RecoveryAxes::z, path.target);
    } else {
        fail_recovery(
            "recovery did not receive timely authorization or verified controller evidence");
    }
}

void MachineService::recovery_start_job(const machine::StatusObservation& status) {
    assert(recovery_ && recovery_plan_ && prepared_);
    const auto& record = recovery_plan_->candidate.chosen.record;
    const machine::JobStart evidence{status,
                                     capabilities_.dialect,
                                     report_units_,
                                     record.modes,
                                     machine::StatusRequestId{next_job_request_},
                                     true,
                                     true,
                                     true,
                                     record.snapshot.progress.completed};
    next_job_request_ += kJobRequestBlock;
    total_lines_ = prepared_->program.lines.size();
    job_.emplace(std::move(prepared_->program), settings_.checkpoint_interval,
                 [this](machine::JobAction action) { on_job_action(std::move(action)); });
    session_.release_idle_gate();
    if (!job_->start(evidence, Clock::now())) {
        job_.reset();
        fail_recovery("controller Idle evidence expired before replay");
        return;
    }
    job_result_operation_ = recovery_->active_operation;
    job_soft_resume_ = recovery_plan_->candidate.soft;
    recovery_.reset();
    recovery_plan_.reset();
    prepared_.reset();
}

void MachineService::fail_recovery(std::string reason) {
    if (!recovery_ || recovery_->phase == RecoveryPhase::closing) {
        return;
    }
    auto& run = *recovery_;
    if (run.failure.empty()) {
        run.failure = std::move(reason);
        if (run.may_have_moved) {
            invalidate_reference();
            if (run.phase != RecoveryPhase::at_clearance) {
                needs_reset_ = true;
                recovery_reset_requested_ = true;
                session_.send_realtime(machine::RealtimeCommand::reset);
            }
        }
    }
    if (!run.journal_ready || run.phase == RecoveryPhase::save_approval) {
        return;
    }
    run.phase = RecoveryPhase::closing;
    prepared_.reset();
    assert(recovery_plan_);
    const auto& plan = *recovery_plan_;
    assert(plan.setup);
    const auto& record = plan.candidate.chosen.record;
    const core::JobRecord interrupted{
        {core::JobState::interrupted, record.snapshot.progress, run.failure},
        plan.setup->epoch,
        {},
        {},
        false,
        true};
    if (!writer_.try_append(interrupted,
                            [this](const auto& failure) { finish_recovery_failure(failure); })) {
        finish_recovery_failure(Failure{"job journal is busy", {}});
    }
}

void MachineService::finish_recovery_failure(const io::WriteResult& failure) {
    assert(recovery_);
    auto run = std::move(*recovery_);
    recovery_.reset();
    recovery_plan_.reset();
    run_operation_.clear();
    if (failure) {
        if (!run.failure.empty()) {
            run.failure += " (journal: " + failure->detail + ')';
        } else {
            run.failure = failure->detail;
        }
    }
    if (!run.active_operation.empty()) {
        finish(run.active_operation, Outcome::failed, run.failure);
    }
    publish("recovery_failed", {{"run_id", run.run_id}, {"reason", run.failure}});
}

}  // namespace sentinel::service
