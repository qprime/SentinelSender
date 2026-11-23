#include "recovery_workflow.hpp"

#include <cassert>
#include <utility>

namespace sentinel::service {
namespace {

using core::Failure;
using machine::ControllerState;
using machine::RecoveryAxes;

constexpr auto kControllerDeadline = std::chrono::seconds{12};
constexpr auto kClearanceApprovalAge = std::chrono::minutes{10};
constexpr auto kMaximumMove = std::chrono::hours{1};
constexpr auto kSecondsPerMinute = 60.0;
constexpr auto kMoveTimeMargin = 1.5;
constexpr auto kLineLimit = machine::SessionOptions::kDefaultLineBytes;

RecoveryActions completed(std::string operation_id) {
    return {RecoveryResult{std::move(operation_id), Outcome::completed, {}, {}}};
}

}  // namespace

RecoveryWorkflow::RecoveryWorkflow(const core::MachineProfile& profile) {
    if (profile.controller == "grbl" && profile.envelope_verified && profile.envelope &&
        profile.recovery) {
        configuration_ = Configuration{*profile.envelope, *profile.recovery};
    }
}

std::optional<Failure> RecoveryWorkflow::check_plan(bool soft) const {
    if (!configuration_) {
        return Failure{
            "recovery requires a GRBL profile with verified bounds and recovery settings", {}};
    }
    if (soft && !configuration_->settings.soft) {
        return Failure{"the machine profile has no soft-resume settings", {}};
    }
    return std::nullopt;
}

RecoveryActions RecoveryWorkflow::assess(std::string operation_id, std::string source_run,
                                         std::size_t checkpoint, bool soft,
                                         const RecoveryEvidence& evidence) {
    assert(configuration_);
    if (assessment_) {
        return {RecoveryResult{
            std::move(operation_id), Outcome::unavailable, "checkpoint reader is busy", {}}};
    }
    assessment_ = Assessment{operation_id, evidence.setup_revision};
    const io::RecoverySelection selection{checkpoint, kLineLimit,
                                          soft ? configuration_->settings.soft : std::nullopt};
    return {AssessRecovery{std::move(operation_id), std::move(source_run), selection}};
}

RecoveryActions RecoveryWorkflow::assessed(std::string_view operation_id,
                                           core::Result<io::RecoveryCandidate> result,
                                           bool machine_free, Outcome failure_outcome) {
    if (!assessment_ || assessment_->operation_id != operation_id) {
        return {};
    }
    auto assessment = std::move(*assessment_);
    assessment_.reset();
    if (auto* failure = std::get_if<Failure>(&result)) {
        return {RecoveryResult{
            std::move(assessment.operation_id), failure_outcome, std::move(failure->detail), {}}};
    }
    if (!machine_free || attempt_) {
        return {RecoveryResult{std::move(assessment.operation_id),
                               Outcome::interrupted,
                               "machine work changed during assessment",
                               {}}};
    }
    plan_ = Plan{assessment.operation_id, std::get<io::RecoveryCandidate>(std::move(result)),
                 assessment.home_after, std::nullopt};
    return completed(std::move(assessment.operation_id));
}

core::Result<RecoveryApproval> RecoveryWorkflow::approve(RecoveryIntent intent,
                                                         std::string_view plan_id,
                                                         const RecoveryEvidence& evidence) const {
    if (!plan_ || plan_->id != plan_id) {
        return Failure{"unknown or superseded recovery plan", {}};
    }
    if (!evidence.idle_ready) {
        return Failure{"recovery requires a fresh Idle GRBL controller and available power", {}};
    }
    const auto& plan = *plan_;
    if (intent == RecoveryIntent::start_spindle) {
        const auto* waiting = attempt_ ? std::get_if<AtClearance>(&attempt_->wait) : nullptr;
        if (waiting == nullptr || evidence.now >= waiting->deadline || !plan.setup ||
            !setup_current(evidence) || !at(evidence, plan.setup->verified.path.above_target)) {
            return Failure{"position at the approved clearance has not been verified", {}};
        }
        return RecoveryApproval{StartRecoverySpindle{}};
    }
    if (attempt_) {
        return Failure{"recovery is already in progress", {}};
    }
    if (intent == RecoveryIntent::confirm_setup) {
        return approve_setup(plan, evidence);
    }
    if (!plan.setup || !setup_current(evidence) || !at(evidence, plan.setup->verified.start)) {
        return Failure{"the recovery setup must be freshly confirmed at the current position", {}};
    }
    return RecoveryApproval{PositionRecovery{}};
}

core::Result<RecoveryApproval> RecoveryWorkflow::approve_setup(
    const Plan& plan, const RecoveryEvidence& evidence) const {
    if (!evidence.setup_verified || evidence.latest_home <= plan.home_after) {
        return Failure{
            "home and manually restore the original X, Y, and Z work zero after requesting "
            "recovery",
            {}};
    }
    const auto& current = evidence.position;
    if (!current.verified || !current.machine) {
        return Failure{"current machine position and work offset are unknown", {}};
    }
    if (!matches_offset(current)) {
        return Failure{
            "restored work offset differs from the checkpoint; verify the original work zero", {}};
    }
    const auto& checkpoint = plan.candidate.chosen.record;
    if (!checkpoint.position.work) {
        return Failure{"checkpoint work position is missing", {}};
    }
    assert(configuration_);
    const auto& configuration = *configuration_;
    const auto& settings = configuration.settings;
    auto path =
        core::plan_clearance(configuration.envelope, current, *checkpoint.position.work, settings);
    if (const auto* failure = std::get_if<Failure>(&path)) {
        return *failure;
    }
    if (checkpoint.modes.spindle == core::Spindle::off &&
        checkpoint.position.work->z_mm <
            settings.spindle_off_min_z_mm.value_or(settings.clearance_z_mm)) {
        return Failure{
            "checkpoint requires a spindle-off approach below the configured safe height", {}};
    }
    return RecoveryApproval{
        ConfirmRecoverySetup{std::get<core::ClearancePath>(path), *current.machine}};
}

RecoveryActions RecoveryWorkflow::accept(const RecoveryApproval& approval, std::string operation_id,
                                         const RecoveryEvidence& evidence) {
    assert(plan_);
    auto& plan = *plan_;
    if (const auto* verified = std::get_if<ConfirmRecoverySetup>(&approval)) {
        plan.setup = Setup{operation_id, evidence.setup_revision, evidence.epoch, *verified};
        return completed(std::move(operation_id));
    }
    const RecoveryTicket ticket{next_ticket_++};
    if (std::holds_alternative<PositionRecovery>(approval)) {
        assert(plan.setup && !attempt_);
        attempt_ = Attempt{operation_id,
                           operation_id,
                           PendingJournal{JournalStep::stage, ticket},
                           std::nullopt,
                           {}};
        return {StageRecovery{
            ticket, std::move(operation_id), {plan.candidate, plan.id, plan.setup->approval}}};
    }
    assert(attempt_);
    attempt_->operation_id = operation_id;
    attempt_->wait = PendingJournal{JournalStep::spindle_approval, ticket};
    return {SaveRecoverySpindle{ticket, std::move(operation_id)}};
}

bool RecoveryWorkflow::active() const { return attempt_.has_value(); }

std::optional<RecoveryRunView> RecoveryWorkflow::run() const {
    if (!attempt_) {
        return std::nullopt;
    }
    assert(plan_);
    const auto& attempt = *attempt_;
    return RecoveryRunView{plan_->id, attempt.run_id,
                           std::holds_alternative<AtClearance>(attempt.wait),
                           motion_uncertain(attempt)};
}

std::optional<RecoveryPlanView> RecoveryWorkflow::plan(const RecoveryEvidence& evidence) const {
    if (!plan_ || !configuration_) {
        return std::nullopt;
    }
    const auto& plan = *plan_;
    const auto& position = evidence.position;
    const auto& saved = plan.candidate.chosen.record.position;
    const bool same_offset = matches_offset(position);
    RecoveryPlanView view{plan.id,
                          &plan.candidate,
                          configuration_->settings,
                          plan.setup ? std::optional{plan.setup->verified.path} : std::nullopt,
                          std::nullopt,
                          evidence.idle_ready,
                          position.verified,
                          same_offset};
    if (same_offset && position.work && saved.work) {
        view.work_drift_mm = core::distance_mm(*position.work, *saved.work);
    }
    return view;
}

bool RecoveryWorkflow::matches_offset(const core::PositionFrames& position) const {
    assert(plan_ && configuration_);
    const auto& offset = plan_->candidate.chosen.record.position.offset;
    return position.verified && position.offset && offset &&
           core::distance_mm(*position.offset, *offset) <= configuration_->settings.tolerance_mm;
}

bool RecoveryWorkflow::at(const RecoveryEvidence& evidence, const core::Coordinates& target) const {
    assert(configuration_);
    const auto& position = evidence.position;
    const auto& configuration = *configuration_;
    return position.machine && core::inside_envelope(*position.machine, configuration.envelope) &&
           matches_offset(position) &&
           core::distance_mm(*position.machine, target) <= configuration.settings.tolerance_mm;
}

bool RecoveryWorkflow::setup_current(const RecoveryEvidence& evidence) const {
    assert(plan_);
    const auto& plan = *plan_;
    return plan.setup && plan.setup->epoch == evidence.epoch &&
           plan.setup->revision == evidence.setup_revision && evidence.setup_verified;
}

bool RecoveryWorkflow::pending(JournalStep step, RecoveryTicket ticket) const {
    const auto* waiting = attempt_ ? std::get_if<PendingJournal>(&attempt_->wait) : nullptr;
    return waiting != nullptr && waiting->step == step && waiting->ticket == ticket;
}

bool RecoveryWorkflow::motion_uncertain(const Attempt& attempt) {
    return attempt.may_have_moved && !std::holds_alternative<AtClearance>(attempt.wait);
}

RecoveryActions RecoveryWorkflow::staged(RecoveryTicket ticket,
                                         core::Result<core::PreparedJob> result,
                                         const RecoveryEvidence& evidence) {
    if (!pending(JournalStep::stage, ticket)) {
        return {};
    }
    if (auto* failure = std::get_if<Failure>(&result)) {
        return finish_failure(std::move(*failure));
    }
    assert(attempt_ && plan_);
    auto& attempt = *attempt_;
    const auto& plan = *plan_;
    assert(plan.setup);
    attempt.prepared = std::get<core::PreparedJob>(std::move(result));
    if (attempt.failure.empty() && evidence.idle_ready && setup_current(evidence) &&
        at(evidence, plan.setup->verified.start)) {
        return send(Step::check_modes, evidence, machine::ReadModes{});
    }
    if (attempt.failure.empty()) {
        attempt.failure = "controller or setup changed before positioning";
    }
    return {close_run()};
}

RecoveryActions RecoveryWorkflow::spindle_saved(RecoveryTicket ticket, io::WriteResult failure,
                                                const RecoveryEvidence& evidence) {
    if (!pending(JournalStep::spindle_approval, ticket)) {
        return {};
    }
    assert(attempt_ && plan_);
    auto& attempt = *attempt_;
    const auto& plan = *plan_;
    assert(plan.setup);
    const auto& path = plan.setup->verified.path;
    attempt.wait = AtClearance{evidence.now};
    if (!attempt.failure.empty() || failure || !evidence.idle_ready || !setup_current(evidence) ||
        !at(evidence, path.above_target)) {
        return interrupt(failure ? std::move(failure->detail)
                                 : "clearance or controller changed before spindle start");
    }
    const auto& modes = plan.candidate.chosen.record.modes;
    if (!modes.spindle) {
        return interrupt("checkpoint spindle state is missing");
    }
    if (*modes.spindle == core::Spindle::off) {
        return move(Step::approach, RecoveryAxes::z, path.target, evidence);
    }
    if (!modes.spindle_rpm) {
        return interrupt("checkpoint spindle speed is missing");
    }
    return send(Step::spindle, evidence,
                machine::RecoverySpindle{*modes.spindle, *modes.spindle_rpm});
}

RecoveryActions RecoveryWorkflow::send(Step step, const RecoveryEvidence& evidence,
                                       machine::ControllerCommand command,
                                       RecoveryClock::duration move_time) {
    assert(attempt_);
    const machine::LineId line_id{next_line_--};
    attempt_->wait = PendingController{
        step,         line_id,     evidence.epoch, evidence.now + kControllerDeadline + move_time,
        std::nullopt, std::nullopt};
    return {SendRecoveryCommand{line_id, evidence.epoch, command}};
}

RecoveryActions RecoveryWorkflow::move(Step step, RecoveryAxes axes,
                                       const core::Coordinates& target,
                                       const RecoveryEvidence& evidence) {
    assert(configuration_);
    const auto& settings = configuration_->settings;
    const auto feed = step == Step::approach ? settings.approach_feed_mm_per_min
                                             : settings.traverse_feed_mm_per_min;
    const auto& current = evidence.position;
    if (!current.machine || !matches_offset(current)) {
        return interrupt("position or original work offset became unavailable before movement");
    }
    const auto travel = core::distance_mm(*current.machine, target) / feed * kSecondsPerMinute;
    if (travel > std::chrono::duration<double>(kMaximumMove).count()) {
        return interrupt("planned recovery movement exceeds the time limit");
    }
    const auto duration = std::chrono::ceil<RecoveryClock::duration>(
        std::chrono::duration<double>{travel * kMoveTimeMargin});
    return send(step, evidence, machine::RecoveryMove{axes, target, feed}, duration);
}

RecoveryActions RecoveryWorkflow::line(const machine::LineEvent& line,
                                       machine::StatusRequestId next_status,
                                       RecoveryClock::time_point now) {
    auto* waiting = attempt_ ? std::get_if<PendingController>(&attempt_->wait) : nullptr;
    if (waiting == nullptr || waiting->line != line.line || waiting->epoch != line.epoch) {
        return {};
    }
    using machine::LineResult;
    if (line.result == LineResult::acknowledged) {
        if (waiting->proof_after) {
            return {};
        }
        waiting->proof_after = ReadbackFloor{next_status, now};
        return {PollRecovery{}};
    }
    if (line.result == LineResult::queued || line.result == LineResult::transmitted) {
        return {};
    }
    auto reason = std::string{"controller did not acknowledge the recovery command"};
    if (line.controller_error) {
        reason += " (error " + std::to_string(*line.controller_error) + ')';
    }
    return interrupt(std::move(reason));
}

void RecoveryWorkflow::modes(const machine::ModesObservation& observation) {
    auto* waiting = attempt_ ? std::get_if<PendingController>(&attempt_->wait) : nullptr;
    if (waiting != nullptr && waiting->step == Step::check_modes &&
        waiting->line == observation.line && waiting->epoch == observation.epoch &&
        !waiting->proof_after) {
        waiting->modes = observation.modes;
    }
}

RecoveryActions RecoveryWorkflow::verify_context(const PendingController& pending,
                                                 const RecoveryEvidence& evidence) {
    assert(plan_ && attempt_);
    const auto& plan = *plan_;
    assert(plan.setup);
    const auto& saved = plan.candidate.chosen.record.modes;
    const auto& reported = pending.modes;
    if (!reported || !reported->supported || !reported->spindle || !saved.work_system ||
        reported->work_system != saved.work_system) {
        return interrupt(
            "controller did not verify the checkpoint's active work system and modal context");
    }
    if (!at(evidence, plan.setup->verified.start)) {
        return {};
    }
    attempt_->may_have_moved = true;
    return send(Step::context, evidence, machine::RecoveryContext{*saved.work_system});
}

RecoveryActions RecoveryWorkflow::status(const machine::StatusObservation& status,
                                         const RecoveryEvidence& evidence) {
    const auto* waiting = attempt_ ? std::get_if<PendingController>(&attempt_->wait) : nullptr;
    if (waiting == nullptr || !waiting->proof_after || !status.request || !evidence.idle_ready ||
        status.epoch != waiting->epoch || status.epoch != evidence.epoch ||
        status.report.state != ControllerState::idle ||
        status.request->value < waiting->proof_after->request.value ||
        status.observed_at < waiting->proof_after->acknowledged_at ||
        status.observed_at > evidence.now || status.observed_at > waiting->deadline ||
        !setup_current(evidence)) {
        return {};
    }
    assert(plan_ && attempt_ && configuration_);
    const auto& plan = *plan_;
    assert(plan.setup);
    const auto& setup = plan.setup->verified;
    const auto& path = setup.path;
    switch (waiting->step) {
        case Step::check_modes:
            return verify_context(*waiting, evidence);
        case Step::context:
            return at(evidence, setup.start)
                       ? move(Step::raise, RecoveryAxes::z, path.raised, evidence)
                       : RecoveryActions{};
        case Step::raise:
            return at(evidence, path.raised)
                       ? move(Step::traverse, RecoveryAxes::xy, path.above_target, evidence)
                       : RecoveryActions{};
        case Step::traverse:
            return at(evidence, path.above_target) ? at_clearance(evidence) : RecoveryActions{};
        case Step::spindle:
            if (at(evidence, path.above_target)) {
                attempt_->wait = Warmup{evidence.now + configuration_->settings.spindle_warmup};
            }
            return {};
        case Step::approach:
            return at(evidence, path.target)
                       ? send(Step::restore, evidence,
                              machine::RestoreProgramModes{plan.candidate.chosen.record.modes})
                       : RecoveryActions{};
        case Step::restore:
            return status.report.work_offset && at(evidence, path.target) ? handoff(status)
                                                                          : RecoveryActions{};
    }
    return {};
}

RecoveryActions RecoveryWorkflow::at_clearance(const RecoveryEvidence& evidence) {
    assert(attempt_);
    attempt_->wait = AtClearance{evidence.now + kClearanceApprovalAge};
    return completed(std::exchange(attempt_->operation_id, {}));
}

RecoveryActions RecoveryWorkflow::tick(const RecoveryEvidence& evidence) {
    if (!attempt_) {
        return {};
    }
    const auto& wait = attempt_->wait;
    const auto* journal = std::get_if<PendingJournal>(&wait);
    if (journal != nullptr &&
        (journal->step != JournalStep::spindle_approval || !attempt_->failure.empty())) {
        return {};
    }
    if (!evidence.controller_and_power_ready) {
        return interrupt("controller or power became unavailable during recovery");
    }
    if (const auto* warmup = std::get_if<Warmup>(&wait);
        warmup != nullptr && evidence.now >= warmup->ready_at) {
        assert(plan_);
        const auto& plan = *plan_;
        assert(plan.setup);
        const auto& path = plan.setup->verified.path;
        if (evidence.idle_ready && setup_current(evidence) && at(evidence, path.above_target)) {
            return move(Step::approach, RecoveryAxes::z, path.target, evidence);
        }
        return interrupt(
            "recovery did not receive timely authorization or verified controller evidence");
    }
    const auto* step = std::get_if<PendingController>(&wait);
    const auto* clearance = std::get_if<AtClearance>(&wait);
    if ((step != nullptr && evidence.now >= step->deadline) ||
        (clearance != nullptr && evidence.now >= clearance->deadline)) {
        return interrupt(
            "recovery did not receive timely authorization or verified controller evidence");
    }
    return {};
}

RecoveryActions RecoveryWorkflow::handoff(const machine::StatusObservation& status) {
    assert(attempt_ && plan_);
    auto& attempt = *attempt_;
    assert(attempt.prepared);
    const auto& candidate = plan_->candidate;
    const auto& record = candidate.chosen.record;
    const RecoveryTicket ticket{next_ticket_++};
    attempt.wait = Handoff{ticket};
    RecoveryActions actions;
    actions.emplace_back(StartRecoveryJob{ticket, std::move(*attempt.prepared),
                                          attempt.operation_id, record.snapshot.progress.completed,
                                          record.modes, candidate.soft, status});
    attempt.prepared.reset();
    return actions;
}

RecoveryActions RecoveryWorkflow::job_started(RecoveryTicket ticket, bool started) {
    const auto* handoff_wait = attempt_ ? std::get_if<Handoff>(&attempt_->wait) : nullptr;
    if (handoff_wait == nullptr || handoff_wait->ticket != ticket) {
        return {};
    }
    if (!started) {
        return interrupt("controller Idle evidence expired before replay");
    }
    attempt_.reset();
    plan_.reset();
    return {};
}

RecoveryActions RecoveryWorkflow::interrupt(std::string reason) {
    if (!attempt_) {
        return {};
    }
    auto& attempt = *attempt_;
    const auto* journal = std::get_if<PendingJournal>(&attempt.wait);
    if (journal != nullptr && journal->step == JournalStep::close) {
        return {};
    }
    RecoveryActions actions;
    if (attempt.failure.empty()) {
        attempt.failure = std::move(reason);
        if (attempt.may_have_moved) {
            actions.emplace_back(InvalidateRecoveryReference{motion_uncertain(attempt)});
        }
    }
    if (journal == nullptr) {
        actions.emplace_back(close_run());
    }
    return actions;
}

CloseRecovery RecoveryWorkflow::close_run() {
    assert(attempt_ && plan_);
    auto& attempt = *attempt_;
    const auto& plan = *plan_;
    assert(plan.setup);
    const RecoveryTicket ticket{next_ticket_++};
    attempt.wait = PendingJournal{JournalStep::close, ticket};
    attempt.prepared.reset();
    const auto& progress = plan.candidate.chosen.record.snapshot.progress;
    return {ticket,
            {{core::JobState::interrupted, progress, attempt.failure},
             plan.setup->epoch,
             {},
             {},
             false,
             true}};
}

RecoveryActions RecoveryWorkflow::closed(RecoveryTicket ticket, io::WriteResult failure) {
    if (!pending(JournalStep::close, ticket)) {
        return {};
    }
    return finish_failure(std::move(failure));
}

RecoveryActions RecoveryWorkflow::finish_failure(io::WriteResult failure) {
    assert(attempt_);
    auto attempt = std::move(*attempt_);
    attempt_.reset();
    plan_.reset();
    if (failure) {
        if (attempt.failure.empty()) {
            attempt.failure = std::move(failure->detail);
        } else {
            attempt.failure += " (journal: " + failure->detail + ')';
        }
    }
    return {RecoveryResult{std::move(attempt.operation_id), Outcome::failed,
                           std::move(attempt.failure), std::move(attempt.run_id)}};
}

}  // namespace sentinel::service
