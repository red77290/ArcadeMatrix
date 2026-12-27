#pragma once

#include <Arduino.h>
#include "ICryptoProvider.h"
#include "IStockProvider.h"
#include <map>
#include <strings.h>
#include <vector>

namespace market {

/**
 * @brief Market-cap rank ceiling for authoritative crypto disambiguation in mixed watchlists.
 *
 * Coins ranked within the CoinGecko Top 250 (e.g. BTC, ETH, SOL, TAO, KAS, LINK, NEAR, VET, OP)
 * take precedence over coincidental stock/ETF tickers on Yahoo Finance, while unranked or
 * long-tail tokens (e.g. Metadium "META" or Coinweb "COIN") yield to real Yahoo equities
 * unless Yahoo returns no match (e.g. XNO, ERG, or free-text CoinGecko IDs).
 */
static const uint32_t CRYPTO_PRIORITY_RANK_LIMIT = 250U;

/**
 * @brief Returns true when a symbol carries explicit Yahoo Finance syntax
 *        (crypto/FX pairs, exchange suffixes, share classes, or index prefixes).
 */
inline bool isExplicitYahooSymbol(const String& sym) {
    return (sym.indexOf('-') != -1) ||
           (sym.indexOf('.') != -1) ||
           (sym.indexOf('^') != -1) ||
           (sym.indexOf('=') != -1);
}

/**
 * @brief Returns true for symbols that belong strictly to Yahoo Finance (indices, FX,
 *        exchange-suffixed equities, or explicit fiat/crypto quote pairs like BTC-USD)
 *        and must never be sent to CoinGecko's /coins/markets?ids= fallback.
 *
 * Hyphenated free-text CoinGecko IDs (e.g. "bitcoin-cash", "shiba-inu", "avalanche-2")
 * return false here so they can fall back to CoinGecko IDs if Yahoo returns 404.
 */
inline bool isStrictYahooOnlySymbol(const String& sym) {
    if ((sym.indexOf('.') != -1) || (sym.indexOf('^') != -1) || (sym.indexOf('=') != -1)) {
        return true;
    }
    int dash = sym.lastIndexOf('-');
    if (dash <= 0) return false;
    const char* suf = sym.c_str() + dash + 1;
    static const char* const kQuoteSuffixes[] = {
        "USD", "EUR", "GBP", "JPY", "CAD", "AUD", "CHF", "BTC", "ETH"
    };
    for (size_t i = 0; i < (sizeof(kQuoteSuffixes) / sizeof(kQuoteSuffixes[0])); ++i) {
        if (strcasecmp(suf, kQuoteSuffixes[i]) == 0) return true;
    }
    return false;
}

/**
 * @brief Returns true if a CoinGecko quote represents a top-ranked cryptocurrency
 *        that should win without querying Yahoo Finance.
 */
inline bool isAuthoritativeCrypto(const CryptoQuote& quote) {
    return quote.valid &&
           quote.marketCapRank >= 1U &&
           quote.marketCapRank <= CRYPTO_PRIORITY_RANK_LIMIT;
}

/**
 * @brief Collects bare symbols eligible for the initial CoinGecko batch query.
 */
inline void collectBareMarketSymbols(const std::vector<String>& symbols,
                                     std::vector<String>& outBareSymbols) {
    outBareSymbols.clear();
    for (size_t i = 0; i < symbols.size(); ++i) {
        if (!symbols[i].isEmpty() && !isExplicitYahooSymbol(symbols[i])) {
            outBareSymbols.push_back(symbols[i]);
        }
    }
}

/**
 * @brief Builds the list of symbols that must be queried on Yahoo Finance after
 *        the CoinGecko batch pass.
 *
 * Includes all explicit Yahoo symbols (BTC-USD, BRK.B, ^GSPC) and any bare symbol
 * that was NOT resolved as an authoritative Top-250 cryptocurrency.
 */
inline void buildYahooFallbackList(const std::vector<String>& symbols,
                                   const std::map<String, CryptoQuote>& cryptoQuotes,
                                   std::vector<String>& outYahooSymbols) {
    outYahooSymbols.clear();
    for (size_t i = 0; i < symbols.size(); ++i) {
        const String& sym = symbols[i];
        if (sym.isEmpty()) continue;
        if (isExplicitYahooSymbol(sym)) {
            outYahooSymbols.push_back(sym);
            continue;
        }
        std::map<String, CryptoQuote>::const_iterator itC = cryptoQuotes.find(sym);
        if (itC == cryptoQuotes.end() || !isAuthoritativeCrypto(itC->second)) {
            outYahooSymbols.push_back(sym);
        }
    }
}

/**
 * @brief Builds the optional list of symbols unresolved by BOTH CoinGecko Pass 1
 *        (/coins/markets?symbols=...) and Yahoo Finance that may be direct CoinGecko IDs
 *        (e.g. "zelcash", "ergo", "bitcoin-cash", "shiba-inu").
 *
 * Regular stocks already resolved by Yahoo (NVDA, AAPL, META) and strict Yahoo-only
 * syntax (BRK.B, ^GSPC, XNO-USD) are excluded so zero CoinGecko quota is wasted on them.
 */
inline void buildCoinGeckoIdFallbackList(const std::vector<String>& symbols,
                                         const std::map<String, CryptoQuote>& cryptoQuotes,
                                         const std::map<String, StockQuote>& stockQuotes,
                                         std::vector<String>& outCgIdSymbols) {
    outCgIdSymbols.clear();
    for (size_t i = 0; i < symbols.size(); ++i) {
        const String& sym = symbols[i];
        if (sym.isEmpty() || isStrictYahooOnlySymbol(sym)) continue;
        std::map<String, CryptoQuote>::const_iterator itC = cryptoQuotes.find(sym);
        if (itC != cryptoQuotes.end() && itC->second.valid) continue;
        std::map<String, StockQuote>::const_iterator itS = stockQuotes.find(sym);
        if (itS != stockQuotes.end() && itS->second.valid) continue;
        outCgIdSymbols.push_back(sym);
    }
}

/**
 * @brief Selects the winning quote for a mixed Dashboard watchlist symbol without
 *        relying on any hardcoded cryptocurrency symbol list.
 */
inline bool selectWinningMarketQuote(const String& sym,
                                     const std::map<String, CryptoQuote>& cryptoQuotes,
                                     const std::map<String, StockQuote>& stockQuotes,
                                     float& outPrice,
                                     float& outChange,
                                     String& outImageUrl) {
    const bool explicitYahoo = isExplicitYahooSymbol(sym);
    const bool strictYahooOnly = isStrictYahooOnlySymbol(sym);
    std::map<String, CryptoQuote>::const_iterator itC = cryptoQuotes.find(sym);
    std::map<String, StockQuote>::const_iterator itS = stockQuotes.find(sym);

    if (!explicitYahoo && itC != cryptoQuotes.end() && isAuthoritativeCrypto(itC->second)) {
        outPrice = itC->second.price;
        outChange = itC->second.change24h;
        outImageUrl = itC->second.imageUrl;
        return true;
    }

    if (itS != stockQuotes.end() && itS->second.valid) {
        outPrice = itS->second.price;
        outChange = itS->second.change24h;
        outImageUrl = itS->second.imageUrl;
        return true;
    }

    if (!strictYahooOnly && itC != cryptoQuotes.end() && itC->second.valid) {
        outPrice = itC->second.price;
        outChange = itC->second.change24h;
        outImageUrl = itC->second.imageUrl;
        return true;
    }

    return false;
}

} // namespace market
