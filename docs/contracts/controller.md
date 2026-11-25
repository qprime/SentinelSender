# GRBL controller session

One controller session owns GRBL communication, framing, and flow control. The I/O layer supplies its byte stream. See the [controller connection map](architecture.md#controller-connection).

## Connection and status

- The first transport uses USB serial at a configured baud rate (115200 by default), 8N1, with no hardware or software flow control. Choose the endpoint explicitly. The POSIX adapter requests exclusive access, releases it on close, and clears hang-up-on-close. Session discovery sends realtime status (`?`), the read-only build query (`$I`), and a fresh status request. Once GRBL 1.1 is ready, the machine service queries settings with `$$` for reporting units and homing configuration. If an operation is still closing after a reconnect, Sender defers that query until cleanup finishes. Reporting-unit and homing booleans accept bare `$13=0`/`$13=1` and `$22=0`/`$22=1` replies, including the Genmitsu GD32 firmware’s optional ` (description)` suffix. Other values and malformed suffixes do not establish settings evidence. Homing uses settings read in the current controller epoch. The controller can report an alarm or unverified position while its protocol is reachable.
- A GRBL homing cycle can remain silent until its command reply. Before transmitting `$H`, settle any outstanding status request. While homing awaits its paired reply, defer new status requests; realtime hold and reset remain available. After the reply, resume polling and require a new correlated Idle report with machine position to confirm homing. Cancel an unsent home on a status deadline or hold, including power interruption and shutdown. A genuine status timeout still leaves later reports uncorrelated for the rest of the epoch.
- The session discovers GRBL 1.1, the Genmitsu GD32 build observed in the lab, and grblHAL through build information. It retains advertised options and buffer sizes. Unknown firmware only reaches the discovery path. AltMill Ethernet and controller-specific extensions can use a later transport or dialect implementation.
- Frame at LF, stripping an optional CR. Preserve split and combined replies, and discard an oversized frame through its next delimiter. Acknowledgments, alarms, status, startup banners, and bracketed build information are distinct. Preserve raw status and its optional XYZ and A, work offset, hold substate, and buffer fields.
- Position evidence is either observed or unknown. The session exposes coordinates in the controller's reported units. The job and service normalize positions using reporting settings and verify references with current controller evidence. A live USB connection or Idle report alone cannot establish physical readiness.
- Permit one outstanding status request. A timed-out request makes later status observations uncorrelated for the rest of the epoch. grblHAL status is also exposed without assigning it to a specific request, since configurations can emit unsolicited reports. The caller receives the observation time, sequence, and epoch.

## Controller settings readback

The explicit `settings` command uses the session's `$$` line path. Sender
separates status reports from setting records and returns the report only
after the paired `ok` in the originating epoch. A full reply contains each
standard GRBL 1.1 setting ID and all additional records sent by the board.
An absent standard ID, a malformed record, or a repeated ID makes the report
incomplete. A settings reply timeout retires the connection so subsequent
commands use a newly discovered epoch. A complete reply refreshes the
controller settings Sender uses for motion. Changes to position report
units, homing enablement, XYZ steps per millimeter, or arc tolerance
invalidate the previous position and reference evidence. If an incomplete
reply contradicts a setting used for motion, Sender clears the previous
evidence and repeats its setup read. The installed machine profile
remains independent of the readback.

The `settings-write` transaction reads the previous value, obtains a new
correlated Idle observation, and rechecks that observation and epoch at
dispatch. Before sending the settings line, settle any outstanding status
poll. Defer ordinary status polls while the controller processes the write
and wait for its paired reply before querying `$$` again. A write reply
timeout retires the connection. A complete readback in the same epoch
confirms success when the value matches the request. Compare all three
travel values between the reports. Drift invalidates home and work
references, even if the targeted setting matches. Soft-limit activation
also requires that the approved travel and verified home remain established.
Shutdown and explicit reset cancel a settings line still waiting to be
dispatched. A line whose dispatch may already have begun stays uncertain.

A possibly applied write with missing verification invalidates the previous
reference and blocks dependent motion and new writes. Sender automatically
asks for a full report on the supported controller to reconcile the setting.
The report establishes the controller's current value. The original
operation stays uncertain across reconnect and is never resent.

## Modal readback

The observed `GD32 V2.1.20220827:` build reports a bare `M` in the program-flow slot, for example `[GC:G0 G54 G17 G21 G90 G94 M5 M M9 T0 F0 S0]`. For that exact build, modal readback accepts the single interior `M5 M M9` shape as the OEM omitted program-flow number. It requires those to be the report's only three `M` letters, preserving explicit spindle-off evidence and rejecting additional, competing, or compound M-words. Other report words still use the normal supported-mode checks. Other firmware and other bare-word shapes remain unsupported. This compatibility rule applies only to controller readback; program input stays strict. It does not establish home, work zero, position, or a completed checkpoint boundary.

## Z probe

The GRBL 1.1 path checks a fresh correlated Idle report. The probe input
appears as `P` in the `Pn` field when asserted. Sender issues a spindle-off
metric incremental `G38.2` with explicit downward travel and feed. It accepts
a single successful `[PRB:x,y,z:1]` paired with that probe's acknowledgment in
the same session. The historical `PRB` field returned by `$#` supplies no
evidence for this command. An asserted input, a failed trigger, a malformed
or duplicate report, or unusable position cannot establish a work reference.

The trigger is reported in machine coordinates and normalized using verified
controller report units. The effective work Z offset is trigger machine Z
minus the requested plate height. The settled tool can be below the trigger
point. Sender derives the `G10 L20 P0 Z` value from the settled machine
position and the trigger-based offset, then reads back the offset and
position in fresh correlated Idle reports. X and Y must agree with the
existing offset. After verification the parser is left in G21/G90/G94/G0
with the spindle off. The manual `zero z` workflow uses the active work
system and readback without issuing a probe.

## Managed positioning

Managed runs use individually acknowledged, absolute machine-coordinate
`$J=G21 G90 G53` moves. Each move has an explicit feed and uses a fresh, correlated
Idle position and the verified G54 offset. GRBL jogging preserves the
program's modal state. Sender confirms the machine target after each move
and checks the starting modal state again before streaming. A completed
program drains to correlated Idle before Sender issues M5. Sender uses the
subsequent position and offset readback to admit finish movement. A final correlated read verifies the raised work X0 Y0 position
with the same offset. GRBL realtime cancellation, hold, and reset remain
available when motion is interrupted.

See the [GRBL jogging protocol](https://github.com/gnea/grbl/blob/master/doc/markdown/jogging.md)
and [probe reporting implementation](https://github.com/gnea/grbl/blob/master/grbl/report.c).

## Program lines and realtime control

- Accept an ASCII program line without a terminator, subject to the session's line limit (79 bytes before LF in the service). Reserve its encoded bytes with a trailing LF. System commands and realtime bytes use separate paths. The caller can offer a line again after backpressure. A line reported uncertain must never be offered as an automatic retry.
- When the selected firmware reports a usable receive window, admit lines whose encoded bytes fit within the remaining capacity. If capacity is unavailable for a recognized dialect, admit one line at a time. Count the reservation through its FIFO `ok` or `error`. Live `Bf` observations leave send credit unchanged.
- A normal run uses the XYZ steps per millimeter from `$$` and uses the controller's `$12` arc tolerance to bound planar interpolation. Sender twice obtains `$G`, the tool-length offset from `$#`, and a correlated Idle report with position and `WCO`. The second read verifies the evidence used for the travel check. The session checks that observation and epoch at first dispatch. It waits for each program block's acknowledgment before writing the next block to GRBL. A rejected block can leave the controller in a different modal or position state from the path verified by preflight.
- The session reports separate queued, transmitted, and acknowledged events. A paired reply that arrives before the local write callback establishes transmission. The job layer decides whether commanded motion was completed. An `error` releases the corresponding credit and suspends new program traffic. Keep the identity of lines already started so their replies can still be reported. Checkpoints and job-end decisions use independently verified controller state.
- Realtime status, hold, resume, jog cancellation, and reset are serialized as single bytes. A hold gates normal line writes and has priority at the next write boundary. The caller decides when to request resume. Held motion is confirmed by a corresponding fresh controller observation.

## Failure and reconnect

- A transport deadline, error, EOF, or incomplete write faults the link. An observed reset ends the active epoch. Pending lines that began transmission report uncertainty, and lines waiting to be written report cancellation. Ignore callbacks that arrive from a previous connection.
- An interruption such as a GRBL safety door report discards unsent program lines and queued cycle-start requests. Already-dispatched lines remain uncertain and keep their reply order. A new run requires reconciled controller state and fresh operator authorization. A normal operator hold retains queued input for a permitted resume of the same run.
- A line reply deadline suspends program admission and keeps the affected line identities. Late replies are reported as late outcomes. Realtime status and hold remain available on the open link. A fresh connection establishes a new epoch and repeats discovery. Resume and any replay require the caller's decision.

## Verification

CTest covers the protocol and the session using a controllable byte stream, including the three- and four-axis status formats, delayed arc acknowledgment, hold priority, byte-window exhaustion, single-line fallback, and interrupted writes. The optional bench check uses the C++ test executable and the lab machine's USB device. Verify the device is free and the machine is idle before opening it.

```sh
build/dev/tests/sentinel_controller_probe /dev/serial/by-id/usb-1a86_USB_Serial-if00-port0
```

The probe opens the session, reports firmware and status, and closes. The supervised motion validation is tracked in [#22](https://github.com/qprime/SentinelSender/issues/22).
