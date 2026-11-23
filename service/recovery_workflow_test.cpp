#include "recovery_workflow.hpp"

#include <utility>

#include <catch2/catch_test_macros.hpp>

#include "sentinel/machine/job.hpp"

namespace sentinel::service {
namespace {

using namespace std::chrono_literals;
using machine::ControllerState;
using machine::LineResult;

constexpr auto kEpoch = 7U;
constexpr auto kWarmup = 250ms;
constexpr auto kReplayPrefix = 1U;
constexpr auto kNextSourceLine = 4U;
constexpr auto kSpindleRpm = 9000.0;
constexpr auto kTravelMm = 20.0;
constexpr auto kTraverseFeed = 500.0;
constexpr auto kApproachFeed = 120.0;
constexpr auto kToleranceMm = 0.05;
constexpr core::SoftResume kSoftResume{50, 4};
constexpr std::string_view kPlanId = "plan";
constexpr std::string_view kRunId = "recovered-run";
constexpr std::string_view kSpindleOperation = "spindle-operation";
constexpr std::string_view kFirstReplayLine = "G1X4";
constexpr core::Coordinates kStart{0, 0, -5, std::nullopt};
constexpr core::Coordinates kRaised{0, 0, -2, std::nullopt};
constexpr core::Coordinates kClearance{3, 0, -2, std::nullopt};
constexpr core::Coordinates kCheckpoint{3, 0, -6, std::nullopt};

core::MachineProfile profile() {
    core::MachineProfile machine;
    machine.controller = "grbl";
    machine.envelope = core::Envelope{{-kTravelMm, -kTravelMm, -kTravelMm, std::nullopt},
                                      {kTravelMm, kTravelMm, 0, std::nullopt}};
    machine.envelope_verified = true;
    machine.recovery =
        core::RecoverySettings{3, kTraverseFeed, kApproachFeed, kToleranceMm, kWarmup, kSoftResume};
    return machine;
}

core::PositionFrames position(const core::Coordinates& machine) {
    return core::resolve_frames({machine, std::nullopt, kStart, false}, true);
}

core::ModalState saved_modes() {
    core::ModalState modes;
    core::apply_program_modes(modes, "G21G90G17G94G54M3S9000G1F100");
    return modes;
}

io::RecoveryCandidate candidate() {
    const core::JobRecord record{
        {core::JobState::draining, {kReplayPrefix, kReplayPrefix, kReplayPrefix, 2}, {}},
        kEpoch - 1,
        position(kCheckpoint),
        saved_modes(),
        true,
        false};
    return {"source-run",    "sha256:fixture", {1, record, kNextSourceLine}, 2,
            kNextSourceLine, kSoftResume};
}

core::PreparedJob prepared(std::string run_id = std::string(kRunId)) {
    auto parsed = core::parse_program("(header)\nG21G90G17G94G54M3S9000G1X3F100\n\nG1X4\n",
                                      machine::SessionOptions::kDefaultLineBytes);
    return {std::move(run_id),
            {},
            {},
            candidate().file_hash,
            std::get<core::Program>(std::move(parsed))};
}

template <typename Action>
Action only(RecoveryActions actions) {
    REQUIRE(actions.size() == 1);
    REQUIRE(std::holds_alternative<Action>(actions.front()));
    return std::get<Action>(std::move(actions.front()));
}

struct Harness {
    RecoveryWorkflow workflow{profile()};
    RecoveryEvidence evidence{
        RecoveryClock::time_point{} + 1s, position(kStart), kEpoch, 0, 0, false, true, true};
    machine::StatusRequestId next_status{1};
    std::uint64_t sequence = 1;

    void plan() {
        const auto assessment = only<AssessRecovery>(
            workflow.assess(std::string(kPlanId), "source-run", 0, true, evidence));
        REQUIRE(only<RecoveryResult>(workflow.assessed(assessment.operation_id, candidate(), true))
                    .outcome == Outcome::completed);
        evidence.latest_home = ++evidence.setup_revision;
        evidence.setup_verified = true;
        const auto setup = accept(RecoveryIntent::confirm_setup, "setup");
        REQUIRE(only<RecoveryResult>(setup).outcome == Outcome::completed);
    }

