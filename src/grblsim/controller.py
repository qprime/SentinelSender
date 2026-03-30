from __future__ import annotations

import enum
from dataclasses import dataclass
from typing import Callable

from grblsim.interpreter import MOTION_CODES, ParsedLine
from grblsim.position import PositionTracker
from grblsim.response import Response, ResponseQueue, ResponseType

BANNER = "Grbl 1.1h ['$' for help]"
BUILD_VERSION = "[VER:1.1h.20190825:]"
BUILD_OPTIONS = "[OPT:V,15,128]"

_MODAL_CODES: dict[str, str] = {
    "G17": "plane",
    "G18": "plane",
    "G19": "plane",
    "G20": "units",
    "G21": "units",
    "G90": "distance_mode",
    "G91": "distance_mode",
    "M3": "spindle_state",
    "M4": "spindle_state",
    "M5": "spindle_state",
}

_PROGRAM_END_CODES = frozenset({"M0", "M2", "M30"})
_COOLANT_CODES = frozenset({"M7", "M8", "M9"})
_WCS_CODES = frozenset({"G54", "G55", "G56", "G57", "G58", "G59"})


class GrblState(enum.Enum):
    IDLE = "Idle"
    RUN = "Run"
    HOLD = "Hold"
    ALARM = "Alarm"
    HOME = "Home"
    CHECK = "Check"


@dataclass
class SimModalState:
    motion_mode: str = "G0"
    units: str = "G21"
    distance_mode: str = "G90"
    plane: str = "G17"
    coordinate_system: str = "G54"
    feed_rate: float = 0.0
    spindle_speed: float = 0.0
    spindle_state: str = "M5"


_CommandHandler = Callable[["GrblController", str, dict[str, float]], int | None]


def _handle_modal(ctrl: GrblController, code: str, params: dict[str, float]) -> int | None:
    attr = _MODAL_CODES[code]
    setattr(ctrl._modal, attr, code)
    if "S" in params and code in {"M3", "M4"}:
        ctrl._modal.spindle_speed = params["S"]
    return None


def _handle_wcs(ctrl: GrblController, code: str, _params: dict[str, float]) -> int | None:
    ctrl._modal.coordinate_system = code
    ctrl._position.select_wcs(code)
    return None


def _handle_program_end(ctrl: GrblController, _code: str, _params: dict[str, float]) -> int | None:
    ctrl._state = GrblState.IDLE
    return None


def _handle_coolant(_ctrl: GrblController, _code: str, _params: dict[str, float]) -> int | None:
    return None


def _handle_dwell(_ctrl: GrblController, _code: str, _params: dict[str, float]) -> int | None:
    return None


def _handle_feed_rate_mode(_ctrl: GrblController, _code: str, _params: dict[str, float]) -> int | None:
    return None


def _handle_home_move(ctrl: GrblController, _code: str, params: dict[str, float]) -> int | None:
    x = params.get("X")
    y = params.get("Y")
    z = params.get("Z")
    if x is not None or y is not None or z is not None:
        ctrl._position.move_to(x, y, z)
    ctrl._position.home()
    return None


def _handle_feed(ctrl: GrblController, _code: str, params: dict[str, float]) -> int | None:
    ctrl._modal.feed_rate = params.get("F", ctrl._modal.feed_rate)
    return None


def _handle_spindle_speed(ctrl: GrblController, _code: str, params: dict[str, float]) -> int | None:
    ctrl._modal.spindle_speed = params.get("S", ctrl._modal.spindle_speed)
    return None


def _handle_unlock(ctrl: GrblController, _code: str, _params: dict[str, float]) -> int | None:
    ctrl._state = GrblState.IDLE
    return None


def _handle_homing_cycle(ctrl: GrblController, _code: str, _params: dict[str, float]) -> int | None:
    ctrl._state = GrblState.HOME
    ctrl._position.home()
    ctrl._state = GrblState.IDLE
    return None


def _handle_settings(_ctrl: GrblController, _code: str, _params: dict[str, float]) -> int | None:
    return None


def _handle_build_info(ctrl: GrblController, _code: str, _params: dict[str, float]) -> int | None:
    ctrl._response_queue.enqueue(Response(ResponseType.MESSAGE, BUILD_VERSION))
    ctrl._response_queue.enqueue(Response(ResponseType.MESSAGE, BUILD_OPTIONS))
    return None


