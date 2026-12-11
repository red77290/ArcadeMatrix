#include "WeatherEngine.h"
#include "WebUiSyncEngine.h"
#include "renderers/WeatherLayout.h"
#include "../core/ConfigLoader.h"
#include "../core/I18n.h"
#include "../core/Logger.h"
#include "../core/NetworkBudget.h"
#include "../core/SDUtils.h"
#include "../core/SdLockGuard.h"
#include "../core/net/SecureHttpClient.h"
#include "../hal/BoardProfile.h"
#include "../hal/BuildCapabilities.h"
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_task_wdt.h>
#include <string.h>
#include <time.h>
#include "../api/OpenWeatherMapProvider.h"

#if defined(HARDWARE_PROFILE_ESP32_DEV)
#pragma GCC optimize("Os")
#endif

WeatherEngine::WeatherEngine() : matrix(nullptr) {
    activeSlide = 0;
    lastSlideChange = 0;
}

WeatherEngine::~WeatherEngine() {
#if AM_CAP_PSRAM_FEATURES
    // Destructor safety barrier (Anti-UAF):
    // In normal operation, shutdownForDestruction() has already succeeded on Core 0
    // and m_fetchExited is true (0 ms wait). If called directly or quarantined destruction
    // was bypassed, we must guarantee the worker is dead before deleting providers.
    if (m_fetchTask && !m_fetchExited.load(std::memory_order_acquire)) {
        m_stopFetch.store(true, std::memory_order_release);
        net::SecureHttpClient::abortSessionsOwnedBy(net::OWNER_WEATHER);
        while (!m_fetchExited.load(std::memory_order_acquire)) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        m_fetchTask = nullptr;
    }
#endif
    for (auto* provider : providers) {
        delete provider;
    }
    providers.clear();
}

EngineError WeatherEngine::initialize(EngineContext* context, const EngineConfig* config) {
    matrix = context ? context->getSurface() : nullptr;
    if (!matrix) return EngineError::InitializationFailed;
    m_hasPsram = context->hasPsram();
    textColor = matrix->color565(255, 255, 255);
    shadowColor = matrix->color565(0, 0, 0);
    
    // Add default provider
    addProvider(new OpenWeatherMapProvider());

    if (config) {
        onConfigChanged(config);
    } else {
        // Fallback: query active instance from global config
        extern ConfigLoader config;
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        for (const auto& inst : guard->instances) {
            if (inst.engine_id == "weather") {
                onConfigChanged(&inst.config);
                break;
            }
        }
    }
    
    return EngineError::OK;
}

namespace {
WeatherEngine::FetchState g_fetchState{ false, 0, 0, "not started" };
uint32_t g_lastAttemptMs = 0;
}

bool WeatherEngine::needsTlsFetch() const {
    // OpenWeatherMap forecast uses plain HTTP (zero mbedTLS, zero DMA teardown).
    return false;
}

bool WeatherEngine::evictOnInactiveLowMemory() const {
#if defined(ESP32) && !defined(UNIT_TEST)
    return BoardProfile::current().isStorageAvailable() && (sdMutex != nullptr);
#else
    return true;
#endif
}

bool WeatherEngine::needsRefresh() const {
    if (config_api_key.isEmpty() || config_city.isEmpty()) {
        return false;
    }
    const uint32_t now = millis();
    const uint32_t last = lastFetchTime.load(std::memory_order_relaxed);
    if (m_validData.load(std::memory_order_acquire) && last != 0 && (now - last < 900000UL)) {
        return false; // Cache fresh (< 15 min)
    }
    if ((last != 0 && (now - last < 60000UL)) ||
        (g_lastAttemptMs != 0 && (now - g_lastAttemptMs < 60000UL))) {
        return false; // 60s failure backoff (persists across low-memory evictions)
    }
    return true;
}

