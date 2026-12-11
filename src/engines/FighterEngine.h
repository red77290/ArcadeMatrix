/**
 * @file FighterEngine.h
 * @brief Manages M.U.G.E.N fighter animations and automated combat logic.
 * 
 * Handles loading raw extracted animations from SD card, tracking combat states,
 * and drawing the animated sprites onto the matrix.
 */
#ifndef FIGHTER_ENGINE_H
#define FIGHTER_ENGINE_H

#include <Arduino.h>
#include <vector>
#include <atomic>
#include "../hal/BuildCapabilities.h"
#include "../core/SDUtils.h"
#include "FS.h"

/**
 * @enum FighterState
 * @brief Defines the current behavioral state of a fighter on screen.
 */
enum FighterState {
    FIGHTER_WALK,   ///< Walking towards the center or opponent
    FIGHTER_STAND,  ///< Standing in idle ready stance waiting for opponent
    FIGHTER_ATTACK, ///< Performing an attack animation
    FIGHTER_HIT,    ///< Taking damage from an attack
    FIGHTER_WIN,    ///< Celebration animation upon victory
    FIGHTER_SPECIAL,///< Performing a special attack
    FIGHTER_SUPER,  ///< Performing a super attack
    FIGHTER_FALL    ///< Hard knockdown reaction
};

/**
 * @struct FgtAnimation
 * @brief Holds metadata and frame data for a specific animation sequence.
 */
struct FgtAnimation {
    char filepath[64];        ///< SD Card path to the raw animation file (zero heap allocation)
    bool loaded;              ///< True if metadata has been parsed successfully
    uint16_t width;           ///< Width of the sprite
    uint16_t height;          ///< Height of the sprite
    uint16_t numFrames;       ///< Total number of frames in this animation
    uint16_t transparentColor;///< RGB565 color to treat as transparent
    uint16_t* frameDelays;    ///< Array of millisecond delays per frame
    uint32_t pixelsOffset;    ///< Byte offset in the file where pixel data begins
    int cachedFrameIndex;     ///< Used for frame caching optimization
    uint8_t* psramBuffer;     ///< Complete animation cached in PSRAM (if available)
    uint32_t totalPixelsSize; ///< Total size of pixel data in bytes

    FgtAnimation()
        : loaded(false),
          width(0),
          height(0),
          numFrames(0),
          transparentColor(0),
          frameDelays(nullptr),
          pixelsOffset(0),
          cachedFrameIndex(-1),
          psramBuffer(nullptr),
          totalPixelsSize(0) {
        filepath[0] = '\0';
    }
};

/**
 * @struct FighterPlayer
 * @brief Represents an active combatant on the screen.
 */
struct FighterPlayer {
    String name;                ///< Name of the character directory
    int height;                 ///< Native height of the character
    int ground_y;               ///< Y position of the ground (origin)
    int head_y;                 ///< Y position of the head in the stand animation
    int origin_x;               ///< X position of the origin
    int width_px;               ///< Native width of the character
    int frontExtent = 10;       ///< Front body extent relative to origin_x (visual hull)
    int backExtent = 10;        ///< Back body extent relative to origin_x
    FgtAnimation animStand;     ///< Stand / Idle stance animation data
    FgtAnimation animWalk;      ///< Walking animation data
    FgtAnimation animAttack;    ///< Attack animation data
    FgtAnimation animHit;       ///< Hit animation data
    FgtAnimation animWin;       ///< Win animation data
    FgtAnimation animSpecial;   ///< Special attack animation data
    FgtAnimation animSuper;     ///< Super attack animation data
    FgtAnimation animFall;      ///< Fall animation data
    FighterState state;         ///< Current state in the state machine
    
    int x;                      ///< X coordinate position on the matrix
    int y;                      ///< Y coordinate position on the matrix
    int direction;              ///< 1 for moving right, -1 for moving left
    
    int currentFrame;           ///< Index of the currently displayed frame
    uint32_t lastFrameTime;     ///< Millis timestamp of the last frame update
    
    bool hasHit;                ///< True if this player successfully landed a hit
    bool isDead;                ///< True if this player lost the match
};

/**
 * @class FighterEngine
 * @brief The orchestrator for the automated combat display.
 * 
 * Manages loading fighters, pacing the fight sequence, and rendering pixels
 * to the display while managing memory efficiently.
 */
#include "../../include/core/EngineContract.h"
#include "../core/AppEngineContext.h"
#include "FighterStreamUtils.h"

