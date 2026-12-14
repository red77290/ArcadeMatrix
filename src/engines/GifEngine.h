/**
 * @file GifEngine.h
 * @brief Handles playback of Animated GIFs, raw pixel sequences, and static PNG images.
 * 
 * Uses the AnimatedGIF library to decode and render GIF files, and PNGdec (same author,
 * bitbank2, near-identical open/read/seek/draw callback API) for static .png assets, directly
 * from the SD card onto the I2S DMA Matrix. Supports playlists and randomized playback.
 */
#pragma once
#include <Arduino.h>
#include <atomic>
#include <AnimatedGIF.h>
#ifdef INTELSHORT
#undef INTELSHORT
#endif
#ifdef INTELLONG
#undef INTELLONG
#endif
#if !defined(HARDWARE_PROFILE_ESP32_DEV)
#include <PNGdec.h>
#endif
#include "../hal/BuildCapabilities.h"
class IDrawingSurface;
#ifdef FILE_READ
#undef FILE_READ
#endif
#ifdef FILE_WRITE
#undef FILE_WRITE
#endif
#include <FS.h>
#include "core/SDUtils.h"
#include <vector>

/**
 * @class GifEngine
 * @brief Orchestrates GIF decoding, file streaming, and matrix rendering.
 */
#include "../../include/core/EngineContract.h"
#include "../core/AppEngineContext.h"

class GifEngine : public IEngine {
public:
    GifEngine();
    EngineError initialize(EngineContext* context, const EngineConfig* config) override;
    void activate() override;
    void update(EngineContext* context) override;
    void render(EngineContext* context) override;
    void deactivate() override;
    bool shutdownForDestruction() override;
    void onConfigChanged(const EngineConfig* config) override;
    void onDisplayGeometryChanged(const DisplayGeometry& geometry) override;
    bool isFinished() const override;
    bool isRealtime() const override { return true; }
    bool selfPaced() const override { return true; }
    bool allowsOverlay() const override { return false; }
    bool evictOnInactiveLowMemory() const override { return true; }
    void setRotationBudget(uint32_t budget) override { m_rotationBudget = budget; }
    bool hasNewFrame() const override { return m_lastFrameDrew; }
    bool needsClear() const override { return false; }
    uint32_t nextFrameDueInMs() const override;
    void refineDynamicRequirements(EngineRequirements& reqs) const override;
    bool consumePipelineReevalRequest() override {
        const bool v = m_needsPipelineReeval;
        m_needsPipelineReeval = false;
        return v;
    }
    bool hasPendingPipelineReeval() const { return m_needsPipelineReeval; }
    bool isShowingStaticPng() const { return isPlaying && !playlistMode && isPng; }
    void pause() override;
    void resume() override;

    ~GifEngine();

    /**
     * @brief Pre-allocate shared AnimatedGIF decoder and canvas buffer at boot time
     *        before heap fragmentation can prevent large contiguous allocations.
     */
    static void preallocateSharedBuffers(size_t matrixPixels);

    /**
     * @brief Initialize the engine with the matrix display pointer.
     */
    bool begin(IDrawingSurface* display);
    
    /**
     * @brief Play a single GIF or static PNG file repeatedly.
     * @param filepath Path on the SD card (e.g. "/gifs/mario.gif").
     * @param preopenedFile Optional handle already opened on Core 0 to avoid FAT32 directory walks on Core 1.
     */
    bool playGif(const char* filepath, FsFile* preopenedFile = nullptr);
    
    /**
     * @brief Queue and play a list of playlists containing multiple GIFs.
     * @param playlistPaths Vector of SD paths to folder/playlist directories.
     */
    void playPlaylists(std::vector<String> playlistPaths);
    
    /**
     * @brief Set default playlists to fall back to when idle.
     */
    void setDefaultPlaylists(std::vector<String> playlistPaths);
    void setKeepDecoderWarm(bool keep);
    
