#ifndef MARIOCLOCK_H
#define MARIOCLOCK_H

#include "../ClockEngine.h"
#include "ClockFaceFont.h"

/**
 * Side-scrolling platform clock, in the spirit of the 64x64 "Clockwise" Mario face but laid out for
 * a wide panel.
 *
 * The clock itself keeps the square proportions of the original in the middle of the panel: two
 * blocks holding the hours and the minutes, with the ground running the full width and the hills and
 * clouds spread out to fill the sides rather than a square scene stretched across. Once a minute the
 * runner comes in from the left, jumps under a block in the middle, which knocks it up and flips its
 * digits, and carries on out to the right.
 *
 * All the art is drawn here, so the face carries no assets from another project. Geometry follows
 * the panel height (`s = h / 32`), which gives 256x64 a full-size scene and 128x32 the same scene at
 * half scale with the ground and sprite thinned to suit.
 */
class MarioClock : public ClockFace {
public:
    MarioClock(IDrawingSurface* display, const EngineConfig* config = nullptr);
    void draw(const TimeData& t) override;
    void update() override;
    void onDisplayGeometryChanged(const DisplayGeometry& geometry) override;
    /// The face paints every pixel of the scene itself, and only when something moved.
    bool wantsClear() const override { return false; }
    bool hasNewFrame() const override { return m_hasFrame; }
    // Coming on screen shows the current time straight away; Mario only runs for a minute that changes while the
    // face is up (otherwise the digits from its last visit stay until he strikes the block).
    void onActivated() override { m_dirty = 2; m_hasFrame = true; m_snapToNow = true; }

private:
    enum class Phase : uint8_t { Waiting, RunIn, Jump, Kick, RunOut };

    TimeData storedTime;
    ClockFaceFont faceFont;

    int lastMinute = -1;
    uint32_t lastFrameMs = 0;
    Phase phase = Phase::Waiting;
    float runnerX = -40.0f;     ///< runner centre, pixels; starts off the left edge
    float runnerY = 0.0f;
    uint8_t climbStage = 0;     ///< multi-stage platform ascent in portrait mode
    float jumpT = 0.0f;         ///< 0..1 through the jump arc
    int jumpTarget = 1;         ///< block the jump is aimed at: 0 hours, 1 minutes
    float blockBounce[2] = { 0.0f, 0.0f };
    bool pendingDigits = false; ///< digits flip when the block is actually hit
    char shownHH[4] = "--";
    char shownMM[4] = "--";

    // 128x32 compact shell-kick animation
    float shellX = 40.0f;
    float shellDir = 1.0f;
    float jumpStartX = 0.0f;
    float jumpTargetX = 0.0f;
    bool coinPop = false;

    uint8_t m_dirty = 2;        ///< full repaints still owed (both DMA buffers)
    bool m_hasFrame = true;
    bool m_snapToNow = true;   ///< next update shows the current time without the run-in

    void drawScene(int w, int h);
    void drawBlockAt(int x, int y, const char* text, bool downscaled = false);
    void blitSprite(const uint16_t* palette, const uint8_t* packedPixels, int w, int h, int x, int y, bool transparent, bool flipH = false);
};

#endif
