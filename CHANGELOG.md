# Changelog

All notable changes to the **ArcadeMatrix (ESP32)** firmware, WebUI, and tooling are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [4.6.2] - 2026-12-27

### Added
- **Dedicated `128×64` & `128×128` Weather Layout + Full Day/Condition Names**:
  - Added a dedicated `128×64` page layout in `src/engines/renderers/WeatherLayout.cpp` (double-size 48×48 weather icon on the left, day label over size-2 high/low temperatures on the right with automatic size-1 overflow fallback, and full-width condition or NOW line 2 along the bottom), centered vertically on `128×128` panels as well (thanks to `@TooncesToo` in `#102`).
  - Square and vertical panels (`64×64`, `32×64`) now render full unabbreviated day and condition names whenever they fit via `fitText()`, with native rendering unit tests covering `128×64`, `128×128`, `64×64`, and `32×64`.
- **HUB75 Shift-Register Row Drivers (`SM5266P` & `595 / SM5368`)**:
  - Wired `row_address_mode` into `MatrixEngine::begin()`: `5` enables `HUB75_I2S_CFG::SM5266P` (shift register + DE, hardware-verified on Waveshare ESP32-S3 + 2× P3 64×64 `Q3F32V4.1` panels — thanks to `@TooncesToo` in `#101`), `1` enables `HUB75_I2S_CFG::TYPE595` (`SM5368`), and `0` (plus legacy `2`–`4`) keeps `TYPE138`.
  - Cleaned up the WebUI `hw-row-addr-type` selector (EN/FR/ES tooltips & `CONFIGURATION*.md`), logged the resolved `row_addr` decoder at boot, and added native mapping tests.

### Fixed & Performance
- **Fixed Network-Triggered mDNS Reboot (`libmdns.a` Known-Answer Null Dereference)**:
  - Replaced the prebuilt ESP-IDF 4.4.7 `libmdns.a` with an exact source build in `lib/mdns/` adding the missing null-pointer guards in `_mdns_remove_scheduled_answer` (matching Espressif `esp-protocols@4fa3023`) and `_mdns_remove_parsed_question`, preventing reboots caused by truncated mDNS queries followed by known-answer packets (thanks to `@TooncesToo` in `#103`).
  - Compiling `lib/mdns/` with `-Os` without unused console commands also reclaims **1,040 B of Flash** on `esp32dev`.
- **Generic Dynamic Crypto & Stock Resolution (Zero Hardcoded Symbol Tables)**:
  - Removed hardcoded CoinGecko symbol→ID maps and Yahoo `CRYPTO_LIST` tables in favor of dynamic `/coins/markets?symbols=...` resolution with cached IDs, 3-step Dashboard routing (`MarketSymbolRouter.h`: CoinGecko `symbols` → Yahoo Finance → CoinGecko `ids` only for non-strict-Yahoo unresolved symbols), and dynamic `meta.instrumentType` detection (`#100`).
  - Switched CoinGecko batch parsing to zero-heap element-by-element `Stream&` streaming (`StaticJsonDocument<768>` + HTTP/1.0 single-shot against Cloudflare chunked encoding), shrank `YahooFinanceProvider::parsePayload` from a 2 KB heap doc to `StaticJsonDocument<384>`, and skipped non-US/index/FX 404 logo fetches.
  - **`esp32dev` Dual-OTA Flash Budget**: `firmware-esp32dev.bin` drops to **`1,997,200 B`** (`-800 B` smaller than `v4.6.1`, `1,648 B` under the `1,998,848 B` Dual-OTA ceiling / `+34,416 B` under `ota_0`).

## [4.6.1] - 2026-12-22

### Improved & Fixed
- **Instant First-Boot Wi-Fi Access Point Onboarding (`ArcadeMatrix` / `12345678`)**:
  - Added `WifiConfig::hasConfiguredSsid()` as a single source of truth in `src/core/ConfigLoader.h` (reused by `ConfigLoader` and `AppRuntime`), treating both empty (`""`) and legacy placeholder (`"MyNetwork"`) SSIDs as unconfigured.
  - An unedited SD card now starts pure `WIFI_AP` immediately (`0 s` wait instead of a `15 s` STA timeout) with zero periodic `10 s` / `30 s` background STA reconnect scans disrupting phones connected to `http://192.168.4.1`, while preserving the exact same boot/runtime path for already-configured Wi-Fi networks.
  - Applied `BoardProfile::current().configureWifiTxPower()` (`17 dBm` RF surge cap on `esp32dev`) and `WiFi.setSleep(false)` in pure `WIFI_AP` mode, and shipped empty `"ssid": ""` / `"password": ""` defaults in `release/sdCard/config/network.json` (`#98`).
- **Accurate & Harmonized Wi-Fi Setup Documentation (EN / FR / ES)**:
  - Fixed the documented fallback SoftAP SSID (`ArcadeMatrix`) and password (`12345678`) and removed the inaccurate "Captive Portal" mention across `docs/QUICKSTART{,_FR,_ES}.md` and `docs/CONFIGURATION{,_FR,_ES}.md` (thanks to `@TooncesToo` in `#97`).
  - Updated the Web Installer Beginner's Guide (`webinstaller/index.html`), `docs/BEGINNER_GUIDE{,_FR,_ES}.md`, `README{,_FR,_ES}.md`, and `release/sdCard/README{,_FR,_ES}.md` to present both Wi-Fi setup methods: editing `config/network.json` or configuring via the built-in `ArcadeMatrix` Wi-Fi (`http://192.168.4.1` → *System → Network*) (`#98`).

## [4.6.0] - 2026-12-19

### Added
- **Dynamic Multi-Tag Vintage Sign Catalog (`/signs/_tags.tsv`)**:
  - Replaced hardcoded sign categories with an open multi-tag metadata system persisted atomically to `/signs/_tags.tsv` (`<slug>\t<label>\t<tags>`), allowing users to organize any custom logo (soda, diner, cinema, brands, retro gaming, etc.) with dynamic filter pills, tag-filtered live carousel, and dynamic `cat_<tag>` rotation playlists.
  - Added `POST /api/signs/meta` and extended `POST /api/signs/upload?id=&name=&tags=` and `GET /api/signs` (dynamic `cat_<tag>` presets + per-sign `tags` array), fully documented in `docs/openapi.yaml`.
- **Mobile-Friendly Upload & Tag Editor Modal**:
  - Added an interactive Upload / Edit popup in Signs Studio where users enter a human-readable **Sign Name** (ArcadeMatrix automatically derives the clean `<slug>.vsg` filename so mobile users never have to rename files manually) and pick/type **Tags** with 1-tap quick-pick chips.
  - Added a `🏷` quick-edit button on every sign card to rename or re-tag existing signs without re-uploading, with full EN/FR/ES i18n parity.

### Fixed & Performance
- **Zero-Truncation Dense Single-Layer Vector Rendering (`esp32dev` `128×32` & `ESP32-S3` `256×64`)**:
  - Fixed silent half-logo truncation on dense single-layer cursive SVGs (e.g. Coca-Cola) exceeding `kMaxProjPts` (`512` on `esp32dev`, `1024` on `ESP32-S3`): added adaptive screen-space sub-pixel vertex collapse plus an unbounded zero-heap `fillCompoundPolygonStreaming` fallback and direct stroke streaming (0 extra SRAM, covered by `test_vsg1_high_vertex_single_layer_no_truncation`).
- **`esp32dev` Capability-Driven WebUI Pruning (`-4.1 KB` Flash Reclaimed)**:
  - Automatically prunes the 4 uncompiled audio/sensor/PSRAM engine schemas (`decibelMeter`, `audiovisualizer`, `music_player`, `temp`), the WebRadio HTML/JS card, and 52 exclusive i18n keys during `esp32dev` builds in `scripts/build_webui.py` (keeping S3 WebUI 100% untouched), holding `firmware-esp32dev.bin` (`1,997,968 B`) comfortably below the `1,998,848 B` Dual-OTA ceiling (`ADR-0006`).

## [4.5.2] - 2026-12-16

### Added
- **Auto-Persisted Global Vintage Sign Configuration (`/signs/_state.bin`)**:
  - Automatically persists global Signs Studio settings (3D mode, Single/Double-Face rotation, all light-physics sliders, optical layer masks, color wheel palette, 4-face Cube selection, carousel mode, and pinned sign) to microSD with atomic `.tmp` + rename and IEEE 802.3 CRC-32 validation — zero manual save button needed and zero SD wear while dragging sliders (`persist: false` during `input`, saved once on release `change`).
  - Automatically restores global settings and resumes any pinned sign or carousel on reboot.
- **Single-Face vs Double-Sided 3D Sign Rotation (`doubleSided` / `sign_3d_double_sided`)**:
  - Lets users switch live (and per rotation instance) between realistic single-face 3D signs (naturally mirrored when viewed from behind at 180°) and double-sided readable signs, with full EN/FR/ES i18n and OpenAPI support.
- **SD Sign Delete Button (`🗑`) & Higher ESP32-S3 VSG1 Capacity**:
  - Added per-card delete button (`DELETE /api/signs/file`) with automatic Cube 4 dock cleanup.
  - Raised ESP32-S3 PSRAM-backed `.vsg` limits to **`48 KB` / `128` layers / `8,000` vertices** (while keeping `12 KB` / `64` layers / `2,600` vertices on non-PSRAM `esp32dev`).

### Fixed & Performance
- **Pixel-Perfect Multi-Resolution Vector & 3D Rendering (ESP32-S3 `256×64` & `esp32dev` `128×32`)**:
  - Fixed ESP32-S3 AET half-open scanline bounds (`fastCeilInt(yBot - 0.5f) - 1`), clamped near-horizontal edge slopes, and raised the scanline intersection cap from `64` → **`128`** across both S3 and `esp32dev`, eliminating stray horizontal lines and scrambled long typography (`SUPER NINTENDO`, `SUPER FAMICOM`, `WORLD OF Nintendo`) with `0` pixel discrepancy across all 42 built-in signs.
  - Fixed 3D depth Z-fighting (`nintendo_dual_neon` red/blue mixing) via deterministic layer-ordered side-wall sorting and raised S3 `kMaxSideQuads` to `640` (`0 B` extra RAM via `union`).
  - Replaced uniform side-wall decimation with corner-preserving curve-only decimation (`kMaxSideQuads = 248` on `esp32dev`), eliminating diagonal tracing lines inside polygonal letters (`100¥`, `PS2`).
- **`esp32dev` Streaming `.vsg` Upload, Chunked Catalog, Zero-Heap SD Carousel & Wi-Fi Stability**:
  - Replaced RAM-buffered `.vsg` upload with zero-OOM streaming directly to microSD + incremental CRC-32, and streamed `GET /api/signs` via `beginChunkedResponse` (`~360 B` RAM) to prevent catalog truncation after uploads.
  - Replaced heap-allocated carousel catalog scan with zero-heap streaming SD iteration, freed the outgoing scene before decoding the next sign on `esp32dev`, and eliminated silent fallback to `playstation_symbols`.
  - Fixed long-running `esp32dev` Wi-Fi/mDNS stalls in Sign mode: released `VsgFrameWorkspace` (`~27 KB`) in `SignEngine::pause()` for `WEBUI_SYNC`, added guaranteed `1 ms` Core 1 yield in `FrameScheduler` + `30 FPS` pacing on `esp32dev`, restarted `mDNS` cleanly after Wi-Fi reconnects, and escalated wedged STA states after 3 retries.
  - Enabled deterministic **Zopfli** RFC 1952 gzip compression in `scripts/build_webui.py` (`-6.1 KB` on `WebUI.h`), keeping `firmware-esp32dev.bin` (`1,994,832 B`) comfortably below the `1,998,848 B` Dual-OTA ceiling (`ADR-0006`).

