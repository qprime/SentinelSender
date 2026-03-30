from __future__ import annotations

from pathlib import Path
from unittest.mock import MagicMock

from sentinel.executor.grbl import GrblConnection
from sentinel.executor.sender import Sender
from sentinel.executor.state_machine import StateMachine
from sentinel.parser.gcode import GCodeLine, parse_file, parse_line


def _make_sender(buffer_size: int = 128) -> tuple[Sender, MagicMock]:
    port = MagicMock()
    port.in_waiting = 0
    conn = GrblConnection(port)
    sm = StateMachine()
    sender = Sender(conn, sm, buffer_size=buffer_size)
    return sender, port


def _send_all(sender: Sender) -> list[GCodeLine | None]:
    results: list[GCodeLine | None] = []
    while True:
        result = sender.send_next()
        if result is None:
            break
        results.append(result)
    return results


def _ack(sender: Sender, port: MagicMock) -> str:
    port.readline.return_value = b"ok\n"
    return sender.process_response()


class TestSenderAckMapping:
    def test_no_comments_ack_maps_correctly(self) -> None:
        sender, port = _make_sender()
        lines = [
            parse_line(0, "G21"),
            parse_line(1, "G90"),
            parse_line(2, "G0 X10"),
        ]
        sender.prepare(lines)
        _send_all(sender)

        _ack(sender, port)
        assert sender.progress.lines_acknowledged == 1
        assert sender.progress.acknowledged_buffer[-1] == "G21"

        _ack(sender, port)
        assert sender.progress.lines_acknowledged == 2
        assert sender.progress.acknowledged_buffer[-1] == "G90"

        _ack(sender, port)
        assert sender.progress.lines_acknowledged == 3
        assert sender.progress.acknowledged_buffer[-1] == "G0 X10"
        assert sender.is_complete

    def test_leading_comment_does_not_shift_ack(self) -> None:
        sender, port = _make_sender()
        lines = [
            parse_line(0, "(comment)"),
            parse_line(1, "G21"),
            parse_line(2, "G90"),
        ]
        sender.prepare(lines)
        _send_all(sender)

        _ack(sender, port)
        assert sender.progress.acknowledged_buffer[-1] == "G21"

        _ack(sender, port)
        assert sender.progress.acknowledged_buffer[-1] == "G90"
        assert sender.is_complete

    def test_interleaved_comments_ack_maps_correctly(self) -> None:
        sender, port = _make_sender()
        lines = [
            parse_line(0, "(header comment)"),
            parse_line(1, "G21"),
            parse_line(2, "(setup comment)"),
            parse_line(3, "G90"),
            parse_line(4, ""),
            parse_line(5, "G0 X10"),
        ]
        sender.prepare(lines)
        _send_all(sender)

        _ack(sender, port)
        assert sender.progress.acknowledged_buffer[-1] == "G21"

        _ack(sender, port)
        assert sender.progress.acknowledged_buffer[-1] == "G90"

        _ack(sender, port)
        assert sender.progress.acknowledged_buffer[-1] == "G0 X10"
        assert sender.is_complete

    def test_modal_state_tracks_correct_lines_with_comments(self) -> None:
        sender, port = _make_sender()
        lines = [
            parse_line(0, "(comment)"),
            parse_line(1, "G21"),
            parse_line(2, "(comment)"),
            parse_line(3, "G90"),
            parse_line(4, "G1 X10 F500"),
        ]
        sender.prepare(lines)
        _send_all(sender)

        _ack(sender, port)
        assert sender.progress.current_modal_state.units == "G21"

        _ack(sender, port)
        assert sender.progress.current_modal_state.distance_mode == "G90"

        _ack(sender, port)
        assert sender.progress.current_modal_state.motion_mode == "G1"
        assert sender.progress.current_modal_state.feed_rate == 500.0

    def test_is_complete_with_only_comments(self) -> None:
        sender, _port = _make_sender()
        lines = [
            parse_line(0, "(comment 1)"),
            parse_line(1, "(comment 2)"),
            parse_line(2, ""),
        ]
        sender.prepare(lines)
        _send_all(sender)
        assert sender.is_complete

    def test_is_complete_requires_all_sendable_acked(self) -> None:
        sender, port = _make_sender()
        lines = [
            parse_line(0, "(comment)"),
            parse_line(1, "G21"),
            parse_line(2, "G90"),
        ]
        sender.prepare(lines)
        _send_all(sender)

        assert not sender.is_complete
        _ack(sender, port)
        assert not sender.is_complete
        _ack(sender, port)
        assert sender.is_complete

    def test_acknowledged_buffer_contains_only_sent_lines(self) -> None:
        sender, port = _make_sender()
        lines = [
            parse_line(0, "(header)"),
            parse_line(1, "G21"),
            parse_line(2, "(middle)"),
            parse_line(3, "G90"),
            parse_line(4, "(footer)"),
            parse_line(5, "G0 X0 Y0"),
        ]
        sender.prepare(lines)
        _send_all(sender)

        for _ in range(3):
            _ack(sender, port)

        assert sender.progress.acknowledged_buffer == ["G21", "G90", "G0 X0 Y0"]

    def test_last_acknowledged_file_line_with_comments(self) -> None:
        sender, port = _make_sender()
        lines = [
            parse_line(0, "(header comment)"),
            parse_line(1, "G21"),
            parse_line(2, "(setup comment)"),
            parse_line(3, "G90"),
            parse_line(4, "G0 X10"),
        ]
        sender.prepare(lines)
        _send_all(sender)

        assert sender.last_acknowledged_file_line == 0

        _ack(sender, port)
        assert sender.last_acknowledged_file_line == 1

        _ack(sender, port)
        assert sender.last_acknowledged_file_line == 3

        _ack(sender, port)
        assert sender.last_acknowledged_file_line == 4

    def test_sample_nc_ack_drift(self, sample_gcode: Path) -> None:
        sender, port = _make_sender()
        lines = parse_file(sample_gcode)
        sender.prepare(lines)

        while not sender.is_complete:
            sent = sender.send_next()
            if sent is None or not sent.is_comment:
                _ack(sender, port)

        assert sender.is_complete
        for entry in sender.progress.acknowledged_buffer:
            parsed = parse_line(0, entry)
            assert not parsed.is_comment
