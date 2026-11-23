#include <cerrno>
#include <map>
#include <utility>

#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sentinel/io/local_ipc.hpp"

namespace sentinel::io {
namespace {

using Protocol = boost::asio::local::stream_protocol;
using Error = boost::system::error_code;
using WriteResult = std::optional<core::Failure>;

constexpr mode_t kDirectoryPermissions = 0700;
constexpr mode_t kFilePermissions = 0600;
constexpr mode_t kAccessBits = 0777;
constexpr std::size_t kMaximumClients = 32;
constexpr auto kResponseDeadline = std::chrono::seconds{5};

core::Failure local_error(std::string message) {
    return {std::move(message), std::error_code(errno, std::generic_category())};
}

WriteResult check_directory(const std::filesystem::path& directory) {
    if (::mkdir(directory.c_str(), kDirectoryPermissions) < 0 && errno != EEXIST) {
        return local_error("create private socket directory");
    }
    struct stat info {};
    if (::lstat(directory.c_str(), &info) != 0) {
        return local_error("check socket directory ownership");
    }
    if (!S_ISDIR(info.st_mode) || info.st_uid != ::geteuid() ||
        (info.st_mode & kAccessBits) != kDirectoryPermissions) {
        return core::Failure{"socket parent must be a user-owned 0700 directory", {}};
    }
    return std::nullopt;
}

WriteResult clear_stale_socket(const std::filesystem::path& endpoint) {
    struct stat info {};
    if (::lstat(endpoint.c_str(), &info) != 0) {
        return errno == ENOENT ? std::nullopt : WriteResult{local_error("inspect local endpoint")};
    }
    if (!S_ISSOCK(info.st_mode) || info.st_uid != ::geteuid()) {
        return core::Failure{"socket path is occupied by a different file", {}};
    }
    if (::unlink(endpoint.c_str()) != 0) {
        return local_error("remove stale local socket");
    }
    return std::nullopt;
}

class Peer : public std::enable_shared_from_this<Peer> {
 public:
    using Request = std::function<std::string(std::string)>;
    using Closed = std::function<void()>;

    Peer(Protocol::socket socket, Request request, Closed closed)
        : socket_(std::move(socket)),
          timer_(socket_.get_executor()),
          request_(std::move(request)),
          closed_(std::move(closed)) {}

    void read() {
        boost::asio::async_read_until(
            socket_, boost::asio::dynamic_buffer(input_, kMaximumLocalRequest), '\n',
            [self = shared_from_this()](Error error, std::size_t count) {
                if (error) {
                    self->close();
                } else {
                    self->answer(count);
                }
            });
    }

    void close() {
        if (!socket_.is_open()) {
            return;
        }
        close_transport();
        timer_.cancel();
        closed_();
    }

    void close_transport() noexcept {
        Error ignored;
        [[maybe_unused]] const auto closed = socket_.close(ignored);
    }

 private:
    void answer(std::size_t count) {
        auto line = input_.substr(0, count - 1);
        input_.erase(0, count);
        response_ = request_(std::move(line)) + '\n';
        if (response_.size() > kMaximumLocalResponse) {
            close();
            return;
        }
        timer_.expires_after(kResponseDeadline);
        timer_.async_wait([self = shared_from_this()](Error error) {
            if (!error) {
                self->close();
            }
        });
        boost::asio::async_write(socket_, boost::asio::buffer(response_),
                                 [self = shared_from_this()](Error error, std::size_t) {
                                     self->timer_.cancel();
                                     if (error) {
                                         self->close();
                                     } else {
                                         self->read();
                                     }
                                 });
    }

    Protocol::socket socket_;
    boost::asio::steady_timer timer_;
    Request request_;
    Closed closed_;
    std::string input_;
    std::string response_;
};

}  // namespace

class LocalServer::State : public std::enable_shared_from_this<LocalServer::State> {
 public:
    State(boost::asio::io_context& loop, RequestHandler requests, DisconnectHandler disconnects)
        : acceptor_(loop), requests_(std::move(requests)), disconnects_(std::move(disconnects)) {}

    ~State() {
        for (const auto& [client, peer] : peers_) {
            peer->close_transport();
        }
        if (!endpoint_.empty()) {
            std::error_code error;
            std::filesystem::remove(endpoint_, error);
        }
        if (lock_ >= 0) {
            [[maybe_unused]] const auto closed = ::close(lock_);
        }
    }

