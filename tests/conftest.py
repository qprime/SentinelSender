from __future__ import annotations

from pathlib import Path

import pytest


FIXTURES_DIR = Path(__file__).parent.parent / "fixtures"


@pytest.fixture
def fixtures_dir() -> Path:
    return FIXTURES_DIR


@pytest.fixture
def sample_gcode(fixtures_dir: Path) -> Path:
    return fixtures_dir / "sample.nc"
