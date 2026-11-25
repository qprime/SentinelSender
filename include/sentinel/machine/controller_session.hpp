#ifndef SENTINEL_MACHINE_CONTROLLER_SESSION_HPP
#define SENTINEL_MACHINE_CONTROLLER_SESSION_HPP

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <variant>

#include <boost/asio/any_io_executor.hpp>

#include "sentinel/machine/byte_stream.hpp"
#include "sentinel/machine/controller_commands.hpp"
#include "sentinel/machine/controller_protocol.hpp"

namespace sentinel::machine {

enum class SessionState : std::uint8_t { disconnected, probing, ready, suspended, faulted };
enum class SessionReason : std::uint8_t {
    none,
    stopped,
    io_error,
    timeout,
    status_timeout,
    reply_timeout,
    controller_reset,
    controller_alarm,
    program_error,
    unsupported_firmware,
    control_unavailable
};

enum class RealtimeCommand : std::uint8_t { hold, resume, reset, jog_cancel };
enum class PositionEvidence : std::uint8_t { unknown, reported };
enum class LineResult : std::uint8_t {
    queued,
    transmitted,
    acknowledged,
    rejected,
    late_acknowledged,
    late_rejected,
    invalid,
    backpressure,
    unavailable,
    start_evidence_changed,
    cancelled,
    uncertain
};

struct LineId {
    std::uint64_t value;
    friend bool operator==(LineId, LineId) = default;
};

struct StatusRequestId {
    std::uint64_t value;
};

struct SessionChange {
    std::uint64_t epoch = 0;
    SessionState state = SessionState::disconnected;
    SessionReason reason = SessionReason::none;
    boost::system::error_code error;
};

struct SessionNotice {
    std::uint64_t epoch = 0;
    SessionReason reason = SessionReason::none;
    std::optional<StatusRequestId> request;
};

struct CapabilityObservation {
    std::uint64_t epoch = 0;
    ControllerCapabilities capabilities;
    std::optional<std::size_t> receive_window;
};

struct StatusObservation {
    std::uint64_t epoch = 0;
    std::uint64_t sequence = 0;
    std::chrono::steady_clock::time_point observed_at;
    std::optional<StatusRequestId> request;
    PositionEvidence position = PositionEvidence::unknown;
    StatusReport report;
};

struct ProgramStartProof {
    std::uint64_t epoch = 0;
    std::uint64_t status_sequence = 0;
    std::chrono::steady_clock::time_point expires_at;
};

struct LineEvent {
    std::uint64_t epoch = 0;
    LineId line{0};
    LineResult result = LineResult::unavailable;
    std::optional<unsigned> controller_error;
};

struct ModesObservation {
    std::uint64_t epoch = 0;
    LineId line{0};
    core::ModalState modes;
};

struct SettingsObservation {
    std::uint64_t epoch = 0;
    LineId line{0};
    std::optional<core::Units> report_units;
    std::optional<bool> homing_enabled;
    std::array<std::optional<double>, 3> steps_per_mm{};
    std::optional<double> arc_tolerance_mm;
    bool full_report = false;
    std::optional<std::map<unsigned, std::string>> report;

    [[nodiscard]] std::optional<double> value(unsigned setting_id) const;
};

struct ToolLengthObservation {
    std::uint64_t epoch;
    LineId line;
    double reported_offset;
};

struct ProbeObservation {
    std::uint64_t epoch = 0;
    LineId line{0};
    ProbeReport result;
};

using SessionEvent =
    std::variant<SessionChange, SessionNotice, CapabilityObservation, StatusObservation, LineEvent,
                 Alarm, Startup, ControllerMessage, ModesObservation, SettingsObservation,
                 ToolLengthObservation, ProbeObservation>;

struct SessionOptions {
    static constexpr std::chrono::seconds kDefaultReplyTimeout{10};
    static constexpr std::size_t kDefaultLineBytes = 79;

    std::chrono::milliseconds transport_timeout{std::chrono::seconds{2}};
    std::chrono::milliseconds status_timeout{std::chrono::seconds{2}};
    std::chrono::milliseconds reply_timeout{kDefaultReplyTimeout};
    std::size_t max_line_bytes = kDefaultLineBytes;
};

class ControllerSession {
 public:
    using EventHandler = std::function<void(SessionEvent)>;

    ControllerSession(const boost::asio::any_io_executor& executor,
                      std::unique_ptr<ByteStream> stream, EventHandler events,
                      SessionOptions options = {});
    ~ControllerSession();

    ControllerSession(const ControllerSession&) = delete;
    ControllerSession& operator=(const ControllerSession&) = delete;
    ControllerSession(ControllerSession&&) = delete;
    ControllerSession& operator=(ControllerSession&&) = delete;

    // Commands and observed events run on the session's serialized executor.
    void open();
    void close();
    void release_idle_gate();
    void retire_program();
    void submit_first_line(LineId line_id, std::string line, ProgramStartProof proof);
    void submit_line(LineId line_id, std::string line);
    void submit_command(LineId line_id, ControllerCommand command);
    void submit_verified_command(LineId line_id, ControllerCommand command,
                                 ProgramStartProof idle_proof, std::stop_token cancellation);
    void submit_settings_write(LineId line_id, WriteSetting write, ProgramStartProof idle_proof,
                               std::stop_token cancellation = {});
    void request_status(StatusRequestId request);
    void send_realtime(RealtimeCommand command);

 private:
    class State;
    std::shared_ptr<State> state_;
};

}  // namespace sentinel::machine

#endif  // SENTINEL_MACHINE_CONTROLLER_SESSION_HPP
