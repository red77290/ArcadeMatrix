#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <PicoMQTT.h>
#include <atomic>
#include "../hal/BuildCapabilities.h"
#if AM_CAP_PSRAM_FEATURES
#include <map>
#endif
#include <memory>
#include <vector>
#include "../core/net/RawMqttSocket.h"
#include "../../include/core/EngineContract.h"
#include "../core/ConfigLoader.h"
#include "GifEngine.h"
#include "MessageEngine.h"
#include "PixelcadeArtResolver.h"
#include "showcase/ShowcaseStreamPlayer.h"
#include "renderers/FireworksLutRenderer.h"
#include "clocks/ClockSpriteBank.h"

namespace net { class SecureHttpSession; }
class IDrawingSurface;

struct SyncHiScoreEntryPod {
    uint8_t rank = 0;
    char tag[8] = "";
    char score[16] = "";
};

struct SyncRaSummaryPod {
    uint16_t unlocked = 0;
    uint16_t total = 0;
    uint32_t points = 0;
    uint16_t recentPoints = 0;
    uint8_t hardcore = 0;
    uint8_t valid = 0;
    char recentTitle[48] = "";
};

struct SyncMetaPayloadPod {
    char system[24] = "";
    char game[48] = "";
    char title[48] = "";
    char lang[8] = "en";
    uint8_t hiscoreCount = 0;
    SyncHiScoreEntryPod hiscores[5]{};
    SyncRaSummaryPod ra{};
    uint8_t showHiscores = 1;
    uint8_t showRa = 1;
    uint8_t cardDurationSec = 8;
};

enum class SyncCardMode : uint8_t {
    None = 0,
    HallOfFame = 1,
    RetroAchievements = 2
};

enum class SyncCelebrationKind : uint8_t {
    None = 0,
    Achievement = 1,
    HighScore = 2
};

struct SyncCelebrationPayloadPod {
    SyncCelebrationKind kind = SyncCelebrationKind::None;
    uint8_t rank = 1;
    uint8_t hardcore = 0;
    uint16_t points = 0;
    char system[24] = "";
    char game[48] = "";
    char title[48] = "";
    char tag[8] = "";
    char score[16] = "";
    char lang[8] = "en";
};

/**
 * @class SyncCelebrationEngine
 * @brief Preemptive 60 FPS celebration presenter for DisplaySourceId::SYNC_CELEBRATION (priority 55).
 *
 * Triggered when a player unlocks a RetroAchievements trophy in real time or beats a Top 3 High Score
 * at game exit. Renders 100% integer Q8.8 fixed-point fireworks + system-matched arcade hero cameo.
 * Zero heap allocation, zero String, zero mutex on Core 1.
 */
class SyncCelebrationEngine : public IEngine {
public:
    static constexpr uint32_t kCelebrationDurationMs = 7500U;

    SyncCelebrationEngine() = default;
    ~SyncCelebrationEngine() override = default;

    EngineError initialize(EngineContext* context, const EngineConfig* config) override;
    void activate() override;
    void update(EngineContext* context) override;
    void render(EngineContext* context) override;
    void deactivate() override;
    void onDisplayGeometryChanged(const DisplayGeometry& geometry) override;

    bool isRealtime() const override { return true; }
    bool needsClear() const override { return true; }
    bool hasNewFrame() const override { return m_renderedNewFrame; }
    bool allowsOverlay() const override { return false; }
    uint32_t nextFrameDueInMs() const override { return 16U; }
    bool allowRotation() const override { return false; }
    void refineDynamicRequirements(EngineRequirements& reqs) const override {
        reqs.needsNetwork = false;
        reqs.preferredColorDepth = m_preserveGifDmaBudget.load(std::memory_order_acquire) ? 0 : 8;
        reqs.internalPersistentBytes = 0;
        reqs.internalContiguousBytes = 0;
        reqs.scalesRgb565FrameWithGeometry = false;
    }
    void setPreserveGifDmaBudget(bool preserve) {
        m_preserveGifDmaBudget.store(preserve, std::memory_order_release);
    }