    bool hasDefaultPlaylists() const { return !defaultPlaylists.empty(); }
    
    /**
     * @brief Play a specific number of GIFs from the default playlists.
     */
    void playDefaultPlaylists(int numGifs);
    
    /**
     * @brief Stop playback immediately and close files.
     */
    void stop();
    
    /**
     * @brief Main processing loop for pushing pixels frame-by-frame.
     */
    bool loop();
    
    /**
     * @brief Check if the engine is currently processing or playing a GIF.
     */
    bool isActive() const { return isPlaying || playlistMode || hasPendingPlaylists; }

    /**
     * @brief Determine whether the current active matrix layout is vertical (Portrait / Tate).
     */
    bool isDisplayVertical() const;

    void setFitMode(const String& mode) { m_fitMode = mode; if (m_srcW > 0) updateFitGeometry(m_srcW, m_srcH); }
    const String& getFitMode() const { return m_fitMode; }
    void setSpeedMultiplier(float speed) { m_speedMultiplier = (speed > 0.05f) ? speed : 1.0f; }
    float getSpeedMultiplier() const { return m_speedMultiplier; }
    uint32_t completedLoops() const { return m_completedLoops.load(std::memory_order_acquire); }

private:
    AnimatedGIF* gif = nullptr;      ///< The AnimatedGIF decoder instance, allocated dynamically (or in PSRAM)
    bool m_gifAllocatedInPsram = false;
    bool ensureGifDecoder();
    void freeGifDecoder();
    void releaseSharedGifDecoderFromOtherOwner();
    bool refreshSingleFileOnSurface();
    bool ensureCanvasBuffer();
    void freeCanvasBuffer();
    // The PNGdec PNGIMAGE struct embeds ~38KB of fixed-size buffers (32KB zlib window, palette,
    // pixel buffer, file buffer) directly as class members - NOT heap-allocated. Embedding a
    // `PNG png;` value member here would permanently reserve that ~38KB of static RAM for the
    // entire firmware lifetime, even on setups that never show a static PNG image (most
    // playlists are all-GIF). Allocated lazily on first actual PNG decode instead, so that RAM
    // stays available for the matrix DMA buffers / Wi-Fi / AsyncTCP / other engines unless this
    // specific feature is actually used. See docs/HARDWARE.md and the "AsyncTCP failed to start
    // task" troubleshooting entry in docs/GETTING_STARTED.md for why this matters on a
    // non-PSRAM classic ESP32 (only ~320KB total internal RAM).
#if !defined(HARDWARE_PROFILE_ESP32_DEV)
    PNG* png = nullptr;              ///< The PNGdec decoder instance, lazily allocated on first PNG decode (PSRAM boards only)
#endif
    IDrawingSurface* matrix = nullptr; ///< Drawing surface hardware abstraction reference
    bool isPlaying;                  ///< State flag for active playback
    bool playlistMode;               ///< State flag for playlist rotation
    
    // Concurrency queue
    std::vector<String> pendingPlaylists;
    bool hasPendingPlaylists = false;
    
    // Playlist state
    std::vector<String> playlists;
    /**
     * File count per entry of `playlists`, read from each root's playlists.json, so the next folder
     * is chosen in proportion to its size: a file in a 1,400-file folder then plays as often as one
     * in a 30-file folder, which is what the RPi build gets by pooling every file before choosing.
     * Picking the folder uniformly first made small folders repeat dozens of times more often.
     */
    // A folder is chosen in proportion to its size; within it, a file that has come up recently is
    // passed over, so a long evening walks the library instead of circling a handful of files.
    static constexpr uint16_t RECENT_MAX = 4096;   ///< Files remembered in EXPANDED tier (PSRAM ring, 16 KB)
    static constexpr uint16_t STATIC_RECENT_CAP = 64; ///< Fixed shared anti-repeat ring for CONSTRAINED tier (survives eviction)
    uint32_t* recentHashes = nullptr;
    uint16_t recentCap = 0, recentCount = 0, recentHead = 0;
    static uint32_t pathHash(const char* s);
    bool playedRecently(uint32_t h, size_t folderFiles);
    void rememberPlayed(uint32_t h);
    std::vector<uint32_t> playlistWeights;
    uint32_t playlistWeightsLoadedMs = 0;
    void refreshPlaylistWeights();
    int pickPlaylistIndex();
    std::vector<String> defaultPlaylists;
    std::vector<String> m_configuredFolders;
    std::vector<String> activeFiles;
    
