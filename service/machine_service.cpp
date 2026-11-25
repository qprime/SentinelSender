#include "machine_service.hpp"

#include <algorithm>
#include <type_traits>
#include <utility>

namespace sentinel::service {
namespace {

using machine::ControllerDialect;
using machine::ControllerState;
using machine::SessionState;

constexpr auto kTick = std::chrono::milliseconds{50};
constexpr auto kPollInterval = std::chrono::milliseconds{250};
constexpr auto kReconnect = std::chrono::seconds{2};
constexpr auto kSettingsRetry = std::chrono::seconds{2};
constexpr std::size_t kEventHistory = 128;
constexpr std::size_t kPageSize = 16;
constexpr std::size_t kMaximumRequests = 16384;

constexpr AdmissionError kMachineBusy{
    .outcome = "rejected", .reason = "the machine is busy or shutting down", .reason_code = "busy"};
constexpr std::string_view kControllerStatusRequired =
    "waiting for a fresh supported controller status";

std::string_view dialect_name(ControllerDialect dialect) {
    switch (dialect) {
        case ControllerDialect::grbl_1_1:
            return "grbl";
        case ControllerDialect::grblhal:
            return "grblhal";
        default:
            return "unknown";
    }
}

std::optional<core::Coordinates> normalize(const std::optional<machine::ReportedPosition>& value,
                                           core::Units units) {
    if (!value) {
        return std::nullopt;
    }
    return core::normalize_coordinates({value->x, value->y, value->z, value->a}, units);
}

bool job_controls_status(core::JobState state) {
    using core::JobState;
    return state == JobState::draining || state == JobState::hold_requested ||
           state == JobState::resuming || state == JobState::stopping ||
           state == JobState::power_interrupting;
}

}  // namespace

MachineService::MachineService(boost::asio::io_context& loop, core::JobSettings settings,
                               core::MachineProfile profile,
                               std::unique_ptr<machine::ByteStream> stream,
                               io::FilePublisher publisher)
    : settings_(std::move(settings)),
      profile_(std::move(profile)),
      recovery_(profile_),
      writer_(loop.get_executor(), settings_, std::move(publisher)),
      reader_(loop.get_executor(), settings_),
      session_(loop.get_executor(), std::move(stream),
               [this](const machine::SessionEvent& event) { on_event(event); }),
      timer_(loop) {
    if (settings_.power) {
        power_writer_.emplace(loop.get_executor(), settings_);
        monitor_.emplace(
            loop.get_executor(), *settings_.power,
            [this](const core::Result<core::UpsReading>& reading) { on_power_sample(reading); });
    }
}

void MachineService::start() {
    session_.open();
    start_power_monitor();
    timer_.expires_after(kTick);
    timer_.async_wait([this](boost::system::error_code error) {
        if (!error) {
            tick();
        }
    });
}

void MachineService::shutdown() {
    shutting_down_ = true;
    finish_settings(Outcome::unavailable, "service shut down during controller settings read");
    interrupt_settings_write(Outcome::unavailable, "service shut down during settings write");
    fail_recovery("service shut down during recovery");
    fail_probe(Outcome::interrupted, "service shut down during Z probe");
    interrupt_work_xy("service shut down during G54 XY setup");
    if (managed_motion_ && !managed_motion_->entering) {
        fail_managed_motion("service shut down during managed finish");
    }
    if (job_ && !terminal(job_->snapshot().state)) {
        if (power_status_.blocks_motion) {
            job_->interrupt_power(Clock::now());
        } else {
            job_->stop(Clock::now());
        }
    }
    if (controller_operation_ && controller_operation_->command == Command::jog) {
        cancel_jog();
    } else if (controller_operation_ && controller_operation_->command == Command::home) {
        needs_reset_ = true;
        session_.send_realtime(machine::RealtimeCommand::hold);
        complete_controller(Outcome::uncertain, "service shut down during homing");
    } else if (controller_operation_ && controller_operation_->command == Command::run) {
        fail_prepared("service shut down before program transmission");
    }
}

void MachineService::tick() {
    const auto now = Clock::now();
    if (recovery_.active()) {
        apply_recovery(recovery_.tick(recovery_evidence(now)));
    }
    if (job_) {
        job_->tick(now);
        update_job();
    }
    check_motion_deadlines(now);
    const bool link_down = link_ == SessionState::faulted || link_ == SessionState::disconnected;
    if (link_down && !shutting_down_ && now >= next_reconnect_) {
        next_reconnect_ = now + kReconnect;
        session_.open();
    }
    if (settings_write_ && settings_write_->phase == SettingsWritePhase::awaiting_idle &&
        now >= settings_write_->idle_deadline) {
        finish_settings_write(Outcome::unavailable, "fresh correlated Idle was not confirmed");
    }
    request_controller_settings(now);
    const bool writing_settings =
        settings_write_ && settings_write_->phase == SettingsWritePhase::writing;
    const bool job_poll = job_ && job_controls_status(job_->snapshot().state);
    if (!link_down && !poll_ && !job_poll && !writing_settings && now >= next_poll_) {
        poll_ = machine::StatusRequestId{next_status_++};
        next_poll_ = now + kPollInterval;
        session_.request_status(*poll_);
    }
    const auto current = snapshot();
    if (current != last_snapshot_) {
        publish("status", current);
        last_snapshot_ = current;
    }
    timer_.expires_after(kTick);
    timer_.async_wait([this](boost::system::error_code error) {
        if (!error) {
            tick();
        }
    });
}

void MachineService::check_motion_deadlines(Clock::time_point now) {
    if (pending_entry_abort_ && now >= pending_entry_abort_->deadline) {
        settle_entry_abort(Outcome::uncertain, "controller reset was not confirmed");
    }
    if (managed_motion_ && now >= managed_motion_->deadline) {
        fail_managed_motion("controller did not confirm the managed move before its deadline");
    }
    if (controller_operation_ && now >= controller_operation_->deadline) {
        if (work_xy_ && !work_xy_->before) {
            complete_controller(Outcome::unavailable, "fresh G54 XY evidence did not arrive");
        } else if (probe_) {
            fail_probe(Outcome::uncertain,
                       "controller did not confirm the Z probe or offset before its deadline");
        } else if (controller_operation_->command == Command::jog &&
                   controller_operation_->phase != Phase::cancelling) {
            cancel_jog();
        } else if (controller_operation_->command == Command::run) {
            fail_prepared(
                "run requires fresh Idle position, modal state, and work offset evidence");
        } else {
            needs_reset_ = true;
            if (controller_operation_->command == Command::home) {
                session_.send_realtime(machine::RealtimeCommand::hold);
            }
            complete_controller(Outcome::uncertain,
                                "controller did not confirm the command before its deadline");
        }
    }
}

std::string MachineService::request(ClientId client, std::string_view text) {
    const auto parsed = parse_request(text);
    if (const auto* input = std::get_if<Request>(&parsed)) {
        return dispatch(*input, client).dump(-1, ' ', false, Json::error_handler_t::replace);
    }
    return response("rejected", std::get<core::Failure>(parsed).detail).dump();
}

Json MachineService::dispatch(const Request& request, ClientId client) {
    if (!request.id.empty()) {
        if (request.service_id != service_id_) {
            return response("conflict",
                            "service restarted; reconcile status before issuing a fresh command");
        }
        const auto existing = requests_.find(request.id);
        if (existing != requests_.end()) {
            const auto& operation = existing->second;
            if (operation.command == request.spec->command &&
                operation.request_arguments == request.arguments) {
                return operation.result;
            }
            return response(
                "conflict",
                "this request_id already names different arguments or a different command");
        }
        if (requests_.size() >= kMaximumRequests) {
            return response("unavailable", "service operation history is full");
        }
    }
    return perform(request, client);
}

Json MachineService::perform(const Request& request, ClientId client) {
    const auto command = request.spec->command;
    switch (command) {
        case Command::discover: {
            auto result = response("completed");
            result["commands"] = catalog();
            result["state"] = snapshot();
            return result;
        }
        case Command::status: {
            auto result = response("completed");
            result["state"] = snapshot();
            return result;
        }
        case Command::settings:
            return controller_settings(request, client);
        case Command::settings_write:
            return controller_settings_write(request, client);
        case Command::operation: {
            const auto requested_operation =
                request.arguments.at("operation_id").get<std::string>();
            const auto match = operation_requests_.find(requested_operation);
            return match == operation_requests_.end()
                       ? response("unavailable", "unknown operation on this service instance")
                       : requests_.at(match->second).result;
        }
        case Command::events:
            return events(request.arguments);
        case Command::checkpoints:
            return inspect(request, client);
        case Command::recover_plan:
            return recovery_plan(request, client);
        case Command::recover_setup:
        case Command::recover:
        case Command::recover_spindle:
            return recovery_command(request, client);
        case Command::hold:
        case Command::resume:
            return job_control(request, client);
        case Command::stop:
        case Command::abort:
            return stop_or_abort(request, client);
        case Command::jog_cancel:
            return cancel(request, client);
        default:
            break;
    }
    const bool active = job_ || recovery_.active() || controller_operation_ || pending_entry_abort_;
    if (command == Command::home && active) {
        return admission_error(command, kMachineBusy);
    }
    if (!power_allows_motion()) {
        const bool blocked = power_status_.blocks_motion;
        return admission_error(command,
                               {.outcome = "rejected",
                                .reason = blocked ? "UPS power interruption blocks machine commands"
                                                  : "configured UPS monitor is unavailable",
                                .reason_code = blocked ? "power_blocked" : "power_unavailable"});
    }
    if (shutting_down_ || active || settings_pending_ || settings_write_) {
        return admission_error(command, kMachineBusy);
    }
    if (unresolved_setting_ && command != Command::unlock) {
        return admission_error(command,
                               {.outcome = "unavailable",
                                .reason = "controller settings are awaiting reconciliation",
                                .reason_code = "settings_unverified"});
    }
    if (!usable_controller()) {
        const bool identified = link_ == SessionState::ready || link_ == SessionState::suspended;
        const bool unsupported =
            profile_.controller != "grbl" ||
            link_reason_ == machine::SessionReason::unsupported_firmware ||
            (identified && capabilities_.dialect == ControllerDialect::grblhal);
        return admission_error(command, {.outcome = "unavailable",
                                         .reason = kControllerStatusRequired,
                                         .reason_code = unsupported ? "unsupported_controller"
                                                                    : "controller_unavailable"});
    }
    if (!fresh_status()) {
        return admission_error(command, {.outcome = "unavailable",
                                         .reason = kControllerStatusRequired,
                                         .reason_code = "stale_status"});
    }
    if (needs_reset_) {
        return admission_error(
            command, {.outcome = "rejected",
                      .reason = "previous motion is unresolved; abort and verify machine state",
                      .reason_code = "reset_required"});
    }
    switch (command) {
        case Command::run:
            return run(request, client);
        case Command::jog:
            return jog(request, client);
        case Command::work_xy:
            return work_xy(request, client);
        case Command::probe_z:
            return probe_z(request, client);
        default:
            return manual(request, client);
    }
}

Json MachineService::stop_or_abort(const Request& request, ClientId client) {
    if (pending_entry_abort_) {
        return response("unavailable", "controller reset is already pending");
    }
    if (const auto recovery = recovery_.run()) {
        if (request.spec->command == Command::abort) {
            fail_recovery("operator aborted checkpoint recovery");
            return abort_controller(request, client);
        }
        auto result = accept(request, client);
        const bool moving = recovery->motion_uncertain;
        fail_recovery("operator stopped checkpoint recovery");
        finish(result.at("operation_id").get<std::string>(),
               moving ? Outcome::uncertain : Outcome::completed,
               moving ? "reset requested; verify controller state" : "checkpoint replay inhibited");
        return requests_.at(request.id).result;
    }
    if (controller_operation_ && controller_operation_->command == Command::run) {
        return stop_before_run(request, client);
    }
    if (request.spec->command == Command::abort && !job_) {
        return abort_controller(request, client);
    }
    return job_control(request, client);
}

Json MachineService::response(std::string_view outcome, std::string_view reason) const {
    return {{"schema_version", core::kCommandSchema},
            {"service_id", service_id_},
            {"outcome", outcome},
            {"reason", reason}};
}

Json MachineService::admission_error(Command command, const AdmissionError& error) const {
    auto result = response(error.outcome, error.reason);
    if (command == Command::home || command == Command::settings ||
        command == Command::settings_write) {
        result["reason_code"] = error.reason_code;
    }
    return result;
}

Json MachineService::accept(const Request& request, ClientId client) {
    const auto op_id = service_id_ + '-' + std::to_string(++operation_sequence_);
    auto result = response("accepted");
    result["operation_id"] = op_id;
    result["request_id"] = request.id;
    result["command"] = request.spec->name;
    result["state_before"] = snapshot();
    if (request.spec->command == Command::run || request.spec->command == Command::recover) {
        result["run_id"] = op_id;
    } else if (!run_operation_.empty()) {
        result["run_id"] = run_operation_;
    } else if (const auto recovery = recovery_.run()) {
        result["run_id"] = recovery->run_id;
    }
    operation_requests_.emplace(op_id, request.id);
    requests_.emplace(request.id, Operation{request.arguments, request.spec->command, result,
                                            client, Clock::now()});
    publish("operation", result);
    return result;
}

void MachineService::finish(std::string_view operation_id, Outcome outcome, std::string reason,
                            Json details) {
    const auto operation = operation_requests_.find(operation_id);
    if (operation == operation_requests_.end()) {
        return;
    }
    auto& accepted = requests_.at(operation->second);
    auto& result = accepted.result;
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - accepted.submitted);
    result["duration_ms"] = elapsed.count();
    result["outcome"] = outcome_name(outcome);
    result["reason"] = std::move(reason);
    result["state_after"] = snapshot();
    if (!details.is_null()) {
        result["details"] = std::move(details);
    }
    publish("operation", result);
}

