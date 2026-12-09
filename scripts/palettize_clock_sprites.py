#!/usr/bin/env python3
"""Lossless 4-bpp PROGMEM palettizer & bit-exact verifier for active clock sprites.

Converts 16-bpp RGB565 / 8-bpp indexed clock sprite tables with <= 16 unique colors
into 4-bpp linearly packed PROGMEM arrays (high nibble = even pixel index, low nibble =
odd pixel index; palette index 0 = transparent mask 0x000E / 0x0000).

Zero SRAM decompression buffer, zero heap allocation on Core 1, O(1) pixel access.
"""

import argparse
import pathlib
import re
import subprocess
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
CLOCKS_DIR = REPO_ROOT / "src" / "engines" / "clocks"

TOKEN_MAP_MARIO = {
    "_MASK": 0x000E,
    "SKY_COLOR": 0x000E,
    "M_RED": 0xF801,
    "M_SKIN": 0xFD28,
    "M_SHOES": 0xC300,
    "M_SHIRT": 0x7BCF,
    "M_HAIR": 0x0000,
}

MARIO_SCENE_PAL = [
    0x000E,  # 0: _MASK / SKY_COLOR
    0x0000,
    0x0540,
    0x0560,
    0x3DFF,
    0x9A40,
    0xBFE3,
    0xE2C2,
    0xE4E4,
    0xF6B6,
    0xFD08,
    0xFFE0,
    0xFFFF,
]

MARIO_HERO_PAL = [
    0x000E,  # 0: _MASK
    0x0000,  # 1: M_HAIR
    0xF801,  # 2: M_RED
    0xFD28,  # 3: M_SKIN
    0xC300,  # 4: M_SHOES
    0x7BCF,  # 5: M_SHIRT
]

MEGAMAN_PAL = [
    0x000E,  # 0: MASK
    0x0000,
    0x039D,
    0x075B,
    0x10C4,
    0x18E5,
    0x2988,
    0x31EA,
    0x39E7,
    0x5394,
    0x7CB7,
    0xFCC7,
    0xFF00,
    0xFF34,
    0xFFFF,
]

SONIC_RING_PAL = [
    0x000E,  # 0: MASK
    0xF580,
    0xF79E,
    0xF780,
    0x89C0,
    0xBB40,
]


def fnv1a64_pixels(pixels_u16, transparent_flags):
    """Deterministic FNV-1a 64-bit hash over (is_transparent, rgb565_if_opaque) per pixel."""
    h = 0xCBF29CE484222325
    prime = 0x100000001B3
    mask64 = 0xFFFFFFFFFFFFFFFF
    for col, is_trans in zip(pixels_u16, transparent_flags):
        v = 0xFFFF000E if is_trans else (col & 0xFFFF)
        for shift in (0, 8, 16, 24):
            h ^= (v >> shift) & 0xFF
            h = (h * prime) & mask64
    return h


def parse_c_array(text, name, token_map=None):
    token_map = token_map or {}
    pat = re.compile(
        r"static\s+const\s+(?:uint16_t|uint8_t|unsigned\s+short)\s+"
        + re.escape(name)
        + r"\s*\[\s*(\d*)\s*\]\s*(?:PROGMEM\s*)?=\s*\{([^}]+)\};",
        re.S,
    )
    m = pat.search(text)
    if not m:
        raise KeyError(f"Array {name} not found")
    decl_size_s, body = m.groups()
    body_clean = re.sub(r"//[^\n]*", "", body)
    vals = []
    for tok in body_clean.replace("\n", " ").replace("\t", " ").split(","):
        tok = tok.strip()
        if not tok:
            continue
        if tok in token_map:
            vals.append(token_map[tok])
        elif tok in ("_MASK", "MASK", "SKY_COLOR"):
            vals.append(0x000E)
        else:
            vals.append(int(tok, 0))
    if decl_size_s:
        decl_size = int(decl_size_s)
        if len(vals) > decl_size:
            raise ValueError(f"{name}: {len(vals)} > {decl_size}")
        if len(vals) < decl_size:
            vals.extend([0] * (decl_size - len(vals)))
    return vals