namespace {
struct WeatherSdDayRecord {
    char label[16];
    char labelLong[24];
    char description[20];
    char descriptionLong[36];
    char iconCode[8];
    float temp;
    float tempMin;
    float tempMax;
};

struct WeatherSdCacheFile {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    uint32_t epoch;
    char city[48];
    char units[16];
    char lang[8];
    WeatherSdDayRecord days[3];
};

static constexpr uint32_t WEATHER_SD_CACHE_MAGIC = 0x57544831U; // "WTH1"
static constexpr uint16_t WEATHER_SD_CACHE_VERSION = 1U;
static constexpr const char* WEATHER_SD_CACHE_PATH = "/weather_cache.bin";
static constexpr const char* WEATHER_SD_CACHE_TMP_PATH = "/weather_cache.bin.tmp";
} // namespace

bool WeatherEngine::loadFromSdCache() {
#if defined(ESP32) && !defined(UNIT_TEST)
    if (config_city.isEmpty() || !BoardProfile::current().isStorageAvailable() || sdMutex == nullptr) {
        return false;
    }
    WeatherSdCacheFile rec;
    memset(&rec, 0, sizeof(rec));
    {
        SdLockGuard guard(pdMS_TO_TICKS(500));
        if (!guard || !sd.exists(WEATHER_SD_CACHE_PATH)) {
            return false;
        }
        FsFile f = sd.open(WEATHER_SD_CACHE_PATH, FILE_OPEN_READ);
        if (!f) {
            return false;
        }
        const int rd = static_cast<int>(f.read(reinterpret_cast<uint8_t*>(&rec), sizeof(rec)));
        f.close();
        if (rd != static_cast<int>(sizeof(rec))) {
            return false;
        }
    }

    if (rec.magic != WEATHER_SD_CACHE_MAGIC || rec.version != WEATHER_SD_CACHE_VERSION ||
        rec.count == 0U || rec.count > MAX_FORECAST_DAYS) {
        return false;
    }
    rec.city[sizeof(rec.city) - 1U] = '\0';
    rec.units[sizeof(rec.units) - 1U] = '\0';
    rec.lang[sizeof(rec.lang) - 1U] = '\0';
    if (!config_city.equalsIgnoreCase(rec.city) ||
        !config_units.equalsIgnoreCase(rec.units) ||
        !config_lang.equalsIgnoreCase(rec.lang)) {
        return false;
    }

    const time_t nowEpoch = time(nullptr);
    bool withinFreshWindow = false;
    if (nowEpoch > 1600000000 && rec.epoch > 1600000000U) {
        const int64_t ageSec = static_cast<int64_t>(nowEpoch) - static_cast<int64_t>(rec.epoch);
        if (ageSec < 0 || ageSec > 10800) {
            return false; // Older than 3 hours: expire cache
        }
        withinFreshWindow = (ageSec < 900); // < 15 min: skip redundant HTTP fetch
    }

    const uint8_t back = m_activeBuf.load(std::memory_order_relaxed) ^ 1;
    for (uint16_t i = 0U; i < rec.count; ++i) {
        rec.days[i].label[sizeof(rec.days[i].label) - 1U] = '\0';
        rec.days[i].labelLong[sizeof(rec.days[i].labelLong) - 1U] = '\0';
        rec.days[i].description[sizeof(rec.days[i].description) - 1U] = '\0';
        rec.days[i].descriptionLong[sizeof(rec.days[i].descriptionLong) - 1U] = '\0';
        rec.days[i].iconCode[sizeof(rec.days[i].iconCode) - 1U] = '\0';
        WeatherData& d = m_forecastBuf[back][i];
        d.label = rec.days[i].label;
        d.labelLong = rec.days[i].labelLong;
        d.description = rec.days[i].description;
        d.descriptionLong = rec.days[i].descriptionLong;
        d.iconCode = rec.days[i].iconCode;
        d.temp = rec.days[i].temp;
        d.temp_min = rec.days[i].tempMin;
        d.temp_max = rec.days[i].tempMax;
    }
    m_forecastCount[back] = static_cast<uint8_t>(rec.count);
    m_activeBuf.store(back, std::memory_order_release);
    m_validData.store(true, std::memory_order_release);
    m_newData.store(true, std::memory_order_release);
    if (withinFreshWindow) {
        const uint32_t nowMs = millis();
        lastFetchTime.store(nowMs != 0U ? nowMs : 1U, std::memory_order_relaxed);
    }
    LOGI("WeatherEngine", "Restored %u cached forecast days from %s (fresh=%d)",
         static_cast<unsigned>(rec.count), WEATHER_SD_CACHE_PATH, withinFreshWindow ? 1 : 0);
    return true;
#else
    return false;
#endif
}

