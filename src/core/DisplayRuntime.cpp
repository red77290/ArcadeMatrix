#include "DisplayRuntime.h"
#include "drawing/Hub75DmaLayout.h"
#include "drawing/IDrawingSurface.h"
#include "drawing/PipelineSelectionPolicy.h"
#include "core/EngineRegistry.h"
#include "core/NetworkBudget.h"
#include "MemTrace.h"
#include "hal/HardwareHAL.h"
#include "Logger.h"
#include "MatrixEngine.h"
#include "memory/MemoryManager.h"
#include "SystemWatchdog.h"

#if defined(ESP32)
#include <esp_heap_caps.h>
#include <esp_task_wdt.h>
#include <WiFi.h>
#endif

extern MatrixEngine matrixEngine;

DisplayRuntime::DisplayRuntime()
    : m_ctx(nullptr), m_matrixEngine(nullptr), m_rotationManager(nullptr),
      m_overlayManager(nullptr), m_orientationManager(nullptr), m_arbiter(nullptr),
      m_registeredSourceCount(0), m_preemptionDepth(0),
      m_sessionCounter(0), m_lastReconciledVersion(0) {
}

void DisplayRuntime::begin(AppEngineContext* ctx, MatrixEngine* matrix, RotationManager* rot,
                           OverlayManager* ov, DisplayOrientationManager* orient, DisplayArbiter* arb) {
    m_ctx = ctx;
    m_matrixEngine = matrix;
    m_rotationManager = rot;
    if (m_rotationManager) {
        m_rotationManager->setDisplayRuntime(this);
    }
    m_overlayManager = ov;
    m_orientationManager = orient;
    m_arbiter = arb;
    m_registeredSourceCount = 0;
    m_preemptionDepth = 0;
    m_sessionCounter = 0;
    m_lastReconciledVersion = 0;
}

void DisplayRuntime::registerSourceEngine(DisplaySourceId sourceId, IEngine* engine, const EngineHandle& handle) {
    for (size_t i = 0; i < m_registeredSourceCount; ++i) {
        if (m_registeredSources[i].sourceId == sourceId) {
            m_registeredSources[i].engine = engine;
            m_registeredSources[i].handle = handle;
            return;
        }
    }
    if (m_registeredSourceCount < m_registeredSources.size()) {
        m_registeredSources[m_registeredSourceCount++] = {sourceId, handle, engine};
    }
}

IEngine* DisplayRuntime::resolveEngine(const EngineHandle& handle, DisplaySourceId sourceId) const {
    // 1. Dedicated preemption sources (GIF marquee, MQTT banner, MARQUEE, INGAME_SHOWCASE,
    //    WEBUI_SYNC, ALERT) own dedicated engine instances registered on DisplayRuntime and must
    //    never collide with a RotationManager slot sharing a similar instance_id (e.g. "gifs_main").
    if (sourceId != DisplaySourceId::ROTATION && sourceId != DisplaySourceId::VISUALIZER) {
        for (size_t i = 0; i < m_registeredSourceCount; ++i) {
            if (m_registeredSources[i].sourceId == sourceId) {
                return m_registeredSources[i].engine;
            }
        }
    }

    // 2. If explicit instanceId is provided in handle (ROTATION / VISUALIZER), resolve via RotationManager
    if (handle.instanceId[0] != '\0' && m_rotationManager) {
        IEngine* instEngine = m_rotationManager->findActiveEngine(handle.instanceId);
        if (instEngine) return instEngine;
    }

    // 3. If sourceId is ROTATION and RotationManager is bound, resolve current active rotation engine
    if (sourceId == DisplaySourceId::ROTATION && m_rotationManager) {
        return m_rotationManager->getCurrentActiveEngine();
    }

    // 4. Fallback: resolve registered source engines (standalone VISUALIZER or unit-test ROTATION mocks)
    for (size_t i = 0; i < m_registeredSourceCount; ++i) {
        if (m_registeredSources[i].sourceId == sourceId) {
            return m_registeredSources[i].engine;
        }
        if (!handle.isEmpty() && m_registeredSources[i].handle == handle) {
            return m_registeredSources[i].engine;
        }
    }

    return nullptr;
}

