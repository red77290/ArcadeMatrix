# ADR-0004: Display Arbiter & Transverse Overlay Architecture

## Table of Contents

- [Status](#status)
- [Context](#context)
- [Decision](#decision)
- [Consequences](#consequences)

---

## Status
Accepted

## Context
In early firmware iterations, the M.U.G.E.N `FighterEngine` was treated as a selectable rotation engine slot or tied to hardcoded engine exceptions (`allowsOverlay`). This caused conceptual and runtime issues:
1. `Fighter` is not a standalone selectable display source, but a transverse decorative overlay.
2. Hardcoding capabilities like `allowsOverlay` artificially prevented valid user combinations such as `GIF + Fighter`.
3. Frequent instance allocations/deallocations on rotation switches could cause heap fragmentation on ESP32.

## Decision
1. **Separation of Concerns:**
   - `DisplayArbiter`: Selects the primary display source (e.g. `MQTT` > `VISUALIZER` > `MARQUEE` > `GIF` > `ROTATION`).
   - `EngineRegistry`: Contains only primary selectable display sources (`clock`, `date`, `weather`, `gifs`, `crypto`, `stock`, `audiovisualizer`, `decibelMeter`, `temp`, `message`, `google_cast`, `spotify`, `system_info`, `music_player`, `dashboard`, `gnews`, `marquee`, `mqttdata`).
   - `OverlayManager`: Manages transverse overlays (`FighterEngine`).
2. **User-Driven Per-Rotation Configuration & Engine Gating:**
   - Overlays are enabled per rotation slot via `"overlays": { "fighter": true }` (migrated from legacy `"fighter_overlay"`), combined with the global master switch: `isActive = global_enabled && rotation_entry.overlays.fighter`.
   - Full-frame media engines (`GifEngine`, `allowsOverlay() == false`) and non-rotation priority sessions (`FrontendSync` `MQTT` / `MARQUEE` / `GIF` / `INGAME_SHOWCASE`, `VISUALIZER`, `WEBUI_SYNC`) suppress overlays completely.
3. **Additive Invariant:**
   - Overlays compose additively over existing framebuffers and must never call `matrix.clear()`.
4. **Zero Retained Memory When Inactive or Between Fights (ESP32 & ESP32-S3):**
   - `OverlayManager` instantiates `FighterEngine` strictly on demand after the active rotation engine is admitted, cooldown has elapsed, and heap headroom is verified, and destroys the entire `FighterEngine` instance via `Core0LifecycleDispatcher` after each fight (holding `0 B` during inter-fight cooldown), across every rotation slot switch, deactivation, or FrontendSync preemption — reclaiming 100% of worker stacks, rosters, and sprite buffers before the incoming engine evaluates pipeline depth or allocates decoders.

## Consequences
- Clean, extensible layering architecture where overlays are independent of primary engine types.
- Zero visual flicker through additive compositing.
- Zero residual overlay SRAM or PSRAM footprint during `GifEngine` playlists and `FrontendSync` marquee sessions.
