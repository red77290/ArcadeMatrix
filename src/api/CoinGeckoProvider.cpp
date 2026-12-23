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

void populateMarketsFilter(StaticJsonDocument<256>& filter) {
    filter[0]["symbol"] = true;
    filter[0]["current_price"] = true;
    filter[0]["price_change_percentage_24h"] = true;
    filter[0]["image"] = true;
    filter[0]["id"] = true;
    filter[0]["market_cap_rank"] = true;
}

bool extractMarketsBySymbol(JsonDocument& doc,
                            std::map<String, CryptoQuote>& outQuotes,
                            CoinGeckoProvider& provider) {
    if (!doc.is<JsonArray>()) return false;
    bool anyValid = false;
    JsonArray arr = doc.as<JsonArray>();
    for (JsonArray::iterator it = arr.begin(); it != arr.end(); ++it) {
        JsonObject coin = it->as<JsonObject>();
        if (coin.isNull()) continue;

        String sym = normalizeUpper(String(coin["symbol"] | ""));
        String id = normalizeLower(String(coin["id"] | ""));
        if (sym.isEmpty()) continue;

        CryptoQuote q;
        q.price = coin["current_price"] | 0.0f;
        q.change24h = coin["price_change_percentage_24h"] | 0.0f;
        q.imageUrl = String(coin["image"] | "");
        q.marketCapRank = coin["market_cap_rank"] | 0U;
        q.valid = (q.price > 0.0f);

        if (q.valid) {
            // CoinGecko returns coins sorted by market_cap_desc; never let a lower-cap
            // duplicate symbol overwrite the top-ranked coin.
            if (outQuotes.find(sym) == outQuotes.end()) {
                outQuotes[sym] = q;
                if (!id.isEmpty()) {
                    provider.cacheSymbolId(sym, id);
                }
            }
            anyValid = true;
        }
    }
    return anyValid;
}

bool extractMarketsByIds(JsonDocument& doc,
                         const std::map<String, String>& idToRequestedKey,
                         std::map<String, CryptoQuote>& outQuotes,
                         CoinGeckoProvider& provider) {
    if (!doc.is<JsonArray>()) return false;
    bool anyValid = false;
    JsonArray arr = doc.as<JsonArray>();
    for (JsonArray::iterator it = arr.begin(); it != arr.end(); ++it) {
        JsonObject coin = it->as<JsonObject>();
        if (coin.isNull()) continue;

        String id = normalizeLower(String(coin["id"] | ""));
        String sym = normalizeUpper(String(coin["symbol"] | ""));
        if (id.isEmpty()) continue;

        CryptoQuote q;
        q.price = coin["current_price"] | 0.0f;
        q.change24h = coin["price_change_percentage_24h"] | 0.0f;
        q.imageUrl = String(coin["image"] | "");
        q.marketCapRank = coin["market_cap_rank"] | 0U;
        q.valid = (q.price > 0.0f);
        if (!q.valid) continue;

        std::map<String, String>::const_iterator reqIt = idToRequestedKey.find(id);
        String targetKey = (reqIt != idToRequestedKey.end()) ? reqIt->second : normalizeUpper(id);
        if (!targetKey.isEmpty() && outQuotes.find(targetKey) == outQuotes.end()) {
            outQuotes[targetKey] = q;
            provider.cacheSymbolId(targetKey, id);
            anyValid = true;
        }
        if (!sym.isEmpty()) {
            provider.cacheSymbolId(sym, id);
        }
    }
    return anyValid;
}

String extractCoinIdFromMarketsDoc(JsonDocument& doc, const String& symbol) {
    if (!doc.is<JsonArray>()) return "";
    String targetSym = normalizeUpper(symbol);
    String firstId = "";
    JsonArray arr = doc.as<JsonArray>();
    for (JsonArray::iterator it = arr.begin(); it != arr.end(); ++it) {
        JsonObject coin = it->as<JsonObject>();
        if (coin.isNull()) continue;
        String id = normalizeLower(String(coin["id"] | ""));
        if (id.isEmpty()) continue;
        if (firstId.isEmpty()) {
            firstId = id;
        }
        String sym = normalizeUpper(String(coin["symbol"] | ""));
        if (!targetSym.isEmpty() && sym == targetSym) {
            return id;
        }
    }
    return firstId;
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
    return fetchQuotes(symbols, outQuotes, net::OWNER_ANY);
#else
    (void)symbols;
    (void)outQuotes;
    return false;
#endif
}

