from __future__ import annotations

import re
from dataclasses import dataclass
from pathlib import Path

from sentinel.parser.modal_state import ModalState

WORD_PATTERN = re.compile(r"([A-Za-z])(-?(?:\d+\.?\d*|\.\d+))")


@dataclass(frozen=True)
class GCodeLine:
    line_number: int
    raw: str
    words: tuple[tuple[str, float], ...]
    is_comment: bool = False

    @property
    def is_motion(self) -> bool:
        return any(w[0].upper() in ("G0", "G1", "G2", "G3") for w in self.words) or any(
            w[0].upper() in ("X", "Y", "Z") for w in self.words
        )


def parse_line(line_number: int, raw: str) -> GCodeLine:
    stripped = raw.strip()
    comment_start = stripped.find(";")
    if comment_start >= 0:
        stripped = stripped[:comment_start].strip()

    if stripped.startswith("(") or not stripped:
        return GCodeLine(
            line_number=line_number,
            raw=raw.strip(),
            words=(),
            is_comment=True,
        )

    words: list[tuple[str, float]] = []
    for match in WORD_PATTERN.finditer(stripped):
        letter = match.group(1).upper()
        number = float(match.group(2))
        code = f"{letter}{int(number)}" if number == int(number) and letter in "GM" else letter
        if letter in "GM":
            words.append((code, number))
        else:
            words.append((letter, number))

    return GCodeLine(
        line_number=line_number,
        raw=raw.strip(),
        words=tuple(words),
    )


def parse_file(path: Path, start_line: int = 0) -> list[GCodeLine]:
    with open(path) as f:
        lines = f.readlines()
    return [parse_line(i, line) for i, line in enumerate(lines) if i >= start_line]


def update_modal_state(state: ModalState, line: GCodeLine) -> ModalState:
    for word, value in line.words:
        state = state.apply_word(word, value)
    return state