class FighterEngine : public IEngine {
public:
    typedef FighterStreamUtils::FighterMeta FighterMeta;
    typedef FighterStreamUtils::StreamSpriteBox StreamSpriteBox;

    static uint16_t maxPlayerTilePixels(const FighterPlayer& p, int screenW, int screenH, int scale);

    /// JSON snapshot of the overlay's state for GET /api/fighter/status: roster, loader, players,
    /// memory floors and the last notable event. The fighter has no other observable state over the
    /// network, and its failures are otherwise only visible on the serial console.
    static String debugStatusJson();

    FighterEngine();
    ~FighterEngine();

    EngineError initialize(EngineContext* context, const EngineConfig* config) override;
    void activate() override;
    void update(EngineContext* context) override;
    void render(EngineContext* context) override;
    void deactivate() override;
    bool shutdownForDestruction() override;
    void onConfigChanged(const EngineConfig* config) override;
    void onDisplayGeometryChanged(const DisplayGeometry& geometry) override;

    /**
     * @brief Initialize the engine (e.g. read the SD card index).
     */
    void initialize();
    
    /**
     * @brief Start a new fight between two random characters.
     */
    void startFight();
    
    /**
     * @brief Stop the current fight and free memory.
     */
    void stop();
    
    /**
     * @brief Main loop to be called frequently to update animation logic.
     */
    bool loop();
    
    /**
     * @brief Draw the current frame of both fighters to the matrix.
     */
    void draw();
    
    /**
     * @brief Check if a fight is currently ongoing.
     * @return true if combat is active.
     */
    bool isActive() const { return active; }

    bool shouldRetireForCooldown() const {
        return m_readyForEphemeralRetire.load(std::memory_order_acquire);
    }

    static uint32_t peekNextFightCooldownEndMs() {
        return s_nextFightCooldownEndMs.load(std::memory_order_acquire);
    }

    static void clampNextFightCooldownEndMs(uint32_t clampedEndMs) {
        const uint32_t safeEnd = (clampedEndMs == 0U) ? 1U : clampedEndMs;
        s_nextFightCooldownEndMs.store(safeEnd, std::memory_order_release);
    }

private:
    static std::atomic<FighterEngine*> s_lastInstance;   ///< active live overlay instance, cleared atomically before retirement
    static std::atomic<uint32_t> s_nextFightCooldownEndMs; ///< 4-byte .bss timestamp preserving idle_fighter_interval across ephemeral evictions
    const char* m_lastNote = nullptr;       ///< last warning/error this engine logged (zero-allocation string literal)

    Adafruit_GFX* matrix; ///< Display surface/matrix instance
    bool active = false;         ///< Is the engine currently active?
    
    FighterPlayer p1;            ///< Player 1 (Left)
    FighterPlayer p2;            ///< Player 2 (Right)

    // Background Preloader & Non-PSRAM Scanline Streamer (Core 0 FreeRTOS task).
    //
    // FighterEngine is strictly ephemeral: OverlayManager destroys the entire instance
    // (freeing 100% of task stack, roster, and sprite buffers on both ESP32 and ESP32-S3)
    // after each fight (during cooldown), across every rotation switch, and on FrontendSync.
    FighterPlayer nextP1;
    FighterPlayer nextP2;
    std::atomic<bool> isNextReady{false};
    std::atomic<bool> m_rosterLoaded{false};
    std::atomic<bool> m_readyForEphemeralRetire{false};
    std::atomic<bool> m_shutdownSignaled{false};
    std::atomic<bool> m_shutdownNotified{false};
    volatile bool isPreloading = false;
    volatile bool m_taskShouldExit = false;
    std::atomic<bool> m_loaderStopped{false};
    TaskHandle_t loaderTaskHandle = nullptr;
    void signalLoaderStopOnce();

    struct StreamPlayerCmd {
        char filepath[64];
        uint32_t pixelsOffset;
        uint16_t width;
        uint16_t height;
        uint16_t numFrames;
        uint16_t transparentColor;
        int16_t x;
        int16_t y;
        int16_t currentFrame;
        int8_t direction;
        bool valid;
        bool invert;
    };

    struct StreamComposeCmd {
        uint32_t fightEpoch;
        uint16_t screenW;
        uint16_t screenH;
        uint16_t slot0CapPixels;
        uint16_t slot1CapPixels;
        uint8_t scale;
        bool p1First;
        StreamPlayerCmd p1;
        StreamPlayerCmd p2;
    };

    struct StreamTileCacheKey {
        char filepath[64];
        int16_t frame;
        int16_t clipX;
        int16_t visY0;
        int16_t visY1;
        uint16_t w;
        uint16_t h;
        int8_t direction;
        uint8_t scale;
        bool invert;
        bool valid;
    };

