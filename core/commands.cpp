#include "sentinel/core/commands.hpp"

#include <random>
#include <sstream>

namespace sentinel::core {
namespace {

constexpr auto kRandomDraws = 4;

}  // namespace

bool needs_request_id(const CommandSpec& spec) {
    return spec.kind != CommandClass::read || spec.command == Command::checkpoints ||
           spec.command == Command::settings;
}

std::string new_identifier() {
    std::random_device random;
    std::ostringstream identifier;
    identifier << std::hex;
    for (int draw = 0; draw < kRandomDraws; ++draw) {
        identifier << random() << '-';
    }
    auto value = identifier.str();
    value.pop_back();
    return value;
}

std::string_view class_name(CommandClass kind) {
    switch (kind) {
        case CommandClass::read:
            return "read";
        case CommandClass::system:
            return "system";
        case CommandClass::jog:
            return "jog";
        case CommandClass::stream:
            return "stream";
        case CommandClass::realtime:
            return "realtime";
        case CommandClass::recovery:
            return "recovery";
    }
    return {};
}

}  // namespace sentinel::core
