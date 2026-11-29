# Changelog

All notable changes to the **ArcadeMatrix (ESP32)** firmware, WebUI, and tooling are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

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

