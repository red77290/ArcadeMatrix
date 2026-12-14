#include "WebServerAPI.h"
#include "../engines/WeatherEngine.h"
#include "../core/SdSpace.h"
#include "../core/CpuLoad.h"
#include "../engines/FighterEngine.h"
#include "../core/RenderStats.h"
#include <core/EngineRegistry.h>
#include <ArduinoJson.h>
#include <memory>
#include "../core/SDUtils.h"
#include <functional>
#include <Update.h>
#include <nvs.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <HTTPClient.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <ESPmDNS.h>
#include "../core/MatrixEngine.h"
#include "../engines/GifEngine.h"
#include "../engines/FrontendSyncEngine.h"
#include "../core/RotationManager.h"
#include "WebUI.h"
#include "../core/Globals.h"
#include "../core/Logger.h"
#include "../core/MemTrace.h"
#include "../core/BuildInfo.h"
#include "../core/ConfigSanitizer.h"
#include "../engines/EngineRegistrar.h"
#include "../core/AudioHub.h"
#include "../services/WebRadioService.h"
#include "../services/BluetoothAudioService.h"
#include "../services/DLNAService.h"
#include "../core/DisplayOrientationManager.h"
#include "../hal/GyroHAL.h"
#include "../hal/BoardProfile.h"
#include <atomic>
#include "../core/SdLockGuard.h"
#include "../core/NetworkBudget.h"
#include "../core/net/ShowcaseDiscovery.h"
#include "../core/AppRuntime.h"
#include "../engines/WebUiSyncEngine.h"
#include "SignApiRoutes.h"
#include <fcntl.h>
#include <errno.h>
#include <lwip/inet.h>
#include <lwip/sockets.h>
#ifdef INADDR_NONE
#undef INADDR_NONE
#endif

#if defined(HARDWARE_PROFILE_ESP32_DEV)
// Core 0 HTTP control plane only: optimize 4,400+ lines of ArduinoJson/route lambdas for Flash size
// while preserving -O2 on Core 1 60 FPS HUB75 DMA rendering TUs.
#pragma GCC optimize("Os")
#endif

extern ConfigLoader config;

static const char* getOrCreateInstallUuid() {
    static char s_installUuid[40] = "";
    if (s_installUuid[0] != '\0') {
        return s_installUuid;
    }
#if defined(ESP32) && !defined(UNIT_TEST)
    nvs_handle_t h = 0;
    if (nvs_open("arcadematrix", NVS_READWRITE, &h) == ESP_OK) {
        size_t len = sizeof(s_installUuid);
        const bool missingOrInvalid =
            (nvs_get_str(h, "inst_id", s_installUuid, &len) != ESP_OK) ||
            (strlen(s_installUuid) != 36U) ||
            (strcmp(s_installUuid, "00000000-0000-4000-8000-000000000000") == 0);
        if (missingOrInvalid) {
            uint8_t b[16];
            esp_fill_random(b, sizeof(b));
            b[6] = static_cast<uint8_t>((b[6] & 0x0FU) | 0x40U);
            b[8] = static_cast<uint8_t>((b[8] & 0x3FU) | 0x80U);
            snprintf(
                s_installUuid,
                sizeof(s_installUuid),
                "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
                b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]
            );
            nvs_set_str(h, "inst_id", s_installUuid);
            nvs_commit(h);
        }
        nvs_close(h);
    }
#endif
    return s_installUuid;
}

static inline size_t freeInternal8BitHeap() {
#if defined(ESP32)
    return heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    return ESP.getFreeHeap();
#endif
}

static inline size_t largestInternal8BitBlock() {
#if defined(ESP32)
    return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    return ESP.getMaxAllocHeap();
#endif
}

static bool deferForWebUiSyncIfLowHeap(AsyncWebServerRequest* request, size_t minLargest8, size_t minFree8) {
#if defined(ESP32)
    if (!hardwareHAL.capabilities().hasPsram) {
        if (WebUiSyncEngine::isRequested() || WebUiSyncEngine::isReadyForServing()) {
            app.requestWebUiSyncWindow(WebUiSyncEngine::kBootstrapTailWindowMs);
            NetworkBudget::markBulkTransferActive(WebUiSyncEngine::kBootstrapTailWindowMs);
        }
        size_t free8 = freeInternal8BitHeap();
        size_t largest8 = largestInternal8BitBlock();
        if (largest8 < minLargest8 || free8 < minFree8) {
            app.requestWebUiSyncWindow(WebUiSyncEngine::kLowHeapDeferralWindowMs);
            NetworkBudget::markBulkTransferActive(WebUiSyncEngine::kLowHeapDeferralWindowMs);
            LOGI("WebServer", "Deferring %s to engage WEBUI_SYNC (free8=%u, largest8=%u, needFree=%u, needLargest=%u)",
                 request ? request->url().c_str() : "request",
                 (unsigned)free8, (unsigned)largest8, (unsigned)minFree8, (unsigned)minLargest8);
            if (request) {
                request->send(503);
            }
            return true;
        }
    }
#else
    (void)request;
    (void)minLargest8;
    (void)minFree8;
#endif
    return false;
}

static void recordPeerCandidateFromRequest(AsyncWebServerRequest* request) {
    if (request && request->client()) {
        IPAddress peerIp = request->client()->remoteIP();
        if (peerIp != IPAddress(0, 0, 0, 0) && peerIp != INADDR_NONE) {
            char peerStr[20];
            snprintf(peerStr, sizeof(peerStr), "%u.%u.%u.%u", peerIp[0], peerIp[1], peerIp[2], peerIp[3]);
            net::ShowcaseDiscovery::recordCandidateIpStr(peerStr);
        }
    }
}

// A config change is applied in memory first and then written to the card. When the write fails (the
// card is busy with a rescan or upload, or the write itself fails) the change would silently vanish at
// the next reboot, so every handler that saves reports that with a 503 instead of a plain success.
static void sendConfigSaveFailed(AsyncWebServerRequest* request) {
    request->send(503, "application/json",
        "{\"success\":false,\"sd_saved\":false,\"error\":\"Change applied but could not be written to the SD card (busy or write failed). It will be lost at reboot - retry in a moment.\"}");
}

extern RotationManager* rotationManager;
extern GifEngine* gifEngine;

// In-RAM cache for /api/playlists. Enumerating the GIF folders costs many SD round-trips; doing it
// on every request keeps sdMutex held on the AsyncTCP task and stalls the whole HTTP server, which
// is what made the WebUI Display tab take tens of seconds on first connection.
// Index 0 = combined, 1 = yoko, 2 = tate. GIF folders are managed out of band (SD card swap, host
// copy), so the cache self-expires after a TTL and can be bypassed explicitly with ?refresh=1.
static const uint32_t PLAYLIST_CACHE_TTL_MS = 30000;
static String s_playlistCache[3];
static uint32_t s_playlistCacheStamp[3] = { 0, 0, 0 };
static bool s_playlistCacheValid[3] = { false, false, false };

static void invalidatePlaylistCache() {
    for (int i = 0; i < 3; ++i) {
        s_playlistCache[i] = String();
        s_playlistCacheStamp[i] = 0;
        s_playlistCacheValid[i] = false;
    }
}


static void appendJsonString(String& out, const char* str) {
    out += '\"';
    if (str) {
        for (const char* p = str; *p; ++p) {
            switch (*p) {
                case '\"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (static_cast<uint8_t>(*p) < 0x20) {
                        char buf[8];
                        snprintf(buf, sizeof(buf), "\\u%04x", (uint8_t)*p);
                        out += buf;
                    } else {
                        out += *p;
                    }
                    break;
            }
        }
    }
    out += '\"';
}

static void serializeEngineDescriptor(const EngineDescriptor& desc, String& out, bool includeSchema = true) {
    out.reserve(out.length() + (includeSchema ? 2048 : 640));

    ConfigSnapshotGuard guard = config.acquireSnapshot();
    const char* targetPipeline = guard.get().matrix.render_pipeline.c_str();
    auto verdict = EngineRegistrar::evaluateCompatibility(desc, targetPipeline, EvaluationMode::ReferenceCapability);

    out += "{\"metadata\":{";
    out += "\"id\":"; appendJsonString(out, desc.metadata.id);
    out += ",\"name\":"; appendJsonString(out, desc.metadata.name);
    out += ",\"category\":"; appendJsonString(out, desc.metadata.category);
    out += ",\"version\":"; appendJsonString(out, desc.metadata.version);
    out += "},\"capabilities\":{";
    out += "\"supports_128x32\":"; out += (desc.capabilities.supports_128x32 ? "true" : "false");
    out += ",\"supports_256x64\":"; out += (desc.capabilities.supports_256x64 ? "true" : "false");
    out += ",\"realtime\":"; out += (desc.capabilities.realtime ? "true" : "false");
    out += ",\"interruptible\":"; out += (desc.capabilities.interruptible ? "true" : "false");
    out += ",\"selfPaced\":"; out += (desc.capabilities.selfPaced ? "true" : "false");
    out += "},\"requirements\":{";
    out += "\"needs_psram\":"; out += (desc.requirements.needsPsram ? "true" : "false");
    out += ",\"needs_audio\":"; out += (desc.requirements.needsAudio ? "true" : "false");
    out += ",\"needs_temp_sensor\":"; out += (desc.requirements.needsTempSensor ? "true" : "false");
    out += ",\"needs_gyroscope\":"; out += (desc.requirements.needsGyroscope ? "true" : "false");
    out += ",\"needs_network\":"; out += (desc.requirements.needsNetwork ? "true" : "false");
    out += ",\"needs_sd\":"; out += (desc.requirements.needsSd ? "true" : "false");
    out += ",\"needs_tls\":"; out += (desc.requirements.needsTls ? "true" : "false");
    out += ",\"target_fps\":"; out += String(desc.requirements.targetFps);
    out += "},\"available\":"; out += (verdict.compatible() ? "true" : "false");
    if (!verdict.compatible()) {
        out += ",\"reason\":"; appendJsonString(out, verdict.reasonText);
    }
    out += ",\"capability_generation\":"; out += String(CompatibilityEvaluator::getHardwareCapabilityGeneration());
    out += ",\"compatibility\":{";
    out += "\"status\":"; appendJsonString(out, CompatibilityEvaluator::statusToString(verdict.status));
    out += ",\"compatible\":"; out += (verdict.compatible() ? "true" : "false");
    out += ",\"degraded\":"; out += (verdict.degraded() ? "true" : "false");
    out += ",\"primary_reason\":"; out += String(static_cast<int>(verdict.primaryReason));
    out += ",\"reason_text\":"; appendJsonString(out, verdict.reasonText);
    out += ",\"issue_flags\":"; out += String(verdict.issueFlags);
    out += ",\"strategy\":"; appendJsonString(out, CompatibilityEvaluator::strategyToString(verdict.strategy));
    out += ",\"storage\":"; appendJsonString(out, CompatibilityEvaluator::storageToString(verdict.storage));
    out += ",\"target_fps\":"; out += String(verdict.targetFps);
    out += ",\"estimated_fps\":"; out += String(verdict.estimatedPresentationFps);
    out += ",\"validated_fps\":"; out += String(verdict.validatedFps);
    out += ",\"empirically_validated\":"; out += (verdict.empiricallyValidated ? "true" : "false");
    out += ",\"memory\":{";
    out += "\"internal_required\":"; out += String(verdict.internalRequiredBytes);
    out += ",\"internal_available\":"; out += String(verdict.internalAvailableBytes);
    out += ",\"internal_headroom\":"; out += String(verdict.internalHeadroomBytes);
    out += ",\"largest_required_block\":"; out += String(verdict.largestRequiredBlockBytes);
    out += ",\"largest_available_block\":"; out += String(verdict.largestAvailableBlockBytes);
    out += ",\"psram_required\":"; out += String(verdict.psramRequiredBytes);
    out += ",\"psram_available\":"; out += String(verdict.psramAvailableBytes);
    out += "}}";

    out += ",\"schema_url\":\"/api/engines?id=";
    out += desc.metadata.id;
    out += "\"";

    if (!includeSchema) {
        out += ",\"schema\":[]}";
        return;
    }

    out += ",\"schema\":[";
    bool firstField = true;
    for (const auto& field : desc.schema.fields) {
        if (!firstField) out += ',';
        firstField = false;
        out += "{\"id\":"; appendJsonString(out, field.id);
        out += ",\"field_type\":"; out += String(static_cast<int>(field.type));
        out += ",\"label\":"; appendJsonString(out, field.label);
        out += ",\"description\":"; appendJsonString(out, field.description);
        out += ",\"default_value\":"; appendJsonString(out, field.default_value);
        if (strlen(field.options) > 0) {
            out += ",\"options\":"; appendJsonString(out, field.options);
        }
        if (strlen(field.options_endpoint) > 0) {
            out += ",\"options_endpoint\":"; appendJsonString(out, field.options_endpoint);
        }
        if (field.multiple) {
            out += ",\"multiple\":true";
        }
        if (strlen(field.visible_when) > 0) {
            out += ",\"visible_when\":"; appendJsonString(out, field.visible_when);
        }
        if (strlen(field.min_val) > 0) {
            out += ",\"min_val\":"; appendJsonString(out, field.min_val);
        }
        if (strlen(field.max_val) > 0) {
            out += ",\"max_val\":"; appendJsonString(out, field.max_val);
        }
        if (strlen(field.step) > 0) {
            out += ",\"step\":"; appendJsonString(out, field.step);
        }
        out += '}';
    }
    out += "]}";
}


// Helper class to stream large files from SdFat to ESPAsyncWebServer
class AsyncSdFatResponse : public AsyncAbstractResponse {
private:
    FsFile _content;
public:
    AsyncSdFatResponse(const String& path, const String& contentType) {
        _code = 200;
        if (xSemaphoreTake(sdMutex, portMAX_DELAY)) {
            _content = sd.open(path.c_str(), FILE_OPEN_READ);
            if (_content) _contentLength = _content.size();
            else _contentLength = 0;
            xSemaphoreGive(sdMutex);
        } else {
            _contentLength = 0;
        }
        _contentType = contentType;
    }
    ~AsyncSdFatResponse() {
        if (xSemaphoreTake(sdMutex, portMAX_DELAY)) {
            if(_content) _content.close();
            xSemaphoreGive(sdMutex);
        }
    }
    size_t _fillBuffer(uint8_t *buf, size_t maxLen) override {
        size_t bytesRead = 0;
        if (xSemaphoreTake(sdMutex, portMAX_DELAY)) {
            if (_content && _content.available()) {
                // SdSpiConfig and DMA SPI transfers expect 32-bit aligned memory located in internal RAM.
                // The buffer passed by ESPAsyncWebServer (`buf`) is sometimes allocated dynamically by AsyncTCP
                // on PSRAM or non-word-aligned boundaries, causing SdFat SPI read to crash with a LoadProhibited/StoreProhibited panic.
                // We bounce reads through a dedicated word-aligned heap buffer if direct DMA isn't guaranteed.
                uint8_t* bounceBuf = (uint8_t*)heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
                if (bounceBuf) {
                    size_t toRead = (maxLen > 4096) ? 4096 : maxLen;
                    size_t offset = 0;
                    while (toRead > 0) {
                        size_t chunk = (toRead > 512) ? 512 : toRead;
                        size_t r = _content.read(bounceBuf, chunk);
                        if (r > 0) memcpy(buf + offset, bounceBuf, r);
                        if (r == 0) break;
                        offset += r;
                        toRead -= r;
                        bytesRead += r;
                    }
                    heap_caps_free(bounceBuf);
                } else {
                    // Fallback if DMA memory is completely exhausted (might crash, but at least we tried)
                    bytesRead = _content.read(buf, maxLen);
                }
            }
            xSemaphoreGive(sdMutex);
        }
        return bytesRead;
    }
};



WebServerAPI::WebServerAPI(uint16_t port, MessageEngine* msgEngine) : server(port), msg(msgEngine) {}

void WebServerAPI::setMarqueeEngine(MarqueeEngine* engine) {
    marquee = engine;
}

void WebServerAPI::setVisualizerEngine(VisualizerEngine* engine) {
    visualizer = engine;
}

void WebServerAPI::preinitRoutes() {
    setupRoutes();
}


extern String getPosixTimezone(String tz);

// ---- GIF library: background full reindex -----------------------------------------------------------
// A full directory walk of a large library (10k+ files) takes minutes on the S3's SD_MMC bus; doing it inside an
// HTTP handler starves the async TCP task and trips the watchdog. The walk therefore runs in its own low-priority
// task on core 0, one folder per sdMutex hold, while the rotation is suspended and the panel shows a notice.
namespace {
// Which GIF library a request targets. The engine keeps the two orientations in separate roots
// (GifEngine selects /gifs_tate in vertical mode), so the management API has to do the same.
String gifOrientationOf(AsyncWebServerRequest* request) {
    String o = request->hasParam("orientation") ? request->getParam("orientation")->value() : String();
    o.trim(); o.toLowerCase();
    return o == "tate" ? String("tate") : String("yoko");   // anything unrecognised stays horizontal
}
String gifRootFor(const String& orientation) {
    return orientation == "tate" ? String("/gifs_tate") : String("/gifs");
}
String gifRootOf(AsyncWebServerRequest* request) { return gifRootFor(gifOrientationOf(request)); }

// Both library roots, in the order the UI shows them; the rescan walks every one of them.
const char* const GIF_ROOTS[] = { "/gifs", "/gifs_tate" };
const size_t GIF_ROOT_COUNT = sizeof(GIF_ROOTS) / sizeof(GIF_ROOTS[0]);

struct GifReindexState {
    // Claimed with compare_exchange_strong: the reindex worker runs pinned to core 0 while the
    // handlers run on the async TCP task, so a plain check-then-set can let two rescans overlap.
    std::atomic<bool> running{false};
    volatile int total = 0;
    volatile int done = 0;
    volatile long files = 0;      // directory entries seen so far (updated by the folder walk)
    volatile long expected = 0;   // files listed in playlists.json at start (for the ETA)
    volatile bool cancel = false;
    unsigned long lastMsgMs = 0;
    String current;
    String lastResult;          // "ok: N folders" / "error: ..."
    unsigned long startedMs = 0, finishedMs = 0;
};
GifReindexState g_gifReindex;
MessageEngine* g_gifMsg = nullptr;
std::function<int(const String&, const String&)> g_gifWriteFolderIndex;   // bound in begin()
std::function<String(const String&)> g_gifBuildPlaylistsFromIndexes;      // bound in begin()
std::function<bool(const String&)> g_gifIsMacJunk;                          // bound in begin()
std::function<String(const String&)> g_gifReadPlaylistsJson;                // bound in begin()

void gifReindexEnterMaintenance() {
    if (gifEngine) gifEngine->stop();
    if (rotationManager) rotationManager->setSuspended(true);
    if (g_gifMsg) {
        MessageConfig m; m.text = "Reindexing GIF library..."; m.offsetY = -8; m.color = 0x07FF; m.size = 1; m.direction = "rtl"; m.speed = 50; m.timeoutSeconds = 7200;
        g_gifMsg->queueMessage(m);
    }
}
String gifReindexEta() {
    unsigned long el = millis() - g_gifReindex.startedMs;
    if (g_gifReindex.expected <= 0 || g_gifReindex.files < 50 || el < 5000) return String();
    float rate = (float)g_gifReindex.files / (el / 1000.0f);                 // files per second so far
    long remaining = g_gifReindex.expected - g_gifReindex.files; if (remaining < 0) remaining = 0;
    long secs = rate > 0.01f ? (long)(remaining / rate) : 0;
    char buf[24]; snprintf(buf, sizeof(buf), "~%ld:%02ld left", secs / 60, secs % 60);
    return String(buf);
}
void gifReindexShowProgress() {
    if (!g_gifMsg) return;
    g_gifReindex.lastMsgMs = millis();
    MessageConfig m;
    String eta = gifReindexEta();
    m.text = "Indexing " + String(g_gifReindex.done) + "/" + String(g_gifReindex.total) + " folders - " + String((long)g_gifReindex.files) +
             (g_gifReindex.expected > 0 ? "/" + String((long)g_gifReindex.expected) : String()) + " files" + (eta.length() ? " - " + eta : String());
    m.offsetY = -8;   // one text line above centre, per Erik
    m.color = 0x07FF; m.size = 1; m.direction = "rtl"; m.speed = 50; m.timeoutSeconds = 7200;
    g_gifMsg->queueMessage(m);
}
void gifReindexLeaveMaintenance() {
    SdSpace::requestRefresh();
    if (g_gifMsg) g_gifMsg->deactivate();
    if (rotationManager) rotationManager->setSuspended(false);
}

void gifReindexTask(void*) {
    // Both orientations are rebuilt: vertical orientation keeps its playlists under /gifs_tate, and a
    // rescan that only walked /gifs would leave those index.txt files stale for ever.
    std::vector<std::pair<String, String>> work;   // (root, folder)
    for (size_t r = 0; r < GIF_ROOT_COUNT; ++r) {
        const String root = GIF_ROOTS[r];
        SdLockGuard guard(pdMS_TO_TICKS(15000));   // one coarse hold per root: exists() + full directory scan
        if (guard) {
            FsFile dir = sd.exists(root.c_str()) ? sd.open(root.c_str(), FILE_OPEN_READ) : FsFile();
            if (dir && isDirectory(dir)) {
                FsFile f;
                while (getNextFile(dir, f)) {
                    if (!isDirectory(f)) continue;
                    String name = getFileName(f); int ls = name.lastIndexOf('/'); if (ls >= 0) name = name.substring(ls + 1);
                    if (g_gifIsMacJunk && g_gifIsMacJunk(name)) continue;
                    work.push_back({ root, name });
                }
                dir.close();
            }
        }
    }
    g_gifReindex.total = (int)work.size();
    if (g_gifReadPlaylistsJson) {
        long sum = 0;
        for (size_t r = 0; r < GIF_ROOT_COUNT; ++r) {
            const String root = GIF_ROOTS[r];
            String pl;
            {
                SdLockGuard guard(pdMS_TO_TICKS(5000));
                if (!guard) continue;
                pl = sd.exists(root.c_str()) ? g_gifReadPlaylistsJson(root) : String();
            }
            if (!pl.length()) continue;
            SpiRamJsonDocument doc(pl.length() * 2 + 1024);   // transient parse buffer belongs in PSRAM (Golden Rule #14)
            if (deserializeJson(doc, pl) == DeserializationError::Ok && doc.is<JsonObject>()) {
                for (JsonPair kv : doc.as<JsonObject>()) sum += kv.value()["count"] | 0;
            }
        }
        g_gifReindex.expected = sum;
    }
    for (auto& item : work) {
        if (g_gifReindex.cancel) break;
        g_gifReindex.current = item.second;
        gifReindexShowProgress();
        {
            SdLockGuard guard(pdMS_TO_TICKS(30000));
            if (guard && g_gifWriteFolderIndex) g_gifWriteFolderIndex(item.first, item.second);
        }
        g_gifReindex.done = g_gifReindex.done + 1;
        vTaskDelay(pdMS_TO_TICKS(20));   // let the web server breathe between folders
    }
    {
        SdLockGuard guard(pdMS_TO_TICKS(15000));
        if (guard) {
            for (size_t r = 0; r < GIF_ROOT_COUNT; ++r) {
                if (sd.exists(GIF_ROOTS[r]) && g_gifBuildPlaylistsFromIndexes) g_gifBuildPlaylistsFromIndexes(GIF_ROOTS[r]);
            }
        }
    }
    invalidatePlaylistCache();
    g_gifReindex.lastResult = g_gifReindex.cancel ? ("cancelled after " + String(g_gifReindex.done) + "/" + String(g_gifReindex.total) + " folders") : ("ok: " + String(g_gifReindex.total) + " folders, " + String((long)g_gifReindex.files) + " files");
    g_gifReindex.current = "";
    g_gifReindex.finishedMs = millis();
    gifReindexLeaveMaintenance();
    g_gifReindex.running = false;
    vTaskDelete(nullptr);
}
} // namespace

void WebServerAPI::setMessageEngine(MessageEngine* engine) {
    msg = engine;
    g_gifMsg = engine;
}

void WebServerAPI::begin() {
    g_gifMsg = msg;
    if (m_started) {
        return;
    }
    m_started = true;
    setupRoutes();
    
    // Default headers for CORS
    DefaultHeaders::Instance().addHeader("Access-Control-Allow-Origin", "*");
    DefaultHeaders::Instance().addHeader("Access-Control-Allow-Methods", "GET, POST, PUT, DELETE, OPTIONS");
    DefaultHeaders::Instance().addHeader("Access-Control-Allow-Headers", "Content-Type, X-API-Token, Authorization");

    // Static favicon handling (204 / lightweight SVG) to eliminate 404 handler overhead on browser requests
    server.on("/favicon.ico", HTTP_GET, [](AsyncWebServerRequest *request) {
        request->send(204);
    });
    server.on("/favicon.svg", HTTP_GET, [](AsyncWebServerRequest *request) {
        AsyncWebServerResponse* r = request->beginResponse(200, "image/svg+xml", "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'><rect width='16' height='16' fill='#00e5ff'/></svg>");
        r->addHeader("Cache-Control", "public, max-age=86400");
        request->send(r);
    });

    // Serve the Web UI directly from Firmware Flash (PROGMEM)
    // Compressed with gzip to save ~190KB flash and prevent LwIP TCP buffer exhaustion.
    // The ETag is content-derived (see scripts/build_webui.py): a commit-derived tag would not
    // change when data/index.html is edited without committing, leaving stale UI in the browser.
    auto serveWebUi = [](AsyncWebServerRequest *request) {
        recordPeerCandidateFromRequest(request);

        // Fast-path conditional refresh FIRST: 304 Not Modified sends 0 payload bytes and never
        // interrupts active DMD playback with WEBUI_SYNC on cached browser reloads.
        bool etagMatched = false;
        if (request->hasHeader("If-None-Match")) {
            const AsyncWebHeader* h = request->getHeader("If-None-Match");
            if (h && (h->value().equals(WebUI_html_etag) || h->value().indexOf(WebUI_html_etag) >= 0)) {
                etagMatched = true;
            }
        }
        if (etagMatched) {
            request->send(304);
            return;
        }

        const size_t free8 = freeInternal8BitHeap();
        const size_t largest8 = largestInternal8BitBlock();
        LOGI("WebServer", "Serving WebUI to %s (Free8Bit: %u, MaxAlloc8Bit: %u)",
             request->client() ? request->client()->remoteIP().toString().c_str() : "unknown",
             (unsigned)free8,
             (unsigned)largest8);

#if defined(ESP32)
        // On classic ESP32 without PSRAM (esp32dev), every cold 200 OK single-page WebUI load
        // unconditionally engages DisplaySourceId::WEBUI_SYNC to evict the active rotation while
        // transferring the compressed SPA; subsequent 304 reloads and /api/* calls run normally.
        const bool hasPsram = hardwareHAL.capabilities().hasPsram;
        const bool syncActive = WebUiSyncEngine::isRequested() || WebUiSyncEngine::isReadyForServing();
        if (WebUiSyncEngine::needsColdSpaStaging(hasPsram, /*etagMatched=*/false, syncActive, free8, largest8)) {
            if (app.canEngageWebUiSync() && !WebUiSyncEngine::isReadyForServing()) {
                app.requestWebUiSyncWindow(WebUiSyncEngine::kStagingWindowMs);
                NetworkBudget::markBulkTransferActive(WebUiSyncEngine::kStagingWindowMs);
                if (free8 < 4096U || largest8 < 2048U) {
                    AsyncWebServerResponse* r = request->beginResponse(503);
                    if (r) {
                        r->addHeader("Refresh", "1");
                        request->send(r);
                    } else {
                        request->send(503);
                    }
                    return;
                }
                static const char kWebUiStagingHtml[] PROGMEM =
                    "<!doctype html><html><head><meta charset='utf-8'>"
                    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
                    "<title>ArcadeMatrix</title>"
                    "<style>html,body{margin:0;height:100%;background:#0b0e14;display:flex;align-items:center;justify-content:center}"
                    ".s{width:28px;height:28px;border:3px solid #1e293b;border-top-color:#00e5ff;border-radius:50%;animation:r .7s linear infinite}"
                    "@keyframes r{to{transform:rotate(360deg)}}</style>"
                    "<script>setTimeout(function(){location.replace(location.href)},250)</script>"
                    "</head><body><div class='s'></div></body></html>";
                AsyncWebServerResponse* staging = request->beginResponse(200, "text/html; charset=utf-8", kWebUiStagingHtml);
                staging->addHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
                request->send(staging);
                return;
            }
            app.requestWebUiSyncWindow(WebUiSyncEngine::kColdLoadWindowMs);
            NetworkBudget::markBulkTransferActive(WebUiSyncEngine::kColdLoadWindowMs);
        }

        if (largestInternal8BitBlock() < 6144U || freeInternal8BitHeap() < 8192U) {
            LOGW("WebServer", "Serving WebUI deferred: insufficient contiguous 8-bit DRAM (%u / %u bytes)",
                 (unsigned)largestInternal8BitBlock(), (unsigned)freeInternal8BitHeap());
            request->send(503);
            return;
        }

        // Memory-constrained platforms without PSRAM (classic ESP32 / esp32dev):
        // When serving the heavy compressed SPA bundle while internal DRAM is below TLS watermark,
        // mark heavy transfer active to temporarily protect display pipeline and pause concurrent TLS bursts.
        if (!hasPsram) {
            uint32_t largest = largestInternal8BitBlock();
            if (largest < NetworkBudget::TLS_MIN_COMBINED_BLOCK) {
                NetworkBudget::markBulkTransferActive(WebUiSyncEngine::kColdLoadWindowMs);
            }
        }
#endif

        AsyncWebServerResponse* response = request->beginResponse(200, "text/html; charset=utf-8", WebUI_html, WebUI_html_len);
        response->addHeader("Content-Encoding", "gzip");
        response->addHeader("Content-Disposition", "inline");
        response->addHeader("ETag", String("\"") + WebUI_html_etag + "\"");
        response->addHeader("Cache-Control", "no-cache");
        request->send(response);
    };
    server.on("/", HTTP_GET, serveWebUi);
    server.on("/index.html", HTTP_GET, serveWebUi);

#if defined(MEM_TRACE) && MEM_TRACE
    server.addMiddleware([](AsyncWebServerRequest* request, ArMiddlewareNext next) {
        MemTrace::requestBegin(request->methodToString(), request->url().c_str(), request->contentLength());
        next();
        MemTrace::requestEnd();
    });
#endif
    server.begin();
    LOGI("WebServer", "Web Server Started.");
}