def pack_4bpp(indices):
    if any(i < 0 or i > 15 for i in indices):
        raise ValueError(f"Index out of 4-bpp range [0..15]: max={max(indices)}")
    out = []
    n = len(indices)
    for i in range(0, n, 2):
        hi = indices[i] & 0x0F
        lo = (indices[i + 1] & 0x0F) if (i + 1 < n) else 0
        out.append((hi << 4) | lo)
    return out


def unpack_4bpp(packed, count):
    out = []
    for i in range(count):
        b = packed[i >> 1]
        out.append((b & 0x0F) if (i & 1) else ((b >> 4) & 0x0F))
    return out


def format_u8_array(name, packed, progmem=True, cols=16):
    pm = " PROGMEM" if progmem else ""
    lines = [f"static const uint8_t {name}[{len(packed)}]{pm} = {{"]
    for i in range(0, len(packed), cols):
        chunk = packed[i : i + cols]
        lines.append("    " + ", ".join(f"0x{b:02X}" for b in chunk) + ",")
    lines.append("};")
    return "\n".join(lines)


def format_u16_array(name, vals, progmem=True):
    pm = " PROGMEM" if progmem else ""
    inner = ", ".join(f"0x{v:04X}" for v in vals)
    return f"static const uint16_t {name}[{len(vals)}]{pm} = {{\n    {inner}\n}};"


def git_head_text(rel_path):
    res = subprocess.run(
        ["git", "show", f"HEAD:{rel_path}"],
        cwd=REPO_ROOT,
        check=True,
        capture_output=True,
        text=True,
    )
    return res.stdout


