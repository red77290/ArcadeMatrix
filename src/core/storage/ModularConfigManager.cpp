/**
 * @file ModularConfigManager.cpp
 * @brief Implementation of ModularConfigManager.
 */
#include "ModularConfigManager.h"
#include "../ConfigSanitizer.h"
#include "../Logger.h"
#include "../SpiRamJsonDocument.h"
#include <ArduinoJson.h>

#if defined(HARDWARE_PROFILE_ESP32_DEV)
#pragma GCC optimize("Os")
#endif

ModularConfigManager::ModularConfigManager(IConfigStorage& storage)
    : _storage(storage)
    , _workingSet(storage)
{
}

bool ModularConfigManager::checkAndMigrateLegacy(ConfigLoader& config, const char* legacyPath) {
    if (!_storage.exists(legacyPath)) {
        return false; // No legacy file to migrate
    }

    bool hasModular = _storage.exists("/config/hardware.json") && _storage.exists("/config/system.json");
    if (hasModular) {
        return false; // Already migrated
    }

    LOGI("ModularConfigManager", "Legacy config detected (%s). Migrating to modular /config/ structure...", legacyPath);

    String legacyContent;
    if (!_storage.readString(legacyPath, legacyContent)) {
        LOGE("ModularConfigManager", "Failed to read legacy %s for migration", legacyPath);
        return false;
    }

    // Parse into temporary config
    if (!config.parseFromJson(legacyContent.c_str())) {
        LOGE("ModularConfigManager", "Failed to parse legacy JSON during migration");
        return false;
    }

    // Sanitize in-memory model prior to splitting
    SanitizeResult san = ConfigSanitizer::sanitize(config, false);
    LOGI("ModularConfigManager", "Sanitized legacy config: modified=%d, defaults=%d, clamped=%d",
         san.modified, san.defaults_injected, san.values_clamped);

    // Save out all domain files and instance micro-files
    if (!saveAll(config)) {
        LOGE("ModularConfigManager", "Failed to write modular configuration files");
        return false;
    }

    // Backup legacy file and remove active monolithic file so /config/ is sole source of truth
    String backupPath = String(legacyPath) + ".bak";
    if (_storage.writeStringAtomic(backupPath.c_str(), legacyContent)) {
        _storage.remove(legacyPath);
        LOGI("ModularConfigManager", "Legacy config safely backed up to %s", backupPath.c_str());
    }

    LOGI("ModularConfigManager", "Migration complete! All configurations partitioned cleanly.");
    return true;
}

bool ModularConfigManager::loadAll(ConfigLoader& config) {
    _storage.mkdir("/config");
    _storage.mkdir("/config/instances");

    // Load domain files
    bool hwOk = loadHardware(config.matrix);
    bool sysOk = loadSystem(config.system);
    bool netOk = loadNetwork(config.wifi, config.mqtt, config.dataMqtt, &config.showcase);
    bool rotOk = loadPlaylist(config.rotation);

    if (!hwOk || !sysOk || !netOk || !rotOk) {
        LOGW("ModularConfigManager", "One or more domain configs missing in /config/; using defaults where needed.");
    }

    // Sync working set with active playlist
    _workingSet.syncWithPlaylist(config.rotation);
    config.instances = _workingSet.getCachedInstances();

    // Also load any standby configured instances from /config/instances/*.json
    std::vector<String> files;
    if (_storage.listFiles("/config/instances", files)) {
        for (const auto& f : files) {
            if (f.endsWith(".json")) {
                String instId = f.substring(0, f.length() - 5);
                bool alreadyIn = false;
                for (const auto& ex : config.instances) {
                    if (ex.instance_id == instId) {
                        alreadyIn = true;
                        break;
                    }
                }
                if (!alreadyIn) {
                    EngineInstance standbyInst;
                    if (_workingSet.loadTransientInstance(instId, standbyInst)) {
                        config.instances.push_back(standbyInst);
                    }
                }
            }
        }
    }

    return true;
}

bool ModularConfigManager::saveAll(const ConfigLoader& config) {
    return saveDomains(config, CONFIG_DOMAIN_ALL);
}

