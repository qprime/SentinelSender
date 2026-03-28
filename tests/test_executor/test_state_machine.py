import pytest
from sentinel.executor.state_machine import ExecutorState, InvalidTransitionError, StateMachine


class TestStateMachine:
    def test_initial_state(self):
        sm = StateMachine()
        assert sm.state == ExecutorState.IDLE

    def test_idle_to_running(self):
        sm = StateMachine()
        sm.transition(ExecutorState.RUNNING)
        assert sm.state == ExecutorState.RUNNING
        assert sm.is_running

    def test_running_to_paused(self):
        sm = StateMachine()
        sm.transition(ExecutorState.RUNNING)
        sm.transition(ExecutorState.PAUSED)
        assert sm.is_paused

    def test_paused_to_running(self):
        sm = StateMachine()
        sm.transition(ExecutorState.RUNNING)
        sm.transition(ExecutorState.PAUSED)
        sm.transition(ExecutorState.RUNNING)
        assert sm.is_running

    def test_invalid_transition(self):
        sm = StateMachine()
        with pytest.raises(InvalidTransitionError):
            sm.transition(ExecutorState.PAUSED)

    def test_stopped_to_recovering(self):
        sm = StateMachine()
        sm.transition(ExecutorState.RUNNING)
        sm.transition(ExecutorState.STOPPING)
        sm.transition(ExecutorState.STOPPED)
        sm.transition(ExecutorState.RECOVERING)
        assert sm.state == ExecutorState.RECOVERING

    def test_recovering_to_running(self):
        sm = StateMachine()
        sm.transition(ExecutorState.RUNNING)
        sm.transition(ExecutorState.STOPPING)
        sm.transition(ExecutorState.STOPPED)
        sm.transition(ExecutorState.RECOVERING)
        sm.transition(ExecutorState.RUNNING)
        assert sm.is_running

    def test_can_send_only_when_running(self):
        sm = StateMachine()
        assert not sm.can_send
        sm.transition(ExecutorState.RUNNING)
        assert sm.can_send
        sm.transition(ExecutorState.PAUSED)
        assert not sm.can_send
