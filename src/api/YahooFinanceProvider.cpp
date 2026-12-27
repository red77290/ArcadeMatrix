#include "YahooFinanceProvider.h"
#if defined(ARDUINO)
#include "../core/Logger.h"
#include "../core/net/SecureHttpClient.h"
#if defined(ESP32)
#include <esp_task_wdt.h>
#endif
#endif

namespace {

void populateMetaFilter(StaticJsonDocument<256>& filter) {
    filter["chart"]["result"][0]["meta"]["regularMarketPrice"] = true;
    filter["chart"]["result"][0]["meta"]["previousClose"] = true;
    filter["chart"]["result"][0]["meta"]["chartPreviousClose"] = true;
    filter["chart"]["result"][0]["meta"]["instrumentType"] = true;
}

void populateQuoteAndChartFilter(StaticJsonDocument<384>& filter) {
    filter["chart"]["result"][0]["meta"]["regularMarketPrice"] = true;
    filter["chart"]["result"][0]["meta"]["previousClose"] = true;
    filter["chart"]["result"][0]["meta"]["chartPreviousClose"] = true;
    filter["chart"]["result"][0]["meta"]["instrumentType"] = true;
    filter["chart"]["result"][0]["indicators"]["quote"][0]["close"] = true;
}

bool extractMetaFromDoc(JsonDocument& doc, float& outPrice, float& outChange, bool* outIsCrypto) {
    JsonObject meta = doc["chart"]["result"][0]["meta"];
    if (meta.isNull()) return false;

    outPrice = meta["regularMarketPrice"] | 0.0f;
    float prevClose = meta["previousClose"] | (meta["chartPreviousClose"] | outPrice);
    if (prevClose > 0.0f && outPrice > 0.0f) {
        outChange = ((outPrice - prevClose) / prevClose) * 100.0f;
    } else {
        outChange = 0.0f;
    }
    if (outIsCrypto) {
        String instType(meta["instrumentType"] | "");
        *outIsCrypto = instType.equalsIgnoreCase("CRYPTOCURRENCY");
    }
    return (outPrice > 0.0f);
}

bool extractCloseSeries(JsonDocument& doc,
                        float* outPoints,
                        size_t maxPoints,
                        size_t& outCount,
                        float& outMin,
                        float& outMax) {
    if (!outPoints || maxPoints == 0) return false;
    JsonArray closes = doc["chart"]["result"][0]["indicators"]["quote"][0]["close"].as<JsonArray>();
    outCount = 0;
    outMin = 1e9f;
    outMax = -1e9f;
    if (closes.isNull()) return false;

    size_t n = closes.size();
    if (n == 0) return false;

    size_t step = (n > maxPoints) ? (n / maxPoints) : 1;
    if (step == 0) step = 1;

    for (size_t i = 0; i < n && outCount < maxPoints; i += step) {
        if (!closes[i].isNull()) {
            float val = closes[i].as<float>();
            if (val > 0.0f) {
                outPoints[outCount++] = val;
                if (val < outMin) outMin = val;
                if (val > outMax) outMax = val;
            }
        }
    }
    return (outCount > 0 && outMin <= outMax);
}

} // namespace

String YahooFinanceProvider::buildLogoUrl(const String& cleanSymbol, bool isCryptoInstrument) {
    if (isCryptoInstrument || cleanSymbol.isEmpty() ||
        cleanSymbol.indexOf('-') != -1 ||
        cleanSymbol.indexOf('^') != -1 ||
        cleanSymbol.indexOf('=') != -1 ||
        cleanSymbol.indexOf('.') != -1) {
        return "";
    }
    String lowerSymbol = cleanSymbol;
    lowerSymbol.trim();
    lowerSymbol.toLowerCase();
    return "https://eodhd.com/img/logos/US/" + lowerSymbol + ".png";
}

bool YahooFinanceProvider::fetchQuote(const String& symbol, float& outPrice, float& outChange, String& outImageUrl) {
#if defined(ARDUINO)
    return fetchQuote(symbol, outPrice, outChange, outImageUrl, net::OWNER_ANY);
#else
    (void)symbol; (void)outPrice; (void)outChange; (void)outImageUrl;
    return false;
#endif
}

