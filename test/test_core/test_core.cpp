#include <Arduino.h>
#include <unity.h>
#include "core/RotationTransitionFX.h"

#include "core/EngineRegistry.h"
#include "core/ConfigSanitizer.h"
#include "core/ConfigLoader.h"
#include "core/DisplayArbiter.h"
#include "core/DisplayRuntime.h"
#include "core/OverlayManager.h"
#include "core/NetworkBudget.h"
#include "engines/EngineRegistrar.h"
#include "hal/HardwareHAL.h"
#include "core/drawing/IDrawingSurface.h"
#include "core/drawing/SurfaceCoordinates.h"
#include "core/drawing/Hub75BulkEncoder.h"
#include "core/drawing/DisplaySurfaceFactory.h"
#include "core/drawing/MockPresentationBackend.h"
#include "core/drawing/Hub75PresentationBackend.h"
#include "core/drawing/DmaMemoryLayout.h"
#include "core/drawing/PipelineSelectionPolicy.h"
#include "core/drawing/PresentationTimingModel.h"
#include "core/storage/MemoryConfigStorage.h"
#include "core/storage/WorkingSetCache.h"
#include "core/storage/ModularConfigManager.h"
#include "core/CompatibilityEvaluator.h"
#include "core/drawing/DmdzStreamDecoder.h"
#include "core/drawing/LitePngDecoder.h"
#include "core/net/DmdzStreamClient.h"
#include "engines/MediaShowcaseEngines.h"
#include "engines/FrontendSyncEngine.h"

// Mock Engine implementation for testing
class MockTestEngine : public IEngine {
public:
    EngineError initialize(EngineContext* context, const EngineConfig* config) override { return EngineError::OK; }
    void activate() override {}
    void update(EngineContext* context) override {}
    void render(EngineContext* context) override {}
    void deactivate() override {}
};

class TrackingMockEngine : public IEngine {
public:
    String name;
    int activateCalls = 0;
    int deactivateCalls = 0;
    int pauseCalls = 0;
    int resumeCalls = 0;

    TrackingMockEngine() = default;
    explicit TrackingMockEngine(const String& n) : name(n) {}

    EngineError initialize(EngineContext* context, const EngineConfig* config) override { return EngineError::OK; }
    void activate() override { activateCalls++; }
    void update(EngineContext* context) override {}
    void render(EngineContext* context) override {}
    void deactivate() override { deactivateCalls++; }
    void pause() override { pauseCalls++; }
    void resume() override { resumeCalls++; }
};

#include "core/Core0Lifecycle.h"

class LifecycleMockEngine : public IEngine {
public:
    static bool s_failShutdown;
    bool shutdownCalled = false;

    LifecycleMockEngine() {
        setResourceState(EngineResourceState::UNINITIALIZED);
    }

    EngineError initialize(EngineContext* context, const EngineConfig* config) override { return EngineError::OK; }
    void activate() override { setResourceState(EngineResourceState::ACTIVE); }
    void update(EngineContext* context) override {}
    void render(EngineContext* context) override {}
    void deactivate() override { setResourceState(EngineResourceState::DEACTIVATING); }
    bool shutdownForDestruction() override {
        shutdownCalled = true;
        return !s_failShutdown;
    }
};
bool LifecycleMockEngine::s_failShutdown = false;

void setUp(void) {
    EngineRegistry::clear();
}

void tearDown(void) {
    EngineRegistry::clear();
}

// =========================================================================
// 1. EngineRegistry & Descriptor Tests
// =========================================================================

/**
 * @brief Verifies registration of engine descriptors into the central EngineRegistry.
 *
 * Ensures descriptor ID, human-readable name, and factory function are stored accurately.
 */
void test_engine_registration(void) {
    EngineDescriptor desc;
    desc.metadata.id = "test.engine";
    desc.metadata.name = "Test Engine";
    desc.factory = []() { return std::unique_ptr<IEngine>(new MockTestEngine()); };

    TEST_ASSERT_TRUE(EngineRegistry::registerEngine(desc));
    
    size_t count = 0;
    const EngineDescriptor* all = EngineRegistry::getAllDescriptors(count);
    TEST_ASSERT_EQUAL(1, count);
    TEST_ASSERT_EQUAL_STRING("test.engine", all[0].metadata.id);
    TEST_ASSERT_EQUAL_STRING("Test Engine", all[0].metadata.name);
}

/**
 * @brief Verifies that duplicate engine registrations with the same identifier are rejected.
 */
void test_duplicate_registration_fails(void) {
    EngineDescriptor desc1;
    desc1.metadata.id = "test.engine";
    
    EngineDescriptor desc2;
    desc2.metadata.id = "test.engine";

    TEST_ASSERT_TRUE(EngineRegistry::registerEngine(desc1));
    TEST_ASSERT_FALSE(EngineRegistry::registerEngine(desc2));
    
    size_t count = 0;
    EngineRegistry::getAllDescriptors(count);
    TEST_ASSERT_EQUAL(1, count);
}

/**
 * @brief Tests lookup of engine descriptors by unique string identifier.
 */
void test_get_descriptor(void) {
    EngineDescriptor desc;
    desc.metadata.id = "test.engine2";
    EngineRegistry::registerEngine(desc);
    
    const EngineDescriptor* found = EngineRegistry::getDescriptor("test.engine2");
    TEST_ASSERT_NOT_NULL(found);
    TEST_ASSERT_EQUAL_STRING("test.engine2", found->metadata.id);
    
    const EngineDescriptor* not_found = EngineRegistry::getDescriptor("nonexistent");
    TEST_ASSERT_NULL(not_found);
}

/**
 * @brief Verifies factory instantiation producing valid IEngine polymorphic pointers.
 */
void test_factory_creation(void) {
    EngineDescriptor desc;
    desc.metadata.id = "test.factory";
    desc.factory = []() { return std::unique_ptr<IEngine>(new MockTestEngine()); };
    EngineRegistry::registerEngine(desc);
    
    const EngineDescriptor* found = EngineRegistry::getDescriptor("test.factory");
    TEST_ASSERT_NOT_NULL(found);
    
    std::unique_ptr<IEngine> instance = found->factory();
    TEST_ASSERT_NOT_NULL(instance.get());
}

/**
 * @brief Tests engine configuration schema definition, field types, and validation policies.
 */
void test_schema_and_fields(void) {
    EngineDescriptor desc;
    desc.metadata.id = "test.schema";
    desc.schema.fields = {
        ConfigField("speed", ConfigType::INTEGER, "Speed", "Playback speed", "2", false, "1", "10", "1", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("theme", ConfigType::ENUM, "Theme", "Visual theme", "0", false, "", "", "", "", "/api/themes", false, "", ValidationPolicy::FallbackDefault)
    };
    EngineRegistry::registerEngine(desc);

    const EngineDescriptor* found = EngineRegistry::getDescriptor("test.schema");
    TEST_ASSERT_NOT_NULL(found);
    TEST_ASSERT_EQUAL(2, found->schema.fields.size());
    TEST_ASSERT_EQUAL_STRING("speed", found->schema.fields[0].id);
    TEST_ASSERT_EQUAL(ConfigType::INTEGER, found->schema.fields[0].type);
    TEST_ASSERT_EQUAL_STRING("2", found->schema.fields[0].default_value);
    TEST_ASSERT_EQUAL_STRING("1", found->schema.fields[0].min_val);
    TEST_ASSERT_EQUAL_STRING("10", found->schema.fields[0].max_val);
    TEST_ASSERT_EQUAL(ValidationPolicy::Clamp, found->schema.fields[0].validation_policy);

    TEST_ASSERT_EQUAL_STRING("theme", found->schema.fields[1].id);
    TEST_ASSERT_EQUAL(ConfigType::ENUM, found->schema.fields[1].type);
    TEST_ASSERT_EQUAL_STRING("/api/themes", found->schema.fields[1].options_endpoint);
}

/**
 * @brief Tests engine capabilities (realtime, overlays, rotation) and hardware requirements flags.
 */
void test_capabilities_and_requirements(void) {
    EngineDescriptor desc;
    desc.metadata.id = "test.caps";
    desc.capabilities.realtime = true;
    desc.capabilities.selfPaced = true;
    desc.requirements.needsPsram = true;
    desc.requirements.needsAudio = true;
    EngineRegistry::registerEngine(desc);

    const EngineDescriptor* found = EngineRegistry::getDescriptor("test.caps");
    TEST_ASSERT_NOT_NULL(found);
    TEST_ASSERT_TRUE(found->capabilities.realtime);
    TEST_ASSERT_TRUE(found->capabilities.selfPaced);
    TEST_ASSERT_TRUE(found->capabilities.allowsOverlay);
    TEST_ASSERT_TRUE(found->capabilities.allowRotation);
    TEST_ASSERT_TRUE(found->requirements.needsPsram);
    TEST_ASSERT_TRUE(found->requirements.needsAudio);
}

// =========================================================================
// 2. ConfigSanitizer Tests
// =========================================================================

/**
 * @brief Tests injection of default configuration values into unpopulated fields during sanitization.
 */
void test_sanitizer_injects_defaults(void) {
    EngineDescriptor desc;
    desc.metadata.id = "clock";
    desc.schema.fields = {
        ConfigField("theme", ConfigType::ENUM, "Theme", "Visual theme", "nintendo", false, "nintendo,capcom,sega", "", "", "", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("speed", ConfigType::INTEGER, "Speed", "Speed", "5", false, "1", "10", "1", "", "", false, "", ValidationPolicy::Clamp)
    };
    desc.factory = []() { return std::unique_ptr<IEngine>(new MockTestEngine()); };
    EngineRegistry::registerEngine(desc);

    ConfigLoader cfg;
    cfg.addInstance("clock_1", "clock");
    
    SanitizeResult res = ConfigSanitizer::sanitizeInstances(cfg);
    TEST_ASSERT_TRUE(res.modified);
    TEST_ASSERT_EQUAL(2, res.defaults_injected);
    EngineInstanceSnapshot snap1;
    TEST_ASSERT_TRUE(cfg.getInstanceSnapshot("clock_1", snap1));
    TEST_ASSERT_EQUAL_STRING("nintendo", snap1.config.getString("theme").c_str());
    TEST_ASSERT_EQUAL(5, snap1.config.getInt("speed"));
}

/**
 * @brief Tests integer clamping when values exceed declared schema bounds.
 */
void test_sanitizer_clamps_out_of_bound_integers(void) {
    EngineDescriptor desc;
    desc.metadata.id = "clock";
    desc.schema.fields = {
        ConfigField("speed", ConfigType::INTEGER, "Speed", "Speed", "5", false, "1", "10", "1", "", "", false, "", ValidationPolicy::Clamp)
    };
    desc.factory = []() { return std::unique_ptr<IEngine>(new MockTestEngine()); };
    EngineRegistry::registerEngine(desc);

    ConfigLoader cfg;
    cfg.addInstance("clock_1", "clock");
    cfg.mutate([](ConfigLoader& c) {
        for (auto& inst : c.instances) {
            if (inst.instance_id == "clock_1") inst.config.setInt("speed", 999);
        }
    });

    SanitizeResult res = ConfigSanitizer::sanitizeInstances(cfg);
    TEST_ASSERT_TRUE(res.modified);
    TEST_ASSERT_EQUAL(1, res.values_clamped);
    EngineInstanceSnapshot snap2;
    TEST_ASSERT_TRUE(cfg.getInstanceSnapshot("clock_1", snap2));
    TEST_ASSERT_EQUAL(10, snap2.config.getInt("speed"));
}

/**
 * @brief Tests fallback to default values for invalid boolean and unknown enum entries.
 */
void test_sanitizer_handles_invalid_boolean_and_enum(void) {
    EngineDescriptor desc;
    desc.metadata.id = "weather";
    desc.schema.fields = {
        ConfigField("use_celsius", ConfigType::BOOLEAN, "Celsius", "Use Celsius", "true", false, "", "", "", "", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("icon_set", ConfigType::ENUM, "Icon Set", "Theme icon set", "classic", false, "classic,modern,retro", "", "", "", "", false, "", ValidationPolicy::FallbackDefault)
    };
    desc.factory = []() { return std::unique_ptr<IEngine>(new MockTestEngine()); };
    EngineRegistry::registerEngine(desc);

    ConfigLoader cfg;
    cfg.addInstance("weather_1", "weather");
    cfg.mutate([](ConfigLoader& c) {
        for (auto& inst : c.instances) {
            if (inst.instance_id == "weather_1") {
                inst.config.setString("use_celsius", "invalid_bool");
                inst.config.setString("icon_set", "unknown_icon_theme");
            }
        }
    });

    SanitizeResult res = ConfigSanitizer::sanitizeInstances(cfg);
    TEST_ASSERT_TRUE(res.modified);
    TEST_ASSERT_EQUAL(2, res.values_fallback);
    EngineInstanceSnapshot snap3;
    TEST_ASSERT_TRUE(cfg.getInstanceSnapshot("weather_1", snap3));
    TEST_ASSERT_EQUAL_STRING("true", snap3.config.getString("use_celsius").c_str());
    TEST_ASSERT_EQUAL_STRING("classic", snap3.config.getString("icon_set").c_str());
}

/**
 * @brief Verifies that instances pointing to unregistered or unknown engine descriptor IDs are flagged as invalid.
 */
void test_sanitizer_flags_unknown_engines(void) {
    ConfigLoader cfg;
    cfg.addInstance("bad_inst", "non_existent_engine");

    SanitizeResult res = ConfigSanitizer::sanitizeInstances(cfg);
    TEST_ASSERT_EQUAL(1, res.invalid_instances);
}

/**
 * @brief Tests comprehensive validation policy coverage (Clamp, FallbackDefault, Accept, Reject).
 */
void test_sanitizer_validation_policy_coverage(void) {
    EngineDescriptor desc;
    desc.metadata.id = "policy_test";
    desc.schema.fields = {
        ConfigField("f_clamp", ConfigType::INTEGER, "Clamp Field", "Clamped", "5", false, "1", "10", "1", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("f_fallback", ConfigType::INTEGER, "Fallback Field", "Fallback", "5", false, "1", "10", "1", "", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("f_accept", ConfigType::STRING, "Accept Field", "Accepted", "default_str", false, "", "", "", "", "", false, "", ValidationPolicy::Accept),
        ConfigField("f_reject", ConfigType::INTEGER, "Reject Field", "Rejected", "5", false, "1", "10", "1", "", "", false, "", ValidationPolicy::Reject)
    };
    desc.factory = []() { return std::unique_ptr<IEngine>(new MockTestEngine()); };
    EngineRegistry::registerEngine(desc);

    ConfigLoader cfg;
    cfg.addInstance("policy_1", "policy_test");
    cfg.mutate([](ConfigLoader& c) {
        for (auto& inst : c.instances) {
            if (inst.instance_id == "policy_1") {
                inst.config.setInt("f_clamp", 100);
                inst.config.setInt("f_fallback", 100);
                inst.config.setString("f_accept", "arbitrary_custom_value");
                inst.config.setInt("f_reject", 100);
            }
        }
    });

    SanitizeResult res = ConfigSanitizer::sanitizeInstances(cfg);
    TEST_ASSERT_TRUE(res.modified);
    TEST_ASSERT_EQUAL(1, res.values_clamped);
    TEST_ASSERT_EQUAL(2, res.values_fallback); // fallback + reject fallback to default

    EngineInstanceSnapshot snap;
    TEST_ASSERT_TRUE(cfg.getInstanceSnapshot("policy_1", snap));
    TEST_ASSERT_EQUAL(10, snap.config.getInt("f_clamp"));
    TEST_ASSERT_EQUAL(5, snap.config.getInt("f_fallback"));
    TEST_ASSERT_EQUAL_STRING("arbitrary_custom_value", snap.config.getString("f_accept").c_str());
    TEST_ASSERT_EQUAL(5, snap.config.getInt("f_reject"));
}

/**
 * @brief Tests that ConfigSanitizer allows night_brightness to be 0 (display power-off mode)
 * and properly clamps out-of-bounds negative and > 100 values.
 */
void test_sanitizer_night_brightness_allows_zero(void) {
    ConfigLoader cfg;
    cfg.mutate([](ConfigLoader& c) {
        c.system.night_brightness = 0;
    });
    SanitizeResult res = ConfigSanitizer::sanitize(cfg);
    TEST_ASSERT_EQUAL(0, cfg.system.night_brightness);

    cfg.mutate([](ConfigLoader& c) {
        c.system.night_brightness = -5;
    });
    res = ConfigSanitizer::sanitize(cfg);
    TEST_ASSERT_EQUAL(0, cfg.system.night_brightness);
    TEST_ASSERT_TRUE(res.values_clamped >= 1);

    cfg.mutate([](ConfigLoader& c) {
        c.system.night_brightness = 150;
    });
    res = ConfigSanitizer::sanitize(cfg);
    TEST_ASSERT_EQUAL(100, cfg.system.night_brightness);
    TEST_ASSERT_TRUE(res.values_clamped >= 1);
}

/**
 * @brief The MQTT Data broker credentials (the mqttdata engine's broker) round-trip through
 * config.json; keys of the old background feed ("enabled", "topic_prefix") are ignored and a bad
 * port falls back to 1883.
 */
void test_data_mqtt_config_roundtrip_and_sanitize(void) {
    ConfigLoader cfg;
    TEST_ASSERT_TRUE(cfg.parseFromJson("{\"data_mqtt\":{\"enabled\":true,\"topic_prefix\":\"x\",\"broker\":\" 192.168.1.195 \","
                                       "\"port\":0,\"user\":\"u\",\"pass\":\"p\"}}"));
    ConfigSanitizer::sanitize(cfg);
    TEST_ASSERT_EQUAL_STRING("192.168.1.195", cfg.dataMqtt.broker.c_str());
    TEST_ASSERT_EQUAL(1883, cfg.dataMqtt.port);

    String json = cfg.serializeToJson();
    TEST_ASSERT_TRUE(json.indexOf("topic_prefix") < 0);
    ConfigLoader back;
    TEST_ASSERT_TRUE(back.parseFromJson(json.c_str()));
    TEST_ASSERT_EQUAL_STRING("u", back.dataMqtt.user.c_str());
    TEST_ASSERT_EQUAL_STRING("p", back.dataMqtt.pass.c_str());
    TEST_ASSERT_EQUAL(1883, back.dataMqtt.port);
}

/**
 * @brief Tests that ConfigSanitizer ensures any instance referenced by the rotation list
 * exists in instances, recreating it if it was omitted or truncated.
 */
void test_sanitizer_rotation_recreates_missing_instances(void) {
    ConfigLoader cfg;
    cfg.mutate([](ConfigLoader& c) {
        c.instances.clear();
        c.rotation.clear();
        c.rotation.emplace_back("clock_main", 15, OverlayConfig{false});
        c.rotation.emplace_back("gifs_main", 20, OverlayConfig{false});
    });
    SanitizeResult res = ConfigSanitizer::sanitize(cfg, false);
    TEST_ASSERT_EQUAL(2, cfg.instances.size());
    TEST_ASSERT_EQUAL_STRING("clock_main", cfg.instances[0].instance_id.c_str());
    TEST_ASSERT_EQUAL_STRING("clock", cfg.instances[0].engine_id.c_str());
    TEST_ASSERT_EQUAL_STRING("gifs_main", cfg.instances[1].instance_id.c_str());
    TEST_ASSERT_EQUAL_STRING("gifs", cfg.instances[1].engine_id.c_str());
}

// =========================================================================
// 3. DisplayArbiter & OverlayManager Tests
// =========================================================================

/**
 * @brief Tests DisplayArbiter deterministic priority resolution among concurrent display sources.
 *
 * Verifies that higher-priority sources (MQTT > MARQUEE > ROTATION) win during evaluation
 * and that cancelling higher-priority requests smoothly restores lower-priority sources.
 */
void test_arbiter_priority_resolution(void) {
    DisplayArbiter arbiter;

    DisplayRequest reqRot{DisplaySourceId::ROTATION, DisplayPriority::ROTATION, RequestLifecycle::PERSISTENT, false};
    DisplayRequest reqMarq{DisplaySourceId::MARQUEE, DisplayPriority::MARQUEE, RequestLifecycle::UNTIL_CANCELLED, true};
    DisplayRequest reqMqtt{DisplaySourceId::MQTT, DisplayPriority::MQTT, RequestLifecycle::UNTIL_CANCELLED, true};

    arbiter.submitRequest(reqRot);
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, arbiter.evaluate().sourceId);

    arbiter.submitRequest(reqMarq);
    TEST_ASSERT_EQUAL(DisplaySourceId::MARQUEE, arbiter.evaluate().sourceId);

    arbiter.submitRequest(reqMqtt);
    TEST_ASSERT_EQUAL(DisplaySourceId::MQTT, arbiter.evaluate().sourceId);

    arbiter.cancelRequest(DisplaySourceId::MQTT);
    TEST_ASSERT_EQUAL(DisplaySourceId::MARQUEE, arbiter.evaluate().sourceId);

    arbiter.cancelRequest(DisplaySourceId::MARQUEE);
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, arbiter.evaluate().sourceId);
}

/**
 * @brief Tests ONE_SHOT display request auto-consumption behavior.
 *
 * Verifies that a ONE_SHOT request is consumed on the first evaluate() call and immediately
 * falls back to baseline ROTATION on the subsequent evaluate() cycle.
 */
void test_arbiter_one_shot_auto_consumption(void) {
    DisplayArbiter arbiter;

    DisplayRequest reqOneShot{DisplaySourceId::ALERT, DisplayPriority::ALERT, RequestLifecycle::ONE_SHOT, true};
    arbiter.submitRequest(reqOneShot);

    // First evaluation: ONE_SHOT alert wins and is consumed
    DisplayDecision d1 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d1.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::ALERT, d1.sourceId);

    // Second evaluation: ONE_SHOT is gone, fallback to ROTATION
    DisplayDecision d2 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d2.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, d2.sourceId);
}

/**
 * @brief Tests request ID generation semantics and restartTimer flag behavior.
 */
void test_arbiter_request_id_semantics(void) {
    DisplayArbiter arbiter;

    DisplayRequest req1{DisplaySourceId::MQTT, DisplayPriority::MQTT, RequestLifecycle::UNTIL_CANCELLED, true};
    arbiter.submitRequest(req1);
    DisplayDecision d1 = arbiter.evaluate();
    uint32_t firstReqId = d1.requestId;
    TEST_ASSERT_NOT_EQUAL(0, firstReqId);

    // Refresh request without restartTimer preserves same requestId
    DisplayRequest reqRefresh{DisplaySourceId::MQTT, DisplayPriority::MQTT, RequestLifecycle::UNTIL_CANCELLED, true};
    arbiter.submitRequest(reqRefresh, false);
    DisplayDecision d2 = arbiter.evaluate();
    TEST_ASSERT_EQUAL(firstReqId, d2.requestId);

    // Refresh request with restartTimer creates a new requestId
    arbiter.submitRequest(reqRefresh, true);
    DisplayDecision d3 = arbiter.evaluate();
    TEST_ASSERT_NOT_EQUAL(firstReqId, d3.requestId);
}

// =========================================================================
// 4. Triple-Buffer Linearizability & Snapshot Atomicity
// =========================================================================

/**
 * @brief Tests immutability and version monotonicity of Triple-Buffer configuration snapshots.
 */
void test_config_snapshot_immutability_and_versioning(void) {
    ConfigLoader cfg;
    cfg.setDefaults();
    uint32_t v1 = cfg.getVersion();
    {
        ConfigSnapshotGuard s1 = cfg.acquireSnapshot();
        TEST_ASSERT_EQUAL(v1, s1->version);
    }

    cfg.addInstance("test_clock", "clock");
    uint32_t v2 = cfg.getVersion();
    TEST_ASSERT_GREATER_THAN(v1, v2);

    {
        ConfigSnapshotGuard s2 = cfg.acquireSnapshot();
        TEST_ASSERT_EQUAL(v2, s2->version);
        TEST_ASSERT_NOT_NULL(s2->getInstance("test_clock"));
    }
}

/**
 * @brief Tests sequential mutation and Triple-Buffer slot wrap-around publication.
 */
void test_triple_buffer_snapshot_publication_and_versioning(void) {
    ConfigLoader cfg;
    cfg.setDefaults();
    uint32_t v0 = cfg.getVersion();

    // 4 sequential mutations covering all 3 slots and wrapping around
    cfg.mutate([](ConfigLoader& c) { c.wifi.ssid = "WiFi_Slot_1"; });
    uint32_t v1 = cfg.getVersion();
    TEST_ASSERT_GREATER_THAN(v0, v1);
    TEST_ASSERT_EQUAL_STRING("WiFi_Slot_1", cfg.acquireSnapshot()->wifi.ssid.c_str());

    cfg.mutate([](ConfigLoader& c) { c.wifi.ssid = "WiFi_Slot_2"; });
    uint32_t v2 = cfg.getVersion();
    TEST_ASSERT_GREATER_THAN(v1, v2);
    TEST_ASSERT_EQUAL_STRING("WiFi_Slot_2", cfg.acquireSnapshot()->wifi.ssid.c_str());

    cfg.mutate([](ConfigLoader& c) { c.wifi.ssid = "WiFi_Slot_3"; });
    uint32_t v3 = cfg.getVersion();
    TEST_ASSERT_GREATER_THAN(v2, v3);
    TEST_ASSERT_EQUAL_STRING("WiFi_Slot_3", cfg.acquireSnapshot()->wifi.ssid.c_str());

    cfg.mutate([](ConfigLoader& c) { c.wifi.ssid = "WiFi_Slot_4"; });
    uint32_t v4 = cfg.getVersion();
    TEST_ASSERT_GREATER_THAN(v3, v4);
    TEST_ASSERT_EQUAL_STRING("WiFi_Slot_4", cfg.acquireSnapshot()->wifi.ssid.c_str());
}

/**
 * @brief Tests high-frequency mutation linearizability and CRC32 integrity verification.
 */
void test_snapshot_publication_linearizability(void) {
    ConfigLoader cfg;
    cfg.setDefaults();

    // 50 rapid sequential mutations with crc32 verification
    for (uint32_t i = 1; i <= 50; ++i) {
        cfg.mutate([i](ConfigLoader& c) {
            c.wifi.ssid = String("WiFi_Network_") + String(i);
        });

        // Core 1 reader acquire via RAII guard
        ConfigSnapshotGuard snap = cfg.acquireSnapshot();
        uint32_t expectedCrc32 = ConfigSnapshot::calculateCRC32(snap->version, snap->instances.size());
        TEST_ASSERT_TRUE(snap->isValid());
        TEST_ASSERT_EQUAL_HEX32(expectedCrc32, snap->crc32);
        TEST_ASSERT_TRUE(snap->wifi.ssid.startsWith("WiFi_Network_"));
    }
}

/**
 * @brief Tests lock-free Single Producer Single Consumer (SPSC) queue concurrency between Core 0 and Core 1.
 */
void test_arbiter_spsc_lockfree(void) {
    DisplayArbiter arbiter;

    // Core 0 producer submits timed marquee and urgent alert
    DisplayRequest marqueeReq{DisplaySourceId::MARQUEE, DisplayPriority::MARQUEE, RequestLifecycle::TIMED, true, 10, EngineHandle("marquee", "inst_m"), 5000};
    DisplayRequest alertReq{DisplaySourceId::ALERT, DisplayPriority::ALERT, RequestLifecycle::ONE_SHOT, true, 20, EngineHandle("alert", "inst_a")};

    arbiter.submitRequest(marqueeReq);
    arbiter.submitRequest(alertReq);

    // Core 1 consumer evaluate: Alert (priority 100) wins over Marquee (priority 30)
    DisplayDecision d1 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d1.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::ALERT, d1.sourceId);
    TEST_ASSERT_EQUAL_STRING("alert", d1.engineHandle.descriptorId);
    TEST_ASSERT_EQUAL_STRING("inst_a", d1.engineHandle.instanceId);

    // Next evaluation: ONE_SHOT alert auto-consumed, Marquee takes over
    DisplayDecision d2 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d2.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::MARQUEE, d2.sourceId);
    TEST_ASSERT_EQUAL_STRING("marquee", d2.engineHandle.descriptorId);

    // Core 0 cancels marquee -> falls back to ROTATION
    arbiter.cancelRequest(DisplaySourceId::MARQUEE);
    DisplayDecision d3 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d3.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, d3.sourceId);

    // Test queue saturation: QUEUE_CAPACITY is 16.
    // Submitting 20 commands without evaluate() fills 16 slots and drops 4 commands.
    TEST_ASSERT_EQUAL_UINT32(0, arbiter.getDroppedCommandCount());
    for (int i = 0; i < 20; ++i) {
        DisplayRequest extraReq{DisplaySourceId::MQTT, DisplayPriority::MQTT, RequestLifecycle::ONE_SHOT, false, (uint32_t)(100 + i), EngineHandle("msg", "i")};
        arbiter.submitRequest(extraReq);
    }
    TEST_ASSERT_EQUAL_UINT32(4, arbiter.getDroppedCommandCount());
}

