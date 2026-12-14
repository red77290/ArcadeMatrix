# ADR-0007: Dual-Mode `VSG1` Real-Time Vector Arcade Sign Engine & Live DMD Preemption Studio

## Table of Contents

- [Status](#status)
- [Context](#context)
- [Decision](#decision)
- [Consequences](#consequences)

---

## Status
Accepted

## Context
Vintage illuminated arcade showroom and publisher signs (Sega, Nintendo, Mikado Game Center, Taito, Cave, Capcom, SNK Neo-Geo, Namco, Konami, PlayStation, Xbox) rely on physical optical phenomena—dichroic motorized fiber-optic color wheels, argon/neon gas tubes with ballast starter strikes, monolithic 3D extruded acrylic blocks, and rotating 4-face Akihabara rooftop cubes—that cannot be reproduced faithfully across arbitrary HUB75 resolutions (`64×32` up to `256×64` YOKO and TATE) using static bitmaps or pre-rendered GIFs without blur, aliasing, or multi-megabyte storage overhead.

At the same time, ArcadeMatrix enforces two non-negotiable constraints:
1. **Core 1 Real-Time Determinism (`V1.6-FinalLocked`)**: `0` dynamic heap allocations, `0` mutexes, and `0` blocking I/O inside `update() -> evaluate() -> render() -> present()`.
2. **Classic `esp32dev` 4 MB Dual-OTA Budget (ADR-0006)**: `firmware-esp32dev.bin <= 1,998,848` bytes (`ota_0 = ota_1 = 0x1F0000`) with zero PSRAM (`~320 KB` internal DRAM shared by HUB75 DMA, Wi-Fi, AsyncWebServer, and mbedTLS).

Users also require **two complementary operating modes**:
- **Multi-Instance Rotation (`engine_id = "sign"`)**: Scheduling multiple independent sign presets or category carousels (`random`, `cat_arcade_jp`, `cat_publishers`, `cat_consoles`, or specific `.vsg` slugs) alongside clocks, dashboards, and showcases, each with its own 3D projection and optical physics configuration.
- **Dedicated Live Max-Priority Preemption (`DisplaySourceId::SIGN_PREEMPT = 95`)**: Using the physical HUB75 LED matrix directly as a live 60 FPS neon/fiber sign and interactive tuning screen from a dedicated `🪧 Signs` WebUI studio (`UNTIL_CANCELLED`, `preemptive = true`), identical in preemption semantics to `FrontendSync` (`Priority 100`) while sitting cleanly above normal rotation (`Priority 10`) and celebrations (`Priority 55`).

## Decision
1. **Define the `VSG1` Compact Binary Vector Bytecode (`Q12.4` Fixed-Point + IEEE 802.3 CRC-32)**:
   - Vector signs authored in the MIT-licensed **[ArcadeMatrix Sign Studio](https://github.com/red77290/arcadematrix_sign_studio)** (`https://red77290.github.io/arcadematrix_sign_studio/`) compile normalized SVG paths (`0..1000` canvas) into deterministic `VSG1` binary packages (`<= 16 KB`, typically `0.8–2.5 KB` per sign):
     - `32-byte` header: magic `"VSG1"`, format version `1`, `flags`, `canvas_w`, `canvas_h`, `fill_poly_count`, `neon_stroke_count`, `fiber_dot_count`, `default_mode_3d`, `default_wheel`, RGB565 box/accent colors, and IEEE 802.3 `CRC-32` over payload bytes.
     - Pre-triangulated 2D polygon soup (`Q12.4` signed coordinates + RGB565 color + layer tag), neon tube polylines (`Q12.4` vertices + core/halo RGB565 + stroke width), and optical fiber emitters (`Q12.4` coordinates + phase offset + radius).
   - No XML/SVG parser ever runs on the microcontroller or Raspberry Pi.

2. **Real-Time Zero-Allocation Scanline & 3D Extrusion Pipeline (`VsgSignRenderer`)**:
   - All per-frame scratch buffers (`rgb565` canvas, 16-bit depth/halo field, scanline edge tables) live inside a pre-allocated `VsgFrameWorkspace` sized once during `activate()` (outside Core 1 hot-path) and drawn exclusively via `IDrawingSurface::blit565()`.
   - **Monolithic 3D Solid Extrusion (`spin360`, `gimbal`) & Aspect-Aware `cube4` (`3D Akihabara Cube`)**: Extrudes vector faces along $Z \in [-D/2, +D/2]$ as a single solid block (front face, back face, and depth-shaded side walls without multi-slice layer gaps) and scales `cube4` width dynamically on wide `4:1` (`128×32`, `256×64`) panels while keeping vertical safety margins intact.
   - **5 Independent Optical Physics Layers**: Solid body (`sign_layer_body`), cabinet frame (`sign_layer_box`), 2-pass Chamfer distance-transform gas neon glow + 37 Hz ballast micro-flicker + starter ignition flash (`sign_layer_neon`), motorized dichroic color wheel fiber optics (`sign_layer_fiber`), CPS metallic specular sweep (`sign_layer_sweep`), and 4-neighbor SMD LED bloom (`sign_led_bloom`).

3. **Dual-Mode Integration (`SignEngine` + `DisplaySourceId::SIGN_PREEMPT = 95`)**:
   - `SignEngine` registers `"sign"` in `EngineRegistrar` (`15` schema fields, `options_endpoint = "/api/signs"`) for unlimited multi-instance rotation slots, and `"sign_preempt"` as an internal persistent preemption engine driven lock-free via atomic live parameters (`POST /api/signs/preempt`, `POST /api/signs/live`, `GET /api/signs/status`).
   - Releasing preemption (`active: false`) cancels `DisplaySourceId::SIGN_PREEMPT` in `DisplayArbiter`, immediately resuming the interrupted rotation slot.

4. **Tiered `.rodata` Flash Footprint & DMD-Blanked GitHub Catalog Sync on `esp32dev`**:
   - **ESP32-S3 (`8–16 MB` Flash + PSRAM)**: Embeds all `42` curated `VSG1` signs (`65.8 KB` `.rodata`) out-of-the-box, plus `/signs/*.vsg` SD card overrides and background HTTPS sync.
   - **Classic `esp32dev` (`4 MB` Dual-OTA, zero PSRAM)**: Embeds `6` iconic bootstrap `VSG1` signs (`6.7 KB` `.rodata`: Sega, Nintendo, Mikado, Taito, PlayStation, Capcom) to preserve the strict `1,998,848`-byte Dual-OTA ceiling, and streams the full `42+` catalog directly to SD `/signs/*.vsg` via `POST /api/signs/sync`. During sync on non-PSRAM `esp32dev`, `SignApiRoutes` engages `WebUiSync` + DMD blanking to dedicate internal heap to a single Keep-Alive TLS session (`ScopedTlsHandshakeLock`) while reporting live file-by-file progress to the browser (`GET /api/signs/sync-status`).

## Consequences
- **100% Feature Parity Across Sign Studio, ESP32, ESP32-S3, and Raspberry Pi**: Every resolution (`64×32` to `256×64`+), 3D mode, optical layer toggle, and physics slider behaves identically across Web, C++17, and Rust.
- **Zero Hot-Path Heap Jitter**: Core 1 renders 60 FPS vector geometry and optical halos in fixed pre-allocated memory without touching `IDrawingSurface` hardware internals.
- **Dual-OTA Safe on `esp32dev`**: Adding the complete engine, renderer, REST API, and WebUI studio adds `< 28 KB` to `esp32dev` Flash while unlocking unlimited `.vsg` signs on MicroSD.