## [4.5.1] - 2026-12-15

### Performance
- **GPU-Grade Vintage Sign Vector Pipeline (`VsgSignRenderer` — `2.2×` to `3.3×` Faster CPU + Zero-PSRAM-Thrash on ESP32-S3 `256×64`)**:
  - **0-Wait-State Internal SRAM Workspace on ESP32-S3**: places the `66.8 KB` hot rendering buffers in Internal SRAM whenever healthy headroom remains, eliminating Octal-PSRAM L1 DCache thrashing at `256×64` HD.
  - **Fixed-Point Q16.16 Active Edge Table (AET) & Convex Quad Fast-Path (`ESP32-S3`)**: replaces per-scanline float edge divisions with single-setup Q16.16 slopes, packed `int32_t` scanline hit sorting, and precomposed `3×3` [`FaceProjector`] homographies (zero per-vertex `cubeFace` branches).
  - **Adaptive Half-Res Chamfer Neon EDT (`128×32` = `8 KB` L1-Resident on `256×64` HD)**: runs 2-pass Chamfer distance propagation entirely inside ESP32-S3's `32 KB` L1 DCache with byte-level zero-skip and smooth `2×2` bilinear upsampling.
  - **100% Integer Q8 Pixel Shader & Pure 32-Bit SWAR RGB565 Bloom**: replaces per-pixel `sqrtf()` acrylic shading with an integer `(1 - d^2)^2` polynomial, adds 1-bit `m_litBits` coverage with 8-pixel byte-skip, and implements branchless `0x07E0F81FU` SWAR RGB565 saturating bloom (`3.5×` faster bloom) with `-O3` on ESP32-S3.
  - **Dual Benefit for Non-PSRAM `esp32dev` (`-128 B` Flash & `~4 KB` SRAM Reclaimed vs `v4.5.0`)**: compiles a specialized compact Q16.16 scanline + zero-Half-Res path under `-Os` (`firmware-esp32dev.bin = 1,998,288 B`, strictly under the `1,998,848 B` Dual-OTA ceiling) while still benefiting from the integer Q8 shader, 1-bit `m_litBits`, zero-`sqrtf` acrylic, and SWAR RGB565 bloom.

## [4.5.0] - 2026-12-15

### Added
- **Vintage Arcade Sign Engine (`SignEngine` + `VsgSignRenderer` + `SignApiRoutes`)**:
  - Real-time 60 FPS pure-RGB vector renderer for `VSG1` binary signs across any LED panel resolution (`64x32` up to `256x64` & vertical TATE), with monolithic 3D solid extrusion, `2D` / `Spin 360` / `Gimbal` / `Cube 4` modes, neon gas tube ignition & flicker, fiber-optic sparkles, chrome specular sweep, and 6 fiber color-wheel palettes.
  - **Dual-Mode Architecture**: works both as multi-instance screens in the normal rotation (with bounded min/max sliders in the WebUI) and as a dedicated **Signs Studio** max-priority preemption page (`SignPreemptController` + `SIGN_PREEMPT`) with live sliders, optical layer toggles, carousel mode, and custom `.vsg` upload.
  - **4-Face Cube Selector (`Cube 4`)**: per-card `🧊` toggles (max 4 signs) + visual `F1`–`F4` Cube Dock with live DMD updates and zero-RAM-duplication `faceMap[4]` (1–3 selected signs randomly duplicate to fill empty faces without duplicating decoded signs in DRAM; 0 signs uses salted Auto mode).
  - **Unified Browser-Relayed GitHub Catalog Sync**: fetches the 42 curated signs (`Mikado`, `SEGA`, `Nintendo`, `Capcom`, `Taito`, `Cave`, `SNK`, `PlayStation`, `Xbox`, etc.) from `arcadematrix_sign_studio` via browser HTTPS and uploads missing/updated `.vsg` files to microSD `/signs/` with zero ESP32 TLS overhead.
  - **Complete OpenAPI 3.0.3 Specification (`docs/openapi.yaml`)**: documents `/api/signs`, `/api/signs/state`, `/api/signs/preempt`, `/api/signs/live`, `/api/signs/upload`, `/api/signs/file`, `cubeFaces`, and boot reset diagnostics (`reset_reason`, `unexpected_reset`, `last_reset_engine`) on `/api/status`.

### Performance & Fixed
- **Zero-Fragmentation `esp32dev` Non-PSRAM Sign Engine (`-24 KB` DRAM & Dual-OTA ADR-0006 Fit)**:
  - Reclaims inactive `SignPreemptController` double-buffer slots immediately via Core 1 lock-free QSBR render epoch (`releaseInactiveSlotAfterFrame`), drops redundant `m_cov8` plane (`-4 KB` in `128x32`), compacts `VsgNearPixel` halo to `RGB332` on `!AM_CAP_PSRAM_FEATURES` (`-4 KB`), and pre-scans exact vector capacities (`reserveExact`) to eliminate `2×` heap slack and Wi-Fi drops while browsing signs.
  - Excludes S3-only audio/sensor engines and WebUI audio controls on `esp32dev` to keep `firmware-esp32dev.bin` strictly within the Dual-OTA `ota_0`/`ota_1` ceiling (`<= 1,998,848 B`), while preserving all 42 built-in signs, audio, and sensors on ESP32-S3.

## [4.4.1] - 2026-12-14

### Fixed & Performance
- **Locked 8-Bit HUB75 DMA Across `FrontendSync` & Showcase `.dmdz` Streams on `esp32dev` (`AppRuntime` + `DisplayRuntime` + `PipelineSelectionPolicy` + `FrontendSyncEngine` + `ShowcaseStreamPlayer`)**:
  - Pre-allocates permanent runtime singletons (`InGameShowcaseEngine`, `SyncCelebrationEngine`, `WebUiSyncEngine`, `FrontendSyncEngine`, `RotationManager`) in the Persistent System Zone below the Matrix DMA Sandbox so DRAM1 Pool 3 (`0x3FFE_0000+`) stays contiguous, and delays `FrontendSyncEngine::begin()` until after the boot IP banner.
  - Locks 8-bit HUB75 DMA (`40.3 KB` on `128x32`) *before* spawning `SyncShowcaseWkr` (`8 KB` stack), closes the `.dmdz2` staging TCP socket and frees `m_streamIoScratch` before `allocateSpscRing`, replaces cliff `8 → 4`-bit fallbacks with a progressive `8 → 7 → 6 → 5 → 4 → 2` ladder, and eliminates `<= 6-bit` CIE near-black (`cie <= 3`) red LSB floor noise.
- **Animated `.gif` Marquee RAM Headroom & `-fno-exceptions` Core 0 Hardening (`GifEngine` + `PixelcadeArtResolver`)**:
  - Prevents `GifEngine::playGif()` on non-PSRAM `esp32dev` from allocating the `22.6 KB` `AnimatedGIF` decoder on top of `40.3 KB` 8-bit DMA when `< 20 KB` of post-decoder internal 8-bit SRAM would remain — defers decoder allocation by 1 tick (preserving the pre-opened `FsFile` so large folders like `/pixelcade/mame/` are never re-walked) while `DisplayRuntime` steps DMA down, then upgrades back to 8-bit automatically on `.png` marquees and `.dmdz` streams.
  - Hardens `PixelcadeArtResolver` against low-heap `std::bad_alloc` aborts under `-fno-exceptions` on Core 0 (`largest_free_block` guards + zero-clone `std::move` variant assembly).
- **60-Second Zero-Config Console Power Auto-Switch (`ConsolePresencePolicy` + `AppRuntime`)**:
  - Replaces blocking `16 KB`-heap-gated probe tasks (which stalled indefinitely during Showcase or GIF playback) with a zero-stack non-blocking LwIP `O_NONBLOCK` TCP socket state machine on ports `22` / `80` (`900 ms` Wi-Fi timeout + `TCP RST` / `ECONNREFUSED` live-stack detection + `3 s` offline confirmation retry).
  - Adds local mDNS (`MDNS.queryHost`) resolution for `.local` / single-label LAN hostnames (`recalbox`, `recalbox.local`, `batocera.local`, `retropie.local`) and zero-config cabinet auto-discovery when `console_host` is left empty.
- **Smart Showcase (`ingame_override_existing`) Live Config Reload & SD Cache Hygiene (`FrontendSyncEngine`)**:
  - Immediately re-queues online Showcase regeneration when card/video presentation settings (scroll speed, layout, theme, FPS, video mode, color boost) are edited in-game, and purges stale cross-alias `.dmdz` / legacy `.gif` cache files when persisting a fresh `.dmdz` to microSD.

## [4.4.0] - 2026-12-13

### Added
- **MiSTer FPGA Zero-Config `FrontendSync` (`DE10-Nano` / `DE25-Nano`, `/media/fat`)**:
  - Unified event-driven daemon (`tools/recalbox_daemon/arcadematrix_daemon.py`) adds `MiSTerStateReader` + `LinuxInotifyPoller` (`0%` idle CPU, zero MicroSD wear) with `.mra`/`.mgl` parsing, OSD menu cancel recovery, Zaparoo NFC launches (`GAMEID`), and `MiSTer_SAM` attract-mode handling.
  - One-command `--setup-mister` installer across `install.sh`, `install.ps1`, and `rpi_emulationstation_base_os_setup.sh`, plus live `.nvm` / Neo-Geo `.sav` Top-3 High-Score celebrations and read-only RetroAchievements support in `arcadematrix_companion_sync.py`.

### Performance
- **~70 KB Lossless `esp32dev` Dual-OTA Flash Reclamation (Zero Removed Features)**:
  - Unifies `IconService` & `ArtworkService` on `LitePngDecoder` (`AM_CAP_JPEGDEC=0` on `esp32dev`, dropping `JPEGDEC`), packs trilingual WebUI i18n & engine catalog losslessly in `scripts/build_webui.py`, converts 51 active clock sprites to zero-SRAM 4-bpp `PROGMEM` palettes (`ClockSpriteBank::blitPacked4bpp`), and migrates `MqttDataEngine` from `PubSubClient` to zero-heap `net::RawMqttSocket` (+77 KB headroom below `ota_0`).

### Fixed
- **Critical `v4.3.28` `esp32dev` SD Crash & Watchdog Hotfix (`Esp32DevProfile` + `FrontendSyncEngine`)**:
  - Reverts `esp32dev` SdFat config from `DEDICATED_SPI` back to `SHARED_SPI | USER_SPI_BEGIN` — fixes the ESP32 Arduino 2.x FreeRTOS multi-task `SPI_MUTEX_UNLOCK()` panic / reboot loop (`greiman/SdFat#349`) when Core 0 and Core 1 share microSD access.
  - Adds `vTaskDelay(1)` Core 0 yielding (every 4 KB read chunk and every 16 directory entries) and `isJobCancelled()` scroll abort to `openArtViaDirIndexOnWorker()`, eliminating `IDLE0` TWDT watchdog reboots and UI/MQTT freezes during first-visit `.fidx` builds on large FAT32 folders.