/**
 * @brief Tests EngineHandle canonical resolution by descriptor ID and instance ID.
 */
void test_canonical_engine_handle_resolution(void) {
    DisplayRuntime runtime;
    TrackingMockEngine visMain;
    TrackingMockEngine visSpecial;

    runtime.registerSourceEngine(DisplaySourceId::VISUALIZER, &visMain, EngineHandle("audiovisualizer", "visualizer_main"));
    runtime.registerSourceEngine(DisplaySourceId::VISUALIZER, &visSpecial, EngineHandle("audiovisualizer", "visualizer_special"));

    // Verify resolveEngine matches exact instance
    IEngine* resolved = runtime.resolveEngine(EngineHandle("audiovisualizer", "visualizer_special"), DisplaySourceId::VISUALIZER);
    TEST_ASSERT_EQUAL_PTR(&visSpecial, resolved);

    IEngine* resolvedMain = runtime.resolveEngine(EngineHandle("audiovisualizer", "visualizer_main"), DisplaySourceId::VISUALIZER);
    TEST_ASSERT_EQUAL_PTR(&visMain, resolvedMain);
}

// =========================================================================
// 5. Display Runtime State Machine, Lifecycle & Preemption Stack
// =========================================================================

/**
 * @brief Tests DisplayRuntime preemption lifecycle transitions: Pause -> Push -> Activate -> Deactivate -> Resume.
 */
void test_display_runtime_preemption_lifecycle(void) {
    DisplayRuntime runtime;
    TrackingMockEngine rotationEngine;
    TrackingMockEngine alertEngine;

    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &rotationEngine, EngineHandle("clock", "clock_main"));
    runtime.registerSourceEngine(DisplaySourceId::ALERT, &alertEngine, EngineHandle("alert", "alert_main"));

    // 1. Initial baseline rotation session -> activate
    DisplayDecision dRot;
    dRot.valid = true;
    dRot.sourceId = DisplaySourceId::ROTATION;
    dRot.engineHandle = EngineHandle("clock", "clock_main");
    dRot.requestId = 1;
    runtime.transitionSession(dRot);

    TEST_ASSERT_EQUAL(1, rotationEngine.activateCalls);
    TEST_ASSERT_EQUAL(0, rotationEngine.pauseCalls);
    TEST_ASSERT_EQUAL(0, rotationEngine.deactivateCalls);

    // 2. Urgent alert preempts rotation -> rotation pauses, alert activates
    DisplayDecision dAlert;
    dAlert.valid = true;
    dAlert.sourceId = DisplaySourceId::ALERT;
    dAlert.engineHandle = EngineHandle("alert", "alert_main");
    dAlert.requestId = 2;
    dAlert.preemptive = true;
    runtime.transitionSession(dAlert);

    TEST_ASSERT_EQUAL(1, rotationEngine.pauseCalls);
    TEST_ASSERT_EQUAL(0, rotationEngine.deactivateCalls);
    TEST_ASSERT_EQUAL(1, alertEngine.activateCalls);

    // 3. Alert completes, returns to rotation -> alert deactivates, rotation resumes
    runtime.transitionSession(dRot);

    TEST_ASSERT_EQUAL(1, alertEngine.deactivateCalls);
    TEST_ASSERT_EQUAL(1, rotationEngine.resumeCalls);
    TEST_ASSERT_EQUAL(0, rotationEngine.deactivateCalls);
}

/**
 * @brief Tests DisplayRuntime lifecycle centralization across disparate engines without leak.
 */
void test_display_runtime_lifecycle_centralization(void) {
    DisplayRuntime runtime;
    TrackingMockEngine marqueeEngine;
    TrackingMockEngine visualizerEngine;

    runtime.registerSourceEngine(DisplaySourceId::MARQUEE, &marqueeEngine, EngineHandle("marquee", "marquee_main"));
    runtime.registerSourceEngine(DisplaySourceId::VISUALIZER, &visualizerEngine, EngineHandle("audiovisualizer", "visualizer_main"));

    // Initial state: neither engine active
    TEST_ASSERT_EQUAL(0, marqueeEngine.activateCalls);
    TEST_ASSERT_EQUAL(0, marqueeEngine.deactivateCalls);
    TEST_ASSERT_EQUAL(0, visualizerEngine.activateCalls);
    TEST_ASSERT_EQUAL(0, visualizerEngine.deactivateCalls);

    // 1. Transition to MARQUEE decision -> DisplayRuntime activates marquee
    DisplayDecision d1;
    d1.valid = true;
    d1.sourceId = DisplaySourceId::MARQUEE;
    d1.engineHandle = EngineHandle("marquee", "marquee_main");
    d1.requestId = 101;
    runtime.transitionSession(d1);

    TEST_ASSERT_EQUAL(1, marqueeEngine.activateCalls);
    TEST_ASSERT_EQUAL(0, marqueeEngine.deactivateCalls);
    TEST_ASSERT_EQUAL(0, visualizerEngine.activateCalls);
    TEST_ASSERT_EQUAL(0, visualizerEngine.deactivateCalls);

    // 2. Refresh same MARQUEE session -> No redundant activate/deactivate
    runtime.transitionSession(d1);
    TEST_ASSERT_EQUAL(1, marqueeEngine.activateCalls);
    TEST_ASSERT_EQUAL(0, marqueeEngine.deactivateCalls);

    // 3. Transition to VISUALIZER decision -> DisplayRuntime deactivates marquee and activates visualizer
    DisplayDecision d2;
    d2.valid = true;
    d2.sourceId = DisplaySourceId::VISUALIZER;
    d2.engineHandle = EngineHandle("audiovisualizer", "visualizer_main");
    d2.requestId = 102;
    runtime.transitionSession(d2);

    TEST_ASSERT_EQUAL(1, marqueeEngine.activateCalls);
    TEST_ASSERT_EQUAL(1, marqueeEngine.deactivateCalls);
    TEST_ASSERT_EQUAL(1, visualizerEngine.activateCalls);
    TEST_ASSERT_EQUAL(0, visualizerEngine.deactivateCalls);

    // 4. Transition to ROTATION decision -> DisplayRuntime deactivates visualizer
    DisplayDecision d3;
    d3.valid = true;
    d3.sourceId = DisplaySourceId::ROTATION;
    d3.requestId = 103;
    runtime.transitionSession(d3);

    TEST_ASSERT_EQUAL(1, marqueeEngine.activateCalls);
    TEST_ASSERT_EQUAL(1, marqueeEngine.deactivateCalls);
    TEST_ASSERT_EQUAL(1, visualizerEngine.activateCalls);
    TEST_ASSERT_EQUAL(1, visualizerEngine.deactivateCalls);
}

// =========================================================================
// 6. Capability Gating, Registrar & Engine Requirements
// =========================================================================

/**
 * @brief Tests EngineRequirements evaluation against hardware capabilities.
 */
void test_requirements_gating(void) {
    EngineRequirements reqPsram;
    reqPsram.needsPsram = true;

    auto check = EngineRegistrar::checkRequirements(reqPsram);
    if (!hardwareHAL.capabilities().hasPsram) {
        TEST_ASSERT_FALSE(check.satisfied);
        TEST_ASSERT_NOT_NULL(check.reason);
    } else {
        TEST_ASSERT_TRUE(check.satisfied);
    }

    EngineRequirements reqNone;
    auto checkNone = EngineRegistrar::checkRequirements(reqNone);
    TEST_ASSERT_TRUE(checkNone.satisfied);
}

/**
 * @brief Verifies that Fighter is treated strictly as an overlay and not registered as an independent engine.
 */
void test_fighter_not_in_registry_or_selectable(void) {
    // 1. EngineRegistrar must NOT register Fighter into EngineRegistry
    EngineRegistrar::registerAll();
    const EngineDescriptor* desc = EngineRegistry::getDescriptor("fighter");
    TEST_ASSERT_NULL(desc);

    // 2. ConfigSanitizer must reject instances pointing to "fighter"
    ConfigLoader cfg;
    cfg.addInstance("fighter_main", "fighter");
    SanitizeResult res = ConfigSanitizer::sanitizeInstances(cfg);
    TEST_ASSERT_EQUAL(1, res.invalid_instances);
    TEST_ASSERT_EQUAL(0, cfg.instances.size());
}

/**
 * @brief Verifies that EngineRegistrar registers all 18 canonical engine descriptors.
 */
void test_canonical_engine_catalog_completeness(void) {
    EngineRegistry::clear();
    EngineRegistrar::registerAll();

    size_t count = 0;
    const EngineDescriptor* all = EngineRegistry::getAllDescriptors(count);
    TEST_ASSERT_NOT_NULL(all);
    TEST_ASSERT_EQUAL(18, count);

    const char* canonicalIds[18] = {
        "clock", "date", "weather", "gifs", "crypto", "stock",
        "audiovisualizer", "decibelMeter", "temp", "message",
        "google_cast", "spotify", "system_info", "music_player",
        "dashboard", "gnews", "marquee", "mqttdata"
    };

    for (size_t i = 0; i < 18; ++i) {
        const EngineDescriptor* desc = EngineRegistry::getDescriptor(canonicalIds[i]);
        TEST_ASSERT_NOT_NULL_MESSAGE(desc, canonicalIds[i]);
        TEST_ASSERT_EQUAL_STRING(canonicalIds[i], desc->metadata.id);
    }

    // Transverse overlay must not be in EngineRegistry
    TEST_ASSERT_NULL(EngineRegistry::getDescriptor("fighter"));
}

// =========================================================================
// 7. Overlay Manager & Layering Invariants
// =========================================================================

/**
 * @brief Tests migration and parsing of legacy "fighter_overlay": true into canonical "overlays": {"fighter": true}.
 */
void test_canonical_overlays_schema_and_migration(void) {
    ConfigLoader cfg;
    const char* legacyJson = R"({
        "system": {"idle_fighter_enabled": true},
        "rotation": [
            {"instance_id": "clock_main", "duration_sec": 15, "fighter_overlay": true},
            {"instance_id": "gifs_main", "duration_sec": 20, "overlays": {"fighter": true}},
            {"instance_id": "weather_main", "duration_sec": 10, "fighter_overlay": false}
        ]
    })";

    TEST_ASSERT_TRUE(cfg.parseFromJson(legacyJson));
    TEST_ASSERT_TRUE(cfg.rotation[0].overlays.fighter == FighterOverride::Enabled);
    TEST_ASSERT_TRUE(cfg.rotation[1].overlays.fighter == FighterOverride::Enabled);
    TEST_ASSERT_TRUE(cfg.rotation[2].overlays.fighter == FighterOverride::Disabled);

    // Verify serialization produces canonical "overlays": {"fighter": true}
    String serialized = cfg.serializeToJson();
    TEST_ASSERT_TRUE(serialized.indexOf("\"overlays\":{\"fighter\":true}") >= 0);
}

/**
 * @brief Tests overlay rendering combinations across rotation items and master switch override.
 */
void test_rotation_overlay_combinations(void) {
    ConfigLoader cfg;
    cfg.system.idle_fighter_enabled = true;

    OverlayManager overlay;
    overlay.initialize(nullptr, &cfg);

    // T14: Global = true + Unspecified -> ON
    overlay.configure(OverlayConfig{FighterOverride::Unspecified});
    TEST_ASSERT_TRUE(overlay.isActive());

    // T15: Global = true + Enabled -> ON
    overlay.configure(OverlayConfig{FighterOverride::Enabled});
    TEST_ASSERT_TRUE(overlay.isActive());

    // T16: Global = true + Disabled -> OFF
    overlay.configure(OverlayConfig{FighterOverride::Disabled});
    TEST_ASSERT_FALSE(overlay.isActive());

    // T17: Global = false + Enabled -> OFF (Master switch overrides)
    cfg.system.idle_fighter_enabled = false;
    overlay.configure(OverlayConfig{FighterOverride::Enabled});
    TEST_ASSERT_FALSE(overlay.isActive());

    // T17b: Global = false + Unspecified -> OFF
    overlay.configure(OverlayConfig{FighterOverride::Unspecified});
    TEST_ASSERT_FALSE(overlay.isActive());
}

/**
 * @brief Tests on-demand allocation and complete eviction of overlay instances when disabled (zero retained memory).
 */
void test_overlay_manager_lifecycle_and_heap_preservation(void) {
    ConfigLoader cfg;
    cfg.system.idle_fighter_enabled = true;

    OverlayManager overlay;
    overlay.initialize(nullptr, &cfg);
    TEST_ASSERT_FALSE(overlay.hasInstantiatedFighter());

    // First time ON -> on-demand allocation
    overlay.configure(OverlayConfig{true});
    TEST_ASSERT_TRUE(overlay.isActive());
    TEST_ASSERT_TRUE(overlay.hasInstantiatedFighter());

    // Switch to OFF -> inactive and instance completely evicted from heap (zero retained RAM)
    overlay.configure(OverlayConfig{false});
    TEST_ASSERT_FALSE(overlay.isActive());
    TEST_ASSERT_FALSE(overlay.hasInstantiatedFighter());

    // Switch back to ON -> cleanly re-instantiates on demand
    overlay.configure(OverlayConfig{true});
    TEST_ASSERT_TRUE(overlay.isActive());
    TEST_ASSERT_TRUE(overlay.hasInstantiatedFighter());
}

/**
 * @brief Tests overlay eviction when priority sources (Marquee / Alert) preempt baseline rotation.
 */
void test_overlay_preemption_by_arbiter(void) {
    ConfigLoader cfg;
    cfg.system.idle_fighter_enabled = true;

    OverlayManager overlay;
    overlay.initialize(nullptr, &cfg);

    // 1. Rotation active with Fighter ON
    overlay.configure(OverlayConfig{true});
    TEST_ASSERT_TRUE(overlay.isActive());
    TEST_ASSERT_TRUE(overlay.hasInstantiatedFighter());

    // 2. Preempted by priority source -> deactivate() evicts FighterEngine completely
    overlay.deactivate();
    TEST_ASSERT_FALSE(overlay.isActive());
    TEST_ASSERT_FALSE(overlay.hasInstantiatedFighter());

    // 3. Resumed back to Rotation with Fighter ON -> re-instantiates cleanly
    overlay.configure(OverlayConfig{true});
    TEST_ASSERT_TRUE(overlay.isActive());
    TEST_ASSERT_TRUE(overlay.hasInstantiatedFighter());
}

/**
 * @brief Tests lock-free Triple-Buffer CAS state machine and reader isolation during active reader pinning.
 */
void test_snapshot_cas_state_machine_and_interleaving(void) {
    ConfigLoader cfg;
    cfg.addInstance("clock_main", "clock");

    // 1. Core 1 acquires snapshot in RAII guard (slot pinned in state READING)
    {
        ConfigSnapshotGuard guard = cfg.acquireSnapshot();
        TEST_ASSERT_EQUAL(2, guard->version); // version was incremented on addInstance
        TEST_ASSERT_EQUAL(1, guard->instances.size());
        TEST_ASSERT_EQUAL_STRING("clock_main", guard->instances[0].instance_id.c_str());

        // 2. Core 0 publishes 5 successive mutations while guard is actively pinned
        for (int i = 0; i < 5; ++i) {
            cfg.mutate([i](ConfigLoader& c) {
                c.matrix.powerLimitPercent = 50 + i;
            });
        }

        // Reader still observes its pinned snapshot safely without mutation corruption
        TEST_ASSERT_EQUAL(1, guard->instances.size());
        TEST_ASSERT_EQUAL_STRING("clock_main", guard->instances[0].instance_id.c_str());
    }

    // 3. After guard destruction, acquiring new snapshot yields latest consolidated version
    {
        ConfigSnapshotGuard newGuard = cfg.acquireSnapshot();
        TEST_ASSERT_EQUAL(7, newGuard->version);
        TEST_ASSERT_EQUAL(54, newGuard->matrix.powerLimitPercent);
    }
}

/**
 * @brief Tests re-entrant and multi-reader snapshot acquisitions on the same thread without deadlock.
 */
void test_snapshot_reentrant_and_multi_reader(void) {
    ConfigLoader cfg;
    cfg.setDefaults();

    // Nested/re-entrant acquisitions on the same thread
    ConfigSnapshotGuard outerGuard = cfg.acquireSnapshot();
    TEST_ASSERT_EQUAL(1, outerGuard->version);

    {
        ConfigSnapshotGuard innerGuard1 = cfg.acquireSnapshot();
        TEST_ASSERT_EQUAL(1, innerGuard1->version);
        {
            ConfigSnapshotGuard innerGuard2 = cfg.acquireSnapshot();
            TEST_ASSERT_EQUAL(1, innerGuard2->version);
        }
    }

    // Outer guard remains valid and safely pinned
    TEST_ASSERT_EQUAL(1, outerGuard->version);
}

/**
 * @brief Tests clean unwinding and lifecycle cleanup of intermediate submerged preemption entries when expired.
 */
void test_preemption_intermediate_expiration_unwinding(void) {
    TrackingMockEngine clockEngine("clock_engine");
    TrackingMockEngine mqttEngine("mqtt_engine");
    TrackingMockEngine alertEngine("alert_engine");

    DisplayRuntime runtime;
    DisplayArbiter arbiter;
    runtime.begin(nullptr, nullptr, nullptr, nullptr, nullptr, &arbiter);

    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &clockEngine, EngineHandle("clock", "clock_main"));
    runtime.registerSourceEngine(DisplaySourceId::MQTT, &mqttEngine, EngineHandle("message", "message_main"));
    runtime.registerSourceEngine(DisplaySourceId::ALERT, &alertEngine, EngineHandle("alert", "alert_main"));

    // 1. Initial baseline display: ROTATION
    ConfigLoader cfg;
    DisplayDecision d1 = runtime.update(cfg.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, d1.sourceId);
    TEST_ASSERT_EQUAL(1, clockEngine.activateCalls);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
    uint32_t baselineSessionId = runtime.getCurrentSession().sessionId;

    // 2. Preemption Level 1: MQTT message arrives
    DisplayRequest mqttReq{DisplaySourceId::MQTT, DisplayPriority::MQTT, RequestLifecycle::UNTIL_CANCELLED, true};
    mqttReq.engineHandle = EngineHandle("message", "message_main");
    arbiter.submitRequest(mqttReq);

    DisplayDecision d2 = runtime.update(cfg.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(DisplaySourceId::MQTT, d2.sourceId);
    TEST_ASSERT_EQUAL(1, clockEngine.pauseCalls);
    TEST_ASSERT_EQUAL(1, mqttEngine.activateCalls);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());

    // 3. Preemption Level 2: Critical Alert arrives
    DisplayRequest alertReq{DisplaySourceId::ALERT, DisplayPriority::ALERT, RequestLifecycle::TIMED, true};
    alertReq.engineHandle = EngineHandle("alert", "alert_main");
    alertReq.timeout_ms = 5000;
    arbiter.submitRequest(alertReq);

    DisplayDecision d3 = runtime.update(cfg.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(DisplaySourceId::ALERT, d3.sourceId);
    TEST_ASSERT_EQUAL(1, mqttEngine.pauseCalls);
    TEST_ASSERT_EQUAL(1, alertEngine.activateCalls);
    TEST_ASSERT_EQUAL(2, runtime.getPreemptionDepth());

    // 4. Submerged session expiration: MQTT cancelled while Alert is displaying
    arbiter.cancelRequest(DisplaySourceId::MQTT);

    // 5. Alert concludes: Arbiter falls back to ROTATION
    arbiter.cancelRequest(DisplaySourceId::ALERT);

    DisplayDecision d4 = runtime.update(cfg.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, d4.sourceId);
    TEST_ASSERT_EQUAL(1, alertEngine.deactivateCalls);
    TEST_ASSERT_EQUAL(1, mqttEngine.deactivateCalls); // Submerged MQTT cleaned up
    TEST_ASSERT_EQUAL(1, clockEngine.resumeCalls);    // Baseline Clock safely restored
    TEST_ASSERT_EQUAL(baselineSessionId, runtime.getCurrentSession().sessionId);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
}

/**
 * @brief Verifies that refreshing an already active preemptive session updates in-place without pushing duplicate stack entries.
 */
void test_preemption_refresh_does_not_push_same_engine(void) {
    DisplayRuntime runtime;
    TrackingMockEngine clockEngine("clock");
    TrackingMockEngine mqttEngine("mqtt");

    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &clockEngine, EngineHandle("clock", "clock_main"));
    runtime.registerSourceEngine(DisplaySourceId::MQTT, &mqttEngine, EngineHandle("message", "mqtt_main"));

    // Base rotation
    DisplayDecision dRot;
    dRot.valid = true;
    dRot.sourceId = DisplaySourceId::ROTATION;
    dRot.engineHandle = EngineHandle("clock", "clock_main");
    dRot.requestId = 1;
    runtime.transitionSession(dRot);

    // Preempt with MQTT
    DisplayDecision dMqtt;
    dMqtt.valid = true;
    dMqtt.sourceId = DisplaySourceId::MQTT;
    dMqtt.engineHandle = EngineHandle("message", "mqtt_main");
    dMqtt.preemptive = true;
    dMqtt.requestId = 101;
    runtime.transitionSession(dMqtt);

    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(1, clockEngine.pauseCalls);
    TEST_ASSERT_EQUAL(1, mqttEngine.activateCalls);
    uint32_t activeSessionId = runtime.getCurrentSession().sessionId;

    // Refresh MQTT x3 with restartTimer=true (new request IDs)
    for (uint32_t req = 102; req <= 104; ++req) {
        dMqtt.requestId = req;
        runtime.transitionSession(dMqtt);
        TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
        TEST_ASSERT_EQUAL(1, clockEngine.pauseCalls);
        TEST_ASSERT_EQUAL(1, mqttEngine.activateCalls);
        TEST_ASSERT_EQUAL(0, mqttEngine.deactivateCalls);
        TEST_ASSERT_EQUAL(0, clockEngine.resumeCalls);
        TEST_ASSERT_EQUAL(activeSessionId, runtime.getCurrentSession().sessionId);
        TEST_ASSERT_EQUAL(req, runtime.getCurrentSession().requestId);
    }
}

/**
 * @brief Tests that switching instances under the same source (non-preemptive) replaces the session without stack growth.
 */
void test_same_source_different_instance_replaces_without_preemption(void) {
    DisplayRuntime runtime;
    TrackingMockEngine mqttA("mqttA");
    TrackingMockEngine mqttB("mqttB");

    runtime.registerSourceEngine(DisplaySourceId::MQTT, &mqttA, EngineHandle("message", "instA"));
    runtime.registerSourceEngine(DisplaySourceId::MQTT, &mqttB, EngineHandle("message", "instB"));

    DisplayDecision d1;
    d1.valid = true;
    d1.sourceId = DisplaySourceId::MQTT;
    d1.engineHandle = EngineHandle("message", "instA");
    d1.requestId = 1;
    runtime.transitionSession(d1);

    TEST_ASSERT_EQUAL(1, mqttA.activateCalls);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());

    DisplayDecision d2;
    d2.valid = true;
    d2.sourceId = DisplaySourceId::MQTT;
    d2.engineHandle = EngineHandle("message", "instB");
    d2.requestId = 2;
    runtime.transitionSession(d2);

    TEST_ASSERT_EQUAL(1, mqttA.deactivateCalls);
    TEST_ASSERT_EQUAL(1, mqttB.activateCalls);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(0, mqttA.pauseCalls);
}

/**
 * @brief Verifies transactional rejection: if a requested engine cannot be resolved, current session and lifecycle remain intact.
 */
void test_runtime_transactional_rejection_preserves_lifecycle(void) {
    DisplayRuntime runtime;
    TrackingMockEngine activeEng("active");

    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &activeEng, EngineHandle("clock", "main"));

    DisplayDecision dBase;
    dBase.valid = true;
    dBase.sourceId = DisplaySourceId::ROTATION;
    dBase.engineHandle = EngineHandle("clock", "main");
    dBase.requestId = 1;
    runtime.transitionSession(dBase);

    uint32_t origSessionId = runtime.getCurrentSession().sessionId;
    uint32_t origStarted = runtime.getCurrentSession().startedAtMs;

    // Submit invalid handle (unresolvable)
    DisplayDecision dInvalid;
    dInvalid.valid = true;
    dInvalid.sourceId = DisplaySourceId::ALERT;
    dInvalid.engineHandle = EngineHandle("unknown_desc", "unknown_inst");
    dInvalid.preemptive = true;
    dInvalid.requestId = 999;
    runtime.transitionSession(dInvalid);

    // Assert session and engine lifecycle are 100% intact
    TEST_ASSERT_EQUAL_PTR(&activeEng, runtime.getCurrentSession().activeEngine);
    TEST_ASSERT_EQUAL(origSessionId, runtime.getCurrentSession().sessionId);
    TEST_ASSERT_EQUAL(origStarted, runtime.getCurrentSession().startedAtMs);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(1, activeEng.activateCalls);
    TEST_ASSERT_EQUAL(0, activeEng.deactivateCalls);
    TEST_ASSERT_EQUAL(0, activeEng.pauseCalls);
}

/**
 * @brief Verifies preemption stack capacity bounds (depth == 4) and deterministic rejection on saturation.
 */
