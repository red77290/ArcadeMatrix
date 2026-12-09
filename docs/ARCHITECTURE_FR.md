🇬🇧 [English](ARCHITECTURE.md) | 🇫🇷 Français | 🇪🇸 [Español](ARCHITECTURE_ES.md)

# Vue d'Ensemble de l'Architecture (ESP32 — C++ / FreeRTOS)

Ce document est la référence **exhaustive et approfondie** de l'architecture ArcadeMatrix sur ESP32 & ESP32-S3 (développé en **C++** avec **FreeRTOS**). Il détaille la philosophie de conception, le contrat `IEngine`, le registre d'auto-découverte `EngineRegistry` & `EngineRegistrar`, le cycle de vie "Lazy-Once", le pipeline de configuration auto-réparateur (`ConfigSanitizer`), l'interface WebUI dynamique pilotée par schéma, le `DisplayArbiter`, le compositeur d'overlay transverse (`OverlayManager` pour MUGEN Fighter), le modèle de threading double cœur, et les sous-systèmes autonomes Audio et Gyroscope.

> Si vous souhaitez **ajouter** un moteur ou un champ de configuration, lisez [DEVELOPER.md](DEVELOPER_FR.md). Ce document explique le **pourquoi** et le **comment** du système.

---

## Table des Matières