bool ModularConfigManager::saveDomains(const ConfigLoader& config, uint8_t domainMask) {
    _storage.mkdir("/config");
    if ((domainMask & CONFIG_DOMAIN_INSTANCES) != 0) {
        _storage.mkdir("/config/instances");
    }

    bool hwOk = ((domainMask & CONFIG_DOMAIN_HARDWARE) != 0) ? saveHardware(config.matrix) : true;
    bool sysOk = ((domainMask & CONFIG_DOMAIN_SYSTEM) != 0) ? saveSystem(config.system) : true;
    bool netOk = ((domainMask & CONFIG_DOMAIN_NETWORK) != 0)
        ? saveNetwork(config.wifi, config.mqtt, config.dataMqtt, &config.showcase)
        : true;
    bool rotOk = ((domainMask & CONFIG_DOMAIN_PLAYLIST) != 0) ? savePlaylist(config.rotation) : true;

    bool instOk = true;
    if ((domainMask & CONFIG_DOMAIN_INSTANCES) != 0) {
        for (const auto& inst : config.instances) {
            if (inst.instance_id.isEmpty()) continue;
            if (!_workingSet.saveInstance(inst)) {
                instOk = false;
            }
        }
    }

    return hwOk && sysOk && netOk && rotOk && instOk;
}

bool ModularConfigManager::loadHardware(MatrixConfig& outMatrix) {
    String content;
    if (!_storage.readString("/config/hardware.json", content)) {
        return false;
    }
    StaticJsonDocument<1280> doc;
    if (deserializeJson(doc, content) || !doc.is<JsonObjectConst>()) return false;

    outMatrix.width = doc["width"] | outMatrix.width;
    outMatrix.height = doc["height"] | outMatrix.height;
    if (doc.containsKey("panel_type")) outMatrix.panelType = doc["panel_type"].as<String>();
    else if (doc.containsKey("panelType")) outMatrix.panelType = doc["panelType"].as<String>();

    if (doc.containsKey("chain_length")) outMatrix.chainLength = doc["chain_length"].as<int>();
    else if (doc.containsKey("chainLength")) outMatrix.chainLength = doc["chainLength"].as<int>();

    if (doc.containsKey("power_limit_percent")) outMatrix.powerLimitPercent = doc["power_limit_percent"].as<int>();
    else if (doc.containsKey("powerLimitPercent")) outMatrix.powerLimitPercent = doc["powerLimitPercent"].as<int>();

    bool legacySingle = false;
    if (doc.containsKey("force_single_buffer")) legacySingle = doc["force_single_buffer"].as<bool>();
    else if (doc.containsKey("forceSingleBuffer")) legacySingle = doc["forceSingleBuffer"].as<bool>();

    if (doc.containsKey("color_depth")) outMatrix.colorDepth = doc["color_depth"].as<int>();
    else if (doc.containsKey("colorDepth")) outMatrix.colorDepth = doc["colorDepth"].as<int>();

    if (doc.containsKey("dynamic_color_depth")) outMatrix.dynamicColorDepth = doc["dynamic_color_depth"].as<bool>();
    else if (doc.containsKey("dynamicColorDepth")) outMatrix.dynamicColorDepth = doc["dynamicColorDepth"].as<bool>();
    else if (outMatrix.colorDepth == 0) outMatrix.dynamicColorDepth = true;

    if (doc.containsKey("rgb_sequence")) outMatrix.rgbSequence = doc["rgb_sequence"].as<String>();
    else if (doc.containsKey("rgbSequence")) outMatrix.rgbSequence = doc["rgbSequence"].as<String>();

    if (doc.containsKey("limit_refresh_rate_hz")) outMatrix.limitRefreshRateHz = doc["limit_refresh_rate_hz"].as<int>();
    else if (doc.containsKey("limitRefreshRateHz")) outMatrix.limitRefreshRateHz = doc["limitRefreshRateHz"].as<int>();

    if (doc.containsKey("driver_chip")) outMatrix.driverChip = doc["driver_chip"].as<String>();
    else if (doc.containsKey("driverChip")) outMatrix.driverChip = doc["driverChip"].as<String>();

    if (doc.containsKey("clk_phase")) outMatrix.clkPhase = doc["clk_phase"].as<bool>();
    else if (doc.containsKey("clkPhase")) outMatrix.clkPhase = doc["clkPhase"].as<bool>();

    if (doc.containsKey("signal_damping")) outMatrix.signalDamping = doc["signal_damping"].as<bool>();
    else if (doc.containsKey("signalDamping")) outMatrix.signalDamping = doc["signalDamping"].as<bool>();

    if (doc.containsKey("latch_blanking")) outMatrix.latchBlanking = doc["latch_blanking"].as<int>();
    else if (doc.containsKey("latchBlanking")) outMatrix.latchBlanking = doc["latchBlanking"].as<int>();

    if (doc.containsKey("row_address_mode")) outMatrix.rowAddressMode = doc["row_address_mode"].as<int>();
    else if (doc.containsKey("rowAddressMode")) outMatrix.rowAddressMode = doc["rowAddressMode"].as<int>();

    if (doc.containsKey("rotation_offset")) outMatrix.rotation_offset = doc["rotation_offset"].as<int>();
    else if (doc.containsKey("rotationOffset")) outMatrix.rotation_offset = doc["rotationOffset"].as<int>();

    if (doc.containsKey("auto_rotate")) outMatrix.auto_rotate = doc["auto_rotate"].as<bool>();
    else if (doc.containsKey("autoRotate")) outMatrix.auto_rotate = doc["autoRotate"].as<bool>();

    if (doc.containsKey("rotation_transition")) outMatrix.rotation_transition = doc["rotation_transition"].as<String>();
    else if (doc.containsKey("rotationTransition")) outMatrix.rotation_transition = doc["rotationTransition"].as<String>();

    if (doc.containsKey("rotation_transition_duration_ms")) outMatrix.rotation_transition_duration_ms = doc["rotation_transition_duration_ms"].as<int>();
    else if (doc.containsKey("rotationTransitionDurationMs")) outMatrix.rotation_transition_duration_ms = doc["rotationTransitionDurationMs"].as<int>();

    if (doc.containsKey("slot_transition")) outMatrix.slot_transition = doc["slot_transition"].as<String>();
    else if (doc.containsKey("slotTransition")) outMatrix.slot_transition = doc["slotTransition"].as<String>();

    if (doc.containsKey("slot_transition_duration_ms")) outMatrix.slot_transition_duration_ms = doc["slot_transition_duration_ms"].as<int>();
    else if (doc.containsKey("slotTransitionDurationMs")) outMatrix.slot_transition_duration_ms = doc["slotTransitionDurationMs"].as<int>();

    if (doc.containsKey("matrix_power")) outMatrix.matrix_power = doc["matrix_power"].as<bool>();
    else if (doc.containsKey("matrixPower")) outMatrix.matrix_power = doc["matrixPower"].as<bool>();

    if (doc.containsKey("render_pipeline")) outMatrix.render_pipeline = doc["render_pipeline"].as<String>();
    else if (doc.containsKey("renderPipeline")) outMatrix.render_pipeline = doc["renderPipeline"].as<String>();
    else if (legacySingle) outMatrix.render_pipeline = "canvas_single";

    return true;
}

