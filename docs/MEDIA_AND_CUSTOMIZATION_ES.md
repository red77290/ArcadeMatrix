# Estructura de la Tarjeta SD, Medios y Personalización (GIFs, MUGEN, Fuentes)

🇬🇧 [English](MEDIA_AND_CUSTOMIZATION.md) | 🇫🇷 [Français](MEDIA_AND_CUSTOMIZATION_FR.md) | 🇪🇸 Español

## Índice

- [Estructura de la tarjeta SD](#estructura-de-la-tarjeta-sd)
- [Configuración (`config/`)](#configuración-config)
- [Extracción de sprites MUGEN (script `mugen_extractor.py`)](#extracción-de-sprites-mugen-script-mugen_extractorpy)
- [Playlists GIF (Descubrimiento Automático)](#playlists-gif-descubrimiento-automático)
- [Fuentes personalizadas (conversión BDF → AMF)](#fuentes-personalizadas-conversión-bdf--amf)

---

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
Abre los archivos incluidos en la carpeta `release/sdCard/config/` (o consulta `CONFIGURATION_ES.md`) para ver todos los valores posibles.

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
