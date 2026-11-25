#ifndef SENTINEL_SERVICE_MACHINE_SERVICE_HPP
#define SENTINEL_SERVICE_MACHINE_SERVICE_HPP

#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

#include <boost/asio/steady_timer.hpp>
#include <boost/asio/thread_pool.hpp>
#include <nlohmann/json.hpp>

#include "recovery_workflow.hpp"
#include "sentinel/core/commands.hpp"
#include "sentinel/core/preflight.hpp"
#include "sentinel/io/journal.hpp"
#include "sentinel/io/local_ipc.hpp"
#include "sentinel/io/nut_monitor.hpp"
#include "sentinel/machine/job.hpp"

namespace sentinel::service {

using Json = nlohmann::json;
using ClientId = io::LocalServer::ClientId;
using Clock = std::chrono::steady_clock;
using core::Command;

struct AdmissionError {
    std::string_view outcome;
    std::string_view reason;
    std::string_view reason_code;
};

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

[[nodiscard]] std::string_view outcome_name(Outcome outcome);
[[nodiscard]] Outcome job_outcome(core::JobState state);

enum class Phase : std::uint8_t {
    staging,
    reply,
    run_tool_length,
    observation,
    checking_travel,
    saving_managed_plan,
    managed_entry,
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

enum class WorkXyPhase : std::uint8_t { modes, observation, writing };

struct WorkXyCoordinates {
    core::Coordinates machine;
    core::Coordinates offset;
};

struct WorkXyOperation {
    std::optional<core::Coordinates> target;
    bool restore;
    WorkXyPhase phase = WorkXyPhase::modes;
    machine::LineId line{0};
    std::optional<core::ModalState> modes = std::nullopt;
    std::optional<WorkXyCoordinates> before = std::nullopt;
    std::stop_source cancellation{};
};

enum class ProbePhase : std::uint8_t {
    awaiting_start,
    probing,
    awaiting_trigger,
    setting_offset,
    awaiting_offset,
    leaving_probe_mode,
    confirming_offset
};

struct PendingEntryAbort {
    std::string operation_id;
    std::uint64_t epoch;
    Clock::time_point deadline;
};

struct ProbeOperation {
    machine::ProbeZ command;
    double plate_offset_mm;
    machine::LineId line{0};
    ProbePhase phase = ProbePhase::awaiting_start;
    std::optional<core::Coordinates> start{};
    std::optional<core::Coordinates> old_offset{};
    std::optional<core::Coordinates> trigger{};
    std::optional<core::Coordinates> settled{};
    std::stop_source cancellation{};
};

enum class ManagedMotionPhase : std::uint8_t { awaiting_idle, awaiting_reply, checking_target };

struct ManagedMotion {
    bool entering;
    Clock::time_point deadline;
    core::Coordinates start_machine;
    std::size_t step = 0;
    bool spindle_needs_stop = false;
    machine::LineId line{0};
    std::uint64_t proof_after = 0;
    ManagedMotionPhase phase = ManagedMotionPhase::awaiting_idle;
    std::stop_source cancellation{};
};

struct OffsetObservation {
    core::Coordinates offset;
    Clock::time_point time;
};

class MachineService {
 public:
    MachineService(boost::asio::io_context& loop, core::JobSettings settings,
                   core::MachineProfile profile, std::unique_ptr<machine::ByteStream> stream,
                   io::FilePublisher publisher = io::publish_file);
    void start();
    void shutdown();
    void disconnected(ClientId client);
    [[nodiscard]] std::string request(ClientId client, std::string_view text);

 private:
    static constexpr machine::LineId kSettingsLine{0};
    static constexpr machine::LineId kSettingsWriteLine{1};
    static constexpr auto kFreshStatus = std::chrono::milliseconds{400};

    enum class SettingsWritePhase : std::uint8_t {
        reading_previous,
        awaiting_idle,
        writing,
        verifying
    };

    struct SettingsWrite {
        std::string operation_id;
        machine::WriteSetting command;
        std::uint64_t epoch = 0;
        std::optional<double> previous;
        std::array<std::optional<double>, 3> previous_travel_mm{};
        std::stop_source cancellation;
        SettingsWritePhase phase = SettingsWritePhase::reading_previous;
        std::uint64_t proof_after = 0;
        Clock::time_point idle_deadline;
    };