- **Unified In-Game Showcase + High-Scores / RetroAchievements Lifecycle & Zero-Fragmentation `esp32dev` Playback (`FrontendSyncEngine` + `GifEngine` + `DisplayRuntime`)**:
  - Replaces independent drifting timers between In-Game Showcase (`.gif` or `.dmdz`) and High-Score / RetroAchievements cards with a single deterministic sequence (`Marquee → Showcase → Records → RetroAchievements → Marquee`), waiting for chained cards to finish before starting the next Marquee dwell countdown so Showcase and Records never collide or cut each other off.
  - Eliminates the `esp32dev` SRAM1 fragmentation bug where games with High-Scores (e.g., Street Fighter 2X) stopped playing Showcase after 5–6 loops: `InGameShowcaseEngine::refineDynamicRequirements()` now clears `preferredColorDepth` for flat 5×7 text Records/RA cards (evaluated strictly after `refineDynamicRequirements()` in `DisplayRuntime`), and `GifEngine::setKeepDecoderWarm()` pins the single 22.6 KB `AnimatedGIF` decoder across transient Marquee PNG restores and Records cards for the duration of an offline `.gif` Showcase game (released cleanly on game exit, `WEBUI_SYNC`, `OTA`, or OOM fallback) — zero `8-bit ↔ 4-bit` DMA teardowns and zero `22.6 KB` reallocations.
  - Closes the tick-boundary race where `updateOfflineShowcaseCycle()` checked only atomic flags without `m_inGameEngine->isDisplayEngaged()`, consumes stale `m_needsPipelineReeval` flags on `DisplayRuntime` `RESUME`, verifies `SyncShowcaseWkr` actually spawned before clearing `m_webUiYieldedJobToken`, and recovers cleanly from stale server-purged online `readyItemId` streams.

## [4.3.28] - 2026-12-13

### Performance & Fixed
- **Instant O(1) Game Marquees on `esp32dev` via Auto-Built FAT32 `.fidx` Directory Index & `DEDICATED_SPI` (`Esp32DevProfile` + `FrontendSyncEngine` + `PixelcadeArtResolver`)**:
  - Switches `esp32dev` VSPI microSD mount from `SHARED_SPI` to `DEDICATED_SPI | USER_SPI_BEGIN` (VSPI is dedicated exclusively to the SD slot on `esp32dev`), enabling continuous multi-block `CMD18`/`CMD25` SD reads (2×–3× faster across catalogs, PNG/GIF/DMDZ playback, and FAT32 walks).
  - Adds a zero-config, zero-retained-RAM binary FAT32 `dirIndex` cache (`_catalog/<folder>.fidx`) strictly on `esp32dev` (`!AM_CAP_PSRAM_FEATURES && !USE_SD_MMC`, zero impact on ESP32-S3 on-demand downloads) for large folders (`>= 16 KB` catalog, e.g., `mame` 11k+ files, `nintendo_ds`, `psx`, `snes`, `console`): builds once in a single sequential pass (~2–4 s, persisted on SD across reboots), then opens any game marquee in **~40–60 ms** via `SdFat` direct `open(&dir, dirIndex)` with name verification, automatic 8-byte incremental append for newly added files, and self-healing rebuild if files are deleted/reorganized on PC.
- **Recalbox 10.1 Virtual Arcade Board Preservation (`PixelcadeArtResolver` + `arcadematrix_daemon.py`)**:
  - Preserves Recalbox 10.1 manufacturer/board virtual systems (`auto-arcade-capcom-cps1/2/3`, `auto-arcade-cave`, `auto-arcade-neogeo`, `auto-arcade-sega-stv`, `auto-arcade-nintendo`) instead of downgrading them to generic `fbneo`/`mame`, routing CPS1/CPS2/CPS3/Cave/NeoGeo/ST-V directly to their compact dedicated Pixelcade folders first.
  - Compacts `PixelcadeArtResolver` primary/secondary folder lookup tables into zero-pointer NUL-packed `.rodata` strings (~1.7 KB Flash reclaimed on `esp32dev`).

## [4.3.27] - 2026-12-13

### Fixed
- **3D Arcade Fallback Marquee Always Preserved (`MessageEngine::activate`)**:
  - Fixes a regression where switching from `GifEngine` to `MessageEngine` called `displayMessage(currentMsg)` inside `activate()`, resetting `m_arcade3dStyle = false` and randomly downgrading the full-panel bi-color 3D gold/red arcade banner to thin 1px default 5×7 text.
- **Instant `esp32dev` Marquee Browsing for Publisher Systems & Newly Scraped Games (`FrontendSyncEngine` + `PixelcadeArtResolver`)**:
  - Prioritizes local Pixelcade marquee lookups ahead of periodic Showcase HTTP `/api/v1/health` probes in `SyncShowcaseWkr` so SD wheel browsing never stalls for 1.2s+ behind a network health timeout on wakeup or when the Showcase PC is offline.
  - Skips blind FAT32 pre-scans of `/pixelcade/console/` and indexed `/pixelcade/<system>/` folders on `esp32dev` whenever `_catalog/*.txt` exists on SD (keeping direct SD probes as fallback for unindexed/custom packs), and raises `kSingleHopSafetyMs` (`650 ms` → `1500 ms`) to absorb tail-of-FAT32 opens on 11k+ `mame/` directories with zero intermediate text flash.
- **High-Score / RetroAchievements vs In-Game Showcase Cycle Stability on `esp32dev` (`FrontendSyncEngine` + `ShowcaseStreamPlayer`)**:
  - Pauses `GifEngine` via `onBeforeLiveStream` on non-PSRAM `esp32dev` before allocating the 9 KB SPSC ring (freeing ~22–30 KB internal SRAM cleanly), retries transient `!playedOk` cycles in `alternating`/`loop` mode instead of permanently stopping Showcase while High-Score cards keep looping, raises stream progress stall tolerance from `5 s` to `10 s` to survive `7.5 s` celebration preemptions, and prevents `updateSyncCardCycle()` from cutting off active Offline Showcase GIFs.
- **Zero Dual-Core `SdFat::FsFile` Crash on `esp32dev` Game Launch (`FrontendSyncEngine::tryPlayMarqueePath`)**:
  - Fixes a dual-core data race where Core 1 passed `&m_preopenedArtFile` into `GifEngine::playGif()` / `decodePng()` without holding `sdMutex` while Core 0 `SyncShowcaseWkr` closed/overwrote `m_preopenedArtFile` on the next `playing` event, causing a `SdFat` double-free panic/reboot and leaving the SPI SD bus wedged. `m_preopenedArtFile` is now atomically moved into a Core-1 stack-local `FsFile` strictly inside `SdLockGuard`.

## [4.3.26] - 2026-12-13

### Added
- **Opt-In 60s Console Power Auto-Switch (`ConsolePresencePolicy` + `AppRuntime` + WebUI)**:
  - Adds a disabled-by-default `auto_sync_console_power` toggle and `console_host` IP/hostname setting under *System → Console Sync* (EN/FR/ES with `?` tooltips).
  - Runs a lightweight, zero-MQTT ephemeral Core 0 TCP probe (`port 22` SSH / `port 80` HTTP, `350 ms` timeout, `0 B` retained RAM between probes) every `60 s` (with 1 fast `3 s` confirmation retry on offline miss): automatically activates Console Sync / Showcase when the cabinet powers ON, and cleanly stops `FrontendSyncEngine` (freeing full SRAM) to resume the Clock / Rotation when the cabinet powers OFF (even on hard power switch cut).

### Fixed
- **Full Showcase Card Layout, Theme & 6–60 FPS Alignment (`data/index.html` + `ConfigSanitizer` + `FrontendSyncEngine`)**:
  - Replaces legacy incompatible ESP32 layout/theme values (`full_bleed`, `minimal_banner`, `arcade_cabinet`, `dark_oled`) with canonical Showcase layouts (`classic_split`, `poster_right`, `badge_header`, `hero_banner`, `minimal_arcade`) and themes (`tinted`, `poster_wash`, `neon_border`, `amber_dmd`, `pure_black`), with automatic transparent migration of existing configs.
  - Aligns `video_fps` range to `6..60` in parity with `ArcadeMatrix_RPI` and `dmd_media_showcase`.

## [4.3.25] - 2026-12-13

### Fixed
- **Zero-Clock-Fallback Self-Healing in Console Sync (`FrontendSyncEngine` + `PixelcadeArtResolver`)**:
  - Eliminated unexpected fallback to idle Rotation/Clock when staying on a game for an extended period on `esp32dev` (non-PSRAM) and ESP32-S3:
    1. Waits until `InGameShowcaseEngine` has genuinely disengaged (`!isDisplayEngaged()`) before restoring a static `.png` marquee, and routes every post-Showcase / Offline-Showcase marquee restore through `restoreActivePresenterOrFallback()` instead of unchecked `(void)gif->playGif()` calls.
    2. Adds a zero-allocation `SyncPresenterRecoveryState` guard in `FrontendSyncEngine::loop()` (`O(1)` stack booleans with zero wheel-browsing latency impact): if both `GifEngine` and `MessageEngine` become inactive while a game/system is active (e.g. non-preemptive `WEBUI_SYNC` eviction on `esp32dev` or transient SD/RAM reopen contention after Showcase/Celebration), immediately restores the active marquee or falls back to the 3D arcade banner while scheduling up to 3 bounded marquee reopen retries (`1.5 s` interval).
    3. Recovers orphaned Offline Showcase GIF cycles (`recoverOrphanedOfflineGif`) and resumes `WebUiYield`-interrupted `.dmdz`/live In-Game Showcase sessions (`m_webUiYieldedJobToken`) once `WEBUI_SYNC` completes, so High-Score/RetroAchievements cards and Showcase cycles continue normally in `alternating` / `loop` modes.

## [4.3.24] - 2026-12-12

### Fixed
- **Reliable Post-Update Cloudflare OTA Telemetry Check-In (`data/index.html`)**:
  - Moved silent startup OTA check-in into `loadVersion()` so it runs on WebUI open regardless of the active tab (previously only ran inside `initOta()` when opening the `System` tab), reusing the already-fetched `/api/version` payload with zero extra ESP32 requests.
  - Added `am_last_ota_check_ver` alongside `am_last_ota_check_ts` in `localStorage` and only persists both on a successful Cloudflare Worker response: any firmware upgrade (Auto-OTA, manual `.bin` upload, or USB Web Installer) now immediately bypasses the 12-hour cooldown on the first WebUI open and reports the new version.

### Added
- **Clickable Update Notification & Persistent Sidebar Update Badge (`data/index.html`)**:
  - Extended `showToast()` with clickable action support and added a persistent `#sidebar-ota-badge` (`⬆ vX.Y.Z`) in parity with `ArcadeMatrix_RPI`.
  - When a newer release is detected at startup, displays a localized (EN/FR/ES) clickable notification toast and sidebar badge that redirect directly to **System → Updates** with the release details and **Download & Install** button pre-populated.

### Improved
- **Lossless `WebUI.h` PROGMEM Compaction (`scripts/build_webui.py`)**:
  - Strips redundant leaf text inside verified `[data-i18n]` HTML tags (populated synchronously at `DOMContentLoaded` via `setLanguage()`), minifies inline `style="..."` attributes, and derives `ENGINE_META_MAP` from `COMPILED_ENGINE_CATALOG` — saving **~3.6 KB** of `esp32dev` Dual-OTA Flash (`WebUI.h`: `136,053 B → 132,437 B`).

