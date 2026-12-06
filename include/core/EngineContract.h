#pragma once

#include <Arduino.h>
#include <vector>
#include <functional>
#include <memory>
#include <time.h>
#if __has_include("core/BuildInfo.h")
#include "core/BuildInfo.h"
#elif __has_include("../src/core/BuildInfo.h")
#include "../src/core/BuildInfo.h"
#endif

#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "3.0.1"
#endif

// Forward declarations to avoid heavy includes in the contract
class IDrawingSurface;
class MatrixPanel_I2S_DMA;
class FrontendSyncEngine; // Represents EventBus/MQTT currently
// class Logger; // Could be added later

// =======================================================
// 0. Geometry & Responsive Primitives
// =======================================================

struct Rect {
    int16_t x;
    int16_t y;
    uint16_t width;
    uint16_t height;

    constexpr Rect() : x(0), y(0), width(0), height(0) {}
    constexpr Rect(int16_t x_, int16_t y_, uint16_t w_, uint16_t h_) : x(x_), y(y_), width(w_), height(h_) {}

    inline bool isEmpty() const { return width == 0 || height == 0; }
    inline bool contains(int16_t px, int16_t py) const {
        return px >= x && py >= y &&
               px < static_cast<int32_t>(x) + width &&
               py < static_cast<int32_t>(y) + height;
    }
};

enum class LayoutClass : uint8_t {
    WIDE,       // W >= (H * 3) / 2  (Landscape 64x32, 128x32, 128x64, 256x64)
    SQUARE,     // Intermediate ratios (Square 64x64)
    PORTRAIT,   // H >= (W * 3) / 2 && H < W * 3  (TATE 32x64, 64x128)
    TALL        // H >= W * 3  (Ultra-tall 32x128, 64x256)
};

struct DisplayGeometry {
    uint16_t width;           // Active logical width (guaranteed matches display->width())
    uint16_t height;          // Active logical height (guaranteed matches display->height())
    uint16_t nativeWidth;    // Native hardware physical width (0 deg)
    uint16_t nativeHeight;   // Native hardware physical height (0 deg)
    uint8_t rotation;         // Display orientation index (0..3)
    LayoutClass layoutClass;  // Evaluated layout ratio class
    uint32_t version;         // Incremented strictly at APEX on Core 1

    constexpr DisplayGeometry()
        : width(64), height(32), nativeWidth(64), nativeHeight(32),
          rotation(0), layoutClass(LayoutClass::WIDE), version(0) {}

    static inline LayoutClass classify(uint16_t w, uint16_t h) {
        if (h >= w * 3u) return LayoutClass::TALL;
        if (h >= (w * 3u) / 2u) return LayoutClass::PORTRAIT;
        if (w >= (h * 3u) / 2u) return LayoutClass::WIDE;
        return LayoutClass::SQUARE;
    }
};

class IDisplayGeometryAware {
public:
    virtual ~IDisplayGeometryAware() = default;
    virtual void onDisplayGeometryChanged(const DisplayGeometry& geometry) = 0;
};

// =======================================================
// 1. Enums & Errors
// =======================================================

enum class EngineError {
    OK,
    InvalidConfig,
    MissingResource,
    InitializationFailed,
    RenderFailed,
    HardwareUnavailable,
    RuntimeError
};

enum class ConfigType {
    BOOLEAN,
    INTEGER,
    FLOAT,
    STRING,
    ENUM,
    COLOR,
    DURATION,
    LIST,
    FILE_ASSET
};

enum class ValidationPolicy {
    Clamp,
    FallbackDefault,
    Accept,
    Reject
};

// =======================================================
// 2. Metadata & Capabilities
// =======================================================

struct EngineMetadata {
    const char* id = "";          // e.g., "clock"
    const char* name = "";        // e.g., "Clock"
    const char* category = "";    // e.g., "info", "media", "finance"
    const char* version = FIRMWARE_VERSION;

    EngineMetadata() = default;
    EngineMetadata(const char* id_, const char* name_, const char* category_, const char* ver_ = FIRMWARE_VERSION)
        : id(id_), name(name_), category(category_), version(ver_) {}
};

