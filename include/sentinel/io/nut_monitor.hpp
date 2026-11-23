#ifndef SENTINEL_IO_NUT_MONITOR_HPP
#define SENTINEL_IO_NUT_MONITOR_HPP

#include <functional>
#include <memory>
#include <string_view>

#include <boost/asio/any_io_executor.hpp>

#include "sentinel/core/power.hpp"
#include "sentinel/core/program.hpp"

namespace sentinel::io {

struct NutListReply {
    std::string_view ups;
    std::string_view bytes;
};

[[nodiscard]] core::Result<core::UpsReading> parse_nut_list(NutListReply list);

class NutMonitor {
 public:
    using Handler = std::function<void(core::Result<core::UpsReading>)>;

    NutMonitor(const boost::asio::any_io_executor& executor, core::NutSettings settings,
               Handler observed);
    ~NutMonitor();

    NutMonitor(const NutMonitor&) = delete;
    NutMonitor& operator=(const NutMonitor&) = delete;
    NutMonitor(NutMonitor&&) = delete;
    NutMonitor& operator=(NutMonitor&&) = delete;

    void start();

 private:
    class State;
    std::shared_ptr<State> state_;
};

}  // namespace sentinel::io

#endif  // SENTINEL_IO_NUT_MONITOR_HPP
