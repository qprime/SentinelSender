#include "machine_service.hpp"

#include <chrono>
#include <deque>
#include <fstream>
#include <future>
#include <memory>
#include <string_view>
#include <utility>

#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include "temporary_directory.hpp"

namespace sentinel::service {
namespace {

using namespace std::chrono_literals;

constexpr auto kWait = 12s;
constexpr double kFixtureTravelMm = 40;
constexpr auto kStep = 10ms;
constexpr auto kCheckpointInterval = 1s;
constexpr auto kCheckpointSchedulingMargin = 200ms;
constexpr auto kClient = ClientId{1};
constexpr auto kReset = '\x18';
constexpr std::string_view kStartup = "Grbl 1.1h ['$' for help]\r\n";
constexpr std::string_view kFirstLine = "G1X1.000000000\n";
constexpr std::string_view kGd32FirstLine = "G1X1.000000000F100\n";
constexpr std::string_view kSecondLine = "G1X2.000000000\n";

class SimulatedGrbl final : public machine::ByteStream {
 public:
    void async_open(boost::asio::any_io_executor /*executor*/, OpenHandler handler) override {
        handler({});
    }

    void async_read(ReadHandler handler) override {
        reader_ = std::move(handler);
        deliver();
    }

    void async_write(std::string bytes, WriteHandler handler) override {
        handler({}, bytes.size());
        const auto reply = answer(bytes);
        if (!reply.empty()) {
            feed(reply);
        }
    }

    void close() noexcept override {
        reader_ = {};
        replies_.clear();
    }

    void feed(std::string_view bytes, boost::system::error_code error = {}) {
        replies_.emplace_back(error, bytes);
        deliver();
    }

    struct Counts {
        unsigned settings_reads = 0;
        unsigned homes = 0;
    };

    [[nodiscard]] const Counts& counts() const { return counts_; }
    void use_gd32_reports() { gd32_reports_ = true; }
    void reconnect_with_inches() {
        report_inches_ = true;
        feed({}, boost::asio::error::connection_reset);
    }
    void defer_first_ack() { delay_first_line_ = true; }
    [[nodiscard]] bool first_line_waiting() const { return first_line_waiting_; }

 private:
    void deliver() {
        if (!reader_ || replies_.empty()) {
            return;
        }
        auto reader = std::exchange(reader_, {});
        auto [error, bytes] = std::move(replies_.front());
        replies_.pop_front();
        reader(error, std::move(bytes));
    }

    std::string_view answer(std::string_view bytes) {
        // A small receive window leaves the second block on the host during the checkpoint.
        if (bytes == "$I\n") {
            return gd32_reports_ ? "[VER:GD32 V2.1.20220827:]\r\n[OPT:V,15,23]\r\nok\r\n"
                                 : "[VER:1.1h.20190825:]\r\n[OPT:V,15,23]\r\nok\r\n";
        }
        if (bytes == "?") {
            return report_inches_ ? "<Idle|MPos:1,0,0|WCO:1,0,0>\r\n"
                                  : "<Idle|MPos:25.4,0,0|WCO:25.4,0,0>\r\n";
        }
        if (bytes == "$$\n") {
            ++counts_.settings_reads;
            if (report_inches_) {
                return "$13=1\r\n$22=1\r\n$100=100.000\r\n$101=100.000\r\n$102=100.000\r\nok\r\n";
            }
            return "$13=0\r\n$22=1\r\n$100=100.000\r\n$101=100.000\r\n$102=100.000\r\nok\r\n";
        }
        if (bytes == "$G\n") {
            return gd32_reports_ ? "[GC:G0 G54 G17 G21 G90 G94 M5 M M9 T0 F0 S0]\r\nok\r\n"
                                 : "[GC:G1 G54 G17 G21 G90 G94 M5 F100]\r\nok\r\n";
        }
        if (bytes == "$H\n") {
            ++counts_.homes;
        }
        if (bytes == "$#\n") {
            return "[TLO:0.000]\r\nok\r\n";
        }
        if ((bytes == kFirstLine || bytes == kGd32FirstLine) &&
            std::exchange(delay_first_line_, false)) {
            first_line_waiting_ = true;
            return {};
        }
        if (bytes == std::string_view{&kReset, 1}) {
            return kStartup;
        }
        return "ok\r\n";
    }

