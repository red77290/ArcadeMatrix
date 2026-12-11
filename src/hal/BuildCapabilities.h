#pragma once
/**
 * @file BuildCapabilities.h
 * @brief Canonical compile-time capability contract (Kconfig-style) for ArcadeMatrix firmware builds.
 *
 * Architectural contract (ADR-0002 & ADR-0006):
 * - Engine, service, and core modules MUST gate optional compile-time subsystems through semantic
 *   `AM_CAP_*` capability macros rather than hardcoding board SKU names (`HARDWARE_PROFILE_*`) or
 *   scattering `|| defined(UNIT_TEST)` across implementation files.
 * - PlatformIO environments (`platformio.ini`) may override any `AM_CAP_*` flag via `-D AM_CAP_*=0/1`;
 *   otherwise deterministic defaults are derived once here from the active hardware tier.
 * - Under `UNIT_TEST` (host native & Unity target suites), testable engine/service subsystems remain
 *   enabled unless a test explicitly defines `AM_FORCE_CONSTRAINED_CAPS=1`.
 */

#if defined(UNIT_TEST) && !defined(AM_FORCE_CONSTRAINED_CAPS)
#define AM_INTERNAL_TEST_FULL_CAPS 1
#else
#define AM_INTERNAL_TEST_FULL_CAPS 0
#endif

#if defined(HARDWARE_PROFILE_ESP32_DEV) && !AM_INTERNAL_TEST_FULL_CAPS
#define AM_INTERNAL_CONSTRAINED_4MB_TIER 1
#else
#define AM_INTERNAL_CONSTRAINED_4MB_TIER 0
#endif

// Under `pio test -e esp32dev`, PlatformIO inherits `[env:esp32dev]`'s `-D AM_CAP_*=0` flags alongside `-D UNIT_TEST`.
// Re-enable testable engine/service subsystems so `test_engines` / `test_core` link against full engine implementations.
#if AM_INTERNAL_TEST_FULL_CAPS
#undef AM_CAP_AUDIO_SUBSYSTEM
#define AM_CAP_AUDIO_SUBSYSTEM 1
#undef AM_CAP_ENV_SENSORS
#define AM_CAP_ENV_SENSORS 1
#undef AM_CAP_PSRAM_FEATURES
#define AM_CAP_PSRAM_FEATURES 1
#undef AM_CAP_COMPACT_LOGGING
#define AM_CAP_COMPACT_LOGGING 0
#endif

/**
 * Classic Bluetooth A2DP/Bluedroid/BTDM stack (~700 KB Flash, incompatible with 4 MB Dual-OTA).
 */
#ifndef AM_CAP_BT_CLASSIC
#define AM_CAP_BT_CLASSIC 0
#endif

/**
 * Full I2S audio capture/playback & network audio receiver pipeline:
 * I2S mic/DAC (`AudioOutputHAL`), `AudioHub`, `AudioAnalysisService`, `AudioSessionManager`,
 * `DLNAService`, `AirPlayAudioService`, `WebRadioService`, `MusicEngine`, `VisualizerEngine`, `DecibelEngine`.
 */
#ifndef AM_CAP_AUDIO_SUBSYSTEM
#if AM_INTERNAL_CONSTRAINED_4MB_TIER
#define AM_CAP_AUDIO_SUBSYSTEM 0
#else
#define AM_CAP_AUDIO_SUBSYSTEM 1
#endif
#endif

/**
 * Optional I2C environmental & motion sensors:
 * `SHTC3` temperature/humidity (`TempEngine`), `QMI8658`/`MPU6050` (`GyroHAL`), hardware I2C RTC (`RTCUtils`).
 */
#ifndef AM_CAP_ENV_SENSORS
#if AM_INTERNAL_CONSTRAINED_4MB_TIER
#define AM_CAP_ENV_SENSORS 0
#else
#define AM_CAP_ENV_SENSORS 1
#endif
#endif

/**
 * External PSRAM-backed visual & network caching features:
 * Full-animation PSRAM caching for `/fighters_64` in `FighterEngine` (while `esp32dev` streams
 * scanline-cropped `/fighters_32` overlays on Core 0), 64px/256x64 multi-hundred-KB sprite clocks
 * (`MetalSlugClock`, `PokedexClock`, `WorldMapClock`, `WordsClock`, Megadrive `Sonic` sprites),
 * PSRAM Pixelcade catalog cache, and live GitHub HTTPS marquee downloads.
 */
