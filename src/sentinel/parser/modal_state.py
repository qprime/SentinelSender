from __future__ import annotations

from dataclasses import dataclass, replace


@dataclass(frozen=True)
class ModalState:
    motion_mode: str = "G0"
    coordinate_system: str = "G54"
    units: str = "G21"
    distance_mode: str = "G90"
    plane: str = "G17"
    feed_rate: float = 0.0
    spindle_speed: float = 0.0
    spindle_state: str = "M5"

    MOTION_MODES = frozenset({"G0", "G1", "G2", "G3", "G38.2", "G38.3", "G38.4", "G38.5", "G80"})
    COORDINATE_SYSTEMS = frozenset({"G54", "G55", "G56", "G57", "G58", "G59"})
    UNIT_MODES = frozenset({"G20", "G21"})
    DISTANCE_MODES = frozenset({"G90", "G91"})
    PLANE_MODES = frozenset({"G17", "G18", "G19"})
    SPINDLE_STATES = frozenset({"M3", "M4", "M5"})

    def apply_word(self, word: str, value: float | None = None) -> ModalState:
        upper = word.upper()
        if upper in self.MOTION_MODES:
            return replace(self, motion_mode=upper)
        if upper in self.COORDINATE_SYSTEMS:
            return replace(self, coordinate_system=upper)
        if upper in self.UNIT_MODES:
            return replace(self, units=upper)
        if upper in self.DISTANCE_MODES:
            return replace(self, distance_mode=upper)
        if upper in self.PLANE_MODES:
            return replace(self, plane=upper)
        if upper in self.SPINDLE_STATES:
            return replace(self, spindle_state=upper)
        if upper == "F" and value is not None:
            return replace(self, feed_rate=value)
        if upper == "S" and value is not None:
            return replace(self, spindle_speed=value)
        return self

    def restoration_commands(self) -> list[str]:
        commands = [
            self.units,
            self.distance_mode,
            self.plane,
            self.coordinate_system,
            f"F{self.feed_rate:g}",
        ]
        if self.spindle_state in ("M3", "M4"):
            commands.append(f"S{self.spindle_speed:g}")
            commands.append(self.spindle_state)
        return commands