bool ModularConfigManager::saveHardware(const MatrixConfig& matrix) {
    StaticJsonDocument<1280> doc;
    doc["width"] = matrix.width;
    doc["height"] = matrix.height;
    doc["panelType"] = matrix.panelType;
    doc["chainLength"] = matrix.chainLength;
    doc["powerLimitPercent"] = matrix.powerLimitPercent;
    doc["render_pipeline"] = matrix.render_pipeline;
    doc["colorDepth"] = matrix.colorDepth;
    doc["dynamicColorDepth"] = matrix.dynamicColorDepth;
    doc["dynamic_color_depth"] = matrix.dynamicColorDepth;
    doc["rgbSequence"] = matrix.rgbSequence;
    doc["limitRefreshRateHz"] = matrix.limitRefreshRateHz;
    doc["driverChip"] = matrix.driverChip;
    doc["clkPhase"] = matrix.clkPhase;
    doc["signalDamping"] = matrix.signalDamping;
    doc["latchBlanking"] = matrix.latchBlanking;
    doc["rowAddressMode"] = matrix.rowAddressMode;
    doc["rotation_offset"] = matrix.rotation_offset;
    doc["auto_rotate"] = matrix.auto_rotate;
    doc["rotation_transition"] = matrix.rotation_transition;
    doc["rotation_transition_duration_ms"] = matrix.rotation_transition_duration_ms;
    doc["slot_transition"] = matrix.slot_transition;
    doc["slot_transition_duration_ms"] = matrix.slot_transition_duration_ms;
    doc["matrix_power"] = matrix.matrix_power;

    if (doc.overflowed()) {
        LOGE("ModularConfigManager", "Hardware config overflowed StaticJsonDocument; refusing to overwrite /config/hardware.json");
        return false;
    }
    String out;
    serializeJsonPretty(doc, out);
    if (out.length() < 8 || out == "null") return false;
    return _storage.writeStringAtomic("/config/hardware.json", out);
}

