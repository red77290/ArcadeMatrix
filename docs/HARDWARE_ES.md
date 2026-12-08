# Requisitos de Hardware y Matriz de Capacidades

[English](HARDWARE.md) | 🇫🇷 [Français](HARDWARE_FR.md) | 🇪🇸 Español

## Índice

- [1. Perfiles de Placa Compatibles](#1-perfiles-de-placa-compatibles)
- [2. Matriz de Disponibilidad de Motores](#2-matriz-de-disponibilidad-de-motores)
- [3. Consideraciones de Alimentación](#3-consideraciones-de-alimentación)
- [4. Compatibilidad Universal de Motores: Auto Depth y Auto Buffer](#4-compatibilidad-universal-de-motores-auto-depth-y-auto-buffer)
- [5. Compatibilidad de Hardware Detallada y Precarga TLS](#5-compatibilidad-de-hardware-detallada-y-precarga-tls)

---

## 1. Perfiles de Placa Compatibles

ArcadeMatrix admite tres destinos de firmware en dos niveles de capacidad de hardware:

### 1.1 ESP32 Estándar (`esp32dev`)
- **Microcontrolador**: ESP32 de doble núcleo clásico (NodeMCU, ESP32 Dev Module).
- **RAM**: ~320 KB de SRAM interna (sin PSRAM).
- **Almacenamiento**: Tarjeta SD por SPI (VSPI: `CS=5, SCK=18, MISO=19, MOSI=23`).
- **Resolución de Matriz**: Hasta 128x32 o 64x64.
- **Audio / Sensores**: Módulos externos opcionales INMP441 / SHTC3.

### 1.2 ESP32-S3 Genérico N16R8 / N8R8 (`esp32s3_n16r8`)
- **Microcontrolador**: ESP32-S3 de doble núcleo con **Flash Quad SPI** (`8 MB` o `16 MB`, `QIO`) + **PSRAM Octal** (`8 MB`, `OPI`) — p. ej. `ESP32-S3-DevKitC-1-N16R8` o `N8R8`.
- **Detección Dinámica de Memoria**: Detecta automáticamente el tamaño físico de Flash (`8 MB` / `16 MB` / `32 MB`) y PSRAM en el arranque.
- **Almacenamiento**: `SD_MMC` de 1 bit de alta velocidad (`CLK=1`, `CMD/MOSI=44` [serigrafiado como **`RX`** en placas DevKitC-1], `D0/MISO=17`; conectar `DAT3/CS` a `3.3V` mediante una resistencia de `10kΩ`).
- **Resolución de Matriz**: Hasta 256x64 (doble búfer DMA SPIRAM soportado).

### 1.3 Waveshare ESP32-S3 Matrix Board (`esp32s3_waveshare`)
- **Microcontrolador**: ESP32-S3 de doble núcleo (`N32R16V`) con **32 MB Flash Octal (`OPI`)** + **16 MB PSRAM Octal (`OPI`)**.
- **Almacenamiento**: `SD_MMC` de 1 bit de alta velocidad (`D0=17, CMD=44, CLK=1`).
- **Periféricos integrados**: Códec de audio I2S ES7210 + micrófono digital, DAC ES8311, sensor de temperatura/humedad SHTC3.
- **Resolución de Matriz**: Hasta 256x64 (doble búfer DMA SPIRAM soportado).

### 1.4 Pinout ESP32-S3 (`esp32s3_n16r8` y `esp32s3_waveshare`)

| Subsistema | Señal (SD_MMC / Etiqueta Adaptador SPI) | GPIO ESP32-S3 | Notas |
|---|---|---|---|
| **Matriz HUB75** | `R1, G1, B1` | `GPIO 4, 5, 6` | Datos RGB mitad superior |
| **Matriz HUB75** | `R2, G2, B2` | `GPIO 7, 15, 16` | Datos RGB mitad inferior |
| **Matriz HUB75** | `A, B, C, D, E` | `GPIO 18, 8, 3, 42, 9` | Líneas de dirección de fila (`E` en paneles de 64 filas) |
| **Matriz HUB75** | `LAT, OE, CLK` | `GPIO 40, 2, 41` | Latch, Output Enable, Reloj de píxel |
| **MicroSD (SD_MMC 1-bit)** | `CLK` (`CLK` / `SCK`) | `GPIO 1` | Reloj SDMMC por hardware |
| **MicroSD (SD_MMC 1-bit)** | `CMD` (**`MOSI`** en adaptadores SPI) | `GPIO 44` (**`RX`** en DevKitC-1) | Comando / Respuesta (pull-up `10kΩ` a `3.3V`) |
| **MicroSD (SD_MMC 1-bit)** | `DAT0 / D0` (**`MISO`** en adaptadores SPI) | `GPIO 17` | Línea de datos 0 (pull-up `10kΩ` a `3.3V`) |
| **MicroSD (SD_MMC 1-bit)** | `DAT3 / CS` (**`CS`** en adaptadores SPI) | `3.3V` | Pull-up a `3.3V` con resistencia de `10kΩ` (o dejar sin conectar si el adaptador 3.3V ya incluye resistencias pull-up de `10kΩ`) |
| **Bus I2C** | `SDA, SCL` | `GPIO 47, 48` | Sensores opcionales `SHTC3` (`0x70`), `QMI8658` (`0x6B`), `MPU6050` (`0x68`) |
| **Audio I2S** | `MCLK, BCLK, WS, DIN, DOUT` | `GPIO 12, 43 (`TX`), 38, 39, 21` | ES7210/ES8311 integrados o Micro/DAC I2S externo |

---

## 2. Matriz de Disponibilidad de Motores

| Motor / Función | ID Canónico | ESP32 Estándar (Sin PSRAM) | Waveshare ESP32-S3 (16MB PSRAM) | Requisito (`EngineRequirements`) |
|---|---|---|---|---|
| **Reloj** (36 Temas) | `clock` | ✅ Activo | ✅ Activo | Ninguno |
| **Fecha** | `date` | ✅ Activo | ✅ Activo | Ninguno |
| **Clima** | `weather` | ✅ Activo | ✅ Activo | `needsNetwork=true` |
| **Reproductor GIF** | `gifs` | ✅ Activo (Streaming SD) | ✅ Activo (Búfer PSRAM) | `needsSd=true` |
| **Ticker Cripto** | `crypto` | ✅ Activo (Profundidad dinámica 4-bit + precarga) | ✅ Activo (8-bit + Caché) | `needsNetwork=true`, `needsTls=true` |
| **Ticker Bolsa** | `stock` | ✅ Activo (Profundidad dinámica 4-bit + precarga) | ✅ Activo (8-bit + Caché) | `needsNetwork=true`, `needsTls=true` |
| **Visualizador de Audio** | `audiovisualizer` | ⚠️ Activo si micro I2S presente | ✅ Activo (ES7210 integrado) | `needsAudio=true` |
| **Sonómetro de Nivel Acústico** | `decibelMeter` | ⚠️ Activo si micro I2S presente | ✅ Activo (ES7210 integrado) | `needsAudio=true` |
| **Temperatura y Humedad** | `temp` | ⚠️ Activo si SHTC3 presente | ✅ Activo (SHTC3 integrado) | `needsTempSensor=true` |
| **Mensaje Personalizado** | `message` | ✅ Activo | ✅ Activo | Ninguno |
| **Google Cast / Nest** | `google_cast` | ✅ Activo | ✅ Activo | `needsNetwork=true` |
| **Reproductor Spotify** | `spotify` | ✅ Activo (Profundidad dinámica 4-bit) | ✅ Activo | `needsNetwork=true`, `needsTls=true` |
| **Monitor de Sistema** | `system_info` | ✅ Activo | ✅ Activo | Ninguno |
| **Reproductor Musical Universal** | `music_player` | 🚫 Omitido (*Requiere PSRAM y Salida de Audio*) | ✅ Activo | `needsPsram=true`, `needsAudioOutput=true` |
| **Dashboard Multi-Widgets** | `dashboard` | ✅ Activo (Profundidad dinámica 4-bit + precarga) | ✅ Activo | Ninguno (Red/Sensor opcionales) |
| **Ticker GNews en Vivo** | `gnews` | ✅ Activo (Profundidad dinámica 4-bit + caché SD) | ✅ Activo | `needsNetwork=true`, `needsTls=true` |
| **Marquee Arcade** | `marquee` | ✅ Activo | ✅ Activo | Ninguno |
| **Datos MQTT** | `mqttdata` | ✅ Activo (Hasta 4 páginas) | ✅ Activo (Hasta 6 páginas) | `needsNetwork=true` |
| **Overlay Fighter** *(Transversal)* | `fighter` *(overlay)* | ✅ Activo (Modo 32px) | ✅ Activo (Modo 64px) | `needsSd=true` |

---

## 3. Consideraciones de Alimentación
- **Matriz LED RGB**: Paneles HUB75 / HUB75E (P2, P2.5, P3, P4, P5).
- **Fuente de alimentación 5V dedicada**: Una matriz de 64x32 puede consumir hasta 4A a brillo blanco máximo. **Alimente siempre la matriz directamente desde la fuente de 5V, NUNCA a través del pin 5V del ESP32.**

---

## 4. Compatibilidad Universal de Motores: Auto Depth y Auto Buffer

ArcadeMatrix integra un canal de ejecución avanzado y consciente de la memoria que permite que los 22 motores (incluidos los más exigentes como `AnimatedGIF`, `Stock`, `Crypto`, `MUGEN` y los 4 motores `Media Showcase` de streaming de vídeo) funcionen sin problemas tanto en placas **ESP32 clásicas con 0 KB de PSRAM** como en potentes **ESP32-S3 con 16 MB de PSRAM**:

- **🎨 Auto Color Depth (`dynamic_color_depth`)**:
  - **Gráficos Ricos en 8 Bits por Defecto**: Relojes, animaciones de lucha MUGEN, visualizadores, mensajes y marquesinas se procesan con una profundidad de color máxima de 8 bits (hasta 256 niveles de brillo por canal RGB).
  - **Recuperación Dinámica de Sandbox de Memoria**: Cuando los motores de red (`stock`, `crypto`, `weather`, `gnews`) necesitan realizar peticiones HTTPS, el controlador HUB75 DMA pasa temporalmente a 4 bits bajo apagado de hardware (blanking OE). Esto libera al instante entre **16 y 24 KB de RAM DMA contigua**, garantizando margen holgado para las conexiones TLS y el procesamiento JSON sin fragmentar la memoria dinámica.
  - **Transiciones Instantáneas de 0 ms**: Tan pronto como los datos de mercado y gráficos están en caché (`needsTlsFetch() == false`), la reducción a 4 bits se omite. Stock y Crypto se activan de inmediato en **calidad total de 8 bits con 0 ms de retardo (cero cortes en pantalla)**.

- **⚡ Canalización de Búfer Automática (`render_pipeline: auto`)**:
  - **Aceleración PSRAM**: En placas ESP32-S3, asigna un canvas de 16 bits en PSRAM con búfer doble DMA (`canvas_double`) para una fluidez absoluta a 60 FPS sin desgarro de pantalla.
  - **Aislamiento DMA en SRAM1**: En chips ESP32 estándar, el canvas fuera de pantalla de 8 KB se pre-asigna en **SRAM1** (DRAM interna exclusiva de CPU) en el arranque temprano antes de iniciar Wi-Fi y el servidor Web. Esto salvaguarda **8.192 bytes de memoria contigua apta para DMA en la SRAM2**, evitando la inanición del heap.
  - **Búfer Simple sin Desgarro**: Utiliza ráfagas secuenciales con `Hub75BulkEncoder` para sincronizar las tramas, eliminando el tearing incluso en configuraciones con un solo búfer DMA.

---

## 5. Compatibilidad de Hardware Detallada y Precarga TLS

| Motor / Funcionalidad | Categoría | ESP32-S3 (Placa Waveshare) | ESP32 Clásico (DevKit / `esp32dev`) | Requisito de Hardware / Red |
| :--- | :--- | :---: | :---: | :--- |
| **Reloj y Watch Faces (`clock`)** | `info` | 🟢 60 FPS | 🟢 60 FPS | Fuentes bitmap dinámicas, temas retro/arcade |
| **Animaciones GIFs (`gifs`)** | `media` | 🟢 Fullspeed 60 FPS | 🟢 Fullspeed 60 FPS | Tarjeta Micro-SD (orientaciones Yoko / Tate) |
| **Combate M.U.G.E.N (`fighter` overlay)** | `arcade` | 🟢 60 FPS | 🟢 60 FPS | Tarjeta Micro-SD (streaming sprites RGB565) |
| **Panel Desk Deck (`dashboard`)** | `info` | 🟢 10 FPS | 🟢 10 FPS | Wi-Fi (Reloj multi-widget, clima y mercados) |
| **Criptomonedas en Tiempo Real (`crypto`)** | `finance` | 🟢 10 FPS (8 bits) | 🟢 10 FPS (8 bits en caché) | Wi-Fi, HTTPS/TLS (Binance, CoinGecko) |
| **Bolsa de Valores y Gráficos Sparklines (`stock`)** | `finance` | 🟢 10 FPS (8 bits) | 🟢 10 FPS (8 bits en caché) | Wi-Fi, HTTPS/TLS (Yahoo Finance) |
| **Noticias en Directo (`gnews`)** | `news` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi, HTTPS/TLS (API GNews) |
| **Agenda Conectada (`agenda`)** | `info` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi, HTTPS/TLS, Micro-SD (`.ics` / `webcal://` Google, iCloud, Outlook, Proton) |
| **Tiempo en Directo (`weather`)** | `info` | 🟢 10 FPS | 🟢 10 FPS | Wi-Fi (OpenWeatherMap, Open-Meteo) |
| **Fecha y Calendario (`date`)** | `info` | 🟢 30 FPS | 🟢 30 FPS | Hora del sistema local y fondo sprite opcional |
| **Texto Desplazable (`message`)** | `text` | 🟢 60 FPS | 🟢 60 FPS | Desplazador de texto sub-píxel a 60 FPS |
| **Telemetría del Sistema (`system_info`)** | `system` | 🟢 10 FPS | 🟢 10 FPS | Indicadores en tiempo real CPU, RAM, Temp y Uptime |
| **Marquesina Retro Arcade (`marquee`)** | `arcade` | 🟢 60 FPS | 🟢 60 FPS | MQTT / Batocera / Recalbox / RetroPie |
| **Retro Games Showcase (`retro_games`)** | `arcade` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi + Requiere **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en la red local |
| **Movie Showcase (`movie_showcase`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi + Requiere **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en la red local |
| **Series Showcase (`series_showcase`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi + Requiere **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en la red local |
| **Anime Showcase (`anime_showcase`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi + Requiere **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en la red local |
| **Spotify Now Playing (`spotify`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi, HTTPS/TLS, API Web de Spotify |
| **Pantalla Google Cast (`google_cast`)** | `media` | 🟢 30 FPS | 🟢 30 FPS | Wi-Fi, descubrimiento local mDNS |
| **WebRadio Autónoma (`music_player`)** | `media` | 🟢 30 FPS (DAC I2S) | ❌ Incompatible | Requiere DAC ES8311 y PSRAM |
| **Visualizador de Espectro Audio FFT (`audiovisualizer`)** | `audio` | 🟢 60 FPS (Micro I2S) | ❌ Incompatible | Requiere conjunto de doble micro ES7210 |
| **Medidor de Decibelios SPL (`decibelMeter`)** | `audio` | 🟢 30 FPS (Micro I2S) | ❌ Incompatible | Requiere conjunto de doble micro ES7210 |
| **Sensor de Clima Interior (`temp`)** | `sensor` | 🟢 30 FPS (I2C SHTC3) | ❌ Incompatible | Requiere sensor de temperatura/humedad SHTC3 |
| **Home Assistant y Datos MQTT (`mqttdata`)** | `info` | 🟢 30 FPS | 🟢 30 FPS | Broker MQTT / Blueprints de Home Assistant |

👉 *Para el desglose técnico exhaustivo (presupuestos de FPS, RAM interna y DMA), consulta la [Matriz de Compatibilidad de Motores](ENGINE_COMPATIBILITY_MATRIX.md).*

> [!NOTE]
> ### 💡 Compatibilidad Total TLS en ESP32 Clásico (`esp32dev`) y Prefetch Inteligente de Transición
> El ESP32 estándar (WROOM-32 sin PSRAM) ahora es **totalmente compatible** con los motores conectados HTTPS/TLS (`crypto`, `stock`, `gnews`, `weather`) gracias a un **espacio de memoria seguro con liberación de DMA**:
> 1. **¿Por qué una pausa de ~1 segundo en la primera rotación?** En el ESP32 clásico, el escaneo físico HUB75 DMA y el protocolo criptográfico mbedTLS no pueden coexistir a la vez debido a los límites de SRAM interna contigua (~45 KB requeridos por mbedTLS). Durante la transición hacia un motor TLS, el firmware libera temporalmente el framebuffer DMA, abriendo una **ventana de memoria limpia de 89 KB** para descargar por lotes todas las cotizaciones, gráficos e iconos en keep-alive HTTP/1.1 en ~700 ms antes de reconfigurar la pantalla.
> 2. **Rotaciones Siguientes Instantáneas:** ¡Este prefetch de transición ocurre **solo una vez** en la rotación inicial! Para todas las rotaciones siguientes mientras la caché esté vigente (configurable desde la UI, ej. de 10 a 15 minutos), el motor muestra instantáneamente los datos desde la RAM a **profundidad completa de 8 bits, sin retraso de transición ni tráfico de red**.
> 3. **Actualización Automática:** Cuando expira el tiempo de vida (TTL) de la caché, el motor realiza limpiamente una actualización en la siguiente rotación y reinicia el ciclo.

> [!NOTE]
> **Detección de Hardware Dinámica y Degradación Suave:** Todos los sensores de hardware (Giroscopio `QMI8658`, Micrófono `ES7210`, DAC `ES8311`, Sensor de temperatura `SHTC3`) se sondean dinámicamente en el bus I2C/I2S durante el arranque. Si un periférico o sensor no está presente, la funcionalidad se **desactiva automáticamente de forma segura sin bloqueos**, recurriendo al control manual a través de la Web UI.

- **Placa ESP32-S3 Waveshare RGB Matrix (`esp32s3_waveshare`)**: **100% Compatible con todas las características.** Altamente recomendada. Necesaria para paneles grandes **256x64 True Matrix**, streaming de WebRadio, rotación giroscópica y utiliza los sensores integrados (Decibelios, Temperatura, DAC) directamente de fábrica.
- **ESP32 Clásico (WROOM-32 / `esp32dev`)**: Procesador de doble núcleo Tensilica Xtensa LX6 @ 240MHz. Soporta animaciones principales, interfaz web, MUGEN y ahora todos los motores en la nube HTTPS/TLS (`crypto`, `stock`, `gnews`, `weather`) para paneles **128x32 / 64x32**. Los sensores físicos de audio/temperatura están ausentes en los DevKits estándar a menos que se conecten externamente.

---