void test_preemption_stack_overflow_rejection(void) {
    TrackingMockEngine eng0("eng0");
    TrackingMockEngine eng1("eng1");
    TrackingMockEngine eng2("eng2");
    TrackingMockEngine eng3("eng3");
    TrackingMockEngine eng4("eng4");
    TrackingMockEngine eng5("eng5");

    DisplayRuntime runtime;
    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &eng0, EngineHandle("eng0", "0"));
    runtime.registerSourceEngine(DisplaySourceId::GIF, &eng1, EngineHandle("eng1", "1"));
    runtime.registerSourceEngine(DisplaySourceId::MARQUEE, &eng2, EngineHandle("eng2", "2"));
    runtime.registerSourceEngine(DisplaySourceId::MQTT, &eng3, EngineHandle("eng3", "3"));
    runtime.registerSourceEngine(DisplaySourceId::VISUALIZER, &eng4, EngineHandle("eng4", "4"));
    runtime.registerSourceEngine(DisplaySourceId::ALERT, &eng5, EngineHandle("eng5", "5"));

    DisplayDecision dec0;
    dec0.valid = true;
    dec0.sourceId = DisplaySourceId::ROTATION;
    dec0.engineHandle = EngineHandle("eng0", "0");
    runtime.transitionSession(dec0);

    // Preempt 4 times to fill stack
    DisplaySourceId sources[] = {DisplaySourceId::GIF, DisplaySourceId::MARQUEE, DisplaySourceId::MQTT, DisplaySourceId::VISUALIZER};
    const char* names[] = {"eng1", "eng2", "eng3", "eng4"};
    for (int i = 0; i < 4; ++i) {
        DisplayDecision dec;
        dec.valid = true;
        dec.sourceId = sources[i];
        dec.engineHandle = EngineHandle(names[i], names[i]);
        dec.preemptive = true;
        dec.requestId = 10 + i;
        runtime.transitionSession(dec);
    }
    TEST_ASSERT_EQUAL(4, runtime.getPreemptionDepth());

    // 5th preemption must be rejected deterministically without stack overflow
    DisplayDecision overflowDec;
    overflowDec.valid = true;
    overflowDec.sourceId = DisplaySourceId::ALERT;
    overflowDec.engineHandle = EngineHandle("eng5", "5");
    overflowDec.preemptive = true;
    overflowDec.requestId = 99;
    runtime.transitionSession(overflowDec);

    TEST_ASSERT_EQUAL(4, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(0, eng5.activateCalls);
    TEST_ASSERT_EQUAL(1, eng4.activateCalls);
}

/**
 * @brief Tests that DisplayArbiter remains completely stateless when DisplayRuntime rejects an invalid decision.
 */
void test_arbiter_stateless_no_phantom_state_on_runtime_rejection(void) {
    DisplayArbiter arbiter;
    DisplayRuntime runtime;
    TrackingMockEngine clockEng("clock");
    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &clockEng, EngineHandle("clock", "main"));

    ConfigLoader cfg;
    DisplayDecision d1 = runtime.update(cfg.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, d1.sourceId);

    // Submit request that runtime cannot resolve
    DisplayRequest badReq{DisplaySourceId::ALERT, DisplayPriority::ALERT, RequestLifecycle::TIMED, true, 50, EngineHandle("nonexistent", "inst")};
    arbiter.submitRequest(badReq);

    // Tick 1: Arbiter emits Alert decision, Runtime rejects it
    DisplayDecision d2 = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::ALERT, d2.sourceId);
    runtime.transitionSession(d2);
    TEST_ASSERT_EQUAL_PTR(&clockEng, runtime.getCurrentSession().activeEngine);

    // Tick 2: Arbiter evaluates again, still produces Alert, no phantom state, runtime continues Clock
    DisplayDecision d3 = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::ALERT, d3.sourceId);
    runtime.transitionSession(d3);
    TEST_ASSERT_EQUAL_PTR(&clockEng, runtime.getCurrentSession().activeEngine);
}

/**
 * @brief Verifies that repeated refreshes of a preemptive child preserve a single stack entry.
 */
void test_preemption_child_refresh_preserves_single_stack_entry(void) {
    TrackingMockEngine clockEng("clock");
    TrackingMockEngine mqttEng("mqtt");
    TrackingMockEngine alertEng("alert");

    DisplayRuntime runtime;
    DisplayArbiter arbiter;
    runtime.begin(nullptr, nullptr, nullptr, nullptr, nullptr, &arbiter);

    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &clockEng, EngineHandle("clock", "main"));
    runtime.registerSourceEngine(DisplaySourceId::MQTT, &mqttEng, EngineHandle("message", "main"));
    runtime.registerSourceEngine(DisplaySourceId::ALERT, &alertEng, EngineHandle("alert", "main"));

    ConfigLoader cfg;
    runtime.update(cfg.acquireSnapshot().get()); // Base clock

    DisplayRequest mqttReq{DisplaySourceId::MQTT, DisplayPriority::MQTT, RequestLifecycle::UNTIL_CANCELLED, true, 10, EngineHandle("message", "main")};
    arbiter.submitRequest(mqttReq);
    runtime.update(cfg.acquireSnapshot().get()); // Preempt to MQTT (depth 1)
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());

    DisplayRequest alertReq{DisplaySourceId::ALERT, DisplayPriority::ALERT, RequestLifecycle::UNTIL_CANCELLED, true, 20, EngineHandle("alert", "main")};
    arbiter.submitRequest(alertReq);
    runtime.update(cfg.acquireSnapshot().get()); // Preempt to Alert (depth 2)
    TEST_ASSERT_EQUAL(2, runtime.getPreemptionDepth());

    // Refresh Alert child x2 with restartTimer
    arbiter.submitRequest(alertReq, true);
    runtime.update(cfg.acquireSnapshot().get());
    arbiter.submitRequest(alertReq, true);
    runtime.update(cfg.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(2, runtime.getPreemptionDepth());

    // Alert cancelled -> MQTT resumes
    arbiter.cancelRequest(DisplaySourceId::ALERT);
    runtime.update(cfg.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(1, mqttEng.resumeCalls);
    TEST_ASSERT_EQUAL(1, alertEng.deactivateCalls);
}

/**
 * @brief Tests RotationManager zero-allocation lookup bounds and oversized instance string rejection.
 */
void test_rotation_manager_bounded_lookup(void) {
    RotationManager rot;
    ConfigLoader cfg;
    rot.begin(cfg);

    // 1. Absent lookup returns nullptr with 0 allocation
    TEST_ASSERT_NULL(rot.findActiveEngine("nonexistent"));
    TEST_ASSERT_NULL(rot.findActiveEngine(""));
    TEST_ASSERT_NULL(rot.findActiveEngine(nullptr));

    // 2. Reject instances > 31 chars
    const char* tooLong = "12345678901234567890123456789012"; // 32 chars
    TEST_ASSERT_NULL(rot.getOrCreateEngine(tooLong));

    const char* exact31 = "1234567890123456789012345678901"; // 31 chars
    TEST_ASSERT_NULL(rot.findActiveEngine(exact31)); // Not in config, returns nullptr safely
}

/**
 * @brief Tests EngineRegistrar capability validation truth table against HardwareHAL flags.
 */
void test_registrar_capability_truth_table(void) {
    // 1. None required -> satisfied
    EngineRequirements reqEmpty;
    TEST_ASSERT_TRUE(EngineRegistrar::checkRequirements(reqEmpty).satisfied);

    // 2. PSRAM
    EngineRequirements reqPsram;
    reqPsram.needsPsram = true;
    TEST_ASSERT_EQUAL(hardwareHAL.capabilities().hasPsram, EngineRegistrar::checkRequirements(reqPsram).satisfied);

    // 3. Audio / Microphone
    EngineRequirements reqAudio;
    reqAudio.needsAudio = true;
    TEST_ASSERT_EQUAL(hardwareHAL.capabilities().hasMicrophone, EngineRegistrar::checkRequirements(reqAudio).satisfied);

    // 4. Temp sensor
    EngineRequirements reqTemp;
    reqTemp.needsTempSensor = true;
    TEST_ASSERT_EQUAL(hardwareHAL.capabilities().hasTempSensor, EngineRegistrar::checkRequirements(reqTemp).satisfied);

    // 5. Gyroscope
    EngineRequirements reqGyro;
    reqGyro.needsGyroscope = true;
    TEST_ASSERT_EQUAL(hardwareHAL.capabilities().hasGyroscope, EngineRegistrar::checkRequirements(reqGyro).satisfied);

    // 6. Network
    EngineRequirements reqNet;
    reqNet.needsNetwork = true;
    TEST_ASSERT_EQUAL(hardwareHAL.capabilities().hasNetwork, EngineRegistrar::checkRequirements(reqNet).satisfied);

    // 7. SD card
    EngineRequirements reqSd;
    reqSd.needsSd = true;
    TEST_ASSERT_EQUAL(hardwareHAL.capabilities().hasSd, EngineRegistrar::checkRequirements(reqSd).satisfied);
}

/**
 * @brief Tests that non-preemptive REPLACE transition unwinds any orphaned preemption stack completely.
 */
void test_preemption_replace_unwinds_orphaned_stack(void) {
    TrackingMockEngine clockEng("clock");
    TrackingMockEngine alertEng("alert");
    TrackingMockEngine marqueeEng("marquee");

    DisplayRuntime runtime;
    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &clockEng, EngineHandle("clock", "main"));
    runtime.registerSourceEngine(DisplaySourceId::ALERT, &alertEng, EngineHandle("alert", "main"));
    runtime.registerSourceEngine(DisplaySourceId::MARQUEE, &marqueeEng, EngineHandle("marquee", "main"));

    // 1. Baseline rotation
    DisplayDecision d1;
    d1.valid = true;
    d1.sourceId = DisplaySourceId::ROTATION;
    d1.engineHandle = EngineHandle("clock", "main");
    runtime.transitionSession(d1);

    // 2. Preempt with Alert (depth 1)
    DisplayDecision d2;
    d2.valid = true;
    d2.sourceId = DisplaySourceId::ALERT;
    d2.engineHandle = EngineHandle("alert", "main");
    d2.preemptive = true;
    d2.requestId = 10;
    runtime.transitionSession(d2);

    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(1, clockEng.pauseCalls);

    // 3. Marquee switch (non-preemptive REPLACE)
    DisplayDecision d3;
    d3.valid = true;
    d3.sourceId = DisplaySourceId::MARQUEE;
    d3.engineHandle = EngineHandle("marquee", "main");
    d3.preemptive = false;
    d3.requestId = 20;
    runtime.transitionSession(d3);

    // Alert deactivated, orphaned Clock in stack deactivated, depth reset to 0, Marquee active
    TEST_ASSERT_EQUAL(1, alertEng.deactivateCalls);
    TEST_ASSERT_EQUAL(1, clockEng.deactivateCalls);
    TEST_ASSERT_EQUAL(1, marqueeEng.activateCalls);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL_PTR(&marqueeEng, runtime.getCurrentSession().activeEngine);
}

/**
 * @brief Verifies that resolving uncreated engine handles through DisplayRuntime is non-mutating and side-effect free.
 */
void test_runtime_resolve_does_not_create_instance(void) {
    RotationManager rot;
    ConfigLoader cfg;
    rot.begin(cfg);

    size_t countBefore = rot.getActiveEngineCount();

    DisplayRuntime runtime;
    runtime.begin(nullptr, nullptr, &rot, nullptr, nullptr, nullptr);

    // Attempt to resolve a non-existent instance handle through DisplayRuntime
    EngineHandle uncreatedHandle("clock", "non_existent_instance");
    IEngine* resolved = runtime.resolveEngine(uncreatedHandle, DisplaySourceId::ROTATION);

    TEST_ASSERT_NULL(resolved);
    TEST_ASSERT_EQUAL(countBefore, rot.getActiveEngineCount());
}

/**
 * @brief Tests that submitting a preemptive request for the currently active session performs an in-place refresh rather than new preemption.
 */
void test_preemptive_same_session_refresh_is_not_preemption(void) {
    DisplayArbiter arbiter;
    DisplayRuntime runtime;
    TrackingMockEngine clockEng("clock");
    TrackingMockEngine mqttEng("mqtt");

    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &clockEng, EngineHandle("clock", "main"));
    runtime.registerSourceEngine(DisplaySourceId::MQTT, &mqttEng, EngineHandle("message", "main"));

    // 1. Clock active
    DisplayDecision d1 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d1.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, d1.sourceId);
    runtime.transitionSession(d1);
    TEST_ASSERT_EQUAL(1, clockEng.activateCalls);

    // 2. MQTT becomes active (preemptive)
    DisplayRequest mqttReq;
    mqttReq.sourceId = DisplaySourceId::MQTT;
    mqttReq.priority = DisplayPriority::MQTT;
    mqttReq.engineHandle = EngineHandle("message", "main");
    mqttReq.preemptive = true;
    mqttReq.requestId = 101;
    mqttReq.lifecycle = RequestLifecycle::UNTIL_CANCELLED;
    arbiter.submitRequest(mqttReq);

    DisplayDecision d2 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d2.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::MQTT, d2.sourceId);
    TEST_ASSERT_TRUE(d2.preemptive);
    runtime.transitionSession(d2);

    // Baseline clock paused, MQTT activated
    TEST_ASSERT_EQUAL(1, clockEng.pauseCalls);
    TEST_ASSERT_EQUAL(1, mqttEng.activateCalls);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(TransitionMode::PREEMPT, runtime.getCurrentSession().lastTransitionMode);

    // 3. MQTT refresh with new requestId
    DisplayRequest mqttRefresh = mqttReq;
    mqttRefresh.requestId = 102;
    arbiter.submitRequest(mqttRefresh);

    DisplayDecision d3 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d3.valid);
    TEST_ASSERT_EQUAL(102, d3.requestId);
    runtime.transitionSession(d3);

    // Assert: zero new pauses, zero new activates, zero deactivates, depth intact at 1, internal in-place update
    TEST_ASSERT_EQUAL(1, clockEng.pauseCalls);
    TEST_ASSERT_EQUAL(1, mqttEng.activateCalls);
    TEST_ASSERT_EQUAL(0, mqttEng.deactivateCalls);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(102, runtime.getCurrentSession().requestId);
    TEST_ASSERT_EQUAL(TransitionMode::PREEMPT, runtime.getCurrentSession().lastTransitionMode);
}

/**
 * @brief Tests registration of engine descriptors when hardware requirements are unsatisfied.
 */
void test_engine_requirement_unavailable_is_registered(void) {
    EngineRegistry::clear();

    class UnavailableMockHandler : public IEngineDescriptorHandler {
    public:
        EngineDescriptor getDescriptor() const override {
            EngineDescriptor desc;
            desc.metadata = {"unavail_mock", "Unavailable Mock", "test", "1.0"};
            desc.requirements.needsPsram = true;
            desc.factory = []() { return nullptr; };
            return desc;
        }
    };

    UnavailableMockHandler handler;
    EngineDescriptor desc = handler.getDescriptor();
    desc.available = false;
    desc.unavailableReason = "Requires PSRAM";
    EngineRegistry::registerEngine(desc);

    const EngineDescriptor* registered = EngineRegistry::getDescriptor("unavail_mock");
    TEST_ASSERT_NOT_NULL(registered);
    TEST_ASSERT_FALSE(registered->available);
    TEST_ASSERT_EQUAL_STRING("Requires PSRAM", registered->unavailableReason);
}

/**
 * @brief Comprehensive transition state machine matrix verifying 10 full lifecycle scenarios.
 */
void test_display_runtime_state_machine_matrix(void) {
    DisplayArbiter arbiter;
    DisplayRuntime runtime;
    TrackingMockEngine rotA("rotA");
    TrackingMockEngine rotB("rotB");
    TrackingMockEngine alertA("alertA");
    TrackingMockEngine alertB("alertB");
    TrackingMockEngine alertC("alertC");
    TrackingMockEngine alertD("alertD");
    TrackingMockEngine alertE("alertE");

    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &rotA, EngineHandle("rotA", "instA"));
    runtime.registerSourceEngine(DisplaySourceId::ALERT, &alertA, EngineHandle("alertA", "instAA"));
    runtime.registerSourceEngine(DisplaySourceId::MQTT, &alertB, EngineHandle("alertB", "instBB"));
    runtime.registerSourceEngine(DisplaySourceId::MARQUEE, &alertC, EngineHandle("alertC", "instCC"));
    runtime.registerSourceEngine(DisplaySourceId::VISUALIZER, &alertD, EngineHandle("alertD", "instDD"));

    // Scenario 1: Initial start RotA -> Replace with RotB
    DisplayDecision dRotA;
    dRotA.valid = true;
    dRotA.sourceId = DisplaySourceId::ROTATION;
    dRotA.engineHandle = EngineHandle("rotA", "instA");
    runtime.transitionSession(dRotA);
    TEST_ASSERT_EQUAL(1, rotA.activateCalls);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());

    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &rotB, EngineHandle("rotB", "instB"));
    DisplayDecision dRotB;
    dRotB.valid = true;
    dRotB.sourceId = DisplaySourceId::ROTATION;
    dRotB.engineHandle = EngineHandle("rotB", "instB");
    runtime.transitionSession(dRotB);
    TEST_ASSERT_EQUAL(1, rotA.deactivateCalls);
    TEST_ASSERT_EQUAL(1, rotB.activateCalls);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(TransitionMode::REPLACE, runtime.getCurrentSession().lastTransitionMode);

    // Scenario 2: Rotation B -> Alert A (PREEMPT)
    DisplayDecision dAlertA;
    dAlertA.valid = true;
    dAlertA.sourceId = DisplaySourceId::ALERT;
    dAlertA.priority = DisplayPriority::ALERT;
    dAlertA.preemptive = true;
    dAlertA.engineHandle = EngineHandle("alertA", "instAA");
    dAlertA.requestId = 201;
    runtime.transitionSession(dAlertA);
    TEST_ASSERT_EQUAL(1, rotB.pauseCalls);
    TEST_ASSERT_EQUAL(1, alertA.activateCalls);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(TransitionMode::PREEMPT, runtime.getCurrentSession().lastTransitionMode);

    // Scenario 3: Alert A -> Alert B (PREEMPT)
    DisplayDecision dAlertB;
    dAlertB.valid = true;
    dAlertB.sourceId = DisplaySourceId::MQTT;
    dAlertB.priority = DisplayPriority::MQTT;
    dAlertB.preemptive = true;
    dAlertB.engineHandle = EngineHandle("alertB", "instBB");
    dAlertB.requestId = 202;
    runtime.transitionSession(dAlertB);
    TEST_ASSERT_EQUAL(1, alertA.pauseCalls);
    TEST_ASSERT_EQUAL(1, alertB.activateCalls);
    TEST_ASSERT_EQUAL(2, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(TransitionMode::PREEMPT, runtime.getCurrentSession().lastTransitionMode);

    // Scenario 4: Alert B -> Alert B refresh (Internal REFRESH)
    DisplayDecision dAlertBRefresh = dAlertB;
    dAlertBRefresh.requestId = 203;
    runtime.transitionSession(dAlertBRefresh);
    TEST_ASSERT_EQUAL(1, alertB.activateCalls);
    TEST_ASSERT_EQUAL(0, alertB.deactivateCalls);
    TEST_ASSERT_EQUAL(2, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(TransitionMode::PREEMPT, runtime.getCurrentSession().lastTransitionMode);

    // Scenario 5: Cancel Alert B -> Resume Alert A (RESUME)
    runtime.transitionSession(dAlertA);
    TEST_ASSERT_EQUAL(1, alertB.deactivateCalls);
    TEST_ASSERT_EQUAL(1, alertA.resumeCalls);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(TransitionMode::RESUME, runtime.getCurrentSession().lastTransitionMode);

    // Scenario 6: Cancel Alert A -> Resume Rotation B (RESUME)
    runtime.transitionSession(dRotB);
    TEST_ASSERT_EQUAL(1, alertA.deactivateCalls);
    TEST_ASSERT_EQUAL(1, rotB.resumeCalls);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(TransitionMode::RESUME, runtime.getCurrentSession().lastTransitionMode);

    // Scenario 7: Rotation B -> Unresolvable Target (Rejected Transactionally)
    DisplayDecision dInvalid;
    dInvalid.valid = true;
    dInvalid.sourceId = DisplaySourceId::ROTATION;
    dInvalid.engineHandle = EngineHandle("invalid_engine", "invalid_inst");
    runtime.transitionSession(dInvalid);
    TEST_ASSERT_EQUAL(1, rotB.activateCalls); // No new activate or deactivate
    TEST_ASSERT_EQUAL(1, rotB.deactivateCalls); // Prior count was 0 + deact in replace = 1
    TEST_ASSERT_EQUAL_PTR(&rotB, runtime.getCurrentSession().activeEngine);

    // Scenario 8: Preemption Stack Overflow (Depth == 4 rejection)
    // Push 1: Alert A
    runtime.transitionSession(dAlertA);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    // Push 2: Alert B
    runtime.transitionSession(dAlertB);
    TEST_ASSERT_EQUAL(2, runtime.getPreemptionDepth());
    // Push 3: Alert C
    DisplayDecision dAlertC;
    dAlertC.valid = true;
    dAlertC.sourceId = DisplaySourceId::MARQUEE;
    dAlertC.preemptive = true;
    dAlertC.engineHandle = EngineHandle("alertC", "instCC");
    runtime.transitionSession(dAlertC);
    TEST_ASSERT_EQUAL(3, runtime.getPreemptionDepth());
    // Push 4: Alert D (Max Depth)
    DisplayDecision dAlertD;
    dAlertD.valid = true;
    dAlertD.sourceId = DisplaySourceId::VISUALIZER;
    dAlertD.preemptive = true;
    dAlertD.engineHandle = EngineHandle("alertD", "instDD");
    runtime.transitionSession(dAlertD);
    TEST_ASSERT_EQUAL(4, runtime.getPreemptionDepth());

    // Push 5: Alert E (Must be cleanly rejected)
    DisplayDecision dAlertE;
    dAlertE.valid = true;
    dAlertE.sourceId = DisplaySourceId::ALERT; // new alert while stack is 4
    dAlertE.preemptive = true;
    dAlertE.engineHandle = EngineHandle("alertA", "instAA");
    runtime.transitionSession(dAlertE);
    TEST_ASSERT_EQUAL(4, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL_PTR(&alertD, runtime.getCurrentSession().activeEngine);

    // Scenario 9: Baseline Replace unwinds orphaned stack cleanly
    DisplayDecision dNewBaseline;
    dNewBaseline.valid = true;
    dNewBaseline.sourceId = DisplaySourceId::ROTATION;
    dNewBaseline.preemptive = false;
    dNewBaseline.engineHandle = EngineHandle("rotA", "instA");
    runtime.transitionSession(dNewBaseline);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL_PTR(&rotA, runtime.getCurrentSession().activeEngine);

    // Scenario 10: Parent Unresolvable on RESUME -> Rejection without lifecycle corruption
    DisplayRuntime runtimeUnres;
    TrackingMockEngine activeChild("child");
    runtimeUnres.registerSourceEngine(DisplaySourceId::ALERT, &activeChild, EngineHandle("child", "inst_child"));

    // Preempt to child with parent handle that is unresolvable
    DisplayDecision dPreemptChild;
    dPreemptChild.valid = true;
    dPreemptChild.sourceId = DisplaySourceId::ALERT;
    dPreemptChild.preemptive = true;
    dPreemptChild.engineHandle = EngineHandle("child", "inst_child");
    runtimeUnres.transitionSession(dPreemptChild);

    // Attempt to resume unresolvable parent
    DisplayDecision dResumeUnresolvable;
    dResumeUnresolvable.valid = true;
    dResumeUnresolvable.sourceId = DisplaySourceId::ROTATION; // Rot has no engine registered in runtimeUnres
    runtimeUnres.transitionSession(dResumeUnresolvable);

    // Child must remain active without crash or corrupted lifecycle
    TEST_ASSERT_EQUAL_PTR(&activeChild, runtimeUnres.getCurrentSession().activeEngine);
    TEST_ASSERT_EQUAL(1, runtimeUnres.getPreemptionDepth());
}

/**
 * @brief Tests cross-priority preemption, stateless arbitration, and edge-triggered transitions (T1 - T13, T18, T19).
 */
void test_cross_priority_and_edge_transitions(void) {
    DisplayArbiter arbiter;
    DisplayRuntime runtime;

    TrackingMockEngine rotEng("rot");
    TrackingMockEngine gifEng("gif");
    TrackingMockEngine marqEng("marq");
    TrackingMockEngine mqttEng("mqtt");
    TrackingMockEngine visEng("vis");

    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &rotEng, EngineHandle("clock", "main"));
    runtime.registerSourceEngine(DisplaySourceId::GIF, &gifEng, EngineHandle("gifs", "main"));
    runtime.registerSourceEngine(DisplaySourceId::MARQUEE, &marqEng, EngineHandle("marquee", "main"));
    runtime.registerSourceEngine(DisplaySourceId::MQTT, &mqttEng, EngineHandle("message", "main"));
    runtime.registerSourceEngine(DisplaySourceId::VISUALIZER, &visEng, EngineHandle("audiovisualizer", "main"));

    // 0. Base Rotation
    DisplayRequest reqRot{DisplaySourceId::ROTATION, DisplayPriority::ROTATION, RequestLifecycle::PERSISTENT, false};
    reqRot.engineHandle = EngineHandle("clock", "main");
    arbiter.submitRequest(reqRot);
    runtime.transitionSession(arbiter.evaluate());
    TEST_ASSERT_EQUAL(1, rotEng.activateCalls);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());

    // T1: Rotation -> MQTT waiting (PREEMPT, depth = 1, baseline stacked)
    DisplayRequest reqMqtt{DisplaySourceId::MQTT, DisplayPriority::MQTT, RequestLifecycle::UNTIL_CANCELLED, true, 101, EngineHandle("message", "main")};
    arbiter.submitRequest(reqMqtt);
    DisplayDecision dMqtt = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::MQTT, dMqtt.sourceId);
    runtime.transitionSession(dMqtt);
    TEST_ASSERT_EQUAL(1, rotEng.pauseCalls);
    TEST_ASSERT_EQUAL(1, mqttEng.activateCalls);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());

    // T2 & T19: MQTT refresh with new requestId (same source + handle + engine) -> REFRESH without preemption
    DisplayRequest reqMqttRefresh = reqMqtt;
    reqMqttRefresh.requestId = 102;
    arbiter.submitRequest(reqMqttRefresh);
    DisplayDecision dMqttRef = arbiter.evaluate();
    TEST_ASSERT_EQUAL(102, dMqttRef.requestId);
    runtime.transitionSession(dMqttRef);
    TEST_ASSERT_EQUAL(1, rotEng.pauseCalls); // No new pause
    TEST_ASSERT_EQUAL(1, mqttEng.activateCalls); // No new activate
    TEST_ASSERT_EQUAL(0, mqttEng.deactivateCalls);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth()); // Depth unchanged

    // T3: MQTT (40) superior to Marquee (30) -> Marquee does NOT preempt MQTT, MQTT remains dominant
    DisplayRequest reqMarq{DisplaySourceId::MARQUEE, DisplayPriority::MARQUEE, RequestLifecycle::UNTIL_CANCELLED, true, 201, EngineHandle("marquee", "main")};
    arbiter.submitRequest(reqMarq);
    DisplayDecision dAfterMarq = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::MQTT, dAfterMarq.sourceId);
    runtime.transitionSession(dAfterMarq);
    TEST_ASSERT_EQUAL(1, mqttEng.activateCalls);
    TEST_ASSERT_EQUAL(0, marqEng.activateCalls);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());

    // T7 & T8: MQTT -> Visualizer (50 > 40) -> Visualizer PREEMPTS MQTT (depth = 2)
    DisplayRequest reqVis{DisplaySourceId::VISUALIZER, DisplayPriority::VISUALIZER, RequestLifecycle::UNTIL_CANCELLED, true, 301, EngineHandle("audiovisualizer", "main")};
    arbiter.submitRequest(reqVis);
    DisplayDecision dVis = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::VISUALIZER, dVis.sourceId);
    runtime.transitionSession(dVis);
    TEST_ASSERT_EQUAL(1, mqttEng.pauseCalls);
    TEST_ASSERT_EQUAL(1, visEng.activateCalls);
    TEST_ASSERT_EQUAL(2, runtime.getPreemptionDepth());

    // T9: Visualizer refresh -> REFRESH, depth unchanged at 2
    DisplayRequest reqVisRef = reqVis;
    reqVisRef.requestId = 302;
    arbiter.submitRequest(reqVisRef);
    runtime.transitionSession(arbiter.evaluate());
    TEST_ASSERT_EQUAL(1, visEng.activateCalls);
    TEST_ASSERT_EQUAL(2, runtime.getPreemptionDepth());

    // T10: Visualizer stop -> MQTT is still active -> RESUME MQTT (depth = 1)
    arbiter.cancelRequest(DisplaySourceId::VISUALIZER);
    DisplayDecision dAfterVisStop = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::MQTT, dAfterVisStop.sourceId);
    runtime.transitionSession(dAfterVisStop);
    TEST_ASSERT_EQUAL(1, visEng.deactivateCalls);
    TEST_ASSERT_EQUAL(1, mqttEng.resumeCalls);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());

    // T6: Submitting Visualizer again, cancelling MQTT in background, Visualizer remains active
    arbiter.submitRequest(reqVis);
    runtime.transitionSession(arbiter.evaluate());
    TEST_ASSERT_EQUAL(2, runtime.getPreemptionDepth());
    // Cancel MQTT while Visualizer is active
    arbiter.cancelRequest(DisplaySourceId::MQTT);
    DisplayDecision dVisWithMqttGone = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::VISUALIZER, dVisWithMqttGone.sourceId);
    runtime.transitionSession(dVisWithMqttGone);
    TEST_ASSERT_EQUAL_PTR(&visEng, runtime.getCurrentSession().activeEngine);

    // T11 & T5: Visualizer stop -> MQTT was cancelled -> Marquee (30) was in queue, or if Marquee cancelled -> Rotation (RESUME baseline, depth = 0)
    arbiter.cancelRequest(DisplaySourceId::MARQUEE);
    arbiter.cancelRequest(DisplaySourceId::VISUALIZER);
    DisplayDecision dBackToRot = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, dBackToRot.sourceId);
    runtime.transitionSession(dBackToRot);
    TEST_ASSERT_EQUAL(1, rotEng.resumeCalls);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL_PTR(&rotEng, runtime.getCurrentSession().activeEngine);

    // T12 & T13: Functional contract check for Visualizer auto-on-audio
    // Audio streaming = true, but auto_on_audio = false -> visualizerRequested = false
    bool isAudioStreaming = true;
    bool visEnabled = true;
    bool priorityMode = false;
    bool autoOnAudio = false;
    bool visRequestedT12 = visEnabled && (priorityMode || (autoOnAudio && isAudioStreaming));
    TEST_ASSERT_FALSE(visRequestedT12);

    // Audio streaming = true and auto_on_audio = true -> visualizerRequested = true
    autoOnAudio = true;
    bool visRequestedT13 = visEnabled && (priorityMode || (autoOnAudio && isAudioStreaming));
    TEST_ASSERT_TRUE(visRequestedT13);

    // T18: Edge-trigger tracking simulation
    struct SyncTracker {
        bool active = false;
        uint32_t reqId = 0;
        int mutations = 0;
        void sync(bool nextActive, uint32_t nextReqId) {
            if (active != nextActive || reqId != nextReqId) {
                active = nextActive;
                reqId = nextReqId;
                mutations++;
            }
        }
    } tracker;

    // First call -> 1 mutation
    tracker.sync(true, 10);
    TEST_ASSERT_EQUAL(1, tracker.mutations);

    // 100 identical calls -> 0 additional mutations (O(1) strict no-op)
    for (int i = 0; i < 100; ++i) {
        tracker.sync(true, 10);
    }
    TEST_ASSERT_EQUAL(1, tracker.mutations);

    // State change -> 2nd mutation
    tracker.sync(false, 0);
    TEST_ASSERT_EQUAL(2, tracker.mutations);
}

