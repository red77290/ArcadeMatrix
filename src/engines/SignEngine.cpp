#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>

#include "SignEngine.h"
#include "signs/BuiltinVsgCatalog.h"
#include "../core/Logger.h"
#if defined(ESP32) && !defined(UNIT_TEST)
#include <esp_heap_caps.h>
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

#if defined(HARDWARE_PROFILE_ESP32_DEV)
__attribute__((noinline))
#endif
void copyCstr(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0U) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    strncpy(dst, src, cap - 1U);
    dst[cap - 1U] = '\0';
}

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

struct RawVsgBuf {
    uint8_t* ptr = nullptr;
    size_t len = 0;
    void release() {
        if (ptr) {
#if defined(ESP32) && !defined(UNIT_TEST) && AM_CAP_PSRAM_FEATURES
            heap_caps_free(ptr);
#else
            free(ptr);
#endif
            ptr = nullptr;
        }
        len = 0;
    }
    ~RawVsgBuf() { release(); }
};

bool readVsgFileFromSd(const char* cleanSlug, RawVsgBuf& outBytes) {
    outBytes.release();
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
#if AM_CAP_PSRAM_FEATURES
    uint8_t* mem = static_cast<uint8_t*>(heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!mem) mem = static_cast<uint8_t*>(malloc(sz));
#else
    if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < sz + 2048U ||
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < sz + 4096U) {
        f.close();
        return false;
    }
    uint8_t* mem = static_cast<uint8_t*>(malloc(sz));
#endif
    if (!mem) {
        f.close();
        return false;
    }
    const size_t got = f.read(mem, sz);
    f.close();
    if (got != sz || !engines::signs::validateVsgHeaderAndCrc(mem, sz)) {
#if AM_CAP_PSRAM_FEATURES
        heap_caps_free(mem);
#else
        free(mem);
#endif
        return false;
    }
    outBytes.ptr = mem;
    outBytes.len = sz;
    return true;
#else
    return false;
#endif
}

