#include "sentinel/cli/cli.hpp"

#include <array>
#include <sstream>
#include <string>

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Version reports the configured Sender version") {
    const std::array<const char*, 2> arguments{"sentinel-sender", "--version"};
    std::ostringstream output;
    std::ostringstream errors;

    CHECK(sentinel::cli::run(static_cast<int>(arguments.size()), arguments.data(), output,
                             errors) == 0);
    CHECK(output.str() == "SentinelSender " SENTINEL_VERSION "\n");
    CHECK(errors.str().empty());
}

TEST_CASE("Unknown options fail with a diagnostic") {
    const std::array<const char*, 2> arguments{"sentinel-sender", "--unknown"};
    std::ostringstream output;
    std::ostringstream errors;

    CHECK(sentinel::cli::run(static_cast<int>(arguments.size()), arguments.data(), output,
                             errors) != 0);
    CHECK(output.str().empty());
    CHECK(errors.str().find("--unknown") != std::string::npos);
}
