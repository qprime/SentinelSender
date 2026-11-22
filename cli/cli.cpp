#include "sentinel/cli/cli.hpp"

#include <ostream>

#include <CLI/CLI.hpp>

namespace sentinel::cli {

int run(int argument_count, const char* const* arguments, std::ostream& output,
        std::ostream& errors) {
    CLI::App app{"SentinelSender CNC machine command line", "sentinel-sender"};
    app.set_version_flag("--version", "SentinelSender " SENTINEL_VERSION);
    try {
        app.parse(argument_count, arguments);
    } catch (const CLI::ParseError& error) {
        return app.exit(error, output, errors);
    }

    output << app.help();
    return 0;
}

}  // namespace sentinel::cli
