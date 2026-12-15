#include <algorithm>
#include <cstring>

#include "SignEngine.h"
#include "signs/BuiltinVsgCatalog.h"
#include "../core/Logger.h"
#if defined(ESP32) && !defined(UNIT_TEST)
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "../core/SdLockGuard.h"
#include "../core/SDUtils.h"
#include "../hal/BoardProfile.h"
#endif
#include "../core/drawing/IDrawingSurface.h"

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#if defined(HARDWARE_PROFILE_ESP32_DEV)
#pragma GCC optimize("Os")
#endif

namespace {

bool startsWithIgnoreCase(const char* str, const char* prefix) {
    if (!str || !prefix) return false;
    while (*prefix) {
        char a = (*str >= 'A' && *str <= 'Z') ? static_cast<char>(*str + 32) : *str;
        char b = (*prefix >= 'A' && *prefix <= 'Z') ? static_cast<char>(*prefix + 32) : *prefix;
        if (a != b) return false;
        ++str;
        ++prefix;
    }
    return true;
}

bool equalsIgnoreCase(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? static_cast<char>(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? static_cast<char>(*b + 32) : *b;
        if (ca != cb) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

#if defined(ESP32) && !defined(UNIT_TEST)
void formatHumanLabelFromSlug(const char* slug, char* out, size_t outCap) {
    if (!out || outCap == 0) return;
    size_t j = 0;
    bool capNext = true;
    for (size_t i = 0; slug && slug[i] != '\0' && j + 1 < outCap; ++i) {
        char c = slug[i];
        if (c == '_' || c == '-') {
            out[j++] = ' ';
            capNext = true;
        } else {
            if (capNext && c >= 'a' && c <= 'z') {
                c = static_cast<char>(c - 32);
            }
            out[j++] = c;
            capNext = false;
        }
    }
    out[j] = '\0';
}
#endif

bool readVsgFileFromSd(const char* cleanSlug, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    if (!cleanSlug || cleanSlug[0] == '\0') return false;
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!BoardProfile::current().isStorageAvailable()) return false;
    SdLockGuard guard(pdMS_TO_TICKS(150));
    if (!guard) return false;

    char path[80];
    snprintf(path, sizeof(path), "/signs/%s.vsg", cleanSlug);
    if (!sd.exists(path)) return false;

    FsFile f = sd.open(path, FILE_OPEN_READ);
    if (!f) return false;
    const size_t sz = f.size();
    if (sz < 28U || sz > engines::signs::kVsgMaxFileBytes) {
        f.close();
        return false;
    }
    outBytes.resize(sz);
    const size_t got = f.read(outBytes.data(), sz);
    f.close();
    if (got != sz || !engines::signs::validateVsgHeaderAndCrc(outBytes.data(), outBytes.size())) {
        outBytes.clear();
        return false;
    }
    return true;
#else
    return false;
#endif
}

bool loadRawVsgByExactId(const char* slug, std::vector<uint8_t>& outBytes, const engines::signs::BuiltinVsgEntry** outBuiltin) {
    if (outBuiltin) *outBuiltin = nullptr;
    if (!slug || slug[0] == '\0') return false;

    char clean[48];
    SignEngine::sanitizeSlug(slug, clean, sizeof(clean));
    if (clean[0] == '\0') return false;

    if (readVsgFileFromSd(clean, outBytes)) {
        return true;
    }

    for (size_t i = 0; i < engines::signs::kBuiltinVsgSignCount; ++i) {
        if (equalsIgnoreCase(engines::signs::kBuiltinVsgSigns[i].id, clean)) {
            if (outBuiltin) *outBuiltin = &engines::signs::kBuiltinVsgSigns[i];
            return true;
        }
    }
    return false;
}

} // namespace

// ============================================================================
// SignPreemptController
// ============================================================================

SignPreemptController& SignPreemptController::instance() {
    static SignPreemptController s_inst;
    return s_inst;
}

SignPreemptController::SignPreemptController() {
    if (engines::signs::kBuiltinVsgSignCount > 0) {
        strncpy(m_statePod.requestedId, engines::signs::kBuiltinVsgSigns[0].id, sizeof(m_statePod.requestedId) - 1);
    }
}

void SignPreemptController::writeStatePod(const SignLiveStatePod& next) {
    const uint32_t s = m_stateSeq.load(std::memory_order_relaxed);
    m_stateSeq.store(s + 1U, std::memory_order_release);
    m_statePod = next;
    m_stateSeq.store(s + 2U, std::memory_order_release);
}

SignLiveStatePod SignPreemptController::readState() const {
    SignLiveStatePod snap{};
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint32_t s1 = m_stateSeq.load(std::memory_order_acquire);
        if ((s1 & 1U) != 0U) continue;
        snap = m_statePod;
        const uint32_t s2 = m_stateSeq.load(std::memory_order_acquire);
        if (s1 == s2) return snap;
    }
    return m_statePod;
}

