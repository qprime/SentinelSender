#include "sentinel/machine/job.hpp"

namespace sentinel::machine {
namespace {

using core::JobState;
using core::PowerHold;

constexpr auto kPowerHoldDeadline = std::chrono::milliseconds{1500};
constexpr unsigned kHeld = 0;

std::string_view description(PowerHold outcome) {
    switch (outcome) {
        case PowerHold::confirmed:
            return "GRBL confirmed hold";
        case PowerHold::idle_reported:
            return "GRBL reported Idle";
        case PowerHold::controller_unavailable:
            return "controller unavailable for hold confirmation";
        case PowerHold::unconfirmed:
            return "controller hold was not confirmed";
    }
    return "controller hold was not confirmed";
}

bool cannot_confirm(const SessionChange& change, std::uint64_t epoch) {
    return change.epoch != epoch || change.state == SessionState::disconnected ||
           change.state == SessionState::faulted || change.state == SessionState::probing ||
           (change.state == SessionState::suspended &&
            change.reason == SessionReason::controller_alarm);
}

}  // namespace

void Job::interrupt_power(Clock::time_point now) {
    if (!active() || snapshot_.state == JobState::power_interrupting) {
        return;
    }
    snapshot_.state = JobState::power_interrupting;
    setup_verified_ = false;
    position_ = {};
    request_.reset();
    operation_due_ = now + kPowerHoldDeadline;
    next_poll_ = now;
    actions_(RealtimeCommand::hold);
    advance(now);
}

void Job::on_power_event(const SessionEvent& event) {
    if (const auto* status = std::get_if<StatusObservation>(&event)) {
        power_status(*status);
    } else if (const auto* change = std::get_if<SessionChange>(&event)) {
        if (cannot_confirm(*change, epoch_)) {
            finish_power(PowerHold::controller_unavailable);
        }
    } else if (const auto* notice = std::get_if<SessionNotice>(&event)) {
        if (notice->epoch == epoch_ && request_ && notice->request &&
            notice->request->value == request_->value) {
            request_.reset();
        }
    } else if (std::holds_alternative<Alarm>(event)) {
        finish_power(PowerHold::controller_unavailable);
    }
}

void Job::power_status(const StatusObservation& event) {
    if (event.epoch != epoch_ || event.sequence <= last_sequence_ || !request_ || !event.request ||
        event.request->value != request_->value || event.observed_at < requested_at_) {
        return;
    }
    last_sequence_ = event.sequence;
    request_.reset();
    if (event.report.state == ControllerState::hold && event.report.substate == kHeld) {
        finish_power(PowerHold::confirmed);
    } else if (event.report.state == ControllerState::idle) {
        finish_power(PowerHold::idle_reported);
    }
}

void Job::finish_power(core::PowerHold outcome) {
    snapshot_.power_hold = outcome;
    finish(JobState::interrupted, "UPS power interruption. " + std::string(description(outcome)));
}

}  // namespace sentinel::machine
