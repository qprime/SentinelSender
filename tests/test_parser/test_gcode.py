from sentinel.parser.gcode import parse_line, update_modal_state
from sentinel.parser.modal_state import ModalState


class TestParseLine:
    def test_simple_move(self) -> None:
        line = parse_line(0, "G1 X10 Y20 F500")
        assert not line.is_comment
        assert line.is_motion
        assert ("G1", 1.0) in line.words
        assert ("X", 10.0) in line.words
        assert ("Y", 20.0) in line.words
        assert ("F", 500.0) in line.words

    def test_comment_semicolon(self) -> None:
        line = parse_line(0, "; this is a comment")
        assert line.is_comment

    def test_comment_parens(self) -> None:
        line = parse_line(0, "(tool change)")
        assert line.is_comment

    def test_inline_comment(self) -> None:
        line = parse_line(0, "G0 X0 ; rapid home")
        assert not line.is_comment
        assert ("G0", 0.0) in line.words
        assert ("X", 0.0) in line.words

    def test_empty_line(self) -> None:
        line = parse_line(5, "")
        assert line.is_comment
        assert line.line_number == 5

    def test_negative_coordinate(self) -> None:
        line = parse_line(0, "G1 Z-3.175")
        assert ("Z", -3.175) in line.words

    def test_arc_move(self) -> None:
        line = parse_line(0, "G2 X10 Y10 I5 J0")
        assert line.is_motion

    def test_leading_dot_decimal(self) -> None:
        line = parse_line(0, "G0 X.5 Y1.0")
        assert ("X", 0.5) in line.words
        assert ("Y", 1.0) in line.words


class TestModalStateUpdate:
    def test_feed_rate_update(self) -> None:
        state = ModalState()
        line = parse_line(0, "G1 X10 F2500")
        updated = update_modal_state(state, line)
        assert updated.motion_mode == "G1"
        assert updated.feed_rate == 2500.0

    def test_unit_change(self) -> None:
        state = ModalState()
        line = parse_line(0, "G20")
        updated = update_modal_state(state, line)
        assert updated.units == "G20"

    def test_distance_mode(self) -> None:
        state = ModalState()
        line = parse_line(0, "G91")
        updated = update_modal_state(state, line)
        assert updated.distance_mode == "G91"

    def test_spindle_on(self) -> None:
        state = ModalState()
        line = parse_line(0, "M3 S18000")
        updated = update_modal_state(state, line)
        assert updated.spindle_state == "M3"
        assert updated.spindle_speed == 18000.0
