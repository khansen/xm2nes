#!/usr/bin/env python3
"""Automated regression and validation test suite for xm2nes."""

from __future__ import annotations

import os
import stat
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
XM2NES = os.environ.get("XM2NES", os.path.join(ROOT, "xm2nes"))


def build_minimal_xm(
    patterns: list[tuple[int, dict[tuple[int, int], tuple[int, int, int, int, int]]]],
    order: list[int] | None = None,
    n_channels: int = 5,
    default_tempo: int = 6,
    default_bpm: int = 125,
) -> bytes:
    """Build a valid XM 1.04 binary with the specified patterns.

    Each pattern entry is (row_count, {(row, ch): (note, inst, vol, eff, param)}).
    """
    if order is None:
        order = list(range(len(patterns)))
    buf = bytearray()
    buf += b"Extended Module: "
    buf += b"xm2nes-test".ljust(20, b" ")
    buf += bytes([0x1A])
    buf += b"FastTracker v2.00   "
    buf += struct.pack("<H", 0x0104)
    buf += struct.pack("<I", 0x0114)
    buf += struct.pack("<H", len(order))
    buf += struct.pack("<H", 0)  # restart_position
    buf += struct.pack("<H", n_channels)
    buf += struct.pack("<H", len(patterns))
    buf += struct.pack("<H", 0)  # instrument_count
    buf += struct.pack("<H", 1)  # flags
    buf += struct.pack("<H", default_tempo)
    buf += struct.pack("<H", default_bpm)
    order_tbl = bytearray(256)
    for i, p in enumerate(order):
        order_tbl[i] = p
    buf += order_tbl
    assert len(buf) == 0x150

    for nrows, cells in patterns:
        pdata = bytearray()
        for r in range(nrows):
            for ch in range(n_channels):
                note, inst, vol, eff, param = cells.get((r, ch), (0, 0, 0, 0, 0))
                if note == 0 and inst == 0 and vol == 0 and eff == 0 and param == 0:
                    pdata.append(0x80)
                else:
                    flag = 0x80
                    extra = bytearray()
                    if note:
                        flag |= 0x01; extra.append(note)
                    if inst:
                        flag |= 0x02; extra.append(inst)
                    if vol:
                        flag |= 0x04; extra.append(vol)
                    if eff:
                        flag |= 0x08; extra.append(eff)
                    if param:
                        flag |= 0x10; extra.append(param)
                    pdata.append(flag)
                    pdata += extra
        buf += struct.pack("<IBHH", 9, 0, nrows, len(pdata))
        buf += pdata
    return bytes(buf)