bool loadRawVsgByExactId(const char* slug, RawVsgBuf& outBytes, const engines::signs::BuiltinVsgEntry** outBuiltin) {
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
    m_carouselActive.store(next.pinned && next.carousel, std::memory_order_release);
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

void SignPreemptController::releaseInactiveSlotAfterFrame(uint8_t oldSlot) {
    // Core 0 QSBR reclamation: `m_activeSlot` has already flipped to the new slot.
    // Wait until Core 1 is no longer inside `render()` (even epoch or epoch advanced),
    // then immediately free `m_scenes[oldSlot]` so esp32dev never keeps two decoded
    // scenes (or two 4-face cubes) resident in DRAM while browsing signs.
#if defined(ESP32) && !defined(UNIT_TEST)
    const uint32_t e0 = m_renderEpoch.load(std::memory_order_acquire);
    if ((e0 & 1U) != 0U) {
        const uint32_t startMs = millis();
        while ((millis() - startMs) < 250U) {
            const uint32_t eNow = m_renderEpoch.load(std::memory_order_acquire);
            if (eNow != e0 && ((eNow & 1U) == 0U || (eNow - e0) >= 2U)) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
#endif
    m_scenes[oldSlot & 1U].clearRelease();
}

bool SignPreemptController::decodeIntoControllerSlotLocked(
    const char* target,
    bool needCubeNeighbors,
    const char (*customCubeIds)[48],
    uint8_t customCubeCount
) {
    const uint8_t oldSlot = m_activeSlot.load(std::memory_order_acquire) & 1U;
    const uint8_t nextSlot = (oldSlot ^ 1U) & 1U;
    ++m_carouselSalt;

#if defined(ESP32) && !defined(UNIT_TEST) && !AM_CAP_PSRAM_FEATURES
    // On non-PSRAM esp32dev, reclaim the outgoing scene's vector DRAM (~4-8 KB) BEFORE reading
    // and decoding the next `.vsg` so two scenes + RawVsgBuf never overlap in internal SRAM.
    m_scenes[nextSlot].clearRelease();
    m_activeSlot.store(nextSlot, std::memory_order_release);
    releaseInactiveSlotAfterFrame(oldSlot);

    if (!SignEngine::loadDecodedScene(target, m_carouselSalt, m_scenes[oldSlot], needCubeNeighbors, customCubeIds, customCubeCount)) {
        return false;
    }
    m_activeSlot.store(oldSlot, std::memory_order_release);
    return true;
#else
    if (!SignEngine::loadDecodedScene(target, m_carouselSalt, m_scenes[nextSlot], needCubeNeighbors, customCubeIds, customCubeCount)) {
        return false;
    }
    m_activeSlot.store(nextSlot, std::memory_order_release);
    releaseInactiveSlotAfterFrame(oldSlot);
    return true;
#endif
}

static bool copyCubeIdsIfChanged(
    char dstIds[4][48],
    uint8_t& dstCount,
    const char (*srcIds)[48],
    int srcCount
) {
    if (srcCount < 0) return false;
    const uint8_t clamped = (srcCount > 4) ? 4U : static_cast<uint8_t>(srcCount);
    bool changed = (clamped != dstCount);
    char clean[4][48] = {};
    uint8_t outN = 0;
    for (uint8_t i = 0; i < clamped && srcIds; ++i) {
        char slug[48];
        SignEngine::sanitizeSlug(srcIds[i], slug, sizeof(slug));
        if (slug[0] == '\0') continue;
        bool dup = false;
        for (uint8_t j = 0; j < outN; ++j) {
            if (equalsIgnoreCase(clean[j], slug)) { dup = true; break; }
        }
        if (!dup && outN < 4U) {
            copyCstr(clean[outN], sizeof(clean[outN]), slug);
            ++outN;
        }
    }
    if (outN != dstCount) changed = true;
    for (uint8_t i = 0; i < 4U; ++i) {
        if (!changed && i < outN && !equalsIgnoreCase(dstIds[i], clean[i])) {
            changed = true;
        }
        memcpy(dstIds[i], clean[i], sizeof(dstIds[i]));
    }
    dstCount = outN;
    return changed;
}

bool SignPreemptController::pinSign(
    const char* slugOrFilter,
    const engines::signs::SignPhysicsParams* optionalPhysics,
    const char (*customCubeIds)[48],
    int customCubeCount
) {
    bool shouldRunCarousel = false;
    {
        std::lock_guard<std::mutex> lock(m_core0Mutex);

        SignLiveStatePod next = m_statePod;
        (void)copyCubeIdsIfChanged(next.cubeIds, next.cubeCount, customCubeIds, customCubeCount);

        const char* target = (slugOrFilter && slugOrFilter[0] != '\0') ? slugOrFilter : next.requestedId;
        const engines::signs::SignMode3D effMode = optionalPhysics ? optionalPhysics->mode3d : next.physics.mode3d;
        const bool needCubeNeighbors = (effMode == engines::signs::SignMode3D::Cube4);

        if (!decodeIntoControllerSlotLocked(
                target, needCubeNeighbors,
                needCubeNeighbors ? next.cubeIds : nullptr,
                needCubeNeighbors ? next.cubeCount : 0U)) {
            return false;
        }

        next.pinned = true;
        copyCstr(next.requestedId, sizeof(next.requestedId), target);
        if (startsWithIgnoreCase(target, "cat_")) {
            SignEngine::sanitizeSlug(target + 4, m_carouselFilter, sizeof(m_carouselFilter));
        } else {
            m_carouselFilter[0] = '\0';
        }
        const uint8_t actSlot = m_activeSlot.load(std::memory_order_relaxed) & 1U;
        copyCstr(m_carouselCursor, sizeof(m_carouselCursor), m_scenes[actSlot].resolvedId);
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

namespace {
struct PersistedSignStateBin {
    uint32_t magic;
    uint16_t version;
    uint16_t podSize;
    SignLiveStatePod pod;
    uint32_t crc32;
};
constexpr uint32_t kSignStateMagic = 0x314E4753U; // "SGN1"
constexpr uint16_t kSignStateVersion = 1U;
constexpr const char* kSignStatePath = "/signs/_state.bin";
constexpr const char* kSignStateTmpPath = "/signs/_state.tmp";
} // namespace

void SignPreemptController::savePersistedState() const {
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!BoardProfile::current().isStorageAvailable()) return;
    PersistedSignStateBin bin{};
    bin.magic = kSignStateMagic;
    bin.version = kSignStateVersion;
    bin.podSize = static_cast<uint16_t>(sizeof(SignLiveStatePod));
    bin.pod = readState();
    bin.crc32 = engines::signs::computeVsgCrc32(
        reinterpret_cast<const uint8_t*>(&bin),
        offsetof(PersistedSignStateBin, crc32)
    );
    SdLockGuard guard(pdMS_TO_TICKS(250));
    if (!guard) return;
    if (!sd.exists("/signs")) (void)sd.mkdir("/signs");
    if (sd.exists(kSignStateTmpPath)) (void)sd.remove(kSignStateTmpPath);
    FsFile f = sd.open(kSignStateTmpPath, FILE_OPEN_WRITE);
    if (!f) return;
    const size_t wr = f.write(reinterpret_cast<const uint8_t*>(&bin), sizeof(bin));
    f.close();
    if (wr != sizeof(bin)) {
        (void)sd.remove(kSignStateTmpPath);
        return;
    }
    if (sd.exists(kSignStatePath)) (void)sd.remove(kSignStatePath);
    (void)sd.rename(kSignStateTmpPath, kSignStatePath);
#endif
}

bool SignPreemptController::loadPersistedState() {
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!BoardProfile::current().isStorageAvailable()) return false;
    PersistedSignStateBin bin{};
    {
        SdLockGuard guard(pdMS_TO_TICKS(1500));
        if (!guard || !sd.exists(kSignStatePath)) return false;
        FsFile f = sd.open(kSignStatePath, FILE_OPEN_READ);
        if (!f) return false;
        const size_t rd = f.read(reinterpret_cast<uint8_t*>(&bin), sizeof(bin));
        f.close();
        if (rd != sizeof(bin)) return false;
    }
    if (bin.magic != kSignStateMagic || bin.version != kSignStateVersion ||
        bin.podSize != static_cast<uint16_t>(sizeof(SignLiveStatePod))) {
        return false;
    }
    const uint32_t actualCrc = engines::signs::computeVsgCrc32(
        reinterpret_cast<const uint8_t*>(&bin),
        offsetof(PersistedSignStateBin, crc32)
    );
    if (actualCrc != bin.crc32) return false;

    SignLiveStatePod& pod = bin.pod;
    pod.requestedId[sizeof(pod.requestedId) - 1U] = '\0';
    if (pod.requestedId[0] == '\0') copyCstr(pod.requestedId, sizeof(pod.requestedId), "mikado_neon");
    if (pod.cubeCount > 4U) pod.cubeCount = 4U;
    for (uint8_t i = 0; i < 4U; ++i) pod.cubeIds[i][sizeof(pod.cubeIds[i]) - 1U] = '\0';
    pod.igniteSeq = 1U;
    pod.requestSeq = 0U;

    const bool wantPinned = pod.pinned;
    pod.pinned = false;
    {
        std::lock_guard<std::mutex> lock(m_core0Mutex);
        writeStatePod(pod);
    }
    if (wantPinned) {
        (void)pinSign(pod.requestedId, &pod.physics, pod.cubeIds, static_cast<int>(pod.cubeCount));
    }
    return true;
#else
    return false;
#endif
}

void SignPreemptController::ensureCarouselWorkerRunning() {
#if defined(ESP32) && !defined(UNIT_TEST)
    bool expected = false;
    if (!m_carouselTaskRunning.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    // ESP32-S3 SD_MMC (VFS + FATFS LFN) requires deep stack (~5 KB); esp32dev SdFat stays at 4 KB.
#if USE_SD_MMC
    constexpr uint32_t kCarouselStackBytes = 10240U;
#else
    constexpr uint32_t kCarouselStackBytes = 4096U;
#endif
    BaseType_t ok = xTaskCreatePinnedToCore(
        &SignPreemptController::carouselWorkerTask,
        "sign_carousel",
        kCarouselStackBytes,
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
    while (self && self->m_carouselActive.load(std::memory_order_acquire)) {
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
    int carouselToggle,
    const char (*customCubeIds)[48],
    int customCubeCount
) {
    bool shouldRunCarousel = false;
    {
        std::lock_guard<std::mutex> lock(m_core0Mutex);
        SignLiveStatePod next = m_statePod;
        const bool modeSwitchedToCube =
            (next.physics.mode3d != engines::signs::SignMode3D::Cube4) &&
            (physics.mode3d == engines::signs::SignMode3D::Cube4);
        const bool cubeChanged = copyCubeIdsIfChanged(next.cubeIds, next.cubeCount, customCubeIds, customCubeCount);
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

        // Reload scene on Core 0 when entering Cube4 or updating custom cube faces live
        const uint8_t curSlot = m_activeSlot.load(std::memory_order_acquire) & 1U;
        const bool isCubeMode = (physics.mode3d == engines::signs::SignMode3D::Cube4);
        const bool needReloadCube = next.pinned && isCubeMode &&
            (cubeChanged || modeSwitchedToCube ||
             (m_scenes[curSlot].primary.valid && m_scenes[curSlot].neighborCount == 0U && next.cubeCount != 1U));
        if (needReloadCube) {
            char targetCopy[48];
            const char* src = (m_scenes[curSlot].resolvedId[0] != '\0')
                ? m_scenes[curSlot].resolvedId
                : next.requestedId;
            copyCstr(targetCopy, sizeof(targetCopy), src);
            (void)decodeIntoControllerSlotLocked(targetCopy, /*needCubeNeighbors=*/true, next.cubeIds, next.cubeCount);
        }

        shouldRunCarousel = next.pinned && next.carousel;
        writeStatePod(next);
    }
    if (shouldRunCarousel) {
        ensureCarouselWorkerRunning();
    }
}

static constexpr const char* kSignTagsPath = "/signs/_tags.tsv";
static constexpr const char* kSignTagsTmpPath = "/signs/_tags.tmp";
static constexpr size_t kSignTagsMaxBytes = 3072U;

static void readTagsTsvFromSd(std::string& out) {
    out.clear();
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!BoardProfile::current().isStorageAvailable()) return;
    SdLockGuard guard(pdMS_TO_TICKS(1000));
    if (!guard || !sd.exists(kSignTagsPath)) return;
    FsFile f = sd.open(kSignTagsPath, FILE_OPEN_READ);
    if (!f) return;
    const size_t sz = f.size();
    if (sz > 0U && sz <= kSignTagsMaxBytes) {
        out.resize(sz);
        const size_t rd = f.read(reinterpret_cast<uint8_t*>(&out[0]), sz);
        out.resize(rd);
    }
    f.close();
#endif
}

static void applySignMetaOverride(
    const char* tagsTsv,
    const char* slug,
    char* label,
    size_t labelCap,
    char* tags,
    size_t tagsCap,
    char* category,
    size_t catCap
) {
    char ovLabel[40] = "";
    char ovTags[48] = "";
    if (tagsTsv && tagsTsv[0] != '\0' &&
        SignEngine::lookupSignMetaInTsv(tagsTsv, slug, ovLabel, sizeof(ovLabel), ovTags, sizeof(ovTags))) {
        if (ovLabel[0] != '\0') copyCstr(label, labelCap, ovLabel);
        if (ovTags[0] != '\0') copyCstr(tags, tagsCap, ovTags);
    }
    if (tags[0] == '\0') copyCstr(tags, tagsCap, "custom");
    SignEngine::firstTag(tags, category, catCap);
}

#if defined(ESP32) && !defined(UNIT_TEST)
static bool readNextSdSignEntry(FsFile& dir, uint16_t& sdCount, uint64_t& romMask, const char* tagsTsv, SignCatalogItem& outItem);
#endif

static bool pickNextCarouselSlug(const char* currentResolved, const char* filterTag, char* outNextId, size_t outCap) {
    if (!outNextId || outCap == 0U) return false;
    outNextId[0] = '\0';
    const bool hasFilter = (filterTag && filterTag[0] != '\0');

#if defined(ESP32) && !defined(UNIT_TEST)
    // Zero-vector streaming scan of `/signs/` so esp32dev cycles through all SD signs
    // (honoring an optional tag filter) without allocating a `std::vector<SignCatalogItem>`.
    if (BoardProfile::current().isStorageAvailable()) {
        std::string tagsTsv;
        if (hasFilter) readTagsTsvFromSd(tagsTsv);
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (guard && sd.exists("/signs")) {
            FsFile dir = sd.open("/signs", FILE_OPEN_READ);
            if (dir && isDirectory(dir)) {
                uint16_t sdCount = 0;
                uint64_t dummyMask = 0ULL;
                SignCatalogItem item{};
                char firstId[48] = "";
                bool seenCurrent = false;
                while (readNextSdSignEntry(dir, sdCount, dummyMask, tagsTsv.c_str(), item)) {
                    if (hasFilter && !SignEngine::tagsContain(item.tags, filterTag)) continue;
                    if (firstId[0] == '\0') copyCstr(firstId, sizeof(firstId), item.id);
                    if (seenCurrent) {
                        copyCstr(outNextId, outCap, item.id);
                        break;
                    }
                    if (currentResolved && currentResolved[0] != '\0' &&
                        equalsIgnoreCase(item.id, currentResolved)) {
                        seenCurrent = true;
                    }
                }
                dir.close();
                if (outNextId[0] != '\0') return true;
                if (firstId[0] != '\0') {
                    copyCstr(outNextId, outCap, firstId);
                    return true;
                }
            }
        }
    }
#endif

    // Fallback to built-in ROM signs (unit tests or no matching `/signs/*.vsg` on SD)
    if (engines::signs::kBuiltinVsgSignCount == 0U) return false;
    const char* firstMatch = nullptr;
    bool seenCurrent = false;
    for (size_t i = 0; i < engines::signs::kBuiltinVsgSignCount; ++i) {
        const auto& b = engines::signs::kBuiltinVsgSigns[i];
        if (hasFilter && !SignEngine::tagsContain(b.category, filterTag)) continue;
        if (!firstMatch) firstMatch = b.id;
        if (seenCurrent) {
            copyCstr(outNextId, outCap, b.id);
            return true;
        }
        if (currentResolved && equalsIgnoreCase(b.id, currentResolved)) {
            seenCurrent = true;
        }
    }
    copyCstr(outNextId, outCap, firstMatch ? firstMatch : engines::signs::kBuiltinVsgSigns[0].id);
    return outNextId[0] != '\0';
}

void SignPreemptController::advanceCarouselIfDue(uint32_t nowMs) {
    if (!m_carouselActive.load(std::memory_order_acquire)) return;

    std::lock_guard<std::mutex> lock(m_core0Mutex);
    if (!m_statePod.pinned || !m_statePod.carousel) return;
    const uint32_t intervalMs = static_cast<uint32_t>(std::max<uint16_t>(3U, m_statePod.carouselIntervalSec)) * 1000U;
    if ((nowMs - m_lastCarouselStepMs) < intervalMs) return;
    m_lastCarouselStepMs = nowMs;

    const uint8_t curSlot = m_activeSlot.load(std::memory_order_relaxed) & 1U;
    if (m_carouselCursor[0] == '\0') {
        copyCstr(m_carouselCursor, sizeof(m_carouselCursor), m_scenes[curSlot].resolvedId);
    }

    const bool needCubeNeighbors = (m_statePod.physics.mode3d == engines::signs::SignMode3D::Cube4);
    for (uint8_t tries = 0U; tries < 6U; ++tries) {
        char nextId[48] = "";
        if (!pickNextCarouselSlug(m_carouselCursor, m_carouselFilter, nextId, sizeof(nextId))) return;
        copyCstr(m_carouselCursor, sizeof(m_carouselCursor), nextId);
        if (decodeIntoControllerSlotLocked(nextId, needCubeNeighbors, nullptr, 0U)) {
            SignLiveStatePod next = m_statePod;
            copyCstr(next.requestedId, sizeof(next.requestedId), nextId);
            next.igniteSeq += 1U;
            writeStatePod(next);
            return;
        }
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
    size_t rawLen = strlen(raw);
    if (rawLen > 4U && equalsIgnoreCase(raw + rawLen - 4U, ".vsg")) {
        rawLen -= 4U;
    }
    size_t j = 0;
    bool prevSep = true;
    for (size_t i = 0; i < rawLen && j + 1 < outCap; ++i) {
        char c = raw[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') {
            out[j++] = c;
            prevSep = false;
        } else if (c == '_' || c == ' ' || c == '.' || c == '\'' || c == '/' || c == '&') {
            if (!prevSep && j + 1 < outCap) {
                out[j++] = '_';
                prevSep = true;
            }
        }
    }
    while (j > 0U && (out[j - 1U] == '_' || out[j - 1U] == '-')) {
        --j;
    }
    out[j] = '\0';
}

void SignEngine::sanitizeLabel(const char* raw, char* out, size_t outCap) {
    if (!out || outCap == 0U) return;
    if (!raw) {
        out[0] = '\0';
        return;
    }
    size_t j = 0U;
    bool leading = true;
    for (size_t i = 0U; raw[i] != '\0' && j + 1U < outCap; ++i) {
        const unsigned char uc = static_cast<unsigned char>(raw[i]);
        if (uc < 0x20U || uc == '"' || uc == '\\') continue;
        if (leading && uc == ' ') continue;
        leading = false;
        out[j++] = static_cast<char>(uc);
    }
    while (j > 0U && out[j - 1U] == ' ') --j;
    out[j] = '\0';
}

void SignEngine::sanitizeTags(const char* raw, char* out, size_t outCap) {
    if (!out || outCap == 0U) return;
    out[0] = '\0';
    if (!raw) return;
    size_t outPos = 0U;
    const char* p = raw;
    while (*p != '\0') {
        while (*p == ',' || *p == ';' || *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
        if (*p == '\0') break;
        char tok[16];
        size_t tLen = 0U;
        while (*p != '\0' && *p != ',' && *p != ';' && *p != '\r' && *p != '\n') {
            char c = *p++;
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
                if (tLen + 1U < sizeof(tok)) tok[tLen++] = c;
            } else if (c == ' ' && tLen > 0U && tok[tLen - 1U] != '_' && tLen + 1U < sizeof(tok)) {
                tok[tLen++] = '_';
            }
        }
        while (tLen > 0U && (tok[tLen - 1U] == '_' || tok[tLen - 1U] == '-')) --tLen;
        tok[tLen] = '\0';
        if (tLen == 0U || tagsContain(out, tok)) continue;
        const size_t need = (outPos > 0U ? 1U : 0U) + tLen;
        if (outPos + need + 1U > outCap) break;
        if (outPos > 0U) out[outPos++] = ',';
        std::memcpy(out + outPos, tok, tLen);
        outPos += tLen;
        out[outPos] = '\0';
    }
}

bool SignEngine::tagsContain(const char* tagsCsv, const char* targetTag) {
    if (!tagsCsv || !targetTag || targetTag[0] == '\0') return false;
    const size_t tLen = strlen(targetTag);
    const char* p = tagsCsv;
    while (*p != '\0') {
        while (*p == ',' || *p == ' ') ++p;
        const char* start = p;
        while (*p != '\0' && *p != ',') ++p;
        const size_t len = static_cast<size_t>(p - start);
        if (len == tLen) {
            bool eq = true;
            for (size_t i = 0U; i < len; ++i) {
                char a = start[i], b = targetTag[i];
                if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + 32);
                if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + 32);
                if (a != b) { eq = false; break; }
            }
            if (eq) return true;
        }
    }
    return false;
}

void SignEngine::firstTag(const char* tagsCsv, char* out, size_t outCap) {
    if (!out || outCap == 0U) return;
    out[0] = '\0';
    if (tagsCsv) {
        size_t j = 0U;
        for (size_t i = 0U; tagsCsv[i] != '\0' && tagsCsv[i] != ',' && j + 1U < outCap; ++i) {
            out[j++] = tagsCsv[i];
        }
        out[j] = '\0';
    }
    if (out[0] == '\0') copyCstr(out, outCap, "custom");
}

bool SignEngine::lookupSignMetaInTsv(
    const char* tsv,
    const char* slug,
    char* outLabel,
    size_t labelCap,
    char* outTags,
    size_t tagsCap
) {
    if (outLabel && labelCap > 0U) outLabel[0] = '\0';
    if (outTags && tagsCap > 0U) outTags[0] = '\0';
    if (!tsv || !slug || slug[0] == '\0') return false;
    const size_t sLen = strlen(slug);
    const char* p = tsv;
    while (*p != '\0') {
        const char* lineEnd = p;
        while (*lineEnd != '\0' && *lineEnd != '\n') ++lineEnd;
        const char* trimEnd = lineEnd;
        while (trimEnd > p && (trimEnd[-1] == '\r' || trimEnd[-1] == '\n')) --trimEnd;
        const char* tab1 = p;
        while (tab1 < trimEnd && *tab1 != '\t') ++tab1;
        if (static_cast<size_t>(tab1 - p) == sLen && tab1 < trimEnd) {
            bool eq = true;
            for (size_t i = 0U; i < sLen; ++i) {
                char a = p[i], b = slug[i];
                if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + 32);
                if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + 32);
                if (a != b) { eq = false; break; }
            }
            if (eq) {
                const char* col2 = tab1 + 1;
                const char* tab2 = col2;
                while (tab2 < trimEnd && *tab2 != '\t') ++tab2;
                if (tab2 < trimEnd) {
                    // 3-column format: slug \t label \t tags
                    if (outLabel && labelCap > 0U) {
                        const size_t n = std::min<size_t>(static_cast<size_t>(tab2 - col2), labelCap - 1U);
                        std::memcpy(outLabel, col2, n);
                        outLabel[n] = '\0';
                        sanitizeLabel(outLabel, outLabel, labelCap);
                    }
                    if (outTags && tagsCap > 0U) {
                        const char* col3 = tab2 + 1;
                        const size_t n = std::min<size_t>(static_cast<size_t>(trimEnd - col3), tagsCap - 1U);
                        char rawT[64];
                        const size_t cn = std::min<size_t>(n, sizeof(rawT) - 1U);
                        std::memcpy(rawT, col3, cn);
                        rawT[cn] = '\0';
                        sanitizeTags(rawT, outTags, tagsCap);
                    }
                } else if (outTags && tagsCap > 0U) {
                    // 2-column fallback: slug \t tags
                    char rawT[64];
                    const size_t cn = std::min<size_t>(static_cast<size_t>(trimEnd - col2), sizeof(rawT) - 1U);
                    std::memcpy(rawT, col2, cn);
                    rawT[cn] = '\0';
                    sanitizeTags(rawT, outTags, tagsCap);
                }
                return true;
            }
        }
        p = (*lineEnd == '\n') ? (lineEnd + 1) : lineEnd;
    }
    return false;
}

std::string SignEngine::upsertSignMetaInTsv(
    const char* tsv,
    const char* slug,
    const char* label,
    const char* tags
) {
    char cleanSlug[48];
    char cleanLbl[40];
    char cleanTgs[48];
    sanitizeSlug(slug, cleanSlug, sizeof(cleanSlug));
    sanitizeLabel(label, cleanLbl, sizeof(cleanLbl));
    sanitizeTags(tags, cleanTgs, sizeof(cleanTgs));
    std::string out;
    if (tsv && tsv[0] != '\0') {
        out.reserve(strlen(tsv) + 96U);
        const size_t sLen = strlen(cleanSlug);
        const char* p = tsv;
        while (*p != '\0') {
            const char* lineEnd = p;
            while (*lineEnd != '\0' && *lineEnd != '\n') ++lineEnd;
            const char* trimEnd = lineEnd;
            while (trimEnd > p && (trimEnd[-1] == '\r' || trimEnd[-1] == '\n')) --trimEnd;
            if (trimEnd > p) {
                const char* tab1 = p;
                while (tab1 < trimEnd && *tab1 != '\t') ++tab1;
                bool match = (sLen > 0U && static_cast<size_t>(tab1 - p) == sLen);
                if (match) {
                    for (size_t i = 0U; i < sLen; ++i) {
                        char a = p[i], b = cleanSlug[i];
                        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + 32);
                        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + 32);
                        if (a != b) { match = false; break; }
                    }
                }
                if (!match) {
                    out.append(p, static_cast<size_t>(trimEnd - p));
                    out.push_back('\n');
                }
            }
            p = (*lineEnd == '\n') ? (lineEnd + 1) : lineEnd;
        }
    }
    if (cleanSlug[0] != '\0' && (cleanLbl[0] != '\0' || cleanTgs[0] != '\0')) {
        const size_t addLen = strlen(cleanSlug) + strlen(cleanLbl) + strlen(cleanTgs) + 4U;
        if (out.size() + addLen <= kSignTagsMaxBytes) {
            out.append(cleanSlug);
            out.push_back('\t');
            out.append(cleanLbl);
            out.push_back('\t');
            out.append(cleanTgs);
            out.push_back('\n');
        }
    }
    return out;
}

