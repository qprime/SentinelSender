#include "sentinel/machine/job.hpp"

#include <type_traits>
#include <utility>

namespace sentinel::machine {
namespace {

using core::JobState;

constexpr std::chrono::milliseconds kStatusSpacing{220};
constexpr auto kControlDeadline = std::chrono::seconds{10};
constexpr auto kObservationDeadline = std::chrono::seconds{3};
constexpr auto kMaximumStartAge = kStatusSpacing * 2;
constexpr auto kHeldSubstate = 0U;

bool is_link_loss(SessionState state) {
    return state == SessionState::faulted || state == SessionState::disconnected ||
           state == SessionState::probing;
}

std::optional<core::Coordinates> normalize(const std::optional<ReportedPosition>& raw,
                                           const std::optional<core::Units>& units) {
    if (!raw || !units) {
        return std::nullopt;
    }
    return core::normalize_coordinates({raw->x, raw->y, raw->z, raw->a}, *units);
}

}  // namespace

Job::Job(core::Program program, std::chrono::seconds interval, ActionHandler actions)
    : program_(std::move(program)), interval_(interval), actions_(std::move(actions)) {}

bool Job::start(const JobStart& evidence, Clock::time_point now) {
    if (started_ || evidence.replay_prefix >= program_.lines.size() || !evidence.session_ready ||
        !evidence.operator_requested || evidence.dialect != ControllerDialect::grbl_1_1 ||
        evidence.idle.report.state != ControllerState::idle || evidence.idle.epoch == 0 ||
        evidence.idle.observed_at > now || now - evidence.idle.observed_at > kMaximumStartAge) {
        return false;
    }
    started_ = true;
    queued_ = evidence.replay_prefix;
    if (queued_ != 0) {
        snapshot_.progress = {queued_, queued_, queued_,
                              program_.lines.at(queued_ - 1).source_line};
    }
    setup_verified_ = evidence.setup_verified;
    managed_finish_ = evidence.managed_finish;
    epoch_ = evidence.idle.epoch;
    last_sequence_ = evidence.idle.sequence;
    next_request_ = evidence.first_request.value;
    report_units_ = evidence.report_units;
    modes_ = evidence.modes;
    verified_work_system_ = modes_.work_system;
    position_.offset = normalize(evidence.idle.report.work_offset, report_units_);
    checkpoint_due_ = now + interval_;
    next_poll_ = now;
    advance(now);
    return true;
}

void Job::tick(Clock::time_point now) { advance(now); }

void Job::advance(Clock::time_point now) {
    if (!active()) {
        return;
    }
    const auto state = snapshot_.state;
    if (state == JobState::power_interrupting) {
        if (now >= operation_due_) {
            finish_power(core::PowerHold::unconfirmed);
        } else {
            request_observation(now);
        }
        return;
    }
    const bool confirming_control = state == JobState::hold_requested ||
                                    state == JobState::resuming ||
                                    (state == JobState::stopping && !abort_requested_);
    if (confirming_control && now >= operation_due_) {
        interrupt(JobState::uncertain, "controller did not confirm the requested transition", true);
        return;
    }
    if (request_ && now - requested_at_ >= kObservationDeadline) {
        interrupt(JobState::uncertain, "no correlated controller observation", true);
        return;
    }
    if (snapshot_.state == JobState::running && interval_.count() > 0 && now >= checkpoint_due_ &&
        queued_ > snapshot_.progress.completed) {
        snapshot_.state = JobState::draining;
    }
    if (snapshot_.state == JobState::running &&
        snapshot_.progress.accepted == program_.lines.size()) {
        snapshot_.state = JobState::draining;
    }
    if (wants_observation() && !saving_) {
        request_observation(now);
    }
    offer_line();
}

void Job::request_observation(Clock::time_point now) {
    if (!request_ && now >= next_poll_) {
        request_ = StatusRequestId{next_request_++};
        requested_at_ = now;
        next_poll_ = now + kStatusSpacing;
        observation_for_ = snapshot_.state;
        actions_(ObserveJob{*request_});
    }
}

bool Job::wants_observation() const {
    switch (snapshot_.state) {
        case JobState::draining:
            return !offered_ && queued_ != 0 && snapshot_.progress.accepted == queued_;
        case JobState::hold_requested:
        case JobState::resuming:
        case JobState::stopping:
            return !abort_requested_;
        default:
            return false;
    }
}

void Job::offer_line() {
    if (snapshot_.state != JobState::running || offered_ || backpressure_ || saving_ ||
        queued_ == program_.lines.size()) {
        return;
    }
    offered_ = queued_ + 1;
    const auto& line = program_.lines.at(queued_);
    const auto override = program_.wire_overrides.find(queued_);
    const auto& text = override == program_.wire_overrides.end() ? line.text : override->second;
    actions_(SendJobLine{LineId{*offered_}, text});
}

void Job::on_controller(const SessionEvent& event, Clock::time_point now) {
    if (!active()) {
        return;
    }
    if (snapshot_.state == JobState::power_interrupting) {
        if (now < operation_due_) {
            on_power_event(event);
        }
        advance(now);
        return;
    }
    if (const auto* line = std::get_if<LineEvent>(&event)) {
        on_line(*line);
    } else if (const auto* status = std::get_if<StatusObservation>(&event)) {
        on_status(*status);
    } else if (const auto* change = std::get_if<SessionChange>(&event)) {
        on_link(*change);
    } else if (const auto* notice = std::get_if<SessionNotice>(&event)) {
        on_notice(*notice);
    } else if (const auto* alarm = std::get_if<Alarm>(&event)) {
        interrupt(JobState::interrupted, "controller alarm " + std::to_string(alarm->code), false);
    } else if (std::holds_alternative<Startup>(event)) {
        reset_observed_ = true;
    }
    advance(now);
}

void Job::on_line(const LineEvent& event) {
    if (event.epoch != epoch_ || abort_requested_ || event.line.value == 0 ||
        event.line.value > program_.lines.size()) {
        return;
    }
    const auto line = event.line.value;
    switch (event.result) {
        case LineResult::queued:
            if (offered_ && *offered_ == line) {
                queued_ = *offered_;
                offered_.reset();
            }
            break;
        case LineResult::transmitted:
            if (line == snapshot_.progress.transmitted + 1 && line <= queued_) {
                ++snapshot_.progress.transmitted;
            }
            break;
        case LineResult::acknowledged:
            accept_line(event.line);
            break;
        case LineResult::backpressure:
            if (offered_ == line) {
                offered_.reset();
                backpressure_ = true;
            }
            break;
        case LineResult::unavailable:
            if (offered_ == line) {
                offered_.reset();
                if (snapshot_.state == JobState::running || snapshot_.state == JobState::draining) {
                    interrupt(JobState::uncertain, "controller stopped accepting lines", true);
                }
            }
            break;
        case LineResult::invalid:
            interrupt(JobState::failed,
                      "invalid encoding at source line " + source_line(event.line), true);
            break;
        case LineResult::start_evidence_changed:
            interrupt(JobState::failed, "controller evidence changed before first program write",
                      false);
            break;
        case LineResult::rejected:
            interrupt(JobState::failed,
                      "controller rejected source line " + source_line(event.line), true);
            break;
        case LineResult::uncertain:
            interrupt(JobState::uncertain,
                      "execution uncertain at source line " + source_line(event.line), true);
            break;
        case LineResult::cancelled:
            if (snapshot_.state == JobState::running || snapshot_.state == JobState::draining) {
                interrupt(JobState::uncertain, "controller cancelled queued input", false);
            }
            break;
        case LineResult::late_acknowledged:
        case LineResult::late_rejected:
            break;
    }
}

std::string Job::source_line(LineId line_id) const {
    return std::to_string(program_.lines.at(line_id.value - 1).source_line);
}

void Job::accept_line(LineId line_id) {
    if (line_id.value != snapshot_.progress.accepted + 1 || line_id.value > queued_ ||
        line_id.value > snapshot_.progress.transmitted) {
        interrupt(JobState::uncertain, "line progress is out of order", true);
        return;
    }
    const auto prior_work_system = modes_.work_system;
    core::apply_program_modes(modes_, program_.lines.at(snapshot_.progress.accepted).text);
    if (prior_work_system != modes_.work_system || !modes_.supported) {
        setup_verified_ = false;
        position_.offset.reset();
    }
    ++snapshot_.progress.accepted;
    backpressure_ = false;
}

void Job::on_status(const StatusObservation& event) {
    if (event.epoch != epoch_ || event.sequence <= last_sequence_) {
        return;
    }
    last_sequence_ = event.sequence;
    if (event.report.state == ControllerState::alarm ||
        event.report.state == ControllerState::door) {
        interrupt(JobState::interrupted, "controller reports an interrupted machine", false);
        return;
    }
    if (!request_ || !event.request || request_->value != event.request->value ||
        event.observed_at < requested_at_) {
        return;
    }
    request_.reset();
    if (observation_for_ != snapshot_.state) {
        return;
    }
    if (event.report.work_offset) {
        position_.offset = normalize(event.report.work_offset, report_units_);
    }
    if (snapshot_.state == JobState::draining && event.report.state == ControllerState::idle) {
        record_boundary(event);
    } else if (snapshot_.state == JobState::hold_requested ||
               snapshot_.state == JobState::stopping) {
        record_hold(event);
    } else if (snapshot_.state == JobState::resuming &&
               (event.report.state == ControllerState::run ||
                event.report.state == ControllerState::idle)) {
        snapshot_.state = JobState::running;
        backpressure_ = false;
        save(record(JobState::running, false, false));
    }
}

void Job::record_boundary(const StatusObservation& event) {
    position_.machine = normalize(event.report.machine_position, report_units_);
    position_.work = normalize(event.report.work_position, report_units_);
    const auto verified = setup_verified_ && verified_work_system_ &&
                          modes_.work_system == verified_work_system_ &&
                          event.position == PositionEvidence::reported && modes_.supported;
    position_ = core::resolve_frames(position_, verified);
    snapshot_.progress.completed = snapshot_.progress.accepted;
    snapshot_.progress.source_line =
        program_.lines.at(snapshot_.progress.completed - 1).source_line;
    const auto recoverable = position_.verified && core::is_recovery_modal(modes_);
    if (snapshot_.progress.completed == program_.lines.size()) {
        if (managed_finish_) {
            snapshot_.state = JobState::finishing;
            actions_(ProgramDrained{event});
        } else {
            finish(JobState::completed, {});
        }
        return;
    }
    auto checkpoint = record(JobState::draining, false, recoverable);
    if (!recoverable) {
        checkpoint.snapshot.reason = position_.verified ? "unsupported or incomplete recovery modes"
                                                        : "work frame could not be verified";
    }
    save(std::move(checkpoint));
}

void Job::record_hold(const StatusObservation& event) {
    const auto held =
        event.report.state == ControllerState::hold && event.report.substate == kHeldSubstate;
    const auto idle = event.report.state == ControllerState::idle && !offered_ &&
                      snapshot_.progress.accepted == queued_;
    if (snapshot_.state == JobState::stopping && idle) {
        if (queued_ > 0) {
            snapshot_.progress.completed = queued_;
            snapshot_.progress.source_line = program_.lines.at(queued_ - 1).source_line;
        }
        finish(JobState::stopped, "controller idle after stop request");
    } else if (snapshot_.state == JobState::stopping && held) {
        finish(JobState::uncertain, "hold confirmed; queued motion cancellation unconfirmed");
    } else if (snapshot_.state == JobState::hold_requested && held) {
        snapshot_.state = JobState::held;
        position_ = {.machine = std::nullopt,
                     .work = std::nullopt,
                     .offset = position_.offset,
                     .verified = false};
        auto held_record = record(JobState::held, false, false);
        held_record.snapshot.reason = "operator hold; buffered motion may be incomplete";
        save(std::move(held_record));
    }
}

void Job::on_link(const SessionChange& event) {
    if (abort_requested_ && event.epoch == epoch_ && reset_observed_) {
        finish(JobState::aborted, "controller restart observed");
    } else if (event.epoch != epoch_ || is_link_loss(event.state)) {
        interrupt(JobState::uncertain, "controller connection invalidated", false);
    } else if (event.state == SessionState::suspended &&
               event.reason == SessionReason::controller_alarm) {
        interrupt(JobState::interrupted, "controller alarm", false);
    }
}

void Job::on_notice(const SessionNotice& event) {
    if (event.epoch != epoch_ || !request_ || !event.request ||
        request_->value != event.request->value) {
        return;
    }
    request_.reset();
    if (event.reason == SessionReason::status_timeout) {
        interrupt(JobState::uncertain, "controller observation timed out", true);
    }
}

void Job::complete_managed_finish(core::PositionFrames position) {
    if (snapshot_.state == JobState::finishing) {
        position_ = position;
        modes_.spindle = core::Spindle::off;
        finish(JobState::completed, {});
    }
}

void Job::fail_managed_finish(std::string reason) {
    if (snapshot_.state == JobState::finishing) {
        interrupt(JobState::uncertain, std::move(reason), true);
    }
}

void Job::hold(Clock::time_point now) {
    if (started_ &&
        (snapshot_.state == JobState::running || snapshot_.state == JobState::draining ||
         snapshot_.state == JobState::finishing)) {
        snapshot_.state = JobState::hold_requested;
        operation_due_ = now + kControlDeadline;
        actions_(RealtimeCommand::hold);
        advance(now);
    }
}

void Job::resume(Clock::time_point now) {
    if (snapshot_.state == JobState::held && !saving_) {
        snapshot_.state = JobState::resuming;
        operation_due_ = now + kControlDeadline;
        actions_(RealtimeCommand::resume);
        advance(now);
    }
}

void Job::stop(Clock::time_point now) {
    if (active() && snapshot_.state != JobState::power_interrupting) {
        snapshot_.state = JobState::stopping;
        operation_due_ = now + kControlDeadline;
        actions_(RealtimeCommand::hold);
        advance(now);
    }
}

void Job::abort() {
    if (active() && snapshot_.state != JobState::power_interrupting) {
        snapshot_.state = JobState::stopping;
        abort_requested_ = true;
        request_.reset();
        actions_(RealtimeCommand::reset);
    }
}

void Job::interrupt(JobState state, std::string reason, bool request_hold) {
    setup_verified_ = false;
    position_ = {};
    if (request_hold && !abort_requested_) {
        actions_(RealtimeCommand::hold);
    }
    finish(state, std::move(reason));
}

void Job::finish(JobState state, std::string reason) {
    if (snapshot_.power_hold && !power_checkpoint_error_.empty()) {
        reason += ". Previous checkpoint publication failed: " + power_checkpoint_error_;
    }
    snapshot_.reason = std::move(reason);
    snapshot_.state = JobState::finalizing;
    if (state != JobState::completed) {
        position_ = {};
    }
    save(record(state, true, false));
}

core::JobRecord Job::record(JobState state, bool terminal, bool eligible) const {
    auto current = snapshot_;
    current.state = state;
    return {current, epoch_, position_, modes_, eligible, terminal};
}

void Job::save(core::JobRecord record) {
    if (saving_) {
        deferred_ = std::move(record);
        return;
    }
    saving_ = record;
    actions_(std::move(record));
}

void Job::on_saved(const std::optional<core::Failure>& failure, Clock::time_point now) {
    if (!saving_) {
        return;
    }
    const auto saved = std::exchange(saving_, std::nullopt);
    if (failure) {
        if (saved && !saved->terminal &&
            (snapshot_.state == JobState::power_interrupting || snapshot_.power_hold)) {
            checkpoint_failed_during_power(*failure, now);
            return;
        }
        if (active()) {
            actions_(RealtimeCommand::hold);
        }
        deferred_.reset();
        snapshot_.state = JobState::failed;
        if (snapshot_.power_hold) {
            snapshot_.reason += ". Journal publication failed: " + failure->detail;
        } else {
            snapshot_.reason = "journal publication failed: " + failure->detail;
        }
        return;
    }
    if (saved && saved->terminal) {
        snapshot_ = saved->snapshot;
    } else if (deferred_) {
        auto next = std::exchange(deferred_, std::nullopt);
        if (next) {
            save(std::move(*next));
        }
    } else if (snapshot_.state == JobState::draining) {
        snapshot_.state = JobState::running;
        checkpoint_due_ = now + interval_;
    }
    advance(now);
}

void Job::checkpoint_failed_during_power(const core::Failure& failure, Clock::time_point now) {
    power_checkpoint_error_ = failure.detail;
    if (snapshot_.power_hold) {
        const auto outcome = snapshot_.power_hold.value_or(core::PowerHold::unconfirmed);
        deferred_.reset();
        finish_power(outcome);
    } else {
        advance(now);
    }
}

bool Job::active() const {
    if (!started_) {
        return false;
    }
    switch (snapshot_.state) {
        case JobState::running:
        case JobState::draining:
        case JobState::hold_requested:
        case JobState::held:
        case JobState::resuming:
        case JobState::stopping:
        case JobState::power_interrupting:
        case JobState::finishing:
            return true;
        default:
            return false;
    }
}

const core::JobSnapshot& Job::snapshot() const { return snapshot_; }

}  // namespace sentinel::machine
