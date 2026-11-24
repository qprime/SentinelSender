#ifndef SENTINEL_CORE_PREFLIGHT_HPP
#define SENTINEL_CORE_PREFLIGHT_HPP

#include <array>
#include <optional>
#include <stop_token>

#include "sentinel/core/program.hpp"

namespace sentinel::core {

struct PreflightStart {
    Coordinates machine;
    Coordinates work_offset;
    ModalState modes;
    double position_uncertainty_mm = 0;
    double offset_uncertainty_mm = 0;
    std::array<double, 3> steps_per_mm{};
    double steps_per_mm_uncertainty = 0;
    double tool_length_mm = 0;
    double arc_tolerance_mm = 0;
    double arc_tolerance_uncertainty_mm = 0;
};

[[nodiscard]] std::optional<Failure> check_program_travel(const Program& program,
                                                          const PreflightStart& start,
                                                          const Envelope& envelope,
                                                          const std::stop_token& stop = {});

}  // namespace sentinel::core

#endif  // SENTINEL_CORE_PREFLIGHT_HPP