    void triggerCelebration(const SyncCelebrationPayloadPod& payload);
    uint32_t pendingTriggerSeq() const { return m_seq.load(std::memory_order_acquire) >> 1U; }
    const SyncCelebrationPayloadPod& activePayload() const { return m_activePayload; }

private:
    void latchPendingPayload();

    IDrawingSurface* m_surface = nullptr;
    DisplayGeometry m_geometry{};
    renderers::FireworksLutRenderer m_fireworks{};

    std::atomic<uint32_t> m_seq{0};
    SyncCelebrationPayloadPod m_pendingPayload{};
    SyncCelebrationPayloadPod m_activePayload{};
    std::atomic<bool> m_preserveGifDmaBudget{false};
    uint32_t m_lastUpdateMs = 0;
    uint16_t m_tickCount = 0;
    bool m_dirty = false;
    bool m_renderedNewFrame = false;
};

/**
 * @class InGameShowcaseEngine
 * @brief Lightweight lock-free presenter for DisplaySourceId::INGAME_SHOWCASE.
 *
 * Strictly enforces all real-time architectural invariants on Core 1:
 * - Zero dynamic allocation, zero String, and zero std::mutex on Core 1.
 * - Shares `engines::showcase::ShowcaseStreamPlayer` with `MediaShowcaseBase` for Zero-Copy
 *   `ScopedCanvasGuard` in-place `DMDZ` v2 (`16-bit` True-RGB565 lossless `RLE` / `LZ` / `Scroll2D`)
 *   decoding (`esp32dev` SD cache `/cache/showcase_sync.dmdz` and `ESP32-S3` PSRAM preload / `1 MB` SPSC),
 *   with rotated `IDrawingSurface::blit565` fallback.
 * - Allocation-free and wait-free deactivate() / pause() / resume().
 */
class InGameShowcaseEngine : public IEngine {
public:
    InGameShowcaseEngine() = default;
    ~InGameShowcaseEngine() override = default;

    EngineError initialize(EngineContext* context, const EngineConfig* config) override;
    void activate() override;
    void update(EngineContext* context) override;
    void render(EngineContext* context) override;
    void deactivate() override;
    void pause() override;
    void resume() override;
    void onDisplayGeometryChanged(const DisplayGeometry& geometry) override;

    bool isRealtime() const override { return true; }
    bool needsClear() const override { return false; }
    bool hasNewFrame() const override { return m_renderedNewFrame; }
    bool selfPaced() const override { return true; }
    bool allowsOverlay() const override { return false; }
    uint32_t nextFrameDueInMs() const override;
    void refineDynamicRequirements(EngineRequirements& reqs) const override;
    bool consumePipelineReevalRequest() override {
        return m_needsPipelineReeval.exchange(false, std::memory_order_acq_rel);
    }
    void requestPipelineReeval() {
        m_needsPipelineReeval.store(true, std::memory_order_release);
    }
    bool allowRotation() const override { return false; }

    // Lock-free Core 0 -> Core 1 frame handoff (EVEN = published, ODD = Core 0 updating single buffer)
    void beginFrameUpdate() {
        uint32_t cur = m_frameSeq.load(std::memory_order_relaxed);
        if ((cur & 1U) == 0U) {
            m_frameSeq.store(cur + 1U, std::memory_order_release);
        }
    }

    void endFrameUpdateWithoutPublish() {
        uint32_t cur = m_frameSeq.load(std::memory_order_relaxed);
        if ((cur & 1U) != 0U) {
            m_frameSeq.store(cur - 1U, std::memory_order_release);
        }
    }

    void publishFrame(const uint16_t* framePtr, uint16_t w, uint16_t h) {
        m_frameW.store(w, std::memory_order_relaxed);
        m_frameH.store(h, std::memory_order_relaxed);
        m_activeFramePtr.store(framePtr, std::memory_order_release);
        uint32_t cur = m_frameSeq.load(std::memory_order_relaxed);
        uint32_t nextEven = ((cur & 1U) != 0U) ? (cur + 1U) : (cur + 2U);
        m_frameSeq.store(nextEven, std::memory_order_release);
    }

