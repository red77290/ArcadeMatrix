#pragma once
#include <Arduino.h>
#include "../../include/core/EngineContract.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <mutex>
#include <atomic>
#include <WiFiClientSecure.h>

struct GoogleCastMediaState {
    bool isActive = false;
    bool isPlaying = false;
    char appName[32] = {0};
    char title[96] = {0};
    char artist[64] = {0};
    char album[64] = {0};
    char imageUrl[160] = {0};
    float currentTimeSec = 0.0f;
    float durationSec = 0.0f;
    float volumeLevel = 0.5f;
    uint32_t lastPollTime = 0;
    uint32_t localTimestampMs = 0;
};

class GoogleCastEngine : public IEngine {
public:
    GoogleCastEngine();
    ~GoogleCastEngine() override;

    EngineError initialize(EngineContext* context, const EngineConfig* config) override;
    void activate() override;
    void update(EngineContext* context) override;
    void render(EngineContext* context) override;
    void deactivate() override;
    bool shutdownForDestruction() override;
    void onConfigChanged(const EngineConfig* config) override;
    bool isRealtime() const override { return true; }
    bool evictOnInactiveLowMemory() const override { return true; }

private:
    String m_deviceIp = "";
    String m_deviceName = "";
    String m_resolvedIp = "";
    uint16_t m_resolvedPort = 8009;
    uint32_t m_lastMdnsQuery = 0;
    uint32_t m_reconnectFailures = 0;
    uint32_t m_nextReconnectMs = 0;
    uint32_t m_lastMdnsQueryMs = 0;
    uint32_t m_requestId = 1;
    bool m_showAlbumArt = true;
    bool m_showProgress = true;
    bool m_showVolume = true;
    bool m_showVisualizer = true;

    // Generational lock-free double-buffer between Core 0 and Core 1 (Invariant 1)
    GoogleCastMediaState m_slots[2];
    std::atomic<uint8_t> m_publishedSlot{0};
    GoogleCastMediaState m_state; // Core 0 worker private accumulator
    bool m_hasPsram = false;

    // Background polling worker task (Core 0)
    TaskHandle_t m_pollTaskHandle = nullptr;
    volatile bool m_taskRunning = false;
    volatile bool m_isActive = false;
    std::atomic<bool> m_taskStopped{true};
    std::atomic<bool> m_reconnectRequested{false};
    static void pollTaskStatic(void* pvParameters);
    void pollTaskLoop();

    // Persistent TLS client (Core 0 only, avoids TIME_WAIT socket exhaustion)
    WiFiClientSecure m_client;
    String m_lastTransportId = "";
    uint32_t m_lastConnectAttemptMs = 0;
    uint32_t m_lastPingMs = 0;
    uint32_t m_lastStatusMs = 0;

    // Artwork caching
    String m_artworkId = "";
    String m_loadedImageUrl = "";

    // Animation & Marquee variables
    int m_marqueeOffset = 0;
    uint32_t m_lastMarqueeTick = 0;
    uint32_t m_lastAnimTick = 0;
    uint8_t m_animFrame = 0;
    String m_lastLoggedTrack = "";

    void applyConfig(const EngineConfig* config);
    void discoverDevice();
    void pollCastStatus();
};

class GoogleCastDescriptorHandler : public IEngineDescriptorHandler {
public:
    EngineDescriptor getDescriptor() const override;
};