    State(const State&) = delete;
    State& operator=(const State&) = delete;
    State(State&&) = delete;
    State& operator=(State&&) = delete;

    WriteResult listen(const std::filesystem::path& endpoint) {
        if (!endpoint.is_absolute() || endpoint.filename().empty() || lock_ >= 0) {
            return core::Failure{"a new absolute socket path is required", {}};
        }
        if (auto failure = check_directory(endpoint.parent_path())) {
            return failure;
        }
        if (auto failure = lock(endpoint)) {
            return failure;
        }
        if (auto failure = clear_stale_socket(endpoint)) {
            return failure;
        }
        return bind(endpoint);
    }

    void stop() {
        Error ignored;
        [[maybe_unused]] const auto closed = acceptor_.close(ignored);
        while (!peers_.empty()) {
            auto peer = peers_.begin()->second;
            peer->close();
        }
    }

 private:
    WriteResult lock(std::filesystem::path endpoint) {
        endpoint += ".lock";
        // POSIX open requires a mode here because this call can create a file.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
        lock_ = ::open(endpoint.c_str(), O_RDWR | O_CLOEXEC | O_CREAT | O_NOFOLLOW | O_NONBLOCK,
                       kFilePermissions);
        if (lock_ < 0) {
            return local_error("open local service lock");
        }
        struct stat info {};
        if (::fstat(lock_, &info) != 0 || !S_ISREG(info.st_mode) || info.st_uid != ::geteuid()) {
            return core::Failure{"invalid local service lock file", {}};
        }
        if (::flock(lock_, LOCK_EX | LOCK_NB) != 0) {
            return local_error("another service owns this socket");
        }
        return std::nullopt;
    }

    WriteResult bind(const std::filesystem::path& endpoint) {
        Error error;
        error = acceptor_.open(Protocol(), error);
        if (error) {
            return core::Failure{"open local socket", error};
        }
        error = acceptor_.bind(Protocol::endpoint(endpoint.string()), error);
        if (error) {
            return core::Failure{"bind local socket", error};
        }
        endpoint_ = endpoint;
        if (::chmod(endpoint.c_str(), kFilePermissions) != 0) {
            return local_error("set local socket permissions");
        }
        error = acceptor_.listen(boost::asio::socket_base::max_listen_connections, error);
        if (error) {
            return core::Failure{"listen on local socket", error};
        }
        accept();
        return std::nullopt;
    }

    void accept() {
        acceptor_.async_accept([weak = weak_from_this()](Error error, Protocol::socket socket) {
            if (const auto state = weak.lock()) {
                state->on_accept(error, std::move(socket));
            }
        });
    }

    void on_accept(Error error, Protocol::socket socket) {
        if (!acceptor_.is_open()) {
            return;
        }
        if (!error && peers_.size() < kMaximumClients) {
            add_peer(std::move(socket));
        }
        accept();
    }

    void add_peer(Protocol::socket socket) {
        const auto client = ++next_;
        auto peer = std::make_shared<Peer>(
            std::move(socket),
            [weak = weak_from_this(), client](std::string line) {
                const auto state = weak.lock();
                return state ? state->requests_(client, std::move(line)) : std::string{};
            },
            [weak = weak_from_this(), client] {
                if (const auto state = weak.lock()) {
                    state->peers_.erase(client);
                    state->disconnects_(client);
                }
            });
        peers_.emplace(client, peer);
        peer->read();
    }

    Protocol::acceptor acceptor_;
    RequestHandler requests_;
    DisconnectHandler disconnects_;
    std::map<ClientId, std::shared_ptr<Peer>> peers_;
    std::filesystem::path endpoint_;
    ClientId next_ = 0;
    int lock_ = -1;
};

LocalServer::LocalServer(boost::asio::io_context& loop, RequestHandler requests,
                         DisconnectHandler disconnects)
    : state_(std::make_shared<State>(loop, std::move(requests), std::move(disconnects))) {}
LocalServer::~LocalServer() = default;

std::optional<core::Failure> LocalServer::listen(const std::filesystem::path& endpoint) {
    return state_->listen(endpoint);
}

void LocalServer::stop() { state_->stop(); }

}  // namespace sentinel::io
