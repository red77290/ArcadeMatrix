#include "FrontendSyncEngine.h"
#include "WebUiSyncEngine.h"
#include <ArduinoJson.h>
#include <cstring>
#include <cstdlib>
#include "../core/drawing/IDrawingSurface.h"
#include "../core/drawing/DmdzStreamDecoder.h"
#include "../core/drawing/DmdMediaMeta.h"
#include "../core/I18n.h"
#include "../core/SDUtils.h"
#include "../core/Logger.h"
#include "../core/Globals.h"
#include "../core/SdLockGuard.h"
#include "../core/NetworkBudget.h"
#include "../core/net/DmdzStreamClient.h"
#include "../core/net/RawMqttSocket.h"
#include "../core/net/SecureHttpClient.h"
#include "../core/net/SecureHttpSession.h"
#include "../core/net/ShowcaseDiscovery.h"
#include "../hal/HardwareHAL.h"
#include <esp_task_wdt.h>
#if defined(ESP32)
#include <esp_heap_caps.h>
#if !defined(UNIT_TEST)
#include <ESPmDNS.h>
#endif
#endif

#if defined(HARDWARE_PROFILE_ESP32_DEV)
#pragma GCC optimize("Os")
#endif

extern ConfigLoader config;

namespace {

#if AM_CAP_PSRAM_FEATURES
inline bool syncHasPsram() { return hardwareHAL.capabilities().hasPsram; }
#else
constexpr bool syncHasPsram() { return false; }
#endif

void copySafeCStr(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0U || dst == src) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0U;
    while (i + 1U < cap && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

bool isLoopbackOrEmptyHost(const char* h) {
    if (!h || h[0] == '\0') return true;
    return (strcmp(h, "127.0.0.1") == 0 ||
            strcasecmp(h, "localhost") == 0 ||
            strcmp(h, "0.0.0.0") == 0 ||
            strcmp(h, "::1") == 0);
}

bool resolveBaseServerUrl(const char* rawUrl, char* outBaseUrl, size_t outCap, char* outResolvedHost, size_t hostCap) {
    uint16_t port = 8890;
    bool online = false;
    return net::ShowcaseDiscovery::resolveUrl(
        rawUrl,
        outBaseUrl,
        outCap,
        outResolvedHost,
        hostCap,
        port,
        online,
        nullptr,
        0,
        true,
        false
    );
}

struct SharedBrokerTargetState {
    std::atomic<uint32_t> seq{0};
    char host[96] = "";
    uint16_t port = 1883;
    bool fromShowcase = false;
    bool probedOnce = false;
};

SharedBrokerTargetState s_brokerState;

void writeSharedBrokerState(bool fromShowcase, const char* host, uint16_t port, bool probedOnce) {
    s_brokerState.seq.fetch_add(1, std::memory_order_acq_rel);
    copySafeCStr(s_brokerState.host, sizeof(s_brokerState.host), host);
    s_brokerState.port = (port > 0) ? port : 1883;
    s_brokerState.fromShowcase = fromShowcase;
    s_brokerState.probedOnce = probedOnce;
    s_brokerState.seq.fetch_add(1, std::memory_order_release);
}

void readSharedBrokerState(bool& outFromShowcase, char* outHost, size_t hostCap, uint16_t& outPort, bool& outProbedOnce) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        uint32_t s1 = s_brokerState.seq.load(std::memory_order_acquire);
        if ((s1 & 1U) != 0U) continue;
        bool fs = s_brokerState.fromShowcase;
        uint16_t p = s_brokerState.port;
        bool po = s_brokerState.probedOnce;
        char localH[96];
        copySafeCStr(localH, sizeof(localH), s_brokerState.host);
        uint32_t s2 = s_brokerState.seq.load(std::memory_order_acquire);
        if (s1 == s2) {
            outFromShowcase = fs;
            copySafeCStr(outHost, hostCap, localH);
            outPort = p;
            outProbedOnce = po;
            return;
        }
    }
    outFromShowcase = false;
    if (outHost && hostCap > 0) outHost[0] = '\0';
    outPort = 1883;
    outProbedOnce = false;
}

void drawSyncText(IDrawingSurface* s, int16_t x, int16_t y, const char* text, uint16_t color, int16_t maxWidthPx) {
    if (!s || !text || text[0] == '\0' || maxWidthPx <= 0) return;
    const int maxChars = maxWidthPx / 6;
    if (maxChars <= 0) return;
    s->setTextSize(1);
    s->setTextColor(color);
    for (int i = 0; i < maxChars && text[i] != '\0'; ++i) {
        s->setCursor(static_cast<int16_t>(x + i * 6), y);
        char ch[2] = {text[i], '\0'};
        s->print(ch);
    }
}

void drawSyncScrollingText(
    IDrawingSurface* s,
    int16_t x,
    int16_t y,
    int16_t widthPx,
    const char* text,
    uint16_t color,
    uint32_t elapsedMs
) {
    if (!s || !text || text[0] == '\0' || widthPx <= 0) return;
    const int textLen = static_cast<int>(strlen(text));
    const int textPx = textLen * 6;
    if (textPx <= widthPx) {
        drawSyncText(s, x, y, text, color, widthPx);
        return;
    }
    const int scrollSpan = textPx - widthPx + 18;
    const int rawStep = static_cast<int>((elapsedMs / 45U) % static_cast<uint32_t>(scrollSpan + 24));
    const int offsetPx = (rawStep > 12) ? std::min(scrollSpan, rawStep - 12) : 0;
    const int firstChar = offsetPx / 6;
    const int maxChars = (widthPx / 6) + 1;
    s->setTextSize(1);
    s->setTextColor(color);
    for (int i = 0; i < maxChars && (firstChar + i) < textLen; ++i) {
        int16_t cx = static_cast<int16_t>(x + i * 6);
        if (cx + 5 <= x + widthPx) {
            s->setCursor(cx, y);
            char ch[2] = {text[firstChar + i], '\0'};
            s->print(ch);
        }
    }
}

void drawTrophyIcon8x8(IDrawingSurface* s, int16_t x, int16_t y, uint16_t color) {
    if (!s) return;
    s->drawFastHLine(x + 1, y, 6, color);
    s->drawPixel(x, y + 1, color);
    s->drawFastHLine(x + 1, y + 1, 6, 0xFFE0);
    s->drawPixel(x + 7, y + 1, color);
    s->drawFastHLine(x, y + 2, 8, color);
    s->drawFastHLine(x + 1, y + 3, 6, color);
    s->drawFastHLine(x + 2, y + 4, 4, color);
    s->drawFastVLine(x + 3, y + 5, 2, color);
    s->drawFastVLine(x + 4, y + 5, 2, color);
    s->drawFastHLine(x + 1, y + 7, 6, color);
}

uint16_t rankColor565(uint8_t rank) {
    if (rank == 1U) return 0xFFE0; // Gold
    if (rank == 2U) return 0xC618; // Silver
    if (rank == 3U) return 0xFD20; // Bronze
    return 0x07FF;                 // Cyan
}

#if defined(ESP32) && !defined(UNIT_TEST)
bool closeSdFileSafely(FsFile& file, const char* removePath = nullptr, bool flushBeforeClose = false) {
    for (int attempt = 0; attempt < 20; ++attempt) {
        esp_task_wdt_reset();
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (guard) {
            if (file) {
                if (flushBeforeClose) {
                    file.flush();
                }
                file.close();
            }
            if (removePath && removePath[0] != '\0' && sd.exists(removePath)) {
                sd.remove(removePath);
            }
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}
#endif

} // namespace

// ============================================================================
// SyncCelebrationEngine (Core 1 lock-free 60 FPS celebration presenter)
// ============================================================================

EngineError SyncCelebrationEngine::initialize(EngineContext* context, const EngineConfig* cfg) {
    (void)cfg;
    if (context) {
        m_surface = context->getSurface();
        m_geometry = context->getGeometry();
    }
    if (m_geometry.width == 0) m_geometry.width = 128;
    if (m_geometry.height == 0) m_geometry.height = 32;
    m_fireworks.reset(m_geometry.width, m_geometry.height);
    m_dirty = false;
    m_renderedNewFrame = false;
    return EngineError::OK;
}

void SyncCelebrationEngine::triggerCelebration(const SyncCelebrationPayloadPod& payload) {
    m_seq.fetch_add(1U, std::memory_order_acq_rel);
    m_pendingPayload = payload;
    m_seq.fetch_add(1U, std::memory_order_release);
}

void SyncCelebrationEngine::latchPendingPayload() {
    for (int attempt = 0; attempt < 4; ++attempt) {
        uint32_t s1 = m_seq.load(std::memory_order_acquire);
        if ((s1 & 1U) != 0U) continue;
        SyncCelebrationPayloadPod tmp = m_pendingPayload;
        uint32_t s2 = m_seq.load(std::memory_order_acquire);
        if (s1 == s2) {
            m_activePayload = tmp;
            return;
        }
    }
    m_activePayload = m_pendingPayload;
}

void SyncCelebrationEngine::activate() {
    latchPendingPayload();
    const uint16_t w = (m_surface && m_surface->width() > 0) ? static_cast<uint16_t>(m_surface->width()) : m_geometry.width;
    const uint16_t h = (m_surface && m_surface->height() > 0) ? static_cast<uint16_t>(m_surface->height()) : m_geometry.height;
    m_fireworks.reset(w, h);
    m_lastUpdateMs = millis();
    m_tickCount = 0;
    m_dirty = true;
    m_renderedNewFrame = false;
}

void SyncCelebrationEngine::update(EngineContext* context) {
    if (context && context->getSurface()) {
        m_surface = context->getSurface();
        m_geometry = context->getGeometry();
    }
    latchPendingPayload();
    const uint32_t now = millis();
    if (m_lastUpdateMs == 0U || (now - m_lastUpdateMs) >= 15U) {
        m_lastUpdateMs = (now == 0U) ? 1U : now;
        const uint16_t w = (m_surface && m_surface->width() > 0) ? static_cast<uint16_t>(m_surface->width()) : m_geometry.width;
        const uint16_t h = (m_surface && m_surface->height() > 0) ? static_cast<uint16_t>(m_surface->height()) : m_geometry.height;
        m_fireworks.step(w, h);
        ++m_tickCount;
        m_dirty = true;
    }
}

void SyncCelebrationEngine::render(EngineContext* context) {
    if (!m_dirty) {
        m_renderedNewFrame = false;
        return;
    }
    IDrawingSurface* s = (context && context->getSurface()) ? context->getSurface() : m_surface;
    if (!s) {
        m_renderedNewFrame = false;
        return;
    }

    const int16_t w = static_cast<int16_t>(s->width() > 0 ? s->width() : m_geometry.width);
    const int16_t h = static_cast<int16_t>(s->height() > 0 ? s->height() : m_geometry.height);
    const bool isTate = (h > w);

    // 1. Background Q8.8 fixed-point fireworks
    m_fireworks.render(s);

    const Lang lang = (m_activePayload.lang[0] != '\0')
        ? I18n::parseLang(m_activePayload.lang)
        : I18n::getLang();
    const bool isHighScore = (m_activePayload.kind == SyncCelebrationKind::HighScore);
    const char* bannerTitle = isHighScore
        ? I18n::getSyncNewRecordTitle(lang)
        : I18n::getSyncUnlockedTitle(lang);
    const int8_t bounceY = m_fireworks.currentHeaderBounceOffset();
    const ClockSpriteBank::HeroFamily heroFam = ClockSpriteBank::classifySystemHero(m_activePayload.system);

    if (isTate) {
        // Tate celebration: fireworks sky at top, bouncing header in middle, hero + record/trophy stacked
        const int16_t headerY = static_cast<int16_t>(16 + bounceY / 2);
        drawTrophyIcon8x8(s, 2, headerY, 0xFFE0);
        drawSyncText(s, 12, headerY, bannerTitle, 0xFFE0, w - 13);

        ClockSpriteBank::drawCelebrationHero(s, heroFam, h - 2, static_cast<uint16_t>(w), static_cast<uint16_t>(h), m_tickCount);

        if (isHighScore) {
            char rankLine[16];
            snprintf(rankLine, sizeof(rankLine), "#%u %s", static_cast<unsigned>(m_activePayload.rank), m_activePayload.tag[0] ? m_activePayload.tag : "AAA");
            drawSyncText(s, 2, 28, rankLine, rankColor565(m_activePayload.rank), w - 4);
            drawSyncText(s, 2, 37, m_activePayload.score, 0xFFFF, w - 4);
        } else {
            drawSyncScrollingText(s, 2, 28, w - 4, m_activePayload.title, 0xFFFF, static_cast<uint32_t>(m_tickCount) * 16U);
            char ptsLine[20];
            snprintf(ptsLine, sizeof(ptsLine), "+%u PTS%s", static_cast<unsigned>(m_activePayload.points), m_activePayload.hardcore ? " HC" : "");
            drawSyncText(s, 2, 37, ptsLine, m_activePayload.hardcore ? 0xFFE0 : 0x07FF, w - 4);
        }
    } else {
        // Yoko celebration: bouncing header at top, hero cameo along bottom, record/trophy details
        const int16_t headerY = static_cast<int16_t>(1 + (bounceY < -2 ? -1 : 0));
        drawTrophyIcon8x8(s, 2, headerY, 0xFFE0);
        drawSyncText(s, 12, headerY, bannerTitle, 0xFFE0, w - 14);

        ClockSpriteBank::drawCelebrationHero(s, heroFam, h - 1, static_cast<uint16_t>(w), static_cast<uint16_t>(h), m_tickCount);

        const int16_t textX = (w >= 128) ? 28 : 20;
        const int16_t availW = static_cast<int16_t>(w - textX - 2);
        if (isHighScore) {
            char line1[32];
            if (w >= 128 && m_activePayload.game[0] != '\0') {
                snprintf(line1, sizeof(line1), "#%u %s - %s", static_cast<unsigned>(m_activePayload.rank), m_activePayload.tag[0] ? m_activePayload.tag : "AAA", m_activePayload.game);
            } else {
                snprintf(line1, sizeof(line1), "#%u %s", static_cast<unsigned>(m_activePayload.rank), m_activePayload.tag[0] ? m_activePayload.tag : "AAA");
            }
            drawSyncText(s, textX, 12, line1, rankColor565(m_activePayload.rank), availW);
            drawSyncText(s, textX, 22, m_activePayload.score, 0xFFFF, availW);
        } else {
            drawSyncScrollingText(s, textX, 12, availW, m_activePayload.title, 0xFFFF, static_cast<uint32_t>(m_tickCount) * 16U);
            char ptsLine[28];
            if (m_activePayload.hardcore) {
                snprintf(ptsLine, sizeof(ptsLine), "+%u PTS [HARDCORE]", static_cast<unsigned>(m_activePayload.points));
            } else {
                snprintf(ptsLine, sizeof(ptsLine), "+%u PTS", static_cast<unsigned>(m_activePayload.points));
            }
            drawSyncText(s, textX, 22, ptsLine, m_activePayload.hardcore ? 0xFFE0 : 0x07FF, availW);
        }
    }

    m_dirty = false;
    m_renderedNewFrame = true;
}

void SyncCelebrationEngine::deactivate() {
    m_dirty = false;
    m_renderedNewFrame = false;
}

void SyncCelebrationEngine::onDisplayGeometryChanged(const DisplayGeometry& geometry) {
    m_geometry = geometry;
    m_dirty = true;
}

// ============================================================================
// InGameShowcaseEngine (Core 1 lock-free RGB565 + Sync Cards presenter)
// ============================================================================

void InGameShowcaseEngine::publishSyncMeta(const SyncMetaPayloadPod& meta) {
    m_syncMetaSeq.fetch_add(1U, std::memory_order_acq_rel);
    m_pendingSyncMeta = meta;
    m_syncMetaSeq.fetch_add(1U, std::memory_order_release);
}

void InGameShowcaseEngine::clearSyncMeta() {
    m_activeCardMode.store(static_cast<uint8_t>(SyncCardMode::None), std::memory_order_release);
    m_syncMetaSeq.fetch_add(1U, std::memory_order_acq_rel);
    m_pendingSyncMeta = SyncMetaPayloadPod{};
    m_syncMetaSeq.fetch_add(1U, std::memory_order_release);
}

void InGameShowcaseEngine::setActiveCardMode(SyncCardMode mode) {
    const uint8_t prev = m_activeCardMode.exchange(static_cast<uint8_t>(mode), std::memory_order_acq_rel);
    if (prev != static_cast<uint8_t>(mode)) {
        m_cardActivatedMs = millis();
        m_lastCardFrameMs = 0;
        m_dirty = true;
    }
}

void InGameShowcaseEngine::latchSyncMetaIfNeeded() {
    const uint32_t curSeq = m_syncMetaSeq.load(std::memory_order_acquire);
    if ((curSeq & 1U) != 0U || curSeq == m_latchedSyncMetaSeq) {
        return;
    }
    for (int attempt = 0; attempt < 4; ++attempt) {
        uint32_t s1 = m_syncMetaSeq.load(std::memory_order_acquire);
        if ((s1 & 1U) != 0U) continue;
        SyncMetaPayloadPod tmp = m_pendingSyncMeta;
        uint32_t s2 = m_syncMetaSeq.load(std::memory_order_acquire);
        if (s1 == s2) {
            m_activeSyncMeta = tmp;
            m_latchedSyncMetaSeq = s1;
            m_dirty = true;
            return;
        }
    }
}

void InGameShowcaseEngine::renderHallOfFameCard(IDrawingSurface* s) {
    if (!s) return;
    s->clear(0);
    const int16_t w = static_cast<int16_t>(s->width() > 0 ? s->width() : m_width);
    const int16_t h = static_cast<int16_t>(s->height() > 0 ? s->height() : m_height);
    const bool isTate = (h > w);
    const Lang lang = (m_activeSyncMeta.lang[0] != '\0')
        ? I18n::parseLang(m_activeSyncMeta.lang)
        : I18n::getLang();
    const char* titleStr = I18n::getSyncHighScoresTitle(lang);
    const uint32_t elapsed = millis() - m_cardActivatedMs;

    drawTrophyIcon8x8(s, 2, 0, 0xFFE0);
    drawSyncText(s, 12, 0, titleStr, 0xFFE0, w - 14);
    s->drawFastHLine(0, 8, w, 0x3186);

    const uint8_t count = (m_activeSyncMeta.hiscoreCount <= 5U) ? m_activeSyncMeta.hiscoreCount : 5U;
    if (count == 0U) return;

    if (isTate) {
        int16_t y = 11;
        if (m_activeSyncMeta.title[0] != '\0' || m_activeSyncMeta.game[0] != '\0') {
            const char* gName = m_activeSyncMeta.title[0] ? m_activeSyncMeta.title : m_activeSyncMeta.game;
            drawSyncText(s, 2, y, gName, 0x07FF, w - 4);
            y = static_cast<int16_t>(y + 9);
        }
        const uint8_t maxRows = (h >= 128) ? 5U : 3U;
        for (uint8_t i = 0; i < count && i < maxRows; ++i) {
            const auto& e = m_activeSyncMeta.hiscores[i];
            const uint8_t rk = (e.rank > 0U) ? e.rank : static_cast<uint8_t>(i + 1U);
            char rowBuf[24];
            if (w <= 48) {
                snprintf(rowBuf, sizeof(rowBuf), "#%u %s", static_cast<unsigned>(rk), e.tag[0] ? e.tag : "AAA");
                drawSyncText(s, 1, y, rowBuf, rankColor565(rk), w - 2);
                drawSyncText(s, 4, static_cast<int16_t>(y + 8), e.score, 0xFFFF, w - 5);
                y = static_cast<int16_t>(y + 17);
            } else {
                snprintf(rowBuf, sizeof(rowBuf), "#%u %-3s %s", static_cast<unsigned>(rk), e.tag[0] ? e.tag : "AAA", e.score);
                drawSyncText(s, 2, y, rowBuf, rankColor565(rk), w - 4);
                y = static_cast<int16_t>(y + 10);
            }
        }
    } else if (h >= 64) {
        for (uint8_t i = 0; i < count; ++i) {
            const auto& e = m_activeSyncMeta.hiscores[i];
            const uint8_t rk = (e.rank > 0U) ? e.rank : static_cast<uint8_t>(i + 1U);
            const int16_t rowY = static_cast<int16_t>(11 + i * 10);
            char leftBuf[16];
            snprintf(leftBuf, sizeof(leftBuf), "#%u %-3s", static_cast<unsigned>(rk), e.tag[0] ? e.tag : "AAA");
            drawSyncText(s, 4, rowY, leftBuf, rankColor565(rk), 48);
            drawSyncText(s, 56, rowY, e.score, 0xFFFF, w - 80);
        }
        ClockSpriteBank::drawPacman(s, w - 18, 22, static_cast<uint8_t>((elapsed / 120U) & 0x03U), true);
    } else {
        // 32px Yoko: show 2 rows at a time, paging every 4s if > 2 entries
        const uint8_t pageOffset = (count > 2U && ((elapsed / 4000U) & 1U) != 0U) ? 2U : 0U;
        for (uint8_t slot = 0; slot < 2U && (pageOffset + slot) < count; ++slot) {
            const auto& e = m_activeSyncMeta.hiscores[pageOffset + slot];
            const uint8_t rk = (e.rank > 0U) ? e.rank : static_cast<uint8_t>(pageOffset + slot + 1U);
            const int16_t rowY = static_cast<int16_t>(11 + slot * 10);
            char rowBuf[32];
            snprintf(rowBuf, sizeof(rowBuf), "#%u %-3s %s", static_cast<unsigned>(rk), e.tag[0] ? e.tag : "AAA", e.score);
            drawSyncText(s, 2, rowY, rowBuf, (slot == 0U && pageOffset == 0U) ? 0xFFE0 : rankColor565(rk), w - 4);
        }
    }
}

void InGameShowcaseEngine::renderRetroAchievementsCard(IDrawingSurface* s) {
    if (!s) return;
    s->clear(0);
    const int16_t w = static_cast<int16_t>(s->width() > 0 ? s->width() : m_width);
    const int16_t h = static_cast<int16_t>(s->height() > 0 ? s->height() : m_height);
    const bool isTate = (h > w);
    const Lang lang = (m_activeSyncMeta.lang[0] != '\0')
        ? I18n::parseLang(m_activeSyncMeta.lang)
        : I18n::getLang();
    const char* titleStr = I18n::getSyncAchievementTitle(lang);
    const uint32_t elapsed = millis() - m_cardActivatedMs;

    drawTrophyIcon8x8(s, 2, 0, m_activeSyncMeta.ra.hardcore ? 0xFFE0 : 0x07FF);
    drawSyncText(s, 12, 0, titleStr, m_activeSyncMeta.ra.hardcore ? 0xFFE0 : 0x07FF, w - 14);
    s->drawFastHLine(0, 8, w, 0x3186);

    const uint16_t unlocked = m_activeSyncMeta.ra.unlocked;
    const uint16_t total = (m_activeSyncMeta.ra.total > 0U) ? m_activeSyncMeta.ra.total : 1U;
    char statBuf[28];
    snprintf(
        statBuf,
        sizeof(statBuf),
        "%u/%u %uP%s",
        static_cast<unsigned>(unlocked),
        static_cast<unsigned>(m_activeSyncMeta.ra.total),
        static_cast<unsigned>(m_activeSyncMeta.ra.points),
        m_activeSyncMeta.ra.hardcore ? " HC" : ""
    );

    if (isTate) {
        drawSyncText(s, 2, 12, statBuf, 0xFFFF, w - 4);
        const int16_t barW = static_cast<int16_t>(w - 4);
        s->drawRect(2, 22, barW, 5, 0x4208);
        const int16_t fillW = static_cast<int16_t>((static_cast<uint32_t>(unlocked) * static_cast<uint32_t>(barW - 2)) / total);
        if (fillW > 0) {
            s->fillRect(3, 23, std::min<int16_t>(fillW, barW - 2), 3, 0x07E0);
        }
        if (m_activeSyncMeta.ra.recentTitle[0] != '\0') {
            drawSyncScrollingText(s, 2, 32, w - 4, m_activeSyncMeta.ra.recentTitle, 0xFFE0, elapsed);
        }
        ClockSpriteBank::drawPacman(
            s,
            static_cast<int16_t>((w - 13) / 2),
            45,
            static_cast<uint8_t>((elapsed / 120U) & 0x03U),
            true
        );
    } else {
        drawSyncText(s, 2, 11, statBuf, 0xFFFF, w - 4);
        if (w >= 128) {
            const int16_t barX = 82;
            const int16_t barW = static_cast<int16_t>(w - barX - 4);
            if (barW >= 16) {
                s->drawRect(barX, 12, barW, 5, 0x4208);
                const int16_t fillW = static_cast<int16_t>((static_cast<uint32_t>(unlocked) * static_cast<uint32_t>(barW - 2)) / total);
                if (fillW > 0) {
                    s->fillRect(barX + 1, 13, std::min<int16_t>(fillW, barW - 2), 3, 0x07E0);
                }
            }
        }
        if (m_activeSyncMeta.ra.recentTitle[0] != '\0') {
            drawSyncScrollingText(s, 2, 22, w - 4, m_activeSyncMeta.ra.recentTitle, 0xFFE0, elapsed);
        } else if (m_activeSyncMeta.title[0] != '\0') {
            drawSyncText(s, 2, 22, m_activeSyncMeta.title, 0x07FF, w - 4);
        }
    }
}

EngineError InGameShowcaseEngine::initialize(EngineContext* context, const EngineConfig* cfg) {
    (void)cfg;
    if (!context || !context->getSurface()) {
        return EngineError::InitializationFailed;
    }
    m_surface = context->getSurface();
    DisplayGeometry geom = context->getGeometry();
    m_width = geom.width > 0 ? geom.width : 128;
    m_height = geom.height > 0 ? geom.height : 32;
    (void)m_streamPlayer.probeZeroCopyOnCore1(m_surface, m_width, m_height);
    m_dirty = false;
    m_renderedNewFrame = false;
    return EngineError::OK;
}

void InGameShowcaseEngine::activate() {
    (void)m_streamPlayer.refreshZeroCopyFromSurfaceReadOnly(m_surface, m_width, m_height);
    m_displayEngaged.store(true, std::memory_order_release);
    m_lastRenderedSeq = 0;
    m_dirty = true;
    m_renderedNewFrame = false;
}

uint32_t InGameShowcaseEngine::nextFrameDueInMs() const {
    if (!m_displayEngaged.load(std::memory_order_acquire)) {
        return 0xFFFFFFFFU;
    }
    if (m_streamPlayer.isCore1Streaming()) {
        return m_streamPlayer.computeCore1NextFrameDueInMs(millis());
    }
    if (m_activeFramePtr.load(std::memory_order_acquire) != nullptr) {
        const uint32_t fSeq = m_frameSeq.load(std::memory_order_acquire);
        if ((fSeq & 1U) == 0U && fSeq != m_lastRenderedSeq) {
            return 1U;
        }
        return engines::showcase::ShowcaseStreamPlayer::computeSelfPacedWakeupMs(
            m_nextStreamFrameDueMs.load(std::memory_order_relaxed),
            millis()
        );
    }
    if (activeCardMode() != SyncCardMode::None) {
        return 33U;
    }
    return 0xFFFFFFFFU;
}

void InGameShowcaseEngine::refineDynamicRequirements(EngineRequirements& reqs) const {
    reqs.needsNetwork = false;
    reqs.scalesRgb565FrameWithGeometry = false;
    if (!m_streamPlayer.isCore1Streaming() &&
        m_activeFramePtr.load(std::memory_order_acquire) == nullptr &&
        activeCardMode() != SyncCardMode::None) {
        if (m_preserveGifDmaBudget.load(std::memory_order_acquire)) {
            reqs.preferredColorDepth = 0;
            reqs.internalPersistentBytes = 12288;
            reqs.internalContiguousBytes = 8192;
        } else {
            reqs.preferredColorDepth = 8;
            reqs.internalPersistentBytes = 0;
            reqs.internalContiguousBytes = 0;
        }
        return;
    }
    reqs.preferredColorDepth = 8;
    const size_t ringNeeded = (m_streamPlayer.spscRing().capacity() > 0U)
        ? 0U
        : engines::showcase::ShowcaseStreamPlayer::SRAM_SPSC_MIN_RING_BYTES;
    reqs.internalPersistentBytes = ringNeeded;
    reqs.internalContiguousBytes = ringNeeded;
}

void InGameShowcaseEngine::update(EngineContext* context) {
    if (context && context->getSurface()) {
        m_surface = context->getSurface();
    }
    latchSyncMetaIfNeeded();
    if (m_streamPlayer.isCore1Streaming()) {
        if (m_streamPlayer.shouldMarkCore1Dirty(millis())) {
            m_dirty = true;
        }
        return;
    }
    uint32_t seq = m_frameSeq.load(std::memory_order_acquire);
    if ((seq & 1U) == 0U && seq != m_lastRenderedSeq && m_activeFramePtr.load(std::memory_order_acquire) != nullptr) {
        m_dirty = true;
        return;
    }
    if (activeCardMode() != SyncCardMode::None) {
        const uint32_t now = millis();
        if (m_lastCardFrameMs == 0U || (now - m_lastCardFrameMs) >= 33U) {
            m_lastCardFrameMs = (now == 0U) ? 1U : now;
            m_dirty = true;
        }
    }
}

void InGameShowcaseEngine::waitRenderBlitQuiescent() const {
    std::atomic_thread_fence(std::memory_order_seq_cst);
#if defined(ESP32) && !defined(UNIT_TEST)
    uint32_t t0 = millis();
    while ((m_renderBlitSeq.load(std::memory_order_seq_cst) & 1U) != 0U &&
           (millis() - t0) < 50U) {
        vTaskDelay(1);
    }
#endif
}

void InGameShowcaseEngine::render(EngineContext* context) {
    if (!m_dirty) {
        m_renderedNewFrame = false;
        return;
    }
    IDrawingSurface* s = (context && context->getSurface()) ? context->getSurface() : m_surface;
    if (!s) {
        m_renderedNewFrame = false;
        return;
    }

    struct BlitSeqGuard {
        std::atomic<uint32_t>& seq;
        explicit BlitSeqGuard(std::atomic<uint32_t>& sRef) : seq(sRef) {
            seq.fetch_add(1U, std::memory_order_seq_cst);
        }
        ~BlitSeqGuard() {
            seq.fetch_add(1U, std::memory_order_release);
        }
    };

    if (m_streamPlayer.isCore1Streaming()) {
        BlitSeqGuard blitGuard{m_renderBlitSeq};
        const bool drew = m_streamPlayer.renderFrameCore1(s, m_width, m_height);
        m_dirty = false;
        m_renderedNewFrame = drew;
        return;
    }

    const uint32_t seq1 = m_frameSeq.load(std::memory_order_acquire);
    if ((seq1 & 1U) != 0U) {
        m_dirty = false;
        m_renderedNewFrame = false;
        return;
    }

    BlitSeqGuard blitGuard{m_renderBlitSeq};

    const uint32_t seq2 = m_frameSeq.load(std::memory_order_acquire);
    if ((seq2 & 1U) != 0U) {
        m_dirty = false;
        m_renderedNewFrame = false;
        return;
    }
    const uint16_t* ptr = m_activeFramePtr.load(std::memory_order_acquire);
    uint16_t fw = m_frameW.load(std::memory_order_relaxed);
    uint16_t fh = m_frameH.load(std::memory_order_relaxed);

    if (ptr && fw > 0 && fh > 0) {
        if (s->width() != static_cast<int>(fw) || s->height() != static_cast<int>(fh)) {
            s->clear(0);
        }
        s->blit565(ptr, 0, 0, fw, fh);
        m_lastRenderedSeq = seq2;
        m_consumedFrameSeq.store(seq2, std::memory_order_release);
        m_presentedFrames.fetch_add(1U, std::memory_order_relaxed);
        m_dirty = false;
        m_renderedNewFrame = true;
        return;
    }

    const SyncCardMode cardMode = activeCardMode();
    if (cardMode == SyncCardMode::HallOfFame) {
        renderHallOfFameCard(s);
        m_dirty = false;
        m_renderedNewFrame = true;
        return;
    }
    if (cardMode == SyncCardMode::RetroAchievements) {
        renderRetroAchievementsCard(s);
        m_dirty = false;
        m_renderedNewFrame = true;
        return;
    }

    m_dirty = false;
    m_renderedNewFrame = false;
}

void InGameShowcaseEngine::deactivate() {
    // Invariant 15: 100% allocation-free and wait-free on Core 1
    m_displayEngaged.store(false, std::memory_order_release);
    m_nextStreamFrameDueMs.store(0U, std::memory_order_relaxed);
    m_dirty = false;
    m_renderedNewFrame = false;
}

void InGameShowcaseEngine::pause() {
    m_displayEngaged.store(false, std::memory_order_release);
    m_renderedNewFrame = false;
}

void InGameShowcaseEngine::resume() {
    (void)m_streamPlayer.refreshZeroCopyFromSurfaceReadOnly(m_surface, m_width, m_height);
    m_displayEngaged.store(true, std::memory_order_release);
    m_lastRenderedSeq = 0;
    m_dirty = true;
    m_renderedNewFrame = false;
}

void InGameShowcaseEngine::onDisplayGeometryChanged(const DisplayGeometry& geometry) {
    m_width = geometry.width > 0 ? geometry.width : 128;
    m_height = geometry.height > 0 ? geometry.height : 32;
    m_streamPlayer.onGeometryChanged(geometry.rotation);
    (void)m_streamPlayer.refreshZeroCopyFromSurfaceReadOnly(m_surface, m_width, m_height);
    m_lastRenderedSeq = 0;
    m_dirty = true;
}

// ============================================================================
// FrontendSyncEngine
// ============================================================================

FrontendSyncEngine* FrontendSyncEngine::instance = nullptr;

FrontendSyncEngine::FrontendSyncEngine(
    const MqttConfig& cfg,
    GifEngine* gifEngine,
    MessageEngine* messageEngine,
    InGameShowcaseEngine* inGameEngine,
    SyncCelebrationEngine* celebrationEngine
)
    : mqttConfig(cfg),
      gif(gifEngine),
      message(messageEngine),
      m_inGameEngine(inGameEngine),
      m_celebrationEngine(celebrationEngine) {
    instance = this;
    lastReconnectAttempt = 0;
    syncWorkerConfigSlot();
}

FrontendSyncEngine::~FrontendSyncEngine() {
    stop();
    freeMqttBuffer();
    if (instance == this) {
        instance = nullptr;
    }
}

void FrontendSyncEngine::syncWorkerConfigSlot() {
    m_cfgSeq.fetch_add(1, std::memory_order_acq_rel);
    copySafeCStr(m_workerCfg.showcaseUrl, sizeof(m_workerCfg.showcaseUrl), showcaseConfig.server_url.c_str());
    copySafeCStr(m_workerCfg.localBroker, sizeof(m_workerCfg.localBroker), mqttConfig.broker.c_str());
    copySafeCStr(
        m_workerCfg.deviceName,
        sizeof(m_workerCfg.deviceName),
        mqttConfig.deviceName.length() > 0 ? mqttConfig.deviceName.c_str() : "ArcadeMatrix"
    );
    copySafeCStr(m_workerCfg.mqttUser, sizeof(m_workerCfg.mqttUser), mqttConfig.user.c_str());
    copySafeCStr(m_workerCfg.mqttPass, sizeof(m_workerCfg.mqttPass), mqttConfig.pass.c_str());
    copySafeCStr(m_workerCfg.lang, sizeof(m_workerCfg.lang), m_systemLang.length() > 0 ? m_systemLang.c_str() : "en");
    copySafeCStr(m_workerCfg.cycleMode, sizeof(m_workerCfg.cycleMode), mqttConfig.ingame_cycle_mode.c_str());
    copySafeCStr(m_workerCfg.cardStyleSource, sizeof(m_workerCfg.cardStyleSource), mqttConfig.card_style_source.c_str());
    copySafeCStr(m_workerCfg.cardLayout, sizeof(m_workerCfg.cardLayout), mqttConfig.card_layout.c_str());
    copySafeCStr(m_workerCfg.cardTheme, sizeof(m_workerCfg.cardTheme), mqttConfig.card_theme.c_str());
    copySafeCStr(m_workerCfg.textScrollSpeed, sizeof(m_workerCfg.textScrollSpeed), mqttConfig.text_scroll_speed.c_str());
    copySafeCStr(m_workerCfg.videoMode, sizeof(m_workerCfg.videoMode), mqttConfig.video_mode.c_str());
    copySafeCStr(m_workerCfg.colorBoost, sizeof(m_workerCfg.colorBoost), mqttConfig.color_boost.c_str());
    m_workerCfg.localPort = (mqttConfig.port > 0 && mqttConfig.port <= 65535) ? static_cast<uint16_t>(mqttConfig.port) : 1883;
    m_workerCfg.panelW = (m_panelW >= 32) ? m_panelW : 128;
    m_workerCfg.panelH = (m_panelH >= 16) ? m_panelH : 32;
    m_workerCfg.marqueeIntervalSec = static_cast<uint16_t>(constrain(mqttConfig.ingame_marquee_interval_sec, 5, 600));
    m_workerCfg.snapshotPanoramaCount = static_cast<uint8_t>(constrain(mqttConfig.snapshot_panorama_count, 0, 5));
    m_workerCfg.videoMaxDurationS = static_cast<uint8_t>(constrain(mqttConfig.video_max_duration_s, 2, 120));
    m_workerCfg.videoFps = static_cast<uint8_t>(constrain(mqttConfig.video_fps, 6, 60));
    m_workerCfg.mqttEnabled = mqttConfig.enabled;
    m_workerCfg.showcaseEnabled = showcaseConfig.enabled;
    m_workerCfg.useShowcaseBroker = mqttConfig.use_showcase_broker;
    m_workerCfg.ingameShowcaseEnabled = mqttConfig.ingame_showcase_enabled;
    m_workerCfg.ingameSaveToSd = mqttConfig.ingame_save_to_sd;
    m_workerCfg.ingameOverrideExisting = mqttConfig.ingame_override_existing;
    m_workerCfg.includeCardIntro = mqttConfig.include_card_intro;
    m_workerCfg.showPoster = mqttConfig.show_poster;
    m_workerCfg.showSynopsis = mqttConfig.show_synopsis;
    m_workerCfg.jacketPanorama = mqttConfig.jacket_panorama;
    m_workerCfg.marqueePanorama = mqttConfig.marquee_panorama;
    m_workerCfg.showVideo = mqttConfig.show_video;
    m_cfgSeq.fetch_add(1, std::memory_order_release);
    m_cfgGen.fetch_add(1, std::memory_order_acq_rel);
}

void FrontendSyncEngine::updateRuntimeConfig(
    const MqttConfig& mqttCfg,
    const ShowcaseConfig& showcaseCfg,
    const String& systemLang,
    uint16_t panelW,
    uint16_t panelH
) {
    const char* effLangCStr = (systemLang.length() > 0) ? systemLang.c_str() : "en";
    const uint16_t effW = (panelW > 0U) ? panelW : 128U;
    const uint16_t effH = (panelH > 0U) ? panelH : 32U;

    const bool brokerCfgChanged =
        (mqttCfg.enabled != mqttConfig.enabled) ||
        (mqttCfg.use_showcase_broker != mqttConfig.use_showcase_broker) ||
        (showcaseCfg.enabled != showcaseConfig.enabled) ||
        (showcaseCfg.server_url != showcaseConfig.server_url);

    const bool anyChanged =
        brokerCfgChanged ||
        (mqttCfg.broker != mqttConfig.broker) ||
        (mqttCfg.port != mqttConfig.port) ||
        (mqttCfg.user != mqttConfig.user) ||
        (mqttCfg.pass != mqttConfig.pass) ||
        (mqttCfg.deviceName != mqttConfig.deviceName) ||
        (mqttCfg.allow_overlay != mqttConfig.allow_overlay) ||
        (mqttCfg.ingame_showcase_enabled != mqttConfig.ingame_showcase_enabled) ||
        (mqttCfg.ingame_save_to_sd != mqttConfig.ingame_save_to_sd) ||
        (mqttCfg.ingame_override_existing != mqttConfig.ingame_override_existing) ||
        (mqttCfg.ingame_cycle_mode != mqttConfig.ingame_cycle_mode) ||
        (mqttCfg.ingame_marquee_interval_sec != mqttConfig.ingame_marquee_interval_sec) ||
        (mqttCfg.card_style_source != mqttConfig.card_style_source) ||
        (mqttCfg.include_card_intro != mqttConfig.include_card_intro) ||
        (mqttCfg.card_layout != mqttConfig.card_layout) ||
        (mqttCfg.card_theme != mqttConfig.card_theme) ||
        (mqttCfg.show_poster != mqttConfig.show_poster) ||
        (mqttCfg.show_synopsis != mqttConfig.show_synopsis) ||
        (mqttCfg.text_scroll_speed != mqttConfig.text_scroll_speed) ||
        (mqttCfg.jacket_panorama != mqttConfig.jacket_panorama) ||
        (mqttCfg.marquee_panorama != mqttConfig.marquee_panorama) ||
        (mqttCfg.snapshot_panorama_count != mqttConfig.snapshot_panorama_count) ||
        (mqttCfg.show_video != mqttConfig.show_video) ||
        (mqttCfg.video_max_duration_s != mqttConfig.video_max_duration_s) ||
        (mqttCfg.video_fps != mqttConfig.video_fps) ||
        (mqttCfg.video_mode != mqttConfig.video_mode) ||
        (mqttCfg.color_boost != mqttConfig.color_boost) ||
        (mqttCfg.sync_show_hiscores != mqttConfig.sync_show_hiscores) ||
        (mqttCfg.sync_show_ra != mqttConfig.sync_show_ra) ||
        (mqttCfg.sync_celebrate_events != mqttConfig.sync_celebrate_events) ||
        (mqttCfg.sync_card_duration_sec != mqttConfig.sync_card_duration_sec) ||
        (mqttCfg.ra_web_api_key != mqttConfig.ra_web_api_key) ||
        (showcaseCfg.transport_mode != showcaseConfig.transport_mode) ||
        (showcaseCfg.use_showcase_broker != showcaseConfig.use_showcase_broker) ||
        (showcaseCfg.mqtt_broker_source != showcaseConfig.mqtt_broker_source) ||
        (showcaseCfg.mqtt_custom_url != showcaseConfig.mqtt_custom_url) ||
        (m_systemLang != effLangCStr) ||
        (m_panelW != effW) ||
        (m_panelH != effH);

    if (!anyChanged) {
        return;
    }

    const bool showcaseRenderCfgChanged =
        (mqttCfg.ingame_showcase_enabled && !mqttConfig.ingame_showcase_enabled) ||
        (showcaseCfg.enabled && !showcaseConfig.enabled) ||
        (showcaseCfg.server_url != showcaseConfig.server_url) ||
        (mqttCfg.ingame_save_to_sd != mqttConfig.ingame_save_to_sd) ||
        (mqttCfg.ingame_override_existing != mqttConfig.ingame_override_existing) ||
        (mqttCfg.card_style_source != mqttConfig.card_style_source) ||
        (mqttCfg.include_card_intro != mqttConfig.include_card_intro) ||
        (mqttCfg.card_layout != mqttConfig.card_layout) ||
        (mqttCfg.card_theme != mqttConfig.card_theme) ||
        (mqttCfg.show_poster != mqttConfig.show_poster) ||
        (mqttCfg.show_synopsis != mqttConfig.show_synopsis) ||
        (mqttCfg.text_scroll_speed != mqttConfig.text_scroll_speed) ||
        (mqttCfg.jacket_panorama != mqttConfig.jacket_panorama) ||
        (mqttCfg.marquee_panorama != mqttConfig.marquee_panorama) ||
        (mqttCfg.snapshot_panorama_count != mqttConfig.snapshot_panorama_count) ||
        (mqttCfg.show_video != mqttConfig.show_video) ||
        (mqttCfg.video_max_duration_s != mqttConfig.video_max_duration_s) ||
        (mqttCfg.video_fps != mqttConfig.video_fps) ||
        (mqttCfg.video_mode != mqttConfig.video_mode) ||
        (mqttCfg.color_boost != mqttConfig.color_boost) ||
        (m_systemLang != effLangCStr) ||
        (m_panelW != effW) ||
        (m_panelH != effH);

    mqttConfig = mqttCfg;
    showcaseConfig = showcaseCfg;
    m_systemLang = effLangCStr;
    m_panelW = effW;
    m_panelH = effH;
    syncWorkerConfigSlot();

    if (brokerCfgChanged && mqttConfig.enabled) {
        if (showcaseConfig.enabled && mqttConfig.use_showcase_broker) {
            if (internalBroker) {
                internalBroker->stop();
                delete internalBroker;
                internalBroker = nullptr;
                LOGI("RetroFrontend", "Stopped embedded PicoMQTT broker (probing Showcase MQTT broker...)");
            }
            m_transportConfigured = false;
            m_beginMs = millis();
            writeSharedBrokerState(false, mqttConfig.broker.c_str(), static_cast<uint16_t>(mqttConfig.port), false);

            bool adoptedCached = false;
            if (showcaseConfig.server_url.length() >= 8) {
                char cachedUrl[112] = "";
                char cachedHost[64] = "";
                uint16_t cachedPort = 8890;
                bool cachedOnline = false;
                if (net::ShowcaseDiscovery::peekCachedUrlStatus(
                        showcaseConfig.server_url.c_str(),
                        cachedUrl,
                        sizeof(cachedUrl),
                        cachedHost,
                        sizeof(cachedHost),
                        cachedPort,
                        cachedOnline,
                        nullptr,
                        0) &&
                    cachedOnline && !net::ShowcaseDiscovery::isAutoDiscoverableHost(cachedHost)) {
                    writeSharedBrokerState(true, cachedHost, 1883, true);
                    applyBrokerTransport(true, cachedHost, 1883);
                    adoptedCached = true;
                }
            }
            if (!adoptedCached) {
                net::ShowcaseDiscovery::invalidateCache();
            }
            m_workerWakeLatch.store(true, std::memory_order_release);
            ensureShowcaseWorkerRunning();
        } else if (mqttConfig.use_showcase_broker && !showcaseConfig.enabled) {
            LOGW("RetroFrontend", "Share Showcase MQTT Broker is enabled, but DMD Media Showcase server is disabled in settings — keeping local/configured MQTT broker.");
        }
    }

    if (!mqttConfig.ingame_showcase_enabled || (!showcaseConfig.enabled && m_remoteSyncDispatched)) {
        cancelInGameShowcaseSession();
    }
    if (!mqttConfig.ingame_showcase_enabled) {
        m_pendingConfigShowcaseReload.store(false, std::memory_order_release);
        resetOfflineShowcaseCycle(isGamePlaying);
    } else if (showcaseRenderCfgChanged &&
               mqttConfig.enabled &&
               isGamePlaying &&
               m_isInLaunchedGame &&
               m_activeBannerFallback[0] != '\0') {
        bool deferForWebUi = false;
#if defined(ESP32) && !defined(UNIT_TEST)
        if (!syncHasPsram()) {
            deferForWebUi = WebUiSyncEngine::isRequested() ||
                            WebUiSyncEngine::isReadyForServing() ||
                            NetworkBudget::isOtaUpdateActive();
        }
#endif
        cancelInGameShowcaseSession(/*allowWorkerSpawn=*/!deferForWebUi);
        resetOfflineShowcaseCycle(!deferForWebUi);
        if (deferForWebUi) {
            m_pendingConfigShowcaseReload.store(true, std::memory_order_release);
        } else {
            m_pendingConfigShowcaseReload.store(false, std::memory_order_release);
            ++currentRequestId;
            if (currentRequestId == 0U) {
                currentRequestId = 1U;
            }
            m_activeArtReqId.store(currentRequestId, std::memory_order_seq_cst);
            const String secFolder = getSecondaryPixelcadeFolder(String(m_activeCleanSystem));
            const char* artStem = (m_activeLocalStem[0] != '\0') ? m_activeLocalStem : m_activeBannerFallback;
            scheduleOrDispatchArtJob(
                m_activePrimaryFolder,
                secFolder.c_str(),
                m_activeBannerFallback,
                m_activeBannerTitle,
                artStem,
                currentRequestId,
                0U,
                false,
                /*immediate=*/true,
                m_activeCleanSystem,
                /*probeOfflineShowcase=*/true,
                /*skipArtLookup=*/true
            );
        }
    }
    if (!mqttConfig.sync_show_hiscores && !mqttConfig.sync_show_ra) {
        resetSyncCardCycle();
    } else if (m_hasSessionSyncMeta && m_inGameEngine) {
        m_sessionSyncMeta.showHiscores = mqttConfig.sync_show_hiscores ? 1U : 0U;
        m_sessionSyncMeta.showRa = mqttConfig.sync_show_ra ? 1U : 0U;
        m_sessionSyncMeta.cardDurationSec = static_cast<uint8_t>(constrain(mqttConfig.sync_card_duration_sec, 5, 20));
        copySafeCStr(m_sessionSyncMeta.lang, sizeof(m_sessionSyncMeta.lang), m_systemLang.c_str());
        m_inGameEngine->publishSyncMeta(m_sessionSyncMeta);
    }
}

void FrontendSyncEngine::getResolvedBrokerTarget(
    String& outHost,
    uint16_t& outPort,
    String& outSource,
    bool& outShowcaseActive
) {
    bool fromShowcase = false;
    char brokerHost[96] = "";
    uint16_t brokerPort = 1883;
    bool probedOnce = false;
    readSharedBrokerState(fromShowcase, brokerHost, sizeof(brokerHost), brokerPort, probedOnce);

    ConfigSnapshotGuard guard = config.acquireSnapshot();
    const auto& snap = guard.get();

    if (fromShowcase && snap.showcase.enabled && snap.mqtt.use_showcase_broker && brokerHost[0] != '\0') {
        outHost = String(brokerHost);
        outPort = brokerPort > 0 ? brokerPort : 1883;
        outSource = "showcase";
        outShowcaseActive = true;
        return;
    }

    uint16_t cfgPort = (snap.mqtt.port > 0 && snap.mqtt.port <= 65535)
        ? static_cast<uint16_t>(snap.mqtt.port)
        : 1883;
    if (!isLoopbackOrEmptyHost(snap.mqtt.broker.c_str())) {
        outHost = snap.mqtt.broker;
        outPort = cfgPort;
        outSource = "external";
        outShowcaseActive = false;
        return;
    }

    outHost = "";
    outPort = cfgPort;
    outSource = "local";
    outShowcaseActive = false;
}

namespace {
bool extractShowcaseHealthBrokerDoc(
    const JsonDocument& doc,
    const char* fallbackHost,
    String& outHost,
    uint16_t& outPort
) {
    const char* status = doc["status"] | "";
    if (strcmp(status, "ok") != 0 && !doc.containsKey("mqtt_port") && !doc.containsKey("mqtt")) {
        return false;
    }

    const char* rawHost = doc["mqtt_host"] | "";
    if (rawHost[0] == '\0' && doc["mqtt"].is<JsonObjectConst>()) {
        rawHost = doc["mqtt"]["broker_host"] | "";
    }

    int rawPort = doc["mqtt_port"] | 0;
    if (rawPort <= 0 && doc["mqtt"].is<JsonObjectConst>()) {
        rawPort = doc["mqtt"]["broker_port"] | 0;
    }
    outPort = (rawPort > 0 && rawPort <= 65535) ? static_cast<uint16_t>(rawPort) : 1883;

    char hostBuf[96] = "";
    if (!isLoopbackOrEmptyHost(rawHost)) {
        copySafeCStr(hostBuf, sizeof(hostBuf), rawHost);
        if (!net::ShowcaseDiscovery::resolveHostInPlace(hostBuf, sizeof(hostBuf), 8890)) {
            return false;
        }
    } else if (fallbackHost && !isLoopbackOrEmptyHost(fallbackHost)) {
        copySafeCStr(hostBuf, sizeof(hostBuf), fallbackHost);
        if (!net::ShowcaseDiscovery::resolveHostInPlace(hostBuf, sizeof(hostBuf), 8890)) {
            return false;
        }
    } else {
        return false;
    }

    outHost = String(hostBuf);
    return outHost.length() > 0;
}

void buildShowcaseHealthJsonFilter(JsonDocument& filter) {
    filter["status"] = true;
    filter["mqtt_mode"] = true;
    filter["mqtt_host"] = true;
    filter["mqtt_port"] = true;
    filter["mqtt"]["mode"] = true;
    filter["mqtt"]["broker_host"] = true;
    filter["mqtt"]["broker_port"] = true;
}
} // namespace

bool FrontendSyncEngine::parseShowcaseHealthBroker(
    const char* healthJson,
    const char* fallbackHost,
    String& outHost,
    uint16_t& outPort
) {
    if (!healthJson || healthJson[0] == '\0') return false;
    StaticJsonDocument<512> filter;
    buildShowcaseHealthJsonFilter(filter);

    StaticJsonDocument<768> doc;
    DeserializationError err = deserializeJson(doc, healthJson, DeserializationOption::Filter(filter));
    if (err) return false;
    return extractShowcaseHealthBrokerDoc(doc, fallbackHost, outHost, outPort);
}

bool FrontendSyncEngine::parseShowcaseHealthBrokerStream(
    Stream& healthStream,
    const char* fallbackHost,
    String& outHost,
    uint16_t& outPort
) {
    StaticJsonDocument<512> filter;
    buildShowcaseHealthJsonFilter(filter);

    StaticJsonDocument<768> doc;
    DeserializationError err = deserializeJson(doc, healthStream, DeserializationOption::Filter(filter));
    if (err) return false;
    return extractShowcaseHealthBrokerDoc(doc, fallbackHost, outHost, outPort);
}

String FrontendSyncEngine::buildShowcaseQueueRequestJson(
    const MqttConfig& mqttCfg,
    const String& systemId,
    const String& gameQuery,
    uint16_t width,
    uint16_t height,
    const String& lang,
    const String& fallbackQuery,
    const char* ifNoneMatchSig
) {
    StaticJsonDocument<1024> doc;
    doc["domain"] = "games";
    JsonArray sysArr = doc.createNestedArray("systems");
    String cleanSys = systemId;
    cleanSys.trim();
    if (cleanSys.length() > 0) {
        sysArr.add(cleanSys);
    }
    String trimmedGame = gameQuery;
    trimmedGame.trim();
    doc["query"] = trimmedGame;
    String trimmedFallback = fallbackQuery;
    trimmedFallback.trim();
    if (trimmedFallback.length() > 0 && !trimmedFallback.equalsIgnoreCase(trimmedGame)) {
        doc["fallback_query"] = trimmedFallback;
    }
    if (ifNoneMatchSig && ifNoneMatchSig[0] != '\0') {
        doc["if_none_match_sig"] = ifNoneMatchSig;
    }
    doc["mode"] = "play_now";
    doc["mark_seen"] = false;
    doc["async_prepare"] = true;
    doc["render_card_in_stream"] = true;
    doc["width"] = (width >= 32) ? width : 128;
    doc["height"] = (height >= 16) ? height : 32;
    doc["lang"] = (lang.length() > 0) ? lang : "en";

    if (mqttCfg.card_style_source.equalsIgnoreCase("custom")) {
        doc["include_card_intro"] = mqttCfg.include_card_intro;
        doc["card_layout"] = mqttCfg.card_layout.length() > 0 ? mqttCfg.card_layout : "classic_split";
        doc["card_theme"] = mqttCfg.card_theme.length() > 0 ? mqttCfg.card_theme : "tinted";
        doc["include_poster"] = mqttCfg.show_poster;
        doc["include_synopsis"] = mqttCfg.show_synopsis;
        doc["text_scroll_speed"] = mqttCfg.text_scroll_speed.length() > 0 ? mqttCfg.text_scroll_speed : "4";
        doc["jacket_panorama"] = mqttCfg.jacket_panorama;
        doc["marquee_panorama"] = mqttCfg.marquee_panorama;
        doc["snapshot_panorama_count"] = constrain(mqttCfg.snapshot_panorama_count, 0, 5);
        doc["include_video"] = mqttCfg.show_video;
        doc["video_max_duration_s"] = constrain(mqttCfg.video_max_duration_s, 2, 120);
        doc["video_fps"] = constrain(mqttCfg.video_fps, 6, 60);
        doc["video_mode"] = mqttCfg.video_mode.length() > 0 ? mqttCfg.video_mode : "auto_action";
        doc["color_boost"] = mqttCfg.color_boost.length() > 0 ? mqttCfg.color_boost : "auto";
    }

    String out;
    serializeJson(doc, out);
    return out;
}

bool FrontendSyncEngine::ensureMqttBufferAllocated() {
    if (m_mqttPayloadBuf != nullptr && m_mqttPayloadCap > 0U) {
        m_mqttParser.attachBuffer(m_mqttPayloadBuf, m_mqttPayloadCap);
        return true;
    }
    const bool hasPsram = syncHasPsram();
    const size_t cap = hasPsram ? 1536U : 768U;
    char* buf = nullptr;
#if defined(ESP32) && !defined(UNIT_TEST)
    if (hasPsram) {
        buf = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!buf) {
        buf = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_8BIT));
    }
