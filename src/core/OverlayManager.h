#pragma once

#include <Arduino.h>
#include <memory>
#include "../../include/core/EngineContract.h"
#include "ConfigLoader.h"
#include "Core0Lifecycle.h"
#include "../engines/FighterEngine.h"
#include "Logger.h"

/**
 * @class OverlayManager
 * @brief Transverse composition layer applying decorative overlays additively onto base framebuffers.
 *
 * CONTRACT:
 * - Overlay rendering MUST be additive onto existing framebuffers.
 * - Overlay rendering MUST NOT call matrix->clear() or replace the base display.
 * - FighterEngine is lazily instantiated on first demand and preserved in heap to prevent fragmentation.
 */
class OverlayManager : public IDisplayGeometryAware {
public:
    OverlayManager() = default;
    ~OverlayManager() { deactivate(); }

    void initialize(EngineContext* context, ConfigLoader* config) {
        _context = context;
        _config = config;
    }

    void onDisplayGeometryChanged(const DisplayGeometry& geometry) override {
#if !defined(HARDWARE_PROFILE_ESP32_DEV) || defined(UNIT_TEST)
        if (_fighterOverlay) {
            _fighterOverlay->onDisplayGeometryChanged(geometry);
        }
#else
        (void)geometry;
#endif
    }

    /**
     * @brief Configures which overlays should be active for the current display pass.
     * @param overlays Requested overlay switches from the current rotation slot (or empty when preempted).
     */
    void configure(const OverlayConfig& overlays) {
#if defined(HARDWARE_PROFILE_ESP32_DEV) && !defined(UNIT_TEST)
        (void)overlays;
        _fighterActive = false;
#else
        if (!_config) {
            _fighterActive = false;
            return;
        }

        // Global master switch + per-rotation entry tri-state switch
        // Fighter overlay strictly requires PSRAM to store sprite frames without exhausting internal DRAM.
        ConfigSnapshotGuard guard = _config->acquireSnapshot();
        bool globalEnabled = guard->system.idle_fighter_enabled;
        bool hasPsram = _context ? _context->hasPsram() : false;
        bool shouldBeActive = globalEnabled && hasPsram && (overlays.fighter != FighterOverride::Disabled);

        if (shouldBeActive) {
            if (!_fighterOverlay) {
                LOGI("OverlayManager", "Lazy-instantiating FighterEngine overlay...");
                _fighterOverlay = std::unique_ptr<FighterEngine>(new FighterEngine());
                if (_context) {
                    _fighterOverlay->initialize(_context, nullptr);
                }
            }
            if (!_fighterActive && _fighterOverlay) {
                _fighterOverlay->activate();
                _fighterActive = true;
            }
        } else {
            if (_fighterActive && _fighterOverlay) {
                _fighterOverlay->deactivate();
                _fighterActive = false;
            }
            if (!globalEnabled && _fighterOverlay) {
                LOGI("OverlayManager", "Retiring FighterEngine overlay for Core 0 lifecycle destruction...");
                _fighterOverlay->setResourceState(EngineResourceState::CORE1_RELEASED);
                Core0LifecycleDispatcher::instance().retire(std::move(_fighterOverlay));
            }
        }
#endif
    }

    void update() {
#if !defined(HARDWARE_PROFILE_ESP32_DEV) || defined(UNIT_TEST)
        if (_fighterActive && _fighterOverlay && _context) {
            _fighterOverlay->update(_context);
        }
#endif
    }

    void render() {
#if !defined(HARDWARE_PROFILE_ESP32_DEV) || defined(UNIT_TEST)
        if (_fighterActive && _fighterOverlay && _context) {
            _fighterOverlay->render(_context);
        }
#endif
    }

    void deactivate() {
#if !defined(HARDWARE_PROFILE_ESP32_DEV) || defined(UNIT_TEST)
        if (_fighterActive && _fighterOverlay) {
            _fighterOverlay->deactivate();
            _fighterActive = false;
        }
#else
        _fighterActive = false;
#endif
    }

    void onConfigChanged() {
#if !defined(HARDWARE_PROFILE_ESP32_DEV) || defined(UNIT_TEST)
        if (_fighterOverlay) {
            _fighterOverlay->onConfigChanged(nullptr);
        }
#endif
    }

#if !defined(HARDWARE_PROFILE_ESP32_DEV) || defined(UNIT_TEST)
    bool isActive() const { return _fighterActive && _fighterOverlay && _fighterOverlay->isActive(); }
    bool hasInstantiatedFighter() const { return _fighterOverlay != nullptr; }
#else
    bool isActive() const { return false; }
    bool hasInstantiatedFighter() const { return false; }
#endif

private:
    EngineContext* _context = nullptr;
    ConfigLoader* _config = nullptr;
#if !defined(HARDWARE_PROFILE_ESP32_DEV) || defined(UNIT_TEST)
    std::unique_ptr<FighterEngine> _fighterOverlay;
#endif
    bool _fighterActive = false;
};
