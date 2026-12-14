#include "GifEngine.h"
#include "../core/drawing/IDrawingSurface.h"
#include "../core/drawing/MarqueeFitGeometry.h"
#if defined(HARDWARE_PROFILE_ESP32_DEV)
#include "../core/drawing/LitePngDecoder.h"
#endif
#include "../hal/BoardProfile.h"
#include "../core/SpiRamJsonDocument.h"
#include "../core/RenderStats.h"

#include <ArduinoJson.h>
#include "../core/SDUtils.h"
#include "../core/SdLockGuard.h"
#include "../core/Logger.h"
#include "../core/ConfigLoader.h"
#include "../core/Globals.h"

GifEngine* GifEngine::instance = nullptr;
static uint32_t s_sharedRecentHashes[64] = {0};
static uint16_t s_sharedRecentCount = 0;
static uint16_t s_sharedRecentHead = 0;

GifEngine::GifEngine()
    : gif(nullptr),
      m_gifAllocatedInPsram(false),
#if !defined(HARDWARE_PROFILE_ESP32_DEV)
      png(nullptr),
#endif
      matrix(nullptr),
      isPlaying(false),
      playlistMode(false),
      isRaw(false),
      isPng(false),
      needsInitialFlip(false),
      rawLastFrameTime(0),
      pngShowStartTime(0),
      psramBuffer(nullptr),
      psramBufferSize(0) {
    instance = this;
}

GifEngine::~GifEngine() {
    stopPreloadTask();
    freePreloadBuffer();   // stopPreloadTask() keeps the preload across slot switches; the dtor must free it
    freeShadows();
    stop();
    if (recentHashes && recentHashes != s_sharedRecentHashes) {
        free(recentHashes);
    }
    recentHashes = nullptr;
#if !defined(HARDWARE_PROFILE_ESP32_DEV)
    delete png;
#endif
    freeGifDecoder();
    freeCanvasBuffer();
    if (instance == this) {
        instance = nullptr;
    }
}

static AnimatedGIF* s_sharedGifDecoder = nullptr;
static GifEngine* s_sharedGifDecoderOwner = nullptr;
static uint8_t s_sharedGifDecoderRefs = 0;

bool GifEngine::ensureCanvasBuffer() {
    if (!matrix) return false;
    // Zero-copy canvas optimization:
    // If the surface has an internal RGB565 canvas and is unrotated, it is borrowed per-frame via
    // ScopedCanvasGuard. No private buffer is required!
    if (matrix->hasCanvas() && matrix->getRotation() == 0) {
        if (m_privateCanvasBuffer) {
            freeCanvasBuffer();
        }
        return true;
    }

    // Fallback path: surface without canvas (e.g. DirectDmaSurface) or rotated matrix.
    // Allocate private canvas buffer to decode frames and apply compositing/rotations.
    size_t matrixPixels = (size_t)matrix->width() * matrix->height();
    if (m_privateCanvasBuffer && m_privateCanvasPixels >= matrixPixels) {
        return true;
    }
    freeCanvasBuffer();
    m_privateCanvasBuffer = allocateCanvasBuffer(matrixPixels);
    if (m_privateCanvasBuffer) {
        m_privateCanvasPixels = matrixPixels;
        memset(m_privateCanvasBuffer, 0, matrixPixels * sizeof(uint16_t));
        LOGI("GifEngine", "Allocated %u bytes private canvas buffer (rotated/direct DMA mode).",
             (unsigned)(matrixPixels * sizeof(uint16_t)));
        return true;
    }
    return false;
}

void GifEngine::freeCanvasBuffer() {
    if (m_privateCanvasBuffer) {
        heap_caps_free(m_privateCanvasBuffer);
        m_privateCanvasBuffer = nullptr;
        m_privateCanvasPixels = 0;
        LOGI("GifEngine", "Deallocated private canvas buffer on demand.");
    }
    canvasBuffer = nullptr;
}



void GifEngine::preallocateSharedBuffers(size_t matrixPixels) {
    // Deprecated: buffers are now allocated strictly on-demand when GifEngine is activated
    (void)matrixPixels;
}

