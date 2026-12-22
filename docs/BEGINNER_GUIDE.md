# Beginner's Guide: Hardware, Wiring, Panels & Power Sizing

🇬🇧 English | 🇫🇷 [Français](BEGINNER_GUIDE_FR.md) | 🇪🇸 [Español](BEGINNER_GUIDE_ES.md)

This short, jargon-free guide goes straight to the essentials: picking the right controller board, choosing your **`HUB75`** panels, sizing your **`5V`** power supply (Amperage), and starting **ArcadeMatrix** in minutes.

---

## Table of Contents

- [1. How ArcadeMatrix Works (In 4 Quick Steps)](#1-how-arcadematrix-works-in-4-quick-steps)
- [2. Choose & Plug In Your Controller Board (3 Options)](#2-choose--plug-in-your-controller-board-3-options)
- [3. Compatible Panels, Resolutions & `5V` Power Sizing (Amperage)](#3-compatible-panels-resolutions--5v-power-sizing-amperage)
- [4. Wi-Fi Setup (`config/network.json` or Built-in Access Point) & First Boot](#4-wi-fi-setup-confignetworkjson-or-built-in-access-point--first-boot)
- [5. Quick Troubleshooting](#5-quick-troubleshooting)
- [6. Appendix: PC & Console Companion Tools (`ArcadeMatrix-tools.zip`)](#6-appendix-pc--console-companion-tools-arcadematrix-toolszip)
- [7. Online Mode vs Standalone Offline Mode (With `DMD Media Showcase`) — Which Should I Pick?](#7-online-mode-vs-standalone-offline-mode-with-dmd-media-showcase--which-should-i-pick)

---

## 1. How ArcadeMatrix Works (In 4 Quick Steps)

Your display is **100% standalone** (no computer needs to stay connected):
1. **Prepare a `FAT32` MicroSD card**: extract **[`ArcadeMatrix-sdcard.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-sdcard.zip)** directly to the root of the SD card. *Recommended:* open `config/network.json` in Notepad / TextEdit to enter your `2.4 GHz` Wi-Fi `ssid` and `password` *(or leave them blank to configure Wi-Fi on first boot via ArcadeMatrix's built-in `ArcadeMatrix` Wi-Fi)*.
2. **Flash the board in 1 click (one time only)**: plug the ESP32 into your PC/Mac via USB, open **[red77290.github.io/ArcadeMatrix](https://red77290.github.io/ArcadeMatrix/)** in Chrome or Edge, and click **Install**.
3. **Plug the board onto the LED panel & power with `5V`**: on boot, the DMD connects to your Wi-Fi and displays its IP address *(or starts the `ArcadeMatrix` access point / password `12345678` if none is configured — open `http://192.168.4.1`)*.
4. **Control from your phone or PC**: open **`http://arcadematrix.local`** (or the displayed IP) in any browser to pick retro clocks, enable weather/stocks, upload GIFs, or sync **Recalbox / Batocera**.

---

## 2. Choose & Plug In Your Controller Board (3 Options)

![The 3 ArcadeMatrix Hardware Setups](assets/guide/board_options_en.png)

### Option A — Classic ESP32 + Mortaca or BenFactory Daughterboard *(Solderless — `128×32` Max)*
- **Ribbonless sandwich mount**: the adapter board plugs **directly onto the `HUB75 IN` header on the back of Panel #1** (zero ribbon cable), and a **30-pin Classic ESP32** (`WROOM-32`, 15 pins per side) plugs straight on top. MicroSD slot and `5V` screw terminals are built in.
- ⚠️ **Resolution limit**: without PSRAM, Classic ESP32 supports **`64×32` and `128×32` ONLY** *(no `128×64` or `256×64`)*.
- 🔗 **Where to buy**: **[Mortaca Shield (DMDos)](https://www.mortaca.com/)** ([dmdos.net](https://www.dmdos.net/)) or **[BenFactory Arcade Board](https://benfactory.fr/categorie-produit/carte-arcade/)** + a `30-pin ESP32 DevKit V1`.
- **Web Installer Button**: **`Standard ESP32`**.

### Option B — All-in-One Waveshare `ESP32-S3-RGB-Matrix` *(Solderless — Up to `256×64` HD — Recommended)*
- **Direct plug**: features a factory-soldered rear female `HUB75` header and MicroSD slot — **it plugs directly onto the back of your first LED panel** with zero ribbon cable and zero soldering.
- **Extra features unlocked**:
  - **`128×64` and `256×64` HD** displays (16 MB PSRAM + 32 MB Flash), plus `64×32` / `128×32`.
  - All **4 exclusive HD clocks** (*Metal Slug*, *Pokédex*, *World Clock*, *Words Clock*).
  - **Built-in dual microphones** (Decibel meter + Live audio visualizer) & **speaker jack** (standalone WebRadio).
  - **Built-in `SHTC3` indoor temp/humidity sensor**, **`QMI8658` gyroscope** (automatic horizontal/vertical *TATE* rotation), **RTC clock**, and zero-SD-wear PSRAM Showcase video streaming.
- 🔗 **Official links**: **[Waveshare ESP32-S3-RGB-Matrix Store](https://www.waveshare.com/esp32-s3-rgb-matrix.htm)** | **[Waveshare Wiki](https://docs.waveshare.com/ESP32-S3-RGB-Matrix)**.
- **Web Installer Button**: **`Waveshare ESP32-S3 (N32R16V)`**.

### Option C — Custom DIY Soldering
No Mortaca / BenFactory shield exists for 44-pin `ESP32-S3` boards, so DIY soldered builds use an **`ESP32-S3-DevKitC-1 (N16R8 / N8R8)` with PSRAM** to get **`128×64` / `256×64` HD** and the 4 HD clocks at minimal cost (or a 30-pin `Classic ESP32` for `128×32` max).

#### C.1 — Recommended DIY Schematic: `ESP32-S3` with PSRAM (`N16R8` / `N8R8` — 44-Pin, up to `256×64` HD)
![Full-color DIY Soldering Diagram for ESP32-S3 N16R8](assets/guide/diy_wiring_esp32s3_en.png)

- **Parts**: `ESP32-S3-DevKitC-1 N16R8` (or `N8R8` — verify `R8` = 8 MB PSRAM) + a **direct `3.3V` MicroSD breakout** *(no 5V Arduino `LVC125A` level-shifter chip, since S3 uses high-speed native `1-bit SD_MMC`)* + a `10 kΩ` pull-up resistor between `CS` and `3V3`.
- ⛔ **Never wire anything to `GPIO 35`, `36`, `37`** (internally reserved for Octal PSRAM!). On the PCB, `GPIO 44` is printed **`RX`** and `GPIO 43` is **`TX`**.
- **Web Installer Button**: **`ESP32-S3 (N16R8 / N8R8)`**.

| HUB75 (Panel) | ESP32-S3 | HUB75 (Panel) | ESP32-S3 | 3.3V MicroSD (`SD_MMC`) | ESP32-S3 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Pin 1 (`R1`)** | `GPIO 4` | **Pin 9 (`A`)** | `GPIO 18` | **`CLK / SCK`** | `GPIO 1` |
| **Pin 2 (`G1`)** | `GPIO 5` | **Pin 10 (`B`)** | `GPIO 8` | **`CMD` (`MOSI`)** | `RX` (`GPIO 44`) |
| **Pin 3 (`B1`)** | `GPIO 6` | **Pin 11 (`C`)** | `GPIO 3` | **`D0` (`MISO`)** | `GPIO 17` |
| **Pin 4 (`GND`)** | `GND` | **Pin 12 (`D`)** | `GPIO 42` | **`CS / DAT3`** | `3V3` via `10 kΩ` |
| **Pin 5 (`R2`)** | `GPIO 7` | **Pin 13 (`CLK`)** | `GPIO 41` | **`VCC` / `GND`** | `3V3` / `GND` |
| **Pin 6 (`G2`)** | `GPIO 15` | **Pin 14 (`LAT`/`STB`)** | `GPIO 40` | *(Opt. I2C SHTC3/Gyro)* | `SDA=47`, `SCL=48` |
| **Pin 7 (`B2`)** | `GPIO 16` | **Pin 15 (`OE`)** | `GPIO 2` | *(Opt. I2S Audio DAC)* | `BCLK=TX(43), WS=38, DIN=21` |
| **Pin 8 (`E`)** | `GPIO 9` *(64px)* | **Pin 16 (`GND`)** | `GND` | | |

#### C.2 — Original DIY Schematic: `Classic ESP32` (`esp32dev` — 30-Pin, `128×32` Max)
![Full-color Original DIY Soldering Diagram for 30-pin Classic ESP32](assets/guide/diy_wiring_esp32_en.png)

- **Limit**: **`64×32` and `128×32` ONLY**. Connect `Pin 8 (E)` to `GND` (**never to `D18`**, which is the SD clock). Web Installer Button: **`Standard ESP32`**.

| HUB75 (Panel) | ESP32 (30p) | HUB75 (Panel) | ESP32 (30p) | MicroSD (`SPI`) | ESP32 (30p) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Pin 1 (`R1`)** | `D25` | **Pin 9 (`A`)** | `D33` | **`CS`** | `D5` |
| **Pin 2 (`G1`)** | `D26` | **Pin 10 (`B`)** | `D32` | **`SCK / CLK`** | `D18` |
| **Pin 3 (`B1`)** | `D27` | **Pin 11 (`C`)** | `D22` | **`MISO / DO`** | `D19` |
| **Pin 4 (`GND`)** | `GND` | **Pin 12 (`D`)** | `TX2` (`17`) | **`MOSI / DI`** | `D23` |
| **Pin 5 (`R2`)** | `D14` | **Pin 13 (`CLK`)** | `RX2` (`16`) | **`VCC`** | `3V3` *(or reg. `5V`)* |
| **Pin 6 (`G2`)** | `D12` | **Pin 14 (`LAT`/`STB`)** | `D4` | **`GND`** | `GND` |
| **Pin 7 (`B2`)** | `D13` | **Pin 15 (`OE`)** | `D15` | | |
| **Pin 8 (`E`)** | `GND` | **Pin 16 (`GND`)** | `GND` | | |

---

## 3. Compatible Panels, Resolutions & `5V` Power Sizing (Amperage)

Always buy **Indoor RGB `HUB75` / `HUB75E` LED Panels** (avoid *Outdoor* panels). **`P2`, `P2.5`, `P3`, `P4`, `P5`** is the pixel pitch in millimeters between two LEDs.

> 💡 **Physical Size Equivalence (`128×64` Panels):**
> - **`P2` panels in `128×64`** (`25.6 × 12.8 cm`) are widely available and have the **exact same physical size as a `P4` (`64×32`) panel**, with 4× more pixels! Chaining **`2× P2 (128×64)`** gives a **`256×64` HD** screen at the exact size of a classic pinball DMD (`51.2 × 12.8 cm`).
> - Likewise, a **`P2.5` panel in `128×64`** (`32 × 16 cm`) has the **exact same physical size as a `P5` (`64×32`) panel** (`64 × 16 cm` with 2 panels)!

![HUB75 Panels, Resolutions & 5V Power Amperage](assets/guide/panel_resolutions_en.png)

> [!CAUTION]
> **Strictly `5 Volts (5V)` ONLY (never `12V` or `24V`!).** Larger pitches (`P4`/`P5`) and more panels require higher Amperage (`A`). Having extra Amps is 100% safe — panels only draw the current they need.

### Reference Table: Panels, Dimensions & Required `5V` Amperage

| Resolution | Panels Used | Total Screen Size | Required Board | `config/hardware.json` / WebUI | `5V` Power Supply & Amperage Needed |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`64 × 32`** | **1× `64×32`** (`P2.5` to `P5`) | `16×8 cm` (`P2.5`) to `32×16 cm` (`P5`) | ESP32 or ESP32-S3 | `height=32`, `width=64`, `chain_length=1` | **USB-C `5V / 2A–3A` OK!** |
| **`128 × 32`** *(Classic DMD)* | **2× `64×32`** side-by-side (`P2.5`, `P3`, **`P4`**, **`P5`**) | • `2× P2.5`: `32 × 8 cm`<br>• `2× P3`: `38.4 × 9.6 cm`<br>• **`2× P4`: `51.2 × 12.8 cm`** *(Pinball DMD)*<br>• **`2× P5`: `64 × 16 cm`** | Classic ESP32 *(Mortaca / BenFactory / DIY)* or ESP32-S3 | `height=32`, `width=64`, `chain_length=2` | **USB-C `5V / 3A` (15W) OK** at normal brightness!<br>*(Plan `5V / 5A` [25W] if running 100% brightness on `P4`/`P5`)* |
| **`128 × 64`** | **1× `128×64`** (`P2`, `P2.5`, `P3`) | • `1× P2`: `25.6 × 12.8 cm` *(= 1× P4)*<br>• `1× P2.5`: `32 × 16 cm` *(= 1× P5)*<br>• `1× P3`: `38.4 × 19.2 cm` | **ESP32-S3 ONLY** *(not `esp32dev`)* | `height=64`, `width=128`, `chain_length=1` | **Dedicated `5V / 5A to 6A` PSU** (`25W–30W`) *(not USB-C)* |
| **`256 × 64` HD** *(2 Panels — Recommended)* | **2× `128×64`** side-by-side in **`P2`**, **`P2.5`**, or **`P3`** | • **`2× P2`: `51.2 × 12.8 cm`** *(= `2× P4` DMD)*<br>• **`2× P2.5`: `64 × 16 cm`** *(= `2× P5` DMD)*<br>• `2× P3`: `76.8 × 19.2 cm` | **ESP32-S3 ONLY** *(Waveshare or `N16R8`)* | `height=64`, `width=128`, `chain_length=2` | • **`2× P2`**: **`5V / 8A to 10A`** (`40W–50W`)<br>• **`2× P2.5` or `2× P3`**: **`5V / 10A to 12A`** (`50W–60W`, e.g. Mean Well `LRS-50-5` / `LRS-75-5`) |
| **`256 × 64` Giant Wall** *(8 Panels: 4×2)* | **8× `64×32`** (`P2.5`, `P3`, `P4`, `P5` in 2 rows) | • `8× P3`: `76.8 × 19.2 cm`<br>• **`8× P4`: `102.4 × 25.6 cm`** *(1 meter!)*<br>• **`8× P5`: `128 × 32 cm`** | *Raspberry Pi ([ArcadeMatrix_RPi](https://github.com/red77290/ArcadeMatrix_RPi)) — on ESP32-S3 use `2× 128×64`* | *(RPi version with `U-mapper`)* | • **`8× P2.5` / `8× P3`**: **`5V / 20A`** (`100W`, `LRS-100-5`)<br>• **`8× P4` / `8× P5`**: **`5V / 25A to 30A`** (`125W–150W`, `LRS-150-5`) |

**Wiring a dedicated `5V` PSU:** connect every panel directly to the `5V` PSU using the included power harnesses (**Red = `+5V`**, **Black = `GND`**), and wire `+5V` / `GND` to your controller's terminal (or keep a shared `GND` if powering the ESP32 via USB). On the back of the panels, follow the `➔` arrows: the controller goes into **`IN`** of Panel #1, and a short ribbon cable links **`OUT` (Panel 1) → `IN` (Panel 2)**.

---

## 4. Wi-Fi Setup (`config/network.json` or Built-in Access Point) & First Boot

> [!TIP]
> **Two ways to connect your `2.4 GHz` Wi-Fi** (a `FAT32` MicroSD card is still required to save settings):
> - **Method A (Direct — recommended while preparing the SD card)**: edit `config/network.json` on your PC/Mac.
> - **Method B (No JSON edit)**: leave `config/network.json` blank, power on the DMD, join its built-in Wi-Fi **`ArcadeMatrix`** (password: **`12345678`**), and open **`http://192.168.4.1`** → **System → Network**.

1. **Prepare the `FAT32` MicroSD card**: extract **[`ArcadeMatrix-sdcard.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-sdcard.zip)** directly to the root of the SD card (`config/`, `gifs/`, `fighters_32/`...).
2. **Choose how to enter your `2.4 GHz` Wi-Fi**:
   - **Method A — Edit `config/network.json` on the SD card** using *Notepad* (Windows) or *TextEdit* (Mac):
     ```json
     "wifi": {
         "ssid": "YourHomeWiFi_2.4GHz",
         "password": "YourWiFiPassword",
         "hostname": "arcadematrix"
     }
     ```
   - **Method B — Configure from your phone/PC without editing JSON**: leave `ssid` and `password` empty (`""`). On first boot, ArcadeMatrix starts its own Wi-Fi access point (**SSID**: `ArcadeMatrix`, **Password**: `12345678`). Join it, open **`http://192.168.4.1`** (use `http://`, not `https://`), go to **System → Network**, enter your `2.4 GHz` Wi-Fi, and click **Connect Wi-Fi** (saved directly to `/config/network.json` on the SD card).
   *(If your panel resolution differs from the default `128×32` = `2× 64×32`, you can also edit `config/hardware.json` — e.g. for `256×64` using `2× 128×64`, set `"width": 128, "height": 64, "chainLength": 2` — or change it later from the Web UI.)*
3. **Flash the firmware in 1 click** at **[red77290.github.io/ArcadeMatrix](https://red77290.github.io/ArcadeMatrix/)** in Chrome or Edge (`Standard ESP32`, `ESP32-S3 (N16R8 / N8R8)`, or `Waveshare ESP32-S3 (N32R16V)`).
4. **Insert the MicroSD card & power on**: once connected to your Wi-Fi, the DMD displays its IP. Open **`http://arcadematrix.local`** (or `http://<DISPLAYED_IP>`) on your phone or PC to control everything live (clocks, weather, drag-and-drop GIF uploads, [Recalbox / Batocera / RetroPie / MiSTer FPGA sync](FRONTEND_SYNC.md)).

---

## 5. Quick Troubleshooting

- **Red / Blue colors swapped**: in the Web UI (**System → Hardware → RGB Color Order**), switch `RGB` to **`RBG`** (or `BGR`) and Save.
- **Dark panel despite power**: check that the board is plugged into **`IN` (`J1`)** rather than `OUT`, or set **Matrix Driver** to **`FM6124 / FM6126A`**.
- **Flickering / ghosting**: enable **Invert Clock Phase (`clkphase`)** or increase **`Latch Blanking`** in **System → Hardware**.
- **Garbled blocks / panel #1 fails to sync on passive ESP32 boards (DMDos V3, Mortaca, BenFactory)**: enable **HUB75 Signal Damping (`signal_damping`)** (and try **Invert CLK Phase** if needed) in **System → Hardware**.
- **No USB port in Web Installer**: you are using a charge-only USB cable — swap to a real USB data cable in Chrome or Edge.

---

## 6. Appendix: PC & Console Companion Tools (`ArcadeMatrix-tools.zip`)

All optional PC, Mac, Linux, and retro-console helper scripts are bundled in a single standalone archive — **you never need to download or clone the firmware source code**:

👉 **[⬇️ Download `ArcadeMatrix-tools.zip` (Latest Release)](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)** *(also available directly on the [Web Installer](https://red77290.github.io/ArcadeMatrix/)).*

Unzip `ArcadeMatrix-tools.zip` on your computer to access the following tools inside `ArcadeMatrix-tools/`:

1. **`recalbox_daemon/` — Sync Recalbox, Batocera, RetroPie & MiSTer FPGA (Marquees + High-Scores + Showcase)**
   - **What it does**: Displays system & game marquees in `0 ms` as you browse your console or MiSTer OSD menus, triggers optional In-Game Showcase cards/gameplay videos, and celebrates personal High-Score records at 60 FPS (~3,100 MAME/FBNeo `.hi` ROMs, MiSTer `.nvm` / Neo-Geo `.sav`, and NVRAM decoded natively without external binaries).
   - **How to use**: Run `recalbox_daemon/install.ps1` (Windows PowerShell) or `./recalbox_daemon/install.sh` (macOS / Linux) — or `rpi_emulationstation_base_os_setup.sh` directly on RetroPie/MiSTer — and enter your console IP + your ArcadeMatrix IP.
2. **`pixelcade_sync/` — Download Official Pixelcade Marquees to Your SD Card**
   - **What it does**: Automatically downloads and organizes official Pixelcade console and arcade marquee banners onto your MicroSD card.
   - **How to use**: Plug your MicroSD card into your computer and run `pixelcade_sync/pixelcade_sync.ps1` (Windows) or `./pixelcade_sync/pixelcade_sync.sh` (macOS / Linux), selecting your SD card drive.
3. **`mugen_extractor/` — Add Custom MUGEN Fighters (`.fgt` Sprites)**
   - **Ready-to-use packs (no Python required)**: Download **[`fighters_32_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_32_esp32.zip)** (32px / TATE) or **[`fighters_64_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_64_esp32.zip)** (64px HD on ESP32-S3) and extract directly to the root of your SD card (`SD:/fighters_32/` or `SD:/fighters_64/`).
   - **Extract your own MUGEN roster**: Converts MUGEN character folders (`.sff` / `.air` in `chars/`) into pre-scaled RGB565 `.fgt` sprites + `index.txt` manifests for the `fighter` combat overlay. Double-click `mugen_extractor/start_extractor.bat` (Windows) or run `./mugen_extractor/start_extractor.sh` (macOS / Linux) — it installs Python `Pillow` automatically — or run `python3 mugen_extractor.py --src /path/to/chars --dest ./fighters_32`, then copy `fighters_32/` (or `fighters_64/`) to your SD card.
4. **`font_conversion/` & `bdf_to_amfont/` — Add Custom Fonts (Clock, Date & Message)**
   - **What it does**: Converts `.bdf` bitmap fonts into compact `.amf` SD fonts with zero external dependencies (`font_conversion/generate_fonts.py` batch-converts a whole `SD:/fonts/` folder in-place, while `bdf_to_amfont/bdf_to_amfont.py` converts a single file).
   - **How to use**: Copy `.bdf` files into `SD:/fonts/`, then run `python3 font_conversion/generate_fonts.py /path/to/SDCARD` (or `start_generate_fonts.bat` / `./start_generate_fonts.sh`). Your new fonts appear immediately in the Web UI dropdowns without restarting.
5. **`gif_indexation/` & `anim_compiler/` — Bulk Offline SD Preparation**
   - **What it does**: While everyday GIF uploads and folder management work directly in your browser via the Web UI **GIF File Manager**, `gif_indexation/generate_index.ps1` (`.sh`) lets you pre-index thousands of GIFs in bulk on a PC card reader, and `anim_compiler/gif2amanim.py` compiles raw `.amanim` streams.
6. **`home_assistant/` — Smart Home Automation Blueprints (`mqttdata`)**
   - **What it does**: Ready-to-import YAML blueprints (`home_assistant/blueprints/*.yaml`) for Home Assistant (`Settings → Automations & Scenes → Blueprints`) to stream live sensors, 24h history charts, tables, and weather to your DMD over MQTT.

---

## 7. Online Mode vs Standalone Offline Mode (With `DMD Media Showcase`) — Which Should I Pick?

With zero computer expertise required, you can power up your display in **3 ways** using the free **[DMD Media Showcase](https://github.com/red77290/dmd_media_showcase)** companion app:

1. 🌐 **100% ONLINE Mode (Zero files to copy onto the SD card)**:
   - Launch Showcase on your PC, Mac, or Docker NAS, and turn on **Showcase Server** in your display's Web UI (`🟢 Communication OK`). Your display streams thousands of retro games, movies, TV series, and anime live with zero repeats.
2. 💾 **100% OFFLINE Mode (PC Turned Off & No Internet — MicroSD Packs)**:
   - Open **Tab `7. Batch Scraper & Offline Packs`** in Showcase once from your PC, Mac, or smartphone:
     - **For Clock / Rotation Playlists**: generate `100` to `1,000+` à-la-carte `RGB888` `.gif` files (`Full Showcase`, `Video Only`, `Poster Only`..., `2s` up to `120s` max) sorted into `snes_platformer`, `megadrive_fighting`, `neogeo_run&gun` + `playlists.json`, and drop them into **`SD:/gifs/`** (or `SD:/gifs_tate/` on vertical panels).
     - **For Offline Recalbox / Batocera Cabinets**: import your `gamelist.xml` file(s) and copy **`showcase/`** (or `showcase_tate/`) + **`pixelcade/`** to the root of your SD card. Launching any game shows its marquee in `0 ms` and plays its `.gif` showcase after `3.5s` with zero server running!
3. ⚡ **HYBRID Mode (Automatic)**:
   - Keep `SD:/showcase/` on your SD card **and** leave **Showcase Server** enabled: your display always plays local SD `.gif` files first (`0` Wi-Fi traffic) and automatically asks the Online server only when you launch a new game missing from the SD card!
   - 👉 **[Read the Complete Beginner Tutorial (PC, Docker & Smartphone)](https://github.com/red77290/dmd_media_showcase/blob/main/docs/TUTORIAL_ONLINE_OFFLINE_SCRAPING.md)**

💬 Need help? Join the **[ArcadeMatrix Telegram Community](https://t.me/+DrSdAO8UMUViNmE0)**!