bool ModularConfigManager::loadSystem(SystemConfig& outSystem) {
    String content;
    if (!_storage.readString("/config/system.json", content)) {
        return false;
    }
    StaticJsonDocument<1024> doc;
    if (deserializeJson(doc, content) || !doc.is<JsonObjectConst>()) return false;

    if (doc.containsKey("timezone")) outSystem.timezone = doc["timezone"].as<String>();

    if (doc.containsKey("format_24h")) outSystem.format24h = doc["format_24h"].as<bool>();
    else if (doc.containsKey("format24h")) outSystem.format24h = doc["format24h"].as<bool>();

    if (doc.containsKey("lang")) outSystem.lang = doc["lang"].as<String>();
    if (doc.containsKey("unit")) outSystem.unit = doc["unit"].as<String>();

    if (doc.containsKey("temp_offset")) outSystem.temp_offset = doc["temp_offset"].as<float>();
    else if (doc.containsKey("tempOffset")) outSystem.temp_offset = doc["tempOffset"].as<float>();

    if (doc.containsKey("night_mode_enabled")) outSystem.night_mode_enabled = doc["night_mode_enabled"].as<bool>();
    else if (doc.containsKey("nightModeEnabled")) outSystem.night_mode_enabled = doc["nightModeEnabled"].as<bool>();

    if (doc.containsKey("turn_off_at")) outSystem.turn_off_at = doc["turn_off_at"].as<String>();
    else if (doc.containsKey("turnOffAt")) outSystem.turn_off_at = doc["turnOffAt"].as<String>();

    if (doc.containsKey("wake_up_at")) outSystem.wake_up_at = doc["wake_up_at"].as<String>();
    else if (doc.containsKey("wakeUpAt")) outSystem.wake_up_at = doc["wakeUpAt"].as<String>();

    if (doc.containsKey("night_brightness")) outSystem.night_brightness = doc["night_brightness"].as<int>();
    else if (doc.containsKey("nightBrightness")) outSystem.night_brightness = doc["nightBrightness"].as<int>();

    if (doc.containsKey("idle_fighter_enabled")) outSystem.idle_fighter_enabled = doc["idle_fighter_enabled"].as<bool>();
    else if (doc.containsKey("idleFighterEnabled")) outSystem.idle_fighter_enabled = doc["idleFighterEnabled"].as<bool>();

    if (doc.containsKey("idle_fighter_interval")) outSystem.idle_fighter_interval = doc["idle_fighter_interval"].as<int>();
    else if (doc.containsKey("idleFighterInterval")) outSystem.idle_fighter_interval = doc["idleFighterInterval"].as<int>();

    if (doc.containsKey("idle_fighter_speed")) outSystem.idle_fighter_speed = doc["idle_fighter_speed"].as<int>();
    else if (doc.containsKey("idleFighterSpeed")) outSystem.idle_fighter_speed = doc["idleFighterSpeed"].as<int>();

    if (doc.containsKey("api_auth_enabled")) outSystem.api_auth_enabled = doc["api_auth_enabled"].as<bool>();
    else if (doc.containsKey("apiAuthEnabled")) outSystem.api_auth_enabled = doc["apiAuthEnabled"].as<bool>();

    if (doc.containsKey("api_token")) outSystem.api_token = doc["api_token"].as<String>();
    else if (doc.containsKey("apiToken")) outSystem.api_token = doc["apiToken"].as<String>();

    if (doc.containsKey("ota_auto_check")) outSystem.ota_auto_check = doc["ota_auto_check"].as<bool>();
    else if (doc.containsKey("otaAutoCheck")) outSystem.ota_auto_check = doc["otaAutoCheck"].as<bool>();

    return true;
}