bool SignPreemptController::pinSign(const char* slugOrFilter, const engines::signs::SignPhysicsParams* optionalPhysics) {
    bool shouldRunCarousel = false;
    {
        std::lock_guard<std::mutex> lock(m_core0Mutex);

        const uint8_t nextSlot = (m_activeSlot.load(std::memory_order_relaxed) ^ 1U) & 1U;
        const char* target = (slugOrFilter && slugOrFilter[0] != '\0') ? slugOrFilter : m_statePod.requestedId;
        const engines::signs::SignMode3D effMode = optionalPhysics ? optionalPhysics->mode3d : m_statePod.physics.mode3d;
        const bool needCubeNeighbors = (effMode == engines::signs::SignMode3D::Cube4);
        ++m_carouselSalt;

        if (!SignEngine::loadDecodedScene(target, m_carouselSalt, m_scenes[nextSlot], needCubeNeighbors)) {
            return false;
        }
        m_activeSlot.store(nextSlot, std::memory_order_release);

        SignLiveStatePod next = m_statePod;
        next.pinned = true;
        strncpy(next.requestedId, target, sizeof(next.requestedId) - 1);
        next.requestedId[sizeof(next.requestedId) - 1] = '\0';
        if (optionalPhysics) {
            next.physics = *optionalPhysics;
        }
        next.igniteSeq += 1U;
        next.requestSeq += 1U;
        if (next.requestSeq == 0U) next.requestSeq = 1U;
        m_lastCarouselStepMs = millis();
        shouldRunCarousel = next.carousel;
        writeStatePod(next);
    }
    if (shouldRunCarousel) {
        ensureCarouselWorkerRunning();
    }
    return true;
}

void SignPreemptController::unpin() {
    std::lock_guard<std::mutex> lock(m_core0Mutex);
    SignLiveStatePod next = m_statePod;
    next.pinned = false;
    next.carousel = false;
    writeStatePod(next);

    // Immediately release the inactive double-buffer slot; the previously active slot is
    // freed deterministically by SignEngine::deactivate() -> releaseAllIfUnpinned() once Core 1 stops rendering it.
    const uint8_t inactiveSlot = (m_activeSlot.load(std::memory_order_acquire) ^ 1U) & 1U;
    m_scenes[inactiveSlot].clearRelease();
}

void SignPreemptController::releaseAllIfUnpinned() {
    std::lock_guard<std::mutex> lock(m_core0Mutex);
    if (!m_statePod.pinned) {
        m_scenes[0].clearRelease();
        m_scenes[1].clearRelease();
    }
}

