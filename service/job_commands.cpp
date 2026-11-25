#include <algorithm>
#include <limits>
#include <type_traits>
#include <utility>

#include <boost/asio/post.hpp>

#include "machine_service.hpp"

namespace sentinel::service {
namespace {

using core::JobState;
using machine::ControllerState;

constexpr auto kStartDeadline = std::chrono::seconds{12};
constexpr auto kStartProofAge = std::chrono::milliseconds{400};
constexpr double kMetricReportUncertaintyMm = 0.0005;
constexpr double kInchReportUncertaintyMm = 0.0127;
constexpr double kSettingUncertainty = 0.0005;
constexpr auto kJobRequestBlock = std::uint64_t{1} << 32;
constexpr auto kRunReadbackBase = std::numeric_limits<std::uint64_t>::max();

bool accepts_job_control(Command command, JobState state) {
    switch (command) {
        case Command::hold:
            return state == JobState::running || state == JobState::draining ||
                   state == JobState::finishing;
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

std::optional<core::Coordinates> normalize_position(
    const std::optional<machine::ReportedPosition>& position, core::Units units) {
    if (!position) {
        return std::nullopt;
    }
    return core::normalize_coordinates({position->x, position->y, position->z, position->a}, units);
}

bool same_xyz(const core::Coordinates& left, const core::Coordinates& right) {
    return left.x_mm == right.x_mm && left.y_mm == right.y_mm && left.z_mm == right.z_mm;
}

bool travel_modes_known(const core::ModalState& modes) {
    return modes.supported && modes.units && modes.distance && modes.motion && modes.plane &&
           modes.work_system && modes.feed_per_minute;
}

}  // namespace

Json MachineService::run(const Request& request, ClientId client) {
    if (!status_ || status_->report.state != ControllerState::idle ||
        link_ != machine::SessionState::ready) {
        return response("rejected", "run requires a ready Idle controller");
    }
    if (!profile_.envelope_verified || !profile_.envelope) {
        return response("rejected", "run requires a verified machine envelope");
    }
    if (!homed_ || !report_units_) {
        return response("rejected", "run requires a homed machine and verified report units");
    }
    if (std::ranges::any_of(steps_per_mm_, [](const auto& steps) {
            return !steps || *steps <= kSettingUncertainty;
        })) {
        return response("rejected", "run requires verified XYZ steps per millimeter");
    }
    const auto kind = request.arguments.value("managed", std::string{});
    if (!kind.empty() && !zero_verified_) {
        return response("rejected", "managed run requires verified work X, Y, and Z zero");
    }
    clear_managed_run();
    if (!kind.empty()) {
        auto settings = profile_.managed_run;
        settings.retract_z_mm = request.arguments.value("retract_z_mm", settings.retract_z_mm);
        managed_options_ = core::ManagedRunOptions{
            kind == "marker" ? core::ManagedRunKind::marker : core::ManagedRunKind::carve,
            {request.arguments.at("entry_x_mm").get<double>(),
             request.arguments.at("entry_y_mm").get<double>(), 0, std::nullopt},
            settings};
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
    preflight_start_.reset();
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
    if (pending_entry_abort_) {
        return response("unavailable", "controller reset is already pending");
    }
    const auto result = accept(request, client);
    const auto operation_id = result.at("operation_id").get<std::string>();
    const bool entry_started = managed_entry_position_ || managed_motion_;
    const auto command = request.spec->command;
    fail_prepared("operator cancelled the job before program transmission");
    if (entry_started && command == Command::abort) {
        constexpr auto kResetDeadline = std::chrono::seconds{4};
        pending_entry_abort_ =
            PendingEntryAbort{operation_id, epoch_, Clock::now() + kResetDeadline};
        needs_reset_ = true;
        invalidate_reference();
        session_.send_realtime(machine::RealtimeCommand::reset);
    } else {
        finish(operation_id, entry_started ? Outcome::uncertain : Outcome::completed,
               entry_started ? "managed entry interrupted; verify controller state"
                             : "program transmission prevented");
    }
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
    read_run_modes(*controller_operation_);
}

void MachineService::read_run_modes(ControllerOperation& operation) {
    modes_.reset();
    tool_length_mm_.reset();
    operation.phase = Phase::reply;
    operation.deadline = Clock::now() + kStartDeadline;
    run_readback_line_ = machine::LineId{kRunReadbackBase - next_status_++};
    session_.submit_command(run_readback_line_, machine::ReadModes{});
}

void MachineService::read_run_tool_length(ControllerOperation& operation) {
    operation.phase = Phase::run_tool_length;
    operation.deadline = Clock::now() + kStartDeadline;
    run_readback_line_ = machine::LineId{kRunReadbackBase - next_status_++};
    session_.submit_command(run_readback_line_, machine::ReadToolLength{});
}

void MachineService::observe_run_start(ControllerOperation& operation,
                                       const machine::StatusObservation& status) {
    const auto phase = operation.phase;
    if (phase == Phase::staging || phase == Phase::closing_stage || phase == Phase::managed_entry ||
        ((phase == Phase::reply || phase == Phase::run_tool_length) && !preflight_start_)) {
        return;
    }
    if (status.epoch != staging_epoch_ || !homed_ || !report_units_ ||
        status.report.state != ControllerState::idle) {
        fail_prepared("homed Idle evidence changed before program transmission");
        return;
    }
    const auto units = *report_units_;
    const auto position = normalize_position(status.report.machine_position, units);
    const auto work = normalize_position(status.report.work_position, units);
    const auto offset = normalize_position(status.report.work_offset, units);
    if (preflight_start_) {
        const auto& start = *preflight_start_;
        const auto current = core::resolve_frames({position, work, start.work_offset, false}, true);
        if (!current.machine || !current.verified || !same_xyz(*current.machine, start.machine) ||
            (offset && !same_xyz(*offset, start.work_offset))) {
            fail_prepared("starting position or work offset changed before program transmission");
            return;
        }
    }
    if (phase == Phase::observation && status.request &&
        status.request->value >= operation.proof_after) {
        confirm_run_start(operation, status, {position, work, offset, false});
    }
}

void MachineService::confirm_run_start(ControllerOperation& operation,
                                       const machine::StatusObservation& status,
                                       core::PositionFrames observed) {
    if (!modes_ || !travel_modes_known(*modes_)) {
        fail_prepared("run requires verified controller modal state");
        return;
    }
    if (!tool_length_mm_) {
        fail_prepared("run requires verified tool-length offset evidence");
        return;
    }
    if (preflight_start_ && (*modes_ != preflight_start_->modes ||
                             *tool_length_mm_ != preflight_start_->tool_length_mm)) {
        fail_prepared("controller modal or tool-length state changed before program transmission");
        return;
    }
    if (!observed.machine && !observed.work) {
        fail_prepared("run requires fresh controller position evidence");
        return;
    }
    // GRBL publishes WCO periodically, even for requested Idle reports.
    const auto current = core::resolve_frames(observed, true);
    if (!current.verified || !current.machine || !current.offset) {
        return;
    }
    if (managed_options_ &&
        (!zero_verified_ || !same_xyz(*current.offset, verified_work_offset_))) {
        fail_prepared("managed run work offset differs from the verified work zero");
        return;
    }
    if (preflight_start_) {
        if (managed_run_ && !managed_entry_position_) {
            begin_managed_entry(status);
        } else {
            start_program(status);
        }
        return;
    }
    if (!prepared_ || !profile_.envelope || !report_units_) {
        fail_prepared("run lost its staged program or installed machine evidence");
        return;
    }
    const double report_error =
        *report_units_ == core::Units::mm ? kMetricReportUncertaintyMm : kInchReportUncertaintyMm;
    const auto precision = travel_precision(status);
    check_run_travel(operation, *prepared_, *profile_.envelope,
                     {*current.machine, *current.offset, *modes_, precision.position_uncertainty_mm,
                      report_error, precision.steps_per_mm, precision.step_setting_uncertainty,
                      *tool_length_mm_, arc_tolerance_mm_.value_or(0), kSettingUncertainty});
}

core::TravelPrecision MachineService::travel_precision(
    const machine::StatusObservation& status) const {
    const double report_error =
        report_units_ == core::Units::mm ? kMetricReportUncertaintyMm : kInchReportUncertaintyMm;
    const double position_error = status.report.machine_position ? report_error : 2 * report_error;
    return {{steps_per_mm_.at(0).value_or(0), steps_per_mm_.at(1).value_or(0),
             steps_per_mm_.at(2).value_or(0)},
            kSettingUncertainty,
            position_error};
}

void MachineService::check_run_travel(ControllerOperation& operation, core::PreparedJob& prepared,
                                      const core::Envelope& envelope, core::PreflightStart start) {
    preflight_start_ = start;
    preflight_stop_ = std::stop_source{};
    operation.phase = Phase::checking_travel;
    operation.deadline = Clock::time_point::max();
    boost::asio::post(
        preflight_worker_,
        [this, executor = timer_.get_executor(), operation_id = operation.operation_id, start,
         envelope, stop = preflight_stop_.get_token(), options = managed_options_,
         entered = managed_entry_position_.has_value(),
         program = std::move(prepared.program)]() mutable {
            core::Result<std::optional<core::ManagedRunEvidence>> result;
            if (options && entered) {
                const auto checked = core::preflight_program(
                    program, start, envelope, options->kind == core::ManagedRunKind::marker, stop);
                if (const auto* failure = std::get_if<core::Failure>(&checked)) {
                    result = *failure;
                }
            } else if (options) {
                auto planned = core::plan_managed_run(program, start, envelope, *options, stop);
                if (const auto* failure = std::get_if<core::Failure>(&planned)) {
                    result = *failure;
                } else {
                    result = std::get<core::ManagedRunEvidence>(std::move(planned));
                }
            } else if (const auto failure =
                           core::check_program_travel(program, start, envelope, stop)) {
                result = *failure;
            }
            if (!stop.stop_requested()) {
                boost::asio::post(executor, [this, operation_id, program = std::move(program),
                                             result = std::move(result)]() mutable {
                    on_travel_checked(operation_id, std::move(program), std::move(result));
                });
            }
        });
}

void MachineService::on_travel_checked(
    std::string_view operation_id, core::Program program,
    core::Result<std::optional<core::ManagedRunEvidence>> result) {
    if (!prepared_ || !controller_operation_ ||
        controller_operation_->operation_id != operation_id ||
        controller_operation_->phase != Phase::checking_travel) {
        return;
    }
    if (const auto* failure = std::get_if<core::Failure>(&result)) {
        fail_prepared(failure->detail);
        return;
    }
    prepared_->program = std::move(program);
    if (!managed_entry_position_) {
        managed_run_ = std::get<std::optional<core::ManagedRunEvidence>>(std::move(result));
    }
    if (managed_run_ && !managed_entry_position_) {
        publish_managed_plan();
    } else {
        read_run_modes(*controller_operation_);
    }
}

void MachineService::fail_prepared(std::string reason) {
    if (!controller_operation_ || controller_operation_->phase == Phase::closing_stage) {
        return;
    }
    preflight_stop_.request_stop();
    if (managed_motion_) {
        cancel_managed_motion();
        needs_reset_ = true;
        invalidate_reference();
        session_.send_realtime(machine::RealtimeCommand::jog_cancel);
        session_.send_realtime(machine::RealtimeCommand::hold);
    }
    preflight_start_.reset();
    stage_failure_ = std::move(reason);
    if (prepared_ && controller_operation_->phase != Phase::saving_managed_plan) {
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
        {JobState::failed, {}, stage_failure_}, staging_epoch_, {}, {}, false, true, managed_run_};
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
    if (!prepared_ || !controller_operation_ || !preflight_start_ || !stage_failure_.empty() ||
        shutting_down_ || !power_allows_motion() || staging_epoch_ != epoch_ ||
        link_ != machine::SessionState::ready) {
        fail_prepared("controller or service became unavailable before transmission");
        return;
    }
    const auto now = Clock::now();
    const auto& modes = preflight_start_->modes;
    const machine::JobStart evidence{status,
                                     capabilities_.dialect,
                                     report_units_,
                                     modes,
                                     machine::StatusRequestId{next_job_request_},
                                     true,
                                     true,
                                     homed_ && zero_verified_,
                                     0,
                                     managed_run_.has_value()};
    next_job_request_ += kJobRequestBlock;
    total_lines_ = prepared_->program.lines.size();
    run_operation_ = controller_operation_->operation_id;
    auto program = std::move(prepared_->program);
    job_.emplace(std::move(program), settings_.checkpoint_interval,
                 [this](machine::JobAction action) { on_job_action(std::move(action)); });
    start_evidence_rejected_ = false;
    first_program_write_ = machine::ProgramStartProof{status.epoch, status.sequence,
                                                      status.observed_at + kStartProofAge};
    if (!job_->start(evidence, now)) {
        first_program_write_.reset();
        job_.reset();
        run_operation_.clear();
        fail_prepared("controller Idle evidence expired before transmission");
        return;
    }
    preflight_start_.reset();
    prepared_.reset();
    controller_operation_.reset();
}

void MachineService::on_job_action(machine::JobAction action) {
    std::visit(
        [this](auto& value) {
            using Action = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::is_same_v<Action, machine::SendJobLine>) {
                if (const auto proof = std::exchange(first_program_write_, std::nullopt)) {
                    session_.submit_first_line(value.line, std::move(value.text), *proof);
                } else {
                    session_.submit_line(value.line, std::move(value.text));
                }
            } else if constexpr (std::is_same_v<Action, machine::ObserveJob>) {
                session_.request_status(value.request);
            } else if constexpr (std::is_same_v<Action, machine::RealtimeCommand>) {
                session_.send_realtime(value);
            } else if constexpr (std::is_same_v<Action, machine::ProgramDrained>) {
                begin_managed_finish(value.idle);
            } else {
                save_job_record(std::move(value));
            }
        },
        action);
}

void MachineService::save_job_record(core::JobRecord record) {
    if (managed_run_) {
        record.managed = managed_run_;
    }
    job_saving_ = true;
    const auto queued =
        writer_.try_append(std::move(record), [this](const io::WriteResult& failure) {
            job_saving_ = false;
            if (job_) {
                if (failure) {
                    start_evidence_rejected_ = false;
                }
                job_->on_saved(failure, Clock::now());
                update_job();
            }
        });
    if (!queued && job_) {
        job_saving_ = false;
        start_evidence_rejected_ = false;
        job_->on_saved(core::Failure{"job journal is busy", {}}, Clock::now());
    }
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
                   (current.state == JobState::failed && !start_evidence_rejected_);
    if (needs_reset_ || current.state == JobState::aborted) {
        homed_ = false;
    }
    zero_verified_ = false;
    zero_axes_ = 0;
    recovery_offset_.reset();
    const auto& result_operation =
        job_result_operation_.empty() ? run_operation_ : job_result_operation_;
    finish(result_operation, job_outcome(current.state), current.reason, managed_result());
    clear_managed_run();
    job_.reset();
    job_soft_resume_.reset();
    run_operation_.clear();
    job_result_operation_.clear();
}

Json MachineService::job_control(const Request& request, ClientId client) {
    const auto command = request.spec->command;
    if (command == Command::hold && managed_motion_ && managed_motion_->entering) {
        return stop_before_run(request, client);
    }
    if (!job_ || !accepts_job_control(request.spec->command, job_->snapshot().state)) {
        return response("rejected", "job state does not permit this control");
    }
    if (command == Command::resume && managed_finish_cancelled_) {
        return response("rejected", "an interrupted managed finish requires stop or abort");
    }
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
    if (job_->snapshot().state == JobState::finishing) {
        managed_finish_cancelled_ = true;
        cancel_managed_motion();
        if (command != Command::abort) {
            session_.send_realtime(machine::RealtimeCommand::jog_cancel);
        }
    }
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
