#pragma once

#include "../../hal/BuildCapabilities.h"
#include <cstddef>
#include <cstdint>
#include <vector>

class IDrawingSurface;

namespace engines {
namespace signs {

static constexpr uint32_t kVsgMagic = 0x31475356U; // "VSG1" LE
static constexpr uint8_t kVsgVersion = 1U;
#if defined(AM_CAP_PSRAM_FEATURES) && (AM_CAP_PSRAM_FEATURES == 0)
static constexpr size_t kVsgMaxFileBytes = 12288U;
static constexpr size_t kVsgMaxLayers = 64U;
static constexpr size_t kVsgMaxTotalVertices = 2600U;
#else
static constexpr size_t kVsgMaxFileBytes = 49152U;
static constexpr size_t kVsgMaxLayers = 128U;
static constexpr size_t kVsgMaxTotalVertices = 8000U;
#endif
static constexpr size_t kVsgMaxCustomFibers = 255U;

enum class SignMode3D : uint8_t {
    Front2D = 0,
    Spin360 = 1,
    Gimbal  = 2,
    Cube4   = 3,
    Auto    = 255
};

enum class SignFiberStyle : uint8_t {
    None      = 0,
    Contour   = 1,
    Starburst = 2,
    Stars     = 3,
    Bulbs     = 4,
    Custom    = 5
};

enum class SignWheelMode : uint8_t {
    Rainbow  = 0,
    Sega     = 1,
    GoldCyan = 2,
    Danmaku  = 3,
    Xbox     = 4,
    Auto     = 255
};

enum SignLayerBits : uint8_t {
    kSignLayerBody  = 1U << 0,
    kSignLayerBox   = 1U << 1,
    kSignLayerNeon  = 1U << 2,
    kSignLayerFiber = 1U << 3,
    kSignLayerSweep = 1U << 4,
    kSignLayersAll  = 0x1FU
};

struct SignPhysicsParams {
    SignMode3D mode3d = SignMode3D::Auto;
    SignWheelMode wheelOverride = SignWheelMode::Auto;
    uint8_t layerMask = kSignLayersAll;
    bool doubleSided = false; // false = rigid 3D single-face (mirrored at 180°), true = double-sided legible both sides
    float fiberSpeed = 1.10f;
    float neonGlow = 1.05f;
    float speed3d = 1.00f;
    float depth3d = 1.00f;
    float gasFlicker = 0.20f;
    float ledBloom = 0.25f;
    float coreIntensity = 1.00f;
    float yawOffset = 0.0f;
    float pitchOffset = 0.0f;
};

struct VsgVertexIso {
    float x;
    float y;
};

struct VsgRingDesc {
    uint16_t startVertex;
    uint16_t vertexCount;
    bool closed;
};

struct VsgLayerDesc {
    uint8_t group;
    bool evenOdd;
    bool strokeOnly;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    float strokeWidthIso;
    uint16_t startRing;
    uint16_t ringCount;
};

struct VsgFiberEmitter {
    float lx;
    float ly;
    float phase;
    uint8_t kind; // 0=contour, 1=burst, 2=star, 3=bulb, 4=custom
};

bool vsgPodReserve(void** ptr, uint16_t* cap, uint16_t elemSize, uint16_t minCap);
bool vsgPodReserveExact(void** ptr, uint16_t* cap, uint16_t elemSize, uint16_t exactCap);
bool vsgPodPush(void** ptr, uint16_t* len, uint16_t* cap, uint16_t elemSize, const void* elem);
void vsgPodFree(void** ptr, uint16_t* len, uint16_t* cap);

template <typename T>
struct VsgPodArray {
    T* ptr = nullptr;
    uint16_t len = 0;
    uint16_t cap = 0;

