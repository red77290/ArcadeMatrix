#!/usr/bin/env bash
# pixelcade_sync.sh - one-shot PC-side tool (macOS/Linux) to pre-cache Pixelcade marquee artwork
# into a folder you then copy onto the ArcadeMatrix SD card, instead of the ESP32 fetching images
# live from GitHub on every game launch (it has no spare flash/RAM/CPU budget for that - see
# docs/DEVELOPER.md's "Pixelcade-style marquee/box-art integration" section).
#
# Usage:
#   ./pixelcade_sync.sh                          # sync every system Pixelcade has art for
#   ./pixelcade_sync.sh mame,snes,nes             # only sync the systems you actually use
#   DEST=./sdcard/pixelcade ./pixelcade_sync.sh mame   # custom output folder
#
# Then copy the resulting folder onto the root of your SD card, so you end up with paths like
# /pixelcade/mame/pacman.png on the card.
#
# Requires only tools already on virtually every Mac/Linux box: curl (or wget) and unzip.
set -euo pipefail

PIXELCADE_ZIP_URL="https://github.com/red77290/pixelcade/archive/refs/heads/master.zip"
ZIP_ROOT_PREFIX="pixelcade-master"
DEST="${DEST:-./pixelcade}"
SYSTEMS_FILTER="${1:-}"
LOCAL_ZIP="${LOCAL_ZIP:-}"

trim_str() {
    local v="${1:-}"
    v="${v#"${v%%[![:space:]]*}"}"
    v="${v%"${v##*[![:space:]]}"}"
    printf '%s' "$v"
}

# --- Prerequisite checks (Bash 3.2 + set -u safe on macOS) ---
USE_PY_ZIP=0
if [ "${AM_FORCE_UNZIP_FALLBACK:-0}" != "1" ] && command -v python3 >/dev/null 2>&1; then
    USE_PY_ZIP=1
fi

missing_tools=""
if [ "$USE_PY_ZIP" -eq 0 ] && ! command -v ditto >/dev/null 2>&1 && ! command -v unzip >/dev/null 2>&1; then
    missing_tools="python3 or unzip"
fi
if [ -z "$LOCAL_ZIP" ] && ! command -v curl >/dev/null 2>&1 && ! command -v wget >/dev/null 2>&1; then
    if [ -n "$missing_tools" ]; then
        missing_tools="$missing_tools, curl or wget"
    else
        missing_tools="curl or wget"
    fi
fi

if [ -n "$missing_tools" ]; then
    echo "ERROR: missing required tool(s): $missing_tools" >&2
    echo "" >&2
    echo "Install them with your OS package manager, e.g.:" >&2
    echo "  macOS:          xcode-select --install   (or: brew install python curl)" >&2
    echo "  Debian/Ubuntu:  sudo apt install python3 unzip curl" >&2
    echo "  Fedora/RHEL:    sudo dnf install python3 unzip curl" >&2
    exit 1
fi

mkdir -p "$DEST"
WORKDIR="$(mktemp -d "${TMPDIR:-/tmp}/pixelcade_sync.XXXXXX")"
trap 'rm -rf "$WORKDIR"' EXIT

if [ -n "$LOCAL_ZIP" ]; then
    if [ ! -f "$LOCAL_ZIP" ]; then
        echo "ERROR: LOCAL_ZIP file does not exist: $LOCAL_ZIP" >&2
        exit 1
    fi
    ZIP_FILE="$LOCAL_ZIP"
    echo "Using local Pixelcade archive: $ZIP_FILE"
else
    echo "Downloading Pixelcade repository snapshot from $PIXELCADE_ZIP_URL ..."
    ZIP_FILE="$WORKDIR/pixelcade.zip"
    if command -v curl >/dev/null 2>&1; then
        curl -fSL --progress-bar -A "ArcadeMatrix-pixelcade-sync" -o "$ZIP_FILE" "$PIXELCADE_ZIP_URL"
    else
        wget -q --show-progress -U "ArcadeMatrix-pixelcade-sync" -O "$ZIP_FILE" "$PIXELCADE_ZIP_URL"
    fi
    echo "Downloaded $(du -h "$ZIP_FILE" | cut -f1)."
fi

is_skipped_dir() {
    case "$1" in
        .git|.github|scripts|docs|_catalog|.*) return 0 ;;
        *) return 1 ;;
    esac
}

AVAIL_SYSTEMS=()
avail_count=0
SRC_ROOT=""