bool YahooFinanceProvider::fetchQuote(const String& symbol, float& outPrice, float& outChange, String& outImageUrl, uint16_t ownerId) {
#if !defined(ARDUINO)
    (void)symbol; (void)outPrice; (void)outChange; (void)outImageUrl; (void)ownerId;
    return false;
#else
    net::SecureHttpOptions options;
    options.ownerId = ownerId;
    options.requestTimeoutMs = 3000;
    options.handshakeTimeoutSec = 4;

    String cleanSym = symbol;
    cleanSym.trim();
    cleanSym.toUpperCase();
    if (cleanSym.isEmpty()) return false;

    String url = "https://query1.finance.yahoo.com/v8/finance/chart/" + cleanSym + "?interval=1d&range=1d";
    auto res = net::SecureHttpClient::get(url, options);
    if (!res.ok() && res.statusCode() != 404) {
        res.consume();
        String fallbackUrl = "https://query2.finance.yahoo.com/v8/finance/chart/" + cleanSym + "?interval=1d&range=1d";
        res = net::SecureHttpClient::get(fallbackUrl, options);
    }

    bool isCrypto = false;
    if (res.ok() && parsePayload(res.stream(), outPrice, outChange, &isCrypto)) {
        outImageUrl = buildLogoUrl(cleanSym, isCrypto);
        return true;
    }
    return false;
#endif
}

#if defined(ARDUINO)
bool YahooFinanceProvider::parsePayload(Stream& stream, float& outPrice, float& outChange, bool* outIsCrypto) {
    StaticJsonDocument<256> filter;
    populateMetaFilter(filter);

    // Filtered response carries only 4 scalar meta fields (~160 B); avoid 2 KB heap alloc during TLS.
    StaticJsonDocument<384> doc;
    DeserializationError err = deserializeJson(doc, stream, DeserializationOption::Filter(filter));
    if (!err) {
        return extractMetaFromDoc(doc, outPrice, outChange, outIsCrypto);
    }
    return false;
}
#endif

bool YahooFinanceProvider::parsePayload(const String& payload, float& outPrice, float& outChange, bool* outIsCrypto) {
    StaticJsonDocument<256> filter;
    populateMetaFilter(filter);

    StaticJsonDocument<384> doc;
    DeserializationError err = deserializeJson(doc, payload.c_str(), DeserializationOption::Filter(filter));
    if (!err) {
        return extractMetaFromDoc(doc, outPrice, outChange, outIsCrypto);
    }
    return false;
}

bool YahooFinanceProvider::fetchHistory(const String& symbol, Timeframe tf, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax) {
#if !defined(ARDUINO)
    (void)symbol; (void)tf; (void)outPoints; (void)maxPoints;
    (void)outCount; (void)outMin; (void)outMax;
    return false;
#else
    if (!outPoints || maxPoints == 0) return false;

    String cleanSym = symbol;
    cleanSym.trim();
    cleanSym.toUpperCase();
    if (cleanSym.isEmpty()) return false;

    const char* range = "1d";
    const char* interval = "5m";
    switch (tf) {
        case Timeframe::Hourly:  range = "1d";  interval = "2m";  break;
        case Timeframe::Daily:   range = "1d";  interval = "5m";  break;
        case Timeframe::Weekly:  range = "5d";  interval = "15m"; break;
        case Timeframe::Monthly: range = "1mo"; interval = "1d";  break;
    }

#if defined(ESP32)
    esp_task_wdt_reset();
#endif
    String url = "https://query1.finance.yahoo.com/v8/finance/chart/" + cleanSym + "?interval=" + String(interval) + "&range=" + String(range);
    auto res = net::SecureHttpClient::get(url);
    if (!res.ok() && res.statusCode() != 404) {
        res.consume();
#if defined(ESP32)
        esp_task_wdt_reset();
#endif
        String fallbackUrl = "https://query2.finance.yahoo.com/v8/finance/chart/" + cleanSym + "?interval=" + String(interval) + "&range=" + String(range);
        res = net::SecureHttpClient::get(fallbackUrl);
    }
#if defined(ESP32)
    esp_task_wdt_reset();
#endif

    if (res.ok() && parseChart(res.stream(), outPoints, maxPoints, outCount, outMin, outMax)) {
        return true;
    }
    return false;
#endif
}

