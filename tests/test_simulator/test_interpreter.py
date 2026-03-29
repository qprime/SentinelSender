from __future__ import annotations

from grblsim.interpreter import Command, interpret


class TestMotionCommands:
    def test_g0_with_axis_words(self) -> None:
        result = interpret("G0 X10 Y20 Z-5")
        assert result.error_code is None
        assert len(result.commands) == 1
        assert result.commands[0].code == "G0"
        assert result.commands[0].params == {"X": 10.0, "Y": 20.0, "Z": -5.0}

    def test_g1_with_feed(self) -> None:
        result = interpret("G1 X50 F2500")
        assert result.error_code is None
        assert result.commands[0].code == "G1"
        assert result.commands[0].params == {"X": 50.0, "F": 2500.0}

    def test_g2_with_ijk(self) -> None:
        result = interpret("G2 X60 Y50 I5 J0")
        assert result.error_code is None
        assert result.commands[0].code == "G2"
        assert result.commands[0].params == {"X": 60.0, "Y": 50.0, "I": 5.0, "J": 0.0}

    def test_leading_dot_decimal(self) -> None:
        result = interpret("G0 X.5 Y1.0")
        assert result.error_code is None
        assert result.commands[0].params == {"X": 0.5, "Y": 1.0}

    def test_g3_with_r(self) -> None:
        result = interpret("G3 X10 Y10 R5")
        assert result.error_code is None
        assert result.commands[0].code == "G3"
        assert result.commands[0].params == {"X": 10.0, "Y": 10.0, "R": 5.0}


class TestMultiCodeLine:
    def test_multiple_g_codes(self) -> None:
        result = interpret("G21 G90 G0 X10")
        assert result.error_code is None
        assert len(result.commands) == 3
        assert result.commands[0] == Command(code="G21", params={})
        assert result.commands[1] == Command(code="G90", params={})
        assert result.commands[2] == Command(code="G0", params={"X": 10.0})


class TestComments:
    def test_semicolon_comment_stripped(self) -> None:
        result = interpret("G0 X10 ; rapid move")
        assert result.error_code is None
        assert result.commands[0].params == {"X": 10.0}

    def test_paren_comment_stripped(self) -> None:
        result = interpret("G0 (rapid) X10")
        assert result.error_code is None
        assert result.commands[0].params == {"X": 10.0}

    def test_empty_line_no_commands(self) -> None:
        result = interpret("")
        assert result.error_code is None
        assert result.commands == ()

    def test_comment_only_line_no_commands(self) -> None:
        result = interpret("; this is a comment")
        assert result.error_code is None
        assert result.commands == ()

    def test_paren_only_comment(self) -> None:
        result = interpret("(a comment)")
        assert result.error_code is None
        assert result.commands == ()


class TestErrors:
    def test_unknown_g_code(self) -> None:
        result = interpret("G99 X10")
        assert result.error_code == 20

    def test_bad_number_format(self) -> None:
        result = interpret("G0 Xabc")
        assert result.error_code == 2

    def test_expected_command_letter(self) -> None:
        result = interpret("!!!")
        assert result.error_code == 1


class TestSystemCommands:
    def test_dollar_x(self) -> None:
        result = interpret("$X")
        assert result.error_code is None
        assert result.commands[0].code == "$X"

    def test_dollar_h(self) -> None:
        result = interpret("$H")
        assert result.error_code is None
        assert result.commands[0].code == "$H"

    def test_dollar_dollar(self) -> None:
        result = interpret("$$")
        assert result.error_code is None
        assert result.commands[0].code == "$$"

    def test_dollar_i(self) -> None:
        result = interpret("$I")
        assert result.error_code is None
        assert result.commands[0].code == "$I"

    def test_unknown_dollar_command(self) -> None:
        result = interpret("$Z")
        assert result.error_code == 3


class TestStandaloneParams:
    def test_standalone_f(self) -> None:
        result = interpret("F2500")
        assert result.error_code is None
        assert result.commands[0] == Command(code="F", params={"F": 2500.0})

    def test_standalone_s(self) -> None:
        result = interpret("S18000")
        assert result.error_code is None
        assert result.commands[0] == Command(code="S", params={"S": 18000.0})


class TestImplicitMotionMode:
    def test_bare_axis_words_produce_empty_code_command(self) -> None:
        result = interpret("X50 Y50")
        assert result.error_code is None
        assert len(result.commands) == 1
        assert result.commands[0].code == ""
        assert result.commands[0].params == {"X": 50.0, "Y": 50.0}

    def test_bare_axis_with_feed(self) -> None:
        result = interpret("X10 F500")
        assert result.error_code is None
        assert len(result.commands) == 2
        assert result.commands[0].code == "F"
        assert result.commands[1].code == ""
        assert result.commands[1].params == {"X": 10.0}