if [ "$USE_PY_ZIP" -eq 1 ]; then
    echo "Indexing archive entries ..."
    PY_SYS_LIST="$(python3 - "$ZIP_FILE" "$ZIP_ROOT_PREFIX" <<'PYEOF'
import sys, zipfile

zip_path, default_prefix = sys.argv[1], sys.argv[2]
skip = {".git", ".github", "scripts", "docs", "_catalog"}

def decode_entry_name(info):
    if info.flag_bits & 0x800:
        return info.filename
    try:
        raw = info.filename.encode("cp437")
    except UnicodeEncodeError:
        return info.filename
    for enc in ("utf-8", "cp1252", "latin-1"):
        try:
            return raw.decode(enc)
        except UnicodeDecodeError:
            continue
    return raw.decode("utf-8", errors="replace")

with zipfile.ZipFile(zip_path, "r") as zf:
    names = [decode_entry_name(i).replace("\\", "/") for i in zf.infolist()]

root_prefix = None
for n in names:
    slash = n.find("/")
    if slash > 0:
        cand = n[:slash]
        if cand == default_prefix:
            root_prefix = cand
            break
        if root_prefix is None:
            root_prefix = cand

if not root_prefix:
    sys.exit(2)

prefix_slash = root_prefix + "/"
systems = set()
for n in names:
    if not n.startswith(prefix_slash):
        continue
    rel = n[len(prefix_slash):]
    parts = rel.split("/")
    if len(parts) >= 2 and parts[0] and not parts[0].startswith(".") and parts[0].lower() not in skip:
        if ".." not in parts[0]:
            systems.add(parts[0])

for s in sorted(systems):
    print(s)
PYEOF
)" || {
        echo "ERROR: unexpected archive layout in $ZIP_FILE" >&2
        exit 1
    }
    while IFS= read -r line; do
        [ -n "$line" ] || continue
        AVAIL_SYSTEMS+=("$line")
        avail_count=$((avail_count + 1))
    done <<EOF
$PY_SYS_LIST
EOF
else
    echo "Extracting ..."
    mkdir -p "$WORKDIR/extracted"
    if [ "$(uname -s)" = "Darwin" ] && command -v ditto >/dev/null 2>&1; then
        # macOS `/usr/bin/unzip` (Info-ZIP 6.00, 2009) mangles UTF-8 ZIP entries without extra fields
        # into invalid APFS byte sequences (`EILSEQ`, misreported as `write error (disk full?)`).
        # Apple's built-in `ditto -x -k` handles UTF-8 filenames on APFS natively.
        ditto -x -k "$ZIP_FILE" "$WORKDIR/extracted"
    else
        unzip -o -q "$ZIP_FILE" -d "$WORKDIR/extracted" </dev/null || [ -d "$WORKDIR/extracted" ]
    fi

    SRC_ROOT="$WORKDIR/extracted/$ZIP_ROOT_PREFIX"
    if [ ! -d "$SRC_ROOT" ]; then
        for cand in "$WORKDIR/extracted"/*/; do
            if [ -d "$cand" ]; then
                SRC_ROOT="${cand%/}"
                break
            fi
        done
    fi
    if [ ! -d "$SRC_ROOT" ]; then
        echo "ERROR: unexpected archive layout, '$ZIP_ROOT_PREFIX' folder not found after extraction." >&2
        exit 1
    fi

    for d in "$SRC_ROOT"/*/; do
        [ -d "$d" ] || continue
        name="$(basename "$d")"
        if ! is_skipped_dir "$name"; then
            AVAIL_SYSTEMS+=("$name")
            avail_count=$((avail_count + 1))
        fi
    done
fi

if [ "$avail_count" -eq 0 ]; then
    echo "ERROR: no artwork system folders found in archive." >&2
    exit 1
fi

normalize_system_key() {
    printf '%s' "$1" | tr '[:upper:]' '[:lower:]' | tr -d ' _.-'
}

