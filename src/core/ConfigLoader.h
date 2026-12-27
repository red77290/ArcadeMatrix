#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <vector>
#include <mutex>
#include <atomic>
#include <functional>
#include "DictionaryEngineConfig.h"
#include "SpiRamJsonDocument.h"

struct EngineInstance {
    String instance_id;
    String engine_id;
    DictionaryEngineConfig config;
};

enum class FighterOverride : uint8_t {
    Unspecified = 0, ///< Field absent in playlist entry: inherit global setting
    Disabled    = 1, ///< Field explicitly "fighter": false in item
    Enabled     = 2  ///< Field explicitly "fighter": true in item
};

struct OverlayConfig {
    FighterOverride fighter;

    OverlayConfig() : fighter(FighterOverride::Disabled) {}
    explicit OverlayConfig(FighterOverride f) : fighter(f) {}
    explicit OverlayConfig(bool f) : fighter(f ? FighterOverride::Enabled : FighterOverride::Disabled) {}
};

struct RotationEntry {
    String instance_id;
    int duration_sec;
    OverlayConfig overlays;

    RotationEntry() : instance_id(""), duration_sec(15), overlays() {}
    RotationEntry(String id, int dur = 15, OverlayConfig ov = OverlayConfig{})
        : instance_id(id), duration_sec(dur), overlays(ov) {}
};

struct MatrixConfig {
    int width;
    int height;
    String panelType;
    int chainLength;
    int powerLimitPercent;
    int colorDepth;
    bool dynamicColorDepth = false;
    String rgbSequence;
    int limitRefreshRateHz;
    String driverChip;
    bool clkPhase;
    bool signalDamping = false;
    int latchBlanking;
    int rowAddressMode;
    bool matrix_power = true;
    int rotation_offset = 0;
    bool auto_rotate = true;
    String rotation_transition = "vortex";
    int rotation_transition_duration_ms = 400;
    String render_pipeline = "auto";
    String slot_transition = "none";            ///< effect played when the rotation moves to the next slot
    int slot_transition_duration_ms = 500;
};

enum class Hub75RowDecoder : uint8_t {
    Binary138 = 0,   ///< Default 3-to-8 binary ABCDE decoder (74HC138)
    ShiftReg595 = 1, ///< Shift register row driver (595 / SM5368)
    Sm5266p = 5      ///< SM5266P shift register + DE row driver
};

/// Maps persisted `row_address_mode` to an active ESP32 HUB75 line decoder.
/// Legacy values (2..4) and out-of-range inputs safely fall back to Binary138.
inline Hub75RowDecoder resolveHub75RowDecoder(int rowAddressMode) {
    if (rowAddressMode == 5) return Hub75RowDecoder::Sm5266p;
    if (rowAddressMode == 1) return Hub75RowDecoder::ShiftReg595;
    return Hub75RowDecoder::Binary138;
}

struct WifiConfig {
    String ssid;
    String password;
    String hostname;

    bool hasConfiguredSsid() const {
        return ssid.length() > 0 && ssid != "MyNetwork";
    }
};

struct MqttConfig {
    bool enabled = false;
    String broker = "";
    int port = 1883;
    String user = "";
    String pass = "";
    String deviceName = "ArcadeMatrix";
    bool allow_overlay = false;
    bool use_showcase_broker = true;
    bool ingame_showcase_enabled = true;
    bool ingame_save_to_sd = false;
    bool ingame_override_existing = false;
    String ingame_cycle_mode = "once";
    int ingame_marquee_interval_sec = 45;
    String card_style_source = "showcase_profile";
    bool include_card_intro = true;
    String card_layout = "classic_split";
    String card_theme = "tinted";
    bool show_poster = true;
    bool show_synopsis = true;
    String text_scroll_speed = "4";
    bool jacket_panorama = true;
    bool marquee_panorama = false;
    int snapshot_panorama_count = 0;
    bool show_video = true;
    int video_max_duration_s = 12;
    int video_fps = 15;
    String video_mode = "auto_action";
    String color_boost = "auto";
    bool sync_show_hiscores = true;
    bool sync_show_ra = true;
    bool sync_celebrate_events = true;
    int sync_card_duration_sec = 8;
    String ra_web_api_key = "";
    bool auto_sync_console_power = false;
    String console_host = "";
};