void MachineService::publish(std::string_view type, const Json& payload) {
    event_log_.push_back({{"schema_version", core::kCommandSchema},
                          {"sequence", ++event_sequence_},
                          {"type", type},
                          {"payload", payload}});
    if (event_log_.size() > kEventHistory) {
        event_log_.pop_front();
    }
}

Json MachineService::events(const Json& arguments) const {
    const auto after = arguments.value("after", std::uint64_t{0});
    auto result = response("completed");
    auto& page = result["events"] = Json::array();
    result["current_sequence"] = event_sequence_;
    result["next_after"] = after;
    result["gap"] =
        after > event_sequence_ ||
        (!event_log_.empty() && after < event_log_.front().at("sequence").get<std::uint64_t>() - 1);
    result["state"] = snapshot();
    if (result.at("gap").get<bool>()) {
        result["next_after"] = event_sequence_;
        return result;
    }
    for (const auto& event : event_log_) {
        if (event.at("sequence").get<std::uint64_t>() > after) {
            page.push_back(event);
            result["next_after"] = event.at("sequence");
            if (page.size() == kPageSize) {
                break;
            }
        }
    }
    return result;
}

Json MachineService::inspect(const Request& request, ClientId client) {
    const auto run_id = request.arguments.at("run_id").get<std::string>();
    const auto before = request.arguments.value("before_sequence", std::size_t{0});
    const auto result = accept(request, client);
    const auto op_id = result.at("operation_id").get<std::string>();
    if (!reader_.try_inspect(run_id,
                             [this, op_id, before](core::Result<io::JournalInspection> inspected) {
                                 if (const auto* failure = std::get_if<core::Failure>(&inspected)) {
                                     finish(op_id, Outcome::failed, failure->detail);
                                     return;
                                 }
                                 const auto& run = std::get<io::JournalInspection>(inspected);
                                 Json page = Json::array();
                                 std::optional<std::size_t> next;
                                 for (const auto& record : run.checkpoints) {
                                     if (before != 0 && record.sequence >= before) {
                                         continue;
                                     }
                                     if (page.size() == kPageSize) {
                                         next = page.back().at("sequence").get<std::size_t>();
                                         break;
                                     }
                                     page.push_back(checkpoint_json(record));
                                 }
                                 finish(op_id, Outcome::completed, {},
                                        {{"run_id", run.job_id},
                                         {"status", run.status},
                                         {"file_hash", run.file_hash},
                                         {"checkpoints", std::move(page)},
                                         {"before_sequence", next ? Json(*next) : Json(nullptr)}});
                             })) {
        finish(op_id, Outcome::unavailable, "checkpoint reader is busy");
    }
    return requests_.at(request.id).result;
}

