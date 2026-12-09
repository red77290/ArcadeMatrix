# recalbox_daemon

🇬🇧 English | 🇫🇷 [Français](README_FR.md) | 🇪🇸 [Español](README_ES.md)

Installs a lightweight event daemon on your Recalbox, Batocera, RetroPie, or **MiSTer FPGA** device, so ArcadeMatrix (ESP32)
can display live "now playing" marquee artwork - the same daemon protocol used by
`ArcadeMatrix_RPi` (see its `src/core/ssh_installer.rs`), so **one daemon install serves both
projects** if you happen to run both.

Unlike the RPi project (which has a web UI with an "Install" button that SSHes in for you), the
ESP32 firmware has no such UI running on the frontend host - so this is a **standalone tool you
run from your own PC** (Windows/macOS/Linux), not from the ESP32 or from EmulationStation itself.

## Table of Contents

- [What it does](#what-it-does)
- [Usage](#usage)
- [Manual installation (no script, SSH in yourself)](#manual-installation-no-script-ssh-in-yourself)
- [Standalone Recalbox Wheel, Scoring & Achievement Simulator (No Console Required)](#standalone-recalbox-wheel-scoring--achievement-simulator-no-console-required)
- [Files in this folder](#files-in-this-folder)
- [Related](#related)

---

## What it does

1. Connects to your Recalbox / Batocera / RetroPie / MiSTer FPGA device over SSH.
2. Selects or auto-detects the target operating system (`1) Auto-Detect`, `2) Recalbox`, `3) Batocera`, `4) RetroPie`, `5) MiSTer FPGA`).
3. Uploads the matching daemon/hook script, with your **ArcadeMatrix DMD IP address** (`{{DMD_HOST}}`) baked in. At runtime, the daemon dynamically queries `http://<DMD_HOST>/api/mqtt/broker-target` (with a 15-second TTL cache and automatic `<DMD_HOST>:1883` fallback) so that switching between the DMD's local broker and a shared **DMD Media Showcase** broker requires zero re-installation on the console.
4. Activates the daemon live immediately (zero reboot required on Recalbox, Batocera, RetroPie, or MiSTer FPGA) and configures boot persistence.

Once installed, every time you launch/browse/stop a game, the device publishes a small JSON
message over MQTT on topic `system/playing/<os>` (`system/playing/recalbox`, `system/playing/batocera`, `system/playing/retropie`, or `system/playing/mister`, matched by the firmware's wildcard subscription `system/playing/#`):

> [!IMPORTANT]
> **Batocera version requirement:** Dynamic marquee switching while browsing games and systems requires **Batocera v33 or newer** (Batocera introduced the EmulationStation `game-selected` and `system-selected` script hooks in v33). On Batocera v32 and earlier, only game launch and stop events are supported. Recalbox, RetroPie, and MiSTer FPGA are fully supported.

```json
{"status": "playing", "game": "mslugx", "title": "Metal Slug X", "system": "neogeo"}
{"status": "browsing", "game": "pacman", "system": "mame"}
{"status": "browsing", "system": "neogeo", "type": "system"}
{"status": "stopped"}
```

- **Instant Local Marquee (`0 ms`)**: `src/engines/FrontendSyncEngine.cpp` (firmware) receives the event, looks up `/pixelcade/<system>/<game>.png` on the SD card (see `../pixelcade_sync/` for how to populate that folder ahead of time), and displays it immediately — falling back to scrolling the game name as text or downloading Pixelcade artwork if uncached.
- **In-Game Showcase Dual Lookup (`title` → `fallback_query`)**: When `"status": "playing"` is received and DMD Media Showcase In-Game mode is enabled, the firmware dispatches `game` (ROM basename / MiSTer `.mra` `<setname>`, e.g. `"mslugx"`) as `query` and the optional `"title"` (extracted from Recalbox `Game=` in `/tmp/es_state.inf`, Batocera `$5` / `$3`, or MiSTer `.mra` `<name>` / `.mgl` name whenever distinct from `game`, e.g. `"Metal Slug X"`) as `fallback_query` with `mode: "play_now"` and `mark_seen: false` to `POST /api/v1/clients/{sync_id}/queue/async` (`esp32_<MAC6>_games_<WxH>_sync`).
- **Deterministic Server Process Abort on Exit (`0` HTTP Traffic While Browsing)**: Scrolling through console menus (`"browsing"`) triggers **`0` HTTP requests** to Showcase. As soon as an active game exits (`"browsing"` or `"stopped"`), is superseded by another game launch, or hits the `120 s` preparation deadline, Core 0 sends `DELETE /api/v1/clients/{sync_id}/queue` (`SO_LINGER {1, 0}`) once to cancel queued jobs and immediately kill any running server conversion worker process trees (`dmd_show_converter`, `ffmpeg`, `yt-dlp`).

## Usage

### macOS / Linux

```bash
./install.sh
```

Prompts for your Recalbox / Batocera / RetroPie / MiSTer FPGA IP and your ArcadeMatrix device's IP, then does the rest.
Optional: install `sshpass` first (`brew install hudochenkov/sshpass/sshpass` on macOS, `apt
install sshpass` on Debian/Ubuntu) so the script can try the well-known default passwords
automatically (`recalboxroot`, `linux`, `raspberry`, or `1` for MiSTer FPGA). Without it, `ssh`/`scp` will just prompt you for the password interactively.

### Windows

```powershell
.\install.ps1
```

Requires the Windows 10/11 built-in OpenSSH Client (`ssh.exe`/`scp.exe`). If missing: **Settings >
Apps > Optional Features > Add a feature > OpenSSH Client**. You'll be prompted for the SSH
password interactively (`recalboxroot` for Recalbox, `linux` for Batocera, `raspberry` for RetroPie, `1` for MiSTer FPGA).

If PowerShell blocks the script with an execution-policy error, run it as:
```powershell
powershell -ExecutionPolicy Bypass -File .\install.ps1
```

## Manual installation (no script, SSH in yourself)

If you'd rather not run a third-party script against your device, here's exactly what the
installers do, so you can do it by hand:

**Recalbox:**
1. `ssh root@<recalbox-ip>` (password: `recalboxroot`)
2. Edit `tools/recalbox_daemon/arcadematrix_daemon.py` locally, replacing `{{DMD_HOST}}` (and `{{BROKER}}`) with your
   ArcadeMatrix DMD IP address.
3. Copy it to the device: `scp arcadematrix_daemon.py root@<recalbox-ip>:/recalbox/share/arcadematrix_daemon.py`
4. Copy the launcher: `scp "arcadematrix_launcher(permanent).sh" root@<recalbox-ip>:/recalbox/share/userscripts/`
5. `ssh root@<recalbox-ip> "chmod +x '/recalbox/share/userscripts/arcadematrix_launcher(permanent).sh' && reboot"`

**Batocera:**
1. `ssh root@<batocera-ip>` (password: `linux`)
2. Edit `arcadematrix_mqtt_batocera.sh` locally, replacing `{{DMD_HOST}}` (and `{{BROKER}}`) with your ArcadeMatrix
   DMD IP address.
3. `scp arcadematrix_mqtt_batocera.sh root@<batocera-ip>:/userdata/system/scripts/arcadematrix_mqtt.sh`
4. `ssh root@<batocera-ip> "chmod +x /userdata/system/scripts/arcadematrix_mqtt.sh && reboot"`

**MiSTer FPGA:**
1. `ssh root@<mister-ip>` (default password: `1`)
2. Replace `{{DMD_HOST}}`, `{{BROKER}}` (`<dmd-ip>`), and `{{TOPIC}}` (`system/playing/mister`) in `arcadematrix_daemon.py` and `arcadematrix_companion_sync.py`.
3. Copy `arcadematrix_daemon.py`, `arcadematrix_companion_sync.py`, and `arcadematrix_launcher(permanent).sh` (renamed `arcadematrix_launcher.sh`) to `/media/fat/Scripts/.arcadematrix/` (`chmod 755`).
4. Run `python3 /media/fat/Scripts/.arcadematrix/arcadematrix_daemon.py --setup-mister && /media/fat/Scripts/.arcadematrix/arcadematrix_launcher.sh start` (enables `log_file_entry=1` in `/media/fat/MiSTer.ini` and registers `/media/fat/linux/user-startup.sh`).

## Standalone Recalbox Wheel, Scoring & Achievement Simulator (No Console Required)

To test MQTT QoS 1 (`PUBACK`) connectivity, broker auto-discovery (`/api/mqtt/broker-target`), `100 ms` rapid marquee switching (`cps3` → `cps2` → `cps1` → 10 CPS1 classics), and In-Game Hall of Fame / RetroAchievements cards + Trophy & High-Score Record celebrations from any computer with standard Python 3 (`0` pip packages required):

```bash
python3 simulate_recalbox_sync.py
```

Enter your ArcadeMatrix panel IP (or MQTT broker IP) when prompted — or pass `--broker <ip> [--delay-ms 100] [--loops 1] [--no-gameplay]` for automated runs. A single persistent `TCP_NODELAY` MQTT v3.1.1 QoS 1 socket verifies `PUBACK` on each step, displays the `1941` Hall of Fame & RetroAchievements cards, triggers a live achievement unlock celebration (`Super Ace Clear`, 50 pts Hardcore), and finishes with a `#1 RED - 1,890,500` New High-Score Record celebration.

## Files in this folder

| File | Purpose |
|---|---|
| `arcadematrix_daemon.py` | Unified event daemon: monitors EmulationStation `/tmp/es_state.inf` (Recalbox / RetroPie) or MiSTer FPGA `/tmp/*` (`CORENAME`, `RBFNAME`, `STARTPATH`, `FILESELECT`, `FULLPATH`, `CURRENTPATH`, `OSD_VISIBLE`, `GAMEID`, `SAM_Game.txt`) via Linux `inotify` + O(1) RAM directory/`.mra` cache, and publishes QoS 1 MQTT events. |
| `arcadematrix_companion_sync.py` | Companion sync helper (Recalbox / Batocera / RetroPie / MiSTer FPGA): extracts local MAME/FBNeo `.hi`, MiSTer `/media/fat/config/nvram/*.nvm` & Neo-Geo `/media/fat/saves/NEOGEO/*.sav`, and NVRAM high scores using an embedded `hi2txt-xml` catalog (~3,020 ROMs, exact + `±1..8 B` inter-core tolerant passes + live OSD `st_mtime` watcher), plus RetroAchievements progress & live `[RCHEEVOS]` / `odelot/Main_MiSTer` trophy celebrations. |
| `arcadematrix_launcher(permanent).sh` | Persistent daemon launcher & supervisor (`start | stop | restart | status`) for Recalbox, RetroPie, and MiSTer FPGA. |
| `arcadematrix_mqtt_batocera.sh` | Batocera: one-shot hook invoked directly by system runner (`gameStart`/`gameStop`, including `$5` game title) and EmulationStation (`game-selected`, `system-selected`, `game-start`, `game-end`, including `$3` game title). |
| `simulate_recalbox_sync.py` | Standalone zero-dependency Python 3 QoS 1 simulator replaying `cps3` → `cps2` → `cps1` + 10 CPS1 games every `100 ms`, followed by `1941` Hall of Fame / RetroAchievements cards and Trophy + High-Score celebrations. |
| `install.sh` | macOS/Linux automated installer (`Auto-Detect`, Recalbox, Batocera, RetroPie, MiSTer FPGA). |
| `install.ps1` | Windows PowerShell automated installer (`Auto-Detect`, Recalbox, Batocera, RetroPie, MiSTer FPGA). |

## Related

- `../hiscore_catalog/` - offline compiler & deterministic verifier for the embedded `_HI2TXT_CATALOG_B85` catalog inside `arcadematrix_companion_sync.py`.
- `../pixelcade_sync/` - populates `/pixelcade/<system>/*.png` on your SD card so artwork can be
  displayed instantly with no network access on the ESP32.
- `ArcadeMatrix_RPi/src/core/ssh_installer.rs` - the equivalent install flow for the RPi project (same
  daemon protocol, triggered from its web UI instead of a standalone script).
