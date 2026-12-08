# Worker Proxy Unifié OTA Stats & Releases ArcadeMatrix

🇬🇧 [English](README.md) | 🇫🇷 Français | 🇪🇸 [Español](README_ES.md)

Microservice clé en main **Cloudflare Worker + D1 SQLite** desservant à la fois **ArcadeMatrix (ESP32)** (`p=esp32`) et **ArcadeMatrix_RPI (Raspberry Pi)** (`p=rpi`).

## Sommaire

- [Architecture et confidentialité dès la conception](#architecture-et-confidentialité-dès-la-conception)
- [Déploiement automatisé en 1 clic (GitHub Actions ou CLI)](#déploiement-automatisé-en-1-clic-github-actions-ou-cli)
- [Endpoints](#endpoints)
- [Exécuter les tests unitaires en local](#exécuter-les-tests-unitaires-en-local)

---

## Architecture et confidentialité dès la conception

- **Check-ins 100 % côté client WebUI** : les vérifications de mise à jour et check-ins anonymes sont effectués exclusivement par le navigateur (`data/index.html` / `api/www/js/app.js`) lorsque l'utilisateur ouvre la WebUI — jamais par une tâche de fond sur le microcontrôleur ESP32.
- **Zéro IP / Zéro donnée personnelle (PII)** : les en-têtes IP client (`CF-Connecting-IP`, `X-Forwarded-For`, etc.) ne sont jamais lus ni stockés.
- **Validation stricte RFC 4122 UUID v4** : seuls les identifiants UUID v4 valides non nuls de 36 caractères (`/^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/i`) sont acceptés ; les UUID nuls ou par défaut sont rejetés.
- **Migration de version idempotente (`UPSERT`)** : la table `devices` utilise `id TEXT PRIMARY KEY`. Lorsqu'une matrice se met à jour (ex. `v4.2.0` → `v4.2.1`) et que sa WebUI effectue une vérification OTA, `ON CONFLICT(id) DO UPDATE` met à jour `version` et `last_seen` sur place sans jamais dupliquer le compteur d'appareils.
- **Cache Edge des Releases GitHub** : relaie les releases `red77290/ArcadeMatrix` et `red77290/ArcadeMatrix_RPI` avec un cache Cloudflare Edge de 10 minutes (`Cache-Control: public, max-age=600`), évitant les limites de débit de l'API GitHub (`60 req/h/IP`).

---

## Déploiement automatisé en 1 clic (GitHub Actions ou CLI)

Vous n'avez **pas** besoin d'éditer manuellement `database_id` dans `wrangler.toml` : [`deploy_worker.mjs`](deploy_worker.mjs) appelle directement l'API REST Cloudflare v4 (zéro `npm install` requis) pour provisionner le stockage (`arcadematrix-ota-db` D1 si `D1: Edit` est accordé, ou le Durable Object SQLite embarqué `TelemetryStore` avec la permission standard `Workers Scripts: Edit`), enregistrer la route `workers.dev`, configurer le cron nocturne et déployer le Worker.

### Option A — GitHub Actions (Recommandé)
1. Dans `red77290/ArcadeMatrix`, allez dans **Settings → Secrets and variables → Actions**.
2. Ajoutez `CLOUDFLARE_API_TOKEN` (jeton API Cloudflare **« Edit Cloudflare Workers »** avec **Account → Workers Scripts → Edit**, plus optionnellement **Account → D1 → Edit**).
3. Déclenchez **Actions → Deploy OTA Stats Cloudflare Worker → Run workflow** (s'exécute également automatiquement sur les push vers `main` touchant `tools/ota-stats-worker/`).

### Option B — Une seule commande locale
```bash
CLOUDFLARE_API_TOKEN="<votre-token>" node tools/ota-stats-worker/deploy_worker.mjs
```

### Constante URL canonique du Worker
L'endpoint canonique préconfiguré dans `ArcadeMatrix` (WebClient ESP32 & Portail) et `ArcadeMatrix_RPI` (WebClient RPi, API OTA & Portail) est :
```text
https://arcadematrix-ota-stats.red77290.workers.dev
```
Si votre sous-domaine Cloudflare Workers `*.workers.dev` diffère, mettez à jour `WORKER_URL` dans `src/index.js` ainsi que les constantes `OTA_STATS_WORKER_URL` / `OTA_WORKER_URL` correspondantes dans les portails et WebUIs.

---

## Endpoints

### 1. `GET /v1/ota/releases`
Utilisé par les matrices ESP32 et Raspberry Pi lors de la vérification des mises à jour OTA :
```text
GET /v1/ota/releases?p=esp32|rpi&id=<uuid-v4>&v=<version>&hw=<hw>&os=<os>&res=<WxH>
```
- Enregistre/met à jour de manière asynchrone le check-in anonyme de l'appareil dans D1 (`ctx.waitUntil`) et actualise le cliché `daily_history` du jour.
- Renvoie le tableau JSON amont GitHub Releases avec `Access-Control-Allow-Origin: *`.

### 2. `GET /v1/stats`
Utilisé par les portails GitHub Pages ESP32 et Raspberry Pi (onglet `#stats`) :
```text
GET /v1/stats?p=esp32|rpi
```
Renvoie le JSON agrégé en temps réel (`kpis`, `versions`, `hardware`, `hw_by_version`, `os_arch`, `resolutions`, `hw_by_res`, `activity`, `new_devices_daily`, `daily_history`, `github_releases`, `github_hw_downloads`) avec `Cache-Control: no-store` (tandis que les releases GitHub restent en cache 10 minutes sur le Cloudflare Edge).

---

## Exécuter les tests unitaires en local

Exécutez la suite de tests autonome Node.js (validation UUID v4, migration D1 `UPSERT` `v3.0.0` -> `v3.0.1` sans doublon, et agrégation `/v1/stats`) :
```bash
node tools/ota-stats-worker/test_worker.mjs
```
