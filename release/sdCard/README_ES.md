# ArcadeMatrix - Ejemplo de tarjeta SD

🇬🇧 [English](README.md) | 🇫🇷 [Français](README_FR.md) | 🇪🇸 Español

Esta carpeta es un punto de partida listo para usar para tu tarjeta SD: copia su contenido a la
raíz de una tarjeta SD formateada en **FAT32**, configura opcionalmente tus credenciales Wi-Fi en `config/network.json` (o déjalas vacías para configurar el Wi-Fi en el primer arranque mediante el Wi-Fi integrado `ArcadeMatrix` / contraseña `12345678` en `http://192.168.4.1`, y ajusta el tamaño de tus paneles en `config/hardware.json` si es necesario), y ya está listo para arrancar.

```
sdCard/
  ├─ config/                <- configuración modular por dominio (v4.0+)
  │    ├─ hardware.json     <- dimensiones de matriz, profundidad de color, controlador, pines
  │    ├─ system.json       <- zona horaria, modo noche, brillo, idioma
  │    ├─ network.json      <- credenciales Wi-Fi (ssid/password) y ajustes MQTT/Showcase
  │    ├─ playlist.json     <- secuencia de rotación de motores e intervalos
  │    └─ instances/        <- configuraciones individuales de instancias (*.json)
  ├─ gifs/                  <- manifiesto de playlist GIF de ejemplo (ver gif_indexation/ más abajo)
  ├─ gifs_tate/             <- biblioteca vertical (Tate) (ej. muestra 32x128 para paneles rotados)
  ├─ fighters_32/           <- exportación de sprites MUGEN de ejemplo para matrices de 32px de alto
  ├─ fighters_64/           <- exportación de sprites MUGEN de ejemplo para matrices de 64px de alto
  ├─ fonts/                 <- fuentes de mapa de bits personalizadas
  └─ gif_indexation/        <- herramienta del lado del PC, NO necesaria en la tarjeta SD misma (ver más abajo)
```

## Índice

- [Paquetes de Luchadores Listos para Usar (`fighters_32_esp32.zip` y `fighters_64_esp32.zip`)](#paquetes-de-luchadores-listos-para-usar-fighters_32_esp32zip-y-fighters_64_esp32zip)
- [Sobre `gif_indexation/`](#sobre-gif_indexation)

---

## Paquetes de Luchadores Listos para Usar (`fighters_32_esp32.zip` y `fighters_64_esp32.zip`)
Para mantener ligero `ArcadeMatrix-sdcard.zip`, ofrecemos paquetes opcionales de sprites MUGEN preextraídos (`.fgt` + `index.txt` / `index.json`) en descarga directa — descomprímelos directamente en la raíz de tu tarjeta SD (`SD:/fighters_32/` o `SD:/fighters_64/`), sin necesidad de Python:
- **[⬇️ Descargar `fighters_32_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_32_esp32.zip)** — para paneles de **32px de alto** (`64×32`, `128×32`) y paneles verticales **TATE** (`32×128`, `64×128`) en ESP32 Estándar y ESP32-S3.
- **[⬇️ Descargar `fighters_64_esp32.zip`](https://github.com/red77290/ArcadeMatrix-Assets/releases/latest/download/fighters_64_esp32.zip)** — para paneles **64px HD** (`128×64`, `256×64`) en ESP32-S3 (con PSRAM).

## Sobre `gif_indexation/`
Esta subcarpeta es una copia de conveniencia de `tools/gif_indexation/` del repositorio
principal - los scripts que regeneran `gifs/playlists.json` después de agregar/eliminar
carpetas de GIF. **Se ejecutan en tu computadora (macOS/Linux/Windows), no en el ESP32**, así
que no necesitas estrictamente copiar esta subcarpeta en la tarjeta SD - se incluye aquí
únicamente para que tengas todo en una sola descarga sin necesidad de clonar el repositorio
completo. Consulta `gif_indexation/README_ES.md` para el uso.

---
*Para la guía de configuración completa, consulta `docs/GETTING_STARTED_ES.md` del repositorio principal.*
