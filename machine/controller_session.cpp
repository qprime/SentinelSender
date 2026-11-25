#include "sentinel/machine/controller_session.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <deque>
#include <string_view>
#include <utility>

#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>

namespace sentinel::machine {
namespace {

using Clock = std::chrono::steady_clock;
using ErrorCode = boost::system::error_code;

constexpr std::size_t kMaximumWindow = 65535;
constexpr std::size_t kControlQueueLimit = 8;
constexpr auto kProbeReplyTimeout = std::chrono::milliseconds{40000};
constexpr auto kHomeReplyTimeout = std::chrono::milliseconds{90000};
constexpr std::string_view kStepsSettingPrefix{"$100="};
// The standard GRBL 1.1 IDs establish a minimum for a full report.
constexpr auto kGrblSettings = std::to_array<unsigned>({
    0,  1,  2,  3,  4,  5,   6,   10,  11,  12,  13,  20,  21,  22,  23,  24,  25,
    26, 27, 30, 31, 32, 100, 101, 102, 110, 111, 112, 120, 121, 122, 130, 131, 132,
});

enum class Probe : std::uint8_t { initial_status, identity, ready_status, complete };
enum class WriteKind : std::uint8_t { status, hold, resume, reset, identity, program, jog_cancel };

struct ControlWrite {
    WriteKind kind;
    std::optional<StatusRequestId> request;
};

struct PendingLine {
    LineId line_id;
    std::string bytes;
    std::optional<Clock::time_point> deadline;
    bool uncertain = false;
    std::optional<ControllerCommand> command;
    std::optional<ProgramStartProof> start_proof;
    std::stop_token cancellation;
};

struct Deadline {
    boost::asio::steady_timer timer;
    std::uint64_t token = 0;

    void cancel() {
        ++token;
        timer.cancel();
    }
};

bool is_probe_state(ControllerState state) {
    return state == ControllerState::idle || state == ControllerState::alarm;
}

bool is_program_state(ControllerState state) {
    return state == ControllerState::idle || state == ControllerState::run;
}

bool is_program_line(std::string_view line) {
    return !line.empty() && std::ranges::all_of(line, [](char byte) {
        return (byte == '\t' || (byte >= ' ' && byte <= '~')) && byte != '!' && byte != '~' &&
               byte != '?' && byte != '$';
    });
}

std::optional<double> read_decimal(std::string_view value) {
    if (value.empty()) {
        return std::nullopt;
    }
    double number{};
    const auto* end = std::to_address(value.end());
    const auto parsed = std::from_chars(value.data(), end, number, std::chars_format::fixed);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(number)) {
        return std::nullopt;
    }
    return number;
}

std::string_view without_setting_description(std::string_view text) {
    const auto description = text.find(" (");
    if (description != std::string_view::npos && text.find(')', description) == text.size() - 1) {
        return text.substr(0, description);
    }
    return text;
}

bool collect_setting(std::string_view text, std::map<unsigned, std::string>& report) {
    const auto separator = text.find('=');
    if (!text.starts_with('$') || separator == std::string_view::npos || separator <= 1) {
        return false;
    }
    unsigned setting_id = 0;
    const auto* end = text.data() + separator;
    const auto parsed = std::from_chars(text.data() + 1, end, setting_id);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
        return false;
    }
    const auto value = text.substr(separator + 1);
    if (value.empty() || value.find(" (") != std::string_view::npos ||
        !std::ranges::all_of(value, [](char byte) { return byte >= ' ' && byte <= '~'; }) ||
        (std::ranges::binary_search(kGrblSettings, setting_id) && !read_decimal(value))) {
        return false;
    }
    return report.try_emplace(setting_id, value).second;
}

char realtime_byte(WriteKind kind) {
    switch (kind) {
        case WriteKind::status:
            return '?';
        case WriteKind::hold:
            return '!';
        case WriteKind::resume:
            return '~';
        case WriteKind::reset:
            return '\x18';
        case WriteKind::jog_cancel:
            return '\x85';
        case WriteKind::identity:
        case WriteKind::program:
            return '\0';
    }
    return '\0';
}

}  // namespace

std::optional<double> SettingsObservation::value(unsigned setting_id) const {
    if (!report) {
        return std::nullopt;
    }
    const auto setting = report->find(setting_id);
    return setting == report->end() ? std::nullopt : read_decimal(setting->second);
}

