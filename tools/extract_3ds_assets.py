#!/usr/bin/env python3
"""
Extract retail assets from Serial Experiments Lain PS1 disc images for the New 3DS port.

1. Extracts SLPS_016.03 from discs/Serial Experiments Lain (Japan) (Disc 1).bin (MODE2/2352)
   and verifies its SHA-256.
2. Extracts all 113 embedded arrays listed in config/lain/assets.tsv, verifying each SHA-256:
   - C arrays -> platform/3ds/generated/content/<symbol>.inc
   - Assembly data units (src/*.s) -> platform/3ds/generated/asm_data_3ds.S (GNU ARM syntax)
3. Optionally extracts Disc 1 and Disc 2 data files (--extract-discs) into
   platform/3ds/assets/disc1/ and platform/3ds/assets/disc2/.
"""

import argparse
import csv
import hashlib
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DISC1_JP_BIN = ROOT / "discs" / "Serial Experiments Lain (Japan) (Disc 1).bin"
DISC2_JP_BIN = ROOT / "discs" / "Serial Experiments Lain (Japan) (Disc 2).bin"
DISC1_EN_BIN = ROOT / "discs" / "Lain English v0.3.7 - Disc 1.bin"
DISC2_EN_BIN = ROOT / "discs" / "Lain English v0.3.7 - Disc 2.bin"
DISC1_BIN = DISC1_JP_BIN
DISC2_BIN = DISC2_JP_BIN
ASSETS_TSV = ROOT / "config" / "lain" / "assets.tsv"

GEN_DIR = ROOT / "platform" / "3ds" / "generated"
CONTENT_DIR = GEN_DIR / "content"
ASM_DATA_S = GEN_DIR / "asm_data_3ds.S"
DISC_MAP_H = GEN_DIR / "disc_lba_map.h"
SLPS_OUT = GEN_DIR / "SLPS_016.03"

EXPECTED_SLPS_SHA256 = "33e8e8f8ae7eea1a94d392dc851f639090633bcfb037de164ac5c3a39ef02f95"

SECTOR_SIZE = 2352
MODE2_USER_OFFSET = 24
MODE2_USER_SIZE = 2048

# Symbols in src/*.s that also export a `<Symbol>Flags equ <Symbol>+4` alias
FLAGS_ALIASES = {
    "gHorizonTim",
    "gRingTim",
    "gLevelDigitsTim",
    "gEvenLevelTensTim",
    "gEvenLevelOnesTim",
    "gOddLevelTensTim",
    "gOddLevelOnesTim",
    "gQuadTim",
    "gFlyingCellTim",
    "gCursorHighlightTim",
    "gGateSlabTim",
    "gGateBackdropTim",
}


def read_sector_user(f, lba: int) -> bytes:
    f.seek(lba * SECTOR_SIZE + MODE2_USER_OFFSET)
    return f.read(MODE2_USER_SIZE)


def read_extent_user(f, lba: int, size: int) -> bytes:
    out = bytearray()
    remaining = size
    cur_lba = lba
    while remaining > 0:
        chunk = read_sector_user(f, cur_lba)
        take = min(remaining, MODE2_USER_SIZE)
        out.extend(chunk[:take])
        remaining -= take
        cur_lba += 1
    return bytes(out)


