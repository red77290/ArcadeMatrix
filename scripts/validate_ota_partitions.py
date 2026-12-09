#!/usr/bin/env python3
"""
scripts/validate_ota_partitions.py
Static & post-build Dual-OTA partition, Flash budget, and Bluetooth-exclusion guardrail
for ArcadeMatrix (ESP32 & ESP32-S3).

Guarantees permanently that:
  1. `platformio.ini` NEVER uses `huge_app.csv`, `no_ota.csv`, or any single-slot partition
     table on `[env:esp32dev]`, `[env:esp32s3_waveshare]`, or `[env:esp32s3_n16r8]`.
  2. `partitions/esp32dev_ota_4MB.csv` defines `otadata` (`0xE000`), `ota_0` (`0x10000`,
     64 KB-aligned), `ota_1` (64 KB-aligned, identical size to `ota_0`), zero overlap,
     and fits strictly within 4 MB (`<= 4,194,304` bytes).
  3. Zero source file in `src/` or `include/` exposes Classic Bluetooth (`esp_bt*`,
     `esp_a2dp*`, `esp_avrc*`, `esp_bluedroid*`, `esp_gap_bt*`) or `<PNGdec.h>` when
     `HARDWARE_PROFILE_ESP32_DEV` is active (`CONFIG_IDF_TARGET_ESP32=1`).
  4. When firmware binaries exist (or `--check-binary` is passed in CI after `pio run`),
     `size(firmware.bin) <= size(ota_0) - 32,768` (`<= 1,998,848` B on `esp32dev`).
"""

from __future__ import annotations

import argparse
import configparser
import csv
import os
import re
import struct
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

ROOT_DIR = Path(__file__).resolve().parent.parent
SAFETY_MARGIN_BYTES = 32768  # 32 KB mandatory headroom below ota_0 ceiling
ESP32DEV_FLASH_LIMIT = 4 * 1024 * 1024  # 4,194,304 bytes (0x400000)
OTA_ALIGN_BYTES = 0x10000  # 64 KB hardware mmap alignment

FORBIDDEN_PARTITION_TABLES = {
    "huge_app.csv",
    "no_ota.csv",
    "noota_3g.csv",
    "noota_ffat.csv",
    "max_app_8MB.csv",
}

# Built-in Arduino-ESP32 Dual-OTA partition slot sizes (ota_0 == ota_1)
BUILTIN_DUAL_OTA_SLOT_SIZES: Dict[str, int] = {
    "default.csv": 0x140000,       # 1,310,720 B
    "min_spiffs.csv": 0x1E0000,    # 1,966,080 B
    "default_8MB.csv": 0x330000,   # 3,342,336 B
    "default_16MB.csv": 0x640000,  # 6,553,600 B
}

REQUIRED_PROD_ENVS = ("esp32dev", "esp32s3_waveshare", "esp32s3_n16r8")

BT_AND_PNGDEC_BANNED_RE = re.compile(
    r"""
    \#\s*include\s*[<"](?:esp_bt\.h|esp_bt_main\.h|esp_bt_device\.h|esp_gap_bt_api\.h|esp_a2dp_api\.h|esp_avrc_api\.h|PNGdec\.h|JPEGDEC\.h|PubSubClient\.h)[>"]
    | \besp_bt_controller_(?:init|enable|get_status)\b
    | \besp_bluedroid_(?:init|enable|get_status)\b
    | \besp_a2d_sink_(?:init|deinit|register_data_callback)\b
    | \besp_a2d_register_callback\b
    """,
    re.VERBOSE,
)


def _parse_int(val: str) -> int:
    s = val.strip()
    if not s:
        raise ValueError("empty integer field")
    mult = 1
    if s[-1] in ("K", "k"):
        mult = 1024
        s = s[:-1].strip()
    elif s[-1] in ("M", "m"):
        mult = 1024 * 1024
        s = s[:-1].strip()
    return int(s, 0) * mult