    RecoveryActions accept(RecoveryIntent intent, std::string operation_id) {
        const auto result = workflow.approve(intent, kPlanId, evidence);
        REQUIRE(std::holds_alternative<RecoveryApproval>(result));
        return workflow.accept(std::get<RecoveryApproval>(result), std::move(operation_id),
                               evidence);
    }

    StageRecovery stage() {
        plan();
        return only<StageRecovery>(accept(RecoveryIntent::position, std::string(kRunId)));
    }

    SendRecoveryCommand check_modes() {
        const auto staging = stage();
        return only<SendRecoveryCommand>(
            workflow.staged(staging.ticket, prepared(staging.run_id), evidence));
    }

    machine::StatusObservation observe(const core::Coordinates& machine) {
        evidence.now += 1ms;
        evidence.position = position(machine);
        const machine::ReportedPosition reported{machine.x_mm, machine.y_mm, machine.z_mm,
                                                 std::nullopt};
        machine::StatusReport report;
        report.state = ControllerState::idle;
        report.machine_position = reported;
        report.work_offset =
            machine::ReportedPosition{kStart.x_mm, kStart.y_mm, kStart.z_mm, std::nullopt};
        const auto request = next_status;
        ++next_status.value;
        return {evidence.epoch,
                sequence++,
                evidence.now,
                request,
                machine::PositionEvidence::reported,
                std::move(report)};
    }

    RecoveryActions ack(const SendRecoveryCommand& command) {
        return workflow.line({command.epoch, command.line, LineResult::acknowledged, std::nullopt},
                             next_status, evidence.now);
    }

    RecoveryActions settle(const SendRecoveryCommand& command, const core::Coordinates& machine) {
        static_cast<void>(only<PollRecovery>(ack(command)));
        const auto observation = observe(machine);
        return workflow.status(observation, evidence);
    }

    SendRecoveryCommand raise() {
        const auto read = check_modes();
        workflow.modes({read.epoch, read.line, saved_modes()});
        const auto context = only<SendRecoveryCommand>(settle(read, kStart));
        return only<SendRecoveryCommand>(settle(context, kStart));
    }

    SaveRecoverySpindle approve_spindle() {
        const auto raising = raise();
        const auto traverse = only<SendRecoveryCommand>(settle(raising, kRaised));
        const auto result = only<RecoveryResult>(settle(traverse, kClearance));
        REQUIRE(result.operation_id == kRunId);
        REQUIRE(result.outcome == Outcome::completed);
        return only<SaveRecoverySpindle>(
            accept(RecoveryIntent::start_spindle, std::string(kSpindleOperation)));
    }

