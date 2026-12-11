# DMD Media Showcase & Console Sync (Recalbox / Batocera / RetroPie / MiSTer FPGA)

🇬🇧 English | 🇫🇷 [Français](FRONTEND_SYNC_FR.md) | 🇪🇸 [Español](FRONTEND_SYNC_ES.md)

## Table of Contents

- [🎬 Turnkey Media Discovery — Zero Config (dmd_media_showcase)](#-turnkey-media-discovery--zero-config-dmd_media_showcase)
- [🕹️ Recalbox, Batocera, RetroPie & MiSTer FPGA Sync + In-Game Showcase](#-recalbox-batocera-retropie--mister-fpga-sync--in-game-showcase)

---

## 🎬 Turnkey Media Discovery — Zero Config ([dmd_media_showcase](https://github.com/red77290/dmd_media_showcase))
The 4 Showcase engines (`retro_games`, `movie_showcase`, `series_showcase`, `anime_showcase`) pair with the **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** companion application running on a machine on your local network (Windows PC, Mac, Linux, NAS, or Docker) to stream zero-repetition RGB565 posters, panoramas, localized synopses (`en`, `fr`, `es`, `de`, `it`), and 30 FPS videos with zero files to prepare:
1. **0 config — launch the executable and it runs:** download **[the latest release](https://github.com/red77290/dmd_media_showcase/releases/latest)** and run **`dmd-media-showcase.exe`** (Windows `.zip`), **`DMD Media Showcase.app`** (macOS `.dmg`), `./start_showcase.sh` (Linux), or the Docker container. Encrypted API keys and tools are already bundled inside, and it automatically advertises itself as `http://dmdmediashowcase.local:8890`.
2. **Flip the toggle ON in your DMD:** in the ArcadeMatrix Web UI **Settings** tab (`MQTT & API` -> **🎬 DMD Media Showcase**), `http://dmdmediashowcase.local:8890` is already pre-filled (`showcase.enabled = false` by default). Toggle **Enable DMD Media Showcase** ON, click **Save Showcase Settings**, and verify the **`🟢 Communication OK (v3.0.0)`** badge.
3. **Enjoy & explore the built-in Web App whenever you want:** add `retro_games`, `movie_showcase`, `series_showcase`, or `anime_showcase` to your rotation (`selfPaced = true`, completing the full Poster + Synopsis + Panorama + Video Clip sequence cleanly before advancing). To customize visuals (Card Studio & live LED simulator, system/genre/decade tags, on-demand search, source priority) or check live **monitoring**, simply open the Web App at `http://dmdmediashowcase.local:8890/`.

## 🕹️ Recalbox, Batocera, RetroPie & MiSTer FPGA Sync + In-Game Showcase

ArcadeMatrix synchronizes in real time with **Recalbox**, **Batocera** (`v33+` for menu browsing), **RetroPie**, and **MiSTer FPGA** (`DE10-Nano` / `DE25-Nano`, `/media/fat`) to bring your arcade cabinet or gameroom to life:

### ✨ How It Works in Practice
1. **Menu Browsing (`0 ms` Instant Marquee, Zero Showcase Traffic)**: While scrolling through systems and games (EmulationStation or the MiSTer FPGA OSD across `_Arcade` `.mra` files, `_Favorites` `.mgl` shortcuts, and `games/<Core>/` folders), ArcadeMatrix immediately displays the corresponding Pixelcade marquee artwork from local storage with zero delay and **`0` HTTP requests** to Showcase.
2. **Launching a Game (Seamless In-Game Showcase)**:
   - The moment you launch a game (including external **Zaparoo NFC** or **MiSTer Remote** launches), the **classic marquee appears immediately** (no black screen or `"Waiting for content"` message).
   - **Offline In-Game Showcase (`0 ms`, Zero Server Needed)**: If you exported an Offline pack from **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** Tab #7 onto your SD card (`/showcase/<system>/<rom>.gif`, or `/showcase_tate/<system>/<rom>.gif` in TATE), `FrontendSync` plays the 24-bit `RGB888` `.gif` presentation directly from SD with **`0` network calls** — even when no Showcase server is running!
   - **Live Remote Fallback**: Otherwise, if **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** is enabled on your network and **In-Game Showcase** is turned on, Showcase prepares the launched game's full presentation on an isolated `{dmd_id}_sync` slot using dual lookup (`game` ROM basename / MRA `<setname>` + console `title` `fallback_query`, without disturbing autonomous `retro_games` rotation) — **Animated Info Card** + **Boxart/Marquee/Screenshot Panoramas** + **Gameplay Video** — and smoothly takes over the DMD as soon as Frame 0 is ready.
   - Choose how the display behaves while you keep playing:
     - **Play Once then Keep Marquee**: Plays the Showcase presentation once, then leaves the game's static marquee on screen.
     - **Alternate Marquee & Showcase**: Alternates between the Showcase sequence and a configurable pause on the classic marquee (e.g. `45s`).
     - **Loop Showcase Continuously**: Repeats the Showcase presentation while the game is running.
3. **Exiting a Game (Instant Marquee Resume & Automatic Server Process Abort)**: Returning to the console/MiSTer menu (`browsing`/`stopped`) immediately stops any in-game video, switches back to live menu marquees in `0 ms`, and automatically sends `DELETE /api/v1/clients/{sync_id}/queue` to cancel queued jobs and terminate any running server conversion processes (`dmd_show_converter`, `ffmpeg`, `yt-dlp`).
4. **MiSTer FPGA Specifics (Zero SD Wear, Live `.nvm` High-Scores & `MiSTer_SAM`)**:
   - Installs cleanly into hidden `/media/fat/Scripts/.arcadematrix/` (with an optional `Scripts/arcadematrix_sync.sh` OSD status entry), patches `log_file_entry=1` in `/media/fat/MiSTer.ini` while preserving all video/core settings, and hooks `/media/fat/linux/user-startup.sh` alongside `tty2oled`, `Zaparoo`, or `MiSTer_SAM` (surviving `update_all`).
   - Uses Linux `inotify` on RAM `/tmp` + an in-memory directory & `.mra` cache for **`0` repeated MicroSD reads** while scrolling the OSD, celebrates new Top 3 arcade records **live** the instant `Main_MiSTer` flushes `/media/fat/config/nvram/<MRA>.nvm` (or `/media/fat/saves/NEOGEO/*.sav`) when opening the OSD, supports `odelot/Main_MiSTer` RetroAchievements (`retroachievements.cfg` read-only + Web API), and automatically downgrades `MiSTer_SAM` attract demos to `"browsing"` (`0` background video transcodes).
5. **Automatic Shared MQTT Broker (Zero Re-install & Extra Free RAM)**:
   - Console sync scripts store **only your DMD's IP address** (`DMD_HOST`) and ask the DMD dynamically which MQTT broker to use.
   - When **Share Showcase MQTT Broker** is enabled and Showcase is running, ArcadeMatrix automatically switches to Showcase's MQTT broker and turns off its internal ESP32 MQTT broker to free precious RAM — and falls back to its built-in broker automatically if Showcase is turned off. **You never need to re-install the script on Recalbox, Batocera, RetroPie, or MiSTer FPGA!**
6. **Instant Replay Cache & 1-Click Cache Eviction**:
   - Enabling **Persistent On-Demand Conversion Cache** in Showcase saves converted game sequences on disk by `(System + Game + Resolution + Card Style)` so relaunching a previously played game starts **instantly** without re-scraping or re-converting.
   - Changed your mind on a card theme or layout? Click **🗑️ Evict Showcase Cache** directly in ArcadeMatrix (`Settings -> MQTT & API -> 🎮 FrontendSync`) to clear cached conversions in one click.

### 🚀 Step-by-Step Activation Tutorial
1. **Install the Console Sync Script (One-Time Setup)**:
   - Download and unzip **[`ArcadeMatrix-tools.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)** on your PC/Mac (no need to download the source code), then run `recalbox_daemon/install.sh` (Linux/macOS) or `recalbox_daemon/install.ps1` (Windows) — or install via SSH from `rpi_emulationstation_base_os_setup.sh` — select `Auto-Detect` (or `5) MiSTer FPGA`, default SSH `root` / `1`), and enter **only your ArcadeMatrix IP** (see [`tools/recalbox_daemon/README.md`](../tools/recalbox_daemon/README.md)).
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
