#pragma once

#include <Arduino.h>
#include <memory>
#include <new>
#if defined(ESP32)
#include <esp_heap_caps.h>
#include <esp_task_wdt.h>
#endif
#include "../../include/core/EngineContract.h"
#include "../hal/BuildCapabilities.h"
#include "ConfigLoader.h"
#include "Core0Lifecycle.h"
#include "NetworkBudget.h"
#include "../engines/FighterEngine.h"
#include "../engines/WebUiSyncEngine.h"
#include "Logger.h"

using ActiveFighterOverlay = FighterEngine;

/**
 * @class OverlayManager
 * @brief Transverse composition layer applying decorative overlays additively onto base framebuffers.
 *
 * CONTRACT:
 * - Overlay rendering MUST be additive onto existing framebuffers.
 * - Overlay rendering MUST NOT call matrix->clear() or replace the base display.
 * - Zero retained memory when inactive or between fights: `FighterEngine` is instantiated on demand
 *   ONLY when rotation allows overlays, cooldown has elapsed, and sufficient heap headroom is available,
 *   and is completely destroyed via `Core0LifecycleDispatcher` after each fight, on every slot eviction,
 *   deactivation, or FrontendSync preemption.
 */
class OverlayManager : public IDisplayGeometryAware {
public:
    OverlayManager() = default;
    ~OverlayManager() { evictForMemory(); }

    void initialize(EngineContext* context, ConfigLoader* config) {
        _context = context;
        _config = config;
    }

    void onDisplayGeometryChanged(const DisplayGeometry& geometry) override {
        if (_fighterOverlay) {
            _fighterOverlay->onDisplayGeometryChanged(geometry);
        }
    }

    /**
     * @brief Configures which overlays should be active for the current rotation pass.
     * @param overlays Requested overlay switches from the current rotation slot.
     */
    void configure(const OverlayConfig& overlays) {
        if (!_config) {
            retireFighterOverlay(false);
            return;
        }

        // Global master switch + per-rotation entry tri-state switch (ADR-0004):
        // PSRAM targets cache `/fighters_64` (or `/fighters_32`) in PSRAM; non-PSRAM targets
        // stream scanline-cropped `/fighters_32` sprites on Core 0 with zero Core 1 SD I/O or heap churn.
        ConfigSnapshotGuard guard = _config->acquireSnapshot();
        bool globalEnabled = guard->system.idle_fighter_enabled;
        bool shouldBeActive = globalEnabled && (overlays.fighter != FighterOverride::Disabled);
        if (NetworkBudget::isOtaUpdateActive()) {
            shouldBeActive = false;
        }

        if (shouldBeActive) {
            if (_fighterOverlay && _fighterOverlay->shouldRetireForCooldown()) {
                retireFighterOverlay(false);
                return;
            }
            if (!_fighterOverlay) {
                if (!canAdmitFighterOverlay(guard->system.idle_fighter_interval)) {
                    _fighterActive = false;
                    return;
                }
                LOGI("OverlayManager", "Instantiating ephemeral FighterEngine overlay...");
                _fighterOverlay = std::unique_ptr<ActiveFighterOverlay>(new (std::nothrow) ActiveFighterOverlay());
                if (!_fighterOverlay) {
                    _fighterActive = false;
                    return;
                }
                if (_context) {
                    _fighterOverlay->initialize(_context, nullptr);
                }
            }
            if (!_fighterActive && _fighterOverlay) {
                _fighterOverlay->activate();
                _fighterActive = true;
            }
        } else {
            retireFighterOverlay(false);
        }
    }

    void update() {
        if (_fighterActive && _fighterOverlay && _context) {
            _fighterOverlay->update(_context);
        }
    }

    void render() {
        if (_fighterActive && _fighterOverlay && _context) {
            _fighterOverlay->render(_context);
        }
    }

    void deactivate() {
        retireFighterOverlay(false);
    }

    /**
     * @brief Synchronously reclaims 100% of overlay memory before incoming engine pipeline evaluation or activation.
     */
    void evictForMemory() {
        retireFighterOverlay(true);
    }

    void onConfigChanged() {
        if (_fighterOverlay) {
            _fighterOverlay->onConfigChanged(nullptr);
        }
    }

