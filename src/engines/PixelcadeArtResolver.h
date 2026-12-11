#pragma once
#include <Arduino.h>
#include "../hal/BuildCapabilities.h"
#include <cstddef>
#include <cstdint>
#if AM_CAP_PSRAM_FEATURES
#include <map>
#endif
#include <vector>

namespace engines {

struct PixelcadeSystemVariant {
    String folder;
    String name;
};

struct PixelcadeQueryPlan {
    const char* rawGame = nullptr;
    const char* rawTitle = nullptr;
    size_t gLen = 0;
    size_t tLen = 0;
    char gameStripped[96] = "";
    char titleStripped[96] = "";
    char normGame[96] = "";
    char normTitle[96] = "";
    const char* ngAlias = nullptr;
    const char* ntAlias = nullptr;
    char gameMainNorm[96] = "";
    char titleMainNorm[96] = "";
    uint32_t firstCharMask = 0; // bits 0..25: 'a'..'z', bit 26: '0'..'9'
};

/**
 * @class PixelcadeArtResolver
 * @brief Pure, allocation-frugal system mapper, virtual-collection resolver, and
 *        catalog-backed marquee matcher shared by FrontendSyncEngine and host unit tests.
 *
 * Designed for both ESP32 (`esp32dev` / `ESP32-S3`) and host native C++17 verification
 * with zero network or filesystem dependencies.
 */
enum class OfflineShowcaseCycleAction : uint8_t {
    None = 0,
    StartOfflineGif = 1,
    RestoreMarquee = 2
};

struct OfflineShowcaseCycleState {
    uint32_t gameStartedAtMs = 0;
    uint32_t lastCycleEndedMs = 0;
    bool hasOfflineGif = false;
    bool isPlayingOfflineGif = false;
    bool completedOnce = false;
};

class PixelcadeArtResolver {
public:
    static String cleanSystemName(const String& rawSystem);
    static String formatDisplayTitle(const String& rawName);

    static std::vector<PixelcadeSystemVariant> getSystemNameVariants(const String& systemId);
    static size_t collectFastSystemStems(
        const char* rawSystem,
        const char* canonicalLocalStem,
        char (*outStems)[64],
        size_t maxStems
    );
#if AM_CAP_PSRAM_FEATURES
    static std::vector<PixelcadeSystemVariant> getSystemNameVariantsMapped(
        const std::map<String, std::vector<String>>& mappings,
        const String& systemId
    );
#endif

    static String mapSystemToPixelcadeFolder(const String& systemId);
    static String getSecondaryPixelcadeFolder(const String& systemId);
    static bool isKnownEmptyPixelcadeFolder(const char* folder);

    static bool isVirtualCollectionSystem(const char* sys);
    static String extractSystemFromRomPath(const char* currentSys, const char* romPath);

    static void sanitizeLocalStem(const char* raw, char* out, size_t outCap);
    static void stripRomOrArtExtensionAndTags(const char* raw, char* out, size_t outCap);
    static void normalizeMarqueeKey(const char* raw, char* out, size_t outCap);

    static void buildQueryPlan(
        const char* rawGame,
        const char* rawTitle,
        PixelcadeQueryPlan& outPlan
    );

    static int scoreCatalogEntryWithPlan(
        const char* candidateFile,
        const PixelcadeQueryPlan& plan
    );

    static int scoreCatalogEntry(
        const char* candidateFile,
        const char* rawGame,
        const char* rawTitle,
        const char* normGame = nullptr,
        const char* normTitle = nullptr
    );

    static int scoreSystemCatalogEntry(
        const char* candidateFile,
        const std::vector<PixelcadeSystemVariant>& sysVariants
    );

    static String urlEncodeSegment(const char* raw);
    static uint32_t hashArtKey(const char* folder, const char* name);

    using CatalogReadAtFn = size_t (*)(void* ctx, uint32_t offset, uint8_t* dst, size_t len);
    static bool binarySearchExactCatalogLine(
        uint32_t fileSize,
        CatalogReadAtFn readAt,
        void* ctx,
        const char* exactFilename
    );

    static size_t buildOfflineShowcaseProbePaths(
        const char* cleanSystem,
        const char* primaryFolder,
        const char* secondaryFolder,
        const char* localStem,
        const char* strippedStem,
        const char* rawGame,
        bool isTate,
        char (*outPaths)[128],
        size_t maxPaths
    );

    static bool toDmdzSiblingPath(const char* mediaPath, char* outDmdzPath, size_t outCap);
    static bool toGifSiblingPath(const char* mediaPath, char* outGifPath, size_t outCap);

