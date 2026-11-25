# Machine service and command interface

`sentinel-service` owns the controller connection, the active job, and the journal workers. From the repository root, use the [development build](../cpp-build.md) and a [settings TOML file](journal.md#configuration). Run the service in one terminal and the CLI in another under the same account.

```sh
build/dev/service/sentinel-service --config sender.toml
```

```sh
build/dev/cli/sentinel-sender status --json
build/dev/cli/sentinel-sender discover --json
build/dev/cli/sentinel-sender settings --json
build/dev/cli/sentinel-sender home --json
build/dev/cli/sentinel-sender run ./panel.nc --json
build/dev/cli/sentinel-sender run ./relief.nc --submit --json
build/dev/cli/sentinel-sender operation OPERATION_ID --json
```

The default Unix socket is `/tmp/sentinel-sender-<uid>/control.sock`. Both
programs accept `--socket` with the same absolute path. The parent directory
must be owned by the service user and have mode `0700`. The socket has mode
`0600`. Run local clients under the service user's account. A
lock prevents a second service from replacing an active service's socket. The CLI run examples use G-code files supplied by the operator and an installed profile with a verified travel envelope.
Only the machine service opens the configured serial device.

## Command catalog

`discover` publishes the same versioned command names, argument names,
preconditions, and result descriptions that the CLI uses. Operation
acceptance depends on configuration, live state, and required readback. The current catalog sets `available: false` on recovery entries even on a configured machine. Use the recovery request result to determine eligibility.

| Command | Inputs and confirmed result |
| --- | --- |
| `discover` | Returns the command catalog and a current snapshot. |
| `status` | Connection, epoch, controller report, reference and position evidence, UPS status, active recovery, and run progress. |
| `settings` | Reads the current GRBL 1.1 settings in Idle or Alarm while Sender has no active machine operation. |
| `settings-write SETTING_ID VALUE` | Writes one approved firmware setting on the Genmitsu lab unit and verifies its readback. |
| `operation ID` | Checks an accepted operation's current or terminal result. |
| `events --after N` | Reads up to 16 ordered events and a current snapshot. |
| `home` | Requires Idle or Alarm and configured homing. Live position reports may pause during the cycle. Completion requires the homing reply and a new correlated Idle report with machine position. |
| `unlock` | Requires Alarm. Reports Idle after unlock and leaves the machine reference unverified. |
| `jog x DISTANCE --feed FEED` | Accepts x, y, or z in millimeters, and mm/min. Requires a homed machine with fresh position and verified signed bounds. One relative jog at a time. Default feed 300 mm/min, capped at 600 mm/min and 30 seconds of nominal travel. GRBL jogs preserve the job's modal state. |
| `jog-cancel` | Cancels an active jog and checks a fresh Idle. A disconnect of the originating client requests the same cancellation. |
| `zero [x\|y\|z\|all]` | Sets work zero in the active work coordinate system from Idle. Confirms selected work values by readback. |
| `work-xy [--x X --y Y] [--restore]` | Captures or verifies a stationary G54 XY offset in machine millimeters after homing. Explicit restore can change X/Y. |
| `probe-z TRAVEL --feed FEED --plate-offset OFFSET` | Probes downward at the current XY and confirms the resulting work Z zero. The CLI defaults the plate offset to 0 mm. |
| `run FILE` | Uses a path on the Pi. The service stages the source and checks the whole program against the installed machine's verified travel envelope before sending any program block. The explicit command authorizes the run. |
| `run FILE --managed marker\|carve --entry-x X --entry-y Y [--retract-z Z]` | Adds verified entry and finish moves. The entry and retract values are in the active work frame. |
| `hold`, `resume` | Communicate with the active job. Hold succeeds on confirmed Hold:0. Resume requires the held run and current controller session. |
| `stop`, `abort` | Stop asks for a controlled hold and reports uncertainty when the queue could still move. Abort resets GRBL and waits for its restart banner. During a known active home in the current live controller session, explicit abort remains available when status has gone stale. |
| `checkpoints RUN_ID` | Returns eligible checkpoints newest-first from the durable journal. Use `--before-sequence` for the next page. |
| `recover-plan RUN_ID` | Verify the staged program and select the newest eligible checkpoint. Use `--checkpoint SEQUENCE` to rewind farther and `--soft` for reduced-feed re-entry. |
| `recover-setup PLAN_ID` | Confirm fresh homing and manual restoration of the original XYZ work zero. Returns the planned clearance path. |
| `recover PLAN_ID` | Authorize repositioning to clearance with the spindle off. |
| `recover-spindle PLAN_ID` | Separately authorize spindle preparation, controlled approach, and replay. |

The CLI sends an absolute path for `run`. The source is copied and hashed
before motion. The staged copy is the file used for execution and later
inspection. Accepted jobs continue when clients disconnect. A jog keeps its
connection open through completion. The CLI's `--submit` is available for
operations that may outlive the client, including `run` and `recover-spindle`. A jog needs its own live connection.

See [checkpoint recovery](recovery.md) for the operator sequence and machine settings.

The service operates GRBL 1.1 over USB serial. Capability discovery also reports grblHAL. AltMill job execution and interactive motion remain future work.

## JSON and retry behavior

Send one UTF-8 JSON object per line on the local socket. A client may send
more requests on the same connection. Requests are limited to 16 KiB and
responses to 256 KiB.

```json
{"schema_version":1,"command":"status","arguments":{}}
```

For a state-changing command, checkpoint inspection, or controller settings
read, include a distinct `request_id` and the `service_id` learned from status
or discovery.

```json
{"schema_version":1,"service_id":"927184ea-ff10-aae1-3371","request_id":"panel-1","command":"run","arguments":{"file":"/var/lib/sentinel/jobs/panel.nc"}}
```

Responses include schema and service IDs, an `outcome`, and a reason when
available. An accepted result includes an `operation_id` and starting
snapshot. A job also has a durable `run_id`. Terminal replies include the
final snapshot, duration, and applicable command details or journal records. For recovery, the `recover-plan` operation ID identifies the plan, the `recover` operation ID becomes the new durable run ID, and `recover-spindle` has its own operation ID and reports the replay outcome.
The controller observation time is monotonic within the service instance.
The same service, request ID, command, and arguments return the existing
operation. Changing the command or arguments for an accepted request ID
returns a conflict. The service keeps accepted IDs until restart, with a
capacity of 16,384 operations.

A restart changes `service_id` and rejects requests bound to the old
instance. Reconcile an interrupted command through status and the journal
before the operator issues new motion. CLI users can pass `--request-id`
and `--service-id` together for an explicitly fenced retry. Without
`--service-id`, a fresh CLI invocation uses the service it connects to.
The service can reconnect and inspect the journal after restart. A fresh
operator command is required to start work.

The default CLI waits for the result of an accepted operation. `--submit`
returns the accepted result immediately. `--json` emits one JSON result on
stdout. Controller errors, failed preconditions, and uncertain execution
return a nonzero exit code. A waiting `run` without `--json` shows progress on stderr.
Commands such as `status` and `events` read service evidence without sending controller commands.

### Controller settings

`sentinel-sender settings --json` starts a fresh read-only GRBL `$$` query.
The CLI waits for the result. A socket client submits the request and polls
`operation` using the returned `operation_id`.

```json
{"schema_version":1,"service_id":"927184ea-ff10-aae1-3371","request_id":"settings-1","command":"settings","arguments":{}}
```

On completion, `details` contains `machine_id`, the controller `epoch`, and a
`settings` object keyed by decimal GRBL setting IDs without the dollar sign.
Each value is the reported text with any OEM inline description removed.
For example, `details.settings["20"]` can be `"0"` and
`details.settings["130"]` can be `"400.000"`. Vendor and additional-axis IDs
appear in the same object. The values describe the controller configuration.
Sender's commissioned jog and recovery bounds come from its
[installed machine profile](journal.md#configuration).

The request sends no motion or setting writes. Status remains readable while
the query runs. Sender returns a `busy` reason code when a machine operation
is active or GRBL is outside Idle or Alarm, `unsupported_controller` for an
unsupported controller, and `controller_unavailable` for an unavailable link
or stale status. A rejected
query, incomplete reply, timeout, or session change produces a non-success
result without settings details. Reusing a request ID retrieves the original
operation. Use a new ID for a new reading.

### Write a controller setting

`settings-write SETTING_ID VALUE --json` submits one setting change and waits
for the result. For example, `sentinel-sender settings-write 130 435 --json`
requests the approved X travel on the Genmitsu lab installation. The socket
accepts the same request and returns an operation ID for polling.

```json
{"schema_version":1,"service_id":"927184ea-ff10-aae1-3371","request_id":"settings-write-1","command":"settings-write","arguments":{"setting_id":130,"value":435}}
```

| Setting ID | Meaning | Accepted numeric values |
| --- | --- | --- |
| 20 | Firmware soft limits | 0 (off) or 1 (on) |
| 130 | X maximum travel | 435 mm |
| 131 | Y maximum travel | 400 mm |
| 132 | Z maximum travel | 75 mm |

Sender requires the installed ID `genmitsu-4040` and detected GRBL build
`GD32 V2.1.20220827:`. Another installation or firmware yields
`unsupported_controller`. Other IDs yield `unsupported_setting`, and other
numeric values yield `invalid_value`. An active job, recovery, or controller
operation yields `busy` immediately. Admission failures leave the controller
untouched. Enabling soft limits requires a verified home and fresh readback
confirming that homing is enabled and that XYZ travel matches the table.
When home is missing at admission, Sender returns `home_required`.
`status` remains available during the operation.

Terminal `details` include `machine_id`, the originating controller `epoch`,
`setting_id`, and the numeric `previous`, `requested`, and `observed` values.
An unavailable value is `null`. Equivalent decimal spellings compare equally.
A matching readback in the originating epoch completes the operation. A
complete mismatch fails with the observed value. When a write may have reached
the board and verification fails, the result is `uncertain`. Sender blocks new
writes and dependent motion until a fresh read reconciles the affected setting.
A new write returns `settings_unverified` while reconciliation is needed and
no controller operation is active. Reconciliation runs automatically after
reconnect. The original operation
keeps its outcome and Sender never replays the write.

A travel change invalidates the home and work reference. Home again before
starting a run, jog, or recovery and restore the work reference as required.
Firmware travel remains separate from the
[installed motion envelope](journal.md#configuration).

### Homing admission and results

Send `home` when the operator requests it. Sender checks admission against
current conditions. `status` remains readable while a machine operation is
active. A request that reaches motion admission during an active operation
returns `busy` without sending a homing command or interrupting that operation.

When a new `home` request fails a motion admission check, the schema version 1
reply includes a `reason_code` alongside `outcome` and the human-readable
`reason`. Admission failures do not allocate an operation ID. Protocol
validation, request identity, and operation-history capacity are checked before
motion admission. Replies for those checks and accepted operation results use
their existing fields.

| `reason_code` | `outcome` | Meaning |
| --- | --- | --- |
| `busy` | `rejected` | A job, recovery, controller operation, settings read, or shutdown is in progress. |
| `power_blocked` | `rejected` | The UPS policy blocks new motion. |
| `power_unavailable` | `rejected` | The configured UPS monitor lacks a current usable reading. |
| `unsupported_controller` | `unavailable` | The profile selects an unsupported controller, or the session has identified grblHAL or unsupported firmware. |
| `controller_unavailable` | `unavailable` | The controller session is still connecting, offline, or suspended for a reason other than an alarm. |
| `stale_status` | `unavailable` | The supported controller session lacks a fresh status observation in the current epoch. |
| `reset_required` | `rejected` | Prior motion remains unresolved and requires an explicit reset and state verification. |
| `homing_disabled` | `unavailable` | The current controller settings report homing disabled. |
| `settings_unverified` | `unavailable` | The service has yet to verify homing configuration or position report units. |
| `invalid_controller_state` | `rejected` | The controller reports a state other than Idle or Alarm. |

`sentinel-sender home --json` waits for the terminal result. Use
`sentinel-sender home --submit --json` to get an accepted operation ID,
then read it with `sentinel-sender operation OPERATION_ID --json`. An accepted
home completes only after the controller acknowledges it and a fresh,
correlated Idle report establishes the machine reference.

### Events

Events include `schema_version`, a sequence local to the service instance,
`type`, and a stable `payload`. Clients poll `events` and keep the last cursor. Payloads carry run and operation identity where applicable. On `gap: true` or a changed service ID, consume the
returned snapshot and continue from `next_after`.

## Work zero and managed runs

Use `home` to establish the machine reference when needed. Set work X and Y with
`zero x` and `zero y` at the operator's selected reference or at the known
fixture datum. For manual touch-off, position the tool at the work Z datum and
use `zero z`. Use `zero all` when the tool is at the three-axis datum. Sender
verifies the selected work values and records the axis offsets in the current
session.

Use `work-xy` to capture the G54 origin after setting work X and Y in the
current homed session. To verify a saved origin after homing, use
`work-xy --x X --y Y`. X and Y are machine millimeters. The service requires
fresh Idle, verified machine bounds, and an active G54 modal report. A
matching origin re-establishes the verified XY axes for this session
without a write. A mismatch reports both values. An explicit `--restore`
allows a stationary G54 offset write for the selected XY within the verified
envelope. The service reads G54 and the resulting offset again and verifies
that machine XYZ and work Z offset are unchanged. A changed XY offset
requires a fresh Z touch-off to establish a verified XYZ reference.

The schema version 1 command uses `arguments: {}` for capture and
`{"x_mm": X, "y_mm": Y}` for verify, with optional `"restore": true`.
Terminal details report `work_system: 54`, `observed_xy_mm`, and `restored`.
A reported mismatch includes `expected_xy_mm`. Each XY object contains
`x_mm` and `y_mm`. Shutdown or a power interruption retires a pending
restore. A write that may have started remains uncertain and is never
replayed automatically.

For automatic Z touch-off, position the tool above the plate or sensor at the
chosen XY. Submit `probe-z` with positive downward `travel_mm`, positive
`feed_mm_per_min`, and nonnegative `plate_offset_mm`. The offset is the height
of the trigger above the desired work Z zero. The stroke takes at most 30
seconds at the requested feed, which is capped at 120 mm/min. Sender requires a
homed Idle GRBL 1.1 controller and a verified envelope. It checks the input and
bounded stroke, confirms a new trigger and settled position, and verifies
the effective offset by readback. Completion details contain `epoch`,
`trigger_machine`, `plate_offset_mm`, `work_position`, and `work_offset`.
The tool stays at the settled probe position. Remove the plate or sensor
before authorizing further motion. See the [controller contract](controller.md#z-probe).

A managed run requires a verified G54 XYZ work reference, the spindle off,
and a verified machine envelope. The request selects `managed: "marker"` or
`managed: "carve"` and supplies `entry_x_mm` and `entry_y_mm`. It may also
provide a positive `retract_z_mm` override. Select the entry point and a retract
height that clears the stock, clamps, plate, and other fixtures for both
traverses. Sender checks the staged program and the entire generated entry and
return paths before any generated movement, then confirms each move with a
fresh Idle position. It checks program travel again from the observed entry
before streaming.

Sender raises to at least retract Z and traverses to the declared work XY.
For a marker it lowers at the configured approach feed to work Z zero. A
marker program must establish its first XY stroke at that entry and work Z
zero. Its setup can include a Z-only block or a rapid to the declared XY,
and the marker program may not start the spindle. A carve begins at clearance
and the staged program supplies its approach, plunge, and exit. At confirmed
program completion Sender turns off the spindle, raises to at least retract
Z, and returns to work X0 Y0 at that height. Completion details include
`managed`, `retract_z_mm`, `entry_work`, `entry_machine`, `final_machine`, and
`final_work`. Completion requires final position readback and durable
publication. A plain `run FILE` uses the staged program alone.

An interrupted program never starts normal finish moves. While streaming,
hold, resume, stop, and abort use the standard controls. Hold or stop during entry
cancels the generated jog and gates the program. Abort during entry resets GRBL
and waits for the restart banner. During finish, hold or stop cancels the generated jog and
prevents further finish moves. If a hold is confirmed during finish, abort
or stop is required before a new run. Checkpoint replay keeps its existing
workflow.

## Execution evidence

`run` is operator intent. Sender checks controller readiness and reports
alarms, rejected lines, disconnects, and timeouts. Snapshots report
`physical_motion: "unverified"` and give [drive-power evidence](power.md) separately
from controller state. The [completion invariant](../invariants/state_machine.md#sm-6-start_and_complete_require_evidence)
defines the required controller and journal evidence.

To qualify for a checkpoint, establish the machine reference with `home`
and verify the active XYZ work zero through manual zero commands or verified Z
probing with manual X and Y zero. The checkpoint also requires supported modal state
and fresh coordinate evidence.

A service restart, controller reset, or a fault that invalidates position
clears machine reference evidence. Use `home` to establish it before `run`.
Sender checks the sendable blocks from the staged file against the installed
profile's verified, signed XYZ envelope using the current controller's homed
Idle position, modal state, and effective work offset. The check includes the
initial position, the approach to the first target, and the complete sweep of
every supported arc. Calculated targets and arc extrema must fit after allowing
for controller report precision, numeric rounding, and step resolution. Sender
confirms the starting evidence again before streaming. A failed check keeps
the stream gated. Program-specific failures
identify the physical source line and travel violations identify the axis.

The GRBL preflight supports G0/G1 motion, planar IJK-center G2/G3 arcs in the
three principal planes, G20/G21 units, G90/G91 distance
modes, G91.1 incremental arc centers, and G94 feed. It accepts reselecting the
active work system, G4 dwell, spindle and coolant controls, and terminal M2/M30.
Programmed work-system changes, offset changes, machine-coordinate overrides,
reference moves, helical or radius-format arcs, and other unevaluated commands
block the run. Arcs also require controller `$12` tolerance evidence and a
radius that lets Sender bound the controller's interpolation. Generated jog
and recovery positioning also use the verified envelope.
The travel check covers machine coordinates. Check stock, tooling, and fixture
clearance at the machine.

A paused or unresolved queue remains gated. Graceful shutdown requests active
job termination or jog cancellation and interrupts any recovery in progress.
A power cut or abrupt process termination can leave the outcome unknown.
