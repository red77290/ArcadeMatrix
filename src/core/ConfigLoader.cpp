#include "ConfigLoader.h"
#include "ConfigSanitizer.h"
#include "Logger.h"
#include <ArduinoJson.h>
#include "SDUtils.h"
#include "Core0Lifecycle.h"
#include "SdLockGuard.h"
#include "storage/SdConfigStorage.h"
#include "storage/ModularConfigManager.h"
#include <memory>
#include <new>

#if defined(HARDWARE_PROFILE_ESP32_DEV)
#pragma GCC optimize("Os")
#endif

extern SemaphoreHandle_t sdMutex;

ConfigLoader::ConfigLoader() {
    _readers[0].store(0, std::memory_order_relaxed);
    _readers[1].store(0, std::memory_order_relaxed);
    _readers[2].store(0, std::memory_order_relaxed);
    setDefaults();
}

ConfigSnapshotGuard ConfigLoader::acquireSnapshot() const {
    for (;;) {
        const uint8_t slot = _publishedSlot.load(std::memory_order_acquire);
        if (slot >= 3) continue;

        // Increment reader counter on target slot
        _readers[slot].fetch_add(1, std::memory_order_acquire);

        // Linearizability verification: ensure slot is still the published slot
        if (_publishedSlot.load(std::memory_order_acquire) == slot) {
            return ConfigSnapshotGuard(*this, _snapshots[slot], slot);
        }

        // Slot changed concurrently: release and retry
        _readers[slot].fetch_sub(1, std::memory_order_release);
    }
}

void ConfigLoader::releaseSnapshot(uint8_t slot) const {
    if (slot < 3) {
        _readers[slot].fetch_sub(1, std::memory_order_release);
        if (_publishPending.load(std::memory_order_acquire)) {
            Core0LifecycleDispatcher::instance().notify();
        }
    }
}

bool ConfigLoader::checkDeferredPublish() {
    if (xPortGetCoreID() != 0) {
        return false;
    }
    if (!_publishPending.load(std::memory_order_acquire)) {
        return false;
    }
    std::unique_lock<std::mutex> lock(_mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        return false;
    }
    if (!_publishPending.load(std::memory_order_acquire)) {
        return false;
    }
    publishSnapshot_locked();
    return true;
}

void ConfigLoader::publishSnapshot() {
    std::lock_guard<std::mutex> lock(_mutex);
    publishSnapshot_locked();
}

void ConfigLoader::publishSnapshot_locked() {
    uint8_t published = _publishedSlot.load(std::memory_order_acquire);
    int8_t targetSlot = -1;

    // Pick a slot that is neither the current published slot nor actively pinned by readers
    for (uint8_t i = 0; i < 3; ++i) {
        if (i != published && _readers[i].load(std::memory_order_acquire) == 0) {
            targetSlot = i;
            break;
        }
    }

    // If all alternative slots are occupied by active readers, defer publication non-blockingly
    if (targetSlot < 0) {
        _publishPending.store(true, std::memory_order_release);
        return;
    }

    ConfigSnapshot& snap = _snapshots[targetSlot];

    uint32_t newVer = _configVersion.fetch_add(1, std::memory_order_relaxed) + 1;
    snap.magic_start = ConfigSnapshot::MAGIC_START;
    snap.version = newVer;
    snap.schema_version = schema_version;
    snap.matrix = matrix;
    snap.wifi = wifi;
    snap.mqtt = mqtt;
    snap.dataMqtt = dataMqtt;
    snap.showcase = showcase;
    snap.system = system;
    snap.rotation = rotation;
    snap.instances.clear();
    snap.instances.reserve(instances.size());
    for (const auto& inst : instances) {
        EngineInstanceSnapshot s;
        s.instance_id = inst.instance_id;
        s.engine_id = inst.engine_id;
        s.config = inst.config;
        snap.instances.push_back(s);
    }
    // Compute real CRC32 structural checksum for linearizability verification
    snap.crc32 = ConfigSnapshot::calculateCRC32(newVer, instances.size());
    snap.magic_end = ConfigSnapshot::MAGIC_END;

    // Publish snapshot atomically
    _publishedSlot.store(static_cast<uint8_t>(targetSlot), std::memory_order_release);
    _publishPending.store(false, std::memory_order_release);
}

void ConfigLoader::setDefaults() {

    instances.clear();
    rotation.clear();
    
    // Setup default instances
    auto addInstance = [&](String inst_id, String eng_id) {
        EngineInstance inst;
        inst.instance_id = inst_id;
        inst.engine_id = eng_id;
        instances.push_back(inst);
        return &instances.back();
    };
    
    addInstance("clock_main", "clock");

    RotationEntry re;
    re.instance_id = "clock_main"; re.duration_sec = 15; rotation.push_back(re);

    matrix.width = 64;
    matrix.height = 32;
    matrix.chainLength = 2;
    matrix.panelType = "SHIFTREG";
    matrix.powerLimitPercent = 50;
    matrix.colorDepth = 0; // 0 = Auto (Adaptive TLS / Hardware)
    matrix.dynamicColorDepth = true; // Auto adaptive presentation pipeline enabled by default
    matrix.rgbSequence = "RGB";
    matrix.limitRefreshRateHz = 90;
    matrix.driverChip = "SHIFTREG";
    matrix.clkPhase = false;
    matrix.signalDamping = false;
    matrix.latchBlanking = 4;
    matrix.rowAddressMode = 0;
    matrix.matrix_power = true;
    matrix.rotation_offset = 0;
    matrix.auto_rotate = true;
    matrix.rotation_transition = "vortex";
    matrix.rotation_transition_duration_ms = 400;
    matrix.render_pipeline = "auto";
    matrix.slot_transition = "none";
    matrix.slot_transition_duration_ms = 500;

    wifi.ssid = "";
    wifi.password = "";
    wifi.hostname = "arcadematrix";

    mqtt = MqttConfig();

    dataMqtt = DataMqttConfig();
    showcase = ShowcaseConfig();

    system.timezone = "CET-1CEST,M3.5.0,M10.5.0/3";
    system.format24h = true;
    system.lang = "en";
    system.unit = "C";
    system.temp_offset = 0.0f;
    system.night_mode_enabled = false;
    system.turn_off_at = "22:00";
    system.wake_up_at = "08:00";
    system.night_brightness = 10;
    system.idle_fighter_enabled = false;
    system.idle_fighter_interval = 60;
    system.idle_fighter_speed = 100;
    system.api_auth_enabled = false;
    system.api_token = "";
    system.ota_auto_check = true;
    publishSnapshot();
}

