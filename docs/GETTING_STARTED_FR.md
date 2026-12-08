# Premiers pas (firmware ESP32, première installation de PlatformIO)

🇬🇧 [English](GETTING_STARTED.md) | 🇫🇷 Français | 🇪🇸 [Español](GETTING_STARTED_ES.md)

Ce guide s'adresse aux développeurs qui n'ont jamais utilisé [PlatformIO](https://platformio.org/) auparavant et qui souhaitent compiler, flasher et déboguer le firmware ArcadeMatrix en local. Pour le câblage matériel, voir `docs/HARDWARE_FR.md`/`docs/WIRING_FR.md` ; pour les options du dossier `/config/` (`network.json`, `hardware.json`, `system.json`, `playlist.json`, `instances/`), voir `docs/CONFIGURATION_FR.md` ; pour l'architecture du codebase, voir `docs/ARCHITECTURE_FR.md` ; pour les workflows de contribution (ajout d'horloges, endpoints REST, polices personnalisées), voir `docs/DEVELOPER_FR.md`.

## Sommaire

- [1. Installer PlatformIO](#1-installer-platformio)
- [2. Ouvrir le workspace](#2-ouvrir-le-workspace)
- [3. Compiler le firmware](#3-compiler-le-firmware)
- [4. Le flasher sur votre carte](#4-le-flasher-sur-votre-carte)
- [5. Lire les logs série](#5-lire-les-logs-série)
- [6. Préparer la carte SD](#6-préparer-la-carte-sd)
- [7. Exécuter la suite de tests](#7-exécuter-la-suite-de-tests)
- [Dépannage](#dépannage)

---

## 1. Installer PlatformIO

Vous n'avez besoin que d'**une** de ces options - choisissez celle qui correspond à votre workflow :

- **Extension VS Code (recommandée pour les débutants) :** installez
  [Visual Studio Code](https://code.visualstudio.com/), puis l'
  [extension PlatformIO IDE](https://marketplace.visualstudio.com/items?itemName=platformio.platformio-ide)
  depuis la marketplace Extensions. Elle embarque son propre Python / toolchain - aucune installation séparée n'est nécessaire.
- **CLI uniquement** (fonctionne dans n'importe quel terminal, indépendamment de l'éditeur) :
  ```bash
  pip install -U platformio
  # or, on macOS with Homebrew:
  brew install platformio
  ```
  Vérifiez que cela fonctionne : `pio --version`.

Toutes les commandes ci-dessous utilisent la CLI `pio` - si vous utilisez l'extension VS Code, les mêmes actions sont disponibles depuis la barre latérale PlatformIO (icônes build/upload/monitor) et produisent des résultats identiques ; la CLI est montrée ici car elle se copie/colle facilement et fonctionne de la même manière sur n'importe quel OS / éditeur.

## 2. Ouvrir le workspace

```bash
git clone <this-repo-url>
cd ArcadeMatrix
```

Aucun `pio project init` n'est nécessaire - `platformio.ini` existe déjà à la racine du dépôt et définit les deux cartes prises en charge comme environnements de build séparés : `esp32dev` (ESP32 classique, 4MB flash) et `esp32s3_waveshare` (ESP32-S3, 32MB Flash + 16MB PSRAM (N32R16) optionnelle). Voir `docs/HARDWARE_FR.md` pour savoir lequel correspond à votre carte et connaître ses limites spécifiques de GPIO / résolution.

## 3. Compiler le firmware

```bash
# Build both environments (fastest way to sanity-check your changes):
pio run -e esp32dev -e esp32s3_waveshare

# Or just the one you actually own:
pio run -e esp32dev
```

Le premier build télécharge la toolchain Espressif ainsi que toutes les bibliothèques listées dans `lib_deps` de `platformio.ini` (pilote HUB75 DMA, AnimatedGIF, PNGdec, ESPAsyncWebServer, ArduinoJson, etc.) - cela peut prendre quelques minutes la première fois, puis c'est mis en cache dans `~/.platformio/`. Un build réussi affiche un résumé d'utilisation `RAM:` / `Flash:` et se termine par `[SUCCESS]`.

## 4. Le flasher sur votre carte

Branchez l'ESP32 / ESP32-S3 en USB, puis :

```bash
pio run -e esp32dev -t upload      # replace esp32dev with esp32s3_waveshare if that's your board
```

PlatformIO détecte automatiquement le port série dans la plupart des cas. S'il choisit le mauvais (par ex. si vous avez plusieurs périphériques USB-série connectés), indiquez-le explicitement :

```bash
pio device list                     # find the right port name
pio run -e esp32dev -t upload --upload-port /dev/ttyUSB0   # Linux/macOS example
pio run -e esp32dev -t upload --upload-port COM5           # Windows example
```

<a id="flashing-a-pre-built-release"></a>
### Flash d'une release précompilée

Si vous ne voulez pas compiler depuis les sources, téléchargez `ArcadeMatrix-esp32dev.zip` ou
`ArcadeMatrix-esp32s3_waveshare.zip` depuis la [dernière release](https://github.com/red77290/ArcadeMatrix/releases/latest)
à la place — `ArcadeMatrix-esp32s3_waveshare.zip` contient `firmware-esp32s3_waveshare.bin`, `bootloader-esp32s3_waveshare.bin`, `partitions-esp32s3_waveshare.bin` et `boot_app0.bin` pour la carte ESP32-S3 Waveshare. Flashez les quatre avec `esptool.py` aux offsets utilisés
par le partitionnement par défaut d'Arduino-ESP32 (les mêmes offsets que ceux utilisés par le Web Installer dans le navigateur -
voir `webinstaller/README_FR.md`) :

```bash
pip install esptool
esptool.py --chip esp32 --port /dev/ttyUSB0 write_flash   0x1000  bootloader-esp32dev.bin   0x8000  partitions-esp32dev.bin   0xE000  boot_app0.bin   0x10000 firmware-esp32dev.bin
```

Pour `esp32s3_waveshare`, utilisez `--chip esp32s3` et l'offset `0x0` pour le bootloader au lieu de `0x1000` (l'en-tête du bootloader ROM du S3 diffère) - voir le tableau des offsets de flash dans `webinstaller/README_FR.md` pour le détail complet.

## 5. Lire les logs série

Le firmware journalise la progression du boot, l'état du Wi-Fi, le résultat du montage de la carte SD, l'utilisation du heap ainsi que les erreurs / avertissements d'exécution sur le port série à `115200` bauds (voir `monitor_speed` dans `platformio.ini`) :

```bash
pio device monitor -e esp32dev -b 115200
```

Appuyez sur `Ctrl+C` pour quitter. Pour redémarrer la carte et voir les logs de démarrage, appuyez sur `Ctrl+T` suivi de `Ctrl+R` dans le moniteur. Combinez build + flash + monitor en une seule commande pour une boucle de dev rapide :

```bash
pio run -e esp32dev -t upload && pio device monitor -e esp32dev -b 115200
```

## 6. Préparer la carte SD

Le firmware nécessite une carte SD externe (câblée selon `docs/WIRING_FR.md`, chip-select sur GPIO 5 par
défaut - voir `SD_CS_PIN` dans `include/HardwareProfile.h`) pour :
- `/config/` — vos paramètres modulaires par domaine : `network.json` (Wi-Fi / MQTT / Showcase), `hardware.json` (dimensions matrice / driver), `system.json` (fuseau horaire / langue / mode nuit), `playlist.json` (rotation) et `instances/*.json` (modifiez `config/network.json` directement sur la carte avant le premier démarrage, ou pilotez tout via l'interface Web une fois le Wi-Fi actif).
- `/gifs/`, playlists d'assets `.gif` / `.raw` / `.png` (voir §4 de `docs/ARCHITECTURE_FR.md` pour les différences de format entre les trois).
- `/fighters_32/` ou `/fighters_64/` — feuilles de sprites `.fgt` dérivées de MUGEN : téléchargez les packs prêts à l'emploi **[`fighters_32_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_32_esp32.zip)** (32px / TATE) ou **[`fighters_64_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_64_esp32.zip)** (64px HD sur ESP32-S3) à décompresser directement à la racine de la carte SD, ou consultez `tools/mugen_extractor/README_FR.md` pour générer les vôtres.
- Facultatif : `/fonts/*.amf` — polices bitmap personnalisées chargeables depuis la SD (voir la section « Charger une police bitmap personnalisée depuis la SD » de `docs/DEVELOPER_FR.md` et `tools/bdf_to_amfont/`).

Les cartes formatées en **FAT32** ou **exFAT** sont supportées nativement via `SdFat`.

## 7. Exécuter la suite de tests

ArcadeMatrix propose à la fois des tests unitaires natifs rapides sur machine hôte et des suites embarquées PlatformIO :

### Tests Unitaires Natifs Hôte (Recommandé pendant le développement)
Compile et exécute instantanément les suites d'architecture (modèles Core, Triple-Buffer atomique, préemption de l'Arbiter, baselines de `CompatibilityEvaluator`, transitions bout-en-bout) sur votre machine (macOS / Linux) en moins d'une seconde, sans matériel physique :
```bash
python3 scripts/run_native_tests.py
```

### Suites de Tests Embarquées PlatformIO
```bash
# Vérification de compilation seule (identique à la CI GitHub Actions) :
pio test -e esp32dev --without-uploading --without-testing

# Flash et exécution sur une carte physique connectée en USB :
pio test -e esp32dev
```

## Dépannage

- **`pio: command not found`** après `pip install` : le répertoire des scripts Python n'est pas sur votre `PATH`. Utilisez plutôt l'extension VS Code, ou ajoutez à votre profil shell le chemin `bin` affiché par `pip show -f platformio`.
- **L'upload échoue / time out** : maintenez le bouton `BOOT` / `IO0` de la carte pendant le démarrage de l'upload (certaines cartes de développement ESP32 en ont besoin pour entrer dans le bootloader), ou baissez `upload_speed` dans `platformio.ini`.
- **Le build échoue avec une erreur de bibliothèque manquante** : supprimez `.pio/` puis relancez le build - un cache de bibliothèques corrompu est la cause la plus fréquente (`rm -rf .pio && pio run -e esp32dev`).
- **`sdWait Failed` / `sdSelectCard Failed` / `Check status failed` quelques fois juste au démarrage, puis le firmware continue normalement (Wi-Fi se connecte, l'heure NTP s'affiche correctement)** : c'est bénin - ce sont de simples tentatives internes du driver SD de l'ESP32 pendant son handshake d'initialisation (fréquent avec certaines cartes/marques SD à la vitesse de sondage par défaut), pas un vrai échec de montage. Si la SD échouait réellement, `setup()` afficherait `CRITICAL ERROR: SD Card Mount Failed!` et resterait bloqué indéfiniment (redémarrage via le watchdog toutes les ~30s) - il n'atteindrait jamais l'étape de connexion Wi-Fi. N'investiguez le câblage/l'alimentation que si vous voyez cette erreur critique précise, ou si les lectures/écritures SD continuent d'échouer bien après le démarrage (pas juste au tout début). Les erreurs `does not exist, no permits for creation` juste après sont normales/sans gravité au premier démarrage (ex. `fighters_32/index.txt` n'existe tout simplement pas tant que vous n'avez pas extrait des personnages MUGEN). Consultez le tableau « Câblage de la carte SD » de `docs/WIRING_FR.md` uniquement si vous câblez une carte neuve depuis zéro.
- **`AsyncTCP.cpp: begin(): failed to start task`** juste après la connexion Wi-Fi : FreeRTOS n'arrive pas à allouer une tâche pour la pile TCP asynchrone, presque toujours à cause d'un heap interne libre trop bas (les gros buffers DMA du HUB75 sur un ESP32 sans PSRAM peuvent en consommer l'essentiel). Vérifiez `ESP.getFreeHeap()` (affiché après l'init de la matrice) - s'il ne reste que quelques Ko, réduisez `mxconfig.min_refresh_rate`/la résolution du panneau, ou passez à un ESP32-S3 avec PSRAM pour les gros panneaux. Le serveur web peut démarrer partiellement malgré cet avertissement, mais attendez-vous à ce qu'il soit instable tant que le heap libre n'est pas résolu.