## [4.3.23] - 2026-12-12

### Added
- **Full-Panel Bi-Color 3D Arcade Fallback Banner (`ArcadeFallbackBannerStyle` + `MessageEngine` + `FrontendSyncEngine`)**:
  - Replaced the flat small cyan fallback text when a system or game marquee is absent/downloading with a full-panel bi-color metallic gold-to-fire (`#FFF5B8` / `#FFC400` / `#FF3800`) 3D crimson-extruded (`#A80C1E` / `#5A0618`) arcade marquee framed by subtle amber-red rails (`#7A1400`), using `PressStart2P12pt7b` (1× on `128×32`/`64×32`, 2× on `256×64`/`128×64`/`64×64`) and `PressStart2P9pt7b` on narrow panels, with UTF-8 Latin accent folding and zero heap allocation on Core 1.
  - Strictly isolated behind `MessageEngine::displayArcadeMarquee()` (`m_arcade3dStyle`) so regular playlist messages, WebServer API banners, and `"WAITING FOR MARQUEE"` remain unchanged.
- **Dynamic `_catalog/_folders.txt` Discovery & Recalbox SD-First Folder Resolution (`FrontendSyncEngine`)**:
  - Prioritizes exact Recalbox/Batocera `cleanSystem` folders on the microSD before falling back to canonical Pixelcade primary/secondary folders on both ESP32-S3 and `esp32dev`, enabling zero-fallback custom-resolution marquee packs.
  - Checks local SD `/pixelcade/_catalog/<folder>.txt` first and discovers newly populated upstream Pixelcade folders automatically via on-disk binary search of `_catalog/_folders.txt` (`0 B` persistent RAM), with safe offline fallback to `isKnownEmptyPixelcadeFolder()`.

## [4.3.22] - 2026-12-11

### Fixed
- **Universal `BUILTIN_SYSTEM_MAPS` Fast-Path Resolution for All Systems (Zero RAM Cache) (`PixelcadeArtResolver` + `FrontendSyncEngine` + `BuiltinSystemMaps`)**:
  - Added zero-allocation `PixelcadeArtResolver::collectFastSystemStems()` querying `.rodata` `BUILTIN_SYSTEM_MAPS[]` uniformly for **every** system (including Recalbox/Batocera virtual/display names such as `Capcom Play System 1/2/3`, `Sammy Atomiswave`, `Sega Model 2/3`, `Sega Naomi 2`, `32x`, `Neo Geo`, `Mega Drive`, etc.) — eliminating per-system special cases and avoiding any extra RAM cache.
  - Wired `collectFastSystemStems()` into both `FrontendSyncEngine::handleSystemEvent()` (ESP32-S3 Core 1) and `FrontendSyncEngine::processWorkerArtJob()` (`esp32dev` Core 0, capped to top 3 `.png` probes when `_catalog/console.txt` is present) so every mapped system resolves on probe #1 (`< 5 ms` on S3, `< 40 ms` on `esp32dev`) with zero cyan text flash and zero redundant FAT32 misses.
  - Audited all 243 entries in `BuiltinSystemMaps.h` against `pixelcade/console/`: promoted real existing filenames ahead of missing ghost stems (`naomi2`, `model2`, `sammy`, `colecovision`, `vsc`, `c210`, `cps1/2/3`, `atomiswave`, `arcade`, `3ds`, `supervision`, `zx81`, `gx4000`, `fmtowns`) and added missing canonical aliases (`32x`, `sega model 2`, `sega model 3`, `sega naomi 2`).

## [4.3.21] - 2026-12-11

### Fixed
- **Full Non-PSRAM Rotation Eviction (`ClockEngine` + `GifEngine` + `WeatherEngine` + `DateEngine` + `AgendaEngine` + `MessageEngine` + `SysInfoEngine` + `MarqueeEngine`)**:
  - Enabled `evictOnInactiveLowMemory() = true` across stateless and SD-cached engines on `esp32dev` (`!hasPsram`) so inactive engine shells (e.g., 4x `ClockEngine`, `GifEngine`, SD-backed `WeatherEngine` with 30 forecast `String`s) never remain pinned as fragmentation pillars between HUB75 DMA reconfigurations.
  - Shared `GifEngine`'s 64-entry constrained anti-repeat ring statically (`s_sharedRecentHashes[64]`) so rotation eviction preserves non-repeating GIF playback while shrinking `sizeof(GifEngine)` by 256 B, and persisted `WeatherEngine`'s 60 s failure backoff across evictions.
- **GNews Zero-Fragmentation TLS Isolation & Binary SD Cache (`GNewsService` + `GNewsEngine` + `DisplayRuntime`)**:
  - Replaced the `16 KB` `DynamicJsonDocument` `/gnews_cache.json` SD cache with a zero-heap binary POD cache (`/gnews_cache.bin`), eliminating `24.9 KB` DRAM spikes during SD reload under active HUB75 DMA and freeing ~1.5 KB of `esp32dev` Flash.
  - Decoupled JSON parsing (`SpiRamJsonDocument`, PSRAM on S3 / scoped `10 KB` on `esp32dev`) from snapshot storage: `_snapshot.articles` (`8.5 KB`) is released before opening TLS on `!hasPsram`, the JSON doc is destroyed on parse return, and the `WiFiClientSecure` TLS session (`~40 KB`) is completely closed **before** `ensureArticleStorage()` commits the new articles (`-20 KB` peak DRAM).
  - Fixed silent `CHARGEMENT...` / `LOADING...` (`status = 5`) lock-in when `parseGNewsJson()` fails after HTTP 200 (now transitions cleanly to `status = 4` and restores prior cached articles from `/gnews_cache.bin` on transient refresh errors), added `GNewsEngine::consumePipelineReevalRequest()` to recover automatically after WebUI bulk-transfer deferrals, and fixed `DisplayRuntime::maybeReconfigurePipelineFor()` so non-PSRAM TLS engines still receive their DMA-released `prefetchData()` window even when `dynamic_color_depth = false`.
- **Priority Single-Page WebUI Loading on `esp32dev` (`WebUiSyncEngine` + `WebServerAPI`)**:
  - Every cold `200 OK` load of `/` or `/index.html` on non-PSRAM boards now unconditionally engages `WEBUI_SYNC` to completely evict the active rotation while serving the compressed single-page WebUI; cached `304 Not Modified` reloads and subsequent `/api/*` calls continue without interrupting playback (ESP32-S3 unchanged).
- **Strict 8-Bit DRAM Admission Gate for Fighter Overlays (`OverlayManager` + `FighterEngine`)**:
  - Replaced `esp_get_free_internal_heap_size()` (which included ~25–30 KB of 32-bit-only IRAM unusable by `malloc()` or FreeRTOS stacks) with strict `MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT` free + largest-block checks (`>= 36 KB` free8, `>= 16 KB` largest8, `>= 16 KB` DMA, `>= 8 KB` largestDma on `esp32dev`), plus `NetworkBudget::isBulkTransferActive()` / active-stream guards and `batchBuf[256]` stack safety so Fighter overlays cleanly skip activation under tight or fragmented DRAM instead of crashing. Also avoided acquiring `sdMutex` on pure sprite tile cache hits.

## [4.3.20] - 2026-12-11

### Fixed
- **Weather Plain-HTTP Filtered Streaming, Trilingual I18n Loading Notice & MicroSD Cache (`WeatherEngine` + `OpenWeatherMapProvider` + `I18n`)**:
  - **Removed False `needsTls = true` Requirement**: OpenWeatherMap uses plain `http://` (`0` mbedTLS); `WeatherEngine` now declares `needsTls = false` (`internalPersistentBytes = 4000`, `internalContiguousBytes = 8192`), eliminating spurious `NetworkBudget::canStartTlsSession()` denials and unnecessary HUB75 DMA teardowns.
  - **84 % Lower Peak RAM (`~8 KB` vs `~50 KB`)**: Added `&cnt=24` and `HTTP/1.0` filtered JSON streaming (`DeserializationOption::Filter` into `SpiRamJsonDocument(8192)` directly from `http.getStream()`, zero `http.getString()` contiguous copy).
  - **Localized Loading Label & Persistent SD Cache**: Replaced the hardcoded English `"WEATHER..."` string with `I18n::getWeatherLoadingLabel()` (`METEO...` / `CLIMA...` / `WEATHER...`), added compact atomic `/weather_cache.bin` POD persistence so forecasts survive WebUI/FrontendSync evictions and reboots without flashing the loading notice, and fixed `updateWeather()` so explicit per-instance languages are no longer overwritten or cleared prematurely.
- **Instant Pixelcade System Wheel Logos (`cps1`, `cps2`, `cps3`, `atomiswave`) on ESP32 & ESP32-S3 (`FrontendSyncEngine` + `PixelcadeArtResolver` + `BuiltinSystemMaps`)**:
  - **Catalog-First Lookup**: When `/pixelcade/_catalog/console.txt` is present on MicroSD, `processWorkerArtJob()` skips 60–80 blind FAT32 scans across the 1,233-entry `/pixelcade/console/` folder and resolves the exact filename via `_catalog/console.txt` (`< 1 ms` in PSRAM / `~15 ms` on ESP32) followed by a single `sd.open()`.
  - **Direct Priority Aliases**: Added missing `capcom play system 1/2/3/i` and `sammyatomiswave` aliases in `BuiltinSystemMaps.h`, matched space-normalized lookup keys (`sammy_atomiswave` -> `sammy atomiswave`), promoted embedded arcade board keywords (`cps1`/`cps2`/`cps3`/`atomiswave`/`naomi`) ahead of speculative prefixes, and probed `.png` before `.gif` (`<stem>` before `sys_<stem>`) in `handleSystemEvent()`.
- **Long-Rotation Showcase Fluidity & Fighter Overlay / GIF Transition Crash Prevention (`ShowcaseStreamPlayer` + `FighterEngine` + `GifEngine` + `SdSpace` + `RotationManager` + `Core0Lifecycle`)**:
  - **Zero `Fighter -> GIF` Transition Reboots**: Raised non-PSRAM `gif_preload` task stack (`4 KB → 5 KB`) and `Lifecycle0` stack (`4.6 KB → 5 KB`), added missing `if (guard)` `SdLockGuard` checks around `GifEngine::stop()` / `deactivate()` SD closes, capped `FighterEngine::getFightersDir()` SD wait to `150 ms` (well inside the `800 ms` cooperative shutdown budget to avoid quarantines), and gave FreeRTOS `IDLE0` a `15 ms` reap window so `FgtLoader`'s `6 KB` stack is reclaimed before `GifEngine` allocates `22.6 KB AnimatedGIF`.
  - **Smooth 60 FPS Fighter Overlays Over Clocks & Weather (`DisplayRuntime` + `ClockFace` + `FighterEngine`)**: Fixed Fighter overlays freezing at `1–4 FPS` on dirty-tracked clocks (`Megaman`, `Sonic`, `Mario`, `Castlevania`, `Pokedex`, `Words`, `WorldMap`) and `Weather` by marking `result.rendered` / `result.framebufferChanged` and propagating `m_surface->markExternalDraw()` during active combat (with `ClockFace::consumeExternalDraw()` repainting clean backgrounds without resetting clock animations) plus realtime `FrameScheduler` pacing. Doubled `FighterEngine` SD read batch (`256 B → 512 B`) and added 2-slot sprite tile cache reuse on pure horizontal slides (`~75 %` fewer SD reads on `esp32dev`).
  - **Long-Run Showcase SPSC & Zero SD Seek-Thrashing**: Eliminated unaligned partial-sector SD writes and per-frame SdFat read/write seek-thrashing on `esp32dev` by aligning the first TCP->SD write to offset `512` (`496 B`), coalescing subsequent writes into `512 B` multi-sector bursts (`1,536 B`), and batching concurrent playback writes at `<= 4 Hz` (`250 ms` cadence) while the SPSC ring is full. Disallowed Fighter overlay on non-PSRAM `MediaShowcaseBase`, deferred periodic 30-min `SdSpace` FAT32 free-cluster scans while a Showcase/MQTT stream or OTA is active, extended `RotationManager`'s Core 0 eviction wait to `1200 ms` (with WDT feed), relaxed `allocateSpscRing()` & `IO_SCRATCH_BYTES` headroom to preserve atomic `8,448 B` frames and `3 KB` scratch under heap fragmentation, extended pre-Frame-0 SD staging to `8 s`, and tightened partial-frame refill sleep to 1 tick.