def parse_iso_dir(f, dir_lba: int, dir_size: int) -> dict[str, tuple[int, int, bool]]:
    data = read_extent_user(f, dir_lba, dir_size)
    entries: dict[str, tuple[int, int, bool]] = {}
    pos = 0
    while pos < len(data):
        rec_len = data[pos]
        if rec_len == 0:
            # Advance to next 2048-byte sector boundary
            next_sec = ((pos // MODE2_USER_SIZE) + 1) * MODE2_USER_SIZE
            if next_sec >= len(data):
                break
            pos = next_sec
            continue
        extent_lba = struct.unpack_from("<I", data, pos + 2)[0]
        extent_size = struct.unpack_from("<I", data, pos + 10)[0]
        flags = data[pos + 25]
        name_len = data[pos + 32]
        raw_name = data[pos + 33 : pos + 33 + name_len]
        pos += rec_len
        if raw_name in (b"\x00", b"\x01"):
            continue
        name = raw_name.decode("ascii", errors="replace").split(";")[0]
        is_dir = bool(flags & 0x02)
        entries[name] = (extent_lba, extent_size, is_dir)
    return entries


def find_root_dir(f) -> tuple[int, int]:
    pvd = read_sector_user(f, 16)
    if pvd[0:6] != b"\x01CD001":
        raise RuntimeError("Invalid ISO9660 Primary Volume Descriptor")
    root_lba = struct.unpack_from("<I", pvd, 156 + 2)[0]
    root_size = struct.unpack_from("<I", pvd, 156 + 10)[0]
    return root_lba, root_size


def extract_slps_from_disc1(disc1_path: Path = DISC1_BIN) -> bytes:
    if SLPS_OUT.exists():
        data = SLPS_OUT.read_bytes()
        if hashlib.sha256(data).hexdigest() == EXPECTED_SLPS_SHA256:
            return data

    src_path = disc1_path if disc1_path.exists() else DISC1_JP_BIN
    if not src_path.exists():
        raise FileNotFoundError(f"Disc 1 image not found: {src_path}")

    with src_path.open("rb") as f:
        root_lba, root_size = find_root_dir(f)
        entries = parse_iso_dir(f, root_lba, root_size)
        if "SLPS_016.03" not in entries:
            raise RuntimeError("SLPS_016.03 not found in Disc 1 root directory")
        lba, size, _ = entries["SLPS_016.03"]
        data = read_extent_user(f, lba, size)

    if len(data) >= 618496:
        # Both JP (618,496 B) and EN v0.3.7 (2,000,896 B) contain identical embedded assets.tsv arrays
        if len(data) == 618496:
            sha = hashlib.sha256(data).hexdigest()
            if sha != EXPECTED_SLPS_SHA256:
                raise RuntimeError(f"SLPS_016.03 SHA-256 mismatch: got {sha}, expected {EXPECTED_SLPS_SHA256}")

    GEN_DIR.mkdir(parents=True, exist_ok=True)
    SLPS_OUT.write_bytes(data[:618496])
    print(f"Extracted SLPS_016.03 ({len(data)} bytes)")
    return data


def format_u32_c_inc(blob: bytes) -> str:
    words = struct.unpack(f"<{len(blob) // 4}I", blob)
    lines = []
    for i in range(0, len(words), 8):
        chunk = ", ".join(f"0x{w:08X}U" for w in words[i : i + 8])
        lines.append(f"    {chunk},")
    return "\n".join(lines) + "\n"


def format_u32_gas_lines(blob: bytes) -> list[str]:
    words = struct.unpack(f"<{len(blob) // 4}I", blob)
    lines = []
    for i in range(0, len(words), 8):
        chunk = ", ".join(f"0x{w:08X}" for w in words[i : i + 8])
        lines.append(f"    .4byte {chunk}")
    return lines


def extract_assets(exe: bytes) -> None:
    if exe[:8] != b"PS-X EXE":
        raise RuntimeError("Invalid PS-X EXE header")
    t_addr = struct.unpack_from("<I", exe, 0x18)[0]

    CONTENT_DIR.mkdir(parents=True, exist_ok=True)

    asm_blocks: list[str] = [
        "/* Auto-generated by tools/extract_3ds_assets.py — do not edit. */",
        "    .section .data",
        "",
    ]

    c_count = 0
    asm_count = 0

    with ASSETS_TSV.open("r", encoding="utf-8") as f:
        lines = (line for line in f if line.strip() and not line.lstrip().startswith("#"))
        reader = csv.DictReader(lines, delimiter="\t")
        for row in reader:
            inc_rel = row["include"]  # e.g. content/gLabelBandTmd.inc
            symbol = row["symbol"]
            addr = int(row["address"], 16)
            size = int(row["size"])
            expected_sha = row["sha256"].strip()
            layout = row["layout"].strip()

            file_off = addr - t_addr + 0x800
            blob = exe[file_off : file_off + size]
            if len(blob) != size:
                raise RuntimeError(f"Short read for {symbol}: {len(blob)} != {size}")

            actual_sha = hashlib.sha256(blob).hexdigest()
            if actual_sha != expected_sha:
                raise RuntimeError(
                    f"SHA-256 mismatch for {symbol}: got {actual_sha}, expected {expected_sha}"
                )

            if layout == "u32 little-endian":
                out_path = GEN_DIR / inc_rel
                out_path.parent.mkdir(parents=True, exist_ok=True)
                out_path.write_text(format_u32_c_inc(blob), encoding="utf-8")
                c_count += 1
            elif layout == "asm_psx u32 little-endian":
                asm_blocks.append(f"    .balign 4")
                asm_blocks.append(f"    .global {symbol}")
                asm_blocks.append(f"{symbol}:")
                asm_blocks.extend(format_u32_gas_lines(blob))
                if symbol in FLAGS_ALIASES:
                    alias = f"{symbol}Flags"
                    asm_blocks.append(f"    .global {alias}")
                    asm_blocks.append(f"    .equ {alias}, {symbol} + 4")
                asm_blocks.append("")
                asm_count += 1
            else:
                raise RuntimeError(f"Unknown layout {layout!r} for {symbol}")

    # Append kana_data.s lookup tables (pure ASCII, not in assets.tsv)
    asm_blocks.extend(
        [
            "/* From src/kana_data.s */",
            "    .balign 4",
            "    .global gRomajiVowels",
            "gRomajiVowels:",
            '    .ascii "AIUEO\\0\\0\\0"',
            "    .global gRomajiConsonants",
            "gRomajiConsonants:",
            '    .ascii "KSTNHM\\0\\0"',
            "    .global gRomajiYVowels",
            "gRomajiYVowels:",
            '    .ascii "AUO\\0"',
            "    .global gRomajiVoicedConsonants",
            "gRomajiVoicedConsonants:",
            '    .ascii "GZDBP\\0\\0\\0"',
            "",
        ]
    )

    ASM_DATA_S.write_text("\n".join(asm_blocks), encoding="utf-8")
    print(
        f"Verified & wrote {c_count} C .inc files and {asm_count} ASM data symbols "
        f"(+4 kana tables) -> {ASM_DATA_S.relative_to(ROOT)}"
    )


def extract_disc_tree(bin_path: Path, out_dir: Path) -> None:
    if not bin_path.exists():
        print(f"Skipping missing disc image: {bin_path}")
        return

    print(f"Extracting disc image {bin_path.name} -> {out_dir.relative_to(ROOT)} ...")
    out_dir.mkdir(parents=True, exist_ok=True)

    with bin_path.open("rb") as f:
        root_lba, root_size = find_root_dir(f)

        def walk(dir_lba: int, dir_size: int, target: Path) -> None:
            entries = parse_iso_dir(f, dir_lba, dir_size)
            for name, (lba, size, is_dir) in entries.items():
                dest = target / name
                if is_dir:
                    dest.mkdir(parents=True, exist_ok=True)
                    walk(lba, size, dest)
                else:
                    # Keep raw 2352-byte sectors for .STR/.XA streams; 2048-byte user data otherwise
                    if name.upper().endswith((".STR", ".XA")):
                        sector_count = (size + MODE2_USER_SIZE - 1) // MODE2_USER_SIZE
                        f.seek(lba * SECTOR_SIZE)
                        dest.write_bytes(f.read(sector_count * SECTOR_SIZE))
                    else:
                        dest.write_bytes(read_extent_user(f, lba, size))

        walk(root_lba, root_size, out_dir)
    print(f"Finished extracting {bin_path.name}")


def collect_disc_entries(bin_path: Path) -> list[tuple[int, int, bool, str]]:
    if not bin_path.exists():
        return []
    items: list[tuple[int, int, bool, str]] = []
    with bin_path.open("rb") as f:
        root_lba, root_size = find_root_dir(f)

        def walk(dir_lba: int, dir_size: int, prefix: str) -> None:
            entries = parse_iso_dir(f, dir_lba, dir_size)
            for name, (lba, size, is_dir) in entries.items():
                rel = f"{prefix}/{name}" if prefix else name
                if is_dir:
                    walk(lba, size, rel)
                else:
                    sec_cnt = (size + MODE2_USER_SIZE - 1) // MODE2_USER_SIZE
                    is_raw = name.upper().endswith((".STR", ".XA"))
                    items.append((lba, sec_cnt, is_raw, rel))

        walk(root_lba, root_size, "")
    items.sort(key=lambda x: x[0])
    return items


def generate_disc_lba_map() -> None:
    d1 = collect_disc_entries(DISC1_BIN)
    d2 = collect_disc_entries(DISC2_BIN)
    lines = [
        "/* Auto-generated by tools/extract_3ds_assets.py — do not edit. */",
        "#ifndef DISC_LBA_MAP_H",
        "#define DISC_LBA_MAP_H",
        "",
        "typedef struct {",
        "    int start_lba;",
        "    int sector_count;",
        "    int is_raw_2352;",
        "    const char *rel_path;",
        "} DiscLbaEntry;",
        "",
        "static const DiscLbaEntry kDisc1LbaMap[] = {",
    ]
    for lba, cnt, raw, rel in d1:
        lines.append(f'    {{ {lba}, {cnt}, {1 if raw else 0}, "{rel}" }},')
    lines.extend([
        "};",
        "",
        "static const DiscLbaEntry kDisc2LbaMap[] = {",
    ])
    for lba, cnt, raw, rel in d2:
        lines.append(f'    {{ {lba}, {cnt}, {1 if raw else 0}, "{rel}" }},')
    lines.extend([
        "};",
        "",
        "#endif",
        "",
    ])
    DISC_MAP_H.write_text("\n".join(lines), encoding="utf-8")
    print(f"Generated {DISC_MAP_H.relative_to(ROOT)} (Disc 1: {len(d1)} files, Disc 2: {len(d2)} files)")


def extract_en_subtitles(disc1_en: Path, disc2_en: Path, out_path: Path) -> None:
    if not disc1_en.exists() or not disc2_en.exists():
        raise FileNotFoundError("English Disc 1 and Disc 2 images are required for --extract-en-subs")

    num_tracks = 734
    with disc1_en.open("rb") as f1, disc2_en.open("rb") as f2:
        root_lba, root_size = find_root_dir(f1)
        entries = parse_iso_dir(f1, root_lba, root_size)
        lba, size, _ = entries["SLPS_016.03"]
        en_slps = read_extent_user(f1, lba, size)
        flags_off = 0x801F5E30 - 0x80010000 + 0x800
        flags = en_slps[flags_off : flags_off + num_tracks]

        records: list[bytes | None] = [None] * num_tracks
        for tid in range(num_tracks):
            if not flags[tid]:
                continue
            for f, base_lba in ((f1, 0x3CC76), (f2, 0x4DB13)):
                buf = bytearray(read_extent_user(f, base_lba + tid * 3, 6144))
                magic, trk, cnt, total_sz = struct.unpack_from("<IHHI", buf, 0)
                if magic == 0x3242534C and trk == tid and 1 <= cnt <= 128 and 16 + cnt * 12 <= total_sz <= 6144:
                    # Convert absolute PS1 RAM pointers (0x801F6300 + off) into record-relative offsets
                    for c in range(cnt):
                        ptr_off = 16 + c * 12 + 8
                        raw_ptr = struct.unpack_from("<I", buf, ptr_off)[0]
                        rel_off = raw_ptr - 0x801F6300 if raw_ptr >= 0x801F6300 else raw_ptr
                        struct.pack_into("<I", buf, ptr_off, rel_off)
                    records[tid] = bytes(buf[:total_sz])
                    break

    header_size = 8 + num_tracks * 8
    cursor = header_size
    index_bytes = bytearray()
    blob_bytes = bytearray()
    active_count = 0
    for rec in records:
        if rec is None:
            index_bytes.extend(struct.pack("<II", 0, 0))
        else:
            index_bytes.extend(struct.pack("<II", cursor, len(rec)))
            blob_bytes.extend(rec)
            cursor += len(rec)
            active_count += 1

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_bytes = struct.pack("<II", 0x5042534C, num_tracks) + bytes(index_bytes) + bytes(blob_bytes)
    out_path.write_bytes(out_bytes)
    print(f"Extracted {active_count} English subtitle tracks -> {out_path.relative_to(ROOT)} ({len(out_bytes)} bytes)")


def main() -> int:
    parser = argparse.ArgumentParser(description="Extract Lain assets for New 3DS port.")
    parser.add_argument(
        "--lang",
        choices=["jp", "en"],
        default="jp",
        help="Disc edition to use for disc extraction (jp or en, default: jp)",
    )
    parser.add_argument(
        "--extract-discs",
        action="store_true",
        help="Also extract Disc 1 and Disc 2 files into platform/3ds/assets/disc{1,2}/",
    )
    parser.add_argument(
        "--extract-en-subs",
        action="store_true",
        help="Extract English v0.3.7 XA/voice subtitle table into platform/3ds/assets/en_subs.bin",
    )
    args = parser.parse_args()

    disc1 = DISC1_EN_BIN if args.lang == "en" else DISC1_JP_BIN
    disc2 = DISC2_EN_BIN if args.lang == "en" else DISC2_JP_BIN

    exe = extract_slps_from_disc1(disc1)
    extract_assets(exe)
    generate_disc_lba_map()

    if args.extract_discs:
        assets_dir = ROOT / "platform" / "3ds" / "assets"
        extract_disc_tree(disc1, assets_dir / "disc1")
        extract_disc_tree(disc2, assets_dir / "disc2")

    if args.extract_en_subs or (args.lang == "en" and args.extract_discs):
        extract_en_subtitles(DISC1_EN_BIN, DISC2_EN_BIN, ROOT / "platform" / "3ds" / "assets" / "en_subs.bin")

    return 0


if __name__ == "__main__":
    sys.exit(main())