    static constexpr uint16_t kStreamTransparent = 0x0020U;
    std::atomic<uint32_t> m_fightEpoch{0};            ///< Odd = active fight, even = idle
    std::atomic<uint32_t> m_streamCmdSeq{0};          ///< Seqlock counter (odd = writing, even = committed)
    StreamComposeCmd m_streamCmd;                     ///< Latest frame composition command from Core 1
    uint16_t* m_streamPlanes[2] = {nullptr, nullptr}; ///< Core 0 double-buffered compact RGB565 sprite tiles (!m_hasPsram)
    StreamSpriteBox m_streamBoxes[2][2];              ///< Clipped screen boxes for [planeIdx][drawOrder 0..1]
    StreamTileCacheKey m_streamSlotKeys[2];           ///< Cached sprite tile keys of last published front buffer
    uint32_t m_streamPlaneCapPixels = 0;
    uint16_t m_streamPlaneW = 0;
    uint16_t m_streamPlaneH = 0;
    std::atomic<uint32_t> m_publishedStreamState{0};  ///< (fightEpoch << 2) | (validBit << 1) | planeIdx
    FsFile m_streamFileP1;
    FsFile m_streamFileP2;
    char m_streamOpenPathP1[64];
    char m_streamOpenPathP2[64];
    int16_t m_lastSubmittedP1Frame = -1;
    int16_t m_lastSubmittedP2Frame = -1;
    int16_t m_lastSubmittedP1X = 0;
    int16_t m_lastSubmittedP1Y = 0;
    int16_t m_lastSubmittedP2X = 0;
    int16_t m_lastSubmittedP2Y = 0;
    uint8_t m_lastSubmittedP1State = 0xFF;
    uint8_t m_lastSubmittedP2State = 0xFF;
    bool m_lastSubmittedP1First = false;

    void startLoaderTaskIfNeeded();
    static void loaderTaskFunc(void* param);
    void runBackgroundPreload();
    void triggerBackgroundPreload();

    static const FgtAnimation* activeAnimForPlayer(const FighterPlayer& p);
    static void fillStreamPlayerCmd(StreamPlayerCmd& dst, const FighterPlayer& p);
    void endFightEpochOnCore1();
    void abortActiveFightFromCore0(const char* note);
    void publishStreamComposeCmd(bool force);
    void composeStreamFrameOnCore0(uint32_t& lastSeq, uint32_t& lastEpoch);
    bool streamPlayerToPlane(const StreamPlayerCmd& cmd, FsFile& cachedFile, char* cachedPath,
                             uint16_t* dstBuf, int dstStride, int dstOriginX, int dstOriginY,
                             int dstW, int dstH, int visY0, int visY1, int scale);
    void releaseStreamResourcesOnCore0();

    int numAvailableFighters = 0;   ///< Number of total indexed fighters
    FighterMeta* m_roster = nullptr; ///< Fast roster cache stored in PSRAM on PSRAM targets
    uint32_t retryDelayEnd = 0;     ///< Delay timer for retry logic
    uint32_t lastMoveTime = 0;      ///< Timer for horizontal movement pacing
    
    String getFightersDir();
    bool getRandomFighter(FighterPlayer& p);
    bool pickPairFromIndexOnSd(const char* indexPath, FighterMeta& outP1, FighterMeta& outP2);
    
    void loadRoster();
    bool loadFighterAnim(FgtAnimation& anim, const char* filepath);
    void freeFighter(FighterPlayer& p);
    void freeAnim(FgtAnimation& anim);
    void computeStandBounds(FighterPlayer& p);
    
    void setPlayerState(FighterPlayer& p, FighterState newState);
    void drawPlayer(FighterPlayer& p, int offsetY = 0);
    
    uint32_t fightStartTime = 0;    ///< Timestamp when the fight began
    uint32_t fightEndTime = 0;      ///< Timestamp when the fight concludes
    uint32_t faceoffStartTime = 0;  ///< Timestamp when both fighters reached the face-off position
    
    uint32_t hitStopUntilMillis = 0; ///< Hit-stop pause end time
    int shakeRemainingFrames = 0;    ///< Number of frames left for screen shake
    
    String loadDir;
    String cachedFightersDir;
    int cachedScaleClass = 0;
#if AM_CAP_PSRAM_FEATURES
    bool m_hasPsram = false;
#else
    enum : bool { m_hasPsram = false };
#endif
};

#endif