bool WebServerAPI::isRequestAuthorized(AsyncWebServerRequest* request) {
    if (!request) return false;

    extern ConfigLoader config;
    ConfigSnapshotGuard guard = config.acquireSnapshot();
    const auto& snapshot = guard.get();

    if (!snapshot.system.api_auth_enabled) {
        return true;
    }

    const String& expectedToken = snapshot.system.api_token;
    if (expectedToken.length() == 0) {
        return true; // No token configured -> avoid admin lockout
    }

    // 1. Header: X-API-Token
    if (request->hasHeader("X-API-Token")) {
        const AsyncWebHeader* h = request->getHeader("X-API-Token");
        if (h && timingSafeCompare(h->value(), expectedToken)) {
            return true;
        }
    }

    // 2. Header: Authorization: Bearer <token>
    if (request->hasHeader("Authorization")) {
        const AsyncWebHeader* h = request->getHeader("Authorization");
        if (h) {
            String val = h->value();
            if (val.startsWith("Bearer ") || val.startsWith("bearer ")) {
                String token = val.substring(7);
                token.trim();
                if (timingSafeCompare(token, expectedToken)) {
                    return true;
                }
            }
        }
    }

    // 3. Query param: ?token=<token>
    if (request->hasParam("token")) {
        const AsyncWebParameter* p = request->getParam("token");
        if (p && timingSafeCompare(p->value(), expectedToken)) {
            return true;
        }
    }

    return false;
}

static bool checkAuth(AsyncWebServerRequest* request) {
    if (!WebServerAPI::isRequestAuthorized(request)) {
        request->send(401, "application/json", "{\"success\":false,\"error\":\"Unauthorized: missing or invalid API token\"}");
        return false;
    }
    recordPeerCandidateFromRequest(request);
    return true;
}

// Config mutations copy maps/strings (snapshot publish, SD save). Under severe DRAM exhaustion a
// throwing allocation aborts the firmware, so engage WEBUI_SYNC on non-PSRAM and let the client auto-retry.
static bool rejectIfLowHeap(AsyncWebServerRequest* request) {
    bool hasPsram = hardwareHAL.capabilities().hasPsram;
    size_t minLargest = hasPsram ? 12288 : 5120;
    size_t minFree = hasPsram ? 20480 : 10240;
#if defined(ESP32)
    if (!hasPsram && (WebUiSyncEngine::isRequested() || WebUiSyncEngine::isReadyForServing())) {
        app.requestWebUiSyncWindow(WebUiSyncEngine::kBootstrapTailWindowMs);
        NetworkBudget::markBulkTransferActive(WebUiSyncEngine::kBootstrapTailWindowMs);
    }
#endif
    size_t free8 = freeInternal8BitHeap();
    size_t largest8 = largestInternal8BitBlock();
    if (largest8 >= minLargest && free8 >= minFree) return false;
#if defined(ESP32)
    if (!hasPsram) {
        app.requestWebUiSyncWindow(WebUiSyncEngine::kLowHeapDeferralWindowMs);
        NetworkBudget::markBulkTransferActive(WebUiSyncEngine::kLowHeapDeferralWindowMs);
    }
#endif
    LOGW("WebServer", "Rejecting config mutation: 8-bit DRAM pressure (free8=%u, largest8=%u, minFree=%u, minLargest=%u)",
         (unsigned)free8, (unsigned)largest8, (unsigned)minFree, (unsigned)minLargest);
    if (request) {
        request->send(503);
    }
    return true;
}

void WebServerAPI::sendJsonResponse(AsyncWebServerRequest *request, JsonDocument& doc) {
    bool hasPsram = hardwareHAL.capabilities().hasPsram;
    size_t minLargest = hasPsram ? 4096 : 3072;
    size_t minFree = hasPsram ? 12288 : 6144;
    size_t free8 = freeInternal8BitHeap();
    size_t largest8 = largestInternal8BitBlock();
    if (largest8 < minLargest || free8 < minFree) {
        LOGW("WebServer", "Dropping API response: 8-bit DRAM pressure (free8=%u, largest8=%u, minFree=%u, minLargest=%u)",
             (unsigned)free8, (unsigned)largest8, (unsigned)minFree, (unsigned)minLargest);
        // Never close the client from inside a handler: the library keeps parsing this request
        // after the handler returns and would dereference a destroyed client. A body-less 503 is
        // the smallest valid answer and lets the client retry.
        if (request) {
            request->send(503);
        }
        return;
    }
    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
}

static constexpr const char* currentBoardEnv() {
#if defined(HARDWARE_VARIANT_N16R8)
    return "esp32s3_n16r8";
#elif defined(HARDWARE_PROFILE_WAVESHARE_S3)
    return "esp32s3_waveshare";
#else
    return "esp32dev";
#endif
}

void WebServerAPI::setupRoutes() {
    if (m_routesInitialized) return;
    m_routesInitialized = true;

    // API: GET /api/hardware (Hardware Profile & Runtime Capabilities)
    server.on("/api/hardware", HTTP_GET, [](AsyncWebServerRequest *request){
        SpiRamJsonDocument doc(512);
        const auto& caps = hardwareHAL.capabilities();
        doc["profile"] = (caps.profile == HwProfile::WAVESHARE_S3) ? "WAVESHARE_S3" : "ESP32_STD";
        doc["board_env"] = currentBoardEnv();
        doc["profile_label"] = BoardProfile::current().name();
        doc["flash_bytes"] = BoardProfile::current().memory().flashBytes;
        JsonObject psramObj = doc.createNestedObject("psram");
        psramObj["available"] = caps.hasPsram;
        psramObj["bytes"] = caps.psramBytes;
        doc["microphone"] = caps.hasMicrophone;
        doc["temperature_sensor"] = caps.hasTempSensor;
        doc["gyroscope"] = gyroHAL.isAvailable();
        doc["max_color_depth"] = 8;
        
        JsonObject capabilitiesObj = doc.createNestedObject("capabilities");
        JsonObject httpObj = capabilitiesObj.createNestedObject("http");
        httpObj["recommendedConcurrency"] = (caps.profile == HwProfile::WAVESHARE_S3) ? 3 : 1;
        
        sendJsonResponse(request, doc);
    });

    // API: GET /api/engines (schema-driven engine descriptors, streamed chunk by chunk)
    //
    // Two regressions were fixed here and both must stay fixed:
    //  1. beginResponseStream() buffers the WHOLE response in a StreamString. With ~19 descriptors
    //     and ~130 config fields that is tens of KB of heap (plus the transient doubling of every
    //     String realloc), which starves the HUB75 DMA buffers and freezes the panel on Core 1.
    //     beginChunkedResponse() keeps a single serialized descriptor in RAM at a time.
    //  2. A fixed DynamicJsonDocument(4096) silently overflowed for the largest descriptors
    //     (DashboardEngine has 22 fields, GNewsEngine 20) - ArduinoJson then drops members and
    //     emits a structurally incomplete descriptor, which the WebUI reports as "returned empty".
    //     The capacity is now derived from the actual field count.
    auto handleEnginesRequest = [](AsyncWebServerRequest *request){
        String engineId = "";
        if (request->hasParam("id")) {
            engineId = request->getParam("id")->value();
            engineId.trim();
        }
        if (engineId.isEmpty()) {
            String url = request->url();
            if (url.startsWith("/api/engines/")) {
                engineId = url.substring(strlen("/api/engines/"));
                engineId.trim();
            }
        }

        if (!engineId.isEmpty()) {
            size_t count = 0;
            const EngineDescriptor* descriptors = EngineRegistry::getAllDescriptors(count);
            const EngineDescriptor* found = nullptr;
            for (size_t i = 0; i < count; ++i) {
                if (strcmp(descriptors[i].metadata.id, engineId.c_str()) == 0) {
                    found = &descriptors[i];
                    break;
                }
            }
            if (!found) {
                request->send(404, "application/json", "{\"error\":\"Engine not found\"}");
                return;
            }
            String body;
            serializeEngineDescriptor(*found, body, true /* includeSchema */);
            AsyncWebServerResponse* response = request->beginResponse(200, "application/json", body);
            response->addHeader("Cache-Control", "no-cache");
            response->addHeader("X-Capability-Generation", String(CompatibilityEvaluator::getHardwareCapabilityGeneration()));
            request->send(response);
            return;
        }

        LOGI("WebServer", "Serving /api/engines (catalog) to %s (Free8Bit: %u, MaxAlloc8Bit: %u)",
             request->client() ? request->client()->remoteIP().toString().c_str() : "unknown",
             (unsigned)freeInternal8BitHeap(),
             (unsigned)largestInternal8BitBlock());

        if (deferForWebUiSyncIfLowHeap(request, 8192U, 16384U)) {
            return;
        }
#if defined(ESP32)
        if (!hardwareHAL.capabilities().hasPsram &&
            largestInternal8BitBlock() < NetworkBudget::TLS_MIN_COMBINED_BLOCK) {
            NetworkBudget::markBulkTransferActive(2500);
        }
#endif

        struct EnginesCatalogStreamContext {
            size_t currentIndex = 0;
            String carry;
            String scratch;
            size_t carryOffset = 0;
            bool sentOpening = false;
            bool sentClosing = false;
        };

        auto ctx = std::make_shared<EnginesCatalogStreamContext>();
        ctx->carry.reserve(768);
        ctx->scratch.reserve(768);

        AsyncWebServerResponse* response = request->beginChunkedResponse("application/json", [ctx](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
            (void)index;
            if (maxLen == 0) {
                return RESPONSE_TRY_AGAIN;
            }

            size_t out = 0;
            auto flushCarry = [&]() -> bool {
                if (ctx->carryOffset >= ctx->carry.length()) {
                    ctx->carry.remove(0);
                    ctx->carryOffset = 0;
                    return true;
                }
                size_t rem = ctx->carry.length() - ctx->carryOffset;
                size_t space = maxLen - out;
                size_t toCopy = (rem < space) ? rem : space;
                if (toCopy > 0) {
                    memcpy(buf + out, ctx->carry.c_str() + ctx->carryOffset, toCopy);
                    out += toCopy;
                    ctx->carryOffset += toCopy;
                }
                if (ctx->carryOffset >= ctx->carry.length()) {
                    ctx->carry.remove(0);
                    ctx->carryOffset = 0;
                    return true;
                }
                return false;
            };

            auto emit = [&](const String& piece) -> bool {
                if (piece.length() == 0) return true;
                size_t space = maxLen - out;
                if (piece.length() <= space) {
                    memcpy(buf + out, piece.c_str(), piece.length());
                    out += piece.length();
                    return true;
                }
                if (space > 0) {
                    memcpy(buf + out, piece.c_str(), space);
                    out += space;
                }
                ctx->carry = piece;
                ctx->carryOffset = space;
                return false;
            };

            if (!flushCarry()) {
                return out;
            }

            if (ctx->sentClosing) {
                return out;
            }

            if (!ctx->sentOpening) {
                ctx->sentOpening = true;
                if (!emit("[")) return out;
            }

            size_t count = 0;
            const EngineDescriptor* descriptors = EngineRegistry::getAllDescriptors(count);

            while (ctx->currentIndex < count && out < maxLen) {
                ctx->scratch.remove(0);
                if (ctx->currentIndex > 0) ctx->scratch += ',';
                serializeEngineDescriptor(descriptors[ctx->currentIndex], ctx->scratch, false /* compact catalog */);
                ctx->currentIndex++;
                if (!emit(ctx->scratch)) {
                    return out;
                }
                if (maxLen - out <= 128) break;
            }

            if (ctx->currentIndex >= count && !ctx->sentClosing && out < maxLen) {
                ctx->sentClosing = true;
                if (!emit("]")) {
                    return out;
                }
            }

            return out;
        });

        response->addHeader("Cache-Control", "no-cache");
        response->addHeader("Connection", "close");
        response->addHeader("X-Capability-Generation", String(CompatibilityEvaluator::getHardwareCapabilityGeneration()));
        request->send(response);
    };

    server.on("/api/engines", HTTP_GET, handleEnginesRequest);
    server.on("/api/engines/*", HTTP_GET, handleEnginesRequest);

    // API: GET /api/themes (Dynamic options endpoint for themes)
    server.on("/api/themes", HTTP_GET, [](AsyncWebServerRequest *request){
        SpiRamJsonDocument doc(2048);
        JsonArray arr = doc.to<JsonArray>();
        struct ThemeItem { int id; const char* name; };
        static const ThemeItem themes[] = {
            {0, "Nintendo"}, {1, "Capcom"}, {2, "Taito"}, {3, "Sega"},
            {4, "Cave"}, {5, "Konami"}, {6, "SNK"}, {7, "Technos"},
            {8, "IGS"}, {9, "Hudson"}, {10, "Banpresto"}, {11, "Namco"},
            {12, "Ryu (Arcade)"}, {13, "Super Mario"}, {14, "Metal Slug (Marco)"},
            {15, "Mega Man"}, {16, "Space Invaders"}, {17, "Bubble Bobble (Bub)"},
            {18, "Cyberpunk"}, {19, "Flip Clock"}, {20, "Custom Gradient"},
            {21, "True Matrix"}, {22, "Pong Clock"}, {23, "Tetris Clock"},
            {24, "Word Clock"}, {25, "Binary Clock"}, {26, "Pac-Man Clock"},
            {27, "Versus Clock"}, {28, "Slot Machine Clock"}, {29, "Tetris Game Boy"},
            // Animated retro platform and specialty clock faces.
            {30, "Mario Clock"}, {31, "Castlevania Clock"},
#if !defined(HARDWARE_PROFILE_ESP32_DEV)
            {32, "Pocket Index"}, {33, "World Clock"},
#endif
            {34, "Ms. Pac-Man Clock"}, {35, "Mega Man Clock"},
#if !defined(HARDWARE_PROFILE_ESP32_DEV)
            {37, "Words Clock"},
#endif
            {39, "Sonic Clock"}
#if !defined(HARDWARE_PROFILE_ESP32_DEV)
            , {41, "Metal Slug Clock"}
#endif
        };
        for (const auto& t : themes) {
            JsonObject obj = arr.createNestedObject();
            obj["id"] = t.id;
            obj["name"] = t.name;
        }
        sendJsonResponse(request, doc);
    });


    // API: GET /api/instances & POST /api/instances (CRUD instances)
    server.on("/api/instances", HTTP_GET, [](AsyncWebServerRequest *request){
        if (deferForWebUiSyncIfLowHeap(request, 8192U, 16384U)) return;
        extern ConfigLoader config;
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        const ConfigSnapshot& snap = guard.get();
        size_t stringBytes = 0;
        for (const auto& inst : snap.instances) {
            stringBytes += inst.instance_id.length() + inst.engine_id.length() + 2;
            for (const auto& kv : inst.config.getDictionary()) {
                stringBytes += kv.first.length() + kv.second.length() + 2;
            }
        }
        const size_t capacity = JSON_ARRAY_SIZE(snap.instances.size())
                              + snap.instances.size() * (JSON_OBJECT_SIZE(3) + 256)
                              + stringBytes
                              + 512;
        SpiRamJsonDocument doc(capacity);
        JsonArray arr = doc.to<JsonArray>();
        for (const auto& inst : snap.instances) {
            JsonObject obj = arr.createNestedObject();
            obj["instance_id"] = inst.instance_id;
            obj["engine_id"] = inst.engine_id;
            JsonObject cfgObj = obj.createNestedObject("config");
            for (const auto& kv : inst.config.getDictionary()) {
                cfgObj[kv.first] = kv.second;
            }
        }
        sendJsonResponse(request, doc);
    });

    AsyncCallbackJsonWebHandler* instancesHandler = new AsyncCallbackJsonWebHandler("/api/instances", [this](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (rejectIfLowHeap(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }
        JsonObject doc = json.as<JsonObject>();
        extern ConfigLoader config;
        extern RotationManager* rotationManager;
        
        String instanceId = doc["instance_id"].as<String>();
        String engineId = doc["engine_id"].as<String>();
        if (instanceId.isEmpty()) {
            request->send(400, "application/json", "{\"error\":\"instance_id is required\"}");
            return;
        }
        
        bool found = false;
        String oldEngineId = "";
        {
            EngineInstanceSnapshot snap;
            if (config.getInstanceSnapshot(instanceId, snap)) {
                found = true;
                oldEngineId = snap.engine_id;
            }
        }
        bool isNew = !found;
        String targetEngineId = engineId.isEmpty() ? (found ? oldEngineId : instanceId) : engineId;

        const EngineDescriptor* desc = EngineRegistry::getDescriptor(targetEngineId.c_str());
        if (!desc) {
            request->send(400, "application/json", "{\"error\":\"Unknown engine_id\"}");
            return;
        }

        {
            ConfigSnapshotGuard guard = config.acquireSnapshot();
            const char* targetPipeline = doc.containsKey("pipeline")
                ? doc["pipeline"].as<const char*>()
                : guard.get().matrix.render_pipeline.c_str();
            auto verdict = EngineRegistrar::evaluateCompatibility(*desc, targetPipeline, EvaluationMode::ReferenceCapability);
            if (!verdict.compatible()) {
                SpiRamJsonDocument errDoc(256);
                errDoc["error"] = "engine_unavailable";
                errDoc["reason"] = verdict.reasonText;
                String errResp;
                serializeJson(errDoc, errResp);
                request->send(400, "application/json", errResp);
                return;
            }
        }
        
        DictionaryEngineConfig activeConfig;
        config.mutate([&](ConfigLoader& cfg) {
            if (isNew) {
                cfg.instances.push_back({instanceId, targetEngineId, {}});
            }
            for (auto& inst : cfg.instances) {
                if (inst.instance_id == instanceId) {
                    if (doc.containsKey("engine_id") && !engineId.isEmpty()) {
                        inst.engine_id = engineId;
                    }
                    if (doc.containsKey("config") && doc["config"].is<JsonObject>()) {
                        JsonObject cfgObj = doc["config"].as<JsonObject>();
                        for (JsonPair kv : cfgObj) {
                            inst.config.setString(kv.key().c_str(), kv.value().as<String>());
                        }
                    }
                    break;
                }
            }
            ConfigSanitizer::sanitizeInstances(cfg);
            for (const auto& inst : cfg.instances) {
                if (inst.instance_id == instanceId) {
                    activeConfig = inst.config;
                    break;
                }
            }
        });
        
        bool structuralChange = isNew || (oldEngineId != targetEngineId);

        // Save
        bool saved = config.saveToSD("/config.json");
        
        if (rotationManager) {
            if (structuralChange) {
                rotationManager->recreateInstance(instanceId);
                rotationManager->resetRotation();
            } else {
                rotationManager->notifyConfigChanged(instanceId);
            }
        }
        
        if (targetEngineId == "audiovisualizer" && visualizer) {
            static_cast<IEngine*>(visualizer)->onConfigChanged(&activeConfig);
        }
        
        if (!saved) { sendConfigSaveFailed(request); return; }
        request->send(200, "application/json", "{\"success\":true}");
    }, 2048);
    server.addHandler(instancesHandler);

    // API: DELETE /api/instances/{id} — Remove an instance by ID
    server.on("/api/instances", HTTP_DELETE, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        if (rejectIfLowHeap(request)) return;
        // ESPAsyncWebServer doesn't natively support path parameters,
        // so we look for ?id=xxx or parse the URL path manually.
        String instanceId = "";
        
        // Check query parameter first: DELETE /api/instances?id=xxx
        if (request->hasParam("id")) {
            instanceId = request->getParam("id")->value();
        }
        
        // Also support path-style: DELETE /api/instances/xxx (parsed from URL)
        String url = request->url();
        if (instanceId.isEmpty() && url.startsWith("/api/instances/")) {
            instanceId = url.substring(strlen("/api/instances/"));
            // URL-decode if needed (simple cases)
            instanceId.trim();
        }
        
        if (instanceId.isEmpty()) {
            request->send(400, "application/json", "{\"error\":\"instance_id is required (use ?id=xxx or /api/instances/xxx)\"}");
            return;
        }
        
        extern ConfigLoader config;
        extern RotationManager* rotationManager;
        
        bool removed = false;
        config.mutate([&](ConfigLoader& c) {
            for (auto it = c.instances.begin(); it != c.instances.end(); ++it) {
                if (it->instance_id == instanceId) {
                    c.instances.erase(it);
                    removed = true;
                    break;
                }
            }
            if (removed) {
                for (auto it = c.rotation.begin(); it != c.rotation.end(); ) {
                    if (it->instance_id == instanceId) {
                        it = c.rotation.erase(it);
                    } else {
                        ++it;
                    }
                }
                ConfigSanitizer::sanitizeInstances(c);
            }
        });
        if (!removed) {
            request->send(404, "application/json", "{\"error\":\"Instance not found\"}");
            return;
        }
        
        {
            SdLockGuard sdGuard(pdMS_TO_TICKS(1500));
            if (sdGuard) {
                String instPath = "/config/instances/" + instanceId + ".json";
                if (sd.exists(instPath.c_str())) {
                    sd.remove(instPath.c_str());
                }
            }
        }
        
        bool saved = config.saveToSD("/config.json");
        
        if (rotationManager) {
            rotationManager->recreateInstance(instanceId);
            rotationManager->resetRotation();
        }
        
        if (!saved) { sendConfigSaveFailed(request); return; }
        request->send(200, "application/json", "{\"success\":true}");
    });

    // Also handle path-style DELETE: /api/instances/xxx (catchall for sub-paths)
    server.on("/api/instances/*", HTTP_DELETE, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        if (rejectIfLowHeap(request)) return;
        String url = request->url();
        String instanceId = "";
        if (url.startsWith("/api/instances/")) {
            instanceId = url.substring(strlen("/api/instances/"));
            instanceId.trim();
        }
        
        if (instanceId.isEmpty()) {
            request->send(400, "application/json", "{\"error\":\"instance_id is required\"}");
            return;
        }
        
        extern ConfigLoader config;
        extern RotationManager* rotationManager;
        
        bool removed = false;
        config.mutate([&](ConfigLoader& c) {
            for (auto it = c.instances.begin(); it != c.instances.end(); ++it) {
                if (it->instance_id == instanceId) {
                    c.instances.erase(it);
                    removed = true;
                    break;
                }
            }
            if (removed) {
                for (auto it = c.rotation.begin(); it != c.rotation.end(); ) {
                    if (it->instance_id == instanceId) {
                        it = c.rotation.erase(it);
                    } else {
                        ++it;
                    }
                }
                ConfigSanitizer::sanitizeInstances(c);
            }
        });
        if (!removed) {
            request->send(404, "application/json", "{\"error\":\"Instance not found\"}");
            return;
        }
        
        {
            SdLockGuard sdGuard(pdMS_TO_TICKS(1500));
            if (sdGuard) {
                String instPath = "/config/instances/" + instanceId + ".json";
                if (sd.exists(instPath.c_str())) {
                    sd.remove(instPath.c_str());
                }
            }
        }
        
        bool saved = config.saveToSD("/config.json");
        
        if (rotationManager) {
            rotationManager->recreateInstance(instanceId);
            rotationManager->resetRotation();
        }
        
        if (!saved) { sendConfigSaveFailed(request); return; }
        request->send(200, "application/json", "{\"success\":true}");
    });

    // API: GET /api/rotation — Return the current rotation list
    server.on("/api/rotation", HTTP_GET, [](AsyncWebServerRequest *request){
        if (deferForWebUiSyncIfLowHeap(request, 8192U, 16384U)) return;
        extern ConfigLoader config;
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        const ConfigSnapshot& snap = guard.get();
        // Capacity derived from the actual rotation length: a fixed 2048 bytes silently dropped
        // entries once the loop grew past roughly 25 screens.
        size_t stringBytes = 0;
        for (const auto& rot : snap.rotation) {
            stringBytes += rot.instance_id.length() + 1;
        }
        const size_t capacity = JSON_ARRAY_SIZE(snap.rotation.size())
                              + snap.rotation.size() * (JSON_OBJECT_SIZE(3) + JSON_OBJECT_SIZE(1))
                              + stringBytes
                              + 256;
        SpiRamJsonDocument doc(capacity);
        JsonArray arr = doc.to<JsonArray>();
        for (const auto& rot : snap.rotation) {
            JsonObject obj = arr.createNestedObject();
            obj["instance_id"] = rot.instance_id;
            obj["duration_sec"] = rot.duration_sec;
            if (rot.overlays.fighter != FighterOverride::Unspecified) {
                JsonObject ovObj = obj.createNestedObject("overlays");
                ovObj["fighter"] = (rot.overlays.fighter == FighterOverride::Enabled);
            }
        }
        if (doc.overflowed()) {
            LOGE("WebServer", "Rotation list overflowed its %u byte document; entries truncated.",
                 (unsigned)capacity);
        }
        sendJsonResponse(request, doc);
    });

    // API: POST /api/rotation — Replace the entire rotation list
    AsyncCallbackJsonWebHandler* rotationHandler = new AsyncCallbackJsonWebHandler("/api/rotation", [](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (rejectIfLowHeap(request)) return;
        if (!json.is<JsonArray>()) {
            request->send(400, "application/json", "{\"error\":\"Expected a JSON array of rotation entries\"}");
            return;
        }
        JsonArray arr = json.as<JsonArray>();
        extern ConfigLoader config;
        extern RotationManager* rotationManager;

        {
            ConfigSnapshotGuard guard = config.acquireSnapshot();
            const ConfigSnapshot& snap = guard.get();

            // Level 2 Runtime Safety Gating: Reject any entry that references an incompatible engine
            for (JsonObject entry : arr) {
                String instId = entry["instance_id"].as<String>();
                if (instId.isEmpty()) continue;
                String engineId = "";
                for (const auto& inst : snap.instances) {
                    if (inst.instance_id == instId) {
                        engineId = inst.engine_id;
                        break;
                    }
                }
                if (engineId.isEmpty()) {
                    engineId = instId;
                }
                const EngineDescriptor* desc = EngineRegistry::getDescriptor(engineId.c_str());
                if (desc) {
                    const char* targetPipeline = entry.containsKey("pipeline")
                        ? entry["pipeline"].as<const char*>()
                        : snap.matrix.render_pipeline.c_str();
                    auto verdict = EngineRegistrar::evaluateCompatibility(*desc, targetPipeline, EvaluationMode::ReferenceCapability);
                    if (!verdict.compatible()) {
                        SpiRamJsonDocument errDoc(256);
                        errDoc["error"] = "incompatible_engine";
                        errDoc["instance_id"] = instId;
                        errDoc["engine_id"] = engineId;
                        errDoc["reason"] = verdict.reasonText;
                        String errResp;
                        serializeJson(errDoc, errResp);
                        request->send(400, "application/json", errResp);
                        return;
                    }
                }
            }
        }
        
        config.mutate([&](ConfigLoader& c) {
            c.rotation.clear();
            for (JsonObject entry : arr) {
                RotationEntry re;
                re.instance_id = entry["instance_id"].as<String>();
                re.duration_sec = entry["duration_sec"] | 15;
                if (entry.containsKey("overlays") && entry["overlays"].is<JsonObject>() && entry["overlays"].containsKey("fighter")) {
                    re.overlays.fighter = entry["overlays"]["fighter"].as<bool>() ? FighterOverride::Enabled : FighterOverride::Disabled;
                } else if (entry.containsKey("fighter_overlay")) {
                    re.overlays.fighter = entry["fighter_overlay"].as<bool>() ? FighterOverride::Enabled : FighterOverride::Disabled;
                } else {
                    re.overlays.fighter = FighterOverride::Unspecified;
                }
                if (!re.instance_id.isEmpty()) {
                    c.rotation.push_back(re);
                }
            }
        });
        
        bool saved = config.saveToSD("/config.json");
        
        if (rotationManager) {
            rotationManager->resetRotation();
        }
        
        if (!saved) { sendConfigSaveFailed(request); return; }
        request->send(200, "application/json", "{\"success\":true}");
    }, 4096);
    server.addHandler(rotationHandler);

    // API: Get Device Status
    // Fighter overlay diagnostics (roster, loader, memory floors, last warning): the overlay has no
    // other network-visible state and its failures are otherwise only on the serial console.
    server.on("/api/fighter/status", HTTP_GET, [](AsyncWebServerRequest *request){
        request->send(200, "application/json", FighterEngine::debugStatusJson());
    });

    server.on("/api/status", HTTP_GET, [this](AsyncWebServerRequest *request){
        SpiRamJsonDocument doc(1024);
        doc["status"] = "online";
        doc["uptime"] = millis();
        doc["cpu_mhz"] = getCpuFrequencyMhz();
        doc["free_heap"] = ESP.getFreeHeap();
        doc["min_free_heap"] = ESP.getMinFreeHeap();
        doc["max_alloc_heap"] = ESP.getMaxAllocHeap();
        doc["internal_free"] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        doc["internal_largest"] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
        doc["psram_found"] = hardwareHAL.capabilities().hasPsram;
        if (hardwareHAL.capabilities().hasPsram) {
            doc["free_psram"] = ESP.getFreePsram();
        }
        UBaseType_t hwm = uxTaskGetStackHighWaterMark(NULL);
        doc["async_tcp_hwm_bytes"] = (uint32_t)(hwm * sizeof(StackType_t));

        // Render rates since the previous /api/status call (poll it twice, a few seconds apart).
        {
            static uint32_t lastMs = 0, lastLoops = 0, lastPresents = 0, lastGifFrames = 0,
                            lastWritten = 0, lastTotal = 0, lastBlitUs = 0, lastDecodeUs = 0;
            uint32_t nowMs = millis();
            uint32_t loops = g_renderStats.loops.load(), presents = g_renderStats.presents.load(),
                     gifFrames = g_renderStats.gifFrames.load(), written = g_renderStats.gifPixelsWritten.load(),
                     total = g_renderStats.gifPixelsTotal.load(), blitUs = g_renderStats.gifBlitMicros.load(),
                     decodeUs = g_renderStats.gifDecodeMicros.load();
            uint32_t dtMs = nowMs - lastMs;
            if (lastMs != 0 && dtMs >= 500) {
                JsonObject r = doc.createNestedObject("render");
                r["window_ms"] = dtMs;
                r["loop_fps"] = (float)(loops - lastLoops) * 1000.0f / dtMs;
                r["present_fps"] = (float)(presents - lastPresents) * 1000.0f / dtMs;
                uint32_t gf = gifFrames - lastGifFrames;
                r["gif_fps"] = (float)gf * 1000.0f / dtMs;
                if (gf > 0) {
                    r["gif_blit_ms"] = (float)(blitUs - lastBlitUs) / 1000.0f / gf;
                    r["gif_decode_ms"] = (float)(decodeUs - lastDecodeUs) / 1000.0f / gf;
                    uint32_t tot = total - lastTotal;
                    if (tot > 0) r["gif_pixels_written_pct"] = (float)(written - lastWritten) * 100.0f / tot;
                }
            }
            lastMs = nowMs; lastLoops = loops; lastPresents = presents; lastGifFrames = gifFrames;
            lastWritten = written; lastTotal = total; lastBlitUs = blitUs; lastDecodeUs = decodeUs;
        }
        sendJsonResponse(request, doc);
    });

    // API: System Info & Stats (Dashboard metrics compatibility)
    auto sendSysStats = [](AsyncWebServerRequest *request){
        SpiRamJsonDocument doc(1024);
        float tempC = 0.0f;
        float humidity = 0.0f;
        if (hardwareHAL.capabilities().hasTempSensor) {
            EnvironmentData env = hardwareHAL.readEnvironment();
            tempC = env.temperatureC;
            humidity = env.humidity;
        } else {
            tempC = temperatureRead();
        }
        
        doc["cpu_load"] = CpuLoad::total();   // measured per-core idle sampling, same meaning as the RPi figure
        doc["cpu_load_core0"] = CpuLoad::core(0);
        doc["cpu_load_core1"] = CpuLoad::core(1);
        doc["temperature_c"] = tempC;
        doc["humidity"] = humidity;
        doc["free_heap"] = ESP.getFreeHeap();
        doc["free_heap_kb"] = ESP.getFreeHeap() / 1024;
        doc["total_heap_kb"] = ESP.getHeapSize() / 1024;
        doc["ram_used_mb"] = (float)(ESP.getHeapSize() - ESP.getFreeHeap()) / (1024.0f * 1024.0f);
        doc["ram_total_mb"] = (float)ESP.getHeapSize() / (1024.0f * 1024.0f);
        doc["psram_found"] = hardwareHAL.capabilities().hasPsram;
        doc["psram_free_mb"] = (float)ESP.getFreePsram() / (1024.0f * 1024.0f);
        doc["psram_total_mb"] = (float)ESP.getPsramSize() / (1024.0f * 1024.0f);
        // SD card space, measured off the render core and cached (SdSpace); absent until measured.
        {
            uint64_t total = 0, freeB = 0; uint32_t age = 0;
            if (SdSpace::get(total, freeB, age)) {
                doc["sd_measured"] = true;
                doc["sd_total_gb"] = (float)(total / 1073741824.0);
                doc["sd_free_gb"] = (float)(freeB / 1073741824.0);
                doc["sd_measured_age_s"] = age / 1000;
                doc["disk_free_gb"] = (float)(freeB / 1073741824.0);
            } else {
                doc["sd_measured"] = false;
                doc["disk_free_gb"] = 0.0f;
            }
        }
        {
            WeatherEngine::FetchState ws = WeatherEngine::fetchState();
            JsonObject wx = doc.createNestedObject("weather_fetch");
            wx["valid"] = ws.valid;
            wx["days"] = ws.days;
            wx["last_attempt_age_s"] = ws.lastAttemptAgeS;
            wx["last_error"] = ws.lastError;
        }
        // Render rate since the previous /api/stats call: the closest thing this board has to a load figure.
        {
            static uint32_t lastMs = 0, lastLoops = 0, lastPresents = 0;
            uint32_t nowMs = millis();
            uint32_t loops = g_renderStats.loops.load(), presents = g_renderStats.presents.load();
            uint32_t dtMs = nowMs - lastMs;
            if (lastMs != 0 && dtMs >= 500) {
                doc["render_loop_fps"] = (float)(loops - lastLoops) * 1000.0f / dtMs;
                doc["render_present_fps"] = (float)(presents - lastPresents) * 1000.0f / dtMs;
            }
            lastMs = nowMs; lastLoops = loops; lastPresents = presents;
        }
        doc["arch"] = (hardwareHAL.capabilities().profile == HwProfile::WAVESHARE_S3) ? "esp32s3" : "esp32";
        doc["board_env"] = currentBoardEnv();
        doc["uptime_sec"] = millis() / 1000;
        doc["has_temp_sensor"] = hardwareHAL.capabilities().hasTempSensor;
        doc["has_microphone"] = hardwareHAL.capabilities().hasMicrophone;
        doc["has_dac"] = hardwareHAL.capabilities().audio.output;
        doc["has_gyro"] = gyroHAL.isAvailable();
        doc["gyro_sensor"] = gyroHAL.getOrientation().sensorName;
        doc["hardware_profile"] = BoardProfile::current().name();
        
        extern ConfigLoader config;
        ConfigSnapshotGuard snapGuard = config.acquireSnapshot();
        doc["matrix_power"] = snapGuard->matrix.matrix_power;
        doc["brightness"] = snapGuard->matrix.powerLimitPercent;
        
        sendJsonResponse(request, doc);
    };
    server.on("/api/system_info", HTTP_GET, sendSysStats);
    server.on("/api/stats", HTTP_GET, sendSysStats);

    // API: List fonts (Built-in + custom SD .amf files)
    server.on("/api/fonts", HTTP_GET, [](AsyncWebServerRequest *request){
        SpiRamJsonDocument doc(2048);
        JsonArray arr = doc.to<JsonArray>();
        
        arr.add("Default");
        arr.add("PressStart2P");
        arr.add("namco");
        arr.add("FreeSansBold");
        arr.add("FreeMonoBold");
        arr.add("RetroGaming");
        
        if (xSemaphoreTake(sdMutex, portMAX_DELAY)) {
            FsFile dir = sd.open("/fonts", FILE_OPEN_READ);
            if (dir && isDirectory(dir)) {
                FsFile entry = dir.openNextFile();
            while (entry) {
                yield();
                if (!isDirectory(entry)) {
                    String name = getFileName(entry);
                    if (name.endsWith(".amf") || name.endsWith(".AMF")) {
                        if (!name.startsWith("/")) name = "/fonts/" + name;
                        arr.add(name);
                    }
                }
                entry.close();
                entry = dir.openNextFile();
            }
            dir.close();
            }
            xSemaphoreGive(sdMutex);
        }
        sendJsonResponse(request, doc);
    });

    // API: Return version with Git commit, build timestamp, anonymous install UUID, and matrix resolution
    server.on("/api/version", HTTP_GET, [](AsyncWebServerRequest *request){
        extern ConfigLoader config;
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        const auto& snap = guard.get();
        const int totalW = (snap.matrix.width > 0 ? snap.matrix.width : 64) *
                           (snap.matrix.chainLength > 0 ? snap.matrix.chainLength : 1);
        const int totalH = (snap.matrix.height > 0 ? snap.matrix.height : 32);
        char resBuf[24];
        snprintf(resBuf, sizeof(resBuf), "%dx%d", totalW, totalH);

        SpiRamJsonDocument doc(384);
        doc["version"] = FIRMWARE_VERSION;
        doc["git_commit"] = BUILD_GIT_COMMIT;
        doc["build_timestamp"] = BUILD_TIMESTAMP;
        doc["arch"] = (hardwareHAL.capabilities().profile == HwProfile::WAVESHARE_S3) ? "esp32s3" : "esp32";
        doc["board_env"] = currentBoardEnv();
        const esp_partition_t* running = esp_ota_get_running_partition();
        doc["partition"] = running ? running->label : "app0";
        doc["install_id"] = getOrCreateInstallUuid();
        doc["res"] = resBuf;
        doc["ota_auto_check"] = snap.system.ota_auto_check;
        sendJsonResponse(request, doc);
    });

    // API: Get Indoor Environment Sensor (Home Automation / REST Sensor)
    server.on("/api/sensor", HTTP_GET, [](AsyncWebServerRequest *request){
        extern ConfigLoader config;
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        const ConfigSnapshot& snap = guard.get();
#if AM_CAP_ENV_SENSORS
        EnvironmentData data = hardwareHAL.readEnvironment();
        SpiRamJsonDocument doc(256);
        doc["available"] = data.available;
        doc["temperature_c"] = data.temperatureC;
        doc["temperature_f"] = data.temperatureF;
        doc["humidity"] = data.humidity;
        doc["unit"] = snap.system.unit;
        doc["status"] = data.available ? "ok" : "not_detected";
        sendJsonResponse(request, doc);
#else
        char buf[128];
        const char* u = (snap.system.unit == "F") ? "F" : "C";
        snprintf(buf, sizeof(buf),
                 "{\"available\":false,\"temperature_c\":0,\"temperature_f\":32,\"humidity\":0,\"unit\":\"%s\",\"status\":\"not_detected\"}",
                 u);
        request->send(200, "application/json", buf);
#endif
    });


    // API: List GIF Playlists (Direct SD streaming with zero heap allocation, falls back to dynamic directory scan)
    server.on("/api/playlists", HTTP_GET, [](AsyncWebServerRequest *request){
        String reqType = "";
        if (request->hasParam("type")) reqType = request->getParam("type")->value();
        else if (request->hasParam("folder") && request->getParam("folder")->value().indexOf("tate") != -1) reqType = "tate";

        int cacheSlot = 0;
        if (reqType.equalsIgnoreCase("tate")) cacheSlot = 2;
        else if (reqType.equalsIgnoreCase("yoko") || reqType.equalsIgnoreCase("horizontal")) cacheSlot = 1;

        if (request->hasParam("refresh")) {
            invalidatePlaylistCache();
        } else if (s_playlistCacheValid[cacheSlot] &&
                   (millis() - s_playlistCacheStamp[cacheSlot]) < PLAYLIST_CACHE_TTL_MS) {
            request->send(200, "application/json", s_playlistCache[cacheSlot]);
            return;
        }
        if (deferForWebUiSyncIfLowHeap(request, 8192U, 16384U)) return;

        auto readOrScan = [](const String& rootDir) -> String {
            String cleanRoot = rootDir;
            if (!sd.exists(cleanRoot.c_str()) && cleanRoot.startsWith("/")) {
                cleanRoot = cleanRoot.substring(1);
            }
            if (!sd.exists(cleanRoot.c_str())) {
                return "{}";
            }

            String jsonPath = cleanRoot + "/playlists.json";
            if (sd.exists(jsonPath.c_str())) {
                FsFile f = sd.open(jsonPath.c_str(), FILE_OPEN_READ);
                if (f) {
                    size_t sz = f.size();
                    if (sz > 0 && sz < 131072) {
                        char* buf = (hardwareHAL.capabilities().hasPsram && psramFound()) 
                                    ? (char*)ps_malloc(sz + 1) 
                                    : (char*)malloc(sz + 1);
                        if (buf) {
                            size_t n = f.read((uint8_t*)buf, sz);
                            buf[n] = '\0';
                            f.close();
                            char* jsonStart = buf;
                            while (*jsonStart && *jsonStart != '{') jsonStart++;
                            char* jsonEnd = buf + n - 1;
                            while (jsonEnd > jsonStart && *jsonEnd != '}') jsonEnd--;
                            if (*jsonStart == '{' && *jsonEnd == '}' && jsonEnd > jsonStart) {
                                *(jsonEnd + 1) = '\0';
                                String s(jsonStart);
                                free(buf);
                                if (s.length() > 2) return s;
                            } else {
                                free(buf);
                            }
                        } else {
                            f.close();
                        }
                    } else {
                        f.close();
                    }
                }
            }

            // Fallback directory scan: an SD card without playlists.json must still expose its
            // folders, otherwise the WebUI shows an empty library and the engine plays nothing.
            String content = "{";
            bool first = true;
            FsFile dir = sd.open(cleanRoot.c_str(), FILE_OPEN_READ);
            if (dir && isDirectory(dir)) {
                FsFile file;
                while (getNextFile(dir, file)) {
                    if (!isDirectory(file)) continue;
                    String name = getFileName(file);
                    int lastSlash = name.lastIndexOf('/');
                    if (lastSlash >= 0) name = name.substring(lastSlash + 1);
                    if (name.length() == 0 || isMacJunk(name)) continue;

                    int count = 0;
                    String indexPath = cleanRoot + "/" + name + "/index.txt";
                    if (sd.exists(indexPath.c_str())) {
                        FsFile idx = sd.open(indexPath.c_str(), FILE_OPEN_READ);
                        if (idx) {
                            while (idx.available()) {
                                String l = idx.readStringUntil('\n');
                                l.trim();
                                if (l.length() > 0 && !isMacJunk(l)) count++;
                            }
                            idx.close();
                        }
                    }
                    if (!first) content += ",";
                    content += "\"" + name + "\":{\"path\":\"" + rootDir + "/" + name + "\",\"count\":" + String(count) + "}";
                    first = false;
                }
                if (file) file.close();
                dir.close();
            } else if (dir) {
                dir.close();
            }
            content += "}";
            return content;
        };

        // Bounded wait: never block the AsyncTCP task indefinitely on the SD mutex, otherwise a
        // long Core 1 decode stalls every pending HTTP connection.
        SdLockGuard guard(pdMS_TO_TICKS(5000));
        if (!guard) {
            if (s_playlistCacheValid[cacheSlot]) {
                // Serve the stale snapshot rather than failing the whole Display tab.
                request->send(200, "application/json", s_playlistCache[cacheSlot]);
            } else {
                request->send(503, "application/json", "{\"error\":\"SD card busy\"}");
            }
            return;
        }

        String payload;
        if (cacheSlot == 2) {
            payload = "{}";
            if (sd.exists("/gifs_tate") || sd.exists("gifs_tate")) {
                payload = readOrScan("/gifs_tate");
            } else if (sd.exists("/gifs/tate") || sd.exists("gifs/tate")) {
                payload = readOrScan("/gifs/tate");
            } else if (sd.exists("/tate") || sd.exists("tate")) {
                payload = readOrScan("/tate");
            }
        } else if (cacheSlot == 1) {
            payload = (sd.exists("/gifs") || sd.exists("gifs")) ? readOrScan("/gifs") : "{}";
        } else {
            String yoko = (sd.exists("/gifs") || sd.exists("gifs")) ? readOrScan("/gifs") : "{}";
            String tate = "{}";
            if (sd.exists("/gifs_tate") || sd.exists("gifs_tate")) {
                tate = readOrScan("/gifs_tate");
            } else if (sd.exists("/gifs/tate") || sd.exists("gifs/tate")) {
                tate = readOrScan("/gifs/tate");
            } else if (sd.exists("/tate") || sd.exists("tate")) {
                tate = readOrScan("/tate");
            }
            payload = "{\"yoko\":" + yoko + ",\"tate\":" + tate + "}";
        }
        guard.unlock();

        s_playlistCache[cacheSlot] = payload;
        s_playlistCacheStamp[cacheSlot] = millis();
        s_playlistCacheValid[cacheSlot] = true;
        request->send(200, "application/json", payload);
    });

    // API: Play GIF Playlists immediately
    AsyncCallbackJsonWebHandler* playHandler = new AsyncCallbackJsonWebHandler("/api/playlists/play", [](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }
        JsonObject doc = json.as<JsonObject>();
        JsonArray playlistsArray = doc["playlists"].as<JsonArray>();
        
        std::vector<String> paths;
        for (JsonVariant v : playlistsArray) {
            paths.push_back(v.as<String>());
        }
        
        extern GifEngine* gifEngine;
        if (gifEngine) gifEngine->playPlaylists(paths);
        
        request->send(200, "application/json", "{\"success\":true}");
    }, 4096);
    server.addHandler(playHandler);
    