## [4.3.19] - 2026-12-10

### Fixed
- **Eliminated Occasional Media Showcase Video Stuttering on Classic ESP32 (`esp32dev`) (`ShowcaseStreamPlayer`)**:
  - **Contiguous SD Cache Preallocation (`SdFat::preAllocate`)**: [`ScopedSdCacheFile::openReadWrite()`](src/engines/showcase/ShowcaseStreamPlayer.cpp) now calls `file.preAllocate(contentLength)` when HTTP `Content-Length` is known, keeping `/cache/showcase_live.dmdz` contiguous (`FILE_FLAG_CONTIGUOUS`) so SD writes skip FAT32 cluster allocation overhead and any seek executes in $O(1)$ without FAT table walks.
  - **Complete MicroSD Staging Before Frame 0**: Extended the post-Info-Card download completion window from `1 s` to up to `6 s` while TCP bytes are actively arriving (with a `1.5 s` network stall guard), so larger `25 FPS` clips finish staging 100 % onto MicroSD and close TCP cleanly (`0` Wi-Fi traffic, `0` interleaved SD writes/seeks during playback).
  - **Full SPSC Ring Refill Priority & Snappy Core 1 Wakeup**: Core 0 now tops up the full SPSC ring from SD (`pumpSdToRing(m_spscRing.capacity())`, `256 B` threshold, `3 ms` idle sleep) before any fallback TCP write, and [`computeSelfPacedWakeupMs()`](src/engines/showcase/ShowcaseStreamPlayer.cpp) keeps Core 1 wakeup at `2 ms` (instead of `8 ms`) during brief frame underruns (`<= 120 ms` overdue).

## [4.3.18] - 2026-12-10

### Fixed
- **Eliminated Permanent Inactive-Engine DRAM Pinning Across All Engines & Services (Zero Memory Bleed on `esp32dev`)**:
  - **`DashboardEngine` & `DashboardDataProvider`**: Removed `8 KB` `DashFetch` task spawning from `initialize()` and gated it strictly to PSRAM boards (`AM_CAP_PSRAM_FEATURES`); implemented `needsTlsFetch()` to eliminate redundant DMA teardowns when data is fresh; cooperatively exits `DashFetch` on `deactivate()` and clears `m_iconCache` on non-PSRAM (reloading icons from SD in ~2 ms on `activate()`).
  - **`SpotifyEngine` & `GoogleCastEngine`**: Moved `SpotPoll` and `CastPoll` (`8 KB` each) from `initialize()` to lazy `activate()`, cooperatively exit on `deactivate()`, enabled `evictOnInactiveLowMemory() = true`, removed ADR-0002 `psramFound()` leaks, and call `artworkService.clear()` on non-PSRAM (`-4 to 16 KB` album-art bitmaps freed immediately). Also wired `artworkService.clear()` into `WebRadioService::releaseDecoderStorage()`.
  - **`WeatherEngine`**: Aligned with `GNewsEngine`/`AgendaEngine` by implementing `needsTlsFetch()` + DMA-released `prefetchData()`, removing `startFetchTask()` from the Core 1 `update()` hot path, and gating the `8 KB` `weather_fetch` worker to PSRAM boards.
  - **`CryptoEngine` & `StockEngine`**: Removed `uint16_t iconPixels[256]` (`512 B` per symbol) from `AssetQuoteCache` map entries (`-512 B × N` DRAM) in favor of a single transient `512 B` active-symbol icon buffer freed in `deactivate()` & destructor.
  - **`MessageEngine`, `GNewsEngine`, `GNewsService` & `DLNAService`**: Unloaded custom `.amf` font bitmaps in `MessageEngine::deactivate()` (reloading on `activate()`, matching `DateEngine`); enabled `evictOnInactiveLowMemory() = true` on `GNewsEngine` (`-3.4 KB` instance DRAM); reset stale pre-reboot transient failure backoff in `GNewsService::loadFromSd()` when 0 articles are cached (preventing a cold reboot from staying stuck on `ERREUR RESEAU` while still preserving daily quota lockout); released `DLNAService` SOAP accumulator capacity after each request.

## [4.3.17] - 2026-12-10

### Fixed
- **Eliminated `GNewsService` `JSON deserialize error: NoMemory` / `IncompleteInput` on Classic ESP32 (`esp32dev`) (`GNewsEngine` + `GNewsService` + `SecureHttpSession`)**:
  - **Proper DMA-Released TLS Transition Prefetch & SD Cache Gating (`GNewsEngine`)**: Implemented `needsTlsFetch()` and `prefetchData()` (matching `AgendaEngine` / `StockEngine` / `CryptoEngine`) and preloaded `/gnews_cache.json` during `initialize()`. Once articles are cached on SD, `needsTlsFetch()` returns `false` across all subsequent rotations until the configured daily budget (`requests_per_day`) / `cache_ttl_min` window expires (zero DMA teardown, zero blanking, zero TLS handshake). When a refresh is genuinely needed on non-PSRAM `esp32dev`, TLS runs exclusively inside `DisplayRuntime`'s DMA-released transition window instead of spawning an `8 KB` Core 0 `gnews_fetch` worker alongside active HUB75 DMA; also removed `startFetchTask()` from the Core 1 `update()` hot path.
  - **Direct HTTP/1.0 Filtered JSON Streaming (`GNewsService` + `SecureHttpSession`)**: Added `SecureHttpOptions::useHttp10` (`HTTPClient::useHTTP10(true)`) so `gnews.io` serves an unchunked stream directly into `deserializeJson(doc, response.stream(), DeserializationOption::Filter(filter))` keeping only `title`, `description`, `content`, and `source.name` — eliminating the full-body `String payload = response.body()` copy (~15 KB DRAM), eliminating the duplicate `8.5 KB` `merged` vector, shrinking the JSON document to `12 KB` on `esp32dev`, closing `SecureHttpSession` (~35 KB mbedTLS) before `saveToSd()`, and preventing secondary API key waste on local parse failures.
- **Eliminated Progressive Showcase Video Lag After Rotations on Classic ESP32 (`esp32dev`) (`GNewsEngine` + `ShowcaseStreamPlayer`)**:
  - **Release `8.5 KB` GNews Article Storage on Non-PSRAM `deactivate()`**: `GNewsEngine::deactivate()` now calls `gnewsService.releaseArticleStorage()` on non-PSRAM boards (preserving SD cache freshness via `_hasPersistedArticles` and reloading from `/gnews_cache.json` in ~15 ms on next `activate()`), returning `8,480 B` of contiguous internal DRAM so Showcase keeps its full `4 KB` SD staging scratch and `9.2 KB` atomic SPSC ring instead of degrading to tiny staging chunks / partial-frame decodes after a few rotations.
  - **SD-to-SPSC Ring Refill Priority (`ShowcaseStreamPlayer`)**: Inside the non-PSRAM playback loop, Core 0 now refills the SPSC ring from SD (`pumpSdToRing(4096)`) **before** pumping any remaining TCP download, and passes `0 ms` socket wait whenever Core 1 signals `m_spscConsumerNeedsTopUp`.

## [4.3.16] - 2026-12-10

### Fixed
- **Eliminated Classic ESP32 (`esp32dev`) `ShowcaseWkr` Stack Canary Reboot on Rotation to Media Showcase (`MediaShowcaseEngines` + `ShowcaseDiscovery`)**:
  - Slashed the `ShowcaseWkr` (`5,120 B`) call chain during rotation + mDNS/HTTP health discovery from `4,960 B` down to `~1,824 B` (`-3,136 B` stack saved, zero increase to worker stack RAM):
    - [`ShowcaseDiscovery::verifyShowcaseHealthHttp()`](src/core/net/ShowcaseDiscovery.cpp): replaced `reqBuf[192] + rxBuf[768]` on stack with a single transient `768 B` RAII heap buffer allocated only after `lwip_connect()` (`1,056 B → 112 B`, `-944 B`).
    - [`MediaShowcaseBase::runWorkerLoop()`](src/engines/MediaShowcaseEngines.cpp): moved `CardSnapshot` + `AcquiredItemInfo` into a transient RAII heap struct (`1,184 B → < 96 B`, `-1,104 B`).
    - [`MediaShowcaseBase::acquireItemViaMqtt()`](src/engines/MediaShowcaseEngines.cpp) & `acquireItemViaHttp()`: replaced temporary stack-copy assignments (`CardSnapshot{}` / `AcquiredItemInfo{}`) with zero-stack in-place `reset()`, and isolated JSON parsing + `start_card` command formatting into `__attribute__((noinline))` helpers (`1,808 B → 720 B` and `1,600 B → 800 B`).
- **Fixed `MarioClock` 128×32 Backward Moonwalk on Exit (`MarioClock.cpp`)**:
  - Aligned `Phase::RunOut` in `128×32` compact mode with `ArcadeMatrix_RPI` (`mario_clock.rs`) and wide/portrait modes so Mario runs forward off the right edge of the panel (`runnerX += pace * dt` until `w + MARIO_JUMP_W + 16`) instead of sliding backward to the left.

## [4.3.15] - 2026-12-09

### Fixed
- **Eliminated ESP32-S3 `loopTask` Stack Overflow Reboot During FrontendSync Menu Browsing (`FrontendSyncEngine::handleGameEvent` + `src/main.cpp`)**:
  - Extracted JSON parsing (`parseGameEventJsonPayload`), local Pixelcade SD marquee probing (`probeLocalMarqueeArtOnSd`), and heap-backed offline Showcase SD probing (`probeLocalOfflineShowcaseOnSd`, replacing the `1,536 B` stack array `offlineProbes[12][128]`) into `__attribute__((noinline))` helpers, cutting `FrontendSyncEngine::handleGameEvent()`'s stack frame from `3,488 B` down to `896 B` (`-2,592 B`) while invoking `handleSystemEvent()`, `GifEngine::playGif()`, `SD_MMC`/`FATFS`, and `PNGdec` during menu scrolling.
  - Overrode `getArduinoLoopTaskStackSize()` via `SET_LOOP_TASK_STACK_SIZE(12 * 1024)` in [`src/main.cpp`](src/main.cpp) on ESP32-S3 (`AM_CAP_PSRAM_FEATURES`, leaving Classic ESP32 `esp32dev` unchanged at `8,192 B`) for generous SD_MMC/FATFS/PNG headroom.