void DisplayRuntime::reconcile(const ConfigSnapshot& snapshot) {
    if (snapshot.version == m_lastReconciledVersion) {
        return;
    }
    m_lastReconciledVersion = snapshot.version;
    
    // Only notify RotationManager when the active session actually belongs to ROTATION or VISUALIZER
    // to avoid mutating paused rotation slots while a preemption source is on screen.
    if (m_rotationManager && m_session.activeEngine) {
        if ((m_session.sourceId == DisplaySourceId::ROTATION ||
             m_session.sourceId == DisplaySourceId::VISUALIZER) &&
            m_session.engineHandle.instanceId[0] != '\0') {
            m_rotationManager->notifyConfigChanged(m_session.engineHandle.instanceId);
        } else if (m_session.sourceId == DisplaySourceId::ROTATION &&
                   m_rotationManager->getCurrentInstanceIdCStr()[0] != '\0') {
            m_rotationManager->notifyConfigChanged(m_rotationManager->getCurrentInstanceIdCStr());
        }
    }
    LOGI("DisplayRuntime", "Reconciled display runtime to config version %u", snapshot.version);
}

/**
 * @brief Reset the Adafruit_GFX text state shared by every engine through the panel object.
 *
 * Font, text size and wrap are properties of MatrixPanel_I2S_DMA, not of the engine. Engines such
 * as WordClock, MessageEngine, DateEngine and ArcadeClock install a custom GFXfont and do not
 * restore it, and a GFXfont anchors glyphs on their baseline while the built-in font anchors on the
 * top-left corner. Inheriting a leaked font therefore shifts the next engine's whole layout
 * upwards. Resetting at every lifecycle boundary removes the entire bug class instead of relying
 * on each engine to defend itself.
 */
void DisplayRuntime::resetSharedTextState() {
    if (m_surface) {
        m_surface->setFont(nullptr);
        m_surface->setTextSize(1);
        m_surface->setTextWrap(false);
    }
    if (m_matrixEngine && m_matrixEngine->getDisplay()) {
        auto* display = m_matrixEngine->getDisplay();
        display->setFont(nullptr);
        display->setTextSize(1);
        display->setTextWrap(false);
    }
}

void DisplayRuntime::purgeEngineReferences(IEngine* engine, const char* instanceId) {
    if (m_session.activeEngine == engine ||
        (instanceId && instanceId[0] != '\0' && strcmp(m_session.engineHandle.instanceId, instanceId) == 0)) {
        m_session.activeEngine = nullptr;
    }
    for (size_t i = 0; i < m_preemptionDepth; ) {
        bool matches = false;
        if (instanceId && instanceId[0] != '\0' && strcmp(m_preemptionStack[i].handle.instanceId, instanceId) == 0) {
            matches = true;
        } else if (engine && resolveEngine(m_preemptionStack[i].handle, m_preemptionStack[i].sourceId) == engine) {
            matches = true;
        }
        if (matches) {
            for (size_t j = i; j < m_preemptionDepth - 1; ++j) {
                m_preemptionStack[j] = m_preemptionStack[j + 1];
            }
            m_preemptionDepth--;
        } else {
            i++;
        }
    }
}

void DisplayRuntime::purgeRotationPreemptionEntries() {
    if (m_session.sourceId == DisplaySourceId::ROTATION) {
        m_session.activeEngine = nullptr;
    }
    for (size_t i = 0; i < m_preemptionDepth; ) {
        if (m_preemptionStack[i].sourceId == DisplaySourceId::ROTATION) {
            for (size_t j = i; j < m_preemptionDepth - 1; ++j) {
                m_preemptionStack[j] = m_preemptionStack[j + 1];
            }
            m_preemptionDepth--;
        } else {
            i++;
        }
    }
}

void DisplayRuntime::evictOverlaysForMemory() {
    if (m_overlayManager) {
        m_overlayManager->evictForMemory();
    }
}