def parse_partition_csv(csv_path: Path) -> List[Dict[str, object]]:
    entries: List[Dict[str, object]] = []
    if not csv_path.is_file():
        raise FileNotFoundError(f"Partition CSV missing: {csv_path}")

    raw_lines = csv_path.read_text(encoding="utf-8").splitlines()
    for lineno, raw in enumerate(raw_lines, start=1):
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        row = next(csv.reader([stripped]))
        while len(row) < 5:
            row.append("")
        name, ptype, subtype, offset_s, size_s = [c.strip() for c in row[:5]]
        entries.append(
            {
                "lineno": lineno,
                "name": name,
                "type": ptype,
                "subtype": subtype,
                "offset": _parse_int(offset_s) if offset_s else None,
                "size": _parse_int(size_s),
            }
        )

    # Resolve sequential offsets if any entry omitted explicit offset
    cursor = 0x9000
    for ent in entries:
        ptype = str(ent["type"])
        align = OTA_ALIGN_BYTES if ptype == "app" else 0x1000
        if ent["offset"] is None:
            if cursor % align != 0:
                cursor += align - (cursor % align)
            ent["offset"] = cursor
        cursor = int(ent["offset"]) + int(ent["size"])

    return entries


def validate_esp32dev_partition_csv(csv_path: Path, errors: List[str]) -> Optional[int]:
    try:
        entries = parse_partition_csv(csv_path)
    except Exception as exc:
        errors.append(f"Failed to parse {csv_path.relative_to(ROOT_DIR)}: {exc}")
        return None

    by_subtype = {str(e["subtype"]): e for e in entries}
    if "ota" not in by_subtype or str(by_subtype["ota"]["type"]) != "data":
        errors.append(f"{csv_path.name}: missing required 'data, ota' (otadata) partition")
    else:
        otadata = by_subtype["ota"]
        if int(otadata["offset"]) != 0xE000 or int(otadata["size"]) < 0x2000:
            errors.append(
                f"{csv_path.name}: 'otadata' must be at offset 0xE000 with size >= 0x2000 "
                f"(got offset={hex(int(otadata['offset']))}, size={hex(int(otadata['size']))})"
            )

    if "ota_0" not in by_subtype or str(by_subtype["ota_0"]["type"]) != "app":
        errors.append(f"{csv_path.name}: missing required 'app, ota_0' partition")
        return None
    if "ota_1" not in by_subtype or str(by_subtype["ota_1"]["type"]) != "app":
        errors.append(f"{csv_path.name}: missing required 'app, ota_1' partition (Dual-OTA mandatory)")
        return None

    ota0 = by_subtype["ota_0"]
    ota1 = by_subtype["ota_1"]
    ota0_off, ota0_sz = int(ota0["offset"]), int(ota0["size"])
    ota1_off, ota1_sz = int(ota1["offset"]), int(ota1["size"])

    if ota0_off != 0x10000:
        errors.append(
            f"{csv_path.name}: ota_0 offset must be 0x10000 (65536) for Web Installer compatibility, "
            f"got {hex(ota0_off)}"
        )
    if ota0_off % OTA_ALIGN_BYTES != 0 or ota0_sz % OTA_ALIGN_BYTES != 0:
        errors.append(f"{csv_path.name}: ota_0 offset/size must be 64 KB-aligned ({hex(ota0_off)}, {hex(ota0_sz)})")
    if ota1_off % OTA_ALIGN_BYTES != 0 or ota1_sz % OTA_ALIGN_BYTES != 0:
        errors.append(f"{csv_path.name}: ota_1 offset/size must be 64 KB-aligned ({hex(ota1_off)}, {hex(ota1_sz)})")
    if ota0_sz != ota1_sz:
        errors.append(f"{csv_path.name}: ota_0 ({ota0_sz} B) and ota_1 ({ota1_sz} B) must have identical sizes")

    sorted_ents = sorted(entries, key=lambda e: int(e["offset"]))
    prev_end = 0x9000
    prev_name = "partition-table"
    max_end = 0
    for ent in sorted_ents:
        off = int(ent["offset"])
        sz = int(ent["size"])
        name = str(ent["name"])
        if off < prev_end:
            errors.append(
                f"{csv_path.name}: partition '{name}' ({hex(off)}) overlaps '{prev_name}' (ends at {hex(prev_end)})"
            )
        prev_end = off + sz
        prev_name = name
        if prev_end > max_end:
            max_end = prev_end

    if max_end > ESP32DEV_FLASH_LIMIT:
        errors.append(
            f"{csv_path.name}: partition table end {hex(max_end)} ({max_end} B) exceeds 4 MB Flash ({ESP32DEV_FLASH_LIMIT} B)"
        )

    return ota0_sz


