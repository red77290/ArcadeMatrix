🇬🇧 [English](ARCHITECTURE.md) | 🇫🇷 [Français](ARCHITECTURE_FR.md) | 🇪🇸 Español

# Visión General de la Arquitectura (ESP32 — C++ / FreeRTOS)

Este documento es la referencia **exhaustiva y profunda** de la arquitectura de ArcadeMatrix en ESP32 & ESP32-S3 (desarrollado en **C++** con **FreeRTOS**). Detalla la filosofía de diseño, el contrato `IEngine`, el registro de autodescubrimiento `EngineRegistry` & `EngineRegistrar`, el ciclo de vida "Lazy-Once", el pipeline de configuración autorreparador (`ConfigSanitizer`), la interfaz WebUI dinámica basada en esquemas, el `DisplayArbiter`, el compositor de superposiciones transversales (`OverlayManager` para MUGEN Fighter), el modelo de subprocesos de doble núcleo, y los subsistemas autónomos de Audio y Giroscopio.

> Si desea **añadir** un motor o un campo de configuración, consulte [DEVELOPER.md](DEVELOPER_ES.md). Este documento explica el **por qué** y el **cómo** del sistema.

---

## Tabla de Contenidos

1. [Filosofía: Restricciones Embebidas y Cero Churn de Memoria](#1-filosof%C3%ADa-restricciones-embebidas-y-cero-churn-de-memoria)
2. [Mapa de Componentes de Alto Nivel](#2-mapa-de-componentes-de-alto-nivel)
3. [El Contrato del Motor (Modelo `IEngine`)](#3-el-contrato-del-motor-modelo-iengine)
4. [Autodescubrimiento: Registry, Registrar, Handlers y Gating](#4-autodescubrimiento-registry-registrar-handlers-y-gating)
5. [Ciclo de Vida de Instancia "Lazy-Once"](#5-ciclo-de-vida-de-instancia-lazy-once)
6. [Modelo de Configuración: `/config/` → Instancias](#6-modelo-de-configuraci%C3%B3n-config--instancias)
7. [Autorreparación: El `ConfigSanitizer`](#7-autorreparaci%C3%B3n-el-configsanitizer)
8. [Propagación y Recarga en Caliente sin Reinicio](#8-propagaci%C3%B3n-y-recarga-en-caliente-sin-reinicio)
9. [WebUI Dinámica y Endpoints de Opciones](#9-webui-din%C3%A1mica-y-endpoints-de-opciones)
10. [Arquitectura de Internacionalización (i18n) y Fuente Única](#10-arquitectura-de-internacionalizaci%C3%B3n-i18n-y-fuente-%C3%BAnica)
11. [Capa de Abstracción de Hardware (`HardwareHAL`) y Gating](#11-capa-de-abstracci%C3%B3n-de-hardware-hardwarehal-y-gating)
12. [El Árbitro de Pantalla y Runtime de Pantalla (`DisplayArbiter`, `DisplayRuntime`)](#12-el-%C3%A1rbitro-de-pantalla-y-runtime-de-pantalla-displayarbiter-displayruntime)
13. [Configuración Lock-Free SRSW Probada Formalmente (`ConfigSnapshot`)](#13-configuraci%C3%B3n-lock-free-srsw-probada-formalmente-configsnapshot)
14. [El Compositor de Superposiciones Transversales (`OverlayManager`)](#14-el-compositor-de-superposiciones-transversales-overlaymanager)
15. [Ejecución en Doble Núcleo y Aislamiento FreeRTOS](#15-ejecuci%C3%B3n-en-doble-n%C3%BAcleo-y-aislamiento-freertos)
16. [Subsistema de Audio Autónomo (`AudioHub` y `AudioOutputHAL`)](#16-subsistema-de-audio-aut%C3%B3nomo-audiohub-y-audiooutputhal)
17. [Orientación Giroscópica (`GyroHAL` y `DisplayOrientationManager`)](#17-orientaci%C3%B3n-girosc%C3%B3pica-gyrohal-y-displayorientationmanager)
18. [Superficie API REST HTTP](#18-superficie-api-rest-http)
19. [Metadatos de Compilación y Telemetría](#19-metadatos-de-compilaci%C3%B3n-y-telemetr%C3%ADa)
20. [Arquitectura Multirresolución y Geometría Declarativa](#20-arquitectura-multirresoluci%C3%B3n-y-geometr%C3%ADa-declarativa)
21. [Contrato de Propiedad y Fronteras del Plano de Control](#21-contrato-de-propiedad-y-fronteras-del-plano-de-control)
22. [Arquitectura de Validación y Framework de Pruebas](#22-arquitectura-de-validaci%C3%B3n-y-framework-de-pruebas)
23. [Superficie de Dibujo, Seguimiento de Estado Dirty e Invariantes de Memoria](#23-superficie-de-dibujo-seguimiento-de-estado-dirty-e-invariantes-de-memoria)
24. [Pipeline de Presentación Dinámico y Arquitectura de Optimización de Memoria](#24-pipeline-de-presentaci%C3%B3n-din%C3%A1mico-y-arquitectura-de-optimizaci%C3%B3n-de-memoria)
25. [Arquitectura de Streaming y Recuperación DMD Media Showcase V3.1](#25-arquitectura-de-streaming-y-recuperaci%C3%B3n-dmd-media-showcase-v31)

---

## 1. Filosofía: Restricciones Embebidas y Cero Churn de Memoria

El ESP32 estándar dispone de unos 320 KB de SRAM interna (y hasta 8 MB de PSRAM en ESP32-S3). El controlador de matriz LED HUB75 consume una cantidad importante de memoria DMA y requiere tiempos muy precisos para evitar parpadeos.

- **Asignar una vez, mutar en el sitio:** Búferes y matrices de animación se asignan en `initialize()` y se reutilizan en cada cuadro.
- **Ciclo de vida "Lazy-Once":** Un motor solo se instancia cuando su configuración se muestra por primera vez y se mantiene en memoria durante la ejecución.
- **Aislamiento de núcleos:** El Núcleo 1 está dedicado al renderizado gráfico en tiempo real, mientras que el Núcleo 0 maneja la red, `AsyncWebServer`, mDNS, decodificadores de audio y sensores.
- **Las funciones transversales son Overlays, NO Engines:** MUGEN Fighter reside en `OverlayManager`, manteniendo la pureza de `EngineRegistry`.

---

## 2. Mapa de Componentes de Alto Nivel

```mermaid
flowchart TD
    subgraph Boot["Inicio (Núcleo 1)"]
        MAIN["main.cpp (setup)"] --> HAL["HardwareHAL.begin() (Sondas I2C e I2S)"]
        HAL --> CFG["ConfigLoader::load() + ConfigSanitizer::sanitize()"]
        CFG --> REG["EngineRegistrar::registerAll()"]
        REG --> RM["RotationManager::begin()"]
        RM --> ARB["DisplayArbiter"]
    end

    subgraph Core0["Núcleo 0: Red y Servicios"]
        WS["AsyncWebServer (Puerto 80)"]
        WS --> API["API REST (/api/v1/*, /api/engines, /api/instances)"]
        API --> SAN["ConfigSanitizer"]
        SAN --> SAVE["ModularConfigManager (/config/*.json)"]
        SAVE --> WSC["WorkingSetCache (Caché RAM Flyweight)"]
        MDNS["Respondedor mDNS"]
        AH["AudioHub (Árbitro de Audio en Segundo Plano)"]
        AH --> AHAL["AudioOutputHAL (DAC I2S TX)"]
    end

    subgraph Core1["Núcleo 1: Bucle de Renderizado (FreeRTOS)"]
        LOOP["main.cpp (loop)"] --> ARB_EVAL["DisplayArbiter::evaluate()"]
        ARB_EVAL --> RM_LOOP["RotationManager::loop() (Lazy-Once)"]
        RM_LOOP --> ENG["IEngine Activo (update + render)"]
        ENG --> SURFACE["IDrawingSurface (DirectDma / CanvasBuffered)"]
        RM_LOOP --> OV["OverlayManager::render() (Paso Fighter)"]
        OV --> SURFACE
        SURFACE --> PRESENT["present() (Hub75BulkEncoder / FastBlit)"]
        PRESENT --> DMA["Salida DMA hacia LEDs HUB75"]
    end

    API -.->|"actionMutex queue (RECREATE_INSTANCE / NOTIFY_CONFIG)"| RM
    SAVE -.->|"ConfigLoader recarga en caliente"| RM_LOOP
```

---

## 3. El Contrato del Motor (Modelo `IEngine`)

Cada motor implementa la interfaz `IEngine` (`include/core/EngineContract.h`):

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

## 4. Autodescubrimiento: Registry, Registrar, Handlers y Gating

1. Cada motor encapsula sus metadatos, su esquema `ConfigSchema`, sus requisitos de hardware `EngineRequirements` y su fábrica en un `IEngineDescriptorHandler`.
2. Al iniciar, `EngineRegistrar::registerAll()` delega la verificación de viabilidad a `CompatibilityEvaluator` (`src/core/CompatibilityEvaluator.h`), que evalúa `hardwareHAL.capabilities()` y la geometría activa.
3. Solo los motores soportados se registran como activos en `EngineRegistry`. Los no compatibles se marcan con `available: false` y un motivo descriptivo para la WebUI.

### Modelo Canónico de Compatibilidad (Única Fuente de Verdad)

ArcadeMatrix V4 prohíbe terminantemente la duplicación de algoritmos de compatibilidad entre lenguajes. El componente C++ `CompatibilityEvaluator` es la **única autoridad fuente de verdad**:

```mermaid
flowchart TD
    EVAL["C++ CompatibilityEvaluator (Autoridad Canónica Única)"]
    EVAL -->|"Evaluación Dinámica Core 0"| ESP["WebServerAPI ESP32 (/api/engines)"]
    EVAL -->|"Ejecución Nativa Anfitrión (macOS / Linux)"| CLI["Binario matrix_generator"]
    ESP -->|"Doble Filtro (UI + Gating)"| UI["Catálogo WebUI (data/index.html)"]
    CLI -->|"Artefacto JSON"| PY["scripts/generate_engine_matrix.py"]
    PY -->|"Generación y Validación CI (--check)"| DOC["docs/ENGINE_COMPATIBILITY_MATRIX.md"]
```

- **Filtro Nivel 1 (Catálogo WebUI y ReferenceCapability):** El catálogo (`/api/engines`) evalúa los motores en `EvaluationMode::ReferenceCapability` contra el perfil estático de referencia `ReferenceMemoryProfile` (calificación en reposo). Esto garantiza la invariancia total del catálogo ante la presión de memoria volátil del Core 1 (como la decodificación de GIFs). Los motores incompatibles se muestran deshabilitados con una insignia `🚫 Incompatible: <motivo>` y diagnósticos detallados.
- **Filtro Nivel 2 (Seguridad Runtime sobre Pipeline Solicitado):** Los endpoints `POST /api/rotation` y `POST /api/instances` evalúan los motores contra el *pipeline destino solicitado* (`targetPipeline`) y no contra el pipeline activo, en modo `ReferenceCapability` para eliminar bloqueos mutuos durante las transiciones desde motores pesados hacia motores base.
- **Validación CI Continua:** Toda adición o modificación de un motor exige actualizar `test/native/tools/matrix_generator.cpp` y ejecutar `scripts/generate_engine_matrix.py`. La conformidad de [docs/ENGINE_COMPATIBILITY_MATRIX.md](ENGINE_COMPATIBILITY_MATRIX.md) se comprueba en CI mediante `scripts/validate_docs.py`.

### Concurrencia HTTP Declarativa y Prevención de Inanición de Sockets LwIP

La pila de red (LwIP en Core 0) comparte la DRAM interna con los periféricos de hardware. Para prevenir la inanición de sockets durante ciclos gráficos intensivos (p. ej. reproducción de GIFs):
1. **Declaración del Firmware (`/api/hardware`):** El firmware anuncia `capabilities.http.recommendedConcurrency` (1 en `ESP32_STD`, 3 en `WAVESHARE_S3`).
2. **Cola Frontend `HttpRequestQueue` (`data/index.html`):** La WebUI inicia con concurrencia 1 y se modula dinámicamente. La cola engloba **estrictamente la operación de red `fetch()`**; el análisis JSON, los callbacks y el renderizado DOM se ejecutan asíncronamente fuera de la cola.

### Ciclo de Transición y Safe Fallback Estático

Las transiciones siguen un ciclo atómico:
`deactivate(old) -> liberación de RAM transitoria -> initialize(new) -> activate(new)`

Si la asignación de memoria falla durante `initialize(new)`:
- El sistema activa un **Safe Fallback calificado estáticamente** (0 PSRAM, 0 audio, 0 red, $\le 2$ KB acotados).
- Nunca se intenta reasignar el motor pesado descartado, garantizando la permanencia ininterrumpida de la pantalla.
- La configuración persistente (`/config/*.json`) se guarda únicamente tras la activación exitosa.

---

## 5. Ciclo de Vida de Instancia "Lazy-Once"

- **Instanciación Perezosa:** Creado únicamente en la primera visualización.
- **Caché Permanente:** La instancia permanece en memoria en `activeEngines[instance_id]`.
- **Transiciones Limpias:** Llamadas a `deactivate()` y luego `activate()` en cada cambio de rotación.

---

## 6. Modelo de Configuración: `/config/` → Instancias

ArcadeMatrix utiliza una arquitectura de configuración modular aislada por dominio en `/config/` (`network.json`, `hardware.json`, `system.json`, `playlist.json` e `instances/<id>.json`), unificada en memoria en `SystemConfig`:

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

## 7. Autorreparación: El `ConfigSanitizer`

Valida la configuración en cada guardado o inicio:
- Relleno de valores por defecto ausentes.
- Acotado automático (`clamp`) de valores numéricos.
- Eliminación de entradas de rotación huérfanas.

---

## 8. Propagación y Recarga en Caliente sin Reinicio

Las modificaciones de configuración se aplican de forma dinámica:
- `NOTIFY_CONFIG_CHANGED`: La instancia recibe `onConfigChanged()` para releer sus valores in situ.
- `RECREATE_INSTANCE`: La instancia se recrea limpiamente si cambian búferes críticos.

---

## 9. WebUI Dinámica y Endpoints de Opciones

La WebUI no contiene ningún formulario codificado de forma rígida. Consulta `GET /api/engines` para generar automáticamente los campos y usa `options_endpoint` para rellenar desplegables dinámicos.

---

## 10. Arquitectura de Internacionalización (i18n) y Fuente Única

Soporte nativo de inglés, francés y español:
- Diccionarios centralizados en `src/core/I18n.cpp`.
- Esquemas canónicos en inglés con traducción automática en la WebUI según `config.system.lang`.

---

## 11. Capa de Abstracción de Hardware (`HardwareHAL`) y Gating

- **Cableado 100% Congelado:** Los pines definidos en `HardwareProfile.h` son **estrictamente inmutables**.
- **Instantánea de Capacidades (`AudioCapabilities`):**
  ```cpp
  struct AudioCapabilities {
      bool input = false;          // Micrófono I2S
      bool output = false;         // DAC I2S
      bool fullDuplex = false;      // Soporte simultáneo RX + TX
      uint32_t maxSampleRate = 44100;
      uint8_t maxChannels = 2;
      bool bluetoothClassic = false;
      bool psram = false;
  };
  ```

---

## 12. El Árbitro de Pantalla y Runtime de Pantalla (`DisplayArbiter`, `DisplayRuntime`)

ArcadeMatrix separa estrictamente la decisión de arbitraje de la ejecución del ciclo de vida de los motores:
1. **Carga WebUI Cold-SPA en ESP32 sin PSRAM con SRAM Baja (`WEBUI_SYNC`)** (Prioridad 110, `TIMED` 2.4s).
2. **Alertas de Emergencia / OTA (`ALERT`)** (Prioridad 100).
3. **Celebración en Vivo de Logros RA / Récords Top 3 (`SYNC_CELEBRATION`)** (Prioridad 55, `TIMED`).
4. **Visualizador de Audio / Petición de Motor Activo (`VISUALIZER`)** (Prioridad 50).
5. **Flujo Showcase In-Game / Tarjetas Compañero (`INGAME_SHOWCASE`)** (Prioridad 45, `UNTIL_CANCELLED`).
6. **Interrupciones en Tiempo Real: Mensajes / Alertas MQTT (`MQTT`)** (Prioridad 40).
7. **Marquesina Frontend Arcade / GIF Forzado (`MARQUEE` / `GIF`)** (Prioridad 30 / 20).
8. **Carrusel de Rotación Activo: Reloj, Clima, Agenda, Música (`ROTATION`)** (Prioridad 10, `PERSISTENT`).

- **Cola de Comandos SPSC Lock-Free:** El Núcleo 0 envía peticiones asíncronas mediante `submitRequest()` y `cancelRequest()` hacia un búfer circular sin bloqueos (`LockFreeSPSCQueue<ArbiterCommand, 16>`), serializadas entre productores mediante `producerMutex` en el Núcleo 0.
- **Consumidor Único en Núcleo 1:** `DisplayArbiter::evaluate()` drena los comandos y resuelve prioridades en $O(1)$ con **CERO mutex** y **CERO asignaciones dinámicas**.
- **Propiedad del Ciclo de Vida (`DisplayRuntime`):** Gestiona las transiciones explícitas (`PREEMPT`: `pause(old) -> push(old) -> activate(new)`, `RESUME`: `deactivate(old) -> pop(prev) -> resume(prev)`, `REPLACE`: `deactivate(old) -> activate(new)`) sobre una pila acotada `PreemptionStack<PreemptionEntry, 4>`.

---

## 13. Configuración Lock-Free SRSW Probada Formalmente (`ConfigSnapshot`)

Para eliminar condiciones de carrera entre núcleos y evitar bloqueos mutex en el bucle crítico de renderizado del Núcleo 1:
- **Máquina de 4 Estados Atómicos (`SlotState`):** `ConfigLoader` gestiona 3 búferes físicos de instantáneas mediante estados atómicos explícitos: `FREE`, `WRITING`, `PUBLISHED` y `READING`.
- **Reserva Linealizable mediante Bucle CAS (Núcleo 1):** `ConfigSnapshotGuard guard = config.acquireSnapshot();` ejecuta un bucle CAS atómico `compare_exchange_weak(PUBLISHED, READING)` con semántica acquire. El acceso al payload es estrictamente imposible antes del éxito del CAS.
- **Reciclaje Seguro y Publicación Diferida (Núcleo 0):** Si los 3 slots están ocupados (`READING + PUBLISHED + WRITING`), el escritor activa `_publishPending = true;` y retorna inmediatamente sin espera activa ni `yield()`, consolidando la publicación en cuanto un slot vuelve a `FREE`.

---

## 14. El Compositor de Superposiciones Transversales (`OverlayManager`)

- Renderizado superpuesto después del pase gráfico del motor de fondo.
- Decodificación de secuencias de sprites comprimidos `.fgt.gz` para luchadores MUGEN.
- Activación por elemento de rotación en `config.rotation[i].overlays.fighter`.
- **Fighter es un overlay transversal, NO un engine en `EngineRegistry`.**
- **Aislamiento de Overlays por Motor (`allowsOverlay()`):** Los motores de alta tasa de cuadros (`GifEngine`) anulan `bool allowsOverlay() const override { return false; }`, evitando sobrecarga de composición y preservando un renderizado superior a 30 FPS en animaciones fluidas.
- **Renderizado Transparente No Destructivo:** Los overlays (`FighterEngine`) se dibujan exclusivamente mediante trazado de píxeles transparentes (`if (color != anim->transparentColor) matrix->drawPixel(...)`). Nunca borran cuadros delimitadores anteriores con rectángulos negros opacos (`fillRect(..., 0)`), manteniendo intactos los dígitos del reloj y el fondo subyacente.

---

## 15. Ejecución en Doble Núcleo y Aislamiento FreeRTOS

- **Núcleo 0:** Tareas asíncronas (Web, Audio, Sensores, Análisis FFT).
- **Núcleo 1:** Renderizado LED a 60 FPS, DMA, Overlay, Lógica visual. La regulación de cuadros mediante `FrameScheduler` respeta los retardos GIF al milisegundo en vez de redondearlos al tick de 16 ms.

### Estrategia TLS / mbedTLS: 100% SRAM Interna, Nunca PSRAM

Una iteración anterior enrutaba las asignaciones dinámicas de mbedTLS a la PSRAM mediante un hook `mbedtls_platform_set_calloc_free()` personalizado, buscando liberar la SRAM interna para el DMA de la pantalla. **Las pruebas en hardware real demostraron que esto corrompe la pantalla**: el framebuffer HUB75 también reside en PSRAM en esta placa, y los búferes de registro TLS de mbedTLS (~32 KB) compiten por la misma caché PSRAM que el motor GDMA de HUB75, apagando la pantalla en segundos. Este allocador (`MbedTlsAllocator`) fue **revertido y eliminado**; mbedTLS vuelve a usar el allocador estándar 100% SRAM interna, igual que en `v3.1.0`.

La integridad de la pantalla tiene prioridad estricta sobre la fiabilidad TLS. Como mitigación, cada punto de conexión TLS del firmware (Dashboard, Crypto, Bolsa, Spotify, Google Cast, Artwork, GNews, etc.) ahora serializa su negociación TLS mediante un mutex global (`NetworkBudget::ScopedTlsHandshakeLock`), de forma que solo una negociación TLS puede estar en curso a la vez en todo el sistema, acotando la demanda pico de SRAM interna. El umbral de admisión (`freeInternal >= 45 KB` y capacidad verificada de doble búfer de 16.5 KB / combinado >= 34.5 KB para cubrir simultáneamente los búferes in/out de mbedTLS) se revalida de forma atómica dentro del propio bloqueo, justo después de adquirirlo, para cerrar una posible condición de carrera TOCTOU entre la verificación de presupuesto y la adquisición del mutex.

**Mitigación de admisión fiable:** las descargas de carátulas en `ArtworkService` usan miniaturas `=w64-h64-c` limitadas a 16 KB en el CDN de Google para proteger el ancho de banda GDMA de la PSRAM, y el Core 1 consume snapshots POD inmutables sin bloqueos ni asignaciones en el hot path. Si la SRAM interna está fragmentada por otros motores, `canStartTlsSession()` deniega limpiamente la admisión (`result=REJECTED_BY_BUDGET`), evitando el fallo `MBEDTLS_ERR_SSL_ALLOC_FAILED (-32512)`. Google Cast reintenta mediante backoff exponencial sin desestabilizar el sistema.

**Actualización validada en hardware (ESP32 clásico sin PSRAM, 128x32 ; `logBoot7`-`logBoot12`):**
- **Consolidación de Zona de Sistema Persistente (Paso 3):** Driver Wi-Fi, asociación STA, negociación DHCP, servidores DNS, respondedor mDNS (tarea de 4 KB), cliente SNTP, rutas de `WebServerAPI` (~70 clausuras con tarea worker `async_tcp` de 8 KB), `AudioHub` y `Core0LifecycleDispatcher` ("Lifecycle0", tarea de 3 KB) se inicializan estrictamente *antes* de `matrixEngine.begin()`. Esto agrupa todas las asignaciones permanentes del sistema en la DRAM inferior (`0x3ffe0000..0x3ffee000`), eliminando definitivamente los bloques supervivientes intermedios que atrapaban los búferes DMA.
- **Zona de Sandbox Volátil y Teardown-Then-Measure:** Los planos de bits DMA de Matrix y los búferes de trabajo operan exclusivamente en la DRAM superior (`0x3ffee000..0x3fffffff`). Al cambiar de motor en `RotationManager`, el motor saliente se desactiva sin supervivientes (`GifEngine` limpiando `lastPlayedGif` y rotando `m_configuredFolders`) y libera su panel (`releasePanel()`). La Zona de Sandbox se vacía por completo y se fusiona en un bloque ininterrumpido de **50.000 B a 65.000 B** (cero bytes de fuga verificados en rotaciones: ~72 KB de heap interno libre recuperados de forma idéntica).
- **Admisión Determinista y Blindaje de Bitplanes:** `PipelineSelectionPolicy` evalúa los motores entrantes sobre este sandbox unificado utilizando `NetworkBudget::TLS_MIN_LARGEST_BLOCK` (16.717 B). `DashboardEngine` y `CryptoEngine` se admiten de forma fiable en 4 bits nativos (`requested=4, effective=4 bits`), erradicando oscilaciones de profundidad (8 -> 4 -> 2 bits), mientras que `AnimatedGIF` (24.172 B contiguos) y los modos de doble búfer de 8 bits se asignan con total fiabilidad.
- **Precarga en Ventana de Transición y Desacople de Presentación:** Se eliminan los bloqueos síncronos TLS en Core 1 durante la presentación activa. En `DisplayRuntime::maybeReconfigurePipelineFor()`, antes de asignar el nuevo panel, `targetEngine->prefetchData()` se ejecuta en la ventana limpia con DMA liberado (donde hay 70 a 90 KB libres). `StockEngine` y `CryptoEngine` invocan `fetchCombined()` para obtener cotizaciones y velas históricas en una sola sesión TLS keep-alive. Durante la presentación, `update()` renderiza estrictamente desde la caché en RAM sin llamadas TLS bloqueantes, y las operaciones TLS en presentación activa quedan bloqueadas por `NetworkBudget::canStartTlsSession()` exigiendo `largest >= TLS_MIN_COMBINED_BLOCK` (40 KB).

#### Segregación de Dominios de Memoria y Prioridad a PSRAM para Búferes Grandes
Para evitar que consumidores de red concurrentes (AsyncWebServer / AsyncTCP sirviendo WebUI) y motores criptográficos (Google Cast mbedTLS) agoten los buffers de LwIP y provoquen abortos de sockets por software (`ECONNABORTED = 113`):
1. **JSON de la Aplicación en PSRAM:** Todos los endpoints y esquemas REST en `WebServerAPI` instancian `SpiRamJsonDocument` en vez de `DynamicJsonDocument`, derivando árboles JSON y cadenas hacia el pool de 15 MB de PSRAM. Los búferes de transporte de AsyncTCP y LwIP permanecen en la DRAM interna.
2. **Búfer de Canvas Gráfico en PSRAM:** Los búferes gráficos fuera de DMA directo (como el canvas de 32 KB de `GifEngine`) priorizan la asignación en PSRAM (`MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT`), liberando más de 32 KB de DRAM interna permanente al inicio.
3. **Presentación en Modo Dual: Shadow Buffer vs. FastBlit en Ráfaga de Filas (`GifEngine::blitCanvas` y `FastMatrixPanel::blitCanvas565`):**
   Con el búfer DMA HUB75 alojado en PSRAM en paneles de 256×64, cada `drawPixel()` incurre en una lectura-modificación-escritura más un volcado de caché por plano de color. Escribir un cuadro completo de 256×64 mediante píxeles dispersos tardaba ~68 ms y limitaba la animación a 7–14 FPS. ArcadeMatrix implementa una estrategia dual:
   - **Delta Blit con Shadow Buffer ($< 400$ píxeles modificados):** Para animaciones de baja dinámica o arte estático, `GifEngine` mantiene una copia espejo en PSRAM del último envío al búfer DMA y solo actualiza los píxeles modificados.
   - **FastBlit por Ráfaga de Filas ($\ge 400$ píxeles modificados, ~2.4% de la pantalla):** Para vídeo en movimiento, fondos arcade continuos (Metal Slug, Dragon Ball Z) y escenas de acción rápida, el motor conmuta automáticamente a `FastMatrixPanel::blitCanvas565()`. Esto evita 131.072 accesos dispersos de 16 bits convirtiendo líneas completas en ráfagas secuenciales escritas directamente en las palabras de planos DMA del back-buffer. La latencia de volcado cae de ~68 ms a **~26 ms**, desbloqueando **30 a 33+ FPS** estables en paneles de 256×64.
4. **Tablas de Profundidad de Color CIE 1931 Escaladas (`initLuts(depth)`):**
   Cuando la biblioteca HUB75 compila con tabla nativa de 8 bits, configurar una profundidad menor (`colorDepth < 8`, ej. 5 o 6 bits por canal) provoca que los valores altos de brillo ($\ge 64$ o $32$) se desborden módulo $2^{\text{depth}}$, corrompiendo colores claros y gradientes. `FastMatrixPanel::initLuts(depth)` precalcula tablas de luminancia corregidas por gamma escaladas a $(1 \ll \text{depth}) - 1$ con redondeo aritmético (`(lumConvTab_8bit[val] + round) >> (8 - depth)`). Esto permite operar con **5 bits** de forma segura: el búfer DMA se reduce de 262 KB a 163 KB, la tasa de refresco alcanza 120 Hz sin truncar bits PWM (`lsbMsbTransitionBit`), y se eliminan las pausas de cuadros de Core 1 en relojes complejos.
5. **Borrado de Pantalla sin Parpadeos (`FastMatrixPanel::fillScreen(0)`):**
   `fillScreen(0)` abre casi cada cuadro de los motores. La función original `setBrightness8()` escribe pulsos de modulación OE tanto en el **búfer 0 como en el búfer 1**. En modo de doble búfer, alterar el búfer frontal mientras GDMA transmite activamente los datos a los LEDs produce desgarro horizontal y parpadeo de barrido (análogo a la interferencia PWM en Raspberry Pi). `FastMatrixPanel::fillScreen(0)` enmascara directamente los bits de color (`ptr[x] &= BITMASK_RGB12_CLEAR`) exclusivamente en el **búfer trasero (`m_back`)** en $\sim 0.8\text{ ms}$, preservando las líneas OE, LAT y de dirección sin tocar el búfer frontal en emisión.
6. **Aislamiento de Núcleo y Pila de AsyncTCP:** La tarea de servicio `async_tcp` se dimensiona en 8192 bytes y se fija estrictamente al Core 0 (`CONFIG_ASYNC_TCP_RUNNING_CORE=0`), aislando callbacks de red del hot-path de 60 FPS del Core 1.
7. **Backoff de Reconexión de Google Cast:** Las reconexiones aplican backoff exponencial (5s, 10s, 20s, 60s) inicializado ante la caída de sesión, evitando tormentas de reconexión durante ráfagas de tráfico HTTP.
8. **Telemetría Periódica de Renderizado (5s):** Registro escalar sin bloqueos en `AppRuntime::update()` que reporta en consola serie el framerate del bucle, el framerate físico en pantalla, el framerate del GIF, la duración de volcado (`blit`), decodificación y DRAM libre cada 5 segundos, sin asignaciones dinámicas en el heap.

---

## 16. Subsistema de Audio Autónomo (`AudioHub` y `AudioOutputHAL`)

```text
Servicios de Audio (BT, Spotify, AirPlay, WebRadio)
    ↓ (PCM + Metadatos)
AudioHub (Estado, Generación y Arbitraje)
    ├──► AudioOutputHAL (Hardware DAC I2S TX)
    ├──► AudioAnalysisService (Espectro FFT / RMS)
    └──► ArtworkService (Caché de Imágenes en PSRAM)
            ↓
      AudioPlaybackState
            ↓
       MusicEngine (Solo Presentación Visual)
```

- **`AudioHub`** arbitra fuentes y actualiza un `AudioPlaybackState` con identificador `generation`.
- **`AudioOutputHAL`** es la única abstracción autorizada para comunicarse con el DAC físico.
- **`MusicEngine`** muestra el estado sin interactuar directamente con el hardware de audio ni sockets de red.

---

## 17. Orientación Giroscópica (`GyroHAL` y `DisplayOrientationManager`)

- **`GyroHAL`** lee aceleración I2C (`MPU6050`, `QMI8658`) y calcula la orientación abstracta (`ROT_0`, `ROT_90`, `ROT_180`, `ROT_270`) con filtro antirrebote de 500 ms.
- **`DisplayOrientationManager`** aplica la rotación al framebuffer (`display->setRotation()`).
- Los motores se adaptan automáticamente a su área de visualización.

---

## 18. Superficie API REST HTTP

| Método | Ruta | Descripción |
| :-- | :-- | :-- |
| `GET` | `/api/v1/system/status` | Heap, PSRAM, tiempo de actividad, Wi-Fi, capacidades. |
| `GET` | `/api/engines` | Lista de descriptores de motores y esquemas. |
| `GET` | `/api/instances` | Lista de instancias configuradas. |
| `POST`| `/api/instances` | Creación o edición de una instancia. |
| `GET` | `/api/rotation` | Lista de reproducción de rotación. |
| `POST`| `/api/rotation` | Actualización de la secuencia de rotación. |
| `GET` | `/api/audio/status` | Estado de reproducción de audio, fuente, volumen. |
| `POST`| `/api/audio/volume` | Ajuste del volumen de audio principal (0-100%). |
| `GET` | `/api/gyro/status` | Vector de gravedad y orientación sugerida. |
| `POST`| `/api/gyro/calibrate` | Calibración del punto cero de referencia ($0^\circ$ Normal). |
| `POST`| `/api/display/orientation` | Fijación manual de rotación, offset de montaje y transición FX. |
| `POST`| `/api/display/test-transition` | Activa una vista previa de los efectos de transición de rotación. |
| `GET` | `/api/gifs/library` | Carpetas de playlists de una biblioteca con el número de archivos (desde `playlists.json`). |
| `GET` | `/api/gifs/files` | Archivos de una carpeta de playlist, transmitidos desde su `index.txt`. |
| `GET` | `/api/gifs/file` | Sirve un archivo multimedia (vista previa inline; `download=1` para descargar). |
| `POST`| `/api/gifs/upload` | Subida multipart a una carpeta de playlist (rotación suspendida durante la escritura). |
| `POST`| `/api/gifs/mkdir` | Crea una carpeta de playlist. |
| `POST`| `/api/gifs/rename` | Renombra una carpeta, o un archivo si se indica `name`. |
| `POST`| `/api/gifs/reindex` | Reconstruye `index.txt` + `playlists.json` de **ambas** bibliotecas (tarea en segundo plano, `202`). |
| `GET` | `/api/gifs/reindex/status` | Progreso del reescaneo (`running`, `done/total`, `files`, `eta`, `last_result`). |
| `DELETE`| `/api/gifs/reindex` | Cancela un reescaneo en curso (se atiende entre carpetas). |
| `DELETE`| `/api/gifs/file` | Elimina un archivo. |
| `DELETE`| `/api/gifs/folder` | Elimina recursivamente una carpeta de playlist. |

Cada ruta `/api/gifs/*` acepta un parámetro opcional `orientation=yoko|tate` que selecciona la biblioteca
horizontal (`/gifs`) o vertical (`/gifs_tate`), siguiendo la separación que `GifEngine` ya hace entre ambas
raíces. Si se omite, se usa `yoko`. `POST /api/gifs/reindex` lo ignora y siempre recorre ambas raíces, de
modo que las playlists de una máquina vertical también se reconstruyen; el turno de reescaneo se reserva de
forma atómica y una segunda petición responde `409`.

---

## 19. Metadatos de Compilación y Telemetría

El endpoint `/api/v1/system/version` expone la huella exacta de compilación (`git_commit`, `build_timestamp`, `firmware_version`).

---

## 20. Arquitectura Multirresolución y Geometría Declarativa

ArcadeMatrix soporta todas las resoluciones y orientaciones (`64x32`, `128x32`, `256x64`, `128x64`, `64x64`, `32x64`, `32x128`, `64x128`, `64x256`).

### La Regla de Oro del Renderizado Responsivo
> **Los renderizadores no contienen ramificaciones `if (layoutClass)`.**
> La clasificación se realiza **una sola vez** mediante una calculadora pura `*LayoutCalculator` que produce estructuras declarativas de `Rect` acotados. El motor de renderizado dibuja exclusivamente dentro de estos rectángulos.

```text
                 DisplayGeometry (width, height, rotation, layoutClass, version)
                                       │
                                LayoutHelper (Stateless)
                                       │
                    ┌──────────────────┴──────────────────┐
                    ▼                                     ▼
           *LayoutCalculator                     *GeometryAdapter
           (ej: MusicLayout)                     (ej: FighterGeometry)
                    │                                     │
                    ▼                                     ▼
             Layout / Rects                        Geometry (groundY, spawns)
                    │                                     │
                    └──────────────────┬──────────────────┘
                                       ▼
                             Renderizador Puro Único
```

### Secuenciación Multinúcleo Estricta en el Ápice
1. La rotación por hardware `display->setRotation(newRot)` se aplica **exclusivamente en el Núcleo 1 en el ápice de la transición**.
2. `DisplayGeometry` se actualiza directamente desde las dimensiones activas `display->width()` / `display->height()`.
3. `onDisplayGeometryChanged(geometry)` se notifica al motor activo y al `OverlayManager`.
4. Los motores con cachés geométricas (`MatrixRainClock`, `TetrisClock`, `VisualizerEngine`, `FighterEngine`) reconfiguran sus estructuras derivadas sin reiniciar el estado de negocio.

### Biblioteca Dual-GIF (YOKO y TATE)
- `/gifs/`: Animaciones optimizadas para modo horizontal (YOKO).
- `/gifs_tate/`: Animaciones optimizadas para modo vertical (TATE).
- `GifSourceSelector` resuelve dinámicamente la carpeta primaria y la de respaldo sin acoplamiento de diseño en `GifEngine`.

---

## 21. Contrato de Propiedad y Fronteras del Plano de Control

ArcadeMatrix aplica una separación multinúcleo estricta entre los planos de control asíncronos y el hot-path de renderizado en tiempo real:

```text
DisplayArbiter
    └── calcula únicamente la intención dominante (motor de decisión puro sin estado)

DisplayRuntime
    ├── posee el estado de la sesión activa
    ├── posee las transiciones del ciclo de vida (activate, pause, resume, deactivate)
    ├── posee la pila de preempción (PreemptionStack<PreemptionEntry, 4>)
    └── clasifica REFRESH interno frente a PREEMPT / RESUME / REPLACE externo

RotationManager
    ├── posee las instancias de motores seleccionables (MAX_ACTIVE_ENGINES = 32)
    ├── crea instancias en el camino frío (API REST / configuración)
    └── expone búsqueda sin asignaciones en el camino caliente (findActiveEngine())

AppRuntime
    └── posee las instancias de motores dirigidos por eventos (Pixelcade, Audio, handlers MQTT)
```

### 21.1 Matriz de Transición FSM de Pantalla

| Secuencia de Transición | Clasificación | Efectos del Ciclo de Vida | Estado de Pila y Profundidad |
| :--- | :--- | :--- | :--- |
| **A $\to$ A (misma petición/fuente)** | `REFRESH` interno | `0` (sin pausa, sin activate, actualización in-place) | Profundidad sin cambios |
| **A $\to$ B (rotación normal)** | `REPLACE` | `deactivate(A) → activate(B)` | Profundidad = 0 |
| **A $\to$ B (alerta preemptiva)** | `PREEMPT` | `pause(A) → push(A) → activate(B)` | Profundidad incrementa |
| **A $\to$ B $\to$ C (alerta apilada)**| `PREEMPT` | `pause(B) → push(B) → activate(C)` | Profundidad = 2 |
| **A $\to$ B $\to$ C $\to$ expiración C**| `RESUME` | `deactivate(C) → pop(B) → resume(B)` | Profundidad = 1 |
| **A $\to$ B $\to$ cancelación B** | `RESUME` | `deactivate(B) → pop(A) → resume(A)` | Profundidad = 0 |
| **Pila saturada (depth=4) $\to$ alerta** | Rechazo transaccional | `0` (preempción rechazada limpiamente, sesión superior intacta) | Profundidad = 4 |
| **REPLACE independiente sobre pila activa** | `REPLACE` | `deactivate(All) → activate(New)` | Profundidad vuelve a 0 |

---

## 22. Arquitectura de Validación y Framework de Pruebas

ArcadeMatrix incorpora un pipeline de validación de 3 niveles que garantiza cobertura de pruebas completa y cero regresiones:

```text
┌─────────────────────────────────────────────────────────────────────────────┐
│                      Pipeline de Validación de 3 Niveles                    │
├──────────────────────┬───────────────────────────────┬──────────────────────┤
│ Nivel 1: PIO Local   │ Nivel 2: Emulación QEMU CI    │ Nivel 3: Dual-Target │
│ Suites Pruebas Unit. │ Ejecución Emulada de Hardware │ Compilación          │
├──────────────────────┼───────────────────────────────┼──────────────────────┤
│ • test_api           │ • scripts/run_qemu_tests.py   │ • esp32dev           │
│ • test_core          │ • Bootloader doble núcleo     │ • esp32s3_waveshare  │
│ • test_engines       │ • Runner UART Unity           │ • Chequeo estático   │
│ • test_gifs          │ • Cero dependencia de placa   │ • Tamaño de binario  │
│ • test_hardware      │ • CI GitHub Actions auto      │                      │
│ • test_providers     │                               │                      │
│ • test_retrofrontend │                               │                      │
│ • test_utils         │                               │                      │
└──────────────────────┴───────────────────────────────┴──────────────────────┘
```

### 22.1 Contrato ValidationPolicy como Gestor de Violaciones

`ValidationPolicy` define la acción determinista de recuperación cuando un campo de configuración incumple sus restricciones:
- `Clamp`: Restringe los valores numéricos fuera de rango a `[min_val, max_val]`.
- `FallbackDefault`: Restaura el valor del campo a `field.default_value`.
- `Accept`: Acepta valores personalizados libres del usuario (texto libre, URLs).
- `Reject`: Descarta la configuración inválida y restaura el valor por defecto documentado.

---

## 23. Superficie de Dibujo, Seguimiento de Estado Dirty e Invariantes de Memoria

Para lograr un renderizado sin parpadeos en paneles DMA de búfer único manteniendo un comportamiento de memoria determinista en tiempo real, ArcadeMatrix aísla estrictamente los motores de visualización del búfer físico mediante `IDrawingSurface`.

### 23.1 Semántica del Estado Dirty y Ciclo de Presentación
1. **Seguimiento Dirty Automático mediante `markModified()`**: Todas las operaciones de dibujo mutantes en `CanvasBufferedSurface` activan `_dirty = true`.
2. **Gating de Presentación**: Cuando se evalúa `present()`, si `!_dirty`, no se realiza ninguna transferencia DMA ni codificación de planos de bits.
3. **Atomicidad del Commit**: `_dirty` vuelve a `false` **únicamente si** `backend->presentCanvas()` devuelve `PresentationResult::Ok` (Invariante 20).

### 23.2 Invariantes Arquitectónicos Formales 15 a 21 y N8
- **🔴 Invariante 15 — Desactivación Sin Asignaciones:** Una vez iniciada la desactivación, el motor saliente NO DEBE realizar ninguna nueva asignación dinámica (`std::vector<T>().swap(vec)` o `{}`).
- **🔴 Invariante 16 — Desactivación Quiescente en Dos Etapas:** `deactivate()` en Core 1 establece la quiescencia lógica inmediata sin bloqueos, mientras que `shutdownForDestruction()` en Core 0 detiene y une todas las tareas de fondo (`FgtLoader`, `DashFetch`, `CastPoll`), cierra descriptores de archivos y aborta sockets antes de liberar recursos.
- **🔴 Invariante 17 — El Estado Dirty Representa Cambios No Presentados:** `IDrawingSurface::isDirty()` permanece `true` hasta que el estado del lienzo se confirma con éxito (`PresentationResult::Ok`).
- **🔴 Invariante 18 — Borrado Exclusivo del Lienzo:** `clear()` / `fillScreen(0)` modifica exclusivamente la memoria del lienzo y nunca escribe directamente en un búfer DMA HUB75 en barrido activo.
- **🔴 Invariante 19 — Aislamiento DMA:** Los motores y `RotationManager` nunca acceden directamente a `FastMatrixPanel`; todo renderizado pasa por `IDrawingSurface`.
- **🔴 Invariante 20 — Preservación ante Fallo de Presentación:** Un intento fallido de presentación preserva `_dirty = true` para reintentar en el siguiente ciclo.
- **🔴 Invariante 21 — Aislamiento de Salida HUB75:** Durante la reconfiguración del pipeline, OE permanece en HIGH hasta que el fotograma 0 es confirmado (`firstFrameCommitted == true`).
- **🔴 Invariante N8 — Aislamiento Post-Quiescencia:** Ningún procesamiento de aplicación puede ocurrir sobre una sesión de red cancelada tras la desactivación quiescente.

---

## 24. Pipeline de Presentación Dinámico y Arquitectura de Optimización de Memoria

Para plataformas con limitaciones severas de memoria (como el ESP32 clásico controlando paneles de 128×32), ArcadeMatrix incorpora un **Dynamic Presentation Pipeline** respaldado por un sistema integral de recuperación de memoria:
1. **Profundidad de Color Dinámica ($8 \leftrightarrow 7 \dots 2$):** Conmuta dinámicamente entre la profundidad sin restricciones preferida para gráficos (hasta 8 bits en todas las placas, incluyendo ESP32 clásico) y una profundidad optimizada y segura para TLS (típicamente 4 bits o 2 bits) durante la ejecución de motores de red, evaluando matemáticamente la DRAM libre, el bloque contiguo mayor y la memoria DMA.
2. **Transacciones de Presentación de Hardware:** Reconstrucción atómica del pipeline ejecutada en $< 30\text{ ms}$ bajo apagado completo de hardware mediante OE.
3. **Pipeline Single DMA + Lienzo (`canvas_single`):** Ahorra hasta 32 KB de DRAM en comparación con las arquitecturas tradicionales de doble búfer DMA.
4. **Sobrescritura Dinámica de LUTs (`FastMatrixPanel::initLuts`):** Recalibra instantáneamente las curvas gamma y tablas de cuantificación a cualquier profundidad sin reiniciar el ESP32.
5. **Streaming HTTP Cero-Asignación:** Análisis de respuestas REST sobre búferes de pila fija sin consumo de montón.
6. **Invariantes Formales de Presentación:**
   - **Invariante 21 — Aislamiento de Salida HUB75:** Durante la reconfiguración del pipeline, OE permanece inactivo (HIGH / panel apagado) hasta que el fotograma 0 es confirmado (`firstFrameCommitted == true`). Si falla, OE permanece en HIGH (`PresentationRecovery`). `deactivate()` garantiza estrictamente la quiescencia lógica de renderizado en Core 1, mientras que la quiescencia física de tareas y red se finaliza en `shutdownForDestruction()` antes del desmontaje.
   - **Invariante N8 — Aislamiento Post-Quiescencia:** Una vez cancelada una sesión de red y alcanzada la quiescencia, no se permite ningún procesamiento de aplicación sobre esa sesión.
7. **Modelo Sandbox Teardown-Then-Measure:** Desmontar el motor y panel anterior antes de evaluar la memoria disponible expone un bloque contiguo limpio de 50 a 64 KB, eliminando oscilaciones de profundidad y garantizando 4 bits deterministas en TLS.
8. **Consolidación de la Disposición del Heap en el Arranque:** Empaquetar las clausuras de rutas bajo `0x3ffee000` deja libre y continuo el heap superior para los búferes de pantalla y red.
9. **Ciclo de Vida en Dos Etapas (Invariantes 15 y 16):** `deactivate()` no bloqueante en Core 1 para quiescencia lógica frente a `shutdownForDestruction()` en Core 0 para finalización de tareas y liberación de pila.
10. **Consolidación de Transacciones de Red:** Consultas agrupadas y sesiones persistentes HTTP/1.1 keep-alive (`net::SecureHttpSession`), reduciendo N handshakes aislados a un solo handshake TLS por lote.
11. **Jerarquía de Caché de Iconos en 3 Niveles:** Mapas de bits RGB565 en RAM (L1), almacenamiento persistente en SD (L2) y proxy HTTP plano `images.weserv.nl` (L3, decodificado mediante `LitePngDecoder` paginado con `&output=png` en `esp32dev` con `AM_CAP_JPEGDEC=0`, o `JPEGDEC` + `PNGdec` en destinos ESP32-S3 con PSRAM, eliminando las asignaciones `PNGdec` de ~34 KB en SRAM interna).

El análisis arquitectónico detallado, las pruebas de rendimiento y las comparaciones cuantitativas se documentan en [MEMORY_OPTIMIZATIONS_ES.md](MEMORY_OPTIMIZATIONS_ES.md).

---

## 25. Arquitectura de Streaming y Recuperación DMD Media Showcase V3.1

Los cuatro motores DMD Media Showcase (`retro_games`, `movie_showcase`, `series_showcase`, `anime_showcase`, basados en `MediaShowcaseBase`) y la marquesina sincronizada en partida (`FrontendSyncEngine` + `InGameShowcaseEngine`) comparten sin duplicación de código un único orquestador y presentador de streaming — `engines::showcase::ShowcaseStreamPlayer` (`src/engines/showcase/ShowcaseStreamPlayer.{h,cpp}`) — combinando paridad de rotación 1:1 con Raspberry Pi y un pipeline de streaming Zero-Copy de doble núcleo adaptado tanto a SRAM interna (`esp32dev`) como a PSRAM octal (`esp32s3_waveshare`):

1. **Compuerta `turn_evaluated` 1:1 con Raspberry Pi y Cesión Instantánea de Rotación:**
   - `m_rotationSlotCount` se inicializa de inmediato mediante `ConfigSnapshotGuard` en `initialize()` y al inicio de `activate()` antes del primer ciclo de Core 1.
   - Core 0 acota el sondeo inicial TCP/MQTT (`<= 800 ms` de conexión al broker + `250 ms` de margen para el mensaje retenido `arcadematrix/showcase/{domain}/ready`) y publica los atómicos `m_turnEvaluated`, `m_readyStateReceived` y `m_hasReadyItem`.
   - Cuando un dominio informa `ready: false` u `Offline` en una rotación con múltiples motores (`m_rotationSlotCount > 1`), Core 1 cede el turno en `0 ms` (`m_finished = true`) sin mostrar pantallas fugaces `"Connecting"`/`"Offline"` (otorgando un margen acotado de `350 ms` solo cuando `m_consecutiveWarmSkips > 0 && m_itemsPlayedInTurn == 0`). Los turnos multi-ítem (`itemsPlayedInTurn < rotationBudget`) también ceden en `0 ms` si el ítem `N + 1` no está ya pregenerado.
2. **Descubrimiento Resiliente ante NAT Docker / Rancher y Respaldo `MQTT -> HTTP` en el Mismo Turno:**
   - `ShowcaseDiscovery` emplea un TTL positivo de `120 s` (`5 s` de espera negativa), conserva la última IP válida en la lista de candidatos tras expirar el TTL, sondea dichos candidatos **primero** antes de recurrir a mDNS o al escaneo `/24`, y reduce el umbral mínimo de `scanLocalSubnet24()` a `6.144 B` para que los motores activos de 8 bits en `128x32` se recuperen ante cambios de IP sin bloquearse.
   - Si Mosquitto (`:1883`) falla al conectar o se corta durante el turno (p. ej. Docker/Rancher Desktop reenviando `:8095` con `:1883` cerrado), `runWorkerLoop()` conmuta de forma transparente **en el mismo turno** de `acquireItemViaMqtt()` a `acquireItemViaHttp()` (`GET /api/v1/{domain}/ready` + `POST /api/v1/{domain}/next`).
3. **Análisis JSON Filtrado en Flujo Continuo (Cero Descartes `> 8 KB`) y Póster Binario:**
   - `RawMqttJsonReader` y `RawHttpJsonReader` combinan `DeserializationOption::Filter` de `ArduinoJson` con `ScratchSingleBlockAllocator` para analizar los sobres directamente desde el socket TCP omitiendo `poster_rgb565_b64` y drenando cualquier resto no leído, eliminando descartes silenciosos por encima de `8 KB`.
   - Los pósteres RGB565 sin comprimir se descargan por HTTP (`GET /api/v1/{domain}/poster/{item_id}.rgb565`), se mantienen vivos durante toda `Phase::Card` (`900 ms` iniciales + desplazamiento completo de sinopsis + `700 ms` finales) y se liberan en Core 0 estrictamente después de presentar un fotograma negro limpio en `Phase::StreamBlank` (`m_blankPresentedSeq`).
4. **Decodificación Core 1 Zero-Copy Unificada (`ShowcaseStreamPlayer`) con `ScopedCanvasGuard`, `DMDZ` v2 `16-bit` Sin Pérdida y `Phase::StreamEndHold`:**
   - `MediaShowcaseBase::allowsOverlay()` devuelve `false` durante `Phase::StreamBlank`, `Phase::LiveStream` y `Phase::StreamEndHold` (manteniéndose `true` en `Phase::Card`), e `InGameShowcaseEngine::allowsOverlay()` devuelve `false` durante toda la reproducción Showcase en partida, garantizando la invariancia entre cuadros del búfer lineal RGB565 `SRAM1` de `CanvasBufferedSurface`. Al concluir el flujo, `Phase::StreamEndHold` (`nextFrameDueInMs() == 0xFFFFFFFFU`, `0` redibujados) mantiene congelado el último fotograma de vídeo durante la purga HTTP `DELETE`, el cambio de rotación o la descarga del póster binario `N + 1`, evitando destellos de tarjeta vacía sin póster.
   - `ShowcaseStreamPlayer::renderFrameCore1()` comprueba el vencimiento temporal y la disponibilidad de un fotograma completo SPSC/preload antes de construir `ScopedCanvasGuard` (preservando el Invariante 17 `_dirty` en ciclos inactivos y evitando desgarros parciales), activa sin bloqueos la señal de recarga del consumidor (`m_spscConsumerNeedsTopUp` + `shouldRefillSpscRing()`) cuando `availableToRead() < 2U + payloadLen` para que los cuadros `FRAME_RAW` `128x32` de `8.195 B` nunca se bloqueen frente al umbral del productor dentro de un anillo de `8.448 B` (protegido por un watchdog de progreso de `5.000 ms`), y decodifica en el sitio los opcodes `DMDZ` v2 `16-bit` True-RGB565 sin pérdida (`0x00..0x04`: `FRAME_DELTA`, `FRAME_SCROLL`, `FRAME_KEY`, `FRAME_SCROLL_2D`, `FRAME_RAW`) con `0 B` de búfer RGB565 privado en paneles sin rotación tanto en `MediaShowcaseBase` como en `FrontendSyncEngine` (usando `m_fallbackFrame565` asignado en Core 0 solo en geometrías rotadas). En `FrontendSyncEngine`, `waitFirstFrameBeforeLive = true` aplica **Late Preemption** (almacenando el cuadro 0 antes de sustituir la marquesina activa) y `purgeOnComplete = false` conserva el elemento en cola para los ciclos `once` / `loop` / `alternating` hasta `DELETE /api/v1/clients/{sync_id}/queue` (`deleteAllShowcaseQueueHttp`).
5. **Transporte HTTP/1.1 Directo Adaptado al Hardware (Caché SD Autolimpiable en `esp32dev` vs 100% PSRAM en `ESP32-S3`):**
   - **HTTP/1.1 Directo y Purga `DELETE` Explícita:** Todas las plataformas descargan el flujo sin pérdida `.rgb565.stream?purge=false&codec=dmdz2` mediante `DmdzHttpStreamSession` sin heap (`<= 1.472 B` placement-new en `ioScratch`, `SO_LINGER {1,0}`) y envían `DELETE /api/v1/{domain}/stream/{item_id}.rgb565.stream` (`DmdzStreamClient::notifyHttpStreamPurge`) al finalizar la reproducción local.
   - **`esp32dev` (`!m_hasPsram` — Caché SD `25 MHz` Autolimpiable + Anillo SPSC Atómico `8.448–9.216 B`):** Abre `/cache/showcase_live.dmdz` (`MediaShowcaseBase`) o `/cache/showcase_sync.dmdz` (`FrontendSyncEngine`) mediante `ScopedSdCacheFile::openReadWrite()` (`O_RDWR | O_CREAT | O_TRUNC`), descarga el flujo `DMDZ` v2 en la tarjeta SD `25 MHz` en paralelo con `Phase::Card` (`0 B` de heap durante la descarga), cierra el socket TCP antes del cuadro 0 (**cero tráfico Wi-Fi y cero presión de `pbuf` `lwIP` durante la reproducción**), alimenta Core 1 desde SD mediante un `DmdzSpscByteRing` de `8.448–9.216 B` (`> 8.195 B`, máximo de `FRAME_RAW` `128x32`) para una decodificación atómica en 1 ciclo, y elimina de forma determinista (`sd.remove`) el archivo `.dmdz` vía `ScopedSdCacheFile::closeAndRemove()` al finalizar, fallar, ceder a `WebUiYield` o abortar la rotación (`0` archivos residuales en SD). Degrada limpiamente a presentación de solo tarjeta si no hay SD montada.
   - **`ESP32-S3` (`m_hasPsram` — 100% PSRAM, Estrictamente `0` E/S en Tarjeta SD, Paridad Raspberry Pi):** Jamás toca la tarjeta microSD (funciona de forma idéntica incluso sin tarjeta SD insertada). Abre el socket HTTP `GET` **una sola vez** durante `Phase::Card` e inspecciona `Content-Length` frente a `maxPreloadPsram = min(4 MB, freePsram - 1,5 MB)`: los clips `<= maxPreloadPsram` se precargan en `MALLOC_CAP_SPIRAM` durante `Phase::Card` cerrando TCP antes del cuadro 0 (`PsramPreload`, **cero Wi-Fi en reproducción**, liberado al salir); los clips HD gigantes `> maxPreloadPsram` (p. ej. `256x64` hasta `16+ MB`) reutilizan el socket HTTP **ya abierto** y transmiten a través de un `DmdzSpscByteRing` de `1 MB` (`1.048.576 B`) en PSRAM.
6. **Aislamiento FrontendSync en Partida, Respaldo por Título y Protocolo de Aborto Multiproceso:**
   - **Ranura Efímera Dedicada (`{dmd_id}_sync`):** `ShowcaseDiscovery::formatClientId("games", W, H, true, ...)` genera un identificador compañero dedicado `esp32_<MAC6>_games_<WxH>_sync`, aislando por completo las peticiones `play_now` en partida de `FrontendSyncEngine` respecto a las ranuras de rotación autónoma de `MediaShowcaseBase` (`esp32_<MAC6>_games_<WxH>`). Los oyentes de rotación autónoma ignoran explícitamente los topics `*_sync/command`, mientras que `FrontendSyncEngine` solo despierta ante `dmd_showcase/clients/*_sync/command` que coincida con su prefijo MAC de hardware.
   - **Doble Búsqueda (`query` + `fallback_query`):** La ranura libre de bloqueos `InGameJobSlot` (`system`, `game`, `title`, `token`, `active`, `cancelRemote`) envía tanto `query` (nombre base de la ROM) como `fallback_query` opcional (`title`, título legible del juego en consola extraído de `Game=` en `/tmp/es_state.inf` en Recalbox o de los argumentos `$5` / `$3` en Batocera cuando difiere de `game`) con `mode: "play_now"` y `mark_seen: false` a `POST /api/v1/clients/{sync_id}/queue/async`.
   - **Cero Tráfico de Red al Navegar Menús (`m_remoteSyncDispatched`):** `m_remoteSyncDispatched` se arma **únicamente** cuando una sesión `playing` despacha un trabajo Showcase en partida (`startInGameShowcaseSession()`). Al recorrer rápidamente los menús de EmulationStation (`browsing`) mientras `m_remoteSyncDispatched == false`, `cancelInGameShowcaseSession()` retorna de inmediato, garantizando **`0` peticiones HTTP `POST` y `0` peticiones HTTP `DELETE`** durante la navegación por menús (`100%` local en `0 ms` desde tarjeta SD).
   - **Protocolo Determinista de Aborto `DELETE /api/v1/clients/{sync_id}/queue` y `SO_LINGER {1, 0}`:** Siempre que el jugador sale de un juego (`browsing` o `stopped`), inicia otro juego que lo sustituye (incremento de generación `m_playSessionToken`), alcanza el tiempo límite de preparación de `120 s` (`INGAME_QUEUE_READY_TIMEOUT_MS = 120000U`) o completa un ciclo `once`, Core 0 (`SyncShowcaseWkr`) invoca una sola vez `deleteAllShowcaseQueueHttp()` (`net::sendHttpDeleteOneShotAbort` sobre `RawMqttSocket` con `SO_LINGER {1, 0}` cero `TIME_WAIT`, `0 B` de heap) contra `DELETE /api/v1/clients/{sync_id}/queue` y restablece `m_remoteSyncDispatched = false`.
   - **Terminación en Servidor de los `1..N` Árboles de Procesos Worker e Invariancia de Core 1:** En `dmd_media_showcase`, `DELETE /api/v1/clients/{sync_id}/queue` cancela los trabajos en cola **y** termina de inmediato todos los `1..N` árboles de procesos worker del SO activos (`dmd_show_converter` / `dmd_gif_converter`, `ffmpeg`, `yt-dlp`) registrados bajo `{sync_id}` sin romper `ProcessPoolExecutor`. Core 1 (`InGameShowcaseEngine`) permanece `100%` intacto (`0` E/S de red, `0` asignaciones dinámicas y `0` `std::mutex` en Core 1).

```mermaid
sequenceDiagram
    participant Console as Consola (Recalbox / Batocera)
    participant MQTT as MQTT (system/playing/#)
    participant Core0 as ESP32 Core 0 (ShowcaseSync)
    participant Core1 as ESP32 Core 1 (60 FPS HUB75)
    participant Server as Servidor Showcase (1..N Grupos Workers)

    Note over Console,Core1: Navegación por Menús (m_remoteSyncDispatched = false, 0 tráfico HTTP DELETE)
    Console->>MQTT: Publica status=browsing, game=mslugx, system=neogeo
    MQTT->>Core0: Antirrebote 150 ms + lectura de marquesina SD local
    Core0->>Core1: Presenta /pixelcade/neogeo/mslugx.png en 0 ms

    Note over Console,Server: Inicio de Juego (Ranura aislada {dmd_id}_sync + Doble búsqueda por título)
    Console->>MQTT: Publica status=playing, game=mslugx, title=Metal Slug X, system=neogeo
    MQTT->>Core0: Arma m_remoteSyncDispatched = true + InGameJobSlot (token++)
    Core0->>Core1: Mantiene marquesina local en HUB75 (Late Preemption)
    Core0->>Server: POST /api/v1/clients/{sync_id}/queue/async (query=mslugx, fallback_query=Metal Slug X)
    Server-->>Server: Lanza 1..N grupos de procesos worker (dmd_show_converter, ffmpeg, yt-dlp)
    Server-->>MQTT: Publica dmd_showcase/clients/{sync_id}/command (play_now)
    MQTT-->>Core0: Despierta SyncShowcaseWkr (límite máx. de preparación 120 s)
    Core0->>Server: GET /api/v1/games/stream/{item_id}.rgb565.stream?purge=false&codec=dmdz2
    Core0->>Core1: Almacena Cuadro 0 y activa InGameShowcaseEngine (Zero-Copy DMDZ v2)

    Note over Console,Server: Salida del Juego / Nuevo Lanzamiento / Timeout 120 s / Fin ciclo Once
    Console->>MQTT: Publica status=browsing o status=stopped
    MQTT->>Core0: Activa cancelRemote = true y restablece m_remoteSyncDispatched = false
    Core0->>Core1: Libera InGameShowcaseEngine (reanudación en 0 ms, 0 bloqueo en Core 1)
    Core0->>Server: DELETE /api/v1/clients/{sync_id}/queue (SO_LINGER {1,0}, 0 TIME_WAIT)
    Server-->>Server: Cancela cola sync + termina los 1..N árboles de procesos worker de {sync_id}
```