core::PositionFrames MachineService::frames() const {
    if (!fresh_status() || !status_ || !report_units_ ||
        status_->position != machine::PositionEvidence::reported) {
        return {};
    }
    const auto units = *report_units_;
    auto position = core::resolve_frames({normalize(status_->report.machine_position, units),
                                          normalize(status_->report.work_position, units),
                                          normalize(status_->report.work_offset, units), false},
                                         homed_);
    position.verified = position.verified && zero_verified_;
    return position;
}

Json MachineService::snapshot() const {
    const auto pos = frames();
    const bool fresh = fresh_status();
    Json observation = nullptr;
    if (status_) {
        constexpr std::size_t kRawDisplayBytes = 512;
        const auto observed = std::chrono::duration_cast<std::chrono::milliseconds>(
            status_->observed_at.time_since_epoch());
        observation = {{"state", status_->report.state_text},
                       {"observed_monotonic_ms", observed.count()},
                       {"raw", status_->report.raw.substr(0, kRawDisplayBytes)},
                       {"sequence", status_->sequence},
                       {"fresh", fresh}};
    }
    Json result{
        {"machine_id", profile_.id},
        {"epoch", epoch_},
        {"connection", link_state(link_)},
        {"connection_reason", link_reason(link_reason_)},
        {"dialect", dialect_name(capabilities_.dialect)},
        {"firmware", capabilities_.version},
        {"controller", std::move(observation)},
        {"alarm", alarm_ ? Json(*alarm_) : Json(nullptr)},
        {"drive_power", power_status_.blocks_motion ? "at_risk" : "unknown"},
        {"power", power_snapshot()},
        {"physical_motion", "unverified"},
        {"machine_reference", homed_},
        {"report_units",
         report_units_ ? Json(report_units_ == core::Units::mm ? "mm" : "inch") : Json(nullptr)},
        {"work_reference", zero_verified_},
        {"needs_reset", needs_reset_},
        {"verified_jog_envelope", profile_.envelope_verified},
        {"position",
         {{"machine", position_json(pos.machine)},
          {"work", position_json(pos.work)},
          {"offset", position_json(pos.offset)},
          {"verified", pos.verified}}},
        {"job", nullptr},
        {"recovery", nullptr}};
    if (const auto recovery = recovery_.run()) {
        result["recovery"] = {{"plan_id", recovery->plan_id},
                              {"run_id", recovery->run_id},
                              {"awaiting_spindle_approval", recovery->awaiting_spindle}};
    }
    if (job_) {
        const auto& job = job_->snapshot();
        result["job"] = {
            {"run_id", run_operation_},
            {"state", core::job_status(job.state)},
            {"progress", progress_json(job.progress)},
            {"total_lines", total_lines_},
            {"reason", job.reason},
            {"soft_resume", job_soft_resume_
                                ? Json{{"feed_percent", job_soft_resume_->feed_percent},
                                       {"distance_mm", job_soft_resume_->distance_mm}}
                                : Json(nullptr)},
            {"power_hold", job.power_hold ? Json(core::name(*job.power_hold)) : Json(nullptr)}};
    }
    return result;
}