    Counts counts_;
    bool gd32_reports_ = false;
    bool report_inches_ = false;
    bool delay_first_line_ = false;
    bool first_line_waiting_ = false;
    ReadHandler reader_;
    std::deque<std::pair<boost::system::error_code, std::string>> replies_;
};

struct Fixture {
    tests::TemporaryDirectory directory;
    const std::filesystem::path program = directory.path() / "input.nc";
    boost::asio::io_context loop;
    SimulatedGrbl* wire = nullptr;
    MachineService service;

    explicit Fixture(io::FilePublisher publisher)
        : service(loop,
                  {.journal_root = directory.path() / "jobs",
                   .machine_profile = {},
                   .checkpoint_interval = kCheckpointInterval,
                   .power = {}},
                  {.id = "test",
                   .name = "simulated GRBL",
                   .controller = "grbl",
                   .port = {},
                   .envelope =
                       core::Envelope{{-kFixtureTravelMm, -kFixtureTravelMm, -kFixtureTravelMm, {}},
                                      {kFixtureTravelMm, kFixtureTravelMm, 0, {}}},
                   .envelope_verified = true},
                  make_stream(), std::move(publisher)) {
        std::ofstream(program) << kFirstLine << kSecondLine;
    }

    std::unique_ptr<SimulatedGrbl> make_stream() {
        auto stream = std::make_unique<SimulatedGrbl>();
        wire = stream.get();
        return stream;
    }

    template <typename Probe>
    void until(Probe probe) {
        const auto deadline = Clock::now() + kWait;
        for (; Clock::now() < deadline; loop.run_for(kStep)) {
            if (probe()) {
                return;
            }
        }
        FAIL("service condition did not become true");
    }

    Json request(std::string_view command, Json args = Json::object(),
                 std::string_view request_id = {}) {
        Json message{{"schema_version", core::kCommandSchema},
                     {"command", command},
                     {"arguments", std::move(args)}};
        if (!request_id.empty()) {
            message["request_id"] = request_id;
            message["service_id"] = request("status").at("service_id");
        }
        const auto send = [this, &message] {
            return Json::parse(service.request(kClient, message.dump()));
        };
        if (request_id.empty()) {
            return send();
        }
        Json result;
        until([&] {
            result = send();
            const auto reason = result.value("reason", "");
            return reason != "waiting for a fresh supported controller status" &&
                   reason != "no recognized live GRBL controller for abort";
        });
        return result;
    }

    Json state() { return request("status").at("state"); }

    void start() {
        service.start();
        until([this] { return state().at("report_units") == "mm"; });
    }

    Json operation(const Json& submitted) {
        return request("operation", {{"operation_id", submitted.at("operation_id")}});
    }

    Json await_operation(const Json& submitted) {
        INFO(submitted.dump());
        REQUIRE(submitted.at("outcome") == "accepted");
        Json result;
        until([&] {
            result = operation(submitted);
            return result.at("outcome") != "accepted";
        });
        return result;
    }

    Json run(std::string_view request_id) {
        return request("run", {{"file", program.string()}}, request_id);
    }

    void home(std::string_view request_id = "home") {
        REQUIRE(await_operation(request("home", Json::object(), request_id)).at("outcome") ==
                "completed");
    }

    void establish_references() {
        home();
        REQUIRE(await_operation(request("zero", {{"axis", "all"}}, "zero")).at("outcome") ==
                "completed");
    }

    Json checkpoint_details(const Json& run, std::string_view request_id) {
        const auto result =
            await_operation(request("checkpoints", {{"run_id", run.at("run_id")}}, request_id));
        REQUIRE(result.at("outcome") == "completed");
        return result.at("details");
    }