#if AM_CAP_PSRAM_FEATURES
    server.on("/api/settings", HTTP_GET, [](AsyncWebServerRequest *request){
        if (deferForWebUiSyncIfLowHeap(request, 8192U, 16384U)) return;
        extern ConfigLoader config;
        AsyncJsonResponse * response = new AsyncJsonResponse(false, 3072);
        JsonObject doc = response->getRoot().as<JsonObject>();
        
        if (doc.isNull()) {
            request->send(500, "text/plain", "OOM JSON");
            delete response;
            return;
        }

        ConfigSnapshotGuard guard = config.acquireSnapshot();
        const ConfigSnapshot& snap = guard.get();

        // Matrix
        doc["brightness_limit"] = snap.matrix.powerLimitPercent;
        doc["color_depth"] = snap.matrix.colorDepth;
        doc["matrix_chain"] = snap.matrix.chainLength;
        doc["matrix_rows"] = snap.matrix.height;
        doc["matrix_cols"] = snap.matrix.width;
        doc["matrix_rgb_sequence"] = snap.matrix.rgbSequence;
        doc["matrix_force_single_buffer"] = (snap.matrix.render_pipeline == "canvas_single");
        doc["matrix_render_pipeline"] = snap.matrix.render_pipeline;
        doc["matrix_driver_chip"] = snap.matrix.driverChip;
        doc["matrix_clk_phase"] = snap.matrix.clkPhase;
        doc["matrix_signal_damping"] = snap.matrix.signalDamping;
        doc["matrix_latch_blanking"] = snap.matrix.latchBlanking;
        doc["matrix_row_address_mode"] = snap.matrix.rowAddressMode;
        doc["matrix_limit_refresh_rate_hz"] = snap.matrix.limitRefreshRateHz;
        doc["rotation_offset"] = snap.matrix.rotation_offset;
        doc["auto_rotate"] = snap.matrix.auto_rotate;
        doc["rotation_transition"] = snap.matrix.rotation_transition;
        doc["rotation_transition_duration_ms"] = snap.matrix.rotation_transition_duration_ms;
        doc["slot_transition"] = snap.matrix.slot_transition;
        doc["slot_transition_duration_ms"] = snap.matrix.slot_transition_duration_ms;

        auto getInst = [&](const String& id) { return snap.getInstance(id); };
        
        // Crypto
        auto cryptoInst = getInst("crypto_main");
        if (cryptoInst) {
            doc["crypto_enabled"] = cryptoInst->config.getBool("enabled");
            doc["crypto_symbols"] = cryptoInst->config.getString("symbols");
            doc["crypto_duration_sec"] = cryptoInst->config.getInt("duration_sec");
            doc["crypto_cache_ttl_min"] = cryptoInst->config.getInt("cache_ttl_min");
            doc["crypto_currency"] = cryptoInst->config.getString("currency");
        }

        // Stock
        auto stockInst = getInst("stock_main");
        if (stockInst) {
            doc["stock_enabled"] = stockInst->config.getBool("enabled");
            doc["stock_symbols"] = stockInst->config.getString("symbols");
            doc["stock_duration_sec"] = stockInst->config.getInt("duration_sec");
            doc["stock_cache_ttl_min"] = stockInst->config.getInt("cache_ttl_min");
        }

        // Idle rotation
        String rotStr = "";
        for (const auto& r : snap.rotation) rotStr += r.instance_id + ",";
        if (rotStr.endsWith(",")) rotStr.remove(rotStr.length()-1);
        doc["rotation"] = rotStr;
        
        auto getRot = [&](const String& id) {
            for (const auto& r : snap.rotation) if (r.instance_id == id) return r.duration_sec;
            return 15;
        };
        doc["clock_duration_sec"] = getRot("clock_main");
        doc["date_duration_sec"] = getRot("date_main");
        doc["weather_duration_sec"] = getRot("weather_main");
        doc["temp_duration_sec"] = getRot("temp_main");
        doc["decibel_duration_sec"] = getRot("decibel_main");
        
        auto fighterInst = getInst("fighter_main");
        if (fighterInst) {
            doc["fighter_enabled"] = true;
            doc["fighter_interval_sec"] = fighterInst->config.getInt("fighter_interval_sec");
        }

        // Environment & Audio
        doc["temp_unit"] = snap.system.unit;
        doc["temp_offset"] = snap.system.temp_offset;
        
        auto visInst = getInst("visualizer_main");
        if (visInst) {
            doc["visualizer_enabled"] = visInst->config.getBool("enabled");
            doc["visualizer_mode"] = visInst->config.getString("mode");
            doc["mic_gain"] = visInst->config.getFloat("gain");
            doc["db_calibration"] = visInst->config.getFloat("db_calibration");
        }

        doc["sensor_available"] = hardwareHAL.isTempSensorAvailable();
        doc["audio_available"] = hardwareHAL.isAudioAvailable();
        doc["psram_available"] = hardwareHAL.capabilities().hasPsram;

        // Clock
        auto clockInst = getInst("clock_main");
        if (clockInst) {
            doc["clock_font"] = clockInst->config.getInt("clock_font");
            doc["clock_size"] = clockInst->config.getInt("clock_size");
            doc["clock_theme"] = clockInst->config.getInt("clock_theme");
            doc["clock_offset_x"] = clockInst->config.getInt("clock_offset_x");
            doc["clock_offset_y"] = clockInst->config.getInt("clock_offset_y");
            doc["clock_color_1"] = clockInst->config.getString("clock_color_1");
            doc["clock_color_2"] = clockInst->config.getString("clock_color_2");
            doc["clock_font_path"] = clockInst->config.getString("clock_font_path");
        }

        // Date
        auto dateInst = getInst("date_main");
        if (dateInst) {
            doc["date_font"] = dateInst->config.getInt("date_font");
            doc["date_size"] = dateInst->config.getInt("date_size");
            doc["date_theme"] = dateInst->config.getInt("theme");
            doc["date_offset_x"] = dateInst->config.getInt("date_offset_x");
            doc["date_offset_y"] = dateInst->config.getInt("date_offset_y");
            doc["date_format"] = dateInst->config.getString("format");
            doc["date_sprite"] = dateInst->config.getString("background_sprite");
            doc["date_color_1"] = dateInst->config.getString("date_color_1");
            doc["date_color_2"] = dateInst->config.getString("date_color_2");
            doc["date_font_path"] = dateInst->config.getString("date_font_path");
        }

        // Weather
        auto weatherInst = getInst("weather_main");
        if (weatherInst) {
            String wxApiKey = weatherInst->config.getString("api_key");
            doc["weather_api_key"] = wxApiKey;
            doc["weather_api_key_configured"] = wxApiKey.length() > 0;
            doc["weather_city"] = weatherInst->config.getString("city");
            doc["weather_lang"] = weatherInst->config.getString("lang");
            doc["weather_offset_x"] = weatherInst->config.getInt("weather_offset_x");
            doc["weather_offset_y"] = weatherInst->config.getInt("weather_offset_y");
        }

        // System / Time
        doc["lang"] = snap.system.lang;
        doc["timezone"] = snap.system.timezone;
        doc["format_24h"] = snap.system.format24h;

        // Standby
        doc["night_mode_enabled"] = snap.system.night_mode_enabled;
        doc["turn_off_at"] = snap.system.turn_off_at;
        doc["wake_up_at"] = snap.system.wake_up_at;
        doc["night_brightness"] = snap.system.night_brightness;
        doc["idle_fighter_enabled"] = snap.system.idle_fighter_enabled;
        doc["idle_fighter_interval"] = snap.system.idle_fighter_interval;
        doc["idle_fighter_speed"] = snap.system.idle_fighter_speed;
        doc["matrix_power"] = snap.matrix.matrix_power;

        // WiFi
        doc["wifi_ssid"] = snap.wifi.ssid;
        doc["wifi_hostname"] = snap.wifi.hostname;
        doc["api_auth_enabled"] = snap.system.api_auth_enabled;
        doc["api_token_configured"] = snap.system.api_token.length() > 0;
        doc["ota_auto_check"] = snap.system.ota_auto_check;

        // MQTT
        doc["mqtt_enabled"] = snap.mqtt.enabled;
        doc["mqtt_broker"] = snap.mqtt.broker;
        doc["mqtt_port"] = snap.mqtt.port;
        doc["mqtt_user"] = snap.mqtt.user;
        doc["mqtt_pass"] = snap.mqtt.pass;
        doc["mqtt_pass_configured"] = snap.mqtt.pass.length() > 0;
        doc["mqtt_device"] = snap.mqtt.deviceName;
        doc["mqtt_allow_overlay"] = snap.mqtt.allow_overlay;
        doc["mqtt_use_showcase_broker"] = snap.mqtt.use_showcase_broker;
        doc["mqtt_ingame_showcase_enabled"] = snap.mqtt.ingame_showcase_enabled;
        doc["mqtt_ingame_save_to_sd"] = snap.mqtt.ingame_save_to_sd;
        doc["mqtt_ingame_override_existing"] = snap.mqtt.ingame_override_existing;
        doc["mqtt_ingame_cycle_mode"] = snap.mqtt.ingame_cycle_mode;
        doc["mqtt_ingame_marquee_interval_sec"] = snap.mqtt.ingame_marquee_interval_sec;
        doc["mqtt_card_style_source"] = snap.mqtt.card_style_source;
        doc["mqtt_include_card_intro"] = snap.mqtt.include_card_intro;
        doc["mqtt_card_layout"] = snap.mqtt.card_layout;
        doc["mqtt_card_theme"] = snap.mqtt.card_theme;
        doc["mqtt_show_poster"] = snap.mqtt.show_poster;
        doc["mqtt_show_synopsis"] = snap.mqtt.show_synopsis;
        doc["mqtt_text_scroll_speed"] = snap.mqtt.text_scroll_speed;
        doc["mqtt_jacket_panorama"] = snap.mqtt.jacket_panorama;
        doc["mqtt_marquee_panorama"] = snap.mqtt.marquee_panorama;
        doc["mqtt_snapshot_panorama_count"] = snap.mqtt.snapshot_panorama_count;
        doc["mqtt_show_video"] = snap.mqtt.show_video;
        doc["mqtt_video_max_duration_s"] = snap.mqtt.video_max_duration_s;
        doc["mqtt_video_fps"] = snap.mqtt.video_fps;
        doc["mqtt_video_mode"] = snap.mqtt.video_mode;
        doc["mqtt_color_boost"] = snap.mqtt.color_boost;
        doc["mqtt_sync_show_hiscores"] = snap.mqtt.sync_show_hiscores;
        doc["mqtt_sync_show_ra"] = snap.mqtt.sync_show_ra;
        doc["mqtt_sync_celebrate_events"] = snap.mqtt.sync_celebrate_events;
        doc["mqtt_sync_card_duration_sec"] = snap.mqtt.sync_card_duration_sec;
        doc["mqtt_ra_web_api_key"] = snap.mqtt.ra_web_api_key;
        doc["mqtt_auto_sync_console_power"] = snap.mqtt.auto_sync_console_power;
        doc["mqtt_console_host"] = snap.mqtt.console_host;

        // MQTT Data broker (used only while the mqttdata engine is on screen)
        doc["data_mqtt_broker"] = snap.dataMqtt.broker;
        doc["data_mqtt_port"] = snap.dataMqtt.port;
        doc["data_mqtt_user"] = snap.dataMqtt.user;
        doc["data_mqtt_pass"] = snap.dataMqtt.pass;
        doc["data_mqtt_pass_configured"] = snap.dataMqtt.pass.length() > 0;

        // DMD Media Showcase server & MQTT
        doc["showcase_enabled"] = snap.showcase.enabled;
        doc["showcase_server_url"] = snap.showcase.server_url;
        doc["showcase_transport_mode"] = snap.showcase.transport_mode;
        doc["showcase_use_broker"] = snap.showcase.use_showcase_broker;
        doc["showcase_broker_source"] = snap.showcase.mqtt_broker_source;
        doc["showcase_custom_url"] = snap.showcase.mqtt_custom_url;

        response->setLength();
        request->send(response);
    });

    // API: Settings (POST) — saves immediately to SD
    AsyncCallbackJsonWebHandler* settingsHandler = new AsyncCallbackJsonWebHandler("/api/settings", [this](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }
        
        JsonObject doc = json.as<JsonObject>();
        extern ConfigLoader config;
        bool willReboot = (!doc["reboot"].isNull() && doc["reboot"].as<bool>());
        bool cryptoChanged = false;
        bool stockChanged = false;
        bool fighterChanged = false;

        config.mutate([&](ConfigLoader& cfg) {
            // Matrix
            if (!doc["brightness_limit"].isNull()) {
                cfg.matrix.powerLimitPercent = doc["brightness_limit"].as<int>();
                extern MatrixEngine matrixEngine;
                matrixEngine.setBrightness(cfg.matrix.powerLimitPercent);
            }
            if (!doc["color_depth"].isNull()) cfg.matrix.colorDepth = doc["color_depth"].as<int>();
            if (!doc["matrix_chain"].isNull()) cfg.matrix.chainLength = doc["matrix_chain"].as<int>();
            if (!doc["matrix_rows"].isNull()) cfg.matrix.height = doc["matrix_rows"].as<int>();
            if (!doc["matrix_cols"].isNull()) cfg.matrix.width = doc["matrix_cols"].as<int>();
            if (!doc["matrix_rgb_sequence"].isNull()) cfg.matrix.rgbSequence = doc["matrix_rgb_sequence"].as<String>();
            if (!doc["matrix_render_pipeline"].isNull()) {
                cfg.matrix.render_pipeline = doc["matrix_render_pipeline"].as<String>();
            } else if (!doc["matrix_force_single_buffer"].isNull() && doc["matrix_force_single_buffer"].as<bool>()) {
                cfg.matrix.render_pipeline = "canvas_single";
            }
            if (!doc["matrix_limit_refresh_rate_hz"].isNull()) cfg.matrix.limitRefreshRateHz = doc["matrix_limit_refresh_rate_hz"].as<int>();
            if (!doc["matrix_driver_chip"].isNull()) cfg.matrix.driverChip = doc["matrix_driver_chip"].as<String>();
            if (!doc["matrix_clk_phase"].isNull()) cfg.matrix.clkPhase = doc["matrix_clk_phase"].as<bool>();
            if (!doc["matrix_signal_damping"].isNull()) cfg.matrix.signalDamping = doc["matrix_signal_damping"].as<bool>();
            if (!doc["matrix_latch_blanking"].isNull()) cfg.matrix.latchBlanking = doc["matrix_latch_blanking"].as<int>();
            if (!doc["matrix_row_address_mode"].isNull()) cfg.matrix.rowAddressMode = doc["matrix_row_address_mode"].as<int>();
            if (!doc["rotation_offset"].isNull()) {
                cfg.matrix.rotation_offset = doc["rotation_offset"].as<int>();
                displayOrientationManager.setRotationOffset(cfg.matrix.rotation_offset);
            }
            if (!doc["auto_rotate"].isNull()) {
                cfg.matrix.auto_rotate = doc["auto_rotate"].as<bool>();
            }
            if (!doc["slot_transition"].isNull()) {
                cfg.matrix.slot_transition = doc["slot_transition"].as<String>();
                rotationManager->setSlotTransition(cfg.matrix.slot_transition, cfg.matrix.slot_transition_duration_ms);
            }
            if (!doc["slot_transition_duration_ms"].isNull()) {
                cfg.matrix.slot_transition_duration_ms = doc["slot_transition_duration_ms"].as<int>();
                rotationManager->setSlotTransition(cfg.matrix.slot_transition, cfg.matrix.slot_transition_duration_ms);
            }
            if (!doc["rotation_transition"].isNull()) {
                cfg.matrix.rotation_transition = doc["rotation_transition"].as<String>();
                displayOrientationManager.setTransitionEffect(cfg.matrix.rotation_transition);
            }
            if (!doc["rotation_transition_duration_ms"].isNull()) {
                cfg.matrix.rotation_transition_duration_ms = doc["rotation_transition_duration_ms"].as<int>();
                displayOrientationManager.setTransitionDuration(cfg.matrix.rotation_transition_duration_ms);
            }

            auto getInst = [&](const String& id) -> EngineInstance* {
                for (auto& inst : cfg.instances) {
                    if (inst.instance_id == id) return &inst;
                }
                return nullptr;
            };

            auto cryptoInst = getInst("crypto_main");
            if (cryptoInst) {
                if (!doc["crypto_enabled"].isNull()) cryptoInst->config.setBool("enabled", doc["crypto_enabled"].as<bool>());
                if (!doc["crypto_symbols"].isNull()) cryptoInst->config.setString("symbols", doc["crypto_symbols"].as<String>());
                if (!doc["crypto_duration_sec"].isNull()) cryptoInst->config.setInt("duration_sec", doc["crypto_duration_sec"].as<int>());
                if (!doc["crypto_cache_ttl_min"].isNull()) cryptoInst->config.setInt("cache_ttl_min", doc["crypto_cache_ttl_min"].as<int>());
                if (!doc["crypto_currency"].isNull()) cryptoInst->config.setString("currency", doc["crypto_currency"].as<String>());
                cryptoChanged = true;
            }

            auto stockInst = getInst("stock_main");
            if (stockInst) {
                if (!doc["stock_enabled"].isNull()) stockInst->config.setBool("enabled", doc["stock_enabled"].as<bool>());
                if (!doc["stock_symbols"].isNull()) stockInst->config.setString("symbols", doc["stock_symbols"].as<String>());
                if (!doc["stock_duration_sec"].isNull()) stockInst->config.setInt("duration_sec", doc["stock_duration_sec"].as<int>());
                if (!doc["stock_cache_ttl_min"].isNull()) stockInst->config.setInt("cache_ttl_min", doc["stock_cache_ttl_min"].as<int>());
                stockChanged = true;
            }

            auto setRot = [&](const String& id, int dur) {
                for (auto& r : cfg.rotation) if (r.instance_id == id) { r.duration_sec = dur; return; }
            };
            if (!doc["clock_duration_sec"].isNull()) setRot("clock_main", doc["clock_duration_sec"].as<int>());
            if (!doc["date_duration_sec"].isNull()) setRot("date_main", doc["date_duration_sec"].as<int>());
            if (!doc["weather_duration_sec"].isNull()) setRot("weather_main", doc["weather_duration_sec"].as<int>());
            if (!doc["temp_duration_sec"].isNull()) setRot("temp_main", doc["temp_duration_sec"].as<int>());
            if (!doc["decibel_duration_sec"].isNull()) setRot("decibel_main", doc["decibel_duration_sec"].as<int>());
            
            auto fighterInst = getInst("fighter_main");
            if (fighterInst) {
                if (!doc["fighter_interval_sec"].isNull()) fighterInst->config.setInt("fighter_interval_sec", doc["fighter_interval_sec"].as<int>());
                fighterChanged = true;
            }

            if (!doc["temp_unit"].isNull()) cfg.system.unit = doc["temp_unit"].as<String>();
            if (!doc["unit"].isNull()) cfg.system.unit = doc["unit"].as<String>();
            if (!doc["temp_offset"].isNull()) cfg.system.temp_offset = doc["temp_offset"].as<float>();

            auto visInst = getInst("visualizer_main");
            if (visInst) {
                if (!doc["visualizer_enabled"].isNull()) {
                    visInst->config.setBool("enabled", doc["visualizer_enabled"].as<bool>());
                    extern VisualizerEngine* visualizerEngine;
                    if (visualizerEngine) {
                        if (visInst->config.getBool("enabled")) static_cast<IEngine*>(visualizerEngine)->activate();
                        else static_cast<IEngine*>(visualizerEngine)->deactivate();
                    }
                }
                if (!doc["visualizer_mode"].isNull()) {
                    visInst->config.setString("mode", doc["visualizer_mode"].as<String>());
                    extern VisualizerEngine* visualizerEngine;
                    if (visualizerEngine) static_cast<IEngine*>(visualizerEngine)->onConfigChanged(&visInst->config);
                }
                if (!doc["mic_gain"].isNull()) {
                    visInst->config.setString("gain", String(doc["mic_gain"].as<float>()));
                    hardwareHAL.setMicGain(doc["mic_gain"].as<float>());
                }
                if (!doc["db_calibration"].isNull()) visInst->config.setString("db_calibration", String(doc["db_calibration"].as<float>()));
            }

            auto clockInst = getInst("clock_main");
            if (clockInst) {
                bool cChange = false;
                if (!doc["clock_font"].isNull()) { clockInst->config.setInt("clock_font", doc["clock_font"].as<int>()); cChange = true; }
                if (!doc["clock_size"].isNull()) { clockInst->config.setInt("clock_size", doc["clock_size"].as<int>()); cChange = true; }
                if (!doc["clock_offset_x"].isNull()) { clockInst->config.setInt("clock_offset_x", doc["clock_offset_x"].as<int>()); cChange = true; }
                if (!doc["clock_offset_y"].isNull()) { clockInst->config.setInt("clock_offset_y", doc["clock_offset_y"].as<int>()); cChange = true; }
                if (!doc["clock_color_1"].isNull()) { clockInst->config.setString("clock_color_1", doc["clock_color_1"].as<String>()); cChange = true; }
                if (!doc["clock_color_2"].isNull()) { clockInst->config.setString("clock_color_2", doc["clock_color_2"].as<String>()); cChange = true; }
                if (!doc["clock_font_path"].isNull()) { clockInst->config.setString("clock_font_path", doc["clock_font_path"].as<String>()); cChange = true; }
                if (!doc["clock_theme"].isNull()) { clockInst->config.setInt("clock_theme", doc["clock_theme"].as<int>()); cChange = true; }
                
                if (cChange && !willReboot && rotationManager) {
                    rotationManager->notifyConfigChanged("clock_main");
                }
            }

            auto dateInst = getInst("date_main");
            if (dateInst) {
                bool dChange = false;
                if (!doc["date_font"].isNull()) { dateInst->config.setInt("date_font", doc["date_font"].as<int>()); dChange = true; }
                if (!doc["date_size"].isNull()) { dateInst->config.setInt("date_size", doc["date_size"].as<int>()); dChange = true; }
                if (!doc["date_offset_x"].isNull()) { dateInst->config.setInt("date_offset_x", doc["date_offset_x"].as<int>()); dChange = true; }
                if (!doc["date_offset_y"].isNull()) { dateInst->config.setInt("date_offset_y", doc["date_offset_y"].as<int>()); dChange = true; }
                if (!doc["date_format"].isNull()) { dateInst->config.setString("format", doc["date_format"].as<String>()); dChange = true; }
                if (!doc["date_sprite"].isNull()) { dateInst->config.setString("background_sprite", doc["date_sprite"].as<String>()); dChange = true; }
                if (!doc["date_color_1"].isNull()) { dateInst->config.setString("date_color_1", doc["date_color_1"].as<String>()); dChange = true; }
                if (!doc["date_color_2"].isNull()) { dateInst->config.setString("date_color_2", doc["date_color_2"].as<String>()); dChange = true; }
                if (!doc["date_font_path"].isNull()) { dateInst->config.setString("date_font_path", doc["date_font_path"].as<String>()); dChange = true; }
                if (!doc["date_theme"].isNull()) { dateInst->config.setInt("theme", doc["date_theme"].as<int>()); dChange = true; }
                
                if (dChange && !willReboot && rotationManager) {
                    rotationManager->notifyConfigChanged("date_main");
                }
            }

            auto weatherInst = getInst("weather_main");
            if (weatherInst) {
                bool wChange = false;
                if (!doc["weather_api_key"].isNull()) { weatherInst->config.setString("api_key", doc["weather_api_key"].as<String>()); wChange = true; }
                if (!doc["weather_city"].isNull()) { weatherInst->config.setString("city", doc["weather_city"].as<String>()); wChange = true; }
                if (!doc["weather_lang"].isNull()) { weatherInst->config.setString("lang", doc["weather_lang"].as<String>()); wChange = true; }
                if (!doc["weather_offset_x"].isNull()) { weatherInst->config.setInt("weather_offset_x", doc["weather_offset_x"].as<int>()); wChange = true; }
                if (!doc["weather_offset_y"].isNull()) { weatherInst->config.setInt("weather_offset_y", doc["weather_offset_y"].as<int>()); wChange = true; }
                
                if (wChange && !willReboot && rotationManager) {
                    rotationManager->notifyConfigChanged("weather_main");
                }
            }

            if (!doc["lang"].isNull()) {
                String newLang = doc["lang"].as<String>();
                if (newLang != cfg.system.lang) {
                    cfg.system.lang = newLang;
                    if (rotationManager) {
                        for (const auto& inst : cfg.instances) {
                            rotationManager->notifyConfigChanged(inst.instance_id);
                        }
                    }
                }
            }
            if (!doc["night_mode_enabled"].isNull()) cfg.system.night_mode_enabled = doc["night_mode_enabled"].as<bool>();
            if (!doc["turn_off_at"].isNull()) cfg.system.turn_off_at = doc["turn_off_at"].as<String>();
            if (!doc["wake_up_at"].isNull()) cfg.system.wake_up_at = doc["wake_up_at"].as<String>();
            if (!doc["night_brightness"].isNull()) cfg.system.night_brightness = doc["night_brightness"].as<int>();
            if (!doc["idle_fighter_enabled"].isNull()) cfg.system.idle_fighter_enabled = doc["idle_fighter_enabled"].as<bool>();
            if (!doc["idle_fighter_interval"].isNull()) cfg.system.idle_fighter_interval = doc["idle_fighter_interval"].as<int>();
            if (!doc["idle_fighter_speed"].isNull()) cfg.system.idle_fighter_speed = doc["idle_fighter_speed"].as<int>();

            if (!doc["timezone"].isNull()) {
                cfg.system.timezone = doc["timezone"].as<String>();
                configTzTime(getPosixTimezone(cfg.system.timezone).c_str(), "pool.ntp.org");
            }
            if (!doc["format_24h"].isNull()) cfg.system.format24h = doc["format_24h"].as<bool>();

            if (!doc["wifi_ssid"].isNull()) cfg.wifi.ssid = (const char*)doc["wifi_ssid"];
            if (!doc["wifi_password"].isNull() && String((const char*)doc["wifi_password"]) != "") cfg.wifi.password = (const char*)doc["wifi_password"];
            if (!doc["wifi_hostname"].isNull()) cfg.wifi.hostname = (const char*)doc["wifi_hostname"];

            if (!doc["mqtt_enabled"].isNull()) {
                cfg.mqtt.enabled = (bool)doc["mqtt_enabled"];
            }
            if (!doc["mqtt_broker"].isNull()) {
                String newBroker = (const char*)doc["mqtt_broker"];
                if (newBroker != cfg.mqtt.broker) willReboot = true;
                cfg.mqtt.broker = newBroker;
            }
            if (!doc["mqtt_port"].isNull()) {
                int newPort = (int)doc["mqtt_port"];
                if (newPort != cfg.mqtt.port) willReboot = true;
                cfg.mqtt.port = newPort;
            }
            if (!doc["mqtt_user"].isNull()) cfg.mqtt.user = (const char*)doc["mqtt_user"];
            if (!doc["mqtt_pass"].isNull()) cfg.mqtt.pass = (const char*)doc["mqtt_pass"];
            if (!doc["mqtt_device"].isNull()) cfg.mqtt.deviceName = (const char*)doc["mqtt_device"];
            if (!doc["mqtt_allow_overlay"].isNull()) cfg.mqtt.allow_overlay = (bool)doc["mqtt_allow_overlay"];
            if (!doc["mqtt_use_showcase_broker"].isNull()) cfg.mqtt.use_showcase_broker = (bool)doc["mqtt_use_showcase_broker"];
            if (!doc["mqtt_ingame_showcase_enabled"].isNull()) cfg.mqtt.ingame_showcase_enabled = (bool)doc["mqtt_ingame_showcase_enabled"];
            if (!doc["mqtt_ingame_save_to_sd"].isNull()) cfg.mqtt.ingame_save_to_sd = (bool)doc["mqtt_ingame_save_to_sd"];
            if (!doc["mqtt_ingame_override_existing"].isNull()) cfg.mqtt.ingame_override_existing = (bool)doc["mqtt_ingame_override_existing"];
            if (!doc["mqtt_ingame_cycle_mode"].isNull()) cfg.mqtt.ingame_cycle_mode = doc["mqtt_ingame_cycle_mode"].as<String>();
            if (!doc["mqtt_ingame_marquee_interval_sec"].isNull()) cfg.mqtt.ingame_marquee_interval_sec = doc["mqtt_ingame_marquee_interval_sec"].as<int>();
            if (!doc["mqtt_card_style_source"].isNull()) cfg.mqtt.card_style_source = doc["mqtt_card_style_source"].as<String>();
            if (!doc["mqtt_include_card_intro"].isNull()) cfg.mqtt.include_card_intro = doc["mqtt_include_card_intro"].as<bool>();
            if (!doc["mqtt_card_layout"].isNull()) cfg.mqtt.card_layout = doc["mqtt_card_layout"].as<String>();
            if (!doc["mqtt_card_theme"].isNull()) cfg.mqtt.card_theme = doc["mqtt_card_theme"].as<String>();
            if (!doc["mqtt_show_poster"].isNull()) cfg.mqtt.show_poster = doc["mqtt_show_poster"].as<bool>();
            if (!doc["mqtt_show_synopsis"].isNull()) cfg.mqtt.show_synopsis = doc["mqtt_show_synopsis"].as<bool>();
            if (!doc["mqtt_text_scroll_speed"].isNull()) cfg.mqtt.text_scroll_speed = doc["mqtt_text_scroll_speed"].as<String>();
            if (!doc["mqtt_jacket_panorama"].isNull()) cfg.mqtt.jacket_panorama = doc["mqtt_jacket_panorama"].as<bool>();
            if (!doc["mqtt_marquee_panorama"].isNull()) cfg.mqtt.marquee_panorama = doc["mqtt_marquee_panorama"].as<bool>();
            if (!doc["mqtt_snapshot_panorama_count"].isNull()) cfg.mqtt.snapshot_panorama_count = doc["mqtt_snapshot_panorama_count"].as<int>();
            if (!doc["mqtt_show_video"].isNull()) cfg.mqtt.show_video = doc["mqtt_show_video"].as<bool>();
            if (!doc["mqtt_video_max_duration_s"].isNull()) cfg.mqtt.video_max_duration_s = doc["mqtt_video_max_duration_s"].as<int>();
            if (!doc["mqtt_video_fps"].isNull()) cfg.mqtt.video_fps = doc["mqtt_video_fps"].as<int>();
            if (!doc["mqtt_video_mode"].isNull()) cfg.mqtt.video_mode = doc["mqtt_video_mode"].as<String>();
            if (!doc["mqtt_color_boost"].isNull()) cfg.mqtt.color_boost = doc["mqtt_color_boost"].as<String>();
            if (!doc["mqtt_sync_show_hiscores"].isNull()) cfg.mqtt.sync_show_hiscores = doc["mqtt_sync_show_hiscores"].as<bool>();
            if (!doc["mqtt_sync_show_ra"].isNull()) cfg.mqtt.sync_show_ra = doc["mqtt_sync_show_ra"].as<bool>();
            if (!doc["mqtt_sync_celebrate_events"].isNull()) cfg.mqtt.sync_celebrate_events = doc["mqtt_sync_celebrate_events"].as<bool>();
            if (!doc["mqtt_sync_card_duration_sec"].isNull()) cfg.mqtt.sync_card_duration_sec = doc["mqtt_sync_card_duration_sec"].as<int>();
            if (!doc["mqtt_ra_web_api_key"].isNull()) cfg.mqtt.ra_web_api_key = doc["mqtt_ra_web_api_key"].as<String>();
            if (!doc["mqtt_auto_sync_console_power"].isNull()) cfg.mqtt.auto_sync_console_power = doc["mqtt_auto_sync_console_power"].as<bool>();
            if (!doc["mqtt_console_host"].isNull()) cfg.mqtt.console_host = doc["mqtt_console_host"].as<String>();
            if (!doc["ota_auto_check"].isNull()) cfg.system.ota_auto_check = doc["ota_auto_check"].as<bool>();
            ConfigSanitizer::sanitize(cfg);
            // Read when the mqttdata engine next connects: no reboot.
            if (!doc["data_mqtt_broker"].isNull()) cfg.dataMqtt.broker = (const char*)doc["data_mqtt_broker"];
            if (!doc["data_mqtt_port"].isNull()) cfg.dataMqtt.port = (int)doc["data_mqtt_port"];
            if (!doc["data_mqtt_user"].isNull()) cfg.dataMqtt.user = (const char*)doc["data_mqtt_user"];
            if (!doc["data_mqtt_pass"].isNull()) cfg.dataMqtt.pass = (const char*)doc["data_mqtt_pass"];
            // Showcase server & MQTT
            if (!doc["showcase_enabled"].isNull()) cfg.showcase.enabled = (bool)doc["showcase_enabled"];
            if (!doc["showcase_server_url"].isNull()) cfg.showcase.server_url = normalizeMdnsEndpointUrl(String((const char*)doc["showcase_server_url"]), true);
            if (!doc["showcase_transport_mode"].isNull()) cfg.showcase.transport_mode = normalizeShowcaseTransportMode(String((const char*)doc["showcase_transport_mode"]));
            if (!doc["showcase_use_broker"].isNull()) cfg.showcase.use_showcase_broker = (bool)doc["showcase_use_broker"];
            if (!doc["showcase_broker_source"].isNull()) cfg.showcase.mqtt_broker_source = (const char*)doc["showcase_broker_source"];
            if (!doc["showcase_custom_url"].isNull()) cfg.showcase.mqtt_custom_url = normalizeMdnsEndpointUrl(String((const char*)doc["showcase_custom_url"]), false);
            if (!doc["api_auth_enabled"].isNull()) cfg.system.api_auth_enabled = doc["api_auth_enabled"].as<bool>();
            if (!doc["api_token"].isNull()) {
                String newTok = doc["api_token"].as<String>();
                if (newTok.length() > 0) {
                    cfg.system.api_token = newTok;
                } else if (!cfg.system.api_auth_enabled) {
                    cfg.system.api_token = "";
                }
            }
            ConfigSanitizer::sanitizeInstances(cfg);
        });

        bool saved = config.saveToSD("/config.json");
        if (!saved) willReboot = false;   // a reboot now would discard the change

        if (rotationManager && !willReboot) {
            ConfigSnapshotGuard guard = config.acquireSnapshot();
            for (const auto& inst : guard->instances) {
                rotationManager->notifyConfigChanged(inst.instance_id);
            }
        }

        if (!saved) { sendConfigSaveFailed(request); return; }
        if (willReboot) {
            request->send(200, "application/json", "{\"status\":\"rebooting\"}");
            xTaskCreatePinnedToCore([](void *param) {
                vTaskDelay(pdMS_TO_TICKS(500));
                ESP.restart();
                vTaskDelete(nullptr);
            }, "settings_reboot", 2048, nullptr, 1, nullptr, 0);
        } else {
            request->send(200, "application/json", "{\"status\":\"success\"}");
        }
    });
  server.addHandler(settingsHandler);
