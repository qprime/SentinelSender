#ifndef SENTINEL_SERVICE_RECOVERY_WORKFLOW_HPP
#define SENTINEL_SERVICE_RECOVERY_WORKFLOW_HPP

#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "operation_outcome.hpp"
#include "sentinel/io/journal.hpp"
#include "sentinel/machine/controller_session.hpp"

namespace sentinel::service {

using RecoveryClock = std::chrono::steady_clock;

struct RecoveryEvidence {
    RecoveryClock::time_point now;
    core::PositionFrames position;
    std::uint64_t epoch = 0;
    std::uint64_t setup_revision = 0;
    std::uint64_t latest_home = 0;
    bool setup_verified = false;
    bool idle_ready = false;
    bool controller_and_power_ready = false;
};

enum class RecoveryIntent : std::uint8_t { confirm_setup, position, start_spindle };

struct ConfirmRecoverySetup {
    core::ClearancePath path;
    core::Coordinates start;
};
struct PositionRecovery {};
struct StartRecoverySpindle {};
using RecoveryApproval = std::variant<ConfirmRecoverySetup, PositionRecovery, StartRecoverySpindle>;

struct AssessRecovery {
    std::string operation_id;
    std::string source_run;
    io::RecoverySelection selection;
};

// Tokens are unique for this workflow, including across attempts and reconnects.
struct RecoveryTicket {
    std::uint64_t value;
    friend bool operator==(RecoveryTicket, RecoveryTicket) = default;
};

struct StageRecovery {
    RecoveryTicket ticket;
    std::string run_id;
    io::RecoveryOrigin origin;
};

struct SaveRecoverySpindle {
    RecoveryTicket ticket;
    std::string operation_id;
};

struct CloseRecovery {
    RecoveryTicket ticket;
    core::JobRecord record;
};

struct SendRecoveryCommand {
    machine::LineId line;
    std::uint64_t epoch;
    machine::ControllerCommand command;
};

struct PollRecovery {};
struct InvalidateRecoveryReference {
    bool reset = false;
};

struct StartRecoveryJob {
    RecoveryTicket ticket;
    core::PreparedJob prepared;
    std::string operation_id;
    std::size_t replay_prefix = 0;
    core::ModalState modes;
    std::optional<core::SoftResume> soft;
    machine::StatusObservation idle;
};

struct RecoveryResult {
    std::string operation_id;
    Outcome outcome;
    std::string reason;
    std::string failed_run;
};

using RecoveryAction = std::variant<AssessRecovery, StageRecovery, SaveRecoverySpindle,
                                    CloseRecovery, SendRecoveryCommand, PollRecovery,
                                    InvalidateRecoveryReference, StartRecoveryJob, RecoveryResult>;
using RecoveryActions = std::vector<RecoveryAction>;

// Views borrow data from the workflow until its next mutation.
struct RecoveryPlanView {
    std::string_view id;
    const io::RecoveryCandidate* candidate;
    core::RecoverySettings settings;
    std::optional<core::ClearancePath> path;
    std::optional<double> work_drift_mm;
    bool controller_idle = false;
    bool live_position_verified = false;
    bool offset_matches = false;
};

struct RecoveryRunView {
    std::string_view plan_id;
    std::string_view run_id;
    bool awaiting_spindle = false;
    bool motion_uncertain = false;
};

class RecoveryWorkflow {
 public:
    explicit RecoveryWorkflow(const core::MachineProfile& profile);

    [[nodiscard]] std::optional<core::Failure> check_plan(bool soft) const;
    [[nodiscard]] RecoveryActions assess(std::string operation_id, std::string source_run,
                                         std::size_t checkpoint, bool soft,
                                         const RecoveryEvidence& evidence);
    [[nodiscard]] RecoveryActions assessed(std::string_view operation_id,
                                           core::Result<io::RecoveryCandidate> result,
                                           bool machine_free,
                                           Outcome failure_outcome = Outcome::failed);
    [[nodiscard]] core::Result<RecoveryApproval> approve(RecoveryIntent intent,
                                                         std::string_view plan_id,
                                                         const RecoveryEvidence& evidence) const;
    [[nodiscard]] RecoveryActions accept(const RecoveryApproval& approval, std::string operation_id,
                                         const RecoveryEvidence& evidence);

