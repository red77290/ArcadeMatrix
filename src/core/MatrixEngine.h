/**
 * @file MatrixEngine.h
 * @brief Manages the HUB75 hardware initialization and DMA buffering.
 * 
 * This class abstracts the ESP32-HUB75-MatrixPanel-I2S-DMA library, providing
 * dynamic memory configuration based on panel size to prevent Out-Of-Memory (OOM) crashes.
 */
#pragma once
#include <Arduino.h>
#include <atomic>
#include <vector>
#include <memory>

#define private protected
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>
#undef private

#include "ConfigLoader.h"

#include "drawing/IPresentationBackend.h"
#include "../hal/BuildCapabilities.h"

class Hub75PresentationBackend;

#ifndef MATRIX_TX_ADJUST
#if defined(ESP32_THE_ORIG) || ((defined(CONFIG_IDF_TARGET_ESP32) || defined(HARDWARE_PROFILE_ESP32_DEV)) && !defined(CONFIG_IDF_TARGET_ESP32S3))
#define MATRIX_TX_ADJUST(x_coord) (((x_coord) & 1U) ? ((x_coord) - 1) : ((x_coord) + 1))
#else
#define MATRIX_TX_ADJUST(x_coord) (x_coord)
#endif
#endif

/**
 * @class FastMatrixPanel
 * @brief The HUB75 panel with a cheap black fill and optimized row-wise DMA blit.
 *
 * `fillScreen(0)` is what nearly every engine does first on every frame. The library implements it
 * as a per-pixel write, which on a PSRAM-resident DMA buffer costs a read-modify-write plus a cache
 * write-back per colour plane per pixel: about 100 ms for 256x64, and the reason the animated clock
 * faces ran at 7-8 fps on the ESP32-S3 Waveshare board. The library also has the row-wise
 * initialiser it uses at boot (`clearFrameBuffer`), which rewrites each row sequentially with one
 * write-back per row and leaves the buffer exactly as a black fill would, once the brightness (OE)
 * bits are re-applied. Black fills go there; any other colour takes the library path.
 *
 * `clearFrameBuffer` needs the id of the buffer being drawn, which the library keeps private, so
 * MatrixEngine tells the panel about every flip (there is a single flip site, `present()`) and the
 * brightness it last applied.
 *
 * Additionally, FastMatrixPanel provides `blitCanvas565()` to stream an entire RGB565 canvas
 * directly into the back-buffer DMA plane words using sequential row bursts, and an optimized
 * `drawPixel()` that performs proper CIE 1931 bit-depth scaling to prevent color wrapping
 * when colorDepth < 8.
 */
class FastMatrixPanel : public MatrixPanel_I2S_DMA {
public:
    using MatrixPanel_I2S_DMA::MatrixPanel_I2S_DMA;
#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(SPIRAM_DMA_BUFFER)
    ~FastMatrixPanel() override;
#endif

    void fillScreen(uint16_t color) override;
    void drawPixel(int16_t x, int16_t y, uint16_t color) override;
    void drawFastVLine(int16_t x, int16_t y, int16_t h, uint16_t color) override;
    void drawFastHLine(int16_t x, int16_t y, int16_t w, uint16_t color) override;
    void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) override;
    void blitCanvas565(const uint16_t* src, int canvasWidth, int canvasHeight);

    /// Called once after begin(): the library flips once inside begin(), so with double buffering
    /// the back buffer is 1 at that point.
    void setBuffering(bool doubleBuffered);
    void noteFlip() { if (m_double) m_back ^= 1; }
    void rememberBrightness8(uint8_t b) { m_brightness8 = b; }
    uint8_t getBrightness8() const { return m_brightness8; }
    size_t getDmaAllocatedBytes() const;
    void initLuts(uint8_t depth);
    uint8_t getActiveBackBuffer() const { return m_back; }
    void flushDirtyRows();
#if defined(SPIRAM_DMA_BUFFER)
    void flushBackbufferRow(uint8_t row);
#else
    inline void flushBackbufferRow(uint8_t) {}
#endif
    AM_HOT_IRAM uint16_t* getBackbufferRowPlane(uint8_t row, uint8_t plane);
    /// Returns the live hardware DMA scan row `[0 .. ROWS_PER_FRAME - 1]` on single-buffered ESP32-S3 LCD_CAM
    /// panels, or `-1` when unavailable / double-buffered / unsupported target.