struct EngineCapabilities {
    bool supports_128x32 = true;
    bool supports_256x64 = true;
    bool realtime = false;
    bool interruptible = true;
    bool selfPaced = false;

    /**
     * @brief Declares whether this engine permits transverse overlays (such as the M.U.G.E.N Fighter)
     *        to be composited on top of its rendered frame.
     *        If false, overlays are permanently forbidden for this engine regardless of user settings.
     *        If true, active overlay display is governed by user settings (master switch + per-slot toggle).
     */
    bool allowsOverlay = true;

    /**
     * @brief Declares whether this engine can be selected by users as part of the normal display rotation loop.
     *        If false, the engine is strictly event-driven/preemptive (e.g. Marquee game covers, system alerts)
     *        and will not appear in the Web UI rotation picker or be permitted by the ConfigSanitizer.
     */
    bool allowRotation = true;
};

struct EngineRequirements {
    // --- Hardware Peripheral Dependencies (Hard Constraints) ---
    bool needsPsram = false;            ///< External SPIRAM strictly required
    bool needsPsramDma = false;         ///< DMA-capable SPIRAM required (ESP32-S3)
    bool needsAudio = false;            ///< Audio hardware required (backward-compatibility alias)
    bool needsAudioInput = false;       ///< I2S Microphone required (e.g. Decibel, Visualizer)
    bool needsAudioOutput = false;      ///< I2S DAC/Speaker required
    bool needsI2s = false;              ///< General I2S bus required
    bool needsTempSensor = false;       ///< SHTC3 temperature sensor required
    bool needsGyroscope = false;        ///< QMI8658 IMU required
    bool needsNetwork = false;          ///< Active Wi-Fi network connection required
    bool needsSd = false;               ///< MicroSD card storage required
    bool needsTls = false;              ///< HTTPS / TLS cryptographic socket required

    // --- Presentation & Pipeline Constraints ---
    bool requiresDoubleBuffer = false;  ///< Engine cannot tolerate transient blanking or tearing (implies supportsSingleBuffer=false)
    bool prefersDoubleBuffer = false;   ///< Engine operates best in double-buffering but tolerates single-buffer blanking
    bool supportsSingleBuffer = true;   ///< Engine operates cleanly under CANVAS_BURST_SINGLE / DIRECT_DMA_SINGLE
    uint16_t targetFps = 60;            ///< Nominal design framerate (60, 30, 10, or 1 FPS)
    uint8_t preferredColorDepth = 0;    ///< Engine-level color depth override (e.g. 8 for full RGB565 Showcase streams); 0 = follow matrix config

    // --- Dynamic Memory & Footprint Modeling ---
    uint32_t internalPersistentBytes = 0;   ///< Static heap allocated by engine context
    uint32_t internalContiguousBytes = 0;   ///< Largest single contiguous allocation needed by engine
    uint32_t psramBytes = 0;                ///< Persistent external PSRAM required
    uint32_t shadowBytesPerFrame = 0;       ///< Dynamic canvas/shadow memory (e.g. GifEngine delta canvas)
    bool scalesRgb565FrameWithGeometry = false; ///< Scales RGB565 frame & poster footprint above 128x32 reference

    // Conservative runtime admission thresholds (ArcadeMatrix policy margins)
    uint32_t minFreeInternalHeapBytes = 0;
    uint32_t minLargestInternalBlockBytes = 0;
    uint32_t minFreeDmaBytes = 0;
    uint32_t minFreePsramBytes = 0;

    // --- Geometry Limits ---
    uint16_t minWidth = 0;
    uint16_t minHeight = 0;
    uint16_t maxWidth = 0;              ///< 0 = unlimited
    uint16_t maxHeight = 0;             ///< 0 = unlimited

    inline bool isValid() const {
        if (requiresDoubleBuffer && supportsSingleBuffer) return false;
        return true;
    }