def _load_platformio_envs(ini_path: Path) -> Dict[str, Dict[str, str]]:
    cp = configparser.ConfigParser(interpolation=None, comment_prefixes=(";", "#"))
    cp.read(ini_path, encoding="utf-8")
    resolved: Dict[str, Dict[str, str]] = {}

    def resolve_section(sec: str, seen: Optional[set] = None) -> Dict[str, str]:
        if sec in resolved:
            return resolved[sec]
        if seen is None:
            seen = set()
        if sec in seen or not cp.has_section(sec):
            return {}
        seen.add(sec)
        merged: Dict[str, str] = {}
        if cp.has_section("env") and sec != "env":
            merged.update(dict(cp.items("env")))
        raw_items = dict(cp.items(sec))
        ext = raw_items.get("extends", "").strip()
        if ext:
            for parent in [p.strip() for p in ext.split(",") if p.strip()]:
                merged.update(resolve_section(parent, seen))
        merged.update(raw_items)
        resolved[sec] = merged
        return merged

    for sec in cp.sections():
        if sec.startswith("env:"):
            resolve_section(sec)
    return resolved


def validate_platformio_ini(ini_path: Path, errors: List[str]) -> Dict[str, int]:
    slot_sizes: Dict[str, int] = {}
    if not ini_path.is_file():
        errors.append(f"Missing {ini_path}")
        return slot_sizes

    envs = _load_platformio_envs(ini_path)
    for env_name in REQUIRED_PROD_ENVS:
        sec = f"env:{env_name}"
        if sec not in envs:
            errors.append(f"platformio.ini: missing required [{sec}] section")
            continue
        cfg = envs[sec]
        part = cfg.get("board_build.partitions", "").strip()
        if not part:
            errors.append(f"platformio.ini [{sec}]: missing explicit 'board_build.partitions'")
            continue
        part_base = Path(part).name
        if part_base in FORBIDDEN_PARTITION_TABLES or "huge_app" in part_base or "no_ota" in part_base:
            errors.append(
                f"platformio.ini [{sec}]: forbidden non-OTA partition table '{part}'! "
                "Dual-OTA (ota_0 + ota_1) is mandatory on all production boards."
            )
            continue

        custom_path = ROOT_DIR / part
        if custom_path.is_file():
            if env_name == "esp32dev":
                sz = validate_esp32dev_partition_csv(custom_path, errors)
                if sz:
                    slot_sizes[env_name] = sz
            else:
                entries = parse_partition_csv(custom_path)
                by_sub = {str(e["subtype"]): e for e in entries}
                if "ota_0" not in by_sub or "ota_1" not in by_sub:
                    errors.append(f"platformio.ini [{sec}]: custom partition '{part}' lacks ota_0 + ota_1")
                else:
                    slot_sizes[env_name] = int(by_sub["ota_0"]["size"])
        elif part_base in BUILTIN_DUAL_OTA_SLOT_SIZES and env_name != "esp32dev":
            slot_sizes[env_name] = BUILTIN_DUAL_OTA_SLOT_SIZES[part_base]
        elif env_name == "esp32dev":
            errors.append(
                f"platformio.ini [env:esp32dev]: expected 'partitions/esp32dev_ota_4MB.csv', got '{part}'"
            )
        else:
            errors.append(f"platformio.ini [{sec}]: unknown partition table '{part}'")

        if env_name == "esp32dev":
            lib_ignore = [t.strip() for t in cfg.get("lib_ignore", "").replace("\n", ",").split(",") if t.strip()]
            if "PNGdec" not in lib_ignore:
                errors.append("platformio.ini [env:esp32dev]: 'PNGdec' must be listed in 'lib_ignore'")
            if "JPEGDEC" not in lib_ignore:
                errors.append("platformio.ini [env:esp32dev]: 'JPEGDEC' must be listed in 'lib_ignore'")
            build_flags = cfg.get("build_flags", "")
            if "-Os" not in build_flags:
                errors.append("platformio.ini [env:esp32dev]: '-Os' size optimization flag is required")

    return slot_sizes