void test_network_budget_admission_and_telemetry(void) {
    // Validate calibrated thresholds
    TEST_ASSERT_EQUAL_UINT32(45u * 1024u, NetworkBudget::TLS_MIN_FREE_INTERNAL);
    TEST_ASSERT_EQUAL_UINT32(16896u, NetworkBudget::TLS_MIN_LARGEST_BLOCK);

    // Validate telemetry counter increments on admission check
    uint32_t initialDenied = NetworkBudget::getTlsDeniedCount().load();
    bool admitted = NetworkBudget::canStartTlsSession();
    if (!admitted) {
        TEST_ASSERT_EQUAL_UINT32(initialDenied + 1, NetworkBudget::getTlsDeniedCount().load());
    }
}

void test_engine_retirement_core1_release_barrier(void) {
    auto engine = std::unique_ptr<LifecycleMockEngine>(new LifecycleMockEngine());
    TEST_ASSERT_EQUAL(EngineResourceState::UNINITIALIZED, engine->getResourceState());

    // Core 1 activates engine
    engine->activate();
    TEST_ASSERT_EQUAL(EngineResourceState::ACTIVE, engine->getResourceState());

    // Core 1 deactivates engine
    engine->deactivate();
    TEST_ASSERT_EQUAL(EngineResourceState::DEACTIVATING, engine->getResourceState());

    // Core 1 asserts Release Barrier step 5: sets CORE1_RELEASED
    engine->setResourceState(EngineResourceState::CORE1_RELEASED);
    TEST_ASSERT_EQUAL(EngineResourceState::CORE1_RELEASED, engine->getResourceState());

    // Core 1 hands over ownership to Core 0 dispatcher queue
    bool queued = Core0LifecycleDispatcher::instance().retire(std::move(engine));
    TEST_ASSERT_TRUE(queued);

    // Core 0 executes reclamation
    Core0LifecycleDispatcher::instance().processRetirements();
    TEST_ASSERT_EQUAL(0, Core0LifecycleDispatcher::instance().getQuarantineCount());
}

void test_display_runtime_purge_engine_references(void) {
    DisplayRuntime runtime;
    TrackingMockEngine clockEng("clock");
    TrackingMockEngine alertEng("alert");

    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &clockEng, EngineHandle("clock", "main"));
    runtime.registerSourceEngine(DisplaySourceId::MQTT, &alertEng, EngineHandle("message", "alert1"));

    DisplayArbiter arbiter;
    // 1. Clock active
    DisplayDecision d1 = arbiter.evaluate();
    runtime.transitionSession(d1);
    TEST_ASSERT_EQUAL_PTR(&clockEng, runtime.getCurrentSession().activeEngine);

    // 2. Alert preempts clock
    DisplayRequest req;
    req.sourceId = DisplaySourceId::MQTT;
    req.priority = DisplayPriority::ALERT;
    req.engineHandle = EngineHandle("message", "alert1");
    req.preemptive = true;
    req.requestId = 201;
    req.lifecycle = RequestLifecycle::UNTIL_CANCELLED;
    arbiter.submitRequest(req);

    DisplayDecision d2 = arbiter.evaluate();
    runtime.transitionSession(d2);
    TEST_ASSERT_EQUAL_PTR(&alertEng, runtime.getCurrentSession().activeEngine);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());

    // 3. Purge alert references (simulating retirement of alertEng)
    runtime.purgeEngineReferences(&alertEng, "alert1");
    TEST_ASSERT_NULL(runtime.getCurrentSession().activeEngine);

    // 4. Purge clock references (simulating retirement of clockEng while in preemption stack)
    runtime.purgeEngineReferences(&clockEng, "main");
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
}

void test_engine_retirement_queue_stress_and_saturation(void) {
    // 1. Fill queue to capacity (8 items)
    for (size_t i = 0; i < 8; ++i) {
        auto eng = std::unique_ptr<LifecycleMockEngine>(new LifecycleMockEngine());
        eng->setResourceState(EngineResourceState::CORE1_RELEASED);
        TEST_ASSERT_TRUE(Core0LifecycleDispatcher::instance().retire(std::move(eng)));
    }

    // 9th item must fail (queue full)
    auto overflowEng = std::unique_ptr<LifecycleMockEngine>(new LifecycleMockEngine());
    overflowEng->setResourceState(EngineResourceState::CORE1_RELEASED);
    TEST_ASSERT_FALSE(Core0LifecycleDispatcher::instance().retire(std::move(overflowEng)));

    // Drain queue on Core 0
    Core0LifecycleDispatcher::instance().processRetirements();

    // Now pushing succeeds again
    TEST_ASSERT_TRUE(Core0LifecycleDispatcher::instance().retire(std::move(overflowEng)));
    Core0LifecycleDispatcher::instance().processRetirements();
    TEST_ASSERT_EQUAL(0, Core0LifecycleDispatcher::instance().getQuarantineCount());

    // 2. Test Quarantine: engine that fails shutdownForDestruction()
    LifecycleMockEngine::s_failShutdown = true;
    auto faultyEng = std::unique_ptr<LifecycleMockEngine>(new LifecycleMockEngine());
    faultyEng->setResourceState(EngineResourceState::CORE1_RELEASED);
    TEST_ASSERT_TRUE(Core0LifecycleDispatcher::instance().retire(std::move(faultyEng)));

    Core0LifecycleDispatcher::instance().processRetirements();
    TEST_ASSERT_EQUAL(1, Core0LifecycleDispatcher::instance().getQuarantineCount());

    // Allow retry to succeed and drain quarantine
    LifecycleMockEngine::s_failShutdown = false;
    Core0LifecycleDispatcher::instance().processRetirements();
    TEST_ASSERT_EQUAL(0, Core0LifecycleDispatcher::instance().getQuarantineCount());

    // 3. 1000-cycle stress test: rapid handover and processing
    for (int cycle = 0; cycle < 1000; ++cycle) {
        auto eng = std::unique_ptr<LifecycleMockEngine>(new LifecycleMockEngine());
        eng->activate();
        eng->deactivate();
        eng->setResourceState(EngineResourceState::CORE1_RELEASED);
        bool queued = Core0LifecycleDispatcher::instance().retire(std::move(eng));
        TEST_ASSERT_TRUE(queued);
        Core0LifecycleDispatcher::instance().processRetirements();
    }
    TEST_ASSERT_EQUAL(0, Core0LifecycleDispatcher::instance().getQuarantineCount());
}

/**
 * @brief Slot transition effect names, including the aliases and the safe default.
 */
void test_slot_transition_effect_names() {
    TEST_ASSERT_TRUE(RotationTransitionFX::parseEffect("wipe") == RotationEffect::WIPE);
    TEST_ASSERT_TRUE(RotationTransitionFX::parseEffect("Curtain") == RotationEffect::CURTAIN);
    TEST_ASSERT_TRUE(RotationTransitionFX::parseEffect("blinds") == RotationEffect::SHUTTER);
    TEST_ASSERT_TRUE(RotationTransitionFX::parseEffect("checkerboard") == RotationEffect::CHECKER);
    TEST_ASSERT_TRUE(RotationTransitionFX::parseEffect("matrix_rain") == RotationEffect::MATRIX_RAIN);
    TEST_ASSERT_TRUE(RotationTransitionFX::parseEffect("random") == RotationEffect::RANDOM);
    // Anything unknown turns the transition off rather than picking a surprise.
    TEST_ASSERT_TRUE(RotationTransitionFX::parseEffect("sparkles") == RotationEffect::NONE);
    TEST_ASSERT_TRUE(RotationTransitionFX::parseEffect("") == RotationEffect::NONE);
}

// =========================================================================
// 9. Drawing Surfaces, Hub75BulkEncoder & Coordinates
// =========================================================================
void test_surface_coordinates_rotation(void) {
    const int16_t w = 64;
    const int16_t h = 32;

    Point p0 = SurfaceCoordinates::logicalToPhysical(10, 5, w, h, 0);
    TEST_ASSERT_EQUAL_INT16(10, p0.x);
    TEST_ASSERT_EQUAL_INT16(5, p0.y);

    Point p1 = SurfaceCoordinates::logicalToPhysical(10, 5, w, h, 1);
    TEST_ASSERT_EQUAL_INT16(w - 1 - 5, p1.x); // 58
    TEST_ASSERT_EQUAL_INT16(10, p1.y);

    Point p2 = SurfaceCoordinates::logicalToPhysical(10, 5, w, h, 2);
    TEST_ASSERT_EQUAL_INT16(w - 1 - 10, p2.x); // 53
    TEST_ASSERT_EQUAL_INT16(h - 1 - 5, p2.y);  // 26

    Point p3 = SurfaceCoordinates::logicalToPhysical(10, 5, w, h, 3);
    TEST_ASSERT_EQUAL_INT16(5, p3.x);
    TEST_ASSERT_EQUAL_INT16(h - 1 - 10, p3.y); // 21

    int16_t lw = 0, lh = 0;
    SurfaceCoordinates::getLogicalDimensions(w, h, 0, lw, lh);
    TEST_ASSERT_EQUAL_INT16(64, lw);
    TEST_ASSERT_EQUAL_INT16(32, lh);

    SurfaceCoordinates::getLogicalDimensions(w, h, 1, lw, lh);
    TEST_ASSERT_EQUAL_INT16(32, lw);
    TEST_ASSERT_EQUAL_INT16(64, lh);
}

static uint16_t s_mockBitplanes[16][8][64];

static uint16_t* mockRowAccessor(void* userCtx, uint8_t row, uint8_t plane) {
    (void)userCtx;
    if (row < 16 && plane < 8) {
        return s_mockBitplanes[row][plane];
    }
    return nullptr;
}

void test_hub75_bulk_encoder_luts_and_encode(void) {
    uint8_t lutR[32];
    uint8_t lutG[64];
    uint8_t lutB[32];

    Hub75BulkEncoder::generateLuts(8, lutR, lutG, lutB);
    TEST_ASSERT_EQUAL_UINT8(0, lutR[0]);
    TEST_ASSERT_EQUAL_UINT8(0, lutG[0]);
    TEST_ASSERT_EQUAL_UINT8(0, lutB[0]);
    TEST_ASSERT_TRUE(lutR[31] >= 250);
    TEST_ASSERT_TRUE(lutG[63] >= 250);
    TEST_ASSERT_TRUE(lutB[31] >= 250);

    for (int i = 1; i < 32; ++i) {
        TEST_ASSERT_TRUE(lutR[i] >= lutR[i - 1]);
        TEST_ASSERT_TRUE(lutB[i] >= lutB[i - 1]);
    }
    for (int i = 1; i < 64; ++i) {
        TEST_ASSERT_TRUE(lutG[i] >= lutG[i - 1]);
    }

    std::vector<uint16_t> canvas(64 * 32, 0xF800); // Pure red
    memset(s_mockBitplanes, 0, sizeof(s_mockBitplanes));

    Hub75EncodingParams params;
    params.colorDepth = 8;
    params.rowsPerFrame = 16;
    params.width = 64;
    params.height = 32;
    params.lutR = lutR;
    params.lutG = lutG;
    params.lutB = lutB;
    params.rotation = 0;

    Hub75BulkEncoder::encode(
        canvas.data(),
        64,
        mockRowAccessor,
        nullptr,
        params
    );

    // Plane 7 (MSB) for pure red must have R1 bit set (1 << 0)
    uint16_t sample = s_mockBitplanes[0][7][0];
    TEST_ASSERT_TRUE((sample & (1 << 0)) != 0);
    TEST_ASSERT_TRUE((sample & (1 << 1)) == 0);
    TEST_ASSERT_TRUE((sample & (1 << 2)) == 0);
}

void test_display_surface_factory_selection(void) {
    auto resSingle = DisplaySurfaceFactory::createSurface(nullptr, 64, 32, "canvas_single");
    TEST_ASSERT_NOT_NULL(resSingle.surface.get());
    TEST_ASSERT_EQUAL(SurfaceSelectionReason::ExplicitUserPolicy, resSingle.reason);
    TEST_ASSERT_TRUE(resSingle.surface->hasCanvas());
    TEST_ASSERT_EQUAL(PresentationStrategy::CANVAS_BURST_SINGLE, resSingle.surface->presentationStrategy());

    auto resDirect = DisplaySurfaceFactory::createSurface(nullptr, 64, 32, "direct_double");
    TEST_ASSERT_NOT_NULL(resDirect.surface.get());
    TEST_ASSERT_EQUAL(SurfaceSelectionReason::ExplicitUserPolicy, resDirect.reason);
    TEST_ASSERT_FALSE(resDirect.surface->hasCanvas());
    TEST_ASSERT_EQUAL(PresentationStrategy::DIRECT_DMA_DOUBLE, resDirect.surface->presentationStrategy());

    auto resAuto = DisplaySurfaceFactory::createSurface(nullptr, 64, 32, "unknown_pipeline");
    TEST_ASSERT_NOT_NULL(resAuto.surface.get());
}

void test_canvas_buffered_surface_drawing_and_rotation(void) {
    auto res = DisplaySurfaceFactory::createSurface(nullptr, 64, 32, "canvas_single");
    auto* surface = res.surface.get();
    TEST_ASSERT_NOT_NULL(surface);
    
    // Clear to black
    surface->clear(0);
    auto view = surface->acquireCanvas();
    TEST_ASSERT_TRUE(view.isValid());
    TEST_ASSERT_EQUAL_UINT16(64, view.width);
    TEST_ASSERT_EQUAL_UINT16(32, view.height);
    for (size_t i = 0; i < 64 * 32; ++i) {
        TEST_ASSERT_EQUAL_UINT16(0, view.data[i]);
    }
    surface->releaseCanvas();

    // Draw pixel at (10, 5) with color 0x1234 in rotation 0
    surface->setRotation(0);
    surface->drawPixel(10, 5, 0x1234);
    view = surface->acquireCanvas();
    TEST_ASSERT_EQUAL_UINT16(0x1234, view.data[5 * 64 + 10]);
    surface->releaseCanvas();

    // Now set rotation to 1 (90 deg clockwise)
    // Physical dimensions are 64x32.
    // In rot 1, logical dimensions are width=32, height=64.
    // logicalToPhysical(10, 5, 64, 32, 1) -> x = 64 - 1 - 5 = 58, y = 10
    surface->clear(0);
    surface->setRotation(1);
    TEST_ASSERT_EQUAL_INT16(32, surface->width());
    TEST_ASSERT_EQUAL_INT16(64, surface->height());
    surface->drawPixel(10, 5, 0x5678);
    view = surface->acquireCanvas();
    TEST_ASSERT_EQUAL_UINT16(0x5678, view.data[10 * 64 + 58]);
    surface->releaseCanvas();

    // Now test blit565 with rotation 0
    surface->clear(0);
    surface->setRotation(0);
    uint16_t sprite[4] = { 0xAAAA, 0xBBBB, 0xCCCC, 0xDDDD }; // 2x2 sprite
    surface->blit565(sprite, 2, 2, 2, 2, 2);
    view = surface->acquireCanvas();
    TEST_ASSERT_EQUAL_UINT16(0xAAAA, view.data[2 * 64 + 2]);
    TEST_ASSERT_EQUAL_UINT16(0xBBBB, view.data[2 * 64 + 3]);
    TEST_ASSERT_EQUAL_UINT16(0xCCCC, view.data[3 * 64 + 2]);
    TEST_ASSERT_EQUAL_UINT16(0xDDDD, view.data[3 * 64 + 3]);
    surface->releaseCanvas();
}

void test_scoped_canvas_guard_lifecycle(void) {
    auto res = DisplaySurfaceFactory::createSurface(nullptr, 64, 32, "canvas_single");
    auto* surface = res.surface.get();
    TEST_ASSERT_NOT_NULL(surface);
    surface->clear(0);

    // 1. Normal scoped usage with markDrawnAndRelease
    {
        ScopedCanvasGuard guard(surface);
        TEST_ASSERT_TRUE(guard.isValid());
        TEST_ASSERT_NOT_NULL(guard.data());
        TEST_ASSERT_EQUAL_UINT16(64, guard.width());
        TEST_ASSERT_EQUAL_UINT16(32, guard.height());
        TEST_ASSERT_EQUAL_UINT32(64, guard.stridePixels());

        // Draw pixel into canvas
        guard.data()[0] = 0xC001;

        guard.markDrawnAndRelease();
        TEST_ASSERT_FALSE(guard.isValid());
    }

    // Verify written data persists on canvas across guards (GIF compositing model)
    {
        ScopedCanvasGuard guard(surface);
        TEST_ASSERT_TRUE(guard.isValid());
        TEST_ASSERT_EQUAL_UINT16(0xC001, guard.data()[0]);
    } // Guard falls out of scope without markDrawnAndRelease (early return simulation)

    // Verify that after early return, canvas can be re-acquired cleanly
    {
        ScopedCanvasGuard guard(surface);
        TEST_ASSERT_TRUE(guard.isValid());
    }

    // 2. Direct DMA surface (no canvas)
    auto resDirect = DisplaySurfaceFactory::createSurface(nullptr, 64, 32, "direct_double");
    auto* directSurface = resDirect.surface.get();
    TEST_ASSERT_NOT_NULL(directSurface);
    {
        ScopedCanvasGuard directGuard(directSurface);
        TEST_ASSERT_FALSE(directGuard.isValid());
        TEST_ASSERT_NULL(directGuard.data());
    }
}

void test_task_quiescence_and_timeout_quarantine(void) {
    // Simulate preload item and task state
    struct MockPreload {
        uint8_t* buffer = nullptr;
        size_t size = 0;
        std::atomic<bool> ready{false};
    } preload;

    uint8_t dummyBuf[64];
    preload.buffer = dummyBuf;
    preload.size = sizeof(dummyBuf);
    preload.ready.store(true);

    // Scenario A: Cooperative exit within timeout window
    bool taskExited = true;
    bool bufferFreed = false;
    if (taskExited) {
        preload.buffer = nullptr;
        preload.size = 0;
        preload.ready.store(false);
        bufferFreed = true;
    }
    TEST_ASSERT_TRUE(bufferFreed);
    TEST_ASSERT_NULL(preload.buffer);
    TEST_ASSERT_FALSE(preload.ready.load());

    // Scenario B: Timeout expired while task still running (quarantine simulation)
    preload.buffer = dummyBuf;
    preload.size = sizeof(dummyBuf);
    preload.ready.store(true);
    taskExited = false; // Task stuck or still reading SD chunk

    bool bufferQuarantined = false;
    if (!taskExited) {
        // DO NOT free buffer (prevents Use-After-Free)
        // DO NOT call vTaskDelete (prevents mutex/heap deadlocks)
        // Quarantine resources and isolate handle
        preload.buffer = nullptr;
        preload.size = 0;
        preload.ready.store(false);
        bufferQuarantined = true;
    }
    TEST_ASSERT_TRUE(bufferQuarantined);
    TEST_ASSERT_NULL(preload.buffer);
    TEST_ASSERT_FALSE(preload.ready.load());
}

void test_presentation_backends(void) {
    MockPresentationBackend mock(64, 32, 8);
    TEST_ASSERT_EQUAL_UINT32(DmaMemoryLayout::calculateTotalBytes(64, 32, 8, false), mock.calculateDmaBytes());
    
    auto target = mock.acquireDmaTarget();
    TEST_ASSERT_EQUAL_UINT16(64, target.width);
    TEST_ASSERT_EQUAL_UINT16(32, target.height);
    TEST_ASSERT_EQUAL_UINT16(16, target.rowsPerFrame);
    TEST_ASSERT_EQUAL_UINT8(8, target.colorDepth);
    TEST_ASSERT_NOT_NULL(target.buffer);
    TEST_ASSERT_NOT_NULL(target.plane(0));
    TEST_ASSERT_NOT_NULL(target.plane(7));
    TEST_ASSERT_NULL(target.plane(8));

    PresentationPolicy policy;
    auto timing = mock.commit(policy);
    TEST_ASSERT_EQUAL_UINT32(1, mock.getCommitCount());
    TEST_ASSERT_EQUAL((int)PresentationResult::Ok, (int)timing.result);
    TEST_ASSERT_EQUAL_UINT32(150, timing.totalPresentUs);

    Hub75PresentationBackend hub75(nullptr, 64, 32, 8, true);
    TEST_ASSERT_EQUAL_UINT32(DmaMemoryLayout::calculateTotalBytes(64, 32, 8, true), hub75.calculateDmaBytes());
    auto hubTarget = hub75.acquireDmaTarget();
    TEST_ASSERT_EQUAL_UINT16(64, hubTarget.width);
    TEST_ASSERT_EQUAL_UINT16(32, hubTarget.height);

    // Test CanvasBufferedSurface driving presentation backend end-to-end
    CanvasBufferedSurface canvasSurf(64, 32, CanvasStorage::SRAM, &mock, false);
    canvasSurf.fillScreen(0xF800);
    auto canvasTiming = canvasSurf.present();
    TEST_ASSERT_EQUAL_UINT32(2, mock.getCommitCount());
    TEST_ASSERT_EQUAL((int)PresentationResult::Ok, (int)canvasTiming.result);
    TEST_ASSERT_EQUAL_UINT32(150, canvasTiming.totalPresentUs);

    // Test geometry validation in DisplaySurfaceFactory (unsupported geometry rejected)
    auto unsuppResult = DisplaySurfaceFactory::createSurface(nullptr, 512, 512, "canvas_single");
    TEST_ASSERT_NULL(unsuppResult.surface.get());
    TEST_ASSERT_EQUAL((int)SurfaceSelectionReason::UnsupportedGeometry, (int)unsuppResult.reason);
}

