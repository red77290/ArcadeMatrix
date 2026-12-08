# ArcadeMatrix Asset Preprocessing Pipeline

This document describes the offline asset optimization pipeline for ArcadeMatrix ESP32.

---

## Table of Contents

- [💡 Why Preprocess Assets Offline?](#-why-preprocess-assets-offline)
- [🕹️ 1. MUGEN Sprites (`.fgt`)](#-1-mugen-sprites-fgt)
- [🔤 2. Custom Bitmap Fonts (`.amf`)](#-2-custom-bitmap-fonts-amf)
- [🎬 3. GIF Playlists & Animations (Horizontal & Vertical)](#-3-gif-playlists--animations-horizontal--vertical)
- [🖼️ 4. Raw RGB565 Marquees (`.raw`)](#-4-raw-rgb565-marquees-raw)
- [⚡ 5. Offline In-Game Showcase GIF Packs (`/showcase` & `/showcase_tate`)](#-5-offline-in-game-showcase-gif-packs-showcase--showcase_tate)

---

## 💡 Why Preprocess Assets Offline?

The ESP32 is a high-performance microcontroller, but its RAM and CPU clock are limited compared to a PC or Raspberry Pi.

Rather than making the ESP32 decode heavy image formats or complex animation scripts in real time, ArcadeMatrix relies on a strict philosophy: **Pre-process offline on PC, stream ultra-fast on ESP32**.

---

## 🕹️ 1. MUGEN Sprites (`.fgt`)

The Python script `tools/mugen_extractor/mugen_extractor.py` converts MUGEN character files (`.sff`, `.air`) into optimized `.fgt` binary files.

- **Extraction**: Master palette decoding and key animation selection (`walk`, `attack`, `hit`, `win`, `special1-3`, `super1-3`, `fall`).
- **Virtual Ground**: Calculates a uniform ground axis (`ground_y`) to prevent sprite jitter during attack moves.
- **Scaling (`--scale`)**: Custom scaling factor (e.g. `--scale 0.5` cuts sprite dimensions by half and saves 75% RAM).
- **Indexing**: Generates `index.txt` (read by `FighterEngine.cpp` on ESP32) and `index.json` (read by Raspberry Pi).

```bash
# Example conversion for 64px panels at scale 0.5:
python3 tools/mugen_extractor/mugen_extractor.py --src /path/to/mugen/chars --dest /Volumes/SDCARD/fighters_64 --scale 0.5
```
---

## 🔤 2. Custom Bitmap Fonts (`.amf`)

The script `tools/bdf_to_amfont/bdf_to_amfont.py` converts standard `.bdf` bitmap fonts into the compact `.amf` binary format (ArcadeMatrix Font).

- **Performance Gain**: Instant binary decoding without text BDF parsers in RAM.
- **Usage**: Drop your `.bdf` files into `/fonts/` on the SD card and run the script. Generated `.amf` fonts appear live in the WebUI dropdowns for Clock and Date.

```bash
python3 tools/bdf_to_amfont/bdf_to_amfont.py /Volumes/SDCARD
```

---

## 🎬 3. GIF Playlists & Animations (Horizontal & Vertical)

- **Dual Orientation Storage**:
  - 🖥️ **Horizontal (YOKO)**: `/gifs/<folder>/` (e.g. `/gifs/arcade`, `/gifs/nintendo`).
  - 📱 **Vertical (TATE)**: `/gifs_tate/<folder>/` (e.g. `/gifs_tate/shmup`, `/gifs_tate/pinball`).
- **Auto Resolution Switch**: Firmware automatically plays vertical animations on portrait/vertical displays, and horizontal animations on landscape displays.
- **Indexing**: `tools/gif_indexation/generate_index.sh` (or `.ps1`) creates `index.txt` in each subfolder for $O(1)$ fast random access, and `playlists.json` for the Web UI.

---

## 🖼️ 4. Raw RGB565 Marquees (`.raw`)

- **Format**: Raw RGB565 little-endian pixels (exactly `width * height * 2` bytes).
- **Usage**: Displaying static battle stage backgrounds (`SD:/fighters_32/backgrounds/stage1.raw`) or POSTing live marquees over REST via `POST /api/marquee`.

---

## ⚡ 5. Offline In-Game Showcase GIF Packs (`/showcase` & `/showcase_tate`)

- **Purpose**: Instant `0 ms` zero-network In-Game Showcase synchronization (Info Card + Description + Artwork + Gameplay Video) on Recalbox, Batocera, and RetroPie without requiring a live `dmd_media_showcase` server at runtime.
- **Directory Layout** (generated automatically from `gamelist.xml` via `dmd_media_showcase` Tab #7):
  - 🖥️ **Horizontal (YOKO)**: `/showcase/<system>/<rom_stem>.gif` (e.g. `/showcase/snes/smw.gif`, `/showcase/neogeo/mslugx.gif`).
  - 📱 **Vertical (TATE)**: `/showcase_tate/<system>/<rom_stem>.gif` (falls back automatically to `/showcase/<system>/<rom_stem>.gif`).
- **Encoding & Cycle Modes**: 24-bit `RGB888` `.gif` (`-gifflags -offsetting-transdiff`), honoring `ingame_cycle_mode` (`once`, `alternating` every `ingame_marquee_interval_sec`, or `loop`) and automatically falling back to the remote Showcase server only when a game has no local offline `.gif`.
