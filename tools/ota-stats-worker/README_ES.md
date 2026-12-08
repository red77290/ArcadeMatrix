# Worker Proxy Unificado OTA Stats y Releases ArcadeMatrix

🇬🇧 [English](README.md) | 🇫🇷 [Français](README_FR.md) | 🇪🇸 Español

Microservicio listo para usar **Cloudflare Worker + D1 SQLite** que da servicio tanto a **ArcadeMatrix (ESP32)** (`p=esp32`) como a **ArcadeMatrix_RPI (Raspberry Pi)** (`p=rpi`).

## Índice

- [Arquitectura y privacidad por diseño](#arquitectura-y-privacidad-por-diseño)
- [Despliegue automatizado en 1 clic (GitHub Actions o CLI)](#despliegue-automatizado-en-1-clic-github-actions-o-cli)
- [Endpoints](#endpoints)
- [Ejecutar las pruebas unitarias en local](#ejecutar-las-pruebas-unitarias-en-local)

---

## Arquitectura y privacidad por diseño

- **Check-ins 100 % en el cliente WebUI**: las comprobaciones de actualización y check-ins anónimos los realiza exclusivamente el navegador (`data/index.html` / `api/www/js/app.js`) cuando el usuario abre la WebUI — nunca tareas en segundo plano en el microcontrolador ESP32.
- **Cero IP / Cero datos personales (PII)**: las cabeceras IP del cliente (`CF-Connecting-IP`, `X-Forwarded-For`, etc.) nunca se leen ni se almacenan.
- **Validación estricta RFC 4122 UUID v4**: solo se aceptan identificadores UUID v4 válidos no nulos de 36 caracteres (`/^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/i`); los UUID nulos o por defecto se rechazan.
- **Migración de versión idempotente (`UPSERT`)**: la tabla `devices` utiliza `id TEXT PRIMARY KEY`. Cuando una matriz se actualiza (p. ej. `v4.2.0` → `v4.2.1`) y su WebUI realiza una comprobación OTA, `ON CONFLICT(id) DO UPDATE` actualiza `version` y `last_seen` en su sitio sin duplicar nunca el recuento de dispositivos.
- **Caché Edge de Releases de GitHub**: actúa de proxy para las releases de `red77290/ArcadeMatrix` y `red77290/ArcadeMatrix_RPI` con una caché Cloudflare Edge de 10 minutos (`Cache-Control: public, max-age=600`), evitando los límites de tasa de la API de GitHub (`60 req/h/IP`).

---

## Despliegue automatizado en 1 clic (GitHub Actions o CLI)

**No** necesitas editar manualmente `database_id` en `wrangler.toml`: [`deploy_worker.mjs`](deploy_worker.mjs) utiliza directamente la API REST v4 de Cloudflare (sin `npm install`) para aprovisionar el almacenamiento (`arcadematrix-ota-db` D1 cuando se concede `D1: Edit`, o el Durable Object SQLite integrado `TelemetryStore` con el permiso estándar `Workers Scripts: Edit`), registrar la ruta `workers.dev`, configurar el cron nocturno y desplegar el Worker.

### Opción A — GitHub Actions (Recomendado)
1. En `red77290/ArcadeMatrix`, ve a **Settings → Secrets and variables → Actions**.
2. Añade `CLOUDFLARE_API_TOKEN` (token API de Cloudflare **«Edit Cloudflare Workers»** con **Account → Workers Scripts → Edit**, más opcionalmente **Account → D1 → Edit**).
3. Ejecuta **Actions → Deploy OTA Stats Cloudflare Worker → Run workflow** (también se ejecuta automáticamente en pushes a `main` que modifiquen `tools/ota-stats-worker/`).

### Opción B — Un solo comando local
```bash
CLOUDFLARE_API_TOKEN="<tu-token>" node tools/ota-stats-worker/deploy_worker.mjs
```

### Constante de URL canónica del Worker
El endpoint canónico preconfigurado en `ArcadeMatrix` (WebClient ESP32 y Portal) y `ArcadeMatrix_RPI` (WebClient RPi, API OTA y Portal) es:
```text
https://arcadematrix-ota-stats.red77290.workers.dev
```
Si tu subdominio de Cloudflare Workers `*.workers.dev` es diferente, actualiza `WORKER_URL` en `src/index.js` y las constantes `OTA_STATS_WORKER_URL` / `OTA_WORKER_URL` correspondientes en los portales y WebUIs.

---

## Endpoints

### 1. `GET /v1/ota/releases`
Utilizado por las matrices ESP32 y Raspberry Pi al comprobar actualizaciones OTA:
```text
GET /v1/ota/releases?p=esp32|rpi&id=<uuid-v4>&v=<version>&hw=<hw>&os=<os>&res=<WxH>
```
- Registra/actualiza de forma asíncrona el check-in anónimo del dispositivo en D1 (`ctx.waitUntil`) y actualiza la instantánea `daily_history` del día.
- Devuelve el array JSON original de GitHub Releases con `Access-Control-Allow-Origin: *`.

### 2. `GET /v1/stats`
Utilizado por los portales GitHub Pages de ESP32 y Raspberry Pi (pestaña `#stats`):
```text
GET /v1/stats?p=esp32|rpi
```
Devuelve el JSON agregado en tiempo real (`kpis`, `versions`, `hardware`, `hw_by_version`, `os_arch`, `resolutions`, `hw_by_res`, `activity`, `new_devices_daily`, `daily_history`, `github_releases`, `github_hw_downloads`) con `Cache-Control: no-store` (mientras que las releases de GitHub siguen cacheadas 10 minutos en Cloudflare Edge).

---

## Ejecutar las pruebas unitarias en local

Ejecuta la suite de pruebas autónoma de Node.js (validación UUID v4, migración D1 `UPSERT` `v3.0.0` -> `v3.0.1` sin duplicados y agregación `/v1/stats`):
```bash
node tools/ota-stats-worker/test_worker.mjs
```
