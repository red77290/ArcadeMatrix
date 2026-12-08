# Prérequis Matériels & Matrice de Capacités

[English](HARDWARE.md) | 🇫🇷 Français | 🇪🇸 [Español](HARDWARE_ES.md)

## Sommaire

- [1. Profils de Cartes Supportés](#1-profils-de-cartes-supportés)
- [2. Matrice de Disponibilité des Moteurs](#2-matrice-de-disponibilité-des-moteurs)
- [3. Alimentation Électrique](#3-alimentation-électrique)
- [4. Compatibilité Universelle des Moteurs : Auto Depth & Auto Buffer](#4-compatibilité-universelle-des-moteurs--auto-depth--auto-buffer)
- [5. Compatibilité Matérielle Détaillée & Préfetch TLS](#5-compatibilité-matérielle-détaillée--préfetch-tls)

---

## 1. Profils de Cartes Supportés

ArcadeMatrix prend en charge trois cibles firmware réparties sur deux paliers de capacités matérielles :

### 1.1 ESP32 Standard (`esp32dev`)
- **Microcontrôleur** : ESP32 double cœur classique (NodeMCU, ESP32 Dev Module).
- **RAM** : ~320 Ko de SRAM interne (sans PSRAM).
- **Stockage** : Carte SD en SPI (VSPI : `CS=5, SCK=18, MISO=19, MOSI=23`).
- **Résolution Matrice** : Jusqu'à 128x32 ou 64x64.
- **Audio / Capteur** : Modules optionnels externes INMP441 / SHTC3.

### 1.2 ESP32-S3 Générique N16R8 / N8R8 (`esp32s3_n16r8`)
- **Microcontrôleur** : ESP32-S3 double cœur avec **Flash Quad SPI** (`8 Mo` ou `16 Mo`, `QIO`) + **PSRAM Octale** (`8 Mo`, `OPI`) — ex. `ESP32-S3-DevKitC-1-N16R8` ou `N8R8`.
- **Détection Mémoire Dynamique** : Détecte automatiquement la taille réelle de la Flash (`8 Mo` / `16 Mo` / `32 Mo`) et de la PSRAM au démarrage.
- **Stockage** : `SD_MMC` 1-bit rapide (`CLK=1`, `CMD/MOSI=44` [sérigraphié **`RX`** sur les cartes DevKitC-1], `D0/MISO=17` ; tirer `DAT3/CS` au `3.3V` via une résistance de `10kΩ`).
- **Résolution Matrice** : Jusqu'à 256x64 (double tampon DMA SPIRAM supporté).

### 1.3 Waveshare ESP32-S3 Matrix Board (`esp32s3_waveshare`)
- **Microcontrôleur** : ESP32-S3 double cœur (`N32R16V`) avec **32 Mo Flash Octale (`OPI`)** + **16 Mo PSRAM Octale (`OPI`)**.
- **Stockage** : `SD_MMC` 1-bit rapide (`D0=17, CMD=44, CLK=1`).
- **Périphériques intégrés** : Codec audio I2S ES7210 + microphone numérique, DAC ES8311, capteur température/humidité SHTC3.
- **Résolution Matrice** : Jusqu'à 256x64 (double tampon DMA SPIRAM supporté).

### 1.4 Brochage ESP32-S3 (`esp32s3_n16r8` & `esp32s3_waveshare`)

| Sous-système | Signal (SD_MMC / Label Adaptateur SPI) | GPIO ESP32-S3 | Notes |
|---|---|---|---|
| **Matrice HUB75** | `R1, G1, B1` | `GPIO 4, 5, 6` | Données RGB moitié supérieure |
| **Matrice HUB75** | `R2, G2, B2` | `GPIO 7, 15, 16` | Données RGB moitié inférieure |
| **Matrice HUB75** | `A, B, C, D, E` | `GPIO 18, 8, 3, 42, 9` | Adressage lignes (`E` requis pour panneaux 64 lignes) |
| **Matrice HUB75** | `LAT, OE, CLK` | `GPIO 40, 2, 41` | Latch, Output Enable, Horloge pixel |
| **MicroSD (SD_MMC 1-bit)** | `CLK` (`CLK` / `SCK`) | `GPIO 1` | Horloge matérielle SDMMC |
| **MicroSD (SD_MMC 1-bit)** | `CMD` (**`MOSI`** sur adaptateurs SPI) | `GPIO 44` (**`RX`** sur DevKitC-1) | Commande / Réponse (pull-up `10kΩ` vers `3.3V`) |
| **MicroSD (SD_MMC 1-bit)** | `DAT0 / D0` (**`MISO`** sur adaptateurs SPI) | `GPIO 17` | Ligne de données 0 (pull-up `10kΩ` vers `3.3V`) |
| **MicroSD (SD_MMC 1-bit)** | `DAT3 / CS` (**`CS`** sur adaptateurs SPI) | `3.3V` | Tirer au `3.3V` via résistance `10kΩ` (ou laisser non connecté si l'adaptateur 3.3V possède déjà ses pull-ups `10kΩ`) |
| **Bus I2C** | `SDA, SCL` | `GPIO 47, 48` | Capteurs optionnels `SHTC3` (`0x70`), `QMI8658` (`0x6B`), `MPU6050` (`0x68`) |
| **Audio I2S** | `MCLK, BCLK, WS, DIN, DOUT` | `GPIO 12, 43 (`TX`), 38, 39, 21` | ES7210/ES8311 intégrés ou Micro/DAC I2S externe |

---

## 2. Matrice de Disponibilité des Moteurs

| Moteur / Fonction | ID Canonique | ESP32 Standard (Sans PSRAM) | Waveshare ESP32-S3 (16Mo PSRAM) | Prérequis (`EngineRequirements`) |
|---|---|---|---|---|
| **Horloge** (36 Thèmes) | `clock` | ✅ Actif | ✅ Actif | Aucun |
| **Date** | `date` | ✅ Actif | ✅ Actif | Aucun |
| **Météo** | `weather` | ✅ Actif | ✅ Actif | `needsNetwork=true` |
| **Lecteur GIF** | `gifs` | ✅ Actif (Streaming SD) | ✅ Actif (Buffer PSRAM) | `needsSd=true` |
| **Ticker Crypto** | `crypto` | ✅ Actif (Profondeur 4-bit dynamique + préchargement) | ✅ Actif (8-bit + Cache) | `needsNetwork=true`, `needsTls=true` |
| **Ticker Bourse** | `stock` | ✅ Actif (Profondeur 4-bit dynamique + préchargement) | ✅ Actif (8-bit + Cache) | `needsNetwork=true`, `needsTls=true` |
| **Visualiseur Audio** | `audiovisualizer` | ⚠️ Actif si micro I2S détecté | ✅ Actif (ES7210 intégré) | `needsAudio=true` |
| **Sonomètre Décibel** | `decibelMeter` | ⚠️ Actif si micro I2S détecté | ✅ Actif (ES7210 intégré) | `needsAudio=true` |
| **Température & Humidité** | `temp` | ⚠️ Actif si SHTC3 détecté | ✅ Actif (SHTC3 intégré) | `needsTempSensor=true` |
| **Message Personnalisé** | `message` | ✅ Actif | ✅ Actif | Aucun |
| **Google Cast / Nest** | `google_cast` | ✅ Actif | ✅ Actif | `needsNetwork=true` |
| **Lecteur Spotify** | `spotify` | ✅ Actif (Profondeur 4-bit dynamique) | ✅ Actif | `needsNetwork=true`, `needsTls=true` |
| **Moniteur Système** | `system_info` | ✅ Actif | ✅ Actif | Aucun |
| **Lecteur Musical Universel** | `music_player` | 🚫 Désactivé (*Requiert PSRAM & Sortie Audio*) | ✅ Actif | `needsPsram=true`, `needsAudioOutput=true` |
| **Dashboard Multi-Widgets** | `dashboard` | ✅ Actif (Profondeur 4-bit dynamique + préchargement) | ✅ Actif | Aucun (Réseau/Capteur optionnels) |
| **Ticker GNews Live** | `gnews` | ✅ Actif (Profondeur 4-bit dynamique + cache SD) | ✅ Actif | `needsNetwork=true`, `needsTls=true` |
| **Marquee Arcade** | `marquee` | ✅ Actif | ✅ Actif | Aucun |
| **Données MQTT** | `mqttdata` | ✅ Actif (Jusqu'à 4 pages) | ✅ Actif (Jusqu'à 6 pages) | `needsNetwork=true` |
| **Overlay Fighter** *(Transversal)* | `fighter` *(overlay)* | ✅ Actif (Mode 32px) | ✅ Actif (Mode 64px) | `needsSd=true` |

---

## 3. Alimentation Électrique
- **Matrice LED RGB** : Panneaux HUB75 / HUB75E (P2, P2.5, P3, P4, P5).
- **Alimentation 5V dédiée** : Une matrice 64x32 peut consommer jusqu'à 4A à pleine luminosité blanche. **Alimentez toujours la matrice directement depuis l'alimentation 5V, et JAMAIS via la broche 5V de l'ESP32.**

---

## 4. Compatibilité Universelle des Moteurs : Auto Depth & Auto Buffer

ArcadeMatrix intègre un pipeline d'exécution ultra-optimisé avec gestion intelligente de la mémoire vive, permettant aux 22 moteurs (y compris les plus gourmands comme `AnimatedGIF`, `Stock`, `Crypto`, `MUGEN` et les 4 moteurs `Media Showcase` de streaming vidéo) de tourner sans compromis sur **ESP32 classique (sans PSRAM)** comme sur **ESP32-S3 (16 Mo de PSRAM)** :

- **🎨 Auto Color Depth (`dynamic_color_depth`)** :
  - **Couleurs 8 Bits Riches par Défaut** : Horloges, combats MUGEN, visualiseurs, messages et marquees s'affichent avec la qualité maximale en 8 bits (jusqu'à 256 niveaux de luminosité par composante RVB).
  - **Récupération Dynamique de la Sandbox Mémoire** : Lorsque les moteurs réseau (`stock`, `crypto`, `weather`, `gnews`) doivent télécharger des flux HTTPS, le contrôleur HUB75 DMA bascule temporairement en 4 bits sous extinction matérielle (blanking OE). Cela libère instantanément **16 à 24 Ko de RAM DMA contiguë**, garantissant l'espace nécessaire aux certificats TLS et aux volumineux flux JSON sans fragmentation du heap.
  - **Transitions Instantanées à 0 ms** : Dès que les cotations, prix cryptos et graphiques sont valides en cache (`needsTlsFetch() == false`), la descente en 4 bits est court-circuitée. Stock et Crypto s'activent immédiatement en **qualité 8 bits intégrale avec 0 ms de latence (zéro coupure d'écran)**.

- **⚡ Pipeline de Buffering Automatique (`render_pipeline: auto`)** :
  - **Accélération PSRAM** : Sur ESP32-S3, alloue un canvas 16 bits en PSRAM avec double buffer DMA (`canvas_double`) pour une fluidité absolue à 60 FPS sans tearing.
  - **Sanctuaire DMA en SRAM1** : Sur ESP32 classique, le canvas hors-écran de 8 Ko est pré-alloué dès le boot en **SRAM1** (mémoire interne dédiée au CPU) avant le démarrage du Wi-Fi et du serveur Web. Cela préserve **8 192 octets de mémoire contiguë DMA dans la SRAM2**, évitant la saturation.
  - **Simple Buffer DMA sans Tearing** : Utilise le processeur de transfert par rafale `Hub75BulkEncoder` pour synchroniser l'écriture des trames, éliminant tout déchirement d'image même en simple buffer DMA.

---

## 5. Compatibilité Matérielle Détaillée & Préfetch TLS

| Moteur / Fonctionnalité | Catégorie | ESP32-S3 (Carte Waveshare) | ESP32 Classique (DevKit / `esp32dev`) | Prérequis Matériel / Réseau |
| :--- | :--- | :---: | :---: | :--- |
| **Horloge & Watch Faces (`clock`)** | `info` | 🟢 60 FPS | 🟢 60 FPS | Polices bitmap dynamiques, thèmes rétro/arcade |
| **Animations GIFs (`gifs`)** | `media` | 🟢 Fullspeed 60 FPS | 🟢 Fullspeed 60 FPS | Carte Micro-SD (orientations Yoko / Tate) |
| **Combat M.U.G.E.N (`fighter` overlay)** | `arcade` | 🟢 60 FPS | 🟢 60 FPS | Carte Micro-SD (streaming sprites RGB565) |
| **Tableau de Bord Desk Deck (`dashboard`)** | `info` | 🟢 10 FPS | 🟢 10 FPS | Wi-Fi (Horloge multi-widgets, météo & marchés) |
| **Crypto en Temps Réel (`crypto`)** | `finance` | 🟢 10 FPS (8 bits) | 🟢 10 FPS (8 bits en cache) | Wi-Fi, HTTPS/TLS (Binance, CoinGecko) |
| **Bourse & Graphiques Sparklines (`stock`)** | `finance` | 🟢 10 FPS (8 bits) | 🟢 10 FPS (8 bits en cache) | Wi-Fi, HTTPS/TLS (Yahoo Finance) |
| **Actualités en Direct (`gnews`)** | `news` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi, HTTPS/TLS (API GNews) |
| **Agenda Connecté (`agenda`)** | `info` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi, HTTPS/TLS, Micro-SD (`.ics` / `webcal://` Google, iCloud, Outlook, Proton) |
| **Météo en Direct (`weather`)** | `info` | 🟢 10 FPS | 🟢 10 FPS | Wi-Fi (OpenWeatherMap, Open-Meteo) |
| **Date & Calendrier (`date`)** | `info` | 🟢 30 FPS | 🟢 30 FPS | Heure système locale & fond sprite optionnel |
| **Défilement de Texte (`message`)** | `text` | 🟢 60 FPS | 🟢 60 FPS | Scroller textuel sous-pixel à 60 FPS |
| **Télémétrie Système (`system_info`)** | `system` | 🟢 10 FPS | 🟢 10 FPS | Jauges temps réel CPU, RAM, Temp & Uptime |
| **Marquee Rétro Gameroom (`marquee`)** | `arcade` | 🟢 60 FPS | 🟢 60 FPS | MQTT / Batocera / Recalbox / RetroPie |
| **Retro Games Showcase (`retro_games`)** | `arcade` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi + Requiert **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** sur le réseau local |
| **Movie Showcase (`movie_showcase`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi + Requiert **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** sur le réseau local |
| **Series Showcase (`series_showcase`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi + Requiert **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** sur le réseau local |
| **Anime Showcase (`anime_showcase`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi + Requiert **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** sur le réseau local |
| **Spotify Now Playing (`spotify`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi, HTTPS/TLS, API Web Spotify |
| **Affichage Google Cast (`google_cast`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi, découverte locale mDNS |
| **WebRadio Autonome (`music_player`)** | `media` | 🟢 30 FPS (DAC I2S) | ❌ Incompatible | DAC ES8311 & PSRAM requis |
| **Spectre Audio FFT (`audiovisualizer`)** | `audio` | 🟢 60 FPS (Micro I2S) | ❌ Incompatible | Double micro ES7210 requis |
| **Sonomètre SPL / Décibels (`decibelMeter`)** | `audio` | 🟢 30 FPS (Micro I2S) | ❌ Incompatible | Double micro ES7210 requis |
| **Capteur Climat Intérieur (`temp`)** | `sensor` | 🟢 30 FPS (I2C SHTC3) | ❌ Incompatible | Capteur température/humidité SHTC3 requis |
| **Home Assistant & Données MQTT (`mqttdata`)** | `info` | 🟢 30 FPS | 🟢 30 FPS | Broker MQTT / Blueprints Home Assistant |

👉 *Pour l'analyse technique exhaustive (budgets FPS, RAM interne et DMA), consultez la [Matrice de Compatibilité des Moteurs](ENGINE_COMPATIBILITY_MATRIX.md).*

> [!NOTE]
> ### 💡 Compatibilité Totale TLS sur ESP32 Classique (`esp32dev`) & Préfetch de Transition
> L'ESP32 standard (WROOM-32 sans PSRAM) est désormais **totalement compatible** avec les moteurs connectés HTTPS/TLS (`crypto`, `stock`, `gnews`, `weather`) grâce à un **bac à sable mémoire à libération DMA** :
> 1. **Pourquoi une pause d'environ 1 seconde lors de la première rotation ?** Sur ESP32 classique, le balayage physique de l'écran HUB75 DMA et le handshake cryptographique mbedTLS ne peuvent pas coexister en même temps en raison des limites de mémoire SRAM interne contiguë (~45 Ko requis par mbedTLS). Lors du basculement vers un moteur TLS, le firmware relâche temporairement le framebuffer DMA, ouvrant une **fenêtre mémoire propre de 89 Ko** pour pré-télécharger en lot tous les cours, graphiques et icônes en keep-alive HTTP/1.1 en ~700 ms avant de reconfigurer l'écran.
> 2. **Rotations Suivantes Instantanées :** Ce préfetch de transition n'a lieu **qu'une seule fois** lors de la première rotation ! Pour toutes les rotations suivantes tant que le cache est frais (durée configurable depuis l'UI, ex: 10 à 15 minutes), le moteur affiche instantanément les cours et courbes depuis la RAM à **pleine profondeur 8 bits, sans aucun délai de transition ni trafic réseau**.
> 3. **Rafraîchissement Automatique :** À l'expiration du cache, le moteur effectue un rafraîchissement transparent lors de la rotation suivante et réinitialise le cycle.

> [!NOTE]
> **Détection Matérielle Dynamique & Dégradation Douce :** Tous les capteurs matériels (Gyroscope `QMI8658`, Microphone `ES7210`, DAC `ES8311`, Capteur de température `SHTC3`) sont sondés dynamiquement au démarrage sur le bus I2C/I2S. Si un composant est absent de votre carte, la fonctionnalité est **automatiquement désactivée sans aucun plantage**, avec repli sur le pilotage manuel via l'interface Web.

- **Carte ESP32-S3 Waveshare RGB Matrix (`esp32s3_waveshare`)** : **100% compatible avec toutes les fonctionnalités.** Fortement recommandée. Indispensable pour les grands panneaux **256x64**, le streaming audio WebRadio, l'auto-rotation gyroscopique, et exploite les capteurs matériels intégrés (Décibelmètre, Température, DAC HP) directement.
- **ESP32 Classique (WROOM-32 / `esp32dev`)** : Processeur double cœur Tensilica Xtensa LX6 @ 240MHz. Supporte pleinement les animations, l'interface Web, MUGEN et désormais tous les moteurs cloud HTTPS/TLS (`crypto`, `stock`, `gnews`, `weather`) pour les matrices **128x32 / 64x32**. Les capteurs physiques audio/température sont absents des DevKits standards sauf câblage externe.

---