def convert_all(write_files=False):
    mario_src = git_head_text("src/engines/clocks/MarioAssets.h")
    mario_cpp_src = git_head_text("src/engines/clocks/MarioClock.cpp")
    megaman_src = git_head_text("src/engines/clocks/MegamanAssets.h")
    castle_src = git_head_text("src/engines/clocks/CastlevaniaAssets.h")
    sonic_src = git_head_text("src/engines/clocks/SonicAssets.h")

    hashes = {}
    bytes_before = 0
    bytes_after = 0

    # --- 1. MARIO ---
    mario_scene_map = {c: i for i, c in enumerate(MARIO_SCENE_PAL)}
    mario_hero_map = {c: i for i, c in enumerate(MARIO_HERO_PAL)}

    mario_scene_sprites = [
        ("BLOCK", 19, 19, mario_src),
        ("BLOCK_14X14", 14, 14, mario_cpp_src),
        ("BUSH", 21, 9, mario_src),
        ("CLOUD1", 13, 12, mario_src),
        ("CLOUD2", 13, 12, mario_src),
        ("CLOUD_FULL", 19, 12, mario_src),
        ("GROUND", 8, 8, mario_src),
        ("HILL", 20, 22, mario_src),
        ("KOOPA_WALK1", 16, 24, mario_src),
        ("KOOPA_WALK2", 16, 24, mario_src),
        ("KOOPA_SHELL", 16, 15, mario_src),
        ("GOLD_COIN", 8, 8, mario_src),
    ]
    mario_hero_sprites = [
        ("MARIO_IDLE", 13, 16, mario_src),
        ("MARIO_JUMP", 17, 16, mario_src),
        ("MARIO_RUN1", 13, 16, mario_src),
        ("MARIO_RUN2", 15, 16, mario_src),
        ("MARIO_RUN3", 11, 16, mario_src),
    ]

    mario_packed_arrays = {}
    for name, w, h, src in mario_scene_sprites:
        orig = parse_c_array(src, name, TOKEN_MAP_MARIO)
        assert len(orig) == w * h, f"{name}: {len(orig)} != {w*h}"
        idxs = [mario_scene_map[c] for c in orig]
        packed = pack_4bpp(idxs)
        unpacked = unpack_4bpp(packed, w * h)
        # Verify BOTH transparent=False (exact u16 match including 0x000E) AND transparent=True
        for p_i, orig_c in enumerate(orig):
            u_idx = unpacked[p_i]
            assert MARIO_SCENE_PAL[u_idx] == orig_c, f"{name}[{p_i}] mismatch"
            assert (u_idx == 0) == (orig_c == 0x000E), f"{name}[{p_i}] mask mismatch"
        hashes[f"Mario::{name}"] = fnv1a64_pixels(orig, [c == 0x000E for c in orig])
        if name == "BLOCK" or name == "GROUND":
            hashes[f"Mario::{name}_OPAQUE"] = fnv1a64_pixels(orig, [False] * len(orig))
        mario_packed_arrays[name] = packed
        bytes_before += len(orig) * 2
        bytes_after += len(packed)

    for name, w, h, src in mario_hero_sprites:
        orig = parse_c_array(src, name, TOKEN_MAP_MARIO)
        assert len(orig) == w * h, f"{name}: {len(orig)} != {w*h}"
        idxs = [mario_hero_map[c] for c in orig]
        packed = pack_4bpp(idxs)
        unpacked = unpack_4bpp(packed, w * h)
        for p_i, orig_c in enumerate(orig):
            u_idx = unpacked[p_i]
            assert MARIO_HERO_PAL[u_idx] == orig_c, f"{name}[{p_i}] mismatch"
            assert (u_idx == 0) == (orig_c == 0x000E), f"{name}[{p_i}] mask mismatch"
        hashes[f"Mario::{name}"] = fnv1a64_pixels(orig, [c == 0x000E for c in orig])
        mario_packed_arrays[name] = packed
        bytes_before += len(orig) * 2
        bytes_after += len(packed)

    bytes_after += (len(MARIO_SCENE_PAL) + len(MARIO_HERO_PAL)) * 2

    # --- 2. MEGAMAN ---
    mm_map = {c: i for i, c in enumerate(MEGAMAN_PAL)}
    mm_sprites = [
        ("MEGAMAN_IDLE", 21, 24),
        ("MEGAMAN_BLINK", 21, 24),
        ("MEGAMAN_RUN1", 24, 22),
        ("MEGAMAN_RUN2", 21, 22),
        ("MEGAMAN_RUN_PASS1", 21, 24),
        ("MEGAMAN_RUN_PASS2", 21, 24),
        ("MEGAMAN_SHOOT", 31, 24),
        ("MEGAMAN_JUMP", 26, 28),
        ("MEGAMAN_JUMP_SHOOT", 29, 30),
        ("BUSTER_BULLET", 8, 6),
        ("HIT_SPARK", 12, 12),
        ("METOOL_SLEEP", 16, 13),
        ("METOOL_PEEK", 16, 13),
        ("GROUND_TILE", 8, 8),
    ]
    mm_packed_arrays = {}
    for name, w, h in mm_sprites:
        orig = parse_c_array(megaman_src, name)
        assert len(orig) == w * h, f"{name}: {len(orig)} != {w*h}"
        idxs = [mm_map[c] for c in orig]
        packed = pack_4bpp(idxs)
        unpacked = unpack_4bpp(packed, w * h)
        for p_i, orig_c in enumerate(orig):
            u_idx = unpacked[p_i]
            assert MEGAMAN_PAL[u_idx] == orig_c, f"{name}[{p_i}] mismatch"
            assert (u_idx == 0) == (orig_c == 0x000E), f"{name}[{p_i}] mask mismatch"
        hashes[f"Megaman::{name}"] = fnv1a64_pixels(orig, [c == 0x000E for c in orig])
        mm_packed_arrays[name] = packed
        bytes_before += len(orig) * 2
        bytes_after += len(packed)
    bytes_after += len(MEGAMAN_PAL) * 2

    # --- 3. CASTLEVANIA ---
    cv_sprites = [
        ("SIMON_WALK_0_PIXELS", "SIMON_IDLE_PAL", 16, 30),
        ("SIMON_WALK_1_PIXELS", "SIMON_IDLE_PAL", 16, 30),
        ("SIMON_WALK_2_PIXELS", "SIMON_IDLE_PAL", 16, 30),
        ("SIMON_WHIP_WINDUP_PIXELS", "SIMON_IDLE_PAL", 24, 30),
        ("SIMON_WHIP_STRIKE_PIXELS", "SIMON_IDLE_PAL", 20, 30),
        ("WHIP_EXTENDED_PIXELS", "SIMON_IDLE_PAL", 40, 6),
        ("BAT_F0_PIXELS", "BAT_F0_PAL", 16, 10),
        ("BAT_F1_PIXELS", "BAT_F1_PAL", 16, 10),
        ("FLAME_F0_PIXELS", "FLAME_F0_PAL", 8, 10),
        ("FLAME_F1_PIXELS", "FLAME_F1_PAL", 8, 10),
        ("FLAME_F2_PIXELS", "FLAME_F2_PAL", 8, 10),
        ("SIMON_STAIR_BACK_0_PIXELS", "SIMON_STAIR_BACK_0_PAL", 17, 32),
        ("SIMON_STAIR_BACK_1_PIXELS", "SIMON_STAIR_BACK_1_PAL", 18, 32),
    ]
    cv_packed_arrays = {}
    for pix_name, pal_name, w, h in cv_sprites:
        pal = parse_c_array(castle_src, pal_name)
        orig_idx = parse_c_array(castle_src, pix_name)
        assert len(orig_idx) == w * h, f"{pix_name}: {len(orig_idx)} != {w*h}"
        packed = pack_4bpp(orig_idx)
        unpacked = unpack_4bpp(packed, w * h)
        assert unpacked == orig_idx, f"{pix_name} index mismatch"
        orig_colors = [pal[i] for i in orig_idx]
        orig_trans = [i == 0 for i in orig_idx]
        hashes[f"Castlevania::{pix_name}"] = fnv1a64_pixels(orig_colors, orig_trans)
        cv_packed_arrays[pix_name] = packed
        bytes_before += len(orig_idx)
        bytes_after += len(packed)

    # --- 4. SONIC (4-bpp rings + item box) ---
    sonic_ring_map = {c: i for i, c in enumerate(SONIC_RING_PAL)}
    sonic_packed_arrays = {}
    for frame_i in range(4):
        pal_name = f"SONIC_RING_F{frame_i}_PAL"
        pix_name = f"SONIC_RING_F{frame_i}_PIXELS"
        old_pal = parse_c_array(sonic_src, pal_name)
        old_idx = parse_c_array(sonic_src, pix_name)
        assert len(old_idx) == 256
        orig_colors = [old_pal[i] for i in old_idx]
        orig_trans = [i == 0 for i in old_idx]
        remapped_idx = [0 if i == 0 else sonic_ring_map[old_pal[i]] for i in old_idx]
        packed = pack_4bpp(remapped_idx)
        unpacked = unpack_4bpp(packed, 256)
        for p_i in range(256):
            u_idx = unpacked[p_i]
            assert (u_idx == 0) == orig_trans[p_i]
            if u_idx != 0:
                assert SONIC_RING_PAL[u_idx] == orig_colors[p_i]
        hashes[f"Sonic::{pix_name}"] = fnv1a64_pixels(orig_colors, orig_trans)
        sonic_packed_arrays[pix_name] = packed
        bytes_before += len(old_idx) + len(old_pal) * 2
        bytes_after += len(packed)
    bytes_after += len(SONIC_RING_PAL) * 2

    # SONIC_ITEM_BOX (13 colors <= 16 -> 4-bpp on S3)
    ibox_pal = parse_c_array(sonic_src, "SONIC_ITEM_BOX_PAL")
    ibox_idx = parse_c_array(sonic_src, "SONIC_ITEM_BOX_PIXELS")
    assert len(ibox_idx) == 1024 and len(ibox_pal) <= 16
    ibox_packed = pack_4bpp(ibox_idx)
    assert unpack_4bpp(ibox_packed, 1024) == ibox_idx
    hashes["Sonic::SONIC_ITEM_BOX_PIXELS"] = fnv1a64_pixels(
        [ibox_pal[i] for i in ibox_idx], [i == 0 for i in ibox_idx]
    )
    sonic_packed_arrays["SONIC_ITEM_BOX_PIXELS"] = ibox_packed
    bytes_before += len(ibox_idx)
    bytes_after += len(ibox_packed)

    print(
        f"[palettize_clock_sprites] Verified 100% bit-exact across {len(hashes)} sprites: "
        f"{bytes_before} B -> {bytes_after} B (saved {bytes_before - bytes_after} B)"
    )

    if write_files:
        _write_mario_assets(mario_packed_arrays)
        _write_megaman_assets(megaman_src, mm_packed_arrays)
        _write_castlevania_assets(castle_src, cv_packed_arrays)
        _write_sonic_assets(sonic_src, sonic_packed_arrays)

    return hashes