    bool isActive() const { return _fighterActive && _fighterOverlay != nullptr; }
    bool isRenderingCombat() const { return _fighterActive && _fighterOverlay && _fighterOverlay->isActive(); }
    bool hasInstantiatedFighter() const { return _fighterOverlay != nullptr; }

private:
    bool canAdmitFighterOverlay(int configuredIntervalSec) {
        if (!_context) {
            return true; // Unit-test headless context
        }
#if defined(ESP32) && !defined(UNIT_TEST)
        if (NetworkBudget::isOtaUpdateActive() ||
            NetworkBudget::isBulkTransferActive() ||
            NetworkBudget::getDmdNetActivity() != NetworkBudget::DmdNetActivity::Idle ||
            WebUiSyncEngine::isRequested() ||
            WebUiSyncEngine::isReadyForServing() ||
            Core0LifecycleDispatcher::instance().hasPending() ||
            Core0LifecycleDispatcher::instance().getQuarantineCount() > 0U) {
            return false;
        }

        const uint32_t now = millis();
        const uint32_t cooldownEnd = FighterEngine::peekNextFightCooldownEndMs();
        const uint32_t maxIntervalMs = static_cast<uint32_t>(configuredIntervalSec > 1 ? configuredIntervalSec : 1) * 1000U;
        if (cooldownEnd != 0U) {
            const int32_t remMs = static_cast<int32_t>(cooldownEnd - now);
            if (remMs > 0) {
                if (static_cast<uint32_t>(remMs) > maxIntervalMs) {
                    FighterEngine::clampNextFightCooldownEndMs(now + maxIntervalMs);
                }
                return false; // Zero RAM footprint while waiting between fights
            }
        }

        if (_nextAdmissionProbeMs != 0U && static_cast<int32_t>(now - _nextAdmissionProbeMs) < 0) {
            return false;
        }

        // Measure strictly 8-bit allocatable DRAM (`MALLOC_CAP_8BIT`); raw internal heap size
        // includes ~25-30 KB of 32-bit-only IRAM unusable by `malloc()`, task stacks, or sprite tiles.
        const size_t freeInternal8 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        const size_t largestInternal8 = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        bool fits = false;
        if (_context->hasPsram()) {
            const size_t freePsram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
            fits = (freeInternal8 >= 28672U) && (largestInternal8 >= 14336U) && (freePsram >= (1024U * 1024U));
        } else {
            const size_t freeDma = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
            const size_t largestDma = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
            fits = (freeInternal8 >= 36864U) && (largestInternal8 >= 16384U) &&
                   (freeDma >= 16384U) && (largestDma >= 8192U);
        }

        if (!fits) {
            _nextAdmissionProbeMs = (now + 1000U == 0U) ? 1U : (now + 1000U);
            if (!_loggedAdmissionSkip) {
                _loggedAdmissionSkip = true;
                LOGW("OverlayManager", "Skipping FighterEngine overlay: insufficient 8-bit DRAM headroom (free8=%u, maxBlk8=%u)",
                     (unsigned)freeInternal8, (unsigned)largestInternal8);
            }
            return false;
        }
        _loggedAdmissionSkip = false;
        _nextAdmissionProbeMs = 0U;
#else
        (void)configuredIntervalSec;
#endif
        return true;
    }

    void retireFighterOverlay(bool waitForReclamation) {
        _nextAdmissionProbeMs = 0U;
        if (_fighterActive && _fighterOverlay) {
            _fighterOverlay->deactivate();
        }
        _fighterActive = false;

        bool queuedAny = false;
        if (_fighterOverlay) {
            _fighterOverlay->setResourceState(EngineResourceState::CORE1_RELEASED);
            std::unique_ptr<IEngine> basePtr(std::move(_fighterOverlay));
            if (Core0LifecycleDispatcher::instance().retire(std::move(basePtr))) {
                queuedAny = true;
            } else if (!Core0LifecycleDispatcher::instance().hasWorkerTask()) {
                Core0LifecycleDispatcher::instance().processRetirements();
                (void)Core0LifecycleDispatcher::instance().retire(std::move(basePtr));
                queuedAny = true;
            } else if (waitForReclamation) {
#if defined(ESP32) && !defined(UNIT_TEST)
                uint32_t drainStart = millis();
                while (Core0LifecycleDispatcher::instance().hasPending() && (millis() - drainStart) < 300U) {
                    if (esp_task_wdt_status(NULL) == ESP_OK) {
                        esp_task_wdt_reset();
                    }
                    vTaskDelay(pdMS_TO_TICKS(5));
                }
#endif
                if (Core0LifecycleDispatcher::instance().retire(std::move(basePtr))) {
                    queuedAny = true;
                }
            }
        }

        if (!Core0LifecycleDispatcher::instance().hasWorkerTask()) {
            if (queuedAny || Core0LifecycleDispatcher::instance().hasPending()) {
                Core0LifecycleDispatcher::instance().processRetirements();
            }
            return;
        }

#if defined(ESP32) && !defined(UNIT_TEST)
        if (waitForReclamation && (queuedAny || Core0LifecycleDispatcher::instance().hasPending())) {
            const uint32_t waitStart = millis();
            while (Core0LifecycleDispatcher::instance().hasPending() && (millis() - waitStart) < 850U) {
                if (esp_task_wdt_status(NULL) == ESP_OK) {
                    esp_task_wdt_reset();
                }
                vTaskDelay(pdMS_TO_TICKS(5));
            }
        }
#else
        (void)waitForReclamation;
#endif
    }

    EngineContext* _context = nullptr;
    ConfigLoader* _config = nullptr;
    std::unique_ptr<ActiveFighterOverlay> _fighterOverlay;
    bool _fighterActive = false;
    bool _loggedAdmissionSkip = false;
    uint32_t _nextAdmissionProbeMs = 0U;
};