bool ConfigLoader::parseFromJson(const char* jsonContent) {
    SpiRamJsonDocument doc(32768);
    DeserializationError error = deserializeJson(doc, jsonContent);

    if (error) {
        LOGE("ConfigLoader", "JSON parse failed: %s", error.c_str());
        return false;
    }
    return parseFromJsonDoc(doc);
}

bool ConfigLoader::parseFromJsonDoc(const JsonDocument& doc) {
    if (doc.containsKey("schema_version")) {
        schema_version = doc["schema_version"].as<uint32_t>();
    } else {
        schema_version = 1;
    }

    if (doc.containsKey("system")) {
        JsonObjectConst sys = doc["system"];
        system.timezone = sys["timezone"] | system.timezone;
        if (sys.containsKey("format_24h")) system.format24h = sys["format_24h"].as<bool>();
        else if (sys.containsKey("format24h")) system.format24h = sys["format24h"].as<bool>();
        system.lang = sys["lang"] | system.lang;
        if (sys.containsKey("unit")) system.unit = sys["unit"].as<String>();
        else if (sys.containsKey("temp_unit")) system.unit = sys["temp_unit"].as<String>();
        system.temp_offset = sys["temp_offset"] | system.temp_offset;
        system.night_mode_enabled = sys["night_mode_enabled"] | system.night_mode_enabled;
        system.turn_off_at = sys["turn_off_at"] | system.turn_off_at;
        system.wake_up_at = sys["wake_up_at"] | system.wake_up_at;
        system.night_brightness = sys["night_brightness"] | system.night_brightness;
        system.idle_fighter_enabled = sys["idle_fighter_enabled"] | system.idle_fighter_enabled;
        system.idle_fighter_interval = sys["idle_fighter_interval"] | system.idle_fighter_interval;
        system.idle_fighter_speed = sys["idle_fighter_speed"] | system.idle_fighter_speed;
        system.api_auth_enabled = sys["api_auth_enabled"] | system.api_auth_enabled;
        if (sys.containsKey("api_token")) system.api_token = sys["api_token"].as<String>();
        if (sys.containsKey("ota_auto_check")) system.ota_auto_check = sys["ota_auto_check"].as<bool>();
        else if (sys.containsKey("otaAutoCheck")) system.ota_auto_check = sys["otaAutoCheck"].as<bool>();
    }

    JsonObjectConst disp;
    if (doc.containsKey("display")) {
        disp = doc["display"];
    } else if (doc.containsKey("matrix")) {
        disp = doc["matrix"];
    }

    if (!disp.isNull()) {
        matrix.width = disp["width"] | matrix.width;
        matrix.height = disp["height"] | matrix.height;
        if (disp.containsKey("panel_type")) matrix.panelType = disp["panel_type"].as<String>();
        else if (disp.containsKey("panelType")) matrix.panelType = disp["panelType"].as<String>();
        
        if (disp.containsKey("chain_length")) matrix.chainLength = disp["chain_length"].as<int>();
        else if (disp.containsKey("chainLength")) matrix.chainLength = disp["chainLength"].as<int>();
        
        if (disp.containsKey("power_limit_percent")) matrix.powerLimitPercent = disp["power_limit_percent"].as<int>();
        else if (disp.containsKey("powerLimitPercent")) matrix.powerLimitPercent = disp["powerLimitPercent"].as<int>();
        
        bool legacySingle = false;
        if (disp.containsKey("force_single_buffer")) legacySingle = disp["force_single_buffer"].as<bool>();
        else if (disp.containsKey("forceSingleBuffer")) legacySingle = disp["forceSingleBuffer"].as<bool>();
        
        if (disp.containsKey("color_depth")) matrix.colorDepth = disp["color_depth"].as<int>();
        else if (disp.containsKey("colorDepth")) matrix.colorDepth = disp["colorDepth"].as<int>();
        else if (disp.containsKey("pwm_bits")) matrix.colorDepth = disp["pwm_bits"].as<int>();
        
        if (disp.containsKey("dynamic_color_depth")) matrix.dynamicColorDepth = disp["dynamic_color_depth"].as<bool>();
        else if (disp.containsKey("dynamicColorDepth")) matrix.dynamicColorDepth = disp["dynamicColorDepth"].as<bool>();
        else if (matrix.colorDepth == 0) matrix.dynamicColorDepth = true;
        
        if (disp.containsKey("rgb_sequence")) matrix.rgbSequence = disp["rgb_sequence"].as<String>();
        else if (disp.containsKey("rgbSequence")) matrix.rgbSequence = disp["rgbSequence"].as<String>();
        
        if (disp.containsKey("limit_refresh_rate_hz")) matrix.limitRefreshRateHz = disp["limit_refresh_rate_hz"].as<int>();
        else if (disp.containsKey("limitRefreshRateHz")) matrix.limitRefreshRateHz = disp["limitRefreshRateHz"].as<int>();
        
        if (disp.containsKey("driver_chip")) matrix.driverChip = disp["driver_chip"].as<String>();
        else if (disp.containsKey("driverChip")) matrix.driverChip = disp["driverChip"].as<String>();
        
        if (disp.containsKey("clk_phase")) matrix.clkPhase = disp["clk_phase"].as<bool>();
        else if (disp.containsKey("clkPhase")) matrix.clkPhase = disp["clkPhase"].as<bool>();
        
        if (disp.containsKey("signal_damping")) matrix.signalDamping = disp["signal_damping"].as<bool>();
        else if (disp.containsKey("signalDamping")) matrix.signalDamping = disp["signalDamping"].as<bool>();
        
        if (disp.containsKey("latch_blanking")) matrix.latchBlanking = disp["latch_blanking"].as<int>();
        else if (disp.containsKey("latchBlanking")) matrix.latchBlanking = disp["latchBlanking"].as<int>();
        
        if (disp.containsKey("row_address_mode")) matrix.rowAddressMode = disp["row_address_mode"].as<int>();
        else if (disp.containsKey("rowAddressMode")) matrix.rowAddressMode = disp["rowAddressMode"].as<int>();
        
        if (disp.containsKey("rotation_offset")) matrix.rotation_offset = disp["rotation_offset"].as<int>();
        else if (disp.containsKey("rotationOffset")) matrix.rotation_offset = disp["rotationOffset"].as<int>();
        
        if (disp.containsKey("auto_rotate")) matrix.auto_rotate = disp["auto_rotate"].as<bool>();
        else if (disp.containsKey("autoRotate")) matrix.auto_rotate = disp["autoRotate"].as<bool>();
        
        if (disp.containsKey("rotation_transition")) matrix.rotation_transition = disp["rotation_transition"].as<String>();
        else if (disp.containsKey("rotationTransition")) matrix.rotation_transition = disp["rotationTransition"].as<String>();
        
        if (disp.containsKey("slot_transition")) matrix.slot_transition = disp["slot_transition"].as<String>();
        if (disp.containsKey("slot_transition_duration_ms")) matrix.slot_transition_duration_ms = disp["slot_transition_duration_ms"].as<int>();
        if (disp.containsKey("rotation_transition_duration_ms")) matrix.rotation_transition_duration_ms = disp["rotation_transition_duration_ms"].as<int>();
        else if (disp.containsKey("rotationTransitionDurationMs")) matrix.rotation_transition_duration_ms = disp["rotationTransitionDurationMs"].as<int>();

        if (disp.containsKey("matrix_power")) matrix.matrix_power = disp["matrix_power"].as<bool>();
        else if (disp.containsKey("matrixPower")) matrix.matrix_power = disp["matrixPower"].as<bool>();

        if (disp.containsKey("render_pipeline")) matrix.render_pipeline = disp["render_pipeline"].as<String>();
        else if (disp.containsKey("renderPipeline")) matrix.render_pipeline = disp["renderPipeline"].as<String>();
        else if (legacySingle) matrix.render_pipeline = "canvas_single";
    }

    if (doc.containsKey("wifi")) {
        JsonObjectConst w = doc["wifi"];
        wifi.ssid = w["ssid"] | wifi.ssid;
        wifi.password = w["password"] | wifi.password;
        wifi.hostname = w["hostname"] | wifi.hostname;
    }

    if (doc.containsKey("mqtt")) {
        JsonObjectConst m = doc["mqtt"];
        mqtt.enabled = m["enabled"] | mqtt.enabled;
        mqtt.broker = m["broker"] | mqtt.broker;
        mqtt.port = m["port"] | mqtt.port;
        mqtt.user = m["user"] | mqtt.user;
        mqtt.pass = m["pass"] | mqtt.pass;
        if (m.containsKey("device_name")) mqtt.deviceName = m["device_name"].as<String>();
        else if (m.containsKey("deviceName")) mqtt.deviceName = m["deviceName"].as<String>();
        if (m.containsKey("allow_overlay")) mqtt.allow_overlay = m["allow_overlay"].as<bool>();
        if (m.containsKey("use_showcase_broker")) mqtt.use_showcase_broker = m["use_showcase_broker"].as<bool>();
        if (m.containsKey("ingame_showcase_enabled")) mqtt.ingame_showcase_enabled = m["ingame_showcase_enabled"].as<bool>();
        if (m.containsKey("ingame_save_to_sd")) mqtt.ingame_save_to_sd = m["ingame_save_to_sd"].as<bool>();
        if (m.containsKey("ingame_override_existing")) mqtt.ingame_override_existing = m["ingame_override_existing"].as<bool>();
        if (m.containsKey("ingame_cycle_mode")) mqtt.ingame_cycle_mode = m["ingame_cycle_mode"].as<String>();
        if (m.containsKey("ingame_marquee_interval_sec")) mqtt.ingame_marquee_interval_sec = m["ingame_marquee_interval_sec"].as<int>();
        if (m.containsKey("card_style_source")) mqtt.card_style_source = m["card_style_source"].as<String>();
        if (m.containsKey("include_card_intro")) mqtt.include_card_intro = m["include_card_intro"].as<bool>();
        if (m.containsKey("card_layout")) mqtt.card_layout = m["card_layout"].as<String>();
        if (m.containsKey("card_theme")) mqtt.card_theme = m["card_theme"].as<String>();
        if (m.containsKey("show_poster")) mqtt.show_poster = m["show_poster"].as<bool>();
        else if (m.containsKey("include_poster")) mqtt.show_poster = m["include_poster"].as<bool>();
        if (m.containsKey("show_synopsis")) mqtt.show_synopsis = m["show_synopsis"].as<bool>();
        else if (m.containsKey("include_synopsis")) mqtt.show_synopsis = m["include_synopsis"].as<bool>();
        if (m.containsKey("text_scroll_speed")) mqtt.text_scroll_speed = m["text_scroll_speed"].as<String>();
        if (m.containsKey("jacket_panorama")) mqtt.jacket_panorama = m["jacket_panorama"].as<bool>();
        if (m.containsKey("marquee_panorama")) mqtt.marquee_panorama = m["marquee_panorama"].as<bool>();
        if (m.containsKey("snapshot_panorama_count")) mqtt.snapshot_panorama_count = m["snapshot_panorama_count"].as<int>();
        if (m.containsKey("show_video")) mqtt.show_video = m["show_video"].as<bool>();
        else if (m.containsKey("include_video")) mqtt.show_video = m["include_video"].as<bool>();
        if (m.containsKey("video_max_duration_s")) mqtt.video_max_duration_s = m["video_max_duration_s"].as<int>();
        if (m.containsKey("video_fps")) mqtt.video_fps = m["video_fps"].as<int>();
        if (m.containsKey("video_mode")) mqtt.video_mode = m["video_mode"].as<String>();
        if (m.containsKey("color_boost")) mqtt.color_boost = m["color_boost"].as<String>();
        if (m.containsKey("sync_show_hiscores")) mqtt.sync_show_hiscores = m["sync_show_hiscores"].as<bool>();
        if (m.containsKey("sync_show_ra")) mqtt.sync_show_ra = m["sync_show_ra"].as<bool>();
        if (m.containsKey("sync_celebrate_events")) mqtt.sync_celebrate_events = m["sync_celebrate_events"].as<bool>();
        if (m.containsKey("sync_card_duration_sec")) mqtt.sync_card_duration_sec = m["sync_card_duration_sec"].as<int>();
        if (m.containsKey("ra_web_api_key")) mqtt.ra_web_api_key = m["ra_web_api_key"].as<String>();
        if (m.containsKey("auto_sync_console_power")) mqtt.auto_sync_console_power = m["auto_sync_console_power"].as<bool>();
        if (m.containsKey("console_host")) mqtt.console_host = m["console_host"].as<String>();
    }

    // Older builds also stored "enabled" and "topic_prefix" here; they are no longer used and are
    // dropped on the next save.
    if (doc.containsKey("data_mqtt")) {
        JsonObjectConst d = doc["data_mqtt"];
        dataMqtt.broker = d["broker"] | dataMqtt.broker;
        dataMqtt.port = d["port"] | dataMqtt.port;
        dataMqtt.user = d["user"] | dataMqtt.user;
        dataMqtt.pass = d["pass"] | dataMqtt.pass;
    }

    if (doc.containsKey("showcase")) {
        JsonObjectConst sc = doc["showcase"];
        if (sc.containsKey("enabled")) showcase.enabled = sc["enabled"].as<bool>();
        showcase.server_url = normalizeMdnsEndpointUrl(String(sc["server_url"] | showcase.server_url), true);
        showcase.transport_mode = normalizeShowcaseTransportMode(String(sc["transport_mode"] | showcase.transport_mode));
        if (sc.containsKey("use_showcase_broker")) showcase.use_showcase_broker = sc["use_showcase_broker"].as<bool>();
        showcase.mqtt_broker_source = sc["mqtt_broker_source"] | showcase.mqtt_broker_source;
        showcase.mqtt_custom_url = normalizeMdnsEndpointUrl(String(sc["mqtt_custom_url"] | showcase.mqtt_custom_url), false);
    }

    if (doc.containsKey("rotation")) {
        rotation.clear();
        JsonArrayConst rotArr = doc["rotation"].as<JsonArrayConst>();
        for (JsonObjectConst rotObj : rotArr) {
            RotationEntry entry;
            entry.instance_id = rotObj["instance_id"] | "";
            entry.duration_sec = rotObj["duration_sec"] | 15;
            if (rotObj.containsKey("overlays") && rotObj["overlays"].is<JsonObjectConst>() && rotObj["overlays"].containsKey("fighter")) {
                entry.overlays.fighter = rotObj["overlays"]["fighter"].as<bool>() ? FighterOverride::Enabled : FighterOverride::Disabled;
            } else if (rotObj.containsKey("fighter_overlay")) {
                entry.overlays.fighter = rotObj["fighter_overlay"].as<bool>() ? FighterOverride::Enabled : FighterOverride::Disabled;
            } else {
                entry.overlays.fighter = FighterOverride::Unspecified;
            }
            rotation.push_back(entry);
        }
    }

    if (doc.containsKey("instances")) {
        instances.clear();
        JsonArrayConst instArr = doc["instances"].as<JsonArrayConst>();
        for (JsonObjectConst instObj : instArr) {
            EngineInstance inst;
            inst.instance_id = instObj["instance_id"] | "";
            inst.engine_id = instObj["engine_id"] | "";
            if (instObj.containsKey("config")) {
                JsonObjectConst confObj = instObj["config"];
                for (JsonPairConst configPair : confObj) {
                    if (configPair.value().is<int>()) {
                        inst.config.setInt(configPair.key().c_str(), configPair.value().as<int>());
                    } else if (configPair.value().is<float>()) {
                        inst.config.setString(configPair.key().c_str(), String(configPair.value().as<float>()));
                    } else if (configPair.value().is<bool>()) {
                        inst.config.setBool(configPair.key().c_str(), configPair.value().as<bool>());
                    } else {
                        inst.config.setString(configPair.key().c_str(), configPair.value().as<String>());
                    }
                }
            }
            instances.push_back(inst);
        }
    } else if (doc.containsKey("engines")) {
        instances.clear();
        JsonObjectConst engObj = doc["engines"].as<JsonObjectConst>();
        for (JsonPairConst kv : engObj) {
            String instanceId = kv.key().c_str();
            
            EngineInstance inst;
            inst.instance_id = instanceId;
            inst.engine_id = kv.value()["engine_id"] | "";
            
            JsonObjectConst confObj = kv.value()["config"];
            for (JsonPairConst configPair : confObj) {
                if (configPair.value().is<int>()) {
                    inst.config.setInt(configPair.key().c_str(), configPair.value().as<int>());
                } else if (configPair.value().is<float>()) {
                    inst.config.setString(configPair.key().c_str(), String(configPair.value().as<float>()));
                } else if (configPair.value().is<bool>()) {
                    inst.config.setBool(configPair.key().c_str(), configPair.value().as<bool>());
                } else {
                    inst.config.setString(configPair.key().c_str(), configPair.value().as<String>());
                }
            }
            instances.push_back(inst);
        }
    }

    // Auto-migrate legacy per-engine showcase network settings if system showcase settings are not yet set
    if (!doc.containsKey("showcase")) {
        for (const auto& inst : instances) {
            if (inst.engine_id == "retro_games" || inst.engine_id == "movie_showcase" ||
                inst.engine_id == "series_showcase" || inst.engine_id == "anime_showcase") {
                String sUrl = inst.config.getString("server_url", "");
                if (!sUrl.isEmpty() && sUrl != "http://192.168.1.50:8000" && sUrl != "http://127.0.0.1:8080") {
                    showcase.enabled = true;
                    showcase.server_url = sUrl;
                    showcase.transport_mode = normalizeShowcaseTransportMode(inst.config.getString("transport_mode", "mqtt_tcp"));
                    showcase.use_showcase_broker = inst.config.getBool("use_showcase_broker", true);
                    showcase.mqtt_broker_source = inst.config.getString("mqtt_broker_source", "showcase_builtin");
                    showcase.mqtt_custom_url = inst.config.getString("mqtt_custom_url", "");
                    break;
                }
            }
        }
    }

    // Bootstrap the rotation only when the persisted config never declared one. A config
    // that explicitly stores "rotation": [] means the user emptied it on purpose, and
    // re-seeding it on every boot would resurrect screens they had just removed.
    SanitizeResult san = ConfigSanitizer::sanitize(*this, !doc.containsKey("rotation"));
    bool hadLegacyTopics = false;
    if (doc.containsKey("mqtt")) {
        JsonObjectConst m = doc["mqtt"];
        if (m.containsKey("topic_batocera") || m.containsKey("topic_recalbox")) {
            hadLegacyTopics = true;
        }
    }
    if (san.modified || hadLegacyTopics) {
        LOGI("ConfigLoader", "Config sanitized or legacy topics pruned, saving back to SD.");
        saveToSD("/config.json");
    }

    publishSnapshot();
    return true;
}

