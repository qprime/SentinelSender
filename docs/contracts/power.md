# UPS monitoring and power interruption

Sender's power policy is designed for a UPS that supplies only the Raspberry Pi. The CNC axis
drives and spindle use their own mains power. GRBL may stay visible through the
Pi's USB connection during an outage. A controller status report provides
controller evidence and leaves physical power and motion unverified.

## Configuration

Once the HAT provides a local NUT feed, add `[power]` to the Sender TOML settings.
Until then, omit that table and Sender reports the monitor as disabled.

```toml
[power]
ups = "ups"
address = "127.0.0.1"
port = 3493
poll_ms = 500
battery_poll_ms = 250
query_timeout_ms = 350
# Optional when the HAT exposes useful estimates
# critical_runtime_seconds = 60
# critical_charge_percent = 15
```

Use the UPS name configured in NUT. It is required and accepts up to 64 letters, numbers, dots, underscores, and hyphens. The example shows defaults for the connection and polling fields.
The address is a numeric IPv4 or IPv6 address. Poll and query values are in
milliseconds and accept 50 through 60,000. The poll interval is measured
after each query. Remaining-runtime thresholds accept 1 through 86,400
seconds, and charge thresholds accept 1 through 100 percent.

Sender uses a bounded, read-only NUT query and reads `ups.status`,
`battery.runtime`, and `battery.charge` when available. Input and monitor
health are independent. An unavailable or timed-out query leaves the last
valid reading as historical data. A configured monitor must have a fresh
available result before admitting new motion. During an active job, a
monitor failure is reported separately and the controller remains
responsive to manual hold, stop, and abort.

## Response

- **On battery or UPS off.** Gate new G-code as soon as Sender observes input
  loss. If a run is staging, cancel it before transmission. During an active
  run, request hold and wait up to 1.5 seconds for a correlated status.
- **Critical battery or forced shutdown.** Low battery or a configured
  runtime or charge threshold raises an on-battery reading to critical. A forced shutdown
  also trips the motion gate while the UPS is still reporting mains.
- **Interruption result.** Record `confirmed` for GRBL `Hold:0`,
  `idle_reported` for reported Idle, `controller_unavailable` for link loss
  or alarm, or `unconfirmed` when the deadline expires. The result cannot
  extend the completed checkpoint boundary or re-enable buffered work.
- **Mains restored.** Publish and record restoration. An interrupted job
  remains terminal. An explicit operator command is needed to clear an
  unresolved controller queue, and recovery follows the separate workflow.

The Pi-only topology provides no drive energy for a controlled retract or
park. An interrupted streamed job issues a hold. Before checkpoint replay starts, input loss cancels the recovery attempt and requests a controller reset if a generated command could still be pending or the spindle could be running. An active jog gets a realtime jog-cancel request. An active home gets a hold request and an unverified outcome. The monitor reports
`drive_power: "at_risk"` while input power may be lost and `"unknown"`
otherwise. Pi shutdown belongs to NUT or the HAT's shutdown service.
Sender handles controlled process termination and attempts to flush its
journal within the existing shutdown grace period.

## Evidence and durability

Status and the versioned `power` service events include monitor health,
the last UPS reading, whether the power gate allows new motion, power-event severity, and the affected run when applicable. On restart, the first live reading can report restoration
after a recorded outage. A history of the last 128 power
events is written atomically as `power-events.json` in the configured
journal root. Job interruptions also use the normal terminal job record
and add the `power_hold` field. They preserve earlier valid checkpoints.
Publication failures are reported in the service and do not release the
motion gate.

[#22](https://github.com/qprime/SentinelSender/issues/22) uses simulated NUT
and GRBL to validate the power-event workflow on the Pi. The deployment
configuration leaves `[power]` unset. UPS hardware selection and commissioning,
including telemetry and shutdown timing, are deferred.