bool SignEngine::saveSignMetaToSd(const char* rawSlug, const char* rawLabel, const char* rawTags) {
    char cleanSlug[48];
    sanitizeSlug(rawSlug, cleanSlug, sizeof(cleanSlug));
    if (cleanSlug[0] == '\0') return false;
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!BoardProfile::current().isStorageAvailable()) return false;
    std::string cur;
    readTagsTsvFromSd(cur);
    std::string next = upsertSignMetaInTsv(cur.c_str(), cleanSlug, rawLabel, rawTags);
    SdLockGuard guard(pdMS_TO_TICKS(1500));
    if (!guard) return false;
    if (!sd.exists("/signs")) (void)sd.mkdir("/signs");
    if (sd.exists(kSignTagsTmpPath)) (void)sd.remove(kSignTagsTmpPath);
    if (next.empty()) {
        if (sd.exists(kSignTagsPath)) (void)sd.remove(kSignTagsPath);
        return true;
    }
    FsFile f = sd.open(kSignTagsTmpPath, FILE_OPEN_WRITE);
    if (!f) return false;
    const size_t wr = f.write(reinterpret_cast<const uint8_t*>(next.data()), next.size());
    f.close();
    if (wr != next.size()) {
        (void)sd.remove(kSignTagsTmpPath);
        return false;
    }
    if (sd.exists(kSignTagsPath)) (void)sd.remove(kSignTagsPath);
    return sd.rename(kSignTagsTmpPath, kSignTagsPath);
