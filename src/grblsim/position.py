from __future__ import annotations

from dataclasses import dataclass, replace


@dataclass(frozen=True)
class SimPosition:
    x: float = 0.0
    y: float = 0.0
    z: float = 0.0


@dataclass(frozen=True)
class WCSOffsets:
    g54: SimPosition = SimPosition()
    g55: SimPosition = SimPosition()
    g56: SimPosition = SimPosition()
    g57: SimPosition = SimPosition()
    g58: SimPosition = SimPosition()
    g59: SimPosition = SimPosition()

    def get(self, wcs: str) -> SimPosition:
        result: SimPosition = getattr(self, wcs.lower())
        return result

    def set(self, wcs: str, offset: SimPosition) -> WCSOffsets:
        return replace(self, **{wcs.lower(): offset})


@dataclass(frozen=True)
class Envelope:
    x_min: float
    x_max: float
    y_min: float
    y_max: float
    z_min: float
    z_max: float

    def contains(self, pos: SimPosition) -> bool:
        return (
            self.x_min <= pos.x <= self.x_max
            and self.y_min <= pos.y <= self.y_max
            and self.z_min <= pos.z <= self.z_max
        )


class PositionTracker:
    def __init__(self) -> None:
        self._mpos = SimPosition()
        self._wcs_offsets = WCSOffsets()
        self._coordinate_system = "G54"
        self._home = SimPosition()
        self._envelope: Envelope | None = None

    @property
    def mpos(self) -> SimPosition:
        return self._mpos

    @property
    def work_position(self) -> SimPosition:
        offset = self._wcs_offsets.get(self._coordinate_system)
        return SimPosition(
            x=self._mpos.x - offset.x,
            y=self._mpos.y - offset.y,
            z=self._mpos.z - offset.z,
        )

    @property
    def coordinate_system(self) -> str:
        return self._coordinate_system

    def move_to(self, x: float | None, y: float | None, z: float | None) -> bool:
        target = SimPosition(
            x=x if x is not None else self._mpos.x,
            y=y if y is not None else self._mpos.y,
            z=z if z is not None else self._mpos.z,
        )
        if self._envelope is not None and not self._envelope.contains(target):
            return False
        self._mpos = target
        return True

    def set_wcs_offset(self, wcs: str, offset: SimPosition) -> None:
        self._wcs_offsets = self._wcs_offsets.set(wcs, offset)

    def select_wcs(self, wcs: str) -> None:
        self._coordinate_system = wcs

    def home(self) -> None:
        self._mpos = SimPosition(self._home.x, self._home.y, self._home.z)

    def set_envelope(
        self,
        x_min: float,
        x_max: float,
        y_min: float,
        y_max: float,
        z_min: float,
        z_max: float,
    ) -> None:
        self._envelope = Envelope(x_min, x_max, y_min, y_max, z_min, z_max)

    def format_status_positions(self, report_mode: int) -> str:
        mpos = self._mpos
        wpos = self.work_position
        mpos_str = f"MPos:{mpos.x:.3f},{mpos.y:.3f},{mpos.z:.3f}"
        wpos_str = f"WPos:{wpos.x:.3f},{wpos.y:.3f},{wpos.z:.3f}"
        if report_mode == 0:
            return mpos_str
        if report_mode == 1:
            return wpos_str
        return f"{mpos_str}|{wpos_str}"