bool MachineService::fresh_status() const {
    return status_ && status_->epoch == epoch_ &&
           Clock::now() - status_->observed_at < kFreshStatus;
}

bool MachineService::usable_controller() const {
    return (link_ == SessionState::ready ||
            (link_ == SessionState::suspended &&
             link_reason_ == machine::SessionReason::controller_alarm)) &&
           capabilities_.dialect == ControllerDialect::grbl_1_1 && profile_.controller == "grbl";
}

void MachineService::on_event(const machine::SessionEvent& event) {
    if (const auto* status = std::get_if<machine::StatusObservation>(&event)) {
        on_status(*status);
    } else if (const auto* link = std::get_if<machine::SessionChange>(&event)) {
        on_link(*link);
    } else if (const auto* line = std::get_if<machine::LineEvent>(&event)) {
        if (job_ && line->epoch == epoch_ &&
            line->result == machine::LineResult::start_evidence_changed) {
            start_evidence_rejected_ = true;
        }
        on_line(*line);
    } else if (const auto* notice = std::get_if<machine::SessionNotice>(&event)) {
        on_notice(*notice);
    } else if (const auto* alarm = std::get_if<machine::Alarm>(&event)) {
        on_alarm(*alarm);
    } else if (const auto* observed = std::get_if<machine::SettingsObservation>(&event)) {
        on_settings(*observed);
    } else if (const auto* observed = std::get_if<machine::ModesObservation>(&event)) {
        recovery_.modes(*observed);
        if (observed->epoch == epoch_ && controller_operation_ &&
            controller_operation_->command == Command::run &&
            observed->line == run_readback_line_) {
            modes_ = observed->modes;
        } else if (work_xy_ && observed->epoch == epoch_ && observed->line == work_xy_->line &&
                   work_xy_->phase == WorkXyPhase::modes) {
            work_xy_->modes = observed->modes;
        }
    } else if (const auto* observed = std::get_if<machine::ToolLengthObservation>(&event)) {
        if (observed->epoch == epoch_ && controller_operation_ && report_units_ &&
            controller_operation_->command == Command::run &&
            observed->line == run_readback_line_) {
            tool_length_mm_ =
                core::normalize_coordinates({0, 0, observed->reported_offset, {}}, *report_units_)
                    .z_mm;
        }
    } else if (const auto* probe = std::get_if<machine::ProbeObservation>(&event)) {
        on_probe_report(*probe);
    } else if (const auto* capability = std::get_if<machine::CapabilityObservation>(&event)) {
        capabilities_ = capability->capabilities;
    }
    if (job_) {
        job_->on_controller(event, Clock::now());
        update_job();
    }
}