void ConfigLoader::buildJsonScratch(SpiRamJsonDocument& doc) const {
    doc.clear();

    doc["schema_version"] = schema_version;

    JsonObject sysObj = doc.createNestedObject("system");
    sysObj["timezone"] = system.timezone;
    sysObj["format24h"] = system.format24h;
    sysObj["lang"] = system.lang;
    sysObj["unit"] = system.unit;
    sysObj["temp_offset"] = system.temp_offset;
    sysObj["night_mode_enabled"] = system.night_mode_enabled;
    sysObj["turn_off_at"] = system.turn_off_at;
    sysObj["wake_up_at"] = system.wake_up_at;
    sysObj["night_brightness"] = system.night_brightness;
    sysObj["idle_fighter_enabled"] = system.idle_fighter_enabled;
    sysObj["idle_fighter_interval"] = system.idle_fighter_interval;
    sysObj["idle_fighter_speed"] = system.idle_fighter_speed;
    sysObj["api_auth_enabled"] = system.api_auth_enabled;
    sysObj["api_token"] = system.api_token;
    sysObj["ota_auto_check"] = system.ota_auto_check;

    JsonObject dispObj = doc.createNestedObject("display");
    dispObj["width"] = matrix.width;
    dispObj["height"] = matrix.height;
    dispObj["panelType"] = matrix.panelType;
    dispObj["chainLength"] = matrix.chainLength;
    dispObj["powerLimitPercent"] = matrix.powerLimitPercent;
    dispObj["render_pipeline"] = matrix.render_pipeline;
    dispObj["colorDepth"] = matrix.colorDepth;
    dispObj["dynamicColorDepth"] = matrix.dynamicColorDepth;
    dispObj["dynamic_color_depth"] = matrix.dynamicColorDepth;
    dispObj["rgbSequence"] = matrix.rgbSequence;
    dispObj["limitRefreshRateHz"] = matrix.limitRefreshRateHz;
    dispObj["driverChip"] = matrix.driverChip;
    dispObj["clkPhase"] = matrix.clkPhase;
    dispObj["signalDamping"] = matrix.signalDamping;
    dispObj["latchBlanking"] = matrix.latchBlanking;
    dispObj["rowAddressMode"] = matrix.rowAddressMode;
    dispObj["rotation_offset"] = matrix.rotation_offset;
    dispObj["auto_rotate"] = matrix.auto_rotate;
    dispObj["rotation_transition"] = matrix.rotation_transition;
    dispObj["rotation_transition_duration_ms"] = matrix.rotation_transition_duration_ms;
    dispObj["slot_transition"] = matrix.slot_transition;
    dispObj["slot_transition_duration_ms"] = matrix.slot_transition_duration_ms;
    dispObj["matrix_power"] = matrix.matrix_power;

    JsonObject wObj = doc.createNestedObject("wifi");
    wObj["ssid"] = wifi.ssid;
    wObj["password"] = wifi.password;
    wObj["hostname"] = wifi.hostname;

    JsonObject mObj = doc.createNestedObject("mqtt");
    mObj["enabled"] = mqtt.enabled;
    mObj["broker"] = mqtt.broker;
    mObj["port"] = mqtt.port;
    mObj["user"] = mqtt.user;
    mObj["pass"] = mqtt.pass;
    mObj["deviceName"] = mqtt.deviceName;
    mObj["allow_overlay"] = mqtt.allow_overlay;
    mObj["use_showcase_broker"] = mqtt.use_showcase_broker;
    mObj["ingame_showcase_enabled"] = mqtt.ingame_showcase_enabled;
    mObj["ingame_save_to_sd"] = mqtt.ingame_save_to_sd;
    mObj["ingame_override_existing"] = mqtt.ingame_override_existing;
    mObj["ingame_cycle_mode"] = mqtt.ingame_cycle_mode;
    mObj["ingame_marquee_interval_sec"] = mqtt.ingame_marquee_interval_sec;
    mObj["card_style_source"] = mqtt.card_style_source;
    mObj["include_card_intro"] = mqtt.include_card_intro;
    mObj["card_layout"] = mqtt.card_layout;
    mObj["card_theme"] = mqtt.card_theme;
    mObj["show_poster"] = mqtt.show_poster;
    mObj["show_synopsis"] = mqtt.show_synopsis;
    mObj["text_scroll_speed"] = mqtt.text_scroll_speed;
    mObj["jacket_panorama"] = mqtt.jacket_panorama;
    mObj["marquee_panorama"] = mqtt.marquee_panorama;
    mObj["snapshot_panorama_count"] = mqtt.snapshot_panorama_count;
    mObj["show_video"] = mqtt.show_video;
    mObj["video_max_duration_s"] = mqtt.video_max_duration_s;
    mObj["video_fps"] = mqtt.video_fps;
    mObj["video_mode"] = mqtt.video_mode;
    mObj["color_boost"] = mqtt.color_boost;
    mObj["sync_show_hiscores"] = mqtt.sync_show_hiscores;
    mObj["sync_show_ra"] = mqtt.sync_show_ra;
    mObj["sync_celebrate_events"] = mqtt.sync_celebrate_events;
    mObj["sync_card_duration_sec"] = mqtt.sync_card_duration_sec;
    mObj["ra_web_api_key"] = mqtt.ra_web_api_key;
    mObj["auto_sync_console_power"] = mqtt.auto_sync_console_power;
    mObj["console_host"] = mqtt.console_host;

    JsonObject dObj = doc.createNestedObject("data_mqtt");
    dObj["broker"] = dataMqtt.broker;
    dObj["port"] = dataMqtt.port;
    dObj["user"] = dataMqtt.user;
    dObj["pass"] = dataMqtt.pass;

    JsonObject scObj = doc.createNestedObject("showcase");
    scObj["enabled"] = showcase.enabled;
    scObj["server_url"] = showcase.server_url;
    scObj["transport_mode"] = showcase.transport_mode;
    scObj["use_showcase_broker"] = showcase.use_showcase_broker;
    scObj["mqtt_broker_source"] = showcase.mqtt_broker_source;
    scObj["mqtt_custom_url"] = showcase.mqtt_custom_url;

    JsonArray rotArr = doc.createNestedArray("rotation");
    for (const auto& rot : rotation) {
        JsonObject rObj = rotArr.createNestedObject();
        rObj["instance_id"] = rot.instance_id;
        rObj["duration_sec"] = rot.duration_sec;
        if (rot.overlays.fighter != FighterOverride::Unspecified) {
            JsonObject ovObj = rObj.createNestedObject("overlays");
            ovObj["fighter"] = (rot.overlays.fighter == FighterOverride::Enabled);
        }
    }

    JsonArray instArr = doc.createNestedArray("instances");
    for (const auto& inst : instances) {
        JsonObject instNode = instArr.createNestedObject();
        instNode["instance_id"] = inst.instance_id;
        instNode["engine_id"] = inst.engine_id;
        
        JsonObject confNode = instNode.createNestedObject("config");
        for (const auto& ckv : inst.config.getDictionary()) {
            confNode[ckv.first] = ckv.second;
        }
    }

}

