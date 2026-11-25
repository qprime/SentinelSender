#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <mutex>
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
#include "sentinel/io/journal.hpp"
#include "sentinel/io/local_ipc.hpp"
#include "sentinel/machine/controller_session.hpp"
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
constexpr int kHomeZ = -5;
constexpr unsigned kSoftLimitsSetting = 20;
constexpr unsigned kHardLimitsSetting = 21;
constexpr unsigned kXTravelSetting = 130;
constexpr unsigned kZTravelSetting = 132;
constexpr unsigned kStockXTravelMm = 400;
constexpr unsigned kApprovedXTravelMm = 435;
constexpr unsigned kOvertravelXMillimeters = 436;
constexpr unsigned kDriftedXTravelMm = 430;
constexpr unsigned kStockZTravelMm = 80;
constexpr unsigned kApprovedZTravelMm = 75;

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
    struct Config {
        bool grblhal = false;
        bool homing_enabled = true;
        bool gd32 = false;
        bool managed_motion = false;
    };

    enum class ProbeReply : std::uint8_t {
        success,
        already_triggered,
        missed,
        lost_position,
        bad_offset,
        stale
    };

    enum class SettingsReply : std::uint8_t { complete, incomplete, malformed, restart, silent };
    enum class SettingsWriteReply : std::uint8_t {
        ok,
        mismatch,
        silent,
        stall_readback,
        travel_drift
    };

    explicit TestController(Config config) : config_(config) {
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
    void alarm_on_spindle_warmup() { alarm_on_spindle_ = true; }
    void suppress_status() { suppress_status_ = true; }
    void silence_next_home() { silence_home_ = true; }
    void release_home() { finish_home_ = true; }
    void defer_next_modes() { defer_modes_ = true; }
    void release_modes() { finish_modes_ = true; }
    [[nodiscard]] unsigned suppressed_statuses() const { return suppressed_statuses_; }
    void release_status() {
        suppress_status_ = false;
        release_status_ = true;
    }
    void report_position(bool enabled) { report_position_ = enabled; }
    void report_offset_z(int offset) { offset_z_ = offset; }
    void report_offset_x(int offset) { offset_x_ = offset; }
    void report_offset_y(int offset) { offset_y_ = offset; }
    void accept_program() { accept_program_ = true; }
    void reject_next_program_block() { reject_program_block_ = true; }
    void change_offset_during_confirmation() { change_offset_on_modes_ = true; }
    void report_intermittent_offset() { intermittent_offset_ = true; }
    void defer_managed_jog() { defer_managed_jog_ = true; }
    void probe_reply(ProbeReply reply) { probe_reply_ = reply; }
    void settings_reply(SettingsReply reply) { settings_reply_ = reply; }
    void settings_write_reply(SettingsWriteReply reply) { settings_write_reply_ = reply; }
    void set_x_travel(unsigned millimeters) { x_travel_mm_ = millimeters; }
    [[nodiscard]] unsigned status_requests() const { return status_requests_; }
    void silence_next_reset() { silence_reset_ = true; }
    void set_soft_limits(bool enabled) { soft_limits_ = enabled; }
    void set_report_inches() { report_inches_ = true; }

    [[nodiscard]] std::vector<std::string> command_trace() const {
        const std::scoped_lock lock{trace_mutex_};
        return command_trace_;
    }

    struct WireLine {
        std::string text;
        Clock::time_point time;
    };

    [[nodiscard]] std::vector<WireLine> recovery_trace() const {
        const std::scoped_lock lock{trace_mutex_};
        return trace_;
    }

    [[nodiscard]] std::vector<std::string> program_trace() const {
        const std::scoped_lock lock{trace_mutex_};
        return program_trace_;
    }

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
        if (statuses_before_alarm_ > 0) {
            --statuses_before_alarm_;
            if (statuses_before_alarm_ == 0) {
                force_alarm_ = true;
            }
        }
        if (force_alarm_) {
            state_ = State::alarm;
        }
        if (state_ == State::run && finish_job_) {
            state_ = State::idle;
        }
        auto line = "<" + std::string(state_name());
        if (report_position_) {
            constexpr double kMillimetersPerInch = 25.4;
            const auto scale = report_inches_ ? kMillimetersPerInch : 1.0;
            line += "|MPos:" + std::to_string(x_ / scale) + ',' + std::to_string(y_ / scale) + ',' +
                    std::to_string(z_ / scale);
            if (!std::exchange(omit_next_offset_, false)) {
                line += "|WCO:" + std::to_string(offset_x_.load() / scale) + ',' +
                        std::to_string(offset_y_.load() / scale) + ',' +
                        std::to_string(offset_z_.load() / scale);
            }
        }
        if (probe_reply_ == ProbeReply::stale && !std::exchange(stale_probe_sent_, true)) {
            reply("[PRB:4.000,6.000,-16.000:1]\r\n");
        }
        if (probe_reply_ == ProbeReply::already_triggered) {
            line += "|Pn:P";
        }
        reply(line + ">\r\n");
    }

    bool realtime(char byte) {
        if (byte == '!' || byte == '~' || byte == '\x85' || byte == '\x18') {
            const std::scoped_lock lock{trace_mutex_};
            command_trace_.emplace_back(1, byte);
        }
        switch (byte) {
            case '?':
                ++status_requests_;
                if (suppress_status_ || home_reply_pending_) {
                    ++suppressed_statuses_;
                } else {
                    status();
                }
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
                home_reply_pending_ = false;
                state_ = State::idle;
                if (!silence_reset_.exchange(false)) {
                    reply("Grbl 1.1h ['$' for help]\r\n");
                }
                return true;
            default:
                return false;
        }
    }

    void trace_line() {
        const std::scoped_lock lock{trace_mutex_};
        trace_.push_back({line_, Clock::now()});
    }

    [[nodiscard]] double coordinate(machine::Axis axis, double current) const {
        char letter = 'Z';
        if (axis == machine::Axis::x) {
            letter = 'X';
        } else if (axis == machine::Axis::y) {
            letter = 'Y';
        }
        const auto start = line_.find(letter);
        return start == std::string::npos ? current : std::stod(line_.substr(start + 1));
    }

    bool recovery_command() {
        if (line_.starts_with("G53G1")) {
            x_ = coordinate(machine::Axis::x, x_);
            y_ = coordinate(machine::Axis::y, y_);
            z_ = coordinate(machine::Axis::z, z_);
        } else if (!line_.starts_with("M5G21") && !line_.starts_with("M3S") &&
                   !line_.starts_with("G0G17")) {
            return false;
        }
        if (line_.starts_with("M3S") && alarm_on_spindle_.exchange(false)) {
            // Two Idle reports let the sender confirm the spindle command before the alarm.
            constexpr unsigned kSpindleAlarmStatus = 3;
            statuses_before_alarm_ = kSpindleAlarmStatus;
        }
        trace_line();
        return true;
    }

    bool managed_command() {
        if (!config_.managed_motion) {
            return false;
        }
        if (line_.starts_with("$J=G21G90G53")) {
            if (defer_managed_jog_.exchange(false)) {
                state_ = State::jog;
                reply("ok\r\n");
                return true;
            }
            x_ = coordinate(machine::Axis::x, x_);
            y_ = coordinate(machine::Axis::y, y_);
            z_ = coordinate(machine::Axis::z, z_);
        } else if (line_.starts_with("G10L20P0")) {
            if (line_.find('X') != std::string::npos) {
                offset_x_ = static_cast<int>(x_);
            }
            if (line_.find('Y') != std::string::npos) {
                offset_y_ = static_cast<int>(y_);
            }
            if (line_.find('Z') != std::string::npos) {
                offset_z_ = z_;
            }
        } else if (line_.starts_with("G21G10L20P1")) {
            offset_x_ = static_cast<int>(x_ - coordinate(machine::Axis::x, 0));
            offset_y_ = static_cast<int>(y_ - coordinate(machine::Axis::y, 0));
        } else if (line_.starts_with("M5G21G91G94G38.2")) {
            simulate_probe();
            return true;
        } else if (line_.starts_with("G21G90G10L20P0Z")) {
            if (probe_reply_ != ProbeReply::bad_offset) {
                offset_z_ = z_ - coordinate(machine::Axis::z, 0);
            }
        } else if (line_ == "G21G90G94G0" || line_ == "M5") {
            reply("ok\r\n");
            return true;
        } else if (accept_program_ && !line_.starts_with('$')) {
            x_ = coordinate(machine::Axis::x, x_ - offset_x_) + offset_x_;
            y_ = coordinate(machine::Axis::y, y_ - offset_y_) + offset_y_;
            z_ = coordinate(machine::Axis::z, z_ - offset_z_) + offset_z_;
            ++program_lines_;
            state_ = State::run;
        } else {
            return false;
        }
        reply("ok\r\n");
        return true;
    }

    void simulate_probe() {
        constexpr double kSettlingMm = 0.1;
        const auto mode = probe_reply_.load();
        if (mode == ProbeReply::missed) {
            force_alarm_ = true;
            reply("[PRB:4.000,6.000,-19.000:0]\r\nALARM:5\r\n");
            return;
        }
        if (mode == ProbeReply::stale) {
            reply("ok\r\n");
            return;
        }
        --z_;
        reply("[PRB:" + std::to_string(x_) + ',' + std::to_string(y_) + ',' + std::to_string(z_) +
              ":1]\r\n");
        z_ -= kSettlingMm;
        if (mode == ProbeReply::lost_position) {
            report_position_ = false;
        }
        reply("ok\r\n");
    }

    void execute_line() {
        {
            const std::scoped_lock lock{trace_mutex_};
            command_trace_.push_back(line_);
            if (!line_.starts_with('$')) {
                program_trace_.push_back(line_);
            }
        }
        if (!line_.starts_with('$') && reject_program_block_.exchange(false)) {
            reply("error:20\r\n");
            return;
        }
        if (managed_command()) {
            return;
        }
        if (execute_system_line()) {
            return;
        }
        if (line_.starts_with("$J=G91G21X")) {
            ++jogs_;
            state_ = State::jog;
        } else if (line_.starts_with("G1X")) {
            trace_line();
            ++program_lines_;
            state_ = State::run;
        } else if (accept_program_) {
            ++program_lines_;
            state_ = State::run;
        } else if (!line_.starts_with("G10L20P0") && !recovery_command()) {
            reply("error:20\r\n");
            return;
        }
        reply("ok\r\n");
    }

    bool execute_system_line() {
        if (line_ == "$I") {
            if (config_.grblhal) {
                reply("[FIRMWARE:grblHAL]\r\n");
            }
            reply(config_.gd32 ? "[VER:GD32 V2.1.20220827:]\r\n" : "[VER:1.1h.20190825:]\r\n");
            reply("[OPT:V,15,128]\r\n");
        } else if (line_ == "$$") {
            read_settings();
            return true;
        } else if (write_setting()) {
            return true;
        } else if (line_ == "$G") {
            ++mode_reads_;
            omit_next_offset_ = intermittent_offset_;
            if (mode_reads_ == 2 && change_offset_on_modes_) {
                ++offset_x_;
            }
            if (defer_modes_.exchange(false)) {
                modes_reply_pending_ = true;
            } else {
                reply_modes();
            }
            return true;
        } else if (line_ == "$#") {
            reply(config_.managed_motion ? "[TLO:0.000]\r\n[PRB:4.000,6.000,-16.000:1]\r\n"
                                         : "[TLO:0.000]\r\n");
        } else if (line_ == "$H") {
            ++homes_;
            if (silence_home_.exchange(false)) {
                home_reply_pending_ = true;
                return true;
            }
            state_ = State::idle;
        } else if (line_ == "$X") {
            force_alarm_ = false;
            state_ = State::idle;
        } else {
            return false;
        }
        reply("ok\r\n");
        return true;
    }

    void reply_modes() {
        reply(config_.managed_motion ? "[GC:G0 G54 G17 G21 G90 G94 M5 M9 T0 F100 S0]\r\nok\r\n"
                                     : "[GC:G0 G54 G17 G20 G91 G94 M5 M9 T0 F10 S0]\r\nok\r\n");
    }

    bool write_setting() {
        const bool x_travel = line_ == "$130=435";
        const bool y_travel = line_ == "$131=400";
        const bool z_travel = line_ == "$132=75";
        const bool soft_limits = line_ == "$20=0" || line_ == "$20=1";
        if (!x_travel && !y_travel && !z_travel && !soft_limits) {
            return false;
        }

        const auto mode = settings_write_reply_.exchange(SettingsWriteReply::ok);
        if (x_travel) {
            x_travel_mm_ =
                mode == SettingsWriteReply::mismatch ? kDriftedXTravelMm : kApprovedXTravelMm;
        } else if (z_travel) {
            z_travel_changed_ = true;
        } else if (soft_limits) {
            soft_limits_ = line_ == "$20=1";
        }
        if (mode == SettingsWriteReply::stall_readback) {
            settings_reply_ = SettingsReply::silent;
        } else if (mode == SettingsWriteReply::travel_drift) {
            x_travel_mm_ = kDriftedXTravelMm;
        }
        if (mode != SettingsWriteReply::silent) {
            reply("ok\r\n");
        }
        return true;
    }

    void read_settings() {
        const auto mode = settings_reply_.exchange(SettingsReply::complete);
        reply("$0=10\r\n$1=25\r\n$2=0\r\n$3=0\r\n$4=0\r\n$5=0\r\n$6=0\r\n");
        if (mode == SettingsReply::restart) {
            reply("Grbl 1.1h ['$' for help]\r\n");
            return;
        }
        if (mode == SettingsReply::silent) {
            return;
        }
        reply("$10=1\r\n$11=0.010\r\n$12=0.002\r\n");
        reply(report_inches_ ? "$13=1 (report inches,bool)\r\n" : "$13=0 (report inches,bool)\r\n");
        reply(soft_limits_ ? "$20=1\r\n" : "$20=0\r\n");
        reply("$21=1\r\n");
        reply(config_.homing_enabled ? "$22=1 (home cycle,bool)\r\n"
                                     : "$22=0 (home cycle,bool)\r\n");
        reply(
            "$23=3\r\n$24=25.000\r\n$25=500.000\r\n$26=250\r\n$27=2.000\r\n"
            "$30=10000\r\n$31=0\r\n$32=0\r\n"
            "$100=100.000 (x steps/mm)\r\n$101=100.000\r\n$102=100.000\r\n"
            "$110=1500.000\r\n$111=1500.000\r\n$112=500.000\r\n"
            "$120=10.000\r\n$121=10.000\r\n$122=10.000\r\n");
        reply("$130=" + std::to_string(x_travel_mm_.load()) + ".000\r\n$131=400.000\r\n");
        if (mode != SettingsReply::incomplete) {
            reply(z_travel_changed_ ? "$132=75.000\r\n" : "$132=80.000\r\n");
        }
        if (config_.gd32) {
            reply(
                "$103=123.450 (a steps/mm)\r\n$113=1500.000\r\n"
                "$123=10.000\r\n$133=360.000\r\n");
            reply(mode == SettingsReply::malformed ? "$700=\r\n" : "$700=42 (OEM setting)\r\n");
        }
        reply("ok\r\n");
    }

    void read(const std::stop_token& token) {
        std::array<char, kReadBufferBytes> buffer{};
        while (!token.stop_requested()) {
            if (home_reply_pending_ && finish_home_.exchange(false)) {
                home_reply_pending_ = false;
                state_ = State::idle;
                reply("ok\r\n");
            }
            if (modes_reply_pending_ && finish_modes_.exchange(false)) {
                modes_reply_pending_ = false;
                reply_modes();
            }
            if (release_status_.exchange(false)) {
                status();
            }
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
    const Config config_;
    std::string port_;
    std::string line_;
    State state_ = State::idle;
    static constexpr double kManagedHomeX = 4;
    static constexpr double kManagedHomeY = 6;
    static constexpr double kManagedHomeZ = -15;
    double x_ = config_.managed_motion ? kManagedHomeX : 0;
    double y_ = config_.managed_motion ? kManagedHomeY : 0;
    double z_ = config_.managed_motion ? kManagedHomeZ : kHomeZ;
    std::atomic_int offset_x_{0};
    std::atomic_int offset_y_{0};
    std::atomic<double> offset_z_{kHomeZ};
    std::atomic<ProbeReply> probe_reply_{ProbeReply::success};
    std::atomic_bool accept_program_{false};
    std::atomic_bool reject_program_block_{false};
    std::atomic_bool change_offset_on_modes_{false};
    std::atomic_bool intermittent_offset_{false};
    bool omit_next_offset_ = false;
    unsigned mode_reads_ = 0;
    bool modes_reply_pending_ = false;
    std::atomic_bool defer_modes_{false};
    std::atomic_bool finish_modes_{false};
    bool stale_probe_sent_ = false;
    std::atomic_bool defer_managed_jog_{false};
    std::atomic_bool report_position_{true};
    std::atomic_bool suppress_status_{false};
    std::atomic_bool silence_home_{false};
    std::atomic_bool finish_home_{false};
    std::atomic_bool release_status_{false};
    std::atomic_uint suppressed_statuses_{0};
    std::atomic_uint status_requests_{0};
    bool home_reply_pending_ = false;
    mutable std::mutex trace_mutex_;
    std::vector<WireLine> trace_;
    std::vector<std::string> command_trace_;
    std::vector<std::string> program_trace_;
    std::atomic<SettingsReply> settings_reply_{SettingsReply::complete};
    std::atomic<SettingsWriteReply> settings_write_reply_{SettingsWriteReply::ok};
    std::atomic_uint x_travel_mm_{kStockXTravelMm};
    bool z_travel_changed_ = false;
    std::atomic_bool soft_limits_{false};
    std::atomic_bool report_inches_{false};
    std::atomic_bool silence_reset_{false};
    std::atomic_uint program_lines_{0};
    std::atomic_uint cancellations_{0};
    std::atomic_uint homes_{0};
    std::atomic_uint holds_{0};
    std::atomic_uint jogs_{0};
    std::atomic_bool finish_job_{false};
    std::atomic_bool idle_on_hold_{false};
    std::atomic_bool force_alarm_{false};
    std::atomic_bool alarm_on_spindle_{false};
    unsigned statuses_before_alarm_ = 0;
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
void eventually(Probe probe, Clock::duration timeout = kWait) {
    const auto deadline = Clock::now() + timeout;
    while (Clock::now() < deadline) {
        if (probe()) {
            return;
        }
        std::this_thread::sleep_for(kInterval);
    }
    FAIL("condition did not become true before the process test deadline");
}

Json wait_operation(io::LocalClient& connection, const Json& operation,
                    Clock::duration timeout = kWait) {
    if (operation.value("outcome", "") != "accepted") {
        return operation;
    }
    Json out;
    eventually(
        [&] {
            out =
                request(connection, "operation", {{"operation_id", operation.at("operation_id")}});
            return out.value("outcome", "") != "accepted";
        },
        timeout);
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
    const TestController::Config controller_config;
    std::unique_ptr<TestController> controller;
    Path root = temporary.path();
    Path socket = root / "machine.sock";
    Path controller_port = root / "controller";
    Path program = root / "job.nc";
    Path config = root / "settings.toml";
    std::unique_ptr<Process> service;
    std::string machine_config;
    std::string envelope;
    std::string machine_id;
    std::string machine_dialect;

    struct MachineConfig {
        std::string_view text;
        std::string_view envelope =
            "verified=true\nx_min=-20\nx_max=20\ny_min=-20\ny_max=20\nz_min=-20\nz_max=0\n";
        TestController::Config controller{};
        std::string_view id = "test";
        std::string_view dialect = "grbl";
    };

    explicit Fixture(std::string_view power_config = {}) : Fixture(MachineConfig{}, power_config) {}

    explicit Fixture(MachineConfig machine, std::string_view power_config = {})
        : controller_config(machine.controller),
          machine_config(machine.text),
          envelope(machine.envelope),
          machine_id(machine.id),
          machine_dialect(machine.dialect) {
        std::ofstream(config)
            << "[job]\nmachine_profile='machine.toml'\njournal_root='jobs'\ncheckpoint_seconds=0\n"
            << power_config;
        std::ofstream(program) << "; Program fixture\nG1X2G21G90F100\n";
        start();
    }

    void restart() {
        service.reset();
        start();
    }

    void replace_controller(
        unsigned x_travel_mm = kStockXTravelMm,
        TestController::SettingsReply settings_reply = TestController::SettingsReply::complete) {
        auto replacement = std::make_unique<TestController>(controller_config);
        replacement->set_x_travel(x_travel_mm);
        replacement->settings_reply(settings_reply);
        const auto next_port = root / "controller.next";
        std::filesystem::create_symlink(replacement->port(), next_port);
        std::filesystem::rename(next_port, controller_port);
        controller = std::move(replacement);
    }

    void start() {
        replace_controller();
        std::ofstream(root / "machine.toml")
            << "[machine]\nid='" << machine_id << "'\nname='GRBL test fixture'\ncontroller='"
            << machine_dialect << "'\nport='" << controller_port.string() << "'\n[envelope]\n"
            << envelope << machine_config;
        service = spawn_service("service");
        eventually([this] {
            try {
                auto connection = client();
                const auto state = request(*connection, "status").at("state");
                if (controller_config.grblhal) {
                    return state.at("connection") == "ready" && state.at("dialect") == "grblhal";
                }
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

Json rejected_home(const Fixture& rig) {
    const auto output = rig.cli({"home"});
    REQUIRE(output.status == 1);
    auto result = Json::parse(output.output);
    REQUIRE_FALSE(result.contains("operation_id"));
    return result;
}

void check_busy_home(const Fixture& rig, const Json& active) {
    auto result = rejected_home(rig);
    CHECK(result.at("service_id") == active.at("service_id"));
    result.erase("service_id");
    const Json expected = {{"schema_version", core::kCommandSchema},
                           {"outcome", "rejected"},
                           {"reason", "the machine is busy or shutting down"},
                           {"reason_code", "busy"}};
    CHECK(result == expected);
    CHECK(rig.controller->homes() == 1);
    CHECK(rig.controller->holds() == 0);
}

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

void home(io::LocalClient& observer) {
    REQUIRE(
        wait_operation(observer, request(observer, "home", Json::object(), "home")).at("outcome") ==
        "completed");
}

void check_single_program_completed(const Fixture& rig, const Json& result) {
    CHECK(result.at("outcome") == "completed");
    CHECK(result.at("state_after").at("job").at("progress").at("completed") == 1);
    CHECK(rig.controller->program_lines() == 1);
    CHECK(rig.controller->homes() == 1);
}

void check_genmitsu_settings(const Json& details, const Json& discovered_state) {
    CHECK(details.at("machine_id") == "test");
    CHECK(details.at("epoch") == discovered_state.at("epoch"));
    const auto& settings = details.at("settings");
    constexpr std::size_t kReportedSettings = 39;
    CHECK(settings.size() == kReportedSettings);
    const Json expected = {{"20", "0"},         {"21", "1"},       {"103", "123.450"},
                           {"113", "1500.000"}, {"123", "10.000"}, {"130", "400.000"},
                           {"131", "400.000"},  {"132", "80.000"}, {"133", "360.000"},
                           {"700", "42"}};
    Json sample = Json::object();
    for (const auto& [key, value] : expected.items()) {
        sample[key] = settings.at(key);
    }
    CHECK(sample == expected);
}

void check_settings_failure(const Json& result, std::string_view outcome, std::string_view reason) {
    CHECK(result.at("outcome") == outcome);
    CHECK(result.at("reason") == reason);
    CHECK_FALSE(result.contains("details"));
}

TEST_CASE("CLI and socket settings read the full controller report each time", "[settings]") {
    const Fixture rig{Fixture::MachineConfig{.text = {}, .controller = {.gd32 = true}}};
    auto observer = rig.client();
    const auto discovery = request(*observer, "discover");
    const auto& commands = discovery.at("commands");
    REQUIRE(std::ranges::any_of(commands, [](const Json& entry) {
        return entry.at("command") == "settings" && entry.at("class") == "read" &&
               entry.at("available") == true;
    }));
    auto expected_wire = rig.controller->command_trace();

    const auto output = rig.cli({"settings"});
    REQUIRE(output.status == 0);
    const auto first = Json::parse(output.output);
    const auto& details = first.at("details");
    check_genmitsu_settings(details, discovery.at("state"));

    rig.controller->set_soft_limits(true);
    const auto submitted = request(*observer, "settings", Json::object(), "fresh-settings");
    REQUIRE(submitted.at("outcome") == "accepted");
    const auto second = wait_operation(*observer, submitted);
    CHECK(second.at("service_id") == discovery.at("service_id"));
    auto expected = details;
    expected.at("settings").at("20") = "1";
    CHECK(second.at("details") == expected);
    expected_wire.insert(expected_wire.end(), {"$$", "$$"});
    CHECK(rig.controller->command_trace() == expected_wire);
}

constexpr Fixture::MachineConfig kGenmitsuSettingsMachine{
    .text = {}, .controller = {.gd32 = true}, .id = "genmitsu-4040"};

Json write_setting(io::LocalClient& connection, unsigned setting_id, double value,
                   std::string_view request_id) {
    return request(connection, "settings-write", {{"setting_id", setting_id}, {"value", value}},
                   request_id);
}

void check_setting_result(const Json& result, Json expected) {
    expected["machine_id"] = "genmitsu-4040";
    expected["epoch"] = result.at("state_before").at("epoch");
    CHECK(result.at("details") == expected);
}

void wait_for_fresh_idle(io::LocalClient& observer) {
    eventually([&] {
        const auto state = request(observer, "status").at("state");
        const auto& controller = state.at("controller");
        return controller.is_object() && controller.at("fresh") == true &&
               controller.at("state") == "Idle";
    });
}

TEST_CASE("CLI and socket settings writes verify the Genmitsu readback", "[settings-write]") {
    Fixture rig{kGenmitsuSettingsMachine};
    auto observer = rig.client();
    const auto discovered = request(*observer, "discover");
    CHECK(std::ranges::any_of(discovered.at("commands"), [](const auto& spec) {
        return spec.at("command") == "settings-write" && spec.at("class") == "system" &&
               spec.at("arguments") == "setting_id,value";
    }));
    home(*observer);
    const auto premature = wait_operation(
        *observer, write_setting(*observer, kSoftLimitsSetting, 1, "enable-with-old-travel"));
    CHECK(premature.at("outcome") == "failed");
    CHECK(std::ranges::count(rig.controller->command_trace(), "$20=1") == 0);
    auto expected_wire = rig.controller->command_trace();
    const auto output = rig.cli({"settings-write", "130", "435.000"});
    REQUIRE(output.status == 0);
    const auto changed = Json::parse(output.output);
    CHECK(changed.at("outcome") == "completed");
    CHECK(changed.at("details").at("epoch") == discovered.at("state").at("epoch"));
    check_setting_result(changed, {{"setting_id", kXTravelSetting},
                                   {"previous", kStockXTravelMm},
                                   {"requested", kApprovedXTravelMm},
                                   {"observed", kApprovedXTravelMm}});
    expected_wire.insert(expected_wire.end(), {"$$", "$130=435", "$$"});
    CHECK(rig.controller->command_trace() == expected_wire);
    CHECK(changed.at("state_after").at("machine_reference") == false);
    CHECK(changed.at("state_after").at("verified_jog_envelope") == true);

    wait_for_fresh_idle(*observer);
    const auto jog = request(*observer, "jog", {{"axis", "x"}, {"distance_mm", 1}}, "unhomed-jog");
    CHECK(jog.at("outcome") == "rejected");
    const auto old_home = write_setting(*observer, kSoftLimitsSetting, 1, "enable-before-home");
    CHECK(old_home.at("reason_code") == "home_required");
    const auto changed_z = wait_operation(
        *observer,
        write_setting(*observer, kZTravelSetting, kApprovedZTravelMm, "change-z-travel"));
    CHECK(changed_z.at("outcome") == "completed");
    check_setting_result(changed_z, {{"setting_id", kZTravelSetting},
                                     {"previous", kStockZTravelMm},
                                     {"requested", kApprovedZTravelMm},
                                     {"observed", kApprovedZTravelMm}});
    wait_for_fresh_idle(*observer);
    const auto rehome =
        wait_operation(*observer, request(*observer, "home", Json::object(), "home-after-travel"));
    REQUIRE(rehome.at("outcome") == "completed");

    const auto enabled =
        wait_operation(*observer, write_setting(*observer, kSoftLimitsSetting, 1, "enable-limits"));
    CHECK(enabled.at("service_id") == discovered.at("service_id"));
    CHECK(enabled.at("outcome") == "completed");
    check_setting_result(
        enabled,
        {{"setting_id", kSoftLimitsSetting}, {"previous", 0}, {"requested", 1}, {"observed", 1}});
    const auto replay = write_setting(*observer, kSoftLimitsSetting, 1, "enable-limits");
    CHECK(replay == enabled);
    const auto disabled = wait_operation(
        *observer, write_setting(*observer, kSoftLimitsSetting, 0, "disable-limits"));
    CHECK(disabled.at("outcome") == "completed");
    check_setting_result(
        disabled,
        {{"setting_id", kSoftLimitsSetting}, {"previous", 1}, {"requested", 0}, {"observed", 0}});

    const auto report = wait_operation(
        *observer, request(*observer, "settings", Json::object(), "verify-written-settings"));
    REQUIRE(report.at("outcome") == "completed");
    CHECK(report.at("details").at("settings").at("130") == "435.000");
    CHECK(report.at("details").at("settings").at("132") == "75.000");
    CHECK(report.at("details").at("settings").at("20") == "0");
    CHECK(rig.controller->program_trace().empty());
    CHECK(rig.controller->homes() == 2);
}

TEST_CASE("Firmware travel writes preserve the installed program bounds", "[settings-write]") {
    Fixture rig{kGenmitsuSettingsMachine};
    auto observer = rig.client();
    const auto changed = wait_operation(
        *observer,
        write_setting(*observer, kXTravelSetting, kApprovedXTravelMm, "travel-for-preflight"));
    REQUIRE(changed.at("outcome") == "completed");
    wait_for_fresh_idle(*observer);
    home(*observer);
    std::ofstream(rig.program) << "G1X21G21G90F100\n";
    const auto run = wait_operation(
        *observer,
        request(*observer, "run", {{"file", rig.program.string()}}, "run-outside-profile"));
    CHECK(run.at("outcome") == "failed");
    CHECK(rig.controller->program_trace().empty());
}

TEST_CASE("Unsupported settings writes leave the controller untouched", "[settings-write]") {
    auto config = kGenmitsuSettingsMachine;
    unsigned setting_id = kXTravelSetting;
    double value = kApprovedXTravelMm;
    std::string_view outcome = "rejected";
    std::string_view reason = "invalid_value";
    SECTION("An invalid travel value") { value = kOvertravelXMillimeters; }
    SECTION("A read-only setting") {
        setting_id = kHardLimitsSetting;
        value = 1;
        reason = "unsupported_setting";
    }
    SECTION("An AltMill grblHAL controller") {
        config.id = "altmill-01";
        config.dialect = "grblhal";
        config.controller = {.grblhal = true};
        outcome = "unavailable";
        reason = "unsupported_controller";
    }
    SECTION("The installation ID cannot qualify another firmware build") {
        config.controller = {};
        outcome = "unavailable";
        reason = "unsupported_controller";
    }
    SECTION("The firmware build cannot qualify another installation") {
        config.id = "other-genmitsu";
        outcome = "unavailable";
        reason = "unsupported_controller";
    }
    Fixture rig{config};
    auto observer = rig.client();
    const auto before = rig.controller->command_trace();
    const auto result = write_setting(*observer, setting_id, value, "rejected-settings-write");
    CHECK(result.at("outcome") == outcome);
    CHECK(result.at("reason_code") == reason);
    CHECK_FALSE(result.contains("operation_id"));
    CHECK(rig.controller->command_trace() == before);
}

TEST_CASE("An Idle GRBL cannot accept a settings write while Sender stages a job",
          "[settings-write]") {
    Fixture rig{kGenmitsuSettingsMachine};
    auto observer = rig.client();
    home(*observer);
    rig.controller->suppress_status();
    const auto run =
        request(*observer, "run", {{"file", rig.program.string()}}, "stage-while-idle");
    REQUIRE(run.at("outcome") == "accepted");
    const auto status = request(*observer, "status").at("state");
    REQUIRE(status.at("controller").at("state") == "Idle");
    const auto denied =
        write_setting(*observer, kXTravelSetting, kApprovedXTravelMm, "settings-during-staging");
    CHECK(denied.at("outcome") == "rejected");
    CHECK(denied.at("reason_code") == "busy");
    CHECK_FALSE(denied.contains("operation_id"));
    CHECK(std::ranges::count(rig.controller->command_trace(), "$130=435") == 0);
}

TEST_CASE("A settings mismatch reports the changed value and retires the home",
          "[settings-write]") {
    Fixture rig{kGenmitsuSettingsMachine};
    auto observer = rig.client();
    home(*observer);
    rig.controller->settings_write_reply(TestController::SettingsWriteReply::mismatch);
    const auto result = wait_operation(
        *observer,
        write_setting(*observer, kXTravelSetting, kApprovedXTravelMm, "mismatched-write"));
    CHECK(result.at("outcome") == "failed");
    check_setting_result(result, {{"setting_id", kXTravelSetting},
                                  {"previous", kStockXTravelMm},
                                  {"requested", kApprovedXTravelMm},
                                  {"observed", kDriftedXTravelMm}});
    CHECK(result.at("state_after").at("machine_reference") == false);
    CHECK(rig.controller->program_trace().empty());
}

TEST_CASE("Soft limits verification catches a change in another travel setting",
          "[settings-write]") {
    Fixture rig{kGenmitsuSettingsMachine};
    auto observer = rig.client();
    rig.controller->set_x_travel(kApprovedXTravelMm);
    const auto changed_z = wait_operation(
        *observer,
        write_setting(*observer, kZTravelSetting, kApprovedZTravelMm, "travel-before-enable"));
    REQUIRE(changed_z.at("outcome") == "completed");
    wait_for_fresh_idle(*observer);
    home(*observer);
    rig.controller->settings_write_reply(TestController::SettingsWriteReply::travel_drift);
    const auto result = wait_operation(
        *observer, write_setting(*observer, kSoftLimitsSetting, 1, "enable-with-travel-drift"));
    CHECK(result.at("outcome") == "failed");
    check_setting_result(
        result,
        {{"setting_id", kSoftLimitsSetting}, {"previous", 0}, {"requested", 1}, {"observed", 1}});
    CHECK(result.at("state_after").at("machine_reference") == false);
    CHECK(rig.controller->program_trace().empty());
}

Json check_uncertain_setting(io::LocalClient& observer, const Json& operation,
                             std::uint64_t epoch) {
    const auto result =
        wait_operation(observer, operation, machine::SessionOptions::kDefaultReplyTimeout + kWait);
    CHECK(result.at("outcome") == "uncertain");
    check_setting_result(result, {{"setting_id", kXTravelSetting},
                                  {"previous", kStockXTravelMm},
                                  {"requested", kApprovedXTravelMm},
                                  {"observed", nullptr}});
    CHECK(result.at("details").at("epoch") == epoch);
    return result;
}

void wait_for_settings_reconnection(io::LocalClient& observer, std::uint64_t epoch) {
    eventually([&] {
        const auto state = request(observer, "status").at("state");
        return state.at("connection") == "ready" && state.at("report_units") == "mm" &&
               state.at("epoch") > epoch;
    });
    wait_for_fresh_idle(observer);
}

void check_write_after_reconciliation(const Fixture& rig, io::LocalClient& observer,
                                      const Json& uncertain) {
    const auto result =
        write_setting(observer, kXTravelSetting, kApprovedXTravelMm, "interrupted-settings-write");
    CHECK(result == uncertain);
    const auto next = wait_operation(
        observer, write_setting(observer, kZTravelSetting, kApprovedZTravelMm, "new-write"));
    CAPTURE(next.dump());
    CHECK(next.at("outcome") == "completed");
    CHECK(rig.controller->program_trace().empty());
}

TEST_CASE("A settings write with a lost acknowledgment is reconciled without replay",
          "[settings-write]") {
    Fixture rig{kGenmitsuSettingsMachine};
    auto observer = rig.client();
    const auto epoch = request(*observer, "status").at("state").at("epoch").get<std::uint64_t>();
    const auto original_reads = std::ranges::count(rig.controller->command_trace(), "$$");
    rig.controller->settings_write_reply(TestController::SettingsWriteReply::silent);
    const auto operation =
        write_setting(*observer, kXTravelSetting, kApprovedXTravelMm, "interrupted-settings-write");
    REQUIRE(operation.at("outcome") == "accepted");
    eventually(
        [&] { return std::ranges::count(rig.controller->command_trace(), "$130=435") == 1; });

    // Cross a full polling interval while the write remains unanswered.
    constexpr auto kPollingWindow = 400ms;
    const auto status_requests = rig.controller->status_requests();
    std::this_thread::sleep_for(kPollingWindow);
    CHECK(rig.controller->status_requests() == status_requests);
    const auto blocked = write_setting(*observer, kZTravelSetting, kApprovedZTravelMm,
                                       "write-while-waiting-for-reply");
    CHECK(blocked.at("reason_code") == "busy");

    const auto result = check_uncertain_setting(*observer, operation, epoch);
    wait_for_settings_reconnection(*observer, epoch);
    const auto wire = rig.controller->command_trace();
    CHECK(std::ranges::count(wire, "$$") == original_reads + 2);
    CHECK(std::ranges::count(wire, "$130=435") == 1);
    check_write_after_reconciliation(rig, *observer, result);
}

TEST_CASE(
    "A disconnect during settings verification requires complete readback before another write",
    "[settings-write]") {
    Fixture rig{kGenmitsuSettingsMachine};
    auto observer = rig.client();
    const auto epoch = request(*observer, "status").at("state").at("epoch").get<std::uint64_t>();
    const auto original_reads = std::ranges::count(rig.controller->command_trace(), "$$");
    rig.controller->settings_write_reply(TestController::SettingsWriteReply::stall_readback);
    const auto operation =
        write_setting(*observer, kXTravelSetting, kApprovedXTravelMm, "interrupted-settings-write");
    REQUIRE(operation.at("outcome") == "accepted");
    eventually([&] {
        return std::ranges::count(rig.controller->command_trace(), "$$") == original_reads + 2;
    });
    CHECK(std::ranges::count(rig.controller->command_trace(), "$130=435") == 1);
    rig.replace_controller(kApprovedXTravelMm, TestController::SettingsReply::incomplete);

    const auto result = check_uncertain_setting(*observer, operation, epoch);
    eventually([&] { return std::ranges::count(rig.controller->command_trace(), "$$") == 1; });
    eventually([&] {
        const auto denied = write_setting(*observer, kZTravelSetting, kApprovedZTravelMm,
                                          "write-before-reconciliation");
        return denied.value("reason_code", "") == "settings_unverified";
    });
    CHECK(std::ranges::count(rig.controller->command_trace(), "$132=75") == 0);

    wait_for_settings_reconnection(*observer, epoch);
    const auto wire = rig.controller->command_trace();
    CHECK(std::ranges::count(wire, "$$") == 2);
    CHECK(std::ranges::count(wire, "$130=435") == 0);
    check_write_after_reconciliation(rig, *observer, result);
}

TEST_CASE("Settings readback refreshes units and invalidates old motion evidence", "[settings]") {
    const Fixture rig;
    auto observer = rig.client();
    home(*observer);
    CHECK(request(*observer, "status").at("state").at("machine_reference") == true);

    rig.controller->set_report_inches();
    const auto result =
        wait_operation(*observer, request(*observer, "settings", Json::object(), "inch-settings"));
    REQUIRE(result.at("outcome") == "completed");
    CHECK(result.at("details").at("settings").at("13") == "1");
    const auto& state = result.at("state_after");
    CHECK((state.at("machine_reference") == false && state.at("controller").is_null() &&
           state.at("report_units") == "inch"));
    eventually([&] {
        const auto position = request(*observer, "status").at("state").at("position").at("machine");
        if (position.is_null()) {
            return false;
        }
        constexpr double kPositionToleranceMm = 0.001;
        return std::abs(position.at("z_mm").get<double>() - kHomeZ) < kPositionToleranceMm;
    });

    const auto run =
        request(*observer, "run", {{"file", rig.program.string()}}, "requires-new-reference");
    CHECK(wait_operation(*observer, run).at("outcome") != "completed");
    CHECK(rig.controller->program_lines() == 0);
}

TEST_CASE("An incomplete settings read invalidates contradicted unit evidence", "[settings]") {
    const Fixture rig;
    auto observer = rig.client();
    home(*observer);
    rig.controller->set_report_inches();
    rig.controller->settings_reply(TestController::SettingsReply::incomplete);

    const auto result = wait_operation(
        *observer, request(*observer, "settings", Json::object(), "incomplete-inch-settings"));
    check_settings_failure(result, "failed",
                           "controller settings report is incomplete or malformed");
    const auto& state = result.at("state_after");
    CHECK((state.at("machine_reference") == false && state.at("report_units").is_null()));
    eventually([&] {
        const auto current = request(*observer, "status").at("state");
        return current.at("report_units") == "inch" && current.at("machine_reference") == false;
    });
}

TEST_CASE("A settings request leaves a busy controller's active home in control", "[settings]") {
    const Fixture rig;
    rig.controller->silence_next_home();
    auto observer = rig.client();
    const auto accepted = request(*observer, "home", Json::object(), "busy-home");
    REQUIRE(accepted.at("outcome") == "accepted");
    eventually([&] { return rig.controller->homes() == 1; });
    const auto sent = rig.controller->command_trace();
    const auto result = request(*observer, "settings", Json::object(), "busy-settings");
    check_settings_failure(result, "rejected", "the machine is busy or shutting down");
    CHECK(result.at("reason_code") == "busy");
    CHECK(rig.controller->command_trace() == sent);
    CHECK(request(*observer, "status").at("outcome") == "completed");
    rig.controller->release_home();
    CHECK(wait_operation(*observer, accepted).at("outcome") == "completed");
}

TEST_CASE("A grblHAL controller does not receive the GRBL settings query", "[settings]") {
    const Fixture rig{Fixture::MachineConfig{.text = {}, .controller = {.grblhal = true}}};
    const auto sent = rig.controller->command_trace();
    const auto output = rig.cli({"settings"});
    REQUIRE(output.status == 1);
    const auto result = Json::parse(output.output);
    check_settings_failure(result, "unavailable", "controller settings require GRBL 1.1");
    CHECK(result.at("reason_code") == "unsupported_controller");
    CHECK(rig.controller->command_trace() == sent);
}

TEST_CASE("Incomplete or malformed settings never publish a partial report", "[settings]") {
    const Fixture rig{Fixture::MachineConfig{.text = {}, .controller = {.gd32 = true}}};
    auto observer = rig.client();
    auto reply = TestController::SettingsReply::incomplete;
    SECTION("A standard setting is missing") {}
    SECTION("A vendor record is malformed") { reply = TestController::SettingsReply::malformed; }
    rig.controller->settings_reply(reply);
    const auto result = wait_operation(
        *observer, request(*observer, "settings", Json::object(), "incomplete-settings"));
    check_settings_failure(result, "failed",
                           "controller settings report is incomplete or malformed");
    CHECK(request(*observer, "status").at("outcome") == "completed");

    home(*observer);
    rig.controller->release_job();
    const auto run =
        request(*observer, "run", {{"file", rig.program.string()}}, "run-after-settings");
    check_single_program_completed(rig, wait_operation(*observer, run));
}

TEST_CASE("Interrupted settings reads recover on the same controller connection", "[settings]") {
    Fixture rig{Fixture::MachineConfig{.text = {}, .controller = {.gd32 = true}}};
    auto observer = rig.client();
    const auto before = request(*observer, "status");
    const auto epoch = before.at("state").at("epoch");
    auto reply = TestController::SettingsReply::restart;
    std::string_view reason = "controller restarted";
    SECTION("The board restarts mid-report") {}
    SECTION("The board stops sending the report without a paired acknowledgment") {
        reply = TestController::SettingsReply::silent;
        reason = "command response timeout";
    }
    rig.controller->settings_reply(reply);
    const auto result = wait_operation(
        *observer, request(*observer, "settings", Json::object(), "interrupted-settings"),
        machine::SessionOptions::kDefaultReplyTimeout + kWait);
    check_settings_failure(result, "unavailable", reason);
    CHECK(result.at("state_after").at("controller").is_null());
    const auto disconnected = request(*observer, "settings", Json::object(), "offline-settings");
    CHECK(disconnected.at("outcome") == "unavailable");
    CHECK(disconnected.at("reason_code") == "controller_unavailable");

    eventually([&] {
        const auto state = request(*observer, "status").at("state");
        return state.at("connection") == "ready" && state.at("report_units") == "mm" &&
               state.at("epoch") > epoch;
    });
    rig.controller->set_soft_limits(true);
    const auto usable = wait_operation(
        *observer, request(*observer, "settings", Json::object(), "reconnected-settings"));
    REQUIRE(usable.at("outcome") == "completed");
    CHECK(usable.at("service_id") == before.at("service_id"));
    CHECK((usable.at("details").at("epoch") > epoch &&
           usable.at("details").at("settings").at("20") == "1"));
    home(*observer);
    rig.controller->release_job();
    const auto run =
        request(*observer, "run", {{"file", rig.program.string()}}, "run-after-reconnect");
    check_single_program_completed(rig, wait_operation(*observer, run));
}

TEST_CASE("Abort settles an alarmed settings read even without a reset reply", "[settings]") {
    const Fixture rig;
    auto observer = rig.client();
    rig.controller->alarm();
    eventually([&] {
        const auto state = request(*observer, "status").at("state");
        return state.at("connection") == "suspended" &&
               state.at("controller").at("state") == "Alarm";
    });
    rig.controller->settings_reply(TestController::SettingsReply::silent);
    const auto before = rig.controller->command_trace().size();
    const auto settings = request(*observer, "settings", Json::object(), "alarmed-settings");
    REQUIRE(settings.at("outcome") == "accepted");
    eventually([&] { return rig.controller->command_trace().size() == before + 1; });
    rig.controller->silence_next_reset();
    const auto abort = request(*observer, "abort", Json::object(), "abort-settings");
    REQUIRE(abort.at("outcome") == "accepted");
    const auto result = wait_operation(*observer, settings);
    check_settings_failure(result, "unavailable",
                           "operator requested controller reset during settings read");
}

TEST_CASE("Two CLI clients share one service, deduplicate a run and observe durable completion") {
    Fixture rig;
    auto observer = rig.client();
    home(*observer);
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
    check_busy_home(rig, result);
    const auto conflict = request(*observer, "run", {{"file", "/different.nc"}}, "operator-run");
    CHECK(conflict.at("outcome") == "conflict");

    hold_and_resume(*observer);
    rig.controller->release_job();
    check_single_program_completed(rig, wait_operation(*observer, result));
}

void home_and_zero(const Fixture& rig, io::LocalClient& observer) {
    home(observer);
    CHECK(rig.controller->homes() == 1);
    const auto zero =
        wait_operation(observer, request(observer, "zero", {{"axis", "all"}}, "zero"));
    CHECK(zero.at("outcome") == "completed");
}

constexpr Fixture::MachineConfig kManagedFixture{.text = {},
                                                 .controller = {.managed_motion = true}};

void zero_xy(io::LocalClient& client) {
    for (const auto* const axis : {"x", "y"}) {
        REQUIRE(
            wait_operation(client, request(client, "zero", {{"axis", axis}}, axis)).at("outcome") ==
            "completed");
    }
}

TEST_CASE("Saved G54 XY requires explicit restoration and fresh stationary readback") {
    Fixture rig{kManagedFixture};
    auto client = rig.client();
    home(*client);
    zero_xy(*client);
    const auto capture = Json::parse(rig.cli({"work-xy"}).output);
    REQUIRE(capture.at("outcome") == "completed");
    CHECK(capture.at("details").at("observed_xy_mm") == Json{{"x_mm", 4}, {"y_mm", 6}});
    const auto trace = rig.controller->program_trace();
    const std::vector<std::string> verify{"work-xy", "--x", "12", "--y", "15"};
    const auto mismatch = Json::parse(rig.cli(verify).output);
    REQUIRE(mismatch.at("outcome") == "failed");
    CHECK(mismatch.at("details").at("observed_xy_mm") ==
          capture.at("details").at("observed_xy_mm"));
    CHECK(rig.controller->program_trace() == trace);

    auto restore = verify;
    restore.emplace_back("--restore");
    const auto restored = Json::parse(rig.cli(restore).output);
    REQUIRE(restored.at("outcome") == "completed");
    CHECK(restored.at("details").at("restored") == true);
    CHECK(restored.at("details").at("observed_xy_mm") == Json{{"x_mm", 12}, {"y_mm", 15}});
    const auto& after = restored.at("state_after");
    const auto& before = capture.at("state_after");
    CHECK(after.at("position").at("machine") == before.at("position").at("machine"));
    CHECK(after.at("position").at("offset").at("z_mm") ==
          before.at("position").at("offset").at("z_mm"));
    CHECK(after.at("work_reference") == false);
    REQUIRE(rig.controller->program_trace().size() == trace.size() + 1);
    CHECK(rig.controller->program_trace().back() == "G21G10L20P1X-8.000000Y-9.000000");
}

TEST_CASE("Shutdown retires a pending G54 restore before delayed modal evidence") {
    Fixture rig{kManagedFixture};
    auto client = rig.client();
    home(*client);
    rig.controller->defer_next_modes();
    const auto request_result = request(
        *client, "work-xy", {{"x_mm", 12}, {"y_mm", 15}, {"restore", true}}, "delayed-restore");
    REQUIRE(request_result.at("outcome") == "accepted");
    eventually([&] {
        const auto trace = rig.controller->command_trace();
        return !trace.empty() && trace.back() == "$G";
    });
    rig.service->signal(SIGTERM);
    eventually([&] {
        try {
            auto observer = rig.client();
            request(*observer, "status");
            return false;
        } catch (const std::exception&) {
            return true;
        }
    });
    rig.controller->release_modes();
    CHECK(rig.service->wait() == 0);
    CHECK(rig.controller->program_trace().empty());
}

TEST_CASE("A fresh Z probe establishes work zero at the trigger with a plate offset", "[probe]") {
    Fixture rig{kManagedFixture};
    auto client = rig.client();
    home(*client);
    zero_xy(*client);
    const auto output = rig.cli({"probe-z", "4", "--feed", "60", "--plate-offset", "1.5"});
    const auto result = Json::parse(output.output);
    INFO(result.dump());
    REQUIRE(output.status == 0);
    REQUIRE(result.at("outcome") == "completed");
    const auto& details = result.at("details");
    CHECK(details.at("trigger_machine").at("z_mm") == -16);
    constexpr double kExpectedWorkZeroMm = -17.5;
    CHECK(details.at("work_offset").at("z_mm") == kExpectedWorkZeroMm);
    CHECK(details.at("work_offset").at("x_mm") == 4);
    CHECK(details.at("work_offset").at("y_mm") == 6);
    CHECK(result.at("state_after").at("work_reference") == true);
    const auto trace = rig.controller->command_trace();
    CHECK(std::ranges::find(trace, "M5G21G91G94G38.2Z-4.000000F60.000000") != trace.end());
    CHECK(std::ranges::find(trace, "G21G90G10L20P0Z1.400000") != trace.end());
}

TEST_CASE("Unverified Z probing never establishes work zero", "[probe]") {
    Fixture rig{kManagedFixture};
    auto client = rig.client();
    home(*client);
    zero_xy(*client);
    using Reply = TestController::ProbeReply;
    auto probe = Reply::success;
    SECTION("already asserted input") { probe = Reply::already_triggered; }
    SECTION("missed trigger") { probe = Reply::missed; }
    SECTION("position disappeared after contact") { probe = Reply::lost_position; }
    SECTION("offset readback mismatch") { probe = Reply::bad_offset; }
    SECTION("historical probe report from a preceding command") { probe = Reply::stale; }
    rig.controller->probe_reply(probe);
    const auto result = wait_operation(
        *client, request(*client, "probe-z",
                         {{"travel_mm", 4}, {"feed_mm_per_min", 60}, {"plate_offset_mm", 1}},
                         "blocked-probe"));
    CHECK(result.at("outcome") != "completed");
    CHECK(result.at("state_after").at("work_reference") == false);
    const auto trace = rig.controller->command_trace();
    const auto sent_probe = std::ranges::any_of(
        trace, [](const auto& line) { return line.find("G38.2") != std::string::npos; });
    const auto sent_offset = std::ranges::any_of(
        trace, [](const auto& line) { return line.starts_with("G21G90G10L20"); });
    CHECK(sent_probe == (probe != Reply::already_triggered));
    CHECK(sent_offset == (probe == Reply::bad_offset));
}

constexpr std::string_view kMarkerProgram =
    "G21G90\nG0Z0\nG0X2Y3\nG1X8Y3F100\nG1X8Y9\nG1X2Y9\nG1X2Y3\nM2\n";

std::vector<std::string> managed_motion_trace(const TestController& controller) {
    auto trace = controller.command_trace();
    std::erase_if(trace, [](const auto& line) {
        return (line.starts_with('$') && !line.starts_with("$J=")) ||
               line.starts_with("G10L20P0") || line.size() == 1;
    });
    return trace;
}

Json run_managed(const Fixture& rig, io::LocalClient& client, std::string_view kind,
                 double retract_mm = 10) {
    return request(client, "run",
                   {{"file", rig.program.string()},
                    {"managed", kind},
                    {"entry_x_mm", 2},
                    {"entry_y_mm", 3},
                    {"retract_z_mm", retract_mm}},
                   "managed-run");
}

TEST_CASE("Managed marker starts at declared entry and parks raised at work XY zero",
          "[managed-run]") {
    Fixture rig{kManagedFixture};
    auto client = rig.client();
    home_and_zero(rig, *client);
    std::ofstream(rig.program) << kMarkerProgram;
    rig.controller->accept_program();
    rig.controller->release_job();
    const auto output = rig.cli(
        {"run", rig.program.string(), "--managed", "marker", "--entry-x", "2", "--entry-y", "3"});
    const auto result = Json::parse(output.output);
    INFO(result.dump());
    REQUIRE(output.status == 0);
    REQUIRE(result.at("outcome") == "completed");
    const std::vector<std::string> expected{"$J=G21G90G53Z-5.000000F300.000000",
                                            "$J=G21G90G53X6.000000Y9.000000F300.000000",
                                            "$J=G21G90G53Z-15.000000F60.000000",
                                            "G21G90",
                                            "G0Z0",
                                            "G0X2Y3",
                                            "G1X8Y3F100",
                                            "G1X8Y9",
                                            "G1X2Y9",
                                            "G1X2Y3",
                                            "M2",
                                            "M5",
                                            "$J=G21G90G53Z-5.000000F300.000000",
                                            "$J=G21G90G53X4.000000Y6.000000F300.000000"};
    CHECK(managed_motion_trace(*rig.controller) == expected);
    CHECK(result.at("details").at("entry_machine") ==
          Json({{"x_mm", 6}, {"y_mm", 9}, {"z_mm", -15}, {"a", nullptr}}));
    CHECK(result.at("details").at("final_work") ==
          Json({{"x_mm", 0}, {"y_mm", 0}, {"z_mm", 10}, {"a", nullptr}}));
    const auto directory = rig.root / "jobs" / result.at("run_id").get<std::string>();
    const auto metadata = Json::parse(read_file(directory / "job.json"));
    const auto record =
        Json::parse(read_file(directory / metadata.at("latest_record").get<std::string>()));
    CHECK(metadata.at("managed_run").at("retract_z_mm") == 10);
    CHECK(metadata.at("managed_run").at("entry_moves").at(0).at("confirmed_machine").is_null());
    CHECK(record.at("managed_run").at("entry_moves").at(2).at("confirmed_machine").at("z_mm") ==
          -15);
    CHECK(record.at("managed_run").at("finish_moves").at(1).at("confirmed_machine").at("x_mm") ==
          4);
    CHECK(record.at("completed_lines") == 8);
}

TEST_CASE("Managed carve preserves the programmed approach and exit", "[managed-run]") {
    Fixture rig{kManagedFixture};
    auto client = rig.client();
    home_and_zero(rig, *client);
    std::ofstream(rig.program) << "G21G90\nG0Z4\nM3S5000\nG1Z-1F100\nG1X7\nG0Z9\nM2\n";
    rig.controller->accept_program();
    rig.controller->release_job();
    const auto result = wait_operation(*client, run_managed(rig, *client, "carve", 8));
    INFO(result.dump());
    REQUIRE(result.at("outcome") == "completed");
    const std::vector<std::string> expected{"$J=G21G90G53Z-7.000000F300.000000",
                                            "$J=G21G90G53X6.000000Y9.000000F300.000000",
                                            "G21G90",
                                            "G0Z4",
                                            "M3S5000",
                                            "G1Z-1F100",
                                            "G1X7",
                                            "G0Z9",
                                            "M2",
                                            "M5",
                                            "$J=G21G90G53X4.000000Y6.000000F300.000000"};
    CHECK(managed_motion_trace(*rig.controller) == expected);
    CHECK(result.at("details").at("retract_z_mm") == 8);
    CHECK(result.at("details").at("final_work").at("z_mm") == 9);
}

TEST_CASE("Invalid managed clearance or entry blocks all motion", "[managed-run]") {
    Fixture rig{kManagedFixture};
    auto client = rig.client();
    home_and_zero(rig, *client);
    std::ofstream(rig.program) << kMarkerProgram;
    auto retract = core::ManagedRunSettings::kDefaultRetractMm;
    SECTION("clearance above machine travel") {
        constexpr double kUnreachableRetractMm = 16;
        retract = kUnreachableRetractMm;
    }
    SECTION("rapid displaces the declared marker entry") {
        std::ofstream(rig.program) << "G21G90\nG0Z0\nG0X3Y3\nG1X8Y3F100\n";
    }
    SECTION("verified work offset changed before admission") {
        constexpr int kDriftedOffsetX = 5;
        rig.controller->report_offset_x(kDriftedOffsetX);
    }
    SECTION("linear move shorter than a controller step precedes a rapid") {
        std::ofstream(rig.program) << "G21G90\nG0Z0\nG1X2.002F60\nG0X12\nG1X13\n";
    }
    SECTION("diagonal sub-step movement cannot count as a marker stroke") {
        std::ofstream(rig.program)
            << "G21G90\nG0X1.996Y2.996\nG1X2.004Y3.004F60\nG0X12Y3\nG1X13Y3\n";
    }
    SECTION("a tiny partial arc cannot count as a full circle") {
        std::ofstream(rig.program) << "G21G90\nG3X2.0001Y3I0J1F60\nG0X12Y3\nG1X13Y3\n";
    }
    const auto result = wait_operation(*client, run_managed(rig, *client, "marker", retract));
    CHECK(result.at("outcome") == "failed");
    CHECK(managed_motion_trace(*rig.controller).empty());
}

void check_no_marker_finish(const TestController& controller) {
    const auto trace = managed_motion_trace(controller);
    CHECK(std::ranges::count_if(trace, [](const auto& line) { return line.starts_with("$J="); }) ==
          3);
    CHECK(std::ranges::find(trace, "M5") == trace.end());
}

void check_marker_hold(io::LocalClient& client, const Json& submitted) {
    const auto held =
        wait_operation(client, request(client, "hold", Json::object(), "held-marker"));
    REQUIRE(held.at("outcome") == "completed");
    CHECK(request(client, "operation", {{"operation_id", submitted.at("operation_id")}})
              .at("outcome") == "accepted");
}

void check_marker_abort(io::LocalClient& client, const Json& submitted) {
    const auto aborted =
        wait_operation(client, request(client, "abort", Json::object(), "aborted-marker"));
    CHECK(aborted.at("outcome") == "completed");
    CHECK(wait_operation(client, submitted).at("outcome") == "aborted");
}

TEST_CASE("Interrupted managed streaming never starts the normal finish", "[managed-run]") {
    Fixture rig{kManagedFixture};
    auto client = rig.client();
    home_and_zero(rig, *client);
    std::ofstream(rig.program) << kMarkerProgram;
    rig.controller->accept_program();
    const auto submitted = run_managed(rig, *client, "marker");
    REQUIRE(submitted.at("outcome") == "accepted");
    constexpr unsigned kMarkerBlocks = 8;
    eventually([&] { return rig.controller->program_lines() == kMarkerBlocks; });
    SECTION("confirmed hold remains gated") { check_marker_hold(*client, submitted); }
    SECTION("abort resets the controller") { check_marker_abort(*client, submitted); }
    SECTION("alarm invalidates the run") {
        rig.controller->alarm();
        CHECK(wait_operation(*client, submitted).at("outcome") == "interrupted");
    }
    check_no_marker_finish(*rig.controller);
}

TEST_CASE("Hold and abort during managed entry gate every remaining move", "[managed-run]") {
    Fixture rig{kManagedFixture};
    auto client = rig.client();
    home_and_zero(rig, *client);
    std::ofstream(rig.program) << kMarkerProgram;
    rig.controller->accept_program();
    rig.controller->defer_managed_jog();
    const auto run = run_managed(rig, *client, "marker");
    REQUIRE(run.at("outcome") == "accepted");
    eventually([&] {
        return request(*client, "status").at("state").at("controller").at("state") == "Jog";
    });
    std::string_view command;
    SECTION("hold cancels the jog and prevents streaming") { command = "hold"; }
    SECTION("abort completes after the reset banner") { command = "abort"; }
    const auto control =
        wait_operation(*client, request(*client, command, Json::object(), "entry-control"));
    CHECK(control.at("outcome") == (command == "abort" ? "completed" : "uncertain"));
    CHECK(wait_operation(*client, run).at("outcome") == "failed");
    CHECK(managed_motion_trace(*rig.controller) ==
          std::vector<std::string>{"$J=G21G90G53Z-5.000000F300.000000"});
}

TEST_CASE("A drained carve stops its spindle when the final position is unavailable",
          "[managed-run]") {
    Fixture rig{kManagedFixture};
    auto client = rig.client();
    home_and_zero(rig, *client);
    std::ofstream(rig.program) << "G21G90\nM3S5000\nG1Z-1F100\n";
    rig.controller->accept_program();
    const auto run = run_managed(rig, *client, "carve");
    REQUIRE(run.at("outcome") == "accepted");
    eventually([&] { return rig.controller->program_lines() == 3; });
    rig.controller->report_position(false);
    rig.controller->release_job();
    CHECK(wait_operation(*client, run).at("outcome") == "uncertain");
    const auto trace = managed_motion_trace(*rig.controller);
    CHECK(trace.back() == "M5");
    CHECK(std::ranges::count_if(trace, [](const auto& line) { return line.starts_with("$J="); }) ==
          2);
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
    auto observer = rig.client();
    home(*observer);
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
    auto before_restart = rig.client();
    home(*before_restart);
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

void check_home_pending_after_unsolicited_idle(const Fixture& rig, io::LocalClient& observer,
                                               const Json& accepted) {
    const auto sequence = request(observer, "status").at("state").at("controller").at("sequence");
    rig.controller->release_status();
    eventually([&] {
        return request(observer, "status").at("state").at("controller").at("sequence") > sequence;
    });
    CHECK(request(observer, "status").at("state").at("machine_reference") == false);
    CHECK(request(observer, "operation", {{"operation_id", accepted.at("operation_id")}})
              .at("outcome") == "accepted");
}

void check_completed_home(const Fixture& rig, const Json& accepted) {
    const auto lookup = rig.cli({"operation", accepted.at("operation_id").get<std::string>()});
    REQUIRE(lookup.status == 0);
    const auto completed = Json::parse(lookup.output);
    CHECK(completed.at("operation_id") == accepted.at("operation_id"));
    CHECK(completed.at("outcome") == "completed");
    const auto& final = completed.at("state_after");
    CHECK(final.at("machine_reference") == true);
    CHECK(final.at("controller").at("state") == "Idle");
    CHECK(final.at("controller").at("fresh") == true);
    CHECK(rig.controller->homes() == 1);
}

TEST_CASE("A silent homing cycle confirms only after its reply and a fresh status", "[homing]") {
    const Fixture rig;
    rig.controller->silence_next_home();
    auto observer = rig.client();
    const auto submitted = rig.cli({"--submit", "home"});
    REQUIRE(submitted.status == 0);
    const auto accepted = Json::parse(submitted.output);
    REQUIRE(accepted.at("outcome") == "accepted");
    eventually([&] { return rig.controller->homes() == 1; });
    check_busy_home(rig, accepted);
    check_home_pending_after_unsolicited_idle(rig, *observer, accepted);
    rig.controller->release_home();
    REQUIRE(wait_operation(*observer, accepted).at("outcome") == "completed");
    check_completed_home(rig, accepted);
}

void check_unavailable_home(const Fixture& rig, std::string_view reason_code) {
    const auto result = rejected_home(rig);
    CHECK(result.at("outcome") == "unavailable");
    CHECK(result.at("reason_code") == reason_code);
    CHECK(rig.controller->homes() == 0);
}

TEST_CASE("Homing reports unsupported controllers and unmet preconditions", "[homing]") {
    SECTION("Detected grblHAL is unsupported") {
        const Fixture rig{Fixture::MachineConfig{.text = {}, .controller = {.grblhal = true}}};
        check_unavailable_home(rig, "unsupported_controller");
    }
    SECTION("GRBL explicitly disables homing") {
        const Fixture rig{
            Fixture::MachineConfig{.text = {}, .controller = {.homing_enabled = false}}};
        check_unavailable_home(rig, "homing_disabled");
    }
    SECTION("GRBL stops reporting fresh status") {
        const Fixture rig;
        auto observer = rig.client();
        rig.controller->suppress_status();
        eventually([&] {
            const auto state = request(*observer, "status").at("state");
            return state.at("connection") == "ready" && state.at("controller").at("fresh") == false;
        });
        check_unavailable_home(rig, "stale_status");
    }
}

TEST_CASE("An explicit abort resets a silent home even after status becomes stale", "[homing]") {
    Fixture rig;
    rig.controller->silence_next_home();
    auto observer = rig.client();
    const auto accepted = request(*observer, "home", Json::object(), "abort-silent-home");
    REQUIRE(accepted.at("outcome") == "accepted");
    eventually([&] {
        return request(*observer, "status").at("state").at("controller").at("fresh") == false;
    });
    const auto aborted =
        wait_operation(*observer, request(*observer, "abort", Json::object(), "abort-home"));
    CHECK(aborted.at("outcome") == "completed");
    CHECK(request(*observer, "operation", {{"operation_id", accepted.at("operation_id")}})
              .at("outcome") == "interrupted");
    CHECK(request(*observer, "status").at("state").at("machine_reference") == false);
    CHECK(rig.controller->homes() == 1);
}

Json try_queue_home_behind_status(Fixture& rig, io::LocalClient& observer) {
    rig.controller->release_status();
    Json baseline = request(observer, "status");
    const auto sequence = baseline.at("state").at("controller").at("sequence");
    eventually([&] {
        baseline = request(observer, "status");
        const auto& controller = baseline.at("state").at("controller");
        return controller.at("sequence") > sequence && controller.at("fresh") == true;
    });
    const auto suppressed = rig.controller->suppressed_statuses();
    rig.controller->suppress_status();
    eventually([&] { return rig.controller->suppressed_statuses() > suppressed; });
    const auto home = send_message(observer, {{"schema_version", core::kCommandSchema},
                                              {"command", "home"},
                                              {"arguments", Json::object()},
                                              {"request_id", "queued-home"},
                                              {"service_id", baseline.at("service_id")}});
    REQUIRE(rig.controller->homes() == 0);
    return home;
}

void require_home_not_submitted(const Json& home) {
    REQUIRE(home.at("outcome") == "unavailable");
    REQUIRE(home.at("reason") == "waiting for a fresh supported controller status");
    REQUIRE_FALSE(home.contains("operation_id"));
}

Json queue_home_behind_status(Fixture& rig, io::LocalClient& observer) {
    constexpr unsigned kSetupAttempts = 3;
    Json home;
    for (unsigned attempt = 0; attempt < kSetupAttempts; ++attempt) {
        home = try_queue_home_behind_status(rig, observer);
        if (home.at("outcome") == "accepted") {
            break;
        }
        require_home_not_submitted(home);
    }
    REQUIRE(home.at("outcome") == "accepted");
    REQUIRE_FALSE(home.at("operation_id").get<std::string>().empty());
    return home;
}

TEST_CASE("Shutdown cancels a queued home before a delayed status can release it", "[homing]") {
    Fixture rig;
    auto observer = rig.client();
    queue_home_behind_status(rig, *observer);
    rig.service->signal(SIGTERM);
    eventually([&] {
        try {
            auto client = rig.client();
            request(*client, "status");
            return false;
        } catch (const std::exception&) {
            return true;
        }
    });
    rig.controller->release_status();
    CHECK(rig.service->wait() == 0);
    CHECK(rig.controller->homes() == 0);
}

TEST_CASE("UPS input loss cancels a queued home before a delayed status can release it",
          "[homing]") {
    TestNut ups;
    Fixture rig(ups.config());
    auto observer = rig.client();
    eventually([&] {
        return request(*observer, "status").at("state").at("power").at("allows_new_motion") == true;
    });
    const auto home = queue_home_behind_status(rig, *observer);
    ups.mode(TestNut::Mode::battery);
    CHECK(wait_operation(*observer, home).at("outcome") == "interrupted");
    rig.controller->release_status();
    eventually([&] {
        return request(*observer, "status").at("state").at("controller").at("fresh") == true;
    });
    ups.mode(TestNut::Mode::mains);
    eventually([&] {
        return request(*observer, "status").at("state").at("power").at("allows_new_motion") == true;
    });
    const auto rejected = request(*observer, "home", Json::object(), "after-home-power-loss");
    CHECK(rejected.at("outcome") == "rejected");
    CHECK(rejected.at("reason_code") == "reset_required");
    CHECK(rig.controller->homes() == 0);
}

Json start_power_job(Fixture& rig, io::LocalClient& observer) {
    eventually([&] {
        return request(observer, "status").at("state").at("power").at("allows_new_motion") == true;
    });
    home(observer);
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
    auto observer = rig.client();
    home(*observer);
    std::ofstream(rig.program) << "G1X2G21G90F100\nG1X3\n";
    rig.controller->reject_next_program_block();
    const auto rejected = rig.cli({"run", rig.program.string()});
    CHECK(rejected.status != 0);
    CHECK(rejected.errors.empty());
    const auto outcome = Json::parse(rejected.output);
    CHECK(outcome.at("outcome") == "failed");
    CHECK(outcome.at("reason") == "controller rejected source line 1");
    CHECK(rig.controller->program_trace() == std::vector<std::string>{"G1X2G21G90F100"});
}

TEST_CASE("A staged Mill UI drill file is checked before the first program block", "[preflight]") {
    // The unmodified export parks 100 mm above work zero. These are simulator bounds.
    constexpr std::string_view bounds =
        "verified=true\nx_min=0\nx_max=60\ny_min=0\ny_max=200\nz_min=-130\nz_max=0\n";
    Fixture rig{Fixture::MachineConfig{.text = {}, .envelope = bounds}};
    auto observer = rig.client();
    home(*observer);
    rig.controller->accept_program();
    rig.controller->report_intermittent_offset();
    constexpr int programmed_xy_offset = 5;
    constexpr int programmed_z_offset = -105;
    rig.controller->report_offset_x(programmed_xy_offset);
    rig.controller->report_offset_y(programmed_xy_offset);
    rig.controller->report_offset_z(programmed_z_offset);
    rig.controller->release_job();

    // mill_ui 979a76f4, calibration_coupon/output/drill-6.35mm.nc.
    const Path program = Path{SENTINEL_TEST_SOURCE_DIR} / "tests" / "fixtures" / "programs" /
                         "mill_ui_calibration_drill.nc";
    const auto exported = read_file(program);
    const auto parsed = core::parse_program(exported, machine::SessionOptions::kDefaultLineBytes);
    REQUIRE(std::holds_alternative<core::Program>(parsed));
    const auto& lines = std::get<core::Program>(parsed).lines;
    const auto done = rig.cli({"run", program.string()});
    REQUIRE(done.status == 0);
    const auto result = Json::parse(done.output);
    REQUIRE(result.at("outcome") == "completed");
    const auto run_id = result.at("run_id").get<std::string>();
    CHECK(read_file(rig.root / "jobs" / run_id / "program.nc") == exported);
    const auto wire = rig.controller->program_trace();
    REQUIRE(wire.size() == lines.size());
    CHECK(std::ranges::equal(wire, lines, {}, std::identity{}, &core::ProgramLine::text));

    rig.controller->report_offset_x(-programmed_xy_offset);
    const auto failed = wait_operation(
        *observer, request(*observer, "run", {{"file", program.string()}}, "shifted-offset"));
    CHECK(failed.at("outcome") == "failed");
    CHECK(failed.at("reason") == "source line 37: axis X outside the verified machine envelope");
    CHECK(rig.controller->program_trace() == wire);
}

TEST_CASE("Preflight failures leave the entire program off the wire", "[preflight]") {
    Fixture rig;
    auto observer = rig.client();
    home(*observer);
    std::string_view reason;
    SECTION("an arc crosses a limit between two in-range targets") {
        std::ofstream(rig.program) << "G21G90G17\nG0X-15Y-6\nG2X-15Y6I0J6F100\n";
        reason = "source line 3: axis X outside the verified machine envelope during arc sweep";
    }
    SECTION("a coordinate change cannot be evaluated") {
        std::ofstream(rig.program) << "G21G90\nG0X1\nG92X0\n";
        reason = "source line 3: cannot evaluate word G92";
    }
    SECTION("the controller omits position from its Idle reports") {
        rig.controller->report_position(false);
        reason = "run requires fresh controller position evidence";
    }
    SECTION("the offset changes after the geometry check") {
        rig.controller->change_offset_during_confirmation();
        reason = "starting position or work offset changed before program transmission";
    }
    const auto failed = wait_operation(
        *observer, request(*observer, "run", {{"file", rig.program.string()}}, "blocked"));
    CHECK(failed.at("outcome") == "failed");
    CHECK(failed.at("reason") == reason);
    CHECK(rig.controller->program_trace().empty());
}

TEST_CASE("A run requires both a verified envelope and a current home", "[preflight]") {
    constexpr std::string_view unverified =
        "verified=false\nx_min=-20\nx_max=20\ny_min=-20\ny_max=20\nz_min=-20\nz_max=0\n";
    SECTION("a configured but unverified envelope blocks a homed run") {
        Fixture rig{Fixture::MachineConfig{.text = {}, .envelope = unverified}};
        auto observer = rig.client();
        home(*observer);
        const auto rejected = rig.cli({"run", rig.program.string()});
        CHECK(rejected.status != 0);
        CHECK(Json::parse(rejected.output).at("reason") ==
              "run requires a verified machine envelope");
        CHECK(rig.controller->program_trace().empty());
    }
    SECTION("a verified envelope still requires a current home") {
        Fixture rig;
        const auto rejected = rig.cli({"run", rig.program.string()});
        CHECK(rejected.status != 0);
        CHECK(Json::parse(rejected.output).at("reason") ==
              "run requires a homed machine and verified report units");
        CHECK(rig.controller->program_trace().empty());
    }
}

constexpr std::string_view kRecoveryConfig =
    "\n[recovery]\nclearance_z_mm=3\ntraverse_feed_mm_per_min=500\n"
    "approach_feed_mm_per_min=120\ntolerance_mm=0.05\n"
    "soft_feed_percent=50\nsoft_distance_mm=4\n";
constexpr std::string_view kOldRun = "prior-run";
constexpr auto kOlderCheckpoint = 1U;
constexpr auto kNewerCheckpoint = 2U;
constexpr auto kResumeLine = 4U;
constexpr auto kJournalEpoch = 1U;
constexpr auto kRecoveryWarmup = 250ms;

std::string machine_recovery_config(std::chrono::milliseconds warmup = kRecoveryWarmup) {
    return std::string(kRecoveryConfig) + "spindle_warmup_ms=" + std::to_string(warmup.count()) +
           '\n';
}

core::JobRecord recovery_checkpoint(std::size_t count, std::size_t line) {
    core::ModalState modes;
    core::apply_program_modes(modes, "G21G90G17G94G54M3S9000G1F100");
    const core::Coordinates offset{0, 0, kHomeZ, std::nullopt};
    const auto target_x = count == kOlderCheckpoint ? 3.0 : 5.0;
    const core::Coordinates machine{target_x, 0, -6, std::nullopt};
    return {{core::JobState::draining, {count, count, count, line}, {}},
            kJournalEpoch,
            core::resolve_frames({machine, std::nullopt, offset, false}, true),
            modes,
            true,
            false};
}

Path seed_recovery_journal(const Fixture& rig) {
    std::ofstream(rig.program)
        << "(HEADER)\nG21G90G17G94G54M3S9000G1X3F100\n\nX5F200\nG1X8\nG1X9\n";
    core::JobSettings settings;
    settings.journal_root = rig.root / "jobs";
    io::Journal journal{settings};
    auto staged = journal.prepare(std::string(kOldRun), rig.program,
                                  machine::SessionOptions::kDefaultLineBytes);
    REQUIRE(std::holds_alternative<core::PreparedJob>(staged));
    REQUIRE_FALSE(journal.append(recovery_checkpoint(kOlderCheckpoint, 2)).has_value());
    REQUIRE_FALSE(journal.append(recovery_checkpoint(kNewerCheckpoint, kResumeLine)).has_value());
    return std::get<core::PreparedJob>(staged).staged;
}

Json recovery_request(io::LocalClient& connection, std::string_view verb, const Json& plan) {
    return wait_operation(connection,
                          request(connection, verb, {{"plan_id", plan}}, core::new_identifier()));
}

Json select_older_recovery(const Fixture& rig) {
    const auto result = rig.cli({"recover-plan", std::string(kOldRun), "--checkpoint",
                                 std::to_string(kOlderCheckpoint), "--soft"});
    INFO(result.output);
    REQUIRE(result.status == 0);
    return Json::parse(result.output).at("details");
}

constexpr auto kPositioningLines = 3U;

void check_positioning_wire(const TestController& controller) {
    const auto before = controller.recovery_trace();
    REQUIRE(before.size() == kPositioningLines);
    CHECK(before.at(0).text == "M5G21G90G17G91.1G94G54");
    CHECK(before.at(1).text == "G53G1Z-2.000000F500.000000");
    CHECK(before.at(2).text == "G53G1X3.000000Y0.000000F500.000000");
    CHECK(controller.program_lines() == 0);
}

void check_recovery_replay(const TestController& controller) {
    const auto wire = controller.recovery_trace();
    const std::vector<std::string> tail{"M3S9000.000000",
                                        "G53G1Z-6.000000F120.000000",
                                        "G0G17G91.1G94G21G90G54F100.000000",
                                        "G1X5F100.000000",
                                        "G1X8F100.000000",
                                        "G1X9F200.000000"};
    REQUIRE(wire.size() == kPositioningLines + tail.size());
    for (std::size_t index = 0; index < tail.size(); ++index) {
        CHECK(wire.at(kPositioningLines + index).text == tail.at(index));
    }
    CHECK(wire.at(kPositioningLines + 1).time - wire.at(kPositioningLines).time >= kRecoveryWarmup);
}

struct ExpectedRecoveryJournal {
    Json setup_id;
    Json hash;
    Path staged;
};

void check_recovery_journal(const Fixture& rig, const Json& replayed,
                            const ExpectedRecoveryJournal& expected) {
    const auto run = rig.root / "jobs" / replayed.at("run_id").get<std::string>();
    const auto metadata = Json::parse(read_file(run / "job.json"));
    CHECK(metadata.at("status") == "completed");
    CHECK(metadata.at("recovery").at("setup_approval") == expected.setup_id);
    CHECK(metadata.at("recovery").at("spindle_approval").at("operation_id") ==
          replayed.at("operation_id"));
    CHECK(metadata.at("file_hash") == expected.hash);
    CHECK(read_file(expected.staged) == read_file(run / "program.nc"));
}

TEST_CASE("Recovery rewinds to the next sendable line and waits for separate spindle approval",
          "[recovery]") {
    const Fixture rig(Fixture::MachineConfig{machine_recovery_config()});
    const auto staged = seed_recovery_journal(rig);
    auto client = rig.client();
    const auto latest =
        wait_operation(*client, request(*client, "recover-plan", {{"run_id", kOldRun}}, "newest"));
    REQUIRE(latest.at("outcome") == "completed");
    CHECK(latest.at("details").at("checkpoint").at("sequence") == kNewerCheckpoint);
    const auto plan = select_older_recovery(rig);
    CHECK(plan.at("next_source_line") == kResumeLine);
    CHECK(plan.at("checkpoint").at("sequence") == kOlderCheckpoint);
    CHECK_FALSE(plan.at("live_position_verified").get<bool>());
    const auto& plan_id = plan.at("plan_id");
    CHECK(recovery_request(*client, "recover-setup", plan_id).at("outcome") == "rejected");
    CHECK(recovery_request(*client, "recover", plan_id).at("outcome") == "rejected");
    CHECK(recovery_request(*client, "recover-spindle", plan_id).at("outcome") == "rejected");
    REQUIRE(rig.controller->recovery_trace().empty());
    home_and_zero(rig, *client);

    const auto setup = recovery_request(*client, "recover-setup", plan_id);
    INFO(setup.dump());
    REQUIRE(setup.at("outcome") == "completed");
    CHECK(setup.at("details").at("path_machine_mm").at("approach").at("z_mm") == -6);
    const auto positioned = recovery_request(*client, "recover", plan_id);
    INFO(positioned.dump());
    REQUIRE(positioned.at("outcome") == "completed");
    CHECK(positioned.at("state_after").at("recovery").at("awaiting_spindle_approval") == true);
    check_positioning_wire(*rig.controller);
    rig.controller->release_job();
    const auto replayed = recovery_request(*client, "recover-spindle", plan_id);
    INFO(replayed.dump());
    REQUIRE(replayed.at("outcome") == "completed");
    CHECK(replayed.at("run_id") == positioned.at("run_id"));
    CHECK(replayed.at("operation_id") != positioned.at("operation_id"));
    check_recovery_replay(*rig.controller);
    check_recovery_journal(rig, replayed, {setup.at("operation_id"), plan.at("file_hash"), staged});
}

void approve_replay_after_reset(io::LocalClient& client, const Json& plan) {
    REQUIRE(wait_operation(client, request(client, "home", Json::object(), "home-for-replay"))
                .at("outcome") == "completed");
    REQUIRE(wait_operation(client, request(client, "zero", {{"axis", "all"}}, "zero-for-replay"))
                .at("outcome") == "completed");
    REQUIRE(recovery_request(client, "recover-setup", plan).at("outcome") == "completed");
    REQUIRE(recovery_request(client, "recover", plan).at("outcome") == "completed");
}

TEST_CASE("Failed managed entry cannot attach its plan to a later checkpoint replay",
          "[recovery]") {
    const Fixture rig(Fixture::MachineConfig{machine_recovery_config()});
    static_cast<void>(seed_recovery_journal(rig));
    auto client = rig.client();
    home_and_zero(rig, *client);
    std::ofstream(rig.program) << kMarkerProgram;
    constexpr double kReachableRetractMm = 2;
    const auto failed =
        wait_operation(*client, run_managed(rig, *client, "marker", kReachableRetractMm));
    REQUIRE(failed.at("outcome") == "failed");
    CHECK(failed.at("reason") == "managed move or spindle stop was not acknowledged");

    REQUIRE(rig.cli({"abort"}).status == 0);
    eventually([&] { return request(*client, "status").at("state").at("report_units") == "mm"; });
    const auto plan = select_older_recovery(rig).at("plan_id");
    approve_replay_after_reset(*client, plan);
    rig.controller->release_job();
    const auto replay = recovery_request(*client, "recover-spindle", plan);
    REQUIRE(replay.at("outcome") == "completed");
    const auto directory = rig.root / "jobs" / replay.at("run_id").get<std::string>();
    const auto metadata = Json::parse(read_file(directory / "job.json"));
    const auto record =
        Json::parse(read_file(directory / metadata.at("latest_record").get<std::string>()));
    CHECK_FALSE(record.contains("managed_run"));
    CHECK_FALSE(replay.contains("details"));
}

TEST_CASE("Checkpoint recovery rejects missing position, offset drift and modified staged bytes",
          "[recovery]") {
    const Fixture rig(Fixture::MachineConfig{machine_recovery_config()});
    const auto staged = seed_recovery_journal(rig);
    auto client = rig.client();
    const auto plan_id = select_older_recovery(rig).at("plan_id");
    home_and_zero(rig, *client);
    rig.controller->report_position(false);
    eventually([&] {
        const auto state = request(*client, "status").at("state");
        return state.at("position").at("machine").is_null();
    });
    CHECK(recovery_request(*client, "recover-setup", plan_id).at("reason") ==
          "current machine position and work offset are unknown");
    rig.controller->report_offset_z(-4);
    rig.controller->report_position(true);
    eventually([&] {
        const auto state = request(*client, "status").at("state");
        const auto offset = state.at("position").at("offset");
        return offset.is_object() && offset.at("z_mm") == -4;
    });
    CHECK(recovery_request(*client, "recover-setup", plan_id).at("reason") ==
          "restored work offset differs from the checkpoint; verify the original work zero");
    rig.controller->report_offset_z(kHomeZ);
    eventually([&] {
        const auto state = request(*client, "status").at("state");
        return state.at("position").at("offset").at("z_mm") == kHomeZ;
    });
    REQUIRE(recovery_request(*client, "recover-setup", plan_id).at("outcome") == "completed");
    std::ofstream(staged, std::ios::app) << "\n(comment edit)\n";
    CHECK(recovery_request(*client, "recover", plan_id).at("reason") ==
          "staged program identity mismatch");
    CHECK(rig.controller->recovery_trace().empty());
    const auto reassessment = wait_operation(
        *client, request(*client, "recover-plan", {{"run_id", kOldRun}}, "modified"));
    CHECK(reassessment.at("reason") == "staged program identity mismatch");
}

TEST_CASE("Checkpoint recovery refuses a formerly verified position when status goes stale",
          "[recovery]") {
    const Fixture rig(Fixture::MachineConfig{machine_recovery_config()});
    static_cast<void>(seed_recovery_journal(rig));
    auto client = rig.client();
    const auto plan = select_older_recovery(rig).at("plan_id");
    home_and_zero(rig, *client);
    REQUIRE(recovery_request(*client, "recover-setup", plan).at("outcome") == "completed");
    rig.controller->suppress_status();
    eventually([&] {
        return request(*client, "status").at("state").at("controller").at("fresh") == false;
    });
    CHECK(recovery_request(*client, "recover", plan).at("outcome") == "rejected");
    CHECK(rig.controller->recovery_trace().empty());
}

TEST_CASE("An alarm during spindle warm-up leaves the original checkpoint assessable",
          "[recovery]") {
    const Fixture rig(Fixture::MachineConfig{machine_recovery_config(2s)});
    static_cast<void>(seed_recovery_journal(rig));
    auto client = rig.client();
    auto plan = select_older_recovery(rig).at("plan_id");
    home_and_zero(rig, *client);
    REQUIRE(recovery_request(*client, "recover-setup", plan).at("outcome") == "completed");
    const auto positioned = recovery_request(*client, "recover", plan);
    REQUIRE(positioned.at("outcome") == "completed");
    rig.controller->alarm_on_spindle_warmup();
    const auto starting = request(*client, "recover-spindle", {{"plan_id", plan}}, "start-spindle");
    REQUIRE(starting.at("outcome") == "accepted");
    const auto interrupted = wait_operation(*client, starting);
    INFO(interrupted.dump());
    REQUIRE(interrupted.at("outcome") == "failed");
    const auto wire = rig.controller->recovery_trace();
    CHECK((wire.size() == kPositioningLines + 1 && wire.back().text == "M3S9000.000000"));
    const auto journal =
        rig.root / "jobs" / positioned.at("run_id").get<std::string>() / "job.json";
    eventually([&] { return Json::parse(read_file(journal)).at("status") == "interrupted"; });
    CHECK(recovery_request(*client, "recover-spindle", plan).at("outcome") == "rejected");
    const auto reassessed = select_older_recovery(rig);
    CHECK(reassessed.at("plan_id") != plan);
    CHECK_FALSE(reassessed.at("controller_idle").get<bool>());
}

}  // namespace
}  // namespace sentinel::tests
