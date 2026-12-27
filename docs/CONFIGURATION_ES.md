🇬🇧 [English](CONFIGURATION.md) | 🇫🇷 [Français](CONFIGURATION_FR.md) | 🇪🇸 Español

# Configuración Detallada (Dominios Modulares `/config/`) — ESP32

El sistema de configuración se basa en archivos modulares por dominio ubicados en `/config/` en la tarjeta SD (`network.json`, `hardware.json`, `system.json`, `playlist.json` e `instances/*.json`). Controla el controlador DMA de la matriz, la red, MQTT, el sistema, la orientación de la pantalla, la seguridad de la API y las instancias independientes de cada motor.

> `/config/` es la **única fuente de verdad**. En el inicio, cada archivo es validado y autorreparado por `ConfigSanitizer`, garantizando que cualquier clave ausente se recrea automáticamente con sus valores por defecto (y cualquier antiguo `/config.json` de la v3 se migra automáticamente a `/config/`).

---

## Índice

- [1. Estructura Global (`/config/`)](#1-estructura-global-config)
- [2. `/config/hardware.json` (Controlador de Hardware)](#2-confighardwarejson-controlador-de-hardware)
- [3. El Bloque `"wifi"`](#3-el-bloque-wifi)
- [4. El Bloque `"system"` (Entorno y Espera)](#4-el-bloque-system-entorno-y-espera)
- [5. El Bloque `"mqtt"` (Marquees Recalbox / Batocera / RetroPie y Showcase en Juego)](#5-el-bloque-mqtt-marquees-recalbox--batocera--retropie-y-showcase-en-juego)
- [5.1 El Bloque `"data_mqtt"` (broker de Datos MQTT)](#51-el-bloque-data_mqtt-broker-de-datos-mqtt)
- [6. Seguridad de la API (`api_auth_enabled` / `api_token`)](#6-seguridad-de-la-api-api_auth_enabled--api_token)
- [7. Motores: `"instances"` & `"rotation"`](#7-motores-instances--rotation)
- [8. Validación Autorreparable](#8-validación-autorreparable)
- [9. Configuraciones de Motores](#9-configuraciones-de-motores)
- [10. Arquitectura de Almacenamiento Modular y Caché Working-Set](#10-arquitectura-de-almacenamiento-modular-y-caché-working-set)

---

## 1. Estructura Global (`/config/`)

```text
/config/
  ├─ hardware.json       <- Dimensiones de la matriz, profundidad de color, controlador y transiciones
  ├─ network.json        <- Bloques "wifi", "mqtt", "data_mqtt" y "showcase"
  ├─ system.json         <- Zona horaria, idioma, modo noche y autenticación API
  ├─ playlist.json       <- Orden de rotación en reposo, duraciones y overlays
  └─ instances/
       ├─ clock_main.json
       ├─ gifs_main.json
       └─ <instance_id>.json
```

---

## 2. `/config/hardware.json` (Controlador de Hardware)

Este bloque configura los parámetros DMA para la biblioteca `ESP32-HUB75-MatrixPanel-I2S-DMA`. Modificar parámetros de hardware críticos recarga automáticamente el controlador.

| Clave | Tipo | Descripción |
| :--- | :--- | :--- |
| `width` | `int` | Ancho de un solo panel (ej. `64` o `256`). |
| `height` | `int` | Alto de un solo panel (ej. `32` o `64`). |
| `chain_length` | `int` | Número de paneles encadenados horizontalmente. |
| `driver_chip` | `String` | Chip controlador (`SHIFTREG`, `FM6126A`, `ICN2038S`, `MBI5124`, `SM16208`). |
| `rgb_sequence` | `String` | Orden de colores (`RGB`, `RBG`, `BGR`, ...). Corrige aquí colores intercambiados. |
| `color_depth` | `int` | Profundidad de color (`0` = Auto, `1`–`8` bits en todas las placas, incluyendo ESP32 Estándar). Por defecto `0` (Auto). En modo Auto o cuando el pipeline dinámico está activo, se adapta matemáticamente a la geometría del panel y a las necesidades del siguiente motor. En la WebUI, este campo queda deshabilitado (gris) cuando el Pipeline de Presentación Dinámico está activado. |
| `dynamic_color_depth` | `bool` | Habilita el cambio dinámico de profundidad de color en caliente ($8 \leftrightarrow 7 \leftrightarrow 6 \leftrightarrow 5 \leftrightarrow 4 \leftrightarrow 3 \leftrightarrow 2$) bajo apagado de hardware OE durante transiciones entre motores (`true` por defecto en ESP32, Recomendado para ESP32). Evalúa dinámicamente los requerimientos de memoria del motor entrante: los motores gráficos (`clock`, `fighter`, `gif`, `visualizer`, `message`, `marquee`) se ejecutan a máxima calidad (8 bits), mientras que los motores de red con TLS (`crypto`, `stock`, `weather`, `gnews`) pasan temporalmente a 4 bits durante peticiones HTTPS para liberar de 16 a 24 KB de RAM DMA contigua en el Sandbox de Memoria. Tan pronto como las cotizaciones y gráficos están en caché (`needsTlsFetch() == false`), el motor evita la reducción a 4 bits y se activa directamente en **8 bits con transición instantánea de 0 ms (cero interrupción DMA)**. En la WebUI, activar esta opción pone en gris el selector manual de profundidad de color. Ver [MEMORY_MODEL_ES.md](MEMORY_MODEL_ES.md). |
| `limit_refresh_rate_hz` | `int` | Limita la frecuencia de refresco (`0` = sin límite). |
| `row_address_mode` | `int` | Modo de direccionamiento de filas (`0`: Binario directo / 74HC138 predeterminado, `1`: Registro de desplazamiento 595 / SM5368, `5`: controlador de filas SM5266P + DE; los valores heredados `2`–`4` vuelven a `0`). |
| `clk_phase` | `bool` | Invierte la fase de reloj CLK (`false` por defecto; poner en `true` si el panel lo requiere). |
| `signal_damping` | `bool` | Amortiguación por software de la corriente de salida HUB75 (`false` por defecto = 40 mA; poner en `true` para limitar `CLK` a 10 mA / `CAP_1` y `LAT` a 20 mA / `CAP_2` y eliminar rebotes eléctricos / double-clocking en placas adaptadoras pasivas sin resistencias en serie como DMDos V3, Mortaca o BenFactory). |
| `latch_blanking` | `int` | Ciclos de ocultación de latch (`0`–`8`) para reducir el ghosting (líneas fantasma). |
| `render_pipeline` | `String` | Canalización de renderizado y búfer (`auto`, `canvas_single`, `canvas_double`, `direct_double`, `direct_single`). Por defecto `auto`. Resuelve automáticamente la mejor disposición de memoria, la ubicación del canvas y la sincronización DMA. |
| `rotation_offset` | `int` | Desfase de orientación física (`0`=0°, `1`=90°, `2`=180°, `3`=270°). |
| `auto_rotate` | `bool` | Habilitar rotación automática mediante giroscopio/IMU integrado (`true` por defecto). |
| `rotation_transition` | `String` | Efecto visual de transición (`vortex`, `glitch`, `slide`, `zoom`, `matrix`, `random`, `none`). |
| `rotation_transition_duration_ms` | `int` | Duración del efecto de transición en milisegundos (por defecto `400`). |
| `slot_transition` | `String` | Efecto reproducido cuando la rotación pasa a la siguiente pantalla (`wipe`, `curtain`, `shutter`, `dissolve`, `checker`, `matrix`, `vortex`, `glitch`, `slide`, `zoom`, `random`, `none`). Por defecto `none`. |
| `slot_transition_duration_ms` | `int` | Duración de la transición entre pantallas, en milisegundos (`100`-`3000`, por defecto `500`). |

### 2.1 Opciones de Canalización de Renderizado y Búfer (`render_pipeline: auto`)

ArcadeMatrix v4 introduce el SPI gráfico agnóstico al hardware (`IDrawingSurface`), desacoplando la rasterización de píxeles de los controladores DMA físicos. Puede configurar la canalización directamente en `config/hardware.json` o desde la pestaña **Configuración del Sistema → Hardware** de la interfaz Web:

- **`auto`** *(Recomendado)*: Resuelve automáticamente la canalización óptima según el perfil de hardware y el nivel de memoria RAM:
  - **ESP32-S3 / Placas con PSRAM**: Asigna un canvas intermedio de 16 bits RGB565 en PSRAM externa con búfer doble DMA (`canvas_double`) para un rendimiento máximo y animación a 60 FPS sin fragmentación.
  - **ESP32 Clásico (Sin PSRAM)**: Resuelve hacia `canvas_single` con **Pre-asignación Anticipada del Canvas en SRAM1**. El canvas fuera de pantalla de 8 KB se pre-asigna en el paso 2 del arranque (carga de configuración, antes de que Wi-Fi y el servidor Web consuman la SRAM1 `0x3ffb...`). Al ubicar el canvas en la RAM interna exclusiva de CPU, exactamente **8.192 bytes de memoria contigua DMA en la SRAM2 (`0x3ffe...`) quedan permanentemente preservados**. Esto garantiza el margen necesario para el framebuffer HUB75 DMA y las conexiones TLS, eliminando el desgarro de imagen mediante las ráfagas sincronizadas de `Hub75BulkEncoder`.
- **`canvas_single`**: Canvas de 16 bits RGB565 + búfer simple DMA. Reduce a la mitad la memoria RAM DMA requerida utilizando `Hub75BulkEncoder` para evitar el desgarro de pantalla.
- **`canvas_double`**: Canvas de 16 bits RGB565 + búfer doble DMA. Ideal para matrices grandes (128×64, 256×64) con PSRAM.
- **`direct_double`**: Renderizado directo heredado en búferes dobles HUB75 DMA sin canvas intermedio.
- **`direct_single`**: Renderizado directo heredado en un búfer simple DMA (huella de memoria mínima absoluta; riesgo de parpadeo o desgarro durante el dibujado).

> [!NOTE]
> **Por qué Auto Depth y Auto Buffer garantizan 100% de compatibilidad:**
> El chip ESP32 clásico dispone de solo ~320 KB de RAM total, dividida entre SRAM1 exclusiva de CPU (~72 KB) y SRAM2 apta para DMA (~128 KB). Ejecutar simultáneamente un decodificador `AnimatedGIF` (24 KB contiguos), conexiones cifradas TLS (~33 KB para certificados y handshakes SSL) y un panel 128×32 en 8 bits (32 KB de buffer DMA) sería imposible sin esta arquitectura.
> 
> La combinación de **Auto Buffer** (desplazando el canvas de 8 KB a SRAM1) y **Auto Depth** (adaptación dinámica $8 \leftrightarrow 4$ bits con reconocimiento de caché) abre un sandbox de más de **46 KB de memoria libre contigua** durante la descarga por red. En cuanto los datos están en caché, el display recupera al instante su esplendor en **8 bits (transición de 0 ms sin cortes)**.

### 2.2 Integración en la Pestaña de Hardware de la Web UI

La interfaz Web (Configuración del Sistema → Hardware) controla directamente estas opciones:
1. **Desplegable Canalización de Renderizado y Búfer (`hw-render-pipeline`)**: Selección entre `auto`, `canvas_single`, `canvas_double`, `direct_double` o `direct_single`.
2. **Guardar**: Al pulsar **Guardar Configuración de Hardware** (`btn-save-hw`), los parámetros se envían a `POST /api/system`, reiniciando limpiamente el panel con la nueva canalización.

> El brillo diurno en vivo **no** se almacena en este bloque; se controla en tiempo de ejecución desde la interfaz Web (deslizador del Dashboard → `POST /api/system { "brightness_limit": 0-100 }`). El brillo nocturno vive en el bloque `system` (§4).

---

## 3. El Bloque `"wifi"`

| Clave | Tipo | Descripción |
| :--- | :--- | :--- |
| `ssid` | `String` | El nombre de su red Wi-Fi (2.4 GHz). |
| `password` | `String` | La clave WPA2. |
| `hostname` | `String` | Nombre de host del dispositivo anunciado mediante mDNS / DHCP (`arcadematrix` por defecto). |

Si `ssid` está vacío o las credenciales no logran conectarse, ArcadeMatrix genera automáticamente un SoftAP integrado llamado `ArcadeMatrix` (contraseña: `12345678`). Conéctese a él desde un teléfono o portátil y abra `http://192.168.4.1` para configurar el Wi-Fi.

También puedes enviar nuevas credenciales Wi-Fi en tiempo de ejecución con `POST /api/wifi { "ssid": "...", "password": "..." }`, lo que las guarda en el almacenamiento persistente y se reconecta.

---

## 4. El Bloque `"system"` (Entorno y Espera)

| Clave | Tipo | Descripción |
| :--- | :--- | :--- |
| `timezone` | `String` | Cadena POSIX (ej. `CET-1CEST,M3.5.0,M10.5.0/3`). |
| `format_24h` | `bool` | Formato de hora. `true` = 23:00, `false` = 11:00 PM. |
| `lang` | `String` | Idioma del sistema (ej. `en`, `fr`, `es`). |
| `temp_unit` | `String` | Unidad de temperatura preferida (`C` para Celsius, `F` para Fahrenheit). |
| `temp_offset` | `float` | Compensación de calibración aplicada a los sensores ambientales (en la unidad de temperatura configurada). |
| `night_mode_enabled` | `bool` | Activa el apagado automático / la reducción de brillo por la noche. |
| `turn_off_at` | `String` | Hora de inicio de espera (ej. `"23:00"`). |
| `wake_up_at` | `String` | Hora de despertar (ej. `"07:00"`). |
| `night_brightness` | `int` | Brillo de espera (`0` = matriz completamente apagada). |
| `day_brightness` | `int` | Brillo diurno en vivo (`0`–`100`). Se ajusta con el control del panel y se conserva tras un reinicio. |
| `idle_fighter_enabled` | `bool` | Interruptor principal de la superposición decorativa de Luchador sobre las pantallas de rotación inactivas (activación por pantalla mediante cada entrada de rotación). |
| `idle_fighter_interval` | `int` | Segundos entre dos animaciones de combate (mínimo `1`). |

---

## 5. El Bloque `"mqtt"` (Marquees Recalbox / Batocera / RetroPie y Showcase en Juego)

| Clave | Tipo | Por defecto | Descripción |
| :--- | :--- | :--- | :--- |
| `enabled` | `bool` | `false` | Activa el listener MQTT (`FrontendSync`) para marquees estilo Pixelcade y eventos de consola. |
| `broker` | `String` | `"127.0.0.1"` | IP/host del broker MQTT local o de respaldo (`127.0.0.1` usa el broker integrado en el ESP32 en modo autónomo). |
| `port` | `int` | `1883` | Puerto del broker. |
| `user` | `String` | `""` | Usuario del broker (opcional). |
| `pass` | `String` | `""` | Contraseña del broker (opcional). |
| `device_name` | `String` | `"ArcadeMatrix"` | Identificador publicado por este dispositivo. |
| `allow_overlay` | `bool` | `false` | Permite el overlay decorativo (ej. Fighter Engine) sobre pantallas MQTT/marquesinas. |
| `use_showcase_broker` | `bool` | `true` | Cuando `showcase.enabled` es `true` y Showcase está accesible, comparte automáticamente el broker MQTT de Showcase y apaga el broker interno del ESP32 para liberar RAM (vuelve automáticamente al broker local si Showcase se desconecta). |
| `ingame_showcase_enabled` | `bool` | `true` | Al lanzar un juego (`playing`) con Showcase activo, muestra al instante la marquesina local (`0 ms`), prepara en la ranura aislada `{dmd_id}_sync` la Ficha Informativa + Panoramas + Vídeo Gameplay (enviando ROM `query` + respaldo automático por `title` de consola `fallback_query`, límite de preparación de `120 s`), realiza la transición suavemente al almacenar el Cuadro 0 y aborta automáticamente los procesos de conversión del servidor mediante `DELETE /api/v1/clients/{sync_id}/queue` al salir del juego (`0` peticiones HTTP al navegar por menús). La detección sin conexión en MicroSD prioriza automáticamente `.dmdz` sin pérdida frente a `.gif` en `/showcase[_tate]/<system>/`. |
| `ingame_save_to_sd` | `bool` | `false` | Guarda automáticamente en la tarjeta MicroSD las transmisiones completas de Showcase en juego como `/showcase[_tate]/<system>/<rom>.dmdz` (`DMDZ` v2 True-RGB565 de 16 bits sin pérdida con metadatos `DMDM` integrados, escritura atómica y eliminación de cualquier `.gif` anterior equivalente) para reproducirlas localmente con `0` llamadas de red en futuros inicios. |
| `ingame_override_existing` | `bool` | `false` | Reemplazo inteligente por metadatos: cuando ya existe un archivo `/showcase[_tate]/<system>/<rom>.dmdz` (o `.gif`) en la MicroSD y Showcase está accesible, extrae su firma de renderizado `16-hex` (`sig`) integrada y envía `if_none_match_sig` a Showcase. Si todos los ajustes efectivos (diseño/tema/capítulos de Tarjeta, duración máxima de vídeo, FPS, idioma, resolución y perfil de Studio) coinciden, Showcase responde `"not_modified"` en `< 1 ms` (`0` transcodificación) y el DMD reproduce el archivo local; si cambiaron, Showcase regenera y reemplaza atómicamente el archivo en la MicroSD (con respaldo transparente al archivo local si Showcase está desconectado). |
| `ingame_cycle_mode` | `String` | `"once"` | Ciclo durante la partida: `"once"` (reproduce Showcase una vez y mantiene la marquesina), `"alternating"` (alterna Showcase y pausa en marquesina) o `"loop"` (repite Showcase continuamente). |
| `ingame_marquee_interval_sec` | `int` | `45` | Segundos que permanece visible la marquesina fija entre ciclos Showcase cuando `ingame_cycle_mode` es `"alternating"` (`5`–`600`). |
| `card_style_source` | `String` | `"showcase_profile"` | `"showcase_profile"` hereda el perfil visual configurado en Showcase Studio; `"custom"` aplica las opciones personalizadas de Tarjeta y Vídeo de abajo directamente desde el DMD. |
| `include_card_intro` | `bool` | `true` | (Modo `custom`) Incluye la introducción de Ficha Informativa animada antes de panoramas y vídeo. |
| `card_layout` | `String` | `"classic_split"` | (Modo `custom`) Diseño de tarjeta: `"classic_split"`, `"badge_header"`, `"full_art"` o `"minimal"`. |
| `card_theme` | `String` | `"tinted"` | (Modo `custom`) Tema visual de tarjeta: `"tinted"`, `"neon_border"` o `"poster_wash"`. |
| `show_poster` | `bool` | `true` | (Modo `custom`) Muestra la minicarátula en la Ficha Informativa. |
| `show_synopsis` | `bool` | `true` | (Modo `custom`) Desplaza la sinopsis localizada del juego en la Ficha Informativa. |
| `text_scroll_speed` | `String` | `"4"` | (Modo `custom`) Velocidad de desplazamiento de la sinopsis (`"1"` Lento a `"10"` Turbo, o `"slow"` / `"normal"` / `"fast"`). |
| `jacket_panorama` | `bool` | `true` | (Modo `custom`) Panorama vertical de la carátula completa tras la Ficha Informativa. |
| `marquee_panorama` | `bool` | `false` | (Modo `custom`) Panorama vertical del banner marquee arcade. |
| `snapshot_panorama_count` | `int` | `0` | (Modo `custom`) Número de capturas de pantalla en panorama (`0`–`5`). |
| `show_video` | `bool` | `true` | (Modo `custom`) Transmite el clip de vídeo de gameplay tras la ficha y los panoramas. |
| `video_max_duration_s` | `int` | `12` | (Modo `custom`) Duración máxima del vídeo de gameplay en segundos (`2`–`120`). |
| `video_fps` | `int` | `15` | (Modo `custom`) Cuadros por segundo objetivo del vídeo (`8`–`60`). |
| `video_mode` | `String` | `"auto_action"` | (Modo `custom`) Modo de encuadre de vídeo: `"auto_action"`, `"panorama"` o `"center_crop"`. |
| `color_boost` | `String` | `"auto"` | (Modo `custom`) Perfil de color LED HUB75: `"auto"`, `"pixel_art"`, `"anime"` o `"cinema"`. |
| *(auto-suscripción)* | `system/playing/#` | — | Se suscribe automáticamente a todos los sistemas retro soportados: `system/playing/recalbox`, `system/playing/batocera`, `system/playing/retropie`. |

### Descubrimiento Dinámico del Broker, Aislamiento de Ranura Sync y Aborto Determinista de Procesos
- **Cero Reinstalación de Scripts (`GET /api/mqtt/broker-target`)**: Los scripts de consola instalados mediante `tools/recalbox_daemon/` guardan únicamente la IP del DMD (`DMD_HOST`) y consultan dinámicamente `GET /api/mqtt/broker-target` (con respaldo automático a `<DMD_HOST>:1883`). Activar o apagar Showcase nunca requiere reinstalar scripts en Recalbox, Batocera o RetroPie.
- **Ranura `{dmd_id}_sync` Aislada, Respaldo Automático por `title` y Aborto de Procesos en Servidor (`DELETE /api/v1/clients/{sync_id}/queue`)**: Al iniciar un juego (`status: "playing"`), `FrontendSync` envía tanto el nombre base de la ROM (`game` → `query`) como el título legible del juego en consola cuando difiere (`title` → `fallback_query`) con `mode: "play_now"` y `mark_seen: false` a una ranura efímera dedicada `esp32_<MAC6>_games_<WxH>_sync` (límite de preparación de `120 s`), sin alterar las ranuras de rotación autónoma de `retro_games`. Navegar por los menús (`browsing`) genera **`0` peticiones HTTP** hacia Showcase; salir de una partida (`browsing`/`stopped`), lanzar otro juego, alcanzar el límite de `120 s` o completar un ciclo `once` envía automáticamente `DELETE /api/v1/clients/{sync_id}/queue` (`SO_LINGER {1, 0}`) desde Core 0 para cancelar la cola y terminar de inmediato todos los árboles de procesos worker activos en el servidor (`dmd_show_converter`, `ffmpeg`, `yt-dlp`).
- **Vaciado de Caché en 1 Clic (`POST /api/showcase/cache/evict`)**: En **Sistema → MQTT & API → 🎮 FrontendSync** (y **🎬 DMD Media Showcase**), el botón **🗑️ Vaciar Caché de Showcase** limpia al instante la caché persistente de conversiones On-Demand de Showcase cuando cambias el diseño de las tarjetas.

> [!NOTE]
> Para Batocera, se requiere la versión **v33 o superior** para el cambio dinámico de marquesinas durante la navegación (hooks `game-selected` y `system-selected`). Batocera v32 y versiones anteriores solo activan eventos de inicio/parada de juego. Recalbox es compatible en todas sus versiones.

---

## 5.1 El Bloque `"data_mqtt"` (broker de Datos MQTT)

El broker al que se conecta el motor `mqttdata` **mientras se muestra**. Solo credenciales: nada se conecta ni se ejecuta en segundo plano, y es independiente del enlace arcade `"mqtt"` de arriba (que puede tomar el control de la pantalla).

| Clave | Tipo | Por defecto | Descripción |
| :--- | :--- | :--- | :--- |
| `broker` | `String` | `""` | IP/host del broker. |
| `port` | `int` | `1883` | Puerto del broker. |
| `user` | `String` | `""` | Usuario del broker (opcional). |
| `pass` | `String` | `""` | Contraseña del broker (opcional). |

Interfaz Web: *Sistema → MQTT & API → Datos MQTT*. Claves planas en `/api/settings`: `data_mqtt_broker`, `data_mqtt_port`, `data_mqtt_user`, `data_mqtt_pass`; objeto `data_mqtt` anidado en `/api/system`. El id de cliente es `<hostname wifi>-data`. Consulte [MQTT_DATA_CONTRACT_ES.md](MQTT_DATA_CONTRACT_ES.md) para el protocolo y [HOME_ASSISTANT_ES.md](HOME_ASSISTANT_ES.md) para Home Assistant.

---

## 6. Seguridad de la API (`api_auth_enabled` / `api_token`)

Estos parámetros determinan si los endpoints de escritura y administración (reinicio, brillo, guardado de configuración, modificación de motores, actualizaciones OTA y subida de GIFs) requieren un token de autenticación secreto válido.

| Clave | Tipo | Valor por defecto | Descripción |
| :--- | :--- | :--- | :--- |
| `api_auth_enabled` | `bool` | `false` | Si es `false`, todos los endpoints son accesibles sin contraseña. Si es `true`, los endpoints sensibles requieren un token válido. |
| `api_token` | `String` | `""` | El token secreto de autenticación. De solo escritura (*write-only*): nunca expuesto en las peticiones `GET` (que devuelven `api_token_configured: true`). |

> [!NOTE]
> Los endpoints públicos de telemetría de solo lectura (`/api/status`, `/api/metrics`, `/api/health`, `/api/i18n/current`) permanecen siempre accesibles sin autenticación para garantizar el funcionamiento ininterrumpido de dashboards y herramientas de monitorización.

### 6.1 Cómo Activar o Desactivar la Autenticación

#### Opción A: A través de la Interfaz Web (Recomendado)
1. Abre la WebUI en tu navegador (`http://arcadematrix.local` o la dirección IP de tu dispositivo).
2. Ve a la pestaña **Sistema** (`sys-tab-hardware`) y localiza la tarjeta **Autenticación de API**.
3. Cambia **Requerir autenticación para API** a **Habilitado** (`Enabled`).
4. Introduce el token secreto deseado en el campo **Token de API**.
5. Haz clic en **Guardar autenticación API**. El token se guarda inmediatamente en `/config/system.json` en la tarjeta SD y se almacena en caché en el `localStorage` de tu navegador.
6. Para **desactivar** la autenticación en cualquier momento, cambia el selector a **Deshabilitado** (`Disabled`) y pulsa **Guardar autenticación API**.

#### Opción B: A través del archivo `/config/system.json` en la tarjeta SD
Edita `/config/system.json` directamente:
```json
{
  "api_auth_enabled": true,
  "api_token": "mi_token_secreto_super_seguro_123"
}
```

### 6.2 Cómo Crear un Token Seguro
Puedes usar cualquier cadena alfanumérica. Para una seguridad óptima, genera un token aleatorio de 32 caracteres hexadecimales en tu terminal:
```bash
# En Linux / macOS:
openssl rand -hex 16
# Ejemplo de salida: a3f89e2b109c4d5e7812bc34567890ef
```
Alternativamente, elige una contraseña robusta que puedas recordar.

### 6.3 Cómo Conectarse a la WebUI Como Nuevo Usuario

Cuando la seguridad API está habilitada (`api_auth_enabled: true`), un nuevo usuario o un navegador nuevo accede al dispositivo de forma fluida e intuitiva:

1. **Acceso Inicial Libre a la WebUI**:
   La interfaz web (`GET /`, `GET /index.html`) y los endpoints de telemetría y lectura (estado del hardware, hora, versión, métricas) están siempre accesibles sin autenticación. Por tanto, la página carga con normalidad en cualquier nuevo dispositivo.

2. **Tres Formas de Autenticar un Nuevo Navegador**:

   * **Opción 1: Automático en la 1ª Acción (Diálogo Interactivo)**
     Tan pronto como el nuevo usuario intenta una acción que modifica el estado (ajustar brillo, cambiar reloj, modificar color o guardar ajustes), el ESP32 responde `401 Unauthorized`.
     La interfaz Web intercepta automáticamente el error 401 y muestra un cuadro de diálogo (*prompt*):
     > `Token API requerido o inválido. Ingrese su token API:`
     El usuario introduce su token secreto. La WebUI lo almacena inmediatamente en el `localStorage` del navegador (`api_token`). A partir de ese momento, todas las acciones posteriores quedan autorizadas sin volver a solicitar el token.

   * **Opción 2: Entrada Proactiva en Ajustes del Sistema**
     Sin esperar a que una acción falle, el usuario puede ir directamente a:
     **Sistema** ➔ pestaña **Ajustes** ➔ tarjeta **Autenticación API**.
     Introduce el token en el campo **Token de API** y pulsa **Guardar Autenticación API**. El token se guarda en el navegador y se verifica en el dispositivo.

   * **Opción 3: Enlace Directo / Marcador (*Magic Link*)**
     Un administrador puede compartir o guardar en marcadores una URL con el parámetro `?token=`:
     `http://arcadematrix.local/?token=mi_token_secreto_super_seguro_123`
     Al cargar la página, la WebUI detecta automáticamente el parámetro `token` y lo guarda en el `localStorage`. El usuario queda autenticado de inmediato sin que aparezca ninguna ventana emergente.

* **Seguridad de Solo Escritura (*Write-Only*)**: El ESP32 nunca devuelve el token secreto en `GET /api/system` (indica únicamente `"api_token_configured": true`), protegiendo totalmente la clave secreta de miradas indiscretas en la red local.
* **Modificación o Eliminación del Token**: Introducir un token válido nuevo en el aviso o en Ajustes sobrescribe el valor previo. Dejar el campo vacío y guardar desactiva la autenticación.

### 6.4 Llamar a la API REST desde Scripts Externos o Home Assistant
Cuando `api_auth_enabled` es `true`, los clientes externos se autentican mediante cabeceras HTTP estándar o parámetro URL:

1. **Recomendado: Cabecera `X-API-Token`**
   ```bash
   curl -X POST http://arcadematrix.local/api/system/brightness \
     -H "Content-Type: application/json" \
     -H "X-API-Token: mi_token_secreto_super_seguro_123" \
     -d '{"brightness": 80}'
   ```

2. **Cabecera Bearer Estándar (`Authorization`)**
   ```bash
   curl -X POST http://arcadematrix.local/api/system/restart \
     -H "Authorization: Bearer mi_token_secreto_super_seguro_123"
   ```

3. **Parámetro Query en URL (Pruebas Rápidas / Atajos)**
   ```bash
   curl -X POST "http://arcadematrix.local/api/system/restart?token=mi_token_secreto_super_seguro_123"
   ```

### 6.5 Protección Anti-Bloqueo (*Anti-Lockout*)
Para evitar quedar bloqueado fuera de tu dispositivo:
* Si `api_auth_enabled` es `true` pero `api_token` está vacío (`""`), el firmware considera la autenticación inactiva y permite el acceso.
* La verificación del token se realiza en tiempo constante (`TimingSafe::compare`), evitando ataques por medición de latencia (*timing attacks*).

---


## 7. Motores: `"instances"` & `"rotation"`

La arquitectura desacoplada permite crear múltiples copias independientes y configuradas de forma distinta del mismo Motor.

### `"instances"`
Un array que contiene la configuración de cada bloque lógico.

```json
{
  "instance_id": "crypto_main",
  "engine_id": "crypto",
  "config": {
    "symbols": "BTC,ETH,SOL"
  }
}
```
* `instance_id`: Nombre único de este bloque.
* `engine_id`: El identificador interno del motor C++ (`IDisplayEngine`, debe ser un motor registrado — ver §9).
* `config`: Un mapa plano de valores `String` específicos del motor, validado contra su `ConfigSchema`.

Editar una instancia a través de la interfaz Web (`POST /api/instances`) se aplica **en vivo, sin reinicio**: el runtime llama al `on_config_changed()` del motor en el siguiente frame (hot-reload Lazy-Once). Añadir o eliminar una instancia reinicia limpiamente la rotación.

### `"rotation"`
Define el orden de visualización, la duración por slot y la activación de overlays transversales.

```json
{
  "instance_id": "crypto_main",
  "duration_sec": 30,
  "overlays": {
    "fighter": true
  }
}
```
* `instance_id`: Nombre de la instancia objetivo.
* `duration_sec`: Duración en pantalla en segundos (o cuota de reproducción para motores autónomos como GIF).
* `overlays.fighter`: (`bool`) Interruptor granular para el overlay decorativo de lucha M.U.G.E.N en esta pantalla específica.

Solo se inicializan las instancias enumeradas aquí, ahorrando memoria para funciones no utilizadas. La rotación se puede editar desde el panel **Rotation** de la interfaz Web (`GET`/`POST /api/rotation`).

> **Persistencia Legible**: Al guardarse en disco (`/config/*.json`), cada archivo siempre se escribe formateado con sangrías claras (`serializeJsonPretty`) para permitir su inspección y modificación manual segura.

---

### Opciones de una instancia de reloj

Además de `clock_theme`, `clock_font`, `clock_size` y los colores, una instancia de reloj admite:

| Clave | Tipo | Descripción |
| :--- | :--- | :--- |
| `clock_glow` | `enum` | Contorno alrededor de los dígitos: `0` ninguno, `1` neón (el color elegido a plena intensidad con un centro casi blanco, como lo dibuja la cara Matrix), `2` un color propio. Por defecto `0`. |
| `clock_glow_color` | `color` | Color del contorno cuando `clock_glow` es `2` (por defecto `#00FF41`). |

Los temas `30` a `34` y `37` son caras adaptadas de los clockfaces de Clockwise. Las marcadas
`(256x64)` están diseñadas para un panel ancho y muestran un aviso en los pequeños.
---

## 8. Validación Autorreparable

En cada arranque **y** en cada escritura vía `POST /api/instances`, el `ConfigSanitizer` reconcilia cada instancia con el `ConfigSchema` de su motor:

* **Clave faltante** → se inyecta el `default_value` del schema.
* **Integer / Float** → se parsea y, si está fuera de `min`/`max`, se limita o se restablece al valor por defecto (según el `validation_policy` del campo).
* **Boolean** → se normaliza (`true/1/yes/on` → `true`, `false/0/no/off` → `false`); un valor no parseable vuelve al valor por defecto.
* **Options** → el valor debe ser uno de los options declarados (lista separada por comas para selección múltiple); de lo contrario vuelve al valor por defecto.
* **Claves obsoletas** → las claves que ya no están presentes en el schema (por ejemplo después de una OTA que renombró un campo) se eliminan.

El resultado se guarda de forma atómica, por lo que una OTA que añade un nuevo campo lo autorrellena sin ninguna intervención del usuario.

---

## 9. Configuraciones de Motores

Cada motor anuncia sus propios campos mediante su `ConfigSchema` (descubrible en `GET /api/engines`, que es lo que alimenta la interfaz Web dinámica). Los motores más comunes:

### Motor: `clock`
| Campo | Tipo | Por defecto | Descripción |
| :--- | :--- | :--- | :--- |
| `theme` | `int` | `0` | Índice del tema de reloj animado: `0` = Digital Estándar, `1` = Flip Clock, `2` = Cyberpunk, `3` = Word Clock, `4` = Binary Clock, `5` = Pac-Man, `6` = Tetris, `7` = Slot Machine, `8` = Versus (M.U.G.E.N), `9` = Pong, `10` = Matrix Rain (Katakana). |
| `format` | `String` | `%H:%M:%S` | Formato de hora strftime. |
| `font` | `String` | `Default` | Fuente de mapa de bits integrada (`Default`) o archivo de fuente de `/fonts/`. |
| `size` | `int` | `2` | Factor de escalado de la fuente. |
| `color_1` | `String` | `#FFFFFF` | Color hexadecimal primario (inicio de degradado en tema Custom). |
| `color_2` | `String` | `#FFFFFF` | Color hexadecimal secundario (fin de degradado en tema Custom). |
| `offset_x` | `int` | `0` | Desplazamiento horizontal en píxeles. |
| `offset_y` | `int` | `0` | Desplazamiento vertical en píxeles. |

### Motor: `date`
| Campo | Tipo | Por defecto | Descripción |
| :--- | :--- | :--- | :--- |
| `theme` | `int` | `0` | Índice del tema de fecha. |
| `format` | `String` | `%d/%m` | Formato de fecha strftime. |
| `font` | `String` | `Default` | Fuente de mapa de bits integrada (`Default`) o archivo de fuente de `/fonts/`. |
| `size` | `int` | `2` | Factor de escalado de la fuente. |
| `color_1` | `String` | `#FFFFFF` | Color hexadecimal primario. |
| `color_2` | `String` | `#FFFFFF` | Color hexadecimal secundario. |
| `offset_x` | `int` | `0` | Desplazamiento horizontal en píxeles. |
| `offset_y` | `int` | `0` | Desplazamiento vertical en píxeles. |

### Motor: `crypto`
| Campo | Tipo | Por defecto | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `symbols` | `String` | `BTC,ETH` | Separados por comas | Símbolos de criptomonedas a monitorear (CoinGecko / Binance). |
| `show_chart` | `bool` | `true` | `true`, `false` | Mostrar el gráfico sparkline histórico. |
| `chart_timeframe` | `Options` | `daily` | `hourly`, `daily`, `weekly`, `monthly` | Intervalo temporal para el historial de precios. |
| `duration_sec` | `int` | `5` | `2` a `60` | Segundos de permanencia en cada página (alias `page_seconds`). Como `crypto` es autónomo (`selfPaced() == true`), este tiempo por página controla la duración completa de la ranura de rotación para mostrar todas las criptomonedas configuradas antes de avanzar. |
| `cache_ttl_min` | `int` | `1` | `1` a `60` | Minutos de caché para la cotización. |

### Motor: `stock`
| Campo | Tipo | Por defecto | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `symbols` | `String` | `AAPL,NVDA,TSLA` | Separados por comas | Tickers bursátiles a monitorear (Yahoo Finance). |
| `show_chart` | `bool` | `true` | `true`, `false` | Mostrar el gráfico sparkline histórico. |
| `chart_timeframe` | `Options` | `daily` | `hourly`, `daily`, `weekly`, `monthly` | Intervalo temporal para el historial de precios. |
| `duration_sec` | `int` | `5` | `2` a `60` | Segundos de permanencia en cada página (alias `page_seconds`). Como `stock` es autónomo (`selfPaced() == true`), este tiempo por página controla la duración completa de la ranura de rotación para mostrar todas las acciones configuradas antes de avanzar. |
| `cache_ttl_min` | `int` | `1` | `1` a `60` | Minutos de caché para la cotización. |

### Motor: `weather`
| Campo | Tipo | Predeterminado | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `api_key` | `String` | `""` | Clave API gratuita | Clave API de OpenWeatherMap (gratis en [openweathermap.org](https://home.openweathermap.org/users/sign_up)). |
| `city` | `String` | `""` | Texto | Ubicación de la ciudad para el pronóstico (ver guía abajo). |
| `units` | `Options` | `metric` | `metric`, `imperial` | Unidad de temperatura: `metric` para Celsius (°C) o `imperial` para Fahrenheit (°F). Las temperaturas llevan el signo de grado ("90°F"); en °F la máxima se muestra encima de la mínima (convención de EE. UU.). |
| `lang` | `Options` | `en` | `en`, `fr`, `es` | Idioma de las etiquetas de días (TODAY / AUJ. / HOY). |
| `offset_x` | `int` | `0` | `-64` a `64` | Desplazamiento horizontal de píxeles. |
| `offset_y` | `int` | `0` | `-32` a `32` | Desplazamiento vertical de píxeles. |

#### Cómo formatear el campo `city` en OpenWeatherMap
OpenWeatherMap utiliza el código de país ISO 3166 (y el código de estado de 2 letras para EE. UU.):
* **Ubicaciones Internacionales:** Use `Ciudad,CodigoPais` (ej. `Paris,FR`, `London,GB`, `Tokyo,JP`, `Montreal,CA`).
* **Ubicaciones en Estados Unidos:** Use `Ciudad,CodigoEstado,CodigoPais` (ej. `Tucson,AZ,US`, `Miami,FL,US`, `Dallas,TX,US`).
* **Dónde buscar el nombre exacto:** Vaya a [openweathermap.org](https://openweathermap.org) y busque su ciudad.

### Motor: `system_info` (Monitor de Sistema)
| Campo | Tipo | Por defecto | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `theme` | `int` | `0` | `0` a `2` | Tema visual: `0` = Barras de nivel de color, `1` = Cuadrícula compacta 4 bloques, `2` = Terminal Retro. |
| `show_cpu` | `bool` | `true` | `true`, `false` | Muestra el porcentaje de uso de CPU en tiempo real (CPU %). |
| `show_ram` | `bool` | `true` | `true`, `false` | Muestra el porcentaje de uso de memoria RAM (RAM %). |
| `show_temp` | `bool` | `true` | `true`, `false` | Muestra la temperatura de hardware del SoC (escala dinámica verde/ámbar/rojo). |
| `show_uptime` | `bool` | `true` | `true`, `false` | Muestra el tiempo de actividad del sistema (Uptime) en horas/días. |
| `temp_unit` | `Options` | `C` | `C`, `F` | Unidad de temperatura: Celsius (`C`) o Fahrenheit (`F`). |
| `offset_x` | `int` | `0` | `-64` a `64` | Desplazamiento horizontal en píxeles. |
| `offset_y` | `int` | `0` | `-32` a `32` | Desplazamiento vertical en píxeles. |

### Motor: `gnews` (Noticias en Vivo y Ticker GNews)

El motor `gnews` muestra un teletipo de noticias en tiempo real alimentado por la API de [GNews.io](https://gnews.io). Incluye un grupo multi-clave de API con conmutación por error automática, persistencia en tarjeta SD/disco y gestión optimizada de cuotas diarias.

| Campo | Tipo | Por defecto | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `api_key` | `String` | `""` | Claves separadas por comas | Claves API de GNews.io (admite múltiples claves: `clave1,clave2,clave3` para grupo multi-cuenta con conmutación automática). |
| `category` | `Options` | `technology` | `general`, `world`, `nation`, `business`, `technology`, `entertainment`, `sports`, `science`, `health` | Categoría temática principal o lista separada por comas para rotación. |
| `keywords` | `String` | `""` | Texto / Consulta | Palabras clave de búsqueda o etiquetas personalizadas (ej. `ai OR arcade`). |
| `lang` | `Options` | `auto` | `auto`, `en`, `fr`, `es`, `de`, `it`, `pt`, `nl`, `ru`, `zh`, `ja` | Idioma de las noticias (`auto` sincroniza con el sistema). |
| `country` | `Options` | `auto` | `auto`, `us`, `fr`, `gb`, `es`, `de`, `ca`, `it`, `jp`, `au`, `br`, `in` | Edición regional por país. |
| `max_articles` | `int` | `5` | `3` a `15` | Cantidad máxima de artículos almacenados en caché y seleccionados en orden aleatorio sin repetición entre ranuras de rotación. |
| `articles_per_rotation` | `int` | `2` | `1` a `15` | Rotación con ritmo propio: cantidad de artículos aleatorios a desplazar por completo (`PauseStart` -> `Scrolling` -> `PauseEnd`) antes de avanzar la rotación. |
| `requests_per_day` | `int` | `10` | `1` a `100` | Presupuesto total de solicitudes API por cada 24 horas (nivel gratuito GNews: 100 sol/día por clave). |
| `force_refresh` | `bool` | `false` | `true`, `false` | Acción: purga inmediatamente la caché del idioma anterior y consulta la API sin reiniciar contadores de cuota diaria. |
| `cache_ttl_min` | `int` | `30` | `5` a `120` | Intervalo mínimo de refresco de caché en minutos. |
| `display_mode` | `Options` | `smooth_scroll` | `smooth_scroll`, `vertical_crawl`, `static_paged`, `serpentine` | Estilo de animación (desplazamiento horizontal fluido, desplazamiento vertical, paginación multilínea, o serpentín alternado). |
| `scroll_speed` | `int` | `3` | `1` a `10` | Velocidad de desplazamiento (1: Lento a 10: Turbo). |
| `scroll_pause_start_ms` | `int` | `1200` | `0` a `4000` | Tiempo de pausa inicial (ms) antes de comenzar el desplazamiento del artículo. |
| `scroll_pause_end_ms` | `int` | `1000` | `0` a `4000` | Tiempo de pausa final (ms) al terminar el artículo antes de cambiar. |
| `article_duration_sec` | `int` | `12` | `5` a `60` | Duración de visualización de respaldo por artículo en segundos. |
| `theme` | `Options` | `category_dynamic` | `category_dynamic`, `breaking_crimson`, `cyberpunk`, `monochrome_paper` | Esquema de colores visual. |
| `show_title` | `bool` | `false` | `true`, `false` | Incluye el titular del artículo en el texto desplazado. |
| `show_description` | `bool` | `false` | `true`, `false` | Incluye el resumen / entradilla del artículo en el texto desplazado. |
| `show_content` | `bool` | `true` | `true`, `false` | Incluye el cuerpo del artículo en el texto desplazado (con respaldo automático a descripción/título si está vacío). |
| `show_category_badge` | `bool` | `true` | `true`, `false` | Muestra la píldora de categoría en color (`[TECH]`, `[WORLD]`, etc.). |
| `show_source` | `bool` | `true` | `true`, `false` | Muestra el nombre de la fuente de noticias (`BBC News`, `Reuters`, etc.). |
| `show_time_ago` | `bool` | `true` | `true`, `false` | Muestra la antigüedad relativa (`5m ago`, `2h ago`). |
| `show_beacon` | `bool` | `true` | `true`, `false` | Muestra la baliza luminosa de directo parpadeante. |
| `show_progress_dots` | `bool` | `true` | `true`, `false` | Muestra los puntos de progreso (`● ○ ○ ○ ○`). |

#### Arquitectura y Optimización de Cuotas GNews
1. **Grupo Multi-Clave y Conmutación Automática (Failover):**
   - Puede ingresar múltiples claves API separadas por comas (`api_key: "clave1,clave2,clave3"`).
   - Si una clave resulta inválida (`HTTP 401/403`) o agota su cuota de 100 solicitudes/día (`HTTP 429/403`), el motor conmuta instantáneamente a la siguiente clave y reintenta la solicitud.
   - 2 cuentas = 200 solicitudes/día; 3 cuentas = 300 solicitudes/día.
2. **Persistencia en Archivo (`/gnews_cache.json` en SD/SPIFFS) y Selección Aleatoria:**
   - Los artículos y la telemetría se guardan en almacenamiento local. Al reiniciar, las noticias se muestran al instante sin consumir cuota API.
   - En cada ranura de rotación, los titulares en caché se seleccionan mediante una permutación aleatoria Fisher-Yates sin repetición para mostrar todas las noticias de forma equitativa incluso con tiempos de rotación cortos.
   - Si no hay conexión o se agota la cuota, las noticias persisten y siguen desplazándose 24/7.
3. **Presupuesto Diario de Solicitudes (Por defecto: 10 sol/día) y Protección de Claves Compartidas:**
   - Aunque las cuentas gratuitas de GNews.io permiten hasta 100 solicitudes/día por clave, los usuarios suelen compartir su clave con otros proyectos o sistemas domóticos externos.
   - Para evitar que ArcadeMatrix monopolice o agote la cuota externa, el motor utiliza por defecto un presupuesto conservador de **10 solicitudes al día** (`requests_per_day: 10`, distribuidas uniformemente cada 2h24: $\Delta t = \frac{86400}{10} = 8640\text{ s}$).
   - El usuario puede personalizar libremente este límite entre `1` y `100`. La interfaz web muestra dinámicamente el consumo respecto al presupuesto fijado (ej: `Clave 1 (..abcd): 4/10 reqs [Activa]`).
   - Si se definen varias categorías (ej: `technology,world`), las solicitudes rotan cíclicamente ($\frac{\text{requests\_per\_day}}{N}$ por tema).
4. **Actualizaciones Diferidas y Forzado Inmediato:**
   - Modificar opciones en la interfaz web se aplica en el siguiente ciclo programado para no malgastar cuota.
   - Activar `force_refresh: true` purga los artículos del idioma anterior y fuerza una consulta inmediata manteniendo los contadores diarios.
5. **Reinicio a Medianoche (00:00 UTC):**
   - El cambio de día calendario restablece automáticamente los contadores de consumo a 0 y borra las alertas de límite de cuota.

### Motor: `agenda` (Agenda Conectada iCal `.ics`)
El motor `agenda` descarga y filtra en streaming calendarios estándar RFC 5545 `.ics` / `webcal://` (Google Calendar, Apple iCloud, Outlook / Microsoft 365, Proton, Nextcloud) hacia una caché binaria compacta en MicroSD (`/cache/agenda_<instance_id>.bin`, cabecera `AgendaCacheHeader` de 24 bytes + hasta 12 registros `AgendaEventPod` de 96 bytes) con cero RAM persistente en reposo (`sizeof(AgendaEngine) <= 1600`).

| Campo | Tipo | Por defecto | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `ics_url_1` | `String` | `""` | URL `.ics` / `webcal://` | URL privada iCal del calendario principal. |
| `ics_label_1` | `String` | `"Perso"` | Texto corto | Insignia corta del calendario principal. |
| `ics_color_1` | `Color` | `#00E5FF` | Color Hex | Color de acento del calendario principal. |
| `ics_url_2` | `String` | `""` | URL `.ics` / `webcal://` | Segundo flujo iCal opcional fusionado cronológicamente. |
| `ics_label_2` | `String` | `"Pro"` | Texto corto | Insignia corta del calendario secundario. |
| `ics_color_2` | `Color` | `#FFB300` | Color Hex | Color de acento del calendario secundario. |
| `view_mode` | `Options` | `auto` | `auto,multiday_scroll,cards,split_deck,ticker` | Diseño visual: Auto, Desplazamiento Vertical Multidía, Tarjetas Deslizantes, Doble Panel o Ticker Horizontal. |
| `theme` | `Options` | `cyber_arcade` | `cyber_arcade,amber_dmd,matrix_green,snes_rpg,minimal_clean` | Paleta de colores y estilo de marco para la agenda. |
| `scroll_speed` | `Options` | `normal` | `slow,normal,fast` | Velocidad de desplazamiento vertical multidía, del ticker horizontal y de títulos largos. |
| `slide_duration_sec` | `int` | `5` | `3` a `20` | Segundos por tarjeta o página al alternar eventos de varios días. |
| `cache_ttl_min` | `int` | `60` | `15` a `1440` | Duración de validez de la caché MicroSD en minutos antes de refrescar (`0 ms` de corte cuando está fresca). |
| `horizon_days` | `int` | `7` | `1` a `30` | Horizonte en días para filtrar eventos y expandir recurrencias `RRULE`. |
| `events_shown` | `int` | `5` | `1` a `8` | Número máximo de próximas citas mostradas en el horizonte multidía. |
| `show_relative_time` | `bool` | `true` | `true`, `false` | Muestra cuentas regresivas relativas (ej. `EN 12 MIN`, `+3D`). |
| `show_badges` | `bool` | `true` | `true`, `false` | Muestra las insignias de origen (`[Perso]`, `[Pro]`) junto a los eventos. |
| `empty_behavior` | `Options` | `chill` | `chill`, `skip` | Cuando no hay eventos previstos: `chill` muestra la escena retro Free Play con Metool durmiendo, `skip` salta inmediatamente al siguiente turno. |
| `imminent_min` | `int` | `15` | `0` a `60` | Minutos antes del inicio de un evento para activar la cuenta atrás arcade (`0` = desactivado). |
| `fun_sprites` | `bool` | `true` | `true`, `false` | Muestra iconos pixel-art contextuales (pastel, llamada cyber, corazón médico, mando) y cameos compartidos de `ClockSpriteBank`. |

### Compañero de Sincronización de Consola (`RetroAchievements y High Scores`)
Cuando `mqtt.enabled` está activo y los scripts compañeros (`arcadematrix_companion_sync.py`) están instalados en Batocera, Recalbox o RetroPie:
- **`sync_show_hiscores`** (`bool`, por defecto `true`): Muestra de forma oportunista la tarjeta **Salón de la Fama** (Top 5 récords locales MAME/FBNeo `.hi`) durante la partida.
- **`sync_show_ra`** (`bool`, por defecto `true`): Muestra de forma oportunista la tarjeta **RetroAchievements** (barra de progreso, puntos y último trofeo desbloqueado).
- **`sync_celebrate_events`** (`bool`, por defecto `true`): Preempta la pantalla (`DisplaySourceId::SYNC_CELEBRATION = 55`, `7500 ms`) a 60 FPS con fuegos artificiales enteros `Q8.8` y cameo del héroe de la consola al desbloquear un trofeo `[RCHEEVOS]` en vivo o batir un récord Top 3 al salir del juego.
- **`sync_card_duration_sec`** (`int`, por defecto `8`, `4..20`): Duración de visualización de cada tarjeta compañero en segundos.
- **`ra_web_api_key`** (`String`, por defecto `""`): Clave Web API de RetroAchievements opcional.

### Overlay Transversal: `fighter` (Combate M.U.G.E.N)
> [!NOTE]
> `FighterEngine` **no** es un motor independiente registrado en `EngineRegistry` (`instances`). Opera como un **overlay decorativo transversal** superpuesto a las pantallas de rotación activas (`RotationManager` etapa 2) cuando está habilitado globalmente en el bloque `system` (`idle_fighter_enabled`, `idle_fighter_interval`, `fighter_theme`, `fighter_1`, `fighter_2`, `fighter_stage`) y activado por slot mediante `rotation[i].overlays.fighter = true`.

| Campo del Sistema | Tipo | Por defecto | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `idle_fighter_enabled` | `bool` | `true` | `true`, `false` | Interruptor principal para el overlay decorativo de Luchador. |
| `idle_fighter_interval` | `int` | `5` | `1` a `3600` | Segundos entre dos animaciones de combate. |
| `fighter_theme` | `int` | `0` | `0`, `1` | Estilo visual del overlay (`0` = Idle / Street Brawlers, `1` = Arena M.U.G.E.N completa). |
| `fighter_1` | `String` | `Random` | Nombre de carpeta | Luchador P1 (`Random` para selección automática). |
| `fighter_2` | `String` | `Random` | Nombre de carpeta | Luchador P2 (`Random` para selección automática). |
| `fighter_stage` | `String` | `None` | Nombre del escenario | Escenario de fondo opcional (`None` para superponer sobre el motor activo). |

### Motor: `music_player` (Reproductor Musical Universal)
| Campo | Tipo | Por defecto | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `show_source` | `bool` | `true` | `true`, `false` | Muestra la insignia de la fuente de audio activa (Bluetooth A2DP, Web Radio o Reproductor SD). |
| `show_title` | `bool` | `true` | `true`, `false` | Muestra el título de la pista o emisora actual. |
| `show_artist` | `bool` | `true` | `true`, `false` | Muestra el artista o los metadatos del álbum actual. |
| `show_progress` | `bool` | `true` | `true`, `false` | Muestra la barra de progreso de reproducción en la parte inferior. |
| `show_visualizer` | `bool` | `true` | `true`, `false` | Muestra el visualizador de espectro de audio en tiempo real durante la reproducción. |
| `marquee_speed` | `int` | `40` | `10` a `200` | Velocidad de desplazamiento en milisegundos por paso para títulos largos. |

### Motor: `google_cast` (Google Home / Nest Audio)
| Campo | Tipo | Por defecto | Descripción |
| :--- | :--- | :--- | :--- |
| `device_ip` | `String` | `""` | IP estática de su altavoz Google Home / Nest Audio. Deje en blanco para descubrimiento mDNS automático en la red local. |
| `device_name` | `String` | `""` | Filtro por nombre del dispositivo (ej. `Salón`) durante el escaneo automático en la LAN. |
| `show_album_art` | `bool` | `true` | Descarga y muestra la carátula del álbum en el lado izquierdo de la matriz. |
| `show_progress` | `bool` | `true` | Muestra la barra de progreso de reproducción en la parte inferior. |
| `show_visualizer` | `bool` | `true` | Muestra un ecualizador de frecuencias de audio animado durante la reproducción. |
| `show_volume` | `bool` | `true` | Muestra el nivel de volumen actual del altavoz Google Nest. |

### Motor: `spotify` (Reproductor Oficial Spotify)
| Campo | Tipo | Por defecto | Descripción |
| :--- | :--- | :--- | :--- |
| `client_id` | `String` | `""` | Su Client ID de Spotify Developer API. |
| `client_secret` | `String` | `""` | Su Client Secret de Spotify Developer API (opcional para PKCE). |
| `refresh_token` | `String` | `""` | Su Refresh Token OAuth2 de Spotify para sincronización continua de reproducción. |
| `show_album_art` | `bool` | `true` | Descarga y muestra la carátula de álbum a todo color de Spotify. |
| `show_progress` | `bool` | `true` | Muestra la barra de progreso temporal de la pista en la parte inferior. |
| `show_visualizer` | `bool` | `true` | Muestra un ecualizador de audio animado durante la reproducción. |
| `show_volume` | `bool` | `true` | Muestra el porcentaje de volumen de reproducción de Spotify activo. |

### Motor: `gifs`
| Campo | Tipo | Predeterminado | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `playlists` | `String` (Multi) | `""` | Opciones desde `/api/playlists` | Carpetas / Listas de reproducción de GIFs activas para rotar (separadas por comas). |

### Motor: `message`
| Campo | Tipo | Predeterminado | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `text` | `String` | `Hello` | Texto | Texto del mensaje o cartel a mostrar. |
| `color` | `String` | `#ffffff` | Color Hex | Color del texto en formato `#RRGGBB`. |
| `size` | `int` | `1` | `1` a `4` | Multiplicador de escala de la fuente. |
| `direction` | `Options` | `left` | `left`, `none` | Dirección de desplazamiento (`left` para desplazamiento hacia la izquierda, `none` para texto estático centrado). |
| `speed` | `int` | `50` | `10` a `200` | Milisegundos por píxel de desplazamiento (menor = más rápido; ignorado en estático). |
| `font` | `String` | `Default` | Dinámico | Archivo de fuente desde `/fonts/`. |

### Motor: `dashboard` (Master Deck Horizontal y Hub Multi-Widgets)
| Campo | Tipo | Predeterminado | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `clock_mode` | `Options` | `1` | `0:Digital Modern, 1:Pixel-Art Watch Dial, 2:Minimal` | Estilo visual del reloj principal. |
| `theme` | `Options` | `0` | `0:Cyberpunk Neon, 1:Arcade Amber HUD, 2:Minimalist Luxury, 3:Matrix Phosphor` | Paleta de colores para widgets y bisel. |
| `show_clock` | `bool` | `true` | `true`, `false` | Muestra el reloj principal. |
| `show_world_clock` | `bool` | `true` | `true`, `false` | Muestra el distintivo de husos horarios mundiales. |
| `world_clocks` | `String` (Multi) | `NYC,TYO,LON` | Etiquetas preestablecidas / Texto libre | Códigos de ciudades/aeropuertos mundiales (`NYC`, `TYO`, `LON`, `PAR`, `LAX`, `SFO`, `DXB`, `SIN`, `HKG`, `SYD`, `BER`, `ROM`, `MAD`, `AMS`, `YUL`, `UTC`) o compensaciones personalizadas (`REU:+4`, `NYC:-4`). |
| `show_weather` | `bool` | `true` | `true`, `false` | Muestra el tiempo exterior y la temperatura. |
| `weather_city` | `String` | `Paris` | Texto | Ciudad para los pronósticos meteorológicos. |
| `weather_api_key` | `String` | `""` | Clave API Opcional | Clave API de OpenWeatherMap (dejar en blanco para usar el servicio gratuito Open-Meteo sin clave). |
| `show_indoor_temp` | `bool` | `true` | `true`, `false` | Muestra la temperatura y humedad interior del sensor SHTC3. |
| `temp_unit` | `Options` | `system` | `system:System (General), C:Celsius (°C), F:Fahrenheit (°F)` | Unidad de visualización de temperatura. |
| `temp_offset` | `float` | `""` | `-30.0` a `30.0` | Offset de calibración para compensar la disipación térmica de la CPU (dejar en blanco para el ajuste general). |
| `refresh_interval` | `Options` | `10` | `1`, `5`, `10`, `15`, `30`, `60` min | Frecuencia de actualización de datos meteorológicos y de mercado. |
| `format_24h` | `Options` | `system` | `system:System (General), 24h:24 Horas, 12h:12 Horas` | Formato de hora 24h o 12h AM/PM. |
| `lang` | `Options` | `system` | `system:System (General), fr:Français, en:English, es:Español` | Idioma de las descripciones del clima y etiquetas de los widgets (`system` sincroniza con el idioma general). |
| `show_markets` | `bool` | `true` | `true`, `false` | Muestra la marquesina de cotizaciones de criptomonedas y acciones. |
| `tracked_markets` | `String` (Multi) | `BTC,ETH,SOL,NVDA` | Top 20 / Texto libre | Criptomonedas vía Binance (`BTC`, `ETH`, `SOL`, `DOGE`, `XRP`, `PEPE`, `KAS`, `TAO`, `SUI`...) y Acciones/ETFs vía Yahoo Finance (`NVDA`, `AAPL`, `TSLA`, `MSFT`, `GOOG`, `AMZN`, `SPY`, `QQQ`, `PLTR`, `MSTR`...). |
| `show_sysinfo` | `bool` | `true` | `true`, `false` | Muestra la barra de estado del sistema (RAM, CPU, WiFi). |
| `show_date` | `bool` | `true` | `true`, `false` | Muestra el distintivo de día y fecha. |
| `show_seconds` | `bool` | `true` | `true`, `false` | Muestra el segundero o los dígitos de segundos. |
| `smooth_seconds` | `bool` | `true` | `true`, `false` | Movimiento continuo suave del segundero frente a tictac neto de 1s. |
| `offset_x` | `int` | `0` | `-64` a `64` | Desplazamiento horizontal en píxeles. |
| `offset_y` | `int` | `0` | `-32` a `32` | Desplazamiento vertical en píxeles. |

> **Auto-Escalado Dinámico**: Cuando los widgets están ocultos, la pantalla se redimensiona dinámicamente para ocupar el 100% de la matriz sin bordes negros ni espacios vacíos.

### Motor: `audiovisualizer` (Visualizador de Audio en Tiempo Real)
| Campo | Tipo | Predeterminado | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `style` | `Options` | `spectrum` | `spectrum`, `waveform`, `radial`, `neon_fire` | Modo de renderizado: Barras de Espectro, Osciloscopio, Radial Circular o Fuego Neón. |
| `gain` | `int` | `24` | `0` a `30` | Ganancia del micrófono por hardware en dB (códec ES7210). |
| `color_theme` | `Options` | `rainbow` | `rainbow`, `neon`, `fire`, `matrix` | Gradiente de color para barras y ondas. |

### Motor: `decibelMeter` (Sonómetro de Nivel Acústico)
| Campo | Tipo | Predeterminado | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `alert_threshold_db` | `int` | `85` | `40` a `120` | Umbral de advertencia de presión acústica. |
| `show_peak` | `bool` | `true` | `true`, `false` | Muestra el indicador de pico sostenido. |

### Motor: `temp` (Monitor de Clima Interior)
| Campo | Tipo | Predeterminado | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `show_humidity` | `bool` | `true` | `true`, `false` | Muestra el porcentaje de humedad relativa. |
| `temp_unit` | `Options` | `C` | `C`, `F` | Visualización en Celsius o Fahrenheit. |
| `temp_offset` | `float` | `-3.5` | `-30.0` a `30.0` | Compensación de calibración (en la unidad elegida). |

### Motor: `marquee`
| Campo | Tipo | Predeterminado | Descripción |
| :--- | :--- | :--- | :--- |
| *(auto)* | `None` | — | Motor interno de sincronización de marquesinas Pixelcade / Recalbox / Batocera recibidas mediante MQTT o Webhook. |

### Motor: `mqttdata` (Datos MQTT)
| Campo | Tipo | Por defecto | Descripción |
| :--- | :--- | :--- | :--- |
| `topics` | `String` | `""` | Topics MQTT completos separados por comas, una página cada uno, en este orden. Hasta 6 (4 en placas sin PSRAM). |

Muestra páginas publicadas vía MQTT por cualquier publicador: un `value`, una `table` de hasta 4 valores, un `graph` o una página `weather`, según el `type` de cada mensaje. Aquí solo se configuran los topics; todo lo demás (tiempo por página, títulos, colores) viene de los mensajes, que deben publicarse **retenidos**. La pantalla solo se conecta mientras se muestra y fija su propio tiempo (un ciclo de sus páginas), así que su duración en la rotación se ignora. Protocolo, formatos, límites y avisos: [MQTT_DATA_CONTRACT_ES.md](MQTT_DATA_CONTRACT_ES.md). Blueprints de Home Assistant: [HOME_ASSISTANT_ES.md](HOME_ASSISTANT_ES.md).

Ejemplo de instancia: `{"instance_id":"home_data","engine_id":"mqttdata","config":{"topics":"arcadematrix/weather/local,arcadematrix/graph/inside,arcadematrix/value/outside"}}`.

### Motores: `retro_games`, `movie_showcase`, `series_showcase`, `anime_showcase` (DMD Media Showcase)
> [!IMPORTANT]
> Estos 4 motores Showcase **funcionan exclusivamente con la aplicación complementaria [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase) instalada en otra máquina de la misma red local** (Raspberry Pi, NAS, servidor Docker o PC). La conexión al servidor se configura una sola vez de forma global en el bloque `showcase` de `/config/network.json` (o mediante la tarjeta unificada **Showcase Server** en la pestaña Settings de la Web UI).

| Campo Raíz `showcase` | Tipo | Por defecto | Descripción |
| :--- | :--- | :--- | :--- |
| `showcase.enabled` | `bool` | `false` | Interruptor de activación global (desactivado por defecto para evitar peticiones de red innecesarias si `dmd_media_showcase` no está instalado). |
| `showcase.server_url` | `String` | `"http://dmdmediashowcase.local:8890"` | URL HTTP pre-rellenada (autodescubrimiento mDNS) de su servidor **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en la red local (verificada por el indicador **`🟢 Comunicación OK`** en la Web UI). |
| `showcase.transport_mode` | `Options` | `mqtt_tcp` | Protocolo de transporte (`mqtt_tcp` para control MQTT en tiempo real + streaming HTTP/1.1 directo `DMDZ` v2 / `DMDS` sin pérdida cero-heap, o `http_poll` para sondeo HTTP directo). |
| `showcase.use_showcase_broker` | `bool` | `true` | Conecta automáticamente al broker MQTT alojado en el servidor Showcase (`<server_ip>:1883`). |
| `showcase.mqtt_broker_source` | `Options` | `global` | Fuente del broker MQTT cuando `use_showcase_broker` es `false` (`global` usa `mqtt.server`, `custom` usa `mqtt_custom_url`). |
| `showcase.mqtt_custom_url` | `String` | `""` | URL personalizada del broker MQTT (ej. `mqtt://192.168.1.200:1883`) cuando `mqtt_broker_source` es `custom`. |

| Campo de Instancia (`retro_games`, `movie_showcase`, `series_showcase`, `anime_showcase`) | Tipo | Por defecto | Opciones | Descripción |
| :--- | :--- | :--- | :--- | :--- |
| `text_scroll_speed` | `Options` | `4` | `1` a `10` (`slow`, `normal`, `fast`) | Velocidad de lectura del desplazamiento completo de la sinopsis en la tarjeta de información (`1` = Lento .. `10` = Turbo). |
| `jacket_panorama` | `bool` | `true` | `true`, `false` | Desplaza verticalmente la portada/póster a ancho completo después de la tarjeta de información. |
| `marquee_panorama` | `bool` | `false` | `true`, `false` | Desplaza verticalmente la marquesina arcade o el banner después del póster. |
| `snapshot_panorama_count` | `int` | `0` | `0` a `5` | Capturas adicionales para desplazar de arriba a abajo (`0`..`5`). |
| `video_max_duration_s` | `int` | `8` | `2` a `120` | Segundos máximos para el clip de vídeo RGB565. |
| `video_fps` | `int` | `15` | `8` a `60` | Velocidad de fotogramas objetivo para los clips de vídeo RGB565 transmitidos. |
| `video_mode` | `Options` | `auto_action` | `auto_action`, `panorama`, `center_crop` | Estrategia de encuadre de vídeo impulsada por `dmd_gif_converter` (`auto_action` IA Let Me Handle It, `panorama` barrido vertical de arriba a abajo, o `center_crop` recorte central fijo). |
| `show_poster` | `bool` | `true` | `true`, `false` | Muestra la miniatura ajustada en la tarjeta. |
| `show_synopsis` | `bool` | `true` | `true`, `false` | Desplaza el resumen del argumento traducido en la tarjeta. |
| `show_video` | `bool` | `true` | `true`, `false` | Transmite el clip de vídeo RGB565 si está disponible. |
| `color_boost` | `Options` | `auto` | `auto`, `pixel_art`, `anime`, `cinema` | Perfil de colorimetría para paneles LED HUB75 (`auto` IA Smart Color Boost Let Me Handle It, o ajuste fijo `pixel_art`, `anime`, `cinema`). |
| `lang` | `Options` | `system` | `system,en,fr,es,de,it` | Idioma de títulos y sinopsis (`system` sincroniza con el idioma configurado en el DMD). |
| `systems` | `List` | `""` | Dinámico (`/api/v1/games/filters`) | (`retro_games` únicamente) Filtrar por sistemas arcade/consola (dejar vacío para todos). |
| `genres` | `List` | `""` | Dinámico (`/api/v1/{domain}/filters`) | Filtrar por géneros obtenidos dinámicamente del servidor Showcase. |
| `decades` | `List` | `""` | Dinámico (`/api/v1/{domain}/filters`) | Filtrar por décadas obtenidas dinámicamente del servidor Showcase. |
| `video_type` | `Options` | `any` / `opening` | `any`, `trailer`, `scene`, `opening`, `ending` | (`movie_showcase`, `series_showcase`, `anime_showcase`) Tipo de clip de vídeo preferido. |

---

## 10. Arquitectura de Almacenamiento Modular y Caché Working-Set

ArcadeMatrix v4 desacopla la persistencia de configuración del hardware de tarjeta SD física mediante la capa de abstracción `IConfigStorage`:

```text
 ┌─────────────────────────────────────────────────────────────┐
 │                      ConfigLoader                           │
 └──────────────┬───────────────────────────────┬──────────────┘
                │                               │
                ▼                               ▼
 ┌─────────────────────────────┐ ┌─────────────────────────────┐
 │      WorkingSetCache        │ │       IConfigStorage        │
 │                             │ │                             │
 │ • Rastreo de bits dirty     │ │ • SdConfigStorage (Hardware)│
 │ • Mutaciones atómicas en RAM│ │ • MemoryConfigStorage (Mock)│
 │ • Cero bloqueos FS Core 1   │ │ • Semántica rename atómica  │
 └─────────────────────────────┘ └─────────────────────────────┘
```

1. **Interfaz `IConfigStorage`**: Backend de sistema de archivos abstracto compatible con escritura atómica de cadenas (`writeStringAtomic`), lectura continua, comprobación de existencia y listado de directorios.
2. **`SdConfigStorage`**: Backend de hardware de producción que gestiona SdFat con bloqueo de bus SPI por hardware (`SdLockGuard`), escribiendo en un archivo temporal (`.tmp`) seguido de un renombramiento atómico para evitar corrupciones por cortes de energía imprevistos.
3. **`MemoryConfigStorage`**: Backend en memoria RAM (Heap) utilizado para pruebas unitarias herméticas fuera del hardware (`test_core`), simulación y funcionamiento sin tarjeta SD.
4. **`WorkingSetCache`**: Gestor de estado dirty en memoria en Core 0. Las mutaciones (guardados desde la interfaz Web o actualizaciones MQTT) actualizan de inmediato la caché en RAM y publican instantáneas atómicas hacia Core 1 sin esperar las operaciones lentas de la tarjeta SD. Una sincronización asíncrona vuelca los archivos sucios al almacenamiento persistente en segundo plano.

---

*Nota: Todos los esquemas se pueden consultar en vivo en formato JSON mediante `GET /api/engines` (catálogo ligero) o de forma granular por motor con sus campos completos mediante `GET /api/engines/{id}`.*
