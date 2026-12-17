#pragma once

#include "../../include/core/EngineContract.h"
#include "renderers/VsgSignRenderer.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

struct SignCatalogItem {
    char id[40] = "";
    char category[16] = "";
    char tags[48] = "";
    char label[40] = "";
    uint16_t bytes = 0;
    bool fromSd = false;
};

struct DecodedSignScene {
    char resolvedId[48] = "";
    char category[24] = "";
    engines::signs::DecodedVsgSign primary;
    engines::signs::DecodedVsgSign neighbors[3];
    uint8_t neighborCount = 0;
    uint8_t faceMap[4] = {0, 0, 0, 0}; // 0=primary, 1..3=neighbors[0..2] (zero RAM duplication)

    void clearRelease() {
        resolvedId[0] = '\0';
        category[0] = '\0';
        primary.clearRelease();
        for (int i = 0; i < 3; ++i) {
            neighbors[i].clearRelease();
        }
        neighborCount = 0;
        faceMap[0] = faceMap[1] = faceMap[2] = faceMap[3] = 0;
    }
};

struct SignLiveStatePod {
    bool pinned = false;
    bool carousel = false;
    uint16_t carouselIntervalSec = 6;
    char requestedId[48] = "mikado_neon";
    char cubeIds[4][48] = {};
    uint8_t cubeCount = 0;
    engines::signs::SignPhysicsParams physics{};
    uint32_t igniteSeq = 1;
    uint32_t requestSeq = 0;
};

/**
 * @class SignPreemptController
 * @brief Lock-free Core 0 -> Core 1 bridge for Max-Priority Sign Preemption (`DisplaySourceId::SIGN_PREEMPT`)
 *        and live 60 FPS Light-Physics & 3D Depth control from the WebUI `Signs` Studio or external Sign Studio.
 */
class SignPreemptController {
public:
    static SignPreemptController& instance();

    // Core 0 methods (HTTP API / Carousel worker)
    bool pinSign(
        const char* slugOrFilter,
        const engines::signs::SignPhysicsParams* optionalPhysics = nullptr,
        const char (*customCubeIds)[48] = nullptr,
        int customCubeCount = -1
    );
    void unpin();
    void updateLivePhysics(
        const engines::signs::SignPhysicsParams& physics,
        bool triggerIgnite,
        int carouselToggle = -1,
        const char (*customCubeIds)[48] = nullptr,
        int customCubeCount = -1
    );
    void advanceCarouselIfDue(uint32_t nowMs);
    void reloadActiveIfMatching(const char* slug);
    void releaseAllIfUnpinned();
    bool loadPersistedState();
    void savePersistedState() const;

    // Lock-free snapshot reader (safe on Core 0 and Core 1 — zero mutex, zero heap)
    SignLiveStatePod readState() const;
    const DecodedSignScene& activeScene() const {
        const uint8_t slot = m_activeSlot.load(std::memory_order_acquire) & 1U;
        return m_scenes[slot];
    }
    void beginCore1Render() const {
        m_renderEpoch.fetch_add(1U, std::memory_order_acq_rel);
    }
    void endCore1Render() const {
        m_renderEpoch.fetch_add(1U, std::memory_order_acq_rel);
    }

private:
    SignPreemptController();
    void writeStatePod(const SignLiveStatePod& next);
    void releaseInactiveSlotAfterFrame(uint8_t oldSlot);
    bool decodeIntoControllerSlotLocked(
        const char* target,
        bool needCubeNeighbors,
        const char (*customCubeIds)[48],
        uint8_t customCubeCount
    );
    void ensureCarouselWorkerRunning();
#if defined(ESP32) && !defined(UNIT_TEST)
    static void carouselWorkerTask(void* param);
#endif

    mutable std::mutex m_core0Mutex;
    DecodedSignScene m_scenes[2];
    std::atomic<uint8_t> m_activeSlot{0};
    mutable std::atomic<uint32_t> m_renderEpoch{0}; // Even = idle, Odd = Core 1 inside render()

    std::atomic<uint32_t> m_stateSeq{0}; // Even = stable, Odd = writing
    SignLiveStatePod m_statePod{};
    uint32_t m_lastCarouselStepMs = 0;
    uint32_t m_carouselSalt = 0;
    char m_carouselCursor[48] = "";
    char m_carouselFilter[20] = "";
    std::atomic<bool> m_carouselTaskRunning{false};
    std::atomic<bool> m_carouselActive{false};
};

/**
 * @class SignEngine
 * @brief Real-time 60 FPS Vector Arcade Sign Engine (`VSG1`) operating in dual mode:
 *        1) Multi-instance Rotation Engine (`engine_id = "sign"`) with per-instance sign/category
 *           selection, 3D projection mode, 3D extrusion depth, and full 60 FPS light-physics controls.
 *        2) Max-Priority Preemption Engine (`DisplaySourceId::SIGN_PREEMPT`, `m_preemptMode = true`)
 *           driven live by `SignPreemptController`.
 *
 * Strictly enforces zero heap allocation, zero String, zero mutex, and zero SD I/O in `update()` / `render()`.
 */
enum class VsgUploadErr : uint8_t {
    Ok = 0,
    BadSize,
    BadHeader,
    CrcMismatch,
    Incomplete,
    SdUnavailable,
    SdBusy,
    SdIoError
};