    void clearFrame() {
        m_nextStreamFrameDueMs.store(0U, std::memory_order_relaxed);
        m_activeFramePtr.store(nullptr, std::memory_order_release);
        uint32_t cur = m_frameSeq.load(std::memory_order_relaxed);
        uint32_t nextEven = ((cur & 1U) != 0U) ? (cur + 1U) : (cur + 2U);
        m_frameSeq.store(nextEven, std::memory_order_release);
    }

    bool isDisplayEngaged() const {
        return m_displayEngaged.load(std::memory_order_acquire);
    }

    uint32_t currentFrameSeq() const {
        return m_frameSeq.load(std::memory_order_acquire);
    }

    uint32_t consumedFrameSeq() const {
        return m_consumedFrameSeq.load(std::memory_order_acquire);
    }

    uint32_t renderBlitSeq() const {
        return m_renderBlitSeq.load(std::memory_order_acquire);
    }

    uint32_t presentedFrames() const {
        return m_streamPlayer.isCore1Streaming()
            ? m_streamPlayer.presentedFrames()
            : m_presentedFrames.load(std::memory_order_relaxed);
    }

    void setNextStreamFrameDueMs(uint32_t dueMs) {
        m_nextStreamFrameDueMs.store(dueMs, std::memory_order_relaxed);
    }

    void resetStreamTelemetry() {
        m_nextStreamFrameDueMs.store(0U, std::memory_order_relaxed);
        m_presentedFrames.store(0U, std::memory_order_release);
        m_streamPlayer.resetPresentedFrames();
    }

    void waitRenderBlitQuiescent() const;

    engines::showcase::ShowcaseStreamPlayer& streamPlayer() { return m_streamPlayer; }
    const engines::showcase::ShowcaseStreamPlayer& streamPlayer() const { return m_streamPlayer; }
    const IDrawingSurface* surface() const { return m_surface; }
    uint16_t surfaceWidth() const { return m_width; }
    uint16_t surfaceHeight() const { return m_height; }

    void publishSyncMeta(const SyncMetaPayloadPod& meta);
    void clearSyncMeta();
    void setActiveCardMode(SyncCardMode mode);
    void setPreserveGifDmaBudget(bool preserve) {
        if (m_preserveGifDmaBudget.exchange(preserve, std::memory_order_acq_rel) != preserve) {
            m_needsPipelineReeval.store(true, std::memory_order_release);
        }
    }
    SyncCardMode activeCardMode() const {
        return static_cast<SyncCardMode>(m_activeCardMode.load(std::memory_order_acquire));
    }

private:
    void latchSyncMetaIfNeeded();
    void renderHallOfFameCard(IDrawingSurface* s);
    void renderRetroAchievementsCard(IDrawingSurface* s);

    IDrawingSurface* m_surface = nullptr;
    engines::showcase::ShowcaseStreamPlayer m_streamPlayer;
    uint16_t m_width = 128;
    uint16_t m_height = 32;

    std::atomic<const uint16_t*> m_activeFramePtr{nullptr};
    std::atomic<uint16_t> m_frameW{0};
    std::atomic<uint16_t> m_frameH{0};
    std::atomic<uint32_t> m_frameSeq{0};
    std::atomic<uint32_t> m_consumedFrameSeq{0};
    std::atomic<uint32_t> m_renderBlitSeq{0};
    std::atomic<uint32_t> m_presentedFrames{0};
    std::atomic<uint32_t> m_nextStreamFrameDueMs{0};
    std::atomic<bool> m_displayEngaged{false};

    std::atomic<uint32_t> m_syncMetaSeq{0};
    SyncMetaPayloadPod m_pendingSyncMeta{};
    SyncMetaPayloadPod m_activeSyncMeta{};
    uint32_t m_latchedSyncMetaSeq = 0;
    std::atomic<uint8_t> m_activeCardMode{static_cast<uint8_t>(SyncCardMode::None)};
    std::atomic<bool> m_preserveGifDmaBudget{false};
    std::atomic<bool> m_needsPipelineReeval{false};
    uint32_t m_cardActivatedMs = 0;
    uint32_t m_lastCardFrameMs = 0;

    uint32_t m_lastRenderedSeq = 0;
    bool m_dirty = false;
    bool m_renderedNewFrame = false;
};