def _write_mario_assets(packed_map):
    lines = [
        "#ifndef MARIOASSETS_H",
        "#define MARIOASSETS_H",
        "",
        "#include <Arduino.h>",
        "",
        "/**",
        " * Artwork for the Mario clock face (lossless 4-bpp PROGMEM palettized, zero SRAM).",
        " *",
        " * Derived from the Clockwise clockface \"cw-cf-0x01\" by Jonathas Amaral Barbosa (@jnthas, MIT)",
        " * plus NES Super Mario Bros small-Mario walk cycle, Koopa Troopa, and Gold Coin.",
        " * Sizes: BLOCK 19x19, BLOCK_14X14 14x14, BUSH 21x9, CLOUD1/CLOUD2 13x12, CLOUD_FULL 19x12,",
        " * GROUND 8x8 tile, HILL 20x22, MARIO_IDLE 13x16, MARIO_JUMP 17x16, MARIO_RUN1..3 (13/15/11)x16,",
        " * KOOPA_WALK1..2 16x24, KOOPA_SHELL 16x15, GOLD_COIN 8x8.",
        " */",
        "",
        "static const uint16_t SKY_COLOR = 0x000E;",
        "static const uint16_t _MASK = SKY_COLOR;",
        "",
        format_u16_array("MARIO_SCENE_PAL", MARIO_SCENE_PAL, progmem=True),
        "",
        format_u16_array("MARIO_HERO_PAL", MARIO_HERO_PAL, progmem=True),
        "",
    ]
    scene_order = [
        "BLOCK",
        "BLOCK_14X14",
        "BUSH",
        "CLOUD1",
        "CLOUD2",
        "CLOUD_FULL",
        "GROUND",
        "HILL",
    ]
    for name in scene_order:
        lines.append(format_u8_array(name, packed_map[name], progmem=True))
        lines.append("")

    hero_order = ["MARIO_IDLE", "MARIO_JUMP", "MARIO_RUN1", "MARIO_RUN2", "MARIO_RUN3"]
    for name in hero_order:
        lines.append(format_u8_array(name, packed_map[name], progmem=True))
        lines.append("")

    lines.extend(
        [
            "static const uint8_t* const MARIO_RUN[3] = { MARIO_RUN1, MARIO_RUN2, MARIO_RUN3 };",
            "static const uint8_t MARIO_RUN_W[3] = { 13, 15, 11 };",
            "static const uint8_t MARIO_RUN_LEFT[3] = { 2, 0, 3 };",
            "",
            "constexpr int KOOPA_W = 16;",
            "constexpr int KOOPA_H = 24;",
            format_u8_array("KOOPA_WALK1", packed_map["KOOPA_WALK1"], progmem=True),
            "",
            format_u8_array("KOOPA_WALK2", packed_map["KOOPA_WALK2"], progmem=True),
            "",
            "static const uint8_t* const KOOPA_WALK[2] = { KOOPA_WALK1, KOOPA_WALK2 };",
            "",
            "constexpr int KOOPA_SHELL_W = 16;",
            "constexpr int KOOPA_SHELL_H = 15;",
            format_u8_array("KOOPA_SHELL", packed_map["KOOPA_SHELL"], progmem=True),
            "",
            format_u8_array("GOLD_COIN", packed_map["GOLD_COIN"], progmem=True),
            "",
            "#endif // MARIOASSETS_H",
            "",
        ]
    )
    (CLOCKS_DIR / "MarioAssets.h").write_text("\n".join(lines), encoding="utf-8")


