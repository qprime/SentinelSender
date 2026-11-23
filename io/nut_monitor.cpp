#include "sentinel/io/nut_monitor.hpp"

#include <utility>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>

namespace sentinel::io {
namespace {

using Tcp = boost::asio::ip::tcp;
using Error = boost::system::error_code;
constexpr std::size_t kMaximumResponseBytes = std::size_t{64} * 1024;

}  // namespace

class NutMonitor::State : public std::enable_shared_from_this<State> {
 public:
    State(const boost::asio::any_io_executor& executor, core::NutSettings settings,
          Handler observed)
        : settings_(std::move(settings)),
          socket_(executor),
          deadline_(executor),
          next_poll_(executor),
          endpoint_(boost::asio::ip::make_address(settings_.address), settings_.port),
          observed_(std::move(observed)),
          query_("LIST VAR " + settings_.ups + '\n'),
          end_("END LIST VAR " + settings_.ups) {}

    void start() {
        if (!started_) {
            started_ = true;
            poll();
        }
    }

    void stop() noexcept {
        started_ = false;
        asking_ = false;
        Error ignored;
        [[maybe_unused]] const auto closed = socket_.close(ignored);
    }

 private:
    template <typename HandlerType>
    auto during_query(HandlerType handler) {
        return [state = shared_from_this(), generation = generation_, handler](Error error,
                                                                               auto... args) {
            if (state->asking_ && state->generation_ == generation) {
                handler(*state, error, args...);
            }
        };
    }

    void poll() {
        response_.clear();
        buffer_ = std::make_shared<std::string>();
        asking_ = true;
        ++generation_;
        deadline_.expires_after(settings_.query_timeout);
        deadline_.async_wait(during_query([](State& state, Error error) {
            if (!error) {
                state.finish(core::Failure{"NUT query deadline expired", {}});
            }
        }));
        socket_.async_connect(
            endpoint_, during_query([](State& state, Error error) {
                if (error) {
                    state.finish(core::Failure{"connect to NUT: " + error.message(), error});
                } else {
                    state.write();
                }
            }));
    }

    void write() {
        boost::asio::async_write(
            socket_, boost::asio::buffer(query_),
            during_query([](State& state, Error error, std::size_t) {
                if (error) {
                    state.finish(core::Failure{"send NUT query: " + error.message(), error});
                } else {
                    state.read();
                }
            }));
    }

    void read() {
        if (response_.size() >= kMaximumResponseBytes) {
            finish(core::Failure{"NUT response exceeded its size limit", {}});
            return;
        }
        boost::asio::async_read_until(
            socket_,
            boost::asio::dynamic_buffer(*buffer_, kMaximumResponseBytes - response_.size()), '\n',
            during_query([buffer = buffer_](State& state, Error error, std::size_t count) {
                if (error) {
                    state.finish(core::Failure{"read NUT response: " + error.message(), error});
                } else {
                    state.on_line(*buffer, count);
                }
            }));
    }

    void on_line(std::string& buffer, std::size_t count) {
        auto line = std::string_view(buffer).substr(0, count - 1);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        const bool complete = (response_.empty() && line.starts_with("ERR ")) || line == end_;
        response_.append(buffer, 0, count);
        buffer.erase(0, count);
        if (complete) {
            finish(parse_nut_list({.ups = settings_.ups, .bytes = response_}));
        } else {
            read();
        }
    }

    void finish(core::Result<core::UpsReading> result) {
        asking_ = false;
        deadline_.cancel();
        Error ignored;
        [[maybe_unused]] const auto closed = socket_.close(ignored);
        if (const auto* reading = std::get_if<core::UpsReading>(&result)) {
            on_backup_ = reading->supply != core::UpsSupply::mains || reading->forced_shutdown;
        }
        next_poll_.expires_after(on_backup_ ? settings_.battery_interval : settings_.poll_interval);
        next_poll_.async_wait([weak = weak_from_this()](Error error) {
            if (const auto state = weak.lock(); state && state->started_ && !error) {
                state->poll();
            }
        });
        observed_(std::move(result));
    }

    core::NutSettings settings_;
    Tcp::socket socket_;
    boost::asio::steady_timer deadline_;
    boost::asio::steady_timer next_poll_;
    Tcp::endpoint endpoint_;
    Handler observed_;
    std::string query_;
    std::string end_;
    std::string response_;
    std::shared_ptr<std::string> buffer_;
    std::uint64_t generation_ = 0;
    bool asking_ = false;
    bool started_ = false;
    bool on_backup_ = false;
};

NutMonitor::NutMonitor(const boost::asio::any_io_executor& executor, core::NutSettings settings,
                       Handler observed)
    : state_(std::make_shared<State>(executor, std::move(settings), std::move(observed))) {}

NutMonitor::~NutMonitor() { state_->stop(); }
void NutMonitor::start() { state_->start(); }

}  // namespace sentinel::io