class ControllerSession::State : public std::enable_shared_from_this<State> {
 public:
    State(const boost::asio::any_io_executor& executor, std::unique_ptr<ByteStream> stream,
          EventHandler events, SessionOptions options)
        : strand_(boost::asio::make_strand(executor)),
          transport_timer_{boost::asio::steady_timer{strand_}},
          reply_timer_{boost::asio::steady_timer{strand_}},
          status_timer_{boost::asio::steady_timer{strand_}},
          stream_(std::move(stream)),
          events_(std::move(events)),
          options_(options) {}

    template <typename Operation>
    void post(Operation operation) {
        boost::asio::post(strand_, [weak = weak_from_this(), operation = std::move(operation)] {
            if (auto state = weak.lock()) {
                operation(*state);
            }
        });
    }

    void open() {
        if (active()) {
            return;
        }
        ++epoch_;
        capabilities_ = {};
        probe_ = Probe::initial_status;
        status_reliable_ = true;
        ever_observed_status_ = false;
        alarm_clear_acknowledged_ = false;
        paused_ = false;
        program_retired_ = false;
        guarded_program_ = false;
        controller_state_ = ControllerState::unknown;
        change(SessionState::probing);
        arm_transport_timeout();
        stream_->async_open(strand_, [weak = weak_from_this(), epoch = epoch_](ErrorCode error) {
            if (auto state = weak.lock()) {
                state->post([epoch, error](State& self) {
                    if (self.current(epoch)) {
                        self.on_open(error);
                    }
                });
            }
        });
    }

    void close() {
        if (active() || state_ == SessionState::faulted) {
            end(SessionState::disconnected, SessionReason::stopped);
        }
    }

    void release_idle_gate() {
        if (state_ == SessionState::ready && controller_state_ == ControllerState::idle &&
            pending_.empty()) {
            paused_ = false;
            program_retired_ = false;
            guarded_program_ = false;
        }
    }

    void retire_program() {
        program_retired_ = true;
        std::erase_if(controls_,
                      [](const ControlWrite& item) { return item.kind == WriteKind::resume; });
        // Keep dispatched lines in FIFO order so later replies cannot attach to a new job.
        for (auto& line : pending_) {
            if (line.command) {
                continue;
            }
            if (!line.deadline) {
                reserved_ -= line.bytes.size();
                publish_line(line.line_id, LineResult::cancelled);
            } else if (!line.uncertain) {
                line.uncertain = true;
                publish_line(line.line_id, LineResult::uncertain);
            }
        }
        std::erase_if(pending_,
                      [](const PendingLine& line) { return !line.command && !line.deadline; });
    }

    void submit_line(LineId line_id, const std::string& line) {
        if (state_ != SessionState::ready || paused_ || program_retired_ || command_pending() ||
            !is_program_state(controller_state_)) {
            publish_line(line_id, LineResult::unavailable);
            return;
        }
        // A rejected block can leave GRBL in a different coordinate or motion state.
        if (guarded_program_ && !pending_.empty()) {
            publish_line(line_id, LineResult::backpressure);
            return;
        }
        if (line.size() > options_.max_line_bytes || !is_program_line(line) ||
            std::ranges::any_of(
                pending_, [line_id](const PendingLine& item) { return item.line_id == line_id; })) {
            publish_line(line_id, LineResult::invalid);
            return;
        }
        enqueue(line_id, line, std::nullopt);
    }

    void submit_first_line(LineId line_id, const std::string& line, ProgramStartProof proof) {
        if (!start_proof_current(proof) || !pending_.empty()) {
            publish_line(line_id, LineResult::start_evidence_changed);
            return;
        }
        if (line.size() > options_.max_line_bytes || !is_program_line(line)) {
            publish_line(line_id, LineResult::invalid);
            return;
        }
        enqueue(line_id, line, std::nullopt, proof);
    }

