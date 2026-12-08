# Structure de la Carte SD, Médias & Personnalisation (GIFs, MUGEN, Polices)

🇬🇧 [English](MEDIA_AND_CUSTOMIZATION.md) | 🇫🇷 Français | 🇪🇸 [Español](MEDIA_AND_CUSTOMIZATION_ES.md)

## Sommaire

- [Structure de la carte SD](#structure-de-la-carte-sd)
- [Configuration (`config/`)](#configuration-config)
- [Extraction des sprites MUGEN (script `mugen_extractor.py`)](#extraction-des-sprites-mugen-script-mugen_extractorpy)
- [Playlists GIF (Découverte Automatique)](#playlists-gif-découverte-automatique)
- [Polices personnalisées (conversion BDF → AMF)](#polices-personnalisées-conversion-bdf--amf)

---

## Structure de la carte SD
Formatez votre carte SD en **FAT32** ou **exFAT**. Votre carte SD doit ressembler à ceci :
```
SD:/
  ├─ config/
  │   ├─ network.json     <- Wi-Fi (ssid/password), MQTT & Showcase
  │   ├─ hardware.json    <- Taille des dalles (width/height/chainLength), couleur & driver
  │   ├─ system.json      <- Fuseau horaire, langue, mode nuit & auth API
  │   ├─ playlist.json    <- Ordre et durées de rotation au repos
  │   └─ instances/       <- Réglages de chaque moteur (*.json)
  ├─ gifs/
  │   └─ mario.gif
  ├─ fighters_32/
  │   ├─ backgrounds/
  │   │   └─ stage1.raw
  │   └─ ryu/
  │       ├─ idle.fgt
  │       └─ attack.fgt
  └─ fighters_64/
      └─ (même structure pour les panneaux de 64px de haut)
```
*Remarque : le dossier `www/` n'est plus nécessaire sur la carte SD, car l'interface Web est désormais directement intégrée au firmware ESP32 ! Si vous migrez depuis la v3 avec un ancien `config.json` à la racine, il est automatiquement converti vers `config/` au démarrage.*

## Configuration (`config/`)
Le dossier `config/` situé à la racine de votre carte SD répartit les réglages par domaine : `config/network.json` (identifiants Wi-Fi, MQTT, Showcase), `config/hardware.json` (taille de la matrice, profondeur de couleur, driver), `config/system.json` (fuseau horaire, langue, mode nuit), `config/playlist.json` (ordre de rotation au repos) et `config/instances/*.json` (configurations des moteurs).
Ouvrez les fichiers fournis dans le dossier `release/sdCard/config/` (ou consultez `CONFIGURATION_FR.md`) pour voir toutes les valeurs possibles.

## Extraction des sprites MUGEN (script `mugen_extractor.py`)
Pour afficher des combattants dans le module `SPRITES`, l'ESP32 attend des fichiers bruts `.fgt`. Comme l'ESP32 n'est pas assez puissant pour décoder nativement les formats complexes de personnages MUGEN, nous fournissons à la fois des **packs carte SD prêts à l'emploi** et un script Python sur mesure pour convertir vos propres personnages avec boîtes englobantes et sol virtuel.

> 💡 **Packs Prêts à l'Emploi (Sans Python) :** Téléchargez **[⬇️ `fighters_32_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_32_esp32.zip)** (`64×32`, `128×32` & TATE vertical) ou **[⬇️ `fighters_64_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_64_esp32.zip)** (`128×64` & `256×64` HD sur ESP32-S3 PSRAM) et décompressez-les directement à la racine de votre carte SD (`SD:/fighters_32/` ou `SD:/fighters_64/`).

### Comment utiliser l'extracteur :
1. Assurez-vous d'avoir Python 3 installé avec la bibliothèque `Pillow` (`pip install Pillow`), ou lancez simplement `mugen_extractor/start_extractor.sh`/`.bat` qui s'en charge automatiquement pour vous.
2. Téléchargez et décompressez **[`ArcadeMatrix-tools.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)**, puis ouvrez le dossier `mugen_extractor/` (ou `tools/mugen_extractor/` depuis le code source).
3. Lancez le script en pointant `--src` vers votre dossier MUGEN `chars/` :
   ```bash
   python mugen_extractor.py --src /Chemin/Vers/Vos/Personnages/Mugen/chars --dest ./fighters_32
   # Ou avec un facteur d'échelle personnalisé (ex: --scale 0.5 pour diviser par 2 la taille des sprites et économiser 75% de RAM) :
   python mugen_extractor.py --src /Chemin/Vers/Vos/Personnages/Mugen/chars --dest ./fighters_64 --scale 0.5
   ```
4. Le script génère les fichiers `.fgt` ainsi qu'un manifeste `index.txt`/`index.json` dans le dossier `--dest`. Lancez-le deux fois (avec `--dest ./fighters_32` puis `--dest ./fighters_64`) si vous voulez des assets pour les deux tailles de matrice.
5. Copiez le dossier `fighters_32/` ou `fighters_64/` obtenu sur votre carte SD.

Pour tous les détails, consultez la documentation dans `tools/mugen_extractor/README_FR.md`.

### Arrière-plans des sprites
Les combattants et le module Date peuvent afficher un décor d'arène en plaçant un fichier image brut (par ex. `stage1.raw`) dans `SD:/fighters_32/backgrounds/` et en le sélectionnant via l'option `bg_sprite` de votre instance `date` dans `config/instances/date_main.json` (ou depuis la Web UI) :
```json
{
  "instance_id": "date_main",
  "engine_id": "date",
  "config": {
    "bg_sprite": "stage1.raw"
  }
}
```

## Playlists GIF (Découverte Automatique)
Le firmware ESP32 scanne désormais dynamiquement votre carte SD et le dossier `/gifs/` à la volée. Vous n'avez plus besoin d'exécuter de scripts d'indexation ni de maintenir de fichier `playlists.json` !

> [!TIP]
> **Gestionnaire de Fichiers & Uploader Web (Sans retirer la carte SD !) :**
> Vous pouvez désormais téléverser, gérer, renommer et supprimer vos dossiers de playlists GIF directement depuis votre navigateur grâce à la carte **GIF File Manager** de la Web UI avec support natif Horizontal / Vertical et réindexation automatique en arrière-plan — réalisé par [@TooncesToo](https://github.com/TooncesToo) !

1. Organisez simplement vos GIF dans des sous-dossiers sous `gifs/` sur votre carte SD, par ex. `gifs/mario/`, `gifs/sonic/`.
2. L'interface Web les détectera automatiquement comme des playlists sélectionnables.
3. Les fichiers `.gif` isolés placés directement à la racine de `gifs/` sont toujours joués par défaut.

## Polices personnalisées (conversion BDF → AMF)
L'Horloge, la Date et le message défilant peuvent utiliser des polices bitmap personnalisées chargées depuis la carte SD à la place des ~6 polices compilées dans le firmware, en utilisant les mêmes polices `.bdf` qu'`ArcadeMatrix_RPi` fournit déjà. L'ESP32 n'a cependant aucun parseur BDF embarqué, elles doivent donc d'abord être converties au format compact `.amf`.

1. Copiez votre/vos police(s) `.bdf` dans le dossier `fonts/` de votre carte SD.
2. Lancez le convertisseur en lot (inclus dans [`ArcadeMatrix-tools.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)) :
   ```bash
   python3 font_conversion/generate_fonts.py /Volumes/SDCARD   # passez la racine SD ou son dossier fonts/
   ```
   (Aucune dépendance externe requise. Python standard uniquement — ou convertissez un fichier unique avec `python3 bdf_to_amfont/bdf_to_amfont.py entree.bdf sortie.amf`.)
3. Cela convertit chaque `.bdf` en un `.amf` de même nom, sur place. Les polices résultantes apparaissent immédiatement dans la page Settings de l'interface Web (menus déroulants "Font" Horloge/Date) - sans redémarrage nécessaire.

Pour tous les détails, consultez `tools/font_conversion/README_FR.md` et `tools/bdf_to_amfont/README_FR.md`.