    void reconcile_controller() {
        REQUIRE(await_operation(request("abort", Json::object(), "reconcile-controller"))
                    .at("outcome") == "completed");
        until([this] { return state().at("report_units") == "mm"; });
    }
};

TEST_CASE("GD32 mode reports permit checkpoints only after verified home and work zero") {
    Fixture rig{io::publish_file};
    rig.wire->use_gd32_reports();
    std::ofstream(rig.program) << kGd32FirstLine << kSecondLine;
    rig.start();
    bool verified = false;
    SECTION("verified setup") { verified = true; }
    SECTION("unverified setup") {}
    if (verified) {
        rig.establish_references();
    } else {
        rig.home();
    }
    rig.wire->defer_first_ack();
    const auto run = rig.run("gd32-checkpoint");
    rig.until([&] { return rig.wire->first_line_waiting(); });
    rig.loop.run_for(kCheckpointInterval + kCheckpointSchedulingMargin);
    rig.wire->feed("ok\r\n");
    REQUIRE(rig.await_operation(run).at("outcome") == "completed");
    const auto details = rig.checkpoint_details(run, "inspect-gd32-checkpoint");
    CHECK(details.at("checkpoints").size() == (verified ? 1 : 0));
}

io::FilePublisher fail_terminal_metadata_once() {
    return [fail_once = true](const auto& path, std::string_view bytes) mutable -> io::WriteResult {
        if (path.filename() == "job.json" && Json::parse(bytes).at("status") == "completed" &&
            std::exchange(fail_once, false)) {
            return core::Failure{"injected terminal metadata failure", {}};
        }
        return io::publish_file(path, bytes);
    };
}

Json run_until_terminal_failure(Fixture& rig) {
    rig.wire->defer_first_ack();
    const auto first = rig.run("first");
    REQUIRE(first.at("outcome") == "accepted");
    rig.until([&] { return rig.wire->first_line_waiting(); });
    // Keep the first reply pending until the interval closes admission for this prefix.
    rig.loop.run_for(kCheckpointInterval + kCheckpointSchedulingMargin);
    rig.wire->feed("ok\r\n");
    const auto failed = rig.await_operation(first);
    REQUIRE(failed.at("outcome") == "failed");
    CHECK(failed.at("reason") == "journal publication failed: injected terminal metadata failure");
    return first;
}

TEST_CASE(
    "A terminal journal publication failure preserves the checkpoint and permits another run") {
    Fixture rig{fail_terminal_metadata_once()};
    rig.start();
    rig.establish_references();
    const auto first = run_until_terminal_failure(rig);

    const auto before = rig.checkpoint_details(first, "before-settlement");
    const auto& checkpoints = before.at("checkpoints");
    REQUIRE(checkpoints.size() == 1);
    CHECK(checkpoints.at(0).at("sequence") == 1);

    rig.reconcile_controller();
    rig.home("home-after-reconciliation");
    const auto next = rig.run("next");
    REQUIRE(rig.await_operation(next).at("outcome") == "completed");
    CHECK(next.at("service_id") == first.at("service_id"));

    const auto after = rig.checkpoint_details(first, "after-settlement");
    CHECK(after.at("status") == "completed");
    CHECK(after.at("checkpoints") == checkpoints);
    CHECK(rig.operation(first).at("outcome") == "failed");
}

io::FilePublisher pause_staging(std::shared_future<void> ready) {
    return [ready = std::move(ready)](const auto& path, std::string_view bytes) -> io::WriteResult {
        if (path.filename() == "program.nc" && ready.wait_for(kWait) != std::future_status::ready) {
            return core::Failure{"test did not release staging", {}};
        }
        return io::publish_file(path, bytes);
    };
}

Json reconnect_during_staging(Fixture& rig, const Json& run) {
    const auto original_epoch = rig.state().at("epoch");
    rig.wire->reconnect_with_inches();
    rig.until([&] {
        const auto state = rig.state();
        return state.at("connection") == "ready" && state.at("epoch") != original_epoch;
    });
    const auto state = rig.state();
    CHECK(state.at("report_units").is_null());
    CHECK(rig.wire->counts().settings_reads == 1);
    CHECK(rig.operation(run).at("outcome") == "accepted");
    return state.at("epoch");
}

TEST_CASE(
    "Settings reload after a reconnect during job cleanup and allow homing in the new epoch") {
    std::promise<void> release;
    Fixture rig{pause_staging(release.get_future().share())};
    rig.start();
    rig.home();

    const auto run = rig.run("staging");
    REQUIRE(run.at("outcome") == "accepted");
    const auto new_epoch = reconnect_during_staging(rig, run);

    release.set_value();
    REQUIRE(rig.await_operation(run).at("outcome") == "failed");
    rig.until([&] { return rig.state().at("report_units") == "inch"; });
    const auto home = rig.await_operation(rig.request("home", Json::object(), "home-new-epoch"));
    CHECK(home.at("outcome") == "completed");
    const auto state = rig.state();
    CHECK(state.at("epoch") == new_epoch);
    CHECK(state.at("machine_reference") == true);
    CHECK(rig.wire->counts().homes == 2);
    CHECK(rig.wire->counts().settings_reads == 2);
}

}  // namespace
}  // namespace sentinel::service