#ifndef AM_CAP_PSRAM_FEATURES
#if AM_INTERNAL_CONSTRAINED_4MB_TIER
#define AM_CAP_PSRAM_FEATURES 0
#else
#define AM_CAP_PSRAM_FEATURES 1
#endif
#endif

/**
 * `PNGdec` 34 KB stateful decoder (`1` on PSRAM targets) vs paged `< 20 KB` `LitePngDecoder` (`0` on non-PSRAM).
 */
#ifndef AM_CAP_PNGDEC
#if defined(HARDWARE_PROFILE_ESP32_DEV) || defined(AM_FORCE_CONSTRAINED_CAPS)
#define AM_CAP_PNGDEC 0
#else
#define AM_CAP_PNGDEC 1
#endif
#endif

/**
 * `JPEGDEC` decoder (`1` on PSRAM targets) vs unified `LitePngDecoder` + plain-HTTP PNG proxy (`0` on 4 MB Dual-OTA).
 */
#ifndef AM_CAP_JPEGDEC
#if defined(HARDWARE_PROFILE_ESP32_DEV) || defined(AM_FORCE_CONSTRAINED_CAPS)
#define AM_CAP_JPEGDEC 0
#else
#define AM_CAP_JPEGDEC 1
#endif
#endif

/**
 * Compact operational Serial logging on 4 MB Dual-OTA builds:
 * Keeps 100% of `LOGE` errors globally plus `LOGW`/`LOGI` for core operational tags
 * (`System`, `WiFi`, `SD`, `RetroFrontend`, `GifEngine`, `OTA`, `Matrix`, `RenderStats`, `AppRuntime`),
 * while compile-time stripping verbose widget/parser `LOGW`/`LOGI`/`LOGD` strings (`~28 KB` Flash saved).
 */
#ifndef AM_CAP_COMPACT_LOGGING
#if defined(HARDWARE_PROFILE_ESP32_DEV) && !defined(MEM_TRACE) && !defined(UNIT_TEST)
#define AM_CAP_COMPACT_LOGGING 1
#else
#define AM_CAP_COMPACT_LOGGING 0
#endif
#endif

/**
 * Place latency-critical Core 1 60 FPS bitplane encoding, surface blitting, and stream decoding
 * inner loops in internal IRAM (and tiny constant lookup tables in internal DRAM) on ESP32/ESP32-S3
 * firmware builds to eliminate SPI-Flash cache-miss stalls under concurrent Core 0 Wi-Fi/SD/HTTP load.
 */
#ifndef AM_CAP_HOT_IRAM
#if (defined(ESP_PLATFORM) || defined(ARDUINO_ARCH_ESP32) || defined(ESP32)) && !defined(UNIT_TEST)
#define AM_CAP_HOT_IRAM 1
#else
#define AM_CAP_HOT_IRAM 0
#endif
#endif

#if AM_CAP_HOT_IRAM
#include <esp_attr.h>
#define AM_HOT_IRAM IRAM_ATTR
#define AM_HOT_DRAM DRAM_ATTR
#else
#define AM_HOT_IRAM
#define AM_HOT_DRAM
#endif

/**
 * Declarative `EngineDescriptor::factory` helper: binds `new EngineType()` when `cap_flag` is enabled,
 * or `nullptr` when pruned at compile time while preserving 100% of `EngineDescriptor` metadata/schemas
 * for `/api/engines`, WebUI, and `CompatibilityEvaluator`.
 */
#define AM_ENGINE_FACTORY_DETAIL_0(EngineType) nullptr
#define AM_ENGINE_FACTORY_DETAIL_1(EngineType) ([]() { return std::unique_ptr<IEngine>(new EngineType()); })
#define AM_ENGINE_FACTORY_CONCAT(a, b) a##b
#define AM_ENGINE_FACTORY_EVAL(cap_val, EngineType) AM_ENGINE_FACTORY_CONCAT(AM_ENGINE_FACTORY_DETAIL_, cap_val)(EngineType)
#define AM_ENGINE_FACTORY_IF(cap_flag, EngineType) AM_ENGINE_FACTORY_EVAL(cap_flag, EngineType)