def run_xm2nes(args: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run([XM2NES] + args, capture_output=True, text=True)


def extract_pattern_bytes(asm: str, label: str) -> list[int]:
    lines = asm.splitlines()
    collecting = False
    out: list[int] = []
    for line in lines:
        if line.strip() == f"{label}:":
            collecting = True
            continue
        if collecting:
            if line.startswith(".db "):
                for tok in line[4:].split(","):
                    tok = tok.strip()
                    out.append(int(tok[1:], 16) if tok.startswith("$") else int(tok, 0))
            else:
                break
    return out


def test_malformed_note_rejected() -> None:
    with tempfile.TemporaryDirectory() as td:
        xm_p = os.path.join(td, "bad_note.xm")
        # Recreate Wishmaster song 2 malformed cell: pattern 1, row 4, ch 4, note $80, inst 0, F05
        xm = build_minimal_xm(
            [
                (8, {(0, 4): (0, 0, 0, 0x0F, 0x05)}),
                (8, {(4, 4): (0x80, 0, 0, 0x0F, 0x05)}),
            ],
            order=[0, 1],
        )
        open(xm_p, "wb").write(xm)

        # 1. stdout mode: non-zero exit, 0 stdout bytes, diagnostic mentions file/pattern/row/channel
        res = run_xm2nes(["--channels=0,1,2,3,4", xm_p])
        assert res.returncode != 0, "Expected malformed $80 note to fail"
        assert res.stdout == "", f"Expected 0 bytes stdout on failure, got: {res.stdout!r}"
        assert xm_p in res.stderr and "pattern 1" in res.stderr and "row 4" in res.stderr and "channel 4" in res.stderr, (
            f"Missing location in diagnostic: {res.stderr}"
        )

        # 2. --output=FILE mode: existing good output must NOT be clobbered or leave .tmp files!
        out_p = os.path.join(td, "existing.inc")
        sentinel = "; GOOD EXISTING INCLUDE\n"
        open(out_p, "w", encoding="utf-8").write(sentinel)
        res2 = run_xm2nes(["--channels=0,1,2,3,4", f"--output={out_p}", xm_p])
        assert res2.returncode != 0
        assert open(out_p, "r", encoding="utf-8").read() == sentinel, "Failed conversion clobbered existing output!"
        leftovers = [f for f in os.listdir(td) if ".tmp." in f or f.startswith(".xm2nes.")]
        assert not leftovers, f"Leftover temp files: {leftovers}"

        # 3. Also reject malformed note (>97) on tonal channel 0!
        xm_tonal_bad = os.path.join(td, "bad_tonal.xm")
        open(xm_tonal_bad, "wb").write(build_minimal_xm([(8, {(3, 0): (0x62, 1, 0, 0, 0)})]))
        res3 = run_xm2nes(["--channels=0,1,2,3,4", xm_tonal_bad])
        assert res3.returncode != 0 and res3.stdout == ""
        assert "pattern 0" in res3.stderr and "row 3" in res3.stderr and "channel 0" in res3.stderr

        # 4. Also reject malformed note ($80) and instrument (129) in patterns omitted from the order table!
        xm_unused_bad = os.path.join(td, "unused_bad_note.xm")
        open(xm_unused_bad, "wb").write(
            build_minimal_xm(
                [
                    (8, {(0, 0): (36, 1, 0, 0, 0)}),
                    (8, {(5, 4): (0x80, 0, 0, 0, 0)}),
                ],
                order=[0],
            )
        )
        res4 = run_xm2nes(["--channels=0,1,2,3,4", xm_unused_bad])
        assert res4.returncode != 0 and res4.stdout == "", (
            f"Expected unreferenced pattern with $80 note to fail: rc={res4.returncode} out={res4.stdout!r}"
        )
        assert xm_unused_bad in res4.stderr and "pattern 1" in res4.stderr and "row 5" in res4.stderr and "channel 4" in res4.stderr

        xm_unused_bad_inst = os.path.join(td, "unused_bad_inst.xm")
        open(xm_unused_bad_inst, "wb").write(
            build_minimal_xm(
                [
                    (8, {(0, 0): (36, 1, 0, 0, 0)}),
                    (8, {(2, 1): (48, 129, 0, 0, 0)}),
                ],
                order=[0],
            )
        )
        res5 = run_xm2nes(["--channels=0,1,2,3,4", xm_unused_bad_inst])
        assert res5.returncode != 0 and res5.stdout == ""
        assert "pattern 1" in res5.stderr and "row 2" in res5.stderr and "channel 1" in res5.stderr

        # 5. Exclusive temp file creation: pre-existing sibling symlinks (including PID-named)
        #    must never be followed or truncated on failure or success!
        victim_p = os.path.join(td, "victim.txt")
        open(victim_p, "w", encoding="utf-8").write("UNRELATED VICTIM\n")
        sym_p = f"{out_p}.tmp.{os.getpid()}"
        os.symlink(victim_p, sym_p)
        res_sym = run_xm2nes(["--channels=0,1,2,3,4", f"--output={out_p}", xm_p])
        assert res_sym.returncode != 0
        assert open(out_p, "r", encoding="utf-8").read() == sentinel, "Existing output clobbered!"
        assert open(victim_p, "r", encoding="utf-8").read() == "UNRELATED VICTIM\n", "Symlink target clobbered!"
        assert os.path.islink(sym_p), "Pre-existing sibling symlink was removed!"
        os.unlink(sym_p)

        # 6. Preserve existing output file permissions (e.g. 0600) when replacing,
        #    and support maximum-length (NAME_MAX = 255 bytes) output filenames!
        xm_good = os.path.join(td, "good.xm")
        open(xm_good, "wb").write(build_minimal_xm([(8, {(0, 0): (36, 1, 0, 0, 0)})]))
        priv_out = os.path.join(td, "private.inc")
        open(priv_out, "w", encoding="utf-8").write("; OLD PRIVATE\n")
        os.chmod(priv_out, 0o600)
        res_priv = run_xm2nes(["--channels=0,1,2,3,4", f"--output={priv_out}", xm_good])
        assert res_priv.returncode == 0 and res_priv.stdout == "", f"Private output replace failed: {res_priv.stderr}"
        assert (os.stat(priv_out).st_mode & 0o777) == 0o600, (
            f"Expected preserved mode 0600, got {oct(os.stat(priv_out).st_mode & 0o777)}"
        )

        # Maximum-length filename (255 bytes on POSIX/APFS/ext4)
        name_max = os.pathconf(td, "PC_NAME_MAX")
        long_name = "a" * (name_max - 4) + ".inc"
        assert len(long_name) == name_max
        long_out = os.path.join(td, long_name)
        res_long = run_xm2nes(["--channels=0,1,2,3,4", f"--output={long_out}", xm_good])
        assert res_long.returncode == 0 and res_long.stdout == "", f"NAME_MAX output failed: {res_long.stderr}"
        assert os.path.isfile(long_out) and "; Generated from " in open(long_out, encoding="utf-8").read()
        leftovers = [f for f in os.listdir(td) if ".tmp." in f or f.startswith(".xm2nes.")]
        assert not leftovers, f"Leftover temp files after success: {leftovers}"

        # 7. Reject malformed XM headers with song_length > 256 or pattern_count > 256
        #    (including truncated files declaring 257 patterns with only 1 on disk — must NOT abort!)
        xm_len257 = bytearray(build_minimal_xm([(8, {(0, 0): (36, 1, 0, 0, 0)})]))
        struct.pack_into("<H", xm_len257, 64, 257)  # song_length = 257
        xm_len257_p = os.path.join(td, "songlen_257.xm")
        open(xm_len257_p, "wb").write(xm_len257)
        res_l257 = run_xm2nes(["--channels=0,1,2,3,4", xm_len257_p])
        assert res_l257.returncode == 1 and res_l257.stdout == "", (
            f"Expected song_length=257 to exit 1 cleanly: rc={res_l257.returncode} err={res_l257.stderr!r}"
        )

        xm_pat257_trunc = bytearray(build_minimal_xm([(8, {(0, 0): (36, 1, 0, 0, 0)})]))
        struct.pack_into("<H", xm_pat257_trunc, 70, 257)  # declares 257 patterns, only 1 present
        xm_pat257_trunc_p = os.path.join(td, "patcount_257_trunc.xm")
        open(xm_pat257_trunc_p, "wb").write(xm_pat257_trunc)
        res_p257t = run_xm2nes(["--channels=0,1,2,3,4", xm_pat257_trunc_p])
        assert res_p257t.returncode == 1 and res_p257t.stdout == "", (
            f"Expected truncated pattern_count=257 to exit 1 cleanly (no abort): rc={res_p257t.returncode} err={res_p257t.stderr!r}"
        )

        xm_pat257 = build_minimal_xm([(1, {}) for _ in range(257)], order=[0])
        xm_pat257_p = os.path.join(td, "patcount_257.xm")
        open(xm_pat257_p, "wb").write(xm_pat257)
        res_p257 = run_xm2nes(["--channels=0,1,2,3,4", xm_pat257_p])
        assert res_p257.returncode == 1 and res_p257.stdout == "", (
            f"Expected pattern_count=257 to exit 1 cleanly: rc={res_p257.returncode} err={res_p257.stderr!r}"
        )

        # 7b. Long --label-prefix (300 chars) and NAME_MAX input basename must not overflow label buffer!
        long_prefix = "p" * 300
        res_lp = run_xm2nes(["--channels=0,1,2,3,4", f"--label-prefix={long_prefix}", xm_good])
        assert res_lp.returncode == 0, f"Long --label-prefix failed: {res_lp.stderr}"
        assert f"{long_prefix}_chn0_ptn0:\n" in res_lp.stdout, "Expected full 300-char label prefix in output!"
        long_in = os.path.join(td, "b" * (name_max - 3) + ".xm")
        assert len(os.path.basename(long_in)) == name_max
        open(long_in, "wb").write(build_minimal_xm([(8, {(0, 0): (36, 1, 0, 0, 0)})]))
        res_li = run_xm2nes(["--channels=0,1,2,3,4", long_in])
        assert res_li.returncode == 0, f"NAME_MAX input basename failed: {res_li.stderr}"
        assert f"{'b' * (name_max - 3)}_chn0_ptn0:\n" in res_li.stdout

        # 8. Refuse to overwrite special-file destinations (FIFO, symlink, directory)
        fifo_out = os.path.join(td, "out.fifo")
        os.mkfifo(fifo_out)
        res_fifo = run_xm2nes(["--channels=0,1,2,3,4", f"--output={fifo_out}", xm_good])
        assert res_fifo.returncode != 0 and res_fifo.stdout == "", (
            f"Expected FIFO destination to be rejected: rc={res_fifo.returncode} err={res_fifo.stderr!r}"
        )
        assert stat.S_ISFIFO(os.lstat(fifo_out).st_mode), "FIFO destination was destroyed or replaced!"

        sym_out = os.path.join(td, "out_link.inc")
        os.symlink(priv_out, sym_out)
        res_sym_out = run_xm2nes(["--channels=0,1,2,3,4", f"--output={sym_out}", xm_good])
        assert res_sym_out.returncode != 0 and res_sym_out.stdout == "", (
            f"Expected symlink destination to be rejected: rc={res_sym_out.returncode}"
        )
        assert os.path.islink(sym_out), "Symlink destination was replaced!"
        leftovers = [f for f in os.listdir(td) if ".tmp." in f or f.startswith(".xm2nes.")]
        assert not leftovers, f"Leftover temp files after rejected special-file outputs: {leftovers}"
    print("PASS test_malformed_note_rejected")


def test_missing_and_invalid_instrument() -> None:
    with tempfile.TemporaryDirectory() as td:
        # Valid DMC note 48 with missing instrument 0
        xm_p = os.path.join(td, "missing_inst.xm")
        open(xm_p, "wb").write(build_minimal_xm([(8, {(2, 4): (48, 0, 0, 0, 0)})]))
        res = run_xm2nes(["--channels=0,1,2,3,4", xm_p])
        assert res.returncode != 0 and res.stdout == ""
        assert xm_p in res.stderr and "pattern 0" in res.stderr and "row 2" in res.stderr and "channel 4" in res.stderr

        # Out-of-range instrument 129
        xm_p2 = os.path.join(td, "inst_129.xm")
        open(xm_p2, "wb").write(build_minimal_xm([(8, {(5, 4): (48, 129, 0, 0, 0)})]))
        res2 = run_xm2nes(["--channels=0,1,2,3,4", xm_p2])
        assert res2.returncode != 0 and res2.stdout == ""
        assert "pattern 0" in res2.stderr and "row 5" in res2.stderr and "channel 4" in res2.stderr
    print("PASS test_missing_and_invalid_instrument")


def test_key_off_and_speed_only_rows() -> None:
    with tempfile.TemporaryDirectory() as td:
        xm_p = os.path.join(td, "keyoff_speed.xm")
        # Channel 0: note + key-off; Channel 4: speed-only F05, speed-only F10 (extended),
        # bare key-off (97), key-off + F0F (compact boundary 15), key-off + F10 (extended boundary 16)
        cells = {
            (0, 0): (36, 1, 0, 0, 0),
            (1, 0): (97, 0, 0, 0, 0),          # tonal key-off -> $F1, $F3
            (0, 4): (0, 0, 0, 0x0F, 0x05),     # compact speed 5 -> $C5, $F3
            (1, 4): (0, 0, 0, 0x0F, 0x0F),     # compact speed 15 -> $CF, $F3
            (2, 4): (0, 0, 0, 0x0F, 0x10),     # extended speed 16 -> $F2, $10, $F3
            (3, 4): (97, 0, 0, 0, 0),          # bare DMC key-off after F10 -> $F3 only (no trigger!)
            (4, 4): (97, 0, 0, 0x0F, 0x05),    # DMC key-off + F05 -> $C5, $F3
            (5, 4): (97, 0, 0, 0x0F, 0x12),    # DMC key-off + F12 -> $F2, $12, $F3
            (7, 4): (97, 0, 0, 0, 0),          # bare DMC key-off with lastefftype==0 -> skipped (bit 7 = 0)!
        }
        open(xm_p, "wb").write(build_minimal_xm([(8, cells)], default_tempo=7))
        map_p = os.path.join(td, "inst.map")
        open(map_p, "w", encoding="utf-8").write("source:1 target:0 transpose:0\n")

        res = run_xm2nes(["--channels=0,1,2,3,4", f"--instruments-map={map_p}", xm_p])
        assert res.returncode == 0, f"Unexpected failure: {res.stderr}"
        # Verify literal initial speed = 7 in song descriptor
        assert ".db 0,7\n" in res.stdout, f"Initial speed not literal 7:\n{res.stdout}"
        # Verify tonal key-off emitted $F1,$F3
        ch0 = extract_pattern_bytes(res.stdout, "keyoff_speed_chn0_ptn0")
        assert ch0 == [8, 0x03, 0xB0, 36, 0xF1, 0xF3], f"Unexpected ch0 bytes: {[hex(x) for x in ch0]}"
        # Verify DMC rows: rows 0..6 active (rows 3 and 6 emit $F3 because lastefftype!=0); row 7 skipped (0x7F)!
        ch4 = extract_pattern_bytes(res.stdout, "keyoff_speed_chn4_ptn0")
        expected_ch4 = [
            8, 0x7F,
            0xC5, 0xF3,
            0xCF, 0xF3,
            0xF2, 0x10, 0xF3,
            0xF3,
            0xC5, 0xF3,
            0xF2, 0x12, 0xF3,
            0xF3,
        ]
        assert ch4 == expected_ch4, f"Unexpected ch4 bytes: {[hex(x) for x in ch4]}"

        # Also verify --output=FILE matches stdout byte-for-byte and writes nothing to stdout
        out_p = os.path.join(td, "out.inc")
        res_f = run_xm2nes(["--channels=0,1,2,3,4", f"--instruments-map={map_p}", f"--output={out_p}", xm_p])
        assert res_f.returncode == 0 and res_f.stdout == ""
        assert open(out_p, "r", encoding="utf-8").read() == res.stdout
    print("PASS test_key_off_and_speed_only_rows")


def test_dmc_boundary_indices() -> None:
    with tempfile.TemporaryDirectory() as td:
        # 1. Valid boundaries: direct mapped 0 and 63, transposed 0 and 63
        map_ok = os.path.join(td, "ok.map")
        open(map_ok, "w", encoding="utf-8").write(
            "source:1 target:0\n"
            "source:2 target:63\n"
            "source:3 target:0 transpose:-48\n"
            "source:4 target:0 transpose:15\n"
        )
        xm_ok = os.path.join(td, "ok.xm")
        open(xm_ok, "wb").write(build_minimal_xm([(8, {
            (0, 4): (48, 1, 0, 0, 0),  # direct 0
            (1, 4): (48, 2, 0, 0, 0),  # direct 63
            (2, 4): (48, 3, 0, 0, 0),  # transposed 48 + (-48) = 0
            (3, 4): (48, 4, 0, 0, 0),  # transposed 48 + 15 = 63
        })]))
        res = run_xm2nes(["--channels=0,1,2,3,4", f"--instruments-map={map_ok}", xm_ok])
        assert res.returncode == 0, f"Valid boundary 0/63 failed: {res.stderr}"
        ch4 = extract_pattern_bytes(res.stdout, "ok_chn4_ptn0")
        assert ch4 == [8, 0x0F, 0, 63, 0, 63], f"Unexpected boundary bytes: {ch4}"

        # 2. Invalid direct target: -1 in map
        map_neg = os.path.join(td, "neg.map")
        open(map_neg, "w", encoding="utf-8").write("source:1 target:-1\n")
        res = run_xm2nes(["--channels=0,1,2,3,4", f"--instruments-map={map_neg}", xm_ok])
        assert res.returncode != 0 and res.stdout == ""

        # 3. Invalid direct target: 64 in map
        map_64 = os.path.join(td, "t64.map")
        open(map_64, "w", encoding="utf-8").write("source:1 target:64\n")
        res = run_xm2nes(["--channels=0,1,2,3,4", f"--instruments-map={map_64}", xm_ok])
        assert res.returncode != 0 and res.stdout == ""

        # 4. Invalid unmapped instrument 65 (default target_instr = 64) on DMC channel 4
        xm_unmapped65 = os.path.join(td, "unmapped65.xm")
        open(xm_unmapped65, "wb").write(build_minimal_xm([(8, {(1, 4): (48, 65, 0, 0, 0)})]))
        res = run_xm2nes(["--channels=0,1,2,3,4", xm_unmapped65])
        assert res.returncode != 0 and res.stdout == ""
        assert "pattern 0" in res.stderr and "row 1" in res.stderr and "channel 4" in res.stderr

        # 5. Invalid transposed index -1 (target 0, transpose -49, note 48 -> -1)
        map_tr_neg = os.path.join(td, "tr_neg.map")
        open(map_tr_neg, "w", encoding="utf-8").write("source:1 target:0 transpose:-49\n")
        xm_tr = os.path.join(td, "tr.xm")
        open(xm_tr, "wb").write(build_minimal_xm([(8, {(6, 4): (48, 1, 0, 0, 0)})]))
        res = run_xm2nes(["--channels=0,1,2,3,4", f"--instruments-map={map_tr_neg}", xm_tr])
        assert res.returncode != 0 and res.stdout == ""
        assert xm_tr in res.stderr and "pattern 0" in res.stderr and "row 6" in res.stderr and "channel 4" in res.stderr and "-1" in res.stderr

        # 6. Invalid transposed index 64 (target 0, transpose 16, note 48 -> 64)
        map_tr_64 = os.path.join(td, "tr_64.map")
        open(map_tr_64, "w", encoding="utf-8").write("source:1 target:0 transpose:16\n")
        res = run_xm2nes(["--channels=0,1,2,3,4", f"--instruments-map={map_tr_64}", xm_tr])
        assert res.returncode != 0 and res.stdout == ""
        assert xm_tr in res.stderr and "pattern 0" in res.stderr and "row 6" in res.stderr and "channel 4" in res.stderr and "64" in res.stderr

        # 7. Unmapped DMC instrument when --instruments-map is supplied
        map_only1 = os.path.join(td, "only1.map")
        open(map_only1, "w", encoding="utf-8").write("source:1 target:0\n")
        xm_unmapped_dmc = os.path.join(td, "unmapped_dmc.xm")
        open(xm_unmapped_dmc, "wb").write(build_minimal_xm([(8, {(3, 4): (48, 2, 0, 0, 0)})]))
        res = run_xm2nes(["--channels=0,1,2,3,4", f"--instruments-map={map_only1}", xm_unmapped_dmc])
        assert res.returncode != 0 and res.stdout == ""
        assert xm_unmapped_dmc in res.stderr and "pattern 0" in res.stderr and "row 3" in res.stderr and "channel 4" in res.stderr and "unmapped" in res.stderr

        # 8. Unmapped tonal instrument when --instruments-map is supplied
        xm_unmapped_tonal = os.path.join(td, "unmapped_tonal.xm")
        open(xm_unmapped_tonal, "wb").write(build_minimal_xm([(8, {(2, 0): (48, 5, 0, 0, 0)})]))
        res = run_xm2nes(["--channels=0,1,2,3,4", f"--instruments-map={map_only1}", xm_unmapped_tonal])
        assert res.returncode != 0 and res.stdout == ""
        assert "pattern 0" in res.stderr and "row 2" in res.stderr and "channel 0" in res.stderr

        # 9. Tonal instrument target boundary: 31 accepted ($F0, $1F), 32 rejected (8-bit *8 table wrap!)
        #    while DMC target 63 remains accepted in the same map.
        map_tonal_31 = os.path.join(td, "tonal_31.map")
        open(map_tonal_31, "w", encoding="utf-8").write("source:1 target:31\nsource:2 target:63\n")
        xm_tonal_31 = os.path.join(td, "tonal_31.xm")
        open(xm_tonal_31, "wb").write(build_minimal_xm([(8, {
            (0, 0): (48, 1, 0, 0, 0),
            (0, 4): (48, 2, 0, 0, 0),
        })]))
        res_t31 = run_xm2nes(["--channels=0,1,2,3,4", f"--instruments-map={map_tonal_31}", xm_tonal_31])
        assert res_t31.returncode == 0, f"Tonal target 31 + DMC target 63 failed: {res_t31.stderr}"
        ch0 = extract_pattern_bytes(res_t31.stdout, "tonal_31_chn0_ptn0")
        assert ch0 == [8, 0x01, 0xF0, 31, 48], f"Unexpected tonal 31 bytes: {ch0}"

        map_tonal_32 = os.path.join(td, "tonal_32.map")
        open(map_tonal_32, "w", encoding="utf-8").write("source:1 target:32\n")
        xm_tonal_32 = os.path.join(td, "tonal_32.xm")
        open(xm_tonal_32, "wb").write(build_minimal_xm([(8, {(4, 0): (48, 1, 0, 0, 0)})]))
        res_t32 = run_xm2nes(["--channels=0,1,2,3,4", f"--instruments-map={map_tonal_32}", xm_tonal_32])
        assert res_t32.returncode != 0 and res_t32.stdout == "", "Expected tonal target 32 to be rejected!"
        assert "pattern 0" in res_t32.stderr and "row 4" in res_t32.stderr and "channel 0" in res_t32.stderr and "32" in res_t32.stderr
    print("PASS test_dmc_boundary_indices")


def test_malformed_and_overflow_map_tokens() -> None:
    with tempfile.TemporaryDirectory() as td:
        xm_p = os.path.join(td, "valid.xm")
        open(xm_p, "wb").write(build_minimal_xm([(8, {(0, 4): (48, 1, 0, 0, 0)})]))

        bad_maps = [
            ("target_alpha", "source:1 target:abc\n"),
            ("target_overflow_u32", "source:1 target:4294967296\n"),
            ("target_overflow_i64", "source:1 target:99999999999999999999999\n"),
            ("target_trailing", "source:1 target:1x\n"),
            ("target_neg", "source:1 target:-1\n"),
            ("target_64", "source:1 target:64\n"),
            ("source_alpha", "source:abc target:0\n"),
            ("source_overflow", "source:4294967296 target:0\n"),
            ("source_trailing", "source:1x target:0\n"),
            ("source_zero", "source:0 target:0\n"),
            ("transpose_alpha", "source:1 target:0 transpose:abc\n"),
            ("transpose_overflow", "source:1 target:0 transpose:4294967296\n"),
            ("transpose_trailing", "source:1 target:0 transpose:1x\n"),
            ("transpose_sign_only", "source:1 target:0 transpose:-\n"),
        ]
        for name, content in bad_maps:
            mp = os.path.join(td, f"{name}.map")
            open(mp, "w", encoding="utf-8").write(content)
            res = run_xm2nes(["--channels=0,1,2,3,4", f"--instruments-map={mp}", xm_p])
            assert res.returncode != 0 and res.stdout == "", (
                f"Map case {name} ({content!r}) should have failed cleanly: rc={res.returncode} out={res.stdout!r} err={res.stderr!r}"
            )

        # Also check stdout write error returns non-zero (closed read-only fd or closed pipe)
        r_fd, w_fd = os.pipe()
        os.close(r_fd)
        res_pipe = subprocess.run(
            [XM2NES, "--channels=0,1,2,3,4", xm_p],
            stdout=w_fd,
            stderr=subprocess.PIPE,
            text=True,
        )
        os.close(w_fd)
        assert res_pipe.returncode != 0, "Expected broken stdout pipe to fail with non-zero exit"
    print("PASS test_malformed_and_overflow_map_tokens")


def test_volume_commands() -> None:
    with tempfile.TemporaryDirectory() as td:
        path = os.path.join(td, "volume.xm")

        def convert(rows, channel=0, previous=None):
            patterns = [rows] if previous is None else [previous, rows]
            xm = build_minimal_xm([
                (len(pattern), {(i, channel): row for i, row in enumerate(pattern)})
                for pattern in patterns
            ])
            with open(path, "wb") as file:
                file.write(xm)
            result = run_xm2nes([path])
            assert result.returncode == 0, result.stderr
            assert "ignoring volume" not in result.stderr, result.stderr
            label = f"volume_chn{channel}_ptn{len(patterns) - 1}"
            return bytes(extract_pattern_bytes(result.stdout, label))

        # 64 must saturate to $DF. A volume-only row must also set its mask bit.
        for ch in range(4):
            assert convert([(44, 1, 0x30, 0, 0), (0, 0, 0x50, 0, 0)], ch) == bytes.fromhex(
                "02 03 D8 B0 2C DF F3")
        for level in range(65):
            assert convert([(44, 0, level + 0x10, 0, 0)]) == bytes(
                (1, 1, 0xD0 + min(15, level >> 2), 44))

        # Repeated absolute values take precedence over the volume column.
        assert convert([(44, 0, 0, 12, 64), (0, 0, 0, 12, 0), (0, 0, 0x50, 12, 0)]) == bytes.fromhex(
            "03 07 E0 DF 2C D0 F3 DF D0 F3")
        blank = (0, 0, 0, 0, 0)
        for kind, param, command in [(10, 4, "E6 04"), (14, 0xC3, "E8 03")]:
            note = (44, 0, 0, kind, param)
            assert convert([blank] * 7 + [note, (0, 0, 0x50, 15, 16)]) == bytes.fromhex(
                f"09 80 {command} 2C 01 DF E0 F2 10 F3")
            # GB pan, global volume and unsupported Exx commands are ignored
            # on NES. They cannot stop the previous slide or cut.
            for ignored, arg in [(8, 0x80), (16, 64), (14, 0x90)]:
                event = (0, 0, 0x50, ignored, arg)
                assert convert([note, event]) == bytes.fromhex(f"02 03 {command} 2C DF E0 F3")
                assert convert([event], previous=[note]) == bytes.fromhex("01 01 DF E0 F3")
            for event, encoded in [((0, 0, 0x50, 0, 0), "DF E0"), ((0, 0, 0, 12, 64), "E0 DF")]:
                assert convert([blank, blank, event, blank], previous=[note]) == bytes.fromhex(
                    f"04 04 {encoded} F3")

        note = (44, 1, 0, 0, 0)
        for event in [(0, 0, 0x50, 0, 0), (0, 0, 0, 12, 64)]:
            assert convert([blank, event], previous=[note]) == bytes.fromhex("02 02 DF F3")
        assert convert([(46, 0, 0, 12, 64)], previous=[note]) == bytes.fromhex("01 01 DF 2E")

        # Preserve pitch slides and NES speed encoding. Never emit volume on DMC.
        assert convert([(44, 0, 0, 1, 16), (0, 0, 0x50, 15, 4)]) == bytes.fromhex(
            "02 03 E1 10 2C DF C4 F3")
        assert convert([(0, 0, 0x50, 0, 0), (48, 1, 0x50, 0, 0)], 4) == bytes.fromhex("02 02 00")
        pair = [(44, 0, 0x50, 4, 0x41), (45, 0, 0x50, 4, 0x42)]
        chunk = bytes.fromhex("DF E4 41 2C DF E4 42 2D")
        assert convert(pair * 125) == b"\xfa" + (b"\xff" + chunk * 4) * 31 + b"\x03" + chunk
    print("PASS test_volume_commands")


def main() -> None:
    if not os.path.isfile(XM2NES):
        raise SystemExit(f"Build xm2nes first: missing {XM2NES}")
    test_malformed_note_rejected()
    test_missing_and_invalid_instrument()
    test_key_off_and_speed_only_rows()
    test_volume_commands()
    test_dmc_boundary_indices()
    test_malformed_and_overflow_map_tokens()
    print("ALL XM2NES VALIDATION TESTS PASSED!")


if __name__ == "__main__":
    main()