#else
    buf = static_cast<char*>(malloc(cap));
#endif
    if (!buf) {
        m_mqttPayloadCap = 0U;
        return false;
    }
    buf[0] = '\0';
    m_mqttPayloadBuf = buf;
    m_mqttPayloadCap = cap;
    m_mqttParser.attachBuffer(m_mqttPayloadBuf, m_mqttPayloadCap);
    return true;
}

void FrontendSyncEngine::freeMqttBuffer() {
    m_mqttParser.attachBuffer(nullptr, 0U);
    if (m_mqttPayloadBuf) {
        free(m_mqttPayloadBuf);
        m_mqttPayloadBuf = nullptr;
    }
    m_mqttPayloadCap = 0U;
}

void FrontendSyncEngine::stopReconnectTask() {
    stopReconnectRequested.store(true, std::memory_order_release);
    m_reconnectWantActive.store(false, std::memory_order_release);
    if (reconnectTaskHandle || !reconnectTaskExited.load(std::memory_order_acquire)) {
        for (int i = 0; i < 120 && !reconnectTaskExited.load(std::memory_order_acquire); ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        reconnectTaskHandle = nullptr;
    }
    isReconnecting.store(false, std::memory_order_release);
}

namespace {
// Hardened PicoMQTT::Server subclass (0 bytes extra RAM):
// 1. Enforces MQTT v3.1.1 §3.1.4 session takeover: when a console daemon reconnects with the same
//    ClientId after a half-open Wi-Fi drop or reboot, immediately evicts its stale socket via
//    `clients.erase()` (~NetworkClientSocketHandle -> ::close(fd) in O(1), avoiding `it->disconnect()`
//    which would attempt a blocking NetworkClient::write() of a server-side DISCONNECT packet).
// 2. Caps concurrent embedded clients to 4 (PicoMQTT v0.3.8's Client copy-ctor resets keep_alive_millis
//    to 0, which could otherwise retain half-open sockets indefinitely and exhaust ESP32 LwIP sockets).
class EmbeddedMqttBroker final : public PicoMQTT::Server {
public:
    using PicoMQTT::Server::Server;
    static constexpr size_t MAX_EMBEDDED_CLIENTS = 4;

protected:
    void on_connected(const char* clientId) override {
        if (clients.size() > 1) {
            auto newest = std::prev(clients.end());
            if (clientId && clientId[0] != '\0' && strcmp(clientId, "<unknown>") != 0) {
                for (auto it = clients.begin(); it != newest;) {
                    if (strcmp(it->get_client_id(), clientId) == 0) {
                        LOGW("RetroFrontend", "Evicting stale MQTT session for ClientId '%s'", clientId);
                        it = clients.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            while (clients.size() > MAX_EMBEDDED_CLIENTS) {
                auto oldest = clients.begin();
                if (oldest == newest) {
                    break;
                }
                LOGW("RetroFrontend", "Evicting oldest MQTT client '%s' (cap=%u)",
                     oldest->get_client_id(), (unsigned)MAX_EMBEDDED_CLIENTS);
                clients.erase(oldest);
            }
        }
        LOGI("RetroFrontend", "Embedded MQTT client connected: id='%s' (active=%u)",
             clientId ? clientId : "", (unsigned)clients.size());
    }

    void on_disconnected(const char* clientId) override {
        LOGI("RetroFrontend", "Embedded MQTT client disconnected: id='%s'", clientId ? clientId : "");
    }
};
} // namespace

void FrontendSyncEngine::applyBrokerTransport(bool fromShowcase, const char* host, uint16_t port) {
    stopReconnectTask();
    m_mqttSock.closeAbort();
    m_mqttParser.reset();
    m_mqttPingOutstanding = false;
    m_hasEarlyRx = false;
    m_earlyRxTopic = String();
    m_earlyRxPayload = String();
    m_externalMqttConnected.store(false, std::memory_order_release);

    m_transportConfigured = true;
    m_activeFromShowcase = fromShowcase;
    m_wasExternalConnected = false;
    copySafeCStr(m_activeBrokerHost, sizeof(m_activeBrokerHost), host);
    m_activeBrokerPort = (port > 0) ? port : 1883;
    lastReconnectAttempt = 0;

    const bool localCfgBroker = isLoopbackOrEmptyHost(mqttConfig.broker.c_str());

    if (fromShowcase && m_activeBrokerHost[0] != '\0') {
        if (internalBroker) {
            internalBroker->stop();
            delete internalBroker;
            internalBroker = nullptr;
            LOGI("RetroFrontend", "Stopped embedded PicoMQTT broker (using Showcase MQTT broker %s:%u)",
                 m_activeBrokerHost, m_activeBrokerPort);
        } else {
            LOGI("RetroFrontend", "Using Showcase MQTT broker at %s:%u",
                 m_activeBrokerHost, m_activeBrokerPort);
        }
        (void)ensureMqttBufferAllocated();
        return;
    }

    if (localCfgBroker) {
        freeMqttBuffer();
        if (!internalBroker) {
            LOGI("RetroFrontend", "Starting embedded PicoMQTT Broker on port %d...", mqttConfig.port);
            internalBroker = new EmbeddedMqttBroker(mqttConfig.port, 5, 1);
            internalBroker->subscribe(MQTT_TOPIC_WILDCARD, [this](const char* topic, const char* payload) {
                this->handleMessage(String(topic), String(payload));
            });
            internalBroker->begin();
            LOGI("RetroFrontend", "Embedded MQTT Broker started successfully.");
        }
    } else {
        if (internalBroker) {
            internalBroker->stop();
            delete internalBroker;
            internalBroker = nullptr;
        }
        LOGI("RetroFrontend", "Configuring external MQTT Client connecting to %s:%u", m_activeBrokerHost, m_activeBrokerPort);
        (void)ensureMqttBufferAllocated();
    }
}

void FrontendSyncEngine::closePreopenedArtFile() {
    SdLockGuard guard(pdMS_TO_TICKS(500));
    if (guard) {
        if (m_preopenedArtFile) {
            m_preopenedArtFile.close();
        }
        m_preopenedArtReqId.store(0U, std::memory_order_release);
    }
}

bool FrontendSyncEngine::isNonPsram8BitLockReadyForWorker(bool advanceTick) {
#if defined(ESP32) && !defined(UNIT_TEST)
    if (syncHasPsram()) {
        return true;
    }
    if (NetworkBudget::isOtaUpdateActive() ||
        WebUiSyncEngine::isRequested() ||
        WebUiSyncEngine::isReadyForServing()) {
        m_workerDeferTicks = 0U;
        return false;
    }
    const bool msgActive = (message != nullptr && message->isActive());
    const bool gifActive = (gif != nullptr && gif->isActive());
    const bool inGameActive = wantsInGameShowcaseDisplay() ||
                              (m_inGameEngine != nullptr && m_inGameEngine->isDisplayEngaged());
    if (!msgActive && !gifActive && !inGameActive) {
        m_workerDeferTicks = 0U;
        return false;
    }
    const bool waitingPresenterCommit =
        (msgActive && message->hasPendingPipelineReeval()) ||
        (gifActive && gif->isShowingStaticPng() && gif->hasPendingPipelineReeval());
    if (!waitingPresenterCommit) {
        m_workerDeferTicks = 0U;
        return true;
    }
    if (advanceTick) {
        if (m_workerDeferTicks < 6U) {
            ++m_workerDeferTicks;
            return false;
        }
        m_workerDeferTicks = 0U;
        return true;
    }
    return false;
#else
    (void)advanceTick;
    return true;
#endif
}

void FrontendSyncEngine::ensureShowcaseWorkerRunning() {
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!m_workerExited.load(std::memory_order_acquire)) {
        return;
    }
    if (!isNonPsram8BitLockReadyForWorker()) {
        m_workerWakeLatch.store(true, std::memory_order_seq_cst);
        return;
    }
    bool expectedExited = true;
    if (!m_workerExited.compare_exchange_strong(expectedExited, false, std::memory_order_seq_cst)) {
        return;
    }
    const bool hasPsram = syncHasPsram();
    // Live HTTPS Pixelcade downloads run only on PSRAM boards (16 KB stack); non-PSRAM esp32dev uses 8 KB (required for game-launch queue + SD stream call chain).
    const uint32_t stackBytes = hasPsram ? 16384U : 8192U;
    m_workerStopRequested.store(false, std::memory_order_release);
    if (xTaskCreatePinnedToCore(showcaseWorkerTaskFunc, "SyncShowcaseWkr", stackBytes, this, 2, &m_showcaseWorkerHandle, 0) != pdPASS) {
        m_showcaseWorkerHandle = nullptr;
        m_workerExited.store(true, std::memory_order_seq_cst);
    }
#endif
}

void FrontendSyncEngine::begin() {
    stop();
    if (!mqttConfig.enabled) return;

    evictHostRotationBeforeSync();

    hasReceivedAnyEvent = false;
    hasPendingEvent = false;
    pendingEventTime = 0;
    m_pendingBatchStartMs = 0;
    m_hasPendingNetArt = false;
    m_pendingNetArtDueMs = 0;
    m_pendingNetArtJob = ArtDownloadJobSlot{};
    closePreopenedArtFile();
    isGamePlaying = false;
    m_isInLaunchedGame = false;
    waitingDisplayed = false;
    m_transportConfigured = false;
    m_activeFromShowcase = false;
    m_wasExternalConnected = false;
    m_activeBrokerHost[0] = '\0';
    m_activeMarqueePath[0] = '\0';
    m_activeBannerTitle[0] = '\0';
    m_activeBannerFallback[0] = '\0';
    m_bannerDeferral.reset();
    m_presenterRecovery.reset();
    m_pendingCardsAfterShowcase.store(false, std::memory_order_release);
    m_pendingConfigShowcaseReload.store(false, std::memory_order_release);
    m_workerDeferTicks = 0U;
    m_webUiYieldedJobToken.store(0U, std::memory_order_release);
    m_webUiResumeRetryAtMs = 0U;
    m_wasShowingInGame = false;
    m_remoteSyncDispatched = false;
    lastReconnectAttempt = 0;
    m_lastBrokerCacheCheckMs = 0;
    m_beginMs = millis();

    m_activeArtReqId.store(0U, std::memory_order_release);
    m_artNetBusy.store(false, std::memory_order_release);
    m_artResultPending.store(false, std::memory_order_release);
    m_artJobSeq.fetch_add(1U, std::memory_order_acq_rel);
    m_artJobSlot = ArtDownloadJobSlot{};
    m_artJobSeq.fetch_add(1U, std::memory_order_release);

    {
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        const auto& snap = guard.get();
        showcaseConfig = snap.showcase;
        m_systemLang = snap.system.lang.length() > 0 ? snap.system.lang : "en";
        if (m_inGameEngine) {
            m_panelW = m_inGameEngine->surfaceWidth();
            m_panelH = m_inGameEngine->surfaceHeight();
        }
    }
    syncWorkerConfigSlot();
    writeSharedBrokerState(false, mqttConfig.broker.c_str(), static_cast<uint16_t>(mqttConfig.port), false);

    // Core 0 worker exclusively loads and owns `systemMappings` lazily on PSRAM boards (zero cross-core String race).
#if AM_CAP_PSRAM_FEATURES
    systemMappings.clear();
#endif
    m_mappingsLoaded = false;

    const bool hasPsram = syncHasPsram();
    const bool wantShowcaseBroker = (showcaseConfig.enabled && mqttConfig.use_showcase_broker);
    if (mqttConfig.use_showcase_broker && !showcaseConfig.enabled) {
        LOGW("RetroFrontend", "Share Showcase MQTT Broker is enabled, but DMD Media Showcase server is disabled in settings — using local/configured MQTT broker.");
    }
    bool adoptedCachedBroker = false;
    if (wantShowcaseBroker && showcaseConfig.server_url.length() >= 8) {
        char cachedUrl[112] = "";
        char cachedHost[64] = "";
        uint16_t cachedPort = 8890;
        bool cachedOnline = false;
        if (net::ShowcaseDiscovery::peekCachedUrlStatus(
                showcaseConfig.server_url.c_str(),
                cachedUrl,
                sizeof(cachedUrl),
                cachedHost,
                sizeof(cachedHost),
                cachedPort,
                cachedOnline,
                nullptr,
                0) &&
            cachedOnline && !net::ShowcaseDiscovery::isAutoDiscoverableHost(cachedHost)) {
            writeSharedBrokerState(true, cachedHost, 1883, true);
            if (isNonPsram8BitLockReadyForWorker()) {
                applyBrokerTransport(true, cachedHost, 1883);
            }
            adoptedCachedBroker = true;
        }
    }

    if (hasPsram || (wantShowcaseBroker && !adoptedCachedBroker)) {
        m_workerWakeLatch.store(true, std::memory_order_release);
        ensureShowcaseWorkerRunning();
    }

    // Only start local PicoMQTT / static external broker immediately when Showcase broker sharing is disabled
    // AND 8-bit HUB75 DMA is already committed (loop() applies it 1 tick later on non-PSRAM once 8-bit DMA locks).
    if (!wantShowcaseBroker && isNonPsram8BitLockReadyForWorker()) {
        applyBrokerTransport(false, mqttConfig.broker.c_str(), static_cast<uint16_t>(mqttConfig.port));
    }
}

void FrontendSyncEngine::reconnectTaskFunc(void* param) {
    FrontendSyncEngine* self = static_cast<FrontendSyncEngine*>(param);
    if (self) {
        if (!self->stopReconnectRequested.load(std::memory_order_acquire)) {
            self->reconnect();
        }
        self->isReconnecting.store(false, std::memory_order_release);
        self->reconnectTaskHandle = nullptr;
        self->reconnectTaskExited.store(true, std::memory_order_release);
    }
    vTaskDelete(nullptr);
}

void FrontendSyncEngine::stop() {
    cancelInGameShowcaseSession(false);
    resetSyncCardCycle();
    isGamePlaying = false;
    m_isInLaunchedGame = false;
    waitingDisplayed = false;
    hasPendingEvent = false;
    pendingEventTime = 0;
    m_pendingBatchStartMs = 0;
    m_hasPendingNetArt = false;
    m_pendingNetArtDueMs = 0;
    m_pendingNetArtJob = ArtDownloadJobSlot{};
    m_activeMarqueePath[0] = '\0';
    m_activeBannerTitle[0] = '\0';
    m_activeBannerFallback[0] = '\0';
    m_activeCleanSystem[0] = '\0';
    m_activePrimaryFolder[0] = '\0';
    m_activeLocalStem[0] = '\0';
    m_offlineGifFallbackPending.store(false, std::memory_order_release);
    resetOfflineShowcaseCycle(false);
    m_bannerDeferral.reset();
    m_presenterRecovery.reset();
    m_pendingCardsAfterShowcase.store(false, std::memory_order_release);
    m_pendingConfigShowcaseReload.store(false, std::memory_order_release);
    m_workerDeferTicks = 0U;
    m_webUiYieldedJobToken.store(0U, std::memory_order_release);
    m_webUiResumeRetryAtMs = 0U;
    m_wasShowingInGame = false;
    m_wasExternalConnected = false;

    m_activeArtReqId.store(0U, std::memory_order_release);
    m_artNetBusy.store(false, std::memory_order_release);
    m_artResultPending.store(false, std::memory_order_release);
    m_artJobSeq.fetch_add(1U, std::memory_order_acq_rel);
    m_artJobSlot = ArtDownloadJobSlot{};
    m_artJobSeq.fetch_add(1U, std::memory_order_release);

#if defined(ESP32) && !defined(UNIT_TEST)
    m_workerStopRequested.store(true, std::memory_order_release);
    net::SecureHttpClient::abortSessionsOwnedBy(net::OWNER_INGAME_SYNC);
    net::SecureHttpClient::abortSessionsOwnedBy(net::OWNER_ARTWORK);
    if (m_showcaseWorkerHandle || !m_workerExited.load(std::memory_order_acquire)) {
        for (int i = 0; i < 200 && !m_workerExited.load(std::memory_order_acquire); ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        m_showcaseWorkerHandle = nullptr;
    }
#endif
    closePreopenedArtFile();
#if AM_CAP_PSRAM_FEATURES
    systemMappings.clear();
#endif
    m_mappingsLoaded = false;
    freeCatalogPsramCache();
    freeStreamBuffersSafely();

    stopReconnectTask();

    if (internalBroker) {
        internalBroker->stop();
        delete internalBroker;
        internalBroker = nullptr;
    }
    m_mqttSock.closeAbort();
    freeMqttBuffer();
    m_mqttPingOutstanding = false;
    m_hasEarlyRx = false;
    m_earlyRxTopic = String();
    m_earlyRxPayload = String();
    m_externalMqttConnected.store(false, std::memory_order_release);
    m_transportConfigured = false;
    writeSharedBrokerState(false, "", 1883, false);

    if (gif) gif->stop();
    if (message) message->deactivate();
    LOGI("RetroFrontend", "MQTT Listener stopped.");
}

bool FrontendSyncEngine::loop() {
    if (!mqttConfig.enabled) {
        if (waitingDisplayed) {
            waitingDisplayed = false;
            if (message) message->deactivate();
        }
        return true;
    }

#if defined(ESP32)
    if (!syncHasPsram() && NetworkBudget::isOtaUpdateActive()) {
        m_workerStopRequested.store(true, std::memory_order_release);
        m_hasPendingNetArt = false;
        m_bannerDeferral.reset();
        closePreopenedArtFile();
        if (internalBroker || m_transportConfigured) {
            stopReconnectTask();
            if (internalBroker) {
                internalBroker->stop();
                delete internalBroker;
                internalBroker = nullptr;
            }
            m_mqttSock.closeAbort();
            freeMqttBuffer();
            freeStreamBuffersSafely();
            m_mqttPingOutstanding = false;
            m_wasExternalConnected = false;
            m_externalMqttConnected.store(false, std::memory_order_release);
            m_transportConfigured = false;
            LOGI("RetroFrontend", "Paused MQTT broker/client to reclaim internal SRAM for OTA.");
        }
        return true;
    }
#endif

    // Consume Core 0 `.gif` fallback handoff (when `ingame_override_existing` verified `"not_modified"` or server offline)
    if (m_offlineGifFallbackPending.exchange(false, std::memory_order_acq_rel)) {
        OfflineGifFallbackSlot fb{};
        bool fbValid = false;
        for (int attempt = 0; attempt < 4; ++attempt) {
            uint32_t s1 = m_offlineGifFallbackSeq.load(std::memory_order_acquire);
            if ((s1 & 1U) != 0U) continue;
            fb = m_offlineGifFallbackSlot;
            uint32_t s2 = m_offlineGifFallbackSeq.load(std::memory_order_acquire);
            if (s1 == s2) {
                fbValid = true;
                break;
            }
        }
        if (fbValid &&
            isGamePlaying &&
            mqttConfig.ingame_showcase_enabled &&
            fb.gifPath[0] != '\0' &&
            fb.token == m_playSessionToken.load(std::memory_order_acquire)) {
            m_remoteSyncDispatched = false;
            copySafeCStr(m_offlineShowcaseGifPath, sizeof(m_offlineShowcaseGifPath), fb.gifPath);
            m_offlineShowcaseState.hasOfflineGif = true;
            m_offlineShowcaseState.gameStartedAtMs =
                (m_gameStartedAtMs != 0U) ? m_gameStartedAtMs : ((millis() == 0U) ? 1U : millis());
            setOfflineGifPinning(true);
        }
    }

    // Consume any completed Core 0 Pixelcade artwork / Offline Showcase SD probe result (100% lock-free seqlock)
    if (m_artResultPending.exchange(false, std::memory_order_acq_rel)) {
        ArtDownloadResultSlot res{};
        bool validRead = false;
        for (int attempt = 0; attempt < 4; ++attempt) {
            uint32_t s1 = m_artResultSeq.load(std::memory_order_acquire);
            if ((s1 & 1U) != 0U) continue;
            res = m_artResultSlot;
            uint32_t s2 = m_artResultSeq.load(std::memory_order_acquire);
            if (s1 == s2) {
                validRead = true;
                break;
            }
        }
        if (validRead) {
            if (!res.skipArtLookup && res.missingHash != 0U) {
                recordMissingArtHash(res.missingHash);
            }
            if (res.reqId == currentRequestId && isGamePlaying) {
                if (!res.skipArtLookup) {
                    const bool revealDeferredBanner = m_bannerDeferral.onWorkerResultForCurrentReq(
                        res.reqId,
                        res.downloaded && res.savedPath[0] != '\0'
                    );
                    if (res.downloaded && res.savedPath[0] != '\0') {
                        if (m_offlineShowcaseState.isPlayingOfflineGif) {
                            if (m_preopenedArtReqId.load(std::memory_order_acquire) != 0U) {
                                closePreopenedArtFile();
                            }
                            LOGI("RetroFrontend", "Cached downloaded marquee for post-Showcase restore: %s", res.savedPath);
                            copySafeCStr(m_activeMarqueePath, sizeof(m_activeMarqueePath), res.savedPath);
                        } else {
                            LOGI("RetroFrontend", "Playing downloaded Pixelcade art: %s", res.savedPath);
                            evictHostRotationBeforeSync();
                            if (!tryPlayMarqueePath(res.savedPath, res.reqId)) {
                                showCyanTitleBanner(m_activeBannerTitle, m_activeBannerFallback);
                            }
                        }
                    } else {
                        if (m_preopenedArtReqId.load(std::memory_order_acquire) != 0U) {
                            closePreopenedArtFile();
                        }
                        if (revealDeferredBanner && !m_offlineShowcaseState.isPlayingOfflineGif) {
                            showCyanTitleBanner(m_activeBannerTitle, m_activeBannerFallback);
                        }
                    }
                }
                if (res.probedOfflineShowcase && mqttConfig.ingame_showcase_enabled) {
                    engageOfflineShowcaseMedia(
                        res.offlineShowcasePath,
                        String(m_activeCleanSystem),
                        String(m_activeBannerFallback),
                        String(m_activeBannerTitle),
                        m_activePrimaryFolder,
                        m_activeLocalStem
                    );
                }
            } else if (m_preopenedArtReqId.load(std::memory_order_acquire) != 0U) {
                closePreopenedArtFile();
            }
        }
    }

    // Check lock-free broker resolution state from Core 0 worker
    bool wantShowcaseBroker = (showcaseConfig.enabled && mqttConfig.use_showcase_broker);
    bool resolvedFromShowcase = false;
    char resolvedHost[96] = "";
    uint16_t resolvedPort = 1883;
    bool probedOnce = false;
    readSharedBrokerState(resolvedFromShowcase, resolvedHost, sizeof(resolvedHost), resolvedPort, probedOnce);

    if (!wantShowcaseBroker) {
        resolvedFromShowcase = false;
        copySafeCStr(resolvedHost, sizeof(resolvedHost), mqttConfig.broker.c_str());
        resolvedPort = static_cast<uint16_t>(mqttConfig.port > 0 ? mqttConfig.port : 1883);
        probedOnce = true;
    } else if (!resolvedFromShowcase && !probedOnce &&
               !syncHasPsram() && showcaseConfig.server_url.length() >= 8) {
        // Zero-socket passive adoption on non-PSRAM boards before initial worker probe
        const unsigned long nowCheck = millis();
        if (m_lastBrokerCacheCheckMs == 0 || (nowCheck - m_lastBrokerCacheCheckMs) >= 3000UL) {
            m_lastBrokerCacheCheckMs = nowCheck == 0 ? 1UL : nowCheck;
            char cachedUrl[112] = "";
            char cachedHost[64] = "";
            uint16_t cachedPort = 8890;
            bool cachedOnline = false;
            if (net::ShowcaseDiscovery::peekCachedUrlStatus(
                    showcaseConfig.server_url.c_str(),
                    cachedUrl,
                    sizeof(cachedUrl),
                    cachedHost,
                    sizeof(cachedHost),
                    cachedPort,
                    cachedOnline,
                    nullptr,
                    0) &&
                cachedOnline && !net::ShowcaseDiscovery::isAutoDiscoverableHost(cachedHost)) {
                writeSharedBrokerState(true, cachedHost, 1883, true);
                resolvedFromShowcase = true;
                copySafeCStr(resolvedHost, sizeof(resolvedHost), cachedHost);
                resolvedPort = 1883;
                probedOnce = true;
            }
        }
    }

    if ((probedOnce || (millis() - m_beginMs > 3500)) && isNonPsram8BitLockReadyForWorker()) {
        const char* desiredHost = resolvedFromShowcase ? resolvedHost : mqttConfig.broker.c_str();
        uint16_t desiredPort = resolvedFromShowcase
            ? resolvedPort
            : static_cast<uint16_t>(mqttConfig.port > 0 ? mqttConfig.port : 1883);
        if (!m_transportConfigured ||
            m_activeFromShowcase != resolvedFromShowcase ||
            m_activeBrokerPort != desiredPort ||
            strcmp(m_activeBrokerHost, desiredHost) != 0) {
            applyBrokerTransport(resolvedFromShowcase, desiredHost, desiredPort);
        }
    }

    // Advance opportunistic High-Score / RetroAchievements card cycle & Offline Showcase GIF cycle when playing
    updateSyncCardCycle();
    updateOfflineShowcaseCycle();

    // Unified FrontendSync self-healing guard:
    // 1. Wait until InGameShowcase has actually disengaged (`!isDisplayEngaged()`) before restoring a static PNG marquee.
    // 2. If both GifEngine and MessageEngine went inactive while a game/system is active (e.g. non-preemptive
    //    `WEBUI_SYNC` eviction on `esp32dev`, or a transient SD/RAM reopen failure after Showcase/Celebration),
    //    immediately restore the active marquee (or 3D arcade fallback banner with scheduled retry) so Rotation/Clock
    //    can NEVER take over the panel while Console Sync is active.
    // 3. Resume any In-Game Showcase cycle interrupted by `WebUiYield` once the WebUI window closes.
    const bool inGameBusy = wantsInGameShowcaseDisplay() ||
                            (m_inGameEngine && m_inGameEngine->isDisplayEngaged());
    bool blockedBySystemWindow = false;
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!syncHasPsram()) {
        blockedBySystemWindow = WebUiSyncEngine::isRequested() ||
                                WebUiSyncEngine::isReadyForServing() ||
                                NetworkBudget::isOtaUpdateActive();
    }
#endif

    if (blockedBySystemWindow) {
        setOfflineGifPinning(false);
    } else if (isGamePlaying && m_offlineShowcaseState.hasOfflineGif) {
        setOfflineGifPinning(true);
    }

    if (m_wasShowingInGame && !inGameBusy && !blockedBySystemWindow && isGamePlaying && gif &&
        !m_offlineShowcaseState.isPlayingOfflineGif && m_activeMarqueePath[0] != '\0') {
        size_t pLen = strlen(m_activeMarqueePath);
        if (pLen > 4 && strcasecmp(m_activeMarqueePath + pLen - 4, ".png") == 0) {
            restoreActivePresenterOrFallback(/*tryMarqueeFirst=*/true);
        }
    }
    if (!blockedBySystemWindow) {
        m_wasShowingInGame = inGameBusy;
    }

    if (isGamePlaying && !hasPendingEvent && !m_hasPendingNetArt && !blockedBySystemWindow && !inGameBusy) {
        const uint32_t nowHealMs = millis();
        const bool gifActive = (gif && gif->isActive());
        const bool msgActive = (message && message->isActive());
        (void)engines::SyncPresenterRecoveryState::recoverOrphanedOfflineGif(
            m_offlineShowcaseState,
            gifActive,
            nowHealMs
        );
        const engines::SyncPresenterRecoveryAction healAction = m_presenterRecovery.evaluateTick(
            nowHealMs,
            isGamePlaying,
            hasPendingEvent || m_hasPendingNetArt,
            blockedBySystemWindow,
            inGameBusy,
            gifActive || msgActive,
            m_activeMarqueePath[0] != '\0'
        );
        if (healAction == engines::SyncPresenterRecoveryAction::RestoreMarqueeOrBanner) {
            restoreActivePresenterOrFallback(/*tryMarqueeFirst=*/true);
        } else if (healAction == engines::SyncPresenterRecoveryAction::RetryMarqueeFromBanner &&
                   m_activeMarqueePath[0] != '\0') {
            if (!tryPlayMarqueePath(m_activeMarqueePath)) {
                LOGW("RetroFrontend", "Retry marquee reopen failed for %s; keeping 3D banner.", m_activeMarqueePath);
            }
        }

        if (m_pendingConfigShowcaseReload.load(std::memory_order_acquire) &&
            m_isInLaunchedGame &&
            m_activeBannerFallback[0] != '\0' &&
            (gifActive || msgActive) &&
            healAction != engines::SyncPresenterRecoveryAction::RestoreMarqueeOrBanner &&
            isNonPsram8BitLockReadyForWorker()) {
            m_pendingConfigShowcaseReload.store(false, std::memory_order_release);
            ++currentRequestId;
            if (currentRequestId == 0U) {
                currentRequestId = 1U;
            }
            m_activeArtReqId.store(currentRequestId, std::memory_order_seq_cst);
            const String secFolder = getSecondaryPixelcadeFolder(String(m_activeCleanSystem));
            const char* artStem = (m_activeLocalStem[0] != '\0') ? m_activeLocalStem : m_activeBannerFallback;
            scheduleOrDispatchArtJob(
                m_activePrimaryFolder,
                secFolder.c_str(),
                m_activeBannerFallback,
                m_activeBannerTitle,
                artStem,
                currentRequestId,
                0U,
                false,
                /*immediate=*/true,
                m_activeCleanSystem,
                /*probeOfflineShowcase=*/true,
                /*skipArtLookup=*/true
            );
        }

        const uint32_t yieldedTok = m_webUiYieldedJobToken.load(std::memory_order_acquire);
        if (yieldedTok != 0U && yieldedTok == m_playSessionToken.load(std::memory_order_acquire) &&
            (gifActive || msgActive) &&
            healAction != engines::SyncPresenterRecoveryAction::RestoreMarqueeOrBanner &&
            isNonPsram8BitLockReadyForWorker() &&
            (m_webUiResumeRetryAtMs == 0U || static_cast<int32_t>(nowHealMs - m_webUiResumeRetryAtMs) >= 0)) {
            m_workerWakeLatch.store(true, std::memory_order_seq_cst);
            ensureShowcaseWorkerRunning();
            if (!m_workerExited.load(std::memory_order_acquire)) {
                m_webUiYieldedJobToken.store(0U, std::memory_order_release);
                m_webUiResumeRetryAtMs = 0U;
            } else {
                m_webUiResumeRetryAtMs = (nowHealMs + 500U == 0U) ? 1U : (nowHealMs + 500U);
            }
        }
    }

    if (m_transportConfigured) {
        if (internalBroker) {
            internalBroker->loop();
        }
        const bool useExternalClient = m_activeFromShowcase || !isLoopbackOrEmptyHost(mqttConfig.broker.c_str());
        if (useExternalClient) {
            // Strictly serialize access to `m_mqttSock` and `m_mqttParser`: while Core 0 `MqttReconnect`
            // is connecting and exchanging CONNACK/SUBACK, Core 1 never touches the socket or parser.
            if (!isReconnecting.load(std::memory_order_acquire) &&
                reconnectTaskExited.load(std::memory_order_acquire)) {
#if defined(ESP32)
                const bool hasPsram = syncHasPsram();
                // Yield the idle FrontendSync MQTT socket ONLY during `WebUiSync` (browser SPA load).
                if (!hasPsram && !isGamePlaying &&
                    (WebUiSyncEngine::isRequested() || WebUiSyncEngine::isReadyForServing())) {
                    if (m_mqttSock.connected()) {
                        m_mqttSock.closeAbort();
                        m_wasExternalConnected = false;
                        m_externalMqttConnected.store(false, std::memory_order_release);
                        lastReconnectAttempt = millis() == 0 ? 1UL : millis();
                    }
                    return true;
                }
#endif
                if (m_mqttSock.connected()) {
                    m_wasExternalConnected = true;
                    pollExternalMqtt();
                }

                if (!m_mqttSock.connected()) {
                    if (m_wasExternalConnected) {
                        m_wasExternalConnected = false;
                        m_externalMqttConnected.store(false, std::memory_order_release);
                        if (m_activeFromShowcase) {
                            m_workerWakeLatch.store(true, std::memory_order_release);
                        }
                        LOGW("RetroFrontend", "%s MQTT broker disconnected (%s:%u); scheduling reconnect...",
                             m_activeFromShowcase ? "Showcase" : "External",
                             m_activeBrokerHost,
                             m_activeBrokerPort);
                    }
                    unsigned long now = millis();
                    const unsigned long retryInterval = (lastReconnectAttempt == 0)
                        ? 0UL
                        : (m_activeFromShowcase ? 1500UL : 5000UL);
                    bool canSpawnReconnect = (m_activeBrokerHost[0] != '\0');
                    uint32_t reconnectStack = 4096U;
#if defined(ESP32)
                    if (!hasPsram) {
                        const size_t free8 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
                        const size_t largest8 = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
                        canSpawnReconnect = canSpawnReconnect &&
                            isNonPsram8BitLockReadyForWorker() &&
                            !WebUiSyncEngine::isRequested() &&
                            !WebUiSyncEngine::isReadyForServing() &&
                            (NetworkBudget::getDmdNetActivity() == NetworkBudget::DmdNetActivity::Idle) &&
                            (free8 >= 14336U) &&
                            (largest8 >= 6144U);
                    }
#endif
                    if (canSpawnReconnect &&
                        (lastReconnectAttempt == 0 || (now - lastReconnectAttempt > retryInterval))) {
                        lastReconnectAttempt = now == 0 ? 1UL : now;
                        copySafeCStr(m_reconnectHost, sizeof(m_reconnectHost), m_activeBrokerHost);
                        m_reconnectPort = m_activeBrokerPort;
                        m_reconnectFromShowcase = m_activeFromShowcase;
                        m_hasEarlyRx = false;
                        m_earlyRxTopic = String();
                        m_earlyRxPayload = String();
                        stopReconnectRequested.store(false, std::memory_order_release);
                        m_reconnectWantActive.store(true, std::memory_order_release);
                        isReconnecting.store(true, std::memory_order_release);
                        reconnectTaskExited.store(false, std::memory_order_release);
                        if (xTaskCreatePinnedToCore(reconnectTaskFunc, "MqttReconnect", reconnectStack, this, 1, &reconnectTaskHandle, 0) != pdPASS) {
                            reconnectTaskHandle = nullptr;
                            m_reconnectWantActive.store(false, std::memory_order_release);
                            isReconnecting.store(false, std::memory_order_release);
                            reconnectTaskExited.store(true, std::memory_order_release);
                        }
                    }
                }
            }
        }
    }

    if (hasPendingEvent) {
        // Tier 1: Snappy 40 ms UI/SD debounce for rapid browsing with an 80 ms max-coalesce cap
        // so continuous wheel scrolling (50-100 ms/hop) smoothly renders intermediate marquees;
        // immediate (0 ms) on first event or playing/stopped.
        const bool isPlayingOrStopped =
            (pendingPayload.indexOf("\"status\":\"playing\"") != -1 ||
             pendingPayload.indexOf("\"status\": \"playing\"") != -1 ||
             pendingPayload.indexOf("\"status\":\"stopped\"") != -1 ||
             pendingPayload.indexOf("\"status\": \"stopped\"") != -1);
        const unsigned long nowMs = millis();
        const bool hasPsram = syncHasPsram();
        const unsigned long debounceMs = (!hasReceivedAnyEvent || isPlayingOrStopped)
            ? 0UL
            : (hasPsram ? 40UL : 15UL);
        const unsigned long maxCoalesceMs = hasPsram ? 80UL : 35UL;
        if ((nowMs - pendingEventTime) >= debounceMs ||
            (nowMs - m_pendingBatchStartMs) >= maxCoalesceMs) {
            hasPendingEvent = false;
            uint32_t reqId = currentRequestId;
            handleGameEvent(pendingPayload, reqId);
        }
    } else if (!hasReceivedAnyEvent && (!waitingDisplayed || (message && !message->isActive())) && message) {
        evictHostRotationBeforeSync();
        waitingDisplayed = true;
        const uint8_t waitSize = (!message->hasCustomFont() && m_panelW >= 240 && m_panelH >= 48) ? 2 : 1;
        MessageConfig cfg = { "WAITING FOR MARQUEE", 0xFFFF, waitSize, "none", 40, 0, 0 };
        message->displaySyncWaitingMessage(cfg);
        LOGI("RetroFrontend", "MQTT Enabled: Displaying WAITING FOR MARQUEE on DMD.");
    }

    if (m_bannerDeferral.shouldRevealOnTick(currentRequestId, isGamePlaying, millis())) {
        showCyanTitleBanner(m_activeBannerTitle, m_activeBannerFallback);
    }

    // Tier 2: Wheel-browsing settle window (80 ms local SD on esp32dev, 140 ms HTTPS on PSRAM S3)
    // so rapid scrolling never saturates SPI SD or fires intermediate HTTPS GETs.
    if (m_hasPendingNetArt) {
        if (m_pendingNetArtJob.reqId != currentRequestId || !isGamePlaying) {
            m_hasPendingNetArt = false;
        } else if (static_cast<int32_t>(millis() - m_pendingNetArtDueMs) >= 0) {
#if defined(ESP32)
            if (!syncHasPsram()) {
                if (NetworkBudget::isOtaUpdateActive()) {
                    m_hasPendingNetArt = false;
                    return true;
                }
                if (WebUiSyncEngine::isRequested() || WebUiSyncEngine::isReadyForServing()) {
                    m_pendingNetArtDueMs = millis() + 250U;
                    return true;
                }
            }
#endif
            ArtDownloadJobSlot settled = m_pendingNetArtJob;
            m_hasPendingNetArt = false;
            dispatchAsyncArtJob(
                settled.primaryFolder,
                settled.secondaryFolder,
                settled.query,
                settled.title,
                settled.localStem,
                settled.reqId,
                settled.negHash,
                settled.isSystem,
                settled.cleanSystem,
                settled.probeOfflineShowcase,
                settled.skipArtLookup
            );
        }
    }

#if defined(ESP32) && !defined(UNIT_TEST)
    if (!syncHasPsram()) {
        const bool lockReady = isNonPsram8BitLockReadyForWorker(/*advanceTick=*/true);
        if (lockReady &&
            m_workerWakeLatch.load(std::memory_order_acquire) &&
            m_workerExited.load(std::memory_order_acquire)) {
            ensureShowcaseWorkerRunning();
        }
    }
#endif

    return true;
}

void FrontendSyncEngine::onCore1MqttPubAck(void* ctx, uint16_t pktId) {
    auto* self = static_cast<FrontendSyncEngine*>(ctx);
    if (!self || !self->m_mqttSock.connected()) return;
    const uint8_t ack[4] = {
        0x40U,
        0x02U,
        static_cast<uint8_t>((pktId >> 8) & 0xFFU),
        static_cast<uint8_t>(pktId & 0xFFU),
    };
    if (self->m_mqttSock.sendNonBlockingAll(ack, sizeof(ack))) {
        const uint32_t now = millis();
        self->m_lastMqttTxMs = (now == 0U) ? 1U : now;
    }
}

void FrontendSyncEngine::onCore1MqttPublish(
    void* ctx,
    const char* topic,
    const char* payload,
    size_t payloadLen,
    bool truncated
) {
    auto* self = static_cast<FrontendSyncEngine*>(ctx);
    if (!self || !topic || topic[0] == '\0' || truncated) return;
    String payloadStr;
    payloadStr.reserve(payloadLen + 1U);
    if (payload && payloadLen > 0U) {
        payloadStr.concat(payload, static_cast<unsigned int>(payloadLen));
    }
    self->handleMessage(String(topic), payloadStr);
}

void FrontendSyncEngine::onConnectMqttPubAck(void* ctx, uint16_t pktId) {
    auto* self = static_cast<FrontendSyncEngine*>(ctx);
    if (!self || !self->m_mqttSock.connected()) return;
    const uint8_t ack[4] = {
        0x40U,
        0x02U,
        static_cast<uint8_t>((pktId >> 8) & 0xFFU),
        static_cast<uint8_t>(pktId & 0xFFU),
    };
    (void)self->m_mqttSock.writeAll(ack, sizeof(ack), self->m_reconnectWantActive, 300U);
}

void FrontendSyncEngine::onConnectMqttPublish(
    void* ctx,
    const char* topic,
    const char* payload,
    size_t payloadLen,
    bool truncated
) {
    auto* self = static_cast<FrontendSyncEngine*>(ctx);
    if (!self || !topic || truncated) return;
    if (strncmp(topic, "system/playing/", 15) == 0) {
        self->m_earlyRxTopic = String(topic);
        self->m_earlyRxPayload = String();
        self->m_earlyRxPayload.reserve(payloadLen + 1U);
        if (payload && payloadLen > 0U) {
            self->m_earlyRxPayload.concat(payload, static_cast<unsigned int>(payloadLen));
        }
        self->m_hasEarlyRx = true;
    } else if (strncmp(topic, "dmd_showcase/clients/", 21) == 0 &&
               payload && strstr(payload, "\"play_now\"") != nullptr) {
        self->m_readyWakeupHint.store(true, std::memory_order_release);
    }
}

void FrontendSyncEngine::pollExternalMqtt() {
    if (m_hasEarlyRx) {
        m_hasEarlyRx = false;
        String earlyTopic = m_earlyRxTopic;
        String earlyPayload = m_earlyRxPayload;
        m_earlyRxTopic = String();
        m_earlyRxPayload = String();
        handleMessage(earlyTopic, earlyPayload);
    }

    const uint32_t now = (millis() == 0U) ? 1U : millis();
    uint8_t rxChunk[256];
    for (int iter = 0; iter < 16 && m_mqttSock.connected(); ++iter) {
        const int n = m_mqttSock.recvNonBlocking(rxChunk, sizeof(rxChunk));
        if (n > 0) {
            m_lastMqttRxMs = now;
            if (!m_mqttParser.feed(
                    rxChunk,
                    static_cast<size_t>(n),
                    onCore1MqttPublish,
                    onCore1MqttPubAck,
                    this)) {
                LOGW("RetroFrontend", "MQTT framing error on %s:%u; closing socket.",
                     m_activeBrokerHost, m_activeBrokerPort);
                m_mqttSock.closeAbort();
                break;
            }
        } else {
            break; // 0 = EAGAIN (0 ms stall), -1 = peer closed / socket error
        }
    }

    if (m_mqttParser.takePingResp()) {
        m_mqttPingOutstanding = false;
        m_lastMqttRxMs = now;
    }

    if (m_mqttSock.connected()) {
        static constexpr uint32_t kMqttPingIntervalMs = 20000U;
        static constexpr uint32_t kMqttPingTimeoutMs = 8000U;
        if (m_mqttPingOutstanding) {
            if ((now - m_mqttPingSentMs) >= kMqttPingTimeoutMs) {
                LOGW("RetroFrontend", "%s MQTT keepalive timeout on %s:%u; reconnecting...",
                     m_activeFromShowcase ? "Showcase" : "External",
                     m_activeBrokerHost,
                     m_activeBrokerPort);
                m_mqttSock.closeAbort();
                m_mqttPingOutstanding = false;
            }
        } else if ((now - m_lastMqttRxMs) >= kMqttPingIntervalMs &&
                   (now - m_lastMqttTxMs) >= kMqttPingIntervalMs) {
            static const uint8_t kPingReq[2] = {0xC0U, 0x00U};
            if (m_mqttSock.sendNonBlockingAll(kPingReq, sizeof(kPingReq))) {
                m_mqttPingOutstanding = true;
                m_mqttPingSentMs = now;
                m_lastMqttTxMs = now;
            }
        }
    }

    m_externalMqttConnected.store(m_mqttSock.connected(), std::memory_order_release);
}

void FrontendSyncEngine::reconnect() {
    if (stopReconnectRequested.load(std::memory_order_acquire) ||
        !m_reconnectWantActive.load(std::memory_order_acquire)) {
        return;
    }
    if (WiFi.status() != WL_CONNECTED || m_reconnectHost[0] == '\0') {
        return;
    }

    WorkerConfigSlot wcfg{};
    for (int attempt = 0; attempt < 4; ++attempt) {
        uint32_t s1 = m_cfgSeq.load(std::memory_order_acquire);
        if ((s1 & 1U) != 0U) continue;
        WorkerConfigSlot tmp = m_workerCfg;
        uint32_t s2 = m_cfgSeq.load(std::memory_order_acquire);
        if (s1 == s2) {
            wcfg = tmp;
            break;
        }
    }

    if (!ensureMqttBufferAllocated()) {
        return;
    }

    m_mqttSock.closeAbort();
    m_mqttParser.reset();
    m_mqttPingOutstanding = false;
    m_hasEarlyRx = false;

    char hwId[8] = "";
    net::ShowcaseDiscovery::hardwareShortId(hwId, sizeof(hwId));
    char cid[64] = "";
    snprintf(
        cid,
        sizeof(cid),
        "%s_%s",
        (wcfg.deviceName[0] != '\0') ? wcfg.deviceName : "ArcadeMatrix",
        hwId
    );

    auto pumpUntil = [&](uint32_t timeoutMs, bool waitConnAck, uint16_t targetSubAcks) -> bool {
        auto isReady = [&]() -> bool {
            return waitConnAck ? m_mqttParser.connAckReceived
                               : (m_mqttParser.subAckCount >= targetSubAcks);
        };
        const uint32_t t0 = millis();
        uint8_t buf[128];
        while ((millis() - t0) < timeoutMs &&
               !stopReconnectRequested.load(std::memory_order_acquire) &&
               m_reconnectWantActive.load(std::memory_order_acquire) &&
               m_mqttSock.connected()) {
            const int n = m_mqttSock.recvNonBlocking(buf, sizeof(buf));
            if (n > 0) {
                if (!m_mqttParser.feed(
                        buf,
                        static_cast<size_t>(n),
                        onConnectMqttPublish,
                        onConnectMqttPubAck,
                        this)) {
                    return false;
                }
                if (isReady()) return true;
            } else if (n < 0) {
                return false;
            } else {
                if (isReady()) return true;
                vTaskDelay(pdMS_TO_TICKS(5));
            }
        }
        return isReady();
    };

    if (!m_mqttSock.connectHost(m_reconnectHost, m_reconnectPort, m_reconnectWantActive, 1500U)) {
        m_mqttSock.closeAbort();
        m_externalMqttConnected.store(false, std::memory_order_release);
        LOGW("RetroFrontend", "Failed TCP connect to %s MQTT broker %s:%u",
             m_reconnectFromShowcase ? "Showcase" : "external",
             m_reconnectHost,
             m_reconnectPort);
        return;
    }

    const char* user = (!m_reconnectFromShowcase && wcfg.mqttUser[0] != '\0') ? wcfg.mqttUser : nullptr;
    const char* pass = (user != nullptr && wcfg.mqttPass[0] != '\0') ? wcfg.mqttPass : nullptr;
    if (!net::sendMqttConnectAuthPacket(m_mqttSock, cid, user, pass, 45U, m_reconnectWantActive) ||
        !pumpUntil(1200U, true, 0U) ||
        m_mqttParser.lastConnAckRc != 0U) {
        const uint8_t rc = m_mqttParser.lastConnAckRc;
        m_mqttSock.closeAbort();
        m_externalMqttConnected.store(false, std::memory_order_release);
        LOGW("RetroFrontend", "MQTT CONNACK failed from %s broker %s:%u (rc=%u)",
             m_reconnectFromShowcase ? "Showcase" : "external",
             m_reconnectHost,
             m_reconnectPort,
             static_cast<unsigned>(rc));
        return;
    }

    uint16_t expectedSubs = 1U;
    bool subMain = net::sendMqttSubscribePacket(m_mqttSock, 1U, MQTT_TOPIC_WILDCARD, m_reconnectWantActive);
    bool subCmd = true;
    if (subMain && m_reconnectFromShowcase) {
        expectedSubs = 2U;
        subCmd = net::sendMqttSubscribePacket(m_mqttSock, 2U, MQTT_TOPIC_SHOWCASE_CMD, m_reconnectWantActive);
    }

    const bool subsAcked = subMain && subCmd &&
        pumpUntil(900U, false, expectedSubs) &&
        (m_mqttParser.lastSubAckRc != 0x80U);

    if (!subsAcked || stopReconnectRequested.load(std::memory_order_acquire)) {
        m_mqttSock.closeAbort();
        m_externalMqttConnected.store(false, std::memory_order_release);
        LOGW("RetroFrontend", "MQTT SUBSCRIBE failed on %s broker %s:%u (sub=%d/%d, ack=%u)",
             m_reconnectFromShowcase ? "Showcase" : "external",
             m_reconnectHost,
             m_reconnectPort,
             subMain ? 1 : 0,
             subCmd ? 1 : 0,
             static_cast<unsigned>(m_mqttParser.subAckCount));
        return;
    }

    const uint32_t now = (millis() == 0U) ? 1U : millis();
    m_lastMqttRxMs = now;
    m_lastMqttTxMs = now;
    m_mqttPingOutstanding = false;
    m_externalMqttConnected.store(true, std::memory_order_release);
    if (m_reconnectFromShowcase) {
        net::ShowcaseDiscovery::touchVerifiedHost(m_reconnectHost, 8890);
    }
    LOGI("RetroFrontend", "Connected to %s MQTT broker %s:%u (id='%s', sub=%d/%d)",
         m_reconnectFromShowcase ? "Showcase" : "external",
         m_reconnectHost,
         m_reconnectPort,
         cid,
         subMain ? 1 : 0,
         subCmd ? 1 : 0);
}

void FrontendSyncEngine::handleMessage(String topic, String msg) {
    if (topic.startsWith("system/playing/")) {
        LOGI("RetroFrontend", "MQTT Event Received: Topic = '%s', Payload = '%s'", topic.c_str(), msg.c_str());
        if (msg.indexOf("\"sync_meta\"") != -1 || msg.indexOf("\"celebrate\"") != -1) {
            if (handleCompanionEvent(msg)) {
                return;
            }
        }
        const unsigned long nowMs = millis();
        if (!hasPendingEvent) {
            m_pendingBatchStartMs = nowMs;
        }
        pendingPayload = msg;
        hasPendingEvent = true;
        pendingEventTime = nowMs;
        m_hasPendingNetArt = false;
        currentRequestId++;
        if (currentRequestId == 0U) {
            currentRequestId = 1U;
        }
        // Immediately cancel any in-flight Core 0 HTTP download lock-free when user scrolls (0 mutex on Core 1!)
        m_activeArtReqId.store(currentRequestId, std::memory_order_seq_cst);
        return;
    }

    if (topic.startsWith("dmd_showcase/clients/") && topic.endsWith("/command")) {
        if (!topic.endsWith("_sync/command")) {
            return;
        }
        char hwPrefix[20] = "";
        char hwId[8] = "";
        net::ShowcaseDiscovery::hardwareShortId(hwId, sizeof(hwId));
        snprintf(hwPrefix, sizeof(hwPrefix), "esp32_%s_", hwId);
        // Only wake up for commands targeting this board's companion *_sync slot (or legacy broadcast *_sync slot)
        if ((topic.indexOf(hwPrefix) != -1 || topic.indexOf("/esp32_games_") != -1) &&
            msg.indexOf("\"play_now\"") != -1) {
            m_readyWakeupHint.store(true, std::memory_order_release);
        }
        return;
    }
}

void FrontendSyncEngine::engageOfflineShowcaseMedia(
    const char* foundOfflinePath,
    const String& cleanSystem,
    const String& rawGame,
    const String& rawTitle,
    const char* primaryFolder,
    const char* localStem
) {
    if (!mqttConfig.ingame_showcase_enabled || rawGame.length() == 0) {
        cancelInGameShowcaseSession();
        return;
    }

    char saveTargetPath[128] = "";
    const bool isTatePanel = (m_panelH > m_panelW);
    (void)engines::PixelcadeArtResolver::buildCanonicalOfflineShowcaseSavePath(
        cleanSystem.c_str(),
        primaryFolder,
        localStem,
        rawGame.c_str(),
        isTatePanel,
        nullptr,
        saveTargetPath,
        sizeof(saveTargetPath)
    );

    if (foundOfflinePath && foundOfflinePath[0] != '\0') {
        if (mqttConfig.ingame_override_existing && showcaseConfig.enabled) {
            // Smart Metadata Override: Core 0 checks `if_none_match_sig` on Showcase (`< 2 ms` `not_modified`),
            // falling back immediately to `foundOfflinePath` when up-to-date or if Showcase is unreachable.
            startInGameShowcaseSession(
                cleanSystem,
                rawGame,
                rawTitle,
                foundOfflinePath,
                saveTargetPath,
                /*localOnly=*/false
            );
            return;
        }

        if (core::drawing::DmdMediaMeta::hasDmdzExtension(foundOfflinePath)) {
            LOGI(
                "RetroFrontend",
                "Offline lossless In-Game Showcase DMDZ detected on SD: %s (cycle=%s, 0 network calls)",
                foundOfflinePath,
                mqttConfig.ingame_cycle_mode.c_str()
            );
            startInGameShowcaseSession(
                cleanSystem,
                rawGame,
                rawTitle,
                foundOfflinePath,
                (mqttConfig.ingame_save_to_sd && saveTargetPath[0] != '\0') ? saveTargetPath : nullptr,
                /*localOnly=*/true
            );
            return;
        }

        cancelInGameShowcaseSession();
        copySafeCStr(m_offlineShowcaseGifPath, sizeof(m_offlineShowcaseGifPath), foundOfflinePath);
        m_offlineShowcaseState.hasOfflineGif = true;
        m_offlineShowcaseState.gameStartedAtMs =
            (m_gameStartedAtMs != 0U) ? m_gameStartedAtMs : ((millis() == 0U) ? 1U : millis());
        setOfflineGifPinning(true);
        LOGI(
            "RetroFrontend",
            "Offline In-Game Showcase GIF detected on SD: %s (cycle=%s, 0 network calls)",
            m_offlineShowcaseGifPath,
            mqttConfig.ingame_cycle_mode.c_str()
        );
        return;
    }

    if (showcaseConfig.enabled) {
        startInGameShowcaseSession(
            cleanSystem,
            rawGame,
            rawTitle,
            nullptr,
            (mqttConfig.ingame_save_to_sd && saveTargetPath[0] != '\0') ? saveTargetPath : nullptr,
            /*localOnly=*/false
        );
    } else {
        cancelInGameShowcaseSession();
    }
}

void FrontendSyncEngine::startInGameShowcaseSession(
    const String& cleanSystem,
    const String& rawGame,
    const String& rawTitle,
    const char* existingOfflinePath,
    const char* saveTargetPath,
    bool localOnly
) {
    if (!mqttConfig.ingame_showcase_enabled ||
        rawGame.length() == 0 ||
        (!localOnly && !showcaseConfig.enabled)) {
        cancelInGameShowcaseSession();
        return;
    }

    uint32_t tok = m_playSessionToken.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_wantsInGameDisplay.store(false, std::memory_order_release);
    m_pendingCardsAfterShowcase.store(false, std::memory_order_release);
    m_readyWakeupHint.store(false, std::memory_order_release);
    m_offlineGifFallbackPending.store(false, std::memory_order_release);
    m_webUiYieldedJobToken.store(0U, std::memory_order_release);
    m_webUiResumeRetryAtMs = 0U;
    if (m_inGameEngine) {
        m_inGameEngine->clearFrame();
    }

    m_remoteSyncDispatched = !localOnly;
    m_localDmdzSessionActive = localOnly;
    m_jobSeq.fetch_add(1, std::memory_order_acq_rel);
    copySafeCStr(m_jobSlot.system, sizeof(m_jobSlot.system), cleanSystem.c_str());
    copySafeCStr(m_jobSlot.game, sizeof(m_jobSlot.game), rawGame.c_str());
    copySafeCStr(m_jobSlot.title, sizeof(m_jobSlot.title), rawTitle.c_str());
    copySafeCStr(m_jobSlot.offlinePath, sizeof(m_jobSlot.offlinePath), existingOfflinePath ? existingOfflinePath : "");
    copySafeCStr(m_jobSlot.saveTargetPath, sizeof(m_jobSlot.saveTargetPath), saveTargetPath ? saveTargetPath : "");
    m_jobSlot.token = tok;
    m_jobSlot.gameStartedMs = (m_gameStartedAtMs != 0U) ? m_gameStartedAtMs : ((millis() == 0U) ? 1U : millis());
    m_jobSlot.active = true;
    m_jobSlot.cancelRemote = false;
    m_jobSlot.localOnly = localOnly;
    m_jobSeq.fetch_add(1, std::memory_order_release);

    m_workerWakeLatch.store(true, std::memory_order_seq_cst);
    ensureShowcaseWorkerRunning();
}

void FrontendSyncEngine::cancelInGameShowcaseSession(bool allowWorkerSpawn) {
    m_wantsInGameDisplay.store(false, std::memory_order_release);
    m_pendingCardsAfterShowcase.store(false, std::memory_order_release);
    m_readyWakeupHint.store(false, std::memory_order_release);
    m_offlineGifFallbackPending.store(false, std::memory_order_release);
    m_webUiYieldedJobToken.store(0U, std::memory_order_release);
    m_webUiResumeRetryAtMs = 0U;
    if (!m_remoteSyncDispatched && !m_localDmdzSessionActive) {
        return;
    }
    const bool wasRemote = m_remoteSyncDispatched;
    m_remoteSyncDispatched = false;
    m_localDmdzSessionActive = false;

    uint32_t tok = m_playSessionToken.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (m_inGameEngine) {
        m_inGameEngine->clearFrame();
    }
    m_jobSeq.fetch_add(1, std::memory_order_acq_rel);
    m_jobSlot.token = tok;
    m_jobSlot.gameStartedMs = 0U;
    m_jobSlot.active = false;
    m_jobSlot.cancelRemote = wasRemote;
    m_jobSlot.localOnly = false;
    m_jobSlot.system[0] = '\0';
    m_jobSlot.game[0] = '\0';
    m_jobSlot.title[0] = '\0';
    m_jobSlot.offlinePath[0] = '\0';
    m_jobSlot.saveTargetPath[0] = '\0';
    m_jobSeq.fetch_add(1, std::memory_order_release);

    if (wasRemote && allowWorkerSpawn) {
        m_workerWakeLatch.store(true, std::memory_order_seq_cst);
        ensureShowcaseWorkerRunning();
    }
}

bool FrontendSyncEngine::ensureStreamScratchAllocated() {
    if (m_streamIoScratch != nullptr &&
        m_streamIoScratchCap >= engines::showcase::ShowcaseStreamPlayer::MIN_SESSION_SCRATCH_BYTES) {
        return true;
    }
    if (m_streamIoScratch) {
        free(m_streamIoScratch);
        m_streamIoScratch = nullptr;
        m_streamIoScratchCap = 0U;
    }
#if defined(ESP32)
    const bool hasPsram = syncHasPsram();
#if SHOWCASE_PLAYER_SUPPORT_PSRAM_PRELOAD
    if (hasPsram) {
        m_streamIoScratch = static_cast<char*>(
            heap_caps_malloc(STREAM_SESSION_SCRATCH_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        );
        if (m_streamIoScratch) {
            m_streamIoScratchCap = STREAM_SESSION_SCRATCH_BYTES;
            m_streamIoScratch[0] = '\0';
            return true;
        }
    }
#else
    (void)hasPsram;
#endif
    if (!hasPsram) {
        const size_t free8 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        const size_t largest8 = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (free8 < (STREAM_SESSION_SCRATCH_BYTES + 8192U) || largest8 < STREAM_SESSION_SCRATCH_BYTES) {
            return false;
        }
    }
#endif
    m_streamIoScratch = static_cast<char*>(malloc(STREAM_SESSION_SCRATCH_BYTES));
    if (!m_streamIoScratch) {
        return false;
    }
    m_streamIoScratchCap = STREAM_SESSION_SCRATCH_BYTES;
    m_streamIoScratch[0] = '\0';
    return true;
}

void FrontendSyncEngine::freeStreamIoScratch() {
    if (m_streamIoScratch) {
        free(m_streamIoScratch);
        m_streamIoScratch = nullptr;
    }
    m_streamIoScratchCap = 0U;
}

void FrontendSyncEngine::freeStreamBuffersSafely() {
    m_wantsInGameDisplay.store(false, std::memory_order_release);
    if (m_inGameEngine) {
        m_inGameEngine->streamPlayer().resetCore1StreamState();
        m_inGameEngine->clearFrame();
        m_inGameEngine->waitRenderBlitQuiescent();
#if defined(ESP32) && !defined(UNIT_TEST)
        for (int i = 0; i < 50 && m_inGameEngine->isDisplayEngaged(); ++i) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        vTaskDelay(pdMS_TO_TICKS(18));
#endif
        m_inGameEngine->streamPlayer().releaseAll();
    }
    freeStreamIoScratch();
}

void FrontendSyncEngine::freeCatalogPsramCache() {
    if (m_cachedCatalogPsram) {
        free(m_cachedCatalogPsram);
        m_cachedCatalogPsram = nullptr;
    }
    m_cachedCatalogLen = 0U;
    m_cachedCatalogPath[0] = '\0';
}

void FrontendSyncEngine::deleteAllShowcaseQueueHttp(
    const char* resolvedServerUrl,
    const char* syncClientId
) {
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!resolvedServerUrl || !syncClientId || syncClientId[0] == '\0') return;
    char host[96] = "";
    uint16_t port = 8890;
    if (!net::parseEndpointHostAndPort(resolvedServerUrl, 8890, host, sizeof(host), port, nullptr)) return;
    if (!net::ShowcaseDiscovery::resolveHostInPlace(host, sizeof(host), port)) return;

    char deletePath[128];
    const int n = snprintf(
        deletePath,
        sizeof(deletePath),
        "/api/v1/clients/%s/queue",
        syncClientId
    );
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(deletePath)) return;
    net::sendHttpDeleteOneShotAbort(host, port, deletePath, 800U, 300U);
#else
    (void)resolvedServerUrl;
    (void)syncClientId;
#endif
}

void FrontendSyncEngine::engageInGameDisplayForStream(uint32_t expectedToken, bool hasPsram) {
#if defined(ESP32) && !defined(UNIT_TEST)
    if (m_inGameEngine) {
        m_inGameEngine->setActiveCardMode(SyncCardMode::None);
        m_inGameEngine->requestPipelineReeval();
    }
    if (!hasPsram && m_inGameEngine) {
        // Pause GifEngine on Core 1 so it frees ~22-30 KB internal SRAM before SPSC ring allocation
        m_wantsInGameDisplay.store(true, std::memory_order_release);
        const uint32_t waitT0 = millis();
        while (!m_inGameEngine->isDisplayEngaged() &&
               (millis() - waitT0) < 120U &&
               !m_workerStopRequested.load(std::memory_order_acquire) &&
               m_playSessionToken.load(std::memory_order_acquire) == expectedToken) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
#else
    (void)expectedToken;
    (void)hasPsram;
#endif
}

bool FrontendSyncEngine::waitBetweenShowcaseCycles(
    uint32_t jobToken,
    uint32_t pauseMs,
    bool hasPsram,
    bool& outYieldedForWebUi
) {
#if defined(ESP32) && !defined(UNIT_TEST)
    // Wait for any chained post-Showcase Records / RetroAchievements cards to complete BEFORE
    // starting the Marquee dwell countdown so Showcase never cuts off Records mid-display.
    const uint32_t cardWaitT0 = millis();
    while (!m_workerStopRequested.load(std::memory_order_acquire) &&
           m_playSessionToken.load(std::memory_order_acquire) == jobToken &&
           (m_pendingCardsAfterShowcase.load(std::memory_order_acquire) ||
            m_wantsSyncCardDisplay.load(std::memory_order_acquire)) &&
           (millis() - cardWaitT0) < 45000U) {
        if (!hasPsram && (WebUiSyncEngine::isRequested() || WebUiSyncEngine::isReadyForServing())) {
            outYieldedForWebUi = true;
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    const uint32_t pauseT0 = millis();
    while (!m_workerStopRequested.load(std::memory_order_acquire) &&
           m_playSessionToken.load(std::memory_order_acquire) == jobToken &&
           (millis() - pauseT0) < pauseMs) {
        if (!hasPsram && (WebUiSyncEngine::isRequested() || WebUiSyncEngine::isReadyForServing())) {
            outYieldedForWebUi = true;
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return !m_workerStopRequested.load(std::memory_order_acquire) &&
           m_playSessionToken.load(std::memory_order_acquire) == jobToken;
#else
    (void)jobToken;
    (void)pauseMs;
    (void)hasPsram;
    (void)outYieldedForWebUi;
    return false;
#endif
}

bool FrontendSyncEngine::streamReadyItemOnce(
    const char* resolvedServerUrl,
    const char* syncClientId,
    const char* itemId,
    uint32_t jobToken,
    uint16_t expectedW,
    uint16_t expectedH,
    uint32_t configuredStreamMs,
    const char* persistSdTargetPath,
    bool* outPersistedToSd,
    bool* outYieldedForWebUi
) {
    if (outYieldedForWebUi) {
        *outYieldedForWebUi = false;
    }
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!resolvedServerUrl || !itemId || itemId[0] == '\0' || !m_inGameEngine) return false;
    if (!ensureStreamScratchAllocated()) {
        LOGW("RetroFrontend", "Insufficient memory for %ux%u In-Game Showcase stream; keeping marquee.", expectedW, expectedH);
        return false;
    }

    char streamPath[224];
    const int pathLen = snprintf(
        streamPath,
        sizeof(streamPath),
        "/api/v1/games/stream/%s.rgb565.stream?purge=false&codec=dmdz2",
        itemId
    );
    if (pathLen <= 0 || static_cast<size_t>(pathLen) >= sizeof(streamPath)) {
        return false;
    }

    m_inGameEngine->resetStreamTelemetry();

    const bool hasPsram = syncHasPsram();
    struct StreamCallbackCtx {
        FrontendSyncEngine* self;
        uint32_t expectedToken;
        bool hasPsram;
        bool yieldedForWebUi;
    } cbCtx{this, jobToken, hasPsram, false};

    auto checkStopFn = [](void* rawCtx) -> net::StreamStopReason {
        auto* c = static_cast<StreamCallbackCtx*>(rawCtx);
        if (c->self->m_workerStopRequested.load(std::memory_order_acquire) ||
            c->self->m_playSessionToken.load(std::memory_order_acquire) != c->expectedToken) {
            return net::StreamStopReason::Deactivated;
        }
        if (!c->hasPsram && WebUiSyncEngine::isRequested()) {
            c->yieldedForWebUi = true;
            return net::StreamStopReason::WebUiYield;
        }
        return net::StreamStopReason::Continue;
    };

    engines::showcase::ShowcaseStreamRunOptions runOpts{};
    runOpts.baseServerUrl = resolvedServerUrl;
    runOpts.streamPath = streamPath;
    runOpts.clientId = (syncClientId && syncClientId[0] != '\0') ? syncClientId : "esp32_games_sync";
    runOpts.logTag = "RetroFrontend";
    runOpts.surfaceForReadOnlyCheck = m_inGameEngine->surface();
    runOpts.ioScratch = m_streamIoScratch;
    runOpts.ioScratchCap = m_streamIoScratchCap;
    runOpts.panelWidth = expectedW;
    runOpts.panelHeight = expectedH;
    runOpts.preStreamCardWaitMs = 0U;
    runOpts.cardStartedAtMs = 0U;
    runOpts.maxStreamMs = std::min<uint32_t>(300000U, std::max<uint32_t>(12000U, configuredStreamMs + 6000U));
    runOpts.hasPsram = hasPsram;
    runOpts.purgeOnComplete = false;
    runOpts.waitFirstFrameBeforeLive = true; // Late Preemption: never interrupt marquee unless Frame 0 is buffered!
    runOpts.persistSdTargetPath = persistSdTargetPath;
    runOpts.outPersistedToSd = outPersistedToSd;
    runOpts.userCtx = &cbCtx;
    runOpts.checkStop = checkStopFn;
    runOpts.onTcpClosedBeforeLive = [](void* rawCtx) {
        auto* c = static_cast<StreamCallbackCtx*>(rawCtx);
        c->self->freeStreamIoScratch();
    };
    runOpts.onBeforeLiveStream = [](void* rawCtx) {
        auto* c = static_cast<StreamCallbackCtx*>(rawCtx);
        c->self->engageInGameDisplayForStream(c->expectedToken, c->hasPsram);
    };
    runOpts.onEnterLiveStream = [](void* rawCtx) {
        auto* c = static_cast<StreamCallbackCtx*>(rawCtx);
        c->self->m_wantsInGameDisplay.store(true, std::memory_order_release);
    };
    runOpts.onExitLiveStream = [](void* rawCtx) {
        auto* c = static_cast<StreamCallbackCtx*>(rawCtx);
        if (c->self->m_inGameEngine) {
            c->self->m_inGameEngine->waitRenderBlitQuiescent();
        }
    };

    const bool ok = m_inGameEngine->streamPlayer().runStreamSession(runOpts);
    if (!ok) {
        m_wantsInGameDisplay.store(false, std::memory_order_release);
    }
    if (outYieldedForWebUi) {
        *outYieldedForWebUi = cbCtx.yieldedForWebUi;
    }
    return ok;
#else
    (void)resolvedServerUrl;
    (void)syncClientId;
    (void)itemId;
    (void)jobToken;
    (void)expectedW;
    (void)expectedH;
    (void)configuredStreamMs;
    (void)persistSdTargetPath;
    if (outPersistedToSd) {
        *outPersistedToSd = false;
    }
    return false;
#endif
}

bool FrontendSyncEngine::playLocalSdDmdzOnce(
    const char* localSdPath,
    uint32_t jobToken,
    uint16_t expectedW,
    uint16_t expectedH,
    uint32_t configuredStreamMs,
    uint32_t preDwellWaitMs,
    uint32_t dwellStartedAtMs,
    bool* outYieldedForWebUi
) {
    if (outYieldedForWebUi) {
        *outYieldedForWebUi = false;
    }
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!localSdPath || localSdPath[0] == '\0' || !m_inGameEngine) {
        return false;
    }
    m_inGameEngine->resetStreamTelemetry();

    const bool hasPsram = syncHasPsram();
    struct LocalCallbackCtx {
        FrontendSyncEngine* self;
        uint32_t expectedToken;
        bool hasPsram;
        bool yieldedForWebUi;
    } cbCtx{this, jobToken, hasPsram, false};

    auto checkStopFn = [](void* rawCtx) -> net::StreamStopReason {
        auto* c = static_cast<LocalCallbackCtx*>(rawCtx);
        if (c->self->m_workerStopRequested.load(std::memory_order_acquire) ||
            c->self->m_playSessionToken.load(std::memory_order_acquire) != c->expectedToken) {
            return net::StreamStopReason::Deactivated;
        }
        if (!c->hasPsram && WebUiSyncEngine::isRequested()) {
            c->yieldedForWebUi = true;
            return net::StreamStopReason::WebUiYield;
        }
        return net::StreamStopReason::Continue;
    };

    engines::showcase::ShowcaseStreamRunOptions runOpts{};
    runOpts.logTag = "RetroFrontend";
    runOpts.surfaceForReadOnlyCheck = m_inGameEngine->surface();
    runOpts.panelWidth = expectedW;
    runOpts.panelHeight = expectedH;
    runOpts.preStreamCardWaitMs = preDwellWaitMs;
    runOpts.cardStartedAtMs = dwellStartedAtMs;
    runOpts.maxStreamMs = std::min<uint32_t>(300000U, std::max<uint32_t>(12000U, configuredStreamMs + 15000U));
    runOpts.hasPsram = hasPsram;
    runOpts.purgeOnComplete = false;
    runOpts.waitFirstFrameBeforeLive = true;
    runOpts.userCtx = &cbCtx;
    runOpts.checkStop = checkStopFn;
    runOpts.onBeforeLiveStream = [](void* rawCtx) {
        auto* c = static_cast<LocalCallbackCtx*>(rawCtx);
        c->self->engageInGameDisplayForStream(c->expectedToken, c->hasPsram);
    };
    runOpts.onEnterLiveStream = [](void* rawCtx) {
        auto* c = static_cast<LocalCallbackCtx*>(rawCtx);
        c->self->m_wantsInGameDisplay.store(true, std::memory_order_release);
    };
    runOpts.onExitLiveStream = [](void* rawCtx) {
        auto* c = static_cast<LocalCallbackCtx*>(rawCtx);
        if (c->self->m_inGameEngine) {
            c->self->m_inGameEngine->waitRenderBlitQuiescent();
        }
    };

    const bool ok = m_inGameEngine->streamPlayer().runLocalSdSession(localSdPath, runOpts);
    if (!ok) {
        m_wantsInGameDisplay.store(false, std::memory_order_release);
    }
    if (outYieldedForWebUi) {
        *outYieldedForWebUi = cbCtx.yieldedForWebUi;
    }
    return ok;
#else
    (void)localSdPath;
    (void)jobToken;
    (void)expectedW;
    (void)expectedH;
    (void)configuredStreamMs;
    (void)preDwellWaitMs;
    (void)dwellStartedAtMs;
    return false;
#endif
}

void FrontendSyncEngine::showcaseWorkerTaskFunc(void* param) {
    FrontendSyncEngine* self = static_cast<FrontendSyncEngine*>(param);
    if (self) {
        for (;;) {
            self->showcaseWorkerLoop();
            self->m_showcaseWorkerHandle = nullptr;
            self->m_workerExited.store(true, std::memory_order_seq_cst);
            // Dekker/CAS handoff: if Core 1 set `m_workerWakeLatch` while we were leaving `showcaseWorkerLoop()`,
            // reclaim `m_workerExited` and continue on this existing stack so zero jobs are ever orphaned!
            if (self->m_workerStopRequested.load(std::memory_order_acquire) ||
                !self->m_workerWakeLatch.load(std::memory_order_seq_cst)) {
                break;
            }
            bool expectedExited = true;
            if (!self->m_workerExited.compare_exchange_strong(expectedExited, false, std::memory_order_seq_cst)) {
                break;
            }
            self->m_showcaseWorkerHandle = xTaskGetCurrentTaskHandle();
            self->m_workerWakeLatch.store(false, std::memory_order_release);
        }
    }
    vTaskDelete(nullptr);
}

void FrontendSyncEngine::showcaseWorkerLoop() {
#if defined(ESP32) && !defined(UNIT_TEST)
    static constexpr uint32_t INGAME_QUEUE_READY_TIMEOUT_MS = 120000U;
    static constexpr uint32_t PIXELCADE_SESSION_IDLE_MS = 15000U;
    static constexpr uint32_t NON_PSRAM_WORKER_IDLE_MS = 15000U;
    uint32_t lastHealthProbeMs = 0;
    uint32_t lastCheckedCfgGen = 0;
    uint8_t consecutiveHealthFailures = 0;
    bool currentShowcaseOnline = false;
    uint32_t lastProcessedJobToken = 0;
    uint32_t lastPurgedAtToken = 0;
    uint32_t lastProcessedArtReqId = 0;
    uint32_t lastArtActivityMs = 0;
    uint32_t lastWorkerBusyMs = millis() == 0U ? 1U : millis();
    bool remoteSyncDirtyOnWorker = false;

    std::unique_ptr<net::SecureHttpSession> pixelcadeSession;

    char activeQueueServerUrl[112] = "";
    char activeQueueClientId[48] = "";
    char activeQueueId[48] = "";

    auto cleanupActiveQueue = [&]() {
        if (remoteSyncDirtyOnWorker && activeQueueClientId[0] != '\0') {
            deleteAllShowcaseQueueHttp(activeQueueServerUrl, activeQueueClientId);
            remoteSyncDirtyOnWorker = false;
            activeQueueId[0] = '\0';
            lastPurgedAtToken = m_playSessionToken.load(std::memory_order_acquire);
        }
    };

    auto readWorkerCfg = [&](WorkerConfigSlot& out) {
        for (int i = 0; i < 4; ++i) {
            uint32_t s1 = m_cfgSeq.load(std::memory_order_acquire);
            if ((s1 & 1U) != 0U) continue;
            out = m_workerCfg;
            uint32_t s2 = m_cfgSeq.load(std::memory_order_acquire);
            if (s1 == s2) {
                return;
            }
        }
        out = m_workerCfg;
    };

    auto readJobSlot = [&](InGameJobSlot& out) {
        for (int i = 0; i < 4; ++i) {
            uint32_t s1 = m_jobSeq.load(std::memory_order_acquire);
            if ((s1 & 1U) != 0U) continue;
            out = m_jobSlot;
            uint32_t s2 = m_jobSeq.load(std::memory_order_acquire);
            if (s1 == s2) {
                return;
            }
        }
        out = m_jobSlot;
    };

    auto readArtJobSlot = [&](ArtDownloadJobSlot& out) {
        for (int i = 0; i < 4; ++i) {
            uint32_t s1 = m_artJobSeq.load(std::memory_order_acquire);
            if ((s1 & 1U) != 0U) continue;
            out = m_artJobSlot;
            uint32_t s2 = m_artJobSeq.load(std::memory_order_acquire);
            if (s1 == s2) {
                return;
            }
        }
        out = m_artJobSlot;
    };

    while (!m_workerStopRequested.load(std::memory_order_acquire)) {
        WorkerConfigSlot wcfg;
        readWorkerCfg(wcfg);
        uint32_t curCfgGen = m_cfgGen.load(std::memory_order_acquire);

        uint32_t nowMs = millis();
        bool hasPsram = syncHasPsram();

        // Release idle keep-alive TLS socket on WebUI request, non-PSRAM, or after 15s idle
        if (pixelcadeSession) {
            if (!hasPsram ||
                WebUiSyncEngine::isRequested() ||
                WebUiSyncEngine::isReadyForServing() ||
                (lastArtActivityMs > 0U && (nowMs - lastArtActivityMs) >= PIXELCADE_SESSION_IDLE_MS)) {
                pixelcadeSession.reset();
            }
        }

        // 1. Process pending Pixelcade marquee/system artwork job FIRST (before any periodic Showcase HTTP health probe
        //    or In-Game Showcase stream) so local SD wheel navigation on `esp32dev` NEVER stalls behind a 1.2s network probe!
        const bool ranArtJob = [&]() __attribute__((noinline)) -> bool {
            ArtDownloadJobSlot artJob;
            readArtJobSlot(artJob);
            if (artJob.active && artJob.reqId != 0U && artJob.reqId != lastProcessedArtReqId) {
                lastProcessedArtReqId = artJob.reqId;
                if (artJob.reqId == m_activeArtReqId.load(std::memory_order_acquire) &&
                    !m_workerStopRequested.load(std::memory_order_acquire)) {
                    processWorkerArtJob(artJob, pixelcadeSession, lastArtActivityMs);
                }
                if (!hasPsram) {
                    pixelcadeSession.reset();
                }
                return true;
            }
            return false;
        }();
        if (ranArtJob) {
            lastWorkerBusyMs = millis() == 0U ? 1U : millis();
            // Re-check immediately if user scrolled to another game while this lookup ran
            continue;
        }

        // 2. Periodic / config-triggered Showcase MQTT broker discovery
        const uint32_t probeIntervalMs = currentShowcaseOnline
            ? (hasPsram ? 12000U : 30000U)
            : ((!hasPsram && consecutiveHealthFailures >= 2) ? 15000U : 5000U);
        bool needProbe = (curCfgGen != lastCheckedCfgGen) ||
                         (lastHealthProbeMs == 0) ||
                         ((nowMs - lastHealthProbeMs) >= probeIntervalMs);
        if (needProbe) {
            [&]() __attribute__((noinline)) {
                // Zero-HTTP-socket fast path: while our raw MQTT TCP session to Showcase is actively
                // connected (verified by MQTT PINGREQ/PINGRESP keepalive), skip redundant 12s HTTP
                // /api/v1/health probes so zero extra sockets or heap allocations occur during wheel browsing!
                if (curCfgGen == lastCheckedCfgGen &&
                    currentShowcaseOnline &&
                    wcfg.mqttEnabled && wcfg.showcaseEnabled && wcfg.useShowcaseBroker &&
                    m_externalMqttConnected.load(std::memory_order_acquire)) {
                    bool sbFromShowcase = false;
                    char sbHost[96] = "";
                    uint16_t sbPort = 1883;
                    bool sbProbedOnce = false;
                    readSharedBrokerState(sbFromShowcase, sbHost, sizeof(sbHost), sbPort, sbProbedOnce);
                    if (sbFromShowcase && sbHost[0] != '\0') {
                        consecutiveHealthFailures = 0;
                        lastHealthProbeMs = nowMs == 0 ? 1 : nowMs;
                        net::ShowcaseDiscovery::touchVerifiedHost(sbHost, 8890);
                        return;
                    }
                }

                if (!hasPsram &&
                    (WebUiSyncEngine::isRequested() ||
                     WebUiSyncEngine::isReadyForServing() ||
                     NetworkBudget::isBulkTransferActive() ||
                     NetworkBudget::getDmdNetActivity() != NetworkBudget::DmdNetActivity::Idle)) {
                    // Fast zero-socket cache reuse when `MediaShowcaseBase` already verified the Showcase host
                    if (wcfg.mqttEnabled && wcfg.showcaseEnabled && wcfg.useShowcaseBroker && strlen(wcfg.showcaseUrl) >= 8) {
                        char cachedUrl[112] = "";
                        char cachedHost[64] = "";
                        uint16_t cachedPort = 8890;
                        bool cachedOnline = false;
                        if (net::ShowcaseDiscovery::peekCachedUrlStatus(
                                wcfg.showcaseUrl,
                                cachedUrl,
                                sizeof(cachedUrl),
                                cachedHost,
                                sizeof(cachedHost),
                                cachedPort,
                                cachedOnline,
                                nullptr,
                                0) &&
                            cachedOnline && !net::ShowcaseDiscovery::isAutoDiscoverableHost(cachedHost)) {
                            consecutiveHealthFailures = 0;
                            currentShowcaseOnline = true;
                            lastCheckedCfgGen = curCfgGen;
                            lastHealthProbeMs = nowMs == 0 ? 1 : nowMs;
                            writeSharedBrokerState(true, cachedHost, 1883, true);
                        }
                    }
                } else {
                    lastCheckedCfgGen = curCfgGen;
                    lastHealthProbeMs = nowMs == 0 ? 1 : nowMs;

                    if (wcfg.mqttEnabled && wcfg.showcaseEnabled && wcfg.useShowcaseBroker &&
                        WiFi.status() == WL_CONNECTED && strlen(wcfg.showcaseUrl) >= 8) {
                        char baseServerUrl[112] = "";
                        char resolvedShowcaseHost[96] = "";
                        uint16_t cachedPort = 8890;
                        bool cachedOnline = false;
                        bool healthOk = false;
                        String brokerHost;
                        uint16_t brokerPort = 1883;

                        // Zero-socket fast path when `MediaShowcaseBase` already holds a fresh verified lease
                        if (!hasPsram &&
                            net::ShowcaseDiscovery::peekCachedUrlStatus(
                                wcfg.showcaseUrl,
                                baseServerUrl,
                                sizeof(baseServerUrl),
                                resolvedShowcaseHost,
                                sizeof(resolvedShowcaseHost),
                                cachedPort,
                                cachedOnline,
                                nullptr,
                                0,
                                60000U) &&
                            cachedOnline && !net::ShowcaseDiscovery::isAutoDiscoverableHost(resolvedShowcaseHost)) {
                            brokerHost = String(resolvedShowcaseHost);
                            brokerPort = 1883;
                            healthOk = true;
                        } else if (resolveBaseServerUrl(wcfg.showcaseUrl, baseServerUrl, sizeof(baseServerUrl), resolvedShowcaseHost, sizeof(resolvedShowcaseHost))) {
                            net::SecureHttpOptions hOpts;
                            hOpts.ownerId = net::OWNER_INGAME_SYNC;
                            hOpts.requestTimeoutMs = 1200;
                            hOpts.keepAlive = false;
                            auto hResp = net::SecureHttpClient::get(String(baseServerUrl) + "/api/v1/health", hOpts);
                            if (hResp.ok()) {
                                healthOk = parseShowcaseHealthBrokerStream(
                                    hResp.stream(),
                                    resolvedShowcaseHost,
                                    brokerHost,
                                    brokerPort
                                );
                                hResp.consume();
                            }
                        }

                        if (healthOk) {
                            consecutiveHealthFailures = 0;
                            currentShowcaseOnline = true;
                            writeSharedBrokerState(true, brokerHost.c_str(), brokerPort, true);
                        } else {
                            if (consecutiveHealthFailures < 10) consecutiveHealthFailures++;
                            if (!currentShowcaseOnline || consecutiveHealthFailures >= 2) {
                                currentShowcaseOnline = false;
                                writeSharedBrokerState(false, wcfg.localBroker, wcfg.localPort, true);
                            }
                        }
                    } else {
                        consecutiveHealthFailures = 0;
                        currentShowcaseOnline = false;
                        writeSharedBrokerState(false, wcfg.localBroker, wcfg.localPort, true);
                    }
                }
            }();
        }

        // 3. Check for pending In-Game Showcase launch or cancellation (isolated stack frame)
        [&]() __attribute__((noinline)) {
        InGameJobSlot job;
        readJobSlot(job);
        if (job.token != lastProcessedJobToken) {
            lastWorkerBusyMs = millis() == 0U ? 1U : millis();
            // Guarantee zero mbedTLS DRAM overlap with In-Game Showcase video/card streaming!
            pixelcadeSession.reset();
            cleanupActiveQueue();
            freeStreamBuffersSafely();
            lastProcessedJobToken = job.token;

            uint16_t targetW = m_inGameEngine ? m_inGameEngine->surfaceWidth() : wcfg.panelW;
            uint16_t targetH = m_inGameEngine ? m_inGameEngine->surfaceHeight() : wcfg.panelH;
            if (targetW < 32) targetW = 128;
            if (targetH < 16) targetH = 32;

            char baseServerUrl[112] = "";
            char resolvedShowcaseHost[96] = "";
            char syncClientId[48] = "";
            const bool targetResolved =
                wcfg.mqttEnabled && wcfg.showcaseEnabled &&
                WiFi.status() == WL_CONNECTED && strlen(wcfg.showcaseUrl) >= 8 &&
                resolveBaseServerUrl(wcfg.showcaseUrl, baseServerUrl, sizeof(baseServerUrl), resolvedShowcaseHost, sizeof(resolvedShowcaseHost));
            if (targetResolved) {
                net::ShowcaseDiscovery::formatClientId("games", targetW, targetH, true, syncClientId, sizeof(syncClientId));
            }

            if (!job.active && job.cancelRemote && job.token != lastPurgedAtToken && targetResolved) {
                deleteAllShowcaseQueueHttp(baseServerUrl, syncClientId);
                lastPurgedAtToken = job.token;
            }

            if (job.active && wcfg.ingameShowcaseEnabled && job.game[0] != '\0') {
                if (!hasPsram && (WebUiSyncEngine::isRequested() || WebUiSyncEngine::isReadyForServing())) {
                    m_webUiYieldedJobToken.store(job.token, std::memory_order_release);
                    lastProcessedJobToken = 0U;
                    return;
                }
                auto computeEstStreamMs = [](const WorkerConfigSlot& cfg) -> uint32_t {
                    uint32_t est =
                        (cfg.includeCardIntro ? 8000U : 0U) +
                        (cfg.jacketPanorama ? 5000U : 0U) +
                        (cfg.marqueePanorama ? 5000U : 0U) +
                        (static_cast<uint32_t>(cfg.snapshotPanoramaCount) * 5000U) +
                        (cfg.showVideo ? (static_cast<uint32_t>(cfg.videoMaxDurationS) * 1000U) : 0U);
                    return (est < 12000U) ? 12000U : est;
                };

                auto runOfflineFallbackOnWorker = [&](const char* offlinePath) -> bool {
                    if (!offlinePath || offlinePath[0] == '\0' ||
                        m_workerStopRequested.load(std::memory_order_acquire) ||
                        m_playSessionToken.load(std::memory_order_acquire) != job.token) {
                        return true;
                    }
                    if (core::drawing::DmdMediaMeta::hasDmdzExtension(offlinePath)) {
                        bool firstCycle = true;
                        bool anyCycleSucceeded = false;
                        bool yieldedForWebUi = false;
                        while (!m_workerStopRequested.load(std::memory_order_acquire) &&
                               m_playSessionToken.load(std::memory_order_acquire) == job.token) {
                            const uint32_t estStreamMs = computeEstStreamMs(wcfg);
                            bool cycleWebUiYield = false;
                            const bool playedOk = playLocalSdDmdzOnce(
                                offlinePath,
                                job.token,
                                targetW,
                                targetH,
                                estStreamMs,
                                firstCycle ? 3500U : 0U,
                                firstCycle ? job.gameStartedMs : 0U,
                                &cycleWebUiYield
                            );
                            if (playedOk) {
                                anyCycleSucceeded = true;
                            }
                            firstCycle = false;
                            if (cycleWebUiYield) {
                                yieldedForWebUi = true;
                                break;
                            }
                            if (m_workerStopRequested.load(std::memory_order_acquire) ||
                                m_playSessionToken.load(std::memory_order_acquire) != job.token) {
                                break;
                            }
                            if (!playedOk && !anyCycleSucceeded) {
                                break;
                            }
                            readWorkerCfg(wcfg);
                            const bool isLoopMode = (strcasecmp(wcfg.cycleMode, "loop") == 0);
                            const bool isAltMode = (strcasecmp(wcfg.cycleMode, "alternating") == 0);
                            if (isLoopMode && playedOk) {
                                continue;
                            } else if (isAltMode || (isLoopMode && !playedOk)) {
                                if (playedOk) {
                                    m_pendingCardsAfterShowcase.store(true, std::memory_order_release);
                                }
                                m_wantsInGameDisplay.store(false, std::memory_order_release);
                                const uint32_t pauseMs = isAltMode
                                    ? (static_cast<uint32_t>(wcfg.marqueeIntervalSec) * 1000U)
                                    : 5000U;
                                if (!waitBetweenShowcaseCycles(job.token, pauseMs, hasPsram, yieldedForWebUi)) {
                                    break;
                                }
                                continue;
                            } else {
                                if (playedOk) {
                                    m_pendingCardsAfterShowcase.store(true, std::memory_order_release);
                                }
                                break;
                            }
                        }
                        freeStreamBuffersSafely();
                        if (yieldedForWebUi &&
                            !m_workerStopRequested.load(std::memory_order_acquire) &&
                            m_playSessionToken.load(std::memory_order_acquire) == job.token) {
                            m_webUiYieldedJobToken.store(job.token, std::memory_order_release);
                            lastProcessedJobToken = 0U;
                            return true;
                        }
                        if (!anyCycleSucceeded &&
                            !m_workerStopRequested.load(std::memory_order_acquire) &&
                            m_playSessionToken.load(std::memory_order_acquire) == job.token) {
                            return false;
                        }
                        return true;
                    } else {
                        m_offlineGifFallbackSeq.fetch_add(1U, std::memory_order_acq_rel);
                        copySafeCStr(m_offlineGifFallbackSlot.gifPath, sizeof(m_offlineGifFallbackSlot.gifPath), offlinePath);
                        m_offlineGifFallbackSlot.token = job.token;
                        m_offlineGifFallbackSeq.fetch_add(1U, std::memory_order_release);
                        m_offlineGifFallbackPending.store(true, std::memory_order_release);
                        return true;
                    }
                };

                bool handledLocally = false;
                if (job.localOnly && job.offlinePath[0] != '\0') {
                    handledLocally = runOfflineFallbackOnWorker(job.offlinePath);
                    if (!handledLocally && targetResolved) {
                        LOGW(
                            "RetroFrontend",
                            "Local SD Showcase DMDZ '%s' unreadable; falling back to live Showcase stream.",
                            job.offlinePath
                        );
                    }
                }

                if (handledLocally || (job.localOnly && !targetResolved)) {
                    // Offline playback succeeded (or Showcase is offline)
                } else if (!targetResolved) {
                    if (job.offlinePath[0] != '\0') {
                        LOGI(
                            "RetroFrontend",
                            "Showcase unreachable for override check; playing local SD media '%s'",
                            job.offlinePath
                        );
                        (void)runOfflineFallbackOnWorker(job.offlinePath);
                    }
                } else {
                    char existingSig[28] = "";
                    if (!job.localOnly && job.offlinePath[0] != '\0') {
                        (void)ensureStreamScratchAllocated();
                        (void)core::drawing::DmdMediaMeta::readEmbeddedRenderSigFromSd(
                            job.offlinePath,
                            existingSig,
                            sizeof(existingSig),
                            reinterpret_cast<uint8_t*>(m_streamIoScratch),
                            m_streamIoScratchCap
                        );
                    }

                    // Arm active queue target BEFORE POST so a quick (<100ms) game exit still purges the sync slot
                    copySafeCStr(activeQueueServerUrl, sizeof(activeQueueServerUrl), baseServerUrl);
                    copySafeCStr(activeQueueClientId, sizeof(activeQueueClientId), syncClientId);
                    activeQueueId[0] = '\0';
                    remoteSyncDirtyOnWorker = true;

                    net::SecureHttpOptions qOpts;
                    qOpts.ownerId = net::OWNER_INGAME_SYNC;
                    qOpts.requestTimeoutMs = (job.offlinePath[0] != '\0') ? 1800 : 3500;
                    qOpts.keepAlive = false;

                    char readyItemId[80] = "";
                    char serverTargetRelpath[128] = "";
                    bool enqueuedOk = false;
                    bool isNotModified = false;
                    int postHttpStatus = 0;
                    [&]() __attribute__((noinline)) {
                        MqttConfig reqMqttCfg;
                        reqMqttCfg.card_style_source = wcfg.cardStyleSource;
                        reqMqttCfg.include_card_intro = wcfg.includeCardIntro;
                        reqMqttCfg.card_layout = wcfg.cardLayout;
                        reqMqttCfg.card_theme = wcfg.cardTheme;
                        reqMqttCfg.show_poster = wcfg.showPoster;
                        reqMqttCfg.show_synopsis = wcfg.showSynopsis;
                        reqMqttCfg.text_scroll_speed = wcfg.textScrollSpeed;
                        reqMqttCfg.jacket_panorama = wcfg.jacketPanorama;
                        reqMqttCfg.marquee_panorama = wcfg.marqueePanorama;
                        reqMqttCfg.snapshot_panorama_count = wcfg.snapshotPanoramaCount;
                        reqMqttCfg.show_video = wcfg.showVideo;
                        reqMqttCfg.video_max_duration_s = wcfg.videoMaxDurationS;
                        reqMqttCfg.video_fps = wcfg.videoFps;
                        reqMqttCfg.video_mode = wcfg.videoMode;
                        reqMqttCfg.color_boost = wcfg.colorBoost;

                        String postBody = buildShowcaseQueueRequestJson(
                            reqMqttCfg,
                            String(job.system),
                            String(job.game),
                            targetW,
                            targetH,
                            String(wcfg.lang),
                            String(job.title),
                            (existingSig[0] != '\0') ? existingSig : nullptr
                        );

                        char endpointUrl[192];
                        snprintf(endpointUrl, sizeof(endpointUrl), "%s/api/v1/clients/%s/queue/async", baseServerUrl, syncClientId);

                        auto qResp = net::SecureHttpClient::post(endpointUrl, "application/json", postBody, qOpts);
                        postHttpStatus = qResp.statusCode();
                        if (qResp.ok()) {
                            StaticJsonDocument<256> qFilter;
                            qFilter["queue_id"] = true;
                            qFilter["status"] = true;
                            qFilter["item_id"] = true;
                            qFilter["target_relpath"] = true;
                            qFilter["item"]["queue_id"] = true;
                            qFilter["item"]["status"] = true;
                            qFilter["item"]["item_id"] = true;
                            qFilter["item"]["target_relpath"] = true;

                            StaticJsonDocument<512> qDoc;
                            if (deserializeJson(qDoc, qResp.stream(), DeserializationOption::Filter(qFilter)) == DeserializationError::Ok) {
                                const char* topStatus = qDoc["status"] | "";
                                JsonVariantConst itemVar = qDoc.containsKey("item")
                                    ? qDoc["item"].as<JsonVariantConst>()
                                    : qDoc.as<JsonVariantConst>();
                                const char* qId = itemVar["queue_id"] | "";
                                const char* qStatus = itemVar["status"] | "";
                                const char* qItemId = itemVar["item_id"] | "";
                                const char* qRelpath = itemVar["target_relpath"] | (qDoc["target_relpath"] | "");

                                if (strcmp(topStatus, "not_modified") == 0 || strcmp(qStatus, "not_modified") == 0) {
                                    isNotModified = true;
                                } else if (qId[0] != '\0') {
                                    copySafeCStr(activeQueueId, sizeof(activeQueueId), qId);
                                    if (qRelpath[0] != '\0') {
                                        copySafeCStr(serverTargetRelpath, sizeof(serverTargetRelpath), qRelpath);
                                    }
                                    if ((strcmp(qStatus, "ready") == 0 || strcmp(qStatus, "playing") == 0) && qItemId[0] != '\0') {
                                        copySafeCStr(readyItemId, sizeof(readyItemId), qItemId);
                                    }
                                    enqueuedOk = true;
                                }
                            }
                        }
                    }();

                    if (isNotModified && job.offlinePath[0] != '\0') {
                        remoteSyncDirtyOnWorker = false;
                        LOGI(
                            "RetroFrontend",
                            "Local SD Showcase '%s' matches signature '%s' (not_modified); playing locally.",
                            job.offlinePath,
                            existingSig
                        );
                        runOfflineFallbackOnWorker(job.offlinePath);
                    } else if (!enqueuedOk) {
                        LOGW("RetroFrontend", "Failed to enqueue In-Game Showcase for '%s' (%s): HTTP %d; keeping marquee.", job.game, job.system, postHttpStatus);
                        if (postHttpStatus >= 400) {
                            remoteSyncDirtyOnWorker = false;
                        } else {
                            cleanupActiveQueue();
                        }
                        if (job.offlinePath[0] != '\0') {
                            runOfflineFallbackOnWorker(job.offlinePath);
                        }
                    } else {
                        if (m_playSessionToken.load(std::memory_order_acquire) != job.token ||
                            m_workerStopRequested.load(std::memory_order_acquire)) {
                            cleanupActiveQueue();
                        } else {
                            // Wait for async preparation while marquee stays undisturbed on the DMD
                            qOpts.requestTimeoutMs = 3500;
                            uint32_t waitStartMs = millis();
                            bool endedWithoutStreamableItem = false;
                            while (readyItemId[0] == '\0' &&
                                   !m_workerStopRequested.load(std::memory_order_acquire) &&
                                   m_playSessionToken.load(std::memory_order_acquire) == job.token &&
                                   (millis() - waitStartMs) < INGAME_QUEUE_READY_TIMEOUT_MS) {
                                for (int w = 0; w < 15; ++w) {
                                    if (m_workerStopRequested.load(std::memory_order_acquire) ||
                                        m_playSessionToken.load(std::memory_order_acquire) != job.token ||
                                        m_readyWakeupHint.exchange(false, std::memory_order_acq_rel)) {
                                        break;
                                    }
                                    vTaskDelay(pdMS_TO_TICKS(50));
                                }
                                if (m_workerStopRequested.load(std::memory_order_acquire) ||
                                    m_playSessionToken.load(std::memory_order_acquire) != job.token) {
                                    break;
                                }

                                bool keepPolling = true;
                                [&]() __attribute__((noinline)) {
                                    char pollUrl[192];
                                    snprintf(pollUrl, sizeof(pollUrl), "%s/api/v1/clients/%s/queue", baseServerUrl, syncClientId);
                                    auto pResp = net::SecureHttpClient::get(pollUrl, qOpts);
                                    if (pResp.ok()) {
                                        StaticJsonDocument<160> pFilter;
                                        pFilter["items"][0]["queue_id"] = true;
                                        pFilter["items"][0]["status"] = true;
                                        pFilter["items"][0]["item_id"] = true;
                                        pFilter["items"][0]["target_relpath"] = true;

                                        StaticJsonDocument<768> pDoc;
                                        if (deserializeJson(pDoc, pResp.stream(), DeserializationOption::Filter(pFilter)) == DeserializationError::Ok) {
                                            JsonArrayConst itemsArr = pDoc["items"].as<JsonArrayConst>();
                                            bool foundInQueue = false;
                                            for (JsonObjectConst it : itemsArr) {
                                                const char* itQid = it["queue_id"] | "";
                                                if (strcmp(itQid, activeQueueId) == 0) {
                                                    foundInQueue = true;
                                                    const char* st = it["status"] | "";
                                                    const char* iid = it["item_id"] | "";
                                                    const char* relp = it["target_relpath"] | "";
                                                    if (relp[0] != '\0' && serverTargetRelpath[0] == '\0') {
                                                        copySafeCStr(serverTargetRelpath, sizeof(serverTargetRelpath), relp);
                                                    }
                                                    if ((strcmp(st, "ready") == 0 || strcmp(st, "playing") == 0) && iid[0] != '\0') {
                                                        copySafeCStr(readyItemId, sizeof(readyItemId), iid);
                                                    } else if (strcmp(st, "error") == 0) {
                                                        foundInQueue = false;
                                                    }
                                                    break;
                                                }
                                            }
                                            if (!foundInQueue) {
                                                keepPolling = false;
                                                endedWithoutStreamableItem = true;
                                            }
                                        }
                                    }
                                }();
                                if (!keepPolling) break;
                            }

                            if (readyItemId[0] == '\0' &&
                                !m_workerStopRequested.load(std::memory_order_acquire) &&
                                m_playSessionToken.load(std::memory_order_acquire) == job.token) {
                                if (endedWithoutStreamableItem) {
                                    LOGW(
                                        "RetroFrontend",
                                        "In-Game Showcase preparation ended without streamable package for '%s' (%s); keeping marquee.",
                                        job.game,
                                        job.system
                                    );
                                } else {
                                    LOGW(
                                        "RetroFrontend",
                                        "In-Game Showcase preparation timed out after %u s for '%s' (%s); aborting remote worker and keeping marquee.",
                                        static_cast<unsigned>(INGAME_QUEUE_READY_TIMEOUT_MS / 1000U),
                                        job.game,
                                        job.system
                                    );
                                }
                                cleanupActiveQueue();
                                if (job.offlinePath[0] != '\0') {
                                    runOfflineFallbackOnWorker(job.offlinePath);
                                }
                            } else {
                                char finalPersistPath[128] = "";
                                if (job.saveTargetPath[0] != '\0') {
                                    if (!engines::PixelcadeArtResolver::buildCanonicalOfflineShowcaseSavePath(
                                            job.system,
                                            "",
                                            "",
                                            job.game,
                                            targetH > targetW,
                                            (serverTargetRelpath[0] != '\0') ? serverTargetRelpath : nullptr,
                                            finalPersistPath,
                                            sizeof(finalPersistPath))) {
                                        copySafeCStr(finalPersistPath, sizeof(finalPersistPath), job.saveTargetPath);
                                    } else if (serverTargetRelpath[0] == '\0') {
                                        copySafeCStr(finalPersistPath, sizeof(finalPersistPath), job.saveTargetPath);
                                    }
                                }

                                const uint32_t sessionCfgGen = m_cfgGen.load(std::memory_order_acquire);
                                bool savedOnSdThisSession = false;
                                bool anyOnlineCycleSucceeded = false;
                                bool yieldedForWebUi = false;
                                bool staleReadyItem = false;
                                uint8_t consecutiveOnlineFails = 0U;
                                // Stream ready item according to configured cycle mode (`once`, `loop`, `alternating`)
                                while (readyItemId[0] != '\0' &&
                                       !m_workerStopRequested.load(std::memory_order_acquire) &&
                                       m_playSessionToken.load(std::memory_order_acquire) == job.token &&
                                       m_cfgGen.load(std::memory_order_acquire) == sessionCfgGen) {
                                    const uint32_t estStreamMs = computeEstStreamMs(wcfg);
                                    bool playedOk = false;
                                    bool cycleWebUiYield = false;
                                    if (savedOnSdThisSession && finalPersistPath[0] != '\0') {
                                        playedOk = playLocalSdDmdzOnce(
                                            finalPersistPath,
                                            job.token,
                                            targetW,
                                            targetH,
                                            estStreamMs,
                                            0U,
                                            0U,
                                            &cycleWebUiYield
                                        );
                                    } else {
                                        bool persistedNow = false;
                                        playedOk = streamReadyItemOnce(
                                            baseServerUrl,
                                            syncClientId,
                                            readyItemId,
                                            job.token,
                                            targetW,
                                            targetH,
                                            estStreamMs,
                                            (finalPersistPath[0] != '\0') ? finalPersistPath : nullptr,
                                            &persistedNow,
                                            &cycleWebUiYield
                                        );
                                        if (persistedNow) {
                                            if (job.offlinePath[0] != '\0' &&
                                                finalPersistPath[0] != '\0' &&
                                                strcasecmp(job.offlinePath, finalPersistPath) != 0) {
                                                SdLockGuard rmGuard(pdMS_TO_TICKS(500));
                                                if (rmGuard && sd.exists(finalPersistPath) && sd.exists(job.offlinePath)) {
                                                    sd.remove(job.offlinePath);
                                                }
                                                copySafeCStr(job.offlinePath, sizeof(job.offlinePath), finalPersistPath);
                                            }
                                            savedOnSdThisSession = true;
                                            cleanupActiveQueue();
                                        }
                                    }
                                    if (playedOk) {
                                        anyOnlineCycleSucceeded = true;
                                        consecutiveOnlineFails = 0U;
                                    } else if (!savedOnSdThisSession && consecutiveOnlineFails < 255U) {
                                        ++consecutiveOnlineFails;
                                    }
                                    if (cycleWebUiYield) {
                                        yieldedForWebUi = true;
                                        break;
                                    }
                                    if (m_workerStopRequested.load(std::memory_order_acquire) ||
                                        m_playSessionToken.load(std::memory_order_acquire) != job.token) {
                                        break;
                                    }
                                    if (!playedOk && !anyOnlineCycleSucceeded) {
                                        break;
                                    }
                                    if (!playedOk && !savedOnSdThisSession && consecutiveOnlineFails >= 2U) {
                                        staleReadyItem = true;
                                        break;
                                    }

                                    readWorkerCfg(wcfg);
                                    const bool isLoopMode = (strcasecmp(wcfg.cycleMode, "loop") == 0);
                                    const bool isAltMode = (strcasecmp(wcfg.cycleMode, "alternating") == 0);
                                    if (isLoopMode && playedOk) {
                                        continue;
                                    } else if (isAltMode || (isLoopMode && !playedOk)) {
                                        // Chain Records/RA right after Showcase, then hold Pixelcade marquee for marqueeIntervalSec
                                        if (playedOk) {
                                            m_pendingCardsAfterShowcase.store(true, std::memory_order_release);
                                        }
                                        m_wantsInGameDisplay.store(false, std::memory_order_release);
                                        const uint32_t pauseMs = isAltMode
                                            ? (static_cast<uint32_t>(wcfg.marqueeIntervalSec) * 1000U)
                                            : 5000U;
                                        if (!waitBetweenShowcaseCycles(job.token, pauseMs, hasPsram, yieldedForWebUi)) {
                                            break;
                                        }
                                        continue;
                                    } else {
                                        // `once`: chain Records/RA once, then release display back to marquee and clean up queue item
                                        if (playedOk) {
                                            m_pendingCardsAfterShowcase.store(true, std::memory_order_release);
                                        }
                                        break;
                                    }
                                }
                                cleanupActiveQueue();
                                freeStreamBuffersSafely();
                                if (yieldedForWebUi &&
                                    !m_workerStopRequested.load(std::memory_order_acquire) &&
                                    m_playSessionToken.load(std::memory_order_acquire) == job.token) {
                                    m_webUiYieldedJobToken.store(job.token, std::memory_order_release);
                                    lastProcessedJobToken = 0U;
                                } else if (staleReadyItem &&
                                           !m_workerStopRequested.load(std::memory_order_acquire) &&
                                           m_playSessionToken.load(std::memory_order_acquire) == job.token) {
                                    if (job.offlinePath[0] != '\0') {
                                        (void)runOfflineFallbackOnWorker(job.offlinePath);
                                    } else {
                                        lastProcessedJobToken = 0U;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        }();

        if (!hasPsram) {
            const bool urgentSramYield =
                NetworkBudget::isOtaUpdateActive() ||
                WebUiSyncEngine::isRequested() ||
                WebUiSyncEngine::isReadyForServing();
            if (urgentSramYield) {
                break;
            }
            const bool shouldExitIdle = [&]() __attribute__((noinline)) -> bool {
                const bool offlineGifPinned =
                    m_offlineGifPinActive.load(std::memory_order_acquire) ||
                    m_offlineGifFallbackPending.load(std::memory_order_acquire);
                if (!offlineGifPinned && (millis() - lastWorkerBusyMs) < NON_PSRAM_WORKER_IDLE_MS) {
                    return false;
                }
                InGameJobSlot latestJob;
                readJobSlot(latestJob);
                ArtDownloadJobSlot latestArt;
                readArtJobSlot(latestArt);
                const bool brokerCheckSettled =
                    offlineGifPinned ||
                    !(wcfg.mqttEnabled && wcfg.showcaseEnabled && wcfg.useShowcaseBroker) ||
                    currentShowcaseOnline ||
                    (consecutiveHealthFailures >= 2);
                const bool pendingCancel =
                    latestJob.cancelRemote && (latestJob.token != lastProcessedJobToken);
                const bool pendingArt =
                    latestArt.active && latestArt.reqId != 0U && (latestArt.reqId != lastProcessedArtReqId);
                if (m_workerWakeLatch.exchange(false, std::memory_order_acq_rel)) {
                    lastWorkerBusyMs = millis() == 0U ? 1U : millis();
                    return false;
                }
                return !latestJob.active &&
                       !pendingCancel &&
                       !pendingArt &&
                       brokerCheckSettled &&
                       lastCheckedCfgGen == m_cfgGen.load(std::memory_order_acquire);
            }();
            if (shouldExitIdle) {
                break;
            }
        }

        for (int slice = 0; slice < 20; ++slice) {
            if (m_workerStopRequested.load(std::memory_order_acquire)) {
                break;
            }
            if (m_workerWakeLatch.exchange(false, std::memory_order_acq_rel)) {
                lastWorkerBusyMs = millis() == 0U ? 1U : millis();
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }

    pixelcadeSession.reset();
    cleanupActiveQueue();
    freeStreamBuffersSafely();
#endif
}

void FrontendSyncEngine::setOfflineGifPinning(bool enabled) {
    const bool pin = enabled && !syncHasPsram();
    m_offlineGifPinActive.store(pin, std::memory_order_release);
    if (gif) {
        gif->setKeepDecoderWarm(pin);
    }
    if (m_inGameEngine) {
        m_inGameEngine->setPreserveGifDmaBudget(pin);
    }
    if (m_celebrationEngine) {
        m_celebrationEngine->setPreserveGifDmaBudget(pin);
    }
}

bool FrontendSyncEngine::hasEligibleSyncCards() const {
    if (!isGamePlaying || !m_hasSessionSyncMeta || !m_inGameEngine) {
        return false;
    }
    const bool canShowHof = mqttConfig.sync_show_hiscores && (m_sessionSyncMeta.hiscoreCount > 0U);
    const bool canShowRa = mqttConfig.sync_show_ra && (m_sessionSyncMeta.ra.valid != 0U) && (m_sessionSyncMeta.ra.total > 0U);
    return canShowHof || canShowRa;
}

void FrontendSyncEngine::resetSyncCardCycle() {
    m_wantsSyncCardDisplay.store(false, std::memory_order_release);
    m_pendingCardsAfterShowcase.store(false, std::memory_order_release);
    m_hasSessionSyncMeta = false;
    m_syncCardsCompletedOnce = false;
    m_syncCardPhaseStartedMs = 0;
    m_lastSyncCardCycleEndedMs = 0;
    m_currentSyncCardPhase = SyncCardMode::None;
    m_sessionSyncMeta = SyncMetaPayloadPod{};
    if (m_inGameEngine) {
        m_inGameEngine->clearSyncMeta();
    }
}

void FrontendSyncEngine::updateSyncCardCycle() {
    if (!isGamePlaying || !m_hasSessionSyncMeta || !m_inGameEngine) {
        m_pendingCardsAfterShowcase.store(false, std::memory_order_release);
        if (m_currentSyncCardPhase != SyncCardMode::None || m_wantsSyncCardDisplay.load(std::memory_order_acquire)) {
            m_currentSyncCardPhase = SyncCardMode::None;
            m_wantsSyncCardDisplay.store(false, std::memory_order_release);
            if (m_inGameEngine) {
                m_inGameEngine->setActiveCardMode(SyncCardMode::None);
            }
        }
        return;
    }

    // If a live DMDZ Showcase stream or Offline Showcase GIF is currently playing, yield card mode to Showcase
    if (m_wantsInGameDisplay.load(std::memory_order_acquire) || m_offlineShowcaseState.isPlayingOfflineGif) {
        if (m_currentSyncCardPhase != SyncCardMode::None) {
            m_currentSyncCardPhase = SyncCardMode::None;
            m_inGameEngine->setActiveCardMode(SyncCardMode::None);
            m_wantsSyncCardDisplay.store(false, std::memory_order_release);
            m_syncCardsCompletedOnce = true;
            m_lastSyncCardCycleEndedMs = millis();
        }
        return;
    }

    const bool canShowHof = mqttConfig.sync_show_hiscores && (m_sessionSyncMeta.hiscoreCount > 0U);
    const bool canShowRa = mqttConfig.sync_show_ra && (m_sessionSyncMeta.ra.valid != 0U) && (m_sessionSyncMeta.ra.total > 0U);
    if (!canShowHof && !canShowRa) {
        m_pendingCardsAfterShowcase.store(false, std::memory_order_release);
        if (m_currentSyncCardPhase != SyncCardMode::None || m_wantsSyncCardDisplay.load(std::memory_order_acquire)) {
            m_currentSyncCardPhase = SyncCardMode::None;
            m_inGameEngine->setActiveCardMode(SyncCardMode::None);
            m_wantsSyncCardDisplay.store(false, std::memory_order_release);
        }
        return;
    }

    const uint32_t now = millis();
    const uint32_t cardDurMs = static_cast<uint32_t>(constrain(mqttConfig.sync_card_duration_sec, 5, 20)) * 1000UL;

    if (m_currentSyncCardPhase == SyncCardMode::None) {
        const bool chainedAfterShowcase = m_pendingCardsAfterShowcase.exchange(false, std::memory_order_acq_rel);
        if (!chainedAfterShowcase) {
            // Keep the initial Pixelcade marquee visible for at least 3.5s after game launch
            if (m_gameStartedAtMs != 0U && (now - m_gameStartedAtMs) < 3500UL) {
                return;
            }
            // When local SD Showcase (GIF or DMDZ) owns the game loop, chain Records/RA right after
            // Showcase finishes instead of running a second drifting timer that collides with Showcase.
            const bool localShowcaseOwnsCycle = m_offlineShowcaseState.hasOfflineGif || m_localDmdzSessionActive;
            if (localShowcaseOwnsCycle) {
                if (m_syncCardsCompletedOnce || m_gameStartedAtMs == 0U || (now - m_gameStartedAtMs) < 20000UL) {
                    return;
                }
            }
            if (m_syncCardsCompletedOnce) {
                if (!mqttConfig.ingame_cycle_mode.equalsIgnoreCase("loop") &&
                    !mqttConfig.ingame_cycle_mode.equalsIgnoreCase("alternating")) {
                    return;
                }
                const uint32_t intervalMs = static_cast<uint32_t>(constrain(mqttConfig.ingame_marquee_interval_sec, 5, 600)) * 1000UL;
                if (m_lastSyncCardCycleEndedMs != 0U && (now - m_lastSyncCardCycleEndedMs) < intervalMs) {
                    return;
                }
            }
        }
        m_currentSyncCardPhase = canShowHof ? SyncCardMode::HallOfFame : SyncCardMode::RetroAchievements;
        m_syncCardPhaseStartedMs = now;
        m_inGameEngine->setActiveCardMode(m_currentSyncCardPhase);
        m_wantsSyncCardDisplay.store(true, std::memory_order_release);
        return;
    }

    if ((now - m_syncCardPhaseStartedMs) >= cardDurMs) {
        if (m_currentSyncCardPhase == SyncCardMode::HallOfFame && canShowRa) {
            m_currentSyncCardPhase = SyncCardMode::RetroAchievements;
            m_syncCardPhaseStartedMs = now;
            m_inGameEngine->setActiveCardMode(SyncCardMode::RetroAchievements);
            m_wantsSyncCardDisplay.store(true, std::memory_order_release);
        } else {
            m_currentSyncCardPhase = SyncCardMode::None;
            m_inGameEngine->setActiveCardMode(SyncCardMode::None);
            m_wantsSyncCardDisplay.store(false, std::memory_order_release);
            m_syncCardsCompletedOnce = true;
            m_lastSyncCardCycleEndedMs = now;
            // Anchor offline GIF dwell after Records/RA finishes so Marquee gets its full interval
            if (m_offlineShowcaseState.hasOfflineGif) {
                m_offlineShowcaseState.lastCycleEndedMs = (now == 0U) ? 1U : now;
            }
        }
    }
}

void FrontendSyncEngine::resetOfflineShowcaseCycle(bool restoreMarqueeIfPlaying) {
    const bool wasPlayingOffline = m_offlineShowcaseState.isPlayingOfflineGif;
    m_offlineShowcaseState = engines::OfflineShowcaseCycleState{};
    m_offlineShowcaseGifPath[0] = '\0';
    setOfflineGifPinning(false);
    if (restoreMarqueeIfPlaying && wasPlayingOffline && isGamePlaying) {
        restoreActivePresenterOrFallback(/*tryMarqueeFirst=*/true);
    }
}

void FrontendSyncEngine::updateOfflineShowcaseCycle() {
    if (!m_offlineShowcaseState.hasOfflineGif || !gif) {
        return;
    }
    const uint32_t now = (millis() == 0U) ? 1U : millis();
    const bool syncPreempting =
        m_wantsSyncCardDisplay.load(std::memory_order_acquire) ||
        m_wantsInGameDisplay.load(std::memory_order_acquire) ||
        m_pendingCardsAfterShowcase.load(std::memory_order_acquire) ||
        (m_inGameEngine && m_inGameEngine->isDisplayEngaged());
    const engines::OfflineShowcaseCycleAction action =
        engines::PixelcadeArtResolver::stepOfflineShowcaseCycle(
            m_offlineShowcaseState,
            now,
            gif->completedLoops(),
            isGamePlaying,
            syncPreempting,
            m_workerCfg.cycleMode,
            m_workerCfg.marqueeIntervalSec,
            3500U
        );

    if (action == engines::OfflineShowcaseCycleAction::StartOfflineGif) {
        if (m_offlineShowcaseGifPath[0] != '\0' && gif->playGif(m_offlineShowcaseGifPath)) {
            m_offlineShowcaseState.consecutiveOpenFailures = 0U;
            if (message) {
                message->deactivate();
            }
            LOGI("RetroFrontend", "Playing Offline In-Game Showcase GIF: %s", m_offlineShowcaseGifPath);
        } else {
            LOGW("RetroFrontend", "Failed to open Offline Showcase GIF %s; restoring marquee.", m_offlineShowcaseGifPath);
            m_offlineShowcaseState.isPlayingOfflineGif = false;
            m_offlineShowcaseState.lastCycleEndedMs = now;
            if (m_offlineShowcaseState.consecutiveOpenFailures < 255U) {
                m_offlineShowcaseState.consecutiveOpenFailures++;
            }
            if (!m_offlineShowcaseState.completedOnce && m_offlineShowcaseState.consecutiveOpenFailures >= 3U) {
                m_offlineShowcaseState.hasOfflineGif = false;
                setOfflineGifPinning(false);
            }
            restoreActivePresenterOrFallback(/*tryMarqueeFirst=*/true);
        }
    } else if (action == engines::OfflineShowcaseCycleAction::RestoreMarquee) {
        if (m_activeMarqueePath[0] != '\0') {
            LOGI("RetroFrontend", "Offline Showcase cycle completed; restoring marquee %s", m_activeMarqueePath);
        }
        if (hasEligibleSyncCards()) {
            m_pendingCardsAfterShowcase.store(true, std::memory_order_release);
        }
        restoreActivePresenterOrFallback(/*tryMarqueeFirst=*/true);
    }
}

bool FrontendSyncEngine::handleCompanionEvent(const String& jsonPayload) {
    StaticJsonDocument<1024> doc;
    if (deserializeJson(doc, jsonPayload) != DeserializationError::Ok) {
        return false;
    }
    const char* status = doc["status"] | "";
    if (strcmp(status, "sync_meta") == 0) {
        hasReceivedAnyEvent = true;
        if (!isGamePlaying || !m_inGameEngine) {
            return true;
        }
        SyncMetaPayloadPod meta{};
        copySafeCStr(meta.system, sizeof(meta.system), cleanSystemName(String(doc["system"] | "")).c_str());
        copySafeCStr(meta.game, sizeof(meta.game), doc["game"] | "");
        copySafeCStr(meta.title, sizeof(meta.title), doc["title"] | "");
        copySafeCStr(meta.lang, sizeof(meta.lang), m_systemLang.c_str());
        meta.showHiscores = mqttConfig.sync_show_hiscores ? 1U : 0U;
        meta.showRa = mqttConfig.sync_show_ra ? 1U : 0U;
        meta.cardDurationSec = static_cast<uint8_t>(constrain(mqttConfig.sync_card_duration_sec, 5, 20));

        if (doc["hiscores"].is<JsonArrayConst>()) {
            JsonArrayConst hsArr = doc["hiscores"].as<JsonArrayConst>();
            uint8_t idx = 0;
            for (JsonObjectConst hObj : hsArr) {
                if (idx >= 5U) break;
                const char* sc = hObj["score"] | "";
                if (sc[0] == '\0') continue;
                meta.hiscores[idx].rank = static_cast<uint8_t>(hObj["rank"] | (idx + 1U));
                copySafeCStr(meta.hiscores[idx].tag, sizeof(meta.hiscores[idx].tag), hObj["tag"] | "AAA");
                copySafeCStr(meta.hiscores[idx].score, sizeof(meta.hiscores[idx].score), sc);
                ++idx;
            }
            meta.hiscoreCount = idx;
        }

        if (doc["ra"].is<JsonObjectConst>()) {
            JsonObjectConst raObj = doc["ra"].as<JsonObjectConst>();
            const uint16_t total = static_cast<uint16_t>(raObj["total"] | 0);
            if (total > 0U) {
                meta.ra.unlocked = static_cast<uint16_t>(raObj["unlocked"] | 0);
                meta.ra.total = total;
                meta.ra.points = static_cast<uint32_t>(raObj["points"] | 0);
                meta.ra.hardcore = (raObj["hardcore"] | false) ? 1U : 0U;
                meta.ra.valid = 1U;
                if (raObj["recent"].is<JsonObjectConst>()) {
                    JsonObjectConst recObj = raObj["recent"].as<JsonObjectConst>();
                    copySafeCStr(meta.ra.recentTitle, sizeof(meta.ra.recentTitle), recObj["title"] | "");
                    meta.ra.recentPoints = static_cast<uint16_t>(recObj["pts"] | (recObj["points"] | 0));
                } else {
                    copySafeCStr(meta.ra.recentTitle, sizeof(meta.ra.recentTitle), raObj["recent_title"] | "");
                }
            }
        }

        if (meta.hiscoreCount == 0U && meta.ra.valid == 0U) {
            return true;
        }
        evictHostRotationBeforeSync();
        m_sessionSyncMeta = meta;
        m_hasSessionSyncMeta = true;
        m_syncCardsCompletedOnce = false;
        m_inGameEngine->publishSyncMeta(m_sessionSyncMeta);
        return true;
    }

    if (strcmp(status, "celebrate") == 0) {
        hasReceivedAnyEvent = true;
        if (!mqttConfig.sync_celebrate_events || !m_celebrationEngine) {
            return true;
        }
        evictHostRotationBeforeSync();
        SyncCelebrationPayloadPod celeb{};
        const char* kindStr = doc["kind"] | "achievement";
        celeb.kind = (strcasecmp(kindStr, "highscore") == 0)
            ? SyncCelebrationKind::HighScore
            : SyncCelebrationKind::Achievement;
        celeb.rank = static_cast<uint8_t>(constrain(static_cast<int>(doc["rank"] | 1), 1, 99));
        celeb.points = static_cast<uint16_t>(doc["points"] | (doc["pts"] | 0));
        celeb.hardcore = (doc["hardcore"] | false) ? 1U : 0U;
        copySafeCStr(celeb.system, sizeof(celeb.system), cleanSystemName(String(doc["system"] | "")).c_str());
        copySafeCStr(celeb.game, sizeof(celeb.game), doc["game"] | "");
        copySafeCStr(celeb.title, sizeof(celeb.title), doc["title"] | "");
        copySafeCStr(celeb.tag, sizeof(celeb.tag), doc["tag"] | "AAA");
        copySafeCStr(celeb.score, sizeof(celeb.score), doc["score"] | "");
        copySafeCStr(celeb.lang, sizeof(celeb.lang), m_systemLang.c_str());
        m_celebrationEngine->triggerCelebration(celeb);
        return true;
    }

    return false;
}

bool FrontendSyncEngine::tryPlayMarqueePath(const char* path, uint32_t reqId) {
    if (!gif || !path || path[0] == '\0') {
        if (m_preopenedArtReqId.load(std::memory_order_acquire) != 0U) {
            closePreopenedArtFile();
        }
        return false;
    }
    FsFile localPreopened{};
    FsFile* preopenedPtr = nullptr;
    if (m_preopenedArtReqId.load(std::memory_order_acquire) != 0U) {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (guard) {
            const uint32_t curPreId = m_preopenedArtReqId.load(std::memory_order_acquire);
            if (reqId != 0U && curPreId == reqId && m_preopenedArtFile) {
                moveFsFile(localPreopened, m_preopenedArtFile);
                m_preopenedArtReqId.store(0U, std::memory_order_release);
                preopenedPtr = &localPreopened;
            } else if (curPreId != 0U) {
                if (m_preopenedArtFile) {
                    m_preopenedArtFile.close();
                }
                m_preopenedArtReqId.store(0U, std::memory_order_release);
            }
        }
    }
    const bool ok = gif->playGif(path, preopenedPtr);
    if (localPreopened) {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (guard && localPreopened) {
            localPreopened.close();
        }
    }
    if (!ok) {
        LOGW("RetroFrontend", "GifEngine rejected marquee asset %s; keeping fallback banner.", path);
        return false;
    }
    copySafeCStr(m_activeMarqueePath, sizeof(m_activeMarqueePath), path);
    m_bannerDeferral.onMarqueeDisplayed();
    m_presenterRecovery.onMarqueeDisplayed();
    if (message) {
        message->deactivate();
    }
    return true;
}

void FrontendSyncEngine::showCyanTitleBanner(
    const char* primaryTitle,
    const char* fallbackName,
    bool preserveActiveMarqueePath
) {
    copySafeCStr(m_activeBannerTitle, sizeof(m_activeBannerTitle), primaryTitle ? primaryTitle : "");
    copySafeCStr(m_activeBannerFallback, sizeof(m_activeBannerFallback), fallbackName ? fallbackName : "");
    if (!preserveActiveMarqueePath) {
        m_activeMarqueePath[0] = '\0';
        m_presenterRecovery.reset();
    }

    if (gif) {
        gif->stop();
    }
    if (!message) return;

    const char* src = (m_activeBannerTitle[0] != '\0') ? m_activeBannerTitle : m_activeBannerFallback;
    String clean = formatDisplayTitle(String(src));
    if (clean.length() == 0 && m_activeBannerFallback[0] != '\0' && src != m_activeBannerFallback) {
        clean = formatDisplayTitle(String(m_activeBannerFallback));
    }
    if (clean.length() == 0) {
        clean = "Unknown";
    }

    message->displayArcadeMarquee(clean, 0);
}

void FrontendSyncEngine::restoreActivePresenterOrFallback(bool tryMarqueeFirst) {
    if (!isGamePlaying) {
        return;
    }
    evictHostRotationBeforeSync();
    if (tryMarqueeFirst && m_activeMarqueePath[0] != '\0') {
        if (tryPlayMarqueePath(m_activeMarqueePath)) {
            return;
        }
        LOGW("RetroFrontend", "Marquee reopen failed for %s; holding 3D banner and scheduling retry.", m_activeMarqueePath);
        m_presenterRecovery.armRetry(millis());
        showCyanTitleBanner(m_activeBannerTitle, m_activeBannerFallback, /*preserveActiveMarqueePath=*/true);
        return;
    }
    showCyanTitleBanner(m_activeBannerTitle, m_activeBannerFallback, /*preserveActiveMarqueePath=*/false);
}

void FrontendSyncEngine::prepareOrDeferCyanTitleBanner(
    const char* primaryTitle,
    const char* fallbackName,
    uint32_t reqId,
    bool forceImmediate
) {
    copySafeCStr(m_activeBannerTitle, sizeof(m_activeBannerTitle), primaryTitle ? primaryTitle : "");
    copySafeCStr(m_activeBannerFallback, sizeof(m_activeBannerFallback), fallbackName ? fallbackName : "");

    const bool hasPsram = syncHasPsram();
    const bool hasActivePresenter = (gif && gif->isActive()) || (message && message->isActive());
    bool workerBlocked = false;
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!hasPsram) {
        workerBlocked = WebUiSyncEngine::isRequested() ||
                        WebUiSyncEngine::isReadyForServing() ||
                        NetworkBudget::isOtaUpdateActive();
    }
#endif

    if (m_bannerDeferral.shouldShowImmediateOnEvent(
            reqId,
            millis(),
            hasPsram,
            forceImmediate,
            hasActivePresenter,
            workerBlocked)) {
        showCyanTitleBanner(m_activeBannerTitle, m_activeBannerFallback);
    }
}

void FrontendSyncEngine::scheduleOrDispatchArtJob(
    const char* primaryFolder,
    const char* secondaryFolder,
    const char* query,
    const char* title,
    const char* localStem,
    uint32_t reqId,
    uint32_t negHash,
    bool isSystem,
    bool immediate,
    const char* cleanSystem,
    bool probeOfflineShowcase,
    bool skipArtLookup
) {
    const bool hasPsram = syncHasPsram();
    // Immediate dispatch on game launch ("playing") or on local-SD non-PSRAM boards (`esp32dev`, 0 HTTPS/TLS).
    // On PSRAM boards, wait 140 ms during rapid wheel browsing before firing remote HTTPS GETs.
    if (immediate || !hasPsram) {
        m_hasPendingNetArt = false;
        dispatchAsyncArtJob(
            primaryFolder,
            secondaryFolder,
            query,
            title,
            localStem,
            reqId,
            negHash,
            isSystem,
            cleanSystem,
            probeOfflineShowcase,
            skipArtLookup
        );
        return;
    }

    copySafeCStr(m_pendingNetArtJob.primaryFolder, sizeof(m_pendingNetArtJob.primaryFolder), primaryFolder);
    copySafeCStr(m_pendingNetArtJob.secondaryFolder, sizeof(m_pendingNetArtJob.secondaryFolder), secondaryFolder);
    copySafeCStr(m_pendingNetArtJob.cleanSystem, sizeof(m_pendingNetArtJob.cleanSystem), cleanSystem);
    copySafeCStr(m_pendingNetArtJob.query, sizeof(m_pendingNetArtJob.query), query);
    copySafeCStr(m_pendingNetArtJob.title, sizeof(m_pendingNetArtJob.title), title);
    copySafeCStr(m_pendingNetArtJob.localStem, sizeof(m_pendingNetArtJob.localStem), localStem);
    m_pendingNetArtJob.reqId = reqId;
    m_pendingNetArtJob.negHash = negHash;
    m_pendingNetArtJob.isSystem = isSystem;
    m_pendingNetArtJob.probeOfflineShowcase = probeOfflineShowcase;
    m_pendingNetArtJob.skipArtLookup = skipArtLookup;
    m_pendingNetArtJob.active = true;
    m_pendingNetArtDueMs = millis() + 140U;
    m_hasPendingNetArt = true;
}

void FrontendSyncEngine::dispatchAsyncArtJob(
    const char* primaryFolder,
    const char* secondaryFolder,
    const char* query,
    const char* title,
    const char* localStem,
    uint32_t reqId,
    uint32_t negHash,
    bool isSystem,
    const char* cleanSystem,
    bool probeOfflineShowcase,
    bool skipArtLookup
) {
#if defined(ESP32) && !defined(UNIT_TEST)
    const bool hasPsram = syncHasPsram();
    if (!hasPsram) {
        // Non-PSRAM boards (`esp32dev`) NEVER perform live HTTPS/TLS downloads from GitHub and NEVER
        // block Core 1 on SPI SD directory probes: Core 0 `SyncShowcaseWkr` resolves direct SD files,
        // sorted `_catalog/<folder>.txt` manifests, and `/showcase[_tate]` offline packs asynchronously
        // while Core 1 keeps MQTT PUBACK < 2 ms.
        if ((skipArtLookup && !probeOfflineShowcase) ||
            WebUiSyncEngine::isRequested() ||
            WebUiSyncEngine::isReadyForServing() ||
            NetworkBudget::isOtaUpdateActive()) {
            return;
        }
    } else if (WiFi.status() != WL_CONNECTED && !isSystem) {
        // Offline on PSRAM boards: still allow local SD `_catalog` resolution if present
        bool hasLocalCatalog = false;
        {
            SdLockGuard guard(pdMS_TO_TICKS(250));
            if (guard) {
                char catPath[96];
                if (primaryFolder && primaryFolder[0] != '\0') {
                    snprintf(catPath, sizeof(catPath), "/pixelcade/_catalog/%s.txt", primaryFolder);
                    hasLocalCatalog = sd.exists(catPath);
                    if (!hasLocalCatalog) {
                        snprintf(catPath, sizeof(catPath), "/_catalog/%s.txt", primaryFolder);
                        hasLocalCatalog = sd.exists(catPath);
                    }
                }
                if (!hasLocalCatalog && secondaryFolder && secondaryFolder[0] != '\0') {
                    snprintf(catPath, sizeof(catPath), "/pixelcade/_catalog/%s.txt", secondaryFolder);
                    hasLocalCatalog = sd.exists(catPath);
                    if (!hasLocalCatalog) {
                        snprintf(catPath, sizeof(catPath), "/_catalog/%s.txt", secondaryFolder);
                        hasLocalCatalog = sd.exists(catPath);
                    }
                }
            } else {
                hasLocalCatalog = true;
            }
        }
        if (!hasLocalCatalog) {
            return;
        }
    }

    m_activeArtReqId.store(reqId, std::memory_order_seq_cst);
    m_artJobSeq.fetch_add(1U, std::memory_order_acq_rel);
    copySafeCStr(m_artJobSlot.primaryFolder, sizeof(m_artJobSlot.primaryFolder), primaryFolder);
    copySafeCStr(m_artJobSlot.secondaryFolder, sizeof(m_artJobSlot.secondaryFolder), secondaryFolder);
    copySafeCStr(m_artJobSlot.cleanSystem, sizeof(m_artJobSlot.cleanSystem), cleanSystem);
    copySafeCStr(m_artJobSlot.query, sizeof(m_artJobSlot.query), query);
    copySafeCStr(m_artJobSlot.title, sizeof(m_artJobSlot.title), title);
    copySafeCStr(m_artJobSlot.localStem, sizeof(m_artJobSlot.localStem), localStem);
    m_artJobSlot.reqId = reqId;
    m_artJobSlot.negHash = negHash;
    m_artJobSlot.isSystem = isSystem;
    m_artJobSlot.probeOfflineShowcase = probeOfflineShowcase;
    m_artJobSlot.skipArtLookup = skipArtLookup;
    m_artJobSlot.active = true;
    m_artJobSeq.fetch_add(1U, std::memory_order_release);

    m_workerWakeLatch.store(true, std::memory_order_seq_cst);
    ensureShowcaseWorkerRunning();
#else
    (void)primaryFolder;
    (void)secondaryFolder;
    (void)query;
    (void)title;
    (void)localStem;
    (void)reqId;
    (void)negHash;
    (void)isSystem;
    (void)cleanSystem;
    (void)probeOfflineShowcase;
    (void)skipArtLookup;
#endif
}

namespace {

struct ParsedGameEventPayload {
    String status;
    String gameRaw;
    String titleRaw;
    String systemRaw;
    String typeRaw;
    String romPathRaw;
};

__attribute__((noinline))
bool parseGameEventJsonPayload(const String& jsonPayload, ParsedGameEventPayload& out) {
    StaticJsonDocument<768> doc;
    DeserializationError err = deserializeJson(doc, jsonPayload);
    if (err) {
        LOGE("RetroFrontend", "Failed to parse MQTT JSON payload: %s", err.c_str());
        return false;
    }
    out.status = doc["status"] | "";
    out.gameRaw = doc["game"] | "";
    out.titleRaw = doc["title"] | "";
    out.systemRaw = doc["system"] | "";
    out.typeRaw = doc["type"] | "";
    out.romPathRaw = doc["rom_path"] | (doc["path"] | "");
    return true;
}

#if AM_CAP_PSRAM_FEATURES
__attribute__((noinline))
void probeLocalMarqueeArtOnSd(
    const String& primaryFolder,
    const String& secondaryFolder,
    const String& cleanSystem,
    const char* localStemBuf,
    const char* cleanGameStripped,
    const String& game,
    char* foundArtPath,
    size_t foundArtPathCap
) {
    const bool preferCompactSecondaryOnSd =
        !secondaryFolder.isEmpty() && primaryFolder.equalsIgnoreCase("mame");
    const char* candFolders[4] = {
        cleanSystem.c_str(),
        preferCompactSecondaryOnSd ? secondaryFolder.c_str() : primaryFolder.c_str(),
        preferCompactSecondaryOnSd ? primaryFolder.c_str() : secondaryFolder.c_str(),
        nullptr
    };
    const char* candStems[3] = {
        localStemBuf,
        (cleanGameStripped[0] != '\0' && strcmp(cleanGameStripped, localStemBuf) != 0) ? cleanGameStripped : nullptr,
        (game.length() > 0 && game != localStemBuf && game != cleanGameStripped) ? game.c_str() : nullptr
    };

    for (size_t fi = 0U; fi < 3U && foundArtPath[0] == '\0'; ++fi) {
        const char* fName = candFolders[fi];
        if (!fName || fName[0] == '\0') continue;
        bool dupFolder = false;
        for (size_t prev = 0U; prev < fi; ++prev) {
            if (candFolders[prev] && strcasecmp(candFolders[prev], fName) == 0) {
                dupFolder = true;
                break;
            }
        }
        if (dupFolder) continue;

        char dirCandidates[2][80];
        snprintf(dirCandidates[0], sizeof(dirCandidates[0]), "/pixelcade/%s", fName);
        snprintf(dirCandidates[1], sizeof(dirCandidates[1]), "/%s", fName);

        const char* exts[2] = { ".png", ".gif" };
        for (size_t di = 0U; di < 2U && foundArtPath[0] == '\0'; ++di) {
            if (!sd.exists(dirCandidates[di])) continue;
            for (size_t ei = 0U; ei < 2U && foundArtPath[0] == '\0'; ++ei) {
                for (size_t si = 0U; si < 3U && foundArtPath[0] == '\0'; ++si) {
                    const char* stem = candStems[si];
                    if (!stem || stem[0] == '\0') continue;
                    char probe[192];
                    const int n = snprintf(probe, sizeof(probe), "%s/%s%s", dirCandidates[di], stem, exts[ei]);
                    if (n > 0 && static_cast<size_t>(n) < sizeof(probe) && sd.exists(probe)) {
                        copySafeCStr(foundArtPath, foundArtPathCap, probe);
                        break;
                    }
                }
            }
        }
    }
}

__attribute__((noinline))
void probeLocalOfflineShowcaseOnSd(
    const String& cleanSystem,
    const String& primaryFolder,
    const String& secondaryFolder,
    const char* localStemBuf,
    const char* cleanGameStripped,
    const char* gameRaw,
    bool isTatePanel,
    char* foundOfflineShowcasePath,
    size_t foundOfflineShowcasePathCap
) {
    const bool hasShowcaseYoko = sd.exists("/showcase");
    const bool hasShowcaseTate = isTatePanel && sd.exists("/showcase_tate");
    if (!hasShowcaseYoko && !hasShowcaseTate) {
        return;
    }

    // Keep the 1.5 KB probe path table off loopTask's stack to preserve SD_MMC/FATFS headroom on ESP32-S3.
    struct OfflineProbeTable {
        char paths[12][128];
    };
    std::unique_ptr<OfflineProbeTable> table(new (std::nothrow) OfflineProbeTable());
    if (!table) {
        return;
    }

    const size_t nProbes = engines::PixelcadeArtResolver::buildOfflineShowcaseProbePaths(
        cleanSystem.c_str(),
        primaryFolder.c_str(),
        secondaryFolder.c_str(),
        localStemBuf,
        cleanGameStripped,
        gameRaw,
        isTatePanel,
        table->paths,
        12U
    );
    char lastCheckedParent[80] = "";
    bool lastParentExists = false;
    for (size_t pi = 0U; pi < nProbes; ++pi) {
        const char* candGif = table->paths[pi];
        if (!hasShowcaseTate && strncmp(candGif, "/showcase_tate/", 15) == 0) continue;
        if (!hasShowcaseYoko && strncmp(candGif, "/showcase/", 10) == 0) continue;

        const char* lastSlash = strrchr(candGif, '/');
        if (!lastSlash) continue;
        const size_t parentLen = static_cast<size_t>(lastSlash - candGif);
        if (parentLen == 0U || parentLen >= sizeof(lastCheckedParent)) continue;
        if (strncmp(lastCheckedParent, candGif, parentLen) != 0 ||
            lastCheckedParent[parentLen] != '\0') {
            memcpy(lastCheckedParent, candGif, parentLen);
            lastCheckedParent[parentLen] = '\0';
            lastParentExists = sd.exists(lastCheckedParent);
        }
        if (lastParentExists) {
            char candDmdz[128] = "";
            (void)engines::PixelcadeArtResolver::toDmdzSiblingPath(candGif, candDmdz, sizeof(candDmdz));
            if (candDmdz[0] != '\0' && sd.exists(candDmdz)) {
                copySafeCStr(foundOfflineShowcasePath, foundOfflineShowcasePathCap, candDmdz);
                break;
            }
            if (sd.exists(candGif)) {
                copySafeCStr(foundOfflineShowcasePath, foundOfflineShowcasePathCap, candGif);
                break;
            }
        }
    }
}
#endif

} // namespace

void FrontendSyncEngine::handleGameEvent(const String& jsonPayload, uint32_t reqId) {
    if (jsonPayload.indexOf("\"sync_meta\"") != -1 || jsonPayload.indexOf("\"celebrate\"") != -1) {
        if (handleCompanionEvent(jsonPayload)) {
            return;
        }
    }

    ParsedGameEventPayload parsed;
    if (!parseGameEventJsonPayload(jsonPayload, parsed)) {
        return;
    }

    const char* status = parsed.status.c_str();
    const char* gameRaw = parsed.gameRaw.c_str();
    const char* titleRaw = parsed.titleRaw.c_str();
    const char* systemRaw = parsed.systemRaw.c_str();
    const char* typeRaw = parsed.typeRaw.c_str();
    const char* romPathRaw = parsed.romPathRaw.c_str();

    hasReceivedAnyEvent = true;
    m_pendingConfigShowcaseReload.store(false, std::memory_order_release);

    if (strcmp(status, "stopped") == 0) {
        LOGI("RetroFrontend", "Received stopped event, releasing any In-Game Showcase and keeping last marquee.");
        m_isInLaunchedGame = false;
        cancelInGameShowcaseSession();
        resetSyncCardCycle();
        resetOfflineShowcaseCycle(/*restoreMarqueeIfPlaying=*/true);
        hasPendingEvent = false;
        m_hasPendingNetArt = false;
        return;
    }

    evictHostRotationBeforeSync();

    const bool isPlaying = (strcmp(status, "playing") == 0);
    if (!isPlaying) {
        // Menu navigation ("browsing" or system selection) -> 100% local/async marquee, cancel any previous in-game Showcase
        m_isInLaunchedGame = false;
        cancelInGameShowcaseSession();
        resetSyncCardCycle();
        resetOfflineShowcaseCycle(false);
    }

    String rawSysResolved = extractSystemFromRomPath(systemRaw, romPathRaw);
    String cleanSystem = cleanSystemName(rawSysResolved);
    String cleanGame = cleanSystemName(parsed.gameRaw);

    if (!isPlaying && (strcmp(typeRaw, "system") == 0 || cleanGame.length() == 0 || cleanGame.equalsIgnoreCase(cleanSystem))) {
        handleSystemEvent(cleanSystem.length() > 0 ? cleanSystem : parsed.systemRaw, reqId);
        return;
    }

    isGamePlaying = true;
    waitingDisplayed = false;
    m_presenterRecovery.reset();
    copySafeCStr(m_activeCleanSystem, sizeof(m_activeCleanSystem), cleanSystem.c_str());
    copySafeCStr(m_activeBannerTitle, sizeof(m_activeBannerTitle), titleRaw);
    copySafeCStr(m_activeBannerFallback, sizeof(m_activeBannerFallback), gameRaw);

    if (isPlaying && gameRaw[0] != '\0') {
        m_isInLaunchedGame = true;
        resetSyncCardCycle();
        resetOfflineShowcaseCycle(false);
        m_gameStartedAtMs = (millis() == 0U) ? 1U : millis();
    }

    const String& game = parsed.gameRaw;
    String primaryFolder = mapSystemToPixelcadeFolder(cleanSystem);
    String secondaryFolder = getSecondaryPixelcadeFolder(cleanSystem);

    char localStemBuf[144] = "";
    sanitizeLocalStem(gameRaw, localStemBuf, sizeof(localStemBuf));
    if (localStemBuf[0] == '\0' && titleRaw[0] != '\0') {
        sanitizeLocalStem(titleRaw, localStemBuf, sizeof(localStemBuf));
    }
    copySafeCStr(m_activePrimaryFolder, sizeof(m_activePrimaryFolder), primaryFolder.c_str());
    copySafeCStr(m_activeLocalStem, sizeof(m_activeLocalStem), localStemBuf);

    char cleanGameStripped[144] = "";
    engines::PixelcadeArtResolver::stripRomOrArtExtensionAndTags(gameRaw, cleanGameStripped, sizeof(cleanGameStripped));

    // Fast Core 1 local SD_MMC cache probe ONLY on PSRAM boards (`Waveshare S3` / `N16R8`).
    // On non-PSRAM `esp32dev` (wired SPI SD with up to 25,000 FAT32 LFN entries), all SD probing runs
    // asynchronously on resident Core 0 `SyncShowcaseWkr` so Core 1 never stalls HUB75 or MQTT PUBACKs.
    char foundArtPath[192] = "";
    char foundOfflineShowcasePath[128] = "";
#if AM_CAP_PSRAM_FEATURES
    if (syncHasPsram()) {
        SdLockGuard guard(pdMS_TO_TICKS(250));
        if (guard) {
            probeLocalMarqueeArtOnSd(
                primaryFolder,
                secondaryFolder,
                cleanSystem,
                localStemBuf,
                cleanGameStripped,
                game,
                foundArtPath,
                sizeof(foundArtPath)
            );
            if (isPlaying && mqttConfig.ingame_showcase_enabled && gameRaw[0] != '\0') {
                const bool isTatePanel = (m_panelH > m_panelW);
                probeLocalOfflineShowcaseOnSd(
                    cleanSystem,
                    primaryFolder,
                    secondaryFolder,
                    localStemBuf,
                    cleanGameStripped,
                    gameRaw,
                    isTatePanel,
                    foundOfflineShowcasePath,
                    sizeof(foundOfflineShowcasePath)
                );
            }
        }
    }
#endif

    if (reqId != currentRequestId) return;

    const bool hasPsram = syncHasPsram();
    if (isPlaying && gameRaw[0] != '\0') {
        if (hasPsram) {
            engageOfflineShowcaseMedia(
                foundOfflineShowcasePath,
                cleanSystem,
                parsed.gameRaw,
                parsed.titleRaw,
                primaryFolder.c_str(),
                localStemBuf
            );
        } else if (!mqttConfig.ingame_showcase_enabled) {
            cancelInGameShowcaseSession();
        }
    }

    if (foundArtPath[0] != '\0' && tryPlayMarqueePath(foundArtPath)) {
        LOGI("RetroFrontend", "Playing cached Pixelcade art: %s", foundArtPath);
        return;
    }
    m_activeMarqueePath[0] = '\0';

    const bool primaryEmpty = primaryFolder.isEmpty() ||
        isMissingCatalogHashCached(hashArtKey("_catalog", primaryFolder.c_str()));
    const bool secondaryEmpty = secondaryFolder.isEmpty() ||
        isMissingCatalogHashCached(hashArtKey("_catalog", secondaryFolder.c_str()));
    const char* effectivePrimary = !primaryEmpty ? primaryFolder.c_str() : secondaryFolder.c_str();
    const char* effectiveSecondary = (!primaryEmpty && !secondaryEmpty) ? secondaryFolder.c_str() : "";
    const char* artStem = localStemBuf[0] != '\0' ? localStemBuf : game.c_str();
    const uint32_t negHash = (primaryEmpty && secondaryEmpty) ? 0U : hashArtKey(effectivePrimary, artStem);
    const bool knownNoArt = (primaryEmpty && secondaryEmpty) || isMissingArtHashCached(negHash);
    const bool needAsyncOfflineProbe = (!hasPsram && isPlaying && mqttConfig.ingame_showcase_enabled && gameRaw[0] != '\0');

    prepareOrDeferCyanTitleBanner(titleRaw, game.c_str(), reqId, /*forceImmediate=*/knownNoArt);
    if (knownNoArt && !needAsyncOfflineProbe) {
        return;
    }

    scheduleOrDispatchArtJob(
        effectivePrimary,
        effectiveSecondary,
        gameRaw,
        titleRaw,
        artStem,
        reqId,
        negHash,
        false,
        /*immediate=*/isPlaying,
        cleanSystem.c_str(),
        needAsyncOfflineProbe,
        /*skipArtLookup=*/knownNoArt
    );
}

void FrontendSyncEngine::handleSystemEvent(const String& systemId, uint32_t reqId) {
    evictHostRotationBeforeSync();
    m_pendingConfigShowcaseReload.store(false, std::memory_order_release);
    isGamePlaying = true;
    m_isInLaunchedGame = false;
    waitingDisplayed = false;
    m_presenterRecovery.reset();
    m_activeBannerTitle[0] = '\0';
    copySafeCStr(m_activeBannerFallback, sizeof(m_activeBannerFallback), systemId.c_str());

    char sysStem[96] = "";
    String cleanedSys = cleanSystemName(systemId);
    sanitizeLocalStem(cleanedSys.length() > 0 ? cleanedSys.c_str() : systemId.c_str(), sysStem, sizeof(sysStem));
    for (size_t i = 0U; sysStem[i] != '\0'; ++i) {
        if (sysStem[i] >= 'A' && sysStem[i] <= 'Z') {
            sysStem[i] = static_cast<char>(sysStem[i] + ('a' - 'A'));
        } else if (sysStem[i] == ' ') {
            sysStem[i] = '_';
        }
    }

    char canonicalStem[96] = "";
    if (sysStem[0] != '\0') {
        snprintf(canonicalStem, sizeof(canonicalStem), "sys_%s", sysStem);
    }

    char foundArtPath[192] = "";
#if AM_CAP_PSRAM_FEATURES
    if (syncHasPsram()) {
        // Universal `BUILTIN_SYSTEM_MAPS` fast path (zero RAM cache, zero heap allocation):
        // resolves every mapped system identically on probe #1 before falling back to Core 0.
        char fastStems[6][64] = {};
        const size_t fastCount = engines::PixelcadeArtResolver::collectFastSystemStems(
            systemId.c_str(),
            canonicalStem,
            fastStems,
            6U
        );
        SdLockGuard guard(pdMS_TO_TICKS(250));
        if (guard && fastCount > 0U) {
            const size_t pngLimit = (fastCount < 4U) ? fastCount : 4U;
            const size_t gifLimit = (fastCount < 2U) ? fastCount : 2U;
            const char* consoleDirs[2] = { "/pixelcade/console", "/console" };
            for (const char* cDir : consoleDirs) {
                if (foundArtPath[0] != '\0' || !sd.exists(cDir)) continue;
                for (size_t si = 0U; si < pngLimit && foundArtPath[0] == '\0'; ++si) {
                    char probe[192];
                    snprintf(probe, sizeof(probe), "%s/%s.png", cDir, fastStems[si]);
                    if (sd.exists(probe)) {
                        copySafeCStr(foundArtPath, sizeof(foundArtPath), probe);
                        break;
                    }
                }
                for (size_t si = 0U; si < gifLimit && foundArtPath[0] == '\0'; ++si) {
                    char probe[192];
                    snprintf(probe, sizeof(probe), "%s/%s.gif", cDir, fastStems[si]);
                    if (sd.exists(probe)) {
                        copySafeCStr(foundArtPath, sizeof(foundArtPath), probe);
                        break;
                    }
                }
            }
        }
    }
#endif

    if (reqId != currentRequestId) return;

    if (foundArtPath[0] != '\0' && tryPlayMarqueePath(foundArtPath)) {
        LOGI("RetroFrontend", "Playing cached Pixelcade system art: %s", foundArtPath);
        return;
    }
    m_activeMarqueePath[0] = '\0';

    const uint32_t negHash = hashArtKey("console", canonicalStem[0] != '\0' ? canonicalStem : systemId.c_str());
    const bool knownNoArt = isMissingArtHashCached(negHash);

    prepareOrDeferCyanTitleBanner(nullptr, systemId.c_str(), reqId, /*forceImmediate=*/knownNoArt);
    if (knownNoArt) {
        return;
    }

    scheduleOrDispatchArtJob(
        "console",
        "",
        systemId.c_str(),
        "",
        canonicalStem[0] != '\0' ? canonicalStem : "sys_default",
        reqId,
        negHash,
        true,
        /*immediate=*/false
    );
}

void FrontendSyncEngine::processWorkerArtJob(
    const ArtDownloadJobSlot& job,
    std::unique_ptr<net::SecureHttpSession>& session,
    uint32_t& lastArtActivityMs
) {
#if defined(ESP32) && !defined(UNIT_TEST)
    const bool hasPsram = syncHasPsram();
    auto isCancelled = [&]() -> bool {
        return m_workerStopRequested.load(std::memory_order_acquire) ||
               (m_activeArtReqId.load(std::memory_order_acquire) != job.reqId) ||
               (!hasPsram &&
                (NetworkBudget::isOtaUpdateActive() ||
                 WebUiSyncEngine::isRequested() ||
                 WebUiSyncEngine::isReadyForServing()));
    };

    if (isCancelled()) return;

    // Allocate path/filename scratch on heap with `std::nothrow` so Core 0 `SyncShowcaseWkr` keeps stack usage minimal.
    struct WorkerArtScratch {
        char cleanGameStripped[144] = "";
        char savedPath[192] = "";
        char fastSysStems[6][64] = {};
        char catalogPath[96] = "";
        char matchedFilename[160] = "";
        char fallbackFilename[160] = "";
        char dirCand0[80] = "";
        char dirCand1[80] = "";
        char probe[224] = "";
        char offlineShowcasePath[128] = "";
        char offlineProbes[12][128] = {};
    };
    std::unique_ptr<WorkerArtScratch> scratch(new (std::nothrow) WorkerArtScratch());
    if (!scratch) return;

    if (!job.isSystem) {
        engines::PixelcadeArtResolver::stripRomOrArtExtensionAndTags(
            job.query,
            scratch->cleanGameStripped,
            sizeof(scratch->cleanGameStripped)
        );
    }

    bool downloaded = false;
    bool allFoldersConfirmedMiss = true;

    // On non-PSRAM `esp32dev`, open the target `FsFile` once on Core 0 and hand it to Core 1 (`m_preopenedArtFile`),
    // eliminating the 400-750 ms FAT32 directory walk from Core 1 `GifEngine::playGif()` completely!
    auto probeOrPreopenOnWorker = [&](const char* candPath) -> bool {
        if (!candPath || candPath[0] == '\0' || strlen(candPath) >= sizeof(scratch->savedPath)) {
            return false;
        }
        if (isCancelled()) return false;
        SdLockGuard guard(pdMS_TO_TICKS(1500));
        if (!guard) {
            allFoldersConfirmedMiss = false;
            return false;
        }
        if (!hasPsram) {
            if (m_preopenedArtFile) {
                m_preopenedArtFile.close();
            }
            m_preopenedArtReqId.store(0U, std::memory_order_release);
            if (isCancelled()) return false;
            FsFile f = sd.open(candPath, FILE_OPEN_READ);
            if (!f || isDirectory(f)) {
                if (f) f.close();
                return false;
            }
            if (isCancelled()) {
                f.close();
                return false;
            }
            moveFsFile(m_preopenedArtFile, f);
            m_preopenedArtReqId.store(job.reqId, std::memory_order_release);
            copySafeCStr(scratch->savedPath, sizeof(scratch->savedPath), candPath);
            return true;
        }
        if (sd.exists(candPath)) {
            copySafeCStr(scratch->savedPath, sizeof(scratch->savedPath), candPath);
            return true;
        }
        return false;
    };

    std::vector<SystemVariant> sysVariants;
    bool sysVariantsBuilt = false;
    auto ensureSysVariantsBuilt = [&]() {
        if (sysVariantsBuilt || !job.isSystem) return;
        sysVariantsBuilt = true;
#if AM_CAP_PSRAM_FEATURES
        if (hasPsram && !m_mappingsLoaded) {
            systemMappings = loadMappingsFromSD();
            m_mappingsLoaded = true;
        }
        if (hasPsram && !systemMappings.empty()) {
            sysVariants = getSystemNameVariantsMapped(systemMappings, String(job.query));
            return;
        }
#endif
        // Zero-SRAM `.rodata` Flash lookup (`BUILTIN_SYSTEM_MAPS` in `BuiltinSystemMaps.h`):
        // avoids allocating a 320-entry (~58 KB) `std::map<String, std::vector<String>>` from `console.csv`!
        sysVariants = getSystemNameVariants(String(job.query));
    };

    // Fast offline SD check for system logos on Core 0.
    // IMPORTANT: `/pixelcade/console/` contains 1,300+ files in a single flat FAT32 folder!
    // When `_catalog/console.txt` is present on SD, skip ALL blind FAT32 pre-scans and let the
    // catalog matcher below resolve the exact `.png`/`.gif` filename in ~15 ms -> 1 `sd.open()`.
    bool hasLocalConsoleCatalog = false;
    size_t fastSysCount = 0U;
    auto probeDirectConsoleFolderOnSd = [&](bool includeAllVariants) {
        if (downloaded || isCancelled() || !job.isSystem) return;
        const char* consoleDirs[2] = { "/pixelcade/console", "/console" };
        for (const char* cDir : consoleDirs) {
            if (downloaded || isCancelled()) break;
            bool dirExists = false;
            {
                SdLockGuard guard(pdMS_TO_TICKS(500));
                if (guard) {
                    dirExists = sd.exists(cDir);
                }
            }
            if (!dirExists) continue;

            if (!hasPsram && fastSysCount > 0U) {
                const size_t stemLimit = includeAllVariants
                    ? fastSysCount
                    : ((fastSysCount < 3U) ? fastSysCount : 3U);
                for (size_t si = 0U; si < stemLimit && !downloaded; ++si) {
                    if (isCancelled()) return;
                    snprintf(scratch->probe, sizeof(scratch->probe), "%s/%s.png", cDir, scratch->fastSysStems[si]);
                    if (probeOrPreopenOnWorker(scratch->probe)) {
                        downloaded = true;
                        break;
                    }
                }
                for (size_t si = 0U; si < stemLimit && !downloaded; ++si) {
                    if (isCancelled()) return;
                    snprintf(scratch->probe, sizeof(scratch->probe), "%s/%s.gif", cDir, scratch->fastSysStems[si]);
                    if (probeOrPreopenOnWorker(scratch->probe)) {
                        downloaded = true;
                        break;
                    }
                }
            }

            if (!downloaded && includeAllVariants && !isCancelled()) {
                ensureSysVariantsBuilt();
                for (size_t vi = 0U; vi < sysVariants.size() && !downloaded; ++vi) {
                    if (isCancelled()) return;
                    snprintf(scratch->probe, sizeof(scratch->probe), "%s/%s.png", cDir, sysVariants[vi].name.c_str());
                    if (probeOrPreopenOnWorker(scratch->probe)) {
                        downloaded = true;
                        break;
                    }
                    snprintf(scratch->probe, sizeof(scratch->probe), "%s/%s.gif", cDir, sysVariants[vi].name.c_str());
                    if (probeOrPreopenOnWorker(scratch->probe)) {
                        downloaded = true;
                        break;
                    }
                }
            }
            esp_task_wdt_reset();
        }
    };

    if (job.isSystem && !job.skipArtLookup) {
        {
            SdLockGuard guard(pdMS_TO_TICKS(500));
            if (guard) {
                hasLocalConsoleCatalog =
                    sd.exists("/pixelcade/_catalog/console.txt") || sd.exists("/_catalog/console.txt");
            }
        }
        fastSysCount = engines::PixelcadeArtResolver::collectFastSystemStems(
            job.query,
            job.localStem,
            scratch->fastSysStems,
            6U
        );
        if (!hasLocalConsoleCatalog) {
            probeDirectConsoleFolderOnSd(/*includeAllVariants=*/true);
        }
    }

    auto probeDirectGameFolderOnSd = [&](const char* folder) -> bool {
        if (!folder || folder[0] == '\0' || job.isSystem) return false;
        const bool isGiantMame = (strcasecmp(folder, "mame") == 0);
        const char* stems[3] = {
            job.localStem[0] != '\0' ? job.localStem : nullptr,
            (!isGiantMame && scratch->cleanGameStripped[0] != '\0' && strcmp(scratch->cleanGameStripped, job.localStem) != 0)
                ? scratch->cleanGameStripped
                : nullptr,
            (!isGiantMame && job.query[0] != '\0' && strcmp(job.query, job.localStem) != 0 && strcmp(job.query, scratch->cleanGameStripped) != 0)
                ? job.query
                : nullptr
        };
        const char* exts[2] = { ".png", ".gif" };
        snprintf(scratch->dirCand0, sizeof(scratch->dirCand0), "/pixelcade/%s", folder);
        snprintf(scratch->dirCand1, sizeof(scratch->dirCand1), "/%s", folder);
        const char* dirCandidates[2] = { scratch->dirCand0, scratch->dirCand1 };

        for (size_t di = 0U; di < 2U; ++di) {
            if (isCancelled()) return false;
            bool dirExists = false;
            {
                SdLockGuard guard(pdMS_TO_TICKS(500));
                if (!guard) {
                    allFoldersConfirmedMiss = false;
                    return false;
                }
                dirExists = sd.exists(dirCandidates[di]);
            }
            if (!dirExists) continue;

            for (size_t ei = 0U; ei < 2U; ++ei) {
                for (size_t si = 0U; si < 3U; ++si) {
                    const char* st = stems[si];
                    if (!st || st[0] == '\0') continue;
                    if (isCancelled()) return false;
                    const int n = snprintf(scratch->probe, sizeof(scratch->probe), "%s/%s%s", dirCandidates[di], st, exts[ei]);
                    if (n <= 0 || static_cast<size_t>(n) >= sizeof(scratch->probe)) continue;
                    if (probeOrPreopenOnWorker(scratch->probe)) {
                        return true;
                    }
                }
            }
            esp_task_wdt_reset();
        }
        return false;
    };

    const bool hasSecondary =
        !job.isSystem &&
        job.secondaryFolder[0] != '\0' &&
        strcasecmp(job.secondaryFolder, job.primaryFolder) != 0;
    const bool preferSecondaryFirst =
        hasSecondary && !hasPsram && strcasecmp(job.primaryFolder, "mame") == 0;

    const char* foldersToSearch[2] = {
        preferSecondaryFirst ? job.secondaryFolder : job.primaryFolder,
        hasSecondary ? (preferSecondaryFirst ? job.primaryFolder : job.secondaryFolder) : nullptr
    };

    if (!hasPsram && !job.isSystem && !job.skipArtLookup && !downloaded && job.cleanSystem[0] != '\0') {
        // Only probe the exact Recalbox / Batocera folder BEFORE _catalog when no `_catalog/<cleanSystem>.txt`
        // exists on SD (0-fallback custom Showcase marquee packs), avoiding 2-6 blind FAT32 scans on 1k-11k folders!
        bool hasCleanSysCatalog = false;
        snprintf(scratch->dirCand0, sizeof(scratch->dirCand0), "/pixelcade/_catalog/%s.txt", job.cleanSystem);
        snprintf(scratch->dirCand1, sizeof(scratch->dirCand1), "/_catalog/%s.txt", job.cleanSystem);
        {
            SdLockGuard guard(pdMS_TO_TICKS(500));
            if (guard) {
                hasCleanSysCatalog = sd.exists(scratch->dirCand0) || sd.exists(scratch->dirCand1);
            }
        }
        if (!hasCleanSysCatalog && probeDirectGameFolderOnSd(job.cleanSystem)) {
            downloaded = true;
        }
    }

    const size_t maxArtFolders = job.skipArtLookup ? 0U : 2U;
    for (size_t fi = 0U; fi < maxArtFolders && !downloaded; ++fi) {
        const char* folder = foldersToSearch[fi];
        if (!folder || folder[0] == '\0') continue;
        if (isCancelled()) return;

        bool catalog404 = false;
        uint32_t catalogSize = 0U;
        scratch->catalogPath[0] = '\0';
        const bool hasCatalog = ensureFolderCatalogCachedOnWorker(
            folder,
            job.reqId,
            session,
            catalog404,
            scratch->catalogPath,
            sizeof(scratch->catalogPath),
            &catalogSize
        );
        lastArtActivityMs = millis() == 0U ? 1U : millis();
        if (isCancelled()) return;

        if (hasCatalog) {
            if (scratch->catalogPath[0] == '\0') {
                snprintf(scratch->catalogPath, sizeof(scratch->catalogPath), "/pixelcade/_catalog/%s.txt", folder);
            }

            scratch->matchedFilename[0] = '\0';
            scratch->fallbackFilename[0] = '\0';
            bool matched = false;
            if (!job.isSystem) {
                matched = binarySearchCatalogForGameJob(
                    scratch->catalogPath,
                    job,
                    scratch->cleanGameStripped,
                    scratch->matchedFilename,
                    sizeof(scratch->matchedFilename)
                );
            }
            if (!matched && !isCancelled()) {
                if (job.isSystem) {
                    ensureSysVariantsBuilt();
                }
                matched = findMatchInCatalogFile(
                    scratch->catalogPath,
                    job,
                    job.isSystem ? &sysVariants : nullptr,
                    scratch->matchedFilename,
                    sizeof(scratch->matchedFilename),
                    scratch->fallbackFilename,
                    sizeof(scratch->fallbackFilename)
                );
            }

            if (matched) {
                if (isCancelled()) return;

                const char* candidates[2] = {
                    scratch->matchedFilename,
                    (scratch->fallbackFilename[0] != '\0' && strcasecmp(scratch->fallbackFilename, scratch->matchedFilename) != 0)
                        ? scratch->fallbackFilename
                        : nullptr
                };

                // 1. Open/check matched file on SD on Core 0 (zero FAT32 directory walk on Core 1!)
#if defined(ESP32) && !defined(UNIT_TEST) && !AM_CAP_PSRAM_FEATURES && !USE_SD_MMC
                char fidxPath[104] = "";
                const bool useFidx =
                    (catalogSize >= engines::PixelcadeArtResolver::kDirIndexMinCatalogBytes) &&
                    engines::PixelcadeArtResolver::buildDirIndexSiblingPath(
                        scratch->catalogPath, fidxPath, sizeof(fidxPath));
                const bool catalogUnderPixelcade = (strncmp(scratch->catalogPath, "/pixelcade/", 11) == 0);
                auto appendFidxEntry = [&](const char* fname) {
                    SdLockGuard appGuard(pdMS_TO_TICKS(500));
                    if (appGuard && m_preopenedArtFile &&
                        m_preopenedArtReqId.load(std::memory_order_acquire) == job.reqId) {
                        engines::PixelcadeArtResolver::DirIndexEntry rec{
                            hashArtKey("", fname),
                            m_preopenedArtFile.dirIndex()
                        };
                        FsFile af = sd.open(fidxPath, FILE_OPEN_APPEND);
                        if (af) {
                            af.write(reinterpret_cast<const uint8_t*>(&rec), sizeof(rec));
                            af.close();
                        }
                    }
                };
#endif
                for (size_t ci = 0U; ci < 2U && !downloaded; ++ci) {
                    const char* cand = candidates[ci];
                    if (!cand || cand[0] == '\0') continue;
                    if (isCancelled()) return;

#if defined(ESP32) && !defined(UNIT_TEST) && !AM_CAP_PSRAM_FEATURES && !USE_SD_MMC
                    bool fidxExistsAfter = false;
                    if (useFidx) {
                        snprintf(
                            scratch->dirCand0,
                            sizeof(scratch->dirCand0),
                            catalogUnderPixelcade ? "/pixelcade/%s" : "/%s",
                            folder
                        );
                        if (openArtViaDirIndexOnWorker(
                                scratch->dirCand0,
                                cand,
                                fidxPath,
                                job.reqId,
                                scratch->savedPath,
                                sizeof(scratch->savedPath),
                                fidxExistsAfter)) {
                            downloaded = true;
                            break;
                        }
                        if (isCancelled()) return;
                    }
#endif
                    const int n1 = snprintf(scratch->probe, sizeof(scratch->probe), "/pixelcade/%s/%s", folder, cand);
                    if (n1 > 0 && static_cast<size_t>(n1) < sizeof(scratch->probe) &&
                        probeOrPreopenOnWorker(scratch->probe)) {
#if defined(ESP32) && !defined(UNIT_TEST) && !AM_CAP_PSRAM_FEATURES && !USE_SD_MMC
                        if (useFidx && fidxExistsAfter && catalogUnderPixelcade) appendFidxEntry(cand);
#endif
                        downloaded = true;
                        break;
                    }
                    const int n2 = snprintf(scratch->probe, sizeof(scratch->probe), "/%s/%s", folder, cand);
                    if (n2 > 0 && static_cast<size_t>(n2) < sizeof(scratch->probe) &&
                        probeOrPreopenOnWorker(scratch->probe)) {
#if defined(ESP32) && !defined(UNIT_TEST) && !AM_CAP_PSRAM_FEATURES && !USE_SD_MMC
                        if (useFidx && fidxExistsAfter && !catalogUnderPixelcade) appendFidxEntry(cand);
#endif
                        downloaded = true;
                        break;
                    }
                }
                if (downloaded) break;

#if AM_CAP_PSRAM_FEATURES
                // 2. Live HTTPS download ONLY on PSRAM boards (`esp32s3`); non-PSRAM `esp32dev` stays strictly SD-only!
                if (!hasPsram || WiFi.status() != WL_CONNECTED) {
                    continue;
                }

                const char* saveDir = job.isSystem ? "console" : job.primaryFolder;
                bool folderConfirmedPermanentSkip = true;
                for (size_t ci = 0U; ci < 2U && !downloaded; ++ci) {
                    const char* cand = candidates[ci];
                    if (!cand || cand[0] == '\0') continue;
                    if (isCancelled()) return;

                    bool file404 = false;
                    bool permanentSkip = false;
                    if (downloadExactPixelcadeFile(
                            folder,
                            cand,
                            saveDir,
                            job.localStem,
                            job.reqId,
                            session,
                            scratch->savedPath,
                            sizeof(scratch->savedPath),
                            &file404,
                            &permanentSkip)) {
                        downloaded = true;
                        lastArtActivityMs = millis() == 0U ? 1U : millis();
                        break;
                    }
                    if (!file404 && !permanentSkip) {
                        folderConfirmedPermanentSkip = false;
                        break;
                    }
                }
                if (!downloaded && !folderConfirmedPermanentSkip) {
                    allFoldersConfirmedMiss = false;
                }
#endif
            } else if (!hasPsram && job.isSystem) {
                // Allow custom user-added console PNG/GIF logos not listed in `_catalog/console.txt`
                probeDirectConsoleFolderOnSd(/*includeAllVariants=*/false);
                if (downloaded) break;
            } else if (!hasPsram && !job.isSystem && strcasecmp(folder, "mame") != 0) {
                // Allow custom user-added PNG/GIF marquees not listed in `_catalog/<folder>.txt`
                if (probeDirectGameFolderOnSd(folder)) {
                    downloaded = true;
                    break;
                }
            }
        } else {
            if (!hasPsram && !job.isSystem) {
                // SD card layout without `_catalog/` directory: probe direct `<stem>.png`/`.gif` on Core 0
                if (probeDirectGameFolderOnSd(folder)) {
                    downloaded = true;
                    break;
                }
            }
            if (!catalog404) {
                allFoldersConfirmedMiss = false;
#if AM_CAP_PSRAM_FEATURES
                if (hasPsram && WiFi.status() == WL_CONNECTED) {
                    // Transient network/SD error fetching catalog on PSRAM board: bounded 2-candidate direct fallback
                    const char* saveDir = job.isSystem ? "console" : job.primaryFolder;
                    if (job.isSystem) {
                        ensureSysVariantsBuilt();
                        const size_t limit = (sysVariants.size() < 2U) ? sysVariants.size() : 2U;
                        for (size_t vi = 0U; vi < limit && !downloaded; ++vi) {
                            if (isCancelled()) return;
                            String candPng = sysVariants[vi].name + ".png";
                            if (downloadExactPixelcadeFile(
                                    "console",
                                    candPng.c_str(),
                                    saveDir,
                                    job.localStem,
                                    job.reqId,
                                    session,
                                    scratch->savedPath,
                                    sizeof(scratch->savedPath),
                                    nullptr)) {
                                downloaded = true;
                                break;
                            }
                        }
                    } else if (fi == 0U && job.query[0] != '\0') {
                        const char* base = (scratch->cleanGameStripped[0] != '\0') ? scratch->cleanGameStripped : job.query;
                        snprintf(scratch->matchedFilename, sizeof(scratch->matchedFilename), "%s.png", base);
                        if (downloadExactPixelcadeFile(
                                folder,
                                scratch->matchedFilename,
                                saveDir,
                                job.localStem,
                                job.reqId,
                                session,
                                scratch->savedPath,
                                sizeof(scratch->savedPath),
                                nullptr)) {
                            downloaded = true;
                        }
                    }
                }
#endif
            }
        }
    }

    if (job.probeOfflineShowcase && !isCancelled()) {
        uint16_t workerPanelW = 128U;
        uint16_t workerPanelH = 32U;
        for (int i = 0; i < 4; ++i) {
            uint32_t s1 = m_cfgSeq.load(std::memory_order_acquire);
            if ((s1 & 1U) != 0U) continue;
            workerPanelW = m_workerCfg.panelW;
            workerPanelH = m_workerCfg.panelH;
            uint32_t s2 = m_cfgSeq.load(std::memory_order_acquire);
            if (s1 == s2) break;
        }
        const bool isTatePanel = (workerPanelH > workerPanelW);
        bool hasShowcaseYoko = false;
        bool hasShowcaseTate = false;
        {
            SdLockGuard guard(pdMS_TO_TICKS(500));
            if (guard) {
                hasShowcaseYoko = sd.exists("/showcase");
                if (isTatePanel) {
                    hasShowcaseTate = sd.exists("/showcase_tate");
                }
            }
        }
        if ((hasShowcaseYoko || hasShowcaseTate) && !isCancelled()) {
            const String fallbackPrim = (job.primaryFolder[0] != '\0')
                ? String()
                : mapSystemToPixelcadeFolder(String(job.cleanSystem));
            const char* probePrim = (job.primaryFolder[0] != '\0') ? job.primaryFolder : fallbackPrim.c_str();
            const size_t nProbes = engines::PixelcadeArtResolver::buildOfflineShowcaseProbePaths(
                job.cleanSystem,
                probePrim,
                job.secondaryFolder,
                job.localStem,
                scratch->cleanGameStripped,
                job.query,
                isTatePanel,
                scratch->offlineProbes,
                12U
            );
            char lastCheckedParent[80] = "";
            bool lastParentExists = false;
            for (size_t pi = 0U; pi < nProbes && !isCancelled(); ++pi) {
                const char* candGif = scratch->offlineProbes[pi];
                if (!hasShowcaseTate && strncmp(candGif, "/showcase_tate/", 15) == 0) continue;
                if (!hasShowcaseYoko && strncmp(candGif, "/showcase/", 10) == 0) continue;

                const char* lastSlash = strrchr(candGif, '/');
                if (!lastSlash) continue;
                const size_t parentLen = static_cast<size_t>(lastSlash - candGif);
                if (parentLen == 0U || parentLen >= sizeof(lastCheckedParent)) continue;

                char candDmdz[128] = "";
                (void)engines::PixelcadeArtResolver::toDmdzSiblingPath(candGif, candDmdz, sizeof(candDmdz));
                const char* matchedCand = nullptr;
                {
                    SdLockGuard guard(pdMS_TO_TICKS(500));
                    if (guard) {
                        if (strncmp(lastCheckedParent, candGif, parentLen) != 0 ||
                            lastCheckedParent[parentLen] != '\0') {
                            memcpy(lastCheckedParent, candGif, parentLen);
                            lastCheckedParent[parentLen] = '\0';
                            lastParentExists = sd.exists(lastCheckedParent);
                        }
                        if (lastParentExists) {
                            if (candDmdz[0] != '\0' && sd.exists(candDmdz)) {
                                matchedCand = candDmdz;
                            } else if (sd.exists(candGif)) {
                                matchedCand = candGif;
                            }
                        }
                    }
                }
                esp_task_wdt_reset();
                if (matchedCand != nullptr) {
                    copySafeCStr(scratch->offlineShowcasePath, sizeof(scratch->offlineShowcasePath), matchedCand);
                    break;
                }
            }
        }
    }

    if (isCancelled()) {
        if (m_preopenedArtReqId.load(std::memory_order_acquire) == job.reqId) {
            closePreopenedArtFile();
        }
        return;
    }

    m_artResultSeq.fetch_add(1U, std::memory_order_acq_rel);
    copySafeCStr(m_artResultSlot.savedPath, sizeof(m_artResultSlot.savedPath), downloaded ? scratch->savedPath : "");
    copySafeCStr(m_artResultSlot.offlineShowcasePath, sizeof(m_artResultSlot.offlineShowcasePath), scratch->offlineShowcasePath);
    m_artResultSlot.reqId = job.reqId;
    m_artResultSlot.missingHash = (!job.skipArtLookup && !downloaded && allFoldersConfirmedMiss) ? job.negHash : 0U;
    m_artResultSlot.downloaded = downloaded;
    m_artResultSlot.probedOfflineShowcase = job.probeOfflineShowcase;
    m_artResultSlot.skipArtLookup = job.skipArtLookup;
    m_artResultSeq.fetch_add(1U, std::memory_order_release);
    m_artResultPending.store(true, std::memory_order_release);
#else
    (void)job;
    (void)session;
    (void)lastArtActivityMs;
#endif
}

bool FrontendSyncEngine::ensureFolderCatalogCachedOnWorker(
    const char* folder,
    uint32_t reqId,
    std::unique_ptr<net::SecureHttpSession>& session,
    bool& outDefinitive404,
    char* outCatalogPath,
    size_t outCatalogCap,
    uint32_t* outCatalogSize
) {
    outDefinitive404 = false;
    if (outCatalogPath && outCatalogCap > 0U) {
        outCatalogPath[0] = '\0';
    }
    if (outCatalogSize) {
        *outCatalogSize = 0U;
    }
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!folder || folder[0] == '\0') {
        outDefinitive404 = true;
        return false;
    }

    const uint32_t catHash = hashArtKey("_catalog", folder);
    if (isMissingCatalogHashCached(catHash)) {
        outDefinitive404 = true;
        return false;
    }

    char finalPath[96];
    snprintf(finalPath, sizeof(finalPath), "/pixelcade/_catalog/%s.txt", folder);
    char altRootPath[96];
    snprintf(altRootPath, sizeof(altRootPath), "/_catalog/%s.txt", folder);

    // 1. Always check local SD catalog FIRST so offline packs for newly populated systems
    //    (msx, zxspectrum, thomson, pico8, x68000...) resolve immediately on both esp32dev & S3.
    bool sdChecked = false;
    {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (guard) {
            sdChecked = true;
            const char* localCandidates[2] = { finalPath, altRootPath };
            for (size_t ci = 0U; ci < 2U; ++ci) {
                const char* candPath = localCandidates[ci];
                FsFile check = sd.open(candPath, FILE_OPEN_READ);
                if (check) {
                    const size_t sz = check.size();
                    check.close();
                    if (sz >= 4U) {
                        if (outCatalogPath && outCatalogCap > 0U) {
                            copySafeCStr(outCatalogPath, outCatalogCap, candPath);
                        }
                        if (outCatalogSize) {
                            *outCatalogSize = (sz > 0x3FFFFFFFU) ? 0x3FFFFFFFU : static_cast<uint32_t>(sz);
                        }
                        return true;
                    }
                    if (ci == 0U) {
                        sd.remove(candPath);
                    }
                }
            }
        }
    }

    // Non-PSRAM boards (`esp32dev`) NEVER perform live HTTPS catalog downloads: SD-only!
#if !AM_CAP_PSRAM_FEATURES
    (void)reqId;
    (void)session;
    outDefinitive404 = sdChecked;
    if (sdChecked) {
        recordMissingCatalogHash(catHash);
    }
    return false;
#else
    if (!syncHasPsram() || WiFi.status() != WL_CONNECTED) {
        outDefinitive404 = sdChecked;
        return false;
    }

    // 2. Dynamic `_catalog/_folders.txt` gate (0 B persistent RAM, O(log N) on-disk binary search):
    //    automatically discovers newly populated Pixelcade folders with zero 404 requests.
    if (strcmp(folder, "_folders") != 0) {
        bool foldersDef404 = false;
        char foldersPath[96] = "";
        if (ensureFolderCatalogCachedOnWorker("_folders", reqId, session, foldersDef404, foldersPath, sizeof(foldersPath)) &&
            foldersPath[0] != '\0') {
            bool listedInManifest = false;
            bool manifestReadable = false;
            {
                SdLockGuard guard(pdMS_TO_TICKS(500));
                if (guard) {
                    FsFile mf = sd.open(foldersPath, FILE_OPEN_READ);
                    if (mf) {
                        const size_t rawSz = mf.size();
                        const uint32_t mfSize = (rawSz > 0x3FFFFFFFU) ? 0U : static_cast<uint32_t>(rawSz);
                        if (mfSize >= 2U) {
                            manifestReadable = true;
                            struct FolderManifestBridge {
                                FsFile* file;
                                static size_t readAt(void* rawCtx, uint32_t offset, uint8_t* dst, size_t len) {
                                    FolderManifestBridge* b = static_cast<FolderManifestBridge*>(rawCtx);
                                    if (!b || !b->file || !*(b->file) || len == 0U) return 0U;
                                    if (!b->file->seek(offset)) return 0U;
                                    const int n = b->file->read(dst, len);
                                    return (n > 0) ? static_cast<size_t>(n) : 0U;
                                }
                            } mBridge{&mf};
                            listedInManifest = engines::PixelcadeArtResolver::binarySearchExactCatalogLine(
                                mfSize, &FolderManifestBridge::readAt, &mBridge, folder
                            );
                        }
                        mf.close();
                    }
                }
            }
            if (manifestReadable && !listedInManifest) {
                outDefinitive404 = true;
                recordMissingCatalogHash(catHash);
                return false;
            }
        } else if (isKnownEmptyPixelcadeFolder(folder)) {
            outDefinitive404 = true;
            recordMissingCatalogHash(catHash);
            return false;
        }
    }

    struct ArtNetBusyGuard {
        std::atomic<bool>& flag;
        bool engaged{true};
        explicit ArtNetBusyGuard(std::atomic<bool>& f) : flag(f) {
            flag.store(true, std::memory_order_seq_cst);
        }
        void release() {
            if (engaged) {
                engaged = false;
                flag.store(false, std::memory_order_release);
            }
        }
        ~ArtNetBusyGuard() { release(); }
    } netBusyGuard(m_artNetBusy);

    if (m_workerStopRequested.load(std::memory_order_acquire) ||
        m_activeArtReqId.load(std::memory_order_seq_cst) != reqId) {
        return false;
    }

    if (!session || session->isAborted() || session->state() == net::SessionState::Closed) {
        net::SecureHttpOptions opts;
        opts.ownerId = net::OWNER_ARTWORK;
        opts.followRedirects = true;
        session.reset(new (std::nothrow) net::SecureHttpSession(
            net::SecureHttpClient::session("raw.githubusercontent.com", 443, opts)));
        if (!session) return false;
    }

    String encFolder = urlEncodeSegment(folder);
    String urlPath = "/red77290/pixelcade/master/_catalog/" + encFolder + ".txt";
    LOGI("RetroFrontend", "Caching Pixelcade catalog %s on Core 0...", urlPath.c_str());

    auto resp = session->get(urlPath);
    if (m_workerStopRequested.load(std::memory_order_acquire) ||
        m_activeArtReqId.load(std::memory_order_acquire) != reqId ||
        session->isAborted()) {
        session->abort();
        session.reset();
        return false;
    }
    if (!resp.ok()) {
        if (resp.statusCode() == 404) {
            outDefinitive404 = true;
            recordMissingCatalogHash(catHash);
        }
        return false;
    }

    char tmpPath[104];
    snprintf(tmpPath, sizeof(tmpPath), "/pixelcade/_catalog/%s.tmp", folder);

    FsFile outFile{};
    {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (!guard) {
            session->abort();
            session.reset();
            return false;
        }
        if (!sd.exists("/pixelcade")) sd.mkdir("/pixelcade");
        if (!sd.exists("/pixelcade/_catalog")) sd.mkdir("/pixelcade/_catalog");
        if (sd.exists(tmpPath)) sd.remove(tmpPath);
        outFile = sd.open(tmpPath, FILE_OPEN_WRITE);
        if (!outFile) {
            session->abort();
            session.reset();
            return false;
        }
    }

    Stream& stream = resp.stream();
    const size_t expectedLen = resp.contentLength();
    static constexpr size_t MAX_CATALOG_BYTES = 524288U;
    static constexpr size_t kCatalogChunkBytes = 1024U;
    std::unique_ptr<uint8_t[]> chunk(new (std::nothrow) uint8_t[kCatalogChunkBytes]);
    if (!chunk) {
        (void)closeSdFileSafely(outFile, tmpPath, false);
        session->abort();
        session.reset();
        return false;
    }
    size_t totalWritten = 0U;
    uint32_t lastReadMs = millis();
    bool writeFailed = false;
    bool aborted = false;

    while (expectedLen == 0U || totalWritten < expectedLen) {
        if (m_workerStopRequested.load(std::memory_order_acquire) ||
            m_activeArtReqId.load(std::memory_order_acquire) != reqId ||
            session->isAborted()) {
            aborted = true;
            break;
        }

        int avail = stream.available();
        if (avail > 0) {
            size_t toRead = static_cast<size_t>(avail);
            if (toRead > kCatalogChunkBytes) toRead = kCatalogChunkBytes;
            if (expectedLen > 0U && (totalWritten + toRead) > expectedLen) {
                toRead = expectedLen - totalWritten;
            }
            const size_t nRead = stream.readBytes(reinterpret_cast<char*>(chunk.get()), toRead);
            if (nRead > 0U) {
                if ((totalWritten + nRead) > MAX_CATALOG_BYTES) {
                    writeFailed = true;
                    break;
                }
                {
                    SdLockGuard guard(pdMS_TO_TICKS(500));
                    if (!guard || outFile.write(chunk.get(), nRead) != nRead) {
                        writeFailed = true;
                        break;
                    }
                }
                totalWritten += nRead;
                lastReadMs = millis();
            }
        } else {
            if (!session->isConnected() && stream.available() <= 0) {
                break;
            }
            if ((millis() - lastReadMs) > 3500U) {
                writeFailed = true;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(2));
        }
        esp_task_wdt_reset();
    }

    if (aborted || writeFailed) {
        session->abort();
        session.reset();
    } else {
        resp.consume();
    }
    netBusyGuard.release();

    const bool complete = !aborted && !writeFailed && totalWritten >= 4U &&
                          (expectedLen == 0U || totalWritten == expectedLen);
    if (!closeSdFileSafely(outFile, complete ? nullptr : tmpPath, complete)) {
        return false;
    }

    bool committed = false;
    if (complete) {
        for (int attempt = 0; attempt < 20; ++attempt) {
            esp_task_wdt_reset();
            SdLockGuard guard(pdMS_TO_TICKS(500));
            if (guard) {
                if (sd.exists(finalPath)) sd.remove(finalPath);
                committed = sd.rename(tmpPath, finalPath);
                if (!committed && sd.exists(tmpPath)) {
                    sd.remove(tmpPath);
                }
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if (committed) {
        if (outCatalogPath && outCatalogCap > 0U) {
            copySafeCStr(outCatalogPath, outCatalogCap, finalPath);
        }
        if (outCatalogSize) {
            *outCatalogSize = (totalWritten > 0x3FFFFFFFU) ? 0x3FFFFFFFU : static_cast<uint32_t>(totalWritten);
        }
    }
    return committed;
#endif // !AM_CAP_PSRAM_FEATURES
#else
    (void)folder;
    (void)reqId;
    (void)session;
    (void)outCatalogPath;
    (void)outCatalogCap;
    (void)outCatalogSize;
    return false;
#endif
}

#if defined(ESP32) && !defined(UNIT_TEST) && !AM_CAP_PSRAM_FEATURES && !USE_SD_MMC
__attribute__((noinline))
bool FrontendSyncEngine::openArtViaDirIndexOnWorker(
    const char* dirPath,
    const char* candFilename,
    const char* fidxPath,
    uint32_t reqId,
    char* outSavedPath,
    size_t outSavedCap,
    bool& outIndexExistsAfter
) {
    outIndexExistsAfter = false;
    if (!dirPath || dirPath[0] == '\0' || !candFilename || candFilename[0] == '\0' ||
        !fidxPath || fidxPath[0] == '\0' || !outSavedPath || outSavedCap == 0U) {
        return false;
    }

    auto isHardStop = [&]() -> bool {
        return m_workerStopRequested.load(std::memory_order_acquire) ||
               NetworkBudget::isOtaUpdateActive() ||
               WebUiSyncEngine::isRequested() ||
               WebUiSyncEngine::isReadyForServing();
    };
    auto isJobCancelled = [&]() -> bool {
        return isHardStop() || (m_activeArtReqId.load(std::memory_order_acquire) != reqId);
    };

    if (isJobCancelled()) return false;

    using Resolver = engines::PixelcadeArtResolver;
    static constexpr size_t kFidxChunkBytes = 4096U; // 512 x 8-byte DirIndexEntry records
    std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[kFidxChunkBytes]);
    if (!buf) return false;

    const uint32_t targetHash = hashArtKey("", candFilename);
    char nameBuf[160] = "";

    auto handoffPreopened = [&](FsFile& candFile) -> bool {
        if (isJobCancelled()) {
            candFile.close();
            return false;
        }
        const int n = snprintf(outSavedPath, outSavedCap, "%s/%s", dirPath, candFilename);
        if (n <= 0 || static_cast<size_t>(n) >= outSavedCap) {
            candFile.close();
            return false;
        }
        if (m_preopenedArtFile) {
            m_preopenedArtFile.close();
        }
        m_preopenedArtReqId.store(0U, std::memory_order_release);
        moveFsFile(m_preopenedArtFile, candFile);
        m_preopenedArtReqId.store(reqId, std::memory_order_release);
        return true;
    };

    // 1. Try existing `.fidx` index first (O(1) FAT32 sector open via SdFat `open(&dir, dirIndex)`).
    FsFile fidxFile{};
    bool headerValid = false;
    {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (!guard) return false;
        fidxFile = sd.open(fidxPath, FILE_OPEN_READ);
        if (fidxFile) {
            Resolver::DirIndexHeader hdr{};
            const int nr = fidxFile.read(reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr));
            if (nr == static_cast<int>(sizeof(hdr)) && Resolver::isValidDirIndexHeader(hdr)) {
                headerValid = true;
            } else {
                fidxFile.close();
                sd.remove(fidxPath);
            }
        }
    }

    if (headerValid) {
        FsFile parentDir{};
        bool staleMismatch = false;
        bool opened = false;
        bool aborted = false;

        while (!opened && !aborted) {
            if (isJobCancelled()) {
                aborted = true;
                break;
            }
            int nRead = 0;
            {
                SdLockGuard guard(pdMS_TO_TICKS(500));
                if (!guard) {
                    aborted = true;
                    break;
                }
                nRead = fidxFile.read(buf.get(), kFidxChunkBytes);
            }
            if (nRead < static_cast<int>(sizeof(Resolver::DirIndexEntry))) break;

            uint32_t matches[4] = {};
            const size_t nMatch = Resolver::collectDirIndexMatches(
                buf.get(),
                static_cast<size_t>(nRead),
                targetHash,
                matches,
                4U
            );
            for (size_t mi = 0U; mi < nMatch && !opened; ++mi) {
                if (isJobCancelled()) {
                    aborted = true;
                    break;
                }
                SdLockGuard guard(pdMS_TO_TICKS(1000));
                if (!guard) {
                    aborted = true;
                    break;
                }
                if (!parentDir) {
                    parentDir = sd.open(dirPath, FILE_OPEN_READ);
                    if (!parentDir || !isDirectory(parentDir)) {
                        aborted = true;
                        break;
                    }
                }
                FsFile candFile{};
                if (candFile.open(&parentDir, matches[mi], FILE_OPEN_READ) && !isDirectory(candFile)) {
                    if (getFileNameBuffer(candFile, nameBuf, sizeof(nameBuf)) &&
                        strcasecmp(nameBuf, candFilename) == 0) {
                        opened = handoffPreopened(candFile);
                        if (!opened) {
                            aborted = true;
                        }
                        break;
                    }
                    candFile.close();
                }
                staleMismatch = true;
            }
            // Yield Core 0 (priority 2 worker -> IDLE0 / Wi-Fi / MQTT / WebUI) between 4 KB chunks.
            vTaskDelay(1);
        }

        {
            SdLockGuard guard(pdMS_TO_TICKS(500));
            if (guard) {
                if (parentDir) parentDir.close();
                if (fidxFile) fidxFile.close();
                if (!opened && staleMismatch) {
                    sd.remove(fidxPath);
                }
            }
        }
        outIndexExistsAfter = !staleMismatch;
        return opened;
    }

    // 2. First visit to a large folder (`>= 16 KB` catalog): build `.fidx` once in a single sequential pass
    //    and capture `candFilename`'s `dirIndex` along the way so we open it immediately in O(1)!
    char tmpPath[112];
    const int tpLen = snprintf(tmpPath, sizeof(tmpPath), "%s.tmp", fidxPath);
    if (tpLen <= 0 || static_cast<size_t>(tpLen) >= sizeof(tmpPath)) return false;

    FsFile parentDir{};
    FsFile tmpOut{};
    {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (!guard) return false;
        parentDir = sd.open(dirPath, FILE_OPEN_READ);
        if (!parentDir || !isDirectory(parentDir)) {
            if (parentDir) parentDir.close();
            return false;
        }
        if (sd.exists(tmpPath)) sd.remove(tmpPath);
        tmpOut = sd.open(tmpPath, FILE_OPEN_WRITE);
        if (!tmpOut) {
            parentDir.close();
            return false;
        }
        const Resolver::DirIndexHeader hdr{ Resolver::kDirIndexMagic, Resolver::kDirIndexVersion };
        if (tmpOut.write(reinterpret_cast<const uint8_t*>(&hdr), sizeof(hdr)) != sizeof(hdr)) {
            tmpOut.close();
            sd.remove(tmpPath);
            parentDir.close();
            return false;
        }
    }

    size_t bufUsed = 0U;
    bool buildFailed = false;
    bool foundTarget = false;
    uint32_t targetDirIdx = 0U;
    FsFile ent{};

    while (!buildFailed) {
        if (isJobCancelled()) {
            buildFailed = true;
            break;
        }
        bool eof = false;
        {
            SdLockGuard guard(pdMS_TO_TICKS(1000));
            if (!guard) {
                buildFailed = true;
                break;
            }
            for (uint32_t step = 0U; step < 16U; ++step) {
                if (!getNextFile(parentDir, ent)) {
                    eof = true;
                    break;
                }
                if (isDirectory(ent)) continue;
                if (!getFileNameBuffer(ent, nameBuf, sizeof(nameBuf)) || isMacJunk(nameBuf)) continue;
                const uint32_t idx = ent.dirIndex();
                const uint32_t h = hashArtKey("", nameBuf);
                if (!foundTarget && strcasecmp(nameBuf, candFilename) == 0) {
                    foundTarget = true;
                    targetDirIdx = idx;
                }
                const Resolver::DirIndexEntry rec{ h, idx };
                memcpy(buf.get() + bufUsed, &rec, sizeof(rec));
                bufUsed += sizeof(rec);
                if (bufUsed >= kFidxChunkBytes) {
                    if (tmpOut.write(buf.get(), bufUsed) != bufUsed) {
                        buildFailed = true;
                        break;
                    }
                    bufUsed = 0U;
                }
            }
            if ((eof || buildFailed) && ent) {
                ent.close();
            }
            if (eof && !buildFailed && bufUsed > 0U) {
                if (tmpOut.write(buf.get(), bufUsed) != bufUsed) {
                    buildFailed = true;
                }
                bufUsed = 0U;
            }
        }
        // Yield Core 0 after every 16 directory entries so IDLE0 TWDT, Wi-Fi, MQTT, WebUI,
        // and Core 1 GifEngine never starve on multi-thousand-file FAT32 folders.
        vTaskDelay(1);
        if (eof) break;
    }

    bool committed = false;
    bool opened = false;
    {
        SdLockGuard guard(pdMS_TO_TICKS(1000));
        if (guard) {
            if (ent) ent.close();
            if (tmpOut) {
                if (!buildFailed) tmpOut.flush();
                tmpOut.close();
            }
            if (!buildFailed) {
                if (sd.exists(fidxPath)) sd.remove(fidxPath);
                committed = sd.rename(tmpPath, fidxPath);
            }
            if (!committed && sd.exists(tmpPath)) {
                sd.remove(tmpPath);
            }
            if (foundTarget && !isJobCancelled()) {
                FsFile candFile{};
                if (candFile.open(&parentDir, targetDirIdx, FILE_OPEN_READ) && !isDirectory(candFile)) {
                    opened = handoffPreopened(candFile);
                } else if (candFile) {
                    candFile.close();
                }
            }
            if (parentDir) parentDir.close();
        }
    }
    outIndexExistsAfter = committed;
    return opened;
}
#endif

bool FrontendSyncEngine::binarySearchCatalogForGameJob(
    const char* catalogPath,
    const ArtDownloadJobSlot& job,
    const char* cleanGameStripped,
    char* outMatchedFilename,
    size_t outCap
) {
    if (!outMatchedFilename || outCap == 0U) return false;
    outMatchedFilename[0] = '\0';
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!catalogPath || catalogPath[0] == '\0' || job.isSystem) return false;

    char cleanTitleStripped[128] = "";
    if (job.title[0] != '\0') {
        engines::PixelcadeArtResolver::stripRomOrArtExtensionAndTags(
            job.title,
            cleanTitleStripped,
            sizeof(cleanTitleStripped)
        );
    }

    const char* stems[4] = {
        job.localStem[0] != '\0' ? job.localStem : nullptr,
        (cleanGameStripped && cleanGameStripped[0] != '\0' && strcmp(cleanGameStripped, job.localStem) != 0)
            ? cleanGameStripped
            : nullptr,
        (job.query[0] != '\0' &&
         strcmp(job.query, job.localStem) != 0 &&
         (!cleanGameStripped || strcmp(job.query, cleanGameStripped) != 0))
            ? job.query
            : nullptr,
        (cleanTitleStripped[0] != '\0' &&
         strcmp(cleanTitleStripped, job.localStem) != 0 &&
         (!cleanGameStripped || strcmp(cleanTitleStripped, cleanGameStripped) != 0) &&
         strcmp(cleanTitleStripped, job.query) != 0)
            ? cleanTitleStripped
            : nullptr
    };
    const char* exts[2] = { ".png", ".gif" };

#if AM_CAP_PSRAM_FEATURES
    if (syncHasPsram() &&
        m_cachedCatalogPsram != nullptr &&
        m_cachedCatalogLen >= 4U &&
        strcmp(m_cachedCatalogPath, catalogPath) == 0) {
        struct PsramCatalogSlice {
            const uint8_t* data;
            uint32_t size;
            static size_t readAt(void* rawCtx, uint32_t offset, uint8_t* dst, size_t len) {
                const auto* s = static_cast<const PsramCatalogSlice*>(rawCtx);
                if (!s || !s->data || offset >= s->size || len == 0U) return 0U;
                const size_t avail = static_cast<size_t>(s->size - offset);
                const size_t n = (len < avail) ? len : avail;
                memcpy(dst, s->data + offset, n);
                return n;
            }
        } slice{reinterpret_cast<const uint8_t*>(m_cachedCatalogPsram), static_cast<uint32_t>(m_cachedCatalogLen)};

        for (size_t ei = 0U; ei < 2U; ++ei) {
            for (size_t si = 0U; si < 4U; ++si) {
                const char* st = stems[si];
                if (!st || st[0] == '\0') continue;
                char cand[160];
                const int n = snprintf(cand, sizeof(cand), "%s%s", st, exts[ei]);
                if (n <= 0 || static_cast<size_t>(n) >= sizeof(cand)) continue;
                if (engines::PixelcadeArtResolver::binarySearchExactCatalogLine(
                        slice.size, &PsramCatalogSlice::readAt, &slice, cand)) {
                    copySafeCStr(outMatchedFilename, outCap, cand);
                    return true;
                }
            }
        }
        return false;
    }
#endif

    FsFile catFile{};
    uint32_t fileSize = 0U;
    {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (!guard) return false;
        catFile = sd.open(catalogPath, FILE_OPEN_READ);
        if (!catFile) return false;
        const size_t rawSz = catFile.size();
        fileSize = (rawSz > 0x3FFFFFFFU) ? 0U : static_cast<uint32_t>(rawSz);
    }
    if (fileSize < 4U) {
        (void)closeSdFileSafely(catFile, nullptr, false);
        return false;
    }

    struct SdCatalogBridge {
        FsFile* file;
        static size_t readAt(void* rawCtx, uint32_t offset, uint8_t* dst, size_t len) {
            auto* b = static_cast<SdCatalogBridge*>(rawCtx);
            if (!b || !b->file || !*(b->file) || len == 0U) return 0U;
            if (!b->file->seek(offset)) return 0U;
            const int n = b->file->read(dst, len);
            return (n > 0) ? static_cast<size_t>(n) : 0U;
        }
    } bridge{&catFile};

    bool found = false;
    for (size_t ei = 0U; ei < 2U && !found; ++ei) {
        for (size_t si = 0U; si < 4U && !found; ++si) {
            const char* st = stems[si];
            if (!st || st[0] == '\0') continue;
            if (m_workerStopRequested.load(std::memory_order_acquire) ||
                m_activeArtReqId.load(std::memory_order_acquire) != job.reqId) {
                (void)closeSdFileSafely(catFile, nullptr, false);
                return false;
            }
            char cand[160];
            const int n = snprintf(cand, sizeof(cand), "%s%s", st, exts[ei]);
            if (n <= 0 || static_cast<size_t>(n) >= sizeof(cand)) continue;
            {
                SdLockGuard guard(pdMS_TO_TICKS(500));
                if (!guard) break;
                if (engines::PixelcadeArtResolver::binarySearchExactCatalogLine(
                        fileSize, &SdCatalogBridge::readAt, &bridge, cand)) {
                    copySafeCStr(outMatchedFilename, outCap, cand);
                    found = true;
                }
            }
            esp_task_wdt_reset();
        }
    }

    (void)closeSdFileSafely(catFile, nullptr, false);
    return found;
#else
    (void)catalogPath;
    (void)job;
    (void)cleanGameStripped;
    return false;
#endif
}

bool FrontendSyncEngine::findMatchInCatalogFile(
    const char* catalogPath,
    const ArtDownloadJobSlot& job,
    const std::vector<SystemVariant>* sysVariants,
    char* outMatchedFilename,
    size_t outCap,
    char* outFallbackFilename,
    size_t fallbackCap
) {
    if (outFallbackFilename && fallbackCap > 0U) outFallbackFilename[0] = '\0';
    if (!outMatchedFilename || outCap == 0U) return false;
    outMatchedFilename[0] = '\0';
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!catalogPath || catalogPath[0] == '\0') return false;

    // Heap-allocate scan state so `esp32dev` (`6144U` worker stack) uses 0 extra stack bytes!
    struct CatalogScanState {
        engines::PixelcadeQueryPlan plan{};
        char lineBuf[192] = "";
        char bestPngFile[160] = "";
        char bestGifFile[160] = "";
        int bestPngScore = 0;
        int bestGifScore = 0;
    };
    std::unique_ptr<CatalogScanState> st(new (std::nothrow) CatalogScanState());
    if (!st) return false;

    if (!job.isSystem) {
        engines::PixelcadeArtResolver::buildQueryPlan(job.query, job.title, st->plan);
    }

    auto evaluateLine = [&](const char* line, size_t len) -> bool {
        if (!line || len < 5U || line[0] == '#') return false;
        int sc = 0;
        if (job.isSystem && sysVariants) {
            sc = engines::PixelcadeArtResolver::scoreSystemCatalogEntry(line, *sysVariants);
        } else {
            sc = engines::PixelcadeArtResolver::scoreCatalogEntryWithPlan(line, st->plan);
        }
        if (sc <= 0) return false;

        const bool isPng = (strcasecmp(line + len - 4U, ".png") == 0);
        if (isPng) {
            if (sc > st->bestPngScore) {
                st->bestPngScore = sc;
                copySafeCStr(st->bestPngFile, sizeof(st->bestPngFile), line);
            }
        } else {
            if (sc > st->bestGifScore) {
                st->bestGifScore = sc;
                copySafeCStr(st->bestGifFile, sizeof(st->bestGifFile), line);
            }
        }
        // Fast-exit ONLY on top `.png` match (`>= 2002` for system variant #0 `.png`, `>= 1044` for exact `<rom>.png`)
        // so `.gif` NEVER preempts `.png` on the very next alphabetical line!
        return (st->bestPngScore >= 2002 || (!job.isSystem && st->bestPngScore >= 1044));
    };

    bool cancelled = false;
    bool scannedFromPsram = false;

#if AM_CAP_PSRAM_FEATURES
    const bool hasPsram = syncHasPsram();
    if (hasPsram) {
        if (!m_cachedCatalogPsram || m_cachedCatalogLen < 4U ||
            strcmp(m_cachedCatalogPath, catalogPath) != 0) {
            freeCatalogPsramCache();

            FsFile catFile{};
            size_t fileSize = 0U;
            {
                SdLockGuard guard(pdMS_TO_TICKS(500));
                if (guard && sd.exists(catalogPath)) {
                    catFile = sd.open(catalogPath, FILE_OPEN_READ);
                    if (catFile) {
                        fileSize = catFile.size();
                    }
                }
            }
            if (catFile) {
                static constexpr size_t kMaxPsramCatalogBytes = 384U * 1024U;
                static constexpr size_t kPsramLoadChunk = 16384U;
                if (fileSize >= 4U && fileSize <= kMaxPsramCatalogBytes) {
                    char* psBuf = static_cast<char*>(
                        heap_caps_malloc(fileSize + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                    );
                    if (psBuf) {
                        size_t totalRead = 0U;
                        while (totalRead < fileSize) {
                            if (m_workerStopRequested.load(std::memory_order_acquire) ||
                                m_activeArtReqId.load(std::memory_order_acquire) != job.reqId) {
                                cancelled = true;
                                break;
                            }
                            const size_t want = ((fileSize - totalRead) < kPsramLoadChunk)
                                ? (fileSize - totalRead)
                                : kPsramLoadChunk;
                            int nRead = 0;
                            {
                                SdLockGuard guard(pdMS_TO_TICKS(500));
                                if (!guard) {
                                    cancelled = true;
                                    break;
                                }
                                nRead = catFile.read(reinterpret_cast<uint8_t*>(psBuf + totalRead), want);
                            }
                            if (nRead <= 0) break;
                            totalRead += static_cast<size_t>(nRead);
                            esp_task_wdt_reset();
                        }
                        if (!cancelled && totalRead == fileSize) {
                            psBuf[totalRead] = '\0';
                            m_cachedCatalogPsram = psBuf;
                            m_cachedCatalogLen = totalRead;
                            copySafeCStr(m_cachedCatalogPath, sizeof(m_cachedCatalogPath), catalogPath);
                        } else {
                            free(psBuf);
                        }
                    }
                }
                (void)closeSdFileSafely(catFile, nullptr, false);
            }
        }

        if (!cancelled && m_cachedCatalogPsram && m_cachedCatalogLen >= 4U &&
            strcmp(m_cachedCatalogPath, catalogPath) == 0) {
            scannedFromPsram = true;
            const char* buf = m_cachedCatalogPsram;
            const size_t total = m_cachedCatalogLen;
            size_t lineStart = 0U;
            uint32_t linesChecked = 0U;

            for (size_t pos = 0U; pos <= total; ++pos) {
                const bool atEnd = (pos == total);
                const char c = atEnd ? '\n' : buf[pos];
                if (c == '\n') {
                    size_t len = pos - lineStart;
                    if (len > 0U && buf[lineStart + len - 1U] == '\r') {
                        --len;
                    }
                    if (len > 0U && len + 1U < sizeof(st->lineBuf)) {
                        memcpy(st->lineBuf, buf + lineStart, len);
                        st->lineBuf[len] = '\0';
                        if (evaluateLine(st->lineBuf, len)) {
                            break;
                        }
                    }
                    lineStart = pos + 1U;
                    if ((++linesChecked & 511U) == 0U) {
                        esp_task_wdt_reset();
                        if (m_workerStopRequested.load(std::memory_order_acquire) ||
                            m_activeArtReqId.load(std::memory_order_acquire) != job.reqId) {
                            cancelled = true;
                            break;
                        }
                    }
                }
            }
            esp_task_wdt_reset();
        }
    }
#endif // AM_CAP_PSRAM_FEATURES

    if (!cancelled && !scannedFromPsram) {
        static constexpr size_t kScanChunkBytes = 4096U;
        std::unique_ptr<uint8_t[]> chunk(new (std::nothrow) uint8_t[kScanChunkBytes]);
        if (!chunk) return false;

        FsFile catFile{};
        {
            SdLockGuard guard(pdMS_TO_TICKS(500));
            if (!guard) return false;
            catFile = sd.open(catalogPath, FILE_OPEN_READ);
            if (!catFile) return false;
        }

        size_t lineLen = 0U;
        bool lineOverflow = false;
        while (true) {
            if (m_workerStopRequested.load(std::memory_order_acquire) ||
                m_activeArtReqId.load(std::memory_order_acquire) != job.reqId) {
                cancelled = true;
                break;
            }

            int nRead = 0;
            {
                SdLockGuard guard(pdMS_TO_TICKS(500));
                if (!guard) {
                    cancelled = true;
                    break;
                }
                nRead = catFile.read(chunk.get(), kScanChunkBytes);
            }
            if (nRead <= 0) break;

            for (int i = 0; i < nRead; ++i) {
                char c = static_cast<char>(chunk[static_cast<size_t>(i)]);
                if (c == '\r') continue;
                if (c == '\n') {
                    if (!lineOverflow && lineLen > 0U) {
                        st->lineBuf[lineLen] = '\0';
                        if (evaluateLine(st->lineBuf, lineLen)) {
                            nRead = 0;
                            break;
                        }
                    }
                    lineLen = 0U;
                    lineOverflow = false;
                } else if (!lineOverflow) {
                    if (lineLen + 1U < sizeof(st->lineBuf)) {
                        st->lineBuf[lineLen++] = c;
                    } else {
                        lineOverflow = true;
                    }
                }
            }
            esp_task_wdt_reset();
            if (nRead == 0) break;
        }

        if (!cancelled && !lineOverflow && lineLen > 0U) {
            st->lineBuf[lineLen] = '\0';
            (void)evaluateLine(st->lineBuf, lineLen);
        }

        (void)closeSdFileSafely(catFile, nullptr, false);
    }

    if (cancelled || (st->bestPngScore <= 0 && st->bestGifScore <= 0)) {
        outMatchedFilename[0] = '\0';
        return false;
    }

    if (st->bestPngScore >= st->bestGifScore && st->bestPngScore > 0) {
        copySafeCStr(outMatchedFilename, outCap, st->bestPngFile);
        if (outFallbackFilename && fallbackCap > 0U && st->bestGifScore > 0) {
            copySafeCStr(outFallbackFilename, fallbackCap, st->bestGifFile);
        }
    } else {
        copySafeCStr(outMatchedFilename, outCap, st->bestGifFile);
        if (outFallbackFilename && fallbackCap > 0U && st->bestPngScore > 0) {
            copySafeCStr(outFallbackFilename, fallbackCap, st->bestPngFile);
        }
    }
    return outMatchedFilename[0] != '\0';
#else
    (void)catalogPath;
    (void)job;
    (void)sysVariants;
    (void)outFallbackFilename;
    (void)fallbackCap;
    return false;
#endif
}

bool FrontendSyncEngine::downloadExactPixelcadeFile(
    const char* remoteFolder,
    const char* remoteFilename,
    const char* saveFolder,
    const char* localStem,
    uint32_t reqId,
    std::unique_ptr<net::SecureHttpSession>& session,
    char* outSavedPath,
    size_t outCap,
    bool* outDefinitive404,
    bool* outPermanentSkip
) {
    if (outSavedPath && outCap > 0U) outSavedPath[0] = '\0';
    if (outDefinitive404) *outDefinitive404 = false;
    if (outPermanentSkip) *outPermanentSkip = false;
#if defined(ESP32) && !defined(UNIT_TEST) && AM_CAP_PSRAM_FEATURES
    if (!syncHasPsram()) {
        return false;
    }
    if (!remoteFolder || !remoteFilename || !saveFolder || !localStem ||
        remoteFolder[0] == '\0' || remoteFilename[0] == '\0' || localStem[0] == '\0') {
        return false;
    }

    const size_t rLen = strlen(remoteFilename);
    const char* ext = ".png";
    if (rLen >= 4U && strcasecmp(remoteFilename + rLen - 4U, ".gif") == 0) {
        ext = ".gif";
    }

    char dirPath[64];
    char finalPath[192];
    char tmpPath[128];
    snprintf(dirPath, sizeof(dirPath), "/pixelcade/%s", saveFolder);
    const int fpLen = snprintf(finalPath, sizeof(finalPath), "%s/%s%s", dirPath, localStem, ext);
    const int tpLen = snprintf(tmpPath, sizeof(tmpPath), "%s/.dl_%u.tmp", dirPath, static_cast<unsigned>(reqId & 0xFFFFU));
    if (fpLen <= 0 || static_cast<size_t>(fpLen) >= sizeof(finalPath) ||
        tpLen <= 0 || static_cast<size_t>(tpLen) >= sizeof(tmpPath)) {
        return false;
    }

    struct ArtNetBusyGuard {
        std::atomic<bool>& flag;
        bool engaged{true};
        explicit ArtNetBusyGuard(std::atomic<bool>& f) : flag(f) {
            flag.store(true, std::memory_order_seq_cst);
        }
        void release() {
            if (engaged) {
                engaged = false;
                flag.store(false, std::memory_order_release);
            }
        }
        ~ArtNetBusyGuard() { release(); }
    } netBusyGuard(m_artNetBusy);

    if (m_workerStopRequested.load(std::memory_order_acquire) ||
        m_activeArtReqId.load(std::memory_order_seq_cst) != reqId) {
        return false;
    }

    if (!session || session->isAborted() || session->state() == net::SessionState::Closed) {
        net::SecureHttpOptions opts;
        opts.ownerId = net::OWNER_ARTWORK;
        opts.followRedirects = true;
        session.reset(new (std::nothrow) net::SecureHttpSession(
            net::SecureHttpClient::session("raw.githubusercontent.com", 443, opts)));
        if (!session) return false;
    }

    String encFolder = urlEncodeSegment(remoteFolder);
    String encFile = urlEncodeSegment(remoteFilename);
    String urlPath = "/red77290/pixelcade/master/" + encFolder + "/" + encFile;
    LOGI("RetroFrontend", "Downloading Pixelcade art %s -> %s", urlPath.c_str(), finalPath);

    auto resp = session->get(urlPath);
    if (m_workerStopRequested.load(std::memory_order_acquire) ||
        m_activeArtReqId.load(std::memory_order_acquire) != reqId ||
        session->isAborted()) {
        session->abort();
        session.reset();
        return false;
    }
    if (!resp.ok()) {
        if (resp.statusCode() == 404) {
            if (outDefinitive404) *outDefinitive404 = true;
            if (outPermanentSkip) *outPermanentSkip = true;
        }
        return false;
    }

    const bool hasPsram = syncHasPsram();
    const size_t maxArtBytes = hasPsram ? (768U * 1024U) : (256U * 1024U);
    const size_t expectedLen = resp.contentLength();
    if (expectedLen > maxArtBytes) {
        LOGW("RetroFrontend", "Skipping oversized marquee (%u B > %u B): %s",
             static_cast<unsigned>(expectedLen), static_cast<unsigned>(maxArtBytes), remoteFilename);
        if (outPermanentSkip) *outPermanentSkip = true;
        session->abort();
        session.reset();
        return false;
    }

    static constexpr size_t kDownloadChunkBytes = 1024U;
    std::unique_ptr<uint8_t[]> chunk(new (std::nothrow) uint8_t[kDownloadChunkBytes]);
    if (!chunk) {
        session->abort();
        session.reset();
        return false;
    }

    FsFile outFile{};
    {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (!guard) {
            session->abort();
            session.reset();
            return false;
        }
        if (!sd.exists("/pixelcade")) sd.mkdir("/pixelcade");
        if (!sd.exists(dirPath)) sd.mkdir(dirPath);
        if (sd.exists(tmpPath)) sd.remove(tmpPath);
        outFile = sd.open(tmpPath, FILE_OPEN_WRITE);
        if (!outFile) {
            session->abort();
            session.reset();
            return false;
        }
    }

    Stream& stream = resp.stream();
    uint8_t hdrBuf[24];
    size_t hdrCollected = 0U;
    bool hdrValidated = false;
    size_t totalWritten = 0U;
    uint32_t lastReadMs = millis();
    bool failed = false;
    bool permanentReject = false;
    bool aborted = false;

    auto validateImageHeader = [&](const uint8_t* h, size_t n) -> bool {
        if (n < 10U) return false;
        // PNG magic + IHDR dimensions <= 512x512
        if (h[0] == 0x89U && h[1] == 'P' && h[2] == 'N' && h[3] == 'G' && n >= 24U) {
            uint32_t w = (static_cast<uint32_t>(h[16]) << 24) |
                         (static_cast<uint32_t>(h[17]) << 16) |
                         (static_cast<uint32_t>(h[18]) << 8) |
                         static_cast<uint32_t>(h[19]);
            uint32_t hg = (static_cast<uint32_t>(h[20]) << 24) |
                          (static_cast<uint32_t>(h[21]) << 16) |
                          (static_cast<uint32_t>(h[22]) << 8) |
                          static_cast<uint32_t>(h[23]);
            return (w > 0U && w <= 512U && hg > 0U && hg <= 512U);
        }
        // GIF87a / GIF89a + logical screen <= 512x512
        if (h[0] == 'G' && h[1] == 'I' && h[2] == 'F' && h[3] == '8' &&
            (h[4] == '7' || h[4] == '9') && h[5] == 'a') {
            uint16_t w = static_cast<uint16_t>(h[6]) | (static_cast<uint16_t>(h[7]) << 8);
            uint16_t hg = static_cast<uint16_t>(h[8]) | (static_cast<uint16_t>(h[9]) << 8);
            return (w > 0U && w <= 512U && hg > 0U && hg <= 512U);
        }
        return false;
    };

    while (expectedLen == 0U || totalWritten < expectedLen) {
        if (m_workerStopRequested.load(std::memory_order_acquire) ||
            m_activeArtReqId.load(std::memory_order_acquire) != reqId ||
            session->isAborted()) {
            aborted = true;
            break;
        }

        int avail = stream.available();
        if (avail > 0) {
            size_t toRead = static_cast<size_t>(avail);
            if (toRead > kDownloadChunkBytes) toRead = kDownloadChunkBytes;
            if (expectedLen > 0U && (totalWritten + toRead) > expectedLen) {
                toRead = expectedLen - totalWritten;
            }
            const size_t nRead = stream.readBytes(reinterpret_cast<char*>(chunk.get()), toRead);
            if (nRead > 0U) {
                if ((totalWritten + nRead) > maxArtBytes) {
                    failed = true;
                    permanentReject = true;
                    break;
                }
                if (!hdrValidated) {
                    const size_t copyN = ((hdrCollected + nRead) <= sizeof(hdrBuf))
                        ? nRead
                        : (sizeof(hdrBuf) - hdrCollected);
                    if (copyN > 0U) {
                        memcpy(hdrBuf + hdrCollected, chunk.get(), copyN);
                        hdrCollected += copyN;
                    }
                    if (hdrCollected >= sizeof(hdrBuf) ||
                        (expectedLen > 0U && (totalWritten + nRead) == expectedLen)) {
                        if (!validateImageHeader(hdrBuf, hdrCollected)) {
                            LOGW("RetroFrontend", "Rejected invalid/oversized image header in %s", remoteFilename);
                            failed = true;
                            permanentReject = true;
                            break;
                        }
                        hdrValidated = true;
                    }
                }
                {
                    SdLockGuard guard(pdMS_TO_TICKS(500));
                    if (!guard || outFile.write(chunk.get(), nRead) != nRead) {
                        failed = true;
                        break;
                    }
                }
                totalWritten += nRead;
                lastReadMs = millis();
            }
        } else {
            if (!session->isConnected() && stream.available() <= 0) {
                break;
            }
            if ((millis() - lastReadMs) > 3500U) {
                failed = true;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(2));
        }
        esp_task_wdt_reset();
    }

    if (!hdrValidated && !aborted && !failed) {
        hdrValidated = validateImageHeader(hdrBuf, hdrCollected);
        if (!hdrValidated) {
            failed = true;
            permanentReject = true;
        }
    }
    if (permanentReject && outPermanentSkip) {
        *outPermanentSkip = true;
    }

    if (aborted || failed) {
        session->abort();
        session.reset();
    } else {
        resp.consume();
    }
    netBusyGuard.release();

    const bool complete = !aborted && !failed && hdrValidated && totalWritten >= 32U &&
                          (expectedLen == 0U || totalWritten == expectedLen);
    if (!closeSdFileSafely(outFile, complete ? nullptr : tmpPath, complete)) {
        return false;
    }

    bool committed = false;
    if (complete) {
        for (int attempt = 0; attempt < 20; ++attempt) {
            esp_task_wdt_reset();
            SdLockGuard guard(pdMS_TO_TICKS(500));
            if (guard) {
                if (sd.exists(finalPath)) sd.remove(finalPath);
                committed = sd.rename(tmpPath, finalPath);
                if (!committed && sd.exists(tmpPath)) {
                    sd.remove(tmpPath);
                }
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    if (committed) {
        copySafeCStr(outSavedPath, outCap, finalPath);
        return true;
    }
    return false;
#else
    (void)remoteFolder;
    (void)remoteFilename;
    (void)saveFolder;
    (void)localStem;
    (void)reqId;
    (void)session;
    (void)outPermanentSkip;
    return false;
#endif
}

String FrontendSyncEngine::cleanSystemName(const String& rawSystem) {
    return engines::PixelcadeArtResolver::cleanSystemName(rawSystem);
}

String FrontendSyncEngine::formatDisplayTitle(const String& rawName) {
    return engines::PixelcadeArtResolver::formatDisplayTitle(rawName);
}

std::vector<FrontendSyncEngine::SystemVariant> FrontendSyncEngine::getSystemNameVariants(const String& rawSystem) {
    return engines::PixelcadeArtResolver::getSystemNameVariants(rawSystem);
}

#if AM_CAP_PSRAM_FEATURES
std::vector<FrontendSyncEngine::SystemVariant> FrontendSyncEngine::getSystemNameVariantsMapped(
    const std::map<String, std::vector<String>>& mappings,
    const String& rawSystem) {
    return engines::PixelcadeArtResolver::getSystemNameVariantsMapped(mappings, rawSystem);
}
#endif

String FrontendSyncEngine::mapSystemToPixelcadeFolder(const String& systemId) {
    return engines::PixelcadeArtResolver::mapSystemToPixelcadeFolder(systemId);
}

String FrontendSyncEngine::getSecondaryPixelcadeFolder(const String& systemId) {
    return engines::PixelcadeArtResolver::getSecondaryPixelcadeFolder(systemId);
}

bool FrontendSyncEngine::isKnownEmptyPixelcadeFolder(const char* folder) {
    return engines::PixelcadeArtResolver::isKnownEmptyPixelcadeFolder(folder);
}

String FrontendSyncEngine::extractSystemFromRomPath(const char* currentSys, const char* romPath) {
    return engines::PixelcadeArtResolver::extractSystemFromRomPath(currentSys, romPath);
}

void FrontendSyncEngine::sanitizeLocalStem(const char* raw, char* out, size_t outCap) {
    engines::PixelcadeArtResolver::sanitizeLocalStem(raw, out, outCap);
}

void FrontendSyncEngine::normalizeMarqueeKey(const char* raw, char* out, size_t outCap) {
    engines::PixelcadeArtResolver::normalizeMarqueeKey(raw, out, outCap);
}

int FrontendSyncEngine::scoreCatalogEntry(
    const char* candidateFile,
    const char* rawGame,
    const char* rawTitle,
    const char* normGame,
    const char* normTitle
) {
    return engines::PixelcadeArtResolver::scoreCatalogEntry(candidateFile, rawGame, rawTitle, normGame, normTitle);
}

String FrontendSyncEngine::urlEncodeSegment(const char* raw) {
    return engines::PixelcadeArtResolver::urlEncodeSegment(raw);
}

uint32_t FrontendSyncEngine::hashArtKey(const char* folder, const char* name) {
    return engines::PixelcadeArtResolver::hashArtKey(folder, name);
}

bool FrontendSyncEngine::isMissingArtHashCached(uint32_t needle) const {
    if (needle == 0U) return false;
    for (size_t i = 0; i < MISSING_ART_CACHE_SIZE; ++i) {
        if (m_missingGameArtHashes[i] == needle) {
            return true;
        }
    }
    return false;
}

void FrontendSyncEngine::recordMissingArtHash(uint32_t needle) {
    if (needle == 0U || isMissingArtHashCached(needle)) {
        return;
    }
    m_missingGameArtHashes[m_missingGameArtWriteIdx % MISSING_ART_CACHE_SIZE] = needle;
    m_missingGameArtWriteIdx = static_cast<uint8_t>((m_missingGameArtWriteIdx + 1U) % MISSING_ART_CACHE_SIZE);
}

bool FrontendSyncEngine::isMissingCatalogHashCached(uint32_t needle) const {
    if (needle == 0U) return false;
    for (size_t i = 0; i < MISSING_CATALOG_CACHE_SIZE; ++i) {
        if (m_missingCatalogHashes[i] == needle) {
            return true;
        }
    }
    return false;
}

void FrontendSyncEngine::recordMissingCatalogHash(uint32_t needle) {
    if (needle == 0U || isMissingCatalogHashCached(needle)) {
        return;
    }
    m_missingCatalogHashes[m_missingCatalogWriteIdx % MISSING_CATALOG_CACHE_SIZE] = needle;
    m_missingCatalogWriteIdx = static_cast<uint8_t>((m_missingCatalogWriteIdx + 1U) % MISSING_CATALOG_CACHE_SIZE);
}

#if AM_CAP_PSRAM_FEATURES
std::map<String, std::vector<String>> FrontendSyncEngine::loadMappingsFromSD() {
    std::map<String, std::vector<String>> mappings;
    if (!syncHasPsram()) {
        return mappings;
    }

    static constexpr size_t kMaxCustomSystemMappings = 128U;
    const char* jsonPaths[] = { "/pixelcade/systems.json", "/systems.json" };
    bool loadedJson = false;

    SdLockGuard guard(pdMS_TO_TICKS(2000));
    if (!guard) return mappings;

    for (const char* p : jsonPaths) {
        FsFile f = sd.open(p, FILE_OPEN_READ);
        if (f) {
            SpiRamJsonDocument doc(8192);
            DeserializationError err = deserializeJson(doc, f);
            f.close();
            if (!err && doc.is<JsonObject>()) {
                JsonObject root = doc.as<JsonObject>();
                for (JsonPair kv : root) {
                    if (mappings.size() >= kMaxCustomSystemMappings || ESP.getFreeHeap() < 32768U) {
                        break;
                    }
                    String key = String(kv.key().c_str());
                    key.trim();
                    key.toLowerCase();
                    std::vector<String> targets;
                    if (kv.value().is<JsonArray>()) {
                        for (JsonVariant val : kv.value().as<JsonArray>()) {
                            if (val.is<const char*>()) {
                                targets.push_back(String(val.as<const char*>()));
                            }
                        }
                    } else if (kv.value().is<const char*>()) {
                        targets.push_back(String(kv.value().as<const char*>()));
                    }
                    if (key.length() > 0 && targets.size() > 0) {
                        mappings[key] = targets;
                    }
                }
                LOGI("RetroFrontend", "Loaded system mappings from SD JSON: %s (%u entries)", p, (unsigned int)mappings.size());
                loadedJson = true;
                break;
            }
        }
    }

    if (!loadedJson) {
        const char* csvPaths[] = { "/pixelcade/console.csv", "/console.csv" };
        for (const char* p : csvPaths) {
            FsFile f = sd.open(p, FILE_OPEN_READ);
            if (f) {
                while (f.available() && mappings.size() < kMaxCustomSystemMappings && ESP.getFreeHeap() >= 32768U) {
                    String line = f.readStringUntil('\n');
                    line.trim();
                    if (line.length() == 0 || line.startsWith("#")) continue;
                    int commaIdx = line.indexOf(',');
                    if (commaIdx != -1) {
                        String key = line.substring(0, commaIdx);
                        key.trim();
                        key.toLowerCase();
                        String rest = line.substring(commaIdx + 1);
                        std::vector<String> targets;
                        while (rest.length() > 0) {
                            int nextComma = rest.indexOf(',');
                            String target;
                            if (nextComma != -1) {
                                target = rest.substring(0, nextComma);
                                rest = rest.substring(nextComma + 1);
                            } else {
                                target = rest;
                                rest = "";
                            }
                            target.trim();
                            if (target.length() > 0) {
                                targets.push_back(target);
                            }
                        }
                        if (key.length() > 0 && targets.size() > 0) {
                            mappings[key] = targets;
                        }
                    }
                }
                f.close();
                LOGI("RetroFrontend", "Loaded system mappings from SD CSV: %s (%u entries)", p, (unsigned int)mappings.size());
                break;
            }
        }
    }
    return mappings;
}
#endif
