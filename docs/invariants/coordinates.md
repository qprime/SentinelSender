# Position & Coordinate Invariants (CO)

These invariants govern how positions are represented, compared, and transformed throughout the system.

## CO-1: MPOS_VS_WPOS
Machine position (MPos) and work position (WPos) are distinct coordinate frames and must never be conflated. MPos is absolute — referenced to the machine's home switches. WPos is relative — MPos minus the active WCS offset (G54, etc.). All application logic uses WPos unless explicitly working with machine limits or homing.

## CO-2: COMPARISON_IN_WPOS
Compare checkpoint and live positions in the same verified work coordinate frame. GRBL reports `WPos = MPos - WCO`. Changing the work offset changes WPos at a fixed MPos. Verify the work reference before interpreting the difference as position drift.

## CO-3: EUCLIDEAN_DISTANCE
Position drift is measured as 3D Euclidean distance: `sqrt(dx² + dy² + dz²)`. Per-axis comparison is insufficient — a machine can be within tolerance on each axis individually but outside tolerance in 3D space.

## CO-4: SAFE_Z_WORK_COORDINATES
Safe Z height is specified in work coordinates, positive direction = above work zero (top of stock or spoilboard, depending on `z_reference` in machine profile). A safe Z of 10.0 means 10mm above work zero, regardless of where machine zero is.

## CO-5: POSITION_PRECISION
Positions are stored as floats with values as reported by GRBL (typically 3 decimal places, i.e., 0.001mm resolution). No additional rounding is applied. The tolerance check (RC-2) accounts for controller precision — the default 0.1mm tolerance is 100x the reporting resolution.