#else
    (void)rawLabel;
    (void)rawTags;
    return true;
#endif
}

#if defined(ESP32) && !defined(UNIT_TEST)
// Shared single-entry reader for `/signs/` — eliminates Flash duplication between `listCatalog` and chunked `/api/signs`
static bool readNextSdSignEntry(FsFile& dir, uint16_t& sdCount, uint64_t& romMask, const char* tagsTsv, SignCatalogItem& outItem) {
    FsFile entry;
    while (sdCount < 160U && getNextFile(dir, entry)) {
        ++sdCount;
        bool valid = false;
        if (!isDirectory(entry)) {
            char nameBuf[128];
            if (getFileNameBuffer(entry, nameBuf, sizeof(nameBuf)) && !isMacJunk(nameBuf)) {
                const char* base = strrchr(nameBuf, '/');
                base = base ? (base + 1) : nameBuf;
                const size_t nLen = strlen(base);
                const size_t fSize = entry.size();
                if (nLen > 4U && equalsIgnoreCase(base + nLen - 4U, ".vsg") &&
                    fSize >= 28U && fSize <= engines::signs::kVsgMaxFileBytes) {
                    SignEngine::sanitizeSlug(base, outItem.id, sizeof(outItem.id));
                    if (outItem.id[0] != '\0') {
                        const char* cat = "custom";
                        const char* lbl = nullptr;
                        for (size_t i = 0; i < engines::signs::kBuiltinVsgSignCount; ++i) {
                            if (equalsIgnoreCase(engines::signs::kBuiltinVsgSigns[i].id, outItem.id)) {
                                if (i < 64U) romMask |= (1ULL << i);
                                cat = engines::signs::kBuiltinVsgSigns[i].category;
                                lbl = engines::signs::kBuiltinVsgSigns[i].label;
                                break;
                            }
                        }
                        copyCstr(outItem.tags, sizeof(outItem.tags), cat);
                        if (lbl) {
                            copyCstr(outItem.label, sizeof(outItem.label), lbl);
                        } else {
                            formatHumanLabelFromSlug(outItem.id, outItem.label, sizeof(outItem.label));
                        }
                        applySignMetaOverride(
                            tagsTsv, outItem.id,
                            outItem.label, sizeof(outItem.label),
                            outItem.tags, sizeof(outItem.tags),
                            outItem.category, sizeof(outItem.category)
                        );
                        outItem.bytes = static_cast<uint16_t>(fSize);
                        outItem.fromSd = true;
                        valid = true;
                    }
                }
            }
        }
        entry.close();
        if (valid) return true;
    }
    return false;
}
#endif

void SignEngine::listCatalog(std::vector<SignCatalogItem>& outItems) {
    outItems.clear();
    std::string tagsTsv;
    readTagsTsvFromSd(tagsTsv);
#if defined(ESP32) && !defined(UNIT_TEST)
    if (engines::signs::kBuiltinVsgSignCount > 0U &&
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >=
            engines::signs::kBuiltinVsgSignCount * sizeof(SignCatalogItem) + 2048U) {
        outItems.reserve(engines::signs::kBuiltinVsgSignCount);
    }
#else
    outItems.reserve(48);
#endif

    // 1. Seed with built-in `.rodata` catalog (applying any user `_tags.tsv` overrides)
    for (size_t i = 0; i < engines::signs::kBuiltinVsgSignCount; ++i) {
        const auto& b = engines::signs::kBuiltinVsgSigns[i];
        SignCatalogItem item{};
        copyCstr(item.id, sizeof(item.id), b.id);
        copyCstr(item.tags, sizeof(item.tags), b.category);
        copyCstr(item.label, sizeof(item.label), b.label);
        applySignMetaOverride(
            tagsTsv.c_str(), item.id,
            item.label, sizeof(item.label),
            item.tags, sizeof(item.tags),
            item.category, sizeof(item.category)
        );
        item.bytes = b.size;
        item.fromSd = false;
        outItems.push_back(item);
    }

#if defined(ESP32) && !defined(UNIT_TEST)
    // 2. Overlay / append `.vsg` files stored on microSD `/signs/` via shared reader
    if (BoardProfile::current().isStorageAvailable()) {
        SdLockGuard guard(pdMS_TO_TICKS(1500));
        if (guard && sd.exists("/signs")) {
            FsFile dir = sd.open("/signs", FILE_OPEN_READ);
            if (dir && isDirectory(dir)) {
                uint16_t sdCount = 0;
                uint64_t dummyMask = 0ULL;
                SignCatalogItem item{};
                while (readNextSdSignEntry(dir, sdCount, dummyMask, tagsTsv.c_str(), item)) {
                    bool updated = false;
                    for (auto& existing : outItems) {
                        if (equalsIgnoreCase(existing.id, item.id)) {
                            existing.bytes = item.bytes;
                            existing.fromSd = true;
                            updated = true;
                            break;
                        }
                    }
                    if (!updated) {
                        if (outItems.size() >= outItems.capacity()) {
                            const size_t nextCap = outItems.capacity() + 4U;
                            if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) <
                                nextCap * sizeof(SignCatalogItem) + 1024U) {
                                break;
                            }
                            outItems.reserve(nextCap);
                        }
                        outItems.push_back(item);
                    }
                }
                dir.close();
            }
        }
    }
