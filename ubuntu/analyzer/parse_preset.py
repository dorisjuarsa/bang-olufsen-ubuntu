#!/usr/bin/env python3
"""Parse and inspect Sound Research SEHDRA Preset.bin files (read-only).

This tool reads the header, section table, graph/routing metadata, and
floating-point DSP parameter blocks inside HP/Sound Research Preset.bin
archives (e.g. SEAPODAT.HDAUDIO.FUNC_01-VEN_10EC-DEV_0287.zip).
"""

from __future__ import annotations

import argparse
import math
import pathlib
import struct
import zipfile
from typing import Iterable


def find_default_seapodat_zip() -> pathlib.Path | None:
    """Auto-detect mounted Windows DriverStore SEAPODAT ALC287 zip if present."""
    for base in (pathlib.Path("/media"), pathlib.Path("/mnt")):
        if not base.exists():
            continue
        for match in base.glob("*/*/Windows/System32/DriverStore/FileRepository/seapo64ext*/SEAPODAT.HDAUDIO.FUNC_01-VEN_10EC-DEV_0287.zip"):
            return match
        for match in base.glob("*/Windows/System32/DriverStore/FileRepository/seapo64ext*/SEAPODAT.HDAUDIO.FUNC_01-VEN_10EC-DEV_0287.zip"):
            return match
    return None


def parse_sehdra_preset(data: bytes) -> dict:
    """Decode top-level SEHDRA Preset.bin container structure."""
    if len(data) < 0x50:
        raise ValueError(f"Preset too small ({len(data)} bytes)")

    magic_hdr = struct.unpack_from("<HH", data, 0x00)
    sha256_or_hash = data[0x04:0x24]

    # Section table at 0x28: pairs of (offset, length) as uint32 LE
    sections = []
    for idx, off in enumerate(range(0x28, 0x48, 8)):
        sec_off, sec_len = struct.unpack_from("<II", data, off)
        sec_bytes = data[sec_off : sec_off + sec_len]
        sections.append(
            {
                "index": idx,
                "offset": sec_off,
                "length": sec_len,
                "data": sec_bytes,
            }
        )

    engine_tag = sections[0]["data"][:6].decode("ascii", errors="replace")

    # Parse Section 1 (0x50..): looks like uint32 tuples (node_id, type/next?)
    sec1_u32 = list(
        struct.unpack_from(f"<{len(sections[1]['data']) // 4}I", sections[1]["data"], 0)
    )

    # Scan Section 3 (main DSP parameter blob) for clean IEEE-754 float32 clusters
    sec3 = sections[3]["data"]
    floats = []
    for off in range(0, len(sec3) - 3, 4):
        val = struct.unpack_from("<f", sec3, off)[0]
        raw_u32 = struct.unpack_from("<I", sec3, off)[0]
        if math.isfinite(val) and raw_u32 not in (0, 0x80000000):
            # Filter out tiny subnormals/integers misread as floats (exponent 0 or tiny)
            exp = (raw_u32 >> 23) & 0xFF
            if 105 <= exp <= 148:  # ~1e-7 .. ~4e6
                floats.append((off, val, raw_u32))

    return {
        "total_size": len(data),
        "header_magic": magic_hdr,
        "hash_hex": sha256_or_hash.hex(),
        "engine_tag": engine_tag,
        "sections": sections,
        "sec1_u32": sec1_u32,
        "sec3_floats": floats,
    }


def extract_frequency_candidates(floats: Iterable[tuple[int, float, int]]) -> list[tuple[int, float]]:
    """Find plausible audio filter frequencies (20 Hz .. 22000 Hz)."""
    out = []
    for off, val, _ in floats:
        if 20.0 <= val <= 22000.0:
            # Prefer clean numbers or typical filter frequencies
            out.append((off, val))
    return out


def inspect_preset(name: str, data: bytes) -> None:
    parsed = parse_sehdra_preset(data)
    print(f"=== {name} ({parsed['total_size']} bytes) ===")
    print(f"  Header magic: {parsed['header_magic']}, Engine tag: {parsed['engine_tag']!r}")
    print(f"  Hash/ID:      {parsed['hash_hex']}")
    for s in parsed["sections"]:
        print(
            f"  Section {s['index']}: offset=0x{s['offset']:04x} len={s['length']:4d} (0x{s['length']:04x})"
        )
    print(f"  Section 1 (u32): {parsed['sec1_u32']}")

    # Inspect Section 2 header/structure
    sec2 = parsed["sections"][2]["data"]
    sec2_u32 = struct.unpack_from(f"<{min(32, len(sec2)//4)}I", sec2, 0)
    print(f"  Section 2 (first u32s): {list(sec2_u32[:20])}")

    # Inspect Section 3 blocks: look for 0x00000000 / tag boundaries and float clusters
    sec3 = parsed["sections"][3]["data"]
    freqs = extract_frequency_candidates(parsed["sec3_floats"])
    print(f"  Section 3 valid float32 count: {len(parsed['sec3_floats'])}")
    print(f"  Audio-range (20..22000) floats ({len(freqs)}):")
    # Print compactly in groups
    for off, val in freqs[:60]:
        print(f"    +0x{off:04x}: {val:10.3f}")
    if len(freqs) > 60:
        print(f"    ... ({len(freqs) - 60} more)")


def main() -> None:
    ap = argparse.ArgumentParser(description="Inspect Sound Research SEHDRA Preset.bin files")
    ap.add_argument("--zip", type=pathlib.Path, default=None, help="Path to SEAPODAT zip")
    ap.add_argument("--profile-id", default="114", help="Profile ID folder inside zip (114 = Zurg LPAP)")
    args = ap.parse_args()

    zip_path = args.zip or find_default_seapodat_zip()
    if zip_path is None or not zip_path.exists():
        raise SystemExit("SEAPODAT zip not found. Pass --zip /path/to/SEAPODAT.*.zip")

    with zipfile.ZipFile(zip_path) as zf:
        targets = [
            f"{args.profile_id}/0/EFX/AnyOutput/AnyContent/Preset.bin",
            f"{args.profile_id}/0/EFX/AnyOutput/Movie/Preset.bin",
            f"{args.profile_id}/0/EFX/AnyOutput/Voice/Preset.bin",
            f"{args.profile_id}/1/EFX/Headphones/AnyContent/Preset.bin",
        ]
        for t in targets:
            if t in zf.namelist():
                inspect_preset(t, zf.read(t))
                print()


if __name__ == "__main__":
    main()