void SignPreemptController::ensureCarouselWorkerRunning() {
#if defined(ESP32) && !defined(UNIT_TEST)
    bool expected = false;
    if (!m_carouselTaskRunning.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    BaseType_t ok = xTaskCreatePinnedToCore(
        &SignPreemptController::carouselWorkerTask,
        "sign_carousel",
        4096U,
        this,
        1,
        nullptr,
        0
    );
    if (ok != pdPASS) {
        m_carouselTaskRunning.store(false, std::memory_order_release);
    }
#endif
}

#if defined(ESP32) && !defined(UNIT_TEST)
void SignPreemptController::carouselWorkerTask(void* param) {
    auto* self = static_cast<SignPreemptController*>(param);
    while (self) {
        const SignLiveStatePod cur = self->readState();
        if (!cur.pinned || !cur.carousel) {
            break;
        }
        self->advanceCarouselIfDue(millis());
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    if (self) {
        self->m_carouselTaskRunning.store(false, std::memory_order_release);
    }
    vTaskDelete(nullptr);
}
#endif

void SignPreemptController::updateLivePhysics(
    const engines::signs::SignPhysicsParams& physics,
    bool triggerIgnite,
    int carouselToggle
) {
    bool shouldRunCarousel = false;
    {
        std::lock_guard<std::mutex> lock(m_core0Mutex);
        SignLiveStatePod next = m_statePod;
        next.physics = physics;
        if (triggerIgnite) {
            next.igniteSeq += 1U;
        }
        if (carouselToggle == 0) {
            next.carousel = false;
        } else if (carouselToggle == 1) {
            next.carousel = true;
            m_lastCarouselStepMs = millis();
        }

        // Lazy-load 3 category neighbors on Core 0 if switching live into 4-face Akihabara Cube mode
        const uint8_t curSlot = m_activeSlot.load(std::memory_order_acquire) & 1U;
        if (next.pinned && physics.mode3d == engines::signs::SignMode3D::Cube4 &&
            m_scenes[curSlot].primary.valid && m_scenes[curSlot].neighborCount == 0U) {
            const uint8_t nextSlot = (curSlot ^ 1U) & 1U;
            const char* target = (m_scenes[curSlot].resolvedId[0] != '\0')
                ? m_scenes[curSlot].resolvedId
                : next.requestedId;
            if (SignEngine::loadDecodedScene(target, m_carouselSalt, m_scenes[nextSlot], /*needCubeNeighbors=*/true)) {
                m_activeSlot.store(nextSlot, std::memory_order_release);
            }
        }

        shouldRunCarousel = next.pinned && next.carousel;
        writeStatePod(next);
    }
    if (shouldRunCarousel) {
        ensureCarouselWorkerRunning();
    }
}

void SignPreemptController::advanceCarouselIfDue(uint32_t nowMs) {
    const SignLiveStatePod cur = readState();
    if (!cur.pinned || !cur.carousel) return;
    const uint32_t intervalMs = static_cast<uint32_t>(std::max<uint16_t>(3U, cur.carouselIntervalSec)) * 1000U;
    if ((nowMs - m_lastCarouselStepMs) < intervalMs) return;

    std::lock_guard<std::mutex> lock(m_core0Mutex);
    if (!m_statePod.pinned || !m_statePod.carousel) return;
    if ((nowMs - m_lastCarouselStepMs) < intervalMs) return;
    m_lastCarouselStepMs = nowMs;

    std::vector<SignCatalogItem> items;
    SignEngine::listCatalog(items);
    if (items.empty()) return;

    const char* currentResolved = m_scenes[m_activeSlot.load(std::memory_order_relaxed) & 1U].resolvedId;
    size_t idx = 0;
    for (size_t i = 0; i < items.size(); ++i) {
        if (equalsIgnoreCase(items[i].id, currentResolved)) {
            idx = (i + 1U) % items.size();
            break;
        }
    }

    const uint8_t nextSlot = (m_activeSlot.load(std::memory_order_relaxed) ^ 1U) & 1U;
    const bool needCubeNeighbors = (m_statePod.physics.mode3d == engines::signs::SignMode3D::Cube4);
    ++m_carouselSalt;
    if (SignEngine::loadDecodedScene(items[idx].id, m_carouselSalt, m_scenes[nextSlot], needCubeNeighbors)) {
        m_activeSlot.store(nextSlot, std::memory_order_release);
        SignLiveStatePod next = m_statePod;
        strncpy(next.requestedId, items[idx].id, sizeof(next.requestedId) - 1);
        next.requestedId[sizeof(next.requestedId) - 1] = '\0';
        next.igniteSeq += 1U;
        writeStatePod(next);
    }
}

void SignPreemptController::reloadActiveIfMatching(const char* slug) {
    if (!slug || slug[0] == '\0') return;
    const SignLiveStatePod cur = readState();
    if (!cur.pinned) return;
    if (equalsIgnoreCase(cur.requestedId, slug)) {
        pinSign(slug, nullptr);
    }
}

// ============================================================================
// SignEngine
// ============================================================================

SignEngine::SignEngine(bool preemptMode) : m_preemptMode(preemptMode) {}

SignEngine::~SignEngine() {
    m_workspace.release();
    m_localScene.clearRelease();
}

void SignEngine::sanitizeSlug(const char* raw, char* out, size_t outCap) {
    if (!out || outCap == 0) return;
    out[0] = '\0';
    if (!raw) return;
    size_t j = 0;
    for (size_t i = 0; raw[i] != '\0' && j + 1 < outCap; ++i) {
        char c = raw[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out[j++] = c;
        } else if (c == '.') {
            break; // stop before .vsg extension if provided
        }
    }
    out[j] = '\0';
}

void SignEngine::listCatalog(std::vector<SignCatalogItem>& outItems) {
    outItems.clear();
    outItems.reserve(48);

    // 1. Seed with built-in `.rodata` catalog
    for (size_t i = 0; i < engines::signs::kBuiltinVsgSignCount; ++i) {
        const auto& b = engines::signs::kBuiltinVsgSigns[i];
        SignCatalogItem item{};
        strncpy(item.id, b.id, sizeof(item.id) - 1);
        strncpy(item.category, b.category, sizeof(item.category) - 1);
        strncpy(item.label, b.label, sizeof(item.label) - 1);
        item.bytes = b.size;
        item.fromSd = false;
        outItems.push_back(item);
    }

#if defined(ESP32) && !defined(UNIT_TEST)
    // 2. Overlay / append `.vsg` files stored on microSD `/signs/` (portable SdFat / SD_MMC via SDUtils.h)
    if (BoardProfile::current().isStorageAvailable()) {
        SdLockGuard guard(pdMS_TO_TICKS(180));
        if (guard && sd.exists("/signs")) {
            FsFile dir = sd.open("/signs", FILE_OPEN_READ);
            if (dir && isDirectory(dir)) {
                FsFile entry;
                for (int guardCount = 0; guardCount < 160 && getNextFile(dir, entry); ++guardCount) {
                    if (!isDirectory(entry)) {
                        char nameBuf[128];
                        if (getFileNameBuffer(entry, nameBuf, sizeof(nameBuf)) && !isMacJunk(nameBuf)) {
                            const char* base = strrchr(nameBuf, '/');
                            base = base ? (base + 1) : nameBuf;
                            const size_t nLen = strlen(base);
                            const size_t fSize = entry.size();
                            if (nLen > 4 && equalsIgnoreCase(base + nLen - 4, ".vsg") &&
                                fSize >= 28U && fSize <= engines::signs::kVsgMaxFileBytes) {
                                char cleanId[48];
                                sanitizeSlug(base, cleanId, sizeof(cleanId));
                                if (cleanId[0] != '\0') {
                                    bool updated = false;
                                    for (auto& existing : outItems) {
                                        if (equalsIgnoreCase(existing.id, cleanId)) {
                                            existing.bytes = static_cast<uint16_t>(fSize);
                                            existing.fromSd = true;
                                            updated = true;
                                            break;
                                        }
                                    }
                                    if (!updated) {
                                        SignCatalogItem item{};
                                        strncpy(item.id, cleanId, sizeof(item.id) - 1);
                                        strncpy(item.category, "custom", sizeof(item.category) - 1);
                                        formatHumanLabelFromSlug(cleanId, item.label, sizeof(item.label));
                                        item.bytes = static_cast<uint16_t>(fSize);
                                        item.fromSd = true;
                                        outItems.push_back(item);
                                    }
                                }
                            }
                        }
                    }
                    entry.close();
                }
                dir.close();
            }
        }
    }
#endif
}

bool SignEngine::loadDecodedScene(
    const char* slugOrFilter,
    uint32_t salt,
    DecodedSignScene& outScene,
    bool needCubeNeighbors
) {
    outScene.clearRelease();

    std::vector<SignCatalogItem> catalog;
    listCatalog(catalog);
    if (catalog.empty()) return false;

    const char* req = (slugOrFilter && slugOrFilter[0] != '\0') ? slugOrFilter : "random";
    int chosenIdx = -1;

    if (equalsIgnoreCase(req, "random") || equalsIgnoreCase(req, "all")) {
        chosenIdx = static_cast<int>(salt % catalog.size());
    } else if (startsWithIgnoreCase(req, "cat_")) {
        const char* catName = req + 4;
        std::vector<size_t> matches;
        for (size_t i = 0; i < catalog.size(); ++i) {
            if (equalsIgnoreCase(catalog[i].category, catName)) {
                matches.push_back(i);
            }
        }
        if (!matches.empty()) {
            chosenIdx = static_cast<int>(matches[salt % matches.size()]);
        } else {
            chosenIdx = static_cast<int>(salt % catalog.size());
        }
    } else {
        char cleanReq[48];
        sanitizeSlug(req, cleanReq, sizeof(cleanReq));
        for (size_t i = 0; i < catalog.size(); ++i) {
            if (equalsIgnoreCase(catalog[i].id, cleanReq)) {
                chosenIdx = static_cast<int>(i);
                break;
            }
        }
        if (chosenIdx < 0) {
            chosenIdx = 0;
        }
    }

    auto decodeCatalogIdx = [&](size_t idx, engines::signs::DecodedVsgSign& dst) -> bool {
        std::vector<uint8_t> sdBuf;
        const engines::signs::BuiltinVsgEntry* builtin = nullptr;
        if (!loadRawVsgByExactId(catalog[idx].id, sdBuf, &builtin)) return false;
        if (!sdBuf.empty()) {
            return engines::signs::decodeVsgBinary(sdBuf.data(), sdBuf.size(), dst);
        }
        if (builtin) {
            return engines::signs::decodeVsgBinary(builtin->data, builtin->size, dst);
        }
        return false;
    };

    if (!decodeCatalogIdx(static_cast<size_t>(chosenIdx), outScene.primary)) {
        // Fallback to builtin[0]
        if (engines::signs::kBuiltinVsgSignCount == 0 ||
            !engines::signs::decodeVsgBinary(
                engines::signs::kBuiltinVsgSigns[0].data,
                engines::signs::kBuiltinVsgSigns[0].size,
                outScene.primary)) {
            return false;
        }
        strncpy(outScene.resolvedId, engines::signs::kBuiltinVsgSigns[0].id, sizeof(outScene.resolvedId) - 1);
        strncpy(outScene.category, engines::signs::kBuiltinVsgSigns[0].category, sizeof(outScene.category) - 1);
    } else {
        strncpy(outScene.resolvedId, catalog[chosenIdx].id, sizeof(outScene.resolvedId) - 1);
        strncpy(outScene.category, catalog[chosenIdx].category, sizeof(outScene.category) - 1);
    }

    // Only decode 3 category neighbors when 4-face Akihabara Rooftop Cube (`cube4`) is active or default,
    // saving ~3x vector DRAM on non-PSRAM esp32dev for 2D / Spin360 / Gimbal modes.
    outScene.neighborCount = 0;
    if (needCubeNeighbors || outScene.primary.default3d == engines::signs::SignMode3D::Cube4) {
        std::vector<size_t> pool;
        for (size_t i = 0; i < catalog.size(); ++i) {
            if (static_cast<int>(i) != chosenIdx && equalsIgnoreCase(catalog[i].category, outScene.category)) {
                pool.push_back(i);
            }
        }
        for (size_t i = 0; i < catalog.size() && pool.size() < 3U; ++i) {
            if (static_cast<int>(i) != chosenIdx) {
                pool.push_back(i);
            }
        }

        for (size_t f = 0; f < pool.size() && outScene.neighborCount < 3U; ++f) {
            if (decodeCatalogIdx(pool[f], outScene.neighbors[outScene.neighborCount])) {
                ++outScene.neighborCount;
            }
        }
    }

    return true;
}

bool SignEngine::saveVsgToSd(const char* rawSlug, const uint8_t* data, size_t len, char* outCleanSlug, size_t slugCap) {
    char clean[48];
    sanitizeSlug(rawSlug, clean, sizeof(clean));
    if (clean[0] == '\0' || !engines::signs::validateVsgHeaderAndCrc(data, len)) {
        return false;
    }
    if (outCleanSlug && slugCap > 0) {
        strncpy(outCleanSlug, clean, slugCap - 1);
        outCleanSlug[slugCap - 1] = '\0';
    }
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!BoardProfile::current().isStorageAvailable()) return false;
    SdLockGuard guard(pdMS_TO_TICKS(300));
    if (!guard) return false;
    if (!sd.exists("/signs")) {
        sd.mkdir("/signs");
    }
    char tmpPath[84], finalPath[80];
    snprintf(tmpPath, sizeof(tmpPath), "/signs/%s.tmp", clean);
    snprintf(finalPath, sizeof(finalPath), "/signs/%s.vsg", clean);
    if (sd.exists(tmpPath)) sd.remove(tmpPath);
    FsFile f = sd.open(tmpPath, FILE_OPEN_WRITE);
    if (!f) return false;
    const size_t written = f.write(data, len);
    f.close();
    if (written != len) {
        sd.remove(tmpPath);
        return false;
    }
    if (sd.exists(finalPath)) sd.remove(finalPath);
    if (!sd.rename(tmpPath, finalPath)) {
        sd.remove(tmpPath);
        return false;
    }
    return true;
#else
    return true;
#endif
}

bool SignEngine::deleteVsgFromSd(const char* rawSlug) {
    char clean[48];
    sanitizeSlug(rawSlug, clean, sizeof(clean));
    if (clean[0] == '\0') return false;
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!BoardProfile::current().isStorageAvailable()) return false;
    SdLockGuard guard(pdMS_TO_TICKS(200));
    if (!guard) return false;
    char finalPath[80];
    snprintf(finalPath, sizeof(finalPath), "/signs/%s.vsg", clean);
    if (!sd.exists(finalPath)) return false;
    return sd.remove(finalPath);
#else
    return false;
#endif
}

