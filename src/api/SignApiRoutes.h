#pragma once

#include <ESPAsyncWebServer.h>
#include <AsyncJson.h>
#include <ArduinoJson.h>
#include <atomic>
#include <cstring>
#include <memory>
#include <vector>

#include "../core/AppRuntime.h"
#include "../core/ConfigLoader.h"
#include "../core/Logger.h"
#include "../core/MatrixEngine.h"
#include "../core/NetworkBudget.h"
#include "../core/RotationManager.h"
#include "../core/SdLockGuard.h"
#include "../core/SDUtils.h"
#include "../core/SpiRamJsonDocument.h"
#include "../core/net/SecureHttpSession.h"
#include "../engines/GifEngine.h"
#include "../engines/SignEngine.h"
#include "../engines/WebUiSyncEngine.h"
#include "../hal/BoardProfile.h"
#include "../hal/HardwareHAL.h"

extern ConfigLoader config;
extern MatrixEngine matrixEngine;
extern RotationManager* rotationManager;
extern GifEngine* gifEngine;

namespace api {
namespace signs {

struct SignSyncTelemetry {
    std::atomic<uint8_t> state{0}; // 0=idle, 1=running, 2=done, 3=error
    std::atomic<uint16_t> completed{0};
    std::atomic<uint16_t> total{42};
    std::atomic<bool> dmdBlanked{false};
    std::atomic<uint32_t> seq{0};
    char currentSlug[48] = "";
    char lastError[96] = "";

    void setSlugAndError(const char* slug, const char* err) {
        const uint32_t s = seq.load(std::memory_order_relaxed);
        seq.store(s + 1U, std::memory_order_release);
        if (slug) {
            strncpy(currentSlug, slug, sizeof(currentSlug) - 1);
            currentSlug[sizeof(currentSlug) - 1] = '\0';
        }
        if (err) {
            strncpy(lastError, err, sizeof(lastError) - 1);
            lastError[sizeof(lastError) - 1] = '\0';
        }
        seq.store(s + 2U, std::memory_order_release);
    }

