#include "sentinel/core/recovery.hpp"

#include <algorithm>
#include <cmath>

namespace sentinel::core {
namespace {

bool in_range(double value, double low, double high) {
    return std::isfinite(value) && value >= low && value <= high;
}

}  // namespace

bool inside_envelope(const Coordinates& point, const Envelope& bounds) {
    return in_range(point.x_mm, bounds.minimum.x_mm, bounds.maximum.x_mm) &&
           in_range(point.y_mm, bounds.minimum.y_mm, bounds.maximum.y_mm) &&
           in_range(point.z_mm, bounds.minimum.z_mm, bounds.maximum.z_mm);
}

double distance_mm(const Coordinates& left, const Coordinates& right) {
    return std::hypot(left.x_mm - right.x_mm, left.y_mm - right.y_mm, left.z_mm - right.z_mm);
}

Result<ClearancePath> plan_clearance(const Envelope& bounds, const PositionFrames& current,
                                     const Coordinates& target_work, ClearanceSettings settings) {
    if (!current.verified || !current.machine || !current.offset) {
        return Failure{"current machine position and work offset must be verified", {}};
    }
    const auto& offset = *current.offset;
    const Coordinates target{target_work.x_mm + offset.x_mm, target_work.y_mm + offset.y_mm,
                             target_work.z_mm + offset.z_mm, std::nullopt};
    const auto configured_z = settings.height_mm + offset.z_mm;
    const auto clearance = std::max(current.machine->z_mm, configured_z);
    const Coordinates raised{current.machine->x_mm, current.machine->y_mm, clearance, std::nullopt};
    const Coordinates above{target.x_mm, target.y_mm, clearance, std::nullopt};
    if (!std::isfinite(configured_z) || configured_z - target.z_mm < settings.tolerance_mm ||
        !inside_envelope(*current.machine, bounds) || !inside_envelope(raised, bounds) ||
        !inside_envelope(above, bounds) || !inside_envelope(target, bounds)) {
        return Failure{"target or Z clearance is outside the verified travel envelope", {}};
    }
    return ClearancePath{raised, above, target};
}

Result<ClearancePath> plan_clearance(const Envelope& bounds, const PositionFrames& current,
                                     const Coordinates& checkpoint_work,
                                     const RecoverySettings& settings) {
    return plan_clearance(bounds, current, checkpoint_work,
                          ClearanceSettings{settings.clearance_z_mm, settings.tolerance_mm});
}

}  // namespace sentinel::core