bool CoinGeckoProvider::fetchQuotes(const std::vector<String>& symbols, std::map<String, CryptoQuote>& outQuotes, uint16_t ownerId) {
#if !defined(ARDUINO)
    (void)symbols;
    (void)outQuotes;
    (void)ownerId;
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

    net::SecureHttpOptions options;
    options.ownerId = ownerId;
    options.requestTimeoutMs = 4500;
    options.handshakeTimeoutSec = 6;
    net::SecureHttpSession session("api.coingecko.com", 443, options);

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

    if (rateLimited) return anyFound;

    // Collect symbols missed by Pass 1 (e.g. free-text CoinGecko IDs such as "zelcash", "ergo", "nano")
    std::vector<String> missingSymbols;
    for (size_t i = 0; i < uniqueUpper.size(); ++i) {
        const String& upper = uniqueUpper[i];
        std::map<String, CryptoQuote>::const_iterator it = outQuotes.find(upper);
        if (it == outQuotes.end() || !it->second.valid) {
            missingSymbols.push_back(upper);
        }
    }

    // Pass 2: Query missing entries by CoinGecko IDs on the SAME keepalive TLS session.
    // Resolves both cached IDs and direct CoinGecko IDs (e.g. zelcash, ergo, nano) with icons.
    if (!missingSymbols.empty()) {
        std::map<String, String> idToRequestedKey;
        String joinedIds = "";
        for (size_t i = 0; i < missingSymbols.size(); ++i) {
            const String& sym = missingSymbols[i];
            String candidateId = resolveCachedId(sym);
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

        if (!joinedIds.isEmpty()) {
            {
                String idsPath = "/api/v3/coins/markets?vs_currency=" + vsCur + "&ids=" + joinedIds;
                auto resIds = session.get(idsPath);
                if (resIds.statusCode() == 429) {
                    rateLimited = true;
                    LOGW("CoinGecko", "Rate limited (HTTP 429) on ids markets fallback");
                } else if (resIds.ok() && parsePrimaryBatchByIds(resIds.stream(), idToRequestedKey, outQuotes)) {
                    anyFound = true;
                }
                resIds.consume();
            }

            // Pass 3 (rare fallback): lightweight /simple/price if /coins/markets?ids= failed
            if (!rateLimited) {
                String stillMissingIds = "";
                std::vector<String> stillMissingSyms;
                for (size_t i = 0; i < missingSymbols.size(); ++i) {
                    const String& sym = missingSymbols[i];
                    std::map<String, CryptoQuote>::const_iterator it = outQuotes.find(sym);
                    if (it == outQuotes.end() || !it->second.valid) {
                        String candidateId = resolveCachedId(sym);
                        if (candidateId.isEmpty()) candidateId = normalizeLower(sym);
                        if (!candidateId.isEmpty()) {
                            stillMissingSyms.push_back(sym);
                            if (!stillMissingIds.isEmpty()) stillMissingIds += ",";
                            stillMissingIds += candidateId;
                        }
                    }
                }

                if (!stillMissingIds.isEmpty()) {
                    String simplePath = "/api/v3/simple/price?ids=" + stillMissingIds +
                                        "&vs_currencies=" + vsCur + "&include_24hr_change=true";
                    auto resSimple = session.get(simplePath);
                    if (resSimple.ok()) {
                        DynamicJsonDocument doc(2048);
                        if (deserializeJson(doc, resSimple.stream()) == DeserializationError::Ok) {
                            for (size_t i = 0; i < stillMissingSyms.size(); ++i) {
                                const String& sym = stillMissingSyms[i];
                                String candidateId = resolveCachedId(sym);
                                if (candidateId.isEmpty()) candidateId = normalizeLower(sym);
                                float p = 0.0f;
                                float c = 0.0f;
                                if (extractSimplePriceDoc(doc, candidateId, vsCur, p, c)) {
                                    CryptoQuote q;
                                    q.price = p;
                                    q.change24h = c;
                                    q.valid = true;
                                    outQuotes[sym] = q;
                                    cacheSymbolId(sym, candidateId);
                                    anyFound = true;
                                }
                            }
                        }
                    }
                    resSimple.consume();
                }
            }
        }
    }

    return anyFound;
#endif
}

#if defined(ARDUINO)
bool CoinGeckoProvider::parsePrimaryBatch(Stream& stream, std::map<String, CryptoQuote>& outQuotes) {
    StaticJsonDocument<256> filter;
    populateMarketsFilter(filter);

    DynamicJsonDocument doc(4096);
    DeserializationError err = deserializeJson(doc, stream, DeserializationOption::Filter(filter));
    if (!err) {
        return extractMarketsBySymbol(doc, outQuotes, *this);
    }
    return false;
}

bool CoinGeckoProvider::parsePrimaryBatchByIds(Stream& stream,
                                               const std::map<String, String>& idToRequestedKey,
                                               std::map<String, CryptoQuote>& outQuotes) {
    StaticJsonDocument<256> filter;
    populateMarketsFilter(filter);

    DynamicJsonDocument doc(4096);
    DeserializationError err = deserializeJson(doc, stream, DeserializationOption::Filter(filter));
    if (!err) {
        return extractMarketsByIds(doc, idToRequestedKey, outQuotes, *this);
    }
    return false;
}

String CoinGeckoProvider::parseCoinIdFromMarkets(Stream& stream, const String& symbol) {
    StaticJsonDocument<128> filter;
    filter[0]["id"] = true;
    filter[0]["symbol"] = true;

    DynamicJsonDocument doc(1024);
    DeserializationError err = deserializeJson(doc, stream, DeserializationOption::Filter(filter));
    if (!err) {
        return extractCoinIdFromMarketsDoc(doc, symbol);
    }
    return "";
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
    StaticJsonDocument<256> filter;
    populateMarketsFilter(filter);

    DynamicJsonDocument doc(4096);
    DeserializationError err = deserializeJson(doc, payload.c_str(), DeserializationOption::Filter(filter));
    if (!err) {
        return extractMarketsBySymbol(doc, outQuotes, *this);
    }
    return false;
}

bool CoinGeckoProvider::parsePrimaryBatchByIds(const String& payload,
                                               const std::map<String, String>& idToRequestedKey,
                                               std::map<String, CryptoQuote>& outQuotes) {
    StaticJsonDocument<256> filter;
    populateMarketsFilter(filter);

    DynamicJsonDocument doc(4096);
    DeserializationError err = deserializeJson(doc, payload.c_str(), DeserializationOption::Filter(filter));
    if (!err) {
        return extractMarketsByIds(doc, idToRequestedKey, outQuotes, *this);
    }
    return false;
}

String CoinGeckoProvider::parseCoinIdFromMarkets(const String& payload, const String& symbol) {
    StaticJsonDocument<128> filter;
    filter[0]["id"] = true;
    filter[0]["symbol"] = true;

    DynamicJsonDocument doc(1024);
    DeserializationError err = deserializeJson(doc, payload.c_str(), DeserializationOption::Filter(filter));
    if (!err) {
        return extractCoinIdFromMarketsDoc(doc, symbol);
    }
    return "";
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

    net::SecureHttpOptions options;
    options.ownerId = net::OWNER_CRYPTO;
    options.requestTimeoutMs = 4500;
    options.handshakeTimeoutSec = 6;
    net::SecureHttpSession session("api.coingecko.com", 443, options);

    // Resolve CoinGecko ID dynamically from cache; if cold (e.g. Binance->CoinGecko fallback),
    // perform a 1-shot lookup on the SAME keepalive TLS session and cache the mapping.
    String coinId = resolveCachedId(upper);
    if (coinId.isEmpty()) {
        String lookupPath = "/api/v3/coins/markets?vs_currency=usd&symbols=" + lower + "&per_page=1";
        auto lookupRes = session.get(lookupPath);
        if (lookupRes.statusCode() == 429) {
            lookupRes.consume();
            LOGW("CoinGecko", "Rate limited (HTTP 429) during dynamic ID lookup for %s", upper.c_str());
            return false;
        }
        if (lookupRes.ok()) {
            String resolved = parseCoinIdFromMarkets(lookupRes.stream(), upper);
            if (!resolved.isEmpty()) {
                coinId = resolved;
                cacheSymbolId(upper, coinId);
            }
        }
        lookupRes.consume();

        // Fallback to raw lowercased token so direct CoinGecko IDs (e.g. "zelcash", "ergo", "nano") work.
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
