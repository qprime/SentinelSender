#include <utility>

#include "machine_service.hpp"

namespace sentinel::service {
namespace {

constexpr auto kOffsetAge = std::chrono::seconds{5};
constexpr auto kJobRequestBlock = std::uint64_t{1} << 32;

RecoveryIntent recovery_intent(Command command) {
    switch (command) {
        case Command::recover_setup:
            return RecoveryIntent::confirm_setup;
        case Command::recover_spindle:
            return RecoveryIntent::start_spindle;
        default:
            return RecoveryIntent::position;
    }
}

Json path_json(const core::ClearancePath& path) {
    return {{"raise", position_json(path.raised)},
            {"traverse", position_json(path.above_target)},
            {"approach", position_json(path.target)}};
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
           !settings_pending_ && !settings_write_ && !unresolved_setting_ &&
           power_allows_motion() && usable_controller() && link_ == machine::SessionState::ready &&
           fresh_status() && status_ && status_->epoch == epoch_ && status_->request &&
           status_->report.state == machine::ControllerState::idle;
}

bool MachineService::recovery_planning_allowed() const {
    return !job_ && !controller_operation_ && !settings_write_ && !shutting_down_;
}

core::PositionFrames MachineService::recovery_frames(Clock::time_point now) const {
    auto current = frames();
    if (current.verified || !homed_ || !zero_verified_ || !recovery_offset_ || current.offset ||
        now - recovery_offset_->time >= kOffsetAge) {
        return current;
    }
    current.offset = recovery_offset_->offset;
    return core::resolve_frames(current, true);
}

RecoveryEvidence MachineService::recovery_evidence(Clock::time_point now) const {
    return {now,
            recovery_frames(now),
            epoch_,
            setup_revision_,
            latest_home_,
            homed_ && zero_verified_,
            recovery_ready(),
            !shutting_down_ && power_allows_motion() && link_ == machine::SessionState::ready};
}

Json MachineService::recovery_details() const {
    const auto plan = recovery_.plan(recovery_evidence(Clock::now()));
    if (!plan) {
        return nullptr;
    }
    const auto& candidate = *plan->candidate;
    const auto& settings = plan->settings;
    return {
        {"plan_id", plan->id},
        {"source_run", candidate.source_run},
        {"file_hash", candidate.file_hash},
        {"checkpoint", checkpoint_json(candidate.chosen)},
        {"next_source_line", candidate.chosen.next_source_line},
        {"last_source_line", candidate.last_source_line},
        {"total_sendable_lines", candidate.total_lines},
        {"controller_idle", plan->controller_idle},
        {"live_position_verified", plan->live_position_verified},
        {"work_offset_matches", plan->offset_matches},
        {"work_drift_mm", plan->work_drift_mm ? Json(*plan->work_drift_mm) : Json(nullptr)},
        {"clearance_z_mm", settings.clearance_z_mm},
        {"spindle_warmup_ms", settings.spindle_warmup.count()},
        {"setup", plan->path ? Json("confirmed") : Json("fresh home and manual XYZ zero required")},
        {"path_machine_mm", plan->path ? path_json(*plan->path) : Json(nullptr)},
        {"soft", candidate.soft ? Json{{"feed_percent", candidate.soft->feed_percent},
                                       {"distance_mm", candidate.soft->distance_mm}}
                                : Json(nullptr)}};
}

Json MachineService::recovery_plan(const Request& request, ClientId client) {
    if (!recovery_planning_allowed() || recovery_.active()) {
        return response("rejected", "finish current machine work before planning recovery");
    }
    const auto soft = request.arguments.value("soft", false);
    if (const auto failure = recovery_.check_plan(soft)) {
        return response("unavailable", failure->detail);
    }
    const auto accepted = accept(request, client);
    apply_recovery(recovery_.assess(accepted.at("operation_id").get<std::string>(),
                                    request.arguments.at("run_id").get<std::string>(),
                                    request.arguments.value("checkpoint", std::size_t{}), soft,
                                    recovery_evidence(Clock::now())));
    return requests_.at(request.id).result;
}

Json MachineService::recovery_command(const Request& request, ClientId client) {
    const auto evidence = recovery_evidence(Clock::now());
    const auto& plan_id = request.arguments.at("plan_id").get_ref<const std::string&>();
    const auto approval =
        recovery_.approve(recovery_intent(request.spec->command), plan_id, evidence);
    if (const auto* failure = std::get_if<core::Failure>(&approval)) {
        return response("rejected", failure->detail);
    }
    const auto accepted = accept(request, client);
    apply_recovery(recovery_.accept(std::get<RecoveryApproval>(approval),
                                    accepted.at("operation_id").get<std::string>(), evidence));
    return requests_.at(request.id).result;
}

void MachineService::apply_recovery(RecoveryActions actions) {
    for (auto& action : actions) {
        std::visit(
            [this](auto&& value) { dispatch_recovery(std::forward<decltype(value)>(value)); },
            std::move(action));
    }
}

void MachineService::dispatch_recovery(AssessRecovery assessment) {
    if (!reader_.try_assess(std::move(assessment.source_run), assessment.selection,
                            [this, operation = assessment.operation_id](auto result) {
                                apply_recovery(recovery_.assessed(operation, std::move(result),
                                                                  recovery_planning_allowed()));
                            })) {
        apply_recovery(recovery_.assessed(assessment.operation_id,
                                          core::Failure{"checkpoint reader is busy", {}},
                                          recovery_planning_allowed(), Outcome::unavailable));
    }
}

void MachineService::dispatch_recovery(StageRecovery stage) {
    if (!writer_.try_prepare_recovery(std::move(stage.run_id), std::move(stage.origin),
                                      machine::SessionOptions::kDefaultLineBytes,
                                      [this, ticket = stage.ticket](auto prepared) {
                                          apply_recovery(
                                              recovery_.staged(ticket, std::move(prepared),
                                                               recovery_evidence(Clock::now())));
                                      })) {
        apply_recovery(recovery_.staged(stage.ticket, core::Failure{"job journal is busy", {}},
                                        recovery_evidence(Clock::now())));
    }
}

void MachineService::dispatch_recovery(SaveRecoverySpindle approval) {
    if (!writer_.try_approve_spindle(
            std::move(approval.operation_id), [this, ticket = approval.ticket](auto failure) {
                apply_recovery(recovery_.spindle_saved(ticket, std::move(failure),
                                                       recovery_evidence(Clock::now())));
            })) {
        apply_recovery(recovery_.spindle_saved(
            approval.ticket, core::Failure{"could not save spindle authorization", {}},
            recovery_evidence(Clock::now())));
    }
}

void MachineService::dispatch_recovery(CloseRecovery close) {
    if (!writer_.try_append(std::move(close.record), [this, ticket = close.ticket](auto failure) {
            apply_recovery(recovery_.closed(ticket, std::move(failure)));
        })) {
        apply_recovery(recovery_.closed(close.ticket, core::Failure{"job journal is busy", {}}));
    }
}

void MachineService::dispatch_recovery(SendRecoveryCommand send) {
    if (!recovery_ready() || send.epoch != epoch_) {
        fail_recovery("controller or power became unavailable during recovery");
        return;
    }
    session_.submit_command(send.line, send.command);
}

void MachineService::dispatch_recovery(PollRecovery /*poll*/) { next_poll_ = Clock::now(); }

void MachineService::dispatch_recovery(InvalidateRecoveryReference invalidation) {
    invalidate_reference();
    if (invalidation.reset) {
        needs_reset_ = true;
        recovery_reset_requested_ = true;
        session_.send_realtime(machine::RealtimeCommand::reset);
    }
}

void MachineService::dispatch_recovery(StartRecoveryJob handoff) {
    const auto ticket = handoff.ticket;
    const auto started = start_recovered_job(std::move(handoff));
    apply_recovery(recovery_.job_started(ticket, started));
}

void MachineService::dispatch_recovery(RecoveryResult result) {
    if (!result.operation_id.empty()) {
        finish(result.operation_id, result.outcome, result.reason,
               result.outcome == Outcome::completed ? recovery_details() : Json(nullptr));
    }
    if (!result.failed_run.empty()) {
        publish("recovery_failed", {{"run_id", result.failed_run}, {"reason", result.reason}});
    }
}

bool MachineService::start_recovered_job(StartRecoveryJob handoff) {
    if (!recovery_ready() || handoff.idle.epoch != epoch_) {
        return false;
    }
    const machine::JobStart evidence{std::move(handoff.idle),
                                     capabilities_.dialect,
                                     report_units_,
                                     handoff.modes,
                                     machine::StatusRequestId{next_job_request_},
                                     true,
                                     true,
                                     true,
                                     handoff.replay_prefix};
    next_job_request_ += kJobRequestBlock;
    total_lines_ = handoff.prepared.program.lines.size();
    run_operation_ = std::move(handoff.prepared.id);
    job_result_operation_ = std::move(handoff.operation_id);
    job_soft_resume_ = handoff.soft;
    job_.emplace(std::move(handoff.prepared.program), settings_.checkpoint_interval,
                 [this, gate_open = false](machine::JobAction action) mutable {
                     if (!gate_open) {
                         session_.release_idle_gate();
                         gate_open = true;
                     }
                     on_job_action(std::move(action));
                 });
    if (job_->start(evidence, Clock::now())) {
        return true;
    }
    job_.reset();
    run_operation_.clear();
    job_result_operation_.clear();
    job_soft_resume_.reset();
    total_lines_ = 0;
    return false;
}

void MachineService::fail_recovery(std::string reason) {
    apply_recovery(recovery_.interrupt(std::move(reason)));
}

}  // namespace sentinel::service