void MachineService::on_status(const machine::StatusObservation& status) {
    status_ = status;
    if (poll_ && (!status.request || status.request->value == poll_->value)) {
        poll_.reset();
    }
    const auto state = status.report.state;
    if (state == ControllerState::alarm || state == ControllerState::door) {
        invalidate_reference();
        fail_recovery("controller alarm or open door during recovery");
    } else if (!job_ && report_units_ && status.request &&
               (!controller_operation_ || controller_operation_->command == Command::jog)) {
        if (const auto offset = normalize(status.report.work_offset, *report_units_)) {
            recovery_offset_ = OffsetObservation{*offset, status.observed_at};
        }
    }
    if (state == ControllerState::idle) {
        alarm_.reset();
    }
    if (controller_operation_) {
        if (work_xy_) {
            observe_work_xy(status);
        } else if (probe_) {
            observe_probe(status);
        } else if (controller_operation_->command == Command::run) {
            observe_run_start(*controller_operation_, status);
        } else if (status.request && status.request->value >= controller_operation_->proof_after) {
            consider_controller_result(status);
        }
    }
    if (managed_motion_) {
        observe_managed_motion(status);
    }
    if (recovery_.active()) {
        apply_recovery(recovery_.status(status, recovery_evidence(Clock::now())));
    }
    observe_settings_write_idle(status);
}

