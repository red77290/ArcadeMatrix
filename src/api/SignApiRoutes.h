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
#include "../engines/GifEngine.h"
#include "../engines/SignEngine.h"
#include "../hal/BoardProfile.h"
#include "../hal/HardwareHAL.h"
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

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
    uint8_t* scratchBuf,
    size_t scratchCap
) {
    if (!BoardProfile::current().isStorageAvailable() || !cleanSlug || cleanSlug[0] == '\0' ||
        expectedBytes < 28U || expectedBytes > scratchCap || !scratchBuf) {
        return false;
    }
    SdLockGuard guard(pdMS_TO_TICKS(200));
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
    const bool needsFullDmdSuspend = !hardwareHAL.capabilities().hasPsram;
    tele.dmdBlanked.store(needsFullDmdSuspend, std::memory_order_release);

    // Allow HTTP 200 {"status":"started"} to flush before reclaiming internal SRAM
    vTaskDelay(pdMS_TO_TICKS(300));

    if (needsFullDmdSuspend) {
        // Mirror 1-Click Auto-OTA + DisplayRuntime TLS teardown:
        // 1) Pause PicoMQTT/FrontendSync and retire FighterEngine (`setOtaUpdateActive`)
        // 2) Evict all rotation/preempt engines and fully `releasePanel()` on Core 1 (OE=HIGH, ~52 KB DMA freed)
        SignPreemptController::instance().unpin();
        NetworkBudget::setOtaUpdateActive(true);
        if (gifEngine) gifEngine->stop();
        if (rotationManager) rotationManager->setSuspended(true);
        app.requestFullDmdSuspendForTls(true);
        const uint32_t waitStart = millis();
        while (!app.isFullDmdSuspendedForTls() && (millis() - waitStart) < 3000U) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        vTaskDelay(pdMS_TO_TICKS(250));
        LOGI("SignSync", "DMD fully suspended for TLS sync (free=%u, largest=%u)",
             static_cast<unsigned>(NetworkBudget::freeInternal()),
             static_cast<unsigned>(NetworkBudget::largestInternalBlock()));
    }

    auto restoreDmdIfSuspended = [&]() {
        if (needsFullDmdSuspend) {
            vTaskDelay(pdMS_TO_TICKS(100));
            NetworkBudget::setOtaUpdateActive(false);
            app.requestFullDmdSuspendForTls(false);
            if (rotationManager) rotationManager->setSuspended(false);
        }
        tele.dmdBlanked.store(false, std::memory_order_release);
    };

    char errBuf[80] = "";
    char errSlug[48] = "";
    uint16_t okCount = 0;

    if (!BoardProfile::current().isStorageAvailable()) {
        strncpy(errBuf, "SD not mounted", sizeof(errBuf) - 1);
    } else {
        // Scoped TLS block guarantees WiFiClientSecure (~42 KB mbedTLS DRAM) + buffers are 100% freed
        // BEFORE Core 1 restores HUB75 DMA via `restoreDmdIfSuspended()`.
        struct TsvSignRow {
            char slug[48];
            uint32_t crc32;
            uint32_t bytes;
        };
        static constexpr size_t kMaxSyncRows = 64U;
        std::unique_ptr<TsvSignRow[]> rows(new (std::nothrow) TsvSignRow[kMaxSyncRows]);
        std::unique_ptr<WiFiClientSecure> tlsClient(new (std::nothrow) WiFiClientSecure());
        size_t rowCount = 0;
        size_t maxRowBytes = 0;

        if (!rows || !tlsClient) {
            snprintf(errBuf, sizeof(errBuf), "OOM init (free=%u)", static_cast<unsigned>(NetworkBudget::freeInternal()));
        } else {
            tlsClient->setInsecure();
            tlsClient->setTimeout(15000);
            tlsClient->setHandshakeTimeout(15);

            HTTPClient http;
            http.setTimeout(15000);
            http.setReuse(true);
            http.setUserAgent("ArcadeMatrix-Signs");

            auto performGet = [&](const char* url) -> int {
                for (int attempt = 0; attempt < 2; ++attempt) {
                    if (!http.begin(*tlsClient, url)) return -1;
                    SemaphoreHandle_t mtx = NetworkBudget::getTlsHandshakeMutex();
                    const bool locked = (mtx != nullptr) && (xSemaphoreTake(mtx, pdMS_TO_TICKS(10000)) == pdTRUE);
                    const int code = http.GET();
                    if (locked) xSemaphoreGive(mtx);
                    if (code > 0 || attempt == 1) return code;
                    http.end();
                    tlsClient->stop();
                    vTaskDelay(pdMS_TO_TICKS(150));
                }
                return -1;
            };

            // 1. Fetch `_catalog/signs.tsv` over TLS (establishes reusable keep-alive TLS session)
            tele.setSlugAndError("signs.tsv", "");
            const int tsvCode = performGet("https://raw.githubusercontent.com/red77290/arcadematrix_sign_studio/main/_catalog/signs.tsv");
            if (tsvCode != HTTP_CODE_OK) {
                snprintf(errBuf, sizeof(errBuf), "Manifest HTTP %d (free=%u)", tsvCode, static_cast<unsigned>(NetworkBudget::freeInternal()));
                http.end();
            } else {
                String tsvBody = http.getString();
                http.end();

                const char* cur = tsvBody.c_str();
                bool isFirstLine = true;
                while (*cur && rowCount < kMaxSyncRows) {
                    const char* nl = strchr(cur, '\n');
                    const size_t lineLen = nl ? static_cast<size_t>(nl - cur) : strlen(cur);
                    const char* nextCur = nl ? (nl + 1) : (cur + lineLen);
                    if (lineLen > 0U) {
                        char lineBuf[160];
                        const size_t cp = (lineLen < sizeof(lineBuf) - 1U) ? lineLen : (sizeof(lineBuf) - 1U);
                        memcpy(lineBuf, cur, cp);
                        lineBuf[cp] = '\0';
                        char* t1 = strchr(lineBuf, '\t');
                        char* t2 = t1 ? strchr(t1 + 1, '\t') : nullptr;
                        if (isFirstLine) {
                            isFirstLine = false;
                            if (strncmp(lineBuf, "id\t", 3) == 0 || strncmp(lineBuf, "slug\t", 5) == 0) {
                                cur = nextCur;
                                continue;
                            }
                        }
                        if (t1 && t2) {
                            *t1 = '\0';
                            *t2 = '\0';
                            TsvSignRow r{};
                            SignEngine::sanitizeSlug(lineBuf, r.slug, sizeof(r.slug));
                            r.crc32 = static_cast<uint32_t>(strtoul(t1 + 1, nullptr, 16));
                            r.bytes = static_cast<uint32_t>(strtoul(t2 + 1, nullptr, 10));
                            if (r.slug[0] != '\0' && r.bytes >= 28U && r.bytes <= engines::signs::kVsgMaxFileBytes) {
                                if (r.bytes > maxRowBytes) maxRowBytes = r.bytes;
                                rows[rowCount++] = r;
                            }
                        }
                    }
                    cur = nextCur;
                }
                tsvBody = String(); // Release TSV string immediately before allocating vsgBuf
            }

            if (errBuf[0] == '\0' && rowCount == 0U) {
                strncpy(errBuf, "Empty signs.tsv", sizeof(errBuf) - 1);
            }

            if (errBuf[0] == '\0') {
                tele.total.store(static_cast<uint16_t>(rowCount), std::memory_order_release);
                tele.completed.store(0U, std::memory_order_release);

                const size_t bufCap = (maxRowBytes < 512U) ? 512U : maxRowBytes;
                std::unique_ptr<uint8_t[]> vsgBuf(new (std::nothrow) uint8_t[bufCap]);
                if (!vsgBuf) {
                    snprintf(errBuf, sizeof(errBuf), "OOM %uB buf", static_cast<unsigned>(bufCap));
                } else {
                    for (size_t i = 0; i < rowCount; ++i) {
                        const auto& r = rows[i];
                        tele.setSlugAndError(r.slug, "");

                        if (sdSignMatchesCrcAndSize(r.slug, r.crc32, r.bytes, vsgBuf.get(), bufCap)) {
                            ++okCount;
                            tele.completed.store(okCount, std::memory_order_release);
                            vTaskDelay(pdMS_TO_TICKS(5));
                            continue;
                        }

                        char url[160];
                        snprintf(url, sizeof(url), "https://raw.githubusercontent.com/red77290/arcadematrix_sign_studio/main/_catalog/%s.vsg", r.slug);
                        const int code = performGet(url);
                        if (code != HTTP_CODE_OK) {
                            http.end();
                            strncpy(errSlug, r.slug, sizeof(errSlug) - 1);
                            snprintf(errBuf, sizeof(errBuf), "HTTP %d (%s)", code, r.slug);
                            break;
                        }

                        const int contentLen = http.getSize();
                        const size_t targetLen = (contentLen >= 28 && static_cast<size_t>(contentLen) <= bufCap)
                            ? static_cast<size_t>(contentLen)
                            : r.bytes;
                        WiFiClient* st = http.getStreamPtr();
                        size_t totalRead = 0;
                        const uint32_t dlStart = millis();
                        while (st && totalRead < targetLen && (millis() - dlStart) < 10000U) {
                            const int avail = st->available();
                            if (avail > 0) {
                                const size_t rem = targetLen - totalRead;
                                const size_t toRead = (static_cast<size_t>(avail) < rem) ? static_cast<size_t>(avail) : rem;
                                const int got = st->read(vsgBuf.get() + totalRead, toRead);
                                if (got > 0) totalRead += static_cast<size_t>(got);
                            } else {
                                if (!http.connected()) break;
                                vTaskDelay(pdMS_TO_TICKS(8));
                            }
                        }
                        http.end();

                        if (totalRead < 28U || !SignEngine::saveVsgToSd(r.slug, vsgBuf.get(), totalRead)) {
                            strncpy(errSlug, r.slug, sizeof(errSlug) - 1);
                            snprintf(errBuf, sizeof(errBuf), "Bad CRC/SD (%s, %uB)", r.slug, static_cast<unsigned>(totalRead));
                            break;
                        }

                        ++okCount;
                        tele.completed.store(okCount, std::memory_order_release);
                        vTaskDelay(pdMS_TO_TICKS(15));
                    }
                }
            }

            http.end();
            tlsClient->stop();
        }
    }

    if (errBuf[0] != '\0') {
        tele.setSlugAndError(errSlug, errBuf);
        tele.state.store(3U, std::memory_order_release);
        LOGW("SignSync", "Sync failed: %s", errBuf);
    } else {
        tele.setSlugAndError("done", "");
        tele.state.store(2U, std::memory_order_release);
        LOGI("SignSync", "Synced %u VSG1 signs to /signs/ on microSD.", static_cast<unsigned>(okCount));
    }

    restoreDmdIfSuspended();
    vTaskDelete(nullptr);
}

