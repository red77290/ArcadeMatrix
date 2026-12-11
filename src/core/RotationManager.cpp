#include "../../include/core/EngineRegistry.h"
#include "RotationManager.h"
#include "DisplayRuntime.h"
#include "drawing/IDrawingSurface.h"
#include "ConfigLoader.h"
#include "Core0Lifecycle.h"
#include "Logger.h"
#include "NetworkBudget.h"
#include "hal/HardwareHAL.h"
#include <WiFi.h>
#if defined(ESP32) && !defined(UNIT_TEST)
#include <esp_task_wdt.h>
#endif

extern ConfigLoader config;

RotationManager::RotationManager() {
  currentIndex = 0;
  moduleStartTime = 0;
}
size_t RotationManager::countSymbols(const String& symbols) {
  if (symbols.length() == 0) return 0;
  size_t count = 0;
  int start = 0;
  int len = symbols.length();
  while (start < len) {
    int comma = symbols.indexOf(',', start);
    String token;
    if (comma == -1) {
      token = symbols.substring(start);
      start = len;
    } else {
      token = symbols.substring(start, comma);
      start = comma + 1;
    }
    token.trim();
    if (token.length() > 0) {
      count++;
    }
  }
  return count;
}


void RotationManager::begin(const ConfigLoader &cfg) {
  (void)cfg;
  for (size_t i = 0; i < MAX_ACTIVE_ENGINES; ++i) {
      activeEngines[i].engine.reset();
      activeEngines[i].instanceId[0] = '\0';
  }
  currentActiveInstanceId[0] = '\0';
  currentActiveEngineId[0] = '\0';
  queueAction(RotationAction::RESET_ROTATION);
}

void RotationManager::queueAction(RotationAction action, const char* instanceId) {
    std::lock_guard<std::mutex> lock(actionMutex);
    PendingRotationAction item{};
    item.action = action;
    if (instanceId) {
        strncpy(item.moduleName, instanceId, sizeof(item.moduleName) - 1);
        item.moduleName[sizeof(item.moduleName) - 1] = '\0';
    }
    pendingActions.push(item);
}

void RotationManager::retireEngineSlot(size_t slotIndex) {
    if (slotIndex >= MAX_ACTIVE_ENGINES || !activeEngines[slotIndex].engine) return;

    IEngine* eng = activeEngines[slotIndex].engine.get();
    char instId[32];
    strncpy(instId, activeEngines[slotIndex].instanceId, sizeof(instId));
    instId[sizeof(instId) - 1] = '\0';

    // Release Barrier Step 1: stop / deactivate (state-only, non-blocking on Core 1)
    eng->deactivate();

    // Release Barrier Step 2: purge all references from DisplayRuntime BEFORE clearing currentActiveInstanceId
    // so resolveEngine(..., ROTATION) still matches eng when PreemptionEntry handle has empty instanceId.
    if (m_displayRuntime) {
        m_displayRuntime->purgeEngineReferences(eng, instId);
    }

    // Release Barrier Step 3: clear currentActiveInstanceId if matching
    if (instId[0] != '\0' && strcmp(currentActiveInstanceId, instId) == 0) {
        currentActiveInstanceId[0] = '\0';
        currentActiveEngineId[0] = '\0';
    }

    // Release Barrier Step 4: mark engine state as CORE1_RELEASED
    eng->setResourceState(EngineResourceState::CORE1_RELEASED);

    // Release Barrier Step 5: sever local instanceId immediately (never findable again by findActiveEngine)
    activeEngines[slotIndex].instanceId[0] = '\0';

    // Release Barrier Step 6: MOVE unique_ptr to retirement queue
    LOGI("RotationManager", "Retiring engine at %p (inst='%s') for Core 0 lifecycle destruction", eng, instId);
    if (Core0LifecycleDispatcher::instance().retire(std::move(activeEngines[slotIndex].engine))) {
        activeEngines[slotIndex].pendingRetirement = false;
    } else {
        LOGW("RotationManager", "Retirement queue full; retaining engine at %p in pending-retirement slot to retry", eng);
        activeEngines[slotIndex].pendingRetirement = true;
    }
}

