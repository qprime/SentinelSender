#ifndef SENTINEL_IO_LOCAL_IPC_HPP
#define SENTINEL_IO_LOCAL_IPC_HPP

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include <boost/asio/io_context.hpp>

#include "sentinel/core/program.hpp"

namespace sentinel::io {

inline constexpr std::size_t kMaximumLocalRequest = 16384;
inline constexpr std::size_t kMaximumLocalResponse = 262144;

[[nodiscard]] std::filesystem::path default_socket();

class LocalClient {
 public:
    explicit LocalClient(const std::filesystem::path& endpoint);
    ~LocalClient();
    LocalClient(const LocalClient&) = delete;
    LocalClient& operator=(const LocalClient&) = delete;
    LocalClient(LocalClient&&) = delete;
    LocalClient& operator=(LocalClient&&) = delete;

    [[nodiscard]] core::Result<std::string> exchange(std::string request);

 private:
    class State;
    std::unique_ptr<State> state_;
};

class LocalServer {
 public:
    using ClientId = std::uint64_t;
    using RequestHandler = std::function<std::string(ClientId, std::string)>;
    using DisconnectHandler = std::function<void(ClientId)>;

    LocalServer(boost::asio::io_context& loop, RequestHandler requests,
                DisconnectHandler disconnects);
    ~LocalServer();
    LocalServer(const LocalServer&) = delete;
    LocalServer& operator=(const LocalServer&) = delete;
    LocalServer(LocalServer&&) = delete;
    LocalServer& operator=(LocalServer&&) = delete;

    [[nodiscard]] std::optional<core::Failure> listen(const std::filesystem::path& endpoint);
    void stop();

 private:
    class State;
    std::shared_ptr<State> state_;
};

}  // namespace sentinel::io

#endif  // SENTINEL_IO_LOCAL_IPC_HPP