    FsFile currentFile;              ///< Handle to the currently streaming file (GIF/raw)
    FsFile pngFile;                  ///< Separate handle for PNGdec's callbacks (synchronous decode)
    FsFile* m_pendingPreopenedFile = nullptr; ///< Transient pointer consumed by GIFOpenFile/PNGOpenFile
    bool isRaw;                      ///< Flag indicating if file is a raw uncompressed frame
    bool isPng;                      ///< Flag indicating if file is a static .png image
    bool m_pngFreshInSurfaceCanvas = false; ///< One-shot guard avoiding duplicate decodePng() during playGif()->activate()
    bool needsInitialFlip;           ///< Flag to force a single matrix flip when a static PNG is first loaded
    uint32_t rawLastFrameTime;
    uint32_t gifLastFrameTime = 0;
    int gifCurrentDelay = 0;
    uint32_t pngShowStartTime;   ///< millis() when the current PNG was decoded/shown
    // A static PNG has no natural "end of animation" signal like GIF/raw sequences do, so it's
    // held on screen for this long before advancing the playlist (or looping, for a single play).
    static const unsigned long pngHoldDurationMs = 5000;
    
    int remainingGifsToPlay;         ///< Counter for rotation limits
    String lastPlayedGif;            ///< Tracks last played GIF path to prevent consecutive duplicate playback
    uint32_t m_rotationBudget = 0;
    const EngineConfig* m_instanceConfig = nullptr;
    EngineContext* m_context = nullptr;
    String resolveDefaultFolder() const;
    void rebuildActivePlaylists();
    
    void loadNextFileInPlaylist();
    bool playRawFrame();
    bool decodePng(const char* filepath, FsFile* preopenedFile = nullptr);
    void drawScaledRgb565Row(int y, int srcWidth, const uint16_t* linePixels);
    
    // PSRAM caching & private fallback canvas (for rotated or direct DMA surfaces)
    uint16_t* canvasBuffer = nullptr;
    uint16_t* m_privateCanvasBuffer = nullptr;
    size_t m_privateCanvasPixels = 0;
    uint8_t* psramBuffer = nullptr;
    size_t psramBufferSize = 0;
    void freePsramBuffer();

    // Core 0 background GIF preloader (seamless <1ms transition)
    struct PreloadItem {
        char path[128] = {0};
        uint8_t* buffer = nullptr;
        size_t size = 0;
        bool isPng = false;
        bool isRaw = false;
        std::atomic<bool> ready{false};
    };
    PreloadItem m_preloaded;
    TaskHandle_t m_preloadTask = nullptr;
    std::atomic<bool> m_stopPreload{false};
    std::atomic<bool> m_preloadExited{true};
    std::atomic<bool> m_preloadTrigger{false};
    // How long a finished GIF keeps looping while Core 0 prepares the next one before Core 1 picks itself.
    static const uint32_t kPreloadWaitMs = 3000;
    bool m_waitingForPreload = false;
    uint32_t m_preloadWaitStartMs = 0;

    void startPreloadTask();
    void stopPreloadTask();
    static void preloadTaskEntry(void* arg);
    void preloadWorker();
    void freePreloadBuffer();
    bool preloadMatchesPlaylists() const;
    bool pickNextCandidate(char* outPath, size_t outMaxLen, bool& outIsPng, bool& outIsRaw);

