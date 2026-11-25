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

struct TravelPrecision {
    std::array<double, 3> steps_per_mm;
    double step_setting_uncertainty;
    double position_uncertainty_mm;
};

[[nodiscard]] std::optional<Failure> check_probe_travel(const Coordinates& start, double travel_mm,
                                                        const Envelope& envelope,
                                                        const TravelPrecision& precision);
[[nodiscard]] std::optional<Failure> check_clearance_move(const Coordinates& start,
                                                          const ClearanceMoveEvidence& move,
                                                          const Envelope& envelope,
                                                          const TravelPrecision& precision);
[[nodiscard]] double clearance_readback_tolerance_mm(const TravelPrecision& precision, double z_mm);

inline constexpr double kManagedPositionToleranceMm = 0.04;

[[nodiscard]] Result<ManagedRunEvidence> plan_managed_run(const Program& program,
                                                          const PreflightStart& start,
                                                          const Envelope& envelope,
                                                          const ManagedRunOptions& options,
                                                          const std::stop_token& stop);
[[nodiscard]] Result<Coordinates> preflight_program(const Program& program,
                                                    const PreflightStart& start,
                                                    const Envelope& envelope, bool marker,
                                                    const std::stop_token& stop);
[[nodiscard]] std::optional<Failure> check_program_travel(const Program& program,
                                                          const PreflightStart& start,
                                                          const Envelope& envelope,
                                                          const std::stop_token& stop = {});

}  // namespace sentinel::core

#endif  // SENTINEL_CORE_PREFLIGHT_HPP