    void submit_command(LineId line_id, ControllerCommand command,
                        std::optional<ProgramStartProof> proof = std::nullopt,
                        std::stop_token cancellation = {}) {
        if (requires_idle_proof(command) != proof.has_value()) {
            publish_line(line_id, LineResult::invalid);
            return;
        }
        if (probe_ != Probe::complete || reset_pending_ || !pending_.empty() ||
            (std::holds_alternative<Home>(command) && !status_reliable_) ||
            (state_ != SessionState::ready && !alarm_suspended_) ||
            !controller_allows(command, controller_state_)) {
            publish_line(line_id, LineResult::unavailable);
            return;
        }
        if (const auto bytes = encode_command(command);
            bytes && bytes->size() <= options_.max_line_bytes) {
            modes_.reset();
            tool_length_.reset();
            probe_report_.reset();
            seen_probe_report_ = false;
            settings_ = {};
            settings_.epoch = epoch_;
            settings_.line = line_id;
            if (const auto* read = std::get_if<ReadSettings>(&command);
                read != nullptr && read->full_report) {
                settings_.full_report = true;
                settings_.report.emplace();
            }
            enqueue(line_id, *bytes, command, proof, std::move(cancellation));
        } else {
            publish_line(line_id, LineResult::invalid);
        }
    }

    void enqueue(LineId line_id, const std::string& line, std::optional<ControllerCommand> command,
                 std::optional<ProgramStartProof> proof = std::nullopt,
                 std::stop_token cancellation = {}) {
        const auto bytes = line.size() + 1;
        if (window_ && bytes > *window_) {
            publish_line(line_id, LineResult::invalid);
            return;
        }
        if (window_ ? bytes > *window_ - reserved_ : !pending_.empty()) {
            publish_line(line_id, LineResult::backpressure);
            return;
        }
        pending_.push_back(PendingLine{line_id, line + '\n', std::nullopt, false, command, proof,
                                       std::move(cancellation)});
        reserved_ += bytes;
        if (!proof) {
            publish_line(line_id, LineResult::queued);
        }
        pump();
    }

    void request_status(StatusRequestId request) {
        if (!opened_ || reset_pending_ || probe_ == Probe::identity || status_pending_ ||
            status_queued() || status_poll_deferred()) {
            notice(SessionReason::control_unavailable, request);
            return;
        }
        queue_control({WriteKind::status, request});
    }

    void send_realtime(RealtimeCommand command) {
        const bool known_reset_target = command == RealtimeCommand::reset && ever_observed_status_;
        if (!opened_ || reset_pending_ || (probe_ != Probe::complete && !known_reset_target) ||
            (command == RealtimeCommand::resume &&
             (state_ != SessionState::ready || program_retired_))) {
            notice(SessionReason::control_unavailable);
            return;
        }
        switch (command) {
            case RealtimeCommand::jog_cancel:
                cancel_jog();
                break;
            case RealtimeCommand::hold:
                cancel_queued_home();
                paused_ = true;
                last_hold_sequence_ = sequence_;
                std::erase_if(controls_, [](const ControlWrite& item) {
                    return item.kind == WriteKind::resume || item.kind == WriteKind::hold;
                });
                queue_control({WriteKind::hold, std::nullopt});
                break;
            case RealtimeCommand::resume:
                queue_control({WriteKind::resume, std::nullopt});
                break;
            case RealtimeCommand::reset:
                reset_pending_ = true;
                reply_timer_.cancel();
                status_timer_.cancel();
                suspend(SessionReason::controller_reset);
                controls_.clear();
                queue_control({WriteKind::reset, std::nullopt});
                break;
        }
    }

 private:
    void cancel_jog() {
        // Cancel an admitted jog even if it is still waiting for the serial writer.
        if (!pending_.empty()) {
            const auto& head = pending_.front();
            if (!head.deadline && head.command && std::holds_alternative<Jog>(*head.command)) {
                reserved_ -= head.bytes.size();
                publish_line(head.line_id, LineResult::cancelled);
                pending_.pop_front();
            }
        }
        queue_control({WriteKind::jog_cancel, std::nullopt});
    }

    bool command_pending() const {
        return !pending_.empty() && pending_.front().command.has_value();
    }

    bool active() const {
        return state_ == SessionState::probing || state_ == SessionState::ready ||
               state_ == SessionState::suspended;
    }

    bool current(std::uint64_t epoch) const { return active() && epoch_ == epoch; }

    void change(SessionState state, SessionReason reason = SessionReason::none,
                ErrorCode error = {}) {
        state_ = state;
        events_(SessionChange{epoch_, state, reason, error});
    }