bool ModularConfigManager::saveSystem(const SystemConfig& system) {
    StaticJsonDocument<1024> doc;
    doc["timezone"] = system.timezone;
    doc["format24h"] = system.format24h;
    doc["lang"] = system.lang;
    doc["unit"] = system.unit;
    doc["temp_offset"] = system.temp_offset;
    doc["night_mode_enabled"] = system.night_mode_enabled;
    doc["turn_off_at"] = system.turn_off_at;
    doc["wake_up_at"] = system.wake_up_at;
    doc["night_brightness"] = system.night_brightness;
    doc["idle_fighter_enabled"] = system.idle_fighter_enabled;
    doc["idle_fighter_interval"] = system.idle_fighter_interval;
    doc["idle_fighter_speed"] = system.idle_fighter_speed;
    doc["api_auth_enabled"] = system.api_auth_enabled;
    doc["api_token"] = system.api_token;
    doc["ota_auto_check"] = system.ota_auto_check;

    if (doc.overflowed()) {
        LOGE("ModularConfigManager", "System config overflowed StaticJsonDocument; refusing to overwrite /config/system.json");
        return false;
    }
    String out;
    serializeJsonPretty(doc, out);
    if (out.length() < 8 || out == "null") return false;
    return _storage.writeStringAtomic("/config/system.json", out);
}