// Listens for game-launch/stop events from Recalbox/Batocera/RetroPie over MQTT and displays the
// corresponding Pixelcade-style marquee artwork directly from the SD card (0 ms local navigation).
// When DMD Media Showcase is enabled and reachable, also supports:
// - Dynamic MQTT broker sharing (stopping embedded PicoMQTT::Server to free ~20-30 KB SRAM).
// - Late-preempting In-Game Showcase sequences (Card + Panoramas + Gameplay Video) via Core 0 worker.
class FrontendSyncEngine {
public:
    static constexpr const char* MQTT_TOPIC_WILDCARD = "system/playing/#";
    static constexpr const char* MQTT_TOPIC_RECALBOX = "system/playing/recalbox";
    static constexpr const char* MQTT_TOPIC_BATOCERA = "system/playing/batocera";
    static constexpr const char* MQTT_TOPIC_RETROPIE = "system/playing/retropie";
    static constexpr const char* MQTT_TOPIC_SHOWCASE_CMD = "dmd_showcase/clients/+/command";

    FrontendSyncEngine(
        const MqttConfig& config,
        GifEngine* gifEngine,
        MessageEngine* messageEngine = nullptr,
        InGameShowcaseEngine* inGameEngine = nullptr,
        SyncCelebrationEngine* celebrationEngine = nullptr
    );
    ~FrontendSyncEngine();

    typedef void (*PreSyncEvictFn)(void* ctx);

    void begin();
    bool loop();
    void stop();
    void setPreSyncEvictHook(PreSyncEvictFn fn, void* ctx) {
        m_preSyncEvictFn = fn;
        m_preSyncEvictCtx = ctx;
    }
    bool isPlaying() const { return isGamePlaying; }
    bool wantsInGameShowcaseDisplay() const {
        return m_wantsInGameDisplay.load(std::memory_order_acquire) ||
               m_wantsSyncCardDisplay.load(std::memory_order_acquire);
    }

    void updateRuntimeConfig(
        const MqttConfig& mqttCfg,
        const ShowcaseConfig& showcaseCfg,
        const String& systemLang,
        uint16_t panelW,
        uint16_t panelH
    );

    // Non-blocking O(1) read of the resolved MQTT broker target for GET /api/mqtt/broker-target.
    static void getResolvedBrokerTarget(
        String& outHost,
        uint16_t& outPort,
        String& outSource,
        bool& outShowcaseActive
    );

    // Pure helpers exposed for deterministic unit testing.
    static bool parseShowcaseHealthBroker(
        const char* healthJson,
        const char* fallbackHost,
        String& outHost,
        uint16_t& outPort
    );

    static bool parseShowcaseHealthBrokerStream(
        Stream& healthStream,
        const char* fallbackHost,
        String& outHost,
        uint16_t& outPort
    );

    static String buildShowcaseQueueRequestJson(
        const MqttConfig& mqttCfg,
        const String& systemId,
        const String& gameQuery,
        uint16_t width,
        uint16_t height,
        const String& lang,
        const String& fallbackQuery = "",
        const char* ifNoneMatchSig = nullptr
    );

    using SystemVariant = engines::PixelcadeSystemVariant;
    static String cleanSystemName(const String& rawSystem);
    static String formatDisplayTitle(const String& rawName);
    static std::vector<SystemVariant> getSystemNameVariants(const String& systemId);
#if AM_CAP_PSRAM_FEATURES
    static std::vector<SystemVariant> getSystemNameVariantsMapped(const std::map<String, std::vector<String>>& mappings, const String& systemId);
    static std::map<String, std::vector<String>> loadMappingsFromSD();
#endif
    static String mapSystemToPixelcadeFolder(const String& systemId);
    static String getSecondaryPixelcadeFolder(const String& systemId);
    static bool isKnownEmptyPixelcadeFolder(const char* folder);
    static String extractSystemFromRomPath(const char* currentSys, const char* romPath);
    static void sanitizeLocalStem(const char* raw, char* out, size_t outCap);
    static void normalizeMarqueeKey(const char* raw, char* out, size_t outCap);
    static int scoreCatalogEntry(
        const char* candidateFile,
        const char* rawGame,
        const char* rawTitle,
        const char* normGame = nullptr,
        const char* normTitle = nullptr
    );
    static String urlEncodeSegment(const char* raw);

private:
    MqttConfig mqttConfig;
    ShowcaseConfig showcaseConfig;
    String m_systemLang = "en";
    uint16_t m_panelW = 128;
    uint16_t m_panelH = 32;

