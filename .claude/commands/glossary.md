---
description: Look up SentinelSender terminology, GRBL protocol commands, serial concepts, and CNC sender terms. Use when the user asks what a term means, what an abbreviation stands for, or needs clarification on project-specific vocabulary.
---

# Glossary

## Abbreviations & Acronyms

| Term | Expansion | Context |
|------|-----------|---------|
| CNC | Computer Numerical Control | Machine tool controller |
| GRBL | G-code Real-time Boot Loader | Open-source CNC firmware |
| grblHAL | GRBL Hardware Abstraction Layer | 32-bit GRBL fork with extended features |
| NUT | Network UPS Tools | UPS monitoring daemon |
| RX | Receive | GRBL serial receive buffer |
| SLB | Super Longboard | Sienci's 32-bit controller board |
| TOML | Tom's Obvious Minimal Language | Configuration file format |
| UPS | Uninterruptible Power Supply | Battery backup for power flicker protection |
| VFD | Variable Frequency Drive | Spindle motor controller |
| WCS | Work Coordinate System | G54-G59 offset systems |

## GRBL Protocol

### Real-Time Commands (no newline, bypass buffer)

| Byte | Command | Purpose |
|------|---------|---------|
| `?` | Status query | Returns machine state, position |
| `!` | Feed hold | Pause motion, decelerate to stop |
| `~` | Cycle start/resume | Resume from feed hold |
| `0x18` | Soft reset | Reset GRBL, clear buffers |

### Status Response Format

```
<State|MPos:x,y,z|WPos:x,y,z|Bf:n,n|FS:f,s>
```

| Field | Meaning |
|-------|---------|
| State | Idle, Run, Hold, Jog, Alarm, Door, Check, Home, Sleep |
| MPos | Machine position (absolute) |
| WPos | Work position (with WCS offset applied) |
| Bf | Buffer state (planner blocks, RX bytes available) |
| FS | Feed rate, spindle speed |

### G-Code Commands (ISO 6983)

| Code | Meaning |
|------|---------|
| F | Feed rate (mm/min) |
| G0 | Rapid positioning (no cutting) |
| G1 | Linear interpolated cut |
| G2/G3 | Arc CW/CCW |
| G17/G18/G19 | XY/XZ/YZ plane selection |
| G20/G21 | Inch/millimeter units |
| G28 | Return to home position |
| G54-G59 | Work coordinate systems |
| G90/G91 | Absolute/incremental distance mode |
| M2 | End program |
| M3/M4 | Spindle on CW/CCW |
| M5 | Spindle off |
| M6 | Tool change (grblHAL only) |
| S | Spindle speed (RPM) |

### Modal Groups

| Group | Commands | Description |
|-------|----------|-------------|
| Motion | G0, G1, G2, G3, G38.x, G80 | Active motion mode |
| Coordinate | G54-G59 | Active work coordinate system |
| Units | G20, G21 | Inch or millimeter |
| Distance | G90, G91 | Absolute or incremental |
| Plane | G17, G18, G19 | Active arc plane |
| Spindle | M3, M4, M5 | Spindle state |

## Serial Communication

| Term | Definition |
|------|------------|
| Baud rate | Serial bits per second (typically 115200 for GRBL) |
| Character counting | Flow control: track bytes sent vs buffer size, don't exceed 128 bytes |
| Flow control | Managing data rate between sender and controller |
| Line protocol | Send line → wait for `ok` or `error:N` acknowledgment |
| RX buffer | GRBL's 128-byte serial receive buffer |

## SentinelSender Components

| Component | Module | Purpose |
|-----------|--------|---------|
| Parser | `sentinel/parser/` | G-code tokenization and modal state tracking |
| Executor | `sentinel/executor/` | State machine, serial streaming, flow control |
| Journal | `sentinel/journal/` | Atomic checkpoint writes for crash recovery |
| Power Monitor | `sentinel/power/` | UPS status polling, power event detection |
| Recovery Manager | `sentinel/recovery/` | Position verification, checkpoint resume |
| Machine Profile | `sentinel/machine/` | Per-machine configuration (envelope, homing, probing) |

## Executor States

| State | Description |
|-------|-------------|
| IDLE | No job loaded, ready to accept |
| RUNNING | Actively streaming G-code |
| PAUSED | Feed hold active, can resume |
| STOPPING | Draining buffer, preparing to stop |
| STOPPED | Job complete or aborted |
| RECOVERING | Loading checkpoint, verifying position |

## Power States

| State | Description |
|-------|-------------|
| NORMAL | Running on mains power |
| WARNING | On battery, time remaining > threshold |
| CRITICAL | On battery, time remaining < threshold — trigger shutdown |
| RESTORED | Power returned after battery event |

## Recovery Terms

| Term | Definition |
|------|------------|
| Checkpoint | Snapshot of execution state (line number, position, modal state) |
| G54 restore | Re-applying stored work coordinate offset after re-homing |
| Position drift | Difference between checkpoint position and current machine position |
| Soft resume | Running first N mm at reduced feed rate after recovery |
| Tolerance | Maximum acceptable position drift (default 0.1mm) |

## Manufacturing Terms

| Term | Definition |
|------|------------|
| Feed hold | Controlled deceleration to stop during a cut |
| Feed rate | Speed of tool travel during cutting (mm/min) |
| Homing | Machine finding its reference position via limit switches |
| Plunge rate | Vertical feed rate when entering material |
| Safe Z | Height above stock for rapid moves without collision |
| Spoilboard | Sacrificial surface beneath the workpiece |
| Stock | Raw material workpiece |
| Work zero | Operator-defined origin point on the stock |