    void notice(SessionReason reason, std::optional<StatusRequestId> request = std::nullopt) {
        events_(SessionNotice{epoch_, reason, request});
    }

    void publish_line(LineId line_id, LineResult result,
                      std::optional<unsigned> code = std::nullopt) {
        events_(LineEvent{epoch_, line_id, result, code});
    }

    void publish_transmitted(LineId line_id) {
        if (writing_line_ == line_id) {
            writing_line_.reset();
            publish_line(line_id, LineResult::transmitted);
        }
    }

    void end(SessionState state, SessionReason reason, ErrorCode error = {}) {
        stream_->close();
        transport_timer_.cancel();
        reply_timer_.cancel();
        status_timer_.cancel();
        for (const auto& line : pending_) {
            if (!line.uncertain) {
                publish_line(line.line_id,
                             line.deadline ? LineResult::uncertain : LineResult::cancelled);
            }
        }
        pending_.clear();
        controls_.clear();
        framer_.reset();
        window_.reset();
        reserved_ = 0;
        writing_line_.reset();
        status_request_.reset();
        controller_state_ = ControllerState::unknown;
        opened_ = false;
        writing_ = false;
        identifying_ = false;
        status_pending_ = false;
        reset_pending_ = false;
        alarm_suspended_ = false;
        change(state, reason, error);
    }

    void suspend(SessionReason reason) {
        if (state_ == SessionState::ready) {
            alarm_suspended_ = reason == SessionReason::controller_alarm && pending_.empty();
            change(SessionState::suspended, reason);
        } else if (reason != SessionReason::controller_alarm) {
            alarm_suspended_ = false;
        }
        retire_program();
        for (const auto& line : pending_) {
            if (!line.deadline) {
                reserved_ -= line.bytes.size();
                publish_line(line.line_id, LineResult::cancelled);
            }
        }
        std::erase_if(pending_, [](const PendingLine& line) { return !line.deadline; });
    }

    void on_open(ErrorCode error) {
        transport_timer_.cancel();
        if (error) {
            end(SessionState::faulted, SessionReason::io_error, error);
            return;
        }
        opened_ = true;
        read();
        queue_control({WriteKind::status, std::nullopt});
    }

    void read() {
        stream_->async_read(
            [weak = weak_from_this(), epoch = epoch_](ErrorCode error, std::string data) {
                if (auto state = weak.lock()) {
                    state->post([epoch, error, data = std::move(data)](State& self) {
                        if (self.current(epoch)) {
                            self.on_read(error, data);
                        }
                    });
                }
            });
    }

    void on_read(ErrorCode error, std::string_view data) {
        if (error || data.empty()) {
            end(SessionState::faulted, SessionReason::io_error, error);
            return;
        }
        for (auto& reply : framer_.parse(data)) {
            std::visit([this](auto& value) { handle(value); }, reply);
            if (!active()) {
                return;
            }
        }
        read();
        pump();
    }

    bool status_queued() const {
        return std::ranges::any_of(
            controls_, [](const ControlWrite& item) { return item.kind == WriteKind::status; });
    }

    static bool defers_status(const ControllerCommand& command) {
        return std::holds_alternative<Home>(command) ||
               std::holds_alternative<WriteSetting>(command);
    }

    bool status_poll_deferred() const {
        return std::ranges::any_of(pending_, [](const PendingLine& line) {
            return line.command && defers_status(*line.command) && !line.uncertain;
        });
    }

    void cancel_queued_home() {
        const auto next = std::ranges::find_if(pending_, [](const PendingLine& line) {
            return line.command && std::holds_alternative<Home>(*line.command) && !line.deadline;
        });
        if (next == pending_.end()) {
            return;
        }
        const auto line_id = next->line_id;
        reserved_ -= next->bytes.size();
        pending_.erase(next);
        publish_line(line_id, LineResult::cancelled);
    }

    void queue_control(ControlWrite item) {
        if (controls_.size() >= kControlQueueLimit) {
            notice(SessionReason::control_unavailable, item.request);
            return;
        }
        if (item.kind == WriteKind::hold || item.kind == WriteKind::reset ||
            item.kind == WriteKind::jog_cancel) {
            controls_.push_front(item);
        } else {
            controls_.push_back(item);
        }
        pump();
    }

