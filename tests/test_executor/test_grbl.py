from __future__ import annotations

from unittest.mock import MagicMock

from sentinel.executor.grbl import GrblConnection, Position


def _make_conn() -> GrblConnection:
    port = MagicMock()
    return GrblConnection(port)


class TestParseStatus:
    def test_both_mpos_and_wpos(self) -> None:
        conn = _make_conn()
        response = "<Idle|MPos:1.000,2.000,-3.000|WPos:0.500,1.500,-3.000|Bf:15,128>"
        status = conn._parse_status(response)
        assert status is not None
        assert status.state == "Idle"
        assert status.machine_position == Position(1.0, 2.0, -3.0)
        assert status.work_position == Position(0.5, 1.5, -3.0)

    def test_mpos_only(self) -> None:
        conn = _make_conn()
        response = "<Idle|MPos:10.000,20.000,-5.000|Bf:15,128|Ln:0>"
        status = conn._parse_status(response)
        assert status is not None
        assert status.state == "Idle"
        assert status.machine_position == Position(10.0, 20.0, -5.0)
        assert status.work_position is None

    def test_wpos_only(self) -> None:
        conn = _make_conn()
        response = "<Run|WPos:5.000,10.000,-2.000|Bf:15,128|Ln:42>"
        status = conn._parse_status(response)
        assert status is not None
        assert status.state == "Run"
        assert status.machine_position is None
        assert status.work_position == Position(5.0, 10.0, -2.0)

    def test_no_position_fields(self) -> None:
        conn = _make_conn()
        response = "<Idle|Bf:15,128>"
        status = conn._parse_status(response)
        assert status is None

    def test_malformed_response(self) -> None:
        conn = _make_conn()
        status = conn._parse_status("not a status")
        assert status is None

    def test_empty_response(self) -> None:
        conn = _make_conn()
        status = conn._parse_status("")
        assert status is None

    def test_hold_state(self) -> None:
        conn = _make_conn()
        response = "<Hold|MPos:0.000,0.000,0.000|Bf:15,128>"
        status = conn._parse_status(response)
        assert status is not None
        assert status.state == "Hold"

    def test_negative_positions(self) -> None:
        conn = _make_conn()
        response = "<Idle|MPos:-100.500,-200.750,-50.250|WPos:-50.500,-100.750,-50.250>"
        status = conn._parse_status(response)
        assert status is not None
        assert status.machine_position == Position(-100.5, -200.75, -50.25)
        assert status.work_position == Position(-50.5, -100.75, -50.25)

    def test_alarm_state(self) -> None:
        conn = _make_conn()
        response = "<Alarm|MPos:0.000,0.000,0.000|Bf:15,128>"
        status = conn._parse_status(response)
        assert status is not None
        assert status.state == "Alarm"

    def test_hold_substate_zero(self) -> None:
        conn = _make_conn()
        response = "<Hold:0|MPos:0.000,0.000,0.000|Bf:15,128>"
        status = conn._parse_status(response)
        assert status is not None
        assert status.state == "Hold:0"

    def test_hold_substate_one(self) -> None:
        conn = _make_conn()
        response = "<Hold:1|MPos:0.000,0.000,0.000|Bf:15,128>"
        status = conn._parse_status(response)
        assert status is not None
        assert status.state == "Hold:1"

    def test_door_substate(self) -> None:
        conn = _make_conn()
        response = "<Door:0|MPos:0.000,0.000,0.000|Bf:15,128>"
        status = conn._parse_status(response)
        assert status is not None
        assert status.state == "Door:0"

    def test_state_without_substate_still_works(self) -> None:
        conn = _make_conn()
        response = "<Run|MPos:0.000,0.000,0.000|Bf:15,128>"
        status = conn._parse_status(response)
        assert status is not None
        assert status.state == "Run"


class TestWcoComputation:
    def test_parse_status_with_wco(self) -> None:
        conn = _make_conn()
        response = "<Idle|MPos:10.000,20.000,-5.000|WCO:0.500,0.500,0.000>"
        status = conn._parse_status(response)
        assert status is not None
        assert conn._last_wco == Position(0.5, 0.5, 0.0)

    def test_wpos_from_mpos_minus_wco(self) -> None:
        conn = _make_conn()
        conn._parse_status("<Idle|MPos:10.000,20.000,-5.000|WCO:0.500,0.500,0.000>")
        status = conn._parse_status("<Run|MPos:15.000,25.000,-3.000|Bf:15,128>")
        assert status is not None
        assert status.work_position == Position(14.5, 24.5, -3.0)

    def test_wpos_direct_when_reported(self) -> None:
        conn = _make_conn()
        conn._parse_status("<Idle|MPos:10.000,20.000,-5.000|WCO:0.500,0.500,0.000>")
        status = conn._parse_status("<Run|WPos:5.000,10.000,-2.000|Bf:15,128>")
        assert status is not None
        assert status.work_position == Position(5.0, 10.0, -2.0)

    def test_wco_cache_persists(self) -> None:
        conn = _make_conn()
        conn._parse_status("<Idle|MPos:0.000,0.000,0.000|WCO:1.000,2.000,3.000>")
        status1 = conn._parse_status("<Run|MPos:10.000,10.000,10.000|Bf:15,128>")
        assert status1 is not None
        assert status1.work_position == Position(9.0, 8.0, 7.0)
        status2 = conn._parse_status("<Run|MPos:20.000,20.000,20.000|Bf:15,128>")
        assert status2 is not None
        assert status2.work_position == Position(19.0, 18.0, 17.0)

    def test_no_wco_no_wpos_computed(self) -> None:
        conn = _make_conn()
        status = conn._parse_status("<Run|MPos:10.000,10.000,10.000|Bf:15,128>")
        assert status is not None
        assert status.work_position is None


def test_connect_reads_controller_banner() -> None:
    port = MagicMock()
    port.readline.return_value = b"Grbl 1.1f ['$' for help]\r\n"
    connection = GrblConnection(port)

    assert connection.connect() == "Grbl 1.1f ['$' for help]"
    port.write.assert_called_once_with(b"\r\n\r\n")


def test_acknowledgment_releases_pending_bytes() -> None:
    port = MagicMock()
    port.readline.return_value = b"ok\r\n"
    connection = GrblConnection(port)

    connection.send_line("G90")
    assert connection.pending_count == 1
    assert connection.buffer_available == 124
    assert connection.read_response() == "ok"
    assert connection.pending_count == 0
    assert connection.buffer_available == 128
    port.write.assert_called_once_with(b"G90\n")


def test_feed_hold_and_resume_write_realtime_bytes() -> None:
    port = MagicMock()
    connection = GrblConnection(port)

    connection.feed_hold()
    connection.resume()

    assert [call.args[0] for call in port.write.call_args_list] == [b"!", b"~"]
