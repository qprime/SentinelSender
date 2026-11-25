#ifndef SENTINEL_MACHINE_JOB_HPP
#define SENTINEL_MACHINE_JOB_HPP

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <variant>

#include "sentinel/core/program.hpp"
#include "sentinel/machine/controller_session.hpp"

namespace sentinel::machine {

struct JobStart {
    StatusObservation idle;
    ControllerDialect dialect = ControllerDialect::unknown;
    std::optional<core::Units> report_units;
    core::ModalState modes;
    StatusRequestId first_request{0};
    bool session_ready = false;
    bool operator_requested = false;
    bool setup_verified = false;
    std::size_t replay_prefix = 0;
    bool managed_finish = false;
};

struct SendJobLine {
    LineId line;
    std::string text;
};

struct ObserveJob {
    StatusRequestId request;
};

struct ProgramDrained {
    StatusObservation idle;
};

using JobAction =
    std::variant<SendJobLine, ObserveJob, RealtimeCommand, ProgramDrained, core::JobRecord>;

// Drive the job from one executor. Deliver controller and journal callbacks serially.
class Job {
 public:
    using Clock = std::chrono::steady_clock;
    using ActionHandler = std::function<void(JobAction)>;

    Job(core::Program program, std::chrono::seconds interval, ActionHandler actions);
    [[nodiscard]] bool start(const JobStart& evidence, Clock::time_point now);
    void tick(Clock::time_point now);
    void on_controller(const SessionEvent& event, Clock::time_point now);
    void on_saved(const std::optional<core::Failure>& failure, Clock::time_point now);
    void interrupt_power(Clock::time_point now);
    void complete_managed_finish(core::PositionFrames position);
    void fail_managed_finish(std::string reason);
    void hold(Clock::time_point now);
    void resume(Clock::time_point now);
    void stop(Clock::time_point now);
    void abort();

    [[nodiscard]] const core::JobSnapshot& snapshot() const;

 private:
    void advance(Clock::time_point now);
    void offer_line();
    void request_observation(Clock::time_point now);
    void on_power_event(const SessionEvent& event);
    void power_status(const StatusObservation& event);
    void finish_power(core::PowerHold outcome);
    void checkpoint_failed_during_power(const core::Failure& failure, Clock::time_point now);
    void on_line(const LineEvent& event);
    void on_status(const StatusObservation& event);
    void on_link(const SessionChange& event);
    void on_notice(const SessionNotice& event);
    void accept_line(LineId line_id);
    [[nodiscard]] std::string source_line(LineId line_id) const;
    void record_boundary(const StatusObservation& event);
    void record_hold(const StatusObservation& event);
    void interrupt(core::JobState state, std::string reason, bool request_hold);
    void finish(core::JobState state, std::string reason);
    void save(core::JobRecord record);
    [[nodiscard]] core::JobRecord record(core::JobState state, bool terminal, bool eligible) const;
    [[nodiscard]] bool active() const;
    [[nodiscard]] bool wants_observation() const;

    core::Program program_;
    std::chrono::seconds interval_;
    ActionHandler actions_;
    core::JobSnapshot snapshot_;
    core::ModalState modes_;
    core::PositionFrames position_;
    std::string power_checkpoint_error_;
    std::optional<int> verified_work_system_;
    std::optional<std::size_t> offered_;
    std::optional<StatusRequestId> request_;
    std::optional<core::JobRecord> saving_;
    std::optional<core::JobRecord> deferred_;
    Clock::time_point checkpoint_due_;
    Clock::time_point next_poll_;
    Clock::time_point requested_at_;
    Clock::time_point operation_due_;
    std::uint64_t epoch_ = 0;
    std::uint64_t next_request_ = 0;
    std::uint64_t last_sequence_ = 0;
    std::size_t queued_ = 0;
    std::optional<core::Units> report_units_;
    core::JobState observation_for_ = core::JobState::running;
    bool started_ = false;
    bool setup_verified_ = false;
    bool managed_finish_ = false;
    bool backpressure_ = false;
    bool abort_requested_ = false;
    bool reset_observed_ = false;
};

}  // namespace sentinel::machine

#endif  // SENTINEL_MACHINE_JOB_HPP