void SignEngine::applyConfig(const EngineConfig* config) {
    if (!config || m_preemptMode) return;

    String sid = config->getString("sign_id", "random");
    sid.trim();
    if (sid.isEmpty()) sid = "random";
    if (strncmp(m_configuredSignId, sid.c_str(), sizeof(m_configuredSignId) - 1) != 0) {
        strncpy(m_configuredSignId, sid.c_str(), sizeof(m_configuredSignId) - 1);
        m_configuredSignId[sizeof(m_configuredSignId) - 1] = '\0';
        m_sceneDirty = true;
    }

    String m3d = config->getString("sign_mode_3d", "auto");
    const engines::signs::SignMode3D nextMode3d = engines::signs::parseSignMode3D(m3d.c_str());
    if (nextMode3d == engines::signs::SignMode3D::Cube4 &&
        m_params.mode3d != engines::signs::SignMode3D::Cube4) {
        m_sceneDirty = true;
    }
    m_params.mode3d = nextMode3d;

    String wh = config->getString("sign_wheel_palette", "auto");
    m_params.wheelOverride = engines::signs::parseSignWheelMode(wh.c_str());

    m_params.fiberSpeed    = std::max(0.0f,  std::min(3.0f, config->getFloat("sign_fiber_speed", 1.10f)));
    m_params.neonGlow      = std::max(0.0f,  std::min(2.2f, config->getFloat("sign_neon_glow", 1.05f)));
    m_params.speed3d       = std::max(0.0f,  std::min(2.5f, config->getFloat("sign_3d_speed", 1.00f)));
    m_params.depth3d       = std::max(0.15f, std::min(2.2f, config->getFloat("sign_3d_depth", 1.00f)));
    m_params.gasFlicker    = std::max(0.0f,  std::min(1.0f, config->getFloat("sign_gas_flicker", 0.20f)));
    m_params.ledBloom      = std::max(0.0f,  std::min(1.0f, config->getFloat("sign_led_bloom", 0.25f)));
    m_params.coreIntensity = std::max(0.5f,  std::min(1.6f, config->getFloat("sign_core_intensity", 1.00f)));

    uint8_t mask = 0U;
    if (config->getBool("sign_layer_body", true))  mask |= engines::signs::kSignLayerBody;
    if (config->getBool("sign_layer_box", true))   mask |= engines::signs::kSignLayerBox;
    if (config->getBool("sign_layer_neon", true))  mask |= engines::signs::kSignLayerNeon;
    if (config->getBool("sign_layer_fiber", true)) mask |= engines::signs::kSignLayerFiber;
    if (config->getBool("sign_layer_sweep", true)) mask |= engines::signs::kSignLayerSweep;
    m_params.layerMask = mask;
}