## [4.3.14] - 2026-12-09

### Fixed
- **Eliminated Classic ESP32 (`esp32dev`) `gif_preload` Stack Canary Bootloop (`GifEngine::pickNextCandidate`)**:
  - Removed the `2,048 B` fixed stack array `char subDirs[16][128]` from [`GifEngine::pickNextCandidate()`](src/engines/GifEngine.cpp) (replaced with a `12 B` `std::vector<String>` that allocates zero heap bytes on the nominal `index.txt` path), shrinking the `pickNextCandidate()` stack frame from `2,640 B` down to `< 600 B` so the `4,096 B` `gif_preload` task stack on non-PSRAM `esp32dev` keeps `~2 KB` of free headroom during `SdFat` playlist weight/index lookups while preserving the `4 KB` internal SRAM savings introduced in `v4.3.9`.
- **Web Installer Release Sync (`.github/workflows/pages.yml`)**:
  - Added `release: [published]` trigger so the GitHub Pages Web Installer portal stays synchronized with newly published firmware releases.

## [4.3.13] - 2026-12-09

### Fixed
- **Optional Software HUB75 `CLK` / `LAT` Signal Damping (`signal_damping`) for Passive Adapter Boards (`MatrixEngine` + `ConfigLoader` + `ModularConfigManager` + `WebServerAPI` + WebUI)**:
  - **Eliminates Electrical Ringing / Double-Clocking Without Hardware Mods**: `ESP32-HUB75-MatrixPanel-DMA` forces all HUB75 pins to `GPIO_DRIVE_CAP_3` (`40 mA`) inside `display->begin()`, which can cause electrical ringing and garbled/unsynchronized blocks on Panel #1 with recent `ESP32-D0WD-V3 rev 3.1` batches on passive adapter boards lacking series damping resistors or `74HCT245` level shifters (`DMDos Board V3`, Mortaca, BenFactory, direct PCB).
  - **Zero-Regression Opt-In Hardware Toggle (`signalDamping = false` by default)**: Adds a single hardware boolean (`signal_damping` / `signalDamping`, `hw-signal-damping` switch in **System → Hardware**, trilingual `EN` / `FR` / `ES`, OpenAPI & SD `config/hardware.json`). When enabled, [`MatrixEngine::begin()`](src/core/MatrixEngine.cpp) applies `GPIO_DRIVE_CAP_1` (`10 mA`) on `CLK` and `GPIO_DRIVE_CAP_2` (`20 mA`) on `LAT` immediately after `display->begin()`, surviving all dynamic color-depth reconfigurations (Invariant 21) while preserving 100 % identical default behavior (`40 mA`) when disabled.

### Changed
- **Documentation Onboarding & Navigation**: Streamlined `README*` onboarding and added documentation index tables and TOCs across trilingual `EN` / `FR` / `ES` docs, plus HUB75 Signal Damping troubleshooting guidance across `CONFIGURATION*`, `BEGINNER_GUIDE*`, and the Web Installer.

## [4.3.12] - 2026-12-08

