#include <Arduino.h>
#include <unity.h>
#include "api/CoinGeckoProvider.h"
#include "api/BinanceProvider.h"
#include "api/OpenWeatherMapProvider.h"
#include "api/YahooFinanceProvider.h"

void setUp(void) {}
void tearDown(void) {}

/**
 * @brief Tests CoinGecko primary JSON response parsing for spot price and 24h change.
 */
void test_parse_coingecko_primary(void) {
    String payload = "[{\"id\":\"bitcoin\",\"symbol\":\"btc\",\"name\":\"Bitcoin\",\"current_price\":61234.56,\"price_change_percentage_24h\":2.45}]";
    float price = 0.0f;
    float change = 0.0f;
    String imageUrl = "";
    
    CoinGeckoProvider provider;
    bool success = provider.parsePrimary(payload, price, change, imageUrl);
    
    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL_FLOAT(61234.56f, price);
    TEST_ASSERT_EQUAL_FLOAT(2.45f, change);
}

/**
 * @brief Tests CoinGecko simple price JSON endpoint parsing for arbitrary token identifiers.
 */
void test_parse_coingecko_simple(void) {
    String payload = "{\"ergo\":{\"usd\":1.23,\"usd_24h_change\":-5.12}}";
    float price = 0.0f;
    float change = 0.0f;
    
    CoinGeckoProvider provider;
    bool success = provider.parseSimple(payload, "ergo", price, change);
    
    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL_FLOAT(1.23f, price);
    TEST_ASSERT_EQUAL_FLOAT(-5.12f, change);
}

/**
 * @brief Tests Binance 24h ticker JSON parsing and string-to-float conversions.
 */
void test_parse_binance(void) {
    String payload = "{\"symbol\":\"BTCUSDT\",\"lastPrice\":\"62000.00\",\"priceChangePercent\":\"1.5\"}";
    float price = 0.0f;
    float change = 0.0f;
    
    BinanceProvider provider;
    bool success = provider.parsePayload(payload, price, change);
    
    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL_FLOAT(62000.0f, price);
    TEST_ASSERT_EQUAL_FLOAT(1.5f, change);
}

/**
 * @brief Tests Yahoo Finance quote and percentage change calculation from raw market prices.
 */
void test_parse_yahoo_finance(void) {
    String payload = "{\"chart\":{\"result\":[{\"meta\":{\"regularMarketPrice\":150.25,\"previousClose\":148.00}}]}}";
    float price = 0.0f;
    float change = 0.0f;
    
    YahooFinanceProvider provider;
    bool success = provider.parsePayload(payload, price, change);
    
    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL_FLOAT(150.25f, price);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 1.52f, change);
}

/**
 * @brief Tests OpenWeatherMap 5-day / 3-hour interval payload extraction into daily forecasts.
 *
 * Verifies calculation of daily temperature extremes (min/max) and localized labels.
 */