#endif
    
    // API: Get Selected GIF Playlist
    server.on("/api/playlists/selected", HTTP_GET, [](AsyncWebServerRequest *request){
        bool exists = false;
        String content = "";
        if (xSemaphoreTake(sdMutex, portMAX_DELAY)) {
            FsFile f = sd.open("/playlists_selected.json", FILE_OPEN_READ);
            if (f) {
                exists = true;
                content = f.readString();
                f.close();
            }
            xSemaphoreGive(sdMutex);
        }
        if (exists && content.length() > 0) {
            request->send(200, "application/json", content);
        } else {
            request->send(200, "application/json", "{\"playlists\":[]}");
        }
    });
    
    // API: Save Selected GIF Playlists — write directly to SD


    // API: Send Marquee Message
    AsyncCallbackJsonWebHandler* msgHandler = new AsyncCallbackJsonWebHandler("/api/message", [this](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }
        JsonObject doc = json.as<JsonObject>();
        
        MessageConfig cfg;
        cfg.text = doc["text"] | "Hello";
        
        if (doc["color"].is<const char*>()) {
            const char* hex = doc["color"].as<const char*>();
            if (hex[0] == '#') hex++;
            long val = strtol(hex, NULL, 16);
            extern MatrixEngine matrixEngine;
            cfg.color = matrixEngine.getDisplay() ? matrixEngine.getDisplay()->color565((val >> 16) & 0xFF, (val >> 8) & 0xFF, val & 0xFF) : 0xFFFF;
        } else {
            cfg.color = doc["color"] | 63488;
        }
        
        cfg.size = doc["size"] | 2;
        
        String dir = doc["direction"] | "rtl";
        if (dir == "left") dir = "rtl";
        else if (dir == "right") dir = "ltr";
        else if (dir == "down") dir = "ttb";
        else if (dir == "up") dir = "btt";
        cfg.direction = dir;
        
        cfg.speed = doc["speed"] | 30;
        cfg.timeoutSeconds = doc["timeoutSeconds"] | 30;
        
        if (msg) msg->displayMessage(cfg);
        request->send(200, "application/json", "{\"success\":true}");
    });
    server.addHandler(msgHandler);

    // API: Toggle Panel Power
    AsyncCallbackJsonWebHandler* powerHandler = new AsyncCallbackJsonWebHandler("/api/system/power", [this](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }
        JsonObject doc = json.as<JsonObject>();
        extern ConfigLoader config;
        
        if (!doc["state"].isNull()) {
            config.mutate([&](ConfigLoader& cfg) {
                cfg.matrix.matrix_power = doc["state"].as<bool>();
            });
        }
        SpiRamJsonDocument resp(1024);
        resp["status"] = "success";
        resp["matrix_power"] = config.acquireSnapshot()->matrix.matrix_power;
        sendJsonResponse(request, resp);
    });
    server.addHandler(powerHandler);

    server.on("/api/system/power", HTTP_GET, [this](AsyncWebServerRequest *request){
        extern ConfigLoader config;
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        SpiRamJsonDocument resp(256);
        resp["status"] = "success";
        resp["matrix_power"] = guard->matrix.matrix_power;
        sendJsonResponse(request, resp);
    });

    // API: Set/Get Matrix Brightness
    AsyncCallbackJsonWebHandler* brightHandler = new AsyncCallbackJsonWebHandler("/api/system/brightness", [this](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }
        JsonObject doc = json.as<JsonObject>();
        extern ConfigLoader config;
        int b = -1;
        if (!doc["brightness"].isNull()) b = doc["brightness"].as<int>();
        else if (!doc["brightness_limit"].isNull()) b = doc["brightness_limit"].as<int>();
        else if (!doc["day_brightness"].isNull()) b = doc["day_brightness"].as<int>();
        else if (!doc["value"].isNull()) b = doc["value"].as<int>();

        if (b < 1 || b > 100) {
            request->send(400, "application/json", "{\"error\":\"Brightness must be between 1 and 100\"}");
            return;
        }

        config.mutate([&](ConfigLoader& cfg) {
            cfg.matrix.powerLimitPercent = b;
        });
        extern MatrixEngine matrixEngine;
        matrixEngine.setBrightness((uint8_t)b);
        config.saveDomainsToSD(CONFIG_DOMAIN_HARDWARE, "/config.json");

        SpiRamJsonDocument resp(256);
        resp["status"] = "success";
        resp["brightness"] = b;
        sendJsonResponse(request, resp);
    });
    server.addHandler(brightHandler);

    server.on("/api/system/brightness", HTTP_GET, [this](AsyncWebServerRequest *request){
        extern ConfigLoader config;
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        SpiRamJsonDocument resp(256);
        resp["status"] = "success";
        resp["brightness"] = guard->matrix.powerLimitPercent;
        sendJsonResponse(request, resp);
    });

    // API: System Time Synchronization
    AsyncCallbackJsonWebHandler* timeHandler = new AsyncCallbackJsonWebHandler("/api/system/time", [this](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }
        JsonObject doc = json.as<JsonObject>();
        if (!doc["epoch"].isNull()) {
            time_t epoch = (time_t)doc["epoch"].as<uint32_t>();
            struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
            settimeofday(&tv, nullptr);
            LOGI("System", "System time manually synchronized to epoch %lu", (unsigned long)epoch);
        }
        if (!doc["timezone"].isNull()) {
            String tz = doc["timezone"].as<String>();
            configTzTime(getPosixTimezone(tz).c_str(), "pool.ntp.org");
        }
        struct tm timeinfo;
        bool hasTime = getLocalTime(&timeinfo, 0);
        char timeBuf[32] = {0};
        if (hasTime) {
            strftime(timeBuf, sizeof(timeBuf), "%H:%M:%S", &timeinfo);
        }
        SpiRamJsonDocument resp(256);
        resp["status"] = "success";
        resp["time_synced"] = hasTime;
        resp["current_time"] = hasTime ? timeBuf : "--:--:--";
        sendJsonResponse(request, resp);
    });
    server.addHandler(timeHandler);

    server.on("/api/system/time", HTTP_GET, [this](AsyncWebServerRequest *request){
        struct tm timeinfo;
        bool hasTime = getLocalTime(&timeinfo, 0);
        char timeBuf[32] = {0};
        if (hasTime) {
            strftime(timeBuf, sizeof(timeBuf), "%H:%M:%S", &timeinfo);
        }
        SpiRamJsonDocument resp(256);
        resp["status"] = "success";
        resp["time_synced"] = hasTime;
        resp["current_time"] = hasTime ? timeBuf : "--:--:--";
        sendJsonResponse(request, resp);
    });

    // API: System settings (GET /api/system?section=system|matrix|mqtt|wifi|hardware)
    ArRequestHandlerFunction handleSystemSettingsGet = [](AsyncWebServerRequest *request){
        String section = "";
        if (request->hasParam("section")) {
            section = request->getParam("section")->value();
            section.toLowerCase();
        }
        const size_t minLargest8 = section.isEmpty() ? 8192U : 6144U;
        const size_t minFree8 = section.isEmpty() ? 18432U : 14336U;
        if (deferForWebUiSyncIfLowHeap(request, minLargest8, minFree8)) return;

        extern ConfigLoader config;
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        const ConfigSnapshot& snap = guard.get();

        size_t docCap = section.isEmpty() ? 6144 : 2048;
        SpiRamJsonDocument doc(docCap);

        if (section.isEmpty() || section == "system") {
            JsonObject sys = section.isEmpty() ? doc.createNestedObject("system") : doc.to<JsonObject>();
            sys["lang"] = snap.system.lang.length() > 0 ? snap.system.lang : "fr";
            sys["timezone"] = snap.system.timezone;
            sys["format_24h"] = snap.system.format24h;
            sys["unit"] = snap.system.unit;
            sys["temp_unit"] = snap.system.unit;
            sys["temp_offset"] = snap.system.temp_offset;
            sys["night_mode_enabled"] = snap.system.night_mode_enabled;
            sys["turn_off_at"] = snap.system.turn_off_at;
            sys["wake_up_at"] = snap.system.wake_up_at;
            sys["night_brightness"] = snap.system.night_brightness;
            sys["day_brightness"] = snap.matrix.powerLimitPercent;
            sys["brightness_limit"] = snap.matrix.powerLimitPercent;
            sys["brightness"] = snap.matrix.powerLimitPercent;
            sys["matrix_power"] = snap.matrix.matrix_power;
            sys["idle_fighter_enabled"] = snap.system.idle_fighter_enabled;
            sys["idle_fighter_interval"] = snap.system.idle_fighter_interval;
            sys["idle_fighter_speed"] = snap.system.idle_fighter_speed;
            sys["api_auth_enabled"] = snap.system.api_auth_enabled;
            sys["api_token_configured"] = snap.system.api_token.length() > 0;
            sys["ota_auto_check"] = snap.system.ota_auto_check;

            struct tm timeinfo;
            bool hasTime = getLocalTime(&timeinfo, 0);
            char timeBuf[32] = {0};
            if (hasTime) {
                strftime(timeBuf, sizeof(timeBuf), "%H:%M:%S", &timeinfo);
            }
            sys["time_synced"] = hasTime;
            sys["current_time"] = hasTime ? timeBuf : "--:--:--";
            bool isNight = false;
            if (snap.system.night_mode_enabled && hasTime) {
                int now_min = timeinfo.tm_hour * 60 + timeinfo.tm_min;
                int off_h = 23, off_m = 0, wake_h = 7, wake_m = 0;
                sscanf(snap.system.turn_off_at.c_str(), "%d:%d", &off_h, &off_m);
                sscanf(snap.system.wake_up_at.c_str(), "%d:%d", &wake_h, &wake_m);
                int off_min = off_h * 60 + off_m;
                int wake_min = wake_h * 60 + wake_m;
                if (off_min > wake_min) isNight = (now_min >= off_min || now_min < wake_min);
                else isNight = (now_min >= off_min && now_min < wake_min);
            }
            sys["is_night_mode"] = isNight;
        }

        if (section.isEmpty() || section == "matrix") {
            JsonObject mat = section.isEmpty() ? doc.createNestedObject("matrix") : doc.to<JsonObject>();
            mat["height"] = snap.matrix.height;
            mat["width"] = snap.matrix.width;
            mat["chain_length"] = snap.matrix.chainLength;
            mat["parallel"] = 1;
            mat["driver_chip"] = snap.matrix.driverChip;
            mat["row_address_mode"] = snap.matrix.rowAddressMode;
            mat["rgb_sequence"] = snap.matrix.rgbSequence;
            mat["color_depth"] = snap.matrix.colorDepth;
            mat["pwm_bits"] = snap.matrix.colorDepth;
            mat["dynamic_color_depth"] = snap.matrix.dynamicColorDepth;
            mat["limit_refresh_rate_hz"] = snap.matrix.limitRefreshRateHz;
            mat["clk_phase"] = snap.matrix.clkPhase;
            mat["signal_damping"] = snap.matrix.signalDamping;
            mat["latch_blanking"] = snap.matrix.latchBlanking;
            mat["render_pipeline"] = snap.matrix.render_pipeline;
            mat["rotation_offset"] = snap.matrix.rotation_offset;
            mat["rotation"] = snap.matrix.rotation_offset;
            mat["auto_rotate"] = snap.matrix.auto_rotate;
            mat["rotation_transition"] = snap.matrix.rotation_transition;
            mat["rotation_transition_duration_ms"] = snap.matrix.rotation_transition_duration_ms;
            mat["slot_transition"] = snap.matrix.slot_transition;
            mat["slot_transition_duration_ms"] = snap.matrix.slot_transition_duration_ms;
            mat["matrix_power"] = snap.matrix.matrix_power;
            mat["brightness"] = snap.matrix.powerLimitPercent;
            mat["power_limit_percent"] = snap.matrix.powerLimitPercent;
            const auto& dispCaps = BoardProfile::current().display();
            mat["max_width"] = dispCaps.maxWidth;
            mat["max_height"] = dispCaps.maxHeight;
            const auto& rec = app.getMatrixRecoveryStatus();
            mat["safe_mode"] = rec.safeModeActive;
            mat["headless_mode"] = rec.headlessMode;
            mat["safe_mode_reason"] = rec.reason;
            if (rec.safeModeActive) {
                mat["rejected_width"] = rec.rejectedWidth;
                mat["rejected_height"] = rec.rejectedHeight;
                mat["rejected_chain_length"] = rec.rejectedChain;
                mat["rejected_color_depth"] = rec.rejectedColorDepth;
                mat["rejected_latch_blanking"] = rec.rejectedLatchBlanking;
            }
        }

        if (section.isEmpty() || section == "mqtt") {
            JsonObject mqtt = section.isEmpty() ? doc.createNestedObject("mqtt") : doc.to<JsonObject>();
            mqtt["enabled"] = snap.mqtt.enabled;
            mqtt["broker"] = snap.mqtt.broker;
            mqtt["port"] = snap.mqtt.port;
            mqtt["user"] = snap.mqtt.user;
            mqtt["pass"] = snap.mqtt.pass;
            mqtt["mqtt_pass_configured"] = snap.mqtt.pass.length() > 0;
            mqtt["device_name"] = snap.mqtt.deviceName;
            mqtt["allow_overlay"] = snap.mqtt.allow_overlay;
            mqtt["use_showcase_broker"] = snap.mqtt.use_showcase_broker;
            mqtt["ingame_showcase_enabled"] = snap.mqtt.ingame_showcase_enabled;
            mqtt["ingame_save_to_sd"] = snap.mqtt.ingame_save_to_sd;
            mqtt["ingame_override_existing"] = snap.mqtt.ingame_override_existing;
            mqtt["ingame_cycle_mode"] = snap.mqtt.ingame_cycle_mode;
            mqtt["ingame_marquee_interval_sec"] = snap.mqtt.ingame_marquee_interval_sec;
            mqtt["card_style_source"] = snap.mqtt.card_style_source;
            mqtt["include_card_intro"] = snap.mqtt.include_card_intro;
            mqtt["card_layout"] = snap.mqtt.card_layout;
            mqtt["card_theme"] = snap.mqtt.card_theme;
            mqtt["show_poster"] = snap.mqtt.show_poster;
            mqtt["show_synopsis"] = snap.mqtt.show_synopsis;
            mqtt["text_scroll_speed"] = snap.mqtt.text_scroll_speed;
            mqtt["jacket_panorama"] = snap.mqtt.jacket_panorama;
            mqtt["marquee_panorama"] = snap.mqtt.marquee_panorama;
            mqtt["snapshot_panorama_count"] = snap.mqtt.snapshot_panorama_count;
            mqtt["show_video"] = snap.mqtt.show_video;
            mqtt["video_max_duration_s"] = snap.mqtt.video_max_duration_s;
            mqtt["video_fps"] = snap.mqtt.video_fps;
            mqtt["video_mode"] = snap.mqtt.video_mode;
            mqtt["color_boost"] = snap.mqtt.color_boost;
            mqtt["sync_show_hiscores"] = snap.mqtt.sync_show_hiscores;
            mqtt["sync_show_ra"] = snap.mqtt.sync_show_ra;
            mqtt["sync_celebrate_events"] = snap.mqtt.sync_celebrate_events;
            mqtt["sync_card_duration_sec"] = snap.mqtt.sync_card_duration_sec;
            mqtt["ra_web_api_key"] = snap.mqtt.ra_web_api_key;
            mqtt["auto_sync_console_power"] = snap.mqtt.auto_sync_console_power;
            mqtt["console_host"] = snap.mqtt.console_host;
        }

        if (section.isEmpty() || section == "data_mqtt") {
            JsonObject dmq = section.isEmpty() ? doc.createNestedObject("data_mqtt") : doc.to<JsonObject>();
            dmq["broker"] = snap.dataMqtt.broker;
            dmq["port"] = snap.dataMqtt.port;
            dmq["user"] = snap.dataMqtt.user;
            dmq["pass"] = snap.dataMqtt.pass;
            dmq["data_mqtt_pass_configured"] = snap.dataMqtt.pass.length() > 0;
        }

        if (section.isEmpty() || section == "showcase") {
            JsonObject sc = section.isEmpty() ? doc.createNestedObject("showcase") : doc.to<JsonObject>();
            sc["enabled"] = snap.showcase.enabled;
            sc["server_url"] = snap.showcase.server_url;
            sc["transport_mode"] = snap.showcase.transport_mode;
            sc["use_showcase_broker"] = snap.showcase.use_showcase_broker;
            sc["mqtt_broker_source"] = snap.showcase.mqtt_broker_source;
            sc["mqtt_custom_url"] = snap.showcase.mqtt_custom_url;
        }

        if (section.isEmpty() || section == "wifi") {
            JsonObject wifi = section.isEmpty() ? doc.createNestedObject("wifi") : doc.to<JsonObject>();
            wifi["ssid"] = snap.wifi.ssid;
            wifi["hostname"] = snap.wifi.hostname;
        }

        if (section.isEmpty() || section == "hardware") {
            JsonObject hw = section.isEmpty() ? doc.createNestedObject("hardware") : doc.to<JsonObject>();
            const auto& caps = hardwareHAL.capabilities();
            hw["profile"] = (caps.profile == HwProfile::WAVESHARE_S3) ? "WAVESHARE_S3" : "ESP32_STD";
            hw["board_env"] = currentBoardEnv();
            hw["profile_label"] = BoardProfile::current().name();
            hw["flash_bytes"] = BoardProfile::current().memory().flashBytes;
            JsonObject psramObj = hw.createNestedObject("psram");
            psramObj["available"] = caps.hasPsram;
            psramObj["bytes"] = caps.psramBytes;
            hw["microphone"] = caps.hasMicrophone;
            hw["temperature_sensor"] = caps.hasTempSensor;
            hw["gyroscope"] = gyroHAL.isAvailable();
            JsonObject capabilitiesObj = hw.createNestedObject("capabilities");
            JsonObject httpObj = capabilitiesObj.createNestedObject("http");
            httpObj["recommendedConcurrency"] = (caps.profile == HwProfile::WAVESHARE_S3) ? 3 : 1;
        }

        if (section.isEmpty()) {
            doc["api_auth_enabled"] = snap.system.api_auth_enabled;
            doc["api_token_configured"] = snap.system.api_token.length() > 0;
        }

        sendJsonResponse(request, doc);
    };
    server.on("/api/system", HTTP_GET, handleSystemSettingsGet);