#endif
}

struct SignCatalogJsonStreamer {
    char carry[384] = "";
    uint16_t carryLen = 0;
    uint16_t carryOff = 0;
    uint8_t phase = 0;
    uint16_t sdCount = 0;
    uint16_t romIdx = 0;
    uint8_t presetTagIdx = 0;
    uint8_t uniqueTagCount = 0;
    char uniqueTags[24][16] = {};
    uint64_t sdOverrideMask = 0ULL;
    bool dirOpen = false;
    std::string tagsTsv;
#if defined(ESP32) && !defined(UNIT_TEST)
    FsFile dir;
#endif

    ~SignCatalogJsonStreamer() {
#if defined(ESP32) && !defined(UNIT_TEST)
        if (dirOpen) {
            SdLockGuard guard(pdMS_TO_TICKS(500));
            if (guard) dir.close();
            dirOpen = false;
        }
#endif
    }

    void recordTags(const char* tagsCsv) {
        if (!tagsCsv) return;
        const char* p = tagsCsv;
        while (*p != '\0' && uniqueTagCount < 24U) {
            while (*p == ',' || *p == ' ') ++p;
            const char* start = p;
            while (*p != '\0' && *p != ',') ++p;
            const size_t len = static_cast<size_t>(p - start);
            if (len == 0U || len >= 16U) continue;
            char tok[16];
            std::memcpy(tok, start, len);
            tok[len] = '\0';
            bool seen = false;
            for (uint8_t i = 0U; i < uniqueTagCount; ++i) {
                if (equalsIgnoreCase(uniqueTags[i], tok)) { seen = true; break; }
            }
            if (!seen) {
                copyCstr(uniqueTags[uniqueTagCount++], 16U, tok);
            }
        }
    }

    size_t flushCarry(uint8_t* buf, size_t maxLen, size_t out) {
        if (carryOff >= carryLen || out >= maxLen) return out;
        const size_t rem = carryLen - carryOff;
        const size_t space = maxLen - out;
        const size_t n = (rem < space) ? rem : space;
        std::memcpy(buf + out, carry + carryOff, n);
        carryOff = static_cast<uint16_t>(carryOff + n);
        if (carryOff >= carryLen) {
            carryOff = 0;
            carryLen = 0;
        }
        return out + n;
    }

    void formatEntry(const char* id, const char* label, const char* category, const char* tags, size_t bytes, bool fromSd) {
        recordTags(tags);
        const int n = snprintf(
            carry, sizeof(carry),
            ",{\"value\":\"%s\",\"label\":\"%s\",\"category\":\"%s\",\"tags\":\"%s\",\"bytes\":%u,\"fromSd\":%s}",
            id, label, category, tags, static_cast<unsigned>(bytes), fromSd ? "true" : "false"
        );
        carryOff = 0;
        carryLen = (n > 0) ? static_cast<uint16_t>(std::min<size_t>(static_cast<size_t>(n), sizeof(carry) - 1U)) : 0U;
    }
};

SignCatalogJsonStreamer* createSignCatalogStream() {
    return new (std::nothrow) SignCatalogJsonStreamer();
}

void destroySignCatalogStream(SignCatalogJsonStreamer* s) {
    delete s;
}

size_t fillSignCatalogChunk(SignCatalogJsonStreamer* s, uint8_t* buf, size_t maxLen) {
    if (!s || !buf || maxLen == 0U) return 0U;
    size_t out = s->flushCarry(buf, maxLen, 0U);

    while (out < maxLen && s->phase < 5U) {
        if (s->phase == 0U) {
            readTagsTsvFromSd(s->tagsTsv);
            static constexpr const char kPresetRandom[] =
                "[{\"value\":\"random\",\"label\":\"Random (All Signs)\",\"preset\":true}";
            const size_t n = sizeof(kPresetRandom) - 1U;
            std::memcpy(s->carry, kPresetRandom, n);
            s->carryOff = 0;
            s->carryLen = static_cast<uint16_t>(n);
            s->phase = 1U;
            out = s->flushCarry(buf, maxLen, out);
        } else if (s->phase == 1U) {
#if defined(ESP32) && !defined(UNIT_TEST)
            if (!BoardProfile::current().isStorageAvailable()) {
                s->phase = 2U;
                continue;
            }
            SdLockGuard guard(pdMS_TO_TICKS(1500));
            if (!guard) {
                if (out > 0U) return out;
                s->phase = 2U;
                continue;
            }
            if (!s->dirOpen) {
                if (!sd.exists("/signs")) {
                    s->phase = 2U;
                    continue;
                }
                s->dir = sd.open("/signs", FILE_OPEN_READ);
                if (!s->dir || !isDirectory(s->dir)) {
                    if (s->dir) s->dir.close();
                    s->phase = 2U;
                    continue;
                }
                s->dirOpen = true;
            }
            SignCatalogItem item{};
            bool eof = false;
            while (out < maxLen) {
                if (!readNextSdSignEntry(s->dir, s->sdCount, s->sdOverrideMask, s->tagsTsv.c_str(), item)) {
                    eof = true;
                    break;
                }
                s->formatEntry(item.id, item.label, item.category, item.tags, item.bytes, true);
                out = s->flushCarry(buf, maxLen, out);
                if (s->carryOff < s->carryLen) break;
            }
            if (eof) {
                s->dir.close();
                s->dirOpen = false;
                s->phase = 2U;
            }
#else
            s->phase = 2U;
#endif
        } else if (s->phase == 2U) {
            if (s->romIdx >= engines::signs::kBuiltinVsgSignCount) {
                s->phase = 3U;
                continue;
            }
            const size_t idx = s->romIdx++;
            if (idx < 64U && (s->sdOverrideMask & (1ULL << idx)) != 0ULL) {
                continue;
            }
            const auto& b = engines::signs::kBuiltinVsgSigns[idx];
            char lbl[40];
            char tgs[48];
            char cat[16];
            copyCstr(lbl, sizeof(lbl), b.label);
            copyCstr(tgs, sizeof(tgs), b.category);
            applySignMetaOverride(s->tagsTsv.c_str(), b.id, lbl, sizeof(lbl), tgs, sizeof(tgs), cat, sizeof(cat));
            s->formatEntry(b.id, lbl, cat, tgs, b.size, false);
            out = s->flushCarry(buf, maxLen, out);
        } else if (s->phase == 3U) {
            if (s->presetTagIdx >= s->uniqueTagCount) {
                s->phase = 4U;
                continue;
            }
            const char* tg = s->uniqueTags[s->presetTagIdx++];
            char tgLbl[24];
            formatHumanLabelFromSlug(tg, tgLbl, sizeof(tgLbl));
            const int n = snprintf(
                s->carry, sizeof(s->carry),
                ",{\"value\":\"cat_%s\",\"label\":\"%s\",\"preset\":true}",
                tg, tgLbl
            );
            s->carryOff = 0;
            s->carryLen = (n > 0) ? static_cast<uint16_t>(std::min<size_t>(static_cast<size_t>(n), sizeof(s->carry) - 1U)) : 0U;
            out = s->flushCarry(buf, maxLen, out);
        } else if (s->phase == 4U) {
            buf[out++] = static_cast<uint8_t>(']');
            s->phase = 5U;
        }
    }
    return out;
}