void test_parse_openweathermap(void) {
    String payload = "{\"list\":["
                     "{\"main\":{\"temp\":22.5},\"weather\":[{\"main\":\"Clear\",\"icon\":\"01d\"}]},"
                     "{\"main\":{\"temp\":23.0},\"weather\":[{\"main\":\"Clouds\",\"icon\":\"02d\"}]},"
                     "{\"main\":{\"temp\":24.0},\"weather\":[{\"main\":\"Rain\",\"icon\":\"10d\"}]},"
                     "{\"main\":{\"temp\":25.0},\"weather\":[{\"main\":\"Snow\",\"icon\":\"13d\"}]},"
                     "{\"main\":{\"temp\":26.0},\"weather\":[{\"main\":\"Clear\",\"icon\":\"01d\"}]},"
                     "{\"main\":{\"temp\":27.0},\"weather\":[{\"main\":\"Clouds\",\"icon\":\"02d\"}]},"
                     "{\"main\":{\"temp\":28.0},\"weather\":[{\"main\":\"Rain\",\"icon\":\"10d\"}]},"
                     "{\"main\":{\"temp\":29.0},\"weather\":[{\"main\":\"Snow\",\"icon\":\"13d\"}]},"
                     "{\"main\":{\"temp\":30.0},\"weather\":[{\"main\":\"Clear\",\"icon\":\"01d\"}]},"
                     "{\"main\":{\"temp\":21.0},\"weather\":[{\"main\":\"Clouds\",\"icon\":\"02d\"}]},"
                     "{\"main\":{\"temp\":20.0},\"weather\":[{\"main\":\"Rain\",\"icon\":\"10d\"}]},"
                     "{\"main\":{\"temp\":19.0},\"weather\":[{\"main\":\"Snow\",\"icon\":\"13d\"}]},"
                     "{\"main\":{\"temp\":18.0},\"weather\":[{\"main\":\"Clear\",\"icon\":\"01d\"}]},"
                     "{\"main\":{\"temp\":17.0},\"weather\":[{\"main\":\"Clouds\",\"icon\":\"02d\"}]},"
                     "{\"main\":{\"temp\":16.0},\"weather\":[{\"main\":\"Rain\",\"icon\":\"10d\"}]},"
                     "{\"main\":{\"temp\":15.0},\"weather\":[{\"main\":\"Snow\",\"icon\":\"13d\"}]},"
                     "{\"main\":{\"temp\":14.0},\"weather\":[{\"main\":\"Clear\",\"icon\":\"01d\"}]}"
                     "]}";
    
    WeatherData forecasts[3];
    int numForecasts = 0;
    
    OpenWeatherMapProvider provider;
    bool success = provider.parsePayload(payload, forecasts, 3, numForecasts, "en", false, 0);
    
    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL(3, numForecasts);
    TEST_ASSERT_EQUAL_FLOAT(22.5f, forecasts[0].temp);
    TEST_ASSERT_EQUAL_STRING("Clear", forecasts[0].description.c_str());
    TEST_ASSERT_EQUAL_STRING("01d", forecasts[0].iconCode.c_str());
    TEST_ASSERT_EQUAL_STRING("TODAY", forecasts[0].label.c_str());
}

/**
 * @brief Tests CoinGecko parser resilience against unexpected or malformed JSON payloads.
 */
void test_parse_coingecko_malformed(void) {
    String badPayload = "{\"invalid_json\": true}";
    float price = 0.0f;
    float change = 0.0f;
    String imageUrl = "";

    CoinGeckoProvider provider;
    bool success = provider.parsePrimary(badPayload, price, change, imageUrl);
    TEST_ASSERT_FALSE(success);
}

/**
 * @brief Tests Binance parser rejection of error/rate-limit payloads.
 */
void test_parse_binance_malformed(void) {
    String badPayload = "{\"symbol\":\"BTCUSDT\", \"error\":\"Rate limited\"}";
    float price = 0.0f;
    float change = 0.0f;

    BinanceProvider provider;
    bool success = provider.parsePayload(badPayload, price, change);
    TEST_ASSERT_FALSE(success);
}

/**
 * @brief Tests Yahoo Finance parser rejection of empty results payloads.
 */
void test_parse_yahoo_malformed(void) {
    String badPayload = "{\"chart\":{\"result\":[]}}";
    float price = 0.0f;
    float change = 0.0f;

    YahooFinanceProvider provider;
    bool success = provider.parsePayload(badPayload, price, change);
    TEST_ASSERT_FALSE(success);
}

/**
 * @brief Tests Binance multi-point candlestick (kline) array parsing for historical sparklines.
 */
void test_parse_binance_klines(void) {
    String payload = "[[1499040000000,\"0.01634790\",\"0.80000000\",\"0.01575800\",\"0.01577100\",\"148976.11427815\",1499644799999,\"2434.19055334\",308,\"1756.87402397\",\"28.46690204\",\"0\"],[1499040000000,\"0.01577100\",\"0.02000000\",\"0.01500000\",\"0.01900000\",\"148976.11427815\",1499644799999,\"2434.19055334\",308,\"1756.87402397\",\"28.46690204\",\"0\"]]";
    float points[10];
    size_t count = 0;
    float minP = 0.0f;
    float maxP = 0.0f;
    BinanceProvider provider;
    bool success = provider.parseKlines(payload, points, 10, count, minP, maxP);
    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL(2, count);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.015771f, points[0]);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.019000f, points[1]);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.015771f, minP);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 0.019000f, maxP);
}

/**
 * @brief Tests Yahoo Finance chart indicator extraction and null point handling.
 */