#if defined(CONFIG_IDF_TARGET_ESP32S3)
    int getActiveDmaScanRow();
#else
    inline int getActiveDmaScanRow() { return -1; }
#endif
    const uint8_t* getLutR() const { return m_lut_r; }
    const uint8_t* getLutG() const { return m_lut_g; }
    const uint8_t* getLutB() const { return m_lut_b; }

#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(SPIRAM_DMA_BUFFER)
    uint32_t shadowGen() const noexcept {
        return m_shadowGen.load(std::memory_order_acquire);
    }
    void invalidateShadow() noexcept;
    void invalidateFastEncodeState() noexcept;
    AM_HOT_IRAM bool tryFastEncodeCanvas(
        const uint16_t* canvas,
        size_t canvasStridePixels,
        uint32_t dirtyScanRows,
        DmaRowSync rowSync,
        void* syncCtx,
        uint32_t& outEncodeUs
    );
#else
    uint32_t shadowGen() const noexcept { return m_shadowGen; }
    void invalidateShadow() noexcept;
    inline void invalidateFastEncodeState() noexcept { invalidateShadow(); }
#endif

private:
#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(SPIRAM_DMA_BUFFER)
    struct SramEncodeScratch;
    void releaseFastEncodeResources() noexcept;
    SramEncodeScratch* m_sramScratch = nullptr;
    uint16_t* m_presentedShadow = nullptr;
    std::atomic<uint32_t> m_templateGen{1U};
    std::atomic<uint32_t> m_shadowGen{1U};
    uint32_t m_cachedTemplateGen = 0U;
    uint32_t m_cachedShadowGen = 0U;
#else
    uint32_t m_shadowGen = 1U;
#endif
    bool m_double = false;
    int m_back = 0;
    uint8_t m_brightness8 = 64;
    uint8_t m_depth = 8;
    uint32_t m_dirtyRows[2] = {0, 0};
#if defined(CONFIG_IDF_TARGET_ESP32S3)
    int8_t m_gdmaTxChan = -1;
    uintptr_t m_gdmaFirstDescAddr = 0;
    uintptr_t m_gdmaLastDescAddr = 0;
    uint32_t m_gdmaTotalDescs = 0;
#endif
    uint8_t m_lut_r[32];
    uint8_t m_lut_g[64];
    uint8_t m_lut_b[32];
};

enum class ReconfigureFailure : uint8_t {
    None = 0,
    InvalidDepth,
    Throttled,
    TargetDmaAllocFailed,
    FallbackDmaAllocFailed,
    Frame0PresentationFailed,
    NoValidPipeline
};

/**
 * @struct ReconfigureResult
 * @brief Telemetry and outcome of a dynamic presentation pipeline reconfiguration (Invariant 21).
 */
struct ReconfigureResult {
    bool success = false;
    uint8_t previousDepth = 0;
    uint8_t requestedDepth = 0;
    uint8_t effectiveDepth = 0;
    size_t dmaBytes = 0;
    uint32_t blankDurationUs = 0;
    bool fallbackAttempted = false;
    bool fallbackUsed = false;
    ReconfigureFailure failureReason = ReconfigureFailure::None;
    const char* failureReasonStr = nullptr;
};

/**
 * @class MatrixEngine
 * @brief Wrapper for the HUB75 I2S DMA Matrix Panel.
 */
class MatrixEngine {
public:
    /**
     * @brief Construct a new Matrix Engine object.
     */
    MatrixEngine();
    
    /**
     * @brief Destroy the Matrix Engine object and free DMA memory.
     */
    ~MatrixEngine();

    /**
     * @brief Initialize the hardware matrix panel.
     * 
     * Configures HUB75 DMA bitplanes and presentation backend using effective color depth
     * resolved by PipelineSelectionPolicy.
     * 
     * @param config The MatrixConfig loaded from config.json
     * @param effectiveColorDepth Effective color depth (1..8 bits, or 0 = auto-evaluate)
     * @return true if DMA allocation and initialization succeeded.
     * @return false if out of memory or initialization failed.
     */
    bool begin(const MatrixConfig& config, uint8_t effectiveColorDepth = 0);

