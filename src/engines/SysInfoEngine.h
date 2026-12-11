#pragma once
#include <Arduino.h>
#include "core/drawing/IDrawingSurface.h"
#include "../../include/core/EngineContract.h"
#include "../hal/HardwareHAL.h"

/**
 * @class SysInfoEngine
 * @brief Dynamic hardware monitor rendering CPU, RAM, Temperature, and Uptime with color grading.
 */
class SysInfoEngine : public IEngine {
public:
    SysInfoEngine();
    ~SysInfoEngine() override;

    EngineError initialize(EngineContext* context, const EngineConfig* engineConfig) override;
    void update(EngineContext* context) override;
    void render(EngineContext* context) override;
    void activate() override;
    void deactivate() override;
    bool evictOnInactiveLowMemory() const override { return true; }
    void onConfigChanged(const EngineConfig* engineConfig) override;

    static uint16_t getMetricColor(IDrawingSurface* matrix, float val, float warnThresh, float critThresh);

private:
    int theme;
    bool showCpu;
    bool showRam;
    bool showTemp;
    bool showUptime;
    bool useFahrenheit;
    int offsetX;
    int offsetY;

    // Simulated / tracked CPU load
    float smoothedCpuLoad;
    uint32_t lastCpuSampleTime;
    float m_cachedTempC = 0.0f;
    uint32_t m_lastTempSampleMs = 0;
    bool m_hasTempSample = false;

    void drawGaugeBar(IDrawingSurface* matrix, int x, int y, int w, int h, float percent, uint16_t color);
    void renderHudTheme(IDrawingSurface* matrix, float cpuPct, float ramPct, float tempC, uint32_t uptimeSec);
    void renderCyberpunkTheme(IDrawingSurface* matrix, float cpuPct, float ramPct, float tempC, uint32_t uptimeSec);
    void renderCompactTheme(IDrawingSurface* matrix, float cpuPct, float ramPct, float tempC, uint32_t uptimeSec);
};

class SysInfoEngineDescriptorHandler : public IEngineDescriptorHandler {
public:
    EngineDescriptor getDescriptor() const override;
};
