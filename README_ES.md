# ArcadeMatrix (ESP32 / ESP32-S3)

🇬🇧 [English](README.md) | 🇫🇷 [Français](README_FR.md) | 🇪🇸 Español

[![Portal Web y Flash en 1 Clic](https://img.shields.io/badge/Portal%20Web-Flash%201--Clic%20y%20Gu%C3%ADa-00E5FF?style=for-the-badge&logo=googlechrome&logoColor=black)](https://red77290.github.io/ArcadeMatrix/)
[![Comunidad Telegram](https://img.shields.io/badge/Telegram-Comunidad-2CA5E0?style=for-the-badge&logo=telegram&logoColor=white)](https://t.me/+DrSdAO8UMUViNmE0)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-Apoyar-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/red1l)

📺 **Demo en Vídeo:** https://youtu.be/2sA5wLVozRQ?si=T1gn6MYDwpq2-54c

Firmware de código abierto para **ESP32 y ESP32-S3** diseñado para controlar matrices LED RGB **HUB75** (`64×32` hasta `256×64` HD) a 60 FPS: relojes retro pixel-art, GIFs, luchadores MUGEN, clima, bolsa/cripto, Spotify, marquesinas Recalbox/Batocera y escaparate multimedia.

> [!IMPORTANT]
> ### 🚀 ¿Primera vez aquí? Empieza en el Portal Web de ArcadeMatrix
> Todo lo necesario para arrancar sin instalar ningún software está reunido en la página dedicada:
>
> 👉 **[🌐 Abrir el Portal Web (`red77290.github.io/ArcadeMatrix`)](https://red77290.github.io/ArcadeMatrix/)** — **Flash USB en 1 clic** (Chrome/Edge) · **Guía para Principiantes ilustrada** · **Changelog Visual** · **Estadísticas de Flota**
>
> 👉 **[📖 Leer la Guía Completa para Principiantes (`docs/BEGINNER_GUIDE_ES.md`)](docs/BEGINNER_GUIDE_ES.md)** — Elección de placa (Mortaca / BenFactory / Waveshare / DIY), esquemas en color, paneles `P2–P5` y cálculo de alimentación `5V`.

---

## Índice

- [Inicio rápido (3 pasos)](#inicio-rápido-3-pasos)
- [Descargas directas](#descargas-directas)
- [Motores integrados y relojes retro](#motores-integrados-y-relojes-retro)
- [Ecosistema opcional](#ecosistema-opcional)
- [Índice de documentación](#índice-de-documentación)
- [Agradecimientos, apoyo y licencia](#agradecimientos-apoyo-y-licencia)

---

## Inicio rápido (3 pasos)

1. **Preparar la tarjeta MicroSD (`FAT32`)**: descomprime [`ArcadeMatrix-sdcard.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-sdcard.zip) en la raíz de la tarjeta SD y edita **`config/network.json`** con tu **Wi-Fi `2.4 GHz`** (`ssid` y `password`) — o déjalo vacío para configurar el Wi-Fi en el primer arranque mediante el punto de acceso integrado **`ArcadeMatrix`** (contraseña **`12345678`** → `http://192.168.4.1`).
2. **Flashear en 1 clic**: conecta el ESP32 por USB y usa el **[Portal Web Installer](https://red77290.github.io/ArcadeMatrix/)**:

| Versión Firmware | Placa Compatible | Resolución Máx. | Botón Web Installer |
| :--- | :--- | :---: | :--- |
| **ESP32 Clásico (`esp32dev`)** | ESP32 DevKit V1 de 30 pines (Mortaca, BenFactory o DIY) | `128×32` | **`Standard ESP32`** |
| **ESP32-S3 Genérico (`esp32s3_n16r8`)** | ESP32-S3-DevKitC-1 de 44 pines DIY (8 MB PSRAM) | `256×64` HD | **`ESP32-S3 (N16R8 / N8R8)`** |
| **Waveshare ESP32-S3 (`esp32s3_waveshare`)** | Placa todo-en-uno Waveshare ESP32-S3-RGB-Matrix (`N32R16V`) | `256×64` HD | **`Waveshare ESP32-S3 (N32R16V)`** |

3. **Alimentar a `5V` y controlar**: inserta la MicroSD, alimenta el panel a **`5V`** (nunca `12V`) y abre **`http://arcadematrix.local`** (o la IP mostrada al arrancar — o `http://192.168.4.1` en el Wi-Fi `ArcadeMatrix` si no estaba preconfigurado) desde tu móvil o PC.

---

## Descargas directas

- **[⬇️ Última Release (firmwares precompilados)](https://github.com/red77290/ArcadeMatrix/releases/latest)** — archivos `esp32dev`, `esp32s3_n16r8` y `esp32s3_waveshare` para flasheo manual (`esptool.py`).
- **[⬇️ Kit Tarjeta SD (`ArcadeMatrix-sdcard.zip`)](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-sdcard.zip)** — estructura `config/` y carpetas GIF/MUGEN listas para copiar.
- **[⬇️ Herramientas Complementarias (`ArcadeMatrix-tools.zip`)](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)** — scripts Recalbox/Batocera/RetroPie/MiSTer FPGA, sync Pixelcade, extractor MUGEN, conversor de fuentes `BDF → AMF` y blueprints de Home Assistant (sin clonar el código fuente).

---

## Motores integrados y relojes retro

### Vista previa de los relojes retro-gaming

| Metal Slug *(S3)* | Castlevania | Super Mario Bros | Pac-Man |
| :---: | :---: | :---: | :---: |
| ![Metal Slug](docs/assets/clocks/poster_metal_slug.png) | ![Castlevania](docs/assets/clocks/poster_castlevania.png) | ![Super Mario Bros](docs/assets/clocks/poster_super_mario.png) | ![Pac-Man](docs/assets/clocks/poster_pacman.png) |

👉 **[Ver la galería completa de los 10 relojes retro y exclusivos ESP32-S3 (`docs/CLOCKS_GALLERY_ES.md`)](docs/CLOCKS_GALLERY_ES.md)**

### Catálogo de motores

| Motor / ID | Simulación de Hardware | Descripción y Características Clave |
| :--- | :---: | :--- |
| **Desk Master Dashboard**<br>`dashboard` | <img src="docs/assets/engines/engine_dashboard.png" width="240" alt="Motor Dashboard"> | Reloj de escritorio horizontal completo con esfera de reloj analógica en pixel-art, segundero fluido, relojes mundiales, clima interior SHTC3 y teletipo en vivo de criptomonedas Binance y acciones Yahoo Finance. |
| **Reloj Retro Gaming**<br>`clock` | <img src="docs/assets/engines/engine_clock.png" width="240" alt="Reloj Retro"><br><br>[👉 **Ver galería de 10+ relojes retro ➔**](docs/CLOCKS_GALLERY_ES.md) | Colección exclusiva de relojes animados de arcade y consolas retro (Metal Slug, Castlevania, Mario, Mega Man, Sonic, Pokédex, Pac-Man, Tetris, Reloj Mundial, Lluvia Matrix...) con sprites 100 % fieles al píxel original. |
| **WebRadio y Reproductor Musical**<br>`music_player` | <img src="docs/assets/engines/engine_music.png" width="240" alt="Motor Música"> | Streaming de audio autónomo con decodificación MP3 lineal en tiempo real (`minimp3`), salida DAC I2S Everest ES8311 de alta fidelidad, carátulas de álbumes y visualizador de audio dinámico de 64 bandas. |
| **Spotify Now Playing**<br>`spotify` | <img src="docs/assets/engines/engine_spotify.png" width="240" alt="Motor Spotify"> | Visualización en tiempo real de la pista en reproducción con carátula a todo color, desplazamiento artista/título, barras de ecualizador animadas y barra de progreso. |
| **Google Cast & Nest**<br>`google_cast` | <img src="docs/assets/engines/engine_googlecast.png" width="240" alt="Motor Google Cast"> | Descubrimiento automático mDNS de dispositivos Google Home / Nest Audio con carátulas de streaming, volumen y progreso de reproducción en vivo. |
| **Ticker y Gráfico Cripto**<br>`crypto` | <img src="docs/assets/engines/engine_crypto.png" width="240" alt="Motor Cripto"> | Precios en vivo de Binance / CoinGecko, indicador de variación en 24h y gráficos sparkline históricos en tiempo real con caché TTL inteligente. |
| **Ticker de Mercado de Valores**<br>`stock` | <img src="docs/assets/engines/engine_stock.png" width="240" alt="Motor Bolsa"> | Cotizaciones en tiempo real de Yahoo Finance, indicadores de 1D % y gráficos sparkline intradiarios para acciones y ETFs de NASDAQ/S&P. |
| **Pronóstico del Clima**<br>`weather` | <img src="docs/assets/engines/engine_weather.png" width="240" alt="Motor Clima"> | Condiciones exteriores en vivo, temperaturas máximas/mínimas, humedad, viento e iconos retro animados mediante OpenWeatherMap y Open-Meteo. |
| **Sensor de Clima Interior**<br>`temp` | <img src="docs/assets/engines/engine_temp.png" width="240" alt="Motor Temperatura"> | Temperatura interior (°C/°F) y humedad relativa en tiempo real mediante el sensor I2C integrado SHTC3 con indicadores dinámicos de confort. |
| **Sonómetro Decibelímetro SPL**<br>`decibelMeter` | <img src="docs/assets/engines/engine_decibel.png" width="240" alt="Motor Decibelios"> | Monitorización calibrada de ruido ambiental en dB SPL con smileys arcade reactivos, indicador superior de barra de salud estilo lucha VS y vúmetro segmentado. |
| **HUD de Telemetría del Sistema**<br>`system_info` | <img src="docs/assets/engines/engine_sysinfo.png" width="240" alt="Motor SysInfo"> | Monitor de doble columna en tiempo real de uso de CPU (%), RAM (%), temperatura del hardware SoC (°C/°F) y tiempo de actividad con barras de colores. |
| **Ticker de Noticias en Vivo**<br>`gnews` | <img src="docs/assets/engines/engine_gnews.png" width="240" alt="Motor GNews"> | Titulares de última hora en tiempo real con etiquetas temáticas (`[TECH]`, `[MUNDO]`, `[ECON]`), baliza luminosa parpadeante de emisión en directo y teletipo fluido a 60 FPS. |
| **Home Assistant y MQTT**<br>`mqttdata` | <img src="docs/assets/engines/engine_mqttdata.png" width="240" alt="Motor MQTT Data"> | Paneles de Home Assistant, valores de sensores, gráficos históricos de 24h y pronósticos locales emitidos por MQTT con blueprints listos para usar. |
| **Visualizador de Audio**<br>`audiovisualizer` | <img src="docs/assets/engines/engine_visualizer.png" width="240" alt="Motor Visualizador"> | Barras de espectro de 32 bandas en gradiente arcoíris con retención de picos (peak hold), formas de onda de osciloscopio y modos radiales reactivos. |
| **Reproductor de GIFs Animados**<br>`gifs` | <img src="docs/assets/engines/engine_gif.png" width="240" alt="Motor GIF"> | Reproducción fluida a 60 FPS de animaciones retro y listas de reproducción de tarjeta SD con aceleración canvas DMA de copia cero. |
| **Pancarta de Texto Desplazable**<br>`message` | <img src="docs/assets/engines/engine_message.png" width="240" alt="Motor Mensaje"> | Letreros de matriz de puntos personalizables con tipografía ámbar brillante, múltiples direcciones de desplazamiento y activadores de API REST. |
| **Marquesina de Recreativa Arcade**<br>`marquee` | <img src="docs/assets/engines/engine_marquee.png" width="240" alt="Motor Marquesina"> | Muestra marquesinas oficiales de juegos arcade iluminadas mediante integración Pixelcade para sistemas Batocera, Recalbox, RetroPie y MiSTer FPGA. |
| **Retro Games Showcase**<br>`retro_games` | <img src="docs/assets/engines/engine_retrogames.png" width="240" alt="Motor Retro Games Showcase"> | Transmite portadas de consolas y recreativas retro, insignias de metadatos, sinopsis traducidas y vídeos de gameplay RGB565 a 30 FPS.<br>✨ **Mediante la app complementaria [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en tu red local (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, ejecutar y listo). |
| **Movie Showcase**<br>`movie_showcase` | <img src="docs/assets/engines/engine_movieshowcase.png" width="240" alt="Motor Movie Showcase"> | Vitrina de cine que transmite pósters de películas TMDB/TVDB, calificaciones, sinopsis traducidas y tráilers de vídeo RGB565 a 30 FPS.<br>✨ **Mediante la app complementaria [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en tu red local (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, ejecutar y listo). |
| **Series Showcase**<br>`series_showcase` | <img src="docs/assets/engines/engine_seriesshowcase.png" width="240" alt="Motor Series Showcase"> | Vitrina de series de TV que muestra pósters, año de estreno, calificaciones, sinopsis traducidas y tráilers de vídeo RGB565 a 30 FPS.<br>✨ **Mediante la app complementaria [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en tu red local (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, ejecutar y listo). |
| **Anime Showcase**<br>`anime_showcase` | <img src="docs/assets/engines/engine_animeshowcase.png" width="240" alt="Motor Anime Showcase"> | Vitrina de anime y manga impulsada por AniList/Jikan/Kitsu con portadas, sinopsis traducidas y avances de vídeo RGB565 a 30 FPS.<br>✨ **Mediante la app complementaria [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en tu red local (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, ejecutar y listo). |
| **Calendario y Fecha**<br>`date` | <img src="docs/assets/engines/engine_date.png" width="240" alt="Motor Fecha"> | Fecha en tamaño grande con diseño arcade, sombras proyectadas 3D estilo Capcom/Nintendo, soporte multilingüe (ES, EN, FR) y sincronización NTP/RTC DS3231. |
| **Agenda Conectada (iCal / .ics)**<br>`agenda` | <img src="docs/assets/engines/engine_agenda.png" width="240" alt="Motor Agenda"> | Sincronización de hasta 2 calendarios RFC 5545 `.ics` / `webcal://` (Google, Apple iCloud, Outlook, Nextcloud, Proton) con caché binaria persistente en SD (`agenda_<id>.bin`), iconos pixel-art contextuales, alertas inminentes y modo chill `FREE PLAY` con Metool dormido. |
| **High Scores y RetroAchievements**<br>`sync_celebration` | <img src="docs/assets/engines/engine_sync_celebration.png" width="240" alt="Motor Sync Celebration"> | Podios de récords arcade `Hall of Fame`, barras de XP `RetroAchievements` estilo RPG y celebraciones preventivas a 60 FPS (`Prioridad 55`) con fuegos artificiales `Q8.8` y cameo de héroe al desbloquear un logro o batir un récord Top 3 en Recalbox, Batocera, RetroPie o MiSTer FPGA. |
| **Rótulo Arcade Vintage (`VSG1`)**<br>`sign` | **Vectorial 60 FPS y Neón/Fibra 3D** | Motor vectorial en tiempo real `VSG1` bimodo (rotación multi-instancia + estudio dedicado `🪧 Rótulos` en preempción DMD de prioridad máxima `Prioridad 95`) que recrea rótulos icónicos de salones arcade y editores (Sega, Nintendo, Mikado, Taito, Cave, Capcom, SNK, PlayStation, Xbox...) con extrusión 3D monolítica (`spin360`, `gimbal`, `cube4`), ruedas dicróicas de fibra óptica, gas neón con cebador de balasto y sincronización del catálogo de GitHub en 1 clic.<br>✨ **Diseña y exporta tus propios rótulos `.vsg` en [ArcadeMatrix Sign Studio](https://red77290.github.io/arcadematrix_sign_studio/)**. |

> [!NOTE]
> **Aviso sobre el renderizado de hardware:** Las capturas de pantalla, vistas previas de motores y posters de relojes presentados en esta documentación son simulaciones de software de alta fidelidad diseñadas para ilustrar el diseño, las animaciones y la telemetría. El aspecto visual real en un panel físico de matriz LED HUB75 puede variar según el paso de píxel (pitch), el filtro difusor acrílico, el brillo de los LEDs y la iluminación ambiental.


---

## Ecosistema opcional

- **🪧 [ArcadeMatrix Sign Studio](https://github.com/red77290/arcadematrix_sign_studio)**: estudio web de creación de rótulos vectoriales SVG → `VSG1` y simulador de física lumínica a 60 FPS ([abrir estudio en vivo](https://red77290.github.io/arcadematrix_sign_studio/)) con sincronización directa en 1 clic en ESP32, ESP32-S3 y Raspberry Pi.
- **🎬 [DMD Media Showcase](https://github.com/red77290/dmd_media_showcase)**: aplicación complementaria sin configuración (`.exe`, `.dmg`, Linux, Docker) para transmitir en directo (o exportar packs offline a la SD) juegos retro, películas, series y anime sin repeticiones.
- **🕹️ Recalbox, Batocera (`v33+`), RetroPie y MiSTer FPGA**: marquesinas Pixelcade instantáneas (`0 ms`), Showcase en juego (online u offline en SD) y celebraciones de Récords / RetroAchievements — **[Guía completa (`docs/FRONTEND_SYNC_ES.md`)](docs/FRONTEND_SYNC_ES.md)**.
- **🏠 Home Assistant**: visualización de sensores, gráficas 24h y clima por MQTT con blueprints listos para usar — **[Guía Home Assistant (`docs/HOME_ASSISTANT_ES.md`)](docs/HOME_ASSISTANT_ES.md)**.

---

## Índice de documentación

| Qué estás buscando | Documentación |
| :--- | :--- |
| **Elegir placa, paneles `P2–P5`, fuente `5V` y primer arranque** | [Guía Completa para Principiantes (`docs/BEGINNER_GUIDE_ES.md`)](docs/BEGINNER_GUIDE_ES.md) |
| **Flashear en 1 clic, ver el changelog o las estadísticas de flota** | [Portal Web ArcadeMatrix](https://red77290.github.io/ArcadeMatrix/) · [Guía sin conexión (`webinstaller/README_ES.md`)](webinstaller/README_ES.md) |
| **Ver los 10 relojes retro y exclusivos de ESP32-S3** | [Galería de Relojes (`docs/CLOCKS_GALLERY_ES.md`)](docs/CLOCKS_GALLERY_ES.md) |
| **Añadir GIFs, luchadores MUGEN, escenarios o fuentes `.amf`** | [Tarjeta SD, Medios y Personalización (`docs/MEDIA_AND_CUSTOMIZATION_ES.md`)](docs/MEDIA_AND_CUSTOMIZATION_ES.md) |
| **Conectar Recalbox / Batocera / RetroPie / MiSTer FPGA y DMD Media Showcase** | [Showcase y Sincronización de Consolas (`docs/FRONTEND_SYNC_ES.md`)](docs/FRONTEND_SYNC_ES.md) |
| **Integrar Home Assistant (MQTT y blueprints)** | [Guía Home Assistant (`docs/HOME_ASSISTANT_ES.md`)](docs/HOME_ASSISTANT_ES.md) · [Contrato MQTT (`docs/MQTT_DATA_CONTRACT_ES.md`)](docs/MQTT_DATA_CONTRACT_ES.md) |
| **Referencia completa de `config/` (JSON)** | [Guía de Configuración (`docs/CONFIGURATION_ES.md`)](docs/CONFIGURATION_ES.md) |
| **Compatibilidad ESP32 vs ESP32-S3, pinouts, Auto Depth y TLS** | [Hardware y Compatibilidad (`docs/HARDWARE_ES.md`)](docs/HARDWARE_ES.md) · [Cableado (`docs/WIRING_ES.md`)](docs/WIRING_ES.md) · [Matriz autogenerada (`docs/ENGINE_COMPATIBILITY_MATRIX.md`)](docs/ENGINE_COMPATIBILITY_MATRIX.md) |
| **Compilar el firmware con PlatformIO y revisar logs serie** | [Primeros Pasos Desarrollador (`docs/GETTING_STARTED_ES.md`)](docs/GETTING_STARTED_ES.md) · [QuickStart (`docs/QUICKSTART_ES.md`)](docs/QUICKSTART_ES.md) |
| **Arquitectura interna, modelo de memoria, API REST y contribuir** | [Arquitectura (`docs/ARCHITECTURE_ES.md`)](docs/ARCHITECTURE_ES.md) · [Memoria (`docs/MEMORY_MODEL_ES.md`)](docs/MEMORY_MODEL_ES.md) · [Optimizaciones (`docs/MEMORY_OPTIMIZATIONS_ES.md`)](docs/MEMORY_OPTIMIZATIONS_ES.md) · [Guía Dev (`docs/DEVELOPER_ES.md`)](docs/DEVELOPER_ES.md) · [OpenAPI (`docs/openapi.yaml`)](docs/openapi.yaml) · [Contribuir (`CONTRIBUTING_ES.md`)](CONTRIBUTING_ES.md) |

---

## Agradecimientos, apoyo y licencia

### Agradecimientos

Un enorme agradecimiento a la comunidad de código abierto y a los creadores de las increíbles bibliotecas que impulsan este proyecto:
- **[ESP32-HUB75-MatrixPanel-DMA](https://github.com/mrfaptastic/ESP32-HUB75-MatrixPanel-DMA)** por mrfaptastic
- **[AnimatedGIF](https://github.com/bitbank2/AnimatedGIF)** & **[PNGdec](https://github.com/bitbank2/PNGdec)** por bitbank2
- **[ESPAsyncWebServer](https://github.com/mathieucarbou/ESPAsyncWebServer)** por mathieucarbou
- **[ArduinoJson](https://github.com/bblanchon/ArduinoJson)** por bblanchon
- **[PicoMQTT](https://github.com/mlesniew/PicoMQTT)** por mlesniew
- **[Adafruit GFX](https://github.com/adafruit/Adafruit-GFX-Library)** por Adafruit
- **[SdFat](https://github.com/greiman/SdFat)** por greiman
- **[Clockwise](https://github.com/jnthas/clockwise)** por Jonathas Amaral Barbosa (@jnthas) por los diseños de relojes pixel art y assets retro de Clockwise (Mario, Pokédex, World Map, Words).
- **[@TooncesToo](https://github.com/TooncesToo)** por desarrollar el motor de Home Assistant y Datos MQTT con blueprints listos para usar, la API de biblioteca GIF de red, subida de archivos múltiples, gestor de archivos Web UI con soporte de doble orientación tanto en ESP32 como en Raspberry Pi, optimizaciones de esferas de reloj y sus destacadas contribuciones al proyecto.

¡Un agradecimiento especial al **RPiTeam** por el increíble pack de 600 GIFs!

### Apoya el proyecto

[![Ko-fi](https://img.shields.io/badge/Ko--fi-Invítame%20a%20un%20café-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/red1l)

Si te gusta este proyecto y deseas brindar tu apoyo, puedes [invitarme a un café en Ko-fi](https://ko-fi.com/red1l). Es totalmente voluntario, sin compromiso ni nada a cambio — ¡un gesto amable que motiva a seguir desarrollando y ayuda a probar en nuevo hardware!

### Licencia
Este proyecto está licenciado bajo la **[PolyForm Noncommercial License 1.0.0](LICENSE)**.

**En resumen:** eres libre de usar, modificar y compartir este proyecto para cualquier propósito no comercial (uso personal, proyectos hobbyistas, investigación, educación, organizaciones públicas/sin fines de lucro) - consulta el archivo [LICENSE](LICENSE) completo para los términos exactos. **Cualquier uso comercial (venta de unidades ensambladas, kits, o productos/servicios derivados) requiere una licencia separada - contacta a [Red1L](https://github.com/red77290) para discutir los términos comerciales.**