def _eval_cpp_cond(expr: str, symbols: Dict[str, int]) -> bool:
    """Evaluate `#if` / `#elif` boolean expressions for ESP32 preprocessor symbols."""
    expr = re.sub(r"//.*$", "", expr)
    expr = re.sub(r"/\*.*?\*/", "", expr).strip()

    def repl_defined(m: re.Match) -> str:
        sym = m.group(1) or m.group(2)
        return "1" if symbols.get(sym, 0) != 0 else "0"

    py = re.sub(r"\bdefined\s*(?:\(\s*([A-Za-z_]\w*)\s*\)|([A-Za-z_]\w*))", repl_defined, expr)
    py = re.sub(r"\b[A-Za-z_]\w*\s*\([^()]*\)", "0", py)
    py = py.replace("&&", " and ").replace("||", " or ")
    py = re.sub(r"!(?!=)", " not ", py)

    def repl_ident(m: re.Match) -> str:
        tok = m.group(0)
        if tok in {"and", "or", "not"}:
            return tok
        return str(symbols.get(tok, 0))

    py = re.sub(r"\b[A-Za-z_]\w*\b", repl_ident, py)
    try:
        return bool(eval(py, {"__builtins__": {}}, {}))
    except Exception:
        # Conservatively treat unparseable macro expressions as active so no leak hides
        return True


def scan_esp32dev_source_guards(errors: List[str]) -> int:
    """Verify zero Classic Bluetooth, PNGdec, or JPEGDEC lines are active under HARDWARE_PROFILE_ESP32_DEV."""
    esp32dev_LocationSymbols = {
        "ARDUINO": 1,
        "ESP32": 1,
        "CONFIG_IDF_TARGET_ESP32": 1,
        "CONFIG_IDF_TARGET_ESP32S3": 0,
        "HARDWARE_PROFILE_ESP32_DEV": 1,
        "HARDWARE_PROFILE_WAVESHARE_S3": 0,
        "HARDWARE_VARIANT_N16R8": 0,
        "BOARD_HAS_PSRAM": 0,
        "UNIT_TEST": 0,
        "AM_CAP_BT_CLASSIC": 0,
        "AM_CAP_AUDIO_SUBSYSTEM": 0,
        "AM_CAP_ENV_SENSORS": 0,
        "AM_CAP_PSRAM_FEATURES": 0,
        "AM_CAP_PNGDEC": 0,
        "AM_CAP_JPEGDEC": 0,
        "AM_CAP_COMPACT_LOGGING": 1,
    }

    scanned = 0
    for sub in ("src", "include"):
        base = ROOT_DIR / sub
        if not base.is_dir():
            continue
        for fp in sorted(base.rglob("*")):
            if fp.suffix not in {".h", ".hpp", ".c", ".cpp"} or not fp.is_file():
                continue
            scanned += 1
            rel = fp.relative_to(ROOT_DIR).as_posix()
            lines = fp.read_text(encoding="utf-8", errors="ignore").splitlines()

            # Stack of (parent_active, branch_taken, current_active)
            stack: List[Tuple[bool, bool, bool]] = []
            local_syms = dict(esp32dev_LocationSymbols)

            for lineno, raw in enumerate(lines, start=1):
                stripped = raw.strip()
                active = stack[-1][2] if stack else True

                m_ifdef = re.match(r"^#\s*ifdef\s+([A-Za-z_]\w*)", stripped)
                m_ifndef = re.match(r"^#\s*ifndef\s+([A-Za-z_]\w*)", stripped)
                m_if = re.match(r"^#\s*if\b(.*)$", stripped) if not (m_ifdef or m_ifndef) else None
                m_elif = re.match(r"^#\s*elif\b(.*)$", stripped)
                m_else = re.match(r"^#\s*else\b", stripped)
                m_endif = re.match(r"^#\s*endif\b", stripped)

                if m_ifdef:
                    cond = local_syms.get(m_ifdef.group(1), 0) != 0
                    cur = active and cond
                    stack.append((active, cond, cur))
                    continue
                if m_ifndef:
                    cond = local_syms.get(m_ifndef.group(1), 0) == 0
                    cur = active and cond
                    stack.append((active, cond, cur))
                    continue
                if m_if:
                    cond = _eval_cpp_cond(m_if.group(1), local_syms)
                    cur = active and cond
                    stack.append((active, cond, cur))
                    continue
                if m_elif and stack:
                    parent_act, taken, _ = stack[-1]
                    if taken or not parent_act:
                        stack[-1] = (parent_act, True, False)
                    else:
                        cond = _eval_cpp_cond(m_elif.group(1), local_syms)
                        stack[-1] = (parent_act, cond, cond)
                    continue
                if m_else and stack:
                    parent_act, taken, _ = stack[-1]
                    cur = parent_act and not taken
                    stack[-1] = (parent_act, True, cur)
                    continue
                if m_endif and stack:
                    stack.pop()
                    continue

                if not active:
                    continue

                m_def = re.match(r"^#\s*define\s+([A-Za-z_]\w*)(?:\s+(\d+))?", stripped)
                if m_def and not stripped.startswith("#define ") or (m_def and "(" not in stripped.split()[1]):
                    if m_def:
                        local_syms[m_def.group(1)] = int(m_def.group(2)) if m_def.group(2) else 1

                code_only = re.sub(r"//.*$", "", stripped)
                if not code_only or code_only.startswith("*"):
                    continue

                if BT_AND_PNGDEC_BANNED_RE.search(code_only):
                    errors.append(
                        f"{rel}:{lineno}: forbidden Classic Bluetooth / PNGdec symbol active on "
                        f"HARDWARE_PROFILE_ESP32_DEV -> {code_only[:90]}"
                    )

    # Also verify HardwareHAL.cpp explicitly sets bluetoothClassic = false on esp32dev
    hal_cpp = (ROOT_DIR / "src" / "hal" / "HardwareHAL.cpp").read_text(encoding="utf-8")
    if re.search(r"_capabilities\.audio\.bluetoothClassic\s*=\s*true", hal_cpp):
        errors.append(
            "src/hal/HardwareHAL.cpp: '_capabilities.audio.bluetoothClassic = true' is forbidden "
            "(must be false to preserve Dual-OTA on 4MB esp32dev)"
        )

    return scanned