    /**
     * @brief Atomically reconfigures the HUB75 DMA presentation pipeline to targetDepth (Invariant 21).
     * Enforces complete hardware OE blanking throughout the entire teardown, reallocation, and initial frame commit.
     *
     * @param targetDepth Target color depth (1..8 bits).
     * @return ReconfigureResult Outcome with telemetry and microsecond blanking duration.
     */
    ReconfigureResult reconfigurePresentationPipeline(uint8_t targetDepth);

    /**
     * @brief Blanks the output (OE HIGH) and frees the whole HUB75 DMA sandbox, keeping the cached
     * configuration. The next reconfigurePresentationPipeline() re-allocates it (throttle bypassed).
     * Used by the teardown-then-measure rotation sequence so the colour depth is chosen on an emptied
     * zone instead of next to the outgoing panel allocation. Core 1 only, never on the render hot path.
     */
    void releasePanel();

    /** @return true while a DMA panel is allocated. */
    bool hasPanel() const { return display != nullptr; }

    uint8_t getActiveColorDepth() const { return m_activeColorDepth; }
    
    /**
     * @brief Commits Frame 0 (initial deterministic black frame) via presentation backend.
     * Guaranteed to present black to active and back buffers.
     */
    PresentationTiming commitFirstFrame();
    
    /**
     * @brief Clear the entire matrix screen.
     */
    void clear();
    
    /**
     * @brief Set the global hardware brightness of the matrix.
     * 
     * @param brightness 0-255 brightness level.
     */
    void setBrightness(uint8_t brightness);
    
    /**
     * @brief Get the underlying DMA display object.
     * 
     * Direct access is provided for fast drawing operations required by 
     * the GifEngine and FighterEngine.
     * 
     * @return MatrixPanel_I2S_DMA* Pointer to the display instance.
     */
    MatrixPanel_I2S_DMA* getDisplay();

    /**
     * @brief Blit a full RGB565 canvas buffer directly into the DMA back buffer.
     * Sequential row-wise burst write bypassing per-pixel overhead.
     */
    void blitCanvas565(const uint16_t* src, int canvasWidth, int canvasHeight);
    FastMatrixPanel* getFastPanel() { return m_panel; }

    /**
     * @brief Flip the DMA buffers (show the back buffer, draw into the other one) and count it.
     *
     * Every flip in the firmware goes through here so the count's parity always says which physical
     * buffer is currently the back buffer. GifEngine relies on that to keep one shadow copy per
     * buffer and push only the pixels that changed since that buffer was last drawn.
     */
    void present();
    uint32_t flipCount() const { return m_flipCount; }
    bool isDoubleBuffered() const { return m_doubleBuffered; }

    /**
     * @brief Record that something other than the active engine drew into a framebuffer: an overlay,
     * a notice, the power-off clear, an orientation transition. Engines that skip unchanged pixels
     * compare this generation with the one they last synced to and redraw everything after a change.
     */
    void markExternalDraw() { m_externalDrawGeneration++; }
    uint32_t externalDrawGeneration() const { return m_externalDrawGeneration; }

    /**
     * @brief Temporarily blanks or restores the display output (used for glitch-free buffer swaps).
     */
    void setBlank(bool blank);
    bool isBlanked() const { return m_blanked; }

    /**
     * @brief Get the active presentation backend driving the HUB75 DMA pipeline.
     */
    IPresentationBackend* getPresentationBackend();

private:
    MatrixPanel_I2S_DMA* display; ///< Pointer to the underlying DMA library instance
    FastMatrixPanel* m_panel = nullptr; ///< same object as `display`, typed for the fast clear hooks
    std::unique_ptr<Hub75PresentationBackend> m_presentationBackend;
    MatrixConfig m_cachedConfig;
    uint8_t m_activeColorDepth = 0;
    int8_t m_oePin = -1;
    uint32_t m_flipCount = 0;
    uint32_t m_externalDrawGeneration = 0;
    bool m_doubleBuffered = false;
    bool m_blanked = false;
    uint32_t m_lastReconfigMs = 0;
    uint8_t m_savedBrightness8 = 64;
    static constexpr uint32_t MIN_RECONFIG_INTERVAL_MS = 500;
};

