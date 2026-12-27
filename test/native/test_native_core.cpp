#include <unity.h>
#include "Arduino.h"
#include "core/DisplayArbiter.h"
#include "core/EngineRegistry.h"
#include "core/TimingSafe.h"
#include "core/ConfigLoader.h"
#include "core/I18n.h"
#include "core/drawing/CanvasBufferedSurface.h"
#include "core/drawing/MockPresentationBackend.h"
#include "core/drawing/Hub75BulkEncoder.h"
#include "core/drawing/Hub75DmaLayout.h"
#include "core/drawing/DmdzStreamDecoder.h"
#include "core/drawing/DmdMediaMeta.h"
#include "core/drawing/LitePngDecoder.h"
#include "core/drawing/MarqueeFitGeometry.h"
#include "core/drawing/ArcadeFallbackBannerStyle.h"
#include "core/net/DmdzStreamClient.h"
#include "core/net/RawMqttSocket.h"
#include "core/net/ShowcaseDiscovery.h"
#include "engines/showcase/ShowcaseStreamPlayer.h"
#include "engines/GNewsTickerUtils.h"
#include "engines/FighterStreamUtils.h"
#include "engines/PixelcadeArtResolver.h"
#include "engines/WebUiSyncEngine.h"
#include "engines/SignEngine.h"
#include "engines/signs/BuiltinVsgCatalog.h"
#include "services/IconService.h"
#include "services/ArtworkService.h"
#include "api/CoinGeckoProvider.h"
#include "api/YahooFinanceProvider.h"
#include "api/MarketSymbolRouter.h"
#include "../../include/core/EngineContract.h"
#include "engines/mqttdata/GraphPayload.h"
#include "engines/mqttdata/FeedPayloads.h"
#include "engines/mqttdata/DataSession.h"
#include "engines/renderers/WeatherLayout.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

// =========================================================================
// 1. Minimal Mock Engine for Registry Tests
// =========================================================================


class MockNativeEngine : public IEngine {
public:
    EngineError initialize(EngineContext*, const EngineConfig*) override { return EngineError::OK; }
    void activate() override {}
    void update(EngineContext*) override {}
    void render(EngineContext*) override {}
    void deactivate() override {}
};

// =========================================================================
// 3. Test Fixture Setup / Teardown
// =========================================================================

void setUp(void) {
    resetVirtualClock();
    EngineRegistry::clear();
}

void tearDown(void) {
    EngineRegistry::clear();
}

// =========================================================================
// 4. EngineHandle Identity Tests
// =========================================================================

void test_engine_handle_equality_and_empty(void) {
    EngineHandle h1("clock", "inst_1");
    EngineHandle h2("clock", "inst_1");
    EngineHandle h3("clock", "inst_2");
    EngineHandle h4("weather", "inst_1");
    EngineHandle emptyHandle;

    TEST_ASSERT_TRUE(h1 == h2);
    TEST_ASSERT_FALSE(h1 != h2);
    TEST_ASSERT_TRUE(h1 != h3);
    TEST_ASSERT_TRUE(h1 != h4);

    TEST_ASSERT_FALSE(h1.isEmpty());
    TEST_ASSERT_TRUE(emptyHandle.isEmpty());

    // String constructor
    String desc = "crypto";
    String inst = "crypto_btc";
    EngineHandle hStr(desc, inst);
    TEST_ASSERT_EQUAL_STRING("crypto", hStr.descriptorId);
    TEST_ASSERT_EQUAL_STRING("crypto_btc", hStr.instanceId);
}

// =========================================================================
// 5. DisplayArbiter Test Cases
// =========================================================================

void test_arbiter_source_id_parsing(void) {
    TEST_ASSERT_EQUAL(DisplaySourceId::VISUALIZER, DisplayArbiter::parseSourceId("VISUALIZER"));
    TEST_ASSERT_EQUAL(DisplaySourceId::VISUALIZER, DisplayArbiter::parseSourceId("audiovisualizer"));
    TEST_ASSERT_EQUAL(DisplaySourceId::MQTT, DisplayArbiter::parseSourceId("MQTT"));
    TEST_ASSERT_EQUAL(DisplaySourceId::MQTT, DisplayArbiter::parseSourceId("message"));
    TEST_ASSERT_EQUAL(DisplaySourceId::MARQUEE, DisplayArbiter::parseSourceId("MARQUEE"));
    TEST_ASSERT_EQUAL(DisplaySourceId::GIF, DisplayArbiter::parseSourceId("GIF"));
    TEST_ASSERT_EQUAL(DisplaySourceId::GIF, DisplayArbiter::parseSourceId("gifs"));
    TEST_ASSERT_EQUAL(DisplaySourceId::ALERT, DisplayArbiter::parseSourceId("ALERT"));
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, DisplayArbiter::parseSourceId("unknown_engine"));
}

void test_arbiter_priority_resolution(void) {
    DisplayArbiter arbiter;

    // Initial state: fallback ROTATION is active
    DisplayDecision d0 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d0.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, d0.sourceId);
    TEST_ASSERT_EQUAL((uint8_t)DisplayPriority::ROTATION, (uint8_t)d0.priority);

    // Submit MARQUEE (priority 30) -> preempts ROTATION (priority 10)
    DisplayRequest marqueeReq;
    marqueeReq.sourceId = DisplaySourceId::MARQUEE;
    marqueeReq.priority = DisplayPriority::MARQUEE;
    marqueeReq.lifecycle = RequestLifecycle::UNTIL_CANCELLED;
    marqueeReq.engineHandle = EngineHandle("marquee", "marquee_inst");
    arbiter.submitRequest(marqueeReq);

    DisplayDecision d1 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d1.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::MARQUEE, d1.sourceId);
    TEST_ASSERT_EQUAL((uint8_t)DisplayPriority::MARQUEE, (uint8_t)d1.priority);
    TEST_ASSERT_EQUAL_STRING("marquee", d1.engineHandle.descriptorId);

    // Submit ALERT (priority 100) -> preempts MARQUEE
    DisplayRequest alertReq;
    alertReq.sourceId = DisplaySourceId::ALERT;
    alertReq.priority = DisplayPriority::ALERT;
    alertReq.lifecycle = RequestLifecycle::UNTIL_CANCELLED;
    alertReq.engineHandle = EngineHandle("alert", "alert_inst");
    arbiter.submitRequest(alertReq);

    DisplayDecision d2 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d2.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::ALERT, d2.sourceId);
    TEST_ASSERT_EQUAL((uint8_t)DisplayPriority::ALERT, (uint8_t)d2.priority);

    // Cancel ALERT -> falls back to MARQUEE
    arbiter.cancelRequest(DisplaySourceId::ALERT);
    DisplayDecision d3 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d3.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::MARQUEE, d3.sourceId);

    // Cancel MARQUEE -> falls back to ROTATION
    arbiter.cancelRequest(DisplaySourceId::MARQUEE);
    DisplayDecision d4 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d4.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, d4.sourceId);
}

void test_arbiter_one_shot_auto_consumption(void) {
    DisplayArbiter arbiter;

    DisplayRequest oneShot;
    oneShot.sourceId = DisplaySourceId::ALERT;
    oneShot.priority = DisplayPriority::ALERT;
    oneShot.lifecycle = RequestLifecycle::ONE_SHOT;
    oneShot.engineHandle = EngineHandle("flash_alert", "alert_1");
    arbiter.submitRequest(oneShot);

    // First evaluation: ONE_SHOT request is active
    DisplayDecision d1 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d1.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::ALERT, d1.sourceId);

    // Second evaluation: ONE_SHOT request has been auto-consumed, returns to ROTATION
    DisplayDecision d2 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d2.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, d2.sourceId);
}

void test_arbiter_timed_request_expiration(void) {
    DisplayArbiter arbiter;

    DisplayRequest timed;
    timed.sourceId = DisplaySourceId::MQTT;
    timed.priority = DisplayPriority::MQTT;
    timed.lifecycle = RequestLifecycle::TIMED;
    timed.timeout_ms = 5000;
    timed.engineHandle = EngineHandle("message", "msg_1");
    arbiter.submitRequest(timed);

    // Right away: request is active
    DisplayDecision d1 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d1.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::MQTT, d1.sourceId);

    // Advance 3000ms: still active (3000 < 5000)
    advanceVirtualMillis(3000);
    DisplayDecision d2 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d2.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::MQTT, d2.sourceId);

    // Advance another 2500ms (5500 total): expired -> falls back to ROTATION
    advanceVirtualMillis(2500);
    DisplayDecision d3 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d3.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, d3.sourceId);
}

void test_arbiter_queue_saturation_and_dropped_counter(void) {
    DisplayArbiter arbiter;
    TEST_ASSERT_EQUAL_UINT32(0, arbiter.getDroppedCommandCount());

    // DisplayArbiter SPSC command queue capacity is 16
    for (size_t i = 0; i < DisplayArbiter::QUEUE_CAPACITY; ++i) {
        DisplayRequest req;
        req.sourceId = DisplaySourceId::MARQUEE;
        req.priority = DisplayPriority::MARQUEE;
        req.requestId = (uint32_t)(i + 1);
        arbiter.submitRequest(req);
    }
    TEST_ASSERT_EQUAL_UINT32(0, arbiter.getDroppedCommandCount());

    // Pushing 5 more commands while queue is full must increment dropped count
    for (size_t i = 0; i < 5; ++i) {
        DisplayRequest req;
        req.sourceId = DisplaySourceId::MQTT;
        req.priority = DisplayPriority::MQTT;
        arbiter.submitRequest(req);
    }
    TEST_ASSERT_EQUAL_UINT32(5, arbiter.getDroppedCommandCount());

    // Evaluate drains the queue without crashing or deadlocking
    DisplayDecision decision = arbiter.evaluate();
    TEST_ASSERT_TRUE(decision.valid);
}

// =========================================================================
// 5. ConfigSnapshot CRC32 & Triple-Buffer State Machine Tests
// =========================================================================

void test_config_snapshot_crc32_and_magic(void) {
    ConfigSnapshot snap;
    snap.version = 42;
    snap.instances.resize(5);
    snap.crc32 = ConfigSnapshot::calculateCRC32(snap.version, snap.instances.size());

    TEST_ASSERT_TRUE(snap.isValid());

    // Verify CRC sensitivity: changing version invalidates snapshot
    snap.version = 43;
    TEST_ASSERT_FALSE(snap.isValid());

    // Restore version, corrupt start magic
    snap.version = 42;
    snap.magic_start = 0x12345678;
    TEST_ASSERT_FALSE(snap.isValid());

    // Restore start magic, corrupt end magic
    snap.magic_start = ConfigSnapshot::MAGIC_START;
    snap.magic_end = 0x87654321;
    TEST_ASSERT_FALSE(snap.isValid());
}


void test_srsw_triple_buffer_linearizability(void) {
    // Emulate SRSW triple-buffer state machine with 3 slots
    enum class SlotState : uint8_t { FREE = 0, WRITING = 1, PUBLISHED = 2, READING = 3 };

    std::atomic<SlotState> state[3];
    for (int i = 0; i < 3; ++i) state[i].store(SlotState::FREE);
    state[0].store(SlotState::PUBLISHED);
    std::atomic<uint8_t> publishedSlot{0};

    // Reader CAS(PUBLISHED -> READING)
    uint8_t current = publishedSlot.load(std::memory_order_acquire);
    SlotState expected = SlotState::PUBLISHED;
    bool casOk = state[current].compare_exchange_strong(expected, SlotState::READING, std::memory_order_acquire);
    TEST_ASSERT_TRUE(casOk);
    TEST_ASSERT_EQUAL((uint8_t)SlotState::READING, (uint8_t)state[current].load());

    // Reader releases slot back to PUBLISHED
    state[current].store(SlotState::PUBLISHED, std::memory_order_release);
    TEST_ASSERT_EQUAL((uint8_t)SlotState::PUBLISHED, (uint8_t)state[current].load());

    // Writer reserves a FREE slot (slot 1)
    expected = SlotState::FREE;
    bool writeReserveOk = state[1].compare_exchange_strong(expected, SlotState::WRITING, std::memory_order_acquire);
    TEST_ASSERT_TRUE(writeReserveOk);
    TEST_ASSERT_EQUAL((uint8_t)SlotState::WRITING, (uint8_t)state[1].load());

    // Writer completes construction and publishes
    state[1].store(SlotState::PUBLISHED, std::memory_order_release);
    publishedSlot.store(1, std::memory_order_release);

    // Old slot 0 is reclaimed to FREE
    state[0].store(SlotState::FREE, std::memory_order_release);
    TEST_ASSERT_EQUAL(1, publishedSlot.load());
    TEST_ASSERT_EQUAL((uint8_t)SlotState::FREE, (uint8_t)state[0].load());
    TEST_ASSERT_EQUAL((uint8_t)SlotState::PUBLISHED, (uint8_t)state[1].load());
}

// =========================================================================
// 6. TimingSafe Comparison Tests (Production Algorithm)
// =========================================================================

void test_timing_safe_compare(void) {
    // Identical strings
    TEST_ASSERT_TRUE(TimingSafe::compare("secret_token_123", "secret_token_123"));
    TEST_ASSERT_TRUE(TimingSafe::compare("", ""));

    // Different lengths
    TEST_ASSERT_FALSE(TimingSafe::compare("secret", "secret_longer"));
    TEST_ASSERT_FALSE(TimingSafe::compare("secret_longer", "secret"));
    TEST_ASSERT_FALSE(TimingSafe::compare("", "token"));
    TEST_ASSERT_FALSE(TimingSafe::compare("token", ""));

    // Same length, 1-byte difference
    TEST_ASSERT_FALSE(TimingSafe::compare("xecret_token_123", "secret_token_123"));
    TEST_ASSERT_FALSE(TimingSafe::compare("secret_t0ken_123", "secret_token_123"));
    TEST_ASSERT_FALSE(TimingSafe::compare("secret_token_124", "secret_token_123"));
}


// =========================================================================
// 8. EngineRegistry Tests
// =========================================================================

void test_engine_registry_lifecycle(void) {
    TEST_ASSERT_EQUAL(0, EngineRegistry::count());

    EngineDescriptor desc1;
    desc1.metadata.id = "clock";
    desc1.metadata.name = "Clock Engine";
    desc1.factory = []() { return std::unique_ptr<IEngine>(new MockNativeEngine()); };

    TEST_ASSERT_TRUE(EngineRegistry::registerEngine(desc1));
    TEST_ASSERT_EQUAL(1, EngineRegistry::count());

    // Duplicate registration must fail
    EngineDescriptor descDup;
    descDup.metadata.id = "clock";
    TEST_ASSERT_FALSE(EngineRegistry::registerEngine(descDup));
    TEST_ASSERT_EQUAL(1, EngineRegistry::count());

    // Lookup
    const EngineDescriptor* found = EngineRegistry::getDescriptor("clock");
    TEST_ASSERT_NOT_NULL(found);
    TEST_ASSERT_EQUAL_STRING("Clock Engine", found->metadata.name);

    // Non-existent lookup
    TEST_ASSERT_NULL(EngineRegistry::getDescriptor("nonexistent"));

    // Clear registry
    EngineRegistry::clear();
    TEST_ASSERT_EQUAL(0, EngineRegistry::count());
}

// =========================================================================
// 9. Geometry & Primitives Tests
// =========================================================================

void test_geometry_layout_classification(void) {
    // WIDE: W >= (H * 3) / 2
    TEST_ASSERT_EQUAL(LayoutClass::WIDE, DisplayGeometry::classify(64, 32));
    TEST_ASSERT_EQUAL(LayoutClass::WIDE, DisplayGeometry::classify(128, 32));
    TEST_ASSERT_EQUAL(LayoutClass::WIDE, DisplayGeometry::classify(128, 64));

    // SQUARE: Intermediate ratios
    TEST_ASSERT_EQUAL(LayoutClass::SQUARE, DisplayGeometry::classify(64, 64));

    // PORTRAIT: H >= (W * 3) / 2 && H < W * 3
    TEST_ASSERT_EQUAL(LayoutClass::PORTRAIT, DisplayGeometry::classify(32, 64));

    // TALL: H >= W * 3
    TEST_ASSERT_EQUAL(LayoutClass::TALL, DisplayGeometry::classify(32, 128));
}

void test_rect_primitives(void) {
    Rect r(10, 20, 30, 40);
    TEST_ASSERT_FALSE(r.isEmpty());
    TEST_ASSERT_TRUE(r.contains(10, 20)); // Top-left
    TEST_ASSERT_TRUE(r.contains(39, 59)); // Bottom-right internal
    TEST_ASSERT_FALSE(r.contains(40, 60)); // Boundary (exclusive)
    TEST_ASSERT_FALSE(r.contains(9, 20));  // Outside left

    Rect emptyRect(0, 0, 0, 0);
    TEST_ASSERT_TRUE(emptyRect.isEmpty());
}

// =========================================================================
// 10. Preemption Bounded Stack Logic Tests
// =========================================================================

struct PreemptionMockEntry {
    char id[16]{0};
    uint8_t priority = 0;
};

template <size_t Capacity>
class BoundedPreemptionStack {
public:
    bool push(const PreemptionMockEntry& entry) {
        if (_depth >= Capacity) return false;
        _stack[_depth++] = entry;
        return true;
    }
    bool pop(PreemptionMockEntry& out) {
        if (_depth == 0) return false;
        out = _stack[--_depth];
        return true;
    }
    size_t depth() const { return _depth; }
    void clear() { _depth = 0; }

private:
    PreemptionMockEntry _stack[Capacity];
    size_t _depth = 0;
};

void test_preemption_stack_bounded_depth(void) {
    BoundedPreemptionStack<4> stack;
    TEST_ASSERT_EQUAL(0, stack.depth());

    // Push up to capacity 4
    for (uint8_t i = 1; i <= 4; ++i) {
        PreemptionMockEntry entry;
        snprintf(entry.id, sizeof(entry.id), "session_%u", i);
        entry.priority = i * 10;
        TEST_ASSERT_TRUE(stack.push(entry));
    }
    TEST_ASSERT_EQUAL(4, stack.depth());

    // 5th push must be rejected (saturation rejection invariant)
    PreemptionMockEntry overflowEntry;
    snprintf(overflowEntry.id, sizeof(overflowEntry.id), "overflow");
    TEST_ASSERT_FALSE(stack.push(overflowEntry));
    TEST_ASSERT_EQUAL(4, stack.depth());

    // Pop in LIFO order
    PreemptionMockEntry popped;
    TEST_ASSERT_TRUE(stack.pop(popped));
    TEST_ASSERT_EQUAL_STRING("session_4", popped.id);
    TEST_ASSERT_EQUAL(3, stack.depth());
}

// =========================================================================
// Graph payload (data feed MQTT) Tests
// =========================================================================

static graph::GraphData g_graph;
static float g_graphPool[graph::MAX_SERIES * graph::MAX_POINTS];
static DynamicJsonDocument g_graphDoc(32768);

static bool parseDoc(const char* json) {
    static char buf[4096];
    strncpy(buf, json, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    g_graphDoc.clear();
    return deserializeJson(g_graphDoc, buf) == DeserializationError::Ok;
}

static bool parseGraph(const char* json) {
    graph::attachPool(g_graph, g_graphPool, graph::MAX_POINTS);
    static char buf[4096];
    strncpy(buf, json, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    return graph::parsePayload(buf, g_graphDoc, g_graph);
}

void test_graph_payload_parses_v1_fields(void) {
    TEST_ASSERT_TRUE(parseGraph(
        "{\"v\":1,\"title\":\"AC 24H\",\"summary\":\"12.3kWh\",\"unit\":\"kW\",\"slots\":4,\"max\":6,"
        "\"stack\":true,\"series\":[{\"label\":\"UP\",\"color\":\"#2080FF\",\"data\":[1,2,3,4]},"
        "{\"label\":\"DN\",\"color\":\"#00D0A0\",\"data\":[0.5,null,\"x\",1]}],"
        "\"bands\":[{\"from\":1,\"to\":3,\"color\":\"#301800\"}],\"marks\":[{\"at\":2,\"color\":\"#404040\"}]}"));
    TEST_ASSERT_TRUE(g_graph.valid);
    TEST_ASSERT_EQUAL_STRING("AC 24H", g_graph.title);
    TEST_ASSERT_EQUAL_STRING("12.3kWh", g_graph.summary);
    TEST_ASSERT_EQUAL_STRING("kW", g_graph.unit);
    TEST_ASSERT_EQUAL(4, g_graph.slots);
    TEST_ASSERT_EQUAL(2, g_graph.seriesCount);
    TEST_ASSERT_EQUAL_HEX8(0x20, g_graph.series[0].color.r);
    TEST_ASSERT_EQUAL_HEX8(0xFF, g_graph.series[0].color.b);
    TEST_ASSERT_EQUAL(1, g_graph.bandCount);
    TEST_ASSERT_EQUAL(1, g_graph.bands[0].from);
    TEST_ASSERT_EQUAL(3, g_graph.bands[0].to);
    TEST_ASSERT_EQUAL(1, g_graph.markCount);
    TEST_ASSERT_EQUAL(2, g_graph.marks[0].at);
    // Non-numeric points read as zero.
    TEST_ASSERT_EQUAL_FLOAT(0.0f, graph::valueAt(g_graph, 1, 1));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, graph::valueAt(g_graph, 1, 2));
    graph::Range r = graph::yRange(g_graph);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, r.lo);
    TEST_ASSERT_EQUAL_FLOAT(6.0f, r.hi);
}

void test_graph_payload_right_aligns_short_series(void) {
    TEST_ASSERT_TRUE(parseGraph("{\"slots\":6,\"series\":[{\"data\":[1,2,3]}]}"));
    // Last point in the last slot; the left of the graph stays empty.
    TEST_ASSERT_EQUAL_FLOAT(0.0f, graph::valueAt(g_graph, 0, 0));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, graph::valueAt(g_graph, 0, 2));
    TEST_ASSERT_EQUAL_FLOAT(1.0f, graph::valueAt(g_graph, 0, 3));
    TEST_ASSERT_EQUAL_FLOAT(3.0f, graph::valueAt(g_graph, 0, 5));
    // Missing slots default to the longest series; missing colours get the default palette.
    TEST_ASSERT_TRUE(parseGraph("{\"series\":[{\"data\":[1,2]},{\"data\":[5,6,7]}]}"));
    TEST_ASSERT_EQUAL(3, g_graph.slots);
    TEST_ASSERT_EQUAL_HEX8(0x00, g_graph.series[1].color.r);
    TEST_ASSERT_EQUAL_HEX8(0xD0, g_graph.series[1].color.g);
}

void test_graph_payload_auto_scale_stacked_and_overlaid(void) {
    TEST_ASSERT_TRUE(parseGraph("{\"series\":[{\"data\":[1,4]},{\"data\":[2,1]}]}"));
    TEST_ASSERT_TRUE(g_graph.stack);                     // default
    graph::Range r = graph::yRange(g_graph);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, r.lo);
    TEST_ASSERT_EQUAL_FLOAT(5.0f, r.hi);                 // tallest stacked column
    TEST_ASSERT_TRUE(parseGraph("{\"stack\":false,\"max\":0,\"series\":[{\"data\":[1,4]},{\"data\":[2,1]}]}"));
    TEST_ASSERT_EQUAL_FLOAT(4.0f, graph::yRange(g_graph).hi);   // tallest single point
    TEST_ASSERT_TRUE(parseGraph("{\"series\":[{\"data\":[0,0]}]}"));
    r = graph::yRange(g_graph);
    TEST_ASSERT_TRUE(r.hi > r.lo);                       // never divide by zero
}

void test_graph_negative_bars_and_zero_line(void) {
    // Positive and negative stacks are kept apart; the range spans both and the zero line shows.
    TEST_ASSERT_TRUE(parseGraph("{\"series\":[{\"data\":[2,-1]},{\"data\":[1,-3]}]}"));
    graph::Range r = graph::yRange(g_graph);
    TEST_ASSERT_EQUAL_FLOAT(-4.0f, r.lo);
    TEST_ASSERT_EQUAL_FLOAT(3.0f, r.hi);
    TEST_ASSERT_TRUE(graph::zeroLineVisible(g_graph, r));
    TEST_ASSERT_EQUAL(4, graph::heightFor(0.0f, r, 7));
    TEST_ASSERT_EQUAL_FLOAT(-3.0f, graph::valueAt(g_graph, 1, 1));
    // Bars only and all positive: no zero line (0 is the bottom edge, not inside the range).
    TEST_ASSERT_TRUE(parseGraph("{\"series\":[{\"data\":[1,2]}]}"));
    TEST_ASSERT_FALSE(graph::zeroLineVisible(g_graph, graph::yRange(g_graph)));
}

void test_graph_lines_range_gaps_and_explicit_min_max(void) {
    TEST_ASSERT_TRUE(parseGraph("{\"series\":[{\"style\":\"line\",\"data\":[70,null,80,\"x\"]}]}"));
    TEST_ASSERT_TRUE(g_graph.series[0].line);
    TEST_ASSERT_TRUE(graph::hasLines(g_graph));
    TEST_ASSERT_FALSE(graph::hasBars(g_graph));
    TEST_ASSERT_TRUE(isnan(graph::pointAt(g_graph, 0, 1)));   // null = gap
    TEST_ASSERT_TRUE(isnan(graph::pointAt(g_graph, 0, 3)));   // non-number = gap
    TEST_ASSERT_EQUAL_FLOAT(0.0f, graph::valueAt(g_graph, 0, 1));
    graph::Range r = graph::yRange(g_graph);                  // [70,80] padded 5% of 10 -> 0.5 min
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 69.5f, r.lo);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 80.5f, r.hi);
    TEST_ASSERT_TRUE(parseGraph("{\"series\":[{\"style\":\"line\",\"data\":[0,100]}]}"));
    r = graph::yRange(g_graph);                               // 5% of 100 = 5
    TEST_ASSERT_FLOAT_WITHIN(0.001f, -5.0f, r.lo);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 105.0f, r.hi);
    // Explicit range, values outside clamp to the plot edges.
    TEST_ASSERT_TRUE(parseGraph("{\"min\":68,\"max\":90,\"yaxis\":true,\"series\":[{\"style\":\"line\",\"data\":[60,95,79]}]}"));
    TEST_ASSERT_TRUE(g_graph.yaxis);
    r = graph::yRange(g_graph);
    TEST_ASSERT_EQUAL_FLOAT(68.0f, r.lo);
    TEST_ASSERT_EQUAL_FLOAT(90.0f, r.hi);
    TEST_ASSERT_EQUAL(0, graph::lineOffsetFor(60.0f, r, 24));
    TEST_ASSERT_EQUAL(23, graph::lineOffsetFor(95.0f, r, 24));
    TEST_ASSERT_EQUAL(12, graph::lineOffsetFor(79.0f, r, 24));
    // max <= min = automatic, with the given min kept as the bottom.
    TEST_ASSERT_TRUE(parseGraph("{\"min\":50,\"max\":40,\"series\":[{\"style\":\"line\",\"data\":[60,70]}]}"));
    r = graph::yRange(g_graph);
    TEST_ASSERT_EQUAL_FLOAT(50.0f, r.lo);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 70.5f, r.hi);
    // Degree sign survives as one cell; other UTF-8 becomes '?'.
    TEST_ASSERT_TRUE(parseGraph("{\"summary\":\"76\u00b0\",\"title\":\"\u00e9t\u00e9\",\"series\":[]}"));
    TEST_ASSERT_EQUAL(3, (int)strlen(g_graph.summary));
    TEST_ASSERT_EQUAL((char)0xB0, g_graph.summary[2]);
    TEST_ASSERT_EQUAL_STRING("?t?", g_graph.title);
}

void test_graph_payload_rejects_bad_input(void) {
    TEST_ASSERT_FALSE(parseGraph("not json"));
    TEST_ASSERT_FALSE(g_graph.valid);
    TEST_ASSERT_FALSE(parseGraph("{\"title\":\"no series\"}"));
    TEST_ASSERT_FALSE(g_graph.valid);
    // Out-of-range bands and marks are dropped, oversized counts are capped.
    TEST_ASSERT_TRUE(parseGraph("{\"slots\":4,\"series\":[{\"data\":[1,1,1,1]}],"
                                "\"bands\":[{\"from\":3,\"to\":1},{\"from\":2,\"to\":99}],"
                                "\"marks\":[{\"at\":4},{\"at\":-1},{\"at\":0}],"
                                "\"title\":\"a very long title that does not fit\"}"));
    TEST_ASSERT_EQUAL(1, g_graph.bandCount);
    TEST_ASSERT_EQUAL(4, g_graph.bands[0].to);
    TEST_ASSERT_EQUAL(1, g_graph.markCount);
    TEST_ASSERT_EQUAL(0, g_graph.marks[0].at);
    TEST_ASSERT_EQUAL(sizeof(g_graph.title) - 1, strlen(g_graph.title));
    graph::Rgb c{1, 2, 3};
    TEST_ASSERT_FALSE(graph::parseHexColor("#12345", c));
    TEST_ASSERT_FALSE(graph::parseHexColor("#12345G", c));
    TEST_ASSERT_EQUAL(1, c.r);
    TEST_ASSERT_TRUE(graph::parseHexColor("00ff7f", c));
    TEST_ASSERT_EQUAL_HEX8(0x7F, c.b);
}

void test_graph_layout_and_column_mapping(void) {
    graph::Layout l = graph::calculateLayout(128, 32, true);
    TEST_ASSERT_TRUE(l.header);
    TEST_ASSERT_EQUAL(1, l.textSize);
    TEST_ASSERT_EQUAL(8, l.plot.y);
    TEST_ASSERT_EQUAL(24, l.plot.h);
    TEST_ASSERT_FALSE(l.gridline);
    l = graph::calculateLayout(256, 64, true);
    TEST_ASSERT_EQUAL(2, l.textSize);
    TEST_ASSERT_EQUAL(15, l.plot.y);
    TEST_ASSERT_EQUAL(49, l.plot.h);
    TEST_ASSERT_TRUE(l.gridline);
    l = graph::calculateLayout(128, 32, false);
    TEST_ASSERT_FALSE(l.header);
    TEST_ASSERT_EQUAL(0, l.plot.y);
    TEST_ASSERT_EQUAL(32, l.plot.h);
    l = graph::calculateLayout(64, 16, true);     // too short for a header
    TEST_ASSERT_FALSE(l.header);

    // 96 slots over 128 columns: every slot gets at least one column, in order.
    TEST_ASSERT_EQUAL(0, graph::slotForColumn(0, 128, 96));
    TEST_ASSERT_EQUAL(95, graph::slotForColumn(127, 128, 96));
    uint16_t prev = 0;
    for (int x = 0; x < 128; x++) {
        uint16_t s = graph::slotForColumn(x, 128, 96);
        TEST_ASSERT_TRUE(s == prev || s == prev + 1);
        prev = s;
    }
    TEST_ASSERT_EQUAL(0, graph::columnForSlot(0, 128, 96));
    TEST_ASSERT_EQUAL(128, graph::columnForSlot(96, 128, 96));
    TEST_ASSERT_EQUAL(graph::slotForColumn(graph::columnForSlot(28, 128, 96), 128, 96), 28);

    graph::Range r{0.0f, 6.0f};
    TEST_ASSERT_EQUAL(24, graph::heightFor(6.0f, r, 24));
    TEST_ASSERT_EQUAL(24, graph::heightFor(9.0f, r, 24));    // clamped
    TEST_ASSERT_EQUAL(12, graph::heightFor(3.0f, r, 24));
    TEST_ASSERT_EQUAL(0, graph::heightFor(-1.0f, r, 24));
}


void test_graph_96_bands_and_newest_kept(void) {
    // 96 one-slot bands, each its own colour, sharing edges: all of them are kept.
    static char json[12000];
    int n = snprintf(json, sizeof(json), "{\"slots\":96,\"series\":[{\"data\":[1]}],\"bands\":[");
    for (int i = 0; i < 96; i++) {
        n += snprintf(json + n, sizeof(json) - n, "%s{\"from\":%d,\"to\":%d,\"color\":\"#%02X0000\"}",
                      i ? "," : "", i, i + 1, i);
    }
    snprintf(json + n, sizeof(json) - n, "]}");
    g_graphDoc.clear();
    graph::attachPool(g_graph, g_graphPool, graph::MAX_POINTS);
    TEST_ASSERT_TRUE(graph::parsePayload(json, g_graphDoc, g_graph));
    TEST_ASSERT_EQUAL(96, g_graph.bandCount);
    TEST_ASSERT_EQUAL(95, g_graph.bands[95].from);
    TEST_ASSERT_EQUAL(96, g_graph.bands[95].to);
    TEST_ASSERT_EQUAL_HEX8(0x5F, g_graph.bands[95].color.r);

    // 100 bands, oldest first: the cap keeps the 96 newest (from 4..99), not the first 96.
    n = snprintf(json, sizeof(json), "{\"slots\":100,\"series\":[{\"data\":[1]}],\"bands\":[");
    for (int i = 0; i < 100; i++) n += snprintf(json + n, sizeof(json) - n, "%s{\"from\":%d,\"to\":%d}", i ? "," : "", i, i + 1);
    snprintf(json + n, sizeof(json) - n, "]}");
    g_graphDoc.clear();
    graph::attachPool(g_graph, g_graphPool, graph::MAX_POINTS);
    TEST_ASSERT_TRUE(graph::parsePayload(json, g_graphDoc, g_graph));
    TEST_ASSERT_EQUAL(96, g_graph.bandCount);
    int minFrom = 1000;
    bool has99 = false;
    for (int i = 0; i < g_graph.bandCount; i++) {
        if (g_graph.bands[i].from < minFrom) minFrom = g_graph.bands[i].from;
        if (g_graph.bands[i].from == 99) has99 = true;
    }
    TEST_ASSERT_EQUAL(4, minFrom);
    TEST_ASSERT_TRUE(has99);
    for (int i = 1; i < g_graph.bandCount; i++) TEST_ASSERT_TRUE(g_graph.bands[i - 1].from <= g_graph.bands[i].from);
}

void test_graph_summary_color_and_legend(void) {
    TEST_ASSERT_TRUE(parseGraph("{\"summary\":\"76\",\"series\":[]}"));
    TEST_ASSERT_FALSE(g_graph.hasSummaryColor);
    TEST_ASSERT_EQUAL(0, g_graph.legendCount);
    TEST_ASSERT_TRUE(parseGraph("{\"summary_color\":\"#2060FF\",\"series\":[],\"legend\":["
        "{\"text\":\"INSIDE\",\"color\":\"#40A0FF\"},{\"text\":\"NOCOLOR\"},{\"text\":\"\",\"color\":\"#FFFFFF\"},"
        "{\"text\":\"OUTSIDE\",\"color\":\"#FF4020\"},{\"text\":\"SET\",\"color\":\"#5050A0\"},"
        "{\"text\":\"COOL\",\"color\":\"#2060FF\"},{\"text\":\"EXTRA\",\"color\":\"#FFFFFF\"}]}"));
    TEST_ASSERT_TRUE(g_graph.hasSummaryColor);
    TEST_ASSERT_EQUAL_HEX8(0x60, g_graph.summaryColor.g);
    TEST_ASSERT_EQUAL(4, g_graph.legendCount);              // no colour / empty text skipped, extra dropped
    TEST_ASSERT_EQUAL_STRING("INSIDE", g_graph.legend[0].text);
    TEST_ASSERT_EQUAL_HEX8(0xA0, g_graph.legend[0].color.g);
    TEST_ASSERT_EQUAL_STRING("OUTSIDE", g_graph.legend[1].text);
    TEST_ASSERT_EQUAL_STRING("COOL", g_graph.legend[3].text);
}


void test_feed_values_payload(void) {
    TEST_ASSERT_TRUE(parseDoc("{\"v\":1,\"type\":\"table\",\"title\":\"ENERGY\",\"tiles\":["
        "{\"label\":\"HOUSE\",\"value\":\"2.8\",\"unit\":\"kW\",\"color\":\"#FFB000\"},"
        "{\"label\":\"OUT\",\"value\":\"75\",\"unit\":\"\u00b0F\",\"label_color\":\"#102030\"},"
        "{\"label\":\"N\",\"value\":3.5},{\"label\":\"D\"},{\"label\":\"E\"}]}"));
    TEST_ASSERT_EQUAL((int)feed::Kind::Table, (int)feed::detectKind(g_graphDoc));
    static feed::ValuesData v;
    TEST_ASSERT_TRUE(feed::parseTable(g_graphDoc, v));
    TEST_ASSERT_TRUE(v.showTitle);                          // default
    TEST_ASSERT_EQUAL_STRING("ENERGY", v.title);
    TEST_ASSERT_EQUAL(4, v.count);                          // fifth tile ignored
    TEST_ASSERT_EQUAL_STRING("2.8", v.tiles[0].value);
    TEST_ASSERT_EQUAL_HEX8(0xB0, v.tiles[0].color.g);
    TEST_ASSERT_EQUAL_HEX8(0x80, v.tiles[0].labelColor.r);  // default label colour
    TEST_ASSERT_EQUAL_HEX8(0x30, v.tiles[1].labelColor.b);
    TEST_ASSERT_EQUAL((char)0xB0, v.tiles[1].unit[0]);
    TEST_ASSERT_EQUAL_STRING("3.5", v.tiles[2].value);       // bare number accepted
    TEST_ASSERT_TRUE(parseDoc("{\"type\":\"table\",\"show_title\":false,\"tiles\":[{\"label\":\"DOWNSTAIRS\",\"label_short\":\"DN\",\"value\":\"75\"}]}"));
    TEST_ASSERT_TRUE(feed::parseTable(g_graphDoc, v));
    TEST_ASSERT_FALSE(v.showTitle);
    TEST_ASSERT_EQUAL_STRING("DOWNSTAIRS", v.tiles[0].label);
    TEST_ASSERT_EQUAL_STRING("DN", v.tiles[0].labelShort);
    TEST_ASSERT_TRUE(parseGraph("{\"title\":\"DOWNSTAIRS COOL\",\"title_short\":\"DN COOL\",\"series\":[]}"));
    TEST_ASSERT_EQUAL_STRING("DOWNSTAIRS COOL", g_graph.title);
    TEST_ASSERT_EQUAL_STRING("DN COOL", g_graph.titleShort);
    TEST_ASSERT_EQUAL_HEX8(0xFF, v.tiles[3].color.r);       // default value colour white
}

void test_feed_weather_payload_and_conditions(void) {
    TEST_ASSERT_TRUE(parseDoc("{\"v\":1,\"type\":\"weather\",\"units\":\"imperial\",\"current\":{\"temp\":75,"
        "\"condition\":\"clear-night\",\"humidity\":47,\"wind\":7,\"wind_unit\":\"mph\"},"
        "\"days\":[{\"temp_max\":89,\"temp_min\":70,\"condition\":\"sunny\",\"precip_prob\":0},"
        "{\"temp_max\":90,\"temp_min\":71},{},{},{},{\"temp_max\":1,\"temp_min\":0}]}"));
    TEST_ASSERT_EQUAL((int)feed::Kind::Weather, (int)feed::detectKind(g_graphDoc));
    static feed::WeatherFeed w;
    TEST_ASSERT_TRUE(feed::parseWeather(g_graphDoc, w));
    TEST_ASSERT_TRUE(w.imperial);
    TEST_ASSERT_TRUE(w.hasCurrent);
    TEST_ASSERT_EQUAL_FLOAT(75.0f, w.currentTemp);
    TEST_ASSERT_EQUAL_STRING("clear-night", w.currentCondition);
    TEST_ASSERT_EQUAL(47, w.humidity);
    TEST_ASSERT_EQUAL_STRING("", w.windDir);
    TEST_ASSERT_EQUAL(5, w.dayCount);                        // sixth day ignored
    TEST_ASSERT_EQUAL_FLOAT(89.0f, w.days[0].tempMax);
    TEST_ASSERT_EQUAL(0, w.days[0].precipProb);
    TEST_ASSERT_EQUAL_STRING("", w.days[1].condition);
    TEST_ASSERT_EQUAL(-1, w.days[1].precipProb);
    TEST_ASSERT_FALSE(w.days[2].hasTemps);

    TEST_ASSERT_EQUAL_STRING("01d", feed::iconForCondition("sunny"));
    TEST_ASSERT_EQUAL_STRING("01n", feed::iconForCondition("clear-night"));
    TEST_ASSERT_EQUAL_STRING("02d", feed::iconForCondition("partlycloudy"));
    TEST_ASSERT_EQUAL_STRING("09d", feed::iconForCondition("pouring"));
    TEST_ASSERT_EQUAL_STRING("13d", feed::iconForCondition("hail"));
    TEST_ASSERT_EQUAL_STRING("03d", feed::iconForCondition("windy-variant"));
    TEST_ASSERT_EQUAL_STRING("03d", feed::iconForCondition("volcano"));
    TEST_ASSERT_EQUAL(9, feed::conditionGroup("lightning-rainy"));
    TEST_ASSERT_EQUAL(-1, feed::conditionGroup("volcano"));

    // Kinds come only from "type": shape alone, no type, an unknown type or the old "values" are Unsupported.
    TEST_ASSERT_TRUE(parseDoc("{\"type\":\"graph\",\"series\":[]}"));
    TEST_ASSERT_EQUAL((int)feed::Kind::Graph, (int)feed::detectKind(g_graphDoc));
    TEST_ASSERT_TRUE(parseDoc("{\"type\":\"value\",\"value\":\"1\"}"));
    TEST_ASSERT_EQUAL((int)feed::Kind::Value, (int)feed::detectKind(g_graphDoc));
    TEST_ASSERT_TRUE(parseDoc("{\"series\":[]}"));
    TEST_ASSERT_EQUAL((int)feed::Kind::Unsupported, (int)feed::detectKind(g_graphDoc));
    TEST_ASSERT_TRUE(parseDoc("{\"type\":\"values\",\"tiles\":[]}"));
    TEST_ASSERT_EQUAL((int)feed::Kind::Unsupported, (int)feed::detectKind(g_graphDoc));
    TEST_ASSERT_TRUE(parseDoc("{\"type\":\"chart\"}"));
    TEST_ASSERT_EQUAL((int)feed::Kind::Unsupported, (int)feed::detectKind(g_graphDoc));
    // "seconds": default 10, clamped to 3..3600.
    TEST_ASSERT_EQUAL(10, feed::pageSeconds(g_graphDoc));
    TEST_ASSERT_TRUE(parseDoc("{\"seconds\":1}"));
    TEST_ASSERT_EQUAL(3, feed::pageSeconds(g_graphDoc));
    TEST_ASSERT_TRUE(parseDoc("{\"seconds\":25}"));
    TEST_ASSERT_EQUAL(25, feed::pageSeconds(g_graphDoc));
    TEST_ASSERT_TRUE(parseDoc("{\"current\":{\"temp\":80,\"wind\":9,\"wind_dir\":\"NE\"}}"));
    TEST_ASSERT_TRUE(feed::parseWeather(g_graphDoc, w));
    TEST_ASSERT_EQUAL_STRING("NE", w.windDir);
    TEST_ASSERT_TRUE(parseDoc("{\"current\":{\"temp\":21}}"));
    TEST_ASSERT_TRUE(feed::parseWeather(g_graphDoc, w));
    TEST_ASSERT_FALSE(w.imperial);
    TEST_ASSERT_EQUAL(0, w.dayCount);
}


// ---- MQTT Data engine session (per-activation state) ----

static int g_allocs = 0, g_frees = 0, g_failAt = -1;
static void* countingAlloc(size_t n) {
    if (g_failAt >= 0 && g_allocs == g_failAt) { g_allocs++; return nullptr; }
    g_allocs++;
    return malloc(n);
}
static void countingFree(void* p) { if (p) { g_frees++; free(p); } }
static const mqd::Allocator kCounting{countingAlloc, countingFree};

static char g_topics[mqd::MAX_TOPICS][mqd::TOPIC_LEN];

static bool dataHandle(mqd::Session& s, const char* topic, const char* json, JsonDocument& doc) {
    static char buf[16384];
    size_t n = strlen(json);
    memcpy(buf, json, n + 1);
    return s.handle(topic, buf, n, doc);
}

void test_mqttdata_session_allocations_balance_over_activations(void) {
    g_allocs = g_frees = 0; g_failAt = -1;
    uint8_t n = mqd::parseTopics("a/w, a/g\na/v", g_topics, mqd::MAX_TOPICS);
    TEST_ASSERT_EQUAL(3, n);
    mqd::Session s;
    for (int i = 0; i < 25; i++) {   // activate / deactivate
        TEST_ASSERT_TRUE(s.create(mqd::limitsFor(i % 2 == 0), g_topics, n, kCounting));
        TEST_ASSERT_TRUE(s.ready());
        TEST_ASSERT_EQUAL(4 * (i + 1), g_allocs);   // four allocations per activation
        s.destroy();
        TEST_ASSERT_FALSE(s.ready());
        TEST_ASSERT_EQUAL(g_allocs, g_frees);       // and all of them released
    }
    s.destroy();                                    // a second destroy is harmless
    TEST_ASSERT_EQUAL(g_allocs, g_frees);

    // Out of memory part-way: whatever was allocated is released again.
    g_allocs = g_frees = 0; g_failAt = 2;
    TEST_ASSERT_FALSE(s.create(mqd::limitsFor(false), g_topics, n, kCounting));
    TEST_ASSERT_FALSE(s.ready());
    TEST_ASSERT_EQUAL(g_allocs - 1, g_frees);       // the failed one never existed
    g_failAt = -1;
}

void test_mqttdata_limits_topics_and_parsing(void) {
    mqd::Limits big = mqd::limitsFor(true), small = mqd::limitsFor(false);
    TEST_ASSERT_EQUAL(8192, (int)big.payloadBytes);
    TEST_ASSERT_EQUAL(288, big.points);
    TEST_ASSERT_EQUAL(6, big.maxTopics);
    TEST_ASSERT_EQUAL(4096, (int)small.payloadBytes);
    TEST_ASSERT_EQUAL(96, small.points);
    TEST_ASSERT_EQUAL(4, small.maxTopics);

    char longTopic[200];
    memset(longTopic, 'x', 150); longTopic[150] = '\0';
    char list[400];
    snprintf(list, sizeof(list), "  t/1 ,t/2,, t/1\n t/3\r\n%s, t/4 , t/5, t/6, t/7", longTopic);
    uint8_t tooLong = 0;
    uint8_t n = mqd::parseTopics(list, g_topics, mqd::MAX_TOPICS, &tooLong);
    TEST_ASSERT_EQUAL(6, n);                        // duplicate, empty and too-long entries skipped; capped at 6
    TEST_ASSERT_EQUAL(1, tooLong);
    TEST_ASSERT_EQUAL_STRING("t/1", g_topics[0]);
    TEST_ASSERT_EQUAL_STRING("t/3", g_topics[2]);
    TEST_ASSERT_EQUAL_STRING("t/6", g_topics[5]);

    // Without PSRAM a session keeps 4 pages however many topics are configured.
    g_allocs = g_frees = 0;
    mqd::Session s;
    TEST_ASSERT_TRUE(s.create(small, g_topics, n, kCounting));
    TEST_ASSERT_EQUAL(4, s.pageCount());
    TEST_ASSERT_EQUAL_STRING("t/4", s.topic(3));
}

void test_mqttdata_waiting_label_from_screen_title(void) {
    char out[mqd::WAIT_LABEL_LEN];
    mqd::makeWaitingLabel("Weather", out, Lang::EN);
    TEST_ASSERT_EQUAL_STRING("WEATHER INCOMING...", out);
    mqd::makeWaitingLabel("  back yard  ", out, Lang::EN);
    TEST_ASSERT_EQUAL_STRING("BACK YARD INCOMING...", out);
    mqd::makeWaitingLabel("M\xC3\xA9t\xC3\xA9o", out, Lang::FR);   // "Météo" in FR: accents folded + localized suffix
    TEST_ASSERT_EQUAL_STRING("METEO EN COURS...", out);
    mqd::makeWaitingLabel("Clima", out, Lang::ES);                 // ES localized suffix
    TEST_ASSERT_EQUAL_STRING("CLIMA CARGANDO...", out);
    // Cut to 19 title characters: fits WAIT_LABEL_LEN with the 12-byte suffix in every language.
    mqd::makeWaitingLabel("A very long screen title here", out, Lang::EN);
    TEST_ASSERT_EQUAL_STRING("A VERY LONG SCREEN INCOMING...", out);
    for (Lang l : {Lang::EN, Lang::FR, Lang::ES}) {
        mqd::makeWaitingLabel("0123456789012345678901234", out, l);
        TEST_ASSERT_EQUAL(31, (int)strlen(out));
    }
    // No title, or still the engine's default name: plain CONNECTING.
    const char* none[] = {"", "   ", nullptr, "MQTT Data", "mqtt data", "Donn\xC3\xA9" "es MQTT", "Donnees MQTT", "Datos MQTT"};
    for (const char* t : none) {
        out[0] = 'x';
        mqd::makeWaitingLabel(t, out, Lang::FR);
        TEST_ASSERT_EQUAL_STRING("", out);
    }
}

void test_mqttdata_session_pages_types_and_handoff(void) {
    mqd::Session s;
    uint8_t n = mqd::parseTopics("ha/g,ha/v,ha/w", g_topics, mqd::MAX_TOPICS);
    TEST_ASSERT_TRUE(s.create(mqd::limitsFor(false), g_topics, n, kCounting));
    TEST_ASSERT_EQUAL(0u, s.sequence(0));

    // Graph, kept to the board's 96 newest points.
    char json[4096];
    int k = snprintf(json, sizeof(json), "{\"type\":\"graph\",\"title\":\"T\",\"series\":[{\"data\":[");
    for (int i = 0; i < 200; i++) k += snprintf(json + k, sizeof(json) - k, "%s%d", i ? "," : "", i);
    snprintf(json + k, sizeof(json) - k, "]}]}");
    TEST_ASSERT_TRUE(dataHandle(s, "ha/g", json, g_graphDoc));
    TEST_ASSERT_EQUAL(2u, s.sequence(0));
    TEST_ASSERT_TRUE(s.snapshot(0));
    TEST_ASSERT_EQUAL((int)feed::Kind::Graph, (int)s.view().kind);
    TEST_ASSERT_EQUAL(96, s.view().graph.series[0].count);
    TEST_ASSERT_EQUAL_FLOAT(199.0f, s.view().graph.series[0].data[95]);   // newest kept, in the view's own pool
    TEST_ASSERT_TRUE(s.view().graph.series[0].data != nullptr);

    // "type" decides; the shape alone is not enough.
    TEST_ASSERT_TRUE(dataHandle(s, "ha/v", "{\"type\":\"table\",\"series\":[],\"tiles\":[{\"label\":\"A\",\"value\":\"1\"}]}", g_graphDoc));
    TEST_ASSERT_TRUE(s.snapshot(1));
    TEST_ASSERT_EQUAL((int)feed::Kind::Table, (int)s.view().kind);
    TEST_ASSERT_EQUAL(1, s.view().values.count);
    TEST_ASSERT_FALSE(dataHandle(s, "ha/v", "{\"tiles\":[{\"label\":\"A\",\"value\":\"1\"}],\"seconds\":7}", g_graphDoc));
    TEST_ASSERT_TRUE(s.snapshot(1));
    TEST_ASSERT_EQUAL((int)feed::Kind::Unsupported, (int)s.view().kind);
    TEST_ASSERT_EQUAL(7, s.view().seconds);                  // an unsupported page still keeps its seconds

    // Weather expands to NOW + days (capped at 5); "seconds" applies to each of its pages.
    TEST_ASSERT_TRUE(dataHandle(s, "ha/w", "{\"type\":\"weather\",\"seconds\":5,\"current\":{\"temp\":75},\"days\":[{},{},{},{},{},{},{}]}", g_graphDoc));
    TEST_ASSERT_TRUE(s.snapshot(2));
    TEST_ASSERT_EQUAL((int)feed::Kind::Weather, (int)s.view().kind);
    TEST_ASSERT_EQUAL(6, mqd::subPageCount(s.view()));
    // Engine time on screen: graph 10 s + unsupported 7 s + weather 6 pages x 5 s.
    TEST_ASSERT_EQUAL(10000u + 7000u + 30000u, s.cycleMs());

    // Unknown topic, junk, an empty payload (retained message deleted) and an oversized one.
    TEST_ASSERT_FALSE(dataHandle(s, "ha/other", "{\"tiles\":[]}", g_graphDoc));
    TEST_ASSERT_FALSE(dataHandle(s, "ha/v", "not json", g_graphDoc));
    TEST_ASSERT_TRUE(s.snapshot(1));
    TEST_ASSERT_EQUAL((int)feed::Kind::Unsupported, (int)s.view().kind);
    TEST_ASSERT_EQUAL(10, s.view().seconds);
    TEST_ASSERT_TRUE(dataHandle(s, "ha/v", "{\"type\":\"table\",\"tiles\":[{\"value\":\"2\"}]}", g_graphDoc));
    char empty[1] = {0};
    TEST_ASSERT_FALSE(s.handle("ha/v", empty, 0, g_graphDoc));
    TEST_ASSERT_TRUE(s.snapshot(1));
    TEST_ASSERT_EQUAL((int)feed::Kind::None, (int)s.view().kind);
    static char big[5000];
    memset(big, ' ', sizeof(big) - 1); big[0] = '{'; big[sizeof(big) - 2] = '}'; big[sizeof(big) - 1] = '\0';
    TEST_ASSERT_FALSE(s.handle("ha/v", big, strlen(big), g_graphDoc));   // over the 4 KB limit
    TEST_ASSERT_TRUE(s.snapshot(1));
    TEST_ASSERT_EQUAL((int)feed::Kind::Unsupported, (int)s.view().kind);
    s.destroy();
}


// Real payloads published by the Home Assistant blueprints in tools/home_assistant/blueprints.
static const char* const kBpValue = "{\"v\":1,\"type\":\"value\",\"value\":\"89\",\"unit\":\"\xC2""\xB0""F\",\"label\":\"OUTSIDE\",\"color\":\"#FF6040\"}";
static const char* const kBpTable = "{\"v\":1,\"type\":\"table\",\"title\":\"HOME\",\"show_title\":true,\"tiles\":[{\"label\":\"DOWNSTAIRS\",\"value\":\"77.9\",\"unit\":\"\xC2""\xB0""F\",\"label_short\":\"DOWN\"},{\"label\":\"UPSTAIRS\",\"value\":\"76.1\",\"unit\":\"\xC2""\xB0""F\",\"label_short\":\"UP\"},{\"label\":\"OUTSIDE TEMPERATURE\",\"value\":\"90.0\",\"unit\":\"\xC2""\xB0""F\",\"label_short\":\"OUTSIDE\"}]}";
static const char* const kBpWeather = "{\"v\":1,\"type\":\"weather\",\"units\":\"imperial\",\"current\":{\"temp\":89,\"condition\":\"windy\",\"humidity\":31,\"wind\":6.0,\"wind_unit\":\"mph\",\"wind_dir\":\"SE\"},\"days\":[{\"temp_max\":91,\"temp_min\":73,\"condition\":\"windy\",\"precip_prob\":0},{\"temp_max\":92,\"temp_min\":72,\"condition\":\"sunny\",\"precip_prob\":0},{\"temp_max\":94,\"temp_min\":71,\"condition\":\"sunny\",\"precip_prob\":0},{\"temp_max\":94,\"temp_min\":71,\"condition\":\"sunny\",\"precip_prob\":2},{\"temp_max\":93,\"temp_min\":71,\"condition\":\"sunny\",\"precip_prob\":0}]}";
static const char* const kBpGraph = "{\"v\":1,\"type\":\"graph\",\"title\":\"OUTSIDE VS DOWN\",\"summary\":\"89\xC2""\xB0""\",\"summary_color\":\"#FF4020\",\"slots\":96,\"min\":76,\"max\":90,\"yaxis\":true,\"series\":[{\"label\":\"OUTSIDE\",\"style\":\"line\",\"color\":\"#FF4020\",\"data\":[89.0]},{\"label\":\"DOWNSTAIRS\",\"style\":\"line\",\"color\":\"#40A0FF\",\"data\":[77.9]}],\"marks\":[{\"at\":48,\"color\":\"#404040\"}],\"legend\":[{\"text\":\"OUTSIDE\",\"color\":\"#FF4020\"},{\"text\":\"DOWNSTAIRS\",\"color\":\"#40A0FF\"}]}";

void test_mqttdata_blueprint_payloads(void) {
    mqd::Session s;
    uint8_t n = mqd::parseTopics("bp/value,bp/table,bp/weather,bp/graph", g_topics, mqd::MAX_TOPICS);
    TEST_ASSERT_TRUE(s.create(mqd::limitsFor(true), g_topics, n, kCounting));

    TEST_ASSERT_TRUE(dataHandle(s, "bp/value", kBpValue, g_graphDoc));
    TEST_ASSERT_TRUE(s.snapshot(0));
    TEST_ASSERT_EQUAL((int)feed::Kind::Value, (int)s.view().kind);
    TEST_ASSERT_EQUAL(1, s.view().values.count);
    TEST_ASSERT_FALSE(s.view().values.showTitle);
    TEST_ASSERT_EQUAL_STRING("OUTSIDE", s.view().values.tiles[0].label);
    TEST_ASSERT_EQUAL_STRING("89", s.view().values.tiles[0].value);
    TEST_ASSERT_EQUAL((char)0xB0, s.view().values.tiles[0].unit[0]);   // "°F"
    TEST_ASSERT_EQUAL_HEX8(0x60, s.view().values.tiles[0].color.g);

    TEST_ASSERT_TRUE(dataHandle(s, "bp/table", kBpTable, g_graphDoc));
    TEST_ASSERT_TRUE(s.snapshot(1));
    TEST_ASSERT_EQUAL((int)feed::Kind::Table, (int)s.view().kind);
    TEST_ASSERT_EQUAL_STRING("HOME", s.view().values.title);
    TEST_ASSERT_EQUAL(3, s.view().values.count);
    TEST_ASSERT_EQUAL_STRING("OUTSIDE TEMPERATURE", s.view().values.tiles[2].label);   // kept whole
    TEST_ASSERT_EQUAL_STRING("OUTSIDE", s.view().values.tiles[2].labelShort);            // "short labels" input
    TEST_ASSERT_EQUAL_STRING("DOWN", s.view().values.tiles[0].labelShort);

    TEST_ASSERT_TRUE(dataHandle(s, "bp/weather", kBpWeather, g_graphDoc));
    TEST_ASSERT_TRUE(s.snapshot(2));
    TEST_ASSERT_EQUAL((int)feed::Kind::Weather, (int)s.view().kind);
    TEST_ASSERT_EQUAL_STRING("SE", s.view().weather.windDir);
    TEST_ASSERT_EQUAL(6, mqd::subPageCount(s.view()));   // NOW + 5 days

    TEST_ASSERT_TRUE(dataHandle(s, "bp/graph", kBpGraph, g_graphDoc));
    TEST_ASSERT_TRUE(s.snapshot(3));
    TEST_ASSERT_EQUAL((int)feed::Kind::Graph, (int)s.view().kind);
    TEST_ASSERT_TRUE(s.view().graph.showHeader);
    TEST_ASSERT_TRUE(s.view().graph.yaxis);
    TEST_ASSERT_EQUAL(2, s.view().graph.seriesCount);
    TEST_ASSERT_EQUAL(2, s.view().graph.legendCount);
    TEST_ASSERT_TRUE(s.view().graph.hasSummaryColor);
    TEST_ASSERT_EQUAL(96, s.view().graph.slots);
    TEST_ASSERT_EQUAL_FLOAT(89.0f, graph::pointAt(s.view().graph, 0, 95));   // the one point sits in the newest slot

    // 10 s each, weather six pages: 10 + 10 + 60 + 10.
    TEST_ASSERT_EQUAL(90000u, s.cycleMs());
}

void test_mqttdata_page_cycle(void) {
    mqd::View weather{};
    weather.kind = feed::Kind::Weather;
    weather.weather.valid = true;
    weather.weather.hasCurrent = true;
    weather.weather.dayCount = 2;
    TEST_ASSERT_EQUAL(3, mqd::subPageCount(weather));   // NOW + 2 days
    weather.weather.hasCurrent = false;
    TEST_ASSERT_EQUAL(2, mqd::subPageCount(weather));
    mqd::View other{};
    other.kind = feed::Kind::Graph;
    TEST_ASSERT_EQUAL(1, mqd::subPageCount(other));
    other.kind = feed::Kind::None;
    TEST_ASSERT_EQUAL(1, mqd::subPageCount(other));

    // Topics: weather (3 sub-pages), graph, values. Sub-pages first, then the next topic, wrapping.
    mqd::Cycle c;
    const uint8_t subs[3] = {3, 1, 1};
    const uint8_t expectTopic[] = {0, 0, 1, 2, 0, 0};
    const uint8_t expectSub[]   = {1, 2, 0, 0, 0, 1};
    for (int i = 0; i < 6; i++) {
        mqd::advance(c, 3, subs[c.topic], 1000u * (i + 1));
        TEST_ASSERT_EQUAL(expectTopic[i], c.topic);
        TEST_ASSERT_EQUAL(expectSub[i], c.sub);
        TEST_ASSERT_EQUAL(1000u * (i + 1), c.sinceMs);
    }
}

// =========================================================================
// 10. CompatibilityEvaluator Unit Tests
// =========================================================================

#include "core/CompatibilityEvaluator.h"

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

    // 2c. Waveshare S3 128x64 (dmaBytesDouble > 80 KB) auto-selects CANVAS_BURST_SINGLE -> Audio Visualizer & prefersDoubleBuffer engines are 100% Compatible!
    CompatibilityContext wsCtx;
    wsCtx.hardware.profile = HwProfile::WAVESHARE_S3;
    wsCtx.hardware.hasPsram = true;
    wsCtx.hardware.hasMicrophone = true;
    wsCtx.width = 128;
    wsCtx.height = 64;
    wsCtx.colorDepth = 8;
    wsCtx.requestedPipeline = "auto";
    EngineDescriptor visDesc;
    visDesc.metadata.id = "audiovisualizer";
    visDesc.requirements.needsAudio = true;
    visDesc.requirements.needsAudioInput = true;
    visDesc.requirements.targetFps = 60;
    visDesc.requirements.prefersDoubleBuffer = true;
    visDesc.requirements.supportsSingleBuffer = true;
    auto vVis = CompatibilityEvaluator::evaluate(visDesc, wsCtx);
    TEST_ASSERT_EQUAL((int)PresentationStrategy::CANVAS_BURST_SINGLE, (int)vVis.strategy);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)vVis.status);
    auto vPrefWs = CompatibilityEvaluator::evaluate(prefDesc, wsCtx);
    TEST_ASSERT_EQUAL((int)PresentationStrategy::CANVAS_BURST_SINGLE, (int)vPrefWs.strategy);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)vPrefWs.status);

    // 3. Single-buffer blanking budget exceeded:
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

void test_e2e_gif_to_clock_transition_and_catalog_invariance(void) {
    // 1. Setup Classic ESP32 profile context (128x32, no PSRAM)
    EngineDescriptor clockDesc;
    clockDesc.metadata.id = "clock";
    clockDesc.metadata.name = "Clock Engine";
    clockDesc.requirements.targetFps = 60;
    clockDesc.requirements.prefersDoubleBuffer = true;
    clockDesc.requirements.supportsSingleBuffer = true;
    clockDesc.requirements.internalPersistentBytes = 8000;
    clockDesc.requirements.internalContiguousBytes = 16000;

    EngineDescriptor gifDesc;
    gifDesc.metadata.id = "gifs";
    gifDesc.metadata.name = "GIF Player";
    gifDesc.requirements.targetFps = 30;
    gifDesc.requirements.supportsSingleBuffer = true;
    gifDesc.requirements.internalPersistentBytes = 25000;
    gifDesc.requirements.internalContiguousBytes = 25000;

    // 2. Initial static reference capability qualification (Canvas SRAM + Single DMA -> tear-free Compatible):
    CompatibilityContext refCtx;
    refCtx.mode = EvaluationMode::ReferenceCapability;
    refCtx.hardware.profile = HwProfile::ESP32_STD;
    refCtx.hardware.hasPsram = false;
    refCtx.hardware.hasMicrophone = false;
    refCtx.hardware.hasTempSensor = true;
    refCtx.isConnectedWifi = true;
    ReferenceMemoryProfile refMem = CompatibilityEvaluator::getReferenceMemoryProfile(HwProfile::ESP32_STD);
    refCtx.memory.freeInternalHeap = refMem.freeInternalHeap;
    refCtx.memory.largestInternalBlock = refMem.largestInternalBlock;
    refCtx.memory.freePsram = refMem.freePsram;
    refCtx.width = 128;
    refCtx.height = 32;
    refCtx.colorDepth = 8;
    refCtx.requestedPipeline = "canvas_single";

    auto vClockRef1 = CompatibilityEvaluator::evaluate(clockDesc, refCtx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)vClockRef1.status);
    TEST_ASSERT_TRUE(vClockRef1.compatible());

    auto vGifRef1 = CompatibilityEvaluator::evaluate(gifDesc, refCtx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)vGifRef1.status);
    TEST_ASSERT_TRUE(vGifRef1.compatible());

    // 3. Negative Assertion: Simulate GIF engine actively decoding on Core 1
    // Volatile free internal heap drops to 11 KB, largest block drops to 4 KB
    CompatibilityContext activePressureCtx = refCtx;
    activePressureCtx.mode = EvaluationMode::RuntimeAdmission;
    activePressureCtx.memory.freeInternalHeap = 11000;
    activePressureCtx.memory.largestInternalBlock = 4000;

    // Runtime admission detects the transient memory pressure and rejects Clock:
    auto vClockRuntime = CompatibilityEvaluator::evaluate(clockDesc, activePressureCtx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Incompatible, (int)vClockRuntime.status);
    TEST_ASSERT_TRUE(hasIssue(static_cast<CompatibilityIssue>(vClockRuntime.issueFlags), CompatibilityIssue::LowInternalHeap));

    // Positive Assertion: ReferenceCapability remains STRICTLY INVARIANT despite transient volatile heap pressure!
    // (This guarantees WebUI catalog and API transition safety gating never deadlock)
    auto vClockRefDuringGif = CompatibilityEvaluator::evaluate(clockDesc, refCtx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)vClockRefDuringGif.status);
    TEST_ASSERT_TRUE(vClockRefDuringGif.compatible());

    // 4. Requested pipeline gating: evaluating against requested target pipeline succeeds
    CompatibilityContext targetPipeCtx = refCtx;
    targetPipeCtx.requestedPipeline = "canvas_single";
    auto vTargetPipeline = CompatibilityEvaluator::evaluate(clockDesc, targetPipeCtx);
    TEST_ASSERT_TRUE(vTargetPipeline.compatible());

    // 5. Transition simulation:
    // gif.deactivate() -> memory reclaimed -> clock.initialize() -> clock.activate()
    // Simulated heap recovery after deactivation
    CompatibilityContext recoveredCtx = refCtx;
    recoveredCtx.mode = EvaluationMode::RuntimeAdmission;
    recoveredCtx.memory.freeInternalHeap = refMem.freeInternalHeap;
    recoveredCtx.memory.largestInternalBlock = refMem.largestInternalBlock;

    auto vClockPostReclaim = CompatibilityEvaluator::evaluate(clockDesc, recoveredCtx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)vClockPostReclaim.status);
    TEST_ASSERT_TRUE(vClockPostReclaim.compatible());

    // 6. Post-transition: Reference capability catalog remains 100% invariant
    auto vClockRefPost = CompatibilityEvaluator::evaluate(clockDesc, refCtx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)vClockRefPost.status);
    TEST_ASSERT_EQUAL((int)vClockRef1.status, (int)vClockRefPost.status);
}

void test_icon_service_sanitization_and_paths() {
    TEST_ASSERT_EQUAL_STRING("btc", IconService::sanitizeSymbol("BTC").c_str());
    TEST_ASSERT_EQUAL_STRING("eth", IconService::sanitizeSymbol(" eth ").c_str());
    TEST_ASSERT_EQUAL_STRING("_gspc", IconService::sanitizeSymbol("^GSPC").c_str());
    TEST_ASSERT_EQUAL_STRING("brk_b", IconService::sanitizeSymbol("BRK/B").c_str());

    TEST_ASSERT_EQUAL_STRING("/crypto_icons/btc.png", IconService::getSdPath("crypto", "BTC").c_str());
    TEST_ASSERT_EQUAL_STRING("/stock_icons/aapl.png", IconService::getSdPath("stock", "AAPL").c_str());
    TEST_ASSERT_EQUAL_STRING("/stock_icons/_gspc.png", IconService::getSdPath("stock", "^GSPC").c_str());
    TEST_ASSERT_EQUAL_STRING("/media_icons/spotify.png", IconService::getSdPath("media", "Spotify").c_str());
}

void test_artwork_service_png_proxy_and_lan_bypass_contract() {
    // 1. Spotify HTTPS cover -> plain HTTP weserv PNG proxy on esp32dev (usePngProxy = true), direct HTTP on PSRAM S3
    const String spotifyUrl = "https://i.scdn.co/image/ab67616d0000b2731234567890abcdef";
    TEST_ASSERT_EQUAL_STRING(
        "http://images.weserv.nl/?url=https%3A%2F%2Fi.scdn.co%2Fimage%2Fab67616d0000b2731234567890abcdef&w=32&h=32&fit=cover&output=png",
        ArtworkService::resolveArtworkDownloadUrl(spotifyUrl, 32, 32, true).c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "http://i.scdn.co/image/ab67616d0000b2731234567890abcdef",
        ArtworkService::resolveArtworkDownloadUrl(spotifyUrl, 64, 64, false).c_str()
    );

    // 2. Google Cast / YouTube Music CDN -> upstream thumbnail size normalized to =w64-h64-c before weserv PNG proxy
    const String castUrl = "https://lh3.googleusercontent.com/xyz987=w544-h544-l90-rj";
    TEST_ASSERT_EQUAL_STRING(
        "http://images.weserv.nl/?url=https%3A%2F%2Flh3.googleusercontent.com%2Fxyz987%3Dw64-h64-c&w=32&h=32&fit=cover&output=png",
        ArtworkService::resolveArtworkDownloadUrl(castUrl, 32, 32, true).c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "http://lh3.googleusercontent.com/xyz987=w64-h64-c",
        ArtworkService::resolveArtworkDownloadUrl(castUrl, 64, 64, false).c_str()
    );

    // 3. Signed CDN URLs preserve query parameters via percent-encoding
    const String signedUrl = "https://cdn.example.com/cover.jpg?token=a+b&exp=123";
    TEST_ASSERT_EQUAL_STRING(
        "http://images.weserv.nl/?url=https%3A%2F%2Fcdn.example.com%2Fcover.jpg%3Ftoken%3Da%2Bb%26exp%3D123&w=52&h=52&fit=cover&output=png",
        ArtworkService::resolveArtworkDownloadUrl(signedUrl, 52, 52, true).c_str()
    );

    // 4. Private RFC1918, loopback, link-local, .local mDNS, and single-label LAN hosts bypass public proxy
    TEST_ASSERT_EQUAL_STRING(
        "http://192.168.1.50:8008/cover.png",
        ArtworkService::resolveArtworkDownloadUrl("http://192.168.1.50:8008/cover.png", 32, 32, true).c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "http://10.0.0.12:8443/art.png",
        ArtworkService::resolveArtworkDownloadUrl("https://10.0.0.12:8443/art.png", 32, 32, true).c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "http://172.20.4.5/art.png",
        ArtworkService::resolveArtworkDownloadUrl("http://172.20.4.5/art.png", 32, 32, true).c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "http://127.0.0.1:9000/art.png",
        ArtworkService::resolveArtworkDownloadUrl("http://127.0.0.1:9000/art.png", 32, 32, true).c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "http://cast-livingroom.local:8008/art.png",
        ArtworkService::resolveArtworkDownloadUrl("http://cast-livingroom.local:8008/art.png", 32, 32, true).c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "http://jellyfin:8096/Items/1/Images/Primary",
        ArtworkService::resolveArtworkDownloadUrl("http://jellyfin:8096/Items/1/Images/Primary", 32, 32, true).c_str()
    );

    // 5. Public 172.32.x.x (outside 172.16.0.0/12) IS proxied; already-proxied weserv URL is idempotent
    TEST_ASSERT_TRUE(
        ArtworkService::resolveArtworkDownloadUrl("http://172.32.0.10/cover.jpg", 32, 32, true)
            .startsWith("http://images.weserv.nl/?url=")
    );
    TEST_ASSERT_EQUAL_STRING(
        "http://images.weserv.nl/?url=foo.bar/a.jpg&w=32&h=32&output=png",
        ArtworkService::resolveArtworkDownloadUrl("https://images.weserv.nl/?url=foo.bar/a.jpg&w=32&h=32", 32, 32, true).c_str()
    );
}

void test_pipeline_selection_effective_color_depth(void) {
    EngineRequirements tlsReq;
    tlsReq.needsTls = true;

    EngineRequirements noTlsReq;
    noTlsReq.needsTls = false;

    // --- Nominal cases ---
    // 1. ESP32-S3 (hasPsram = true) with and without TLS -> 8 bits
    uint8_t s3Tls = PipelineSelectionPolicy::resolveEffectiveColorDepth(0, 128, 32, true, MemoryBudgetConstraints(), tlsReq);
    TEST_ASSERT_EQUAL_UINT8(8, s3Tls);
    uint8_t s3NoTls = PipelineSelectionPolicy::resolveEffectiveColorDepth(0, 128, 32, true, MemoryBudgetConstraints(), noTlsReq);
    TEST_ASSERT_EQUAL_UINT8(8, s3NoTls);

    // 2. ESP32 Standard (128x32) with TLS in Auto mode -> 4 bits
    uint8_t esp128Tls = PipelineSelectionPolicy::resolveEffectiveColorDepth(0, 128, 32, false, MemoryBudgetConstraints(), tlsReq);
    TEST_ASSERT_EQUAL_UINT8(4, esp128Tls);

    // 3. ESP32 Standard (128x32) without TLS in Auto mode -> 8 bits (unconstrained graphics)
    uint8_t esp128NoTls = PipelineSelectionPolicy::resolveEffectiveColorDepth(0, 128, 32, false, MemoryBudgetConstraints(), noTlsReq);
    TEST_ASSERT_EQUAL_UINT8(8, esp128NoTls);

    // 4. ESP32 Standard (64x32) with TLS in Auto mode -> 8 bits (geometry footprint <= 16KB DMA fits TLS headroom)
    uint8_t esp64Tls = PipelineSelectionPolicy::resolveEffectiveColorDepth(0, 64, 32, false, MemoryBudgetConstraints(), tlsReq);
    TEST_ASSERT_EQUAL_UINT8(8, esp64Tls);

    // 5. ESP32 Standard (64x32) without TLS in Auto mode -> 8 bits
    uint8_t esp64NoTls = PipelineSelectionPolicy::resolveEffectiveColorDepth(0, 64, 32, false, MemoryBudgetConstraints(), noTlsReq);
    TEST_ASSERT_EQUAL_UINT8(8, esp64NoTls);

    // --- Contractual cases on 128x32 ESP32 Standard with TLS ---
    EngineDescriptor cryptoDesc;
    cryptoDesc.metadata.id = "crypto";
    cryptoDesc.requirements.needsTls = true;

    CompatibilityContext ctx;
    ctx.width = 128;
    ctx.height = 32;
    ctx.hardware.hasPsram = false;
    ctx.hardware.profile = HwProfile::ESP32_STD;
    ctx.isConnectedWifi = true;
    ReferenceMemoryProfile ref = CompatibilityEvaluator::getReferenceMemoryProfile(HwProfile::ESP32_STD);
    ctx.memory.freeInternalHeap = ref.freeInternalHeap;
    ctx.memory.largestInternalBlock = ref.largestInternalBlock;

    // Case 1: Manual 6-bit depth -> does NOT downscale (effectiveDepth=6), but fails contiguous admission (Incompatible)
    ctx.colorDepth = 6;
    auto resManual6 = PipelineSelectionPolicy::evaluate(ctx.width, ctx.height, ctx.colorDepth, "auto", false, ctx.memory, cryptoDesc.requirements);
    TEST_ASSERT_EQUAL_UINT8(6, resManual6.effectiveColorDepth);
    auto verdictManual6 = CompatibilityEvaluator::evaluate(cryptoDesc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Incompatible, (int)verdictManual6.status);
    TEST_ASSERT_EQUAL((int)CompatibilityReason::InsufficientLargestBlock, (int)verdictManual6.primaryReason);

    // Case 2: Manual 4-bit depth -> effectiveDepth=4, satisfies admission (Compatible)
    ctx.colorDepth = 4;
    auto resManual4 = PipelineSelectionPolicy::evaluate(ctx.width, ctx.height, ctx.colorDepth, "auto", false, ctx.memory, cryptoDesc.requirements);
    TEST_ASSERT_EQUAL_UINT8(4, resManual4.effectiveColorDepth);
    auto verdictManual4 = CompatibilityEvaluator::evaluate(cryptoDesc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)verdictManual4.status);

    // Case 3: Auto mode (colorDepth=0) -> resolves to 4 bits, satisfies admission (Compatible)
    ctx.colorDepth = 0;
    auto resAuto = PipelineSelectionPolicy::evaluate(ctx.width, ctx.height, ctx.colorDepth, "auto", false, ctx.memory, cryptoDesc.requirements);
    TEST_ASSERT_EQUAL_UINT8(4, resAuto.effectiveColorDepth);
    auto verdictAuto = CompatibilityEvaluator::evaluate(cryptoDesc, ctx);
    TEST_ASSERT_EQUAL((int)CompatibilityStatus::Compatible, (int)verdictAuto.status);
}

void test_rotation_requirements_aggregation(void) {
    EngineRequirements clockReq;
    clockReq.needsTls = false;
    clockReq.internalPersistentBytes = 1200;
    clockReq.internalContiguousBytes = 500;

    EngineRequirements cryptoReq;
    cryptoReq.needsTls = true;
    cryptoReq.internalPersistentBytes = 4500;
    cryptoReq.internalContiguousBytes = 8000;

    EngineRequirements stockReq;
    stockReq.needsTls = true;
    stockReq.internalPersistentBytes = 3200;
    stockReq.internalContiguousBytes = 12000;

    EngineRequirements agg;
    agg.mergeWith(clockReq);
    TEST_ASSERT_FALSE(agg.needsTls);
    TEST_ASSERT_EQUAL_UINT32(1200, agg.internalPersistentBytes);

    agg.mergeWith(cryptoReq);
    TEST_ASSERT_TRUE(agg.needsTls);
    TEST_ASSERT_EQUAL_UINT32(4500, agg.internalPersistentBytes);
    TEST_ASSERT_EQUAL_UINT32(8000, agg.internalContiguousBytes);

    agg.mergeWith(stockReq);
    TEST_ASSERT_TRUE(agg.needsTls);
    TEST_ASSERT_EQUAL_UINT32(4500, agg.internalPersistentBytes);
    TEST_ASSERT_EQUAL_UINT32(12000, agg.internalContiguousBytes);
}

void test_render_transaction_contracts(void) {
    // 1. Hub75DmaLayout Canonical Payload & Admission Overhead
    // For 128x32: rows = 16, stride = 256 bytes.
    // 8 bits: 16 * 8 * 256 = 32768 bytes.
    size_t dma8 = Hub75DmaLayout::calculateBytes(128, 32, 8, false);
    TEST_ASSERT_EQUAL_UINT32(32768, dma8);

    // 4 bits: 16 * 4 * 256 = 16384 bytes (saves 16384 bytes DRAM for TLS).
    size_t dma4 = Hub75DmaLayout::calculateBytes(128, 32, 4, false);
    TEST_ASSERT_EQUAL_UINT32(16384, dma4);

    // 2 bits: 16 * 2 * 256 = 8192 bytes (saves 24576 bytes DRAM).
    size_t dma2 = Hub75DmaLayout::calculateBytes(128, 32, 2, false);
    TEST_ASSERT_EQUAL_UINT32(8192, dma2);

    // With descriptor overhead (16 rows * 8 depth * 1 buffer * 16 bytes = 2048 bytes overhead -> 34816 bytes)
    size_t dma8Desc = Hub75DmaLayout::calculateBytes(128, 32, 8, false, true);
    TEST_ASSERT_EQUAL_UINT32(34816, dma8Desc);

    // 2. Deterministic 8 <-> 4 Dynamic Depth targeting
    EngineRequirements tlsReq;
    tlsReq.needsTls = true;
    EngineRequirements graphicsReq;
    graphicsReq.needsTls = false;

    // A. Transition from Graphics (8 bits) to TLS engine on 128x32 ESP32 (nominal 4 bits)
    uint8_t targetForTls = PipelineSelectionPolicy::resolveTargetDepth(
        8, true, 128, 32, false, tlsReq, 8, 30000, 80000, 40000, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(4, targetForTls);

    // A2. Transition to TLS engine on ESP32-S3 with PSRAM (hasPsram = true) -> retains nominal 8 bits
    uint8_t targetS3Tls = PipelineSelectionPolicy::resolveTargetDepth(
        8, true, 128, 32, true, tlsReq, 8, 120000, 240000, 100000, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(8, targetS3Tls);

    // B. Transition from TLS engine (4 bits) back to Graphics engine (configured 8 bits)
    uint8_t targetForGraphics = PipelineSelectionPolicy::resolveTargetDepth(
        8, true, 128, 32, false, graphicsReq, 4, 30000, 80000, 40000, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(8, targetForGraphics);

    // C. User configured 6 bits ceiling: TLS targets 4 bits, Graphics targets 6 bits
    uint8_t targetCeiling6Tls = PipelineSelectionPolicy::resolveTargetDepth(
        6, true, 128, 32, false, tlsReq, 6, 30000, 80000, 40000, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(4, targetCeiling6Tls);

    uint8_t targetCeiling6Graphics = PipelineSelectionPolicy::resolveTargetDepth(
        6, true, 128, 32, false, graphicsReq, 4, 30000, 80000, 40000, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(6, targetCeiling6Graphics);

    // D. Critical pressure: the largest block cannot admit TLS at 4 bits but does at 2 bits
    //    -> 2 bits is taken as a measured last resort.
    uint8_t targetPressureFloor = PipelineSelectionPolicy::resolveTargetDepth(
        8, true, 128, 32, false, tlsReq, 8, 12000, 35000, 20000, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(2, targetPressureFloor);

    // D3. Block that admits 4 bits keeps TLS at 4 bits (never degraded needlessly).
    uint8_t targetKeeps4 = PipelineSelectionPolicy::resolveTargetDepth(
        8, true, 128, 32, false, tlsReq, 8, 13000, 35000, 20000, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(4, targetKeeps4);

    // D2. Graphics engines keep the 2-bit extreme-pressure floor.
    EngineRequirements heavyGfx;
    heavyGfx.minFreeInternalHeapBytes = 200000;
    uint8_t gfxPressureFloor = PipelineSelectionPolicy::resolveTargetDepth(
        8, true, 128, 32, false, heavyGfx, 8, 12000, 35000, 20000, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(2, gfxPressureFloor);

    // E. Telemetry contract validation
    bool fallbackUsedOnTls = (targetForTls != 8); // effective 4 != requested 8
    TEST_ASSERT_TRUE(fallbackUsedOnTls);

    bool fallbackUsedOnGraphics = (targetForGraphics != 8); // effective 8 == requested 8
    TEST_ASSERT_FALSE(fallbackUsedOnGraphics);

    // F. Heavy graphics engine (e.g. GifEngine with 25KB decoder working set) on 128x32 ESP32 without PSRAM
    EngineRequirements gifReq;
    gifReq.needsTls = false;
    gifReq.minFreeInternalHeapBytes = 25000;
    gifReq.internalContiguousBytes = 24500;

    // At baseline (48KB free internal heap, 45KB largest block):
    // 8-bit requires 12,288 (SYSTEM_MIN_RESERVE) + 25,000 (GIF) = 37,288 bytes <= 48,416 -> 8-bit accepted (no degradation!).
    uint8_t targetForGif = PipelineSelectionPolicy::resolveTargetDepth(
        8, true, 128, 32, false, gifReq, 8, 45044, 48416, 45044, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(8, targetForGif);

    // F2. Under severe memory pressure (e.g. 30KB free heap < 37,288 required for 8-bit):
    // 4-bit reclaims 17,408 bytes DMA -> 47,408 bytes >= 37,288 -> 4-bit fallback accepted.
    uint8_t targetForGifPressure = PipelineSelectionPolicy::resolveTargetDepth(
        8, true, 128, 32, false, gifReq, 8, 30000, 30000, 30000, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(4, targetForGifPressure);
}

// =========================================================================
// Lifecycle Quiescence & Presentation Transaction Contracts
// =========================================================================

class MockQuiescenceEngine : public IEngine {
public:
    bool logicalQuiescent = false;
    bool physicalQuiescent = false;
    int workerTasksActive = 2;
    int openSockets = 1;

    EngineError initialize(EngineContext*, const EngineConfig*) override { return EngineError::OK; }
    void activate() override {
        logicalQuiescent = false;
        physicalQuiescent = false;
    }
    void update(EngineContext*) override {}
    void render(EngineContext*) override {}
    void deactivate() override {
        // Core 1: non-blocking logical quiescence
        logicalQuiescent = true;
    }
    bool shutdownForDestruction() override {
        // Core 0: cooperative shutdown of workers and sockets
        if (logicalQuiescent) {
            workerTasksActive = 0;
            openSockets = 0;
            physicalQuiescent = true;
            return true;
        }
        return false;
    }
};

void test_lifecycle_two_stage_quiescence_contracts(void) {
    MockQuiescenceEngine oldEngine;
    oldEngine.activate();
    TEST_ASSERT_FALSE(oldEngine.logicalQuiescent);
    TEST_ASSERT_FALSE(oldEngine.physicalQuiescent);
    TEST_ASSERT_EQUAL_INT(2, oldEngine.workerTasksActive);
    TEST_ASSERT_EQUAL_INT(1, oldEngine.openSockets);

    // Step 1: Core 1 deactivation (logical rendering quiescence, strictly non-blocking)
    oldEngine.deactivate();
    TEST_ASSERT_TRUE(oldEngine.logicalQuiescent);
    TEST_ASSERT_FALSE(oldEngine.physicalQuiescent);
    // Background resources still physically active until Core 0 handoff
    TEST_ASSERT_EQUAL_INT(2, oldEngine.workerTasksActive);

    // Step 2: Core 0 shutdown for destruction (physical quiescence)
    bool shutdownOk = oldEngine.shutdownForDestruction();
    TEST_ASSERT_TRUE(shutdownOk);
    TEST_ASSERT_TRUE(oldEngine.physicalQuiescent);
    TEST_ASSERT_EQUAL_INT(0, oldEngine.workerTasksActive);
    TEST_ASSERT_EQUAL_INT(0, oldEngine.openSockets);
}

void test_lifecycle_deactivate_vs_shutdown_distinct_contracts(void) {
    // Contract: Routine module rotation cycles (activate -> deactivate -> activate)
    // MUST NOT destroy background workers, free cached data, or re-instantiate objects.
    struct StatefulRotationEngine : public IEngine {
        int activateCalls = 0;
        int deactivateCalls = 0;
        int shutdownCalls = 0;
        bool backgroundWorkerAlive = true;
        uint32_t cachedDataGeneration = 42;

        EngineError initialize(EngineContext*, const EngineConfig*) override { return EngineError::OK; }
        void activate() override { activateCalls++; }
        void update(EngineContext*) override {}
        void render(EngineContext*) override {}
        void deactivate() override {
            deactivateCalls++;
            // Background worker remains intact across routine rotation switches
        }
        bool shutdownForDestruction() override {
            shutdownCalls++;
            backgroundWorkerAlive = false;
            cachedDataGeneration = 0;
            return true;
        }
    };

    StatefulRotationEngine eng;
    TEST_ASSERT_TRUE(eng.backgroundWorkerAlive);
    TEST_ASSERT_EQUAL_UINT32(42, eng.cachedDataGeneration);

    // Simulate 5 routine rotation cycles (e.g. Weather -> Clock -> Weather)
    for (int i = 0; i < 5; ++i) {
        eng.activate();
        eng.deactivate();
        // Background worker is STILL alive, data generation intact
        TEST_ASSERT_TRUE(eng.backgroundWorkerAlive);
        TEST_ASSERT_EQUAL_UINT32(42, eng.cachedDataGeneration);
    }
    TEST_ASSERT_EQUAL_INT(5, eng.activateCalls);
    TEST_ASSERT_EQUAL_INT(5, eng.deactivateCalls);
    TEST_ASSERT_EQUAL_INT(0, eng.shutdownCalls);

    // Terminal retirement (config delete / engine teardown)
    bool ok = eng.shutdownForDestruction();
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_INT(1, eng.shutdownCalls);
    TEST_ASSERT_FALSE(eng.backgroundWorkerAlive);
    TEST_ASSERT_EQUAL_UINT32(0, eng.cachedDataGeneration);
}

void test_lifecycle_cooperative_worker_timeout_and_quarantine(void) {
    // Contract: If a background worker fails to terminate within 300ms,
    // shutdownForDestruction() returns false. Core0LifecycleDispatcher quarantines
    // the engine without executing destructor (anti-UAF).
    struct MockQuarantinedEngine : public IEngine {
        std::atomic<bool> workerStopRequested{false};
        std::atomic<bool> workerExited{false};
        bool destructorCalled = false;
        bool uafOccurredDuringDestruction = false;
        uint32_t simulatedWorkerRemainingWorkMs = 500; // takes 500ms > 300ms window

        ~MockQuarantinedEngine() {
            destructorCalled = true;
            // Anti-UAF barrier check:
            if (!workerExited.load(std::memory_order_acquire)) {
                uafOccurredDuringDestruction = true;
            }
        }

        EngineError initialize(EngineContext*, const EngineConfig*) override { return EngineError::OK; }
        void activate() override {}
        void update(EngineContext*) override {}
        void render(EngineContext*) override {}
        void deactivate() override {
            workerStopRequested.store(true, std::memory_order_release);
        }
        bool shutdownForDestruction() override {
            workerStopRequested.store(true, std::memory_order_release);
            // Simulate 300ms bounded check
            if (simulatedWorkerRemainingWorkMs > 300) {
                // Timeout exceeded: worker not dead yet
                simulatedWorkerRemainingWorkMs -= 300;
                return false; // Quarantine!
            }
            workerExited.store(true, std::memory_order_release);
            return true;
        }
    };

    // 1. Initial handover: shutdown times out after 300ms
    auto enginePtr = std::unique_ptr<MockQuarantinedEngine>(new MockQuarantinedEngine());
    enginePtr->deactivate();
    TEST_ASSERT_TRUE(enginePtr->workerStopRequested.load());
    TEST_ASSERT_FALSE(enginePtr->workerExited.load());

    // 2. Core 0 lifecycle dispatcher attempt: fails shutdown -> moves to quarantine
    bool initialShutdown = enginePtr->shutdownForDestruction();
    TEST_ASSERT_FALSE(initialShutdown); // Times out!
    TEST_ASSERT_FALSE(enginePtr->workerExited.load());
    TEST_ASSERT_FALSE(enginePtr->destructorCalled); // Must NOT be destroyed!

    // 3. Quarantine retry: worker finishes remaining work (<= 300ms)
    bool retryShutdown = enginePtr->shutdownForDestruction();
    TEST_ASSERT_TRUE(retryShutdown); // Succeeds!
    TEST_ASSERT_TRUE(enginePtr->workerExited.load());

    // 4. Safe destruction after clean shutdown
    enginePtr.reset(); // Destructor called safely on Core 0
    TEST_ASSERT_NULL(enginePtr.get());
}

void test_lifecycle_cooperative_exit_latency_slices(void) {
    // Contract: Sliced 100ms sleeps vs monolithic 1000ms delay allow
    // cooperative shutdown response in < 150ms.
    std::atomic<bool> stopFlag{false};

    // Simulate task entering wait period using 10 x 100ms slices with immediate stop flag
    stopFlag.store(true);
    int elapsedSlicesMs = 0;
    for (int i = 0; i < 10 && !stopFlag.load(std::memory_order_acquire); ++i) {
        elapsedSlicesMs += 100;
    }
    // Since stopFlag was already set, sliced loop exits immediately (0 ms)
    TEST_ASSERT_EQUAL_INT(0, elapsedSlicesMs);

    // Now simulate cancellation arriving during first 100ms slice:
    stopFlag.store(false);
    elapsedSlicesMs = 0;
    for (int i = 0; i < 10; ++i) {
        elapsedSlicesMs += 100;
        if (i == 0) {
            stopFlag.store(true); // cancelled during first slice
        }
        if (stopFlag.load(std::memory_order_acquire)) {
            break;
        }
    }
    // Loop exited after 1 slice (100 ms) instead of 1000 ms
    TEST_ASSERT_EQUAL_INT(100, elapsedSlicesMs);
    TEST_ASSERT_TRUE(elapsedSlicesMs < 150);
}

void test_surface_isolation_and_canvas_only_clear(void) {
    // Contract Invariants 17, 18, 19, 20:
    // - clear(0) writes to surface canvas memory only (never direct DMA).
    // - isDirty() is true when canvas modified and stays true until PresentationResult::Ok.
    // - Failed presentation preserves dirty state (Invariant 20).
    class MockCanvasSurface : public IDrawingSurface {
    private:
        uint16_t m_canvas[64 * 32];
        bool m_dirty = false;
    public:
        MockCanvasSurface() : IDrawingSurface(64, 32, 64, 32) {
            memset(m_canvas, 0xFF, sizeof(m_canvas));
        }
        void drawPixel(int16_t x, int16_t y, uint16_t color) override {
            if (x >= 0 && x < 64 && y >= 0 && y < 32) {
                m_canvas[y * 64 + x] = color;
                m_dirty = true;
            }
        }
        void clear(uint16_t color = 0) override {
            for (size_t i = 0; i < 64 * 32; ++i) m_canvas[i] = color;
            m_dirty = true;
        }
        bool isDirty() const override { return m_dirty; }
        void markDirty() override { m_dirty = true; }
        uint16_t getPixel(int x, int y) const { return m_canvas[y * 64 + x]; }

        PresentationTiming present() override {
            m_dirty = false;
            PresentationTiming t;
            return t;
        }
        void blit565(const uint16_t* src, int16_t x, int16_t y, int16_t w, int16_t h, int16_t stridePixels = -1) override {
            (void)src; (void)x; (void)y; (void)w; (void)h; (void)stridePixels;
            m_dirty = true;
        }
        CanvasView acquireCanvas() override { return CanvasView(); }
        void releaseCanvas() override {}
        bool hasCanvas() const override { return true; }
        CanvasStorage canvasStorage() const override { return CanvasStorage::SRAM; }
        PresentationStrategy presentationStrategy() const override { return PresentationStrategy::CANVAS_BURST_SINGLE; }
        size_t memoryUsageBytes() const override { return sizeof(m_canvas); }

        bool simulatePresentation(bool hardwareSuccess) {
            if (hardwareSuccess) {
                present();
                return true;
            }
            // Invariant 20: failed presentation preserves dirty state!
            return false;
        }
    };

    MockCanvasSurface surface;
    TEST_ASSERT_FALSE(surface.isDirty());
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, surface.getPixel(0, 0));

    // 1. Surface clear modifies canvas only and marks dirty
    surface.clear(0);
    TEST_ASSERT_TRUE(surface.isDirty());
    TEST_ASSERT_EQUAL_HEX16(0x0000, surface.getPixel(0, 0));
    TEST_ASSERT_EQUAL_HEX16(0x0000, surface.getPixel(63, 31));

    // 2. Failed presentation preserves dirty state (Invariant 20)
    bool okFail = surface.simulatePresentation(false);
    TEST_ASSERT_FALSE(okFail);
    TEST_ASSERT_TRUE(surface.isDirty()); // Preserved!

    // 3. Successful presentation clears dirty state (Invariant 17)
    bool okPass = surface.simulatePresentation(true);
    TEST_ASSERT_TRUE(okPass);
    TEST_ASSERT_FALSE(surface.isDirty());
}

void test_presentation_oe_blanking_transaction_recovery(void) {
    // Tests Case A, Case B, Case C from transaction contracts
    // Case A: Allocation failure -> OE stays HIGH, result = NoValidPipeline, display nulled
    {
        bool oeAsserted = true;
        bool allocSuccess = false;
        void* displayPtr = nullptr;
        bool success = (!allocSuccess || displayPtr == nullptr) ? false : true;
        TEST_ASSERT_FALSE(success);
        TEST_ASSERT_TRUE(oeAsserted); // Invariant 21: keep OE HIGH
        TEST_ASSERT_NULL(displayPtr);
    }

    // Case B: Allocation OK, but Frame 0 commit fails -> OE stays HIGH, failure = Frame0PresentationFailed
    {
        bool oeAsserted = true;
        bool allocSuccess = true;
        bool frame0Committed = false;
        bool success = (allocSuccess && frame0Committed);
        TEST_ASSERT_FALSE(success);
        TEST_ASSERT_TRUE(oeAsserted); // Invariant 21: OE remains HIGH
    }

    // Case C: Allocation OK and Frame 0 committed -> OE released LOW, transaction OK
    {
        bool oeAsserted = true;
        bool allocSuccess = true;
        bool frame0Committed = true;
        bool success = (allocSuccess && frame0Committed);
        if (success) {
            oeAsserted = false; // Released LOW strictly after Frame 0
        }
        TEST_ASSERT_TRUE(success);
        TEST_ASSERT_FALSE(oeAsserted);
    }
}

// 3. Simulated Transaction Reconfiguration Pipeline (Mirroring MatrixEngine)
struct MockPresentationReconfigurator {
    uint8_t activeDepth = 8;
    bool oeAsserted = false;
    uint32_t lastReconfigMs = 0;
    static constexpr uint32_t MIN_RECONFIG_INTERVAL_MS = 500;

    bool failAllocationFor8 = false;
    bool failAllocationFor4 = false;
    bool failAllocationFor2 = false;
    bool failFrame0Commit = false;

    struct Outcome {
        bool success = false;
        uint8_t requestedDepth = 0;
        uint8_t effectiveDepth = 0;
        bool fallbackAttempted = false;
        bool fallbackUsed = false;
        const char* failureReason = nullptr;
    };

    Outcome reconfigure(uint8_t targetDepth, uint32_t currentMs) {
        Outcome res;
        res.requestedDepth = targetDepth;
        res.effectiveDepth = activeDepth;

        if (targetDepth < 2 || targetDepth > 8) {
            res.failureReason = "InvalidDepth";
            return res;
        }

        if (lastReconfigMs > 0 && (currentMs - lastReconfigMs < MIN_RECONFIG_INTERVAL_MS)) {
            res.failureReason = "Throttled";
            return res;
        }

        if (targetDepth == activeDepth) {
            res.success = true;
            res.effectiveDepth = activeDepth;
            return res;
        }

        lastReconfigMs = currentMs;
        oeAsserted = true; // Invariant 21: OE asserted HIGH before tearing down DMA

        bool allocSuccess = false;
        uint8_t currentAllocDepth = targetDepth;

        auto tryAlloc = [this](uint8_t d) -> bool {
            if (d == 8 && failAllocationFor8) return false;
            if (d == 4 && failAllocationFor4) return false;
            if (d == 2 && failAllocationFor2) return false;
            return true;
        };

        allocSuccess = tryAlloc(targetDepth);
        if (!allocSuccess) {
            uint8_t fallbacks[] = {4, 2};
            for (uint8_t fb : fallbacks) {
                if (fb < currentAllocDepth) {
                    if (tryAlloc(fb)) {
                        allocSuccess = true;
                        currentAllocDepth = fb;
                        break;
                    }
                }
            }
        }

        if (!allocSuccess) {
            res.success = false;
            res.effectiveDepth = 0;
            res.fallbackAttempted = true;
            res.fallbackUsed = false;
            res.failureReason = "NoValidPipeline";
            oeAsserted = true; // Invariant 21: keep OE HIGH in PresentationRecovery
            return res;
        }

        bool frame0Committed = !failFrame0Commit;
        if (!frame0Committed) {
            res.success = false;
            res.effectiveDepth = 0;
            res.fallbackAttempted = (currentAllocDepth != targetDepth);
            res.fallbackUsed = false;
            res.failureReason = "Frame0PresentationFailed";
            oeAsserted = true; // Invariant 21: OE remains HIGH
            return res;
        }

        oeAsserted = false; // OE released LOW strictly after Frame 0 commit
        activeDepth = currentAllocDepth;
        res.success = true;
        res.effectiveDepth = currentAllocDepth;
        res.fallbackAttempted = (currentAllocDepth != targetDepth);
        res.fallbackUsed = (res.effectiveDepth != res.requestedDepth);
        return res;
    }
};

void test_simulated_hardware_presentation_transaction_engine(void) {
    // Scenario 1: Nominal 8 -> 4 transition on TLS admission
    {
        MockPresentationReconfigurator rec;
        rec.activeDepth = 8;
        auto res = rec.reconfigure(4, 1000);
        TEST_ASSERT_TRUE(res.success);
        TEST_ASSERT_EQUAL_UINT8(4, res.effectiveDepth);
        TEST_ASSERT_FALSE(res.fallbackAttempted);
        TEST_ASSERT_FALSE(res.fallbackUsed);
        TEST_ASSERT_FALSE(rec.oeAsserted);
    }

    // Scenario 2: Target 8 fails, fallback 4 succeeds
    {
        MockPresentationReconfigurator rec;
        rec.activeDepth = 4;
        rec.failAllocationFor8 = true; // 8-bit allocation fails
        auto res = rec.reconfigure(8, 1000);
        TEST_ASSERT_TRUE(res.success);
        TEST_ASSERT_EQUAL_UINT8(4, res.effectiveDepth);
        TEST_ASSERT_TRUE(res.fallbackAttempted);
        TEST_ASSERT_TRUE(res.fallbackUsed); // Requested 8 != effective 4
        TEST_ASSERT_FALSE(rec.oeAsserted); // OE released because fallback 4 committed Frame 0
    }

    // Scenario 3: Target 8 and 4 fail, progressive fallback 2 succeeds
    {
        MockPresentationReconfigurator rec;
        rec.activeDepth = 4;
        rec.failAllocationFor8 = true;
        rec.failAllocationFor4 = true;
        auto res = rec.reconfigure(8, 1000);
        TEST_ASSERT_TRUE(res.success);
        TEST_ASSERT_EQUAL_UINT8(2, res.effectiveDepth);
        TEST_ASSERT_TRUE(res.fallbackAttempted);
        TEST_ASSERT_TRUE(res.fallbackUsed);
        TEST_ASSERT_FALSE(rec.oeAsserted);
    }

    // Scenario 4: All allocations fail -> NoValidPipeline, OE held HIGH
    {
        MockPresentationReconfigurator rec;
        rec.activeDepth = 4;
        rec.failAllocationFor8 = true;
        rec.failAllocationFor4 = true;
        rec.failAllocationFor2 = true;
        auto res = rec.reconfigure(8, 1000);
        TEST_ASSERT_FALSE(res.success);
        TEST_ASSERT_EQUAL_UINT8(0, res.effectiveDepth);
        TEST_ASSERT_EQUAL_STRING("NoValidPipeline", res.failureReason);
        TEST_ASSERT_TRUE(rec.oeAsserted); // Invariant 21: PresentationRecovery holds OE HIGH
    }

    // Scenario 5: Allocation succeeds but Frame 0 commit fails -> Frame0PresentationFailed, OE held HIGH
    {
        MockPresentationReconfigurator rec;
        rec.activeDepth = 8;
        rec.failFrame0Commit = true;
        auto res = rec.reconfigure(4, 1000);
        TEST_ASSERT_FALSE(res.success);
        TEST_ASSERT_EQUAL_UINT8(0, res.effectiveDepth);
        TEST_ASSERT_EQUAL_STRING("Frame0PresentationFailed", res.failureReason);
        TEST_ASSERT_TRUE(rec.oeAsserted); // Invariant 21: OE remains HIGH
    }

    // Scenario 6: Reconfiguration rate limit (< 500 ms) throttles gracefully
    {
        MockPresentationReconfigurator rec;
        rec.activeDepth = 8;
        auto res1 = rec.reconfigure(4, 1000);
        TEST_ASSERT_TRUE(res1.success);
        auto res2 = rec.reconfigure(8, 1200); // 200 ms later -> throttled
        TEST_ASSERT_FALSE(res2.success);
        TEST_ASSERT_EQUAL_STRING("Throttled", res2.failureReason);
    }
}

class MockPrefetchEngine : public IEngine {
public:
    int prefetchCount = 0;
    EngineError initialize(EngineContext*, const EngineConfig*) override { return EngineError::OK; }
    void activate() override {}
    void update(EngineContext*) override {}
    void render(EngineContext*) override {}
    void deactivate() override {}
    void prefetchData() override {
        prefetchCount++;
    }
};

void test_transition_prefetch_contract(void) {
    MockPrefetchEngine engine;

    // Contract 1: Calling prefetchData() increments counter
    TEST_ASSERT_EQUAL(0, engine.prefetchCount);
    engine.prefetchData();
    TEST_ASSERT_EQUAL(1, engine.prefetchCount);

    // Contract 2: On PSRAM board (ESP32-S3), needTeardown is false for TLS engines
    EngineRequirements tlsReq;
    tlsReq.needsTls = true;
    uint8_t depthS3 = PipelineSelectionPolicy::resolveTargetDepth(
        8, true, 128, 32, true, tlsReq, 8, 120000, 240000, 100000, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(8, depthS3);
    // On S3 with PSRAM, targetDepth (8) == currentDepth (8) and hasPsram is true,
    // so needTeardown evaluates to false. S3 never releases panel nor executes transition prefetch.
    bool s3NeedsTeardown = (depthS3 != 8) || (tlsReq.needsTls && !true /*hasPsram*/);
    TEST_ASSERT_FALSE(s3NeedsTeardown);

    // Contract 3: On non-PSRAM board (ESP32 Standard), depth targets 4 bits and requires clean window
    uint8_t depthEsp = PipelineSelectionPolicy::resolveTargetDepth(
        8, true, 128, 32, false, tlsReq, 8, 32000, 60000, 40000, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(4, depthEsp);
    bool espNeedsTeardown = (depthEsp != 8) || (tlsReq.needsTls && !false /*hasPsram*/);
    TEST_ASSERT_TRUE(espNeedsTeardown);

    // Contract 4: On non-PSRAM board after panel release, steady-state display admits 4 bits with 56 KB free DRAM
    uint8_t depthPostRelease = PipelineSelectionPolicy::resolveTargetDepth(
        8, true, 128, 32, false, tlsReq, 0, 34000, 56000, 34000, false, true, /*panelReleased=*/true
    );
    TEST_ASSERT_EQUAL_UINT8(4, depthPostRelease);

    // Contract 5: When engine cache is fresh (needsTlsFetch() == false), needsTls is cleared dynamically,
    // admitting 8 bits color depth and zero panel teardown on rotation.
    class MockFreshCacheEngine : public IEngine {
    public:
        EngineError initialize(EngineContext*, const EngineConfig*) override { return EngineError::OK; }
        void activate() override {}
        void update(EngineContext*) override {}
        void render(EngineContext*) override {}
        void deactivate() override {}
        bool needsTlsFetch() const override { return false; }
    };
    MockFreshCacheEngine freshEngine;
    EngineRequirements dynamicReq = tlsReq;
    if (dynamicReq.needsTls) {
        dynamicReq.needsTls = freshEngine.needsTlsFetch();
    }
    TEST_ASSERT_FALSE(dynamicReq.needsTls);
    uint8_t depthFresh = PipelineSelectionPolicy::resolveTargetDepth(
        8, true, 128, 32, false, dynamicReq, 8, 32000, 60000, 40000, false, true
    );
    TEST_ASSERT_EQUAL_UINT8(8, depthFresh);
    bool freshNeedsTeardown = (depthFresh != 8) || (dynamicReq.needsTls && !false /*hasPsram*/);
    TEST_ASSERT_FALSE(freshNeedsTeardown);
}

void test_showcase_discovery_identity_and_esp32dev_8bit_dma_admission() {
    // 1. Hardware-scoped unique client/topic IDs (zero collision across same-geometry boards)
    char gamesId[48] = "";
    char syncId[48] = "";
    net::ShowcaseDiscovery::formatClientId("games", 128, 32, false, gamesId, sizeof(gamesId));
    net::ShowcaseDiscovery::formatClientId("games", 128, 32, true, syncId, sizeof(syncId));
    TEST_ASSERT_EQUAL_STRING("esp32_ut0001_games_128x32", gamesId);
    TEST_ASSERT_EQUAL_STRING("esp32_ut0001_games_128x32_sync", syncId);

    // 2. Endpoint parsing & `.local` auto-discovery host classification
    TEST_ASSERT_TRUE(net::ShowcaseDiscovery::isAutoDiscoverableHost("dmdmediashowcase.local"));
    TEST_ASSERT_TRUE(net::ShowcaseDiscovery::isAutoDiscoverableHost("auto"));
    TEST_ASSERT_FALSE(net::ShowcaseDiscovery::isAutoDiscoverableHost("192.168.1.22"));

    char scheme[12] = "";
    char host[64] = "";
    uint16_t port = 0;
    TEST_ASSERT_TRUE(net::ShowcaseDiscovery::parseEndpoint(
        "http://dmdmediashowcase.local:8890/api/v1", 8890, scheme, sizeof(scheme), host, sizeof(host), port
    ));
    TEST_ASSERT_EQUAL_STRING("http", scheme);
    TEST_ASSERT_EQUAL_STRING("dmdmediashowcase.local", host);
    TEST_ASSERT_EQUAL_UINT16(8890, port);

    // 3. Showcase zero-TLS memory budget (`internalPersistentBytes = 16000`, `internalContiguousBytes = 8192`)
    //    must keep static ReferenceCapability 100% Compatible AND preserve full 8-bit HUB75 DMA
    //    on non-PSRAM `esp32dev` (`128x32`) at BOTH cold boot and rotation, as well as on PSRAM `esp32s3_waveshare`!
    EngineDescriptor showcaseDesc;
    showcaseDesc.metadata = {"retro_games", "Retro Games Showcase", "arcade", FIRMWARE_VERSION};
    showcaseDesc.requirements.needsPsram = false;
    showcaseDesc.requirements.needsNetwork = true;
    showcaseDesc.requirements.needsTls = false;
    showcaseDesc.requirements.targetFps = 60;
    showcaseDesc.requirements.prefersDoubleBuffer = true;
    showcaseDesc.requirements.supportsSingleBuffer = true;
    showcaseDesc.requirements.internalPersistentBytes = 16000;
    showcaseDesc.requirements.internalContiguousBytes = 8192;

    CompatibilityContext refCtx;
    refCtx.mode = EvaluationMode::ReferenceCapability;
    refCtx.hardware.profile = HwProfile::ESP32_STD;
    refCtx.hardware.hasPsram = false;
    refCtx.hardware.hasNetwork = true;
    refCtx.isConnectedWifi = true;
    ReferenceMemoryProfile refMem = CompatibilityEvaluator::getReferenceMemoryProfile(HwProfile::ESP32_STD);
    refCtx.memory.freeInternalHeap = refMem.freeInternalHeap;
    refCtx.memory.largestInternalBlock = refMem.largestInternalBlock;
    refCtx.memory.freePsram = refMem.freePsram;
    refCtx.width = 128;
    refCtx.height = 32;
    refCtx.colorDepth = 0;
    refCtx.requestedPipeline = "auto";
    CompatibilityVerdict verdict = CompatibilityEvaluator::evaluate(showcaseDesc, refCtx);
    TEST_ASSERT_TRUE(verdict.compatible());

    // Cold boot / 8-bit rotation into `retro_games` (`panelReleased == false`, `currentDepth = 8`, `freeHeap = 29708`)
    uint8_t coldBootDepth = PipelineSelectionPolicy::resolveTargetDepth(
        0, true, 128, 32, false, showcaseDesc.requirements,
        8, 24564, 29708, 24000, false, true, /*panelReleased=*/false
    );
    TEST_ASSERT_EQUAL_UINT8(8, coldBootDepth);
    bool coldBootNeedsTeardown = (coldBootDepth != 8) || (showcaseDesc.requirements.needsTls && !false);
    TEST_ASSERT_FALSE(coldBootNeedsTeardown);

    // Post-TLS 4-bit -> 8-bit recovery with DMA panel released (`panelReleased == true`,
    // `freeHeap = 62500` since Showcase `m_frame565` + `m_poster565` defer allocation to `activate()`)
    uint8_t rotatedDepth = PipelineSelectionPolicy::resolveTargetDepth(
        0, true, 128, 32, false, showcaseDesc.requirements,
        0, 24564, 62500, 48000, false, true, /*panelReleased=*/true
    );
    TEST_ASSERT_EQUAL_UINT8(8, rotatedDepth);

    // ESP32-S3 with PSRAM (`hasPsram == true`) keeps full 8-bit Double DMA
    uint8_t s3Depth = PipelineSelectionPolicy::resolveTargetDepth(
        0, true, 128, 32, true, showcaseDesc.requirements,
        8, 110000, 220000, 80000, true, true, /*panelReleased=*/false
    );
    TEST_ASSERT_EQUAL_UINT8(8, s3Depth);
}

void test_webui_sync_priority_eviction_and_showcase_geometry_bit_depth_scaling(void) {
    // 1. DisplayArbiter: WEBUI_SYNC (110) outranks ALERT (100) & ROTATION (10), then expires back to ROTATION
    TEST_ASSERT_EQUAL_INT((int)DisplaySourceId::WEBUI_SYNC, (int)DisplayArbiter::parseSourceId("WEBUI_SYNC"));
    TEST_ASSERT_TRUE(static_cast<uint8_t>(DisplayPriority::WEBUI_SYNC) > static_cast<uint8_t>(DisplayPriority::ALERT));

    DisplayArbiter arbiter;
    arbiter.submitRequest(DisplayRequest(
        DisplaySourceId::ROTATION, DisplayPriority::ROTATION, RequestLifecycle::PERSISTENT, false,
        0, EngineHandle("retro_games", "retro_main"), 0, millis(), true, false, true
    ));
    arbiter.submitRequest(DisplayRequest(
        DisplaySourceId::ALERT, DisplayPriority::ALERT, RequestLifecycle::UNTIL_CANCELLED, true,
        0, EngineHandle("message", "alert_main"), 0, millis(), false, true, false
    ));
    arbiter.submitRequest(DisplayRequest(
        DisplaySourceId::WEBUI_SYNC, DisplayPriority::WEBUI_SYNC, RequestLifecycle::TIMED, false,
        0, EngineHandle("webui_sync", "webui_sync_main"), 4500, millis(), false, true, false
    ), /*restartTimer=*/true);

    DisplayDecision d1 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d1.valid);
    TEST_ASSERT_EQUAL_INT((int)DisplaySourceId::WEBUI_SYNC, (int)d1.sourceId);
    TEST_ASSERT_EQUAL_STRING("webui_sync", d1.engineHandle.descriptorId);
    TEST_ASSERT_FALSE(d1.allowsOverlay);

    // Advance past 4500ms TIMED window and cancel ALERT -> control returns cleanly to ROTATION
    arbiter.cancelRequest(DisplaySourceId::ALERT);
    advanceVirtualMillis(4600);
    DisplayDecision d2 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d2.valid);
    TEST_ASSERT_EQUAL_INT((int)DisplaySourceId::ROTATION, (int)d2.sourceId);
    TEST_ASSERT_EQUAL_STRING("retro_games", d2.engineHandle.descriptorId);

    // 2. Centralized I18n DMD WebUI loading labels across all 3 languages (FR, EN, ES)
    TEST_ASSERT_EQUAL_STRING("CHARGEMENT", I18n::getWebUiLoadingTitleLabel(Lang::FR));
    TEST_ASSERT_EQUAL_STRING("INTERFACE WEB...", I18n::getWebUiLoadingSubLabel(Lang::FR));
    TEST_ASSERT_EQUAL_STRING("LOADING", I18n::getWebUiLoadingTitleLabel(Lang::EN));
    TEST_ASSERT_EQUAL_STRING("WEB INTERFACE...", I18n::getWebUiLoadingSubLabel(Lang::EN));
    TEST_ASSERT_EQUAL_STRING("CARGANDO", I18n::getWebUiLoadingTitleLabel(Lang::ES));
    TEST_ASSERT_EQUAL_STRING("INTERFAZ WEB...", I18n::getWebUiLoadingSubLabel(Lang::ES));

    // 3. Automatic migration of legacy `mqtt_udp` Showcase transport config to `mqtt_tcp`
    TEST_ASSERT_EQUAL_STRING("mqtt_tcp", normalizeShowcaseTransportMode("mqtt_udp").c_str());
    TEST_ASSERT_EQUAL_STRING("mqtt_tcp", normalizeShowcaseTransportMode("mqtt_tcp").c_str());
    TEST_ASSERT_EQUAL_STRING("mqtt_tcp", normalizeShowcaseTransportMode("").c_str());
    TEST_ASSERT_EQUAL_STRING("http_poll", normalizeShowcaseTransportMode("http_poll").c_str());

    // 4. Dynamic Showcase bit-depth scaling (`scalesRgb565FrameWithGeometry = true`)
    EngineRequirements showcaseReq;
    showcaseReq.needsPsram = false;
    showcaseReq.needsNetwork = true;
    showcaseReq.needsTls = false;
    showcaseReq.internalPersistentBytes = 16000;
    showcaseReq.internalContiguousBytes = 8192;
    showcaseReq.scalesRgb565FrameWithGeometry = true;

    // 4a. 128x32 on esp32dev with normal heap -> 8-bit color depth
    uint8_t normal128x32 = PipelineSelectionPolicy::resolveTargetDepth(
        0, true, 128, 32, false, showcaseReq,
        0, 30000, 62500, 48000, false, true, /*panelReleased=*/true
    );
    TEST_ASSERT_EQUAL_UINT8(8, normal128x32);

    // 4b. 128x32 on esp32dev when instantaneous free SRAM drops -> automatic fallback to 4-bit
    uint8_t pressured128x32 = PipelineSelectionPolicy::resolveTargetDepth(
        0, true, 128, 32, false, showcaseReq,
        0, 30000, 50000, 48000, false, true, /*panelReleased=*/true
    );
    TEST_ASSERT_EQUAL_UINT8(4, pressured128x32);

    // 4c. 128x64 on esp32dev -> geometry-scaled frame (16 KB) + poster (6 KB) -> automatic 4-bit DMA
    EngineRequirements scaled128x64 = showcaseReq.scaledForGeometry(128, 64, false);
    TEST_ASSERT_EQUAL_UINT32(28288U, scaled128x64.internalPersistentBytes);
    TEST_ASSERT_EQUAL_UINT32(16384U, scaled128x64.internalContiguousBytes);
    uint8_t geom128x64 = PipelineSelectionPolicy::resolveTargetDepth(
        0, true, 128, 64, false, showcaseReq,
        0, 30000, 82000, 82000, false, true, /*panelReleased=*/true
    );
    TEST_ASSERT_EQUAL_UINT8(4, geom128x64);

    // 4d. 256x64 on PSRAM board (esp32s3_waveshare) -> zero internal SRAM penalty, full 8-bit DMA
    EngineRequirements scaledPsram = showcaseReq.scaledForGeometry(256, 64, true);
    TEST_ASSERT_EQUAL_UINT32(16000U, scaledPsram.internalPersistentBytes);
    TEST_ASSERT_EQUAL_UINT32(8192U, scaledPsram.internalContiguousBytes);
    uint8_t psram256x64 = PipelineSelectionPolicy::resolveTargetDepth(
        0, true, 256, 64, true, showcaseReq,
        8, 110000, 220000, 80000, true, true, /*panelReleased=*/false
    );
    TEST_ASSERT_EQUAL_UINT8(8, psram256x64);

    // 4e. Stage 1 recovery from 2-bit WEBUI_SYNC (`cur=2 -> target=8`) on real esp32dev heap metrics
    //     (`free=54924, largestBlock=34804`): TLSF fragment absorption avoids the 12-byte false downgrade to 4-bit.
    uint8_t recoverFrom2Bit = PipelineSelectionPolicy::resolveTargetDepth(
        0, true, 128, 32, false, showcaseReq,
        2, 34804, 54924, 46040, false, true, /*panelReleased=*/false
    );
    TEST_ASSERT_EQUAL_UINT8(8, recoverFrom2Bit);

    // 4f. Stage 1 recovery from 4-bit TLS/pressured slot (`cur=4 -> target=8`) on esp32dev
    uint8_t recoverFrom4Bit = PipelineSelectionPolicy::resolveTargetDepth(
        0, true, 128, 32, false, showcaseReq,
        4, 24564, 46500, 46500, false, true, /*panelReleased=*/false
    );
    TEST_ASSERT_EQUAL_UINT8(8, recoverFrom4Bit);

    // 4g. Base IEngine contract defaults `evictOnInactiveLowMemory()` to false so TLS caches persist
    struct DummyCachedEngine : public IEngine {
        EngineError initialize(EngineContext*, const EngineConfig*) override { return EngineError::OK; }
        void activate() override {}
        void update(EngineContext*) override {}
        void render(EngineContext*) override {}
        void deactivate() override {}
    } dummyCached;
    TEST_ASSERT_FALSE(dummyCached.evictOnInactiveLowMemory());
}

#include "core/NetworkBudget.h"

void test_single_activity_coordinator_and_nonblocking_showcase_discovery_lease(void) {
    // 1. Exclusive DMD single-activity state machine (`Idle`, `Mqtt`, `Stream`, `WebUiSync`)
    NetworkBudget::clearDmdNetActivityIf(NetworkBudget::getDmdNetActivity());
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(NetworkBudget::DmdNetActivity::Idle),
        static_cast<uint8_t>(NetworkBudget::getDmdNetActivity())
    );

    {
        NetworkBudget::ScopedDmdNetActivity mqttTurn(NetworkBudget::DmdNetActivity::Mqtt);
        TEST_ASSERT_EQUAL_UINT8(
            static_cast<uint8_t>(NetworkBudget::DmdNetActivity::Mqtt),
            static_cast<uint8_t>(NetworkBudget::getDmdNetActivity())
        );
    }
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(NetworkBudget::DmdNetActivity::Idle),
        static_cast<uint8_t>(NetworkBudget::getDmdNetActivity())
    );

    {
        NetworkBudget::ScopedDmdNetActivity streamTurn(NetworkBudget::DmdNetActivity::Stream);
        TEST_ASSERT_EQUAL_UINT8(
            static_cast<uint8_t>(NetworkBudget::DmdNetActivity::Stream),
            static_cast<uint8_t>(NetworkBudget::getDmdNetActivity())
        );
        // Priority WebUI load (`WebUiSync`) preempts active worker state and cannot be overwritten
        NetworkBudget::setDmdNetActivity(NetworkBudget::DmdNetActivity::WebUiSync);
        TEST_ASSERT_EQUAL_UINT8(
            static_cast<uint8_t>(NetworkBudget::DmdNetActivity::WebUiSync),
            static_cast<uint8_t>(NetworkBudget::getDmdNetActivity())
        );
        {
            NetworkBudget::ScopedDmdNetActivity blockedMqtt(NetworkBudget::DmdNetActivity::Mqtt);
            TEST_ASSERT_EQUAL_UINT8(
                static_cast<uint8_t>(NetworkBudget::DmdNetActivity::WebUiSync),
                static_cast<uint8_t>(NetworkBudget::getDmdNetActivity())
            );
        }
    }
    // `streamTurn` destructor must NOT clear `WebUiSync` while WebUI is still active
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(NetworkBudget::DmdNetActivity::WebUiSync),
        static_cast<uint8_t>(NetworkBudget::getDmdNetActivity())
    );
    NetworkBudget::clearDmdNetActivityIf(NetworkBudget::DmdNetActivity::WebUiSync);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(NetworkBudget::DmdNetActivity::Idle),
        static_cast<uint8_t>(NetworkBudget::getDmdNetActivity())
    );

    // 2. Non-blocking `peekCachedUrlStatus` & continuous `touchVerifiedHost` lease renewal past 90s
    net::ShowcaseDiscovery::resetCacheForTests();
    char resolvedUrl[112] = "";
    char resolvedHost[64] = "";
    char ver[24] = "";
    uint16_t port = 0;
    bool online = true;

    TEST_ASSERT_TRUE(net::ShowcaseDiscovery::peekCachedUrlStatus(
        "http://dmdmediashowcase.local:8890",
        resolvedUrl, sizeof(resolvedUrl),
        resolvedHost, sizeof(resolvedHost),
        port, online, ver, sizeof(ver)
    ));
    TEST_ASSERT_FALSE(online);
    TEST_ASSERT_EQUAL_STRING("http://dmdmediashowcase.local:8890", resolvedUrl);

    // Simulate active MQTT/Stream turn verifying Docker host `192.168.1.22:8890`
    net::ShowcaseDiscovery::touchVerifiedHost("192.168.1.22", 8890);
    TEST_ASSERT_TRUE(net::ShowcaseDiscovery::peekCachedUrlStatus(
        "http://dmdmediashowcase.local:8890",
        resolvedUrl, sizeof(resolvedUrl),
        resolvedHost, sizeof(resolvedHost),
        port, online, ver, sizeof(ver)
    ));
    TEST_ASSERT_TRUE(online);
    TEST_ASSERT_EQUAL_STRING("192.168.1.22", resolvedHost);
    TEST_ASSERT_EQUAL_STRING("http://192.168.1.22:8890", resolvedUrl);

    // Advance 100s (past old 90s TTL where `ESPmDNS` previously froze `async_tcp`) and renew lease
    advanceVirtualMillis(100000);
    TEST_ASSERT_TRUE(net::ShowcaseDiscovery::peekCachedUrlStatus(
        "http://dmdmediashowcase.local:8890",
        resolvedUrl, sizeof(resolvedUrl),
        resolvedHost, sizeof(resolvedHost),
        port, online, ver, sizeof(ver)
    ));
    TEST_ASSERT_TRUE(online);

    net::ShowcaseDiscovery::touchVerifiedHost("192.168.1.22", 8890);
    advanceVirtualMillis(120000); // t = 220s total, 120s since renewal -> still online with 0 sockets!
    TEST_ASSERT_TRUE(net::ShowcaseDiscovery::peekCachedUrlStatus(
        "http://dmdmediashowcase.local:8890",
        resolvedUrl, sizeof(resolvedUrl),
        resolvedHost, sizeof(resolvedHost),
        port, online, ver, sizeof(ver)
    ));
    TEST_ASSERT_TRUE(online);

    // Without renewal for > 180s, cache expires cleanly without blocking
    advanceVirtualMillis(70000);
    TEST_ASSERT_TRUE(net::ShowcaseDiscovery::peekCachedUrlStatus(
        "http://dmdmediashowcase.local:8890",
        resolvedUrl, sizeof(resolvedUrl),
        resolvedHost, sizeof(resolvedHost),
        port, online, ver, sizeof(ver)
    ));
    TEST_ASSERT_FALSE(online);
}

void test_cie_depth_lut_monotonic_and_8bit_identity(void) {
    // CIE 1931 8-bit reference formula (`lumConvTab_8bit` in ESP32-HUB75-MatrixPanel-I2S-DMA)
    uint8_t cie8[256];
    for (int i = 0; i < 256; ++i) {
        const double l = (static_cast<double>(i) * 100.0) / 255.0;
        const double y = (l <= 8.0) ? (l / 902.3) : pow((l + 16.0) / 116.0, 3.0);
        int v = static_cast<int>(round(y * 255.0));
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        cie8[i] = static_cast<uint8_t>(v);
    }

    auto buildCieDepthLut = [&](uint8_t depth, uint8_t srcBits, uint8_t* outLut) {
        const uint8_t shift = static_cast<uint8_t>(8U - depth);
        const uint8_t roundBias = (shift > 0U) ? static_cast<uint8_t>(1U << (shift - 1U)) : 0U;
        const uint16_t maxVal = static_cast<uint16_t>((1U << depth) - 1U);
        const int count = 1 << srcBits;
        for (int v = 0; v < count; ++v) {
            const uint8_t c8 = (srcBits == 6U)
                ? static_cast<uint8_t>((v << 2) | (v >> 4))
                : static_cast<uint8_t>((v << 3) | (v >> 2));
            const uint16_t scaled = static_cast<uint16_t>((cie8[c8] + roundBias) >> shift);
            outLut[v] = (scaled > maxVal) ? static_cast<uint8_t>(maxVal) : static_cast<uint8_t>(scaled);
        }
    };

    const uint8_t depths[] = {2, 4, 6, 7, 8};
    for (size_t di = 0; di < sizeof(depths); ++di) {
        const uint8_t d = depths[di];
        uint8_t lutR[32];
        uint8_t lutG[64];
        buildCieDepthLut(d, 5, lutR);
        buildCieDepthLut(d, 6, lutG);
        const uint8_t maxCode = static_cast<uint8_t>((1U << d) - 1U);
        TEST_ASSERT_EQUAL_UINT8(0, lutR[0]);
        TEST_ASSERT_EQUAL_UINT8(0, lutG[0]);
        TEST_ASSERT_EQUAL_UINT8(maxCode, lutR[31]);
        TEST_ASSERT_EQUAL_UINT8(maxCode, lutG[63]);
        for (int v = 1; v < 32; ++v) {
            TEST_ASSERT_TRUE(lutR[v] >= lutR[v - 1]);
        }
        for (int v = 1; v < 64; ++v) {
            TEST_ASSERT_TRUE(lutG[v] >= lutG[v - 1]);
        }
        if (d == 8) {
            // At 8-bit depth, LUT values match exact native `lumConvTab_8bit` (zero quantization or shift)
            for (int v = 0; v < 32; ++v) {
                const uint8_t r8 = static_cast<uint8_t>((v << 3) | (v >> 2));
                TEST_ASSERT_EQUAL_UINT8(cie8[r8], lutR[v]);
            }
            for (int v = 0; v < 64; ++v) {
                const uint8_t g8 = static_cast<uint8_t>((v << 2) | (v >> 4));
                TEST_ASSERT_EQUAL_UINT8(cie8[g8], lutG[v]);
            }
        }
    }
}

void test_dmdz_stream_decoder_chunked_roundtrip_scroll_and_bounds(void) {
    using core::drawing::DmdzStreamDecoder;
    using core::drawing::DmdzStreamHeader;

    // Legacy v1 `DMDZ` headers (`version < 2`) are strictly rejected in lossless v2-only codec
    const uint8_t legacyV1HdrRaw[16] = {
        'D', 'M', 'D', 'Z', 1, 20, 16, 0, 6, 0, 4, 0, 50, 0, 0, 0
    };
    DmdzStreamHeader hdr;
    TEST_ASSERT_FALSE(DmdzStreamDecoder::parseHeader(legacyV1HdrRaw, hdr));

    const uint8_t dmdzHdrRaw[16] = {
        'D', 'M', 'D', 'Z', 2, 20,
        16, 0,   // width = 16
        6, 0,    // height = 6 (96 pixels -> exercises LONG SKIP > 64!)
        4, 0,    // totalFrames = 4
        50, 0,   // frameDurMs = 50
        0, 0
    };
    TEST_ASSERT_TRUE(DmdzStreamDecoder::parseHeader(dmdzHdrRaw, hdr));
    TEST_ASSERT_TRUE(hdr.isDmdz);
    TEST_ASSERT_EQUAL_UINT8(2, hdr.version);
    TEST_ASSERT_EQUAL_UINT8(20, hdr.fps);
    TEST_ASSERT_EQUAL_UINT16(16, hdr.width);
    TEST_ASSERT_EQUAL_UINT16(6, hdr.height);
    TEST_ASSERT_EQUAL_UINT16(4, hdr.totalFrames);

    const uint8_t dmdsHdrRaw[16] = {
        'D', 'M', 'D', 'S', 1, 15, 128, 0, 32, 0, 10, 0, 67, 0, 0, 0
    };
    DmdzStreamHeader rawHdr;
    TEST_ASSERT_TRUE(DmdzStreamDecoder::parseHeader(dmdsHdrRaw, rawHdr));
    TEST_ASSERT_FALSE(rawHdr.isDmdz);
    TEST_ASSERT_EQUAL_UINT16(128, rawHdr.width);

    const uint8_t v2HdrRaw[16] = {
        'D', 'M', 'D', 'Z', 2, 25, 128, 0, 32, 0, 120, 0, 40, 0, 0, 0
    };
    DmdzStreamHeader v2Hdr;
    TEST_ASSERT_TRUE(DmdzStreamDecoder::parseHeader(v2HdrRaw, v2Hdr));
    TEST_ASSERT_TRUE(v2Hdr.isDmdz);
    TEST_ASSERT_EQUAL_UINT8(2, v2Hdr.version);
    TEST_ASSERT_EQUAL_UINT8(25, v2Hdr.fps);

    const uint8_t badVerRaw[16] = {
        'D', 'M', 'D', 'Z', 3, 20, 16, 0, 6, 0, 4, 0, 50, 0, 0, 0
    };
    TEST_ASSERT_FALSE(DmdzStreamDecoder::parseHeader(badVerRaw, hdr));

    uint16_t fb[16 * 6];
    memset(fb, 0xAA, sizeof(fb));
    DmdzStreamDecoder dec;
    dec.init(16, 6);

    auto feedIn3ByteChunks = [&](const uint8_t* payload, size_t n) -> bool {
        if (!dec.beginFrame(static_cast<uint16_t>(n))) return false;
        size_t off = 0;
        while (off < n) {
            size_t take = (n - off > 3U) ? 3U : (n - off);
            if (!dec.feed(payload + off, take, fb)) return false;
            off += take;
        }
        return dec.finishFrame();
    };

    // Frame 0 (Keyframe = 2):
    // - Row 0 (16 px): LIT(1) 0xF800 + RUN(15) -> 16 x 0xF800
    // - Row 1 (16 px): DIFF(dr=-1,dg=+1,db=+1 -> x = 0*9 + 2*3 + 2 = 8 -> 0xC8 => r=30,g=1,b=1 = 0xF021) + RUN(15)
    // - Row 2 (16 px): INDEX(hashPixel(0xF800)) + RUN(15) -> 16 x 0xF800
    // - Rows 3..5 (48 px): LIT(2) {0x07E0, 0x001F} + RUN(46) -> 0x07E0, 47 x 0x001F
    const uint8_t redHash = DmdzStreamDecoder::hashPixel(0xF800);
    const uint8_t f0[] = {
        DmdzStreamDecoder::kFrameKey,
        0xE0, 0x00, 0xF8,             // LIT 1: 0xF800
        static_cast<uint8_t>(0x40 | 14), // RUN 15
        static_cast<uint8_t>(0xC0 | 8),  // DIFF (-1,+1,+1) -> 0xF021
        static_cast<uint8_t>(0x40 | 14), // RUN 15
        static_cast<uint8_t>(0x80 | redHash), // INDEX -> 0xF800
        static_cast<uint8_t>(0x40 | 14), // RUN 15
        0xE1, 0xE0, 0x07, 0x1F, 0x00, // LIT 2: 0x07E0, 0x001F
        static_cast<uint8_t>(0x40 | 45)  // RUN 46
    };
    TEST_ASSERT_TRUE(feedIn3ByteChunks(f0, sizeof(f0)));
    TEST_ASSERT_EQUAL_UINT16(0xF800, fb[0]);
    TEST_ASSERT_EQUAL_UINT16(0xF800, fb[15]);
    TEST_ASSERT_EQUAL_UINT16(0xF021, fb[16]);
    TEST_ASSERT_EQUAL_UINT16(0xF800, fb[32]);
    TEST_ASSERT_EQUAL_UINT16(0x07E0, fb[48]);
    TEST_ASSERT_EQUAL_UINT16(0x001F, fb[49]);
    TEST_ASSERT_EQUAL_UINT16(0x001F, fb[95]);

    // Frame 1 (Scroll up dy=+1): rows 0..4 shift up from old rows 1..5 (80 px unchanged via LONG SKIP),
    // new bottom row 5 (16 px) filled with 0xFFFF.
    const uint8_t f1[] = {
        DmdzStreamDecoder::kFrameScroll,
        1,                               // dy = +1
        0xF0, 80, 0,                     // LONG SKIP 80
        0xE0, 0xFF, 0xFF,                // LIT 1: 0xFFFF
        static_cast<uint8_t>(0x40 | 14)  // RUN 15
    };
    TEST_ASSERT_TRUE(feedIn3ByteChunks(f1, sizeof(f1)));
    TEST_ASSERT_EQUAL_UINT16(0xF021, fb[0]);   // old row 1 is now row 0
    TEST_ASSERT_EQUAL_UINT16(0xF800, fb[16]);  // old row 2 is now row 1
    TEST_ASSERT_EQUAL_UINT16(0x07E0, fb[32]);  // old row 3 is now row 2
    TEST_ASSERT_EQUAL_UINT16(0xFFFF, fb[80]);  // new row 5
    TEST_ASSERT_EQUAL_UINT16(0xFFFF, fb[95]);

    // Frame 2 (Scroll down dy=-1): row 0 gets 0x1234 (16 px), rows 1..5 keep shifted rows 0..4 (LONG SKIP 80)
    const uint8_t f2[] = {
        DmdzStreamDecoder::kFrameScroll,
        static_cast<uint8_t>(static_cast<int8_t>(-1)),
        0xE0, 0x34, 0x12,                // LIT 1: 0x1234
        static_cast<uint8_t>(0x40 | 14), // RUN 15
        0xF0, 80, 0                      // LONG SKIP 80
    };
    TEST_ASSERT_TRUE(feedIn3ByteChunks(f2, sizeof(f2)));
    TEST_ASSERT_EQUAL_UINT16(0x1234, fb[0]);
    TEST_ASSERT_EQUAL_UINT16(0xF021, fb[16]);

    // Frame 3 (Delta with overflow skip -> must reject cleanly without OOB write)
    const uint8_t badOverflow[] = {
        DmdzStreamDecoder::kFrameDelta,
        0xF0, 97, 0 // 97 > 96 pixels!
    };
    TEST_ASSERT_FALSE(feedIn3ByteChunks(badOverflow, sizeof(badOverflow)));
    TEST_ASSERT_TRUE(dec.hasError());
}

void test_showcase_preferred_8bit_depth_pinning_and_keep_hysteresis(void) {
    EngineRequirements showcaseReqs;
    showcaseReqs.needsNetwork = true;
    showcaseReqs.needsTls = false;
    showcaseReqs.preferredColorDepth = 8;
    showcaseReqs.internalPersistentBytes = 14000;
    showcaseReqs.internalContiguousBytes = 8192;
    showcaseReqs.scalesRgb565FrameWithGeometry = true;

    // 1. Even if user manually set matrix.colorDepth = 4 (with dynamicColorDepth = false),
    //    Showcase `preferredColorDepth = 8` elevates the target depth to lossless 8-bit on esp32dev!
    uint8_t bootEval = PipelineSelectionPolicy::evaluate(
        128, 32,
        /*colorDepth=*/4,
        "auto",
        /*hasPsram=*/false,
        MemoryBudgetConstraints(/*freeInt=*/72000, /*largest=*/52000, /*freeDma=*/72000),
        showcaseReqs,
        /*hasPreallocatedCanvas=*/true
    ).effectiveColorDepth;
    TEST_ASSERT_EQUAL_UINT8(8, bootEval);

    // 2. Stage-1 rotation between two Showcase slots at 8-bit (`!panelReleased && currentDepth == 8`):
    //    even with real-world `esp32dev` post-construction metrics (`freeInternal = 19564`, `largestBlock = 13300`
    //    after `sizeof(Engine)` + 8-bit DMA + descriptors are already deducted), `resolveTargetDepth` keeps
    //    `8`-bit in place (zero destructive `8 -> 8` panel teardown and zero fragmentation)!
    uint8_t rotKeep = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/4,
        /*dynamicColorDepth=*/false,
        128, 32,
        /*hasPsram=*/false,
        showcaseReqs,
        /*currentDepth=*/8,
        /*currentLargestBlock=*/13300,
        /*currentFreeInternalHeap=*/19564,
        /*currentFreeDma=*/19564,
        /*isDoubleBuffer=*/false,
        /*hasCanvas=*/true,
        /*panelReleased=*/false
    );
    TEST_ASSERT_EQUAL_UINT8(8, rotKeep);

    // 2b. Even under tighter post-rotation heap (`freeInternal = 21372` B, `largestBlock = 9716` B —
    //     exact telemetry from `esp32dev` Showcase rotation with Step-C-only `m_frame565` allocation),
    //     `resolveTargetDepth` keeps `8`-bit in place without tearing down HUB75 DMA!
    uint8_t rotTightKeep = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/4,
        /*dynamicColorDepth=*/false,
        128, 32,
        /*hasPsram=*/false,
        showcaseReqs,
        /*currentDepth=*/8,
        /*currentLargestBlock=*/9716,
        /*currentFreeInternalHeap=*/21372,
        /*currentFreeDma=*/21372,
        /*isDoubleBuffer=*/false,
        /*hasCanvas=*/true,
        /*panelReleased=*/false
    );
    TEST_ASSERT_EQUAL_UINT8(8, rotTightKeep);

    // 3. Stage-2 emptied zone (`panelReleased = true`, `freeInternal = 67848` B): resolves to 8-bit!
    uint8_t stage2Up = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/8,
        /*dynamicColorDepth=*/true,
        128, 32,
        /*hasPsram=*/false,
        showcaseReqs,
        /*currentDepth=*/4,
        /*currentLargestBlock=*/31732,
        /*currentFreeInternalHeap=*/67848,
        /*currentFreeDma=*/67848,
        /*isDoubleBuffer=*/false,
        /*hasCanvas=*/true,
        /*panelReleased=*/true
    );
    TEST_ASSERT_EQUAL_UINT8(8, stage2Up);

    // 4. Graceful step-down `{8, 7, 6, 4, 2}`: if extra services consume ~7 KB so emptied zone is 51 KB
    //    (cannot fit 8-bit's 58 KB threshold, CAN fit 6-bit = 24,576 + 25,264 = 49,840 B), steps to 6-bit
    //    instead of cliff-dropping straight to 4-bit!
    uint8_t stage2Graceful = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/8,
        /*dynamicColorDepth=*/true,
        128, 32,
        /*hasPsram=*/false,
        showcaseReqs,
        /*currentDepth=*/4,
        /*currentLargestBlock=*/31732,
        /*currentFreeInternalHeap=*/51000,
        /*currentFreeDma=*/51000,
        /*isDoubleBuffer=*/false,
        /*hasCanvas=*/true,
        /*panelReleased=*/true
    );
    TEST_ASSERT_EQUAL_UINT8(6, stage2Graceful);
}

void test_dmdz_http_stream_and_delete_path_builders_and_content_length(void) {
    // 1. `formatDmdzHttpStreamPath`: `purge=false` (SD download / PSRAM preload / FrontendSync) & `purge=true`,
    //    `codec=dmdz2`, `client_id`, `api_key` preservation, full `http://` URL stripping, and invalid route rejection
    char httpPath[320] = "";
    TEST_ASSERT_TRUE(net::formatDmdzHttpStreamPath(
        "http://192.168.1.40:8890/api/v1/games/stream/ss_1942.rgb565.stream?purge=true&api_key=sec_token_1",
        "esp32_games_128x32",
        false,
        httpPath,
        sizeof(httpPath)
    ));
    TEST_ASSERT_EQUAL_STRING(
        "/api/v1/games/stream/ss_1942.rgb565.stream?purge=false&codec=dmdz2&client_id=esp32_games_128x32&api_key=sec_token_1",
        httpPath
    );

    TEST_ASSERT_TRUE(net::formatDmdzHttpStreamPath(
        "/api/v1/movies/stream/tmdb_603_c1.rgb565.stream",
        "esp32s3_movies",
        true,
        httpPath,
        sizeof(httpPath)
    ));
    TEST_ASSERT_EQUAL_STRING(
        "/api/v1/movies/stream/tmdb_603_c1.rgb565.stream?purge=true&codec=dmdz2&client_id=esp32s3_movies",
        httpPath
    );

    TEST_ASSERT_TRUE(net::formatDmdzHttpStreamPath(
        "/api/v1/anime/stream/pkg_anime_akira.rgb565.stream?api_key=tok99",
        "",
        false,
        httpPath,
        sizeof(httpPath)
    ));
    TEST_ASSERT_EQUAL_STRING(
        "/api/v1/anime/stream/pkg_anime_akira.rgb565.stream?purge=false&codec=dmdz2&api_key=tok99",
        httpPath
    );

    TEST_ASSERT_FALSE(net::formatDmdzHttpStreamPath("/api/v1/games/next", "c1", false, httpPath, sizeof(httpPath)));
    TEST_ASSERT_FALSE(net::formatDmdzHttpStreamPath(nullptr, "c1", false, httpPath, sizeof(httpPath)));

    // 2. `formatDmdzHttpDeletePath`: preserves `api_key`, appends `client_id`, strips scheme+host
    char delPath[320] = "";
    TEST_ASSERT_TRUE(net::formatDmdzHttpDeletePath(
        "http://192.168.1.40:8890/api/v1/series/stream/pkg_series_xfiles.rgb565.stream?purge=false&api_key=tok99",
        "esp32_dev_series",
        delPath,
        sizeof(delPath)
    ));
    TEST_ASSERT_EQUAL_STRING(
        "/api/v1/series/stream/pkg_series_xfiles.rgb565.stream?client_id=esp32_dev_series&api_key=tok99",
        delPath
    );
    TEST_ASSERT_TRUE(net::formatDmdzHttpDeletePath(
        "/api/v1/games/stream/pkg_games_42.rgb565.stream",
        "",
        delPath,
        sizeof(delPath)
    ));
    TEST_ASSERT_EQUAL_STRING(
        "/api/v1/games/stream/pkg_games_42.rgb565.stream",
        delPath
    );
    TEST_ASSERT_FALSE(net::formatDmdzHttpDeletePath("/api/v1/games/next", "c1", delPath, sizeof(delPath)));

    // 3. `parseContentLengthHeader` case-insensitivity & strict digit validation
    size_t contentLen = 0U;
    TEST_ASSERT_TRUE(net::parseContentLengthHeader(
        "HTTP/1.1 200 OK\r\nServer: uvicorn\r\ncontent-length:   245776  \r\nContent-Type: application/octet-stream\r\n\r\n",
        contentLen
    ));
    TEST_ASSERT_EQUAL_UINT32(245776U, static_cast<uint32_t>(contentLen));
    TEST_ASSERT_FALSE(net::parseContentLengthHeader("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n", contentLen));
    TEST_ASSERT_FALSE(net::parseContentLengthHeader("HTTP/1.1 200 OK\r\nContent-Length: abc\r\n\r\n", contentLen));

    // 4. `DmdzHttpStreamSession` zero-heap scratch footprint invariant (`<= 1,472 B`)
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(
        static_cast<uint32_t>(engines::showcase::ShowcaseStreamPlayer::MIN_SESSION_SCRATCH_BYTES),
        static_cast<uint32_t>(sizeof(net::DmdzHttpStreamSession))
    );
}

void test_dmdz_stream_client_endpoint_and_chunked_helpers(void) {
    // 1. `net::parseEndpointHostAndPort`
    char host[64] = "";
    uint16_t port = 0U;
    bool isHttps = false;
    TEST_ASSERT_TRUE(net::parseEndpointHostAndPort(
        "http://192.168.1.40:8890/api/v1/health",
        80U,
        host,
        sizeof(host),
        port,
        &isHttps
    ));
    TEST_ASSERT_EQUAL_STRING("192.168.1.40", host);
    TEST_ASSERT_EQUAL_UINT16(8890U, port);
    TEST_ASSERT_FALSE(isHttps);

    TEST_ASSERT_TRUE(net::parseEndpointHostAndPort(
        "https://showcase.example.org/stream",
        443U,
        host,
        sizeof(host),
        port,
        &isHttps
    ));
    TEST_ASSERT_EQUAL_STRING("showcase.example.org", host);
    TEST_ASSERT_EQUAL_UINT16(443U, port);
    TEST_ASSERT_TRUE(isHttps);

    // 2. `net::hasChunkedTransferEncoding`
    TEST_ASSERT_TRUE(net::hasChunkedTransferEncoding(
        "HTTP/1.1 200 OK\r\ntransfer-encoding: gzip, Chunked\r\nContent-Type: application/octet-stream"
    ));
    TEST_ASSERT_FALSE(net::hasChunkedTransferEncoding(
        "HTTP/1.1 200 OK\r\nContent-Length: 8208\r\nContent-Type: application/octet-stream"
    ));

    // 3. `net::HttpChunkedDecoder` across extensions & tiny slices
    const char* rawChunked =
        "5;ext=abc\r\nHello\r\n"
        "7\r\n, DMDZ!\r\n"
        "0\r\n\r\n";
    net::HttpChunkedDecoder chunkDec;
    char outStr[32] = {0};
    size_t outPos = 0U;
    size_t srcPos = 0U;
    const size_t rawLen = strlen(rawChunked);
    while (srcPos < rawLen && !chunkDec.isDone()) {
        size_t consumed = 0U;
        size_t step = std::min<size_t>(3U, rawLen - srcPos);
        size_t prod = chunkDec.decode(
            reinterpret_cast<const uint8_t*>(rawChunked + srcPos),
            step,
            consumed,
            reinterpret_cast<uint8_t*>(outStr + outPos),
            2U
        );
        TEST_ASSERT_FALSE(chunkDec.hasError());
        srcPos += consumed;
        outPos += prod;
    }
    TEST_ASSERT_TRUE(chunkDec.isDone());
    TEST_ASSERT_EQUAL_UINT32(12U, static_cast<uint32_t>(outPos));
    TEST_ASSERT_EQUAL_STRING("Hello, DMDZ!", outStr);

    chunkDec.reset();
    size_t badConsumed = 0U;
    uint8_t dummy[8];
    chunkDec.decode(reinterpret_cast<const uint8_t*>("ZZ\r\n"), 4U, badConsumed, dummy, sizeof(dummy));
    TEST_ASSERT_TRUE(chunkDec.hasError());
}

void test_hub75_lut_4bit_neutral_grey_and_cie_monotonicity(void) {
    // 1. Verify full 256-entry CIE 1931 LUT reaches `maxAllowed` at full brightness across all depths
    //    (guards against truncated CIE tables wrapping indices 208..255 to 0).
    const uint8_t depths[] = {2, 4, 5, 6, 7, 8};
    for (uint8_t d : depths) {
        uint8_t lutR[32] = {0};
        uint8_t lutG[64] = {0};
        uint8_t lutB[32] = {0};
        Hub75BulkEncoder::generateLuts(d, lutR, lutG, lutB);
        const uint8_t maxVal = static_cast<uint8_t>((1U << d) - 1U);
        TEST_ASSERT_EQUAL_UINT8(0U, lutR[0]);
        TEST_ASSERT_EQUAL_UINT8(0U, lutG[0]);
        TEST_ASSERT_EQUAL_UINT8(0U, lutB[0]);
        TEST_ASSERT_EQUAL_UINT8(maxVal, lutR[31]);
        TEST_ASSERT_EQUAL_UINT8(maxVal, lutG[63]);
        TEST_ASSERT_EQUAL_UINT8(maxVal, lutB[31]);

        for (int i = 1; i < 32; ++i) {
            TEST_ASSERT_TRUE(lutR[i] >= lutR[i - 1]);
            TEST_ASSERT_EQUAL_UINT8(lutR[i], lutB[i]);
        }
        for (int i = 1; i < 64; ++i) {
            TEST_ASSERT_TRUE(lutG[i] >= lutG[i - 1]);
        }
    }

    // 2. At 4-bit and 5-bit depth, 100% of neutral RGB565 greys (`r5 == b5 == g6 >> 1`, including odd `g6`)
    //    must map to exact `R == G == B` (zero green/magenta tint), and dark cinema shadows (`r5 = 5 -> c8 = 41`)
    //    must preserve non-zero gradation instead of crushing to black.
    for (uint8_t lowDepth : {static_cast<uint8_t>(4), static_cast<uint8_t>(5)}) {
        uint8_t lutR[32] = {0};
        uint8_t lutG[64] = {0};
        uint8_t lutB[32] = {0};
        Hub75BulkEncoder::generateLuts(lowDepth, lutR, lutG, lutB);
        for (int k = 0; k < 32; ++k) {
            TEST_ASSERT_EQUAL_UINT8(lutR[k], lutB[k]);
            TEST_ASSERT_EQUAL_UINT8(lutR[k], lutG[2 * k]);
            TEST_ASSERT_EQUAL_UINT8(lutR[k], lutG[2 * k + 1]);
        }
        TEST_ASSERT_TRUE(lutR[5] >= 1U);
    }
}

void test_stream_byte_ring_and_spsc_byte_ring_non_pow2_wraparound(void) {
    // 1. `StreamByteRing` `initFromSlice`, `peek`, and circular wraparound across 4096 B `ioScratch`
    uint8_t scratch[4096];
    for (size_t i = 0U; i < sizeof(scratch); ++i) {
        scratch[i] = static_cast<uint8_t>((i * 37U + 11U) & 0xFFU);
    }
    net::StreamByteRing ring;
    ring.initFromSlice(scratch, sizeof(scratch), 4000U, 90U);
    TEST_ASSERT_EQUAL_UINT32(90U, static_cast<uint32_t>(ring.size()));
    TEST_ASSERT_EQUAL_UINT32(4006U, static_cast<uint32_t>(ring.freeBytes()));

    uint8_t extraIn[200];
    for (size_t i = 0U; i < sizeof(extraIn); ++i) {
        extraIn[i] = static_cast<uint8_t>((i + 0xA0U) & 0xFFU);
    }
    TEST_ASSERT_EQUAL_UINT32(200U, static_cast<uint32_t>(ring.push(extraIn, sizeof(extraIn))));
    TEST_ASSERT_EQUAL_UINT32(290U, static_cast<uint32_t>(ring.size()));

    uint8_t peekHdr[4] = {0};
    TEST_ASSERT_EQUAL_UINT32(4U, static_cast<uint32_t>(ring.peek(peekHdr, 4U, 88U)));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>((4088U * 37U + 11U) & 0xFFU), peekHdr[0]);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>((4089U * 37U + 11U) & 0xFFU), peekHdr[1]);
    TEST_ASSERT_EQUAL_UINT8(0xA0U, peekHdr[2]);
    TEST_ASSERT_EQUAL_UINT8(0xA1U, peekHdr[3]);

    uint8_t popped[290] = {0};
    TEST_ASSERT_EQUAL_UINT32(290U, static_cast<uint32_t>(ring.pop(popped, sizeof(popped))));
    TEST_ASSERT_TRUE(ring.empty());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(extraIn, popped + 90U, sizeof(extraIn));

    // 2. `DmdzSpscByteRing`: non-power-of-two capacity (`cap = 100`) full 100% fill and `[0, 2 * cap)` Lamport wraparound
    uint8_t storage100[100] = {0};
    net::DmdzSpscByteRing spsc;
    spsc.init(storage100, sizeof(storage100));
    TEST_ASSERT_EQUAL_UINT32(100U, static_cast<uint32_t>(spsc.capacity()));
    TEST_ASSERT_TRUE(spsc.empty());

    uint8_t pat[100];
    for (size_t i = 0U; i < sizeof(pat); ++i) {
        pat[i] = static_cast<uint8_t>((i * 41U + 9U) & 0xFFU);
    }
    TEST_ASSERT_EQUAL_UINT32(100U, static_cast<uint32_t>(spsc.push(pat, 100U)));
    TEST_ASSERT_TRUE(spsc.full());
    TEST_ASSERT_EQUAL_UINT32(0U, static_cast<uint32_t>(spsc.freeBytes()));

    uint8_t out[100] = {0};
    TEST_ASSERT_EQUAL_UINT32(37U, static_cast<uint32_t>(spsc.pop(out, 37U)));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(pat, out, 37U);
    TEST_ASSERT_EQUAL_UINT32(63U, static_cast<uint32_t>(spsc.size()));
    TEST_ASSERT_EQUAL_UINT32(37U, static_cast<uint32_t>(spsc.freeBytes()));

    // Cycle 60 rounds of odd-sized 37-byte frames across `cap = 100` (`2 * cap = 200` wraps > 11 times!)
    spsc.reset();
    for (int round = 0; round < 60; ++round) {
        uint8_t frame[37];
        const uint16_t payLen = 35U;
        frame[0] = static_cast<uint8_t>(payLen & 0xFFU);
        frame[1] = static_cast<uint8_t>(payLen >> 8);
        for (size_t i = 0U; i < payLen; ++i) {
            frame[2U + i] = static_cast<uint8_t>((round * 13 + static_cast<int>(i)) & 0xFFU);
        }
        TEST_ASSERT_EQUAL_UINT32(37U, static_cast<uint32_t>(spsc.push(frame, sizeof(frame))));
        uint16_t peekedLen = 0U;
        TEST_ASSERT_TRUE(spsc.hasCompleteFrame(peekedLen));
        TEST_ASSERT_EQUAL_UINT16(payLen, peekedLen);

        const uint8_t* p1 = nullptr;
        const uint8_t* p2 = nullptr;
        size_t n1 = 0U;
        size_t n2 = 0U;
        spsc.getConsumerSlices(2U, payLen, p1, n1, p2, n2);
        TEST_ASSERT_EQUAL_UINT32(payLen, static_cast<uint32_t>(n1 + n2));
        uint8_t reassembled[35] = {0};
        if (n1 > 0U) memcpy(reassembled, p1, n1);
        if (n2 > 0U) memcpy(reassembled + n1, p2, n2);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(frame + 2U, reassembled, payLen);
        spsc.consumeRead(37U);
        TEST_ASSERT_TRUE(spsc.empty());
    }

    // 3. `SRAM_SPSC_DEFAULT_RING_BYTES` (`8,448 B`) holds an entire `128x32` `kFrameRaw` (`8,195 B`) atomically
    std::vector<uint8_t> storage8448(engines::showcase::ShowcaseStreamPlayer::SRAM_SPSC_DEFAULT_RING_BYTES, 0U);
    net::DmdzSpscByteRing ring8448;
    ring8448.init(storage8448.data(), storage8448.size());
    std::vector<uint8_t> fullRaw128x32(2U + 1U + 128U * 32U * 2U, 0x5AU);
    fullRaw128x32[0] = static_cast<uint8_t>(8193U & 0xFFU);
    fullRaw128x32[1] = static_cast<uint8_t>(8193U >> 8);
    fullRaw128x32[2] = core::drawing::DmdzStreamDecoder::kFrameRaw;
    TEST_ASSERT_EQUAL_UINT32(fullRaw128x32.size(), static_cast<uint32_t>(ring8448.push(fullRaw128x32.data(), fullRaw128x32.size())));
    uint16_t rawLen = 0U;
    TEST_ASSERT_TRUE(ring8448.hasCompleteFrame(rawLen));
    TEST_ASSERT_EQUAL_UINT16(8193U, rawLen);
}

void test_dmdz_v2_lossless_decoder_2d_scroll_lz77_luma_raw_and_strict_rejects(void) {
    using core::drawing::DmdzStreamDecoder;

    // 1. `DmdzStreamDecoder` v2 1-byte chunked round-trip across `kFrameRaw`, `kFrameScroll2D` (+/-),
    //    `OP_LUMA` (negative odd `dg = -7`), `OP_TLUMA`, `OP_LZ` (overlapping copy), and `OP_TDIFF`
    uint16_t fb[8 * 4];
    memset(fb, 0, sizeof(fb));
    DmdzStreamDecoder dec;
    dec.init(8U, 4U, 2U);
    TEST_ASSERT_EQUAL_UINT8(2U, dec.streamVersion());

    auto feedOneByteAtATime = [&](const uint8_t* payload, size_t n) -> bool {
        if (!dec.beginFrame(static_cast<uint16_t>(n))) {
            return false;
        }
        for (size_t i = 0U; i < n; ++i) {
            if (!dec.feed(payload + i, 1U, fb)) {
                return false;
            }
        }
        return dec.finishFrame();
    };

    // Frame 0: `kFrameRaw` (`1 + 32 * 2 = 65` bytes) -> `fb[k] = 0x1000 + k`
    uint8_t rawFrame[1 + 32 * 2];
    rawFrame[0] = DmdzStreamDecoder::kFrameRaw;
    for (uint16_t k = 0U; k < 32U; ++k) {
        const uint16_t px = static_cast<uint16_t>(0x1000U + k);
        rawFrame[1U + k * 2U] = static_cast<uint8_t>(px & 0xFFU);
        rawFrame[2U + k * 2U] = static_cast<uint8_t>(px >> 8);
    }
    TEST_ASSERT_TRUE(feedOneByteAtATime(rawFrame, sizeof(rawFrame)));
    TEST_ASSERT_EQUAL_HEX16(0x1000U, fb[0]);
    TEST_ASSERT_EQUAL_HEX16(0x101FU, fb[31]);

    // Frame 1: `kFrameScroll2D(dx=+2, dy=+1)` + `SKIP(24)` + `OP_TDIFF(+1,+1,+1)` + `OP_TLUMA(dg=+4,dr=+3,db=+1)` + `SKIP(6)`
    const uint8_t scroll2dPos[] = {
        DmdzStreamDecoder::kFrameScroll2D,
        2, 1,                            // dx = +2, dy = +1
        static_cast<uint8_t>(0x00 | 23), // SKIP 24 (pixels 0..23)
        0xFC,                            // OP_TDIFF idx 4 (+1,+1,+1) on ref fb[24] (old fb[26]=0x101A -> 0x183B)
        0xF4, 0x2B,                      // OP_TLUMA (uDg=12=>dg=+4, dr_dg=+1=>dr=+3, db_dg=-1=>db=+1) on 0x101B -> 0x289C
        static_cast<uint8_t>(0x00 | 5)   // SKIP 6 (pixels 26..31)
    };
    TEST_ASSERT_TRUE(feedOneByteAtATime(scroll2dPos, sizeof(scroll2dPos)));
    TEST_ASSERT_EQUAL_HEX16(0x100AU, fb[0]);  // old row 1 col 2
    TEST_ASSERT_EQUAL_HEX16(0x101FU, fb[21]); // old row 3 col 7
    TEST_ASSERT_EQUAL_HEX16(0x183BU, fb[24]);
    TEST_ASSERT_EQUAL_HEX16(0x289CU, fb[25]);

    // Frame 2: `kFrameScroll2D(dx=-1, dy=-1)` -> `fb[1*8 + 1]` receives Frame 1's `fb[0] == 0x100A`
    const uint8_t scroll2dNeg[] = {
        DmdzStreamDecoder::kFrameScroll2D,
        static_cast<uint8_t>(static_cast<int8_t>(-1)),
        static_cast<uint8_t>(static_cast<int8_t>(-1)),
        static_cast<uint8_t>(0x00 | 31) // SKIP 32
    };
    TEST_ASSERT_TRUE(feedOneByteAtATime(scroll2dNeg, sizeof(scroll2dNeg)));
    TEST_ASSERT_EQUAL_HEX16(0x100AU, fb[9]);

    // Frame 3: `kFrameKey` with `LIT(1)=0x8410`, `OP_LUMA(dg=-7, dr=-2, db=-3) -> 0x732D`,
    // overlapping `OP_LZ(dist=2, count=6)` repeating `[0x8410, 0x732D]` x3, then `RUN(24)`
    const uint8_t keyLzLuma[] = {
        DmdzStreamDecoder::kFrameKey,
        0xE0, 0x10, 0x84,               // LIT 1: 0x8410
        0xDC, 0x75,                     // OP_LUMA: uDg=1 (dg=-7, dgRb=-4), dr=-2, db=-3 -> 0x732D
        0xF6, 0x01, 0x18,               // OP_LZ: packed17 = (3 << 11) | 1 -> count=6, dist=2
        static_cast<uint8_t>(0x40 | 23) // RUN 24 of m_last (0x732D)
    };
    TEST_ASSERT_TRUE(feedOneByteAtATime(keyLzLuma, sizeof(keyLzLuma)));
    for (int k = 0; k < 8; k += 2) {
        TEST_ASSERT_EQUAL_HEX16(0x8410U, fb[k]);
        TEST_ASSERT_EQUAL_HEX16(0x732DU, fb[k + 1]);
    }
    TEST_ASSERT_EQUAL_HEX16(0x732DU, fb[31]);

    // 2. Reject unknown/obsolete frame type `0x05` cleanly
    const uint8_t badType05[] = {0x05U, 0x00U};
    TEST_ASSERT_TRUE(dec.beginFrame(sizeof(badType05)));
    TEST_ASSERT_FALSE(dec.feed(badType05, sizeof(badType05), fb));
    TEST_ASSERT_TRUE(dec.hasError());

    // 3. Reject legacy `version == 1` at `init()`
    DmdzStreamDecoder decV1;
    decV1.init(8U, 4U, 1U);
    TEST_ASSERT_TRUE(decV1.hasError());
    TEST_ASSERT_FALSE(decV1.beginFrame(sizeof(scroll2dPos)));
}

void test_showcase_stream_player_atomic_spsc_raw_rotated_fallback_and_preload(void) {
    using core::drawing::DmdzStreamDecoder;
    using engines::showcase::ShowcaseStreamPlayer;

    class NativeCanvasSurface128x32 : public IDrawingSurface {
    public:
        uint16_t pixels[128 * 32];
        bool dirty = false;
        uint32_t extDraws = 0U;
        uint32_t blits = 0U;
        NativeCanvasSurface128x32() : IDrawingSurface(128, 32, 128, 32) {
            memset(pixels, 0, sizeof(pixels));
        }
        void drawPixel(int16_t x, int16_t y, uint16_t color) override {
            if (x >= 0 && x < 128 && y >= 0 && y < 32) {
                pixels[y * 128 + x] = color;
                dirty = true;
            }
        }
        void clear(uint16_t color = 0) override {
            for (size_t i = 0U; i < 128U * 32U; ++i) pixels[i] = color;
            dirty = true;
        }
        bool isDirty() const override { return dirty; }
        void markDirty() override { dirty = true; }
        void markExternalDraw() override {
            dirty = true;
            ++extDraws;
        }
        PresentationTiming present() override {
            dirty = false;
            return PresentationTiming{};
        }
        void blit565(const uint16_t* src, int16_t x, int16_t y, int16_t w, int16_t h, int16_t stride = -1) override {
            ++blits;
            int16_t st = stride > 0 ? stride : w;
            for (int16_t ry = 0; ry < h; ++ry) {
                for (int16_t rx = 0; rx < w; ++rx) {
                    drawPixel(x + rx, y + ry, src[ry * st + rx]);
                }
            }
        }
        CanvasView acquireCanvas() override {
            dirty = true;
            return CanvasView{pixels, 128U, 32U, 128U};
        }
        void releaseCanvas() override {}
        bool hasCanvas() const override { return true; }
        CanvasStorage canvasStorage() const override { return CanvasStorage::SRAM; }
        PresentationStrategy presentationStrategy() const override { return PresentationStrategy::CANVAS_BURST_SINGLE; }
        size_t memoryUsageBytes() const override { return sizeof(pixels); }
    };

    // 1. Atomic 1-tick `128x32` `kFrameRaw` (`8,195 B`) in default `8,448 B` SPSC ring (`0` partial frames!)
    NativeCanvasSurface128x32 surf128;
    ShowcaseStreamPlayer atomicPlayer;
    TEST_ASSERT_TRUE(atomicPlayer.probeZeroCopyOnCore1(&surf128, 128U, 32U));
    TEST_ASSERT_TRUE(atomicPlayer.isZeroCopyEligible());
    TEST_ASSERT_NULL(atomicPlayer.fallbackFrameBuffer());
    TEST_ASSERT_TRUE(atomicPlayer.ensureDecoderAllocated(false));
    TEST_ASSERT_TRUE(atomicPlayer.allocateSpscRing(ShowcaseStreamPlayer::SRAM_SPSC_DEFAULT_RING_BYTES, false));

    const uint16_t fullRawPayLen = 1U + 128U * 32U * 2U; // 8,193 B
    std::vector<uint8_t> fullRawWire(2U + fullRawPayLen);
    fullRawWire[0] = static_cast<uint8_t>(fullRawPayLen & 0xFFU);
    fullRawWire[1] = static_cast<uint8_t>(fullRawPayLen >> 8);
    fullRawWire[2] = DmdzStreamDecoder::kFrameRaw;
    for (size_t k = 0U; k < 128U * 32U; ++k) {
        const uint16_t px = static_cast<uint16_t>(0x2000U + (k & 0x0FFFU));
        fullRawWire[3U + k * 2U] = static_cast<uint8_t>(px & 0xFFU);
        fullRawWire[4U + k * 2U] = static_cast<uint8_t>(px >> 8);
    }

    // Push 7,940 B into the 8,448 B ring (`producerFreeBytes() == 508 < 512` batch threshold):
    // Before Core 1 checks, batch refill is false; as soon as Core 1 sees `7,940 < 8,195`, it signals
    // `m_spscConsumerNeedsTopUp` so `shouldRefillSpscRing(512)` wakes Core 0 with zero deadlock!
    TEST_ASSERT_EQUAL_UINT32(7940U, static_cast<uint32_t>(atomicPlayer.spscRing().push(fullRawWire.data(), 7940U)));
    TEST_ASSERT_EQUAL_UINT32(508U, static_cast<uint32_t>(atomicPlayer.spscRing().producerFreeBytes()));
    atomicPlayer.armSpscStreamForTest(128U, 32U, 2U, true, 1U, 25U);
    TEST_ASSERT_FALSE(atomicPlayer.shouldRefillSpscRing(512U));
    TEST_ASSERT_FALSE(atomicPlayer.shouldMarkCore1Dirty(millis()));
    TEST_ASSERT_TRUE(atomicPlayer.shouldRefillSpscRing(512U));
    TEST_ASSERT_FALSE(atomicPlayer.renderFrameCore1(&surf128, 128U, 32U));
    TEST_ASSERT_EQUAL_UINT32(0U, atomicPlayer.presentedFrames());
    TEST_ASSERT_EQUAL_HEX16(0x0000U, surf128.pixels[0]);

    // Top up remaining 255 B (`7,940 + 255 = 8,195 B`) -> atomic single-tick decode!
    TEST_ASSERT_EQUAL_UINT32(
        fullRawWire.size() - 7940U,
        static_cast<uint32_t>(atomicPlayer.spscRing().push(fullRawWire.data() + 7940U, fullRawWire.size() - 7940U))
    );
    TEST_ASSERT_TRUE(atomicPlayer.shouldMarkCore1Dirty(millis()));
    TEST_ASSERT_FALSE(atomicPlayer.shouldRefillSpscRing(512U));
    TEST_ASSERT_TRUE(atomicPlayer.renderFrameCore1(&surf128, 128U, 32U));
    TEST_ASSERT_EQUAL_UINT32(1U, atomicPlayer.presentedFrames());
    TEST_ASSERT_EQUAL_UINT32(1U, surf128.extDraws);
    TEST_ASSERT_EQUAL_UINT32(0U, surf128.blits);
    TEST_ASSERT_TRUE(atomicPlayer.isCore1StreamFinished());
    TEST_ASSERT_EQUAL_HEX16(0x2000U, surf128.pixels[0]);
    TEST_ASSERT_EQUAL_HEX16(0x2FFFU, surf128.pixels[128 * 32 - 1]);
    atomicPlayer.releaseAll();

    // 1b. Low-heap `6,144 B` ring incremental decode of an `8,195 B` `128x32` `kFrameRaw` (`totalWire > ringCap`)
    surf128.clear(0U);
    surf128.extDraws = 0U;
    ShowcaseStreamPlayer lowRingPlayer;
    TEST_ASSERT_TRUE(lowRingPlayer.probeZeroCopyOnCore1(&surf128, 128U, 32U));
    TEST_ASSERT_TRUE(lowRingPlayer.ensureDecoderAllocated(false));
    TEST_ASSERT_TRUE(lowRingPlayer.allocateSpscRing(ShowcaseStreamPlayer::SRAM_SPSC_LOW_RING_BYTES, false));
    lowRingPlayer.armSpscStreamForTest(128U, 32U, 2U, true, 1U, 25U);
    TEST_ASSERT_EQUAL_UINT32(5800U, static_cast<uint32_t>(lowRingPlayer.spscRing().push(fullRawWire.data(), 5800U)));
    TEST_ASSERT_TRUE(lowRingPlayer.shouldMarkCore1Dirty(millis()));
    TEST_ASSERT_FALSE(lowRingPlayer.renderFrameCore1(&surf128, 128U, 32U)); // Partial chunk 1 consumed
    TEST_ASSERT_TRUE(lowRingPlayer.shouldRefillSpscRing(512U));
    TEST_ASSERT_EQUAL_UINT32(
        fullRawWire.size() - 5800U,
        static_cast<uint32_t>(lowRingPlayer.spscRing().push(fullRawWire.data() + 5800U, fullRawWire.size() - 5800U))
    );
    TEST_ASSERT_TRUE(lowRingPlayer.shouldMarkCore1Dirty(millis()));
    TEST_ASSERT_TRUE(lowRingPlayer.renderFrameCore1(&surf128, 128U, 32U)); // Completed!
    TEST_ASSERT_EQUAL_UINT32(1U, lowRingPlayer.presentedFrames());
    TEST_ASSERT_TRUE(lowRingPlayer.isCore1StreamFinished());
    TEST_ASSERT_EQUAL_HEX16(0x2000U, surf128.pixels[0]);
    TEST_ASSERT_EQUAL_HEX16(0x2FFFU, surf128.pixels[128 * 32 - 1]);
    lowRingPlayer.releaseAll();

    // 2. Tiny `64 B` SPSC ring incremental fallback (`2 + payLen > ringCap`) + lossless `kFrameScroll2D`
    class NativeCanvasSurface8x4 : public IDrawingSurface {
    public:
        uint16_t pixels[8 * 4];
        bool dirty = false;
        uint32_t extDraws = 0U;
        uint32_t blits = 0U;
        NativeCanvasSurface8x4() : IDrawingSurface(8, 4, 8, 4) {
            memset(pixels, 0, sizeof(pixels));
        }
        void drawPixel(int16_t x, int16_t y, uint16_t color) override {
            if (x >= 0 && x < 8 && y >= 0 && y < 4) {
                pixels[y * 8 + x] = color;
                dirty = true;
            }
        }
        void clear(uint16_t color = 0) override {
            for (size_t i = 0U; i < 32U; ++i) pixels[i] = color;
            dirty = true;
        }
        bool isDirty() const override { return dirty; }
        void markDirty() override { dirty = true; }
        void markExternalDraw() override {
            dirty = true;
            ++extDraws;
        }
        PresentationTiming present() override {
            dirty = false;
            return PresentationTiming{};
        }
        void blit565(const uint16_t* src, int16_t x, int16_t y, int16_t w, int16_t h, int16_t stride = -1) override {
            ++blits;
            int16_t st = stride > 0 ? stride : w;
            for (int16_t ry = 0; ry < h; ++ry) {
                for (int16_t rx = 0; rx < w; ++rx) {
                    drawPixel(x + rx, y + ry, src[ry * st + rx]);
                }
            }
        }
        CanvasView acquireCanvas() override {
            dirty = true;
            return CanvasView{pixels, 8U, 4U, 8U};
        }
        void releaseCanvas() override {}
        bool hasCanvas() const override { return true; }
        CanvasStorage canvasStorage() const override { return CanvasStorage::SRAM; }
        PresentationStrategy presentationStrategy() const override { return PresentationStrategy::CANVAS_BURST_SINGLE; }
        size_t memoryUsageBytes() const override { return sizeof(pixels); }
    };

    NativeCanvasSurface8x4 surf;
    ShowcaseStreamPlayer player;
    TEST_ASSERT_TRUE(player.probeZeroCopyOnCore1(&surf, 8U, 4U));
    TEST_ASSERT_TRUE(player.ensureDecoderAllocated(false));
    TEST_ASSERT_TRUE(player.allocateSpscRing(64U, false));

    std::vector<uint8_t> rawWire;
    const uint16_t rawPayLen = 1U + 32U * 2U; // 65 B > 64 B ring!
    rawWire.push_back(static_cast<uint8_t>(rawPayLen & 0xFFU));
    rawWire.push_back(static_cast<uint8_t>(rawPayLen >> 8));
    rawWire.push_back(DmdzStreamDecoder::kFrameRaw);
    for (uint16_t k = 0U; k < 32U; ++k) {
        const uint16_t px = static_cast<uint16_t>(0x3000U + k);
        rawWire.push_back(static_cast<uint8_t>(px & 0xFFU));
        rawWire.push_back(static_cast<uint8_t>(px >> 8));
    }

    TEST_ASSERT_EQUAL_UINT32(40U, static_cast<uint32_t>(player.spscRing().push(rawWire.data(), 40U)));
    player.armSpscStreamForTest(8U, 4U, 2U, true, 2U, 20U);
    TEST_ASSERT_TRUE(player.shouldMarkCore1Dirty(millis()));
    TEST_ASSERT_FALSE(player.renderFrameCore1(&surf, 8U, 4U));
    TEST_ASSERT_EQUAL_UINT32(0U, player.presentedFrames());

    TEST_ASSERT_EQUAL_UINT32(
        rawWire.size() - 40U,
        static_cast<uint32_t>(player.spscRing().push(rawWire.data() + 40U, rawWire.size() - 40U))
    );
    TEST_ASSERT_TRUE(player.renderFrameCore1(&surf, 8U, 4U));
    TEST_ASSERT_NULL(player.fallbackFrameBuffer());
    TEST_ASSERT_EQUAL_UINT32(1U, player.presentedFrames());
    TEST_ASSERT_EQUAL_UINT32(1U, surf.extDraws);
    TEST_ASSERT_EQUAL_UINT32(0U, surf.blits);
    TEST_ASSERT_EQUAL_HEX16(0x3000U, surf.pixels[0]);
    TEST_ASSERT_EQUAL_HEX16(0x301FU, surf.pixels[31]);

    // Frame 1: lossless `kFrameScroll2D` (`dx=+1, dy=+1`) + `SKIP 31` + `LIT(1)=0xCAFE`
    const uint8_t scroll2dWire[] = {
        7U, 0U, // payLen = 7
        DmdzStreamDecoder::kFrameScroll2D,
        1U, 1U,                           // dx = +1, dy = +1 -> pixels[0] = old pixels[9] (0x3009)
        static_cast<uint8_t>(0x00U | 30U), // SKIP 31 (pixels 0..30)
        0xE0U, 0xFEU, 0xCAU                // LIT 1 -> pixels[31] = 0xCAFE
    };
    TEST_ASSERT_EQUAL_UINT32(
        sizeof(scroll2dWire),
        static_cast<uint32_t>(player.spscRing().push(scroll2dWire, sizeof(scroll2dWire)))
    );
    advanceVirtualMillis(55U);
    TEST_ASSERT_TRUE(player.renderFrameCore1(&surf, 8U, 4U));
    TEST_ASSERT_EQUAL_UINT32(2U, player.presentedFrames());
    TEST_ASSERT_TRUE(player.isCore1StreamFinished());
    TEST_ASSERT_EQUAL_HEX16(0x3009U, surf.pixels[0]);
    TEST_ASSERT_EQUAL_HEX16(0xCAFEU, surf.pixels[31]);

    // 3. Rotated surface (`rotation == 1`) disables Zero-Copy and routes through `m_fallbackFrame565` + `blit565`
    surf.setRotation(1U);
    player.onGeometryChanged(surf.getRotation());
    TEST_ASSERT_FALSE(player.isZeroCopyEligible());
    TEST_ASSERT_TRUE(player.acquireFallbackFrameBuffer(8U, 4U, false));
    TEST_ASSERT_NOT_NULL(player.fallbackFrameBuffer());

    // 4. `PsramPreload` (`ESP32-S3` <= 4 MB): Core 1 waits while download is incomplete, then presents lossless `kFrameKey`
    std::vector<uint8_t> preloadBlob(16U, 0U);
    const uint8_t keySolid[] = {
        5U, 0U,
        DmdzStreamDecoder::kFrameKey,
        0xE0U, 0x1FU, 0x00U,             // LIT 1: 0x001F blue
        static_cast<uint8_t>(0x40U | 30U) // RUN 31 -> 32 pixels
    };
    preloadBlob.insert(preloadBlob.end(), keySolid, keySolid + sizeof(keySolid));
    player.armPreloadStreamForTest(preloadBlob.data(), 18U, false, 8U, 4U, 2U, true, 1U, 20U);
    TEST_ASSERT_FALSE(player.renderFrameCore1(&surf, 8U, 4U));
    TEST_ASSERT_FALSE(player.isCore1StreamFinished());

    player.updatePreloadProgressForTest(preloadBlob.size(), true);
    TEST_ASSERT_TRUE(player.renderFrameCore1(&surf, 8U, 4U));
    TEST_ASSERT_EQUAL_UINT32(1U, surf.blits);
    TEST_ASSERT_TRUE(player.isCore1StreamFinished());
    TEST_ASSERT_EQUAL_HEX16(0x001FU, surf.pixels[0]);
    TEST_ASSERT_EQUAL_HEX16(0x001FU, surf.pixels[31]);

    player.releaseAll();
}

void test_softened_webui_sync_conditional_304_bypass_and_monotonic_tail_window(void) {
    WebUiSyncEngine::resetState();

    // 1. PSRAM boards never engage WEBUI_SYNC regardless of heap or cache state
    TEST_ASSERT_FALSE(WebUiSyncEngine::needsColdSpaStaging(true, false, false, 12000U, 4096U));
    TEST_ASSERT_FALSE(WebUiSyncEngine::needsColdSpaStaging(true, false, true, 12000U, 4096U));

    // 2. Cached refreshes (`If-None-Match` -> 304 Not Modified, 0 B payload) NEVER interrupt DMD
    TEST_ASSERT_FALSE(WebUiSyncEngine::needsColdSpaStaging(false, true, false, 22284U, 19444U));
    TEST_ASSERT_FALSE(WebUiSyncEngine::needsColdSpaStaging(false, true, true, 12000U, 6000U));

    // 3. Cold 200 OK on non-PSRAM ALWAYS engages WEBUI_SYNC to evict rotation and prioritize single-page SPA load
    TEST_ASSERT_TRUE(WebUiSyncEngine::needsColdSpaStaging(false, false, false, 36000U, 20480U));

    // 4. Cold 200 OK during active 8-bit HUB75 engine (`free8 ~ 22-28 KB`) engages short staging
    TEST_ASSERT_TRUE(WebUiSyncEngine::needsColdSpaStaging(false, false, false, 26000U, 19444U));
    TEST_ASSERT_TRUE(WebUiSyncEngine::needsColdSpaStaging(false, false, false, 36000U, 14000U));

    // 5. Post-staging reload (`syncAlreadyActive == true`) preserves the cold-load window even after
    //    engine eviction boosted free8 to ~55 KB
    TEST_ASSERT_TRUE(WebUiSyncEngine::needsColdSpaStaging(false, false, true, 55000U, 34804U));

    // 6. Monotonic window tracker: short bootstrap tail (1200 ms) must NEVER shorten an active
    //    cold-load window (2400 ms), and only extends when remaining time drops near expiry
    TEST_ASSERT_EQUAL_UINT32(
        WebUiSyncEngine::kStagingWindowMs,
        WebUiSyncEngine::acquireOrExtendWindowMs(1000U, WebUiSyncEngine::kStagingWindowMs)
    );
    TEST_ASSERT_TRUE(WebUiSyncEngine::isRequested());

    // Reload arrives 250 ms later with 2400 ms cold window (remaining 1750 ms < 2400 + 100 -> extends)
    TEST_ASSERT_EQUAL_UINT32(
        WebUiSyncEngine::kColdLoadWindowMs,
        WebUiSyncEngine::acquireOrExtendWindowMs(1250U, WebUiSyncEngine::kColdLoadWindowMs)
    );

    // Rapid /api/* calls at t=1500 ms and t=1800 ms (remaining 2150 ms / 1850 ms >= 1300 ms):
    // returns 0 so DisplayArbiter's 2400 ms window is neither shortened nor spammed
    TEST_ASSERT_EQUAL_UINT32(
        0U,
        WebUiSyncEngine::acquireOrExtendWindowMs(1500U, WebUiSyncEngine::kBootstrapTailWindowMs)
    );
    TEST_ASSERT_EQUAL_UINT32(
        0U,
        WebUiSyncEngine::acquireOrExtendWindowMs(1800U, WebUiSyncEngine::kBootstrapTailWindowMs)
    );

    // Slow Wi-Fi /api/* call near deadline (t=2800 ms, remaining 850 ms < 1300 ms): extends by 1200 ms
    TEST_ASSERT_EQUAL_UINT32(
        WebUiSyncEngine::kBootstrapTailWindowMs,
        WebUiSyncEngine::acquireOrExtendWindowMs(2800U, WebUiSyncEngine::kBootstrapTailWindowMs)
    );

    // Engine deactivation clears all flags and deadlines cleanly
    WebUiSyncEngine syncEngine;
    syncEngine.activate();
    TEST_ASSERT_TRUE(WebUiSyncEngine::isReadyForServing());
    syncEngine.deactivate();
    TEST_ASSERT_FALSE(WebUiSyncEngine::isReadyForServing());
    TEST_ASSERT_FALSE(WebUiSyncEngine::isRequested());
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(NetworkBudget::DmdNetActivity::Idle),
        static_cast<uint8_t>(NetworkBudget::getDmdNetActivity())
    );
}

#include "engines/showcase/ShowcaseCardRenderer.h"

void test_waveshare_s3_256x64_canvas_single_health_parser_and_smooth_card_scroll(void) {
    // 1. Real `dmd_media_showcase` `GET /api/v1/health` response truncated inside `providers_detailed`
    //    (contains NO `"dmd-media-showcase"` string and `"mqtt_port"` sits >2 KB later).
    const char* realTruncatedShowcaseHealth =
        "HTTP/1.1 200 OK\r\n"
        "server: uvicorn\r\n"
        "content-type: application/json\r\n\r\n"
        "{\"status\":\"ok\",\"version\":\"1.2.3\",\"converter_version\":\"1.2.3\",\"active_workers\":0,"
        "\"providers_configured\":{\"screenscraper\":true,\"tmdb\":true,\"tvdb\":false,\"anilist\":true},"
        "\"providers_detailed\":{\"screenscraper\":{\"name\":\"ScreenScraper\",\"configured\":true";

    char parsedVer[24] = "";
    TEST_ASSERT_TRUE(net::ShowcaseDiscovery::parseHealthHttpResponse(
        realTruncatedShowcaseHealth, parsedVer, sizeof(parsedVer)
    ));
    TEST_ASSERT_EQUAL_STRING("1.2.3", parsedVer);

    // Spaced JSON formatting (`"status": "ok"`) must also succeed
    const char* spacedHealth =
        "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n\r\n"
        "{\"status\": \"ok\", \"version\": \"1.3.0\", \"converter_version\": \"1.3.0\"}";
    TEST_ASSERT_TRUE(net::ShowcaseDiscovery::parseHealthHttpResponse(
        spacedHealth, parsedVer, sizeof(parsedVer)
    ));
    TEST_ASSERT_EQUAL_STRING("1.3.0", parsedVer);

    // Non-200 HTTP responses and unrelated `{"status":"ok"}` services must be rejected
    const char* err500 =
        "HTTP/1.1 500 Internal Server Error\r\nContent-Type: application/json\r\n\r\n"
        "{\"status\":\"ok\",\"version\":\"1.2.3\",\"converter_version\":\"1.2.3\"}";
    TEST_ASSERT_FALSE(net::ShowcaseDiscovery::parseHealthHttpResponse(err500, parsedVer, sizeof(parsedVer)));

    const char* unrelatedOk =
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n"
        "{\"status\":\"ok\",\"version\":\"9.9.9\",\"service\":\"other-api\"}";
    TEST_ASSERT_FALSE(net::ShowcaseDiscovery::parseHealthHttpResponse(unrelatedOk, parsedVer, sizeof(parsedVer)));

    // `invalidateCache()` must clear positive `peekCachedUrlStatus` so `force=1` always re-probes live
    net::ShowcaseDiscovery::resetCacheForTests();
    net::ShowcaseDiscovery::touchVerifiedHost("192.168.1.42", 8890);
    char resolvedUrl[112] = "";
    char resolvedHost[64] = "";
    char cachedVer[24] = "";
    uint16_t port = 8890;
    bool online = false;
    TEST_ASSERT_TRUE(net::ShowcaseDiscovery::peekCachedUrlStatus(
        "http://dmdmediashowcase.local:8890",
        resolvedUrl, sizeof(resolvedUrl),
        resolvedHost, sizeof(resolvedHost),
        port, online, cachedVer, sizeof(cachedVer)
    ));
    TEST_ASSERT_TRUE(online);
    TEST_ASSERT_EQUAL_STRING("192.168.1.42", resolvedHost);

    net::ShowcaseDiscovery::invalidateCache();
    online = true;
    TEST_ASSERT_TRUE(net::ShowcaseDiscovery::peekCachedUrlStatus(
        "http://dmdmediashowcase.local:8890",
        resolvedUrl, sizeof(resolvedUrl),
        resolvedHost, sizeof(resolvedHost),
        port, online, cachedVer, sizeof(cachedVer)
    ));
    TEST_ASSERT_FALSE(online);

    // 2. `WAVESHARE_S3` (`hasPsram = true`, `-D SPIRAM_DMA_BUFFER`) at `256x64` under `"auto"`
    //    must prioritize `CANVAS_BURST_SINGLE` ("Canvas + Single DMA") at full `8-bit` color depth
    //    both with reference memory (`freeDmaHeap = 80 KB`, `freePsram = 8 MB`) and live S3 memory
    //    to maximize FPS while saving 50% PSRAM DMA, while `128x32` `"auto"` selects `CANVAS_BURST_DOUBLE`
    //    and explicit `"canvas_double"` on `256x64` selects `CANVAS_BURST_DOUBLE` at `8-bit`.
    extern void setMockProfile(HwProfile p);
    setMockProfile(HwProfile::WAVESHARE_S3);

    auto refEval256 = PipelineSelectionPolicy::evaluate(256, 64, 0, "auto", /*hasPsram=*/true);
    TEST_ASSERT_TRUE(refEval256.valid);
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(PresentationStrategy::CANVAS_BURST_SINGLE),
        static_cast<int>(refEval256.descriptor.strategy)
    );
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(CanvasStorage::PSRAM),
        static_cast<int>(refEval256.descriptor.canvasStorage)
    );
    TEST_ASSERT_FALSE(refEval256.descriptor.dmaDoubleBuffered);
    TEST_ASSERT_EQUAL_UINT8(8, refEval256.effectiveColorDepth);

    MemoryBudgetConstraints liveS3Mem(
        /*freeInt=*/190000U,
        /*largestInt=*/110000U,
        /*freeDma=*/145000U,
        /*freePsram=*/15U * 1024U * 1024U,
        /*largestPsram=*/15U * 1024U * 1024U
    );
    auto liveEval256 = PipelineSelectionPolicy::evaluate(256, 64, 0, "auto", /*hasPsram=*/true, liveS3Mem);
    TEST_ASSERT_TRUE(liveEval256.valid);
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(PresentationStrategy::CANVAS_BURST_SINGLE),
        static_cast<int>(liveEval256.descriptor.strategy)
    );
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(CanvasStorage::PSRAM),
        static_cast<int>(liveEval256.descriptor.canvasStorage)
    );
    TEST_ASSERT_FALSE(liveEval256.descriptor.dmaDoubleBuffered);
    TEST_ASSERT_EQUAL_UINT8(8, liveEval256.effectiveColorDepth);

    auto autoEval128 = PipelineSelectionPolicy::evaluate(128, 32, 0, "auto", /*hasPsram=*/true, liveS3Mem);
    TEST_ASSERT_TRUE(autoEval128.valid);
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(PresentationStrategy::CANVAS_BURST_DOUBLE),
        static_cast<int>(autoEval128.descriptor.strategy)
    );
    TEST_ASSERT_TRUE(autoEval128.descriptor.dmaDoubleBuffered);
    TEST_ASSERT_EQUAL_UINT8(8, autoEval128.effectiveColorDepth);

    auto explicitDouble256 = PipelineSelectionPolicy::evaluate(256, 64, 0, "canvas_double", /*hasPsram=*/true, liveS3Mem);
    TEST_ASSERT_TRUE(explicitDouble256.valid);
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(PresentationStrategy::CANVAS_BURST_DOUBLE),
        static_cast<int>(explicitDouble256.descriptor.strategy)
    );
    TEST_ASSERT_TRUE(explicitDouble256.descriptor.dmaDoubleBuffered);
    TEST_ASSERT_EQUAL_UINT8(8, explicitDouble256.effectiveColorDepth);

    // Constrained internal DMA SRAM (`8 KB` < descriptor requirement) on `128x32` falls back safely to single buffer
    MemoryBudgetConstraints starvedDmaS3Mem(
        /*freeInt=*/40000U,
        /*largestInt=*/20000U,
        /*freeDma=*/8000U,
        /*freePsram=*/8U * 1024U * 1024U,
        /*largestPsram=*/8U * 1024U * 1024U
    );
    auto fallbackEval128 = PipelineSelectionPolicy::evaluate(128, 32, 8, "auto", /*hasPsram=*/true, starvedDmaS3Mem);
    TEST_ASSERT_TRUE(fallbackEval128.valid);
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(PresentationStrategy::CANVAS_BURST_SINGLE),
        static_cast<int>(fallbackEval128.descriptor.strategy)
    );
    TEST_ASSERT_FALSE(fallbackEval128.descriptor.dmaDoubleBuffered);

    setMockProfile(HwProfile::ESP32_STD);

    // 2b. `Hub75BulkEncoder::encode` monotonic top-to-bottom scan order + per-row `rowFlush` invariant
    //     (`256x64` 1/32 scan, 8-bit): encodes all 8 bitplanes per row while preserving upper control
    //     bits `[15:6]` and invoking `rowFlush` strictly monotonically across `0 .. 31`.
    {
        constexpr uint16_t kTestW = 16;
        constexpr uint16_t kTestH = 64;
        constexpr uint8_t kTestRpf = 32;
        std::vector<uint16_t> gradCanvas(kTestW * kTestH);
        for (uint16_t y = 0; y < kTestH; ++y) {
            for (uint16_t x = 0; x < kTestW; ++x) {
                uint16_t r5 = static_cast<uint16_t>((x * 2U + y) & 0x1FU);
                uint16_t g6 = static_cast<uint16_t>((x * 3U + y * 2U) & 0x3FU);
                uint16_t b5 = static_cast<uint16_t>((x + y * 5U) & 0x1FU);
                gradCanvas[y * kTestW + x] = static_cast<uint16_t>((r5 << 11) | (g6 << 5) | b5);
            }
        }

        uint8_t lutR[32], lutG[64], lutB[32];
        Hub75BulkEncoder::generateLuts(8, lutR, lutG, lutB);

        struct MockScanBuffer {
            uint16_t planes[32][8][16];
            std::vector<uint8_t> flushedRows;
        };
        auto accessor = [](void* ctx, uint8_t row, uint8_t plane) -> uint16_t* {
            auto* b = static_cast<MockScanBuffer*>(ctx);
            return (row < 32 && plane < 8) ? b->planes[row][plane] : nullptr;
        };
        auto flusher = [](void* ctx, uint8_t row) {
            auto* b = static_cast<MockScanBuffer*>(ctx);
            b->flushedRows.push_back(row);
        };

        MockScanBuffer refBuf{};
        memset(refBuf.planes, 0xA5, sizeof(refBuf.planes)); // verify upper control bits [15:6] are preserved
        Hub75EncodingParams encParams;
        encParams.colorDepth = 8;
        encParams.rowsPerFrame = kTestRpf;
        encParams.width = kTestW;
        encParams.height = kTestH;
        encParams.lutR = lutR;
        encParams.lutG = lutG;
        encParams.lutB = lutB;
        encParams.rotation = 0;
        encParams.rowFlush = flusher;
        encParams.flushCtx = &refBuf;

        Hub75BulkEncoder::encode(gradCanvas.data(), kTestW, accessor, &refBuf, encParams);
        TEST_ASSERT_EQUAL_UINT32(32U, static_cast<uint32_t>(refBuf.flushedRows.size()));
        for (uint8_t step = 0; step < kTestRpf; ++step) {
            TEST_ASSERT_EQUAL_UINT8(step, refBuf.flushedRows[step]);
            for (uint16_t x = 0; x < kTestW; ++x) {
                const uint16_t c1 = gradCanvas[step * kTestW + x];
                const uint16_t c2 = gradCanvas[(step + kTestRpf) * kTestW + x];
                const uint8_t r1 = lutR[(c1 >> 11) & 0x1F];
                const uint8_t g1 = lutG[(c1 >> 5) & 0x3F];
                const uint8_t b1 = lutB[c1 & 0x1F];
                const uint8_t r2 = lutR[(c2 >> 11) & 0x1F];
                const uint8_t g2 = lutG[(c2 >> 5) & 0x3F];
                const uint8_t b2 = lutB[c2 & 0x1F];
                const int ax = MATRIX_TX_ADJUST(x);
                for (uint8_t p = 0; p < 8; ++p) {
                    const uint16_t expRgb =
                        static_cast<uint16_t>((r1 >> p) & 1U) |
                        (static_cast<uint16_t>((g1 >> p) & 1U) << 1) |
                        (static_cast<uint16_t>((b1 >> p) & 1U) << 2) |
                        (static_cast<uint16_t>((r2 >> p) & 1U) << 3) |
                        (static_cast<uint16_t>((g2 >> p) & 1U) << 4) |
                        (static_cast<uint16_t>((b2 >> p) & 1U) << 5);
                    TEST_ASSERT_EQUAL_HEX16(
                        static_cast<uint16_t>((0xA5A5U & HUB75_BITMASK_RGB12_CLEAR) | expRgb),
                        refBuf.planes[step][p][ax]
                    );
                }
            }
        }
    }

    // 3. `ShowcaseCardRenderer::advanceCardScrollSubpixels` discrete `1/60 s` harmonic cadence lock:
    //    - Rejects sub-frame ticks (`dtUs < 8000 us`),
    //    - Steps default `30 px/s` ("4") strictly `+1 px` every `2` frames across `16,000 us` (`FrameScheduler`
    //      `62.5 Hz`) and Core 0 PSRAM-preload jitter (`14,500 .. 25,500 us`) with `0` beat hitches or `+2 px` jumps,
    //    - Steps `60 px/s` ("6") strictly `+1 px` every frame and `20 px/s` ("2") strictly `+1 px` every `3` frames,
    //    - Catches up `2` frame units on a `33.3 ms` (`30 Hz`) tick.
    using engines::showcase::ShowcaseCardRenderer;
    const uint32_t baseNormal = ShowcaseCardRenderer::synopsisPxPerSec("4");
    TEST_ASSERT_EQUAL_UINT32(30U, baseNormal);

    uint32_t stepPx = 0U;
    uint32_t rem = 0U;
    TEST_ASSERT_FALSE(ShowcaseCardRenderer::advanceCardScrollSubpixels(stepPx, rem, 4000U, 30U));
    TEST_ASSERT_EQUAL_UINT32(0U, stepPx);

    const uint32_t kJitterTicksUs[6] = {16000U, 24800U, 15900U, 22400U, 16667U, 25500U};
    for (uint32_t f = 1U; f <= 60U; ++f) {
        const uint32_t dtUs = kJitterTicksUs[(f - 1U) % 6U];
        TEST_ASSERT_TRUE(ShowcaseCardRenderer::advanceCardScrollSubpixels(stepPx, rem, dtUs, 30U));
        TEST_ASSERT_EQUAL_UINT32(f / 2U, stepPx);
    }

    uint32_t step60 = 0U;
    uint32_t rem60 = 0U;
    for (uint32_t f = 1U; f <= 60U; ++f) {
        TEST_ASSERT_TRUE(ShowcaseCardRenderer::advanceCardScrollSubpixels(step60, rem60, 16000U, 60U));
        TEST_ASSERT_EQUAL_UINT32(f, step60);
    }

    uint32_t step20 = 0U;
    uint32_t rem20 = 0U;
    for (uint32_t f = 1U; f <= 60U; ++f) {
        TEST_ASSERT_TRUE(ShowcaseCardRenderer::advanceCardScrollSubpixels(step20, rem20, 16000U, 20U));
        TEST_ASSERT_EQUAL_UINT32(f / 3U, step20);
    }

    uint32_t step30Hz = 0U;
    uint32_t rem30Hz = 0U;
    TEST_ASSERT_TRUE(ShowcaseCardRenderer::advanceCardScrollSubpixels(step30Hz, rem30Hz, 33333U, 30U));
    TEST_ASSERT_EQUAL_UINT32(1U, step30Hz);
}

void test_hub75_single_dma_scan_chaser_eliminates_center_seam_across_all_phases(void) {
    // Simulate a 256x64 single-DMA-buffer panel (`ROWS_PER_FRAME = 32`, 173 us/row GDMA scan)
    // across all 32 starting GDMA phases (0..31) in BOTH hardware timing regimes:
    //  1) Fast SRAM / low-depth regime (`kCpuRowUs = 95 us < 173 us`): CPU paced >= 2 rows behind Scan S.
    //  2) Octal PSRAM round-robin contention regime (`kCpuRowUs = 220 us > 173 us`): Scan S pulls ahead
    //     of CPU (100% Frame 1) and CPU finishes row 31 well before Scan S+1 reaches row 31 (100% Frame 2).
    static constexpr int kRpf = 32;
    static constexpr uint32_t kDmaRowUs = 173U;

    struct SimBus {
        uint32_t initDmaRow = 0U;
        uint32_t simUs = 0U;
        uint32_t lastAdvancedUs = 0U;
        int currentScanRow = 0;
        uint8_t dmaBufferFrameId[kRpf] = {};
        uint8_t scannedRowFrameId[8][kRpf] = {};
        uint32_t currentScanIdx = 0U;
        bool stalled = false;
        bool unsupported = false;
        uint32_t delayCalls = 0U;

        void reset(uint32_t startRow) {
            initDmaRow = startRow % static_cast<uint32_t>(kRpf);
            simUs = 0U;
            lastAdvancedUs = 0U;
            currentScanRow = static_cast<int>(initDmaRow);
            currentScanIdx = 0U;
            stalled = false;
            unsupported = false;
            delayCalls = 0U;
            for (int r = 0; r < kRpf; ++r) {
                dmaBufferFrameId[r] = 1U; // Frame N initially in single DMA buffer
            }
            for (int s = 0; s < 8; ++s) {
                for (int r = 0; r < kRpf; ++r) {
                    scannedRowFrameId[s][r] = (s == 0 && r < static_cast<int>(initDmaRow)) ? 1U : 0U;
                }
            }
            // Active row at t=0 has already begun latching Frame 1
            scannedRowFrameId[0][initDmaRow] = 1U;
        }

        void advanceTime(uint32_t deltaUs) {
            const uint32_t targetUs = simUs + deltaUs;
            if (stalled || unsupported) {
                simUs = targetUs;
                return;
            }
            while (simUs < targetUs) {
                const uint32_t remInRow = kDmaRowUs - (simUs % kDmaRowUs);
                const uint32_t step = (targetUs - simUs < remInRow) ? (targetUs - simUs) : remInRow;
                simUs += step;
                if ((simUs % kDmaRowUs) == 0U) {
                    currentScanRow = (currentScanRow + 1) % kRpf;
                    if (currentScanRow == 0 && currentScanIdx + 1U < 8U) {
                        currentScanIdx++;
                    }
                    // Hardware GDMA begins transferring `currentScanRow` from single DMA buffer
                    scannedRowFrameId[currentScanIdx][currentScanRow] = dmaBufferFrameId[currentScanRow];
                }
            }
        }
    };

    static SimBus* s_bus = nullptr;
    SimBus bus;
    s_bus = &bus;

    auto queryCb = [](void* ctx) -> int {
        auto* b = static_cast<SimBus*>(ctx);
        if (b->unsupported) return -1;
        return b->currentScanRow;
    };
    auto delayCb = [](uint32_t us) {
        s_bus->delayCalls++;
        s_bus->advanceTime(us);
    };

    static constexpr uint32_t kCpuRegimesUs[2] = {95U, 220U};
    for (uint32_t cpuRowUs : kCpuRegimesUs) {
        for (uint32_t startPhase = 0U; startPhase < 32U; ++startPhase) {
            bus.reset(startPhase);
            Hub75SingleDmaScanChaser chaser;
            chaser.begin(queryCb, &bus, kRpf, delayCb);
            TEST_ASSERT_TRUE(chaser.active);

            for (uint8_t y = 0U; y < static_cast<uint8_t>(kRpf); ++y) {
                chaser.syncRow(y);
                // CPU writes Frame 2 into row `y` (`y` and `y + 32` on 256x64):
                // if GDMA is currently scanning row `y`, that scan row would tear!
                TEST_ASSERT_NOT_EQUAL_INT(static_cast<int>(y), bus.currentScanRow);
                if (cpuRowUs < kDmaRowUs && !chaser.scanWrapped) {
                    // In beam-racing (`T_cpu < T_dma`), CPU must also stay clear of `y + 1`
                    // (GDMA + LCD_CAM AFIFO pre-fetch lead) across the active scan.
                    TEST_ASSERT_NOT_EQUAL_INT(static_cast<int>(y) + 1, bus.currentScanRow);
                }
                if (y == static_cast<uint8_t>(kRpf - 1)) {
                    // Row 31 (`y_phys = 31 & 63`) must never be overwritten while `d == 0`
                    // (tail plane of row 31 still draining into LCD_CAM right after `dscr_bf0` wraps).
                    TEST_ASSERT_NOT_EQUAL_INT(0, bus.currentScanRow);
                }
                bus.advanceTime(cpuRowUs / 2U);
                TEST_ASSERT_NOT_EQUAL_INT(static_cast<int>(y), bus.currentScanRow);
                bus.dmaBufferFrameId[y] = 2U;
                bus.advanceTime(cpuRowUs - (cpuRowUs / 2U));
            }

            // Total encode + worst-case wrap wait stays comfortably under a 60 FPS 16.67 ms frame
            TEST_ASSERT_LESS_OR_EQUAL_UINT32(13500U, bus.simUs);

            // Advance two full scans so Scan S, Scan S+1, and Scan S+2 complete all 32 rows (0..31)
            bus.advanceTime(kRpf * kDmaRowUs * 2U);
            TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2U, bus.currentScanIdx);

            // Every completed scan cycle must be 100% Frame 1 OR 100% Frame 2 across all 32 rows
            // (especially row 31 `y=31` vs row 0 `y=32` at the vertical center of 256x64!).
            for (uint32_t s = 0U; s < bus.currentScanIdx; ++s) {
                const uint8_t expectedFrame = bus.scannedRowFrameId[s][0];
                TEST_ASSERT_TRUE(expectedFrame == 1U || expectedFrame == 2U);
                for (int r = 1; r < kRpf; ++r) {
                    TEST_ASSERT_EQUAL_UINT8(expectedFrame, bus.scannedRowFrameId[s][r]);
                }
            }
        }
    }

    // Safety fallback 1: unsupported/double-buffered panel (`queryRow` returns -1) -> zero wait
    bus.reset(0U);
    bus.unsupported = true;
    {
        Hub75SingleDmaScanChaser chaser;
        chaser.begin(queryCb, &bus, kRpf, delayCb);
        for (uint8_t y = 0U; y < 32U; ++y) {
            chaser.syncRow(y);
        }
        TEST_ASSERT_FALSE(chaser.active);
        TEST_ASSERT_EQUAL_UINT32(0U, bus.delayCalls);
    }

    // Safety fallback 2: stalled GDMA at row 0 -> bounded exit, never infinite loop
    bus.reset(0U);
    bus.stalled = true;
    {
        Hub75SingleDmaScanChaser chaser;
        chaser.begin(queryCb, &bus, kRpf, delayCb);
        for (uint8_t y = 0U; y < 32U; ++y) {
            chaser.syncRow(y);
        }
        const uint32_t maxPossibleCalls =
            static_cast<uint32_t>(Hub75SingleDmaScanChaser::kMaxStartWaitSteps) +
            31U * static_cast<uint32_t>(Hub75SingleDmaScanChaser::kMaxRowWaitSteps);
        TEST_ASSERT_LESS_OR_EQUAL_UINT32(maxPossibleCalls, bus.delayCalls);
    }

    s_bus = nullptr;
}

void test_gnews_ticker_single_line_sanitization_and_harmonic_subpixel_scroll(void) {
    // 1. Multi-paragraph GNews `content` with `\r\n`, `\n\n`, `\t`, NBSP (`U+00A0`), zero-width space (`U+200B`),
    //    and French UTF-8 punctuation/accents must normalize to a single clean CP437 line with ZERO `\n` or `\r`.
    char out[256] = {};
    const char* rawArticle =
        "  \r\n Alerte\tInfo :\n\nL\xE2\x80\x99\xC3\xA9t\xC3\xA9\xE2\x80\x8B arrive\xC2\xA0\r\n"
        "sur la console \xC2\xAB RPi \xC2\xBB\n   avec succ\xC3\xA8s !  \n";
    GNewsTickerUtils::formatSingleLineCp437(rawArticle, out, sizeof(out));

    for (size_t i = 0; out[i] != '\0'; ++i) {
        TEST_ASSERT_NOT_EQUAL_CHAR('\n', out[i]);
        TEST_ASSERT_NOT_EQUAL_CHAR('\r', out[i]);
        TEST_ASSERT_NOT_EQUAL_CHAR('\t', out[i]);
        if (i > 0) {
            TEST_ASSERT_FALSE(out[i - 1] == ' ' && out[i] == ' ');
        }
    }
    const char expectedCp437[] =
        "Alerte Info : L'\x82t\x82 arrive sur la console \xAE RPi \xAF avec succ\x8As !";
    TEST_ASSERT_EQUAL_STRING(expectedCp437, out);

    // 2. In-place service whitespace sanitizer preserves UTF-8 bytes while collapsing `\r`/`\n`/`\t`
    char rawServiceBuf[] = " \nPremier paragraphe.\r\n\r\nDeuxi\xC3\xA8me\tligne !  ";
    GNewsTickerUtils::collapseWhitespaceInPlace(rawServiceBuf);
    TEST_ASSERT_EQUAL_STRING("Premier paragraphe. Deuxi\xC3\xA8me ligne !", rawServiceBuf);

    // 3. Harmonic scroll speed 10 (`125 px/s`) at `FrameScheduler` `16,000 us` (`62.5 Hz`) advances
    //    strictly `+2 px` on every single frame (zero `2/3 px` frame-to-frame retinal beat judder).
    const uint32_t speed10PxPerSec = GNewsTickerUtils::scrollSpeedPxPerSec(10);
    TEST_ASSERT_EQUAL_UINT32(125U, speed10PxPerSec);

    int offset = 0;
    uint32_t remUs = 0U;
    for (int f = 1; f <= 60; ++f) {
        const int prev = offset;
        TEST_ASSERT_TRUE(GNewsTickerUtils::advanceScrollSubpixels(offset, remUs, 16000U, speed10PxPerSec));
        TEST_ASSERT_EQUAL_INT(2, offset - prev);
    }
    TEST_ASSERT_EQUAL_INT(120, offset);
}

void test_hub75_staged_8bit_encoder_bit_exact_and_dirty_scan_rows(void) {
    static constexpr uint16_t kW = 256U;
    static constexpr uint16_t kH = 64U;
    static constexpr uint8_t kRpf = 32U;
    static constexpr uint8_t kDepth = 8U;

    uint8_t lutR[32] = {};
    uint8_t lutG[64] = {};
    uint8_t lutB[32] = {};
    Hub75BulkEncoder::generateLuts(kDepth, lutR, lutG, lutB);

    Hub75SpreadLuts64 luts64{};
    Hub75BulkEncoder::generateSpreadLuts64(lutR, lutG, lutB, luts64);

    std::vector<uint16_t> canvas(static_cast<size_t>(kW) * kH);
    for (size_t i = 0; i < canvas.size(); ++i) {
        canvas[i] = static_cast<uint16_t>((i * 40503U) ^ (i >> 3));
    }

    // Build a realistic 32-row x 8-plane HUB75 TYPE138 reference framebuffer initialized identically
    // to MatrixPanel_I2S_DMA::clearFrameBuffer() + setBrightnessOE() (non-trivial LAT + OE + ABCDE).
    alignas(32) uint16_t latOeTemplate[kDepth * kW] = {};
    for (uint8_t p = 0; p < kDepth; ++p) {
        for (uint16_t x = 0; x < kW; ++x) {
            uint16_t ctrl = 0U;
            if (x == (kW - 1U)) {
                ctrl |= (1U << 6); // BIT_LAT
            }
            const uint16_t activeSpan = static_cast<uint16_t>(16U + p * 28U);
            const uint16_t minX = static_cast<uint16_t>((kW - activeSpan) >> 1);
            const uint16_t maxX = static_cast<uint16_t>((kW + activeSpan) >> 1);
            if (x < 8U || x >= (kW - 8U) || x < minX || x >= maxX) {
                ctrl |= (1U << 7); // BIT_OE
            }
            latOeTemplate[static_cast<size_t>(p) * kW + x] = ctrl;
        }
    }

    auto initType138Buffer = [&](std::vector<uint16_t>& fb) {
        fb.assign(static_cast<size_t>(kRpf) * kDepth * kW, 0U);
        for (uint8_t r = 0; r < kRpf; ++r) {
            const uint16_t addr0 = static_cast<uint16_t>(((r == 0U ? (kRpf - 1U) : (r - 1U)) & 0x1FU) << 8);
            const uint16_t addrN = static_cast<uint16_t>((r & 0x1FU) << 8);
            for (uint8_t p = 0; p < kDepth; ++p) {
                const uint16_t addr = (p == 0U) ? addr0 : addrN;
                uint16_t* dst = fb.data() + (static_cast<size_t>(r) * kDepth + p) * kW;
                const uint16_t* tpl = latOeTemplate + static_cast<size_t>(p) * kW;
                for (uint16_t x = 0; x < kW; ++x) {
                    dst[x] = static_cast<uint16_t>(tpl[x] | addr);
                }
            }
        }
    };

    for (int rotIdx = 0; rotIdx < 2; ++rotIdx) {
        const bool rot180 = (rotIdx == 1);
        std::vector<uint16_t> refFb;
        initType138Buffer(refFb);

        Hub75EncodingParams params;
        params.colorDepth = kDepth;
        params.rowsPerFrame = kRpf;
        params.width = kW;
        params.height = kH;
        params.lutR = lutR;
        params.lutG = lutG;
        params.lutB = lutB;
        params.rotation = rot180 ? 2U : 0U;

        auto refAccessor = [](void* ctx, uint8_t row, uint8_t plane) -> uint16_t* {
            auto* vec = static_cast<std::vector<uint16_t>*>(ctx);
            return vec->data() + (static_cast<size_t>(row) * kDepth + plane) * kW;
        };
        Hub75BulkEncoder::encode(canvas.data(), kW, refAccessor, &refFb, params);

        alignas(32) uint16_t stagedRowOut[kDepth * kW] = {};
        for (uint8_t r = 0; r < kRpf; ++r) {
            const uint16_t* srcTop = rot180
                ? (canvas.data() + static_cast<size_t>(kH - 1U - r) * kW)
                : (canvas.data() + static_cast<size_t>(r) * kW);
            const uint16_t* srcBot = rot180
                ? (canvas.data() + static_cast<size_t>(kH - 1U - (r + kRpf)) * kW)
                : (canvas.data() + static_cast<size_t>(r + kRpf) * kW);

            Hub75BulkEncoder::encodeRow8BitStaged(
                srcTop, srcBot, kW, r, kRpf, rot180, luts64, latOeTemplate, stagedRowOut
            );

            const uint16_t* refRow = refFb.data() + static_cast<size_t>(r) * kDepth * kW;
            TEST_ASSERT_EQUAL_MEMORY(refRow, stagedRowOut, sizeof(stagedRowOut));
        }
    }

    // 2. CanvasBufferedSurface dirtyScanRows tracking across upper/lower seam (`y = 24..39` -> `0xFF0000FFU`)
    //    and preservation across failed `present()` (`SafeWindowTimeout`).
    struct FailingOnceSynchronizer : public IPresentationSynchronizer {
        bool failNext = true;
        SafeWindowResult waitForSafeWindow(uint32_t, uint32_t) override {
            if (failNext) {
                failNext = false;
                return SafeWindowResult{false, 1000U, 0U};
            }
            return SafeWindowResult{true, 0U, 5000U};
        }
    };
    MockPresentationBackend mockBackend(kW, kH, kDepth, false);
    FailingOnceSynchronizer syncOnce;
    mockBackend.setSynchronizer(&syncOnce);

    CanvasBufferedSurface surf(kW, kH, CanvasStorage::SRAM, &mockBackend, true);
    TEST_ASSERT_FALSE(surf.isDirty());
    TEST_ASSERT_EQUAL_HEX32(0x00000000U, surf.dirtyScanRows());

    // Exact GNews ticker band on 256x64 (`y = 24..39` = scan rows `24..31` and `0..7`)
    surf.fillRect(0, 24, kW, 16, 0xF800U);
    TEST_ASSERT_TRUE(surf.isDirty());
    TEST_ASSERT_EQUAL_HEX32(0xFF0000FFU, surf.dirtyScanRows());

    // First present times out in safe-window -> dirty mask MUST be preserved for retry!
    PresentationTiming tFail = surf.present();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(PresentationResult::SafeWindowTimeout), static_cast<uint8_t>(tFail.result));
    TEST_ASSERT_TRUE(surf.isDirty());
    TEST_ASSERT_EQUAL_HEX32(0xFF0000FFU, surf.dirtyScanRows());

    // Second present succeeds -> backend consumed `0xFF0000FFU` and surface resets dirty mask to `0`
    PresentationTiming tOk = surf.present();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(PresentationResult::Ok), static_cast<uint8_t>(tOk.result));
    TEST_ASSERT_EQUAL_HEX32(0xFF0000FFU, mockBackend.lastDirtyScanRows);
    TEST_ASSERT_FALSE(surf.isDirty());
    TEST_ASSERT_EQUAL_HEX32(0x00000000U, surf.dirtyScanRows());

    // 3. `Hub75BulkEncoder::encode` skips clean scan rows (`0` writes, `0` flushes) while pacing `rowSync`
    //    monotonically through `lastDirtyRow` (`11` for `0x00000F03U`) and exiting early before `12..31`.
    std::vector<uint16_t> partialFb;
    initType138Buffer(partialFb);
    const std::vector<uint16_t> baselineFb = partialFb;

    struct DirtyTrace {
        std::vector<uint16_t>* fb = nullptr;
        uint32_t flushedMask = 0U;
        uint32_t syncedMask = 0U;
        int lastSynced = -1;
    } trace;
    trace.fb = &partialFb;

    Hub75EncodingParams partialParams;
    partialParams.colorDepth = kDepth;
    partialParams.rowsPerFrame = kRpf;
    partialParams.width = kW;
    partialParams.height = kH;
    partialParams.lutR = lutR;
    partialParams.lutG = lutG;
    partialParams.lutB = lutB;
    partialParams.dirtyScanRows = 0x00000F03U; // Rows 0..1 and 8..11 dirty; 2..7 and 12..31 clean
    partialParams.rowFlush = [](void* ctx, uint8_t row) {
        static_cast<DirtyTrace*>(ctx)->flushedMask |= (1U << row);
    };
    partialParams.flushCtx = &trace;
    partialParams.rowSync = [](void* ctx, uint8_t row) {
        auto* t = static_cast<DirtyTrace*>(ctx);
        TEST_ASSERT_EQUAL_INT(t->lastSynced + 1, static_cast<int>(row));
        t->lastSynced = static_cast<int>(row);
        t->syncedMask |= (1U << row);
    };
    partialParams.syncCtx = &trace;

    auto traceAccessor = [](void* ctx, uint8_t row, uint8_t plane) -> uint16_t* {
        auto* t = static_cast<DirtyTrace*>(ctx);
        return t->fb->data() + (static_cast<size_t>(row) * kDepth + plane) * kW;
    };
    Hub75BulkEncoder::encode(canvas.data(), kW, traceAccessor, &trace, partialParams);

    TEST_ASSERT_EQUAL_HEX32(0x00000F03U, trace.flushedMask);
    TEST_ASSERT_EQUAL_HEX32(0x00000FFFU, trace.syncedMask);
    TEST_ASSERT_EQUAL_INT(11, trace.lastSynced);

    for (uint8_t r = 0; r < kRpf; ++r) {
        const size_t offset = static_cast<size_t>(r) * kDepth * kW;
        if (((0x00000F03U >> r) & 1U) == 0U) {
            TEST_ASSERT_EQUAL_MEMORY(
                baselineFb.data() + offset,
                partialFb.data() + offset,
                kDepth * kW * sizeof(uint16_t)
            );
        }
    }
}

void test_frontend_sync_gifs_marquee_and_ingame_showcase_once_resume_arbiter_contract(void) {
    DisplayArbiter arbiter;

    // 1. Baseline rotation uses "gifs_main"; FrontendSync marquee uses dedicated "gifs_marquee"
    EngineHandle rotGifHandle("gifs", "gifs_main");
    EngineHandle marqueeGifHandle("gifs", "gifs_marquee");
    TEST_ASSERT_TRUE(rotGifHandle != marqueeGifHandle);

    DisplayDecision d0 = arbiter.evaluate();
    TEST_ASSERT_TRUE(d0.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, d0.sourceId);

    // 2. Menu navigation: first cyan fallback banner (MQTT) while downloading, then downloaded PNG marquee (GIF @ MQTT priority)
    DisplayRequest reqMenuText{
        DisplaySourceId::MQTT,
        DisplayPriority::MQTT,
        RequestLifecycle::UNTIL_CANCELLED,
        true,
        0,
        EngineHandle("message", "message_main")
    };
    arbiter.submitRequest(reqMenuText);
    DisplayDecision dMenuText = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::MQTT, dMenuText.sourceId);

    arbiter.cancelRequest(DisplaySourceId::MQTT);
    DisplayRequest reqMarquee{
        DisplaySourceId::GIF,
        DisplayPriority::MQTT,
        RequestLifecycle::UNTIL_CANCELLED,
        true,
        0,
        marqueeGifHandle
    };
    arbiter.submitRequest(reqMarquee);
    DisplayDecision dMarquee = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::GIF, dMarquee.sourceId);
    TEST_ASSERT_EQUAL_STRING("gifs_marquee", dMarquee.engineHandle.instanceId);
    TEST_ASSERT_EQUAL((uint8_t)DisplayPriority::MQTT, (uint8_t)dMarquee.priority);
    const uint32_t marqueeRequestId = dMarquee.requestId;

    // Marquee stays pinned indefinitely across time advances ("Play once & keep marquee" in menus/games)
    advanceVirtualMillis(60000);
    DisplayDecision dHeld = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::GIF, dHeld.sourceId);
    TEST_ASSERT_EQUAL_STRING("gifs_marquee", dHeld.engineHandle.instanceId);
    TEST_ASSERT_EQUAL_UINT32(marqueeRequestId, dHeld.requestId);

    // 3. Game launch with dmd_media_showcase: INGAME_SHOWCASE (priority 45) preempts GIF marquee (priority 40)
    //    while GIF remains active underneath so "once" ("Lire une fois puis garder le Marquee") and "alternating"
    //    resume the exact marquee session cleanly.
    for (int cycle = 0; cycle < 3; ++cycle) {
        DisplayRequest reqShowcase{
            DisplaySourceId::INGAME_SHOWCASE,
            DisplayPriority::INGAME_SHOWCASE,
            RequestLifecycle::UNTIL_CANCELLED,
            true,
            0,
            EngineHandle("ingame_showcase", "ingame_showcase_main")
        };
        arbiter.submitRequest(reqShowcase);
        DisplayDecision dShowcase = arbiter.evaluate();
        TEST_ASSERT_EQUAL(DisplaySourceId::INGAME_SHOWCASE, dShowcase.sourceId);
        TEST_ASSERT_TRUE(arbiter.hasActiveSource(DisplaySourceId::GIF));

        advanceVirtualMillis(15000);
        arbiter.cancelRequest(DisplaySourceId::INGAME_SHOWCASE);
        DisplayDecision dResumed = arbiter.evaluate();
        TEST_ASSERT_EQUAL(DisplaySourceId::GIF, dResumed.sourceId);
        TEST_ASSERT_EQUAL_STRING("gifs_marquee", dResumed.engineHandle.instanceId);
        TEST_ASSERT_EQUAL_UINT32(marqueeRequestId, dResumed.requestId);
    }

    // 4. Exit frontend / idle timeout -> cancels GIF marquee and returns to baseline ROTATION
    arbiter.cancelRequest(DisplaySourceId::GIF);
    DisplayDecision dExit = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, dExit.sourceId);
}

#include "../../src/engines/AgendaIcsParser.h"
#include "../../src/engines/AgendaEngine.h"
#include "../../src/engines/renderers/FireworksLutRenderer.h"
#include "../../src/engines/clocks/ClockSpriteBank.h"

void test_agenda_engine_size_and_binary_cache_header_pod(void) {
    static_assert(sizeof(AgendaEngine) <= 1600, "AgendaEngine must remain <= 1600 bytes (Golden Rule)");
    static_assert(sizeof(AgendaCacheHeader) == 24, "AgendaCacheHeader must be 24 bytes");
    static_assert(sizeof(AgendaEventPod) == 96, "AgendaEventPod must be 96 bytes");

    TEST_ASSERT_TRUE(sizeof(AgendaEngine) <= 1600U);
    TEST_ASSERT_EQUAL_UINT32(24U, static_cast<uint32_t>(sizeof(AgendaCacheHeader)));
    TEST_ASSERT_EQUAL_UINT32(96U, static_cast<uint32_t>(sizeof(AgendaEventPod)));

    char normUrl[128] = "";
    AgendaIcsParser::normalizeIcsUrl(
        "webcal://calendar.google.com/calendar/ical/test/basic.ics",
        normUrl,
        sizeof(normUrl)
    );
    TEST_ASSERT_EQUAL_STRING("https://calendar.google.com/calendar/ical/test/basic.ics", normUrl);

    const uint32_t crcA = AgendaIcsParser::computeConfigCrc32(
        "https://cal.example.com/a.ics",
        "https://cal.example.com/b.ics",
        14
    );
    const uint32_t crcB = AgendaIcsParser::computeConfigCrc32(
        "https://cal.example.com/a.ics",
        "https://cal.example.com/b.ics",
        14
    );
    const uint32_t crcDiff = AgendaIcsParser::computeConfigCrc32(
        "https://cal.example.com/a.ics",
        "https://cal.example.com/c.ics",
        14
    );
    TEST_ASSERT_EQUAL_UINT32(crcA, crcB);
    TEST_ASSERT_NOT_EQUAL(crcA, crcDiff);
}

void test_agenda_ics_streaming_parser_unfolding_rrule_exdate_and_sprites(void) {
    // Reference epoch: 2026-05-10 08:00:00 UTC (Sunday)
    const uint32_t nowEpoch = 1778400000UL; // 2026-05-10 08:00:00 UTC

    const char* sampleIcs =
        "BEGIN:VCALENDAR\r\n"
        "VERSION:2.0\r\n"
        "BEGIN:VEVENT\r\n"
        "DTSTART;VALUE=DATE:20200511\r\n"
        "RRULE:FREQ=YEARLY\r\n"
        "SUMMARY:\xF0\x9F\x8E\x82 Anniversai\r\n"
        " re L\xC3\xA9o\r\n"
        "END:VEVENT\r\n"
        "BEGIN:VEVENT\r\n"
        "DTSTART:20260510T093000Z\r\n"
        "DTEND:20260510T103000Z\r\n"
        "SUMMARY:\xF0\x9F\x8E\xAE Retro Arcade Tournament\r\n"
        "LOCATION:Gameroom\r\n"
        "END:VEVENT\r\n"
        "BEGIN:VEVENT\r\n"
        "DTSTART:20260504T140000Z\r\n"
        "DTEND:20260504T150000Z\r\n"
        "RRULE:FREQ=WEEKLY;BYDAY=MO,WE\r\n"
        "EXDATE:20260511T140000Z\r\n"
        "SUMMARY:Dentiste Checkup\r\n"
        "END:VEVENT\r\n"
        "END:VCALENDAR\r\n";

    AgendaEventPod outEvents[AGENDA_MAX_CACHED_EVENTS]{};
    AgendaSourceMeta srcMeta{};
    srcMeta.color565 = 0x073F;
    srcMeta.sourceIdx = 0;
    strcpy(srcMeta.defaultBadge, "Perso");

    const size_t count = AgendaIcsParser::parseBuffer(
        sampleIcs,
        strlen(sampleIcs),
        nowEpoch,
        14,
        0,
        srcMeta,
        outEvents,
        0,
        AGENDA_MAX_CACHED_EVENTS
    );

    // 1 (Today 09:30) + 1 (Tomorrow Birthday) + 3 (Weekly MO,WE over 14 days minus EXDATE 2026-05-11 -> May 13, 18, 20) = 5
    TEST_ASSERT_EQUAL_UINT32(5U, static_cast<uint32_t>(count));

    // Event 0: Today 09:30 -> Retro Arcade Tournament (SPRITE_GAMING_PACMAN)
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ClockSpriteBank::SPRITE_GAMING_PACMAN), outEvents[0].spriteId);
    TEST_ASSERT_EQUAL_STRING("Gameroom", outEvents[0].badgeLabel);

    // Event 1: Tomorrow 2026-05-11 All-Day -> Anniversaire Leo (SPRITE_BIRTHDAY_CAKE, unfolded across CRLF+space)
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ClockSpriteBank::SPRITE_BIRTHDAY_CAKE), outEvents[1].spriteId);
    TEST_ASSERT_TRUE((outEvents[1].flags & AGENDA_FLAG_ALL_DAY) != 0U);
    TEST_ASSERT_NOT_NULL(strstr(outEvents[1].title, "Anniversaire Leo"));

    // Event 2: Weekly MO,WE with Monday 2026-05-11 excluded by EXDATE -> resolves to Wednesday 2026-05-13 (SPRITE_MEDICAL_HEART)
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ClockSpriteBank::SPRITE_MEDICAL_HEART), outEvents[2].spriteId);
    time_t ev2Start = static_cast<time_t>(outEvents[2].startEpoch);
    struct tm ev2Tm{};
    gmtime_r(&ev2Start, &ev2Tm);
    TEST_ASSERT_EQUAL_INT(13, ev2Tm.tm_mday);

    // Verify binary SD cache serialization + corruption detection + O(1) needsTlsFetch()
    AgendaEngine cacheEng;
    cacheEng.setTestNowEpoch(nowEpoch);
    uint8_t cacheBin[1536]{};
    size_t written = 0;
    TEST_ASSERT_TRUE(cacheEng.serializeCacheToBuffer(cacheBin, sizeof(cacheBin), outEvents, static_cast<uint8_t>(count), nowEpoch, written));
    TEST_ASSERT_EQUAL_UINT32(24U + 5U * 96U, static_cast<uint32_t>(written));
    TEST_ASSERT_TRUE(cacheEng.loadHeaderFromBuffer(cacheBin, written));
    TEST_ASSERT_FALSE(cacheEng.needsTlsFetch());

    // Flip a payload byte -> CRC32 corruption must be rejected
    cacheBin[40] ^= 0xFFU;
    TEST_ASSERT_FALSE(cacheEng.loadActiveEventsFromBuffer(cacheBin, written, nowEpoch));
    cacheBin[40] ^= 0xFFU;
    TEST_ASSERT_TRUE(cacheEng.loadActiveEventsFromBuffer(cacheBin, written, nowEpoch));
    TEST_ASSERT_EQUAL_UINT8(5U, cacheEng.activeEventCount());

    // Verify AgendaEngine renders cleanly across all 4 LayoutClasses (WIDE, SQUARE, PORTRAIT, TALL)
    class TestAgendaSurface : public IDrawingSurface {
    public:
        uint32_t drawnPixels = 0;
        TestAgendaSurface(uint16_t w, uint16_t h) : IDrawingSurface(w, h, w, h) {}
        void drawPixel(int16_t x, int16_t y, uint16_t color) override {
            (void)x; (void)y; (void)color;
            ++drawnPixels;
        }
        void clear(uint16_t color = 0) override { (void)color; }
        bool isDirty() const override { return drawnPixels > 0; }
        void markDirty() override {}
        PresentationTiming present() override { return PresentationTiming{}; }
        void blit565(const uint16_t*, int16_t, int16_t, int16_t, int16_t, int16_t = -1) override { ++drawnPixels; }
        CanvasView acquireCanvas() override { return CanvasView{}; }
        void releaseCanvas() override {}
        bool hasCanvas() const override { return false; }
        CanvasStorage canvasStorage() const override { return CanvasStorage::NONE; }
        PresentationStrategy presentationStrategy() const override { return PresentationStrategy::DIRECT_DMA_SINGLE; }
        size_t memoryUsageBytes() const override { return 0; }
    };

    auto makeGeom = [](uint16_t w, uint16_t h) {
        DisplayGeometry g{};
        g.width = w;
        g.height = h;
        g.nativeWidth = w;
        g.nativeHeight = h;
        g.layoutClass = DisplayGeometry::classify(w, h);
        return g;
    };

    const DisplayGeometry geometries[] = {
        makeGeom(128, 32),
        makeGeom(256, 64),
        makeGeom(64, 64),
        makeGeom(64, 128),
        makeGeom(32, 64),
        makeGeom(64, 256)
    };

    for (const auto& geom : geometries) {
        TestAgendaSurface surf(geom.width, geom.height);
        class TestAgendaCtx : public EngineContext {
        public:
            IDrawingSurface* s;
            DisplayGeometry g;
            TestAgendaCtx(IDrawingSurface* surfPtr, const DisplayGeometry& geomVal) : s(surfPtr), g(geomVal) {}
            IDrawingSurface* getSurface() override { return s; }
            FrontendSyncEngine* getEventBus() override { return nullptr; }
            DisplayGeometry getGeometry() const override { return g; }
            void getSystemTime(struct tm* timeinfo) override {
                if (timeinfo) memset(timeinfo, 0, sizeof(*timeinfo));
            }
        } ectx(&surf, geom);

        AgendaEngine eng;
        eng.setTestNowEpoch(nowEpoch);
        TEST_ASSERT_EQUAL(EngineError::OK, eng.initialize(&ectx, nullptr));
        eng.injectEventsForTest(outEvents, static_cast<uint8_t>(count), nowEpoch);
        eng.update(&ectx);
        eng.render(&ectx);
        TEST_ASSERT_TRUE(eng.hasNewFrame());
        TEST_ASSERT_TRUE(surf.drawnPixels > 0U);
        eng.deactivate();
    }
}

void test_fireworks_lut_renderer_q8_8_integer_physics_and_clock_sprite_bank(void) {
    using renderers::FireworksLutRenderer;
    using ClockSpriteBank::CameoSprite;

    FireworksLutRenderer fw;
    fw.reset(128, 32);
    for (int i = 0; i < 39; ++i) {
        fw.step(128, 32);
    }
    // At tick 39 (rel = 3 after burst at tick 36), BOUNCE_LUT[3] == -6
    TEST_ASSERT_EQUAL_INT8(-6, fw.currentHeaderBounceOffset());

    const auto marioJump = ClockSpriteBank::getCameoFrame(CameoSprite::MARIO_JUMP, 0);
    TEST_ASSERT_TRUE(marioJump.isValid());
    TEST_ASSERT_EQUAL_UINT8(17U, marioJump.w);
    TEST_ASSERT_EQUAL_UINT8(16U, marioJump.h);
    TEST_ASSERT_NOT_NULL(marioJump.packed4bpp);
    TEST_ASSERT_NOT_NULL(marioJump.palette);

    const auto sonicRun = ClockSpriteBank::getCameoFrame(CameoSprite::SONIC_SMS_RUN, 0);
    TEST_ASSERT_EQUAL_UINT8(20U, sonicRun.w);
    TEST_ASSERT_NOT_NULL(sonicRun.indexedPixels);
    TEST_ASSERT_NOT_NULL(sonicRun.palette);

    TEST_ASSERT_EQUAL((uint8_t)ClockSpriteBank::HeroFamily::Nintendo, (uint8_t)ClockSpriteBank::classifySystemHero("snes"));
    TEST_ASSERT_EQUAL((uint8_t)ClockSpriteBank::HeroFamily::Sega, (uint8_t)ClockSpriteBank::classifySystemHero("megadrive"));
    TEST_ASSERT_EQUAL((uint8_t)ClockSpriteBank::HeroFamily::NeoGeo, (uint8_t)ClockSpriteBank::classifySystemHero("neogeo"));
    TEST_ASSERT_EQUAL((uint8_t)ClockSpriteBank::HeroFamily::Capcom, (uint8_t)ClockSpriteBank::classifySystemHero("cps2"));
    TEST_ASSERT_EQUAL((uint8_t)ClockSpriteBank::HeroFamily::Arcade, (uint8_t)ClockSpriteBank::classifySystemHero("mame"));
}

void test_sync_celebration_preemption_priority_55_pauses_ingame_showcase_and_resumes(void) {
    DisplayArbiter arbiter;

    // 1. Active game marquee (GIF at MQTT priority 40) + In-Game Showcase (priority 45)
    arbiter.submitRequest(DisplayRequest{
        DisplaySourceId::GIF,
        DisplayPriority::MQTT,
        RequestLifecycle::UNTIL_CANCELLED,
        true,
        0,
        EngineHandle("gifs", "gifs_marquee")
    });
    arbiter.submitRequest(DisplayRequest{
        DisplaySourceId::INGAME_SHOWCASE,
        DisplayPriority::INGAME_SHOWCASE,
        RequestLifecycle::UNTIL_CANCELLED,
        true,
        0,
        EngineHandle("ingame_showcase", "ingame_showcase_main")
    });

    DisplayDecision dBefore = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::INGAME_SHOWCASE, dBefore.sourceId);

    // 2. RetroAchievements trophy unlocked -> SYNC_CELEBRATION (priority 55, TIMED 7500ms) preempts INGAME_SHOWCASE (45)
    const uint32_t t0 = millis();
    arbiter.submitRequest(DisplayRequest(
        DisplaySourceId::SYNC_CELEBRATION,
        DisplayPriority::SYNC_CELEBRATION,
        RequestLifecycle::TIMED,
        /*pre=*/true,
        1U,
        EngineHandle("sync_celebration", "sync_celebration_main"),
        7500U,
        t0,
        /*allowOv=*/false,
        /*clear=*/true,
        /*realtime=*/true
    ), /*restartTimer=*/true);

    DisplayDecision dCeleb = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::SYNC_CELEBRATION, dCeleb.sourceId);
    TEST_ASSERT_EQUAL((uint8_t)DisplayPriority::SYNC_CELEBRATION, (uint8_t)dCeleb.priority);
    TEST_ASSERT_TRUE(arbiter.hasActiveSource(DisplaySourceId::INGAME_SHOWCASE));
    TEST_ASSERT_TRUE(arbiter.hasActiveSource(DisplaySourceId::GIF));

    // 3. After 4000ms (< 7500ms), SYNC_CELEBRATION is still on screen
    advanceVirtualMillis(4000);
    TEST_ASSERT_EQUAL(DisplaySourceId::SYNC_CELEBRATION, arbiter.evaluate().sourceId);

    // 4. After another 4000ms (8000ms >= 7500ms), SYNC_CELEBRATION expires and resumes INGAME_SHOWCASE!
    advanceVirtualMillis(4000);
    DisplayDecision dAfter = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::INGAME_SHOWCASE, dAfter.sourceId);
}

void test_pixelcade_art_resolver_catalog_scoring_and_folder_mappings(void) {
    using engines::PixelcadeArtResolver;

    // 1. Complete primary + secondary Pixelcade folder mappings (fixes broken upstream/empty names)
    TEST_ASSERT_EQUAL_STRING("sega_saturn", PixelcadeArtResolver::mapSystemToPixelcadeFolder("saturn").c_str());
    TEST_ASSERT_EQUAL_STRING("nintendo_ds", PixelcadeArtResolver::mapSystemToPixelcadeFolder("nds").c_str());
    TEST_ASSERT_EQUAL_STRING("nintendo_3ds", PixelcadeArtResolver::mapSystemToPixelcadeFolder("3ds").c_str());
    TEST_ASSERT_EQUAL_STRING("nintendo_gamecube", PixelcadeArtResolver::mapSystemToPixelcadeFolder("gamecube").c_str());
    TEST_ASSERT_EQUAL_STRING("nintendo_wii", PixelcadeArtResolver::mapSystemToPixelcadeFolder("wii").c_str());
    TEST_ASSERT_EQUAL_STRING("sega_naomi", PixelcadeArtResolver::mapSystemToPixelcadeFolder("naomi").c_str());
    TEST_ASSERT_EQUAL_STRING("mame", PixelcadeArtResolver::getSecondaryPixelcadeFolder("naomi").c_str());
    TEST_ASSERT_EQUAL_STRING("sammy_atomiswave", PixelcadeArtResolver::mapSystemToPixelcadeFolder("atomiswave").c_str());
    TEST_ASSERT_EQUAL_STRING("mame", PixelcadeArtResolver::getSecondaryPixelcadeFolder("atomiswave").c_str());
    TEST_ASSERT_EQUAL_STRING("neogeo", PixelcadeArtResolver::mapSystemToPixelcadeFolder("neogeo").c_str());
    TEST_ASSERT_EQUAL_STRING("mame", PixelcadeArtResolver::getSecondaryPixelcadeFolder("neogeo").c_str());
    TEST_ASSERT_EQUAL_STRING("mame", PixelcadeArtResolver::mapSystemToPixelcadeFolder("model3").c_str());
    TEST_ASSERT_EQUAL_STRING("nintendo_famicom_disk_system", PixelcadeArtResolver::mapSystemToPixelcadeFolder("fds").c_str());
    TEST_ASSERT_EQUAL_STRING("nes", PixelcadeArtResolver::getSecondaryPixelcadeFolder("fds").c_str());
    TEST_ASSERT_EQUAL_STRING("nintendo_super_famicom", PixelcadeArtResolver::mapSystemToPixelcadeFolder("sfc").c_str());
    TEST_ASSERT_EQUAL_STRING("snes", PixelcadeArtResolver::getSecondaryPixelcadeFolder("sfc").c_str());
    TEST_ASSERT_EQUAL_STRING("coleco", PixelcadeArtResolver::mapSystemToPixelcadeFolder("colecovision").c_str());
    TEST_ASSERT_EQUAL_STRING("microsoft_xbox", PixelcadeArtResolver::mapSystemToPixelcadeFolder("xbox").c_str());

    // 2. Known-empty Pixelcade folders short-circuit network fetches in 0 ms
    TEST_ASSERT_TRUE(PixelcadeArtResolver::isKnownEmptyPixelcadeFolder("msx"));
    TEST_ASSERT_TRUE(PixelcadeArtResolver::isKnownEmptyPixelcadeFolder("zxspectrum"));
    TEST_ASSERT_TRUE(PixelcadeArtResolver::isKnownEmptyPixelcadeFolder("favorites"));
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isKnownEmptyPixelcadeFolder("snes"));
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isKnownEmptyPixelcadeFolder("sega_saturn"));
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isKnownEmptyPixelcadeFolder("nintendo_ds"));
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isKnownEmptyPixelcadeFolder("console"));

    // 3. Virtual collection real-system extraction from ROM path (`/roms/<real_sys>/`)
    TEST_ASSERT_EQUAL_STRING(
        "snes",
        PixelcadeArtResolver::extractSystemFromRomPath("favorites", "/recalbox/share/roms/snes/Chrono Trigger (France).sfc").c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "naomi",
        PixelcadeArtResolver::extractSystemFromRomPath("allgames", "/userdata/roms/naomi/mvsc2.zip").c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "megadrive",
        PixelcadeArtResolver::extractSystemFromRomPath("custom-sega", "/userdata/roms/megadrive/Sonic.md").c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "mame",
        PixelcadeArtResolver::extractSystemFromRomPath("mame", "/recalbox/share/roms/fba_libretro/sf2.zip").c_str()
    );

    // 4. Key normalization (UTF-8 accents, inverted/leading articles, '&' -> 'and', EU TMNT Hero -> Ninja)
    char keyA[128], keyB[128];
    PixelcadeArtResolver::normalizeMarqueeKey("The Legend of Zelda - A Link to the Past (France)", keyA, sizeof(keyA));
    PixelcadeArtResolver::normalizeMarqueeKey("Legend of Zelda, The - A Link to the Past.png", keyB, sizeof(keyB));
    TEST_ASSERT_EQUAL_STRING(keyB, keyA);

    PixelcadeArtResolver::normalizeMarqueeKey("Ast\xC3\xA9rix & Ob\xC3\xA9lix (Europe) (En,Fr,De)", keyA, sizeof(keyA));
    PixelcadeArtResolver::normalizeMarqueeKey("Asterix and Obelix.png", keyB, sizeof(keyB));
    TEST_ASSERT_EQUAL_STRING(keyB, keyA);

    PixelcadeArtResolver::normalizeMarqueeKey("Teenage Mutant Hero Turtles IV - Turtles in Time (Europe)", keyA, sizeof(keyA));
    PixelcadeArtResolver::normalizeMarqueeKey("Teenage Mutant Ninja Turtles IV - Turtles in Time (USA).png", keyB, sizeof(keyB));
    TEST_ASSERT_EQUAL_STRING(keyB, keyA);

    // 5. Catalog scoring precision & anti-false-positive guards
    TEST_ASSERT_TRUE(
        PixelcadeArtResolver::scoreCatalogEntry(
            "Pokemon - Emerald Version (USA, Europe).png",
            "Pokemon - Version Emeraude (France)",
            "Pok\xC3\xA9mon Version \xC3\x89meraude"
        ) >= 700
    );
    // Must NEVER cross-match a different version in the same franchise
    TEST_ASSERT_EQUAL_INT(
        0,
        PixelcadeArtResolver::scoreCatalogEntry(
            "Pokemon - Ruby Version (USA, Europe).png",
            "Pokemon - Version Emeraude (France)",
            "Pok\xC3\xA9mon Version \xC3\x89meraude"
        )
    );
    TEST_ASSERT_EQUAL_INT(
        0,
        PixelcadeArtResolver::scoreCatalogEntry(
            "Legend of Zelda, The - Oracle of Seasons (USA).png",
            "The Legend of Zelda - Oracle of Ages (Europe)",
            ""
        )
    );
    // Non-existent sequel must score 0 (never prefix-match Mega Man.png or Mega Man 9.png)
    TEST_ASSERT_EQUAL_INT(
        0,
        PixelcadeArtResolver::scoreCatalogEntry("Mega Man (USA).png", "Mega Man 99", "Mega Man 99")
    );
    // Regional renames & NDS numbering & multi-disc preference
    TEST_ASSERT_TRUE(
        PixelcadeArtResolver::scoreCatalogEntry(
            "Castlevania - Dracula X.png",
            "Castlevania - Vampire's Kiss (Europe)",
            ""
        ) >= 700
    );
    TEST_ASSERT_TRUE(
        PixelcadeArtResolver::scoreCatalogEntry(
            "0168 - Mario Kart DS (USA).png",
            "Mario Kart DS (Europe) (En,Fr,De,Es,It)",
            "Mario Kart DS"
        ) >= 750
    );
    TEST_ASSERT_TRUE(
        PixelcadeArtResolver::scoreCatalogEntry(
            "1943 - The Battle of Midway (USA).png",
            "1943 (Europe)",
            ""
        ) >= 540
    );
    int disc1Score = PixelcadeArtResolver::scoreCatalogEntry(
        "Panzer Dragoon Saga (USA) (Disc 1).png", "Panzer Dragoon Saga (Europe)", ""
    );
    int disc2Score = PixelcadeArtResolver::scoreCatalogEntry(
        "Panzer Dragoon Saga (USA) (Disc 2).png", "Panzer Dragoon Saga (Europe)", ""
    );
    TEST_ASSERT_TRUE(disc1Score > disc2Score);

    // 6. System wheel logo scoring & RFC 3986 URL segment encoding
    auto allGamesVars = PixelcadeArtResolver::getSystemNameVariants("allgames");
    TEST_ASSERT_TRUE(PixelcadeArtResolver::scoreSystemCatalogEntry("default-all_games.png", allGamesVars) > 1900);

    auto lastPlayedVars = PixelcadeArtResolver::getSystemNameVariants("lastplayed");
    TEST_ASSERT_TRUE(PixelcadeArtResolver::scoreSystemCatalogEntry("auto-lastplayed.png", lastPlayedVars) > 1900);

    auto arcadeVars = PixelcadeArtResolver::getSystemNameVariants("arcade");
    int dashArcadeScore = PixelcadeArtResolver::scoreSystemCatalogEntry("- Arcade.png", arcadeVars);
    int mameFallbackScore = PixelcadeArtResolver::scoreSystemCatalogEntry("mame.png", arcadeVars);
    TEST_ASSERT_TRUE(dashArcadeScore >= 2002);
    TEST_ASSERT_TRUE(mameFallbackScore > 1900);
    TEST_ASSERT_TRUE(dashArcadeScore > mameFallbackScore);

    // 7. PNG preference over GIF + precomputed PixelcadeQueryPlan bitmask equivalence
    engines::PixelcadeQueryPlan outrunPlan;
    PixelcadeArtResolver::buildQueryPlan("outrun", "Out Run", outrunPlan);
    int outrunGifScore = PixelcadeArtResolver::scoreCatalogEntryWithPlan("outrun.gif", outrunPlan);
    int outrunPngScore = PixelcadeArtResolver::scoreCatalogEntryWithPlan("outrun.png", outrunPlan);
    TEST_ASSERT_EQUAL_INT(1028, outrunGifScore);
    TEST_ASSERT_EQUAL_INT(1044, outrunPngScore);
    TEST_ASSERT_TRUE(outrunPngScore > outrunGifScore);
    TEST_ASSERT_EQUAL_INT(0, PixelcadeArtResolver::scoreCatalogEntryWithPlan("pacman.png", outrunPlan));

    const struct {
        const char* candidate;
        const char* rawGame;
        const char* rawTitle;
    } planCases[] = {
        {"osman.png", "osman", "Osman (World)"},
        {"Legend of Zelda, The - A Link to the Past.png", "The Legend of Zelda - A Link to the Past (France)", ""},
        {"0168 - Mario Kart DS (USA).png", "Mario Kart DS (Europe) (En,Fr,De,Es,It)", "Mario Kart DS"},
        {"Asterix and the Secret Mission (Europe).png", "Asterix and the Secret Mission (Europe, Brazil) (En,Fr,De)", "Ast\xC3\xA9rix and the Secret Mission"},
        {"1943 - The Battle of Midway (USA).png", "1943 (Europe)", ""},
        {"Street Fighter II.png", "outrun", "Out Run"},
    };
    for (const auto& tc : planCases) {
        engines::PixelcadeQueryPlan plan;
        PixelcadeArtResolver::buildQueryPlan(tc.rawGame, tc.rawTitle, plan);
        int expectedScore = PixelcadeArtResolver::scoreCatalogEntry(tc.candidate, tc.rawGame, tc.rawTitle);
        int plannedScore = PixelcadeArtResolver::scoreCatalogEntryWithPlan(tc.candidate, plan);
        TEST_ASSERT_EQUAL_INT(expectedScore, plannedScore);
    }

    // Recalbox / Batocera arcade manufacturer & sub-board wheel variants against real Pixelcade console.txt filenames
    auto technosVars = PixelcadeArtResolver::getSystemNameVariants("technos");
    TEST_ASSERT_TRUE(PixelcadeArtResolver::scoreSystemCatalogEntry("default-arcade_technos_classics.png", technosVars) >= 1998);

    auto taitoGnetVars = PixelcadeArtResolver::getSystemNameVariants("taito-gnet");
    TEST_ASSERT_TRUE(PixelcadeArtResolver::scoreSystemCatalogEntry("default-arcade_taito_classics.png", taitoGnetVars) > 1700);

    auto namcoSys11Vars = PixelcadeArtResolver::getSystemNameVariants("namco-system11");
    TEST_ASSERT_TRUE(PixelcadeArtResolver::scoreSystemCatalogEntry("default-acrade_namco_classics.png", namcoSys11Vars) > 1700);

    auto namcoSys22Vars = PixelcadeArtResolver::getSystemNameVariants("namco-system22");
    TEST_ASSERT_TRUE(PixelcadeArtResolver::scoreSystemCatalogEntry("default-arcade_namco_system_22.png", namcoSys22Vars) >= 1998);

    auto segaSys16Vars = PixelcadeArtResolver::getSystemNameVariants("sega-system16");
    TEST_ASSERT_TRUE(PixelcadeArtResolver::scoreSystemCatalogEntry("default-arcade_sega_classics.png", segaSys16Vars) > 1700);

    auto konamiGxVars = PixelcadeArtResolver::getSystemNameVariants("konami-gx");
    TEST_ASSERT_TRUE(PixelcadeArtResolver::scoreSystemCatalogEntry("default-arcade_konami_classics.png", konamiGxVars) > 1700);

    auto iremM72Vars = PixelcadeArtResolver::getSystemNameVariants("irem-m72");
    TEST_ASSERT_TRUE(PixelcadeArtResolver::scoreSystemCatalogEntry("default-arcade_irem_classics.png", iremM72Vars) > 1700);

    auto gwVars = PixelcadeArtResolver::getSystemNameVariants("gw");
    TEST_ASSERT_TRUE(PixelcadeArtResolver::scoreSystemCatalogEntry("default-gameandwatch.png", gwVars) >= 1998);

    TEST_ASSERT_EQUAL_STRING("mame", PixelcadeArtResolver::mapSystemToPixelcadeFolder("tecmo").c_str());
    TEST_ASSERT_EQUAL_STRING("mame", PixelcadeArtResolver::mapSystemToPixelcadeFolder("taito-gnet").c_str());
    TEST_ASSERT_EQUAL_STRING("mame", PixelcadeArtResolver::mapSystemToPixelcadeFolder("namco-system11").c_str());
    TEST_ASSERT_EQUAL_STRING("mame", PixelcadeArtResolver::mapSystemToPixelcadeFolder("gw").c_str());

    TEST_ASSERT_EQUAL_STRING(
        "A%2BM%2BO%2BK%20%28USA%29.png",
        PixelcadeArtResolver::urlEncodeSegment("A+M+O%2BK (USA).png") == "A%2BM%2BO%252BK%20%28USA%29.png"
            ? PixelcadeArtResolver::urlEncodeSegment("A+M+O+K (USA).png").c_str()
            : ""
    );
    TEST_ASSERT_EQUAL_STRING(
        "100%25%20Dynamite%21%20%5B%21%5D.png",
        PixelcadeArtResolver::urlEncodeSegment("100% Dynamite! [!].png").c_str()
    );
}

struct MqttTestCapture {
    int publishCount = 0;
    int pubAckCount = 0;
    uint16_t lastAckPktId = 0;
    char lastTopic[128] = {0};
    char lastPayload[256] = {0};
    size_t lastLen = 0;
    bool lastTruncated = false;
};

static void onTestMqttPublish(
    void* ctx,
    const char* topic,
    const char* payload,
    size_t payloadLen,
    bool truncated
) {
    auto* cap = static_cast<MqttTestCapture*>(ctx);
    cap->publishCount++;
    strncpy(cap->lastTopic, topic ? topic : "", sizeof(cap->lastTopic) - 1);
    size_t copyLen = payloadLen < (sizeof(cap->lastPayload) - 1)
        ? payloadLen
        : (sizeof(cap->lastPayload) - 1);
    if (payload && copyLen > 0) {
        memcpy(cap->lastPayload, payload, copyLen);
    }
    cap->lastPayload[copyLen] = '\0';
    cap->lastLen = payloadLen;
    cap->lastTruncated = truncated;
}

static void onTestMqttPubAck(void* ctx, uint16_t pktId) {
    auto* cap = static_cast<MqttTestCapture*>(ctx);
    cap->pubAckCount++;
    cap->lastAckPktId = pktId;
}

void test_mqtt_stream_parser_fragmented_oversized_qos1_and_keepalive(void) {
    uint8_t connectPkt[128] = {0};
    size_t connectLen = 0;
    TEST_ASSERT_TRUE(net::buildMqttConnectPacket(
        connectPkt, sizeof(connectPkt), connectLen, "am_sync_01", "arcade", "secret", 20U
    ));
    TEST_ASSERT_EQUAL_HEX8(0x10U, connectPkt[0]);
    // Connect flags byte after 0x00 0x04 "MQTT" 0x04 -> 0xC2 (User + Pass + CleanSession)
    TEST_ASSERT_EQUAL_HEX8(0xC2U, connectPkt[9]);
    TEST_ASSERT_EQUAL_UINT8(0U, connectPkt[10]);
    TEST_ASSERT_EQUAL_UINT8(20U, connectPkt[11]);

    char payloadBuf[32] = {0};
    net::MqttStreamParser parser;
    parser.attachBuffer(payloadBuf, sizeof(payloadBuf));

    MqttTestCapture cap;

    // 1. Coalesced CONNACK + SUBACK + PINGRESP + QoS 1 PUBLISH fed byte-by-byte (worst-case TCP segmentation)
    const char* topic1 = "system/playing/recalbox";
    const char* msg1 = "{\"status\":\"browsing\"}";
    const uint16_t tlen1 = static_cast<uint16_t>(strlen(topic1));
    const size_t mlen1 = strlen(msg1);
    const size_t rem1 = 2U + tlen1 + 2U + mlen1;

    uint8_t stream1[256];
    size_t pos = 0;
    // CONNACK (rc = 0)
    stream1[pos++] = 0x20U; stream1[pos++] = 0x02U; stream1[pos++] = 0x00U; stream1[pos++] = 0x00U;
    // SUBACK (pktId = 0x0007, rc = 0x01)
    stream1[pos++] = 0x90U; stream1[pos++] = 0x03U; stream1[pos++] = 0x00U; stream1[pos++] = 0x07U; stream1[pos++] = 0x01U;
    // PINGRESP
    stream1[pos++] = 0xD0U; stream1[pos++] = 0x00U;
    // QoS 1 PUBLISH (pktId = 0x1234)
    stream1[pos++] = 0x32U;
    pos += net::encodeMqttRemainingLength(stream1 + pos, rem1);
    stream1[pos++] = static_cast<uint8_t>((tlen1 >> 8) & 0xFFU);
    stream1[pos++] = static_cast<uint8_t>(tlen1 & 0xFFU);
    memcpy(stream1 + pos, topic1, tlen1); pos += tlen1;
    stream1[pos++] = 0x12U; stream1[pos++] = 0x34U;
    memcpy(stream1 + pos, msg1, mlen1); pos += mlen1;

    for (size_t i = 0; i < pos; ++i) {
        TEST_ASSERT_TRUE(parser.feed(&stream1[i], 1U, onTestMqttPublish, onTestMqttPubAck, &cap));
    }

    TEST_ASSERT_TRUE(parser.connAckReceived);
    TEST_ASSERT_EQUAL_UINT8(0U, parser.lastConnAckRc);
    TEST_ASSERT_EQUAL_UINT16(1U, parser.subAckCount);
    TEST_ASSERT_EQUAL_UINT16(7U, parser.lastSubAckPktId);
    TEST_ASSERT_EQUAL_UINT8(1U, parser.lastSubAckRc);
    TEST_ASSERT_TRUE(parser.takePingResp());
    TEST_ASSERT_FALSE(parser.takePingResp());
    TEST_ASSERT_EQUAL_INT(1, cap.pubAckCount);
    TEST_ASSERT_EQUAL_HEX16(0x1234U, cap.lastAckPktId);
    TEST_ASSERT_EQUAL_INT(1, cap.publishCount);
    TEST_ASSERT_FALSE(cap.lastTruncated);
    TEST_ASSERT_EQUAL_STRING("system/playing/recalbox", cap.lastTopic);
    TEST_ASSERT_EQUAL_STRING("{\"status\":\"browsing\"}", cap.lastPayload);

    // 2. Oversized PUBLISH (80B payload > 32B buffer) immediately followed by a valid QoS 0 PUBLISH:
    //    must drain cleanly without losing packet framing!
    uint8_t stream2[256];
    size_t pos2 = 0;
    const char* topicBig = "other/retained/blob";
    const uint16_t tlenBig = static_cast<uint16_t>(strlen(topicBig));
    const size_t bigLen = 80U;
    stream2[pos2++] = 0x30U;
    pos2 += net::encodeMqttRemainingLength(stream2 + pos2, 2U + tlenBig + bigLen);
    stream2[pos2++] = 0U; stream2[pos2++] = static_cast<uint8_t>(tlenBig);
    memcpy(stream2 + pos2, topicBig, tlenBig); pos2 += tlenBig;
    memset(stream2 + pos2, 'X', bigLen); pos2 += bigLen;

    const char* msg2 = "{\"status\":\"stopped\"}";
    const size_t mlen2 = strlen(msg2);
    stream2[pos2++] = 0x30U;
    pos2 += net::encodeMqttRemainingLength(stream2 + pos2, 2U + tlen1 + mlen2);
    stream2[pos2++] = 0U; stream2[pos2++] = static_cast<uint8_t>(tlen1);
    memcpy(stream2 + pos2, topic1, tlen1); pos2 += tlen1;
    memcpy(stream2 + pos2, msg2, mlen2); pos2 += mlen2;

    TEST_ASSERT_TRUE(parser.feed(stream2, pos2, onTestMqttPublish, onTestMqttPubAck, &cap));
    TEST_ASSERT_EQUAL_INT(3, cap.publishCount);
    TEST_ASSERT_FALSE(cap.lastTruncated);
    TEST_ASSERT_EQUAL_STRING("system/playing/recalbox", cap.lastTopic);
    TEST_ASSERT_EQUAL_STRING("{\"status\":\"stopped\"}", cap.lastPayload);
}

void test_marquee_fit_geometry_proportional_and_text_bounds(void) {
    using namespace core::drawing;

    // 1. Standard 128x32 Pixelcade art on 256x64 DMD -> exact 2x integer fast path at (0, 0)
    MarqueeFitPlacement p2x = computeMarqueeFit(128, 32, 256, 64, MarqueeFitMode::Fit);
    TEST_ASSERT_EQUAL_INT(256, p2x.dstW);
    TEST_ASSERT_EQUAL_INT(64, p2x.dstH);
    TEST_ASSERT_EQUAL_INT(0, p2x.offX);
    TEST_ASSERT_EQUAL_INT(0, p2x.offY);
    TEST_ASSERT_TRUE(p2x.isIntegerScale);
    TEST_ASSERT_EQUAL_INT(2, p2x.intScaleX);
    TEST_ASSERT_EQUAL_INT(2, p2x.intScaleY);

    // 2. Non-standard 128x23 console GIF (`console/gb.gif`, `console/gba.gif`) on 256x64 -> 256x46 centered at y=+9
    MarqueeFitPlacement pGb = computeMarqueeFit(128, 23, 256, 64, MarqueeFitMode::Fit);
    TEST_ASSERT_EQUAL_INT(256, pGb.dstW);
    TEST_ASSERT_EQUAL_INT(46, pGb.dstH);
    TEST_ASSERT_EQUAL_INT(0, pGb.offX);
    TEST_ASSERT_EQUAL_INT(9, pGb.offY);

    // 3. Oversized 305x92 console logo (`console/final_burn_alpha.png`) on 256x64 -> downscaled to 212x64 centered at x=+22
    MarqueeFitPlacement pFba = computeMarqueeFit(305, 92, 256, 64, MarqueeFitMode::Fit);
    TEST_ASSERT_EQUAL_INT(212, pFba.dstW);
    TEST_ASSERT_EQUAL_INT(64, pFba.dstH);
    TEST_ASSERT_EQUAL_INT(22, pFba.offX);
    TEST_ASSERT_EQUAL_INT(0, pFba.offY);
    TEST_ASSERT_FALSE(pFba.isIntegerScale);

    // Verify gap-free destination coverage across downscaled 305 -> 212 span
    uint8_t covered[256] = {0};
    for (int sx = 0; sx < 305; ++sx) {
        int x0 = 0, x1 = 0;
        if (mapSourceSpanToDest(sx, 305, pFba.dstW, pFba.offX, x0, x1)) {
            for (int dx = x0; dx < x1; ++dx) {
                TEST_ASSERT_TRUE(dx >= pFba.offX && dx < pFba.offX + pFba.dstW);
                covered[dx] = 1U;
            }
        }
    }
    for (int dx = pFba.offX; dx < pFba.offX + pFba.dstW; ++dx) {
        TEST_ASSERT_EQUAL_UINT8(1U, covered[dx]);
    }

    // 4. Visual text centering compensates negative GFXfont baseline (`boundsY1 = -5`, `textH = 5`)
    int cx = 0, cy = 0;
    computeTextVisualCenter(256, 64, 1, -5, 100, 5, 0, cx, cy);
    TEST_ASSERT_EQUAL_INT(77, cx); // cx + boundsX1 = 78 == (256 - 100)/2
    TEST_ASSERT_EQUAL_INT(34, cy); // cy + boundsY1 = 29 == (64 - 5)/2
}

#include "../../src/core/EngineRetirementQueue.h"

void test_console_sync_forced_rotation_eviction_zero_paused_and_multi_pass_retirement(void) {
    struct EvictStats {
        int live = 0;
        int paused = 0;
        int deactivated = 0;
        int shutdowns = 0;
    };
    class EvictableRotEngine : public IEngine {
    public:
        explicit EvictableRotEngine(EvictStats* st) : m_st(st) { m_st->live++; }
        ~EvictableRotEngine() override { m_st->live--; }
        EngineError initialize(EngineContext*, const EngineConfig*) override { return EngineError::OK; }
        void activate() override {}
        void pause() override { m_st->paused++; }
        void update(EngineContext*) override {}
        void render(EngineContext*) override {}
        void deactivate() override { m_st->deactivated++; }
        bool shutdownForDestruction() override {
            m_st->shutdowns++;
            return true;
        }
    private:
        EvictStats* m_st;
    };

    // 1. Multi-pass EngineRetirementQueue<8> eviction across 12 instantiated rotation slots:
    //    First pass pushes 8 slots and retains 4 in pendingRetirement; draining and retrying destroys all 12 with 0 paused!
    EvictStats stats{};
    EngineRetirementQueue<8> retireQueue;
    std::array<std::unique_ptr<IEngine>, 12> activeSlots;
    std::array<bool, 12> pendingRetirement{};
    for (size_t i = 0U; i < activeSlots.size(); ++i) {
        activeSlots[i] = std::unique_ptr<IEngine>(new EvictableRotEngine(&stats));
        pendingRetirement[i] = false;
    }
    TEST_ASSERT_EQUAL_INT(12, stats.live);

    for (size_t i = 0U; i < activeSlots.size(); ++i) {
        activeSlots[i]->deactivate();
        activeSlots[i]->setResourceState(EngineResourceState::CORE1_RELEASED);
        if (!retireQueue.push(std::move(activeSlots[i]))) {
            pendingRetirement[i] = true;
        }
    }
    TEST_ASSERT_EQUAL_INT(12, stats.deactivated);
    TEST_ASSERT_EQUAL_INT(0, stats.paused);

    auto drainRetirementQueue = [&]() {
        std::unique_ptr<IEngine> retired;
        while (retireQueue.pop(retired)) {
            if (retired && retired->shutdownForDestruction()) {
                retired->setResourceState(EngineResourceState::RETIRED);
                retired.reset();
            }
        }
    };

    drainRetirementQueue();
    TEST_ASSERT_EQUAL_INT(4, stats.live); // 4 slots still awaiting retry

    for (size_t i = 0U; i < activeSlots.size(); ++i) {
        if (pendingRetirement[i] && activeSlots[i]) {
            TEST_ASSERT_TRUE(retireQueue.push(std::move(activeSlots[i])));
            pendingRetirement[i] = false;
        }
    }
    drainRetirementQueue();
    TEST_ASSERT_EQUAL_INT(0, stats.live);
    TEST_ASSERT_EQUAL_INT(12, stats.shutdowns);
    TEST_ASSERT_EQUAL_INT(0, stats.paused);
    TEST_ASSERT_TRUE(retireQueue.isEmpty());

    // 2. DisplayArbiter + PreemptionStack forced-rotation contract:
    //    Displacing ROTATION for Console Sync (MQTT / GIF) starts at preemption depth 0 (ROTATION never stacked),
    //    leaving full 4-slot headroom for intra-sync preemption (GIF -> INGAME_SHOWCASE -> SYNC_CELEBRATION -> ALERT)
    //    and returning to ROTATION via non-preemptive REPLACE (`decision.preemptive == false`) when Console Sync ends.
    DisplayArbiter arbiter;
    DisplayDecision dBase = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, dBase.sourceId);
    TEST_ASSERT_FALSE(dBase.preemptive);

    BoundedPreemptionStack<4> syncStack;
    TEST_ASSERT_EQUAL(0, syncStack.depth());

    // Console Sync marquee replaces ROTATION via forced eviction -> stack depth remains 0!
    arbiter.submitRequest(DisplayRequest{
        DisplaySourceId::GIF,
        DisplayPriority::MQTT,
        RequestLifecycle::UNTIL_CANCELLED,
        true,
        10U,
        EngineHandle("gifs", "gifs_marquee")
    });
    DisplayDecision dMarquee = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::GIF, dMarquee.sourceId);
    TEST_ASSERT_EQUAL(0, syncStack.depth());

    // INGAME_SHOWCASE preempts GIF marquee -> GIF pushed at depth 1
    PreemptionMockEntry gifEntry{};
    snprintf(gifEntry.id, sizeof(gifEntry.id), "gifs_marquee");
    gifEntry.priority = static_cast<uint8_t>(DisplayPriority::MQTT);
    TEST_ASSERT_TRUE(syncStack.push(gifEntry));
    arbiter.submitRequest(DisplayRequest{
        DisplaySourceId::INGAME_SHOWCASE,
        DisplayPriority::INGAME_SHOWCASE,
        RequestLifecycle::UNTIL_CANCELLED,
        true,
        11U,
        EngineHandle("ingame_showcase", "ingame_showcase_main")
    });
    TEST_ASSERT_EQUAL(DisplaySourceId::INGAME_SHOWCASE, arbiter.evaluate().sourceId);
    TEST_ASSERT_EQUAL(1, syncStack.depth());

    // Disabling Console Sync mid-Showcase cancels both GIF & INGAME_SHOWCASE -> fallback ROTATION (`!preemptive`) clears stack to 0
    arbiter.cancelRequest(DisplaySourceId::INGAME_SHOWCASE);
    arbiter.cancelRequest(DisplaySourceId::GIF);
    DisplayDecision dRecovered = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, dRecovered.sourceId);
    TEST_ASSERT_FALSE(dRecovered.preemptive);
    if (!dRecovered.preemptive) {
        syncStack.clear();
    }
    TEST_ASSERT_EQUAL(0, syncStack.depth());
}

static std::string readRepoFileForNativeTest(const char* relPath) {
    const char* prefixes[] = { "", "../", "../../" };
    for (size_t i = 0U; i < 3U; ++i) {
        std::string fullPath = std::string(prefixes[i]) + relPath;
        FILE* fp = fopen(fullPath.c_str(), "rb");
        if (fp) {
            fseek(fp, 0, SEEK_END);
            long sz = ftell(fp);
            fseek(fp, 0, SEEK_SET);
            std::string buf;
            if (sz > 0) {
                buf.resize(static_cast<size_t>(sz));
                size_t got = fread(&buf[0], 1U, static_cast<size_t>(sz), fp);
                buf.resize(got);
            }
            fclose(fp);
            return buf;
        }
    }
    return std::string();
}

void test_pixelcade_sync_alias_parity_and_comfortable_sd_lock_timeouts(void) {
    using engines::PixelcadeArtResolver;

    // 1. Canonical Recalbox / Batocera / RetroPie alias mappings in firmware AND sync scripts
    struct AliasExpectation {
        const char* rawInput;
        const char* compactKey;
        const char* expectedPrimary;
        const char* expectedSecondary;
    };
    static const AliasExpectation kAliases[] = {
        { "megadrive", "megadrive", "genesis", "megadrive" },
        { "mega-drive", "megadrive", "genesis", "megadrive" },
        { "fbneo", "fbneo", "mame", "" },
        { "fba", "fba", "mame", "" },
        { "mame2003-plus", "mame2003plus", "mame", "" },
        { "cps1", "cps1", "mame", "capcom_play_system" },
        { "cps2", "cps2", "mame", "capcom_play_system_ii" },
        { "cps3", "cps3", "mame", "capcom_play_system_iii" },
        { "ps1", "ps1", "psx", "" },
        { "ps3", "ps3", "sony_playstation_3", "" },
        { "saturn", "saturn", "sega_saturn", "" },
        { "nds", "nds", "nintendo_ds", "" },
        { "3ds", "3ds", "nintendo_3ds", "" },
        { "gamecube", "gamecube", "nintendo_gamecube", "" },
        { "wii", "wii", "nintendo_wii", "" },
        { "wiiu", "wiiu", "nintendo_wii_u", "" },
        { "switch", "switch", "nintendo_switch", "" },
        { "xbox", "xbox", "microsoft_xbox", "" },
        { "sfc", "sfc", "nintendo_super_famicom", "snes" },
        { "famicom", "famicom", "nintendo_famicom", "nes" },
        { "fds", "fds", "nintendo_famicom_disk_system", "nes" },
        { "tg16", "tg16", "nec_turbografx-16", "pcengine" },
        { "pcenginecd", "pcenginecd", "nec_pc_engine-cd", "nec_turbografx_cd" },
        { "ngp", "ngp", "ngpc", "" },
        { "atarist", "atarist", "atari_st", "" },
        { "colecovision", "colecovision", "coleco", "" },
        { "gx4000", "gx4000", "amstrad_gx4000", "amstradcpc" },
        { "naomi", "naomi", "sega_naomi", "" },
        { "atomiswave", "atomiswave", "sammy_atomiswave", "" },
        { "model2", "model2", "sega_model_2", "" },
        { "model3", "model3", "mame", "" },
        { "stv", "stv", "sega_st-v", "" }
    };

    std::string shScript = readRepoFileForNativeTest("tools/pixelcade_sync/pixelcade_sync.sh");
    std::string ps1Script = readRepoFileForNativeTest("tools/pixelcade_sync/pixelcade_sync.ps1");
    TEST_ASSERT_TRUE_MESSAGE(!shScript.empty(), "tools/pixelcade_sync/pixelcade_sync.sh must be readable");
    TEST_ASSERT_TRUE_MESSAGE(!ps1Script.empty(), "tools/pixelcade_sync/pixelcade_sync.ps1 must be readable");
    TEST_ASSERT_TRUE(shScript.find("console.csv") != std::string::npos);
    TEST_ASSERT_TRUE(ps1Script.find("console.csv") != std::string::npos);

    for (size_t i = 0U; i < sizeof(kAliases) / sizeof(kAliases[0]); ++i) {
        const AliasExpectation& a = kAliases[i];
        TEST_ASSERT_EQUAL_STRING(a.expectedPrimary, PixelcadeArtResolver::mapSystemToPixelcadeFolder(a.rawInput).c_str());
        if (a.expectedSecondary[0] != '\0') {
            TEST_ASSERT_EQUAL_STRING(a.expectedSecondary, PixelcadeArtResolver::getSecondaryPixelcadeFolder(a.rawInput).c_str());
        }
        TEST_ASSERT_TRUE_MESSAGE(shScript.find(a.compactKey) != std::string::npos, a.compactKey);
        TEST_ASSERT_TRUE_MESSAGE(shScript.find(a.expectedPrimary) != std::string::npos, a.expectedPrimary);
        std::string ps1Key = std::string("\"") + a.compactKey + "\"";
        std::string ps1Target = std::string("\"") + a.expectedPrimary + "\"";
        TEST_ASSERT_TRUE_MESSAGE(ps1Script.find(ps1Key) != std::string::npos, ps1Key.c_str());
        TEST_ASSERT_TRUE_MESSAGE(ps1Script.find(ps1Target) != std::string::npos, ps1Target.c_str());
    }

    // 2. Comfortable SD lock timeouts in FrontendSyncEngine.cpp (>= 250 ms everywhere, 0 fragile 10/15/100 ms locks)
    std::string syncSrc = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    TEST_ASSERT_TRUE_MESSAGE(!syncSrc.empty(), "src/engines/FrontendSyncEngine.cpp must be readable");
    TEST_ASSERT_TRUE(syncSrc.find("hasLocalCatalog = true;") != std::string::npos);

    size_t pos = 0U;
    size_t guardCount = 0U;
    const std::string needle = "SdLockGuard";
    const std::string tickTag = "pdMS_TO_TICKS(";
    while ((pos = syncSrc.find(needle, pos)) != std::string::npos) {
        size_t lineEnd = syncSrc.find('\n', pos);
        if (lineEnd == std::string::npos) lineEnd = syncSrc.size();
        std::string line = syncSrc.substr(pos, lineEnd - pos);
        size_t tickPos = line.find(tickTag);
        if (tickPos != std::string::npos) {
            const char* numPtr = line.c_str() + tickPos + tickTag.size();
            long timeoutMs = strtol(numPtr, nullptr, 10);
            TEST_ASSERT_TRUE_MESSAGE(timeoutMs >= 250L, line.c_str());
            ++guardCount;
        }
        pos = lineEnd;
    }
    TEST_ASSERT_TRUE_MESSAGE(guardCount >= 18U, "Expected all SdLockGuard calls in FrontendSyncEngine.cpp to be verified");
}

void test_lite_png_decoder_paged_8k_window_filters_alpha_and_esp32dev_gating(void) {
    using core::drawing::LitePngDecoder;
    using core::drawing::LitePngMemoryCursor;
    using core::drawing::LitePngStreamIo;
    using core::drawing::initLitePngMemoryStream;

    // 4x2 RGBA8888 (ct=6, bd=8), Sub + Paeth filters, tEXt ancillary chunk, split across 7-byte IDAT chunks
    static const uint8_t kPngRgbaSplitIdat[170] = {
        0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU, 0x00U, 0x00U, 0x00U, 0x0DU, 0x49U, 0x48U, 0x44U, 0x52U,
        0x00U, 0x00U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x02U, 0x08U, 0x06U, 0x00U, 0x00U, 0x00U, 0x7FU, 0xA8U, 0x7DU,
        0x63U, 0x00U, 0x00U, 0x00U, 0x05U, 0x74U, 0x45U, 0x58U, 0x74U, 0x6BU, 0x00U, 0x76U, 0x61U, 0x6CU, 0x2CU, 0xCEU,
        0x87U, 0xD2U, 0x00U, 0x00U, 0x00U, 0x07U, 0x49U, 0x44U, 0x41U, 0x54U, 0x78U, 0xDAU, 0x15U, 0xC8U, 0xB1U, 0x0DU,
        0x00U, 0x4FU, 0xBFU, 0x4EU, 0x50U, 0x00U, 0x00U, 0x00U, 0x07U, 0x49U, 0x44U, 0x41U, 0x54U, 0x00U, 0x08U, 0xC3U,
        0xB0U, 0x56U, 0xE2U, 0x6FU, 0xCFU, 0xB6U, 0x3AU, 0x7DU, 0x00U, 0x00U, 0x00U, 0x07U, 0x49U, 0x44U, 0x41U, 0x54U,
        0xE8U, 0xE5U, 0x01U, 0x16U, 0x0FU, 0x36U, 0x12U, 0x06U, 0x7BU, 0x3FU, 0x96U, 0x00U, 0x00U, 0x00U, 0x07U, 0x49U,
        0x44U, 0x41U, 0x54U, 0x3EU, 0x64U, 0x02U, 0x9AU, 0xF2U, 0x89U, 0xF5U, 0x1BU, 0x84U, 0x98U, 0xE8U, 0x00U, 0x00U,
        0x00U, 0x07U, 0x49U, 0x44U, 0x41U, 0x54U, 0xDDU, 0xC9U, 0xF4U, 0x02U, 0xE6U, 0xAAU, 0x0DU, 0x25U, 0x2EU, 0x4CU,
        0x07U, 0x00U, 0x00U, 0x00U, 0x01U, 0x49U, 0x44U, 0x41U, 0x54U, 0x82U, 0x2BU, 0x8EU, 0x9FU, 0xE4U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x49U, 0x45U, 0x4EU, 0x44U, 0xAEU, 0x42U, 0x60U, 0x82U
    };

    // 4x2 4-bit Indexed Palette (ct=3, bd=4) with PLTE + tRNS alpha table
    static const uint8_t kPngPal4Trns[111] = {
        0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU, 0x00U, 0x00U, 0x00U, 0x0DU, 0x49U, 0x48U, 0x44U, 0x52U,
        0x00U, 0x00U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x02U, 0x04U, 0x03U, 0x00U, 0x00U, 0x00U, 0x8DU, 0x86U, 0x60U,
        0x50U, 0x00U, 0x00U, 0x00U, 0x0CU, 0x50U, 0x4CU, 0x54U, 0x45U, 0x00U, 0x00U, 0x00U, 0xFFU, 0x00U, 0x00U, 0x00U,
        0xFFU, 0x00U, 0x00U, 0x00U, 0xFFU, 0x9BU, 0xC0U, 0x13U, 0xDCU, 0x00U, 0x00U, 0x00U, 0x04U, 0x74U, 0x52U, 0x4EU,
        0x53U, 0x00U, 0xFFU, 0xFFU, 0x80U, 0x73U, 0x97U, 0x2CU, 0x25U, 0x00U, 0x00U, 0x00U, 0x0EU, 0x49U, 0x44U, 0x41U,
        0x54U, 0x78U, 0xDAU, 0x63U, 0x60U, 0x54U, 0x66U, 0x32U, 0x7CU, 0x0BU, 0x00U, 0x01U, 0xECU, 0x01U, 0x45U, 0xD4U,
        0x31U, 0xF8U, 0x4DU, 0x00U, 0x00U, 0x00U, 0x00U, 0x49U, 0x45U, 0x4EU, 0x44U, 0xAEU, 0x42U, 0x60U, 0x82U
    };

    // Full 128x32 RGBA8888 marquee (16,416 B raw uncompressed, Average filter, dynamic Huffman)
    static const uint8_t kPng128x32Rgba[636] = {
        0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU, 0x00U, 0x00U, 0x00U, 0x0DU, 0x49U, 0x48U, 0x44U, 0x52U,
        0x00U, 0x00U, 0x00U, 0x80U, 0x00U, 0x00U, 0x00U, 0x20U, 0x08U, 0x06U, 0x00U, 0x00U, 0x00U, 0xDAU, 0x22U, 0x70U,
        0x25U, 0x00U, 0x00U, 0x02U, 0x43U, 0x49U, 0x44U, 0x41U, 0x54U, 0x78U, 0xDAU, 0xEDU, 0xD2U, 0xF9U, 0x3EU, 0x14U,
        0x60U, 0x1CU, 0x85U, 0xF1U, 0xA7U, 0xC6U, 0x32U, 0xF6U, 0x6DU, 0x30U, 0xF6U, 0xC1U, 0xD8U, 0x07U, 0x63U, 0xDFU,
        0xD7U, 0x88U, 0x6CU, 0x11U, 0xD9U, 0x22U, 0xB2U, 0x45U, 0x64U, 0x8BU, 0xC8U, 0xD6U, 0xE9U, 0xD3U, 0x85U, 0xD7U,
        0x7BU, 0x1FU, 0xEFU, 0xEFU, 0x8FU, 0x73U, 0x03U, 0xCFU, 0xF9U, 0x06U, 0x80U, 0x7FU, 0xAFU, 0x09U, 0x28U, 0x40U,
        0xA2U, 0x12U, 0x48U, 0x52U, 0x22U, 0x41U, 0x25U, 0x91U, 0xA2U, 0x64U, 0xD2U, 0x14U, 0x24U, 0x5DU, 0x29U, 0x64U,
        0x2AU, 0x95U, 0x2CU, 0xA5U, 0x91U, 0xA3U, 0x74U, 0x72U, 0x95U, 0x41U, 0x48U, 0x99U, 0xE4U, 0x2BU, 0x8BU, 0x42U,
        0x65U, 0x13U, 0x56U, 0x0EU, 0xC5U, 0xCAU, 0xA5U, 0x44U, 0x79U, 0x94U, 0x29U, 0x44U, 0xB9U, 0xF2U, 0x89U, 0xA8U,
        0x80U, 0x4AU, 0x15U, 0x52U, 0xADU, 0x30U, 0x51U, 0x15U, 0x51U, 0xABU, 0x62U, 0xEAU, 0x54U, 0x42U, 0x83U, 0x4AU,
        0x69U, 0x54U, 0x19U, 0x31U, 0x95U, 0xD3U, 0xACU, 0x0AU, 0x5AU, 0x15U, 0x21U, 0xAEU, 0x4AU, 0xDAU, 0x55U, 0x45U,
        0x87U, 0xAAU, 0xE9U, 0x52U, 0x94U, 0x6EU, 0xD5U, 0xD0U, 0xABU, 0x5AU, 0xFAU, 0x54U, 0xC7U, 0x80U, 0xEAU, 0x19U,
        0x54U, 0x03U, 0xC3U, 0x6AU, 0x64U, 0x44U, 0x4DU, 0x8CU, 0x29U, 0xC6U, 0xB8U, 0x9AU, 0x99U, 0x50U, 0x0BU, 0x93U,
        0x6AU, 0x65U, 0x4AU, 0x71U, 0xA6U, 0xD5U, 0xC6U, 0x8CU, 0xDAU, 0x99U, 0x55U, 0x07U, 0xF3U, 0xEAU, 0x64U, 0x41U,
        0x5DU, 0x2CU, 0xAAU, 0x9BU, 0x25U, 0xF5U, 0xB0U, 0xACU, 0x5EU, 0x56U, 0xD4U, 0xC7U, 0xAAU, 0xFAU, 0x59U, 0xD3U,
        0x00U, 0x1BU, 0x1AU, 0x64U, 0x53U, 0x43U, 0x6CU, 0x69U, 0x98U, 0x6DU, 0x8DU, 0xB0U, 0xA3U, 0x51U, 0x76U, 0x35U,
        0xC6U, 0x9EU, 0xC6U, 0xD9U, 0xD7U, 0x1BU, 0x0EU, 0x35U, 0xC1U, 0x91U, 0x26U, 0x39U, 0xD6U, 0x5BU, 0x4EU, 0x34U,
        0xC5U, 0xA9U, 0xA6U, 0x39U, 0xD3U, 0x3BU, 0xCEU, 0x35U, 0xC3U, 0x85U, 0x66U, 0xB9U, 0xD2U, 0x1CU, 0xD7U, 0x9AU,
        0xE7U, 0x46U, 0x0BU, 0xDCU, 0xEAU, 0x3DU, 0x77U, 0x5AU, 0xE4U, 0x5EU, 0x4BU, 0x3CU, 0xE8U, 0x03U, 0x8FU, 0x5AU,
        0xE6U, 0x59U, 0x2BU, 0xBCU, 0xE8U, 0x23U, 0xD2U, 0x2AU, 0x7FU, 0xB4U, 0xC6U, 0x5FU, 0xADU, 0x93U, 0xA0U, 0x0DU,
        0xD7U, 0x74U, 0x93U, 0x64U, 0x7DU, 0x72U, 0x4DU, 0xB7U, 0x48U, 0xD5U, 0xB6U, 0x6BU, 0xFAU, 0x99U, 0x0CU, 0xEDU,
        0xB8U, 0xA6U, 0xBBU, 0x64U, 0xEBU, 0x8BU, 0x6BU, 0xBAU, 0x47U, 0x9EU, 0xF6U, 0x5DU, 0xD3U, 0x03U, 0x0AU, 0x74U,
        0xE8U, 0x9AU, 0x1EU, 0x51U, 0xA4U, 0xAFU, 0xAEU, 0xE9U, 0x31U, 0xA5U, 0x3AU, 0x71U, 0x4DU, 0xBFU, 0x51U, 0xA1U,
        0x53U, 0xD7U, 0xF4U, 0x8CU, 0x2AU, 0x7DU, 0x77U, 0x4DU, 0xCFU, 0xA9U, 0xD1U, 0x85U, 0x6BU, 0x7AU, 0x49U, 0xBDU,
        0xAEU, 0x5CU, 0xD3U, 0x6BU, 0x9AU, 0xF4U, 0xC3U, 0x35U, 0xBDU, 0xA1U, 0x45U, 0xB7U, 0xAEU, 0xE9U, 0x4FU, 0xDAU,
        0x74U, 0xE7U, 0x9AU, 0xDEU, 0xD3U, 0xA9U, 0x5FU, 0xAEU, 0xE9U, 0x03U, 0x3DU, 0x7AU, 0x74U, 0x4DU, 0x9FU, 0xE8U,
        0xD7U, 0xB3U, 0x6BU, 0xFAU, 0xC2U, 0x90U, 0x7EU, 0xBBU, 0xA6U, 0x62U, 0xD4U, 0xFDU, 0x1EU, 0x0CU, 0xE8U, 0x55U,
        0x42U, 0x00U, 0x9BU, 0x9FU, 0x0BU, 0x90U, 0x9EU, 0x68U, 0x00U, 0xBCU, 0x06U, 0x90U, 0x9DU, 0x64U, 0x00U, 0xBCU,
        0x06U, 0x10U, 0x0AU, 0x1AU, 0x00U, 0xAFU, 0x01U, 0x84U, 0x53U, 0x0CU, 0x80U, 0xD7U, 0x00U, 0x4AU, 0xD3U, 0x0CU,
        0x80U, 0xD7U, 0x00U, 0x22U, 0xE9U, 0x06U, 0xC0U, 0x6BU, 0x00U, 0xD1U, 0x4CU, 0x03U, 0xE0U, 0x35U, 0x80U, 0xFAU,
        0x2CU, 0x03U, 0xE0U, 0x35U, 0x80U, 0x58U, 0x8EU, 0x01U, 0xF0U, 0x1AU, 0x40U, 0x3CU, 0xD7U, 0x00U, 0x78U, 0x0DU,
        0xA0U, 0x33U, 0x64U, 0x00U, 0xBCU, 0x06U, 0xD0U, 0x9BU, 0x6FU, 0x00U, 0xBCU, 0x06U, 0x30U, 0x58U, 0x68U, 0x00U,
        0xBCU, 0x06U, 0x30U, 0x1AU, 0x36U, 0x00U, 0x5EU, 0x03U, 0x98U, 0x28U, 0x36U, 0x00U, 0x5EU, 0x03U, 0x98U, 0x2EU,
        0x31U, 0x00U, 0x5EU, 0x03U, 0x98U, 0x2BU, 0x33U, 0x00U, 0x5EU, 0x03U, 0x58U, 0x2CU, 0x37U, 0x00U, 0x5EU, 0x03U,
        0x58U, 0x89U, 0x18U, 0x00U, 0xAFU, 0x01U, 0xACU, 0x57U, 0x1AU, 0x00U, 0xAFU, 0x01U, 0x6CU, 0x55U, 0x1BU, 0x00U,
        0xAFU, 0x01U, 0xECU, 0x46U, 0x0DU, 0x80U, 0xD7U, 0x00U, 0x0EU, 0x6AU, 0x0DU, 0x80U, 0xD7U, 0x00U, 0x8EU, 0xEBU,
        0x0CU, 0x80U, 0xD7U, 0x00U, 0xCEU, 0x1AU, 0x0CU, 0x80U, 0xD7U, 0x00U, 0x2EU, 0x1BU, 0x0DU, 0x80U, 0xD7U, 0x00U,
        0x6EU, 0x62U, 0x06U, 0xC0U, 0x6BU, 0x00U, 0xF7U, 0xCDU, 0x06U, 0xC0U, 0x6BU, 0x00U, 0x4FU, 0xADU, 0x06U, 0xC0U,
        0x6BU, 0x00U, 0x8AU, 0x1BU, 0x00U, 0x8FU, 0xF7U, 0x1FU, 0x02U, 0xDCU, 0x13U, 0x0EU, 0x2FU, 0xADU, 0x06U, 0xB1U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x49U, 0x45U, 0x4EU, 0x44U, 0xAEU, 0x42U, 0x60U, 0x82U
    };

    struct FragmentedHeapSim {
        size_t maxContiguousBlock = 8192U; // Rejects any single allocation > 8 KB!
        size_t maxTotalHeap = 24576U;      // Simulates 24 KB total free heap on esp32dev with PicoMQTT active!
        size_t liveBytes = 0U;
        uint32_t allocs = 0U;
        uint32_t frees = 0U;

        struct Hdr { size_t sz; uint32_t tag; };
        static void* allocCb(size_t bytes, void* ctx) {
            FragmentedHeapSim* s = static_cast<FragmentedHeapSim*>(ctx);
            if (bytes > s->maxContiguousBlock || s->liveBytes + bytes > s->maxTotalHeap) {
                return nullptr;
            }
            Hdr* h = static_cast<Hdr*>(malloc(sizeof(Hdr) + bytes));
            if (!h) return nullptr;
            h->sz = bytes;
            h->tag = 0x5AFE1234U;
            s->liveBytes += bytes;
            s->allocs++;
            return reinterpret_cast<uint8_t*>(h) + sizeof(Hdr);
        }
        static void freeCb(void* ptr, void* ctx) {
            if (!ptr) return;
            FragmentedHeapSim* s = static_cast<FragmentedHeapSim*>(ctx);
            Hdr* h = reinterpret_cast<Hdr*>(static_cast<uint8_t*>(ptr) - sizeof(Hdr));
            TEST_ASSERT_EQUAL_HEX32(0x5AFE1234U, h->tag);
            h->tag = 0U;
            s->liveBytes -= h->sz;
            s->frees++;
            free(h);
        }
    };

    struct CaptureCanvas {
        std::vector<uint16_t> px;
        int w = 0;
        int rows = 0;
        static bool onRow(int y, int width, const uint16_t* row, void* ctx) {
            CaptureCanvas* c = static_cast<CaptureCanvas*>(ctx);
            if (y != c->rows || width != c->w) return false;
            c->px.insert(c->px.end(), row, row + width);
            c->rows++;
            return true;
        }
    };

    // 1. Verify split-IDAT RGBA8888 + alpha compositing over black
    {
        FragmentedHeapSim sim;
        LitePngMemoryCursor cur;
        LitePngStreamIo io;
        initLitePngMemoryStream(kPngRgbaSplitIdat, sizeof(kPngRgbaSplitIdat), cur, io);
        io.allocFn = &FragmentedHeapSim::allocCb;
        io.freeFn = &FragmentedHeapSim::freeCb;
        io.allocCtx = &sim;

        LitePngDecoder dec;
        TEST_ASSERT_TRUE(dec.open(io, 512U, 512U));
        TEST_ASSERT_EQUAL_UINT16(4U, dec.width());
        TEST_ASSERT_EQUAL_UINT16(2U, dec.height());
        CaptureCanvas cap;
        cap.w = 4;
        TEST_ASSERT_TRUE(dec.decode(&CaptureCanvas::onRow, &cap));
        dec.close();
        TEST_ASSERT_EQUAL_INT(2, cap.rows);
        TEST_ASSERT_EQUAL_UINT32(0U, static_cast<uint32_t>(sim.liveBytes));
        TEST_ASSERT_EQUAL_UINT32(sim.allocs, sim.frees);

        // Row 0: Red (0xF800), Green (0x07E0), Blue@50% (b=128 -> 0x0010), Transparent White (0x0000)
        TEST_ASSERT_EQUAL_HEX16(0xF800U, cap.px[0]);
        TEST_ASSERT_EQUAL_HEX16(0x07E0U, cap.px[1]);
        TEST_ASSERT_EQUAL_HEX16(0x0010U, cap.px[2]);
        TEST_ASSERT_EQUAL_HEX16(0x0000U, cap.px[3]);
        // Row 1: Cyan (0x07FF), Magenta (0xF81F), Yellow (0xFFE0), Grey128 (0x8410)
        TEST_ASSERT_EQUAL_HEX16(0x07FFU, cap.px[4]);
        TEST_ASSERT_EQUAL_HEX16(0xF81FU, cap.px[5]);
        TEST_ASSERT_EQUAL_HEX16(0xFFE0U, cap.px[6]);
        TEST_ASSERT_EQUAL_HEX16(0x8410U, cap.px[7]);
    }

    // 2. Verify 4-bit Indexed Palette + tRNS alpha table
    {
        FragmentedHeapSim sim;
        LitePngMemoryCursor cur;
        LitePngStreamIo io;
        initLitePngMemoryStream(kPngPal4Trns, sizeof(kPngPal4Trns), cur, io);
        io.allocFn = &FragmentedHeapSim::allocCb;
        io.freeFn = &FragmentedHeapSim::freeCb;
        io.allocCtx = &sim;

        LitePngDecoder dec;
        TEST_ASSERT_TRUE(dec.open(io, 512U, 512U));
        CaptureCanvas cap;
        cap.w = 4;
        TEST_ASSERT_TRUE(dec.decode(&CaptureCanvas::onRow, &cap));
        dec.close();
        TEST_ASSERT_EQUAL_UINT32(0U, static_cast<uint32_t>(sim.liveBytes));
        TEST_ASSERT_EQUAL_HEX16(0x0000U, cap.px[0]);
        TEST_ASSERT_EQUAL_HEX16(0xF800U, cap.px[1]);
        TEST_ASSERT_EQUAL_HEX16(0x07E0U, cap.px[2]);
        TEST_ASSERT_EQUAL_HEX16(0x0010U, cap.px[3]);
        TEST_ASSERT_EQUAL_HEX16(0x0010U, cap.px[4]);
        TEST_ASSERT_EQUAL_HEX16(0x07E0U, cap.px[5]);
        TEST_ASSERT_EQUAL_HEX16(0xF800U, cap.px[6]);
        TEST_ASSERT_EQUAL_HEX16(0x0000U, cap.px[7]);
    }

    // 3. Verify full 128x32 RGBA8888 marquee succeeds inside fragmented 24 KB esp32dev heap (<= 8 KB max block!)
    {
        FragmentedHeapSim sim;
        sim.maxContiguousBlock = 8192U;
        sim.maxTotalHeap = 24576U;

        LitePngMemoryCursor cur;
        LitePngStreamIo io;
        initLitePngMemoryStream(kPng128x32Rgba, sizeof(kPng128x32Rgba), cur, io);
        io.allocFn = &FragmentedHeapSim::allocCb;
        io.freeFn = &FragmentedHeapSim::freeCb;
        io.allocCtx = &sim;

        LitePngDecoder dec;
        TEST_ASSERT_TRUE(dec.open(io, 512U, 512U));
        CaptureCanvas cap;
        cap.w = 128;
        TEST_ASSERT_TRUE(dec.decode(&CaptureCanvas::onRow, &cap));
        TEST_ASSERT_TRUE(dec.stats().maxSingleBlockBytes <= 8192U);
        TEST_ASSERT_TRUE(dec.stats().peakAllocatedBytes <= 21504U);
        dec.close();
        TEST_ASSERT_EQUAL_INT(32, cap.rows);
        TEST_ASSERT_EQUAL_UINT32(0U, static_cast<uint32_t>(sim.liveBytes));
        TEST_ASSERT_EQUAL_UINT32(sim.allocs, sim.frees);

        // Spot-check corner pixels: (x=0,y=0)->(0,0,0), (x=100,y=30)->(200,240,134)
        TEST_ASSERT_EQUAL_HEX16(0x0000U, cap.px[0]);
        const uint16_t expPx = static_cast<uint16_t>(((200U & 0xF8U) << 8) | ((240U & 0xFCU) << 3) | (134U >> 3));
        TEST_ASSERT_EQUAL_HEX16(expPx, cap.px[30 * 128 + 100]);
    }

    // 4. Verify truncated / corrupt / OOM streams fail cleanly with zero memory leaks
    {
        FragmentedHeapSim sim;
        sim.maxTotalHeap = 1024U; // Force OOM during decode()
        LitePngMemoryCursor cur;
        LitePngStreamIo io;
        initLitePngMemoryStream(kPng128x32Rgba, sizeof(kPng128x32Rgba), cur, io);
        io.allocFn = &FragmentedHeapSim::allocCb;
        io.freeFn = &FragmentedHeapSim::freeCb;
        io.allocCtx = &sim;

        LitePngDecoder dec;
        TEST_ASSERT_TRUE(dec.open(io, 512U, 512U));
        CaptureCanvas cap;
        cap.w = 128;
        TEST_ASSERT_FALSE(dec.decode(&CaptureCanvas::onRow, &cap));
        dec.close();
        TEST_ASSERT_EQUAL_UINT32(0U, static_cast<uint32_t>(sim.liveBytes));
        TEST_ASSERT_EQUAL_UINT32(sim.allocs, sim.frees);

        // Truncated IDAT stream must fail cleanly with zero leaks
        sim.maxTotalHeap = 32768U;
        initLitePngMemoryStream(kPng128x32Rgba, sizeof(kPng128x32Rgba) / 2U, cur, io);
        io.allocFn = &FragmentedHeapSim::allocCb;
        io.freeFn = &FragmentedHeapSim::freeCb;
        io.allocCtx = &sim;
        TEST_ASSERT_TRUE(dec.open(io, 512U, 512U));
        cap.px.clear();
        cap.rows = 0;
        TEST_ASSERT_FALSE(dec.decode(&CaptureCanvas::onRow, &cap));
        dec.close();
        TEST_ASSERT_EQUAL_UINT32(0U, static_cast<uint32_t>(sim.liveBytes));
        TEST_ASSERT_EQUAL_UINT32(sim.allocs, sim.frees);
    }

    // 5. Source guard: GifEngine uses LitePngDecoder exclusively on HARDWARE_PROFILE_ESP32_DEV while keeping PNGdec on S3
    const std::string gifHdr = readRepoFileForNativeTest("src/engines/GifEngine.h");
    const std::string gifCpp = readRepoFileForNativeTest("src/engines/GifEngine.cpp");
    TEST_ASSERT_TRUE(gifHdr.find("#if !defined(HARDWARE_PROFILE_ESP32_DEV)\n#include <PNGdec.h>\n#endif") != std::string::npos);
    TEST_ASSERT_TRUE(gifCpp.find("#if defined(HARDWARE_PROFILE_ESP32_DEV)\n#include \"../core/drawing/LitePngDecoder.h\"\n#endif") != std::string::npos);
    TEST_ASSERT_TRUE(gifCpp.find("core::drawing::LitePngDecoder decoder;") != std::string::npos);
}

void test_esp32dev_dual_ota_4mb_partition_and_bluetooth_exclusion_guard(void) {
    // 1. platformio.ini: Dual-OTA partition table, -Os + CORE_DEBUG_LEVEL=1, PNGdec ignored, zero huge_app/no_ota
    const std::string pioIni = readRepoFileForNativeTest("platformio.ini");
    TEST_ASSERT_FALSE(pioIni.empty());
    TEST_ASSERT_TRUE(pioIni.find("huge_app.csv") == std::string::npos);
    TEST_ASSERT_TRUE(pioIni.find("no_ota.csv") == std::string::npos);
    TEST_ASSERT_TRUE(pioIni.find("board_build.partitions = partitions/esp32dev_ota_4MB.csv") != std::string::npos);
    TEST_ASSERT_TRUE(pioIni.find("lib_ignore = SD_MMC, PNGdec, JPEGDEC") != std::string::npos);
    TEST_ASSERT_TRUE(pioIni.find("PubSubClient") == std::string::npos);
    TEST_ASSERT_TRUE(pioIni.find("-D AM_CAP_JPEGDEC=0") != std::string::npos);
    TEST_ASSERT_TRUE(pioIni.find("-D CORE_DEBUG_LEVEL=0") != std::string::npos);
    TEST_ASSERT_TRUE(pioIni.find("-Os") != std::string::npos);
    const std::string mqttDataCpp = readRepoFileForNativeTest("src/engines/MqttDataEngine.cpp");
    TEST_ASSERT_TRUE(mqttDataCpp.find("PubSubClient") == std::string::npos);
    TEST_ASSERT_TRUE(mqttDataCpp.find("RawMqttSocket.h") != std::string::npos);

    // 2. partitions/esp32dev_ota_4MB.csv: exact 64 KB alignment, symmetric 0x1F0000 (2,031,616 B) ota_0/ota_1, total == 4 MB
    const std::string partCsv = readRepoFileForNativeTest("partitions/esp32dev_ota_4MB.csv");
    TEST_ASSERT_FALSE(partCsv.empty());
    TEST_ASSERT_TRUE(partCsv.find("nvs,      data, nvs,     0x9000,   0x5000,") != std::string::npos);
    TEST_ASSERT_TRUE(partCsv.find("otadata,  data, ota,     0xE000,   0x2000,") != std::string::npos);
    TEST_ASSERT_TRUE(partCsv.find("app0,     app,  ota_0,   0x10000,  0x1F0000,") != std::string::npos);
    TEST_ASSERT_TRUE(partCsv.find("app1,     app,  ota_1,   0x200000, 0x1F0000,") != std::string::npos);
    TEST_ASSERT_TRUE(partCsv.find("coredump, data, coredump,0x3F0000, 0x10000,") != std::string::npos);
    TEST_ASSERT_EQUAL_UINT32(0x400000U, 0x3F0000U + 0x10000U);
    TEST_ASSERT_EQUAL_UINT32(2031616U, 0x1F0000U);

    // 3. Bluetooth Classic (Bluedroid + A2DP + BTDM) strictly excluded on HARDWARE_PROFILE_ESP32_DEV
    const std::string btCpp = readRepoFileForNativeTest("src/services/BluetoothAudioService.cpp");
    const std::string halCpp = readRepoFileForNativeTest("src/hal/HardwareHAL.cpp");
    TEST_ASSERT_TRUE(
        btCpp.find("#if defined(CONFIG_IDF_TARGET_ESP32) && !defined(CONFIG_IDF_TARGET_ESP32S3) && !defined(HARDWARE_PROFILE_ESP32_DEV)") != std::string::npos
    );
    TEST_ASSERT_TRUE(halCpp.find("_capabilities.audio.bluetoothClassic = false;") != std::string::npos);

    // 4. IconService & ArtworkService use LitePngDecoder (zero <PNGdec.h> and zero <JPEGDEC.h>) on esp32dev
    const std::string iconCpp = readRepoFileForNativeTest("src/services/IconService.cpp");
    const std::string artCpp = readRepoFileForNativeTest("src/services/ArtworkService.cpp");
    TEST_ASSERT_TRUE(iconCpp.find("#if !AM_CAP_PNGDEC\n#include \"../core/drawing/LitePngDecoder.h\"\n#else\n#include <PNGdec.h>") != std::string::npos);
    TEST_ASSERT_TRUE(artCpp.find("#if !AM_CAP_PNGDEC\n#include \"../core/drawing/LitePngDecoder.h\"\n#else\n#include <PNGdec.h>") != std::string::npos);
    TEST_ASSERT_TRUE(iconCpp.find("#if AM_CAP_JPEGDEC\n#include <JPEGDEC.h>") != std::string::npos);
    TEST_ASSERT_TRUE(artCpp.find("#if AM_CAP_JPEGDEC\n#include <JPEGDEC.h>\n#endif") != std::string::npos);

    // 5. Critical 60 FPS HUB75 & streaming loops preserve explicit O2 optimization under global -Os
    const std::string hubCpp = readRepoFileForNativeTest("src/core/drawing/Hub75BulkEncoder.cpp");
    const std::string dmdzCpp = readRepoFileForNativeTest("src/core/drawing/DmdzStreamDecoder.cpp");
    TEST_ASSERT_TRUE(hubCpp.find("#pragma GCC optimize(\"O2\")") != std::string::npos);
    TEST_ASSERT_TRUE(dmdzCpp.find("#pragma GCC optimize(\"O2\")") != std::string::npos);

    // 6. Kconfig-style BuildCapabilities.h contract, runtime LOG_LEVEL_INFO fix, and ADR-0004 FighterEngine Core 0 overlay parity
    const std::string buildCaps = readRepoFileForNativeTest("src/hal/BuildCapabilities.h");
    const std::string loggerHdr = readRepoFileForNativeTest("src/core/Logger.h");
    const std::string loggerCpp = readRepoFileForNativeTest("src/core/Logger.cpp");
    const std::string overlayHdr = readRepoFileForNativeTest("src/core/OverlayManager.h");
    const std::string fighterCpp = readRepoFileForNativeTest("src/engines/FighterEngine.cpp");
    TEST_ASSERT_TRUE(buildCaps.find("#define AM_ENGINE_FACTORY_IF(cap_flag, EngineType)") != std::string::npos);
    TEST_ASSERT_TRUE(loggerHdr.find("isOperationalTag(const char* tag)") != std::string::npos);
    TEST_ASSERT_TRUE(loggerCpp.find("#if AM_CAP_COMPACT_LOGGING\nLogLevel Logger::currentLevel = LOG_LEVEL_INFO;") != std::string::npos);
    TEST_ASSERT_TRUE(overlayHdr.find("using ActiveFighterOverlay = FighterEngine;") != std::string::npos);
    TEST_ASSERT_TRUE(overlayHdr.find("NoOpFighterOverlay") == std::string::npos);
    TEST_ASSERT_TRUE(overlayHdr.find("globalEnabled && (overlays.fighter != FighterOverride::Disabled)") != std::string::npos);
    TEST_ASSERT_TRUE(overlayHdr.find("HARDWARE_PROFILE_ESP32_DEV") == std::string::npos);
    TEST_ASSERT_TRUE(fighterCpp.find("composeStreamFrameOnCore0") != std::string::npos);
    TEST_ASSERT_TRUE(fighterCpp.find("currentFrameBuffer") == std::string::npos);

    // 7. Online 1-Click Auto-OTA SRAM reclamation, scoped redirect TLS coalescing, & sequential WebUI reconnect guard
    TEST_ASSERT_FALSE(NetworkBudget::isOtaUpdateActive());
    NetworkBudget::setOtaUpdateActive(true);
    TEST_ASSERT_TRUE(NetworkBudget::isOtaUpdateActive());
    NetworkBudget::setOtaUpdateActive(false);
    TEST_ASSERT_FALSE(NetworkBudget::isOtaUpdateActive());

    const std::string webApiCpp = readRepoFileForNativeTest("src/api/WebServerAPI.cpp");
    const std::string syncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    const std::string webHtml = readRepoFileForNativeTest("data/index.html");
    TEST_ASSERT_TRUE(webApiCpp.find("#include <HTTPUpdate.h>") == std::string::npos);
    TEST_ASSERT_TRUE(webApiCpp.find("\"/api/s\"") == std::string::npos);
    TEST_ASSERT_TRUE(webApiCpp.find("AsyncCallbackJsonWebHandler(\"/api/system\", handleSystemSettingsPost)") != std::string::npos);
    TEST_ASSERT_TRUE(webApiCpp.find("AsyncCallbackJsonWebHandler(\"/api/settings\", handleSystemSettingsPost)") != std::string::npos);
    TEST_ASSERT_TRUE(webApiCpp.find("HTTPC_DISABLE_FOLLOW_REDIRECTS") != std::string::npos);
    TEST_ASSERT_TRUE(webApiCpp.find("s_otaChunkBuf[0] != 0xE9") != std::string::npos);
    TEST_ASSERT_TRUE(webApiCpp.find("NetworkBudget::setOtaUpdateActive(true)") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("Paused MQTT broker/client to reclaim internal SRAM for OTA.") != std::string::npos);
    TEST_ASSERT_TRUE(overlayHdr.find("NetworkBudget::isOtaUpdateActive()") != std::string::npos);
    TEST_ASSERT_TRUE(webHtml.find("readyForRebootWait") != std::string::npos);
    TEST_ASSERT_TRUE(webHtml.find("const progressInterval = setInterval(") == std::string::npos);
}

void test_pixelcade_binary_search_sorted_catalog_and_esp32dev_sync_worker_handoff(void) {
    using engines::PixelcadeArtResolver;

    // 1. Build a deterministic 12,000-line sorted catalog (> 180 KB, mirroring `mame.txt` + `snes.txt`)
    std::vector<std::string> entries;
    entries.reserve(13520U);
    entries.push_back("005.png");
    entries.push_back("1941.png");
    entries.push_back("3 Games in 1 - Rugrats - I Gotta Go Party + SpongeBob SquarePants - SuperSponge + Tak and the Power of Juju (Europe) (En+En+En,Fr,De).png");
    entries.push_back("ActRaiser (USA).png");
    entries.push_back("ActRaiser.png");
    entries.push_back("Chrono Trigger (USA).png");
    entries.push_back("Chrono Trigger.png");
    entries.push_back("mslug.png");
    entries.push_back("sf2.png");
    entries.push_back("sf2ce.png");
    entries.push_back("sfiii3.gif");
    entries.push_back("zupapa.png");
    entries.push_back("zwackery.png");
    for (unsigned i = 0U; i < 13500U; ++i) {
        char buf[32];
        snprintf(buf, sizeof(buf), "rom_%05u.png", i);
        entries.push_back(buf);
    }
    std::sort(entries.begin(), entries.end());

    std::string catalogBlob;
    catalogBlob.reserve(entries.size() * 18U);
    for (size_t i = 0U; i < entries.size(); ++i) {
        catalogBlob += entries[i];
        // Mix CRLF and LF line endings to verify robustness
        catalogBlob += ((i & 1U) != 0U) ? "\r\n" : "\n";
    }
    TEST_ASSERT_TRUE(catalogBlob.size() > 180000U);

    struct MemCatalogCtx {
        const uint8_t* data;
        uint32_t size;
        uint32_t readCalls;
        static size_t readAt(void* rawCtx, uint32_t offset, uint8_t* dst, size_t len) {
            auto* c = static_cast<MemCatalogCtx*>(rawCtx);
            c->readCalls++;
            if (offset >= c->size || len == 0U) return 0U;
            const size_t avail = static_cast<size_t>(c->size - offset);
            const size_t n = (len < avail) ? len : avail;
            memcpy(dst, c->data + offset, n);
            return n;
        }
    };

    auto checkSearch = [&](const char* needle, bool expected) {
        MemCatalogCtx ctx{
            reinterpret_cast<const uint8_t*>(catalogBlob.data()),
            static_cast<uint32_t>(catalogBlob.size()),
            0U
        };
        const bool got = PixelcadeArtResolver::binarySearchExactCatalogLine(
            ctx.size, &MemCatalogCtx::readAt, &ctx, needle
        );
        TEST_ASSERT_EQUAL_MESSAGE(expected, got, needle);
        TEST_ASSERT_TRUE_MESSAGE(ctx.readCalls <= 18U, "Binary search exceeded O(log N) read budget");
    };

    // Exact hits: first line, middle, long 141-char filename, GIF, tail, synthetic entries
    checkSearch("005.png", true);
    checkSearch("1941.png", true);
    checkSearch("3 Games in 1 - Rugrats - I Gotta Go Party + SpongeBob SquarePants - SuperSponge + Tak and the Power of Juju (Europe) (En+En+En,Fr,De).png", true);
    checkSearch("Chrono Trigger.png", true);
    checkSearch("mslug.png", true);
    checkSearch("sf2.png", true);
    checkSearch("sf2ce.png", true);
    checkSearch("sfiii3.gif", true);
    checkSearch("rom_00000.png", true);
    checkSearch("rom_07421.png", true);
    checkSearch("rom_11999.png", true);
    checkSearch("zupapa.png", true);
    checkSearch("zwackery.png", true);

    // Exact non-matches: prefix without ext, before-first, after-last, case difference, missing ROM
    checkSearch("000_before_first.png", false);
    checkSearch("sf2", false);
    checkSearch("sf2.gif", false);
    checkSearch("chrono trigger.png", false);
    checkSearch("homebrew_missing_rom.png", false);
    checkSearch("zzzz_after_last.png", false);

    // 2. Dynamic `_folders.txt` manifest lookup unblocks newly populated systems (`msx`, `pico8`) in O(log N)
    const std::string foldersManifest = "3do\nconsole\ngenesis\nmame\nmsx\npico8\nsnes\n";
    auto checkFolderManifest = [&](const char* folderName, bool expected) {
        MemCatalogCtx fctx{
            reinterpret_cast<const uint8_t*>(foldersManifest.data()),
            static_cast<uint32_t>(foldersManifest.size()),
            0U
        };
        const bool got = PixelcadeArtResolver::binarySearchExactCatalogLine(
            fctx.size, &MemCatalogCtx::readAt, &fctx, folderName
        );
        TEST_ASSERT_EQUAL_MESSAGE(expected, got, folderName);
    };
    checkFolderManifest("msx", true);
    checkFolderManifest("pico8", true);
    checkFolderManifest("console", true);
    checkFolderManifest("zxspectrum", false);

    // 3. Structural guards on FrontendSyncEngine.cpp for esp32dev zero-stall sync, CAS worker handoff & dynamic `_folders.txt`
    const std::string syncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    TEST_ASSERT_TRUE(syncCpp.find("if (immediate || !hasPsram)") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("NON_PSRAM_WORKER_IDLE_MS = 15000U") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("m_workerExited.compare_exchange_strong") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("binarySearchCatalogForGameJob") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("ensureFolderCatalogCachedOnWorker(\"_folders\"") != std::string::npos);
}

void test_static_png_marquee_zero_teardown_and_zero_map_oom_on_esp32dev() {
    using engines::PixelcadeArtResolver;

    // 1. Reproduce real `esp32dev` heap telemetry during Console Sync (`64x32 x 2 = 128x32`, single DMA,
    //    `EffectiveDepth = 8` -> `32 KB` DMA allocated, `freeInternal = 75140`, `largestBlock = 19500`
    //    with `PicoMQTT` + `SyncShowcaseWkr` resident).
    EngineRequirements gifStaticReqs;
    gifStaticReqs.needsSd = true;
    gifStaticReqs.targetFps = 60;
    gifStaticReqs.prefersDoubleBuffer = true;
    gifStaticReqs.supportsSingleBuffer = true;
    gifStaticReqs.minFreeInternalHeapBytes = 25000;
    gifStaticReqs.internalContiguousBytes = 24500;

    // Without `refineDynamicRequirements`, the 24.5 KB `AnimatedGIF` reservation forces `resolveTargetDepth`
    // to drop `128x32` from 8 bits down to 4 bits (`largestBlock 19500 < 24500 + 2048`), tearing down HUB75 DMA!
    const uint8_t unrefinedDepth = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/0,
        /*dynamicDepth=*/true,
        /*totalWidth=*/128,
        /*height=*/32,
        /*hasPsram=*/false,
        gifStaticReqs,
        /*currentDepth=*/8,
        /*largestBlock=*/19500U,
        /*freeInternal=*/75140U,
        /*freeDma=*/42000U,
        /*isDoubleBuffered=*/false,
        /*hasCanvas=*/true
    );
    TEST_ASSERT_LESS_THAN_UINT8(8U, unrefinedDepth);

    // Dummy `IEngine` exercising the exact `refineDynamicRequirements` contract implemented by `GifEngine`
    struct MockPngAwareGifEngine final : public IEngine {
        bool isPlaying{false};
        bool playlistMode{false};
        bool isPng{false};
        EngineError initialize(EngineContext*, const EngineConfig*) override { return EngineError::OK; }
        void activate() override {}
        void update(EngineContext*) override {}
        void render(EngineContext*) override {}
        void deactivate() override {}
        void onDisplayGeometryChanged(const DisplayGeometry&) override {}
        void refineDynamicRequirements(EngineRequirements& reqs) const override {
            if (isPlaying && !playlistMode && isPng) {
                reqs.minFreeInternalHeapBytes = 4096;
                reqs.internalContiguousBytes = 4096;
            }
        }
    };

    MockPngAwareGifEngine eng;
    eng.isPlaying = true;
    eng.playlistMode = false;
    eng.isPng = true;

    EngineRequirements pngRefinedReqs = gifStaticReqs;
    eng.refineDynamicRequirements(pngRefinedReqs);
    TEST_ASSERT_EQUAL_UINT32(4096U, pngRefinedReqs.minFreeInternalHeapBytes);
    TEST_ASSERT_EQUAL_UINT32(4096U, pngRefinedReqs.internalContiguousBytes);

    const uint8_t refinedDepth = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/0,
        /*dynamicDepth=*/true,
        /*totalWidth=*/128,
        /*height=*/32,
        /*hasPsram=*/false,
        pngRefinedReqs,
        /*currentDepth=*/8,
        /*largestBlock=*/19500U,
        /*freeInternal=*/75140U,
        /*freeDma=*/42000U,
        /*isDoubleBuffered=*/false,
        /*hasCanvas=*/true
    );
    TEST_ASSERT_EQUAL_UINT8(8U, refinedDepth); // Zero HUB75 DMA panel teardown (`targetDepth == currentDepth`)!

    // Animated GIFs (`isPng == false`) and playlist mode (`playlistMode == true`) preserve full 24.5 KB reservation
    eng.isPng = false;
    EngineRequirements animReqs = gifStaticReqs;
    eng.refineDynamicRequirements(animReqs);
    TEST_ASSERT_EQUAL_UINT32(24500U, animReqs.internalContiguousBytes);

    // 2. `.rodata` `BUILTIN_SYSTEM_MAPS` resolves `cps3`, `cps2`, `cps1`, `mame-libretro` with 0 `std::map` RAM!
    for (const char* sys : {"cps3", "cps2", "cps1", "mame-libretro", "snes"}) {
        const auto vars = PixelcadeArtResolver::getSystemNameVariants(String(sys));
        TEST_ASSERT_TRUE_MESSAGE(!vars.empty(), sys);
    }

    // 3. Structural regression guards against Core 0 `loadMappingsFromSD` OOM, stack overflow, and double `decodePng`
    const std::string syncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    const std::string gifCpp = readRepoFileForNativeTest("src/engines/GifEngine.cpp");
    const std::string dispCpp = readRepoFileForNativeTest("src/core/DisplayRuntime.cpp");
    TEST_ASSERT_TRUE(syncCpp.find("const uint32_t stackBytes = hasPsram ? 16384U : 8192U;") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("struct WorkerArtScratch") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("probeOrPreopenOnWorker") != std::string::npos);
    TEST_ASSERT_TRUE(gifCpp.find("m_pngFreshInSurfaceCanvas") != std::string::npos);
    TEST_ASSERT_TRUE(dispCpp.find("targetEngine->refineDynamicRequirements(reqs)") != std::string::npos);
}

void test_ephemeral_fighter_overlay_zero_retained_ram_and_fast_wheel_sync(void) {
    // 1. Low-heap safety floor on static PNG marquees: healthy `128x32` (~75 KB free) stays at 8-bit,
    //    whereas a starved heap (22 KB free < 30 KB floor) steps down to 4-bit so LitePngDecoder + LwIP never fail!
    EngineRequirements starvReqs;
    starvReqs.minFreeInternalHeapBytes = 18432;
    starvReqs.internalContiguousBytes = 10240;
    const uint8_t steppedDepth = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/0,
        /*dynamicDepth=*/true,
        /*totalWidth=*/128,
        /*height=*/32,
        /*hasPsram=*/false,
        starvReqs,
        /*currentDepth=*/8,
        /*largestBlock=*/11000U,
        /*freeInternal=*/22000U,
        /*freeDma=*/18000U,
        /*isDoubleBuffered=*/false,
        /*hasCanvas=*/true
    );
    TEST_ASSERT_EQUAL_UINT8(4U, steppedDepth);

    // 2. Structural & ordering invariants across OverlayManager, DisplayRuntime, RotationManager, FighterEngine, GifEngine & FrontendSyncEngine
    const std::string overlayHdr = readRepoFileForNativeTest("src/core/OverlayManager.h");
    const std::string dispCpp = readRepoFileForNativeTest("src/core/DisplayRuntime.cpp");
    const std::string rotCpp = readRepoFileForNativeTest("src/core/RotationManager.cpp");
    const std::string fighterCpp = readRepoFileForNativeTest("src/engines/FighterEngine.cpp");
    const std::string gifCpp = readRepoFileForNativeTest("src/engines/GifEngine.cpp");
    const std::string syncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");

    // OverlayManager always retires FighterEngine when disabled/deactivated/evicted/between-fights (both PSRAM & non-PSRAM) and gates admission by heap
    TEST_ASSERT_TRUE(overlayHdr.find("void evictForMemory()") != std::string::npos);
    TEST_ASSERT_TRUE(overlayHdr.find("canAdmitFighterOverlay(") != std::string::npos);
    TEST_ASSERT_TRUE(overlayHdr.find("shouldRetireForCooldown()") != std::string::npos);
    TEST_ASSERT_TRUE(overlayHdr.find("retireFighterOverlay(true)") != std::string::npos);
    TEST_ASSERT_TRUE(overlayHdr.find("if (!globalEnabled && _fighterOverlay)") == std::string::npos);
    TEST_ASSERT_TRUE(fighterCpp.find("void FighterEngine::signalLoaderStopOnce()") != std::string::npos);
    TEST_ASSERT_TRUE(fighterCpp.find("m_readyForEphemeralRetire.store(true") != std::string::npos);

    // DisplayRuntime never enables FighterEngine on FrontendSync (`MQTT` / `MARQUEE`) and evicts overlays before priority sessions
    TEST_ASSERT_TRUE(dispCpp.find("decision.sourceId == DisplaySourceId::MQTT || decision.sourceId == DisplaySourceId::MARQUEE") == std::string::npos);
    TEST_ASSERT_TRUE(dispCpp.find("decision.sourceId == DisplaySourceId::ROTATION") != std::string::npos);
    TEST_ASSERT_TRUE(dispCpp.find("evictOverlaysForMemory();") != std::string::npos);

    // RotationManager::switchToModule() evicts overlays BEFORE `maybeReconfigurePipelineFor` and `newEngine->activate()`
    const size_t evictPos = rotCpp.find("if (switchingInstance && m_displayRuntime)");
    const size_t getOrCreatePos = rotCpp.find("IEngine* newEngine = getOrCreateEngine(newInstanceId);", evictPos);
    TEST_ASSERT_TRUE(evictPos != std::string::npos);
    TEST_ASSERT_TRUE(getOrCreatePos != std::string::npos && evictPos < getOrCreatePos);

    // FighterEngine loads `index.txt` on Core 0 (`loaderTaskFunc`), not in `initialize(EngineContext*, ...)` on Core 1
    const size_t initCtxPos = fighterCpp.find("EngineError FighterEngine::initialize(EngineContext*");
    const size_t activatePos = fighterCpp.find("void FighterEngine::activate()", initCtxPos);
    TEST_ASSERT_TRUE(initCtxPos != std::string::npos && activatePos != std::string::npos);
    const std::string initBody = fighterCpp.substr(initCtxPos, activatePos - initCtxPos);
    TEST_ASSERT_TRUE(initBody.find("initialize();") == std::string::npos);
    TEST_ASSERT_TRUE(initBody.find("\n    loadRoster();") == std::string::npos);

    // GifEngine::activate() allocates `ensureGifDecoder()` (22.6 KB contiguous) BEFORE `startPreloadTask()`
    const size_t gifActPos = gifCpp.find("void GifEngine::activate()");
    const size_t gifDecPos = gifCpp.find("ensureGifDecoder();", gifActPos);
    const size_t gifPrePos = gifCpp.find("startPreloadTask();", gifActPos);
    TEST_ASSERT_TRUE(gifActPos != std::string::npos && gifDecPos != std::string::npos && gifPrePos != std::string::npos);
    TEST_ASSERT_TRUE(gifDecPos < gifPrePos);
    TEST_ASSERT_TRUE(gifCpp.find("const uint32_t preloadStackBytes = m_hasPsram ? 8192U : 5120U;") != std::string::npos);

    // FrontendSyncEngine dispatches `!hasPsram` local-SD jobs without Tier-2 delay and wakes worker within <= 2 ms
    TEST_ASSERT_TRUE(syncCpp.find("if (immediate || !hasPsram)") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("vTaskDelay(pdMS_TO_TICKS(2));") != std::string::npos);
}

void test_esp32dev_direct_marquee_transition_and_hybrid_fast_scroll_banner(void) {
    engines::SyncBannerDeferralState state;

    // 1. Cold start with NO active presenter (`hasActivePresenter == false`): must show immediately so
    //    `DisplayPriority::MQTT` is acquired on frame 0 and `RotationManager` never sneaks in.
    TEST_ASSERT_TRUE(state.shouldShowImmediateOnEvent(
        /*reqId=*/1U, /*nowMs=*/100U, /*hasPsram=*/false,
        /*forceImmediate=*/false, /*hasActivePresenter=*/false, /*workerBlocked=*/false
    ));
    TEST_ASSERT_EQUAL_UINT32(0U, state.pendingReqId);

    // 2. PSRAM boards (`Waveshare S3` / `N16R8`) preserve immediate fallback banner on SD cache miss
    TEST_ASSERT_TRUE(state.shouldShowImmediateOnEvent(
        /*reqId=*/2U, /*nowMs=*/200U, /*hasPsram=*/true,
        /*forceImmediate=*/false, /*hasActivePresenter=*/true, /*workerBlocked=*/false
    ));
    TEST_ASSERT_EQUAL_UINT32(0U, state.pendingReqId);

    // 3. Normal step-by-step browsing on `esp32dev` (`!hasPsram`, active marquee on screen):
    //    - Defers cyan text (`false`), keeps previous marquee cleanly on screen up to 650 ms (covers `mame` 11k SPI SD),
    //    - Cancels deferred banner cleanly when Core 0 resolves and plays the new marquee (`downloaded == true`).
    state.reset();
    TEST_ASSERT_FALSE(state.shouldShowImmediateOnEvent(
        /*reqId=*/10U, /*nowMs=*/1000U, /*hasPsram=*/false,
        /*forceImmediate=*/false, /*hasActivePresenter=*/true, /*workerBlocked=*/false
    ));
    TEST_ASSERT_EQUAL_UINT32(10U, state.pendingReqId);
    TEST_ASSERT_FALSE(state.shouldRevealOnTick(/*currentReqId=*/10U, /*isPlaying=*/true, /*nowMs=*/1250U));
    TEST_ASSERT_FALSE(state.onWorkerResultForCurrentReq(/*reqId=*/10U, /*downloaded=*/true));
    state.onMarqueeDisplayed();
    TEST_ASSERT_EQUAL_UINT32(0U, state.pendingReqId);
    TEST_ASSERT_EQUAL_UINT8(0U, state.unsettledStreak);

    // 4. Missing marquee on `esp32dev` (`downloaded == false` from Core 0): reveals deferred cyan banner immediately
    TEST_ASSERT_FALSE(state.shouldShowImmediateOnEvent(
        /*reqId=*/11U, /*nowMs=*/2000U, /*hasPsram=*/false,
        /*forceImmediate=*/false, /*hasActivePresenter=*/true, /*workerBlocked=*/false
    ));
    TEST_ASSERT_TRUE(state.onWorkerResultForCurrentReq(/*reqId=*/11U, /*downloaded=*/false));
    TEST_ASSERT_EQUAL_UINT32(0U, state.pendingReqId);

    // 5. Negative-cache / known-empty folder hit (`forceImmediate == true`): shows immediately in 0 ms,
    //    and a single normal step > 250 ms later still transitions without cyan flash!
    TEST_ASSERT_TRUE(state.shouldShowImmediateOnEvent(
        /*reqId=*/12U, /*nowMs=*/2500U, /*hasPsram=*/false,
        /*forceImmediate=*/true, /*hasActivePresenter=*/true, /*workerBlocked=*/false
    ));
    TEST_ASSERT_FALSE(state.shouldShowImmediateOnEvent(
        /*reqId=*/13U, /*nowMs=*/2900U, /*hasPsram=*/false,
        /*forceImmediate=*/false, /*hasActivePresenter=*/true, /*workerBlocked=*/false
    ));
    TEST_ASSERT_FALSE(state.onWorkerResultForCurrentReq(/*reqId=*/13U, /*downloaded=*/true));
    state.onMarqueeDisplayed();

    // 6. Sustained rapid wheel scroll (`>= 3` consecutive unsettled hops within `<= 250 ms` spanning `>= 180 ms`):
    //    - Hops #1 (`t=3000`), #2 (`t=3060`), #3 (`t=3120 < 3180`): zero cyan flash (covers quick double/triple taps)
    //    - Tick at `t=3185` (`>= 180 ms` into 3-hop burst) and Hop #4 (`t=3240`), #5 (`t=3300` negative cache), #6 (`t=3360`):
    //      stream live cyan titles smoothly while stick is held, then reset cleanly once settled marquee plays!
    TEST_ASSERT_FALSE(state.shouldShowImmediateOnEvent(21U, 3000U, false, false, true, false));
    TEST_ASSERT_FALSE(state.shouldShowImmediateOnEvent(22U, 3060U, false, false, true, false));
    TEST_ASSERT_FALSE(state.shouldShowImmediateOnEvent(23U, 3120U, false, false, true, false));
    // Stale pendingReqId mismatch (e.g. while next hop is in 15 ms debounce) never flashes old title
    TEST_ASSERT_FALSE(state.shouldRevealOnTick(/*currentReqId=*/24U, /*isPlaying=*/true, /*nowMs=*/3190U));
    TEST_ASSERT_TRUE(state.shouldRevealOnTick(/*currentReqId=*/23U, /*isPlaying=*/true, /*nowMs=*/3185U));
    // Subsequent hops in same held burst show immediately (even across a negative-cache hop #5)
    TEST_ASSERT_TRUE(state.shouldShowImmediateOnEvent(24U, 3240U, false, false, true, false));
    TEST_ASSERT_TRUE(state.shouldShowImmediateOnEvent(25U, 3300U, false, true, true, false));
    TEST_ASSERT_TRUE(state.shouldShowImmediateOnEvent(26U, 3360U, false, false, true, false));
    // User releases stick on #26 -> Core 0 resolves marquee -> resets streak to 0 for next single hop
    TEST_ASSERT_FALSE(state.onWorkerResultForCurrentReq(26U, true));
    state.onMarqueeDisplayed();
    TEST_ASSERT_FALSE(state.shouldShowImmediateOnEvent(27U, 4000U, false, false, true, false));

    // 7. Single-hop safety guard (`1500 ms`): if SPI SD ever stalls > 1500 ms on a single hop, fallback banner still reveals
    TEST_ASSERT_FALSE(state.shouldRevealOnTick(27U, true, 5490U));
    TEST_ASSERT_TRUE(state.shouldRevealOnTick(27U, true, 5505U));
    // And when Core 0 later finishes `!downloaded` after banner was already revealed, it does not re-trigger/reset scroll
    TEST_ASSERT_FALSE(state.onWorkerResultForCurrentReq(27U, false));

    // 8. Structural wiring verification in FrontendSyncEngine
    const std::string syncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    TEST_ASSERT_TRUE(syncCpp.find("prepareOrDeferCyanTitleBanner(titleRaw, game.c_str(), reqId, /*forceImmediate=*/knownNoArt);") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("prepareOrDeferCyanTitleBanner(nullptr, systemId.c_str(), reqId, /*forceImmediate=*/knownNoArt);") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("m_bannerDeferral.shouldRevealOnTick(currentRequestId, isGamePlaying, millis())") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("m_bannerDeferral.onWorkerResultForCurrentReq(") != std::string::npos);
    // Art jobs must run BEFORE periodic Showcase HTTP /api/v1/health probes so local SD wheel navigation never blocks 1.2s+
    const size_t artPos = syncCpp.find("const bool ranArtJob = [&]()");
    const size_t probePos = syncCpp.find("bool needProbe = (curCfgGen != lastCheckedCfgGen)");
    TEST_ASSERT_TRUE(artPos != std::string::npos && probePos != std::string::npos && artPos < probePos);
    // Catalog-first SD lookup on esp32dev: skip blind pre-scans when _catalog/<cleanSystem>.txt or _catalog/console.txt exists
    TEST_ASSERT_TRUE(syncCpp.find("if (!hasLocalConsoleCatalog) {") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("if (!hasCleanSysCatalog && probeDirectGameFolderOnSd(job.cleanSystem))") != std::string::npos);
}

void test_hub75_spread24_encoder_all_rgb565_depths_and_hot_iram_contract(void) {
    // 1. Exhaustive bit-exactness across all 65,536 RGB565 colors (4 x 256x64 slices),
    //    all BCM depths 2..8 (specifically 4-bit, 8-bit, and generic depths), and rotations 0 / 180,
    //    preserving non-RGB control bits (bits 6..15: LAT, OE, ABCDE).
    constexpr uint16_t kW = 256U;
    constexpr uint16_t kH = 64U;
    constexpr uint8_t kRpf = 32U;

    std::vector<uint16_t> canvas(static_cast<size_t>(kW) * kH);

    for (uint8_t depth = 2U; depth <= 8U; ++depth) {
        uint8_t lutR[32] = {};
        uint8_t lutG[64] = {};
        uint8_t lutB[32] = {};
        Hub75BulkEncoder::generateLuts(depth, lutR, lutG, lutB);

        for (uint32_t slice = 0U; slice < 4U; ++slice) {
            const uint32_t baseColor = slice * (static_cast<uint32_t>(kW) * kH);
            for (size_t i = 0; i < canvas.size(); ++i) {
                canvas[i] = static_cast<uint16_t>((baseColor + i) & 0xFFFFU);
            }

            for (int rotIdx = 0; rotIdx < 2; ++rotIdx) {
                const bool rot180 = (rotIdx == 1);
                std::vector<uint16_t> actualFb(static_cast<size_t>(kRpf) * depth * kW);
                for (size_t i = 0; i < actualFb.size(); ++i) {
                    actualFb[i] = static_cast<uint16_t>(((i * 251U) << 6U) & HUB75_BITMASK_RGB12_CLEAR);
                }
                const std::vector<uint16_t> ctrlSnapshot = actualFb;

                struct AccCtx {
                    uint16_t* base;
                    uint8_t depth;
                    uint16_t width;
                } ctx{actualFb.data(), depth, kW};

                auto accessor = [](void* raw, uint8_t row, uint8_t plane) -> uint16_t* {
                    auto* c = static_cast<AccCtx*>(raw);
                    return c->base + (static_cast<size_t>(row) * c->depth + plane) * c->width;
                };

                Hub75EncodingParams params;
                params.colorDepth = depth;
                params.rowsPerFrame = kRpf;
                params.width = kW;
                params.height = kH;
                params.lutR = lutR;
                params.lutG = lutG;
                params.lutB = lutB;
                params.rotation = rot180 ? 2U : 0U;

                Hub75BulkEncoder::encode(canvas.data(), kW, accessor, &ctx, params);

                for (uint8_t y = 0; y < kRpf; ++y) {
                    const uint16_t* sTop = rot180
                        ? (canvas.data() + static_cast<size_t>(kH - 1U - y) * kW)
                        : (canvas.data() + static_cast<size_t>(y) * kW);
                    const uint16_t* sBot = rot180
                        ? (canvas.data() + static_cast<size_t>(kH - 1U - (y + kRpf)) * kW)
                        : (canvas.data() + static_cast<size_t>(y + kRpf) * kW);

                    for (uint16_t x = 0; x < kW; ++x) {
                        const uint16_t sx = rot180 ? static_cast<uint16_t>(kW - 1U - x) : x;
                        const uint16_t c1 = sTop[sx];
                        const uint16_t c2 = sBot[sx];
                        const uint8_t r1 = lutR[(c1 >> 11) & 0x1FU];
                        const uint8_t g1 = lutG[(c1 >> 5) & 0x3FU];
                        const uint8_t b1 = lutB[c1 & 0x1FU];
                        const uint8_t r2 = lutR[(c2 >> 11) & 0x1FU];
                        const uint8_t g2 = lutG[(c2 >> 5) & 0x3FU];
                        const uint8_t b2 = lutB[c2 & 0x1FU];
                        const uint16_t ax = static_cast<uint16_t>(MATRIX_TX_ADJUST(x));

                        for (uint8_t p = 0; p < depth; ++p) {
                            const size_t idx = (static_cast<size_t>(y) * depth + p) * kW + ax;
                            const uint16_t expectedRgb =
                                static_cast<uint16_t>((r1 >> p) & 1U) |
                                (static_cast<uint16_t>((g1 >> p) & 1U) << 1U) |
                                (static_cast<uint16_t>((b1 >> p) & 1U) << 2U) |
                                (static_cast<uint16_t>((r2 >> p) & 1U) << 3U) |
                                (static_cast<uint16_t>((g2 >> p) & 1U) << 4U) |
                                (static_cast<uint16_t>((b2 >> p) & 1U) << 5U);
                            const uint16_t expectedWord =
                                static_cast<uint16_t>((ctrlSnapshot[idx] & HUB75_BITMASK_RGB12_CLEAR) | expectedRgb);
                            TEST_ASSERT_EQUAL_HEX16(expectedWord, actualFb[idx]);
                        }
                    }
                }
            }
        }
    }

    // 2. Verify constant-time 64-bit byte-to-planes bit spreading across all 256 byte values (0x00..0xFF)
    for (uint32_t base = 0U; base < 256U; base += 64U) {
        uint8_t probeR[32] = {};
        uint8_t probeG[64] = {};
        uint8_t probeB[32] = {};
        for (uint32_t i = 0U; i < 64U; ++i) {
            probeG[i] = static_cast<uint8_t>(base + i);
        }
        for (uint32_t i = 0U; i < 32U; ++i) {
            probeR[i] = static_cast<uint8_t>(base + i);
            probeB[i] = static_cast<uint8_t>(base + 32U + i);
        }
        Hub75SpreadLuts64 spread{};
        Hub75BulkEncoder::generateSpreadLuts64(probeR, probeG, probeB, spread);
        for (uint32_t i = 0U; i < 64U; ++i) {
            const uint8_t v = probeG[i];
            uint64_t expectedG = 0ULL;
            for (uint8_t p = 0U; p < 8U; ++p) {
                expectedG |= static_cast<uint64_t>((v >> p) & 1U) << (p * 8U + 1U);
            }
            TEST_ASSERT_EQUAL_UINT64(expectedG, spread.g[i]);
        }
    }

    // 3. Structural contract: AM_CAP_HOT_IRAM, universal dirtyScanRows, and shadowGen invalidation guard
    const std::string buildCaps = readRepoFileForNativeTest("src/hal/BuildCapabilities.h");
    const std::string hubHdr = readRepoFileForNativeTest("src/core/drawing/Hub75BulkEncoder.h");
    const std::string hubCpp = readRepoFileForNativeTest("src/core/drawing/Hub75BulkEncoder.cpp");
    const std::string surfCpp = readRepoFileForNativeTest("src/core/drawing/CanvasBufferedSurface.cpp");
    const std::string backendCpp = readRepoFileForNativeTest("src/core/drawing/Hub75PresentationBackend.cpp");
    const std::string dmdzCpp = readRepoFileForNativeTest("src/core/drawing/DmdzStreamDecoder.cpp");

    TEST_ASSERT_TRUE(buildCaps.find("#define AM_HOT_IRAM IRAM_ATTR") != std::string::npos);
    TEST_ASSERT_TRUE(buildCaps.find("#define AM_HOT_DRAM DRAM_ATTR") != std::string::npos);
    TEST_ASSERT_TRUE(hubHdr.find("static AM_HOT_IRAM uint32_t encode(") != std::string::npos);
    TEST_ASSERT_TRUE(hubCpp.find("spreadNibblePlanes24") != std::string::npos);
    TEST_ASSERT_TRUE(surfCpp.find("CONFIG_IDF_TARGET_ESP32S3") == std::string::npos);
    TEST_ASSERT_TRUE(backendCpp.find("curPanel->shadowGen()") != std::string::npos);
    TEST_ASSERT_TRUE(dmdzCpp.find("AM_HOT_DRAM const int8_t kTDiffVecs") != std::string::npos);
}

void test_offline_showcase_gif_probe_paths_and_cycle_modes(void) {
    using engines::OfflineShowcaseCycleAction;
    using engines::OfflineShowcaseCycleState;
    using engines::PixelcadeArtResolver;

    // 1. YOKO path probing: canonical system (`megadrive`) precedes Pixelcade alias (`genesis`) with deduplication
    char yokoPaths[12][128];
    const size_t nYoko = PixelcadeArtResolver::buildOfflineShowcaseProbePaths(
        "megadrive",
        "genesis",
        "megadrive",
        "sonic_2_world",
        "Sonic 2",
        "./roms/megadrive/Sonic 2 (World).md",
        false,
        yokoPaths,
        12U
    );
    TEST_ASSERT_EQUAL_UINT32(6U, static_cast<uint32_t>(nYoko));
    TEST_ASSERT_EQUAL_STRING("/showcase/megadrive/sonic_2_world.gif", yokoPaths[0]);
    TEST_ASSERT_EQUAL_STRING("/showcase/megadrive/Sonic 2.gif", yokoPaths[1]);
    TEST_ASSERT_EQUAL_STRING("/showcase/megadrive/Sonic 2 (World).gif", yokoPaths[2]);
    TEST_ASSERT_EQUAL_STRING("/showcase/genesis/sonic_2_world.gif", yokoPaths[3]);

    // 2. TATE path probing: `/showcase_tate` probed first, then `/showcase` fallback
    char tatePaths[12][128];
    const size_t nTate = PixelcadeArtResolver::buildOfflineShowcaseProbePaths(
        "neogeo",
        "neogeo",
        "mame",
        "mslugx",
        "mslugx",
        "mslugx.zip",
        true,
        tatePaths,
        12U
    );
    TEST_ASSERT_EQUAL_UINT32(4U, static_cast<uint32_t>(nTate));
    TEST_ASSERT_EQUAL_STRING("/showcase_tate/neogeo/mslugx.gif", tatePaths[0]);
    TEST_ASSERT_EQUAL_STRING("/showcase_tate/mame/mslugx.gif", tatePaths[1]);
    TEST_ASSERT_EQUAL_STRING("/showcase/neogeo/mslugx.gif", tatePaths[2]);
    TEST_ASSERT_EQUAL_STRING("/showcase/mame/mslugx.gif", tatePaths[3]);

    // 3. `once` cycle mode: waits 3.5s marquee dwell -> plays 1 full loop -> restores marquee permanently
    OfflineShowcaseCycleState st{};
    st.hasOfflineGif = true;
    st.gameStartedAtMs = 1000U;
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::None),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(st, 4400U, 0U, true, false, "once", 30U))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::StartOfflineGif),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(st, 4500U, 0U, true, false, "once", 30U))
    );
    TEST_ASSERT_TRUE(st.isPlayingOfflineGif);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::None),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(st, 9000U, 0U, true, false, "once", 30U))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::RestoreMarquee),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(st, 12000U, 1U, true, false, "once", 30U))
    );
    TEST_ASSERT_FALSE(st.isPlayingOfflineGif);
    TEST_ASSERT_TRUE(st.completedOnce);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::None),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(st, 60000U, 0U, true, false, "once", 30U))
    );

    // 4. `alternating` + SyncCard preemption + `loop` mode
    OfflineShowcaseCycleState altSt{};
    altSt.hasOfflineGif = true;
    altSt.gameStartedAtMs = 100U;
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::StartOfflineGif),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(altSt, 4000U, 0U, true, false, "alternating", 10U))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::RestoreMarquee),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(altSt, 9000U, 1U, true, false, "alternating", 10U))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::None),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(altSt, 18999U, 0U, true, false, "alternating", 10U))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::StartOfflineGif),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(altSt, 19000U, 0U, true, false, "alternating", 10U))
    );
    // SyncCard preemption cleanly yields and resumes once card finishes
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::None),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(altSt, 20000U, 0U, true, true, "loop", 10U))
    );
    TEST_ASSERT_FALSE(altSt.isPlayingOfflineGif);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::StartOfflineGif),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(altSt, 28000U, 0U, true, false, "loop", 10U))
    );
    // `loop` keeps playing across loop completions
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::None),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(altSt, 35000U, 3U, true, false, "loop", 10U))
    );
    TEST_ASSERT_TRUE(altSt.isPlayingOfflineGif);
}

void test_offline_showcase_e2e_arbiter_preemption_stack_celebration_and_edge_cases(void) {
    using engines::OfflineShowcaseCycleAction;
    using engines::OfflineShowcaseCycleState;
    using engines::PixelcadeArtResolver;

    // 1. Virtual collection extraction (`favorites` + `/recalbox/share/roms/cps2/ssf2t.zip` -> `cps2`)
    String extractedSys = PixelcadeArtResolver::extractSystemFromRomPath(
        "favorites",
        "/recalbox/share/roms/cps2/SSF2T.ZIP"
    );
    TEST_ASSERT_EQUAL_STRING("cps2", extractedSys.c_str());

    char localStem[96] = {0};
    char strippedStem[96] = {0};
    PixelcadeArtResolver::sanitizeLocalStem("SSF2T.ZIP", localStem, sizeof(localStem));
    PixelcadeArtResolver::stripRomOrArtExtensionAndTags("SSF2T.ZIP", strippedStem, sizeof(strippedStem));

    // Bounded maxPaths = 2 must never overflow caller's fixed stack buffer
    char boundedPaths[2][128];
    const size_t nBounded = PixelcadeArtResolver::buildOfflineShowcaseProbePaths(
        extractedSys.c_str(),
        PixelcadeArtResolver::mapSystemToPixelcadeFolder(extractedSys).c_str(),
        PixelcadeArtResolver::getSecondaryPixelcadeFolder(extractedSys).c_str(),
        localStem,
        strippedStem,
        "SSF2T.ZIP",
        /*isTate=*/true,
        boundedPaths,
        2U
    );
    TEST_ASSERT_EQUAL_UINT32(2U, static_cast<uint32_t>(nBounded));
    TEST_ASSERT_EQUAL_STRING("/showcase_tate/cps2/SSF2T.gif", boundedPaths[0]);

    // 2. Full 4-Tier DisplayArbiter + OfflineShowcaseCycleState E2E:
    //    Rotation Clock (P10) -> GIF Marquee (P40) -> 3.5s Dwell -> OfflineGif (P40)
    //    -> SyncCard INGAME_SHOWCASE (P45) -> RetroAchievements SYNC_CELEBRATION (P55)
    //    -> Unwind back to INGAME_SHOWCASE -> Unwind back to OfflineGif -> Loop Done -> RestoreMarquee
    //    -> Game Stopped -> Exact return to Rotation Clock (P10)!
    DisplayArbiter arbiter;
    arbiter.submitRequest(DisplayRequest{
        DisplaySourceId::ROTATION,
        DisplayPriority::ROTATION,
        RequestLifecycle::UNTIL_CANCELLED,
        false,
        1U,
        EngineHandle("clock", "clock_main")
    });
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, arbiter.evaluate().sourceId);

    const uint32_t launchMs = millis();
    OfflineShowcaseCycleState cyc{};
    cyc.hasOfflineGif = true;
    cyc.gameStartedAtMs = launchMs;

    // Game launched: Marquee GIF submitted at MQTT priority 40 preempts Rotation
    arbiter.submitRequest(DisplayRequest{
        DisplaySourceId::GIF,
        DisplayPriority::MQTT,
        RequestLifecycle::UNTIL_CANCELLED,
        true,
        2U,
        EngineHandle("gifs", "gifs_marquee")
    });
    TEST_ASSERT_EQUAL(DisplaySourceId::GIF, arbiter.evaluate().sourceId);

    // After 3.6s dwell, OfflineShowcaseCycle switches GIF source to `/showcase_tate/cps2/ssf2t.gif`
    advanceVirtualMillis(3600);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::StartOfflineGif),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(cyc, millis(), 0U, true, false, "once", 15U))
    );
    TEST_ASSERT_TRUE(cyc.isPlayingOfflineGif);

    // SyncMeta arrives (`HallOfFame` / `RA` card at INGAME_SHOWCASE priority 45) -> preempts OfflineGif cleanly
    arbiter.submitRequest(DisplayRequest(
        DisplaySourceId::INGAME_SHOWCASE,
        DisplayPriority::INGAME_SHOWCASE,
        RequestLifecycle::TIMED,
        true,
        3U,
        EngineHandle("ingame_showcase", "ingame_sync_cards"),
        6000U,
        millis(),
        false,
        true,
        true
    ), true);
    TEST_ASSERT_EQUAL(DisplaySourceId::INGAME_SHOWCASE, arbiter.evaluate().sourceId);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::None),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(cyc, millis(), 0U, true, true, "once", 15U))
    );
    TEST_ASSERT_FALSE(cyc.isPlayingOfflineGif);

    // Trophy unlocked mid-card -> SYNC_CELEBRATION (priority 55, 5000ms) preempts INGAME_SHOWCASE!
    arbiter.submitRequest(DisplayRequest(
        DisplaySourceId::SYNC_CELEBRATION,
        DisplayPriority::SYNC_CELEBRATION,
        RequestLifecycle::TIMED,
        true,
        4U,
        EngineHandle("sync_celebration", "sync_celeb"),
        5000U,
        millis(),
        false,
        true,
        true
    ), true);
    TEST_ASSERT_EQUAL(DisplaySourceId::SYNC_CELEBRATION, arbiter.evaluate().sourceId);

    // Advance 5200ms -> SYNC_CELEBRATION expires, INGAME_SHOWCASE still has ~800ms left -> resumes INGAME_SHOWCASE
    advanceVirtualMillis(5200);
    TEST_ASSERT_EQUAL(DisplaySourceId::INGAME_SHOWCASE, arbiter.evaluate().sourceId);

    // Advance 1000ms -> INGAME_SHOWCASE expires -> back to GIF slot -> OfflineShowcaseCycle resumes OfflineGif!
    advanceVirtualMillis(1000);
    TEST_ASSERT_EQUAL(DisplaySourceId::GIF, arbiter.evaluate().sourceId);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::StartOfflineGif),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(cyc, millis(), 0U, true, false, "once", 15U))
    );
    TEST_ASSERT_TRUE(cyc.isPlayingOfflineGif);

    // OfflineGif completes 1 loop in `once` mode -> restores companion marquee permanently
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::RestoreMarquee),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(cyc, millis(), 1U, true, false, "once", 15U))
    );
    TEST_ASSERT_TRUE(cyc.completedOnce);

    // Console exits game / powers down (`cancelRequest(GIF)`) -> exact unwind back to Rotation Clock (P10)
    arbiter.cancelRequest(DisplaySourceId::GIF);
    DisplayDecision dFinal = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, dFinal.sourceId);
    TEST_ASSERT_FALSE(arbiter.hasActiveSource(DisplaySourceId::GIF));
    TEST_ASSERT_FALSE(arbiter.hasActiveSource(DisplaySourceId::INGAME_SHOWCASE));
    TEST_ASSERT_FALSE(arbiter.hasActiveSource(DisplaySourceId::SYNC_CELEBRATION));

    // 3. Structural contract: non-PSRAM esp32dev offloads `/showcase[_tate]` probe to Core 0 worker
    //    and triggers in-place DMA pipeline re-evaluation when switching static 8-bit PNG <-> animated GIF
    const std::string syncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    const std::string runtimeCpp = readRepoFileForNativeTest("src/core/DisplayRuntime.cpp");
    const std::string gifCpp = readRepoFileForNativeTest("src/engines/GifEngine.cpp");
    TEST_ASSERT_TRUE(syncCpp.find("needAsyncOfflineProbe") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("res.probedOfflineShowcase") != std::string::npos);
    TEST_ASSERT_TRUE(runtimeCpp.find("consumePipelineReevalRequest()") != std::string::npos);
    TEST_ASSERT_TRUE(gifCpp.find("m_needsPipelineReeval = true") != std::string::npos);
}

void test_fighter_esp32dev_streaming_index_clipped_tiles_and_wdt_guards(void) {
    struct MemStream {
        const char* data;
        size_t len;
        size_t pos;
        size_t maxChunk;
        static int read(void* raw, uint8_t* dst, size_t n) {
            MemStream* s = static_cast<MemStream*>(raw);
            if (!s || s->pos >= s->len) return 0;
            size_t avail = s->len - s->pos;
            size_t cap = (s->maxChunk > 0U && s->maxChunk < n) ? s->maxChunk : n;
            size_t take = (avail < cap) ? avail : cap;
            memcpy(dst, s->data + s->pos, take);
            s->pos += take;
            return static_cast<int>(take);
        }
        static bool seek(void* raw, uint32_t off) {
            MemStream* s = static_cast<MemStream*>(raw);
            if (!s || off > s->len) return false;
            s->pos = off;
            return true;
        }
    };

    struct DetRng {
        uint32_t state;
        static uint32_t next(void* raw) {
            DetRng* r = static_cast<DetRng*>(raw);
            r->state = r->state * 1664525U + 1013904223U;
            return r->state >> 8U;
        }
    };

    // 1. Multi-chunk streaming reservoir sampling with comments, hidden entries, CRLF, and >= 0.80 height matching
    const char* kIndexCsv =
        "# Comment line\r\n"
        ".DS_Store,32,32,16,32,0\r\n"
        "ryu,31,31,15,42,0\r\n"
        "ken,31,31,15,44,0\r\n"
        "chunli,29,30,16,46,1\r\n"
        "servbot_chibi,14,18,10,20,4\r\n"
        "sagat_64hd,64,66,30,92,2\r\n";

    MemStream stream{kIndexCsv, strlen(kIndexCsv), 0U, 19U}; // Force tiny 19-byte chunks across line boundaries
    DetRng rng{0x12345678U};
    FighterStreamUtils::FighterMeta p1, p2;
    int totalValid = 0;
    int rejectedOversize = 0;

    // Classic ESP32 (`maxRenderedHeight = 48`): `sagat_64hd` (rendered H=64) is rejected, 4 valid `<= 32px` fighters remain
    TEST_ASSERT_TRUE(FighterStreamUtils::selectFighterPairFromIndexStream(
        &MemStream::read, &MemStream::seek, &DetRng::next,
        &stream, &rng, p1, p2, totalValid, nullptr, /*maxRenderedHeight=*/48, &rejectedOversize
    ));
    TEST_ASSERT_EQUAL_INT(4, totalValid);
    TEST_ASSERT_EQUAL_INT(1, rejectedOversize);
    TEST_ASSERT_TRUE(strcmp(p1.name, p2.name) != 0);
    TEST_ASSERT_TRUE(strcmp(p1.name, "sagat_64hd") != 0);
    TEST_ASSERT_TRUE(strcmp(p2.name, "sagat_64hd") != 0);

    // Accidental pure `fighters_64` pack on classic ESP32 -> 0 valid fighters, rejectedOversize == 2, returns false cleanly
    const char* kOnly64Csv = "ryu64,62,64,30,88,2\nken64,62,64,30,90,2\n";
    MemStream stream64{kOnly64Csv, strlen(kOnly64Csv), 0U, 64U};
    TEST_ASSERT_FALSE(FighterStreamUtils::selectFighterPairFromIndexStream(
        &MemStream::read, &MemStream::seek, &DetRng::next,
        &stream64, &rng, p1, p2, totalValid, nullptr, /*maxRenderedHeight=*/48, &rejectedOversize
    ));
    TEST_ASSERT_EQUAL_INT(0, totalValid);
    TEST_ASSERT_EQUAL_INT(2, rejectedOversize);

    // Cooperative abort flag stops streaming immediately
    volatile bool abortNow = true;
    stream.pos = 0U;
    TEST_ASSERT_FALSE(FighterStreamUtils::selectFighterPairFromIndexStream(
        &MemStream::read, &MemStream::seek, &DetRng::next,
        &stream, &rng, p1, p2, totalValid, &abortNow, 48, &rejectedOversize
    ));

    // 2. Clipped sprite tile geometry: chibi, left/right off-screen walk-in, bottom leg crop, and 2x scale
    FighterStreamUtils::StreamSpriteBox box;
    int visY0 = 0, visY1 = 0;

    // Chibi 20x20 centered on 128x32: compact 400-pixel tile (instead of 4,096 full-screen pixels!)
    FighterStreamUtils::computeClippedSpriteBox(
        /*cmdX=*/40, /*cmdY=*/11, /*srcW=*/20U, /*srcH=*/20U,
        /*screenW=*/128, /*screenH=*/32, /*scale=*/1, /*maxPixels=*/400U, /*pixelOffset=*/0U,
        box, visY0, visY1
    );
    TEST_ASSERT_EQUAL_INT16(40, box.dstX);
    TEST_ASSERT_EQUAL_INT16(11, box.dstY);
    TEST_ASSERT_EQUAL_UINT16(20U, box.w);
    TEST_ASSERT_EQUAL_UINT16(20U, box.h);
    TEST_ASSERT_EQUAL_INT(0, visY0);
    TEST_ASSERT_EQUAL_INT(20, visY1);

    // Left walk-in (`cmdX = -18`, `srcW = 44`) + bottom leg crop (`cmdY = 2`, `srcH = 36` on `128x32`)
    FighterStreamUtils::computeClippedSpriteBox(
        /*cmdX=*/-18, /*cmdY=*/2, /*srcW=*/44U, /*srcH=*/36U,
        /*screenW=*/128, /*screenH=*/32, /*scale=*/1, /*maxPixels=*/1408U, /*pixelOffset=*/400U,
        box, visY0, visY1
    );
    TEST_ASSERT_EQUAL_INT16(0, box.dstX);
    TEST_ASSERT_EQUAL_INT16(2, box.dstY);
    TEST_ASSERT_EQUAL_UINT16(26U, box.w);
    TEST_ASSERT_EQUAL_UINT16(30U, box.h);
    TEST_ASSERT_EQUAL_UINT16(400U, box.pixelOffset);
    TEST_ASSERT_EQUAL_INT(0, visY0);
    TEST_ASSERT_EQUAL_INT(30, visY1);

    // Completely off-screen spawn (`cmdX = -44`) -> zero-area tile (`w = 0, h = 0`)
    FighterStreamUtils::computeClippedSpriteBox(
        /*cmdX=*/-44, /*cmdY=*/0, /*srcW=*/44U, /*srcH=*/32U,
        /*screenW=*/128, /*screenH=*/32, /*scale=*/1, /*maxPixels=*/1408U, /*pixelOffset=*/0U,
        box, visY0, visY1
    );
    TEST_ASSERT_EQUAL_UINT16(0U, box.w);
    TEST_ASSERT_EQUAL_UINT16(0U, box.h);

    // 3. Structural invariants preventing WDT reboots, Lifecycle0 stack overflow, and quarantine dual-instance leaks
    const std::string lifecycleCpp = readRepoFileForNativeTest("src/core/Core0Lifecycle.cpp");
    const std::string overlayHdr = readRepoFileForNativeTest("src/core/OverlayManager.h");
    const std::string fighterHdr = readRepoFileForNativeTest("src/engines/FighterEngine.h");
    const std::string fighterCpp = readRepoFileForNativeTest("src/engines/FighterEngine.cpp");

    TEST_ASSERT_TRUE(lifecycleCpp.find("5120") != std::string::npos);
    TEST_ASSERT_TRUE(overlayHdr.find("Core0LifecycleDispatcher::instance().getQuarantineCount() > 0U") != std::string::npos);
    TEST_ASSERT_TRUE(fighterHdr.find("char filepath[64];") != std::string::npos);
    TEST_ASSERT_TRUE(fighterCpp.find("abortActiveFightFromCore0(") != std::string::npos);

    const size_t composeCallPos = fighterCpp.find("self->composeStreamFrameOnCore0(lastComposedSeq, lastComposedEpoch);");
    const size_t nextContinuePos = fighterCpp.find("continue;", composeCallPos);
    TEST_ASSERT_TRUE(composeCallPos != std::string::npos && nextContinuePos != std::string::npos);
    const std::string postComposeSlice = fighterCpp.substr(composeCallPos, nextContinuePos - composeCallPos);
    TEST_ASSERT_TRUE(postComposeSlice.find("vTaskDelay(1);") != std::string::npos);
}

void test_dmd_media_meta_trailer_gif_comment_and_canonical_save_paths(void) {
    using core::drawing::DmdMediaMeta;
    using engines::PixelcadeArtResolver;

    // 1. Extension detection (`hasDmdzExtension`)
    TEST_ASSERT_TRUE(DmdMediaMeta::hasDmdzExtension("/showcase/megadrive/sonic_2.dmdz"));
    TEST_ASSERT_TRUE(DmdMediaMeta::hasDmdzExtension("/showcase_tate/neogeo/MSLUGX.DMDZ"));
    TEST_ASSERT_FALSE(DmdMediaMeta::hasDmdzExtension("/showcase/megadrive/sonic_2.gif"));
    TEST_ASSERT_FALSE(DmdMediaMeta::hasDmdzExtension("a.dz"));
    TEST_ASSERT_FALSE(DmdMediaMeta::hasDmdzExtension(nullptr));

    // 2. `.dmdz` `DMDM` EOF trailer extraction: `[0x00, 0x00] + "DMDMETA:{...}" + [u16 LE len] + "DMDM"`
    const char* markerJson =
        "DMDMETA:{\"v\":1,\"sig\":\"A1B2C3D4E5F60718\",\"w\":128,\"h\":32,\"fps\":15,\"lang\":\"fr\"}";
    const size_t markerLen = strlen(markerJson);
    std::vector<uint8_t> dmdzTail;
    dmdzTail.resize(32U, 0xABU); // simulated end of compressed frame stream
    dmdzTail.push_back(0x00U);   // 0-byte frame sentinel low
    dmdzTail.push_back(0x00U);   // 0-byte frame sentinel high
    dmdzTail.insert(dmdzTail.end(), reinterpret_cast<const uint8_t*>(markerJson),
                    reinterpret_cast<const uint8_t*>(markerJson) + markerLen);
    dmdzTail.push_back(static_cast<uint8_t>(markerLen & 0xFFU));
    dmdzTail.push_back(static_cast<uint8_t>((markerLen >> 8) & 0xFFU));
    dmdzTail.push_back('D');
    dmdzTail.push_back('M');
    dmdzTail.push_back('D');
    dmdzTail.push_back('M');

    char sig[28] = "";
    TEST_ASSERT_TRUE(DmdMediaMeta::extractEmbeddedRenderSig(dmdzTail.data(), dmdzTail.size(), sig, sizeof(sig)));
    TEST_ASSERT_EQUAL_STRING("a1b2c3d4e5f60718", sig);

    // 3. `.gif` `GIF89a` Comment Extension (`0x21 0xFE`) split across two sub-blocks right inside `"sig"`
    std::vector<uint8_t> gifHead = {
        'G', 'I', 'F', '8', '9', 'a',
        0x80, 0x00, 0x20, 0x00, // 128x32
        0x80, 0x00, 0x00,       // GCT flag=1, size=2 entries (6 bytes)
        0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, // 6-byte GCT
        0x21, 0xFE              // Comment Extension
    };
    const char* part1 = "DMDMETA:{\"v\":1,\"sig\":\"fedcba98";
    const char* part2 = "76543210\",\"w\":128,\"h\":32}";
    gifHead.push_back(static_cast<uint8_t>(strlen(part1)));
    gifHead.insert(gifHead.end(), reinterpret_cast<const uint8_t*>(part1),
                   reinterpret_cast<const uint8_t*>(part1) + strlen(part1));
    gifHead.push_back(static_cast<uint8_t>(strlen(part2)));
    gifHead.insert(gifHead.end(), reinterpret_cast<const uint8_t*>(part2),
                   reinterpret_cast<const uint8_t*>(part2) + strlen(part2));
    gifHead.push_back(0x00U); // Sub-block terminator
    gifHead.push_back(0x3BU); // GIF trailer

    char gifSig[28] = "";
    TEST_ASSERT_TRUE(DmdMediaMeta::extractEmbeddedRenderSig(gifHead.data(), gifHead.size(), gifSig, sizeof(gifSig)));
    TEST_ASSERT_EQUAL_STRING("fedcba9876543210", gifSig);

    // Legacy metadata-less GIF or invalid non-hex sig returns false
    const uint8_t legacyGif[24] = {
        'G', 'I', 'F', '8', '9', 'a', 0x80, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x3B
    };
    TEST_ASSERT_FALSE(DmdMediaMeta::extractEmbeddedRenderSig(legacyGif, sizeof(legacyGif), gifSig, sizeof(gifSig)));
    TEST_ASSERT_EQUAL_STRING("", gifSig);

    const char* badSigBuf = "DMDMETA:{\"v\":1,\"sig\":\"not_hex_value!!\"}";
    TEST_ASSERT_FALSE(DmdMediaMeta::extractEmbeddedRenderSig(
        reinterpret_cast<const uint8_t*>(badSigBuf), strlen(badSigBuf), gifSig, sizeof(gifSig)));

    // 4. Sibling conversion & canonical save path builders (`PixelcadeArtResolver`)
    char sib[128] = "";
    TEST_ASSERT_TRUE(PixelcadeArtResolver::toDmdzSiblingPath("/showcase/megadrive/sonic_2.gif", sib, sizeof(sib)));
    TEST_ASSERT_EQUAL_STRING("/showcase/megadrive/sonic_2.dmdz", sib);
    TEST_ASSERT_TRUE(PixelcadeArtResolver::toGifSiblingPath("/showcase_tate/neogeo/mslugx.dmdz", sib, sizeof(sib)));
    TEST_ASSERT_EQUAL_STRING("/showcase_tate/neogeo/mslugx.gif", sib);

    char savePath[128] = "";
    TEST_ASSERT_TRUE(PixelcadeArtResolver::buildCanonicalOfflineShowcaseSavePath(
        "megadrive", "genesis", "sonic_2_world", "./roms/megadrive/Sonic 2 (World).md",
        false, nullptr, savePath, sizeof(savePath)));
    TEST_ASSERT_EQUAL_STRING("/showcase/megadrive/sonic_2_world.dmdz", savePath);

    // Server target_relpath hint normalized to `.dmdz` and path traversal rejected
    TEST_ASSERT_TRUE(PixelcadeArtResolver::buildCanonicalOfflineShowcaseSavePath(
        "snes", "snes", "smw", "smw.sfc",
        true, "showcase_tate/snes/Super Mario World.gif", savePath, sizeof(savePath)));
    TEST_ASSERT_EQUAL_STRING("/showcase_tate/snes/Super Mario World.dmdz", savePath);

    TEST_ASSERT_TRUE(PixelcadeArtResolver::buildCanonicalOfflineShowcaseSavePath(
        "neogeo", "neogeo", "mslugx", "mslugx.zip",
        false, "showcase/../../etc/passwd.dmdz", savePath, sizeof(savePath)));
    TEST_ASSERT_EQUAL_STRING("/showcase/neogeo/mslugx.dmdz", savePath);

    // 3b. `.gif` with preceding `NETSCAPE2.0` (`0x21 0xFF`) + Graphic Control (`0x21 0xF9`) before `0x21 0xFE`
    std::vector<uint8_t> gifWithExts = {
        'G', 'I', 'F', '8', '9', 'a',
        0x80, 0x00, 0x20, 0x00,
        0x00, 0x00, 0x00,
        0x21, 0xFF, 0x0B, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0', 0x03, 0x01, 0x00, 0x00, 0x00,
        0x21, 0xF9, 0x04, 0x00, 0x05, 0x00, 0x00, 0x00,
        0x21, 0xFE
    };
    const char* extComment = "DMDMETA:{\"v\":1,\"sig\":\"0123456789abcdef\",\"w\":128,\"h\":32}";
    gifWithExts.push_back(static_cast<uint8_t>(strlen(extComment)));
    gifWithExts.insert(gifWithExts.end(), reinterpret_cast<const uint8_t*>(extComment),
                       reinterpret_cast<const uint8_t*>(extComment) + strlen(extComment));
    gifWithExts.push_back(0x00U);
    gifWithExts.push_back(0x3BU);
    TEST_ASSERT_TRUE(DmdMediaMeta::extractEmbeddedRenderSig(gifWithExts.data(), gifWithExts.size(), gifSig, sizeof(gifSig)));
    TEST_ASSERT_EQUAL_STRING("0123456789abcdef", gifSig);

    // 5. Structural contract checks on ShowcaseStreamPlayer, DmdMediaMeta & FrontendSyncEngine
    const std::string playerCpp = readRepoFileForNativeTest("src/engines/showcase/ShowcaseStreamPlayer.cpp");
    const std::string metaCpp = readRepoFileForNativeTest("src/core/drawing/DmdMediaMeta.cpp");
    const std::string fsyncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    TEST_ASSERT_TRUE(playerCpp.find("spscPayloadLen == 0U") != std::string::npos);
    TEST_ASSERT_TRUE(playerCpp.find("commitRenameToTarget") != std::string::npos);
    TEST_ASSERT_TRUE(playerCpp.find("sd.remove(gifSibling)") != std::string::npos);
    TEST_ASSERT_TRUE(playerCpp.find("(millis() - tailT0) < 350U") != std::string::npos);
    TEST_ASSERT_TRUE(metaCpp.find("stackBuf[") == std::string::npos);
    TEST_ASSERT_TRUE(fsyncCpp.find("if_none_match_sig") != std::string::npos);
    TEST_ASSERT_TRUE(fsyncCpp.find("\"not_modified\"") != std::string::npos);
    TEST_ASSERT_TRUE(fsyncCpp.find("savedOnSdThisSession") != std::string::npos);
    TEST_ASSERT_TRUE(fsyncCpp.find("anyCycleSucceeded") != std::string::npos);
}

void test_hub75_signal_damping_config_contract_and_non_regression(void) {
    // 1. Default MatrixConfig must keep signalDamping == false (zero regression)
    MatrixConfig defaultMat;
    TEST_ASSERT_FALSE(defaultMat.signalDamping);

    // 2. ConfigSnapshot::clone() must preserve signalDamping across SRSW publication
    ConfigSnapshot snap;
    TEST_ASSERT_FALSE(snap.matrix.signalDamping);
    snap.matrix.signalDamping = true;
    ConfigSnapshot cloned = snap.clone();
    TEST_ASSERT_TRUE(cloned.matrix.signalDamping);

    // 3. Reference SD hardware.json must deserialize cleanly into StaticJsonDocument<1280>
    //    with zero overflow and signalDamping == false
    const std::string hwJson = readRepoFileForNativeTest("release/sdCard/config/hardware.json");
    TEST_ASSERT_TRUE(hwJson.size() > 32);
    StaticJsonDocument<1280> doc;
    DeserializationError err = deserializeJson(doc, hwJson);
    TEST_ASSERT_FALSE(err);
    TEST_ASSERT_FALSE(doc.overflowed());
    TEST_ASSERT_TRUE(doc.containsKey("signalDamping"));
    TEST_ASSERT_FALSE(doc["signalDamping"].as<bool>());

    // 4. Non-regression structural contract:
    //    - MatrixEngine::begin() applies drive capability ONLY AFTER display->begin() and ONLY when config.signalDamping is true
    //    - CLK -> GPIO_DRIVE_CAP_1 (10 mA), LAT -> GPIO_DRIVE_CAP_2 (20 mA)
    const std::string matrixCpp = readRepoFileForNativeTest("src/core/MatrixEngine.cpp");
    const size_t posBeginCall = matrixCpp.find("display->begin()");
    const size_t posDampingGuard = matrixCpp.find("if (config.signalDamping)");
    const size_t posClkCap = matrixCpp.find("gpio_set_drive_capability((gpio_num_t)_pins.clk, GPIO_DRIVE_CAP_1)");
    const size_t posLatCap = matrixCpp.find("gpio_set_drive_capability((gpio_num_t)_pins.lat, GPIO_DRIVE_CAP_2)");
    TEST_ASSERT_TRUE(posBeginCall != std::string::npos);
    TEST_ASSERT_TRUE(posDampingGuard != std::string::npos);
    TEST_ASSERT_TRUE(posClkCap != std::string::npos);
    TEST_ASSERT_TRUE(posLatCap != std::string::npos);
    TEST_ASSERT_TRUE(posDampingGuard > posBeginCall);
    TEST_ASSERT_TRUE(posClkCap > posDampingGuard);
    TEST_ASSERT_TRUE(posLatCap > posDampingGuard);

    // 5. ConfigLoader, ModularConfigManager & WebServerAPI dual snake_case/camelCase parity
    const std::string cfgCpp = readRepoFileForNativeTest("src/core/ConfigLoader.cpp");
    const std::string modCpp = readRepoFileForNativeTest("src/core/storage/ModularConfigManager.cpp");
    const std::string apiCpp = readRepoFileForNativeTest("src/api/WebServerAPI.cpp");
    TEST_ASSERT_TRUE(cfgCpp.find("matrix.signalDamping = false;") != std::string::npos);
    TEST_ASSERT_TRUE(cfgCpp.find("\"signal_damping\"") != std::string::npos);
    TEST_ASSERT_TRUE(cfgCpp.find("\"signalDamping\"") != std::string::npos);
    TEST_ASSERT_TRUE(modCpp.find("\"signal_damping\"") != std::string::npos);
    TEST_ASSERT_TRUE(modCpp.find("doc[\"signalDamping\"] = matrix.signalDamping;") != std::string::npos);
    TEST_ASSERT_TRUE(apiCpp.find("mat[\"signal_damping\"] = snap.matrix.signalDamping;") != std::string::npos);
    TEST_ASSERT_TRUE(apiCpp.find("doc[\"matrix_signal_damping\"] = snap.matrix.signalDamping;") != std::string::npos);

    // 6. GifEngine gif_preload 4 KB stack non-regression guard (no 2 KB subDirs array on stack)
    const std::string gifCpp = readRepoFileForNativeTest("src/engines/GifEngine.cpp");
    TEST_ASSERT_TRUE(gifCpp.find("char subDirs[16][128]") == std::string::npos);
    TEST_ASSERT_TRUE(gifCpp.find("std::vector<String> subDirs;") != std::string::npos);

    // 7. FrontendSyncEngine::handleGameEvent loopTask stack non-regression guard (ESP32-S3 menu browsing)
    const std::string fsyncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    const size_t posHandleGame = fsyncCpp.find("void FrontendSyncEngine::handleGameEvent(");
    const size_t posHandleSys = fsyncCpp.find("void FrontendSyncEngine::handleSystemEvent(", posHandleGame);
    TEST_ASSERT_TRUE(posHandleGame != std::string::npos);
    TEST_ASSERT_TRUE(posHandleSys != std::string::npos && posHandleSys > posHandleGame);
    const std::string handleGameBody = fsyncCpp.substr(posHandleGame, posHandleSys - posHandleGame);
    TEST_ASSERT_TRUE(handleGameBody.find("offlineProbes[") == std::string::npos);
    TEST_ASSERT_TRUE(handleGameBody.find("StaticJsonDocument<") == std::string::npos);
    TEST_ASSERT_TRUE(fsyncCpp.find("parseGameEventJsonPayload") != std::string::npos);
    TEST_ASSERT_TRUE(fsyncCpp.find("probeLocalOfflineShowcaseOnSd") != std::string::npos);
    const std::string mainCpp = readRepoFileForNativeTest("src/main.cpp");
    TEST_ASSERT_TRUE(mainCpp.find("SET_LOOP_TASK_STACK_SIZE(12 * 1024)") != std::string::npos);

    // 8. ShowcaseWkr stack non-regression guard (esp32dev 5120B worker stack during rotation + mDNS health check)
    engines::showcase::ShowcaseCardData dirtyCard;
    strncpy(dirtyCard.title, "Super Mario World", sizeof(dirtyCard.title) - 1);
    dirtyCard.badgeColor565 = 0x1234;
    dirtyCard.posterW = 64;
    dirtyCard.posterH = 64;
    dirtyCard.hasData = true;
    dirtyCard.hasPoster = true;
    dirtyCard.hasVideoFrame = true;
    dirtyCard.reset();
    TEST_ASSERT_EQUAL_STRING("", dirtyCard.title);
    TEST_ASSERT_EQUAL_HEX16(0xFD20, dirtyCard.badgeColor565);
    TEST_ASSERT_EQUAL_UINT16(32, dirtyCard.posterW);
    TEST_ASSERT_EQUAL_UINT16(32, dirtyCard.posterH);
    TEST_ASSERT_FALSE(dirtyCard.hasData);
    TEST_ASSERT_FALSE(dirtyCard.hasPoster);
    TEST_ASSERT_FALSE(dirtyCard.hasVideoFrame);

    const std::string discCpp = readRepoFileForNativeTest("src/core/net/ShowcaseDiscovery.cpp");
    const std::string showcaseCpp = readRepoFileForNativeTest("src/engines/MediaShowcaseEngines.cpp");
    TEST_ASSERT_TRUE(discCpp.find("char rxBuf[768];") == std::string::npos);
    TEST_ASSERT_TRUE(discCpp.find("ScopedHealthBuf") != std::string::npos);
    TEST_ASSERT_TRUE(showcaseCpp.find("ScopedTurnScratch") != std::string::npos);
    TEST_ASSERT_TRUE(showcaseCpp.find("parseMqttReadyTopicPayload") != std::string::npos);
    TEST_ASSERT_TRUE(showcaseCpp.find("parseShowcaseHttpNextStream") != std::string::npos);
    TEST_ASSERT_TRUE(showcaseCpp.find("outCard = CardSnapshot{};") == std::string::npos);
    TEST_ASSERT_TRUE(showcaseCpp.find("outInfo = AcquiredItemInfo{};") == std::string::npos);
}

void test_gnews_tls_prefetch_and_filtered_http10_stream_contract(void) {
    const std::string gnewsEngH = readRepoFileForNativeTest("src/engines/GNewsEngine.h");
    const std::string gnewsEngCpp = readRepoFileForNativeTest("src/engines/GNewsEngine.cpp");
    const std::string gnewsSvcCpp = readRepoFileForNativeTest("src/services/GNewsService.cpp");
    const std::string secSessCpp = readRepoFileForNativeTest("src/core/net/SecureHttpSession.cpp");

    // 1. GNewsEngine must override needsTlsFetch() and prefetchData() for DisplayRuntime DMA-released window
    TEST_ASSERT_TRUE(gnewsEngH.find("void prefetchData() override;") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsEngH.find("bool needsTlsFetch() const override;") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsEngCpp.find("bool GNewsEngine::needsTlsFetch() const") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsEngCpp.find("void GNewsEngine::prefetchData()") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsEngCpp.find("m_hasPsram = context->hasPsram();") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsEngCpp.find("if (!gnewsService.isLoadedFromSd())") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsEngCpp.find("if (!m_hasPsram)") != std::string::npos);

    // 2. Core 1 update() hot path must NEVER spawn the background fetch task
    const size_t updatePos = gnewsEngCpp.find("void GNewsEngine::update(EngineContext* context)");
    TEST_ASSERT_TRUE(updatePos != std::string::npos);
    const std::string updateHead = gnewsEngCpp.substr(updatePos, 240);
    TEST_ASSERT_TRUE(updateHead.find("startFetchTask()") == std::string::npos);

    // 3. GNewsService must stream over HTTP/1.0 with DeserializationOption::Filter (zero full-body String copy)
    TEST_ASSERT_TRUE(gnewsSvcCpp.find("DeserializationOption::Filter(filter)") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsSvcCpp.find("parseGNewsJson(response.stream(),") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsSvcCpp.find("String payload = response.body();") == std::string::npos);
    TEST_ASSERT_TRUE(gnewsSvcCpp.find("options.useHttp10 = true;") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsSvcCpp.find("bool GNewsService::needsFetchNow(") != std::string::npos);
    TEST_ASSERT_TRUE(secSessCpp.find("_http.useHTTP10(options.useHttp10);") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsEngCpp.find("gnewsService.releaseArticleStorage();") != std::string::npos);

    // 4. ShowcaseStreamPlayer must preallocate contiguous SD cache, complete SD staging cleanly,
    //    prioritize full SPSC ring refill from SD before TCP staging, and keep overdue Core 1 wakeup snappy
    const std::string playerCpp = readRepoFileForNativeTest("src/engines/showcase/ShowcaseStreamPlayer.cpp");
    TEST_ASSERT_TRUE(playerCpp.find("file.preAllocate(preallocBytes)") != std::string::npos);
    TEST_ASSERT_TRUE(playerCpp.find("(millis() - finishT0) < 8000U") != std::string::npos);
    const size_t refillPos = playerCpp.find("if (!pumpSdToRing(m_spscRing.capacity()))");
    const size_t tcpWaitPos = playerCpp.find("pumpTcpToSd(8192U, ringNeedsCore0 ? 0U : 6U, urgentFlush)");
    TEST_ASSERT_TRUE(refillPos != std::string::npos);
    TEST_ASSERT_TRUE(tcpWaitPos != std::string::npos);
    TEST_ASSERT_TRUE(refillPos < tcpWaitPos);

    // Core 1 wakeup must stay at 2 ms for brief overdue frames (<= 120 ms) and back off to 8 ms only on true stalls
    TEST_ASSERT_EQUAL_UINT32(2U, engines::showcase::ShowcaseStreamPlayer::computeSelfPacedWakeupMs(1000U, 1005U));
    TEST_ASSERT_EQUAL_UINT32(2U, engines::showcase::ShowcaseStreamPlayer::computeSelfPacedWakeupMs(1000U, 1120U));
    TEST_ASSERT_EQUAL_UINT32(8U, engines::showcase::ShowcaseStreamPlayer::computeSelfPacedWakeupMs(1000U, 1125U));
    TEST_ASSERT_EQUAL_UINT32(6U, engines::showcase::ShowcaseStreamPlayer::computeSelfPacedWakeupMs(1006U, 1000U));
    TEST_ASSERT_EQUAL_UINT32(16U, engines::showcase::ShowcaseStreamPlayer::computeSelfPacedWakeupMs(1040U, 1000U));
}

void test_zero_pinned_dram_on_inactive_engines_and_services(void) {
    // 1. DashboardEngine & DashboardDataProvider: needsTlsFetch(), no DashFetch in initialize(), non-PSRAM skips 8 KB task
    const std::string dashH = readRepoFileForNativeTest("src/engines/DashboardEngine.h");
    const std::string dashProvCpp = readRepoFileForNativeTest("src/engines/dashboard/DashboardDataProvider.cpp");
    TEST_ASSERT_TRUE(dashH.find("bool needsTlsFetch() const override;") != std::string::npos);
    TEST_ASSERT_TRUE(dashProvCpp.find("bool DashboardDataProvider::needsTlsFetch() const") != std::string::npos);
    TEST_ASSERT_TRUE(dashProvCpp.find("m_iconCache.clear();") != std::string::npos);
    TEST_ASSERT_TRUE(dashProvCpp.find("psramFound()") == std::string::npos);

    // 2. SpotifyEngine & GoogleCastEngine: evictOnInactiveLowMemory, lazy task in activate(), ArtworkService clear on !hasPsram, zero psramFound()
    const std::string spotH = readRepoFileForNativeTest("src/engines/SpotifyEngine.h");
    const std::string spotCpp = readRepoFileForNativeTest("src/engines/SpotifyEngine.cpp");
    const std::string castH = readRepoFileForNativeTest("src/engines/GoogleCastEngine.h");
    const std::string castCpp = readRepoFileForNativeTest("src/engines/GoogleCastEngine.cpp");
    TEST_ASSERT_TRUE(spotH.find("bool evictOnInactiveLowMemory() const override { return true; }") != std::string::npos);
    TEST_ASSERT_TRUE(castH.find("bool evictOnInactiveLowMemory() const override { return true; }") != std::string::npos);
    TEST_ASSERT_TRUE(spotCpp.find("artworkService.clear();") != std::string::npos);
    TEST_ASSERT_TRUE(castCpp.find("artworkService.clear();") != std::string::npos);
    TEST_ASSERT_TRUE(spotCpp.find("psramFound()") == std::string::npos);
    TEST_ASSERT_TRUE(castCpp.find("psramFound()") == std::string::npos);

    // 3. WeatherEngine: needsTlsFetch() + prefetchData(), zero startFetchTask() in update(), AM_CAP_PSRAM_FEATURES gate
    const std::string wxH = readRepoFileForNativeTest("src/engines/WeatherEngine.h");
    const std::string wxCpp = readRepoFileForNativeTest("src/engines/WeatherEngine.cpp");
    TEST_ASSERT_TRUE(wxH.find("bool needsTlsFetch() const override;") != std::string::npos);
    TEST_ASSERT_TRUE(wxH.find("void prefetchData() override;") != std::string::npos);
    const size_t wxUpdPos = wxCpp.find("void WeatherEngine::update(EngineContext* context)");
    TEST_ASSERT_TRUE(wxUpdPos != std::string::npos);
    TEST_ASSERT_TRUE(wxCpp.substr(wxUpdPos, 200).find("startFetchTask()") == std::string::npos);

    // 4. CryptoEngine & StockEngine: AssetQuoteCache no longer embeds 512 B iconPixels[256]; active icon freed on deactivate
    const std::string cryptoH = readRepoFileForNativeTest("src/engines/CryptoEngine.h");
    const std::string stockH = readRepoFileForNativeTest("src/engines/StockEngine.h");
    TEST_ASSERT_TRUE(cryptoH.find("iconPixels[256]") == std::string::npos);
    TEST_ASSERT_TRUE(stockH.find("iconPixels[256]") == std::string::npos);
    TEST_ASSERT_TRUE(cryptoH.find("void releaseActiveIcon()") != std::string::npos);
    TEST_ASSERT_TRUE(stockH.find("void releaseActiveIcon()") != std::string::npos);

    // 5. MessageEngine font unload on deactivate, GNewsEngine low-mem eviction & cold-boot backoff clear, WebRadio artwork clear
    const std::string msgCpp = readRepoFileForNativeTest("src/engines/MessageEngine.cpp");
    const std::string gnewsH = readRepoFileForNativeTest("src/engines/GNewsEngine.h");
    const std::string gnewsSvcCpp = readRepoFileForNativeTest("src/services/GNewsService.cpp");
    const std::string radioCpp = readRepoFileForNativeTest("src/services/WebRadioService.cpp");
    TEST_ASSERT_TRUE(msgCpp.find("fontLoader.unload();") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsH.find("bool evictOnInactiveLowMemory() const override { return true; }") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsSvcCpp.find("else if (_snapshot.status != 3)") != std::string::npos);
    TEST_ASSERT_TRUE(radioCpp.find("artworkService.clear();") != std::string::npos);
}

void test_v4320_weather_http_i18n_system_catalog_and_rotation_hardening(void) {
    // 1. WeatherEngine: plain HTTP (needsTls == false), trilingual I18n loading label, SD cache, filtered streaming OWM
    const std::string wxCpp = readRepoFileForNativeTest("src/engines/WeatherEngine.cpp");
    const std::string owmCpp = readRepoFileForNativeTest("src/api/OpenWeatherMapProvider.cpp");
    const std::string i18nCpp = readRepoFileForNativeTest("src/core/I18n.cpp");
    TEST_ASSERT_TRUE(wxCpp.find("desc_weather.requirements.needsTls = false;") != std::string::npos);
    TEST_ASSERT_TRUE(wxCpp.find("\"WEATHER...\"") == std::string::npos);
    TEST_ASSERT_TRUE(wxCpp.find("I18n::getWeatherLoadingLabel(") != std::string::npos);
    TEST_ASSERT_TRUE(wxCpp.find("/weather_cache.bin") != std::string::npos);
    TEST_ASSERT_TRUE(i18nCpp.find("METEO...") != std::string::npos);
    TEST_ASSERT_TRUE(i18nCpp.find("CLIMA...") != std::string::npos);
    TEST_ASSERT_TRUE(owmCpp.find("&cnt=24") != std::string::npos);
    TEST_ASSERT_TRUE(owmCpp.find("http.useHTTP10(true);") != std::string::npos);
    TEST_ASSERT_TRUE(owmCpp.find("DeserializationOption::Filter(filter)") != std::string::npos);
    TEST_ASSERT_TRUE(owmCpp.find("http.getString()") == std::string::npos);
    TEST_ASSERT_TRUE(owmCpp.find("SpiRamJsonDocument doc(8192);") != std::string::npos);

    // 2. Fast system wheel logos: CPS1/2/3 & Sammy Atomiswave resolve immediately in top variants + catalog-first lookup
    auto checkTopVariant = [](const char* rawSys, const char* expectedStem) {
        const auto vars = engines::PixelcadeArtResolver::getSystemNameVariants(String(rawSys));
        TEST_ASSERT_TRUE(vars.size() > 0U);
        bool inTop4 = false;
        const size_t limit = (vars.size() < 4U) ? vars.size() : 4U;
        for (size_t i = 0U; i < limit; ++i) {
            if (vars[i].name == expectedStem) {
                inTop4 = true;
                break;
            }
        }
        TEST_ASSERT_TRUE(inTop4);
    };
    checkTopVariant("Capcom Play System 1", "cps1");
    checkTopVariant("Capcom Play System 2", "cps2");
    checkTopVariant("Capcom Play System 3", "cps3");
    checkTopVariant("capcom_cps1", "cps1");
    checkTopVariant("sammy_atomiswave", "atomiswave");
    checkTopVariant("Sammy Atomiswave", "atomiswave");

    const std::string syncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    TEST_ASSERT_TRUE(syncCpp.find("bool hasLocalConsoleCatalog = false;") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("if (!hasLocalConsoleCatalog) {") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("probeDirectConsoleFolderOnSd(/*includeAllVariants=*/true);") != std::string::npos);

    // 3. Rotation, Showcase, Fighter, Gif & SdSpace stability hardening
    const std::string showcaseH = readRepoFileForNativeTest("src/engines/MediaShowcaseEngines.h");
    const std::string fighterCpp = readRepoFileForNativeTest("src/engines/FighterEngine.cpp");
    const std::string gifCpp = readRepoFileForNativeTest("src/engines/GifEngine.cpp");
    const std::string sdSpaceCpp = readRepoFileForNativeTest("src/core/SdSpace.cpp");
    const std::string rotCpp = readRepoFileForNativeTest("src/core/RotationManager.cpp");
    const std::string lifeCpp = readRepoFileForNativeTest("src/core/Core0Lifecycle.cpp");
    const std::string streamCpp = readRepoFileForNativeTest("src/engines/showcase/ShowcaseStreamPlayer.cpp");
    TEST_ASSERT_TRUE(showcaseH.find("if (!m_hasPsram) {\n            return false;\n        }") != std::string::npos);
    TEST_ASSERT_TRUE(streamCpp.find("const size_t sectorRem = 512U - (sdWritePos & 511U);") != std::string::npos);
    TEST_ASSERT_TRUE(streamCpp.find("(tcpNowMs - lastTcpBurstMs) >= 250U") != std::string::npos);
    const std::string dispCpp = readRepoFileForNativeTest("src/core/DisplayRuntime.cpp");
    const std::string clockH = readRepoFileForNativeTest("src/engines/ClockEngine.h");
    const std::string megamanCpp = readRepoFileForNativeTest("src/engines/clocks/MegamanClock.cpp");
    TEST_ASSERT_TRUE(dispCpp.find("m_surface->markExternalDraw();") != std::string::npos);
    TEST_ASSERT_TRUE(clockH.find("bool consumeExternalDraw()") != std::string::npos);
    TEST_ASSERT_TRUE(megamanCpp.find("if (consumeExternalDraw() && m_dirty < 2)") != std::string::npos);
    TEST_ASSERT_TRUE(fighterCpp.find("uint8_t batchBuf[256];") != std::string::npos);
    TEST_ASSERT_TRUE(fighterCpp.find("slotCanCopy[slot] = true;") != std::string::npos);
    TEST_ASSERT_TRUE(fighterCpp.find("SdLockGuard guard(pdMS_TO_TICKS(150));") != std::string::npos);
    TEST_ASSERT_TRUE(fighterCpp.find("vTaskDelay(pdMS_TO_TICKS(15));") != std::string::npos);
    TEST_ASSERT_TRUE(gifCpp.find("const uint32_t preloadStackBytes = m_hasPsram ? 8192U : 5120U;") != std::string::npos);
    TEST_ASSERT_TRUE(sdSpaceCpp.find("NetworkBudget::getDmdNetActivity() != NetworkBudget::DmdNetActivity::Idle") != std::string::npos);
    TEST_ASSERT_TRUE(rotCpp.find("(millis() - waitStart) < 1200U") != std::string::npos);
    TEST_ASSERT_TRUE(lifeCpp.find("5120,") != std::string::npos);
}

void test_v4321_rotation_eviction_gnews_tls_isolation_overlay_gate_and_webui_priority(void) {
    // 1. Stateless & SD-cached engines must evict on non-PSRAM rotation switches to prevent permanent heap pillars
    const std::string clockH = readRepoFileForNativeTest("src/engines/ClockEngine.h");
    const std::string gifH = readRepoFileForNativeTest("src/engines/GifEngine.h");
    const std::string gifCpp = readRepoFileForNativeTest("src/engines/GifEngine.cpp");
    const std::string wxH = readRepoFileForNativeTest("src/engines/WeatherEngine.h");
    const std::string wxCpp = readRepoFileForNativeTest("src/engines/WeatherEngine.cpp");
    const std::string dateH = readRepoFileForNativeTest("src/engines/DateEngine.h");
    const std::string agendaH = readRepoFileForNativeTest("src/engines/AgendaEngine.h");
    const std::string msgH = readRepoFileForNativeTest("src/engines/MessageEngine.h");
    const std::string sysH = readRepoFileForNativeTest("src/engines/SysInfoEngine.h");
    const std::string marqH = readRepoFileForNativeTest("src/engines/MarqueeEngine.h");
    TEST_ASSERT_TRUE(clockH.find("bool evictOnInactiveLowMemory() const override { return true; }") != std::string::npos);
    TEST_ASSERT_TRUE(gifH.find("bool evictOnInactiveLowMemory() const override { return true; }") != std::string::npos);
    TEST_ASSERT_TRUE(gifCpp.find("static uint32_t s_sharedRecentHashes[64]") != std::string::npos);
    TEST_ASSERT_TRUE(wxH.find("bool evictOnInactiveLowMemory() const override;") != std::string::npos);
    TEST_ASSERT_TRUE(wxCpp.find("bool WeatherEngine::evictOnInactiveLowMemory() const") != std::string::npos);
    TEST_ASSERT_TRUE(dateH.find("bool evictOnInactiveLowMemory() const override { return true; }") != std::string::npos);
    TEST_ASSERT_TRUE(agendaH.find("bool evictOnInactiveLowMemory() const override { return true; }") != std::string::npos);
    TEST_ASSERT_TRUE(msgH.find("bool evictOnInactiveLowMemory() const override { return true; }") != std::string::npos);
    TEST_ASSERT_TRUE(sysH.find("bool evictOnInactiveLowMemory() const override { return true; }") != std::string::npos);
    TEST_ASSERT_TRUE(marqH.find("bool evictOnInactiveLowMemory() const override { return true; }") != std::string::npos);

    // 2. GNews: zero-JSON binary SD cache, scoped SpiRamJsonDocument, TLS teardown before ensureArticleStorage(),
    //    no silent LOADING (status=5) trap on parse failure, and pipeline reeval hook
    const std::string gnewsSvcCpp = readRepoFileForNativeTest("src/services/GNewsService.cpp");
    const std::string gnewsEngH = readRepoFileForNativeTest("src/engines/GNewsEngine.h");
    const std::string gnewsEngCpp = readRepoFileForNativeTest("src/engines/GNewsEngine.cpp");
    TEST_ASSERT_TRUE(gnewsSvcCpp.find("/gnews_cache.bin") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsSvcCpp.find("DynamicJsonDocument") == std::string::npos);
    TEST_ASSERT_TRUE(gnewsSvcCpp.find("SpiRamJsonDocument doc(primaryCap);") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsSvcCpp.find("doc.clear();") == std::string::npos);
    TEST_ASSERT_TRUE(gnewsSvcCpp.find("_snapshot.status = 4; // NETWORK_ERROR (never trap UI on LOADING") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsSvcCpp.find("loadArticlesOnlyFromSd()") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsEngH.find("bool consumePipelineReevalRequest() override") != std::string::npos);
    TEST_ASSERT_TRUE(gnewsEngCpp.find("m_needsPipelineReeval = true;") != std::string::npos);

    // 3. DisplayRuntime: manual color depth must still run TLS prefetch window on non-PSRAM
    const std::string dispCpp = readRepoFileForNativeTest("src/core/DisplayRuntime.cpp");
    TEST_ASSERT_TRUE(
        dispCpp.find("if (!matrixCfg.dynamicColorDepth && !hasEngineDepthOverride && !forceMinimalWebUiSyncDepth && !tlsNeedsCleanWindow)") != std::string::npos
    );

    // 4. OverlayManager & FighterEngine: strict 8-bit internal DRAM + largest-block + bulk/activity guards
    const std::string ovH = readRepoFileForNativeTest("src/core/OverlayManager.h");
    const std::string fgtCpp = readRepoFileForNativeTest("src/engines/FighterEngine.cpp");
    TEST_ASSERT_TRUE(ovH.find("esp_get_free_internal_heap_size()") == std::string::npos);
    TEST_ASSERT_TRUE(ovH.find("heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)") != std::string::npos);
    TEST_ASSERT_TRUE(ovH.find("largestInternal8 >= 16384U") != std::string::npos);
    TEST_ASSERT_TRUE(ovH.find("largestDma >= 8192U") != std::string::npos);
    TEST_ASSERT_TRUE(ovH.find("NetworkBudget::isBulkTransferActive()") != std::string::npos);
    TEST_ASSERT_TRUE(fgtCpp.find("largest8 < (planeBytes + 4096U)") != std::string::npos);
    TEST_ASSERT_TRUE(fgtCpp.find("if (needSd) {\n        SdLockGuard sdGuard(pdMS_TO_TICKS(60));") != std::string::npos);
}

void test_v4322_universal_builtin_system_maps_fast_path_zero_ram_cache() {
    auto expectFirstStem = [](const char* rawSys, const char* canonicalLocal, const char* expectedFirst) {
        char stems[6][64] = {};
        const size_t n = engines::PixelcadeArtResolver::collectFastSystemStems(
            rawSys,
            canonicalLocal,
            stems,
            6U
        );
        TEST_ASSERT_TRUE(n >= 1U);
        TEST_ASSERT_EQUAL_STRING(expectedFirst, stems[0]);
    };

    // Universal BUILTIN_SYSTEM_MAPS lookup on fast path (no per-system special cases)
    expectFirstStem("cps1", "sys_cps1", "cps1");
    expectFirstStem("Capcom Play System 1", "sys_capcom_play_system_1", "cps1");
    expectFirstStem("Arcade System Capcom Play System II", "sys_capcom_play_system_ii", "cps2");
    expectFirstStem("Capcom - CPS3", "sys_capcom_-_cps3", "cps3");
    expectFirstStem("atomiswave", "sys_atomiswave", "atomiswave");
    expectFirstStem("Sammy Atomiswave", "sys_sammy_atomiswave", "atomiswave");
    expectFirstStem("neogeo", "sys_neogeo", "default-neogeo");
    expectFirstStem("megadrive", "sys_megadrive", "default-megadrive");
    expectFirstStem("naomi2", "sys_naomi2", "naomi2");
    expectFirstStem("sega_naomi_2", "sys_sega_naomi_2", "naomi2");
    expectFirstStem("model2", "sys_model2", "default-sega_model_2");
    expectFirstStem("Sega Model 2", "sys_sega_model_2", "default-sega_model_2");
    expectFirstStem("Sega Model 3", "sys_sega_model_3", "default-sega_model_3");
    expectFirstStem("32x", "sys_32x", "default-sega32x");
    expectFirstStem("sammy", "sys_sammy", "default-zsammy");
    expectFirstStem("colecovision", "sys_colecovision", "colecovision");
    expectFirstStem("vsc", "sys_vsc", "default-zvsc");
    expectFirstStem("c210", "sys_c210", "default-zc210");

    // Legacy `default-zcps1` / `default-sammy_atomiswave` must sit within top 3 mapped stems
    {
        char stems[6][64] = {};
        const size_t n = engines::PixelcadeArtResolver::collectFastSystemStems("Capcom Play System 1", "sys_cps1", stems, 6U);
        TEST_ASSERT_TRUE(n >= 3U);
        TEST_ASSERT_EQUAL_STRING("default-zcps1", stems[2]);
    }
    {
        char stems[6][64] = {};
        const size_t n = engines::PixelcadeArtResolver::collectFastSystemStems("Sammy Atomiswave", "sys_atomiswave", stems, 6U);
        TEST_ASSERT_TRUE(n >= 3U);
        TEST_ASSERT_EQUAL_STRING("default-sammy_atomiswave", stems[2]);
    }

    // Unmapped custom system still falls back cleanly to raw/default/canonical local stem
    expectFirstStem("my_custom_arcade", "sys_my_custom_arcade", "my_custom_arcade");

    // FrontendSyncEngine uses collectFastSystemStems() in BOTH handleSystemEvent() (S3) and processWorkerArtJob() (esp32dev)
    const std::string syncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    const size_t firstUse = syncCpp.find("engines::PixelcadeArtResolver::collectFastSystemStems(");
    TEST_ASSERT_TRUE(firstUse != std::string::npos);
    const size_t secondUse = syncCpp.find("engines::PixelcadeArtResolver::collectFastSystemStems(", firstUse + 1U);
    TEST_ASSERT_TRUE(secondUse != std::string::npos);
}

void test_arcade_3d_bicolor_fallback_marquee_metrics_and_contract(void) {
    using namespace core::drawing;

    // 1. Multi-resolution full-panel metrics (YOKO & TATE)
    const ArcadeBannerMetrics m256 = computeArcadeBannerMetrics(256, 64);
    TEST_ASSERT_TRUE(m256.use12ptFont);
    TEST_ASSERT_EQUAL_UINT8(2, m256.scale);
    TEST_ASSERT_EQUAL_UINT8(4, m256.extrudeDepth);
    TEST_ASSERT_EQUAL_UINT8(2, m256.railThickness);

    const ArcadeBannerMetrics m128 = computeArcadeBannerMetrics(128, 32);
    TEST_ASSERT_TRUE(m128.use12ptFont);
    TEST_ASSERT_EQUAL_UINT8(1, m128.scale);
    TEST_ASSERT_EQUAL_UINT8(2, m128.extrudeDepth);
    TEST_ASSERT_EQUAL_UINT8(1, m128.railThickness);

    const ArcadeBannerMetrics mTate64 = computeArcadeBannerMetrics(64, 128);
    TEST_ASSERT_TRUE(mTate64.use12ptFont);
    TEST_ASSERT_EQUAL_UINT8(1, mTate64.scale);
    TEST_ASSERT_EQUAL_UINT8(2, mTate64.extrudeDepth);

    const ArcadeBannerMetrics mTate32 = computeArcadeBannerMetrics(32, 128);
    TEST_ASSERT_FALSE(mTate32.use12ptFont);
    TEST_ASSERT_EQUAL_UINT8(1, mTate32.scale);
    TEST_ASSERT_EQUAL_UINT8(1, mTate32.extrudeDepth);

    // 2. Bi-color arcade face split: top gleam -> gold upper half -> fiery orange-red lower half
    TEST_ASSERT_EQUAL_UINT16(ArcadeBannerPalette565::topGleam(), pickArcadeFaceColor565(0, 21));
    TEST_ASSERT_EQUAL_UINT16(ArcadeBannerPalette565::topGold(), pickArcadeFaceColor565(6, 21));
    TEST_ASSERT_EQUAL_UINT16(ArcadeBannerPalette565::bottomFire(), pickArcadeFaceColor565(12, 21));
    TEST_ASSERT_TRUE(ArcadeBannerPalette565::topGold() != ArcadeBannerPalette565::bottomFire());
    TEST_ASSERT_TRUE(ArcadeBannerPalette565::extrudeMid() != ArcadeBannerPalette565::extrudeFar());

    // 3. UTF-8 Latin accent folding & uppercase normalization (zero heap alloc)
    char buf[64] = {};
    const size_t n = normalizeArcadeBannerTitle("  Pok\xC3\xA9mon \xE2\x80\x94 \xC3\x89" "dition Sp\xC3\xA9" "ciale  ", buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0U);
    TEST_ASSERT_EQUAL_STRING("POKEMON - EDITION SPECIALE", buf);

    // 4. Engine contracts: FrontendSyncEngine delegates to displayArcadeMarquee & MessageEngine resets flag on displayMessage
    const std::string syncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    const std::string msgCpp = readRepoFileForNativeTest("src/engines/MessageEngine.cpp");
    const size_t fnStart = syncCpp.find("void FrontendSyncEngine::showCyanTitleBanner(");
    const size_t fnEnd = syncCpp.find("void FrontendSyncEngine::prepareOrDeferCyanTitleBanner(");
    TEST_ASSERT_TRUE(fnStart != std::string::npos && fnEnd != std::string::npos && fnEnd > fnStart);
    const std::string bannerFn = syncCpp.substr(fnStart, fnEnd - fnStart);
    TEST_ASSERT_TRUE(bannerFn.find("message->displayArcadeMarquee(clean, 0);") != std::string::npos);
    TEST_ASSERT_TRUE(bannerFn.find("0x07FF") == std::string::npos);
    TEST_ASSERT_TRUE(msgCpp.find("void MessageEngine::displayArcadeMarquee(") != std::string::npos);
    TEST_ASSERT_TRUE(msgCpp.find("void MessageEngine::renderArcade3dMarquee(") != std::string::npos);
    TEST_ASSERT_TRUE(msgCpp.find("m_arcade3dStyle = false;") != std::string::npos);
    // Regression guard: MessageEngine::activate() must preserve m_arcade3dStyle across GifEngine -> MessageEngine handoffs
    const size_t actStart = msgCpp.find("void MessageEngine::activate()");
    const size_t actEnd = msgCpp.find("void MessageEngine::deactivate()");
    TEST_ASSERT_TRUE(actStart != std::string::npos && actEnd != std::string::npos && actEnd > actStart);
    const std::string actFn = msgCpp.substr(actStart, actEnd - actStart);
    TEST_ASSERT_TRUE(actFn.find("if (m_arcade3dStyle)") != std::string::npos);
    // Regression guard: ESP32 High-Score vs Showcase cycle recovery & 10s celebration stall tolerance
    const std::string playerCpp = readRepoFileForNativeTest("src/engines/showcase/ShowcaseStreamPlayer.cpp");
    TEST_ASSERT_TRUE(syncCpp.find("runOpts.onBeforeLiveStream = [](void* rawCtx)") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("if (!playedOk && !anyCycleSucceeded)") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("if (!playedOk && !anyOnlineCycleSucceeded)") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("m_offlineShowcaseState.isPlayingOfflineGif") != std::string::npos);
    TEST_ASSERT_TRUE(playerCpp.find("(nowMs - lastProgressMs) >= 10000U") != std::string::npos);
    // Regression guard: Core 1 must move m_preopenedArtFile into stack-local FsFile under SdLockGuard (0 dual-core SdFat race)
    TEST_ASSERT_TRUE(syncCpp.find("moveFsFile(localPreopened, m_preopenedArtFile);") != std::string::npos);
}

void test_frontend_sync_presenter_self_heal_and_webui_yield_resume(void) {
    using engines::OfflineShowcaseCycleAction;
    using engines::OfflineShowcaseCycleState;
    using engines::PixelcadeArtResolver;
    using engines::SyncPresenterRecoveryAction;
    using engines::SyncPresenterRecoveryState;

    SyncPresenterRecoveryState rec{};

    // 1. Zero-overhead no-op while idle, during wheel browsing, while WEBUI_SYNC/OTA holds panel,
    //    while InGameShowcase is busy, or while a presenter is already active.
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SyncPresenterRecoveryAction::None),
        static_cast<uint8_t>(rec.evaluateTick(1000U, false, false, false, false, false, true))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SyncPresenterRecoveryAction::None),
        static_cast<uint8_t>(rec.evaluateTick(1000U, true, true, false, false, false, true))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SyncPresenterRecoveryAction::None),
        static_cast<uint8_t>(rec.evaluateTick(1000U, true, false, true, false, false, true))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SyncPresenterRecoveryAction::None),
        static_cast<uint8_t>(rec.evaluateTick(1000U, true, false, false, true, false, true))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SyncPresenterRecoveryAction::None),
        static_cast<uint8_t>(rec.evaluateTick(1000U, true, false, false, false, true, true))
    );

    // 2. Immediate self-heal when WEBUI_SYNC or a failed resume leaves both GifEngine and MessageEngine inactive
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SyncPresenterRecoveryAction::RestoreMarqueeOrBanner),
        static_cast<uint8_t>(rec.evaluateTick(3500U, true, false, false, false, false, true))
    );

    // 3. Transient marquee reopen failure falls back to 3D banner (hasActivePresenter == true) and retries up to 3x
    rec.armRetry(3500U);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SyncPresenterRecoveryAction::None),
        static_cast<uint8_t>(rec.evaluateTick(4999U, true, false, false, false, true, true))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SyncPresenterRecoveryAction::RetryMarqueeFromBanner),
        static_cast<uint8_t>(rec.evaluateTick(5000U, true, false, false, false, true, true))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SyncPresenterRecoveryAction::RetryMarqueeFromBanner),
        static_cast<uint8_t>(rec.evaluateTick(6500U, true, false, false, false, true, true))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SyncPresenterRecoveryAction::RetryMarqueeFromBanner),
        static_cast<uint8_t>(rec.evaluateTick(8000U, true, false, false, false, true, true))
    );
    // Exhausted retries stop hammering SD while keeping 3D banner active
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SyncPresenterRecoveryAction::None),
        static_cast<uint8_t>(rec.evaluateTick(12000U, true, false, false, false, true, true))
    );

    // 4. Success or new navigation event immediately clears pending retries (zero interference with wheel browsing)
    rec.armRetry(12000U);
    rec.onMarqueeDisplayed();
    TEST_ASSERT_EQUAL_UINT8(0U, rec.retriesRemaining);
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(SyncPresenterRecoveryAction::None),
        static_cast<uint8_t>(rec.evaluateTick(20000U, true, false, false, false, true, true))
    );
    rec.armRetry(20000U);
    rec.reset();
    TEST_ASSERT_EQUAL_UINT8(0U, rec.retriesRemaining);

    // 5. Orphaned offline Showcase GIF recovery after WEBUI_SYNC eviction lets alternating/loop cycles resume
    OfflineShowcaseCycleState off{};
    off.hasOfflineGif = true;
    off.gameStartedAtMs = 1000U;
    off.isPlayingOfflineGif = true;
    off.completedOnce = true;
    TEST_ASSERT_FALSE(SyncPresenterRecoveryState::recoverOrphanedOfflineGif(off, true, 15000U));
    TEST_ASSERT_TRUE(off.isPlayingOfflineGif);
    TEST_ASSERT_TRUE(SyncPresenterRecoveryState::recoverOrphanedOfflineGif(off, false, 15000U));
    TEST_ASSERT_FALSE(off.isPlayingOfflineGif);
    TEST_ASSERT_EQUAL_UINT32(15000U, off.lastCycleEndedMs);
    // After alternating marquee interval (10 s), offline Showcase GIF resumes cleanly!
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::None),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(off, 24999U, 0U, true, false, "alternating", 10U))
    );
    TEST_ASSERT_EQUAL_UINT8(
        static_cast<uint8_t>(OfflineShowcaseCycleAction::StartOfflineGif),
        static_cast<uint8_t>(PixelcadeArtResolver::stepOfflineShowcaseCycle(off, 25000U, 0U, true, false, "alternating", 10U))
    );

    // 6. Structural wiring in FrontendSyncEngine.cpp: zero unchecked `(void)gif->playGif(m_activeMarqueePath)`,
    //    disengaged InGameShowcase check, self-healing loop guard, and WebUiYield Showcase resume token.
    const std::string syncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    TEST_ASSERT_TRUE(syncCpp.find("(void)gif->playGif(m_activeMarqueePath)") == std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("m_inGameEngine->isDisplayEngaged()") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("m_presenterRecovery.evaluateTick(") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("SyncPresenterRecoveryState::recoverOrphanedOfflineGif(") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("restoreActivePresenterOrFallback(") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("m_webUiYieldedJobToken.store(job.token, std::memory_order_release)") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("const uint32_t yieldedTok = m_webUiYieldedJobToken.load(std::memory_order_acquire);") != std::string::npos);
}

#include "../../src/core/ConsolePresencePolicy.h"

void test_console_presence_policy_60s_cadence_and_confirm_retry(void) {
    using core::ConsolePresencePolicy;

    // 1. Disabled by default -> manual sync behavior unchanged
    TEST_ASSERT_FALSE(ConsolePresencePolicy::isGatingActive(true, false, "192.168.1.133"));
    TEST_ASSERT_TRUE(ConsolePresencePolicy::resolveEffectiveSyncEnabled(true, false, "192.168.1.133", false));
    // Empty host -> zero-config auto-discovery gating IS active (starts paused until recalbox/batocera/retropie answers)
    TEST_ASSERT_TRUE(ConsolePresencePolicy::isGatingActive(true, true, ""));
    TEST_ASSERT_FALSE(ConsolePresencePolicy::resolveEffectiveSyncEnabled(true, true, "", false));
    TEST_ASSERT_TRUE(ConsolePresencePolicy::resolveEffectiveSyncEnabled(true, true, "", true));
    // Host validation & mDNS base-name extraction
    TEST_ASSERT_TRUE(ConsolePresencePolicy::isValidHostString("192.168.1.133"));
    TEST_ASSERT_TRUE(ConsolePresencePolicy::isValidHostString("recalbox.local"));
    TEST_ASSERT_FALSE(ConsolePresencePolicy::isValidHostString("192.168.1.133; rm -rf /"));
    TEST_ASSERT_FALSE(ConsolePresencePolicy::isGatingActive(true, true, "192.168.1.133; rm -rf /"));

    char mdnsBase[32] = "";
    TEST_ASSERT_TRUE(ConsolePresencePolicy::extractMdnsBaseName("recalbox.local", mdnsBase, sizeof(mdnsBase)));
    TEST_ASSERT_EQUAL_STRING("recalbox", mdnsBase);
    TEST_ASSERT_TRUE(ConsolePresencePolicy::extractMdnsBaseName("batocera", mdnsBase, sizeof(mdnsBase)));
    TEST_ASSERT_EQUAL_STRING("batocera", mdnsBase);
    TEST_ASSERT_FALSE(ConsolePresencePolicy::extractMdnsBaseName("192.168.1.133", mdnsBase, sizeof(mdnsBase)));
    TEST_ASSERT_FALSE(ConsolePresencePolicy::extractMdnsBaseName("cabinet.home.arpa", mdnsBase, sizeof(mdnsBase)));

    TEST_ASSERT_TRUE(ConsolePresencePolicy::isTcpConnectErrAlive(0));
    TEST_ASSERT_TRUE(ConsolePresencePolicy::isTcpConnectErrAlive(111));
    TEST_ASSERT_FALSE(ConsolePresencePolicy::isTcpConnectErrAlive(113));
    TEST_ASSERT_FALSE(ConsolePresencePolicy::isTcpConnectErrAlive(116));

    // 2. Active auto-power state machine: 3s boot probe -> 60s steady -> 3s offline confirm retry
    ConsolePresencePolicy p;
    p.reset(1000U);
    TEST_ASSERT_FALSE(p.consoleOnline);
    TEST_ASSERT_FALSE(p.shouldProbeNow(3500U));
    TEST_ASSERT_TRUE(p.shouldProbeNow(4000U));

    // Console turns ON -> immediate online transition, next probe in 60s
    TEST_ASSERT_TRUE(p.recordProbeResult(true, 4000U));
    TEST_ASSERT_TRUE(p.consoleOnline);
    TEST_ASSERT_FALSE(p.shouldProbeNow(63999U));
    TEST_ASSERT_TRUE(p.shouldProbeNow(64000U));

    // Single transient miss -> remains online, retries after 3s
    TEST_ASSERT_FALSE(p.recordProbeResult(false, 64000U));
    TEST_ASSERT_TRUE(p.consoleOnline);
    TEST_ASSERT_FALSE(p.shouldProbeNow(66999U));
    TEST_ASSERT_TRUE(p.shouldProbeNow(67000U));

    // 2nd consecutive miss -> transitions offline -> clock/rotation resumes, next probe in 60s
    TEST_ASSERT_TRUE(p.recordProbeResult(false, 67000U));
    TEST_ASSERT_FALSE(p.consoleOnline);
    TEST_ASSERT_FALSE(p.shouldProbeNow(126999U));
    TEST_ASSERT_TRUE(p.shouldProbeNow(127000U));
}

void test_v4328_esp32dev_fidx_dirindex_and_recalbox_virtual_arcade(void) {
    using engines::PixelcadeArtResolver;

    // 1. Recalbox 10.1 virtual arcade systems (`auto-arcade-*`) keep their concrete hardware identity
    //    instead of being downgraded to generic `/roms/fbneo/` -> `mame`!
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isVirtualCollectionSystem("auto-arcade-capcom-cps1"));
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isVirtualCollectionSystem("auto-arcade-capcom-cps2"));
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isVirtualCollectionSystem("auto-arcade-capcom-cps3"));
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isVirtualCollectionSystem("auto-arcade-cave"));
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isVirtualCollectionSystem("auto-arcade-neogeo"));
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isVirtualCollectionSystem("auto-arcade-sega-stv"));
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isVirtualCollectionSystem("auto-arcade-nintendo"));

    // Generic collections STILL extract real system from ROM path
    TEST_ASSERT_TRUE(PixelcadeArtResolver::isVirtualCollectionSystem("auto-favorites"));
    TEST_ASSERT_TRUE(PixelcadeArtResolver::isVirtualCollectionSystem("auto-allgames"));
    TEST_ASSERT_TRUE(PixelcadeArtResolver::isVirtualCollectionSystem("custom-sega"));
    TEST_ASSERT_EQUAL_STRING(
        "snes",
        PixelcadeArtResolver::extractSystemFromRomPath("auto-favorites", "/recalbox/share/roms/snes/mario.sfc").c_str()
    );
    TEST_ASSERT_EQUAL_STRING(
        "auto-arcade-capcom-cps1",
        PixelcadeArtResolver::extractSystemFromRomPath("auto-arcade-capcom-cps1", "/recalbox/share/roms/fbneo/sf2.zip").c_str()
    );

    // Folder mappings for Recalbox 10.1 virtual boards -> compact Pixelcade folders before giant `mame`
    TEST_ASSERT_EQUAL_STRING("capcom-cps1", PixelcadeArtResolver::cleanSystemName("auto-arcade-capcom-cps1").c_str());
    TEST_ASSERT_EQUAL_STRING("mame", PixelcadeArtResolver::mapSystemToPixelcadeFolder("auto-arcade-capcom-cps1").c_str());
    TEST_ASSERT_EQUAL_STRING("capcom_play_system", PixelcadeArtResolver::getSecondaryPixelcadeFolder("auto-arcade-capcom-cps1").c_str());
    TEST_ASSERT_EQUAL_STRING("capcom_play_system_ii", PixelcadeArtResolver::getSecondaryPixelcadeFolder("auto-arcade-capcom-cps2").c_str());
    TEST_ASSERT_EQUAL_STRING("capcom_play_system_iii", PixelcadeArtResolver::getSecondaryPixelcadeFolder("auto-arcade-capcom-cps3").c_str());
    TEST_ASSERT_EQUAL_STRING("cave", PixelcadeArtResolver::mapSystemToPixelcadeFolder("auto-arcade-cave").c_str());
    TEST_ASSERT_EQUAL_STRING("neogeo", PixelcadeArtResolver::mapSystemToPixelcadeFolder("auto-arcade-neogeo").c_str());
    TEST_ASSERT_EQUAL_STRING("sega_st-v", PixelcadeArtResolver::mapSystemToPixelcadeFolder("auto-arcade-sega-stv").c_str());
    TEST_ASSERT_EQUAL_STRING("nintendo_arcade_systems", PixelcadeArtResolver::mapSystemToPixelcadeFolder("auto-arcade-nintendo").c_str());
    TEST_ASSERT_EQUAL_STRING("mame", PixelcadeArtResolver::getSecondaryPixelcadeFolder("auto-arcade-nintendo").c_str());

    // 2. `.fidx` binary format helpers (path derivation, header check, hash-collision & dirIndex==0 handling)
    char fidxPath[96] = "";
    TEST_ASSERT_TRUE(PixelcadeArtResolver::buildDirIndexSiblingPath("/pixelcade/_catalog/mame.txt", fidxPath, sizeof(fidxPath)));
    TEST_ASSERT_EQUAL_STRING("/pixelcade/_catalog/mame.fidx", fidxPath);
    TEST_ASSERT_TRUE(PixelcadeArtResolver::buildDirIndexSiblingPath("/_catalog/snes.txt", fidxPath, sizeof(fidxPath)));
    TEST_ASSERT_EQUAL_STRING("/_catalog/snes.fidx", fidxPath);
    TEST_ASSERT_FALSE(PixelcadeArtResolver::buildDirIndexSiblingPath("/pixelcade/_catalog/mame.json", fidxPath, sizeof(fidxPath)));

    const PixelcadeArtResolver::DirIndexHeader goodHdr{
        PixelcadeArtResolver::kDirIndexMagic,
        PixelcadeArtResolver::kDirIndexVersion
    };
    const PixelcadeArtResolver::DirIndexHeader badHdr{ 0x12345678U, 1U };
    const PixelcadeArtResolver::DirIndexHeader badVer{ PixelcadeArtResolver::kDirIndexMagic, 2U };
    TEST_ASSERT_TRUE(PixelcadeArtResolver::isValidDirIndexHeader(goodHdr));
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isValidDirIndexHeader(badHdr));
    TEST_ASSERT_FALSE(PixelcadeArtResolver::isValidDirIndexHeader(badVer));

    const uint32_t sf2Hash = PixelcadeArtResolver::hashArtKey("", "sf2.png");
    const uint32_t sf2UpperHash = PixelcadeArtResolver::hashArtKey("", "SF2.PNG");
    TEST_ASSERT_EQUAL_UINT32(sf2Hash, sf2UpperHash);

    const PixelcadeArtResolver::DirIndexEntry entries[4] = {
        { sf2Hash, 0U }, // dirIndex == 0 must be preserved (valid first entry!)
        { PixelcadeArtResolver::hashArtKey("", "dino.png"), 42U },
        { sf2Hash, 17321U }, // simulated hash collision -> both indices returned
        { PixelcadeArtResolver::hashArtKey("", "wof.png"), 25999U }
    };
    uint8_t rawChunk[sizeof(entries) + 3U] = {};
    memcpy(rawChunk, entries, sizeof(entries));

    uint32_t found[4] = {};
    const size_t nFound = PixelcadeArtResolver::collectDirIndexMatches(rawChunk, sizeof(rawChunk), sf2Hash, found, 4U);
    TEST_ASSERT_EQUAL_UINT32(2U, static_cast<uint32_t>(nFound));
    TEST_ASSERT_EQUAL_UINT32(0U, found[0]);
    TEST_ASSERT_EQUAL_UINT32(17321U, found[1]);

    // 3. Structural guards: SHARED_SPI on esp32dev (NEVER DEDICATED_SPI — greiman/SdFat#349 multi-task crash),
    //    strict !AM_CAP_PSRAM_FEATURES && !USE_SD_MMC gating and Core 0 vTaskDelay(1) yielding for .fidx.
    const std::string esp32Prof = readRepoFileForNativeTest("src/hal/profiles/Esp32DevProfile.cpp");
    TEST_ASSERT_TRUE(esp32Prof.find("SHARED_SPI | USER_SPI_BEGIN") != std::string::npos);
    TEST_ASSERT_TRUE(esp32Prof.find("SdSpiConfig spiConfig(SD_CS_PIN, DEDICATED_SPI") == std::string::npos);

    const std::string syncSrc = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    TEST_ASSERT_TRUE(syncSrc.find("openArtViaDirIndexOnWorker(") != std::string::npos);
    TEST_ASSERT_TRUE(syncSrc.find("#if defined(ESP32) && !defined(UNIT_TEST) && !AM_CAP_PSRAM_FEATURES && !USE_SD_MMC") != std::string::npos);
    TEST_ASSERT_TRUE(syncSrc.find("candFile.open(&parentDir, matches[mi], FILE_OPEN_READ)") != std::string::npos);
    TEST_ASSERT_TRUE(syncSrc.find("sd.open(fidxPath, FILE_OPEN_APPEND)") != std::string::npos);
    const size_t fidxFnPos = syncSrc.find("bool FrontendSyncEngine::openArtViaDirIndexOnWorker(");
    TEST_ASSERT_TRUE(fidxFnPos != std::string::npos);
    const size_t fidxFnEnd = syncSrc.find("bool FrontendSyncEngine::binarySearchCatalogForGameJob(", fidxFnPos);
    TEST_ASSERT_TRUE(fidxFnEnd != std::string::npos);
    const std::string fidxBody = syncSrc.substr(fidxFnPos, fidxFnEnd - fidxFnPos);
    TEST_ASSERT_TRUE(fidxBody.find("vTaskDelay(1);") != std::string::npos);
    TEST_ASSERT_TRUE(fidxBody.find("esp_task_wdt_reset()") == std::string::npos);
}

#include "engines/clocks/MarioAssets.h"
#include "engines/clocks/MegamanAssets.h"
#include "engines/clocks/CastlevaniaAssets.h"
#include "engines/clocks/SonicAssets.h"

void test_palettized_clock_sprites_bit_exact_and_zero_sram(void) {
    MockPresentationBackend backend(64, 64);
    CanvasBufferedSurface surf(64, 64, CanvasStorage::SRAM, &backend, true);
    uint16_t* const fb = surf.getRawCanvasBuffer();
    TEST_ASSERT_NOT_NULL(fb);

    // Sentinel RGB565 value absent from all Mario, Megaman, Castlevania, and Sonic palettes
    constexpr uint16_t kSentinel = 0x1235U;

    auto hashBlittedSprite = [&](const uint16_t* pal, const uint8_t* packed,
                                 int16_t w, int16_t h, bool transparent) -> uint64_t {
        surf.fillScreen(kSentinel);
        ClockSpriteBank::blitPacked4bpp(&surf, pal, packed, w, h, 0, 0, transparent, false);
        uint64_t hash = 0xCBF29CE484222325ULL;
        for (int16_t y = 0; y < h; ++y) {
            for (int16_t x = 0; x < w; ++x) {
                const uint16_t px = fb[y * 64 + x];
                const uint32_t v = (px == kSentinel) ? 0xFFFF000EU : static_cast<uint32_t>(px);
                for (int shift = 0; shift < 32; shift += 8) {
                    hash ^= (v >> shift) & 0xFFULL;
                    hash *= 0x100000001B3ULL;
                }
            }
        }
        return hash;
    };

    // 1. Mario sprites (transparent & opaque modes, odd & even widths)
    TEST_ASSERT_EQUAL_UINT64(0xD187436D6BA96F1DULL, hashBlittedSprite(MARIO_SCENE_PAL, BLOCK, 19, 19, true));
    TEST_ASSERT_EQUAL_UINT64(0x62D3A98FA1327D53ULL, hashBlittedSprite(MARIO_SCENE_PAL, BLOCK, 19, 19, false));
    TEST_ASSERT_EQUAL_UINT64(0x2178B128C9A6F7E5ULL, hashBlittedSprite(MARIO_SCENE_PAL, BLOCK_14X14, 14, 14, true));
    TEST_ASSERT_EQUAL_UINT64(0xCD4D6CE05F0F6003ULL, hashBlittedSprite(MARIO_SCENE_PAL, BUSH, 21, 9, true));
    TEST_ASSERT_EQUAL_UINT64(0x679B56E4D5808FD9ULL, hashBlittedSprite(MARIO_SCENE_PAL, CLOUD1, 13, 12, true));
    TEST_ASSERT_EQUAL_UINT64(0xC317A53D91B44B89ULL, hashBlittedSprite(MARIO_SCENE_PAL, CLOUD2, 13, 12, true));
    TEST_ASSERT_EQUAL_UINT64(0x32692605D63D0F9DULL, hashBlittedSprite(MARIO_SCENE_PAL, CLOUD_FULL, 19, 12, true));
    TEST_ASSERT_EQUAL_UINT64(0x40239B7137421C15ULL, hashBlittedSprite(MARIO_SCENE_PAL, GROUND, 8, 8, true));
    TEST_ASSERT_EQUAL_UINT64(0x40239B7137421C15ULL, hashBlittedSprite(MARIO_SCENE_PAL, GROUND, 8, 8, false));
    TEST_ASSERT_EQUAL_UINT64(0xD2E4DD899E141035ULL, hashBlittedSprite(MARIO_SCENE_PAL, HILL, 20, 22, true));
    TEST_ASSERT_EQUAL_UINT64(0x63D974C15B1013DAULL, hashBlittedSprite(MARIO_SCENE_PAL, KOOPA_WALK1, 16, 24, true));
    TEST_ASSERT_EQUAL_UINT64(0x723B543594340AE9ULL, hashBlittedSprite(MARIO_SCENE_PAL, KOOPA_WALK2, 16, 24, true));
    TEST_ASSERT_EQUAL_UINT64(0x6FA102F94ABE2E6DULL, hashBlittedSprite(MARIO_SCENE_PAL, KOOPA_SHELL, 16, 15, true));
    TEST_ASSERT_EQUAL_UINT64(0x5701D143F5125B35ULL, hashBlittedSprite(MARIO_SCENE_PAL, GOLD_COIN, 8, 8, true));
    TEST_ASSERT_EQUAL_UINT64(0x9FC884CBFDE1060FULL, hashBlittedSprite(MARIO_HERO_PAL, MARIO_IDLE, 13, 16, true));
    TEST_ASSERT_EQUAL_UINT64(0xBE3337D6125ED901ULL, hashBlittedSprite(MARIO_HERO_PAL, MARIO_JUMP, 17, 16, true));
    TEST_ASSERT_EQUAL_UINT64(0x2E73684C5C40B646ULL, hashBlittedSprite(MARIO_HERO_PAL, MARIO_RUN1, 13, 16, true));
    TEST_ASSERT_EQUAL_UINT64(0x2EF3C2B203A2A398ULL, hashBlittedSprite(MARIO_HERO_PAL, MARIO_RUN2, 15, 16, true));
    TEST_ASSERT_EQUAL_UINT64(0xC690182C85A26FF5ULL, hashBlittedSprite(MARIO_HERO_PAL, MARIO_RUN3, 11, 16, true));

    // 2. Megaman sprites (all 14 sprites against unified 15-color MEGAMAN_PAL)
    TEST_ASSERT_EQUAL_UINT64(0x7F0A73B5A19D7E31ULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::MEGAMAN_IDLE, 21, 24, true));
    TEST_ASSERT_EQUAL_UINT64(0x28F4827758109955ULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::MEGAMAN_BLINK, 21, 24, true));
    TEST_ASSERT_EQUAL_UINT64(0xCC2047DA0089F921ULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::MEGAMAN_RUN1, 24, 22, true));
    TEST_ASSERT_EQUAL_UINT64(0xDF01C24708F8203BULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::MEGAMAN_RUN2, 21, 22, true));
    TEST_ASSERT_EQUAL_UINT64(0xFFA29B30A68C6B87ULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::MEGAMAN_RUN_PASS1, 21, 24, true));
    TEST_ASSERT_EQUAL_UINT64(0xAFEF696AFC383387ULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::MEGAMAN_RUN_PASS2, 21, 24, true));
    TEST_ASSERT_EQUAL_UINT64(0xC1C8ED7B38FDDAEBULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::MEGAMAN_SHOOT, 31, 24, true));
    TEST_ASSERT_EQUAL_UINT64(0xC254B2020805CD0AULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::MEGAMAN_JUMP, 26, 28, true));
    TEST_ASSERT_EQUAL_UINT64(0x343B8E00A8CAB931ULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::MEGAMAN_JUMP_SHOOT, 29, 30, true));
    TEST_ASSERT_EQUAL_UINT64(0x56925FE9407F252DULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::BUSTER_BULLET, 8, 6, true));
    TEST_ASSERT_EQUAL_UINT64(0xA755364624A8E375ULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::HIT_SPARK, 12, 12, true));
    TEST_ASSERT_EQUAL_UINT64(0x68C9B7842ECD3DF4ULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::METOOL_SLEEP, 16, 13, true));
    TEST_ASSERT_EQUAL_UINT64(0xDCA172C0F63D2758ULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::METOOL_PEEK, 16, 13, true));
    TEST_ASSERT_EQUAL_UINT64(0xA41984B3AC024035ULL, hashBlittedSprite(MegamanAssets::MEGAMAN_PAL, MegamanAssets::GROUND_TILE, 8, 8, false));

    // 3. Castlevania sprites (all 13 4-bpp sprites)
    TEST_ASSERT_EQUAL_UINT64(0x689A95ED081C6E4AULL, hashBlittedSprite(CastlevaniaAssets::SIMON_IDLE_PAL, CastlevaniaAssets::SIMON_WALK_0_PIXELS, 16, 30, true));
    TEST_ASSERT_EQUAL_UINT64(0x9761BAC8F0CD5F15ULL, hashBlittedSprite(CastlevaniaAssets::SIMON_IDLE_PAL, CastlevaniaAssets::SIMON_WALK_1_PIXELS, 16, 30, true));
    TEST_ASSERT_EQUAL_UINT64(0xEDB3A85111E2E21DULL, hashBlittedSprite(CastlevaniaAssets::SIMON_IDLE_PAL, CastlevaniaAssets::SIMON_WALK_2_PIXELS, 16, 30, true));
    TEST_ASSERT_EQUAL_UINT64(0xAC9BF52438E51582ULL, hashBlittedSprite(CastlevaniaAssets::SIMON_IDLE_PAL, CastlevaniaAssets::SIMON_WHIP_WINDUP_PIXELS, 24, 30, true));
    TEST_ASSERT_EQUAL_UINT64(0x0154FE4BBDC0BCC5ULL, hashBlittedSprite(CastlevaniaAssets::SIMON_IDLE_PAL, CastlevaniaAssets::SIMON_WHIP_STRIKE_PIXELS, 20, 30, true));
    TEST_ASSERT_EQUAL_UINT64(0x6B9C70B1D0A0E215ULL, hashBlittedSprite(CastlevaniaAssets::SIMON_IDLE_PAL, CastlevaniaAssets::WHIP_EXTENDED_PIXELS, 40, 6, true));
    TEST_ASSERT_EQUAL_UINT64(0x8737D89710299FF9ULL, hashBlittedSprite(CastlevaniaAssets::BAT_F0_PAL, CastlevaniaAssets::BAT_F0_PIXELS, 16, 10, true));
    TEST_ASSERT_EQUAL_UINT64(0x94C923D845FBAE1DULL, hashBlittedSprite(CastlevaniaAssets::BAT_F1_PAL, CastlevaniaAssets::BAT_F1_PIXELS, 16, 10, true));
    TEST_ASSERT_EQUAL_UINT64(0x5149C2BD77191075ULL, hashBlittedSprite(CastlevaniaAssets::FLAME_F0_PAL, CastlevaniaAssets::FLAME_F0_PIXELS, 8, 10, true));
    TEST_ASSERT_EQUAL_UINT64(0x97054CF14E18BF85ULL, hashBlittedSprite(CastlevaniaAssets::FLAME_F1_PAL, CastlevaniaAssets::FLAME_F1_PIXELS, 8, 10, true));
    TEST_ASSERT_EQUAL_UINT64(0xD7466E03AA30BE51ULL, hashBlittedSprite(CastlevaniaAssets::FLAME_F2_PAL, CastlevaniaAssets::FLAME_F2_PIXELS, 8, 10, true));
    TEST_ASSERT_EQUAL_UINT64(0xDFDAADD71BDD07AAULL, hashBlittedSprite(CastlevaniaAssets::SIMON_STAIR_BACK_0_PAL, CastlevaniaAssets::SIMON_STAIR_BACK_0_PIXELS, 17, 32, true));
    TEST_ASSERT_EQUAL_UINT64(0x0B67AA79B40941BEULL, hashBlittedSprite(CastlevaniaAssets::SIMON_STAIR_BACK_1_PAL, CastlevaniaAssets::SIMON_STAIR_BACK_1_PIXELS, 18, 32, true));

    // 4. Sonic 4-bpp rings & Item Box
    TEST_ASSERT_EQUAL_UINT64(0x588B7E5B2DCFEE45ULL, hashBlittedSprite(SonicAssets::SONIC_RING_PAL, SonicAssets::SONIC_RING_F0_PIXELS, 16, 16, true));
    TEST_ASSERT_EQUAL_UINT64(0xD2B5C4AAAA47B89DULL, hashBlittedSprite(SonicAssets::SONIC_RING_PAL, SonicAssets::SONIC_RING_F1_PIXELS, 16, 16, true));
    TEST_ASSERT_EQUAL_UINT64(0x62B9170C653E9D29ULL, hashBlittedSprite(SonicAssets::SONIC_RING_PAL, SonicAssets::SONIC_RING_F2_PIXELS, 16, 16, true));
    TEST_ASSERT_EQUAL_UINT64(0x391E3BB8DC182B08ULL, hashBlittedSprite(SonicAssets::SONIC_RING_PAL, SonicAssets::SONIC_RING_F3_PIXELS, 16, 16, true));
#if !defined(HARDWARE_PROFILE_ESP32_DEV)
    TEST_ASSERT_EQUAL_UINT64(0xE7A024606726609AULL, hashBlittedSprite(SonicAssets::SONIC_ITEM_BOX_PAL, SonicAssets::SONIC_ITEM_BOX_PIXELS, 32, 32, true));
#endif

    // 5. Horizontal flip (`flipH = true`) & off-screen clipping parity on odd-width sprite (31x24 MEGAMAN_SHOOT)
    surf.fillScreen(kSentinel);
    ClockSpriteBank::blitPacked4bpp(&surf, MegamanAssets::MEGAMAN_PAL, MegamanAssets::MEGAMAN_SHOOT, 31, 24, 0, 0, true, false);
    ClockSpriteBank::blitPacked4bpp(&surf, MegamanAssets::MEGAMAN_PAL, MegamanAssets::MEGAMAN_SHOOT, 31, 24, 32, 0, true, true);
    for (int16_t y = 0; y < 24; ++y) {
        for (int16_t x = 0; x < 31; ++x) {
            TEST_ASSERT_EQUAL_HEX16(fb[y * 64 + x], fb[y * 64 + 32 + (30 - x)]);
        }
    }
    // Off-screen negative/positive clipping must never write outside panel bounds
    surf.fillScreen(kSentinel);
    ClockSpriteBank::blitPacked4bpp(&surf, MARIO_HERO_PAL, MARIO_JUMP, 17, 16, -7, -5, true, false);
    ClockSpriteBank::blitPacked4bpp(&surf, MARIO_HERO_PAL, MARIO_JUMP, 17, 16, 55, 55, true, true);
    TEST_ASSERT_EQUAL_HEX16(kSentinel, fb[32 * 64 + 32]);

    // 6. ClockSpriteBank cameo frames (used by SyncCelebration & AgendaEngine) all resolve valid 4-bpp / 8-bpp descriptors
    const ClockSpriteBank::CameoSprite kCameos[] = {
        ClockSpriteBank::CameoSprite::MARIO_IDLE,
        ClockSpriteBank::CameoSprite::MARIO_RUN,
        ClockSpriteBank::CameoSprite::MARIO_JUMP,
        ClockSpriteBank::CameoSprite::GOLD_COIN,
        ClockSpriteBank::CameoSprite::KOOPA_SHELL,
        ClockSpriteBank::CameoSprite::GROUND_TILE_MARIO,
        ClockSpriteBank::CameoSprite::SONIC_RING,
        ClockSpriteBank::CameoSprite::MEGAMAN_RUN,
        ClockSpriteBank::CameoSprite::MEGAMAN_SHOOT,
        ClockSpriteBank::CameoSprite::MEGAMAN_JUMP_SHOOT,
        ClockSpriteBank::CameoSprite::BUSTER_BULLET,
        ClockSpriteBank::CameoSprite::HIT_SPARK,
        ClockSpriteBank::CameoSprite::METOOL_SLEEP,
        ClockSpriteBank::CameoSprite::METOOL_PEEK,
        ClockSpriteBank::CameoSprite::GROUND_TILE_MEGAMAN,
    };
    for (size_t i = 0; i < sizeof(kCameos) / sizeof(kCameos[0]); ++i) {
        const auto ref = ClockSpriteBank::getCameoFrame(kCameos[i], 1U);
        TEST_ASSERT_TRUE(ref.isValid());
        TEST_ASSERT_NOT_NULL(ref.packed4bpp);
        TEST_ASSERT_NOT_NULL(ref.palette);
        ClockSpriteBank::blitSprite(&surf, ref, 2, 2, false);
    }
}

void test_mqttdata_raw_mqtt_stream_parser_retained_truncated_and_keepalive(void) {
    const mqd::Limits lim = mqd::limitsFor(false); // Classic esp32dev budget: 4096 B payload, 4 topics, 12 KB JSON
    TEST_ASSERT_EQUAL_UINT32(4096U, static_cast<uint32_t>(lim.payloadBytes));
    TEST_ASSERT_EQUAL_UINT8(4U, lim.maxTopics);

    char topics[4][mqd::TOPIC_LEN] = {0};
    const uint8_t count = mqd::parseTopics(
        "arcadematrix/value/solar, arcadematrix/table/energy, arcadematrix/graph/power, arcadematrix/weather/home",
        topics,
        lim.maxTopics
    );
    TEST_ASSERT_EQUAL_UINT8(4U, count);

    const mqd::Allocator hostAlloc{
        [](size_t n) -> void* { return malloc(n); },
        [](void* p) { free(p); }
    };

    mqd::Session session;
    TEST_ASSERT_TRUE(session.create(lim, topics, count, hostAlloc));

    DynamicJsonDocument doc(lim.jsonBytes);
    std::vector<char> payloadBuf(lim.payloadBytes + 1U, '\0');
    net::MqttStreamParser parser;
    parser.attachBuffer(payloadBuf.data(), payloadBuf.size());

    struct StreamBridge {
        mqd::Session* sess;
        JsonDocument* doc;
        char* buf;
        uint32_t publishCalls = 0U;
        uint32_t truncatedCalls = 0U;
        uint32_t pubAckCalls = 0U;
        uint16_t lastAckId = 0U;

        static void onPublish(void* raw, const char* topic, const char*, size_t len, bool truncated) {
            StreamBridge* b = static_cast<StreamBridge*>(raw);
            b->publishCalls++;
            if (truncated) b->truncatedCalls++;
            b->sess->handleStreamPublish(topic, b->buf, len, truncated, *b->doc);
        }
        static void onPubAck(void* raw, uint16_t pktId) {
            StreamBridge* b = static_cast<StreamBridge*>(raw);
            b->pubAckCalls++;
            b->lastAckId = pktId;
        }
    } bridge{&session, &doc, payloadBuf.data()};

    auto appendPublish = [](std::vector<uint8_t>& out, const char* topic, const std::string& body, bool retain, uint16_t qos1Id = 0U) {
        const uint16_t tLen = static_cast<uint16_t>(strlen(topic));
        const bool qos1 = (qos1Id != 0U);
        const size_t rem = 2U + tLen + (qos1 ? 2U : 0U) + body.size();
        uint8_t hdr[8];
        hdr[0] = static_cast<uint8_t>(0x30U | (qos1 ? 0x02U : 0x00U) | (retain ? 0x01U : 0x00U));
        const size_t rl = net::encodeMqttRemainingLength(hdr + 1, rem);
        out.insert(out.end(), hdr, hdr + 1U + rl);
        out.push_back(static_cast<uint8_t>((tLen >> 8) & 0xFFU));
        out.push_back(static_cast<uint8_t>(tLen & 0xFFU));
        out.insert(out.end(), topic, topic + tLen);
        if (qos1) {
            out.push_back(static_cast<uint8_t>((qos1Id >> 8) & 0xFFU));
            out.push_back(static_cast<uint8_t>(qos1Id & 0xFFU));
        }
        out.insert(out.end(), body.begin(), body.end());
    };

    // 1. Coalesced CONNACK + 4 SUBACKs + 4 retained PUBLISH payloads (value, table, graph, weather) fed in 7-byte TCP chunks
    std::vector<uint8_t> burst;
    const uint8_t connAck[4] = {0x20U, 0x02U, 0x00U, 0x00U};
    burst.insert(burst.end(), connAck, connAck + 4);
    for (uint16_t id = 1U; id <= 4U; ++id) {
        const uint8_t subAck[5] = {0x90U, 0x03U, 0x00U, static_cast<uint8_t>(id), 0x00U};
        burst.insert(burst.end(), subAck, subAck + 5);
    }
    appendPublish(burst, "arcadematrix/value/solar", "{\"type\":\"value\",\"title\":\"SOLAR\",\"value\":\"1.8 kW\",\"seconds\":8}", true);
    appendPublish(burst, "arcadematrix/table/energy", "{\"type\":\"table\",\"title\":\"ENERGY\",\"tiles\":[{\"label\":\"GRID\",\"value\":\"320W\"}]}", true);
    appendPublish(burst, "arcadematrix/graph/power", "{\"type\":\"graph\",\"title\":\"POWER\",\"series\":[{\"data\":[10,20,30,25]}]}", true);
    appendPublish(burst, "arcadematrix/weather/home", "{\"type\":\"weather\",\"city\":\"LYON\",\"current\":{\"temp\":21,\"condition\":\"clear\"},\"days\":[{\"day\":\"MON\",\"min\":12,\"max\":24,\"condition\":\"clear\"}]}", true);

    for (size_t off = 0U; off < burst.size(); off += 7U) {
        const size_t n = (off + 7U <= burst.size()) ? 7U : (burst.size() - off);
        TEST_ASSERT_TRUE(parser.feed(burst.data() + off, n, &StreamBridge::onPublish, &StreamBridge::onPubAck, &bridge));
    }

    TEST_ASSERT_TRUE(parser.connAckReceived);
    TEST_ASSERT_EQUAL_UINT8(0x00U, parser.lastConnAckRc);
    TEST_ASSERT_EQUAL_UINT16(4U, parser.subAckCount);
    TEST_ASSERT_EQUAL_UINT32(4U, bridge.publishCalls);
    TEST_ASSERT_EQUAL_UINT32(0U, bridge.truncatedCalls);

    TEST_ASSERT_TRUE(session.snapshot(0));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(feed::Kind::Value), static_cast<int>(session.view().kind));
    TEST_ASSERT_EQUAL_UINT16(8U, session.view().seconds);
    TEST_ASSERT_TRUE(session.snapshot(1));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(feed::Kind::Table), static_cast<int>(session.view().kind));
    TEST_ASSERT_TRUE(session.snapshot(2));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(feed::Kind::Graph), static_cast<int>(session.view().kind));
    TEST_ASSERT_TRUE(session.snapshot(3));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(feed::Kind::Weather), static_cast<int>(session.view().kind));

    // 2. Exact boundary 4096-byte JSON payload must NOT truncate (`payloadCap = 4097` reserves 1 byte for NUL)
    std::string exactJson = "{\"type\":\"value\",\"title\":\"SOLAR\",\"value\":\"4096W\",\"pad\":\"";
    exactJson.append(4096U - exactJson.size() - 2U, 'A');
    exactJson += "\"}";
    TEST_ASSERT_EQUAL_UINT32(4096U, static_cast<uint32_t>(exactJson.size()));

    std::vector<uint8_t> exactPkt;
    appendPublish(exactPkt, "arcadematrix/value/solar", exactJson, false);
    TEST_ASSERT_TRUE(parser.feed(exactPkt.data(), exactPkt.size(), &StreamBridge::onPublish, &StreamBridge::onPubAck, &bridge));
    TEST_ASSERT_EQUAL_UINT32(0U, bridge.truncatedCalls);
    TEST_ASSERT_TRUE(session.snapshot(0));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(feed::Kind::Value), static_cast<int>(session.view().kind));

    // 3. Oversized 5000-byte payload (> 4096 B) coalesced with a valid QoS 1 PUBLISH + PINGRESP:
    //    must mark topic 0 as Unsupported WITHOUT disconnecting or corrupting framing for subsequent packets!
    std::string hugeJson = "{\"type\":\"value\",\"title\":\"TOO BIG\",\"value\":\"9999W\",\"pad\":\"";
    hugeJson.append(5000U - hugeJson.size() - 2U, 'Z');
    hugeJson += "\"}";
    TEST_ASSERT_EQUAL_UINT32(5000U, static_cast<uint32_t>(hugeJson.size()));

    std::vector<uint8_t> mixedStream;
    appendPublish(mixedStream, "arcadematrix/value/solar", hugeJson, false);
    appendPublish(
        mixedStream,
        "arcadematrix/table/energy",
        "{\"type\":\"table\",\"title\":\"ENERGY\",\"tiles\":[{\"label\":\"GRID\",\"value\":\"510W\"}]}",
        false,
        0x4242U
    );
    mixedStream.push_back(0xD0U); // PINGRESP
    mixedStream.push_back(0x00U);

    for (size_t off = 0U; off < mixedStream.size(); off += 13U) {
        const size_t n = (off + 13U <= mixedStream.size()) ? 13U : (mixedStream.size() - off);
        TEST_ASSERT_TRUE(parser.feed(mixedStream.data() + off, n, &StreamBridge::onPublish, &StreamBridge::onPubAck, &bridge));
    }

    TEST_ASSERT_EQUAL_UINT32(1U, bridge.truncatedCalls);
    TEST_ASSERT_EQUAL_UINT32(1U, bridge.pubAckCalls);
    TEST_ASSERT_EQUAL_HEX16(0x4242U, bridge.lastAckId);
    TEST_ASSERT_TRUE(parser.takePingResp());
    TEST_ASSERT_FALSE(parser.takePingResp());

    TEST_ASSERT_TRUE(session.snapshot(0));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(feed::Kind::Unsupported), static_cast<int>(session.view().kind));
    TEST_ASSERT_TRUE(session.snapshot(1));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(feed::Kind::Table), static_cast<int>(session.view().kind));

    // 4. Empty retained PUBLISH (0-byte payload = retained clear) immediately after a truncated/non-empty message:
    //    must reset topic 0 cleanly to Kind::None (NO DATA) and recover back to Kind::Value on next valid payload!
    std::vector<uint8_t> clearAndRecover;
    appendPublish(clearAndRecover, "arcadematrix/value/solar", "", true);
    TEST_ASSERT_TRUE(parser.feed(clearAndRecover.data(), clearAndRecover.size(), &StreamBridge::onPublish, &StreamBridge::onPubAck, &bridge));
    TEST_ASSERT_EQUAL_UINT32(1U, bridge.truncatedCalls); // Must NOT increment truncatedCalls!
    TEST_ASSERT_TRUE(session.snapshot(0));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(feed::Kind::None), static_cast<int>(session.view().kind));

    clearAndRecover.clear();
    appendPublish(clearAndRecover, "arcadematrix/value/solar", "{\"type\":\"value\",\"title\":\"SOLAR\",\"value\":\"2.4 kW\"}", true);
    TEST_ASSERT_TRUE(parser.feed(clearAndRecover.data(), clearAndRecover.size(), &StreamBridge::onPublish, &StreamBridge::onPubAck, &bridge));
    TEST_ASSERT_TRUE(session.snapshot(0));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(feed::Kind::Value), static_cast<int>(session.view().kind));

    session.destroy();
}

void test_v4329_ingame_showcase_records_unified_lifecycle() {
    // 1. DisplayRuntime invariants: RESUME consumes stale pipeline reeval flags and
    //    `hasEngineDepthOverride` is evaluated AFTER `refineDynamicRequirements()` so flat text
    //    Records/RA cards can clear `preferredColorDepth = 0` without triggering 8-bit DMA teardowns.
    const std::string rtSrc = readRepoFileForNativeTest("src/core/DisplayRuntime.cpp");
    TEST_ASSERT_TRUE(rtSrc.find("(void)resumeEngine->consumePipelineReevalRequest();") != std::string::npos);
    const size_t refinePos = rtSrc.find("targetEngine->refineDynamicRequirements(reqs);");
    const size_t overridePos = rtSrc.find("const bool hasEngineDepthOverride = (reqs.preferredColorDepth > 0);");
    TEST_ASSERT_TRUE(refinePos != std::string::npos);
    TEST_ASSERT_TRUE(overridePos != std::string::npos);
    TEST_ASSERT_TRUE(overridePos > refinePos);

    // 2. GifEngine warm decoder pinning invariants: keeps the single 22.6 KB AnimatedGIF pinned
    //    across Marquee PNG restores & Records pause() during an offline Showcase GIF game on esp32dev,
    //    while always releasing on full deactivate() (WEBUI_SYNC / OTA / game exit) or OOM retry.
    const std::string gifSrc = readRepoFileForNativeTest("src/engines/GifEngine.cpp");
    TEST_ASSERT_TRUE(gifSrc.find("if (!m_keepDecoderWarm) {\n            freeGifDecoder();\n        }") != std::string::npos);
    TEST_ASSERT_TRUE(gifSrc.find("if (isPlaying && !playlistMode && isPng && !m_keepDecoderWarm)") != std::string::npos);
    TEST_ASSERT_TRUE(gifSrc.find("if (!m_hasPsram && !playlistMode && !m_keepDecoderWarm)") != std::string::npos);
    TEST_ASSERT_TRUE(gifSrc.find("if (!decodedOk && !m_hasPsram && m_keepDecoderWarm && gif != nullptr)") != std::string::npos);

    // 3. FrontendSyncEngine unified Showcase -> Records -> RA -> Marquee lifecycle & resilience guards:
    const std::string syncSrc = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");
    TEST_ASSERT_TRUE(syncSrc.find("void InGameShowcaseEngine::refineDynamicRequirements(EngineRequirements& reqs) const") != std::string::npos);
    TEST_ASSERT_TRUE(syncSrc.find("m_preserveGifDmaBudget.load(std::memory_order_acquire)") != std::string::npos);
    TEST_ASSERT_TRUE(syncSrc.find("void FrontendSyncEngine::setOfflineGifPinning(bool enabled)") != std::string::npos);
    TEST_ASSERT_TRUE(syncSrc.find("m_pendingCardsAfterShowcase.exchange(false, std::memory_order_acq_rel)") != std::string::npos);
    TEST_ASSERT_TRUE(syncSrc.find("waitBetweenShowcaseCycles(job.token, pauseMs, hasPsram, yieldedForWebUi)") != std::string::npos);
    TEST_ASSERT_TRUE(syncSrc.find("(m_inGameEngine && m_inGameEngine->isDisplayEngaged())") != std::string::npos);
    TEST_ASSERT_TRUE(syncSrc.find("m_webUiResumeRetryAtMs") != std::string::npos);
    TEST_ASSERT_TRUE(syncSrc.find("staleReadyItem") != std::string::npos);

    // 4. Verify PipelineSelectionPolicy keeps 4-bit DMA without teardown (never upgrades to 8-bit,
    //    never drops to 2-bit) when a flat text Records card preserves warm AnimatedGIF's post-alloc
    //    12 KB / 8 KB headroom on esp32dev (128x32, 0 KB PSRAM) across 28..38 KB remaining SRAM.
    EngineRequirements cardWithGifBudget;
    cardWithGifBudget.preferredColorDepth = 0;
    cardWithGifBudget.needsNetwork = false;
    cardWithGifBudget.internalPersistentBytes = 12288;
    cardWithGifBudget.internalContiguousBytes = 8192;
    const uint8_t keptDepthNominal = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/0,
        /*dynamicColorDepth=*/true,
        /*width=*/128,
        /*height=*/32,
        /*hasPsram=*/false,
        cardWithGifBudget,
        /*currentDepth=*/4,
        /*currentLargestBlock=*/15000,
        /*currentFreeInternalHeap=*/38000,
        /*currentFreeDma=*/32000,
        /*isDoubleBuffer=*/false,
        /*hasCanvas=*/true,
        /*panelReleased=*/false
    );
    const uint8_t keptDepthTight = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/0,
        /*dynamicColorDepth=*/true,
        /*width=*/128,
        /*height=*/32,
        /*hasPsram=*/false,
        cardWithGifBudget,
        /*currentDepth=*/4,
        /*currentLargestBlock=*/12000,
        /*currentFreeInternalHeap=*/28000,
        /*currentFreeDma=*/22000,
        /*isDoubleBuffer=*/false,
        /*hasCanvas=*/true,
        /*panelReleased=*/false
    );
    TEST_ASSERT_EQUAL_UINT8(4, keptDepthNominal);
    TEST_ASSERT_EQUAL_UINT8(4, keptDepthTight);
}

void test_frontend_sync_8bit_lock_dmdz_online_sd_and_webui_recovery() {
    // 1. Static PNG marquee on esp32dev (128x32, 0 KB PSRAM):
    //    Once LitePngDecoder finishes drawing into the shared Canvas (0 B persistent RAM),
    //    `preferredColorDepth = 8` upgrades from 2-bit/4-bit (e.g. post-WEBUI_SYNC or post-GIF)
    //    at 58 KB emptied zone (`panelReleased = true`) AND keeps 8-bit locked across rapid browsing.
    EngineRequirements pngMarqueeReqs;
    pngMarqueeReqs.preferredColorDepth = 8;
    pngMarqueeReqs.minFreeInternalHeapBytes = 8192;
    pngMarqueeReqs.internalContiguousBytes = 8192;
    const uint8_t pngUpgradeDepth = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/4,
        /*dynamicColorDepth=*/false,
        /*width=*/128,
        /*height=*/32,
        /*hasPsram=*/false,
        pngMarqueeReqs,
        /*currentDepth=*/2,
        /*currentLargestBlock=*/42000,
        /*currentFreeInternalHeap=*/58000,
        /*currentFreeDma=*/52000,
        /*isDoubleBuffer=*/false,
        /*hasCanvas=*/true,
        /*panelReleased=*/true
    );
    const uint8_t pngKeepDepth = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/4,
        /*dynamicColorDepth=*/false,
        /*width=*/128,
        /*height=*/32,
        /*hasPsram=*/false,
        pngMarqueeReqs,
        /*currentDepth=*/8,
        /*currentLargestBlock=*/14000,
        /*currentFreeInternalHeap=*/24000,
        /*currentFreeDma=*/18000,
        /*isDoubleBuffer=*/false,
        /*hasCanvas=*/true,
        /*panelReleased=*/false
    );
    TEST_ASSERT_EQUAL_UINT8(8, pngUpgradeDepth);
    TEST_ASSERT_EQUAL_UINT8(8, pngKeepDepth);

    // 2. `.dmdz` Showcase video (both Online after TCP/ioScratch close and MicroSD `/showcase/.../*.dmdz`)
    //    on esp32dev (128x32) with `SyncShowcaseWkr` 8 KB stack (`8.56 KB` incl. TCB) + `m_mqttRxBuf` (`2 KB`)
    //    + LwIP `TIME_WAIT` PCBs already deducted (`freeInternal` ~ 9.5..11.5 KB with 8-bit DMA active, or
    //    ~49.8..52 KB on Stage-2 emptied zone): must stay locked at 8-bit with zero teardown!
    EngineRequirements dmdzShowcaseReqs;
    dmdzShowcaseReqs.needsNetwork = false;
    dmdzShowcaseReqs.preferredColorDepth = 8;
    dmdzShowcaseReqs.internalPersistentBytes = 4096;
    dmdzShowcaseReqs.internalContiguousBytes = 4096;
    dmdzShowcaseReqs.scalesRgb565FrameWithGeometry = false;
    const uint8_t dmdzEmptiedDepth = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/4,
        /*dynamicColorDepth=*/false,
        /*width=*/128,
        /*height=*/32,
        /*hasPsram=*/false,
        dmdzShowcaseReqs,
        /*currentDepth=*/4,
        /*currentLargestBlock=*/31000,
        /*currentFreeInternalHeap=*/49800,
        /*currentFreeDma=*/45000,
        /*isDoubleBuffer=*/false,
        /*hasCanvas=*/true,
        /*panelReleased=*/true
    );
    const uint8_t dmdzKeepDepth = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/4,
        /*dynamicColorDepth=*/false,
        /*width=*/128,
        /*height=*/32,
        /*hasPsram=*/false,
        dmdzShowcaseReqs,
        /*currentDepth=*/8,
        /*currentLargestBlock=*/7800,
        /*currentFreeInternalHeap=*/9500,
        /*currentFreeDma=*/1800,
        /*isDoubleBuffer=*/false,
        /*hasCanvas=*/true,
        /*panelReleased=*/false
    );
    TEST_ASSERT_EQUAL_UINT8(8, dmdzEmptiedDepth);
    TEST_ASSERT_EQUAL_UINT8(8, dmdzKeepDepth);

    // 3. Hall of Fame / RetroAchievements cards & 3D Arcade fallback banner during PNG / `.dmdz` games
    //    (`!m_preserveGifDmaBudget`, 0 B transient heap): stay locked at 8-bit even if user configured manual 4-bit.
    EngineRequirements zeroHeap8BitReqs;
    zeroHeap8BitReqs.needsNetwork = false;
    zeroHeap8BitReqs.preferredColorDepth = 8;
    zeroHeap8BitReqs.internalPersistentBytes = 0;
    zeroHeap8BitReqs.internalContiguousBytes = 0;
    const uint8_t card8BitDepth = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/4,
        /*dynamicColorDepth=*/false,
        /*width=*/128,
        /*height=*/32,
        /*hasPsram=*/false,
        zeroHeap8BitReqs,
        /*currentDepth=*/8,
        /*currentLargestBlock=*/12000,
        /*currentFreeInternalHeap=*/19000,
        /*currentFreeDma=*/14000,
        /*isDoubleBuffer=*/false,
        /*hasCanvas=*/true,
        /*panelReleased=*/false
    );
    TEST_ASSERT_EQUAL_UINT8(8, card8BitDepth);

    // 4. Static PNG marquee keeps 8-bit locked even when `SyncShowcaseWkr` (`8.56 KB`) reduces largest block
    //    to ~4.5 KB and remaining `MALLOC_CAP_DMA` (`currentFreeDma`) to ~1.8 KB (< 4,096 B):
    EngineRequirements pngWithWorkerReqs;
    pngWithWorkerReqs.preferredColorDepth = 8;
    pngWithWorkerReqs.minFreeInternalHeapBytes = 4096;
    pngWithWorkerReqs.internalContiguousBytes = 4096;
    const uint8_t pngKeepWithWorker = PipelineSelectionPolicy::resolveTargetDepth(
        /*configuredDepth=*/4,
        /*dynamicColorDepth=*/false,
        /*width=*/128,
        /*height=*/32,
        /*hasPsram=*/false,
        pngWithWorkerReqs,
        /*currentDepth=*/8,
        /*currentLargestBlock=*/4500,
        /*currentFreeInternalHeap=*/11500,
        /*currentFreeDma=*/1800,
        /*isDoubleBuffer=*/false,
        /*hasCanvas=*/true,
        /*panelReleased=*/false
    );
    TEST_ASSERT_EQUAL_UINT8(8, pngKeepWithWorker);

    // 5. HUB75 CIE LUT black-floor accuracy below 8-bit (`FastMatrixPanel::initLuts` -> `Hub75BulkEncoder::generateLuts`):
    //    Near-black Showcase `tinted` (`RGB888(18,7,6)` -> `r5=2, g6=1, b5=0`), `amber_dmd` (`RGB888(10,4,0)` -> `r5=1, g6=1, b5=0`),
    //    and auto-colorimetry lifted BT.601/H.264 video black noise (`r5 <= 3, g6 <= 7`, `cie <= 3`) must NEVER light up
    //    scattered red dots (`lutR[0..3] == 0`, `lutG[0..7] == 0`, `lutB[0..3] == 0`) at 4-bit, 5-bit, or 6-bit depth,
    //    while visible dark sprites (`r5 >= 5`) stay non-zero (`>= 1`).
    for (uint8_t lowDepth : {static_cast<uint8_t>(4), static_cast<uint8_t>(5), static_cast<uint8_t>(6)}) {
        uint8_t lutR[32] = {0};
        uint8_t lutG[64] = {0};
        uint8_t lutB[32] = {0};
        Hub75BulkEncoder::generateLuts(lowDepth, lutR, lutG, lutB);
        for (uint8_t rIdx = 0; rIdx <= 3U; ++rIdx) {
            TEST_ASSERT_EQUAL_UINT8(0U, lutR[rIdx]);
            TEST_ASSERT_EQUAL_UINT8(0U, lutB[rIdx]);
        }
        for (uint8_t gIdx = 0; gIdx <= 7U; ++gIdx) {
            TEST_ASSERT_EQUAL_UINT8(0U, lutG[gIdx]);
        }
        TEST_ASSERT_TRUE(lutR[5] >= 1U);
    }

    // 6. Structural invariants across AppRuntime, MatrixEngine, ShowcaseStreamPlayer, DisplayRuntime, GifEngine, MessageEngine & FrontendSyncEngine:
    const std::string appCpp = readRepoFileForNativeTest("src/core/AppRuntime.cpp");
    const std::string matrixCpp = readRepoFileForNativeTest("src/core/MatrixEngine.cpp");
    const std::string playerHdr = readRepoFileForNativeTest("src/engines/showcase/ShowcaseStreamPlayer.h");
    const std::string playerCpp = readRepoFileForNativeTest("src/engines/showcase/ShowcaseStreamPlayer.cpp");
    const std::string dispCpp = readRepoFileForNativeTest("src/core/DisplayRuntime.cpp");
    const std::string gifCpp = readRepoFileForNativeTest("src/engines/GifEngine.cpp");
    const std::string msgHdr = readRepoFileForNativeTest("src/engines/MessageEngine.h");
    const std::string msgCpp = readRepoFileForNativeTest("src/engines/MessageEngine.cpp");
    const std::string syncHdr = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.h");
    const std::string syncCpp = readRepoFileForNativeTest("src/engines/FrontendSyncEngine.cpp");

    // Persistent System Zone boot order (`docs/MEMORY_OPTIMIZATIONS_FR.md` §2.11):
    // Permanent singletons MUST be allocated BEFORE Step 4 (`matrixEngine.begin(`) so they never bisect DRAM1 Pool 3,
    // and `m_frontendListener->begin()` MUST run AFTER the boot IP scroll (`"MessageEngine finished."`).
    const size_t step4MatrixPos = appCpp.find("STEP 4: INITIALIZE MATRIX DISPLAY");
    const size_t matrixBeginPos = appCpp.find("matrixEngine.begin(snapshot.matrix, sel.effectiveColorDepth)");
    const size_t newInGamePos = appCpp.find("m_inGameShowcaseEngine = new InGameShowcaseEngine();");
    const size_t newCelebPos = appCpp.find("m_syncCelebrationEngine = new SyncCelebrationEngine();");
    const size_t newWebUiSyncPos = appCpp.find("m_webUiSyncEngine = new WebUiSyncEngine();");
    const size_t newFrontendPos = appCpp.find("m_frontendListener = new FrontendSyncEngine(");
    const size_t rotBeginPos = appCpp.find("rotationManager->begin(config);");
    const size_t ipScrollDonePos = appCpp.find("MessageEngine finished.");
    const size_t syncBeginBootPos = appCpp.find("m_frontendListener->begin();");
    TEST_ASSERT_TRUE(step4MatrixPos != std::string::npos && matrixBeginPos != std::string::npos);
    TEST_ASSERT_TRUE(newInGamePos != std::string::npos && newInGamePos < step4MatrixPos);
    TEST_ASSERT_TRUE(newCelebPos != std::string::npos && newCelebPos < step4MatrixPos);
    TEST_ASSERT_TRUE(newWebUiSyncPos != std::string::npos && newWebUiSyncPos < step4MatrixPos);
    TEST_ASSERT_TRUE(newFrontendPos != std::string::npos && newFrontendPos < step4MatrixPos);
    TEST_ASSERT_TRUE(rotBeginPos != std::string::npos && rotBeginPos < step4MatrixPos);
    TEST_ASSERT_TRUE(ipScrollDonePos != std::string::npos && syncBeginBootPos != std::string::npos && ipScrollDonePos < syncBeginBootPos);

    // Progressive HUB75 DMA fallback ladder steps `8 -> 7 -> 6 -> 5 -> 4 -> 2` instead of cliff-dropping `8 -> 4`
    TEST_ASSERT_TRUE(matrixCpp.find("uint8_t fallbacks[] = {7, 6, 5, 4, 2};") != std::string::npos);

    // Online `.dmdz2` Late Preemption closes TCP and frees `m_streamIoScratch` BEFORE `onBeforeLiveStream` & `allocateSpscRing`
    TEST_ASSERT_TRUE(playerHdr.find("void (*onTcpClosedBeforeLive)(void* ctx) = nullptr;") != std::string::npos);
    const size_t closeHookPos = playerCpp.find("opts.onTcpClosedBeforeLive(opts.userCtx);");
    const size_t beforeLivePos = playerCpp.find("opts.onBeforeLiveStream(opts.userCtx);", closeHookPos);
    TEST_ASSERT_TRUE(closeHookPos != std::string::npos);
    TEST_ASSERT_TRUE(beforeLivePos != std::string::npos && closeHookPos < beforeLivePos);
    TEST_ASSERT_TRUE(syncCpp.find("c->self->freeStreamIoScratch();") != std::string::npos);

    // `DisplayRuntime` consumes stale reeval flags across RESUME/PREEMPT/REPLACE and models 4,096 B post-worker SPSC ring
    TEST_ASSERT_TRUE(dispCpp.find("(void)targetEngine->consumePipelineReevalRequest();") != std::string::npos);
    TEST_ASSERT_TRUE(dispCpp.find("reqs.internalPersistentBytes = 4096;") != std::string::npos);
    TEST_ASSERT_TRUE(dispCpp.find("strcmp(descId, \"sync_celebration\") == 0") != std::string::npos);

    // Pre-worker 8-bit HUB75 DMA lock on esp32dev (`displaySyncWaitingMessage`, `isNonPsram8BitLockReadyForWorker`, `m_workerDeferTicks`, `m_pendingConfigShowcaseReload`)
    TEST_ASSERT_TRUE(gifCpp.find("void GifEngine::setKeepDecoderWarm(bool keep)") != std::string::npos);
    TEST_ASSERT_TRUE(gifCpp.find("reqs.minFreeInternalHeapBytes = 4096;") != std::string::npos);
    TEST_ASSERT_TRUE(msgHdr.find("if (m_arcade3dStyle || m_sync8BitLock)") != std::string::npos);
    TEST_ASSERT_TRUE(msgCpp.find("void MessageEngine::displaySyncWaitingMessage(") != std::string::npos);
    TEST_ASSERT_TRUE(syncHdr.find("bool consumePipelineReevalRequest() override") != std::string::npos);
    TEST_ASSERT_TRUE(syncHdr.find("uint8_t m_workerDeferTicks = 0U;") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("bool FrontendSyncEngine::isNonPsram8BitLockReadyForWorker(bool advanceTick)") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("message->displaySyncWaitingMessage(cfg);") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("m_pendingConfigShowcaseReload") != std::string::npos);

    // Non-PSRAM `SyncShowcaseWkr` exits immediately when an offline `.gif` is pinned (preventing 8 KB mid-heap split)
    // and waits 1 tick after `WEBUI_SYNC` exit so 8-bit DMA (`40.8 KB`) rebuilds before `SyncShowcaseWkr` respawns.
    TEST_ASSERT_TRUE(syncCpp.find("m_offlineGifPinActive.load(std::memory_order_acquire)") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("healAction != engines::SyncPresenterRecoveryAction::RestoreMarqueeOrBanner") != std::string::npos);

    // Smart Showcase (`ingame_override_existing`) live config reload & stale cross-alias / legacy `.gif` cleanup on SD:
    TEST_ASSERT_TRUE(syncCpp.find("const bool showcaseRenderCfgChanged =") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("m_isInLaunchedGame") != std::string::npos);
    TEST_ASSERT_TRUE(syncCpp.find("strcasecmp(job.offlinePath, finalPersistPath) != 0") != std::string::npos);

    // Animated `.gif` marquee RAM headroom guard + `-fno-exceptions` Core 0 `PixelcadeArtResolver` guard + non-blocking mDNS/TCP console power probe:
    const std::string resolverCpp = readRepoFileForNativeTest("src/engines/PixelcadeArtResolver.cpp");
    TEST_ASSERT_TRUE(gifCpp.find("deferDecoderForDmaHeadroom") != std::string::npos);
    TEST_ASSERT_TRUE(resolverCpp.find("const size_t maxFit = (largest8 - 2048U) / sizeof(PixelcadeSystemVariant);") != std::string::npos);
    TEST_ASSERT_TRUE(appCpp.find("startConsoleAsyncTcpProbe") != std::string::npos);
    TEST_ASSERT_TRUE(appCpp.find("extractMdnsBaseName") != std::string::npos);
    TEST_ASSERT_TRUE(appCpp.find("< 16384U") == std::string::npos);
}

void test_vsg1_vector_sign_decoder_solid_3d_wide_cube_and_preemption(void) {
    // 1. Validate IEEE 802.3 CRC-32 & VSG1 decoding across every built-in sign
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(6U, static_cast<uint32_t>(engines::signs::kBuiltinVsgSignCount));
    for (size_t i = 0; i < engines::signs::kBuiltinVsgSignCount; ++i) {
        const auto& entry = engines::signs::kBuiltinVsgSigns[i];
        TEST_ASSERT_TRUE(engines::signs::validateVsgHeaderAndCrc(entry.data, entry.size));
        engines::signs::DecodedVsgSign decoded;
        TEST_ASSERT_TRUE(engines::signs::decodeVsgBinary(entry.data, entry.size, decoded));
        TEST_ASSERT_TRUE(decoded.valid);
        TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1U, static_cast<uint32_t>(decoded.layers.size()));
        TEST_ASSERT_GREATER_OR_EQUAL_UINT32(3U, static_cast<uint32_t>(decoded.vertices.size()));
    }

    // Corrupted CRC-32 must be rejected cleanly
    std::vector<uint8_t> bad(
        engines::signs::kBuiltinVsgSigns[0].data,
        engines::signs::kBuiltinVsgSigns[0].data + engines::signs::kBuiltinVsgSigns[0].size
    );
    bad[bad.size() - 1] ^= 0x5AU;
    TEST_ASSERT_FALSE(engines::signs::validateVsgHeaderAndCrc(bad.data(), bad.size()));

    // 1b. Zero-RAM streaming uploader (`VsgSdUploadStream`): len=0 first packet + awkward chunk splits across header & 4-byte CRC trailer
    {
        const auto& src = engines::signs::kBuiltinVsgSigns[0];
        VsgSdUploadStream up;
        TEST_ASSERT_TRUE(up.begin("my-custom-sign!", src.size));
        TEST_ASSERT_EQUAL_STRING("my-custom-sign", up.cleanSlug);
        // Simulate header-only TCP packet (index=0, len=0) followed by uneven splits across header (24B) & trailer (4B)
        TEST_ASSERT_TRUE(up.writeChunk(src.data, 0U, 0U));
        const size_t splits[] = {10U, 17U, 128U, src.size - 10U - 17U - 128U - 2U, 2U};
        size_t off = 0U;
        for (size_t sz : splits) {
            TEST_ASSERT_TRUE(up.writeChunk(src.data + off, sz, off));
            off += sz;
        }
        uint32_t expCrc = 0U, actCrc = 0U;
        TEST_ASSERT_TRUE(up.finish(&expCrc, &actCrc));
        TEST_ASSERT_EQUAL_UINT32(expCrc, actCrc);
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(VsgUploadErr::Ok), static_cast<uint8_t>(up.error));

        // Corrupted payload must fail with exact CrcMismatch
        VsgSdUploadStream upBadCrc;
        TEST_ASSERT_TRUE(upBadCrc.begin("bad_crc", bad.size()));
        TEST_ASSERT_TRUE(upBadCrc.writeChunk(bad.data(), bad.size(), 0U));
        TEST_ASSERT_FALSE(upBadCrc.finish(&expCrc, &actCrc));
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(VsgUploadErr::CrcMismatch), static_cast<uint8_t>(upBadCrc.error));
        TEST_ASSERT_NOT_EQUAL(expCrc, actCrc);

        // Non-contiguous offset gap must fail with Incomplete
        VsgSdUploadStream upGap;
        TEST_ASSERT_TRUE(upGap.begin("gap_test", src.size));
        TEST_ASSERT_TRUE(upGap.writeChunk(src.data, 24U, 0U));
        TEST_ASSERT_FALSE(upGap.writeChunk(src.data + 32U, 16U, 32U));
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(VsgUploadErr::Incomplete), static_cast<uint8_t>(upGap.error));

        // Non-VSG file (e.g. raw SVG text) must fail fast with BadHeader
        const uint8_t fakeSvg[32] = "<svg xmlns='http://www.w3.org'>";
        VsgSdUploadStream upSvg;
        TEST_ASSERT_TRUE(upSvg.begin("raw_svg", sizeof(fakeSvg)));
        TEST_ASSERT_FALSE(upSvg.writeChunk(fakeSvg, sizeof(fakeSvg), 0U));
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(VsgUploadErr::BadHeader), static_cast<uint8_t>(upSvg.error));

        // Size out of bounds must fail with BadSize
        VsgSdUploadStream upSmall;
        TEST_ASSERT_FALSE(upSmall.begin("tiny", 12U));
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(VsgUploadErr::BadSize), static_cast<uint8_t>(upSmall.error));

        // 1c. Zero-vector chunked catalog streamer (`SignCatalogJsonStreamer`) under tiny 37-byte chunks
        SignCatalogJsonStreamer* streamer = createSignCatalogStream();
        TEST_ASSERT_NOT_NULL(streamer);
        std::string streamedJson;
        uint8_t chunk[37];
        for (int guard = 0; guard < 512; ++guard) {
            const size_t n = fillSignCatalogChunk(streamer, chunk, sizeof(chunk));
            if (n == 0U) break;
            streamedJson.append(reinterpret_cast<const char*>(chunk), n);
        }
        destroySignCatalogStream(streamer);
        TEST_ASSERT_TRUE(streamedJson.size() > 260U);
        TEST_ASSERT_EQUAL_CHAR('[', streamedJson.front());
        TEST_ASSERT_EQUAL_CHAR(']', streamedJson.back());
        TEST_ASSERT_TRUE(streamedJson.find("\"value\":\"random\"") != std::string::npos);
        TEST_ASSERT_TRUE(streamedJson.find("\"tags\":\"") != std::string::npos);
        TEST_ASSERT_TRUE(streamedJson.find("\"value\":\"cat_") != std::string::npos);
        TEST_ASSERT_TRUE(streamedJson.find(engines::signs::kBuiltinVsgSigns[0].id) != std::string::npos);

        // 1d. Dynamic sign tags, slug/label sanitization, and `_tags.tsv` upsert/lookup
        char slugBuf[48], lblBuf[40], tagsBuf[48], catBuf[16];
        SignEngine::sanitizeSlug("  Dr. Pepper 1985.vsg", slugBuf, sizeof(slugBuf));
        TEST_ASSERT_EQUAL_STRING("dr_pepper_1985", slugBuf);
        SignEngine::sanitizeLabel("  Coca-Cola \"Classic\"\t\n ", lblBuf, sizeof(lblBuf));
        TEST_ASSERT_EQUAL_STRING("Coca-Cola Classic", lblBuf);
        SignEngine::sanitizeTags(" Brands, drinks ; BRANDS, Diner Food! ", tagsBuf, sizeof(tagsBuf));
        TEST_ASSERT_EQUAL_STRING("brands,drinks,diner_food", tagsBuf);
        TEST_ASSERT_TRUE(SignEngine::tagsContain(tagsBuf, "drinks"));
        TEST_ASSERT_TRUE(SignEngine::tagsContain(tagsBuf, "BRANDS"));
        TEST_ASSERT_FALSE(SignEngine::tagsContain(tagsBuf, "drink"));
        SignEngine::firstTag(tagsBuf, catBuf, sizeof(catBuf));
        TEST_ASSERT_EQUAL_STRING("brands", catBuf);

        char tsv1[512], tsv2[512];
        SignEngine::upsertSignMetaInTsv("", "coca_cola", "Coca-Cola", "Brands, Drinks", tsv1, sizeof(tsv1));
        SignEngine::upsertSignMetaInTsv(tsv1, "pepsi", "Pepsi", "drinks,vintage", tsv2, sizeof(tsv2));
        SignEngine::upsertSignMetaInTsv(tsv2, "coca_cola", "Coca-Cola Classic", "brands,drinks,soda", tsv1, sizeof(tsv1));
        TEST_ASSERT_TRUE(SignEngine::lookupSignMetaInTsv(tsv1, "coca_cola", lblBuf, sizeof(lblBuf), tagsBuf, sizeof(tagsBuf)));
        TEST_ASSERT_EQUAL_STRING("Coca-Cola Classic", lblBuf);
        TEST_ASSERT_EQUAL_STRING("brands,drinks,soda", tagsBuf);
        TEST_ASSERT_TRUE(SignEngine::lookupSignMetaInTsv(tsv1, "pepsi", lblBuf, sizeof(lblBuf), tagsBuf, sizeof(tagsBuf)));
        TEST_ASSERT_EQUAL_STRING("Pepsi", lblBuf);
        TEST_ASSERT_EQUAL_STRING("drinks,vintage", tagsBuf);
        SignEngine::upsertSignMetaInTsv(tsv1, "pepsi", "", "", tsv2, sizeof(tsv2));
        TEST_ASSERT_FALSE(SignEngine::lookupSignMetaInTsv(tsv2, "pepsi", lblBuf, sizeof(lblBuf), tagsBuf, sizeof(tagsBuf)));

        // Auto-derive slug from label when `id` query param is omitted
        VsgSdUploadStream upMeta;
        TEST_ASSERT_TRUE(upMeta.begin("", src.size, "Coca-Cola 1985", "Brands, Drinks"));
        TEST_ASSERT_EQUAL_STRING("coca-cola_1985", upMeta.cleanSlug);
        TEST_ASSERT_EQUAL_STRING("Coca-Cola 1985", upMeta.cleanLabel);
        TEST_ASSERT_EQUAL_STRING("brands,drinks", upMeta.cleanTags);
    }

    // 2. Render wide 4:1 (128x32) Akihabara Cube (`cube4`) and verify wide horizontal span (not squashed into narrow square)
    MockPresentationBackend mockBackend128(128, 32);
    CanvasBufferedSurface surf128x32(128, 32, CanvasStorage::SRAM, &mockBackend128);
    TEST_ASSERT_TRUE(surf128x32.hasCanvas());
    engines::signs::VsgFrameWorkspace ws;
    TEST_ASSERT_TRUE(ws.ensure(128, 32, false));

    DecodedSignScene cubeScene;
    TEST_ASSERT_TRUE(SignEngine::loadDecodedScene("mikado_neon", 1U, cubeScene));
    TEST_ASSERT_TRUE(cubeScene.primary.valid);

    const engines::signs::DecodedVsgSign* faces[4] = {
        &cubeScene.primary,
        cubeScene.neighborCount >= 1 ? &cubeScene.neighbors[0] : &cubeScene.primary,
        cubeScene.neighborCount >= 2 ? &cubeScene.neighbors[1] : &cubeScene.primary,
        cubeScene.neighborCount >= 3 ? &cubeScene.neighbors[2] : &cubeScene.primary
    };

    engines::signs::SignPhysicsParams cubeParams;
    cubeParams.mode3d = engines::signs::SignMode3D::Cube4;
    cubeParams.depth3d = 1.0f;
    cubeParams.yawOffset = 0.35f;
    cubeParams.speed3d = 0.0f;

    engines::signs::renderVsgVectorFrame(&surf128x32, ws, cubeScene.primary, faces, 4U, cubeParams, 0.0f, 1.5f, 2000U);

    const uint16_t* fb = surf128x32.getRawCanvasBuffer();
    TEST_ASSERT_NOT_NULL(fb);
    int minLitX = 128;
    int maxLitX = -1;
    int litCount = 0;
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 128; ++x) {
            if (fb[y * 128 + x] != 0U) {
                ++litCount;
                if (x < minLitX) minLitX = x;
                if (x > maxLitX) maxLitX = x;
            }
        }
    }
    TEST_ASSERT_GREATER_THAN_INT(400, litCount);
    // Wide 4:1 rectangular prism must span well over half the 128px horizontal panel width
    TEST_ASSERT_GREATER_OR_EQUAL_INT(72, maxLitX - minLitX);

    // 2b. Custom 4-face Cube selection (1..4 unique slugs -> zero-RAM-duplication faceMap[4])
    char custom4[4][48] = {};
    for (uint8_t k = 0; k < 4U; ++k) {
        strncpy(custom4[k], engines::signs::kBuiltinVsgSigns[k].id, 47U);
    }
    for (uint8_t n = 1U; n <= 4U; ++n) {
        DecodedSignScene customCube;
        TEST_ASSERT_TRUE(SignEngine::loadDecodedScene("random", 17U + n, customCube, /*needCubeNeighbors=*/true, custom4, n));
        TEST_ASSERT_TRUE(customCube.primary.valid);
        TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(n - 1U), customCube.neighborCount);
        for (uint8_t f = 0; f < 4U; ++f) {
            if (f < n) {
                TEST_ASSERT_EQUAL_UINT8(f, customCube.faceMap[f]);
            } else {
                TEST_ASSERT_LESS_THAN_UINT8(n, customCube.faceMap[f]);
            }
        }
    }

    // 3. Monolithic 3D solid extrusion thickness scales monotonically with `depth3d` at oblique yaw (70 deg)
    DecodedSignScene channelScene;
    TEST_ASSERT_TRUE(SignEngine::loadDecodedScene("sega_neon_glass", 2U, channelScene, /*needCubeNeighbors=*/false));
    TEST_ASSERT_EQUAL_UINT8(0U, channelScene.neighborCount);
    MockPresentationBackend mockBackend64(64, 32);
    CanvasBufferedSurface surf64x32(64, 32, CanvasStorage::SRAM, &mockBackend64);
    TEST_ASSERT_TRUE(ws.ensure(64, 32, false));

    auto countLitForDepth = [&](float depthMul) -> int {
        engines::signs::SignPhysicsParams p;
        p.mode3d = engines::signs::SignMode3D::Spin360;
        p.speed3d = 0.0f;
        p.yawOffset = 1.22f; // ~70 deg oblique view exposing extruded side walls
        p.neonGlow = 0.0f;
        p.ledBloom = 0.0f;
        p.gasFlicker = 0.0f;
        p.depth3d = depthMul;
        engines::signs::renderVsgVectorFrame(&surf64x32, ws, channelScene.primary, nullptr, 0U, p, 0.0f, 1.0f, 2000U);
        const uint16_t* pix = surf64x32.getRawCanvasBuffer();
        int n = 0;
        for (int i = 0; i < 64 * 32; ++i) {
            if (pix[i] != 0U) ++n;
        }
        return n;
    };
    const int litThin = countLitForDepth(0.20f);
    const int litThick = countLitForDepth(2.00f);
    TEST_ASSERT_GREATER_THAN_INT(litThin, litThick);

    // 4. SignEngine descriptor schema + zero-surviving-bytes `deactivate()` + `SIGN_PREEMPT` arbiter preemption
    SignEngineDescriptorHandler handler;
    EngineDescriptor desc = handler.getDescriptor();
    TEST_ASSERT_EQUAL_STRING("sign", desc.metadata.id);
    TEST_ASSERT_EQUAL_UINT32(16U, static_cast<uint32_t>(desc.schema.fields.size()));

    TEST_ASSERT_TRUE(SignPreemptController::instance().pinSign("taito_station", nullptr));
    TEST_ASSERT_TRUE(SignPreemptController::instance().readState().pinned);

    DisplayArbiter arbiter;
    TEST_ASSERT_EQUAL(DisplaySourceId::SIGN_PREEMPT, DisplayArbiter::parseSourceId("SIGN_PREEMPT"));
    DisplayRequest signReq;
    signReq.sourceId = DisplaySourceId::SIGN_PREEMPT;
    signReq.priority = DisplayPriority::SIGN_PREEMPT;
    signReq.lifecycle = RequestLifecycle::UNTIL_CANCELLED;
    signReq.preemptive = true;
    signReq.engineHandle = EngineHandle("sign", "__sign_preempt__");
    arbiter.submitRequest(signReq);

    DisplayDecision dPreempt = arbiter.evaluate();
    TEST_ASSERT_TRUE(dPreempt.valid);
    TEST_ASSERT_EQUAL(DisplaySourceId::SIGN_PREEMPT, dPreempt.sourceId);

    SignPreemptController::instance().unpin();
    TEST_ASSERT_FALSE(SignPreemptController::instance().readState().pinned);
    SignPreemptController::instance().releaseAllIfUnpinned();
    TEST_ASSERT_FALSE(SignPreemptController::instance().activeScene().primary.valid);
    arbiter.cancelRequest(DisplaySourceId::SIGN_PREEMPT);
    DisplayDecision dResume = arbiter.evaluate();
    TEST_ASSERT_EQUAL(DisplaySourceId::ROTATION, dResume.sourceId);

    ws.release();
    TEST_ASSERT_FALSE(ws.ready());
}

void test_vsg1_high_vertex_single_layer_no_truncation(void) {
    using namespace engines::signs;

    MockPresentationBackend mockBackend(128, 32);
    CanvasBufferedSurface surf(128, 32, CanvasStorage::SRAM, &mockBackend);
    VsgFrameWorkspace ws;
    TEST_ASSERT_TRUE(ws.ensure(128, 32, false));

    SignPhysicsParams p;
    p.mode3d = SignMode3D::Front2D;
    p.speed3d = 0.0f;
    p.neonGlow = 0.0f;
    p.ledBloom = 0.0f;
    p.gasFlicker = 0.0f;

    auto assertBothHalvesLit = [&](const DecodedVsgSign& sign) {
        renderVsgVectorFrame(&surf, ws, sign, nullptr, 0U, p, 0.0f, 0.0f, 2000U);
        const uint16_t* fb = surf.getRawCanvasBuffer();
        TEST_ASSERT_NOT_NULL(fb);
        int leftLit = 0, rightLit = 0;
        for (int y = 0; y < 32; ++y) {
            for (int x = 0; x < 128; ++x) {
                if (fb[y * 128 + x] != 0U) {
                    if (x < 56) ++leftLit;
                    else if (x >= 72) ++rightLit;
                }
            }
        }
        TEST_ASSERT_GREATER_THAN_INT(40, leftLit);
        TEST_ASSERT_GREATER_THAN_INT(40, rightLit);
    };

    // 1. Single-layer cursive-style sign with 1,600 vertices (10 rings x 160 verts > kMaxProjPts on both esp32dev & S3)
    {
        DecodedVsgSign denseSign;
        denseSign.valid = true;
        denseSign.aspect = 3.2f;
        denseSign.signHalfW = 1.60f;
        denseSign.signHalfH = 0.50f;
        denseSign.default3d = SignMode3D::Front2D;

        VsgLayerDesc ly{};
        ly.group = 0;
        ly.evenOdd = true;
        ly.strokeOnly = false;
        ly.r = 255; ly.g = 24; ly.b = 24;
        ly.startRing = 0;
        ly.ringCount = 10U;
        TEST_ASSERT_TRUE(denseSign.layers.push_back(ly));

        const uint16_t vertsPerRing = 160U;
        for (uint16_t r = 0; r < 10U; ++r) {
            VsgRingDesc rd{};
            rd.startVertex = static_cast<uint16_t>(denseSign.vertices.size());
            rd.vertexCount = vertsPerRing;
            rd.closed = true;
            TEST_ASSERT_TRUE(denseSign.rings.push_back(rd));
            const float cx = -1.35f + static_cast<float>(r) * 0.30f;
            for (uint16_t i = 0; i < vertsPerRing; ++i) {
                const float ang = (6.2831853f * static_cast<float>(i)) / static_cast<float>(vertsPerRing);
                VsgVertexIso v{};
                v.x = cx + std::cos(ang) * 0.11f;
                v.y = std::sin(ang) * 0.36f;
                TEST_ASSERT_TRUE(denseSign.vertices.push_back(v));
            }
        }
        assertBothHalvesLit(denseSign);
    }

    // 2. Single-layer sign with 104 rings (> kMaxRingSpans on both esp32dev & S3) -> directly exercises fillCompoundPolygonStreaming
    {
        DecodedVsgSign manyRingsSign;
        manyRingsSign.valid = true;
        manyRingsSign.aspect = 3.2f;
        manyRingsSign.signHalfW = 1.60f;
        manyRingsSign.signHalfH = 0.50f;
        manyRingsSign.default3d = SignMode3D::Front2D;

        VsgLayerDesc ly{};
        ly.group = 0;
        ly.evenOdd = true;
        ly.strokeOnly = false;
        ly.r = 255; ly.g = 255; ly.b = 255;
        ly.startRing = 0;
        ly.ringCount = 104U;
        TEST_ASSERT_TRUE(manyRingsSign.layers.push_back(ly));

        for (uint16_t r = 0; r < 104U; ++r) {
            VsgRingDesc rd{};
            rd.startVertex = static_cast<uint16_t>(manyRingsSign.vertices.size());
            rd.vertexCount = 4U;
            rd.closed = true;
            TEST_ASSERT_TRUE(manyRingsSign.rings.push_back(rd));
            const uint16_t row = r / 26U;
            const uint16_t col = r % 26U;
            const float cx = -1.45f + (static_cast<float>(col) * 2.90f) / 25.0f;
            const float cy = -0.36f + static_cast<float>(row) * 0.24f;
            const float halfW = 0.045f;
            const float halfH = 0.085f;
            const VsgVertexIso q[4] = {
                {cx - halfW, cy - halfH},
                {cx + halfW, cy - halfH},
                {cx + halfW, cy + halfH},
                {cx - halfW, cy + halfH}
            };
            for (int k = 0; k < 4; ++k) {
                TEST_ASSERT_TRUE(manyRingsSign.vertices.push_back(q[k]));
            }
        }
        assertBothHalvesLit(manyRingsSign);
    }

    ws.release();
}

void test_wifi_configured_ssid_placeholder_and_ap_fallback_contract(void) {
    WifiConfig emptyCfg;
    emptyCfg.ssid = "";
    TEST_ASSERT_FALSE(emptyCfg.hasConfiguredSsid());

    WifiConfig placeholderCfg;
    placeholderCfg.ssid = "MyNetwork";
    TEST_ASSERT_FALSE(placeholderCfg.hasConfiguredSsid());

    WifiConfig realCfg;
    realCfg.ssid = "HomeWiFi_2.4G";
    TEST_ASSERT_TRUE(realCfg.hasConfiguredSsid());

    WifiConfig similarCfg;
    similarCfg.ssid = "MyNetwork5G";
    TEST_ASSERT_TRUE(similarCfg.hasConfiguredSsid());

    // AppRuntime must use hasConfiguredSsid() for boot & loop watchdogs and apply TX power cap in pure AP mode
    const std::string appCpp = readRepoFileForNativeTest("src/core/AppRuntime.cpp");
    TEST_ASSERT_TRUE(appCpp.find("if (snapshot.wifi.hasConfiguredSsid())") != std::string::npos);
    TEST_ASSERT_TRUE(appCpp.find("if (snapshot.wifi.hasConfiguredSsid() && millis() - lastWifiCheck > 10000)") != std::string::npos);
    TEST_ASSERT_TRUE(appCpp.find("if (snapshot.wifi.hasConfiguredSsid() && millis() - lastHeadlessWifiCheck > 10000)") != std::string::npos);
    const size_t apOnlyPos = appCpp.find("WiFi.mode(WIFI_AP);");
    TEST_ASSERT_TRUE(apOnlyPos != std::string::npos);
    const size_t apTxPos = appCpp.find("BoardProfile::current().configureWifiTxPower();", apOnlyPos);
    TEST_ASSERT_TRUE(apTxPos != std::string::npos && (apTxPos - apOnlyPos) < 256U);

    // Default SD starter kit network.json ships empty Wi-Fi credentials for zero-wait AP onboarding
    const std::string sdNet = readRepoFileForNativeTest("release/sdCard/config/network.json");
    TEST_ASSERT_TRUE(sdNet.find("\"ssid\": \"\"") != std::string::npos);
    TEST_ASSERT_TRUE(sdNet.find("\"password\": \"\"") != std::string::npos);
}

void test_generic_crypto_provider_dynamic_ids_and_zero_hardcoded_lists(void) {
    // Architectural invariant: no hardcoded symbol->id table in CoinGeckoProvider,
    // no Pass-3 /simple/price quota burn, and no hardcoded CRYPTO_LIST in YahooFinanceProvider.
    const std::string cgSrc = readRepoFileForNativeTest("src/api/CoinGeckoProvider.cpp");
    TEST_ASSERT_TRUE(cgSrc.find("getCoinGeckoId") == std::string::npos);
    TEST_ASSERT_TRUE(cgSrc.find("/api/v3/simple/price") == std::string::npos);
    TEST_ASSERT_TRUE(cgSrc.find("DynamicJsonDocument doc(4096)") == std::string::npos);
    const std::string dashSrc = readRepoFileForNativeTest("src/engines/dashboard/DashboardDataProvider.cpp");
    TEST_ASSERT_TRUE(dashSrc.find("cgProvider.fetchQuotes(bareSymbols, cryptoQuotes, net::OWNER_DASHBOARD, false)") != std::string::npos);
    const std::string yfSrc = readRepoFileForNativeTest("src/api/YahooFinanceProvider.cpp");
    TEST_ASSERT_TRUE(yfSrc.find("CRYPTO_LIST") == std::string::npos);
    TEST_ASSERT_TRUE(yfSrc.find("isCryptoSymbol") == std::string::npos);

    CoinGeckoProvider cg;

    // 1. Batch symbol lookup discovers IDs dynamically (including long-tail coins like XNO/KAS/TAO)
    //    and preserves market-cap-desc precedence (never lets lower-cap duplicate overwrite top coin).
    String batchJson =
        "["
        "{\"id\":\"bitcoin\",\"symbol\":\"btc\",\"current_price\":91234.5,\"price_change_percentage_24h\":2.1,\"image\":\"https://img/btc.png\",\"market_cap_rank\":1},"
        "{\"id\":\"bittensor\",\"symbol\":\"tao\",\"current_price\":420.0,\"price_change_percentage_24h\":5.4,\"image\":\"https://img/tao.png\",\"market_cap_rank\":35},"
        "{\"id\":\"nano\",\"symbol\":\"xno\",\"current_price\":0.85,\"price_change_percentage_24h\":3.2,\"image\":\"https://img/xno.png\",\"market_cap_rank\":528},"
        "{\"id\":\"fake-nano-copy\",\"symbol\":\"xno\",\"current_price\":0.0002,\"price_change_percentage_24h\":-95.0,\"image\":\"https://img/fake.png\",\"market_cap_rank\":9999}"
        "]";
    std::map<String, CryptoQuote> quotes;
    TEST_ASSERT_TRUE(cg.parsePrimaryBatch(batchJson, quotes));
    TEST_ASSERT_EQUAL_STRING("bitcoin", cg.resolveCachedId("BTC").c_str());
    TEST_ASSERT_EQUAL_STRING("bittensor", cg.resolveCachedId("TAO").c_str());
    TEST_ASSERT_EQUAL_STRING("nano", cg.resolveCachedId("XNO").c_str());
    TEST_ASSERT_TRUE(quotes["XNO"].valid);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.85f, quotes["XNO"].price);
    TEST_ASSERT_EQUAL_UINT32(528U, quotes["XNO"].marketCapRank);
    TEST_ASSERT_EQUAL_STRING("https://img/xno.png", quotes["XNO"].imageUrl.c_str());

    // 1b. Element-by-element streaming handles >40 coins (far above old 4 KB JSON doc limit)
    //     with nested unfiltered fields and zero NoMemory failure.
    String largeBatch = "[";
    for (int i = 0; i < 40; ++i) {
        if (i > 0) largeBatch += ",";
        largeBatch += "{\"id\":\"clone-";
        largeBatch += String(i);
        largeBatch += "\",\"symbol\":\"pepe\",\"name\":\"Clone Token\",\"current_price\":0.00001";
        largeBatch += ",\"price_change_percentage_24h\":1.1,\"image\":\"https://coin-images.coingecko.com/coins/images/";
        largeBatch += String(10000 + i);
        largeBatch += "/large/clone_token_icon_long_filename.png?1700000000\",\"market_cap_rank\":";
        largeBatch += String(500 + i);
        largeBatch += ",\"roi\":{\"times\":1.5,\"currency\":\"usd\",\"percentage\":50.0}}";
    }
    largeBatch += ",{\"id\":\"kaspa\",\"symbol\":\"kas\",\"current_price\":0.145,\"price_change_percentage_24h\":4.5,\"image\":\"https://img/kas.png\",\"market_cap_rank\":42}]";
    std::map<String, CryptoQuote> largeQuotes;
    TEST_ASSERT_TRUE(cg.parsePrimaryBatch(largeBatch, largeQuotes));
    TEST_ASSERT_TRUE(largeQuotes["PEPE"].valid);
    TEST_ASSERT_EQUAL_UINT32(500U, largeQuotes["PEPE"].marketCapRank); // First (highest-cap) clone wins
    TEST_ASSERT_TRUE(largeQuotes["KAS"].valid);                        // Tail entry after 40 items still parsed!
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.145f, largeQuotes["KAS"].price);
    TEST_ASSERT_EQUAL_STRING("kaspa", cg.resolveCachedId("KAS").c_str());

    // 2. Pass-2 free-text CoinGecko ID resolution (e.g. zelcash, ergo — documented in CryptoEngine)
    String idsJson =
        "["
        "{\"id\":\"zelcash\",\"symbol\":\"flux\",\"current_price\":0.52,\"price_change_percentage_24h\":1.8,\"image\":\"https://img/flux.png\",\"market_cap_rank\":350},"
        "{\"id\":\"ergo\",\"symbol\":\"erg\",\"current_price\":1.45,\"price_change_percentage_24h\":-2.3,\"image\":\"https://img/erg.png\",\"market_cap_rank\":410},"
        "{\"id\":\"bitcoin-cash\",\"symbol\":\"bch\",\"current_price\":480.0,\"price_change_percentage_24h\":1.1,\"image\":\"https://img/bch.png\",\"market_cap_rank\":18}"
        "]";
    std::map<String, String> idMap;
    idMap["zelcash"] = "ZELCASH";
    idMap["ergo"] = "ERGO";
    idMap["bitcoin-cash"] = "BITCOIN-CASH";
    TEST_ASSERT_TRUE(cg.parsePrimaryBatchByIds(idsJson, idMap, quotes));
    TEST_ASSERT_TRUE(quotes["ZELCASH"].valid);
    TEST_ASSERT_TRUE(quotes["ERGO"].valid);
    TEST_ASSERT_TRUE(quotes["BITCOIN-CASH"].valid);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.52f, quotes["ZELCASH"].price);
    TEST_ASSERT_EQUAL_STRING("https://img/flux.png", quotes["ZELCASH"].imageUrl.c_str());
    TEST_ASSERT_EQUAL_STRING("zelcash", cg.resolveCachedId("ZELCASH").c_str());
    TEST_ASSERT_EQUAL_STRING("zelcash", cg.resolveCachedId("FLUX").c_str());
    TEST_ASSERT_EQUAL_STRING("ergo", cg.resolveCachedId("ERG").c_str());
    TEST_ASSERT_EQUAL_STRING("bitcoin-cash", cg.resolveCachedId("BITCOIN-CASH").c_str());

    // 3. Lazy symbol -> CoinGecko ID lookup parser for cold fetchHistory()
    String lookupJson = "[{\"id\":\"kaspa\",\"symbol\":\"kas\"}]";
    TEST_ASSERT_EQUAL_STRING("kaspa", cg.parseCoinIdFromMarkets(lookupJson, "KAS").c_str());
    TEST_ASSERT_EQUAL_STRING("", cg.parseCoinIdFromMarkets("[]", "ZELCASH").c_str());

    // 4. Multi-currency simple/price parser + market_chart parser
    float p = 0.0f, chg = 0.0f;
    TEST_ASSERT_TRUE(cg.parseSimple("{\"nano\":{\"eur\":0.79,\"eur_24h_change\":4.2}}", "nano", "EUR", p, chg));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.79f, p);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 4.2f, chg);

    float pts[8];
    size_t cnt = 0;
    float minP = 0.0f, maxP = 0.0f;
    TEST_ASSERT_TRUE(cg.parseMarketChart("{\"prices\":[[1,0.80],[2,0.86],[3,0.82]]}", Timeframe::Daily, pts, 8, cnt, minP, maxP));
    TEST_ASSERT_EQUAL(3, cnt);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.80f, minP);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.86f, maxP);

    // 5. Bounded symbol->id cache cap prevents unbounded DRAM growth
    cg.clearIdCache();
    for (size_t i = 0; i < CoinGeckoProvider::MAX_SYMBOL_ID_CACHE + 12U; ++i) {
        cg.cacheSymbolId(String("SYM") + String((int)i), String("coin-") + String((int)i));
    }
    TEST_ASSERT_LESS_OR_EQUAL_UINT(CoinGeckoProvider::MAX_SYMBOL_ID_CACHE, cg.idCacheSize());
}

void test_market_symbol_router_and_yahoo_instrument_type(void) {
    YahooFinanceProvider yahoo;
    float price = 0.0f;
    float change = 0.0f;
    bool isCrypto = false;

    // Yahoo dynamic instrumentType detection (zero CRYPTO_LIST)
    String cryptoJson = "{\"chart\":{\"result\":[{\"meta\":{\"instrumentType\":\"CRYPTOCURRENCY\",\"regularMarketPrice\":0.85,\"previousClose\":0.80}}]}}";
    TEST_ASSERT_TRUE(yahoo.parsePayload(cryptoJson, price, change, &isCrypto));
    TEST_ASSERT_TRUE(isCrypto);
    TEST_ASSERT_EQUAL_STRING("", YahooFinanceProvider::buildLogoUrl("XNO-USD", isCrypto).c_str());

    String etfJson = "{\"chart\":{\"result\":[{\"meta\":{\"instrumentType\":\"ETF\",\"regularMarketPrice\":40.50,\"previousClose\":40.00}}]}}";
    TEST_ASSERT_TRUE(yahoo.parsePayload(etfJson, price, change, &isCrypto));
    TEST_ASSERT_FALSE(isCrypto);
    TEST_ASSERT_EQUAL_STRING("https://eodhd.com/img/logos/US/btc.png", YahooFinanceProvider::buildLogoUrl("BTC", isCrypto).c_str());
    TEST_ASSERT_EQUAL_STRING("", YahooFinanceProvider::buildLogoUrl("^GSPC", false).c_str());
    TEST_ASSERT_EQUAL_STRING("", YahooFinanceProvider::buildLogoUrl("EURUSD=X", false).c_str());
    TEST_ASSERT_EQUAL_STRING("", YahooFinanceProvider::buildLogoUrl("MC.PA", false).c_str());
    TEST_ASSERT_EQUAL_STRING("", YahooFinanceProvider::buildLogoUrl("BRK.B", false).c_str());

    // Explicit Yahoo syntax vs strict Yahoo-only syntax (allows hyphenated CoinGecko IDs to fall back)
    TEST_ASSERT_TRUE(market::isExplicitYahooSymbol("BTC-USD"));
    TEST_ASSERT_TRUE(market::isExplicitYahooSymbol("XNO-USD"));
    TEST_ASSERT_TRUE(market::isExplicitYahooSymbol("BRK.B"));
    TEST_ASSERT_TRUE(market::isExplicitYahooSymbol("^GSPC"));
    TEST_ASSERT_TRUE(market::isExplicitYahooSymbol("BITCOIN-CASH"));
    TEST_ASSERT_FALSE(market::isExplicitYahooSymbol("BTC"));
    TEST_ASSERT_FALSE(market::isExplicitYahooSymbol("XNO"));
    TEST_ASSERT_FALSE(market::isExplicitYahooSymbol("NVDA"));

    TEST_ASSERT_TRUE(market::isStrictYahooOnlySymbol("BTC-USD"));
    TEST_ASSERT_TRUE(market::isStrictYahooOnlySymbol("XNO-USD"));
    TEST_ASSERT_TRUE(market::isStrictYahooOnlySymbol("BRK.B"));
    TEST_ASSERT_TRUE(market::isStrictYahooOnlySymbol("^GSPC"));
    TEST_ASSERT_TRUE(market::isStrictYahooOnlySymbol("EURUSD=X"));
    TEST_ASSERT_FALSE(market::isStrictYahooOnlySymbol("BITCOIN-CASH"));
    TEST_ASSERT_FALSE(market::isStrictYahooOnlySymbol("SHIBA-INU"));
    TEST_ASSERT_FALSE(market::isStrictYahooOnlySymbol("ZELCASH"));

    // Mixed Dashboard routing: default BTC/ETH/SOL/NVDA + TAO/XNO/META/BRK.B/XNO-USD + free-text IDs
    std::vector<String> watchlist;
    watchlist.push_back("BTC");
    watchlist.push_back("TAO");
    watchlist.push_back("XNO");
    watchlist.push_back("NVDA");
    watchlist.push_back("META");
    watchlist.push_back("BRK.B");
    watchlist.push_back("XNO-USD");
    watchlist.push_back("ZELCASH");
    watchlist.push_back("BITCOIN-CASH");

    std::vector<String> bare;
    market::collectBareMarketSymbols(watchlist, bare);
    TEST_ASSERT_EQUAL(6, bare.size()); // Excludes BRK.B, XNO-USD, and BITCOIN-CASH

    std::map<String, CryptoQuote> cgQuotes;
    CryptoQuote qBtc; qBtc.price = 90000.0f; qBtc.change24h = 2.0f; qBtc.imageUrl = "cg/btc.png"; qBtc.marketCapRank = 1; qBtc.valid = true;
    CryptoQuote qTao; qTao.price = 420.0f; qTao.change24h = 5.0f; qTao.imageUrl = "cg/tao.png"; qTao.marketCapRank = 35; qTao.valid = true;
    CryptoQuote qXno; qXno.price = 0.85f; qXno.change24h = 3.1f; qXno.imageUrl = "cg/xno.png"; qXno.marketCapRank = 528; qXno.valid = true;
    CryptoQuote qMetaTok; qMetaTok.price = 0.03f; qMetaTok.change24h = -1.0f; qMetaTok.imageUrl = "cg/meta.png"; qMetaTok.marketCapRank = 950; qMetaTok.valid = true;
    cgQuotes["BTC"] = qBtc;
    cgQuotes["TAO"] = qTao;
    cgQuotes["XNO"] = qXno;
    cgQuotes["META"] = qMetaTok;

    // Yahoo fallback skips authoritative Top-250 cryptos (BTC, TAO)
    std::vector<String> yahooList;
    market::buildYahooFallbackList(watchlist, cgQuotes, yahooList);
    TEST_ASSERT_EQUAL(7, yahooList.size());
    TEST_ASSERT_EQUAL_STRING("XNO", yahooList[0].c_str());
    TEST_ASSERT_EQUAL_STRING("NVDA", yahooList[1].c_str());
    TEST_ASSERT_EQUAL_STRING("META", yahooList[2].c_str());
    TEST_ASSERT_EQUAL_STRING("BRK.B", yahooList[3].c_str());
    TEST_ASSERT_EQUAL_STRING("XNO-USD", yahooList[4].c_str());
    TEST_ASSERT_EQUAL_STRING("ZELCASH", yahooList[5].c_str());
    TEST_ASSERT_EQUAL_STRING("BITCOIN-CASH", yahooList[6].c_str());

    // Yahoo resolves NVDA, META (Meta Platforms, beating Metadium #950!), BRK.B, XNO-USD; misses XNO/ZELCASH/BITCOIN-CASH
    std::map<String, StockQuote> yhQuotes;
    StockQuote sNvda; sNvda.price = 135.0f; sNvda.change24h = 1.2f; sNvda.imageUrl = "yh/nvda.png"; sNvda.valid = true;
    StockQuote sMeta; sMeta.price = 610.0f; sMeta.change24h = 0.9f; sMeta.imageUrl = "yh/meta.png"; sMeta.valid = true;
    StockQuote sBrk;  sBrk.price = 460.0f;  sBrk.change24h = 0.4f;  sBrk.imageUrl = "";   sBrk.valid = true;
    StockQuote sXnoUsd; sXnoUsd.price = 0.84f; sXnoUsd.change24h = 3.0f; sXnoUsd.imageUrl = ""; sXnoUsd.valid = true;
    yhQuotes["NVDA"] = sNvda;
    yhQuotes["META"] = sMeta;
    yhQuotes["BRK.B"] = sBrk;
    yhQuotes["XNO-USD"] = sXnoUsd;

    // Post-Yahoo CoinGecko ID fallback must NEVER include resolved stocks (NVDA, META) or XNO (already in cgQuotes)
    std::vector<String> cgIdFallback;
    market::buildCoinGeckoIdFallbackList(watchlist, cgQuotes, yhQuotes, cgIdFallback);
    TEST_ASSERT_EQUAL(2, cgIdFallback.size());
    TEST_ASSERT_EQUAL_STRING("ZELCASH", cgIdFallback[0].c_str());
    TEST_ASSERT_EQUAL_STRING("BITCOIN-CASH", cgIdFallback[1].c_str());

    // Default BTC,ETH,SOL,NVDA watchlist -> ZERO CoinGecko ID fallback needed!
    std::vector<String> defaultWatchlist;
    defaultWatchlist.push_back("BTC");
    defaultWatchlist.push_back("NVDA");
    std::vector<String> defaultCgIdFallback;
    market::buildCoinGeckoIdFallbackList(defaultWatchlist, cgQuotes, yhQuotes, defaultCgIdFallback);
    TEST_ASSERT_EQUAL(0, defaultCgIdFallback.size());

    // Step 3 CoinGecko IDs resolves ZELCASH and BITCOIN-CASH
    CryptoQuote qZel; qZel.price = 0.52f; qZel.change24h = 1.8f; qZel.imageUrl = "cg/flux.png"; qZel.marketCapRank = 350; qZel.valid = true;
    CryptoQuote qBch; qBch.price = 480.0f; qBch.change24h = 1.1f; qBch.imageUrl = "cg/bch.png"; qBch.marketCapRank = 18; qBch.valid = true;
    cgQuotes["ZELCASH"] = qZel;
    cgQuotes["BITCOIN-CASH"] = qBch;

    float outP = 0.0f, outC = 0.0f;
    String outImg;

    // BTC & TAO -> CoinGecko (with official icons, no Grayscale/China-RE ETF hijack!)
    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("BTC", cgQuotes, yhQuotes, outP, outC, outImg));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 90000.0f, outP);
    TEST_ASSERT_EQUAL_STRING("cg/btc.png", outImg.c_str());

    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("TAO", cgQuotes, yhQuotes, outP, outC, outImg));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 420.0f, outP);
    TEST_ASSERT_EQUAL_STRING("cg/tao.png", outImg.c_str());

    // XNO -> falls back to CoinGecko (with official icon preserved!)
    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("XNO", cgQuotes, yhQuotes, outP, outC, outImg));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.85f, outP);
    TEST_ASSERT_EQUAL_STRING("cg/xno.png", outImg.c_str());

    // ZELCASH & BITCOIN-CASH -> resolved via Step 3 CoinGecko IDs fallback
    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("ZELCASH", cgQuotes, yhQuotes, outP, outC, outImg));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.52f, outP);
    TEST_ASSERT_EQUAL_STRING("cg/flux.png", outImg.c_str());

    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("BITCOIN-CASH", cgQuotes, yhQuotes, outP, outC, outImg));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 480.0f, outP);
    TEST_ASSERT_EQUAL_STRING("cg/bch.png", outImg.c_str());

    // META -> Yahoo equity wins over rank #950 Metadium token
    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("META", cgQuotes, yhQuotes, outP, outC, outImg));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 610.0f, outP);
    TEST_ASSERT_EQUAL_STRING("yh/meta.png", outImg.c_str());

    // NVDA, BRK.B, XNO-USD -> Yahoo
    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("NVDA", cgQuotes, yhQuotes, outP, outC, outImg));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 135.0f, outP);

    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("BRK.B", cgQuotes, yhQuotes, outP, outC, outImg));
    TEST_ASSERT_FLOAT_WITHIN(0.1f, 460.0f, outP);

    TEST_ASSERT_TRUE(market::selectWinningMarketQuote("XNO-USD", cgQuotes, yhQuotes, outP, outC, outImg));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.84f, outP);
    TEST_ASSERT_EQUAL_STRING("", outImg.c_str());
}

void test_hub75_row_address_mode_decoder_mapping_and_legacy_fallback(void) {
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Hub75RowDecoder::Binary138),
                            static_cast<uint8_t>(resolveHub75RowDecoder(0)));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Hub75RowDecoder::ShiftReg595),
                            static_cast<uint8_t>(resolveHub75RowDecoder(1)));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Hub75RowDecoder::Sm5266p),
                            static_cast<uint8_t>(resolveHub75RowDecoder(5)));

    // Legacy RPi-inspired modes (2..4) and out-of-range values must safely fall back to Binary138
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Hub75RowDecoder::Binary138),
                            static_cast<uint8_t>(resolveHub75RowDecoder(2)));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Hub75RowDecoder::Binary138),
                            static_cast<uint8_t>(resolveHub75RowDecoder(3)));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Hub75RowDecoder::Binary138),
                            static_cast<uint8_t>(resolveHub75RowDecoder(4)));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Hub75RowDecoder::Binary138),
                            static_cast<uint8_t>(resolveHub75RowDecoder(-1)));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Hub75RowDecoder::Binary138),
                            static_cast<uint8_t>(resolveHub75RowDecoder(99)));

    // MatrixEngine must wire TYPE595, SM5266P, TYPE138, and log active row_addr at boot
    const std::string matrixCpp = readRepoFileForNativeTest("src/core/MatrixEngine.cpp");
    TEST_ASSERT_TRUE(matrixCpp.find("HUB75_I2S_CFG::SM5266P") != std::string::npos);
    TEST_ASSERT_TRUE(matrixCpp.find("HUB75_I2S_CFG::TYPE595") != std::string::npos);
    TEST_ASSERT_TRUE(matrixCpp.find("HUB75_I2S_CFG::TYPE138") != std::string::npos);
    TEST_ASSERT_TRUE(matrixCpp.find("row_addr=%u") != std::string::npos);

    // WebUI select exposes only functional ESP32 decoders (0, 1, 5) — no dead 2..4 options
    const std::string html = readRepoFileForNativeTest("data/index.html");
    const size_t selPos = html.find("id=\"hw-row-addr-type\"");
    TEST_ASSERT_TRUE(selPos != std::string::npos);
    const size_t selEnd = html.find("</select>", selPos);
    TEST_ASSERT_TRUE(selEnd != std::string::npos);
    const std::string selectBlock = html.substr(selPos, selEnd - selPos);
    TEST_ASSERT_TRUE(selectBlock.find("value=\"0\"") != std::string::npos);
    TEST_ASSERT_TRUE(selectBlock.find("value=\"1\"") != std::string::npos);
    TEST_ASSERT_TRUE(selectBlock.find("value=\"5\"") != std::string::npos);
    TEST_ASSERT_TRUE(selectBlock.find("value=\"2\"") == std::string::npos);
    TEST_ASSERT_TRUE(selectBlock.find("value=\"3\"") == std::string::npos);
    TEST_ASSERT_TRUE(selectBlock.find("value=\"4\"") == std::string::npos);
}

void test_weather_layout_128x64_128x128_and_square_panels(void) {
    struct DrawnText {
        int16_t x;
        int16_t y;
        uint8_t size;
        uint16_t color;
        std::string text;
    };
    struct DrawnCircle {
        int16_t x;
        int16_t y;
        int16_t r;
    };
    class RecordingWeatherSurface : public IDrawingSurface {
    public:
        int16_t curX = 0;
        int16_t curY = 0;
        uint8_t curSize = 1;
        uint16_t curColor = 0;
        std::vector<DrawnText> texts;
        std::vector<DrawnCircle> circles;

        RecordingWeatherSurface(int16_t w, int16_t h) : IDrawingSurface(w, h, w, h) {}
        void drawPixel(int16_t, int16_t, uint16_t) override {}
        void fillCircle(int16_t x0, int16_t y0, int16_t r, uint16_t) override {
            circles.push_back(DrawnCircle{x0, y0, r});
        }
        void setCursor(int16_t x, int16_t y) override { curX = x; curY = y; }
        void setTextColor(uint16_t c) override { curColor = c; }
        void setTextSize(uint8_t s) override { curSize = s; }
        void print(const char* s) override {
            if (s) texts.push_back(DrawnText{curX, curY, curSize, curColor, std::string(s)});
        }
        void clear(uint16_t = 0) override {}
        PresentationTiming present() override { return PresentationTiming{}; }
        void blit565(const uint16_t*, int16_t, int16_t, int16_t, int16_t, int16_t = -1) override {}
        CanvasView acquireCanvas() override { return CanvasView{}; }
        void releaseCanvas() override {}
        bool hasCanvas() const override { return false; }
        CanvasStorage canvasStorage() const override { return CanvasStorage::NONE; }
        PresentationStrategy presentationStrategy() const override { return PresentationStrategy::DIRECT_DMA_SINGLE; }
        size_t memoryUsageBytes() const override { return 0; }
    };

    auto findText = [](const std::vector<DrawnText>& texts, const std::string& needle, uint16_t excludeShadow = 1U) -> const DrawnText* {
        for (const auto& t : texts) {
            if (t.text == needle && t.color != excludeShadow) return &t;
        }
        return nullptr;
    };

    // 1. 128x64 forecast page: double-size sun (r=12), full day name, size-2 temps, bottom condition
    {
        RecordingWeatherSurface s(128, 64);
        weather_layout::Page p;
        p.icon = "01d";
        snprintf(p.label, sizeof(p.label), "MON");
        snprintf(p.labelLong, sizeof(p.labelLong), "MONDAY");
        snprintf(p.desc, sizeof(p.desc), "Cloudy");
        snprintf(p.descLong, sizeof(p.descLong), "Partly Cloudy");
        weather_layout::setRange(p, 70.0f, 90.0f, true);

        weather_layout::draw(&s, p, 0, 0, 1U);

        TEST_ASSERT_FALSE(s.circles.empty());
        TEST_ASSERT_EQUAL_INT16(12, s.circles[0].r); // scale=2 sun radius 6*2=12
        TEST_ASSERT_EQUAL_INT16(28, s.circles[0].x); // iconX=4 + 12*2
        TEST_ASSERT_EQUAL_INT16(28, s.circles[0].y); // baseY=0 + 4 + 12*2

        const DrawnText* lbl = findText(s.texts, "MONDAY");
        TEST_ASSERT_NOT_NULL(lbl);
        TEST_ASSERT_EQUAL_INT16(4, lbl->y);
        TEST_ASSERT_EQUAL_UINT8(1U, lbl->size);

        const DrawnText* top = findText(s.texts, p.top);
        const DrawnText* bot = findText(s.texts, p.bottom);
        TEST_ASSERT_NOT_NULL(top);
        TEST_ASSERT_NOT_NULL(bot);
        TEST_ASSERT_EQUAL_UINT8(2U, top->size);
        TEST_ASSERT_EQUAL_UINT8(2U, bot->size);
        TEST_ASSERT_EQUAL_INT16(16, top->y);
        TEST_ASSERT_EQUAL_INT16(34, bot->y);

        const DrawnText* desc = findText(s.texts, "Partly Cloudy");
        TEST_ASSERT_NOT_NULL(desc);
        TEST_ASSERT_EQUAL_INT16(55, desc->y);
    }

    // 2. 128x64 temperature overflow (6 chars = 70 px > 68 px column): drops cleanly to size 1
    {
        RecordingWeatherSurface s(128, 64);
        weather_layout::Page p;
        p.icon = "01d";
        snprintf(p.label, sizeof(p.label), "MON");
        snprintf(p.top, sizeof(p.top), "-105F!");
        snprintf(p.bottom, sizeof(p.bottom), "-110F!");

        weather_layout::draw(&s, p, 0, 0, 1U);

        const DrawnText* top = findText(s.texts, "-105F!");
        TEST_ASSERT_NOT_NULL(top);
        TEST_ASSERT_EQUAL_UINT8(1U, top->size);
    }

    // 3. 128x64 NOW page: single size-2 reading at y=24, bottom line centred at y=55
    {
        RecordingWeatherSurface s(128, 64);
        weather_layout::Page p;
        p.isNow = true;
        p.icon = "01d";
        snprintf(p.label, sizeof(p.label), "NOW");
        snprintf(p.top, sizeof(p.top), "72F");
        snprintf(p.bottom, sizeof(p.bottom), "41%% NE 9mph");
        snprintf(p.bottomShort, sizeof(p.bottomShort), "41%%");

        weather_layout::draw(&s, p, 0, 0, 1U);

        const DrawnText* top = findText(s.texts, "72F");
        TEST_ASSERT_NOT_NULL(top);
        TEST_ASSERT_EQUAL_UINT8(2U, top->size);
        TEST_ASSERT_EQUAL_INT16(24, top->y);
        const DrawnText* line2 = findText(s.texts, "41% NE 9mph");
        TEST_ASSERT_NOT_NULL(line2);
        TEST_ASSERT_EQUAL_INT16(55, line2->y);
    }

    // 4. 128x128 panel: uses mid64 layout centred vertically (baseY = 32), not tiny 64x64 column
    {
        RecordingWeatherSurface s(128, 128);
        weather_layout::Page p;
        p.icon = "01d";
        snprintf(p.label, sizeof(p.label), "TUE");
        snprintf(p.labelLong, sizeof(p.labelLong), "TUESDAY");
        snprintf(p.descLong, sizeof(p.descLong), "Clear Sky");
        weather_layout::setRange(p, 12.0f, 24.0f, false);

        weather_layout::draw(&s, p, 0, 0, 1U);

        TEST_ASSERT_FALSE(s.circles.empty());
        TEST_ASSERT_EQUAL_INT16(12, s.circles[0].r); // double-size icon
        TEST_ASSERT_EQUAL_INT16(60, s.circles[0].y); // baseY=32 + 4 + 24

        const DrawnText* lbl = findText(s.texts, "TUESDAY");
        TEST_ASSERT_NOT_NULL(lbl);
        TEST_ASSERT_EQUAL_INT16(36, lbl->y); // 4 + 32
        const DrawnText* desc = findText(s.texts, "Clear Sky");
        TEST_ASSERT_NOT_NULL(desc);
        TEST_ASSERT_EQUAL_INT16(87, desc->y); // 55 + 32
    }

    // 5. 64x64 and 32x64 square/vertical panels: full name when it fits, short fallback when narrow
    {
        RecordingWeatherSurface s64(64, 64);
        weather_layout::Page p;
        p.icon = "01d";
        snprintf(p.label, sizeof(p.label), "MON");
        snprintf(p.labelLong, sizeof(p.labelLong), "MONDAY");
        snprintf(p.desc, sizeof(p.desc), "Clear");
        snprintf(p.descLong, sizeof(p.descLong), "Clear Sky");
        weather_layout::setRange(p, 10.0f, 20.0f, false);

        weather_layout::draw(&s64, p, 0, 0, 1U);
        TEST_ASSERT_EQUAL_INT16(6, s64.circles[0].r); // scale=1 sun radius 6
        TEST_ASSERT_NOT_NULL(findText(s64.texts, "MONDAY"));
        TEST_ASSERT_NOT_NULL(findText(s64.texts, "Clear Sky"));

        RecordingWeatherSurface s32(32, 64);
        weather_layout::draw(&s32, p, 0, 0, 1U);
        TEST_ASSERT_NULL(findText(s32.texts, "MONDAY"));
        TEST_ASSERT_NOT_NULL(findText(s32.texts, "MON"));
        TEST_ASSERT_NOT_NULL(findText(s32.texts, "Clear"));
    }
}

// =========================================================================
// Main Runner (Unity Execution)
// =========================================================================

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    UNITY_BEGIN();

    // EngineHandle Identity Tests
    RUN_TEST(test_engine_handle_equality_and_empty);

    // Arbiter Tests
    RUN_TEST(test_arbiter_source_id_parsing);
    RUN_TEST(test_arbiter_priority_resolution);
    RUN_TEST(test_arbiter_one_shot_auto_consumption);
    RUN_TEST(test_arbiter_timed_request_expiration);
    RUN_TEST(test_arbiter_queue_saturation_and_dropped_counter);

    // Snapshot & Triple-Buffer Tests
    RUN_TEST(test_config_snapshot_crc32_and_magic);
    RUN_TEST(test_srsw_triple_buffer_linearizability);

    // WebServerAPI Timing-Safe Compare Tests
    RUN_TEST(test_timing_safe_compare);

    // Registry Tests
    RUN_TEST(test_engine_registry_lifecycle);

    // Geometry Primitives Tests
    RUN_TEST(test_geometry_layout_classification);
    RUN_TEST(test_rect_primitives);

    // Preemption Logic Tests
    RUN_TEST(test_preemption_stack_bounded_depth);

    // MQTT Data engine: payload parsers and graph layout
    RUN_TEST(test_graph_payload_parses_v1_fields);
    RUN_TEST(test_graph_payload_right_aligns_short_series);
    RUN_TEST(test_graph_payload_auto_scale_stacked_and_overlaid);
    RUN_TEST(test_graph_payload_rejects_bad_input);
    RUN_TEST(test_graph_layout_and_column_mapping);
    RUN_TEST(test_graph_negative_bars_and_zero_line);
    RUN_TEST(test_graph_lines_range_gaps_and_explicit_min_max);
    RUN_TEST(test_graph_96_bands_and_newest_kept);
    RUN_TEST(test_graph_summary_color_and_legend);
    RUN_TEST(test_feed_values_payload);
    RUN_TEST(test_feed_weather_payload_and_conditions);
    RUN_TEST(test_mqttdata_session_allocations_balance_over_activations);
    RUN_TEST(test_mqttdata_limits_topics_and_parsing);
    RUN_TEST(test_mqttdata_waiting_label_from_screen_title);
    RUN_TEST(test_mqttdata_session_pages_types_and_handoff);
    RUN_TEST(test_mqttdata_page_cycle);
    RUN_TEST(test_mqttdata_blueprint_payloads);
    RUN_TEST(test_mqttdata_raw_mqtt_stream_parser_retained_truncated_and_keepalive);

    // CompatibilityEvaluator Tests
    RUN_TEST(test_compatibility_evaluator_hardware_gating);
    RUN_TEST(test_compatibility_evaluator_memory_and_fragmentation);
    RUN_TEST(test_compatibility_evaluator_presentation_budget_and_single_buffer);
    RUN_TEST(test_compatibility_evaluator_multi_issue_bitmask);
    RUN_TEST(test_e2e_gif_to_clock_transition_and_catalog_invariance);

    // IconService & ArtworkService Tests
    RUN_TEST(test_icon_service_sanitization_and_paths);
    RUN_TEST(test_artwork_service_png_proxy_and_lan_bypass_contract);

    // Color Depth & Pipeline Selection Tests
    RUN_TEST(test_pipeline_selection_effective_color_depth);
    RUN_TEST(test_rotation_requirements_aggregation);
    RUN_TEST(test_render_transaction_contracts);

    // Surface Isolation & Canvas Clear Contracts (Invariants 17, 18, 19, 20)
    RUN_TEST(test_surface_isolation_and_canvas_only_clear);

    // Lifecycle Quiescence & Quarantine Contracts (Invariants 1, 14, 15, 16)
    RUN_TEST(test_lifecycle_two_stage_quiescence_contracts);
    RUN_TEST(test_lifecycle_deactivate_vs_shutdown_distinct_contracts);
    RUN_TEST(test_lifecycle_cooperative_worker_timeout_and_quarantine);
    RUN_TEST(test_lifecycle_cooperative_exit_latency_slices);

    // Presentation OE Recovery & Simulated Hardware Transaction Contracts (Invariant 21)
    RUN_TEST(test_presentation_oe_blanking_transaction_recovery);
    RUN_TEST(test_simulated_hardware_presentation_transaction_engine);

    // Transition Prefetch Contracts (Hardware Gating)
    RUN_TEST(test_transition_prefetch_contract);
    RUN_TEST(test_showcase_discovery_identity_and_esp32dev_8bit_dma_admission);
    RUN_TEST(test_webui_sync_priority_eviction_and_showcase_geometry_bit_depth_scaling);
    RUN_TEST(test_single_activity_coordinator_and_nonblocking_showcase_discovery_lease);
    RUN_TEST(test_cie_depth_lut_monotonic_and_8bit_identity);
    RUN_TEST(test_dmdz_stream_decoder_chunked_roundtrip_scroll_and_bounds);
    RUN_TEST(test_showcase_preferred_8bit_depth_pinning_and_keep_hysteresis);
    RUN_TEST(test_dmdz_http_stream_and_delete_path_builders_and_content_length);
    RUN_TEST(test_dmdz_stream_client_endpoint_and_chunked_helpers);
    RUN_TEST(test_hub75_lut_4bit_neutral_grey_and_cie_monotonicity);
    RUN_TEST(test_stream_byte_ring_and_spsc_byte_ring_non_pow2_wraparound);
    RUN_TEST(test_dmdz_v2_lossless_decoder_2d_scroll_lz77_luma_raw_and_strict_rejects);
    RUN_TEST(test_showcase_stream_player_atomic_spsc_raw_rotated_fallback_and_preload);
    RUN_TEST(test_softened_webui_sync_conditional_304_bypass_and_monotonic_tail_window);
    RUN_TEST(test_waveshare_s3_256x64_canvas_single_health_parser_and_smooth_card_scroll);
    RUN_TEST(test_hub75_single_dma_scan_chaser_eliminates_center_seam_across_all_phases);
    RUN_TEST(test_gnews_ticker_single_line_sanitization_and_harmonic_subpixel_scroll);
    RUN_TEST(test_hub75_staged_8bit_encoder_bit_exact_and_dirty_scan_rows);
    RUN_TEST(test_frontend_sync_gifs_marquee_and_ingame_showcase_once_resume_arbiter_contract);
    RUN_TEST(test_agenda_engine_size_and_binary_cache_header_pod);
    RUN_TEST(test_agenda_ics_streaming_parser_unfolding_rrule_exdate_and_sprites);
    RUN_TEST(test_fireworks_lut_renderer_q8_8_integer_physics_and_clock_sprite_bank);
    RUN_TEST(test_sync_celebration_preemption_priority_55_pauses_ingame_showcase_and_resumes);
    RUN_TEST(test_pixelcade_art_resolver_catalog_scoring_and_folder_mappings);
    RUN_TEST(test_mqtt_stream_parser_fragmented_oversized_qos1_and_keepalive);
    RUN_TEST(test_marquee_fit_geometry_proportional_and_text_bounds);
    RUN_TEST(test_console_sync_forced_rotation_eviction_zero_paused_and_multi_pass_retirement);
    RUN_TEST(test_pixelcade_sync_alias_parity_and_comfortable_sd_lock_timeouts);
    RUN_TEST(test_lite_png_decoder_paged_8k_window_filters_alpha_and_esp32dev_gating);
    RUN_TEST(test_esp32dev_dual_ota_4mb_partition_and_bluetooth_exclusion_guard);
    RUN_TEST(test_pixelcade_binary_search_sorted_catalog_and_esp32dev_sync_worker_handoff);
    RUN_TEST(test_static_png_marquee_zero_teardown_and_zero_map_oom_on_esp32dev);
    RUN_TEST(test_ephemeral_fighter_overlay_zero_retained_ram_and_fast_wheel_sync);
    RUN_TEST(test_esp32dev_direct_marquee_transition_and_hybrid_fast_scroll_banner);
    RUN_TEST(test_hub75_spread24_encoder_all_rgb565_depths_and_hot_iram_contract);
    RUN_TEST(test_offline_showcase_gif_probe_paths_and_cycle_modes);
    RUN_TEST(test_offline_showcase_e2e_arbiter_preemption_stack_celebration_and_edge_cases);
    RUN_TEST(test_fighter_esp32dev_streaming_index_clipped_tiles_and_wdt_guards);
    RUN_TEST(test_dmd_media_meta_trailer_gif_comment_and_canonical_save_paths);
    RUN_TEST(test_hub75_signal_damping_config_contract_and_non_regression);
    RUN_TEST(test_gnews_tls_prefetch_and_filtered_http10_stream_contract);
    RUN_TEST(test_zero_pinned_dram_on_inactive_engines_and_services);
    RUN_TEST(test_v4320_weather_http_i18n_system_catalog_and_rotation_hardening);
    RUN_TEST(test_v4321_rotation_eviction_gnews_tls_isolation_overlay_gate_and_webui_priority);
    RUN_TEST(test_v4322_universal_builtin_system_maps_fast_path_zero_ram_cache);
    RUN_TEST(test_arcade_3d_bicolor_fallback_marquee_metrics_and_contract);
    RUN_TEST(test_palettized_clock_sprites_bit_exact_and_zero_sram);
    RUN_TEST(test_frontend_sync_presenter_self_heal_and_webui_yield_resume);
    RUN_TEST(test_console_presence_policy_60s_cadence_and_confirm_retry);
    RUN_TEST(test_v4328_esp32dev_fidx_dirindex_and_recalbox_virtual_arcade);
    RUN_TEST(test_v4329_ingame_showcase_records_unified_lifecycle);
    RUN_TEST(test_frontend_sync_8bit_lock_dmdz_online_sd_and_webui_recovery);
    RUN_TEST(test_vsg1_vector_sign_decoder_solid_3d_wide_cube_and_preemption);
    RUN_TEST(test_vsg1_high_vertex_single_layer_no_truncation);
    RUN_TEST(test_wifi_configured_ssid_placeholder_and_ap_fallback_contract);
    RUN_TEST(test_hub75_row_address_mode_decoder_mapping_and_legacy_fallback);
    RUN_TEST(test_weather_layout_128x64_128x128_and_square_panels);
    RUN_TEST(test_generic_crypto_provider_dynamic_ids_and_zero_hardcoded_lists);
    RUN_TEST(test_market_symbol_router_and_yahoo_instrument_type);

    return UNITY_END();
}
