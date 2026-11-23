#include "sentinel/service/serve.hpp"

#include <csignal>
#include <ostream>
#include <utility>

#include <boost/asio/signal_set.hpp>

#include "machine_service.hpp"
#include "sentinel/io/job_config.hpp"
#include "sentinel/io/usb_serial.hpp"

namespace sentinel::service {
namespace {

constexpr auto kShutdownDeadline = std::chrono::seconds{3};

void report(std::ostream& errors, const core::Failure& failure) {
    errors << failure.detail;
    if (failure.error) {
        errors << " (" << failure.error.message() << ')';
    }
    errors << '\n';
}

int run_process(core::JobSettings settings, core::MachineProfile profile,
                const std::filesystem::path& endpoint, std::ostream& errors) {
    if (!profile.port) {
        errors << "machine profile requires a serial device path\n";
        return 1;
    }
    auto stream = io::make_usb_serial(profile.port->string(), profile.baud);
    boost::asio::io_context loop;
    MachineService service(loop, std::move(settings), std::move(profile), std::move(stream));
    io::LocalServer server(
        loop,
        [&service](ClientId client, const std::string& request) {
            return service.request(client, request);
        },
        [&service](ClientId client) { service.disconnected(client); });
    if (const auto failure = server.listen(endpoint)) {
        report(errors, *failure);
        return 1;
    }
    boost::asio::steady_timer shutdown(loop);
    boost::asio::signal_set signals(loop, SIGINT, SIGTERM);
    signals.async_wait([&](boost::system::error_code error, int) {
        if (!error) {
            server.stop();
            service.shutdown();
            shutdown.expires_after(kShutdownDeadline);
            shutdown.async_wait([&loop](boost::system::error_code stop_error) {
                if (!stop_error) {
                    loop.stop();
                }
            });
        }
    });
    service.start();
    loop.run();
    return 0;
}

}  // namespace

int serve(const ServeSettings& inputs, std::ostream& errors) {
    try {
        auto settings = io::load_job_settings(inputs.config);
        if (const auto* failure = std::get_if<core::Failure>(&settings)) {
            report(errors, *failure);
            return 1;
        }
        auto job = std::get<core::JobSettings>(std::move(settings));
        auto profile = io::load_machine_profile(job.machine_profile);
        if (const auto* failure = std::get_if<core::Failure>(&profile)) {
            report(errors, *failure);
            return 1;
        }
        return run_process(std::move(job), std::get<core::MachineProfile>(std::move(profile)),
                           inputs.endpoint, errors);
    } catch (const std::exception& error) {
        errors << error.what() << '\n';
        return 1;
    }
}

}  // namespace sentinel::service
