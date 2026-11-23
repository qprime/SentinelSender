#include <filesystem>
#include <iostream>

#include <CLI/CLI.hpp>

#include "sentinel/io/local_ipc.hpp"
#include "sentinel/service/serve.hpp"

int main(int argc, char** argv) try {
    CLI::App app{"SentinelSender machine service", "sentinel-service"};
    auto socket = sentinel::io::default_socket().string();
    std::string config;
    app.add_option("--config", config, "Sender TOML settings")->required();
    app.add_option("--socket", socket, "Private local service socket");
    CLI11_PARSE(app, argc, argv);
    return sentinel::service::serve({config, socket}, std::cerr);
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
