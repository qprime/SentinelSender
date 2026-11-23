# Issue 22: native Pi and Genmitsu acceptance

Validation date: 2026-11-23. Parent: [#14](https://github.com/qprime/SentinelSender/issues/14). Acceptance scope: the C++ service/CLI, native ARM64 tests, simulated power events, supervised spindle-off motion, durable checkpoints, normal recovery, rewind, and soft resume. There was no cutting, pen marking, or spindle-rotation test; air paths exercised the program-motion stage.

## Platform and revisions

- Pi: Debian 13 ARM64, GCC 14, CMake 3.31.6, Ninja 1.12.1.
- Genmitsu 4040-PRO: `GD32 V2.1.20220827:`, options `VZL,35,254`; CH340 USB at 115200 baud, four-axis reports. The tested motion uses XYZ only.
- Settings: metric reporting, homing enabled, hard limits enabled, soft limits disabled, `$23=3`, 2 mm pull-off, configured travel X/Y/Z = 400/400/80 mm.
- [Annotated-settings fix](https://github.com/qprime/SentinelSender/commit/a478c97a201db2679aa93cd575662fe37e7226bd), [silent-homing fix](https://github.com/qprime/SentinelSender/commit/0df59d2c8109062a70118c7940cba4d19b5d9f04), [GD32 modal-report and fixture fix](https://github.com/qprime/SentinelSender/commit/b3177b656efa2cdb641822ca27afdbbf982830ae), and [intermittent-WCO fix](https://github.com/qprime/SentinelSender/commit/504612c7dbfbf6ed387e54dbeb9566dd0a23376f).
- Final motion-tested C++ revision: `504612c7dbfbf6ed387e54dbeb9566dd0a23376f`. [Hosted verification](https://github.com/qprime/SentinelSender/actions/runs/45267661351).

## Software evidence

The native development and AddressSanitizer/UndefinedBehaviorSanitizer suites each passed 91/91 tests. These include contract, fault-injection, service/CLI process, simulated NUT/GRBL input-loss, restart, and recovery cases. The final test-only lint cleanup was rechecked in both native builds: four affected cases, 60 assertions. Both formerly timing-sensitive queued-home cases also passed ten sanitizer repetitions each before the WCO fix.

Local formatting and clang-tidy passed. Generated policy freshness is checked in CI. Independent review found no unresolved issues in the settings, homing, modal-report, or WCO fixes. Review findings about fatal retry guards and named modal-report arguments were corrected before publication.

Actual C++ pause/completion journals were consumed by CNC Platform reader revision `ee8b4f0a5b06c139a5e75b7f97d016b22b012295`. Operator pause, completed state, counts, hash, and cursor suppression passed after the final C++ change. The reader used a simulated PTY, not the machine serial port.

## Operator observations

The operator confirmed home at left/front/top, with pull-off; +X right; +Y back; and -Z down. Each initial direction test moved 10 mm at 120 mm/min and stopped normally. The operator also confirmed partial stops for explicit jog cancel and client disconnect, and the small program's pause, resume, and normal finish. Later checkpoint identities, rewind boundaries, and feed changes were verified from controller reports and journals rather than asking the operator to distinguish internal software stages.

The momentary machine stop button produced a controller restart while stationary. Full power removal included both USB and 24 V. `Pn:RHS` remained present in normal Idle reports; it is preserved raw and is not treated as proof that buttons are pressed or that drive power is present.

## Hardware execution record

| Stage | Controller / journal evidence |
| --- | --- |
| Homing | Silent cycles settled their outstanding status request and completed with paired reply plus fresh Idle. OEM home reports MPos `(0,0,0)` at left/front/top after pull-off. |
| Jog and cancel | +X/+Y/-Z each completed 10 mm. X cancel stopped at X=5.895; client-disconnect Y cancel stopped at Y=5.890. No automatic follow-on move occurred. |
| Work zero | G54 zero established at MPos `(5.895,5.890,-10)` and independently restored for both recovery attempts. |
| Small program | A spindle-off 6 mm square, 147 sendable lines, held and resumed. The corrected WCO handling produced eligible checkpoints 3 and 4 at completed source lines 53 and 103. |
| Abort | Reset during motion caused alarm 3 and an explicit interrupted outcome. The machine stopped; references were discarded, no replay followed, and a separate stationary reset plus fresh home was required. |
| Normal recovery | Source run `647f634-2d4fe52d-1ecc016b-75c42c63-6`, checkpoint 4, next source line 104. New run `647f634-2d4fe52d-1ecc016b-75c42c63-51` completed 147/147 with confirmed final Idle. |
| Rewind and soft resume | Same source run, older checkpoint 3, next source line 54. New run `647f634-2d4fe52d-1ecc016b-75c42c63-60` completed 147/147. Program-status samples included 60 and 120 mm/min; staged recovery metadata records 50% for the first 6 mm. |
| Visible program | A 50 mm XY square at homed Z top, 300 mm/min, a five-second confirmed hold, resume, and return to MPos `(0,0,0)`. Run `647f634-2d4fe52d-1ecc016b-75c42c63-64` completed 6/6 lines, Idle, no reset needed. |

Both recoveries verified the staged SHA-256, fresh home and original work offset, explicit setup, spindle-off Z raise and XY traverse, approval before approach/replay, and completed progress. The work offset was `(5.895,5.890,-10)`; clearance was work Z=3, or machine Z=-7. The checkpoint approach ended at machine Z=-10. All replay program spindle reports were zero. The source SHA-256 was `988ecc22218dd5ee974cfe5335b8fa3af0a943321bf03ea6dcee9282dd8e50e6`.

The operator subsequently authorized the remaining spindle-off test phases as a continuous sequence and asked that internal checks be established from logs instead of repeated observational questions. Each replay still used the separate recovery authorization command and journal record.

## Configuration and deployment scope

The commissioning profile limits generated jog/recovery motion to X/Y 0..10 and Z -10..0 mm. The visible 50 mm submitted program was separately preflighted against recorded 400 mm XY travel and ran at Z top. This does not commission the entire 400 x 400 x 80 reference envelope. The persistent reference profile remains unverified until broader bounds and stock-clearance commissioning.

The final visible test set G54 work zero at home. The original pre-test offset `(-192.583,-159.325,-43.923)` is preserved in the read-only baseline evidence. No active workpiece setup is assumed.

Use the [Pi deployment procedure](../pi-deployment.md) and checked-in service/configuration/CLI assets. Persistent journals are retained, `[power]` is unset, IPC is private, and the lab unit is disabled at boot. Service restarts require fresh motion intent and clear home/work references. Release archives, source/build manifests, configuration snapshots, and validation JSON/XML/logs are retained on the Pi under `build/acceptance` and the deployment snapshot directory.

## Persistent installation and rollback result

Installed C++ revision: `504612c7dbfbf6ed387e54dbeb9566dd0a23376f`, selected by `/opt/sentinel-sender/current`. The normal `sentinel-sender.service` is running; the temporary validation unit is stopped. The lab configuration selects the tested narrow commissioning profile while preserving the separate unverified full-travel reference. Journal storage remains `/var/lib/sentinel-sender/jobs`; power monitoring remains disabled.

The release manifest includes `REVISION`, `BUILD`, both binaries, configuration, deployment assets, and packaged evidence. Archive SHA-256: `58006197b5650f6f019ae8f0142fee90737f83acafc5382076a1b266dbbd4d78`.

Deployment snapshot: `/var/lib/sentinel-sender/deployments/20261123T213644Z-504612c`. It contains before/after configuration, previous target, CI metadata, and new/rollback/final startup snapshots. A copied profile initially lacked service-group read access; startup failed before controller use. The profile permission was corrected to root:squinlan 0640, including the restored configuration, and all subsequent checks passed.

The new release started at Idle, was stopped, and was rolled back to `a478c97a201db2679aa93cd575662fe37e7226bd` with its original configuration. That release also started at Idle without restoring references or moving. After another stop, the new configuration and release were restored. Final status was Idle at reported MPos `(0,0,0)`, no active job/recovery, no reset needed, and both home and work reference unverified. The running executable path independently resolved to the new release's C++ binary.

The runtime directory is 0700 and socket 0600. An unrelated `nobody` account was denied IPC access. The unit remains disabled at boot. The code revision's ARM64 development, sanitizer, and policy/lint jobs all passed in the linked CI run. These checks establish installation, configuration migration, explicit startup state, and rollback; they do not authorize new motion after restart.
