from __future__ import annotations

import re
from dataclasses import dataclass

WORD_PATTERN = re.compile(r"([A-Za-z])(-?(?:\d+\.?\d*|\.\d+))")
GCODE_LETTER = frozenset("GMSXYZIJKRFN")

MOTION_CODES = frozenset({"G0", "G1", "G2", "G3"})
PLANE_CODES = frozenset({"G17", "G18", "G19"})
UNIT_CODES = frozenset({"G20", "G21"})
WCS_CODES = frozenset({"G54", "G55", "G56", "G57", "G58", "G59"})
DISTANCE_CODES = frozenset({"G90", "G91"})
FEED_RATE_MODE_CODES = frozenset({"G93", "G94"})
DWELL_CODES = frozenset({"G4"})
MISC_G_CODES = frozenset({"G28"})
SUPPORTED_G = (
    MOTION_CODES
    | PLANE_CODES
    | UNIT_CODES
    | WCS_CODES
    | DISTANCE_CODES
    | FEED_RATE_MODE_CODES
    | DWELL_CODES
    | MISC_G_CODES
)

M_PROGRAM_CODES = frozenset({"M0", "M2", "M30"})
M_SPINDLE_CODES = frozenset({"M3", "M4", "M5"})
M_COOLANT_CODES = frozenset({"M7", "M8", "M9"})
SUPPORTED_M = M_PROGRAM_CODES | M_SPINDLE_CODES | M_COOLANT_CODES

AXIS_LETTERS = frozenset("XYZIJKR")
PARAM_LETTERS = frozenset("FSP")

SYSTEM_COMMANDS = frozenset({"$X", "$H", "$$", "$I"})


@dataclass(frozen=True)
class Command:
    code: str
    params: dict[str, float]


@dataclass(frozen=True)
class ParsedLine:
    commands: tuple[Command, ...]
    raw: str
    error_code: int | None = None


def _strip_comments(line: str) -> str:
    result: list[str] = []
    in_paren = False
    for ch in line:
        if ch == "(":
            in_paren = True
        elif ch == ")":
            in_paren = False
        elif ch == ";":
            if not in_paren:
                break
        elif not in_paren:
            result.append(ch)
    return "".join(result)


def _normalize_gcode(code: str) -> str:
    letter = code[0].upper()
    try:
        value = float(code[1:])
    except ValueError:
        return code.upper()
    if value == int(value):
        return f"{letter}{int(value)}"
    return f"{letter}{value}"


def interpret(raw: str) -> ParsedLine:
    stripped = _strip_comments(raw).strip()

    if not stripped:
        return ParsedLine(commands=(), raw=raw)

    if stripped.startswith("$"):
        return _interpret_system(stripped, raw)

    return _interpret_gcode(stripped, raw)


def _interpret_system(stripped: str, raw: str) -> ParsedLine:
    if stripped in SYSTEM_COMMANDS:
        return ParsedLine(
            commands=(Command(code=stripped, params={}),),
            raw=raw,
        )
    return ParsedLine(commands=(), raw=raw, error_code=3)


class _LineBuilder:
    def __init__(self) -> None:
        self.commands: list[Command] = []
        self.pending_params: dict[str, float] = {}
        self.pending_code: str | None = None

    def flush_pending(self) -> None:
        if self.pending_code is not None:
            self.commands.append(Command(code=self.pending_code, params=self.pending_params))
            self.pending_params = {}
            self.pending_code = None

    def start_code(self, code: str) -> None:
        self.flush_pending()
        self.pending_code = code

    def add_param(self, letter: str, value: float) -> None:
        if self.pending_code is not None:
            self.pending_params[letter] = value
        else:
            self.commands.append(Command(code=letter, params={letter: value}))

    def finalize(self, raw: str) -> ParsedLine:
        self.flush_pending()
        if self.pending_params and any(k in AXIS_LETTERS for k in self.pending_params):
            self.commands.append(Command(code="", params=self.pending_params))
        return ParsedLine(commands=tuple(self.commands), raw=raw)


def _process_word(letter: str, value_str: str, value: float, builder: _LineBuilder) -> int | None:
    if letter == "G":
        code = _normalize_gcode(f"G{value_str}")
        if code not in SUPPORTED_G:
            return 20
        builder.start_code(code)
    elif letter == "M":
        code = _normalize_gcode(f"M{value_str}")
        if code not in SUPPORTED_M:
            return 20
        builder.start_code(code)
    elif letter in AXIS_LETTERS:
        builder.pending_params[letter] = value
    elif letter in PARAM_LETTERS:
        builder.add_param(letter, value)
    return None


def _has_bad_number(stripped: str) -> bool:
    i = 0
    while i < len(stripped):
        ch = stripped[i]
        if ch.upper() in GCODE_LETTER:
            j = i + 1
            has_trailing = j < len(stripped) and not stripped[j].isspace() and stripped[j].upper() not in GCODE_LETTER
            if has_trailing and not WORD_PATTERN.match(stripped, i):
                return True
        i += 1
    return False


def _interpret_gcode(stripped: str, raw: str) -> ParsedLine:
    if _has_bad_number(stripped):
        return ParsedLine(commands=(), raw=raw, error_code=2)

    words = WORD_PATTERN.findall(stripped)
    if not words:
        return ParsedLine(commands=(), raw=raw, error_code=1)

    builder = _LineBuilder()

    for letter_raw, value_str in words:
        letter = letter_raw.upper()
        try:
            value = float(value_str)
        except ValueError:
            return ParsedLine(commands=(), raw=raw, error_code=2)

        error = _process_word(letter, value_str, value, builder)
        if error is not None:
            return ParsedLine(commands=(), raw=raw, error_code=error)

    return builder.finalize(raw)
