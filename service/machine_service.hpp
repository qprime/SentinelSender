#ifndef SENTINEL_SERVICE_MACHINE_SERVICE_HPP
#define SENTINEL_SERVICE_MACHINE_SERVICE_HPP

#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>

#include <boost/asio/steady_timer.hpp>
#include <nlohmann/json.hpp>

#include "sentinel/core/commands.hpp"
#include "sentinel/io/journal.hpp"
#include "sentinel/io/local_ipc.hpp"
#include "sentinel/io/nut_monitor.hpp"
#include "sentinel/machine/job.hpp"

namespace sentinel::service {

using Json = nlohmann::json;
using ClientId = io::LocalServer::ClientId;
using Clock = std::chrono::steady_clock;
using core::Command;

struct Request {
    const core::CommandSpec* spec;
    std::string id;
    std::string service_id;
    Json arguments;
};

[[nodiscard]] core::Result<Request> parse_request(std::string_view bytes);
[[nodiscard]] Json catalog();
[[nodiscard]] Json position_json(const std::optional<core::Coordinates>& position);
[[nodiscard]] Json progress_json(const core::JobProgress& progress);
[[nodiscard]] Json checkpoint_json(const io::SavedCheckpoint& checkpoint);
[[nodiscard]] std::string_view link_state(machine::SessionState state);
[[nodiscard]] std::string_view link_reason(machine::SessionReason reason);
[[nodiscard]] bool terminal(core::JobState state);
[[nodiscard]] machine::Axis axis_argument(const Json& args);

struct Operation {
    Json request_arguments;
    Command command;
    Json result;
    ClientId owner = 0;
    Clock::time_point submitted;
};

enum class Outcome : std::uint8_t {
    completed,
    failed,
    unavailable,
    uncertain,
    interrupted,
    cancelled,
    stopped,
    aborted
};
[[nodiscard]] std::string_view outcome_name(Outcome outcome);
[[nodiscard]] Outcome job_outcome(core::JobState state);

enum class Phase : std::uint8_t {
    staging,
    reply,
    observation,
    cancelling,
    resetting,
    closing_stage
};

struct ControllerOperation {
    Command command;
    std::string operation_id;
    Phase phase;
    Clock::time_point deadline;
    std::uint64_t proof_after = 0;
    machine::Axis axis = machine::Axis::all;
    std::optional<double> jog_target;
    std::string cancellation_id;
    bool jog_reply_settled = false;
};

enum class RecoveryPhase : std::uint8_t {
    staging,
    check_modes,
    context,
    raise,
    traverse,
    at_clearance,
    save_approval,
    spindle,
    warmup,
    approach,
    restore,
    closing
};

struct RecoverySetup {
    std::string approval;
    std::uint64_t revision = 0;
    std::uint64_t epoch = 0;
    core::Coordinates start;
    core::ClearancePath path;
};

struct RecoveryPlan {
    std::string id;
    io::RecoveryCandidate candidate;
    std::uint64_t home_after = 0;
    std::optional<RecoverySetup> setup;
};

struct RecoveryExecution {
    std::string run_id;
    std::string active_operation;
    std::string plan_id;
    RecoveryPhase phase = RecoveryPhase::staging;
    Clock::time_point deadline = Clock::time_point::max();
    std::uint64_t proof_after = 0;
    std::string failure;
    bool journal_ready = false;
    bool may_have_moved = false;
};

struct OffsetObservation {
    core::Coordinates offset;
    Clock::time_point time;
};

class MachineService {
 public:
    MachineService(boost::asio::io_context& loop, core::JobSettings settings,
                   core::MachineProfile profile, std::unique_ptr<machine::ByteStream> stream);
    void start();
    void shutdown();
    void disconnected(ClientId client);
    [[nodiscard]] std::string request(ClientId client, std::string_view text);