def _write_megaman_assets(orig_text, packed_map):
    out = orig_text
    # Insert MEGAMAN_PAL right after constexpr uint16_t MASK = 0x000E;
    pal_decl = format_u16_array("MEGAMAN_PAL", MEGAMAN_PAL, progmem=True)
    out = out.replace(
        "constexpr uint16_t MASK = 0x000E;",
        "constexpr uint16_t MASK = 0x000E;\n\n" + pal_decl,
        1,
    )
    for name, packed in packed_map.items():
        pat = re.compile(
            r"static\s+const\s+uint16_t\s+"
            + re.escape(name)
            + r"\s*\[\s*\d+\s*\]\s*(?:PROGMEM\s*)?=\s*\{[^}]+\};",
            re.S,
        )
        repl = format_u8_array(name, packed, progmem=True)
        out, n = pat.subn(repl, out, count=1)
        assert n == 1, f"Failed to replace {name} in MegamanAssets.h"
    (CLOCKS_DIR / "MegamanAssets.h").write_text(out, encoding="utf-8")


def _write_castlevania_assets(orig_text, packed_map):
    out = orig_text
    for name, packed in packed_map.items():
        pat = re.compile(
            r"static\s+const\s+uint8_t\s+"
            + re.escape(name)
            + r"\s*\[\s*\d+\s*\]\s*(?:PROGMEM\s*)?=\s*\{[^}]+\};",
            re.S,
        )
        repl = format_u8_array(name, packed, progmem=True)
        out, n = pat.subn(repl, out, count=1)
        assert n == 1, f"Failed to replace {name} in CastlevaniaAssets.h"
    (CLOCKS_DIR / "CastlevaniaAssets.h").write_text(out, encoding="utf-8")


