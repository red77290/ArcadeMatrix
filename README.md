# ArcadeMatrix

🇬🇧 English | 🇫🇷 [Français](README_FR.md) | 🇪🇸 [Español](README_ES.md)

[![Telegram Community](https://img.shields.io/badge/Telegram-Join%20Community-2CA5E0?style=for-the-badge&logo=telegram&logoColor=white)](https://t.me/+DrSdAO8UMUViNmE0)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20Project-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/red1l)

💬 **Telegram Community:** [https://t.me/+DrSdAO8UMUViNmE0](https://t.me/+DrSdAO8UMUViNmE0)  
📺 **Video Demo / Présentation :** https://youtu.be/2sA5wLVozRQ?si=T1gn6MYDwpq2-54c

Welcome to the open-source ESP32 firmware for HUB75 LED matrix displays! This project allows you to display Arcade clocks, animated GIFs, live weather, and even **MUGEN fighting game sprites** simulated directly on a real LED matrix.

---

> [!TIP]
> ## 🆕 NEW TO LED MATRICES? Start Here! (Hardware, Wiring, Panels & `5V` Power)
> **Not sure which controller board to buy, which panels to pick, how many Amps at `5V` you need, or how to configure Wi-Fi?**
>
> ### 👉 **[📖 OPEN THE BEGINNER'S GUIDE & FULL-COLOR SCHEMATICS (`BEGINNER_GUIDE.md`)](docs/BEGINNER_GUIDE.md)**
>
> - 🔌 **3 Hardware Setups**: solderless ribbonless sandwich with **[Mortaca](https://www.mortaca.com/)** / **[BenFactory](https://benfactory.fr/categorie-produit/carte-arcade/)** (`128×32` max), all-in-one **[Waveshare ESP32-S3](https://www.waveshare.com/esp32-s3-rgb-matrix.htm)** *(plugs straight onto the panel's rear HUB75 + `256×64` HD & bonus features)*, or **full-color DIY soldering diagrams** (`ESP32-S3 N16R8` or `Classic ESP32`).
> - 🧩 **Panels & `5V` Amperage**: size equivalences (`128×64 P2` = `P4` size, `P2.5` = `P5` size), **USB-C `5V / 3A`** up to `128×32`, and **exact Amperage (`5A` to `30A`)** per panel configuration above that.
> - 📝 **First Boot**: mandatory Wi-Fi (`ssid` / `password`) edit inside `config/network.json` on the MicroSD card, 1-click Web flash, and live control at `http://arcadematrix.local`.

---

> [!IMPORTANT]
> ### ⚡ One-Click Web Installer (Browser Flash)
> Flash your ESP32 board directly from your web browser (Chrome / Edge / Opera) in one click with zero software to install!
> 
> 👉 **[🚀 Launch ArcadeMatrix Web Installer](https://red77290.github.io/ArcadeMatrix/)**
> 
> | Firmware Version | Compatible Hardware Board | Max Resolution | Web Installer Button |
> | :--- | :--- | :---: | :--- |
> | **Classic ESP32 (`esp32dev`)** | 30-pin ESP32 DevKit V1 / WROOM-32 (Mortaca, BenFactory, or DIY — no PSRAM) | **`128×32` max** | **`Standard ESP32`** |
> | **Generic ESP32-S3 (`esp32s3_n16r8`)** | 44-pin ESP32-S3-DevKitC-1 DIY (8/16 MB Quad Flash + 8 MB Octal PSRAM) | **Up to `256×64` HD** | **`ESP32-S3 (N16R8 / N8R8)`** |
> | **Waveshare ESP32-S3 (`esp32s3_waveshare`)** | All-in-one Waveshare ESP32-S3-RGB-Matrix (32 MB Flash + 16 MB PSRAM `N32R16V`) | **Up to `256×64` HD** | **`Waveshare ESP32-S3 (N32R16V)`** |

---

## 💾 Releases & SD Card Kit

**[⬇️ Download Latest Pre-built Release & SD Card Kit](https://github.com/red77290/ArcadeMatrix/releases/latest)**
- **Firmware Bundles**: Pick `ArcadeMatrix-esp32dev.zip`, `ArcadeMatrix-esp32s3_n16r8.zip`, or `ArcadeMatrix-esp32s3_waveshare.zip` depending on your board (contains `firmware-*.bin`, `bootloader-*.bin`, `partitions-*.bin`, and `boot_app0.bin` for manual `esptool.py` flashing - see [Getting Started](docs/GETTING_STARTED.md#flashing-a-pre-built-release)).
- **SD Card Starter Kit (`ArcadeMatrix-sdcard.zip`)**: [⬇️ Direct Download](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-sdcard.zip) — Ready-to-copy root folder structure containing the modular `config/` folder (`network.json`, `hardware.json`, `system.json`, `playlist.json`, `instances/`), GIF/MUGEN asset folders, and playlist indexing scripts.
- **PC & Console Companion Tools (`ArcadeMatrix-tools.zip`)**: [⬇️ Direct Download](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip) — Standalone archive (no need to clone or download the source code) bundling Recalbox / Batocera / RetroPie sync installers (`recalbox_daemon/`), Pixelcade marquee sync (`pixelcade_sync/`), MUGEN sprite extractor (`mugen_extractor/`), BDF→AMF font converters (`font_conversion/`, `bdf_to_amfont/`), bulk GIF playlist indexer (`gif_indexation/`), and Home Assistant blueprints (`home_assistant/`).


## 🕹️ Built-in Engines & Hardware Simulations

Every engine in ArcadeMatrix is engineered with **zero dynamic allocations and zero mutex contention** on the Core 1 hot-path, guaranteeing a rock-solid 60 FPS refresh rate. Below are hardware-accurate simulations of each engine running on physical HUB75 displays:

| Engine / ID | Hardware Simulation | Description & Key Features |
| :--- | :---: | :--- |
| **Desk Master Dashboard**<br>`dashboard` | <img src="docs/assets/engines/engine_dashboard.png" width="240" alt="Dashboard Engine"> | Complete horizontal desk deck with handcrafted analog watch dial, smooth sweeping second hand, world clocks, SHTC3 indoor climate, and live Binance cryptos & Yahoo Finance stocks ticker. |
| **Retro Game Clock**<br>`clock` | <img src="docs/assets/engines/engine_clock.png" width="240" alt="Retro Clock"><br><br>[👉 **View 10+ Retro Clocks Showcase ➔**](#-legendary-retro-game-clocks-showcase--hardware-simulations) | Signature animated retro arcade and console clocks (Metal Slug, Castlevania, Mario, Mega Man, Sonic, Pokédex, Pac-Man, Tetris, World Clock, Matrix Rain...) with 100% bit-perfect sprites. |
| **WebRadio & Music Player**<br>`music_player` | <img src="docs/assets/engines/engine_music.png" width="240" alt="Music Engine"> | Autonomous streaming audio with linear real-time MP3 decoding (`minimp3`), Everest ES8311 I2S DAC output, album artwork, and dynamic 64-band audio visualizer. |
| **Spotify Now Playing**<br>`spotify` | <img src="docs/assets/engines/engine_spotify.png" width="240" alt="Spotify Engine"> | Real-time track display with full-color album artwork, scrolling artist/title, animated mini equalizer bars, and track progress. |
| **Google Cast & Nest**<br>`google_cast` | <img src="docs/assets/engines/engine_googlecast.png" width="240" alt="Google Cast Engine"> | Automatic mDNS discovery of Google Home / Nest Audio devices with live streaming media artwork, volume, and playback progress. |
| **Crypto Ticker & Chart**<br>`crypto` | <img src="docs/assets/engines/engine_crypto.png" width="240" alt="Crypto Engine"> | Live Binance / CoinGecko prices, 24h change badge, and real-time historical sparkline charts with smart TTL caching. |
| **Stock Market Ticker**<br>`stock` | <img src="docs/assets/engines/engine_stock.png" width="240" alt="Stock Engine"> | Real-time quotes from Yahoo Finance, 1D % badges, and intraday sparkline area charts for NASDAQ/S&P stocks and ETFs. |
| **Weather Forecast**<br>`weather` | <img src="docs/assets/engines/engine_weather.png" width="240" alt="Weather Engine"> | Live outdoor conditions, high/low temperatures, humidity, wind, and animated retro icons via OpenWeatherMap & Open-Meteo. |
| **Climate Sensor**<br>`temp` | <img src="docs/assets/engines/engine_temp.png" width="240" alt="Temp Engine"> | Real-time indoor temperature (°C/°F) and relative humidity via on-board SHTC3 I2C sensor with dynamic comfort indicators. |
| **SPL Decibel Meter**<br>`decibelMeter` | <img src="docs/assets/engines/engine_decibel.png" width="240" alt="Decibel Engine"> | Calibrated SPL ambient noise monitoring with reactive arcade smileys, top VS fighting healthbar gauge, and segmented VU meter. |
| **System Telemetry HUD**<br>`system_info` | <img src="docs/assets/engines/engine_sysinfo.png" width="240" alt="SysInfo Engine"> | Real-time dual-column monitor of CPU usage (%), RAM (%), SoC hardware temperature (°C/°F), and Uptime with vibrant gauge bars. |
| **Live News Ticker**<br>`gnews` | <img src="docs/assets/engines/engine_gnews.png" width="240" alt="GNews Engine"> | Real-time breaking headlines with topic pills (`[TECH]`, `[WORLD]`, `[BIZ]`), live pulsing red beacon, and smooth sub-pixel scrolling ticker. |
| **Home Assistant & MQTT**<br>`mqttdata` | <img src="docs/assets/engines/engine_mqttdata.png" width="240" alt="MQTT Data Engine"> | Stream Home Assistant dashboards, sensor values, 24h historical charts, and local weather via MQTT with ready-to-use blueprints. |
| **Audio Visualizer**<br>`audiovisualizer` | <img src="docs/assets/engines/engine_visualizer.png" width="240" alt="Visualizer Engine"> | Real-time 32-band rainbow spectrum bars with peak hold dots, oscilloscope waveforms, and radial audio reactive modes. |
| **Animated GIF Player**<br>`gifs` | <img src="docs/assets/engines/engine_gif.png" width="240" alt="GIF Engine"> | Smooth 60 FPS playback of retro animations and SD card playlists with zero-copy DMA canvas acceleration. |
| **Scrolling Text Banner**<br>`message` | <img src="docs/assets/engines/engine_message.png" width="240" alt="Message Engine"> | Customizable dot-matrix marquee signs with glowing amber typography, multiple scroll directions, and REST API triggers. |
| **Arcade Cabinet Marquee**<br>`marquee` | <img src="docs/assets/engines/engine_marquee.png" width="240" alt="Marquee Engine"> | Displays official illuminated arcade marquees via Pixelcade integration for Batocera, Recalbox, and RetroPie gaming setups. |
| **Retro Games Showcase**<br>`retro_games` | <img src="docs/assets/engines/engine_retrogames.png" width="240" alt="Retro Games Showcase Engine"> | Streams authentic retro console & arcade box art, metadata badges, localized synopses, and 30 FPS RGB565 gameplay videos.<br>✨ **Powered by the [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase) companion app** on your LAN (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, launch & run). |
| **Movie Showcase**<br>`movie_showcase` | <img src="docs/assets/engines/engine_movieshowcase.png" width="240" alt="Movie Showcase Engine"> | Cinema poster & trailer showcase streaming TMDB/TVDB movie posters, ratings, localized synopses, and 30 FPS RGB565 trailers.<br>✨ **Powered by the [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase) companion app** on your LAN (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, launch & run). |
| **Series Showcase**<br>`series_showcase` | <img src="docs/assets/engines/engine_seriesshowcase.png" width="240" alt="Series Showcase Engine"> | TV series showcase displaying show posters, release year, star ratings, localized synopses, and 30 FPS RGB565 trailer streams.<br>✨ **Powered by the [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase) companion app** on your LAN (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, launch & run). |
| **Anime Showcase**<br>`anime_showcase` | <img src="docs/assets/engines/engine_animeshowcase.png" width="240" alt="Anime Showcase Engine"> | Anime & manga showcase powered by AniList/Jikan/Kitsu metadata with cover art, localized synopses, and 30 FPS RGB565 video previews.<br>✨ **Powered by the [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase) companion app** on your LAN (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, launch & run). |
| **Calendar & Date**<br>`date` | <img src="docs/assets/engines/engine_date.png" width="240" alt="Date Engine"> | Large arcade-styled date with 3D Capcom/Nintendo drop shadows, multi-language support (EN, FR, ES), and NTP/RTC DS3231 synchronization. |
| **Connected Agenda (iCal / .ics)**<br>`agenda` | <img src="docs/assets/engines/engine_agenda.png" width="240" alt="Agenda Engine"> | Dual-calendar RFC 5545 `.ics` / `webcal://` synchronization (Google, Apple iCloud, Outlook, Nextcloud, Proton) with persistent SD binary cache (`agenda_<id>.bin`), contextual arcade pixel-art icons, imminent countdown alerts, and sleeping Metool `FREE PLAY` chill mode. |
| **High Scores & RetroAchievements**<br>`sync_celebration` | <img src="docs/assets/engines/engine_sync_celebration.png" width="240" alt="Sync Celebration Engine"> | Live arcade `Hall of Fame` high score podiums, RPG-style `RetroAchievements` XP bars, and preemptive 60 FPS `Q8.8` fireworks + system-matched hero celebrations (`Priority 55`) when unlocking achievements or beating a Top 3 arcade record on Recalbox, Batocera, or RetroPie. |

> [!NOTE]
> **Hardware Rendering Notice:** The engine preview displays and clock showcase posters shown in this documentation are high-fidelity software simulations designed to illustrate visual layouts, animations, and telemetry widgets. Actual hardware rendering on a physical HUB75 LED matrix panel may differ depending on LED pitch, optical acrylic diffusion, viewing distance, and ambient brightness.

---

## 🎮 Legendary Retro Game Clocks (Showcase & Hardware Simulations)

> [!NOTE]
> All clock screen previews below are software simulations. Real-life hardware rendering on physical RGB LED panels may have subtle differences in color temperature, brightness, and optical diffusion.

> [!IMPORTANT]
> **Hardware Profile Availability (ESP32-S3 vs ESP32 Standard):**
> Due to high-resolution Flash ROM asset footprints on boards with 4 MB Flash, **Metal Slug** (Theme 41), **Pokédex** (Theme 32), **World Clock** (Theme 33), and **Words Clock** (Theme 37) are exclusive to **ESP32-S3 boards (16 MB Flash)**. On classic ESP32 DevKit boards, selecting these themes automatically falls back gracefully to the standard Arcade Clock.

ArcadeMatrix includes a signature collection of handcrafted, hardware-synchronized retro arcade and console clocks rendered with 100% bit-perfect original sprites in full 60 FPS, with zero dynamic allocations on the Core 1 hot-path:

### 1. Metal Slug: Super Vehicle-001 (SNK Neo Geo) — Theme 41 *(ESP32-S3 only)*
*Authentic SNK Neo Geo pixel art with Arabian desert bazaar backdrop, Marco Rossi combat animations, Rebel Di-Cokka tank, patrol helicopter, and heavy machine gun firefights.*
![Metal Slug Clock](docs/assets/clocks/poster_metal_slug.png)

### 2. Castlevania (Konami NES) — Theme 31
*Gothic clock tower Belfry with Simon Belmont climbing the grand stone staircase toward Dracula's chamber, authentic pedestal torch, flapping vampire bat across the blood moon, and high-legibility ivory digits.*
![Castlevania Clock](docs/assets/clocks/poster_castlevania.png)

### 3. Super Mario Bros (NES) — Theme 30
*Mushroom Kingdom Overworld with 100% authentic SMB1 brick blocks; Mario runs across the screen and jumps under the digit block to trigger an elastic bounce and digit flip (with green Koopa shell kick and gold coin pop in 128x32 compact mode).*
![Super Mario Bros Clock](docs/assets/clocks/poster_super_mario.png)

### 4. Mega Man (Capcom NES) — Theme 35
*Capcom Wily Castle fortress with separated technical platforms, life gauge, sleeping Metool, and Mega Man firing his Buster shot at the minute pod.*
![Mega Man Clock](docs/assets/clocks/poster_megaman.png)

### 5. Sonic The Hedgehog (Sega Genesis) — Theme 39
*Green Hill Zone checkered platforms, spinning gold rings, red spring, Motobug badnik, and Sonic idle/spin-dash jumping animations.*
![Sonic The Hedgehog Clock](docs/assets/clocks/poster_sonic.png)

### 6. Pokémon Pokédex (Nintendo Game Boy) — Theme 32 *(ESP32-S3 only)*
*Authentic dual-screen Pokédex (Pocket Index) interface with creature inspection viewport, animated Pikachu sprite, PKMN font digital clock, live seconds telemetry bar, and blinking LED status sensor.*
![Pokédex Clock](docs/assets/clocks/poster_pokedex.png)

### 7. Pac-Man Arcade (Namco 1980) — Theme 26
*Original Namco arcade maze with blue neon corridors, energizers, dots, animated Pac-Man, and 4 chasing ghosts (Blinky, Pinky, Inky, Clyde).*
![Pac-Man Clock](docs/assets/clocks/poster_pacman.png)

### 8. Russian Tetris (Alexey Pajitnov / Game Boy) — Theme 23
*Legendary falling block puzzle with dynamic 3D-beveled mino bricks (I, J, L, O, S, T, Z) cascading down to assemble the hours and minutes in real-time.*
![Tetris Clock](docs/assets/clocks/poster_tetris.png)

### 9. World Clock & Solar Terminator — Theme 33 *(ESP32-S3 only)*
*High-resolution continental world map with dynamic day/night solar terminator calculating real-time solar declination, local meridian marker, and dual UTC/local time.*
![World Map Clock](docs/assets/clocks/poster_worldmap.png)

### 10. True Matrix Rain (The Wachowskis 1999) — Theme 21
*Iconic digital rain with phosphor green glyph cascades, randomized drop speeds, blazing white lead heads, fading persistence trails, and glowing neon clock digits.*
![Matrix Rain Clock](docs/assets/clocks/poster_matrix_rain.png)

---

## 🚀 Universal Engine Compatibility: Auto Depth & Auto Buffer

ArcadeMatrix features an advanced, memory-aware execution pipeline that allows all 22 engines (including heavy engines like `AnimatedGIF`, `Stock`, `Crypto`, `MUGEN`, and the 4 `Media Showcase` video streaming engines) to run on **classic ESP32 DevKit boards with 0 KB PSRAM** as well as flagship **ESP32-S3 boards with 16 MB PSRAM**:

- **🎨 Auto Color Depth (`dynamic_color_depth`)**:
  - **Rich 8-Bit Visuals by Default**: Clocks, fighting game animations, visualizers, messages, and marquees render at maximum 8-bit color depth (up to 256 brightness levels per RGB channel).
  - **Dynamic Sandbox Memory Reclamation**: When network engines (`stock`, `crypto`, `weather`, `gnews`) need to perform HTTPS requests, the HUB75 DMA engine temporarily downshifts to 4 bits under hardware blanking. This instantly frees **16 to 24 KB of contiguous DMA DRAM**, ensuring plenty of room for TLS handshakes and chunked JSON parsing without memory fragmentation.
  - **0 ms Instant Transitions**: When stock quotes, crypto prices, and sparkline charts are fresh in cache (`needsTlsFetch() == false`), the downshift is skipped completely. Stock and Crypto activate immediately in **full 8 bits with 0 ms transition time (zero display blanking)**.

- **⚡ Auto Buffering Pipeline (`render_pipeline: auto`)**:
  - **PSRAM Acceleration**: On ESP32-S3 boards, allocates a 16-bit canvas in PSRAM with double DMA buffers (`canvas_double`) for buttery-smooth 60 FPS tear-free rendering.
  - **SRAM1 Canvas Isolation**: On classic ESP32 chips, allocates the 8 KB off-screen canvas in **SRAM1** (non-DMA, CPU-only DRAM) during early boot before Wi-Fi and WebServer start. This preserves **8,192 bytes of contiguous DMA-capable memory in SRAM2**, preventing memory starvation.
  - **Tear-Free Single DMA**: Uses `Hub75BulkEncoder` sequential row bursts to commit frames atomically, eliminating scanline tearing even on single-buffered displays.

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
Open the files provided in `release/sdCard/config/` (or see `docs/CONFIGURATION.md`) to explore all available options.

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

## 🎬 Turnkey Media Discovery — Zero Config ([dmd_media_showcase](https://github.com/red77290/dmd_media_showcase))
The 4 Showcase engines (`retro_games`, `movie_showcase`, `series_showcase`, `anime_showcase`) pair with the **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** companion application running on a machine on your local network (Windows PC, Mac, Linux, NAS, or Docker) to stream zero-repetition RGB565 posters, panoramas, localized synopses (`en`, `fr`, `es`, `de`, `it`), and 30 FPS videos with zero files to prepare:
1. **0 config — launch the executable and it runs:** download **[the latest release](https://github.com/red77290/dmd_media_showcase/releases/latest)** and run **`dmd-media-showcase.exe`** (Windows `.zip`), **`DMD Media Showcase.app`** (macOS `.dmg`), `./start_showcase.sh` (Linux), or the Docker container. Encrypted API keys and tools are already bundled inside, and it automatically advertises itself as `http://dmdmediashowcase.local:8890`.
2. **Flip the toggle ON in your DMD:** in the ArcadeMatrix Web UI **Settings** tab (`MQTT & API` -> **🎬 DMD Media Showcase**), `http://dmdmediashowcase.local:8890` is already pre-filled (`showcase.enabled = false` by default). Toggle **Enable DMD Media Showcase** ON, click **Save Showcase Settings**, and verify the **`🟢 Communication OK (v3.0.0)`** badge.
3. **Enjoy & explore the built-in Web App whenever you want:** add `retro_games`, `movie_showcase`, `series_showcase`, or `anime_showcase` to your rotation (`selfPaced = true`, completing the full Poster + Synopsis + Panorama + Video Clip sequence cleanly before advancing). To customize visuals (Card Studio & live LED simulator, system/genre/decade tags, on-demand search, source priority) or check live **monitoring**, simply open the Web App at `http://dmdmediashowcase.local:8890/`.

## 🕹️ Recalbox, Batocera & RetroPie Sync + In-Game Showcase (Marquees, Cards & Gameplay Videos)

ArcadeMatrix synchronizes in real time with **Recalbox**, **Batocera** (`v33+` for menu browsing), and **RetroPie** consoles to bring your arcade cabinet or gameroom to life:

### ✨ How It Works in Practice
1. **Menu Browsing (`0 ms` Instant Marquee, Zero Showcase Traffic)**: While scrolling through systems and games on your console, ArcadeMatrix immediately displays the corresponding Pixelcade marquee artwork from local storage with zero delay and **`0` HTTP requests** to Showcase.
2. **Launching a Game (Seamless In-Game Showcase)**:
   - The moment you launch a game, the **classic marquee appears immediately** (no black screen or `"Waiting for content"` message).
   - **Offline In-Game Showcase (`0 ms`, Zero Server Needed)**: If you exported an Offline Recalbox/Batocera pack from **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** Tab #7 onto your SD card (`/showcase/<system>/<rom>.gif`, or `/showcase_tate/<system>/<rom>.gif` in TATE), `FrontendSync` plays the 24-bit `RGB888` `.gif` presentation directly from SD with **`0` network calls** — even when no Showcase server is running!
   - **Live Remote Fallback**: Otherwise, if **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** is enabled on your network and **In-Game Showcase** is turned on, Showcase prepares the launched game's full presentation on an isolated `{dmd_id}_sync` slot using dual lookup (`game` ROM basename + console `title` `fallback_query`, without disturbing autonomous `retro_games` rotation) — **Animated Info Card** + **Boxart/Marquee/Screenshot Panoramas** + **Gameplay Video** — and smoothly takes over the DMD as soon as Frame 0 is ready.
   - Choose how the display behaves while you keep playing:
     - **Play Once then Keep Marquee**: Plays the Showcase presentation once, then leaves the game's static marquee on screen.
     - **Alternate Marquee & Showcase**: Alternates between the Showcase sequence and a configurable pause on the classic marquee (e.g. `45s`).
     - **Loop Showcase Continuously**: Repeats the Showcase presentation while the game is running.
3. **Exiting a Game (Instant Marquee Resume & Automatic Server Process Abort)**: Returning to the console menu (`browsing`/`stopped`) immediately stops any in-game video, switches back to live menu marquees in `0 ms`, and automatically sends `DELETE /api/v1/clients/{sync_id}/queue` to cancel queued jobs and terminate any running server conversion processes (`dmd_show_converter`, `ffmpeg`, `yt-dlp`).
4. **Automatic Shared MQTT Broker (Zero Re-install & Extra Free RAM)**:
   - Console sync scripts store **only your DMD's IP address** (`DMD_HOST`) and ask the DMD dynamically which MQTT broker to use.
   - When **Share Showcase MQTT Broker** is enabled and Showcase is running, ArcadeMatrix automatically switches to Showcase's MQTT broker and turns off its internal ESP32 MQTT broker to free precious RAM — and falls back to its built-in broker automatically if Showcase is turned off. **You never need to re-install the script on Recalbox/Batocera!**
5. **Instant Replay Cache & 1-Click Cache Eviction**:
   - Enabling **Persistent On-Demand Conversion Cache** in Showcase saves converted game sequences on disk by `(System + Game + Resolution + Card Style)` so relaunching a previously played game starts **instantly** without re-scraping or re-converting.
   - Changed your mind on a card theme or layout? Click **🗑️ Evict Showcase Cache** directly in ArcadeMatrix (`Settings -> MQTT & API -> 🎮 FrontendSync`) to clear cached conversions in one click.

### 🚀 Step-by-Step Activation Tutorial
1. **Install the Console Sync Script (One-Time Setup)**:
   - Download and unzip **[`ArcadeMatrix-tools.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)** on your PC/Mac (no need to download the source code), then run `recalbox_daemon/install.sh` (Linux/macOS) or `recalbox_daemon/install.ps1` (Windows) — or install via SSH from `rpi_emulationstation_base_os_setup.sh` — and enter **only your ArcadeMatrix IP** (see [`tools/recalbox_daemon/README.md`](tools/recalbox_daemon/README.md)).
2. **Enable FrontendSync on ArcadeMatrix**:
   - Open the ArcadeMatrix Web UI -> **System** -> **MQTT & API** -> **🎮 FrontendSync**.
   - Set **Enable MQTT** to **Enabled** (keep `127.0.0.1` to use the built-in broker when standalone).
3. **Enable In-Game Showcase (Optional — Requires DMD Media Showcase)**:
   - In **🎬 DMD Media Showcase**, toggle **Enable DMD Media Showcase** ON and verify **`🟢 Communication OK`**.
   - Back in **🎮 FrontendSync**, enable **Share Showcase MQTT Broker (Free Local RAM)** and **In-Game Showcase (Card + Gameplay Video)**.
4. **Customize Your Playback Cycle & Card Style**:
   - Pick your **Playback Cycle** (`Play Once`, `Alternate Marquee & Showcase` + marquee pause seconds, or `Loop`).
   - Under **Card Style Source**, choose **Inherit DMD Profile from Showcase Studio** (to use the visual design configured in Showcase's Card Studio) or **Custom Override on DMD** to pick your Card Layout (`Classic Split`, `Badge Header`, `Full Art`, `Minimal`), Theme (`Tinted`, `Neon Border`, `Poster Wash`), Synopsis Scroll Speed, Panoramas, Gameplay Video duration/FPS/framing, and Color Boost right from the DMD UI.
   - Click **Save MQTT Settings** — launch a game on your console and enjoy!

## ⚡ Hardware Compatibility & Engine Matrix

| Engine / Feature | Category | ESP32-S3 (Waveshare Board) | ESP32 Classic (DevKit / `esp32dev`) | Hardware / Network Requirement |
| :--- | :--- | :---: | :---: | :--- |
| **Clock Engine (`clock`)** | `info` | 🟢 60 FPS | 🟢 60 FPS | Dynamic fonts, arcade/retro watch faces |
| **Animated GIFs (`gifs`)** | `media` | 🟢 Fullspeed 60 FPS | 🟢 Fullspeed 60 FPS | Micro-SD Card (Yoko / Tate orientations) |
| **M.U.G.E.N Combat (`fighter` overlay)** | `arcade` | 🟢 60 FPS | 🟢 60 FPS | Micro-SD Card (RGB565 sprite streaming) |
| **Desk Deck Dashboard (`dashboard`)** | `info` | 🟢 10 FPS | 🟢 10 FPS | Wi-Fi (Multi-widget clock, weather & market) |
| **Real-Time Crypto (`crypto`)** | `finance` | 🟢 10 FPS (8 bits) | 🟢 10 FPS (8 bits cached) | Wi-Fi, HTTPS/TLS (Binance, CoinGecko) |
| **Stock Market & Sparklines (`stock`)** | `finance` | 🟢 10 FPS (8 bits) | 🟢 10 FPS (8 bits cached) | Wi-Fi, HTTPS/TLS (Yahoo Finance) |
| **Live Breaking News (`gnews`)** | `news` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi, HTTPS/TLS (GNews API) |
| **Connected Agenda (`agenda`)** | `info` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi, HTTPS/TLS, Micro-SD (`.ics` / `webcal://` Google, iCloud, Outlook, Proton) |
| **Live Weather Forecasts (`weather`)** | `info` | 🟢 10 FPS | 🟢 10 FPS | Wi-Fi (OpenWeatherMap, Open-Meteo) |
| **Date & Calendar (`date`)** | `info` | 🟢 30 FPS | 🟢 30 FPS | Local system time & optional sprite backdrop |
| **Scrolling Text Ticker (`message`)** | `text` | 🟢 60 FPS | 🟢 60 FPS | Sub-pixel 60 FPS text scroller |
| **System Telemetry (`system_info`)** | `system` | 🟢 10 FPS | 🟢 10 FPS | Real-time CPU, RAM, Temp & Uptime gauges |
| **Retro Gameroom Marquee (`marquee`)** | `arcade` | 🟢 60 FPS | 🟢 60 FPS | MQTT / Batocera / Recalbox / RetroPie |
| **Retro Games Showcase (`retro_games`)** | `arcade` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi + Requires **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** on a LAN machine |
| **Movie Showcase (`movie_showcase`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi + Requires **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** on a LAN machine |
| **Series Showcase (`series_showcase`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi + Requires **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** on a LAN machine |
| **Anime Showcase (`anime_showcase`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi + Requires **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** on a LAN machine |
| **Spotify Now Playing (`spotify`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi, HTTPS/TLS, Spotify Web API |
| **Google Cast Display (`google_cast`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi, mDNS local discovery |
| **Autonomous WebRadio (`music_player`)** | `media` | 🟢 30 FPS (I2S DAC) | ❌ Incompatible | Built-in ES8311 DAC & PSRAM required |
| **Audio Spectrum Visualizer (`audiovisualizer`)** | `audio` | 🟢 60 FPS (I2S Mic) | ❌ Incompatible | Built-in ES7210 microphone array required |
| **SPL Decibel Sound Meter (`decibelMeter`)** | `audio` | 🟢 30 FPS (I2S Mic) | ❌ Incompatible | Built-in ES7210 microphone array required |
| **Indoor Climate Sensor (`temp`)** | `sensor` | 🟢 30 FPS (I2C SHTC3) | ❌ Incompatible | Built-in SHTC3 temperature/humidity sensor required |
| **Home Assistant & MQTT Data (`mqttdata`)** | `info` | 🟢 30 FPS | 🟢 30 FPS | MQTT Broker / Home Assistant Blueprints |

👉 *For the comprehensive technical breakdown (FPS, RAM, and DMA budgets), see the [Engine Compatibility Matrix](docs/ENGINE_COMPATIBILITY_MATRIX.md).*

> [!NOTE]
> ### 💡 ESP32 Classic (`esp32dev`) Full TLS Compatibility & Smart Transition Prefetch
> The classic ESP32 (WROOM-32 without PSRAM) is now **fully compatible** with TLS/HTTPS engines (`crypto`, `stock`, `gnews`, `weather`) thanks to an advanced **DMA-released memory sandbox**:
> 1. **Why the ~1s pause on the first rotation?** On classic ESP32, concurrent HUB75 DMA scanning and mbedTLS cryptographic handshakes cannot run simultaneously due to contiguous internal SRAM constraints. During the transition into a TLS engine, the firmware temporarily releases the DMA framebuffer, opening an **89 KB clean memory window** to prefetch all quotes, charts, and icons over HTTP/1.1 keep-alive in ~700 ms before reconfiguring the panel.
> 2. **Instant Subsequent Rotations:** This brief transition fetch occurs **only once** on the initial rotation! For all subsequent rotations during the cache lifetime (configurable via UI, e.g. 10 to 15 minutes), the engine serves cached quotes and sparkline charts directly from RAM at **full 8-bit color depth with zero transition delay and zero network overhead**.
> 3. **Automatic Refresh:** When the cache TTL expires, the engine cleanly performs a single background refresh on the next rotation and restarts the fresh cache cycle.

> [!NOTE]
> **Dynamic Hardware Probing & Graceful Degradation:** All hardware sensors (Gyroscope `QMI8658`, Microphone `ES7210`, DAC `ES8311`, Temperature `SHTC3`) are dynamically probed on the I2C/I2S bus at startup. If a sensor or peripheral is absent on your board, the feature is **automatically disabled safely without crashing**, falling back to manual settings in the Web UI.

- **ESP32-S3 Waveshare RGB Matrix Board (`esp32s3_waveshare`)**: **100% Compatible with all features.** Highly recommended. Required for large **256x64 True Matrix panels**, autonomous WebRadio audio streaming, Gyroscope auto-rotation, and leverages built-in hardware sensors (Decibel, Temp, Speaker DAC) out of the box.
- **Classic ESP32 (WROOM-32 / `esp32dev`)**: Dual-core Tensilica Xtensa LX6 @ 240MHz. Fully supports animations, Web UI, MUGEN, and now all HTTPS/TLS cloud engines (`crypto`, `stock`, `gnews`, `weather`) on **128x32 / 64x32 matrix panels**. Built-in physical audio/temp sensors are absent from standard DevKits unless wired externally.

---

## 🛠️ Quick Hardware Tutorial: Boards, Panels & `5V` Power Sizing

> 📖 **Concise full guide with all color schematics:** **[`docs/BEGINNER_GUIDE.md`](docs/BEGINNER_GUIDE.md)**

![The 3 ArcadeMatrix Hardware Setups](docs/assets/guide/board_options_en.png)

### 1. Choose & Plug In Your Board (3 Options) & Configure Wi-Fi
- **Option A — Classic ESP32 (30-pin) + [Mortaca](https://www.mortaca.com/) ([dmdos.net](https://www.dmdos.net/)) or [BenFactory](https://benfactory.fr/categorie-produit/carte-arcade/) Daughterboard *(Solderless, ribbonless — `128×32` max)*:** plugs directly as a sandwich onto `HUB75 IN` on the back of Panel #1 with the 30-pin ESP32 stacked on top. Supports **`64×32` and `128×32` ONLY** *(no `128×64`)*.
- **Option B — [Waveshare ESP32-S3-RGB-Matrix](https://www.waveshare.com/esp32-s3-rgb-matrix.htm) ([Wiki](https://docs.waveshare.com/ESP32-S3-RGB-Matrix)) *(Solderless — Up to `256×64` HD — Recommended)*:** plugs straight onto the rear of your LED panel and unlocks **`128×64` / `256×64` HD**, the **4 exclusive HD clocks** (*Metal Slug*, *Pokédex*, *World Clock*, *Words*), **built-in mics** (dB/FFT), **WebRadio speaker**, **`SHTC3` sensor**, **auto-rotate gyro**, **RTC**, and PSRAM Showcase streaming.
- **Option C — Custom DIY Soldering:** using a **44-pin `ESP32-S3 (N16R8 / N8R8)`** (8 MB PSRAM → up to `256×64` HD + direct `3.3V` MicroSD in `1-bit SD_MMC`) or a **30-pin Classic ESP32** (`128×32` max). 👉 **[View both full-color DIY soldering diagrams](docs/BEGINNER_GUIDE.md#option-c--custom-diy-soldering)**.
- ⚠️ **Mandatory Wi-Fi edit in `config/network.json`:** Wi-Fi cannot be entered on the screen — before inserting your `FAT32` MicroSD card, edit **`config/network.json`** in Notepad / TextEdit with your **`2.4 GHz` `ssid` and `password`**.

### 2. Compatible Panels (`Indoor HUB75`), Resolutions & Required `5V` Amperage
> 💡 **Size equivalence:** **`128×64` panels in `P2`** (`25.6×12.8 cm`) and **`P2.5`** (`32×16 cm`) are widely available and match the **exact physical size of `P4` and `P5` (`64×32`) panels** with 4× more pixels!
> ⚠️ **Power: strictly `5 Volts (5V)` ONLY** (never `12V` or `24V`).

| Resolution | Panels Used | Total Screen Size | Compatible Board | `5V` Power Supply & Amperage Needed |
| :--- | :--- | :--- | :--- | :--- |
| **`64×32` / `128×32`** | `1×` or **`2× 64×32`** (`P2.5`, `P3`, `P4`, `P5`) | `32×8 cm` (`2× P2.5`) • **`51.2×12.8 cm` (`2× P4`)** • `64×16 cm` (`2× P5`) | Classic ESP32 or ESP32-S3 | **USB-C `5V / 3A` (15W) OK** at normal brightness *(or `5V / 5A` at 100% on `P4`/`P5`)* |
| **`128 × 64`** | **`1× 128×64`** (`P2`, `P2.5`, `P3`) | `25.6×12.8 cm` (`P2`) • `32×16 cm` (`P2.5`) • `38.4×19.2 cm` (`P3`) | **ESP32-S3 ONLY** | Dedicated **`5V / 5A to 6A`** PSU (`25W–30W`) |
| **`256 × 64` HD** | **`2× 128×64`** side-by-side (`P2`, `P2.5`, `P3`) | **`51.2×12.8 cm` (`2× P2` = `2× P4` DMD)** • **`64×16 cm` (`2× P2.5` = `2× P5`)** • `76.8×19.2 cm` (`2× P3`) | **ESP32-S3 ONLY** | • **`2× P2`**: **`5V / 8A to 10A`** (`40–50W`)<br>• **`2× P2.5` / `P3`**: **`5V / 10A to 12A`** (`50–60W`) |
| **`256 × 64` (8 Panels)** | **`8× 64×32`** (`4×2` in `P2.5`, `P3`, `P4`, `P5`) | `76.8×19.2 cm` (`8× P3`) • **`102.4×25.6 cm` (`8× P4`)** • `128×32 cm` (`8× P5`) | *Raspberry Pi ([ArcadeMatrix_RPi](https://github.com/red77290/ArcadeMatrix_RPi))* | • **`8× P2.5/P3`**: **`5V / 20A`** (`100W`)<br>• **`8× P4/P5`**: **`5V / 25A to 30A`** (`125–150W`) |

👉 **[Open the Complete Beginner's Guide (Full-Color Schematics, `config/network.json` & Troubleshooting)](docs/BEGINNER_GUIDE.md)**

---

## Compilation
To compile the firmware yourself, you must use **PlatformIO**.
- For `128x32` max: A standard ESP32 WROOM is sufficient (`pio run -e esp32dev`).
- For `128x64` / `256x64`: An **ESP32-S3 with PSRAM** is required (`pio run -e esp32s3_waveshare` for the Waveshare `N32R16V` board, or `pio run -e esp32s3_n16r8` for a generic `N16R8 / N8R8` DevKit).

Run the following command to build:
```bash
pio run -e esp32s3_waveshare
```

## 📚 Further Documentation
- **[🆕 Complete Beginner's Guide (Mortaca / BenFactory / Waveshare Boards, Soldering, P2–P5 Panels, Power & Usage)](docs/BEGINNER_GUIDE.md)**
- [Getting Started (PlatformIO setup, build, flash, logs)](docs/GETTING_STARTED.md)
- [Web Installer (flash from your browser, no CLI needed)](https://red77290.github.io/ArcadeMatrix/) ([offline guide](webinstaller/README.md))
- [Hardware Guide](docs/HARDWARE.md)
- [Wiring Guide](docs/WIRING.md)
- [Configuration Guide](docs/CONFIGURATION.md)
- [Developer Guide](docs/DEVELOPER.md)
- [Home Assistant Integration Guide](docs/HOME_ASSISTANT.md)
- [Home Assistant Blueprints](tools/home_assistant/blueprints/)
- [Architecture](docs/ARCHITECTURE.md)

## 🙏 Acknowledgments

A huge thanks to the open-source community and the creators of the incredible libraries that power this project:
- **[ESP32-HUB75-MatrixPanel-DMA](https://github.com/mrfaptastic/ESP32-HUB75-MatrixPanel-DMA)** by mrfaptastic
- **[AnimatedGIF](https://github.com/bitbank2/AnimatedGIF)** & **[PNGdec](https://github.com/bitbank2/PNGdec)** by bitbank2
- **[ESPAsyncWebServer](https://github.com/mathieucarbou/ESPAsyncWebServer)** by mathieucarbou
- **[ArduinoJson](https://github.com/bblanchon/ArduinoJson)** by bblanchon
- **[PubSubClient](https://github.com/knolleary/pubsubclient)** by knolleary
- **[PicoMQTT](https://github.com/mlesniew/PicoMQTT)** by mlesniew
- **[Adafruit GFX](https://github.com/adafruit/Adafruit-GFX-Library)** by Adafruit
- **[SdFat](https://github.com/greiman/SdFat)** by greiman
- **[Clockwise](https://github.com/jnthas/clockwise)** by Jonathas Amaral Barbosa (@jnthas) for the pixel art clock designs and retro assets (Mario, Pokédex, World Map, Words).
- **[@TooncesToo](https://github.com/TooncesToo)** (Erik Jerue) for developing the Home Assistant & MQTT Data engine with ready-to-use blueprints, the network GIF library API, multi-file uploader, Web UI file manager with dual-orientation support on both ESP32 and Raspberry Pi, clockface optimizations, and outstanding cross-platform contributions.

Special thanks to the **RPiTeam** for the awesome pack of 600 GIFs!

## ☕ Support the Project

[![Ko-fi](https://img.shields.io/badge/Ko--fi-Buy%20Me%20a%20Coffee-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/red1l)

If you enjoy this project and want to support its ongoing development, feel free to [buy me a coffee on Ko-fi](https://ko-fi.com/red1l). It is completely voluntary, no strings attached, and nothing expected in return — just a kind gesture that fuels motivation and testing on new hardware!

## 📜 License
This project is licensed under the **[PolyForm Noncommercial License 1.0.0](LICENSE)**.

**In short:** you're free to use, modify, and share this project for any noncommercial purpose (personal use, hobby builds, research, education, non-profit/public institutions) - see the full [LICENSE](LICENSE) file for the exact terms. **Any commercial use (selling assembled units, kits, or derived products/services) requires a separate license - contact [Red1L](https://github.com/red77290) to discuss commercial terms.**