 private:
    [[nodiscard]] Json dispatch(const Request& request, ClientId client);
    [[nodiscard]] Json perform(const Request& request, ClientId client);
    [[nodiscard]] Json response(std::string_view outcome, std::string_view reason = {}) const;
    [[nodiscard]] Json snapshot() const;
    [[nodiscard]] Json events(const Json& arguments) const;
    [[nodiscard]] Json inspect(const Request& request, ClientId client);
    [[nodiscard]] Json accept(const Request& request, ClientId client);
    void finish(std::string_view operation_id, Outcome outcome, std::string reason = {},
                Json details = nullptr);
    void publish(std::string_view type, const Json& payload);
    void tick();
    void on_event(const machine::SessionEvent& event);
    void on_status(const machine::StatusObservation& status);
    void on_link(const machine::SessionChange& change);
    void on_line(const machine::LineEvent& line);
    void on_notice(const machine::SessionNotice& notice);
    void on_alarm(const machine::Alarm& alarm);
    void consider_controller_result(const machine::StatusObservation& status);
    void complete_controller(Outcome outcome, std::string reason = {});
    void begin_controller(Command command, const std::string& operation_id);
    void cancel_pending_stage();
    [[nodiscard]] bool position_reached(const machine::StatusObservation& status) const;
    [[nodiscard]] Json manual(const Request& request, ClientId client);
    [[nodiscard]] Json jog(const Request& request, ClientId client);
    [[nodiscard]] Json cancel(const Request& request, ClientId client);
    void cancel_jog(std::string operation_id = {});
    [[nodiscard]] Json run(const Request& request, ClientId client);
    void on_prepared(core::Result<core::PreparedJob> result);
    void start_program(const machine::StatusObservation& status);
    void fail_prepared(std::string reason);
    void on_job_action(machine::JobAction action);
    void update_job();
    [[nodiscard]] Json stop_or_abort(const Request& request, ClientId client);
    [[nodiscard]] Json job_control(const Request& request, ClientId client);
    [[nodiscard]] Json abort_controller(const Request& request, ClientId client);
    [[nodiscard]] Json stop_before_run(const Request& request, ClientId client);
    [[nodiscard]] Json recovery_plan(const Request& request, ClientId client);
    [[nodiscard]] Json recovery_command(const Request& request, ClientId client);
    [[nodiscard]] Json confirm_recovery_setup(const Request& request, ClientId client);
    [[nodiscard]] Json begin_recovery(const Request& request, ClientId client);
    [[nodiscard]] Json authorize_recovery_spindle(const Request& request, ClientId client);
    [[nodiscard]] Json recovery_details(const RecoveryPlan& plan) const;
    [[nodiscard]] core::PositionFrames recovery_frames() const;
    [[nodiscard]] bool recovery_ready() const;
    [[nodiscard]] bool recovery_at(const core::Coordinates& target) const;
    void recovery_prepared(core::Result<core::PreparedJob> result);
    void recovery_spindle_saved(const io::WriteResult& failure);
    void recovery_send(RecoveryPhase phase, machine::ControllerCommand command);
    void recovery_move(RecoveryPhase phase, machine::RecoveryAxes axes,
                       const core::Coordinates& point);
    void recovery_line(const machine::LineEvent& line);
    void verify_recovery_context(const RecoverySetup& setup, const core::ModalState& modes);
    void recovery_status(const machine::StatusObservation& observed);
    void recovery_tick(Clock::time_point now);
    void recovery_start_job(const machine::StatusObservation& status);
    void fail_recovery(std::string reason);
    void finish_recovery_failure(const io::WriteResult& failure);
    void invalidate_reference();
    void start_power_monitor();
    void on_power_sample(const core::Result<core::UpsReading>& reading);
    void interrupt_for_power();
    void publish_power(core::PowerEvent event);
    void flush_power_journal();
    void power_journal_error(std::string reason);
    [[nodiscard]] Json power_snapshot() const;
    [[nodiscard]] bool power_allows_motion() const;
    [[nodiscard]] bool fresh_status() const;
    [[nodiscard]] bool usable_controller() const;
    [[nodiscard]] core::PositionFrames frames() const;

    core::JobSettings settings_;
    core::MachineProfile profile_;
    io::JournalWorker writer_;
    io::JournalWorker reader_;
    std::optional<io::JournalWorker> power_writer_;
    std::optional<io::NutMonitor> monitor_;
    machine::ControllerSession session_;
    boost::asio::steady_timer timer_;
    std::string service_id_ = core::new_identifier();
    std::map<std::string, Operation, std::less<>> requests_;
    std::map<std::string, std::string, std::less<>> operation_requests_;
    std::deque<Json> event_log_;
    std::optional<ControllerOperation> controller_operation_;
    std::optional<core::PreparedJob> prepared_;
    std::optional<RecoveryPlan> recovery_plan_;
    std::optional<RecoveryExecution> recovery_;
    std::optional<OffsetObservation> recovery_offset_;
    std::optional<machine::Job> job_;
    std::optional<core::SoftResume> job_soft_resume_;
    std::optional<machine::StatusObservation> status_;
    std::optional<machine::StatusRequestId> poll_;
    std::optional<core::Units> report_units_;
    std::optional<core::ModalState> modes_;
    std::optional<unsigned> alarm_;
    std::optional<bool> homing_enabled_;
    machine::ControllerCapabilities capabilities_;
    machine::SessionState link_ = machine::SessionState::disconnected;
    machine::SessionReason link_reason_ = machine::SessionReason::none;
    Clock::time_point next_poll_;
    Clock::time_point next_reconnect_;
    std::uint64_t epoch_ = 0;
    std::uint64_t operation_sequence_ = 0;
    std::uint64_t event_sequence_ = 0;
    std::uint64_t next_status_ = 1;
    std::uint64_t next_job_request_ = std::uint64_t{1} << 63;
    std::string run_operation_;
    std::string job_result_operation_;
    std::uint64_t setup_revision_ = 0;
    std::uint64_t latest_home_ = 0;
    std::uint8_t zero_axes_ = 0;
    std::string stage_failure_;
    std::size_t total_lines_ = 0;
    std::uint64_t staging_epoch_ = 0;
    Json last_snapshot_;
    core::PowerStatus power_status_;
    std::deque<core::PowerRecord> power_records_;
    std::string power_run_;
    std::string power_journal_error_;
    bool power_writing_ = false;
    std::string control_operation_;
    Command job_control_ = Command::status;
    bool settings_pending_ = false;
    bool recovery_reset_requested_ = false;
    bool homed_ = false;
    bool zero_verified_ = false;
    bool job_saving_ = false;
    bool shutting_down_ = false;
    bool needs_reset_ = false;
};

}  // namespace sentinel::service

#endif  // SENTINEL_SERVICE_MACHINE_SERVICE_HPP
