#include "GNewsService.h"
#include "../engines/GNewsTickerUtils.h"
#include "../core/Logger.h"
#include "../core/I18n.h"
#include "../core/NetworkBudget.h"
#include "../core/net/SecureHttpClient.h"
#include <WiFi.h>
#include <ArduinoJson.h>
#include "../core/SDUtils.h"
#include "../core/SdLockGuard.h"
#include <esp_heap_caps.h>
#include <esp_task_wdt.h>

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")
#endif

GNewsService gnewsService;

GNewsService::GNewsService() {
    _snapshot.count = 0;
    _snapshot.hasData = false;
    _snapshot.fetchSuccess = false;
    _snapshot.lastFetchTime = 0;
    _snapshot.lastFetchEpoch = 0;
    _snapshot.status = 1; // EMPTY_KEY
}

GNewsService::~GNewsService() {
    releaseArticleStorage();
}

bool GNewsService::ensureArticleStorage() {
    if (_snapshot.articles) return true;

    const size_t bytes = sizeof(GNewsArticle) * GNEWS_MAX_ARTICLES;
    // Prefer PSRAM: this block is only read by the render path, never from an ISR or DMA.
    void* block = nullptr;
    if (psramFound()) {
        block = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    }
    if (!block) {
        block = malloc(bytes);
    }
    if (!block) {
        LOGE("GNewsService", "Failed to allocate %u bytes of article storage", (unsigned)bytes);
        return false;
    }

    memset(block, 0, bytes);
    _snapshot.articles = static_cast<GNewsArticle*>(block);
    return true;
}

void GNewsService::releaseArticleStorage() {
    std::lock_guard<std::mutex> lock(_mutex);
    SeqWriteGuard seqGuard(_seq);
    if (_snapshot.articles) {
        heap_caps_free(_snapshot.articles);
        _snapshot.articles = nullptr;
    }
    _snapshot.count = 0;
    _snapshot.hasData = false;
}

const GNewsSnapshot& GNewsService::getSnapshot() const {
    return _snapshot;
}