#if defined(ARDUINO)
bool YahooFinanceProvider::parseChart(Stream& stream, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax) {
    if (!outPoints || maxPoints == 0) return false;

    StaticJsonDocument<256> filter;
    filter["chart"]["result"][0]["indicators"]["quote"][0]["close"] = true;

    DynamicJsonDocument doc(8192);
    DeserializationError err = deserializeJson(doc, stream, DeserializationOption::Filter(filter));
    if (!err) {
        return extractCloseSeries(doc, outPoints, maxPoints, outCount, outMin, outMax);
    }
    return false;
}
#endif

bool YahooFinanceProvider::parseChart(const String& payload, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax) {
    if (!outPoints || maxPoints == 0) return false;

    StaticJsonDocument<256> filter;
    filter["chart"]["result"][0]["indicators"]["quote"][0]["close"] = true;

    DynamicJsonDocument doc(8192);
    DeserializationError err = deserializeJson(doc, payload.c_str(), DeserializationOption::Filter(filter));
    if (!err) {
        return extractCloseSeries(doc, outPoints, maxPoints, outCount, outMin, outMax);
    }
    return false;
}

#if defined(ARDUINO)
bool YahooFinanceProvider::parseQuoteAndChart(Stream& stream, float& outPrice, float& outChange,
                                              float* outPoints, size_t maxPoints, size_t& outCount,
                                              float& outMin, float& outMax, bool* outIsCrypto) {
    StaticJsonDocument<384> filter;
    populateQuoteAndChartFilter(filter);

    DynamicJsonDocument doc(8192);
    DeserializationError err = deserializeJson(doc, stream, DeserializationOption::Filter(filter));
    if (err) {
        LOGW("Yahoo", "parseQuoteAndChart JSON deserialize failed: %s", err.c_str());
        return false;
    }

    bool metaOk = extractMetaFromDoc(doc, outPrice, outChange, outIsCrypto);
    if (outPoints && maxPoints > 0) {
        extractCloseSeries(doc, outPoints, maxPoints, outCount, outMin, outMax);
    }
    return metaOk;
}
#endif

bool YahooFinanceProvider::parseQuoteAndChart(const String& payload, float& outPrice, float& outChange,
                                              float* outPoints, size_t maxPoints, size_t& outCount,
                                              float& outMin, float& outMax, bool* outIsCrypto) {
    StaticJsonDocument<384> filter;
    populateQuoteAndChartFilter(filter);

    DynamicJsonDocument doc(8192);
    DeserializationError err = deserializeJson(doc, payload.c_str(), DeserializationOption::Filter(filter));
    if (err) {
#if defined(ARDUINO)
        LOGW("Yahoo", "parseQuoteAndChart JSON deserialize failed: %s", err.c_str());
#endif
        return false;
    }

    bool metaOk = extractMetaFromDoc(doc, outPrice, outChange, outIsCrypto);
    if (outPoints && maxPoints > 0) {
        extractCloseSeries(doc, outPoints, maxPoints, outCount, outMin, outMax);
    }
    return metaOk;
}

bool YahooFinanceProvider::fetchQuoteAndHistory(const String& symbol,
    float& outPrice, float& outChange, String& outImageUrl,
    Timeframe tf, float* outPoints, size_t maxPoints,
    size_t& outCount, float& outMin, float& outMax)
{
#if !defined(ARDUINO)
    (void)symbol; (void)outPrice; (void)outChange; (void)outImageUrl;
    (void)tf; (void)outPoints; (void)maxPoints; (void)outCount;
    (void)outMin; (void)outMax;
    return false;
#else
    String cleanSym = symbol;
    cleanSym.trim();
    cleanSym.toUpperCase();
    if (cleanSym.isEmpty()) return false;

    const char* range = "1d";
    const char* interval = "5m";
    switch (tf) {
        case Timeframe::Hourly:  range = "1d";  interval = "2m";  break;
        case Timeframe::Daily:   range = "1d";  interval = "5m";  break;
        case Timeframe::Weekly:  range = "5d";  interval = "15m"; break;
        case Timeframe::Monthly: range = "1mo"; interval = "1d";  break;
    }

    String path = "/v8/finance/chart/" + cleanSym + "?interval=" + String(interval) + "&range=" + String(range);
    String url = "https://query1.finance.yahoo.com" + path;

#if defined(ESP32)
    esp_task_wdt_reset();
#endif
    auto res = net::SecureHttpClient::get(url);
    if (!res.ok() && res.statusCode() != 404) {
        res.consume();
#if defined(ESP32)
        esp_task_wdt_reset();
#endif
        String fallbackUrl = "https://query2.finance.yahoo.com" + path;
        res = net::SecureHttpClient::get(fallbackUrl);
    }
#if defined(ESP32)
    esp_task_wdt_reset();
#endif

    bool isCrypto = false;
    if (res.ok() && parseQuoteAndChart(res.stream(), outPrice, outChange, outPoints, maxPoints, outCount, outMin, outMax, &isCrypto)) {
        outImageUrl = buildLogoUrl(cleanSym, isCrypto);
        LOGI("Yahoo", "[Combined] Quote for %s: %.2f (%.2f%%) + %d history points (%s/%s)",
             cleanSym.c_str(), outPrice, outChange, (int)outCount, range, interval);
        return true;
    }

    LOGW("Yahoo", "[Combined] Fetch failed for %s", cleanSym.c_str());
    return false;
#endif
}

