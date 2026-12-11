# recalbox_daemon

🇬🇧 [English](README.md) | 🇫🇷 Français | 🇪🇸 [Español](README_ES.md)

Installe un daemon d'événements léger sur votre appareil Recalbox, Batocera, RetroPie ou **MiSTer FPGA** afin qu'ArcadeMatrix (ESP32)
puisse afficher en direct l'artwork marquee « now playing » — c'est le même protocole de daemon que celui utilisé par
`ArcadeMatrix_RPi` (voir son `src/core/ssh_installer.rs`), donc **une seule installation du daemon sert les deux projets** si vous utilisez les deux.

Contrairement au projet RPi (qui possède une interface web avec un bouton « Install » se connectant en SSH pour vous), le
firmware ESP32 n'a pas cette interface côté hôte frontend — il s'agit donc d'un **outil autonome que vous exécutez depuis votre propre PC** (Windows/macOS/Linux), pas depuis l'ESP32 ni depuis EmulationStation lui-même.

## Sommaire

- [Ce qu'il fait](#ce-quil-fait)
- [Utilisation](#utilisation)
- [Installation manuelle (sans script, connectez-vous vous-même en SSH)](#installation-manuelle-sans-script-connectez-vous-vous-même-en-ssh)
- [Simulateur Autonome de Navigation, Scoring & Achievements Recalbox (Sans Console)](#simulateur-autonome-de-navigation-scoring--achievements-recalbox-sans-console)
- [Fichiers de ce dossier](#fichiers-de-ce-dossier)
- [Liens liés](#liens-liés)

---

## Ce qu'il fait

1. Se connecte à votre appareil Recalbox / Batocera / RetroPie / MiSTer FPGA en SSH.
2. Sélectionne ou détecte automatiquement l'OS cible (`1) Auto-Detect`, `2) Recalbox`, `3) Batocera`, `4) RetroPie`, `5) MiSTer FPGA`).
3. Upload le script daemon / hook correspondant, avec **l'adresse IP de votre DMD ArcadeMatrix** (`{{DMD_HOST}}`) intégrée. À l'exécution, le daemon interroge dynamiquement `http://<DMD_HOST>/api/mqtt/broker-target` (cache TTL de 15 s et repli automatique sur `<DMD_HOST>:1883`), ce qui permet de basculer entre le broker local du DMD et le broker partagé de **DMD Media Showcase** sans réinstaller les scripts sur la console.
4. Démarre le daemon en direct immédiatement (aucun redémarrage requis sur Recalbox, Batocera, RetroPie ou MiSTer FPGA) et configure le démarrage automatique au boot.

Une fois installé, chaque fois que vous lancez / parcourez / arrêtez un jeu, l'appareil publie un petit message
JSON via MQTT sur le topic standardisé `system/playing/<os>` (`system/playing/recalbox`, `system/playing/batocera`, `system/playing/retropie` ou `system/playing/mister`, écouté par le firmware via `system/playing/#`) :

> [!IMPORTANT]
> **Version minimale de Batocera requise :** La synchronisation dynamique des marquees pendant la navigation dans les listes de jeux et de systèmes requiert **Batocera v33 ou supérieur** (Batocera a introduit les hooks de script EmulationStation `game-selected` et `system-selected` à partir de la version 33). Sur Batocera v32 et versions antérieures, seuls les événements de lancement et d'arrêt de jeu (`game-start`, `game-end`) sont supportés. Recalbox, RetroPie et MiSTer FPGA sont intégralement pris en charge.

```json
{"status": "playing", "game": "mslugx", "title": "Metal Slug X", "system": "neogeo"}
{"status": "browsing", "game": "pacman", "system": "mame"}
{"status": "browsing", "system": "neogeo", "type": "system"}
{"status": "stopped"}
```

- **Marquee Local Instantané (`0 ms`)** : `src/engines/FrontendSyncEngine.cpp` (firmware) reçoit l'événement, cherche `/pixelcade/<system>/<game>.png` sur la carte SD (voir `../pixelcade_sync/README_FR.md` pour savoir comment remplir ce dossier à l'avance), puis l'affiche immédiatement — avec repli sur un texte défilant ou le téléchargement de l'artwork Pixelcade s'il n'est pas en cache.
- **Double Recherche Showcase en Jeu (`title` → `fallback_query`)** : Lors de la réception d'un événement `"status": "playing"` avec le Showcase en Jeu activé, le firmware envoie `game` (basename de la ROM / `<setname>` `.mra` sur MiSTer, ex. `"mslugx"`) en `query` et le champ optionnel `"title"` (extrait de `Game=` dans `/tmp/es_state.inf` sous Recalbox, de `$5` / `$3` sous Batocera, ou de `<name>` `.mra` / `.mgl` sur MiSTer lorsqu'il diffère de `game`, ex. `"Metal Slug X"`) en `fallback_query` avec `mode: "play_now"` et `mark_seen: false` vers `POST /api/v1/clients/{sync_id}/queue/async` (`esp32_<MAC6>_games_<WxH>_sync`).
- **Arrêt Déterministe des Conversions Serveur en Sortie de Jeu (`0` Trafic HTTP en Navigation)** : Parcourir les menus de la console (`"browsing"`) n'émet **`0` requête HTTP** vers Showcase. Dès qu'une partie active se termine (`"browsing"` ou `"stopped"`), est remplacée par le lancement d'un autre jeu, ou atteint l'échéance de préparation de `120 s`, le Core 0 envoie une unique fois `DELETE /api/v1/clients/{sync_id}/queue` (`SO_LINGER {1, 0}`) pour annuler la file et tuer immédiatement les arbres de processus de conversion serveur en cours (`dmd_show_converter`, `ffmpeg`, `yt-dlp`).

## Utilisation

### macOS / Linux

```bash
./install.sh
```

Demande l'IP de votre Recalbox / Batocera / RetroPie / MiSTer FPGA et l'IP de votre appareil ArcadeMatrix, puis fait le reste.
En option : installez `sshpass` d'abord (`brew install hudochenkov/sshpass/sshpass` sur macOS, `apt
install sshpass` sur Debian/Ubuntu) afin que le script puisse tester automatiquement les mots de passe
par défaut connus (`recalboxroot`, `linux`, `raspberry` ou `1` sur MiSTer FPGA). Sans cela, `ssh` / `scp` vous demanderont simplement le mot de passe en interactif.

### Windows

```powershell
.\install.ps1
```

Nécessite le client OpenSSH intégré à Windows 10/11 (`ssh.exe` / `scp.exe`). S'il manque : **Settings >
Apps > Optional Features > Add a feature > OpenSSH Client**. Le mot de passe SSH vous sera demandé
en interactif (`recalboxroot` pour Recalbox, `linux` pour Batocera, `raspberry` pour RetroPie, `1` pour MiSTer FPGA).

Si PowerShell bloque le script avec une erreur d'execution policy, lancez-le ainsi :
```powershell
powershell -ExecutionPolicy Bypass -File .\install.ps1
```

## Installation manuelle (sans script, connectez-vous vous-même en SSH)

Si vous préférez ne pas exécuter un script tiers contre votre appareil, voici exactement ce que font les installateurs, afin que vous puissiez le faire à la main :

**Recalbox :**
1. `ssh root@<recalbox-ip>` (mot de passe : `recalboxroot`)
2. Éditez `tools/recalbox_daemon/arcadematrix_daemon.py` localement, en remplaçant `{{DMD_HOST}}` (et `{{BROKER}}`) par l'adresse IP de votre DMD ArcadeMatrix.
3. Copiez-le sur l'appareil : `scp arcadematrix_daemon.py root@<recalbox-ip>:/recalbox/share/arcadematrix_daemon.py`
4. Copiez le launcher : `scp "arcadematrix_launcher(permanent).sh" root@<recalbox-ip>:/recalbox/share/userscripts/`
5. `ssh root@<recalbox-ip> "chmod +x '/recalbox/share/userscripts/arcadematrix_launcher(permanent).sh' && reboot"`

**Batocera :**
1. `ssh root@<batocera-ip>` (mot de passe : `linux`)
2. Éditez `arcadematrix_mqtt_batocera.sh` localement, en remplaçant `{{DMD_HOST}}` (et `{{BROKER}}`) par l'adresse IP de votre DMD ArcadeMatrix.
3. `scp arcadematrix_mqtt_batocera.sh root@<batocera-ip>:/userdata/system/scripts/arcadematrix_mqtt.sh`
4. `ssh root@<batocera-ip> "chmod +x /userdata/system/scripts/arcadematrix_mqtt.sh && reboot"`

**MiSTer FPGA :**
1. `ssh root@<mister-ip>` (mot de passe par défaut : `1`)
2. Remplacez `{{DMD_HOST}}`, `{{BROKER}}` (`<dmd-ip>`) et `{{TOPIC}}` (`system/playing/mister`) dans `arcadematrix_daemon.py` et `arcadematrix_companion_sync.py`.
3. Copiez `arcadematrix_daemon.py`, `arcadematrix_companion_sync.py` et `arcadematrix_launcher(permanent).sh` (renommé `arcadematrix_launcher.sh`) dans `/media/fat/Scripts/.arcadematrix/` (`chmod 755`).
4. Lancez `python3 /media/fat/Scripts/.arcadematrix/arcadematrix_daemon.py --setup-mister && /media/fat/Scripts/.arcadematrix/arcadematrix_launcher.sh start` (active `log_file_entry=1` dans `/media/fat/MiSTer.ini` et configure `/media/fat/linux/user-startup.sh`).

## Simulateur Autonome de Navigation, Scoring & Achievements Recalbox (Sans Console)

Pour tester la connectivité MQTT QoS 1 (`PUBACK`), la découverte automatique du broker (`/api/mqtt/broker-target`), l'enchaînement rapide de marquees à `100 ms` (`cps3` → `cps2` → `cps1` → 10 classiques CPS1), ainsi que les cartes In-Game Hall of Fame / RetroAchievements et les animations de célébration de trophée et de record High-Score depuis n'importe quel PC/Mac/Linux avec Python 3 standard (aucun `pip install` requis) :

```bash
python3 simulate_recalbox_sync.py
```

Entrez l'IP de votre panneau ArcadeMatrix (ou du broker MQTT) à l'invite — ou passez `--broker <ip> [--delay-ms 100] [--loops 1] [--no-gameplay]` en ligne de commande. Une unique socket persistante MQTT v3.1.1 QoS 1 avec `TCP_NODELAY = 1` vérifie chaque `PUBACK`, affiche les cartes Hall of Fame et RetroAchievements de `1941`, déclenche un déblocage de trophée en direct (`Super Ace Clear`, 50 pts Hardcore), puis conclut par une célébration Nouveau Record `#1 RED - 1,890,500`.

## Fichiers de ce dossier

| Fichier | Rôle |
|---|---|
| `arcadematrix_daemon.py` | Daemon unifié : surveille `/tmp/es_state.inf` sous EmulationStation (Recalbox / RetroPie) ou `/tmp/*` sur MiSTer FPGA (`CORENAME`, `RBFNAME`, `STARTPATH`, `FILESELECT`, `FULLPATH`, `CURRENTPATH`, `OSD_VISIBLE`, `GAMEID`, `SAM_Game.txt`) via `inotify` Linux + cache RAM O(1) répertoire/`.mra`, et publie en MQTT QoS 1. |
| `arcadematrix_companion_sync.py` | Compagnon de synchro (Recalbox / Batocera / RetroPie / MiSTer FPGA) : extrait les high scores locaux MAME/FBNeo `.hi`, MiSTer `/media/fat/config/nvram/*.nvm` & Neo-Geo `/media/fat/saves/NEOGEO/*.sav` et NVRAM via un catalogue `hi2txt-xml` embarqué (~3 020 ROMs, passes exacte et tolérante `±1..8 o` + watcher live `st_mtime` pendant l'OSD), ainsi que la progression et les trophées RetroAchievements `[RCHEEVOS]` / `odelot/Main_MiSTer`. |
| `arcadematrix_launcher(permanent).sh` | Lanceur et superviseur persistant (`start | stop | restart | status`) pour Recalbox, RetroPie et MiSTer FPGA. |
| `arcadematrix_mqtt_batocera.sh` | Batocera : hook one-shot appelé directement par le lanceur système (`gameStart`/`gameStop`, incluant le titre `$5`) et EmulationStation (`game-selected`, `system-selected`, `game-start`, `game-end`, incluant le titre `$3`). |
| `simulate_recalbox_sync.py` | Simulateur Python 3 autonome QoS 1 sans dépendance rejouant `cps3` → `cps2` → `cps1` + 10 jeux CPS1 toutes les `100 ms`, suivi des cartes Hall of Fame / RetroAchievements de `1941` et des célébrations Trophée + High-Score. |
| `install.sh` | Installateur automatisé macOS/Linux (`Auto-Detect`, Recalbox, Batocera, RetroPie, MiSTer FPGA). |
| `install.ps1` | Installateur automatisé Windows PowerShell (`Auto-Detect`, Recalbox, Batocera, RetroPie, MiSTer FPGA). |

## Liens liés

- `../hiscore_catalog/README_FR.md` - compilateur hors-ligne et vérificateur déterministe du catalogue `_HI2TXT_CATALOG_B85` embarqué dans `arcadematrix_companion_sync.py`.
- `../pixelcade_sync/README_FR.md` - remplit `/pixelcade/<system>/*.png` sur votre carte SD afin que l'artwork puisse être affiché instantanément sans accès réseau sur l'ESP32.
- `ArcadeMatrix_RPi/src/core/ssh_installer.rs` - le flux d'installation équivalent pour le projet RPi (même protocole de daemon, déclenché depuis son interface web au lieu d'un script autonome).