    /**
     * @brief Aggregates requirements across multiple engines (e.g. all engines in an active rotation).
     * Peripheral dependencies and TLS flags are logically OR'd. Footprints and buffers take the peak.
     */
    inline void mergeWith(const EngineRequirements& other) {
        needsPsram |= other.needsPsram;
        needsPsramDma |= other.needsPsramDma;
        needsAudio |= other.needsAudio;
        needsAudioInput |= other.needsAudioInput;
        needsAudioOutput |= other.needsAudioOutput;
        needsI2s |= other.needsI2s;
        needsTempSensor |= other.needsTempSensor;
        needsGyroscope |= other.needsGyroscope;
        needsNetwork |= other.needsNetwork;
        needsSd |= other.needsSd;
        needsTls |= other.needsTls;

        requiresDoubleBuffer |= other.requiresDoubleBuffer;
        prefersDoubleBuffer |= other.prefersDoubleBuffer;
        supportsSingleBuffer = supportsSingleBuffer && other.supportsSingleBuffer;

        targetFps = (targetFps > other.targetFps) ? targetFps : other.targetFps;
        if (other.preferredColorDepth > preferredColorDepth) {
            preferredColorDepth = other.preferredColorDepth;
        }
        internalPersistentBytes = (internalPersistentBytes > other.internalPersistentBytes) ? internalPersistentBytes : other.internalPersistentBytes;
        internalContiguousBytes = (internalContiguousBytes > other.internalContiguousBytes) ? internalContiguousBytes : other.internalContiguousBytes;
        psramBytes = (psramBytes > other.psramBytes) ? psramBytes : other.psramBytes;
        shadowBytesPerFrame = (shadowBytesPerFrame > other.shadowBytesPerFrame) ? shadowBytesPerFrame : other.shadowBytesPerFrame;
        scalesRgb565FrameWithGeometry |= other.scalesRgb565FrameWithGeometry;

        minFreeInternalHeapBytes = (minFreeInternalHeapBytes > other.minFreeInternalHeapBytes) ? minFreeInternalHeapBytes : other.minFreeInternalHeapBytes;
        minLargestInternalBlockBytes = (minLargestInternalBlockBytes > other.minLargestInternalBlockBytes) ? minLargestInternalBlockBytes : other.minLargestInternalBlockBytes;
        minFreeDmaBytes = (minFreeDmaBytes > other.minFreeDmaBytes) ? minFreeDmaBytes : other.minFreeDmaBytes;
        minFreePsramBytes = (minFreePsramBytes > other.minFreePsramBytes) ? minFreePsramBytes : other.minFreePsramBytes;

        minWidth = (minWidth > other.minWidth) ? minWidth : other.minWidth;
        minHeight = (minHeight > other.minHeight) ? minHeight : other.minHeight;
        if (other.maxWidth > 0) {
            maxWidth = (maxWidth == 0) ? other.maxWidth : ((maxWidth < other.maxWidth) ? maxWidth : other.maxWidth);
        }
        if (other.maxHeight > 0) {
            maxHeight = (maxHeight == 0) ? other.maxHeight : ((maxHeight < other.maxHeight) ? maxHeight : other.maxHeight);
        }
    }

    /**
     * @brief Scales RGB565 frame & mini-jacket memory requirements proportionally when panel geometry
     *        exceeds the 128x32 reference baseline (used by all 4 Showcase engines).
     */
    inline EngineRequirements scaledForGeometry(uint16_t width, uint16_t height, bool hasPsram) const {
        if (!scalesRgb565FrameWithGeometry || width == 0 || height == 0) {
            return *this;
        }
        EngineRequirements out = *this;
        uint32_t frameBytes = static_cast<uint32_t>(width) * static_cast<uint32_t>(height) * 2U;
        constexpr uint32_t kRef128x32FrameBytes = 8192U;
        constexpr uint32_t kRef128x32PosterBytes = 2048U;
        uint32_t posterBytes = (height >= 64U && width >= 96U) ? (48U * 64U * 2U) : kRef128x32PosterBytes;
        if (hasPsram) {
            uint32_t psramWorking = frameBytes + posterBytes + 32768U;
            if (psramWorking > out.psramBytes) {
                out.psramBytes = psramWorking;
            }
            return out;
        }
        if (frameBytes > out.internalContiguousBytes) {
            out.internalContiguousBytes = frameBytes;
        }
        uint32_t extraFrame = (frameBytes > kRef128x32FrameBytes) ? (frameBytes - kRef128x32FrameBytes) : 0U;
        uint32_t extraPoster = (posterBytes > kRef128x32PosterBytes) ? (posterBytes - kRef128x32PosterBytes) : 0U;
        out.internalPersistentBytes += extraFrame + extraPoster;
        return out;
    }
};