void RotationManager::processPendingActions() {
    // 1. Retry retirement for any slots previously kept in pendingRetirement due to a full queue
    for (size_t i = 0; i < MAX_ACTIVE_ENGINES; ++i) {
        if (activeEngines[i].pendingRetirement && activeEngines[i].engine) {
            if (Core0LifecycleDispatcher::instance().retire(std::move(activeEngines[i].engine))) {
                activeEngines[i].pendingRetirement = false;
                LOGI("RotationManager", "Successfully retired pending engine on retry");
            }
        }
    }

    PendingRotationAction p;
    while (pendingActions.pop(p)) {
        if (p.action == RotationAction::NOTIFY_CONFIG_CHANGED) {
            extern ConfigLoader config;
            ConfigSnapshotGuard guard = config.acquireSnapshot();
            IEngine* eng = findActiveEngine(p.moduleName);
            if (eng) {
                for (const auto& inst : guard->instances) {
                    if (strcmp(inst.instance_id.c_str(), p.moduleName) == 0) {
                        eng->onConfigChanged(&inst.config);
                        break;
                    }
                }
            }
        } else if (p.action == RotationAction::RECREATE_INSTANCE) {
            for (size_t i = 0; i < MAX_ACTIVE_ENGINES; ++i) {
                if (activeEngines[i].engine && strncmp(activeEngines[i].instanceId, p.moduleName, sizeof(activeEngines[i].instanceId)) == 0) {
                    retireEngineSlot(i);
#if defined(ESP32)
                    uint32_t waitStart = millis();
                    while (Core0LifecycleDispatcher::instance().hasPending() && (millis() - waitStart < 100)) {
                        vTaskDelay(pdMS_TO_TICKS(10));
                    }
#endif
                    break;
                }
            }
        } else if (p.action == RotationAction::RESET_ROTATION) {
            extern ConfigLoader config;
            ConfigSnapshotGuard guard = config.acquireSnapshot();

            // Prune and retire any active engines that are no longer in the rotation sequence
            bool hasPruned = false;
            for (size_t i = 0; i < MAX_ACTIVE_ENGINES; ++i) {
                if (activeEngines[i].engine && activeEngines[i].instanceId[0] != '\0') {
                    bool stillInRotation = false;
                    for (const auto& entry : guard->rotation) {
                        if (strcmp(entry.instance_id.c_str(), activeEngines[i].instanceId) == 0) {
                            stillInRotation = true;
                            break;
                        }
                    }
                    if (!stillInRotation) {
                        LOGI("RotationManager", "Pruning deactivated engine '%s' (removed from rotation)", activeEngines[i].instanceId);
                        retireEngineSlot(i);
                        hasPruned = true;
                    }
                }
            }

#if defined(ESP32)
            if (hasPruned) {
                // Invariant 14: Transition Resource Reclamation
                // Ensure Core 0 lifecycle dispatcher finishes cooperative shutdown and frees heap
                // memory before activating the incoming module.
                uint32_t waitStart = millis();
                while (Core0LifecycleDispatcher::instance().hasPending() && (millis() - waitStart < 150)) {
                    vTaskDelay(pdMS_TO_TICKS(10));
                }
            }
#endif

            // Re-anchor to wherever the currently active instance now sits in the updated
            // rotation list instead of unconditionally jumping back to slot 0. Every single
            // rotation-list edit (reorder, duration tweak, add/remove an unrelated screen)
            // queues RESET_ROTATION, and always restarting from index 0 tore down and rebuilt
            // whatever engine happened to occupy that slot - including a full I2S audio driver
            // stop/start if the audio visualizer was running - even though nothing about the
            // screen actually playing had changed. If the active instance is no longer present
            // (removed from rotation) this falls back to slot 0, which is the only case where
            // restarting from the top is actually correct.
            int newIndex = 0;
            if (currentActiveInstanceId[0] != '\0') {
                for (size_t i = 0; i < guard->rotation.size(); ++i) {
                    if (strcmp(guard->rotation[i].instance_id.c_str(), currentActiveInstanceId) == 0) {
                        newIndex = (int)i;
                        break;
                    }
                }
            }
            currentIndex = newIndex;
            switchToModule(currentIndex);
        }
    }
}

void RotationManager::notifyConfigChanged(const char* instanceId) {
    queueAction(RotationAction::NOTIFY_CONFIG_CHANGED, instanceId);
}

