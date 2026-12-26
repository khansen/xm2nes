"""Check selective builds and staged installs without using existing binaries."""

import gzip
import os
import shutil
import subprocess
import tempfile
from pathlib import Path


def check(build):
    root = Path(__file__).resolve().parents[1]
    for pattern in ("Makefile", "*.c", "*.h", "*.1"):
        for path in root.glob(pattern):
            shutil.copyfile(path, build / path.name)

    stage = build / "stage"
    tools = {page.stem for page in build.glob("xm2*.1")}

    def make(*args):
        subprocess.run(["make", f"DESTDIR={stage}", "prefix=/usr", *args], cwd=build, check=True)

    def check_build(expected):
        built = {name for name in tools if (build / name).exists()}
        if built != expected:
            raise AssertionError(f"built {built}, expected {expected}")

    def check_install(expected):
        files = {path.relative_to(stage) for path in stage.rglob("*") if path.is_file()}
        wanted = set()
        for name in expected:
            binary = Path("usr/bin") / name
            manual = Path("usr/share/man/man1") / f"{name}.1.gz"
            wanted.update((binary, manual))
            exe = stage / binary
            if not os.access(exe, os.X_OK) or exe.read_bytes() != (build / name).read_bytes():
                raise AssertionError(f"wrong binary for {name}")
            if gzip.decompress((stage / manual).read_bytes()) != (build / f"{name}.1").read_bytes():
                raise AssertionError(f"wrong manual for {name}")
        if files != wanted:
            raise AssertionError(f"unexpected or missing files: {files ^ wanted}")

    # Removing xm2gb must leave xm2gba and its manual intact.
    make("install", "TOOLS=xm2gba")
    check_build({"xm2gba"})
    check_install({"xm2gba"})

    make("install", "TOOLS=xm2nes xm2gb")
    check_build({"xm2gba", "xm2nes", "xm2gb"})
    check_install({"xm2gba", "xm2nes", "xm2gb"})

    make("uninstall", "TOOLS=xm2nes xm2gb")
    check_install({"xm2gba"})
    make("uninstall", "TOOLS=xm2gba")
    check_install(set())


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        check(Path(tmp))
