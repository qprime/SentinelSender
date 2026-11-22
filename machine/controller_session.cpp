#include "sentinel/machine/controller_session.hpp"

#include <algorithm>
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

enum class Probe : std::uint8_t { initial_status, identity, ready_status, complete };
enum class WriteKind : std::uint8_t { status, hold, resume, reset, identity, program };

struct ControlWrite {
    WriteKind kind;
    std::optional<StatusRequestId> request;
};

struct PendingLine {
    LineId line_id;
    std::string bytes;
    std::optional<Clock::time_point> deadline;
    bool uncertain = false;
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
        case WriteKind::identity:
        case WriteKind::program:
            return '\0';
    }
    return '\0';
}

}  // namespace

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
        paused_ = false;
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

    void submit_line(LineId line_id, const std::string& line) {
        if (state_ != SessionState::ready || paused_ || !is_program_state(controller_state_)) {
            publish_line(line_id, LineResult::unavailable);
            return;
        }
        if (line.size() > options_.max_line_bytes || !is_program_line(line) ||
            std::ranges::any_of(
                pending_, [line_id](const PendingLine& item) { return item.line_id == line_id; })) {
            publish_line(line_id, LineResult::invalid);
            return;
        }
        const auto bytes = line.size() + 1;
        if (window_ && bytes > *window_) {
            publish_line(line_id, LineResult::invalid);
            return;
        }
        if (window_ ? bytes > *window_ - reserved_ : !pending_.empty()) {
            publish_line(line_id, LineResult::backpressure);
            return;
        }
        pending_.push_back(PendingLine{line_id, line + '\n', std::nullopt});
        reserved_ += bytes;
        publish_line(line_id, LineResult::queued);
        pump();
    }

    void request_status(StatusRequestId request) {
        if (!opened_ || reset_pending_ || probe_ == Probe::identity || status_pending_ ||
            status_queued()) {
            notice(SessionReason::control_unavailable, request);
            return;
        }
        queue_control({WriteKind::status, request});
    }

    void send_realtime(RealtimeCommand command) {
        if (!opened_ || reset_pending_ || probe_ != Probe::complete ||
            (command == RealtimeCommand::resume && state_ != SessionState::ready)) {
            notice(SessionReason::control_unavailable);
            return;
        }
        switch (command) {
            case RealtimeCommand::hold:
                paused_ = true;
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
        change(state, reason, error);
    }

    void suspend(SessionReason reason) {
        if (state_ == SessionState::ready) {
            change(SessionState::suspended, reason);
        }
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

    void queue_control(ControlWrite item) {
        if (controls_.size() >= kControlQueueLimit) {
            notice(SessionReason::control_unavailable, item.request);
            return;
        }
        if (item.kind == WriteKind::hold || item.kind == WriteKind::reset) {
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
        if (state_ != SessionState::ready || paused_ || !is_program_state(controller_state_)) {
            return;
        }
        const auto next =
            std::ranges::find_if(pending_, [](const PendingLine& line) { return !line.deadline; });
        if (next == pending_.end()) {
            return;
        }
        const auto deadline = Clock::now() + options_.reply_timeout;
        next->deadline = deadline;
        if (next == pending_.begin()) {
            arm_reply_timeout(deadline);
        }
        writing_line_ = next->line_id;
        write(WriteKind::program, next->bytes);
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
            if (kind == WriteKind::resume && state_ == SessionState::ready) {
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
            suspend(SessionReason::program_error);
        } else {
            publish_line(line.line_id,
                         line.uncertain ? LineResult::late_acknowledged : LineResult::acknowledged);
        }
        if (!pending_.empty() && !pending_.front().uncertain) {
            if (const auto deadline = pending_.front().deadline) {
                arm_reply_timeout(*deadline);
            }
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
        if (state_ == SessionState::ready && state == ControllerState::alarm) {
            suspend(SessionReason::controller_alarm);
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
        }
    }

    void handle(ControllerMessage& message) { events_(std::move(message)); }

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
        notice(SessionReason::status_timeout, status_request_);
        status_pending_ = false;
        status_request_.reset();
        status_reliable_ = false;
        if (state_ == SessionState::probing) {
            end(SessionState::faulted, SessionReason::status_timeout);
        }
    }

    void arm_reply_timeout(Clock::time_point deadline) {
        arm_deadline(&State::reply_timer_, deadline,
                     [](State& state) { state.on_reply_timeout(); });
    }

    void on_reply_timeout() {
        if (identifying_) {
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
    std::size_t reserved_ = 0;
    std::uint64_t epoch_ = 0;
    std::uint64_t sequence_ = 0;
    SessionState state_ = SessionState::disconnected;
    ControllerState controller_state_ = ControllerState::unknown;
    Probe probe_ = Probe::initial_status;
    bool opened_ = false;
    bool writing_ = false;
    bool paused_ = false;
    bool identifying_ = false;
    bool status_pending_ = false;
    bool reset_pending_ = false;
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

void ControllerSession::submit_line(LineId line_id, std::string line) {
    state_->post(
        [line_id, line = std::move(line)](State& state) { state.submit_line(line_id, line); });
}

void ControllerSession::request_status(StatusRequestId request) {
    state_->post([request](State& state) { state.request_status(request); });
}

void ControllerSession::send_realtime(RealtimeCommand command) {
    state_->post([command](State& state) { state.send_realtime(command); });
}

}  // namespace sentinel::machine
