import pathlib


def _source_files(pkg_dir: str):
    return pathlib.Path(pkg_dir).rglob("*.py")


def test_grblsim_does_not_import_sentinel():
    for path in _source_files("src/grblsim"):
        text = path.read_text()
        assert "import sentinel" not in text and "from sentinel" not in text, (
            f"{path} imports sentinel"
        )


def test_sentinel_does_not_import_grblsim():
    for path in _source_files("src/sentinel"):
        text = path.read_text()
        assert "import grblsim" not in text and "from grblsim" not in text, (
            f"{path} imports grblsim"
        )
