# Machine service and command interface

`sentinel-service` owns one GRBL controller, the active job, and the journal
workers. Start it on the Pi with the [job settings](journal.md#configuration).

```sh
sentinel-service --config sender.toml
sentinel-sender status --json
sentinel-sender discover --json
sentinel-sender run ./panel.nc --json
sentinel-sender run ./relief.nc --submit --json
sentinel-sender operation OPERATION_ID --json
```

The default Unix socket is `/tmp/sentinel-sender-<uid>/control.sock`. Both
programs accept `--socket` with the same absolute path. The parent directory
must be owned by the service user and have mode `0700`. The socket has mode
`0600`. Run the CLI and Sentinel Live under the service user's account. A
lock prevents a second service from replacing an active service's socket.
Only the machine service opens the configured serial device.

## Command catalog

`discover` publishes the same versioned command names, argument names,
preconditions, and result descriptions that the CLI uses. Operation
acceptance is conditional on the current status and any required readback.

| Command | Inputs and confirmed result |
| --- | --- |
| `status` | Connection, epoch, current controller report, position evidence, startup settings, and active run progress. |
| `operation ID` | Checks an accepted operation's current or terminal result. |
| `events --after N` | Reads up to 16 ordered events and a current snapshot. |
| `home` | Requires Idle or Alarm and configured homing. Completion requires the homing reply and fresh Idle with machine position. |
| `unlock` | Requires Alarm. Reports Idle after unlock and leaves the machine reference unverified. |
| `jog x DISTANCE --feed FEED` | Accepts x, y, or z in millimeters, and mm/min. Requires a homed machine with fresh position and verified signed bounds. One relative jog at a time. Default feed 300 mm/min, capped at 600 mm/min and 30 seconds of nominal travel. GRBL jogs preserve the job's modal state. |
| `jog-cancel` | Cancels an active jog and checks a fresh Idle. A disconnect of the originating client requests the same cancellation. |
| `zero [x\|y\|z\|all]` | Sets work zero in the active work coordinate system from Idle. Confirms selected work values by readback. |
| `run FILE` | Uses a path on the Pi. The service stages the source, reads modal state, and proves fresh Idle before sending the first line. The explicit command authorizes the run. |
| `hold`, `resume` | Communicate with the active job. Hold succeeds on confirmed Hold:0. Resume requires the held run and current controller session. |
| `stop`, `abort` | Stop asks for a controlled hold and reports uncertainty when the queue could still move. Abort resets GRBL and waits for its restart banner. |
| `checkpoints RUN_ID` | Returns eligible checkpoints newest-first from the durable journal. Use `--before-sequence` for the next page. |
| `recover-plan RUN_ID` | Verify the staged program and select the newest eligible checkpoint. Use `--checkpoint SEQUENCE` to rewind farther and `--soft` for reduced-feed re-entry. |
| `recover-setup PLAN_ID` | Confirm fresh homing and manual restoration of the original XYZ work zero. Returns the planned clearance path. |
| `recover PLAN_ID` | Authorize repositioning to clearance with the spindle off. |
| `recover-spindle PLAN_ID` | Separately authorize spindle preparation, controlled approach, and replay. |

The CLI sends an absolute path for `run`. The source is copied and hashed
before motion. The staged copy is the file used for execution and later
inspection. Accepted jobs continue when clients disconnect. A jog keeps its
connection open through completion. The CLI's `--submit` is available for
operations that may outlive the client, including `run`. A jog needs its own live connection.

See [checkpoint recovery](recovery.md) for the operator sequence and machine settings.

GRBL 1.1 is the initial operating dialect. Capability discovery reports
grblHAL when it is detected. The AltMill needs dialect-specific confirmation
before job and interactive motion commands are enabled.

## JSON and retry behavior

Send one UTF-8 JSON object per line on the local socket. A client may send
more requests on the same connection. Requests are limited to 16 KiB and
responses to 256 KiB.

```json
{"schema_version":1,"command":"status","arguments":{}}
```

For a state-changing command or checkpoint inspection, include a distinct
`request_id` and the `service_id` learned from status or discovery.

```json
{"schema_version":1,"service_id":"927184ea-ff10-aae1-3371","request_id":"panel-1","command":"run","arguments":{"file":"/var/lib/sentinel/jobs/panel.nc"}}
```

Responses include schema and service IDs, an `outcome`, and a reason when
available. An accepted result includes an `operation_id` and starting
snapshot. A job also has a durable `run_id`. Terminal replies include the
final snapshot, duration, and applicable command details or journal records.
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
return a nonzero exit code. Human progress uses stderr and ends when the
CLI stops waiting. Observers have their own connections and never direct the
controller session.

Events include `schema_version`, a sequence local to the service instance,
`type`, and a stable `payload`. Payloads carry run and operation identity
where applicable. On `gap: true` or a changed service ID, consume the
returned snapshot and continue from `next_after`.

## Execution evidence

`run` is operator intent. Sender checks controller readiness and reports
alarms, rejected lines, disconnects, and timeouts. Snapshots report `physical_motion: "unverified"`. Drive power is reported independently of controller state. See the [power contract](power.md) for UPS events and drive-power confidence. Job completion means the controller
acknowledged the whole program and returned to Idle after the final reply,
and the terminal journal record is durable. For an eligible checkpoint in
this release, establish the machine reference with `home` and verify the
active work zero with `zero all` before running. The checkpoint also requires
supported modal state and fresh coordinate evidence. The Genmitsu has reported Idle over USB with the drives off.

A service restart, controller reset, or a fault that invalidates position
clears machine reference evidence. Jogging requires fresh evidence and
checked bounds. A paused or unresolved queue remains gated. Shutdown
requests a controlled stop or jog cancellation before closing. A power
cut or abrupt process termination can leave the outcome unknown.
