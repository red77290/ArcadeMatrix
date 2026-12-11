#include "OpenWeatherMapProvider.h"
#include "../core/Logger.h"
#include "../core/SpiRamJsonDocument.h"
#include "core/I18n.h"

void OpenWeatherMapProvider::buildForecastFilter(JsonDocument& filter) {
    JsonObject listItem = filter["list"].createNestedObject();
    listItem["main"]["temp"] = true;
    listItem["main"]["temp_min"] = true;
    listItem["main"]["temp_max"] = true;
    JsonObject weatherItem = listItem["weather"].createNestedObject();
    weatherItem["main"] = true;
    weatherItem["description"] = true;
    weatherItem["icon"] = true;
}

bool OpenWeatherMapProvider::fetchForecast(const String& apiKey, const String& city, const String& lang, const String& units, WeatherData outForecasts[], int maxDays, int& outNumForecasts) {
    HTTPClient http;
    String reqLang = lang.length() > 0 ? lang : "en";
    String reqUnits = (units.equalsIgnoreCase("imperial") || units.equalsIgnoreCase("fahrenheit") || units.equalsIgnoreCase("f")) ? "imperial" : "metric";
    
    String encodedCity = city;
    encodedCity.trim();
    encodedCity.replace(" ", "%20");
    
    // Request only 24 three-hour slots (3 days) over plain HTTP/1.0 and stream-parse with an
    // ArduinoJson filter so esp32dev never allocates a ~18 KB String + 32 KB JsonDocument (~50 KB).
    String url = "http://api.openweathermap.org/data/2.5/forecast?q=" + encodedCity +
                 "&units=" + reqUnits + "&cnt=24&appid=" + apiKey + "&lang=" + reqLang;
    
    http.useHTTP10(true);
    http.setConnectTimeout(1500);
    http.setTimeout(2500);
    if (!http.begin(url)) {
        return false;
    }
    int httpCode = http.GET();
    
    if (httpCode == 200) {
        StaticJsonDocument<256> filter;
        buildForecastFilter(filter);

        SpiRamJsonDocument doc(8192);
        Stream& stream = http.getStream();
        DeserializationError error = deserializeJson(doc, stream, DeserializationOption::Filter(filter));
        http.end();
        if (error) {
            LOGW("OpenWeatherMap", "Filtered stream JSON error: %s", error.c_str());
            return false;
        }

        struct tm timeinfo;
        bool haveTime = getLocalTime(&timeinfo, 0);
        int currentWday = haveTime ? timeinfo.tm_wday : 0;
        return extractForecasts(doc, outForecasts, maxDays, outNumForecasts, reqLang, haveTime, currentWday);
    }
    LOGW("OpenWeatherMap", "HTTP GET failed (code=%d)", httpCode);
    http.end();
    return false;
}

bool OpenWeatherMapProvider::parsePayload(const String& payload, WeatherData outForecasts[], int maxDays, int& outNumForecasts, const String& lang, bool haveTime, int currentWday) {
    StaticJsonDocument<256> filter;
    buildForecastFilter(filter);

    SpiRamJsonDocument doc(8192);
    DeserializationError error = deserializeJson(doc, payload, DeserializationOption::Filter(filter));
    if (error) {
        return false;
    }
    return extractForecasts(doc, outForecasts, maxDays, outNumForecasts, lang, haveTime, currentWday);
}

bool OpenWeatherMapProvider::extractForecasts(const JsonDocument& doc, WeatherData outForecasts[], int maxDays, int& outNumForecasts, const String& lang, bool haveTime, int currentWday) {
    (void)haveTime;
    if (doc["list"].is<JsonArrayConst>()) {
        JsonArrayConst list = doc["list"].as<JsonArrayConst>();
        const int sampleIndices[3] = {0, 8, 16};
        const Lang displayLang = lang.length() > 0 ? I18n::parseLang(lang) : I18n::getLang();

        outNumForecasts = 0;
        for (int i = 0; i < maxDays && i < 3; i++) {
            int idx = sampleIndices[i];
            if (idx >= (int)list.size()) break;

            JsonObjectConst item = list[idx];
            WeatherData& d = outForecasts[outNumForecasts];

            // Calculate min (morning) and max (afternoon) temps across day's intervals
            float dayMin = 999.0f;
            float dayMax = -999.0f;
            int startIdx = i * 8;
            int endIdx = min((i + 1) * 8, (int)list.size());
            for (int k = startIdx; k < endIdx; k++) {
                JsonObjectConst entry = list[k];
                float t = entry["main"]["temp"].as<float>();
                float tMin = entry["main"]["temp_min"] | t;
                float tMax = entry["main"]["temp_max"] | t;
                if (tMin < dayMin) dayMin = tMin;
                if (tMax > dayMax) dayMax = tMax;
                if (t < dayMin) dayMin = t;
                if (t > dayMax) dayMax = t;
            }
            if (dayMin > 900.0f) dayMin = item["main"]["temp"].as<float>();
            if (dayMax < -900.0f) dayMax = item["main"]["temp"].as<float>();

            d.temp = item["main"]["temp"].as<float>();
            d.temp_min = dayMin;
            d.temp_max = dayMax;

            String rawMain = item["weather"][0]["main"] | "";
            String rawDesc = item["weather"][0]["description"] | "";
            String combined = rawMain + " " + rawDesc;
            d.description = I18n::getWeatherCondition(combined, displayLang);
            d.descriptionLong = I18n::getWeatherConditionLong(combined, displayLang);
            d.iconCode = item["weather"][0]["icon"].as<String>();

            int wday = (currentWday + i) % 7;
            d.label = I18n::getWeatherDayLabel(wday, i == 0, i == 1, displayLang);
            d.labelLong = I18n::getWeatherDayLabelLong(wday, i == 0, i == 1, displayLang);
            outNumForecasts++;
        }
        return outNumForecasts > 0;
    }
    return false;
}