    void pump() {
        if (!opened_ || writing_) {
            return;
        }
        if (!controls_.empty()) {
            const auto item = controls_.front();
            controls_.pop_front();
            if (item.kind == WriteKind::status) {
                status_pending_ = true;
                status_request_ = item.request;
                arm_status_timeout();
            }
            if (item.kind == WriteKind::hold) {
                paused_ = true;
            }
            write(item.kind, std::string(1, realtime_byte(item.kind)));
            return;
        }
        if (probe_ == Probe::identity && !identifying_) {
            identifying_ = true;
            arm_reply_timeout(Clock::now() + options_.reply_timeout);
            write(WriteKind::identity, "$I\n");
            return;
        }
        const auto next =
            std::ranges::find_if(pending_, [](const PendingLine& line) { return !line.deadline; });
        if (next == pending_.end()) {
            return;
        }
        const auto command = next->command;
        if (command && defers_status(*command) && status_pending_) {
            return;
        }
        if (const auto proof = next->start_proof) {
            if (next->cancellation.stop_requested() || !start_proof_current(*proof)) {
                const auto line_id = next->line_id;
                reserved_ -= next->bytes.size();
                pending_.erase(next);
                publish_line(line_id, LineResult::start_evidence_changed);
                return;
            }
            if (!command) {
                paused_ = false;
                program_retired_ = false;
                guarded_program_ = true;
            }
            publish_line(next->line_id, LineResult::queued);
        } else if (!can_write(*next)) {
            reject_stale_command(next);
            return;
        }
        auto timeout = options_.reply_timeout;
        if (command && std::holds_alternative<Home>(*command)) {
            timeout = kHomeReplyTimeout;
        } else if (command && std::holds_alternative<ProbeZ>(*command)) {
            timeout = kProbeReplyTimeout;
        }
        const auto deadline = Clock::now() + timeout;
        next->deadline = deadline;
        if (next == pending_.begin()) {
            arm_reply_timeout(deadline);
        }
        writing_line_ = next->line_id;
        write(WriteKind::program, next->bytes);
    }

    bool start_proof_current(const ProgramStartProof& proof) const {
        return state_ == SessionState::ready && controller_state_ == ControllerState::idle &&
               !reset_pending_ && status_reliable_ && !status_pending_ && proof.epoch == epoch_ &&
               proof.status_sequence == sequence_ && proof.status_sequence > last_hold_sequence_ &&
               Clock::now() <= proof.expires_at;
    }

    void reject_stale_command(const std::deque<PendingLine>::iterator& next) {
        if (next->command) {
            const auto line_id = next->line_id;
            reserved_ -= next->bytes.size();
            pending_.erase(next);
            publish_line(line_id, LineResult::unavailable);
        }
    }

    bool can_write(const PendingLine& line) const {
        if (line.command) {
            return (state_ == SessionState::ready || alarm_suspended_) &&
                   (!std::holds_alternative<Home>(*line.command) || status_reliable_) &&
                   controller_allows(*line.command, controller_state_);
        }
        return state_ == SessionState::ready && !paused_ && !program_retired_ &&
               is_program_state(controller_state_);
    }

    void write(WriteKind kind, std::string bytes) {
        writing_ = true;
        arm_transport_timeout();
        const auto size = bytes.size();
        stream_->async_write(std::move(bytes), [weak = weak_from_this(), epoch = epoch_, kind,
                                                size](ErrorCode error, std::size_t count) {
            if (auto state = weak.lock()) {
                state->post([epoch, kind, error, complete = count == size](State& self) {
                    if (self.current(epoch)) {
                        self.on_written(kind, error, complete);
                    }
                });
            }
        });
    }

    void on_written(WriteKind kind, ErrorCode error, bool complete) {
        transport_timer_.cancel();
        writing_ = false;
        if (error || !complete) {
            end(SessionState::faulted, SessionReason::io_error, error);
        } else if (kind == WriteKind::reset) {
            arm_transport_timeout();
        } else {
            if (const auto line_id = writing_line_) {
                publish_transmitted(*line_id);
            }
            if (kind == WriteKind::resume && state_ == SessionState::ready && !program_retired_) {
                paused_ = false;
            }
            pump();
        }
    }