    VsgPodArray() = default;
    ~VsgPodArray() { clearRelease(); }
    VsgPodArray(const VsgPodArray&) = delete;
    VsgPodArray& operator=(const VsgPodArray&) = delete;

    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    const T& operator[](size_t i) const { return ptr[i]; }
    T& operator[](size_t i) { return ptr[i]; }
    bool reserve(size_t n) { return vsgPodReserve(reinterpret_cast<void**>(&ptr), &cap, sizeof(T), static_cast<uint16_t>(n)); }
    bool reserveExact(size_t n) { return vsgPodReserveExact(reinterpret_cast<void**>(&ptr), &cap, sizeof(T), static_cast<uint16_t>(n)); }
    bool push_back(const T& v) { return vsgPodPush(reinterpret_cast<void**>(&ptr), &len, &cap, sizeof(T), &v); }
    void clearRelease() { vsgPodFree(reinterpret_cast<void**>(&ptr), &len, &cap); }
};

struct DecodedVsgSign {
    bool valid = false;
    bool hasBox = false;
    bool chrome = false;
    SignFiberStyle fiberStyle = SignFiberStyle::None;
    SignWheelMode wheelMode = SignWheelMode::Rainbow;
    SignMode3D default3d = SignMode3D::Front2D;
    float aspect = 2.0f;
    float signHalfW = 1.0f;
    float signHalfH = 0.8f;
    uint16_t neonColor565 = 0x05BF;
    uint16_t boxFill565 = 0xE002;
    uint16_t boxEdge565 = 0x8001;
    uint16_t boxBorder565 = 0xFFFF;
    uint16_t boxRim565 = 0xFFFF;
    uint32_t crc32 = 0;

    VsgPodArray<VsgLayerDesc> layers;
    VsgPodArray<VsgRingDesc> rings;
    VsgPodArray<VsgVertexIso> vertices;
    VsgPodArray<VsgFiberEmitter> fibers;

    DecodedVsgSign() = default;
    ~DecodedVsgSign();
    void clearRelease();
};

struct VsgProjPt {
    float x;
    float y;
};

struct VsgSideQuad {
    float distSq;
    int16_t axQ4, ayQ4, bxQ4, byQ4;
    uint16_t color565;
    uint8_t halfStrokePx;
    uint8_t layerIdx;
};

struct VsgProjFiber {
    int16_t px;
    int16_t py;
    uint16_t phaseQ12;
    uint8_t kind;
    uint8_t wheelMode;
};

struct VsgEdge {
    int32_t xQ16;
    int32_t dxDyQ16;
    uint8_t yStart;
    uint8_t yEnd;
    int8_t dir;
    uint8_t _pad;
};

// Unified compact RGB332 halo propagation color (1 B/px on both esp32dev and ESP32-S3 -> halves cache traffic)
using VsgNearPixel = uint8_t;

struct VsgWorkScratch {
#if defined(AM_CAP_PSRAM_FEATURES) && (AM_CAP_PSRAM_FEATURES == 0)
    // Constrained non-PSRAM esp32dev tier (max 128x32 / 128x64): sizeof(VsgWorkScratch) ~10.1 KB <= 10240 B
    static constexpr size_t kMaxProjPts = 512U;
    static constexpr size_t kMaxRingSpans = 64U;
    static constexpr size_t kMaxSideQuads = 248U;
    static constexpr size_t kMaxEdges = 312U;
    static constexpr size_t kMaxProjFibers = 128U;
    static constexpr size_t kMaxHits = 128U;
    static constexpr size_t kMaxRowWidth = 128U;
    static constexpr size_t kMaxSpanHeight = 128U;
#else
    // ESP32-S3 HD tier (up to 256x64 / 64x256 TATE & host tests): ~24.8 KB in internal SRAM
    // Note: 640 * sizeof(VsgSideQuad) (10 KB) <= 1024 * sizeof(VsgEdge) (12 KB), so raising kMaxSideQuads costs 0 extra RAM.
    static constexpr size_t kMaxProjPts = 1024U;
    static constexpr size_t kMaxRingSpans = 96U;
    static constexpr size_t kMaxSideQuads = 640U;
    static constexpr size_t kMaxEdges = 1024U;
    static constexpr size_t kMaxProjFibers = 256U;
    static constexpr size_t kMaxHits = 128U;
    static constexpr size_t kMaxRowWidth = 256U;
    static constexpr size_t kMaxSpanHeight = 256U;
#endif