    [[nodiscard]] Json dispatch(const Request& request, ClientId client);
    [[nodiscard]] Json perform(const Request& request, ClientId client);
    [[nodiscard]] Json response(std::string_view outcome, std::string_view reason = {}) const;
    [[nodiscard]] Json admission_error(Command command, const AdmissionError& error) const;
    [[nodiscard]] Json snapshot() const;
    [[nodiscard]] Json events(const Json& arguments) const;
    [[nodiscard]] Json inspect(const Request& request, ClientId client);
    [[nodiscard]] Json accept(const Request& request, ClientId client);
    void finish(std::string_view operation_id, Outcome outcome, std::string reason = {},
                Json details = nullptr);
    void publish(std::string_view type, const Json& payload);
    void tick();
    void check_motion_deadlines(Clock::time_point now);
    void on_event(const machine::SessionEvent& event);
    void on_status(const machine::StatusObservation& status);
    void on_link(const machine::SessionChange& change);
    [[nodiscard]] Json controller_settings(const Request& request, ClientId client);
    [[nodiscard]] Json controller_settings_write(const Request& request, ClientId client);
    [[nodiscard]] bool supports_settings_write() const;
    void observe_settings_write_idle(const machine::StatusObservation& status);
    void observe_settings_write_report(SettingsWrite& write,
                                       const machine::SettingsObservation& observed);
    void on_settings_write_line(SettingsWrite& write, const machine::LineEvent& line);
    void interrupt_settings_write(Outcome before_write, std::string reason);
    void finish_settings_write(Outcome outcome, std::string reason = {},
                               std::optional<double> observed = std::nullopt);
    void request_controller_settings(Clock::time_point now);
    void begin_settings_read(Clock::time_point now, bool full_report);
    void on_settings(const machine::SettingsObservation& observed);
    void clear_controller_settings();
    void on_settings_line(const machine::LineEvent& line);
    void finish_settings(Outcome outcome, std::string reason = {}, Json details = nullptr);
    void on_line(const machine::LineEvent& line);
    [[nodiscard]] bool dispatch_manual_readback(const machine::LineEvent& line);
    void on_notice(const machine::SessionNotice& notice);
    void on_alarm(const machine::Alarm& alarm);
    void consider_controller_result(const machine::StatusObservation& status);
    void complete_controller(Outcome outcome, std::string reason = {}, Json details = nullptr);
    void begin_controller(Command command, const std::string& operation_id);
    void cancel_pending_stage();
    void invalidate_work_zero(machine::Axis axis);
    void record_work_zero(machine::Axis axis, const core::Coordinates& offset);
    [[nodiscard]] bool position_reached(const machine::StatusObservation& status) const;
    [[nodiscard]] Json manual(const Request& request, ClientId client);
    [[nodiscard]] Json work_xy(const Request& request, ClientId client);
    void read_work_xy_modes(WorkXyOperation& work);
    void interrupt_work_xy(std::string reason);
    void on_work_xy_line(const machine::LineEvent& line);
    void observe_work_xy(const machine::StatusObservation& status);
    void restore_work_xy(WorkXyOperation& work, const core::Coordinates& target,
                         const core::PositionFrames& current,
                         const machine::StatusObservation& status);
    [[nodiscard]] Json probe_z(const Request& request, ClientId client);
    void observe_probe(const machine::StatusObservation& status);
    void on_probe_line(const machine::LineEvent& line);
    void on_probe_report(const machine::ProbeObservation& observation);
    void submit_probe_command(machine::ControllerCommand command, ProbePhase phase,
                              const machine::StatusObservation& status);
    void fail_probe(Outcome outcome, std::string reason);
    [[nodiscard]] core::PositionFrames observed_frames(
        const machine::StatusObservation& status) const;
    [[nodiscard]] Json jog(const Request& request, ClientId client);
    [[nodiscard]] Json cancel(const Request& request, ClientId client);
    void cancel_jog(std::string operation_id = {});
    [[nodiscard]] Json run(const Request& request, ClientId client);
    void on_prepared(core::Result<core::PreparedJob> result);
    void read_run_modes(ControllerOperation& operation);
    void read_run_tool_length(ControllerOperation& operation);
    void observe_run_start(ControllerOperation& operation,
                           const machine::StatusObservation& status);
    void confirm_run_start(ControllerOperation& operation, const machine::StatusObservation& status,
                           core::PositionFrames observed);
    void check_run_travel(ControllerOperation& operation, core::PreparedJob& prepared,
                          const core::Envelope& envelope, core::PreflightStart start);
    void on_travel_checked(std::string_view operation_id, core::Program program,
                           core::Result<std::optional<core::ManagedRunEvidence>> result);
    void publish_managed_plan();
    void begin_managed_entry(const machine::StatusObservation& status);
    void begin_managed_finish(const machine::StatusObservation& status);
    void observe_managed_motion(const machine::StatusObservation& status);
    void on_managed_line(const machine::LineEvent& line);
    void complete_managed_position(bool entering, const machine::StatusObservation& status,
                                   const core::PositionFrames& current);
    void advance_managed_motion(ManagedMotion& motion, const machine::StatusObservation& status,
                                const core::PositionFrames& current);
    void send_managed_step(ManagedMotion& motion, machine::ControllerCommand command,
                           const machine::StatusObservation& status);
    void fail_managed_motion(std::string reason);
    void cancel_managed_motion();
    void clear_managed_run();
    void settle_entry_abort(Outcome outcome, std::string reason);
    [[nodiscard]] core::TravelPrecision travel_precision(
        const machine::StatusObservation& status) const;
    [[nodiscard]] Json managed_result() const;
    void start_program(const machine::StatusObservation& status);
    void fail_prepared(std::string reason);
    void on_job_action(machine::JobAction action);
    void save_job_record(core::JobRecord record);
    void update_job();
    [[nodiscard]] Json stop_or_abort(const Request& request, ClientId client);
    [[nodiscard]] Json job_control(const Request& request, ClientId client);
    [[nodiscard]] Json abort_controller(const Request& request, ClientId client);
    [[nodiscard]] Json stop_before_run(const Request& request, ClientId client);
    [[nodiscard]] Json recovery_plan(const Request& request, ClientId client);
    [[nodiscard]] Json recovery_command(const Request& request, ClientId client);
    [[nodiscard]] Json recovery_details() const;
    [[nodiscard]] RecoveryEvidence recovery_evidence(Clock::time_point now) const;
    [[nodiscard]] core::PositionFrames recovery_frames(Clock::time_point now) const;
    [[nodiscard]] bool recovery_ready() const;
    [[nodiscard]] bool recovery_planning_allowed() const;
    void apply_recovery(RecoveryActions actions);
    void dispatch_recovery(AssessRecovery assessment);
    void dispatch_recovery(StageRecovery stage);
    void dispatch_recovery(SaveRecoverySpindle approval);
    void dispatch_recovery(CloseRecovery close);
    void dispatch_recovery(SendRecoveryCommand send);
    void dispatch_recovery(PollRecovery poll);
    void dispatch_recovery(InvalidateRecoveryReference invalidation);
    void dispatch_recovery(StartRecoveryJob handoff);
    void dispatch_recovery(RecoveryResult result);
    [[nodiscard]] bool start_recovered_job(StartRecoveryJob handoff);
    void fail_recovery(std::string reason);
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
    RecoveryWorkflow recovery_;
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
    std::optional<WorkXyOperation> work_xy_;
    std::optional<ProbeOperation> probe_;
    std::uint64_t next_generated_line_ = std::uint64_t{1} << 62;
    std::optional<core::PreparedJob> prepared_;
    std::optional<core::PreflightStart> preflight_start_;
    std::stop_source preflight_stop_{std::nostopstate};
    std::optional<core::ManagedRunOptions> managed_options_;
    std::optional<core::ManagedRunEvidence> managed_run_;
    std::optional<ManagedMotion> managed_motion_;
    std::optional<PendingEntryAbort> pending_entry_abort_;
    std::optional<core::Coordinates> managed_entry_position_;
    std::optional<core::PositionFrames> managed_final_position_;
    bool managed_finish_cancelled_ = false;
    std::optional<machine::ProgramStartProof> first_program_write_;
    std::optional<OffsetObservation> recovery_offset_;
    std::optional<machine::Job> job_;
    std::optional<core::SoftResume> job_soft_resume_;
    std::optional<machine::StatusObservation> status_;
    std::optional<machine::StatusRequestId> poll_;
    std::optional<core::Units> report_units_;
    std::array<std::optional<double>, 3> steps_per_mm_{};
    std::optional<double> arc_tolerance_mm_;
    std::optional<core::ModalState> modes_;
    std::optional<double> tool_length_mm_;
    machine::LineId run_readback_line_{0};
    std::optional<unsigned> alarm_;
    std::optional<bool> homing_enabled_;
    machine::ControllerCapabilities capabilities_;
    machine::SessionState link_ = machine::SessionState::disconnected;
    machine::SessionReason link_reason_ = machine::SessionReason::none;
    Clock::time_point next_poll_;
    Clock::time_point next_reconnect_;
    Clock::time_point next_settings_;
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
    core::Coordinates verified_work_offset_{};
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
    std::string settings_operation_;
    std::optional<SettingsWrite> settings_write_;
    std::optional<unsigned> unresolved_setting_;
    Command job_control_ = Command::status;
    bool settings_pending_ = false;
    bool recovery_reset_requested_ = false;
    bool homed_ = false;
    bool zero_verified_ = false;
    bool job_saving_ = false;
    bool shutting_down_ = false;
    bool needs_reset_ = false;
    bool start_evidence_rejected_ = false;
    boost::asio::thread_pool preflight_worker_{1};
};

}  // namespace sentinel::service

#endif  // SENTINEL_SERVICE_MACHINE_SERVICE_HPP
