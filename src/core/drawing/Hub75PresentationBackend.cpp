/**
 * @file Hub75PresentationBackend.cpp
 * @brief Implementation of Hub75PresentationBackend.
 */
#include "Hub75PresentationBackend.h"
#include "Hub75DmaLayout.h"
#include "DmaMemoryLayout.h"
#include "PresentationTimingModel.h"
#include "Hub75BulkEncoder.h"
#include "../MatrixEngine.h"

#if defined(SPIRAM_DMA_BUFFER)
#include "rom/cache.h"
#endif

Hub75PresentationBackend::Hub75PresentationBackend(MatrixEngine* engine, uint16_t width, uint16_t height,
                                                   uint8_t colorDepth, bool doubleBuffer)
    : _engine(engine), _width(width), _height(height), _colorDepth(colorDepth), _doubleBuffer(doubleBuffer) {
}

static AM_HOT_IRAM uint16_t* accessFastPanelRowPlane(void* ctx, uint8_t row, uint8_t plane) {
    auto* p = static_cast<FastMatrixPanel*>(ctx);
    return p ? p->getBackbufferRowPlane(row, plane) : nullptr;
}

#if defined(SPIRAM_DMA_BUFFER)
static AM_HOT_IRAM void flushFastPanelRow(void* ctx, uint8_t row) {
    auto* p = static_cast<FastMatrixPanel*>(ctx);
    if (p) {
        p->flushBackbufferRow(row);
    }
}
#endif

Hub75DmaTarget Hub75PresentationBackend::acquireDmaTarget() {
    Hub75DmaTarget target;
    target.width = _width;
    target.height = _height;
    target.rowsPerFrame = _height / 2;
    target.colorDepth = _colorDepth;
    target.activeBufferIndex = _engine ? (uint8_t)(_engine->flipCount() & 1u) : 0;
    target.bufferBytes = calculateDmaBytes();
    target.strideBytes = DmaMemoryLayout(_width, _height, _colorDepth, _doubleBuffer).stride();

    FastMatrixPanel* panel = _engine ? _engine->getFastPanel() : nullptr;
    if (panel) {
        target.rowAccessor = &accessFastPanelRowPlane;
#if defined(SPIRAM_DMA_BUFFER)
        target.rowFlush = &flushFastPanelRow;
#endif
        target.accessorCtx = panel;
        target.buffer = reinterpret_cast<uint8_t*>(panel->getBackbufferRowPlane(0, 0));
        target.lutR = panel->getLutR();
        target.lutG = panel->getLutG();
        target.lutB = panel->getLutB();
    }
    return target;
}

PresentationTiming Hub75PresentationBackend::commit(const PresentationPolicy& policy) {
    PresentationTiming timing;
    if (!_engine) {
        timing.result = PresentationResult::BackendUnavailable;
        return timing;
    }

    uint32_t t0 = micros();

    // 1. Flush CPU cache lines to SPIRAM DMA buffer BEFORE waiting for safe window
#if defined(SPIRAM_DMA_BUFFER)
    FastMatrixPanel* panel = _engine->getFastPanel();
    if (panel) {
        uint16_t rpf = _height / 2;
        for (uint8_t y = 0; y < rpf; y++) {
            panel->flushBackbufferRow(y);
        }
    }
#endif

    // 2. Wait for safe presentation window immediately prior to hardware buffer flip
    uint32_t estimatedTransferUs = PresentationTimingModel::estimateTransferUs(_width, _height, _colorDepth, !_doubleBuffer);
    if (_synchronizer) {
        uint32_t t_sync = micros();
        SafeWindowResult sw = _synchronizer->waitForSafeWindow(estimatedTransferUs, policy.safeWindowTimeoutUs);
        timing.waitForSafeWindowUs = micros() - t_sync;
        if (!sw.acquired || (sw.availableWindowUs > 0 && sw.availableWindowUs < estimatedTransferUs)) {
            timing.result = PresentationResult::SafeWindowTimeout;
            timing.totalPresentUs = micros() - t0;
            return timing;
        }
    }

    // 3. Transient blanking if permitted by policy
    uint32_t blankStart = 0;
    if (policy.allowBlanking) {
        blankStart = micros();
        _engine->setBlank(true);
    }

    // 4. Hardware buffer flip
    uint32_t t_trans = micros();
    _engine->present();
    timing.transferUs = micros() - t_trans;

    // 5. Restore unblanked output and enforce blanking budget
    if (policy.allowBlanking && blankStart > 0) {
        _engine->setBlank(false);
        timing.blankUs = micros() - blankStart;
        if (policy.maxBlankUs > 0 && timing.blankUs > policy.maxBlankUs) {
            if (policy.degradedBlankingPermitted) {
                timing.degradedBlankingUsed = true;
            } else {
                timing.result = PresentationResult::BlankBudgetExceeded;
            }
        }
    }

    timing.totalPresentUs = (micros() - t0);
    if (timing.result == PresentationResult::Ok && policy.maxFrameUs > 0 && timing.totalPresentUs > policy.maxFrameUs) {
        timing.result = PresentationResult::FrameBudgetExceeded;
    }

    return timing;
}