    void handle(const Acknowledgment& acknowledgment) {
        if (identifying_) {
            finish_probe(acknowledgment);
            return;
        }
        if (pending_.empty() || !pending_.front().deadline) {
            events_(ControllerMessage{"unpaired controller acknowledgment"});
            return;
        }
        reply_timer_.cancel();
        auto line = std::move(pending_.front());
        pending_.pop_front();
        reserved_ -= line.bytes.size();
        // A controller reply can arrive before the local write completion is dispatched.
        publish_transmitted(line.line_id);
        if (acknowledgment.error) {
            publish_line(line.line_id,
                         line.uncertain ? LineResult::late_rejected : LineResult::rejected,
                         acknowledgment.error);
            if (!line.command) {
                suspend(SessionReason::program_error);
            }
        } else {
            if (line.command && !line.uncertain) {
                publish_command_readback(line.line_id, *line.command);
            }
            publish_line(line.line_id,
                         line.uncertain ? LineResult::late_acknowledged : LineResult::acknowledged);
        }
        if (!pending_.empty() && !pending_.front().uncertain) {
            if (const auto deadline = pending_.front().deadline) {
                arm_reply_timeout(*deadline);
            }
        }
    }

    void publish_command_readback(LineId line_id, const ControllerCommand& command) {
        if (std::holds_alternative<ReadModes>(command) && modes_) {
            events_(ModesObservation{epoch_, line_id, *modes_});
        } else if (std::holds_alternative<ReadSettings>(command)) {
            if (reset_pending_) {
                return;
            }
            if (settings_.report &&
                !std::ranges::all_of(kGrblSettings, [this](unsigned setting_id) {
                    return settings_.report->contains(setting_id);
                })) {
                settings_.report.reset();
            }
            events_(std::move(settings_));
        } else if (std::holds_alternative<ProbeZ>(command) && probe_report_) {
            events_(ProbeObservation{epoch_, line_id, *probe_report_});
        } else if (std::holds_alternative<ReadToolLength>(command) && tool_length_) {
            events_(ToolLengthObservation{epoch_, line_id, *tool_length_});
        } else if (std::holds_alternative<Home>(command) ||
                   std::holds_alternative<Unlock>(command)) {
            alarm_clear_acknowledged_ = true;
        }
    }

    void finish_probe(const Acknowledgment& acknowledgment) {
        reply_timer_.cancel();
        identifying_ = false;
        if (acknowledgment.error || capabilities_.dialect == ControllerDialect::unknown) {
            events_(CapabilityObservation{epoch_, capabilities_, std::nullopt});
            end(SessionState::faulted, SessionReason::unsupported_firmware);
            return;
        }
        if (capabilities_.advertised_buffer) {
            const auto size = capabilities_.advertised_buffer->receive_bytes;
            if (size > 0 && size <= kMaximumWindow) {
                window_ = size;
            }
        }
        events_(CapabilityObservation{epoch_, capabilities_, window_});
        probe_ = Probe::ready_status;
        if (!status_pending_ && !status_queued()) {
            controls_.push_back({WriteKind::status, std::nullopt});
        }
    }

    void handle(StatusReport& report) {
        const auto state = report.state;
        const bool requested =
            status_pending_ && status_reliable_ && state != ControllerState::unknown;
        const auto request = requested && capabilities_.dialect == ControllerDialect::grbl_1_1
                                 ? status_request_
                                 : std::nullopt;
        if (status_pending_ && state != ControllerState::unknown) {
            status_timer_.cancel();
            status_pending_ = false;
            status_request_.reset();
        }
        ever_observed_status_ = true;
        controller_state_ = state;
        const auto position = state != ControllerState::alarm &&
                                      state != ControllerState::unknown &&
                                      (report.machine_position || report.work_position)
                                  ? PositionEvidence::reported
                                  : PositionEvidence::unknown;
        events_(StatusObservation{epoch_, ++sequence_, Clock::now(), request, position,
                                  std::move(report)});
        if (requested && is_probe_state(state)) {
            if (probe_ == Probe::initial_status) {
                probe_ = Probe::identity;
            } else if (probe_ == Probe::ready_status) {
                probe_ = Probe::complete;
                change(SessionState::ready);
            }
        }
        if (alarm_clear_acknowledged_ && requested && state == ControllerState::idle) {
            alarm_clear_acknowledged_ = false;
            if (alarm_suspended_) {
                alarm_suspended_ = false;
                paused_ = false;
                change(SessionState::ready);
            }
        }
        if (state_ == SessionState::ready && state == ControllerState::alarm) {
            suspend(SessionReason::controller_alarm);
        } else if (state == ControllerState::door) {
            retire_program();
        }
    }