    void readSlugAndError(char* outSlug, size_t slugCap, char* outErr, size_t errCap) const {
        if (outSlug && slugCap) outSlug[0] = '\0';
        if (outErr && errCap) outErr[0] = '\0';
        for (int i = 0; i < 4; ++i) {
            const uint32_t s1 = seq.load(std::memory_order_acquire);
            if ((s1 & 1U) != 0U) continue;
            if (outSlug && slugCap) {
                strncpy(outSlug, currentSlug, slugCap - 1);
                outSlug[slugCap - 1] = '\0';
            }
            if (outErr && errCap) {
                strncpy(outErr, lastError, errCap - 1);
                outErr[errCap - 1] = '\0';
            }
            if (s1 == seq.load(std::memory_order_acquire)) return;
        }
    }
};

inline SignSyncTelemetry& syncTelemetry() {
    static SignSyncTelemetry s_tele;
    return s_tele;
}

inline float clampSignFloat(float v, float lo, float hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

struct SignFloatFieldSpec {
    const char* key;
    float engines::signs::SignPhysicsParams::*member;
    float lo;
    float hi;
};

inline const SignFloatFieldSpec* signFloatFields(size_t& outCount) {
    static constexpr SignFloatFieldSpec kSpecs[] = {
        {"fiberSpeed",    &engines::signs::SignPhysicsParams::fiberSpeed,    0.0f,  3.0f},
        {"neonGlow",      &engines::signs::SignPhysicsParams::neonGlow,      0.0f,  2.2f},
        {"speed3d",       &engines::signs::SignPhysicsParams::speed3d,       0.0f,  2.5f},
        {"depth3d",       &engines::signs::SignPhysicsParams::depth3d,       0.15f, 2.2f},
        {"gasFlicker",    &engines::signs::SignPhysicsParams::gasFlicker,    0.0f,  1.0f},
        {"ledBloom",      &engines::signs::SignPhysicsParams::ledBloom,      0.0f,  1.0f},
        {"coreIntensity", &engines::signs::SignPhysicsParams::coreIntensity, 0.5f,  1.6f},
        {"yawOffset",     &engines::signs::SignPhysicsParams::yawOffset,    -3.15f, 3.15f},
        {"pitchOffset",   &engines::signs::SignPhysicsParams::pitchOffset,  -0.68f, 0.68f}
    };
    outCount = sizeof(kSpecs) / sizeof(kSpecs[0]);
    return kSpecs;
}

inline void parsePhysicsFromJson(JsonObjectConst body, engines::signs::SignPhysicsParams& p) {
    if (!body["mode3d"].isNull()) {
        p.mode3d = engines::signs::parseSignMode3D(body["mode3d"].as<const char*>());
    }
    if (!body["wheelPalette"].isNull()) {
        p.wheelOverride = engines::signs::parseSignWheelMode(body["wheelPalette"].as<const char*>());
    }
    size_t n = 0;
    const SignFloatFieldSpec* specs = signFloatFields(n);
    for (size_t i = 0; i < n; ++i) {
        JsonVariantConst v = body[specs[i].key];
        if (!v.isNull()) {
            p.*(specs[i].member) = clampSignFloat(v.as<float>(), specs[i].lo, specs[i].hi);
        }
    }
    if (body["layers"].is<JsonObjectConst>()) {
        JsonObjectConst ly = body["layers"].as<JsonObjectConst>();
        static constexpr const char* kLayerKeys[5] = {"body", "box", "neon", "fiber", "sweep"};
        uint8_t mask = p.layerMask;
        for (uint8_t i = 0; i < 5U; ++i) {
            JsonVariantConst v = ly[kLayerKeys[i]];
            if (!v.isNull()) {
                const uint8_t bit = static_cast<uint8_t>(1U << i);
                if (v.as<bool>()) mask |= bit;
                else mask &= static_cast<uint8_t>(~bit);
            }
        }
        p.layerMask = mask;
    }
}

inline bool sdSignMatchesCrcAndSize(
    const char* cleanSlug,
    uint32_t expectedCrc,
    uint32_t expectedBytes,
    uint8_t* scratchBuf
) {
    if (!BoardProfile::current().isStorageAvailable() || !cleanSlug || cleanSlug[0] == '\0' ||
        expectedBytes < 28U || expectedBytes > engines::signs::kVsgMaxFileBytes || !scratchBuf) {
        return false;
    }
    SdLockGuard guard(pdMS_TO_TICKS(150));
    if (!guard) return false;
    char path[80];
    snprintf(path, sizeof(path), "/signs/%s.vsg", cleanSlug);
    if (!sd.exists(path)) return false;
    FsFile f = sd.open(path, FILE_OPEN_READ);
    if (!f) return false;
    const size_t sz = f.size();
    if (sz != expectedBytes) {
        f.close();
        return false;
    }
    const size_t got = f.read(scratchBuf, sz);
    f.close();
    if (got != sz) return false;
    uint32_t actualCrc = 0U;
    if (!engines::signs::validateVsgHeaderAndCrc(scratchBuf, sz, &actualCrc)) {
        return false;
    }
    return (expectedCrc == 0U) || (actualCrc == expectedCrc);
}

inline void signGithubSyncWorkerTask(void* /*param*/) {
    auto& tele = syncTelemetry();
    const bool needsDmdBlank = !hardwareHAL.capabilities().hasPsram;
    tele.dmdBlanked.store(needsDmdBlank, std::memory_order_release);

    if (needsDmdBlank) {
        // Evict active Sandbox engines & engage WEBUI_SYNC on Core 1 so internal DRAM coalesces for TLS
        // without touching HUB75 display buffers directly from Core 0.
        SignPreemptController::instance().unpin();
        if (gifEngine) gifEngine->stop();
        if (rotationManager) rotationManager->setSuspended(true);
        app.requestWebUiSyncWindow(120000U);
        const uint32_t waitStart = millis();
        while (!WebUiSyncEngine::isReadyForServing() && (millis() - waitStart) < 1200U) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        // Clear any lingering WebUI SPA bulk-transfer tail so SecureHttpSession::ensureConnected() is admitted.
        NetworkBudget::clearBulkTransfer();
        // Blank LEDs purely via HUB75 OE brightness register once Core 1 is safely parked in WEBUI_SYNC.
        matrixEngine.setBrightness(0);
    }

    auto restoreDmdIfBlanked = [&]() {
        if (needsDmdBlank) {
            app.releaseWebUiSyncWindow();
            if (rotationManager) rotationManager->setSuspended(false);
            ConfigSnapshotGuard guard = config.acquireSnapshot();
            matrixEngine.setBrightness(guard.get().matrix.powerLimitPercent);
        }
        tele.dmdBlanked.store(false, std::memory_order_release);
    };

    if (!BoardProfile::current().isStorageAvailable()) {
        tele.setSlugAndError("", "MicroSD card not mounted");
        tele.state.store(3U, std::memory_order_release);
        restoreDmdIfBlanked();
        vTaskDelete(nullptr);
        return;
    }

    struct TsvSignRow {
        char slug[48];
        uint32_t crc32;
        uint32_t bytes;
    };

    static constexpr size_t kMaxSyncRows = 64U;
    std::unique_ptr<TsvSignRow[]> rows(new (std::nothrow) TsvSignRow[kMaxSyncRows]);
    size_t rowCount = 0;
    if (!rows) {
        tele.setSlugAndError("", "OOM manifest");
        tele.state.store(3U, std::memory_order_release);
        restoreDmdIfBlanked();
        vTaskDelete(nullptr);
        return;
    }

    net::SecureHttpOptions opts;
    opts.handshakeTimeoutSec = 9;
    opts.requestTimeoutMs = 12000;
    net::SecureHttpSession session("raw.githubusercontent.com", 443, opts);

    {
        auto tsvResp = session.get("/red77290/arcadematrix_sign_studio/main/_catalog/signs.tsv");
        if (!tsvResp.ok()) {
            char errBuf[96];
            snprintf(errBuf, sizeof(errBuf), "Manifest HTTP %d (%s)", tsvResp.statusCode(), tsvResp.errorMessage());
            tele.setSlugAndError("", errBuf);
            tele.state.store(3U, std::memory_order_release);
            restoreDmdIfBlanked();
            vTaskDelete(nullptr);
            return;
        }

        String tsvBody = tsvResp.body();
        tsvResp.consume();

        // Format: <slug>\t<crc32_hex8>\t<bytes>\t<category>\t<label>
        int lineStart = 0;
        bool isFirstLine = true;
        while (lineStart < tsvBody.length() && rowCount < kMaxSyncRows) {
            int nl = tsvBody.indexOf('\n', lineStart);
            String line = (nl == -1) ? tsvBody.substring(lineStart) : tsvBody.substring(lineStart, nl);
            lineStart = (nl == -1) ? tsvBody.length() : (nl + 1);
            line.trim();
            if (line.isEmpty()) continue;
            if (isFirstLine) {
                isFirstLine = false;
                if (line.startsWith("id\t") || line.startsWith("slug\t")) continue;
            }
            const int t1 = line.indexOf('\t');
            const int t2 = (t1 > 0) ? line.indexOf('\t', t1 + 1) : -1;
            const int t3 = (t2 > t1) ? line.indexOf('\t', t2 + 1) : -1;
            if (t1 > 0 && t2 > t1) {
                String slugStr = line.substring(0, t1);
                String crcStr = line.substring(t1 + 1, t2);
                String bytesStr = (t3 > t2) ? line.substring(t2 + 1, t3) : line.substring(t2 + 1);
                TsvSignRow r{};
                SignEngine::sanitizeSlug(slugStr.c_str(), r.slug, sizeof(r.slug));
                r.crc32 = static_cast<uint32_t>(strtoul(crcStr.c_str(), nullptr, 16));
                r.bytes = static_cast<uint32_t>(bytesStr.toInt());
                if (r.slug[0] != '\0' && r.bytes >= 28U && r.bytes <= engines::signs::kVsgMaxFileBytes) {
                    rows[rowCount++] = r;
                }
            }
        }
    }

    if (rowCount == 0U) {
        tele.setSlugAndError("", "Empty signs.tsv");
        tele.state.store(3U, std::memory_order_release);
        restoreDmdIfBlanked();
        vTaskDelete(nullptr);
        return;
    }

    tele.total.store(static_cast<uint16_t>(rowCount), std::memory_order_release);
    tele.completed.store(0U, std::memory_order_release);

    std::unique_ptr<uint8_t[]> vsgBuf(new (std::nothrow) uint8_t[engines::signs::kVsgMaxFileBytes]);
    if (!vsgBuf) {
        tele.setSlugAndError("", "OOM 12KB buffer");
        tele.state.store(3U, std::memory_order_release);
        restoreDmdIfBlanked();
        vTaskDelete(nullptr);
        return;
    }

    uint16_t okCount = 0;
    for (size_t i = 0; i < rowCount; ++i) {
        const auto& r = rows[i];
        tele.setSlugAndError(r.slug, "");

        if (r.bytes >= 28U && sdSignMatchesCrcAndSize(r.slug, r.crc32, r.bytes, vsgBuf.get())) {
            ++okCount;
            tele.completed.store(okCount, std::memory_order_release);
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }

        String urlPath = String("/red77290/arcadematrix_sign_studio/main/_catalog/") + r.slug + ".vsg";
        auto resp = session.get(urlPath);
        if (!resp.ok()) {
            resp.consume();
            char errBuf[96];
            snprintf(errBuf, sizeof(errBuf), "HTTP %d fetching %s.vsg", resp.statusCode(), r.slug);
            tele.setSlugAndError(r.slug, errBuf);
            tele.state.store(3U, std::memory_order_release);
            restoreDmdIfBlanked();
            vTaskDelete(nullptr);
            return;
        }

        const size_t expectedLen = resp.contentLength();
        size_t totalRead = 0;
        Stream& st = resp.stream();
        const uint32_t dlStart = millis();
        const size_t targetLen = (expectedLen >= 28U && expectedLen <= engines::signs::kVsgMaxFileBytes)
            ? expectedLen
            : engines::signs::kVsgMaxFileBytes;

        while (totalRead < targetLen && (millis() - dlStart) < 8000U) {
            const int avail = st.available();
            if (avail > 0) {
                const size_t rem = targetLen - totalRead;
                const size_t toRead = (static_cast<size_t>(avail) < rem) ? static_cast<size_t>(avail) : rem;
                const size_t got = st.readBytes(vsgBuf.get() + totalRead, toRead);
                totalRead += got;
                if (expectedLen > 0 && totalRead >= expectedLen) break;
            } else {
                if (expectedLen == 0 && totalRead >= 28U && !session.isConnected()) break;
                vTaskDelay(pdMS_TO_TICKS(8));
            }
        }
        resp.consume();

        if (!SignEngine::saveVsgToSd(r.slug, vsgBuf.get(), totalRead)) {
            char errBuf[96];
            snprintf(errBuf, sizeof(errBuf), "Invalid VSG1 CRC or SD write error on %s", r.slug);
            tele.setSlugAndError(r.slug, errBuf);
            tele.state.store(3U, std::memory_order_release);
            restoreDmdIfBlanked();
            vTaskDelete(nullptr);
            return;
        }

        ++okCount;
        tele.completed.store(okCount, std::memory_order_release);
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    tele.setSlugAndError("done", "");
    tele.state.store(2U, std::memory_order_release);
    restoreDmdIfBlanked();
    LOGI("SignSync", "Synced %u VSG1 signs to /signs/ on microSD.", static_cast<unsigned>(okCount));
    vTaskDelete(nullptr);
}

template <typename CheckAuthFn, typename SendJsonFn>
inline void registerSignApiRoutes(
    AsyncWebServer& server,
    CheckAuthFn checkAuth,
    SendJsonFn sendJsonResponse
) {
    // 1. GET /api/signs — Dynamic options endpoint + catalog metadata
    server.on("/api/signs", HTTP_GET, [sendJsonResponse](AsyncWebServerRequest* request) {
        std::vector<SignCatalogItem> items;
        SignEngine::listCatalog(items);

        SpiRamJsonDocument doc(8192);
        JsonArray arr = doc.to<JsonArray>();

        auto pushPreset = [&](const char* val, const char* lbl) {
            JsonObject o = arr.createNestedObject();
            o["value"] = val;
            o["label"] = lbl;
            o["preset"] = true;
        };
        pushPreset("random", "Random (All Signs)");
        pushPreset("cat_arcade_jp", "Tokyo Game Centers");
        pushPreset("cat_publishers", "Arcade & Publishers");
        pushPreset("cat_consoles", "Consoles");

        for (const auto& it : items) {
            JsonObject o = arr.createNestedObject();
            o["value"] = it.id;
            o["label"] = it.label;
            o["category"] = it.category;
            o["bytes"] = it.bytes;
            o["fromSd"] = it.fromSd;
        }
        sendJsonResponse(request, doc);
    });

    // 2. GET /api/signs/state — Live preemption & 60 FPS light-physics state
    server.on("/api/signs/state", HTTP_GET, [sendJsonResponse](AsyncWebServerRequest* request) {
        const SignLiveStatePod st = SignPreemptController::instance().readState();
        const DecodedSignScene& sc = SignPreemptController::instance().activeScene();

        SpiRamJsonDocument doc(1024);
        doc["pinned"] = st.pinned;
        doc["carousel"] = st.carousel;
        doc["carouselIntervalSec"] = st.carouselIntervalSec;
        doc["id"] = st.requestedId;
        doc["resolvedId"] = sc.resolvedId;
        doc["sdAvailable"] = BoardProfile::current().isStorageAvailable();
        doc["hasPsram"] = hardwareHAL.capabilities().hasPsram;
        doc["mode3d"] = engines::signs::signMode3DToStr(st.physics.mode3d);
        doc["wheelPalette"] = engines::signs::signWheelModeToStr(st.physics.wheelOverride);
        size_t n = 0;
        const SignFloatFieldSpec* specs = signFloatFields(n);
        for (size_t i = 0; i < n; ++i) {
            doc[specs[i].key] = st.physics.*(specs[i].member);
        }

        JsonObject ly = doc.createNestedObject("layers");
        static constexpr const char* kLayerKeys[5] = {"body", "box", "neon", "fiber", "sweep"};
        for (uint8_t i = 0; i < 5U; ++i) {
            ly[kLayerKeys[i]] = (st.physics.layerMask & static_cast<uint8_t>(1U << i)) != 0U;
        }
        sendJsonResponse(request, doc);
    });

    // 3. GET /api/signs/sync-status — Progress bar telemetry for GitHub `_catalog/` sync
    server.on("/api/signs/sync-status", HTTP_GET, [sendJsonResponse](AsyncWebServerRequest* request) {
        const auto& tele = syncTelemetry();
        const uint8_t stCode = tele.state.load(std::memory_order_acquire);
        const char* stStr = (stCode == 1U) ? "running" : ((stCode == 2U) ? "done" : ((stCode == 3U) ? "error" : "idle"));

        char slug[48], err[96];
        tele.readSlugAndError(slug, sizeof(slug), err, sizeof(err));

        SpiRamJsonDocument doc(512);
        doc["state"] = stStr;
        doc["completed"] = tele.completed.load(std::memory_order_acquire);
        doc["total"] = tele.total.load(std::memory_order_acquire);
        doc["dmdBlanked"] = tele.dmdBlanked.load(std::memory_order_acquire);
        doc["currentSlug"] = slug;
        if (err[0] != '\0') {
            doc["error"] = err;
        }
        sendJsonResponse(request, doc);
    });

    // 4. POST /api/signs/sync — Trigger Keep-Alive TLS download of `_catalog/` to `/signs/`
    server.on("/api/signs/sync", HTTP_POST, [checkAuth](AsyncWebServerRequest* request) {
        if (!checkAuth(request)) return;
        auto& tele = syncTelemetry();
        uint8_t cur = tele.state.load(std::memory_order_acquire);
        if (cur == 1U) {
            request->send(200, "application/json", "{\"status\":\"already_running\"}");
            return;
        }
        tele.completed.store(0U, std::memory_order_release);
        tele.total.store(42U, std::memory_order_release);
        tele.setSlugAndError("manifest", "");
        tele.state.store(1U, std::memory_order_release);

        const uint32_t stackSz = hardwareHAL.capabilities().hasPsram ? 12288U : 8192U;
        BaseType_t ok = xTaskCreatePinnedToCore(
            signGithubSyncWorkerTask,
            "sign_gh_sync",
            stackSz,
            nullptr,
            1,
            nullptr,
            0
        );
        if (ok != pdPASS) {
            tele.setSlugAndError("", "Failed to spawn sync worker task");
            tele.state.store(3U, std::memory_order_release);
            request->send(500, "application/json", "{\"status\":\"error\",\"message\":\"Out of memory\"}");
            return;
        }
        request->send(200, "application/json", "{\"status\":\"started\"}");
    });

    // 5. DELETE /api/signs/preempt — Unpin Max-Priority Preemption & resume rotation
    server.on("/api/signs/preempt", HTTP_DELETE, [checkAuth](AsyncWebServerRequest* request) {
        if (!checkAuth(request)) return;
        SignPreemptController::instance().unpin();
        request->send(200, "application/json", "{\"status\":\"resumed\",\"pinned\":false}");
    });

    // 6. POST /api/signs/preempt — Pin sign in Max-Priority Preemption
    AsyncCallbackJsonWebHandler* preemptHandler = new AsyncCallbackJsonWebHandler(
        "/api/signs/preempt",
        [checkAuth](AsyncWebServerRequest* request, JsonVariant& json) {
            if (!checkAuth(request)) return;
            if (!json.is<JsonObject>()) {
                request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Invalid JSON\"}");
                return;
            }
            JsonObjectConst body = json.as<JsonObjectConst>();
            SignLiveStatePod cur = SignPreemptController::instance().readState();
            engines::signs::SignPhysicsParams nextPhys = cur.physics;
            parsePhysicsFromJson(body, nextPhys);

            const char* reqId = body["id"] | cur.requestedId;
            if (!SignPreemptController::instance().pinSign(reqId, &nextPhys)) {
                request->send(404, "application/json", "{\"status\":\"error\",\"message\":\"Failed to decode VSG1 sign\"}");
                return;
            }
            if (!body["carousel"].isNull()) {
                SignPreemptController::instance().updateLivePhysics(
                    nextPhys,
                    false,
                    body["carousel"].as<bool>() ? 1 : 0
                );
            }
            request->send(200, "application/json", "{\"status\":\"pinned\",\"pinned\":true}");
        }
    );
    server.addHandler(preemptHandler);

    // 7. POST /api/signs/live — Live 60 FPS light-physics, 3D depth, angle, starter ignite & carousel updates
    AsyncCallbackJsonWebHandler* liveHandler = new AsyncCallbackJsonWebHandler(
        "/api/signs/live",
        [checkAuth](AsyncWebServerRequest* request, JsonVariant& json) {
            if (!checkAuth(request)) return;
            if (!json.is<JsonObject>()) {
                request->send(400, "application/json", "{\"status\":\"error\"}");
                return;
            }
            JsonObjectConst body = json.as<JsonObjectConst>();
            SignLiveStatePod cur = SignPreemptController::instance().readState();
            engines::signs::SignPhysicsParams nextPhys = cur.physics;
            parsePhysicsFromJson(body, nextPhys);

            const bool ignite = body["ignite"] | false;
            int carouselToggle = -1;
            if (!body["carousel"].isNull()) {
                carouselToggle = body["carousel"].as<bool>() ? 1 : 0;
            }
            SignPreemptController::instance().updateLivePhysics(nextPhys, ignite, carouselToggle);
            request->send(200, "application/json", "{\"status\":\"ok\"}");
        }
    );
    server.addHandler(liveHandler);

    // 8. POST /api/signs/upload?id=<slug> — Raw binary `.vsg` upload with CRC-32 verification
    server.on(
        "/api/signs/upload",
        HTTP_POST,
        [](AsyncWebServerRequest* /*request*/) {},
        nullptr,
        [](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index, size_t total) {
            if (!WebServerAPI::isRequestAuthorized(request)) {
                if (index == 0) request->send(401, "application/json", "{\"status\":\"error\",\"message\":\"Unauthorized\"}");
                return;
            }
            if (index == 0) {
                if (total >= 28U && total <= engines::signs::kVsgMaxFileBytes) {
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
                memcpy(static_cast<uint8_t*>(request->_tempObject) + index, data, len);
            }
            if (index + len == total) {
                if (!request->_tempObject) {
                    request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Invalid VSG1 file size (28..12288 B)\"}");
                    return;
                }
                String rawId = request->hasParam("id") ? request->getParam("id")->value() : "custom_sign";
                char cleanSlug[48] = "";
                const bool saved = SignEngine::saveVsgToSd(
                    rawId.c_str(),
                    static_cast<const uint8_t*>(request->_tempObject),
                    total,
                    cleanSlug,
                    sizeof(cleanSlug)
                );
                free(request->_tempObject);
                request->_tempObject = nullptr;

                if (!saved) {
                    request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"VSG1 CRC-32 mismatch or SD unavailable\"}");
                    return;
                }
                SignPreemptController::instance().reloadActiveIfMatching(cleanSlug);
                char okJson[128];
                snprintf(okJson, sizeof(okJson), "{\"status\":\"ok\",\"id\":\"%s\",\"bytes\":%u}", cleanSlug, static_cast<unsigned>(total));
                request->send(200, "application/json", okJson);
            }
        }
    );

    // 9. DELETE /api/signs/file?id=<slug> — Remove custom/synced `.vsg` from `/signs/`
    server.on("/api/signs/file", HTTP_DELETE, [checkAuth](AsyncWebServerRequest* request) {
        if (!checkAuth(request)) return;
        if (!request->hasParam("id")) {
            request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Missing id\"}");
            return;
        }
        const String rawId = request->getParam("id")->value();
        if (!SignEngine::deleteVsgFromSd(rawId.c_str())) {
            request->send(404, "application/json", "{\"status\":\"error\",\"message\":\"Not found on SD\"}");
            return;
        }
        request->send(200, "application/json", "{\"status\":\"deleted\"}");
    });
}

} // namespace signs
} // namespace api