bool ModularConfigManager::loadNetwork(WifiConfig& outWifi, MqttConfig& outMqtt, DataMqttConfig& outDataMqtt, ShowcaseConfig* outShowcase) {
    String content;
    if (!_storage.readString("/config/network.json", content)) {
        return false;
    }
    SpiRamJsonDocument doc(3072);
    if (doc.capacity() == 0 || deserializeJson(doc, content) || !doc.is<JsonObjectConst>()) return false;

    if (doc.containsKey("wifi")) {
        JsonObjectConst w = doc["wifi"];
        if (w.containsKey("ssid")) outWifi.ssid = w["ssid"].as<String>();
        if (w.containsKey("password")) outWifi.password = w["password"].as<String>();
        if (w.containsKey("hostname")) outWifi.hostname = w["hostname"].as<String>();
    }
    if (doc.containsKey("mqtt")) {
        JsonObjectConst m = doc["mqtt"];
        if (m.containsKey("enabled")) outMqtt.enabled = m["enabled"].as<bool>();
        if (m.containsKey("broker")) outMqtt.broker = m["broker"].as<String>();
        outMqtt.port = m["port"] | outMqtt.port;
        if (m.containsKey("user")) outMqtt.user = m["user"].as<String>();
        if (m.containsKey("pass")) outMqtt.pass = m["pass"].as<String>();
        if (m.containsKey("device_name")) outMqtt.deviceName = m["device_name"].as<String>();
        else if (m.containsKey("deviceName")) outMqtt.deviceName = m["deviceName"].as<String>();
        if (m.containsKey("allow_overlay")) outMqtt.allow_overlay = m["allow_overlay"].as<bool>();
        else if (m.containsKey("allowOverlay")) outMqtt.allow_overlay = m["allowOverlay"].as<bool>();
        if (m.containsKey("use_showcase_broker")) outMqtt.use_showcase_broker = m["use_showcase_broker"].as<bool>();
        if (m.containsKey("ingame_showcase_enabled")) outMqtt.ingame_showcase_enabled = m["ingame_showcase_enabled"].as<bool>();
        if (m.containsKey("ingame_save_to_sd")) outMqtt.ingame_save_to_sd = m["ingame_save_to_sd"].as<bool>();
        if (m.containsKey("ingame_override_existing")) outMqtt.ingame_override_existing = m["ingame_override_existing"].as<bool>();
        if (m.containsKey("ingame_cycle_mode")) outMqtt.ingame_cycle_mode = m["ingame_cycle_mode"].as<String>();
        if (m.containsKey("ingame_marquee_interval_sec")) outMqtt.ingame_marquee_interval_sec = m["ingame_marquee_interval_sec"].as<int>();
        if (m.containsKey("card_style_source")) outMqtt.card_style_source = m["card_style_source"].as<String>();
        if (m.containsKey("include_card_intro")) outMqtt.include_card_intro = m["include_card_intro"].as<bool>();
        if (m.containsKey("card_layout")) outMqtt.card_layout = m["card_layout"].as<String>();
        if (m.containsKey("card_theme")) outMqtt.card_theme = m["card_theme"].as<String>();
        if (m.containsKey("show_poster")) outMqtt.show_poster = m["show_poster"].as<bool>();
        else if (m.containsKey("include_poster")) outMqtt.show_poster = m["include_poster"].as<bool>();
        if (m.containsKey("show_synopsis")) outMqtt.show_synopsis = m["show_synopsis"].as<bool>();
        else if (m.containsKey("include_synopsis")) outMqtt.show_synopsis = m["include_synopsis"].as<bool>();
        if (m.containsKey("text_scroll_speed")) outMqtt.text_scroll_speed = m["text_scroll_speed"].as<String>();
        if (m.containsKey("jacket_panorama")) outMqtt.jacket_panorama = m["jacket_panorama"].as<bool>();
        if (m.containsKey("marquee_panorama")) outMqtt.marquee_panorama = m["marquee_panorama"].as<bool>();
        if (m.containsKey("snapshot_panorama_count")) outMqtt.snapshot_panorama_count = m["snapshot_panorama_count"].as<int>();
        if (m.containsKey("show_video")) outMqtt.show_video = m["show_video"].as<bool>();
        else if (m.containsKey("include_video")) outMqtt.show_video = m["include_video"].as<bool>();
        if (m.containsKey("video_max_duration_s")) outMqtt.video_max_duration_s = m["video_max_duration_s"].as<int>();
        if (m.containsKey("video_fps")) outMqtt.video_fps = m["video_fps"].as<int>();
        if (m.containsKey("video_mode")) outMqtt.video_mode = m["video_mode"].as<String>();
        if (m.containsKey("color_boost")) outMqtt.color_boost = m["color_boost"].as<String>();
        if (m.containsKey("sync_show_hiscores")) outMqtt.sync_show_hiscores = m["sync_show_hiscores"].as<bool>();
        if (m.containsKey("sync_show_ra")) outMqtt.sync_show_ra = m["sync_show_ra"].as<bool>();
        if (m.containsKey("sync_celebrate_events")) outMqtt.sync_celebrate_events = m["sync_celebrate_events"].as<bool>();
        if (m.containsKey("sync_card_duration_sec")) outMqtt.sync_card_duration_sec = m["sync_card_duration_sec"].as<int>();
        if (m.containsKey("ra_web_api_key")) outMqtt.ra_web_api_key = m["ra_web_api_key"].as<String>();
        if (m.containsKey("auto_sync_console_power")) outMqtt.auto_sync_console_power = m["auto_sync_console_power"].as<bool>();
        if (m.containsKey("console_host")) outMqtt.console_host = m["console_host"].as<String>();
    }
    // Data MQTT (MQTT Data engine broker), same "data_mqtt" object as the legacy /config.json.
    if (doc.containsKey("data_mqtt")) {
        JsonObjectConst d = doc["data_mqtt"];
        if (d.containsKey("broker")) outDataMqtt.broker = d["broker"].as<String>();
        outDataMqtt.port = d["port"] | outDataMqtt.port;
        if (d.containsKey("user")) outDataMqtt.user = d["user"].as<String>();
        if (d.containsKey("pass")) outDataMqtt.pass = d["pass"].as<String>();
    }
    if (outShowcase && doc.containsKey("showcase")) {
        JsonObjectConst sc = doc["showcase"];
        if (sc.containsKey("enabled")) outShowcase->enabled = sc["enabled"].as<bool>();
        if (sc.containsKey("server_url")) {
            outShowcase->server_url = normalizeMdnsEndpointUrl(sc["server_url"].as<String>(), true);
        }
        if (sc.containsKey("transport_mode")) outShowcase->transport_mode = normalizeShowcaseTransportMode(sc["transport_mode"].as<String>());
        if (sc.containsKey("use_showcase_broker")) outShowcase->use_showcase_broker = sc["use_showcase_broker"].as<bool>();
        if (sc.containsKey("mqtt_broker_source")) outShowcase->mqtt_broker_source = sc["mqtt_broker_source"].as<String>();
        if (sc.containsKey("mqtt_custom_url")) {
            outShowcase->mqtt_custom_url = normalizeMdnsEndpointUrl(sc["mqtt_custom_url"].as<String>(), false);
        }
    }
    return true;
}