void SignEngine::ensureLocalSceneLoaded() {
    if (m_preemptMode) return;
    const bool isRandomOrCat = equalsIgnoreCase(m_configuredSignId, "random") ||
                               equalsIgnoreCase(m_configuredSignId, "all") ||
                               startsWithIgnoreCase(m_configuredSignId, "cat_");
    const bool needCubeNeighbors = (m_params.mode3d == engines::signs::SignMode3D::Cube4);
    if (!m_localScene.primary.valid || m_sceneDirty || isRandomOrCat ||
        (needCubeNeighbors && m_localScene.neighborCount == 0U)) {
        ++m_visitSalt;
        loadDecodedScene(m_configuredSignId, m_visitSalt + millis(), m_localScene, needCubeNeighbors);
        m_sceneDirty = false;
    }
}

EngineError SignEngine::initialize(EngineContext* context, const EngineConfig* config) {
    m_hasPsram = context ? context->hasPsram() : false;
    if (context) {
        m_geometry = context->getGeometry();
        if ((m_geometry.width == 0U || m_geometry.height == 0U) && context->getSurface()) {
            m_geometry.width = static_cast<uint16_t>(context->getSurface()->width());
            m_geometry.height = static_cast<uint16_t>(context->getSurface()->height());
        }
    }
    if (config && !m_preemptMode) {
        applyConfig(config);
    }
    return EngineError::OK;
}

