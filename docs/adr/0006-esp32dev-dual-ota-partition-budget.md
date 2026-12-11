# ADR-0006: Classic ESP32 (`esp32dev`) 4 MB Dual-OTA Partition & Flash Budget

## Table of Contents

- [Status](#status)
- [Context](#context)
- [Decision](#decision)
- [Consequences](#consequences)

---

## Status
Accepted

## Context
Standard `esp32dev` boards carry 4 MB (`0x400000` = `4,194,304` bytes) of external SPI Flash and zero PSRAM.
Hardware `esp_partition_mmap` alignment requires every `app` slot (`ota_0`, `ota_1`) to start on a `64 KB` (`0x10000`) boundary. After `bootloader` (`0x1000`), partition table (`0x8000`), `nvs` (`0x9000`, `20 KB`), and `otadata` (`0xE000`, `8 KB`), `63 × 64 KB` (`0x3F0000`) remain up to `0x400000`. Consequently, the mathematical maximum Dual-OTA slot size on a 4 MB ESP32 is **`31 × 64 KB = 0x1F0000 = 2,031,616` bytes** per slot (`app0` at `0x10000`, `app1` at `0x200000`, plus `64 KB` `coredump` at `0x3F0000`).

Switching `[env:esp32dev]` to `huge_app.csv` (`3 MB` `app0`, no `ota_1`) accommodated Classic Bluetooth (`Bluedroid` + `A2DP` + `BTDM`, ~700 KB) and `-O2` inlining (`~2.92 MB` binary), but broke WebUI manual OTA (`/api/update`) and GitHub auto-OTA (`/api/ota/auto-update`) because `esp_ota_get_next_update_partition(NULL)` returned `NULL`.

## Decision
1. **Mandate Dual-OTA across all production environments**:
   - `[env:esp32dev]` uses `partitions/esp32dev_ota_4MB.csv` (`ota_0` = `0x1F0000` at `0x10000`, `ota_1` = `0x1F0000` at `0x200000`, `otadata` at `0xE000`), preserving 100% Web Installer offset compatibility (`4096`, `32768`, `57344`, `65536`).
   - Single-slot partition tables (`huge_app.csv`, `no_ota.csv`) are permanently prohibited by CI (`scripts/validate_ota_partitions.py`).
2. **Centralize compile-time feature gating via Kconfig-style `src/hal/BuildCapabilities.h` (`AM_CAP_*`)**:
   - Modules gate optional hardware/memory subsystems through semantic capability macros (`AM_CAP_BT_CLASSIC`, `AM_CAP_AUDIO_SUBSYSTEM`, `AM_CAP_ENV_SENSORS`, `AM_CAP_PSRAM_FEATURES`, `AM_CAP_PNGDEC`, `AM_CAP_JPEGDEC`, `AM_CAP_COMPACT_LOGGING`) and `AM_ENGINE_FACTORY_IF(cap_flag, EngineType)` rather than scattering board SKU `#ifdef`s or `|| defined(UNIT_TEST)` across engines and services.
   - Classic Bluetooth (`Bluedroid`/`A2DP`/`BTDM`), `PNGdec`, and `JPEGDEC` are excluded on `esp32dev` (`LitePngDecoder` handles all static PNG marquees, `images.weserv.nl` PNG-proxied icons, and pre-resized Spotify/Cast album artwork in `< 20 KB` paged RAM without an extra TLS handshake; `FighterEngine` streams scanline-cropped `32px` `.fgt` sprites on Core 0).
   - Uninstantiated C++ bodies of hardware-incompatible subsystems (`MusicEngine`, `VisualizerEngine`, `DecibelEngine`, `TempEngine`, `DLNAService`, `AirPlayAudioService`, `WebRadioService`, `GyroHAL`, `AudioOutputHAL`, and PSRAM/HTTPS Pixelcade catalog downloaders) are pruned at compile/link time on `esp32dev` while keeping 100% of `EngineDescriptor` schemas intact for `/api/engines` and `CompatibilityEvaluator`.
3. **Compile `[env:esp32dev]` with `-Os`, `-D CORE_DEBUG_LEVEL=0` (ESP-IDF SDK logs), and `AM_CAP_COMPACT_LOGGING=1`**:
   - Preserves explicit `#pragma GCC optimize("O2")` on the three 60 FPS / streaming hot loops (`Hub75BulkEncoder.cpp`, `DmdzStreamDecoder.cpp`, `LitePngDecoder.cpp`).
   - Initializes `Logger::currentLevel = LOG_LEVEL_INFO` on `AM_CAP_COMPACT_LOGGING` builds (`Logger.cpp`), keeping 100% of `LOGE` globally plus `constexpr`-filtered `LOGW`/`LOGI` for operational tags (`System`, `WiFi`, `SD`, `RetroFrontend`, `GifEngine`, `OTA`, `Matrix`, `RenderStats`, `AppRuntime`) while compile-time dead-stripping verbose widget/parser strings (`~28 KB` saved).
4. **Enforce OTA DRAM quiescence & per-hop TLS coalescing on non-PSRAM boards**:
   - Manual OTA uploads (`/api/update`, `/api/ota`) and background pull OTA (`/api/ota/auto-update`) engage `NetworkBudget::setOtaUpdateActive`, `WebUiSync`, and `NetworkBudget::markBulkTransferActive` on non-PSRAM targets so Core 1 evicts active rotation engines, retires `FighterEngine` onto Core 0, pauses the embedded `PicoMQTT` broker, downshifts DMA depth, and suspends background TLS probes; `/api/ota/auto-update` resolves cross-origin HTTPS redirects (`github.com` -> `release-assets.githubusercontent.com`) in isolated per-hop scopes so mbedTLS record buffers coalesce completely before streaming the image.

## Consequences
- `firmware-esp32dev.bin` stays strictly below `1,998,848` bytes (`ota_0 - 32 KB` safety margin).
- `scripts/validate_ota_partitions.py --check-binary` inspects `firmware.elf` `.symtab` on every CI build to mathematically verify zero forbidden symbols on `esp32dev` AND 100% full-feature symbol presence on `esp32s3_waveshare` and `esp32s3_n16r8`.
- Full cable-free WebUI OTA and GitHub one-click OTA updates work reliably on 4 MB `esp32dev` panels with live operational Serial telemetry and zero regression on ESP32-S3 targets.