bool ModularConfigManager::saveNetwork(const WifiConfig& wifi, const MqttConfig& mqtt, const DataMqttConfig& dataMqtt, const ShowcaseConfig* showcase) {
    SpiRamJsonDocument doc(3072);
    if (doc.capacity() == 0) {
        LOGE("ModularConfigManager", "Failed to allocate JSON scratch for /config/network.json; preserving existing file");
        return false;
    }
    JsonObject w = doc.createNestedObject("wifi");
    w["ssid"] = wifi.ssid;
    w["password"] = wifi.password;
    w["hostname"] = wifi.hostname;

    JsonObject m = doc.createNestedObject("mqtt");
    m["enabled"] = mqtt.enabled;
    m["broker"] = mqtt.broker;
    m["port"] = mqtt.port;
    m["user"] = mqtt.user;
    m["pass"] = mqtt.pass;
    m["deviceName"] = mqtt.deviceName;
    m["allow_overlay"] = mqtt.allow_overlay;
    m["use_showcase_broker"] = mqtt.use_showcase_broker;
    m["ingame_showcase_enabled"] = mqtt.ingame_showcase_enabled;
    m["ingame_save_to_sd"] = mqtt.ingame_save_to_sd;
    m["ingame_override_existing"] = mqtt.ingame_override_existing;
    m["ingame_cycle_mode"] = mqtt.ingame_cycle_mode;
    m["ingame_marquee_interval_sec"] = mqtt.ingame_marquee_interval_sec;
    m["card_style_source"] = mqtt.card_style_source;
    m["include_card_intro"] = mqtt.include_card_intro;
    m["card_layout"] = mqtt.card_layout;
    m["card_theme"] = mqtt.card_theme;
    m["show_poster"] = mqtt.show_poster;
    m["show_synopsis"] = mqtt.show_synopsis;
    m["text_scroll_speed"] = mqtt.text_scroll_speed;
    m["jacket_panorama"] = mqtt.jacket_panorama;
    m["marquee_panorama"] = mqtt.marquee_panorama;
    m["snapshot_panorama_count"] = mqtt.snapshot_panorama_count;
    m["show_video"] = mqtt.show_video;
    m["video_max_duration_s"] = mqtt.video_max_duration_s;
    m["video_fps"] = mqtt.video_fps;
    m["video_mode"] = mqtt.video_mode;
    m["color_boost"] = mqtt.color_boost;
    m["sync_show_hiscores"] = mqtt.sync_show_hiscores;
    m["sync_show_ra"] = mqtt.sync_show_ra;
    m["sync_celebrate_events"] = mqtt.sync_celebrate_events;
    m["sync_card_duration_sec"] = mqtt.sync_card_duration_sec;
    m["ra_web_api_key"] = mqtt.ra_web_api_key;
    m["auto_sync_console_power"] = mqtt.auto_sync_console_power;
    m["console_host"] = mqtt.console_host;

    JsonObject d = doc.createNestedObject("data_mqtt");
    d["broker"] = dataMqtt.broker;
    d["port"] = dataMqtt.port;
    d["user"] = dataMqtt.user;
    d["pass"] = dataMqtt.pass;

    if (showcase) {
        JsonObject sc = doc.createNestedObject("showcase");
        sc["enabled"] = showcase->enabled;
        sc["server_url"] = showcase->server_url;
        sc["transport_mode"] = showcase->transport_mode;
        sc["use_showcase_broker"] = showcase->use_showcase_broker;
        sc["mqtt_broker_source"] = showcase->mqtt_broker_source;
        sc["mqtt_custom_url"] = showcase->mqtt_custom_url;
    }

    if (doc.overflowed()) {
        LOGE("ModularConfigManager", "Network config overflowed capacity (%u bytes); refusing to overwrite /config/network.json",
             (unsigned)doc.capacity());
        return false;
    }
    String out;
    serializeJsonPretty(doc, out);
    if (out.length() < 16 || out == "null") {
        LOGE("ModularConfigManager", "Serialized network config invalid (len=%u); preserving /config/network.json",
             (unsigned)out.length());
        return false;
    }
    return _storage.writeStringAtomic("/config/network.json", out);
}

