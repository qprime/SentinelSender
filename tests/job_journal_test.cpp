#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "sentinel/core/program.hpp"
#include "sentinel/io/job_config.hpp"
#include "sentinel/io/journal.hpp"
#include "sentinel/machine/job.hpp"
#include "temporary_directory.hpp"

namespace sentinel::tests {
namespace {

using namespace std::chrono_literals;

using core::JobState;
using machine::ControllerState;
using machine::Job;
using machine::LineEvent;
using machine::LineId;
using machine::LineResult;
using machine::ObserveJob;
using machine::SendJobLine;
using machine::StatusObservation;
using machine::StatusRequestId;
using Json = nlohmann::json;

constexpr std::size_t kLineLimit = 79;
constexpr auto kEpoch = 42U;
constexpr auto kPollingDelay = 250ms;
constexpr std::size_t kFinalSourceLine = 5;
constexpr machine::ReportedPosition kMachinePosition{5, 2, 0, 90};
constexpr machine::ReportedPosition kWorkOffset{4, 2, 0, 30};
constexpr std::string_view kInput = "; header\nG1X1\n\nG1X2\nG1X3\n";

void write(const std::filesystem::path& file, std::string_view content) {
    std::ofstream output(file, std::ios::binary);
    output << content;
    REQUIRE(output.good());
}

Json read(const std::filesystem::path& file) {
    std::ifstream input(file);
    return Json::parse(input);
}

core::ModalState known_modes() {
    core::ModalState modes;
    core::apply_program_modes(modes, "G21G90G17G94G54G1F100M5");
    return modes;
}

struct JournalFixture {
    TemporaryDirectory directory;
    std::filesystem::path source = directory.path() / "toolpath.nc";
    core::JobSettings settings;

    JournalFixture() {
        write(source, kInput);
        settings.journal_root = directory.path() / "nested" / "jobs";
    }
};

struct JobHarness {
    std::vector<machine::JobAction> actions;
    Job::Clock::time_point now;
    std::uint64_t sequence = 1;
    Job job;

    explicit JobHarness(core::Program program, std::chrono::seconds interval = 0s)
        : job(std::move(program), interval,
              [this](machine::JobAction action) { actions.push_back(std::move(action)); }) {}

    JobHarness() : JobHarness(std::get<core::Program>(core::parse_program(kInput, kLineLimit))) {}

    StatusObservation status(ControllerState state, std::optional<StatusRequestId> request,
                             bool position = true) {
        machine::StatusReport report;
        report.state = state;
        if (position) {
            report.machine_position = kMachinePosition;
            report.work_offset = kWorkOffset;
        }
        const auto evidence =
            position ? machine::PositionEvidence::reported : machine::PositionEvidence::unknown;
        return {kEpoch, sequence++, now, request, evidence, std::move(report)};
    }

    void start(bool offset = true) {
        auto idle = status(ControllerState::idle, std::nullopt);
        if (!offset) {
            idle.report.work_offset.reset();
        }
        const machine::JobStart evidence{std::move(idle),
                                         machine::ControllerDialect::grbl_1_1,
                                         core::Units::mm,
                                         known_modes(),
                                         StatusRequestId{100},
                                         true,
                                         true,
                                         true};
        const auto started = job.start(evidence, now);
        REQUIRE(started);
    }

    void line(std::size_t number, LineResult result) {
        job.on_controller(LineEvent{kEpoch, LineId{number}, result, std::nullopt}, now);
    }

    void accept(std::size_t number) {
        CHECK(std::get<SendJobLine>(actions.back()).line == LineId{number});
        line(number, LineResult::queued);
        line(number, LineResult::transmitted);
        line(number, LineResult::acknowledged);
    }