    StartRecoveryJob reach_handoff() {
        const auto approval = approve_spindle();
        const auto spindle = only<SendRecoveryCommand>(
            workflow.spindle_saved(approval.ticket, std::nullopt, evidence));
        REQUIRE(std::get<machine::RecoverySpindle>(spindle.command).rpm == kSpindleRpm);
        REQUIRE(settle(spindle, kClearance).empty());
        REQUIRE(workflow.tick(evidence).empty());
        evidence.now += kWarmup;
        const auto approach = only<SendRecoveryCommand>(workflow.tick(evidence));
        const auto restore = only<SendRecoveryCommand>(settle(approach, kCheckpoint));
        return only<StartRecoveryJob>(settle(restore, kCheckpoint));
    }
};

TEST_CASE("Recovery step requires matched modes and fresh status requested after acknowledgment",
          "[recovery]") {
    Harness rig;
    const auto read = rig.check_modes();
    auto before_ack = rig.observe(kStart);
    CHECK(rig.workflow.status(before_ack, rig.evidence).empty());

    rig.workflow.modes({read.epoch, read.line, saved_modes()});
    static_cast<void>(only<PollRecovery>(rig.ack(read)));
    CHECK(rig.workflow.status(before_ack, rig.evidence).empty());

    auto observation = rig.observe(kStart);
    observation.observed_at = before_ack.observed_at - 1ms;
    CHECK(rig.workflow.status(observation, rig.evidence).empty());
    observation = rig.observe(kStart);
    observation.epoch = kEpoch - 1;
    CHECK(rig.workflow.status(observation, rig.evidence).empty());
    observation = rig.observe(kStart);
    rig.evidence.idle_ready = false;
    CHECK(rig.workflow.status(observation, rig.evidence).empty());

    rig.evidence.idle_ready = true;
    const auto context = only<SendRecoveryCommand>(rig.workflow.status(observation, rig.evidence));
    CHECK(std::holds_alternative<machine::RecoveryContext>(context.command));
    CHECK(context.line != read.line);
    CHECK(rig.ack(read).empty());
    CHECK(rig.workflow.status(observation, rig.evidence).empty());
}

TEST_CASE("Recovery does not accept a modal readback for a different line or epoch", "[recovery]") {
    Harness rig;
    const auto read = rig.check_modes();
    rig.workflow.modes({read.epoch, machine::LineId{read.line.value - 1}, saved_modes()});
    rig.workflow.modes({read.epoch - 1, read.line, saved_modes()});
    const auto close = only<CloseRecovery>(rig.settle(read, kStart));
    CHECK(close.record.snapshot.reason.find("active work system") != std::string::npos);
    CHECK(close.record.terminal);
}

TEST_CASE("A reconnect during recovery positioning retires the pending controller step",
          "[recovery]") {
    Harness rig;
    const auto raising = rig.raise();
    const auto interrupted =
        rig.workflow.interrupt("controller connection changed during recovery");
    REQUIRE(interrupted.size() == 2);
    CHECK(std::get<InvalidateRecoveryReference>(interrupted.front()).reset);
    const auto& close = std::get<CloseRecovery>(interrupted.back());
    ++rig.evidence.epoch;
    CHECK(rig.ack(raising).empty());
    const auto observed = rig.observe(kRaised);
    CHECK(rig.workflow.status(observed, rig.evidence).empty());
    CHECK(rig.workflow.active());
    const auto failed = only<RecoveryResult>(rig.workflow.closed(close.ticket, std::nullopt));
    CHECK(failed.operation_id == kRunId);
    CHECK(failed.outcome == Outcome::failed);
    CHECK_FALSE(rig.workflow.active());
}

TEST_CASE("A late successful staging write after interruption only closes the durable run",
          "[recovery]") {
    Harness rig;
    const auto staging = rig.stage();
    CHECK(rig.workflow.staged({staging.ticket.value + 1}, prepared(), rig.evidence).empty());
    CHECK(rig.workflow.interrupt("operator stopped during staging").empty());
    CHECK(rig.workflow.interrupt("later link failure").empty());
    CHECK(rig.workflow.active());

    const auto close =
        only<CloseRecovery>(rig.workflow.staged(staging.ticket, prepared(), rig.evidence));
    CHECK(close.record.snapshot.reason == "operator stopped during staging");
    CHECK(close.record.snapshot.state == core::JobState::interrupted);
    CHECK(close.record.snapshot.progress.completed == kReplayPrefix);
    CHECK(close.record.terminal);
    CHECK(rig.workflow.active());
    CHECK(rig.workflow.closed(staging.ticket, std::nullopt).empty());

    const auto failed = only<RecoveryResult>(rig.workflow.closed(close.ticket, std::nullopt));
    CHECK(failed.failed_run == kRunId);
    CHECK(failed.operation_id == kRunId);
    CHECK_FALSE(rig.workflow.active());
}

TEST_CASE("A late durable spindle approval after interruption cannot start the spindle or replay",
          "[recovery]") {
    Harness rig;
    const auto approval = rig.approve_spindle();
    CHECK(approval.operation_id == kSpindleOperation);
    static_cast<void>(only<InvalidateRecoveryReference>(
        rig.workflow.interrupt("operator stopped during spindle approval")));
    CHECK(rig.workflow.active());

    const auto close = only<CloseRecovery>(
        rig.workflow.spindle_saved(approval.ticket, std::nullopt, rig.evidence));
    CHECK(close.record.terminal);
    CHECK(close.record.snapshot.reason == "operator stopped during spindle approval");
    CHECK(rig.workflow.spindle_saved(approval.ticket, std::nullopt, rig.evidence).empty());
    const auto failed = only<RecoveryResult>(rig.workflow.closed(close.ticket, std::nullopt));
    CHECK(failed.operation_id == kSpindleOperation);
    CHECK(failed.failed_run == kRunId);
    CHECK_FALSE(rig.workflow.active());
}

struct JobRecorder {
    std::vector<machine::JobAction> actions;