#if !AM_CAP_PSRAM_FEATURES
    server.on("/api/settings", HTTP_GET, handleSystemSettingsGet);
#endif

    // API: System settings update (POST /api/system, plus legacy POST /api/settings alias on non-PSRAM)
    auto handleSystemSettingsPost = [this](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }
        JsonObject doc = json.as<JsonObject>();
        extern ConfigLoader config;
        if (doc.containsKey("matrix") && doc["matrix"].is<JsonObject>()) {
            JsonObject matCheck = doc["matrix"].as<JsonObject>();
            ConfigSnapshotGuard snapGuard = config.acquireSnapshot();
            int candW = !matCheck["width"].isNull() ? matCheck["width"].as<int>() : snapGuard->matrix.width;
            int candH = !matCheck["height"].isNull() ? matCheck["height"].as<int>() : snapGuard->matrix.height;
            int candC = !matCheck["chain_length"].isNull() ? matCheck["chain_length"].as<int>() : snapGuard->matrix.chainLength;
            const auto& dispCaps = BoardProfile::current().display();
            uint32_t totalW = (candW > 0 && candC > 0) ? (static_cast<uint32_t>(candW) * static_cast<uint32_t>(candC)) : 0U;
            uint32_t totalH = (candH > 0) ? static_cast<uint32_t>(candH) : 0U;
            if (candW < 16 || candH < 16 || candC < 1 || totalW > dispCaps.maxWidth || totalH > dispCaps.maxHeight) {
                char errBuf[192];
                snprintf(
                    errBuf,
                    sizeof(errBuf),
                    "{\"error\":\"Requested matrix geometry (%dx%d Chain %d = %ux%u) exceeds board hardware limit (%ux%u)\"}",
                    candW, candH, candC, (unsigned)totalW, (unsigned)totalH,
                    (unsigned)dispCaps.maxWidth, (unsigned)dispCaps.maxHeight
                );
                request->send(400, "application/json", errBuf);
                return;
            }
        }

        bool changed = false;
        bool willReboot = false;
        if (doc.containsKey("reboot") && doc["reboot"].as<bool>()) willReboot = true;
        bool langChanged = false;
        uint8_t domainMask = 0;

        config.mutate([&](ConfigLoader& cfg) {
            JsonObject sys = doc.containsKey("system") ? doc["system"].as<JsonObject>() : doc;
            if (!sys["lang"].isNull()) {
                String newLang = sys["lang"].as<String>();
                if (newLang != cfg.system.lang) {
                    cfg.system.lang = newLang;
                    changed = true;
                    langChanged = true;
                    domainMask |= CONFIG_DOMAIN_SYSTEM;
                }
            }
            if (!sys["timezone"].isNull()) {
                cfg.system.timezone = sys["timezone"].as<String>();
                configTzTime(getPosixTimezone(cfg.system.timezone).c_str(), "pool.ntp.org");
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["format_24h"].isNull()) {
                cfg.system.format24h = sys["format_24h"].as<bool>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["unit"].isNull()) {
                cfg.system.unit = sys["unit"].as<String>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["temp_unit"].isNull()) {
                cfg.system.unit = sys["temp_unit"].as<String>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["temp_offset"].isNull()) {
                cfg.system.temp_offset = sys["temp_offset"].as<float>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["night_mode_enabled"].isNull()) {
                cfg.system.night_mode_enabled = sys["night_mode_enabled"].as<bool>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["turn_off_at"].isNull()) {
                cfg.system.turn_off_at = sys["turn_off_at"].as<String>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["wake_up_at"].isNull()) {
                cfg.system.wake_up_at = sys["wake_up_at"].as<String>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["night_brightness"].isNull()) {
                cfg.system.night_brightness = sys["night_brightness"].as<int>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["brightness_limit"].isNull() || !sys["brightness"].isNull() || !sys["day_brightness"].isNull()) {
                int b = !sys["brightness_limit"].isNull() ? sys["brightness_limit"].as<int>() : (!sys["brightness"].isNull() ? sys["brightness"].as<int>() : sys["day_brightness"].as<int>());
                if (b < 1) b = 1;
                if (b > 100) b = 100;
                cfg.matrix.powerLimitPercent = b;
                extern MatrixEngine matrixEngine;
                matrixEngine.setBrightness(b);
                changed = true;
                domainMask |= CONFIG_DOMAIN_HARDWARE;
            }
            if (!sys["idle_fighter_enabled"].isNull()) {
                cfg.system.idle_fighter_enabled = sys["idle_fighter_enabled"].as<bool>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["idle_fighter_interval"].isNull()) {
                cfg.system.idle_fighter_interval = sys["idle_fighter_interval"].as<int>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["idle_fighter_speed"].isNull()) {
                cfg.system.idle_fighter_speed = sys["idle_fighter_speed"].as<int>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["api_auth_enabled"].isNull()) {
                cfg.system.api_auth_enabled = sys["api_auth_enabled"].as<bool>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["ota_auto_check"].isNull()) {
                cfg.system.ota_auto_check = sys["ota_auto_check"].as<bool>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_SYSTEM;
            }
            if (!sys["api_token"].isNull()) {
                String newTok = sys["api_token"].as<String>();
                if (newTok.length() > 0) {
                    cfg.system.api_token = newTok;
                    changed = true;
                    domainMask |= CONFIG_DOMAIN_SYSTEM;
                } else if (!cfg.system.api_auth_enabled && cfg.system.api_token.length() > 0) {
                    cfg.system.api_token = "";
                    changed = true;
                    domainMask |= CONFIG_DOMAIN_SYSTEM;
                }
            }

            // Parse screen rotation, transition, and slot transition at root level or in matrix
            auto parseRotationVal = [](int r) -> int {
                if (r == 90) return 1;
                if (r == 180) return 2;
                if (r == 270) return 3;
                return (r % 4 + 4) % 4;
            };

            int rootRot = -1;
            if (!doc["rotation"].isNull()) rootRot = doc["rotation"].as<int>();
            else if (!doc["rotation_offset"].isNull()) rootRot = doc["rotation_offset"].as<int>();
            if (rootRot >= 0) {
                cfg.matrix.rotation_offset = parseRotationVal(rootRot);
                displayOrientationManager.setRotationOffset(cfg.matrix.rotation_offset);
                changed = true;
                domainMask |= CONFIG_DOMAIN_HARDWARE;
            }

            if (!doc["transition_effect"].isNull()) {
                cfg.matrix.rotation_transition = doc["transition_effect"].as<String>();
                displayOrientationManager.setTransitionEffect(cfg.matrix.rotation_transition);
                changed = true;
                domainMask |= CONFIG_DOMAIN_HARDWARE;
            } else if (!doc["rotation_transition"].isNull()) {
                cfg.matrix.rotation_transition = doc["rotation_transition"].as<String>();
                displayOrientationManager.setTransitionEffect(cfg.matrix.rotation_transition);
                changed = true;
                domainMask |= CONFIG_DOMAIN_HARDWARE;
            }

            if (!doc["transition_duration_ms"].isNull()) {
                cfg.matrix.rotation_transition_duration_ms = doc["transition_duration_ms"].as<int>();
                displayOrientationManager.setTransitionDuration(cfg.matrix.rotation_transition_duration_ms);
                changed = true;
                domainMask |= CONFIG_DOMAIN_HARDWARE;
            } else if (!doc["rotation_transition_duration_ms"].isNull()) {
                cfg.matrix.rotation_transition_duration_ms = doc["rotation_transition_duration_ms"].as<int>();
                displayOrientationManager.setTransitionDuration(cfg.matrix.rotation_transition_duration_ms);
                changed = true;
                domainMask |= CONFIG_DOMAIN_HARDWARE;
            }

            if (!doc["slot_transition"].isNull()) {
                cfg.matrix.slot_transition = doc["slot_transition"].as<String>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_HARDWARE;
            }
            if (!doc["slot_transition_duration_ms"].isNull()) {
                cfg.matrix.slot_transition_duration_ms = doc["slot_transition_duration_ms"].as<int>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_HARDWARE;
            }

            if (doc.containsKey("matrix")) {
                JsonObject mat = doc["matrix"].as<JsonObject>();
                if (!mat["height"].isNull()) { cfg.matrix.height = mat["height"].as<int>(); willReboot = true; }
                if (!mat["width"].isNull()) { cfg.matrix.width = mat["width"].as<int>(); willReboot = true; }
                if (!mat["chain_length"].isNull()) { cfg.matrix.chainLength = mat["chain_length"].as<int>(); willReboot = true; }
                if (!mat["driver_chip"].isNull()) { cfg.matrix.driverChip = mat["driver_chip"].as<String>(); willReboot = true; }
                if (!mat["row_address_mode"].isNull()) { cfg.matrix.rowAddressMode = mat["row_address_mode"].as<int>(); willReboot = true; }
                if (!mat["rgb_sequence"].isNull()) { cfg.matrix.rgbSequence = mat["rgb_sequence"].as<String>(); willReboot = true; }
                if (!mat["pwm_bits"].isNull()) { cfg.matrix.colorDepth = mat["pwm_bits"].as<int>(); willReboot = true; }
                else if (!mat["color_depth"].isNull()) { cfg.matrix.colorDepth = mat["color_depth"].as<int>(); willReboot = true; }
                if (!mat["dynamic_color_depth"].isNull()) { cfg.matrix.dynamicColorDepth = mat["dynamic_color_depth"].as<bool>(); willReboot = true; }
                else if (!mat["dynamicColorDepth"].isNull()) { cfg.matrix.dynamicColorDepth = mat["dynamicColorDepth"].as<bool>(); willReboot = true; }
                if (!mat["limit_refresh_rate_hz"].isNull()) { cfg.matrix.limitRefreshRateHz = mat["limit_refresh_rate_hz"].as<int>(); willReboot = true; }
                if (!mat["clk_phase"].isNull()) { cfg.matrix.clkPhase = mat["clk_phase"].as<bool>(); willReboot = true; }
                else if (!mat["clkPhase"].isNull()) { cfg.matrix.clkPhase = mat["clkPhase"].as<bool>(); willReboot = true; }
                if (!mat["signal_damping"].isNull()) { cfg.matrix.signalDamping = mat["signal_damping"].as<bool>(); willReboot = true; }
                else if (!mat["signalDamping"].isNull()) { cfg.matrix.signalDamping = mat["signalDamping"].as<bool>(); willReboot = true; }
                if (!mat["latch_blanking"].isNull()) { cfg.matrix.latchBlanking = constrain(mat["latch_blanking"].as<int>(), 1, 8); willReboot = true; }
                else if (!mat["latchBlanking"].isNull()) { cfg.matrix.latchBlanking = constrain(mat["latchBlanking"].as<int>(), 1, 8); willReboot = true; }
                if (!mat["render_pipeline"].isNull()) { cfg.matrix.render_pipeline = mat["render_pipeline"].as<String>(); willReboot = true; }
                else if (!mat["renderPipeline"].isNull()) { cfg.matrix.render_pipeline = mat["renderPipeline"].as<String>(); willReboot = true; }
                else if ((!mat["force_single_buffer"].isNull() && mat["force_single_buffer"].as<bool>()) ||
                         (!mat["forceSingleBuffer"].isNull() && mat["forceSingleBuffer"].as<bool>())) {
                    cfg.matrix.render_pipeline = "canvas_single";
                    willReboot = true;
                }
                if (!mat["rotation_offset"].isNull()) {
                    cfg.matrix.rotation_offset = parseRotationVal(mat["rotation_offset"].as<int>());
                    displayOrientationManager.setRotationOffset(cfg.matrix.rotation_offset);
                } else if (!mat["rotation"].isNull()) {
                    cfg.matrix.rotation_offset = parseRotationVal(mat["rotation"].as<int>());
                    displayOrientationManager.setRotationOffset(cfg.matrix.rotation_offset);
                }
                if (!mat["auto_rotate"].isNull()) cfg.matrix.auto_rotate = mat["auto_rotate"].as<bool>();
                if (!mat["rotation_transition"].isNull()) {
                    cfg.matrix.rotation_transition = mat["rotation_transition"].as<String>();
                    displayOrientationManager.setTransitionEffect(cfg.matrix.rotation_transition);
                } else if (!mat["transition_effect"].isNull()) {
                    cfg.matrix.rotation_transition = mat["transition_effect"].as<String>();
                    displayOrientationManager.setTransitionEffect(cfg.matrix.rotation_transition);
                }
                if (!mat["rotation_transition_duration_ms"].isNull()) {
                    cfg.matrix.rotation_transition_duration_ms = mat["rotation_transition_duration_ms"].as<int>();
                    displayOrientationManager.setTransitionDuration(cfg.matrix.rotation_transition_duration_ms);
                } else if (!mat["transition_duration_ms"].isNull()) {
                    cfg.matrix.rotation_transition_duration_ms = mat["transition_duration_ms"].as<int>();
                    displayOrientationManager.setTransitionDuration(cfg.matrix.rotation_transition_duration_ms);
                }
                if (!mat["slot_transition"].isNull()) {
                    cfg.matrix.slot_transition = mat["slot_transition"].as<String>();
                }
                if (!mat["slot_transition_duration_ms"].isNull()) {
                    cfg.matrix.slot_transition_duration_ms = mat["slot_transition_duration_ms"].as<int>();
                }
                changed = true;
                domainMask |= CONFIG_DOMAIN_HARDWARE;
            }

            if (!doc["mqtt_enabled"].isNull()) {
                cfg.mqtt.enabled = doc["mqtt_enabled"].as<bool>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_NETWORK;
            }
            if (doc.containsKey("mqtt")) {
                JsonObject mq = doc["mqtt"].as<JsonObject>();
                String prevBroker = cfg.mqtt.broker;
                int prevPort = cfg.mqtt.port;
                if (!mq["enabled"].isNull()) cfg.mqtt.enabled = mq["enabled"].as<bool>();
                if (!mq["broker"].isNull()) cfg.mqtt.broker = mq["broker"].as<String>();
                if (!mq["port"].isNull()) cfg.mqtt.port = mq["port"].as<int>();
                if (!mq["user"].isNull()) cfg.mqtt.user = mq["user"].as<String>();
                if (!mq["pass"].isNull()) cfg.mqtt.pass = mq["pass"].as<String>();
                if (!mq["device_name"].isNull()) cfg.mqtt.deviceName = mq["device_name"].as<String>();
                if (!mq["allow_overlay"].isNull()) cfg.mqtt.allow_overlay = mq["allow_overlay"].as<bool>();
                if (!mq["use_showcase_broker"].isNull()) cfg.mqtt.use_showcase_broker = mq["use_showcase_broker"].as<bool>();
                if (!mq["ingame_showcase_enabled"].isNull()) cfg.mqtt.ingame_showcase_enabled = mq["ingame_showcase_enabled"].as<bool>();
                if (!mq["ingame_save_to_sd"].isNull()) cfg.mqtt.ingame_save_to_sd = mq["ingame_save_to_sd"].as<bool>();
                if (!mq["ingame_override_existing"].isNull()) cfg.mqtt.ingame_override_existing = mq["ingame_override_existing"].as<bool>();
                if (!mq["ingame_cycle_mode"].isNull()) cfg.mqtt.ingame_cycle_mode = mq["ingame_cycle_mode"].as<String>();
                if (!mq["ingame_marquee_interval_sec"].isNull()) cfg.mqtt.ingame_marquee_interval_sec = mq["ingame_marquee_interval_sec"].as<int>();
                if (!mq["card_style_source"].isNull()) cfg.mqtt.card_style_source = mq["card_style_source"].as<String>();
                if (!mq["include_card_intro"].isNull()) cfg.mqtt.include_card_intro = mq["include_card_intro"].as<bool>();
                if (!mq["card_layout"].isNull()) cfg.mqtt.card_layout = mq["card_layout"].as<String>();
                if (!mq["card_theme"].isNull()) cfg.mqtt.card_theme = mq["card_theme"].as<String>();
                if (!mq["show_poster"].isNull()) cfg.mqtt.show_poster = mq["show_poster"].as<bool>();
                else if (!mq["include_poster"].isNull()) cfg.mqtt.show_poster = mq["include_poster"].as<bool>();
                if (!mq["show_synopsis"].isNull()) cfg.mqtt.show_synopsis = mq["show_synopsis"].as<bool>();
                else if (!mq["include_synopsis"].isNull()) cfg.mqtt.show_synopsis = mq["include_synopsis"].as<bool>();
                if (!mq["text_scroll_speed"].isNull()) cfg.mqtt.text_scroll_speed = mq["text_scroll_speed"].as<String>();
                if (!mq["jacket_panorama"].isNull()) cfg.mqtt.jacket_panorama = mq["jacket_panorama"].as<bool>();
                if (!mq["marquee_panorama"].isNull()) cfg.mqtt.marquee_panorama = mq["marquee_panorama"].as<bool>();
                if (!mq["snapshot_panorama_count"].isNull()) cfg.mqtt.snapshot_panorama_count = mq["snapshot_panorama_count"].as<int>();
                if (!mq["show_video"].isNull()) cfg.mqtt.show_video = mq["show_video"].as<bool>();
                else if (!mq["include_video"].isNull()) cfg.mqtt.show_video = mq["include_video"].as<bool>();
                if (!mq["video_max_duration_s"].isNull()) cfg.mqtt.video_max_duration_s = mq["video_max_duration_s"].as<int>();
                if (!mq["video_fps"].isNull()) cfg.mqtt.video_fps = mq["video_fps"].as<int>();
                if (!mq["video_mode"].isNull()) cfg.mqtt.video_mode = mq["video_mode"].as<String>();
                if (!mq["color_boost"].isNull()) cfg.mqtt.color_boost = mq["color_boost"].as<String>();
                if (!mq["sync_show_hiscores"].isNull()) cfg.mqtt.sync_show_hiscores = mq["sync_show_hiscores"].as<bool>();
                if (!mq["sync_show_ra"].isNull()) cfg.mqtt.sync_show_ra = mq["sync_show_ra"].as<bool>();
                if (!mq["sync_celebrate_events"].isNull()) cfg.mqtt.sync_celebrate_events = mq["sync_celebrate_events"].as<bool>();
                if (!mq["sync_card_duration_sec"].isNull()) cfg.mqtt.sync_card_duration_sec = mq["sync_card_duration_sec"].as<int>();
                if (!mq["ra_web_api_key"].isNull()) cfg.mqtt.ra_web_api_key = mq["ra_web_api_key"].as<String>();
                if (!mq["auto_sync_console_power"].isNull()) cfg.mqtt.auto_sync_console_power = mq["auto_sync_console_power"].as<bool>();
                if (!mq["console_host"].isNull()) cfg.mqtt.console_host = mq["console_host"].as<String>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_NETWORK;
                if (prevBroker != cfg.mqtt.broker || prevPort != cfg.mqtt.port) {
                    willReboot = true;
                }
            }

            // MQTT Data broker: read by the mqttdata engine when it next connects; no reboot.
            if (doc.containsKey("data_mqtt")) {
                JsonObject dm = doc["data_mqtt"].as<JsonObject>();
                if (!dm["broker"].isNull()) cfg.dataMqtt.broker = dm["broker"].as<String>();
                if (!dm["port"].isNull()) cfg.dataMqtt.port = dm["port"].as<int>();
                if (!dm["user"].isNull()) cfg.dataMqtt.user = dm["user"].as<String>();
                if (!dm["pass"].isNull()) cfg.dataMqtt.pass = dm["pass"].as<String>();
                changed = true;
                domainMask |= CONFIG_DOMAIN_NETWORK;
            }

            // DMD Media Showcase server & MQTT
            if (doc.containsKey("showcase")) {
                JsonObject sc = doc["showcase"].as<JsonObject>();
                if (!sc["enabled"].isNull()) cfg.showcase.enabled = sc["enabled"].as<bool>();
                if (!sc["server_url"].isNull()) cfg.showcase.server_url = normalizeMdnsEndpointUrl(sc["server_url"].as<String>(), true);
                if (!sc["transport_mode"].isNull()) cfg.showcase.transport_mode = normalizeShowcaseTransportMode(sc["transport_mode"].as<String>());
                if (!sc["use_showcase_broker"].isNull()) cfg.showcase.use_showcase_broker = sc["use_showcase_broker"].as<bool>();
                if (!sc["mqtt_broker_source"].isNull()) cfg.showcase.mqtt_broker_source = sc["mqtt_broker_source"].as<String>();
                if (!sc["mqtt_custom_url"].isNull()) cfg.showcase.mqtt_custom_url = normalizeMdnsEndpointUrl(sc["mqtt_custom_url"].as<String>(), false);
                changed = true;
                domainMask |= CONFIG_DOMAIN_NETWORK;
            }
            if (changed) {
                ConfigSanitizer::sanitize(cfg);
            }
        });

        bool saved = true;
        if (changed) {
            CompatibilityEvaluator::notifyHardwareCapabilityChanged();
            uint8_t effectiveMask = (domainMask != 0) ? domainMask : static_cast<uint8_t>(CONFIG_DOMAIN_ALL);
            saved = config.saveDomainsToSD(effectiveMask, "/config.json");
            if (!saved) {
                willReboot = false;   // a reboot now would discard the change
            } else if ((effectiveMask & CONFIG_DOMAIN_HARDWARE) != 0 && !willReboot) {
                app.clearMatrixRecoveryStatus();
            }
        }

        if ((changed || langChanged) && rotationManager && !willReboot) {
            ConfigSnapshotGuard guard = config.acquireSnapshot();
            for (const auto& inst : guard->instances) {
                rotationManager->notifyConfigChanged(inst.instance_id);
            }
        }

        if (!saved) { sendConfigSaveFailed(request); return; }
        SpiRamJsonDocument resp(512);
        resp["status"] = willReboot ? "rebooting" : "success";
        resp["lang"] = config.acquireSnapshot()->system.lang;
        sendJsonResponse(request, resp);

        if (willReboot) {
            xTaskCreate([](void *param) {
                vTaskDelay(pdMS_TO_TICKS(500));
                ESP.restart();
            }, "config_reboot_task", 2048, NULL, 1, NULL);
        }
    };
    AsyncCallbackJsonWebHandler* sysHandler = new AsyncCallbackJsonWebHandler("/api/system", handleSystemSettingsPost);
    sysHandler->setFilter([](AsyncWebServerRequest *request) { return request->url() == "/api/system"; });
    server.addHandler(sysHandler);
#if !AM_CAP_PSRAM_FEATURES
    AsyncCallbackJsonWebHandler* legacySettingsPostHandler = new AsyncCallbackJsonWebHandler("/api/settings", handleSystemSettingsPost);
    legacySettingsPostHandler->setFilter([](AsyncWebServerRequest *request) { return request->url() == "/api/settings"; });
    server.addHandler(legacySettingsPostHandler);