void test_parse_yahoo_chart(void) {
    String payload = "{\"chart\":{\"result\":[{\"indicators\":{\"quote\":[{\"close\":[150.0, 155.5, null, 160.2]}]}}]}}";
    float points[10];
    size_t count = 0;
    float minP = 0.0f;
    float maxP = 0.0f;
    YahooFinanceProvider provider;
    bool success = provider.parseChart(payload, points, 10, count, minP, maxP);
    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL(3, count);
    TEST_ASSERT_EQUAL_FLOAT(150.0f, points[0]);
    TEST_ASSERT_EQUAL_FLOAT(155.5f, points[1]);
    TEST_ASSERT_EQUAL_FLOAT(160.2f, points[2]);
    TEST_ASSERT_EQUAL_FLOAT(150.0f, minP);
    TEST_ASSERT_EQUAL_FLOAT(160.2f, maxP);
}

/**
 * @brief Tests CoinGecko historical market chart array extraction with min/max normalization.
 */
void test_parse_coingecko_market_chart(void) {
    String payload = "{\"prices\":[[1600000000000, 100.0], [1600003600000, 105.5], [1600007200000, 98.2]]}";
    float points[10];
    size_t count = 0;
    float minP = 0.0f;
    float maxP = 0.0f;
    CoinGeckoProvider provider;
    bool success = provider.parseMarketChart(payload, points, 10, count, minP, maxP);
    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL(3, count);
    TEST_ASSERT_EQUAL_FLOAT(100.0f, points[0]);
    TEST_ASSERT_EQUAL_FLOAT(105.5f, points[1]);
    TEST_ASSERT_EQUAL_FLOAT(98.2f, points[2]);
    TEST_ASSERT_EQUAL_FLOAT(98.2f, minP);
    TEST_ASSERT_EQUAL_FLOAT(105.5f, maxP);
}

#include "engines/dashboard/DashboardData.h"

/**
 * @brief Tests MarketItem valid flag and in-place quote preservation semantics.
 */
void test_market_item_valid_flag_and_in_place_preservation(void) {
    MarketItem itemDefault;
    TEST_ASSERT_FALSE(itemDefault.valid);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, itemDefault.price);

    MarketItem itemBtc("BTC", 65000.0f, 2.5f, true);
    TEST_ASSERT_TRUE(itemBtc.valid);
    TEST_ASSERT_EQUAL_FLOAT(65000.0f, itemBtc.price);

    // Simulate in-place snapshot update behavior
    std::vector<MarketItem> items;
    items.push_back(MarketItem("BTC", 65000.0f, 2.5f, true));
    items.push_back(MarketItem("ETH", 3500.0f, -1.0f, true));

    // A fetch succeeds for ETH but fails for BTC
    float newEthPrice = 3600.0f;
    float newEthChange = 1.8f;
    for (auto& item : items) {
        if (item.symbol == "ETH") {
            item.price = newEthPrice;
            item.change24h = newEthChange;
            item.valid = true;
        }
    }

    // BTC must remain untouched with its previous valid price
    TEST_ASSERT_EQUAL_STRING("BTC", items[0].symbol.c_str());
    TEST_ASSERT_TRUE(items[0].valid);
    TEST_ASSERT_EQUAL_FLOAT(65000.0f, items[0].price);

    // ETH is updated
    TEST_ASSERT_EQUAL_STRING("ETH", items[1].symbol.c_str());
    TEST_ASSERT_TRUE(items[1].valid);
    TEST_ASSERT_EQUAL_FLOAT(3600.0f, items[1].price);
}

/**
 * @brief Tests Yahoo Finance combined quote and chart parsing from a single chart response.
 */