void MachineService::on_link(const machine::SessionChange& change) {
    link_ = change.state;
    link_reason_ = change.reason;
    epoch_ = change.epoch;
    const bool session_changed = change.state == SessionState::faulted ||
                                 change.state == SessionState::disconnected ||
                                 change.state == SessionState::probing;
    if (!session_changed) {
        request_controller_settings(Clock::now());
        return;
    }
    if (pending_entry_abort_) {
        if (change.epoch == pending_entry_abort_->epoch &&
            change.reason == machine::SessionReason::controller_reset) {
            needs_reset_ = false;
            settle_entry_abort(Outcome::completed, "controller restart observed");
        } else {
            settle_entry_abort(Outcome::uncertain, "controller restart could not be confirmed");
        }
    }
    if (recovery_reset_requested_ && change.reason == machine::SessionReason::controller_reset) {
        needs_reset_ = false;
    }
    recovery_reset_requested_ = false;
    invalidate_reference();
    fail_recovery("controller connection changed during recovery");
    if (managed_motion_ && !managed_motion_->entering) {
        fail_managed_motion("controller connection changed during managed finish");
    }
    status_.reset();
    poll_.reset();
    clear_controller_settings();
    settings_pending_ = false;
    next_settings_ = {};
    next_reconnect_ = Clock::now() + kReconnect;
    const auto reason = link_reason(change.reason);
    finish_settings(Outcome::unavailable, reason.empty()
                                              ? "controller session changed during settings read"
                                              : std::string{reason});
    interrupt_settings_write(
        Outcome::unavailable,
        reason.empty() ? "controller session changed during settings write" : std::string{reason});
    if (probe_) {
        fail_probe(Outcome::uncertain, "controller connection changed during Z probe");
    }
    if (!controller_operation_) {
        return;
    }
    const auto phase = controller_operation_->phase;
    if (phase == Phase::resetting && change.reason == machine::SessionReason::controller_reset) {
        needs_reset_ = false;
        complete_controller(Outcome::completed);
    } else if (controller_operation_->command == Command::run) {
        fail_prepared(std::string{link_reason(change.reason)});
    } else {
        needs_reset_ = true;
        complete_controller(Outcome::uncertain, std::string{link_reason(change.reason)});
    }
}