/// Broker the MQTT Data engine connects to while it is on screen (credentials only: nothing runs
/// in the background). Separate from MqttConfig, the arcade marquee link that can take over the display.
struct DataMqttConfig {
    String broker = "";
    int port = 1883;
    String user = "";
    String pass = "";
};

struct ShowcaseConfig {
    bool enabled = false;
    String server_url = "http://dmdmediashowcase.local:8890";
    String transport_mode = "mqtt_tcp";
    bool use_showcase_broker = true;
    String mqtt_broker_source = "global";
    String mqtt_custom_url = "";
};

inline String normalizeShowcaseTransportMode(const String& rawMode) {
    String m = rawMode;
    m.trim();
    m.toLowerCase();
    if (m == "http_poll") {
        return "http_poll";
    }
    return "mqtt_tcp";
}

inline String normalizeMdnsEndpointUrl(const String& rawInput, bool migrateShowcaseLegacy = false) {
    String s = rawInput;
    s.trim();
    while (s.length() > 1 && s.endsWith("/")) {
        s = s.substring(0, s.length() - 1);
    }
    if (s.length() == 0) {
        return s;
    }
    if (migrateShowcaseLegacy && (
        s.equalsIgnoreCase("http://192.168.1.50:8000") ||
        s.equalsIgnoreCase("http://127.0.0.1:8080") ||
        s.equalsIgnoreCase("http://dmdmediashowcase:8080") ||
        s.equalsIgnoreCase("http://dmdmediashowcase.local:8080") ||
        s.equalsIgnoreCase("http://dmdmediashowcase:8890") ||
        s.equalsIgnoreCase("http://dmdmediashowcase"))) {
        return String("http://dmdmediashowcase.local:8890");
    }

    String schemePrefix = "";
    String rest = s;
    int schemeIdx = s.indexOf("://");
    if (schemeIdx > 0) {
        schemePrefix = s.substring(0, schemeIdx + 3);
        rest = s.substring(schemeIdx + 3);
    }

    String auth = rest;
    String pathSuffix = "";
    int slashIdx = rest.indexOf('/');
    if (slashIdx >= 0) {
        auth = rest.substring(0, slashIdx);
        pathSuffix = rest.substring(slashIdx);
    }

    String host = auth;
    String portSuffix = "";
    int colonIdx = auth.lastIndexOf(':');
    int closeBracket = auth.lastIndexOf(']');
    if (colonIdx > 0 && colonIdx > closeBracket) {
        host = auth.substring(0, colonIdx);
        portSuffix = auth.substring(colonIdx);
    }

    if (host.length() > 0 &&
        host.indexOf('.') < 0 &&
        host.indexOf(':') < 0 &&
        !host.equalsIgnoreCase("localhost") &&
        !host.equalsIgnoreCase("auto")) {
        host += ".local";
        return schemePrefix + host + portSuffix + pathSuffix;
    }
    return s;
}

struct SystemConfig {
    String timezone;
    bool format24h;
    String lang;
    String unit;
    float temp_offset;
    bool night_mode_enabled;
    String turn_off_at;
    String wake_up_at;
    int night_brightness;
    bool idle_fighter_enabled = false;
    int idle_fighter_interval = 60;
    int idle_fighter_speed = 100;
    bool api_auth_enabled = false;
    String api_token = "";
    bool ota_auto_check = true;
};

struct EngineInstanceSnapshot {
    String instance_id;
    String engine_id;
    DictionaryEngineConfig config;
};

struct ConfigSnapshot {
    static constexpr uint32_t MAGIC_START = 0x5A5A5A5A;
    static constexpr uint32_t MAGIC_END = 0xA5A5A5A5;
    static constexpr uint32_t CURRENT_CONFIG_SCHEMA_VERSION = 2;

    uint32_t magic_start = MAGIC_START;
    uint32_t version = 1;
    uint32_t schema_version = CURRENT_CONFIG_SCHEMA_VERSION;
    uint32_t crc32 = 0;
    MatrixConfig matrix;
    WifiConfig wifi;
    MqttConfig mqtt;
    DataMqttConfig dataMqtt;
    ShowcaseConfig showcase;
    SystemConfig system;
    std::vector<RotationEntry> rotation;
    std::vector<EngineInstanceSnapshot> instances;
    uint32_t magic_end = MAGIC_END;