void formatSignStateJson(bool sdAvailable, bool hasPsram, char* buf, size_t cap) {
    if (!buf || cap == 0U) return;
    static constexpr const char* kBool[2] = {"false", "true"};
    const SignLiveStatePod st = SignPreemptController::instance().readState();
    const DecodedSignScene& sc = SignPreemptController::instance().activeScene();
    const auto& p = st.physics;
    const uint8_t m = p.layerMask;
    int pos = snprintf(
        buf, cap,
        "{\"pinned\":%s,\"carousel\":%s,\"carouselIntervalSec\":%u,\"id\":\"%s\",\"resolvedId\":\"%s\","
        "\"sdAvailable\":%s,\"hasPsram\":%s,\"mode3d\":\"%s\",\"wheelPalette\":\"%s\",\"doubleSided\":%s,"
        "\"fiberSpeed\":%.2f,\"neonGlow\":%.2f,\"speed3d\":%.2f,\"depth3d\":%.2f,"
        "\"gasFlicker\":%.2f,\"ledBloom\":%.2f,\"coreIntensity\":%.2f,\"yawOffset\":%.3f,\"pitchOffset\":%.3f,"
        "\"layers\":{\"body\":%s,\"box\":%s,\"neon\":%s,\"fiber\":%s,\"sweep\":%s},\"cubeFaces\":[",
        kBool[st.pinned ? 1 : 0],
        kBool[st.carousel ? 1 : 0],
        static_cast<unsigned>(st.carouselIntervalSec),
        st.requestedId,
        sc.resolvedId,
        kBool[sdAvailable ? 1 : 0],
        kBool[hasPsram ? 1 : 0],
        engines::signs::signMode3DToStr(p.mode3d),
        engines::signs::signWheelModeToStr(p.wheelOverride),
        kBool[p.doubleSided ? 1 : 0],
        static_cast<double>(p.fiberSpeed),
        static_cast<double>(p.neonGlow),
        static_cast<double>(p.speed3d),
        static_cast<double>(p.depth3d),
        static_cast<double>(p.gasFlicker),
        static_cast<double>(p.ledBloom),
        static_cast<double>(p.coreIntensity),
        static_cast<double>(p.yawOffset),
        static_cast<double>(p.pitchOffset),
        kBool[(m >> 0) & 1U],
        kBool[(m >> 1) & 1U],
        kBool[(m >> 2) & 1U],
        kBool[(m >> 3) & 1U],
        kBool[(m >> 4) & 1U]
    );
    if (pos > 0 && static_cast<size_t>(pos) < cap) {
        const uint8_t cn = st.cubeCount > 4U ? 4U : st.cubeCount;
        for (uint8_t i = 0; i < cn && static_cast<size_t>(pos) < cap - 4U; ++i) {
            pos += snprintf(buf + pos, cap - static_cast<size_t>(pos), "%s\"%s\"", i ? "," : "", st.cubeIds[i]);
        }
        snprintf(buf + pos, cap - static_cast<size_t>(pos), "]}");
    }
}

bool SignEngine::loadDecodedScene(
    const char* slugOrFilter,
    uint32_t salt,
    DecodedSignScene& outScene,
    bool needCubeNeighbors,
    const char (*customCubeIds)[48],
    uint8_t customCubeCount
) {
    outScene.clearRelease();

    auto decodeExactSlug = [](const char* rawSlug, engines::signs::DecodedVsgSign& dst, char* outSlug, size_t outSlugCap, char* outCat, size_t outCatCap) -> bool {
        char cleanReq[48];
        sanitizeSlug(rawSlug, cleanReq, sizeof(cleanReq));
        if (cleanReq[0] == '\0') return false;
        RawVsgBuf sdBuf;
        const engines::signs::BuiltinVsgEntry* builtin = nullptr;
        if (!loadRawVsgByExactId(cleanReq, sdBuf, &builtin)) return false;
        const bool decoded = (sdBuf.ptr != nullptr)
            ? engines::signs::decodeVsgBinary(sdBuf.ptr, sdBuf.len, dst)
            : (builtin != nullptr && engines::signs::decodeVsgBinary(builtin->data, builtin->size, dst));
        sdBuf.release();
        if (!decoded) return false;
        copyCstr(outSlug, outSlugCap, cleanReq);
        copyCstr(outCat, outCatCap, builtin ? builtin->category : "custom");
        return true;
    };

    // Custom 4-face Cube4 fast path: decode only the 1..4 unique selected slugs directly
    // (zero listCatalog allocation, zero RAM duplication for repeated faces via faceMap[4]).
    if (needCubeNeighbors && customCubeIds && customCubeCount > 0U) {
        const uint8_t lim = customCubeCount > 4U ? 4U : customCubeCount;
        uint8_t uniqueCount = 0U;
        for (uint8_t i = 0; i < lim; ++i) {
            if (uniqueCount == 0U) {
                if (decodeExactSlug(customCubeIds[i], outScene.primary, outScene.resolvedId, sizeof(outScene.resolvedId), outScene.category, sizeof(outScene.category))) {
                    uniqueCount = 1U;
                }
            } else if (outScene.neighborCount < 3U) {
                if (decodeExactSlug(customCubeIds[i], outScene.neighbors[outScene.neighborCount], nullptr, 0U, nullptr, 0U)) {
                    ++outScene.neighborCount;
                    ++uniqueCount;
                }
            }
        }
        if (uniqueCount > 0U) {
            uint32_t seed = salt ^ 0x9E3779B9U;
            for (uint8_t f = 0; f < 4U; ++f) {
                if (f < uniqueCount) {
                    outScene.faceMap[f] = f;
                } else {
                    seed = seed * 1664525U + 1013904223U;
                    outScene.faceMap[f] = static_cast<uint8_t>((seed >> 16) % uniqueCount);
                }
            }
            return true;
        }
        outScene.clearRelease();
    }

    const char* req = (slugOrFilter && slugOrFilter[0] != '\0') ? slugOrFilter : "random";
    const bool isFilter = equalsIgnoreCase(req, "random") ||
                          equalsIgnoreCase(req, "all") ||
                          startsWithIgnoreCase(req, "cat_");

    // Fast path for exact sign selection (e.g. pinning a specific sign or carousel step):
    // decode directly without allocating a `std::vector<SignCatalogItem>` or silently falling back to ROM[0].
    if (!isFilter) {
        if (!decodeExactSlug(req, outScene.primary, outScene.resolvedId, sizeof(outScene.resolvedId), outScene.category, sizeof(outScene.category))) {
            return false;
        }
        outScene.neighborCount = 0;
        outScene.faceMap[0] = outScene.faceMap[1] = outScene.faceMap[2] = outScene.faceMap[3] = 0;
        const bool wantCube = needCubeNeighbors || (outScene.primary.default3d == engines::signs::SignMode3D::Cube4);
        if (!wantCube) {
            return true;
        }
        // Optional Cube4 neighbors: best-effort from catalog, never discarding `outScene.primary` on low DRAM!
        std::vector<SignCatalogItem> catalog;
        listCatalog(catalog);
        uint16_t pool[64];
        size_t poolCount = 0;
        for (size_t i = 0; i < catalog.size() && poolCount < 64U; ++i) {
            if (!equalsIgnoreCase(catalog[i].id, outScene.resolvedId) && tagsContain(catalog[i].tags, outScene.category)) {
                pool[poolCount++] = static_cast<uint16_t>(i);
            }
        }
        for (size_t i = 0; i < catalog.size() && poolCount < 3U; ++i) {
            if (!equalsIgnoreCase(catalog[i].id, outScene.resolvedId)) {
                pool[poolCount++] = static_cast<uint16_t>(i);
            }
        }
        for (size_t k = 0; k < 3U && k < poolCount; ++k) {
            const size_t pIdx = pool[(salt + k * 7U) % poolCount];
            if (decodeExactSlug(catalog[pIdx].id, outScene.neighbors[outScene.neighborCount], nullptr, 0U, nullptr, 0U)) {
                ++outScene.neighborCount;
            }
        }
        for (uint8_t f = 0; f < 4U; ++f) {
            outScene.faceMap[f] = (f == 0U || f <= outScene.neighborCount) ? f : 0U;
        }
        return true;
    }

    std::vector<SignCatalogItem> catalog;
    listCatalog(catalog);
    if (catalog.empty()) return false;

    int chosenIdx = -1;

    if (equalsIgnoreCase(req, "random") || equalsIgnoreCase(req, "all")) {
        chosenIdx = static_cast<int>(salt % catalog.size());
    } else if (startsWithIgnoreCase(req, "cat_")) {
        const char* catName = req + 4;
        uint16_t matches[64];
        size_t matchCount = 0;
        for (size_t i = 0; i < catalog.size() && matchCount < 64U; ++i) {
            if (tagsContain(catalog[i].tags, catName)) {
                matches[matchCount++] = static_cast<uint16_t>(i);
            }
        }
        chosenIdx = (matchCount > 0U)
            ? static_cast<int>(matches[salt % matchCount])
            : static_cast<int>(salt % catalog.size());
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
        return decodeExactSlug(catalog[idx].id, dst, nullptr, 0U, nullptr, 0U);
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
        copyCstr(outScene.resolvedId, sizeof(outScene.resolvedId), engines::signs::kBuiltinVsgSigns[0].id);
        copyCstr(outScene.category, sizeof(outScene.category), engines::signs::kBuiltinVsgSigns[0].category);
    } else {
        copyCstr(outScene.resolvedId, sizeof(outScene.resolvedId), catalog[chosenIdx].id);
        copyCstr(outScene.category, sizeof(outScene.category), catalog[chosenIdx].category);
    }

    // Only decode 3 category neighbors when 4-face Akihabara Rooftop Cube (`cube4`) is active or default,
    // saving ~3x vector DRAM on non-PSRAM esp32dev for 2D / Spin360 / Gimbal modes.
    outScene.neighborCount = 0;
    if (needCubeNeighbors || outScene.primary.default3d == engines::signs::SignMode3D::Cube4) {
        uint16_t pool[64];
        size_t poolCount = 0;
        for (size_t i = 0; i < catalog.size() && poolCount < 64U; ++i) {
            if (static_cast<int>(i) != chosenIdx && tagsContain(catalog[i].tags, outScene.category)) {
                pool[poolCount++] = static_cast<uint16_t>(i);
            }
        }
        for (size_t i = 0; i < catalog.size() && poolCount < 3U; ++i) {
            if (static_cast<int>(i) != chosenIdx) {
                pool[poolCount++] = static_cast<uint16_t>(i);
            }
        }

        const size_t startOff = (poolCount > 0U) ? (salt % poolCount) : 0U;
        for (size_t f = 0; f < poolCount && outScene.neighborCount < 3U; ++f) {
            if (decodeCatalogIdx(pool[(startOff + f) % poolCount], outScene.neighbors[outScene.neighborCount])) {
                ++outScene.neighborCount;
            }
        }
        for (uint8_t f = 1U; f < 4U; ++f) {
            outScene.faceMap[f] = (f <= outScene.neighborCount)
                ? f
                : (outScene.neighborCount > 0U ? static_cast<uint8_t>(1U + ((f - 1U) % outScene.neighborCount)) : 0U);
        }
    }

    return true;
}

