"""Player selection, assembly layouts and shared command-line behavior."""

import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_xm2nes import build_minimal_xm

TOOLS = Path(os.environ.get("XM_BINDIR", Path(__file__).resolve().parents[1]))
ASSEMBLERS = {"xm2nes": "xorcyst", "xm2gb": "rgbds", "xm2gg": "wla-dx",
              "xm2sms": "wla-dx", "xm2gba": "gnu"}
NOTE = (44, 1, 0, 0, 0)


class SuiteTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.source = self.root / "theme.xm"
        self.source.write_bytes(build_minimal_xm([(1, {(0, 0): NOTE})]))

    def convert(self, tool, *args, success=True):
        result = subprocess.run([TOOLS / tool, *args, self.source.name], cwd=self.root,
                                text=True, capture_output=True)
        if success:
            self.assertEqual(result.returncode, 0, result.stderr)
        else:
            self.assertGreater(result.returncode, 0, result.stderr)
            self.assertTrue(result.stderr)
            self.assertFalse(result.stdout)
        return result.stdout

    def test_identity(self):
        for name, syntax in ASSEMBLERS.items():
            with self.subTest(tool=name):
                version = self.convert(name, "--version").strip()
                self.assertTrue(version.startswith(name + " "))
                if "XM_VERSION" in os.environ:
                    self.assertEqual(version, f"{name} {os.environ['XM_VERSION']}")
                asm = self.convert(name)
                self.assertEqual(asm.splitlines()[0],
                                 ("@" if name == "xm2gba" else ";") +
                                 f" Generated from theme.xm by {version}")
                self.assertEqual(asm, self.convert(name, "--asm=" + syntax, "--verbose"))
                for other in set(ASSEMBLERS.values()) - {syntax}:
                    if name == "xm2gb" and other == "wla-dx":
                        continue
                    self.convert(name, "--asm=" + other, success=False)
                alias = self.root / ("renamed-" + name)
                alias.symlink_to(TOOLS / name)
                self.assertEqual(self.convert(alias), asm)

    def test_manuals(self):
        root = Path(__file__).resolve().parents[1]
        html = (root / "doc/index.html").read_text()
        for name in ASSEMBLERS:
            with self.subTest(tool=name):
                page = (root / f"{name}.1").read_text().replace(r"\-", "-")
                self.assertIn(f'.TH "{name.upper()}" "1"', page)
                self.assertIn(f'.SH "NAME"\n{name} - ', page)
                for option in re.findall(r"--[a-z-]+", self.convert(name, "--help")):
                    self.assertIn(option, page)
                    self.assertIn(option, html)

    def test_dialects(self):
        rgbds = self.convert("xm2gb")
        wla = self.convert("xm2gb", "--asm=wla-dx")
        self.assertEqual(rgbds.replace("\ndb ", "\n.db ").replace("\ndw ", "\n.dw "), wla)
        self.assertEqual(wla.splitlines()[1:], self.convert("xm2gg").splitlines()[1:])
        self.assertIn("theme_song:\ndb 0,7\ndb $FF\ndb $FF\ndb $FF\n"
                      "dw theme_instrument_table\ndw theme_pattern_table\n", rgbds)
        self.assertIn("theme_song:\n.db 0,6\n" + ".db $FF\n" * 4,
                      self.convert("xm2nes"))
        gba = self.convert("xm2gba")
        self.assertIn(".section .rodata\n.global theme_song\n.extern theme_instrument_table\n", gba)
        self.assertIn(".align 4\ntheme_pattern_table:\n.word theme_chn0_ptn0\n"
                      "theme_song:\n.word theme_instrument_table\n.word theme_pattern_table\n"
                      ".byte 0,7\n" + ".byte 0xFF\n" * 3 + ".byte 0x00\n.byte 0xFE,0\n", gba)

    def test_short_inputs_disable_missing_tracks(self):
        for tool, slots in (("xm2nes", 5), ("xm2gb", 4), ("xm2gg", 4), ("xm2gba", 4)):
            with self.subTest(tool=tool):
                song = [(1, {(0, 0): NOTE})]
                self.source.write_bytes(build_minimal_xm(song, n_channels=slots))
                padded = self.convert(tool)
                self.source.write_bytes(build_minimal_xm(song, n_channels=2))
                self.assertEqual(self.convert(tool), padded)

    def test_sms_slots(self):
        asm = self.convert("xm2sms")
        self.assertIn(".db 13 ; channel count", asm)
        self.assertEqual(asm.count(".dw 0, 0, 0, 0"), 12)
        cells = {(0, ch): NOTE for ch in range(14)}
        self.source.write_bytes(build_minimal_xm([(1, cells)], n_channels=14))
        self.convert("xm2sms", success=False)
        asm = self.convert("xm2sms", "--channels=10,11,12")
        header = asm.split("theme_song:\n")[1].splitlines()
        self.assertEqual(header[0].rstrip(), ".db 14 ; channel count")
        self.assertEqual(len(header), 16)
        for ch in range(14):
            if ch in (10, 11, 12):
                self.assertIn(f"theme_chn{ch}_order:\n.db $00\n.db $FE,0", asm)
                self.assertEqual(header[ch + 2], f".dw theme_chn{ch}_order, "
                                 f"theme_chn{ch}_pattern_table, theme_chn{ch}_instrument_table, 0")
            else:
                self.assertEqual(header[ch + 2], ".dw 0, 0, 0, 0")
                self.assertNotIn(f"theme_chn{ch}_", asm)

    def test_large_independent_orders(self):
        # Thirteen local tables with 32 patterns each exceed both shared limits.
        patterns = [(1, {(0, ch): (i, 1, 0, 0, 0) for ch in range(13)}) for i in range(1, 33)]
        self.source.write_bytes(build_minimal_xm(patterns, n_channels=13))
        asm = self.convert("xm2sms")
        self.assertEqual(asm.count(".db $FE,0\n"), 13)
        for ch in range(13):
            self.assertIn(f"theme_chn{ch}_order:\n.db $00,$01,$02", asm)
            self.assertIn(f".dw theme_chn{ch}_ptn31\n", asm)
        self.source.write_bytes(build_minimal_xm(patterns, list(range(32)) * 2, n_channels=13))
        self.convert("xm2gb", success=False)  # Four tracks of 66 bytes.

    def test_maps(self):
        self.source.write_bytes(build_minimal_xm([(1, {(0, 0): (44, 2, 0, 0, 0)})]))
        mapping = self.root / "map"
        mapping.write_bytes(b"\r\n  # comment\r\nsource:1 target:3\r\n")
        self.convert("xm2nes", "--instruments-map=map", success=False)
        for name in set(ASSEMBLERS) - {"xm2nes"}:
            self.assertEqual(self.convert(name), self.convert(name, "--instruments-map=map"))
        mapping.write_bytes(b"source:128 target:31\r\nsource: 0x02 target:0 transpose:-2\r\n")
        self.assertIn(".db $01,$01,$B0,$2A", self.convert("xm2nes", "--instruments-map=map"))
        for bad in ("source:1\nsource:1", "source:2 target:1 target:3", "source:1\0junk",
                    "source:129", "source:1 transpose:-1001", "source:1 target:64"):
            mapping.write_text(bad)
            self.convert("xm2gb", "--instruments-map=map", success=False)

    def test_arguments_and_output(self):
        dest = self.root / "out"
        link = self.root / "link"
        link.symlink_to(dest)
        for name in ASSEMBLERS:
            dest.write_text("keep")
            dest.chmod(0o600)
            for arg in ("--order-start=1", "--order-end=1", "--channels=0,0", "--channels=1,",
                        "--channels=13", "--channels=99999999999999999999999", "--channels=-1",
                        "--asm=other", "--instruments-map=missing", "second.xm"):
                self.convert(name, "--output=out", arg, success=False)
            self.convert(name, "--output=link", success=False)
            self.assertEqual(dest.read_text(), "keep")
            self.assertTrue(link.is_symlink())
            self.assertFalse(self.convert(name, "--output=out"))
            self.assertEqual(dest.stat().st_mode & 0o777, 0o600)
            self.assertEqual(dest.read_text(), self.convert(name))
            self.assertEqual(sorted(f.name for f in self.root.iterdir()), ["link", "out", "theme.xm"])


if __name__ == "__main__":
    unittest.main()