    bool start(StartRecoveryJob handoff, RecoveryClock::time_point now) {
        machine::Job job{
            std::move(handoff.prepared.program), 300s,
            [this](machine::JobAction action) { actions.push_back(std::move(action)); }};
        const machine::JobStart evidence{std::move(handoff.idle),
                                         machine::ControllerDialect::grbl_1_1,
                                         core::Units::mm,
                                         handoff.modes,
                                         machine::StatusRequestId{1},
                                         true,
                                         true,
                                         true,
                                         handoff.replay_prefix};
        return job.start(evidence, now);
    }
};

TEST_CASE("A rejected recovery handoff sends no program lines and closes the run", "[recovery]") {
    Harness rig;
    auto handoff = rig.reach_handoff();
    const auto ticket = handoff.ticket;
    JobRecorder job;
    const auto accepted = job.start(std::move(handoff), rig.evidence.now + 5s);
    REQUIRE_FALSE(accepted);
    CHECK(job.actions.empty());

    const auto failure = rig.workflow.job_started(ticket, accepted);
    REQUIRE(failure.size() == 2);
    CHECK(std::get<InvalidateRecoveryReference>(failure.front()).reset);
    const auto& close = std::get<CloseRecovery>(failure.back());
    CHECK(close.record.snapshot.state == core::JobState::interrupted);
    CHECK(close.record.terminal);
    CHECK(rig.workflow.active());
    const auto failed = only<RecoveryResult>(rig.workflow.closed(close.ticket, std::nullopt));
    CHECK(failed.operation_id == kSpindleOperation);
    CHECK(failed.failed_run == kRunId);
    CHECK_FALSE(rig.workflow.active());
}

TEST_CASE("A successful recovery handoff presents the run and result ownership before sending",
          "[recovery]") {
    Harness rig;
    auto handoff = rig.reach_handoff();
    const auto ticket = handoff.ticket;
    CHECK(handoff.prepared.id == kRunId);
    CHECK(handoff.operation_id == kSpindleOperation);
    CHECK(handoff.replay_prefix == kReplayPrefix);
    const auto soft = handoff.soft.value_or(core::SoftResume{});
    CHECK(soft.distance_mm == kSoftResume.distance_mm);
    CHECK(soft.feed_percent == kSoftResume.feed_percent);

    JobRecorder job;
    const bool started = job.start(std::move(handoff), rig.evidence.now);
    REQUIRE(started);
    REQUIRE(job.actions.size() == 1);
    const auto& sent = std::get<machine::SendJobLine>(job.actions.front());
    CHECK(sent.line.value == kReplayPrefix + 1);
    CHECK(sent.text == kFirstReplayLine);
    CHECK(rig.workflow.job_started(ticket, true).empty());
    CHECK_FALSE(rig.workflow.active());
}

}  // namespace
}  // namespace sentinel::service
