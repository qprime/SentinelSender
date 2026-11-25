# Position & Coordinate Invariants (CO)

These invariants govern how positions are represented, compared, and transformed throughout the system.

## CO-1: MPOS_VS_WPOS
Keep machine position, work position, and work-coordinate offset distinct. Machine position is expressed in the controller's machine frame. A reported coordinate becomes suitable for use as a motion reference only after verification in the current epoch. Work position is machine position minus the effective work-coordinate offset.

## CO-2: COMPARISON_IN_WPOS
Compare checkpoint and live positions in the same verified work coordinate frame. Per axis, WPos = MPos − WCO. A change to WCO changes WPos at fixed MPos. Reuse a cached offset only while the controller epoch and coordinate context still support it. Reset or an operation that can change the offset invalidates the transform until it is verified again.

## CO-3: EUCLIDEAN_DISTANCE
Position drift is measured as 3D Euclidean distance: `sqrt(dx² + dy² + dz²)`. Per-axis comparison is insufficient — a machine can be within tolerance on each axis individually but outside tolerance in 3D space.

## CO-4: SAFE_Z_WORK_COORDINATES
Recovery clearance is `[recovery].clearance_z_mm` in work coordinates, with positive Z above the work zero established by the operator. Convert it to machine coordinates with the verified work offset before checking the signed machine envelope. A clearance of 10 mm means 10 mm above work zero.

## CO-5: POSITION_PRECISION
Preserve the controller's reported precision through normalization. Apply the configured tolerance to independently calculated values. Missing or stale axes remain unknown and cannot establish a verified reference.

## CO-6: PROGRAM_TRAVEL
Check the normal run's staged blocks in machine coordinates against the installed profile's verified signed XYZ bounds. Use current homed position, parser modes, and the effective work offset as one starting context. Check both endpoints of straight moves and the extrema along the directed sweep of supported arcs. Allow for reported precision, GRBL arithmetic, and step resolution when checking calculated positions. An unevaluated motion or coordinate effect prevents streaming. Firmware travel settings describe a separate limit. A change to configured travel invalidates the previous home and work reference.

## CO-7: PROBE_ZERO_READBACK
Pair a fresh successful trigger with the probe line and session. Establish the effective work Z offset from the machine trigger coordinate and plate height. Verify the settled machine position and resulting offset before marking work Z verified. Preserve the work X and Y reference.

## CO-8: MANAGED_CLEARANCE
Check the installed envelope for the staged program, entry, and return before managed motion. Check the effects of GRBL step rounding on generated targets and the probe stroke. Start from the verified work offset and confirm that offset and each generated machine target before proceeding. Traverse at or above the selected clearance and preserve an already higher position. For marker entry, confirm work Z zero at the declared XY before streaming.

## CO-9: SAVED_G54_XY_REFERENCE
Capture and adoption require homed Idle, a fresh G54 modal report and correlated XY offset readback. Restoring a mismatched offset requires explicit approval and a target within verified XY bounds. Verify the write against a fresh G54 report, unchanged machine position and Z offset, and the requested XY before adopting it. A changed XY offset clears prior Z verification.
