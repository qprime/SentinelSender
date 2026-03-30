from __future__ import annotations

import enum
from dataclasses import dataclass

from sentinel.executor.grbl import GrblConnection
from sentinel.journal.reader import LoadedCheckpoint


class RecoveryAction(enum.Enum):
    RESUME_FROM_CHECKPOINT = "resume"
    RESUME_WITH_REWIND = "rewind"
    RESTART = "restart"


@dataclass(frozen=True)
class RecoveryPlan:
    action: RecoveryAction
    start_line: int
    modal_restoration_commands: list[str]
    needs_rehome: bool
    needs_reprobe: bool
    position_drift_mm: float


class RecoveryManager:
    def __init__(
        self,
        connection: GrblConnection,
        position_tolerance_mm: float = 0.1,
        soft_resume_distance_mm: float = 10.0,
        soft_resume_feed_percent: int = 25,
        safe_z_height: float = 10.0,
    ) -> None:
        self._conn = connection
        self._tolerance = position_tolerance_mm
        self._soft_distance = soft_resume_distance_mm
        self._soft_feed_pct = soft_resume_feed_percent
        self._safe_z = safe_z_height

    def assess(self, checkpoint: LoadedCheckpoint) -> RecoveryPlan:
        status = self._conn.query_status()
        if status is None:
            return RecoveryPlan(
                action=RecoveryAction.RESTART,
                start_line=0,
                modal_restoration_commands=[],
                needs_rehome=True,
                needs_reprobe=True,
                position_drift_mm=float("inf"),
            )

        if status.work_position is None or checkpoint.work_position is None:
            return RecoveryPlan(
                action=RecoveryAction.RESTART,
                start_line=0,
                modal_restoration_commands=[],
                needs_rehome=True,
                needs_reprobe=True,
                position_drift_mm=float("inf"),
            )

        drift = status.work_position.distance_to(checkpoint.work_position)
        needs_rehome = drift > self._tolerance
        needs_reprobe = needs_rehome

        return RecoveryPlan(
            action=RecoveryAction.RESUME_FROM_CHECKPOINT if not needs_rehome else RecoveryAction.RESTART,
            start_line=checkpoint.line_number if not needs_rehome else 0,
            modal_restoration_commands=checkpoint.modal_state.restoration_commands(),
            needs_rehome=needs_rehome,
            needs_reprobe=needs_reprobe,
            position_drift_mm=drift,
        )

    def prepare_resume(self, checkpoint: LoadedCheckpoint) -> list[str]:
        assert checkpoint.work_position is not None
        commands: list[str] = []
        commands.append(f"G0 Z{self._safe_z}")
        commands.extend(checkpoint.modal_state.restoration_commands())
        wp = checkpoint.work_position
        commands.append(f"G0 X{wp.x:g} Y{wp.y:g}")
        commands.append(f"G0 Z{wp.z:g}")
        return commands