#endif

    // API: DMD Media Showcase Live Connection Status & mDNS Resolver (GET /api/showcase/status)
    server.on("/api/showcase/status", HTTP_GET, [this](AsyncWebServerRequest *request) {
        if (!checkAuth(request)) return;
        recordPeerCandidateFromRequest(request);
        extern ConfigLoader config;
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        const auto& snap = guard.get();

        bool enabled = snap.showcase.enabled;
        if (request->hasParam("enabled")) {
            String enVal = request->getParam("enabled")->value();
            enabled = (enVal == "true" || enVal == "1");
        }
        bool forceProbe = false;
        if (request->hasParam("force")) {
            String fVal = request->getParam("force")->value();
            forceProbe = (fVal == "true" || fVal == "1");
        }
        String rawUrl = snap.showcase.server_url;
        if (request->hasParam("url")) {
            String qUrl = request->getParam("url")->value();
            qUrl.trim();
            if (qUrl.length() > 0) rawUrl = qUrl;
        }
        rawUrl.trim();
        while (rawUrl.endsWith("/")) rawUrl.remove(rawUrl.length() - 1);

        SpiRamJsonDocument doc(512);
        doc["enabled"] = enabled;
        doc["server_url"] = rawUrl;

        if ((!enabled && !forceProbe) || rawUrl.length() < 8) {
            doc["online"] = false;
            doc["resolved_url"] = "";
            doc["version"] = "";
            sendJsonResponse(request, doc);
            return;
        }

        char origScheme[12] = "http";
        char origHost[64] = "";
        uint16_t port = 8890;
        if (!net::ShowcaseDiscovery::parseEndpoint(rawUrl.c_str(), 8890, origScheme, sizeof(origScheme), origHost, sizeof(origHost), port)) {
            doc["online"] = false;
            doc["resolved_url"] = "";
            doc["version"] = "";
            sendJsonResponse(request, doc);
            return;
        }

        char resolvedUrlBuf[112] = "";
        char resolvedHostBuf[64] = "";
        char verBuf[24] = "";
        bool online = false;
        // 100% zero-blocking inspection on `async_tcp`: never run `ESPmDNS` or synchronous TCP probes
        // inside an AsyncWebServer handler. Active Showcase engines continuously renew the cache lease,
        // and cold cache misses / `force=1` trigger a single-flight Core 0 background probe.
        if (forceProbe) {
            net::ShowcaseDiscovery::invalidateCache();
        }
        if (!net::ShowcaseDiscovery::peekCachedUrlStatus(
                rawUrl.c_str(),
                resolvedUrlBuf,
                sizeof(resolvedUrlBuf),
                resolvedHostBuf,
                sizeof(resolvedHostBuf),
                port,
                online,
                verBuf,
                sizeof(verBuf))) {
            doc["online"] = false;
            doc["probing"] = false;
            doc["resolved_url"] = "";
            doc["version"] = "";
            sendJsonResponse(request, doc);
            return;
        }
        bool probing = false;
        if (!online || forceProbe) {
            probing = net::ShowcaseDiscovery::triggerBackgroundProbe(rawUrl.c_str(), forceProbe);
        }

        doc["resolved_url"] = resolvedUrlBuf;
        doc["online"] = online;
        doc["probing"] = probing;
        doc["version"] = online ? (verBuf[0] != '\0' ? verBuf : "1.1.4") : "";
        sendJsonResponse(request, doc);
    });

    // API: Dynamic MQTT Broker Target Discovery for Recalbox/Batocera/RetroPie daemons (GET /api/mqtt/broker-target)
    // Intentionally unauthenticated (zero secrets exposed) so remote console daemons can always resolve the active broker IP/port.
    server.on("/api/mqtt/broker-target", HTTP_GET, [](AsyncWebServerRequest *request) {
        extern ConfigLoader config;
        String brokerHost;
        uint16_t brokerPort = 1883;
        String source;
        bool showcaseActive = false;
        FrontendSyncEngine::getResolvedBrokerTarget(brokerHost, brokerPort, source, showcaseActive);

        if (brokerHost.length() == 0) {
            IPAddress localIp = (request->client() != nullptr) ? request->client()->localIP() : IPAddress(0, 0, 0, 0);
            if (localIp == IPAddress(0, 0, 0, 0) || localIp == INADDR_NONE) {
                localIp = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP() : WiFi.softAPIP();
            }
            brokerHost = localIp.toString();
        }

        ConfigSnapshotGuard guard = config.acquireSnapshot();
        const auto& mq = guard.get().mqtt;

        StaticJsonDocument<384> doc;
        doc["host"] = brokerHost;
        doc["port"] = brokerPort;
        doc["source"] = source;
        doc["mqtt_enabled"] = mq.enabled;
        doc["showcase_broker_active"] = showcaseActive;
        doc["sync_show_hiscores"] = mq.sync_show_hiscores;
        doc["sync_show_ra"] = mq.sync_show_ra;
        doc["sync_celebrate_events"] = mq.sync_celebrate_events;
        doc["sync_card_duration_sec"] = mq.sync_card_duration_sec;
        doc["ra_web_api_key"] = mq.ra_web_api_key;
        sendJsonResponse(request, doc);
    });

    // API: Evict Persistent On-Demand Conversion Cache on DMD Media Showcase (POST /api/showcase/cache/evict)
    server.on("/api/showcase/cache/evict", HTTP_POST, [this](AsyncWebServerRequest *request) {
        if (!checkAuth(request)) return;
        extern ConfigLoader config;
        String rawUrl;
        {
            ConfigSnapshotGuard guard = config.acquireSnapshot();
            rawUrl = guard.get().showcase.server_url;
        }
        rawUrl.trim();
        while (rawUrl.endsWith("/")) rawUrl.remove(rawUrl.length() - 1);
        if (rawUrl.length() < 8) {
            request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Showcase server URL is empty\"}");
            return;
        }

        char resolvedUrlBuf[112] = "";
        char resolvedHostBuf[64] = "";
        uint16_t port = 8890;
        bool online = false;
        if (!net::ShowcaseDiscovery::peekCachedUrlStatus(
                rawUrl.c_str(),
                resolvedUrlBuf,
                sizeof(resolvedUrlBuf),
                resolvedHostBuf,
                sizeof(resolvedHostBuf),
                port,
                online,
                nullptr,
                0,
                86400000U)) {
            request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Invalid Showcase server URL\"}");
            return;
        }
        if (net::ShowcaseDiscovery::isAutoDiscoverableHost(resolvedHostBuf)) {
            net::ShowcaseDiscovery::triggerBackgroundProbe(rawUrl.c_str(), true);
            request->send(502, "application/json", "{\"status\":\"error\",\"message\":\"Showcase server unreachable\"}");
            return;
        }

        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        if (inet_aton(resolvedHostBuf, &addr.sin_addr) == 0) {
            request->send(502, "application/json", "{\"status\":\"error\",\"message\":\"Showcase server unreachable\"}");
            return;
        }

        int fd = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd < 0) {
            request->send(503, "application/json", "{\"status\":\"error\",\"message\":\"Socket table busy\"}");
            return;
        }
        auto closeEvictSock = [&]() {
            if (fd >= 0) {
                lwip_close(fd);
                fd = -1;
            }
        };

        int flags = lwip_fcntl(fd, F_GETFL, 0);
        lwip_fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int rc = lwip_connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
        if (rc < 0 && errno != EINPROGRESS) {
            closeEvictSock();
            request->send(502, "application/json", "{\"status\":\"error\",\"message\":\"Showcase server unreachable\"}");
            return;
        }
        if (rc != 0) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(fd, &wfds);
            struct timeval tv = {0, 350000};
            int sel = lwip_select(fd + 1, nullptr, &wfds, nullptr, &tv);
            int soErr = -1;
            socklen_t errLen = sizeof(soErr);
            if (sel <= 0 || !FD_ISSET(fd, &wfds) || lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &errLen) != 0 || soErr != 0) {
                closeEvictSock();
                request->send(502, "application/json", "{\"status\":\"error\",\"message\":\"Showcase server unreachable\"}");
                return;
            }
        }

        lwip_fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
        struct timeval rtv = {0, 450000};
        lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
        lwip_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &rtv, sizeof(rtv));

        char reqBuf[160];
        int reqLen = snprintf(
            reqBuf,
            sizeof(reqBuf),
            "POST /api/v1/cache/on-demand/evict HTTP/1.1\r\nHost: %s:%u\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
            resolvedHostBuf,
            static_cast<unsigned>(port)
        );
        if (reqLen <= 0 || lwip_send(fd, reqBuf, static_cast<size_t>(reqLen), 0) != reqLen) {
            closeEvictSock();
            request->send(502, "application/json", "{\"status\":\"error\",\"message\":\"Showcase evict send failed\"}");
            return;
        }

        char rxBuf[512];
        size_t rxUsed = 0;
        uint32_t t0 = millis();
        while ((millis() - t0) < 500U && rxUsed < sizeof(rxBuf) - 1U) {
            int r = lwip_recv(fd, rxBuf + rxUsed, sizeof(rxBuf) - 1U - rxUsed, 0);
            if (r > 0) {
                rxUsed += static_cast<size_t>(r);
            } else {
                break;
            }
        }
        closeEvictSock();
        rxBuf[rxUsed] = '\0';

        bool httpOk = (strncmp(rxBuf, "HTTP/1.1 200", 12) == 0 ||
                       strncmp(rxBuf, "HTTP/1.0 200", 12) == 0 ||
                       strncmp(rxBuf, "HTTP/1.1 202", 12) == 0 ||
                       strncmp(rxBuf, "HTTP/1.0 202", 12) == 0);
        const char* bodyStart = strstr(rxBuf, "\r\n\r\n");
        const char* jsonSlice = bodyStart ? strchr(bodyStart + 4, '{') : strchr(rxBuf, '{');
        const char* jsonEnd = jsonSlice ? strrchr(jsonSlice, '}') : nullptr;
        String respBody;
        if (jsonSlice && jsonEnd && jsonEnd >= jsonSlice) {
            size_t jLen = static_cast<size_t>((jsonEnd - jsonSlice) + 1);
            respBody.reserve(jLen + 1);
            for (size_t i = 0; i < jLen; ++i) respBody += jsonSlice[i];
        }

        if (!httpOk) {
            request->send(502, "application/json", respBody.length() > 0 ? respBody : "{\"status\":\"error\",\"message\":\"Showcase evict failed\"}");
            return;
        }
        net::ShowcaseDiscovery::touchVerifiedHost(resolvedHostBuf, port);
        request->send(200, "application/json", respBody.length() > 0 ? respBody : "{\"status\":\"evicted\",\"removed_entries\":0,\"freed_bytes\":0}");
    });
    
    // API: System commands (Reboot / Shutdown / Restart)
    server.on("/api/system/shutdown", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        request->send(200, "application/json", "{\"success\":true}");
        xTaskCreate([](void *param) {
            vTaskDelay(pdMS_TO_TICKS(500));
            ESP.restart();
        }, "shutdown_task", 2048, NULL, 1, NULL);
    });
    server.on("/api/system/reboot", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        request->send(200, "application/json", "{\"success\":true}");
        xTaskCreate([](void *param) {
            vTaskDelay(pdMS_TO_TICKS(500));
            ESP.restart();
        }, "reboot_task", 2048, NULL, 1, NULL);
    });
    server.on("/api/system/restart", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        request->send(200, "application/json", "{\"success\":true}");
        xTaskCreate([](void *param) {
            vTaskDelay(pdMS_TO_TICKS(500));
            ESP.restart();
        }, "restart_task", 2048, NULL, 1, NULL);
    });
    server.on("/api/system/restart_app", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        request->send(200, "application/json", "{\"success\":true}");
        xTaskCreate([](void *param) {
            vTaskDelay(pdMS_TO_TICKS(500));
            ESP.restart();
        }, "restart_app_task", 2048, NULL, 1, NULL);
    });
    
    static std::atomic<bool> s_otaRunning{false};
    static std::atomic<int> s_otaProgressPercent{0};
    static std::atomic<bool> s_otaUploadSuccess{false};
    static char s_otaLastError[128] = "";
    static std::atomic<uint32_t> s_otaErrorSeq{0};

    static auto setOtaLastError = [](const char* msg) {
        uint32_t seq = s_otaErrorSeq.load(std::memory_order_relaxed);
        s_otaErrorSeq.store(seq + 1U, std::memory_order_release);
        if (msg && msg[0] != '\0') {
            strncpy(s_otaLastError, msg, sizeof(s_otaLastError) - 1);
            s_otaLastError[sizeof(s_otaLastError) - 1] = '\0';
        } else {
            s_otaLastError[0] = '\0';
        }
        s_otaErrorSeq.store(seq + 2U, std::memory_order_release);
    };
    static auto readOtaLastError = [](char* out, size_t outCap) {
        if (!out || outCap == 0) return;
        out[0] = '\0';
        for (int i = 0; i < 4; ++i) {
            uint32_t s1 = s_otaErrorSeq.load(std::memory_order_acquire);
            if ((s1 & 1U) != 0U) continue;
            strncpy(out, s_otaLastError, outCap - 1);
            out[outCap - 1] = '\0';
            uint32_t s2 = s_otaErrorSeq.load(std::memory_order_acquire);
            if (s1 == s2) return;
        }
    };

    // On constrained non-PSRAM esp32dev (~320 KB internal SRAM), streaming a ~2 MB OTA image
    // over AsyncTCP or cross-origin HTTPS (github.com -> release-assets.githubusercontent.com)
    // requires uncontested contiguous internal DRAM for LwIP/mbedTLS buffers.
    // Engaging OtaUpdateActive + WEBUI_SYNC + BulkTransfer pauses embedded PicoMQTT/FrontendSync,
    // retires FighterEngine onto Core 0, evicts active rotation engines, and downshifts HUB75 DMA.
    static auto enterOtaMemoryMode = [](uint32_t durationMs) {
        extern GifEngine* gifEngine;
        extern RotationManager* rotationManager;
        NetworkBudget::setOtaUpdateActive(true);
        if (gifEngine) gifEngine->stop();
        if (rotationManager) rotationManager->setSuspended(true);
#if defined(ESP32)
        if (!hardwareHAL.capabilities().hasPsram) {
            app.requestWebUiSyncWindow(durationMs);
            NetworkBudget::markBulkTransferActive(durationMs);
        }
#endif
    };
    static auto leaveOtaMemoryMode = []() {
        extern RotationManager* rotationManager;
        NetworkBudget::setOtaUpdateActive(false);
#if defined(ESP32)
        if (!hardwareHAL.capabilities().hasPsram) {
            NetworkBudget::clearBulkTransfer();
            WebUiSyncEngine::resetState();
        }
#endif
        if (rotationManager) rotationManager->setSuspended(false);
    };

    // API: GET /api/ota/check (Parity with RPi & OpenAPI specification)
    server.on("/api/ota/check", HTTP_GET, [](AsyncWebServerRequest *request){
        SpiRamJsonDocument doc(512);
        doc["current_version"] = FIRMWARE_VERSION;
        #if defined(CONFIG_IDF_TARGET_ESP32S3)
        doc["current_arch"] = "esp32s3";
        #else
        doc["current_arch"] = "esp32";
        #endif
        doc["latest_version"] = FIRMWARE_VERSION;
        doc["update_available"] = false;
        doc["supported"] = true;
        doc["in_progress"] = s_otaRunning.load(std::memory_order_relaxed);
        doc["progress"] = s_otaProgressPercent.load(std::memory_order_relaxed);
        char lastErr[128];
        readOtaLastError(lastErr, sizeof(lastErr));
        if (lastErr[0] != '\0') {
            doc["error"] = lastErr;
            doc["message"] = lastErr;
        }
        String res;
        serializeJson(doc, res);
        request->send(200, "application/json", res);
    });

    // API: POST /api/ota/auto-update (Autonomous ESP32 background download & flash)
    // Registered BEFORE generic /api/ota to prevent ESPAsyncWebServer prefix matching collision
    AsyncCallbackJsonWebHandler* autoOtaHandler = new AsyncCallbackJsonWebHandler("/api/ota/auto-update", [](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Invalid JSON payload\"}");
            return;
        }
        JsonObject body = json.as<JsonObject>();
        if (body["download_url"].isNull()) {
            request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Missing download_url\"}");
            return;
        }
        const char* rawUrl = body["download_url"].as<const char*>();
        if (!rawUrl || (strncmp(rawUrl, "http://", 7) != 0 && strncmp(rawUrl, "https://", 8) != 0)) {
            request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Invalid download URL scheme\"}");
            return;
        }
        const size_t rawUrlLen = strlen(rawUrl);
        static char s_otaWorkUrl[1408];
        if (rawUrlLen == 0 || rawUrlLen >= sizeof(s_otaWorkUrl)) {
            request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Download URL out of bounds\"}");
            return;
        }

        if (s_otaRunning.exchange(true)) {
            request->send(409, "application/json", "{\"status\":\"error\",\"message\":\"OTA update already in progress\"}");
            return;
        }

        memcpy(s_otaWorkUrl, rawUrl, rawUrlLen + 1);
        setOtaLastError("");
        s_otaProgressPercent.store(0, std::memory_order_relaxed);
        enterOtaMemoryMode(180000U);

        struct AutoOtaParams {
            void (*onAbort)();
            void (*onSetError)(const char*);
        };
        AutoOtaParams* params = new (std::nothrow) AutoOtaParams{
            +[]() {
                extern RotationManager* rotationManager;
                NetworkBudget::setOtaUpdateActive(false);
#if defined(ESP32)
                if (!hardwareHAL.capabilities().hasPsram) {
                    NetworkBudget::clearBulkTransfer();
                    WebUiSyncEngine::resetState();
                }
#endif
                if (rotationManager) rotationManager->setSuspended(false);
            },
            +[](const char* msg) {
                setOtaLastError(msg);
            }
        };
        if (!params) {
            leaveOtaMemoryMode();
            s_otaRunning.store(false, std::memory_order_relaxed);
            request->send(500, "application/json", "{\"status\":\"error\",\"message\":\"Out of memory starting OTA worker\"}");
            return;
        }

        const uint32_t workerStack = hardwareHAL.capabilities().hasPsram ? 16384U : 10240U;
        BaseType_t spawned = xTaskCreatePinnedToCore([](void *param) {
            AutoOtaParams* p = static_cast<AutoOtaParams*>(param);
            void (*onAbort)() = p->onAbort;
            void (*onSetError)(const char*) = p->onSetError;
            delete p;

            static uint8_t s_otaChunkBuf[2048];
            char errMsg[128] = "";

            const esp_partition_t* targetPart = esp_ota_get_next_update_partition(NULL);
            LOGI("OTA", "Auto-OTA starting download from %s -> target partition %s (0x%08X)",
                 s_otaWorkUrl, targetPart ? targetPart->label : "none", targetPart ? (unsigned)targetPart->address : 0);

            // Allow HTTP 200 response to flush and Core 1 to evict engines, retire FighterEngine, and stop PicoMQTT
            vTaskDelay(pdMS_TO_TICKS(750));

            extern MatrixEngine matrixEngine;
            if (matrixEngine.getDisplay()) {
                matrixEngine.getDisplay()->fillScreen(0);
                matrixEngine.present();
            }

            bool otaSucceeded = false;
            if (!targetPart) {
                snprintf(errMsg, sizeof(errMsg), "No OTA partition available");
            } else {
                // Scoped per-hop redirect follower: destroys HTTPClient + WiFiClientSecure (~42 KB mbedTLS DRAM)
                // completely between github.com (302) and release-assets.githubusercontent.com (200) so internal
                // SRAM coalesces back into a single contiguous block before the second TLS handshake.
                for (int hop = 0; hop < 4 && errMsg[0] == '\0' && !otaSucceeded; ++hop) {
                    const bool isHttps = (strncmp(s_otaWorkUrl, "https://", 8) == 0);
                    const bool isHttp = !isHttps && (strncmp(s_otaWorkUrl, "http://", 7) == 0);
                    if (!isHttps && !isHttp) {
                        snprintf(errMsg, sizeof(errMsg), "Unsupported URL scheme on hop %d", hop);
                        break;
                    }

                    bool redirected = false;
                    {
                        std::unique_ptr<WiFiClientSecure> tlsClient;
                        WiFiClient plainClient;
                        HTTPClient http;
                        http.setTimeout(30000);
                        http.setReuse(false);
                        http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
                        http.setUserAgent("ArcadeMatrix-OTA");

                        bool begun = false;
                        if (isHttps) {
                            tlsClient.reset(new (std::nothrow) WiFiClientSecure());
                            if (!tlsClient) {
                                snprintf(errMsg, sizeof(errMsg), "TLS alloc failed (free=%u)", (unsigned)NetworkBudget::freeInternal());
                                break;
                            }
                            tlsClient->setInsecure();
                            tlsClient->setTimeout(30000);
                            tlsClient->setHandshakeTimeout(15);
                            begun = http.begin(*tlsClient, s_otaWorkUrl);
                        } else {
                            plainClient.setTimeout(30000);
                            begun = http.begin(plainClient, s_otaWorkUrl);
                        }

                        if (!begun) {
                            snprintf(errMsg, sizeof(errMsg), "HTTP begin failed on hop %d", hop);
                            break;
                        }

                        SemaphoreHandle_t tlsMtx = isHttps ? NetworkBudget::getTlsHandshakeMutex() : nullptr;
                        const bool tookTlsMtx = (tlsMtx != nullptr) && (xSemaphoreTake(tlsMtx, pdMS_TO_TICKS(10000)) == pdTRUE);
                        const int httpCode = http.GET();
                        if (tookTlsMtx) {
                            xSemaphoreGive(tlsMtx);
                        }

                        if (httpCode == HTTP_CODE_MOVED_PERMANENTLY || httpCode == HTTP_CODE_FOUND ||
                            httpCode == HTTP_CODE_SEE_OTHER || httpCode == HTTP_CODE_TEMPORARY_REDIRECT ||
                            httpCode == HTTP_CODE_PERMANENT_REDIRECT) {
                            String loc = http.getLocation();
                            const size_t locLen = loc.length();
                            if (locLen == 0 || locLen >= sizeof(s_otaWorkUrl)) {
                                snprintf(errMsg, sizeof(errMsg), "Invalid redirect Location (len=%u)", (unsigned)locLen);
                                http.end();
                                if (tlsClient) tlsClient->stop();
                                break;
                            }
                            memcpy(s_otaWorkUrl, loc.c_str(), locLen + 1);
                            loc = String();
                            http.end();
                            if (tlsClient) tlsClient->stop();
                            tlsClient.reset();
                            redirected = true;
                        } else if (httpCode != HTTP_CODE_OK) {
                            snprintf(errMsg, sizeof(errMsg), "HTTP error %d (free=%u, largest=%u)",
                                     httpCode, (unsigned)NetworkBudget::freeInternal(), (unsigned)NetworkBudget::largestInternalBlock());
                            http.end();
                            if (tlsClient) tlsClient->stop();
                            break;
                        } else {
                            const int contentLen = http.getSize();
                            if (contentLen > 0 && (size_t)contentLen > targetPart->size) {
                                snprintf(errMsg, sizeof(errMsg), "Image (%d B) exceeds OTA slot (%u B)",
                                         contentLen, (unsigned)targetPart->size);
                            } else if (contentLen > 0 && contentLen < 262144) {
                                snprintf(errMsg, sizeof(errMsg), "Image too small (%d B)", contentLen);
                            } else {
                                WiFiClient* stream = http.getStreamPtr();
                                if (!stream) {
                                    snprintf(errMsg, sizeof(errMsg), "Null HTTP payload stream");
                                } else {
                                    size_t bytesWritten = 0;
                                    bool updateBegun = false;
                                    int lastLoggedDecile = -1;
                                    uint32_t lastDataMs = millis();

                                    while (contentLen > 0 ? (bytesWritten < (size_t)contentLen)
                                                          : (http.connected() || stream->available() > 0)) {
                                        const int avail = stream->available();
                                        if (avail <= 0) {
                                            if (!http.connected() && stream->available() <= 0) {
                                                break;
                                            }
                                            if (millis() - lastDataMs > 25000U) {
                                                snprintf(errMsg, sizeof(errMsg), "Download timeout at %u/%d B",
                                                         (unsigned)bytesWritten, contentLen);
                                                break;
                                            }
                                            vTaskDelay(pdMS_TO_TICKS(5));
                                            continue;
                                        }
                                        size_t toRead = (size_t)avail > sizeof(s_otaChunkBuf)
                                                            ? sizeof(s_otaChunkBuf)
                                                            : (size_t)avail;
                                        if (contentLen > 0 && bytesWritten + toRead > (size_t)contentLen) {
                                            toRead = (size_t)contentLen - bytesWritten;
                                        }
                                        const int got = stream->readBytes(s_otaChunkBuf, toRead);
                                        if (got <= 0) {
                                            vTaskDelay(pdMS_TO_TICKS(2));
                                            continue;
                                        }
                                        lastDataMs = millis();

                                        if (!updateBegun) {
                                            if (s_otaChunkBuf[0] != 0xE9) {
                                                snprintf(errMsg, sizeof(errMsg), "Invalid ESP32 image magic (0x%02X)",
                                                         (unsigned)s_otaChunkBuf[0]);
                                                break;
                                            }
                                            const size_t beginSize = (contentLen > 0) ? (size_t)contentLen : UPDATE_SIZE_UNKNOWN;
                                            if (!Update.begin(beginSize, U_FLASH)) {
                                                snprintf(errMsg, sizeof(errMsg), "Update.begin failed (%u)",
                                                         (unsigned)Update.getError());
                                                break;
                                            }
                                            updateBegun = true;
                                        }

                                        if (Update.write(s_otaChunkBuf, (size_t)got) != (size_t)got) {
                                            snprintf(errMsg, sizeof(errMsg), "Flash write failed at %u B (%u)",
                                                     (unsigned)bytesWritten, (unsigned)Update.getError());
                                            break;
                                        }
                                        bytesWritten += (size_t)got;

                                        if (contentLen > 0) {
                                            int pct = (int)((bytesWritten * 100ULL) / (uint64_t)contentLen);
                                            if (pct > 99) pct = 99;
                                            s_otaProgressPercent.store(pct, std::memory_order_relaxed);
                                            if (pct / 10 != lastLoggedDecile) {
                                                lastLoggedDecile = pct / 10;
#if defined(ESP32)
                                                if (!hardwareHAL.capabilities().hasPsram) {
                                                    app.requestWebUiSyncWindow(60000U);
                                                    NetworkBudget::markBulkTransferActive(60000U);
                                                }
#endif
                                                LOGI("OTA", "Auto-OTA progress: %d%% (%u/%d bytes, free=%u)",
                                                     pct, (unsigned)bytesWritten, contentLen,
                                                     (unsigned)NetworkBudget::freeInternal());
                                            }
                                        }
                                    }

                                    if (errMsg[0] == '\0') {
                                        if (!updateBegun) {
                                            snprintf(errMsg, sizeof(errMsg), "Empty firmware response");
                                        } else if (contentLen > 0 && bytesWritten != (size_t)contentLen) {
                                            snprintf(errMsg, sizeof(errMsg), "Incomplete download (%u/%d B)",
                                                     (unsigned)bytesWritten, contentLen);
                                        } else if (!Update.end(true)) {
                                            snprintf(errMsg, sizeof(errMsg), "Image verification failed (%u)",
                                                     (unsigned)Update.getError());
                                        } else {
                                            otaSucceeded = true;
                                        }
                                    }
                                    if (!otaSucceeded && updateBegun) {
                                        Update.abort();
                                    }
                                }
                            }
                        }
                        http.end();
                        if (tlsClient) tlsClient->stop();
                    } // <- Hop scope exits: 100% of hop TLS & HTTP buffers freed and coalesced here

                    if (redirected) {
                        LOGI("OTA", "Auto-OTA following redirect hop %d (free=%u, largest=%u)",
                             hop + 1, (unsigned)NetworkBudget::freeInternal(), (unsigned)NetworkBudget::largestInternalBlock());
                        vTaskDelay(pdMS_TO_TICKS(30));
                        continue;
                    }
                    break;
                }
                if (!otaSucceeded && errMsg[0] == '\0') {
                    snprintf(errMsg, sizeof(errMsg), "Too many HTTP redirects");
                }
            }

            if (otaSucceeded) {
                const esp_partition_t* bootPart = esp_ota_get_boot_partition();
                LOGI("OTA", "Auto-OTA succeeded! Next boot partition: %s (0x%08X). Rebooting...",
                     bootPart ? bootPart->label : "unknown", bootPart ? (unsigned)bootPart->address : 0);
                s_otaProgressPercent.store(100, std::memory_order_relaxed);
                vTaskDelay(pdMS_TO_TICKS(350));
                if (matrixEngine.getDisplay()) {
                    matrixEngine.getDisplay()->fillScreen(0);
                    matrixEngine.present();
                }
                WiFi.disconnect(true, true);
                vTaskDelay(pdMS_TO_TICKS(100));
                esp_restart();
            } else {
                LOGE("OTA", "Auto-OTA failed: %s", errMsg[0] ? errMsg : "unknown error");
                if (onSetError) onSetError(errMsg[0] ? errMsg : "Auto-OTA failed");
                if (onAbort) onAbort();
                s_otaRunning.store(false, std::memory_order_relaxed);
                s_otaProgressPercent.store(0, std::memory_order_relaxed);
            }

            vTaskDelete(NULL);
        }, "ota_auto_worker", workerStack, params, 1, NULL, 0);

        if (spawned != pdPASS) {
            delete params;
            leaveOtaMemoryMode();
            s_otaRunning.store(false, std::memory_order_relaxed);
            setOtaLastError("Failed to spawn OTA worker task");
            request->send(500, "application/json", "{\"status\":\"error\",\"message\":\"Failed to spawn OTA worker task\"}");
            return;
        }

        request->send(200, "application/json", "{\"status\":\"ok\",\"message\":\"OTA download initiated\"}");
    });
    server.addHandler(autoOtaHandler);

    // API: OTA Firmware Update (/api/update and /api/ota alias)
    auto otaResponseHandler = [](AsyncWebServerRequest *request) {
        if (!checkAuth(request)) return;
        bool shouldReboot = s_otaUploadSuccess.exchange(false) && !Update.hasError();
        AsyncWebServerResponse *response = request->beginResponse(
            shouldReboot ? 200 : 400,
            "application/json",
            shouldReboot ? "{\"status\":\"success\",\"message\":\"Update successful, rebooting...\"}"
                         : "{\"status\":\"error\",\"message\":\"No firmware received or update failed\"}"
        );
        response->addHeader("Connection", "close");
        request->send(response);

        if (shouldReboot) {
            const esp_partition_t* bootPart = esp_ota_get_boot_partition();
            LOGI("OTA", "OTA Upload verified! Next boot partition: %s (0x%08X). Rebooting...",
                 bootPart ? bootPart->label : "unknown", bootPart ? (unsigned)bootPart->address : 0);
            xTaskCreate([](void *param) {
                vTaskDelay(pdMS_TO_TICKS(250));
                extern MatrixEngine matrixEngine;
                if (matrixEngine.getDisplay()) {
                    matrixEngine.getDisplay()->fillScreen(0);
                    matrixEngine.present();
                }
                WiFi.disconnect(true, true);
                vTaskDelay(pdMS_TO_TICKS(100));
                esp_restart();
            }, "ota_reboot", 4096, NULL, configMAX_PRIORITIES - 1, NULL);
        } else {
            leaveOtaMemoryMode();
            s_otaRunning.store(false, std::memory_order_relaxed);
            LOGW("OTA", "OTA request received without valid upload or with errors. Reboot cancelled.");
        }
    };

    auto otaUploadHandler = [](AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final) {
        if (!WebServerAPI::isRequestAuthorized(request)) return;
        if (!index) {
            s_otaRunning.store(true, std::memory_order_relaxed);
            enterOtaMemoryMode(180000U);
            const esp_partition_t* nextPart = esp_ota_get_next_update_partition(NULL);
            LOGI("OTA", "Update Start: %s -> target partition %s (0x%08X)",
                 filename.c_str(), nextPart ? nextPart->label : "unknown", nextPart ? (unsigned)nextPart->address : 0);
            s_otaUploadSuccess.store(false, std::memory_order_relaxed);
            if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
                Update.printError(Serial);
            }
        } else if ((index & 0xFFFFU) == 0U) {
#if defined(ESP32)
            if (!hardwareHAL.capabilities().hasPsram) {
                app.requestWebUiSyncWindow(60000U);
                NetworkBudget::markBulkTransferActive(60000U);
            }
#endif
        }
        if (!Update.hasError()) {
            if (Update.write(data, len) != len) {
                Update.printError(Serial);
            }
        }
        if (final) {
            if (Update.end(true)) {
                LOGI("OTA", "Update Success: %uB written.", index + len);
                s_otaUploadSuccess.store(true, std::memory_order_relaxed);
            } else {
                Update.printError(Serial);
                s_otaUploadSuccess.store(false, std::memory_order_relaxed);
            }
        }
    };

    server.on("/api/update", HTTP_POST, otaResponseHandler, otaUploadHandler)
        .setFilter([](AsyncWebServerRequest *req) { return req->url().equals("/api/update"); });
    server.on("/api/ota", HTTP_POST, otaResponseHandler, otaUploadHandler)
        .setFilter([](AsyncWebServerRequest *req) { return req->url().equals("/api/ota"); });

    // =====================================================================================
    // GIF LIBRARY MANAGEMENT (parity with ArcadeMatrix_RPI: /api/gifs/*)
    //   GET    /api/gifs/library                  -> live scan of /gifs (folders + counts)
    //   POST   /api/gifs/upload?folder=<Name>     -> multipart upload of one or many files
    //   POST   /api/gifs/reindex                  -> rebuild index.txt + playlists.json
    //   DELETE /api/gifs/file?folder=<N>&name=<F> -> delete one file, refresh indexes
    // =====================================================================================
    {
        struct GifUploadCtx {
            String folder;
            String orientation = "yoko";
            String root = "/gifs";   // resolved from ?orientation= when the first body chunk arrives
            FsFile file;
            String currentName;
            bool currentOk = false;
            size_t currentBytes = 0;
            String saved;    // JSON array body (without brackets)
            String skipped;  // JSON array body of {"name","reason"}
            int savedCount = 0;
            std::vector<String> savedNames;
            bool engineStopped = false;
            bool badFolder = false;
            bool modeOn = false;   // rotation suspended + "upload mode" notice on the panel
            ~GifUploadCtx() { if (file) file.close(); }
        };

        // Upload mode: per DEVELOPER.md §3 (Golden Rules #2/#5 - lock-free render core, sdMutex around SD access) the
        // S3 cannot absorb a multi-file SD write while an engine renders, so for the duration of an upload the
        // rotation is suspended and the panel shows a notice (same pattern as the OTA handler stopping the GifEngine).
        // Both are undone when the request completes or the client disconnects. Idempotent on purpose.
        auto enterUploadMode = [this]() {
            extern RotationManager* rotationManager;
            if (rotationManager) rotationManager->setSuspended(true);
            if (msg) {
                MessageConfig m;
                m.text = "Upload mode - receiving files...";
                m.offsetY = -8;   // one text line above centre
                m.color = 0x07FF;
                m.size = 1;
                m.direction = "rtl";
                m.speed = 50;
                m.timeoutSeconds = 1800;
                msg->queueMessage(m);
            }
        };
        auto leaveUploadMode = [this]() {
            extern RotationManager* rotationManager;
            if (msg) msg->deactivate();
            if (rotationManager) rotationManager->setSuspended(false);
        };

        static auto sanitizeName = [](const String& in, bool allowExt) -> String {
            String s = in;
            int slash = s.lastIndexOf('/'); if (slash >= 0) s = s.substring(slash + 1);
            slash = s.lastIndexOf('\\'); if (slash >= 0) s = s.substring(slash + 1);
            String out = "";
            for (size_t i = 0; i < s.length(); i++) {
                char c = s[i];
                bool ok = isalnum((unsigned char)c) || c == '_' || c == '-' || c == ' ' || (allowExt && c == '.');
                if (ok) out += c;
            }
            out.trim();
            while (out.startsWith(".")) out = out.substring(1);
            if (out.length() > 64) out = out.substring(0, 64);
            return out;
        };
        static auto hasGifExt = [](const String& name) -> bool {
            String l = name; l.toLowerCase();
            return l.endsWith(".gif") || l.endsWith(".png") || l.endsWith(".raw");
        };
        static auto jsonEsc = [](const String& s) -> String {
            String o = ""; for (size_t i = 0; i < s.length(); i++) { char c = s[i]; if (c == '"' || c == '\\') o += '\\'; o += c; } return o;
        };

        // List media files of one folder (sorted order not required by the engine).
        static auto listFolderFiles = [](const String& folderPath, std::vector<String>& out) {
            out.clear();
            FsFile dir = sd.open(folderPath.c_str(), FILE_OPEN_READ);
            if (!dir || !isDirectory(dir)) return;
            FsFile f;
            while (getNextFile(dir, f)) {
                if (isDirectory(f)) continue;
                if (g_gifReindex.running) { g_gifReindex.files = g_gifReindex.files + 1; if ((g_gifReindex.files % 64) == 0) vTaskDelay(1); if (millis() - g_gifReindex.lastMsgMs > 30000) gifReindexShowProgress(); }   // 30 s: each refresh restarts the scroll
                String n = getFileName(f);
                int ls = n.lastIndexOf('/'); if (ls >= 0) n = n.substring(ls + 1);
                if (!isMacJunk(n) && n != "index.txt" && hasGifExt(n)) out.push_back(n);
            }
            dir.close();
        };

        // Write <path> through <path>.tmp and swap it in, so a reset or power cut mid-write leaves the previous
        // file intact instead of a truncated one. SdFat's rename() will not replace an existing file, hence the
        // remove first; callers hold the SD lock, so readers never see the gap between the two.
        static auto replaceFile = [](const String& path, const std::function<bool(FsFile&)>& body) -> bool {
            String tmp = path + ".tmp";
            FsFile w = sd.open(tmp.c_str(), FILE_OPEN_WRITE);
            if (!w) return false;
            bool ok = body(w);   // false when any write came up short (card full, I/O error)
            w.close();
            if (!ok || (sd.exists(path.c_str()) && !sd.remove(path.c_str()))) { sd.remove(tmp.c_str()); return false; }
            return sd.rename(tmp.c_str(), path.c_str());
        };

        // Rewrite <root>/<folder>/index.txt from the real directory contents.
        static auto writeFolderIndex = [](const String& root, const String& folder) -> int {
            std::vector<String> files; listFolderFiles(root + "/" + folder, files);
            String idxPath = root + "/" + folder + "/index.txt";
            replaceFile(idxPath, [&](FsFile& idx) { for (auto& n : files) if (idx.print(n) != n.length() || idx.print('\n') != 1) return false; return true; });
            return (int)files.size();
        };

        // ---- incremental index maintenance (no directory walks in request handlers) -------------------------
        // index.txt is the source of truth per folder; playlists.json is rebuilt from the index line counts only.
        static auto indexLineCount = [](const String& root, const String& folder) -> int {
            String p = root + "/" + folder + "/index.txt";
            FsFile f = sd.open(p.c_str(), FILE_OPEN_READ);
            if (!f) return 0;
            int n = 0; bool lastNl = true; uint8_t buf[256]; int r;
            while ((r = f.read(buf, sizeof(buf))) > 0) { for (int i = 0; i < r; i++) if (buf[i] == '\n') n++; lastNl = (buf[r - 1] == '\n'); }
            if (!lastNl) n++;
            f.close();
            return n;
        };
        // Rewrite index.txt once: current lines minus `remove` plus `add` (deduplicated). Returns the new count.
        static auto updateFolderIndex = [](const String& root, const String& folder, const std::vector<String>& add, const std::vector<String>& remove) -> int {
            String p = root + "/" + folder + "/index.txt";
            std::vector<String> lines;
            FsFile f = sd.open(p.c_str(), FILE_OPEN_READ);
            if (f) {
                while (f.available()) { String l = f.readStringUntil('\n'); l.trim(); if (l.length()) lines.push_back(l); }
                f.close();
            }
            auto contains = [](const std::vector<String>& v, const String& x) { for (auto& e : v) if (e == x) return true; return false; };
            std::vector<String> out;
            for (auto& l : lines) if (!contains(remove, l) && !contains(out, l)) out.push_back(l);
            for (auto& a : add) if (a.length() && !contains(out, a) && !contains(remove, a)) out.push_back(a);
            replaceFile(p, [&](FsFile& w) { for (auto& l : out) if (w.print(l) != l.length() || w.print('\n') != 1) return false; return true; });
            return (int)out.size();
        };
        // playlists.json from the folders' index.txt line counts (cheap: one small read per folder, no file walks).
        static auto buildPlaylistsFromIndexes = [](const String& root) -> String {
            String json = "{"; bool first = true;
            FsFile dir = sd.open(root.c_str(), FILE_OPEN_READ);
            if (dir && isDirectory(dir)) {
                FsFile f;
                while (getNextFile(dir, f)) {
                    if (!isDirectory(f)) continue;
                    String name = getFileName(f); int ls = name.lastIndexOf('/'); if (ls >= 0) name = name.substring(ls + 1);
                    if (isMacJunk(name)) continue;
                    int count = indexLineCount(root, name);
                    if (!first) json += ",";
                    json += "\"" + jsonEsc(name) + "\":{\"path\":\"" + root + "/" + jsonEsc(name) + "\",\"count\":" + String(count) + "}";
                    first = false;
                }
                dir.close();
            }
            json += "}";
            String plPath = root + "/playlists.json";
            replaceFile(plPath, [&](FsFile& pl) { return pl.print(json) == json.length(); });
            return json;
        };
        static auto readPlaylistsJson = [](const String& root) -> String {
            String plPath = root + "/playlists.json";
            FsFile pl = sd.open(plPath.c_str(), FILE_OPEN_READ);
            if (!pl) return String();
            String json; json.reserve(pl.size() + 16);
            uint8_t buf[256]; int r;
            while ((r = pl.read(buf, sizeof(buf))) > 0) for (int i = 0; i < r; i++) json += (char)buf[i];
            pl.close();
            json.trim();
            return json.startsWith("{") ? json : String();
        };
        // Set (count >= 0) or remove (count < 0) one folder entry in playlists.json; falls back to a rebuild when the
        // file is missing or unparsable. Returns the JSON written.
        static auto updatePlaylistsEntry = [](const String& root, const String& folder, int count) -> String {
            String cur = readPlaylistsJson(root);
            if (cur.isEmpty()) cur = buildPlaylistsFromIndexes(root);
            size_t cap = cur.length() * 2 + 1024; if (cap < 4096) cap = 4096; if (cap > 24576) cap = 24576;
            SpiRamJsonDocument doc(cap);   // Golden Rule #14: application JSON lives in PSRAM
            if (deserializeJson(doc, cur) != DeserializationError::Ok || !doc.is<JsonObject>()) {
                cur = buildPlaylistsFromIndexes(root);
                doc.clear();
                if (deserializeJson(doc, cur) != DeserializationError::Ok) return cur;
            }
            JsonObject obj = doc.as<JsonObject>();
            if (count < 0) obj.remove(folder);
            else { JsonObject e = obj.containsKey(folder) ? obj[folder].as<JsonObject>() : obj.createNestedObject(folder); e["path"] = root + "/" + folder; e["count"] = count; }
            String out; serializeJson(doc, out);
            String plPath = root + "/playlists.json";
            replaceFile(plPath, [&](FsFile& pl) { return pl.print(out) == out.length(); });
            return out;
        };
        g_gifWriteFolderIndex = writeFolderIndex;
        g_gifBuildPlaylistsFromIndexes = buildPlaylistsFromIndexes;
        g_gifIsMacJunk = [](const String& s) { return isMacJunk(s); };
        g_gifReadPlaylistsJson = readPlaylistsJson;

        server.on("/api/gifs/library", HTTP_GET, [](AsyncWebServerRequest *request){
            // Served from playlists.json (kept current by the upload/delete/rename handlers); never walks the files here.
            const String orientation = gifOrientationOf(request);
            const String root = gifRootFor(orientation);
            String folders = "{}";
            {
                SdLockGuard guard(pdMS_TO_TICKS(5000));
                if (!guard) { request->send(503, "application/json", "{\"status\":\"busy\",\"message\":\"SD card busy (rescan in progress?) - try again in a moment\"}"); return; }
                folders = readPlaylistsJson(root);
                if (folders.isEmpty()) folders = buildPlaylistsFromIndexes(root);
            }
            request->send(200, "application/json", "{\"root\":\"" + root + "\",\"orientation\":\"" + orientation + "\",\"reindexing\":" + String(g_gifReindex.running ? "true" : "false") + ",\"folders\":" + folders + "}");
        });

        // Full rescan of every folder from the real directory contents: runs in the background (202) — see gifReindexTask.
        server.on("/api/gifs/reindex", HTTP_POST, [](AsyncWebServerRequest *request){
            if (!checkAuth(request)) return;
            // Claim the slot atomically: a plain check-then-set lets two concurrent requests both
            // start, and the first to finish clears the panel notice and the flag under the second.
            bool expected = false;
            if (!g_gifReindex.running.compare_exchange_strong(expected, true)) {
                request->send(409, "application/json", "{\"status\":\"busy\",\"message\":\"Reindex already running\"}");
                return;
            }
            g_gifReindex.total = 0; g_gifReindex.done = 0; g_gifReindex.files = 0; g_gifReindex.expected = 0; g_gifReindex.cancel = false; g_gifReindex.lastMsgMs = 0; g_gifReindex.current = ""; g_gifReindex.lastResult = "";
            g_gifReindex.startedMs = millis(); g_gifReindex.finishedMs = 0;
            invalidatePlaylistCache();
            gifReindexEnterMaintenance();
            if (xTaskCreatePinnedToCore(gifReindexTask, "gif_reindex", 12288, nullptr, 1, nullptr, 0) != pdPASS) {
                g_gifReindex.running = false; g_gifReindex.lastResult = "error: task";
                gifReindexLeaveMaintenance();
                request->send(500, "application/json", "{\"status\":\"error\",\"message\":\"Could not start reindex task\"}");
                return;
            }
            request->send(202, "application/json", "{\"status\":\"started\"}");
        });
        server.on("/api/gifs/reindex", HTTP_DELETE, [](AsyncWebServerRequest *request){
            if (!checkAuth(request)) return;
            if (!g_gifReindex.running) { request->send(409, "application/json", "{\"status\":\"idle\"}"); return; }
            g_gifReindex.cancel = true;   // honoured between folders; the folder being indexed completes first
            request->send(202, "application/json", "{\"status\":\"cancelling\"}");
        });
        server.on("/api/gifs/reindex/status", HTTP_GET, [](AsyncWebServerRequest *request){
            String j = "{\"running\":" + String(g_gifReindex.running ? "true" : "false") +
                       ",\"total\":" + String(g_gifReindex.total) + ",\"done\":" + String(g_gifReindex.done) + ",\"files\":" + String((long)g_gifReindex.files) + ",\"expected\":" + String((long)g_gifReindex.expected) + ",\"eta\":\"" + jsonEsc(gifReindexEta()) + "\"" + ",\"cancelling\":" + String(g_gifReindex.cancel ? "true" : "false") +
                       ",\"current\":\"" + jsonEsc(g_gifReindex.current) + "\",\"last_result\":\"" + jsonEsc(g_gifReindex.lastResult) + "\"" +
                       ",\"elapsed_ms\":" + String(g_gifReindex.running ? (millis() - g_gifReindex.startedMs) : (g_gifReindex.finishedMs ? g_gifReindex.finishedMs - g_gifReindex.startedMs : 0)) + "}";
            request->send(200, "application/json", j);
        });

        server.on("/api/gifs/file", HTTP_DELETE, [](AsyncWebServerRequest *request){
            if (!checkAuth(request)) return;
            String rawFolder = request->hasParam("folder") ? request->getParam("folder")->value() : "";
            String rawName   = request->hasParam("name")   ? request->getParam("name")->value()   : "";
            String folder = sanitizeName(rawFolder, false);
            String name   = sanitizeName(rawName, true);
            if (rawFolder.indexOf('/') >= 0 || rawName.indexOf('/') >= 0 || rawFolder.indexOf("..") >= 0 || rawName.indexOf("..") >= 0 || folder.isEmpty() || name.isEmpty() || !hasGifExt(name)) {
                request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"folder and name (.gif/.png/.raw) are required\"}");
                return;
            }
            const String orientation = gifOrientationOf(request);
            const String root = gifRootFor(orientation);
            String path = root + "/" + folder + "/" + name;
            bool removed = false;
            {
                SdLockGuard guard(pdMS_TO_TICKS(5000));
                if (!guard) { request->send(503, "application/json", "{\"status\":\"busy\",\"message\":\"SD card busy (rescan in progress?) - try again in a moment\"}"); return; }
                if (sd.exists(path.c_str())) removed = sd.remove(path.c_str());
                if (removed) { int c = updateFolderIndex(root, folder, {}, { name }); updatePlaylistsEntry(root, folder, c); invalidatePlaylistCache(); SdSpace::requestRefresh(); }
            }
            if (!removed) { request->send(404, "application/json", "{\"status\":\"error\",\"message\":\"File not found\"}"); return; }
            request->send(200, "application/json", "{\"status\":\"ok\",\"orientation\":\"" + orientation + "\",\"deleted\":\"" + jsonEsc(path) + "\"}");
        });

        server.on("/api/gifs/files", HTTP_GET, [](AsyncWebServerRequest *request){
            // Streamed from the folder's index.txt in chunks: a 3,600-entry folder is ~150 KB of JSON, far more than
            // the S3 can hold in one String. Falls back to a (small-folder) directory walk with sizes when no index exists.
            String raw = request->hasParam("folder") ? request->getParam("folder")->value() : "";
            String folder = sanitizeName(raw, false);
            if (raw.indexOf('/') >= 0 || raw.indexOf("..") >= 0 || folder.isEmpty()) { request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"folder must be a plain playlist name\"}"); return; }
            const String orientation = gifOrientationOf(request);
            const String root = gifRootFor(orientation);
            String path = root + "/" + folder;
            struct FilesCtx { FsFile idx; String head; String carry; bool first = true; bool done = false; bool closed = false; };
            FilesCtx* ctx = new FilesCtx();
            bool found = false; bool haveIndex = false;
            {
                SdLockGuard guard(pdMS_TO_TICKS(5000));
                if (!guard) { delete ctx; request->send(503, "application/json", "{\"status\":\"busy\",\"message\":\"SD card busy (rescan in progress?) - try again in a moment\"}"); return; }
                if (sd.exists(path.c_str())) {
                    found = true;
                    String idxPath = path + "/index.txt";
                    ctx->idx = sd.open(idxPath.c_str(), FILE_OPEN_READ);
                    haveIndex = (bool)ctx->idx;
                }
            }
            if (!found) { delete ctx; request->send(404, "application/json", "{\"status\":\"error\",\"message\":\"Folder not found\"}"); return; }
            if (!haveIndex) {
                // no index yet (folder created offline): walk the directory; such folders are small in practice
                String json = "["; bool first = true;
                SdLockGuard guard(pdMS_TO_TICKS(5000));
                if (!guard) { delete ctx; request->send(503, "application/json", "{\"status\":\"busy\",\"message\":\"SD card busy (rescan in progress?) - try again in a moment\"}"); return; }
                {
                    FsFile dir = sd.open(path.c_str(), FILE_OPEN_READ);
                    if (dir && isDirectory(dir)) {
                        FsFile f;
                        while (getNextFile(dir, f)) {
                            if (isDirectory(f)) continue;
                            String n = getFileName(f); int ls = n.lastIndexOf('/'); if (ls >= 0) n = n.substring(ls + 1);
                            if (isMacJunk(n) || n == "index.txt" || !hasGifExt(n)) continue;
                            if (!first) json += ",";
                            first = false;
                            json += "{\"name\":\"" + jsonEsc(n) + "\",\"bytes\":" + String((unsigned long)f.size()) + "}";
                        }
                        dir.close();
                    }
                }
                guard.unlock();
                delete ctx;
                request->send(200, "application/json", "{\"folder\":\"" + jsonEsc(folder) + "\",\"orientation\":\"" + orientation + "\",\"path\":\"" + jsonEsc(path) + "\",\"source\":\"scan\",\"files\":" + json + "]}");
                return;
            }
            ctx->head = "{\"folder\":\"" + jsonEsc(folder) + "\",\"orientation\":\"" + orientation + "\",\"path\":\"" + jsonEsc(path) + "\",\"source\":\"index\",\"files\":[";
            AsyncWebServerResponse* resp = request->beginChunkedResponse("application/json", [ctx](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
                size_t out = 0;
                auto emit = [&](const String& piece) -> bool {   // append if it fits, else keep it in carry
                    if (out + piece.length() > maxLen) { ctx->carry = piece; return false; }
                    memcpy(buf + out, piece.c_str(), piece.length()); out += piece.length(); return true;
                };
                if (ctx->head.length()) { String h = ctx->head; ctx->head = ""; if (!emit(h)) return out; }
                if (ctx->carry.length()) { String c = ctx->carry; ctx->carry = ""; if (!emit(c)) return out; }
                if (ctx->done) return 0;   // 0 = end of body (only reached after the closing bracket went out)
                {
                    // One bounded hold per chunk (a Core 0 producer, Golden Rule #5): holding the card for the
                    // whole streamed response would stall GifEngine for as long as the download takes.
                    SdLockGuard guard(pdMS_TO_TICKS(5000));
                    if (guard && !ctx->closed) {
                        while (ctx->idx.available()) {
                            String n = ctx->idx.readStringUntil('\n'); n.trim();
                            if (n.isEmpty() || !hasGifExt(n)) continue;
                            String piece = String(ctx->first ? "" : ",") + "{\"name\":\"" + jsonEsc(n) + "\"}";
                            ctx->first = false;
                            if (!emit(piece)) return out;   // the guard releases the card on this early return
                            if (out > maxLen - 96) break;   // leave room; next call continues
                        }
                        if (!ctx->idx.available()) { ctx->idx.close(); ctx->closed = true; ctx->done = true; }
                    }
                }
                if (ctx->done && ctx->carry.isEmpty()) { emit("]}"); }   // may land in carry if the buffer is full
                if (out == 0 && !ctx->done && ctx->carry.isEmpty()) { ctx->done = true; emit("]}"); }   // safety: never return 0 mid-body
                return out;
            });
            resp->addHeader("Cache-Control", "no-cache");
            request->onDisconnect([ctx]() {
                if (ctx->idx && !ctx->closed) {
                    SdLockGuard guard(portMAX_DELAY);
                    if (ctx->idx && !ctx->closed) {
                        ctx->idx.close();
                        ctx->closed = true;
                    }
                }
                delete ctx;
            });
            request->send(resp);
        });

        // recursive folder delete (playlist folders may hold subfolders, e.g. Logo/256)
        static std::function<int(const String&)> removeTree = [](const String& path) -> int {
            int n = 0; std::vector<String> subdirs; std::vector<String> files;
            FsFile dir = sd.open(path.c_str(), FILE_OPEN_READ);
            if (!dir || !isDirectory(dir)) return 0;
            FsFile f;
            while (getNextFile(dir, f)) {
                String nm = getFileName(f); int ls = nm.lastIndexOf('/'); if (ls >= 0) nm = nm.substring(ls + 1);
                if (isDirectory(f)) subdirs.push_back(path + "/" + nm); else files.push_back(path + "/" + nm);
            }
            dir.close();
            for (auto& fp : files) { if (sd.remove(fp.c_str())) n++; }
            for (auto& sp : subdirs) n += removeTree(sp);
            sd.rmdir(path.c_str());
            return n;
        };

        server.on("/api/gifs/folder", HTTP_DELETE, [](AsyncWebServerRequest *request){
            if (!checkAuth(request)) return;
            String raw = request->hasParam("folder") ? request->getParam("folder")->value() : "";
            String folder = sanitizeName(raw, false);
            if (raw.indexOf('/') >= 0 || raw.indexOf("..") >= 0 || folder.isEmpty()) { request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"folder is required\"}"); return; }
            const String orientation = gifOrientationOf(request);
            const String root = gifRootFor(orientation);
            String path = root + "/" + folder; int n = -1;
            {
                SdLockGuard guard(pdMS_TO_TICKS(30000));
                if (!guard) { request->send(503, "application/json", "{\"status\":\"busy\",\"message\":\"SD card busy (rescan in progress?) - try again in a moment\"}"); return; }
                if (sd.exists(path.c_str())) {
                    extern GifEngine* gifEngine; if (gifEngine) gifEngine->stop();
                    n = removeTree(path); updatePlaylistsEntry(root, folder, -1); invalidatePlaylistCache();
                }
            }
            if (n < 0) { request->send(404, "application/json", "{\"status\":\"error\",\"message\":\"Folder not found\"}"); return; }
            request->send(200, "application/json", "{\"status\":\"ok\",\"orientation\":\"" + orientation + "\",\"deleted\":\"" + jsonEsc(path) + "\",\"files\":" + String(n) + "}");
        });

        static auto badName = [](const String& raw) -> bool { return raw.indexOf('/') >= 0 || raw.indexOf('\\') >= 0 || raw.indexOf("..") >= 0; };

        server.on("/api/gifs/mkdir", HTTP_POST, [](AsyncWebServerRequest *request){
            if (!checkAuth(request)) return;
            String raw = request->hasParam("folder") ? request->getParam("folder")->value() : "";
            String folder = sanitizeName(raw, false);
            if (badName(raw) || folder.isEmpty()) { request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"folder must be a plain name\"}"); return; }
            const String orientation = gifOrientationOf(request);
            const String root = gifRootFor(orientation);
            String path = root + "/" + folder; int code = 503; String msg = "SD card busy (rescan in progress?) - try again in a moment";
            {
                SdLockGuard guard(pdMS_TO_TICKS(5000));
                if (guard) {
                    // SdFat's parent-creation flag does not create the library root on this card, so make
                    // it explicitly (as the upload handler does) or the first vertical folder fails.
                    if (!sd.exists(root.c_str())) sd.mkdir(root.c_str());
                    if (sd.exists(path.c_str())) { code = 409; msg = "Folder already exists"; }
                    else if (sd.mkdir(path.c_str())) { code = 200; }
                    else { msg = "mkdir failed"; }
                    if (code == 200) { String ip = path + "/index.txt"; FsFile ix = sd.open(ip.c_str(), FILE_OPEN_WRITE); if (ix) ix.close(); updatePlaylistsEntry(root, folder, 0); invalidatePlaylistCache(); }
                }
            }
            if (code != 200) { request->send(code, "application/json", "{\"status\":\"error\",\"message\":\"" + msg + "\"}"); return; }
            request->send(200, "application/json", "{\"status\":\"ok\",\"folder\":\"" + jsonEsc(folder) + "\",\"orientation\":\"" + orientation + "\",\"path\":\"" + jsonEsc(path) + "\"}");
        });

        // rename a file (folder+name+to) or a folder (folder+to)
        server.on("/api/gifs/rename", HTTP_POST, [](AsyncWebServerRequest *request){
            if (!checkAuth(request)) return;
            String rawFolder = request->hasParam("folder") ? request->getParam("folder")->value() : "";
            String rawName   = request->hasParam("name")   ? request->getParam("name")->value()   : "";
            String rawTo     = request->hasParam("to")     ? request->getParam("to")->value()     : "";
            String folder = sanitizeName(rawFolder, false);
            if (badName(rawFolder) || badName(rawName) || badName(rawTo) || folder.isEmpty() || rawTo.isEmpty()) { request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"folder and to are required (plain names)\"}"); return; }
            const String orientation = gifOrientationOf(request);
            const String root = gifRootFor(orientation);
            String from, to, what, oldName, newName;
            if (rawName.isEmpty()) {
                String toFolder = sanitizeName(rawTo, false); if (toFolder.isEmpty()) { request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"bad target name\"}"); return; }
                from = root + "/" + folder; to = root + "/" + toFolder; what = to;
            } else {
                String name = sanitizeName(rawName, true); String toName = sanitizeName(rawTo, true);
                if (!hasGifExt(toName)) { int d = name.lastIndexOf('.'); if (d >= 0) toName += name.substring(d); }
                if (name.isEmpty() || toName.isEmpty() || !hasGifExt(toName)) { request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"bad file name\"}"); return; }
                from = root + "/" + folder + "/" + name; to = root + "/" + folder + "/" + toName; what = to; oldName = name; newName = toName;
            }
            int code = 503; String msg = "SD card busy (rescan in progress?) - try again in a moment";
            {
                SdLockGuard guard(pdMS_TO_TICKS(5000));
                if (guard) {
                    if (!sd.exists(from.c_str())) { code = 404; msg = "Source not found"; }
                    else if (sd.exists(to.c_str())) { code = 409; msg = "Target already exists"; }
                    else if (sd.rename(from.c_str(), to.c_str())) { code = 200; }
                    else { msg = "rename failed"; }
                    if (code == 200) {
                        if (rawName.isEmpty()) { String tf = sanitizeName(rawTo, false); updatePlaylistsEntry(root, folder, -1); updatePlaylistsEntry(root, tf, indexLineCount(root, tf)); }
                        else { int c = updateFolderIndex(root, folder, { newName }, { oldName }); updatePlaylistsEntry(root, folder, c); SdSpace::requestRefresh(); }
                        invalidatePlaylistCache();
                    }
                }
            }
            if (code != 200) { request->send(code, "application/json", "{\"status\":\"error\",\"message\":\"" + msg + "\"}"); return; }
            request->send(200, "application/json", "{\"status\":\"ok\",\"orientation\":\"" + orientation + "\",\"renamed_to\":\"" + jsonEsc(what) + "\"}");
        });

        // serve one media file (inline preview, or attachment with ?download=1) — chunked from the SD under the mutex
        server.on("/api/gifs/file", HTTP_GET, [](AsyncWebServerRequest *request){
            String rawFolder = request->hasParam("folder") ? request->getParam("folder")->value() : "";
            String rawName   = request->hasParam("name")   ? request->getParam("name")->value()   : "";
            String folder = sanitizeName(rawFolder, false); String name = sanitizeName(rawName, true);
            if (badName(rawFolder) || badName(rawName) || folder.isEmpty() || name.isEmpty() || !hasGifExt(name)) { request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"folder and name are required\"}"); return; }
            const String root = gifRootOf(request);
            String path = root + "/" + folder + "/" + name;
            struct FileCtx { FsFile f; size_t size = 0; bool closed = false; };
            FileCtx* ctx = new FileCtx();
            bool ok = false;
            {
                SdLockGuard guard(pdMS_TO_TICKS(5000));
                if (!guard) { delete ctx; request->send(503, "application/json", "{\"status\":\"busy\",\"message\":\"SD card busy (rescan in progress?) - try again in a moment\"}"); return; }
                if (sd.exists(path.c_str())) { ctx->f = sd.open(path.c_str(), FILE_OPEN_READ); ok = (bool)ctx->f; if (ok) ctx->size = ctx->f.size(); }
            }
            if (!ok) { delete ctx; request->send(404, "application/json", "{\"status\":\"error\",\"message\":\"File not found\"}"); return; }
            String lower = name; lower.toLowerCase();
            const char* mime = lower.endsWith(".png") ? "image/png" : lower.endsWith(".gif") ? "image/gif" : "application/octet-stream";
            AsyncWebServerResponse* resp = request->beginResponse(mime, ctx->size, [ctx](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
                size_t n = 0;
                SdLockGuard guard(pdMS_TO_TICKS(5000));   // one bounded hold per chunk, see /api/gifs/files
                if (guard && ctx->f && !ctx->closed) {
                    n = ctx->f.read(buf, maxLen);
                    if (index + n >= ctx->size || n == 0) {
                        ctx->f.close();
                        ctx->closed = true;
                    }
                }
                return n;
            });
            resp->addHeader("Cache-Control", "no-cache");
            if (request->hasParam("download") && request->getParam("download")->value() == "1") resp->addHeader("Content-Disposition", "attachment; filename=\"" + name + "\"");
            request->onDisconnect([ctx]() {
                if (ctx->f && !ctx->closed) {
                    SdLockGuard guard(portMAX_DELAY);
                    if (ctx->f && !ctx->closed) {
                        ctx->f.close();
                        ctx->closed = true;
                    }
                }
                delete ctx;
            });
            request->send(resp);
        });

        server.on("/api/gifs/upload", HTTP_POST,
            [leaveUploadMode](AsyncWebServerRequest *request) {
                if (!checkAuth(request)) return;
                GifUploadCtx* ctx = (GifUploadCtx*)request->_tempObject;
                if (!ctx) { request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"No file received\"}"); return; }
                if (ctx->badFolder) { request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"folder must be a plain playlist name (no path separators)\"}"); delete ctx; request->_tempObject = nullptr; return; }
                {
                    SdLockGuard guard(pdMS_TO_TICKS(15000));
                    if (guard && ctx->savedCount > 0) { int c = updateFolderIndex(ctx->root, ctx->folder, ctx->savedNames, {}); updatePlaylistsEntry(ctx->root, ctx->folder, c); invalidatePlaylistCache(); SdSpace::requestRefresh(); }
                }
                String body = "{\"status\":\"" + String(ctx->savedCount > 0 ? "ok" : "error") + "\",\"folder\":\"" + jsonEsc(ctx->folder) +
                              "\",\"orientation\":\"" + ctx->orientation + "\",\"count\":" + String(ctx->savedCount) + ",\"saved\":[" + ctx->saved + "],\"skipped\":[" + ctx->skipped + "]}";
                request->send(ctx->savedCount > 0 ? 200 : 400, "application/json", body);
                if (ctx->modeOn) leaveUploadMode();
                delete ctx; request->_tempObject = nullptr;
            },
            [enterUploadMode, leaveUploadMode](AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final) {
                if (!WebServerAPI::isRequestAuthorized(request)) return;
                GifUploadCtx* ctx = (GifUploadCtx*)request->_tempObject;
                if (!ctx) {
                    ctx = new GifUploadCtx();
                    String rawFolder = request->hasParam("folder") ? request->getParam("folder")->value() : "";
                    ctx->badFolder = rawFolder.indexOf('/') >= 0 || rawFolder.indexOf('\\') >= 0 || rawFolder.indexOf("..") >= 0;
                    ctx->folder = ctx->badFolder ? "" : sanitizeName(rawFolder, false);
                    if (ctx->folder.isEmpty() && !ctx->badFolder) ctx->folder = "Uploads";
                    ctx->orientation = gifOrientationOf(request);
                    ctx->root = gifRootFor(ctx->orientation);
                    request->_tempObject = ctx;
                    // free the context if the client disconnects mid-upload (the final handler nulls _tempObject after deleting it)
                    request->onDisconnect([request, leaveUploadMode]() {
                        GifUploadCtx* c = (GifUploadCtx*)request->_tempObject;
                        if (c) {
                            if (c->file) {
                                SdLockGuard guard(pdMS_TO_TICKS(1000));
                                if (guard) c->file.close();
                            }
                            if (c->modeOn) leaveUploadMode();
                            delete c;
                            request->_tempObject = nullptr;
                        }
                    });
                    extern GifEngine* gifEngine;
                    if (gifEngine) { gifEngine->stop(); ctx->engineStopped = true; }   // no concurrent SD reads during the write
                    enterUploadMode(); ctx->modeOn = true;
                    {
                        SdLockGuard guard(pdMS_TO_TICKS(5000));
                        if (guard) {
                            if (!sd.exists(ctx->root.c_str())) sd.mkdir(ctx->root.c_str());
                            String fp = ctx->root + "/" + ctx->folder; if (!sd.exists(fp.c_str())) sd.mkdir(fp.c_str());
                        }
                    }
                }
                if (ctx->badFolder) return;   // rejected folder name: swallow the body, final handler answers 400
                if (index == 0) {
                    // new part begins: close any previous file
                    if (ctx->file) {
                        SdLockGuard guard(pdMS_TO_TICKS(5000));
                        if (guard) ctx->file.close();
                    }
                    ctx->currentName = sanitizeName(filename, true); ctx->currentBytes = 0; ctx->currentOk = false;
                    if (ctx->currentName.isEmpty() || !hasGifExt(ctx->currentName)) {
                        if (ctx->skipped.length()) ctx->skipped += ",";
                        ctx->skipped += "{\"name\":\"" + jsonEsc(filename) + "\",\"reason\":\"unsupported type\"}";
                    } else {
                        bool busy = false;
                        {
                            SdLockGuard guard(pdMS_TO_TICKS(5000));
                            if (guard) {
                                String path = ctx->root + "/" + ctx->folder + "/" + ctx->currentName;
                                ctx->file = sd.open(path.c_str(), FILE_OPEN_WRITE);
                                ctx->currentOk = (bool)ctx->file;
                            } else busy = true;   // previously a silent drop; report it like any other skipped file
                        }
                        if (!ctx->currentOk) { if (ctx->skipped.length()) ctx->skipped += ","; ctx->skipped += "{\"name\":\"" + jsonEsc(ctx->currentName) + "\",\"reason\":\"" + (busy ? "SD busy" : "open failed") + "\"}"; }
                    }
                }
                if (ctx->currentOk && len > 0) {
                    SdLockGuard guard(pdMS_TO_TICKS(5000));
                    if (guard) {
                        size_t w = ctx->file.write(data, len); ctx->currentBytes += w;
                        if (w != len) { ctx->currentOk = false; }
                    } else ctx->currentOk = false;   // a chunk we could not write means the file is incomplete
                }
                if (final) {
                    if (ctx->file) { SdLockGuard guard(pdMS_TO_TICKS(5000)); if (guard) ctx->file.close(); }
                    if (ctx->currentOk) {
                        if (ctx->saved.length()) ctx->saved += ",";
                        ctx->saved += "{\"name\":\"" + jsonEsc(ctx->currentName) + "\",\"bytes\":" + String(ctx->currentBytes) + "}"; ctx->savedNames.push_back(ctx->currentName);
                        ctx->savedCount++;
                        LOGI("GIFS", "Uploaded %s/%s/%s (%u bytes)", ctx->root.c_str(), ctx->folder.c_str(), ctx->currentName.c_str(), (unsigned)ctx->currentBytes);
                    } else if (!ctx->currentName.isEmpty() && hasGifExt(ctx->currentName)) {
                        if (ctx->skipped.length()) ctx->skipped += ",";
                        ctx->skipped += "{\"name\":\"" + jsonEsc(ctx->currentName) + "\",\"reason\":\"write failed\"}";
                    }
                    ctx->currentOk = false;
                }
            });
    }

    // API: Wi-Fi (re)configuration with an immediate non-blocking connection attempt.
    AsyncCallbackJsonWebHandler* wifiHandler = new AsyncCallbackJsonWebHandler("/api/wifi", [](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"success\":false,\"message\":\"Invalid JSON\"}");
            return;
        }
        JsonObject body = json.as<JsonObject>();
        if (body["ssid"].isNull() || body["password"].isNull()) {
            request->send(400, "application/json", "{\"success\":false,\"message\":\"Missing ssid or password\"}");
            return;
        }

        extern ConfigLoader config;
        String newSsid = body["ssid"].as<String>();
        String newPass = body["password"].as<String>();
        String tz;

        config.mutate([&](ConfigLoader& cfg) {
            cfg.wifi.ssid = newSsid;
            cfg.wifi.password = newPass;
            tz = cfg.system.timezone;
        });
        bool saved = config.saveDomainsToSD(CONFIG_DOMAIN_NETWORK, "/config.json");
        if (!saved) {
            sendConfigSaveFailed(request);
            return;
        }

        request->send(200, "application/json", "{\"success\":true,\"status\":\"connecting\",\"message\":\"Wi-Fi credentials saved; connecting asynchronously...\"}");

        struct WifiConnectTaskArgs {
            String ssid;
            String pass;
            String tz;
        };
        WifiConnectTaskArgs* taskArgs = new WifiConnectTaskArgs{newSsid, newPass, tz};
        if (xTaskCreatePinnedToCore([](void* param) {
            WifiConnectTaskArgs* args = static_cast<WifiConnectTaskArgs*>(param);
            vTaskDelay(pdMS_TO_TICKS(250));
            WiFi.disconnect(true);
            vTaskDelay(pdMS_TO_TICKS(100));
            WiFi.begin(args->ssid.c_str(), args->pass.c_str());
            for (int attempts = 0; WiFi.status() != WL_CONNECTED && attempts < 20; ++attempts) {
                vTaskDelay(pdMS_TO_TICKS(500));
            }
            if (WiFi.status() == WL_CONNECTED) {
                configTzTime(getPosixTimezone(args->tz).c_str(), "pool.ntp.org");
            }
            delete args;
            vTaskDelete(nullptr);
        }, "wifi_reconnect", 4096, taskArgs, 1, nullptr, 0) != pdPASS) {
            delete taskArgs;
        }
    });
    server.addHandler(wifiHandler);

    // API: MQTT SSH helpers (Parity stubs for ESP32 — ADR-0006 preserves Dual-OTA Flash/SRAM by avoiding libssh2)
    server.on("/api/mqtt/install", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        request->send(200, "application/json", "{\"success\":false,\"message\":\"Direct on-device SSH client is only available on Raspberry Pi. On ESP32, run recalbox_daemon/install.sh (macOS/Linux) or recalbox_daemon/install.ps1 (Windows) from ArcadeMatrix-tools.zip to configure Recalbox, Batocera, RetroPie, or MiSTer FPGA.\"}");
    });
    server.on("/api/mqtt/logs", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        request->send(200, "application/json", "{\"success\":true,\"logs\":\"Direct SSH log viewer is only available on Raspberry Pi. On ESP32, run recalbox_daemon/install.sh or install.ps1 (Action 2: Check Logs) from ArcadeMatrix-tools.zip.\"}");
    });

    // API: Marquee & Upload endpoints — Supports multipart file upload (GIF/PNG/JPG saved to /marquees/marquee.<ext>)
    // with single-file overwrite and zero rotation preemption, as well as direct raw RGB565 streaming (application/octet-stream).
    auto uploadHandler = [this](AsyncWebServerRequest *request) {
        if (!checkAuth(request)) return;
        if (!request->contentType().startsWith("multipart/")) {
            return;
        }
        if (request->_tempObject) {
            String* pPath = (String*)request->_tempObject;
            String json = "{\"success\":true,\"path\":\"" + *pPath + "\",\"message\":\"Asset uploaded successfully\"}";
            delete pPath;
            request->_tempObject = nullptr;
            request->send(200, "application/json", json);
        } else {
            request->send(400, "application/json", "{\"success\":false,\"message\":\"No image data received\"}");
        }
    };

    auto uploadFileHandler = [this](AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final) {
        if (!WebServerAPI::isRequestAuthorized(request)) return;
        String ext = ".gif";
        int dotIdx = filename.lastIndexOf('.');
        if (dotIdx >= 0) {
            ext = filename.substring(dotIdx);
            ext.toLowerCase();
        }
        String destPath = "/marquees/marquee" + ext;

        if (!index) {
            LOGI("WebServer", "Asset upload start: %s -> %s", filename.c_str(), destPath.c_str());
            SdLockGuard guard(pdMS_TO_TICKS(5000));
            if (guard) {
                if (!sd.exists("/marquees")) {
                    sd.mkdir("/marquees");
                }
                // Enforce single-file overwrite: remove any previous marquee files
                const char* oldFiles[] = {
                    "/marquees/marquee.gif", "/marquees/marquee.png", "/marquees/marquee.jpg", "/marquees/marquee.jpeg",
                    "/marquees/custom_marquee.gif", "/marquees/custom_marquee.png", "/marquees/custom_marquee.jpg", "/marquees/custom_marquee.raw"
                };
                for (const char* f : oldFiles) {
                    if (sd.exists(f)) {
                        sd.remove(f);
                    }
                }
                FsFile uploadFile = sd.open(destPath.c_str(), FILE_OPEN_WRITE);
                if (uploadFile) {
                    uploadFile.write(data, len);
                    uploadFile.close();
                    request->_tempObject = new String(destPath);
                } else {
                    LOGE("WebServer", "Failed to create marquee file: %s", destPath.c_str());
                }
            } else {
                LOGE("WebServer", "Failed to acquire SD lock for marquee file upload: %s", destPath.c_str());
            }
        } else if (request->_tempObject) {
            SdLockGuard guard(pdMS_TO_TICKS(5000));
            if (guard) {
                FsFile uploadFile = sd.open(destPath.c_str(), FILE_OPEN_APPEND);
                if (uploadFile) {
                    uploadFile.write(data, len);
                    uploadFile.close();
                }
            }
        }

        if (final && request->_tempObject) {
            LOGI("WebServer", "Asset upload complete: %s (%u bytes)", destPath.c_str(), index + len);
            if (marquee) {
                marquee->setMarqueeFile(destPath.c_str());
                // Do NOT call marquee->activate() so rotation continues seamlessly
            }
        }
    };

    server.on("/api/marquee", HTTP_POST,
        uploadHandler,
        uploadFileHandler,
        [this](AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) {
            if (!WebServerAPI::isRequestAuthorized(request)) {
                if (index == 0) request->send(401, "application/json", "{\"success\":false,\"error\":\"Unauthorized\"}");
                return;
            }
            if (request->contentType().startsWith("multipart/")) {
                return;
            }
            if (!marquee) {
                if (index == 0) request->send(503, "application/json", "{\"success\":false,\"message\":\"Marquee engine not initialized\"}");
                return;
            }
            const size_t expectedBytes = marquee->expectedBufferBytes();
            if (index == 0) {
                if (total > 0 && total == expectedBytes) {
                    request->_tempObject = malloc(total);
                    if (request->_tempObject) {
                        request->onDisconnect([request]() {
                            if (request->_tempObject) {
                                free(request->_tempObject);
                                request->_tempObject = nullptr;
                            }
                        });
                    }
                } else {
                    request->_tempObject = nullptr;
                }
            }
            if (request->_tempObject && (index + len <= total)) {
                memcpy((uint8_t*)request->_tempObject + index, data, len);
            }
            if (index + len == total) {
                if (request->_tempObject && total == expectedBytes) {
                    marquee->show((uint8_t*)request->_tempObject, total);
                    free(request->_tempObject);
                    request->_tempObject = nullptr;
                    request->send(200, "application/json", "{\"success\":true,\"message\":\"Marquee image received and displayed\"}");
                } else {
                    if (request->_tempObject) {
                        free(request->_tempObject);
                        request->_tempObject = nullptr;
                    }
                    char msgBuf[128];
                    snprintf(msgBuf, sizeof(msgBuf), "{\"success\":false,\"message\":\"Expected exactly %u bytes of raw RGB565, got %u\"}", (unsigned)expectedBytes, (unsigned)total);
                    request->send(400, "application/json", msgBuf);
                }
            }
        }
    );

    server.on("/api/upload", HTTP_POST,
        uploadHandler,
        uploadFileHandler
    );

    // API: GET /api/audio/status — Returns current audio playback snapshot