def inspect_elf_symbols(elf_path: Path) -> Dict[str, int]:
    """Parse ELF32 little-endian `.symtab` + `.strtab` and return `{symbol_name: max_defined_st_size}`."""
    raw = elf_path.read_bytes()
    if len(raw) < 52 or raw[:4] != b"\x7fELF" or raw[4] != 1 or raw[5] != 1:
        raise ValueError(f"{elf_path}: not a valid 32-bit little-endian ELF binary")

    e_shoff, _flags, _ehsize, _phentsize, _phnum, e_shentsize, e_shnum, _shstrndx = struct.unpack_from(
        "<IIHHHHHH", raw, 32
    )
    if e_shoff == 0 or e_shnum == 0 or e_shentsize < 40:
        raise ValueError(f"{elf_path}: missing ELF section header table")

    sections: List[Tuple[int, int, int, int, int]] = []
    for idx in range(e_shnum):
        off = e_shoff + idx * e_shentsize
        _sh_name, sh_type, _sh_flags, _sh_addr, sh_offset, sh_size, sh_link, _sh_info, _align, sh_entsize = (
            struct.unpack_from("<10I", raw, off)
        )
        sections.append((sh_type, sh_offset, sh_size, sh_link, sh_entsize))

    defined: Dict[str, int] = {}
    SHT_SYMTAB = 2
    for sh_type, sh_offset, sh_size, sh_link, sh_entsize in sections:
        if sh_type != SHT_SYMTAB or sh_entsize < 16 or sh_link >= len(sections):
            continue
        _str_type, str_off, str_sz, _, _ = sections[sh_link]
        strtab = raw[str_off : str_off + str_sz]
        count = sh_size // sh_entsize
        for i in range(count):
            sym_off = sh_offset + i * sh_entsize
            st_name, _st_value, st_size, _st_info, _st_other, st_shndx = struct.unpack_from("<IIIBBH", raw, sym_off)
            if st_shndx == 0 or st_name == 0 or st_name >= len(strtab):
                continue
            end = strtab.find(b"\x00", st_name)
            if end <= st_name:
                continue
            name = strtab[st_name:end].decode("ascii", errors="ignore")
            if name:
                prev = defined.get(name, -1)
                if st_size > prev:
                    defined[name] = st_size
    return defined


def _max_matching_sym_size(symbols: Dict[str, int], needle: str) -> int:
    best = -1
    for name, sz in symbols.items():
        if needle in name and sz > best:
            best = sz
    return best