1. [Philosophie : Contraintes Embarquées & Zéro Churn Mémoire](#1-philosophie--contraintes-embarquées--zéro-churn-mémoire)
2. [Cartographie des Composants de Haut Niveau](#2-cartographie-des-composants-de-haut-niveau)
3. [Le Contrat Moteur (Modèle `IEngine`)](#3-le-contrat-moteur-modèle-iengine)
4. [Auto-Découverte : Registry, Registrar, Handlers & Gating](#4-auto-découverte--registry-registrar-handlers--gating)
5. [Cycle de Vie d'Instance "Lazy-Once"](#5-cycle-de-vie-dinstance-lazy-once)
6. [Modèle de Configuration : `/config/` → Instances](#6-modèle-de-configuration--config--instances)
7. [Auto-Réparation : Le `ConfigSanitizer`](#7-auto-réparation--le-configsanitizer)
8. [Propagation & Rechargement à Chaud sans Reboot](#8-propagation--rechargement-à-chaud-sans-reboot)
9. [WebUI Dynamique & Endpoints d'Options](#9-webui-dynamique--endpoints-doptions)
10. [Architecture d'Internationalisation (i18n) & Source Unique](#10-architecture-dinternationalisation-i18n--source-unique)
11. [Couche d'Abstraction Matérielle (`HardwareHAL`) & Gating](#11-couche-dabstraction-matérielle-hardwarehal--gating)
12. [L'Arbitre d'Affichage & Runtime d'Affichage (`DisplayArbiter`, `DisplayRuntime`)](#12-larbitre-daffichage--runtime-daffichage-displayarbiter-displayruntime)
13. [Configuration Lock-Free SRSW Prouvée Formellement (`ConfigSnapshot`)](#13-configuration-lock-free-srsw-prouvée-formellement-configsnapshot)
14. [Le Compositeur d'Overlay Transverse (`OverlayManager`)](#14-le-compositeur-doverlay-transverse-overlaymanager)
15. [Exécution Double-Cœur & Isolation FreeRTOS](#15-exécution-double-cœur--isolation-freertos)
16. [Sous-Système Audio Autonome (`AudioHub` & `AudioOutputHAL`)](#16-sous-système-audio-autonome-audiohub--audiooutputhal)
17. [Orientation Gyroscopique (`GyroHAL` & `DisplayOrientationManager`)](#17-orientation-gyroscopique-gyrohal--displayorientationmanager)
18. [Surface API REST HTTP](#18-surface-api-rest-http)
19. [Métadonnées de Build & Télémétrie](#19-métadonnées-de-build--télémétrie)
20. [Architecture Multi-Résolutions & Géométrie Déclarative](#20-architecture-multi-résolutions--géométrie-déclarative)
21. [Contrat de Propriété & Frontières du Plan de Contrôle](#21-contrat-de-propriété--frontières-du-plan-de-contrôle)
22. [Architecture de Validation & Framework de Test](#22-architecture-de-validation--framework-de-test)
23. [Surface de Rendu, Suivi d'État Dirty & Invariants Mémoire](#23-surface-de-rendu-suivi-détat-dirty--invariants-mémoire)
24. [Pipeline de Présentation Dynamique & Architecture d'Optimisation Mémoire](#24-pipeline-de-présentation-dynamique--architecture-doptimisation-mémoire)
25. [Architecture de Streaming & Résilience DMD Media Showcase V3.1](#25-architecture-de-streaming--résilience-dmd-media-showcase-v31)

---

## 1. Philosophie : Contraintes Embarquées & Zéro Churn Mémoire

L'ESP32 standard dispose d'environ 320 Ko de SRAM interne (et jusqu'à 8 Mo de PSRAM sur ESP32-S3). Le driver LED matrix HUB75 consomme une part importante de mémoire DMA et exige une cadence d'horloge très stable pour éviter tout scintillement.

Pour garantir un affichage fluide à 60 FPS sans fragmentation :
- **Allouer une seule fois, muter sur place :** Les buffers et tableaux d'animation sont créés dans `initialize()` et réutilisés à chaque frame.
- **Cycle de Vie "Lazy-Once" :** Un moteur n'est instancié que lorsque son instance configurée est affichée pour la première fois, puis conservé en mémoire pendant toute la durée d'exécution.
- **Isolation des Cœurs :** Le Cœur 1 est dédié au rendu graphique temps réel (`DisplayArbiter`, `IEngine::render()`, `OverlayManager`, DMA), tandis que le Cœur 0 gère le réseau, `AsyncWebServer`, mDNS, les décodeurs audio et les capteurs.
- **Les fonctionnalités transverses sont des Overlays, PAS des Engines :** MUGEN Fighter vit dans `OverlayManager`, préservant la pureté de `EngineRegistry`.

---

## 2. Cartographie des Composants de Haut Niveau

```mermaid
flowchart TD
    subgraph Boot["Démarrage (Cœur 1)"]
        MAIN["main.cpp (setup)"] --> HAL["HardwareHAL.begin() (Sondes I2C & I2S)"]
        HAL --> CFG["ConfigLoader::load() + ConfigSanitizer::sanitize()"]
        CFG --> REG["EngineRegistrar::registerAll()"]
        REG --> RM["RotationManager::begin()"]
        RM --> ARB["DisplayArbiter"]
    end

    subgraph Core0["Cœur 0 : Réseau & Services"]
        WS["AsyncWebServer (Port 80)"]
        WS --> API["API REST (/api/v1/*, /api/engines, /api/instances)"]
        API --> SAN["ConfigSanitizer"]
        SAN --> SAVE["ModularConfigManager (/config/*.json)"]
        SAVE --> WSC["WorkingSetCache (Cache RAM Flyweight)"]
        MDNS["Répondeur mDNS"]
        AH["AudioHub (Arbitre Audio Arrière-Plan)"]
        AH --> AHAL["AudioOutputHAL (DAC I2S TX)"]
    end

    subgraph Core1["Cœur 1 : Boucle de Rendu (FreeRTOS)"]
        LOOP["main.cpp (loop)"] --> ARB_EVAL["DisplayArbiter::evaluate()"]
        ARB_EVAL --> RM_LOOP["RotationManager::loop() (Lazy-Once)"]
        RM_LOOP --> ENG["IEngine Actif (update + render)"]
        ENG --> SURFACE["IDrawingSurface (DirectDma / CanvasBuffered)"]
        RM_LOOP --> OV["OverlayManager::render() (Passe Fighter)"]
        OV --> SURFACE
        SURFACE --> PRESENT["present() (Hub75BulkEncoder / FastBlit)"]
        PRESENT --> DMA["Sortie DMA vers LEDs HUB75"]
    end

    API -.->|"actionMutex queue (RECREATE_INSTANCE / NOTIFY_CONFIG)"| RM
    SAVE -.->|"ConfigLoader rechargement à chaud"| RM_LOOP
```

---

## 3. Le Contrat Moteur (Modèle `IEngine`)

Chaque moteur implémente l'interface `IEngine` (`include/core/EngineContract.h`) :

```mermaid
classDiagram
    class IEngine {
        <<interface>>
        +initialize(context, config) EngineError*
        +activate()*
        +update(context)*
        +render(context)*
        +deactivate()*
        +onConfigChanged(config)
        +isFinished() bool
        +isRealtime() bool
        +setRotationBudget(budget)
        +selfPaced() bool
    }

    class EngineDescriptor {
        +EngineMetadata metadata
        +EngineCapabilities capabilities
        +EngineRequirements requirements
        +ConfigSchema schema
        +EngineFactory factory
    }

    class EngineMetadata {
        +String id
        +String name
        +String category
        +String version
    }

    class EngineCapabilities {
        +bool supports_128x32
        +bool supports_256x64
        +bool realtime
        +bool interruptible
        +bool selfPaced
        +bool allowsOverlay
    }

    class EngineRequirements {
        +bool needsPsram
        +bool needsAudio
        +bool needsTempSensor
        +bool needsGyroscope
        +bool needsNetwork
        +bool needsSd
    }

    class ConfigSchema {
        +vector~ConfigField~ fields
    }

    class ConfigField {
        +String id
        +ConfigType type
        +String label
        +String description
        +String default_value
        +bool required
        +String min_val
        +String max_val
        +String step
        +String unit
        +String options_endpoint
        +bool is_multiselect
        +String visible_when
        +ValidationPolicy validation_policy
    }

    EngineDescriptor *-- EngineMetadata
    EngineDescriptor *-- EngineCapabilities
    EngineDescriptor *-- EngineRequirements
    EngineDescriptor *-- ConfigSchema
    ConfigSchema *-- ConfigField
```

---

## 4. Auto-Découverte : Registry, Registrar, Handlers & Gating

1. Chaque moteur encapsule ses métadonnées, son schéma `ConfigSchema`, ses prérequis matériels `EngineRequirements` et sa factory dans un `IEngineDescriptorHandler`.
2. Au démarrage, `EngineRegistrar::registerAll()` délègue le filtrage de faisabilité à `CompatibilityEvaluator` (`src/core/CompatibilityEvaluator.h`), qui évalue `hardwareHAL.capabilities()` et la géométrie active.
3. Seuls les moteurs supportés sont activés dans `EngineRegistry`. Les moteurs non compatibles sont enregistrés avec `available: false` et un motif explicatif pour l'interface WebUI.

### Modèle Canonique de Compatibilité (Source Unique de Vérité)

ArcadeMatrix V4 interdit formellement la duplication d'algorithmes de compatibilité entre langages. Le module C++ `CompatibilityEvaluator` constitue l'**unique autorité source de vérité** :

```mermaid
flowchart TD
    EVAL["C++ CompatibilityEvaluator (Autorité Canonique Unique)"]
    EVAL -->|"Évaluation Dynamique Core 0"| ESP["WebServerAPI ESP32 (/api/engines)"]
    EVAL -->|"Exécution Native Hôte (macOS / Linux)"| CLI["Binaire matrix_generator"]
    ESP -->|"Double Filtrage (UI + Gating)"| UI["Catalogue WebUI (data/index.html)"]
    CLI -->|"Artefact JSON"| PY["scripts/generate_engine_matrix.py"]
    PY -->|"Génération & Validation CI (--check)"| DOC["docs/ENGINE_COMPATIBILITY_MATRIX.md"]
```

- **Filtrage Niveau 1 (Catalogue WebUI & ReferenceCapability) :** Le catalogue (`/api/engines`) évalue les moteurs en `EvaluationMode::ReferenceCapability` contre le profil de référence statique `ReferenceMemoryProfile` (qualification au repos). Cela garantit l'invariance totale du catalogue, immunisé contre la pression mémoire volatile du Core 1 (ex. décodage de GIFs). Les moteurs incompatibles apparaissent grisés avec un badge inactif `🚫 Incompatible : <motif>` et des infobulles détaillées.
- **Filtrage Niveau 2 (Sécurité Runtime sur Pipeline Demandé) :** Les endpoints `POST /api/rotation` et `POST /api/instances` évaluent les moteurs contre le *pipeline cible demandé* (`targetPipeline`) et non le pipeline actif, en mode `ReferenceCapability` pour éliminer tout verrou mortel lors des transitions depuis des moteurs lourds vers les moteurs de base.
- **Validation CI Continue :** Tout ajout ou modification de moteur impose la mise à jour de `test/native/tools/matrix_generator.cpp` et l'exécution de `scripts/generate_engine_matrix.py`. La conformité de [docs/ENGINE_COMPATIBILITY_MATRIX.md](ENGINE_COMPATIBILITY_MATRIX.md) est vérifiée en CI par `scripts/validate_docs.py`.

### Concurrence HTTP Déclarative & Protection contre la Famine de Sockets LwIP

La pile réseau (LwIP sur Core 0) partage la DRAM interne avec les périphériques matériels. Afin d'éviter toute famine réseau lors de cycles graphiques intensifs (ex: lecture de GIFs) :
1. **Déclaration Firmware (`/api/hardware`) :** Le firmware annonce `capabilities.http.recommendedConcurrency` (1 sur `ESP32_STD`, 3 sur `WAVESHARE_S3`).
2. **File d'Attente Frontend `HttpRequestQueue` (`data/index.html`) :** La WebUI démarre avec une concurrence de 1 et s'ajuste dynamiquement. La file d'attente n'englobe **strictement que l'opération réseau `fetch()`** ; le parsing JSON, les callbacks et le rendu s'exécutent de façon asynchrone hors de la file.

### Cycle de Transition & Safe Fallback Statique

Les transitions obéissent à un cycle de vie transactionnel :
`deactivate(old) -> libération RAM transitoire -> initialize(new) -> activate(new)`

En cas d'échec d'allocation dynamique lors de `initialize(new)` :
- Le système bascule automatiquement sur un **Safe Fallback statiquement qualifié** (0 PSRAM, 0 audio, 0 réseau, mémoire bornée $\le 2$ Ko).
- Le système ne tente jamais une réallocation aléatoire de l'ancien moteur lourd déchargé, garantissant la permanence de l'affichage.
- La configuration persistée (`/config/*.json`) n'est enregistrée qu'après confirmation du succès d'activation.

---

## 5. Cycle de Vie d'Instance "Lazy-Once"

- **Instanciation Paresseuse :** Créé uniquement au premier affichage.
- **Cache Permanent :** L'instance reste en mémoire dans `activeEngines[instance_id]`.
- **Transitions Propres :** Appel de `deactivate()` puis `activate()` lors des rotations de carrousel.

---

## 6. Modèle de Configuration : `/config/` → Instances

ArcadeMatrix utilise une architecture de configuration modulaire isolée par domaine dans `/config/` (`network.json`, `hardware.json`, `system.json`, `playlist.json` et `instances/<id>.json`), unifiée en mémoire dans `SystemConfig` :

```json
{
  "system": { "brightness": 128, "lang": "fr" },
  "display": { "auto_rotate": true, "manual_rotation": 0 },
  "audio": { "master_volume": 80, "enable_bluetooth": true, "enable_webradio": true },
  "rotation": [
    { "instance_id": "clock_main", "duration": 15, "overlays": { "fighter": true } },
    { "instance_id": "weather_paris", "duration": 10 },
    { "instance_id": "music_main", "duration": 20, "overlays": { "fighter": true } }
  ],
  "instances": [
    { "id": "clock_main", "engine_id": "clock", "config": { "theme": "sonic" } },
    { "id": "weather_paris", "engine_id": "weather", "config": { "city": "Paris" } },
    { "id": "music_main", "engine_id": "music_player", "config": { "show_progress": true } }
  ]
}
```

---

## 7. Auto-Réparation : Le `ConfigSanitizer`

Valide la configuration à chaque sauvegarde ou démarrage :
- Injection des valeurs par défaut manquantes.
- Bornage automatique (`clamp`) des valeurs numériques.
- Suppression des entrées de rotation orphelines.

---

## 8. Propagation & Rechargement à Chaud sans Reboot

Les modifications de configuration appliquées via l'API sont injectées en mémoire sans redémarrage :
- `NOTIFY_CONFIG_CHANGED` : L'instance reçoit `onConfigChanged()` pour relire ses valeurs sur place.
- `RECREATE_INSTANCE` : L'instance est recréée proprement si des buffers majeurs changent.

---

## 9. WebUI Dynamique & Endpoints d'Options

L'interface WebUI ne contient **aucun formulaire codé en dur**. Elle lit `GET /api/engines` pour générer automatiquement les champs de formulaire et interroge des endpoints dynamiques (`options_endpoint`, ex: `/api/clocks/themes`) pour garnir les listes déroulantes.

---

## 10. Architecture d'Internationalisation (i18n) & Source Unique

Prise en charge native de l'anglais, du français et de l'espagnol :
- Dictionnaires centralisés dans `src/core/I18n.cpp`.
- Schémas canoniques en anglais avec clés de traduction automatiques dans la WebUI selon `config.system.lang`.

---

## 11. Couche d'Abstraction Matérielle (`HardwareHAL`) & Gating

- **Câblage 100 % Gelé :** Les broches définies dans `HardwareProfile.h` sont **strictement immuables**.
- **Instantané des Capacités (`AudioCapabilities`) :**
  ```cpp
  struct AudioCapabilities {
      bool input = false;          // Microphone I2S
      bool output = false;         // DAC I2S
      bool fullDuplex = false;      // Support RX + TX simultanés
      uint32_t maxSampleRate = 44100;
      uint8_t maxChannels = 2;
      bool bluetoothClassic = false;
      bool psram = false;
  };
  ```

---

## 12. L'Arbitre d'Affichage & Runtime d'Affichage (`DisplayArbiter`, `DisplayRuntime`)

ArcadeMatrix sépare strictement la décision d'arbitrage de l'exécution du cycle de vie des moteurs :

```text
[ Chargement WebUI Cold-SPA sur ESP32 sans PSRAM (SRAM Basse) ] (Priorité 110, TIMED 2.4s, WEBUI_SYNC)
             ↓
[ Alertes d'Urgence / OTA ] (Priorité 100, ONE_SHOT / UNTIL_CANCELLED, ALERT)
             ↓
[ Célébration Live Trophée RA / Record Top 3 ] (Priorité 55, TIMED, SYNC_CELEBRATION)
             ↓
[ Visualiseur Audio / Requête Moteur Actif ] (Priorité 50, VISUALIZER)
             ↓
[ Flux Showcase In-Game / Cartes Compagnon ] (Priorité 45, UNTIL_CANCELLED, INGAME_SHOWCASE)
             ↓
[ Interruption Temps Réel : Message / Alerte MQTT ] (Priorité 40, MQTT)
             ↓
[ Marquee Frontend Arcade / GIF Forcé ] (Priorité 30 MARQUEE / Priorité 20 GIF)
             ↓
[ Carrousel de Rotation Actif : Horloge, Météo, Agenda, Musique ] (Priorité 10, PERSISTENT, ROTATION)
```

### Architecture SPSC Lock-Free & Déterministe Zéro-Allocation
- **File de Commandes SPSC (Single Producer, Single Consumer) :** Le Cœur 0 (serveur Web, écouteur MQTT, AudioHub) émet ses requêtes de manière asynchrone via `m_displayArbiter.submitRequest(request)` et `cancelRequest(sourceId)`. Ces commandes sont poussées dans un ring-buffer lock-free (`LockFreeSPSCQueue<ArbiterCommand, 16>`).
- **Propriétaire Unique sur Cœur 1 :** Le Cœur 1 est le **seul propriétaire** du tableau statique de slots (`std::array<DisplayRequestSlot, 8>`). Au début de `DisplayArbiter::evaluate()`, le Cœur 1 dépile les commandes en attente et évalue les priorités en $O(1)$ avec **ZÉRO mutex** et **ZÉRO allocation dynamique**.
- **Contrat Décisionnel Pur :** `DisplayArbiter::evaluate()` retourne une structure `DisplayDecision` légère contenant uniquement des identifiants sémantiques (`sourceId`, `engineHandle`, `priority`, `requestId`, `needsClear`, `allowsOverlay`, `isRealtime`), sans aucun pointeur brut `IEngine*`.
- **Identité Canonique `EngineHandle` :** Les instances sont identifiées par une structure POD `EngineHandle` (`descriptorId[32]`, `instanceId[32]`) sans allocation de `String`. `DisplayRuntime::resolveEngine()` résout les moteurs de façon canonique sans heuristique (`sourceId / 10`).
- **Auto-Consommation `ONE_SHOT` :** Les alertes non récurrentes sont consommées de manière atomique lors de leur évaluation.
- **Préservation des Request IDs :** Le rafraîchissement d'une requête préserve son `requestId` unique sauf demande explicite de réinitialisation de timer.

### Centralisation du Cycle de Vie & Préemption (`DisplayRuntime`)
- **Propriétaire Unique du Cycle de Vie :** `DisplayRuntime` est le **seul propriétaire** des transitions de cycle de vie (`activate()`, `deactivate()`, `pause()`, `resume()`).
- **Sémantique Préemption vs Transition :**
  - **Préemption Temporaire (ex. Alerte MQTT sur Horloge) :** Le moteur sortant reçoit `pause()`, l'alerte entrante reçoit `activate()`.
  - **Fin de Préemption (Retour au carrousel) :** L'alerte terminée reçoit `deactivate()`, l'horloge en pause reçoit `resume()`, préservant intacts son état interne et son animation.
  - **Transition de Carrousel (ex. Horloge → Météo) :** Le moteur sortant reçoit `deactivate()`, le moteur entrant reçoit `activate()`.
- **Préemption & Composition d'Overlays :** Si la décision autorise les overlays (`decision.allowsOverlay == true`), `OverlayManager` superpose les effets transverses (combattants MUGEN) par-dessus l'affichage.

---

## 13. Configuration Lock-Free SRSW Prouvée Formellement (`ConfigSnapshot`)

Pour éliminer les courses entre cœurs et éviter tout mutex sur la boucle de rendu critique du Cœur 1 :
- **Machine à 4 États Atomiques (`SlotState`) :** `ConfigLoader` gère 3 buffers physiques de snapshots via des états atomiques explicites : `FREE`, `WRITING`, `PUBLISHED` et `READING`.
- **Réservation Linéarisable par Boucle CAS (Cœur 1) :** `ConfigSnapshotGuard guard = config.acquireSnapshot();` exécute une boucle CAS atomique : `_slotStates[slot].compare_exchange_weak(PUBLISHED, READING)` avec sémantique acquire. L'accès au payload `_snapshots[slot]` est **strictement impossible avant le succès du CAS**. Le guard RAII (move-only) gère la restitution automatique de l'état du slot à sa destruction.
- **Recyclage Sécurisé & Publication Différée (Cœur 0) :** Le writer réserve dynamiquement un slot `FREE` ou recycle un ancien `PUBLISHED` via `compare_exchange_strong(PUBLISHED, FREE)`. Si les 3 slots sont occupés (`READING + PUBLISHED + WRITING`), `_publishPending = true;` est positionné et le writer **retourne immédiatement sans attente active ni `yield()`**, garantissant la publication consolidée de la version la plus récente dès qu'un slot redevient `FREE`.
- **Linéarité & Intégrité Checksum :** Version monotone avec double-magic et intégrité checksum garantissant une cohérence absolue entre threads.
- **Mutations Transactionnelles :** Toutes les modifications provenant du Cœur 0 transitent par `config.mutate([&](ConfigLoader& cfg) { ... })`.

---

## 14. Le Compositeur d'Overlay Transverse (`OverlayManager`)

- Rendus superposés après la passe graphique du moteur d'arrière-plan.
- Décodage des sprites animés `.fgt.gz` pour les combattants MUGEN.
- Activation par rotation dans `config.rotation[i].overlays.fighter`.
- **Fighter est un overlay transverse, PAS un engine dans `EngineRegistry`.** En cas de préemption par une alerte prioritaire, `DisplayRuntime` suspend l'overlay en douceur sans détruire les assets d'arrière-plan.
- **Gating d'Overlay par Moteur (`allowsOverlay()`) :** Les moteurs à cadence maximale (`GifEngine`) surchargent `bool allowsOverlay() const override { return false; }`, évitant la surcharge de composition et préservant un affichage fluide à plus de 30 FPS sur les animations plein écran.
- **Rendu Transparent Non Destructif :** Les overlays (`FighterEngine`) s'exécutent strictement via des tracés de pixels transparents (`if (color != anim->transparentColor) matrix->drawPixel(...)`). Ils n'effacent jamais les boîtes englobantes précédentes avec des rectangles noirs opaques (`fillRect(..., 0)`), préservant intégralement les chiffres d'horloge et le fond sous-jacent.

---

## 15. Exécution Double-Cœur & Isolation FreeRTOS

- **Cœur 0 (Services & Réseau) :**
  - `AsyncWebServer` (requêtes HTTP et mutations de configuration).
  - Sessions audio (`AudioSessionManager`, `WebRadioService`, `BluetoothAudioService`).
  - Analyse audio FFT et sondes de capteurs.
- **Cœur 1 (Graphisme Temps Réel) :**
  - Évaluation de l'arbitre (`DisplayRuntime::update()`).
  - Régulation de cadence via `FrameScheduler` (60 FPS pour les moteurs temps réel, 20-30 FPS pour les écrans statiques). Les délais GIF sont respectés à la milliseconde près au lieu d'être arrondis au tick supérieur.
  - Rendu moteur actif (`update()` / `render()`), passe d'overlay (`OverlayManager`) et DMA flip buffer.

---

## 16. Sous-Système Audio Autonome (`AudioHub` & `AudioOutputHAL`)

```text
Services Audio (BT, Spotify, AirPlay, WebRadio)
    ↓ (PCM + Métadonnées)
AudioHub (État, Génération & Arbitrage)
    ├──► AudioOutputHAL (Hardware DAC I2S TX)
    ├──► AudioAnalysisService (Spectre FFT / RMS)
    └──► ArtworkService (Cache Image PSRAM)
            ↓
      AudioPlaybackState
            ↓
       MusicEngine (Présentation Visuelle Uniquement)
```

- **`AudioHub`** arbitre les sources et met à jour un `AudioPlaybackState` avec identifiant `generation`.
- **`AudioOutputHAL`** est l'unique abstraction autorisée à parler au DAC physique.
- **`MusicEngine`** affiche l'état sans jamais toucher au matériel audio ni aux sockets réseau.

---

## 17. Orientation Gyroscopique (`GyroHAL` & `DisplayOrientationManager`)

- **`GyroHAL`** interroge les capteurs inertiels I2C (`MPU6050`, `QMI8658`) sur le Cœur 0 et calcule l'orientation logique discrète (`ROT_0`, `ROT_90`, `ROT_180`, `ROT_270`) avec un filtre anti-rebond de 500 ms et un offset de montage configurable.
- **`DisplayOrientationManager`** planifie les transitions d'orientation et applique la rotation matérielle du framebuffer (`display->setRotation()`) exclusivement sur le Cœur 1 à l'apex de la transition.
- Les moteurs d'affichage et l'`OverlayManager` s'adaptent dynamiquement à la nouvelle `DisplayGeometry` via `onDisplayGeometryChanged()`.

---

### Gestion Avancée de la Mémoire (ESP32 vs ESP32-S3 avec PSRAM)

| Carte Matérielle | SRAM Interne | PSRAM Externe | Mémoire DMA | Stratégie SSL / TLS | Résolutions Max |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **ESP32 Classic (`esp32dev`)** | ~320 Ko (partagée FreeRTOS / Wi-Fi) | Aucune | SRAM Interne (compatible DMA) | **Profondeur 4 bits Dynamique + TLS Sérialisé :** L'affichage bascule en 4 bits (`canvas_single`), les poignées de main TLS sont sérialisées via `NetworkBudget::ScopedTlsHandshakeLock`, et `CryptoEngine`/`StockEngine` préchargent via `fetchCombined()` dans la fenêtre de transition avec DMA libéré. | `128x32` / `64x32` |
| **ESP32-S3 Waveshare (`esp32s3_waveshare`)** | ~320 Ko (SRAM centrale) | **8 Mo / 16 Mo Octal PSRAM** | SRAM Interne uniquement (`MALLOC_CAP_INTERNAL \| MALLOC_CAP_DMA`) | **100% SRAM interne, sérialisé :** mbedTLS utilise l'allocateur standard ESP-IDF/Arduino (jamais la PSRAM — voir ci-dessous). Toutes les poignées de main TLS du système sont sérialisées via `NetworkBudget::ScopedTlsHandshakeLock`. | `256x64` / `64x256` |

#### Résolution de l'Épuisement Mémoire SSL / TLS (et pourquoi mbedTLS n'utilise plus jamais la PSRAM)
Sur microcontrôleur, une connexion HTTPS exige d'importants buffers d'échange cryptographique (16 Ko in/out + ASN.1 + état de session ≈ 45 Ko par socket). Sur l'ESP32 classique, la coexistence des buffers DMA HUB75 et de connexions TLS causait une fragmentation sévère de la heap.

Une itération précédente de ce code tentait de résoudre ce problème en routant les allocations dynamiques de mbedTLS vers la PSRAM via un hook `mbedtls_platform_set_calloc_free()` personnalisé (`MbedTlsAllocator`), dans l'idée que la SRAM interne serait ainsi entièrement réservée au réseau temps réel et au DMA d'affichage. **Les tests sur matériel réel ont prouvé que cela corrompt activement l'affichage** : sur la carte ESP32-S3 Waveshare, le framebuffer HUB75 lui-même réside en PSRAM (`-D SPIRAM_DMA_BUFFER`, nécessaire car le déplacer en SRAM interne coûterait ~64 Ko que cette carte ne peut pas se permettre). Les buffers d'enregistrement TLS de mbedTLS (~32 Ko combinés) constituent exactement le type d'accès PSRAM volumineux et en rafale qui entre en contention avec les lectures PSRAM continues du moteur GDMA HUB75 pour le framebuffer, via le cache PSRAM partagé — toute poignée de main TLS avec des buffers résidant en PSRAM a systématiquement éteint l'affichage en quelques secondes. **Cet allocateur a été annulé et supprimé** (`MbedTlsAllocator.cpp/.h` supprimés) ; mbedTLS utilise de nouveau l'allocateur standard 100% SRAM interne sur les deux cibles, comme en `v3.1.0`.

L'intégrité de l'affichage prime strictement sur la fiabilité TLS : un échec TLS dû à la pression sur la SRAM interne dégrade proprement (les valeurs en cache sont conservées — voir `DashboardDataProvider`, `YahooFinanceProvider`, `BinanceProvider`), alors qu'un affichage corrompu ne peut se rétablir sans redémarrage. La SRAM interne étant désormais l'unique foyer du TLS et du DMA/réseau, la vraie solution est un **contrôle d'admission + sérialisation**, pas un routage d'allocateur :
1. **Abaissement Dynamique en 4 Bits & Préchargement en Fenêtre de Transition sur ESP32 Classic :** Les moteurs réseau TLS (`CryptoEngine`, `StockEngine`, `DashboardEngine`) déclarent `EngineRequirements::needsPsram = false` et `needsTls = true`. Sur `esp32dev`, `PipelineSelectionPolicy` abaisse automatiquement la profondeur de couleur à 4 bits (`canvas_single`), libérant 8 Ko de SRAM DMA, tandis que `prefetchData()` (`fetchCombined()`) s'exécute dans la fenêtre de transition propre avec DMA libéré et `IconService` met en cache les icônes via un pipeline JPEG léger à 3 niveaux (~2,5 Ko de RAM). Seuls les moteurs de streaming audio (`music_player`) requièrent la PSRAM (`needsPsram = true`).
2. **Sérialisation TLS Système (`NetworkBudget::ScopedTlsHandshakeLock`) :** Chaque point d'appel TLS du code (météo/marchés du Dashboard, Crypto, Bourse, Spotify, Google Cast, Artwork, repli HTTPS Marquee, GNews, synchronisation Pixelcade) construit un `ScopedTlsHandshakeLock` immédiatement avant `WiFiClientSecure::connect()`. Il s'agit d'un unique mutex FreeRTOS global : une seule poignée de main TLS peut être en cours n'importe où dans le firmware à un instant donné, bornant la demande de pointe en SRAM interne à une seule réservation d'environ 32 Ko au lieu d'un chevauchement à N voies. **Correction d'atomicité (ce tour) :** le constructeur revalide `NetworkBudget::canStartTlsSession()` *alors qu'il détient déjà le mutex*, juste avant de signaler le succès — fermant une fenêtre de compétition TOCTOU où le budget aurait pu être vérifié suffisant puis invalidé par une autre poignée de main/allocation pendant que la tâche attendait (jusqu'à 5s) le mutex contesté. Une pré-vérification bon marché et non-autoritative de `canStartTlsSession()` reste autorisée aux points d'appel, uniquement pour éviter de bloquer sur un budget déjà connu insuffisant ; seule la revérification interne du verrou, après acquisition, fait autorité.
3. **Limite connue et fiabilisation de l'admission :** cette sérialisation évite les crashs/corruptions d'affichage. Comme `canStartTlsSession()` exige désormais `freeInternal >= 45 Ko` et une marge de double buffer vérifiée (soit `largestInternalBlock >= 34.5 Ko` soit deux blocs indépendants de 16.5 Ko) pour allouer simultanément les tampons d'entrée et de sortie de mbedTLS (~33.4 Ko au total), **les tentatives de poignée de main vouées à l'échec sont rejetées proprement (`result=REJECTED_BY_BUDGET`) sans crash `MBEDTLS_ERR_SSL_ALLOC_FAILED (-32512)`**. Si la SRAM interne est fragmentée par d'autres moteurs, `GoogleCastEngine` temporise avec un backoff exponentiel sans déstabiliser le système.
4. **Mise à jour validée sur matériel (ESP32 classique sans PSRAM, 128x32 ; `logBoot7`-`logBoot12`) :**
   - **Consolidation de la Zone Système Persistante (Étape 3) :** Le pilote Wi-Fi, l'association STA, la négociation DHCP, les résolveurs DNS, le répondeur mDNS (tâche de 4 Ko), le client SNTP, les routes de `WebServerAPI` (~70 fermetures avec tâche worker `async_tcp` de 8 Ko), `AudioHub`, et `Core0LifecycleDispatcher` ("Lifecycle0", tâche de 3 Ko) sont strictement initialisés *avant* `matrixEngine.begin()`. Cela rassemble toutes les allocations système permanentes dans la SRAM basse (`0x3ffe0000..0x3ffee000`), éliminant définitivement les îlots survivants en milieu de DRAM qui piégeaient les buffers DMA lors de leur libération.
   - **Zone Sandbox Volatile & Teardown-Then-Measure :** Les plans de bits DMA HUB75 et les buffers de travail des moteurs actifs résident exclusivement dans la DRAM haute (`0x3ffee000..0x3fffffff`). Lors de la rotation sous `RotationManager`, le moteur sortant se désactive sans aucun survivant (`GifEngine` réinitialisant `lastPlayedGif` et échangeant `m_configuredFolders`) et libère son panneau (`releasePanel()`). La Zone Sandbox se vide intégralement et fusionne en un bloc ininterrompu de **50 000 à 65 000 octets** (fuite de 0 octet vérifiée sur plusieurs rotations : ~72 Ko de tas interne libre récupérés à l'identique).
   - **Admission Déterministe & Stabilité des Bitplanes :** `PipelineSelectionPolicy` qualifie les moteurs entrants sur ce sandbox fusionné à l'aide de `NetworkBudget::TLS_MIN_LARGEST_BLOCK` (16 717 o). `DashboardEngine` et `CryptoEngine` sont admis avec certitude en 4 bits natifs (`requested=4, effective=4 bits`), supprimant tout basculement intempestif de profondeur (8 -> 4 -> 2 bits), tandis qu'`AnimatedGIF` (24 172 o contigus) et les modes double buffer 8 bits s'allouent de manière parfaitement fiable.
   - **Calcul d'admission exact :** `hasTlsRecordBufferHeadroom()` ne se fie à un bloc unique qu'à partir de `largest >= 35 000 o`, et teste sinon deux allocations réelles de 16 717 o. Les connexions disposent d'un timeout explicite (`WiFiClientSecure::connect(host, port, timeoutMs)`), éliminant les gels de 28-30 s.
5. **Durcissement face aux échecs d'allocation (corollaire Invariant 13) :** aucun `new` ne doit lever d'exception en cas de saturation ; les handlers rejetant en `503 + Retry-After` protègent les mutations de configuration ; `ConfigLoader::saveToSD` sérialise directement en flux continu sans instances temporaires.
6. **Préchangement en Fenêtre de Transition & Découplage de la Présentation :** Les gels synchrones TLS sur le Core 1 pendant la boucle d'affichage sont éliminés. Dans `DisplayRuntime::maybeReconfigurePipelineFor()`, avant d'allouer le nouveau panneau d'affichage, `targetEngine->prefetchData()` s'exécute dans la fenêtre de transition propre avec DMA libéré (où 70 à 90 Ko sont disponibles). `StockEngine` et `CryptoEngine` appellent `fetchCombined()` pour récupérer à la fois le cours et les points du graphique historique en une seule session TLS keep-alive. Pendant la présentation active, `update()` effectue le rendu strictement depuis le cache RAM local sans exécuter aucun appel TLS bloquant, et tout TLS en cours de présentation est verrouillé par `NetworkBudget::canStartTlsSession()` exigeant `largest >= TLS_MIN_COMBINED_BLOCK` (40 Ko).

#### Concurrence : Audio Simultané & Rendu 60 FPS
- **Core 0 :** Décodage MP3 (`minimp3`), gestion des flux audio, Wi-Fi et requêtes réseau.
- **Core 1 :** Rendu matriciel à 60 FPS ininterrompu et affichage d'overlays.
- **Communication sans verrou :** `AudioHub` publie des snapshots atomiques `AudioPlaybackState` avec identifiant `generation` incrémental, lus instantanément par le Core 1 sans blocage ni mutex.

#### Hiérarchie des Ressources & Tiers de Services Opportunistes

Pour maintenir la stabilité du système entier sous la pression mémoire FreeRTOS, ArcadeMatrix applique une politique explicite de priorisation des ressources :

```text
                    CORE 0
                       │
        ┌──────────────┼──────────────┐
        │              │              │
      Réseau         Audio         Stockage
        │              │              │
     Cast TLS       ES7210/I2S       SDMMC
        │              │              │
        └──────────────┼──────────────┘
                       │
                 budget ressources
                       │
                FighterEngine
                ArtworkService
                  (optionnel)
```

1. **Services Critiques (Ressources Garanties) :**
   - **DMA Affichage & Balayage Matrice :** La boucle de balayage du Core 1 a une priorité temps réel absolue.
   - **AsyncWebServer (Port 80) & mDNS :** Les sockets du Core 0 ne doivent jamais être affamés par des sockets clients en arrière-plan.
   - **Sous-système Audio :** Capture micro I2S (ES7210) et DAC de restitution (ES8311).
   - **Flux Cast Transversal :** Moteur de streaming CastV2 persistant sur Core 0.
   - **Couche de Stockage (SDMMC) :** Nécessite des bounce buffers DMA internes contigus (`MALLOC_CAP_DMA`).
2. **Services Opportunistes (Strictement Subordonnés & Abandonnables) :**
   - **Overlay `FighterEngine` :** Doit s'interrompre immédiatement en cas de pénurie mémoire (`heap < 30 Ko`, `dma < 16 Ko`, `psram < 1 Mo`) ou de fichier manquant, sans monopoliser le bus SDMMC ni le CPU.
   - **Téléchargements HTTPS `ArtworkService` :** Doit vérifier `NetworkBudget::canStartTlsSession()` avant d'allouer et de requêter les pochettes d'albums. Les paramètres de vignettes (`=w64-h64-c` sur Google CDN) plafonnent la taille à 16 Ko pour préserver la bande passante GDMA de la PSRAM. Le Core 1 lit des snapshots POD immuables sans verrou (`ArtworkSnapshot`) sans allocation sur le tas ni mutex.

#### Réseau Stateful vs Épuisement des Descripteurs de Socket (CastV2)
- Les protocoles transversaux (Google Cast) maintiennent une connexion `WiFiClientSecure` persistante entre les cycles de scrutation avec des heartbeats actifs (`PING` toutes les 5s).
- La destruction et recréation répétée de clients TLS crée une accumulation de sockets TCP en `TIME_WAIT` (durée de vie lwIP de 120 secondes). Lorsque 48 descripteurs sont occupés, l'OS rejette les nouvelles connexions entrantes (`ECONNABORTED = 113`), rendant l'interface Web inaccessible (`ERR_ADDRESS_UNREACHABLE`).
- Le délai de reconnexion est espacé d'au moins $\ge 15\text{ secondes}$, limitant le nombre maximal de sockets `TIME_WAIT` simultanés à 8.
- Le chemin de reconnexion est régulé par `NetworkBudget::ScopedTlsHandshakeLock` comme tout autre point d'appel TLS ; une reconnexion refusée est réessayée après un court délai de 2s sans boucle active.

#### Gating DMA Matériel (`esp-sha` & SDMMC)
- L'accélération matérielle SHA (`esp-sha`) de l'ESP32-S3 alloue de la mémoire DMA interne (`MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL`). Si le plus grand bloc DMA est $< 4096$ octets, `esp-sha: Failed to allocate buf memory` fait échouer les poignées de main TLS.
- `NetworkBudget::canStartTlsSession()` n'admet les poignées de main TLS que si `freeDma >= 16 Ko` et `largestDma >= 4 Ko`.
- `sdmmc_read_blocks failed (257)` (`ESP_ERR_NO_MEM`) survient sous de fortes conditions de fragmentation de la SRAM interne : SDMMC nécessite un bounce buffer DMA interne contigu qu'il ne peut pas placer en PSRAM.

#### Barrière de Libération pour Retraite de Moteur (Anti-UAF, transfert Core 1 → Core 0)
Les moteurs sont toujours détruits sur le Core 0 (`Core0LifecycleDispatcher`), jamais sur le Core 1, et jamais de façon synchrone avec l'appel `deactivate()` qui les retire de la rotation. Pour garantir zéro utilisation après libération (Use-After-Free) entre le moment où le Core 1 cesse d'utiliser un moteur et le moment où le Core 0 le détruit effectivement, `RotationManager::retireEngineSlot()` applique une **Barrière de Libération** ordonnée et explicite avant que le `unique_ptr` d'un moteur ne soit déplacé vers `EngineRetirementQueue` :
1. `engine->deactivate()` — non bloquant, changement d'état uniquement (Core 1).
2. Effacer `currentActiveInstanceId` s'il correspond.
3. `DisplayRuntime::purgeEngineReferences(engine, instanceId)` — supprime le pointeur de `m_session.activeEngine` **et** de chaque entrée correspondante dans la pile de préemption bornée, afin qu'aucune référence résiduelle détenue par le Core 1 ne puisse déréférencer le moteur après ce point.
4. `engine->setResourceState(EngineResourceState::CORE1_RELEASED)` — nouvel état explicite (`EngineContract.h`) marquant le point au-delà duquel le Core 1 ne détient de manière prouvable plus aucune référence.
5. Rompre immédiatement le slot local `instanceId` (plus jamais trouvable via `findActiveEngine()`).
6. Déplacer le `unique_ptr` vers `Core0LifecycleDispatcher::retire()` ; l'état n'avance vers `RETIRED` (ou `QUARANTINED` sur timeout) qu'après un `shutdownForDestruction()` réussi sur le Core 0.

#### Ségrégation des Domaines Mémoire & PSRAM en Priorité pour les Gros Tampons
Pour éviter que les consommateurs réseau concurrents (AsyncWebServer / AsyncTCP servant l'interface WebUI) et les moteurs cryptographiques (Google Cast mbedTLS) n'asphyxient LwIP et ne déclenchent des avortements logiciels de sockets (`ECONNABORTED = 113`) :
1. **JSON Applicatif en PSRAM :** Tous les schémas d'API REST et endpoints de configuration dans `WebServerAPI` instancient `SpiRamJsonDocument` au lieu de `DynamicJsonDocument`, routant les gros arbres JSON et dictionnaires de chaînes vers le pool de 15 Mo de PSRAM. AsyncTCP et les tampons de transport LwIP restent dans la DRAM interne.
2. **Buffer Canvas Graphique en PSRAM :** Les gros framebuffers hors DMA direct (comme le canvas de 32 Ko de `GifEngine`) priorisent l'allocation en PSRAM (`MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT`), libérant plus de 32 Ko de DRAM interne permanente au démarrage.
3. **Présentation Double Mode : Shadow Buffer vs FastBlit en Rafale Ligne (`GifEngine::blitCanvas` & `FastMatrixPanel::blitCanvas565`) :**
   Avec le tampon DMA HUB75 résidant en PSRAM sur écran 256×64, chaque `drawPixel()` subit un cycle read-modify-write plus un write-back de cache par plan de couleur. Envoyer une frame 256×64 complète par pixels dispersés prenait ~68 ms et bridait les animations à 7–14 FPS. ArcadeMatrix implémente une stratégie double :
   - **Delta Blit par Shadow Buffer ($< 400$ pixels modifiés) :** Pour les animations légères ou les mises à jour partielles, `GifEngine` maintient une copie miroir en PSRAM de ce qu'il a envoyé au buffer DMA et ne met à jour que les pixels modifiés.
   - **FastBlit par Rafale de Lignes ($\ge 400$ pixels modifiés, ~2.4% de l'écran) :** Pour les vidéos plein mouvement, défilements d'arcade continus (Metal Slug, Dragon Ball Z) et scènes rapides, le moteur bascule automatiquement sur `FastMatrixPanel::blitCanvas565()`. Ce chemin court-circuite 131 072 accès 16 bits dispersés en convertissant les lignes entières en flux séquentiels écrits directement dans les mots de plans DMA du back-buffer. La latence de blit chute de ~68 ms à **~26 ms**, débloquant une cadence stable de **30 à 33+ FPS** sur panneau 256×64.
4. **Tables CIE 1931 Pré-Mises à l'Échelle par Profondeur (`initLuts(depth)`) :**
   Quand la bibliothèque amont compile avec la table native 8 bits, configurer une profondeur de couleur inférieure (`colorDepth < 8`, ex. 5 ou 6 bits par canal) fait reboucler les fortes luminosités ($\ge 64$ ou $32$) modulo $2^{\text{depth}}$, corrompant les couleurs claires et dégradés. `FastMatrixPanel::initLuts(depth)` précalcule les tables de luminance gamma corrigées à $(1 \ll \text{depth}) - 1$ avec arrondi arithmétique (`(lumConvTab_8bit[val] + round) >> (8 - depth)`). Cela permet d'exploiter sans danger une profondeur de **5 bits** : le framebuffer DMA passe de 262 Ko à 163 Ko, le taux de rafraîchissement atteint 120 Hz sans perte de bits PWM (`lsbMsbTransitionBit`), et les stalls de Core 1 sur horloges complexes sont totalement éliminés.
5. **Effacement d'Écran Zéro-Scintillement (`FastMatrixPanel::fillScreen(0)`) :**
   `fillScreen(0)` ouvre presque chaque trame moteur. Dans la bibliothèque d'origine, `setBrightness8()` écrit les impulsions OE de modulation sur **le buffer 0 ET le buffer 1**. En double-buffering, modifier le front-buffer pendant que le GDMA transmet activement les données aux LEDs physiques génère un déchirement horizontal et un scintillement de balayage (analogue au conflit PWM sur Raspberry Pi). `FastMatrixPanel::fillScreen(0)` masque directement les bits de couleur (`ptr[x] &= BITMASK_RGB12_CLEAR`) exclusivement sur le **back-buffer (`m_back`)** en $\sim 0.8\text{ ms}$, préservant les lignes OE, LAT et d'adresse sans jamais toucher au front-buffer en cours de balayage.
6. **Isolation de Cœur & Dimensionnement AsyncTCP :** La tâche de service `async_tcp` est dimensionnée à 8192 octets et strictement épinglée au Core 0 (`CONFIG_ASYNC_TCP_RUNNING_CORE=0`), isolant les callbacks réseau du hot-path d'affichage 60 FPS du Core 1.
7. **Backoff de Reconnexion Google Cast :** Les reconnexions sont rythmées par un backoff exponentiel (5s, 10s, 20s, 60s) initialisé dès la rupture de session, évitant les tempêtes de reconnexion pendant les salves de requêtes HTTP.
8. **Télémétrie Périodique de Rendu (5s) :** Une télémétrie scalaire non bloquante dans `AppRuntime::update()` consigne sur le port série le framerate de la boucle, le framerate physique affiché, le framerate GIF, la durée du blit, la durée du décodage et la DRAM libre toutes les 5 secondes, sans aucune allocation dynamique.

#### Problèmes Connus et Statut de Fiabilisation
- **Google Cast :** La découverte mDNS réussit ; lorsque la SRAM interne subit une forte fragmentation sous d'autres moteurs, l'admission TLS est désormais refusée de façon sûre par `canStartTlsSession()` (`buffers=INSUFFICIENT`) sans provoquer de plantage `MBEDTLS_ERR_SSL_ALLOC_FAILED (-32512)`. Dès que la SRAM interne retrouve sa capacité de double buffer (~34 Ko contigus ou deux blocs $\ge 16.5$ Ko), la connexion TLS Cast aboutit.
- **`sdmmc_read_blocks failed (257)`** est atténué par la libération du deadlock SD du Fighter et la sérialisation TLS globale.

---

## 18. Surface API REST HTTP

| Méthode | Route | Description |
| :-- | :-- | :-- |
| `GET` | `/api/v1/system/status` | Heap, PSRAM, uptime, Wi-Fi, capacités. |
| `GET` | `/api/engines` | Liste des descripteurs de moteurs et schémas. |
| `GET` | `/api/instances` | Liste des instances configurées. |
| `POST`| `/api/instances` | Création ou modification d'une instance. |
| `GET` | `/api/rotation` | Liste de lecture de la rotation. |
| `POST`| `/api/rotation` | Mise à jour de la séquence de rotation. |
| `GET` | `/api/audio/status` | État de lecture audio, source, volume. |
| `POST`| `/api/audio/volume` | Réglage du volume audio principal (0-100%). |
| `GET` | `/api/gyro/status` | Vecteur gravité, rotation active et effets de transition. |
| `POST`| `/api/gyro/calibrate` | Calibration du point zéro de référence ($0^\circ$ Normal). |
| `POST`| `/api/display/orientation` | Forçage de rotation, offset de montage et effet de transition. |
| `POST`| `/api/display/test-transition` | Déclenche un test visuel de l'effet de transition. |
| `GET` | `/api/gifs/library` | Dossiers de playlists d'une bibliothèque avec le nombre de fichiers (via `playlists.json`). |
| `GET` | `/api/gifs/files` | Fichiers d'un dossier de playlist, diffusés depuis son `index.txt`. |
| `GET` | `/api/gifs/file` | Sert un fichier média (aperçu inline ; `download=1` pour un téléchargement). |
| `POST`| `/api/gifs/upload` | Envoi multipart dans un dossier de playlist (rotation suspendue pendant l'écriture). |
| `POST`| `/api/gifs/mkdir` | Crée un dossier de playlist. |
| `POST`| `/api/gifs/rename` | Renomme un dossier, ou un fichier si `name` est fourni. |
| `POST`| `/api/gifs/reindex` | Reconstruit `index.txt` + `playlists.json` des **deux** bibliothèques (tâche de fond, `202`). |
| `GET` | `/api/gifs/reindex/status` | Progression du rescan (`running`, `done/total`, `files`, `eta`, `last_result`). |
| `DELETE`| `/api/gifs/reindex` | Annule un rescan en cours (pris en compte entre deux dossiers). |
| `DELETE`| `/api/gifs/file` | Supprime un fichier. |
| `DELETE`| `/api/gifs/folder` | Supprime récursivement un dossier de playlist. |

Chaque route `/api/gifs/*` accepte un paramètre optionnel `orientation=yoko|tate` qui sélectionne la
bibliothèque horizontale (`/gifs`) ou verticale (`/gifs_tate`), suivant la séparation que `GifEngine` fait
déjà entre les deux racines. Sans ce paramètre, `yoko` est utilisé. `POST /api/gifs/reindex` l'ignore et
parcourt toujours les deux racines, afin que les playlists d'une borne verticale soient également
reconstruites ; le créneau de rescan est réservé de façon atomique et une seconde requête répond `409`.

---

## 19. Métadonnées de Build & Télémétrie

L'endpoint `/api/v1/system/version` expose l'empreinte exacte du build (`git_commit`, `build_timestamp`, `firmware_version`), garantissant la traçabilité entre le code source et le firmware actif.

---

## 20. Architecture Multi-Résolutions & Géométrie Déclarative

ArcadeMatrix prend en charge toutes les résolutions et orientations (`64x32`, `128x32`, `256x64`, `128x64`, `64x64`, `32x64`, `32x128`, `64x128`, `64x256`).

### La Règle d'Or du Rendu Responsif
> **Les renderers ne contiennent aucun embranchement `if (layoutClass)`.**
> La classification est effectuée **une seule fois** par une calculatrice pure `*LayoutCalculator` produisant des structures déclaratives de `Rect`s bornés. Le moteur de rendu dessine exclusivement dans ces rectangles.

```text
                 DisplayGeometry (width, height, rotation, layoutClass, version)
                                       │
                                LayoutHelper (Stateless)
                                       │
                    ┌──────────────────┴──────────────────┐
                    ▼                                     ▼
           *LayoutCalculator                     *GeometryAdapter
           (ex: MusicLayout)                     (ex: FighterGeometry)
                    │                                     │
                    ▼                                     ▼
             Layout / Rects                        Geometry (groundY, spawns)
                    │                                     │
                    └──────────────────┬──────────────────┘
                                       ▼
                             Renderer Pur Unique
```

### Séquencement Multi-Core Strict à l'Apex
1. La rotation matérielle `display->setRotation(newRot)` est appliquée **exclusivement sur le Core 1 à l'apex de la transition**.
2. `DisplayGeometry` est actualisée directement depuis les dimensions actives `display->width()` / `display->height()`.
3. `onDisplayGeometryChanged(geometry)` est notifié à l'engine actif et à l'`OverlayManager`.
4. Les moteurs avec caches géométriques (`MatrixRainClock`, `TetrisClock`, `VisualizerEngine`, `FighterEngine`) reconfigurent leurs structures dérivées sans réinitialiser la logique métier ni la partie en cours.

### Bibliothèque Dual-GIF (YOKO & TATE)
- `/gifs/` : Animations optimisées pour le mode paysage (YOKO).
- `/gifs_tate/` : Animations optimisées pour le mode portrait (TATE).
- `GifSourceSelector` résout dynamiquement le dossier primaire et le dossier de repli sans dépendance de layout dans `GifEngine`.

---

## 21. Contrat de Propriété & Frontières du Plan de Contrôle

ArcadeMatrix applique une séparation multi-cœur stricte entre les plans de contrôle asynchrones et le hot-path de rendu temps réel :

```text
DisplayArbiter
    └── calcule l'intention dominante uniquement (moteur de décision pur sans état)

DisplayRuntime
    ├── possède l'état de session active
    ├── possède les transitions de cycle de vie (activate, pause, resume, deactivate)
    ├── possède la pile de préemption (PreemptionStack<PreemptionEntry, 4>)
    └── classifie REFRESH interne vs PREEMPT / RESUME / REPLACE externe

RotationManager
    ├── possède les instances de moteurs sélectionnables (MAX_ACTIVE_ENGINES = 32)
    ├── crée les instances sur le chemin froid (API REST / configuration)
    └── expose une recherche sans allocation sur le chemin chaud (findActiveEngine())

AppRuntime
    └── possède les instances de moteurs événementiels (Pixelcade, Audio, handlers MQTT)
```

### 21.1 Matrice de Transition FSM d'Affichage

| Séquence de Transition | Classification | Effets de Cycle de Vie | État de Pile & Profondeur |
| :--- | :--- | :--- | :--- |
| **A $\to$ A (même requête/source)** | `REFRESH` interne | `0` (ni pause, ni activate, mise à jour in-place des métadonnées) | Profondeur inchangée |
| **A $\to$ B (rotation normale)** | `REPLACE` | `deactivate(A) → activate(B)` | Profondeur = 0 |
| **A $\to$ B (alerte préemptive)** | `PREEMPT` | `pause(A) → push(A) → activate(B)` | Profondeur incrémentée |
| **A $\to$ B $\to$ B rafraîchissement** | `REFRESH` interne | `0` (mise à jour de `requestId` in-place) | Profondeur inchangée |
| **A $\to$ B $\to$ C (alerte empilée)**| `PREEMPT` | `pause(B) → push(B) → activate(C)` | Profondeur = 2 |
| **A $\to$ B $\to$ C $\to$ C rafraîchissement**| `REFRESH` interne | `0` (mise à jour de `requestId` in-place) | Profondeur = 2 |
| **A $\to$ B $\to$ C $\to$ C expiration**| `RESUME` | `deactivate(C) → pop(B) → resume(B)` | Profondeur = 1 |
| **A $\to$ B $\to$ annulation B** | `RESUME` | `deactivate(B) → pop(A) → resume(A)` | Profondeur = 0 |
| **A $\to$ B $\to$ annulation A** | Aucun | `0` (A submergé retiré de la pile si expiré) | B reste actif |
| **A $\to$ cible non résoluble** | Rejet transactionnel | `0` (transition rejetée silencieusement, A intact) | Profondeur inchangée |
| **Cible ROTATION non liée** | Liaison différée | `0` (session liée à ROTATION, moteur rattaché lors d'un `update()` ultérieur) | Profondeur inchangée |
| **Pile saturée (depth=4) $\to$ alerte** | Rejet transactionnel | `0` (préemption rejetée proprement, session de sommet intacte)| Profondeur = 4 |
| **Parent non résoluble $\to$ RESUME** | Rejet transactionnel | `0` (RESUME rejeté sans corrompre l'enfant actif)| L'enfant reste actif |
| **REPLACE indépendant sur pile active** | `REPLACE` | `deactivate(All) → activate(New)` | Profondeur remise à 0 |
| **Priorité A(10) vs B(5)** | A domine | `0` (A reste actif) | Profondeur inchangée |
| **Priorité A(5) vs B(10)** | `PREEMPT` | `pause(A) → push(A) → activate(B)` | Profondeur incrémentée |

---

## 22. Architecture de Validation & Framework de Test

ArcadeMatrix intègre un pipeline de validation à 3 niveaux garantissant une couverture de test complète et zéro régression :

```text
┌─────────────────────────────────────────────────────────────────────────────┐
│                      Pipeline de Validation à 3 Niveaux                     │
├──────────────────────┬───────────────────────────────┬──────────────────────┤
│ Niveau 1: PIO Local  │ Niveau 2: Émulation QEMU CI   │ Niveau 3: Dual-Target│
│ Suites de Tests Uni. │ Exécution Matérielle Émulée   │ Compilation          │
├──────────────────────┼───────────────────────────────┼──────────────────────┤
│ • test_api           │ • scripts/run_qemu_tests.py   │ • esp32dev           │
│ • test_core          │ • Bootloader double cœur ESP32│ • esp32s3_waveshare  │
│ • test_engines       │ • Runner de tests UART Unity  │ • Check statique     │
│ • test_gifs          │ • Zéro dépendance carte réelle│ • Check taille binaire│
│ • test_hardware      │ • CI GitHub Actions auto      │                      │
│ • test_providers     │                               │                      │
│ • test_retrofrontend │                               │                      │
│ • test_utils         │                               │                      │
└──────────────────────┴───────────────────────────────┴──────────────────────┘
```

1. **Niveau 1 — Compilation PlatformIO Locale (`pio test`) :** 8 suites de tests compilant des firmwares avec assertions `Unity` pour valider les types et contrats sans nécessiter de matériel physique connecté.
2. **Niveau 2 — Exécution Émulée Matérielle QEMU (`scripts/run_qemu_tests.py`) :** Démarrage automatisé de chaque firmware de test dans un CPU ESP32 émulé (QEMU Espressif), capturant et évaluant la sortie série UART pour les codes de succès `UNITY_END()`.
3. **Niveau 3 — Compilation Dual-Target :** Garantit la compatibilité du build sur ESP32 classique Dual-Core (I2S DMA) et ESP32-S3 (LCD DMA).

### 22.1 Contrat ValidationPolicy comme Gestionnaire de Violation

`ValidationPolicy` définit l'action déterministe de récupération lorsqu'un champ de configuration enfreint ses contraintes :
- `Clamp` : Restreint les valeurs numériques hors limites à `[min_val, max_val]`.
- `FallbackDefault` : Restaure la valeur du champ à `field.default_value`.
- `Accept` : Accepte les valeurs utilisateur libres (texte libre, URLs).
- `Reject` : Rejette la configuration invalide et restaure la valeur par défaut documentée.

---

## 23. Surface de Rendu, Suivi d'État Dirty & Invariants Mémoire

Afin d'obtenir un affichage sans scintillement (zero-flicker) sur les panneaux DMA à simple buffer (ex. ESP32 classique avec Canvas SRAM + DMA unique) tout en garantissant un comportement mémoire temps réel déterministe, ArcadeMatrix isole strictement les moteurs de rendu du buffer physique via `IDrawingSurface`.

```text
                         IEngine (Algorithme Pur)
                                    │
                            update() / render()
                                    │
                                    ▼
                             IDrawingSurface
                                    │
                         ┌──────────┴──────────┐
                         │                     │
                    SRAM Canvas            État Dirty
                         │             modifications non
                         │                 présentées
                         │                     │
                         └──────────┬──────────┘
                                    ▼
                                 present()
                                    │
                            Résultat Présentation
                                    │
                         ┌──────────┴──────────┐
                         │                     │
                       Succès                Échec
                         │                     │
                   dirty = false         dirty = true
                         │                     │
                         └──────────┬──────────┘
                                    ▼
                         Hub75PresentationBackend
                                    │
                               Fenêtre Sûre
                                    │
                               Commit DMA
```

### 23.1 Sémantique de l'État Dirty & Cycle de Vie de Présentation

1. **Suivi Dirty Automatique via `markModified()`** : Toutes les opérations mutantes sur `CanvasBufferedSurface` (`drawPixel`, `drawFastHLine`, `drawFastVLine`, `fillRect`, `fillScreen`, `blit565`, `acquireCanvas`) convergent vers `markModified()` qui positionne `_dirty = true`. `Adafruit_GFX` implémentant ses primitives de haut niveau sur ces virtuelles, 100 % des modifications du canvas sont capturées sans charge additionnelle pour les moteurs.
2. **Gating de Présentation** : Lors de l'évaluation de `present()`, si `!_dirty`, aucun transfert DMA ni encodage en salve de bitplanes n'a lieu. Le DMA matériel continue de balayer le buffer actif sans intervention CPU, éliminant les sauts de trame.
3. **Atomicité du Commit** : `_dirty` est réinitialisé à `false` **uniquement si** `backend->presentCanvas()` retourne `PresentationResult::Ok`. En cas d'échec (ex. timeout de fenêtre de sécurité `SafeWindowTimeout` ou contention de bus DMA), `_dirty` reste `true` (Invariant 20), garantissant que l'image non validée est re-tentée à la trame suivante sans perte visuelle.

### 23.2 Invariants Architecturaux Formels 15 à 20

- **🔴 Invariant 15 — Désactivation Sans Allocation :**
  Dès que la désactivation débute, le moteur sortant NE DOIT effectuer aucune nouvelle allocation dynamique. La désactivation peut uniquement libérer, fermer, stopper ou détacher les ressources détenues par le moteur. Toutes les désallocations internes de conteneurs utilisent `std::vector<T>().swap(vec)` ou `{}` plutôt qu'un appel non contraignant à `shrink_to_fit()`.
- **🔴 Invariant 16 — Désactivation Quiescente (Quiescence en Deux Étapes : Rendu et Ressources) :**
  La désactivation applique strictement une quiescence en deux étapes :
  1. `deactivate()` sur Core 1 S'EXÉCUTE de manière strictement non bloquante sans attente sur des sockets, garantissant la **quiescence logique de rendu** immédiate (détachement de la surface de tracé, cessation de tout ordre de tracé, signalement d'annulation coopérative aux tâches).
  2. `shutdownForDestruction()` sur Core 0 interrompt et joint de façon coopérative l'ensemble des tâches d'arrière-plan du moteur (`FgtLoader`, `DashFetch`, `CastPoll`), stoppe les timers, interrompt les sockets réseau et ferme les descripteurs de fichiers avant toute libération des ressources partagées.
- **🔴 Invariant 17 — L'État Dirty Représente les Changements Non Présentés :**
  `IDrawingSurface::isDirty()` DOIT rester vrai jusqu'à ce que l'état du canvas correspondant ait été validé avec succès sur le matériel d'affichage (`PresentationResult::Ok`).
- **🔴 Invariant 18 — Effacement Limité au Canvas :**
  Une opération d'effacement de surface (`clear()` / `fillScreen(0)`) DOIT modifier exclusivement la mémoire de dessin appartenant à la surface (SRAM canvas). Elle NE DOIT PAS écrire directement dans un buffer DMA HUB75 en cours de balayage actif.
- **🔴 Invariant 19 — Isolation DMA :**
  Les moteurs d'affichage et les gestionnaires de rotation NE DOIVENT PAS accéder directement, effacer ou modifier la mémoire de présentation/DMA matérielle (`FastMatrixPanel`). Tout rendu passe obligatoirement et exclusivement par `IDrawingSurface`.
- **🔴 Invariant 20 — Préservation lors d'Échec de Présentation :**
  Une tentative de présentation échouée NE DOIT PAS réinitialiser l'état dirty, préservant ainsi les modifications non présentées pour une nouvelle tentative à la trame suivante.
- **🔴 Invariant 21 — Isolation de Sortie HUB75 & Transaction de Présentation Matérielle :**
  Pendant toute la durée de reconfiguration du pipeline de présentation, le signal OE (Output Enable) reste fermement asservi à l'état inactif (HIGH / écran physiquement éteint) du début du démontage jusqu'à ce que le nouveau pipeline DMA soit initialisé et que la première frame valide (Frame 0) soit commitée (`firstFrameCommitted == true`). En cas d'échec de la cible et des replis progressifs, OE reste à HIGH dans l'état `PresentationRecovery` : aucun état GPIO parasite, motif de balayage transitoire ou signal corrompu ne peut atteindre le panneau HUB75. `deactivate()` garantit strictement la quiescence logique de rendu sur Core 1 (zéro commande de tracé résiduelle ou accès surface), tandis que la quiescence physique des workers d'arrière-plan et sockets réseau est finalisée par `shutdownForDestruction()` avant le démontage de la présentation.
- **🔴 Invariant N8 — Isolation Applicative Post-Quiescence :**
  Une fois qu'une session réseau a été interrompue et que son moteur propriétaire a achevé sa désactivation quiescente, aucun nouveau traitement applicatif, parsing JSON, callback ou allocation de buffer ne peut être effectué sur cette session.

### 23.3 Enveloppe de Référence Quiescente (Quiescent Baseline Envelope)

Plutôt qu'une promesse irréaliste d'égalité stricte octet par octet du tas face aux opérations réseau dynamiques, ArcadeMatrix définit formellement une **Enveloppe de Référence Quiescente** :
- Lors de `deactivate(old)`, le système retourne à l'empreinte de repos de référence dans une enveloppe bornée : $|\text{baseline}_{\text{finale}} - \text{baseline}_{\text{initiale}}| \le 2\text{ Ko}$.
- Dérive mémoire cumulée nulle sur 100 cycles consécutifs de rotation (`Clock` $\to$ `GIF` $\to$ `Crypto` $\to$ `Stock` $\to$ `Weather` $\to$ `Clock`).
- Zéro tâche d'arrière-plan résiduelle, zéro descripteur de fichier orphelin, zéro socket réseau en suspens post-désactivation.

---

## 24. Pipeline de Présentation Dynamique & Architecture d'Optimisation Mémoire

Pour les cibles matérielles contraintes (telles que l'ESP32 classique pilotant des géométries 128×32), ArcadeMatrix met en œuvre un **Dynamic Presentation Pipeline** adossé à un ensemble de sous-systèmes de réclamation mémoire :
1. **Profondeur de Couleur Dynamique ($8 \leftrightarrow 7 \dots 2$) :** Commute dynamiquement entre la profondeur non bridée préférée pour les graphismes (jusqu'à 8 bits sur toutes les cartes, y compris ESP32 classique) et une profondeur allégée sécurisée pour TLS (typiquement 4 bits ou 2 bits) pendant l'exécution des moteurs réseau, en évaluant mathématiquement la DRAM libre, le bloc contigu et la mémoire DMA.
2. **Transactions de Présentation Matérielle :** Reconstruction atomique du pipeline exécutée en $< 30\text{ ms}$ sous extinction matérielle complète via OE.
3. **Pipeline Single DMA + Canevas (`canvas_single`) :** Économise jusqu'à 32 Ko de DRAM par rapport aux architectures DMA double-buffer traditionnelles.
4. **Réclamation Mémoire Exhaustive :** Tâches de fond éphémères (`SdSpace`), streaming HTTP zéro-allocation avec buffers sur pile, allocations paresseuses de buffers (`MarqueeEngine`), arrêt SoftAP/mDNS et calibrage fin des piles FreeRTOS.
5. **Modèle Sandbox Teardown-Then-Measure :** Le démontage de l'ancien moteur et du panneau DMA avant la mesure du tas disponible rétablit un bloc contigu sain de 50 à 64 Ko, éliminant tout battement de profondeur et garantissant une profondeur 4 bits déterministe pour les moteurs TLS.
6. **Consolidation de la Disposition du Tas au Démarrage :** Le pré-positionnement des closures de routes sous `0x3ffee000` préserve le haut de la DRAM pour les buffers d'affichage et réseau.
7. **Cycle de Vie en Deux Étapes (Invariants 15 & 16) :** `deactivate()` non-bloquant sur Core 1 pour la quiescence logique et l'abort de sockets vs `shutdownForDestruction()` sur Core 0 pour la terminaison des tâches et la libération de leur pile.
8. **Consolidation des Transactions Réseau :** Regroupement des cotations en lot et sessions persistantes HTTP/1.1 keep-alive (`net::SecureHttpSession`), ramenant N handshakes isolés à un seul handshake TLS par session.
9. **Architecture de Cache d'Icônes à 3 Niveaux :** Bitmaps RGB565 en RAM (L1), stockage persistant sur SD (L2) et proxy HTTP clair `images.weserv.nl` (L3, décodé via `LitePngDecoder` paginé avec `&output=png` sur `esp32dev` où `AM_CAP_JPEGDEC=0`, ou `JPEGDEC` + `PNGdec` sur cibles ESP32-S3 PSRAM, éliminant les allocations `PNGdec` de ~34 Ko en SRAM interne).

L'analyse architecturale détaillée, les benchmarks et les comparaisons quantitatives de référence sont documentés dans [docs/MEMORY_OPTIMIZATIONS_FR.md](MEMORY_OPTIMIZATIONS_FR.md).

---

## 25. Architecture de Streaming & Résilience DMD Media Showcase V3.1

Les quatre moteurs DMD Media Showcase (`retro_games`, `movie_showcase`, `series_showcase`, `anime_showcase`, adossés à `MediaShowcaseBase`) ainsi que le topper synchronisé en jeu (`FrontendSyncEngine` + `InGameShowcaseEngine`) partagent sans aucune duplication un unique orchestrateur et présentateur de flux — `engines::showcase::ShowcaseStreamPlayer` (`src/engines/showcase/ShowcaseStreamPlayer.{h,cpp}`) — conjuguant une parité de rotation 1:1 avec le Raspberry Pi et un pipeline de streaming Zero-Copy double-cœur adapté aussi bien à la SRAM interne (`esp32dev`) qu'à la PSRAM octale (`esp32s3_waveshare`) :

1. **Gating `turn_evaluated` 1:1 Raspberry Pi & Cession Instantanée de Rotation :**
   - `m_rotationSlotCount` est initialisé immédiatement via `ConfigSnapshotGuard` dans `initialize()` et dès l'entrée de `activate()` avant le premier tick du Core 1.
   - Le Core 0 borne la sonde initiale TCP/MQTT (`<= 800 ms` de connexion au broker + `250 ms` de grâce pour le message retenu `arcadematrix/showcase/{domain}/ready`) et publie les atomiques `m_turnEvaluated`, `m_readyStateReceived` et `m_hasReadyItem`.
   - Lorsqu'un domaine signale `ready: false` ou `Offline` dans une playlist multi-moteurs (`m_rotationSlotCount > 1`), le Core 1 cède le créneau en `0 ms` (`m_finished = true`) sans flasher d'écran transitoire `"Connecting"`/`"Offline"` (avec une grâce bornée à `350 ms` uniquement si `m_consecutiveWarmSkips > 0 && m_itemsPlayedInTurn == 0`). Les tours multi-items (`itemsPlayedInTurn < rotationBudget`) cèdent également en `0 ms` si l'item `N + 1` n'est pas déjà pré-généré.
2. **Découverte Résiliente NAT Docker / Rancher & Repli Automatique `MQTT -> HTTP` dans le Même Tour :**
   - `ShowcaseDiscovery` applique un TTL positif de `120 s` (`5 s` de backoff négatif), conserve la dernière IP saine dans la liste de candidats à l'expiration du TTL, sonde ces candidats **en priorité** avant tout mDNS ou scan de sous-réseau `/24`, et abaisse le plancher de sécurité de `scanLocalSubnet24()` à `6 144 o` afin que les moteurs 8 bits `128x32` actifs puissent retrouver un backend ayant changé d'IP sans blocage.
   - Si Mosquitto (`:1883`) est injoignable ou coupe en cours de tour (ex. Docker/Rancher Desktop redirigeant `:8095` sans `:1883`), `runWorkerLoop()` bascule de manière transparente **dans le même tour** de `acquireItemViaMqtt()` vers `acquireItemViaHttp()` (`GET /api/v1/{domain}/ready` + `POST /api/v1/{domain}/next`).
3. **Parsing JSON Filtré en Flux (Zéro Perte `> 8 Ko`) & Cycle de Vie Binaire du Poster :**
   - `RawMqttJsonReader` et `RawHttpJsonReader` associent `DeserializationOption::Filter` d'`ArduinoJson` à `ScratchSingleBlockAllocator` pour parser les enveloppes directement sur la socket TCP en ignorant `poster_rgb565_b64` et en drainant le reliquat non lu, éliminant tout rejet silencieux au-delà de `8 Ko`.
   - Les posters RGB565 bruts sont récupérés via HTTP (`GET /api/v1/{domain}/poster/{item_id}.rgb565`), maintenus en mémoire pendant toute la phase `Phase::Card` (`900 ms` initiaux + défilement intégral du synopsis + `700 ms` finaux), puis libérés sur Core 0 strictement après la présentation validée d'une trame noire `Phase::StreamBlank` (`m_blankPresentedSeq`).
4. **Décodage Core 1 Zero-Copy `ScopedCanvasGuard` Unifié (`ShowcaseStreamPlayer`), Flux `DMDZ` v2 `16-bit` Sans Perte & `Phase::StreamEndHold` :**
   - `MediaShowcaseBase::allowsOverlay()` retourne `false` durant `Phase::StreamBlank`, `Phase::LiveStream` et `Phase::StreamEndHold` (tout en restant `true` pendant `Phase::Card`), et `InGameShowcaseEngine::allowsOverlay()` retourne `false` pendant toute la lecture Showcase en jeu, garantissant l'invariance inter-trames du buffer linéaire RGB565 `SRAM1` de `CanvasBufferedSurface`. En fin de flux, `Phase::StreamEndHold` (`nextFrameDueInMs() == 0xFFFFFFFFU`, `0` redessin) fige proprement la dernière trame vidéo pendant la purge HTTP `DELETE`, le changement de rotation ou le téléchargement du poster binaire `N + 1`, éliminant tout flash de carte vide sans poster.
   - `ShowcaseStreamPlayer::renderFrameCore1()` pré-valide l'échéance temporelle et la disponibilité d'une trame complète SPSC/preload avant d'instancier `ScopedCanvasGuard` (préservant l'Invariant 17 `_dirty` sur les ticks inactifs et évitant tout déchirement inter-trames), signale sans verrou le besoin de remplissage consommateur (`m_spscConsumerNeedsTopUp` + `shouldRefillSpscRing()`) dès que `availableToRead() < 2U + payloadLen` afin qu'une `FRAME_RAW` `128x32` de `8 195 o` ne se bloque jamais face au seuil de chunk producteur dans un anneau de `8 448 o` (protégé par un watchdog de progression de `5 000 ms`), et décode sur place les opcodes `DMDZ` v2 `16-bit` True-RGB565 sans perte (`0x00..0x04` : `FRAME_DELTA`, `FRAME_SCROLL`, `FRAME_KEY`, `FRAME_SCROLL_2D`, `FRAME_RAW`) avec `0 o` de tampon RGB565 privé côté moteur sur panneaux non pivotés tant dans `MediaShowcaseBase` que dans `FrontendSyncEngine` (repli sur `m_fallbackFrame565` alloué par Core 0 uniquement en géométrie pivotée). Dans `FrontendSyncEngine`, `waitFirstFrameBeforeLive = true` applique la **Late Preemption** (pré-tamponnage de la Frame 0 avant de préempter le marquee actif) et `purgeOnComplete = false` préserve l'item en file sur les cycles `once` / `loop` / `alternating` jusqu'au `DELETE /api/v1/clients/{sync_id}/queue` (`deleteAllShowcaseQueueHttp`).
5. **Transport HTTP/1.1 Direct Adapté au Matériel (Cache SD Auto-Nettoyant `esp32dev` vs 100 % PSRAM `ESP32-S3`) :**
   - **HTTP/1.1 Brut & Purge `DELETE` Explicite :** Toutes les cibles téléchargent le flux sans perte `.rgb565.stream?purge=false&codec=dmdz2` via `DmdzHttpStreamSession` zéro-heap (`<= 1 472 o` en placement-new dans `ioScratch`, `SO_LINGER {1,0}`) puis émettent un `DELETE /api/v1/{domain}/stream/{item_id}.rgb565.stream` (`DmdzStreamClient::notifyHttpStreamPurge`) une fois la lecture locale achevée.
   - **`esp32dev` (`!m_hasPsram` — Cache SD `25 MHz` Auto-Nettoyant + Anneau SPSC Atomique `8 448–9 216 o`) :** Ouvre `/cache/showcase_live.dmdz` (`MediaShowcaseBase`) ou `/cache/showcase_sync.dmdz` (`FrontendSyncEngine`) via `ScopedSdCacheFile::openReadWrite()` (`O_RDWR | O_CREAT | O_TRUNC`), télécharge le flux `DMDZ` v2 sur la carte SD `25 MHz` en parallèle de la phase `Phase::Card` (`0 o` d'allocation tas pendant le téléchargement), ferme la socket TCP avant la Frame 0 (**zéro trafic Wi-Fi et zéro pression `pbuf` `lwIP` pendant la lecture**), alimente le Core 1 depuis la SD via un `DmdzSpscByteRing` de `8 448–9 216 o` (`> 8 195 o`, taille maximale d'une `FRAME_RAW` `128x32`) pour un décodage atomique en 1 tick, puis supprime de manière déterministe (`sd.remove`) le fichier `.dmdz` via `ScopedSdCacheFile::closeAndRemove()` en fin normale, erreur, `WebUiYield` ou interruption de rotation (`0` fichier résiduel sur la SD). Repli propre sur l'affichage Carte seule si aucune carte SD n'est montée.
   - **`ESP32-S3` (`m_hasPsram` — 100 % PSRAM, Strictement `0` Accès Carte SD, Parité Raspberry Pi) :** N'accède jamais à la carte microSD (fonctionne à l'identique même sans carte SD insérée). Ouvre la socket HTTP `GET` **une seule fois** dès `Phase::Card` et inspecte `Content-Length` face à `maxPreloadPsram = min(4 Mo, freePsram - 1,5 Mo)` : les clips `<= maxPreloadPsram` sont pré-chargés en `MALLOC_CAP_SPIRAM` durant `Phase::Card` avec fermeture TCP avant la Frame 0 (`PsramPreload`, **zéro Wi-Fi pendant la lecture**, libéré dès la sortie) ; les clips HD géants `> maxPreloadPsram` (ex. `256x64` jusqu'à `16+ Mo`) conservent la socket HTTP **déjà ouverte** et streament à travers un `DmdzSpscByteRing` de `1 Mo` (`1 048 576 o`) en PSRAM.
6. **Isolation FrontendSync en Jeu, Repli sur le Titre & Protocole d'Abandon Multi-Processus :**
   - **Créneau Éphémère Dédié (`{dmd_id}_sync`) :** `ShowcaseDiscovery::formatClientId("games", W, H, true, ...)` génère un identifiant compagnon dédié `esp32_<MAC6>_games_<WxH>_sync`, isolant totalement les requêtes `play_now` en jeu de `FrontendSyncEngine` des créneaux de rotation autonome `MediaShowcaseBase` (`esp32_<MAC6>_games_<WxH>`). Les écouteurs de rotation autonome ignorent explicitement les topics `*_sync/command`, tandis que `FrontendSyncEngine` ne se réveille que sur `dmd_showcase/clients/*_sync/command` correspondant à son préfixe matériel MAC.
   - **Double Recherche (`query` + `fallback_query`) :** Le slot sans verrou `InGameJobSlot` (`system`, `game`, `title`, `token`, `active`, `cancelRemote`) transmet à la fois `query` (basename de la ROM) et `fallback_query` optionnel (`title`, titre lisible du jeu extrait de `Game=` dans `/tmp/es_state.inf` sous Recalbox ou des arguments `$5` / `$3` sous Batocera lorsqu'il diffère de `game`) avec `mode: "play_now"` et `mark_seen: false` vers `POST /api/v1/clients/{sync_id}/queue/async`.
   - **Zéro Trafic Réseau en Navigation Menu (`m_remoteSyncDispatched`) :** `m_remoteSyncDispatched` n'est armé **que** lorsqu'une session `playing` soumet un job Showcase en jeu (`startInGameShowcaseSession()`). Le défilement rapide des menus EmulationStation (`browsing`) tant que `m_remoteSyncDispatched == false` court-circuite immédiatement `cancelInGameShowcaseSession()`, garantissant **`0` requête HTTP `POST` et `0` requête HTTP `DELETE`** pendant la navigation (`100 %` local à `0 ms` sur carte SD).
   - **Abandon Déterministe `DELETE /api/v1/clients/{sync_id}/queue` & `SO_LINGER {1, 0}` :** Dès que le joueur quitte une partie (`browsing` ou `stopped`), lance un nouveau jeu qui remplace le précédent (incrément de génération `m_playSessionToken`), atteint le délai maximal de préparation de `120 s` (`INGAME_QUEUE_READY_TIMEOUT_MS = 120000U`), ou termine un cycle `once`, le Core 0 (`SyncShowcaseWkr`) invoque une unique fois `deleteAllShowcaseQueueHttp()` (`net::sendHttpDeleteOneShotAbort` sur `RawMqttSocket` avec `SO_LINGER {1, 0}` zéro `TIME_WAIT`, `0 o` sur le tas) vers `DELETE /api/v1/clients/{sync_id}/queue` et réinitialise `m_remoteSyncDispatched = false`.
   - **Terminaison Serveur des `1..N` Arbres de Processus Workers & Invariance Core 1 :** Côté `dmd_media_showcase`, `DELETE /api/v1/clients/{sync_id}/queue` annule les jobs en attente **et** termine immédiatement tous les `1..N` groupes de processus workers OS actifs (`dmd_show_converter` / `dmd_gif_converter`, `ffmpeg`, `yt-dlp`) enregistrés sous `{sync_id}` sans casser `ProcessPoolExecutor`. Le Core 1 (`InGameShowcaseEngine`) demeure `100 %` intouché (`0` E/S réseau, `0` allocation dynamique et `0` `std::mutex` sur Core 1).

```mermaid
sequenceDiagram
    participant Console as Console (Recalbox / Batocera)
    participant MQTT as MQTT (system/playing/#)
    participant Core0 as ESP32 Core 0 (ShowcaseSync)
    participant Core1 as ESP32 Core 1 (60 FPS HUB75)
    participant Server as Serveur Showcase (1..N Groupes Workers)

    Note over Console,Core1: Navigation Menu (m_remoteSyncDispatched = false, 0 trafic HTTP DELETE)
    Console->>MQTT: Publie status=browsing, game=mslugx, system=neogeo
    MQTT->>Core0: Anti-rebond 150 ms + lecture marquee SD local
    Core0->>Core1: Affiche /pixelcade/neogeo/mslugx.png en 0 ms

    Note over Console,Server: Lancement de Jeu (Slot {dmd_id}_sync isolé + Double recherche titre)
    Console->>MQTT: Publie status=playing, game=mslugx, title=Metal Slug X, system=neogeo
    MQTT->>Core0: Arme m_remoteSyncDispatched = true + InGameJobSlot (token++)
    Core0->>Core1: Maintient le marquee local sur HUB75 (Late Preemption)
    Core0->>Server: POST /api/v1/clients/{sync_id}/queue/async (query=mslugx, fallback_query=Metal Slug X)
    Server-->>Server: Lance 1..N groupes de processus workers (dmd_show_converter, ffmpeg, yt-dlp)
    Server-->>MQTT: Publie dmd_showcase/clients/{sync_id}/command (play_now)
    MQTT-->>Core0: Réveille SyncShowcaseWkr (échéance max de préparation 120 s)
    Core0->>Server: GET /api/v1/games/stream/{item_id}.rgb565.stream?purge=false&codec=dmdz2
    Core0->>Core1: Tamponne Frame 0 puis active InGameShowcaseEngine (Zero-Copy DMDZ v2)

    Note over Console,Server: Sortie de Jeu / Nouveau Lancement / Timeout 120 s / Fin cycle Once
    Console->>MQTT: Publie status=browsing ou status=stopped
    MQTT->>Core0: Positionne cancelRemote = true et m_remoteSyncDispatched = false
    Core0->>Core1: Relâche InGameShowcaseEngine (reprise 0 ms, 0 blocage Core 1)
    Core0->>Server: DELETE /api/v1/clients/{sync_id}/queue (SO_LINGER {1,0}, 0 TIME_WAIT)
    Server-->>Server: Vide la file sync + termine les 1..N arbres de processus workers de {sync_id}
```


