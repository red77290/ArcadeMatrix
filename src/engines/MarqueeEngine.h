#pragma once
#include <Arduino.h>
#include <atomic>
#include "../../include/core/EngineContract.h"
#include "GifEngine.h"

/**
 * @class MarqueeEngine
 * @brief Gameroom Marquee engine displaying custom animations (GIF) or static images (PNG/RAW).
 *
 * Serves as the visual identity of the gameroom in idle rotation (allowRotation = true),
 * and can be pushed on-demand via /api/marquee or frontend sync events.
 */
class MarqueeEngine : public IEngine {
public:
    MarqueeEngine();
    ~MarqueeEngine() override;

    EngineError initialize(EngineContext* context, const EngineConfig* engineConfig) override;
    void update(EngineContext* context) override;
    void render(EngineContext* context) override;
    void activate() override;
    void deactivate() override;
    bool shutdownForDestruction() override;
    void onConfigChanged(const EngineConfig* engineConfig) override;
    void onDisplayGeometryChanged(const DisplayGeometry& geometry) override;

    // Copies exactly width*height uint16_t pixels from src and displays them immediately for
    // durationSeconds (default 8s). Retained for live streaming compatibility.
    void show(const uint8_t* rgb565Data, size_t len, unsigned long durationSeconds = 8);
    bool isActive() const { return m_active; }
    bool hasRawBuffer() const { return m_hasRawBuffer; }

    bool allowsOverlay() const override { return false; }
    bool allowRotation() const override { return true; }
    bool isRealtime() const override { return true; }
    bool selfPaced() const override { return false; }
    bool evictOnInactiveLowMemory() const override { return true; }
    bool isFinished() const override;
    bool needsClear() const override {
        uint8_t rem = m_clearFramesRemaining.load(std::memory_order_relaxed);
        if (rem > 0) {
            m_clearFramesRemaining.store(rem - 1, std::memory_order_relaxed);
            return true;
        }
        return false;
    }
    bool hasNewFrame() const override {
        if (m_hasRawBuffer) return true;
        if (m_gifEngine) return m_gifEngine->hasNewFrame();
        return true;
    }

    size_t expectedBufferBytes() const { return (size_t)panelWidth * panelHeight * 2; }

    void setMarqueeFile(const char* path);
    String getMarqueeFile() const { return m_filePath; }
    String resolveMarqueeFile();

private:
    bool ensureGifEngine();
    bool downloadUrlWithResizeCheck(const String& targetUrl, String& outDestPath);

    int panelWidth;
    int panelHeight;
    uint16_t* m_rawBuffer;
    bool m_active;
    bool m_hasRawBuffer;
    unsigned long m_rawStartTime;
    unsigned long m_rawDurationMs;
    bool m_hasPsram = false;
    mutable std::atomic<uint8_t> m_clearFramesRemaining{2};

    String m_filePath;
    float m_speedMultiplier;
    String m_fitMode;

    EngineContext* m_context = nullptr;
    GifEngine* m_gifEngine;
};

class MarqueeEngineDescriptorHandler : public IEngineDescriptorHandler {
public:
    EngineDescriptor getDescriptor() const override;
};