    GifEngine* gif;
    MessageEngine* message;
    InGameShowcaseEngine* m_inGameEngine = nullptr;
    SyncCelebrationEngine* m_celebrationEngine = nullptr;
    net::RawMqttSocket m_mqttSock;
    net::MqttStreamParser m_mqttParser;
    char* m_mqttPayloadBuf = nullptr;
    size_t m_mqttPayloadCap = 0U;
    uint32_t m_lastMqttRxMs = 0U;
    uint32_t m_lastMqttTxMs = 0U;
    uint32_t m_mqttPingSentMs = 0U;
    bool m_mqttPingOutstanding = false;
    std::atomic<bool> m_externalMqttConnected{false};
    PicoMQTT::Server* internalBroker = nullptr;
#if AM_CAP_PSRAM_FEATURES
    std::map<String, std::vector<String>> systemMappings;
#endif

    unsigned long lastReconnectAttempt = 0;
    unsigned long m_beginMs = 0;
    uint32_t currentRequestId = 0;
    bool isGamePlaying = false;
    bool m_isInLaunchedGame = false;
    bool waitingDisplayed = false;
    bool hasReceivedAnyEvent = false;
    bool m_transportConfigured = false;
    bool m_activeFromShowcase = false;
    char m_activeBrokerHost[96] = "";
    uint16_t m_activeBrokerPort = 1883;
    char m_activeMarqueePath[192] = "";
    char m_activeBannerTitle[96] = "";
    char m_activeBannerFallback[96] = "";
    bool m_wasShowingInGame = false;
    bool m_remoteSyncDispatched = false;
    bool m_localDmdzSessionActive = false;
    bool m_mappingsLoaded = false;
    bool m_wasExternalConnected = false;
    unsigned long m_lastBrokerCacheCheckMs = 0;

    static constexpr size_t MISSING_ART_CACHE_SIZE = 64;
    uint32_t m_missingGameArtHashes[MISSING_ART_CACHE_SIZE] = {0};
    uint8_t m_missingGameArtWriteIdx = 0;
    static constexpr size_t MISSING_CATALOG_CACHE_SIZE = 16;
    uint32_t m_missingCatalogHashes[MISSING_CATALOG_CACHE_SIZE] = {0};
    uint8_t m_missingCatalogWriteIdx = 0;
    static uint32_t hashArtKey(const char* folder, const char* name);
    bool isMissingArtHashCached(uint32_t needle) const;
    void recordMissingArtHash(uint32_t needle);
    bool isMissingCatalogHashCached(uint32_t needle) const;
    void recordMissingCatalogHash(uint32_t needle);

    std::atomic<bool> isReconnecting{false};
    std::atomic<bool> stopReconnectRequested{false};
    std::atomic<bool> m_reconnectWantActive{false};
    std::atomic<bool> reconnectTaskExited{true};
    TaskHandle_t reconnectTaskHandle = nullptr;
    char m_reconnectHost[96] = "";
    uint16_t m_reconnectPort = 1883;
    bool m_reconnectFromShowcase = false;
    bool m_hasEarlyRx = false;
    String m_earlyRxTopic;
    String m_earlyRxPayload;
    static void reconnectTaskFunc(void* param);
    bool ensureMqttBufferAllocated();
    void freeMqttBuffer();
    void pollExternalMqtt();
    static void onCore1MqttPublish(void* ctx, const char* topic, const char* payload, size_t payloadLen, bool truncated);
    static void onCore1MqttPubAck(void* ctx, uint16_t pktId);
    static void onConnectMqttPublish(void* ctx, const char* topic, const char* payload, size_t payloadLen, bool truncated);
    static void onConnectMqttPubAck(void* ctx, uint16_t pktId);