String ConfigLoader::serializeToJson(bool pretty) const {
    SpiRamJsonDocument doc(kJsonScratchCapacity);
    buildJsonScratch(doc);
    String output;
    if (pretty) {
        serializeJsonPretty(doc, output);
    } else {
        serializeJson(doc, output);
    }
    return output;
}

static bool repairTruncatedJson(std::vector<char>& buf) {
    while (!buf.empty() && (buf.back() == '\0' || isspace((unsigned char)buf.back()))) {
        buf.pop_back();
    }
    if (buf.empty()) return false;

    // 1. Check if truncated inside an open string (odd count of unescaped quotes)
    bool inString = false;
    bool escaped = false;
    for (size_t i = 0; i < buf.size(); i++) {
        char c = buf[i];
        if (escaped) { escaped = false; continue; }
        if (c == '\\' && inString) { escaped = true; continue; }
        if (c == '"') { inString = !inString; continue; }
    }
    if (inString) {
        // Discard the unclosed string back to its opening quote
        int openQuote = -1;
        for (int i = (int)buf.size() - 1; i >= 0; i--) {
            if (buf[i] == '"' && (i == 0 || buf[i - 1] != '\\')) {
                openQuote = i;
                break;
            }
        }
        if (openQuote >= 0) {
            buf.resize(openQuote);
        }
    }

    // 2. Strip trailing whitespace, commas, colons
    while (!buf.empty()) {
        char c = buf.back();
        if (c == '\0' || isspace((unsigned char)c) || c == ',' || c == ':') {
            buf.pop_back();
        } else {
            break;
        }
    }
    if (buf.empty()) return false;

    // 3. Ensure the last element in an object isn't a dangling key without a value
    if (!buf.empty() && buf.back() == '"') {
        int quoteStart = -1;
        for (int i = (int)buf.size() - 2; i >= 0; i--) {
            if (buf[i] == '"' && (i == 0 || buf[i - 1] != '\\')) {
                quoteStart = i;
                break;
            }
        }
        if (quoteStart >= 0) {
            int prev = quoteStart - 1;
            while (prev >= 0 && isspace((unsigned char)buf[prev])) prev--;
            if (prev >= 0 && (buf[prev] == ',' || buf[prev] == '{')) {
                buf.resize(prev >= 0 && buf[prev] == ',' ? prev : quoteStart);
                while (!buf.empty() && (buf.back() == '\0' || isspace((unsigned char)buf.back()) || buf.back() == ',')) {
                    buf.pop_back();
                }
            }
        }
    }
    if (buf.empty()) return false;

    // 4. Balance open structures up to this point
    std::vector<char> stack;
    inString = false;
    escaped = false;
    for (size_t i = 0; i < buf.size(); i++) {
        char c = buf[i];
        if (escaped) { escaped = false; continue; }
        if (c == '\\' && inString) { escaped = true; continue; }
        if (c == '"') { inString = !inString; continue; }
        if (!inString) {
            if (c == '{' || c == '[') stack.push_back(c);
            else if (c == '}' && !stack.empty() && stack.back() == '{') stack.pop_back();
            else if (c == ']' && !stack.empty() && stack.back() == '[') stack.pop_back();
        }
    }

    // 5. Close any unclosed parent arrays and root object
    while (!stack.empty()) {
        char open = stack.back();
        stack.pop_back();
        buf.push_back(open == '{' ? '}' : ']');
    }
    buf.push_back('\0');
    return true;
}

