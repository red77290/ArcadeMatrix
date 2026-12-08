# Hardware Requirements & Capability Matrix

🇬🇧 English | 🇫🇷 [Français](HARDWARE_FR.md) | 🇪🇸 [Español](HARDWARE_ES.md)

## Table of Contents

- [1. Supported Board Profiles](#1-supported-board-profiles)
- [2. Feature Availability & Requirements Matrix](#2-feature-availability--requirements-matrix)
- [3. Power Supply Considerations](#3-power-supply-considerations)
- [4. Universal Engine Compatibility: Auto Depth & Auto Buffer](#4-universal-engine-compatibility-auto-depth--auto-buffer)
- [5. Detailed Hardware Compatibility & TLS Transition Prefetch](#5-detailed-hardware-compatibility--tls-transition-prefetch)

---

## 1. Supported Board Profiles

ArcadeMatrix supports three firmware targets across two hardware capability tiers:

### 1.1 ESP32 Standard (`esp32dev`)
- **Microcontroller**: Standard ESP32 dual-core (e.g. NodeMCU, ESP32 Dev Module).
- **RAM**: ~320 KB Internal SRAM (No PSRAM).
- **Storage**: SPI SD card (VSPI: `CS=5, SCK=18, MISO=19, MOSI=23`).
- **Matrix Resolution**: Up to 128x32 or 64x64.
- **Audio / Sensor**: Optional external INMP441 / SHTC3 modules.

### 1.2 Generic ESP32-S3 N16R8 / N8R8 (`esp32s3_n16r8`)
- **Microcontroller**: ESP32-S3 dual-core with **Quad SPI Flash** (`8 MB` or `16 MB`, `QIO`) + **Octal SPI PSRAM** (`8 MB`, `OPI`) — e.g. `ESP32-S3-DevKitC-1-N16R8` or `N8R8`.
- **Runtime Memory Detection**: Automatically detects physical Flash (`8 MB` / `16 MB` / `32 MB`) and PSRAM size at boot.
- **Storage**: Fast 1-bit `SD_MMC` (`CLK=1`, `CMD/MOSI=44` [printed as **`RX`** on DevKitC-1 boards], `D0/MISO=17`; pull `DAT3/CS` to `3.3V` with a `10kΩ` resistor).
- **Matrix Resolution**: Up to 256x64 (SPIRAM DMA double-buffering supported).

### 1.3 Waveshare ESP32-S3 Matrix Board (`esp32s3_waveshare`)
- **Microcontroller**: ESP32-S3 dual-core (`N32R16V`) with **32 MB Octal Flash (`OPI`)** + **16 MB Octal PSRAM (`OPI`)**.
- **Storage**: Fast 1-bit `SD_MMC` (`D0=17, CMD=44, CLK=1`).
- **Onboard Peripherals**: ES7210 I2S audio codec + digital microphone, ES8311 DAC, SHTC3 temperature/humidity sensor.
- **Matrix Resolution**: Up to 256x64 (SPIRAM DMA double-buffering supported).

### 1.4 ESP32-S3 Pinout (`esp32s3_n16r8` & `esp32s3_waveshare`)

| Subsystem | Signal (SD_MMC / SPI Adapter Label) | ESP32-S3 GPIO | Notes |
|---|---|---|---|
| **HUB75 Matrix** | `R1, G1, B1` | `GPIO 4, 5, 6` | Upper half RGB data |
| **HUB75 Matrix** | `R2, G2, B2` | `GPIO 7, 15, 16` | Lower half RGB data |
| **HUB75 Matrix** | `A, B, C, D, E` | `GPIO 18, 8, 3, 42, 9` | Row address lines (`E` used on 64-row panels) |
| **HUB75 Matrix** | `LAT, OE, CLK` | `GPIO 40, 2, 41` | Latch, Output Enable, Pixel Clock |
| **MicroSD (1-bit SD_MMC)** | `CLK` (`CLK` / `SCK`) | `GPIO 1` | Hardware SDMMC clock |
| **MicroSD (1-bit SD_MMC)** | `CMD` (**`MOSI`** on SPI adapters) | `GPIO 44` (**`RX`** on DevKitC-1) | Command / Response (`10kΩ` pull-up to `3.3V`) |
| **MicroSD (1-bit SD_MMC)** | `DAT0 / D0` (**`MISO`** on SPI adapters) | `GPIO 17` | Data line 0 (`10kΩ` pull-up to `3.3V`) |
| **MicroSD (1-bit SD_MMC)** | `DAT3 / CS` (**`CS`** on SPI adapters) | `3.3V` | Pull high to `3.3V` via `10kΩ` resistor (or leave unconnected if 3.3V adapter has onboard `10kΩ` pull-ups) |
| **I2C Bus** | `SDA, SCL` | `GPIO 47, 48` | Optional `SHTC3` (`0x70`), `QMI8658` (`0x6B`), `MPU6050` (`0x68`) |
| **I2S Audio** | `MCLK, BCLK, WS, DIN, DOUT` | `GPIO 12, 43 (`TX`), 38, 39, 21` | Onboard ES7210/ES8311 or external I2S Mic/DAC |

---

## 2. Feature Availability & Requirements Matrix

| Engine / Feature | Canonical ID | ESP32 Standard (No PSRAM) | Waveshare ESP32-S3 (16MB PSRAM) | Requirement (`EngineRequirements`) |
|---|---|---|---|---|
| **Clock Engine** (36 Themes) | `clock` | ✅ Active | ✅ Active | None |
| **Date Engine** | `date` | ✅ Active | ✅ Active | None |
| **Weather Engine** | `weather` | ✅ Active | ✅ Active | `needsNetwork=true` |
| **GIF Player** | `gifs` | ✅ Active (SD Streaming) | ✅ Active (PSRAM Buffering) | `needsSd=true` |
| **Crypto Ticker** | `crypto` | ✅ Active (4-bit dynamic depth + transition prefetch) | ✅ Active (8-bit + Quote Cache) | `needsNetwork=true`, `needsTls=true` |
| **Stock Ticker** | `stock` | ✅ Active (4-bit dynamic depth + transition prefetch) | ✅ Active (8-bit + Quote Cache) | `needsNetwork=true`, `needsTls=true` |
| **Audio Visualizer** | `audiovisualizer` | ⚠️ Active if I2S mic present | ✅ Active (Onboard ES7210) | `needsAudio=true` |
| **Decibel Meter** | `decibelMeter` | ⚠️ Active if I2S mic present | ✅ Active (Onboard ES7210) | `needsAudio=true` |
| **Temp & Humidity** | `temp` | ⚠️ Active if SHTC3 present | ✅ Active (Onboard SHTC3) | `needsTempSensor=true` |
| **Custom Message** | `message` | ✅ Active | ✅ Active | None |
| **Google Cast / Nest** | `google_cast` | ✅ Active | ✅ Active | `needsNetwork=true` |
| **Spotify Official Player** | `spotify` | ✅ Active (4-bit dynamic depth) | ✅ Active | `needsNetwork=true`, `needsTls=true` |
| **System Monitor** | `system_info` | ✅ Active | ✅ Active | None |
| **Universal Music Player** | `music_player` | 🚫 Skipped (*Requires PSRAM & Audio Output*) | ✅ Active | `needsPsram=true`, `needsAudioOutput=true` |
| **Master Dashboard** | `dashboard` | ✅ Active (4-bit dynamic depth + transition prefetch) | ✅ Active | None (Network/Sensor optional) |
| **GNews Live Ticker** | `gnews` | ✅ Active (4-bit dynamic depth + SD cache) | ✅ Active | `needsNetwork=true`, `needsTls=true` |
| **Arcade Marquee** | `marquee` | ✅ Active | ✅ Active | None |
| **MQTT Data** | `mqttdata` | ✅ Active (Up to 4 pages) | ✅ Active (Up to 6 pages) | `needsNetwork=true` |
| **Fighter Overlay** *(Transverse)* | `fighter` *(overlay)* | ✅ Active (32px mode) | ✅ Active (64px mode) | `needsSd=true` |

---

## 3. Power Supply Considerations
- **RGB LED Matrix**: HUB75 / HUB75E panels (P2, P2.5, P3, P4, P5).
- **Dedicated 5V Power Supply**: A 64x32 matrix can draw up to 4A at full white brightness. **Always power the matrix directly from the power supply, NOT through the ESP32 5V pin.**

---

## 4. Universal Engine Compatibility: Auto Depth & Auto Buffer

ArcadeMatrix features an advanced, memory-aware execution pipeline that allows all 22 engines (including heavy engines like `AnimatedGIF`, `Stock`, `Crypto`, `MUGEN`, and the 4 `Media Showcase` video streaming engines) to run on **classic ESP32 DevKit boards with 0 KB PSRAM** as well as flagship **ESP32-S3 boards with 16 MB PSRAM**:

- **🎨 Auto Color Depth (`dynamic_color_depth`)**:
  - **Rich 8-Bit Visuals by Default**: Clocks, fighting game animations, visualizers, messages, and marquees render at maximum 8-bit color depth (up to 256 brightness levels per RGB channel).
  - **Dynamic Sandbox Memory Reclamation**: When network engines (`stock`, `crypto`, `weather`, `gnews`) need to perform HTTPS requests, the HUB75 DMA engine temporarily downshifts to 4 bits under hardware blanking. This instantly frees **16 to 24 KB of contiguous DMA DRAM**, ensuring plenty of room for TLS handshakes and chunked JSON parsing without memory fragmentation.
  - **0 ms Instant Transitions**: When stock quotes, crypto prices, and sparkline charts are fresh in cache (`needsTlsFetch() == false`), the downshift is skipped completely. Stock and Crypto activate immediately in **full 8 bits with 0 ms transition time (zero display blanking)**.

- **⚡ Auto Buffering Pipeline (`render_pipeline: auto`)**:
  - **PSRAM Acceleration**: On ESP32-S3 boards, allocates a 16-bit canvas in PSRAM with double DMA buffers (`canvas_double`) for buttery-smooth 60 FPS tear-free rendering.
  - **SRAM1 Canvas Isolation**: On classic ESP32 chips, allocates the 8 KB off-screen canvas in **SRAM1** (non-DMA, CPU-only DRAM) during early boot before Wi-Fi and WebServer start. This preserves **8,192 bytes of contiguous DMA-capable memory in SRAM2**, preventing memory starvation.
  - **Tear-Free Single DMA**: Uses `Hub75BulkEncoder` sequential row bursts to commit frames atomically, eliminating scanline tearing even on single-buffered displays.

---

## 5. Detailed Hardware Compatibility & TLS Transition Prefetch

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

👉 *For the comprehensive technical breakdown (FPS, RAM, and DMA budgets), see the [Engine Compatibility Matrix](ENGINE_COMPATIBILITY_MATRIX.md).*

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