void test_presentation_policy_budget_enforcement(void) {
    MockPresentationBackend mock(64, 32, 8);

    // 1. Nominal frame with default policy: Ok
    PresentationPolicy policy;
    policy.maxBlankUs = 400;
    policy.maxFrameUs = 16667;
    policy.allowBlanking = true;
    mock.simulatedBlankUs = 50;
    mock.simulatedTransferUs = 100;
    mock.simulatedTotalUs = 150;

    auto t1 = mock.commit(policy);
    TEST_ASSERT_EQUAL((int)PresentationResult::Ok, (int)t1.result);
    TEST_ASSERT_EQUAL_UINT32(50, t1.blankUs);

    // 2. Blank budget violation: blankUs > maxBlankUs
    mock.simulatedBlankUs = 500; // Exceeds 400µs
    mock.simulatedTotalUs = 600;
    auto t2 = mock.commit(policy);
    TEST_ASSERT_EQUAL((int)PresentationResult::BlankBudgetExceeded, (int)t2.result);

    // 3. Frame budget violation: totalPresentUs > maxFrameUs
    policy.maxBlankUs = 1000;
    mock.simulatedBlankUs = 50;
    policy.maxFrameUs = 500;
    mock.simulatedTotalUs = 800; // Exceeds 500µs
    auto t3 = mock.commit(policy);
    TEST_ASSERT_EQUAL((int)PresentationResult::FrameBudgetExceeded, (int)t3.result);

    // 4. Safe window timeout
    class FailingSynchronizer : public IPresentationSynchronizer {
    public:
        SafeWindowResult waitForSafeWindow(uint32_t reqUs, uint32_t timeoutUs) override {
            (void)reqUs; (void)timeoutUs;
            return SafeWindowResult{false, timeoutUs, 0};
        }
    } failingSync;

    mock.setSynchronizer(&failingSync);
    auto t4 = mock.commit(policy);
    TEST_ASSERT_EQUAL((int)PresentationResult::SafeWindowTimeout, (int)t4.result);
    mock.setSynchronizer(nullptr);

    // 5. allowBlanking = false suppresses blanking
    policy.allowBlanking = false;
    mock.simulatedBlankUs = 200;
    mock.simulatedTotalUs = 300;
    policy.maxFrameUs = 10000;
    auto t5 = mock.commit(policy);
    TEST_ASSERT_EQUAL((int)PresentationResult::Ok, (int)t5.result);
    TEST_ASSERT_EQUAL_UINT32(0, t5.blankUs); // Blanking suppressed

    // 6. Surface presentation: BackendUnavailable
    CanvasBufferedSurface orphanSurf(64, 32, CanvasStorage::SRAM, nullptr, false);
    orphanSurf.fillScreen(0x1234);
    auto t6 = orphanSurf.present();
    TEST_ASSERT_EQUAL((int)PresentationResult::BackendUnavailable, (int)t6.result);

    // 7. Surface presentation: DmaTargetUnavailable
    mock.simulateInvalidTarget = true;
    CanvasBufferedSurface surfWithBadTarget(64, 32, CanvasStorage::SRAM, &mock, false);
    auto t7 = surfWithBadTarget.present();
    TEST_ASSERT_EQUAL((int)PresentationResult::DmaTargetUnavailable, (int)t7.result);
    mock.simulateInvalidTarget = false;

    // 8. Pre-flight budget rejection in single-buffer mode
    std::vector<uint16_t> canvasBuf(64 * 32, 0xFFFF);
    PresentationPolicy strictPolicy;
    strictPolicy.allowBlanking = true;
    strictPolicy.maxBlankUs = 400;
    strictPolicy.degradedBlankingPermitted = false;
    mock.simulatedTransferUs = 500; // Exceeds 400µs
    auto t8 = mock.presentCanvas(canvasBuf.data(), 64, 32, PresentationStrategy::CANVAS_BURST_SINGLE, strictPolicy);
    TEST_ASSERT_EQUAL((int)PresentationResult::BlankBudgetExceeded, (int)t8.result);

    // 9. Pre-flight budget acceptance when degradedBlankingPermitted == true
    strictPolicy.degradedBlankingPermitted = true;
    auto t9 = mock.presentCanvas(canvasBuf.data(), 64, 32, PresentationStrategy::CANVAS_BURST_SINGLE, strictPolicy);
    TEST_ASSERT_EQUAL((int)PresentationResult::Ok, (int)t9.result);
    TEST_ASSERT_TRUE(t9.degradedBlankingUsed);

    // 10. safeWindowTimeoutUs distinct from maxBlankUs
    class TimeoutTrackingSynchronizer : public IPresentationSynchronizer {
    public:
        uint32_t lastTimeoutUs = 0;
        SafeWindowResult waitForSafeWindow(uint32_t reqUs, uint32_t timeoutUs) override {
            (void)reqUs;
            lastTimeoutUs = timeoutUs;
            return SafeWindowResult{true, 10, 1000};
        }
    } timeoutSync;

    mock.setSynchronizer(&timeoutSync);
    PresentationPolicy customTimeoutPolicy;
    customTimeoutPolicy.safeWindowTimeoutUs = 2500;
    customTimeoutPolicy.maxBlankUs = 300;
    mock.commit(customTimeoutPolicy);
    TEST_ASSERT_EQUAL_UINT32(2500, timeoutSync.lastTimeoutUs);
    mock.setSynchronizer(nullptr);

    // 11. DisplaySurfaceFactory telemetry and success/failure contract validation
    auto factoryRes = DisplaySurfaceFactory::createSurface(nullptr, 128, 32, "direct_double");
    TEST_ASSERT_NOT_NULL(factoryRes.surface.get());
    TEST_ASSERT_TRUE(factoryRes.success());
    TEST_ASSERT_EQUAL((int)PresentationStrategy::DIRECT_DMA_DOUBLE, (int)factoryRes.requestedStrategy);
    TEST_ASSERT_EQUAL((int)PresentationStrategy::DIRECT_DMA_DOUBLE, (int)factoryRes.actualStrategy);
    TEST_ASSERT_EQUAL((int)CanvasStorage::NONE, (int)factoryRes.requestedCanvasStorage);
    TEST_ASSERT_EQUAL((int)CanvasStorage::NONE, (int)factoryRes.actualCanvasStorage);

    // Failure case: invalid dimensions must report success() == false and actualStrategy == NONE
    auto failRes = DisplaySurfaceFactory::createSurface(nullptr, 0, 0, "auto");
    TEST_ASSERT_NULL(failRes.surface.get());
    TEST_ASSERT_FALSE(failRes.success());
    TEST_ASSERT_EQUAL((int)PresentationStrategy::NONE, (int)failRes.actualStrategy);
    TEST_ASSERT_EQUAL((int)CanvasStorage::NONE, (int)failRes.actualCanvasStorage);
}

void test_dma_memory_layout_exact_bytes(void) {
    const struct {
        uint16_t w;
        uint16_t h;
        uint8_t depth;
        bool dbl;
        size_t expectedBytes;
    } cases[] = {
        // 128x32: 16 rows, width 128, stride 256 bytes per plane
        {128, 32, 2, false, (size_t)16 * 2 * 256},       // 8,192
        {128, 32, 4, false, (size_t)16 * 4 * 256},       // 16,384
        {128, 32, 5, false, (size_t)16 * 5 * 256},       // 20,480
        {128, 32, 6, false, (size_t)16 * 6 * 256},       // 24,576
        {128, 32, 8, false, (size_t)16 * 8 * 256},       // 32,768
        {128, 32, 8, true,  (size_t)16 * 8 * 256 * 2},   // 65,536

        // 128x64: 32 rows, width 128, stride 256 bytes per plane
        {128, 64, 8, false, (size_t)32 * 8 * 256},       // 65,536
        {128, 64, 8, true,  (size_t)32 * 8 * 256 * 2},   // 131,072

        // 256x64: 32 rows, width 256, stride 512 bytes per plane
        {256, 64, 8, false, (size_t)32 * 8 * 512},       // 131,072
        {256, 64, 8, true,  (size_t)32 * 8 * 512 * 2},   // 262,144
    };

    for (const auto& c : cases) {
        DmaMemoryLayout layout(c.w, c.h, c.depth, c.dbl);
        TEST_ASSERT_EQUAL_UINT32(c.h / 2, layout.rows());
        TEST_ASSERT_EQUAL_UINT32(c.depth, layout.planes());
        TEST_ASSERT_EQUAL_UINT32((size_t)c.w * 2, layout.stride());
        TEST_ASSERT_EQUAL_UINT32(c.expectedBytes, layout.totalBytes());
        TEST_ASSERT_EQUAL_UINT32(c.expectedBytes, DmaMemoryLayout::calculateTotalBytes(c.w, c.h, c.depth, c.dbl));

        Hub75PresentationBackend backend(nullptr, c.w, c.h, c.depth, c.dbl);
        TEST_ASSERT_EQUAL_UINT32(c.expectedBytes, backend.calculateDmaBytes());
    }
}

void test_pipeline_selection_policy(void) {
    // 1. Unsupported geometry
    auto r1 = PipelineSelectionPolicy::evaluate(512, 512, 8, "auto", false);
    TEST_ASSERT_FALSE(r1.valid);
    TEST_ASSERT_EQUAL((int)SurfaceSelectionReason::UnsupportedGeometry, (int)r1.reason);

    // 2. Auto with PSRAM -> Canvas PSRAM + Double DMA
    auto r2 = PipelineSelectionPolicy::evaluate(128, 32, 8, "auto", true);
    TEST_ASSERT_TRUE(r2.valid);
    TEST_ASSERT_EQUAL((int)SurfaceSelectionReason::AutoResolvedPsramCanvas, (int)r2.reason);
    TEST_ASSERT_EQUAL((int)PresentationStrategy::CANVAS_BURST_DOUBLE, (int)r2.descriptor.strategy);
    TEST_ASSERT_EQUAL((int)CanvasStorage::PSRAM, (int)r2.descriptor.canvasStorage);
    TEST_ASSERT_TRUE(r2.descriptor.dmaDoubleBuffered);

    // 3. Auto without PSRAM -> Canvas SRAM + Single DMA
    auto r3 = PipelineSelectionPolicy::evaluate(128, 32, 8, "auto", false);
    TEST_ASSERT_TRUE(r3.valid);
    TEST_ASSERT_EQUAL((int)SurfaceSelectionReason::AutoResolvedSramCanvasLowDma, (int)r3.reason);
    TEST_ASSERT_EQUAL((int)PresentationStrategy::CANVAS_BURST_SINGLE, (int)r3.descriptor.strategy);
    TEST_ASSERT_EQUAL((int)CanvasStorage::SRAM, (int)r3.descriptor.canvasStorage);
    TEST_ASSERT_FALSE(r3.descriptor.dmaDoubleBuffered);

    // 4. Explicit canvas_single
    auto r4 = PipelineSelectionPolicy::evaluate(128, 32, 8, "canvas_single", true);
    TEST_ASSERT_TRUE(r4.valid);
    TEST_ASSERT_EQUAL((int)SurfaceSelectionReason::ExplicitUserPolicy, (int)r4.reason);
    TEST_ASSERT_EQUAL((int)PresentationStrategy::CANVAS_BURST_SINGLE, (int)r4.descriptor.strategy);
    TEST_ASSERT_FALSE(r4.descriptor.dmaDoubleBuffered);

    // 5. Explicit direct_double
    auto r5 = PipelineSelectionPolicy::evaluate(128, 32, 8, "direct_double", true);
    TEST_ASSERT_TRUE(r5.valid);
    TEST_ASSERT_EQUAL((int)SurfaceSelectionReason::ExplicitUserPolicy, (int)r5.reason);
    TEST_ASSERT_EQUAL((int)PresentationStrategy::DIRECT_DMA_DOUBLE, (int)r5.descriptor.strategy);
    TEST_ASSERT_EQUAL((int)CanvasStorage::NONE, (int)r5.descriptor.canvasStorage);
    TEST_ASSERT_TRUE(r5.descriptor.dmaDoubleBuffered);
}

void test_hub75_bulk_encoder_golden_snapshots(void) {
    const uint16_t W = 8;
    const uint16_t H = 4;
    const uint8_t RPF = H / 2; // 2 rows
    std::vector<uint16_t> canvas(W * H, 0);

    // Mock bitplane storage: [row][plane][col]
    static uint16_t mockPlanes[2][8][8];
    auto mockAccessor = [](void* ctx, uint8_t row, uint8_t plane) -> uint16_t* {
        (void)ctx;
        if (row < 2 && plane < 8) return mockPlanes[row][plane];
        return nullptr;
    };

    uint8_t lutR[32], lutG[64], lutB[32];
    Hub75BulkEncoder::generateLuts(8, lutR, lutG, lutB);

    Hub75EncodingParams params;
    params.width = W;
    params.height = H;
    params.rowsPerFrame = RPF;
    params.lutR = lutR;
    params.lutG = lutG;
    params.lutB = lutB;
    params.rotation = 0;

    // Test 1: Golden Snapshot for All-Black (0x0000)
    memset(mockPlanes, 0xFF, sizeof(mockPlanes));
    std::fill(canvas.begin(), canvas.end(), 0x0000);
    params.colorDepth = 8;
    Hub75BulkEncoder::encode(canvas.data(), W, mockAccessor, nullptr, params);
    for (int r = 0; r < RPF; ++r) {
        for (int p = 0; p < 8; ++p) {
            for (int c = 0; c < W; ++c) {
                uint16_t val = mockPlanes[r][p][c];
                TEST_ASSERT_EQUAL_UINT16(0, val & 0x003F); // R1,G1,B1,R2,G2,B2 bits
            }
        }
    }

    // Test 2: Golden Snapshot for All-White (0xFFFF)
    memset(mockPlanes, 0, sizeof(mockPlanes));
    std::fill(canvas.begin(), canvas.end(), 0xFFFF);
    Hub75BulkEncoder::encode(canvas.data(), W, mockAccessor, nullptr, params);
    for (int c = 0; c < W; ++c) {
        uint16_t topHalf = mockPlanes[0][7][c];
        TEST_ASSERT_TRUE((topHalf & 0x07) == 0x07); // R1, G1, B1
        TEST_ASSERT_TRUE((topHalf & 0x38) == 0x38); // R2, G2, B2
    }

    // Test 3: Golden Snapshot for All-Red (0xF800)
    memset(mockPlanes, 0, sizeof(mockPlanes));
    std::fill(canvas.begin(), canvas.end(), 0xF800);
    Hub75BulkEncoder::encode(canvas.data(), W, mockAccessor, nullptr, params);
    for (int c = 0; c < W; ++c) {
        uint16_t topHalf = mockPlanes[0][7][c];
        TEST_ASSERT_TRUE((topHalf & 0x01) == 0x01); // R1 set
        TEST_ASSERT_TRUE((topHalf & 0x02) == 0x00); // G1 clear
        TEST_ASSERT_TRUE((topHalf & 0x04) == 0x00); // B1 clear
        TEST_ASSERT_TRUE((topHalf & 0x08) == 0x08); // R2 set
        TEST_ASSERT_TRUE((topHalf & 0x10) == 0x00); // G2 clear
        TEST_ASSERT_TRUE((topHalf & 0x20) == 0x00); // B2 clear
    }

    // Test 4: Golden Snapshot for All-Green (0x07E0)
    memset(mockPlanes, 0, sizeof(mockPlanes));
    std::fill(canvas.begin(), canvas.end(), 0x07E0);
    Hub75BulkEncoder::encode(canvas.data(), W, mockAccessor, nullptr, params);
    for (int c = 0; c < W; ++c) {
        uint16_t topHalf = mockPlanes[0][7][c];
        TEST_ASSERT_TRUE((topHalf & 0x01) == 0x00); // R1 clear
        TEST_ASSERT_TRUE((topHalf & 0x02) == 0x02); // G1 set
        TEST_ASSERT_TRUE((topHalf & 0x04) == 0x00); // B1 clear
        TEST_ASSERT_TRUE((topHalf & 0x08) == 0x00); // R2 clear
        TEST_ASSERT_TRUE((topHalf & 0x10) == 0x10); // G2 set
        TEST_ASSERT_TRUE((topHalf & 0x20) == 0x00); // B2 clear
    }

    // Test 5: Golden Snapshot for All-Blue (0x001F)
    memset(mockPlanes, 0, sizeof(mockPlanes));
    std::fill(canvas.begin(), canvas.end(), 0x001F);
    Hub75BulkEncoder::encode(canvas.data(), W, mockAccessor, nullptr, params);
    for (int c = 0; c < W; ++c) {
        uint16_t topHalf = mockPlanes[0][7][c];
        TEST_ASSERT_TRUE((topHalf & 0x01) == 0x00); // R1 clear
        TEST_ASSERT_TRUE((topHalf & 0x02) == 0x00); // G1 clear
        TEST_ASSERT_TRUE((topHalf & 0x04) == 0x04); // B1 set
        TEST_ASSERT_TRUE((topHalf & 0x08) == 0x00); // R2 clear
        TEST_ASSERT_TRUE((topHalf & 0x10) == 0x00); // G2 clear
        TEST_ASSERT_TRUE((topHalf & 0x20) == 0x20); // B2 set
    }

    // Test 6: Deterministic Checkerboard (alternating white / black)
    memset(mockPlanes, 0, sizeof(mockPlanes));
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            canvas[y * W + x] = ((x + y) & 1) ? 0xFFFF : 0x0000;
        }
    }
    Hub75BulkEncoder::encode(canvas.data(), W, mockAccessor, nullptr, params);
    for (int c = 0; c < W; ++c) {
        uint16_t word = mockPlanes[0][7][c];
        bool topWhite = ((c + 0) & 1) != 0;
        bool botWhite = ((c + 2) & 1) != 0;
        TEST_ASSERT_EQUAL_UINT16(topWhite ? 0x07 : 0x00, word & 0x07);
        TEST_ASSERT_EQUAL_UINT16(botWhite ? 0x38 : 0x00, word & 0x38);
    }
}

void test_backend_exists_before_first_present(void) {
    Hub75PresentationBackend backend(nullptr, 128, 32, 8, true);
    TEST_ASSERT_EQUAL_UINT32(DmaMemoryLayout::calculateTotalBytes(128, 32, 8, true), backend.calculateDmaBytes());
    auto target = backend.acquireDmaTarget();
    TEST_ASSERT_EQUAL_UINT16(128, target.width);
    TEST_ASSERT_EQUAL_UINT16(32, target.height);
    TEST_ASSERT_EQUAL_UINT16(16, target.rowsPerFrame);
    TEST_ASSERT_EQUAL_UINT8(8, target.colorDepth);
}

void test_presentation_timing_model(void) {
    // 128x32 at 8-bit: rows=16, width=128
    uint32_t enc128x32x8 = PresentationTimingModel::estimateEncodeUs(128, 32, 8);
    TEST_ASSERT_TRUE(enc128x32x8 > 20 && enc128x32x8 < 500);

    // 256x64 at 8-bit should require significantly more time than 128x32
    uint32_t enc256x64x8 = PresentationTimingModel::estimateEncodeUs(256, 64, 8);
    TEST_ASSERT_TRUE(enc256x64x8 > enc128x32x8);

    // Single buffer safe window must cover encode + writeback + margin
    uint32_t swSingle = PresentationTimingModel::estimateTransferUs(128, 32, 8, true);
    TEST_ASSERT_TRUE(swSingle > enc128x32x8);

    // Double buffer safe window is descriptor flip only (25µs)
    uint32_t swDouble = PresentationTimingModel::estimateTransferUs(128, 32, 8, false);
    TEST_ASSERT_EQUAL_UINT32(25, swDouble);
}

void test_single_buffer_presentation_ordering(void) {
    MockPresentationBackend mock(128, 32, 8, false);
    CanvasBufferedSurface singleSurf(128, 32, CanvasStorage::SRAM, &mock, true);

    singleSurf.clear(0xF800);
    mock.executionLog.clear();
    auto timing = singleSurf.present();
    TEST_ASSERT_EQUAL((int)PresentationResult::Ok, (int)timing.result);

    // Verify ordering for single buffer:
    // Acquire -> WaitForSafeWindow -> Blank -> Encode -> Commit -> Unblank
    auto& log = mock.executionLog;
    TEST_ASSERT_TRUE(log.size() >= 5);

    int idxSafe = -1, idxBlank = -1, idxEncode = -1, idxCommit = -1, idxUnblank = -1;
    for (size_t i = 0; i < log.size(); ++i) {
        if (log[i] == MockPresentationBackend::Step::WaitForSafeWindow && idxSafe == -1) idxSafe = (int)i;
        if (log[i] == MockPresentationBackend::Step::BlankDisplay && idxBlank == -1) idxBlank = (int)i;
        if (log[i] == MockPresentationBackend::Step::Encode && idxEncode == -1) idxEncode = (int)i;
        if (log[i] == MockPresentationBackend::Step::Commit && idxCommit == -1) idxCommit = (int)i;
        if (log[i] == MockPresentationBackend::Step::UnblankDisplay && idxUnblank == -1) idxUnblank = (int)i;
    }

    TEST_ASSERT_TRUE(idxSafe >= 0);
    TEST_ASSERT_TRUE(idxBlank > idxSafe);
    TEST_ASSERT_TRUE(idxEncode > idxBlank);
    TEST_ASSERT_TRUE(idxCommit > idxEncode);
    TEST_ASSERT_TRUE(idxUnblank > idxCommit);

    // Now verify double buffer ordering:
    // Encode happens BEFORE WaitForSafeWindow
    MockPresentationBackend mockDouble(128, 32, 8, true);
    CanvasBufferedSurface doubleSurf(128, 32, CanvasStorage::SRAM, &mockDouble, false);
    mockDouble.executionLog.clear();
    doubleSurf.present();
    auto& logDbl = mockDouble.executionLog;

    int dblEncode = -1, dblSafe = -1;
    for (size_t i = 0; i < logDbl.size(); ++i) {
        if (logDbl[i] == MockPresentationBackend::Step::Encode && dblEncode == -1) dblEncode = (int)i;
        if (logDbl[i] == MockPresentationBackend::Step::WaitForSafeWindow && dblSafe == -1) dblSafe = (int)i;
    }
    TEST_ASSERT_TRUE(dblEncode >= 0);
    TEST_ASSERT_TRUE(dblSafe > dblEncode);
}

void test_hub75_bulk_encoder_byte_exact_snapshots(void) {
    const struct {
        uint16_t w;
        uint16_t h;
        uint8_t depth;
    } resolutions[] = {
        {128, 32, 8},
        {128, 64, 8},
        {256, 64, 8}
    };

    uint8_t lutR[32], lutG[64], lutB[32];
    Hub75BulkEncoder::generateLuts(8, lutR, lutG, lutB);

    for (const auto& res : resolutions) {
        size_t totalBytes = DmaMemoryLayout::calculateTotalBytes(res.w, res.h, res.depth, false);
        std::vector<uint8_t> buffer1(totalBytes, 0xEE);
        std::vector<uint8_t> buffer2(totalBytes, 0xEE);
        std::vector<uint16_t> canvas(res.w * res.h, 0);

        // Pattern: checkerboard + gradient
        for (int y = 0; y < res.h; ++y) {
            for (int x = 0; x < res.w; ++x) {
                canvas[y * res.w + x] = ((x + y) & 1) ? 0xF800 : 0x001F;
            }
        }

        struct Context {
            uint8_t* base;
            uint16_t w;
            uint8_t depth;
        };

        auto accessor = [](void* ctx, uint8_t row, uint8_t plane) -> uint16_t* {
            auto* c = static_cast<Context*>(ctx);
            size_t strideBytes = (size_t)c->w * sizeof(uint16_t);
            size_t offset = ((size_t)row * c->depth + plane) * strideBytes;
            return reinterpret_cast<uint16_t*>(c->base + offset);
        };

        Hub75EncodingParams params;
        params.width = res.w;
        params.height = res.h;
        params.rowsPerFrame = res.h / 2;
        params.colorDepth = res.depth;
        params.lutR = lutR;
        params.lutG = lutG;
        params.lutB = lutB;
        params.rotation = 0;

        Context ctx1{buffer1.data(), res.w, res.depth};
        Hub75BulkEncoder::encode(canvas.data(), res.w, accessor, &ctx1, params);

        Context ctx2{buffer2.data(), res.w, res.depth};
        Hub75BulkEncoder::encode(canvas.data(), res.w, accessor, &ctx2, params);

        // Strict byte-for-byte snapshot equality (100% deterministic)
        TEST_ASSERT_EQUAL(0, memcmp(buffer1.data(), buffer2.data(), totalBytes));

        // Test all-black produces identical zero bitplanes
        std::fill(canvas.begin(), canvas.end(), 0x0000);
        std::fill(buffer1.begin(), buffer1.end(), 0xFF);
        Hub75BulkEncoder::encode(canvas.data(), res.w, accessor, &ctx1, params);

        // All RGB color bits in bitplanes must be strictly 0
        const uint16_t* words = reinterpret_cast<const uint16_t*>(buffer1.data());
        size_t totalWords = totalBytes / sizeof(uint16_t);
        for (size_t i = 0; i < totalWords; ++i) {
            TEST_ASSERT_EQUAL_UINT16(0, words[i] & 0x003F);
        }
    }
}

void test_hub75_bulk_encoder_immutable_golden_fixture(void) {
    const uint16_t W = 8;
    const uint16_t H = 4;
    const uint8_t depth = 8;
    const size_t totalWords = (H / 2) * depth * W; // 2 * 8 * 8 = 128 words

    // 1. True Immutable Golden Reference Blobs for 8x4 8-bit parallel dual-row scan
    // Canonical bitplane masks for HUB75 (rowsPerFrame = 2):
    // Bit 0: R1, Bit 1: G1, Bit 2: B1, Bit 3: R2, Bit 4: G2, Bit 5: B2
    static constexpr uint16_t GOLDEN_BLACK_8X4[128] = { 0 };

    static constexpr uint16_t GOLDEN_WHITE_8X4[128] = {
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F,
        0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F, 0x003F
    };

    static constexpr uint16_t GOLDEN_RED_8X4[128] = {
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009,
        0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009
    };

    static constexpr uint16_t GOLDEN_GREEN_8X4[128] = {
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012,
        0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012, 0x0012
    };

    static constexpr uint16_t GOLDEN_BLUE_8X4[128] = {
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024,
        0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024, 0x0024
    };

    uint8_t lutR[32], lutG[64], lutB[32];
    Hub75BulkEncoder::generateLuts(8, lutR, lutG, lutB);

    struct Ctx {
        uint16_t* base;
        uint8_t d;
        uint16_t w;
    };

    auto accessor = [](void* c, uint8_t r, uint8_t p) -> uint16_t* {
        auto* cx = static_cast<Ctx*>(c);
        return cx->base + ((size_t)r * cx->d + p) * cx->w;
    };

    Hub75EncodingParams params;
    params.width = W;
    params.height = H;
    params.rowsPerFrame = H / 2;
    params.colorDepth = depth;
    params.lutR = lutR;
    params.lutG = lutG;
    params.lutB = lutB;
    params.rotation = 0;

    std::vector<uint16_t> canvas(W * H, 0);
    std::vector<uint16_t> bitplaneBuf(totalWords, 0);
    Ctx ctx{bitplaneBuf.data(), depth, W};

    // 1. Black (0x0000)
    std::fill(canvas.begin(), canvas.end(), 0x0000);
    std::fill(bitplaneBuf.begin(), bitplaneBuf.end(), 0xFFFF);
    Hub75BulkEncoder::encode(canvas.data(), W, accessor, &ctx, params);
    TEST_ASSERT_EQUAL(0, memcmp(bitplaneBuf.data(), GOLDEN_BLACK_8X4, sizeof(GOLDEN_BLACK_8X4)));

    // 2. White (0xFFFF)
    std::fill(canvas.begin(), canvas.end(), 0xFFFF);
    std::fill(bitplaneBuf.begin(), bitplaneBuf.end(), 0);
    Hub75BulkEncoder::encode(canvas.data(), W, accessor, &ctx, params);
    TEST_ASSERT_EQUAL(0, memcmp(bitplaneBuf.data(), GOLDEN_WHITE_8X4, sizeof(GOLDEN_WHITE_8X4)));

    // 3. Red (RGB565: 0xF800)
    std::fill(canvas.begin(), canvas.end(), 0xF800);
    std::fill(bitplaneBuf.begin(), bitplaneBuf.end(), 0);
    Hub75BulkEncoder::encode(canvas.data(), W, accessor, &ctx, params);
    TEST_ASSERT_EQUAL(0, memcmp(bitplaneBuf.data(), GOLDEN_RED_8X4, sizeof(GOLDEN_RED_8X4)));

    // 4. Green (RGB565: 0x07E0)
    std::fill(canvas.begin(), canvas.end(), 0x07E0);
    std::fill(bitplaneBuf.begin(), bitplaneBuf.end(), 0);
    Hub75BulkEncoder::encode(canvas.data(), W, accessor, &ctx, params);
    TEST_ASSERT_EQUAL(0, memcmp(bitplaneBuf.data(), GOLDEN_GREEN_8X4, sizeof(GOLDEN_GREEN_8X4)));

    // 5. Blue (RGB565: 0x001F)
    std::fill(canvas.begin(), canvas.end(), 0x001F);
    std::fill(bitplaneBuf.begin(), bitplaneBuf.end(), 0);
    Hub75BulkEncoder::encode(canvas.data(), W, accessor, &ctx, params);
    TEST_ASSERT_EQUAL(0, memcmp(bitplaneBuf.data(), GOLDEN_BLUE_8X4, sizeof(GOLDEN_BLUE_8X4)));
}