/**
 * @brief Zero-RAM-buffering (~310 B) streaming `.vsg` uploader to microSD (`/signs/<slug>.tmp` -> `.vsg`)
 *        with incremental IEEE 802.3 CRC-32 validation across arbitrary TCP chunk boundaries.
 */
struct VsgSdUploadStream {
    char cleanSlug[48] = "";
    char cleanLabel[40] = "";
    char cleanTags[48] = "";
    char tmpPath[64] = "";
    char finalPath[64] = "";
    uint8_t hdr[24] = {};
    uint8_t tail[4] = {};
    uint32_t crcState = 0xFFFFFFFFU;
    size_t expectedTotal = 0;
    size_t received = 0;
    VsgUploadErr error = VsgUploadErr::Ok;
    bool tmpCreated = false;
    bool finalized = false;

    bool begin(
        const char* rawSlug,
        size_t totalBytes,
        const char* rawLabel = nullptr,
        const char* rawTags = nullptr
    );
    bool writeChunk(const uint8_t* data, size_t len, size_t offset);
    bool finish(uint32_t* outExpectedCrc = nullptr, uint32_t* outActualCrc = nullptr);
    int finishAndFormatJson(char* out, size_t cap);
    void abort();
};

/**
 * @brief Opaque zero-vector, zero-String chunked JSON streamer for `GET /api/signs` (~760 B RAM, zero shared_ptr bloat).
 */
struct SignCatalogJsonStreamer;
SignCatalogJsonStreamer* createSignCatalogStream();
size_t fillSignCatalogChunk(SignCatalogJsonStreamer* stream, uint8_t* buf, size_t maxLen);
void destroySignCatalogStream(SignCatalogJsonStreamer* stream);
void formatSignStateJson(bool sdAvailable, bool hasPsram, char* buf, size_t cap);

class SignEngine : public IEngine {
public:
    explicit SignEngine(bool preemptMode = false);
    ~SignEngine() override;

    EngineError initialize(EngineContext* context, const EngineConfig* config) override;
    void activate() override;
    void update(EngineContext* context) override;
    void render(EngineContext* context) override;
    void deactivate() override;
    void pause() override;
    void resume() override;
    void onConfigChanged(const EngineConfig* config) override;
    void onDisplayGeometryChanged(const DisplayGeometry& geometry) override;
    void prefetchData() override;

    bool isRealtime() const override { return true; }
    bool needsClear() const override { return false; }
    bool hasNewFrame() const override { return m_renderedNewFrame; }
    bool allowsOverlay() const override { return !m_preemptMode; }
    bool allowRotation() const override { return !m_preemptMode; }
    uint32_t nextFrameDueInMs() const override {
#if defined(HARDWARE_PROFILE_ESP32_DEV)
        const uint32_t elapsed = millis() - m_lastRenderMs;
        return (elapsed < 33U) ? (33U - elapsed) : 16U;
#else
        return 16U;
#endif
    }

    // Shared catalog & `.vsg` storage helpers (Core 0 / transition boundary ONLY)
    static void listCatalog(std::vector<SignCatalogItem>& outItems);
    static bool loadDecodedScene(
        const char* slugOrFilter,
        uint32_t salt,
        DecodedSignScene& outScene,
        bool needCubeNeighbors = false,
        const char (*customCubeIds)[48] = nullptr,
        uint8_t customCubeCount = 0
    );
    static bool deleteVsgFromSd(const char* rawSlug);
    static bool saveSignMetaToSd(const char* rawSlug, const char* rawLabel, const char* rawTags);
    static void sanitizeSlug(const char* raw, char* out, size_t outCap);
    static void sanitizeLabel(const char* raw, char* out, size_t outCap);
    static void sanitizeTags(const char* raw, char* out, size_t outCap);
    static bool tagsContain(const char* tagsCsv, const char* targetTag);
    static void firstTag(const char* tagsCsv, char* out, size_t outCap);
    static bool lookupSignMetaInTsv(
        const char* tsv,
        const char* slug,
        char* outLabel,
        size_t labelCap,
        char* outTags,
        size_t tagsCap
    );
    static size_t upsertSignMetaInTsv(
        const char* tsv,
        const char* slug,
        const char* label,
        const char* tags,
        char* outBuf,
        size_t outCap
    );

private:
    void applyConfig(const EngineConfig* config);
    void ensureLocalSceneLoaded();

    bool m_preemptMode = false;
    bool m_hasPsram = false;
    bool m_sceneDirty = true;
    bool m_paused = false;
    bool m_renderedNewFrame = false;

    char m_configuredSignId[48] = "random";
    engines::signs::SignPhysicsParams m_params{};
    DecodedSignScene m_localScene{};
    engines::signs::VsgFrameWorkspace m_workspace{};

    DisplayGeometry m_geometry{};
    uint32_t m_lastTickMs = 0;
    uint32_t m_lastRenderMs = 0;
    uint32_t m_ignitionStartMs = 0;
    uint32_t m_lastSeenIgniteSeq = 0;
    uint32_t m_visitSalt = 0;
    float m_autoPhaseSec = 0.0f;
};

class SignEngineDescriptorHandler : public IEngineDescriptorHandler {
public:
    EngineDescriptor getDescriptor() const override;
};
