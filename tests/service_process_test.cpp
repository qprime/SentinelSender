#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/write.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fcntl.h>
#include <nlohmann/json.hpp>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sentinel/core/commands.hpp"
#include "sentinel/io/local_ipc.hpp"
#include "temporary_directory.hpp"

#ifdef __APPLE__
#include <crt_externs.h>
#endif

namespace sentinel::tests {
namespace {

using namespace std::chrono_literals;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using Path = std::filesystem::path;
constexpr auto kWait = 6s;
constexpr std::size_t kReadBufferBytes = 512;

char** environment() {
#ifdef __APPLE__
    return *_NSGetEnviron();
#else
    return environ;
#endif
}
constexpr auto kInterval = 25ms;

class Process {
 public:
    explicit Process(std::vector<std::string> arguments, const Path& output, const Path& errors) {
        std::vector<char*> argv;
        argv.reserve(arguments.size() + 1);
        for (auto& argument : arguments) {
            argv.push_back(argument.data());
        }
        argv.push_back(nullptr);
        posix_spawn_file_actions_t actions{};
        auto status = ::posix_spawn_file_actions_init(&actions);
        if (status != 0) {
            throw std::system_error(status, std::generic_category(), "initialize process spawn");
        }
        status = redirect(actions, output, errors);
        if (status == 0) {
            status =
                ::posix_spawn(&pid_, argv.front(), &actions, nullptr, argv.data(), environment());
        }
        ::posix_spawn_file_actions_destroy(&actions);
        if (status != 0) {
            throw std::system_error(status, std::generic_category(), "spawn test process");
        }
    }

    ~Process() { kill(); }

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    Process(Process&&) = delete;
    Process& operator=(Process&&) = delete;

    int wait() {
        const auto deadline = Clock::now() + kWait;
        while (Clock::now() < deadline) {
            int code = 0;
            if (::waitpid(pid_, &code, WNOHANG) == pid_) {
                pid_ = -1;
                return WIFEXITED(code) ? WEXITSTATUS(code) : -1;
            }
            std::this_thread::sleep_for(kInterval);
        }
        throw std::runtime_error("test process did not exit");
    }

    void signal(int number) const {
        if (pid_ > 0) {
            ::kill(pid_, number);
        }
    }

 private:
    static int redirect(posix_spawn_file_actions_t& actions, const Path& output,
                        const Path& errors) {
        constexpr mode_t kOwnerReadWrite = 0600;
        const auto opts = O_WRONLY | O_CREAT | O_TRUNC;
        const auto result = ::posix_spawn_file_actions_addopen(
            &actions, STDOUT_FILENO, output.c_str(), opts, kOwnerReadWrite);
        return result == 0 ? ::posix_spawn_file_actions_addopen(
                                 &actions, STDERR_FILENO, errors.c_str(), opts, kOwnerReadWrite)
                           : result;
    }

    void kill() const {
        if (pid_ > 0) {
            signal(SIGKILL);
            while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {
            }
        }
    }

    pid_t pid_ = -1;
};

class TestController {
 public:
    TestController() {
        if (descriptor_ < 0) {
            throw std::system_error(errno, std::generic_category(), "open test pseudo-terminal");
        }
        if (::grantpt(descriptor_) != 0 || ::unlockpt(descriptor_) != 0) {
            const auto error = errno;
            ::close(descriptor_);
            throw std::system_error(error, std::generic_category(),
                                    "initialize test pseudo-terminal");
        }
        const auto* slave = ::ptsname(descriptor_);
        if (slave == nullptr) {
            const auto error = errno;
            ::close(descriptor_);
            throw std::system_error(error, std::generic_category(), "name test pseudo-terminal");
        }
        port_ = slave;
        worker_ = std::jthread([this](const std::stop_token& token) { read(token); });
    }

    ~TestController() {
        worker_.request_stop();
        worker_.join();
        ::close(descriptor_);
    }

    TestController(const TestController&) = delete;
    TestController& operator=(const TestController&) = delete;
    TestController(TestController&&) = delete;
    TestController& operator=(TestController&&) = delete;