    // Lock-free Core 1 <-> Core 0 Showcase & Artwork worker synchronization (zero std::mutex on Core 1)
    struct WorkerConfigSlot {
        char showcaseUrl[96] = "http://dmdmediashowcase.local:8890";
        char localBroker[96] = "";
        char deviceName[40] = "ArcadeMatrix";
        char mqttUser[48] = "";
        char mqttPass[64] = "";
        char lang[8] = "en";
        char cycleMode[16] = "once";
        char cardStyleSource[20] = "showcase_profile";
        char cardLayout[20] = "classic_split";
        char cardTheme[16] = "tinted";
        char textScrollSpeed[12] = "4";
        char videoMode[16] = "auto_action";
        char colorBoost[16] = "auto";
        uint16_t localPort = 1883;
        uint16_t panelW = 128;
        uint16_t panelH = 32;
        uint16_t marqueeIntervalSec = 45;
        uint8_t snapshotPanoramaCount = 0;
        uint8_t videoMaxDurationS = 12;
        uint8_t videoFps = 15;
        bool mqttEnabled = false;
        bool showcaseEnabled = false;
        bool useShowcaseBroker = true;
        bool ingameShowcaseEnabled = true;
        bool ingameSaveToSd = false;
        bool ingameOverrideExisting = false;
        bool includeCardIntro = true;
        bool showPoster = true;
        bool showSynopsis = true;
        bool jacketPanorama = true;
        bool marqueePanorama = false;
        bool showVideo = true;
    };

    struct InGameJobSlot {
        char system[48] = "";
        char game[128] = "";
        char title[96] = "";
        char offlinePath[128] = "";
        char saveTargetPath[128] = "";
        uint32_t token = 0;
        uint32_t gameStartedMs = 0;
        bool active = false;
        bool cancelRemote = false;
        bool localOnly = false;
    };

    struct OfflineGifFallbackSlot {
        char gifPath[128] = "";
        uint32_t token = 0;
    };

    struct ArtDownloadJobSlot {
        char primaryFolder[36] = "";
        char secondaryFolder[36] = "";
        char cleanSystem[36] = "";
        char query[144] = "";
        char title[96] = "";
        char localStem[144] = "";
        uint32_t reqId = 0;
        uint32_t negHash = 0;
        bool isSystem = false;
        bool probeOfflineShowcase = false;
        bool skipArtLookup = false;
        bool active = false;
    };

    struct ArtDownloadResultSlot {
        char savedPath[192] = "";
        char offlineShowcasePath[128] = "";
        uint32_t reqId = 0;
        uint32_t missingHash = 0;
        bool downloaded = false;
        bool probedOfflineShowcase = false;
        bool skipArtLookup = false;
    };

    std::atomic<uint32_t> m_cfgSeq{0};
    WorkerConfigSlot m_workerCfg;
    std::atomic<uint32_t> m_cfgGen{1};

    std::atomic<uint32_t> m_jobSeq{0};
    InGameJobSlot m_jobSlot;
    std::atomic<uint32_t> m_playSessionToken{0};
    std::atomic<bool> m_wantsInGameDisplay{false};
    std::atomic<bool> m_wantsSyncCardDisplay{false};
    std::atomic<bool> m_pendingCardsAfterShowcase{false};
    std::atomic<bool> m_readyWakeupHint{false};
    std::atomic<uint32_t> m_webUiYieldedJobToken{0};
    uint32_t m_webUiResumeRetryAtMs = 0;

    std::atomic<uint32_t> m_offlineGifFallbackSeq{0};
    OfflineGifFallbackSlot m_offlineGifFallbackSlot{};
    std::atomic<bool> m_offlineGifFallbackPending{false};
    std::atomic<bool> m_offlineGifPinActive{false};

    SyncMetaPayloadPod m_sessionSyncMeta{};
    bool m_hasSessionSyncMeta = false;
    bool m_syncCardsCompletedOnce = false;
    uint32_t m_gameStartedAtMs = 0;
    uint32_t m_syncCardPhaseStartedMs = 0;
    uint32_t m_lastSyncCardCycleEndedMs = 0;
    SyncCardMode m_currentSyncCardPhase = SyncCardMode::None;