bool ConfigLoader::loadFromSD(const char* filepath) {
    SdLockGuard lock(pdMS_TO_TICKS(3000));
    if (!lock) {
        LOGE("ConfigLoader", "Cannot load %s: SD busy (mutex timeout)", filepath);
        return false;
    }

    // 1. Check for modular configuration or legacy migration
    SdConfigStorage sdStorage;
    ModularConfigManager mgr(sdStorage);

    // If /config/hardware.json already exists, load modularly (micro-buffers, fast, low DRAM)
    if (sdStorage.exists("/config/hardware.json") && sdStorage.exists("/config/system.json")) {
        LOGI("ConfigLoader", "Loading modular configuration from /config/...");
        if (mgr.loadAll(*this)) {
            if (wifi.ssid.isEmpty() || wifi.ssid == "MyNetwork") {
                autoHealNetworkFromBackups(sdStorage, mgr, filepath);
            }
            if (sdStorage.exists(filepath)) {
                String bakPath = String(filepath) + ".bak";
                if (!sdStorage.exists(bakPath.c_str())) {
                    String legacyContent;
                    if (sdStorage.readString(filepath, legacyContent) && legacyContent.length() >= 16) {
                        sdStorage.writeStringAtomic(bakPath.c_str(), legacyContent);
                    }
                }
                sdStorage.remove(filepath);
            }
            bool hadPlaylist = sdStorage.exists("/config/playlist.json");
            ConfigSanitizer::sanitize(*this, !hadPlaylist);
            publishSnapshot();
            LOGI("ConfigLoader", "Modular configuration loaded successfully from /config/.");
            return true;
        }
    }

    // Otherwise, check for legacy /config.json and migrate to /config/
    if (mgr.checkAndMigrateLegacy(*this, filepath)) {
        publishSnapshot();
        LOGI("ConfigLoader", "Legacy configuration migrated and loaded successfully.");
        return true;
    }

    auto tryLoad = [this](const char* path) -> bool {
        if (!sd.exists(path)) return false;
        FsFile f = sd.open(path, FILE_OPEN_READ);
        if (!f) return false;
        size_t fsize = f.size();
        LOGI("ConfigLoader", "Reading %s (%u bytes)...", path, (unsigned)fsize);
        if (fsize == 0 || fsize > 65536) {
            LOGW("ConfigLoader", "File %s invalid size: %u bytes", path, (unsigned)fsize);
            f.close();
            return false;
        }

        std::vector<char> buffer(fsize + 1);
        size_t bytesRead = f.read((uint8_t*)buffer.data(), fsize);
        f.close();

        if (bytesRead != fsize) {
            LOGE("ConfigLoader", "Short read on %s: expected %u, got %u", path, (unsigned)fsize, (unsigned)bytesRead);
            return false;
        }
        buffer[fsize] = '\0';

        // Skip BOM or leading garbage until '{'
        size_t start = 0;
        if (fsize >= 3 && (uint8_t)buffer[0] == 0xEF && (uint8_t)buffer[1] == 0xBB && (uint8_t)buffer[2] == 0xBF) {
            start = 3;
            LOGI("ConfigLoader", "Skipped UTF-8 BOM (3 bytes)");
        }
        while (start < fsize && isspace((unsigned char)buffer[start])) {
            start++;
        }

        // If file starts directly with key like "system": or "matrix": without opening '{', insert it
        if (start < fsize && buffer[start] != '{') {
            size_t firstBrace = start;
            while (firstBrace < fsize && buffer[firstBrace] != '{') firstBrace++;
            if (firstBrace < fsize) {
                LOGW("ConfigLoader", "Skipped %u bytes before opening '{'", (unsigned)(firstBrace - start));
                start = firstBrace;
            } else if (buffer[start] == '"') {
                LOGW("ConfigLoader", "Detected missing opening '{', wrapping root object...");
                buffer.insert(buffer.begin() + start, '{');
                buffer.push_back('}');
                buffer.push_back('\0');
                fsize = buffer.size() - 1;
            }
        }

        if (start > 0) {
            buffer.erase(buffer.begin(), buffer.begin() + start);
            fsize = buffer.size() - 1;
        }

        // Keep a pristine backup of buffer before any parsing
        // (deserializeJson on non-const char* mutates the buffer in Zero-Copy mode!)
        std::vector<char> repairBuffer = buffer;

        // Transient scratch document, released when tryLoad() returns.
        SpiRamJsonDocument doc(kJsonScratchCapacity);
        // Pass const char* to prevent zero-copy in-place mutation of buffer
        DeserializationError error = deserializeJson(doc, static_cast<const char*>(buffer.data()));
        bool wasRepaired = false;

        if (error == DeserializationError::IncompleteInput || error == DeserializationError::InvalidInput) {
            LOGW("ConfigLoader", "Attempting auto-repair on %s (%s)...", path, error.c_str());
            if (repairTruncatedJson(repairBuffer)) {
                doc.clear();
                error = deserializeJson(doc, static_cast<const char*>(repairBuffer.data()));
                if (!error) {
                    LOGI("ConfigLoader", "REPAIR SUCCESS: Recovered config from %s!", path);
                    wasRepaired = true;
                }
            }
        }

        if (error) {
            LOGE("ConfigLoader", "JSON parse error in %s (%u bytes, doc cap %u): %s",
                 path, (unsigned)fsize, (unsigned)doc.capacity(), error.c_str());
            return false;
        }
        bool parsed = this->parseFromJsonDoc(doc);
        if (parsed && wasRepaired) {
            LOGI("ConfigLoader", "Rewriting cleanly repaired configuration to SD card (%s)...", path);
            this->saveToSD(path);
        }
        return parsed;
    };

    bool loaded = tryLoad(filepath);
    if (!loaded) {
        String bakPath = String(filepath) + ".bak";
        if (sd.exists(bakPath.c_str())) {
            LOGW("ConfigLoader", "Primary file %s failed. Recovering from %s...", filepath, bakPath.c_str());
            loaded = tryLoad(bakPath.c_str());
            if (loaded) {
                LOGI("ConfigLoader", "RECOVERY SUCCESS: Restored configuration from %s", bakPath.c_str());
            }
        }
    }

    if (loaded) {
        LOGI("ConfigLoader", "Configuration loaded successfully from %s", filepath);
        return true;
    } else {
        LOGE("ConfigLoader", "Failed to load %s and backup. Using defaults.", filepath);
        return false;
    }
}

