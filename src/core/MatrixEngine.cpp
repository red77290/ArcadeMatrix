#include "MatrixEngine.h"
#include "RenderStats.h"
#include <cstring>
#if defined(SPIRAM_DMA_BUFFER)
#include "rom/cache.h"   // the DMA engine reads PSRAM directly: every write below must be written back
#endif
#if defined(ESP32)
#include <esp_heap_caps.h>
#endif
#if defined(ESP32) && !defined(UNIT_TEST)
#include <driver/gpio.h>
#endif
#if defined(CONFIG_IDF_TARGET_ESP32S3) && !defined(UNIT_TEST)
#if __has_include(<soc/gdma_struct.h>) && __has_include(<soc/gdma_channel.h>) && __has_include(<soc/lcd_cam_struct.h>) && __has_include(<hal/dma_types.h>)
#include <soc/gdma_struct.h>
#include <soc/gdma_channel.h>
#include <soc/lcd_cam_struct.h>
#include <soc/soc.h>
#include <hal/dma_types.h>
#define ARCADEMATRIX_HAS_S3_GDMA_SCAN_PROBE 1
#endif
#endif
#include <esp_task_wdt.h>

RenderStats g_renderStats;
#include "../hal/HardwareHAL.h"
#include "../hal/BoardProfile.h"
#include "Logger.h"
#include "drawing/Hub75BulkEncoder.h"
#include "drawing/Hub75PresentationBackend.h"
#include "drawing/PipelineSelectionPolicy.h"
#include "drawing/Hub75DmaLayout.h"
#include "drawing/DmaMemoryLayout.h"
#include "../../include/HardwareProfile.h"

/**
 * @brief Construct a new Matrix Engine object.
 * Initializes the display pointer to nullptr.
 */
MatrixEngine::MatrixEngine() : display(nullptr) {}

/**
 * @brief Destroy the Matrix Engine object.
 * Safely deletes the display instance and frees DMA memory.
 */
MatrixEngine::~MatrixEngine() {
    m_presentationBackend.reset();
    if (display) {
        delete display;
    }
}

/**
 * @brief Initialize the hardware matrix panel.
 * 
 * Automatically adjusts color depth and double-buffering based on the total 
 * physical pixel count to prevent ESP32 memory limits from being exceeded.
 * 
 * @param config The MatrixConfig loaded from config.json
 * @return true if DMA allocation and initialization succeeded.
 * @return false if out of memory or initialization failed.
 */