def audit_elf_capabilities(env_name: str, elf_path: Path, errors: List[str]) -> Optional[str]:
    """Mathematically verify linker-level symbol exclusion on esp32dev and 100% presence on ESP32-S3."""
    try:
        symbols = inspect_elf_symbols(elf_path)
    except Exception as exc:
        errors.append(f"{env_name}: failed to parse ELF symbol table '{elf_path.name}': {exc}")
        return None

    if env_name == "esp32dev":
        forbidden_substrings = (
            ("esp_bt_controller_init", "Classic Bluetooth controller"),
            ("btc_init", "Bluedroid BTC stack"),
            ("esp_a2d_sink_init", "A2DP Sink stack"),
            ("_ZN3PNG4open", "PNGdec 34 KB decoder"),
            ("_ZN7JPEGDEC7openRAM", "JPEGDEC decoder"),
            ("_ZN11MusicEngine6render", "MusicEngine audio UI"),
            ("_ZN16VisualizerEngine6render", "VisualizerEngine I2S FFT"),
            ("_ZN13DecibelEngine6render", "DecibelEngine I2S mic"),
            ("_ZN10TempEngine6render", "TempEngine SHTC3 sensor"),
            ("_ZN15WebRadioService15audioTaskStatic", "WebRadioService MP3 worker"),
        )
        for needle, label in forbidden_substrings:
            sz = _max_matching_sym_size(symbols, needle)
            if sz > 0:
                errors.append(
                    f"{env_name}: forbidden {label} symbol '{needle}' linked into firmware.elf ({sz} B)!"
                )

        required_esp32dev = (
            ("LitePngDecoder6decode", 64, "LitePngDecoder::decode"),
            ("FrontendSyncEngine15handleGameEvent", 64, "FrontendSyncEngine::handleGameEvent"),
            ("_ZN13FighterEngine6render", 16, "FighterEngine::render"),
            ("FighterEngine25composeStreamFrameOnCore0", 64, "FighterEngine::composeStreamFrameOnCore0"),
            ("Logger4info", 8, "Logger::info"),
            ("Logger5error", 8, "Logger::error"),
        )
        for needle, min_sz, label in required_esp32dev:
            sz = _max_matching_sym_size(symbols, needle)
            if sz < min_sz:
                errors.append(
                    f"{env_name}: required capability symbol '{label}' ('{needle}') missing or stubbed in firmware.elf (size={sz})"
                )
        return f"ELF .symtab verified ({len(symbols):,} symbols: 0 forbidden BT/PNGdec/JPEGDEC/audio/sensor symbols, LitePng+Sync+Fighter32+Logger active)"

    if env_name in ("esp32s3_waveshare", "esp32s3_n16r8"):
        required_s3_full = (
            ("_ZN13FighterEngine6render", 32, "FighterEngine::render"),
            ("_ZN3PNG4open", 16, "PNGdec PNG::open"),
            ("_ZN7JPEGDEC7openRAM", 16, "JPEGDEC::openRAM"),
            ("_ZN11MusicEngine6render", 32, "MusicEngine::render"),
            ("_ZN16VisualizerEngine6render", 32, "VisualizerEngine::render"),
            ("_ZN13DecibelEngine6render", 32, "DecibelEngine::render"),
            ("_ZN10TempEngine6render", 32, "TempEngine::render"),
            ("_ZN15WebRadioService15audioTaskStatic", 32, "WebRadioService::audioTaskStatic"),
            ("_ZN11DLNAService14registerRoutes", 40, "DLNAService::registerRoutes"),
            ("_ZN19AirPlayAudioService5begin", 48, "AirPlayAudioService::begin"),
            ("_ZN7GyroHAL5begin", 48, "GyroHAL::begin"),
            ("_ZN14AudioOutputHAL5begin", 48, "AudioOutputHAL::begin"),
            ("FrontendSyncEngine26downloadExactPixelcadeFile", 80, "FrontendSyncEngine::downloadExactPixelcadeFile"),
        )
        for needle, min_sz, label in required_s3_full:
            sz = _max_matching_sym_size(symbols, needle)
            if sz < min_sz:
                errors.append(
                    f"{env_name}: S3 regression detected! '{label}' ('{needle}') missing or stubbed in firmware.elf (size={sz}, expected >= {min_sz} B)"
                )
        return f"ELF .symtab verified ({len(symbols):,} symbols: 100% S3 audio/gyro/PSRAM/PNGdec/HTTPS capabilities intact)"

    return None


