# ADR-0006: Classic ESP32 (`esp32dev`) 4 MB Dual-OTA Partition & Flash Budget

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
2. **Exclude Classic Bluetooth (`Bluedroid`/`A2DP`/`BTDM`) and `PNGdec` on `HARDWARE_PROFILE_ESP32_DEV`**:
   - HUB75 + SPI MicroSD occupy all required GPIOs on `esp32dev` and lack PSRAM for audio streaming; `bluetoothClassic` and `audio.output` are `false` on `esp32dev`.
   - `PNGdec` is ignored on `[env:esp32dev]` (`LitePngDecoder` handles all static PNG marquees, icons, and album artwork in `< 20 KB` paged RAM).
   - Uninstantiated C++ bodies of hardware-incompatible engines (`music_player`, `audiovisualizer`, `decibelMeter`, `temp`) and audio receiver services (`DLNAService`, `AirPlayAudioService`, `WebRadioService`) are pruned at link time on `HARDWARE_PROFILE_ESP32_DEV` while keeping their `EngineDescriptor` schemas 100% intact for `/api/engines` and `CompatibilityEvaluator`.
3. **Compile `[env:esp32dev]` with `-Os` and `CORE_DEBUG_LEVEL=1`**, preserving explicit `#pragma GCC optimize("O2")` on the three 60 FPS / streaming hot loops (`Hub75BulkEncoder.cpp`, `DmdzStreamDecoder.cpp`, `LitePngDecoder.cpp`).
4. **Enforce OTA DRAM quiescence on non-PSRAM boards**:
   - Manual OTA uploads (`/api/update`, `/api/ota`) and background pull OTA (`/api/ota/auto-update`) engage `WebUiSync` + `NetworkBudget::markBulkTransferActive` on non-PSRAM targets so Core 1 evicts active rotation engines, downshifts DMA depth, and suspends `FrontendSync` / background TLS probes during the `~1.8 MB` transfer.

## Consequences
- `firmware-esp32dev.bin` stays strictly below `1,998,848` bytes (`ota_0 - 32 KB` safety margin, verified in CI on every push/PR).
- Full cable-free WebUI OTA and GitHub one-click OTA updates work reliably on 4 MB `esp32dev` panels without dropping any supported engine or feature.