void RotationManager::recreateInstance(const char* instanceId) {
    queueAction(RotationAction::RECREATE_INSTANCE, instanceId);
}

IEngine* RotationManager::findActiveEngine(const char* instanceId) const {
    if (!instanceId || instanceId[0] == '\0') return nullptr;
    for (size_t i = 0; i < MAX_ACTIVE_ENGINES; ++i) {
        if (!activeEngines[i].pendingRetirement && activeEngines[i].engine && strncmp(activeEngines[i].instanceId, instanceId, sizeof(activeEngines[i].instanceId)) == 0) {
            return activeEngines[i].engine.get();
        }
    }
    return nullptr;
}

size_t RotationManager::getActiveEngineCount() const {
    size_t cnt = 0;
    for (size_t i = 0; i < MAX_ACTIVE_ENGINES; ++i) {
        if (!activeEngines[i].pendingRetirement && activeEngines[i].engine) {
            cnt++;
        }
    }
    return cnt;
}

void RotationManager::evictAllActiveEnginesForMemory() {
    bool retiredAny = false;
    for (size_t i = 0; i < MAX_ACTIVE_ENGINES; ++i) {
        if (activeEngines[i].engine) {
            retireEngineSlot(i);
            retiredAny = true;
        }
    }
    currentActiveInstanceId[0] = '\0';
    currentActiveEngineId[0] = '\0';
    m_slotMissing = false;
    m_missingClears = 0;
    if (m_displayRuntime) {
        m_displayRuntime->purgeRotationPreemptionEntries();
        m_displayRuntime->evictOverlaysForMemory();
    }
#if defined(ESP32) && !defined(UNIT_TEST)
    if (retiredAny) {
        uint32_t waitStart = millis();
        while (Core0LifecycleDispatcher::instance().hasPending() && (millis() - waitStart) < 250U) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        for (size_t i = 0; i < MAX_ACTIVE_ENGINES; ++i) {
            if (activeEngines[i].pendingRetirement && activeEngines[i].engine) {
                if (Core0LifecycleDispatcher::instance().retire(std::move(activeEngines[i].engine))) {
                    activeEngines[i].pendingRetirement = false;
                }
            }
        }
        waitStart = millis();
        while (Core0LifecycleDispatcher::instance().hasPending() && (millis() - waitStart) < 150U) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        LOGI("RotationManager", "Evicted active rotation engines for priority session -> Free=%u, LargestBlock=%u",
             (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
    }
#else
    if (retiredAny) {
        Core0LifecycleDispatcher::instance().processRetirements();
        for (size_t i = 0; i < MAX_ACTIVE_ENGINES; ++i) {
            if (activeEngines[i].pendingRetirement && activeEngines[i].engine) {
                if (Core0LifecycleDispatcher::instance().retire(std::move(activeEngines[i].engine))) {
                    activeEngines[i].pendingRetirement = false;
                }
            }
        }
        Core0LifecycleDispatcher::instance().processRetirements();
    }
#endif
}

IEngine* RotationManager::getOrCreateEngine(const char* instanceId) {
    if (!instanceId || instanceId[0] == '\0') return nullptr;
    if (strlen(instanceId) >= 32) {
        LOGE("RotationManager", "Instance ID '%s' exceeds max length of 31 chars", instanceId);
        return nullptr;
    }
    IEngine* existing = findActiveEngine(instanceId);
    if (existing) return existing;

    LOGI("RotationManager", "getOrCreateEngine: lazy-loading instance '%s'", instanceId);

    // Lazy initialization
    extern ConfigLoader config;
    ConfigSnapshotGuard guard = config.acquireSnapshot();
    for (const auto& inst : guard->instances) {
        if (inst.instance_id == instanceId) {
            auto desc = EngineRegistry::getDescriptor(inst.engine_id.c_str());
            if (desc && !desc->available) {
                LOGW("RotationManager", "Engine '%s' is unavailable on this hardware profile, skipping instance '%s'", inst.engine_id.c_str(), instanceId);
                return nullptr;
            }
            if (desc && desc->factory) {
                auto engine = desc->factory();
                if (engine) {
                    LOGI("RotationManager", "Initializing engine '%s' for instance '%s'...", inst.engine_id.c_str(), instanceId);
                    engine->initialize(m_ctx, &inst.config);
                    IEngine* ptr = engine.get();
                    
                    for (size_t i = 0; i < MAX_ACTIVE_ENGINES; ++i) {
                        if (!activeEngines[i].engine) {
                            strncpy(activeEngines[i].instanceId, instanceId, sizeof(activeEngines[i].instanceId) - 1);
                            activeEngines[i].instanceId[sizeof(activeEngines[i].instanceId) - 1] = '\0';
                            activeEngines[i].engine = std::move(engine);
                            LOGI("RotationManager", "Instantiated engine '%s' for instance '%s' in slot %u", inst.engine_id.c_str(), instanceId, (unsigned)i);
                            return ptr;
                        }
                    }
                    LOGE("RotationManager", "Active engine capacity reached (MAX_ACTIVE_ENGINES=%u)", (unsigned)MAX_ACTIVE_ENGINES);
                    return nullptr;
                }
            } else {
                LOGE("RotationManager", "No descriptor or factory for engine '%s'", inst.engine_id.c_str());
            }
        }
    }
    LOGW("RotationManager", "Instance '%s' not found in config instances (count: %d)", instanceId, (int)guard->instances.size());
    return nullptr;
}

void RotationManager::resetRotation() {
    queueAction(RotationAction::RESET_ROTATION);
}

void RotationManager::switchToModule(int index) {
  extern ConfigLoader config;
  ConfigSnapshotGuard guard = config.acquireSnapshot();
  LOGI("RotationManager", "switchToModule(index=%d), total rotation entries: %d", index, (int)guard->rotation.size());
  if (guard->rotation.empty()) {
    LOGW("RotationManager", "switchToModule: rotation is empty!");
    if (m_displayRuntime) {
      m_displayRuntime->evictOverlaysForMemory();
    }
    if (currentActiveInstanceId[0] != '\0') {
      IEngine* oldEngine = findActiveEngine(currentActiveInstanceId);
      if (oldEngine) {
        oldEngine->deactivate();
      }
      currentActiveInstanceId[0] = '\0';
      currentActiveEngineId[0] = '\0';
    }
    return;
  }

  if (switchDepth > guard->rotation.size()) {
    switchDepth = 0;
    return; // Infinite skip loop protection
  }
  switchDepth++;

  moduleStartTime = millis();
  m_slotMissing = false;
  m_missingClears = 0;
  char newInstanceId[32]{0};
  strncpy(newInstanceId, guard->rotation[index].instance_id.c_str(), sizeof(newInstanceId) - 1);
  uint32_t dur = guard->rotation[index].duration_sec;
  
  char mod[32]{0};
  strncpy(mod, newInstanceId, sizeof(mod) - 1); // Default to instance_id for legacy compatibility
  for (const auto& inst : guard->instances) {
      if (strcmp(inst.instance_id.c_str(), newInstanceId) == 0) {
          strncpy(mod, inst.engine_id.c_str(), sizeof(mod) - 1);
          mod[sizeof(mod) - 1] = '\0';
          break;
      }
  }

  const bool switchingInstance =
      (currentActiveInstanceId[0] == '\0') || (strcmp(currentActiveInstanceId, newInstanceId) != 0);

  // Destroy any active transverse overlay (e.g. FighterEngine) FIRST across every slot switch
  // so 100% of its SRAM/PSRAM (task stack, roster, sprite planes) is reclaimed BEFORE the incoming
  // engine evaluates HUB75 DMA depth or allocates its decoders (e.g. 22.6 KB AnimatedGIF).
  if (switchingInstance && m_displayRuntime) {
      m_displayRuntime->evictOverlaysForMemory();
  }

  // Deactivate (or retire on non-PSRAM if large stateless Showcase object) old engine
  if (currentActiveInstanceId[0] != '\0' && strcmp(currentActiveInstanceId, newInstanceId) != 0) {
      char outgoingId[32]{0};
      strncpy(outgoingId, currentActiveInstanceId, sizeof(outgoingId) - 1);
      IEngine* oldEngine = findActiveEngine(outgoingId);
      bool evictedOutgoing = false;
#if defined(ESP32)
      if (!hardwareHAL.capabilities().hasPsram && oldEngine && oldEngine->evictOnInactiveLowMemory()) {
          for (size_t i = 0; i < MAX_ACTIVE_ENGINES; ++i) {
              if (!activeEngines[i].pendingRetirement &&
                  activeEngines[i].engine.get() == oldEngine) {
                  retireEngineSlot(i);
                  evictedOutgoing = true;
                  break;
              }
          }
          if (evictedOutgoing) {
              uint32_t waitStart = millis();
              while (Core0LifecycleDispatcher::instance().hasPending() && (millis() - waitStart) < 1200U) {
#if !defined(UNIT_TEST)
                  if (esp_task_wdt_status(NULL) == ESP_OK) {
                      esp_task_wdt_reset();
                  }
#endif
                  vTaskDelay(pdMS_TO_TICKS(5));
              }
          }
      }
#endif
      if (!evictedOutgoing && oldEngine) {
          oldEngine->deactivate();
      }
      if (m_ctx && m_ctx->getSurface()) {
          m_ctx->getSurface()->clear(0);
          // Cover transition gap with configured effect over surface canvas
          const RotationEffect slotEffect = m_slotEffect.load(std::memory_order_acquire);
          if (slotEffect != RotationEffect::NONE) {
              m_slotFx.start(0, 0, slotEffect, (uint32_t)m_slotFxMs.load(std::memory_order_relaxed),
                             m_ctx->getSurface()->width(), m_ctx->getSurface()->height());
              m_awaitingFirstFrame = true;
              m_slotFxStartedMs = millis();
          }
      }
      LOGI("RotationManager", "[Rotation Transition] Deactivated '%s'%s -> Baseline Heap: Free=%u, LargestBlock=%u",
           outgoingId, evictedOutgoing ? " (evicted)" : "",
           (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  }

  // Activate new engine
  IEngine* newEngine = getOrCreateEngine(newInstanceId);
  if (newEngine) {
      if (m_displayRuntime) {
          EngineHandle h(mod, newInstanceId);
          m_displayRuntime->maybeReconfigurePipelineFor(newEngine, h, DisplaySourceId::ROTATION);
      }
      if (newEngine->selfPaced()) {
          newEngine->setRotationBudget(dur);
      }
      if (switchingInstance || (newEngine->selfPaced() && newEngine->isFinished())) {
          newEngine->activate();
      }
  }
  
  strncpy(currentActiveInstanceId, newInstanceId, sizeof(currentActiveInstanceId) - 1);
  currentActiveInstanceId[sizeof(currentActiveInstanceId) - 1] = '\0';
  strncpy(currentActiveEngineId, mod, sizeof(currentActiveEngineId) - 1);
  currentActiveEngineId[sizeof(currentActiveEngineId) - 1] = '\0';
  
  LOGI("RotationManager", "[Rotation Transition] Activated '%s' (%s) | Heap: Free=%u, MinFree=%u, LargestBlock=%u", 
      newInstanceId, mod, (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  switchDepth = 0;
}

bool RotationManager::isCurrentRealtime() const {
    if (currentActiveInstanceId[0] == '\0') return false;
    IEngine* engine = findActiveEngine(currentActiveInstanceId);
    return engine ? engine->isRealtime() : false;
}

OverlayConfig RotationManager::getCurrentOverlays() const {
    extern ConfigLoader config;
    ConfigSnapshotGuard guard = config.acquireSnapshot();
    if (guard->rotation.empty() || currentIndex >= guard->rotation.size()) {
        return OverlayConfig{};
    }
    return guard->rotation[currentIndex].overlays;
}

IEngine* RotationManager::getCurrentActiveEngine() const {
    if (currentActiveInstanceId[0] == '\0') return nullptr;
    return findActiveEngine(currentActiveInstanceId);
}

void RotationManager::notifyGeometryChanged(const DisplayGeometry& geometry) {
    IEngine* engine = getCurrentActiveEngine();
    if (engine) {
        engine->onDisplayGeometryChanged(geometry);
    }
}

void RotationManager::setSuspended(bool susp) {
    if (susp == suspended) return;
    suspended = susp;
    
    if (suspended) {
        if (currentActiveInstanceId[0] != '\0') {
            IEngine* engine = findActiveEngine(currentActiveInstanceId);
            if (engine) engine->deactivate();
        }
        LOGI("RotationManager", "Rotation Manager SUSPENDED.");
    } else {
        LOGI("RotationManager", "Rotation Manager RESUMED.");
        if (currentActiveInstanceId[0] != '\0') {
            IEngine* engine = findActiveEngine(currentActiveInstanceId);
            if (engine) engine->activate();
        } else {
            resetRotation();
        }
    }
}

bool RotationManager::loop() {
    processPendingActions();

    extern ConfigLoader config;
    ConfigSnapshotGuard guard = config.acquireSnapshot();

    if (suspended || guard->rotation.empty()) {
        if (currentActiveInstanceId[0] != '\0') {
            IEngine* oldEngine = findActiveEngine(currentActiveInstanceId);
            if (oldEngine) {
                oldEngine->deactivate();
            }
            currentActiveInstanceId[0] = '\0';
            currentActiveEngineId[0] = '\0';
        }
        return true;
    }

    if (currentIndex >= guard->rotation.size()) {
        currentIndex = 0;
        switchToModule(0);
    } else if (currentActiveInstanceId[0] == '\0' && !m_slotMissing) {
        // Re-instantiate and reconfigure pipeline depth (e.g. 2-bit -> 8-bit) after WEBUI_SYNC eviction
        switchToModule(static_cast<int>(currentIndex));
    }

    uint32_t now = millis();
    const char* inst_id = guard->rotation[currentIndex].instance_id.c_str();
    uint32_t dur = guard->rotation[currentIndex].duration_sec;

#if defined(ESP32)
    // Resource pressure safety fallback (Invariant 13):
    // On non-PSRAM hardware during active bulk transfers (such as initial WebUI SPA download),
    // if the active engine is a heavy decoder-holding engine (e.g. gifs), temporarily transition
    // to the lightweight baseline engine ('clock') to immediately reclaim heap for HTTP transport.
    if (!hardwareHAL.capabilities().hasPsram && NetworkBudget::isBulkTransferActive()) {
        const char* curInstId = currentActiveInstanceId;
        const auto* curInst = guard->getInstance(curInstId);
        if (curInst && (curInst->engine_id == "gifs" || curInst->engine_id == "audiovisualizer")) {
            LOGI("RotationManager", "Resource pressure during bulk transfer: falling back from '%s' to safe baseline", curInstId);
            int fallbackIdx = -1;
            for (size_t i = 0; i < guard->rotation.size(); ++i) {
                const auto* inst = guard->getInstance(guard->rotation[i].instance_id.c_str());
                if (inst && inst->engine_id == "clock") {
                    fallbackIdx = (int)i;
                    break;
                }
            }
            if (fallbackIdx >= 0 && fallbackIdx != (int)currentIndex) {
                currentIndex = fallbackIdx;
                switchToModule(currentIndex);
                return true;
            }
        }
    }
#endif
    
    bool advance = false;
    bool isSoloMode = (guard->rotation.size() == 1);

    IEngine* activeEngine = findActiveEngine(inst_id);
    if (!activeEngine && !m_slotMissing) {
        activeEngine = getOrCreateEngine(inst_id);   // logs the reason itself; asked once per slot
    }
    
    bool shouldFlip = true;
    if (activeEngine) {
        if (activeEngine->needsClear()) {
            if (m_ctx && m_ctx->getSurface()) {
                m_ctx->getSurface()->clear(0);
            }
        }
        activeEngine->update(m_ctx);
        activeEngine->render(m_ctx);
        shouldFlip = activeEngine->hasNewFrame();
        
        if (!isSoloMode) {
            if (activeEngine->selfPaced()) {
                if (activeEngine->isFinished()) {
                    advance = true;
                }
            } else {
                if (activeEngine->isFinished() || (now - moduleStartTime >= dur * 1000UL)) {
                    advance = true;
                }
            }
        } else {
            if (activeEngine->selfPaced() && activeEngine->isFinished()) {
                activeEngine->activate();
            }
        }
    } else {
        // No engine for this slot: the instance is missing from the config (a save that never reached
        // the card, a deleted instance) or failed to load. Blank both framebuffers so the panel does not
        // hold whatever was drawn last (at boot, the IP notice), say so once, and move straight on
        // instead of sitting out the slot's duration. A solo rotation stays blank rather than frozen.
        if (!m_slotMissing) {
            m_slotMissing = true;
            LOGW("RotationManager", "Rotation slot %d refers to instance '%s' which does not exist or could not be loaded; %s",
                 (int)currentIndex, (inst_id ? inst_id : "(null)"), isSoloMode ? "showing a blank panel" : "skipping it");
        }
        if (m_missingClears < 2) {
            if (m_ctx && m_ctx->getSurface()) m_ctx->getSurface()->clear(0);
            m_missingClears++;
            shouldFlip = true;
        } else {
            shouldFlip = false;
        }
        if (!isSoloMode) {
            advance = true;
        }
    }

    if (advance && !isSoloMode) {
#if defined(ESP32)
        size_t nextIndex = (currentIndex + 1) % guard->rotation.size();
        const String& nextInstId = guard->rotation[nextIndex].instance_id;
        const auto* nextInst = guard->getInstance(nextInstId);
        const EngineDescriptor* nextDesc = nextInst ? EngineRegistry::getDescriptor(nextInst->engine_id.c_str()) : nullptr;

        const bool hasPsram = hardwareHAL.capabilities().hasPsram;
        const bool isBulkActive = !hasPsram && NetworkBudget::isBulkTransferActive();

        if (isBulkActive && nextDesc && (nextDesc->requirements.needsTls || nextDesc->requirements.needsNetwork)) {
            // Under resource pressure during an active bulk transfer on non-PSRAM hardware (e.g. initial WebUI SPA download),
            // defer advancing to network/TLS-heavy modules. Keep current module active to maintain
            // uninterrupted 60 FPS display and prevent socket contention / blackouts.
            moduleStartTime = millis();
            advance = false;
        } else {
            currentIndex = nextIndex;
            switchToModule(currentIndex);
        }
#else
        currentIndex = (currentIndex + 1) % guard->rotation.size();
        switchToModule(currentIndex);
#endif
    }
    // The transition paints over whatever the engine just drew, so a GIF can spend the animation
    // opening its file instead of showing a blank panel.
    if (m_slotFx.isRunning() && m_ctx && m_ctx->getSurface()) {
        // Hold the cover until the new engine actually produces a frame, so the reveal never lands
        // on a blank panel (a GIF still reading its file, a weather screen yet to repaint). Bounded,
        // so a slot that never draws cannot freeze the rotation.
        if (m_awaitingFirstFrame && shouldFlip) m_awaitingFirstFrame = false;
        bool overdue = (millis() - m_slotFxStartedMs) > (uint32_t)(m_slotFxMs.load(std::memory_order_relaxed) + 2500);
        m_slotFx.setHold(m_awaitingFirstFrame && !overdue);
        m_slotFx.render(m_ctx->getSurface(), nullptr);
        m_ctx->getSurface()->markDirty();
        shouldFlip = true;
    }
    // The effect paints over the engine's frames, so a screen that only paints when something
    // changes (weather, the static clock faces) would be left blank under it once the effect ends,
    // and GIF's dirty-blit shadows go stale. Ask the slot's engine to repaint (resume()) on every
    // loop while the effect runs and once after it ends.
    bool fxRunning = m_slotFx.isRunning();
    if (fxRunning || m_slotFxWasRunning) {
        IEngine* current = findActiveEngine(guard->rotation[currentIndex].instance_id.c_str());
        if (current) current->resume();
    }
    m_slotFxWasRunning = fxRunning;

    return shouldFlip;
}

const char* RotationManager::getCurrentEngineIdCStr() const {
    extern ConfigLoader config;
    ConfigSnapshotGuard guard = config.acquireSnapshot();
    if (guard->rotation.empty() || currentIndex >= guard->rotation.size()) {
        currentActiveEngineId[0] = '\0';
        return currentActiveEngineId;
    }
    const char* inst_id = guard->rotation[currentIndex].instance_id.c_str();
    for (const auto& inst : guard->instances) {
        if (strcmp(inst.instance_id.c_str(), inst_id) == 0) {
            strncpy(currentActiveEngineId, inst.engine_id.c_str(), sizeof(currentActiveEngineId) - 1);
            currentActiveEngineId[sizeof(currentActiveEngineId) - 1] = '\0';
            return currentActiveEngineId;
        }
    }
    currentActiveEngineId[0] = '\0';
    return currentActiveEngineId;
}

String RotationManager::getCurrentEngineId() const {
    return String(getCurrentEngineIdCStr());
}