PresentationTiming Hub75PresentationBackend::commitFirstFrame() {
    PresentationTiming timing;
    if (!_engine) {
        timing.result = PresentationResult::BackendUnavailable;
        return timing;
    }

    FastMatrixPanel* panel = _engine->getFastPanel();
    MatrixPanel_I2S_DMA* dma = _engine->getDisplay();
    if (!panel || !dma) {
        timing.result = PresentationResult::DmaTargetUnavailable;
        return timing;
    }

    uint32_t t0 = micros();

    // 1. Clear active drawing backbuffer to black (Frame 0)
    panel->invalidateFastEncodeState();
    panel->clearScreen();

    // 2. Writeback CPU cache lines if SPIRAM DMA
#if defined(SPIRAM_DMA_BUFFER)
    uint16_t rpf = _height / 2;
    for (uint8_t y = 0; y < rpf; y++) {
        panel->flushBackbufferRow(y);
    }
#endif

    // 3. Hardware presentation (flip to commit Frame 0)
    _engine->present();

    // 4. In double buffering, clear second buffer so both DMA planes are pristine black
    if (_doubleBuffer) {
        panel->clearScreen();
#if defined(SPIRAM_DMA_BUFFER)
        for (uint8_t y = 0; y < rpf; y++) {
            panel->flushBackbufferRow(y);
        }
#endif
    }
    panel->invalidateFastEncodeState();
    _lastShadowGen = 0U;

    timing.result = PresentationResult::Ok;
    timing.totalPresentUs = micros() - t0;
    return timing;
}