    static uint32_t calculateCRC32(uint32_t ver, size_t numInstances) {
        uint32_t val[2] = { ver, static_cast<uint32_t>(numInstances) };
        uint32_t crc = 0xFFFFFFFF;
        const uint8_t* p = reinterpret_cast<const uint8_t*>(val);
        for (size_t i = 0; i < sizeof(val); ++i) {
            crc ^= p[i];
            for (int b = 0; b < 8; ++b) {
                crc = (crc >> 1) ^ (0xEDB88320 & (-(crc & 1)));
            }
        }
        return ~crc;
    }

    bool isValid() const {
        return magic_start == MAGIC_START && magic_end == MAGIC_END && crc32 == calculateCRC32(version, instances.size());
    }

    ConfigSnapshot clone() const {
        return *this;
    }

    const EngineInstanceSnapshot* getInstance(const String& instanceId) const {
        for (const auto& inst : instances) {
            if (inst.instance_id == instanceId) {
                return &inst;
            }
        }
        return nullptr;
    }
};

/**
 * @enum SlotState
 * @brief Formal state model of the SRSW triple-buffer slots (Invariant 2).
 * Documents the linearizable atomic lifecycle: FREE -> WRITING -> PUBLISHED -> READING.
 */
enum class SlotState : uint8_t {
    FREE = 0,        // Available for writer reservation
    WRITING = 1,     // Reserved and in progress of construction by Core 0
    PUBLISHED = 2,   // Valid stable snapshot available for readers
    READING = 3      // Active pinned read by Core 1 SnapshotGuard
};

enum ConfigSaveDomain : uint8_t {
    CONFIG_DOMAIN_HARDWARE  = 1 << 0,
    CONFIG_DOMAIN_SYSTEM    = 1 << 1,
    CONFIG_DOMAIN_NETWORK   = 1 << 2,
    CONFIG_DOMAIN_PLAYLIST  = 1 << 3,
    CONFIG_DOMAIN_INSTANCES = 1 << 4,
    CONFIG_DOMAIN_ALL       = 0x1F
};

class ConfigLoader;
class IConfigStorage;
class ModularConfigManager;

/**
 * @brief Move-only RAII Guard for borrowing immutable ConfigSnapshot.
 * Strictly non-copyable with explicit ownership disarming on move, guaranteeing linearizable lifetime.
 */
class ConfigSnapshotGuard {
public:
    inline ConfigSnapshotGuard(const ConfigLoader& loader, const ConfigSnapshot& snapshot, uint8_t slot)
        : _loader(&loader), _snapshot(&snapshot), _slot(slot) {}

    inline ConfigSnapshotGuard(ConfigSnapshotGuard&& other) noexcept
        : _loader(other._loader), _snapshot(other._snapshot), _slot(other._slot) {
        other._slot = 0xFF; // Disarm other
    }

    inline ~ConfigSnapshotGuard();

    inline const ConfigSnapshot& get() const { return *_snapshot; }
    inline const ConfigSnapshot* operator->() const { return _snapshot; }
    inline const ConfigSnapshot& operator*() const { return *_snapshot; }

    ConfigSnapshotGuard(const ConfigSnapshotGuard&) = delete;
    ConfigSnapshotGuard& operator=(const ConfigSnapshotGuard&) = delete;
    ConfigSnapshotGuard& operator=(ConfigSnapshotGuard&&) = delete;

private:
    const ConfigLoader* _loader = nullptr;
    const ConfigSnapshot* _snapshot = nullptr;
    uint8_t _slot = 0xFF;
};

class ConfigLoader {
public:
    ConfigLoader();
    
    void setDefaults();
    
    bool parseFromJson(const char* jsonContent);
    bool parseFromJsonDoc(const JsonDocument& doc);
    String serializeToJson(bool pretty = false) const;
    
    bool loadFromSD(const char* filepath);
    bool saveToSD(const char* filepath);
    bool saveDomainsToSD(uint8_t domainMask, const char* filepath = "/config.json");
    bool autoHealNetworkFromBackups(
        IConfigStorage& storage,
        ModularConfigManager& mgr,
        const char* filepath = "/config.json"
    );
    bool tryLoadFallbackMatrixFromStorage(
        IConfigStorage& storage,
        MatrixConfig& outMatrix,
        uint16_t maxTotalW,
        uint16_t maxTotalH,
        const char* filepath = "/config.json"
    ) const;
    bool tryLoadFallbackMatrixFromBackups(
        MatrixConfig& outMatrix,
        uint16_t maxTotalW,
        uint16_t maxTotalH,
        const char* filepath = "/config.json"
    ) const;
    
    std::vector<EngineInstance> instances;
    std::vector<RotationEntry> rotation;