    engines::OfflineShowcaseCycleState m_offlineShowcaseState{};
    char m_offlineShowcaseGifPath[128] = "";
    char m_activeCleanSystem[48] = "";
    char m_activePrimaryFolder[36] = "";
    char m_activeLocalStem[96] = "";

    void setOfflineGifPinning(bool enabled);
    bool hasEligibleSyncCards() const;
    void updateSyncCardCycle();
    void resetSyncCardCycle();
    void updateOfflineShowcaseCycle();
    void resetOfflineShowcaseCycle(bool restoreMarqueeIfPlaying = false);
    bool handleCompanionEvent(const String& jsonPayload);

    std::atomic<uint32_t> m_artJobSeq{0};
    ArtDownloadJobSlot m_artJobSlot;
    std::atomic<uint32_t> m_activeArtReqId{0};
    std::atomic<bool> m_artNetBusy{false};
    std::atomic<uint32_t> m_artResultSeq{0};
    ArtDownloadResultSlot m_artResultSlot;
    std::atomic<bool> m_artResultPending{false};

    std::atomic<bool> m_workerStopRequested{false};
    std::atomic<bool> m_workerExited{true};
    std::atomic<bool> m_workerWakeLatch{false};
    std::atomic<bool> m_pendingConfigShowcaseReload{false};
    uint8_t m_workerDeferTicks = 0U;
    static constexpr size_t STREAM_SESSION_SCRATCH_BYTES = 2816U;
    TaskHandle_t m_showcaseWorkerHandle = nullptr;
    char* m_streamIoScratch = nullptr;
    size_t m_streamIoScratchCap = 0;
    char m_cachedCatalogPath[96] = "";
    char* m_cachedCatalogPsram = nullptr;
    size_t m_cachedCatalogLen = 0;

    static void showcaseWorkerTaskFunc(void* param);
    void showcaseWorkerLoop();
    bool isNonPsram8BitLockReadyForWorker(bool advanceTick = false);
    void ensureShowcaseWorkerRunning();
    void stopReconnectTask();
    void applyBrokerTransport(bool fromShowcase, const char* host, uint16_t port);
    void syncWorkerConfigSlot();
    void engageOfflineShowcaseMedia(
        const char* foundOfflinePath,
        const String& cleanSystem,
        const String& rawGame,
        const String& rawTitle,
        const char* primaryFolder,
        const char* localStem
    );
    void startInGameShowcaseSession(
        const String& cleanSystem,
        const String& rawGame,
        const String& rawTitle = "",
        const char* existingOfflinePath = nullptr,
        const char* saveTargetPath = nullptr,
        bool localOnly = false
    );
    void cancelInGameShowcaseSession(bool allowWorkerSpawn = true);
    bool ensureStreamScratchAllocated();
    void freeStreamIoScratch();
    void freeStreamBuffersSafely();
    void freeCatalogPsramCache();
    void engageInGameDisplayForStream(uint32_t expectedToken, bool hasPsram);
    bool waitBetweenShowcaseCycles(uint32_t jobToken, uint32_t pauseMs, bool hasPsram, bool& outYieldedForWebUi);
    bool streamReadyItemOnce(
        const char* resolvedServerUrl,
        const char* syncClientId,
        const char* itemId,
        uint32_t jobToken,
        uint16_t expectedW,
        uint16_t expectedH,
        uint32_t configuredStreamMs,
        const char* persistSdTargetPath = nullptr,
        bool* outPersistedToSd = nullptr,
        bool* outYieldedForWebUi = nullptr
    );
    bool playLocalSdDmdzOnce(
        const char* localSdPath,
        uint32_t jobToken,
        uint16_t expectedW,
        uint16_t expectedH,
        uint32_t configuredStreamMs,
        uint32_t preDwellWaitMs,
        uint32_t dwellStartedAtMs,
        bool* outYieldedForWebUi = nullptr
    );
    static void deleteAllShowcaseQueueHttp(
        const char* resolvedServerUrl,
        const char* syncClientId
    );

    void reconnect();
    static FrontendSyncEngine* instance;

    void handleMessage(String topic, String payload);