def validate_built_binaries(
    slot_sizes: Dict[str, int],
    require_binary: bool,
    target_envs: List[str],
    errors: List[str],
) -> List[str]:
    checked: List[str] = []
    for env_name in target_envs:
        fw_path = ROOT_DIR / ".pio" / "build" / env_name / "firmware.bin"
        elf_path = ROOT_DIR / ".pio" / "build" / env_name / "firmware.elf"
        if not fw_path.is_file():
            if require_binary:
                errors.append(f"Missing compiled firmware binary: {fw_path.relative_to(ROOT_DIR)}")
            continue

        ota0_sz = slot_sizes.get(env_name)
        if not ota0_sz:
            errors.append(f"Unknown ota_0 partition ceiling for environment '{env_name}'")
            continue

        fw_sz = fw_path.stat().st_size
        ceiling = ota0_sz - SAFETY_MARGIN_BYTES
        pct = (fw_sz * 100.0) / ota0_sz
        headroom = ota0_sz - fw_sz

        if fw_sz < 1_000_000:
            errors.append(f"{env_name}: firmware.bin suspiciously small ({fw_sz:,} B < 1,000,000 B)")
        elif fw_sz > ceiling:
            errors.append(
                f"{env_name}: firmware.bin ({fw_sz:,} B, {pct:.1f}% of ota_0={ota0_sz:,} B) EXCEEDS "
                f"safe Dual-OTA ceiling {ceiling:,} B (ota_0 - 32 KB)! Remaining headroom: {headroom:,} B."
            )
        else:
            raw = fw_path.read_bytes()
            if b"test_hardware" in raw:
                errors.append(f"{env_name}: firmware.bin contaminated by unit test symbols ('test_hardware')")
            else:
                elf_note = ""
                if elf_path.is_file():
                    summary = audit_elf_capabilities(env_name, elf_path, errors)
                    if summary:
                        elf_note = f" | {summary}"
                elif require_binary:
                    errors.append(f"Missing compiled ELF symbol file for capability audit: {elf_path.relative_to(ROOT_DIR)}")
                checked.append(
                    f"{env_name}: {fw_sz:,} / {ota0_sz:,} B ({pct:.1f}% of ota_0, +{headroom:,} B headroom){elf_note}"
                )

    return checked


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Validate Dual-OTA partitions, Bluetooth exclusion, and firmware binary ceilings."
    )
    parser.add_argument(
        "--static-only",
        action="store_true",
        help="Run static partition CSV, platformio.ini, and preprocessor checks only (ignore cached .pio binaries)",
    )
    parser.add_argument(
        "--check-binary",
        action="store_true",
        help="Require compiled .pio/build/<env>/firmware.bin to exist and fit within ota_0 - 32 KB",
    )
    parser.add_argument(
        "--env",
        action="append",
        dest="envs",
        choices=list(REQUIRED_PROD_ENVS),
        help="Restrict --check-binary to specific PlatformIO environment(s) (default: all 3)",
    )
    args = parser.parse_args()

    print("🔍 Validating Dual-OTA partition tables & esp32dev Flash budget guardrails...")
    errors: List[str] = []

    slot_sizes = validate_platformio_ini(ROOT_DIR / "platformio.ini", errors)
    esp32dev_csv = ROOT_DIR / "partitions" / "esp32dev_ota_4MB.csv"
    if "esp32dev" not in slot_sizes and esp32dev_csv.is_file():
        validate_esp32dev_partition_csv(esp32dev_csv, errors)

    scanned_files = scan_esp32dev_source_guards(errors)

    target_envs = args.envs if args.envs else list(REQUIRED_PROD_ENVS)
    checked_bins: List[str] = []
    if not args.static_only or args.check_binary:
        checked_bins = validate_built_binaries(
            slot_sizes=slot_sizes,
            require_binary=args.check_binary,
            target_envs=target_envs,
            errors=errors,
        )

    if errors:
        for err in errors:
            print(f"  ❌ {err}")
        print(f"💥 OTA Partition & Flash Budget validation FAILED ({len(errors)} error(s)).")
        return 1

    esp_slot = slot_sizes.get("esp32dev", 0)
    print(
        f"  ✓ Dual-OTA partition tables valid (esp32dev ota_0=ota_1={esp_slot:,} B / {hex(esp_slot)}, "
        f"binary ceiling <= {esp_slot - SAFETY_MARGIN_BYTES:,} B)."
    )
    print(
        f"  ✓ Preprocessor source scan clean ({scanned_files} C/C++ files: 0 Classic Bluetooth / PNGdec / JPEGDEC "
        "symbols active on HARDWARE_PROFILE_ESP32_DEV)."
    )
    for binfo in checked_bins:
        print(f"  ✓ Binary Dual-OTA fit verified -> {binfo}")

    print("🎉 Dual-OTA Partition & Flash Guardrail PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
