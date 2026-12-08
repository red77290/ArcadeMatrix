# Primeros pasos (firmware ESP32, primera configuración de PlatformIO)

🇬🇧 [English](GETTING_STARTED.md) | 🇫🇷 [Français](GETTING_STARTED_FR.md) | 🇪🇸 Español

Esta guía está pensada para desarrolladores que nunca han usado [PlatformIO](https://platformio.org/) y quieren compilar, flashear y depurar el firmware ArcadeMatrix en local. Para el cableado de hardware, consulta `docs/HARDWARE_ES.md`/`docs/WIRING_ES.md`; para las opciones de `/config/` (`network.json`, `hardware.json`, `system.json`, `playlist.json`, `instances/`), consulta `docs/CONFIGURATION_ES.md`; para la arquitectura del codebase, consulta `docs/ARCHITECTURE_ES.md`; para los flujos de contribución (añadir relojes, endpoints REST, fuentes personalizadas), consulta `docs/DEVELOPER_ES.md`.

## Índice

- [1. Instalar PlatformIO](#1-instalar-platformio)
- [2. Abrir el workspace](#2-abrir-el-workspace)
- [3. Compilar el firmware](#3-compilar-el-firmware)
- [4. Flashearlo en tu placa](#4-flashearlo-en-tu-placa)
- [5. Leer los logs serie](#5-leer-los-logs-serie)
- [6. Preparar la tarjeta SD](#6-preparar-la-tarjeta-sd)
- [7. Ejecutar la suite de tests](#7-ejecutar-la-suite-de-tests)
- [Solución de problemas](#solución-de-problemas)

---

## 1. Instalar PlatformIO

Solo necesitas **una** de estas opciones: elige la que mejor encaje con tu flujo de trabajo:

- **Extensión de VS Code (recomendada para principiantes):** instala
  [Visual Studio Code](https://code.visualstudio.com/), luego instala la
  [extensión PlatformIO IDE](https://marketplace.visualstudio.com/items?itemName=platformio.platformio-ide)
  desde el marketplace de extensiones. Incluye su propio Python/toolchain; no hace falta ninguna instalación aparte.
- **Solo CLI** (funciona en cualquier terminal y no depende del editor):
  ```bash
  pip install -U platformio
  # or, on macOS with Homebrew:
  brew install platformio
  ```
  Verifica que funcione: `pio --version`.

Todos los comandos de abajo usan la CLI `pio`. Si utilizas la extensión de VS Code, las mismas acciones están disponibles en la barra lateral de PlatformIO (iconos de build/upload/monitor) y producen resultados idénticos; aquí se muestra la CLI porque se puede copiar/pegar y funciona igual en cualquier SO/editor.

## 2. Abrir el workspace

```bash
git clone <this-repo-url>
cd ArcadeMatrix
```

No hace falta `pio project init`: `platformio.ini` ya existe en la raíz del repositorio y define las dos placas compatibles como entornos de compilación separados: `esp32dev` (ESP32 clásico, 4MB flash) y `esp32s3_waveshare` (ESP32-S3, 32MB Flash + 16MB PSRAM (N32R16) opcional). Consulta `docs/HARDWARE_ES.md` para saber cuál corresponde a tu placa y sus límites específicos de GPIO/resolución.

## 3. Compilar el firmware

```bash
# Build both environments (fastest way to sanity-check your changes):
pio run -e esp32dev -e esp32s3_waveshare

# Or just the one you actually own:
pio run -e esp32dev
```

La primera compilación descarga la toolchain de Espressif y todas las bibliotecas listadas en `lib_deps` de `platformio.ini` (driver HUB75 DMA, AnimatedGIF, PNGdec, ESPAsyncWebServer, ArduinoJson, etc.). Esto puede tardar unos minutos la primera vez y después queda cacheado en `~/.platformio/`. Una compilación correcta muestra un resumen de uso `RAM:`/`Flash:` y termina con `[SUCCESS]`.

## 4. Flashearlo en tu placa

Conecta el ESP32/ESP32-S3 por USB y luego:

```bash
pio run -e esp32dev -t upload      # replace esp32dev with esp32s3_waveshare if that's your board
```

PlatformIO detecta automáticamente el puerto serie en la mayoría de los casos. Si elige el incorrecto (por ejemplo, si tienes varios dispositivos USB-serie conectados), indícalo explícitamente:

```bash
pio device list                     # find the right port name
pio run -e esp32dev -t upload --upload-port /dev/ttyUSB0   # Linux/macOS example
pio run -e esp32dev -t upload --upload-port COM5           # Windows example
```

<a id="flashing-a-pre-built-release"></a>
### Flashear una release precompilada

Si no quieres compilar desde el código fuente, descarga `ArcadeMatrix-esp32dev.zip` o
`ArcadeMatrix-esp32s3_waveshare.zip` desde la [última release](https://github.com/red77290/ArcadeMatrix/releases/latest)
en su lugar — `ArcadeMatrix-esp32s3_waveshare.zip` contiene `firmware-esp32s3_waveshare.bin`, `bootloader-esp32s3_waveshare.bin`, `partitions-esp32s3_waveshare.bin` y `boot_app0.bin` para la placa ESP32-S3 Waveshare. Flashea los cuatro con `esptool.py` en los offsets usados
por el particionado predeterminado de Arduino-ESP32 (los mismos offsets que utiliza el Web Installer basado en navegador;
consulta `webinstaller/README_ES.md`):

```bash
pip install esptool
esptool.py --chip esp32 --port /dev/ttyUSB0 write_flash   0x1000  bootloader-esp32dev.bin   0x8000  partitions-esp32dev.bin   0xE000  boot_app0.bin   0x10000 firmware-esp32dev.bin
```

Para `esp32s3_waveshare`, usa `--chip esp32s3` y el offset `0x0` para el bootloader en lugar de `0x1000` (la cabecera del bootloader ROM del S3 es distinta); consulta la tabla de offsets de flasheo en `webinstaller/README_ES.md` para ver el detalle completo.

## 5. Leer los logs serie

El firmware registra el progreso del arranque, el estado del Wi-Fi, el resultado del montaje de la tarjeta SD, el uso del heap y los errores/advertencias de ejecución por serie a `115200` baudios (consulta `monitor_speed` en `platformio.ini`):

```bash
pio device monitor -e esp32dev -b 115200
```

Pulsa `Ctrl+C` para salir. Para reiniciar la placa y ver los logs de arranque, pulsa `Ctrl+T` seguido de `Ctrl+R` en el monitor. Combina build + flash + monitor en un solo comando para un ciclo de desarrollo rápido:

```bash
pio run -e esp32dev -t upload && pio device monitor -e esp32dev -b 115200
```

## 6. Preparar la tarjeta SD

El firmware necesita una tarjeta SD externa (cableada según `docs/WIRING_ES.md`, chip-select en GPIO 5 por
defecto; consulta `SD_CS_PIN` en `include/HardwareProfile.h`) para:
- `/config/` — tus ajustes modulares por dominio: `network.json` (Wi-Fi/MQTT/Showcase), `hardware.json` (dimensiones de matriz/driver), `system.json` (zona horaria/idioma/modo noche), `playlist.json` (rotación) e `instances/*.json` (edita `config/network.json` directamente en la tarjeta antes del primer arranque, o mediante la interfaz web una vez que el Wi-Fi esté activo).
- `/gifs/`, playlists de assets `.gif`/`.raw`/`.png` (consulta §4 de `docs/ARCHITECTURE_ES.md` para ver las diferencias de formato entre los tres).
- `/fighters_32/` o `/fighters_64/` — hojas de sprites `.fgt` derivadas de MUGEN: descarga los paquetes listos para usar **[`fighters_32_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_32_esp32.zip)** (32px / TATE) o **[`fighters_64_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_64_esp32.zip)** (64px HD en ESP32-S3) y descomprímelos en la raíz de la SD, o consulta `tools/mugen_extractor/README_ES.md` para generar los tuyos.
- Opcionalmente `/fonts/*.amf` — fuentes bitmap personalizadas cargables desde la SD (consulta la sección «Cargar una fuente bitmap personalizada desde la SD» de `docs/DEVELOPER_ES.md` y `tools/bdf_to_amfont/`).

Se admiten tarjetas formateadas en **FAT32** o **exFAT** de forma nativa mediante `SdFat`.

## 7. Ejecutar la suite de tests

ArcadeMatrix ofrece tanto pruebas unitarias nativas rápidas en la máquina anfitriona como suites de hardware integradas en PlatformIO:

### Pruebas Unitarias Nativas Anfitrión (Recomendado durante el desarrollo)
Compila y ejecuta instantáneamente las suites de arquitectura (modelos Core, Triple-Buffer atómico, preferencia de Arbiter, baselines de `CompatibilityEvaluator`, transiciones de extremo a extremo) en tu máquina (macOS / Linux) en menos de 1 segundo, sin necesidad de hardware físico:
```bash
python3 scripts/run_native_tests.py
```

### Suites de Pruebas Integradas PlatformIO
```bash
# Verificación exclusiva de compilación (idéntico a CI en GitHub Actions):
pio test -e esp32dev --without-uploading --without-testing

# Flashear y ejecutar en una placa física conectada por USB:
pio test -e esp32dev
```

## Solución de problemas

- **`pio: command not found`** después de `pip install`: el directorio de scripts de Python no está en tu `PATH`. Usa la extensión de VS Code en su lugar, o añade a tu perfil de shell la ruta `bin` que muestra `pip show -f platformio`.
- **La subida falla / expira por timeout**: mantén pulsado el botón `BOOT`/`IO0` de la placa mientras empieza la subida (algunas placas de desarrollo ESP32 lo necesitan para entrar en el bootloader), o reduce `upload_speed` en `platformio.ini`.
- **La compilación falla con un error de biblioteca ausente**: elimina `.pio/` y vuelve a compilar; una caché de bibliotecas corrupta es la causa más habitual (`rm -rf .pio && pio run -e esp32dev`).
- **`sdWait Failed` / `sdSelectCard Failed` / `Check status failed` unas pocas veces justo al arrancar, y luego el firmware continúa con normalidad (el Wi-Fi conecta, la hora NTP se muestra correctamente)**: esto es inofensivo - son simples reintentos internos del driver SD del ESP32 durante su handshake de inicialización (frecuente con ciertas tarjetas/marcas SD a la velocidad de sondeo por defecto), no un fallo real de montaje. Si la SD fallara de verdad, `setup()` mostraría `CRITICAL ERROR: SD Card Mount Failed!` y quedaría bloqueado indefinidamente (reiniciando vía watchdog cada ~30s) - nunca llegaría a la etapa de conexión Wi-Fi. Investiga el cableado/la alimentación solo si ves ese error crítico específico, o si las lecturas/escrituras SD siguen fallando bastante después del arranque (no solo al principio). Los errores `does not exist, no permits for creation` justo después son normales/inofensivos en el primer arranque (p. ej. `fighters_32/index.txt` simplemente no existe todavía hasta que extraigas personajes MUGEN). Consulta la tabla "Cableado de la tarjeta SD" de `docs/WIRING_ES.md` solo si estás cableando una placa nueva desde cero.
- **`AsyncTCP.cpp: begin(): failed to start task`** justo después de conectar el Wi-Fi: FreeRTOS no puede asignar una tarea para la pila TCP asíncrona, casi siempre por falta de heap interno libre (los grandes buffers DMA del HUB75 en un ESP32 sin PSRAM pueden consumir la mayor parte). Revisa `ESP.getFreeHeap()` (impreso tras iniciar la matriz) - si solo quedan unos pocos KB, reduce `mxconfig.min_refresh_rate`/la resolución del panel, o pasa a un ESP32-S3 con PSRAM para paneles grandes. El servidor web puede arrancar parcialmente pese a esta advertencia, pero espera que sea inestable hasta resolver el heap libre.