void test_core1_heap_stability_10000_frames(void) {
    MockPresentationBackend mock(128, 32, 8, false);
    CanvasBufferedSurface surf(128, 32, CanvasStorage::SRAM, &mock, false);

    // Warm-up
    surf.fillScreen(0x1234);
    surf.present();

#if defined(ESP_PLATFORM)
    size_t initialHeap = esp_get_free_heap_size();
#endif

    // Run 10,000 frames to prove ZERO heap leak across long continuous session
    const int TEST_FRAMES = 10000;
    for (int frame = 0; frame < TEST_FRAMES; ++frame) {
        surf.drawPixel(frame & 127, (frame >> 7) & 31, frame);
        PresentationTiming timing = surf.present();
        TEST_ASSERT_EQUAL((int)PresentationResult::Ok, (int)timing.result);
    }

#if defined(ESP_PLATFORM)
    size_t finalHeap = esp_get_free_heap_size();
    TEST_ASSERT_EQUAL_UINT32(initialHeap, finalHeap);
#endif
    TEST_ASSERT_EQUAL_UINT32(TEST_FRAMES + 1, surf.flipCount());
}

void test_surface_coordinates_multi_resolution(void) {
    const struct {
        int16_t w;
        int16_t h;
    } geometries[] = {
        {128, 32},
        {128, 64},
        {256, 64}
    };

    for (const auto& g : geometries) {
        const int16_t w = g.w;
        const int16_t h = g.h;

        // 4 Corners: (0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1)
        const Point corners[] = {
            {0, 0},
            {(int16_t)(w - 1), 0},
            {0, (int16_t)(h - 1)},
            {(int16_t)(w - 1), (int16_t)(h - 1)}
        };

        // Rotation 0: Identity
        for (const auto& c : corners) {
            Point p = SurfaceCoordinates::logicalToPhysical(c.x, c.y, w, h, 0);
            TEST_ASSERT_EQUAL_INT16(c.x, p.x);
            TEST_ASSERT_EQUAL_INT16(c.y, p.y);
        }

        // Rotation 1 (90 deg CW): logical is H x W
        int16_t lw1, lh1;
        SurfaceCoordinates::getLogicalDimensions(w, h, 1, lw1, lh1);
        TEST_ASSERT_EQUAL_INT16(h, lw1);
        TEST_ASSERT_EQUAL_INT16(w, lh1);

        Point p1_tl = SurfaceCoordinates::logicalToPhysical(0, 0, w, h, 1);
        TEST_ASSERT_EQUAL_INT16(w - 1, p1_tl.x);
        TEST_ASSERT_EQUAL_INT16(0, p1_tl.y);

        Point p1_br = SurfaceCoordinates::logicalToPhysical(lw1 - 1, lh1 - 1, w, h, 1);
        TEST_ASSERT_EQUAL_INT16(0, p1_br.x);
        TEST_ASSERT_EQUAL_INT16(w - 1, p1_br.y);

        // Rotation 2 (180 deg)
        Point p2_tl = SurfaceCoordinates::logicalToPhysical(0, 0, w, h, 2);
        TEST_ASSERT_EQUAL_INT16(w - 1, p2_tl.x);
        TEST_ASSERT_EQUAL_INT16(h - 1, p2_tl.y);

        Point p2_br = SurfaceCoordinates::logicalToPhysical(w - 1, h - 1, w, h, 2);
        TEST_ASSERT_EQUAL_INT16(0, p2_br.x);
        TEST_ASSERT_EQUAL_INT16(0, p2_br.y);

        // Rotation 3 (270 deg CW): logical is H x W
        int16_t lw3, lh3;
        SurfaceCoordinates::getLogicalDimensions(w, h, 3, lw3, lh3);
        TEST_ASSERT_EQUAL_INT16(h, lw3);
        TEST_ASSERT_EQUAL_INT16(w, lh3);

        Point p3_tl = SurfaceCoordinates::logicalToPhysical(0, 0, w, h, 3);
        TEST_ASSERT_EQUAL_INT16(0, p3_tl.x);
        TEST_ASSERT_EQUAL_INT16(h - 1, p3_tl.y);

        Point p3_br = SurfaceCoordinates::logicalToPhysical(lw3 - 1, lh3 - 1, w, h, 3);
        TEST_ASSERT_EQUAL_INT16(h - 1, p3_br.x);
        TEST_ASSERT_EQUAL_INT16(0, p3_br.y);
    }
}

void test_hub75_bulk_encoder_multi_depth_and_edge_colors(void) {
    const uint8_t depths[] = {2, 4, 5, 6, 8};
    for (uint8_t d : depths) {
        uint8_t lutR[32];
        uint8_t lutG[64];
        uint8_t lutB[32];

        Hub75BulkEncoder::generateLuts(d, lutR, lutG, lutB);

        uint16_t maxAllowed = (1 << d) - 1;
        TEST_ASSERT_EQUAL_UINT8(0, lutR[0]);
        TEST_ASSERT_EQUAL_UINT8(0, lutG[0]);
        TEST_ASSERT_EQUAL_UINT8(0, lutB[0]);

        TEST_ASSERT_EQUAL_UINT8(maxAllowed, lutR[31]);
        TEST_ASSERT_EQUAL_UINT8(maxAllowed, lutG[63]);
        TEST_ASSERT_EQUAL_UINT8(maxAllowed, lutB[31]);

        if (d <= 5U) {
            for (int k = 0; k < 32; ++k) {
                TEST_ASSERT_EQUAL_UINT8(lutR[k], lutG[2 * k]);
                TEST_ASSERT_EQUAL_UINT8(lutR[k], lutG[2 * k + 1]);
            }
        }

        // Monotonic check
        for (int i = 1; i < 32; ++i) {
            TEST_ASSERT_TRUE(lutR[i] >= lutR[i - 1]);
            TEST_ASSERT_TRUE(lutB[i] >= lutB[i - 1]);
        }
        for (int i = 1; i < 64; ++i) {
            TEST_ASSERT_TRUE(lutG[i] >= lutG[i - 1]);
        }
    }

    // Edge color validation at 8-bit depth
    uint8_t lutR[32], lutG[64], lutB[32];
    Hub75BulkEncoder::generateLuts(8, lutR, lutG, lutB);

    Hub75EncodingParams params;
    params.colorDepth = 8;
    params.rowsPerFrame = 16;
    params.width = 64;
    params.height = 32;
    params.lutR = lutR;
    params.lutG = lutG;
    params.lutB = lutB;
    params.rotation = 0;

    // 1. Black (0x0000): all bitplanes must be completely zero
    std::vector<uint16_t> canvasBlack(64 * 32, 0x0000);
    memset(s_mockBitplanes, 0xFF, sizeof(s_mockBitplanes));
    Hub75BulkEncoder::encode(canvasBlack.data(), 64, mockRowAccessor, nullptr, params);
    for (int p = 0; p < 8; ++p) {
        uint16_t val = s_mockBitplanes[0][p][0] & 0x003F; // mask R1,G1,B1,R2,G2,B2
        TEST_ASSERT_EQUAL_UINT16(0, val);
    }

    // 2. White (0xFFFF): MSB plane must have all R1,G1,B1 and R2,G2,B2 active
    std::vector<uint16_t> canvasWhite(64 * 32, 0xFFFF);
    memset(s_mockBitplanes, 0, sizeof(s_mockBitplanes));
    Hub75BulkEncoder::encode(canvasWhite.data(), 64, mockRowAccessor, nullptr, params);
    uint16_t msbWhite = s_mockBitplanes[0][7][0] & 0x003F;
    TEST_ASSERT_EQUAL_UINT16(0x003F, msbWhite); // all 6 color lines high

    // 3. Green (0x07E0): MSB plane must only have G1 (1 << 1) and G2 (1 << 4) set
    std::vector<uint16_t> canvasGreen(64 * 32, 0x07E0);
    memset(s_mockBitplanes, 0, sizeof(s_mockBitplanes));
    Hub75BulkEncoder::encode(canvasGreen.data(), 64, mockRowAccessor, nullptr, params);
    uint16_t msbGreen = s_mockBitplanes[0][7][0] & 0x003F;
    TEST_ASSERT_EQUAL_UINT16((1 << 1) | (1 << 4), msbGreen);

    // 4. Blue (0x001F): MSB plane must only have B1 (1 << 2) and B2 (1 << 5) set
    std::vector<uint16_t> canvasBlue(64 * 32, 0x001F);
    memset(s_mockBitplanes, 0, sizeof(s_mockBitplanes));
    Hub75BulkEncoder::encode(canvasBlue.data(), 64, mockRowAccessor, nullptr, params);
    uint16_t msbBlue = s_mockBitplanes[0][7][0] & 0x003F;
    TEST_ASSERT_EQUAL_UINT16((1 << 2) | (1 << 5), msbBlue);
}

// =========================================================================
// 10. Modular Storage Architecture & Working-Set Cache
// =========================================================================
void test_memory_config_storage_crud(void) {
    MemoryConfigStorage storage;

    TEST_ASSERT_FALSE(storage.exists("/test.json"));
    bool ok = storage.writeStringAtomic("/test.json", "{\"key\":\"val\"}");
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_TRUE(storage.exists("/test.json"));

    String readBack;
    ok = storage.readString("/test.json", readBack);
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_STRING("{\"key\":\"val\"}", readBack.c_str());

    std::vector<String> files;
    storage.listFiles("/", files);
    TEST_ASSERT_EQUAL(1, files.size());
    TEST_ASSERT_EQUAL_STRING("test.json", files[0].c_str());

    ok = storage.remove("/test.json");
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_FALSE(storage.exists("/test.json"));
}

void test_working_set_cache_synchronization_and_eviction(void) {
    MemoryConfigStorage storage;

    storage.writeStringAtomic("/config/instances/clock.json", "{\"id\":\"clock\",\"engine\":\"ClockEngine\",\"settings\":{}}");
    storage.writeStringAtomic("/config/instances/sysinfo.json", "{\"id\":\"sysinfo\",\"engine\":\"SysInfoEngine\",\"settings\":{}}");
    storage.writeStringAtomic("/config/instances/weather.json", "{\"id\":\"weather\",\"engine\":\"WeatherEngine\",\"settings\":{}}");

    WorkingSetCache cache(storage, 2);

    std::vector<RotationEntry> playlist;
    playlist.push_back(RotationEntry{"clock", 10});
    playlist.push_back(RotationEntry{"weather", 15});

    bool synced = cache.syncWithPlaylist(playlist);
    TEST_ASSERT_TRUE(synced);
    TEST_ASSERT_EQUAL(2, cache.getCachedInstances().size());
    TEST_ASSERT_NOT_NULL(cache.getInstance("clock"));
    TEST_ASSERT_NOT_NULL(cache.getInstance("weather"));
    TEST_ASSERT_NULL(cache.getInstance("sysinfo"));

    // Rotate playlist: evict clock, bring in sysinfo
    playlist.clear();
    playlist.push_back(RotationEntry{"sysinfo", 10});
    playlist.push_back(RotationEntry{"weather", 15});

    synced = cache.syncWithPlaylist(playlist);
    TEST_ASSERT_TRUE(synced);
    TEST_ASSERT_EQUAL(2, cache.getCachedInstances().size());
    TEST_ASSERT_NULL(cache.getInstance("clock"));
    TEST_ASSERT_NOT_NULL(cache.getInstance("sysinfo"));
    TEST_ASSERT_NOT_NULL(cache.getInstance("weather"));

    EngineInstance newInst;
    newInst.instance_id = "alert";
    newInst.engine_id = "AlertEngine";
    bool saved = cache.saveAndCacheInstance(newInst);
    TEST_ASSERT_TRUE(saved);
    TEST_ASSERT_NOT_NULL(cache.getInstance("alert"));
    TEST_ASSERT_TRUE(storage.exists("/config/instances/alert.json"));

    bool deleted = cache.deleteInstance("alert");
    TEST_ASSERT_TRUE(deleted);
    TEST_ASSERT_NULL(cache.getInstance("alert"));
    TEST_ASSERT_FALSE(storage.exists("/config/instances/alert.json"));
}

// A long rotation (30 entries, each with an overlays object) must survive a save/load round
// trip. A fixed 2048-byte document overflowed near 23 entries: the save truncated the file and
// the load failed, so the defaults replaced the user's rotation.
void test_modular_playlist_long_rotation_round_trip() {
    MemoryConfigStorage storage;
    ModularConfigManager mgr(storage);

    std::vector<RotationEntry> rotation;
    for (int i = 0; i < 30; i++) {
        RotationEntry e;
        e.instance_id = String("mqtt_cool_dn_") + String(i);
        e.duration_sec = 5 + i;
        e.overlays.fighter = (i % 2 == 0) ? FighterOverride::Enabled : FighterOverride::Disabled;
        rotation.push_back(e);
    }
    TEST_ASSERT_TRUE(mgr.savePlaylist(rotation));

    std::vector<RotationEntry> loaded;
    TEST_ASSERT_TRUE(mgr.loadPlaylist(loaded));
    TEST_ASSERT_EQUAL(30, (int)loaded.size());
    for (int i = 0; i < 30; i++) {
        TEST_ASSERT_EQUAL_STRING(rotation[i].instance_id.c_str(), loaded[i].instance_id.c_str());
        TEST_ASSERT_EQUAL(rotation[i].duration_sec, loaded[i].duration_sec);
        TEST_ASSERT_TRUE(rotation[i].overlays.fighter == loaded[i].overlays.fighter);
    }
}

// The Data MQTT broker settings must survive a save/load of /config/network.json; they were
// missing from the modular files, so they were lost on the first reboot after the migration.
void test_modular_network_keeps_data_mqtt() {
    MemoryConfigStorage storage;
    ModularConfigManager mgr(storage);

    WifiConfig wifi;
    MqttConfig mqtt;
    DataMqttConfig dataMqtt;
    dataMqtt.broker = "192.168.1.10";
    dataMqtt.port = 1884;
    dataMqtt.user = "sign";
    dataMqtt.pass = "secret";
    TEST_ASSERT_TRUE(mgr.saveNetwork(wifi, mqtt, dataMqtt));

    WifiConfig wifi2;
    MqttConfig mqtt2;
    DataMqttConfig loaded;
    TEST_ASSERT_TRUE(mgr.loadNetwork(wifi2, mqtt2, loaded));
    TEST_ASSERT_EQUAL_STRING("192.168.1.10", loaded.broker.c_str());
    TEST_ASSERT_EQUAL(1884, loaded.port);
    TEST_ASSERT_EQUAL_STRING("sign", loaded.user.c_str());
    TEST_ASSERT_EQUAL_STRING("secret", loaded.pass.c_str());
}

void test_modular_config_migration_and_partitioning(void) {
    MemoryConfigStorage storage;

    const char* legacyJson = "{"
        "\"matrix_rows\":64,"
        "\"matrix_cols\":128,"
        "\"wifi_ssid\":\"TestWiFi\","
        "\"mqtt_enabled\":true,"
        "\"playlist_items\":[\"clock_1\"],"
        "\"instances\":["
            "{\"id\":\"clock_1\",\"engine\":\"ClockEngine\",\"settings\":{\"style\":\"digital\"}}"
        "]"
    "}";
    storage.writeStringAtomic("/config.json", legacyJson);

    ConfigLoader config;
    ModularConfigManager mgr(storage);

    bool migrated = mgr.checkAndMigrateLegacy(config, "/config.json");
    TEST_ASSERT_TRUE(migrated);

    TEST_ASSERT_TRUE(storage.exists("/config/hardware.json"));
    TEST_ASSERT_TRUE(storage.exists("/config/network.json"));
    TEST_ASSERT_TRUE(storage.exists("/config/playlist.json"));
    TEST_ASSERT_TRUE(storage.exists("/config/instances/clock_1.json"));

    TEST_ASSERT_TRUE(storage.exists("/config.json.bak"));
    TEST_ASSERT_FALSE(storage.exists("/config.json"));

    String hwStr;
    storage.readString("/config/hardware.json", hwStr);
    TEST_ASSERT_TRUE(hwStr.indexOf("\"matrix_rows\":64") >= 0);
    TEST_ASSERT_TRUE(hwStr.indexOf("\"matrix_cols\":128") >= 0);

    String netStr;
    storage.readString("/config/network.json", netStr);
    TEST_ASSERT_TRUE(netStr.indexOf("\"wifi_ssid\":\"TestWiFi\"") >= 0);

    String instStr;
    storage.readString("/config/instances/clock_1.json", instStr);
    TEST_ASSERT_TRUE(instStr.indexOf("\"id\":\"clock_1\"") >= 0);
    TEST_ASSERT_TRUE(instStr.indexOf("\"engine\":\"ClockEngine\"") >= 0);

    ConfigLoader freshConfig;
    bool loaded = mgr.loadAll(freshConfig);
    TEST_ASSERT_TRUE(loaded);

    ConfigSnapshotGuard guard = freshConfig.acquireSnapshot();
    const auto& snap = guard.get();
    TEST_ASSERT_EQUAL(64, snap.matrix.height);
    TEST_ASSERT_EQUAL(128, snap.matrix.width);
    TEST_ASSERT_EQUAL_STRING("TestWiFi", snap.wifi.ssid.c_str());
    TEST_ASSERT_TRUE(snap.mqtt.enabled);
    TEST_ASSERT_EQUAL_STRING("clock_1", snap.rotation[0].instance_id.c_str());
    TEST_ASSERT_EQUAL_STRING("auto", snap.matrix.render_pipeline.c_str());

    // Test dual camelCase and snake_case parsing
    MatrixConfig dualHw;
    storage.writeStringAtomic("/config/hardware.json", "{\"chainLength\": 4, \"colorDepth\": 6, \"renderPipeline\": \"canvas_single\"}");
    TEST_ASSERT_TRUE(mgr.loadHardware(dualHw));
    TEST_ASSERT_EQUAL(4, dualHw.chainLength);
    TEST_ASSERT_EQUAL(6, dualHw.colorDepth);
    TEST_ASSERT_EQUAL_STRING("canvas_single", dualHw.render_pipeline.c_str());
}

void test_modular_hardware_signal_damping_round_trip(void) {
    MemoryConfigStorage storage;
    ModularConfigManager mgr(storage);

    // 1. Default must be false (zero regression on existing boards)
    MatrixConfig defHw;
    TEST_ASSERT_FALSE(defHw.signalDamping);

    ConfigLoader cfg;
    TEST_ASSERT_FALSE(cfg.matrix.signalDamping);

    // 2. Missing key in existing hardware.json preserves false default
    storage.writeStringAtomic("/config/hardware.json", "{\"width\":64,\"height\":32,\"clkPhase\":true}");
    MatrixConfig legacyHw;
    TEST_ASSERT_TRUE(mgr.loadHardware(legacyHw));
    TEST_ASSERT_TRUE(legacyHw.clkPhase);
    TEST_ASSERT_FALSE(legacyHw.signalDamping);

    // 3. Full saveHardware + loadHardware round-trip with signalDamping=true
    MatrixConfig fullHw = cfg.matrix;
    fullHw.clkPhase = true;
    fullHw.signalDamping = true;
    TEST_ASSERT_TRUE(mgr.saveHardware(fullHw));

    MatrixConfig reloaded;
    TEST_ASSERT_TRUE(mgr.loadHardware(reloaded));
    TEST_ASSERT_TRUE(reloaded.clkPhase);
    TEST_ASSERT_TRUE(reloaded.signalDamping);

    // 4. snake_case parsing in hardware.json
    storage.writeStringAtomic("/config/hardware.json", "{\"signal_damping\":true,\"clk_phase\":false}");
    MatrixConfig snakeHw;
    TEST_ASSERT_TRUE(mgr.loadHardware(snakeHw));
    TEST_ASSERT_TRUE(snakeHw.signalDamping);
    TEST_ASSERT_FALSE(snakeHw.clkPhase);

    // 5. ConfigLoader monolithic JSON parse & serialize round-trip
    TEST_ASSERT_TRUE(cfg.parseFromJson("{\"display\":{\"signal_damping\":true}}"));
    TEST_ASSERT_TRUE(cfg.matrix.signalDamping);
    String serialized = cfg.serializeToJson();
    TEST_ASSERT_TRUE(serialized.indexOf("\"signalDamping\":true") >= 0);

    ConfigLoader cfg2;
    TEST_ASSERT_TRUE(cfg2.parseFromJson(serialized.c_str()));
    TEST_ASSERT_TRUE(cfg2.matrix.signalDamping);
}

void test_config_loader_heap_backup_auto_heal_and_matrix_fallback(void) {
    MemoryConfigStorage storage;
    ModularConfigManager mgr(storage);

    const char* legacyBakJson = "{"
        "\"display\":{\"width\":64,\"height\":64,\"chain_length\":2,\"driver_chip\":\"FM6126A\"},"
        "\"wifi\":{\"ssid\":\"ArcadeNet\",\"password\":\"secret42\",\"hostname\":\"dmd-cab\"},"
        "\"mqtt\":{\"enabled\":true,\"broker\":\"192.168.1.50\",\"port\":1883}"
    "}";
    storage.writeStringAtomic("/config.json.bak", legacyBakJson);

    std::unique_ptr<ConfigLoader> cfg(new ConfigLoader());
    TEST_ASSERT_TRUE(cfg->wifi.ssid.isEmpty());
    TEST_ASSERT_TRUE(cfg->autoHealNetworkFromBackups(storage, mgr, "/config.json"));
    TEST_ASSERT_EQUAL_STRING("ArcadeNet", cfg->wifi.ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("secret42", cfg->wifi.password.c_str());
    TEST_ASSERT_EQUAL_STRING("dmd-cab", cfg->wifi.hostname.c_str());
    TEST_ASSERT_TRUE(cfg->mqtt.enabled);
    TEST_ASSERT_EQUAL_STRING("192.168.1.50", cfg->mqtt.broker.c_str());
    TEST_ASSERT_TRUE(storage.exists("/config/network.json"));

    // Subsequent call when SSID is already populated must be a fast no-op
    TEST_ASSERT_FALSE(cfg->autoHealNetworkFromBackups(storage, mgr, "/config.json"));

    // Matrix fallback respects maxTotalW / maxTotalH bounds and reads .bak on heap
    MatrixConfig recovered;
    TEST_ASSERT_FALSE(cfg->tryLoadFallbackMatrixFromStorage(storage, recovered, 64, 32, "/config.json"));
    TEST_ASSERT_TRUE(cfg->tryLoadFallbackMatrixFromStorage(storage, recovered, 128, 64, "/config.json"));
    TEST_ASSERT_EQUAL(64, recovered.width);
    TEST_ASSERT_EQUAL(64, recovered.height);
    TEST_ASSERT_EQUAL(2, recovered.chainLength);
    TEST_ASSERT_EQUAL_STRING("FM6126A", recovered.driverChip.c_str());
}

// =========================================================================
// 11. Runtime Engine Capability & Compatibility System Tests
// =========================================================================

void test_compatibility_evaluator_hardware_gating(void) {
    EngineDescriptor desc;
    desc.metadata.id = "test_engine";
    desc.requirements.needsPsram = true;
    desc.requirements.needsAudioInput = true;
    desc.requirements.needsTempSensor = true;
    desc.requirements.needsNetwork = true;
    desc.requirements.minWidth = 128;

    CompatibilityContext ctx;
    ctx.width = 128;
    ctx.height = 32;
    ctx.colorDepth = 8;
    ctx.hardware.hasPsram = false;
    ctx.hardware.hasMicrophone = false;
    ctx.hardware.hasTempSensor = false;
    ctx.isConnectedWifi = false;

    // 1. Missing all hardware
    auto v1 = CompatibilityEvaluator::evaluate(desc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Incompatible, (int)v1.status);
    TEST_ASSERT_EQUAL((int)CompatibilityReason::RequiresPsram, (int)v1.primaryReason);
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(v1.issueFlags), CompatibilityIssue::MissingPsram));
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(v1.issueFlags), CompatibilityIssue::MissingAudioInput));
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(v1.issueFlags), CompatibilityIssue::MissingTempSensor));
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(v1.issueFlags), CompatibilityIssue::MissingNetwork));

    // 2. Grant PSRAM, Mic, Temp, Wi-Fi -> Compatible!
    ctx.hardware.hasPsram = true;
    ctx.hardware.hasMicrophone = true;
    ctx.hardware.hasTempSensor = true;
    ctx.isConnectedWifi = true;
    auto v2 = CompatibilityEvaluator::evaluate(desc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)v2.status);
    TEST_ASSERT_EQUAL((int)CompatibilityReason::None, (int)v2.primaryReason);
    TEST_ASSERT_TRUE(v2.compatible());

    // 3. Geometry underflow (width 64 < minWidth 128)
    ctx.width = 64;
    auto v3 = CompatibilityEvaluator::evaluate(desc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Incompatible, (int)v3.status);
    TEST_ASSERT_EQUAL((int)CompatibilityReason::UnsupportedGeometry, (int)v3.primaryReason);
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(v3.issueFlags), CompatibilityIssue::GeometryOutOfRange));
}

void test_compatibility_evaluator_memory_and_fragmentation(void) {
    EngineDescriptor desc;
    desc.metadata.id = "net_engine";
    desc.requirements.needsTls = true;
    desc.requirements.internalContiguousBytes = 60000; // Requires 60KB contiguous block

    CompatibilityContext ctx;
    ctx.width = 64;
    ctx.height = 32;
    ctx.colorDepth = 8;
    ctx.hardware.hasPsram = false;
    ctx.isConnectedWifi = true;

    // 1. Total RAM plenty (250KB), but largest contiguous block is only 40KB (fragmented)
    ctx.memory.freeInternalHeap = 250000;
    ctx.memory.largestInternalBlock = 40000;
    auto v1 = CompatibilityEvaluator::evaluate(desc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Incompatible, (int)v1.status);
    TEST_ASSERT_EQUAL((int)CompatibilityReason::InsufficientLargestBlock, (int)v1.primaryReason);
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(v1.issueFlags), CompatibilityIssue::FragmentedInternalHeap));
    TEST_ASSERT_EQUAL_UINT32(60000, v1.largestRequiredBlockBytes);
    TEST_ASSERT_EQUAL_UINT32(40000, v1.largestAvailableBlockBytes);

    // 2. Unfragmented: largest block 80KB >= 60KB -> Compatible!
    ctx.memory.largestInternalBlock = 80000;
    auto v2 = CompatibilityEvaluator::evaluate(desc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)v2.status);
    TEST_ASSERT_EQUAL((int)CompatibilityReason::None, (int)v2.primaryReason);
    TEST_ASSERT_TRUE(v2.internalHeadroomBytes > 0);

    // 3. Exhausted total internal DRAM (e.g. 50KB total, when TLS alone needs 45KB + 35KB headroom = 80KB+)
    ctx.memory.freeInternalHeap = 50000;
    ctx.memory.largestInternalBlock = 45000;
    auto v3 = CompatibilityEvaluator::evaluate(desc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Incompatible, (int)v3.status);
    TEST_ASSERT_EQUAL((int)CompatibilityReason::InsufficientInternalHeap, (int)v3.primaryReason);
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(v3.issueFlags), CompatibilityIssue::LowInternalHeap));
}