void WeatherEngine::saveToSdCache(const WeatherData days[], int count) const {
#if defined(ESP32) && !defined(UNIT_TEST)
    if (!days || count <= 0 || config_city.isEmpty() || !BoardProfile::current().isStorageAvailable() || sdMutex == nullptr) {
        return;
    }
    WeatherSdCacheFile rec;
    memset(&rec, 0, sizeof(rec));
    rec.magic = WEATHER_SD_CACHE_MAGIC;
    rec.version = WEATHER_SD_CACHE_VERSION;
    const int capped = (count < MAX_FORECAST_DAYS) ? count : MAX_FORECAST_DAYS;
    rec.count = static_cast<uint16_t>(capped);
    const time_t nowEpoch = time(nullptr);
    rec.epoch = (nowEpoch > 1600000000) ? static_cast<uint32_t>(nowEpoch) : 0U;
    strlcpy(rec.city, config_city.c_str(), sizeof(rec.city));
    strlcpy(rec.units, config_units.c_str(), sizeof(rec.units));
    strlcpy(rec.lang, config_lang.c_str(), sizeof(rec.lang));
    for (int i = 0; i < capped; ++i) {
        strlcpy(rec.days[i].label, days[i].label.c_str(), sizeof(rec.days[i].label));
        strlcpy(rec.days[i].labelLong, days[i].labelLong.c_str(), sizeof(rec.days[i].labelLong));
        strlcpy(rec.days[i].description, days[i].description.c_str(), sizeof(rec.days[i].description));
        strlcpy(rec.days[i].descriptionLong, days[i].descriptionLong.c_str(), sizeof(rec.days[i].descriptionLong));
        strlcpy(rec.days[i].iconCode, days[i].iconCode.c_str(), sizeof(rec.days[i].iconCode));
        rec.days[i].temp = days[i].temp;
        rec.days[i].tempMin = days[i].temp_min;
        rec.days[i].tempMax = days[i].temp_max;
    }

    SdLockGuard guard(pdMS_TO_TICKS(500));
    if (!guard) {
        return;
    }
    FsFile f = sd.open(WEATHER_SD_CACHE_TMP_PATH, FILE_OPEN_WRITE);
    if (!f) {
        return;
    }
    const size_t written = f.write(reinterpret_cast<const uint8_t*>(&rec), sizeof(rec));
    f.flush();
    f.close();
    if (written == sizeof(rec)) {
        if (sd.exists(WEATHER_SD_CACHE_PATH)) {
            sd.remove(WEATHER_SD_CACHE_PATH);
        }
        if (!sd.rename(WEATHER_SD_CACHE_TMP_PATH, WEATHER_SD_CACHE_PATH)) {
            sd.remove(WEATHER_SD_CACHE_TMP_PATH);
        }
    } else {
        sd.remove(WEATHER_SD_CACHE_TMP_PATH);
    }
#else
    (void)days;
    (void)count;
#endif
}

void WeatherEngine::prefetchData() {
    if (!needsRefresh()) return;
    if (WiFi.status() != WL_CONNECTED) return;
    esp_task_wdt_reset();
    fetchOnce();
    esp_task_wdt_reset();
}

