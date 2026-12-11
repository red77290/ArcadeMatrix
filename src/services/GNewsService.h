#pragma once
#include <Arduino.h>
#include <atomic>
#include <mutex>
#include <vector>
#include <cstring>

#ifndef GNEWS_ARTICLE_H
#define GNEWS_ARTICLE_H
struct GNewsArticle {
    char title[192];
    char description[256];
    char content[320];
    char source[48];
    char category[24];
    uint32_t publishedEpoch;
    uint16_t badgeColor;
};

static constexpr size_t GNEWS_MAX_ARTICLES = 10;

struct GNewsSnapshot {
    // Lazily allocated (PSRAM first). Keeping the 10 fixed-size articles inline made the global
    // GNewsService object a 7.3 KB .bss block permanently reserved in internal DRAM, even when the
    // GNews engine was never instantiated. Internal DRAM is the scarce resource on this board:
    // mbedTLS forces every allocation of 4 KB or less into it, so that static cost was directly
    // eating the budget TLS handshakes need. Indexing syntax at call sites is unchanged.
    GNewsArticle* articles = nullptr;
    size_t count = 0;
    uint32_t lastFetchTime = 0;
    uint32_t lastFetchEpoch = 0;
    bool hasData = false;
    bool fetchSuccess = false;
    uint8_t status = 1; // 0=OK, 1=EMPTY_KEY, 2=INVALID_KEY, 3=RATE_LIMITED, 4=NETWORK_ERROR, 5=LOADING
};
#endif

/**
 * @class GNewsService
 * @brief Autonomous background service fetching top headlines and search articles from GNews API.
 */
class GNewsService {
public:
    GNewsService();
    ~GNewsService();

    void fetchNews(const String& apiKey, const String& category, const String& keywords,
                   const String& lang, const String& country, int maxArticles, int cacheTtlMin,
                   int requestsPerDay = 10, bool forceRefresh = false);

    const GNewsSnapshot& getSnapshot() const;
    uint32_t getGeneration() const { return _seq.load(std::memory_order_acquire); }
    bool tryReadMetaLockFree(size_t& outCount, bool& outHasData, uint8_t& outStatus, uint32_t& outSeq) const;
    bool tryReadArticleLockFree(size_t index, GNewsArticle& outArticle, size_t& outCount,
                                bool& outHasData, uint8_t& outStatus, uint32_t& outSeq) const;
    bool hasData() const;
    bool isLoadedFromSd() const { return _loadedFromSd; }
    bool needsFetchNow(const String& apiKey, int cacheTtlMin, int requestsPerDay, bool forceRefresh) const;
    void purgeArticles();
    void loadFromSd();
    void saveToSd();
    String getQuotaStatusString() const;

    static uint16_t getCategoryColor(const char* category);
    void releaseArticleStorage();

private:
    struct SeqWriteGuard {
        std::atomic<uint32_t>& seq;
        explicit SeqWriteGuard(std::atomic<uint32_t>& s) : seq(s) {
            seq.fetch_add(1U, std::memory_order_acq_rel);
        }
        ~SeqWriteGuard() {
            seq.fetch_add(1U, std::memory_order_release);
        }
    };

    mutable std::mutex _mutex;
    std::atomic<uint32_t> _seq{0};
    GNewsSnapshot _snapshot;
    String _lastApiKey;
    String _lastCategory;
    String _lastKeywords;
    String _lastLang;
    String _lastCountry;
    int _lastMaxArticles = 5;
    int _lastRequestsPerDay = 10;
    size_t _catRoundRobinIdx = 0;
    size_t _activeKeyIdx = 0;
    std::vector<String> _apiKeys;
    std::vector<uint32_t> _keyUsages;
    int _lastFetchDay = -1;
    uint32_t _lastAttemptTime = 0;
    uint32_t _lastAttemptEpoch = 0;
    uint32_t _consecutiveFailures = 0;
    bool _loadedFromSd = false;
    bool _hasPersistedArticles = false;

    bool parseGNewsJson(Stream& stream, const char* defaultCategory, std::vector<GNewsArticle>& outArticles);
    bool loadArticlesOnlyFromSd();
    bool tryReadLockFreeImpl(size_t index, GNewsArticle* outArticle, size_t& outCount,
                             bool& outHasData, uint8_t& outStatus, uint32_t& outSeq) const;

    /**
     * @brief Allocate the article storage on first use, preferring PSRAM.
     * @return true when _snapshot.articles is usable, false when allocation failed.
     */
    bool ensureArticleStorage();
};

extern GNewsService gnewsService;