void DisplayRuntime::transitionSession(const DisplayDecision& decision) {    // PHASE 1: Resolve target engine
    IEngine* targetEngine = resolveEngine(decision.engineHandle, decision.sourceId);

    // PHASE 2: Validate target (reject transactionally if target is unresolvable)
    //
    // ROTATION is the one source whose engine lifetime is owned by RotationManager, not by the
    // runtime: getCurrentActiveEngine() legitimately returns nullptr until RotationManager::loop()
    // has selected its first slot. Rejecting that decision froze the baseline session at boot and
    // spammed the log, so ROTATION binds lazily instead: the session takes ownership now and the
    // next update() promotes it to a REPLACE once the engine exists.
    const bool rotationDeferredBinding =
        (decision.sourceId == DisplaySourceId::ROTATION) && (m_rotationManager != nullptr);

    if (!targetEngine && !rotationDeferredBinding) {
        LOGW("DisplayRuntime", "Rejecting transition: target engine not found");
        return; // Session and stack remain 100% intact
    }

    IEngine* oldEngine = m_session.activeEngine;
    const bool sameEngine = (oldEngine == targetEngine);
    const bool sameSource = (decision.sourceId == m_session.sourceId);
    const bool sameHandle = (decision.engineHandle == m_session.engineHandle);

    // PHASE 3: CLASSIFY & EXECUTE FSM

    // CASE 1: REFRESH IN-PLACE (sameSource && sameHandle && sameEngine)
    if (sameSource && sameHandle && sameEngine) {
        if (targetEngine && targetEngine->consumePipelineReevalRequest()) {
            maybeReconfigurePipelineFor(targetEngine, decision.engineHandle, decision.sourceId);
        }
        m_session.requestId = decision.requestId;
        m_session.startedAtMs = millis();
        return; // Zero lifecycle, sessionId and stack preserved (internal runtime refresh)
    }

    // CASE 2: RESUME (Matches stacked parent in PreemptionStack before evaluating new preemption)
    int parentIdx = -1;
    for (int i = (int)m_preemptionDepth - 1; i >= 0; --i) {
        if (m_preemptionStack[i].sourceId == decision.sourceId) {
            const bool matchesParent =
                (decision.sourceId == DisplaySourceId::ROTATION) ||
                (m_preemptionStack[i].handle == decision.engineHandle &&
                 m_preemptionStack[i].requestId == decision.requestId);
            if (matchesParent) {
                parentIdx = i;
                break;
            }
        }
    }

    if (parentIdx >= 0) {
        // Phase A: Pre-validate parent and cleanup targets BEFORE any side effects
        IEngine* resumeEngine = resolveEngine(m_preemptionStack[parentIdx].handle, m_preemptionStack[parentIdx].sourceId);
        if (!resumeEngine) {
            LOGW("DisplayRuntime", "Parent engine could not be resolved, rejecting RESUME");
            return; // Session and stack remain 100% intact
        }

        // Phase B: Execute lifecycle transitions
        if (oldEngine) {
            oldEngine->deactivate();
        }
        // Cleanup expired intermediate submerged sessions
        for (int i = (int)m_preemptionDepth - 1; i > parentIdx; --i) {
            IEngine* expiredEngine = resolveEngine(m_preemptionStack[i].handle, m_preemptionStack[i].sourceId);
            if (expiredEngine) {
                expiredEngine->deactivate();
            }
        }

        PreemptionEntry parent = m_preemptionStack[parentIdx];
        m_preemptionDepth = (uint8_t)parentIdx; // Secure unwinding

        (void)resumeEngine->consumePipelineReevalRequest();
        maybeReconfigurePipelineFor(resumeEngine, parent.handle, parent.sourceId);
        resumeEngine->resume();

        // Restore complete parent session snapshot
        m_session.sessionId = parent.sessionId;
        m_session.sourceId = parent.sourceId;
        m_session.priority = parent.priority;
        m_session.engineHandle = parent.handle;
        m_session.requestId = parent.requestId;
        m_session.startedAtMs = parent.startedAtMs;
        m_session.activeEngine = resumeEngine;
        m_session.requiresClear = parent.requiresClear;
        m_session.allowsOverlay = parent.allowsOverlay;
        m_session.isRealtime = parent.isRealtime;
        m_session.lifecycle = parent.lifecycle;
        m_session.lastTransitionMode = TransitionMode::RESUME;
        return;
    }

    // CASE 3: PREEMPTION (preemptive && not rotation && new source && outgoing session still active)
    // When a real RotationManager owns ROTATION, leaving ROTATION for any priority source (Console Sync
    // MQTT/GIF/MARQUEE/INGAME_SHOWCASE/SYNC_CELEBRATION, VISUALIZER, ALERT, WEBUI_SYNC) performs a forced
    // rotation eviction (CASE 4: REPLACE) instead of pausing ROTATION on PreemptionStack, reclaiming 100%
    // of rotation engine memory. If an outgoing non-rotation session was already cancelled in DisplayArbiter
    // (e.g. peer handoff between GifEngine marquee and MessageEngine fallback banner), also fall through
    // to CASE 4 (REPLACE) so cancelled sessions are deactivated rather than leaked onto PreemptionStack.
    const bool evictManagedRotation =
        (m_rotationManager != nullptr) &&
        (m_session.sourceId == DisplaySourceId::ROTATION) &&
        (decision.sourceId != DisplaySourceId::ROTATION);

    const bool outgoingStillActive =
        (m_arbiter == nullptr) ||
        (m_session.sourceId == DisplaySourceId::ROTATION) ||
        m_arbiter->hasActiveSource(m_session.sourceId);

    if (!evictManagedRotation &&
        decision.preemptive &&
        decision.sourceId != DisplaySourceId::ROTATION &&
        !sameSource &&
        outgoingStillActive) {
        if (m_preemptionDepth >= MAX_PREEMPTION_DEPTH) {
            LOGW("DisplayRuntime", "Preemption stack full (%u), rejecting preemption", (unsigned)m_preemptionDepth);
            return; // Deterministic rejection: protect baseline session without corruption
        }
        if (oldEngine && !sameEngine) {
            oldEngine->pause();
        }
        evictOverlaysForMemory();
        if (m_rotationManager && m_rotationManager->getActiveEngineCount() > 0) {
            m_rotationManager->evictAllActiveEnginesForMemory();
        }
        m_preemptionStack[m_preemptionDepth++] = PreemptionEntry{
            m_session.engineHandle,
            m_session.sourceId,
            m_session.priority,
            m_session.requestId,
            m_session.sessionId,
            m_session.startedAtMs,
            m_session.allowsOverlay,
            m_session.isRealtime,
            m_session.requiresClear,
            m_session.lifecycle
        };
        if (targetEngine && !sameEngine) {
            (void)targetEngine->consumePipelineReevalRequest();
            maybeReconfigurePipelineFor(targetEngine, decision.engineHandle, decision.sourceId);
            targetEngine->activate();
        }
        
        m_session.sessionId = ++m_sessionCounter;
        m_session.sourceId = decision.sourceId;
        m_session.priority = decision.priority;
        m_session.engineHandle = decision.engineHandle;
        m_session.requestId = decision.requestId;
        m_session.startedAtMs = millis();
        m_session.activeEngine = targetEngine;
        m_session.requiresClear = decision.needsClear;
        m_session.allowsOverlay = decision.allowsOverlay;
        m_session.isRealtime = decision.isRealtime;
        m_session.lifecycle = decision.lifecycle;
        m_session.lastTransitionMode = TransitionMode::PREEMPT;
        return;
    }

    // CASE 4: REPLACE
    const bool isInternalRotationSwitch = (decision.sourceId == DisplaySourceId::ROTATION && m_session.sourceId == DisplaySourceId::ROTATION);

    if (decision.sourceId != DisplaySourceId::ROTATION) {
        evictOverlaysForMemory();
    }
    if (evictManagedRotation) {
        m_rotationManager->evictAllActiveEnginesForMemory();
        oldEngine = nullptr;
    } else if (oldEngine && !sameEngine) {
        if (!isInternalRotationSwitch) {
            oldEngine->deactivate();
        }
    }
    // If replacing baseline without preemption, unwind any orphaned preemption entries safely
    if (!decision.preemptive && m_preemptionDepth > 0) {
        for (int i = (int)m_preemptionDepth - 1; i >= 0; --i) {
            IEngine* orphan = resolveEngine(m_preemptionStack[i].handle, m_preemptionStack[i].sourceId);
            if (orphan && orphan != targetEngine && orphan != oldEngine) {
                orphan->deactivate();
            }
        }
        m_preemptionDepth = 0;
    }
    if (decision.sourceId != DisplaySourceId::ROTATION &&
        m_rotationManager &&
        m_rotationManager->getActiveEngineCount() > 0) {
        m_rotationManager->evictAllActiveEnginesForMemory();
    }
    if (targetEngine && !sameEngine) {
        if (!isInternalRotationSwitch) {
            (void)targetEngine->consumePipelineReevalRequest();
            maybeReconfigurePipelineFor(targetEngine, decision.engineHandle, decision.sourceId);
            targetEngine->activate();
        }
    }
    m_session.sessionId = ++m_sessionCounter;
    m_session.sourceId = decision.sourceId;
    m_session.priority = decision.priority;
    m_session.engineHandle = decision.engineHandle;
    m_session.requestId = decision.requestId;
    m_session.startedAtMs = millis();
    m_session.activeEngine = targetEngine;
    m_session.requiresClear = decision.needsClear;
    m_session.allowsOverlay = decision.allowsOverlay;
    m_session.isRealtime = decision.isRealtime;
    m_session.lifecycle = decision.lifecycle;
    m_session.lastTransitionMode = TransitionMode::REPLACE;
}

