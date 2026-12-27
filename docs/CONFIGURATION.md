🇬🇧 English | 🇫🇷 [Français](CONFIGURATION_FR.md) | 🇪🇸 [Español](CONFIGURATION_ES.md)

# Detailed Configuration (`/config/` Modular Domains) — ESP32

The configuration system relies on modular domain files inside `/config/` on SD storage (`network.json`, `hardware.json`, `system.json`, `playlist.json`, and `instances/*.json`). It handles the matrix DMA driver, network, MQTT integration, system behaviour, display orientation, API security, and the decoupled logic of each engine ("instances").

> `/config/` is the **single source of truth**. On boot each domain file is validated and self-healed by `ConfigSanitizer`, so missing keys are automatically re-created with safe defaults (and any legacy v3 `/config.json` is automatically migrated into `/config/`).

---

## Table of Contents

- [1. Global Structure (`/config/`)](#1-global-structure-config)
- [2. `/config/hardware.json` (Hardware Driver)](#2-confighardwarejson-hardware-driver)
- [3. The `"wifi"` Block](#3-the-wifi-block)
- [4. The `"system"` Block (Environment & Standby)](#4-the-system-block-environment--standby)
- [5. The `"mqtt"` Block (Recalbox / Batocera / RetroPie Marquees & In-Game Showcase)](#5-the-mqtt-block-recalbox--batocera--retropie-marquees--in-game-showcase)
- [5.1 The `"data_mqtt"` Block (MQTT Data broker)](#51-the-data_mqtt-block-mqtt-data-broker)
- [6. API Security (`api_auth_enabled` / `api_token`)](#6-api-security-api_auth_enabled--api_token)
- [7. Engines: `"instances"` & `"rotation"`](#7-engines-instances--rotation)
- [8. Self-Healing Validation](#8-self-healing-validation)
- [9. Engine Configurations](#9-engine-configurations)
- [10. Modular Storage Architecture & Working-Set Cache](#10-modular-storage-architecture--working-set-cache)

---

## 1. Global Structure (`/config/`)

```text
/config/
  ├─ hardware.json       <- Matrix dimensions, color depth, driver chip & transitions
  ├─ network.json        <- "wifi", "mqtt", "data_mqtt", and "showcase" blocks
  ├─ system.json         <- Timezone, language, night mode & API authentication
  ├─ playlist.json       <- Idle rotation order, durations & overlays
  └─ instances/
       ├─ clock_main.json
       ├─ gifs_main.json
       └─ <instance_id>.json
```

---

## 2. `/config/hardware.json` (Hardware Driver)

This block configures the DMA parameters for the `ESP32-HUB75-MatrixPanel-I2S-DMA` driver. Changing critical hardware values triggers an automatic driver reload.

| Key | Type | Description |
| :--- | :--- | :--- |
| `width` | `int` | Width of a single panel (e.g., `64` or `256`). |
| `height` | `int` | Height of a single panel (e.g., `32` or `64`). |
| `chain_length` | `int` | Number of panels chained horizontally. |
| `driver_chip` | `String` | Controller chip (`SHIFTREG`, `FM6126A`, `ICN2038S`, `MBI5124`, `SM16208`). |
| `rgb_sequence` | `String` | Color order (`RGB`, `RBG`, `BGR`, ...). Fix swapped colors here. |
| `color_depth` | `int` | Color depth (`0` = Auto, `1`–`8` bits across all platforms including ESP32 Classic). Default `0` (Auto). In Auto mode or when dynamic pipeline is active, adapts mathematically to panel geometry and incoming engine requirements. In the WebUI, this setting is disabled (grayed out) when Dynamic Presentation Pipeline is enabled. |
| `dynamic_color_depth` | `bool` | Enable dynamic runtime color depth switching ($8 \leftrightarrow 7 \leftrightarrow 6 \leftrightarrow 5 \leftrightarrow 4 \leftrightarrow 3 \leftrightarrow 2$) under complete OE hardware blanking during engine transitions (`true` default on ESP32, Recommended for ESP32). Evaluates incoming engine memory requirements dynamically: graphical engines (`clock`, `fighter`, `gif`, `visualizer`, `message`, `marquee`) run at full configured quality (8 bits), while network TLS engines (`crypto`, `stock`, `weather`, `gnews`) automatically downshift to 4 bits during TLS handshakes and large JSON fetches to release 16–24 KB of contiguous DMA RAM into the memory sandbox. Crucially, when quotes and charts are already cached within their TTL (`needsTlsFetch() == false`), the engine skips the 4-bit downshift and activates immediately in **8 bits with 0 ms instant transitions**. In the WebUI, checking this setting grays out the manual color depth selector. See [MEMORY_MODEL.md](MEMORY_MODEL.md). |
| `limit_refresh_rate_hz` | `int` | Cap the refresh rate (`0` = uncapped). |
| `row_address_mode` | `int` | Row addressing mode (`0`: Direct Binary / 74HC138 default, `1`: Shift Register 595 / SM5368, `5`: SM5266P shift register + DE; legacy `2`–`4` fall back to `0`). |
| `clk_phase` | `bool` | Invert CLK clock phase (`false` default; set `true` if panel requires inverted clock latching). |
| `signal_damping` | `bool` | Software HUB75 drive-strength damping (`false` default = 40 mA; set `true` to limit `CLK` to 10 mA / `CAP_1` and `LAT` to 20 mA / `CAP_2` to eliminate electrical ringing/double-clocking on passive adapter boards without series resistors such as DMDos V3, Mortaca, or BenFactory). |
| `latch_blanking` | `int` | Latch blanking cycles (`0`–`8`) for ghosting/phantom line reduction. |
| `render_pipeline` | `String` | Drawing and presentation pipeline (`auto`, `canvas_single`, `canvas_double`, `direct_double`, `direct_single`). Default `auto`. Automatically resolves optimal buffer layout, intermediate canvas placement, and DMA synchronization. |
| `rotation_offset` | `int` | Mounting orientation offset (`0`=0°, `1`=90°, `2`=180°, `3`=270°). |
| `auto_rotate` | `bool` | Enable automatic display orientation via onboard Gyroscope/IMU (`true` default). |
| `rotation_transition` | `String` | Visual transition effect (`vortex`, `glitch`, `slide`, `zoom`, `matrix`, `random`, `none`). |
| `rotation_transition_duration_ms` | `int` | Transition effect duration in milliseconds (default `400`). |
| `slot_transition` | `String` | Effect played when the rotation moves to the next slot (`wipe`, `curtain`, `shutter`, `dissolve`, `checker`, `matrix`, `vortex`, `glitch`, `slide`, `zoom`, `random`, `none`). Default `none`. |
| `slot_transition_duration_ms` | `int` | Slot transition duration in milliseconds (`100`-`3000`, default `500`). |

### 2.1 Rendering & Buffering Pipeline Options (`render_pipeline: auto`)

ArcadeMatrix v4 introduces the Hardware-Agnostic Drawing SPI (`IDrawingSurface`), decoupling engine pixel rasterization from physical DMA controllers. You can configure the pipeline directly in `config/hardware.json` or interactively from the **System Settings → Hardware** tab in the Web UI:

- **`auto`** *(Recommended)*: Automatically resolves the optimal pipeline based on your hardware profile and memory tier:
  - **ESP32-S3 / PSRAM Boards**: Allocates an intermediate 16-bit RGB565 canvas in external PSRAM with Double DMA buffering (`canvas_double`) for maximal throughput and tear-free 60 FPS animation.
  - **Classic ESP32 (No PSRAM)**: Resolves to `canvas_single` with **Early SRAM1 Canvas Pre-allocation**. The 8 KB off-screen canvas is pre-allocated during early boot (Step 2, before Wi-Fi and WebServer consume SRAM1 `0x3ffb...`). By placing the canvas in CPU-only internal RAM, exactly **8,192 bytes of contiguous DMA-capable memory in SRAM2 (`0x3ffe...`) are permanently preserved**. This provides sufficient contiguous headroom for the HUB75 DMA buffer and TLS handshakes, preventing memory starvation while eliminating screen tearing via `Hub75BulkEncoder` synchronized burst transfers.
- **`canvas_single`**: 16-bit RGB565 canvas buffer + single DMA back-buffer. Halves DMA RAM requirements while using `Hub75BulkEncoder` sequential burst packing to prevent scanline tearing.
- **`canvas_double`**: 16-bit RGB565 canvas buffer + double DMA buffers. Best for multi-panel displays (e.g. 128×64, 256×64) with PSRAM.
- **`direct_double`**: Legacy direct rendering into HUB75 DMA double-buffers without an intermediate canvas.
- **`direct_single`**: Legacy direct rendering into a single DMA buffer (minimal memory footprint; may cause visible scanline tearing during redraws).

> [!NOTE]
> **Why Auto Depth & Auto Buffer Enable 100% Engine Compatibility:**
> Classic ESP32 chips have only ~320 KB of RAM, split between CPU-only SRAM1 (~72 KB) and DMA-capable SRAM2 (~128 KB). Heavy features like `AnimatedGIF` (24 KB contiguous decoder buffer), TLS network calls (~33 KB buffer for HTTPS certificates and handshakes), and 128×32 8-bit matrices (32 KB DMA buffer) would normally be mathematically impossible to run together without crashing.
> 
> The combination of **Auto Buffer** (shifting the 8 KB canvas to SRAM1) and **Auto Depth** (dynamic $8 \leftrightarrow 4$ bit adaptation with cache awareness) creates a flexible DMA sandbox. When an engine needs to fetch market or weather data over HTTPS, the DMA buffer shrinks or frees up, providing over **46 KB of contiguous headroom**. As soon as the data is fetched and cached, the display snaps back to **8 bits full quality (0 ms instant transitions)**!

### 2.2 Web UI Hardware Tab Integration

The Web UI (System Settings → Hardware) directly controls these parameters:
1. **Rendering & Buffering Pipeline Dropdown (`hw-render-pipeline`)**: Select between `auto`, `canvas_single`, `canvas_double`, `direct_double`, or `direct_single`.
2. **Saving**: Clicking **Save Hardware Settings** (`btn-save-hw`) posts the parameters to `POST /api/system`, then cleanly restarts the display panel with the new pipeline.

> Live daytime brightness is **not** stored in this block; it is controlled at runtime from the Web UI (Dashboard slider → `POST /api/system { "brightness_limit": 0-100 }`). Night brightness lives in the `system` block (§4).

---

## 3. The `"wifi"` Block

| Key | Type | Description |
| :--- | :--- | :--- |
| `ssid` | `String` | The name of your Wi-Fi network (2.4 GHz). |
| `password` | `String` | The WPA2 key. |
| `hostname` | `String` | Device hostname advertised via mDNS / DHCP (`arcadematrix` by default). |

If `ssid` is empty or credentials fail to connect, ArcadeMatrix automatically starts an onboard SoftAP named `ArcadeMatrix` (password: `12345678`). Join it from a phone or laptop and open `http://192.168.4.1` to provision Wi-Fi.

You can also push new Wi-Fi credentials at runtime via `POST /api/wifi { "ssid": "...", "password": "..." }`, which saves them to persistent storage and reconnects.

---

## 4. The `"system"` Block (Environment & Standby)

| Key | Type | Description |
| :--- | :--- | :--- |
| `timezone` | `String` | POSIX string (e.g., `CET-1CEST,M3.5.0,M10.5.0/3`). |
| `format_24h` | `bool` | Time format. `true` = 23:00, `false` = 11:00 PM. |
| `lang` | `String` | System language (e.g., `en`, `fr`, `es`). |
| `temp_unit` | `String` | Temperature unit preference (`C` for Celsius, `F` for Fahrenheit). |
| `temp_offset` | `float` | Offset calibration applied to onboard/environmental sensor (in selected temperature unit). |
| `night_mode_enabled` | `bool` | Enables automatic turn-off / brightness reduction at night. |
| `turn_off_at` | `String` | Standby start time (e.g., `"23:00"`). |
| `wake_up_at` | `String` | Wake-up time (e.g., `"07:00"`). |
| `night_brightness` | `int` | Standby brightness (`0` = matrix completely off). |
| `day_brightness` | `int` | Live daytime brightness (`0`–`100`). Set from the dashboard slider and persisted across restarts. |
| `idle_fighter_enabled` | `bool` | Master switch for the decorative Fighter overlay composited on top of idle rotation screens (per-screen opt-in via each rotation entry). |
| `idle_fighter_interval` | `int` | Seconds between two fight animations (minimum `1`). |

---

## 5. The `"mqtt"` Block (Recalbox / Batocera / RetroPie Marquees & In-Game Showcase)

| Key | Type | Default | Description |
| :--- | :--- | :--- | :--- |
| `enabled` | `bool` | `false` | Enable the MQTT listener (`FrontendSync`) for Pixelcade-style marquees and console events. |
| `broker` | `String` | `"127.0.0.1"` | Fallback/local MQTT broker IP or host (`127.0.0.1` uses the built-in ESP32 MQTT broker when standalone). |
| `port` | `int` | `1883` | Broker port. |
| `user` | `String` | `""` | Broker username (optional). |
| `pass` | `String` | `""` | Broker password (optional). |
| `device_name` | `String` | `"ArcadeMatrix"` | Identifier published by this device. |
| `allow_overlay` | `bool` | `false` | Allow decorative overlays (e.g. Fighter Engine) on top of MQTT/marquee screens. |
| `use_showcase_broker` | `bool` | `true` | When `showcase.enabled` is `true` and Showcase is reachable, automatically share Showcase's MQTT broker and shut down the built-in ESP32 broker to free internal RAM (falls back to the local broker automatically if Showcase goes offline). |
| `ingame_showcase_enabled` | `bool` | `true` | When a game is launched (`playing`) and Showcase is active, display the classic marquee immediately (`0 ms`), enqueue the game's Info Card + Panoramas + Gameplay Video on the isolated `{dmd_id}_sync` slot (forwarding ROM `query` + automatic console `title` `fallback_query`, `120 s` max preparation timeout), smoothly switch once Frame 0 is buffered, and automatically abort server conversion processes via `DELETE /api/v1/clients/{sync_id}/queue` upon game exit (`0` HTTP requests while browsing menus). Offline MicroSD probing automatically prefers lossless `.dmdz` over `.gif` in `/showcase[_tate]/<system>/`. |
| `ingame_save_to_sd` | `bool` | `false` | Automatically persist 100%-completed In-Game Showcase streams onto the MicroSD card as `/showcase[_tate]/<system>/<rom>.dmdz` (`DMDZ` v2 16-bit True-RGB565 lossless with embedded `DMDM` metadata trailer, atomic commit, removing any superseded `.gif` sibling) so subsequent launches play locally with `0` network calls. |
| `ingame_override_existing` | `bool` | `false` | Smart Metadata Override: when an offline `/showcase[_tate]/<system>/<rom>.dmdz` (or `.gif`) already exists on the MicroSD card and Showcase is reachable, extracts its embedded `16-hex` rendering signature (`sig`) and sends `if_none_match_sig` to Showcase. If all effective settings (Card layout/theme/chapters, max video duration, FPS, language, panel resolution, and Studio profile) match, Showcase returns `"not_modified"` in `< 1 ms` (`0` transcoding) and the DMD plays the local MicroSD file; otherwise Showcase regenerates and atomically replaces the file on MicroSD (falls back seamlessly to the existing MicroSD file if Showcase is offline). |
| `ingame_cycle_mode` | `String` | `"once"` | Playback behavior while the game stays running: `"once"` (play Showcase once then keep marquee), `"alternating"` (alternate Showcase and marquee pause), or `"loop"` (repeat Showcase continuously). |
| `ingame_marquee_interval_sec` | `int` | `45` | Seconds to keep the static marquee on screen between Showcase cycles when `ingame_cycle_mode` is `"alternating"` (`5`–`600`). |
| `card_style_source` | `String` | `"showcase_profile"` | `"showcase_profile"` inherits the DMD's visual profile configured in Showcase Studio; `"custom"` applies the custom Card & Video fields below directly from the DMD. |
| `include_card_intro` | `bool` | `true` | (`custom` mode) Include the animated Info Card intro before panoramas and gameplay video. |
| `card_layout` | `String` | `"classic_split"` | (`custom` mode) Card layout: `"classic_split"`, `"badge_header"`, `"full_art"`, or `"minimal"`. |
| `card_theme` | `String` | `"tinted"` | (`custom` mode) Card visual theme: `"tinted"`, `"neon_border"`, or `"poster_wash"`. |
| `show_poster` | `bool` | `true` | (`custom` mode) Display the mini boxart/poster on the Info Card. |
| `show_synopsis` | `bool` | `true` | (`custom` mode) Scroll the localized game synopsis on the Info Card. |
| `text_scroll_speed` | `String` | `"4"` | (`custom` mode) Synopsis scroll speed (`"1"` Slow to `"10"` Turbo, or `"slow"` / `"normal"` / `"fast"`). |
| `jacket_panorama` | `bool` | `true` | (`custom` mode) Vertical top-to-bottom boxart panorama after the Info Card. |
| `marquee_panorama` | `bool` | `false` | (`custom` mode) Vertical arcade marquee banner panorama. |
| `snapshot_panorama_count` | `int` | `0` | (`custom` mode) Number of in-game screenshot panoramas (`0`–`5`). |
| `show_video` | `bool` | `true` | (`custom` mode) Stream the gameplay video clip after the card/panoramas. |
| `video_max_duration_s` | `int` | `12` | (`custom` mode) Maximum gameplay video duration in seconds (`2`–`120`). |
| `video_fps` | `int` | `15` | (`custom` mode) Target video stream frame rate (`8`–`60`). |
| `video_mode` | `String` | `"auto_action"` | (`custom` mode) Video framing mode: `"auto_action"`, `"panorama"`, or `"center_crop"`. |
| `color_boost` | `String` | `"auto"` | (`custom` mode) HUB75 LED color profile: `"auto"`, `"pixel_art"`, `"anime"`, or `"cinema"`. |
| *(auto-subscription)* | `system/playing/#` | — | Subscribes automatically to all supported retro gaming systems: `system/playing/recalbox`, `system/playing/batocera`, `system/playing/retropie`. |

### Dynamic Broker Discovery, Sync Slot Isolation & Deterministic Process Abort
- **Zero Script Re-installation (`GET /api/mqtt/broker-target`)**: Console scripts installed via `tools/recalbox_daemon/` store only your DMD's IP (`DMD_HOST`) and query `GET /api/mqtt/broker-target` dynamically (falling back to `<DMD_HOST>:1883` if needed). Turning Showcase ON or OFF never requires reinstalling scripts on Recalbox, Batocera, or RetroPie.
- **Isolated `{dmd_id}_sync` Slot, Automatic `title` Fallback & Server Process Abort (`DELETE /api/v1/clients/{sync_id}/queue`)**: On game launch (`status: "playing"`), `FrontendSync` submits both the ROM basename (`game` → `query`) and the human-readable console game title when distinct (`title` → `fallback_query`) with `mode: "play_now"` and `mark_seen: false` to a dedicated ephemeral slot `esp32_<MAC6>_games_<WxH>_sync` (`120 s` preparation timeout), keeping autonomous `retro_games` rotation slots completely undisturbed. Pure menu scrolling (`browsing`) emits **`0` HTTP requests** to Showcase; exiting a game (`browsing`/`stopped`), launching another game, hitting the `120 s` deadline, or finishing a `once` cycle automatically sends `DELETE /api/v1/clients/{sync_id}/queue` (`SO_LINGER {1, 0}`) from Core 0 to cancel queued jobs and immediately terminate all active server conversion worker process trees (`dmd_show_converter`, `ffmpeg`, `yt-dlp`).
- **1-Click Showcase Cache Eviction (`POST /api/showcase/cache/evict`)**: In **System → MQTT & API → 🎮 FrontendSync** (and **🎬 DMD Media Showcase**), the **🗑️ Evict Showcase Cache** button clears Showcase's persistent On-Demand conversion cache immediately whenever you change card styles or want fresh conversions.

> [!NOTE]
> For Batocera, version **v33 or newer** is required for dynamic marquee browsing (`game-selected` and `system-selected` hooks). Batocera v32 and earlier only trigger game launch/stop events. Recalbox is supported on all versions.

---

## 5.1 The `"data_mqtt"` Block (MQTT Data broker)

The broker the `mqttdata` engine connects to **while it is on screen**. Only credentials: nothing connects or runs in the background, and it is separate from the `"mqtt"` arcade link above (which can take over the display).

| Key | Type | Default | Description |
| :--- | :--- | :--- | :--- |
| `broker` | `String` | `""` | Broker IP/host. |
| `port` | `int` | `1883` | Broker port. |
| `user` | `String` | `""` | Broker username (optional). |
| `pass` | `String` | `""` | Broker password (optional). |

Web UI: *System → MQTT & API → MQTT Data*. Flat keys on `/api/settings`: `data_mqtt_broker`, `data_mqtt_port`, `data_mqtt_user`, `data_mqtt_pass`; nested `data_mqtt` object on `/api/system`. The client id is `<wifi hostname>-data`. See [MQTT_DATA_CONTRACT.md](MQTT_DATA_CONTRACT.md) for the protocol and [HOME_ASSISTANT.md](HOME_ASSISTANT.md) for Home Assistant.

---

## 6. API Security (`api_auth_enabled` / `api_token`)

These settings control whether write/mutating endpoints (reboots, brightness adjustments, configuration saves, engine modifications, OTA updates, and GIF uploads) require a valid secret authentication token.

| Key | Type | Default | Description |
| :--- | :--- | :--- | :--- |
| `api_auth_enabled` | `bool` | `false` | When `false`, all endpoints are accessible without authentication. When `true`, mutating endpoints require a matching token. |
| `api_token` | `String` | `""` | The secret authentication token. Write-only: never exposed by `GET` requests (which return `api_token_configured: true`). |

> [!NOTE]
> Public read endpoints (`/api/status`, `/api/metrics`, `/api/health`, `/api/i18n/current`) remain unblocked regardless of authentication state so local dashboards and monitoring tools continue to operate smoothly.

### 6.1 How to Enable or Disable Authentication

#### Option A: Via the Web Interface (Recommended)
1. Open the Web UI in your browser (`http://arcadematrix.local` or your device's IP address).
2. Navigate to the **System** tab (`sys-tab-hardware`) and locate the **API Authentication** card.
3. Set **Require Auth for API** to **Enabled**.
4. Enter your desired secret token into the **API Token** field (see below for suggestions).
5. Click **Save API Auth**. The token is saved immediately to `/config/system.json` on the SD card, and automatically cached in your browser's `localStorage`.
6. To **disable** authentication at any time, simply switch the selector to **Disabled** and click **Save API Auth**.

#### Option B: Via `/config/system.json` on the SD card
Edit `/config/system.json` directly:
```json
{
  "api_auth_enabled": true,
  "api_token": "my_super_secret_token_123"
}
```

### 6.2 How to Create a Secure Token
You can use any alphanumeric string as your token. For maximum security, generate a random 32-character hex token in your terminal:
```bash
# On Linux / macOS:
openssl rand -hex 16
# Example output: a3f89e2b109c4d5e7812bc34567890ef
```
Alternatively, choose any strong passphrase you can remember.

### 6.3 How to Connect to the Web UI as a New User

When API security is enabled (`api_auth_enabled: true`), a new user or a fresh browser connects seamlessly and intuitively:

1. **Free Initial Web UI Loading**:
   The web page (`GET /`, `GET /index.html`) and public read-only telemetry endpoints (clock display, hardware status, version, metrics) are always accessible without authentication. The page loads normally on any new device.

2. **Three Ways to Authenticate a New Browser**:

   * **Option 1: Automatic on First Action (Interactive Dialog)**
     As soon as the new user triggers a mutating action (adjusting brightness, switching clocks, modifying colors, saving settings), the ESP32 returns `401 Unauthorized`.
     The Web UI intercepts this 401 response and immediately presents an input prompt:
     > `API Token required or invalid. Enter your API Token:`
     The user pastes the secret token. The Web UI persists it in browser storage (`localStorage.getItem('api_token')`). All subsequent actions are automatically authorized without prompting again.

   * **Option 2: Proactive Entry in System Settings**
     Without waiting for an action to fail, the user can navigate to:
     **System** ➔ **Settings** tab ➔ **API Authentication** card.
     Enter the token into the **API Token** field and click **Save API Auth**. The token is saved in the browser and verified against the device.

   * **Option 3: Direct Link / Bookmark (*Magic Link*)**
     An administrator can share or bookmark a direct link containing the token:
     `http://arcadematrix.local/?token=my_super_secret_token_123`
     Upon loading, the Web UI automatically extracts the `token` parameter and saves it to `localStorage`. The user is immediately authenticated with zero popup dialogs.

* **Write-Only Security**: The ESP32 never transmits the secret token back over `GET /api/system` (it returns `"api_token_configured": true`), completely protecting the secret from local network inspection.
* **Updating or Clearing the Token**: Entering a new valid token in the prompt or Settings tab overrides the old value. Clearing the token and saving turns off authentication.

### 6.4 Calling the REST API from External Scripts & Home Assistant
When `api_auth_enabled` is `true`, external callers can authenticate using either standard headers or a URL query parameter:

1. **Recommended: `X-API-Token` Header**
   ```bash
   curl -X POST http://arcadematrix.local/api/system/brightness \
     -H "Content-Type: application/json" \
     -H "X-API-Token: my_super_secret_token_123" \
     -d '{"brightness": 80}'
   ```

2. **Standard Bearer Header (`Authorization`)**
   ```bash
   curl -X POST http://arcadematrix.local/api/system/restart \
     -H "Authorization: Bearer my_super_secret_token_123"
   ```

3. **Query Parameter (Quick Testing / Automation Shortcuts)**
   ```bash
   curl -X POST "http://arcadematrix.local/api/system/restart?token=my_super_secret_token_123"
   ```

### 6.5 Anti-Lockout Protection
To prevent users from being permanently locked out of their devices:
* If `api_auth_enabled` is set to `true` but `api_token` is empty (`""`), the firmware treats authentication as inactive and allows access.
* Timing attacks against token verification are prevented using constant-time comparison (`TimingSafe::compare`).

---


## 7. Engines: `"instances"` & `"rotation"`

The decoupled architecture lets you create multiple independent, differently-configured copies of the same Engine.

### `"instances"`
An array holding the configuration of each logical block.

```json
{
  "instance_id": "crypto_main",
  "engine_id": "crypto",
  "config": {
    "symbols": "BTC,ETH,SOL"
  }
}
```
* `instance_id`: Unique name of this block.
* `engine_id`: The internal identifier of the C++ `IDisplayEngine` (must be a registered engine — see §9).
* `config`: A flat map of `String` values specific to the engine, validated against its `ConfigSchema`.

Editing an instance through the Web UI (`POST /api/instances`) is applied **live, without a restart**: the runtime calls the engine's `on_config_changed()` on the next frame (Lazy-Once hot-reload). Adding or removing an instance resets the rotation cleanly.

### `"rotation"`
Defines the display order, per-slot duration, and transverse overlay toggles.

```json
{
  "instance_id": "crypto_main",
  "duration_sec": 30,
  "overlays": {
    "fighter": true
  }
}
```
* `instance_id`: Target engine instance.
* `duration_sec`: Dwell duration in seconds (or playback budget for self-paced engines like GIF).
* `overlays.fighter`: (`bool`) Granular toggle for the M.U.G.E.N Fighter decorative overlay on this specific screen.

Only instances listed here are ever initialized, saving memory for unused features. The rotation is editable from the Web UI **Rotation** panel (`GET`/`POST /api/rotation`).

> **Human-Readable Persistence**: When saved to disk (`/config/*.json`), each domain file is always written formatted and indented (`serializeJsonPretty`) so it can be cleanly inspected and edited by hand without breaking.

---

### Clock instance options

Beyond `clock_theme`, `clock_font`, `clock_size` and the colours, a clock instance takes:

| Key | Type | Description |
| :--- | :--- | :--- |
| `clock_glow` | `enum` | Outline around the digits: `0` off, `1` neon (the chosen colour at full strength with a near-white centre, as the Matrix face draws it), `2` a colour of its own. Default `0`. |
| `clock_glow_color` | `color` | Outline colour when `clock_glow` is `2` (default `#00FF41`). |

Themes `30`-`34` and `37` are faces adapted from the Clockwise clockfaces. Those named `(256x64)`
are laid out for a wide panel and show a notice on smaller ones.
---

## 8. Self-Healing Validation

On every boot **and** on every write via `POST /api/instances`, the `ConfigSanitizer` reconciles each instance against its engine `ConfigSchema`:

* **Missing key** → the schema `default_value` is injected.
* **Integer / Float** → parsed and, if out of `min`/`max`, clamped or reset to default (per the field's `validation_policy`).
* **Boolean** → normalized (`true/1/yes/on` → `true`, `false/0/no/off` → `false`); an unparseable value falls back to the default.
* **Options** → the value must be one of the declared options (comma-separated list for multi-select); otherwise it falls back to the default.
* **Obsolete keys** → keys no longer present in the schema (e.g. after an OTA that renamed a field) are pruned.

The result is saved atomically, so an OTA that adds a new field self-populates it without any user intervention.

---

## 9. Engine Configurations

Each engine advertises its own fields through its `ConfigSchema` (discoverable at `GET /api/engines`, which is what powers the dynamic Web UI). The most common engines:

### Engine: `clock`
| Field | Type | Default | Description |
| :--- | :--- | :--- | :--- |
| `theme` | `int` | `0` | Animated clock theme index: `0` = Digital Standard, `1` = Flip Clock, `2` = Cyberpunk, `3` = Word Clock, `4` = Binary Clock, `5` = Pac-Man, `6` = Tetris, `7` = Slot Machine, `8` = Versus (M.U.G.E.N), `9` = Pong, `10` = Matrix Rain (Katakana). |
| `format` | `String` | `%H:%M:%S` | strftime time format. |
| `font` | `String` | `Default` | Built-in bitmap font (`Default`) or font from `/fonts/`. |
| `size` | `int` | `2` | Font scaling factor. |
| `color_1` | `String` | `#FFFFFF` | Primary hex color (gradient start on Custom theme). |
| `color_2` | `String` | `#FFFFFF` | Secondary hex color (gradient end on Custom theme). |
| `offset_x` | `int` | `0` | Horizontal pixel offset. |
| `offset_y` | `int` | `0` | Vertical pixel offset. |

### Engine: `date`
| Field | Type | Default | Description |
| :--- | :--- | :--- | :--- |
| `theme` | `int` | `0` | Date theme index. |
| `format` | `String` | `%d/%m` | strftime date format. |
| `font` | `String` | `Default` | Built-in bitmap font (`Default`) or font from `/fonts/`. |
| `size` | `int` | `2` | Font scaling factor. |
| `color_1` | `String` | `#FFFFFF` | Primary hex color. |
| `color_2` | `String` | `#FFFFFF` | Secondary hex color. |
| `offset_x` | `int` | `0` | Horizontal pixel offset. |
| `offset_y` | `int` | `0` | Vertical pixel offset. |

### Engine: `crypto`
| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `symbols` | `String` | `BTC,ETH` | Comma-separated | Crypto symbols to monitor (CoinGecko / Binance). |
| `show_chart` | `bool` | `true` | `true`, `false` | Display historical price sparkline chart. |
| `chart_timeframe` | `Options` | `daily` | `hourly`, `daily`, `weekly`, `monthly` | Timeframe for historical price series. |
| `duration_sec` | `int` | `5` | `2` to `60` | Seconds to dwell on each page (`page_seconds` alias). Because `crypto` is self-paced in rotation (`selfPaced() == true`), it overrides the slot timer and displays all configured symbols for one complete cycle before rotation advances. |
| `cache_ttl_min` | `int` | `1` | `1` to `60` | Minutes to cache quote price. |

### Engine: `stock`
| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `symbols` | `String` | `AAPL,NVDA,TSLA` | Comma-separated | Stock ticker symbols to monitor (Yahoo Finance). |
| `show_chart` | `bool` | `true` | `true`, `false` | Display historical price sparkline chart. |
| `chart_timeframe` | `Options` | `daily` | `hourly`, `daily`, `weekly`, `monthly` | Timeframe for historical price series. |
| `duration_sec` | `int` | `5` | `2` to `60` | Seconds to dwell on each page (`page_seconds` alias). Because `stock` is self-paced in rotation (`selfPaced() == true`), it overrides the slot timer and displays all configured symbols for one complete cycle before rotation advances. |
| `cache_ttl_min` | `int` | `1` | `1` to `60` | Minutes to cache quote price. |

### Engine: `weather`
| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `api_key` | `String` | `""` | Free API key | Your OpenWeatherMap API Key (free tier at [openweathermap.org](https://home.openweathermap.org/users/sign_up)). |
| `city` | `String` | `""` | Text | City location (see formatting guide below). |
| `units` | `Options` | `metric` | `metric`, `imperial` | Temperature unit: `metric` for Celsius (°C) or `imperial` for Fahrenheit (°F). Temperatures show the degree sign ("90°F"); in °F the high is shown above the low (US convention). |
| `lang` | `Options` | `en` | `en`, `fr`, `es` | Language code for day labels (TODAY / AUJ. / HOY). |
| `offset_x` | `int` | `0` | `-64` to `64` | Horizontal pixel shift. |
| `offset_y` | `int` | `0` | `-32` to `32` | Vertical pixel shift. |

#### How to Format the `city` Field on OpenWeatherMap
OpenWeatherMap uses the ISO 3166 country code (and 2-letter state code for the US) to disambiguate locations:
* **International Locations:** Use `City,CountryCode` (e.g. `Paris,FR`, `London,GB`, `Tokyo,JP`, `Montreal,CA`).
* **United States Locations:** Use `City,StateCode,CountryCode` (e.g. `Tucson,AZ,US`, `Miami,FL,US`, `Dallas,TX,US`). Specifying only the city or omitting the country may return an incorrect city with the same name.
* **Where to Look:** Go to [openweathermap.org](https://openweathermap.org), search for your city. The top search result header and URL show the exact `City,State,Country` string recognized by the API.

### Engine: `system_info` (System Monitor)
| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `theme` | `int` | `0` | `0` to `2` | Visual theme: `0` = Color Gauge Bars, `1` = Compact 4-Block Grid, `2` = Retro Terminal. |
| `show_cpu` | `bool` | `true` | `true`, `false` | Display real-time CPU usage percentage (CPU %). |
| `show_ram` | `bool` | `true` | `true`, `false` | Display real-time RAM usage percentage (RAM %). |
| `show_temp` | `bool` | `true` | `true`, `false` | Display hardware SoC temperature (dynamic green/amber/red color scale). |
| `show_uptime` | `bool` | `true` | `true`, `false` | Display system Uptime in hours/days. |
| `temp_unit` | `Options` | `C` | `C`, `F` | Temperature unit: Celsius (`C`) or Fahrenheit (`F`). |
| `offset_x` | `int` | `0` | `-64` to `64` | Horizontal pixel offset. |
| `offset_y` | `int` | `0` | `-32` to `32` | Vertical pixel offset. |

### Engine: `gnews` (GNews Live Feed & Breaking News Ticker)

The `gnews` engine provides a real-time live news ticker and breaking news bulletin powered by the [GNews.io](https://gnews.io) API. It features multi-account API pooling, automated failover, persistent SD/disk caching, and smart quota budgeting to maximize free-tier usage.

| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `api_key` | `String` | `""` | Comma-separated keys | GNews.io API keys (supports multiple keys: `key1,key2,key3` for multi-account pool with automatic failover). |
| `category` | `Options` | `technology` | `general`, `world`, `nation`, `business`, `technology`, `entertainment`, `sports`, `science`, `health` | Primary news category or comma-separated list for round-robin rotation. |
| `keywords` | `String` | `""` | Text / Query | Custom search query or filter tags (e.g. `ai OR arcade`). |
| `lang` | `Options` | `auto` | `auto`, `en`, `fr`, `es`, `de`, `it`, `pt`, `nl`, `ru`, `zh`, `ja` | Article language (`auto` syncs with system language). |
| `country` | `Options` | `auto` | `auto`, `us`, `fr`, `gb`, `es`, `de`, `ca`, `it`, `jp`, `au`, `br`, `in` | Country edition (`auto` uses local region). |
| `max_articles` | `int` | `5` | `3` to `15` | Maximum number of articles cached and rotated in randomized non-repeating order across rotation slots. |
| `articles_per_rotation` | `int` | `2` | `1` to `15` | Self-paced rotation count: number of random articles to scroll completely (`PauseStart` -> `Scrolling` -> `PauseEnd`) before rotation advances to the next screen. |
| `requests_per_day` | `int` | `10` | `1` to `100` | Total API requests allocated per 24 hours (Free tier limit: 100/day per API key). |
| `force_refresh` | `bool` | `false` | `true`, `false` | Action trigger: immediately purges obsolete language cache and queries the API without resetting daily quota counters. |
| `cache_ttl_min` | `int` | `30` | `5` to `120` | Minimum minutes between API queries when request budgeting is relaxed. |
| `display_mode` | `Options` | `smooth_scroll` | `smooth_scroll`, `vertical_crawl`, `static_paged`, `serpentine` | Animation style: smooth horizontal ticker, vertical crawl, multi-line static paged, or alternating serpentine flow. |
| `scroll_speed` | `int` | `3` | `1` to `10` | Ticker scrolling speed (1: Slow crawl to 10: Turbo speed). |
| `scroll_pause_start_ms` | `int` | `1200` | `0` to `4000` | Initial pause dwell time (ms) at article start before scrolling. |
| `scroll_pause_end_ms` | `int` | `1000` | `0` to `4000` | Pause dwell time (ms) at end of article before transitioning. |
| `article_duration_sec` | `int` | `12` | `5` to `60` | Fallback display duration per article in seconds. |
| `theme` | `Options` | `category_dynamic` | `category_dynamic`, `breaking_crimson`, `cyberpunk`, `monochrome_paper` | Color palette scheme. |
| `show_title` | `bool` | `false` | `true`, `false` | Include the article headline title in the scrolled text. |
| `show_description` | `bool` | `false` | `true`, `false` | Include the article summary/lead in the scrolled text. |
| `show_content` | `bool` | `true` | `true`, `false` | Include the article body content in the scrolled text (with automatic fallback to description/title if empty). |
| `show_category_badge` | `bool` | `true` | `true`, `false` | Display color-coded category pill (`[TECH]`, `[WORLD]`, etc.). |
| `show_source` | `bool` | `true` | `true`, `false` | Display news source name badge (`BBC News`, `Reuters`, etc.). |
| `show_time_ago` | `bool` | `true` | `true`, `false` | Display relative time badge (`5m ago`, `2h ago`). |
| `show_beacon` | `bool` | `true` | `true`, `false` | Display pulsing live broadcast beacon dot. |
| `show_progress_dots` | `bool` | `true` | `true`, `false` | Display article index dots (`● ○ ○ ○ ○`). |

#### GNews Architecture & Quota Optimization
1. **Multi-API Key Pooling & Automatic Failover:**
   - You can enter multiple GNews API keys separated by commas (`api_key: "key1,key2,key3"`).
   - If an active key is invalid (`HTTP 401/403`) or exhausts its 100 requests/day quota (`HTTP 429/403`), the engine automatically fails over to the next key in the pool and immediately retries.
   - 2 accounts = 200 requests/day; 3 accounts = 300 requests/day.
2. **Persistent File Caching (`/gnews_cache.json` on SD/SPIFFS) & Randomized Playback:**
   - Articles and request telemetry are persisted to storage. On reboot, headlines display immediately without burning API quota or stalling for network.
   - Across rotation slots, cached articles are drawn in randomized Fisher-Yates permutations without repetition so short rotation slots cycle evenly through the entire cache instead of always starting at headline #1.
   - If offline or when the daily quota is reached, cached articles are preserved indefinitely and continue scrolling 24/7.
3. **Daily Quota Budgeting (Default: 10 reqs/day) & Shared-Key Protection:**
   - While GNews.io free accounts permit up to 100 requests/day per key, users frequently share their API key across other external services or home automations.
   - To prevent ArcadeMatrix from monopolizing or exhausting the account's external quota, the engine defaults to a conservative **10 requests per day** (`requests_per_day: 10`, spaced evenly every 2 hours 24 minutes: $\Delta t = \frac{86400}{10} = 8640\text{ s}$).
   - Users can freely customize `requests_per_day` (from `1` to `100`). The Web UI quota telemetry dynamically reports consumption against this configured budget (e.g. `Key 1 (..abcd): 4/10 reqs [Active]`).
   - If multiple categories are specified (e.g. `technology,world`), queries alternate in round-robin across categories ($\frac{\text{requests\_per\_day}}{N}$ per topic).
4. **Deferred Updates & Force Refresh:**
   - Changing parameters in the Web UI takes effect at the next scheduled query cycle to protect the quota.
   - Setting `force_refresh: true` purges stale articles of previous languages and triggers an immediate fetch while maintaining daily usage counters.
5. **Midnight UTC Rollover:**
   - At 00:00 UTC, daily quota consumption counters reset to 0 and rate-limited status flags are automatically cleared.

### Engine: `agenda` (Connected iCal `.ics` Agenda)
The `agenda` engine streams and filters standard RFC 5545 `.ics` / `webcal://` calendar feeds (Google Calendar, Apple iCloud, Outlook / Microsoft 365, Proton, Nextcloud) into a compact binary MicroSD cache (`/cache/agenda_<instance_id>.bin`, 24-byte `AgendaCacheHeader` + up to 12 `AgendaEventPod` records of 96 bytes) with zero persistent RAM at rest (`sizeof(AgendaEngine) <= 1600`).

| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `ics_url_1` | `String` | `""` | `.ics` / `webcal://` URL | Primary private iCal feed URL. |
| `ics_label_1` | `String` | `"Perso"` | Short text | Badge label for the primary calendar. |
| `ics_color_1` | `Color` | `#00E5FF` | Hex color | Accent color for primary calendar events. |
| `ics_url_2` | `String` | `""` | `.ics` / `webcal://` URL | Optional secondary iCal feed URL merged chronologically. |
| `ics_label_2` | `String` | `"Pro"` | Short text | Badge label for the secondary calendar. |
| `ics_color_2` | `Color` | `#FFB300` | Hex color | Accent color for secondary calendar events. |
| `view_mode` | `Options` | `auto` | `auto,multiday_scroll,cards,split_deck,ticker` | Visual layout: Auto Responsive, Multi-Day Vertical Scroll, Sliding Cards, Split Calendar Deck, or Horizontal Ticker. |
| `theme` | `Options` | `cyber_arcade` | `cyber_arcade,amber_dmd,matrix_green,snes_rpg,minimal_clean` | Color palette and border style for the agenda display. |
| `scroll_speed` | `Options` | `normal` | `slow,normal,fast` | Scrolling speed for multi-day vertical feed, horizontal ticker, and long event titles. |
| `slide_duration_sec` | `int` | `5` | `3` to `20` | Seconds per card or page when cycling through multi-day events. |
| `cache_ttl_min` | `int` | `60` | `15` to `1440` | Minutes to serve cached events from MicroSD before refreshing (`0 ms` blanking when fresh). |
| `horizon_days` | `int` | `7` | `1` to `30` | Lookahead horizon in days for filtering events and expanding `RRULE` recurrences. |
| `events_shown` | `int` | `5` | `1` to `8` | Maximum number of upcoming appointments shown across the multi-day horizon. |
| `show_relative_time` | `bool` | `true` | `true`, `false` | Display relative day/minute countdowns (e.g. `IN 12M`, `J+3` / `+3D`). |
| `show_badges` | `bool` | `true` | `true`, `false` | Display calendar source badge pills (`[Perso]`, `[Pro]`) next to events. |
| `empty_behavior` | `Options` | `chill` | `chill`, `skip` | When no events are scheduled: `chill` shows the retro Free Play scene with sleeping Metool, `skip` advances immediately. |
| `imminent_min` | `int` | `15` | `0` to `60` | Minutes before an event starts to trigger the arcade countdown gauge (`0` = disabled). |
| `fun_sprites` | `bool` | `true` | `true`, `false` | Display contextual pixel-art icons (birthday cake, cyber call, heart, gamepad) and shared `ClockSpriteBank` cameos. |

### Console Sync Companion (`RetroAchievements & High Scores`)
When `mqtt.enabled` is active and the console sync scripts (`arcadematrix_companion_sync.py`) are installed on Batocera, Recalbox, or RetroPie:
- **`sync_show_hiscores`** (`bool`, default `true`):Opportunistically displays the **Hall of Fame** Top 5 MAME/FBNeo `.hi` leaderboard card during gameplay.
- **`sync_show_ra`** (`bool`, default `true`): Opportunistically displays the **RetroAchievements** progress bar, points, and latest unlocked trophy card.
- **`sync_celebrate_events`** (`bool`, default `true`): Preempts the display (`DisplaySourceId::SYNC_CELEBRATION = 55`, `7500 ms` timed) at 60 FPS with `Q8.8` integer fireworks and a system-matched arcade hero cameo whenever a `[RCHEEVOS]` trophy is unlocked live or a Top 3 High Score is beaten on game exit.
- **`sync_card_duration_sec`** (`int`, default `8`, `4..20`): Display duration per companion card in seconds.
- **`ra_web_api_key`** (`String`, default `""`): Optional RetroAchievements Web API key.

### Transverse Overlay: `fighter` (M.U.G.E.N Combat)
> [!NOTE]
> `FighterEngine` is **not** a standalone engine in `EngineRegistry` (`instances`). It operates as a **transverse decorative overlay** composited on top of active baseline screens (`RotationManager` stage 2) when enabled globally in the `system` block (`idle_fighter_enabled`, `idle_fighter_interval`, `fighter_theme`, `fighter_1`, `fighter_2`, `fighter_stage`) and opted-in per slot via `rotation[i].overlays.fighter = true`.

| System Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `idle_fighter_enabled` | `bool` | `true` | `true`, `false` | Master toggle for the decorative Fighter overlay. |
| `idle_fighter_interval` | `int` | `5` | `1` to `3600` | Seconds between two fight animations. |
| `fighter_theme` | `int` | `0` | `0`, `1` | Visual combat overlay style (`0` = Idle / Street Brawlers, `1` = Full M.U.G.E.N Arena). |
| `fighter_1` | `String` | `Random` | Character folder name | P1 Fighter (`Random` for automatic selection). |
| `fighter_2` | `String` | `Random` | Character folder name | P2 Fighter (`Random` for automatic selection). |
| `fighter_stage` | `String` | `None` | Stage asset name | Optional background stage (`None` to composite over the active engine). |

### Engine: `music_player` (Universal Music Player)
| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `show_source` | `bool` | `true` | `true`, `false` | Display active audio source badge (Bluetooth A2DP, Web Radio, or SD Player). |
| `show_title` | `bool` | `true` | `true`, `false` | Display current track or station title. |
| `show_artist` | `bool` | `true` | `true`, `false` | Display current artist or album metadata. |
| `show_progress` | `bool` | `true` | `true`, `false` | Display track playback progress bar at the bottom. |
| `show_visualizer` | `bool` | `true` | `true`, `false` | Display real-time audio spectrum visualizer during playback. |
| `marquee_speed` | `int` | `40` | `10` to `200` | Scrolling speed in milliseconds per step for long track titles. |

### Engine: `google_cast` (Google Home / Nest Audio)
| Field | Type | Default | Description |
| :--- | :--- | :--- | :--- |
| `device_ip` | `String` | `""` | Static IP of your Google Home / Nest Audio speaker. Leave blank for automatic mDNS local discovery. |
| `device_name` | `String` | `""` | Device name filter (e.g. `Living Room`) when automatically scanning your LAN. |
| `show_album_art` | `bool` | `true` | Downloads and displays album artwork on the left of the LED matrix. |
| `show_progress` | `bool` | `true` | Displays real-time playback progress bar at the bottom. |
| `show_visualizer` | `bool` | `true` | Displays animated audio frequency equalizer during playback. |
| `show_volume` | `bool` | `true` | Displays current Google Nest speaker volume level. |

### Engine: `spotify` (Spotify Official Player)
| Field | Type | Default | Description |
| :--- | :--- | :--- | :--- |
| `client_id` | `String` | `""` | Your Spotify Developer API Client ID. |
| `client_secret` | `String` | `""` | Your Spotify Developer API Client Secret (optional for PKCE). |
| `refresh_token` | `String` | `""` | Your Spotify OAuth2 Refresh Token for seamless ongoing playback sync. |
| `show_album_art` | `bool` | `true` | Downloads and displays full-color Spotify album artwork. |
| `show_progress` | `bool` | `true` | Displays track playback time progress bar at the bottom. |
| `show_visualizer` | `bool` | `true` | Displays animated audio equalizer during playback. |
| `show_volume` | `bool` | `true` | Displays active Spotify volume percentage. |

### Engine: `gifs`
| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `playlists` | `String` (Multi) | `""` | Options from `/api/playlists` | Active GIF playlists or folders to cycle through (comma-separated). |

### Engine: `message`
| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `text` | `String` | `Hello` | Text | The text banner or message to display. |
| `color` | `String` | `#ffffff` | Hex Color | Text color in `#RRGGBB` format. |
| `size` | `int` | `1` | `1` to `4` | Font scaling multiplier. |
| `direction` | `Options` | `left` | `left`, `none` | Scroll direction (`left` for leftward scrolling, `none` for centered static text). |
| `speed` | `int` | `50` | `10` to `200` | Milliseconds per scroll step (lower is faster; ignored when static). |
| `font` | `String` | `Default` | Dynamic | Font file from `/fonts/`. |

### Engine: `dashboard` (Master Desk Deck & Multi-Widget Hub)
| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `clock_mode` | `Options` | `1` | `0:Digital Modern, 1:Pixel-Art Watch Dial, 2:Minimal` | Clock display style. |
| `theme` | `Options` | `0` | `0:Cyberpunk Neon, 1:Arcade Amber HUD, 2:Minimalist Luxury, 3:Matrix Phosphor` | Color palette for widgets and watch bezels. |
| `show_clock` | `bool` | `true` | `true`, `false` | Display main clock widget. |
| `show_world_clock` | `bool` | `true` | `true`, `false` | Display world clocks badge. |
| `world_clocks` | `String` (Multi) | `NYC,TYO,LON` | Preset tags / Free text | Comma-separated list of airport/city codes (`NYC`, `TYO`, `LON`, `PAR`, `LAX`, `SFO`, `DXB`, `SIN`, `HKG`, `SYD`, `BER`, `ROM`, `MAD`, `AMS`, `YUL`, `UTC`) or custom offsets (`REU:+4`, `NYC:-4`). |
| `show_weather` | `bool` | `true` | `true`, `false` | Display outdoor weather and temperature. |
| `weather_city` | `String` | `Paris` | Text | City for weather forecasts. |
| `weather_api_key` | `String` | `""` | Optional API Key | OpenWeatherMap API key (leave blank to automatically use free Open-Meteo service without API key). |
| `show_indoor_temp` | `bool` | `true` | `true`, `false` | Display onboard SHTC3 indoor room temperature and humidity. |
| `temp_unit` | `Options` | `system` | `system:System (General), C:Celsius (°C), F:Fahrenheit (°F)` | Temperature display unit. |
| `temp_offset` | `float` | `""` | `-30.0` to `30.0` | Calibration offset to compensate for CPU heat dissipation (leave empty for General System setting). |
| `refresh_interval` | `Options` | `10` | `1`, `5`, `10`, `15`, `30`, `60` min | Data refresh frequency for weather and markets. |
| `format_24h` | `Options` | `system` | `system:System (General), 24h:24 Hours, 12h:12 Hours` | 24-hour vs 12-hour AM/PM time display. |
| `lang` | `Options` | `system` | `system:System (General), fr:Français, en:English, es:Español` | Language for weather descriptions and widget labels (`system` syncs with general system language). |
| `show_markets` | `bool` | `true` | `true`, `false` | Display crypto and stock market ticker badges. |
| `tracked_markets` | `String` (Multi) | `BTC,ETH,SOL,NVDA` | Top 20 tags / Free text | Cryptos via Binance API (`BTC`, `ETH`, `SOL`, `DOGE`, `XRP`, `PEPE`, `KAS`, `TAO`, `SUI`...) and Stocks/ETFs via Yahoo Finance (`NVDA`, `AAPL`, `TSLA`, `MSFT`, `GOOG`, `AMZN`, `SPY`, `QQQ`, `PLTR`, `MSTR`...). |
| `show_sysinfo` | `bool` | `true` | `true`, `false` | Display RAM, CPU & WiFi vitals gauge. |
| `show_date` | `bool` | `true` | `true`, `false` | Display day and date badge. |
| `show_seconds` | `bool` | `true` | `true`, `false` | Display sweeping second hand or seconds digits. |
| `smooth_seconds` | `bool` | `true` | `true`, `false` | Continuous sweeping second hand vs crisp 1s ticks. |
| `offset_x` | `int` | `0` | `-64` to `64` | Horizontal pixel offset. |
| `offset_y` | `int` | `0` | `-32` to `32` | Vertical pixel offset. |

> **Adaptive Auto-Scaling**: When widgets are disabled, remaining widgets dynamically expand horizontally and vertically to take 100% of the display without dead space or black borders.

### Engine: `audiovisualizer` (Live Audio Equalizer)
| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `style` | `Options` | `spectrum` | `spectrum`, `waveform`, `radial`, `neon_fire` | Visualizer rendering mode: Spectrum Bars, Oscilloscope Waveform, Radial Circular, or Neon Fire. |
| `gain` | `int` | `24` | `0` to `30` | Microphone hardware gain in dB (ES7210 codec). |
| `color_theme` | `Options` | `rainbow` | `rainbow`, `neon`, `fire`, `matrix` | Color gradient for audio bars and waves. |

### Engine: `decibelMeter` (Sound Level Meter)
| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `alert_threshold_db` | `int` | `85` | `40` to `120` | Sound pressure level threshold for visual warning. |
| `show_peak` | `bool` | `true` | `true`, `false` | Display peak hold indicator. |

### Engine: `temp` (Indoor Climate Monitor)
| Field | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `show_humidity` | `bool` | `true` | `true`, `false` | Display relative humidity percentage. |
| `temp_unit` | `Options` | `C` | `C`, `F` | Celsius or Fahrenheit display. |
| `temp_offset` | `float` | `-3.5` | `-30.0` to `30.0` | Calibration offset (in chosen temperature unit). |

### Engine: `marquee`
| Field | Type | Default | Description |
| :--- | :--- | :--- | :--- |
| *(auto)* | `None` | — | Internal Pixelcade/Recalbox/Batocera marquee sync engine. Displays scraped game box-art and marquees received via MQTT / Webhook. |

### Engine: `mqttdata` (MQTT Data)
| Field | Type | Default | Description |
| :--- | :--- | :--- | :--- |
| `topics` | `String` | `""` | Comma-separated full MQTT topics, one page each, in this order. Up to 6 (4 on boards without PSRAM). |

Shows pages published over MQTT by any publisher: a `value`, a `table` of up to 4 values, a `graph` or a `weather` page, chosen by each payload's `type`. Only the topics are configured here; everything else (time per page, titles, colours) comes from the payloads, which must be published **retained**. The screen connects only while it is on screen and sets its own time on screen (one cycle of its pages), so its rotation duration is ignored. Protocol, payload formats, limits and notices: [MQTT_DATA_CONTRACT.md](MQTT_DATA_CONTRACT.md). Home Assistant blueprints: [HOME_ASSISTANT.md](HOME_ASSISTANT.md).

Instance example: `{"instance_id":"home_data","engine_id":"mqttdata","config":{"topics":"arcadematrix/weather/local,arcadematrix/graph/inside,arcadematrix/value/outside"}}`.

### Engines: `retro_games`, `movie_showcase`, `series_showcase`, `anime_showcase` (DMD Media Showcase)
> [!IMPORTANT]
> These 4 Showcase engines **only work with the companion [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase) application installed on another machine on the same local network** (Raspberry Pi, NAS, Docker host, or PC). The server connection is configured once globally in the `showcase` block of `/config/network.json` (or via the unified **Showcase Server** card in the Web UI Settings tab).

| Root `showcase` Field | Type | Default | Description |
| :--- | :--- | :--- | :--- |
| `showcase.enabled` | `bool` | `false` | Master activation toggle (disabled by default so zero network requests are made if `dmd_media_showcase` is not installed). |
| `showcase.server_url` | `String` | `"http://dmdmediashowcase.local:8890"` | Pre-filled mDNS auto-discovery URL of your **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** server on the local network (verified by the live **`🟢 Communication OK`** indicator in the Web UI). |
| `showcase.transport_mode` | `Options` | `mqtt_tcp` | Transport protocol (`mqtt_tcp` for real-time MQTT control + zero-heap plain HTTP/1.1 lossless `DMDZ` v2 / `DMDS` streaming, or `http_poll` for direct HTTP polling). |
| `showcase.use_showcase_broker` | `bool` | `true` | Automatically connect to the MQTT broker running on the Showcase server host (`<server_ip>:1883`). |
| `showcase.mqtt_broker_source` | `Options` | `global` | Fallback MQTT broker source when `use_showcase_broker` is `false` (`global` uses `mqtt.server`, `custom` uses `mqtt_custom_url`). |
| `showcase.mqtt_custom_url` | `String` | `""` | Custom MQTT broker URL (e.g. `mqtt://192.168.1.200:1883`) when `mqtt_broker_source` is `custom`. |

| Instance Field (`retro_games`, `movie_showcase`, `series_showcase`, `anime_showcase`) | Type | Default | Options | Description |
| :--- | :--- | :--- | :--- | :--- |
| `text_scroll_speed` | `Options` | `4` | `1` to `10` (`slow`, `normal`, `fast`) | Reading speed for the organic full-synopsis scroll on the Info Card (`1` = Slow .. `10` = Turbo). |
| `jacket_panorama` | `bool` | `true` | `true`, `false` | Scroll the full-width cover/poster from top to bottom right after the info card. |
| `marquee_panorama` | `bool` | `false` | `true`, `false` | Scroll the arcade marquee or backdrop banner from top to bottom after the poster. |
| `snapshot_panorama_count` | `int` | `0` | `0` to `5` | Additional gameplay snapshots or stills to scroll from top to bottom (`0`..`5`). |
| `video_max_duration_s` | `int` | `8` | `2` to `120` | Maximum seconds for the streamed RGB565 video clip. |
| `video_fps` | `int` | `15` | `8` to `60` | Target frame rate for streamed RGB565 video clips. |
| `video_mode` | `Options` | `auto_action` | `auto_action`, `panorama`, `center_crop` | Video framing strategy powered by `dmd_gif_converter` (`auto_action` Let Me Handle It AI, `panorama` top-to-bottom scan, or `center_crop` static center crop). |
| `show_poster` | `bool` | `true` | `true`, `false` | Display the fitted mini-jacket artwork on the card. |
| `show_synopsis` | `bool` | `true` | `true`, `false` | Scroll the complete localized plot summary on the card. |
| `show_video` | `bool` | `true` | `true`, `false` | Stream the RGB565 video clip if available (skipped if unavailable). |
| `color_boost` | `Options` | `auto` | `auto`, `pixel_art`, `anime`, `cinema` | Colorimetry profile for HUB75 LED panels (`auto` Let Me Handle It AI Smart Color Boost, or fixed domain preset `pixel_art`, `anime`, `cinema`). |
| `lang` | `Options` | `system` | `system,en,fr,es,de,it` | Metadata language for titles and synopses (`system` syncs with the DMD's configured UI language). |
| `systems` | `List` | `""` | Dynamic (`/api/v1/games/filters`) | (`retro_games` only) Filter by arcade/console systems (leave empty for all). |
| `genres` | `List` | `""` | Dynamic (`/api/v1/{domain}/filters`) | Filter by genres dynamically retrieved from the Showcase server referential. |
| `decades` | `List` | `""` | Dynamic (`/api/v1/{domain}/filters`) | Filter by release decades dynamically retrieved from the Showcase server referential. |
| `video_type` | `Options` | `any` / `opening` | `any`, `trailer`, `scene`, `opening`, `ending` | (`movie_showcase`, `series_showcase`, `anime_showcase`) Preferred video clip type. |

---

## 10. Modular Storage Architecture & Working-Set Cache

ArcadeMatrix v4 decouples configuration persistence from physical SD card hardware through the `IConfigStorage` abstraction layer:

```text
 ┌─────────────────────────────────────────────────────────────┐
 │                      ConfigLoader                           │
 └──────────────┬───────────────────────────────┬──────────────┘
                │                               │
                ▼                               ▼
 ┌─────────────────────────────┐ ┌─────────────────────────────┐
 │      WorkingSetCache        │ │       IConfigStorage        │
 │                             │ │                             │
 │ • Dirty bit tracking        │ │ • SdConfigStorage (Hardware)│
 │ • In-RAM atomic mutations   │ │ • MemoryConfigStorage (Mock)│
 │ • Zero Core 1 FS blocking   │ │ • Atomic rename semantics   │
 └─────────────────────────────┘ └─────────────────────────────┘
```

1. **`IConfigStorage` Interface**: Abstract filesystem backend supporting atomic string write (`writeStringAtomic`), streaming read, file existence checks, and recursive directory listing.
2. **`SdConfigStorage`**: Production hardware backend managing SdFat with hardware SPI locking (`SdLockGuard`), writing to temporary files (`.tmp`) followed by atomic rename to eliminate file corruption during abrupt power cuts.
3. **`MemoryConfigStorage`**: In-memory heap/RAM backend used for hermetic off-target unit testing (`test_core`), simulation, and diskless operation.
4. **`WorkingSetCache`**: Core 0 memory-backed dirty state tracker. Mutations (such as Web UI saves or MQTT updates) immediately update the working-set cache in RAM and publish atomic snapshots to Core 1 without waiting on slow SD card I/O. Asynchronous sync flushes dirty files to permanent storage in the background.

---

*Note: All schemas can also be queried dynamically in JSON format from the running system at `GET /api/engines` (lightweight discovery catalog) or granularly per engine with full schema fields at `GET /api/engines/{id}`.*