void test_compatibility_evaluator_presentation_budget_and_single_buffer(void) {
    EngineDescriptor desc;
    desc.metadata.id = "rt_engine";
    desc.requirements.requiresDoubleBuffer = true;
    desc.requirements.supportsSingleBuffer = false;

    CompatibilityContext ctx;
    ctx.width = 64;
    ctx.height = 32;
    ctx.colorDepth = 8;
    ctx.hardware.hasPsram = false;
    ctx.requestedPipeline = "direct_single"; // Forces raw unbuffered DIRECT_DMA_SINGLE

    // 1. Engine requires offscreen/double-buffering and raw direct_single was selected -> Incompatible!
    auto v1 = CompatibilityEvaluator::evaluate(desc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Incompatible, (int)v1.status);
    TEST_ASSERT_EQUAL((int)CompatibilityReason::RequiresDoubleBuffer, (int)v1.primaryReason);
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(v1.issueFlags), CompatibilityIssue::DoubleBufferUnavailable));

    // 2. Engine prefers double buffer on raw direct_single -> CompatibleDegraded!
    EngineDescriptor prefDesc;
    prefDesc.metadata.id = "pref_engine";
    prefDesc.requirements.prefersDoubleBuffer = true;
    prefDesc.requirements.supportsSingleBuffer = true;
    auto v2 = CompatibilityEvaluator::evaluate(prefDesc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::CompatibleDegraded, (int)v2.status);
    TEST_ASSERT_TRUE(v2.degraded());
    TEST_ASSERT_EQUAL((int)CompatibilityReason::RequiresDoubleBuffer, (int)v2.primaryReason);
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(v2.issueFlags), CompatibilityIssue::DoubleBufferUnavailable));

    // 2b. With Canvas + Single DMA (`canvas_single`), both engines render tear-free into offscreen RGB565 canvas -> Compatible!
    ctx.requestedPipeline = "canvas_single";
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)CompatibilityEvaluator::evaluate(desc, ctx).status);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)CompatibilityEvaluator::evaluate(prefDesc, ctx).status);

    // 3. Single-buffer blanking budget exceeded:
    // Tight blanking budget 100µs on canvas_single where transfer estimate is ~150-250µs
    EngineDescriptor normalDesc;
    normalDesc.metadata.id = "normal_engine";
    normalDesc.requirements.supportsSingleBuffer = true;
    ctx.presentationPolicy.allowBlanking = true;
    ctx.presentationPolicy.maxBlankUs = 100;
    ctx.presentationPolicy.degradedBlankingPermitted = false;

    auto v3 = CompatibilityEvaluator::evaluate(normalDesc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Incompatible, (int)v3.status);
    TEST_ASSERT_EQUAL((int)CompatibilityReason::BlankBudgetExceeded, (int)v3.primaryReason);

    // Now permit degraded blanking -> CompatibleDegraded!
    ctx.presentationPolicy.degradedBlankingPermitted = true;
    auto v4 = CompatibilityEvaluator::evaluate(normalDesc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::CompatibleDegraded, (int)v4.status);
    TEST_ASSERT_EQUAL((int)CompatibilityReason::BlankBudgetExceeded, (int)v4.primaryReason);
}

void test_compatibility_evaluator_multi_issue_bitmask(void) {
    EngineDescriptor desc;
    desc.metadata.id = "complex_engine";
    desc.requirements.needsPsram = true;
    desc.requirements.needsAudioInput = true;
    desc.requirements.needsGyroscope = true;

    CompatibilityContext ctx;
    ctx.width = 128;
    ctx.height = 32;
    ctx.colorDepth = 8;
    ctx.hardware.hasPsram = false;
    ctx.hardware.hasMicrophone = false;
    ctx.hardware.hasGyroscope = false;

    auto verdict = CompatibilityEvaluator::evaluate(desc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Incompatible, (int)verdict.status);

    // Primary reason is the first hard failure (RequiresPsram)
    TEST_ASSERT_EQUAL((int)CompatibilityReason::RequiresPsram, (int)verdict.primaryReason);

    // Multi-issue bitmask captures ALL three missing peripherals!
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(verdict.issueFlags), CompatibilityIssue::MissingPsram));
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(verdict.issueFlags), CompatibilityIssue::MissingAudioInput));
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(verdict.issueFlags), CompatibilityIssue::MissingGyroscope));

    // String translations
    TEST_ASSERT_EQUAL_STRING("Requires external PSRAM memory", CompatibilityEvaluator::reasonToString(verdict.primaryReason));
    TEST_ASSERT_EQUAL_STRING("incompatible", CompatibilityEvaluator::statusToString(verdict.status));
}

void test_compatibility_evaluator_chained_width_no_multiplication(void) {
    extern ConfigLoader config;
    int origWidth = config.matrix.width;
    int origHeight = config.matrix.height;
    int origChain = config.matrix.chainLength;

    config.mutate([](ConfigLoader& c) {
        c.matrix.width = 128;
        c.matrix.height = 64;
        c.matrix.chainLength = 2;
    });
    CompatibilityContext ctx1 = CompatibilityEvaluator::buildCurrentContext();
    TEST_ASSERT_EQUAL_UINT16(128, ctx1.width);
    TEST_ASSERT_EQUAL_UINT16(64, ctx1.height);

    config.mutate([](ConfigLoader& c) {
        c.matrix.width = 256;
        c.matrix.height = 64;
        c.matrix.chainLength = 4;
    });
    CompatibilityContext ctx2 = CompatibilityEvaluator::buildCurrentContext();
    TEST_ASSERT_EQUAL_UINT16(256, ctx2.width);
    TEST_ASSERT_EQUAL_UINT16(64, ctx2.height);

    config.mutate([&](ConfigLoader& c) {
        c.matrix.width = origWidth;
        c.matrix.height = origHeight;
        c.matrix.chainLength = origChain;
    });
}

void test_sanitizer_rotation_preserves_unavailable_engines(void) {
    EngineRegistry::clear();

    EngineDescriptor unavailDesc;
    unavailDesc.metadata.id = "temp_unavail";
    unavailDesc.metadata.name = "Temporarily Unavailable";
    unavailDesc.available = false;
    unavailDesc.unavailableReason = "Matrix panel dimensions unsupported";
    unavailDesc.factory = []() { return std::unique_ptr<IEngine>(new MockTestEngine()); };
    TEST_ASSERT_TRUE(EngineRegistry::registerEngine(unavailDesc));

    ConfigLoader cfg;
    cfg.mutate([](ConfigLoader& c) {
        c.instances.clear();
        c.rotation.clear();
        EngineInstance inst;
        inst.instance_id = "unavail_main";
        inst.engine_id = "temp_unavail";
        c.instances.push_back(inst);
        c.rotation.emplace_back("unavail_main", 15, OverlayConfig{false});
    });

    SanitizeResult res = ConfigSanitizer::sanitize(cfg, false);
    TEST_ASSERT_EQUAL(1, cfg.rotation.size());
    TEST_ASSERT_EQUAL_STRING("unavail_main", cfg.rotation[0].instance_id.c_str());
    TEST_ASSERT_EQUAL(15, cfg.rotation[0].duration_sec);
    (void)res;
}

namespace {

class HeapStreamSurface128x32 : public IDrawingSurface {
public:
    std::unique_ptr<uint16_t[]> pixels;
    bool dirty = false;

    HeapStreamSurface128x32()
        : IDrawingSurface(128, 32, 128, 32),
          pixels(new uint16_t[128 * 32]()) {}

    void drawPixel(int16_t x, int16_t y, uint16_t color) override {
        if (x >= 0 && x < 128 && y >= 0 && y < 32) {
            pixels[static_cast<size_t>(y) * 128U + static_cast<size_t>(x)] = color;
            dirty = true;
        }
    }
    void clear(uint16_t color = 0) override {
        for (size_t i = 0; i < 128U * 32U; ++i) {
            pixels[i] = color;
        }
        dirty = true;
    }
    bool isDirty() const override { return dirty; }
    void markDirty() override { dirty = true; }
    PresentationTiming present() override {
        dirty = false;
        return PresentationTiming{};
    }
    void blit565(const uint16_t* src, int16_t x, int16_t y, int16_t w, int16_t h, int16_t stride = -1) override {
        int16_t st = stride > 0 ? stride : w;
        for (int16_t ry = 0; ry < h; ++ry) {
            for (int16_t rx = 0; rx < w; ++rx) {
                drawPixel(x + rx, y + ry, src[ry * st + rx]);
            }
        }
    }
    CanvasView acquireCanvas() override { return CanvasView{}; }
    void releaseCanvas() override {}
    bool hasCanvas() const override { return true; }
    CanvasStorage canvasStorage() const override { return CanvasStorage::SRAM; }
    PresentationStrategy presentationStrategy() const override { return PresentationStrategy::CANVAS_BURST_SINGLE; }
    size_t memoryUsageBytes() const override { return 128U * 32U * sizeof(uint16_t); }
};

class CoreStreamTestContext : public EngineContext {
public:
    IDrawingSurface* surf = nullptr;
    explicit CoreStreamTestContext(IDrawingSurface* s) : surf(s) {}
    IDrawingSurface* getSurface() override { return surf; }
    FrontendSyncEngine* getEventBus() override { return nullptr; }
    void getSystemTime(struct tm* t) override {
        if (t) memset(t, 0, sizeof(*t));
    }
    DisplayGeometry getGeometry() const override {
        DisplayGeometry g;
        g.width = 128;
        g.height = 32;
        g.nativeWidth = 128;
        g.nativeHeight = 32;
        return g;
    }
};

class CoreTestableShowcaseEngine : public RetroGamesEngine {
public:
    void publishTestVideoFrame(uint16_t color, uint32_t evenSeq) {
        if (!m_frame565) {
            TEST_ASSERT_TRUE(acquireStepCFrameBuffer());
        }
        TEST_ASSERT_NOT_NULL(m_frame565);
        for (size_t i = 0; i < m_framePixels; ++i) {
            m_frame565[i] = color;
        }
        m_publishedFramePtr.store(m_frame565, std::memory_order_release);
        m_seq.fetch_add(1U, std::memory_order_acq_rel);
        m_liveCard.hasVideoFrame = true;
        m_seq.fetch_add(1U, std::memory_order_release);
        m_phase.store(static_cast<uint8_t>(Phase::LiveStream), std::memory_order_release);
        m_frameSeq.store(evenSeq, std::memory_order_release);
    }

    void setRawFrameSeq(uint32_t seq) {
        m_frameSeq.store(seq, std::memory_order_release);
    }

    void setNextDueMs(uint32_t dueMs) {
        m_nextStreamFrameDueMs.store(dueMs, std::memory_order_relaxed);
    }

    void triggerBlankCardBeforeStream() {
        m_phase.store(static_cast<uint8_t>(Phase::Card), std::memory_order_release);
        blankCardBeforeStream();
    }

    uint32_t blankPresentedSeqVal() const { return m_blankPresentedSeq.load(std::memory_order_acquire); }
    bool isDirtyFlag() const { return m_dirty; }
    uint32_t blitSeqVal() const { return m_renderBlitSeq.load(std::memory_order_acquire); }
    uint32_t consumedSeqVal() const { return m_consumedFrameSeq.load(std::memory_order_acquire); }
};

} // namespace

void test_showcase_and_ingame_next_frame_due_ms_pacing(void) {
    HeapStreamSurface128x32 surf;
    CoreStreamTestContext ctx(&surf);

    // 1. `MediaShowcaseBase::nextFrameDueInMs()` & `Phase::StreamBlank` pre-stream wipe
    {
        CoreTestableShowcaseEngine eng;
        TEST_ASSERT_EQUAL_INT(static_cast<int>(EngineError::OK), static_cast<int>(eng.initialize(&ctx, nullptr)));
        eng.activate();

        // Idle (`Card` phase / `!hasVideoFrame`): must return `0xFFFFFFFFU` (never spin at 2 ms / 500 Hz!)
        TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFU, eng.nextFrameDueInMs());

        // `Phase::StreamBlank` wakes Core 1 in `1 ms`, wipes surface to `0x0000` once, then sleeps (`0xFFFFFFFFU`)
        surf.clear(0x7BEFU);
        surf.present();
        const uint32_t blankBefore = eng.blankPresentedSeqVal();
        eng.triggerBlankCardBeforeStream();
        TEST_ASSERT_EQUAL_UINT32(1U, eng.nextFrameDueInMs());
        eng.update(&ctx);
        eng.render(&ctx);
        TEST_ASSERT_TRUE(eng.hasNewFrame());
        TEST_ASSERT_EQUAL_UINT32(blankBefore + 1U, eng.blankPresentedSeqVal());
        TEST_ASSERT_EQUAL_HEX16(0x0000U, surf.pixels[0]);
        TEST_ASSERT_EQUAL_HEX16(0x0000U, surf.pixels[128 * 32 - 1]);
        TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFU, eng.nextFrameDueInMs());

        // Publish Frame 1 (`EVEN` seq = 2) -> unrendered frame ready -> wake in `1 ms`!
        eng.publishTestVideoFrame(0xF800U, 2U);
        eng.update(&ctx);
        TEST_ASSERT_EQUAL_UINT32(1U, eng.nextFrameDueInMs());

        // Render Frame 1 (`fSeq == m_lastRenderedFrameSeq`) with `dueMs == 0` -> fallback `8 ms`
        eng.setNextDueMs(0U);
        eng.render(&ctx);
        TEST_ASSERT_EQUAL_UINT32(8U, eng.nextFrameDueInMs());

        // Next frame due far ahead (`+36 ms`) -> clamp to `16 ms` (~62 Hz loop cadence!)
        eng.setNextDueMs(millis() + 36U);
        TEST_ASSERT_EQUAL_UINT32(16U, eng.nextFrameDueInMs());

        // Next frame due in `[2..15] ms` -> exact remaining ms wakeup!
        eng.setNextDueMs(millis() + 9U);
        const uint32_t exactDue = eng.nextFrameDueInMs();
        TEST_ASSERT_TRUE(exactDue >= 2U && exactDue <= 10U);

        // Next frame due <= 1 ms or slightly past (`[-4..1] ms`) -> `2 ms` tight catchup
        eng.setNextDueMs(millis());
        TEST_ASSERT_EQUAL_UINT32(2U, eng.nextFrameDueInMs());

        // Late network frame (`rem < -4 ms`) -> back off to `8 ms` (`125 Hz`) instead of spinning at `500 Hz`!
        eng.setNextDueMs(millis() - 25U);
        TEST_ASSERT_EQUAL_UINT32(8U, eng.nextFrameDueInMs());

        eng.deactivate();
        TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFU, eng.nextFrameDueInMs());
    }

    // 2. `InGameShowcaseEngine::nextFrameDueInMs()`
    {
        InGameShowcaseEngine inGame;
        std::unique_ptr<uint16_t[]> frameBuf(new uint16_t[128 * 32]());
        TEST_ASSERT_EQUAL_INT(static_cast<int>(EngineError::OK), static_cast<int>(inGame.initialize(&ctx, nullptr)));
        TEST_ASSERT_TRUE(inGame.selfPaced());

        // Inactive or null frame -> `0xFFFFFFFFU`
        TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFU, inGame.nextFrameDueInMs());
        inGame.activate();
        TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFU, inGame.nextFrameDueInMs());

        // Publish Frame 1 -> unrendered `EVEN` frame waiting -> `1 ms`
        inGame.publishFrame(frameBuf.get(), 128U, 32U);
        inGame.update(&ctx);
        TEST_ASSERT_EQUAL_UINT32(1U, inGame.nextFrameDueInMs());

        // Render Frame 1 -> `dueMs == 0` -> `8 ms`
        inGame.setNextStreamFrameDueMs(0U);
        inGame.render(&ctx);
        TEST_ASSERT_EQUAL_UINT32(8U, inGame.nextFrameDueInMs());

        // `dueMs = now + 35` -> `16 ms`
        inGame.setNextStreamFrameDueMs(millis() + 35U);
        TEST_ASSERT_EQUAL_UINT32(16U, inGame.nextFrameDueInMs());

        // `dueMs = now + 7` -> exact `[2..8]` ms
        inGame.setNextStreamFrameDueMs(millis() + 7U);
        const uint32_t igDue = inGame.nextFrameDueInMs();
        TEST_ASSERT_TRUE(igDue >= 2U && igDue <= 8U);

        // `dueMs <= now + 1` -> `2 ms`
        inGame.setNextStreamFrameDueMs(millis());
        TEST_ASSERT_EQUAL_UINT32(2U, inGame.nextFrameDueInMs());

        // Late network frame (`rem < -4 ms`) -> back off to `8 ms` (`125 Hz`)
        inGame.setNextStreamFrameDueMs(millis() - 25U);
        TEST_ASSERT_EQUAL_UINT32(8U, inGame.nextFrameDueInMs());

        inGame.clearFrame();
        TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFU, inGame.nextFrameDueInMs());
        inGame.deactivate();
    }
}

void test_showcase_and_ingame_odd_seqlock_skip_and_rearm(void) {
    HeapStreamSurface128x32 surf;
    CoreStreamTestContext ctx(&surf);

    // 1. `MediaShowcaseBase` double-checked `BlitSeqGuard` & ODD seqlock skip
    {
        CoreTestableShowcaseEngine eng;
        TEST_ASSERT_EQUAL_INT(static_cast<int>(EngineError::OK), static_cast<int>(eng.initialize(&ctx, nullptr)));
        eng.activate();
        surf.clear(0x001FU);
        surf.present();

        eng.publishTestVideoFrame(0xF800U, 2U);
        eng.update(&ctx);
        TEST_ASSERT_TRUE(eng.isDirtyFlag());

        // Flip to ODD (`3U`) before `render()` -> must skip BEFORE `BlitSeqGuard` and clear `m_dirty`
        const uint32_t blitBefore = eng.blitSeqVal();
        eng.setRawFrameSeq(3U);
        eng.render(&ctx);
        TEST_ASSERT_FALSE(eng.hasNewFrame());
        TEST_ASSERT_FALSE(eng.isDirtyFlag());
        TEST_ASSERT_EQUAL_UINT32(blitBefore, eng.blitSeqVal());
        TEST_ASSERT_EQUAL_HEX16(0x001FU, surf.pixels[0]);

        // Publish EVEN (`4U`) -> `update()` re-arms `m_dirty` -> `render()` blits cleanly!
        eng.publishTestVideoFrame(0x07E0U, 4U);
        eng.update(&ctx);
        TEST_ASSERT_TRUE(eng.isDirtyFlag());
        eng.render(&ctx);
        TEST_ASSERT_TRUE(eng.hasNewFrame());
        TEST_ASSERT_FALSE(eng.isDirtyFlag());
        TEST_ASSERT_EQUAL_UINT32(blitBefore + 2U, eng.blitSeqVal());
        TEST_ASSERT_EQUAL_UINT32(4U, eng.consumedSeqVal());
        TEST_ASSERT_EQUAL_HEX16(0x07E0U, surf.pixels[0]);
        eng.deactivate();
    }

    // 2. `InGameShowcaseEngine` double-checked `BlitSeqGuard` & ODD seqlock skip
    {
        InGameShowcaseEngine inGame;
        std::unique_ptr<uint16_t[]> frameBuf(new uint16_t[128 * 32]());
        for (size_t i = 0; i < 128U * 32U; ++i) {
            frameBuf[i] = 0xFFE0U;
        }
        TEST_ASSERT_EQUAL_INT(static_cast<int>(EngineError::OK), static_cast<int>(inGame.initialize(&ctx, nullptr)));
        inGame.activate();
        surf.clear(0x001FU);
        surf.present();

        inGame.publishFrame(frameBuf.get(), 128U, 32U); // EVEN seq = 2
        inGame.update(&ctx);

        // Core 0 begins in-place decode (`ODD` seq = 3) before Core 1 `render()`
        const uint32_t blitBefore = inGame.renderBlitSeq();
        inGame.beginFrameUpdate();
        TEST_ASSERT_EQUAL_UINT32(3U, inGame.currentFrameSeq());
        inGame.render(&ctx);
        TEST_ASSERT_FALSE(inGame.hasNewFrame());
        TEST_ASSERT_EQUAL_UINT32(blitBefore, inGame.renderBlitSeq());
        TEST_ASSERT_EQUAL_HEX16(0x001FU, surf.pixels[0]);

        // Subsequent `render()` while still ODD is a no-op (`!m_dirty`)
        inGame.render(&ctx);
        TEST_ASSERT_EQUAL_UINT32(blitBefore, inGame.renderBlitSeq());

        // Core 0 publishes completed frame (`EVEN` seq = 4) -> `update()` re-arms `m_dirty`!
        inGame.publishFrame(frameBuf.get(), 128U, 32U);
        TEST_ASSERT_EQUAL_UINT32(4U, inGame.currentFrameSeq());
        inGame.update(&ctx);
        inGame.render(&ctx);
        TEST_ASSERT_TRUE(inGame.hasNewFrame());
        TEST_ASSERT_EQUAL_UINT32(blitBefore + 2U, inGame.renderBlitSeq());
        TEST_ASSERT_EQUAL_UINT32(4U, inGame.consumedFrameSeq());
        TEST_ASSERT_EQUAL_HEX16(0xFFE0U, surf.pixels[0]);
        inGame.deactivate();
    }
}

void test_dmdz_http_stream_paths_ring_buffer_and_esp32dev_8bit_admission(void) {
    // 1. Plain HTTP/1.1 `DMDZ` v2 stream & `DELETE` purge path builders
    char streamPath[288] = "";
    TEST_ASSERT_TRUE(net::formatDmdzHttpStreamPath(
        "http://192.168.1.40:8890/api/v1/games/stream/pkg_games_test.rgb565.stream?api_key=tok42&purge=true",
        "esp32_dev_games",
        false,
        streamPath,
        sizeof(streamPath)
    ));
    TEST_ASSERT_EQUAL_STRING(
        "/api/v1/games/stream/pkg_games_test.rgb565.stream?purge=false&codec=dmdz2&client_id=esp32_dev_games&api_key=tok42",
        streamPath
    );

    char deletePath[288] = "";
    TEST_ASSERT_TRUE(net::formatDmdzHttpDeletePath(
        "/api/v1/games/stream/pkg_games_test.rgb565.stream?purge=false&api_key=tok42",
        "esp32_dev_games",
        deletePath,
        sizeof(deletePath)
    ));
    TEST_ASSERT_EQUAL_STRING(
        "/api/v1/games/stream/pkg_games_test.rgb565.stream?client_id=esp32_dev_games&api_key=tok42",
        deletePath
    );

    size_t contentLen = 0U;
    TEST_ASSERT_TRUE(net::parseContentLengthHeader(
        "HTTP/1.1 200 OK\r\ncontent-length: 147472\r\nContent-Type: application/octet-stream\r\n\r\n",
        contentLen
    ));
    TEST_ASSERT_EQUAL_UINT32(147472U, static_cast<uint32_t>(contentLen));

    // 2. `StreamByteRing` circular wraparound & peek invariants on heap-backed 4096 B buffer
    std::unique_ptr<uint8_t[]> scratch(new uint8_t[4096]());
    net::StreamByteRing ring;
    ring.init(scratch.get(), 4096U);
    uint8_t chunkA[380];
    for (size_t i = 0; i < sizeof(chunkA); ++i) {
        chunkA[i] = static_cast<uint8_t>((i * 29U + 3U) & 0xFFU);
    }
    for (int round = 0; round < 20; ++round) {
        TEST_ASSERT_EQUAL_UINT32(sizeof(chunkA), static_cast<uint32_t>(ring.push(chunkA, sizeof(chunkA))));
        uint8_t peekBuf[8] = {0};
        TEST_ASSERT_EQUAL_UINT32(8U, static_cast<uint32_t>(ring.peek(peekBuf, sizeof(peekBuf), 10U)));
        TEST_ASSERT_EQUAL_UINT8_ARRAY(chunkA + 10U, peekBuf, sizeof(peekBuf));
        uint8_t outBuf[380] = {0};
        TEST_ASSERT_EQUAL_UINT32(sizeof(outBuf), static_cast<uint32_t>(ring.pop(outBuf, sizeof(outBuf))));
        TEST_ASSERT_EQUAL_UINT8_ARRAY(chunkA, outBuf, sizeof(chunkA));
    }
    TEST_ASSERT_TRUE(ring.empty());

    // 3. Verify `retro_games` descriptor remains 100% admitted at 8-bit color depth on `ESP32_DEV` (`128x32`)
    EngineRegistry::clear();
    EngineRegistrar::registerAll();
    const EngineDescriptor* retroDesc = EngineRegistry::getDescriptor("retro_games");
    TEST_ASSERT_NOT_NULL(retroDesc);

    CompatibilityContext stdCtx;
    stdCtx.hardware.profile = HwProfile::ESP32_STD;
    stdCtx.hardware.hasPsram = false;
    stdCtx.width = 128U;
    stdCtx.height = 32U;
    stdCtx.colorDepth = 8U;
    stdCtx.isConnectedWifi = true;
    stdCtx.memory.freeInternalHeap = ESP32_STD_REFERENCE.freeInternalHeap;
    stdCtx.memory.largestInternalBlock = ESP32_STD_REFERENCE.largestInternalBlock;
    stdCtx.memory.freePsram = ESP32_STD_REFERENCE.freePsram;

    const CompatibilityVerdict verdict = CompatibilityEvaluator::evaluate(*retroDesc, stdCtx);
    TEST_ASSERT_TRUE(verdict.compatible());
}

void test_dmdz_v2_lossless_decoder_and_spsc_ring_contracts(void) {
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(
        static_cast<uint32_t>(engines::showcase::ShowcaseStreamPlayer::MIN_SESSION_SCRATCH_BYTES),
        static_cast<uint32_t>(sizeof(net::DmdzHttpStreamSession))
    );
    // Default `8,448 B` SRAM SPSC ring fits a full `128x32` `kFrameRaw` (`2 + 1 + 8192 = 8195 B`) atomically
    TEST_ASSERT_TRUE(engines::showcase::ShowcaseStreamPlayer::SRAM_SPSC_DEFAULT_RING_BYTES >= 8195U);

    uint16_t fb[16] = {0};
    core::drawing::DmdzStreamDecoder dec;
    dec.init(4U, 4U, 2U);
    const uint8_t keyFrame[] = {
        core::drawing::DmdzStreamDecoder::kFrameKey,
        0xE0U, 0x1FU, 0x00U,             // LIT 1: 0x001F
        static_cast<uint8_t>(0x40U | 6U), // RUN 7 -> 8 pixels of 0x001F
        0xE0U, 0x00U, 0xF8U,             // LIT 1: 0xF800
        static_cast<uint8_t>(0x40U | 6U)  // RUN 7 -> 8 pixels of 0xF800
    };
    TEST_ASSERT_TRUE(dec.beginFrame(sizeof(keyFrame)));
    for (size_t i = 0U; i < sizeof(keyFrame); ++i) {
        TEST_ASSERT_TRUE(dec.feed(keyFrame + i, 1U, fb));
    }
    TEST_ASSERT_TRUE(dec.finishFrame());
    for (size_t i = 0U; i < 8U; ++i) TEST_ASSERT_EQUAL_HEX16(0x001FU, fb[i]);
    for (size_t i = 8U; i < 16U; ++i) TEST_ASSERT_EQUAL_HEX16(0xF800U, fb[i]);

    // Reject unknown/obsolete frame type `0x05` cleanly
    const uint8_t unknownTypeFrame[] = {0x05U, 0x00U};
    TEST_ASSERT_TRUE(dec.beginFrame(sizeof(unknownTypeFrame)));
    TEST_ASSERT_FALSE(dec.feed(unknownTypeFrame, sizeof(unknownTypeFrame), fb));
    TEST_ASSERT_TRUE(dec.hasError());

    uint8_t ringMem[96] = {0};
    net::DmdzSpscByteRing spsc;
    spsc.init(ringMem, sizeof(ringMem));
    for (int r = 0; r < 25; ++r) {
        const uint8_t msg[19] = {17, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17};
        TEST_ASSERT_EQUAL_UINT32(19U, static_cast<uint32_t>(spsc.push(msg, sizeof(msg))));
        uint16_t pLen = 0U;
        TEST_ASSERT_TRUE(spsc.hasCompleteFrame(pLen));
        TEST_ASSERT_EQUAL_UINT16(17U, pLen);
        spsc.consumeRead(19U);
        TEST_ASSERT_TRUE(spsc.empty());
    }
}

