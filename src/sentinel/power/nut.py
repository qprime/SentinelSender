from __future__ import annotations

import asyncio
from collections.abc import Callable

from sentinel.power.monitor import PowerMonitor, PowerState


class NutPowerMonitor(PowerMonitor):
    def __init__(
        self,
        ups_name: str,
        on_state_change: Callable[[PowerState], None] | None = None,
        critical_threshold_seconds: int = 60,
    ) -> None:
        super().__init__(
            on_state_change=on_state_change or (lambda _: None),
            critical_threshold_seconds=critical_threshold_seconds,
        )
        self._ups_name = ups_name

    async def _check_power(self) -> PowerState:
        try:
            ups_vars = await asyncio.to_thread(self._query_nut)

            status = ups_vars.get("ups.status", "OL")
            if "OL" in status:
                if self._current_state in (PowerState.WARNING, PowerState.CRITICAL):
                    return PowerState.RESTORED
                return PowerState.NORMAL

            runtime_str = ups_vars.get("battery.runtime", "0")
            runtime = int(runtime_str)
            if runtime < self._critical_threshold:
                return PowerState.CRITICAL
            return PowerState.WARNING

        except ImportError:
            return PowerState.NORMAL
        except Exception:
            return PowerState.NORMAL

    def _query_nut(self) -> dict[str, str]:
        from nut2 import PyNUTClient

        client = PyNUTClient()
        result: dict[str, str] = client.list_vars(self._ups_name)
        return result