void SignEngine::prefetchData() {
    if (!m_preemptMode) {
        ensureLocalSceneLoaded();
    }
}

void SignEngine::activate() {
    m_paused = false;
    m_renderedNewFrame = false;
    m_lastTickMs = millis();
    m_ignitionStartMs = m_lastTickMs;
    m_autoPhaseSec = 0.0f;

    const uint16_t w = m_geometry.width > 0 ? m_geometry.width : 64U;
    const uint16_t h = m_geometry.height > 0 ? m_geometry.height : 32U;
    m_workspace.ensure(w, h, m_hasPsram);

    if (!m_preemptMode) {
        ensureLocalSceneLoaded();
    } else {
        m_lastSeenIgniteSeq = SignPreemptController::instance().readState().igniteSeq;
    }
}

void SignEngine::pause() {
    m_paused = true;
    m_renderedNewFrame = false;
}

void SignEngine::resume() {
    m_paused = false;
    m_lastTickMs = millis();
    const uint16_t w = m_geometry.width > 0 ? m_geometry.width : 64U;
    const uint16_t h = m_geometry.height > 0 ? m_geometry.height : 32U;
    m_workspace.ensure(w, h, m_hasPsram);
}

void SignEngine::deactivate() {
    m_paused = false;
    m_renderedNewFrame = false;
    // Release workspace & local/preempt vectors completely (0 surviving bytes in esp32dev Sandbox Zone - Golden Rule #16/#23)
    m_workspace.release();
    if (!m_preemptMode) {
        m_localScene.clearRelease();
        m_sceneDirty = true;
    } else {
        SignPreemptController::instance().releaseAllIfUnpinned();
    }
}

