#include <limits>
#include <type_traits>
#include <utility>

#include "machine_service.hpp"

namespace sentinel::service {
namespace {

using core::JobState;
using machine::ControllerState;

constexpr auto kStartDeadline = std::chrono::seconds{12};
constexpr auto kJobRequestBlock = std::uint64_t{1} << 32;
constexpr machine::LineId kModesLine{std::numeric_limits<std::uint64_t>::max()};

bool accepts_job_control(Command command, JobState state) {
    switch (command) {
        case Command::hold:
            return state == JobState::running || state == JobState::draining;
        case Command::resume:
            return state == JobState::held;
        case Command::stop:
        case Command::abort:
            return !terminal(state) && state != JobState::finalizing &&
                   state != JobState::power_interrupting;
        default:
            return false;
    }
}

bool control_succeeded(Command command, JobState state) {
    switch (command) {
        case Command::hold:
            return state == JobState::held;
        case Command::resume:
            return state == JobState::running || state == JobState::draining ||
                   state == JobState::completed;
        case Command::stop:
            return state == JobState::stopped;
        case Command::abort:
            return state == JobState::aborted;
        default:
            return false;
    }
}

}  // namespace

Json MachineService::run(const Request& request, ClientId client) {
    if (!status_ || status_->report.state != ControllerState::idle ||
        link_ != machine::SessionState::ready) {
        return response("rejected", "run requires a ready Idle controller");
    }
    ++setup_revision_;
    auto result = accept(request, client);
    const auto requested_operation = result.at("operation_id").get<std::string>();
    begin_controller(Command::run, requested_operation);
    if (controller_operation_) {
        controller_operation_->phase = Phase::staging;
        controller_operation_->deadline = Clock::time_point::max();
    }
    staging_epoch_ = epoch_;
    stage_failure_.clear();
    const auto path = request.arguments.at("file").get<std::string>();
    if (!writer_.try_prepare(requested_operation, path, machine::SessionOptions::kDefaultLineBytes,
                             [this](core::Result<core::PreparedJob> prepared) {
                                 on_prepared(std::move(prepared));
                             })) {
        complete_controller(Outcome::unavailable, "job journal is busy");
    }
    return requests_.at(request.id).result;
}

Json MachineService::stop_before_run(const Request& request, ClientId client) {
    const auto result = accept(request, client);
    const auto operation_id = result.at("operation_id").get<std::string>();
    fail_prepared("operator cancelled the job before program transmission");
    finish(operation_id, Outcome::completed, "program transmission prevented");
    return requests_.at(request.id).result;
}

void MachineService::on_prepared(core::Result<core::PreparedJob> result) {
    if (const auto* failure = std::get_if<core::Failure>(&result)) {
        complete_controller(Outcome::failed, failure->detail);
        return;
    }
    prepared_ = std::get<core::PreparedJob>(std::move(result));
    if (!controller_operation_ || !stage_failure_.empty() || shutting_down_ ||
        !power_allows_motion() || staging_epoch_ != epoch_ ||
        link_ != machine::SessionState::ready) {
        fail_prepared(stage_failure_.empty() ? "controller session changed during preparation"
                                             : stage_failure_);
        return;
    }
    modes_.reset();
    controller_operation_->phase = Phase::reply;
    controller_operation_->deadline = Clock::now() + kStartDeadline;
    session_.submit_command(kModesLine, machine::ReadModes{});
}

void MachineService::fail_prepared(std::string reason) {
    if (!controller_operation_ || controller_operation_->phase == Phase::closing_stage) {
        return;
    }
    stage_failure_ = std::move(reason);
    if (prepared_) {
        cancel_pending_stage();
    }
}

void MachineService::cancel_pending_stage() {
    if (!controller_operation_) {
        return;
    }
    controller_operation_->phase = Phase::closing_stage;
    controller_operation_->deadline = Clock::time_point::max();
    prepared_.reset();
    const core::JobRecord record{
        {JobState::failed, {}, stage_failure_}, staging_epoch_, {}, {}, false, true};
    const auto accepted = writer_.try_append(record, [this](const io::WriteResult& failure) {
        if (failure) {
            needs_reset_ = true;
            complete_controller(Outcome::failed,
                                stage_failure_ + "; journal update failed: " + failure->detail);
        } else {
            complete_controller(Outcome::failed, stage_failure_);
        }
    });
    if (!accepted) {
        complete_controller(Outcome::failed, stage_failure_ + "; journal update unavailable");
    }
}

void MachineService::start_program(const machine::StatusObservation& status) {
    if (!prepared_ || !controller_operation_ || !stage_failure_.empty() || shutting_down_ ||
        !power_allows_motion() || staging_epoch_ != epoch_ ||
        link_ != machine::SessionState::ready) {
        fail_prepared("controller or service became unavailable before transmission");
        return;
    }
    const auto now = Clock::now();
    const auto modes = modes_.value_or(core::ModalState{});
    const machine::JobStart evidence{status,
                                     capabilities_.dialect,
                                     report_units_,
                                     modes,
                                     machine::StatusRequestId{next_job_request_},
                                     true,
                                     true,
                                     homed_ && zero_verified_};
    next_job_request_ += kJobRequestBlock;
    total_lines_ = prepared_->program.lines.size();
    run_operation_ = controller_operation_->operation_id;
    auto program = std::move(prepared_->program);
    job_.emplace(std::move(program), settings_.checkpoint_interval,
                 [this](machine::JobAction action) { on_job_action(std::move(action)); });
    session_.release_idle_gate();
    if (!job_->start(evidence, now)) {
        job_.reset();
        run_operation_.clear();
        fail_prepared("controller Idle evidence expired before transmission");
        return;
    }
    prepared_.reset();
    controller_operation_.reset();
}

void MachineService::on_job_action(machine::JobAction action) {
    std::visit(
        [this](auto& value) {
            using Action = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::is_same_v<Action, machine::SendJobLine>) {
                session_.submit_line(value.line, std::move(value.text));
            } else if constexpr (std::is_same_v<Action, machine::ObserveJob>) {
                session_.request_status(value.request);
            } else if constexpr (std::is_same_v<Action, machine::RealtimeCommand>) {
                session_.send_realtime(value);
            } else {
                job_saving_ = true;
                const auto queued =
                    writer_.try_append(std::move(value), [this](const io::WriteResult& failure) {
                        job_saving_ = false;
                        if (job_) {
                            job_->on_saved(failure, Clock::now());
                            update_job();
                        }
                    });
                if (!queued && job_) {
                    job_saving_ = false;
                    job_->on_saved(core::Failure{"job journal is busy", {}}, Clock::now());
                }
            }
        },
        action);
}