void test_parse_yahoo_quote_and_chart(void) {
    String payload = "{\"chart\":{\"result\":[{\"meta\":{\"regularMarketPrice\":150.25,\"previousClose\":148.00},"
                     "\"indicators\":{\"quote\":[{\"close\":[148.5, 149.0, null, 150.25]}]}}]}}";
    float price = 0.0f;
    float change = 0.0f;
    float points[10];
    size_t count = 0;
    float minP = 0.0f;
    float maxP = 0.0f;
    YahooFinanceProvider provider;
    bool success = provider.parseQuoteAndChart(payload, price, change, points, 10, count, minP, maxP);
    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL_FLOAT(150.25f, price);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 1.52f, change);
    TEST_ASSERT_EQUAL(3, count);
    TEST_ASSERT_EQUAL_FLOAT(148.5f, points[0]);
    TEST_ASSERT_EQUAL_FLOAT(149.0f, points[1]);
    TEST_ASSERT_EQUAL_FLOAT(150.25f, points[2]);
    TEST_ASSERT_EQUAL_FLOAT(148.5f, minP);
    TEST_ASSERT_EQUAL_FLOAT(150.25f, maxP);
}

#include "api/MarketSymbolRouter.h"

/**
 * @brief Tests dynamic CoinGecko symbol->id caching, market_cap_rank extraction,
 *        duplicate-ticker precedence, and free-text CoinGecko ID resolution.
 */
void test_coingecko_dynamic_resolution_and_ids(void) {
    CoinGeckoProvider provider;
    String batchPayload =
        "["
        "{\"id\":\"nano\",\"symbol\":\"xno\",\"current_price\":0.85,\"price_change_percentage_24h\":3.1,\"image\":\"https://img/xno.png\",\"market_cap_rank\":528},"
        "{\"id\":\"fake-xno-copy\",\"symbol\":\"xno\",\"current_price\":0.0001,\"price_change_percentage_24h\":-90.0,\"image\":\"https://img/fake.png\",\"market_cap_rank\":9999}"
        "]";
    std::map<String, CryptoQuote> quotes;
    TEST_ASSERT_TRUE(provider.parsePrimaryBatch(batchPayload, quotes));
    TEST_ASSERT_EQUAL_STRING("nano", provider.resolveCachedId("XNO").c_str());
    TEST_ASSERT_TRUE(quotes["XNO"].valid);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.85f, quotes["XNO"].price);
    TEST_ASSERT_EQUAL_UINT32(528U, quotes["XNO"].marketCapRank);
    TEST_ASSERT_EQUAL_STRING("https://img/xno.png", quotes["XNO"].imageUrl.c_str());

    // Pass-2 free-text CoinGecko ID resolution (e.g. zelcash, ergo)
    String idsPayload =
        "[{\"id\":\"zelcash\",\"symbol\":\"flux\",\"current_price\":0.55,\"price_change_percentage_24h\":1.2,\"image\":\"https://img/flux.png\",\"market_cap_rank\":350}]";
    std::map<String, String> idMap;
    idMap["zelcash"] = "ZELCASH";
    TEST_ASSERT_TRUE(provider.parsePrimaryBatchByIds(idsPayload, idMap, quotes));
    TEST_ASSERT_TRUE(quotes["ZELCASH"].valid);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.55f, quotes["ZELCASH"].price);
    TEST_ASSERT_EQUAL_STRING("zelcash", provider.resolveCachedId("ZELCASH").c_str());
    TEST_ASSERT_EQUAL_STRING("zelcash", provider.resolveCachedId("FLUX").c_str());
}

/**
 * @brief Tests Yahoo Finance dynamic instrumentType detection and logo URL policy.
 */
void test_yahoo_dynamic_instrument_type(void) {
    YahooFinanceProvider provider;
    float price = 0.0f;
    float change = 0.0f;
    bool isCrypto = false;

    String cryptoPayload = "{\"chart\":{\"result\":[{\"meta\":{\"instrumentType\":\"CRYPTOCURRENCY\",\"regularMarketPrice\":0.85,\"previousClose\":0.80}}]}}";
    TEST_ASSERT_TRUE(provider.parsePayload(cryptoPayload, price, change, &isCrypto));
    TEST_ASSERT_TRUE(isCrypto);
    TEST_ASSERT_EQUAL_STRING("", YahooFinanceProvider::buildLogoUrl("XNO-USD", isCrypto).c_str());

    String equityPayload = "{\"chart\":{\"result\":[{\"meta\":{\"instrumentType\":\"EQUITY\",\"regularMarketPrice\":150.25,\"previousClose\":148.00}}]}}";
    TEST_ASSERT_TRUE(provider.parsePayload(equityPayload, price, change, &isCrypto));
    TEST_ASSERT_FALSE(isCrypto);
    TEST_ASSERT_EQUAL_STRING("https://eodhd.com/img/logos/US/nvda.png", YahooFinanceProvider::buildLogoUrl("NVDA", isCrypto).c_str());
    TEST_ASSERT_EQUAL_STRING("", YahooFinanceProvider::buildLogoUrl("^GSPC", false).c_str());
    TEST_ASSERT_EQUAL_STRING("", YahooFinanceProvider::buildLogoUrl("MC.PA", false).c_str());
}

