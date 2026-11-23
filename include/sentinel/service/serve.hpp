#ifndef SENTINEL_SERVICE_SERVE_HPP
#define SENTINEL_SERVICE_SERVE_HPP

#include <filesystem>
#include <iosfwd>

namespace sentinel::service {

struct ServeSettings {
    std::filesystem::path config;
    std::filesystem::path endpoint;
};

int serve(const ServeSettings& inputs, std::ostream& errors);

}  // namespace sentinel::service

#endif  // SENTINEL_SERVICE_SERVE_HPP