void WeatherEngine::activate() {
    requestRedraw();
    if (config_api_key.isEmpty() || config_city.isEmpty()) {
        extern ConfigLoader config;
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        for (const auto& inst : guard->instances) {
            if (inst.engine_id == "weather") {
                onConfigChanged(&inst.config);
                break;
            }
        }
    }
    if (!m_validData.load(std::memory_order_acquire)) {
        (void)loadFromSdCache();
    }
    if (m_hasPsram) {
        m_stopFetch.store(false, std::memory_order_release);
        startFetchTask();
    } else if (needsRefresh() &&
               WiFi.status() == WL_CONNECTED &&
               !WebUiSyncEngine::isRequested() &&
               !NetworkBudget::isOtaUpdateActive()) {
        // Plain HTTP filtered stream (~8 KB transient, 0 TLS, 0 DMA teardown): refresh directly
        // on cold-path slot entry without pinning an 8 KB FreeRTOS task stack on esp32dev.
        esp_task_wdt_reset();
        fetchOnce();
        esp_task_wdt_reset();
    }
}

void WeatherEngine::update(EngineContext* context) {
    (void)context;
    const uint8_t buf = m_activeBuf.load(std::memory_order_acquire);
    const int days = (int)m_forecastCount[buf];
    const bool haveData = m_validData.load(std::memory_order_acquire) && days > 0;

    if (m_newData.exchange(false, std::memory_order_acq_rel)) {
        activeSlide = 0;                 // a fresh forecast starts again at today
        lastSlideChange = millis();
        requestRedraw();
    }
    if (!haveData) requestRedraw();   // keep the notice alive until the first forecast lands

    if (matrix) {
        const uint32_t extGen = matrix->externalDrawGeneration();
        if (extGen != m_lastExternalDrawGen) {
            m_lastExternalDrawGen = extGen;
            requestRedraw();
        }
    }
    if (haveData && days > 1 && millis() - lastSlideChange >= slideDurationMs) {
        activeSlide = (activeSlide + 1) % days;
        lastSlideChange = millis();
        requestRedraw();
    }
}

void WeatherEngine::render(EngineContext* context) {
    if (context && context->getSurface()) {
        matrix = context->getSurface();
    }
    if (!matrix || m_redrawFrames == 0) {
        m_presented = false;
        return;
    }
    m_redrawFrames--;

    matrix->fillScreen(0);
    const uint8_t buf = m_activeBuf.load(std::memory_order_acquire);
    const int days = (int)m_forecastCount[buf];
    const bool haveData = m_validData.load(std::memory_order_acquire) && days > 0;

    if (haveData) {
        drawForecast(m_forecastBuf[buf][activeSlide % days]);
    } else {
        matrix->setFont(nullptr);
        matrix->setTextSize((matrix->width() >= 128) ? 2 : 1);
        matrix->setTextColor(matrix->color565(120, 170, 255));
        int16_t bx, by; uint16_t bw, bh;
        const char* msg = I18n::getWeatherLoadingLabel(I18n::getLang());
        matrix->getTextBounds(msg, 0, 0, &bx, &by, &bw, &bh);
        matrix->setCursor((matrix->width() - (int)bw) / 2 - bx, (matrix->height() - (int)bh) / 2 - by);
        matrix->print(msg);
    }
    m_presented = true;
}

void WeatherEngine::deactivate() {
    // Non-blocking state transition on Core 1: signal abort and cooperative cancellation
    m_stopFetch.store(true, std::memory_order_release);
    net::SecureHttpClient::abortSessionsOwnedBy(net::OWNER_WEATHER);
}

bool WeatherEngine::shutdownForDestruction() {
    if (!m_fetchTask && m_fetchExited.load(std::memory_order_acquire)) {
        return true;
    }
    stopFetchTask();
    return m_fetchExited.load(std::memory_order_acquire);
}