### Added
- **Live In-Game Showcase MicroSD Stream Saving & Smart Metadata Override (`FrontendSyncEngine` + `ShowcaseStreamPlayer` + `DmdMediaMeta` + `PixelcadeArtResolver`)**:
  - **Lossless `.dmdz` MicroSD Capture (`ingame_save_to_sd`)**: Optionally persists live `FrontendSync` In-Game Showcase streams onto MicroSD (`SD:/showcase/<console>/<game>.dmdz` and `SD:/showcase_tate/<console>/<game>.dmdz`) in lossless 16-bit True-RGB565 `DMDZ` v2 format via atomic temp-file rename (`commitRenameToTarget`), bounded slow-Wi-Fi `DMDM` trailer tail-drain (`<= 350 ms`), automatic superseded `.gif` sibling cleanup, and offline `.dmdz`-first probing (`0` network calls on subsequent launches, with seamless live-stream self-healing if a local `.dmdz` file is unreadable).
  - **Zero-Heap Embedded `DMDMETA` Signature Verification (`ingame_override_existing`)**: Extracts canonical 16-hex render signatures (`sig`) from `.dmdz` `DMDM` EOF trailers (`<= 384 B` tail read) and `GIF89a` `0x21 0xFE` multi-sub-block Comment Extensions (`<= 1,024 B` head read reusing Core 0's `m_streamIoScratch`, `0 B` worker stack array) and passes `if_none_match_sig` to `dmd_media_showcase` (`< 2 ms` `"not_modified"` local playback when unchanged, automatic regeneration when Card layout, video duration, FPS, Studio profile, or language changed, and `< 2 s` offline SD fallback if the server is unreachable).

### Changed
- **Lossless Row-Wise WebUI i18n Table Packing (`scripts/build_webui.py`)**:
  - Deduplicates repeated `en` / `fr` / `es` translation keys across DEFLATE's 32 KB window with build-time Node.js `assert.deepStrictEqual` verification, shrinking `WebUI.h` by `12,848 B` and expanding `esp32dev` 4 MB Dual-OTA Flash headroom to `+35,472 B`.

## [4.3.11] - 2026-12-06

### Added
- **Offline MicroSD Showcase GIF Synchronization (`FrontendSyncEngine` + `PixelcadeArtResolver` + `GifEngine`)**:
  - **Zero-PC Local Showcase Cards (`SD:/showcase/<console>/<game>.gif` & `SD:/showcase_tate/`)**: Automatically plays pre-exported Showcase `.gif` cards from MicroSD during `FrontendSync` (`once` or `cycle` modes after the marquee display window) whenever no live `dmd_media_showcase` HTTP stream is active, with Core 0 asynchronous SD probing on non-PSRAM `esp32dev` and in-place HUB75 DMA depth re-evaluation (`DisplayRuntime::consumePipelineReevalRequest`) between static 8-bit PNG marquees and animated GIFs.
  - **Trilingual `EN` / `FR` / `ES` Offline Export Guides**: Documented the `gamelist.xml` -> `dmd_media_showcase` offline SD export workflow across `README*`, `BEGINNER_GUIDE*`, and `ASSET_PIPELINE*`.

### Changed
- **Core 1 HUB75 & DMDZ Hot-Path `IRAM` Placement & 24-Bit Spread LUTs (`Hub75BulkEncoder` + `DmdzStreamDecoder` + `Hub75PresentationBackend`)**:
  - Placed Core 1 HUB75 BCM plane encoders and `DMDZ` decompression hot loops in `IRAM` (`AM_HOT_IRAM` / `AM_HOT_DRAM`) on PSRAM targets so Core 0 Flash XIP cache stalls never jitter Core 1 scanout, replaced generic `2..7`-bit per-bit plane loops with constant-time 24-bit nibble-pair spread LUTs (`spreadNibblePlanes24`), and enabled universal `_dirtyScanRows` tracking across all color depths with `shadowGen()` invalidation guards across buffer swaps, rotation, and brightness changes.

### Fixed
- **Eliminated Classic ESP32 (`esp32dev`) Clock-Loop Reboots & Freezes With M.U.G.E.N Fighter Overlays (`FighterEngine` + `FighterStreamUtils` + `Core0Lifecycle` + `OverlayManager`)**:
  - **Core 0 Task Watchdog (`IDLE0` / 5s TWDT) & `Lifecycle0` Stack Headroom**: Added a mandatory `vTaskDelay(1)` yield after `composeStreamFrameOnCore0()` in `FgtLoader` so `IDLE0` always runs during 20 ms walk steps over SPI SD, raised `Lifecycle0` stack from `3,072 B` to `4,608 B` (`SdFat::close` + logging headroom), bounded TLS/SD lock waits to cooperative `60 ms` slices (`SdLockGuard::reacquire`), and blocked duplicate instantiation if `getQuarantineCount() > 0`.
  - **Zero-Heap `index.txt` Streaming & Clipped Sprite Tile Buffers**: Replaced `rawBuf` + `std::vector` + retained `m_roster` on `!hasPsram` with two-pass `256 B` reservoir sampling (`FighterStreamUtils::selectFighterPairFromIndexStream`, `0 B` heap), replaced `String filepath` in `FgtAnimation` with `char filepath[64]`, filtered accidental `> 32px` (`fighters_64`) packs on non-PSRAM boards while preserving 100% of `fighters_32` and chibi packs, and sized double-buffered stream planes to `min(slot0Cap + slot1Cap, screenW * screenH)` (`~4.6 KB` chibi, `~12 KB` standard `32px`) with clean mid-fight abort if internal heap drops below a `16 KB` Wi-Fi/DMA reserve.
- **WebUI & OpenAPI Polish (`data/index.html` + `docs/openapi.yaml`)**: Removed duplicate button emojis, aligned toggle switch pill CSS, and fixed indentation in `docs/openapi.yaml`.

## [4.3.10] - 2026-12-03

### Fixed
- **Direct Marquee-to-Marquee Transitions Without Intermediate Cyan Text Flash on `esp32dev` (`FrontendSyncEngine` + `SyncBannerDeferralState`)**:
  - **Zero Pre-Marquee Text Flash on Normal Navigation**: On non-PSRAM `esp32dev` boards, `FrontendSyncEngine` previously rendered the cyan title banner immediately on Core 1 while Core 0 pre-opened the next `.png`/`.gif` marquee on SPI MicroSD (`30–180 ms`), producing a brief text flash before every marquee. Normal `1–2` step navigation now keeps the active marquee cleanly on screen until the next marquee is ready (revealing the cyan fallback title only when Core 0 confirms no marquee exists on SD, immediately on negative-cache hits, or after a `650 ms` SPI SD stall guard).
  - **Hybrid Live Title Streaming During Sustained Fast Wheel Scrolls**: When holding the joystick continuously (`>= 3` consecutive unsettled hops within `<= 250 ms`/hop spanning `>= 180 ms`), live cyan game titles automatically stream in real time so rapid wheel sweeps across large libraries (`mame`) remain responsive, snapping cleanly to the graphical marquee as soon as scrolling stops.

## [4.3.9] - 2026-12-02

### Fixed
- **Zero Retained `FighterEngine` Memory Between Fights, Across Rotation & During FrontendSync (`ESP32` & `ESP32-S3` — `ADR-0004`)**:
  - **Eliminated `Clock + Fighters -> GIFs` Rotation Lock-Up & FrontendSync PNG Starvation on `esp32dev`**: `OverlayManager` now destroys `FighterEngine` completely via `Core0LifecycleDispatcher` after each fight (`0 B` retained during the inter-fight cooldown), across every rotation slot switch, deactivation, and FrontendSync preemption (`0 B` retained heap/PSRAM when inactive on both `esp32dev` and `ESP32-S3`), and `RotationManager::switchToModule()` / `evictAllActiveEnginesForMemory()` synchronously wait for Core 0 reclamation *before* evaluating HUB75 DMA depth or allocating `AnimatedGIF` (`22.6 KB` contiguous).
  - **Strictly Rotation-Scoped Overlays, SMP-Safe Worker Handshake & Live Heap Admission Gate**: Removed `FighterEngine` activation from FrontendSync (`MQTT` / `MARQUEE`), moved `FighterEngine::loadRoster()` and post-fight `freeFighter()` off Core 1 onto Core 0 (`FgtLoader` / `Core0Lifecycle`), added a single-notify `signalLoaderStopOnce()` handshake, made `s_lastInstance` atomic, preserved `idle_fighter_interval` across ephemeral evictions in a rollover-safe `4 B` `.bss` timestamp, and gated `OverlayManager` instantiation on live free internal SRAM / PSRAM headroom.
  - **Decoder-First `GifEngine::activate()` & Safe `8-bit` PNG Heap Floor**: `GifEngine::activate()` now allocates `AnimatedGIF` (`22.6 KB`) before spawning `gif_preload` (`4 KB` stack on `!hasPsram`), and `GifEngine::refineDynamicRequirements()` reserves a `~30 KB` total SRAM floor so `128x32` stays at `8-bit` with zero DMA teardowns while constrained geometries step down cleanly instead of starving `LitePngDecoder` or LwIP TCP RX.
- **Restored `< 45 ms` Live Intermediate Marquee Logos During `100 ms/step` Wheel Navigation on `esp32dev` (`FrontendSyncEngine`)**:
  - Eliminated the redundant `35 ms` Tier-2 network settle delay on local-SD `!hasPsram` targets, tightened non-PSRAM Tier-1 burst coalescing to `15 ms`, reduced `SyncShowcaseWkr` wake polling to `2 ms` slices, and added stripped `title` stems to `binarySearchCatalogForGameJob()` (`O(log N)` exact lookup for Console titles).
- **M.U.G.E.N Extractor Palette Fidelity & Non-Body Helper Filtering (`tools/mugen_extractor/mugen_extractor.py`)**:
  - Decoded reversed Elecbyte `.act` palette tables (`255..0` index convention), chained `SFFv1` shared palettes across sprite groups so character colors never corrupt on secondary frames, and filtered detached helper/projectile sprites when computing character bounding boxes.

## [4.3.8] - 2026-12-01

### Fixed
- **Eliminated `console.csv` `std::map` OOM Reboot (`abort()` on Core 0) & Hardened `SyncShowcaseWkr` Stack on `esp32dev`**:
  - **Eliminated `loadMappingsFromSD()` Heap Exhaustion on System Navigation**: On non-PSRAM `esp32dev`, `FrontendSyncEngine` previously parsed `/pixelcade/console.csv` (`320` lines) into an internal-SRAM `std::map<String, std::vector<String>>` (`~58 KB` across `~1,000` heap nodes), triggering `operator new` -> `std::terminate()` (`abort()`) on the first system browsing event (`cps3` / `cps2` / `cps1`). `esp32dev` now resolves system variants exclusively from `.rodata` Flash (`BUILTIN_SYSTEM_MAPS`, `0 B` SRAM), while PSRAM builds defer custom mapping loads until after direct `/pixelcade/console/<sys>.*` checks and enforce a `128`-entry / `32 KB` free-heap guard.
  - **Hardened Core 0 Worker Stack (`8 KB` + Zero-Stack `WorkerArtScratch`)**: Moved `processWorkerArtJob` path/filename buffers to a `std::nothrow` heap scratch struct, removed duplicate seqlock temporary struct copies in `showcaseWorkerLoop`, reused `probe[384]` in `binarySearchExactCatalogLine`, and raised `SyncShowcaseWkr` stack on `esp32dev` from `6 KB` to `8 KB` (`> 5.5 KB` free stack margin).
- **Eliminated Core 1 FAT32 Directory Walks, Duplicate PNG Decodes & HUB75 `8-bit <-> 4-bit` DMA Teardowns on `esp32dev`**:
  - **Core 0 Pre-Opened `FsFile` Handoff (`< 5 ms` Core 1 Marquee Load)**: `SyncShowcaseWkr` now opens the matched `.png`/`.gif` `FsFile` once on Core 0 (`probeOrPreopenOnWorker`) and hands the open cluster handle to `GifEngine::playGif()`, completely removing `400–750 ms` `/pixelcade/mame` FAT32 directory walks from Core 1.
  - **Eliminated Duplicate `decodePng()` on `GifEngine::activate()`**: Added one-shot `m_pngFreshInSurfaceCanvas` tracking in `GifEngine::refreshSingleFileOnSurface()` so `playGif() -> activate()` decodes static PNGs once instead of walking FAT32 and decoding twice back-to-back.
  - **Zero HUB75 DMA Teardown on Static PNG Marquees (`IEngine::refineDynamicRequirements`)**: Refined `GifEngine` heap admission thresholds (`4,096 B` instead of `AnimatedGIF`'s `24.5 KB`) when displaying an already-decoded single static PNG, keeping HUB75 at `8`/`6` bits with `0` `releasePanel()` teardowns and `0` `OE` blanking flashes during wheel navigation, while reclaiming cold-path Flash via `-Os` on `PixelcadeArtResolver` and `ShowcaseDiscovery` (`ADR-0006`).

## [4.3.7] - 2026-12-01

### Fixed
- **Zero-Lag Console Sync & 100% Deterministic Marquee Resolution on `esp32dev` SPI MicroSD (`FrontendSyncEngine` + `PixelcadeArtResolver`)**:
  - **Eliminated Core 1 SPI SD Directory-Scan Stalls & MQTT `PUBACK` Timeouts**: Offloaded all FAT32 artwork probes onto Core 0 `SyncShowcaseWkr` on non-PSRAM `esp32dev` builds and restored an `80 ms` wheel-browsing settle window (matching the `140 ms` settle window on PSRAM `ESP32-S3`), keeping Core 1 at `60 FPS` and MQTT QoS-1 `PUBACK` latency `< 2 ms` even when scrolling rapidly across thousands of ROMs.
  - **Eliminated Intermittent "Text-Only Every Second Game" Worker Teardown Race**: Kept `SyncShowcaseWkr` resident for `15 s` of browsing inactivity on `esp32dev` (yielding immediately on OTA or `WebUiSync`) with a lock-free `seq_cst` CAS exit handoff (`m_workerExited` / `m_workerWakeLatch`), preventing rapid scroll wakeups from being orphaned during `0 ms` FreeRTOS task teardown/recreation.
  - **Added $O(\log_2 N)$ Zero-Heap Binary Search on Sorted `_catalog/*.txt` Manifests**: Added `PixelcadeArtResolver::binarySearchExactCatalogLine()` (~9–12 tiny window reads = `< 5 ms` on `180 KB` `mame.txt` with `11,308` entries, `0 B` heap), prioritized compact arcade sub-system folders before `mame` on Core 0, avoided redundant double FAT32 directory walks on `/pixelcade/mame`, widened marquee path buffers to `192 B` for long No-Intro titles, and added `--full-stress` to `simulate_recalbox_sync.py`.

## [4.3.6] - 2026-12-01

### Fixed
- **System Preferences, Hardware, MQTT & Showcase Saving Restored on `esp32dev` (`POST /api/system`)**: Fixed a `v4.3.5` regression on non-PSRAM `esp32dev` builds (`AM_CAP_PSRAM_FEATURES == 0`) where registering `AsyncCallbackJsonWebHandler` with `"/api/s"` caused `ESPAsyncWebServer` segment-boundary matching (`startsWith("/api/s/")`) to reject `POST /api/system` with `HTTP 404` ("Failed to save system preferences"); `POST /api/system` and legacy `POST /api/settings` now register exact route paths sharing a single `handleSystemSettingsPost` closure (`0 B` duplicated code).
- **1-Click Online "Download & Install" Auto-OTA Fixed on `esp32dev` & WebUI**:
  - **Eliminated Premature 8-Second WebUI Reconnect Race**: Sequenced `btnAutoInstall` (`data/index.html`) into two distinct phases — polling `/api/ota/check` every `2 s` until download and Flash verification complete (`in_progress == false` / `progress == 100` or reboot disconnect) *before* invoking `API.waitForReconnect()`, preventing `waitForReconnect`'s pre-offline grace timer from returning the still-downloading old firmware version after `8 s` (and avoiding concurrent `AsyncTCP` polling during TLS handshakes). Added automatic 1-click CORS browser-relay fallback via `/api/update` when an ESP32 sits on an isolated LAN without direct outbound HTTPS.
  - **Eliminated Cross-Origin Double-TLS Heap Fragmentation on `esp32dev` (`/api/ota/auto-update`)**: Replaced `HTTPUpdate` (`HTTPC_FORCE_FOLLOW_REDIRECTS`) with a per-hop scoped `HTTPClient` + `Update` streamer (`WebServerAPI.cpp`) that completely destroys `WiFiClientSecure` (`~42 KB` mbedTLS buffers) between `github.com` (`302`) and `release-assets.githubusercontent.com` (`200 OK`) so internal SRAM coalesces into a single contiguous block before the second TLS handshake, while pausing the embedded `PicoMQTT` broker (`~25 KB`), retiring `FighterEngine` onto Core 0 (`~12 KB`), validating `0xE9` image magic + exact `Content-Length`, reporting errors on `/api/ota/check`, and saving extra Flash by unlinking `libHTTPUpdate`.
- **Windows `pixelcade_sync.ps1` `MAX_PATH` (`260` chars) & `_catalog` Extraction Order Hardened**: Extracted `console.csv` and `_catalog/*.txt` manifests *before* system artwork folders, added automatic Windows `\\?\` extended-length path prefixing for long ROM artwork filenames (e.g. `141`-character GBA titles inside deep `Downloads`/`OneDrive` paths), and isolated per-file `ExtractToFile` errors so a single path error never aborts subsequent systems.

## [4.3.5] - 2026-11-30

> **Dedicated `esp32dev` (Classic ESP32 — 4 MB Flash, non-PSRAM) release** — ESP32-S3 builds (`esp32s3_waveshare`, `esp32s3_n16r8`) retain 100% of their capabilities untouched, verified by automated CI ELF `.symtab` symbol audits.
>
> ⚠️ **MicroSD M.U.G.E.N Fighter Pack Reminder**: To display Fighter Overlays, **do not forget to extract the matching `.fgt` pack directly to the root of your MicroSD card**:
> - **ESP32 Standard (`esp32dev`) & 32px / TATE panels (`64x32`, `128x32`, `32x128`, `64x128`)** → [`fighters_32_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_32_esp32.zip) (creates `/fighters_32/index.txt` + 84 fighters)
> - **ESP32-S3 (`64px+` HD panels: `128x64`, `256x64`, `64x256`)** → [`fighters_64_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_64_esp32.zip) (creates `/fighters_64/index.txt` + 84 fighters)

### Fixed
- **4 MB Dual-OTA Restored on `esp32dev` (`ADR-0006`)**: Replaced `huge_app.csv` with `partitions/esp32dev_ota_4MB.csv` (`ota_0 = ota_1 = 0x1F0000 = 2,031,616 B` at `0x10000` / `0x200000`, `otadata` at `0xE000`, 100% Web Installer offset-compatible), restoring WebUI manual OTA (`/api/update`) and GitHub 1-click Auto-OTA (`/api/ota/auto-update`) with full DRAM quiescence (`WebUiSync` + `NetworkBudget` lease) on 4 MB panels (`> 36 KB` Dual-OTA headroom). *Note: `esp32dev` boards previously flashed with `v4.3.4` (`huge_app.csv`) require a one-time USB flash via the Web Installer to write the Dual-OTA partition table at `0x8000`.*
- **M.U.G.E.N 32px Fighter Overlays Restored on `esp32dev` (`ADR-0004`)**: Removed the `hasPsram` gate in `OverlayManager::configure()` and implemented a Core 0 scanline-cropped double-buffered RGB565 `.fgt` streamer in `FighterEngine` (`fighters_32_esp32.zip` — all 84 fighters / 1,000 animations supported with `0` Core 1 SD I/O, `0` Core 1 mutex/malloc, and automatic `0 B` plane reclamation as soon as each ~4 s fight ends), plus added trilingual MicroSD M.U.G.E.N pack reminders in the WebUI and Web Installer.
- **Instant Console Sync Wheel Marquees on `esp32dev` SPI MicroSD**: Probed compact arcade sub-system folders (`capcom_play_system*`, `neogeo`, `cave`, `sega_naomi`, `sammy_atomiswave` — `~3 ms`) before scanning the 11,308-file `/pixelcade/mame` directory (`~800 ms` on SPI SD), checked `<system>.png` before `sys_*` on non-PSRAM SD layouts, added an `80 ms` max-coalesce cap during rapid `50–100 ms` wheel scrolling, and scheduled `MQTT`/`GIF` marquee sources at `60 Hz` (`16 ms`).
- **Operational Serial Telemetry Restored on `esp32dev`**: Fixed `Logger::currentLevel` initialization (`LOG_LEVEL_INFO` instead of `CORE_DEBUG_LEVEL=0` / `LOG_LEVEL_NONE`) under `AM_CAP_COMPACT_LOGGING`, enabling 100% of `LOGE` globally plus compile-time `constexpr`-filtered `LOGW`/`LOGI` for `System`, `WiFi`, `SD`, `RetroFrontend`, `GifEngine`, `OTA`, `Matrix`, `RenderStats`, and `AppRuntime` (`~28 KB` Flash saved).
- **Wi-Fi & Embedded MQTT Session Recovery Hardened**: Reduced the background `WiFi.reconnect()` health-check interval from `60 s` to `10 s`, re-enforced `BoardProfile::configureWifiTxPower()` (`17 dBm` cap on `esp32dev`) on every `ARDUINO_EVENT_WIFI_STA_GOT_IP` reassociation, and fixed `pixelcade_sync.sh` streaming ZIP extraction via `python3`/`ditto` so non-ASCII filenames never abort `unzip` on macOS APFS.

### Added
- **Kconfig-Style `BuildCapabilities.h` (`AM_CAP_*`) & Linker ELF `.symtab` CI Guardrail**: Centralized compile-time feature gating in `src/hal/BuildCapabilities.h` and added post-build `firmware.elf` `.symtab` verification in `scripts/validate_ota_partitions.py` proving `0` forbidden BT/`PNGdec`/audio/sensor symbols + active `LitePngDecoder`/`FrontendSyncEngine`/`FighterEngine` on `esp32dev`, and `100%` symbol presence on `esp32s3_waveshare` and `esp32s3_n16r8`.
- **Standalone Recalbox QoS 1 MQTT Wheel, Scoring & Achievement Simulator**: Added zero-dependency `tools/recalbox_daemon/simulate_recalbox_sync.py` (`PUBACK`-verified `100 ms` CPS3/CPS2/CPS1 wheel burst + In-Game Hall of Fame / RetroAchievements cards + Achievement & High-Score Record celebrations, deterministic `ClientId` session takeover, bundled in `ArcadeMatrix-tools.zip`).

## [4.3.4] - 2026-11-29

### Fixed
- **Lightweight Paged PNG Marquee Decoder for Classic `esp32dev`**: Added `core::drawing::LitePngDecoder` exclusively on `HARDWARE_PROFILE_ESP32_DEV` (`esp32dev` without PSRAM, leaving `PNGdec` untouched on ESP32-S3), replacing `PNGdec`'s contiguous `~45.6 KB` allocation + `1 KB` static `.bss` line buffer with an on-demand paged `<= 8 KB`-per-page streaming DEFLATE/PNG RGB565 scanline decoder (`~5.5–19.8 KB` total RAM for `128x32` palette/RGB/RGBA marquees, `0 B` idle `.bss`), enabling static `.png` console logos and game marquees from `/pixelcade/` on classic ESP32 alongside Wi-Fi and Console Sync (`PicoMQTT`).

### Added
- **MQTT Data Connecting Screen Title & Localized Waiting Suffix (`#78`)**: Displayed `screen_title` while `MqttDataEngine` connects to its broker with localized EN/FR/ES incoming waiting labels, and added ready-to-use `*_esp32.zip` MUGEN fighter pack links in the Web Installer & SD documentation.

## [4.3.3] - 2026-11-28

### Fixed
- **Local SD Marquee Lock Headroom & `pixelcade_sync` Recalbox System Alias Mapping**: Raised `SdLockGuard` timeouts across `FrontendSyncEngine` (`250 ms` on Core 1 event transitions with automatic Core 0 handoff when busy, `500 ms` across all Core 0 catalog/artwork probes, and zero negative-cache poisoning on transient SD lock contention) so slow FAT32/exFAT SD cards closing a previous marquee never skip `_catalog` resolution; mapped all 289 Recalbox/Batocera/RetroPie system IDs (`megadrive` -> `genesis` + `megadrive`, `fbneo` -> `mame`, `ps1` -> `psx`, `saturn` -> `sega_saturn`, `nds` -> `nintendo_ds`, etc.) and `console.csv` extraction in both `pixelcade_sync.sh` and `pixelcade_sync.ps1`.

## [4.3.2] - 2026-11-28

### Fixed
- **Console Sync Forced Rotation Eviction & `esp32dev` Marquee Memory Reclamation**: Replaced `ROTATION` pause-stacking with full forced rotation engine eviction (`RotationManager::evictAllActiveEnginesForMemory()`) whenever Console Sync or any priority source engages (including live WebUI quick-toggle without reboot), leaving zero paused rotation engines in RAM; released `AnimatedGIF` (`~22.6 KB`) and preload/shadow buffers on non-PSRAM boards before `PNGdec` marquee decoding and during `GifEngine::pause()`; added `/_catalog/` root SD fallback alongside `/pixelcade/_catalog/` and clarified `pixelcade_sync` SD copy instructions across EN/FR/ES.

## [4.3.1] - 2026-11-21

### Fixed
- **Mobile MQTT & Sidebar WebUI Polish**: Fixed `.mobile-menu-btn` header alignment across Display/Media/System pages, auto-centered active horizontal tabs on mobile (`🔄 MQTT & API` and single-row `🎮 FrontendSync` sub-tabs), kept the mobile page header visible when jumping via `⚙️`, eliminated sidebar `Sync Console` ellipsis truncation across EN/FR/ES, and styled secondary `.btn-sm` actions and `#lang-selector` in dark glass.

## [4.3.0] - 2026-11-21

### Added
- **Universal High-Score Decoder (`arcadematrix_companion_sync.py`)**: Embedded compressed `GreatStoneEx/hi2txt-xml` structural catalog covering ~3,020 MAME/FBNeo `.hi` ROMs natively with zero external binary, alongside MAME Lua `hiscore/` discovery, inter-core `±1..8 B` check-byte tolerance, and M68000 16-bit byte-swapped Neo-Geo/CPS NVRAM scanning.
- **Standalone `ArcadeMatrix-tools.zip` Release Bundle & E2E Suite**: Packaged all PC/Mac/Console companion tools with trilingual READMEs directly into GitHub Releases, backed by hermetic Bash, POSIX `sh`, and PowerShell 7 E2E tests.
- **Interactive WebInstaller Beginner's Guide (`#guide`)**: Added a dedicated trilingual Beginner's Guide tab and Companion Tools Appendix directly inside the Web Installer portal.
- **Hot Console Sync Quick-Toggle & `⚙️` Shortcut**: Added persistent Console Sync (`FrontendSync` MQTT) pill toggles and one-click `⚙️` settings navigation in both the WebUI sidebar footer and Dashboard `Matrix Power` card with zero-reboot live switching.

## [4.0.3] - 2026-10-14

### Added
- **Modular Configuration Domain Architecture**: Split persistent SD configuration into `/config/{hardware,system,network,playlist}.json` and per-instance `/config/instances/<id>.json` with atomic temporary file replacement and brownout recovery.
- **MqttDataEngine (`mqttdata`)**: Zero-allocation, wait-free seqlock + reader-refcounted MQTT data engine supporting values, tables, weather, and sparkline/bar graphs for Home Assistant integration.
- **Retro Clock Faces & Responsive Tate Layouts**: Added NES Koopa Troopa dual-mode walking/shell sprites, Pokedex, Castle, Megaman, Mario, Pac-Man, Versus, Slot Machine, Words, and Tetris clock layouts across `128x32`, `64x32`, `64x64`, and 32-wide Tate orientations.

### Changed
- **Two-Stage Engine Lifecycle & Anti-UAF Release Barrier**: Separated non-blocking Core 1 logical deactivation (`deactivate()`) from Core 0 asynchronous physical teardown (`shutdownForDestruction()`) via `EngineRetirementQueue` and `Core0LifecycleDispatcher`.
- **Canvas-Isolated HUB75 Presentation Pipeline**: Unified all rendering through `IDrawingSurface`, `CanvasBufferedSurface`, `DirectDmaSurface`, and template-specialized `Hub75BulkEncoder` with SPIRAM cache writeback on ESP32-S3.
- **Reference Capability & Compatibility Evaluator**: Introduced deterministic admission gating (`CompatibilityEvaluator`) against hardware reference profiles (`ESP32_STD` vs `WAVESHARE_S3`) and target pipelines.

### Fixed
- **Core 1 Hot-Path & Lifecycle Hardening**: Fixed premature `Core0LifecycleDispatcher::hasPending()` return during engine retirement, eliminated per-frame `String` dangling pointers (`ArcadeClock`, `PacmanClock`) and Core 1 `actionMutex` contention, and resolved cross-task TLS socket abort races.
- **REST API & WebUI Security/Reliability**: Fixed raw marquee buffer memory leak, blocked path traversal on `/marquees/`, synchronized all live config mutations through `config.mutate()`, and routed all WebUI network calls through `HttpRequestQueue`.

## [4.0.0] - 2026-09-15

### Added
- **v4 Presentation & Memory Architecture**: Added `IDrawingSurface`, `Hub75PresentationBackend`, `NetworkBudget` TLS admission controller, and `MemoryManager` domain health telemetry.
- **3-Level Icon Cache (`IconService`)**: Replaced heavy PNG decoding on classic ESP32 with lightweight `JPEGDEC` + SD `.rgb565` binary caching and RAM LRU cache.

## [3.4.0] - 2026-08-20

### Added
- **Autonomous Audio Subsystem (`AudioHub`)**: Added self-hibernating `WebRadioService`, `DLNAService`, `AirPlayAudioService`, `BluetoothAudioService`, and `MusicEngine`.
- **Gyroscope Auto-Rotation (`GyroHAL` & `DisplayOrientationManager`)**: Added live orientation detection (`QMI8658`, `MPU6050`, `LSM6DS3`, `LIS3DHTR`) and hardware transition FX.

## [3.2.4] - 2026-08-01

### Added
- **Dynamic Engine Registry & Schema-Driven WebUI**: Added `EngineRegistry`, `IEngineDescriptorHandler`, and compile-time catalog injection into `WebUI.h`.
- **SRSW Lock-Free Triple-Buffered Configuration**: Added `ConfigSnapshot` and `ConfigSnapshotGuard` for zero-mutex configuration reads on Core 1.