void SignEngine::onConfigChanged(const EngineConfig* config) {
    if (config && !m_preemptMode) {
        applyConfig(config);
        ensureLocalSceneLoaded();
    }
}

void SignEngine::onDisplayGeometryChanged(const DisplayGeometry& geometry) {
    m_geometry = geometry;
    if (m_workspace.ready() && (m_workspace.width() != geometry.width || m_workspace.height() != geometry.height)) {
        m_workspace.ensure(geometry.width, geometry.height, m_hasPsram);
    }
}

void SignEngine::update(EngineContext* /*context*/) {
    // Strictly zero heap allocation, zero mutex, zero SD I/O on Core 1 hot-path (`v4-invariants.md`)
    if (m_paused) return;
    const uint32_t nowMs = millis();
    uint32_t dtMs = nowMs - m_lastTickMs;
    m_lastTickMs = nowMs;
    if (dtMs > 100U) dtMs = 16U;

    if (m_preemptMode) {
        const SignLiveStatePod live = SignPreemptController::instance().readState();
        m_params = live.physics;
        if (live.igniteSeq != m_lastSeenIgniteSeq) {
            m_lastSeenIgniteSeq = live.igniteSeq;
            m_ignitionStartMs = nowMs;
        }
    }

    m_autoPhaseSec += (static_cast<float>(dtMs) * 0.001f) * m_params.speed3d;
}

void SignEngine::render(EngineContext* context) {
    if (m_paused || !context) {
        m_renderedNewFrame = false;
        return;
    }
    IDrawingSurface* s = context->getSurface();
    if (!s || !m_workspace.ready()) {
        m_renderedNewFrame = false;
        return;
    }

    const DecodedSignScene& scene = m_preemptMode
        ? SignPreemptController::instance().activeScene()
        : m_localScene;
    if (!scene.primary.valid) {
        s->clear(0);
        m_renderedNewFrame = true;
        return;
    }

    const engines::signs::DecodedVsgSign* cubeFaces[4] = {
        &scene.primary,
        scene.neighborCount >= 1 ? &scene.neighbors[0] : &scene.primary,
        scene.neighborCount >= 2 ? &scene.neighbors[1] : &scene.primary,
        scene.neighborCount >= 3 ? &scene.neighbors[2] : (scene.neighborCount >= 1 ? &scene.neighbors[0] : &scene.primary)
    };

    const uint32_t nowMs = millis();
    const uint32_t elapsedIgnition = nowMs >= m_ignitionStartMs ? (nowMs - m_ignitionStartMs) : 0U;
    const float nowSec = static_cast<float>(nowMs) * 0.001f;

    engines::signs::renderVsgVectorFrame(
        s,
        m_workspace,
        scene.primary,
        cubeFaces,
        4U,
        m_params,
        m_autoPhaseSec,
        nowSec,
        elapsedIgnition
    );
    m_renderedNewFrame = true;
}

