#include "../core/SDUtils.h"
#include "../hal/BuildCapabilities.h"
#include "FighterEngine.h"
#include "WebUiSyncEngine.h"

#if !AM_CAP_PSRAM_FEATURES
#pragma GCC optimize("Os")
#endif

#include <string.h>
#include <ArduinoJson.h>
#include "../core/Logger.h"
#include "../core/ConfigLoader.h"
#include "../core/SdLockGuard.h"
#include "../core/NetworkBudget.h"
#include "../core/drawing/IDrawingSurface.h"


static inline constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

FighterEngine::FighterEngine() : matrix(nullptr) {
    memset(&m_streamCmd, 0, sizeof(m_streamCmd));
    memset(m_streamBoxes, 0, sizeof(m_streamBoxes));
    memset(m_streamSlotKeys, 0, sizeof(m_streamSlotKeys));
    m_streamOpenPathP1[0] = '\0';
    m_streamOpenPathP2[0] = '\0';
}

EngineError FighterEngine::initialize(EngineContext* context, const EngineConfig* config) {
    (void)config;
    matrix = context ? (context->getSurface() ? static_cast<Adafruit_GFX*>(context->getSurface()) : static_cast<Adafruit_GFX*>(context->getMatrix())) : nullptr;
#if AM_CAP_PSRAM_FEATURES
    m_hasPsram = context ? context->hasPsram() : false;
#endif
    retryDelayEnd = s_nextFightCooldownEndMs.load(std::memory_order_acquire);
    s_lastInstance.store(this, std::memory_order_release);
    // Keep Core 1 100% free of SD I/O and roster heap allocations: `loadRoster()` runs on Core 0 inside `FgtLoader`.
    return EngineError::OK;
}

void FighterEngine::activate() {
    retryDelayEnd = s_nextFightCooldownEndMs.load(std::memory_order_acquire);
    s_lastInstance.store(this, std::memory_order_release);
#if !defined(UNIT_TEST)
    if (matrix != nullptr) {
        startLoaderTaskIfNeeded();
        startFight();
    }
#endif
}

void FighterEngine::update(EngineContext* context) {
    (void)context;
    loop();
}

void FighterEngine::render(EngineContext* context) {
    if (context && context->getSurface()) {
        matrix = static_cast<Adafruit_GFX*>(context->getSurface());
    }
    draw();
}

void FighterEngine::signalLoaderStopOnce() {
    if (!m_shutdownSignaled.exchange(true, std::memory_order_acq_rel)) {
        m_taskShouldExit = true;
        if (loaderTaskHandle) {
            xTaskNotifyGive(loaderTaskHandle);
        }
        m_shutdownNotified.store(true, std::memory_order_release);
    } else {
        m_taskShouldExit = true;
    }
}

void FighterEngine::deactivate() {
    // Non-blocking state-only transition on Core 1: zero allocation, zero mutex.
    // Clear `s_lastInstance` before `OverlayManager` hands ownership to `Core0LifecycleDispatcher`
    // so `/api/fighter/status` never dereferences a retiring instance.
    FighterEngine* expected = this;
    s_lastInstance.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    active = false;
    endFightEpochOnCore1();
    signalLoaderStopOnce();
}

void FighterEngine::onConfigChanged(const EngineConfig* engineConfig) {
    (void)engineConfig;
    // Config now comes from global config.system
}

bool FighterEngine::shutdownForDestruction() {
    FighterEngine* expected = this;
    s_lastInstance.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    active = false;
    endFightEpochOnCore1();
    signalLoaderStopOnce();
    // 1. Core 0 cooperative worker task shutdown
    if (loaderTaskHandle) {
        uint32_t start = millis();
        while (!m_loaderStopped.load(std::memory_order_acquire) && (millis() - start < 800U)) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (!m_loaderStopped.load(std::memory_order_acquire)) {
            LOGE("FighterEngine", "CRITICAL: FgtLoader task failed to stop within 800ms!");
            m_lastNote = "CRITICAL: FgtLoader task failed to stop within 800ms!";
            return false; // Quarantined: do not delete object, no UAF
        }
        // Give IDLE0 a short window to reap FgtLoader's 6 KB task stack before returning to the
        // incoming engine (e.g. GifEngine 22.6 KB AnimatedGIF or Showcase SPSC ring allocation).
        vTaskDelay(pdMS_TO_TICKS(15));
        loaderTaskHandle = nullptr;
    }

    // 2. Safe 100% resource cleanup on Core 0 (closes SD file handles, frees stream planes, roster, and all fighter buffers)
    stop();
    freeFighter(nextP1);
    freeFighter(nextP2);
#if AM_CAP_PSRAM_FEATURES
    if (m_roster) {
        if (esp_ptr_external_ram(m_roster)) {
            heap_caps_free(m_roster);
        } else {
            free(m_roster);
        }
        m_roster = nullptr;
    }
#endif
    numAvailableFighters = 0;
    return true;
}

FighterEngine::~FighterEngine() {
    active = false;
    endFightEpochOnCore1();
    FighterEngine* expected = this;
    s_lastInstance.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    signalLoaderStopOnce();
    if (loaderTaskHandle) {
        while (!m_loaderStopped.load(std::memory_order_acquire)) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        vTaskDelay(pdMS_TO_TICKS(15));
        loaderTaskHandle = nullptr;
    }
    releaseStreamResourcesOnCore0();
#if AM_CAP_PSRAM_FEATURES
    if (m_roster) {
        if (esp_ptr_external_ram(m_roster)) {
            heap_caps_free(m_roster);
        } else {
            free(m_roster);
        }
        m_roster = nullptr;
    }
#endif
    freeFighter(p1);
    freeFighter(p2);
    freeFighter(nextP1);
    freeFighter(nextP2);
}

void FighterEngine::initialize() {
    loadRoster();
}

String FighterEngine::getFightersDir() {
    int targetHeight = (matrix && matrix->height() <= 32) ? 32 : (m_hasPsram ? 64 : 32);
    if (!cachedFightersDir.isEmpty() && cachedScaleClass == targetHeight) {
        return cachedFightersDir;
    }
    cachedScaleClass = targetHeight;

    bool has64 = false;
    bool has32 = false;
    bool hasDef = false;
    SdLockGuard guard(pdMS_TO_TICKS(150));
    if (guard && !m_taskShouldExit) {
        if (targetHeight == 64 && sd.exists("/fighters_64/index.txt")) has64 = true;
        if (!m_taskShouldExit && sd.exists("/fighters_32/index.txt")) has32 = true;
        if (!m_taskShouldExit && sd.exists("/fighters/index.txt")) hasDef = true;
    }
    if (has64) {
        cachedFightersDir = "/fighters_64";
        return cachedFightersDir;
    }
    if (has32) {
        cachedFightersDir = "/fighters_32";
        return cachedFightersDir;
    }
    if (hasDef) {
        cachedFightersDir = "/fighters";
        return cachedFightersDir;
    }
    cachedFightersDir = "/fighters_32";
    return cachedFightersDir;
}

namespace {

uint32_t defaultEspRandomCb(void*) {
    return esp_random();
}

struct SdIndexStreamCtx {
    FsFile* file;
    static int read(void* raw, uint8_t* dst, size_t len) {
        SdIndexStreamCtx* c = static_cast<SdIndexStreamCtx*>(raw);
        if (!c || !c->file || !*(c->file)) return 0;
        return c->file->read(dst, len);
    }
    static bool seek(void* raw, uint32_t off) {
        SdIndexStreamCtx* c = static_cast<SdIndexStreamCtx*>(raw);
        return c && c->file && *(c->file) && c->file->seek(off);
    }
};

} // namespace

bool FighterEngine::pickPairFromIndexOnSd(const char* indexPath, FighterMeta& outP1, FighterMeta& outP2) {
    if (!indexPath || indexPath[0] == '\0' || m_taskShouldExit) return false;
    for (int slice = 0; slice < 6 && !m_taskShouldExit; ++slice) {
        SdLockGuard guard(pdMS_TO_TICKS(60));
        if (!guard) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (m_taskShouldExit) return false;
        FsFile f = sd.open(indexPath, FILE_OPEN_READ);
        if (!f) {
            numAvailableFighters = 0;
            m_lastNote = "No index.txt found at";
            return false;
        }
        const size_t fileSize = f.size();
        if (fileSize == 0U || fileSize > 256U * 1024U) {
            f.close();
            numAvailableFighters = 0;
            m_lastNote = "Invalid index.txt size";
            return false;
        }
        SdIndexStreamCtx ioCtx{&f};
        int count = 0;
        int rejectedOversize = 0;
        const int maxStandHeight = m_hasPsram ? 0 : 48;
        const bool ok = FighterStreamUtils::selectFighterPairFromIndexStream(
            &SdIndexStreamCtx::read,
            &SdIndexStreamCtx::seek,
            &defaultEspRandomCb,
            &ioCtx,
            nullptr,
            outP1,
            outP2,
            count,
            &m_taskShouldExit,
            maxStandHeight,
            &rejectedOversize
        );
        f.close();
        guard.unlock();
        numAvailableFighters = count;
        if (count < 2 && rejectedOversize > 0) {
            LOGW("FighterEngine", "Rejected %d >32px fighters in %s on classic ESP32 (install fighters_32)",
                 rejectedOversize, indexPath);
            m_lastNote = "Skip >32px sprites on classic ESP32 (use fighters_32)";
        }
        if (!m_taskShouldExit) {
            vTaskDelay(1);
        }
        return ok;
    }
    m_lastNote = "Could not acquire sdMutex to read index.txt";
    return false;
}

void FighterEngine::loadRoster() {
    if (m_taskShouldExit) return;
#if AM_CAP_PSRAM_FEATURES
    if (m_roster) {
        if (esp_ptr_external_ram(m_roster)) heap_caps_free(m_roster);
        else free(m_roster);
        m_roster = nullptr;
    }
#endif
    numAvailableFighters = 0;
    String indexPath = getFightersDir() + "/index.txt";
    if (m_taskShouldExit) return;

    if (!m_hasPsram) {
        // Classic ESP32 (no PSRAM): count & validate `index.txt` via 256-byte streaming chunks
        // with ZERO `rawBuf`, ZERO `std::vector<FighterMeta>`, and ZERO retained `m_roster` heap!
        FighterMeta dummyP1, dummyP2;
        (void)pickPairFromIndexOnSd(indexPath.c_str(), dummyP1, dummyP2);
        if (!m_taskShouldExit) {
            m_rosterLoaded.store(true, std::memory_order_release);
        }
        return;
    }

#if AM_CAP_PSRAM_FEATURES
    SdLockGuard guard(pdMS_TO_TICKS(1500));
    if (!guard) {
        LOGW("FighterEngine", "Could not acquire sdMutex to load roster.");
        m_lastNote = "Could not acquire sdMutex to load roster.";
        return;
    }
    if (m_taskShouldExit) return;

    FsFile f = sd.open(indexPath.c_str(), FILE_OPEN_READ);
    if (!f) {
        LOGW("FighterEngine", "No index.txt found or failed to open at %s!", indexPath.c_str());
        m_lastNote = "No index.txt found at";
        m_rosterLoaded.store(true, std::memory_order_release);
        return;
    }

    size_t fileSize = f.size();
    if (fileSize == 0 || fileSize > 256 * 1024) {
        LOGW("FighterEngine", "Invalid index.txt size: %u", (unsigned)fileSize);
        m_lastNote = "Invalid index.txt size";
        f.close();
        m_rosterLoaded.store(true, std::memory_order_release);
        return;
    }

    // Allocate temporary read buffer in PSRAM if available, or internal DRAM
    char* rawBuf = (char*)heap_caps_malloc(fileSize + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!rawBuf) {
        rawBuf = (char*)malloc(fileSize + 1);
    }

    if (!rawBuf) {
        LOGE("FighterEngine", "Failed to allocate %u bytes for index.txt buffer.", (unsigned)(fileSize + 1));
        m_lastNote = "Failed to allocate";
        f.close();
        return;
    }

    size_t bytesRead = f.read((uint8_t*)rawBuf, fileSize);
    f.close();
    guard.unlock(); // SD access complete in ~15ms!

    if (m_taskShouldExit) {
        if (esp_ptr_external_ram(rawBuf)) heap_caps_free(rawBuf);
        else free(rawBuf);
        return;
    }

    if (bytesRead != fileSize) {
        LOGE("FighterEngine", "Short read on index.txt: %u of %u bytes.", (unsigned)bytesRead, (unsigned)fileSize);
        m_lastNote = "Short read on index.txt";
        if (esp_ptr_external_ram(rawBuf)) heap_caps_free(rawBuf);
        else free(rawBuf);
        return;
    }
    rawBuf[fileSize] = '\0';

    size_t lineCapacity = 1;
    for (size_t i = 0; i < fileSize; ++i) {
        if (rawBuf[i] == '\n') ++lineCapacity;
    }
    std::vector<FighterMeta> parsed;
    parsed.reserve(lineCapacity);

    char* line = rawBuf;
    while (line < rawBuf + fileSize) {
        char* nextLine = strchr(line, '\n');
        if (nextLine) {
            *nextLine = '\0';
        }
        char* cr = strchr(line, '\r');
        if (cr) *cr = '\0';

        FighterMeta entry;
        if (FighterStreamUtils::parseFighterIndexCsvLine(line, entry)) {
            parsed.push_back(entry);
        }

        if (!nextLine) break;
        line = nextLine + 1;
    }

    if (esp_ptr_external_ram(rawBuf)) heap_caps_free(rawBuf);
    else free(rawBuf);

    numAvailableFighters = (int)parsed.size();
    if (numAvailableFighters > 0) {
        size_t rosterBytes = numAvailableFighters * sizeof(FighterMeta);
        m_roster = (FighterMeta*)heap_caps_malloc(rosterBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!m_roster) {
            m_roster = (FighterMeta*)malloc(rosterBytes);
        }
        if (m_roster) {
            memcpy(m_roster, parsed.data(), rosterBytes);
        } else {
            numAvailableFighters = 0;
        }
    }
    m_rosterLoaded.store(true, std::memory_order_release);

    LOGI("FighterEngine", "Loaded %d fighters (Fast PSRAM Roster: %u bytes %s)",
         numAvailableFighters, (unsigned)(numAvailableFighters * sizeof(FighterMeta)),
         (m_roster && esp_ptr_external_ram(m_roster)) ? "PSRAM" : "internal DRAM");
#endif
}

