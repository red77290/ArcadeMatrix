#pragma once
#include "../api/ICryptoProvider.h"
#if defined(ARDUINO)
#include <HTTPClient.h>
#endif
#include <ArduinoJson.h>

#include <map>
#include <vector>

class CoinGeckoProvider : public ICryptoProvider {
public:
    static const size_t MAX_SYMBOL_ID_CACHE = 32U;

    bool fetchQuote(const String& symbol, float& outPrice, float& outChange, String& outImageUrl) override;
    bool fetchQuotes(const std::vector<String>& symbols, std::map<String, CryptoQuote>& outQuotes) override;
    bool fetchQuotes(const std::vector<String>& symbols, std::map<String, CryptoQuote>& outQuotes, uint16_t ownerId, bool allowIdFallback = true);
    bool fetchQuotesByIds(const std::vector<String>& symbols, std::map<String, CryptoQuote>& outQuotes, uint16_t ownerId);
    bool fetchHistory(const String& symbol, Timeframe tf, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax) override;

    // Dynamic symbol -> CoinGecko ID cache helpers (zero hardcoded coin table)
    String resolveCachedId(const String& symbol) const;
    void cacheSymbolId(const String& symbol, const String& coinId);
    void clearIdCache();
    size_t idCacheSize() const { return m_symbolToId.size(); }

    // Public parsing methods for TDD & Direct Streaming
#if defined(ARDUINO)
    bool parsePrimary(Stream& stream, float& outPrice, float& outChange, String& outImageUrl, String* outId = nullptr);
    bool parsePrimaryBatch(Stream& stream, std::map<String, CryptoQuote>& outQuotes);
    bool parsePrimaryBatchByIds(Stream& stream,
                                const std::map<String, String>& idToRequestedKey,
                                std::map<String, CryptoQuote>& outQuotes);
    String parseCoinIdFromMarkets(Stream& stream, const String& symbol);
    bool parseSimple(Stream& stream, const String& coinId, float& outPrice, float& outChange);
    bool parseSimple(Stream& stream, const String& coinId, const String& vsCurrency, float& outPrice, float& outChange);
    bool parseMarketChart(Stream& stream, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax);
    bool parseMarketChart(Stream& stream, Timeframe tf, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax);
#endif
    bool parsePrimary(const String& payload, float& outPrice, float& outChange, String& outImageUrl, String* outId = nullptr);
    bool parsePrimaryBatch(const String& payload, std::map<String, CryptoQuote>& outQuotes);
    bool parsePrimaryBatchByIds(const String& payload,
                                const std::map<String, String>& idToRequestedKey,
                                std::map<String, CryptoQuote>& outQuotes);
    String parseCoinIdFromMarkets(const String& payload, const String& symbol);
    bool parseSimple(const String& payload, const String& coinId, float& outPrice, float& outChange);
    bool parseSimple(const String& payload, const String& coinId, const String& vsCurrency, float& outPrice, float& outChange);
    bool parseMarketChart(const String& payload, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax);
    bool parseMarketChart(const String& payload, Timeframe tf, float* outPoints, size_t maxPoints, size_t& outCount, float& outMin, float& outMax);

private:
    std::map<String, String> m_symbolToId;
};
