from __future__ import annotations

import asyncio
import enum
from collections.abc import Callable


class PowerState(enum.Enum):
    NORMAL = "normal"
    WARNING = "warning"
    CRITICAL = "critical"
    RESTORED = "restored"


class PowerMonitor:
    def __init__(
        self,
        on_state_change: Callable[[PowerState], None],
        critical_threshold_seconds: int = 60,
    ) -> None:
        self._on_state_change = on_state_change
        self._critical_threshold = critical_threshold_seconds
        self._current_state = PowerState.NORMAL
        self._running = False

    @property
    def current_state(self) -> PowerState:
        return self._current_state

    async def poll(self) -> None:
        self._running = True
        while self._running:
            interval = 0.1 if self._current_state != PowerState.NORMAL else 0.5
            new_state = await self._check_power()
            if new_state != self._current_state:
                self._current_state = new_state
                self._on_state_change(new_state)
            await asyncio.sleep(interval)

    def stop(self) -> None:
        self._running = False

    async def _check_power(self) -> PowerState:
        return PowerState.NORMAL
