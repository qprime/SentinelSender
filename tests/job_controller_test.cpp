#include <algorithm>
#include <fstream>
#include <utility>

#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <catch2/catch_test_macros.hpp>

#include "sentinel/io/journal.hpp"
#include "sentinel/machine/job.hpp"
#include "temporary_directory.hpp"

namespace sentinel::tests {
namespace {

using namespace std::chrono_literals;

using machine::Job;
constexpr std::size_t kLineLimit = 79;
constexpr std::string_view kIdle = "<Idle|MPos:1,0,0|WCO:0,0,0>\r\n";

class BenchStream final : public machine::ByteStream {
 public:
    void async_open(boost::asio::any_io_executor /*executor*/, OpenHandler handler) override {
        handler({});
    }

    void async_read(ReadHandler handler) override { reader_ = std::move(handler); }

    void async_write(std::string bytes, WriteHandler handler) override {
        last_write_ = std::move(bytes);
        handler({}, last_write_.size());
    }

    void close() noexcept override { reader_ = {}; }

    void receive(std::string_view reply) {
        auto reader = std::exchange(reader_, {});
        reader({}, std::string(reply));
    }

    [[nodiscard]] std::string_view last_write() const { return last_write_; }

 private:
    ReadHandler reader_;
    std::string last_write_;
};

class Bench {
 public:
    Bench(const core::JobSettings& settings, std::unique_ptr<BenchStream> transport)
        : wire(transport.get()),
          worker(loop.get_executor(), settings),
          session(loop.get_executor(), std::move(transport),
                  [this](const machine::SessionEvent& event) { observe(event); }) {}

    void open() {
        session.open();
        poll();
        receive(kIdle);
        receive("[VER:1.1f.20170801:]\r\n[OPT:V,15,128]\r\nok\r\n");
        receive(kIdle);
        REQUIRE(ready);
    }

    void prepare(const std::filesystem::path& file) {
        REQUIRE(worker.try_prepare(
            "bench", file, kLineLimit, [this](core::Result<core::PreparedJob> prepared) {
                auto program = std::get<core::PreparedJob>(std::move(prepared)).program;
                job.emplace(std::move(program), 0s, [this](machine::JobAction action) {
                    std::visit([this](auto& item) { this->act(item); }, action);
                });
            }));
        finish_storage();
    }

    void start() {
        core::ModalState modes;
        core::apply_program_modes(modes, "G21G90G17G94G54G1F100M5");
        const machine::JobStart evidence{
            last_status, dialect, core::Units::mm, modes, machine::StatusRequestId{1}, ready,
            true,        true};
        const auto started = job && job->start(evidence, now);
        REQUIRE(started);
        poll();
    }

    void receive(std::string_view reply) {
        wire->receive(reply);
        poll();
    }

    void finish_storage() {
        loop.restart();
        loop.run();
    }

    void tick(std::chrono::milliseconds delay) {
        boost::asio::steady_timer timer(loop, delay);
        timer.wait();
        now = Job::Clock::now();
        if (job) {
            job->tick(now);
        }
        poll();
    }

    [[nodiscard]] core::JobSnapshot snapshot() const {
        return job ? job->snapshot() : core::JobSnapshot{};
    }

    [[nodiscard]] std::string_view last_write() const { return wire->last_write(); }

 private:
    void poll() {
        loop.restart();
        loop.poll();
    }

    void observe(const machine::SessionEvent& event) {
        if (const auto* status = std::get_if<machine::StatusObservation>(&event)) {
            last_status = *status;
        } else if (const auto* link = std::get_if<machine::SessionChange>(&event)) {
            ready = link->state == machine::SessionState::ready;
        } else if (const auto* capability = std::get_if<machine::CapabilityObservation>(&event)) {
            dialect = capability->capabilities.dialect;
        }
        now = std::max(now, Job::Clock::now());
        if (job) {
            job->on_controller(event, now);
        }
    }

    void act(machine::SendJobLine& line) { session.submit_line(line.line, std::move(line.text)); }
    void act(const machine::ObserveJob& request) { session.request_status(request.request); }
    void act(machine::RealtimeCommand command) { session.send_realtime(command); }
    static void act(const machine::ProgramDrained& /*unexpected*/) {
        FAIL("unmanaged test job requested managed finish");
    }
    void act(core::JobRecord& record) {
        const auto accepted =
            worker.try_append(std::move(record), [this](const io::WriteResult& result) {
                if (job) {
                    job->on_saved(result, now);
                }
            });
        REQUIRE(accepted);
    }

    boost::asio::io_context loop;
    BenchStream* wire;
    io::JournalWorker worker;
    machine::ControllerSession session;
    machine::StatusObservation last_status{};
    machine::ControllerDialect dialect = machine::ControllerDialect::unknown;
    std::optional<Job> job;
    Job::Clock::time_point now;
    bool ready = false;
};

TEST_CASE("A staged job runs through the controller session and publishes after Idle") {
    TemporaryDirectory directory;
    core::JobSettings settings;
    settings.journal_root = directory.path() / "runs";
    const auto source = directory.path() / "relief.nc";
    std::ofstream(source) << "; comment\nG1 X1\n";
    Bench rig(settings, std::make_unique<BenchStream>());
    rig.prepare(source);
    rig.open();
    rig.start();
    CHECK(rig.last_write() == "G1X1\n");
    rig.receive("ok\r\n");
    CHECK(rig.last_write() == "?");
    rig.receive("<Run|MPos:0,0,0>\r\n");
    CHECK(rig.snapshot().progress.accepted == 1);
    CHECK(rig.snapshot().progress.completed == 0);
    rig.tick(250ms);
    CHECK(rig.last_write() == "?");
    rig.receive(kIdle);
    rig.finish_storage();
    CHECK(rig.snapshot().state == core::JobState::completed);
    const auto published = io::Journal(settings).inspect("bench");
    CHECK(std::get<io::JournalInspection>(published).status == "completed");
}

}  // namespace
}  // namespace sentinel::tests