Json MachineService::controller_settings(const Request& request, ClientId client) {
    constexpr auto command = Command::settings;
    if (shutting_down_ || job_ || controller_operation_ || recovery_.active() ||
        settings_pending_ || settings_write_) {
        return admission_error(command, kMachineBusy);
    }
    const bool identified = link_ == SessionState::ready || link_ == SessionState::suspended;
    if (profile_.controller != "grbl" ||
        link_reason_ == machine::SessionReason::unsupported_firmware ||
        (identified && capabilities_.dialect == ControllerDialect::grblhal)) {
        return admission_error(command, {.outcome = "unavailable",
                                         .reason = "controller settings require GRBL 1.1",
                                         .reason_code = "unsupported_controller"});
    }
    if (!usable_controller() || !fresh_status()) {
        return admission_error(command, {.outcome = "unavailable",
                                         .reason = kControllerStatusRequired,
                                         .reason_code = "controller_unavailable"});
    }
    if (!machine::controller_allows(machine::ReadSettings{}, status_->report.state)) {
        return admission_error(command, {.outcome = "rejected",
                                         .reason = "controller settings require Idle or Alarm",
                                         .reason_code = "busy"});
    }
    auto result = accept(request, client);
    settings_operation_ = result.at("operation_id").get<std::string>();
    begin_settings_read(Clock::now(), true);
    return result;
}

void MachineService::request_controller_settings(Clock::time_point now) {
    if (shutting_down_ || job_ || controller_operation_ || recovery_.active() ||
        settings_pending_ || settings_write_ || now < next_settings_) {
        return;
    }
    if (!usable_controller() || !status_ || status_->epoch != epoch_ || !fresh_status() ||
        !machine::controller_allows(machine::ReadSettings{}, status_->report.state)) {
        return;
    }
    if (unresolved_setting_ && supports_settings_write()) {
        begin_settings_read(now, true);
    } else if (!report_units_ || !homing_enabled_) {
        begin_settings_read(now, false);
    }
}

void MachineService::begin_settings_read(Clock::time_point now, bool full_report) {
    settings_pending_ = true;
    next_settings_ = now + kSettingsRetry;
    session_.submit_command(kSettingsLine, machine::ReadSettings{.full_report = full_report});
}