enum class EngineAdmissionStatus : uint8_t {
    Available = 0,
    AvailableWithResourceWarning = 1,
    TemporarilyUnavailable = 2,
    HardwareConstrained = 3
};

// =======================================================
// 3. Configuration Schema
// =======================================================

struct ConfigField {
    const char* id = "";
    ConfigType type = ConfigType::STRING;
    const char* label = "";
    const char* description = "";
    const char* default_value = "";
    bool required = false;
    
    // Validation limits (strings, but can be parsed based on type)
    const char* min_val = "";
    const char* max_val = "";
    const char* step = "";
    
    // Comma-separated options for ENUM/LIST
    const char* options = "";
    
    // Dynamic endpoint for options (e.g. "/api/themes", "/api/fonts", "/api/playlists")
    const char* options_endpoint = "";
    bool multiple = false;
    
    // E.g. "mode=custom"
    const char* visible_when = "";
    
    ValidationPolicy validation_policy = ValidationPolicy::Clamp;

    constexpr ConfigField() = default;
    constexpr ConfigField(const char* id_, ConfigType type_, const char* label_, const char* desc_ = "", const char* def_ = "",
                bool req_ = false, const char* min_ = "", const char* max_ = "", const char* step_ = "",
                const char* opt_ = "", const char* opt_ep_ = "", bool mult_ = false, const char* vis_ = "",
                ValidationPolicy val_pol_ = ValidationPolicy::Clamp)
        : id(id_), type(type_), label(label_), description(desc_), default_value(def_),
          required(req_), min_val(min_), max_val(max_), step(step_),
          options(opt_), options_endpoint(opt_ep_), multiple(mult_), visible_when(vis_),
          validation_policy(val_pol_) {}
};

using FieldTableEntry = ConfigField;

struct ConfigSchema {
    std::vector<ConfigField> fields;
};

// =======================================================
// 4. Engine Context (Dependency Injection)
// =======================================================

// A specific configuration for a specific instance of an engine
// This will eventually wrap a JSON object or an INI block.
class EngineConfig {
public:
    virtual ~EngineConfig() = default;
    virtual String getString(const char* key, const char* default_val = "") const = 0;
    virtual int getInt(const char* key, int default_val = 0) const = 0;
    virtual float getFloat(const char* key, float default_val = 0.0f) const = 0;
    virtual bool getBool(const char* key, bool default_val = false) const = 0;
};

// The context provides all runtime services needed by an Engine.
class EngineContext {
public:
    virtual ~EngineContext() = default;

    // Primary v4 Drawing Surface SPI (Adafruit_GFX derived)
    virtual IDrawingSurface* getSurface() { return nullptr; }

    // Core matrix wrapper for drawing operations (legacy fallback)
    virtual MatrixPanel_I2S_DMA* getMatrix() { return nullptr; }

    // Explicit legacy escape hatch: returns nullptr on non-DMA surfaces
    virtual MatrixPanel_I2S_DMA* getLegacyMatrix() { return getMatrix(); }
    
    // Optional Event Bus (MQTT / Batocera events)
    virtual FrontendSyncEngine* getEventBus() = 0;

    // Time services
    // Fetches the current local system time
    virtual void getSystemTime(struct tm* timeinfo) = 0;

    // Hardware runtime services
    virtual bool hasPsram() const { return false; }

    // Active display geometry snapshot
    virtual DisplayGeometry getGeometry() const {
        DisplayGeometry g;
        return g;
    }
};

// =======================================================
// 4.5 Engine Resource State Machine
// =======================================================

/**
 * @enum EngineResourceState
 * @brief Formal lifecycle states governing hardware and memory resources.
 *
 * State Transitions:
 *   ACTIVE
 *     │ (Core 1 non-blocking deactivate)
 *     ▼
 *   DEACTIVATING
 *     │ (Core 1 severs all pointers: currentActiveInstanceId, RenderSession, PreemptionStack, Overlays)
 *     ▼
 *   CORE1_RELEASED
 *     │ (Core 1 handoff via EngineRetirementQueue: Move-Only unique_ptr)
 *     ▼
 *   STOPPING_TASKS (Core 0 worker: shutdownForDestruction())
 *     ├── timeout ──► QUARANTINED (Safe leak > UAF: kept alive in bounded pool)
 *     ▼
 *   RELEASING_RESOURCES (Core 0: close sockets, free DMA, clear buffers)
 *     ▼
 *   RETIRED (Zero tasks, zero sockets, zero DMA: safe to delete)
 */