bool GifEngine::ensureGifDecoder() {
    if (gif && s_sharedGifDecoder) return true;
    if (s_sharedGifDecoder) {
        gif = s_sharedGifDecoder;
        s_sharedGifDecoderRefs++;
        return true;
    }
#if defined(HARDWARE_PROFILE_WAVESHARE_S3)
    void* mem = heap_caps_malloc(sizeof(AnimatedGIF), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (mem) {
        s_sharedGifDecoder = new (mem) AnimatedGIF();
        s_sharedGifDecoder->begin(LITTLE_ENDIAN_PIXELS);
    }
#endif
    if (!s_sharedGifDecoder) {
        s_sharedGifDecoder = new (std::nothrow) AnimatedGIF();
        if (s_sharedGifDecoder) {
            s_sharedGifDecoder->begin(LITTLE_ENDIAN_PIXELS);
        }
    }
    if (s_sharedGifDecoder) {
        gif = s_sharedGifDecoder;
        s_sharedGifDecoderRefs = 1;
        LOGI("GifEngine", "Allocated shared AnimatedGIF decoder (%u bytes) on demand.", (unsigned)sizeof(AnimatedGIF));
        return true;
    }
    LOGE("GifEngine", "Failed to allocate memory for AnimatedGIF decoder (%u bytes)!", (unsigned)sizeof(AnimatedGIF));
    return false;
}

void GifEngine::freeGifDecoder() {
    if (!gif) return;
    if (s_sharedGifDecoderOwner == this) {
        if (s_sharedGifDecoder) s_sharedGifDecoder->close();
        s_sharedGifDecoderOwner = nullptr;
    }
    gif = nullptr;
    if (s_sharedGifDecoderRefs > 0) s_sharedGifDecoderRefs--;
    if (s_sharedGifDecoder && s_sharedGifDecoderRefs == 0) {
        s_sharedGifDecoder->close();
        delete s_sharedGifDecoder;
        s_sharedGifDecoder = nullptr;
        s_sharedGifDecoderOwner = nullptr;
        LOGI("GifEngine", "Deallocated AnimatedGIF decoder on demand.");
    }
}

void GifEngine::releaseSharedGifDecoderFromOtherOwner() {
    if (gif && s_sharedGifDecoderOwner && s_sharedGifDecoderOwner != this) {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (guard) {
            GifEngine* prevInst = instance;
            instance = s_sharedGifDecoderOwner;
            gif->close();
            instance = prevInst;
        }
        s_sharedGifDecoderOwner = nullptr;
    }
}

#include "../core/LayoutHelper.h"
#include "../core/DisplayOrientationManager.h"

bool GifEngine::isDisplayVertical() const {
    DisplayGeometry g = displayOrientationManager.getGeometry();
    if (g.height > g.width || g.layoutClass == LayoutClass::PORTRAIT || g.layoutClass == LayoutClass::TALL) return true;
    if (matrix && (matrix->height() > matrix->width() || matrix->width() < 48 || matrix->height() > (matrix->width() * 3) / 2)) return true;
    if (m_context) {
        DisplayGeometry cg = m_context->getGeometry();
        if (cg.height > cg.width || cg.width < 48 || cg.height > (cg.width * 3) / 2) return true;
        if (cg.layoutClass == LayoutClass::PORTRAIT || cg.layoutClass == LayoutClass::TALL) return true;
    }
    return false;
}

String GifEngine::resolveDefaultFolder() const {
    return isDisplayVertical() ? "/gifs_tate" : "/gifs";
}

void GifEngine::rebuildActivePlaylists() {
    bool vertical = isDisplayVertical();
    const char* targetRoot = vertical ? "/gifs_tate" : "/gifs";
    std::vector<String> filtered;

    bool isAll = m_configuredFolders.empty() ||
                 (m_configuredFolders.size() == 1 && (m_configuredFolders[0] == "all" || m_configuredFolders[0] == "/gifs" || m_configuredFolders[0] == "/gifs_tate" || m_configuredFolders[0].length() == 0));

    auto safeExists = [](const String& path) -> bool {
        if (path.isEmpty()) return false;
        SdLockGuard guard(pdMS_TO_TICKS(1500));
        return guard ? sd.exists(path.c_str()) : false;
    };

    if (isAll) {
        expandPlaylists({ String(targetRoot) }, filtered);
    } else {
        for (const String& f : m_configuredFolders) {
            String clean = sanitizePlaylistPath(f);
            if (clean == "/gifs_tate" || clean == "/gifs") {
                std::vector<String> expandedAll;
                expandPlaylists({ String(targetRoot) }, expandedAll);
                for (const String& e : expandedAll) filtered.push_back(e);
                continue;
            }
            String leaf = extractPlaylistLeaf(clean);
            if (leaf.isEmpty()) continue;
            String mappedPath = String(targetRoot) + "/" + leaf;
            if (safeExists(mappedPath)) filtered.push_back(mappedPath);
        }
        if (filtered.empty()) {
            expandPlaylists({ String(targetRoot) }, filtered);
        }
    }
    if (filtered.empty()) {
        LOGW("GifEngine", "No GIF folders found in %s.", targetRoot);
    }

    defaultPlaylists = filtered;
    LOGI("GifEngine", "Active playlists rebuilt for %s mode: %u folders.", vertical ? "TATE (Vertical)" : "YOKO (Horizontal)", (unsigned int)defaultPlaylists.size());
}

EngineError GifEngine::initialize(EngineContext* context, const EngineConfig* config) {
    instance = this;
    if (!context || !context->getSurface()) return EngineError::InitializationFailed;
    m_context = context;
    m_instanceConfig = config;
#if AM_CAP_PSRAM_FEATURES
    m_hasPsram = context->hasPsram();
#endif

    if (BoardProfile::currentMemoryTier() == MemoryTier::EXPANDED && psramFound()) {
        if (!recentHashes) {
            recentCap = RECENT_MAX;
            recentHashes = (uint32_t*)ps_malloc(recentCap * sizeof(uint32_t));
            if (recentHashes) {
                memset(recentHashes, 0, recentCap * sizeof(uint32_t));
                recentCount = 0;
                recentHead = 0;
            } else {
                recentCap = STATIC_RECENT_CAP;
                recentHashes = s_sharedRecentHashes;
                recentCount = s_sharedRecentCount;
                recentHead = s_sharedRecentHead;
            }
        }
    } else {
        // CONSTRAINED tier: shared static ring in .bss (survives low-memory rotation eviction)
        recentCap = STATIC_RECENT_CAP;
        recentHashes = s_sharedRecentHashes;
        recentCount = s_sharedRecentCount;
        recentHead = s_sharedRecentHead;
    }

    if (!begin(context->getSurface())) return EngineError::InitializationFailed;
    if (config) onConfigChanged(config);
    else {
        m_configuredFolders = { "all" };
        // On non-PSRAM boards, defer SD directory enumeration until `activate()` or `playDefaultPlaylists()`
        // so the idle global preemption instance does not pin ~1.4 KB of playlist String vectors at boot.
        if (m_hasPsram) {
            rebuildActivePlaylists();
        }
    }
    return EngineError::OK;
}

bool GifEngine::refreshSingleFileOnSurface() {
    if (!isPlaying || playlistMode) return false;
    ensureCanvasBuffer();
    if (matrix) allocateShadows(matrix->width() * matrix->height());
    invalidateShadows();
    if (isPng && lastPlayedGif.length() > 0) {
        if (m_pngFreshInSurfaceCanvas && matrix && matrix->hasCanvas() && matrix->getRotation() == 0) {
            // `playGif()` already decoded this PNG directly onto the shared surface canvas in the
            // same transition: avoid walking a 11,300-entry FAT32 directory and decoding twice!
            m_pngFreshInSurfaceCanvas = false;
            pngShowStartTime = millis();
            needsInitialFlip = true;
            m_lastFrameDrew = true;
            return true;
        }
        m_pngFreshInSurfaceCanvas = false;
        if (!decodePng(lastPlayedGif.c_str())) {
            isPlaying = false;
            return false;
        }
        pngShowStartTime = millis();
        needsInitialFlip = true;
    } else if (isRaw) {
        if (!currentFile && lastPlayedGif.length() > 0) {
            playGif(lastPlayedGif.c_str());
        } else if (currentFile) {
            currentFile.seek(0);
        }
        rawLastFrameTime = 0;
    } else {
        ensureGifDecoder();
        if (s_sharedGifDecoderOwner != this && lastPlayedGif.length() > 0) {
            playGif(lastPlayedGif.c_str());
        }
        gifLastFrameTime = 0;
        gifCurrentDelay = 0;
    }
    m_lastFrameDrew = true;
    return true;
}

void GifEngine::activate() {
    instance = this;
    if (refreshSingleFileOnSurface()) return;

    // Allocate the 22.6 KB contiguous `AnimatedGIF` decoder and any rotated canvas buffer FIRST
    // so the `gif_preload` FreeRTOS task stack never fragments the largest free internal SRAM block.
    ensureGifDecoder();
    ensureCanvasBuffer();
    startPreloadTask();
    if (matrix) {
        allocateShadows(matrix->width() * matrix->height());
    }
    invalidateShadows();
    if (hasPendingPlaylists || (isPlaying && playlistMode)) {
        m_lastFrameDrew = true;
        return;
    }
    int count = 1;
    if (m_rotationBudget > 0) {
        count = (int)m_rotationBudget;
    } else if (m_instanceConfig) {
        int cfgCount = m_instanceConfig->getInt("gifs_count", 0);
        if (cfgCount > 0) count = cfgCount;
    }
    rebuildActivePlaylists();
    if (hasDefaultPlaylists()) {
        playDefaultPlaylists(count);
    } else {
        stop();
        if (m_context && m_context->getSurface()) m_context->getSurface()->clear(0);
        else if (matrix) matrix->clear(0);
    }
}

void GifEngine::pause() {
    instance = this;
    m_pngFreshInSurfaceCanvas = false;
    if (!m_hasPsram) {
        stopPreloadTask();
        freePreloadBuffer();
        {
            SdLockGuard guard(pdMS_TO_TICKS(500));
            if (guard) {
                if (!isRaw && !isPng && gif && s_sharedGifDecoderOwner == this) {
                    gif->close();
                    s_sharedGifDecoderOwner = nullptr;
                }
                if (currentFile) {
                    currentFile.close();
                }
            }
        }
        if (!m_keepDecoderWarm) {
            freeGifDecoder();
        }
#if !defined(HARDWARE_PROFILE_ESP32_DEV)
        delete png;
        png = nullptr;
#endif
        freeShadows();
        freeCanvasBuffer();
    }
}

void GifEngine::resume() {
    instance = this;
    if (refreshSingleFileOnSurface()) return;
    invalidateShadows();
    ensureCanvasBuffer();
    if (matrix) allocateShadows(matrix->width() * matrix->height());
    if (isPlaying && playlistMode && !isPng && !isRaw) {
        ensureGifDecoder();
        if (s_sharedGifDecoderOwner != this) {
#if AM_CAP_PSRAM_FEATURES
            if (psramBuffer && psramBufferSize > 0 && gif && gif->open(psramBuffer, psramBufferSize, GIFDraw)) {
                s_sharedGifDecoderOwner = this;
                updateFitGeometry(gif->getCanvasWidth(), gif->getCanvasHeight());
            } else
#endif
            {
                isPlaying = false;
            }
        }
        gifLastFrameTime = 0;
        gifCurrentDelay = 0;
        m_lastFrameDrew = true;
    }
}

void GifEngine::update(EngineContext* context) {
    instance = this;
    m_context = context;
    m_lastFrameDrew = loop();
}

void GifEngine::render(EngineContext* context) {
    instance = this;
}

void GifEngine::deactivate() {
    instance = this;
    stopPreloadTask();
    stop();
    freeShadows();
    freeCanvasBuffer();
    m_keepDecoderWarm = false;
    freeGifDecoder();
#if !defined(HARDWARE_PROFILE_ESP32_DEV)
    if (png) {
        delete png;
        png = nullptr;
        LOGI("GifEngine", "Deallocated PNG decoder on demand.");
    }
#endif
    std::vector<String>().swap(playlists);
    std::vector<uint32_t>().swap(playlistWeights);
    std::vector<String>().swap(activeFiles);
    std::vector<String>().swap(defaultPlaylists);
    std::vector<String>().swap(pendingPlaylists);
    if (currentFile || pngFile) {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (guard) {
            if (currentFile) currentFile.close();
            if (pngFile) pngFile.close();
        }
    }
    lastPlayedGif = String();
    // m_configuredFolders is deliberately kept: onConfigChanged() only runs on config edits and on
    // initialize(), never on a rotation slot switch, so clearing it here makes the next activate()
    // rebuild with an empty filter and fall back to "all folders", ignoring the instance's "folder"
    // setting. The vector holds a handful of short paths; freeing it saves nothing meaningful.
    LOGI("GifEngine", "Deactivated GifEngine: all decoders, canvas buffers, and playlist caches freed.");
}

bool GifEngine::shutdownForDestruction() {
    if (m_preloadTask || !m_preloadExited.load(std::memory_order_acquire)) {
        stopPreloadTask();
    }
    bool exited = m_preloadExited.load(std::memory_order_acquire);
    if (exited) {
        freePreloadBuffer();   // the preload is kept across deactivate(); on retirement it must be released
    }
    return exited;
}

void GifEngine::onConfigChanged(const EngineConfig* config) {
    instance = this;
    m_instanceConfig = config;
    m_configuredFolders.clear();
    if (config) {
        String folders = config->getString("folder", "all");
        if (folders == "all" || folders.isEmpty()) {
            m_configuredFolders.push_back("all");
        } else {
            int start = 0;
            while (start < folders.length()) {
                int comma = folders.indexOf(',', start);
                if (comma == -1) comma = folders.length();
                String path = folders.substring(start, comma);
                path.trim();
                if (path.length() > 0) {
                    m_configuredFolders.push_back(path);
                }
                start = comma + 1;
            }
        }
    } else {
        m_configuredFolders.push_back("all");
    }
    rebuildActivePlaylists();

    // Immediately restart playback with newly selected playlists if currently active in playlist mode
    if ((isActive() || isPlaying || playlistMode) && !(isPlaying && !playlistMode)) {
        int count = 1;
        if (m_rotationBudget > 0) {
            count = (int)m_rotationBudget;
        } else if (m_instanceConfig) {
            int cfgCount = m_instanceConfig->getInt("gifs_count", 0);
            if (cfgCount > 0) count = cfgCount;
        }
        stop();
        if (hasDefaultPlaylists()) {
            playDefaultPlaylists(count);
        } else {
            if (m_context && m_context->getSurface()) m_context->getSurface()->clear(0);
            else if (matrix) matrix->clear(0);
        }
    }
}

void GifEngine::onDisplayGeometryChanged(const DisplayGeometry& geometry) {
    instance = this;
    m_pngFreshInSurfaceCanvas = false;
    if (matrix) {
        size_t matrixPixels = matrix->width() * matrix->height();
        freeCanvasBuffer();
        ensureCanvasBuffer();
        allocateShadows(matrixPixels);
        if (m_srcW > 0) updateFitGeometry(m_srcW, m_srcH);
    }

    if (refreshSingleFileOnSurface()) return;

    rebuildActivePlaylists();

    if (isActive() || (m_instanceConfig != nullptr && hasDefaultPlaylists())) {
        int count = 1;
        if (m_rotationBudget > 0) count = (int)m_rotationBudget;
        else if (m_instanceConfig) count = m_instanceConfig->getInt("gifs_count", 0);
        
        if (hasDefaultPlaylists()) {
            playDefaultPlaylists(count > 0 ? count : -1);
        } else {
            stop();
            if (m_context && m_context->getSurface()) m_context->getSurface()->clear(0);
            else if (matrix) matrix->clear(0);
        }
    }
}

bool GifEngine::isFinished() const {
    return !isPlaying && !playlistMode && !hasPendingPlaylists;
}

bool GifEngine::begin(IDrawingSurface* display) {
    if (!display) return false;
    matrix = display;
    return true;
}

void GifEngine::allocateShadows(size_t matrixPixels) {
    freeShadows();
#if AM_CAP_PSRAM_FEATURES
    if (matrixPixels == 0) return;
    if (matrix && matrix->hasCanvas() && matrix->getRotation() == 0) {
        return; // Zero-copy canvas borrowing does not require a shadow mirror
    }
#if !defined(HARDWARE_PROFILE_WAVESHARE_S3)
    if (!m_hasPsram) return;
#endif
    m_diffShadow = (uint16_t*)heap_caps_malloc(matrixPixels * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!m_diffShadow) m_diffShadow = (uint16_t*)heap_caps_malloc(matrixPixels * 2, MALLOC_CAP_8BIT);
    if (!m_diffShadow) {
        LOGW("GifEngine", "Shadow buffer allocation failed (%u bytes); frames will be repainted in full.", (unsigned)(matrixPixels * 2));
    }
    invalidateShadows();
#else
    (void)matrixPixels;
#endif
}

void GifEngine::freeShadows() {
    if (m_diffShadow) {
        heap_caps_free(m_diffShadow);
        m_diffShadow = nullptr;
    }
    invalidateShadows();
}

void GifEngine::updateFitGeometry(int srcW, int srcH) {
    if (!matrix) return;
    const auto fit = core::drawing::computeMarqueeFit(
        srcW,
        srcH,
        matrix->width(),
        matrix->height(),
        core::drawing::parseMarqueeFitMode(m_fitMode.c_str())
    );
    m_srcW = fit.srcW;
    m_srcH = fit.srcH;
    m_fitDstW = fit.dstW;
    m_fitDstH = fit.dstH;
    m_fitOffX = fit.offX;
    m_fitOffY = fit.offY;
    m_fitScaleX = fit.intScaleX;
    m_fitScaleY = fit.intScaleY;
    m_fitIntegerScale = fit.isIntegerScale;
}

/**
 * Push the private canvas to the drawing surface, updating only pixels that differ from what that
 * surface last received. Used exclusively on fallback path (rotated screen or direct DMA surface).
 */
bool GifEngine::blitCanvas() {
    if (!canvasBuffer || !matrix) return false;
    const int w = matrix->width();
    const int h = matrix->height();
    const size_t n = (size_t)w * h;

    uint32_t t0 = micros();
    size_t written = 0;
#if !AM_CAP_PSRAM_FEATURES
    matrix->blit565(canvasBuffer, 0, 0, w, h);
    written = n;
#else
    uint32_t gen = matrix->externalDrawGeneration();
    if (gen != m_shadowGeneration) {
        m_shadowGeneration = gen;
        invalidateShadows();
    }
    uint16_t* shadow = m_diffShadow;
    bool full = (shadow == nullptr) || !m_diffShadowValid;

    // Only pixels that differ from the shadow are written to minimize per-pixel draw costs.
    if (full) {
        matrix->blit565(canvasBuffer, 0, 0, w, h);
        if (shadow) {
            memcpy(shadow, canvasBuffer, n * sizeof(uint16_t));
            m_diffShadowValid = true;
        }
        written = n;
    } else {
        // Fast dirty-pixel threshold scan using 32-bit word comparisons (2 pixels per test)
        const uint32_t* c32 = (const uint32_t*)canvasBuffer;
        const uint32_t* s32 = (const uint32_t*)shadow;
        size_t n32 = n / 2;
        size_t dirtyWords = 0;
        const size_t dirtyThresholdWords = 200; // ~400 dirty pixels threshold (2.4% of 256x64)

        for (size_t i = 0; i < n32; i++) {
            if (c32[i] != s32[i]) {
                dirtyWords++;
                if (dirtyWords >= dirtyThresholdWords) break;
            }
        }

        if (dirtyWords >= dirtyThresholdWords) {
            // High motion frame: FastBlit sequential row writes are faster than hundreds of drawPixel calls
            matrix->blit565(canvasBuffer, 0, 0, w, h);
            memcpy(shadow, canvasBuffer, n * sizeof(uint16_t));
            written = n;
        } else {
            // Low delta: update only the sparse changed pixels
            for (int y = 0; y < h; y++) {
                const uint16_t* row = canvasBuffer + (size_t)y * w;
                uint16_t* srow = shadow + (size_t)y * w;
                for (int x = 0; x < w; x++) {
                    uint16_t c = row[x];
                    if (c != srow[x]) {
                        if (m_context && m_context->getSurface()) {
                            m_context->getSurface()->drawPixel(x, y, c);
                        } else if (matrix) {
                            matrix->drawPixel(x, y, c);
                        }
                        srow[x] = c;
                        written++;
                    }
                }
            }
        }
    }
#endif
    matrix->markExternalDraw();
    g_renderStats.gifBlitMicros += micros() - t0;
    g_renderStats.gifPixelsWritten += (uint32_t)written;
    g_renderStats.gifPixelsTotal += (uint32_t)n;
    g_renderStats.gifFrames++;
    return true;
}

uint32_t GifEngine::nextFrameDueInMs() const {
    if (!isPlaying || isPng) return 0xFFFFFFFFu;
    unsigned long due = isRaw ? (rawLastFrameTime + 50) : (gifLastFrameTime + gifCurrentDelay);
    long remaining = (long)(due - millis());
    return remaining <= 0 ? 0u : (uint32_t)remaining;
}

void GifEngine::refineDynamicRequirements(EngineRequirements& reqs) const {
    // Single static PNG marquee (`playGif("*.png")` with `playlistMode == false`):
    // `LitePngDecoder` has already decoded the image into the surface canvas and freed
    // 100% of its working pages, and `AnimatedGIF` (~22.6 KB) is never allocated.
    // Reserve ~18 KB engine headroom (plus 12 KB OS floor = ~30 KB free SRAM) so `128x32` (~75 KB free)
    // stays at 8-bit with zero DMA teardowns, while extreme low-RAM configurations step down cleanly
    // so the next `LitePngDecoder` pass and LwIP TCP RX never starve.
    if (isPlaying && !playlistMode && isPng && !m_keepDecoderWarm) {
        reqs.preferredColorDepth = 8;
        reqs.minFreeInternalHeapBytes = 4096;
        reqs.internalContiguousBytes = 4096;
    } else if (!m_hasPsram && gif != nullptr) {
        // AnimatedGIF (22.6 KB) is already deducted from free internal heap: keep post-decoder
        // DMA depth locked in place (reject 8-bit upgrade that would leave < 6 KB free, avoid 2-bit downgrade).
        reqs.minFreeInternalHeapBytes = 12288;
        reqs.internalContiguousBytes = 8192;
    }
}

uint16_t* GifEngine::allocateCanvasBuffer(size_t matrixPixels) {
    if (matrixPixels == 0) return nullptr;
    uint16_t* buf = nullptr;
    if (psramFound()) {
        buf = (uint16_t*)heap_caps_malloc(matrixPixels * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf) {
            LOGI("GifEngine", "Allocated %u bytes canvas buffer in PSRAM.", (unsigned)(matrixPixels * 2));
            return buf;
        }
        LOGW("GifEngine", "PSRAM canvas allocation failed (%u bytes), falling back to internal DRAM.",
             (unsigned)(matrixPixels * 2));
    }
    buf = (uint16_t*)heap_caps_malloc(matrixPixels * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) {
        LOGE("GifEngine", "Canvas buffer allocation failed (%u bytes).", (unsigned)(matrixPixels * 2));
    }
    return buf;
}

bool GifEngine::playGif(const char* filepath, FsFile* preopenedFile) {
    struct PreopenedCleanupGuard {
        FsFile* f;
        ~PreopenedCleanupGuard() {
            if (f && *f) {
                SdLockGuard g(pdMS_TO_TICKS(500));
                if (g) f->close();
            }
        }
    } cleanupPreopened = {preopenedFile};
    (void)cleanupPreopened;

    if (!filepath || filepath[0] == '\0') return false;
    String path = String(filepath);
    instance = this;
    stop();
    ensureCanvasBuffer();
    playlistMode = false; // Playing a single GIF stops the playlist
    LOGI("GifEngine", "Trying to play: %s", path.c_str());
    
    if (path.endsWith(".raw") || path.endsWith(".RAW")) {
        SdLockGuard guard(pdMS_TO_TICKS(1500));
        if (guard) {
            if (preopenedFile && *preopenedFile) {
                moveFsFile(currentFile, *preopenedFile);
                currentFile.seek(0);
            } else {
                currentFile = sd.open(path.c_str(), FILE_OPEN_READ);
            }
        }
        if (!currentFile) {
            LOGE("GifEngine", "Failed to open RAW file: %s", path.c_str());
            return false;
        }
        lastPlayedGif = path;
        isRaw = true;
        isPng = false;
        isPlaying = true;
        rawLastFrameTime = 0;
        return true;
    } else if (path.endsWith(".png") || path.endsWith(".PNG")) {
        if (decodePng(path.c_str(), preopenedFile)) {
            lastPlayedGif = path;
            isRaw = false;
            isPng = true;
            isPlaying = true;
            m_pngFreshInSurfaceCanvas = (matrix && matrix->hasCanvas() && matrix->getRotation() == 0);
            if (!m_hasPsram && !playlistMode && !m_keepDecoderWarm) {
                m_needsPipelineReeval = true;
            }
            pngShowStartTime = millis();
            needsInitialFlip = true; // Request a flip in the main loop so the drawn PNG becomes visible
            return true;
        }
        return false;
    } else {
#if !defined(ESP32) || defined(BOARD_HAS_PSRAM)
        if (m_hasPsram) {
            bool loaded = false;
            {
                SdLockGuard guard(pdMS_TO_TICKS(3000));
                if (guard) {
                    FsFile f;
                    if (preopenedFile && *preopenedFile) {
                        moveFsFile(f, *preopenedFile);
                        f.seek(0);
                    } else {
                        f = sd.open(path.c_str(), FILE_OPEN_READ);
                    }
                    if (f) {
                        size_t fileSize = f.size();
                        // Check if we have enough free PSRAM, leave some headroom (e.g. 500KB)
                        if (ESP.getFreePsram() > fileSize + 512000) {
                            psramBuffer = (uint8_t*)heap_caps_malloc(fileSize, MALLOC_CAP_SPIRAM);
                            if (psramBuffer) {
                                size_t toRead = fileSize;
                                size_t offset = 0;
                                while (toRead > 0) {
                                    size_t chunk = (toRead > 8192) ? 8192 : toRead;
                                    size_t r = f.read(psramBuffer + offset, chunk);
                                    if (r == 0) break;
                                    offset += r;
                                    toRead -= r;
                                }
                                size_t bytesRead = offset;
                                f.close();
                                if (bytesRead == fileSize) {
                                    psramBufferSize = fileSize;
                                    loaded = true;
                                } else {
                                    freePsramBuffer();
                                }
                            } else {
                                f.close();
                            }
                        } else {
                            f.close();
                        }
                    }
                }
            }
            if (loaded) {
                if (ensureGifDecoder()) {
                    releaseSharedGifDecoderFromOtherOwner();
                    if (gif->open(psramBuffer, psramBufferSize, GIFDraw)) {
                        s_sharedGifDecoderOwner = this;
                        lastPlayedGif = path;
                        updateFitGeometry(gif->getCanvasWidth(), gif->getCanvasHeight());
                        LOGI("GifEngine", "GIF loaded directly into PSRAM: %s (%zu bytes)", path.c_str(), psramBufferSize);
                        if (matrix) {
                            if (matrix->hasCanvas() && matrix->getRotation() == 0) {
                                matrix->clear(0);
                            } else if (m_privateCanvasBuffer) {
                                memset(m_privateCanvasBuffer, 0, (size_t)matrix->width() * matrix->height() * sizeof(uint16_t));
                                invalidateShadows();
                            }
                        }
                        isRaw = false;
                        isPng = false;
                        isPlaying = true;
                        gifLastFrameTime = 0;
                        gifCurrentDelay = 0;
                        if (playlistMode) m_preloadTrigger.store(true, std::memory_order_release);
                        return true;
                    }
                }
                freePsramBuffer();
            }
        }
#endif
        // Fallback to streaming from SD card.
        // On 8-bit `128x32` non-PSRAM `esp32dev`, allocating the 22.6 KB `AnimatedGIF` decoder on top of
        // 40.3 KB 8-bit DMA + 8 KB `SyncShowcaseWkr` (`~35.5 KB` free) would leave `< 6 KB` of internal 8-bit RAM
        // and starve Core 0 / LwIP (`std::bad_alloc`). Require >= 20 KB post-decoder free internal RAM first;
        // otherwise defer `ensureGifDecoder()` by 1 tick so `DisplayRuntime` steps DMA down cleanly first.
        bool deferDecoderForDmaHeadroom = false;
#if defined(ESP32) && !defined(UNIT_TEST)
        if (!m_hasPsram && gif == nullptr && s_sharedGifDecoder == nullptr && !m_needsPipelineReeval) {
            const size_t freeIntNow = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (freeIntNow < (sizeof(AnimatedGIF) + 20480U)) {
                deferDecoderForDmaHeadroom = true;
            }
        }
#endif
        bool streamOpened = false;
        if (!deferDecoderForDmaHeadroom && ensureGifDecoder()) {
            releaseSharedGifDecoderFromOtherOwner();
            SdLockGuard guard(pdMS_TO_TICKS(2000));
            if (guard) {
                m_pendingPreopenedFile = preopenedFile;
                streamOpened = gif->open(path.c_str(), GIFOpenFile, GIFCloseFile, GIFReadFile, GIFSeekFile, GIFDraw);
                m_pendingPreopenedFile = nullptr;
                if (streamOpened) s_sharedGifDecoderOwner = this;
            }
#if defined(ESP32) && !defined(UNIT_TEST)
            if (!m_hasPsram && !m_keepDecoderWarm &&
                heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 20480U) {
                m_needsPipelineReeval = true;
            }
#endif
        } else if (!m_hasPsram && !m_needsPipelineReeval) {
            bool existsOnSd = (preopenedFile && *preopenedFile);
            if (!existsOnSd) {
                SdLockGuard guard(pdMS_TO_TICKS(1000));
                if (guard) {
                    existsOnSd = sd.exists(path.c_str());
                }
            }
            if (existsOnSd) {
                if (preopenedFile && *preopenedFile) {
                    SdLockGuard guard(pdMS_TO_TICKS(500));
                    if (guard) {
                        moveFsFile(currentFile, *preopenedFile);
                        currentFile.seek(0);
                    }
                }
                lastPlayedGif = path;
                isRaw = false;
                isPng = false;
                isPlaying = true;
                gifLastFrameTime = 0;
                gifCurrentDelay = 0;
                m_needsPipelineReeval = true;
                return true;
            }
        }
        if (streamOpened && gif) {
            lastPlayedGif = path;
            updateFitGeometry(gif->getCanvasWidth(), gif->getCanvasHeight());
            LOGD("GifEngine", "GIF opened (streaming from SD): %s", path.c_str());
            if (matrix) {
                if (matrix->hasCanvas() && matrix->getRotation() == 0) {
                    matrix->clear(0);
                } else if (m_privateCanvasBuffer) {
                    memset(m_privateCanvasBuffer, 0, (size_t)matrix->width() * matrix->height() * sizeof(uint16_t));
                    invalidateShadows();
                }
            }
            isRaw = false;
            isPng = false;
            isPlaying = true;
            gifLastFrameTime = 0;
            gifCurrentDelay = 0;
            if (playlistMode) m_preloadTrigger.store(true, std::memory_order_release);
            return true;
        } else {
            LOGE("GifEngine", "gif.open() failed for: %s", path.c_str());
        }
    }
    return false;
}

void GifEngine::freePsramBuffer() {
    if (psramBuffer) {
        heap_caps_free(psramBuffer);
        psramBuffer = nullptr;
        psramBufferSize = 0;
    }
}

void GifEngine::freePreloadBuffer() {
    if (m_preloaded.buffer) {
        heap_caps_free(m_preloaded.buffer);
        m_preloaded.buffer = nullptr;
        m_preloaded.size = 0;
    }
    m_preloaded.ready.store(false, std::memory_order_release);
    m_preloaded.path[0] = '\0';
}

// True when the preloaded file lives inside one of the active playlist folders, so it is still a
// valid next pick after a playlist switch. Only called from Core 1 while m_preloaded.ready is true.
bool GifEngine::preloadMatchesPlaylists() const {
    if (m_preloaded.path[0] == '\0') return false;
    for (const auto& p : playlists) {
        size_t n = p.length();
        if (n == 0) continue;
        if (strncmp(m_preloaded.path, p.c_str(), n) == 0 && m_preloaded.path[n] == '/') return true;
    }
    return false;
}

void GifEngine::startPreloadTask() {
    if (m_preloadTask || !m_preloadExited.load(std::memory_order_acquire)) {
        if (m_stopPreload.load(std::memory_order_acquire)) {
            for (int i = 0; i < 30 && !m_preloadExited.load(std::memory_order_acquire); ++i) {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
        } else {
            return;
        }
    }
    if (!m_preloadExited.load(std::memory_order_acquire)) {
        return;
    }
    m_stopPreload.store(false, std::memory_order_release);
    m_preloadExited.store(false, std::memory_order_release);
    const uint32_t preloadStackBytes = m_hasPsram ? 8192U : 5120U;
    if (xTaskCreatePinnedToCore(preloadTaskEntry, "gif_preload", preloadStackBytes, this, 1, &m_preloadTask, 0) != pdPASS) {
        m_preloadTask = nullptr;
        m_preloadExited.store(true, std::memory_order_release);
        LOGW("GifEngine", "Failed to start gif_preload task on Core 0");
    }
}

void GifEngine::stopPreloadTask() {
    if (m_preloadTask || !m_preloadExited.load(std::memory_order_acquire)) {
        m_stopPreload.store(true, std::memory_order_release);
        // Wait up to 2500ms for preload task to exit cooperatively (SD lock timeout is 1500ms)
        for (int i = 0; i < 250 && !m_preloadExited.load(std::memory_order_acquire); i++) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (m_preloadExited.load(std::memory_order_acquire)) {
            m_preloadTask = nullptr;
            // The preloaded file is deliberately kept across deactivation. Loading the first GIF of a
            // slot used to run synchronously on Core 1 and stalled the render loop for 1-4 s on every
            // slot entry; with the buffer kept, the next activate() swaps it in instantly. Validity
            // against the (possibly changed) playlist set is checked where it is consumed, and the
            // destructor frees it on engine retirement.
        } else {
            LOGE("GifEngine", "CRITICAL: gif_preload task did not exit within 2500ms cooperative window! Quarantining buffer.");
            m_preloaded.buffer = nullptr;
            m_preloaded.size = 0;
            m_preloaded.ready.store(false, std::memory_order_release);
            m_preloaded.path[0] = '\0';
            m_preloadTask = nullptr;
        }
    }
    // With no task running there is nothing to stop; any preloaded file is kept (see above).
}

void GifEngine::preloadTaskEntry(void* arg) {
    auto* self = static_cast<GifEngine*>(arg);
    // AppRuntime's randomSeed() makes random() use rand(), whose state newlib keeps per task. A freshly
    // created task starts from the default seed, so without this every preload task picks the same files.
    srand(esp_random());
    self->preloadWorker();
    self->m_preloadExited.store(true, std::memory_order_release);
    vTaskDelete(nullptr);
}

void GifEngine::preloadWorker() {
    while (!m_stopPreload.load(std::memory_order_acquire)) {
        if (m_preloadTrigger.exchange(false)) {
            if (!m_preloaded.ready.load(std::memory_order_acquire)) {
                char candidate[128] = {0};
                bool isPngCand = false;
                bool isRawCand = false;
                if (pickNextCandidate(candidate, sizeof(candidate), isPngCand, isRawCand)) {
                    if (m_stopPreload.load(std::memory_order_acquire)) break;
#if !defined(ESP32) || defined(BOARD_HAS_PSRAM)
                    if (m_hasPsram && !isPngCand && !isRawCand) {
                        SdLockGuard guard(pdMS_TO_TICKS(1500));
                        if (guard && !m_stopPreload.load(std::memory_order_acquire)) {
                            FsFile f = sd.open(candidate, FILE_OPEN_READ);
                            if (f) {
                                size_t sz = f.size();
                                if (sz > 0 && ESP.getFreePsram() > sz + 512000) {
                                    uint8_t* buf = (uint8_t*)heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
                                    if (buf) {
                                        size_t toRead = sz;
                                        size_t offset = 0;
                                        while (toRead > 0 && !m_stopPreload.load(std::memory_order_acquire)) {
                                            size_t chunk = (toRead > 8192) ? 8192 : toRead;
                                            size_t r = f.read(buf + offset, chunk);
                                            if (r == 0) break;
                                            offset += r;
                                            toRead -= r;
                                        }
                                        f.close();
                                        if (offset == sz && !m_stopPreload.load(std::memory_order_acquire)) {
                                            freePreloadBuffer();
                                            strncpy(m_preloaded.path, candidate, sizeof(m_preloaded.path) - 1);
                                            m_preloaded.buffer = buf;
                                            m_preloaded.size = sz;
                                            m_preloaded.isPng = false;
                                            m_preloaded.isRaw = false;
                                            m_preloaded.ready.store(true, std::memory_order_release);
                                            LOGD("GifEngine", "Preloaded next GIF into PSRAM: %s (%zu bytes)", candidate, sz);
                                        } else {
                                            heap_caps_free(buf);
                                        }
                                    } else {
                                        f.close();
                                    }
                                } else {
                                    f.close();
                                }
                            }
                        }
                    } else
#endif
                    if (!m_stopPreload.load(std::memory_order_acquire)) {
                        freePreloadBuffer();
                        strncpy(m_preloaded.path, candidate, sizeof(m_preloaded.path) - 1);
                        m_preloaded.isPng = isPngCand;
                        m_preloaded.isRaw = isRawCand;
                        m_preloaded.ready.store(true, std::memory_order_release);
                        LOGD("GifEngine", "Pre-resolved next file: %s", candidate);
                    }
                }
            }
        }
        // Responsive idle wait: 5 x 10ms so stopPreload is checked quickly
        for (int i = 0; i < 5 && !m_stopPreload.load(std::memory_order_acquire); ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

bool GifEngine::decodePng(const char* filepath, FsFile* preopenedFile) {
    instance = this;
    if (!m_hasPsram) {
        stopPreloadTask();
        freePreloadBuffer();
        freeShadows();
        if (gif && s_sharedGifDecoderOwner == this) {
            SdLockGuard closeGuard(pdMS_TO_TICKS(500));
            if (closeGuard) {
                gif->close();
                s_sharedGifDecoderOwner = nullptr;
            }
        }
        if (!m_keepDecoderWarm) {
            freeGifDecoder();
        }
    }
#if defined(HARDWARE_PROFILE_ESP32_DEV)
    static const uint16_t kMaxPngDecodeDim = 512U;
    bool decodedOk = false;
    {
        SdLockGuard guard(pdMS_TO_TICKS(2000));
        if (!guard) {
            LOGE("GifEngine", "Failed to acquire sdMutex for %s", filepath);
            return false;
        }

        if (preopenedFile && *preopenedFile) {
            moveFsFile(pngFile, *preopenedFile);
            pngFile.seek(0);
        } else {
            if (pngFile) {
                pngFile.close();
            }
            pngFile = sd.open(filepath, FILE_OPEN_READ);
        }
        if (!pngFile) {
            LOGE("GifEngine", "LitePngDecoder failed to open %s", filepath);
            return false;
        }

        struct PngFileCloseGuard {
            FsFile* f;
            ~PngFileCloseGuard() {
                if (f && *f) f->close();
            }
        } closeFile = {&pngFile};
        (void)closeFile;

        struct FsStreamBridge {
            static size_t readCb(void* ctx, uint8_t* dst, size_t len) {
                FsFile* f = static_cast<FsFile*>(ctx);
                if (!f || !*f || len == 0U) return 0U;
                const int32_t n = f->read(dst, len);
                return (n > 0) ? static_cast<size_t>(n) : 0U;
            }
            static bool skipCb(void* ctx, size_t count) {
                FsFile* f = static_cast<FsFile*>(ctx);
                if (!f || !*f) return false;
                const uint64_t pos = static_cast<uint64_t>(f->position());
                const uint64_t sz = static_cast<uint64_t>(f->size());
                if (count > (sz - pos)) return false;
                return f->seek(pos + count);
            }
        };

        core::drawing::LitePngStreamIo io;
        io.userCtx = &pngFile;
        io.read = &FsStreamBridge::readCb;
        io.skip = &FsStreamBridge::skipCb;

        core::drawing::LitePngDecoder decoder;
        if (!decoder.open(io, kMaxPngDecodeDim, kMaxPngDecodeDim)) {
            LOGW("GifEngine", "LitePngDecoder rejected or failed to open %s", filepath);
            return false;
        }

        updateFitGeometry(static_cast<int>(decoder.width()), static_cast<int>(decoder.height()));

        if (matrix && matrix->hasCanvas() && matrix->getRotation() == 0) {
            ScopedCanvasGuard canvasGuard(matrix);
            if (canvasGuard.isValid()) {
                canvasBuffer = canvasGuard.data();
                m_borrowedSurfaceCanvas = true;
                memset(canvasBuffer, 0, static_cast<size_t>(matrix->width()) * static_cast<size_t>(matrix->height()) * sizeof(uint16_t));
                decodedOk = decoder.decode(&GifEngine::litePngRowCallback, this);
                canvasGuard.markDrawnAndRelease();
                canvasBuffer = nullptr;
                m_borrowedSurfaceCanvas = false;
            }
        } else {
            ensureCanvasBuffer();
            canvasBuffer = m_privateCanvasBuffer;
            m_borrowedSurfaceCanvas = false;
            if (canvasBuffer && matrix) {
                memset(canvasBuffer, 0, static_cast<size_t>(matrix->width()) * static_cast<size_t>(matrix->height()) * sizeof(uint16_t));
            }
            decodedOk = decoder.decode(&GifEngine::litePngRowCallback, this);
            if (decodedOk && canvasBuffer) {
                blitCanvas();
            }
            canvasBuffer = nullptr;
        }

        if (decodedOk) {
            LOGD("GifEngine", "LitePngDecoder rendered %ux%u PNG (peak=%u B, maxBlk=%u B): %s",
                 static_cast<unsigned>(decoder.width()),
                 static_cast<unsigned>(decoder.height()),
                 static_cast<unsigned>(decoder.stats().peakAllocatedBytes),
                 static_cast<unsigned>(decoder.stats().maxSingleBlockBytes),
                 filepath);
        } else {
            LOGE("GifEngine", "LitePngDecoder decode failed for %s (freeHeap=%u, maxBlk=%u)",
                 filepath,
                 static_cast<unsigned>(ESP.getFreeHeap()),
                 static_cast<unsigned>(ESP.getMaxAllocHeap()));
        }
    }
    if (!decodedOk && !m_hasPsram && m_keepDecoderWarm && gif != nullptr) {
        freeGifDecoder();
        return decodePng(filepath, nullptr);
    }
    return decodedOk;
#else
    if (!png) png = new (std::nothrow) PNG();
    if (!png) {
        LOGE("GifEngine", "Failed to allocate memory for PNG decoder!");
        return false;
    }

    int rc = PNG_INVALID_FILE;
    {
        SdLockGuard guard(pdMS_TO_TICKS(2000));
        if (!guard) {
            LOGE("GifEngine", "Failed to acquire sdMutex for %s", filepath);
            if (!m_hasPsram) { delete png; png = nullptr; }
            return false;
        }

        // PNGdec has no concept of animation: decode the whole image once, directly onto the
        // matrix (via PNGDrawCallback -> canvasBuffer/matrix), then just leave it on screen.
        m_pendingPreopenedFile = preopenedFile;
        rc = png->open(filepath, PNGOpenFile, PNGCloseFile, PNGReadFile, PNGSeekFile, PNGDrawCallback);
        m_pendingPreopenedFile = nullptr;
        if (rc != PNG_SUCCESS) {
            LOGE("GifEngine", "png.open() failed for %s (rc=%d)", filepath, rc);
            if (!m_hasPsram) { delete png; png = nullptr; }
            return false;
        }
        const int pngW = png->getWidth();
        const int pngH = png->getHeight();
        static constexpr int kMaxPngDecodeDim = 512;
        if (pngW <= 0 || pngH <= 0 || pngW > kMaxPngDecodeDim || pngH > kMaxPngDecodeDim) {
            LOGW("GifEngine", "Rejecting PNG %s with unsupported dimensions %dx%d (max %dx%d)",
                 filepath, pngW, pngH, kMaxPngDecodeDim, kMaxPngDecodeDim);
            png->close();
            if (!m_hasPsram) { delete png; png = nullptr; }
            return false;
        }
        updateFitGeometry(pngW, pngH);

        if (matrix && matrix->hasCanvas() && matrix->getRotation() == 0) {
            ScopedCanvasGuard canvasGuard(matrix);
            if (canvasGuard.isValid()) {
                canvasBuffer = canvasGuard.data();
                m_borrowedSurfaceCanvas = true;
                memset(canvasBuffer, 0, (size_t)matrix->width() * matrix->height() * sizeof(uint16_t));
                rc = png->decode((void*)this, 0);
                canvasGuard.markDrawnAndRelease();
                canvasBuffer = nullptr;
                m_borrowedSurfaceCanvas = false;
            }
        } else {
            ensureCanvasBuffer();
            canvasBuffer = m_privateCanvasBuffer;
            m_borrowedSurfaceCanvas = false;
            if (canvasBuffer && matrix) {
                memset(canvasBuffer, 0, (size_t)matrix->width() * matrix->height() * sizeof(uint16_t));
            }
            rc = png->decode((void*)this, 0);
            blitCanvas();
            canvasBuffer = nullptr;
        }

        png->close();
    }

    if (!m_hasPsram) {
        delete png;
        png = nullptr;
    }
    if (rc != PNG_SUCCESS) {
        LOGE("GifEngine", "png.decode() failed for %s (rc=%d)", filepath, rc);
        return false;
    }
    return true;
#endif
}

void GifEngine::expandPlaylists(const std::vector<String>& inputPaths, std::vector<String>& outPaths) {
    outPaths.clear();
    for (String p : inputPaths) {
        String cleanPath = sanitizePlaylistPath(p);
        
        // If the path is /gifs, /gifs_tate or all, load all folders directly from playlists.json
        if (cleanPath == "/gifs" || cleanPath == "/gifs_tate" || cleanPath == "/all" || cleanPath == "all") {
            String rootP = (cleanPath == "/gifs_tate") ? "/gifs_tate" : "/gifs";
            String plJson = rootP + "/playlists.json";
            size_t beforeCount = outPaths.size();
            SdLockGuard plGuard(pdMS_TO_TICKS(1500));
            if (plGuard) {
                if (sd.exists(plJson.c_str())) {
                    FsFile plFile = sd.open(plJson.c_str(), FILE_OPEN_READ);
                    if (plFile) {
                        size_t sz = plFile.size();
                        if (sz > 0 && sz < 131072) {
                            char* buf = psramFound() ? (char*)ps_malloc(sz + 1) : (char*)malloc(sz + 1);
                            if (buf) {
                                size_t n = plFile.read((uint8_t*)buf, sz);
                                buf[n] = '\0';
                                char* jsonStart = buf;
                                while (*jsonStart && *jsonStart != '{') jsonStart++;
                                DynamicJsonDocument doc(sz + 2048);
                                DeserializationError err = deserializeJson(doc, jsonStart);
                                free(buf);
                                if (!err && doc.is<JsonObject>()) {
                                    for (JsonPair kv : doc.as<JsonObject>()) {
                                        if (kv.value().is<JsonObject>()) {
                                            String subPath = kv.value()["path"].as<String>();
                                            if (subPath.length() > 0) {
                                                // Re-anchor on the requested root: a playlists.json
                                                // stored under /gifs_tate may still declare bare or
                                                // /gifs-prefixed paths.
                                                String leaf = extractPlaylistLeaf(sanitizePlaylistPath(subPath));
                                                if (leaf.isEmpty()) continue;
                                                outPaths.push_back(rootP + "/" + leaf);
                                            }
                                        }
                                    }
                                }
                            }
                        }
                        plFile.close();
                    }
                }
                // Fallback: no (or unusable) playlists.json - enumerate the sub-directories of the
                // orientation root directly, so a freshly copied SD card still plays.
                if (outPaths.size() == beforeCount) {
                    FsFile rootDir = sd.open(rootP.c_str(), FILE_OPEN_READ);
                    if (rootDir && isDirectory(rootDir)) {
                        FsFile entry;
                        char nameBuf[128];
                        while (getNextFile(rootDir, entry)) {
                            if (!isDirectory(entry)) continue;
                            if (!getFileNameBuffer(entry, nameBuf, sizeof(nameBuf))) continue;
                            char* baseName = strrchr(nameBuf, '/');
                            baseName = baseName ? (baseName + 1) : nameBuf;
                            if (baseName[0] == '\0' || isMacJunk(baseName)) continue;
                            outPaths.push_back(rootP + "/" + baseName);
                        }
                        if (entry) entry.close();
                    }
                    if (rootDir) rootDir.close();
                    if (outPaths.size() == beforeCount) {
                        // Last resort: the root folder itself may hold flat GIF files.
                        outPaths.push_back(rootP);
                    }
                }
            }
            continue;
        } else {
            outPaths.push_back(cleanPath);
        }
    }
    
    // Safety fallback
    if (outPaths.empty() && !inputPaths.empty()) {
        for (String p : inputPaths) {
            outPaths.push_back(sanitizePlaylistPath(p));
        }
    }
}

String GifEngine::extractPlaylistLeaf(const String& cleanPath) {
    if (cleanPath.startsWith("/gifs_tate/")) return cleanPath.substring(11);
    if (cleanPath.startsWith("/gifs/")) return cleanPath.substring(6);
    return String();
}

void GifEngine::playPlaylists(std::vector<String> playlistPaths) {
    if (playlistPaths.empty()) return;
    std::vector<String> expanded;
    expandPlaylists(playlistPaths, expanded);
    stop();
    pendingPlaylists = expanded;
    hasPendingPlaylists = true;
    remainingGifsToPlay = -1;
}

void GifEngine::setDefaultPlaylists(std::vector<String> playlistPaths) {
    std::vector<String> expanded;
    expandPlaylists(playlistPaths, expanded);
    defaultPlaylists = expanded;
    LOGI("GifEngine", "Set %u default playlist folders.", (unsigned int)expanded.size());
}

void GifEngine::setKeepDecoderWarm(bool keep) {
    if (m_keepDecoderWarm == keep) {
        return;
    }
    m_keepDecoderWarm = keep;
    if (!keep && !m_hasPsram && gif != nullptr && isPlaying && !playlistMode && isPng) {
        freeGifDecoder();
        m_needsPipelineReeval = true;
    }
}

String GifEngine::sanitizePlaylistPath(String p) {
    p.trim();
    if (!p.startsWith("/")) p = "/" + p;
    // Exact match ("/gifs", "/gifs_tate" or "/sprites", no trailing slash) must NOT be re-prefixed
    if (p == "/gifs" || p == "/gifs_tate" || p == "/sprites") return p;
    if (p.startsWith("/gifs_tate/")) return p;
    if (p.startsWith("/sprites/")) return p;
    if (!p.startsWith("/gifs/")) p = "/gifs" + p;
    return p;
}

void GifEngine::playDefaultPlaylists(int numGifs) {
    if (defaultPlaylists.empty() && !m_configuredFolders.empty()) {
        rebuildActivePlaylists();
    }
    if (defaultPlaylists.empty()) return;
    pendingPlaylists = defaultPlaylists;
    hasPendingPlaylists = true;
    remainingGifsToPlay = numGifs;
}

// Weight every active folder by its file count from the root's playlists.json (kept current by the
// rescan/upload/delete handlers). Folders missing from it weigh 1. Refreshed when the playlist set
// changes and every 10 minutes; one small file read per orientation root under the SD lock.
void GifEngine::refreshPlaylistWeights() {
    playlistWeights.assign(playlists.size(), 1);
    playlistWeightsLoadedMs = millis();
    static const char* ROOTS[] = { "/gifs", "/gifs_tate" };
    for (const char* rootP : ROOTS) {
        String prefix = String(rootP) + "/";
        bool rootUsed = false;
        for (const auto& p : playlists) { if (p.startsWith(prefix)) { rootUsed = true; break; } }
        if (!rootUsed) continue;
        String plJson = String(rootP) + "/playlists.json";
        SdLockGuard guard(pdMS_TO_TICKS(1500));
        if (!guard) continue;
        if (sd.exists(plJson.c_str())) {
            FsFile f = sd.open(plJson.c_str(), FILE_OPEN_READ);
            if (f) {
                size_t sz = f.size();
                if (sz > 0 && sz < 131072) {
                    char* buf = psramFound() ? (char*)ps_malloc(sz + 1) : (char*)malloc(sz + 1);
                    if (buf) {
                        size_t n = f.read((uint8_t*)buf, sz);
                        buf[n] = '\0';
                        char* js = buf;
                        while (*js && *js != '{') js++;
                        SpiRamJsonDocument doc(sz + 2048);   // Golden Rule: JSON scratch lives in PSRAM
                        if (!deserializeJson(doc, js) && doc.is<JsonObject>()) {
                            for (size_t i = 0; i < playlists.size(); i++) {
                                if (!playlists[i].startsWith(prefix)) continue;
                                String leaf = extractPlaylistLeaf(playlists[i]);
                                if (leaf.isEmpty()) continue;
                                JsonVariant e = doc[leaf.c_str()];
                                if (!e.isNull() && e["count"].is<int>() && e["count"].as<int>() > 0) {
                                    playlistWeights[i] = (uint32_t)e["count"].as<int>();
                                }
                            }
                        }
                        free(buf);
                    }
                }
                f.close();
            }
        }
    }
}

uint32_t GifEngine::pathHash(const char* s) {
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}

// True when this file is inside the window of recent plays. The window never covers more than half
// of a folder, so small folders keep playing and only genuine near-repeats are skipped.
bool GifEngine::playedRecently(uint32_t h, size_t folderFiles) {
    if (!recentHashes || recentCount == 0 || folderFiles < 8) return false;
    uint32_t window = (folderFiles * 3) / 4;   // never the whole folder, so a pick is always possible
    if (window > recentCount) window = recentCount;
    if (window > recentCap) window = recentCap;
    for (uint32_t back = 1; back <= window; back++) {
        uint16_t idx = (uint16_t)((recentHead + recentCap - back) % recentCap);
        if (recentHashes[idx] == h) return true;
    }
    return false;
}

void GifEngine::rememberPlayed(uint32_t h) {
    if (!recentHashes) {
        if (BoardProfile::currentMemoryTier() == MemoryTier::EXPANDED && psramFound()) {
            recentCap = RECENT_MAX;
            recentHashes = (uint32_t*)ps_malloc(recentCap * sizeof(uint32_t));
            if (recentHashes) {
                memset(recentHashes, 0, recentCap * sizeof(uint32_t));
                recentCount = 0;
                recentHead = 0;
            } else {
                recentCap = STATIC_RECENT_CAP;
                recentHashes = s_sharedRecentHashes;
                recentCount = s_sharedRecentCount;
                recentHead = s_sharedRecentHead;
            }
        } else {
            recentCap = STATIC_RECENT_CAP;
            recentHashes = s_sharedRecentHashes;
            recentCount = s_sharedRecentCount;
            recentHead = s_sharedRecentHead;
        }
    }
    recentHashes[recentHead] = h;
    recentHead = (uint16_t)((recentHead + 1) % recentCap);
    if (recentCount < recentCap) recentCount++;
    if (recentHashes == s_sharedRecentHashes) {
        s_sharedRecentCount = recentCount;
        s_sharedRecentHead = recentHead;
    }
}

int GifEngine::pickPlaylistIndex() {
    if (playlists.empty()) return -1;
    if (playlistWeights.size() != playlists.size() || millis() - playlistWeightsLoadedMs > 600000UL) {
        refreshPlaylistWeights();
    }
    uint32_t total = 0;
    for (uint32_t w : playlistWeights) total += w;
    if (total == 0) return random(playlists.size());
    uint32_t r = (uint32_t)random(total);
    for (size_t i = 0; i < playlistWeights.size(); i++) {
        if (r < playlistWeights[i]) return (int)i;
        r -= playlistWeights[i];
    }
    return (int)playlists.size() - 1;
}

static bool readCleanIndexLine(FsFile& file, char* buf, size_t maxLen) {
    if (!file.available()) return false;
    size_t idx = 0;
    while (file.available()) {
        int c = file.read();
        if (c < 0) break;
        if (c == '\n' || c == '\r') {
            if (idx > 0) break; // Finished reading a non-empty line
            continue; // Skip leading empty lines or \r\n sequences
        }
        if (idx < maxLen - 1) {
            buf[idx++] = (char)c;
        }
    }
    buf[idx] = '\0';
    if (idx == 0) return false;

    // Trim leading whitespace & control characters
    char* start = buf;
    while (*start && ((uint8_t)*start <= 32 || (uint8_t)*start > 126)) {
        start++;
    }
    // Trim trailing whitespace & control characters
    char* end = buf + idx - 1;
    while (end >= start && ((uint8_t)*end <= 32 || (uint8_t)*end > 126)) {
        *end = '\0';
        end--;
    }
    if (start != buf) {
        memmove(buf, start, strlen(start) + 1);
    }
    if (buf[0] == '\0') return false;
    if (isMacJunk(buf)) return false;
    if (strstr(buf, "._") != nullptr || strstr(buf, "System Volume") != nullptr) return false;
    return true;
}

bool GifEngine::pickNextCandidate(char* outPath, size_t outMaxLen, bool& outIsPng, bool& outIsRaw) {
    if (!outPath || outMaxLen == 0) return false;
    outPath[0] = '\0';
    outIsPng = false;
    outIsRaw = false;

    if (playlists.empty()) return false;

    int attempts = 0;
    while (attempts < 5 && !m_stopPreload.load(std::memory_order_acquire)) {
        attempts++;
        if (m_stopPreload.load(std::memory_order_acquire)) return false;
        int pIndex = pickPlaylistIndex();
        if (pIndex < 0) return false;
        String pPath = playlists[pIndex];

        String indexPath = pPath + "/index.txt";
        indexPath.replace("//", "/");
        char selectedFile[128] = {0};
        size_t totalValidEntries = 0;
        bool sdAccessOk = false;

        {
            SdLockGuard guard(pdMS_TO_TICKS(1500));
            if (guard) {
                sdAccessOk = true;
                if (sd.exists(indexPath.c_str())) {
                    FsFile indexFile = sd.open(indexPath.c_str(), FILE_OPEN_READ);
                    if (indexFile && indexFile.size() > 0) {
                        char lineBuf[128];
                        // If folder count is already known from playlists.json or previous pass, skip Pass 1 entirely!
                        if (pIndex < (int)playlistWeights.size() && playlistWeights[pIndex] > 0) {
                            totalValidEntries = playlistWeights[pIndex];
                        } else {
                            // Pass 1: Count valid lines once (zero heap allocation)
                            while (indexFile.available()) {
                                if (readCleanIndexLine(indexFile, lineBuf, sizeof(lineBuf))) {
                                    totalValidEntries++;
                                }
                            }
                            if (pIndex < (int)playlistWeights.size() && totalValidEntries > 0) {
                                playlistWeights[pIndex] = totalValidEntries;
                            }
                        }

                        if (totalValidEntries > 0) {
                            // Pass 2: Pick a random line and seek to it (trying up to 4 picks if recently played)
                            size_t chosenIdx = (size_t)random(totalValidEntries);
                            bool recounted = false;
                            for (int retry = 0; retry < 4; retry++) {
                                indexFile.seek(0);
                                size_t currentValid = 0;
                                bool found = false;
                                while (indexFile.available()) {
                                    if (readCleanIndexLine(indexFile, lineBuf, sizeof(lineBuf))) {
                                        if (currentValid == chosenIdx) {
                                            strncpy(selectedFile, lineBuf, sizeof(selectedFile) - 1);
                                            selectedFile[sizeof(selectedFile) - 1] = '\0';
                                            found = true;
                                            break;
                                        }
                                        currentValid++;
                                    }
                                }
                                if (!found && !recounted && currentValid > 0 && currentValid < totalValidEntries) {
                                    // The cached count (playlists.json) is larger than this index.txt, e.g. after an
                                    // interrupted index write. A pick past the end would otherwise leave selectedFile
                                    // empty and fall through to the full directory scan below, which holds the SD lock
                                    // for tens of seconds on a large folder. Re-pick within the lines that exist.
                                    LOGW("GifEngine", "%s/index.txt has %u entries but playlists.json lists %u; using the index count.",
                                         pPath.c_str(), (unsigned)currentValid, (unsigned)totalValidEntries);
                                    totalValidEntries = currentValid;
                                    if (pIndex < (int)playlistWeights.size()) playlistWeights[pIndex] = currentValid;
                                    recounted = true;
                                    chosenIdx = (size_t)random(totalValidEntries);
                                    retry--;
                                    continue;
                                }
                                if (totalValidEntries <= 1) break;
                                String candidate = pPath + "/" + selectedFile;
                                candidate.replace("//", "/");
                                if (candidate != lastPlayedGif && !playedRecently(pathHash(candidate.c_str()), totalValidEntries)) {
                                    break; // Found fresh pick
                                }
                                chosenIdx = (size_t)random(totalValidEntries);
                            }
                        }
                        indexFile.close();
                    }
                }
            }
        }

        if (m_stopPreload.load(std::memory_order_acquire)) return false;

        // Single-folder directory scan fallback if index.txt is not found or empty (v3.1.0 compatibility).
        // Keep subDirs off the task stack: on non-PSRAM esp32dev `gif_preload` runs with a 4 KB stack,
        // and a fixed 2 KB 2D stack array pushed stack usage over the canary during SdFat I/O.
        std::vector<String> subDirs;
        if (selectedFile[0] == '\0') {
            SdLockGuard guard(pdMS_TO_TICKS(1500));
            if (guard) {
                sdAccessOk = true;
                FsFile pDir = sd.open(pPath.c_str(), FILE_OPEN_READ);
                if (pDir && isDirectory(pDir)) {
                    FsFile fileEntry;
                    size_t scanCount = 0;
                    char nameBuf[128];
                    while (getNextFile(pDir, fileEntry)) {
                        if (!getFileNameBuffer(fileEntry, nameBuf, sizeof(nameBuf))) continue;
                        char* baseName = strrchr(nameBuf, '/');
                        baseName = baseName ? (baseName + 1) : nameBuf;
                        if (baseName[0] == '\0' || isMacJunk(baseName)) continue;

                        if (isDirectory(fileEntry)) {
                            if (subDirs.size() < 16) {
                                String subPath = pPath;
                                subPath += "/";
                                subPath += baseName;
                                subDirs.push_back(subPath);
                            }
                        } else if (strstr(baseName, "._") == nullptr && strstr(baseName, "System Volume") == nullptr) {
                            size_t nlen = strlen(baseName);
                            if (nlen >= 4) {
                                const char* ext = baseName + nlen - 4;
                                if (strcasecmp(ext, ".gif") == 0 || strcasecmp(ext, ".png") == 0 || strcasecmp(ext, ".raw") == 0) {
                                    scanCount++;
                                    // Reservoir sampling (Algorithm R)
                                    if (random(scanCount) == 0) {
                                        strncpy(selectedFile, baseName, sizeof(selectedFile) - 1);
                                        selectedFile[sizeof(selectedFile) - 1] = '\0';
                                    }
                                }
                            }
                        }
                    }
                    pDir.close();
                    totalValidEntries = scanCount;
                }
            }
        }

        // If pPath had no flat files but contained subdirectories, expand them:
        if (selectedFile[0] == '\0' && !subDirs.empty()) {
            playlists.erase(playlists.begin() + pIndex);
            for (const auto& subPath : subDirs) {
                playlists.push_back(subPath);
            }
            playlistWeights.clear();
            refreshPlaylistWeights();
            attempts++;
            continue;
        }

        String targetPath = "";
        if (selectedFile[0] != '\0') {
            targetPath = pPath + "/" + selectedFile;
        }

        if (targetPath.length() == 0) {
            if (sdAccessOk && playlists.size() > 1) {
                LOGW("GifEngine", "No valid files or index.txt found in %s. Removing from active playlists.", pPath.c_str());
                playlists.erase(playlists.begin() + pIndex);
                if (pIndex < (int)playlistWeights.size()) playlistWeights.erase(playlistWeights.begin() + pIndex);
            }
            attempts++;
            continue;
        }

        targetPath.replace("//", "/");
        if (targetPath.indexOf("._") == -1 && targetPath.indexOf("System Volume") == -1) {
            strncpy(outPath, targetPath.c_str(), outMaxLen - 1);
            outPath[outMaxLen - 1] = '\0';
            outIsPng = targetPath.endsWith(".png") || targetPath.endsWith(".PNG");
            outIsRaw = targetPath.endsWith(".raw") || targetPath.endsWith(".RAW");
            return true;
        }
        attempts++;
    }
    return false;
}

void GifEngine::loadNextFileInPlaylist() {
    if (playlists.empty()) {
        stop();
        return;
    }

    if (!ensureGifDecoder() || !ensureCanvasBuffer()) {
        LOGW("GifEngine", "GIF decoder or canvas buffer allocation failed. Skipping.");
        stop();
        return;
    }

    // Core 0 is picking or reading the next file (or is asked to now). Picking here as well would make
    // Core 1 wait on the SD lock the preload task holds — and at slot entry it would run the whole
    // pick+load synchronously inside one render call, stalling the display for seconds. So wait bounded:
    // with a GIF on screen keep it looping; at slot entry hold the previous frame until the swap.
    if (playlistMode && remainingGifsToPlay != 0 &&
        !m_preloadExited.load(std::memory_order_acquire) &&
        !m_preloaded.ready.load(std::memory_order_acquire)) {
        if (!m_waitingForPreload) {
            m_waitingForPreload = true;
            m_preloadWaitStartMs = millis();
            // Arm the preload for the first file of an activation; within a slot the trigger was
            // already set by the previous swap, and a redundant trigger is a no-op once ready.
            m_preloadTrigger.store(true, std::memory_order_release);
        }
        if (millis() - m_preloadWaitStartMs < kPreloadWaitMs) {
            if (isPlaying && !isRaw && !isPng && gif && s_sharedGifDecoderOwner == this) gif->reset();
            return;
        }
    }
    m_waitingForPreload = false;

    if (remainingGifsToPlay > 0) {
        remainingGifsToPlay--;
    } else if (remainingGifsToPlay == 0) {
        stop();
        return;
    }

    // Fast-path: Check if Core 0 already preloaded the next GIF
    if (m_preloaded.ready.load(std::memory_order_acquire)) {
#if !defined(ESP32) || defined(BOARD_HAS_PSRAM)
        if (m_hasPsram && m_preloaded.buffer != nullptr) {
            stop();

            psramBuffer = m_preloaded.buffer;
            psramBufferSize = m_preloaded.size;
            String chosenPath = String(m_preloaded.path);

            m_preloaded.buffer = nullptr;
            m_preloaded.size = 0;
            m_preloaded.ready.store(false, std::memory_order_release);

            if (ensureGifDecoder()) {
                releaseSharedGifDecoderFromOtherOwner();
                if (gif->open(psramBuffer, psramBufferSize, GIFDraw)) {
                    s_sharedGifDecoderOwner = this;
                    updateFitGeometry(gif->getCanvasWidth(), gif->getCanvasHeight());
                    LOGI("GifEngine", "Preloaded GIF swapped in <1ms: %s (%zu bytes)", chosenPath.c_str(), psramBufferSize);
                    if (matrix) {
                        if (matrix->hasCanvas() && matrix->getRotation() == 0) {
                            matrix->clear(0);
                        } else if (m_privateCanvasBuffer) {
                            memset(m_privateCanvasBuffer, 0, (size_t)matrix->width() * matrix->height() * sizeof(uint16_t));
                            invalidateShadows();
                        }
                    }
                    isRaw = false;
                    isPng = false;
                    isPlaying = true;
                    playlistMode = true;
                    gifLastFrameTime = 0;
                    gifCurrentDelay = 0;
                    lastPlayedGif = chosenPath;
                    rememberPlayed(pathHash(chosenPath.c_str()));
                    m_preloadTrigger.store(true, std::memory_order_release);
                    return;
                }
            }
            freePsramBuffer();
        } else
#endif
        if (m_preloaded.path[0] != '\0') {
            char nextPath[128];
            strncpy(nextPath, m_preloaded.path, sizeof(nextPath) - 1);
            nextPath[sizeof(nextPath) - 1] = '\0';
            m_preloaded.ready.store(false, std::memory_order_release);
            if (playGif(nextPath)) {
                playlistMode = true;
                lastPlayedGif = String(nextPath);
                rememberPlayed(pathHash(nextPath));
                m_preloadTrigger.store(true, std::memory_order_release);
                return;
            }
        }
    }

    // Fallback: Pick candidate synchronously (Pass 1 line-count skipped if cached)
    char candidate[128] = {0};
    bool isPngCand = false;
    bool isRawCand = false;
    if (pickNextCandidate(candidate, sizeof(candidate), isPngCand, isRawCand)) {
        if (playGif(candidate)) {
            playlistMode = true;
            lastPlayedGif = String(candidate);
            rememberPlayed(pathHash(candidate));
            m_preloadTrigger.store(true, std::memory_order_release);
            return;
        } else if (!gif) {
            LOGE("GifEngine", "Aborting playlist playback due to allocation failure.");
            stop();
            playlistMode = false;
            return;
        }
    }

    // Fallback if empty or invalid after attempts
    stop();
    playlistMode = false;
}

void GifEngine::stop() {
    m_pngFreshInSurfaceCanvas = false;
    if (isPlaying) {
        {
            SdLockGuard guard(pdMS_TO_TICKS(500));
            if (guard) {
                if (!isRaw && !isPng && gif && s_sharedGifDecoderOwner == this) {
                    gif->close();
                    s_sharedGifDecoderOwner = nullptr;
                }
                if (currentFile) currentFile.close();
            }
        }
        isPlaying = false;
    }
    playlistMode = false;
    hasPendingPlaylists = false;
    m_completedLoops.store(0U, std::memory_order_release);
    freePsramBuffer();
    // The preloaded next file is deliberately kept: loadNextFileInPlaylist() calls stop() right before
    // swapping it in, and the preload task may be writing m_preloaded while it is not ready. It is freed
    // where Core 1 owns it (ready == true) or after the preload task has exited.
}

bool GifEngine::loop() {
    instance = this;
    if (hasPendingPlaylists) {
        stop();
        playlists = pendingPlaylists;
        playlistWeights.clear();   // re-read the folder sizes for the new set
        // A file preloaded for a folder outside the new playlist set must not play after the switch.
        // One from a folder still in the set is kept and swapped in instantly, so re-entering a gifs
        // slot does not stall Core 1 on a synchronous pick+load. Core 1 owns m_preloaded once it is
        // ready, so it can be inspected and dropped here without racing the preload task.
        if (m_preloaded.ready.load(std::memory_order_acquire) && !preloadMatchesPlaylists()) {
            freePreloadBuffer();
        }
        playlistMode = true;
        hasPendingPlaylists = false;
        loadNextFileInPlaylist();
        return true;
    }

    if (!isPlaying) {
        if (playlistMode) loadNextFileInPlaylist();
        return false;
    }

    if (isRaw) {
        return playRawFrame();
    } else if (isPng) {
        if (!matrix) return false;
        if (!matrix->hasCanvas() || matrix->getRotation() != 0) {
            if (m_privateCanvasBuffer) {
                canvasBuffer = m_privateCanvasBuffer;
                blitCanvas();
                canvasBuffer = nullptr;
            }
        }
        if (millis() - pngShowStartTime > pngHoldDurationMs) {
            if (playlistMode) {
                loadNextFileInPlaylist();
                return true; // We switched image, flip required
            } else {
                pngShowStartTime = millis(); // Loop single file
            }
        }
        return true; // Continuously render static PNG onto alternating DMA framebuffers
    } else {
        if (!playlistMode && !(gif != nullptr && s_sharedGifDecoderOwner == this) && lastPlayedGif.length() > 0) {
            const uint32_t prevLoops = m_completedLoops.load(std::memory_order_acquire);
            String reopenPath = lastPlayedGif;
            FsFile reopenedPre;
            if (currentFile) {
                moveFsFile(reopenedPre, currentFile);
            }
            if (!playGif(reopenPath.c_str(), reopenedPre ? &reopenedPre : nullptr) ||
                !(gif != nullptr && s_sharedGifDecoderOwner == this)) {
                isPlaying = false;
                return false;
            }
            m_completedLoops.store(prevLoops, std::memory_order_release);
        }

        if (millis() - gifLastFrameTime < gifCurrentDelay) return false;
        // Advance target time by the intended delay.
        // If we're lagging severely (e.g. CPU stall > 100ms), snap to current time to avoid fast-forwarding
        gifLastFrameTime += gifCurrentDelay;
        if (millis() - gifLastFrameTime > 100) {
            gifLastFrameTime = millis();
        }
        
        unsigned long startDecode = millis();
        uint32_t decodeStartUs = micros();
        int delayMs = 0;
        int result = 0;
        const bool ownsDecoder = (gif != nullptr && s_sharedGifDecoderOwner == this);

        if (matrix && matrix->hasCanvas() && matrix->getRotation() == 0) {
            ScopedCanvasGuard guard(matrix);
            if (guard.isValid()) {
                canvasBuffer = guard.data();
                m_borrowedSurfaceCanvas = true;
                result = ownsDecoder ? gif->playFrame(false, &delayMs, (void*)this) : 0;
                guard.markDrawnAndRelease();
                canvasBuffer = nullptr;
                m_borrowedSurfaceCanvas = false;
                g_renderStats.gifBlitMicros += 1;
                g_renderStats.gifPixelsWritten += (uint32_t)(matrix->width() * matrix->height());
                g_renderStats.gifPixelsTotal += (uint32_t)(matrix->width() * matrix->height());
                g_renderStats.gifFrames++;
            }
        } else {
            ensureCanvasBuffer();
            canvasBuffer = m_privateCanvasBuffer;
            m_borrowedSurfaceCanvas = false;
            result = ownsDecoder ? gif->playFrame(false, &delayMs, (void*)this) : 0;
            blitCanvas();
            canvasBuffer = nullptr;
        }

        g_renderStats.gifDecodeMicros += micros() - decodeStartUs;
        unsigned long decodeTime = millis() - startDecode;
        
        // Respect native GIF framerate up to 62 FPS (16ms per frame).
        // 0ms delay GIFs default to 100ms (10 FPS) per GIF standard.
        if (delayMs <= 0) {
            delayMs = 100; // Standard fallback for 0ms delay GIFs
        } else if (delayMs < 16) {
            delayMs = 16;  // Cap at ~62 FPS to match display panel refresh rate
        }
        
        if (m_speedMultiplier > 0.05f) {
            delayMs = (int)((float)delayMs / m_speedMultiplier);
            if (delayMs < 16) delayMs = 16;
        }
        gifCurrentDelay = delayMs;
        
        static unsigned long lastLog = 0;
        if (millis() - lastLog > 2000) {
            LOGD("GifEngine", "Frame: delayMs=%d, decodeTime=%lums", delayMs, decodeTime);
            lastLog = millis();
        }
        
        if (result <= 0) {
            // End of GIF or error
            if (playlistMode) {
                loadNextFileInPlaylist();
            } else if (ownsDecoder) {
                m_completedLoops.fetch_add(1U, std::memory_order_acq_rel);
                gif->reset(); // Loop single file
            } else if (lastPlayedGif.length() > 0) {
                const uint32_t prevLoops = m_completedLoops.load(std::memory_order_acquire);
                String reopenPath = lastPlayedGif;
                if (playGif(reopenPath.c_str())) {
                    m_completedLoops.store(prevLoops + 1U, std::memory_order_release);
                }
            }
        }
        return true; // Frame decoded, requires flip
    }
}


bool GifEngine::playRawFrame() {
    instance = this;
    if (millis() - rawLastFrameTime < 50) return false; // ~20 FPS limit for raw files
    rawLastFrameTime = millis();
    
    if (!currentFile) return false;
    
    int w = matrix->width();
    int h = matrix->height();
    int bytesToRead = w * h * 2;
    
    uint8_t buffer[1024]; // Stack buffer
    
    int bytesReadTotal = 0;
    int y = 0;
    int x = 0;
    
    while (bytesReadTotal < bytesToRead) {
        int toRead = min((int)sizeof(buffer), bytesToRead - bytesReadTotal);
        int read = currentFile.read(buffer, toRead);
        if (read <= 0) break;
        
        // Draw directly to matrix
        for (int i = 0; i < read; i += 2) {
            uint16_t color = buffer[i] | (buffer[i+1] << 8); // Little endian
            matrix->drawPixel(x, y, color);
            x++;
            if (x >= w) {
                x = 0;
                y++;
            }
        }
        bytesReadTotal += read;
    }
    
    if (bytesReadTotal < bytesToRead) {
        // End of file
        if (playlistMode) {
            loadNextFileInPlaylist();
        } else {
            currentFile.seek(0); // Loop single file
        }
    }
    return true;
}

// --- AnimatedGIF Callbacks ---

void* GifEngine::GIFOpenFile(const char *fname, int32_t *pSize) {
    if (!instance) return nullptr;
    SdLockGuard guard(pdMS_TO_TICKS(500));
    if (instance->m_pendingPreopenedFile && *(instance->m_pendingPreopenedFile)) {
        moveFsFile(instance->currentFile, *(instance->m_pendingPreopenedFile));
        instance->m_pendingPreopenedFile = nullptr;
        instance->currentFile.seek(0);
    } else {
        instance->currentFile = sd.open(fname, FILE_OPEN_READ);
    }
    if (instance->currentFile) {
        *pSize = instance->currentFile.size();
        return (void*)&instance->currentFile;
    }
    return nullptr;
}

void GifEngine::GIFCloseFile(void *pHandle) {
    FsFile *f = static_cast<FsFile *>(pHandle);
    if (f && *f) {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        f->close();
    }
}

// NOTE (Core 1 hot-path, zero-mutex invariant): these callbacks are invoked synchronously by
// AnimatedGIF, both from gif.open() - which already runs under sdMutex - and from playFrame() on
// the Core 1 render path. sdMutex is a non-recursive FreeRTOS mutex, so taking it here would
// self-deadlock during open and would break the lock-free render contract during playback.
// Ownership is coarse-grained instead: the streaming FsFile handle belongs exclusively to Core 1
// for the whole lifetime of the playback session.
int32_t GifEngine::GIFReadFile(GIFFILE *pFile, uint8_t *pBuf, int32_t iLen) {
    FsFile *f = static_cast<FsFile *>(pFile->fHandle);
    if (!f || !*f) return 0;

    SdLockGuard guard(pdMS_TO_TICKS(100));
    if (!guard) return 0;

    int32_t iBytesRead = f->read(pBuf, iLen);
    if (iBytesRead < 0) iBytesRead = 0;
    pFile->iPos = f->position();
    return iBytesRead;
}

int32_t GifEngine::GIFSeekFile(GIFFILE *pFile, int32_t iPosition) {
    FsFile *f = static_cast<FsFile *>(pFile->fHandle);
    if (!f || !*f) return 0;

    SdLockGuard guard(pdMS_TO_TICKS(100));
    if (!guard) return 0;

    f->seek(iPosition);
    pFile->iPos = f->position();
    return pFile->iPos;
}

void GifEngine::GIFDraw(GIFDRAW *pDraw) {
    GifEngine* self = static_cast<GifEngine*>(pDraw->pUser);
    if (!self) self = instance;
    if (!self || !self->matrix) return;
    
    // Placement was computed when the file opened (updateFitGeometry); nothing per scanline.
    const int scaleX = self->m_fitScaleX;
    const int scaleY = self->m_fitScaleY;
    const int offsetX = self->m_fitOffX;
    const int offsetY = self->m_fitOffY;
    const int mw = self->matrix->width();
    const int mh = self->matrix->height();

    uint8_t *s = pDraw->pPixels;
    uint16_t *usPalette = pDraw->pPalette;
    const int iWidth = pDraw->iWidth;
    const int y = pDraw->iY + pDraw->y;

    if (!self->m_fitIntegerScale) {
        int dy0 = 0, dy1 = 0;
        if (!core::drawing::mapSourceSpanToDest(y, self->m_srcH, self->m_fitDstH, offsetY, dy0, dy1)) {
            return;
        }
        if (dy0 < 0) dy0 = 0;
        if (dy1 > mh) dy1 = mh;
        if (dy0 >= dy1) return;

        const bool hasTrans = (pDraw->ucHasTransparency != 0);
        const uint8_t ucTransparent = pDraw->ucTransparent;
        for (int x = 0; x < iWidth; ++x) {
            const uint8_t c = *s++;
            if (hasTrans && c == ucTransparent) continue;
            int dx0 = 0, dx1 = 0;
            if (!core::drawing::mapSourceSpanToDest(pDraw->iX + x, self->m_srcW, self->m_fitDstW, offsetX, dx0, dx1)) {
                continue;
            }
            if (dx0 < 0) dx0 = 0;
            if (dx1 > mw) dx1 = mw;
            if (dx0 >= dx1) continue;
            const uint16_t color = usPalette[c];
            if (self->canvasBuffer) {
                for (int py = dy0; py < dy1; ++py) {
                    uint16_t* row = self->canvasBuffer + py * mw;
                    for (int px = dx0; px < dx1; ++px) {
                        row[px] = color;
                    }
                }
            } else {
                self->matrix->fillRect(dx0, dy0, dx1 - dx0, dy1 - dy0, color);
            }
        }
        return;
    }

    const int baseY = offsetY + y * scaleY;
    if (pDraw->ucHasTransparency) {
        uint8_t c, ucTransparent = pDraw->ucTransparent;
        for (int x = 0; x < iWidth; x++) {
            c = *s++;
            if (c != ucTransparent) {
                int px = offsetX + (pDraw->iX + x) * scaleX;
                if (scaleX == 1 && scaleY == 1) {
                    if (px >= 0 && px < mw && baseY >= 0 && baseY < mh) {
                        if (self->canvasBuffer) {
                            self->canvasBuffer[baseY * mw + px] = usPalette[c];
                        } else {
                            self->matrix->drawPixel(px, baseY, usPalette[c]);
                        }
                    }
                } else {
                    if (self->canvasBuffer) {
                        for (int sy = 0; sy < scaleY; sy++) {
                            for (int sx = 0; sx < scaleX; sx++) {
                                if (px+sx >= 0 && px+sx < mw && baseY+sy >= 0 && baseY+sy < mh)
                                    self->canvasBuffer[(baseY + sy) * mw + (px + sx)] = usPalette[c];
                            }
                        }
                    } else {
                        self->matrix->fillRect(px, baseY, scaleX, scaleY, usPalette[c]);
                    }
                }
            }
        }
    } else {
        for (int x = 0; x < iWidth; x++) {
            uint16_t color = usPalette[*s++];
            int px = offsetX + (pDraw->iX + x) * scaleX;
            if (scaleX == 1 && scaleY == 1) {
                if (px >= 0 && px < mw && baseY >= 0 && baseY < mh) {
                    if (self->canvasBuffer) {
                        self->canvasBuffer[baseY * mw + px] = color;
                    } else {
                        self->matrix->drawPixel(px, baseY, color);
                    }
                }
            } else {
                if (self->canvasBuffer) {
                    for (int sy = 0; sy < scaleY; sy++) {
                        for (int sx = 0; sx < scaleX; sx++) {
                            if (px+sx >= 0 && px+sx < mw && baseY+sy >= 0 && baseY+sy < mh)
                                self->canvasBuffer[(baseY + sy) * mw + (px + sx)] = color;
                        }
                    }
                } else {
                    self->matrix->fillRect(px, baseY, scaleX, scaleY, color);
                }
            }
        }
    }
}

void GifEngine::drawScaledRgb565Row(int y, int iWidth, const uint16_t* linePixels) {
    if (!matrix || !linePixels || iWidth <= 0) return;

    const int scaleX = m_fitScaleX;
    const int scaleY = m_fitScaleY;
    const int offsetX = m_fitOffX;
    const int offsetY = m_fitOffY;
    const int mW = matrix->width();
    const int mH = matrix->height();

    if (!m_fitIntegerScale) {
        int dy0 = 0, dy1 = 0;
        if (!core::drawing::mapSourceSpanToDest(y, m_srcH, m_fitDstH, offsetY, dy0, dy1)) {
            return;
        }
        if (dy0 < 0) dy0 = 0;
        if (dy1 > mH) dy1 = mH;
        if (dy0 >= dy1) return;

        for (int x = 0; x < iWidth; ++x) {
            int dx0 = 0, dx1 = 0;
            if (!core::drawing::mapSourceSpanToDest(x, m_srcW, m_fitDstW, offsetX, dx0, dx1)) {
                continue;
            }
            if (dx0 < 0) dx0 = 0;
            if (dx1 > mW) dx1 = mW;
            if (dx0 >= dx1) continue;
            const uint16_t color = linePixels[x];
            if (canvasBuffer) {
                for (int py = dy0; py < dy1; ++py) {
                    uint16_t* row = canvasBuffer + py * mW;
                    for (int ppx = dx0; ppx < dx1; ++ppx) {
                        row[ppx] = color;
                    }
                }
            } else {
                matrix->fillRect(dx0, dy0, dx1 - dx0, dy1 - dy0, color);
            }
        }
        return;
    }

    const int baseY = offsetY + y * scaleY;
    for (int x = 0; x < iWidth; x++) {
        uint16_t color = linePixels[x];
        int px = offsetX + x * scaleX;
        if (scaleX == 1 && scaleY == 1) {
            if (px >= 0 && px < mW && baseY >= 0 && baseY < mH) {
                if (canvasBuffer) canvasBuffer[baseY * mW + px] = color;
                else matrix->drawPixel(px, baseY, color);
            }
        } else {
            for (int dy = 0; dy < scaleY; dy++) {
                int py = baseY + dy;
                if (py < 0 || py >= mH) continue;
                for (int dx = 0; dx < scaleX; dx++) {
                    int ppx = px + dx;
                    if (ppx < 0 || ppx >= mW) continue;
                    if (canvasBuffer) canvasBuffer[py * mW + ppx] = color;
                }
            }
            if (!canvasBuffer) matrix->fillRect(px, baseY, scaleX, scaleY, color);
        }
    }
}

#if defined(HARDWARE_PROFILE_ESP32_DEV)

bool GifEngine::litePngRowCallback(int y, int width, const uint16_t* rgb565Row, void* userCtx) {
    GifEngine* self = static_cast<GifEngine*>(userCtx);
    if (!self) self = instance;
    if (!self || !self->matrix || !rgb565Row || width <= 0) return false;
    self->drawScaledRgb565Row(y, width, rgb565Row);
    return true;
}

#else

// --- PNGdec callbacks (static .png assets on PSRAM boards, mirrors GIF callbacks above) ---

void* GifEngine::PNGOpenFile(const char *fname, int32_t *pSize) {
    if (instance) {
        if (instance->m_pendingPreopenedFile && *(instance->m_pendingPreopenedFile)) {
            moveFsFile(instance->pngFile, *(instance->m_pendingPreopenedFile));
            instance->m_pendingPreopenedFile = nullptr;
            instance->pngFile.seek(0);
        } else {
            instance->pngFile = sd.open(fname, FILE_OPEN_READ);
        }
        if (instance->pngFile) {
            *pSize = instance->pngFile.size();
            return (void*)&instance->pngFile;
        }
    }
    return nullptr;
}

void GifEngine::PNGCloseFile(void *pHandle) {
    FsFile *f = static_cast<FsFile *>(pHandle);
    if (f && *f) f->close();
}

int32_t GifEngine::PNGReadFile(PNGFILE *pFile, uint8_t *pBuf, int32_t iLen) {
    FsFile *f = static_cast<FsFile *>(pFile->fHandle);
    if (!f || !*f) return 0;

    SdLockGuard guard(pdMS_TO_TICKS(100));
    if (!guard) return 0;

    int32_t iBytesRead = f->read(pBuf, iLen);
    pFile->iPos = f->position();
    return iBytesRead;
}

int32_t GifEngine::PNGSeekFile(PNGFILE *pFile, int32_t iPosition) {
    FsFile *f = static_cast<FsFile *>(pFile->fHandle);
    if (!f || !*f) return 0;

    SdLockGuard guard(pdMS_TO_TICKS(100));
    if (!guard) return 0;

    f->seek(iPosition);
    pFile->iPos = f->position();
    return pFile->iPos;
}

int GifEngine::PNGDrawCallback(PNGDRAW *pDraw) {
    GifEngine* self = static_cast<GifEngine*>(pDraw ? pDraw->pUser : nullptr);
    if (!self) self = instance;
    if (!self || !self->matrix || !self->png || !pDraw) return 0;

    // Hard bounds check BEFORE getLineAsRGB565: PNGdec writes `pDraw->iWidth` uint16_t pixels
    // unconditionally into `lineBuffer`, which would overflow `.bss` on >512px PNGs.
    static constexpr int kMaxLinePixels = 512;
    if (pDraw->iWidth <= 0 || pDraw->iWidth > kMaxLinePixels) {
        return 0;
    }

    static uint16_t lineBuffer[kMaxLinePixels];
    const int iWidth = pDraw->iWidth;

    // Composite alpha / tRNS pixels onto pure black (0x00000000) rather than white/file bKGD (0xffffffff).
    self->png->getLineAsRGB565(pDraw, lineBuffer, PNG_RGB565_LITTLE_ENDIAN, 0x00000000U);
    self->drawScaledRgb565Row(pDraw->y, iWidth, lineBuffer);
    return 1;
}

#endif

EngineDescriptor GifEngineDescriptorHandler::getDescriptor() const {
    EngineDescriptor desc_gifs;
    desc_gifs.metadata = {"gifs", "GIF Player", "media", FIRMWARE_VERSION};
    desc_gifs.capabilities.realtime = true;
    desc_gifs.capabilities.selfPaced = true;
    desc_gifs.requirements.needsAudio = false;
    desc_gifs.requirements.needsNetwork = false;
    desc_gifs.requirements.needsSd = true;
    desc_gifs.requirements.targetFps = 60;
    desc_gifs.requirements.prefersDoubleBuffer = true;
    desc_gifs.requirements.supportsSingleBuffer = true;
    desc_gifs.requirements.internalPersistentBytes = 0;
    desc_gifs.requirements.minFreeInternalHeapBytes = 25000;
    desc_gifs.requirements.internalContiguousBytes = 24500;
    desc_gifs.requirements.shadowBytesPerFrame = 0;
    desc_gifs.schema.fields = {
        ConfigField("folder", ConfigType::LIST, "Playlists", "Active GIF playlists", "all", false, "", "", "", "", "/api/playlists", true, "", ValidationPolicy::Accept),
        ConfigField("speed_multiplier", ConfigType::FLOAT, "Speed Multiplier", "Playback speed factor", "1.0", false, "0.25", "3.0", "0.25", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("shuffle", ConfigType::BOOLEAN, "Shuffle", "Randomize animation order", "true", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault)
    };
    desc_gifs.factory = []() { return std::unique_ptr<IEngine>(new GifEngine()); };
    return desc_gifs;
}