    MatrixConfig matrix;
    WifiConfig wifi;
    MqttConfig mqtt;
    DataMqttConfig dataMqtt;
    ShowcaseConfig showcase;
    SystemConfig system;
    uint32_t schema_version = ConfigSnapshot::CURRENT_CONFIG_SCHEMA_VERSION;

    friend class ConfigSanitizer;
    friend class ConfigSnapshotGuard;

    /**
     * @brief Linearizable atomic reservation of the current snapshot via CAS.
     * Core 1 dereferences the snapshot payload ONLY after CAS PUBLISHED -> READING succeeds.
     * This is the EXCLUSIVE public accessor to ConfigSnapshot.
     */
    ConfigSnapshotGuard acquireSnapshot() const;

    inline uint32_t getVersion() const {
        return _configVersion.load(std::memory_order_relaxed);
    }

    void publishSnapshot();

    /**
     * @brief Completes any pending deferred publication when executed on Core 0.
     * Complies with Invariant 2. Returns true if publication occurred.
     */
    bool checkDeferredPublish();

    bool getInstanceSnapshot(const String& instanceId, EngineInstanceSnapshot& out) const {
        ConfigSnapshotGuard guard = acquireSnapshot();
        const EngineInstanceSnapshot* inst = guard->getInstance(instanceId);
        if (inst) {
            out = *inst;
            return true;
        }
        return false;
    }

    bool hasInstance(const String& instanceId) const {
        ConfigSnapshotGuard guard = acquireSnapshot();
        return guard->getInstance(instanceId) != nullptr;
    }

    template <typename F>
    void mutate(F&& mutator) {
        std::lock_guard<std::mutex> lock(_mutex);
        mutator(*this);
        publishSnapshot_locked();
    }

    bool addInstance(const String& instanceId, const String& engineId) {
        std::lock_guard<std::mutex> lock(_mutex);
        for (const auto& inst : instances) {
            if (inst.instance_id == instanceId) return false;
        }
        instances.push_back({instanceId, engineId, {}});
        publishSnapshot_locked();
        return true;
    }

    bool removeInstance(const String& instanceId) {
        std::lock_guard<std::mutex> lock(_mutex);
        for (auto it = instances.begin(); it != instances.end(); ++it) {
            if (it->instance_id == instanceId) {
                instances.erase(it);
                publishSnapshot_locked();
                return true;
            }
        }
        return false;
    }

private:
    void releaseSnapshot(uint8_t slot) const;

    mutable std::mutex _mutex;
    std::atomic<uint32_t> _configVersion{1};
    mutable std::atomic<uint8_t> _publishedSlot{0};
    mutable std::atomic<uint32_t> _readers[3];
    mutable std::atomic<bool> _publishPending{false};
    ConfigSnapshot _snapshots[3];

    // Reused for every serializeToJson()/loadFromSD() call instead of allocating a fresh
    // 32KB DynamicJsonDocument each time. Every WebUI settings change ends up calling
    // saveToSD() -> serializeToJson(), and a transient 32KB heap allocation on every single
    // save (observed several times per second during WebUI editing sessions) was fragmenting
    // the ESP32 DRAM heap irrecoverably: freed 32KB blocks got carved up by unrelated
    // WebServer/JSON-parsing allocations before the next save needed the space again, so free
    // heap AND largest-contiguous-block both trended down permanently across a session. Both
    // saveToSD() (serialize) and loadFromSD() (deserialize) are only ever called from a single
    // context at a time (save is always under sdMutex, load only runs once at boot before any
    // other task touches config), so sharing one scratch buffer is safe.
    // The scratch document is NOT permanent: callers create a transient SpiRamJsonDocument of
    // kJsonScratchCapacity bytes (PSRAM on S3, heap on classic ESP32) and release it right
    // after use, so the 8 KB does not sit in the permanent system zone on esp32dev.
#if defined(HARDWARE_PROFILE_WAVESHARE_S3)
    static constexpr size_t kJsonScratchCapacity = 32768;
#else
    static constexpr size_t kJsonScratchCapacity = 8192;
#endif

    void buildJsonScratch(SpiRamJsonDocument& doc) const;   // fills doc from the live configuration
    void publishSnapshot_locked();
};

inline ConfigSnapshotGuard::~ConfigSnapshotGuard() {
    if (_loader && _slot != 0xFF) {
        _loader->releaseSnapshot(_slot);
    }
}


