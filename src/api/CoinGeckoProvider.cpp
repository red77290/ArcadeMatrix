#include "CoinGeckoProvider.h"
#if defined(ARDUINO)
#include "../core/Logger.h"
#include "../core/NetworkBudget.h"
#include "../core/net/SecureHttpClient.h"
#endif

namespace {

String normalizeUpper(const String& raw) {
    String out = raw;
    out.trim();
    out.toUpperCase();
    return out;
}

String normalizeLower(const String& raw) {
    String out = raw;
    out.trim();
    out.toLowerCase();
    return out;
}

void populateCoinObjectFilter(StaticJsonDocument<256>& filter) {
    filter["symbol"] = true;
    filter["current_price"] = true;
    filter["price_change_percentage_24h"] = true;
    filter["image"] = true;
    filter["id"] = true;
    filter["market_cap_rank"] = true;
}

bool isJsonWs(int c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

enum MarketsParseMode {
    MODE_BY_SYMBOL = 0,
    MODE_BY_IDS = 1,
    MODE_FIND_ID = 2
};

struct MarketsStreamSink {
    MarketsParseMode mode;
    CoinGeckoProvider* provider;
    std::map<String, CryptoQuote>* outQuotes;
    const std::map<String, String>* idToRequestedKey;
    String targetSym;
    String firstId;
    String matchedId;
    bool anyValid;

    MarketsStreamSink()
        : mode(MODE_BY_SYMBOL),
          provider(nullptr),
          outQuotes(nullptr),
          idToRequestedKey(nullptr),
          anyValid(false) {}

    void onCoin(JsonObject coin) {
        if (mode == MODE_FIND_ID) {
            if (!matchedId.isEmpty()) return; // Keep draining to ']' so keep-alive TCP pipe stays clean
            String id = normalizeLower(String(coin["id"] | ""));
            if (id.isEmpty()) return;
            if (firstId.isEmpty()) firstId = id;
            String sym = normalizeUpper(String(coin["symbol"] | ""));
            if (!targetSym.isEmpty() && sym == targetSym) {
                matchedId = id;
            }
            return;
        }

        String id = normalizeLower(String(coin["id"] | ""));
        String sym = normalizeUpper(String(coin["symbol"] | ""));

        CryptoQuote q;
        q.price = coin["current_price"] | 0.0f;
        q.change24h = coin["price_change_percentage_24h"] | 0.0f;
        q.imageUrl = String(coin["image"] | "");
        q.marketCapRank = coin["market_cap_rank"] | 0U;
        q.valid = (q.price > 0.0f);
        if (!q.valid) return;

        if (mode == MODE_BY_SYMBOL) {
            if (sym.isEmpty()) return;
            // CoinGecko returns coins sorted by market_cap_desc; never let a lower-cap
            // duplicate symbol overwrite the top-ranked coin.
            if (outQuotes->find(sym) == outQuotes->end()) {
                (*outQuotes)[sym] = q;
                if (!id.isEmpty() && provider) {
                    provider->cacheSymbolId(sym, id);
                }
            }
            anyValid = true;
            return;
        }

        // MODE_BY_IDS
        if (id.isEmpty()) return;
        String targetKey;
        if (idToRequestedKey) {
            std::map<String, String>::const_iterator reqIt = idToRequestedKey->find(id);
            targetKey = (reqIt != idToRequestedKey->end()) ? reqIt->second : normalizeUpper(id);
        } else {
            targetKey = normalizeUpper(id);
        }
        if (!targetKey.isEmpty() && outQuotes->find(targetKey) == outQuotes->end()) {
            (*outQuotes)[targetKey] = q;
            if (provider) provider->cacheSymbolId(targetKey, id);
            anyValid = true;
        }
        if (!sym.isEmpty() && provider) {
            provider->cacheSymbolId(sym, id);
        }
    }
};

#if defined(ARDUINO)
int readNextNonWs(Stream& stream) {
    char c = 0;
    while (stream.readBytes(&c, 1) == 1) {
        if (!isJsonWs(static_cast<unsigned char>(c))) {
            return static_cast<unsigned char>(c);
        }
    }
    return -1;
}

net::SecureHttpOptions makeCoinGeckoOptions(uint16_t ownerId) {
    net::SecureHttpOptions options;
    options.ownerId = ownerId;
    options.requestTimeoutMs = 4500;
    options.handshakeTimeoutSec = 6;
    // Force HTTP/1.0 so Cloudflare never wraps /coins/markets or /market_chart in
    // Transfer-Encoding: chunked while we stream-parse directly from res.stream().
    options.useHttp10 = true;
    options.keepAlive = false;
    return options;
}

// Streams a CoinGecko /coins/markets JSON array one coin object at a time directly from Stream&
// (reusing the firmware's existing ArduinoJson Stream deserializer with zero template bloat and
// zero DynamicJsonDocument heap allocation during TLS).
bool streamMarketsFromStream(Stream& stream, MarketsStreamSink& sink) {
    if (readNextNonWs(stream) != '[') return false;

    StaticJsonDocument<256> filter;
    populateCoinObjectFilter(filter);
    StaticJsonDocument<768> coinDoc;

    for (;;) {
        coinDoc.clear();
        if (deserializeJson(coinDoc, stream, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
            break;
        }
        JsonObject coin = coinDoc.as<JsonObject>();
        if (!coin.isNull()) {
            sink.onCoin(coin);
        }
        if (readNextNonWs(stream) != ',') break;
    }

    return sink.anyValid;
}
#endif

// Streams a CoinGecko /coins/markets JSON array string one balanced {...} coin object at a time
// using ArduinoJson's existing const char* filtered deserializer.
bool streamMarketsFromString(const String& payload, MarketsStreamSink& sink) {
    const char* s = payload.c_str();
    const size_t n = payload.length();
    size_t pos = 0U;
    while (pos < n && isJsonWs(static_cast<unsigned char>(s[pos]))) ++pos;
    if (pos >= n || s[pos] != '[') return false;
    ++pos;

    StaticJsonDocument<256> filter;
    populateCoinObjectFilter(filter);
    StaticJsonDocument<768> coinDoc;

    bool expectComma = false;
    while (pos < n) {
        while (pos < n && isJsonWs(static_cast<unsigned char>(s[pos]))) ++pos;
        if (pos >= n || s[pos] == ']') break;
        if (expectComma) {
            if (s[pos] != ',') break;
            ++pos;
            while (pos < n && isJsonWs(static_cast<unsigned char>(s[pos]))) ++pos;
            if (pos >= n || s[pos] == ']') break;
        }
        if (s[pos] != '{') break;

        size_t start = pos;
        int depth = 0;
        bool inStr = false;
        bool esc = false;
        while (pos < n) {
            char ch = s[pos++];
            if (inStr) {
                if (esc) {
                    esc = false;
                } else if (ch == '\\') {
                    esc = true;
                } else if (ch == '"') {
                    inStr = false;
                }
            } else if (ch == '"') {
                inStr = true;
            } else if (ch == '{') {
                ++depth;
            } else if (ch == '}') {
                if (--depth == 0) break;
            }
        }
        if (depth != 0) break;

        coinDoc.clear();
        if (deserializeJson(coinDoc, s + start, DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
            break;
        }
        JsonObject coin = coinDoc.as<JsonObject>();
        if (!coin.isNull()) {
            sink.onCoin(coin);
        }
        expectComma = true;
    }

    return sink.anyValid;
}

bool extractSimplePriceDoc(JsonDocument& doc,
                           const String& coinId,
                           const String& vsCurrency,
                           float& outPrice,
                           float& outChange) {
    String normId = normalizeLower(coinId);
    String cur = normalizeLower(vsCurrency);
    if (cur.isEmpty()) cur = "usd";

    if (!doc.containsKey(normId.c_str())) return false;
    JsonObject item = doc[normId.c_str()];
    if (item.isNull()) return false;

    String changeKey = cur + "_24h_change";
    outPrice = item[cur.c_str()] | (item["usd"] | 0.0f);
    outChange = item[changeKey.c_str()] | (item["usd_24h_change"] | 0.0f);
    return (outPrice > 0.0f);
}

bool extractPrimarySingleDoc(JsonDocument& doc,
                             float& outPrice,
                             float& outChange,
                             String& outImageUrl,
                             String* outId,
                             CoinGeckoProvider& provider) {
    if (!doc.is<JsonArray>() || doc.size() == 0) return false;
    JsonObject coin = doc[0];
    if (coin.isNull()) return false;

    outPrice = coin["current_price"] | 0.0f;
    outChange = coin["price_change_percentage_24h"] | 0.0f;
    outImageUrl = String(coin["image"] | "");
    String id = normalizeLower(String(coin["id"] | ""));
    String sym = normalizeUpper(String(coin["symbol"] | ""));
    if (outId && !id.isEmpty()) {
        *outId = id;
    }
    if (outPrice > 0.0f && !sym.isEmpty() && !id.isEmpty()) {
        provider.cacheSymbolId(sym, id);
    }
    return (outPrice > 0.0f);
}

#if defined(ARDUINO)
bool fetchIdsOnSession(CoinGeckoProvider& provider,
                       net::SecureHttpSession& session,
                       const String& vsCur,
                       const std::vector<String>& symbols,
                       std::map<String, CryptoQuote>& outQuotes,
                       bool& rateLimited) {
    std::map<String, String> idToRequestedKey;
    String joinedIds = "";
    for (size_t i = 0; i < symbols.size(); ++i) {
        String sym = normalizeUpper(symbols[i]);
        if (sym.isEmpty()) continue;
        std::map<String, CryptoQuote>::const_iterator existing = outQuotes.find(sym);
        if (existing != outQuotes.end() && existing->second.valid) continue;

        String candidateId = provider.resolveCachedId(sym);
        if (candidateId.isEmpty()) {
            candidateId = normalizeLower(sym);
        }
        if (candidateId.isEmpty()) continue;
        if (idToRequestedKey.find(candidateId) == idToRequestedKey.end()) {
            idToRequestedKey[candidateId] = sym;
            if (!joinedIds.isEmpty()) joinedIds += ",";
            joinedIds += candidateId;
        }
    }
    if (joinedIds.isEmpty()) return false;

    String idsPath = "/api/v3/coins/markets?vs_currency=" + vsCur + "&ids=" + joinedIds;
    auto resIds = session.get(idsPath);
    bool found = false;
    if (resIds.statusCode() == 429) {
        rateLimited = true;
        LOGW("CoinGecko", "Rate limited (HTTP 429) on ids markets query");
    } else if (resIds.ok() && provider.parsePrimaryBatchByIds(resIds.stream(), idToRequestedKey, outQuotes)) {
        found = true;
    }
    resIds.consume();
    return found;
}
#endif

bool downsamplePrices(const float* rawPrices,
                      size_t n,
                      Timeframe tf,
                      float* outPoints,
                      size_t maxPoints,
                      size_t& outCount,
                      float& outMin,
                      float& outMax) {
    if (n == 0 || !outPoints || maxPoints == 0) return false;

    outCount = 0;
    outMin = 1e9f;
    outMax = -1e9f;

    size_t startIdx = 0;
    size_t endIdx = n;
    if (tf == Timeframe::Hourly && n > 12) {
        startIdx = n - 12;
    }

    size_t range = endIdx - startIdx;
    size_t step = (range > maxPoints) ? (range / maxPoints) : 1;
    if (step == 0) step = 1;

    for (size_t i = startIdx; i < endIdx && outCount < maxPoints; i += step) {
        float val = rawPrices[i];
        outPoints[outCount++] = val;
        if (val < outMin) outMin = val;
        if (val > outMax) outMax = val;
    }

    return (outCount > 0 && outMin <= outMax);
}

} // namespace

String CoinGeckoProvider::resolveCachedId(const String& symbol) const {
    String upper = normalizeUpper(symbol);
    if (upper.isEmpty()) return "";
    std::map<String, String>::const_iterator it = m_symbolToId.find(upper);
    return (it != m_symbolToId.end()) ? it->second : "";
}

void CoinGeckoProvider::cacheSymbolId(const String& symbol, const String& coinId) {
    String upper = normalizeUpper(symbol);
    String lowerId = normalizeLower(coinId);
    if (upper.isEmpty() || lowerId.isEmpty()) return;

    std::map<String, String>::iterator existing = m_symbolToId.find(upper);
    if (existing != m_symbolToId.end()) {
        existing->second = lowerId;
        return;
    }

    if (m_symbolToId.size() >= MAX_SYMBOL_ID_CACHE && !m_symbolToId.empty()) {
        m_symbolToId.erase(m_symbolToId.begin());
    }
    m_symbolToId[upper] = lowerId;
}

void CoinGeckoProvider::clearIdCache() {
    m_symbolToId.clear();
}

bool CoinGeckoProvider::fetchQuote(const String& symbol, float& outPrice, float& outChange, String& outImageUrl) {
    String upperSymbol = normalizeUpper(symbol);
    if (upperSymbol.isEmpty()) return false;
    std::vector<String> single;
    single.push_back(upperSymbol);
    std::map<String, CryptoQuote> quotes;
    if (fetchQuotes(single, quotes)) {
        std::map<String, CryptoQuote>::const_iterator it = quotes.find(upperSymbol);
        if (it != quotes.end() && it->second.valid) {
            outPrice = it->second.price;
            outChange = it->second.change24h;
            outImageUrl = it->second.imageUrl;
            return true;
        }
    }
    return false;
}

bool CoinGeckoProvider::fetchQuotes(const std::vector<String>& symbols, std::map<String, CryptoQuote>& outQuotes) {
#if defined(ARDUINO)
    return fetchQuotes(symbols, outQuotes, net::OWNER_ANY, true);
#else
    (void)symbols;
    (void)outQuotes;
    return false;
#endif
}

bool CoinGeckoProvider::fetchQuotes(const std::vector<String>& symbols,
                                    std::map<String, CryptoQuote>& outQuotes,
                                    uint16_t ownerId,
                                    bool allowIdFallback) {
#if !defined(ARDUINO)
    (void)symbols;
    (void)outQuotes;
    (void)ownerId;
    (void)allowIdFallback;
    return false;
#else
    if (symbols.empty()) return false;

    String vsCur = normalizeLower(m_currency);
    if (vsCur.isEmpty()) vsCur = "usd";

    std::vector<String> uniqueUpper;
    String joinedSymbols = "";
    for (size_t i = 0; i < symbols.size(); ++i) {
        String upper = normalizeUpper(symbols[i]);
        if (upper.isEmpty()) continue;
        bool duplicate = false;
        for (size_t j = 0; j < uniqueUpper.size(); ++j) {
            if (uniqueUpper[j] == upper) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        uniqueUpper.push_back(upper);

        String lower = upper;
        lower.toLowerCase();
        if (!joinedSymbols.isEmpty()) joinedSymbols += ",";
        joinedSymbols += lower;
    }
    if (joinedSymbols.isEmpty()) return false;

    net::SecureHttpSession session("api.coingecko.com", 443, makeCoinGeckoOptions(ownerId));

    bool anyFound = false;
    bool rateLimited = false;

    // Pass 1: Single batch query by ticker symbols (/coins/markets?symbols=...)
    // Automatically discovers and caches symbol -> CoinGecko ID for all matched coins.
    {
        String path = "/api/v3/coins/markets?vs_currency=" + vsCur + "&symbols=" + joinedSymbols;
        auto res = session.get(path);
        if (res.statusCode() == 429) {
            rateLimited = true;
            LOGW("CoinGecko", "Rate limited (HTTP 429) on batch markets query");
        } else if (res.ok() && parsePrimaryBatch(res.stream(), outQuotes)) {
            anyFound = !outQuotes.empty();
        }
        res.consume();
    }

    if (rateLimited || !allowIdFallback) return anyFound;

    // Pass 2: Query any entries missed by Pass 1 as CoinGecko IDs
    // (resolves direct CoinGecko IDs such as "zelcash", "ergo", "nano" with icons and market_cap_rank).
    if (fetchIdsOnSession(*this, session, vsCur, uniqueUpper, outQuotes, rateLimited)) {
        anyFound = true;
    }

    return anyFound;
#endif
}

bool CoinGeckoProvider::fetchQuotesByIds(const std::vector<String>& symbols,
                                         std::map<String, CryptoQuote>& outQuotes,
                                         uint16_t ownerId) {
#if !defined(ARDUINO)
    (void)symbols;
    (void)outQuotes;
    (void)ownerId;
    return false;
#else
    if (symbols.empty()) return false;

    String vsCur = normalizeLower(m_currency);
    if (vsCur.isEmpty()) vsCur = "usd";

    net::SecureHttpSession session("api.coingecko.com", 443, makeCoinGeckoOptions(ownerId));

    bool rateLimited = false;
    return fetchIdsOnSession(*this, session, vsCur, symbols, outQuotes, rateLimited);
#endif
}

#if defined(ARDUINO)
bool CoinGeckoProvider::parsePrimaryBatch(Stream& stream, std::map<String, CryptoQuote>& outQuotes) {
    MarketsStreamSink sink;
    sink.mode = MODE_BY_SYMBOL;
    sink.provider = this;
    sink.outQuotes = &outQuotes;
    return streamMarketsFromStream(stream, sink);
}

bool CoinGeckoProvider::parsePrimaryBatchByIds(Stream& stream,
                                               const std::map<String, String>& idToRequestedKey,
                                               std::map<String, CryptoQuote>& outQuotes) {
    MarketsStreamSink sink;
    sink.mode = MODE_BY_IDS;
    sink.provider = this;
    sink.outQuotes = &outQuotes;
    sink.idToRequestedKey = &idToRequestedKey;
    return streamMarketsFromStream(stream, sink);
}

String CoinGeckoProvider::parseCoinIdFromMarkets(Stream& stream, const String& symbol) {
    MarketsStreamSink sink;
    sink.mode = MODE_FIND_ID;
    sink.targetSym = normalizeUpper(symbol);
    streamMarketsFromStream(stream, sink);
    return !sink.matchedId.isEmpty() ? sink.matchedId : sink.firstId;
}

bool CoinGeckoProvider::parsePrimary(Stream& stream, float& outPrice, float& outChange, String& outImageUrl, String* outId) {
    DynamicJsonDocument doc(2048);
    DeserializationError err = deserializeJson(doc, stream);
    if (!err) {
        return extractPrimarySingleDoc(doc, outPrice, outChange, outImageUrl, outId, *this);
    }
    return false;
}

bool CoinGeckoProvider::parseSimple(Stream& stream, const String& coinId, float& outPrice, float& outChange) {
    return parseSimple(stream, coinId, "usd", outPrice, outChange);
}

bool CoinGeckoProvider::parseSimple(Stream& stream, const String& coinId, const String& vsCurrency, float& outPrice, float& outChange) {
    DynamicJsonDocument doc(1024);
    DeserializationError err = deserializeJson(doc, stream);
    if (!err) {
        return extractSimplePriceDoc(doc, coinId, vsCurrency, outPrice, outChange);
    }
    return false;
}
#endif

bool CoinGeckoProvider::parsePrimaryBatch(const String& payload, std::map<String, CryptoQuote>& outQuotes) {
    MarketsStreamSink sink;
    sink.mode = MODE_BY_SYMBOL;
    sink.provider = this;
    sink.outQuotes = &outQuotes;
    return streamMarketsFromString(payload, sink);
}

bool CoinGeckoProvider::parsePrimaryBatchByIds(const String& payload,
                                               const std::map<String, String>& idToRequestedKey,
                                               std::map<String, CryptoQuote>& outQuotes) {
    MarketsStreamSink sink;
    sink.mode = MODE_BY_IDS;
    sink.provider = this;
    sink.outQuotes = &outQuotes;
    sink.idToRequestedKey = &idToRequestedKey;
    return streamMarketsFromString(payload, sink);
}

String CoinGeckoProvider::parseCoinIdFromMarkets(const String& payload, const String& symbol) {
    MarketsStreamSink sink;
    sink.mode = MODE_FIND_ID;
    sink.targetSym = normalizeUpper(symbol);
    streamMarketsFromString(payload, sink);
    return !sink.matchedId.isEmpty() ? sink.matchedId : sink.firstId;
}

bool CoinGeckoProvider::parsePrimary(const String& payload, float& outPrice, float& outChange, String& outImageUrl, String* outId) {
    DynamicJsonDocument doc(2048);
    DeserializationError err = deserializeJson(doc, payload.c_str());
    if (!err) {
        return extractPrimarySingleDoc(doc, outPrice, outChange, outImageUrl, outId, *this);
    }
    return false;
}

bool CoinGeckoProvider::parseSimple(const String& payload, const String& coinId, float& outPrice, float& outChange) {
    return parseSimple(payload, coinId, "usd", outPrice, outChange);
}

bool CoinGeckoProvider::parseSimple(const String& payload, const String& coinId, const String& vsCurrency, float& outPrice, float& outChange) {
    DynamicJsonDocument doc(1024);
    DeserializationError err = deserializeJson(doc, payload.c_str());
    if (!err) {
        return extractSimplePriceDoc(doc, coinId, vsCurrency, outPrice, outChange);
    }
    return false;
}

bool CoinGeckoProvider::fetchHistory(const String& symbol, Timeframe tf, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax) {
#if !defined(ARDUINO)
    (void)symbol; (void)tf; (void)outPoints; (void)maxPoints;
    (void)outCount; (void)outMin; (void)outMax;
    return false;
#else
    if (!outPoints || maxPoints == 0) return false;

    // Safety guard against memory explosion
    if (!NetworkBudget::canStartTlsSession()) {
        LOGW("CoinGecko", "Skipping market_chart for %s: safe DRAM admission threshold not met (free=%u, largest=%u)",
             symbol.c_str(), (unsigned)NetworkBudget::freeInternal(), (unsigned)NetworkBudget::largestInternalBlock());
        return false;
    }

    String upper = normalizeUpper(symbol);
    String lower = normalizeLower(symbol);
    if (upper.isEmpty()) return false;

    net::SecureHttpSession session("api.coingecko.com", 443, makeCoinGeckoOptions(net::OWNER_CRYPTO));

    // Resolve CoinGecko ID dynamically from cache; if cold (e.g. Binance->CoinGecko fallback),
    // perform a 1-shot lookup and cache the mapping before querying market_chart.
    String coinId = resolveCachedId(upper);
    if (coinId.isEmpty()) {
        String lookupPath = "/api/v3/coins/markets?vs_currency=usd&symbols=" + lower + "&per_page=1";
        auto lookupRes = session.get(lookupPath);
        const int lookupStatus = lookupRes.statusCode();
        const bool lookupOk = lookupRes.ok();
        if (lookupOk) {
            String resolved = parseCoinIdFromMarkets(lookupRes.stream(), upper);
            if (!resolved.isEmpty()) {
                coinId = resolved;
                cacheSymbolId(upper, coinId);
            }
        }
        lookupRes.consume();

        if (!lookupOk) {
            if (lookupStatus == 429) {
                LOGW("CoinGecko", "Rate limited (HTTP 429) during dynamic ID lookup for %s", upper.c_str());
            }
            return false;
        }

        // Lookup succeeded (HTTP 200) with no symbol match: fall back to raw lowercased token so
        // direct CoinGecko IDs (e.g. "zelcash", "ergo", "nano") resolve on market_chart.
        if (coinId.isEmpty()) {
            coinId = lower;
        }
    }

    const char* days = "1";
    switch (tf) {
        case Timeframe::Hourly:  days = "1";  break;
        case Timeframe::Daily:   days = "1";  break;
        case Timeframe::Weekly:  days = "7";  break;
        case Timeframe::Monthly: days = "30"; break;
    }

    String vsCur = normalizeLower(m_currency);
    if (vsCur.isEmpty()) vsCur = "usd";

    String chartPath = "/api/v3/coins/" + coinId + "/market_chart?vs_currency=" + vsCur + "&days=" + String(days);
    auto res = session.get(chartPath);
    bool ok = false;
    if (res.ok() && parseMarketChart(res.stream(), tf, outPoints, maxPoints, outCount, outMin, outMax)) {
        cacheSymbolId(upper, coinId);
        ok = true;
    }
    res.consume();
    return ok;
#endif
}

#if defined(ARDUINO)
bool CoinGeckoProvider::parseMarketChart(Stream& stream, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax) {
    return parseMarketChart(stream, Timeframe::Daily, outPoints, maxPoints, outCount, outMin, outMax);
}

bool CoinGeckoProvider::parseMarketChart(Stream& stream, Timeframe tf, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax) {
    if (!outPoints || maxPoints == 0) return false;

    auto readNextByte = [&stream]() -> int {
        uint32_t waitedMs = 0;
        while (stream.available() <= 0) {
            if (waitedMs >= 1500) return -1;
            delay(1);
            waitedMs++;
        }
        return stream.read();
    };

    // Scan stream for "\"prices\":"
    const char* target = "\"prices\":";
    size_t targetIdx = 0;
    int c = -1;
    while ((c = readNextByte()) >= 0) {
        if ((char)c == target[targetIdx]) {
            targetIdx++;
            if (target[targetIdx] == '\0') break;
        } else {
            targetIdx = ((char)c == target[0]) ? 1 : 0;
        }
    }
    if (target[targetIdx] != '\0') return false;

    // Scan until '['
    while ((c = readNextByte()) >= 0) {
        if (c == '[') break;
    }

    static const size_t MAX_RAW_PRICES = 320U;
    float rawPrices[MAX_RAW_PRICES];
    size_t n = 0;

    // Stream-parse [timestamp, price] pairs
    while ((c = readNextByte()) >= 0) {
        if (c == ']') break;
        if (c == '[') {
            int ch = -1;
            while ((ch = readNextByte()) >= 0) {
                if (ch == ',') break;
            }
            char numBuf[32];
            size_t numLen = 0;
            while ((ch = readNextByte()) >= 0) {
                if (ch == ']') break;
                if (((ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == 'e' || ch == 'E') && numLen + 1 < sizeof(numBuf)) {
                    numBuf[numLen++] = (char)ch;
                }
            }
            numBuf[numLen] = '\0';
            float val = (numLen > 0) ? strtof(numBuf, nullptr) : 0.0f;
            if (val > 0.0f && n < MAX_RAW_PRICES) {
                rawPrices[n++] = val;
            }
        }
    }

    return downsamplePrices(rawPrices, n, tf, outPoints, maxPoints, outCount, outMin, outMax);
}
#endif

bool CoinGeckoProvider::parseMarketChart(const String& payload, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax) {
    return parseMarketChart(payload, Timeframe::Daily, outPoints, maxPoints, outCount, outMin, outMax);
}

bool CoinGeckoProvider::parseMarketChart(const String& payload, Timeframe tf, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax) {
    if (!outPoints || maxPoints == 0) return false;

    int pricesPos = payload.indexOf("\"prices\":");
    if (pricesPos < 0) return false;

    int startArr = payload.indexOf('[', pricesPos);
    if (startArr < 0) return false;

    static const size_t MAX_RAW_PRICES = 320U;
    float rawPrices[MAX_RAW_PRICES];
    size_t n = 0;

    int cur = startArr + 1;
    int len = static_cast<int>(payload.length());

    while (cur < len) {
        int openBracket = payload.indexOf('[', cur);
        if (openBracket < 0) break;
        int closeBracket = payload.indexOf(']', openBracket);
        if (closeBracket < 0) break;

        int comma = payload.indexOf(',', openBracket);
        if (comma > 0 && comma < closeBracket) {
            String valStr = payload.substring(comma + 1, closeBracket);
            valStr.trim();
            float val = valStr.toFloat();
            if (val > 0.0f && n < MAX_RAW_PRICES) {
                rawPrices[n++] = val;
            }
        }
        cur = closeBracket + 1;
        while (cur < len && (payload[cur] == ' ' || payload[cur] == '\n' || payload[cur] == '\r' || payload[cur] == '\t')) {
            cur++;
        }
        if (cur < len && payload[cur] == ']') break;
    }

    return downsamplePrices(rawPrices, n, tf, outPoints, maxPoints, outCount, outMin, outMax);
}