    [[nodiscard]] const std::string& port() const { return port_; }
    [[nodiscard]] unsigned program_lines() const { return program_lines_; }
    [[nodiscard]] unsigned cancellations() const { return cancellations_; }
    [[nodiscard]] unsigned homes() const { return homes_; }
    [[nodiscard]] unsigned holds() const { return holds_; }
    [[nodiscard]] unsigned jogs() const { return jogs_; }
    void release_job() { finish_job_ = true; }
    void report_idle_on_hold() { idle_on_hold_ = true; }
    void alarm() { force_alarm_ = true; }

 private:
    enum class State : std::uint8_t { idle, run, hold, jog, alarm };

    void reply(std::string_view bytes) const {
        while (!bytes.empty()) {
            const auto count = ::write(descriptor_, bytes.data(), bytes.size());
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count <= 0) {
                return;
            }
            bytes.remove_prefix(static_cast<std::size_t>(count));
        }
    }

    [[nodiscard]] std::string_view state_name() const {
        switch (state_) {
            case State::idle:
                return "Idle";
            case State::run:
                return "Run";
            case State::hold:
                return "Hold:0";
            case State::jog:
                return "Jog";
            case State::alarm:
                return "Alarm";
        }
        return "Unknown";
    }

    void status() {
        if (force_alarm_) {
            state_ = State::alarm;
        }
        if (state_ == State::run && finish_job_) {
            state_ = State::idle;
        }
        reply("<" + std::string(state_name()) + "|MPos:0,0,-5|WCO:0,0,-5>\r\n");
    }

    bool realtime(char byte) {
        switch (byte) {
            case '?':
                status();
                return true;
            case '!':
                ++holds_;
                if (state_ == State::run) {
                    state_ = idle_on_hold_ ? State::idle : State::hold;
                }
                return true;
            case '~':
                if (state_ == State::hold) {
                    state_ = State::run;
                }
                return true;
            case '\x85':
                ++cancellations_;
                state_ = State::idle;
                return true;
            case '\x18':
                state_ = State::idle;
                reply("Grbl 1.1h ['$' for help]\r\n");
                return true;
            default:
                return false;
        }
    }

    void execute_line() {
        if (line_ == "$I") {
            reply("[VER:1.1h.20190825:]\r\n[OPT:V,15,128]\r\n");
        } else if (line_ == "$$") {
            reply("$13=0\r\n$22=1\r\n");
        } else if (line_ == "$G") {
            reply("[GC:G0 G54 G17 G20 G91 G94 M5 M9 T0 F10 S0]\r\n");
        } else if (line_ == "$H") {
            ++homes_;
            state_ = State::idle;
        } else if (line_ == "$X") {
            force_alarm_ = false;
            state_ = State::idle;
        } else if (line_.starts_with("$J=G91G21X")) {
            ++jogs_;
            state_ = State::jog;
        } else if (line_.starts_with("G1X")) {
            ++program_lines_;
            state_ = State::run;
        } else if (!line_.starts_with("G10L20P0")) {
            reply("error:20\r\n");
            return;
        }
        reply("ok\r\n");
    }

    void read(const std::stop_token& token) {
        std::array<char, kReadBufferBytes> buffer{};
        while (!token.stop_requested()) {
            pollfd pending{descriptor_, POLLIN, 0};
            if (::poll(&pending, 1, static_cast<int>(kInterval.count())) <= 0) {
                continue;
            }
            const auto count = ::read(descriptor_, buffer.data(), buffer.size());
            if (count <= 0) {
                std::this_thread::sleep_for(kInterval);
                continue;
            }
            for (std::size_t index = 0; index < static_cast<std::size_t>(count); ++index) {
                const auto byte = buffer.at(index);
                if (realtime(byte)) {
                    continue;
                }
                if (byte == '\n') {
                    execute_line();
                    line_.clear();
                } else if (byte != '\r') {
                    line_ += byte;
                }
            }
        }
    }