enum class EngineResourceState : uint8_t {
    UNINITIALIZED,       ///< Constructed but initialize() not yet called
    ACTIVE,              ///< Currently rendering / active on display
    DEACTIVATING,        ///< Non-blocking state transition out of active display (Core 1)
    CORE1_RELEASED,      ///< Release barrier crossed: no Core-1-owned state contains or can dereference engine pointer
    STOPPING_TASKS,      ///< Requesting background tasks to cooperatively terminate on Core 0
    QUARANTINED,         ///< Worker task failed to stop within timeout; kept alive safely (no UAF)
    RELEASING_RESOURCES, ///< Tasks stopped; releasing sockets, DMA, large buffers on Core 0
    RETIRED              ///< Zero tasks, zero sockets, zero DMA, zero runtime memory: safe for destruction
};

// =======================================================
// 5. Engine Interface
// =======================================================

class IEngine : public IDisplayGeometryAware {
public:
    virtual ~IEngine() = default;

    // Lifecycle
    virtual EngineError initialize(EngineContext* context, const EngineConfig* config) = 0;
    virtual void activate() = 0;
    virtual void update(EngineContext* context) = 0;
    virtual void render(EngineContext* context) = 0;

    /**
     * @brief Transitions the engine out of active display.
     * CONTRACT: Must be state-only and strictly non-blocking when called from Core 1.
     * Must NOT wait on tasks, block on sockets, or acquire long mutexes.
     * All physical resource release belongs to shutdownForDestruction() on Core 0.
     */
    virtual void deactivate() = 0;

    /**
     * @brief Core 0 lifecycle shutdown protocol before instance destruction.
     * CONTRACT: Executes strictly on Core 0. Requests all background worker tasks to stop
     * cooperatively, waits for confirmation, and cleans up sockets/DMA.
     *
     * @return true  Object can now be safely destroyed:
     *               -> all worker tasks stopped
     *               -> all owned sockets released
     *               -> all DMA resources released
     *               -> all resource callbacks completed
     *               -> safe to delete
     * @return false DO NOT DELETE:
     *               Worker task did not confirm termination within timeout.
     *               Engine MUST be quarantined to prevent Use-After-Free (UAF).
     */
    virtual bool shutdownForDestruction() { return true; }

    /**
     * @brief Optional synchronous data prefetch hook for memory-constrained platforms.
     * Executed strictly during pipeline transition while HUB75 DMA panel is released (free heap ~81KB).
     * CONTRACT: Only invoked when !hasPsram and available RAM is insufficient for concurrent display + TLS.
     */
    virtual void prefetchData() {}

    /**
     * @brief Declares whether this engine currently requires a network TLS fetch on its upcoming transition.
     * If false, cached data is still fresh (< TTL), so the display pipeline does NOT need to degrade
     * color depth or release the panel during rotation.
     * Defaults to true if the engine requires TLS, unless overridden with cache freshness checks.
     */
    virtual bool needsTlsFetch() const { return true; }

    /**
     * @brief Allows an active or prepared engine instance to refine its static descriptor
     *        requirements before pipeline color-depth admission (e.g. a static PNG marquee
     *        already decoded onto the shared canvas needs no AnimatedGIF contiguous block).
     */
    virtual void refineDynamicRequirements(EngineRequirements& reqs) const { (void)reqs; }

    /**
     * @brief One-shot signal allowing an already-active engine (e.g. `gifs_marquee` switching
     *        in-place between a static PNG marquee and an animated Offline Showcase GIF on
     *        non-PSRAM boards) to trigger `maybeReconfigurePipelineFor` during `REFRESH`.
     */
    virtual bool consumePipelineReevalRequest() { return false; }