    void handle(const Alarm& alarm) {
        controller_state_ = ControllerState::alarm;
        events_(alarm);
        suspend(SessionReason::controller_alarm);
    }

    void handle(Startup& startup) {
        events_(std::move(startup));
        if (ever_observed_status_ || probe_ != Probe::initial_status) {
            end(SessionState::faulted, SessionReason::controller_reset);
        }
    }

    void handle(const BuildInfo& info) {
        if (identifying_) {
            update_capabilities(capabilities_, info);
        } else if (awaiting_command<ReadModes>() && info.key == "GC") {
            modes_ = parse_modes({.words = info.value, .firmware = capabilities_.version});
        } else if (awaiting_command<ProbeZ>() && info.key == "PRB") {
            probe_report_ = seen_probe_report_ ? std::nullopt : parse_probe_report(info.value);
            seen_probe_report_ = true;
        } else if (awaiting_command<ReadToolLength>() && info.key == "TLO") {
            tool_length_ = read_decimal(info.value);
        }
    }

    template <typename Command>
    bool awaiting_command() const {
        if (pending_.empty()) {
            return false;
        }
        const auto& line = pending_.front();
        return line.command && line.deadline && std::holds_alternative<Command>(*line.command);
    }

    void handle(ControllerMessage& message) {
        if (awaiting_command<ReadSettings>()) {
            const auto text = without_setting_description(message.text);
            if (settings_.report && !collect_setting(text, *settings_.report)) {
                settings_.report.reset();
            }
            if (text == "$13=0" || text == "$13=1") {
                settings_.report_units = text.ends_with('1') ? core::Units::inch : core::Units::mm;
            } else if (text == "$22=0" || text == "$22=1") {
                settings_.homing_enabled = text.ends_with('1');
            } else if (constexpr std::string_view setting{"$12="}; text.starts_with(setting)) {
                const auto value = read_decimal(text.substr(setting.size()));
                settings_.arc_tolerance_mm = value && *value >= 0 ? value : std::nullopt;
            } else if (text.starts_with("$10") && text.size() > kStepsSettingPrefix.size() &&
                       text[4] == '=' && text[3] >= '0' && text[3] <= '2') {
                const auto axis = static_cast<std::size_t>(text[3] - '0');
                const auto steps = read_decimal(text.substr(kStepsSettingPrefix.size()));
                if (steps && *steps > 0 && std::isfinite(1 / *steps)) {
                    settings_.steps_per_mm.at(axis) = steps;
                } else {
                    settings_.steps_per_mm.at(axis).reset();
                }
            }
        }
        events_(std::move(message));
    }

    void arm_transport_timeout() {
        arm_deadline(
            &State::transport_timer_, Clock::now() + options_.transport_timeout,
            [](State& state) { state.end(SessionState::faulted, SessionReason::timeout); });
    }

    template <typename OnTimeout>
    void arm_deadline(Deadline State::*slot, Clock::time_point time, OnTimeout on_timeout) {
        auto& deadline = this->*slot;
        const auto token = ++deadline.token;
        deadline.timer.expires_at(time);
        // A previously expired handler may already be queued when its timer is cancelled.
        deadline.timer.async_wait([weak = weak_from_this(), epoch = epoch_, token, slot,
                                   on_timeout](ErrorCode error) {
            if (auto state = weak.lock();
                state && !error && state->current(epoch) && (state.get()->*slot).token == token) {
                on_timeout(*state);
            }
        });
    }

    void arm_status_timeout() {
        arm_deadline(&State::status_timer_, Clock::now() + options_.status_timeout,
                     [](State& state) { state.on_status_timeout(); });
    }

    void on_status_timeout() {
        const auto request = status_request_;
        status_pending_ = false;
        status_request_.reset();
        status_reliable_ = false;
        cancel_queued_home();
        notice(SessionReason::status_timeout, request);
        if (state_ == SessionState::probing) {
            end(SessionState::faulted, SessionReason::status_timeout);
        }
    }

    void arm_reply_timeout(Clock::time_point deadline) {
        arm_deadline(&State::reply_timer_, deadline,
                     [](State& state) { state.on_reply_timeout(); });
    }