bool GNewsService::tryReadLockFreeImpl(size_t index, GNewsArticle* outArticle, size_t& outCount,
                                       bool& outHasData, uint8_t& outStatus, uint32_t& outSeq) const {
    const uint32_t s1 = _seq.load(std::memory_order_acquire);
    if ((s1 & 1U) != 0U) {
        return false;
    }
    const GNewsArticle* arts = _snapshot.articles;
    const size_t cnt = _snapshot.articles ? _snapshot.count : 0;
    const bool hd = _snapshot.hasData && (arts != nullptr) && (cnt > 0);
    const uint8_t st = _snapshot.status;
    if (hd && outArticle != nullptr) {
        const size_t safeIdx = (index < cnt) ? index : 0;
        std::memcpy(outArticle, &arts[safeIdx], sizeof(GNewsArticle));
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    const uint32_t s2 = _seq.load(std::memory_order_acquire);
    if (s1 != s2) {
        return false;
    }
    outCount = hd ? cnt : 0;
    outHasData = hd;
    outStatus = st;
    outSeq = s1;
    return true;
}

bool GNewsService::tryReadMetaLockFree(size_t& outCount, bool& outHasData, uint8_t& outStatus, uint32_t& outSeq) const {
    return tryReadLockFreeImpl(0, nullptr, outCount, outHasData, outStatus, outSeq);
}

bool GNewsService::tryReadArticleLockFree(size_t index, GNewsArticle& outArticle, size_t& outCount,
                                          bool& outHasData, uint8_t& outStatus, uint32_t& outSeq) const {
    return tryReadLockFreeImpl(index, &outArticle, outCount, outHasData, outStatus, outSeq);
}

bool GNewsService::hasData() const {
    return _snapshot.articles && _snapshot.hasData && _snapshot.count > 0;
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")
#endif

void GNewsService::purgeArticles() {
    std::lock_guard<std::mutex> lock(_mutex);
    SeqWriteGuard seqGuard(_seq);
    _snapshot.count = 0;
    _snapshot.hasData = false;
    _snapshot.fetchSuccess = false;
    _snapshot.lastFetchTime = 0;
    _snapshot.lastFetchEpoch = 0;
    _lastAttemptTime = 0;
    _lastAttemptEpoch = 0;
    _consecutiveFailures = 0;
    _hasPersistedArticles = false;
}

uint16_t GNewsService::getCategoryColor(const char* category) {
    if (!category) return 0xDEFB; // Cool white
    char lower[32];
    size_t i = 0;
    while (i < sizeof(lower) - 1 && category[i] != '\0') {
        const char c = category[i];
        lower[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
        ++i;
    }
    lower[i] = '\0';

    static constexpr struct { const char* token; uint16_t color; } kRules[] = {
        {"world", 0xF949}, {"nation", 0xF949}, {"break", 0xF949}, // Crimson Red
        {"tech",  0x073F},                                        // Electric Cyan
        {"bus",   0x072E}, {"fin",    0x072E}, {"econ",  0x072E}, // Emerald Green
        {"sport", 0xFC80},                                        // Amber Orange
        {"sci",   0xD01F},                                        // Cosmic Purple
        {"ent",   0xFA10}, {"art",    0xFA10},                    // Hot Pink
        {"heal",  0x1F56},                                        // Seafoam Teal
    };
    for (const auto& r : kRules) {
        if (strstr(lower, r.token) != nullptr) {
            return r.color;
        }
    }
    return 0xDEFB; // Crisp Cool White
}

static void splitCsvTokens(const String& csv, std::vector<String>& out) {
    out.clear();
    int start = 0;
    while (start <= (int)csv.length()) {
        int comma = csv.indexOf(',', start);
        String token = (comma == -1) ? csv.substring(start) : csv.substring(start, comma);
        token.trim();
        if (token.length() > 0) {
            out.push_back(token);
        }
        if (comma == -1) break;
        start = comma + 1;
    }
}

static String cleanNewsText(const char* raw) {
    if (!raw) return "";
    String s = String(raw);
    static constexpr struct { const char* entity; const char* repl; } kEntities[] = {
        {"&quot;", "\""}, {"&apos;", "'"}, {"&#39;", "'"}, {"&amp;", "&"},
        {"&lt;", "<"}, {"&gt;", ">"}, {"&nbsp;", " "}, {"&#8217;", "'"},
        {"&#8216;", "'"}, {"&#8220;", "\""}, {"&#8221;", "\""}, {"&#8211;", "-"},
        {"&#8212;", "-"}, {"&laquo;", "«"}, {"&raquo;", "»"}, {"&#171;", "«"},
        {"&#187;", "»"}, {"&eacute;", "\xC3\xA9"}, {"&egrave;", "\xC3\xA8"},
        {"&agrave;", "\xC3\xA0"}, {"&ccedil;", "\xC3\xA7"}, {"&ecirc;", "\xC3\xAA"},
        {"&euml;", "\xC3\xAB"}, {"&ocirc;", "\xC3\xB4"}, {"&icirc;", "\xC3\xAE"},
        {"&iuml;", "\xC3\xAF"}, {"&ucirc;", "\xC3\xBB"}, {"&ugrave;", "\xC3\xB9"},
        {"&Eacute;", "\xC3\x89"}, {"&Egrave;", "\xC3\x88"}, {"&Agrave;", "\xC3\x80"},
        {"&Ccedil;", "\xC3\x87"}, {"&#233;", "\xC3\xA9"}, {"&#232;", "\xC3\xA8"},
        {"&#224;", "\xC3\xA0"}, {"&#231;", "\xC3\xA7"}, {"&#234;", "\xC3\xAA"},
        {"&#10;", " "}, {"&#13;", " "}
    };
    if (s.indexOf('&') >= 0) {
        for (const auto& e : kEntities) {
            s.replace(e.entity, e.repl);
        }
    }
    if (s.length() > 0) {
        char* buf = s.begin();
        GNewsTickerUtils::collapseWhitespaceInPlace(buf);
        s.remove(strlen(buf));
    }
    return s;
}

static void stripTruncationMarker(String& s) {
    int bracketPos = s.lastIndexOf("[+");
    if (bracketPos > 0) {
        s = s.substring(0, bracketPos);
        s.trim();
    }
    int charsPos = s.lastIndexOf(" chars]");
    if (charsPos > 0) {
        int openPos = s.lastIndexOf('[', charsPos);
        if (openPos > 0) {
            s = s.substring(0, openPos);
            s.trim();
        }
    }
    if (s.endsWith("...")) {
        s = s.substring(0, s.length() - 3);
        s.trim();
    }
}

void GNewsService::saveToSd() {
    SdLockGuard guard(pdMS_TO_TICKS(2000));
    if (!guard) return;
    if (!sd.exists("/")) return;

    const char* tmpPath = "/gnews_cache.json.tmp";
    const char* finalPath = "/gnews_cache.json";
    FsFile f = sd.open(tmpPath, FILE_OPEN_WRITE);
    if (!f) return;

    DynamicJsonDocument doc(16384);
    bool savedWithArticles = false;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        savedWithArticles = (_snapshot.count > 0 && _snapshot.articles != nullptr);
        doc["last_fetch_time"] = _snapshot.lastFetchTime;
        doc["last_fetch_epoch"] = _snapshot.lastFetchEpoch;
        doc["last_fetch_day"] = _lastFetchDay;
        doc["last_attempt_epoch"] = _lastAttemptEpoch;
        doc["consecutive_failures"] = _consecutiveFailures;
        doc["active_key_idx"] = _activeKeyIdx;
        doc["last_cat_idx"] = _catRoundRobinIdx;
        doc["cat_round_robin_idx"] = _catRoundRobinIdx;
        doc["status"] = _snapshot.status;

        JsonArray usagesArr = doc.createNestedArray("key_usages");
        for (uint32_t u : _keyUsages) {
            usagesArr.add(u);
        }

        JsonArray artArr = doc.createNestedArray("articles");
        for (size_t i = 0; i < _snapshot.count && _snapshot.articles; i++) {
            JsonObject obj = artArr.createNestedObject();
            obj["title"] = _snapshot.articles[i].title;
            obj["description"] = _snapshot.articles[i].description;
            obj["content"] = _snapshot.articles[i].content;
            obj["source"] = _snapshot.articles[i].source;
            obj["category"] = _snapshot.articles[i].category;
            obj["published_epoch"] = _snapshot.articles[i].publishedEpoch;
        }
    }

    size_t written = serializeJson(doc, f);
    f.flush();
    f.close();
    bool renamedOk = false;
    if (written > 0) {
        if (sd.exists(finalPath)) {
            sd.remove(finalPath);
        }
        renamedOk = sd.rename(tmpPath, finalPath);
        if (!renamedOk) {
            sd.remove(tmpPath);
        }
    } else {
        sd.remove(tmpPath);
    }
    guard.unlock();
    if (renamedOk) {
        std::lock_guard<std::mutex> lock(_mutex);
        _hasPersistedArticles = savedWithArticles;
    }
    LOGI("GNewsService", "Persisted %d articles to SD /gnews_cache.json (epoch: %u)", (int)_snapshot.count, _snapshot.lastFetchEpoch);
}

void GNewsService::loadFromSd() {
    _loadedFromSd = true;
    SdLockGuard guard(pdMS_TO_TICKS(2000));
    if (!guard) return;
    if (!sd.exists("/gnews_cache.json")) return;

    FsFile f = sd.open("/gnews_cache.json", FILE_OPEN_READ);
    if (!f) return;

    DynamicJsonDocument doc(16384);
    DeserializationError error = deserializeJson(doc, f);
    f.close();
    guard.unlock();
    if (error) {
        LOGW("GNewsService", "Failed to parse SD cache: %s", error.c_str());
        return;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    SeqWriteGuard seqGuard(_seq);
    _snapshot.lastFetchTime = millis();
    _snapshot.lastFetchEpoch = doc["last_fetch_epoch"] | doc["last_fetch_time"] | 0;
    _lastFetchDay = doc["last_fetch_day"] | -1;
    if (_lastFetchDay == -1 && _snapshot.lastFetchEpoch > 1600000000) {
        _lastFetchDay = (int)(_snapshot.lastFetchEpoch / 86400);
    }
    _lastAttemptEpoch = doc["last_attempt_epoch"] | 0;
    _consecutiveFailures = doc["consecutive_failures"] | 0;
    _activeKeyIdx = doc["active_key_idx"] | 0;
    _catRoundRobinIdx = doc["last_cat_idx"] | doc["cat_round_robin_idx"] | 0;
    _snapshot.status = doc["status"] | 0;

    JsonArray usagesArr = doc["key_usages"].as<JsonArray>();
    _keyUsages.clear();
    for (uint32_t u : usagesArr) {
        _keyUsages.push_back(u);
    }

    JsonArray artArr = doc["articles"].as<JsonArray>();
    _snapshot.count = 0;
    _snapshot.hasData = false;
    _snapshot.fetchSuccess = false;
    _hasPersistedArticles = false;
    if (!artArr.isNull() && artArr.size() > 0 && !ensureArticleStorage()) {
        return;
    }
    bool anyHasContent = false;
    for (JsonObject obj : artArr) {
        if (_snapshot.count >= GNEWS_MAX_ARTICLES) break;
        const char* title = obj["title"] | "";
        const char* desc = obj["description"] | "";
        const char* content = obj["content"] | "";
        const char* source = obj["source"] | "News";
        const char* category = obj["category"] | "News";
        uint32_t pubEpoch = obj["published_epoch"] | 0;

        if (strlen(title) == 0) continue;

        GNewsArticle& a = _snapshot.articles[_snapshot.count++];
        strncpy(a.title, title, sizeof(a.title) - 1);
        a.title[sizeof(a.title) - 1] = '\0';
        strncpy(a.description, desc, sizeof(a.description) - 1);
        a.description[sizeof(a.description) - 1] = '\0';
        strncpy(a.content, content, sizeof(a.content) - 1);
        a.content[sizeof(a.content) - 1] = '\0';
        if (strlen(a.content) > 0) {
            anyHasContent = true;
        }
        strncpy(a.source, source, sizeof(a.source) - 1);
        a.source[sizeof(a.source) - 1] = '\0';
        strncpy(a.category, category, sizeof(a.category) - 1);
        a.category[sizeof(a.category) - 1] = '\0';
        a.publishedEpoch = pubEpoch;
        a.badgeColor = getCategoryColor(category);
    }

    if (_snapshot.count > 0) {
        _snapshot.hasData = true;
        _snapshot.fetchSuccess = true;
        _hasPersistedArticles = true;
        if (!anyHasContent) {
            // Legacy cache without content field: expire fetch timestamp so next fetch populates content
            _snapshot.lastFetchEpoch = 0;
            _snapshot.lastFetchTime = 0;
        }
        LOGI("GNewsService", "Restored %d articles from SD /gnews_cache.json", (int)_snapshot.count);
    } else if (_snapshot.status != 3) {
        // Never trap a freshly rebooted board on stale pre-reboot NETWORK_ERROR backoff when
        // there are zero cached articles (daily quota / 429 lockout status==3 is still preserved).
        _lastAttemptEpoch = 0;
        _consecutiveFailures = 0;
        _snapshot.status = 5; // LOADING
    }
}

String GNewsService::getQuotaStatusString() const {
    std::lock_guard<std::mutex> lock(_mutex);
    if (_apiKeys.empty()) return "No API keys configured";
    String res = "";
    int budget = _lastRequestsPerDay > 0 ? _lastRequestsPerDay : 10;
    for (size_t i = 0; i < _apiKeys.size(); i++) {
        if (i > 0) res += " | ";
        uint32_t used = (i < _keyUsages.size()) ? _keyUsages[i] : 0;
        String keySuffix = _apiKeys[i].length() > 4 ? _apiKeys[i].substring(_apiKeys[i].length() - 4) : "****";
        res += "Key " + String(i + 1) + " (.." + keySuffix + "): " + String(used) + "/" + String(budget) + " reqs";
        if (i == _activeKeyIdx) {
            res += " [Active]";
        }
    }
    return res;
}

static void copyField(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = '\0';
}

static uint32_t computeGNewsIntervalSec(int cacheTtlMin, int effReqPerDay) {
    const uint32_t fromBudget = 86400UL / (uint32_t)effReqPerDay;
    const uint32_t fromTtl = (cacheTtlMin > 0) ? ((uint32_t)cacheTtlMin * 60UL) : 1800UL;
    return std::max(fromBudget, fromTtl);
}

static bool isGNewsFailureBackoffActive(uint32_t now, time_t epochTime, bool ntpValid,
                                        uint32_t lastAttemptTime, uint32_t lastAttemptEpoch,
                                        uint32_t consecutiveFailures, bool hasData) {
    if (lastAttemptTime == 0 && lastAttemptEpoch <= 1600000000) return false;
    if (consecutiveFailures == 0 && hasData) return false;
    uint32_t backoffSec = 300;
    if (consecutiveFailures > 1) {
        backoffSec = std::min((uint32_t)300 * consecutiveFailures, (uint32_t)1800);
    }
    if (ntpValid && lastAttemptEpoch > 1600000000) {
        if ((uint32_t)epochTime >= lastAttemptEpoch) {
            return (((uint32_t)epochTime - lastAttemptEpoch) < backoffSec);
        }
    }
    return (lastAttemptTime != 0) && ((now - lastAttemptTime) < (backoffSec * 1000UL));
}

static bool isGNewsIntervalElapsed(uint32_t now, time_t epochTime, bool ntpValid,
                                   uint32_t lastFetchTime, uint32_t lastFetchEpoch,
                                   uint32_t intervalSec) {
    if (ntpValid && lastFetchEpoch > 1600000000 && (uint32_t)epochTime >= lastFetchEpoch) {
        return (((uint32_t)epochTime - lastFetchEpoch) >= intervalSec);
    }
    return ((now - lastFetchTime) >= (intervalSec * 1000UL));
}

bool GNewsService::needsFetchNow(const String& apiKey, int cacheTtlMin, int requestsPerDay, bool forceRefresh) const {
    if (apiKey.length() == 0) return false;
    if (!_loadedFromSd) return true;

    const uint32_t now = millis();
    time_t epochTime = 0;
    time(&epochTime);
    const bool ntpValid = (epochTime > 1600000000);
    const int curUtcDay = ntpValid ? (int)(epochTime / 86400) : (int)(now / 86400000UL);

    std::lock_guard<std::mutex> lock(_mutex);
    const int effReqPerDay = (requestsPerDay > 0) ? std::min(requestsPerDay, 100) : 10;
    const uint32_t intervalSec = computeGNewsIntervalSec(cacheTtlMin, effReqPerDay);
    const bool midnightRolled = (ntpValid || _lastFetchDay < 18000) && (_lastFetchDay != -1 && curUtcDay > _lastFetchDay);

    if (!forceRefresh && !midnightRolled && _snapshot.status == 3) {
        return false;
    }

    if (!midnightRolled && !_keyUsages.empty()) {
        size_t configuredKeys = 1;
        for (size_t i = 0; i < apiKey.length(); ++i) {
            if (apiKey[i] == ',') configuredKeys++;
        }
        if (_keyUsages.size() >= configuredKeys) {
            bool anyAvailable = false;
            for (size_t i = 0; i < configuredKeys; ++i) {
                if (_keyUsages[i] < (uint32_t)effReqPerDay) {
                    anyAvailable = true;
                    break;
                }
            }
            if (!anyAvailable) return false;
        }
    }

    if (!forceRefresh && !midnightRolled &&
        isGNewsFailureBackoffActive(now, epochTime, ntpValid, _lastAttemptTime, _lastAttemptEpoch,
                                    _consecutiveFailures, _snapshot.hasData)) {
        return false;
    }

    const bool hasCachedArticles =
        (_snapshot.hasData && _snapshot.articles != nullptr && _snapshot.count > 0) ||
        _hasPersistedArticles;
    if (forceRefresh || !hasCachedArticles) {
        return true;
    }
    return isGNewsIntervalElapsed(now, epochTime, ntpValid, _snapshot.lastFetchTime, _snapshot.lastFetchEpoch, intervalSec);
}

bool GNewsService::parseGNewsJson(Stream& stream, const char* defaultCategory) {
    const size_t primaryCap = psramFound() ? 16384U : 12288U;
    DynamicJsonDocument doc(primaryCap);
    if (doc.capacity() == 0U) {
        LOGE("GNewsService", "JSON doc alloc failed (%u B)", (unsigned)primaryCap);
        return false;
    }
    StaticJsonDocument<256> filter;
    filter["articles"][0]["title"] = true;
    filter["articles"][0]["description"] = true;
    filter["articles"][0]["content"] = true;
    filter["articles"][0]["source"]["name"] = true;
    DeserializationError error = deserializeJson(doc, stream, DeserializationOption::Filter(filter));
    if (error) {
        LOGE("GNewsService", "JSON deserialize error: %s", error.c_str());
        return false;
    }

    JsonArray articles = doc["articles"].as<JsonArray>();
    if (articles.isNull() || articles.size() == 0) {
        LOGW("GNewsService", "No articles returned in JSON payload");
        return false;
    }

    const char* defCat = (defaultCategory && strlen(defaultCategory) > 0) ? defaultCategory : "News";
    uint16_t catColor = getCategoryColor(defCat);

    std::vector<GNewsArticle> incoming;
    incoming.reserve(GNEWS_MAX_ARTICLES);
    for (JsonObject obj : articles) {
        if (incoming.size() >= GNEWS_MAX_ARTICLES) break;
        const char* rawTitle = obj["title"] | "";
        if (!rawTitle || rawTitle[0] == '\0') continue;

        String cleanTitle = cleanNewsText(rawTitle);
        if (cleanTitle.length() == 0) continue;

        incoming.emplace_back();
        GNewsArticle& art = incoming.back();
        memset(&art, 0, sizeof(art));
        copyField(art.title, sizeof(art.title), cleanTitle.c_str());

        String cleanDesc = cleanNewsText(obj["description"] | "");
        stripTruncationMarker(cleanDesc);
        copyField(art.description, sizeof(art.description), cleanDesc.c_str());

        String cleanContent = cleanNewsText(obj["content"] | "");
        stripTruncationMarker(cleanContent);
        copyField(art.content, sizeof(art.content), cleanContent.c_str());

        String cleanSource = cleanNewsText(obj["source"]["name"] | "News");
        copyField(art.source, sizeof(art.source), cleanSource.c_str());
        copyField(art.category, sizeof(art.category), defCat);

        art.publishedEpoch = 0;
        art.badgeColor = catColor;
    }

    if (incoming.empty()) return false;

    // Release 12-16 KB JSON document before locking snapshot & allocating article storage
    doc.clear();

    std::lock_guard<std::mutex> lock(_mutex);
    SeqWriteGuard seqGuard(_seq);

    // Append non-duplicate existing snapshot articles in-place (zero extra 8.5 KB merged vector)
    for (size_t i = 0; i < _snapshot.count && _snapshot.articles && incoming.size() < GNEWS_MAX_ARTICLES; i++) {
        bool dup = false;
        for (const auto& inc : incoming) {
            if (strcmp(inc.title, _snapshot.articles[i].title) == 0) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            incoming.push_back(_snapshot.articles[i]);
        }
    }

    if (!ensureArticleStorage()) {
        _snapshot.count = 0;
        _snapshot.hasData = false;
        return false;
    }

    _snapshot.count = min((size_t)GNEWS_MAX_ARTICLES, incoming.size());
    for (size_t i = 0; i < _snapshot.count; i++) {
        _snapshot.articles[i] = incoming[i];
    }

    _snapshot.hasData = (_snapshot.count > 0);
    _snapshot.fetchSuccess = true;
    _snapshot.lastFetchTime = millis();
    time_t curEp = 0;
    time(&curEp);
    _snapshot.lastFetchEpoch = (curEp > 1600000000) ? (uint32_t)curEp : 0;
    _snapshot.status = 0;
    return true;
}

void GNewsService::fetchNews(const String& apiKey, const String& category, const String& keywords,
                            const String& lang, const String& country, int maxArticles, int cacheTtlMin,
                            int requestsPerDay, bool forceRefresh) {
    if (!_loadedFromSd) {
        loadFromSd();
    }

    uint32_t now = millis();
    time_t epochTime = 0;
    time(&epochTime);
    const bool ntpValid = (epochTime > 1600000000);
    int curUtcDay = ntpValid ? (int)(epochTime / 86400) : (int)(now / 86400000UL);

    bool needMidnightSave = false;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        SeqWriteGuard seqGuard(_seq);
        _lastRequestsPerDay = (requestsPerDay > 0) ? std::min(requestsPerDay, 100) : 10;
        const uint32_t intervalSec = computeGNewsIntervalSec(cacheTtlMin, _lastRequestsPerDay);

        if (_lastApiKey != apiKey) {
            _lastApiKey = apiKey;
            _consecutiveFailures = 0;
            if (_snapshot.status == 1 || _snapshot.status == 2 || _snapshot.status == 3) {
                _snapshot.status = 0;
            }
        }

        splitCsvTokens(apiKey, _apiKeys);
        while (_keyUsages.size() < _apiKeys.size()) {
            _keyUsages.push_back(0);
        }

        if (_apiKeys.empty()) {
            _snapshot.status = 1; // EMPTY_KEY
            LOGW("GNewsService", "No API key configured.");
            return;
        }

        if (ntpValid || _lastFetchDay < 18000) {
            if (_lastFetchDay != -1 && curUtcDay > _lastFetchDay) {
                LOGI("GNewsService", "UTC Midnight reached (day %d -> %d). Resetting quota.", _lastFetchDay, curUtcDay);
                for (size_t i = 0; i < _keyUsages.size(); i++) {
                    _keyUsages[i] = 0;
                }
                _consecutiveFailures = 0;
                if (_snapshot.status == 3) _snapshot.status = 0;
                needMidnightSave = true;
            }
            if (curUtcDay > _lastFetchDay || _lastFetchDay == -1) {
                _lastFetchDay = curUtcDay;
            }
        }

        bool hasAvailableKey = false;
        for (size_t i = 0; i < _apiKeys.size(); i++) {
            if (_keyUsages[i] < (uint32_t)_lastRequestsPerDay) {
                hasAvailableKey = true;
                break;
            }
        }
        if (!hasAvailableKey) {
            _snapshot.status = 3; // RATE_LIMITED / QUOTA_EXHAUSTED
            return;
        }

        if (_snapshot.status == 3 && !forceRefresh) {
            return;
        }

        if (!forceRefresh &&
            isGNewsFailureBackoffActive(now, epochTime, ntpValid, _lastAttemptTime, _lastAttemptEpoch,
                                        _consecutiveFailures, _snapshot.hasData)) {
            return;
        }

        if (!forceRefresh && _snapshot.hasData && _snapshot.articles != nullptr &&
            !isGNewsIntervalElapsed(now, epochTime, ntpValid, _snapshot.lastFetchTime, _snapshot.lastFetchEpoch, intervalSec)) {
            return;
        }

        if (WiFi.status() != WL_CONNECTED) {
            _snapshot.status = 4; // NETWORK_ERROR
            return;
        }

        if (!_snapshot.hasData) {
            _snapshot.status = 5; // LOADING
        }

        // Record attempt timestamp immediately to enforce backoff if network or parsing fails
        _lastAttemptTime = now;
        _lastAttemptEpoch = (epochTime > 1600000000) ? (uint32_t)epochTime : 0;
    }

    if (needMidnightSave) {
        saveToSd();
    }

    String reqLang = lang;
    if (reqLang.length() == 0 || reqLang == "auto" || reqLang == "system") {
        reqLang = String(I18n::getLangCode(I18n::getLang()));
        if (reqLang.length() == 0) reqLang = "fr";
    }

    // Split category list if comma-separated
    std::vector<String> cats;
    if (keywords.length() == 0 && category.length() > 0) {
        splitCsvTokens(category, cats);
    }
    if (cats.empty()) {
        cats.push_back(category.length() > 0 ? category : "general");
    }

    String targetCat = cats[_catRoundRobinIdx % cats.size()];
    _catRoundRobinIdx = (_catRoundRobinIdx + 1) % cats.size();

    size_t numKeys = 0;
    size_t startKeyIdx = 0;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        numKeys = _apiKeys.size();
        startKeyIdx = numKeys > 0 ? (_activeKeyIdx % numKeys) : 0;
    }
    bool querySucceeded = false;

    {
        net::SecureHttpOptions options;
        options.requestTimeoutMs = 4500;
        options.handshakeTimeoutSec = 4;
        options.keepAlive = false;
        options.useHttp10 = true; // Disable Transfer-Encoding: chunked for direct filtered Stream parsing
        options.ownerId = net::OWNER_GNEWS;
        auto session = net::SecureHttpClient::session("gnews.io", 443, options);

        for (size_t attempt = 0; attempt < numKeys; attempt++) {
            size_t curKeyIdx = (startKeyIdx + attempt) % numKeys;
            String currentKey;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                if (_keyUsages[curKeyIdx] >= (uint32_t)_lastRequestsPerDay) {
                    LOGI("GNewsService", "Skipping key %d/%d (quota exhausted: %u/%d)",
                         (int)curKeyIdx + 1, (int)_apiKeys.size(), _keyUsages[curKeyIdx], _lastRequestsPerDay);
                    continue;
                }
                currentKey = _apiKeys[curKeyIdx];
                LOGI("GNewsService", "Fetching live news with key %d/%d (usage %u/%d) for '%s'",
                     (int)curKeyIdx + 1, (int)_apiKeys.size(), _keyUsages[curKeyIdx] + 1, _lastRequestsPerDay, targetCat.c_str());
                _keyUsages[curKeyIdx]++;
            }

            String path = "/api/v4/";
            if (keywords.length() > 0) {
                path += "search?q=" + keywords;
            } else {
                path += "top-headlines?category=" + targetCat;
            }
            path += "&lang=" + reqLang;
            if (country.length() > 0 && country != "auto") {
                path += "&country=" + country;
            }
            int count = (maxArticles >= 1 && maxArticles <= 10) ? maxArticles : 5;
            path += "&max=" + String(count);
            path += "&apikey=" + currentKey;

            auto response = session.get(path);
            int httpCode = response.statusCode();

            if (response.ok()) {
                if (parseGNewsJson(response.stream(), targetCat.c_str())) {
                    {
                        std::lock_guard<std::mutex> lock(_mutex);
                        SeqWriteGuard seqGuard(_seq);
                        _activeKeyIdx = curKeyIdx;
                        _snapshot.status = 0; // OK
                        _snapshot.lastFetchTime = millis();
                        _snapshot.lastFetchEpoch = (epochTime > 1600000000) ? (uint32_t)epochTime : 0;
                        _consecutiveFailures = 0;
                    }
                    querySucceeded = true;
                    break;
                } else {
                    std::lock_guard<std::mutex> lock(_mutex);
                    _consecutiveFailures++;
                    // HTTP 200 already returned a payload: do not burn secondary API keys on local parse failure.
                    break;
                }
            } else {
                String errBody = response.body();
                errBody.toLowerCase();
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    SeqWriteGuard seqGuard(_seq);
                    _consecutiveFailures++;
                    if (httpCode == 429 || (httpCode == 403 && (errBody.indexOf("consumed") >= 0 || errBody.indexOf("quota") >= 0 || errBody.indexOf("limit") >= 0 || errBody.indexOf("plan") >= 0))) {
                        LOGW("GNewsService", "Key %d/%d rate limited / daily quota reached (HTTP %d). Locking out until midnight UTC.", (int)curKeyIdx + 1, (int)_apiKeys.size(), httpCode);
                        _keyUsages[curKeyIdx] = _lastRequestsPerDay; // Mark key as fully consumed
                        _snapshot.status = 3; // RATE_LIMITED
                    } else if (httpCode == 401 || errBody.indexOf("invalid") >= 0 || errBody.indexOf("forbidden") >= 0) {
                        LOGW("GNewsService", "Key %d/%d invalid (HTTP %d). Failing over...", (int)curKeyIdx + 1, (int)_apiKeys.size(), httpCode);
                        _snapshot.status = 2; // INVALID_KEY
                    } else {
                        LOGW("GNewsService", "HTTP GET failed with code: %d (error: %s)", httpCode, response.errorMessage());
                        _snapshot.status = 4; // NETWORK_ERROR
                    }
                }
            }
        }
    }
    esp_task_wdt_reset();

    if (!querySucceeded) {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_consecutiveFailures == 0) _consecutiveFailures = 1;
    }
    // Persist updated articles or quota/failure state after TLS session teardown (~35 KB DRAM freed)
    saveToSd();
}