bool __attribute__((noinline)) ConfigLoader::autoHealNetworkFromBackups(
    IConfigStorage& storage,
    ModularConfigManager& mgr,
    const char* filepath
) {
    if (!wifi.ssid.isEmpty() && wifi.ssid != "MyNetwork") {
        return false;
    }
    String bakPath = String(filepath) + ".bak";
    const char* candidates[2] = { filepath, bakPath.c_str() };
    for (int i = 0; i < 2; ++i) {
        String raw;
        if (!storage.readString(candidates[i], raw) || raw.length() < 16) continue;
        // Allocate transient ConfigLoader on the heap (never on loopTask's 8 KB stack)
        std::unique_ptr<ConfigLoader> backupCfg(new (std::nothrow) ConfigLoader());
        if (!backupCfg) {
            LOGE("ConfigLoader", "Out of heap allocating transient ConfigLoader for network auto-heal");
            break;
        }
        if (!backupCfg->parseFromJson(raw.c_str())) continue;
        if (!backupCfg->wifi.ssid.isEmpty() && backupCfg->wifi.ssid != "MyNetwork") {
            LOGW("ConfigLoader", "Auto-healing empty Wi-Fi credentials in /config/network.json from %s (SSID: '%s')",
                 candidates[i], backupCfg->wifi.ssid.c_str());
            wifi = backupCfg->wifi;
            if (!mqtt.enabled && backupCfg->mqtt.enabled) mqtt = backupCfg->mqtt;
            if (dataMqtt.broker.isEmpty() && !backupCfg->dataMqtt.broker.isEmpty()) dataMqtt = backupCfg->dataMqtt;
            if (!showcase.enabled && backupCfg->showcase.enabled) showcase = backupCfg->showcase;
            mgr.saveNetwork(wifi, mqtt, dataMqtt, &showcase);
            return true;
        }
    }
    return false;
}

