from __future__ import annotations

import asyncio
from unittest.mock import patch

from sentinel.power.monitor import PowerMonitor, PowerState
from sentinel.power.nut import NutPowerMonitor


class TestPowerMonitorBase:
    async def test_default_check_returns_normal(self) -> None:
        monitor = PowerMonitor(
            on_state_change=lambda _: None,
        )
        state = await monitor._check_power()
        assert state == PowerState.NORMAL

    async def test_poll_calls_callback_on_state_change(self) -> None:
        transitions: list[PowerState] = []

        class FlickerMonitor(PowerMonitor):
            def __init__(self) -> None:
                super().__init__(on_state_change=transitions.append)
                self._call_count = 0

            async def _check_power(self) -> PowerState:
                self._call_count += 1
                if self._call_count == 2:
                    return PowerState.WARNING
                if self._call_count == 3:
                    self.stop()
                    return PowerState.CRITICAL
                return PowerState.NORMAL

        monitor = FlickerMonitor()
        await monitor.poll()
        assert transitions == [PowerState.WARNING, PowerState.CRITICAL]

    async def test_adaptive_polling_interval(self) -> None:
        intervals: list[float] = []
        original_sleep = asyncio.sleep

        async def tracking_sleep(seconds: float) -> None:
            intervals.append(seconds)
            await original_sleep(0)

        class WarningMonitor(PowerMonitor):
            def __init__(self) -> None:
                super().__init__(on_state_change=lambda _: None)
                self._call_count = 0

            async def _check_power(self) -> PowerState:
                self._call_count += 1
                if self._call_count >= 4:
                    self.stop()
                if self._call_count >= 2:
                    return PowerState.WARNING
                return PowerState.NORMAL

        monitor = WarningMonitor()
        with patch("sentinel.power.monitor.asyncio.sleep", tracking_sleep):
            await monitor.poll()

        assert intervals[0] == 0.5
        assert intervals[1] == 0.5
        assert intervals[2] == 0.1


class TestNutPowerMonitor:
    async def test_communication_failure_returns_normal(self) -> None:
        monitor = NutPowerMonitor(
            ups_name="testups",
            on_state_change=lambda _: None,
        )
        monitor._current_state = PowerState.CRITICAL

        with patch.dict("sys.modules", {"nut2": _make_failing_nut_module()}):
            state = await monitor._check_power()

        assert state == PowerState.NORMAL

    async def test_import_failure_returns_normal(self) -> None:
        monitor = NutPowerMonitor(
            ups_name="testups",
            on_state_change=lambda _: None,
        )
        state = await monitor._check_power()
        assert state == PowerState.NORMAL

    async def test_on_battery_below_threshold_returns_critical(self) -> None:
        monitor = NutPowerMonitor(
            ups_name="testups",
            on_state_change=lambda _: None,
            critical_threshold_seconds=60,
        )
        nut_module = _make_nut_module(status="OB", runtime="30")
        with patch.dict("sys.modules", {"nut2": nut_module}):
            state = await monitor._check_power()
        assert state == PowerState.CRITICAL

    async def test_on_battery_above_threshold_returns_warning(self) -> None:
        monitor = NutPowerMonitor(
            ups_name="testups",
            on_state_change=lambda _: None,
            critical_threshold_seconds=60,
        )
        nut_module = _make_nut_module(status="OB", runtime="120")
        with patch.dict("sys.modules", {"nut2": nut_module}):
            state = await monitor._check_power()
        assert state == PowerState.WARNING

    async def test_on_mains_returns_normal(self) -> None:
        monitor = NutPowerMonitor(
            ups_name="testups",
            on_state_change=lambda _: None,
        )
        nut_module = _make_nut_module(status="OL", runtime="600")
        with patch.dict("sys.modules", {"nut2": nut_module}):
            state = await monitor._check_power()
        assert state == PowerState.NORMAL

    async def test_restored_after_battery(self) -> None:
        monitor = NutPowerMonitor(
            ups_name="testups",
            on_state_change=lambda _: None,
        )
        monitor._current_state = PowerState.WARNING
        nut_module = _make_nut_module(status="OL", runtime="600")
        with patch.dict("sys.modules", {"nut2": nut_module}):
            state = await monitor._check_power()
        assert state == PowerState.RESTORED


def _make_failing_nut_module() -> object:
    import types

    module = types.ModuleType("nut2")

    class PyNUTClient:
        def list_vars(self, ups_name: str) -> dict[str, str]:
            raise ConnectionError("UPS unreachable")

    module.PyNUTClient = PyNUTClient  # type: ignore[attr-defined]
    return module


def _make_nut_module(status: str, runtime: str) -> object:
    import types

    module = types.ModuleType("nut2")

    class PyNUTClient:
        def list_vars(self, ups_name: str) -> dict[str, str]:
            return {"ups.status": status, "battery.runtime": runtime}

    module.PyNUTClient = PyNUTClient  # type: ignore[attr-defined]
    return module