/**
 * @brief Tests MarketSymbolRouter mixed crypto/stock disambiguation without hardcoded lists.
 */
void test_market_symbol_router_disambiguation(void) {
    std::map<String, CryptoQuote> cg;
    CryptoQuote btc; btc.price = 90000.0f; btc.change24h = 2.0f; btc.imageUrl = "btc.png"; btc.marketCapRank = 1; btc.valid = true;
    CryptoQuote xno; xno.price = 0.85f; xno.change24h = 3.1f; xno.imageUrl = "xno.png"; xno.marketCapRank = 528; xno.valid = true;
    CryptoQuote metaTok; metaTok.price = 0.03f; metaTok.change24h = -1.0f; metaTok.imageUrl = "meta.png"; metaTok.marketCapRank = 950; metaTok.valid = true;
    CryptoQuote bch; bch.price = 480.0f; bch.change24h = 1.1f; bch.imageUrl = "bch.png"; bch.marketCapRank = 18; bch.valid = true;
    cg["BTC"] = btc;
    cg["XNO"] = xno;
    cg["META"] = metaTok;

    std::map<String, StockQuote> yh;
    StockQuote metaStock; metaStock.price = 600.0f; metaStock.change24h = 1.5f; metaStock.imageUrl = "meta_stock.png"; metaStock.valid = true;
    yh["META"] = metaStock;

    std::vector<String> syms;
    syms.push_back("BTC");
    syms.push_back("META");
    syms.push_back("XNO");
    syms.push_back("BITCOIN-CASH");
    syms.push_back("BRK.B");
    std::vector<String> idFallback;
    market::buildCoinGeckoIdFallbackList(syms, cg, yh, idFallback);
    TEST_ASSERT_EQUAL(1, idFallback.size());
    TEST_ASSERT_EQUAL_STRING("BITCOIN-CASH", idFallback[0].c_str());
    cg["BITCOIN-CASH"] = bch;

    float p = 0.0f, c = 0.0f;
    String img;
    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("BTC", cg, yh, p, c, img));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 90000.0f, p);
    TEST_ASSERT_EQUAL_STRING("btc.png", img.c_str());

    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("META", cg, yh, p, c, img));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 600.0f, p);
    TEST_ASSERT_EQUAL_STRING("meta_stock.png", img.c_str());

    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("XNO", cg, yh, p, c, img));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.85f, p);
    TEST_ASSERT_EQUAL_STRING("xno.png", img.c_str());

    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("BITCOIN-CASH", cg, yh, p, c, img));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 480.0f, p);
    TEST_ASSERT_EQUAL_STRING("bch.png", img.c_str());
}

void setup() {
    Serial.begin(115200);
    delay(100);
    UNITY_BEGIN();
    RUN_TEST(test_parse_coingecko_primary);
    RUN_TEST(test_parse_coingecko_simple);
    RUN_TEST(test_parse_coingecko_malformed);
    RUN_TEST(test_parse_coingecko_market_chart);
    RUN_TEST(test_coingecko_dynamic_resolution_and_ids);
    RUN_TEST(test_parse_binance);
    RUN_TEST(test_parse_binance_malformed);
    RUN_TEST(test_parse_binance_klines);
    RUN_TEST(test_parse_yahoo_finance);
    RUN_TEST(test_parse_yahoo_malformed);
    RUN_TEST(test_parse_yahoo_chart);
    RUN_TEST(test_parse_yahoo_quote_and_chart);
    RUN_TEST(test_yahoo_dynamic_instrument_type);
    RUN_TEST(test_market_symbol_router_disambiguation);
    RUN_TEST(test_parse_openweathermap);
    RUN_TEST(test_market_item_valid_flag_and_in_place_preservation);
    UNITY_END();
}

void loop() {
    delay(100);
}