    /**
     * @brief Declares whether this engine object should be retired and destroyed upon leaving an
     *        active rotation slot on non-PSRAM boards (`!hasPsram`) to prevent multi-kilobyte
     *        idle C++ objects from bisecting internal DRAM. Engines holding cross-rotation TLS
     *        caches (`CryptoEngine`, `WeatherEngine`, etc.) keep the default `false`.
     */
    virtual bool evictOnInactiveLowMemory() const { return false; }
    
    // Optional preemption lifecycle hooks (defaults to no-op for backward compatibility)
    virtual void pause() {}
    virtual void resume() {}
    
    // Dynamic Configuration
    virtual void onConfigChanged(const EngineConfig* config) {}
    
    /**
     * @brief Non-blocking resource pressure notification (Sprint 3 / Invariant 16).
     * Invoked on Core 1 at update() boundary when heap or DMA pressure rises.
     * Engines should prune non-essential transient caches, reduce particles, or switch to minimal display.
     * @param pressureLevel MemoryPressureLevel (0=Nominal, 1=Moderate, 2=Critical)
     */
    virtual void onMemoryPressure(uint8_t pressureLevel) { (void)pressureLevel; }
    
    // Geometry Awareness (rebuilds geometry-derived caches on rotation)
    virtual void onDisplayGeometryChanged(const DisplayGeometry& geometry) override {}
    
    // Intrinsic sequence completion signaling (not tied to Rotation duration)
    virtual bool isFinished() const { return false; }

    // Realtime / dynamic cadence checking (for adaptive framerate)
    virtual bool isRealtime() const { return false; }

    // Self-paced engines (e.g. GIF player counting N items instead of seconds)
    virtual bool selfPaced() const { return false; }

    /**
     * @brief Milliseconds until this engine wants its next frame, or 0xFFFFFFFF if it has no
     * opinion. Self-pacing engines (GIF) report their next frame delay so the render loop can wake
     * for it instead of on its fixed tick.
     */
    virtual uint32_t nextFrameDueInMs() const { return 0xFFFFFFFFu; }
    virtual void setRotationBudget(uint32_t budget) {}

    /**
     * @brief Declares whether this specific engine instance authorizes transverse overlays
     *        (like Fighter) to composite on top of its rendered pixels.
     *        Defaults to true. Can be overridden to false for full-screen emergency alerts, etc.
     */
    virtual bool allowsOverlay() const { return true; }

    /**
     * @brief Declares whether this engine is eligible for the normal user rotation sequence.
     *        Defaults to true. Returns false for purely event-driven/preemptive engines (e.g. Marquee).
     */
    virtual bool allowRotation() const { return true; }

    /**
     * @brief Declares whether a new frame was rendered during this cycle and the display buffer should be flipped.
     *        Defaults to true. Returns false for engines waiting between frames (e.g. GifEngine during delay intervals)
     *        to prevent double-buffer flickering.
     */
    virtual bool hasNewFrame() const { return true; }

    /**
     * @brief Declares whether the matrix screen should be cleared (fillScreen(0)) by the main loop before rendering.
     *        Defaults to true. Returns false for self-buffering / delta-frame engines (e.g. GifEngine).
     */
    virtual bool needsClear() const { return true; }

    virtual EngineResourceState getResourceState() const { return _resourceState; }
    virtual void setResourceState(EngineResourceState state) { _resourceState = state; }

protected:
    EngineResourceState _resourceState = EngineResourceState::UNINITIALIZED;
};

// =======================================================
// 6. Factory Definition
// =======================================================

using EngineFactory = std::function<std::unique_ptr<IEngine>()>;

struct EngineDescriptor {
    EngineMetadata metadata;
    EngineCapabilities capabilities;
    EngineRequirements requirements;
    ConfigSchema schema;
    EngineFactory factory;
    bool available = true;
    const char* unavailableReason = "";
};

// =======================================================
// 7. Descriptor Handler Interface
// =======================================================

/**
 * @class IEngineDescriptorHandler
 * @brief Interface implemented by engines to declare their metadata, capabilities,
 *        hardware requirements, config schema, and factory constructor.
 */
class IEngineDescriptorHandler {
public:
    virtual ~IEngineDescriptorHandler() = default;
    virtual EngineDescriptor getDescriptor() const = 0;
};

using EngineDescriptorHandler = IEngineDescriptorHandler;