    /**
     * Differential pixel tracking buffer for rotated or direct DMA surfaces (Chemin B).
     * Keeps a single mirror copy of what was last pushed to the drawing surface to update
     * only pixels that differ between consecutive animation frames.
     */
    uint16_t* m_diffShadow = nullptr;
    bool m_diffShadowValid = false;
    uint32_t m_shadowGeneration = 0;
    void allocateShadows(size_t matrixPixels);
    void freeShadows();
    void invalidateShadows() { m_diffShadowValid = false; }
    bool blitCanvas();

    /// Placement of the current file on the panel, computed once per file/fit-mode/geometry change
    /// instead of on every scanline.
    int m_srcW = 0, m_srcH = 0;
    int m_fitDstW = 128, m_fitDstH = 32;
    int m_fitScaleX = 1, m_fitScaleY = 1, m_fitOffX = 0, m_fitOffY = 0;
    bool m_fitIntegerScale = true;
    void updateFitGeometry(int srcW, int srcH);

    /**
     * @brief Normalize a user/config-provided playlist path to a full SD path under /gifs or
     * /sprites. Handles the exact-match case ("/gifs" or "/sprites" with no trailing content),
     * which a naive startsWith("/gifs/") check would otherwise miss (and incorrectly prefix
     * again into "/gifs/gifs").
     */
    static String sanitizePlaylistPath(String p);

    /**
     * @brief Extract the sub-folder name of a sanitized playlist path, stripped of its orientation
     * root ("/gifs/" or "/gifs_tate/"). Returns an empty String for orientation roots themselves or
     * for paths belonging to another asset family (e.g. "/sprites/..."). This is what allows a
     * playlist configured in one orientation to be resolved symmetrically in the other one.
     */
    static String extractPlaylistLeaf(const String& cleanPath);
    static void expandPlaylists(const std::vector<String>& inputPaths, std::vector<String>& outPaths);

    /**
     * @brief Allocate the scanline canvas in internal SRAM (mandatory: it is accessed pixel-by-pixel
     * on the Core 1 hot path), falling back to PSRAM only if internal allocation fails.
     */
    static uint16_t* allocateCanvasBuffer(size_t matrixPixels);

    // Static instance pointer for C-style callbacks in AnimatedGIF
    static GifEngine* instance;

    // Callbacks for AnimatedGIF library to read from SD
    static void* GIFOpenFile(const char *fname, int32_t *pSize);
    static void GIFCloseFile(void *pHandle);
    static int32_t GIFReadFile(GIFFILE *pFile, uint8_t *pBuf, int32_t iLen);
    static int32_t GIFSeekFile(GIFFILE *pFile, int32_t iPosition);
    static void GIFDraw(GIFDRAW *pDraw);

#if defined(HARDWARE_PROFILE_ESP32_DEV)
    static bool litePngRowCallback(int y, int width, const uint16_t* rgb565Row, void* userCtx);
#else
    // Callbacks for PNGdec to read from SD (separate File handle from GIF's, but same pattern)
    static void* PNGOpenFile(const char *fname, int32_t *pSize);
    static void PNGCloseFile(void *pHandle);
    static int32_t PNGReadFile(PNGFILE *pFile, uint8_t *pBuf, int32_t iLen);
    static int32_t PNGSeekFile(PNGFILE *pFile, int32_t iPosition);
    static int PNGDrawCallback(PNGDRAW *pDraw);
#endif

#if AM_CAP_PSRAM_FEATURES
    bool m_hasPsram = false;
#else
    enum : bool { m_hasPsram = false };
#endif
    bool m_lastFrameDrew = true;
    bool m_borrowedSurfaceCanvas = false;
    bool m_needsPipelineReeval = false;
    bool m_keepDecoderWarm = false;
    std::atomic<uint32_t> m_completedLoops{0};
    String m_fitMode = "fit";
    float m_speedMultiplier = 1.0f;
};

class GifEngineDescriptorHandler : public IEngineDescriptorHandler {
public:
    EngineDescriptor getDescriptor() const override;
};