bool MatrixEngine::begin(const MatrixConfig& config, uint8_t effectiveColorDepth) {
    if (display) {
        delete display;
        display = nullptr;
        m_panel = nullptr;
    }
    int8_t out1[3] = {MATRIX_R1_PIN, MATRIX_G1_PIN, MATRIX_B1_PIN};
    int8_t out2[3] = {MATRIX_R2_PIN, MATRIX_G2_PIN, MATRIX_B2_PIN};
    int8_t pins1[3] = {MATRIX_R1_PIN, MATRIX_G1_PIN, MATRIX_B1_PIN};
    int8_t pins2[3] = {MATRIX_R2_PIN, MATRIX_G2_PIN, MATRIX_B2_PIN};
    
    if (config.rgbSequence.length() >= 3) {
        String seq = config.rgbSequence;
        seq.toUpperCase();
        for(int i = 0; i < 3; i++) {
            if(seq[i] == 'R') { out1[0] = pins1[i]; out2[0] = pins2[i]; }
            else if(seq[i] == 'G') { out1[1] = pins1[i]; out2[1] = pins2[i]; }
            else if(seq[i] == 'B') { out1[2] = pins1[i]; out2[2] = pins2[i]; }
        }
    }

    HUB75_I2S_CFG::i2s_pins _pins;
    BoardProfile::current().populateMatrixPins(_pins);
    _pins.r1 = out1[0]; _pins.g1 = out1[1]; _pins.b1 = out1[2];
    _pins.r2 = out2[0]; _pins.g2 = out2[1]; _pins.b2 = out2[2];
    if (config.height < 64) {
        _pins.e = -1;
    }

    HUB75_I2S_CFG mxconfig(
        config.width,      // Module width
        config.height,     // Module height
        config.chainLength,// Chain length
        _pins              // Custom pin mapping
    );
    
    uint16_t totalWidth = config.width * (config.chainLength > 0 ? config.chainLength : 1);
    bool hasPsram = hardwareHAL.capabilities().hasPsram;

    auto pipeRes = PipelineSelectionPolicy::evaluate(
        totalWidth,
        config.height,
        effectiveColorDepth > 0 ? effectiveColorDepth : config.colorDepth,
        config.render_pipeline,
        hasPsram
    );
    uint8_t depth = effectiveColorDepth > 0 ? effectiveColorDepth : pipeRes.effectiveColorDepth;

    const Hub75RowDecoder rowDecoder = resolveHub75RowDecoder(config.rowAddressMode);
    LOGI("MatrixEngine", "Effective color depth: %u bits (configured=%d, geometry=%ux%u, psram=%d, row_addr=%u)",
         depth, config.colorDepth, totalWidth, config.height, hasPsram, (unsigned)rowDecoder);
    
    mxconfig.setPixelColorDepthBits(depth);
    mxconfig.min_refresh_rate = config.limitRefreshRateHz > 0 ? config.limitRefreshRateHz : 90;
    mxconfig.latch_blanking = config.latchBlanking > 0 ? config.latchBlanking : 8;
    mxconfig.clkphase = config.clkPhase;

    String chip = config.driverChip;
    chip.toUpperCase();
    if (chip == "FM6124") {
        mxconfig.driver = HUB75_I2S_CFG::FM6124;
    } else if (chip == "FM6126" || chip == "FM6126A") {
        mxconfig.driver = HUB75_I2S_CFG::FM6126A;
    } else if (chip == "ICN2038S" || chip == "ICN2037" || chip == "SM16208") {
        mxconfig.driver = HUB75_I2S_CFG::ICN2038S;
    } else if (chip == "MBI5124") {
        mxconfig.driver = HUB75_I2S_CFG::MBI5124;
    } else if (chip == "DP3246") {
        mxconfig.driver = HUB75_I2S_CFG::DP3246;
    } else {
        mxconfig.driver = HUB75_I2S_CFG::SHIFTREG;
    }

    // Row addressing (row_address_mode, see docs/CONFIGURATION.md).
    // 1 = 595/SM5368 shift register, 5 = SM5266P shift register + DE,
    // 0 (and legacy 2..4) = default binary ABCDE decoder (TYPE138).
    if (rowDecoder == Hub75RowDecoder::Sm5266p) {
        mxconfig.line_decoder = HUB75_I2S_CFG::SM5266P;
    } else if (rowDecoder == Hub75RowDecoder::ShiftReg595) {
        mxconfig.line_decoder = HUB75_I2S_CFG::TYPE595;
    } else {
        mxconfig.line_decoder = HUB75_I2S_CFG::TYPE138;
    }

    mxconfig.double_buff = pipeRes.descriptor.dmaDoubleBuffered;

    if (hasPsram) {
        LOGI("MatrixEngine", "PSRAM found. DMA buffering will use PSRAM safely.");
#if defined(CONFIG_IDF_TARGET_ESP32S3)
        LOGW("MatrixEngine", "WARNING: default HUB75 pin map uses GPIO32/33 which conflicts with ESP32-S3 octal PSRAM. Verify/adjust pin map if needed.");
#endif
    }

    // Initialize display object
    LOGI("MatrixEngine", "Allocating FastMatrixPanel...");
    m_panel = new FastMatrixPanel(mxconfig);
    display = m_panel;
    
    // Allocate memory and start DMA
    LOGI("MatrixEngine", "Calling display->begin()...");
    esp_task_wdt_reset();
    if (!display->begin()) {
        LOGE("MatrixEngine", "Failed to allocate memory for Matrix DMA!");
        delete display;
        display = nullptr;
        m_panel = nullptr;
        m_presentationBackend.reset();
        return false;
    }
    esp_task_wdt_reset();
    LOGI("MatrixEngine", "display->begin() succeeded.");

#if defined(ESP32) && !defined(UNIT_TEST)
    if (config.signalDamping) {
        if (_pins.clk >= 0) {
            gpio_set_drive_capability((gpio_num_t)_pins.clk, GPIO_DRIVE_CAP_1);
        }
        if (_pins.lat >= 0) {
            gpio_set_drive_capability((gpio_num_t)_pins.lat, GPIO_DRIVE_CAP_2);
        }
        LOGI("MatrixEngine", "HUB75 signal damping enabled (CLK=%d: CAP_1/10mA, LAT=%d: CAP_2/20mA)",
             (int)_pins.clk, (int)_pins.lat);
    }
#endif

    m_doubleBuffered = mxconfig.double_buff;
    m_panel->setBuffering(m_doubleBuffered);
    display->setBrightness8(64); // Safe default brightness
    m_panel->rememberBrightness8(64);

    m_cachedConfig = config;
    m_activeColorDepth = depth;
    m_oePin = _pins.oe;
    m_flipCount = 0;
    m_panel->initLuts(depth);
    m_panel->invalidateFastEncodeState();

    // Initialize Presentation Backend FIRST, purely constructive with zero frame presentation
    LOGI("MatrixEngine", "Initializing Hub75PresentationBackend...");
    m_presentationBackend.reset(new Hub75PresentationBackend(
        this, totalWidth, config.height, depth, m_doubleBuffered
    ));

    esp_task_wdt_reset();
    LOGI("MatrixEngine", "MatrixEngine::begin complete.");

    return true;
}

PresentationTiming MatrixEngine::commitFirstFrame() {
    if (m_presentationBackend) {
        return m_presentationBackend->commitFirstFrame();
    }
    PresentationTiming pt;
    pt.result = PresentationResult::BackendUnavailable;
    return pt;
}