DisplayDecision DisplayRuntime::update(const ConfigSnapshot& snapshot) {
    reconcile(snapshot);

    // Consume non-blocking memory pressure without locks (Sprint 3)
    MemoryPressureLevel pressure = MemoryManager::instance().consumePendingPressure();
    if (pressure != MemoryPressureLevel::Nominal && m_session.activeEngine) {
        m_session.activeEngine->onMemoryPressure(static_cast<uint8_t>(pressure));
    }

    if (m_orientationManager) {
        m_orientationManager->update(snapshot.matrix.auto_rotate, snapshot.matrix.rotation_offset);
    }

    DisplayDecision decision;
    if (m_arbiter) {
        decision = m_arbiter->evaluate();
    }

    transitionSession(decision);
    return decision;
}

FrameRenderResult DisplayRuntime::render(const DisplayDecision& decision, AppEngineContext* appCtx) {
    FrameRenderResult result;
    if (!m_matrixEngine || !m_matrixEngine->getDisplay()) {
        return result;
    }

    IEngine* activeEngine = getEngineForSource(decision.sourceId, decision.engineHandle);

    // Adafruit_GFX text state (font, size, wrap) lives on the shared panel object, not on the
    // engine. WordClock, MessageEngine, DateEngine and ArcadeClock install a custom GFXfont and do
    // not restore it, and a GFXfont anchors glyphs on their baseline while the built-in font
    // anchors on the top-left corner. Any engine that does not set a font itself (GNews, Crypto,
    // Stock) would therefore inherit the leaked one and render its whole layout shifted upwards.
    // Every font-installing engine re-applies its font inside its own draw path, so resetting once
    // per frame here is safe and removes the entire bug class at its single point of truth.
    resetSharedTextState();

    if (decision.sourceId != DisplaySourceId::ROTATION && activeEngine != nullptr) {
        if (activeEngine->needsClear()) {
            if (m_surface) {
                m_surface->clear(0);
            } else if (m_matrixEngine && m_matrixEngine->getDisplay()) {
                m_matrixEngine->getDisplay()->fillScreen(0);
                matrixEngine.markExternalDraw();
            }
        }
        activeEngine->update(appCtx);
        activeEngine->render(appCtx);
        result.rendered = true;
        result.framebufferChanged = activeEngine->hasNewFrame();
    } else if (m_rotationManager) {
        result.rendered = m_rotationManager->loop();
        result.framebufferChanged = result.rendered;
        activeEngine = m_rotationManager->getCurrentActiveEngine();
    }
    if (activeEngine) {
        result.nextDueInMs = activeEngine->nextFrameDueInMs();
    }

    // Transverse overlays (FighterEngine) are strictly scoped to ROTATION slots whose primary
    // engine permits overlays (never active on FrontendSync MQTT/MARQUEE/GIF or GifEngine playlists).
    if (m_overlayManager &&
        decision.sourceId == DisplaySourceId::ROTATION &&
        m_rotationManager != nullptr &&
        decision.allowsOverlay &&
        (!activeEngine || activeEngine->allowsOverlay())) {
        m_overlayManager->configure(m_rotationManager->getCurrentOverlays());
        m_overlayManager->update();
        m_overlayManager->render();
        // An active combat pass draws over the engine's frame; force presentation at full FPS and
        // notify the drawing surface so dirty-tracked clocks/engines repaint a clean background next tick.
        if (m_overlayManager->isRenderingCombat()) {
            if (m_surface) {
                m_surface->markExternalDraw();
            } else {
                matrixEngine.markExternalDraw();
            }
            result.rendered = true;
            result.framebufferChanged = true;
        }
    } else if (m_overlayManager) {
        m_overlayManager->deactivate();
    }

    return result;
}