bool ModularConfigManager::loadPlaylist(std::vector<RotationEntry>& outRotation) {
    String content;
    if (!_storage.readString("/config/playlist.json", content)) {
        return false;
    }
    // Capacity derived from the file: a fixed 2048 bytes could not hold a rotation of
    // roughly 23+ entries with overlays, so the load failed and the defaults replaced the
    // user's rotation. Every '{' opens an entry (up to 3 members) or its overlays object
    // (1 member), and copied strings never exceed the file length.
    size_t objects = 0;
    for (size_t i = 0; i < content.length(); i++) {
        if (content[i] == '{') objects++;
    }
    SpiRamJsonDocument doc(JSON_ARRAY_SIZE(objects) + objects * JSON_OBJECT_SIZE(3)
                           + content.length() + 256);
    DeserializationError err = deserializeJson(doc, content);
    if (err) {
        LOGE("ModularConfigManager", "Cannot parse /config/playlist.json: %s", err.c_str());
        return false;
    }

    outRotation.clear();
    JsonArrayConst arr = doc.as<JsonArrayConst>();
    for (JsonObjectConst rObj : arr) {
        RotationEntry entry;
        if (rObj.containsKey("instance_id")) entry.instance_id = rObj["instance_id"].as<String>();
        else if (rObj.containsKey("instanceId")) entry.instance_id = rObj["instanceId"].as<String>();

        if (rObj.containsKey("duration_sec")) entry.duration_sec = rObj["duration_sec"].as<int>();
        else if (rObj.containsKey("durationSec")) entry.duration_sec = rObj["durationSec"].as<int>();

        if (rObj.containsKey("overlays") && rObj["overlays"].is<JsonObjectConst>() && rObj["overlays"].containsKey("fighter")) {
            entry.overlays.fighter = rObj["overlays"]["fighter"].as<bool>() ? FighterOverride::Enabled : FighterOverride::Disabled;
        } else if (rObj.containsKey("fighter_overlay")) {
            entry.overlays.fighter = rObj["fighter_overlay"].as<bool>() ? FighterOverride::Enabled : FighterOverride::Disabled;
        } else if (rObj.containsKey("fighterOverlay")) {
            entry.overlays.fighter = rObj["fighterOverlay"].as<bool>() ? FighterOverride::Enabled : FighterOverride::Disabled;
        } else {
            entry.overlays.fighter = FighterOverride::Unspecified;
        }
        outRotation.push_back(entry);
    }
    return true;
}

bool ModularConfigManager::savePlaylist(const std::vector<RotationEntry>& rotation) {
    // Capacity derived from the rotation length (same sizing as GET /api/rotation).
    size_t stringBytes = 0;
    for (const auto& rot : rotation) {
        stringBytes += rot.instance_id.length() + 1;
    }
    SpiRamJsonDocument doc(JSON_ARRAY_SIZE(rotation.size())
                           + rotation.size() * (JSON_OBJECT_SIZE(3) + JSON_OBJECT_SIZE(1))
                           + stringBytes + 256);
    JsonArray arr = doc.to<JsonArray>();
    for (const auto& rot : rotation) {
        JsonObject rObj = arr.createNestedObject();
        rObj["instance_id"] = rot.instance_id;
        rObj["duration_sec"] = rot.duration_sec;
        if (rot.overlays.fighter != FighterOverride::Unspecified) {
            JsonObject ov = rObj.createNestedObject("overlays");
            ov["fighter"] = (rot.overlays.fighter == FighterOverride::Enabled);
        }
    }
    if (doc.overflowed()) {
        // Never write a truncated playlist: the next boot would load the shortened list.
        LOGE("ModularConfigManager", "Playlist of %u entries overflowed its document; not saved.",
             (unsigned)rotation.size());
        return false;
    }

    String out;
    serializeJsonPretty(doc, out);
    return _storage.writeStringAtomic("/config/playlist.json", out);
}