#if !AM_CAP_AUDIO_SUBSYSTEM
    server.on("/api/audio/status", HTTP_GET, [](AsyncWebServerRequest *request){
        request->send(200, "application/json", "{\"source\":\"None\",\"status\":0,\"title\":\"\",\"artist\":\"\",\"album\":\"\",\"duration_ms\":0,\"position_ms\":0,\"volume\":80,\"artwork_id\":\"\",\"generation\":0}");
    });
    server.on("/api/audio/volume", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        request->send(200, "application/json", "{\"success\":true}");
    });
    server.on("/api/audio/radio", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        request->send(501, "application/json", "{\"error\":\"Audio output unsupported on ESP32 Standard\"}");
    });
    server.on("/api/audio/stop", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        request->send(200, "application/json", "{\"success\":true}");
    });
    server.on("/api/audio/test", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        request->send(501, "application/json", "{\"error\":\"Audio output unsupported on ESP32 Standard\"}");
    });
#else
    server.on("/api/audio/status", HTTP_GET, [](AsyncWebServerRequest *request){
        auto st = audioHub.getPlaybackStateSnapshot();
        SpiRamJsonDocument doc(512);
        doc["source"] = AudioHub::getSourceName(st.source);
        doc["status"] = (int)st.status;
        doc["title"] = st.title;
        doc["artist"] = st.artist;
        doc["album"] = st.album;
        doc["duration_ms"] = st.durationMs;
        doc["position_ms"] = st.positionMs;
        doc["volume"] = st.volume;
        doc["artwork_id"] = st.artworkId;
        doc["generation"] = st.generation;
        String res;
        serializeJson(doc, res);
        request->send(200, "application/json", res);
    });

    // API: POST /api/audio/volume — Adjusts master volume (0-100%)
    AsyncCallbackJsonWebHandler* audioVolHandler = new AsyncCallbackJsonWebHandler("/api/audio/volume", [](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }
        JsonObject obj = json.as<JsonObject>();
        if (!obj["volume"].isNull()) {
            uint8_t vol = obj["volume"].as<uint8_t>();
            audioHub.setVolume(vol);
        }
        request->send(200, "application/json", "{\"success\":true}");
    });
    server.addHandler(audioVolHandler);

    // API: POST /api/audio/radio — Controls WebRadio playback
    AsyncCallbackJsonWebHandler* radioHandler = new AsyncCallbackJsonWebHandler("/api/audio/radio", [](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }
        JsonObject obj = json.as<JsonObject>();
        String url = obj["url"] | "";
        String name = obj["name"] | "Web Radio";
        if (url.isEmpty()) {
            webRadioService.stop();
            request->send(200, "application/json", "{\"success\":true,\"message\":\"Radio stopped\"}");
        } else {
            bool ok = webRadioService.play(url, name);
            request->send(ok ? 200 : 500, "application/json", ok ? "{\"success\":true}" : "{\"error\":\"Failed to connect to radio stream\"}");
        }
    });
    server.addHandler(radioHandler);

    // API: POST /api/audio/stop — Stops active audio stream
    server.on("/api/audio/stop", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        webRadioService.stop();
        bluetoothAudioService.stop();
        request->send(200, "application/json", "{\"success\":true}");
    });

    // API: POST /api/audio/test — Plays a short diagnostic test tone (880 Hz) on the onboard speaker
    server.on("/api/audio/test", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
        audioOutputHAL.playSine(880.0f, 500);
        request->send(200, "application/json", "{\"success\":true,\"message\":\"Test tone played\"}");
    });
