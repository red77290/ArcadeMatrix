#pragma once
#include <Arduino.h>
#include "../core/drawing/IDrawingSurface.h"
#include <vector>
#include <map>
#include "../../include/core/EngineContract.h"
#include "../core/ConfigLoader.h"
#include "../api/ICryptoProvider.h"
#include "../api/Timeframe.h"
#include "icons/CryptoStockIcons.h"
#include "renderers/SparklineRenderer.h"
#include "../services/IconService.h"
#include "../core/SDUtils.h"

class BinanceProvider;
class CoinGeckoProvider;

#ifndef ASSET_QUOTE_CACHE_H
#define ASSET_QUOTE_CACHE_H
struct AssetQuoteCache {
    float price = 0.0f;
    float changePercent24h = 0.0f;
    uint32_t lastFetchTime = 0;
    bool hasData = false;
    String imageUrl = "";
    bool hasIcon = false;
    bool iconAttempted = false;
};
#endif

#ifndef ASSET_HISTORY_CACHE_H
#define ASSET_HISTORY_CACHE_H
struct AssetHistoryCache {
    float points[64];
    size_t count = 0;
    float minPrice = 0.0f;
    float maxPrice = 0.0f;
    uint32_t lastFetchTime = 0;
    bool hasData = false;
};
#endif

/**
 * @class CryptoEngine
 * @brief Displays real-time crypto prices, 24h % change badges, pixel-art logos, and sparklines.
 */
class CryptoEngine : public IEngine {
public:
    enum class DisplayPage {
        Info,
        Chart
    };

    CryptoEngine();
    ~CryptoEngine() override;
    
    EngineError initialize(EngineContext* context, const EngineConfig* config) override;
    void activate() override;
    void update(EngineContext* context) override;
    void render(EngineContext* context) override;
    void deactivate() override;
    void prefetchData() override;
    bool needsTlsFetch() const override;
    void onConfigChanged(const EngineConfig* config) override;
    bool isFinished() const override;
    bool selfPaced() const override { return true; }

    bool needsClear() const override { return false; }
    bool hasNewFrame() const override { return m_redrawFrames > 0; }
    void requestRedraw() { m_redrawFrames = 2; }

    void addProvider(ICryptoProvider* provider);

private:
    uint8_t m_redrawFrames = 2;
    bool m_renderedFirstFrame = false;
    int config_duration_sec = 5;
    bool config_enabled = true;
    int config_cache_ttl_min = 15;
    bool config_show_chart = true;
    String config_currency = "USD";
    String config_provider = "binance";
    Timeframe config_chart_timeframe = Timeframe::Daily;
    
    std::vector<String> symbolList;
    size_t currentSymbolIndex;
    size_t symbolsShownThisCycle = 0;
    uint32_t lastItemSwitchTime;
    uint32_t lastFetchTime;
    DisplayPage currentPage = DisplayPage::Info;
    
    std::vector<ICryptoProvider*> providers;
    CoinGeckoProvider* m_coingecko = nullptr;
    BinanceProvider* m_binance = nullptr;
    bool fetchCombined(const String& symbol);
    
    // Per-symbol quote cache map
    std::map<String, AssetQuoteCache> quoteCache;
    // Per-symbol history cache map
    std::map<String, AssetHistoryCache> historyCache;
    
    // Currently displayed market quote
    String activeSymbol;
    String m_activeHistKey;
    float currentPrice;
    float changePercent24h;
    bool fetchSuccess;
    String currentImageUrl;
    uint16_t* m_activeIconPixels = nullptr; // Transient 512 B active-symbol icon (freed on deactivate)
    String m_activeIconSymbol;
    bool m_activeIconLoaded = false;

    bool hasActiveIcon() const {
        return m_activeIconPixels != nullptr && m_activeIconLoaded && m_activeIconSymbol == activeSymbol;
    }
    void releaseActiveIcon() {
        if (m_activeIconPixels) {
            free(m_activeIconPixels);
            m_activeIconPixels = nullptr;
        }
        m_activeIconSymbol = "";
        m_activeIconLoaded = false;
    }

    void setActiveSymbol(const String& sym);
    void loadOrDownloadIcon(const String& symbol, const String& newImgUrl, AssetQuoteCache& cache);
    void parseSymbols(const String& syms);
    void fetchQuote(const String& symbol);
    void fetchHistory(const String& symbol, Timeframe tf);
    void renderQuote(EngineContext* context);
    void renderChart(EngineContext* context);
    void renderUnifiedVertical(EngineContext* context);
    void renderUnifiedWide(EngineContext* context);
    void renderFullScreenQuote(EngineContext* context);
};

class CryptoEngineDescriptorHandler : public IEngineDescriptorHandler {
public:
    EngineDescriptor getDescriptor() const override;
};