static bool failUploadStream(VsgSdUploadStream& s, VsgUploadErr e) {
    s.error = e;
    s.abort();
    return false;
}

bool VsgSdUploadStream::begin(
    const char* rawSlug,
    size_t totalBytes,
    const char* rawLabel,
    const char* rawTags
) {
    SignEngine::sanitizeLabel(rawLabel, cleanLabel, sizeof(cleanLabel));
    SignEngine::sanitizeTags(rawTags, cleanTags, sizeof(cleanTags));
    SignEngine::sanitizeSlug((rawSlug && rawSlug[0] != '\0') ? rawSlug : cleanLabel, cleanSlug, sizeof(cleanSlug));
    if (cleanSlug[0] == '\0') {
        copyCstr(cleanSlug, sizeof(cleanSlug), "custom_sign");
    }
    crcState = 0xFFFFFFFFU;
    expectedTotal = totalBytes;
    received = 0;
    tmpCreated = false;
    finalized = false;
    error = VsgUploadErr::Ok;

    if (totalBytes < 28U || totalBytes > engines::signs::kVsgMaxFileBytes) {
        error = VsgUploadErr::BadSize;
        return false;
    }
    snprintf(tmpPath, sizeof(tmpPath), "/signs/%s.tmp", cleanSlug);
    snprintf(finalPath, sizeof(finalPath), "/signs/%s.vsg", cleanSlug);

#if defined(ESP32) && !defined(UNIT_TEST)
    if (!BoardProfile::current().isStorageAvailable()) {
        error = VsgUploadErr::SdUnavailable;
        return false;
    }
    SdLockGuard guard(pdMS_TO_TICKS(3000));
    if (!guard) {
        error = VsgUploadErr::SdBusy;
        return false;
    }
    if (!sd.exists("/signs")) {
        sd.mkdir("/signs");
    }
    if (sd.exists(tmpPath)) {
        sd.remove(tmpPath);
    }
#endif
    return true;
}

bool VsgSdUploadStream::writeChunk(const uint8_t* data, size_t len, size_t offset) {
    if (error != VsgUploadErr::Ok) return false;
    if (len == 0U) return true;
    if (!data || offset != received || len > (expectedTotal - received)) {
        return failUploadStream(*this, VsgUploadErr::Incomplete);
    }

    if (offset < 24U) {
        const size_t n = std::min(len, 24U - offset);
        std::memcpy(hdr + offset, data, n);
        if (offset + len >= 24U && !engines::signs::validateVsgHeader24(hdr)) {
            return failUploadStream(*this, VsgUploadErr::BadHeader);
        }
    }

    const size_t payloadLen = expectedTotal - 4U;
    if (offset < payloadLen) {
        const size_t n = std::min(len, payloadLen - offset);
        crcState = engines::signs::updateVsgCrc32(crcState, data, n);
    }
    if (offset + len > payloadLen) {
        const size_t tStart = (offset > payloadLen) ? (offset - payloadLen) : 0U;
        const size_t dOff = (offset > payloadLen) ? 0U : (payloadLen - offset);
        const size_t n = std::min(4U - tStart, len - dOff);
        std::memcpy(tail + tStart, data + dOff, n);
    }

#if defined(ESP32) && !defined(UNIT_TEST)
    VsgUploadErr ioErr = VsgUploadErr::Ok;
    {
        SdLockGuard guard(pdMS_TO_TICKS(3000));
        if (!guard) {
            ioErr = VsgUploadErr::SdBusy;
        } else {
            FsFile f = sd.open(tmpPath, (offset == 0U) ? FILE_OPEN_WRITE : FILE_OPEN_APPEND);
            if (!f) {
                ioErr = VsgUploadErr::SdIoError;
            } else {
                tmpCreated = true;
                const size_t written = f.write(data, len);
                f.close();
                if (written != len) ioErr = VsgUploadErr::SdIoError;
            }
        }
    }
    if (ioErr != VsgUploadErr::Ok) return failUploadStream(*this, ioErr);
#else
    tmpCreated = true;
#endif
    received += len;
    return true;
}

bool VsgSdUploadStream::finish(uint32_t* outExpectedCrc, uint32_t* outActualCrc) {
    if (finalized) return error == VsgUploadErr::Ok;
    finalized = true;
    if (error != VsgUploadErr::Ok) {
        abort();
        return false;
    }
    if (received != expectedTotal || expectedTotal < 28U) {
        return failUploadStream(*this, VsgUploadErr::Incomplete);
    }
    if (!engines::signs::validateVsgHeader24(hdr)) {
        return failUploadStream(*this, VsgUploadErr::BadHeader);
    }

    const uint32_t expectedCrc =
        static_cast<uint32_t>(tail[0]) |
        (static_cast<uint32_t>(tail[1]) << 8) |
        (static_cast<uint32_t>(tail[2]) << 16) |
        (static_cast<uint32_t>(tail[3]) << 24);
    const uint32_t actualCrc = ~crcState;
    if (outExpectedCrc) *outExpectedCrc = expectedCrc;
    if (outActualCrc) *outActualCrc = actualCrc;
    if (expectedCrc != actualCrc) {
        return failUploadStream(*this, VsgUploadErr::CrcMismatch);
    }

#if defined(ESP32) && !defined(UNIT_TEST)
    VsgUploadErr ioErr = VsgUploadErr::Ok;
    {
        SdLockGuard guard(pdMS_TO_TICKS(3000));
        if (!guard) {
            ioErr = VsgUploadErr::SdBusy;
        } else {
            if (sd.exists(finalPath)) {
                sd.remove(finalPath);
            }
            if (!sd.rename(tmpPath, finalPath)) {
                ioErr = VsgUploadErr::SdIoError;
            } else {
                tmpCreated = false;
            }
        }
    }
    if (ioErr != VsgUploadErr::Ok) return failUploadStream(*this, ioErr);
#endif
    return true;
}

int VsgSdUploadStream::finishAndFormatJson(char* out, size_t cap) {
    uint32_t expCrc = 0U, actCrc = 0U;
    if (finish(&expCrc, &actCrc)) {
        if (cleanLabel[0] != '\0' || cleanTags[0] != '\0') {
            (void)SignEngine::saveSignMetaToSd(cleanSlug, cleanLabel, cleanTags);
        }
        char cat[16];
        SignEngine::firstTag(cleanTags, cat, sizeof(cat));
        SignPreemptController::instance().reloadActiveIfMatching(cleanSlug);
        snprintf(
            out, cap,
            "{\"status\":\"ok\",\"id\":\"%s\",\"label\":\"%s\",\"category\":\"%s\",\"tags\":\"%s\",\"bytes\":%u}",
            cleanSlug, cleanLabel, cat, cleanTags, static_cast<unsigned>(received)
        );
        return 200;
    }
    const bool busy = (error == VsgUploadErr::SdBusy || error == VsgUploadErr::SdUnavailable);
    const int code = busy ? 503 : (error == VsgUploadErr::SdIoError ? 500 : 400);
    if (error == VsgUploadErr::CrcMismatch) {
        snprintf(out, cap, "{\"status\":\"error\",\"message\":\"CRC %08X!=%08X\"}", static_cast<unsigned>(expCrc), static_cast<unsigned>(actCrc));
    } else if (error == VsgUploadErr::Incomplete) {
        snprintf(out, cap, "{\"status\":\"error\",\"message\":\"Short %u/%u\"}", static_cast<unsigned>(received), static_cast<unsigned>(expectedTotal));
    } else {
        static constexpr const char* kMsgs[] = {
            "OK", "VSG1 size", "VSG1 header", "CRC", "Short", "SD busy", "No SD", "SD write"
        };
        const uint8_t idx = static_cast<uint8_t>(error);
        snprintf(out, cap, "{\"status\":\"%s\",\"message\":\"%s\"}", busy ? "busy" : "error", (idx < 8U) ? kMsgs[idx] : "SD write");
    }
    return code;
}

