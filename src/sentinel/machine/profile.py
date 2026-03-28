from __future__ import annotations

import tomllib
from dataclasses import dataclass, field
from pathlib import Path

DEFAULT_MACHINES_DIR = Path.home() / ".sentinel" / "machines"


@dataclass(frozen=True)
class Envelope:
    x_min: float = 0
    x_max: float = 1219
    y_min: float = 0
    y_max: float = 1219
    z_min: float = -100
    z_max: float = 0


@dataclass(frozen=True)
class Origin:
    default_corner: str = "front-left"
    x_offset: float = 10.0
    y_offset: float = 10.0
    z_reference: str = "top-of-stock"


@dataclass(frozen=True)
class Homing:
    sequence: tuple[str, ...] = ("z", "x", "y")
    restore_g54: bool = True
    require_probe_if_drift: bool = True


@dataclass(frozen=True)
class Probing:
    z_probe_available: bool = True
    z_probe_feed: float = 100
    z_probe_seek: float = 500
    z_probe_retract: float = 2.0
    touch_plate_thickness: float = 0


@dataclass(frozen=True)
class Features:
    spindle_feedback: bool = False
    coolant: bool = False
    tool_change: bool = False
    laser: bool = False


@dataclass(frozen=True)
class MachineProfile:
    id: str = "default"
    name: str = "Default Machine"
    controller: str = "grbl"
    port: str = "/dev/ttyUSB0"
    baud: int = 115200
    envelope: Envelope = field(default_factory=Envelope)
    origin: Origin = field(default_factory=Origin)
    homing: Homing = field(default_factory=Homing)
    probing: Probing = field(default_factory=Probing)
    features: Features = field(default_factory=Features)


def load_profile(machine_id: str, machines_dir: Path = DEFAULT_MACHINES_DIR) -> MachineProfile:
    path = machines_dir / f"{machine_id}.toml"
    if not path.exists():
        raise FileNotFoundError(f"Machine profile not found: {path}")

    with open(path, "rb") as f:
        raw = tomllib.load(f)

    machine_section = raw.get("machine", {})
    homing_raw = raw.get("homing", {})
    if "sequence" in homing_raw:
        homing_raw["sequence"] = tuple(homing_raw["sequence"])

    return MachineProfile(
        id=machine_section.get("id", machine_id),
        name=machine_section.get("name", machine_id),
        controller=machine_section.get("controller", "grbl"),
        port=machine_section.get("port", "/dev/ttyUSB0"),
        baud=machine_section.get("baud", 115200),
        envelope=Envelope(**raw.get("envelope", {})),
        origin=Origin(**raw.get("origin", {})),
        homing=Homing(**homing_raw),
        probing=Probing(**raw.get("probing", {})),
        features=Features(**raw.get("features", {})),
    )
