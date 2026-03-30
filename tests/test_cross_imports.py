import pathlib
import re
from collections.abc import Generator


def _source_files(pkg_dir: str) -> Generator[pathlib.Path]:
    return pathlib.Path(pkg_dir).rglob("*.py")


def _imports_from(text: str, package: str) -> list[str]:
    pattern = re.compile(rf"(?:^from ({package}\.\w+)|^import ({package}\.\w+))", re.MULTILINE)
    return [m.group(1) or m.group(2) for m in pattern.finditer(text)]


def test_grblsim_does_not_import_sentinel() -> None:
    for path in _source_files("src/grblsim"):
        text = path.read_text()
        assert "import sentinel" not in text and "from sentinel" not in text, f"{path} imports sentinel"


def test_sentinel_does_not_import_grblsim() -> None:
    for path in _source_files("src/sentinel"):
        text = path.read_text()
        assert "import grblsim" not in text and "from grblsim" not in text, f"{path} imports grblsim"


def test_display_module_no_sentinel_imports() -> None:
    text = pathlib.Path("src/sentinel/display.py").read_text()
    sentinel_imports = _imports_from(text, "sentinel")
    assert sentinel_imports == [], f"display.py imports sentinel subpackages: {sentinel_imports}"


def test_tui_module_only_imports_display() -> None:
    text = pathlib.Path("src/sentinel/tui.py").read_text()
    sentinel_imports = _imports_from(text, "sentinel")
    for imp in sentinel_imports:
        assert imp == "sentinel.display", f"tui.py imports {imp} (only sentinel.display allowed)"