void VsgSdUploadStream::abort() {
#if defined(ESP32) && !defined(UNIT_TEST)
    if (tmpCreated && tmpPath[0] != '\0') {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (guard && sd.exists(tmpPath)) {
            sd.remove(tmpPath);
        }
        tmpCreated = false;
    }
#else
    tmpCreated = false;
#endif
}

bool SignEngine::deleteVsgFromSd(const char* rawSlug) {
    char clean[48];
    sanitizeSlug(rawSlug, clean, sizeof(clean));
    if (clean[0] == '\0') return false;
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!BoardProfile::current().isStorageAvailable()) return false;
    bool removed = false;
    {
        SdLockGuard guard(pdMS_TO_TICKS(2000));
        if (!guard) return false;
        char finalPath[80];
        snprintf(finalPath, sizeof(finalPath), "/signs/%s.vsg", clean);
        if (!sd.exists(finalPath)) return false;
        removed = sd.remove(finalPath);
    }
    if (removed) {
        (void)saveSignMetaToSd(clean, "", "");
    }
    return removed;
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
        copyCstr(m_configuredSignId, sizeof(m_configuredSignId), sid.c_str());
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

    struct FloatCfgSpec {
        const char* key;
        float engines::signs::SignPhysicsParams::*member;
        float defVal;
        float lo;
        float hi;
    };
    static constexpr FloatCfgSpec kFloatSpecs[] = {
        {"sign_fiber_speed",    &engines::signs::SignPhysicsParams::fiberSpeed,    1.10f, 0.0f,  3.0f},
        {"sign_neon_glow",      &engines::signs::SignPhysicsParams::neonGlow,      1.05f, 0.0f,  2.2f},
        {"sign_3d_speed",       &engines::signs::SignPhysicsParams::speed3d,       1.00f, 0.0f,  2.5f},
        {"sign_3d_depth",       &engines::signs::SignPhysicsParams::depth3d,       1.00f, 0.15f, 2.2f},
        {"sign_gas_flicker",    &engines::signs::SignPhysicsParams::gasFlicker,    0.20f, 0.0f,  1.0f},
        {"sign_led_bloom",      &engines::signs::SignPhysicsParams::ledBloom,      0.25f, 0.0f,  1.0f},
        {"sign_core_intensity", &engines::signs::SignPhysicsParams::coreIntensity, 1.00f, 0.5f,  1.6f}
    };
    for (size_t i = 0; i < sizeof(kFloatSpecs) / sizeof(kFloatSpecs[0]); ++i) {
        const float v = config->getFloat(kFloatSpecs[i].key, kFloatSpecs[i].defVal);
        m_params.*(kFloatSpecs[i].member) = std::max(kFloatSpecs[i].lo, std::min(kFloatSpecs[i].hi, v));
    }

    static constexpr const char* kLayerKeys[5] = {
        "sign_layer_body", "sign_layer_box", "sign_layer_neon", "sign_layer_fiber", "sign_layer_sweep"
    };
    uint8_t mask = 0U;
    for (uint8_t i = 0; i < 5U; ++i) {
        if (config->getBool(kLayerKeys[i], true)) {
            mask |= static_cast<uint8_t>(1U << i);
        }
    }
    m_params.layerMask = mask;
    m_params.doubleSided = config->getBool("sign_3d_double_sided", false);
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
    m_lastRenderMs = 0U;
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
    // Reclaim ~27 KB of internal 8-bit DRAM while preempted (e.g. WEBUI_SYNC on esp32dev);
    // `resume()` symmetrically re-acquires `m_workspace.ensure(...)`.
    m_workspace.release();
}

void SignEngine::resume() {
    m_paused = false;
    m_lastTickMs = millis();
    m_lastRenderMs = 0U;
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
            m_lastRenderMs = 0U;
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

    const uint32_t nowMs = millis();
#if defined(HARDWARE_PROFILE_ESP32_DEV)
    // Pace non-PSRAM esp32dev at 30 FPS (33 ms) so Core 1 idles cleanly between frames,
    // leaving shared SRAM/Flash cache & power headroom for Core 0 Wi-Fi/LwIP/AsyncTCP.
    if (m_lastRenderMs != 0U && (nowMs - m_lastRenderMs) < 33U) {
        m_renderedNewFrame = false;
        return;
    }
#endif
    m_lastRenderMs = nowMs;

    struct ScopedCore1RenderEpoch {
        bool active;
        explicit ScopedCore1RenderEpoch(bool en) : active(en) {
            if (active) SignPreemptController::instance().beginCore1Render();
        }
        ~ScopedCore1RenderEpoch() {
            if (active) SignPreemptController::instance().endCore1Render();
        }
    } renderEpochGuard(m_preemptMode);

    const DecodedSignScene& scene = m_preemptMode
        ? SignPreemptController::instance().activeScene()
        : m_localScene;
    if (!scene.primary.valid) {
        s->clear(0);
        m_renderedNewFrame = true;
        return;
    }

    const engines::signs::DecodedVsgSign* cubeFaces[4];
    for (uint8_t i = 0; i < 4U; ++i) {
        const uint8_t m = scene.faceMap[i];
        cubeFaces[i] = (m >= 1U && m <= scene.neighborCount) ? &scene.neighbors[m - 1U] : &scene.primary;
    }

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
    desc.requirements.internalPersistentBytes = 30000;
    desc.requirements.internalContiguousBytes = 10240;

    static constexpr FieldTableEntry kFields[] = {
        ConfigField("sign_id", ConfigType::ENUM, "Arcade Sign", "VSG1 sign or playlist", "random", false, "", "", "", "", "/api/signs", false, "", ValidationPolicy::Accept),
        ConfigField("sign_mode_3d", ConfigType::ENUM, "3D Mode", "2D/3D projection", "auto", false, "", "", "", "auto:Auto,2d:2D,spin360:360 Spin,gimbal:Gimbal,cube4:Cube 4", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_wheel_palette", ConfigType::ENUM, "Color Wheel", "Fiber wheel palette", "auto", false, "", "", "", "auto:Auto,rainbow:Rainbow,sega:SEGA,gold_cyan:Gold/Cyan,danmaku:Danmaku,xbox:Xbox", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_fiber_speed", ConfigType::FLOAT, "Fiber Speed", "Fiber wheel speed", "1.1", false, "0.0", "3.0", "0.05", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_neon_glow", ConfigType::FLOAT, "Neon Halo", "Gas halo intensity", "1.05", false, "0.0", "2.2", "0.05", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_3d_speed", ConfigType::FLOAT, "3D Speed", "3D rotation speed", "1.0", false, "0.0", "2.5", "0.05", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_3d_depth", ConfigType::FLOAT, "3D Depth", "Extrusion depth", "1.0", false, "0.15", "2.2", "0.05", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_3d_double_sided", ConfigType::BOOLEAN, "Double-Sided 3D", "Readable on both sides in 360 spin", "false", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_gas_flicker", ConfigType::FLOAT, "Gas Flicker", "Ballast flicker", "0.20", false, "0.0", "1.0", "0.02", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_led_bloom", ConfigType::FLOAT, "LED Bloom", "Optical LED bloom", "0.25", false, "0.0", "1.0", "0.05", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_core_intensity", ConfigType::FLOAT, "Tube Core", "Core intensity", "1.0", false, "0.5", "1.6", "0.05", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("sign_layer_body", ConfigType::BOOLEAN, "Logo Layer", "Vector logo", "true", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_layer_box", ConfigType::BOOLEAN, "Box Layer", "Acrylic lightbox", "true", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_layer_neon", ConfigType::BOOLEAN, "Neon Layer", "Gas neon halo", "true", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_layer_fiber", ConfigType::BOOLEAN, "Fiber Layer", "Optic fibers", "true", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("sign_layer_sweep", ConfigType::BOOLEAN, "Sweep Layer", "Chrome sweep", "true", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault)
    };
    desc.schema.fields.assign(kFields, kFields + (sizeof(kFields) / sizeof(kFields[0])));
    desc.factory = []() { return std::unique_ptr<IEngine>(new SignEngine(false)); };
    return desc;
}