void MatrixEngine::releasePanel() {
    if (!display) return;
    if (m_panel) m_savedBrightness8 = m_panel->getBrightness8();
    setBlank(true);
    if (m_oePin >= 0) {
        pinMode(m_oePin, OUTPUT);
        digitalWrite(m_oePin, HIGH); // OE active-low: HIGH = LEDs disabled
    }
    delete display;
    display = nullptr;
    m_panel = nullptr;
    LOGI("MatrixEngine", "Panel released (DMA sandbox freed). Free=%u, LargestBlock=%u",
         (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
}

ReconfigureResult MatrixEngine::reconfigurePresentationPipeline(uint8_t targetDepth) {
    ReconfigureResult res;
    res.previousDepth = m_activeColorDepth;
    res.requestedDepth = targetDepth;
    res.effectiveDepth = m_activeColorDepth;

    if (targetDepth < 2 || targetDepth > 8) {
        res.failureReason = ReconfigureFailure::InvalidDepth;
        res.failureReasonStr = "Invalid target depth (must be 2..8)";
        return res;
    }

    // Throttle only protects a live panel; a released panel (display == nullptr) must be rebuilt.
    if (display != nullptr && m_lastReconfigMs > 0 && (millis() - m_lastReconfigMs < MIN_RECONFIG_INTERVAL_MS)) {
        res.success = false;
        res.effectiveDepth = m_activeColorDepth;
        res.fallbackUsed = false;
        res.failureReason = ReconfigureFailure::Throttled;
        res.failureReasonStr = "Reconfiguration throttled (interval < 500 ms)";
        return res;
    }

    if (targetDepth == m_activeColorDepth && display != nullptr) {
        res.success = true;
        res.effectiveDepth = m_activeColorDepth;
        res.fallbackUsed = false;
        res.dmaBytes = m_panel ? m_panel->getDmaAllocatedBytes() : 0;
        return res;
    }

    m_lastReconfigMs = millis();
    LOGI("MatrixEngine", "Starting Presentation Pipeline Reconfiguration: %u -> %u bits...",
         m_activeColorDepth, targetDepth);

    uint32_t startUs = micros();

    // Invariant 21 (HUB75 Output Isolation):
    // Blank display output immediately via hardware OE pin to prevent any optical glitches or scanline debris
    setBlank(true);
    if (m_oePin >= 0) {
        pinMode(m_oePin, OUTPUT);
        digitalWrite(m_oePin, HIGH); // OE active-low: HIGH = LEDs completely disabled
    }

    uint8_t prevBrightness = m_panel ? m_panel->getBrightness8() : m_savedBrightness8;

    // Teardown previous DMA display
    if (display) {
        delete display;
        display = nullptr;
        m_panel = nullptr;
    }

    // Progressive Fallback Attempt: step gracefully 8 -> 7 -> 6 -> 5 -> 4 -> 2 bits instead of cliff-dropping to 4 bits
    bool allocSuccess = begin(m_cachedConfig, targetDepth);
    uint8_t currentAllocDepth = targetDepth;

    if (!allocSuccess) {
        uint8_t fallbacks[] = {7, 6, 5, 4, 2};
        for (uint8_t fbDepth : fallbacks) {
            if (fbDepth < currentAllocDepth) {
                LOGW("MatrixEngine", "Target depth %u failed! Initiating Progressive Fallback Attempt to %u bits...",
                     currentAllocDepth, fbDepth);
                if (begin(m_cachedConfig, fbDepth)) {
                    allocSuccess = true;
                    currentAllocDepth = fbDepth;
                    break;
                }
            }
        }
    }

    // Invariant P0: If target and all fallbacks fail, maintain OE HIGH (PresentationRecovery)
    if (!allocSuccess || display == nullptr) {
        LOGE("MatrixEngine", "CRITICAL: Target depth %u and all fallbacks failed! Entering PresentationRecovery (OE held HIGH).",
             targetDepth);
        res.success = false;
        res.effectiveDepth = 0;
        res.fallbackAttempted = true;
        res.fallbackUsed = false;
        res.failureReason = ReconfigureFailure::NoValidPipeline;
        res.failureReasonStr = "Target and fallback DMA allocations failed";
        setBlank(true);
        if (m_oePin >= 0) {
            digitalWrite(m_oePin, HIGH); // Keep LEDs dark: no unhandled visible output
        }
        return res;
    }

    // Restore brightness
    if (m_panel) m_panel->invalidateFastEncodeState();
    display->setBrightness8(prevBrightness);
    if (m_panel) {
        m_panel->rememberBrightness8(prevBrightness);
        m_panel->invalidateFastEncodeState();
    }

    // Invariant P0: Commit Frame 0 to the newly allocated DMA pipeline via PresentationBackend before releasing OE
    bool frame0Committed = false;
    if (m_presentationBackend) {
        PresentationTiming pt = m_presentationBackend->commitFirstFrame();
        frame0Committed = (pt.result == PresentationResult::Ok);
    }

    if (!frame0Committed) {
        LOGE("MatrixEngine", "CRITICAL: Frame 0 commit failed! Maintaining OE HIGH.");
        res.success = false;
        res.effectiveDepth = 0;
        res.fallbackAttempted = (currentAllocDepth != targetDepth);
        res.fallbackUsed = false;
        res.failureReason = ReconfigureFailure::Frame0PresentationFailed;
        res.failureReasonStr = "Frame 0 commit failed";
        setBlank(true);
        if (m_oePin >= 0) {
            digitalWrite(m_oePin, HIGH);
        }
        return res;
    }

    // Invariant P0: OE LOW is strictly conditioned on firstFrameCommitted == true
    setBlank(false);
    if (m_oePin >= 0) {
        digitalWrite(m_oePin, LOW); // OE enabled: clean unblanking
    }

    res.success = true;
    res.effectiveDepth = m_activeColorDepth;
    res.fallbackAttempted = (currentAllocDepth != targetDepth);
    res.fallbackUsed = (res.effectiveDepth != res.requestedDepth);
    res.dmaBytes = m_panel ? m_panel->getDmaAllocatedBytes() : 0;
    res.blankDurationUs = micros() - startUs;
    LOGI("MatrixEngine", "Presentation Pipeline Reconfiguration completed in %u us (%s, requested=%u, effective=%u bits, fallbackUsed=%d, dmaBytes=%u)",
         res.blankDurationUs, res.success ? "SUCCESS" : "FAILED", res.requestedDepth, res.effectiveDepth, res.fallbackUsed, (unsigned)res.dmaBytes);

    return res;
}

IPresentationBackend* MatrixEngine::getPresentationBackend() {
    return m_presentationBackend.get();
}

void MatrixEngine::present() {
    if (!display) return;
    if (m_panel) m_panel->flushDirtyRows();
    display->flipDMABuffer();
    if (m_panel) m_panel->noteFlip();
    m_flipCount++;
    g_renderStats.presents++;
}

void MatrixEngine::clear() {
    if (display) {
        if (m_panel) m_panel->invalidateFastEncodeState();
        display->clearScreen();
        if (m_panel) m_panel->invalidateFastEncodeState();
    }
}

void MatrixEngine::setBrightness(uint8_t brightness) {
    if (display) {
        if (brightness == 0) {
            if (m_panel) m_panel->invalidateFastEncodeState();
            display->setBrightness8(0);
            if (m_panel) {
                m_panel->rememberBrightness8(0);
                m_panel->invalidateFastEncodeState();
            }
            return;
        }
        // brightness is 0-100 (percentage), setBrightness8 expects 0-255
        uint8_t scaledBrightness = (brightness * 255) / 100;
        if (scaledBrightness < 25) {
            scaledBrightness = 25; // Minimum floor to prevent driver chip OE pulse blanking
        }
        if (m_panel) m_panel->invalidateFastEncodeState();
        display->setBrightness8(scaledBrightness);
        if (m_panel) {
            m_panel->rememberBrightness8(scaledBrightness);
            m_panel->invalidateFastEncodeState();
        }
    }
}

void MatrixEngine::setBlank(bool blank) {
    if (!display) return;
    if (m_panel) m_panel->invalidateFastEncodeState();
    if (blank) {
        display->setBrightness8(0);
        m_blanked = true;
    } else {
        uint8_t b = m_panel ? m_panel->getBrightness8() : 64;
        display->setBrightness8(b);
        m_blanked = false;
    }
    if (m_panel) m_panel->invalidateFastEncodeState();
}

MatrixPanel_I2S_DMA* MatrixEngine::getDisplay() {
    return display;
}

void MatrixEngine::blitCanvas565(const uint16_t* src, int canvasWidth, int canvasHeight) {
    if (m_panel) {
        m_panel->blitCanvas565(src, canvasWidth, canvasHeight);
    }
}

size_t FastMatrixPanel::getDmaAllocatedBytes() const {
    return Hub75DmaLayout::calculateBytes((uint16_t)PIXELS_PER_ROW, (uint16_t)m_cfg.mx_height, m_depth, m_double);
}

#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(SPIRAM_DMA_BUFFER)
void FastMatrixPanel::invalidateShadow() noexcept {
    m_shadowGen.fetch_add(1U, std::memory_order_acq_rel);
}

void FastMatrixPanel::invalidateFastEncodeState() noexcept {
    m_templateGen.fetch_add(1U, std::memory_order_acq_rel);
    m_shadowGen.fetch_add(1U, std::memory_order_acq_rel);
}

struct FastMatrixPanel::SramEncodeScratch {
    alignas(32) uint16_t srcTop[256];
    alignas(32) uint16_t srcBot[256];
    alignas(32) uint16_t latOeTemplate[8 * 256];
    alignas(32) uint16_t rowOut[8 * 256];
    Hub75SpreadLuts64 luts64;
};

FastMatrixPanel::~FastMatrixPanel() {
    releaseFastEncodeResources();
}

void FastMatrixPanel::releaseFastEncodeResources() noexcept {
    if (m_sramScratch) {
        heap_caps_free(m_sramScratch);
        m_sramScratch = nullptr;
    }
    if (m_presentedShadow) {
        heap_caps_free(m_presentedShadow);
        m_presentedShadow = nullptr;
    }
    m_cachedTemplateGen = 0U;
    m_cachedShadowGen = 0U;
}

bool FastMatrixPanel::tryFastEncodeCanvas(
    const uint16_t* canvas,
    size_t canvasStridePixels,
    uint32_t dirtyScanRows,
    DmaRowSync rowSync,
    void* syncCtx,
    uint32_t& outEncodeUs
) {
    outEncodeUs = 0U;
    if (!canvas || !initialized || !m_sramScratch || m_depth != 8U) {
        return false;
    }
    if (m_cfg.line_decoder != HUB75_I2S_CFG::TYPE138) {
        return false;
    }

    const int w = PIXELS_PER_ROW;
    const int rpf = ROWS_PER_FRAME;
    if (w <= 0 || w > 256 || (w & 1) != 0 || rpf <= 0 || rpf > 32) {
        return false;
    }
    if (static_cast<int>(m_cfg.mx_height) != (rpf * 2)) {
        return false;
    }

    auto& targetFb = frame_buffer[m_back];
    if (static_cast<int>(targetFb.rowBits.size()) < rpf || !targetFb.rowBits[0]) {
        return false;
    }
    if (targetFb.rowBits[0]->colour_depth != 8U || static_cast<int>(targetFb.rowBits[0]->width) != w) {
        return false;
    }

    const uint32_t tplGen0 = m_templateGen.load(std::memory_order_acquire);
    const uint32_t shdGen0 = m_shadowGen.load(std::memory_order_acquire);
    const size_t planeWords = static_cast<size_t>(w) * 8U;
    const size_t rowPlaneBytes = planeWords * sizeof(uint16_t);
    const size_t rowSrcBytes = static_cast<size_t>(w) * sizeof(uint16_t);

    if (m_cachedTemplateGen != tplGen0) {
        const uint16_t* row0Ptr = targetFb.rowBits[0]->getDataPtr(0);
        if (!row0Ptr) {
            return false;
        }
        for (size_t i = 0; i < planeWords; ++i) {
            m_sramScratch->latOeTemplate[i] = static_cast<uint16_t>(row0Ptr[i] & 0x00C0U);
        }
    }

    const bool useShadow = (!m_double) && (m_presentedShadow != nullptr);
    const bool shadowReady = useShadow && (m_cachedShadowGen == shdGen0) && (m_cachedTemplateGen == tplGen0);
    const uint32_t allRowsMask = (rpf == 32) ? 0xFFFFFFFFU : ((1U << rpf) - 1U);
    const uint32_t dirtyMask = (m_double || !shadowReady || m_cachedTemplateGen != tplGen0)
        ? allRowsMask
        : (dirtyScanRows & allRowsMask);

    if (dirtyMask == 0U) {
        return true;
    }

    const int lastDirtyRow = 31 - __builtin_clz(dirtyMask);
    const size_t stride = (canvasStridePixels > 0U) ? canvasStridePixels : static_cast<size_t>(w);
    const uint32_t tStart = micros();

    for (int y = 0; y <= lastDirtyRow; ++y) {
        if (rowSync) {
            rowSync(syncCtx, static_cast<uint8_t>(y));
        }
        if (((dirtyMask >> y) & 1U) == 0U) {
            continue;
        }
        if (!targetFb.rowBits[y]) {
            continue;
        }
        uint16_t* dstRow = targetFb.rowBits[y]->getDataPtr(0);
        if (!dstRow) {
            continue;
        }

        std::memcpy(m_sramScratch->srcTop, canvas + static_cast<size_t>(y) * stride, rowSrcBytes);
        std::memcpy(m_sramScratch->srcBot, canvas + static_cast<size_t>(y + rpf) * stride, rowSrcBytes);

        if (useShadow) {
            uint16_t* shTop = m_presentedShadow + static_cast<size_t>(y) * static_cast<size_t>(w);
            uint16_t* shBot = m_presentedShadow + static_cast<size_t>(y + rpf) * static_cast<size_t>(w);
            if (shadowReady &&
                std::memcmp(m_sramScratch->srcTop, shTop, rowSrcBytes) == 0 &&
                std::memcmp(m_sramScratch->srcBot, shBot, rowSrcBytes) == 0) {
                continue;
            }
            std::memcpy(shTop, m_sramScratch->srcTop, rowSrcBytes);
            std::memcpy(shBot, m_sramScratch->srcBot, rowSrcBytes);
        }

        Hub75BulkEncoder::encodeRow8BitStaged(
            m_sramScratch->srcTop,
            m_sramScratch->srcBot,
            static_cast<uint16_t>(w),
            static_cast<uint8_t>(y),
            static_cast<uint8_t>(rpf),
            false,
            m_sramScratch->luts64,
            m_sramScratch->latOeTemplate,
            m_sramScratch->rowOut
        );

        std::memcpy(dstRow, m_sramScratch->rowOut, rowPlaneBytes);
        Cache_WriteBack_Addr(reinterpret_cast<uint32_t>(dstRow), static_cast<uint32_t>(rowPlaneBytes));
    }

    const uint32_t tplGen1 = m_templateGen.load(std::memory_order_acquire);
    const uint32_t shdGen1 = m_shadowGen.load(std::memory_order_acquire);
    if (tplGen1 == tplGen0) {
        m_cachedTemplateGen = tplGen0;
        if (useShadow && shdGen1 == shdGen0) {
            m_cachedShadowGen = shdGen0;
        }
    }

    m_dirtyRows[m_back] = 0;
    outEncodeUs = micros() - tStart;
    return true;
}
#else
void FastMatrixPanel::invalidateShadow() noexcept {
    ++m_shadowGen;
}
#endif

#if defined(SPIRAM_DMA_BUFFER)
void FastMatrixPanel::flushBackbufferRow(uint8_t row) {
    if (!initialized) return;
    auto& targetFb = frame_buffer[m_back];
    if (row < targetFb.rowBits.size() && targetFb.rowBits[row]) {
        uint16_t* ptr = targetFb.rowBits[row]->getDataPtr(0);
        if (ptr) {
            Cache_WriteBack_Addr((uint32_t)ptr, (uint32_t)targetFb.rowBits[row]->getColorDepthSize(false));
        }
    }
}
#endif

void FastMatrixPanel::fillScreen(uint16_t color) {
    invalidateShadow();
    if (color != 0) {
        if (m_depth == 8) {
            MatrixPanel_I2S_DMA::fillScreen(color);
        } else {
            fillRect(0, 0, width(), height(), color);
        }
        return;
    }
    auto& targetFb = frame_buffer[m_back];
    for (uint8_t p = 0; p < m_depth; ++p) {
        for (size_t y = 0; y < targetFb.rowBits.size(); ++y) {
            uint16_t* ptr = targetFb.rowBits[y]->getDataPtr(p);
            size_t w = targetFb.rowBits[y]->width;
            for (size_t x = 0; x < w; ++x) {
                ptr[x] &= BITMASK_RGB12_CLEAR;
            }
        }
    }
#if defined(SPIRAM_DMA_BUFFER)
    for (size_t y = 0; y < targetFb.rowBits.size(); ++y) {
        flushBackbufferRow(static_cast<uint8_t>(y));
    }
#endif
    m_dirtyRows[m_back] = 0;
}

void FastMatrixPanel::flushDirtyRows() {
#if defined(SPIRAM_DMA_BUFFER)
    uint32_t dirty = m_dirtyRows[m_back];
    if (dirty != 0) {
        auto& targetFb = frame_buffer[m_back];
        for (size_t y = 0; y < targetFb.rowBits.size(); ++y) {
            if (dirty & (1UL << y)) {
                flushBackbufferRow(static_cast<uint8_t>(y));
            }
        }
        m_dirtyRows[m_back] = 0;
    }
#endif
}

void FastMatrixPanel::setBuffering(bool doubleBuffered) {
    m_double = doubleBuffered;
    m_back = doubleBuffered ? 1 : 0;
#if defined(CONFIG_IDF_TARGET_ESP32S3)
    m_gdmaTxChan = -1;
    m_gdmaFirstDescAddr = 0;
    m_gdmaLastDescAddr = 0;
    m_gdmaTotalDescs = 0;
#endif
#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(SPIRAM_DMA_BUFFER)
    releaseFastEncodeResources();
    if (initialized &&
        m_cfg.getPixelColorDepthBits() == 8U &&
        PIXELS_PER_ROW > 0U &&
        PIXELS_PER_ROW <= 256U &&
        (PIXELS_PER_ROW & 1U) == 0U &&
        ROWS_PER_FRAME > 0U &&
        ROWS_PER_FRAME <= 32U &&
        m_cfg.line_decoder == HUB75_I2S_CFG::TYPE138) {
        m_sramScratch = static_cast<SramEncodeScratch*>(
            heap_caps_aligned_alloc(32, sizeof(SramEncodeScratch), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
        );
        if (m_sramScratch) {
            std::memset(m_sramScratch, 0, sizeof(SramEncodeScratch));
            if (!doubleBuffered) {
                const size_t rawShadowBytes =
                    static_cast<size_t>(PIXELS_PER_ROW) * static_cast<size_t>(m_cfg.mx_height) * sizeof(uint16_t);
                const size_t alignedShadowBytes = (rawShadowBytes + 63U) & ~static_cast<size_t>(63U);
                m_presentedShadow = static_cast<uint16_t*>(
                    heap_caps_aligned_alloc(64, alignedShadowBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                );
                if (m_presentedShadow) {
                    std::memset(m_presentedShadow, 0, alignedShadowBytes);
                }
            }
        }
    }
    invalidateFastEncodeState();
#endif
    initLuts(m_cfg.getPixelColorDepthBits());
}

#if defined(CONFIG_IDF_TARGET_ESP32S3)
int FastMatrixPanel::getActiveDmaScanRow() {
#if defined(ARCADEMATRIX_HAS_S3_GDMA_SCAN_PROBE)
    if (!initialized || m_double || ROWS_PER_FRAME == 0 || LCD_CAM.lcd_user.lcd_start == 0U) {
        return -1;
    }

    if (m_gdmaTxChan < 0 || m_gdmaTxChan >= 5) {
        for (int ch = 0; ch < 5; ++ch) {
            if (GDMA.channel[ch].out.peri_sel.sel != SOC_GDMA_TRIG_PERIPH_LCD0) {
                continue;
            }
            const uintptr_t probeAddr = (GDMA.channel[ch].out.dscr_bf0 != 0U)
                ? static_cast<uintptr_t>(GDMA.channel[ch].out.dscr_bf0)
                : static_cast<uintptr_t>(GDMA.channel[ch].out.dscr);
            if (probeAddr != 0U && esp_ptr_dma_capable(reinterpret_cast<const void*>(probeAddr))) {
                m_gdmaTxChan = static_cast<int8_t>(ch);
                break;
            }
        }
        if (m_gdmaTxChan < 0) {
            return -1;
        }
    }

    const int ch = static_cast<int>(m_gdmaTxChan);
    if (GDMA.channel[ch].out.peri_sel.sel != SOC_GDMA_TRIG_PERIPH_LCD0) {
        m_gdmaTxChan = -1;
        m_gdmaTotalDescs = 0;
        return -1;
    }

    if (m_gdmaTotalDescs == 0U) {
        const uintptr_t eofAddr = static_cast<uintptr_t>(GDMA.channel[ch].out.eof_des_addr);
        if (eofAddr != 0U && esp_ptr_dma_capable(reinterpret_cast<const void*>(eofAddr))) {
            const auto* lastDesc = reinterpret_cast<const dma_descriptor_t*>(eofAddr);
            const uintptr_t firstAddr = reinterpret_cast<uintptr_t>(lastDesc->next);
            if (firstAddr != 0U &&
                (eofAddr >= firstAddr) &&
                ((eofAddr - firstAddr) % sizeof(dma_descriptor_t)) == 0U &&
                esp_ptr_dma_capable(reinterpret_cast<const void*>(firstAddr))) {
                const uint32_t total = static_cast<uint32_t>((eofAddr - firstAddr) / sizeof(dma_descriptor_t)) + 1U;
                if (total >= static_cast<uint32_t>(ROWS_PER_FRAME)) {
                    m_gdmaFirstDescAddr = firstAddr;
                    m_gdmaLastDescAddr = eofAddr;
                    m_gdmaTotalDescs = total;
                }
            }
        }
    }

    uintptr_t curAddr = static_cast<uintptr_t>(GDMA.channel[ch].out.dscr_bf0);
    if (m_gdmaTotalDescs > 0U) {
        if (curAddr < m_gdmaFirstDescAddr || curAddr > m_gdmaLastDescAddr) {
            curAddr = static_cast<uintptr_t>(GDMA.channel[ch].out.dscr);
        }
        if (curAddr >= m_gdmaFirstDescAddr && curAddr <= m_gdmaLastDescAddr) {
            const uint32_t descIdx = static_cast<uint32_t>((curAddr - m_gdmaFirstDescAddr) / sizeof(dma_descriptor_t));
            const uint32_t row = (descIdx * static_cast<uint32_t>(ROWS_PER_FRAME)) / m_gdmaTotalDescs;
            return (row < static_cast<uint32_t>(ROWS_PER_FRAME))
                ? static_cast<int>(row)
                : static_cast<int>(ROWS_PER_FRAME - 1);
        }
    }

    // Fallback during the very first < 5.5 ms scan cycle before `eof_des_addr` latches:
    // match the active descriptor's payload address against `frame_buffer[0].rowBits`.
    if (curAddr == 0U) {
        curAddr = static_cast<uintptr_t>(GDMA.channel[ch].out.dscr);
    }
    if (curAddr != 0U && esp_ptr_dma_capable(reinterpret_cast<const void*>(curAddr))) {
        const auto* desc = reinterpret_cast<const dma_descriptor_t*>(curAddr);
        const uintptr_t bufAddr = reinterpret_cast<uintptr_t>(desc->buffer);
        if (bufAddr != 0U) {
            auto& fb0 = frame_buffer[0];
            const size_t nRows = fb0.rowBits.size();
            for (size_t r = 0; r < nRows; ++r) {
                if (!fb0.rowBits[r]) continue;
                const uintptr_t rowStart = reinterpret_cast<uintptr_t>(fb0.rowBits[r]->getDataPtr(0));
                const size_t rowBytes = fb0.rowBits[r]->getColorDepthSize(false);
                if (bufAddr >= rowStart && bufAddr < (rowStart + rowBytes)) {
                    return static_cast<int>(r);
                }
            }
        }
    }
#endif
    return -1;
}
#endif

uint16_t* FastMatrixPanel::getBackbufferRowPlane(uint8_t row, uint8_t plane) {
    if (!initialized) return nullptr;
    auto& targetFb = frame_buffer[m_back];
    if (row < targetFb.rowBits.size()) {
        return targetFb.rowBits[row]->getDataPtr(plane);
    }
    return nullptr;
}

void FastMatrixPanel::initLuts(uint8_t depth) {
    if (depth < 2) depth = 2;
    if (depth > 8) depth = 8;
    m_depth = depth;
    Hub75BulkEncoder::generateLuts(depth, m_lut_r, m_lut_g, m_lut_b);
#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(SPIRAM_DMA_BUFFER)
    if (m_sramScratch && depth == 8U) {
        Hub75BulkEncoder::generateSpreadLuts64(m_lut_r, m_lut_g, m_lut_b, m_sramScratch->luts64);
    }
#endif
    invalidateShadow();
}

void FastMatrixPanel::drawFastVLine(int16_t x, int16_t y, int16_t h, uint16_t color) {
    invalidateShadow();
    if (m_depth == 8) {
        MatrixPanel_I2S_DMA::drawFastVLine(x, y, h, color);
        return;
    }
    if (h < 0) {
        y = static_cast<int16_t>(y + h + 1);
        h = static_cast<int16_t>(-h);
    }
    if (x < 0 || x >= _width || h <= 0) return;
    int32_t y0 = (y < 0) ? 0 : y;
    int32_t y1 = static_cast<int32_t>(y) + h;
    if (y1 > _height) y1 = _height;
    for (int32_t row = y0; row < y1; ++row) {
        drawPixel(x, static_cast<int16_t>(row), color);
    }
}

void FastMatrixPanel::drawFastHLine(int16_t x, int16_t y, int16_t w, uint16_t color) {
    invalidateShadow();
    if (m_depth == 8) {
        MatrixPanel_I2S_DMA::drawFastHLine(x, y, w, color);
        return;
    }
    if (w < 0) {
        x = static_cast<int16_t>(x + w + 1);
        w = static_cast<int16_t>(-w);
    }
    if (y < 0 || y >= _height || w <= 0) return;
    int32_t x0 = (x < 0) ? 0 : x;
    int32_t x1 = static_cast<int32_t>(x) + w;
    if (x1 > _width) x1 = _width;
    for (int32_t col = x0; col < x1; ++col) {
        drawPixel(static_cast<int16_t>(col), y, color);
    }
}

void FastMatrixPanel::fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
    invalidateShadow();
    if (m_depth == 8) {
        MatrixPanel_I2S_DMA::fillRect(x, y, w, h, color);
        return;
    }
    if (w <= 0 || h <= 0) return;
    int32_t x0 = (x < 0) ? 0 : x;
    int32_t y0 = (y < 0) ? 0 : y;
    int32_t x1 = static_cast<int32_t>(x) + w;
    int32_t y1 = static_cast<int32_t>(y) + h;
    if (x1 > _width) x1 = _width;
    if (y1 > _height) y1 = _height;
    for (int32_t row = y0; row < y1; ++row) {
        for (int32_t col = x0; col < x1; ++col) {
            drawPixel(static_cast<int16_t>(col), static_cast<int16_t>(row), color);
        }
    }
}

void FastMatrixPanel::drawPixel(int16_t x, int16_t y, uint16_t color) {
    invalidateShadow();
    if (m_depth == 8) {
        MatrixPanel_I2S_DMA::drawPixel(x, y, color);
        return;
    }
    if (!initialized || x < 0 || x >= _width || y < 0 || y >= _height) return;
    int16_t w = 1, h = 1;
    transform(x, y, w, h);

    if (x < 0 || x >= (int16_t)PIXELS_PER_ROW || y < 0 || y >= (int16_t)m_cfg.mx_height) return;

    uint8_t r_val = m_lut_r[(color >> 11) & 0x1F];
    uint8_t g_val = m_lut_g[(color >> 5) & 0x3F];
    uint8_t b_val = m_lut_b[color & 0x1F];

    uint16_t x_adj = MATRIX_TX_ADJUST(x);
    uint16_t colourbitclear = BITMASK_RGB1_CLEAR;
    uint16_t colourbitoffset = 0;

    if (y >= ROWS_PER_FRAME) {
        colourbitoffset = BITS_RGB2_OFFSET;
        colourbitclear = BITMASK_RGB2_CLEAR;
        y -= ROWS_PER_FRAME;
    }

    auto& targetFb = frame_buffer[m_back];
    if (y >= (int16_t)targetFb.rowBits.size()) return;

#if defined(SPIRAM_DMA_BUFFER)
    m_dirtyRows[m_back] |= (1UL << y);
#endif

    for (uint8_t p = 0; p < m_depth; ++p) {
        uint16_t mask = (1 << p);
        uint16_t rgb = 0;
        if (r_val & mask) rgb |= 1;
        if (g_val & mask) rgb |= 2;
        if (b_val & mask) rgb |= 4;
        rgb <<= colourbitoffset;

        uint16_t* ptr = targetFb.rowBits[y]->getDataPtr(p);
        ptr[x_adj] = (ptr[x_adj] & colourbitclear) | rgb;
    }
}

void FastMatrixPanel::blitCanvas565(const uint16_t* src, int canvasWidth, int canvasHeight) {
    if (!src || !initialized) return;

    const int w = PIXELS_PER_ROW;
    const int rpf = ROWS_PER_FRAME;
    if (canvasWidth != w || canvasHeight != (int)m_cfg.mx_height) {
        return;
    }

    auto& targetFb = frame_buffer[m_back];
    if ((int)targetFb.rowBits.size() < rpf) return;

    invalidateShadow();

    Hub75EncodingParams params;
    params.colorDepth = m_depth;
    params.rowsPerFrame = rpf;
    params.width = w;
    params.height = m_cfg.mx_height;
    params.lutR = m_lut_r;
    params.lutG = m_lut_g;
    params.lutB = m_lut_b;
    params.rotation = 0;
#if defined(SPIRAM_DMA_BUFFER)
    params.rowFlush = [](void* ctx, uint8_t row) {
        auto* self = static_cast<FastMatrixPanel*>(ctx);
        if (self) {
            self->flushBackbufferRow(row);
        }
    };
    params.flushCtx = this;
#endif

    auto rowAccessor = [](void* ctx, uint8_t row, uint8_t plane) -> uint16_t* {
        auto* self = static_cast<FastMatrixPanel*>(ctx);
        return self ? self->getBackbufferRowPlane(row, plane) : nullptr;
    };

#if defined(CONFIG_IDF_TARGET_ESP32S3)
    Hub75SingleDmaScanChaser scanChaser;
    if (!m_double) {
        scanChaser.begin(
            [](void* ctx) -> int {
                auto* self = static_cast<FastMatrixPanel*>(ctx);
                return self ? self->getActiveDmaScanRow() : -1;
            },
            this,
            rpf
        );
        if (scanChaser.active) {
            params.rowSync = &Hub75SingleDmaScanChaser::callback;
            params.syncCtx = &scanChaser;
        }
    }
#endif

#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(SPIRAM_DMA_BUFFER)
    uint32_t fastEncUs = 0U;
    if (tryFastEncodeCanvas(src, static_cast<size_t>(w), 0xFFFFFFFFU, params.rowSync, params.syncCtx, fastEncUs)) {
        return;
    }
#endif

    Hub75BulkEncoder::encode(src, w, rowAccessor, this, params);
    m_dirtyRows[m_back] = 0;
}