EngineDescriptor SignEngineDescriptorHandler::getDescriptor() const {
    EngineDescriptor desc;
    desc.metadata = {"sign", "Vintage Arcade Sign", "media", FIRMWARE_VERSION};
    desc.capabilities.supports_128x32 = true;
    desc.capabilities.supports_256x64 = true;
    desc.capabilities.realtime = true;
    desc.capabilities.interruptible = true;
    desc.capabilities.allowsOverlay = true;
    desc.capabilities.allowRotation = true;

    desc.requirements.needsPsram = false;
    desc.requirements.needsNetwork = false;
    desc.requirements.needsSd = false;
    desc.requirements.targetFps = 60;
    desc.requirements.prefersDoubleBuffer = true;
    desc.requirements.supportsSingleBuffer = true;
    desc.requirements.internalPersistentBytes = 38000;
    desc.requirements.internalContiguousBytes = 10240;

    static constexpr FieldTableEntry kFields[] = {
        ConfigField("sign_id", ConfigType::ENUM, "Arcade Sign", "Select a specific VSG1 sign, category playlist, or random rotation", "random", false, "", "", "", "", "/api/signs", false, "", ValidationPolicy::Accept),
        ConfigField("sign_mode_3d", ConfigType::ENUM, "3D Projection Mode", "2D Front, 3D 360 Spin, 3D Gimbal, or 4-Face Akihabara Rooftop Cube", "auto", false, "", "", "", "auto:Auto (Sign Recipe),2d:2D Front,spin360:3D 360 Spin,gimbal:3D Gimbal,cube4:3D Akihabara Cube", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_wheel_palette", ConfigType::ENUM, "Dichroic Color Wheel", "Halogen color wheel palette driving optic fibers", "auto", false, "", "", "", "auto:Auto (Sign Recipe),rainbow:Halogen Rainbow,sega:SEGA Cyan / Blue,gold_cyan:Arcade Gold / Cyan,danmaku:Cave Danmaku Pink,xbox:Xbox Neon Green", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_fiber_speed", ConfigType::FLOAT, "Fiber Wheel Speed", "Rotation speed multiplier of the dichroic fiber wheel (0.0x - 3.0x)", "1.1", false, "0.0", "3.0", "0.05", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_neon_glow", ConfigType::FLOAT, "Gas Neon Halo", "Dual-exponential gas neon halo diffusion intensity (0.0 - 2.2)", "1.05", false, "0.0", "2.2", "0.05", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_3d_speed", ConfigType::FLOAT, "3D Rotation Speed", "Angular velocity multiplier for 3D Spin, Gimbal, and Akihabara Cube", "1.0", false, "0.0", "2.5", "0.05", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_3d_depth", ConfigType::FLOAT, "3D Extrusion Depth", "Physical thickness multiplier of the monolithic 3D extruded block", "1.0", false, "0.15", "2.2", "0.05", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_gas_flicker", ConfigType::FLOAT, "Gas Micro-Flicker", "37 Hz high-voltage ballast plasma hum and micro-dropouts (0.0 - 1.0)", "0.20", false, "0.0", "1.0", "0.02", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_led_bloom", ConfigType::FLOAT, "Optical LED Bloom", "4-neighbor SMD optical diffusion across adjacent LEDs (0.0 - 1.0)", "0.25", false, "0.0", "1.0", "0.05", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_core_intensity", ConfigType::FLOAT, "Tube / Spot Core", "Hot neon tube core brightness and CPS chrome specular sheen (0.5 - 1.6)", "1.0", false, "0.5", "1.6", "0.05", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_layer_body", ConfigType::BOOLEAN, "Logo / Tubes Layer", "Enable primary vector neon tubes and typography", "true", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_layer_box", ConfigType::BOOLEAN, "Acrylic Lightbox Layer", "Enable backlit thermoformed acrylic lightbox casing", "true", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_layer_neon", ConfigType::BOOLEAN, "Gas Neon Halo Layer", "Enable real-time distance-field gas neon halo", "true", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_layer_fiber", ConfigType::BOOLEAN, "Optic Fibers / Bulbs Layer", "Enable dichroic fiber-optic strands and chasing marquee bulbs", "true", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_layer_sweep", ConfigType::BOOLEAN, "Chrome / Spots Layer", "Enable CPS metallic specular spotlight sweep", "true", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault)
    };
    desc.schema.fields.assign(kFields, kFields + (sizeof(kFields) / sizeof(kFields[0])));
    desc.factory = []() { return std::unique_ptr<IEngine>(new SignEngine(false)); };
    return desc;
}