void WeatherEngine::onConfigChanged(const EngineConfig* engineConfig) {
    if (!engineConfig) return;

    extern ConfigLoader config;
    ConfigSnapshotGuard guard = config.acquireSnapshot();
    String sysLang = guard->system.lang.length() > 0 ? guard->system.lang : "en";
    String sysUnits = guard->system.unit.equalsIgnoreCase("F") ? "imperial" : "metric";

    String newKey = engineConfig->getString("api_key", "");
    String newCity = engineConfig->getString("city", "");
    String rawLang = engineConfig->getString("lang", "system");
    m_followSystemLang = (rawLang.isEmpty() || rawLang.equalsIgnoreCase("system"));
    String newLang = m_followSystemLang ? sysLang : rawLang;
    String newUnits = engineConfig->getString("units", "system");
    if (newUnits.isEmpty() || newUnits.equalsIgnoreCase("system")) newUnits = sysUnits;
    
    if (newKey != config_api_key || !newCity.equalsIgnoreCase(config_city) ||
        !newLang.equalsIgnoreCase(config_lang) || !newUnits.equalsIgnoreCase(config_units)) {
        config_api_key = newKey;
        config_city = newCity;
        config_lang = newLang;
        config_units = newUnits;
        m_validData.store(false, std::memory_order_release);
        forceUpdate(); // Force fetch immediately with new settings
    }
    config_offset_x = engineConfig->getInt("weather_offset_x", 0);
    config_offset_y = engineConfig->getInt("weather_offset_y", 0);
    requestRedraw();
}

void WeatherEngine::addProvider(IWeatherProvider* provider) {
    if (provider) {
        providers.push_back(provider);
    }
}

void WeatherEngine::setCharacter(int characterId) {
    switch (characterId) {
        case 0: // CHAR_RYU
            textColor = matrix->color565(255, 255, 255); shadowColor = matrix->color565(200, 0, 0); break;
        case 1: // CHAR_MARIO
            textColor = matrix->color565(255, 0, 0); shadowColor = matrix->color565(0, 0, 200); break;
        case 2: // CHAR_MARCO
            textColor = matrix->color565(0, 255, 0); shadowColor = matrix->color565(200, 200, 0); break;
        case 3: // CHAR_MEGAMAN
            textColor = matrix->color565(0, 255, 255); shadowColor = matrix->color565(0, 0, 200); break;
        case 4: // CHAR_SPACE
            textColor = matrix->color565(0, 255, 0); shadowColor = matrix->color565(255, 255, 255); break;
        case 5: // CHAR_BUB
            textColor = matrix->color565(255, 255, 0); shadowColor = matrix->color565(0, 200, 0); break;
        default:
            textColor = matrix->color565(255, 255, 255); shadowColor = matrix->color565(0, 0, 0); break;
    }
}

WeatherEngine::FetchState WeatherEngine::fetchState() {
    WeatherEngine::FetchState s = g_fetchState;
    s.lastAttemptAgeS = g_lastAttemptMs ? (millis() - g_lastAttemptMs) / 1000 : 0;
    return s;
}

void WeatherEngine::startFetchTask() {
    // On non-PSRAM boards (esp32dev), Weather fetches exclusively in DisplayRuntime's
    // DMA-released prefetchData() window — never pin an 8 KB task stack alongside HUB75 DMA.
    if (!m_hasPsram) {
        return;
    }
#if AM_CAP_PSRAM_FEATURES
    if (m_fetchTask) {
        m_stopFetch.store(false, std::memory_order_release);
        return;
    }
    m_stopFetch.store(false, std::memory_order_release);
    m_fetchExited.store(false, std::memory_order_release);
    if (xTaskCreatePinnedToCore(fetchTaskEntry, "weather_fetch", 8192, this, 1, &m_fetchTask, 0) != pdPASS) {
        m_fetchTask = nullptr;
        m_fetchExited.store(true, std::memory_order_release);
        LOGW("WeatherEngine", "fetch task did not start; falling back to no updates");
    }
#endif
}

void WeatherEngine::stopFetchTask() {
#if AM_CAP_PSRAM_FEATURES
    if (m_fetchTask) {
        m_stopFetch.store(true, std::memory_order_release);
        net::SecureHttpClient::abortSessionsOwnedBy(net::OWNER_WEATHER);
        for (int i = 0; i < 30 && !m_fetchExited.load(std::memory_order_acquire); i++) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (m_fetchExited.load(std::memory_order_acquire)) {
            m_fetchTask = nullptr;
        } else {
            LOGW("WeatherEngine", "fetch task did not exit within 300ms cooperative window");
        }
    }
#endif
}

