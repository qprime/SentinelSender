from __future__ import annotations

import tomllib
from dataclasses import dataclass, field
from pathlib import Path

DEFAULT_CONFIG_DIR = Path.home() / ".sentinel"
DEFAULT_CONFIG_PATH = DEFAULT_CONFIG_DIR / "config.toml"


@dataclass(frozen=True)
class ConnectionConfig:
    port: str = "/dev/ttyUSB0"
    baud: int = 115200


@dataclass(frozen=True)
class JournalConfig:
    directory: Path = field(default_factory=lambda: DEFAULT_CONFIG_DIR / "journals")
    checkpoint_interval: int = 50
    max_checkpoints: int = 10
    buffer_size: int = 100


@dataclass(frozen=True)
class PowerConfig:
    monitor_type: str = "none"
    nut_ups_name: str = "myups"
    critical_threshold_seconds: int = 60


@dataclass(frozen=True)
class RecoveryConfig:
    position_tolerance_mm: float = 0.1
    soft_resume_distance_mm: float = 10.0
    soft_resume_feed_percent: int = 25


@dataclass(frozen=True)
class SafetyConfig:
    require_confirmation_on_recovery: bool = True
    safe_z_height: float = 10.0
    spindle_warmup_delay_seconds: float = 3.0


@dataclass(frozen=True)
class Config:
    connection: ConnectionConfig = field(default_factory=ConnectionConfig)
    journal: JournalConfig = field(default_factory=JournalConfig)
    power: PowerConfig = field(default_factory=PowerConfig)
    recovery: RecoveryConfig = field(default_factory=RecoveryConfig)
    safety: SafetyConfig = field(default_factory=SafetyConfig)


def load_config(path: Path = DEFAULT_CONFIG_PATH) -> Config:
    if not path.exists():
        return Config()

    with open(path, "rb") as f:
        raw = tomllib.load(f)

    journal_raw = raw.get("journal", {})
    if "directory" in journal_raw:
        journal_raw = {**journal_raw, "directory": Path(journal_raw["directory"])}

    return Config(
        connection=ConnectionConfig(**raw.get("connection", {})),
        journal=JournalConfig(**journal_raw),
        power=PowerConfig(**raw.get("power", {})),
        recovery=RecoveryConfig(**raw.get("recovery", {})),
        safety=SafetyConfig(**raw.get("safety", {})),
    )