    // POSIX open needs no mode because this opens the existing PTY device.
    int descriptor_ = ::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    std::string port_;
    std::string line_;
    State state_ = State::idle;
    std::atomic_uint program_lines_{0};
    std::atomic_uint cancellations_{0};
    std::atomic_uint homes_{0};
    std::atomic_uint holds_{0};
    std::atomic_uint jogs_{0};
    std::atomic_bool finish_job_{false};
    std::atomic_bool idle_on_hold_{false};
    std::atomic_bool force_alarm_{false};
    std::jthread worker_;
};

Json send_message(io::LocalClient& connection, const Json& message) {
    const auto response = connection.exchange(message.dump());
    if (const auto* failure = std::get_if<core::Failure>(&response)) {
        throw std::runtime_error(failure->detail + ": " + failure->error.message());
    }
    return Json::parse(std::get<std::string>(response));
}

Json request(io::LocalClient& connection, std::string_view name, Json args = Json::object(),
             std::string_view request_id = {}) {
    Json message{{"schema_version", core::kCommandSchema},
                 {"command", name},
                 {"arguments", std::move(args)}};
    if (!request_id.empty()) {
        message["request_id"] = request_id;
        message["service_id"] = request(connection, "status").at("service_id");
    }
    return send_message(connection, message);
}

template <typename Probe>
void eventually(Probe probe) {
    const auto deadline = Clock::now() + kWait;
    while (Clock::now() < deadline) {
        if (probe()) {
            return;
        }
        std::this_thread::sleep_for(kInterval);
    }
    FAIL("condition did not become true before the process test deadline");
}

Json wait_operation(io::LocalClient& connection, const Json& operation) {
    if (operation.value("outcome", "") != "accepted") {
        return operation;
    }
    Json out;
    eventually([&] {
        out = request(connection, "operation", {{"operation_id", operation.at("operation_id")}});
        return out.value("outcome", "") != "accepted";
    });
    return out;
}

struct CommandOutput {
    int status = 0;
    std::string output;
    std::string errors;
};

std::string read_file(const Path& file) {
    std::ifstream input(file);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

struct Fixture {
    TemporaryDirectory temporary;
    std::unique_ptr<TestController> controller = std::make_unique<TestController>();
    Path root = temporary.path();
    Path socket = root / "machine.sock";
    Path program = root / "job.nc";
    Path config = root / "settings.toml";
    std::unique_ptr<Process> service;

    explicit Fixture(std::string_view power_config = {}) {
        std::ofstream(config)
            << "[job]\nmachine_profile='machine.toml'\njournal_root='jobs'\ncheckpoint_seconds=0\n"
            << power_config;
        std::ofstream(program) << "; Program fixture\nG1X2\n";
        start();
    }

    void restart() {
        service.reset();
        controller = std::make_unique<TestController>();
        start();
    }

    void start() {
        std::ofstream(root / "machine.toml")
            << "[machine]\nid='test'\nname='GRBL test fixture'\ncontroller='grbl'\nport='"
            << controller->port()
            << "'\n[envelope]\nverified=true\nx_min=-20\nx_max=20\ny_min=-20\ny_max=20\nz_min=-"
               "20\nz_max=0\n";
        service = spawn_service("service");
        eventually([this] {
            try {
                auto connection = client();
                const auto state = request(*connection, "status").at("state");
                return state.at("connection") == "ready" && state.at("report_units") == "mm";
            } catch (const std::exception&) {
                return false;
            }
        });
    }

    std::unique_ptr<io::LocalClient> client() const {
        return std::make_unique<io::LocalClient>(socket);
    }

    std::unique_ptr<Process> spawn_service(const std::string& label) const {
        return std::make_unique<Process>(
            std::vector<std::string>{SENTINEL_TEST_SERVICE, "--socket", socket.string(), "--config",
                                     config.string()},
            root / (label + ".out"), root / (label + ".err"));
    }

    CommandOutput cli(std::vector<std::string> arguments) const {
        std::vector<std::string> command{SENTINEL_TEST_CLI, "--socket", socket.string(), "--json"};
        command.insert(command.end(), arguments.begin(), arguments.end());
        const auto output = root / "client.out";
        const auto errors = root / "client.err";
        Process child(std::move(command), output, errors);
        return {child.wait(), read_file(output), read_file(errors)};
    }
};

TEST_CASE("Command discovery works and a second service cannot replace the active endpoint") {
    Fixture rig;
    const auto discovery = rig.cli({"discover"});
    REQUIRE(discovery.status == 0);
    CHECK(Json::parse(discovery.output).at("commands").is_array());
    const auto duplicate_service = rig.spawn_service("duplicate");
    CHECK(duplicate_service->wait() != 0);
}

void hold_and_resume(io::LocalClient& observer) {
    const auto hold = wait_operation(observer, request(observer, "hold", Json::object(), "hold"));
    CHECK(hold.at("outcome") == "completed");
    const auto resume =
        wait_operation(observer, request(observer, "resume", Json::object(), "resume"));
    CHECK(resume.at("outcome") == "completed");
}

TEST_CASE("Two CLI clients share one service, deduplicate a run and observe durable completion") {
    Fixture rig;
    auto observer = rig.client();
    const std::vector<std::string> run{"--submit", "--request-id", "operator-run", "run",
                                       rig.program.string()};
    const auto submitted = rig.cli(run);
    REQUIRE(submitted.status == 0);
    const auto result = Json::parse(submitted.output);
    const auto retried = Json::parse(rig.cli(run).output);
    CHECK(retried.at("operation_id") == result.at("operation_id"));
    eventually([&] { return rig.controller->program_lines() == 1; });
    const auto state = request(*observer, "status").at("state");
    CHECK(state.at("physical_motion") == "unverified");
    CHECK(state.at("job").at("run_id") == result.at("run_id"));
    const auto conflict = request(*observer, "run", {{"file", "/different.nc"}}, "operator-run");
    CHECK(conflict.at("outcome") == "conflict");

    hold_and_resume(*observer);
    rig.controller->release_job();
    const auto done = wait_operation(*observer, result);
    CHECK(done.at("outcome") == "completed");
    CHECK(done.at("state_after").at("job").at("progress").at("completed") == 1);
    CHECK(rig.controller->program_lines() == 1);
}

void home_and_zero(Fixture& rig, io::LocalClient& observer) {
    const auto home = wait_operation(observer, request(observer, "home", Json::object(), "home"));
    CHECK(home.at("outcome") == "completed");
    CHECK(rig.controller->homes() == 1);
    const auto zero =
        wait_operation(observer, request(observer, "zero", {{"axis", "all"}}, "zero"));
    CHECK(zero.at("outcome") == "completed");
}

TEST_CASE("Home, work zero and a bounded jog share status while disconnect cancels the jog") {
    Fixture rig;
    auto observer = rig.client();
    const auto motion = Json{{"axis", "x"}, {"distance_mm", 2.0}};
    CHECK(request(*observer, "jog", motion, "before-home").at("outcome") == "rejected");
    home_and_zero(rig, *observer);
    auto jogger = rig.client();
    const auto moving = request(*jogger, "jog", motion, "operator-jog");
    REQUIRE(moving.at("outcome") == "accepted");
    eventually([&] { return rig.controller->jogs() == 1; });
    jogger.reset();
    CHECK(wait_operation(*observer, moving).at("outcome") == "cancelled");
    CHECK(rig.controller->cancellations() >= 1);

    const auto page = request(*observer, "events");
    CHECK_FALSE(page.at("gap").get<bool>());
    CHECK_FALSE(page.at("events").empty());
}

TEST_CASE("A waiting CLI displays passive progress and exits cleanly") {
    Fixture rig;
    const auto output = rig.root / "display.out";
    const auto errors = rig.root / "display.err";
    Process client(
        {SENTINEL_TEST_CLI, "--socket", rig.socket.string(), "run", rig.program.string()}, output,
        errors);
    eventually([&] { return read_file(errors).find("1/1 accepted") != std::string::npos; });
    rig.controller->release_job();
    CHECK(client.wait() == 0);
    CHECK(read_file(errors).find('\r') == std::string::npos);
    CHECK(Json::parse(read_file(output)).at("outcome") == "completed");
}

TEST_CASE("Unlock clears the controller alarm without verifying a machine reference") {
    Fixture rig;
    auto observer = rig.client();
    rig.controller->alarm();
    eventually(
        [&] { return request(*observer, "status").at("state").at("connection") == "suspended"; });
    const auto result =
        wait_operation(*observer, request(*observer, "unlock", Json::object(), "unlock"));
    CHECK(result.at("outcome") == "completed");
    CHECK_FALSE(result.at("state_after").at("machine_reference").get<bool>());
}

TEST_CASE("A restarted service rejects stale request identities and leaves jobs stopped") {
    Fixture rig;
    const auto submitted =
        rig.cli({"--submit", "--request-id", "previous-run", "run", rig.program.string()});
    REQUIRE(submitted.status == 0);
    const auto previous = Json::parse(submitted.output);
    eventually([&] { return rig.controller->program_lines() == 1; });

    rig.restart();
    auto observer = rig.client();
    const auto status = request(*observer, "status");
    CHECK(status.at("service_id") != previous.at("service_id"));
    CHECK(status.at("state").at("job").is_null());
    const auto old = rig.cli({"--service-id", previous.at("service_id").get<std::string>(),
                              "--request-id", "previous-run", "run", rig.program.string()});
    CHECK(old.status != 0);
    CHECK(Json::parse(old.output).at("outcome") == "conflict");
    CHECK(rig.controller->program_lines() == 0);
    const auto journal = wait_operation(
        *observer,
        request(*observer, "checkpoints", {{"run_id", previous.at("run_id")}}, "inspect-previous"));
    CHECK(journal.at("outcome") == "completed");
    CHECK(journal.at("details").at("status") == "running");
}

class TestNut {
 public:
    enum class Mode : std::uint8_t { mains, battery, stalled };

    TestNut() {
        acceptor_.non_blocking(true);
        worker_ = std::jthread([this](const std::stop_token& stop) { serve(stop); });
    }

    [[nodiscard]] std::string config() const {
        return "\n[power]\nups='pi'\nport=" + std::to_string(port_) +
               "\npoll_ms=100\nbattery_poll_ms=100\nquery_timeout_ms=200\n";
    }

    void mode(Mode mode) { mode_ = mode; }

 private:
    using Tcp = boost::asio::ip::tcp;
    using Error = boost::system::error_code;

    void serve(const std::stop_token& stop) {
        while (!stop.stop_requested()) {
            Tcp::socket peer(loop_);
            Error error;
            error = acceptor_.accept(peer, error);
            if (error) {
                std::this_thread::sleep_for(kInterval);
            } else {
                answer(peer, stop);
            }
        }
    }

    void answer(Tcp::socket& peer, const std::stop_token& stop) {
        Error error;
        std::string query;
        constexpr std::size_t kRequestBytes = 256;
        const auto size = boost::asio::read_until(
            peer, boost::asio::dynamic_buffer(query, kRequestBytes), '\n', error);
        if (error || query.substr(0, size) != "LIST VAR pi\n") {
            return;
        }
        if (mode_ == Mode::stalled) {
            while (!stop.stop_requested() && mode_ == Mode::stalled) {
                std::this_thread::sleep_for(kInterval);
            }
            return;
        }
        const auto* const status = mode_ == Mode::battery ? "OB" : "OL";
        const auto reply = std::string{"BEGIN LIST VAR pi\nVAR pi ups.status \""} + status +
                           "\"\nEND LIST VAR pi\n";
        [[maybe_unused]] const auto sent =
            boost::asio::write(peer, boost::asio::buffer(reply), error);
    }

    boost::asio::io_context loop_;
    Tcp::acceptor acceptor_{loop_, Tcp::endpoint{boost::asio::ip::address_v4::loopback(), 0}};
    const std::uint16_t port_ = acceptor_.local_endpoint().port();
    std::atomic<Mode> mode_{Mode::mains};
    std::jthread worker_;
};

Json start_power_job(Fixture& rig, io::LocalClient& observer) {
    eventually([&] {
        return request(observer, "status").at("state").at("power").at("allows_new_motion") == true;
    });
    const auto accepted =
        request(observer, "run", {{"file", rig.program.string()}}, "power-test-run");
    REQUIRE(accepted.at("outcome") == "accepted");
    eventually([&] { return rig.controller->program_lines() == 1; });
    return accepted;
}

void check_restoration(const Fixture& rig, const Json& active, io::LocalClient& observer) {
    eventually([&] {
        const auto state = request(observer, "status").at("state");
        return state.at("power").at("allows_new_motion") == true && state.at("job").is_null();
    });
    const auto run_id = active.at("run_id").get<std::string>();
    const auto file = rig.root / "jobs" / "power-events.json";
    eventually([&] {
        const auto bytes = read_file(file);
        if (bytes.empty()) {
            return false;
        }
        const auto events = Json::parse(bytes);
        return std::ranges::any_of(events, [&](const Json& event) {
            return event.at("event") == "restored" && event.at("run_id") == run_id;
        });
    });
    CHECK(rig.controller->program_lines() == 1);
    const auto resume = request(observer, "resume", Json::object(), "after-restored");
    CHECK(resume.at("outcome") == "rejected");
}

TEST_CASE("Pi-only UPS input loss interrupts an active run even when USB GRBL reports Idle") {
    TestNut ups;
    Fixture rig(ups.config());
    auto observer = rig.client();
    const auto active = start_power_job(rig, *observer);
    rig.controller->report_idle_on_hold();
    ups.mode(TestNut::Mode::battery);
    const auto stopped = wait_operation(*observer, active);
    REQUIRE(stopped.at("outcome") == "interrupted");
    const auto job = stopped.at("state_after").at("job");
    CHECK(job.at("power_hold") == "idle_reported");
    CHECK(job.at("progress").at("completed") == 0);
    CHECK(rig.controller->holds() >= 1);
    ups.mode(TestNut::Mode::mains);
    check_restoration(rig, active, *observer);
}

TEST_CASE("Power restoration can be associated with the interrupted run after service restart") {
    TestNut ups;
    Fixture rig(ups.config());
    auto observer = rig.client();
    const auto active = start_power_job(rig, *observer);
    ups.mode(TestNut::Mode::battery);
    CHECK(wait_operation(*observer, active).at("outcome") == "interrupted");
    const auto history = rig.root / "jobs" / "power-events.json";
    eventually([&] {
        const auto bytes = read_file(history);
        return !bytes.empty() && Json::parse(bytes).back().at("event") == "warning";
    });
    observer.reset();
    rig.service.reset();
    ups.mode(TestNut::Mode::mains);
    rig.restart();
    auto restarted = rig.client();
    eventually([&] {
        const auto bytes = read_file(history);
        if (bytes.empty()) {
            return false;
        }
        const auto last = Json::parse(bytes).back();
        return last.at("event") == "restored" && last.at("run_id") == active.at("run_id");
    });
    CHECK(request(*restarted, "status").at("state").at("job").is_null());
    CHECK(rig.controller->program_lines() == 0);
}

TEST_CASE("A stalled UPS query reports unavailable while the controller can still hold") {
    TestNut ups;
    Fixture rig(ups.config());
    auto observer = rig.client();
    const auto active = start_power_job(rig, *observer);
    ups.mode(TestNut::Mode::stalled);
    eventually([&] {
        const auto state = request(*observer, "status").at("state");
        return state.at("power").at("error") == "NUT query deadline expired";
    });
    const auto held =
        wait_operation(*observer, request(*observer, "hold", Json::object(), "hold-during-stall"));
    CHECK(held.at("outcome") == "completed");
    CHECK(request(*observer, "operation", {{"operation_id", active.at("operation_id")}})
              .at("outcome") == "accepted");
    CHECK(request(*observer, "status").at("state").at("power").at("reading").at("supply") ==
          "mains");
}

TEST_CASE("Controller error produces nonzero exit and one JSON response") {
    Fixture rig;
    std::ofstream(rig.program) << "G123\n";
    const auto rejected = rig.cli({"run", rig.program.string()});
    CHECK(rejected.status != 0);
    CHECK(rejected.errors.empty());
    const auto outcome = Json::parse(rejected.output);
    CHECK(outcome.at("outcome") == "failed");
    CHECK(outcome.at("reason").get<std::string>().find("source line 1") != std::string::npos);
}

}  // namespace
}  // namespace sentinel::tests
