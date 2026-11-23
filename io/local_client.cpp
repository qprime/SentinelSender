#include <utility>

#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <unistd.h>

#include "sentinel/io/local_ipc.hpp"

namespace sentinel::io {
namespace {

using Protocol = boost::asio::local::stream_protocol;
using Error = boost::system::error_code;
constexpr auto kLocalDeadline = std::chrono::seconds{5};

}  // namespace

std::filesystem::path default_socket() {
    return std::filesystem::path{"/tmp"} / ("sentinel-sender-" + std::to_string(::geteuid())) /
           "control.sock";
}

class LocalClient::State {
 public:
    explicit State(const std::filesystem::path& endpoint) : endpoint_(endpoint.string()) {}

    core::Result<std::string> exchange(std::string request) {
        if (failed_ || request.size() >= kMaximumLocalRequest ||
            request.find('\n') != std::string::npos) {
            return core::Failure{"invalid local connection or request size", {}};
        }
        request_ = std::move(request) + '\n';
        result_ = core::Failure{"local request timed out", {}};
        loop_.restart();
        timer_.expires_after(kLocalDeadline);
        timer_.async_wait([this](Error error) {
            if (!error) {
                fail("local request timed out", {});
            }
        });
        if (socket_.is_open()) {
            write();
        } else {
            socket_.async_connect(endpoint_, [this](Error error) {
                if (error) {
                    fail("connect to machine service", error);
                } else {
                    write();
                }
            });
        }
        loop_.run();
        return std::move(result_);
    }

 private:
    void write() {
        boost::asio::async_write(socket_, boost::asio::buffer(request_),
                                 [this](Error error, std::size_t) {
                                     if (error) {
                                         fail("send local request", error);
                                     } else {
                                         read();
                                     }
                                 });
    }

    void read() {
        boost::asio::async_read_until(socket_,
                                      boost::asio::dynamic_buffer(input_, kMaximumLocalResponse),
                                      '\n', [this](Error error, std::size_t count) {
                                          if (error) {
                                              fail("read local response", error);
                                              return;
                                          }
                                          timer_.cancel();
                                          result_ = input_.substr(0, count - 1);
                                          input_.erase(0, count);
                                      });
    }

    void fail(const char* message, Error error) {
        if (!failed_) {
            result_ = core::Failure{message, error};
            failed_ = true;
        }
        timer_.cancel();
        Error ignored;
        [[maybe_unused]] const auto closed = socket_.close(ignored);
    }

    boost::asio::io_context loop_;
    Protocol::socket socket_{loop_};
    boost::asio::steady_timer timer_{loop_};
    Protocol::endpoint endpoint_;
    std::string request_;
    std::string input_;
    core::Result<std::string> result_;
    bool failed_ = false;
};

LocalClient::LocalClient(const std::filesystem::path& endpoint)
    : state_(std::make_unique<State>(endpoint)) {}
LocalClient::~LocalClient() = default;

core::Result<std::string> LocalClient::exchange(std::string request) {
    return state_->exchange(std::move(request));
}

}  // namespace sentinel::io