    VsgProjPt projPts[kMaxProjPts];
    uint16_t ringStart[kMaxRingSpans];
    uint16_t ringCount[kMaxRingSpans];
    uint8_t ringClosed[kMaxRingSpans];
    // `sideQuads` (Spin360 sorting) and `edges` (AET polygon fill on S3) never overlap in lifetime -> zero extra RAM!
    union {
        VsgSideQuad sideQuads[kMaxSideQuads];
#if !defined(HARDWARE_PROFILE_ESP32_DEV)
        VsgEdge edges[kMaxEdges];
#endif
    } work;
    VsgProjFiber projFibers[kMaxProjFibers];
    // Packed Q16.16 X intersection with winding direction in bit 0 (1 = +1, 0 = -1)
    int32_t xHits[kMaxHits];
#if !defined(HARDWARE_PROFILE_ESP32_DEV)
    int16_t quadMinX[kMaxSpanHeight];
    int16_t quadMaxX[kMaxSpanHeight];
#endif
    uint16_t outRow[kMaxRowWidth];
};

/**
 * @class VsgFrameWorkspace
 * @brief Pre-allocated zero-hot-path-allocation scratch buffers with 1-bit glyph coverage (`m_litBits`)
 *        and adaptive Half-Res (`W/2 x H/2`) Chamfer neon EDT on HD panels (`256x64` -> `128x32` = `8 KB`
 *        fitting entirely inside ESP32-S3's 32 KB L1 DCache). On ESP32-S3, prioritizes 0-wait-state
 *        Internal SRAM with graceful PSRAM fallback to eliminate Octal-PSRAM cache thrashing.
 */
class VsgFrameWorkspace {
public:
    VsgFrameWorkspace() = default;
    ~VsgFrameWorkspace() { release(); }

    VsgFrameWorkspace(const VsgFrameWorkspace&) = delete;
    VsgFrameWorkspace& operator=(const VsgFrameWorkspace&) = delete;

    bool ensure(uint16_t w, uint16_t h, bool preferPsram);
    void release();

    uint16_t width() const { return m_w; }
    uint16_t height() const { return m_h; }
    uint16_t haloWidth() const { return m_haloW; }
    uint16_t haloHeight() const { return m_haloH; }
    uint8_t haloShift() const { return m_haloShift; }
    bool ready() const {
        return m_body565 != nullptr && m_litBits != nullptr &&
               m_nearCol != nullptr && m_distQ2 != nullptr && m_scratch != nullptr;
    }

    uint16_t* body565() { return m_body565; }
    uint8_t* litBits() { return m_litBits; }
    VsgNearPixel* nearCol() { return m_nearCol; }
    uint8_t* distQ2() { return m_distQ2; }
    VsgWorkScratch* scratch() { return m_scratch; }

private:
    uint16_t m_w = 0;
    uint16_t m_h = 0;
    uint16_t m_haloW = 0;
    uint16_t m_haloH = 0;
    uint8_t m_haloShift = 0;
    uint16_t* m_body565 = nullptr;
    uint8_t* m_litBits = nullptr;
    VsgNearPixel* m_nearCol = nullptr;
    uint8_t* m_distQ2 = nullptr;
    VsgWorkScratch* m_scratch = nullptr;
};

uint32_t updateVsgCrc32(uint32_t crcState, const uint8_t* data, size_t len);
uint32_t computeVsgCrc32(const uint8_t* data, size_t len);
bool validateVsgHeader24(const uint8_t hdr[24]);
bool validateVsgHeaderAndCrc(const uint8_t* data, size_t len, uint32_t* outCrc = nullptr);
bool decodeVsgBinary(const uint8_t* data, size_t len, DecodedVsgSign& outSign);

SignMode3D parseSignMode3D(const char* str);
const char* signMode3DToStr(SignMode3D mode);
SignWheelMode parseSignWheelMode(const char* str);
const char* signWheelModeToStr(SignWheelMode mode);

/**
 * @brief Renders one real-time 60 FPS vector sign frame into `surface` with ZERO dynamic allocation.
 *        Supports 2D Front, 3D 360° Spin (monolithic solid-block extrusion), 3D Gimbal, and
 *        4-face Akihabara Rooftop Cube (`cubeFaces[0..3]`), plus Chamfer/EDT gas neon halo,
 *        dichroic fiber-optic wheel, starter ballast micro-flicker, CPS chrome sweep, and SMD LED bloom.
 */
void renderVsgVectorFrame(
    IDrawingSurface* surface,
    VsgFrameWorkspace& ws,
    const DecodedVsgSign& primarySign,
    const DecodedVsgSign* const cubeFaces[4],
    uint8_t cubeFaceCount,
    const SignPhysicsParams& params,
    float autoPhaseSec,
    float nowSec,
    uint32_t elapsedIgnitionMs
);

} // namespace signs
} // namespace engines