void WeatherEngine::fetchTaskEntry(void* arg) {
#if AM_CAP_PSRAM_FEATURES
    auto* self = static_cast<WeatherEngine*>(arg);
    while (!self->m_stopFetch.load(std::memory_order_acquire)) {
        self->fetchOnce();
        for (int i = 0; i < 50 && !self->m_stopFetch.load(std::memory_order_acquire); i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    self->m_fetchTask = nullptr;
    self->m_fetchExited.store(true, std::memory_order_release);
    vTaskDelete(nullptr);
#else
    (void)arg;
#endif
}

void WeatherEngine::fetchOnce() {
    updateWeather(config_api_key, config_city, config_units);
}

void WeatherEngine::updateWeather(const String& apiKey, const String& city, const String& units) {
    if (apiKey.isEmpty() || city.isEmpty()) {
        static unsigned long lastWarn = 0;
        if (millis() - lastWarn > 10000) {
            LOGW("WeatherEngine", "Cannot fetch weather: API Key ('%s') or City ('%s') is missing!", apiKey.c_str(), city.c_str());
            strlcpy(g_fetchState.lastError, "no api key or city", sizeof(g_fetchState.lastError));
            lastWarn = millis();
        }
        return;
    }
    if (WiFi.status() != WL_CONNECTED) {
        static unsigned long lastWarnWifi = 0;
        if (millis() - lastWarnWifi > 10000) {
            LOGW("WeatherEngine", "Cannot fetch weather: Wi-Fi not connected!");
            strlcpy(g_fetchState.lastError, "wifi down", sizeof(g_fetchState.lastError));
            lastWarnWifi = millis();
        }
        return;
    }
    
    // Sync with system language only when configured to follow "system" (and keep existing data
    // visible until the replacement forecast succeeds instead of flashing the loading notice).
    if (m_followSystemLang) {
        extern ConfigLoader config;
        ConfigSnapshotGuard guard = config.acquireSnapshot();
        String sysLang = guard->system.lang.length() > 0 ? guard->system.lang : "en";
        if (!sysLang.equalsIgnoreCase(config_lang)) {
            config_lang = sysLang;
            lastFetchTime.store(0, std::memory_order_relaxed);
        }
    }

    // Only update every 15 minutes on success, or retry every 30 seconds on failure.
    uint32_t interval = m_validData.load(std::memory_order_acquire) ? 900000 : 30000;
    const uint32_t lastFetch = lastFetchTime.load(std::memory_order_relaxed);
    if (lastFetch > 0 && millis() - lastFetch < interval) return;

    // Set lastFetchTime immediately so we don't spam the API on failure
    const uint32_t now = millis();
    lastFetchTime.store(now != 0U ? now : 1U, std::memory_order_relaxed);
    g_lastAttemptMs = now;
    strlcpy(g_fetchState.lastError, "fetching", sizeof(g_fetchState.lastError));

    String reqLang = config_lang;
    if (reqLang.length() == 0) reqLang = "en";
    
    WeatherData fresh[MAX_FORECAST_DAYS];
    int freshCount = 0;
    bool fetched = false;
    for (IWeatherProvider* provider : providers) {
        if (provider->fetchForecast(apiKey, city, reqLang, units, fresh, MAX_FORECAST_DAYS, freshCount)) {
            fetched = true;
            break;
        }
    }

    if (fetched && freshCount > 0) {
        // Fill the buffer the render loop is not reading, then publish it with one release store.
        const uint8_t back = m_activeBuf.load(std::memory_order_relaxed) ^ 1;
        int n = 0;
        for (int i = 0; i < freshCount && i < MAX_FORECAST_DAYS; i++) m_forecastBuf[back][n++] = fresh[i];
        m_forecastCount[back] = (uint8_t)n;
        m_activeBuf.store(back, std::memory_order_release);
        m_validData.store(true, std::memory_order_release);
        m_newData.store(true, std::memory_order_release);
        g_fetchState.valid = true;
        g_fetchState.days = (uint8_t)freshCount;
        strlcpy(g_fetchState.lastError, "ok", sizeof(g_fetchState.lastError));
        saveToSdCache(fresh, n);
        LOGI("WeatherEngine", "Success! Parsed %d forecast days in %s units.", n, units.c_str());
    } else {
        strlcpy(g_fetchState.lastError, "fetch failed", sizeof(g_fetchState.lastError));
        LOGE("WeatherEngine", "Error: Failed to parse weather data or 0 forecast entries parsed.");
    }
}


bool WeatherEngine::loop() {
    update(nullptr);
    render(nullptr);
    return m_presented;
}

void WeatherEngine::drawForecast(const WeatherData& data) {
    // Drawn by the shared weather page layout ("90°F", high above low in °F, icon | day + condition |
    // temperatures).
    weather_layout::Page page;
    const bool fahrenheit = config_units.equalsIgnoreCase("imperial") || config_units.equalsIgnoreCase("fahrenheit") ||
                            config_units.equalsIgnoreCase("f");
    page.icon = data.iconCode.c_str();
    strlcpy(page.label, data.label.c_str(), sizeof(page.label));
    strlcpy(page.labelLong, data.labelLong.c_str(), sizeof(page.labelLong));
    strlcpy(page.desc, data.description.c_str(), sizeof(page.desc));
    strlcpy(page.descLong, data.descriptionLong.c_str(), sizeof(page.descLong));
    weather_layout::setRange(page, data.temp_min, data.temp_max, fahrenheit);
    weather_layout::draw(matrix, page, config_offset_x, config_offset_y, shadowColor);
}

EngineDescriptor WeatherEngineDescriptorHandler::getDescriptor() const {
    EngineDescriptor desc_weather;
    desc_weather.metadata = {"weather", "Weather", "info", FIRMWARE_VERSION};
    desc_weather.capabilities.realtime = false;
    desc_weather.requirements.needsAudio = false;
    desc_weather.requirements.needsNetwork = true;
    desc_weather.requirements.needsTls = false;
    desc_weather.requirements.targetFps = 30;
    desc_weather.requirements.supportsSingleBuffer = true;
    desc_weather.requirements.internalPersistentBytes = 4000;
    desc_weather.requirements.internalContiguousBytes = 8192;
    static constexpr FieldTableEntry kFields[] = {
        ConfigField("api_key", ConfigType::STRING, "API Key", "OpenWeatherMap API Key", "", false, "", "", "", "", "", false, "", ValidationPolicy::Accept),
        ConfigField("city", ConfigType::STRING, "City", "City (e.g. Paris,FR or for US: Tucson,AZ,US)", "Paris,FR", true, "", "", "", "", "", false, "", ValidationPolicy::Accept),
        ConfigField("units", ConfigType::ENUM, "Units", "Temperature unit (°C or °F)", "system", false, "", "", "", "system:System (General),metric:Celsius (°C),imperial:Fahrenheit (°F)", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("lang", ConfigType::ENUM, "Language", "Weather description language", "system", false, "", "", "", "system:System (General),en:English,fr:Français,es:Español,de:Deutsch,it:Italiano", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("weather_offset_x", ConfigType::INTEGER, "Offset X", "Horizontal pixel shift", "0", false, "-64", "64", "1", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("weather_offset_y", ConfigType::INTEGER, "Offset Y", "Vertical pixel shift", "0", false, "-32", "32", "1", "", "", false, "", ValidationPolicy::Clamp)
    };
    desc_weather.schema.fields.assign(kFields, kFields + (sizeof(kFields) / sizeof(kFields[0])));
    desc_weather.factory = []() { return std::unique_ptr<IEngine>(new WeatherEngine()); };
    return desc_weather;
}