def _build_dispatch() -> dict[str, _CommandHandler]:
    table: dict[str, _CommandHandler] = {}
    for code in _MODAL_CODES:
        table[code] = _handle_modal
    for code in _WCS_CODES:
        table[code] = _handle_wcs
    for code in _PROGRAM_END_CODES:
        table[code] = _handle_program_end
    for code in _COOLANT_CODES:
        table[code] = _handle_coolant
    table["G4"] = _handle_dwell
    table["G93"] = _handle_feed_rate_mode
    table["G94"] = _handle_feed_rate_mode
    table["G28"] = _handle_home_move
    table["F"] = _handle_feed
    table["S"] = _handle_spindle_speed
    table["$X"] = _handle_unlock
    table["$H"] = _handle_homing_cycle
    table["$$"] = _handle_settings
    table["$I"] = _handle_build_info
    return table


_DISPATCH = _build_dispatch()


class GrblController:
    def __init__(self, report_mode: int = 2) -> None:
        self._state = GrblState.IDLE
        self._position = PositionTracker()
        self._modal = SimModalState()
        self._response_queue = ResponseQueue()
        self._report_mode = report_mode
        self._line_count = 0

    @property
    def state(self) -> GrblState:
        return self._state

    @property
    def response_queue(self) -> ResponseQueue:
        return self._response_queue

    @property
    def position(self) -> PositionTracker:
        return self._position

    @property
    def modal(self) -> SimModalState:
        return self._modal

    def reset(self) -> None:
        self._state = GrblState.IDLE
        self._modal = SimModalState()
        self._line_count = 0
        self._response_queue.enqueue(Response(ResponseType.BANNER, BANNER))

    def execute(self, parsed: ParsedLine) -> None:
        if parsed.error_code is not None:
            self._response_queue.enqueue(Response(ResponseType.ERROR, f"error:{parsed.error_code}"))
            return

        if self._state == GrblState.ALARM:
            has_unlock = any(c.code in {"$X", "$H"} for c in parsed.commands)
            if not has_unlock:
                self._response_queue.enqueue(Response(ResponseType.ERROR, "error:9"))
                return

        for cmd in parsed.commands:
            error = self._execute_command(cmd.code, cmd.params)
            if error is not None:
                self._response_queue.enqueue(Response(ResponseType.ERROR, f"error:{error}"))
                return

        self._line_count += 1
        self._response_queue.enqueue(Response(ResponseType.OK, "ok"))

    def _execute_command(self, code: str, params: dict[str, float]) -> int | None:
        if code == "":
            return self._execute_motion(self._modal.motion_mode, params)
        if code in MOTION_CODES:
            return self._execute_motion(code, params)
        handler = _DISPATCH.get(code)
        if handler is not None:
            return handler(self, code, params)
        return None

    def _execute_motion(self, code: str, params: dict[str, float]) -> int | None:
        self._modal.motion_mode = code
        if "F" in params:
            self._modal.feed_rate = params["F"]

        if self._state == GrblState.IDLE:
            self._state = GrblState.RUN

        x = params.get("X")
        y = params.get("Y")
        z = params.get("Z")

        if self._modal.distance_mode == "G91":
            cur = self._position.mpos
            x = cur.x + x if x is not None else None
            y = cur.y + y if y is not None else None
            z = cur.z + z if z is not None else None

        has_position = x is not None or y is not None or z is not None
        if has_position and not self._position.move_to(x, y, z):
            self._state = GrblState.ALARM
            self._response_queue.enqueue(Response(ResponseType.ALARM, "ALARM:2"))
            return 20
        return None

    def query_status(self) -> None:
        pos_str = self._position.format_status_positions(self._report_mode)
        status = f"<{self._state.value}|{pos_str}|Bf:15,128|Ln:{self._line_count}>"
        self._response_queue.enqueue(Response(ResponseType.STATUS, status))

    def feed_hold(self) -> None:
        if self._state == GrblState.RUN:
            self._state = GrblState.HOLD

    def cycle_resume(self) -> None:
        if self._state == GrblState.HOLD:
            self._state = GrblState.RUN

    def soft_reset(self) -> None:
        self._state = GrblState.IDLE
        self._modal = SimModalState()
        self._line_count = 0
        self._response_queue = ResponseQueue()
        self._response_queue.enqueue(Response(ResponseType.BANNER, BANNER))
