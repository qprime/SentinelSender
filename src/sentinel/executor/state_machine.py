from __future__ import annotations

import enum


class ExecutorState(enum.Enum):
    IDLE = "idle"
    RUNNING = "running"
    PAUSED = "paused"
    STOPPING = "stopping"
    STOPPED = "stopped"
    RECOVERING = "recovering"


VALID_TRANSITIONS: dict[ExecutorState, frozenset[ExecutorState]] = {
    ExecutorState.IDLE: frozenset({ExecutorState.RUNNING}),
    ExecutorState.RUNNING: frozenset({ExecutorState.PAUSED, ExecutorState.STOPPING, ExecutorState.STOPPED}),
    ExecutorState.PAUSED: frozenset({ExecutorState.RUNNING, ExecutorState.STOPPING}),
    ExecutorState.STOPPING: frozenset({ExecutorState.STOPPED}),
    ExecutorState.STOPPED: frozenset({ExecutorState.RECOVERING, ExecutorState.IDLE}),
    ExecutorState.RECOVERING: frozenset({ExecutorState.RUNNING, ExecutorState.STOPPED}),
}


class InvalidTransitionError(Exception):
    pass


class StateMachine:
    def __init__(self) -> None:
        self._state = ExecutorState.IDLE

    @property
    def state(self) -> ExecutorState:
        return self._state

    def transition(self, target: ExecutorState) -> None:
        if target not in VALID_TRANSITIONS.get(self._state, frozenset()):
            raise InvalidTransitionError(f"Cannot transition from {self._state.value} to {target.value}")
        self._state = target

    @property
    def is_running(self) -> bool:
        return self._state == ExecutorState.RUNNING

    @property
    def is_paused(self) -> bool:
        return self._state == ExecutorState.PAUSED

    @property
    def can_send(self) -> bool:
        return self._state == ExecutorState.RUNNING
