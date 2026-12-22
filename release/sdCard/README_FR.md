# ArcadeMatrix - Exemple de carte SD

🇬🇧 [English](README.md) | 🇫🇷 Français | 🇪🇸 [Español](README_ES.md)

Ce dossier est un point de départ prêt à l'emploi pour votre carte SD : copiez son contenu à la
racine d'une carte SD formatée en **FAT32**, renseignez éventuellement vos identifiants Wi-Fi dans `config/network.json` (ou laissez-les vides pour configurer le Wi-Fi au premier démarrage via le Wi-Fi intégré `ArcadeMatrix` / mot de passe `12345678` sur `http://192.168.4.1`, et ajustez la taille de vos dalles dans `config/hardware.json` si nécessaire), et c'est prêt à démarrer.

```
sdCard/
  ├─ config/                <- réglages modulaires par domaine (v4.0+)
  │    ├─ hardware.json     <- dimensions de matrice, profondeur de couleur, driver, pins
  │    ├─ system.json       <- fuseau horaire, mode nuit, luminosité, langue
  │    ├─ network.json      <- identifiants Wi-Fi (ssid/password) et paramètres MQTT/Showcase
  │    ├─ playlist.json     <- séquence de rotation des moteurs et durées
  │    └─ instances/        <- configurations individuelles d'instances (*.json)
  ├─ gifs/                  <- exemple de manifeste de playlist GIF (voir gif_indexation/ ci-dessous)
  ├─ gifs_tate/             <- bibliothèque verticale (Tate) (ex. échantillon 32x128 pour panneaux pivotés)
  ├─ fighters_32/           <- exemple d'export de sprites MUGEN pour matrices de 32px de haut
  ├─ fighters_64/           <- exemple d'export de sprites MUGEN pour matrices de 64px de haut
  ├─ fonts/                 <- polices bitmap personnalisées
  └─ gif_indexation/        <- outil côté PC, PAS nécessaire sur la carte SD elle-même (voir ci-dessous)
```

## Sommaire

- [Packs de Combattants Prêts à l'Emploi (`fighters_32_esp32.zip` & `fighters_64_esp32.zip`)](#packs-de-combattants-prêts-à-lemploi-fighters_32_esp32zip--fighters_64_esp32zip)
- [À propos de `gif_indexation/`](#à-propos-de-gif_indexation)

---

## Packs de Combattants Prêts à l'Emploi (`fighters_32_esp32.zip` & `fighters_64_esp32.zip`)
Pour garder `ArcadeMatrix-sdcard.zip` léger, des packs optionnels de sprites MUGEN pré-extraits (`.fgt` + `index.txt` / `index.json`) sont disponibles en téléchargement séparé — décompressez-les directement à la racine de votre carte SD (`SD:/fighters_32/` ou `SD:/fighters_64/`), sans installer Python :
- **[⬇️ Télécharger `fighters_32_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_32_esp32.zip)** — pour dalles **32px de haut** (`64×32`, `128×32`) & panneaux verticaux **TATE** (`32×128`, `64×128`) sur ESP32 Standard & ESP32-S3.
- **[⬇️ Télécharger `fighters_64_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_64_esp32.zip)** — pour dalles **64px HD** (`128×64`, `256×64`) sur ESP32-S3 (avec PSRAM).

## À propos de `gif_indexation/`
Ce sous-dossier est une copie de confort de `tools/gif_indexation/` du dépôt principal - les
scripts qui régénèrent `gifs/playlists.json` après ajout/suppression de dossiers de GIF. **Ils
s'exécutent sur votre ordinateur (macOS/Linux/Windows), pas sur l'ESP32**, donc vous n'avez pas
strictement besoin de copier ce sous-dossier sur la carte SD - il est fourni ici uniquement pour
que vous ayez tout dans un seul téléchargement sans avoir à cloner le dépôt complet. Voir
`gif_indexation/README_FR.md` pour l'utilisation.

---
*Pour le guide de mise en place complet, consultez `docs/GETTING_STARTED_FR.md` du dépôt principal.*