PresentationTiming Hub75PresentationBackend::presentCanvas(
    const uint16_t* canvas,
    uint16_t canvasWidth,
    uint16_t canvasHeight,
    PresentationStrategy strategy,
    const PresentationPolicy& policy)
{
    PresentationTiming timing;
    const uint32_t dirtyScanRows = consumePendingDirtyScanRows();
    if (!canvas) {
        timing.result = PresentationResult::EncodingError;
        return timing;
    }
    if (!_engine) {
        timing.result = PresentationResult::BackendUnavailable;
        return timing;
    }

    uint32_t t0 = micros();

    Hub75DmaTarget target = acquireDmaTarget();
    if (!target.rowAccessor && !target.buffer) {
        timing.result = PresentationResult::DmaTargetUnavailable;
        return timing;
    }
    if (target.width == 0 || target.height == 0 || target.rowsPerFrame == 0) {
        timing.result = PresentationResult::InvalidTarget;
        return timing;
    }

    Hub75EncodingParams params;
    params.colorDepth = target.colorDepth;
    params.rowsPerFrame = target.rowsPerFrame;
    params.width = canvasWidth;
    params.height = canvasHeight;
    params.lutR = target.lutR;
    params.lutG = target.lutG;
    params.lutB = target.lutB;
    params.rotation = 0; // Canvas is already maintained in physical orientation

    bool isSingle = (strategy == PresentationStrategy::CANVAS_BURST_SINGLE) || !_doubleBuffer;

    if (!isSingle) {
        // =========================================================================
        // DOUBLE BUFFER PIPELINE:
        // 1. Encode into inactive back-buffer (with L1-hot per-row writeback)
        // 2. Safe-window synchronization
        // 3. Swap buffers
        // =========================================================================
        bool fastEncoded = false;
#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(SPIRAM_DMA_BUFFER)
        FastMatrixPanel* fastPanel = _engine->getFastPanel();
        if (fastPanel && canvasWidth == target.width && canvasHeight == target.height) {
            fastEncoded = fastPanel->tryFastEncodeCanvas(
                canvas, canvasWidth, 0xFFFFFFFFU, nullptr, nullptr, timing.encodeUs
            );
        }
#endif
        if (!fastEncoded) {
            uint32_t t_enc = micros();
            Hub75BulkEncoder::encode(canvas, canvasWidth, target, params);
            timing.encodeUs = micros() - t_enc;
        }

        uint32_t estimatedTransferUs = PresentationTimingModel::estimateTransferUs(_width, _height, _colorDepth, false);
        if (_synchronizer) {
            uint32_t t_sync = micros();
            SafeWindowResult sw = _synchronizer->waitForSafeWindow(estimatedTransferUs, policy.safeWindowTimeoutUs);
            timing.waitForSafeWindowUs = micros() - t_sync;
            if (!sw.acquired || (sw.availableWindowUs > 0 && sw.availableWindowUs < estimatedTransferUs)) {
                timing.result = PresentationResult::SafeWindowTimeout;
                timing.totalPresentUs = micros() - t0;
                return timing;
            }
        }

        uint32_t blankStart = 0;
        if (policy.allowBlanking) {
            blankStart = micros();
            _engine->setBlank(true);
        }

        uint32_t t_trans = micros();
        _engine->present();
        timing.transferUs = micros() - t_trans;

        if (policy.allowBlanking && blankStart > 0) {
            _engine->setBlank(false);
            timing.blankUs = micros() - blankStart;
            if (policy.maxBlankUs > 0 && timing.blankUs > policy.maxBlankUs) {
                timing.degradedBlankingUsed = true;
            }
        }
    } else {
        // =========================================================================
        // SINGLE BUFFER WITH CANVAS PIPELINE (`CANVAS_BURST_SINGLE`):
        // 1. Compute dynamic transfer estimate (encode + writeback)
        // 2. Pre-flight budget validation
        // 3. Wait for safe window (if synchronizer configured)
        // 4. Optional transient blanking
        // 5. Monotonic top-to-bottom scan-row encode (`row 0 .. rowsPerFrame-1`) with
        //    immediate per-row L1 DCache writeback (`target.rowFlush`).
        // 6. Commit frame
        // =========================================================================
        bool isSpiram = false;
#if defined(SPIRAM_DMA_BUFFER)
        isSpiram = true;
#endif
        uint32_t estimatedTransferUs = PresentationTimingModel::estimateTransferUs(
            _width, _height, _colorDepth, true, isSpiram
        );

        // Pre-flight check: in single-buffer mode, if estimated transfer (encode + writeback)
        // exceeds maxBlankUs and degraded blanking is not explicitly permitted, reject preemptively!
        if (policy.allowBlanking && policy.maxBlankUs > 0 && estimatedTransferUs > policy.maxBlankUs) {
            if (!policy.degradedBlankingPermitted) {
                timing.result = PresentationResult::BlankBudgetExceeded;
                timing.totalPresentUs = micros() - t0;
                return timing;
            } else {
                timing.degradedBlankingUsed = true;
            }
        }

        if (_synchronizer) {
            uint32_t t_sync = micros();
            SafeWindowResult sw = _synchronizer->waitForSafeWindow(estimatedTransferUs, policy.safeWindowTimeoutUs);
            timing.waitForSafeWindowUs = micros() - t_sync;
            if (!sw.acquired || (sw.availableWindowUs > 0 && sw.availableWindowUs < estimatedTransferUs)) {
                timing.result = PresentationResult::SafeWindowTimeout;
                timing.totalPresentUs = micros() - t0;
                return timing;
            }
        }

        uint32_t blankStart = 0;
        if (policy.allowBlanking) {
            blankStart = micros();
            _engine->setBlank(true);
        }

        uint32_t effectiveDirtyRows = dirtyScanRows;
        if (FastMatrixPanel* curPanel = _engine->getFastPanel()) {
            const uint32_t curShadowGen = curPanel->shadowGen();
            if (curShadowGen != _lastShadowGen) {
                effectiveDirtyRows = 0xFFFFFFFFU;
                _lastShadowGen = curShadowGen;
            }
        }
        params.dirtyScanRows = effectiveDirtyRows;

#if defined(CONFIG_IDF_TARGET_ESP32S3)
        Hub75SingleDmaScanChaser scanChaser;
        FastMatrixPanel* fastPanel = _engine->getFastPanel();
        if (fastPanel && ! _engine->isDoubleBuffered() && blankStart == 0) {
            scanChaser.begin(
                [](void* ctx) -> int {
                    auto* p = static_cast<FastMatrixPanel*>(ctx);
                    return p ? p->getActiveDmaScanRow() : -1;
                },
                fastPanel,
                static_cast<int>(target.rowsPerFrame)
            );
            if (scanChaser.active) {
                params.rowSync = &Hub75SingleDmaScanChaser::callback;
                params.syncCtx = &scanChaser;
            }
        }
#endif

        bool fastEncoded = false;
#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(SPIRAM_DMA_BUFFER)
        if (fastPanel && canvasWidth == target.width && canvasHeight == target.height) {
            fastEncoded = fastPanel->tryFastEncodeCanvas(
                canvas, canvasWidth, params.dirtyScanRows, params.rowSync, params.syncCtx, timing.encodeUs
            );
        }
#endif
        if (!fastEncoded) {
            uint32_t t_enc = micros();
            Hub75BulkEncoder::encode(canvas, canvasWidth, target, params);
            timing.encodeUs = micros() - t_enc;

#if defined(SPIRAM_DMA_BUFFER)
            if (!target.rowFlush) {
                FastMatrixPanel* panel = _engine->getFastPanel();
                if (panel) {
                    uint16_t rpf = _height / 2;
                    for (uint8_t y = 0; y < rpf; y++) {
                        panel->flushBackbufferRow(y);
                    }
                }
            }
#endif
        }

        uint32_t t_trans = micros();
        _engine->present();
        timing.transferUs = micros() - t_trans;

        if (policy.allowBlanking && blankStart > 0) {
            _engine->setBlank(false);
            timing.blankUs = micros() - blankStart;
            if (policy.maxBlankUs > 0 && timing.blankUs > policy.maxBlankUs) {
                timing.degradedBlankingUsed = true;
            }
        }
    }

    // Frame has been physically committed via _engine->present(); preserve Ok result
    // so CanvasBufferedSurface clears _dirty and increments _flipCount (Invariant 17).
    timing.totalPresentUs = (micros() - t0);
    timing.result = PresentationResult::Ok;

    return timing;
}

size_t Hub75PresentationBackend::calculateDmaBytes() const {
    return Hub75DmaLayout::calculateBytes(_width, _height, _colorDepth, _doubleBuffer);
}

void Hub75PresentationBackend::markExternalDraw() {
    if (_engine) {
        _engine->markExternalDraw();
    }
}
