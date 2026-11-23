#ifndef SENTINEL_SERVICE_OPERATION_OUTCOME_HPP
#define SENTINEL_SERVICE_OPERATION_OUTCOME_HPP

#include <cstdint>

namespace sentinel::service {

enum class Outcome : std::uint8_t {
    completed,
    failed,
    unavailable,
    uncertain,
    interrupted,
    cancelled,
    stopped,
    aborted
};

}  // namespace sentinel::service

#endif  // SENTINEL_SERVICE_OPERATION_OUTCOME_HPP