#endif

    // API: GET /api/gyro/status — Returns gravity vector and suggested orientation
    server.on("/api/gyro/status", HTTP_GET, [](AsyncWebServerRequest *request){
#if AM_CAP_ENV_SENSORS
        SpiRamJsonDocument doc(512);
        GyroOrientation orient = gyroHAL.getOrientation();
        doc["available"] = gyroHAL.isAvailable();
        doc["sensor"] = orient.sensorName;
        doc["ax"] = orient.ax;
        doc["ay"] = orient.ay;
        doc["az"] = orient.az;
        doc["gx"] = orient.gx;
        doc["gy"] = orient.gy;
        doc["gz"] = orient.gz;
        doc["suggested_rotation"] = orient.suggestedRotation;
        doc["rotation_offset"] = displayOrientationManager.getRotationOffset();
        doc["current_rotation"] = displayOrientationManager.getRotation();
        doc["transition_effect"] = RotationTransitionFX::effectToString(displayOrientationManager.getTransitionEffect());
        doc["transition_duration_ms"] = displayOrientationManager.getTransitionDuration();
        String res;
        serializeJson(doc, res);
        request->send(200, "application/json", res);
#else
        char buf[256];
        snprintf(buf, sizeof(buf),
                 "{\"available\":false,\"sensor\":\"None\",\"ax\":0,\"ay\":0,\"az\":0,\"gx\":0,\"gy\":0,\"gz\":0,"
                 "\"suggested_rotation\":0,\"rotation_offset\":%d,\"current_rotation\":%d,"
                 "\"transition_effect\":\"%s\",\"transition_duration_ms\":%d}",
                 (int)displayOrientationManager.getRotationOffset(),
                 (int)displayOrientationManager.getRotation(),
                 RotationTransitionFX::effectToString(displayOrientationManager.getTransitionEffect()),
                 (int)displayOrientationManager.getTransitionDuration());
        request->send(200, "application/json", buf);
#endif
    });

    // API: POST /api/gyro/calibrate — Calibrates current physical position as 0° reference
    server.on("/api/gyro/calibrate", HTTP_POST, [](AsyncWebServerRequest *request){
        if (!checkAuth(request)) return;
#if AM_CAP_ENV_SENSORS
        displayOrientationManager.calibrateZeroReference();
        extern ConfigLoader config;
        config.mutate([&](ConfigLoader& c) {
            c.matrix.rotation_offset = displayOrientationManager.getRotationOffset();
            ConfigSanitizer::sanitize(c);
        });
        bool saved = config.saveToSD("/config.json");
        if (!saved) { sendConfigSaveFailed(request); return; }
        SpiRamJsonDocument doc(256);
        doc["success"] = true;
        doc["rotation_offset"] = displayOrientationManager.getRotationOffset();
        doc["current_rotation"] = displayOrientationManager.getRotation();
        String res;
        serializeJson(doc, res);
        request->send(200, "application/json", res);
#else
        char buf[128];
        snprintf(buf, sizeof(buf),
                 "{\"success\":true,\"rotation_offset\":%d,\"current_rotation\":%d}",
                 (int)displayOrientationManager.getRotationOffset(),
                 (int)displayOrientationManager.getRotation());
        request->send(200, "application/json", buf);
#endif
    });

    // API: POST /api/display/test-transition — Triggers a preview of the rotation transition FX
    AsyncCallbackJsonWebHandler* testFxHandler = new AsyncCallbackJsonWebHandler("/api/display/test-transition", [](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        RotationEffect eff = displayOrientationManager.getTransitionEffect();
        if (json.is<JsonObject>()) {
            JsonObject obj = json.as<JsonObject>();
            if (!obj["effect"].isNull()) {
                eff = RotationTransitionFX::parseEffect(obj["effect"].as<String>());
            }
        }
        displayOrientationManager.triggerTestTransition(eff);
        request->send(200, "application/json", "{\"success\":true}");
    });
    server.addHandler(testFxHandler);

    // API: POST /api/display/orientation — Sets manual rotation index, rotation offset, or transition effect
    AsyncCallbackJsonWebHandler* orientHandler = new AsyncCallbackJsonWebHandler("/api/display/orientation", [](AsyncWebServerRequest *request, JsonVariant &json) {
        if (!checkAuth(request)) return;
        if (!json.is<JsonObject>()) {
            request->send(400, "application/json", "{\"error\":\"Invalid JSON\"}");
            return;
        }
        JsonObject obj = json.as<JsonObject>();
        extern ConfigLoader config;
        bool changed = false;
        if (!obj["manual_rotation"].isNull()) {
            displayOrientationManager.setRotation(obj["manual_rotation"].as<uint8_t>());
        }
        config.mutate([&](ConfigLoader& c) {
            if (!obj["auto_rotate"].isNull()) {
                c.matrix.auto_rotate = obj["auto_rotate"].as<bool>();
                changed = true;
            }
            if (!obj["rotation_offset"].isNull()) {
                c.matrix.rotation_offset = obj["rotation_offset"].as<int>();
                displayOrientationManager.setRotationOffset((uint8_t)c.matrix.rotation_offset);
                changed = true;
            }
            if (!obj["transition_effect"].isNull()) {
                c.matrix.rotation_transition = obj["transition_effect"].as<String>();
                displayOrientationManager.setTransitionEffect(c.matrix.rotation_transition);
                changed = true;
            }
            if (!obj["transition_duration_ms"].isNull()) {
                c.matrix.rotation_transition_duration_ms = obj["transition_duration_ms"].as<int>();
                displayOrientationManager.setTransitionDuration((uint32_t)c.matrix.rotation_transition_duration_ms);
                changed = true;
            }
            if (changed) {
                ConfigSanitizer::sanitize(c);
            }
        });
        bool saved = true;
        if (changed) {
            saved = config.saveToSD("/config.json");
        }
        if (!saved) { sendConfigSaveFailed(request); return; }
        request->send(200, "application/json", "{\"success\":true}");
    });
    server.addHandler(orientHandler);

    // Register DLNA MediaRenderer description, SCPD and SOAP endpoints
    dlnaService.registerRoutes(&server);

    // Helper to serve marquee and custom assets from SD card
    auto serveMarqueeFile = [](AsyncWebServerRequest *request, const String& path) {
        if (!path.startsWith("/marquees/") || path.indexOf("..") >= 0 || path.indexOf("//") >= 0 || path.indexOf('\\') >= 0) {
            request->send(400, "text/plain", "Invalid marquee path");
            return;
        }
        struct MarqueeFileCtx {
            FsFile f;
            size_t size = 0;
            bool closed = false;
        };
        MarqueeFileCtx* ctx = new MarqueeFileCtx();
        bool ok = false;
        {
            SdLockGuard guard(pdMS_TO_TICKS(3000));
            if (!guard) {
                delete ctx;
                request->send(503, "application/json", "{\"status\":\"busy\",\"message\":\"SD busy\"}");
                return;
            }
            if (sd.exists(path.c_str())) {
                ctx->f = sd.open(path.c_str(), FILE_OPEN_READ);
                if (ctx->f) {
                    ctx->size = ctx->f.size();
                    ok = true;
                }
            }
        }
        if (!ok) {
            delete ctx;
            request->send(404, "text/plain", "File not found");
            return;
        }
        String lower = path; lower.toLowerCase();
        const char* mime = lower.endsWith(".png") ? "image/png" :
                           lower.endsWith(".gif") ? "image/gif" :
                           (lower.endsWith(".jpg") || lower.endsWith(".jpeg")) ? "image/jpeg" :
                           "application/octet-stream";
        AsyncWebServerResponse* resp = request->beginResponse(mime, ctx->size, [ctx](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
            size_t n = 0;
            SdLockGuard guard(pdMS_TO_TICKS(5000));
            if (guard && ctx->f && !ctx->closed) {
                n = ctx->f.read(buf, maxLen);
                if (index + n >= ctx->size || n == 0) {
                    ctx->f.close();
                    ctx->closed = true;
                }
            }
            return n;
        });
        resp->addHeader("Cache-Control", "no-cache");
        request->onDisconnect([ctx]() {
            if (ctx->f && !ctx->closed) {
                SdLockGuard guard(portMAX_DELAY);
                if (ctx->f && !ctx->closed) {
                    ctx->f.close();
                    ctx->closed = true;
                }
            }
            delete ctx;
        });
        request->send(resp);
    };

    api::signs::registerSignApiRoutes(
        server,
        checkAuth,
        [this](AsyncWebServerRequest* r, JsonDocument& d) { this->sendJsonResponse(r, d); }
    );

    // Handle Preflight CORS & asset routes (e.g. /marquees/...)
    server.onNotFound([serveMarqueeFile](AsyncWebServerRequest *request) {
        if (request->method() == HTTP_OPTIONS) {
            request->send(200);
            return;
        }
        String url = request->url();
        LOGW("WebServer", "404 Not Found: %s %s from %s",
             request->methodToString(), url.c_str(),
             request->client() ? request->client()->remoteIP().toString().c_str() : "unknown");
        if (url.startsWith("/marquees/")) {
            serveMarqueeFile(request, url);
            return;
        }
        request->send(404, "text/plain", "Not found");
    });
}
