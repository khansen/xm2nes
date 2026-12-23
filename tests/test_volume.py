"""Check the pattern bytes emitted by xm2gb for XM volume commands."""

import struct
import subprocess
import tempfile
import unittest
from pathlib import Path


XM2GB = Path(__file__).resolve().parents[1] / "xm2gb"


def cell(volume=0, note=0, effect=0, param=0):
    return bytes((note, 0, volume, effect, param))


def song(patterns, order=None, channel=0, second=None):
    # XM 1.04, uncompressed cells.
    channels = max(4, channel + 1)
    if order is None:
        order = range(len(patterns))
    header = struct.pack("<17s20sB20sHI8H256s", b"Extended Module: ", b"volume",
                         0x1A, b"xm2gb test", 0x0104, 276, len(order), 0, channels,
                         len(patterns), 0, 1, 6, 125, bytes(order))
    out = bytearray(header)
    for index, pattern in enumerate(patterns):
        other = [bytes(5)] * len(pattern) if second is None else second[index]
        assert len(pattern) == len(other)
        if second is not None:
            assert channel == 0
            data = b"".join(a + b + bytes(10) for a, b in zip(pattern, other))
        else:
            before = bytes(channel * 5)
            after = bytes((channels - channel - 1) * 5)
            data = b"".join(before + row + after for row in pattern)
        out += struct.pack("<IBHH", 9, 0, len(pattern), len(data)) + data
    return bytes(out)


