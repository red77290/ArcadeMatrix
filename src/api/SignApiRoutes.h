#pragma once

#include <ESPAsyncWebServer.h>
#include <AsyncJson.h>
#include <ArduinoJson.h>
#include <cstring>
#include <vector>

#include "../core/AppRuntime.h"
#include "../core/Logger.h"
#include "../core/NetworkBudget.h"
#include "../engines/SignEngine.h"
#include "../hal/BoardProfile.h"
#include "../hal/HardwareHAL.h"

namespace api {
namespace signs {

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

template <typename CheckAuthFn>
inline void registerSignApiRoutes(
    AsyncWebServer& server,
    CheckAuthFn checkAuth
) {
    // Specific `/api/signs/*` routes MUST be registered BEFORE generic `/api/signs`
    // to prevent any ESPAsyncWebServer prefix-matching collision.

    // 1. GET /api/signs/state — Live preemption & 60 FPS light-physics state (zero-alloc snprintf)
    server.on("/api/signs/state", HTTP_GET, [](AsyncWebServerRequest* request) {
        const SignLiveStatePod st = SignPreemptController::instance().readState();
        const DecodedSignScene& sc = SignPreemptController::instance().activeScene();
        const auto& p = st.physics;
        const uint8_t m = p.layerMask;
        char buf[896];
        int pos = snprintf(
            buf, sizeof(buf),
            "{\"pinned\":%s,\"carousel\":%s,\"carouselIntervalSec\":%u,\"id\":\"%s\",\"resolvedId\":\"%s\","
            "\"sdAvailable\":%s,\"hasPsram\":%s,\"mode3d\":\"%s\",\"wheelPalette\":\"%s\","
            "\"fiberSpeed\":%.2f,\"neonGlow\":%.2f,\"speed3d\":%.2f,\"depth3d\":%.2f,"
            "\"gasFlicker\":%.2f,\"ledBloom\":%.2f,\"coreIntensity\":%.2f,\"yawOffset\":%.3f,\"pitchOffset\":%.3f,"
            "\"layers\":{\"body\":%s,\"box\":%s,\"neon\":%s,\"fiber\":%s,\"sweep\":%s},\"cubeFaces\":[",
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
        if (pos > 0 && static_cast<size_t>(pos) < sizeof(buf)) {
            const uint8_t cn = st.cubeCount > 4U ? 4U : st.cubeCount;
            for (uint8_t i = 0; i < cn && static_cast<size_t>(pos) < sizeof(buf) - 4U; ++i) {
                pos += snprintf(buf + pos, sizeof(buf) - static_cast<size_t>(pos), "%s\"%s\"", i ? "," : "", st.cubeIds[i]);
            }
            snprintf(buf + pos, sizeof(buf) - static_cast<size_t>(pos), "]}");
        }
        request->send(200, "application/json", buf);
    });

    // 2. DELETE /api/signs/preempt — Unpin Max-Priority Preemption & resume rotation
    server.on("/api/signs/preempt", HTTP_DELETE, [checkAuth](AsyncWebServerRequest* request) {
        if (!checkAuth(request)) return;
        SignPreemptController::instance().unpin();
        request->send(200, "application/json", "{\"status\":\"resumed\",\"pinned\":false}");
    });

    // 3 & 4. POST /api/signs/preempt & POST /api/signs/live — shared JSON handler to save Flash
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

                char cIds[4][48] = {};
                int cCnt = -1;
                if (body["cubeFaces"].is<JsonArrayConst>()) {
                    cCnt = 0;
                    for (JsonVariantConst v : body["cubeFaces"].as<JsonArrayConst>()) {
                        if (cCnt >= 4) break;
                        const char* s = v.as<const char*>();
                        if (s && s[0] != '\0') {
                            strncpy(cIds[cCnt], s, sizeof(cIds[cCnt]) - 1U);
                            cIds[cCnt][sizeof(cIds[cCnt]) - 1U] = '\0';
                            ++cCnt;
                        }
                    }
                }
                const char (*cPtr)[48] = (cCnt >= 0) ? cIds : nullptr;

                int carouselToggle = -1;
                if (!body["carousel"].isNull()) {
                    carouselToggle = body["carousel"].as<bool>() ? 1 : 0;
                }
                if (isPreempt) {
                    const char* reqId = body["id"] | cur.requestedId;
                    if (!SignPreemptController::instance().pinSign(reqId, &nextPhys, cPtr, cCnt)) {
                        request->send(404, "application/json", "{\"status\":\"error\"}");
                        return;
                    }
                    if (carouselToggle >= 0) {
                        SignPreemptController::instance().updateLivePhysics(nextPhys, false, carouselToggle);
                    }
                    request->send(200, "application/json", "{\"status\":\"pinned\",\"pinned\":true}");
                } else {
                    const bool ignite = body["ignite"] | false;
                    SignPreemptController::instance().updateLivePhysics(nextPhys, ignite, carouselToggle, cPtr, cCnt);
                    request->send(200, "application/json", "{\"status\":\"ok\"}");
                }
            }
        );
    };
    server.addHandler(makePhysicsHandler("/api/signs/preempt", true));
    server.addHandler(makePhysicsHandler("/api/signs/live", false));

    // 5. POST /api/signs/upload?id=<slug> — Raw binary `.vsg` upload (manual or browser-relayed GitHub sync)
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
                request->_tempObject = nullptr;
                if (total >= 28U && total <= engines::signs::kVsgMaxFileBytes) {
                    if (!hardwareHAL.capabilities().hasPsram &&
                        (NetworkBudget::freeInternal() < total + 10240U || NetworkBudget::largestInternalBlock() < total + 4096U)) {
                        app.requestWebUiSyncWindow(4000U);
                        request->send(503, "application/json", "{\"status\":\"busy\",\"message\":\"Low DRAM, retrying\"}");
                        return;
                    }
                    request->_tempObject = malloc(total);
                    if (!request->_tempObject) {
                        if (!hardwareHAL.capabilities().hasPsram) app.requestWebUiSyncWindow(4000U);
                        request->send(503, "application/json", "{\"status\":\"busy\",\"message\":\"OOM upload buffer\"}");
                        return;
                    }
                    request->onDisconnect([request]() {
                        if (request->_tempObject) {
                            free(request->_tempObject);
                            request->_tempObject = nullptr;
                        }
                    });
                } else {
                    request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Invalid VSG1 file size (28..12288 B)\"}");
                    return;
                }
            }
            if (!request->_tempObject) return;
            if (index + len <= total) {
                memcpy(static_cast<uint8_t*>(request->_tempObject) + index, data, len);
            }
            if (index + len == total) {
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

    // 6. DELETE /api/signs/file?id=<slug> — Remove custom/synced `.vsg` from `/signs/`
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

    // 7. GET /api/signs — Dynamic options endpoint + catalog metadata (zero SpiRamJsonDocument)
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
}

} // namespace signs
} // namespace api
