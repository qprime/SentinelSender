#ifndef SENTINEL_CORE_RECOVERY_HPP
#define SENTINEL_CORE_RECOVERY_HPP

#include "sentinel/core/program.hpp"

namespace sentinel::core {

struct ReplayStart {
    std::size_t completed = 0;
    Coordinates work;
    ModalState modes;
};

struct ClearancePath {
    Coordinates raised;
    Coordinates above_target;
    Coordinates target;
};

struct ClearanceSettings {
    double height_mm;
    double tolerance_mm;
};

[[nodiscard]] bool inside_envelope(const Coordinates& point, const Envelope& bounds);
[[nodiscard]] double distance_mm(const Coordinates& left, const Coordinates& right);
[[nodiscard]] Result<ClearancePath> plan_clearance(const Envelope& bounds,
                                                   const PositionFrames& current,
                                                   const Coordinates& target_work,
                                                   ClearanceSettings settings);
[[nodiscard]] Result<ClearancePath> plan_clearance(const Envelope& bounds,
                                                   const PositionFrames& current,
                                                   const Coordinates& checkpoint_work,
                                                   const RecoverySettings& settings);
[[nodiscard]] std::optional<Failure> prepare_replay(Program& program, const ReplayStart& start,
                                                    const std::optional<SoftResume>& soft,
                                                    std::size_t line_limit);

}  // namespace sentinel::core

#endif  // SENTINEL_CORE_RECOVERY_HPP