void DisplayRuntime::maybeReconfigurePipelineFor(IEngine* targetEngine, const EngineHandle& handle, DisplaySourceId sourceId) {
    if (!m_matrixEngine) return;

    extern ConfigLoader config;
    ConfigSnapshotGuard guard = config.acquireSnapshot();
    const auto& matrixCfg = guard->matrix;

    const char* descId = handle.descriptorId;
    if ((!descId || descId[0] == '\0') && sourceId == DisplaySourceId::ROTATION && m_rotationManager) {
        descId = m_rotationManager->getCurrentEngineIdCStr();
    }

    EngineRequirements reqs;
    if (descId && descId[0] != '\0') {
        const EngineDescriptor* desc = EngineRegistry::getDescriptor(descId);
        if (desc) {
            reqs = desc->requirements;
        } else if (strcmp(descId, "ingame_showcase") == 0) {
            // SyncShowcaseWkr (8 KB stack) is already deducted and TCP staging scratch is freed before
            // onBeforeLiveStream; on 128x32 CANVAS_BURST_SINGLE decoding is zero-copy into the shared
            // canvas, and ShowcaseStreamPlayer::allocateSpscRing scales down cleanly to 4,096 B
            // (SRAM_SPSC_MIN_RING_BYTES) after 8-bit HUB75 DMA is locked.
            reqs.needsNetwork = false;
            reqs.preferredColorDepth = 8;
            reqs.internalPersistentBytes = 4096;
            reqs.internalContiguousBytes = 4096;
            reqs.scalesRgb565FrameWithGeometry = false;
        } else if (strcmp(descId, "sync_celebration") == 0) {
            reqs.needsNetwork = false;
            reqs.preferredColorDepth = 8;
            reqs.internalPersistentBytes = 0;
            reqs.internalContiguousBytes = 0;
            reqs.scalesRgb565FrameWithGeometry = false;
        }
    }

    const bool hasPsram = hardwareHAL.capabilities().hasPsram;
    const bool forceMinimalWebUiSyncDepth = (!hasPsram && sourceId == DisplaySourceId::WEBUI_SYNC);
    uint8_t currentDepth = m_matrixEngine ? m_matrixEngine->getActiveColorDepth() : 0;

    // Dynamic TLS requirement refinement BEFORE early return so manual color depth
    // (`dynamicColorDepth == false`) still grants non-PSRAM TLS engines a DMA-released prefetch window.
    if (reqs.needsTls && targetEngine) {
        reqs.needsTls = targetEngine->needsTlsFetch();
    }
    if (targetEngine) {
        targetEngine->refineDynamicRequirements(reqs);
    }
    const bool hasEngineDepthOverride = (reqs.preferredColorDepth > 0);
    const bool tlsNeedsCleanWindow = reqs.needsTls && !hasPsram;

    if (!matrixCfg.dynamicColorDepth && !hasEngineDepthOverride && !forceMinimalWebUiSyncDepth && !tlsNeedsCleanWindow) {
        // Restore user-configured manual depth if a previous Showcase override elevated the panel
        if (matrixCfg.colorDepth > 0 && currentDepth > 0 && currentDepth != matrixCfg.colorDepth && m_matrixEngine) {
            if (m_surface) {
                m_surface->setPresentationBackend(nullptr);
                if (!m_surface->hasCanvas()) {
                    static_cast<DirectDmaSurface*>(m_surface)->bindDisplay(nullptr, m_matrixEngine);
                }
            }
            if (m_ctx) {
                m_ctx->setMatrix(nullptr);
            }
            m_matrixEngine->releasePanel();
            auto res = m_matrixEngine->reconfigurePresentationPipeline(matrixCfg.colorDepth);
            if (m_ctx) {
                m_ctx->setMatrix(m_matrixEngine->getDisplay());
            }
            if (m_surface) {
                m_surface->setPresentationBackend(m_matrixEngine->getPresentationBackend());
                if (!m_surface->hasCanvas()) {
                    static_cast<DirectDmaSurface*>(m_surface)->bindDisplay(m_matrixEngine->getDisplay(), m_matrixEngine);
                }
            }
            if (m_orientationManager) {
                m_orientationManager->begin(m_matrixEngine->getDisplay());
                m_orientationManager->setSurface(m_surface);
            }
            (void)res;
        }
        return;
    }

    size_t largestBlock = 0;
    size_t freeInternal = 0;
    size_t freeDma = 0;
    auto measure = [&]() {
        largestBlock = 0; freeInternal = 0; freeDma = 0;
#if defined(ESP32)
        largestBlock = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        freeInternal = esp_get_free_internal_heap_size();
        freeDma = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
#endif
    };
    measure();

    uint16_t totalWidth = matrixCfg.width * (matrixCfg.chainLength > 0 ? matrixCfg.chainLength : 1);
    bool isDbl = m_matrixEngine ? m_matrixEngine->isDoubleBuffered() : false;
    bool hasCanvas = (m_surface != nullptr);

    const uint8_t effectiveConfigDepth = hasEngineDepthOverride
        ? ((matrixCfg.colorDepth > reqs.preferredColorDepth) ? matrixCfg.colorDepth : reqs.preferredColorDepth)
        : matrixCfg.colorDepth;
    const bool effectiveDynamicDepth = matrixCfg.dynamicColorDepth || hasEngineDepthOverride;

    // Stage 1: cheap estimate with the current panel still allocated.
    // During priority WEBUI_SYNC on non-PSRAM boards, temporarily drop HUB75 DMA to 2 bits (8 KB)
    // to reclaim ~24-28 KB of contiguous SRAM while serving the 109 KB SPA + bootstrap API calls.
    uint8_t stage1Target = forceMinimalWebUiSyncDepth
        ? 2
        : PipelineSelectionPolicy::resolveTargetDepth(
              effectiveConfigDepth, effectiveDynamicDepth, totalWidth, matrixCfg.height,
              hasPsram, reqs, currentDepth, largestBlock, freeInternal, freeDma, isDbl, hasCanvas);

    LOGI("DisplayRuntime", "Auto Depth Eval for '%s': cur=%u, target=%u (ceil=%u, free=%u, largestBlock=%u, tls=%d)",
         descId ? descId : "unknown", currentDepth, stage1Target, effectiveConfigDepth, (unsigned)freeInternal, (unsigned)largestBlock, reqs.needsTls);

    uint8_t targetDepth = stage1Target;
    // Stage 2 (teardown-then-measure): a depth change, a TLS engine needing its clean window, or a
    // Showcase `preferredColorDepth` upgrade blocked at Stage 1 by lower-depth DMA fragmentation
    // frees the DMA sandbox first and evaluates the exact coalesced emptied zone.
    const size_t currentDmaBytes = (currentDepth > 0)
        ? Hub75DmaLayout::calculateBytes(totalWidth, matrixCfg.height, currentDepth, isDbl, true)
        : 0U;
    const bool upgradeWorthProbing = !forceMinimalWebUiSyncDepth &&
        hasEngineDepthOverride &&
        currentDepth > 0 &&
        currentDepth < effectiveConfigDepth &&
        stage1Target < effectiveConfigDepth &&
        (freeInternal + currentDmaBytes >= 44000U);
    const bool needTeardown = m_matrixEngine && (targetDepth != currentDepth || tlsNeedsCleanWindow || upgradeWorthProbing);
    if (needTeardown) {
        if (m_surface) {
            m_surface->setPresentationBackend(nullptr);
            if (!m_surface->hasCanvas()) {
                static_cast<DirectDmaSurface*>(m_surface)->bindDisplay(nullptr, m_matrixEngine);
            }
        }
        if (m_ctx) {
            m_ctx->setMatrix(nullptr);
        }
        m_matrixEngine->releasePanel();
        measure();
        MemTrace::dumpSurvivors("teardown");  // memtrace env only: who pins the emptied zone
        // Stage 2 evaluates admission directly on the exact emptied zone up to `effectiveConfigDepth`
        // (`0` = Auto 8-bit, or `preferredColorDepth = 8`), eliminating stale Stage-1 DMA descriptor skew.
        const uint8_t stage2Ceiling = forceMinimalWebUiSyncDepth ? 2 : effectiveConfigDepth;
        targetDepth = forceMinimalWebUiSyncDepth
            ? 2
            : PipelineSelectionPolicy::resolveTargetDepth(
                  stage2Ceiling, effectiveDynamicDepth, totalWidth, matrixCfg.height,
                  hasPsram, reqs, currentDepth, largestBlock, freeInternal, freeDma, isDbl, hasCanvas,
                  /*panelReleased=*/true);
        LOGI("DisplayRuntime", "Teardown-then-measure for '%s': cur=%u -> target=%u (free=%u, largestBlock=%u)",
             descId ? descId : "unknown", currentDepth, targetDepth, (unsigned)freeInternal, (unsigned)largestBlock);

        // Pre-fetch initial data in DMA-released memory window:
        // Strictly gated to memory-constrained platforms (!hasPsram) running TLS engines when WiFi is connected.
        // Check NetworkBudget::canStartTlsSession() AFTER releasePanel() has freed the DMA buffers.
        bool wifiReady = false;
#if defined(ESP32)
        wifiReady = (WiFi.status() == WL_CONNECTED);
#endif
        if (targetEngine && reqs.needsTls && !hasPsram && wifiReady) {
            if (NetworkBudget::canStartTlsSession()) {
#if defined(ESP32)
                esp_task_wdt_reset();
#endif
                targetEngine->prefetchData();
#if defined(ESP32)
                esp_task_wdt_reset();
#endif
                measure();
            } else {
                LOGW("DisplayRuntime", "TLS session not admitted for '%s' after DMA panel release: skipping prefetchData().",
                     descId ? descId : "unknown");
            }
        }

        auto res = m_matrixEngine->reconfigurePresentationPipeline(targetDepth);
        if (m_ctx) {
            m_ctx->setMatrix(m_matrixEngine->getDisplay());
        }
        if (m_surface) {
            m_surface->setPresentationBackend(m_matrixEngine->getPresentationBackend());
            if (!m_surface->hasCanvas()) {
                static_cast<DirectDmaSurface*>(m_surface)->bindDisplay(m_matrixEngine->getDisplay(), m_matrixEngine);
            }
        }
        if (m_orientationManager) {
            m_orientationManager->begin(m_matrixEngine->getDisplay());
            m_orientationManager->setSurface(m_surface);
        }
        (void)res;
    }
    SystemWatchdog::instance().recordEngineState(
        descId,
        m_matrixEngine ? m_matrixEngine->getActiveColorDepth() : targetDepth,
        reqs.needsTls
    );
}