# Mirrors `PixelcadeArtResolver::mapSystemToPixelcadeFolder()` + regional companion folders
# so Recalbox/Batocera/RetroPie system IDs (e.g. `megadrive`, `fbneo`, `ps1`, `saturn`, `nds`)
# always extract the exact Pixelcade folders & `_catalog/*.txt` manifests expected by the ESP32!
map_system_aliases() {
    case "$1" in
        mame|mame2003|mame2003plus|mame2010|fbneo|fba|fbalibretro|arcade|hbmame|cps|capcom|konami|konamigx|taito|taitognet|dataeast|deco|midway|irem|iremm72|iremm92|namco|namcosystem10|namcosystem11|namcosystem12|namcosystem21|namcosystem22|namcosystem246|namcosystem256|toaplan|technos|tecmo|koeitecmo|psikyo|kaneko|atlus|seta|sunsoft|videosystem|nmk|visco|raizing|eighting|banpresto|jaleco|nichibutsu|seibu|snk|sammy|gaelco|igs|pgm|williams|bally|gottlieb|stern|universal|exidy|cinematronics|atari|sega|segasystem1|segasystem2|segasystem16|segasystem18|segasystem24|segasystem32|segachihiro|segahikaru|hikaru|chihiro|model3|segamodel3|gw|gameandwatch)
            printf '%s' "mame" ;;
        cps1) printf '%s' "mame capcom_play_system" ;;
        cps2) printf '%s' "mame capcom_play_system_ii" ;;
        cps3) printf '%s' "mame capcom_play_system_iii" ;;
        nintendoarcade) printf '%s' "nintendo_arcade_systems" ;;
        cave|cave3rd) printf '%s' "cave" ;;
        neogeo) printf '%s' "neogeo" ;;
        neogeomvs) printf '%s' "snk_neo_geo_mvs" ;;
        neogeoaes) printf '%s' "snk_neo_geo_aes" ;;
        neogeocd|neocdz) printf '%s' "snk_neo_geo_cd neogeo" ;;
        naomi|naomi2|naomigd|seganaomi) printf '%s' "sega_naomi" ;;
        atomiswave|sammyatomiswave) printf '%s' "sammy_atomiswave" ;;
        model2|segamodel2) printf '%s' "sega_model_2" ;;
        stv|segastv) printf '%s' "sega_st-v" ;;
        triforce|segatriforce) printf '%s' "sega_triforce triforce" ;;
        lindbergh|segalindbergh|teknoparrot) printf '%s' "teknoparrot" ;;
        ringedge|ringwide|segaringedge|segaringwide) printf '%s' "sega_ring" ;;
        taitotypex|typex) printf '%s' "taito_type_x" ;;
        daphne|hypseus) printf '%s' "daphne" ;;
        singe|daphnesinge) printf '%s' "daphne_singe daphne" ;;
        actionmax) printf '%s' "wow_action_max" ;;
        americanlasergames|alg) printf '%s' "american_laser_games" ;;
        lightgun|gungames) printf '%s' "gun_games" ;;
        nes|nintendoentertainmentsystem) printf '%s' "nes nintendo_famicom" ;;
        famicom|fc|nintendofamicom) printf '%s' "nintendo_famicom nes" ;;
        fds|famicomdisksystem) printf '%s' "nintendo_famicom_disk_system nes" ;;
        snes|supernintendo|snesmsu1|snesturbo) printf '%s' "snes nintendo_super_famicom" ;;
        sfc|superfamicom) printf '%s' "nintendo_super_famicom snes" ;;
        satellaview|bsx) printf '%s' "nintendo_satellaview" ;;
        sufami|sufamiturbo) printf '%s' "nintendo_sufami_turbo" ;;
        n64|nintendo64|n64dd) printf '%s' "n64" ;;
        gc|gamecube|ngc|nintendogamecube) printf '%s' "nintendo_gamecube" ;;
        wii|nintendowii|wiiware) printf '%s' "nintendo_wii" ;;
        wiiu|nintendowiiu) printf '%s' "nintendo_wii_u" ;;
        switch|nintendoswitch) printf '%s' "nintendo_switch" ;;
        gb|gameboy|sgb|supergameboy) printf '%s' "gb" ;;
        gbc|gameboycolor) printf '%s' "gbc" ;;
        gba|gameboyadvance) printf '%s' "gba" ;;
        nds|ds|nintendods) printf '%s' "nintendo_ds" ;;
        3ds|n3ds|nintendo3ds) printf '%s' "nintendo_3ds" ;;
        virtualboy|vb) printf '%s' "virtualboy" ;;
        sg1000|segasg1000) printf '%s' "sega_sg-1000" ;;
        mastersystem|sms|segamastersystem) printf '%s' "mastersystem" ;;
        megadrive|genesis|segamegadrive|segagenesis) printf '%s' "genesis megadrive" ;;
        megadrivejp) printf '%s' "megadrive genesis" ;;
        segacd|megacd|mcd) printf '%s' "segacd" ;;
        sega32x|32x|mega32x) printf '%s' "sega32x" ;;
        saturn|segasaturn) printf '%s' "sega_saturn" ;;
        dreamcast|dc|segadreamcast) printf '%s' "dreamcast" ;;
        gamegear|gg|segagamegear) printf '%s' "gamegear" ;;
        psx|ps1|playstation|sonyplaystation) printf '%s' "psx" ;;
        ps2|playstation2|sonyplaystation2) printf '%s' "ps2" ;;
        ps3|playstation3|sonyplaystation3) printf '%s' "sony_playstation_3" ;;
        psp|playstationportable) printf '%s' "psp" ;;
        pspminis|psminis) printf '%s' "sony_playstation_minis" ;;
        xbox|microsoftxbox) printf '%s' "microsoft_xbox" ;;
        pcengine|pce) printf '%s' "pcengine nec_turbografx-16" ;;
        tg16|turbografx16|turbografx) printf '%s' "nec_turbografx-16 pcengine" ;;
        pcenginecd|pcecd) printf '%s' "nec_pc_engine-cd nec_turbografx_cd" ;;
        tg16cd|turbografxcd|cdrom2) printf '%s' "nec_turbografx_cd nec_pc_engine-cd" ;;
        supergrafx|sgx) printf '%s' "supergrafx nec_supergrafx" ;;
        necsupergrafx) printf '%s' "nec_supergrafx supergrafx" ;;
        pcfx|necpcfx) printf '%s' "nec_pc_fx" ;;
        ngp|ngpc|neogeopocket|neogeopocketcolor) printf '%s' "ngpc" ;;
        wswan|wonderswan|ws) printf '%s' "wonderswan" ;;
        wswanc|wonderswancolor|wsc) printf '%s' "wonderswancolor" ;;
        supervision|watarasupervision) printf '%s' "watara_supervision" ;;
        casio|pv1000|casiopv1000) printf '%s' "casio_pv-1000" ;;
        adventurevision|advision) printf '%s' "entex_adventure_vision" ;;
        atari2600|a2600) printf '%s' "atari2600" ;;
        atari5200|a5200) printf '%s' "atari5200" ;;
        atari7800|a7800) printf '%s' "atari7800" ;;
        atari800|atarixe|xegs) printf '%s' "atari800" ;;
        atarist|atariste) printf '%s' "atari_st" ;;
        atarilynx|lynx) printf '%s' "atarilynx" ;;
        atarijaguar|jaguar|atarijaguarcd) printf '%s' "atarijaguar" ;;
        colecovision|coleco) printf '%s' "coleco" ;;
        intellivision|intv) printf '%s' "intellivision" ;;
        odyssey2|videopac|o2em|odyssey) printf '%s' "odyssey" ;;
        astrocade|ballyastrocade) printf '%s' "bally_astrocade" ;;
        arcadia|arcadia2001) printf '%s' "emerson_arcadia_2001" ;;
        3do|panasonic3do) printf '%s' "3do" ;;
        amiga|amiga500|amiga600|amiga1200|amigacd32|cd32) printf '%s' "amiga" ;;
        c64|commodore64) printf '%s' "c64" ;;
        amstradcpc|cpc) printf '%s' "amstradcpc" ;;
        gx4000|amstradgx4000) printf '%s' "amstrad_gx4000 amstradcpc" ;;
        dos|msdos) printf '%s' "dos pc" ;;
        pc) printf '%s' "pc dos" ;;
        mugen|ikemen) printf '%s' "mugen" ;;
        vpinball|visualpinball) printf '%s' "visualpinball" ;;
        fpinball|futurepinball) printf '%s' "futurepinball" ;;
        pinballfx) printf '%s' "pinball_fx" ;;
        pinballfx2) printf '%s' "pinball_fx2" ;;
        pinballfx3) printf '%s' "pinball_fx3" ;;
        *) return 1 ;;
    esac
    return 0
}

