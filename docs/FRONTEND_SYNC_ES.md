# DMD Media Showcase y Sincronización de Consolas (Recalbox / Batocera / RetroPie / MiSTer FPGA)

🇬🇧 [English](FRONTEND_SYNC.md) | 🇫🇷 [Français](FRONTEND_SYNC_FR.md) | 🇪🇸 Español

## Índice

- [🎬 Descubrimiento Multimedia Listo para Usar — Cero Configuración (dmd_media_showcase)](#-descubrimiento-multimedia-listo-para-usar--cero-configuración-dmd_media_showcase)
- [🕹️ Sincronización con Recalbox, Batocera, RetroPie y MiSTer FPGA + Showcase en Juego](#-sincronización-con-recalbox-batocera-retropie-y-mister-fpga--showcase-en-juego)

---

## 🎬 Descubrimiento Multimedia Listo para Usar — Cero Configuración ([dmd_media_showcase](https://github.com/red77290/dmd_media_showcase))
Los 4 motores Showcase (`retro_games`, `movie_showcase`, `series_showcase`, `anime_showcase`) se apoyan en la aplicación complementaria **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** ejecutada en un equipo de tu red local (PC Windows, Mac, Linux, NAS o Docker) para transmitir sin repetición pósters RGB565, panoramas, sinopsis traducidas (`es`, `en`, `fr`, `de`, `it`) y vídeos a 30 FPS sin preparar ningún archivo:
1. **0 configuración — ejecuta la app y funciona al instante:** descarga **[la última release](https://github.com/red77290/dmd_media_showcase/releases/latest)** e inicia directamente **`dmd-media-showcase.exe`** (Windows `.zip`), **`DMD Media Showcase.app`** (macOS `.dmg`), `./start_showcase.sh` (Linux) o el contenedor Docker. Las claves API cifradas y las herramientas ya vienen incluidas, y se anuncia automáticamente como `http://dmdmediashowcase.local:8890`.
2. **Activa el interruptor en el DMD:** en la pestaña **Settings** de la Web UI de ArcadeMatrix (`MQTT & API` -> **🎬 DMD Media Showcase**), la URL `http://dmdmediashowcase.local:8890` ya viene prerrellenada (`showcase.enabled = false` por defecto). Activa **Activar DMD Media Showcase**, guarda los ajustes y comprueba el indicador **`🟢 Comunicación OK (v3.0.0)`**.
3. **Disfruta y explora la app Web cuando quieras:** añade `retro_games`, `movie_showcase`, `series_showcase` o `anime_showcase` en tu rotación (`selfPaced = true`, completando la secuencia entera de Póster + Sinopsis + Panorama + Clip de Vídeo antes de pasar al siguiente turno). Para personalizar el aspecto (Estudio de fichas y simulador LED, etiquetas de sistemas/géneros/décadas, búsqueda bajo demanda, fuentes) o consultar la **monitorización** en vivo, abre la aplicación Web en `http://dmdmediashowcase.local:8890/`.

## 🕹️ Sincronización con Recalbox, Batocera, RetroPie y MiSTer FPGA + Showcase en Juego

ArcadeMatrix se sincroniza en tiempo real con **Recalbox**, **Batocera** (`v33+` para navegación por menús), **RetroPie** y **MiSTer FPGA** (`DE10-Nano` / `DE25-Nano`, `/media/fat`) para dar vida a tu recreativa o sala de juegos:

### ✨ Cómo Funciona en la Práctica
1. **Navegación por Menús (`0 ms` — Marquesina Instantánea, Cero Tráfico Showcase)**: Al desplazarte por sistemas y juegos (EmulationStation o el OSD de MiSTer FPGA en `_Arcade` `.mra`, `_Favorites` `.mgl` y `games/<Core>/`), ArcadeMatrix muestra al instante la marquesina Pixelcade local correspondiente sin esperas y con **`0` peticiones HTTP** hacia Showcase.
2. **Al Iniciar un Juego (Showcase en Juego Fluido)**:
   - En cuanto lanzas una partida (incluidos lanzamientos externos con **Zaparoo NFC** o **MiSTer Remote**), la **marquesina clásica aparece de inmediato** (sin pantalla negra ni mensajes de espera).
   - **Showcase en Juego Offline (`0 ms`, Sin Servidor)**: Si exportaste un paquete Offline desde la pestaña #7 de **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** en tu tarjeta SD (`/showcase/<system>/<rom>.gif`, o `/showcase_tate/<system>/<rom>.gif` en TATE), `FrontendSync` reproduce directamente el `.gif` `RGB888` de 24 bits desde la SD con **`0` llamadas de red**, ¡incluso sin servidor Showcase activo!
   - **Respaldo en Vivo por Red**: En caso contrario, si **[dmd_media_showcase](https://github.com/red77290/dmd_media_showcase)** está activo en tu red local y **Showcase en Juego** está habilitado, Showcase prepara la presentación completa del juego en una ranura aislada `{dmd_id}_sync` mediante doble búsqueda (nombre base ROM / `<setname>` MRA `game` + `title` de consola como `fallback_query`, sin alterar la rotación autónoma de `retro_games`) — **Ficha Informativa Animada** + **Panoramas de Carátula/Marquee/Capturas** + **Vídeo de Gameplay** — y toma el relevo suavemente en cuanto el Cuadro 0 está listo.
   - Elige el ciclo de reproducción durante la partida:
     - **Reproducir una vez y mantener Marquesina**: muestra la secuencia Showcase una vez y vuelve a dejar fija la marquesina del juego.
     - **Alternar Marquesina y Showcase**: alterna entre la presentación Showcase y una pausa configurable en la marquesina clásica (ej. `45s`).
     - **Bucle continuo de Showcase**: repite la presentación Showcase mientras dure la partida.
3. **Al Salir del Juego (Reanudación Instantánea y Aborto Automático de Conversiones en Servidor)**: Volver al menú de la consola o MiSTer (`browsing`/`stopped`) detiene al instante el vídeo en curso, recupera las marquesinas del menú en `0 ms` y envía automáticamente `DELETE /api/v1/clients/{sync_id}/queue` para cancelar la cola y terminar de inmediato cualquier proceso de conversión activo en el servidor (`dmd_show_converter`, `ffmpeg`, `yt-dlp`).
4. **Detalles Específicos de MiSTer FPGA (Cero Desgaste MicroSD, Récords `.nvm` en Vivo y `MiSTer_SAM`)**:
   - Se instala limpiamente en la carpeta oculta `/media/fat/Scripts/.arcadematrix/` (con script OSD opcional `Scripts/arcadematrix_sync.sh`), activa quirúrgicamente `log_file_entry=1` en `/media/fat/MiSTer.ini` conservando tus ajustes de vídeo/cores, y se integra en `/media/fat/linux/user-startup.sh` junto a `tty2oled`, `Zaparoo` o `MiSTer_SAM` (sobrevive a `update_all`).
   - Usa `inotify` sobre `/tmp` en RAM + caché en memoria de directorios y `.mra` (**`0` lecturas repetidas de MicroSD** al desplazarte por el OSD), celebra nuevos récords Top 3 **en directo** en cuanto `Main_MiSTer` guarda `/media/fat/config/nvram/<MRA>.nvm` (o `/media/fat/saves/NEOGEO/*.sav`) al abrir el OSD, admite RetroAchievements con `odelot/Main_MiSTer` (`retroachievements.cfg` en solo lectura + API Web) y rebaja automáticamente las demos de `MiSTer_SAM` a `"browsing"` (`0` transcodificaciones de vídeo en segundo plano).
5. **Broker MQTT Compartido Automático (Cero Reinstalación y Más RAM Libre)**:
   - Los scripts de consola guardan **únicamente la IP de tu DMD** (`DMD_HOST`) y consultan dinámicamente al DMD qué broker MQTT usar.
   - Cuando **Usar Broker MQTT de Showcase si está activo** está habilitado y Showcase está encendido, el ESP32 usa automáticamente el broker MQTT de Showcase y apaga su broker interno para liberar RAM — volviendo solo a su broker local si Showcase se apaga. **¡Nunca tendrás que reinstalar los scripts en Recalbox, Batocera, RetroPie ni MiSTer FPGA!**
6. **Caché Persistente Instantánea y Vaciado en 1 Clic**:
   - Activando la **Caché Persistente de Conversiones On-Demand** en Showcase, los juegos ya convertidos se guardan por `(Sistema + Juego + Resolución + Estilo de Tarjeta)` para que las siguientes partidas arranquen **al instante** sin volver a buscar ni convertir.
   - ¿Cambiaste el diseño de tus tarjetas? Pulsa **🗑️ Vaciar Caché de Showcase** directamente desde ArcadeMatrix (`Sistema -> MQTT & API -> 🎮 FrontendSync`) para limpiar las conversiones en un clic.

### 🚀 Tutorial de Activación Paso a Paso
1. **Instalar el script en la consola (una sola vez)**:
   - Descarga y descomprime **[`ArcadeMatrix-tools.zip`](https://github.com/red77290/ArcadeMatrix/releases/latest/download/ArcadeMatrix-tools.zip)** en tu PC/Mac (sin descargar el código fuente), ejecuta `recalbox_daemon/install.sh` (Linux/macOS) o `recalbox_daemon/install.ps1` (Windows) — o por SSH con `rpi_emulationstation_base_os_setup.sh` — elige `Auto-Detect` (o `5) MiSTer FPGA`, SSH por defecto `root` / `1`) e indica **solo la IP de tu ArcadeMatrix** (ver [`tools/recalbox_daemon/README_ES.md`](../tools/recalbox_daemon/README_ES.md)).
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
