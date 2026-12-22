# ArcadeMatrix (ESP32 / ESP32-S3)

🇬🇧 English | 🇫🇷 [Français](README_FR.md) | 🇪🇸 [Español](README_ES.md)

[![Web Portal & 1-Click Flash](https://img.shields.io/badge/Web%20Portal-1--Click%20Flash%20%26%20Guide-00E5FF?style=for-the-badge&logo=googlechrome&logoColor=black)](https://red77290.github.io/ArcadeMatrix/)
[![Telegram Community](https://img.shields.io/badge/Telegram-Community-2CA5E0?style=for-the-badge&logo=telegram&logoColor=white)](https://t.me/+DrSdAO8UMUViNmE0)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-Support-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/red1l)

📺 **Video Demo:** https://youtu.be/2sA5wLVozRQ?si=T1gn6MYDwpq2-54c

Open-source **ESP32 & ESP32-S3** firmware driving **HUB75** RGB LED matrices (`64×32` up to `256×64` HD) at 60 FPS: pixel-art retro clocks, animated GIFs, MUGEN fighters, weather, stocks/crypto, Spotify, Recalbox/Batocera marquees, and media showcase.

> [!IMPORTANT]
> ### 🚀 First time here? Start on the ArcadeMatrix Web Portal
> Everything needed to get running without installing any software is on the dedicated portal:
>
> 👉 **[🌐 Open the Web Portal (`red77290.github.io/ArcadeMatrix`)](https://red77290.github.io/ArcadeMatrix/)** — **1-Click USB Flash** (Chrome/Edge) · **Illustrated Beginner Guide** · **Visual Changelog** · **Fleet Stats**
>
> 👉 **[📖 Read the Complete Beginner Guide (`docs/BEGINNER_GUIDE.md`)](docs/BEGINNER_GUIDE.md)** — Board choices (Mortaca / BenFactory / Waveshare / DIY), color wiring diagrams, `P2–P5` panels, and `5V` power sizing.

---

## Table of Contents

- [Quick Start (3 Steps)](#quick-start-3-steps)
- [Direct Downloads](#direct-downloads)
- [Built-in Engines & Retro Clocks](#built-in-engines--retro-clocks)
- [Optional Ecosystem](#optional-ecosystem)
- [Documentation Index](#documentation-index)
- [Acknowledgments, Support & License](#acknowledgments-support--license)

---

## Quick Start (3 Steps)

1. **Prepare the MicroSD card (`FAT32`)**: extract [`ArcadeMatrix-sdcard.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-sdcard.zip) to the root of the SD card, then edit **`config/network.json`** with your **`2.4 GHz` Wi-Fi** (`ssid` and `password`) — or leave it blank to configure Wi-Fi on first boot via the built-in **`ArcadeMatrix`** access point (password **`12345678`** → `http://192.168.4.1`).
2. **Flash in 1 click**: plug your ESP32 via USB and open the **[Web Installer Portal](https://red77290.github.io/ArcadeMatrix/)**:

| Firmware Build | Compatible Board | Max Resolution | Web Installer Button |
| :--- | :--- | :---: | :--- |
| **Classic ESP32 (`esp32dev`)** | 30-pin ESP32 DevKit V1 (Mortaca, BenFactory, or DIY) | `128×32` | **`Standard ESP32`** |
| **Generic ESP32-S3 (`esp32s3_n16r8`)** | 44-pin ESP32-S3-DevKitC-1 DIY (8 MB PSRAM) | `256×64` HD | **`ESP32-S3 (N16R8 / N8R8)`** |
| **Waveshare ESP32-S3 (`esp32s3_waveshare`)** | All-in-one Waveshare ESP32-S3-RGB-Matrix (`N32R16V`) | `256×64` HD | **`Waveshare ESP32-S3 (N32R16V)`** |

3. **Power with `5V` and control**: insert the MicroSD, power the LED panel with **`5V`** (never `12V`), then open **`http://arcadematrix.local`** (or the IP shown at boot — or `http://192.168.4.1` on the `ArcadeMatrix` Wi-Fi if not pre-configured) from your phone or PC.

---

## Direct Downloads

- **[⬇️ Latest Release (pre-built firmwares)](https://github.com/red77290/ArcadeMatrix/releases/latest)** — `esp32dev`, `esp32s3_n16r8`, and `esp32s3_waveshare` zips for manual flashing (`esptool.py`).
- **[⬇️ SD Card Kit (`ArcadeMatrix-sdcard.zip`)](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-sdcard.zip)** — ready-to-copy `config/` tree and GIF/MUGEN folders.
- **[⬇️ Companion Tools (`ArcadeMatrix-tools.zip`)](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)** — Recalbox/Batocera/RetroPie/MiSTer FPGA sync scripts, Pixelcade sync, MUGEN extractor, `BDF → AMF` font converter, and Home Assistant blueprints (no source clone required).

---

## Built-in Engines & Retro Clocks

### Retro Game Clocks Preview

| Metal Slug *(S3)* | Castlevania | Super Mario Bros | Pac-Man |
| :---: | :---: | :---: | :---: |
| ![Metal Slug](docs/assets/clocks/poster_metal_slug.png) | ![Castlevania](docs/assets/clocks/poster_castlevania.png) | ![Super Mario Bros](docs/assets/clocks/poster_super_mario.png) | ![Pac-Man](docs/assets/clocks/poster_pacman.png) |

👉 **[View the full gallery of 10 retro clocks & ESP32-S3 exclusives (`docs/CLOCKS_GALLERY.md`)](docs/CLOCKS_GALLERY.md)**

### Engine Catalog

| Engine / ID | Hardware Simulation | Description & Key Features |
| :--- | :---: | :--- |
| **Desk Master Dashboard**<br>`dashboard` | <img src="docs/assets/engines/engine_dashboard.png" width="240" alt="Dashboard Engine"> | Complete horizontal desk deck with handcrafted analog watch dial, smooth sweeping second hand, world clocks, SHTC3 indoor climate, and live Binance cryptos & Yahoo Finance stocks ticker. |
| **Retro Game Clock**<br>`clock` | <img src="docs/assets/engines/engine_clock.png" width="240" alt="Retro Clock"><br><br>[👉 **View 10+ Retro Clocks Showcase ➔**](docs/CLOCKS_GALLERY.md) | Signature animated retro arcade and console clocks (Metal Slug, Castlevania, Mario, Mega Man, Sonic, Pokédex, Pac-Man, Tetris, World Clock, Matrix Rain...) with 100% bit-perfect sprites. |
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
| **Arcade Cabinet Marquee**<br>`marquee` | <img src="docs/assets/engines/engine_marquee.png" width="240" alt="Marquee Engine"> | Displays official illuminated arcade marquees via Pixelcade integration for Batocera, Recalbox, RetroPie, and MiSTer FPGA gaming setups. |
| **Retro Games Showcase**<br>`retro_games` | <img src="docs/assets/engines/engine_retrogames.png" width="240" alt="Retro Games Showcase Engine"> | Streams authentic retro console & arcade box art, metadata badges, localized synopses, and 30 FPS RGB565 gameplay videos.<br>✨ **Powered by the [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase) companion app** on your LAN (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, launch & run). |
| **Movie Showcase**<br>`movie_showcase` | <img src="docs/assets/engines/engine_movieshowcase.png" width="240" alt="Movie Showcase Engine"> | Cinema poster & trailer showcase streaming TMDB/TVDB movie posters, ratings, localized synopses, and 30 FPS RGB565 trailers.<br>✨ **Powered by the [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase) companion app** on your LAN (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, launch & run). |
| **Series Showcase**<br>`series_showcase` | <img src="docs/assets/engines/engine_seriesshowcase.png" width="240" alt="Series Showcase Engine"> | TV series showcase displaying show posters, release year, star ratings, localized synopses, and 30 FPS RGB565 trailer streams.<br>✨ **Powered by the [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase) companion app** on your LAN (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, launch & run). |
| **Anime Showcase**<br>`anime_showcase` | <img src="docs/assets/engines/engine_animeshowcase.png" width="240" alt="Anime Showcase Engine"> | Anime & manga showcase powered by AniList/Jikan/Kitsu metadata with cover art, localized synopses, and 30 FPS RGB565 video previews.<br>✨ **Powered by the [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase) companion app** on your LAN (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, launch & run). |
| **Calendar & Date**<br>`date` | <img src="docs/assets/engines/engine_date.png" width="240" alt="Date Engine"> | Large arcade-styled date with 3D Capcom/Nintendo drop shadows, multi-language support (EN, FR, ES), and NTP/RTC DS3231 synchronization. |
| **Connected Agenda (iCal / .ics)**<br>`agenda` | <img src="docs/assets/engines/engine_agenda.png" width="240" alt="Agenda Engine"> | Dual-calendar RFC 5545 `.ics` / `webcal://` synchronization (Google, Apple iCloud, Outlook, Nextcloud, Proton) with persistent SD binary cache (`agenda_<id>.bin`), contextual arcade pixel-art icons, imminent countdown alerts, and sleeping Metool `FREE PLAY` chill mode. |
| **High Scores & RetroAchievements**<br>`sync_celebration` | <img src="docs/assets/engines/engine_sync_celebration.png" width="240" alt="Sync Celebration Engine"> | Live arcade `Hall of Fame` high score podiums, RPG-style `RetroAchievements` XP bars, and preemptive 60 FPS `Q8.8` fireworks + system-matched hero celebrations (`Priority 55`) when unlocking achievements or beating a Top 3 arcade record on Recalbox, Batocera, RetroPie, or MiSTer FPGA. |
| **Vintage Arcade Sign (`VSG1`)**<br>`sign` | **60 FPS Real-Time Vector & 3D Neon/Fiber** | Dual-mode 60 FPS `VSG1` vector signage engine (multi-instance rotation + dedicated `🪧 Signs` max-priority DMD preemption studio `Priority 95`) reproducing iconic arcade & publisher signs (Sega, Nintendo, Mikado, Taito, Cave, Capcom, SNK, PlayStation, Xbox...) with monolithic 3D extrusion (`spin360`, `gimbal`, `cube4`), dichroic fiber-optic color wheels, starter ballast gas neon glow, and 1-click GitHub catalog sync.<br>✨ **Design & export custom `.vsg` signs in [ArcadeMatrix Sign Studio](https://red77290.github.io/arcadematrix_sign_studio/)**. |

> [!NOTE]
> **Hardware Rendering Notice:** The engine preview displays and clock showcase posters shown in this documentation are high-fidelity software simulations designed to illustrate visual layouts, animations, and telemetry widgets. Actual hardware rendering on a physical HUB75 LED matrix panel may differ depending on LED pitch, optical acrylic diffusion, viewing distance, and ambient brightness.


---

## Optional Ecosystem

- **🪧 [ArcadeMatrix Sign Studio](https://github.com/red77290/arcadematrix_sign_studio)**: browser-based SVG-to-`VSG1` vector sign creator & 60 FPS light-physics simulator ([open live studio](https://red77290.github.io/arcadematrix_sign_studio/)) with direct 1-click catalog sync to ESP32, ESP32-S3, and Raspberry Pi.
- **🎬 [DMD Media Showcase](https://github.com/red77290/dmd_media_showcase)**: zero-config companion app (`.exe`, `.dmg`, Linux, Docker) streaming retro games, movies, TV series, and anime live (or exporting offline SD packs) without repeats.
- **🕹️ Recalbox, Batocera (`v33+`), RetroPie & MiSTer FPGA**: instant `0 ms` Pixelcade marquees, In-Game Showcase (online or offline SD), and High Scores / RetroAchievements celebrations — **[Full guide (`docs/FRONTEND_SYNC.md`)](docs/FRONTEND_SYNC.md)**.
- **🏠 Home Assistant**: display sensors, 24h graphs, and weather via MQTT with ready-to-use blueprints — **[Home Assistant Guide (`docs/HOME_ASSISTANT.md`)](docs/HOME_ASSISTANT.md)**.

---

## Documentation Index

| What you are looking for | Documentation |
| :--- | :--- |
| **Choose a board, `P2–P5` panels, `5V` power supply & first boot** | [Complete Beginner Guide (`docs/BEGINNER_GUIDE.md`)](docs/BEGINNER_GUIDE.md) |
| **1-click browser flash, visual changelog & fleet stats** | [ArcadeMatrix Web Portal](https://red77290.github.io/ArcadeMatrix/) · [Offline guide (`webinstaller/README.md`)](webinstaller/README.md) |
| **Browse all 10 retro clocks & ESP32-S3 exclusives** | [Clocks Gallery (`docs/CLOCKS_GALLERY.md`)](docs/CLOCKS_GALLERY.md) |
| **Add GIFs, MUGEN fighters, stage backgrounds, or `.amf` fonts** | [SD Card, Media & Customization (`docs/MEDIA_AND_CUSTOMIZATION.md`)](docs/MEDIA_AND_CUSTOMIZATION.md) |
| **Connect Recalbox / Batocera / RetroPie / MiSTer FPGA & DMD Media Showcase** | [Showcase & Console Sync (`docs/FRONTEND_SYNC.md`)](docs/FRONTEND_SYNC.md) |
| **Integrate Home Assistant (MQTT & blueprints)** | [Home Assistant Guide (`docs/HOME_ASSISTANT.md`)](docs/HOME_ASSISTANT.md) · [MQTT Contract (`docs/MQTT_DATA_CONTRACT.md`)](docs/MQTT_DATA_CONTRACT.md) |
| **Full `config/` JSON reference** | [Configuration Guide (`docs/CONFIGURATION.md`)](docs/CONFIGURATION.md) |
| **ESP32 vs ESP32-S3 compatibility, pinouts, Auto Depth & TLS** | [Hardware & Compatibility (`docs/HARDWARE.md`)](docs/HARDWARE.md) · [Wiring (`docs/WIRING.md`)](docs/WIRING.md) · [Auto-generated Matrix (`docs/ENGINE_COMPATIBILITY_MATRIX.md`)](docs/ENGINE_COMPATIBILITY_MATRIX.md) |
| **Build from source with PlatformIO & inspect serial logs** | [Developer Getting Started (`docs/GETTING_STARTED.md`)](docs/GETTING_STARTED.md) · [QuickStart (`docs/QUICKSTART.md`)](docs/QUICKSTART.md) |
| **Architecture, memory model, REST API & contributing** | [Architecture (`docs/ARCHITECTURE.md`)](docs/ARCHITECTURE.md) · [Memory Model (`docs/MEMORY_MODEL.md`)](docs/MEMORY_MODEL.md) · [Optimizations (`docs/MEMORY_OPTIMIZATIONS.md`)](docs/MEMORY_OPTIMIZATIONS.md) · [Developer Guide (`docs/DEVELOPER.md`)](docs/DEVELOPER.md) · [OpenAPI (`docs/openapi.yaml`)](docs/openapi.yaml) · [Contributing (`CONTRIBUTING.md`)](CONTRIBUTING.md) |

---

## Acknowledgments, Support & License

### Acknowledgments

A huge thanks to the open-source community and the creators of the incredible libraries that power this project:
- **[ESP32-HUB75-MatrixPanel-DMA](https://github.com/mrfaptastic/ESP32-HUB75-MatrixPanel-DMA)** by mrfaptastic
- **[AnimatedGIF](https://github.com/bitbank2/AnimatedGIF)** & **[PNGdec](https://github.com/bitbank2/PNGdec)** by bitbank2
- **[ESPAsyncWebServer](https://github.com/mathieucarbou/ESPAsyncWebServer)** by mathieucarbou
- **[ArduinoJson](https://github.com/bblanchon/ArduinoJson)** by bblanchon
- **[PicoMQTT](https://github.com/mlesniew/PicoMQTT)** by mlesniew
- **[Adafruit GFX](https://github.com/adafruit/Adafruit-GFX-Library)** by Adafruit
- **[SdFat](https://github.com/greiman/SdFat)** by greiman
- **[Clockwise](https://github.com/jnthas/clockwise)** by Jonathas Amaral Barbosa (@jnthas) for the pixel art clock designs and retro assets (Mario, Pokédex, World Map, Words).
- **[@TooncesToo](https://github.com/TooncesToo)** for developing the Home Assistant & MQTT Data engine with ready-to-use blueprints, the network GIF library API, multi-file uploader, Web UI file manager with dual-orientation support on both ESP32 and Raspberry Pi, clockface optimizations, and outstanding cross-platform contributions.

Special thanks to the **RPiTeam** for the awesome pack of 600 GIFs!

### Support the Project

[![Ko-fi](https://img.shields.io/badge/Ko--fi-Buy%20Me%20a%20Coffee-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/red1l)

If you enjoy this project and want to support its ongoing development, feel free to [buy me a coffee on Ko-fi](https://ko-fi.com/red1l). It is completely voluntary, no strings attached, and nothing expected in return — just a kind gesture that fuels motivation and testing on new hardware!

### License
This project is licensed under the **[PolyForm Noncommercial License 1.0.0](LICENSE)**.

**In short:** you're free to use, modify, and share this project for any noncommercial purpose (personal use, hobby builds, research, education, non-profit/public institutions) - see the full [LICENSE](LICENSE) file for the exact terms. **Any commercial use (selling assembled units, kits, or derived products/services) requires a separate license - contact [Red1L](https://github.com/red77290) to discuss commercial terms.**