    [[nodiscard]] RecoveryActions staged(RecoveryTicket ticket,
                                         core::Result<core::PreparedJob> result,
                                         const RecoveryEvidence& evidence);
    [[nodiscard]] RecoveryActions spindle_saved(RecoveryTicket ticket, io::WriteResult failure,
                                                const RecoveryEvidence& evidence);
    [[nodiscard]] RecoveryActions closed(RecoveryTicket ticket, io::WriteResult failure);
    [[nodiscard]] RecoveryActions job_started(RecoveryTicket ticket, bool started);
    [[nodiscard]] RecoveryActions line(const machine::LineEvent& line,
                                       machine::StatusRequestId next_status,
                                       RecoveryClock::time_point now);
    void modes(const machine::ModesObservation& observation);
    [[nodiscard]] RecoveryActions status(const machine::StatusObservation& status,
                                         const RecoveryEvidence& evidence);
    [[nodiscard]] RecoveryActions tick(const RecoveryEvidence& evidence);
    [[nodiscard]] RecoveryActions interrupt(std::string reason);

    [[nodiscard]] bool active() const;
    [[nodiscard]] std::optional<RecoveryRunView> run() const;
    [[nodiscard]] std::optional<RecoveryPlanView> plan(const RecoveryEvidence& evidence) const;

 private:
    enum class Step : std::uint8_t {
        check_modes,
        context,
        raise,
        traverse,
        spindle,
        approach,
        restore
    };
    enum class JournalStep : std::uint8_t { stage, spindle_approval, close };

    struct Configuration {
        core::Envelope envelope;
        core::RecoverySettings settings;
    };
    struct Assessment {
        std::string operation_id;
        std::uint64_t home_after = 0;
    };
    struct Setup {
        std::string approval;
        std::uint64_t revision = 0;
        std::uint64_t epoch = 0;
        ConfirmRecoverySetup verified;
    };
    struct Plan {
        std::string id;
        io::RecoveryCandidate candidate;
        std::uint64_t home_after = 0;
        std::optional<Setup> setup;
    };
    struct PendingJournal {
        JournalStep step;
        RecoveryTicket ticket;
    };
    struct ReadbackFloor {
        machine::StatusRequestId request;
        RecoveryClock::time_point acknowledged_at;
    };
    struct PendingController {
        Step step;
        machine::LineId line;
        std::uint64_t epoch = 0;
        RecoveryClock::time_point deadline;
        std::optional<ReadbackFloor> proof_after;
        std::optional<core::ModalState> modes;
    };
    struct AtClearance {
        RecoveryClock::time_point deadline;
    };
    struct Warmup {
        RecoveryClock::time_point ready_at;
    };
    struct Handoff {
        RecoveryTicket ticket;
    };
    using Wait = std::variant<PendingJournal, PendingController, AtClearance, Warmup, Handoff>;

    struct Attempt {
        std::string run_id;
        std::string operation_id;
        Wait wait;
        std::optional<core::PreparedJob> prepared = std::nullopt;
        std::string failure;
        bool may_have_moved = false;
    };

    [[nodiscard]] core::Result<RecoveryApproval> approve_setup(
        const Plan& plan, const RecoveryEvidence& evidence) const;
    [[nodiscard]] bool matches_offset(const core::PositionFrames& position) const;
    [[nodiscard]] bool at(const RecoveryEvidence& evidence, const core::Coordinates& target) const;
    [[nodiscard]] bool setup_current(const RecoveryEvidence& evidence) const;
    [[nodiscard]] bool pending(JournalStep step, RecoveryTicket ticket) const;
    [[nodiscard]] static bool motion_uncertain(const Attempt& attempt);
    [[nodiscard]] RecoveryActions send(Step step, const RecoveryEvidence& evidence,
                                       machine::ControllerCommand command,
                                       RecoveryClock::duration move_time = {});
    [[nodiscard]] RecoveryActions move(Step step, machine::RecoveryAxes axes,
                                       const core::Coordinates& target,
                                       const RecoveryEvidence& evidence);
    [[nodiscard]] RecoveryActions verify_context(const PendingController& pending,
                                                 const RecoveryEvidence& evidence);
    [[nodiscard]] RecoveryActions at_clearance(const RecoveryEvidence& evidence);
    [[nodiscard]] RecoveryActions handoff(const machine::StatusObservation& status);
    [[nodiscard]] CloseRecovery close_run();
    [[nodiscard]] RecoveryActions finish_failure(io::WriteResult failure);

    std::optional<Configuration> configuration_;
    std::optional<Assessment> assessment_;
    std::optional<Plan> plan_;
    std::optional<Attempt> attempt_;
    std::uint64_t next_ticket_ = 1;
    std::uint64_t next_line_ = std::numeric_limits<std::uint64_t>::max() - 1;
};

}  // namespace sentinel::service

#endif  // SENTINEL_SERVICE_RECOVERY_WORKFLOW_HPP