def _write_sonic_assets(orig_text, packed_map):
    out = orig_text
    # Replace SONIC_ITEM_BOX_PIXELS with 4-bpp packed array
    pat_ibox = re.compile(
        r"static\s+const\s+uint8_t\s+SONIC_ITEM_BOX_PIXELS\s*\[\s*\d+\s*\]\s*(?:PROGMEM\s*)?=\s*\{[^}]+\};",
        re.S,
    )
    out, n = pat_ibox.subn(
        format_u8_array("SONIC_ITEM_BOX_PIXELS", packed_map["SONIC_ITEM_BOX_PIXELS"], progmem=True),
        out,
        count=1,
    )
    assert n == 1

    # Replace SONIC_RING_F0..F3 block (from constexpr int SONIC_RING_F0_W to SONIC_RING_PIXELS[4])
    ring_block_pat = re.compile(
        r"constexpr\s+int\s+SONIC_RING_F0_W\s*=.*?static\s+const\s+uint8_t\*\s+const\s+SONIC_RING_PIXELS\[4\]\s*=\s*\{[^}]+\};",
        re.S,
    )
    ring_lines = [
        "constexpr int SONIC_RING_W = 16;",
        "constexpr int SONIC_RING_H = 16;",
        format_u16_array("SONIC_RING_PAL", SONIC_RING_PAL, progmem=True),
    ]
    for i in range(4):
        ring_lines.append(f"constexpr int SONIC_RING_F{i}_W = 16;")
        ring_lines.append(f"constexpr int SONIC_RING_F{i}_H = 16;")
        ring_lines.append(
            format_u8_array(f"SONIC_RING_F{i}_PIXELS", packed_map[f"SONIC_RING_F{i}_PIXELS"], progmem=True)
        )
    ring_lines.append(
        "static const uint8_t* const SONIC_RING_PIXELS[4] = {\n"
        "    SONIC_RING_F0_PIXELS, SONIC_RING_F1_PIXELS, SONIC_RING_F2_PIXELS, SONIC_RING_F3_PIXELS\n"
        "};"
    )
    out, n = ring_block_pat.subn("\n".join(ring_lines), out, count=1)
    assert n == 1
    (CLOCKS_DIR / "SonicAssets.h").write_text(out, encoding="utf-8")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", action="store_true", help="Write converted 4-bpp PROGMEM headers")
    ap.add_argument("--print-hashes", action="store_true", help="Print FNV-1a 64-bit hashes for C++ tests")
    args = ap.parse_args()
    hashes = convert_all(write_files=args.write)
    if args.print_hashes:
        for k, v in sorted(hashes.items()):
            print(f"  {k:40s} = 0x{v:016X}ULL")


if __name__ == "__main__":
    sys.exit(main())