resolve_canonical_system() {
    local req_lc
    req_lc="$(printf '%s' "$1" | tr '[:upper:]' '[:lower:]')"
    local cand cand_lc
    for cand in "${AVAIL_SYSTEMS[@]}"; do
        cand_lc="$(printf '%s' "$cand" | tr '[:upper:]' '[:lower:]')"
        if [ "$cand_lc" = "$req_lc" ]; then
            printf '%s' "$cand"
            return 0
        fi
    done
    return 1
}

SELECTED_SYSTEMS=()
add_selected_system() {
    local target="$1"
    local existing
    for existing in ${SELECTED_SYSTEMS[@]+"${SELECTED_SYSTEMS[@]}"}; do
        if [ "$existing" = "$target" ]; then
            return 0
        fi
    done
    SELECTED_SYSTEMS+=("$target")
}

if [ -n "$SYSTEMS_FILTER" ]; then
    echo "Filtering to systems: $SYSTEMS_FILTER (plus console logos)"
    IFS=',' read -ra RAW_SYSTEMS <<< "$SYSTEMS_FILTER"
    for raw in ${RAW_SYSTEMS[@]+"${RAW_SYSTEMS[@]}"}; do
        req="$(trim_str "$raw")"
        [ -z "$req" ] && continue
        case "$req" in
            .|..|*/*|*\\*)
                echo "WARNING: invalid system folder name: $req (skipped)" >&2
                continue
                ;;
        esac
        norm_key="$(normalize_system_key "$req")"
        matched_any=0
        resolved_list=""
        if mapped_targets="$(map_system_aliases "$norm_key")"; then
            for target_name in $mapped_targets; do
                if canonical="$(resolve_canonical_system "$target_name")"; then
                    add_selected_system "$canonical"
                    matched_any=1
                    if [ -z "$resolved_list" ]; then
                        resolved_list="$canonical"
                    else
                        resolved_list="$resolved_list, $canonical"
                    fi
                fi
            done
            req_lc_cmp="$(printf '%s' "$req" | tr '[:upper:]' '[:lower:]')"
            if [ "$matched_any" -eq 1 ] && [ "$resolved_list" != "$req_lc_cmp" ]; then
                echo "  -> Mapped '$req' to Pixelcade folder(s): $resolved_list"
            fi
        fi
        if [ "$matched_any" -eq 0 ]; then
            if canonical="$(resolve_canonical_system "$req")"; then
                add_selected_system "$canonical"
            else
                echo "WARNING: no such system folder in Pixelcade repo: $req (skipped)" >&2
            fi
        fi
    done
    if canonical_console="$(resolve_canonical_system "console")"; then
        add_selected_system "$canonical_console"
    fi
else
    for sys_name in "${AVAIL_SYSTEMS[@]}"; do
        add_selected_system "$sys_name"
    done
fi

copied=0
catalog_copied=0

if [ "$USE_PY_ZIP" -eq 1 ]; then
    echo "Extracting artwork directly to $(cd "$DEST" && pwd) ..."
    PY_COUNTS="$(python3 - "$ZIP_FILE" "$ZIP_ROOT_PREFIX" "$DEST" ${SELECTED_SYSTEMS[@]+"${SELECTED_SYSTEMS[@]}"} <<'PYEOF'
import os, shutil, sys, unicodedata, zipfile

zip_path, default_prefix, dest_dir = sys.argv[1], sys.argv[2], os.path.abspath(sys.argv[3])
selected = sys.argv[4:]
selected_lc = {s.lower(): s for s in selected}
valid_exts = {".png", ".gif", ".jpg", ".jpeg"}

def decode_entry_name(info):
    if info.flag_bits & 0x800:
        return info.filename
    try:
        raw = info.filename.encode("cp437")
    except UnicodeEncodeError:
        return info.filename
    for enc in ("utf-8", "cp1252", "latin-1"):
        try:
            return raw.decode(enc)
        except UnicodeDecodeError:
            continue
    return raw.decode("utf-8", errors="replace")

def safe_write_entry(zf, info, target_dir, leaf_name):
    os.makedirs(target_dir, exist_ok=True)
    candidates = [
        leaf_name,
        unicodedata.normalize("NFC", leaf_name),
        unicodedata.normalize("NFKD", leaf_name).encode("ascii", "ignore").decode("ascii"),
    ]
    dest_root_prefix = dest_dir.rstrip(os.sep) + os.sep
    for cand in candidates:
        cand = cand.strip()
        if not cand or cand in (".", "..") or "/" in cand or "\\" in cand:
            continue
        out_path = os.path.abspath(os.path.join(target_dir, cand))
        if not out_path.startswith(dest_root_prefix):
            raise RuntimeError(f"Unsafe archive entry path: {out_path}")
        try:
            with zf.open(info, "r") as src, open(out_path, "wb") as dst:
                shutil.copyfileobj(src, dst, length=131072)
            return True
        except OSError:
            continue
    return False

with zipfile.ZipFile(zip_path, "r") as zf:
    decoded = [(info, decode_entry_name(info).replace("\\", "/")) for info in zf.infolist()]
    root_prefix = None
    for _info, n in decoded:
        slash = n.find("/")
        if slash > 0:
            cand = n[:slash]
            if cand == default_prefix:
                root_prefix = cand
                break
            if root_prefix is None:
                root_prefix = cand
    if not root_prefix:
        sys.exit(2)

    for s in selected:
        os.makedirs(os.path.join(dest_dir, s), exist_ok=True)

    prefix_slash = root_prefix + "/"
    copied_cnt = 0
    catalog_entries = {}
    for info, n in decoded:
        if info.is_dir() or not n.startswith(prefix_slash):
            continue
        rel = n[len(prefix_slash):]
        parts = rel.split("/")
        if len(parts) == 1 and parts[0].lower() == "console.csv":
            safe_write_entry(zf, info, dest_dir, "console.csv")
        elif len(parts) == 2 and parts[0].lower() == "_catalog" and parts[1]:
            catalog_entries[parts[1].lower()] = (info, parts[1])
        elif len(parts) == 2 and parts[0].lower() in selected_lc and parts[1]:
            _, ext = os.path.splitext(parts[1])
            if ext.lower() in valid_exts:
                canon_sys = selected_lc[parts[0].lower()]
                if safe_write_entry(zf, info, os.path.join(dest_dir, canon_sys), parts[1]):
                    copied_cnt += 1

    cat_cnt = 0
    if catalog_entries:
        cat_dir = os.path.join(dest_dir, "_catalog")
        os.makedirs(cat_dir, exist_ok=True)
        if "_folders.txt" in catalog_entries:
            inf, leaf = catalog_entries["_folders.txt"]
            safe_write_entry(zf, inf, cat_dir, "_folders.txt")
        for s in selected:
            key = f"{s.lower()}.txt"
            if key in catalog_entries:
                inf, leaf = catalog_entries[key]
                if safe_write_entry(zf, inf, cat_dir, leaf):
                    cat_cnt += 1

print(f"{copied_cnt} {cat_cnt}")
PYEOF
)"
    copied="${PY_COUNTS%% *}"
    catalog_copied="${PY_COUNTS##* }"
else
    for system in ${SELECTED_SYSTEMS[@]+"${SELECTED_SYSTEMS[@]}"}; do
        src_dir="$SRC_ROOT/$system"
        [ -d "$src_dir" ] || continue
        mkdir -p "$DEST/$system"
        sys_count="$(find "$src_dir" -maxdepth 1 -type f \( -iname "*.png" -o -iname "*.gif" -o -iname "*.jpg" -o -iname "*.jpeg" \) | wc -l | tr -d '[:space:]')"
        if [ "${sys_count:-0}" -gt 0 ]; then
            find "$src_dir" -maxdepth 1 -type f \( -iname "*.png" -o -iname "*.gif" -o -iname "*.jpg" -o -iname "*.jpeg" \) \
                -exec sh -c 'dst="$1"; shift; cp -f -- "$@" "$dst/"' sh "$DEST/$system" {} +
            copied=$((copied + sys_count))
        fi
    done

    if [ -f "$SRC_ROOT/console.csv" ]; then
        cp -f -- "$SRC_ROOT/console.csv" "$DEST/console.csv"
    fi

    # Copy `_catalog/*.txt` manifests so offline ESP32 (no PSRAM / zero live TLS) resolves EU/USA/No-Intro filenames directly on SD
    if [ -d "$SRC_ROOT/_catalog" ]; then
        mkdir -p "$DEST/_catalog"
        if [ -f "$SRC_ROOT/_catalog/_folders.txt" ]; then
            cp -f -- "$SRC_ROOT/_catalog/_folders.txt" "$DEST/_catalog/"
        fi
        for system in ${SELECTED_SYSTEMS[@]+"${SELECTED_SYSTEMS[@]}"}; do
            if [ -f "$SRC_ROOT/_catalog/$system.txt" ]; then
                cp -f -- "$SRC_ROOT/_catalog/$system.txt" "$DEST/_catalog/"
                catalog_copied=$((catalog_copied + 1))
            fi
        done
    fi
fi

echo ""
echo "Done. Copied $copied artwork files (+ $catalog_copied catalog manifests) into $(cd "$DEST" && pwd)"
echo "Next step: copy the '$DEST' folder directly to the root of your SD card,"
echo "so paths look like /pixelcade/mame/pacman.png on the card."