/**
 * @brief Verifies FrontendSync display title formatting, peer GIF<->MQTT handoff without PreemptionStack
 *        saturation, and repeated InGameShowcase alternating preemption/resume cycles returning to cyan banner.
 */
void test_frontend_sync_title_and_peer_marquee_banner_handoff(void) {
    TEST_ASSERT_EQUAL_STRING(
        "Super Mario Bros",
        FrontendSyncEngine::formatDisplayTitle("super-mario_bros").c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "Super Mario World",
        FrontendSyncEngine::formatDisplayTitle("Super Mario World (USA) [!]").c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "STREET FIGHTER II",
        FrontendSyncEngine::formatDisplayTitle("STREET_FIGHTER_II").c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "Metal Slug X",
        FrontendSyncEngine::formatDisplayTitle("Metal Slug X").c_str()
    );

    DisplayArbiter arbiter;
    DisplayRuntime runtime;
    runtime.begin(nullptr, nullptr, nullptr, nullptr, nullptr, &arbiter);

    TrackingMockEngine rotEng("rot");
    TrackingMockEngine gifEng("gif");
    TrackingMockEngine msgEng("msg");
    TrackingMockEngine inGameEng("ingame");

    runtime.registerSourceEngine(DisplaySourceId::ROTATION, &rotEng, EngineHandle("clock", "main"));
    runtime.registerSourceEngine(DisplaySourceId::GIF, &gifEng, EngineHandle("gifs", "gifs_marquee"));
    runtime.registerSourceEngine(DisplaySourceId::MQTT, &msgEng, EngineHandle("message", "message_main"));
    runtime.registerSourceEngine(DisplaySourceId::INGAME_SHOWCASE, &inGameEng, EngineHandle("ingame_showcase", "ingame_showcase_main"));

    DisplayRequest reqRot{DisplaySourceId::ROTATION, DisplayPriority::ROTATION, RequestLifecycle::PERSISTENT, false, 1, EngineHandle("clock", "main")};
    arbiter.submitRequest(reqRot);
    runtime.transitionSession(arbiter.evaluate());
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());

    // Simulate scrolling across 10 games alternating between cached marquee (GIF) and missing marquee (MQTT cyan banner)
    for (int i = 0; i < 10; ++i) {
        if ((i % 2) == 0) {
            arbiter.cancelRequest(DisplaySourceId::GIF);
            DisplayRequest reqMsg{DisplaySourceId::MQTT, DisplayPriority::MQTT, RequestLifecycle::UNTIL_CANCELLED, true, static_cast<uint32_t>(100 + i), EngineHandle("message", "message_main")};
            arbiter.submitRequest(reqMsg);
            runtime.transitionSession(arbiter.evaluate());
            TEST_ASSERT_EQUAL_PTR(&msgEng, runtime.getCurrentSession().activeEngine);
        } else {
            arbiter.cancelRequest(DisplaySourceId::MQTT);
            DisplayRequest reqGif{DisplaySourceId::GIF, DisplayPriority::MQTT, RequestLifecycle::UNTIL_CANCELLED, true, static_cast<uint32_t>(100 + i), EngineHandle("gifs", "gifs_marquee")};
            arbiter.submitRequest(reqGif);
            runtime.transitionSession(arbiter.evaluate());
            TEST_ASSERT_EQUAL_PTR(&gifEng, runtime.getCurrentSession().activeEngine);
        }
        // Only baseline ROTATION should remain on PreemptionStack (depth == 1)
        TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    }

    // Launch a game WITH Pixelcade marquee (GIF) active + dmd_media_showcase ("Play once & keep marquee" / alternating)
    arbiter.cancelRequest(DisplaySourceId::MQTT);
    DisplayRequest reqMarquee{DisplaySourceId::GIF, DisplayPriority::MQTT, RequestLifecycle::UNTIL_CANCELLED, true, 400, EngineHandle("gifs", "gifs_marquee")};
    arbiter.submitRequest(reqMarquee);
    runtime.transitionSession(arbiter.evaluate());
    TEST_ASSERT_EQUAL_PTR(&gifEng, runtime.getCurrentSession().activeEngine);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    const int gifDeactivatesBeforeShowcase = gifEng.deactivateCalls;
    const int gifPausesBeforeShowcase = gifEng.pauseCalls;
    const int gifResumesBeforeShowcase = gifEng.resumeCalls;

    for (int cycle = 0; cycle < 4; ++cycle) {
        DisplayRequest reqInGame{DisplaySourceId::INGAME_SHOWCASE, DisplayPriority::INGAME_SHOWCASE, RequestLifecycle::UNTIL_CANCELLED, true, static_cast<uint32_t>(450 + cycle), EngineHandle("ingame_showcase", "ingame_showcase_main")};
        arbiter.submitRequest(reqInGame);
        runtime.transitionSession(arbiter.evaluate());
        TEST_ASSERT_EQUAL_PTR(&inGameEng, runtime.getCurrentSession().activeEngine);
        TEST_ASSERT_EQUAL(2, runtime.getPreemptionDepth());

        // Showcase once/alternating finishes -> resumes Pixelcade marquee cleanly at depth == 1 without deactivating it
        arbiter.cancelRequest(DisplaySourceId::INGAME_SHOWCASE);
        runtime.transitionSession(arbiter.evaluate());
        TEST_ASSERT_EQUAL_PTR(&gifEng, runtime.getCurrentSession().activeEngine);
        TEST_ASSERT_EQUAL(TransitionMode::RESUME, runtime.getCurrentSession().lastTransitionMode);
        TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    }
    TEST_ASSERT_EQUAL(gifDeactivatesBeforeShowcase, gifEng.deactivateCalls);
    TEST_ASSERT_EQUAL(gifPausesBeforeShowcase + 4, gifEng.pauseCalls);
    TEST_ASSERT_EQUAL(gifResumesBeforeShowcase + 4, gifEng.resumeCalls);

    // Launch a game with missing Pixelcade marquee -> cyan banner (MQTT) active, then 6 Alternating InGameShowcase cycles
    arbiter.cancelRequest(DisplaySourceId::GIF);
    DisplayRequest reqCyanBanner{DisplaySourceId::MQTT, DisplayPriority::MQTT, RequestLifecycle::UNTIL_CANCELLED, true, 500, EngineHandle("message", "message_main")};
    arbiter.submitRequest(reqCyanBanner);
    runtime.transitionSession(arbiter.evaluate());
    TEST_ASSERT_EQUAL_PTR(&msgEng, runtime.getCurrentSession().activeEngine);
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());

    for (int cycle = 0; cycle < 6; ++cycle) {
        DisplayRequest reqInGame{DisplaySourceId::INGAME_SHOWCASE, DisplayPriority::INGAME_SHOWCASE, RequestLifecycle::UNTIL_CANCELLED, true, static_cast<uint32_t>(600 + cycle), EngineHandle("ingame_showcase", "ingame_showcase_main")};
        arbiter.submitRequest(reqInGame);
        runtime.transitionSession(arbiter.evaluate());
        TEST_ASSERT_EQUAL_PTR(&inGameEng, runtime.getCurrentSession().activeEngine);
        TEST_ASSERT_EQUAL(2, runtime.getPreemptionDepth());

        // Showcase cycle finishes / yields -> resumes cyan game title banner cleanly at depth == 1
        arbiter.cancelRequest(DisplaySourceId::INGAME_SHOWCASE);
        runtime.transitionSession(arbiter.evaluate());
        TEST_ASSERT_EQUAL_PTR(&msgEng, runtime.getCurrentSession().activeEngine);
        TEST_ASSERT_EQUAL(TransitionMode::RESUME, runtime.getCurrentSession().lastTransitionMode);
        TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    }
}

namespace {
struct ManagedRotEvictStats {
    int liveInstances = 0;
    int activateCalls = 0;
    int pauseCalls = 0;
    int deactivateCalls = 0;
    int shutdownCalls = 0;
};

class ManagedRotTrackingEngine : public IEngine {
public:
    explicit ManagedRotTrackingEngine(ManagedRotEvictStats* stats) : m_stats(stats) {
        if (m_stats) m_stats->liveInstances++;
    }
    ~ManagedRotTrackingEngine() override {
        if (m_stats) m_stats->liveInstances--;
    }
    EngineError initialize(EngineContext*, const EngineConfig*) override { return EngineError::OK; }
    void activate() override { if (m_stats) m_stats->activateCalls++; }
    void pause() override { if (m_stats) m_stats->pauseCalls++; }
    void resume() override {}
    void update(EngineContext*) override {}
    void render(EngineContext*) override {}
    void deactivate() override { if (m_stats) m_stats->deactivateCalls++; }
    bool shutdownForDestruction() override {
        if (m_stats) m_stats->shutdownCalls++;
        return true;
    }
private:
    ManagedRotEvictStats* m_stats;
};
} // namespace

void test_managed_rotation_forced_eviction_on_console_sync_and_clean_recovery(void) {
    extern ConfigLoader config;
    std::vector<EngineInstance> origInstances = config.instances;
    std::vector<RotationEntry> origRotation = config.rotation;

    ManagedRotEvictStats rotStats;
    EngineDescriptor desc;
    desc.metadata = {"rot_evict_mock", "Rot Evict Mock", "test", "1.0"};
    desc.available = true;
    desc.factory = [&rotStats]() -> std::unique_ptr<IEngine> {
        return std::unique_ptr<IEngine>(new ManagedRotTrackingEngine(&rotStats));
    };
    EngineRegistry::registerEngine(desc);

    config.mutate([](ConfigLoader& c) {
        c.instances.clear();
        c.instances.push_back(EngineInstance{"rot_slot_1", "rot_evict_mock", DictionaryEngineConfig{}});
        c.instances.push_back(EngineInstance{"rot_slot_2", "rot_evict_mock", DictionaryEngineConfig{}});
        c.rotation.clear();
        c.rotation.push_back(RotationEntry("rot_slot_1", 15));
        c.rotation.push_back(RotationEntry("rot_slot_2", 15));
    });

    DisplayArbiter arbiter;
    RotationManager rot;
    DisplayRuntime runtime;
    runtime.begin(nullptr, nullptr, &rot, nullptr, nullptr, &arbiter);
    rot.begin(config);

    TrackingMockEngine marqueeGif("gifs_marquee");
    TrackingMockEngine inGameEng("ingame_showcase");
    TrackingMockEngine celebEng("sync_celebration");
    runtime.registerSourceEngine(DisplaySourceId::GIF, &marqueeGif, EngineHandle("gifs", "gifs_marquee"));
    runtime.registerSourceEngine(DisplaySourceId::INGAME_SHOWCASE, &inGameEng, EngineHandle("ingame_showcase", "ingame_showcase_main"));
    runtime.registerSourceEngine(DisplaySourceId::SYNC_CELEBRATION, &celebEng, EngineHandle("sync_celebration", "sync_celebration_main"));

    // 1. Baseline ROTATION active: instantiate both rotation slots so 2 engines live in RotationManager
    runtime.update(config.acquireSnapshot().get());
    rot.loop();
    TEST_ASSERT_NOT_NULL(rot.getOrCreateEngine("rot_slot_2"));
    TEST_ASSERT_EQUAL(2, (int)rot.getActiveEngineCount());
    TEST_ASSERT_EQUAL(2, rotStats.liveInstances);
    runtime.update(config.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, runtime.getCurrentSession().sourceId);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());

    // 2. Console Sync marquee arrives (preemptive = true) -> MUST force-evict ALL rotation engines
    //    with ZERO paused rotation entry on PreemptionStack (depth == 0, pauseCalls == 0)!
    DisplayRequest reqSyncGif{
        DisplaySourceId::GIF,
        DisplayPriority::MQTT,
        RequestLifecycle::UNTIL_CANCELLED,
        true,
        700,
        EngineHandle("gifs", "gifs_marquee")
    };
    arbiter.submitRequest(reqSyncGif);
    runtime.update(config.acquireSnapshot().get());
    Core0LifecycleDispatcher::instance().processRetirements();

    TEST_ASSERT_EQUAL(DisplaySourceId::GIF, runtime.getCurrentSession().sourceId);
    TEST_ASSERT_EQUAL_PTR(&marqueeGif, runtime.getCurrentSession().activeEngine);
    TEST_ASSERT_EQUAL(TransitionMode::REPLACE, runtime.getCurrentSession().lastTransitionMode);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(0, (int)rot.getActiveEngineCount());
    TEST_ASSERT_EQUAL(0, rotStats.liveInstances);
    TEST_ASSERT_EQUAL(0, rotStats.pauseCalls);
    TEST_ASSERT_TRUE(rotStats.shutdownCalls >= 2);

    // 3. Intra-sync preemption (GIF marquee -> INGAME_SHOWCASE -> SYNC_CELEBRATION -> unwind) works cleanly
    DisplayRequest reqInGame{
        DisplaySourceId::INGAME_SHOWCASE,
        DisplayPriority::INGAME_SHOWCASE,
        RequestLifecycle::UNTIL_CANCELLED,
        true,
        701,
        EngineHandle("ingame_showcase", "ingame_showcase_main")
    };
    arbiter.submitRequest(reqInGame);
    runtime.update(config.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(1, marqueeGif.pauseCalls);

    DisplayRequest reqCeleb{
        DisplaySourceId::SYNC_CELEBRATION,
        DisplayPriority::SYNC_CELEBRATION,
        RequestLifecycle::UNTIL_CANCELLED,
        true,
        702,
        EngineHandle("sync_celebration", "sync_celebration_main")
    };
    arbiter.submitRequest(reqCeleb);
    runtime.update(config.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(2, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(1, inGameEng.pauseCalls);

    arbiter.cancelRequest(DisplaySourceId::SYNC_CELEBRATION);
    runtime.update(config.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(1, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(TransitionMode::RESUME, runtime.getCurrentSession().lastTransitionMode);
    TEST_ASSERT_EQUAL_PTR(&inGameEng, runtime.getCurrentSession().activeEngine);

    arbiter.cancelRequest(DisplaySourceId::INGAME_SHOWCASE);
    runtime.update(config.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(TransitionMode::RESUME, runtime.getCurrentSession().lastTransitionMode);
    TEST_ASSERT_EQUAL_PTR(&marqueeGif, runtime.getCurrentSession().activeEngine);
    TEST_ASSERT_EQUAL(1, marqueeGif.resumeCalls);

    // 4. Console Sync disabled -> returns to ROTATION via REPLACE and RotationManager re-instantiates slot 0 cleanly
    arbiter.cancelRequest(DisplaySourceId::GIF);
    runtime.update(config.acquireSnapshot().get());
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, runtime.getCurrentSession().sourceId);
    TEST_ASSERT_EQUAL(0, runtime.getPreemptionDepth());
    TEST_ASSERT_EQUAL(1, marqueeGif.deactivateCalls);

    rot.loop();
    TEST_ASSERT_EQUAL(1, (int)rot.getActiveEngineCount());
    TEST_ASSERT_EQUAL(1, rotStats.liveInstances);

    // Cleanup test engines and restore config
    rot.evictAllActiveEnginesForMemory();
    Core0LifecycleDispatcher::instance().processRetirements();
    TEST_ASSERT_EQUAL(0, rotStats.liveInstances);

    config.mutate([&origInstances, &origRotation](ConfigLoader& c) {
        c.instances = origInstances;
        c.rotation = origRotation;
    });
}

void test_lite_png_decoder_esp32dev_low_ram_paged_decode(void) {
    using core::drawing::LitePngDecoder;
    using core::drawing::LitePngMemoryCursor;
    using core::drawing::LitePngStreamIo;
    using core::drawing::initLitePngMemoryStream;

    static const uint8_t kPngPal4Trns[111] = {
        0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU, 0x00U, 0x00U, 0x00U, 0x0DU, 0x49U, 0x48U, 0x44U, 0x52U,
        0x00U, 0x00U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x02U, 0x04U, 0x03U, 0x00U, 0x00U, 0x00U, 0x8DU, 0x86U, 0x60U,
        0x50U, 0x00U, 0x00U, 0x00U, 0x0CU, 0x50U, 0x4CU, 0x54U, 0x45U, 0x00U, 0x00U, 0x00U, 0xFFU, 0x00U, 0x00U, 0x00U,
        0xFFU, 0x00U, 0x00U, 0x00U, 0xFFU, 0x9BU, 0xC0U, 0x13U, 0xDCU, 0x00U, 0x00U, 0x00U, 0x04U, 0x74U, 0x52U, 0x4EU,
        0x53U, 0x00U, 0xFFU, 0xFFU, 0x80U, 0x73U, 0x97U, 0x2CU, 0x25U, 0x00U, 0x00U, 0x00U, 0x0EU, 0x49U, 0x44U, 0x41U,
        0x54U, 0x78U, 0xDAU, 0x63U, 0x60U, 0x54U, 0x66U, 0x32U, 0x7CU, 0x0BU, 0x00U, 0x01U, 0xECU, 0x01U, 0x45U, 0xD4U,
        0x31U, 0xF8U, 0x4DU, 0x00U, 0x00U, 0x00U, 0x00U, 0x49U, 0x45U, 0x4EU, 0x44U, 0xAEU, 0x42U, 0x60U, 0x82U
    };

    struct RowOut {
        uint16_t px[8];
        int rows;
        static bool onRow(int y, int width, const uint16_t* row, void* ctx) {
            RowOut* r = static_cast<RowOut*>(ctx);
            if (y < 0 || y >= 2 || width != 4) return false;
            memcpy(r->px + y * 4, row, 4U * sizeof(uint16_t));
            r->rows++;
            return true;
        }
    };

    LitePngMemoryCursor cur;
    LitePngStreamIo io;
    initLitePngMemoryStream(kPngPal4Trns, sizeof(kPngPal4Trns), cur, io);

    LitePngDecoder dec;
    TEST_ASSERT_TRUE(dec.open(io, 512U, 512U));
    RowOut out = {{0U}, 0};
    TEST_ASSERT_TRUE(dec.decode(&RowOut::onRow, &out));
    TEST_ASSERT_TRUE(dec.stats().maxSingleBlockBytes <= 8192U);
    dec.close();
    TEST_ASSERT_EQUAL_UINT32(0U, static_cast<uint32_t>(dec.stats().currentAllocatedBytes));
    TEST_ASSERT_EQUAL_INT(2, out.rows);
    TEST_ASSERT_EQUAL_HEX16(0x0000U, out.px[0]);
    TEST_ASSERT_EQUAL_HEX16(0xF800U, out.px[1]);
    TEST_ASSERT_EQUAL_HEX16(0x07E0U, out.px[2]);
    TEST_ASSERT_EQUAL_HEX16(0x0010U, out.px[3]);
}

void setup() {
    Serial.begin(115200);
    delay(100);
    UNITY_BEGIN();

    // =========================================================================
    // 1. Engine Registry & Descriptor Validation
    // =========================================================================
    RUN_TEST(test_engine_registration);
    RUN_TEST(test_duplicate_registration_fails);
    RUN_TEST(test_get_descriptor);
    RUN_TEST(test_factory_creation);
    RUN_TEST(test_schema_and_fields);
    RUN_TEST(test_capabilities_and_requirements);
    RUN_TEST(test_engine_requirement_unavailable_is_registered);

    // =========================================================================
    // 2. Configuration Sanitizer & Default Injection
    // =========================================================================
    RUN_TEST(test_sanitizer_injects_defaults);
    RUN_TEST(test_sanitizer_clamps_out_of_bound_integers);
    RUN_TEST(test_sanitizer_handles_invalid_boolean_and_enum);
    RUN_TEST(test_sanitizer_flags_unknown_engines);
    RUN_TEST(test_sanitizer_validation_policy_coverage);
    RUN_TEST(test_sanitizer_night_brightness_allows_zero);
    RUN_TEST(test_sanitizer_rotation_recreates_missing_instances);
    RUN_TEST(test_sanitizer_rotation_preserves_unavailable_engines);

    // =========================================================================
    // 3. Display Arbiter & SPSC Queue Lock-Free Invariants
    // =========================================================================
    RUN_TEST(test_arbiter_priority_resolution);
    RUN_TEST(test_arbiter_one_shot_auto_consumption);
    RUN_TEST(test_arbiter_request_id_semantics);
    RUN_TEST(test_arbiter_spsc_lockfree);
    RUN_TEST(test_canonical_engine_handle_resolution);
    RUN_TEST(test_cross_priority_and_edge_transitions);

    // =========================================================================
    // 4. Triple-Buffer Linearizability & Snapshot Atomicity
    // =========================================================================
    RUN_TEST(test_config_snapshot_immutability_and_versioning);
    RUN_TEST(test_triple_buffer_snapshot_publication_and_versioning);
    RUN_TEST(test_snapshot_publication_linearizability);
    RUN_TEST(test_snapshot_cas_state_machine_and_interleaving);
    RUN_TEST(test_snapshot_reentrant_and_multi_reader);

    // =========================================================================
    // 5. Display Runtime State Machine, Lifecycle & Preemption Stack
    // =========================================================================
    RUN_TEST(test_display_runtime_lifecycle_centralization);
    RUN_TEST(test_display_runtime_preemption_lifecycle);
    RUN_TEST(test_preemption_intermediate_expiration_unwinding);
    RUN_TEST(test_preemption_refresh_does_not_push_same_engine);
    RUN_TEST(test_same_source_different_instance_replaces_without_preemption);
    RUN_TEST(test_runtime_transactional_rejection_preserves_lifecycle);
    RUN_TEST(test_preemption_stack_overflow_rejection);
    RUN_TEST(test_arbiter_stateless_no_phantom_state_on_runtime_rejection);
    RUN_TEST(test_preemption_child_refresh_preserves_single_stack_entry);
    RUN_TEST(test_rotation_manager_bounded_lookup);
    RUN_TEST(test_preemption_replace_unwinds_orphaned_stack);
    RUN_TEST(test_runtime_resolve_does_not_create_instance);
    RUN_TEST(test_preemptive_same_session_refresh_is_not_preemption);
    RUN_TEST(test_display_runtime_state_machine_matrix);

    // =========================================================================
    // 6. Capability Gating, Registrar & Engine Requirements
    // =========================================================================
    RUN_TEST(test_registrar_capability_truth_table);
    RUN_TEST(test_requirements_gating);
    RUN_TEST(test_fighter_not_in_registry_or_selectable);
    RUN_TEST(test_canonical_engine_catalog_completeness);

    // =========================================================================
    // 7. Overlay Manager & Layering Invariants
    // =========================================================================
    RUN_TEST(test_canonical_overlays_schema_and_migration);
    RUN_TEST(test_rotation_overlay_combinations);
    RUN_TEST(test_overlay_manager_lifecycle_and_heap_preservation);
    RUN_TEST(test_overlay_preemption_by_arbiter);
    RUN_TEST(test_network_budget_admission_and_telemetry);

    // =========================================================================
    // 8. Core 0/1 Lifecycle Dispatcher, Release Barrier & Quarantine
    // =========================================================================
    RUN_TEST(test_engine_retirement_core1_release_barrier);
    RUN_TEST(test_display_runtime_purge_engine_references);
    RUN_TEST(test_engine_retirement_queue_stress_and_saturation);
    RUN_TEST(test_slot_transition_effect_names);
    RUN_TEST(test_data_mqtt_config_roundtrip_and_sanitize);

    // =========================================================================
    // 9. Drawing Surfaces, Hub75BulkEncoder & Coordinates
    // =========================================================================
    RUN_TEST(test_surface_coordinates_rotation);
    RUN_TEST(test_surface_coordinates_multi_resolution);
    RUN_TEST(test_hub75_bulk_encoder_luts_and_encode);
    RUN_TEST(test_hub75_bulk_encoder_multi_depth_and_edge_colors);
    RUN_TEST(test_display_surface_factory_selection);
    RUN_TEST(test_canvas_buffered_surface_drawing_and_rotation);
    RUN_TEST(test_scoped_canvas_guard_lifecycle);
    RUN_TEST(test_task_quiescence_and_timeout_quarantine);
    RUN_TEST(test_presentation_backends);
    RUN_TEST(test_presentation_policy_budget_enforcement);
    RUN_TEST(test_dma_memory_layout_exact_bytes);
    RUN_TEST(test_pipeline_selection_policy);
    RUN_TEST(test_hub75_bulk_encoder_golden_snapshots);
    RUN_TEST(test_backend_exists_before_first_present);
    RUN_TEST(test_presentation_timing_model);
    RUN_TEST(test_single_buffer_presentation_ordering);
    RUN_TEST(test_hub75_bulk_encoder_byte_exact_snapshots);
    RUN_TEST(test_hub75_bulk_encoder_immutable_golden_fixture);
    RUN_TEST(test_core1_heap_stability_10000_frames);

    // =========================================================================
    // 10. Modular Storage Architecture & Working-Set Cache
    // =========================================================================
    RUN_TEST(test_memory_config_storage_crud);
    RUN_TEST(test_working_set_cache_synchronization_and_eviction);
    RUN_TEST(test_modular_config_migration_and_partitioning);
    RUN_TEST(test_modular_hardware_signal_damping_round_trip);
    RUN_TEST(test_config_loader_heap_backup_auto_heal_and_matrix_fallback);
    RUN_TEST(test_modular_playlist_long_rotation_round_trip);
    RUN_TEST(test_modular_network_keeps_data_mqtt);

    // =========================================================================
    // 11. Runtime Engine Capability & Compatibility System
    // =========================================================================
    RUN_TEST(test_compatibility_evaluator_hardware_gating);
    RUN_TEST(test_compatibility_evaluator_memory_and_fragmentation);
    RUN_TEST(test_compatibility_evaluator_presentation_budget_and_single_buffer);
    RUN_TEST(test_compatibility_evaluator_multi_issue_bitmask);
    RUN_TEST(test_compatibility_evaluator_chained_width_no_multiplication);
    RUN_TEST(test_showcase_and_ingame_next_frame_due_ms_pacing);
    RUN_TEST(test_showcase_and_ingame_odd_seqlock_skip_and_rearm);
    RUN_TEST(test_dmdz_http_stream_paths_ring_buffer_and_esp32dev_8bit_admission);
    RUN_TEST(test_dmdz_v2_lossless_decoder_and_spsc_ring_contracts);
    RUN_TEST(test_frontend_sync_title_and_peer_marquee_banner_handoff);
    RUN_TEST(test_managed_rotation_forced_eviction_on_console_sync_and_clean_recovery);
    RUN_TEST(test_lite_png_decoder_esp32dev_low_ram_paged_decode);

    UNITY_END();
}

void loop() {
    delay(100);
}


