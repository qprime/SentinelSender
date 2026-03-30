from __future__ import annotations

from unittest.mock import MagicMock

from sentinel.executor.grbl import GrblConnection, MachineStatus, Position
from sentinel.journal.reader import LoadedCheckpoint
from sentinel.parser.modal_state import ModalState
from sentinel.recovery.manager import RecoveryAction, RecoveryManager


_DEFAULT_WPOS = Position(10.0, 20.0, -3.0)
_DEFAULT_MPOS = Position(60.0, 70.0, -3.0)


def _make_checkpoint(
    wpos: Position | None = _DEFAULT_WPOS,
    mpos: Position | None = _DEFAULT_MPOS,
) -> LoadedCheckpoint:
    return LoadedCheckpoint(
        job_id="test-job",
        line_number=100,
        machine_position=mpos,
        work_position=wpos,
        modal_state=ModalState(motion_mode="G1", feed_rate=500.0),
        buffer_state=["G1 X10 F500"],
        event="checkpoint",
        timestamp="2026-03-29T00:00:00+00:00",
    )


def _make_manager(status: MachineStatus | None) -> RecoveryManager:
    port = MagicMock()
    conn = GrblConnection(port)
    conn.query_status = MagicMock(return_value=status)  # type: ignore[method-assign]
    return RecoveryManager(conn)


class TestAssessWithWPos:
    def test_within_tolerance_resumes(self) -> None:
        status = MachineStatus(state="Idle", work_position=Position(10.0, 20.0, -3.0))
        manager = _make_manager(status)
        plan = manager.assess(_make_checkpoint())
        assert plan.action == RecoveryAction.RESUME_FROM_CHECKPOINT
        assert plan.position_drift_mm == 0.0
        assert not plan.needs_rehome

    def test_beyond_tolerance_restarts(self) -> None:
        status = MachineStatus(state="Idle", work_position=Position(15.0, 20.0, -3.0))
        manager = _make_manager(status)
        plan = manager.assess(_make_checkpoint())
        assert plan.action == RecoveryAction.RESTART
        assert plan.position_drift_mm == 5.0
        assert plan.needs_rehome


class TestAssessWithoutWPos:
    def test_mpos_only_forces_restart(self) -> None:
        status = MachineStatus(state="Idle", machine_position=Position(60.0, 70.0, -3.0))
        manager = _make_manager(status)
        plan = manager.assess(_make_checkpoint())
        assert plan.action == RecoveryAction.RESTART
        assert plan.position_drift_mm == float("inf")
        assert plan.needs_rehome
        assert plan.needs_reprobe

    def test_no_status_forces_restart(self) -> None:
        manager = _make_manager(None)
        plan = manager.assess(_make_checkpoint())
        assert plan.action == RecoveryAction.RESTART
        assert plan.position_drift_mm == float("inf")
        assert plan.needs_rehome


class TestAssessBothPositions:
    def test_uses_wpos_not_mpos_for_drift(self) -> None:
        status = MachineStatus(
            state="Idle",
            machine_position=Position(999.0, 999.0, 999.0),
            work_position=Position(10.0, 20.0, -3.0),
        )
        manager = _make_manager(status)
        plan = manager.assess(_make_checkpoint())
        assert plan.action == RecoveryAction.RESUME_FROM_CHECKPOINT
        assert plan.position_drift_mm == 0.0


class TestAssessNullCheckpointPosition:
    def test_null_checkpoint_wpos_forces_restart(self) -> None:
        status = MachineStatus(
            state="Idle",
            work_position=Position(10.0, 20.0, -3.0),
        )
        manager = _make_manager(status)
        plan = manager.assess(_make_checkpoint(wpos=None))
        assert plan.action == RecoveryAction.RESTART
        assert plan.needs_rehome
        assert plan.position_drift_mm == float("inf")