void MachineService::update_job() {
    if (!job_) {
        return;
    }
    const auto current = job_->snapshot();
    const bool done = terminal(current.state);
    if (current.state == JobState::finalizing || done) {
        session_.retire_program();
    }
    if (!control_operation_.empty() && !job_saving_) {
        if (control_succeeded(job_control_, current.state)) {
            finish(control_operation_, Outcome::completed);
            control_operation_.clear();
        } else if (done) {
            const auto outcome =
                current.state == JobState::completed ? Outcome::failed : job_outcome(current.state);
            finish(
                control_operation_, outcome,
                current.reason.empty() ? "job reached a different terminal state" : current.reason);
            control_operation_.clear();
        }
    }
    if (!done) {
        return;
    }
    needs_reset_ = current.state == JobState::uncertain || current.state == JobState::interrupted ||
                   current.state == JobState::failed;
    if (needs_reset_ || current.state == JobState::aborted) {
        homed_ = false;
    }
    zero_verified_ = false;
    zero_axes_ = 0;
    recovery_offset_.reset();
    const auto& result_operation =
        job_result_operation_.empty() ? run_operation_ : job_result_operation_;
    finish(result_operation, job_outcome(current.state), current.reason);
    job_.reset();
    job_soft_resume_.reset();
    run_operation_.clear();
    job_result_operation_.clear();
}

Json MachineService::job_control(const Request& request, ClientId client) {
    if (!job_ || !accepts_job_control(request.spec->command, job_->snapshot().state)) {
        return response("rejected", "job state does not permit this control");
    }
    const auto command = request.spec->command;
    if (command == Command::resume && (!power_allows_motion() || job_saving_ ||
                                       link_ != machine::SessionState::ready || !fresh_status())) {
        return response("rejected", "resume requires a fresh hold and a saved journal record");
    }
    if (!control_operation_.empty()) {
        if (command != Command::abort && command != Command::stop) {
            return response("rejected", "another job control is pending");
        }
        finish(control_operation_, Outcome::interrupted, "superseded by a termination request");
    }
    auto result = accept(request, client);
    control_operation_ = result.at("operation_id").get<std::string>();
    job_control_ = command;
    const auto now = Clock::now();
    switch (command) {
        case Command::hold:
            job_->hold(now);
            break;
        case Command::resume:
            job_->resume(now);
            break;
        case Command::stop:
            job_->stop(now);
            break;
        case Command::abort:
            job_->abort();
            break;
        default:
            break;
    }
    return result;
}

}  // namespace sentinel::service
