# ArcadeMatrix - Sample SD Card

🇬🇧 English | 🇫🇷 [Français](README_FR.md) | 🇪🇸 [Español](README_ES.md)

This folder is a ready-to-use starting point for your SD card: copy its contents to the root of
a **FAT32**-formatted SD card, optionally edit your Wi-Fi credentials in `config/network.json` (or leave them blank to set Wi-Fi on first boot via the built-in `ArcadeMatrix` Wi-Fi / password `12345678` at `http://192.168.4.1`, and adjust panel geometry in `config/hardware.json` if needed), and you're ready to boot.

```
sdCard/
  ├─ config/                <- modular domain settings (v4.0+)
  │    ├─ hardware.json     <- panel dimensions, color depth, driver chip, pin settings
  │    ├─ system.json       <- timezone, night mode, brightness, language
  │    ├─ network.json      <- Wi-Fi credentials (ssid/password) and MQTT/Showcase settings
  │    ├─ playlist.json     <- engine rotation sequence and intervals
  │    └─ instances/        <- individual engine configurations (*.json)
  ├─ gifs/                  <- sample GIF playlist manifest (see docs/... or gif_indexation/ below)
  ├─ gifs_tate/             <- vertical (Tate) library (e.g. 32x128 sample for rotated panels)
  ├─ fighters_32/           <- sample MUGEN sprite export for 32px-tall matrices
  ├─ fighters_64/           <- sample MUGEN sprite export for 64px-tall matrices
  ├─ fonts/                 <- custom bitmap fonts
  └─ gif_indexation/        <- PC-side tool, NOT required on the SD card itself (see below)
```

## Table of Contents

- [Optional Ready-to-Use Fighter Packs (`fighters_32_esp32.zip` & `fighters_64_esp32.zip`)](#optional-ready-to-use-fighter-packs-fighters_32_esp32zip--fighters_64_esp32zip)
- [About `gif_indexation/`](#about-gif_indexation)

---

## Optional Ready-to-Use Fighter Packs (`fighters_32_esp32.zip` & `fighters_64_esp32.zip`)
To keep `ArcadeMatrix-sdcard.zip` lightweight, pre-extracted MUGEN fighter sprites (`.fgt` + `index.txt` / `index.json`) are provided as optional standalone downloads — extract them directly to the root of your SD card (`SD:/fighters_32/` or `SD:/fighters_64/`), no Python needed:
- **[⬇️ Download `fighters_32_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_32_esp32.zip)** — for **32px-tall** matrices (`64×32`, `128×32`) & vertical **TATE** panels (`32×128`, `64×128`) on Classic ESP32 & ESP32-S3.
- **[⬇️ Download `fighters_64_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_64_esp32.zip)** — for **64px-tall HD** matrices (`128×64`, `256×64`) on ESP32-S3 (with PSRAM).

## About `gif_indexation/`
This subfolder is a convenience copy of `tools/gif_indexation/` from the main repository - the
scripts that regenerate `gifs/playlists.json` after you add/remove GIF folders. **They run on
your computer (macOS/Linux/Windows), not on the ESP32**, so you don't strictly need to copy this
subfolder onto the SD card - it's bundled here purely so you have everything in one download
without needing to clone the full source repository. See `gif_indexation/README.md` for usage.

---
*For the full setup guide, see the main repository's `docs/GETTING_STARTED.md`.*
