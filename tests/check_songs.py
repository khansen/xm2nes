"""Compare generated assembly with pinned nesdev and gbdev checkouts.

Run on disposable copies. NES Makefile rules regenerate files in place,
including Moon Magic's loop edit.
"""

import argparse
import os
from pathlib import Path
import re
import subprocess


def compare(path, expected, actual, tool):
    header, body = expected.split(b"\n", 1)
    name = tool.name
    old_name = "xm2gb" if name in ("xm2gg", "xm2sms") else name
    source, generator = header.rsplit(b" by ", 1)
    if generator.split()[0].decode() != old_name:
        raise ValueError(f"{path}: unexpected original converter {generator!r}")
    version = subprocess.check_output([tool, "--version"]).strip()
    if not version.startswith(name.encode() + b" "):
        raise ValueError(f"{path}: wrong converter {version!r}")
    if actual != source + b" by " + version + b"\n" + body:
        raise ValueError(f"{path}: unexpected change to generated assembly")


def check_nes(repo, tools):
    files = sorted(path.with_suffix(".inc") for path in repo.glob("music/*/song*.xm"))
    files.extend(repo / "games/tear-rescue" / (cue + ".inc") for cue in ("title", "fanfare", "death"))
    env = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ["PATH"])
    for path in files:
        expected = path.read_bytes()
        subprocess.run(["make", "-sB", path.name], cwd=path.parent, env=env, check=True)
        compare(path, expected, path.read_bytes(), tools / "xm2nes")
    print(f"Checked {len(files)} NES songs and cues")


def check_gb(repo, tools):
    def check(path, tool, *args):
        exe = tools / tool
        data = subprocess.check_output([exe, *args], cwd=path.parent)
        compare(path, path.read_bytes(), data, exe)

    files = sorted([*repo.glob("music/*/song.inc"), *repo.glob("music/*/song_data.s")])
    for path in files:
        makefile = (path.parent / "Makefile").read_text()
        variables = dict(re.findall(r"^(SONG_XM|SONG_CHANNELS) := (.*)$", makefile, re.M))
        args = variables.get("SONG_CHANNELS", "").split()
        tool = "xm2gb"
        if path.parent.name.endswith("-sms"):
            tool = "xm2sms"
            args.append("--channels=" + ",".join(map(str, range(13))))
        elif path.parent.name.endswith("-gg"):
            tool = "xm2gg"
        elif path.name == "song_data.s":
            tool = "xm2gba"
        elif "wla-gb" in makefile:
            args.append("--asm=wla-dx")
        check(path, tool, *args, "--instruments-map=instruments.txt",
              variables.get("SONG_XM", "song.xm"))
    count = len(files)
    for game in ("duel", "d-pad-hero"):
        base = repo / "games" / game
        makefile = (base / "Makefile").read_text()
        rules = re.findall(r"^(\S+\.inc): (\S+\.xm) (\S+\.txt)\n\txm2gb", makefile, re.M)
        if not rules:
            raise ValueError(f"{game}: no song rules found")
        for out, xm, mapping in rules:
            check(base / out, "xm2gb", "--instruments-map=" + mapping, xm)
            count += 1
    print(f"Checked {count} gbdev songs and cues")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tools", type=Path)
    parser.add_argument("nesdev", type=Path)
    parser.add_argument("gbdev", type=Path)
    args = parser.parse_args()
    check_gb(args.gbdev, args.tools.resolve())
    check_nes(args.nesdev, args.tools.resolve())
