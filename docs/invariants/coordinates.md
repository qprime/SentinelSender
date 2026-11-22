# Position & Coordinate Invariants (CO)

These invariants govern how positions are represented, compared, and transformed throughout the system.

## CO-1: MPOS_VS_WPOS
Keep machine position, work position, and work-coordinate offset distinct. Machine position is expressed in the controller's machine frame. A reported coordinate becomes suitable for use as a motion reference only after verification in the current epoch. Work position is machine position minus the effective work-coordinate offset.

## CO-2: COMPARISON_IN_WPOS
Compare checkpoint and live positions in the same verified work coordinate frame. Per axis, WPos = MPos − WCO. A change to WCO changes WPos at fixed MPos. Reuse a cached offset only while the controller epoch and coordinate context still support it.

## CO-3: EUCLIDEAN_DISTANCE
Position drift is measured as 3D Euclidean distance: `sqrt(dx² + dy² + dz²)`. Per-axis comparison is insufficient — a machine can be within tolerance on each axis individually but outside tolerance in 3D space.

## CO-4: SAFE_Z_WORK_COORDINATES
Safe Z height is specified in work coordinates, positive direction = above work zero (top of stock or spoilboard, depending on `z_reference` in machine profile). A safe Z of 10.0 means 10mm above work zero, regardless of where machine zero is.

## CO-5: POSITION_PRECISION
Preserve the controller's reported precision through normalization. Apply the configured tolerance to independently calculated values. Missing or stale axes remain unknown and cannot establish a verified reference.