template <typename CheckAuthFn>
inline void registerSignApiRoutes(
    AsyncWebServer& server,
    CheckAuthFn checkAuth
) {
    // 1. GET /api/signs — Dynamic options endpoint + catalog metadata (zero SpiRamJsonDocument)
    server.on("/api/signs", HTTP_GET, [](AsyncWebServerRequest* request) {
        std::vector<SignCatalogItem> items;
        SignEngine::listCatalog(items);

        String out;
        out.reserve(512U + items.size() * 96U);
        out = "[{\"value\":\"random\",\"label\":\"Random (All Signs)\",\"preset\":true},"
              "{\"value\":\"cat_arcade_jp\",\"label\":\"Tokyo Game Centers\",\"preset\":true},"
              "{\"value\":\"cat_publishers\",\"label\":\"Arcade & Publishers\",\"preset\":true},"
              "{\"value\":\"cat_consoles\",\"label\":\"Consoles\",\"preset\":true}";
        char entry[192];
        for (const auto& it : items) {
            snprintf(
                entry, sizeof(entry),
                ",{\"value\":\"%s\",\"label\":\"%s\",\"category\":\"%s\",\"bytes\":%u,\"fromSd\":%s}",
                it.id,
                it.label,
                it.category,
                static_cast<unsigned>(it.bytes),
                it.fromSd ? "true" : "false"
            );
            out += entry;
        }
        out += "]";
        request->send(200, "application/json", out);
    });

    // 2. GET /api/signs/state — Live preemption & 60 FPS light-physics state (zero-alloc snprintf)
    server.on("/api/signs/state", HTTP_GET, [](AsyncWebServerRequest* request) {
        const SignLiveStatePod st = SignPreemptController::instance().readState();
        const DecodedSignScene& sc = SignPreemptController::instance().activeScene();
        const auto& p = st.physics;
        const uint8_t m = p.layerMask;
        char buf[640];
        snprintf(
            buf, sizeof(buf),
            "{\"pinned\":%s,\"carousel\":%s,\"carouselIntervalSec\":%u,\"id\":\"%s\",\"resolvedId\":\"%s\","
            "\"sdAvailable\":%s,\"hasPsram\":%s,\"mode3d\":\"%s\",\"wheelPalette\":\"%s\","
            "\"fiberSpeed\":%.2f,\"neonGlow\":%.2f,\"speed3d\":%.2f,\"depth3d\":%.2f,"
            "\"gasFlicker\":%.2f,\"ledBloom\":%.2f,\"coreIntensity\":%.2f,\"yawOffset\":%.3f,\"pitchOffset\":%.3f,"
            "\"layers\":{\"body\":%s,\"box\":%s,\"neon\":%s,\"fiber\":%s,\"sweep\":%s}}",
            st.pinned ? "true" : "false",
            st.carousel ? "true" : "false",
            static_cast<unsigned>(st.carouselIntervalSec),
            st.requestedId,
            sc.resolvedId,
            BoardProfile::current().isStorageAvailable() ? "true" : "false",
            hardwareHAL.capabilities().hasPsram ? "true" : "false",
            engines::signs::signMode3DToStr(p.mode3d),
            engines::signs::signWheelModeToStr(p.wheelOverride),
            static_cast<double>(p.fiberSpeed),
            static_cast<double>(p.neonGlow),
            static_cast<double>(p.speed3d),
            static_cast<double>(p.depth3d),
            static_cast<double>(p.gasFlicker),
            static_cast<double>(p.ledBloom),
            static_cast<double>(p.coreIntensity),
            static_cast<double>(p.yawOffset),
            static_cast<double>(p.pitchOffset),
            (m & 1U) ? "true" : "false",
            (m & 2U) ? "true" : "false",
            (m & 4U) ? "true" : "false",
            (m & 8U) ? "true" : "false",
            (m & 16U) ? "true" : "false"
        );
        request->send(200, "application/json", buf);
    });

    // 3. GET /api/signs/sync-status — Progress bar telemetry for GitHub `_catalog/` sync (zero-alloc snprintf)
    server.on("/api/signs/sync-status", HTTP_GET, [](AsyncWebServerRequest* request) {
        const auto& tele = syncTelemetry();
        const uint8_t stCode = tele.state.load(std::memory_order_acquire);
        const char* stStr = (stCode == 1U) ? "running" : ((stCode == 2U) ? "done" : ((stCode == 3U) ? "error" : "idle"));
        char slug[48], err[96], buf[256];
        tele.readSlugAndError(slug, sizeof(slug), err, sizeof(err));
        snprintf(
            buf, sizeof(buf),
            "{\"state\":\"%s\",\"completed\":%u,\"total\":%u,\"dmdBlanked\":%s,\"currentSlug\":\"%s\",\"error\":\"%s\"}",
            stStr,
            static_cast<unsigned>(tele.completed.load(std::memory_order_acquire)),
            static_cast<unsigned>(tele.total.load(std::memory_order_acquire)),
            tele.dmdBlanked.load(std::memory_order_acquire) ? "true" : "false",
            slug,
            err
        );
        request->send(200, "application/json", buf);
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

        const uint32_t stackSz = hardwareHAL.capabilities().hasPsram ? 12288U : 10240U;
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

    // 6 & 7. POST /api/signs/preempt & POST /api/signs/live — shared JSON handler to save Flash
    auto makePhysicsHandler = [checkAuth](const char* uri, bool isPreempt) {
        return new AsyncCallbackJsonWebHandler(
            uri,
            [checkAuth, isPreempt](AsyncWebServerRequest* request, JsonVariant& json) {
                if (!checkAuth(request)) return;
                if (!json.is<JsonObject>()) {
                    request->send(400, "application/json", "{\"status\":\"error\"}");
                    return;
                }
                JsonObjectConst body = json.as<JsonObjectConst>();
                SignLiveStatePod cur = SignPreemptController::instance().readState();
                engines::signs::SignPhysicsParams nextPhys = cur.physics;
                parsePhysicsFromJson(body, nextPhys);

                int carouselToggle = -1;
                if (!body["carousel"].isNull()) {
                    carouselToggle = body["carousel"].as<bool>() ? 1 : 0;
                }
                if (isPreempt) {
                    const char* reqId = body["id"] | cur.requestedId;
                    if (!SignPreemptController::instance().pinSign(reqId, &nextPhys)) {
                        request->send(404, "application/json", "{\"status\":\"error\"}");
                        return;
                    }
                    if (carouselToggle >= 0) {
                        SignPreemptController::instance().updateLivePhysics(nextPhys, false, carouselToggle);
                    }
                    request->send(200, "application/json", "{\"status\":\"pinned\",\"pinned\":true}");
                } else {
                    const bool ignite = body["ignite"] | false;
                    SignPreemptController::instance().updateLivePhysics(nextPhys, ignite, carouselToggle);
                    request->send(200, "application/json", "{\"status\":\"ok\"}");
                }
            }
        );
    };
    server.addHandler(makePhysicsHandler("/api/signs/preempt", true));
    server.addHandler(makePhysicsHandler("/api/signs/live", false));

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