    void response(ControllerState state, bool position = true,
                  std::optional<unsigned> substate = std::nullopt) {
        const auto current = std::get<ObserveJob>(actions.back());
        auto event = status(state, current.request, position);
        event.report.substate = substate;
        job.on_controller(event, now);
    }
};

core::JobRecord checkpoint(std::size_t line, std::size_t source_line) {
    const core::Coordinates machine{5, 2, 0, std::nullopt};
    const core::Coordinates offset{4, 2, 0, std::nullopt};
    return {{JobState::draining, {line, line, line, source_line}, {}},
            kEpoch,
            core::resolve_frames({machine, std::nullopt, offset, false}, true),
            known_modes(),
            true,
            false};
}

TEST_CASE("A job waits for correlated fresh Idle after the final acknowledgment") {
    JobHarness rig;
    rig.start();
    rig.accept(1);
    rig.accept(2);
    rig.accept(3);
    CHECK(rig.job.snapshot().progress.transmitted == 3);
    CHECK(rig.job.snapshot().progress.accepted == 3);
    CHECK(rig.job.snapshot().progress.completed == 0);
    rig.job.on_controller(rig.status(ControllerState::idle, std::nullopt), rig.now);
    CHECK(rig.job.snapshot().state == JobState::draining);
    rig.response(ControllerState::run);
    CHECK(rig.job.snapshot().progress.completed == 0);
    rig.now += kPollingDelay;
    rig.job.tick(rig.now);
    rig.response(ControllerState::idle);
    const auto saved = std::get<core::JobRecord>(rig.actions.back());
    CHECK(saved.snapshot.state == JobState::completed);
    CHECK(saved.snapshot.progress.completed == 3);
    CHECK(saved.snapshot.progress.source_line == 5);
    CHECK(rig.job.snapshot().state == JobState::finalizing);
    rig.job.on_saved(std::nullopt, rig.now);
    CHECK(rig.job.snapshot().state == JobState::completed);
}

TEST_CASE("Unknown positions record progress and leave a checkpoint ineligible") {
    auto program = std::get<core::Program>(core::parse_program(kInput, kLineLimit));
    JobHarness rig(std::move(program), 1s);
    rig.start();
    rig.line(1, LineResult::queued);
    rig.line(1, LineResult::transmitted);
    rig.line(2, LineResult::backpressure);
    rig.now += 1s;
    rig.job.tick(rig.now);
    rig.line(1, LineResult::acknowledged);
    rig.response(ControllerState::idle, false);
    const auto saved = std::get<core::JobRecord>(rig.actions.back());
    CHECK(saved.snapshot.progress.completed == 1);
    CHECK(saved.snapshot.progress.source_line == 2);
    CHECK_FALSE(saved.position.verified);
    CHECK_FALSE(saved.resume_eligible);
    rig.job.on_saved(core::Failure{"no space", std::make_error_code(std::errc::no_space_on_device)},
                     rig.now);
    CHECK(rig.job.snapshot().state == JobState::failed);
    CHECK(std::get<machine::RealtimeCommand>(rig.actions.back()) == machine::RealtimeCommand::hold);
}

auto frame_values(const std::optional<core::Coordinates>& frame) {
    const auto point = frame.value_or(core::Coordinates{});
    return std::tuple{frame.has_value(), point.x_mm, point.y_mm, point.z_mm, point.a};
}

void drain_first_line(JobHarness& rig) {
    rig.line(1, LineResult::queued);
    rig.line(1, LineResult::transmitted);
    rig.line(2, LineResult::backpressure);
    rig.now += 1s;
    rig.job.tick(rig.now);
    rig.line(1, LineResult::acknowledged);
}

void idle_without_offset(JobHarness& rig, bool position = true) {
    const auto request = std::get<ObserveJob>(rig.actions.back()).request;
    auto idle = rig.status(ControllerState::idle, request, position);
    idle.report.work_offset.reset();
    rig.job.on_controller(idle, rig.now);
}

void check_cached_checkpoint_frame(const core::JobRecord& saved, bool eligible) {
    CHECK(saved.position.verified == eligible);
    CHECK(saved.resume_eligible == eligible);
    if (eligible) {
        CHECK(frame_values(saved.position.offset) == std::tuple{true, 4, 2, 0, 30});
        CHECK(frame_values(saved.position.work) == std::tuple{true, 1, 0, 0, 60});
    }
}

TEST_CASE("Periodic checkpoints retain only correlated work offsets in the current context") {
    auto program = std::get<core::Program>(core::parse_program(kInput, kLineLimit));
    JobHarness rig(std::move(program), 1s);
    rig.start(false);
    drain_first_line(rig);
    const auto request = std::get<ObserveJob>(rig.actions.back()).request;
    auto running = rig.status(ControllerState::run, request);
    bool eligible = false;
    bool boundary_position = true;
    SECTION("correlated offset before Idle") { eligible = true; }
    SECTION("no offset") { running.report.work_offset.reset(); }
    SECTION("unsolicited report") { running.request.reset(); }
    SECTION("different request") { running.request = StatusRequestId{0}; }
    SECTION("previous epoch") { running.epoch = kEpoch - 1; }
    SECTION("old sequence") { running.sequence = 1; }
    SECTION("before request") { running.observed_at = rig.now - 1ms; }
    SECTION("missing boundary position") { boundary_position = false; }
    rig.job.on_controller(running, rig.now);
    CHECK(rig.job.snapshot().progress.completed == 0);
    rig.now += kPollingDelay;
    rig.job.tick(rig.now);
    idle_without_offset(rig, boundary_position);
    const auto saved = std::get<core::JobRecord>(rig.actions.back());
    CHECK(saved.snapshot.progress.completed == 1);
    check_cached_checkpoint_frame(saved, eligible);
}

TEST_CASE("A hold retains the offset without claiming a completed position") {
    auto program = std::get<core::Program>(core::parse_program(kInput, kLineLimit));
    JobHarness rig(std::move(program), 1s);
    rig.start(false);
    rig.line(1, LineResult::queued);
    rig.line(1, LineResult::transmitted);
    rig.line(2, LineResult::backpressure);
    rig.job.hold(rig.now);
    rig.response(ControllerState::hold, true, 0);
    const auto held = std::get<core::JobRecord>(rig.actions.back());
    CHECK_FALSE(held.position.machine);
    CHECK_FALSE(held.position.work);
    CHECK_FALSE(held.position.verified);
    CHECK_FALSE(held.resume_eligible);
    CHECK(held.snapshot.progress.completed == 0);
    CHECK(frame_values(held.position.offset) == std::tuple{true, 4, 2, 0, 30});
    rig.job.on_saved(std::nullopt, rig.now);
    rig.now += kPollingDelay;
    rig.job.resume(rig.now);
    const auto request = std::get<ObserveJob>(rig.actions.back()).request;
    auto running = rig.status(ControllerState::run, request);
    running.report.work_offset.reset();
    rig.job.on_controller(running, rig.now);
    rig.job.on_saved(std::nullopt, rig.now);
    rig.line(2, LineResult::backpressure);
    rig.now += 1s;
    rig.job.tick(rig.now);
    rig.line(1, LineResult::acknowledged);
    idle_without_offset(rig);
    const auto saved = std::get<core::JobRecord>(rig.actions.back());
    CHECK(saved.resume_eligible);
    CHECK(frame_values(saved.position.work) == std::tuple{true, 1, 0, 0, 60});
}

TEST_CASE("An offset from a previous observation phase cannot establish a checkpoint frame") {
    auto program = std::get<core::Program>(core::parse_program(kInput, kLineLimit));
    JobHarness rig(std::move(program), 1s);
    rig.start(false);
    drain_first_line(rig);
    const auto request = std::get<ObserveJob>(rig.actions.back()).request;
    rig.job.hold(rig.now);
    rig.job.on_controller(rig.status(ControllerState::run, request), rig.now);
    rig.now += kPollingDelay;
    rig.job.tick(rig.now);
    const auto hold_request = std::get<ObserveJob>(rig.actions.back()).request;
    auto held_status = rig.status(ControllerState::hold, hold_request);
    held_status.report.substate = 0;
    held_status.report.work_offset.reset();
    rig.job.on_controller(held_status, rig.now);
    const auto held = std::get<core::JobRecord>(rig.actions.back());
    CHECK_FALSE(held.position.offset);
    CHECK_FALSE(held.position.verified);
    CHECK_FALSE(held.resume_eligible);
}

TEST_CASE("Changing away from the verified work system permanently invalidates the job setup") {
    auto program = std::get<core::Program>(core::parse_program("G55\nG54\nG1X1\n", kLineLimit));
    JobHarness rig(std::move(program), 1s);
    rig.start();
    rig.accept(1);
    rig.line(2, LineResult::queued);
    rig.line(2, LineResult::transmitted);
    rig.line(3, LineResult::backpressure);
    rig.now += 1s;
    rig.job.tick(rig.now);
    rig.line(2, LineResult::acknowledged);
    rig.response(ControllerState::idle);
    const auto saved = std::get<core::JobRecord>(rig.actions.back());
    CHECK(saved.snapshot.progress.completed == 2);
    CHECK_FALSE(saved.position.verified);
    CHECK_FALSE(saved.resume_eligible);
}

TEST_CASE("Controller rejection, alarm, and unconfirmed completion produce distinct results") {
    JobHarness rig;
    rig.start();
    JobState outcome = JobState::uncertain;
    SECTION("line rejection") {
        rig.line(1, LineResult::queued);
        rig.line(1, LineResult::transmitted);
        rig.line(1, LineResult::rejected);
        outcome = JobState::failed;
    }
    SECTION("alarm") {
        rig.job.on_controller(machine::Alarm{1}, rig.now);
        outcome = JobState::interrupted;
    }
    SECTION("uncorrelated status does not establish completion") {
        rig.accept(1);
        rig.accept(2);
        rig.accept(3);
        rig.now += 4s;
        rig.job.tick(rig.now);
    }
    SECTION("a reboot banner confirms an operator abort") {
        rig.job.abort();
        rig.line(1, LineResult::cancelled);
        rig.job.on_controller(machine::Startup{"Grbl"}, rig.now);
        rig.job.on_controller(machine::SessionChange{kEpoch,
                                                     machine::SessionState::faulted,
                                                     machine::SessionReason::controller_reset,
                                                     {}},
                              rig.now);
        outcome = JobState::aborted;
    }
    const auto saved = std::get<core::JobRecord>(rig.actions.back());
    CHECK(saved.terminal);
    CHECK_FALSE(saved.resume_eligible);
    CHECK(saved.snapshot.progress.completed == 0);
    rig.job.on_saved(std::nullopt, rig.now);
    CHECK(rig.job.snapshot().state == outcome);
}

TEST_CASE("Hold and stop distinguish deceleration from a retained held queue") {
    JobHarness rig;
    rig.start();
    rig.line(1, LineResult::queued);
    rig.line(1, LineResult::transmitted);
    rig.job.hold(rig.now);
    rig.response(ControllerState::hold, true, 1);
    CHECK(rig.job.snapshot().state == JobState::hold_requested);
    rig.now += kPollingDelay;
    rig.job.tick(rig.now);
    rig.response(ControllerState::hold, true, 0);
    CHECK(rig.job.snapshot().state == JobState::held);
    const auto held = std::get<core::JobRecord>(rig.actions.back());
    CHECK_FALSE(held.resume_eligible);
    rig.job.on_saved(std::nullopt, rig.now);

    rig.now += kPollingDelay;
    rig.job.stop(rig.now);
    rig.response(ControllerState::hold, true, 0);
    const auto stop = std::get<core::JobRecord>(rig.actions.back());
    CHECK(stop.snapshot.state == JobState::uncertain);
    CHECK(stop.terminal);
}

TEST_CASE("UPS interruption remains terminal when USB GRBL reports Idle") {
    JobHarness rig;
    rig.start();
    rig.accept(1);
    rig.job.interrupt_power(rig.now);
    CHECK(rig.job.snapshot().state == JobState::power_interrupting);
    CHECK(std::get<machine::RealtimeCommand>(rig.actions.at(rig.actions.size() - 2)) ==
          machine::RealtimeCommand::hold);
    rig.response(ControllerState::idle, true);
    const auto saved = std::get<core::JobRecord>(rig.actions.back());
    CHECK(saved.snapshot.power_hold == core::PowerHold::idle_reported);
    CHECK(saved.snapshot.progress.completed == 0);
    CHECK_FALSE(saved.resume_eligible);
    CHECK_FALSE(saved.position.verified);
    rig.job.on_saved(std::nullopt, rig.now);
    CHECK(rig.job.snapshot().state == JobState::interrupted);
}

TEST_CASE("UPS interruption distinguishes a confirmed hold, missing controller, and deadline") {
    JobHarness rig;
    rig.start();
    rig.job.interrupt_power(rig.now);
    auto expected = core::PowerHold::unconfirmed;
    SECTION("hold") {
        rig.response(ControllerState::hold, false, 0);
        expected = core::PowerHold::confirmed;
    }
    SECTION("connection loss") {
        rig.job.on_controller(
            machine::SessionChange{
                kEpoch, machine::SessionState::disconnected, machine::SessionReason::io_error, {}},
            rig.now);
        expected = core::PowerHold::controller_unavailable;
    }
    SECTION("timeout with no response") {
        rig.job.stop(rig.now);
        rig.now += 2s;
        rig.job.tick(rig.now);
    }
    const auto saved = std::get<core::JobRecord>(rig.actions.back());
    CHECK(saved.snapshot.power_hold == expected);
    CHECK(saved.terminal);
    CHECK_FALSE(saved.resume_eligible);
}

TEST_CASE("A failing checkpoint write cannot suppress the power hold or terminal attempt") {
    auto program = std::get<core::Program>(core::parse_program(kInput, kLineLimit));
    JobHarness rig(std::move(program), 1s);
    rig.start();
    rig.line(1, LineResult::queued);
    rig.line(1, LineResult::transmitted);
    rig.line(2, LineResult::backpressure);
    rig.now += 1s;
    rig.job.tick(rig.now);
    rig.line(1, LineResult::acknowledged);
    rig.response(ControllerState::idle);
    CHECK(std::get<core::JobRecord>(rig.actions.back()).resume_eligible);
    rig.job.interrupt_power(rig.now);
    rig.response(ControllerState::hold, false, 0);
    rig.job.on_saved(core::Failure{"checkpoint write failed", {}}, rig.now);
    const auto saved = std::get<core::JobRecord>(rig.actions.back());
    CHECK(saved.snapshot.power_hold == core::PowerHold::confirmed);
    CHECK(saved.snapshot.progress.completed == 1);
    CHECK_FALSE(saved.resume_eligible);
    CHECK(saved.snapshot.reason.find("Previous checkpoint publication failed") !=
          std::string::npos);
}

TEST_CASE("The power interruption journal preserves the previous eligible checkpoint") {
    JournalFixture fixture;
    fixture.settings.retained_records = 1;
    io::Journal journal(fixture.settings);
    const auto prepared =
        std::get<core::PreparedJob>(journal.prepare("power-cut", fixture.source, kLineLimit));
    REQUIRE_FALSE(journal.append(checkpoint(1, 2)));
    const core::JobRecord interrupted{
        {JobState::interrupted, {2, 1, 1, 2}, "UPS power interruption", core::PowerHold::confirmed},
        kEpoch,
        {},
        known_modes(),
        false,
        true};
    REQUIRE_FALSE(journal.append(interrupted));
    const auto run = std::get<io::JournalInspection>(journal.inspect(prepared.id));
    REQUIRE(run.checkpoints.size() == 1);
    CHECK(run.checkpoints.front().sequence == 1);
    CHECK(run.status == "interrupted");
    const auto metadata = read(prepared.staged.parent_path() / "job.json");
    const auto terminal_path =
        prepared.staged.parent_path() / metadata.at("latest_record").get<std::string>();
    CHECK(read(terminal_path).at("power_hold") == "confirmed");
}

TEST_CASE("Journal stages the original file and scans backward through durable checkpoints") {
    JournalFixture fixture;
    fixture.settings.retained_records = 1;
    io::Journal journal(fixture.settings);
    const auto prepared =
        std::get<core::PreparedJob>(journal.prepare("run1", fixture.source, kLineLimit));
    const auto metadata_path = prepared.staged.parent_path() / "job.json";
    CHECK(prepared.program.lines.at(1).source_line == 4);
    CHECK(read(metadata_path).at("file_hash") == prepared.file_hash);
    CHECK(read(metadata_path).at("total_lines") == 3);
    CHECK(
        std::holds_alternative<core::Failure>(journal.prepare("run1", fixture.source, kLineLimit)));

    REQUIRE_FALSE(journal.append(checkpoint(1, 2)));
    const auto first_record = read(metadata_path).at("last_checkpoint").get<std::string>();
    auto ineligible = checkpoint(2, 4);
    ineligible.position = {};
    ineligible.resume_eligible = false;
    REQUIRE_FALSE(journal.append(ineligible));
    const auto expired = read(metadata_path).at("latest_record").get<std::string>();
    REQUIRE_FALSE(journal.append(ineligible));
    CHECK_FALSE(std::filesystem::exists(metadata_path.parent_path() / expired));
    CHECK(std::filesystem::exists(metadata_path.parent_path() / first_record));

    auto metadata = read(metadata_path);
    metadata.erase("latest_record");
    metadata.erase("last_checkpoint");
    write(metadata_path, metadata.dump());
    const auto saved =
        std::get<io::JournalInspection>(io::Journal(fixture.settings).inspect("run1"));
    REQUIRE(saved.checkpoints.size() == 1);
    CHECK(saved.checkpoints.at(0).record.snapshot.progress.source_line == 2);
    write(prepared.staged, "G0X0");
    CHECK(std::holds_alternative<core::Failure>(journal.inspect("run1")));
}

TEST_CASE("Incomplete journal publication preserves the last durable recovery boundary") {
    JournalFixture fixture;
    std::string fail_file;
    io::Journal journal(
        fixture.settings,
        [&fail_file](const std::filesystem::path& path, std::string_view bytes) -> io::WriteResult {
            if (path.filename().string().starts_with(fail_file) && !fail_file.empty()) {
                return core::Failure{"injected disk full",
                                     std::make_error_code(std::errc::no_space_on_device)};
            }
            return io::publish_file(path, bytes);
        });
    const auto prepared =
        std::get<core::PreparedJob>(journal.prepare("run2", fixture.source, kLineLimit));
    const auto metadata_path = prepared.staged.parent_path() / "job.json";
    REQUIRE_FALSE(journal.append(checkpoint(1, 2)));
    const auto before = read(metadata_path);
    fail_file = "checkpoint_";
    const auto failed = journal.append(checkpoint(2, 4));
    REQUIRE(failed.has_value());
    CHECK(failed.value_or(core::Failure{}).error == std::errc::no_space_on_device);
    CHECK(read(metadata_path) == before);
}

void point_checkpoint_at_blank_line(const std::filesystem::path& directory, std::size_t sequence) {
    constexpr std::size_t kBlankSourceLine = 3;
    for (const auto& file : std::filesystem::directory_iterator(directory)) {
        if (!file.path().filename().string().starts_with("checkpoint_")) {
            continue;
        }
        auto record = read(file.path());
        if (record.at("sequence") == sequence) {
            record["source_line"] = kBlankSourceLine;
            write(file.path(), record.dump());
            return;
        }
    }
    FAIL("expected checkpoint file");
}

TEST_CASE("Restart scanning finds a record synced before a failed metadata update") {
    JournalFixture fixture;
    bool interrupt_index = false;
    io::Journal journal(fixture.settings,
                        [&interrupt_index](const std::filesystem::path& path,
                                           std::string_view bytes) -> io::WriteResult {
                            if (interrupt_index && path.filename() == "job.json") {
                                return core::Failure{"interrupted index", {}};
                            }
                            return io::publish_file(path, bytes);
                        });
    const auto prepared =
        std::get<core::PreparedJob>(journal.prepare("run2", fixture.source, kLineLimit));
    const auto metadata_path = prepared.staged.parent_path() / "job.json";
    REQUIRE_FALSE(journal.append(checkpoint(1, 2)));
    const auto before = read(metadata_path);
    interrupt_index = true;
    REQUIRE(journal.append(checkpoint(2, 4)).has_value());
    CHECK(read(metadata_path) == before);
    const auto recovered =
        std::get<io::JournalInspection>(io::Journal(fixture.settings).inspect("run2"));
    REQUIRE(recovered.checkpoints.size() == 2);
    CHECK(recovered.checkpoints.at(0).record.snapshot.progress.source_line == 4);
    point_checkpoint_at_blank_line(metadata_path.parent_path(), 2);
    const auto fallback = std::get<io::JournalInspection>(journal.inspect("run2"));
    REQUIRE(fallback.checkpoints.size() == 1);
    CHECK(fallback.checkpoints.at(0).record.snapshot.progress.source_line == 2);
}

TEST_CASE("TOML settings and profiles validate machine references") {
    JournalFixture fixture;
    const auto config = fixture.directory.path() / "sender.toml";
    write(config,
          "[job]\njournal_root = 'runs'\nmachine_profile = 'genmitsu.toml'\ncheckpoint_seconds = "
          "0\n");
    const auto settings = std::get<core::JobSettings>(io::load_job_settings(config));
    CHECK(settings.journal_root == fixture.directory.path() / "runs");
    CHECK(settings.checkpoint_interval == 0s);
    write(
        config,
        "[job]\njournal_root = 'runs'\nmachine_profile = 'genmitsu.toml'\nretained_records = -1\n");
    CHECK(std::holds_alternative<core::Failure>(io::load_job_settings(config)));
    const auto root = std::filesystem::path{SENTINEL_TEST_SOURCE_DIR} / "fixtures" / "machines";
    const auto genmitsu =
        std::get<core::MachineProfile>(io::load_machine_profile(root / "genmitsu-4040.toml"));
    const auto altmill =
        std::get<core::MachineProfile>(io::load_machine_profile(root / "altmill-01.toml"));
    CHECK(genmitsu.controller == "grbl");
    CHECK(genmitsu.envelope.has_value());
    CHECK_FALSE(genmitsu.envelope_verified);
    CHECK(altmill.controller == "grblhal");
    CHECK_FALSE(altmill.envelope.has_value());
}

void append_on_worker(boost::asio::io_context& loop, io::JournalWorker& worker,
                      core::JobRecord record) {
    bool saved = false;
    const auto accepted = worker.try_append(
        std::move(record), [&saved](const io::WriteResult& failure) { saved = !failure; });
    REQUIRE(accepted);
    loop.restart();
    loop.run();
    REQUIRE(saved);
}

TEST_CASE("Journal worker bounds outstanding work and publishes a completed job") {
    JournalFixture fixture;
    if (const auto* output = std::getenv("SENTINEL_TEST_ADAPTER_JOURNAL")) {
        fixture.settings.journal_root = output;
    }
    boost::asio::io_context loop;
    io::JournalWorker worker(loop.get_executor(), fixture.settings);
    core::Result<core::PreparedJob> prepared;
    REQUIRE(worker.try_prepare(
        "compatible", fixture.source, kLineLimit,
        [&prepared](core::Result<core::PreparedJob> result) { prepared = std::move(result); }));
    CHECK_FALSE(worker.try_inspect("compatible", [](const auto&) {}));
    loop.run();
    const auto ready = std::get<core::PreparedJob>(std::move(prepared));
    REQUIRE(std::filesystem::exists(ready.staged));

    append_on_worker(loop, worker, checkpoint(1, 2));
    auto paused = checkpoint(2, 4);
    paused.snapshot.state = JobState::held;
    paused.snapshot.progress.completed = 1;
    paused.snapshot.progress.source_line = 2;
    paused.resume_eligible = false;
    append_on_worker(loop, worker, paused);

    auto completed = checkpoint(3, kFinalSourceLine);
    completed.terminal = true;
    completed.resume_eligible = false;
    completed.snapshot.state = JobState::completed;
    append_on_worker(loop, worker, completed);

    CHECK(read(ready.staged.parent_path() / "job.json").at("status") == "completed");
}

}  // namespace
}  // namespace sentinel::tests