bool YahooFinanceProvider::fetchQuotes(const std::vector<String>& symbols, std::map<String, StockQuote>& outQuotes) {
#if defined(ARDUINO)
    return fetchQuotes(symbols, outQuotes, net::OWNER_ANY);
#else
    (void)symbols; (void)outQuotes;
    return false;
#endif
}

bool YahooFinanceProvider::fetchQuotes(const std::vector<String>& symbols, std::map<String, StockQuote>& outQuotes, uint16_t ownerId) {
#if !defined(ARDUINO)
    (void)symbols; (void)outQuotes; (void)ownerId;
    return false;
#else
    if (symbols.empty()) return false;

    net::SecureHttpOptions options;
    options.ownerId = ownerId;
    net::SecureHttpSession session("query1.finance.yahoo.com", 443, options);
    bool anyOk = false;

    for (size_t i = 0; i < symbols.size(); ++i) {
        String cleanSym = symbols[i];
        cleanSym.trim();
        cleanSym.toUpperCase();
        if (cleanSym.isEmpty()) continue;

        String path = "/v8/finance/chart/" + cleanSym + "?interval=1d&range=1d";
        auto res = session.get(path);

        if (!res.ok()) {
            const int status = res.statusCode();
            res.consume();
            if (status == 404) {
                continue;
            }
            session.close(); // Cleanly close session 1 to avoid dual TLS sessions concurrently
            net::SecureHttpSession session2("query2.finance.yahoo.com", 443, options);
            auto res2 = session2.get(path);
            if (res2.ok()) {
                float price = 0.0f, change = 0.0f;
                bool isCrypto = false;
                if (parsePayload(res2.stream(), price, change, &isCrypto)) {
                    StockQuote q;
                    q.price = price;
                    q.change24h = change;
                    q.imageUrl = buildLogoUrl(cleanSym, isCrypto);
                    q.valid = true;
                    outQuotes[cleanSym] = q;
                    anyOk = true;
                    LOGI("Yahoo", "[Batch] Quote for %s: %.2f (%.2f%%)", cleanSym.c_str(), price, change);
                }
            }
            res2.consume();
            continue;
        }

        float price = 0.0f, change = 0.0f;
        bool isCrypto = false;
        if (parsePayload(res.stream(), price, change, &isCrypto)) {
            StockQuote q;
            q.price = price;
            q.change24h = change;
            q.imageUrl = buildLogoUrl(cleanSym, isCrypto);
            q.valid = true;
            outQuotes[cleanSym] = q;
            anyOk = true;
            LOGI("Yahoo", "[Batch] Quote for %s: %.2f (%.2f%%)", cleanSym.c_str(), price, change);
        }
        res.consume();
    }

    return anyOk;
#endif
}

bool YahooFinanceProvider::fetchHistories(const std::vector<String>& symbols, Timeframe tf, std::map<String, StockHistoryData>& outHistories) {
    if (symbols.empty()) return false;
    bool anyOk = false;

    for (size_t i = 0; i < symbols.size(); ++i) {
        String cleanSym = symbols[i];
        cleanSym.trim();
        cleanSym.toUpperCase();
        if (cleanSym.isEmpty()) continue;

        StockHistoryData h;
        if (fetchHistory(cleanSym, tf, h.points, 64, h.count, h.minPrice, h.maxPrice)) {
            h.valid = true;
            outHistories[cleanSym] = h;
            anyOk = true;
#if defined(ARDUINO)
            LOGI("Yahoo", "[Batch History] Fetched %d points for %s", (int)h.count, cleanSym.c_str());
#endif
        }
    }

    return anyOk;
}