bool FighterEngine::getRandomFighter(FighterPlayer& p) {
#if AM_CAP_PSRAM_FEATURES
    if (numAvailableFighters == 0 || !m_roster) return false;
    int target = esp_random() % numAvailableFighters;
    const FighterMeta& meta = m_roster[target];
    p.name = meta.name;
    p.height = meta.height;
    p.ground_y = meta.ground_y;
    p.origin_x = meta.origin_x;
    p.width_px = meta.width_px;
    p.head_y = meta.head_y;
    return true;
#else
    (void)p;
    return false;
#endif
}

bool FighterEngine::loadFighterAnim(FgtAnimation& anim, const char* filepath) {
    if (m_taskShouldExit || !filepath || filepath[0] == '\0') return false;
    const size_t minFreeHeap = m_hasPsram ? 32768U : 26624U;
    const size_t minFreeDma = m_hasPsram ? 18432U : 12288U;
    if (ESP.getFreeHeap() < minFreeHeap) {
        LOGW("FighterEngine", "Skip anim %s: low heap %u", filepath, (unsigned)ESP.getFreeHeap());
        m_lastNote = "Skip anim";
        return false;
    }
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA) < minFreeDma) {
        LOGW("FighterEngine", "Skip anim %s: low DMA heap %u", filepath, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
        m_lastNote = "Skip anim";
        return false;
    }
    if (m_hasPsram && ESP.getFreePsram() < 1048576U) {
        LOGW("FighterEngine", "Skip anim %s: low PSRAM %u", filepath, (unsigned)ESP.getFreePsram());
        m_lastNote = "Skip anim";
        return false;
    }

    // Never block >60ms per slice on TLS or SD mutexes so `shutdownForDestruction()` (800ms budget) never quarantines.
    if (NetworkBudget::getTlsHandshakeMutex()) {
        const TickType_t tlsWait = m_hasPsram ? pdMS_TO_TICKS(50) : 0;
        bool tlsClear = false;
        const int maxTlsSlices = m_hasPsram ? 20 : 1;
        for (int s = 0; s < maxTlsSlices && !m_taskShouldExit; ++s) {
            if (xSemaphoreTake(NetworkBudget::getTlsHandshakeMutex(), tlsWait) == pdTRUE) {
                xSemaphoreGive(NetworkBudget::getTlsHandshakeMutex());
                tlsClear = true;
                break;
            }
            if (!m_hasPsram) break;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (!tlsClear || m_taskShouldExit) {
            LOGD("FighterEngine", "Deferring %s while TLS handshake is active", filepath);
            m_lastNote = "Deferred during TLS handshake";
            return false;
        }
    }

    SdLockGuard sdGuard(pdMS_TO_TICKS(60));
    for (int s = 0; !sdGuard && s < (m_hasPsram ? 25 : 3) && !m_taskShouldExit; ++s) {
        vTaskDelay(pdMS_TO_TICKS(10));
        if (!m_taskShouldExit) {
            sdGuard.reacquire(pdMS_TO_TICKS(60));
        }
    }
    if (!sdGuard || m_taskShouldExit) {
        if (!m_taskShouldExit) {
            LOGW("FighterEngine", "Could not acquire sdMutex for %s", filepath);
            m_lastNote = "Could not acquire sdMutex for";
        }
        return false;
    }

    FsFile f = sd.open(filepath, FILE_OPEN_READ);
    if (!f) {
        LOGD("FighterEngine", "Anim not found on SD or failed to open: %s", filepath);
        return false;
    }
    
    if (f.available() < 11) {
        LOGW("FighterEngine", "Anim truncated header (%d bytes): %s", (int)f.available(), filepath);
        m_lastNote = "Anim truncated header";
        f.close();
        return false;
    }

    char magic[3];
    if (f.read((uint8_t*)magic, 3) != 3 || magic[0] != 'F' || magic[1] != 'G' || magic[2] != 'T') {
        LOGW("FighterEngine", "Anim invalid header (magic: %.3s): %s", magic, filepath);
        m_lastNote = "Anim invalid header (magic";
        f.close();
        return false;
    }
    
    uint8_t version = f.read();
    if (version != 1) {
        LOGW("FighterEngine", "Anim unsupported version %u: %s", (unsigned)version, filepath);
        m_lastNote = "Anim unsupported version";
        f.close();
        return false;
    }
    
    f.read((uint8_t*)&anim.width, 2);
    f.read((uint8_t*)&anim.height, 2);
    uint16_t fileNumFrames = 0;
    f.read((uint8_t*)&fileNumFrames, 2);
    f.read((uint8_t*)&anim.transparentColor, 2);
    
    if (fileNumFrames == 0 || anim.width == 0 || anim.height == 0 || anim.width > 256 || anim.height > 256) {
        LOGW("FighterEngine", "Anim invalid geometry (%ux%u, %u frames): %s", anim.width, anim.height, fileNumFrames, filepath);
        m_lastNote = "Anim invalid geometry";
        f.close();
        return false;
    }
    
    uint16_t maxFrames = 40;
    anim.numFrames = (fileNumFrames > maxFrames) ? maxFrames : fileNumFrames;
    
    anim.frameDelays = (uint16_t*)malloc(anim.numFrames * 2);
    if (!anim.frameDelays) {
        LOGW("FighterEngine", "Anim failed to allocate %u frame delays: %s", anim.numFrames, filepath);
        m_lastNote = "Anim failed to allocate";
        f.close();
        return false;
    }
    if (f.read((uint8_t*)anim.frameDelays, anim.numFrames * 2) != (int)(anim.numFrames * 2)) {
        LOGW("FighterEngine", "Anim failed reading %u frame delays: %s", anim.numFrames, filepath);
        m_lastNote = "Anim failed reading";
        free(anim.frameDelays);
        anim.frameDelays = nullptr;
        f.close();
        return false;
    }
    if (fileNumFrames > anim.numFrames) {
        f.seek(f.position() + (fileNumFrames - anim.numFrames) * 2);
    }
    
    strncpy(anim.filepath, filepath, sizeof(anim.filepath) - 1U);
    anim.filepath[sizeof(anim.filepath) - 1U] = '\0';
    anim.pixelsOffset = f.position();
    anim.cachedFrameIndex = -1;
    
    int frameSize = anim.width * anim.height * 2;
    anim.totalPixelsSize = frameSize * anim.numFrames;
    int maxFrameSize = m_hasPsram ? (2 * 1024 * 1024) : 65536;
    if (frameSize > maxFrameSize) {
        LOGE("FighterEngine", "Frame too big! %d bytes for %s", frameSize, filepath);
        m_lastNote = "Frame too big!";
        anim.filepath[0] = '\0';
        free(anim.frameDelays);
        anim.frameDelays = nullptr;
        f.close();
        return false;
    }

    size_t fileSize = f.size();
    if (fileSize < anim.pixelsOffset + anim.totalPixelsSize) {
        LOGW("FighterEngine", "Corrupt/truncated animation %s: size %u < expected %u", filepath, (uint32_t)fileSize, (uint32_t)(anim.pixelsOffset + anim.totalPixelsSize));
        m_lastNote = "Corrupt/truncated animation";
        anim.filepath[0] = '\0';
        free(anim.frameDelays);
        anim.frameDelays = nullptr;
        f.close();
        return false;
    }
    
#if AM_CAP_PSRAM_FEATURES
    if (m_hasPsram) {
        size_t freePsram = ESP.getFreePsram();
        size_t safetyHeadroom = 1048576; // 1 MB safety reserve
        if (freePsram <= safetyHeadroom || anim.totalPixelsSize > (freePsram - safetyHeadroom)) {
            LOGW("FighterEngine", "Animation too large (%d bytes, free PSRAM: %u) for %s", anim.totalPixelsSize, (uint32_t)freePsram, filepath);
            m_lastNote = "Animation too large";
            anim.filepath[0] = '\0';
            free(anim.frameDelays);
            anim.frameDelays = nullptr;
            f.close();
            return false;
        }
        anim.psramBuffer = (uint8_t*)heap_caps_malloc(anim.totalPixelsSize, MALLOC_CAP_SPIRAM);
        if (anim.psramBuffer) {
            // Allocate a dedicated word-aligned, DMA-capable internal DRAM bounce buffer for fast sequential SD reads.
            // Stack-allocated buffers violate cache-line alignment and cause data cache incoherency/corruption on ESP32-S3.
            size_t bounceSize = 4096;
            uint8_t* bounceBuf = (uint8_t*)heap_caps_malloc(bounceSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
            if (!bounceBuf) {
                bounceSize = 2048;
                bounceBuf = (uint8_t*)heap_caps_malloc(bounceSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
            }
            if (!bounceBuf) {
                bounceSize = 1024;
                bounceBuf = (uint8_t*)heap_caps_malloc(bounceSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
            }

            struct DmaBufferGuard {
                uint8_t* ptr;
                size_t size;
                ~DmaBufferGuard() { if (ptr) heap_caps_free(ptr); }
            } bounce{ bounceBuf, bounceSize };

            if (!bounce.ptr) {
                LOGW("FighterEngine", "Failed to allocate internal DMA bounce buffer for %s", filepath);
                m_lastNote = "Failed to allocate bounce buffer";
                anim.filepath[0] = '\0';
                heap_caps_free(anim.psramBuffer);
                anim.psramBuffer = nullptr;
                free(anim.frameDelays);
                anim.frameDelays = nullptr;
                f.close();
                return false;
            }

            size_t toRead = anim.totalPixelsSize;
            size_t offset = 0;
            while (toRead > 0) {
                if (m_taskShouldExit || ESP.getFreeHeap() < 24576) {
                    LOGW("FighterEngine", "Cut short chunk read for %s: low heap %u", filepath, (unsigned)ESP.getFreeHeap());
                    m_lastNote = "Cut short chunk read for";
                    toRead = 1; // force abort
                    break;
                }
                if (!f || !f.available()) {
                    LOGW("FighterEngine", "File stream unavailable during chunk read for %s", filepath);
                    break;
                }
                size_t chunk = (toRead > bounce.size) ? bounce.size : toRead;
                size_t r = f.read(bounce.ptr, chunk);
                if (r == 0) break;
                memcpy(anim.psramBuffer + offset, bounce.ptr, r);
                offset += r;
                toRead -= r;
            }
            if (toRead > 0) {
                LOGW("FighterEngine", "Incomplete read for %s (%u remaining)", filepath, (uint32_t)toRead);
                m_lastNote = "Incomplete read for";
                anim.filepath[0] = '\0';
                heap_caps_free(anim.psramBuffer);
                anim.psramBuffer = nullptr;
                free(anim.frameDelays);
                anim.frameDelays = nullptr;
                f.close();
                return false;
            }
        } else {
            LOGW("FighterEngine", "PSRAM alloc failed for %d bytes (%s). Skipping fighter.", anim.totalPixelsSize, filepath);
            m_lastNote = "PSRAM alloc failed for";
            anim.filepath[0] = '\0';
            free(anim.frameDelays);
            anim.frameDelays = nullptr;
            f.close();
            return false;
        }
    }
#endif
    
    f.close();
    sdGuard.unlock();
    anim.loaded = true;
    return true;
}

void FighterEngine::freeAnim(FgtAnimation& anim) {
    if (anim.frameDelays) {
        free(anim.frameDelays);
        anim.frameDelays = nullptr;
    }
    if (anim.psramBuffer) {
        heap_caps_free(anim.psramBuffer);
        anim.psramBuffer = nullptr;
    }
    anim.filepath[0] = '\0';
    anim.loaded = false;
    anim.cachedFrameIndex = -1;
    anim.totalPixelsSize = 0;
}

void FighterEngine::freeFighter(FighterPlayer& p) {
    freeAnim(p.animStand);
    freeAnim(p.animWalk);
    freeAnim(p.animAttack);
    freeAnim(p.animHit);
    freeAnim(p.animWin);
    freeAnim(p.animSpecial);
    freeAnim(p.animSuper);
    freeAnim(p.animFall);
}

void FighterEngine::startLoaderTaskIfNeeded() {
    if (loaderTaskHandle || m_taskShouldExit) return;
    if (m_rosterLoaded.load(std::memory_order_acquire) && numAvailableFighters < 2) return;

    m_shutdownSignaled.store(false, std::memory_order_release);
    m_shutdownNotified.store(false, std::memory_order_release);
    m_loaderStopped.store(false, std::memory_order_release);
    const size_t stackSize = m_hasPsram ? 16384 : 6144;
    if (xTaskCreatePinnedToCore(loaderTaskFunc, "FgtLoader", stackSize, this, 1, &loaderTaskHandle, 0) != pdPASS) {
        LOGE("FighterEngine", "Failed to spawn preload worker task.");
        m_lastNote = "Failed to spawn preload worker task.";
        loaderTaskHandle = nullptr;
        m_loaderStopped.store(true, std::memory_order_release);
    }
}

void FighterEngine::triggerBackgroundPreload() {
    if (m_taskShouldExit || (retryDelayEnd != 0U && static_cast<int32_t>(retryDelayEnd - millis()) > 0)) return;
    if (isNextReady.load(std::memory_order_acquire) || isPreloading) return;
    if (m_rosterLoaded.load(std::memory_order_acquire) && numAvailableFighters < 2) return;

    const uint32_t minFree8 = m_hasPsram ? (28U * 1024U) : 28672U;
    const uint32_t minLargest8 = m_hasPsram ? 14336U : 12288U;
    const uint32_t free8 = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const uint32_t largest8 = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (free8 < minFree8 || largest8 < minLargest8) {
        static uint32_t lastSkipLogMs = 0;
        const uint32_t now = millis();
        if (now - lastSkipLogMs > 30000U) {
            lastSkipLogMs = now;
            LOGW("FighterEngine", "Skipping background preload: 8-bit DRAM tight (free8=%u, maxBlk8=%u).",
                 (unsigned)free8, (unsigned)largest8);
            m_lastNote = "Skipping background preload: 8-bit DRAM tight";
        }
        retryDelayEnd = now + 5000U;
        return;
    }

    startLoaderTaskIfNeeded();
    if (!loaderTaskHandle) return; // Worker failed to start; nothing to notify.

    isPreloading = true;
    xTaskNotifyGive(loaderTaskHandle);
}

const FgtAnimation* FighterEngine::activeAnimForPlayer(const FighterPlayer& p) {
    if (p.state == FIGHTER_STAND) return p.animStand.loaded ? &p.animStand : &p.animWalk;
    if (p.state == FIGHTER_WALK) return &p.animWalk;
    if (p.state == FIGHTER_ATTACK) return &p.animAttack;
    if (p.state == FIGHTER_HIT) return &p.animHit;
    if (p.state == FIGHTER_WIN) return &p.animWin;
    if (p.state == FIGHTER_SPECIAL) return &p.animSpecial;
    if (p.state == FIGHTER_SUPER) return &p.animSuper;
    if (p.state == FIGHTER_FALL) return &p.animFall;
    return nullptr;
}

uint16_t FighterEngine::maxPlayerTilePixels(const FighterPlayer& p, int screenW, int screenH, int scale) {
    if (screenW <= 0 || screenH <= 0 || scale < 1) return 0U;
    const FgtAnimation* const anims[8] = {
        &p.animStand, &p.animWalk, &p.animAttack, &p.animHit,
        &p.animWin, &p.animSpecial, &p.animSuper, &p.animFall
    };
    int maxW = 0;
    int maxH = 0;
    for (int i = 0; i < 8; ++i) {
        const FgtAnimation* a = anims[i];
        if (!a || !a->loaded || a->width == 0U || a->height == 0U) continue;
        int w = static_cast<int>(a->width) * scale;
        int h = static_cast<int>(a->height) * scale;
        if (w > screenW) w = screenW;
        if (h > screenH) h = screenH;
        if (w > maxW) maxW = w;
        if (h > maxH) maxH = h;
    }
    uint32_t cap = static_cast<uint32_t>(maxW) * static_cast<uint32_t>(maxH);
    const uint32_t screenCap = static_cast<uint32_t>(screenW) * static_cast<uint32_t>(screenH);
    if (cap == 0U || cap > screenCap) cap = screenCap;
    if (cap > 65535U) cap = 65535U;
    return static_cast<uint16_t>(cap);
}

void FighterEngine::fillStreamPlayerCmd(StreamPlayerCmd& dst, const FighterPlayer& p) {
    memset(&dst, 0, sizeof(dst));
    const FgtAnimation* anim = activeAnimForPlayer(p);
    if (!anim || !anim->loaded || anim->width == 0 || anim->height == 0 ||
        p.currentFrame < 0 || p.currentFrame >= (int)anim->numFrames || anim->filepath[0] == '\0') {
        return;
    }
    strncpy(dst.filepath, anim->filepath, sizeof(dst.filepath) - 1U);
    dst.filepath[sizeof(dst.filepath) - 1U] = '\0';
    dst.pixelsOffset = anim->pixelsOffset;
    dst.width = anim->width;
    dst.height = anim->height;
    dst.numFrames = anim->numFrames;
    dst.transparentColor = anim->transparentColor;
    dst.x = (int16_t)p.x;
    dst.y = (int16_t)p.y;
    dst.currentFrame = (int16_t)p.currentFrame;
    dst.direction = (int8_t)p.direction;
    dst.valid = true;
    dst.invert = (p.state == FIGHTER_SUPER && p.currentFrame < 2);
}

void FighterEngine::endFightEpochOnCore1() {
    m_publishedStreamState.store(0U, std::memory_order_release);
    uint32_t ep = m_fightEpoch.load(std::memory_order_relaxed);
    if ((ep & 1U) != 0U) {
        m_fightEpoch.store(ep + 1U, std::memory_order_release);
        if (loaderTaskHandle) {
            xTaskNotifyGive(loaderTaskHandle);
        }
    }
}

void FighterEngine::abortActiveFightFromCore0(const char* note) {
    if (note) {
        m_lastNote = note;
    }
    m_publishedStreamState.store(0U, std::memory_order_release);
    uint32_t ep = m_fightEpoch.load(std::memory_order_acquire);
    if ((ep & 1U) != 0U) {
        m_fightEpoch.store(ep + 1U, std::memory_order_release);
    }
    uint32_t nextTry = millis() + 15000U;
    if (nextTry == 0U) nextTry = 1U;
    retryDelayEnd = nextTry;
    s_nextFightCooldownEndMs.store(nextTry, std::memory_order_release);
    releaseStreamResourcesOnCore0();
    m_readyForEphemeralRetire.store(true, std::memory_order_release);
}

void FighterEngine::publishStreamComposeCmd(bool force) {
    if (m_hasPsram || !active || !matrix) return;
    const uint32_t ep = m_fightEpoch.load(std::memory_order_relaxed);
    if ((ep & 1U) == 0U) return;

    const bool p1First = (p1.state == FIGHTER_HIT || p1.state == FIGHTER_FALL || p1.isDead);
    if (!force &&
        m_lastSubmittedP1Frame == (int16_t)p1.currentFrame &&
        m_lastSubmittedP2Frame == (int16_t)p2.currentFrame &&
        m_lastSubmittedP1X == (int16_t)p1.x &&
        m_lastSubmittedP1Y == (int16_t)p1.y &&
        m_lastSubmittedP2X == (int16_t)p2.x &&
        m_lastSubmittedP2Y == (int16_t)p2.y &&
        m_lastSubmittedP1State == (uint8_t)p1.state &&
        m_lastSubmittedP2State == (uint8_t)p2.state &&
        m_lastSubmittedP1First == p1First) {
        return;
    }

    const int screenW = matrix->width();
    const int screenH = matrix->height();
    if (screenW <= 0 || screenH <= 0) return;
    const bool isTate = (screenW < 48 || screenH > (screenW * 3) / 2);
    int scale = 1;
    if (!isTate && screenH >= 64 && loadDir.endsWith("32")) {
        scale = screenH / 32;
    } else if (isTate && screenW >= 96 && loadDir.endsWith("32")) {
        scale = screenW / 64;
    }
    if (scale < 1) scale = 1;

    const uint16_t p1Cap = maxPlayerTilePixels(p1, screenW, screenH, scale);
    const uint16_t p2Cap = maxPlayerTilePixels(p2, screenW, screenH, scale);

    StreamComposeCmd nextCmd;
    memset(&nextCmd, 0, sizeof(nextCmd));
    nextCmd.fightEpoch = ep;
    nextCmd.screenW = (uint16_t)screenW;
    nextCmd.screenH = (uint16_t)screenH;
    nextCmd.slot0CapPixels = p1First ? p1Cap : p2Cap;
    nextCmd.slot1CapPixels = p1First ? p2Cap : p1Cap;
    nextCmd.scale = (uint8_t)scale;
    nextCmd.p1First = p1First;
    fillStreamPlayerCmd(nextCmd.p1, p1);
    fillStreamPlayerCmd(nextCmd.p2, p2);

    uint32_t seq = m_streamCmdSeq.load(std::memory_order_relaxed);
    m_streamCmdSeq.store(seq + 1U, std::memory_order_release);
    m_streamCmd = nextCmd;
    m_streamCmdSeq.store(seq + 2U, std::memory_order_release);

    m_lastSubmittedP1Frame = (int16_t)p1.currentFrame;
    m_lastSubmittedP2Frame = (int16_t)p2.currentFrame;
    m_lastSubmittedP1X = (int16_t)p1.x;
    m_lastSubmittedP1Y = (int16_t)p1.y;
    m_lastSubmittedP2X = (int16_t)p2.x;
    m_lastSubmittedP2Y = (int16_t)p2.y;
    m_lastSubmittedP1State = (uint8_t)p1.state;
    m_lastSubmittedP2State = (uint8_t)p2.state;
    m_lastSubmittedP1First = p1First;

    startLoaderTaskIfNeeded();
    if (loaderTaskHandle) {
        xTaskNotifyGive(loaderTaskHandle);
    }
}

bool FighterEngine::streamPlayerToPlane(const StreamPlayerCmd& cmd, FsFile& cachedFile, char* cachedPath,
                                        uint16_t* dstBuf, int dstStride, int dstOriginX, int dstOriginY,
                                        int dstW, int dstH, int visY0, int visY1, int scale) {
    if (!cmd.valid || !dstBuf || dstW <= 0 || dstH <= 0 || visY0 >= visY1 ||
        cmd.width == 0 || cmd.height == 0 || cmd.width > 256 || scale < 1) {
        return false;
    }

    if (!cachedFile || strcmp(cachedPath, cmd.filepath) != 0) {
        if (cachedFile) cachedFile.close();
        cachedPath[0] = '\0';
        cachedFile = sd.open(cmd.filepath, FILE_OPEN_READ);
        if (!cachedFile) return false;
        strncpy(cachedPath, cmd.filepath, 63);
        cachedPath[63] = '\0';
    }

    const uint32_t rowBytes = (uint32_t)cmd.width * 2U;
    const uint32_t frameBytes = rowBytes * (uint32_t)cmd.height;
    const uint32_t startOffset = cmd.pixelsOffset +
                                 (uint32_t)cmd.currentFrame * frameBytes +
                                 (uint32_t)visY0 * rowBytes;
    if (!cachedFile.seek(startOffset)) {
        cachedFile.close();
        cachedPath[0] = '\0';
        return false;
    }

    uint8_t batchBuf[256];
    const bool multiRowBatch = (rowBytes <= sizeof(batchBuf));
    const int rowsPerBatch = multiRowBatch ? max(1, (int)(sizeof(batchBuf) / rowBytes)) : 1;
    for (int y = visY0; y < visY1; ) {
        const int batchRows = multiRowBatch ? min(rowsPerBatch, visY1 - y) : 1;
        uint32_t remBytes = (uint32_t)batchRows * rowBytes;
        int colBase = 0;
        while (remBytes > 0U) {
            const size_t chunk = (remBytes > sizeof(batchBuf)) ? sizeof(batchBuf) : (size_t)remBytes;
            if (cachedFile.read(batchBuf, chunk) != (int)chunk) {
                cachedFile.close();
                cachedPath[0] = '\0';
                return false;
            }
            for (int r = 0; r < batchRows; ++r) {
                const uint8_t* ptr = batchBuf + (multiRowBatch ? ((size_t)r * (size_t)rowBytes) : 0U);
                const int cols = multiRowBatch ? (int)cmd.width : (int)(chunk / 2U);
                const int drawY = (int)cmd.y + ((y + r) * scale);
                for (int cIdx = 0; cIdx < cols; ++cIdx) {
                    const int x = colBase + cIdx;
                    uint16_t color = (uint16_t)ptr[0] | ((uint16_t)ptr[1] << 8);
                    ptr += 2;
                    if (color == cmd.transparentColor) continue;
                    if (cmd.invert) color = ~color;
                    if (color == kStreamTransparent) color = 0x0000U;
                    const int drawX = (cmd.direction == -1)
                        ? ((int)cmd.x + (((int)cmd.width - 1 - x) * scale))
                        : ((int)cmd.x + (x * scale));
                    for (int dy = 0; dy < scale; ++dy) {
                        const int ly = (drawY + dy) - dstOriginY;
                        if (ly < 0 || ly >= dstH) continue;
                        uint16_t* dstRow = dstBuf + (size_t)ly * (size_t)dstStride;
                        for (int dx = 0; dx < scale; ++dx) {
                            const int lx = (drawX + dx) - dstOriginX;
                            if (lx >= 0 && lx < dstW) dstRow[lx] = color;
                        }
                    }
                }
            }
            colBase += (int)(chunk / 2U);
            remBytes -= (uint32_t)chunk;
        }
        y += batchRows;
    }
    return true;
}

void FighterEngine::composeStreamFrameOnCore0(uint32_t& lastSeq, uint32_t& lastEpoch) {
    StreamComposeCmd cmd;
    uint32_t seq1 = 0, seq2 = 0;
    int spins = 0;
    do {
        seq1 = m_streamCmdSeq.load(std::memory_order_acquire);
        if ((seq1 & 1U) != 0U) {
            if (++spins > 4) return;
            continue;
        }
        cmd = m_streamCmd;
        seq2 = m_streamCmdSeq.load(std::memory_order_acquire);
    } while (seq1 != seq2);

    if (seq1 == 0U || (cmd.fightEpoch & 1U) == 0U) return;
    if (cmd.fightEpoch != m_fightEpoch.load(std::memory_order_acquire)) return;
    if (seq1 == lastSeq && cmd.fightEpoch == lastEpoch) return;
    if (cmd.screenW == 0 || cmd.screenH == 0 || (!cmd.p1.valid && !cmd.p2.valid)) return;
    if (WebUiSyncEngine::isRequested()) return;

    const uint32_t screenPixels = (uint32_t)cmd.screenW * (uint32_t)cmd.screenH;
    const uint32_t dualTilePixels = (uint32_t)cmd.slot0CapPixels + (uint32_t)cmd.slot1CapPixels;
    const bool useDualTiles = (cmd.slot0CapPixels > 0U && cmd.slot1CapPixels > 0U && dualTilePixels < screenPixels);
    const uint32_t needPixels = useDualTiles ? dualTilePixels : screenPixels;
    const size_t planeBytes = (size_t)needPixels * sizeof(uint16_t);

    if (!m_streamPlanes[0] || !m_streamPlanes[1]) {
        const size_t free8 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        const size_t largest8 = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        const size_t freeDma = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        if (free8 < (planeBytes * 2U + 16384U) || largest8 < (planeBytes + 4096U) || freeDma < 10240U) {
            LOGW("FighterEngine", "Abort fight: low/fragmented 8-bit DRAM (free8=%u, maxBlk8=%u, need=%u)",
                 (unsigned)free8, (unsigned)largest8, (unsigned)(planeBytes * 2U));
            abortActiveFightFromCore0("Abort fight: low/fragmented 8-bit DRAM for stream tiles");
            return;
        }
        if (!m_streamPlanes[0]) m_streamPlanes[0] = static_cast<uint16_t*>(malloc(planeBytes));
        if (!m_streamPlanes[1]) m_streamPlanes[1] = static_cast<uint16_t*>(malloc(planeBytes));
        if (!m_streamPlanes[0] || !m_streamPlanes[1]) {
            if (m_streamPlanes[0]) { free(m_streamPlanes[0]); m_streamPlanes[0] = nullptr; }
            if (m_streamPlanes[1]) { free(m_streamPlanes[1]); m_streamPlanes[1] = nullptr; }
            LOGW("FighterEngine", "Abort fight: stream tile malloc(%u B) failed", (unsigned)planeBytes);
            abortActiveFightFromCore0("Abort fight: stream tile malloc failed");
            return;
        }
        m_streamPlaneCapPixels = needPixels;
        m_streamPlaneW = cmd.screenW;
        m_streamPlaneH = cmd.screenH;
        memset(m_streamSlotKeys, 0, sizeof(m_streamSlotKeys));
    } else if (m_streamPlaneW != cmd.screenW || m_streamPlaneH != cmd.screenH || needPixels > m_streamPlaneCapPixels) {
        return;
    }

    const uint32_t curPub = m_publishedStreamState.load(std::memory_order_relaxed);
    const bool hasPrevFront = ((curPub & 2U) != 0U && (curPub >> 2U) == cmd.fightEpoch);
    const uint32_t prevFrontIdx = curPub & 1U;
    const uint32_t backIdx = hasPrevFront ? (prevFrontIdx ^ 1U) : 0U;
    uint16_t* dstPlane = m_streamPlanes[backIdx];

    const int scale = cmd.scale > 0 ? (int)cmd.scale : 1;
    const StreamPlayerCmd* const cmds[2] = {
        cmd.p1First ? &cmd.p1 : &cmd.p2,
        cmd.p1First ? &cmd.p2 : &cmd.p1
    };
    FsFile* const files[2] = {
        cmd.p1First ? &m_streamFileP1 : &m_streamFileP2,
        cmd.p1First ? &m_streamFileP2 : &m_streamFileP1
    };
    char* const paths[2] = {
        cmd.p1First ? m_streamOpenPathP1 : m_streamOpenPathP2,
        cmd.p1First ? m_streamOpenPathP2 : m_streamOpenPathP1
    };
    const uint16_t caps[2] = { cmd.slot0CapPixels, cmd.slot1CapPixels };
    const uint16_t offsets[2] = { 0U, cmd.slot0CapPixels };

    StreamSpriteBox boxes[2];
    int visY0s[2] = {0, 0};
    int visY1s[2] = {0, 0};
    StreamTileCacheKey nextKeys[2];
    bool slotCanCopy[2] = {false, false};
    bool needSd = !useDualTiles;

    for (int slot = 0; slot < 2; ++slot) {
        memset(&nextKeys[slot], 0, sizeof(nextKeys[slot]));
        const size_t capPx = useDualTiles ? (size_t)caps[slot] : (size_t)screenPixels;
        const uint16_t offPx = useDualTiles ? offsets[slot] : 0U;
        if (cmds[slot]->valid) {
            FighterStreamUtils::computeClippedSpriteBox(
                cmds[slot]->x, cmds[slot]->y, cmds[slot]->width, cmds[slot]->height,
                cmd.screenW, cmd.screenH, scale, capPx, offPx, boxes[slot], visY0s[slot], visY1s[slot]
            );
        } else {
            memset(&boxes[slot], 0, sizeof(boxes[slot]));
            boxes[slot].pixelOffset = offPx;
        }
        const size_t px = (size_t)boxes[slot].w * (size_t)boxes[slot].h;
        if (useDualTiles && px > 0U && cmds[slot]->valid) {
            strlcpy(nextKeys[slot].filepath, cmds[slot]->filepath, sizeof(nextKeys[slot].filepath));
            nextKeys[slot].frame = cmds[slot]->currentFrame;
            nextKeys[slot].clipX = (int16_t)(boxes[slot].dstX - cmds[slot]->x);
            nextKeys[slot].visY0 = (int16_t)visY0s[slot];
            nextKeys[slot].visY1 = (int16_t)visY1s[slot];
            nextKeys[slot].w = boxes[slot].w;
            nextKeys[slot].h = boxes[slot].h;
            nextKeys[slot].direction = cmds[slot]->direction;
            nextKeys[slot].scale = (uint8_t)scale;
            nextKeys[slot].invert = cmds[slot]->invert;
            nextKeys[slot].valid = true;

            if (hasPrevFront && m_streamSlotKeys[slot].valid &&
                m_streamBoxes[prevFrontIdx][slot].pixelOffset == offPx &&
                memcmp(&m_streamSlotKeys[slot], &nextKeys[slot], sizeof(StreamTileCacheKey)) == 0) {
                slotCanCopy[slot] = true;
            } else {
                needSd = true;
            }
        }
    }

    auto composeSlots = [&]() {
        if (!useDualTiles) {
            for (size_t i = 0; i < (size_t)screenPixels; ++i) dstPlane[i] = kStreamTransparent;
        }
        for (int slot = 0; slot < 2; ++slot) {
            const uint16_t offPx = useDualTiles ? offsets[slot] : 0U;
            const size_t px = (size_t)boxes[slot].w * (size_t)boxes[slot].h;
            if (useDualTiles) {
                uint16_t* tileDst = dstPlane + offPx;
                if (slotCanCopy[slot]) {
                    if (px > 0U) {
                        memcpy(tileDst, m_streamPlanes[prevFrontIdx] + offPx, px * sizeof(uint16_t));
                    }
                } else {
                    for (size_t i = 0; i < px; ++i) tileDst[i] = kStreamTransparent;
                    if (px > 0U &&
                        !streamPlayerToPlane(*cmds[slot], *files[slot], paths[slot], tileDst,
                                             boxes[slot].w, boxes[slot].dstX, boxes[slot].dstY,
                                             boxes[slot].w, boxes[slot].h, visY0s[slot], visY1s[slot], scale)) {
                        nextKeys[slot].valid = false;
                    }
                }
                m_streamBoxes[backIdx][slot] = boxes[slot];
                m_streamSlotKeys[slot] = nextKeys[slot];
            } else if (px > 0U) {
                streamPlayerToPlane(*cmds[slot], *files[slot], paths[slot], dstPlane,
                                    cmd.screenW, 0, 0, cmd.screenW, cmd.screenH, visY0s[slot], visY1s[slot], scale);
            }
        }
    };

    if (needSd) {
        SdLockGuard sdGuard(pdMS_TO_TICKS(60));
        if (!sdGuard) return;
        composeSlots();
    } else {
        composeSlots();
    }

    if (!useDualTiles) {
        m_streamBoxes[backIdx][0].dstX = 0;
        m_streamBoxes[backIdx][0].dstY = 0;
        m_streamBoxes[backIdx][0].w = cmd.screenW;
        m_streamBoxes[backIdx][0].h = cmd.screenH;
        m_streamBoxes[backIdx][0].pixelOffset = 0U;
        memset(&m_streamBoxes[backIdx][1], 0, sizeof(StreamSpriteBox));
        memset(m_streamSlotKeys, 0, sizeof(m_streamSlotKeys));
    }

    if (m_fightEpoch.load(std::memory_order_acquire) == cmd.fightEpoch) {
        m_publishedStreamState.store((cmd.fightEpoch << 2U) | 2U | backIdx, std::memory_order_release);
        lastSeq = seq1;
        lastEpoch = cmd.fightEpoch;
    }
}

void FighterEngine::releaseStreamResourcesOnCore0() {
    const uint32_t prevPub = m_publishedStreamState.exchange(0U, std::memory_order_acq_rel);
    if (m_streamFileP1 || m_streamFileP2) {
        SdLockGuard sdGuard(pdMS_TO_TICKS(150));
        if (sdGuard) {
            if (m_streamFileP1) m_streamFileP1.close();
            if (m_streamFileP2) m_streamFileP2.close();
            m_streamOpenPathP1[0] = '\0';
            m_streamOpenPathP2[0] = '\0';
        }
    }
    if ((m_fightEpoch.load(std::memory_order_acquire) & 1U) == 0U || m_taskShouldExit) {
        if ((prevPub & 2U) != 0U && (m_streamPlanes[0] || m_streamPlanes[1])) {
            vTaskDelay(pdMS_TO_TICKS(2));
        }
        if (m_streamPlanes[0]) {
            free(m_streamPlanes[0]);
            m_streamPlanes[0] = nullptr;
        }
        if (m_streamPlanes[1]) {
            free(m_streamPlanes[1]);
            m_streamPlanes[1] = nullptr;
        }
        m_streamPlaneCapPixels = 0;
        m_streamPlaneW = 0;
        m_streamPlaneH = 0;
        memset(m_streamBoxes, 0, sizeof(m_streamBoxes));
        memset(m_streamSlotKeys, 0, sizeof(m_streamSlotKeys));
    }
}

void FighterEngine::loaderTaskFunc(void* param) {
    FighterEngine* self = (FighterEngine*)param;
    uint32_t lastComposedSeq = 0U;
    uint32_t lastComposedEpoch = 0U;
    if (!self->m_taskShouldExit && !self->m_rosterLoaded.load(std::memory_order_acquire)) {
        self->loadRoster();
    }
    if (!self->m_taskShouldExit &&
        self->m_rosterLoaded.load(std::memory_order_acquire) &&
        self->numAvailableFighters < 2) {
        self->isPreloading = false;
        uint32_t nextTry = millis() + 30000U;
        if (nextTry == 0U) nextTry = 1U;
        s_nextFightCooldownEndMs.store(nextTry, std::memory_order_release);
        self->m_readyForEphemeralRetire.store(true, std::memory_order_release);
    }
    while (!self->m_taskShouldExit) {
        if (!self->m_rosterLoaded.load(std::memory_order_acquire)) {
            self->loadRoster();
            if (self->m_taskShouldExit) break;
            if (self->m_rosterLoaded.load(std::memory_order_acquire) && self->numAvailableFighters < 2) {
                self->isPreloading = false;
                uint32_t nextTry = millis() + 30000U;
                if (nextTry == 0U) nextTry = 1U;
                s_nextFightCooldownEndMs.store(nextTry, std::memory_order_release);
                self->m_readyForEphemeralRetire.store(true, std::memory_order_release);
            }
        }
        if (self->isPreloading && !self->m_taskShouldExit &&
            self->numAvailableFighters >= 2 &&
            (!self->m_hasPsram ? ((self->m_fightEpoch.load(std::memory_order_acquire) & 1U) == 0U) : true)) {
            self->runBackgroundPreload();
            if (self->m_taskShouldExit) break;
        }
        const bool streamActive = !self->m_hasPsram &&
            ((self->m_fightEpoch.load(std::memory_order_acquire) & 1U) != 0U);
        const TickType_t waitTicks = streamActive ? pdMS_TO_TICKS(15) : portMAX_DELAY;
        ulTaskNotifyTake(pdTRUE, waitTicks);
        if (self->m_taskShouldExit) break;

        if (!self->m_hasPsram) {
            if (NetworkBudget::isOtaUpdateActive()) {
                self->releaseStreamResourcesOnCore0();
                self->m_readyForEphemeralRetire.store(true, std::memory_order_release);
                vTaskDelay(1);
                continue;
            }
            const uint32_t ep = self->m_fightEpoch.load(std::memory_order_acquire);
            if ((ep & 1U) != 0U) {
                self->composeStreamFrameOnCore0(lastComposedSeq, lastComposedEpoch);
                // Always yield >= 1 tick after SD composition so `IDLE0` feeds the Core 0 Task Watchdog (5s)
                // even when Core 1 walks/steps fighters every 20ms and SPI SD reads take >= 20ms.
                vTaskDelay(1);
                continue;
            }
            if (self->m_streamPlanes[0] || self->m_streamPlanes[1] || self->m_streamFileP1 || self->m_streamFileP2) {
                self->releaseStreamResourcesOnCore0();
            }
        }

        if (self->isPreloading && self->numAvailableFighters >= 2) {
            self->runBackgroundPreload();
        }
    }
    self->isPreloading = false;
    if (!self->m_hasPsram) {
        self->releaseStreamResourcesOnCore0();
    }
    while (!self->m_shutdownNotified.load(std::memory_order_acquire)) {
        vTaskDelay(1);
    }
    // Last touch of `self`: once `m_loaderStopped` is released, Core 0 lifecycle may delete `self`.
    self->m_loaderStopped.store(true, std::memory_order_release);
    vTaskDelete(NULL);
}

void FighterEngine::runBackgroundPreload() {
    if (m_taskShouldExit || (retryDelayEnd != 0U && static_cast<int32_t>(retryDelayEnd - millis()) > 0)) {
        isPreloading = false;
        return;
    }

    freeFighter(nextP1);
    freeFighter(nextP2);

    const uint32_t minFree8 = m_hasPsram ? (28U * 1024U) : 24576U;
    const uint32_t minLargest8 = m_hasPsram ? 12288U : 10240U;
    const uint32_t minFreeDma = m_hasPsram ? (16U * 1024U) : 12288U;
    static constexpr uint32_t PRELOAD_MIN_FREE_PSRAM = 1024U * 1024U; // 1 MB safety reserve

    auto hasPreloadHeadroom = [&]() -> bool {
        const size_t free8 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        const size_t largest8 = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        const size_t freeDma = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        return (free8 >= minFree8) && (largest8 >= minLargest8) && (freeDma >= minFreeDma) &&
               (!m_hasPsram || ESP.getFreePsram() >= PRELOAD_MIN_FREE_PSRAM);
    };

    if (!hasPreloadHeadroom() ||
        numAvailableFighters < 2 || (m_hasPsram && !m_roster)) {
        LOGW("FighterEngine", "Aborting background preload: insufficient 8-bit DRAM or empty roster (free8: %u, maxBlk8: %u, dma: %u, psram: %u)",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)(m_hasPsram ? ESP.getFreePsram() : 0));
        m_lastNote = "Aborting background preload: insufficient 8-bit DRAM or empty roster";
        isPreloading = false;
        retryDelayEnd = millis() + 10000U;
        return;
    }

    String dir = getFightersDir();
    char indexPath[64];
    snprintf(indexPath, sizeof(indexPath), "%s/index.txt", dir.c_str());

    auto loadAnimBySuffix = [&](FgtAnimation& anim, const char* charName, const char* fileSuffix) -> bool {
        if (m_taskShouldExit) return false;
        if (!hasPreloadHeadroom()) {
            LOGW("FighterEngine", "Preload cut short: 8-bit DRAM below floor (free8: %u, maxBlk8: %u, dma: %u)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
            m_lastNote = "Preload cut short: 8-bit DRAM below floor";
            return false;
        }
        char animPath[96];
        snprintf(animPath, sizeof(animPath), "%s/%s/%s", dir.c_str(), charName, fileSuffix);
        bool res = loadFighterAnim(anim, animPath);
        if (!m_taskShouldExit) {
            vTaskDelay(pdMS_TO_TICKS(10)); // Yield SD bus and CPU to IDLE0 / Core 1 rendering
        }
        return res;
    };

    bool matchFoundAndLoaded = false;

    // Try up to 4 distinct fighter pairings in case one fighter has missing files on SD
    for (int attempt = 0; attempt < 4 && !m_taskShouldExit; attempt++) {
        freeFighter(nextP1);
        freeFighter(nextP2);

        FighterMeta p1Meta;
        FighterMeta p2Meta;
        memset(&p1Meta, 0, sizeof(p1Meta));
        memset(&p2Meta, 0, sizeof(p2Meta));
        float bestRatio = 1.0f;

        if (!m_hasPsram) {
            if (!pickPairFromIndexOnSd(indexPath, p1Meta, p2Meta)) {
                continue;
            }
            const int rh1 = FighterStreamUtils::fighterRenderedHeight(p1Meta);
            const int rh2 = FighterStreamUtils::fighterRenderedHeight(p2Meta);
            const int minH = (rh1 < rh2) ? rh1 : rh2;
            const int maxH = (rh1 > rh2) ? rh1 : rh2;
            bestRatio = (maxH > 0) ? ((float)minH / (float)maxH) : 1.0f;
        } else {
#if AM_CAP_PSRAM_FEATURES
            int p1Idx = esp_random() % numAvailableFighters;
            p1Meta = m_roster[p1Idx];

            int h1 = FighterStreamUtils::fighterRenderedHeight(p1Meta);
            bestRatio = 0.0f;
            int bestIdx = -1;

            // Check 40 candidate opponents entirely in PSRAM (0 SD access, <5 microseconds!)
            for (int i = 0; i < 40; i++) {
                int candIdx = esp_random() % numAvailableFighters;
                if (candIdx == p1Idx) continue;
                const FighterMeta& candMeta = m_roster[candIdx];
                if (strcmp(candMeta.name, p1Meta.name) == 0) continue;

                int h2 = FighterStreamUtils::fighterRenderedHeight(candMeta);
                if (h1 > 0 && h2 > 0) {
                    float ratio = (h2 <= h1) ? ((float)h2 / (float)h1)
                                             : ((float)h1 / (float)h2);
                    if (ratio > bestRatio) {
                        bestRatio = ratio;
                        bestIdx = candIdx;
                    }
                    if (ratio >= 0.80f) {
                        break;
                    }
                }
            }

            if (bestIdx < 0) {
                LOGW("FighterEngine", "Preload attempt [%d/4]: no suitable opponent found for %s", attempt + 1, p1Meta.name);
                m_lastNote = "Preload attempt [";
                continue;
            }
            p2Meta = m_roster[bestIdx];
#endif
        }

        auto loadPlayerAnims = [&](FighterPlayer& dst, const FighterMeta& meta) -> bool {
            dst.name = meta.name;
            dst.height = meta.height;
            dst.ground_y = meta.ground_y;
            dst.head_y = meta.head_y;
            dst.origin_x = meta.origin_x;
            dst.width_px = meta.width_px;

            if (!loadAnimBySuffix(dst.animWalk, meta.name, "walk.fgt")) {
                LOGW("FighterEngine", "Preload cut short: failed walk for %s (attempt %d/4)", meta.name, attempt + 1);
                m_lastNote = "Preload cut short: failed walk for";
                return false;
            }
            loadAnimBySuffix(dst.animStand, meta.name, "stand.fgt");
            if (!loadAnimBySuffix(dst.animAttack, meta.name, "attack.fgt")) {
                LOGW("FighterEngine", "Preload cut short: failed attack for %s (attempt %d/4)", meta.name, attempt + 1);
                m_lastNote = "Preload cut short: failed attack for";
                return false;
            }
            if (!loadAnimBySuffix(dst.animHit, meta.name, "hit.fgt")) {
                LOGW("FighterEngine", "Preload cut short: failed hit for %s (attempt %d/4)", meta.name, attempt + 1);
                m_lastNote = "Preload cut short: failed hit for";
                return false;
            }
            if (!loadAnimBySuffix(dst.animWin, meta.name, "win.fgt")) {
                LOGW("FighterEngine", "Preload cut short: failed win for %s (attempt %d/4)", meta.name, attempt + 1);
                m_lastNote = "Preload cut short: failed win for";
                return false;
            }
            int order[3] = {1, 2, 3};
            for (int i = 0; i < 3; i++) { int r = esp_random() % 3; int tmp = order[i]; order[i] = order[r]; order[r] = tmp; }
            char slotFile[16];
            for (int i = 0; i < 3; i++) {
                snprintf(slotFile, sizeof(slotFile), "special%d.fgt", order[i]);
                if (loadAnimBySuffix(dst.animSpecial, meta.name, slotFile)) break;
            }
            for (int i = 0; i < 3; i++) {
                snprintf(slotFile, sizeof(slotFile), "super%d.fgt", order[i]);
                if (loadAnimBySuffix(dst.animSuper, meta.name, slotFile)) break;
            }
            loadAnimBySuffix(dst.animFall, meta.name, "fall.fgt");
            return true;
        };

        int h1 = FighterStreamUtils::fighterRenderedHeight(p1Meta);
        int h2 = FighterStreamUtils::fighterRenderedHeight(p2Meta);
        LOGI("FighterEngine", "Preload candidate [%d/4]: P1 [%s] (H:%d) vs P2 [%s] (H:%d, ratio: %.2f)",
             attempt + 1, p1Meta.name, h1, p2Meta.name, h2, bestRatio);

        if (!loadPlayerAnims(nextP1, p1Meta)) continue;
        if (!loadPlayerAnims(nextP2, p2Meta)) continue;

        if (m_taskShouldExit) {
            freeFighter(nextP1);
            freeFighter(nextP2);
            break;
        }
        computeStandBounds(nextP1);
        if (!m_taskShouldExit) {
            computeStandBounds(nextP2);
        }
        if (m_taskShouldExit) {
            freeFighter(nextP1);
            freeFighter(nextP2);
            break;
        }
        isNextReady.store(true, std::memory_order_release);
        LOGI("FighterEngine", "Background preload completed on Core 0: %s (front:%d, back:%d) vs %s (front:%d, back:%d)",
             nextP1.name.c_str(), nextP1.frontExtent, nextP1.backExtent,
             nextP2.name.c_str(), nextP2.frontExtent, nextP2.backExtent);
        matchFoundAndLoaded = true;
        break;
    }

    if (!matchFoundAndLoaded) {
        if (!m_taskShouldExit) {
            LOGW("FighterEngine", "Preload exhausted all 4 pairing attempts (missing animations on SD). Retrying in 10s...");
            if (!m_lastNote) {
                m_lastNote = "Preload exhausted all 4 pairing attempts";
            }
            uint32_t nextTry = millis() + 10000U;
            if (nextTry == 0U) nextTry = 1U;
            retryDelayEnd = nextTry;
            s_nextFightCooldownEndMs.store(nextTry, std::memory_order_release);
            m_readyForEphemeralRetire.store(true, std::memory_order_release);
        }
        freeFighter(nextP1);
        freeFighter(nextP2);
    }

    isPreloading = false;
}

void FighterEngine::computeStandBounds(FighterPlayer& p) {
    if (m_taskShouldExit) return;
    int h = p.height > 0 ? p.height : 32;
    p.frontExtent = max(6, (h * 35) / 100);
    p.backExtent = max(6, (h * 25) / 100);

    const FgtAnimation& anim = p.animStand.loaded ? p.animStand : p.animWalk;
    if (!anim.loaded || anim.width == 0 || anim.height == 0) return;

#if AM_CAP_PSRAM_FEATURES
    if (anim.psramBuffer) {
        int minX = anim.width;
        int maxX = -1;
        const uint8_t* ptr = anim.psramBuffer;
        for (int y = 0; y < anim.height; y++) {
            for (int x = 0; x < anim.width; x++) {
                uint16_t color = ptr[0] | (ptr[1] << 8);
                ptr += 2;
                if (color != anim.transparentColor) {
                    if (x < minX) minX = x;
                    if (x > maxX) maxX = x;
                }
            }
        }
        if (maxX >= minX) {
            p.frontExtent = max(4, maxX - p.origin_x);
            p.backExtent = max(4, p.origin_x - minX);
        }
        return;
    }
#endif
    if (anim.filepath[0] != '\0' && !m_taskShouldExit) {
        SdLockGuard guard(pdMS_TO_TICKS(100));
        if (guard && !m_taskShouldExit) {
            FsFile f = sd.open(anim.filepath, FILE_OPEN_READ);
            if (f) {
                f.seek(anim.pixelsOffset);
                int minX = anim.width;
                int maxX = -1;
                uint8_t lineBuf[256];
                for (int y = 0; y < anim.height && !m_taskShouldExit; y++) {
                    const int rowBytes = (int)(anim.width * 2);
                    int rem = rowBytes;
                    int colBase = 0;
                    while (rem > 0 && !m_taskShouldExit) {
                        const int toRead = min((int)sizeof(lineBuf), rem);
                        const int n = f.read(lineBuf, toRead);
                        if (n <= 0) { rem = 0; break; }
                        for (int x = 0; x < n / 2; x++) {
                            const uint16_t color = (uint16_t)lineBuf[x * 2] | ((uint16_t)lineBuf[x * 2 + 1] << 8);
                            if (color != anim.transparentColor) {
                                const int gx = colBase + x;
                                if (gx < minX) minX = gx;
                                if (gx > maxX) maxX = gx;
                            }
                        }
                        colBase += n / 2;
                        rem -= n;
                    }
                }
                f.close();
                if (maxX >= minX) {
                    p.frontExtent = max(4, maxX - p.origin_x);
                    p.backExtent = max(4, p.origin_x - minX);
                }
            }
        }
        if (!m_taskShouldExit) {
            vTaskDelay(1);
        }
    }
}

static void movePlayer(FighterPlayer& dest, FighterPlayer& src) {
    dest.name = src.name;
    dest.height = src.height;
    dest.ground_y = src.ground_y;
    dest.head_y = src.head_y;
    dest.origin_x = src.origin_x;
    dest.width_px = src.width_px;
    dest.frontExtent = src.frontExtent;
    dest.backExtent = src.backExtent;
    dest.animStand = src.animStand;
    dest.animWalk = src.animWalk;
    dest.animAttack = src.animAttack;
    dest.animHit = src.animHit;
    dest.animWin = src.animWin;
    dest.animSpecial = src.animSpecial;
    dest.animSuper = src.animSuper;
    dest.animFall = src.animFall;
    dest.state = src.state;
    dest.x = src.x;
    dest.y = src.y;
    dest.direction = src.direction;
    dest.currentFrame = src.currentFrame;
    dest.lastFrameTime = src.lastFrameTime;
    dest.hasHit = src.hasHit;
    dest.isDead = src.isDead;

    src.animStand = FgtAnimation();
    src.animWalk = FgtAnimation();
    src.animAttack = FgtAnimation();
    src.animHit = FgtAnimation();
    src.animWin = FgtAnimation();
    src.animSpecial = FgtAnimation();
    src.animSuper = FgtAnimation();
    src.animFall = FgtAnimation();
}

struct FighterGeometry {
    Rect arena;
    Rect hud;
    int16_t groundY;
    int16_t p1SpawnX;
    int16_t p2SpawnX;
    int scale;
    bool isTate;
};

class FighterGeometryAdapter {
public:
    static FighterGeometry calculate(const DisplayGeometry& geometry, bool is32pxDir,
                                     int p1HeadY, int p1GroundY, int p1Width,
                                     int p2HeadY, int p2GroundY, int p2Width) {
        FighterGeometry fg;
        int screenW = geometry.width;
        int screenH = geometry.height;
        fg.isTate = (geometry.layoutClass == LayoutClass::PORTRAIT || geometry.layoutClass == LayoutClass::TALL);

        fg.scale = 1;
        if (!fg.isTate && screenH >= 64 && is32pxDir) {
            fg.scale = screenH / 32;
        } else if (fg.isTate && screenW >= 96 && is32pxDir) {
            fg.scale = screenW / 64;
        }
        if (fg.scale < 1) fg.scale = 1;

        fg.arena = Rect{ 0, 0, (uint16_t)screenW, (uint16_t)screenH };
        fg.hud = Rect{ 0, 0, (uint16_t)screenW, (uint16_t)(fg.isTate ? 14 : 6) };

        if (fg.isTate) {
            fg.groundY = screenH - 1;
            fg.p1SpawnX = -(p1Width * fg.scale);
            fg.p2SpawnX = screenW;
        } else {
            // Both fighters share a single ground line. That line is derived from the
            // TALLEST of the two sprites so that its head always lands just below the
            // top edge of the panel; the shorter fighter then simply stands on the same
            // line, lower down. Anchoring on P1 only (the historical behaviour) pushed
            // P2's head off the top whenever P2 was the taller sprite.
            //
            // Sprite height above the ground line is (ground_y - head_y); this is the
            // exact metric used when drawing, so it is the only safe one to use here.
            int h1 = p1GroundY - p1HeadY;
            int h2 = p2GroundY - p2HeadY;
            int tallest = (h1 > h2) ? h1 : h2;
            if (tallest < 0) tallest = 0;

            // Exactly one pixel of clearance above the tallest head, at any scale.
            // groundY is expressed in SCREEN pixels here, just like the TATE branch.
            //
            // The resulting ground line is deliberately NOT clamped to the panel
            // height: when the sprites are taller than the display, the feet must fall
            // below the bottom edge so the overflow is cropped at the legs. Clamping it
            // to the bottom of the panel would crop the heads instead, which is never
            // acceptable.
            fg.groundY = (int16_t)(1 + tallest * fg.scale);

            fg.p1SpawnX = -(p1Width * fg.scale);
            fg.p2SpawnX = screenW;
        }
        return fg;
    }
};

void FighterEngine::onDisplayGeometryChanged(const DisplayGeometry& geometry) {
    if (!active) return;
    int targetHeight = (geometry.height <= 32) ? 32 : (m_hasPsram ? 64 : 32);
    if (cachedScaleClass != targetHeight) {
        cachedFightersDir = "";
    }
    bool is32 = getFightersDir().endsWith("32");
    FighterGeometry fg = FighterGeometryAdapter::calculate(geometry, is32,
                                                           p1.head_y, p1.ground_y, p1.width_px,
                                                           p2.head_y, p2.ground_y, p2.width_px);
    // Symmetric placement: both fighters are anchored by their feet on the shared
    // ground line, which the adapter already sized for the tallest of the two.
    // groundY is in screen pixels in both orientations.
    p1.y = fg.groundY - (p1.ground_y * fg.scale);
    p2.y = fg.groundY - (p2.ground_y * fg.scale);
    if (!m_hasPsram) {
        publishStreamComposeCmd(true);
    }
}

void FighterEngine::startFight() {
    if (m_taskShouldExit || m_readyForEphemeralRetire.load(std::memory_order_acquire)) return;
    if (retryDelayEnd != 0U && static_cast<int32_t>(retryDelayEnd - millis()) > 0) return;
    if (m_rosterLoaded.load(std::memory_order_acquire) && numAvailableFighters < 2) return;
    
    if (isNextReady.load(std::memory_order_acquire)) {
        endFightEpochOnCore1();

        movePlayer(p1, nextP1);
        movePlayer(p2, nextP2);
        isNextReady.store(false, std::memory_order_release);

        loadDir = getFightersDir();
        int screenW = matrix ? matrix->width() : 128;
        int screenH = matrix ? matrix->height() : 32;

        DisplayGeometry geom;
        geom.width = screenW;
        geom.height = screenH;
        geom.layoutClass = DisplayGeometry::classify(screenW, screenH);

        bool is32 = loadDir.endsWith("32");
        FighterGeometry fg = FighterGeometryAdapter::calculate(geom, is32,
                                                               p1.head_y, p1.ground_y, p1.width_px,
                                                               p2.head_y, p2.ground_y, p2.width_px);

        // Feet of both fighters land on the same ground line, sized for the tallest
        // sprite so neither head can escape the top of the panel. groundY is in
        // screen pixels in both orientations.
        p1.direction = 1;
        p1.x = fg.p1SpawnX;
        p1.y = fg.groundY - (p1.ground_y * fg.scale);

        p2.direction = -1;
        p2.x = fg.p2SpawnX;
        p2.y = fg.groundY - (p2.ground_y * fg.scale);
        
        setPlayerState(p1, FIGHTER_WALK);
        setPlayerState(p2, FIGHTER_WALK);
        p1.hasHit = false; p2.hasHit = false; p1.isDead = false; p2.isDead = false;
        fightStartTime = millis(); fightEndTime = 0; faceoffStartTime = 0; lastMoveTime = millis();

        if (!m_hasPsram) {
            uint32_t curEp = m_fightEpoch.load(std::memory_order_relaxed);
            uint32_t nextOddEp = (curEp & 1U) ? (curEp + 2U) : (curEp + 1U);
            if (nextOddEp == 0U) nextOddEp = 1U;
            m_publishedStreamState.store(0U, std::memory_order_release);
            m_fightEpoch.store(nextOddEp, std::memory_order_release);
            LOGI("System", "Fighter overlay match: %s vs %s (%dx%d)",
                 p1.name.c_str(), p2.name.c_str(), screenW, screenH);
        } else {
            LOGI("FighterEngine", "🥊 Match -> [P1: %s] (H:%d) vs [P2: %s] (H:%d) [%dx%d %s]", 
                 p1.name.c_str(), p1.height, p2.name.c_str(), p2.height, screenW, screenH, fg.isTate ? "TATE" : "LANDSCAPE");
        }
        active = true;
        if (!m_hasPsram) {
            publishStreamComposeCmd(true);
        }
    } else {
        // Not ready yet (e.g. at boot): trigger preload
        triggerBackgroundPreload();
    }
}

void FighterEngine::stop() {
    active = false;
    endFightEpochOnCore1();
    if (!loaderTaskHandle || m_loaderStopped.load(std::memory_order_acquire)) {
        releaseStreamResourcesOnCore0();
    }
    freeFighter(p1);
    freeFighter(p2);
}

void FighterEngine::setPlayerState(FighterPlayer& p, FighterState newState) {
    p.state = newState;
    p.currentFrame = 0;
    p.lastFrameTime = millis();
    
    // Reset frame cache for all animations when changing state so new frames are freshly read
    p.animStand.cachedFrameIndex = -1;
    p.animWalk.cachedFrameIndex = -1;
    p.animAttack.cachedFrameIndex = -1;
    p.animHit.cachedFrameIndex = -1;
    p.animWin.cachedFrameIndex = -1;
    p.animSpecial.cachedFrameIndex = -1;
    p.animSuper.cachedFrameIndex = -1;
    p.animFall.cachedFrameIndex = -1;
}

bool FighterEngine::loop() {
    if (m_readyForEphemeralRetire.load(std::memory_order_acquire)) {
        active = false;
        return true;
    }
    const uint32_t nowEarly = millis();
    extern ConfigLoader config;
    uint32_t speed = 100;
    uint32_t intervalMs = 60000U;
    {
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        uint32_t cfgSpeed = guard.get().system.idle_fighter_speed;
        if (cfgSpeed >= 25 && cfgSpeed <= 200) speed = cfgSpeed;
        int cfgIntervalSec = guard.get().system.idle_fighter_interval;
        if (cfgIntervalSec < 1) cfgIntervalSec = 1;
        intervalMs = static_cast<uint32_t>(cfgIntervalSec) * 1000U;
    }
    if (retryDelayEnd != 0U) {
        if (static_cast<int32_t>(retryDelayEnd - nowEarly) > static_cast<int32_t>(intervalMs)) {
            uint32_t clamped = nowEarly + intervalMs;
            if (clamped == 0U) clamped = 1U;
            retryDelayEnd = clamped;
            s_nextFightCooldownEndMs.store(clamped, std::memory_order_release);
        }
        if (static_cast<int32_t>(retryDelayEnd - nowEarly) > 0) return true;
    }
    
    if (millis() < hitStopUntilMillis) return true;
    
    if (!active) {
        startFight();
        if (!active) return true;
    } else if (!m_hasPsram && (m_fightEpoch.load(std::memory_order_acquire) & 1U) == 0U) {
        active = false;
        return true;
    }
    
    uint32_t now = millis();
    
    // Update frames
    FgtAnimation* anim1 = nullptr;
    if (p1.state == FIGHTER_STAND) anim1 = p1.animStand.loaded ? &p1.animStand : &p1.animWalk;
    else if (p1.state == FIGHTER_WALK) anim1 = &p1.animWalk;
    else if (p1.state == FIGHTER_ATTACK) anim1 = &p1.animAttack;
    else if (p1.state == FIGHTER_HIT) anim1 = &p1.animHit;
    else if (p1.state == FIGHTER_WIN) anim1 = &p1.animWin;
    else if (p1.state == FIGHTER_SPECIAL) anim1 = &p1.animSpecial;
    else if (p1.state == FIGHTER_SUPER) anim1 = &p1.animSuper;
    else if (p1.state == FIGHTER_FALL) anim1 = &p1.animFall;
    
    if (anim1 && anim1->loaded && anim1->frameDelays && (p1.currentFrame < anim1->numFrames)) {
        uint32_t delay = (anim1->frameDelays[p1.currentFrame] * 100) / speed;
        if (p1.state != FIGHTER_STAND && p1.state != FIGHTER_WIN) {
            delay = (delay * 3) / 4; // faster combat animation
            uint32_t maxCombat = (70 * 100) / speed;
            if (delay > maxCombat) delay = maxCombat;
        }
        uint32_t minDelay = (25 * 100) / speed;
        if (delay < minDelay) delay = minDelay;
        if (now - p1.lastFrameTime >= delay) {
            p1.currentFrame++;
            p1.lastFrameTime = now;
            if (p1.currentFrame >= anim1->numFrames) {
                if (p1.state == FIGHTER_WALK || p1.state == FIGHTER_STAND) p1.currentFrame = 0; // Loop walk & stand
                else if (p1.state == FIGHTER_ATTACK || p1.state == FIGHTER_SPECIAL || p1.state == FIGHTER_SUPER) setPlayerState(p1, FIGHTER_WIN);
                else if (p1.state == FIGHTER_HIT || p1.state == FIGHTER_FALL) { p1.currentFrame = anim1->numFrames - 1; p1.isDead = true; } // Stay on last hit frame
                else if (p1.state == FIGHTER_WIN) { p1.currentFrame = anim1->numFrames - 1; } // Stay on last win frame
            }
        }
    }
    
    FgtAnimation* anim2 = nullptr;
    if (p2.state == FIGHTER_STAND) anim2 = p2.animStand.loaded ? &p2.animStand : &p2.animWalk;
    else if (p2.state == FIGHTER_WALK) anim2 = &p2.animWalk;
    else if (p2.state == FIGHTER_ATTACK) anim2 = &p2.animAttack;
    else if (p2.state == FIGHTER_HIT) anim2 = &p2.animHit;
    else if (p2.state == FIGHTER_WIN) anim2 = &p2.animWin;
    else if (p2.state == FIGHTER_SPECIAL) anim2 = &p2.animSpecial;
    else if (p2.state == FIGHTER_SUPER) anim2 = &p2.animSuper;
    else if (p2.state == FIGHTER_FALL) anim2 = &p2.animFall;
    
    if (anim2 && anim2->loaded && anim2->frameDelays && (p2.currentFrame < anim2->numFrames)) {
        uint32_t delay = (anim2->frameDelays[p2.currentFrame] * 100) / speed;
        if (p2.state != FIGHTER_STAND && p2.state != FIGHTER_WIN) {
            delay = (delay * 3) / 4; // faster combat animation
            uint32_t maxCombat = (70 * 100) / speed;
            if (delay > maxCombat) delay = maxCombat;
        }
        uint32_t minDelay = (25 * 100) / speed;
        if (delay < minDelay) delay = minDelay;
        if (now - p2.lastFrameTime >= delay) {
            p2.currentFrame++;
            p2.lastFrameTime = now;
            if (p2.currentFrame >= anim2->numFrames) {
                if (p2.state == FIGHTER_WALK || p2.state == FIGHTER_STAND) p2.currentFrame = 0; // Loop walk & stand
                else if (p2.state == FIGHTER_ATTACK || p2.state == FIGHTER_SPECIAL || p2.state == FIGHTER_SUPER) setPlayerState(p2, FIGHTER_WIN);
                else if (p2.state == FIGHTER_HIT || p2.state == FIGHTER_FALL) { p2.currentFrame = anim2->numFrames - 1; p2.isDead = true; } // Stay on last hit frame
                else if (p2.state == FIGHTER_WIN) { p2.currentFrame = anim2->numFrames - 1; } // Stay on last win frame
            }
        }
    }
    
    // Combat Logic (Approach & Engagement)
    if ((p1.state == FIGHTER_WALK || p1.state == FIGHTER_STAND) && 
        (p2.state == FIGHTER_WALK || p2.state == FIGHTER_STAND) && 
        !p1.isDead && !p2.isDead) {

        int screenW = matrix ? matrix->width() : 128;
        int screenH = matrix ? matrix->height() : 32;
        bool isTate = (screenW < 48 || screenH > (screenW * 3) / 2);
        int scale = 1;
        if (!isTate && screenH >= 64 && loadDir.endsWith("32")) {
            scale = screenH / 32;
        } else if (isTate && screenW >= 96 && loadDir.endsWith("32")) {
            scale = screenW / 64;
        }

        // Combat engagement spacing:
        // Gap is the space in pixels between the closest front pixels of the two combatants.
        // In Tate (vertical): compact gap (2px) to guarantee zero overlap on narrow screens.
        // In Landscape (horizontal): natural faceoff gap (4px).
        int gap = isTate ? 2 : ((screenW >= 128) ? 4 : 3);
        gap = max(1, gap * scale);

        // Distance between spines so their front body hulls meet with exactly `gap` between them:
        int engage_dist = (p1.frontExtent + p2.frontExtent) * scale + gap;
        int centerX = screenW / 2;

        int p1OriginOffset = p1.origin_x * scale;
        int p2OriginOffset = (max(1, p2.width_px) - 1 - p2.origin_x) * scale;
        int p1_target_x = centerX - (engage_dist / 2) - p1OriginOffset;
        int p2_target_x = centerX + (engage_dist / 2) - p2OriginOffset;

        // Move towards center target
        uint32_t stepInterval = (20 * 100) / speed;
        if (stepInterval < 5) stepInterval = 5;
        uint32_t elapsed = now - lastMoveTime;
        if (elapsed >= stepInterval) {
            int steps = (elapsed / stepInterval);
            lastMoveTime += steps * stepInterval;

            for (int s = 0; s < steps; s++) {
                if (p1.x < p1_target_x) {
                    p1.x += max(1, scale);
                    if (p1.x > p1_target_x) p1.x = p1_target_x;
                }
                if (p2.x > p2_target_x) {
                    p2.x -= max(1, scale);
                    if (p2.x < p2_target_x) p2.x = p2_target_x;
                }
            }
        }

        // Switch to standing idle stance when reached center target
        if (p1.x >= p1_target_x && p1.state == FIGHTER_WALK) {
            setPlayerState(p1, FIGHTER_STAND);
        }
        if (p2.x <= p2_target_x && p2.state == FIGHTER_WALK) {
            setPlayerState(p2, FIGHTER_STAND);
        }

        // Check if both combatants are ready at center target
        bool p1Ready = (p1.x >= p1_target_x);
        bool p2Ready = (p2.x <= p2_target_x);

        if (p1Ready && p2Ready) {
            if (faceoffStartTime == 0) {
                faceoffStartTime = now;
            }

            uint32_t faceoffDuration = (350 * 100) / speed;
            if (now - faceoffStartTime >= faceoffDuration) {
                // Fight! Random winner
                FighterPlayer* attacker = ((esp_random() % 2) == 0) ? &p1 : &p2;
                FighterPlayer* target = (attacker == &p1) ? &p2 : &p1;

                FighterState atkState = FIGHTER_ATTACK;
                FighterState tgtState = FIGHTER_HIT;
                bool isHeavy = false;

                int rnd = esp_random() % 100;
                if (attacker->animSuper.loaded && rnd < 50) {
                    atkState = FIGHTER_SUPER;
                    tgtState = target->animFall.loaded ? FIGHTER_FALL : FIGHTER_HIT;
                    isHeavy = true;
                } else if (attacker->animSpecial.loaded && rnd < 80) {
                    atkState = FIGHTER_SPECIAL;
                    tgtState = target->animFall.loaded ? FIGHTER_FALL : FIGHTER_HIT;
                    isHeavy = true;
                }

                setPlayerState(*attacker, atkState);
                setPlayerState(*target, tgtState);

                if (isHeavy) {
                    hitStopUntilMillis = millis() + 60;
                    shakeRemainingFrames = 6;
                }
            }
        }
    }
    
    // Dynamic Movement during special/super/fall
    int scale = (matrix && matrix->height() >= 64 && loadDir.endsWith("32")) ? (matrix->height() / 32) : 1;
    int moveAmt = 2 * scale;
    if (p1.state == FIGHTER_SPECIAL || p1.state == FIGHTER_SUPER) p1.x += p1.direction * moveAmt;
    if (p1.state == FIGHTER_FALL) p1.x -= p1.direction * moveAmt;
    if (p2.state == FIGHTER_SPECIAL || p2.state == FIGHTER_SUPER) p2.x += p2.direction * moveAmt;
    if (p2.state == FIGHTER_FALL) p2.x -= p2.direction * moveAmt;
    
    // End sequence
    if (fightEndTime == 0 && (p1.isDead || p2.isDead)) {
        fightEndTime = now;
    }
    
    if (fightEndTime > 0 && now - fightEndTime > 1200) {
        active = false;
        endFightEpochOnCore1();
        uint32_t nextEnd = now + intervalMs;
        if (nextEnd == 0U) nextEnd = 1U;
        retryDelayEnd = nextEnd;
        s_nextFightCooldownEndMs.store(nextEnd, std::memory_order_release);
        m_readyForEphemeralRetire.store(true, std::memory_order_release);
        return true;
    }

    if (!m_hasPsram) {
        publishStreamComposeCmd(false);
    }
    return true;
}

void FighterEngine::drawPlayer(FighterPlayer& p, int offsetY) {
#if AM_CAP_PSRAM_FEATURES
    FgtAnimation* anim = nullptr;
    if (p.state == FIGHTER_STAND) anim = p.animStand.loaded ? &p.animStand : &p.animWalk;
    else if (p.state == FIGHTER_WALK) anim = &p.animWalk;
    else if (p.state == FIGHTER_ATTACK) anim = &p.animAttack;
    else if (p.state == FIGHTER_HIT) anim = &p.animHit;
    else if (p.state == FIGHTER_WIN) anim = &p.animWin;
    else if (p.state == FIGHTER_SPECIAL) anim = &p.animSpecial;
    else if (p.state == FIGHTER_SUPER) anim = &p.animSuper;
    else if (p.state == FIGHTER_FALL) anim = &p.animFall;
    
    if (!anim || !anim->loaded || !anim->psramBuffer) return;
    
    if (p.currentFrame >= anim->numFrames) return;
    
    int frameSize = anim->width * anim->height * 2;
    uint8_t* ptr = nullptr;
    
    if ((size_t)(p.currentFrame + 1) * (size_t)frameSize <= anim->totalPixelsSize) {
        ptr = anim->psramBuffer + (p.currentFrame * frameSize);
    }
    
    if (!ptr) return;
    
    bool invert = (p.state == FIGHTER_SUPER && p.currentFrame < 2);
    
    int screenW = matrix ? matrix->width() : 128;
    int screenH = matrix ? matrix->height() : 32;
    bool isTate = (screenW < 48 || screenH > (screenW * 3) / 2);
    int scale = 1;
    if (!isTate && screenH >= 64 && loadDir.endsWith("32")) {
        scale = screenH / 32;
    } else if (isTate && screenW >= 96 && loadDir.endsWith("32")) {
        scale = screenW / 64;
    }
    
    for (int y = 0; y < anim->height; y++) {
        for (int x = 0; x < anim->width; x++) {
            uint16_t color = ptr[0] | (ptr[1] << 8);
            ptr += 2;
            
            if (color != anim->transparentColor) {
                if (invert) color = ~color;
                
                int drawX = p.x + (x * scale);
                // Flip horizontally if facing left
                if (p.direction == -1) {
                    drawX = p.x + ((anim->width - 1 - x) * scale);
                }
                
                int drawY = p.y + (y * scale) + offsetY;
                
                for (int dy = 0; dy < scale; dy++) {
                    for (int dx = 0; dx < scale; dx++) {
                        if (drawX + dx >= 0 && drawX + dx < matrix->width() && drawY + dy >= 0 && drawY + dy < matrix->height()) {
                            matrix->drawPixel(drawX + dx, drawY + dy, color);
                        }
                    }
                }
            }
        }
    }
#else
    (void)p;
    (void)offsetY;
#endif
}

void FighterEngine::draw() {
    if (!active || !matrix) return;

    int screenW = matrix->width();
    int screenH = matrix->height();
    bool isTateMode = (screenH > (screenW * 3) / 2 || screenW < 48);

    int globalOffsetY = 0;
    if (shakeRemainingFrames > 0) {
        globalOffsetY = random(-2, 3);
        shakeRemainingFrames--;
    }

    if (m_hasPsram) {
        // Draw the dead player first (background), then the winner (foreground)
        if (p1.state == FIGHTER_HIT || p1.state == FIGHTER_FALL || p1.isDead) {
            drawPlayer(p1, globalOffsetY);
            drawPlayer(p2, globalOffsetY);
        } else {
            drawPlayer(p2, globalOffsetY);
            drawPlayer(p1, globalOffsetY);
        }
    } else {
        const uint32_t curEp = m_fightEpoch.load(std::memory_order_acquire);
        const uint32_t pub = m_publishedStreamState.load(std::memory_order_acquire);
        if ((curEp & 1U) == 0U || (pub & 2U) == 0U || (pub >> 2U) != curEp) {
            return;
        }
        const uint32_t frontIdx = pub & 1U;
        const uint16_t* plane = m_streamPlanes[frontIdx];
        if (!plane || m_streamPlaneW != (uint16_t)screenW || m_streamPlaneH != (uint16_t)screenH) {
            return;
        }
        for (int slot = 0; slot < 2; ++slot) {
            const StreamSpriteBox& box = m_streamBoxes[frontIdx][slot];
            if (box.w == 0U || box.h == 0U) continue;
            const uint32_t endPx = (uint32_t)box.pixelOffset + (uint32_t)box.w * (uint32_t)box.h;
            if (endPx > m_streamPlaneCapPixels) continue;
            const uint16_t* tileBase = plane + box.pixelOffset;
            for (int ly = 0; ly < (int)box.h; ++ly) {
                const int dstY = (int)box.dstY + ly + globalOffsetY;
                if (dstY < 0 || dstY >= screenH) continue;
                const uint16_t* row = tileBase + (size_t)ly * (size_t)box.w;
                for (int lx = 0; lx < (int)box.w; ++lx) {
                    const uint16_t c = row[lx];
                    if (c != kStreamTransparent) {
                        const int dstX = (int)box.dstX + lx;
                        if (dstX >= 0 && dstX < screenW) {
                            matrix->drawPixel(dstX, dstY, c);
                        }
                    }
                }
            }
        }
    }

    // Responsive Arcade HUD in Tate mode (only 64x256+) / Large horizontal screens
    bool showHud = isTateMode ? (screenW >= 64) : (screenH >= 32);
    if (showHud) {
        bool showTags = (isTateMode && screenW >= 64 && screenH >= 200) || (!isTateMode && screenH >= 64);
        int barW = min(20, (screenW - 16) / 2);
        if (barW > 2) {
            // Player 1 Health Bar (Left)
            uint16_t p1Color = (p1.isDead) ? rgb565(180, 20, 20) : rgb565(30, 220, 60);
            matrix->drawRect(2, 2, barW, 4, rgb565(50, 50, 60));
            matrix->fillRect(3, 3, p1.isDead ? 1 : (barW - 2), 2, p1Color);

            // VS Badge in Center
            int vsX = (screenW / 2) - 1;
            matrix->drawPixel(vsX, 3, rgb565(255, 60, 60));
            matrix->drawPixel(vsX + 1, 3, rgb565(255, 60, 60));
            matrix->drawPixel(vsX, 4, rgb565(255, 220, 0));
            matrix->drawPixel(vsX + 1, 4, rgb565(255, 220, 0));

            // Player 2 Health Bar (Right)
            uint16_t p2Color = (p2.isDead) ? rgb565(180, 20, 20) : rgb565(30, 220, 60);
            int p2BarX = screenW - 2 - barW;
            matrix->drawRect(p2BarX, 2, barW, 4, rgb565(50, 50, 60));
            matrix->fillRect(p2BarX + 1, 3, p2.isDead ? 1 : (barW - 2), 2, p2Color);
        }

        // On ultra-tall screens (64x256), draw MUGEN arcade banner under health bars
        if (showTags) {
            matrix->setFont(nullptr);
            matrix->setTextSize(1);
            matrix->setTextColor(rgb565(255, 215, 0));
            char p1Tag[4] = {0, 0, 0, 0};
            const char* p1Raw = p1.name.c_str();
            int p1Len = 0;
            for (; p1Len < 3 && p1Raw[p1Len] != '\0'; ++p1Len) {
                p1Tag[p1Len] = (char)toupper((unsigned char)p1Raw[p1Len]);
            }
            matrix->setCursor(2, 8);
            matrix->print(p1Tag);

            matrix->setTextColor(rgb565(0, 200, 255));
            char p2Tag[4] = {0, 0, 0, 0};
            const char* p2Raw = p2.name.c_str();
            int p2Len = 0;
            for (; p2Len < 3 && p2Raw[p2Len] != '\0'; ++p2Len) {
                p2Tag[p2Len] = (char)toupper((unsigned char)p2Raw[p2Len]);
            }
            int p2TagX = max(2, screenW - (p2Len * 6) - 2);
            matrix->setCursor(p2TagX, 8);
            matrix->print(p2Tag);
        }
    }
}


std::atomic<FighterEngine*> FighterEngine::s_lastInstance{nullptr};
std::atomic<uint32_t> FighterEngine::s_nextFightCooldownEndMs{0U};

String FighterEngine::debugStatusJson() {
    FighterEngine* f = s_lastInstance.load(std::memory_order_acquire);
    String j = "{";
    if (!f) { j += "\"instantiated\":false}"; return j; }
    uint32_t now = millis();
    j += "\"instantiated\":true";
    j += ",\"dir\":\"" + f->cachedFightersDir + "\"";
    j += ",\"roster_count\":" + String(f->numAvailableFighters);
    j += ",\"has_roster\":" + String(f->m_roster ? "true" : "false");
    j += ",\"has_psram\":" + String(f->m_hasPsram ? "true" : "false");
    j += ",\"active\":" + String(f->active ? "true" : "false");
    j += ",\"loader_task\":" + String(f->loaderTaskHandle ? "true" : "false");
    j += ",\"preloading\":" + String(f->isPreloading ? "true" : "false");
    j += ",\"next_ready\":" + String(f->isNextReady.load() ? "true" : "false");
    j += ",\"stream_ready\":" + String(((f->m_publishedStreamState.load() & 2U) != 0U) ? "true" : "false");
    j += ",\"retry_in_ms\":" + String((int32_t)(f->retryDelayEnd - now) > 0 ? (int32_t)(f->retryDelayEnd - now) : 0);
    j += ",\"p1\":\"" + f->p1.name + "\",\"p2\":\"" + f->p2.name + "\"";
    j += ",\"next_p1\":\"" + f->nextP1.name + "\",\"next_p2\":\"" + f->nextP2.name + "\"";
    j += ",\"free_heap\":" + String(ESP.getFreeHeap());
    j += ",\"free_dma\":" + String((uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    j += ",\"free_psram\":" + String(f->m_hasPsram ? ESP.getFreePsram() : 0);
    const char* note = f->m_lastNote ? f->m_lastNote : "";
    j += ",\"last_note\":\"";
    j += note;
    j += "\"}";
    return j;
}
