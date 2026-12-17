#pragma once

#include <ESPAsyncWebServer.h>
#include <AsyncJson.h>
#include <ArduinoJson.h>
#include <cstring>
#include <new>

#include "../core/AppRuntime.h"
#include "../core/Logger.h"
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
    if (!body["doubleSided"].isNull()) {
        p.doubleSided = body["doubleSided"].as<bool>();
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
        char buf[896];
        formatSignStateJson(
            BoardProfile::current().isStorageAvailable(),
            hardwareHAL.capabilities().hasPsram,
            buf,
            sizeof(buf)
        );
        request->send(200, "application/json", buf);
    });

    // 2. DELETE /api/signs/preempt — Unpin Max-Priority Preemption & resume rotation
    server.on("/api/signs/preempt", HTTP_DELETE, [checkAuth](AsyncWebServerRequest* request) {
        if (!checkAuth(request)) return;
        SignPreemptController::instance().unpin();
        SignPreemptController::instance().savePersistedState();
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
                    SignPreemptController::instance().savePersistedState();
                    request->send(200, "application/json", "{\"status\":\"pinned\",\"pinned\":true}");
                } else {
                    const bool ignite = body["ignite"] | false;
                    const bool persist = body["persist"] | true;
                    SignPreemptController::instance().updateLivePhysics(nextPhys, ignite, carouselToggle, cPtr, cCnt);
                    if (persist) {
                        SignPreemptController::instance().savePersistedState();
                    }
                    request->send(200, "application/json", "{\"status\":\"ok\"}");
                }
            }
        );
    };
    server.addHandler(makePhysicsHandler("/api/signs/preempt", true));
    server.addHandler(makePhysicsHandler("/api/signs/live", false));

    // 5. POST /api/signs/upload?id=<slug>&name=<label>&tags=<t1,t2> — Zero-RAM-buffer streaming `.vsg` upload to microSD
    server.on(
        "/api/signs/upload",
        HTTP_POST,
        [checkAuth](AsyncWebServerRequest* request) {
            if (!checkAuth(request)) return;
            auto* ctx = static_cast<VsgSdUploadStream*>(request->_tempObject);
            request->_tempObject = nullptr;
            if (!ctx) {
                request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Empty upload\"}");
                return;
            }
            char resp[288];
            const int code = ctx->finishAndFormatJson(resp, sizeof(resp));
            delete ctx;
            request->send(code, "application/json", resp);
        },
        nullptr,
        [](AsyncWebServerRequest* request, uint8_t* data, size_t len, size_t index, size_t total) {
            if (!WebServerAPI::isRequestAuthorized(request)) return;
            auto* ctx = static_cast<VsgSdUploadStream*>(request->_tempObject);
            if (!ctx) {
                ctx = new (std::nothrow) VsgSdUploadStream();
                if (!ctx) return;
                request->_tempObject = ctx;
                request->onDisconnect([request]() {
                    auto* c = static_cast<VsgSdUploadStream*>(request->_tempObject);
                    if (c) {
                        c->abort();
                        delete c;
                        request->_tempObject = nullptr;
                    }
                });
                String rawId = request->hasParam("id") ? request->getParam("id")->value() : "";
                String rawName = request->hasParam("name")
                    ? request->getParam("name")->value()
                    : (request->hasParam("label") ? request->getParam("label")->value() : "");
                String rawTags = request->hasParam("tags") ? request->getParam("tags")->value() : "";
                ctx->begin(rawId.c_str(), total, rawName.c_str(), rawTags.c_str());
            }
            if (len > 0U && ctx->error == VsgUploadErr::Ok) {
                ctx->writeChunk(data, len, index);
            }
        }
    );

    // 6. POST /api/signs/meta — Save display label & comma-separated tags in `/signs/_tags.tsv`
    server.addHandler(new AsyncCallbackJsonWebHandler(
        "/api/signs/meta",
        [checkAuth](AsyncWebServerRequest* request, JsonVariant& json) {
            if (!checkAuth(request)) return;
            if (!json.is<JsonObject>()) {
                request->send(400, "application/json", "{\"status\":\"error\"}");
                return;
            }
            JsonObjectConst body = json.as<JsonObjectConst>();
            char slug[48], lbl[40], tgs[48], cat[16];
            SignEngine::sanitizeSlug(body["id"] | "", slug, sizeof(slug));
            if (slug[0] == '\0') {
                request->send(400, "application/json", "{\"status\":\"error\",\"message\":\"Missing id\"}");
                return;
            }
            const char* rawLbl = body["label"] | (body["name"] | "");
            const char* rawTgs = body["tags"] | "";
            SignEngine::sanitizeLabel(rawLbl, lbl, sizeof(lbl));
            SignEngine::sanitizeTags(rawTgs, tgs, sizeof(tgs));
            if (!SignEngine::saveSignMetaToSd(slug, lbl, tgs)) {
                request->send(503, "application/json", "{\"status\":\"error\",\"message\":\"SD unavailable\"}");
                return;
            }
            SignEngine::firstTag(tgs, cat, sizeof(cat));
            char resp[256];
            snprintf(
                resp, sizeof(resp),
                "{\"status\":\"ok\",\"id\":\"%s\",\"label\":\"%s\",\"category\":\"%s\",\"tags\":\"%s\"}",
                slug, lbl, cat, tgs
            );
            request->send(200, "application/json", resp);
        }
    ));

    // 7. DELETE /api/signs/file?id=<slug> — Remove custom/synced `.vsg` from `/signs/`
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

    // 7. GET /api/signs — Zero-vector chunked catalog stream (~360 B RAM, zero shared_ptr bloat)
    server.on("/api/signs", HTTP_GET, [](AsyncWebServerRequest* request) {
        SignCatalogJsonStreamer* streamer = createSignCatalogStream();
        if (!streamer) {
            request->send(503, "application/json", "[]");
            return;
        }
        request->_tempObject = streamer;
        request->onDisconnect([request]() {
            destroySignCatalogStream(static_cast<SignCatalogJsonStreamer*>(request->_tempObject));
            request->_tempObject = nullptr;
        });
        AsyncWebServerResponse* response = request->beginChunkedResponse(
            "application/json",
            [streamer](uint8_t* buf, size_t maxLen, size_t /*index*/) -> size_t {
                if (maxLen == 0U) return RESPONSE_TRY_AGAIN;
                return fillSignCatalogChunk(streamer, buf, maxLen);
            }
        );
        response->addHeader("Cache-Control", "no-cache");
        request->send(response);
    });
}

} // namespace signs
} // namespace api