    bool hasPendingEvent = false;
    unsigned long pendingEventTime = 0;
    unsigned long m_pendingBatchStartMs = 0;
    String pendingPayload = "";

    bool m_hasPendingNetArt = false;
    uint32_t m_pendingNetArtDueMs = 0;
    ArtDownloadJobSlot m_pendingNetArtJob{};
    FsFile m_preopenedArtFile{};
    std::atomic<uint32_t> m_preopenedArtReqId{0U};
    void closePreopenedArtFile();

    void scheduleOrDispatchArtJob(
        const char* primaryFolder,
        const char* secondaryFolder,
        const char* query,
        const char* title,
        const char* localStem,
        uint32_t reqId,
        uint32_t negHash,
        bool isSystem,
        bool immediate,
        const char* cleanSystem = "",
        bool probeOfflineShowcase = false,
        bool skipArtLookup = false
    );

    engines::SyncBannerDeferralState m_bannerDeferral{};
    engines::SyncPresenterRecoveryState m_presenterRecovery{};

    bool tryPlayMarqueePath(const char* path, uint32_t reqId = 0U);
    void showCyanTitleBanner(const char* primaryTitle, const char* fallbackName, bool preserveActiveMarqueePath = false);
    void restoreActivePresenterOrFallback(bool tryMarqueeFirst);
    void prepareOrDeferCyanTitleBanner(
        const char* primaryTitle,
        const char* fallbackName,
        uint32_t reqId,
        bool forceImmediate
    );
    void dispatchAsyncArtJob(
        const char* primaryFolder,
        const char* secondaryFolder,
        const char* query,
        const char* title,
        const char* localStem,
        uint32_t reqId,
        uint32_t negHash,
        bool isSystem,
        const char* cleanSystem = "",
        bool probeOfflineShowcase = false,
        bool skipArtLookup = false
    );
    void processWorkerArtJob(
        const ArtDownloadJobSlot& job,
        std::unique_ptr<net::SecureHttpSession>& session,
        uint32_t& lastArtActivityMs
    );
    bool ensureFolderCatalogCachedOnWorker(
        const char* folder,
        uint32_t reqId,
        std::unique_ptr<net::SecureHttpSession>& session,
        bool& outDefinitive404,
        char* outCatalogPath = nullptr,
        size_t outCatalogCap = 0,
        uint32_t* outCatalogSize = nullptr
    );
#if defined(ESP32) && !defined(UNIT_TEST) && !AM_CAP_PSRAM_FEATURES && !USE_SD_MMC
    bool openArtViaDirIndexOnWorker(
        const char* dirPath,
        const char* candFilename,
        const char* fidxPath,
        uint32_t reqId,
        char* outSavedPath,
        size_t outSavedCap,
        bool& outIndexExistsAfter
    );
#endif
    bool binarySearchCatalogForGameJob(
        const char* catalogPath,
        const ArtDownloadJobSlot& job,
        const char* cleanGameStripped,
        char* outMatchedFilename,
        size_t outCap
    );
    bool findMatchInCatalogFile(
        const char* catalogPath,
        const ArtDownloadJobSlot& job,
        const std::vector<SystemVariant>* sysVariants,
        char* outMatchedFilename,
        size_t outCap,
        char* outFallbackFilename = nullptr,
        size_t fallbackCap = 0
    );
    bool downloadExactPixelcadeFile(
        const char* remoteFolder,
        const char* remoteFilename,
        const char* saveFolder,
        const char* localStem,
        uint32_t reqId,
        std::unique_ptr<net::SecureHttpSession>& session,
        char* outSavedPath,
        size_t outCap,
        bool* outDefinitive404 = nullptr,
        bool* outPermanentSkip = nullptr
    );

    PreSyncEvictFn m_preSyncEvictFn = nullptr;
    void* m_preSyncEvictCtx = nullptr;
    void evictHostRotationBeforeSync() {
        if (m_preSyncEvictFn) {
            m_preSyncEvictFn(m_preSyncEvictCtx);
        }
    }

    void handleGameEvent(const String& jsonPayload, uint32_t reqId);
    void handleSystemEvent(const String& systemId, uint32_t reqId);
};