class VolumeTests(unittest.TestCase):
    def convert(self, *rows, channel=0, previous=None):
        patterns = [rows] if previous is None else [previous, rows]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "volume.xm"
            path.write_bytes(song(patterns, channel=channel))
            result = subprocess.run([XM2GB, path], capture_output=True, text=True, check=True)
        self.assertNotIn("ignoring volume", result.stderr)
        index = 0 if previous is None else 1
        label = f"volume_chn{channel}_ptn{index}:"
        lines = result.stdout.splitlines()
        data = bytearray()
        for line in lines[lines.index(label) + 1:]:
            if not line.startswith(".db "):
                break
            data.extend(int(value[1:], 16) for value in line[4:].split(","))
        return bytes(data)

    def test_pattern_boundary(self):
        for effect, param in [(0xA, 4), (0xE, 0xC3)]:
            previous = [cell(note=44, effect=effect, param=param)]
            for event, command in [(cell(0x50), "DF E0"), (cell(effect=0xC, param=64), "E0 DF"),
                                   (cell(effect=0xC, param=32), "E0 D8")]:
                with self.subTest(effect=effect, event=event):
                    data = self.convert(cell(), cell(), event, cell(), previous=previous)
                    self.assertEqual(data, bytes.fromhex(f"04 04 {command} F3"))

    def test_high_channel(self):
        data = self.convert(cell(0x20, note=32), cell(0x50), channel=12)
        self.assertEqual(data, bytes.fromhex("02 03 D4 20 DF E0 F3"))

    def test_ignore_effect_during_restore(self):
        for effect, param in [(0xD, 0), (0xB, 2), (0xE, 0x90)]:
            restore = cell(0x50, effect=effect, param=param)
            for kind, arg, cmd in [(0xE, 0xC3, "E8 03"), (0xA, 4, "E6 04")]:
                note = cell(note=44, effect=kind, param=arg)
                self.assertEqual(self.convert(note, restore),
                                 bytes.fromhex(f"02 03 {cmd} 2C DF E0 F3"))
                self.assertEqual(self.convert(restore, previous=[note]),
                                 bytes.fromhex("01 01 DF E0 F3"))

    def test_inherited_instrument(self):
        note = bytes((44, 1, 0, 0, 0))
        for event in [cell(0x50), cell(effect=12, param=64)]:
            self.assertEqual(self.convert(cell(), event, previous=[note]),
                             bytes.fromhex("02 02 DF F3"))
        self.assertEqual(self.convert(cell(note=46, effect=12, param=64), previous=[note]),
                         bytes.fromhex("01 01 DF 2E"))

    def test_held_note(self):
        # The peak of the Koopa's Road ramp has no note or effect to mark the row.
        data = self.convert(cell(0x20, note=32), cell(0x30), cell(0x40), cell(0x50))
        self.assertEqual(data, bytes.fromhex("04 0F D4 20 D8 F3 DC F3 DF E0 F3"))

    def test_held_note_during_slide(self):
        data = self.convert(cell(0x48, note=44, effect=2, param=2),
                            cell(0x50, effect=2, param=2))
        self.assertEqual(data, bytes.fromhex("02 03 DE E2 02 2C DF F3"))

    def test_volume_column(self):
        for value in range(65):
            with self.subTest(value=value):
                data = self.convert(cell(0x10 + value, note=44))
                self.assertEqual(data, bytes((1, 1, 0xD0 + min(value // 4, 15), 44)))

    def test_volume_effect(self):
        data = self.convert(cell(effect=0xC, param=0x40), cell(effect=0xC))
        self.assertEqual(data, bytes.fromhex("02 03 E0 DF F3 D0 F3"))

    def test_effect_overrides_volume_column(self):
        data = self.convert(cell(0x50, note=44, effect=0xC, param=0x20),
                            cell(0x10, note=45, effect=0xC, param=0x20))
        self.assertEqual(data, bytes.fromhex("02 03 DF E0 D8 2C D0 D8 2D"))

    def test_global_volume(self):
        data = self.convert(cell(effect=0x10, param=0x40))
        self.assertEqual(data, bytes.fromhex("01 01 F7 0F F3"))

    def test_panning(self):
        data = self.convert(cell(0xC0), cell(0xC8), cell(0xCF))
        self.assertEqual(data, bytes.fromhex("03 07 F4 F3 F5 F3 F6 F3"))

    def test_pan_after_volume(self):
        right = cell(effect=8, param=0xFF)
        data = self.convert(right, cell(effect=0xC, param=0x20), cell(effect=8), right)
        self.assertEqual(data, bytes.fromhex("04 0F F6 F3 E0 D8 F3 F4 F3 F6 F3"))

    def test_restore_global_volume(self):
        full = cell(effect=0x10, param=0x40)
        data = self.convert(full, cell(effect=0xC, param=0x20), cell(effect=0x10), full)
        self.assertEqual(data, bytes.fromhex("04 0F F7 0F F3 E0 D8 F3 F7 00 F3 F7 0F F3"))

    def test_volume_preserves_slide_parameter(self):
        data = self.convert(cell(effect=2, param=1), cell(effect=0xF, param=6),
                            cell(effect=0xC, param=0x40), cell(effect=2),
                            cell(effect=2, param=6))
        self.assertEqual(data, bytes.fromhex("05 1F E2 01 F3 C6 F3 E0 DF F3 E2 01 F3 E2 06 F3"))

    def test_volume_ends_cut_and_slide(self):
        for effect, param, command in [(0xE, 0xC3, "E8 03"), (0xA, 4, "E6 04")]:
            with self.subTest(effect=effect):
                data = self.convert(cell(note=44, effect=effect, param=param),
                                    cell(effect=0xC, param=0x40), cell())
                self.assertEqual(data, bytes.fromhex(f"03 03 {command} 2C E0 DF F3"))

    def test_held_volume_with_pan_speed_or_global_volume(self):
        for effect, param, command in [(8, 0xFF, "F6"), (0xF, 6, "C6"), (0x10, 64, "F7 0F")]:
            with self.subTest(effect=effect):
                restore = cell(0x50, effect=effect, param=param)
                cut = self.convert(cell(note=44, effect=0xE, param=0xC3), restore)
                slide = self.convert(cell(note=44, effect=0xA, param=4), restore)
                self.assertEqual(cut, bytes.fromhex(f"02 03 E8 03 2C DF E0 {command} F3"))
                self.assertEqual(slide, bytes.fromhex(f"02 03 E6 04 2C DF E0 {command} F3"))

    def test_held_volume_preserves_pitch_slide_during_speed_change(self):
        data = self.convert(cell(note=44, effect=1, param=0x10), cell(0x38, effect=0xF, param=4))
        self.assertEqual(data, bytes.fromhex("02 03 E1 10 2C DA C4 F3"))

    def test_held_volume_across_groups(self):
        rows = [cell()] * 7 + [cell(note=44, effect=0xA, param=4), cell(0x50, effect=0xF, param=16)]
        self.assertEqual(self.convert(*rows), bytes.fromhex("09 80 E6 04 2C 01 DF E0 F2 11 F3"))

    def test_dense_pattern(self):
        # With the full-volume commands this pattern needs more than 1 KiB.
        pair = (cell(0x50, 44, 4, 0x41), cell(0x50, 45, 4, 0x42))
        data = self.convert(*(pair * 125))
        encoded = bytes.fromhex("DF E4 41 2C DF E4 42 2D")
        self.assertEqual(data, b"\xfa" + (b"\xff" + encoded * 4) * 31 + b"\x03" + encoded)


if __name__ == "__main__":
    unittest.main()
