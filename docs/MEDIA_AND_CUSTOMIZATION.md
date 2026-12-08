# SD Card Structure, Media & Customization (GIFs, MUGEN, Fonts)

🇬🇧 English | 🇫🇷 [Français](MEDIA_AND_CUSTOMIZATION_FR.md) | 🇪🇸 [Español](MEDIA_AND_CUSTOMIZATION_ES.md)

## Table of Contents

- [SD Card Structure](#sd-card-structure)
- [Configuration (`config/`)](#configuration-config)
- [MUGEN Sprite Extraction (The `mugen_extractor.py` Script)](#mugen-sprite-extraction-the-mugen_extractorpy-script)
- [GIF Playlists (Automatic Discovery)](#gif-playlists-automatic-discovery)
- [Custom Fonts (BDF → AMF conversion)](#custom-fonts-bdf--amf-conversion)

---

## SD Card Structure
Format your SD card to **FAT32** or **exFAT**. Your SD card should look like this:
```
SD:/
  ├─ config/
  │   ├─ network.json     <- Wi-Fi (ssid/password), MQTT & Showcase settings
  │   ├─ hardware.json    <- Panel size (width/height/chainLength), color depth & driver
  │   ├─ system.json      <- Timezone, language, night mode & API auth
  │   ├─ playlist.json    <- Idle rotation order & durations
  │   └─ instances/       <- Per-engine settings (*.json)
  ├─ gifs/
  │   └─ mario.gif
  ├─ fighters_32/
  │   ├─ backgrounds/
  │   │   └─ stage1.raw
  │   └─ ryu/
  │       ├─ idle.fgt
  │       └─ attack.fgt
  └─ fighters_64/
      └─ (same structure for 64px tall panels)
```
*Note: The `www/` folder is no longer required on the SD card as the Web UI is now baked directly into the ESP32 firmware! If you are upgrading from v3 with an existing root `config.json`, it is automatically migrated into `config/` on boot.*

## Configuration (`config/`)
The `config/` folder located at the root of your SD card splits settings by domain: `config/network.json` (Wi-Fi credentials, MQTT, Showcase), `config/hardware.json` (Matrix dimensions, color depth, driver), `config/system.json` (timezone, language, night mode), `config/playlist.json` (idle rotation order), and `config/instances/*.json` (individual engine configurations).
Open the files provided in `release/sdCard/config/` (or see `CONFIGURATION.md`) to explore all available options.

## MUGEN Sprite Extraction (The `mugen_extractor.py` Script)
To display fighters in the `SPRITES` module, the ESP32 expects `.fgt` raw files. Since the ESP32 is not powerful enough to decode complex MUGEN character formats natively, we provide both **ready-to-use SD packs** and a custom Python script to convert your own characters with perfect bounding boxes and virtual ground values.

> 💡 **Ready-to-Use Packs (No Python Required):** Download **[⬇️ `fighters_32_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_32_esp32.zip)** (`64×32`, `128×32` & vertical TATE) or **[⬇️ `fighters_64_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_64_esp32.zip)** (`128×64` & `256×64` HD on ESP32-S3 PSRAM) and extract directly to the root of your SD card (`SD:/fighters_32/` or `SD:/fighters_64/`).

### How to use the extractor:
1. Make sure you have Python 3 installed with the `Pillow` library (`pip install Pillow`), or just run `mugen_extractor/start_extractor.sh`/`.bat` which sets this up for you automatically.
2. Download and unzip **[`ArcadeMatrix-tools.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)**, then open the `mugen_extractor/` folder (or `tools/mugen_extractor/` in the source repository).
3. Run the script, pointing `--src` at your MUGEN `chars/` folder:
   ```bash
   python mugen_extractor.py --src /Path/To/Your/Mugen/chars --dest ./fighters_32
   # Or with custom scaling (e.g., --scale 0.5 to scale down by 50% saving 75% RAM):
   python mugen_extractor.py --src /Path/To/Your/Mugen/chars --dest ./fighters_64 --scale 0.5
   ```
4. The script generates `.fgt` files along with an `index.txt`/`index.json` manifest in the `--dest` folder. Run it twice (with `--dest ./fighters_32` and `--dest ./fighters_64`) if you want assets for both matrix sizes.
5. Copy the resulting `fighters_32/` or `fighters_64/` folder to your SD card.

For full details, please read the documentation inside `tools/mugen_extractor/README.md`.

### Sprite Backgrounds
Fighters and the Date engine can display an optional arena backdrop by placing a raw image file (e.g., `stage1.raw`) in `SD:/fighters_32/backgrounds/` and selecting it via the `bg_sprite` option on your `date` instance in `config/instances/date_main.json` (or from the Web UI):
```json
{
  "instance_id": "date_main",
  "engine_id": "date",
  "config": {
    "bg_sprite": "stage1.raw"
  }
}
```

## GIF Playlists (Automatic Discovery)
The ESP32 firmware dynamically scans your SD card `/gifs/` and `/gifs_tate/` folders and supports background re-indexing directly from the Web UI (`POST /api/gifs/reindex`) — no manual indexing scripts required!

> [!TIP]
> **Web UI File Manager & Uploader (No SD card removal needed!):**
> You can now manage playlists, create/delete folders, rename items, and upload animated GIFs directly through the browser using the Web UI **GIF File Manager** card with native Horizontal / Vertical orientation support, with automatic background re-indexing — implemented by [@TooncesToo](https://github.com/TooncesToo)!

1. Simply organize your GIFs into subfolders under `gifs/` on your SD card, e.g. `gifs/mario/`, `gifs/sonic/`.
2. The Web UI automatically detects them as selectable playlists (and optional offline scripts in `tools/gif_indexation/` remain available if preparing an SD card in bulk on a PC).
3. Loose `.gif` files placed directly at the root of `gifs/` are always played by default.

## Custom Fonts (BDF → AMF conversion)
The Clock, Date, and scrolling Message can use custom bitmap fonts loaded from the SD card instead of the ~6 fonts compiled into the firmware, using the same `.bdf` fonts `ArcadeMatrix_RPi` already ships. The ESP32 has no on-device BDF parser though, so they must be converted to the compact `.amf` format first.

1. Copy your `.bdf` font(s) into the `fonts/` folder on your SD card.
2. Run the batch converter (included in [`ArcadeMatrix-tools.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)):
   ```bash
   python3 font_conversion/generate_fonts.py /Volumes/SDCARD   # pass the SD root or its fonts/ folder
   ```
   (No external dependencies required. Standard Python only — or convert a single file with `python3 bdf_to_amfont/bdf_to_amfont.py input.bdf output.amf`.)
3. This converts each `.bdf` to an equivalently named `.amf` in-place. The resulting fonts immediately appear in the Web UI Settings page (Clock/Date "Font" dropdowns) - no restart required.

For full details, check `tools/font_conversion/README.md` and `tools/bdf_to_amfont/README.md`.
