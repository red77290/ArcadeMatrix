#pragma once
#include <Arduino.h>
#include <atomic>
#include "../../include/core/EngineContract.h"
#include "../services/GNewsService.h"

/**
 * @class GNewsEngine
 * @brief Live breaking news ticker engine rendering headlines and article content from GNews API across all matrix resolutions.
 */
class GNewsEngine : public IEngine {
public:
    enum class ScrollState {
        PauseStart,
        Scrolling,
        PauseEnd
    };

    GNewsEngine();
    ~GNewsEngine() override;

    EngineError initialize(EngineContext* context, const EngineConfig* config) override;
    void prefetchData() override;
    bool needsTlsFetch() const override;
    void activate() override;
    void update(EngineContext* context) override;
    void render(EngineContext* context) override;
    void deactivate() override;
    bool shutdownForDestruction() override;
    void onConfigChanged(const EngineConfig* config) override;
    bool isFinished() const override;
    bool selfPaced() const override { return true; }
    bool isRealtime() const override { return true; }
    bool needsClear() const override { return false; }
    bool evictOnInactiveLowMemory() const override { return true; }
    bool consumePipelineReevalRequest() override {
        const bool v = m_needsPipelineReeval;
        m_needsPipelineReeval = false;
        return v;
    }

    void onDisplayGeometryChanged(const DisplayGeometry& geometry) override {
        _geometry = geometry;
        cachedArticleIndex = -1;
        currentPageIndex = 0;
    }

private:
    // Configuration properties
    String config_api_key = "";
    String config_category = "technology";
    String config_keywords = "";
    String config_lang = "auto";
    String config_country = "auto";
    int config_max_articles = 5;
    int config_articles_per_rotation = 2;
    int config_cache_ttl_min = 30;
    int config_requests_per_day = 10;
    bool config_force_refresh = false;
    bool config_show_title = false;
    bool config_show_description = false;
    bool config_show_content = true;
    String config_display_mode = "smooth_scroll";
    int config_scroll_speed = 3;
    int config_scroll_pause_start_ms = 1200;
    int config_scroll_pause_end_ms = 1000;
    int config_article_duration_sec = 12;
    String config_theme = "category_dynamic";
    bool config_show_category_badge = true;
    bool config_show_source = true;
    bool config_show_time_ago = true;
    bool config_show_beacon = true;
    bool config_show_progress_dots = true;

    // Runtime state
    DisplayGeometry _geometry;
    size_t currentArticleIndex = 0;
    uint8_t m_shuffledOrder[GNEWS_MAX_ARTICLES] = {};
    size_t m_shufflePos = 0;
    size_t m_shuffleCount = 0;
    bool m_needsInitialPick = true;
    bool m_needsArticleReload = false;
    bool m_hasActiveArticle = false;
    uint32_t m_lastSeenSeq = 0;
    char m_activeCategory[24] = "News";
    uint16_t m_activeBadgeColor = 0xDEFB;
    size_t m_activeTotalCount = 0;
    uint8_t m_cachedStatus = 1;
    size_t m_articlesShownThisCycle = 0;
    uint32_t m_activateTimeMs = 0;
    size_t currentPageIndex = 0;
    size_t totalPages = 1;
    uint32_t lastPageSwitchTime = 0;
    int lastMatrixW = 0;
    int lastMatrixH = 0;

    int scrollPixelOffset = 0;
    uint32_t sourceMarqueeOffset = 0;
    ScrollState scrollState = ScrollState::PauseStart;
    uint32_t stateStartTime = 0;
    uint32_t m_scrollRemUs = 0;
    uint32_t lastScrollTick = 0;
    uint32_t lastSourceTick = 0;
    uint32_t lastArticleSwitchTime = 0;
    float beaconPulse = 0.0f;

    // Multi-line display pre-allocated static cache (Zero allocation on Core 1 hot path)
    static constexpr size_t MAX_DISPLAY_ROWS = 32;
    static constexpr size_t MAX_ROW_CHARS = 64;
    char cachedDisplayLines[MAX_DISPLAY_ROWS][MAX_ROW_CHARS];
    size_t cachedLineCount = 0;
    int cachedMaxScroll = 0;
    int cachedArticleIndex = -1;

    char formattedHeadline[768];
    char formattedSource[64];

    static const char* getCategoryShort(const char* category);
    bool applyConfig(const EngineConfig* config);
    void prepareHeadlineText(const GNewsArticle& article);
    static void formatGNewsText(const char* utf8Input, char* output, size_t maxLen);
    void pickNextRandomArticle(size_t count);
    bool latchArticleAtIndex(size_t index, int mW, int mH, uint32_t now);
    bool latchNextRandomArticle(int mW, int mH, uint32_t now);
    void rebuildLayoutCache(int mW, int mH, uint32_t now);
    void advanceToNextArticle(int mW, int mH, uint32_t now);
    void wrapTextToLines(const char* text, int maxW);
    void distributeTextToRows(const char* text, int numRows);
    uint16_t resolveBadgeColor(uint16_t badgeColor) const;
    bool renderCommonBodyModes(EngineContext* context, int xPad, int bodyY, int clipTopY, int lineSpacing, int linesPerPage);
    void renderSerpentine(EngineContext* context, const char* title, int bodyY, int clipMinX, int clipMaxX, int clipMinY, int clipMaxY, int lineSpacing, int numRows);
    void renderWide(EngineContext* context, const char* category, uint16_t badgeColor, size_t totalCount);
    void renderCompact(EngineContext* context, const char* category, uint16_t badgeColor, size_t totalCount);
    void renderVertical(EngineContext* context, const char* category, uint16_t badgeColor, size_t totalCount);

    // Background fetch task on Core 0 (keeps Core 1 60 FPS lock-free)
    TaskHandle_t m_fetchTask = nullptr;
    std::atomic<bool> m_stopFetch{false};
    std::atomic<bool> m_fetchExited{true};
    std::atomic<bool> m_fetchRequested{false};
    std::atomic<bool> m_purgeRequested{false};
    bool m_hasPsram = false;
    bool m_needsPipelineReeval = false;
    bool m_retriedBulkDefer = false;

    void startFetchTask();
    void stopFetchTask();
    static void fetchTaskEntry(void* arg);
    void fetchWorker();
};

class GNewsEngineDescriptorHandler : public IEngineDescriptorHandler {
public:
    EngineDescriptor getDescriptor() const override;
};