    void on_reply_timeout() {
        if (identifying_ || awaiting_command<ReadSettings>() || awaiting_command<WriteSetting>()) {
            end(SessionState::faulted, SessionReason::reply_timeout);
            return;
        }
        suspend(SessionReason::reply_timeout);
        for (auto& line : pending_) {
            if (!line.uncertain) {
                line.uncertain = true;
                publish_line(line.line_id, LineResult::uncertain);
            }
        }
    }

    boost::asio::strand<boost::asio::any_io_executor> strand_;
    Deadline transport_timer_;
    Deadline reply_timer_;
    Deadline status_timer_;
    std::unique_ptr<ByteStream> stream_;
    EventHandler events_;
    SessionOptions options_;
    ControllerFramer framer_;
    ControllerCapabilities capabilities_;
    std::deque<PendingLine> pending_;
    std::deque<ControlWrite> controls_;
    std::optional<std::size_t> window_;
    std::optional<LineId> writing_line_;
    std::optional<StatusRequestId> status_request_;
    std::optional<core::ModalState> modes_;
    std::optional<double> tool_length_;
    std::optional<ProbeReport> probe_report_;
    SettingsObservation settings_;
    std::size_t reserved_ = 0;
    std::uint64_t epoch_ = 0;
    std::uint64_t sequence_ = 0;
    std::uint64_t last_hold_sequence_ = 0;
    SessionState state_ = SessionState::disconnected;
    ControllerState controller_state_ = ControllerState::unknown;
    Probe probe_ = Probe::initial_status;
    bool opened_ = false;
    bool writing_ = false;
    bool paused_ = false;
    bool seen_probe_report_ = false;
    bool program_retired_ = false;
    bool guarded_program_ = false;
    bool identifying_ = false;
    bool status_pending_ = false;
    bool reset_pending_ = false;
    bool alarm_suspended_ = false;
    bool alarm_clear_acknowledged_ = false;
    bool status_reliable_ = true;
    bool ever_observed_status_ = false;
};

ControllerSession::ControllerSession(const boost::asio::any_io_executor& executor,
                                     std::unique_ptr<ByteStream> stream, EventHandler events,
                                     SessionOptions options)
    : state_(std::make_shared<State>(executor, std::move(stream), std::move(events), options)) {}

ControllerSession::~ControllerSession() = default;

void ControllerSession::open() {
    state_->post([](State& state) { state.open(); });
}

void ControllerSession::close() {
    state_->post([](State& state) { state.close(); });
}

void ControllerSession::release_idle_gate() {
    state_->post([](State& state) { state.release_idle_gate(); });
}

void ControllerSession::retire_program() {
    state_->post([](State& state) { state.retire_program(); });
}

void ControllerSession::submit_first_line(LineId line_id, std::string line,
                                          ProgramStartProof proof) {
    state_->post([line_id, line = std::move(line), proof](State& state) {
        state.submit_first_line(line_id, line, proof);
    });
}

void ControllerSession::submit_line(LineId line_id, std::string line) {
    state_->post(
        [line_id, line = std::move(line)](State& state) { state.submit_line(line_id, line); });
}

void ControllerSession::submit_command(LineId line_id, ControllerCommand command) {
    state_->post([line_id, command](State& state) { state.submit_command(line_id, command); });
}

void ControllerSession::submit_verified_command(LineId line_id, ControllerCommand command,
                                                ProgramStartProof idle_proof,
                                                std::stop_token cancellation) {
    state_->post(
        [line_id, command, idle_proof, cancellation = std::move(cancellation)](State& state) {
            state.submit_command(line_id, command, idle_proof, cancellation);
        });
}

void ControllerSession::submit_settings_write(LineId line_id, WriteSetting write,
                                              ProgramStartProof idle_proof,
                                              std::stop_token cancellation) {
    state_->post(
        [line_id, write, idle_proof, cancellation = std::move(cancellation)](State& state) {
            state.submit_command(line_id, write, idle_proof, cancellation);
        });
}

void ControllerSession::request_status(StatusRequestId request) {
    state_->post([request](State& state) { state.request_status(request); });
}

void ControllerSession::send_realtime(RealtimeCommand command) {
    state_->post([command](State& state) { state.send_realtime(command); });
}

}  // namespace sentinel::machine
