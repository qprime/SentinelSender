#include <chrono>
#include <exception>
#include <iostream>
#include <utility>
#include <variant>

#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>

#include "sentinel/io/usb_serial.hpp"
#include "sentinel/machine/controller_session.hpp"

int main(int argc, char** argv) try {
    if (argc != 2) {
        std::cerr << "Usage: sentinel_controller_probe DEVICE\n";
        return 2;
    }
    using sentinel::machine::CapabilityObservation;
    using sentinel::machine::SessionChange;
    using sentinel::machine::SessionState;
    using sentinel::machine::StatusObservation;

    boost::asio::io_context context;
    constexpr std::chrono::seconds overall_timeout{8};
    boost::asio::steady_timer timeout(context, overall_timeout);
    int result = 1;
    // argv has a device path because the argument count was checked above.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    auto stream = sentinel::io::make_usb_serial(argv[1]);
    sentinel::machine::ControllerSession session(
        context.get_executor(), std::move(stream), [&](sentinel::machine::SessionEvent event) {
            if (const auto* status = std::get_if<StatusObservation>(&event)) {
                std::cout << status->report.raw << '\n';
            } else if (const auto* identity = std::get_if<CapabilityObservation>(&event)) {
                std::cout << "Firmware: " << identity->capabilities.version << '\n';
                if (identity->receive_window) {
                    std::cout << "Receive window: " << *identity->receive_window << " bytes\n";
                }
            } else if (const auto* change = std::get_if<SessionChange>(&event)) {
                if (change->state == SessionState::ready) {
                    result = 0;
                    timeout.cancel();
                    session.close();
                } else if (change->state == SessionState::faulted) {
                    timeout.cancel();
                    std::cerr << "Controller discovery failed (reason "
                              << static_cast<int>(change->reason) << ") " << change->error.message()
                              << '\n';
                }
            }
        });
    timeout.async_wait([&](boost::system::error_code error) {
        if (!error) {
            std::cerr << "Controller discovery timed out\n";
            session.close();
        }
    });
    session.open();
    context.run();
    return result;
} catch (const std::exception& error) {
    std::cerr << "Controller probe failed: " << error.what() << '\n';
    return 1;
}