void MachineService::on_settings(const machine::SettingsObservation& observed) {
    if (observed.epoch != epoch_ || observed.line != kSettingsLine || !settings_pending_ ||
        shutting_down_ ||
        (observed.full_report && settings_operation_.empty() && !settings_write_ &&
         !unresolved_setting_)) {
        return;
    }
    if (observed.full_report) {
        const bool complete = observed.report.has_value();
        const auto agrees = [complete](const auto& known, const auto& readback) {
            return (!complete && !readback) || known == readback;
        };
        const bool changed = !agrees(report_units_, observed.report_units) ||
                             !agrees(homing_enabled_, observed.homing_enabled) ||
                             !agrees(arc_tolerance_mm_, observed.arc_tolerance_mm) ||
                             !std::ranges::equal(steps_per_mm_, observed.steps_per_mm, agrees);
        if (changed) {
            invalidate_reference();
            status_.reset();
            next_poll_ = Clock::now();
        }
        if (!complete) {
            if (changed) {
                clear_controller_settings();
                if (!unresolved_setting_) {
                    next_settings_ = Clock::now();
                }
            }
            constexpr std::string_view reason =
                "controller settings report is incomplete or malformed";
            finish_settings(Outcome::failed, std::string{reason});
            interrupt_settings_write(Outcome::failed, std::string{reason});
            return;
        }
    }
    report_units_ = observed.report_units;
    homing_enabled_ = observed.homing_enabled;
    steps_per_mm_ = observed.steps_per_mm;
    arc_tolerance_mm_ = observed.arc_tolerance_mm;
    if (!observed.report) {
        return;
    }
    if (settings_write_) {
        observe_settings_write_report(*settings_write_, observed);
        return;
    }
    if (unresolved_setting_ && !controller_operation_ && supports_settings_write() &&
        observed.value(*unresolved_setting_)) {
        unresolved_setting_.reset();
    }
    if (settings_operation_.empty()) {
        return;
    }
    auto settings = Json::object();
    for (const auto& [setting_id, value] : *observed.report) {
        settings[std::to_string(setting_id)] = value;
    }
    finish_settings(Outcome::completed, {},
                    {{"machine_id", profile_.id},
                     {"epoch", observed.epoch},
                     {"settings", std::move(settings)}});
}

void MachineService::clear_controller_settings() {
    report_units_.reset();
    steps_per_mm_ = {};
    arc_tolerance_mm_.reset();
    homing_enabled_.reset();
}

void MachineService::on_settings_line(const machine::LineEvent& line) {
    using machine::LineResult;
    if (line.result == LineResult::queued || line.result == LineResult::transmitted) {
        return;
    }
    settings_pending_ = false;
    if (line.result == LineResult::uncertain || line.result == LineResult::acknowledged) {
        // Link retirement supplies failures for ambiguous reads. The report precedes its reply.
        return;
    }
    const bool rejected = line.result == LineResult::rejected && line.controller_error;
    const auto outcome = rejected ? Outcome::failed : Outcome::unavailable;
    const auto reason = rejected ? "controller rejected the settings query with error " +
                                       std::to_string(*line.controller_error)
                                 : "controller settings query did not complete";
    finish_settings(outcome, reason);
    interrupt_settings_write(outcome, reason);
}

void MachineService::finish_settings(Outcome outcome, std::string reason, Json details) {
    if (!settings_operation_.empty()) {
        const auto operation = std::exchange(settings_operation_, std::string{});
        finish(operation, outcome, std::move(reason), std::move(details));
    }
}

void MachineService::on_notice(const machine::SessionNotice& notice) {
    if (poll_ && notice.request && poll_->value == notice.request->value) {
        poll_.reset();
        if (notice.reason == machine::SessionReason::status_timeout) {
            if (managed_motion_) {
                fail_managed_motion("controller stopped returning managed motion observations");
            } else if (probe_) {
                fail_probe(Outcome::uncertain, "controller stopped returning Z probe observations");
            } else if (recovery_.active()) {
                fail_recovery("controller stopped returning correlated status during recovery");
            } else if (controller_operation_ && controller_operation_->command == Command::run) {
                fail_prepared("controller stopped returning fresh correlated position evidence");
            } else if (!controller_operation_ && !job_) {
                session_.close();
            }
        }
    }
}

void MachineService::on_alarm(const machine::Alarm& alarm) {
    alarm_ = alarm.code;
    invalidate_reference();
    fail_recovery("controller alarm " + std::to_string(alarm.code));
    if (managed_motion_ && !managed_motion_->entering) {
        fail_managed_motion("controller alarm during managed finish");
    }
    if (probe_) {
        fail_probe(Outcome::interrupted, "controller alarm " + std::to_string(alarm.code));
    } else if (controller_operation_ && controller_operation_->command == Command::run) {
        fail_prepared("controller alarm " + std::to_string(alarm.code) +
                      " invalidated run evidence");
    } else if (controller_operation_ && controller_operation_->phase != Phase::resetting) {
        needs_reset_ = true;
        complete_controller(Outcome::interrupted, "controller alarm " + std::to_string(alarm.code));
    }
}

}  // namespace sentinel::service
