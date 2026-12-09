# DMD Media Showcase & Synchronisation Consoles (Recalbox / Batocera / RetroPie / MiSTer FPGA)

🇬🇧 [English](FRONTEND_SYNC.md) | 🇫🇷 Français | 🇪🇸 [Español](FRONTEND_SYNC_ES.md)

## Sommaire

- [🎬 Découverte Média Clé en Main — Zéro Config (dmd_media_showcase)](#-découverte-média-clé-en-main--zéro-config-dmd_media_showcase)
- [🕹️ Synchronisation Recalbox, Batocera, RetroPie & MiSTer FPGA + Showcase en Jeu](#-synchronisation-recalbox-batocera-retropie--mister-fpga--showcase-en-jeu)

---

## 🎬 Découverte Média Clé en Main — Zéro Config ([dmd_media_showcase](https://github.com/red77290/dmd_media_showcase))
Les 4 moteurs Showcase (`retro_games`, `movie_showcase`, `series_showcase`, `anime_showcase`) s'appuient sur l'application compagnon **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** lancée sur une machine du réseau local (PC Windows, Mac, Linux, NAS ou Docker) pour diffuser sans répétition affiches RGB565, panoramas, synopsis traduits (`fr`, `en`, `es`, `de`, `it`) et vidéos à 30 FPS sans aucun fichier à préparer :
1. **0 config — lancez l'exécutable et ça tourne :** téléchargez **[la dernière release](https://github.com/red77290/dmd_media_showcase/releases/latest)** et exécutez directement **`dmd-media-showcase.exe`** (Windows `.zip`), **`DMD Media Showcase.app`** (macOS `.dmg`), `./start_showcase.sh` (Linux) ou le conteneur Docker. Clés API chiffrées et outils sont déjà inclus, et l'application s'annonce automatiquement sur `http://dmdmediashowcase.local:8890`.
2. **Activez le toggle sur le DMD :** dans l'onglet **Settings** de la Web UI d'ArcadeMatrix (`MQTT & API` -> **🎬 DMD Media Showcase**), l'URL `http://dmdmediashowcase.local:8890` est déjà pré-remplie (`showcase.enabled = false` par défaut). Passez **Activer DMD Media Showcase** sur **Activé**, enregistrez, et vérifiez le témoin **`🟢 Communication OK (v3.0.0)`**.
3. **Profitez & explorez l'appli Web si vous le souhaitez :** ajoutez `retro_games`, `movie_showcase`, `series_showcase` ou `anime_showcase` à votre rotation (`selfPaced = true`, exécutant la séquence complète Poster + Synopsis + Panorama + Clip Vidéo avant de passer au créneau suivant). Pour personnaliser le rendu (Studio de cartes & simulateur LED, tags systèmes/genres/décennies, recherche à la demande, sources) ou suivre le **monitoring** en direct, ouvrez simplement l'application Web sur `http://dmdmediashowcase.local:8890/`.

## 🕹️ Synchronisation Recalbox, Batocera, RetroPie & MiSTer FPGA + Showcase en Jeu

ArcadeMatrix se synchronise en temps réel avec vos consoles **Recalbox**, **Batocera** (`v33+` pour la navigation dans les menus), **RetroPie** et **MiSTer FPGA** (`DE10-Nano` / `DE25-Nano`, `/media/fat`) pour animer votre borne d'arcade ou gameroom :

### ✨ Fonctionnement Concret côté Utilisateur
1. **Navigation dans les Menus (`0 ms` — Marquee Instantané, Zéro Trafic Showcase)** : Lorsque vous parcourez vos systèmes et listes de jeux (EmulationStation ou l'OSD du MiSTer FPGA sur `_Arcade` `.mra`, `_Favorites` `.mgl` et `games/<Core>/`), ArcadeMatrix affiche instantanément le marquee Pixelcade local correspondant sans aucune latence et avec **`0` requête HTTP** vers Showcase.
2. **Lancement d'un Jeu (Showcase en Jeu Transparent)** :
   - Dès le lancement d'un jeu (y compris via **Zaparoo NFC** ou **MiSTer Remote**), le **marquee classique s'affiche immédiatement** (aucun écran noir ni message d'attente).
   - **Showcase en Jeu Offline (`0 ms`, Sans Serveur)** : Si vous avez exporté un pack Offline depuis l'onglet #7 de **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** sur votre carte SD (`/showcase/<system>/<rom>.gif`, ou `/showcase_tate/<system>/<rom>.gif` en TATE), `FrontendSync` joue directement le `.gif` `RGB888` 24 bits depuis la carte SD avec **`0` appel réseau** — même sans serveur Showcase allumé !
   - **Repli Serveur Live** : Sinon, si **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** est actif sur votre réseau et que l'option **Showcase en Jeu** est activée, Showcase prépare la présentation complète du jeu lancé sur un créneau isolé `{dmd_id}_sync` par double recherche (basename ROM / `<setname>` MRA `game` + `title` console en `fallback_query`, sans perturber la rotation autonome `retro_games`) — **Fiche Info Animée** + **Panoramas Jaquette/Marquee/Screenshots** + **Vidéo de Gameplay** — et prend la main en douceur dès que la Frame 0 est prête.
   - Choisissez le rythme d'affichage pendant votre partie :
     - **Lire une fois puis garder le Marquee** : joue la présentation Showcase une fois, puis laisse le marquee fixe du jeu affiché.
     - **Alterner Marquee & Showcase** : alterne entre la séquence Showcase et une pause configurable sur le marquee classique (ex. `45s`).
     - **Boucler le Showcase en continu** : répète la séquence Showcase tant que le jeu tourne.
3. **Retour au Menu (Reprise Instantanée & Arrêt Automatique des Conversions Serveur)** : Quitter le jeu (`browsing`/`stopped`) coupe immédiatement la vidéo en cours, redonne la main aux marquees de menu en `0 ms` et envoie automatiquement `DELETE /api/v1/clients/{sync_id}/queue` pour vider la file et stopper net tout processus de conversion actif sur le serveur (`dmd_show_converter`, `ffmpeg`, `yt-dlp`).
4. **Spécificités MiSTer FPGA (Zéro Usure MicroSD, High-Scores `.nvm` en Direct & `MiSTer_SAM`)** :
   - Installation propre dans le dossier caché `/media/fat/Scripts/.arcadematrix/` (avec entrée OSD optionnelle `Scripts/arcadematrix_sync.sh`), activation chirurgicale de `log_file_entry=1` dans `/media/fat/MiSTer.ini` sans toucher à vos réglages vidéo/cores, et démarrage dans `/media/fat/linux/user-startup.sh` aux côtés de `tty2oled`, `Zaparoo` ou `MiSTer_SAM` (survit à `update_all`).
   - Surveillance `inotify` sur `/tmp` en RAM + cache mémoire répertoire/`.mra` (**`0` lecture MicroSD répétée** pendant le défilement OSD), célébration des nouveaux records Top 3 **en direct** dès que `Main_MiSTer` sauvegarde `/media/fat/config/nvram/<MRA>.nvm` (ou `/media/fat/saves/NEOGEO/*.sav`) à l'ouverture de l'OSD, support RetroAchievements `odelot/Main_MiSTer` (`retroachievements.cfg` en lecture seule + API Web), et bascule automatique des démos `MiSTer_SAM` en `"browsing"` (`0` transcodage vidéo parasite).
5. **Partage Automatique du Broker MQTT (Zéro Réinstallation & Gain de RAM)** :
   - Les scripts installés sur la console ne stockent désormais **que l'adresse IP du DMD** (`DMD_HOST`) et demandent dynamiquement au DMD quel broker MQTT utiliser.
   - Lorsque **Utiliser le Broker MQTT Showcase si actif** est coché et que Showcase est allumé, l'ESP32 bascule automatiquement sur le broker MQTT de Showcase et coupe son propre broker interne pour libérer de précieux Ko de RAM — puis repasse tout seul sur son broker interne si Showcase est éteint. **Vous n'avez jamais besoin de réinstaller les scripts sur Recalbox, Batocera, RetroPie ou MiSTer FPGA !**
6. **Cache Persistant Instantané & Purge en 1 Clic** :
   - En activant le **Cache Persistant des Conversions On-Demand** sur Showcase (si vous disposez d'espace disque), chaque jeu déjà lancé est conservé par `(Système + Jeu + Résolution + Style de Carte)` : les lancements suivants démarrent **instantanément** sans recherche ni reconversion.
   - Envie de rafraîchir le style de vos fiches ? Cliquez simplement sur **🗑️ Vider le Cache Showcase** directement depuis ArcadeMatrix (`Système -> MQTT & API -> 🎮 FrontendSync`) pour purger les conversions en un clic.

### 🚀 Tutoriel d'Activation Pas à Pas
1. **Installer le script sur la console (une seule fois)** :
   - Téléchargez et décompressez **[`ArcadeMatrix-tools.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)** sur votre PC/Mac (sans télécharger le code source), puis lancez `recalbox_daemon/install.sh` (Linux/macOS) ou `recalbox_daemon/install.ps1` (Windows) — ou via SSH avec `rpi_emulationstation_base_os_setup.sh` — choisissez `Auto-Detect` (ou `5) MiSTer FPGA`, SSH par défaut `root` / `1`) en renseignant **uniquement l'IP de votre ArcadeMatrix** (voir [`tools/recalbox_daemon/README_FR.md`](../tools/recalbox_daemon/README_FR.md)).
2. **Activer FrontendSync sur ArcadeMatrix** :
   - Ouvrez la Web UI ArcadeMatrix -> **Système** -> **MQTT & API** -> **🎮 FrontendSync**.
   - Passez **Activer MQTT** sur **Activé** (laissez `127.0.0.1` pour utiliser le broker intégré en mode autonome).
3. **Activer le Showcase en Jeu (Optionnel — Requiert DMD Media Showcase)** :
   - Dans **🎬 DMD Media Showcase**, activez le serveur Showcase et vérifiez le témoin **`🟢 Communication OK`**.
   - Revenez dans **🎮 FrontendSync**, puis activez **Utiliser le Broker MQTT Showcase si actif (libère la RAM)** et **Showcase en Jeu (Carte + Vidéo Gameplay)**.
4. **Personnaliser le Cycle et le Style de Fiche** :
   - Choisissez votre **Cycle en Jeu** (`Une seule fois`, `Alterner Marquee & Showcase` + durée de pause marquee, ou `Boucle continue`).
   - Dans **Style de la Carte**, choisissez **Hériter du profil DMD sur Showcase Studio** (pour réutiliser le visuel réglé dans le Studio de Showcase) ou **Personnalisé sur le DMD** pour configurer directement la mise en page (`Classic Split`, `Badge Header`, `Full Art`, `Minimal`), le thème (`Tinted`, `Neon Border`, `Poster Wash`), la vitesse du synopsis, les panoramas, la durée/FPS/cadrage vidéo et le boost couleurs depuis le DMD.
   - Cliquez sur **Enregistrer les paramètres MQTT** — lancez un jeu sur votre console et profitez !
