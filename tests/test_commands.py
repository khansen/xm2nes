"""Small XM phrases with hand-written expectations in player bytecode."""

import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_xm2nes import XM2NES, build_minimal_xm, extract_pattern_bytes


EXE = Path(os.environ.get("XM_TOOL", XM2NES))
NES = EXE.name == "xm2nes"
SMS = EXE.name == "xm2sms"
GBA = EXE.name == "xm2gba"
COMMAND = [EXE]
if os.environ.get("XM_ASM"):
    COMMAND.append("--asm=" + os.environ["XM_ASM"])


def normalize(asm):
    # Compare the command bytes across all three directive spellings.
    asm = re.sub(r"^(?:db|\.byte) ", ".db ", asm, flags=re.M)
    return asm.replace("0x", "$") if GBA else asm


def song(patterns, order=None, second=None):
    data = []
    for p, rows in enumerate(patterns):
        cells = {(i, 0): row for i, row in enumerate(rows)}
        if second is not None:
            cells.update({(i, 1): row for i, row in enumerate(second[p])})
        data.append((len(rows), cells))
    return build_minimal_xm(data, order)


class CommandTests(unittest.TestCase):
    def assemble(self, patterns, order=None, *args, mapping=None, second=None):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "phrase.xm"
            path.write_bytes(song(patterns, order, second=second))
            command = [*COMMAND, *args]
            if mapping:
                table = Path(tmp) / "map.txt"
                table.write_text(mapping)
                command.append(f"--instruments-map={table}")
            result = subprocess.run([*command, path], text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            return normalize(result.stdout)

    def pattern(self, asm, index=0, channel=0):
        label = f"phrase_chn{channel}_ptn{index}"
        return bytes(extract_pattern_bytes(asm, label))

    def diagnostics(self, data, *args, success=True, mapping=None):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "test song.xm"
            path.write_bytes(data)
            if mapping:
                table = Path(tmp) / "map.txt"
                table.write_text(mapping)
                args = (*args, f"--instruments-map={table}")
            result = subprocess.run([*COMMAND, *args, path], capture_output=True, text=True)
            if success:
                self.assertEqual(result.returncode, 0, result.stderr)
            else:
                self.assertGreater(result.returncode, 0, result.stderr)
                self.assertFalse(result.stdout)
            return result.stderr.replace(str(path), "input")

    def test_original_orders(self):
        rows = [bytes(5)] * 9 + [bytes((44, 1, 0x51, 14, 0x11))]
        other = [bytes((42, 1, 0, 9, 1))]
        # Order 1 is outside the selection. Patterns 1 and 2 share an
        # encoding. Unused pattern 3 and excluded pattern 0 stay silent.
        data = song([other, rows, rows, other], [0, 2, 1, 2])
        self.assertEqual(self.diagnostics(data, "--order-start=2"), (
            "input: pattern 1 (order 2), channel 0, row 9: ignoring volume value 51\n"
            "input: pattern 2 (orders 1, 3), channel 0, row 9: ignoring volume value 51\n"
            "input: pattern 1 (order 2), channel 0, row 9: ignoring effect e11\n"
            "input: pattern 2 (orders 1, 3), channel 0, row 9: ignoring effect e11\n"
        ))

    def test_split_pattern_warns_once(self):
        # The entry volume is encoded twice, after a slide and an instrument.
        data = song([[bytes((44, 1, 0, 0, 0))],
                     [bytes((0, 0, 0x50, 0, 0)), bytes((44, 0, 0, 9, 1))],
                     [bytes((44, 0, 0, 10, 4))]], [1, 2, 1, 0])
        self.assertEqual(self.diagnostics(data),
                         "input: pattern 1 (orders 0, 2), channel 0, row 1: ignoring effect 901\n")

    def test_last_order(self):
        data = song([[bytes(5)], [bytes((36, 1, 0x51, 0, 0))]], [0] * 255 + [1])
        self.assertEqual(self.diagnostics(data, "--order-start=255"),
                         "input: pattern 1 (order 255), channel 0, row 0: ignoring volume value 51\n")

    def test_split_pattern_size(self):
        # The version entered after a slide takes one extra byte.
        rows = ([bytes((0, 0, 0x50, 0, 0))] + [bytes((44, 1, 0x30, 0, 0))] * 117
                + [bytes((44, 0, 0, 0, 0))] * 2)
        patterns = [[bytes((44, 1, 0, 0, 0))], rows, [bytes((44, 0, 0, 10, 4))]]
        order = [1, 2, 1, 0, 1]
        self.assertEqual(self.diagnostics(song(patterns, order)), "")
        asm = self.assemble(patterns, order)
        self.assertEqual(sorted(len(self.pattern(asm, i)) for i in (1, 2)), [255, 256])

    def test_transpose_before_narrowing(self):
        for note, shift in ((96, 40), (44, -200)):
            data = song([[bytes((note, 1, 0, 0, 0))]])
            mapping = f"source:1 target:0 transpose:{shift}\n"
            self.assertEqual(self.diagnostics(data, mapping=mapping),
                             "input: pattern 0 (order 0), channel 0, row 0: "
                             f"note overflow ({note} {shift:+d})\n")

    def test_map_location(self):
        data = song([[bytes((44, 1, 0, 0, 0))]])
        self.assertIn("map.txt:3: invalid target instrument", self.diagnostics(
            data, mapping="# Map\n\nsource:1 target:64\n", success=False))

    def test_noise_floor_and_wrap(self):
        # Drum maps routinely clamp low notes to noise index zero.
        data = build_minimal_xm([(1, {(0, 3): (42, 1, 0, 0, 0)})])
        warning = "input: pattern 0 (order 0), channel 3, row 0: note overflow (42 -54)\n"
        self.assertEqual(self.diagnostics(data, mapping="source:1 target:0 transpose:-54\n"),
                         "" if NES else warning)
        self.assertEqual(self.diagnostics(data, mapping="source:1 target:0 transpose:-200\n"),
                         "input: pattern 0 (order 0), channel 3, row 0: note overflow (42 -200)\n")

    def test_long_pattern(self):
        note = bytes((44, 1, 0x30, 0, 0))
        rows = [note] * 120
        self.assertEqual(self.diagnostics(song([rows])), "")
        pattern = self.pattern(self.assemble([rows]))
        self.assertEqual(len(pattern), 257)
        self.assertEqual(pattern[255:], bytes.fromhex("D8 2C"))

        # Extended speed spans offsets 255 and 256. Check the next row mask too.
        rows = [note] * 144
        rows[119] = bytes((0, 0, 0, 15, 17))
        self.assertEqual(self.diagnostics(song([rows], [0, 0])), "")
        pattern = self.pattern(self.assemble([rows], [0, 0]))
        self.assertEqual(len(pattern), 310)
        self.assertEqual(pattern[255:259], bytes([0xf2, 17 if NES else 18, 0xf3, 0xff]))

    def test_unreferenced_location(self):
        data = song([[bytes(5)], [bytes((98, 0, 0, 0, 0))]], [0])
        self.assertIn("input: pattern 1 (unreferenced), channel 0, row 0: invalid note",
                      self.diagnostics(data, success=False))

    @unittest.skipUnless(NES, "NES sample channel")
    def test_dmc_volume_without_note(self):
        data = build_minimal_xm([(9, {(8, 4): (0, 0, 0x30, 0, 0)})], [0, 0])
        self.assertEqual(self.diagnostics(data),
                         "input: pattern 0 (orders 0, 1), channel 4, row 8: ignoring DMC volume 30\n")

    @unittest.skipUnless(NES, "NES sample channel")
    def test_dmc_speed_across_masks(self):
        # An emitted speed leaves the next mask alone. A skipped speed
        # carries over, even if followed by a sample on the last row.
        cases = [
            ({7: (0, 0, 0, 15, 3)}, "10 80 C3 F3 00"),
            ({5: (48, 1, 0, 15, 6), 6: (0, 0, 0, 15, 6), 7: (48, 1, 0, 0, 0)},
             "10 A0 C6 00 00 01 F3"),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "phrase.xm"
            for rows, expected in cases:
                cells = {(r, 4): event for r, event in rows.items()}
                path.write_bytes(build_minimal_xm([(16, cells)]))
                asm = subprocess.check_output([*COMMAND, path], text=True)
                self.assertEqual(self.pattern(asm, channel=4), bytes.fromhex(expected))

    def test_tonal_effects(self):
        for effect, arg, command in [
            (0, 0x37, "E5 37"),   # arpeggio
            (1, 0x10, "E1 10"),   # slide up
            (2, 0x08, "E2 08"),   # slide down
            (3, 0x05, "E3 05"),   # portamento
            (4, 0x72, "E4 72"),   # vibrato
            (7, 0x21, "E7 21"),   # tremolo
            (10, 0x40, "E6 40"),  # volume up
            (10, 0x03, "E6 03"),  # volume down
            (14, 0x86, "E9 06"),  # pulse modulation
            (14, 0xC3, "E8 03"),  # note cut
        ]:
            with self.subTest(effect=effect, param=arg):
                asm = self.assemble([[bytes((44, 1, 0x30, effect, arg))]])
                self.assertEqual(self.pattern(asm), bytes.fromhex(f"01 01 D8 B0 {command} 2C"))

    def test_held_slide(self):
        # Satellite One, pattern 10.
        rows = [bytes((0, 0, 0, 6, n)) for n in (2, 3, 4)]
        self.assertEqual(self.pattern(self.assemble([rows])),
                         bytes.fromhex("03 07 E6 02 F3 E6 03 F3 E6 04 F3"))

    def test_slide_memory_and_release(self):
        rows = [bytes((44, 1, 0, 2, 3)), bytes((0, 0, 0, 2, 0)),
                bytes((0, 0, 0, 2, 6)), bytes(5), bytes((97, 0, 0, 0, 0))]
        self.assertEqual(self.pattern(self.assemble([rows])),
                         bytes.fromhex("05 1D B0 E2 03 2C E2 06 F3 E0 F3 F1 F3"))

    def test_speed_across_row_mask(self):
        rows = [bytes(5)] * 7 + [bytes((0, 0, 0, 15, n)) for n in (15, 16)]
        self.assertEqual(self.pattern(self.assemble([rows])),
                         bytes.fromhex("09 80 CF F3 01 F2 " + ("10" if NES else "11") + " F3"))

    def test_instrument_map(self):
        rows = [bytes((44, 2, 0, 0, 0)), bytes((46, 2, 0, 0, 0)),
                bytes((48, 1, 0, 0, 0))]
        asm = self.assemble([rows], mapping="source:2 target:16 transpose:-12\n"
                                           "source:1 target:3 transpose:2\n")
        self.assertEqual(self.pattern(asm), bytes.fromhex("03 07 F0 10 20 22 B3 32"))

    def test_reused_pattern_after_instrument_and_slide(self):
        patterns = [[bytes((44, 1, 0, 0, 0))], [bytes((0, 0, 0x50, 0, 0))],
                    [bytes((44, 0, 0, 10, 4))]]
        asm = self.assemble(patterns, [0, 1, 2, 1])
        self.assertEqual(self.pattern(asm, 1), bytes.fromhex("01 01 DF F3"))
        self.assertEqual(self.pattern(asm, 2), bytes.fromhex("01 01 DF E0 F3"))
        self.assertIn(".db $00,$01,$03,$02\n.db $FE,0\n", asm)

        # A separate part may enter with a cut still running.
        part = self.assemble(patterns, [1, 2, 1, 0], "--order-end=1")
        self.assertEqual(self.pattern(part), bytes.fromhex("01 01 DF E0 F3"))
        self.assertIn(".db $00,$01\n.db $FE,0\n", part)

    def test_loop_entry(self):
        # Order zero can also be entered from a different song.
        patterns = [[bytes((44, 1, 0, 0, 0))], [bytes((0, 0, 0x50, 0, 0))]]
        asm = self.assemble(patterns, [1, 0])
        expected = "01 01 DF E0 F3" if NES else "01 01 DF F3"
        self.assertEqual(self.pattern(asm, 1), bytes.fromhex(expected))

    def test_slice_after_cut(self):
        patterns = [[bytes((44, 1, 0, 14, 0xC3))],
                    [bytes((0, 0, 0x50, 0, 0)), bytes((46, 0, 0, 0, 0)),
                     bytes((48, 1, 0, 0, 0))]]
        asm = self.assemble(patterns, [0, 1], "--order-start=1")
        expected = "03 07 DF E0 F3 2E B0 30" if NES else "03 07 DF F3 2E B0 30"
        self.assertEqual(self.pattern(asm), bytes.fromhex(expected))

    def test_pulse_modulation_after_cut(self):
        # E86 must not be suppressed by the earlier vibrato parameter.
        rows = [bytes((44, 0, 0, 4, 0x86)), bytes((0, 0, 0, 14, 0xC3)),
                bytes((0, 0, 0, 14, 0x86))]
        asm = self.assemble([rows, [bytes((0, 0, 0x50, 0, 0))]])
        self.assertEqual(self.pattern(asm), bytes.fromhex("03 07 E4 86 2C E8 03 F3 E9 06 F3"))
        self.assertEqual(self.pattern(asm, 1), bytes.fromhex("01 01 DF E0 F3"))

    def test_volume_ends_explicit_pitch(self):
        for effect, param in [(0, 0x37), (1, 0x10), (3, 4), (4, 0x72)]:
            note = bytes((44, 1, 0, effect, param))
            for row, command in [(bytes((0, 0, 0x50, 0, 0)), "DF E0 F3"),
                                 (bytes((0, 0, 0, 12, 64)), "E0 DF F3"),
                                 (bytes((46, 0, 0, 12, 64)), "E0 DF 2E")]:
                with self.subTest(effect=effect, row=row):
                    asm = self.assemble([[note], [row, bytes((48, 0, 0, 0, 0))]])
                    self.assertEqual(self.pattern(asm, 1), bytes.fromhex(f"02 03 {command} 30"))

    def test_speed_and_volume_continue_pitch_slide(self):
        # Splitting this phrase must not introduce an effect reset.
        note = bytes((44, 0, 0, 1, 0x10))
        change = bytes((0, 0, 0x50, 15, 4))
        together = self.assemble([[note, change]])
        split = self.assemble([[note], [change]])
        self.assertEqual(self.pattern(together), bytes.fromhex("02 03 E1 10 2C DF C4 F3"))
        self.assertEqual(self.pattern(split, 1), bytes.fromhex("01 01 DF C4 F3"))

    def test_new_instrument_needs_one_encoding(self):
        patterns = [[bytes((44, 1, 0, 0, 0))], [bytes((44, 0, 0, 10, 4))],
                    [bytes((46, 1, 0, 12, 64))]]
        asm = self.assemble(patterns, [0, 2, 1, 2])
        self.assertNotIn("phrase_chn0_ptn3:", asm)
        self.assertEqual(self.pattern(asm, 2)[-3:], bytes.fromhex("B0 DF 2E"))

    def test_volume_stops_tremolo(self):
        tremolo = bytes((44, 1, 0, 7, 0x21))
        for event, command in [(bytes((0, 0, 0, 12, 0)), "E0 D0 F3"),
                               (bytes((45, 0, 0, 12, 0)), "E0 D0 2D"),
                               (bytes((0, 0, 0x50, 15, 6)), "DF E0 C6 F3")]:
            asm = self.assemble([[tremolo], [event]])
            self.assertEqual(self.pattern(asm, 1), bytes.fromhex("01 01 " + command))

    def reject(self, patterns, order, message):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "bad.xm"
            path.write_bytes(song(patterns, order))
            result = subprocess.run([*COMMAND, path], capture_output=True, text=True)
            self.assertGreater(result.returncode, 0)
            self.assertIn(message, result.stderr)
            self.assertNotIn("bad_chn", result.stdout)

    def test_two_channel_order_indices(self):
        patterns = [[bytes((44, 1, 0, 0, 0))], [bytes((46, 1, 0, 0, 0))]]
        other = [[bytes((38, 2, 0, 0, 0))], [bytes((40, 2, 0, 0, 0))]]
        asm = self.assemble(patterns, [1, 0], second=other)
        self.assertEqual(self.pattern(asm), bytes.fromhex("01 01 B0 2C"))
        self.assertEqual(self.pattern(asm, channel=1), bytes.fromhex("01 01 B1 26"))
        self.assertIn("phrase_chn1_ptn1:", asm)
        self.assertIn(".db $01,$00\n.db $FE,0\n", asm)
        if SMS:
            self.assertIn("phrase_chn1_order:\n.db $01,$00\n.db $FE,0\n", asm)
        else:
            self.assertIn(".db $03,$02\n.db $FE,4\n", asm)

    def test_channel_selection(self):
        asm = self.assemble([[bytes((44, 1, 0, 0, 0))]], None, "--channels=1",
                            second=[[bytes((40, 2, 0, 0, 0))]])
        self.assertNotIn("phrase_chn0_ptn", asm)
        self.assertEqual(self.pattern(asm, channel=1), bytes.fromhex("01 01 B1 28"))
        self.assertIn(".db $00\n.db $FE,0\n", asm)

    def test_empty_first_channel(self):
        asm = self.assemble([[bytes(5)]], second=[[bytes((40, 2, 0, 0, 0))]])
        self.assertNotIn("phrase_chn0_ptn", asm)
        self.assertEqual(self.pattern(asm, channel=1), bytes.fromhex("01 01 B1 28"))
        self.assertIn(".db $00\n.db $FE,0\n", asm)

    def test_slice_ignores_invalid_orders_outside_selection(self):
        patterns = [[bytes((44, 1, 0, 0, 0))]]
        whole = self.assemble(patterns)
        part = self.assemble(patterns, [5, 0, 5], "--order-start=1", "--order-end=1")
        self.assertEqual(part.splitlines()[1:], whole.splitlines()[1:])
        self.reject(patterns, [5, 0, 5], "out-of-range pattern")

    def test_order_diagnostics(self):
        data = song([[bytes((44, 1, 0, 0, 0))]], [0] * 256)
        self.assertIn("input: invalid XM order range",
                      self.diagnostics(data, "--order-start=2", "--order-end=1", success=False))
        invalid = data[:64] + bytes((1, 1)) + data[66:]  # 257 orders
        self.assertIn("input: invalid XM header", self.diagnostics(invalid, success=False))

    def test_reader_boundaries(self):
        data = song([[bytes((44, 1, 0, 0, 0))]])
        for length in (0, 335, 336, 344, 345, len(data) - 1):
            with self.subTest(length=length):
                self.diagnostics(data[:length], success=False)
        for offset, value in ((37, 0), (68, 0), (68, 33), (336, 8),
                              (340, 1), (341, 0), (342, 1), (343, 1), (343, 8)):
            with self.subTest(offset=offset, value=value):
                bad = bytearray(data)
                bad[offset] = value
                self.diagnostics(bad, success=False)
        # Empty pattern, then the same phrase packed and unpacked.
        self.diagnostics(data[:343] + bytes(2))
        self.diagnostics(data[:343] + bytes((9, 0, 44, 1, 0, 0, 0)) + bytes([128]) * 4)
        self.diagnostics(data)

    def test_missing_pattern(self):
        self.reject([[bytes(5)]], [1], "out-of-range pattern")

    def test_order_limits(self):
        # The final two bytes are the jump back to the first order.
        pair = [[bytes((i, 1, 0, 0, 0))] for i in (40, 41)]
        self.assemble(pair, [0, 1] * 127)
        self.reject(pair, [0, 1] * 127 + [0], "257/256)")
        if SMS:
            # The player loses the carry when doubling pattern IDs.
            unique = [[bytes((i % 64 + 1, 2 + i // 64, 0, 0, 0))] for i in range(129)]
            self.assemble(unique[:128])
            self.reject(unique, None, "channel 0: too many patterns or order bytes (129/128")
            return

        # Pattern $EF fits. Splitting the held volume would allocate $F0.
        patterns = [[bytes((44, 1, 0, 0, 0))], [bytes((0, 0, 0x50, 0, 0))],
                    [bytes((44, 0, 0, 10, 4))]]
        patterns.extend([bytes((i % 64 + 1, 2 + i // 64, 0, 0, 0))] for i in range(237))
        self.assemble(patterns)
        self.reject(patterns, [0, 1, 2, 1, *range(3, 240)], "(241/240, 243/256)")

    def test_repeated_pattern_and_duplicate_data(self):
        rows = [bytes((44, 1, 0, 0, 0))]
        asm = self.assemble([rows, rows], [0, 1, 0, 0, 1])
        self.assertNotIn("phrase_chn0_ptn1:", asm)
        orders = "$FB,$05,$00,$FC" if NES else "$00,$00,$00,$00,$00"
        self.assertIn(f".db {orders}\n.db $FE,0\n", asm)


if __name__ == "__main__":
    unittest.main()
