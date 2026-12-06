# ArcadeMatrix

🇬🇧 [English](README.md) | 🇫🇷 [Français](README_FR.md) | 🇪🇸 Español

[![Comunidad Telegram](https://img.shields.io/badge/Telegram-Unirse%20a%20la%20Comunidad-2CA5E0?style=for-the-badge&logo=telegram&logoColor=white)](https://t.me/+DrSdAO8UMUViNmE0)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-Apoyar%20el%20Proyecto-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/red1l)

💬 **Comunidad Telegram:** [https://t.me/+DrSdAO8UMUViNmE0](https://t.me/+DrSdAO8UMUViNmE0)  
📺 **Demostración en Video / Presentación:** https://youtu.be/2sA5wLVozRQ?si=T1gn6MYDwpq2-54c

¡Bienvenido al firmware de código abierto para ESP32 diseñado para controlar matrices LED HUB75! Este proyecto te permite mostrar relojes Arcade, GIFs animados, el tiempo en directo y **sprites de juegos de lucha MUGEN** simulados directamente en una matriz LED real.

---

> [!TIP]
> ## 🆕 ¿PRINCIPIANTE? ¿Por dónde empezar? (Hardware, Conexiones, Paneles y Alimentación `5V`)
> **¿No sabes qué placa comprar, qué paneles elegir, cuántos Amperios a `5V` necesitas ni cómo configurar el Wi-Fi?**
>
> ### 👉 **[📖 ABRIR LA GUÍA PARA PRINCIPIANTES Y ESQUEMAS A COLOR (`BEGINNER_GUIDE_ES.md`)](docs/BEGINNER_GUIDE_ES.md)**
>
> - 🔌 **3 montajes**: sándwich sin soldar ni faja **[Mortaca](https://www.mortaca.com/)** / **[BenFactory](https://benfactory.fr/categorie-produit/carte-arcade/)** (`128×32` máx), todo-en-uno **[Waveshare ESP32-S3](https://www.waveshare.com/esp32-s3-rgb-matrix.htm)** *(encaja detrás del panel + `256×64` HD y extras)*, o **esquemas DIY para soldar a color** (`ESP32-S3 N16R8` o `ESP32 Clásico`).
> - 🧩 **Paneles y Amperaje `5V`**: equivalencias (`128×64 P2` = tamaño `P4`, `P2.5` = tamaño `P5`), **USB-C `5V / 3A`** hasta `128×32`, y **amperaje exacto (`5A` a `30A`)** según tus paneles por encima.
> - 📝 **Primer arranque**: edición obligatoria del Wi-Fi (`ssid` / `password`) en `config/network.json` de la MicroSD, flasheo Web en 1 clic y control en `http://arcadematrix.local`.

---

> [!IMPORTANT]
> ### ⚡ Instalación Rápida por Navegador Web (Web Installer)
> ¡Flashea tu placa ESP32 directamente desde tu navegador (Chrome / Edge / Opera) en un solo clic sin necesidad de instalar ningún software!
> 
> 👉 **[🚀 Iniciar ArcadeMatrix Web Installer](https://red77290.github.io/ArcadeMatrix/)**
> 
> | Versión de Firmware | Placa de Hardware Compatible | Resolución Máx | Botón Web Installer |
> | :--- | :--- | :---: | :--- |
> | **ESP32 Clásico (`esp32dev`)** | ESP32 DevKit V1 / WROOM-32 de 30 pines (Mortaca, BenFactory o DIY — sin PSRAM) | **`128×32` máx** | **`Standard ESP32`** |
> | **ESP32-S3 Genérico (`esp32s3_n16r8`)** | ESP32-S3-DevKitC-1 DIY de 44 pines (8/16 MB Quad Flash + 8 MB PSRAM Octal) | **Hasta `256×64` HD** | **`ESP32-S3 (N16R8 / N8R8)`** |
> | **Waveshare ESP32-S3 (`esp32s3_waveshare`)** | Placa todo-en-uno Waveshare ESP32-S3-RGB-Matrix (32 MB Flash + 16 MB PSRAM `N32R16V`) | **Hasta `256×64` HD** | **`Waveshare ESP32-S3 (N32R16V)`** |

---

## 💾 Releases y Kit de Tarjeta SD

**[⬇️ Descargar la última Release precompilada y Kit de Tarjeta SD](https://github.com/red77290/ArcadeMatrix/releases/latest)**
- **Archivos de Firmware**: Elige `ArcadeMatrix-esp32dev.zip`, `ArcadeMatrix-esp32s3_n16r8.zip` o `ArcadeMatrix-esp32s3_waveshare.zip` según tu placa (contiene `firmware-*.bin`, `bootloader-*.bin`, `partitions-*.bin` y `boot_app0.bin` para flasheo manual con `esptool.py`; consulta [Primeros pasos](docs/GETTING_STARTED_ES.md#flashing-a-pre-built-release)).
- **Kit de Tarjeta SD (`ArcadeMatrix-sdcard.zip`)**: [⬇️ Descarga directa](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-sdcard.zip) — Contiene la estructura de carpetas lista para copiar a la raíz de la tarjeta SD (carpeta `config/` con `network.json`, `hardware.json`, `system.json`, `playlist.json`, `instances/`, carpetas GIFs/MUGEN y scripts de indexación).
- **Herramientas para PC y Consolas (`ArcadeMatrix-tools.zip`)**: [⬇️ Descarga directa](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip) — Paquete independiente (sin necesidad de descargar todo el código fuente) con los instaladores para Recalbox / Batocera / RetroPie (`recalbox_daemon/`), sincronización Pixelcade (`pixelcade_sync/`), extractor MUGEN (`mugen_extractor/`), conversores de fuentes BDF→AMF (`font_conversion/`, `bdf_to_amfont/`), indexador GIF (`gif_indexation/`) y blueprints de Home Assistant (`home_assistant/`).


## 🕹️ Motores Integrados y Simulaciones de Hardware

Cada motor en ArcadeMatrix está diseñado con **cero asignaciones dinámicas y cero contención de mutex** en la ruta crítica Core 1, garantizando una frecuencia de refresco estable de 60 FPS. A continuación se muestran simulaciones precisas de cada motor ejecutándose en pantallas físicas HUB75:

| Motor / ID | Simulación de Hardware | Descripción y Características Clave |
| :--- | :---: | :--- |
| **Desk Master Dashboard**<br>`dashboard` | <img src="docs/assets/engines/engine_dashboard.png" width="240" alt="Motor Dashboard"> | Reloj de escritorio horizontal completo con esfera de reloj analógica en pixel-art, segundero fluido, relojes mundiales, clima interior SHTC3 y teletipo en vivo de criptomonedas Binance y acciones Yahoo Finance. |
| **Reloj Retro Gaming**<br>`clock` | <img src="docs/assets/engines/engine_clock.png" width="240" alt="Reloj Retro"><br><br>[👉 **Ver galería de 10+ relojes retro ➔**](#-relojes-retro-legendarios-posters--simulaciones-hub75) | Colección exclusiva de relojes animados de arcade y consolas retro (Metal Slug, Castlevania, Mario, Mega Man, Sonic, Pokédex, Pac-Man, Tetris, Reloj Mundial, Lluvia Matrix...) con sprites 100 % fieles al píxel original. |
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
| **Marquesina de Recreativa Arcade**<br>`marquee` | <img src="docs/assets/engines/engine_marquee.png" width="240" alt="Motor Marquesina"> | Muestra marquesinas oficiales de juegos arcade iluminadas mediante integración Pixelcade para sistemas Batocera, Recalbox y RetroPie. |
| **Retro Games Showcase**<br>`retro_games` | <img src="docs/assets/engines/engine_retrogames.png" width="240" alt="Motor Retro Games Showcase"> | Transmite portadas de consolas y recreativas retro, insignias de metadatos, sinopsis traducidas y vídeos de gameplay RGB565 a 30 FPS.<br>✨ **Mediante la app complementaria [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en tu red local (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, ejecutar y listo). |
| **Movie Showcase**<br>`movie_showcase` | <img src="docs/assets/engines/engine_movieshowcase.png" width="240" alt="Motor Movie Showcase"> | Vitrina de cine que transmite pósters de películas TMDB/TVDB, calificaciones, sinopsis traducidas y tráilers de vídeo RGB565 a 30 FPS.<br>✨ **Mediante la app complementaria [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en tu red local (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, ejecutar y listo). |
| **Series Showcase**<br>`series_showcase` | <img src="docs/assets/engines/engine_seriesshowcase.png" width="240" alt="Motor Series Showcase"> | Vitrina de series de TV que muestra pósters, año de estreno, calificaciones, sinopsis traducidas y tráilers de vídeo RGB565 a 30 FPS.<br>✨ **Mediante la app complementaria [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en tu red local (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, ejecutar y listo). |
| **Anime Showcase**<br>`anime_showcase` | <img src="docs/assets/engines/engine_animeshowcase.png" width="240" alt="Motor Anime Showcase"> | Vitrina de anime y manga impulsada por AniList/Jikan/Kitsu con portadas, sinopsis traducidas y avances de vídeo RGB565 a 30 FPS.<br>✨ **Mediante la app complementaria [dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en tu red local (`.exe` Windows / `.dmg` macOS / Linux / Docker — **0 config**, ejecutar y listo). |
| **Calendario y Fecha**<br>`date` | <img src="docs/assets/engines/engine_date.png" width="240" alt="Motor Fecha"> | Fecha en tamaño grande con diseño arcade, sombras proyectadas 3D estilo Capcom/Nintendo, soporte multilingüe (ES, EN, FR) y sincronización NTP/RTC DS3231. |
| **Agenda Conectada (iCal / .ics)**<br>`agenda` | <img src="docs/assets/engines/engine_agenda.png" width="240" alt="Motor Agenda"> | Sincronización de hasta 2 calendarios RFC 5545 `.ics` / `webcal://` (Google, Apple iCloud, Outlook, Nextcloud, Proton) con caché binaria persistente en SD (`agenda_<id>.bin`), iconos pixel-art contextuales, alertas inminentes y modo chill `FREE PLAY` con Metool dormido. |
| **High Scores y RetroAchievements**<br>`sync_celebration` | <img src="docs/assets/engines/engine_sync_celebration.png" width="240" alt="Motor Sync Celebration"> | Podios de récords arcade `Hall of Fame`, barras de XP `RetroAchievements` estilo RPG y celebraciones preventivas a 60 FPS (`Prioridad 55`) con fuegos artificiales `Q8.8` y cameo de héroe al desbloquear un logro o batir un récord Top 3 en Recalbox, Batocera o RetroPie. |

> [!NOTE]
> **Aviso sobre el renderizado de hardware:** Las capturas de pantalla, vistas previas de motores y posters de relojes presentados en esta documentación son simulaciones de software de alta fidelidad diseñadas para ilustrar el diseño, las animaciones y la telemetría. El aspecto visual real en un panel físico de matriz LED HUB75 puede variar según el paso de píxel (pitch), el filtro difusor acrílico, el brillo de los LEDs y la iluminación ambiental.

---

## 🎮 Relojes Retro Legendarios (Posters & Simulaciones HUB75)

> [!NOTE]
> Las vistas previas a continuación son simulaciones de software de alta fidelidad. El renderizado visual real en una matriz LED HUB75 física puede presentar ligeras diferencias (difusión óptica, colorimetría y brillo percibido).

> [!IMPORTANT]
> **Disponibilidad según el perfil de hardware (ESP32-S3 vs ESP32 Estándar):**
> Debido a la huella de memoria Flash ROM de los recursos gráficos de alta resolución en placas de 4 MB de Flash, **Metal Slug** (Tema 41), **Pokédex** (Tema 32), **World Clock** (Tema 33) y **Words Clock** (Tema 37) son exclusivos de las **placas ESP32-S3 (16 MB de Flash)**. En placas ESP32 DevKit clásicas, la selección de estos temas recurre automáticamente y sin interrupción al reloj Arcade estándar.

ArcadeMatrix incluye una colección exclusiva de relojes retro de arcade y consolas sincronizados por hardware, renderizados con sprites originales 100 % fieles al píxel a 60 FPS estables, con cero asignaciones dinámicas en el bucle caliente Core 1:

### 1. Metal Slug: Super Vehicle-001 (SNK Neo Geo) — Tema 41 *(Exclusivo ESP32-S3)*
*Pixel art auténtico de SNK Neo Geo con escenario de bazar en el desierto árabe, animaciones de combate de Marco Rossi, tanque rebelde Di-Cokka, helicóptero patrulla y tiroteos con ametralladora pesada.*
![Reloj Metal Slug](docs/assets/clocks/poster_metal_slug.png)

### 2. Castlevania (Konami NES) — Tema 31
*Campanario gótico con Simon Belmont subiendo la gran escalera de piedra hacia los aposentos de Drácula, antorcha parpadeante en pedestal, murciélago vampiro cruzando la luna de sangre y dígitos góticos en marfil de alta legibilidad.*
![Reloj Castlevania](docs/assets/clocks/poster_castlevania.png)

### 3. Super Mario Bros (NES) — Tema 30
*Overworld del Reino Champiñón con bloques de ladrillo SMB1 auténticos; Mario corre por la pantalla y salta bajo el bloque para activar un rebote elástico y cambiar el dígito (con patada a caparazón Koopa verde y aparición de moneda de oro en modo compacto 128x32).*
![Reloj Super Mario Bros](docs/assets/clocks/poster_super_mario.png)

### 4. Mega Man (Capcom NES) — Tema 35
*Fortaleza Wily de Capcom con plataformas técnicas separadas, barra de energía vital, Metool dormido y Mega Man disparando con su Buster al pod de minutos.*
![Reloj Mega Man](docs/assets/clocks/poster_megaman.png)

### 5. Sonic The Hedgehog (Sega Genesis) — Tema 39
*Plataformas ajedrezadas de Green Hill Zone, anillos dorados giratorios, muelle rojo, badnik Motobug y animaciones de espera y salto spin-dash de Sonic.*
![Reloj Sonic The Hedgehog](docs/assets/clocks/poster_sonic.png)

### 6. Pokémon Pokédex (Nintendo Game Boy) — Tema 32 *(Exclusivo ESP32-S3)*
*Interfaz Pokédex (Pocket Index) auténtica de doble pantalla con visor de inspección, sprite animado de Pikachu, reloj digital en fuente PKMN, barra de telemetría de segundos y sensor LED de estado parpadeante.*
![Reloj Pokédex](docs/assets/clocks/poster_pokedex.png)

### 7. Pac-Man Arcade (Namco 1980) — Tema 26
*Laberinto arcade Namco original con pasillos de neón azul, puntos, Pac-Man animado y los 4 fantasmas perseguidores (Blinky, Pinky, Inky, Clyde).*
![Reloj Pac-Man](docs/assets/clocks/poster_pacman.png)

### 8. Russian Tetris (Alexey Pajitnov / Game Boy) — Tema 23
*Legendario rompecabezas de bloques con minos 3D biselados dinámicos (I, J, L, O, S, T, Z) cayendo en cascada para construir las horas y minutos en tiempo real.*
![Reloj Tetris](docs/assets/clocks/poster_tetris.png)

### 9. World Clock & Terminador Solar — Tema 33 *(Exclusivo ESP32-S3)*
*Mapa mundial continental de alta resolución con terminador solar día/noche dinámico que calcula la declinación solar en tiempo real, marcador de meridiano local y hora dual UTC/local.*
![Reloj World Map](docs/assets/clocks/poster_worldmap.png)

### 10. True Matrix Rain (Hermanas Wachowski 1999) — Tema 21
*Lluvia digital icónica con cascadas de glifos verde fósforo, velocidades de caída aleatorias, cabezas blancas luminosas, estelas de persistencia y dígitos de neón brillantes.*
![Reloj Matrix Rain](docs/assets/clocks/poster_matrix_rain.png)

---

## 🚀 Compatibilidad Universal de Motores: Auto Depth & Auto Buffer

ArcadeMatrix integra un canal de ejecución avanzado y consciente de la memoria que permite que los 22 motores (incluidos los más exigentes como `AnimatedGIF`, `Stock`, `Crypto`, `MUGEN` y los 4 motores `Media Showcase` de streaming de vídeo) funcionen sin problemas tanto en placas **ESP32 clásicas con 0 KB de PSRAM** como en potentes **ESP32-S3 con 16 MB de PSRAM**:

- **🎨 Auto Color Depth (`dynamic_color_depth`)**:
  - **Gráficos Ricos en 8 Bits por Defecto**: Relojes, animaciones de lucha MUGEN, visualizadores, mensajes y marquesinas se procesan con una profundidad de color máxima de 8 bits (hasta 256 niveles de brillo por canal RGB).
  - **Recuperación Dinámica de Sandbox de Memoria**: Cuando los motores de red (`stock`, `crypto`, `weather`, `gnews`) necesitan realizar peticiones HTTPS, el controlador HUB75 DMA pasa temporalmente a 4 bits bajo apagado de hardware (blanking OE). Esto libera al instante entre **16 y 24 KB de RAM DMA contigua**, garantizando margen holgado para las conexiones TLS y el procesamiento JSON sin fragmentar la memoria dinámica.
  - **Transiciones Instantáneas de 0 ms**: Tan pronto como los datos de mercado y gráficos están en caché (`needsTlsFetch() == false`), la reducción a 4 bits se omite. Stock y Crypto se activan de inmediato en **calidad total de 8 bits con 0 ms de retardo (cero cortes en pantalla)**.

- **⚡ Canalización de Búfer Automática (`render_pipeline: auto`)**:
  - **Aceleración PSRAM**: En placas ESP32-S3, asigna un canvas de 16 bits en PSRAM con búfer doble DMA (`canvas_double`) para una fluidez absoluta a 60 FPS sin desgarro de pantalla.
  - **Aislamiento DMA en SRAM1**: En chips ESP32 estándar, el canvas fuera de pantalla de 8 KB se pre-asigna en **SRAM1** (DRAM interna exclusiva de CPU) en el arranque temprano antes de iniciar Wi-Fi y el servidor Web. Esto salvaguarda **8.192 bytes de memoria contigua apta para DMA en la SRAM2**, evitando la inanición del heap.
  - **Búfer Simple sin Desgarro**: Utiliza ráfagas secuenciales con `Hub75BulkEncoder` para sincronizar las tramas, eliminando el tearing incluso en configuraciones con un solo búfer DMA.

## Estructura de la tarjeta SD
Formatea tu tarjeta SD en **FAT32** o **exFAT**. Tu tarjeta SD debería verse así:
```
SD:/
  ├─ config/
  │   ├─ network.json     <- Wi-Fi (ssid/password), MQTT y Showcase
  │   ├─ hardware.json    <- Tamaño de paneles (width/height/chainLength), color y controlador
  │   ├─ system.json      <- Zona horaria, idioma, modo noche y auth API
  │   ├─ playlist.json    <- Orden y duraciones de rotación en reposo
  │   └─ instances/       <- Ajustes de cada motor (*.json)
  ├─ gifs/
  │   └─ mario.gif
  ├─ fighters_32/
  │   ├─ backgrounds/
  │   │   └─ stage1.raw
  │   └─ ryu/
  │       ├─ idle.fgt
  │       └─ attack.fgt
  └─ fighters_64/
      └─ (misma estructura para paneles de 64px de alto)
```
*Nota: la carpeta `www/` ya no es necesaria en la tarjeta SD, ya que la interfaz web ahora está integrada directamente en el firmware del ESP32. Si migras desde la v3 con un antiguo `config.json` en la raíz, se migra automáticamente a `config/` al arrancar.*

## Configuración (`config/`)
La carpeta `config/` situada en la raíz de tu tarjeta SD divide los parámetros por dominio: `config/network.json` (credenciales Wi-Fi, MQTT, Showcase), `config/hardware.json` (tamaño de la matriz, profundidad de color, controlador), `config/system.json` (zona horaria, idioma, modo noche), `config/playlist.json` (orden de rotación en reposo) y `config/instances/*.json` (configuraciones de cada motor).
Abre los archivos incluidos en la carpeta `release/sdCard/config/` (o consulta `docs/CONFIGURATION_ES.md`) para ver todos los valores posibles.

## Extracción de sprites MUGEN (script `mugen_extractor.py`)
Para mostrar luchadores en el módulo `SPRITES`, el ESP32 espera archivos brutos `.fgt`. Como el ESP32 no es lo bastante potente para decodificar de forma nativa formatos complejos de personajes MUGEN, ofrecemos tanto **paquetes SD listos para usar** como un script Python personalizado para convertir tus propios personajes con cajas englobantes perfectas y valores de suelo virtual.

> 💡 **Paquetes Listos para Usar (Sin Python):** Descarga **[⬇️ `fighters_32_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_32_esp32.zip)** (`64×32`, `128×32` y TATE vertical) o **[⬇️ `fighters_64_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_64_esp32.zip)** (`128×64` y `256×64` HD en ESP32-S3 PSRAM) y descomprímelos directamente en la raíz de tu tarjeta SD (`SD:/fighters_32/` o `SD:/fighters_64/`).

### Cómo usar el extractor:
1. Asegúrate de tener Python 3 instalado con la biblioteca `Pillow` (`pip install Pillow`), o simplemente ejecuta `mugen_extractor/start_extractor.sh`/`.bat`, que lo instala automáticamente por ti.
2. Descarga y descomprime **[`ArcadeMatrix-tools.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)**, y abre la carpeta `mugen_extractor/` (o `tools/mugen_extractor/` en el código fuente).
3. Ejecuta el script apuntando `--src` a tu carpeta `chars/` de MUGEN:
   ```bash
   python mugen_extractor.py --src /Ruta/A/Tus/Personajes/Mugen/chars --dest ./fighters_32
   # O con un factor de escala personalizado (ej: --scale 0.5 para reducir al 50% ahorrando 75% de RAM):
   python mugen_extractor.py --src /Ruta/A/Tus/Personajes/Mugen/chars --dest ./fighters_64 --scale 0.5
   ```
4. El script genera los archivos `.fgt` junto con un manifiesto `index.txt`/`index.json` en la carpeta `--dest`. Ejecútalo dos veces (con `--dest ./fighters_32` y `--dest ./fighters_64`) si quieres assets para ambos tamaños de matriz.
5. Copia la carpeta resultante `fighters_32/` o `fighters_64/` a tu tarjeta SD.

Para ver todos los detalles, consulta la documentación en `tools/mugen_extractor/README_ES.md`.

### Fondos de sprites
Los luchadores y el módulo de Fecha pueden mostrar un escenario de arena colocando un archivo de imagen bruto (por ejemplo, `stage1.raw`) en `SD:/fighters_32/backgrounds/` y seleccionándolo mediante la opción `bg_sprite` de su instancia `date` en `config/instances/date_main.json` (o desde la Web UI):
```json
{
  "instance_id": "date_main",
  "engine_id": "date",
  "config": {
    "bg_sprite": "stage1.raw"
  }
}
```

## Playlists GIF (Descubrimiento Automático)
El firmware ESP32 escanea dinámicamente las carpetas `/gifs/` y `/gifs_tate/` de tu tarjeta SD y permite reindexar en segundo plano directamente desde la Web UI (`POST /api/gifs/reindex`) — ¡sin necesidad de ejecutar scripts manuales!

> [!TIP]
> **Gestor de Archivos y Subida Web (¡Sin extraer la tarjeta SD!):**
> Ahora puedes gestionar playlists, crear/eliminar carpetas, renombrar y subir GIFs animados directamente desde tu navegador con la tarjeta **GIF File Manager** en la Web UI, con soporte nativo Horizontal / Vertical y reindexación automática en segundo plano — desarrollado por [@TooncesToo](https://github.com/TooncesToo).

1. Simplemente organiza tus GIF en subcarpetas dentro de `gifs/` en tu tarjeta SD, por ejemplo `gifs/mario/`, `gifs/sonic/`.
2. La interfaz web las detectará automáticamente como playlists seleccionables (y los scripts sin conexión en `tools/gif_indexation/` siguen disponibles si preparas una tarjeta SD en lote en un PC).
3. Los archivos `.gif` sueltos colocados directamente en la raíz de `gifs/` siempre se reproducen por defecto.

## Fuentes personalizadas (conversión BDF → AMF)
El Reloj, la Fecha y el mensaje desplazante pueden usar fuentes bitmap personalizadas cargadas desde la tarjeta SD en lugar de las ~6 fuentes compiladas en el firmware, usando las mismas fuentes `.bdf` que `ArcadeMatrix_RPi` ya incluye. Sin embargo, el ESP32 no tiene un analizador BDF a bordo, por lo que primero deben convertirse al formato compacto `.amf`.

1. Copia tu(s) fuente(s) `.bdf` en la carpeta `fonts/` de tu tarjeta SD.
2. Ejecuta el convertidor por lotes (incluido en [`ArcadeMatrix-tools.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)):
   ```bash
   python3 font_conversion/generate_fonts.py /Volumes/SDCARD   # pasa la raíz de la SD o su carpeta fonts/
   ```
   (No requiere dependencias externas. Solo Python estándar — o convierte un archivo suelto con `python3 bdf_to_amfont/bdf_to_amfont.py entrada.bdf salida.amf`.)
3. Esto convierte cada `.bdf` en un `.amf` del mismo nombre en el mismo lugar. Las fuentes resultantes aparecen de inmediato en la página de Configuración de la interfaz web (menús desplegables "Font" de Reloj/Fecha) - sin necesidad de reiniciar.

Para todos los detalles, revisa `tools/font_conversion/README_ES.md` y `tools/bdf_to_amfont/README_ES.md`.

## 🎬 Descubrimiento Multimedia Listo para Usar — Cero Configuración ([dmd_media_showcase](https://github.com/red77290/dmd_media_showcase))
Los 4 motores Showcase (`retro_games`, `movie_showcase`, `series_showcase`, `anime_showcase`) se apoyan en la aplicación complementaria **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** ejecutada en un equipo de tu red local (PC Windows, Mac, Linux, NAS o Docker) para transmitir sin repetición pósters RGB565, panoramas, sinopsis traducidas (`es`, `en`, `fr`, `de`, `it`) y vídeos a 30 FPS sin preparar ningún archivo:
1. **0 configuración — ejecuta la app y funciona al instante:** descarga **[la última release](https://github.com/red77290/dmd_media_showcase/releases/latest)** e inicia directamente **`dmd-media-showcase.exe`** (Windows `.zip`), **`DMD Media Showcase.app`** (macOS `.dmg`), `./start_showcase.sh` (Linux) o el contenedor Docker. Las claves API cifradas y las herramientas ya vienen incluidas, y se anuncia automáticamente como `http://dmdmediashowcase.local:8890`.
2. **Activa el interruptor en el DMD:** en la pestaña **Settings** de la Web UI de ArcadeMatrix (`MQTT & API` -> **🎬 DMD Media Showcase**), la URL `http://dmdmediashowcase.local:8890` ya viene prerrellenada (`showcase.enabled = false` por defecto). Activa **Activar DMD Media Showcase**, guarda los ajustes y comprueba el indicador **`🟢 Comunicación OK (v3.0.0)`**.
3. **Disfruta y explora la app Web cuando quieras:** añade `retro_games`, `movie_showcase`, `series_showcase` o `anime_showcase` en tu rotación (`selfPaced = true`, completando la secuencia entera de Póster + Sinopsis + Panorama + Clip de Vídeo antes de pasar al siguiente turno). Para personalizar el aspecto (Estudio de fichas y simulador LED, etiquetas de sistemas/géneros/décadas, búsqueda bajo demanda, fuentes) o consultar la **monitorización** en vivo, abre la aplicación Web en `http://dmdmediashowcase.local:8890/`.

## 🕹️ Sincronización con Recalbox, Batocera y RetroPie + Showcase en Juego (Marquesinas, Fichas y Vídeos Gameplay)

ArcadeMatrix se sincroniza en tiempo real con **Recalbox**, **Batocera** (`v33+` para navegación por menús) y **RetroPie** para dar vida a tu recreativa o sala de juegos:

### ✨ Cómo Funciona en la Práctica
1. **Navegación por Menús (`0 ms` — Marquesina Instantánea, Cero Tráfico Showcase)**: Al desplazarte por sistemas y juegos en la consola, ArcadeMatrix muestra al instante la marquesina Pixelcade local correspondiente sin esperas y con **`0` peticiones HTTP** hacia Showcase.
2. **Al Iniciar un Juego (Showcase en Juego Fluido)**:
   - En cuanto lanzas una partida, la **marquesina clásica aparece de inmediato** (sin pantalla negra ni mensajes de espera).
   - **Showcase en Juego Offline (`0 ms`, Sin Servidor)**: Si exportaste un paquete Offline de Recalbox/Batocera desde la pestaña #7 de **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en tu tarjeta SD (`/showcase/<system>/<rom>.gif`, o `/showcase_tate/<system>/<rom>.gif` en TATE), `FrontendSync` reproduce directamente el `.gif` `RGB888` de 24 bits desde la SD con **`0` llamadas de red**, ¡incluso sin servidor Showcase activo!
   - **Respaldo en Vivo por Red**: En caso contrario, si **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** está activo en tu red local y **Showcase en Juego** está habilitado, Showcase prepara la presentación completa del juego en una ranura aislada `{dmd_id}_sync` mediante doble búsqueda (nombre base ROM `game` + `title` de consola como `fallback_query`, sin alterar la rotación autónoma de `retro_games`) — **Ficha Informativa Animada** + **Panoramas de Carátula/Marquee/Capturas** + **Vídeo de Gameplay** — y toma el relevo suavemente en cuanto el Cuadro 0 está listo.
   - Elige el ciclo de reproducción durante la partida:
     - **Reproducir una vez y mantener Marquesina**: muestra la secuencia Showcase una vez y vuelve a dejar fija la marquesina del juego.
     - **Alternar Marquesina y Showcase**: alterna entre la presentación Showcase y una pausa configurable en la marquesina clásica (ej. `45s`).
     - **Bucle continuo de Showcase**: repite la presentación Showcase mientras dure la partida.
3. **Al Salir del Juego (Reanudación Instantánea y Aborto Automático de Conversiones en Servidor)**: Volver al menú de la consola (`browsing`/`stopped`) detiene al instante el vídeo en curso, recupera las marquesinas del menú en `0 ms` y envía automáticamente `DELETE /api/v1/clients/{sync_id}/queue` para cancelar la cola y terminar de inmediato cualquier proceso de conversión activo en el servidor (`dmd_show_converter`, `ffmpeg`, `yt-dlp`).
4. **Broker MQTT Compartido Automático (Cero Reinstalación y Más RAM Libre)**:
   - Los scripts de consola guardan **únicamente la IP de tu DMD** (`DMD_HOST`) y consultan dinámicamente al DMD qué broker MQTT usar.
   - Cuando **Usar Broker MQTT de Showcase si está activo** está habilitado y Showcase está encendido, el ESP32 usa automáticamente el broker MQTT de Showcase y apaga su broker interno para liberar RAM — volviendo solo a su broker local si Showcase se apaga. **¡Nunca tendrás que reinstalar los scripts en Recalbox o Batocera!**
5. **Caché Persistente Instantánea y Vaciado en 1 Clic**:
   - Activando la **Caché Persistente de Conversiones On-Demand** en Showcase, los juegos ya convertidos se guardan por `(Sistema + Juego + Resolución + Estilo de Tarjeta)` para que las siguientes partidas arranquen **al instante** sin volver a buscar ni convertir.
   - ¿Cambiaste el diseño de tus tarjetas? Pulsa **🗑️ Vaciar Caché de Showcase** directamente desde ArcadeMatrix (`Sistema -> MQTT & API -> 🎮 FrontendSync`) para limpiar las conversiones en un clic.

### 🚀 Tutorial de Activación Paso a Paso
1. **Instalar el script en la consola (una sola vez)**:
   - Descarga y descomprime **[`ArcadeMatrix-tools.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)** en tu PC/Mac (sin descargar el código fuente), y ejecuta `recalbox_daemon/install.sh` (Linux/macOS) o `recalbox_daemon/install.ps1` (Windows) — o por SSH con `rpi_emulationstation_base_os_setup.sh` — indicando **solo la IP de tu ArcadeMatrix** (ver [`tools/recalbox_daemon/README_ES.md`](tools/recalbox_daemon/README_ES.md)).
2. **Activar FrontendSync en ArcadeMatrix**:
   - Abre la Web UI de ArcadeMatrix -> **Sistema** -> **MQTT & API** -> **🎮 FrontendSync**.
   - Pon **Activar MQTT** en **Activado** (deja `127.0.0.1` para usar el broker integrado en modo autónomo).
3. **Activar Showcase en Juego (Opcional — Requiere DMD Media Showcase)**:
   - En **🎬 DMD Media Showcase**, activa el servidor Showcase y comprueba el indicador **`🟢 Comunicación OK`**.
   - Vuelve a **🎮 FrontendSync** y activa **Usar Broker MQTT de Showcase si está activo (libera RAM)** y **Showcase en Juego (Tarjeta + Vídeo Gameplay)**.
4. **Personalizar el Ciclo y el Diseño de la Tarjeta**:
   - Elige el **Ciclo en Juego** (`Una vez`, `Alternar Marquesina y Showcase` + segundos de pausa, o `Bucle continuo`).
   - En **Estilo de Tarjeta**, selecciona **Heredar perfil DMD desde Showcase Studio** o **Personalizado en el DMD** para elegir diseño (`Classic Split`, `Badge Header`, `Full Art`, `Minimal`), tema (`Tinted`, `Neon Border`, `Poster Wash`), velocidad de sinopsis, panoramas, duración/FPS/encuadre de vídeo y realce de color directamente desde el DMD.
   - Pulsa **Guardar ajustes MQTT**, ¡lanza un juego en tu consola y disfruta!

## ⚡ Compatibilidad de Hardware y Motores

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

👉 *Para el desglose técnico exhaustivo (presupuestos de FPS, RAM interna y DMA), consulta la [Matriz de Compatibilidad de Motores](docs/ENGINE_COMPATIBILITY_MATRIX.md).*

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

## 🛠️ Tutorial Rápido de Hardware: Placas, Paneles y Alimentación `5V`

> 📖 **Guía completa breve con todos los esquemas a color:** **[`docs/BEGINNER_GUIDE_ES.md`](docs/BEGINNER_GUIDE_ES.md)**

![Los 3 montajes de hardware ArcadeMatrix](docs/assets/guide/board_options_es.png)

### 1. Elegir y conectar la placa (3 opciones) y configurar el Wi-Fi
- **Opción A — ESP32 Clásico (30 pines) + Placa hija [Mortaca](https://www.mortaca.com/) ([dmdos.net](https://www.dmdos.net/)) o [BenFactory](https://benfactory.fr/categorie-produit/carte-arcade/) *(Sin soldar, sin faja — `128×32` máx)*:** se encaja en sándwich directamente sobre `HUB75 IN` detrás del Panel n.º 1 con el ESP32 encima. Compatible **solo con `64×32` y `128×32`** *(no `128×64`)*.
- **Opción B — [Waveshare ESP32-S3-RGB-Matrix](https://www.waveshare.com/esp32-s3-rgb-matrix.htm) ([Wiki](https://docs.waveshare.com/ESP32-S3-RGB-Matrix)) *(Sin soldar — Hasta `256×64` HD — Recomendada)*:** encaja directo detrás del panel LED y añade pantallas **`128×64` / `256×64` HD**, los **4 relojes HD exclusivos** (*Metal Slug*, *Pokédex*, *World Clock*, *Words*), **micrófono integrado** (dB/FFT), **altavoz WebRadio**, **sensor `SHTC3`**, **giroscopio auto-rotación**, **RTC** y Showcase en PSRAM.
- **Opción C — Soldadura DIY:** con un **`ESP32-S3 (N16R8 / N8R8)` de 44 pines** (8 MB PSRAM → hasta `256×64` HD + MicroSD `3.3V` por `SD_MMC 1-bit`) o un **ESP32 Clásico de 30 pines** (`128×32` máx). 👉 **[Ver los 2 esquemas para soldar a color](docs/BEGINNER_GUIDE_ES.md#opción-c--montaje-casero-soldado-diy)**.
- ⚠️ **Wi-Fi obligatorio en `config/network.json`:** el Wi-Fi no se configura desde la pantalla — antes de insertar la MicroSD (`FAT32`), edita **`config/network.json`** con Bloc de notas / TextEdit y escribe tu **`ssid` (`2.4 GHz`)** y **`password`**.

### 2. Paneles compatibles (`Indoor HUB75`), Resoluciones y Amperaje `5V` requerido
> 💡 **Tamaño:** los paneles **`128×64` en `P2`** (`25,6×12,8 cm`) y **`P2.5`** (`32×16 cm`) son fáciles de encontrar y miden **exactamente lo mismo que un `P4` y `P5` (`64×32`)**, con 4× más píxeles.
> ⚠️ **Alimentación: siempre `5 Voltios (5V)` exactos** (nunca `12V` ni `24V`).

| Resolución | Paneles usados | Tamaño total | Placa compatible | Fuente de `5V` y Amperaje necesario |
| :--- | :--- | :--- | :--- | :--- |
| **`64×32` / `128×32`** | `1×` o **`2× 64×32`** (`P2.5`, `P3`, `P4`, `P5`) | `32×8 cm` (`2× P2.5`) • **`51,2×12,8 cm` (`2× P4`)** • `64×16 cm` (`2× P5`) | ESP32 Clásico o ESP32-S3 | **USB-C `5V / 3A` (15W) OK** a brillo normal *(o `5V / 5A` al 100 % en `P4`/`P5`)* |
| **`128 × 64`** | **`1× 128×64`** (`P2`, `P2.5`, `P3`) | `25,6×12,8 cm` (`P2`) • `32×16 cm` (`P2.5`) • `38,4×19,2 cm` (`P3`) | **SOLO ESP32-S3** | Fuente dedicada **`5V / 5A a 6A`** (`25W–30W`) |
| **`256 × 64` HD** | **`2× 128×64`** lado a lado (`P2`, `P2.5`, `P3`) | **`51,2×12,8 cm` (`2× P2` = DMD `2× P4`)** • **`64×16 cm` (`2× P2.5` = `2× P5`)** • `76,8×19,2 cm` (`2× P3`) | **SOLO ESP32-S3** | • **`2× P2`**: **`5V / 8A a 10A`** (`40–50W`)<br>• **`2× P2.5` / `P3`**: **`5V / 10A a 12A`** (`50–60W`) |
| **`256 × 64` (8 paneles)** | **`8× 64×32`** (`4×2` en `P2.5`, `P3`, `P4`, `P5`) | `76,8×19,2 cm` (`8× P3`) • **`102,4×25,6 cm` (`8× P4`)** • `128×32 cm` (`8× P5`) | *Raspberry Pi ([ArcadeMatrix_RPi](https://github.com/red77290/ArcadeMatrix_RPi))* | • **`8× P2.5/P3`**: **`5V / 20A`** (`100W`)<br>• **`8× P4/P5`**: **`5V / 25A a 30A`** (`125–150W`) |

👉 **[Abrir la Guía Completa para Principiantes (Esquemas a Color, `config/network.json` y Solución de Problemas)](docs/BEGINNER_GUIDE_ES.md)**

---

## Compilación
Para compilar el firmware por tu cuenta, debes usar **PlatformIO**.
- Para `128x32` máx: un ESP32 WROOM estándar es suficiente (`pio run -e esp32dev`).
- Para `128x64` / `256x64`: se requiere un **ESP32-S3 con PSRAM** (`pio run -e esp32s3_waveshare` para la placa Waveshare `N32R16V`, o `pio run -e esp32s3_n16r8` para un DevKit `N16R8 / N8R8`).

Ejecuta el siguiente comando para compilar:
```bash
pio run -e esp32s3_waveshare
```

## 📚 Documentación adicional
- **[🆕 Guía Completa para Principiantes (Placas Mortaca / BenFactory / Waveshare, Soldadura, Paneles P2–P5, Alimentación y Uso)](docs/BEGINNER_GUIDE_ES.md)**
- [Primeros pasos (instalación de PlatformIO, compilación, flasheo, logs)](docs/GETTING_STARTED_ES.md)
- [Web Installer (flasheo desde tu navegador, sin CLI)](https://red77290.github.io/ArcadeMatrix/) ([guía sin conexión](webinstaller/README_ES.md))
- [Guía de hardware](docs/HARDWARE_ES.md)
- [Guía de cableado](docs/WIRING_ES.md)
- [Guía de configuración](docs/CONFIGURATION_ES.md)
- [Guía para desarrolladores](docs/DEVELOPER_ES.md)
- [Guía de integración con Home Assistant](docs/HOME_ASSISTANT_ES.md)
- [Blueprints de Home Assistant](tools/home_assistant/blueprints/)
- [Arquitectura](docs/ARCHITECTURE_ES.md)

## 🙏 Agradecimientos

Un enorme agradecimiento a la comunidad de código abierto y a los creadores de las increíbles bibliotecas que impulsan este proyecto:
- **[ESP32-HUB75-MatrixPanel-DMA](https://github.com/mrfaptastic/ESP32-HUB75-MatrixPanel-DMA)** por mrfaptastic
- **[AnimatedGIF](https://github.com/bitbank2/AnimatedGIF)** & **[PNGdec](https://github.com/bitbank2/PNGdec)** por bitbank2
- **[ESPAsyncWebServer](https://github.com/mathieucarbou/ESPAsyncWebServer)** por mathieucarbou
- **[ArduinoJson](https://github.com/bblanchon/ArduinoJson)** por bblanchon
- **[PubSubClient](https://github.com/knolleary/pubsubclient)** por knolleary
- **[PicoMQTT](https://github.com/mlesniew/PicoMQTT)** por mlesniew
- **[Adafruit GFX](https://github.com/adafruit/Adafruit-GFX-Library)** por Adafruit
- **[SdFat](https://github.com/greiman/SdFat)** por greiman
- **[Clockwise](https://github.com/jnthas/clockwise)** por Jonathas Amaral Barbosa (@jnthas) por los diseños de relojes pixel art y assets retro de Clockwise (Mario, Pokédex, World Map, Words).
- **[@TooncesToo](https://github.com/TooncesToo)** (Erik Jerue) por desarrollar el motor de Home Assistant y Datos MQTT con blueprints listos para usar, la API de biblioteca GIF de red, subida de archivos múltiples, gestor de archivos Web UI con soporte de doble orientación tanto en ESP32 como en Raspberry Pi, optimizaciones de esferas de reloj y sus destacadas contribuciones al proyecto.

¡Un agradecimiento especial al **RPiTeam** por el increíble pack de 600 GIFs!

## ☕ Apoya el proyecto

[![Ko-fi](https://img.shields.io/badge/Ko--fi-Invítame%20a%20un%20café-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/red1l)

Si te gusta este proyecto y deseas brindar tu apoyo, puedes [invitarme a un café en Ko-fi](https://ko-fi.com/red1l). Es totalmente voluntario, sin compromiso ni nada a cambio — ¡un gesto amable que motiva a seguir desarrollando y ayuda a probar en nuevo hardware!

## 📜 Licencia
Este proyecto está licenciado bajo la **[PolyForm Noncommercial License 1.0.0](LICENSE)**.

**En resumen:** eres libre de usar, modificar y compartir este proyecto para cualquier propósito no comercial (uso personal, proyectos hobbyistas, investigación, educación, organizaciones públicas/sin fines de lucro) - consulta el archivo [LICENSE](LICENSE) completo para los términos exactos. **Cualquier uso comercial (venta de unidades ensambladas, kits, o productos/servicios derivados) requiere una licencia separada - contacta a [Red1L](https://github.com/red77290) para discutir los términos comerciales.**
