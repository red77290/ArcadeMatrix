# ArcadeMatrix (ESP32 / ESP32-S3)

🇬🇧 [English](README.md) | 🇫🇷 Français | 🇪🇸 [Español](README_ES.md)

[![Portail Web & Flash 1-Clic](https://img.shields.io/badge/Portail%20Web-Flash%201--Clic%20%26%20Guide-00E5FF?style=for-the-badge&logo=googlechrome&logoColor=black)](https://red77290.github.io/ArcadeMatrix/)
[![Communauté Telegram](https://img.shields.io/badge/Telegram-Communaut%C3%A9-2CA5E0?style=for-the-badge&logo=telegram&logoColor=white)](https://t.me/+DrSdAO8UMUViNmE0)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-Soutenir-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/red1l)

📺 **Démo Vidéo :** https://youtu.be/2sA5wLVozRQ?si=T1gn6MYDwpq2-54c

Firmware open source pour **ESP32 et ESP32-S3** pilotant des matrices LED RGB **HUB75** (`64×32` jusqu'à `256×64` HD) à 60 FPS : horloges rétro pixel-art, GIFs, combats MUGEN, météo, bourse/crypto, Spotify, marquees Recalbox/Batocera et vitrine multimédia.

> [!IMPORTANT]
> ### 🚀 Première utilisation ? Commencez sur le Portail Web ArcadeMatrix
> Tout pour démarrer sans logiciel à installer est réuni sur la page dédiée :
>
> 👉 **[🌐 Ouvrir le Portail Web (`red77290.github.io/ArcadeMatrix`)](https://red77290.github.io/ArcadeMatrix/)** — **Flash USB en 1 clic** (Chrome/Edge) · **Guide Débutant illustré** · **Changelog Visuel** · **Stats Flotte**
>
> 👉 **[📖 Lire le Guide Débutant Complet (`docs/BEGINNER_GUIDE_FR.md`)](docs/BEGINNER_GUIDE_FR.md)** — Choix de la carte (Mortaca / BenFactory / Waveshare / DIY), schémas en couleur, dalles `P2–P5` et dimensionnement alimentation `5V`.

---

## Sommaire

- [Démarrage rapide (3 étapes)](#démarrage-rapide-3-étapes)
- [Téléchargements directs](#téléchargements-directs)
- [Moteurs intégrés et horloges rétro](#moteurs-intégrés-et-horloges-rétro)
- [Écosystème optionnel](#écosystème-optionnel)
- [Index de la documentation](#index-de-la-documentation)
- [Remerciements, soutien et licence](#remerciements-soutien-et-licence)

---

## Démarrage rapide (3 étapes)

1. **Préparer la carte MicroSD (`FAT32`)** : décompressez [`ArcadeMatrix-sdcard.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-sdcard.zip) à la racine de la carte SD, puis ouvrez **`config/network.json`** pour renseigner votre **Wi-Fi `2.4 GHz`** (`ssid` et `password`) — ou laissez-le vide pour configurer le Wi-Fi au premier démarrage via le point d'accès intégré **`ArcadeMatrix`** (mot de passe **`12345678`** → `http://192.168.4.1`).
2. **Flasher la carte en 1 clic** : branchez l'ESP32 en USB et utilisez le **[Portail Web Installer](https://red77290.github.io/ArcadeMatrix/)** :

| Version Firmware | Carte Compatible | Résolution Max | Bouton Web Installer |
| :--- | :--- | :---: | :--- |
| **ESP32 Classique (`esp32dev`)** | ESP32 DevKit V1 30 broches (Mortaca, BenFactory ou DIY) | `128×32` | **`Standard ESP32`** |
| **ESP32-S3 Générique (`esp32s3_n16r8`)** | ESP32-S3-DevKitC-1 44 broches DIY (8 Mo PSRAM) | `256×64` HD | **`ESP32-S3 (N16R8 / N8R8)`** |
| **Waveshare ESP32-S3 (`esp32s3_waveshare`)** | Waveshare ESP32-S3-RGB-Matrix tout-en-un (`N32R16V`) | `256×64` HD | **`Waveshare ESP32-S3 (N32R16V)`** |

3. **Alimenter en `5V` et piloter** : insérez la MicroSD, alimentez la dalle en **`5V`** (jamais `12V`), puis ouvrez **`http://arcadematrix.local`** (ou l'IP affichée au démarrage — ou `http://192.168.4.1` sur le Wi-Fi `ArcadeMatrix` si non pré-configuré) depuis votre téléphone ou PC.

---

## Téléchargements directs

- **[⬇️ Dernière Release (firmwares précompilés)](https://github.com/red77290/ArcadeMatrix/releases/latest)** — archives `esp32dev`, `esp32s3_n16r8` et `esp32s3_waveshare` pour flash manuel (`esptool.py`).
- **[⬇️ Kit Carte SD (`ArcadeMatrix-sdcard.zip`)](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-sdcard.zip)** — arborescence `config/`, dossiers GIFs/MUGEN et fichiers prêts à copier.
- **[⬇️ Outils Compagnons (`ArcadeMatrix-tools.zip`)](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)** — scripts Recalbox/Batocera/RetroPie/MiSTer FPGA, sync Pixelcade, extracteur MUGEN, convertisseur de polices `BDF → AMF` et blueprints Home Assistant (sans télécharger le code source).

---

## Moteurs intégrés et horloges rétro

### Aperçu des horloges rétro-gaming

| Metal Slug *(S3)* | Castlevania | Super Mario Bros | Pac-Man |
| :---: | :---: | :---: | :---: |
| ![Metal Slug](docs/assets/clocks/poster_metal_slug.png) | ![Castlevania](docs/assets/clocks/poster_castlevania.png) | ![Super Mario Bros](docs/assets/clocks/poster_super_mario.png) | ![Pac-Man](docs/assets/clocks/poster_pacman.png) |

👉 **[Voir la galerie complète des 10 horloges rétro et les exclusivités ESP32-S3 (`docs/CLOCKS_GALLERY_FR.md`)](docs/CLOCKS_GALLERY_FR.md)**

### Catalogue des moteurs

| Moteur / ID | Simulation Matérielle | Description & Fonctionnalités Clés |
| :--- | :---: | :--- |
| **Desk Master Dashboard**<br>`dashboard` | <img src="docs/assets/engines/engine_dashboard.png" width="240" alt="Moteur Dashboard"> | Horloge de bureau complète avec cadran analogique pixel-art, balayage fluide de trotteuse, horloges mondiales, climat intérieur SHTC3, et bandeau ticker live cryptos Binance & actions Yahoo Finance. |
| **Horloge Rétro Gaming**<br>`clock` | <img src="docs/assets/engines/engine_clock.png" width="240" alt="Horloge Rétro"><br><br>[👉 **Voir la galerie des 10+ horloges rétro ➔**](docs/CLOCKS_GALLERY_FR.md) | Collection exclusive d'horloges animées d'arcade et de consoles rétro (Metal Slug, Castlevania, Mario, Mega Man, Sonic, Pokédex, Pac-Man, Tetris, Horloge Mondiale, Pluie Matrix...) avec sprites 100 % authentiques au pixel près. |
| **WebRadio & Lecteur Musical**<br>`music_player` | <img src="docs/assets/engines/engine_music.png" width="240" alt="Moteur Musique"> | Streaming audio autonome avec décodage MP3 linéaire temps réel (`minimp3`), sortie audio DAC I2S Everest ES8311, pochettes d'albums et visualiseur audio dynamique 64 bandes. |
| **Spotify Now Playing**<br>`spotify` | <img src="docs/assets/engines/engine_spotify.png" width="240" alt="Moteur Spotify"> | Affichage en direct du morceau en cours avec pochette d'album en couleur, défilement artiste/titre, mini barres d'égaliseur animées et barre de progression. |
| **Google Cast & Nest**<br>`google_cast` | <img src="docs/assets/engines/engine_googlecast.png" width="240" alt="Moteur Google Cast"> | Découverte automatique mDNS des enceintes Google Home / Nest Audio avec affichage des pochettes, volume et progression de lecture en streaming. |
| **Ticker & Graphique Crypto**<br>`crypto` | <img src="docs/assets/engines/engine_crypto.png" width="240" alt="Moteur Crypto"> | Cotations en direct Binance / CoinGecko, badge de variation sur 24h et courbes sparklines historiques en temps réel avec cache TTL intelligent. |
| **Ticker Bourse & Actions**<br>`stock` | <img src="docs/assets/engines/engine_stock.png" width="240" alt="Moteur Bourse"> | Cotations en temps réel Yahoo Finance, badges de variation 1D % et graphiques d'aires sparkline intrajournaliers pour actions et ETF NASDAQ/S&P. |
| **Météo Dynamique**<br>`weather` | <img src="docs/assets/engines/engine_weather.png" width="240" alt="Moteur Météo"> | Conditions extérieures en direct, températures max/min, humidité, vent et icônes rétro animées via OpenWeatherMap & Open-Meteo. |
| **Capteur Climat Intérieur**<br>`temp` | <img src="docs/assets/engines/engine_temp.png" width="240" alt="Moteur Température"> | Température intérieure (°C/°F) et humidité relative en temps réel via le capteur I2C intégré SHTC3 avec indicateurs dynamiques de confort. |
| **Sonomètre Décibelmètre**<br>`decibelMeter` | <img src="docs/assets/engines/engine_decibel.png" width="240" alt="Moteur Décibels"> | Surveillance calibrée du niveau sonore ambiant en dB SPL avec smileys arcade réactifs, jauge supérieure style barre de vie VS fighting et VU-mètre segmenté. |
| **HUD Télémétrie Système**<br>`system_info` | <img src="docs/assets/engines/engine_sysinfo.png" width="240" alt="Moteur SysInfo"> | Moniteur double colonne en temps réel de l'utilisation CPU (%), RAM (%), température matérielle du SoC (°C/°F) et Uptime avec jauges colorées. |
| **Ticker Actualités en Direct**<br>`gnews` | <img src="docs/assets/engines/engine_gnews.png" width="240" alt="Moteur GNews"> | Derniers grands titres en temps réel avec badges de catégories (`[TECH]`, `[MONDE]`, `[ÉCO]`), balise clignotante de direct et bandeau défilant fluide à 60 FPS. |
| **Home Assistant & MQTT**<br>`mqttdata` | <img src="docs/assets/engines/engine_mqttdata.png" width="240" alt="Moteur MQTT Data"> | Tableaux de bord Home Assistant, valeurs de capteurs, graphiques historiques sur 24h et météo locale diffusés via MQTT avec blueprints prêts à l'emploi. |
| **Visualiseur Audio**<br>`audiovisualizer` | <img src="docs/assets/engines/engine_visualizer.png" width="240" alt="Moteur Visualiseur"> | Barres de spectre 32 bandes en dégradé arc-en-ciel avec points de crête (peak hold), formes d'ondes oscilloscope et modes audio-réactifs radiaux. |
| **Lecteur GIF Animés**<br>`gifs` | <img src="docs/assets/engines/engine_gif.png" width="240" alt="Moteur GIF"> | Lecture fluide à 60 FPS d'animations rétro et de playlists sur carte SD avec accélération DMA canvas zéro-copie. |
| **Bandeau Défilant Marquee**<br>`message` | <img src="docs/assets/engines/engine_message.png" width="240" alt="Moteur Message"> | Enseignes matricielles personnalisables avec typographie ambrée lumineuse, multiples directions de défilement et déclencheurs API REST. |
| **Marquee Borne d'Arcade**<br>`marquee` | <img src="docs/assets/engines/engine_marquee.png" width="240" alt="Moteur Marquee"> | Affichage des marquees de jeux d'arcade officiels via intégration Pixelcade pour configurations Batocera, Recalbox, RetroPie et MiSTer FPGA. |
| **Retro Games Showcase**<br>`retro_games` | <img src="docs/assets/engines/engine_retrogames.png" width="240" alt="Moteur Retro Games Showcase"> | Diffuse les jaquettes d'arcade et consoles rétro, badges métadonnées, synopsis traduits et vidéos de gameplay RGB565 à 30 FPS.<br>✨ **Via l'app compagnon [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** sur le réseau local (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, lancez et ça tourne). |
| **Movie Showcase**<br>`movie_showcase` | <img src="docs/assets/engines/engine_movieshowcase.png" width="240" alt="Moteur Movie Showcase"> | Vitrine cinéma diffusant les affiches de films TMDB/TVDB, notes, synopsis traduits et bandes-annonces vidéo RGB565 à 30 FPS.<br>✨ **Via l'app compagnon [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** sur le réseau local (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, lancez et ça tourne). |
| **Series Showcase**<br>`series_showcase` | <img src="docs/assets/engines/engine_seriesshowcase.png" width="240" alt="Moteur Series Showcase"> | Vitrine séries TV affichant les posters, année de sortie, notes, synopsis traduits et bandes-annonces vidéo RGB565 à 30 FPS.<br>✨ **Via l'app compagnon [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** sur le réseau local (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, lancez et ça tourne). |
| **Anime Showcase**<br>`anime_showcase` | <img src="docs/assets/engines/engine_animeshowcase.png" width="240" alt="Moteur Anime Showcase"> | Vitrine animes & mangas propulsée par AniList/Jikan/Kitsu avec affiches, synopsis traduits et extraits vidéo RGB565 à 30 FPS.<br>✨ **Via l'app compagnon [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** sur le réseau local (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, lancez et ça tourne). |
| **Calendrier & Date**<br>`date` | <img src="docs/assets/engines/engine_date.png" width="240" alt="Moteur Date"> | Grande date au style arcade avec ombres portées 3D Capcom/Nintendo, support multilingue (FR, EN, ES) et synchronisation NTP/RTC DS3231. |
| **Agenda Connecté (iCal / .ics)**<br>`agenda` | <img src="docs/assets/engines/engine_agenda.png" width="240" alt="Moteur Agenda"> | Synchronisation double calendrier RFC 5545 `.ics` / `webcal://` (Google, Apple iCloud, Outlook, Nextcloud, Proton) avec cache binaire persistant sur carte SD (`agenda_<id>.bin`), icônes pixel-art contextuelles, alertes imminentes et mode chill `FREE PLAY` avec Metool endormi. |
| **High Scores & RetroAchievements**<br>`sync_celebration` | <img src="docs/assets/engines/engine_sync_celebration.png" width="240" alt="Moteur Sync Celebration"> | Podiums de records d'arcade `Hall of Fame`, barres d'XP `RetroAchievements` style RPG et célébrations préemptives à 60 FPS (`Priorité 55`) avec feux d'artifice `Q8.8` et caméo de héros lors d'un trophée débloqué ou d'un record Top 3 sur Recalbox, Batocera, RetroPie ou MiSTer FPGA. |
| **Enseigne Arcade Vintage (`VSG1`)**<br>`sign` | **Vectoriel 60 FPS & Néon/Fibre 3D** | Moteur vectoriel temps réel `VSG1` bi-mode (rotation multi-instances + studio dédié `🪧 Enseignes` en préemption DMD priorité maximale `Priorité 95`) reproduisant les enseignes mythiques de salles d'arcade et d'éditeurs (Sega, Nintendo, Mikado, Taito, Cave, Capcom, SNK, PlayStation, Xbox...) avec extrusion 3D monolithique (`spin360`, `gimbal`, `cube4`), roues dichroïques à fibres optiques, néon gaz à starter ballast et synchro catalogue GitHub en 1 clic.<br>✨ **Créez et exportez vos propres enseignes `.vsg` sur [ArcadeMatrix Sign Studio](https://red77290.github.io/arcadematrix_sign_studio/)**. |

> [!NOTE]
> **Avertissement sur le rendu matériel :** Les captures d'écran, visuels d'aperçu des moteurs et posters d'horloges présentés dans cette documentation sont des simulations logicielles haute fidélité destinées à illustrer la mise en page, les animations et la disposition des éléments. Le rendu visuel réel sur un panneau LED HUB75 physique peut légèrement différer selon le pas de masque (pitch), le filtre diffuseur acrylique, la luminosité des LEDs et l'éclairage ambiant.


---

## Écosystème optionnel

- **🪧 [ArcadeMatrix Sign Studio](https://github.com/red77290/arcadematrix_sign_studio)** : studio web de création d'enseignes vectorielles SVG → `VSG1` et simulateur de physique lumineuse 60 FPS ([ouvrir le studio en ligne](https://red77290.github.io/arcadematrix_sign_studio/)) avec synchronisation directe en 1 clic sur ESP32, ESP32-S3 et Raspberry Pi.
- **🎬 [DMD Media Showcase](https://github.com/red77290/dmd_media_showcase)** : application compagnon zéro-config (`.exe`, `.dmg`, Linux, Docker) pour diffuser en direct (ou exporter sur SD en mode offline) jeux rétro, films, séries et animes sans répétition.
- **🕹️ Recalbox, Batocera (`v33+`), RetroPie & MiSTer FPGA** : marquees Pixelcade instantanés (`0 ms`), Showcase en jeu (en ligne ou hors-ligne sur SD) et célébrations High Scores / RetroAchievements — **[Guide complet (`docs/FRONTEND_SYNC_FR.md`)](docs/FRONTEND_SYNC_FR.md)**.
- **🏠 Home Assistant** : affichage de capteurs, courbes 24h et météo via MQTT avec blueprints prêts à l'emploi — **[Guide Home Assistant (`docs/HOME_ASSISTANT_FR.md`)](docs/HOME_ASSISTANT_FR.md)**.

---

## Index de la documentation

| Ce que vous cherchez | Documentation |
| :--- | :--- |
| **Choisir sa carte, ses dalles `P2–P5`, son alim `5V` et démarrer** | [Guide Débutant Complet (`docs/BEGINNER_GUIDE_FR.md`)](docs/BEGINNER_GUIDE_FR.md) |
| **Flasher en 1 clic, voir le changelog ou les stats de la flotte** | [Portail Web ArcadeMatrix](https://red77290.github.io/ArcadeMatrix/) · [Guide hors-ligne (`webinstaller/README_FR.md`)](webinstaller/README_FR.md) |
| **Voir les 10 horloges rétro et les exclusivités ESP32-S3** | [Galerie des Horloges (`docs/CLOCKS_GALLERY_FR.md`)](docs/CLOCKS_GALLERY_FR.md) |
| **Ajouter des GIFs, combattants MUGEN, fonds ou polices `.amf`** | [Carte SD, Médias & Personnalisation (`docs/MEDIA_AND_CUSTOMIZATION_FR.md`)](docs/MEDIA_AND_CUSTOMIZATION_FR.md) |
| **Relier Recalbox / Batocera / RetroPie / MiSTer FPGA et DMD Media Showcase** | [Showcase & Synchronisation Consoles (`docs/FRONTEND_SYNC_FR.md`)](docs/FRONTEND_SYNC_FR.md) |
| **Connecter Home Assistant (MQTT & blueprints)** | [Guide Home Assistant (`docs/HOME_ASSISTANT_FR.md`)](docs/HOME_ASSISTANT_FR.md) · [Contrat MQTT (`docs/MQTT_DATA_CONTRACT_FR.md`)](docs/MQTT_DATA_CONTRACT_FR.md) |
| **Référence complète de `config/` (JSON)** | [Guide de Configuration (`docs/CONFIGURATION_FR.md`)](docs/CONFIGURATION_FR.md) |
| **Compatibilité ESP32 vs ESP32-S3, brochages, Auto Depth & TLS** | [Matériel & Compatibilité (`docs/HARDWARE_FR.md`)](docs/HARDWARE_FR.md) · [Câblage (`docs/WIRING_FR.md`)](docs/WIRING_FR.md) · [Matrice auto-générée (`docs/ENGINE_COMPATIBILITY_MATRIX.md`)](docs/ENGINE_COMPATIBILITY_MATRIX.md) |
| **Compiler le firmware avec PlatformIO et consulter les logs** | [Premiers Pas Développeur (`docs/GETTING_STARTED_FR.md`)](docs/GETTING_STARTED_FR.md) · [QuickStart (`docs/QUICKSTART_FR.md`)](docs/QUICKSTART_FR.md) |
| **Architecture interne, modèle mémoire, API REST et contribuer** | [Architecture (`docs/ARCHITECTURE_FR.md`)](docs/ARCHITECTURE_FR.md) · [Mémoire (`docs/MEMORY_MODEL_FR.md`)](docs/MEMORY_MODEL_FR.md) · [Optimisations (`docs/MEMORY_OPTIMIZATIONS_FR.md`)](docs/MEMORY_OPTIMIZATIONS_FR.md) · [Guide Dev (`docs/DEVELOPER_FR.md`)](docs/DEVELOPER_FR.md) · [OpenAPI (`docs/openapi.yaml`)](docs/openapi.yaml) · [Contribuer (`CONTRIBUTING_FR.md`)](CONTRIBUTING_FR.md) |

---

## Remerciements, soutien et licence

### Remerciements

Un immense merci à la communauté open source et aux créateurs des formidables bibliothèques qui font tourner ce projet :
- **[ESP32-HUB75-MatrixPanel-DMA](https://github.com/mrfaptastic/ESP32-HUB75-MatrixPanel-DMA)** par mrfaptastic
- **[AnimatedGIF](https://github.com/bitbank2/AnimatedGIF)** & **[PNGdec](https://github.com/bitbank2/PNGdec)** par bitbank2
- **[ESPAsyncWebServer](https://github.com/mathieucarbou/ESPAsyncWebServer)** par mathieucarbou
- **[ArduinoJson](https://github.com/bblanchon/ArduinoJson)** par bblanchon
- **[PicoMQTT](https://github.com/mlesniew/PicoMQTT)** par mlesniew
- **[Adafruit GFX](https://github.com/adafruit/Adafruit-GFX-Library)** par Adafruit
- **[SdFat](https://github.com/greiman/SdFat)** par greiman
- **[Clockwise](https://github.com/jnthas/clockwise)** par Jonathas Amaral Barbosa (@jnthas) pour les designs d'horloges pixel art et assets rétro Clockwise (Mario, Pokédex, World Map, Words).
- **[@TooncesToo](https://github.com/TooncesToo)** pour le développement du moteur Home Assistant & Données MQTT avec blueprints prêts à l'emploi, l'API de bibliothèque GIF réseau, le téléversement multi-fichiers, le gestionnaire de fichiers Web UI avec support double orientation sur ESP32 et Raspberry Pi, les optimisations des cadrans d'horloge et ses contributions majeures au projet.

Un grand merci à la **RPiTeam** pour le super pack de 600 GIFs !

### Soutenir le projet

[![Ko-fi](https://img.shields.io/badge/Ko--fi-M'offrir%20un%20caf%C3%A9-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/red1l)

Si vous appréciez ce projet et souhaitez apporter votre soutien, vous pouvez [m'offrir un café sur Ko-fi](https://ko-fi.com/red1l). C'est entièrement volontaire, sans condition ni rien attendre en retour — simplement un geste sympa qui fait plaisir et aide aux tests sur du nouveau matériel !

### Licence
Ce projet est publié sous la **[PolyForm Noncommercial License 1.0.0](LICENSE)**.

**En résumé :** vous êtes libre d'utiliser, modifier et partager ce projet pour tout usage non-commercial (usage personnel, projet hobbyiste, recherche, éducation, organismes publics/à but non lucratif) - voir le fichier [LICENSE](LICENSE) complet pour les termes exacts. **Tout usage commercial (vente d'unités assemblées, de kits, ou de produits/services dérivés) nécessite une licence séparée - contactez [Red1L](https://github.com/red77290) pour discuter des conditions commerciales.**