bool __attribute__((noinline)) ConfigLoader::tryLoadFallbackMatrixFromStorage(
    IConfigStorage& storage,
    MatrixConfig& outMatrix,
    uint16_t maxTotalW,
    uint16_t maxTotalH,
    const char* filepath
) const {
    String bakPath = String(filepath) + ".bak";
    const char* candidates[2] = { bakPath.c_str(), filepath };
    for (int i = 0; i < 2; ++i) {
        String raw;
        if (!storage.readString(candidates[i], raw) || raw.length() < 16) continue;
        // Allocate transient ConfigLoader on the heap (never on loopTask's 8 KB stack)
        std::unique_ptr<ConfigLoader> backupCfg(new (std::nothrow) ConfigLoader());
        if (!backupCfg) {
            LOGE("ConfigLoader", "Out of heap allocating transient ConfigLoader for matrix fallback");
            break;
        }
        if (!backupCfg->parseFromJson(raw.c_str())) continue;
        int w = backupCfg->matrix.width;
        int h = backupCfg->matrix.height;
        int c = backupCfg->matrix.chainLength;
        if (w >= 16 && h >= 16 && c >= 1) {
            uint32_t totalW = static_cast<uint32_t>(w) * static_cast<uint32_t>(c);
            uint32_t totalH = static_cast<uint32_t>(h);
            if (totalW <= maxTotalW && totalH <= maxTotalH) {
                outMatrix = backupCfg->matrix;
                LOGI("ConfigLoader", "Recovered valid fallback MatrixConfig (%dx%d, Chain %d) from %s",
                     w, h, c, candidates[i]);
                return true;
            }
        }
    }
    return false;
}