    static bool buildCanonicalOfflineShowcaseSavePath(
        const char* cleanSystem,
        const char* primaryFolder,
        const char* localStem,
        const char* rawGame,
        bool isTate,
        const char* serverTargetRelpath,
        char* outPath,
        size_t outCap
    );

    static OfflineShowcaseCycleAction stepOfflineShowcaseCycle(
        OfflineShowcaseCycleState& state,
        uint32_t nowMs,
        uint32_t completedGifLoops,
        bool isGamePlaying,
        bool syncCardPreempting,
        const char* cycleMode,
        uint16_t marqueeIntervalSec,
        uint32_t initialMarqueeDwellMs = 3500U
    );
};

/**
 * @struct SyncBannerDeferralState
 * @brief Zero-allocation state machine governing cyan fallback title timing on non-PSRAM `esp32dev`.
 *
 * - Step-by-step / normal browsing (`1..2` hops): keeps the current marquee cleanly on screen
 *   with zero intermediate cyan text flash while Core 0 pre-opens the next marquee on SPI SD,
 *   revealing the cyan title only if Core 0 confirms no marquee exists (or after a `650 ms` SD stall guard).
 * - Sustained rapid wheel scroll (`>= 3` consecutive unsettled hops within `<= 250 ms`/hop spanning
 *   `>= 180 ms`): streams live cyan titles while the joystick is held down, then snaps to the settled marquee.
 */
struct SyncBannerDeferralState {
    enum : uint32_t {
        kRapidHopGapMaxMs = 250U,
        kBurstRevealAfterMs = 180U,
        kSingleHopSafetyMs = 650U,
        kBurstHopThreshold = 3U
    };

    uint32_t pendingReqId = 0U;
    uint32_t armedAtMs = 0U;
    uint32_t lastEventMs = 0U;
    uint8_t unsettledStreak = 0U;

    void reset() {
        pendingReqId = 0U;
        armedAtMs = 0U;
        lastEventMs = 0U;
        unsettledStreak = 0U;
    }

    void onMarqueeDisplayed() {
        pendingReqId = 0U;
        armedAtMs = 0U;
        unsettledStreak = 0U;
    }

    bool shouldShowImmediateOnEvent(
        uint32_t reqId,
        uint32_t nowMs,
        bool hasPsram,
        bool forceImmediate,
        bool hasActivePresenter,
        bool workerBlocked
    ) {
        const uint32_t effNow = (nowMs == 0U) ? 1U : nowMs;
        const bool isRapidContinuation =
            (lastEventMs != 0U) && ((effNow - lastEventMs) <= kRapidHopGapMaxMs);
        lastEventMs = effNow;

        if (hasPsram || workerBlocked || !hasActivePresenter) {
            pendingReqId = 0U;
            armedAtMs = 0U;
            unsettledStreak = 0U;
            return true;
        }

        if (!isRapidContinuation || unsettledStreak == 0U) {
            unsettledStreak = 0U;
            armedAtMs = effNow;
        }

        if (forceImmediate) {
            pendingReqId = 0U;
            return true;
        }

        if (unsettledStreak < 255U) {
            ++unsettledStreak;
        }

        if (unsettledStreak >= kBurstHopThreshold && (effNow - armedAtMs) >= kBurstRevealAfterMs) {
            pendingReqId = 0U;
            return true;
        }

        pendingReqId = reqId;
        return false;
    }

    bool shouldRevealOnTick(uint32_t currentReqId, bool isPlaying, uint32_t nowMs) {
        if (pendingReqId == 0U) {
            return false;
        }
        if (!isPlaying) {
            pendingReqId = 0U;
            return false;
        }
        if (pendingReqId != currentReqId) {
            return false;
        }
        const uint32_t effNow = (nowMs == 0U) ? 1U : nowMs;
        const uint32_t revealAfterMs = (unsettledStreak >= kBurstHopThreshold)
            ? static_cast<uint32_t>(kBurstRevealAfterMs)
            : static_cast<uint32_t>(kSingleHopSafetyMs);
        if ((effNow - armedAtMs) >= revealAfterMs) {
            pendingReqId = 0U;
            return true;
        }
        return false;
    }

    bool onWorkerResultForCurrentReq(uint32_t reqId, bool downloaded) {
        const bool wasDeferredForReq = (pendingReqId == reqId);
        pendingReqId = 0U;
        armedAtMs = 0U;
        unsettledStreak = 0U;
        return (!downloaded && wasDeferredForReq);
    }
};

} // namespace engines