bool ConfigLoader::tryLoadFallbackMatrixFromBackups(
    MatrixConfig& outMatrix,
    uint16_t maxTotalW,
    uint16_t maxTotalH,
    const char* filepath
) const {
    SdConfigStorage sdStorage;
    return tryLoadFallbackMatrixFromStorage(sdStorage, outMatrix, maxTotalW, maxTotalH, filepath);
}

bool ConfigLoader::saveToSD(const char* filepath) {
    return saveDomainsToSD(CONFIG_DOMAIN_ALL, filepath);
}

bool ConfigLoader::saveDomainsToSD(uint8_t domainMask, const char* filepath) {
    SdLockGuard lock(pdMS_TO_TICKS(5000));
    if (!lock) {
        LOGE("ConfigLoader", "Cannot save %s: SD busy (mutex timeout)", filepath);
        return false;
    }

    const bool isMainConfig = (strcmp(filepath, "/config.json") == 0);
    SdConfigStorage sdStorage;
    std::unique_ptr<ModularConfigManager> mgr;
    if (isMainConfig) {
        mgr.reset(new (std::nothrow) ModularConfigManager(sdStorage));
    }
    publishSnapshot();

    bool modularOk = false;
    if (isMainConfig && mgr) {
        modularOk = mgr->saveDomains(*this, domainMask);
        if (modularOk) {
            LOGI("ConfigLoader", "Modular configuration (mask=0x%02X) saved successfully to /config/.",
                 static_cast<unsigned>(domainMask));
            return true;
        } else {
            LOGW("ConfigLoader", "Modular configuration save (mask=0x%02X) encountered an error.",
                 static_cast<unsigned>(domainMask));
        }
    }

    // Build the document in a transient scratch and measure it; the text itself is streamed
    // straight into the file below, so no transient String is allocated during a save.
    size_t jsonLen = 0;
    size_t written = 0;
    String bakPath = String(filepath) + ".bak";
    {
    size_t neededCap = 2048 + instances.size() * 384 + rotation.size() * 128;
    if (neededCap > kJsonScratchCapacity) neededCap = kJsonScratchCapacity;
    if (neededCap < 3072) neededCap = 3072;
    SpiRamJsonDocument doc(neededCap);
    buildJsonScratch(doc);
    if (doc.overflowed() || doc.capacity() == 0) {
        if (modularOk) {
            LOGW("ConfigLoader", "Transient scratch overflowed capacity (%u bytes) for legacy monolithic file, but modular config in /config/ was saved successfully.",
                 (unsigned)doc.capacity());
            return true;
        }
        LOGE("ConfigLoader", "CRITICAL: JSON document overflowed capacity (%u bytes)! Refusing to write truncated config to %s",
             (unsigned)doc.capacity(), filepath);
        return false;
    }
    jsonLen = measureJsonPretty(doc);
    if (jsonLen < 30) {
        if (modularOk) return true;
        LOGE("ConfigLoader", "Refusing to save truncated JSON to %s (len=%u)", filepath, (unsigned)jsonLen);
        return false;
    }

    // 1. Remove previous backup if exists
    if (sd.exists(bakPath.c_str())) {
        sd.remove(bakPath.c_str());
    }

    // 2. If current config exists, back it up to .bak
    if (sd.exists(filepath)) {
        sd.rename(filepath, bakPath.c_str());
    }

    // 3. Write new config directly to filepath
    FsFile f = sd.open(filepath, FILE_OPEN_WRITE);
    if (!f) {
        LOGE("ConfigLoader", "Failed to open %s for writing, restoring backup...", filepath);
        if (sd.exists(bakPath.c_str())) {
            sd.rename(bakPath.c_str(), filepath);
        }
        return modularOk;
    }

    written = serializeJsonPretty(doc, f);
    f.flush();
    f.close();
    }

    if (written >= jsonLen) {
        LOGI("ConfigLoader", "Configuration saved successfully to %s (%d bytes)", filepath, (int)written);
        return true;
    }

    if (modularOk) {
        LOGW("ConfigLoader", "Legacy monolithic write incomplete (%d/%d bytes), but modular config is valid.",
             (int)written, (int)jsonLen);
        return true;
    }

    // A short write leaves a truncated, unparsable config behind. The previous version
    // is still intact in the .bak file, so roll back to it rather than keeping the
    // corrupted one: SD writes do fail under memory pressure, and losing the whole
    // configuration on a transient failure is not acceptable.
    LOGE("ConfigLoader", "Incomplete write to %s (%d/%d bytes), restoring backup...",
         filepath, (int)written, (int)jsonLen);
    sd.remove(filepath);
    if (sd.exists(bakPath.c_str())) {
        sd.rename(bakPath.c_str(), filepath);
    }
    return false;
}
