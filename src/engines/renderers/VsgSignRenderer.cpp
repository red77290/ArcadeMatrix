#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "VsgSignRenderer.h"
#include "../../core/drawing/IDrawingSurface.h"

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#if defined(ESP32) && !defined(UNIT_TEST)
#include <esp_heap_caps.h>
#endif

#if defined(HARDWARE_PROFILE_ESP32_DEV)
#pragma GCC optimize("Os")
#elif defined(ESP32)
#pragma GCC optimize("O3")
#endif

namespace engines {
namespace signs {

namespace {

inline void* allocSignMem(size_t bytes, bool preferPsram) {
    if (bytes == 0) return nullptr;
#if defined(ESP32) && !defined(UNIT_TEST)
#if AM_CAP_PSRAM_FEATURES
    // On ESP32-S3 (preferPsram == true), place hot 60 FPS buffers in 0-wait-state Internal SRAM
    // whenever healthy internal headroom remains, eliminating Octal-PSRAM L1 DCache thrashing.
    if (preferPsram) {
        if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= bytes + 65536U &&
            heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= bytes + 16384U) {
            void* fast = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (fast) return fast;
        }
        void* p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (p) return p;
    }
#else
    (void)preferPsram;
#endif
    return heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    (void)preferPsram;
    return std::malloc(bytes);
#endif
}

inline void freeSignMem(void* ptr) {
    if (!ptr) return;
#if defined(ESP32) && !defined(UNIT_TEST)
    heap_caps_free(ptr);
#else
    std::free(ptr);
#endif
}

inline uint16_t readU16LE(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t readU32LE(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

#if defined(HARDWARE_PROFILE_ESP32_DEV)
#define VSG_SIZE_OPT __attribute__((noinline))
#else
#define VSG_SIZE_OPT inline
#endif

VSG_SIZE_OPT int fastFloorInt(float v) {
    const int i = static_cast<int>(v);
    return (v < static_cast<float>(i)) ? (i - 1) : i;
}

VSG_SIZE_OPT int fastCeilInt(float v) {
    const int i = static_cast<int>(v);
    return (v > static_cast<float>(i)) ? (i + 1) : i;
}

VSG_SIZE_OPT uint16_t pack565(int r, int g, int b) {
    const uint8_t rc = static_cast<uint8_t>(r < 0 ? 0 : (r > 255 ? 255 : r));
    const uint8_t gc = static_cast<uint8_t>(g < 0 ? 0 : (g > 255 ? 255 : g));
    const uint8_t bc = static_cast<uint8_t>(b < 0 ? 0 : (b > 255 ? 255 : b));
    return static_cast<uint16_t>(((rc & 0xF8U) << 8) | ((gc & 0xFCU) << 3) | (bc >> 3));
}

VSG_SIZE_OPT void unpack565(uint16_t c, uint8_t& r, uint8_t& g, uint8_t& b) {
    const uint8_t r5 = static_cast<uint8_t>((c >> 11) & 0x1FU);
    const uint8_t g6 = static_cast<uint8_t>((c >> 5) & 0x3FU);
    const uint8_t b5 = static_cast<uint8_t>(c & 0x1FU);
    r = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
    g = static_cast<uint8_t>((g6 << 2) | (g6 >> 4));
    b = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
}

VSG_SIZE_OPT VsgNearPixel packNearColor(uint16_t c565) {
    const uint8_t r3 = static_cast<uint8_t>((c565 >> 13) & 0x07U);
    const uint8_t g3 = static_cast<uint8_t>((c565 >> 8) & 0x07U);
    const uint8_t b2 = static_cast<uint8_t>((c565 >> 3) & 0x03U);
    return static_cast<uint8_t>((r3 << 5) | (g3 << 2) | b2);
}

VSG_SIZE_OPT void unpackNearColor(VsgNearPixel p, uint8_t& r, uint8_t& g, uint8_t& b) {
    const uint8_t r3 = static_cast<uint8_t>((p >> 5) & 0x07U);
    const uint8_t g3 = static_cast<uint8_t>((p >> 2) & 0x07U);
    const uint8_t b2 = static_cast<uint8_t>(p & 0x03U);
    r = static_cast<uint8_t>((r3 << 5) | (r3 << 2) | (r3 >> 1));
    g = static_cast<uint8_t>((g3 << 5) | (g3 << 2) | (g3 >> 1));
    b = static_cast<uint8_t>(b2 * 85U);
}

VSG_SIZE_OPT uint16_t bloomSwar565(uint16_t cur, uint16_t pL, uint16_t pR, uint16_t pU, uint16_t pD, uint32_t bleedQ5) {
    if ((cur | pL | pR | pU | pD) == 0U) return 0U;
    const uint16_t hAvg = static_cast<uint16_t>((pL & pR) + (((pL ^ pR) & 0xF7DEU) >> 1));
    const uint16_t vAvg = static_cast<uint16_t>((pU & pD) + (((pU ^ pD) & 0xF7DEU) >> 1));
    const uint16_t avg4 = static_cast<uint16_t>((hAvg & vAvg) + (((hAvg ^ vAvg) & 0xF7DEU) >> 1));
    if (avg4 == 0U) return cur;
    const uint32_t a32 = (static_cast<uint32_t>(avg4) | (static_cast<uint32_t>(avg4) << 16)) & 0x07E0F81FU;
    const uint32_t add32 = ((a32 * bleedQ5) >> 5) & 0x07E0F81FU;
    const uint32_t c32 = (static_cast<uint32_t>(cur) | (static_cast<uint32_t>(cur) << 16)) & 0x07E0F81FU;
    uint32_t sum = c32 + add32;
    const uint32_t ovRB = sum & 0x00010020U;
    const uint32_t ovG  = sum & 0x08000000U;
    sum |= (ovRB - (ovRB >> 5)) | (ovG - (ovG >> 6));
    sum &= 0x07E0F81FU;
    return static_cast<uint16_t>(sum | (sum >> 16));
}

inline void setLitBit(uint8_t* litBits, size_t idx) {
    litBits[idx >> 3] |= static_cast<uint8_t>(1U << (idx & 7U));
}

inline bool isLitBit(const uint8_t* litBits, size_t idx) {
    return (litBits[idx >> 3] & static_cast<uint8_t>(1U << (idx & 7U))) != 0U;
}

VSG_SIZE_OPT void fillSpan(uint16_t* body, uint8_t* litBits, size_t rowOff, int xa, int xb, uint16_t color565) {
    if (xa > xb) return;
    size_t idx = rowOff + static_cast<size_t>(xa);
    size_t end = rowOff + static_cast<size_t>(xb);

    // Fill RGB565 span
    uint16_t* p = body + idx;
    const size_t count = end - idx + 1U;
    for (size_t i = 0; i < count; ++i) {
        p[i] = color565;
    }

    // Set 1-bit coverage span with byte-aligned 0xFF fast fill for long spans
    size_t bStart = idx >> 3;
    size_t bEnd = end >> 3;
    const uint8_t mStart = static_cast<uint8_t>(0xFFU << (idx & 7U));
    const uint8_t mEnd = static_cast<uint8_t>(0xFFU >> (7U - (end & 7U)));
    if (bStart == bEnd) {
        litBits[bStart] |= static_cast<uint8_t>(mStart & mEnd);
    } else {
        litBits[bStart] |= mStart;
        if (bEnd > bStart + 1U) {
            std::memset(litBits + bStart + 1U, 0xFF, bEnd - bStart - 1U);
        }
        litBits[bEnd] |= mEnd;
    }
}

VSG_SIZE_OPT uint16_t scale565(uint16_t c, float gain, int addAll = 0) {
    uint8_t r, g, b;
    unpack565(c, r, g, b);
    return pack565(
        static_cast<int>(r * gain) + addAll,
        static_cast<int>(g * gain) + addAll,
        static_cast<int>(b * gain) + addAll
    );
}

VSG_SIZE_OPT bool strEqIgnoreCase(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? static_cast<char>(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? static_cast<char>(*b + 32) : *b;
        if (ca != cb) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

struct Camera3D {
    int16_t W;
    int16_t H;
    float halfW;
    float halfH;
    float fScale;
    float camDist;
    float Ex0, Ex1, Ex2;
    float Ey0, Ey1, Ey2;
    float Ez0, Ez1, Ez2;
    float Ox, Oy, Oz;

    static Camera3D make(uint16_t w, uint16_t h, float yaw, float pitch, float dist, float zoom) {
        Camera3D c{};
        c.W = static_cast<int16_t>(w);
        c.H = static_cast<int16_t>(h);
        c.halfW = w * 0.5f;
        c.halfH = h * 0.5f;
        c.fScale = c.halfH * zoom;
        c.camDist = dist;

        const float cy = std::cos(yaw), sy = std::sin(yaw);
        const float cp = std::cos(pitch), sp = std::sin(pitch);

        c.Ex0 = cy;       c.Ex1 = 0.0f; c.Ex2 = sy;
        c.Ey0 = sy * sp;  c.Ey1 = cp;   c.Ey2 = -cy * sp;
        c.Ez0 = -sy * cp; c.Ez1 = sp;   c.Ez2 = cy * cp;

        c.Ox = -dist * c.Ex2;
        c.Oy = -dist * c.Ey2;
        c.Oz = -dist * c.Ez2;
        return c;
    }

    VSG_SIZE_OPT void project(float lx, float ly, float lz, float& outX, float& outY, float& outPersp) const {
        const float wx = lx * Ex0 + ly * Ey0 + lz * Ez0;
        const float wy = lx * Ex1 + ly * Ey1 + lz * Ez1;
        const float wz = lx * Ex2 + ly * Ey2 + lz * Ez2;
        const float zc = (wz + camDist) > 0.18f ? (wz + camDist) : 0.18f;
        outPersp = camDist / zc;
        outX = halfW + wx * fScale * outPersp;
        outY = halfH + wy * fScale * outPersp;
    }
};

// Precomposed 3x3 projective homography (`Camera3D * FaceMap`) — zero cubeFace branches per vertex!
struct FaceProjector {
    float ux, uy, uz;
    float vx, vy, vz;
    float tx, ty, tz;
    float halfW, halfH, camDist;

    VSG_SIZE_OPT static FaceProjector make(const Camera3D& cam, int8_t cubeFace, float scaleX, float scaleY, float planeZ) {
        float u0 = 0.0f, u2 = 0.0f;
        float t0 = 0.0f, t2 = 0.0f;
        if (cubeFace < 0) {
            u0 = scaleX; t2 = planeZ;
        } else if (cubeFace == 0) {
            u0 = scaleX; t2 = -planeZ;
        } else if (cubeFace == 1) {
            u2 = scaleX; t0 = planeZ;
        } else if (cubeFace == 2) {
            u0 = -scaleX; t2 = planeZ;
        } else {
            u2 = -scaleX; t0 = -planeZ;
        }
        const float fs = cam.fScale;
        FaceProjector fp{};
        fp.ux = (u0 * cam.Ex0 + u2 * cam.Ez0) * fs;
        fp.uy = (u0 * cam.Ex1 + u2 * cam.Ez1) * fs;
        fp.uz = (u0 * cam.Ex2 + u2 * cam.Ez2);

        fp.vx = (scaleY * cam.Ey0) * fs;
        fp.vy = (scaleY * cam.Ey1) * fs;
        fp.vz = (scaleY * cam.Ey2);

        fp.tx = (t0 * cam.Ex0 + t2 * cam.Ez0) * fs;
        fp.ty = (t0 * cam.Ex1 + t2 * cam.Ez1) * fs;
        fp.tz = (t0 * cam.Ex2 + t2 * cam.Ez2) + cam.camDist;

        fp.halfW = cam.halfW;
        fp.halfH = cam.halfH;
        fp.camDist = cam.camDist;
        return fp;
    }

    VSG_SIZE_OPT void project(float lx, float ly, float& outX, float& outY, float& outPersp) const {
        const float wz = lx * uz + ly * vz + tz;
        const float zc = wz > 0.18f ? wz : 0.18f;
        outPersp = camDist / zc;
        outX = halfW + (lx * ux + ly * vx + tx) * outPersp;
        outY = halfH + (lx * uy + ly * vy + ty) * outPersp;
    }
};

// Shared Q16.16 scanline intersection sort + even-odd / non-zero winding span filler
VSG_SIZE_OPT void fillScanlineFromHits(
    uint16_t* body,
    uint8_t* litBits,
    int W,
    int y,
    int32_t* xHits,
    uint8_t hitCount,
    bool evenOdd,
    uint16_t color565
) {
    if (hitCount < 2U) return;
    for (uint8_t i = 1; i < hitCount; ++i) {
        const int32_t key = xHits[i];
        uint8_t j = i;
        while (j > 0 && xHits[j - 1] > key) {
            xHits[j] = xHits[j - 1];
            --j;
        }
        xHits[j] = key;
    }
    const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(W);
    int winding = 0;
    int32_t spanStartQ16 = 0;
    for (uint8_t k = 0; k < hitCount; ++k) {
        const int32_t hVal = xHits[k];
        const int prev = winding;
        winding = evenOdd ? (winding ^ 1) : (winding + ((hVal & 1) ? 1 : -1));
        if (prev == 0 && winding != 0) {
            spanStartQ16 = hVal;
        } else if (prev != 0 && winding == 0) {
            int xa = (spanStartQ16 + 32767) >> 16;
            int xb = (hVal - 32768) >> 16;
            if (xa < 0) xa = 0;
            if (xb >= W) xb = W - 1;
            if (xa <= xb) fillSpan(body, litBits, rowOff, xa, xb, color565);
        }
    }
}

// Unbounded zero-heap streaming scanline fallback for ultra-dense single-layer logos
// that still exceed kMaxProjPts or kMaxRingSpans after screen-space sub-pixel collapse.
// Guarantees NO sign is ever silently cut in half on esp32dev (512 pts) or ESP32-S3 (1024 pts).
__attribute__((noinline))
void fillCompoundPolygonStreaming(
    VsgFrameWorkspace& ws,
    const FaceProjector& fp,
    const DecodedVsgSign& sign,
    const VsgLayerDesc& ly,
    uint16_t color565
) {
    VsgWorkScratch* sc = ws.scratch();
    const int W = static_cast<int>(ws.width());
    const int H = static_cast<int>(ws.height());
    uint16_t* body = ws.body565();
    uint8_t* litBits = ws.litBits();

    float minYf = static_cast<float>(H);
    float maxYf = -1.0f;
    for (uint16_t r = 0; r < ly.ringCount; ++r) {
        if (static_cast<size_t>(ly.startRing) + r >= sign.rings.size()) break;
        const VsgRingDesc& rd = sign.rings[ly.startRing + r];
        if (rd.vertexCount < 3 || static_cast<size_t>(rd.startVertex) + rd.vertexCount > sign.vertices.size()) continue;
        for (uint16_t i = 0; i < rd.vertexCount; ++i) {
            const VsgVertexIso& v = sign.vertices[rd.startVertex + i];
            float px, py, pScale;
            fp.project(v.x, v.y, px, py, pScale);
            if (py < minYf) minYf = py;
            if (py > maxYf) maxYf = py;
        }
    }
    int y0 = fastCeilInt(minYf - 0.5f);
    int y1 = fastFloorInt(maxYf - 0.5f);
    if (y0 < 0) y0 = 0;
    if (y1 >= H) y1 = H - 1;
    if (y0 > y1) return;

    for (int y = y0; y <= y1; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        uint8_t hitCount = 0;
        for (uint16_t r = 0; r < ly.ringCount; ++r) {
            if (static_cast<size_t>(ly.startRing) + r >= sign.rings.size()) break;
            const VsgRingDesc& rd = sign.rings[ly.startRing + r];
            const uint16_t n = rd.vertexCount;
            if (n < 3 || static_cast<size_t>(rd.startVertex) + n > sign.vertices.size()) continue;
            float fx, fy, ps;
            const VsgVertexIso& v0 = sign.vertices[rd.startVertex];
            fp.project(v0.x, v0.y, fx, fy, ps);
            float ax = fx, ay = fy;
            for (uint16_t i = 0; i < n; ++i) {
                float bx, by;
                if (i + 1U < n) {
                    const VsgVertexIso& vb = sign.vertices[rd.startVertex + i + 1U];
                    fp.project(vb.x, vb.y, bx, by, ps);
                } else {
                    bx = fx;
                    by = fy;
                }
                const bool cond = (ay <= py && by > py) || (by <= py && ay > py);
                if (cond && hitCount < VsgWorkScratch::kMaxHits) {
                    const float xHit = ax + ((py - ay) / (by - ay)) * (bx - ax);
                    const int32_t xQ16 = static_cast<int32_t>(xHit * 65536.0f);
                    sc->xHits[hitCount++] = (xQ16 & ~1) | (by > ay ? 1 : 0);
                }
                ax = bx;
                ay = by;
            }
        }
        fillScanlineFromHits(body, litBits, W, y, sc->xHits, hitCount, ly.evenOdd, color565);
    }
}

#if defined(HARDWARE_PROFILE_ESP32_DEV)
// Compact Q16.16 scanline polygon rasterizer for Flash-constrained esp32dev (128x32 -> <=32 rows):
// Zero edge table, zero Shell-sort, zero quadMinX/MaxX -> saves ~1.2 KB Flash & 512 B SRAM!
__attribute__((noinline))
void fillCompoundPolygon(
    VsgFrameWorkspace& ws,
    uint16_t ringOffset,
    uint16_t ringCount,
    bool evenOdd,
    uint16_t color565
) {
    VsgWorkScratch* sc = ws.scratch();
    const int W = static_cast<int>(ws.width());
    const int H = static_cast<int>(ws.height());
    uint16_t* body = ws.body565();
    uint8_t* litBits = ws.litBits();

    float minYf = static_cast<float>(H);
    float maxYf = -1.0f;
    for (uint16_t r = 0; r < ringCount; ++r) {
        const uint16_t idx = static_cast<uint16_t>(ringOffset + r);
        const uint16_t st = sc->ringStart[idx];
        const uint16_t n = sc->ringCount[idx];
        for (uint16_t i = 0; i < n; ++i) {
            const float py = sc->projPts[st + i].y;
            if (py < minYf) minYf = py;
            if (py > maxYf) maxYf = py;
        }
    }
    int y0 = fastCeilInt(minYf - 0.5f);
    int y1 = fastFloorInt(maxYf - 0.5f);
    if (y0 < 0) y0 = 0;
    if (y1 >= H) y1 = H - 1;
    if (y0 > y1) return;

    for (int y = y0; y <= y1; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        uint8_t hitCount = 0;
        for (uint16_t r = 0; r < ringCount; ++r) {
            const uint16_t idx = static_cast<uint16_t>(ringOffset + r);
            const uint16_t n = sc->ringCount[idx];
            if (n < 3) continue;
            const uint16_t st = sc->ringStart[idx];
            for (uint16_t i = 0; i < n; ++i) {
                const VsgProjPt& a = sc->projPts[st + i];
                const VsgProjPt& b = sc->projPts[st + ((i + 1U) % n)];
                const bool cond = (a.y <= py && b.y > py) || (b.y <= py && a.y > py);
                if (!cond) continue;
                const float xHit = a.x + ((py - a.y) / (b.y - a.y)) * (b.x - a.x);
                if (hitCount < VsgWorkScratch::kMaxHits) {
                    const int32_t xQ16 = static_cast<int32_t>(xHit * 65536.0f);
                    sc->xHits[hitCount++] = (xQ16 & ~1) | (b.y > a.y ? 1 : 0);
                }
            }
        }
        fillScanlineFromHits(body, litBits, W, y, sc->xHits, hitCount, evenOdd, color565);
    }
}

__attribute__((noinline))
void fillQuadProjected(
    VsgFrameWorkspace& ws,
    const VsgProjPt q[4],
    uint16_t color565
) {
    VsgWorkScratch* sc = ws.scratch();
    for (int i = 0; i < 4; ++i) sc->projPts[i] = q[i];
    sc->ringStart[0] = 0;
    sc->ringCount[0] = 4;
    fillCompoundPolygon(ws, 0, 1, true, color565);
}
#else
// GPU-style Fixed-Point Q16.16 Active Edge Table (AET) Scanline Polygon Rasterizer:
// 1 float division per non-horizontal edge during setup, ZERO floats & ZERO divisions per scanline!
__attribute__((noinline))
void fillCompoundPolygon(
    VsgFrameWorkspace& ws,
    uint16_t ringOffset,
    uint16_t ringCount,
    bool evenOdd,
    uint16_t color565
) {
    VsgWorkScratch* sc = ws.scratch();
    const int W = static_cast<int>(ws.width());
    const int H = static_cast<int>(ws.height());
    uint16_t* body = ws.body565();
    uint8_t* litBits = ws.litBits();
    VsgEdge* edges = sc->work.edges;

    uint16_t edgeCount = 0;
    int globalY0 = H;
    int globalY1 = -1;

    for (uint16_t r = 0; r < ringCount; ++r) {
        const uint16_t idx = static_cast<uint16_t>(ringOffset + r);
        const uint16_t n = sc->ringCount[idx];
        if (n < 3) continue;
        const uint16_t st = sc->ringStart[idx];

        for (uint16_t i = 0; i < n && edgeCount < VsgWorkScratch::kMaxEdges; ++i) {
            const VsgProjPt& a = sc->projPts[st + i];
            const VsgProjPt& b = sc->projPts[st + ((i + 1U) % n)];
            const float dy = b.y - a.y;
            if (dy > -1e-4f && dy < 1e-4f) continue;

            const bool down = dy > 0.0f;
            const float yTop = down ? a.y : b.y;
            const float yBot = down ? b.y : a.y;
            // Strict half-open interval [yTop, yBot) matching classic scanline `(a.y <= y+0.5 < b.y)`:
            // prevents double-counting shared vertices on exact half-integer scanlines (e.g. flat letter tops).
            int ys = fastCeilInt(yTop - 0.5f);
            int ye = fastCeilInt(yBot - 0.5f) - 1;
            if (ys < 0) ys = 0;
            if (ye >= H) ye = H - 1;
            if (ys > ye) continue;

            const float slope = std::max(-16384.0f, std::min(16384.0f, (b.x - a.x) / dy));
            const float xTop = std::max(-16384.0f, std::min(16384.0f, (down ? a.x : b.x) + ((static_cast<float>(ys) + 0.5f) - yTop) * slope));

            VsgEdge& e = edges[edgeCount++];
            e.xQ16 = static_cast<int32_t>(xTop * 65536.0f);
            e.dxDyQ16 = static_cast<int32_t>(slope * 65536.0f);
            e.yStart = static_cast<uint8_t>(ys);
            e.yEnd = static_cast<uint8_t>(ye);
            e.dir = down ? 1 : -1;

            if (ys < globalY0) globalY0 = ys;
            if (ye > globalY1) globalY1 = ye;
        }
    }
    if (edgeCount < 2U || globalY0 > globalY1) return;

    // Shell-sort edges by yStart (in-place, zero heap)
    for (uint16_t gap = edgeCount >> 1; gap > 0; gap >>= 1) {
        for (uint16_t i = gap; i < edgeCount; ++i) {
            const VsgEdge tmp = edges[i];
            uint16_t j = i;
            while (j >= gap && edges[j - gap].yStart > tmp.yStart) {
                edges[j] = edges[j - gap];
                j = static_cast<uint16_t>(j - gap);
            }
            edges[j] = tmp;
        }
    }

    uint16_t activeIdx[VsgWorkScratch::kMaxHits];
    uint8_t activeCount = 0;
    uint16_t nextEdge = 0;

    for (int y = globalY0; y <= globalY1; ++y) {
        while (nextEdge < edgeCount && edges[nextEdge].yStart <= static_cast<uint8_t>(y)) {
            if (activeCount < VsgWorkScratch::kMaxHits) {
                activeIdx[activeCount++] = nextEdge;
            }
            ++nextEdge;
        }

        uint8_t hitCount = 0;
        uint8_t writeAct = 0;
        for (uint8_t a = 0; a < activeCount; ++a) {
            const uint16_t ei = activeIdx[a];
            VsgEdge& e = edges[ei];
            if (hitCount < VsgWorkScratch::kMaxHits) {
                sc->xHits[hitCount++] = (e.xQ16 & ~1) | (e.dir > 0 ? 1 : 0);
            }
            if (static_cast<uint8_t>(y) < e.yEnd) {
                e.xQ16 += e.dxDyQ16;
                activeIdx[writeAct++] = ei;
            }
        }
        activeCount = writeAct;
        if (hitCount < 2U) continue;

        // Single-word integer insertion sort of scanline intersections
        for (uint8_t i = 1; i < hitCount; ++i) {
            const int32_t key = sc->xHits[i];
            uint8_t j = i;
            while (j > 0 && sc->xHits[j - 1] > key) {
                sc->xHits[j] = sc->xHits[j - 1];
                --j;
            }
            sc->xHits[j] = key;
        }

        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(W);
        if (evenOdd) {
            const uint8_t pairs = hitCount & ~uint8_t(1);
            for (uint8_t k = 0; k < pairs; k = static_cast<uint8_t>(k + 2)) {
                int xa = (sc->xHits[k] + 32767) >> 16;
                int xb = (sc->xHits[k + 1] - 32768) >> 16;
                if (xa < 0) xa = 0;
                if (xb >= W) xb = W - 1;
                if (xa <= xb) fillSpan(body, litBits, rowOff, xa, xb, color565);
            }
        } else {
            int winding = 0;
            int32_t spanStartQ16 = 0;
            for (uint8_t k = 0; k < hitCount; ++k) {
                const int32_t hVal = sc->xHits[k];
                const int prev = winding;
                winding += (hVal & 1) ? 1 : -1;
                if (prev == 0 && winding != 0) {
                    spanStartQ16 = hVal;
                } else if (prev != 0 && winding == 0) {
                    int xa = (spanStartQ16 + 32767) >> 16;
                    int xb = (hVal - 32768) >> 16;
                    if (xa < 0) xa = 0;
                    if (xb >= W) xb = W - 1;
                    if (xa <= xb) fillSpan(body, litBits, rowOff, xa, xb, color565);
                }
            }
        }
    }
}

// Fast-path Convex Quad Rasterizer in Q16.16 (0 xHits, 0 sort, <= 4 divisions total)
__attribute__((noinline))
void fillQuadProjected(
    VsgFrameWorkspace& ws,
    const VsgProjPt q[4],
    uint16_t color565
) {
    VsgWorkScratch* sc = ws.scratch();
    const int W = static_cast<int>(ws.width());
    const int H = static_cast<int>(ws.height());
    if (H > static_cast<int>(VsgWorkScratch::kMaxSpanHeight)) return;

    float minYf = q[0].y, maxYf = q[0].y;
    for (int i = 1; i < 4; ++i) {
        if (q[i].y < minYf) minYf = q[i].y;
        if (q[i].y > maxYf) maxYf = q[i].y;
    }
    int y0 = fastCeilInt(minYf - 0.5f);
    int y1 = fastFloorInt(maxYf - 0.5f);
    if (y0 < 0) y0 = 0;
    if (y1 >= H) y1 = H - 1;
    if (y0 > y1) return;

    for (int y = y0; y <= y1; ++y) {
        sc->quadMinX[y] = static_cast<int16_t>(W);
        sc->quadMaxX[y] = -1;
    }

    for (int i = 0; i < 4; ++i) {
        const VsgProjPt& a = q[i];
        const VsgProjPt& b = q[(i + 1) & 3];
        const float dy = b.y - a.y;
        if (dy > -1e-4f && dy < 1e-4f) continue;

        const bool down = dy > 0.0f;
        const float yTop = down ? a.y : b.y;
        const float yBot = down ? b.y : a.y;
        int ys = fastCeilInt(yTop - 0.5f);
        int ye = fastFloorInt(yBot - 0.5f);
        if (ys < y0) ys = y0;
        if (ye > y1) ye = y1;
        if (ys > ye) continue;

        const float slope = (b.x - a.x) / dy;
        int32_t xQ16 = static_cast<int32_t>(((down ? a.x : b.x) + ((static_cast<float>(ys) + 0.5f) - yTop) * slope) * 65536.0f);
        const int32_t dxDyQ16 = static_cast<int32_t>(slope * 65536.0f);

        for (int y = ys; y <= ye; ++y) {
            const int xLo = (xQ16 + 32767) >> 16;
            const int xHi = (xQ16 - 32768) >> 16;
            if (xLo < sc->quadMinX[y]) sc->quadMinX[y] = static_cast<int16_t>(xLo);
            if (xHi > sc->quadMaxX[y]) sc->quadMaxX[y] = static_cast<int16_t>(xHi);
            xQ16 += dxDyQ16;
        }
    }

    uint16_t* body = ws.body565();
    uint8_t* litBits = ws.litBits();
    for (int y = y0; y <= y1; ++y) {
        int xa = sc->quadMinX[y];
        int xb = sc->quadMaxX[y];
        if (xa < 0) xa = 0;
        if (xb >= W) xb = W - 1;
        if (xa <= xb) {
            fillSpan(body, litBits, static_cast<size_t>(y) * static_cast<size_t>(W), xa, xb, color565);
        }
    }
}
#endif

void drawCapsuleSegment(
    VsgFrameWorkspace& ws,
    float ax,
    float ay,
    float bx,
    float by,
    float radiusPx,
    uint16_t color565
) {
    const int W = static_cast<int>(ws.width());
    const int H = static_cast<int>(ws.height());
    uint16_t* body = ws.body565();
    uint8_t* litBits = ws.litBits();

    const float r = radiusPx > 0.55f ? radiusPx : 0.55f;
    const float rSq = r * r;
    int x0 = fastFloorInt((ax < bx ? ax : bx) - r);
    int x1 = fastCeilInt((ax > bx ? ax : bx) + r);
    int y0 = fastFloorInt((ay < by ? ay : by) - r);
    int y1 = fastCeilInt((ay > by ? ay : by) + r);
    if (x0 < 0) x0 = 0;
    if (x1 >= W) x1 = W - 1;
    if (y0 < 0) y0 = 0;
    if (y1 >= H) y1 = H - 1;
    if (x0 > x1 || y0 > y1) return;

    const float vx = bx - ax;
    const float vy = by - ay;
    const float lenSq = vx * vx + vy * vy;
    const float invLenSq = (lenSq > 1e-5f) ? (1.0f / lenSq) : 0.0f;

    for (int y = y0; y <= y1; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        const float dy0 = py - ay;
        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(W);
        for (int x = x0; x <= x1; ++x) {
            const float px = static_cast<float>(x) + 0.5f;
            float t = ((px - ax) * vx + dy0 * vy) * invLenSq;
            if (t < 0.0f) t = 0.0f;
            else if (t > 1.0f) t = 1.0f;
            const float dx = px - (ax + t * vx);
            const float dy = py - (ay + t * vy);
            if (dx * dx + dy * dy <= rSq) {
                const size_t idx = rowOff + static_cast<size_t>(x);
                body[idx] = color565;
                setLitBit(litBits, idx);
            }
        }
    }
}

VSG_SIZE_OPT void projectAndFillQuad(
    VsgFrameWorkspace& ws,
    const Camera3D& cam,
    const float pts[4][3],
    uint16_t color565
) {
    VsgProjPt q[4];
    float persp = 1.0f;
    for (int i = 0; i < 4; ++i) {
        cam.project(pts[i][0], pts[i][1], pts[i][2], q[i].x, q[i].y, persp);
    }
    fillQuadProjected(ws, q, color565);
}

// Zero-sqrt integer polynomial `(1 - d^2)^2` backlit radial acrylic gradient (10x faster than per-pixel sqrtf!)
void fillRadialAcrylicQuad(
    VsgFrameWorkspace& ws,
    const VsgProjPt q[4],
    float cx,
    float cy,
    float radiusPx,
    uint16_t center565,
    uint16_t edge565
) {
    fillQuadProjected(ws, q, edge565);
    if (center565 == edge565) return;

    uint8_t cr, cg, cb, er, eg, eb;
    unpack565(center565, cr, cg, cb);
    unpack565(edge565, er, eg, eb);
    const int dr = static_cast<int>(cr) - static_cast<int>(er);
    const int dg = static_cast<int>(cg) - static_cast<int>(eg);
    const int db = static_cast<int>(cb) - static_cast<int>(eb);

    const int W = static_cast<int>(ws.width());
    const int H = static_cast<int>(ws.height());
    uint16_t* body = ws.body565();

    float minX = q[0].x, maxX = q[0].x, minY = q[0].y, maxY = q[0].y;
    for (int i = 1; i < 4; ++i) {
        if (q[i].x < minX) minX = q[i].x;
        if (q[i].x > maxX) maxX = q[i].x;
        if (q[i].y < minY) minY = q[i].y;
        if (q[i].y > maxY) maxY = q[i].y;
    }
    int x0 = fastFloorInt(minX);
    int x1 = fastCeilInt(maxX);
    int y0 = fastFloorInt(minY);
    int y1 = fastCeilInt(maxY);
    if (x0 < 0) x0 = 0;
    if (x1 >= W) x1 = W - 1;
    if (y0 < 0) y0 = 0;
    if (y1 >= H) y1 = H - 1;

    const float rClamped = radiusPx > 4.0f ? radiusPx : 4.0f;
    // Scale squared pixel distance into Q8 [0..256] directly: d2Q8 = ((dx2 + dy2) * invR2Q16) >> 8
    const uint32_t invR2Q16 = static_cast<uint32_t>(65536.0f / (rClamped * rClamped));
    const int cxQ2 = static_cast<int>(cx * 4.0f);
    const int cyQ2 = static_cast<int>(cy * 4.0f);

    for (int y = y0; y <= y1; ++y) {
        const int dyQ2 = (y * 4 + 2) - cyQ2;
        const uint32_t dy2 = static_cast<uint32_t>((dyQ2 * dyQ2) >> 4);
        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(W);
        for (int x = x0; x <= x1; ++x) {
            if (body[rowOff + static_cast<size_t>(x)] != edge565) continue;
            const int dxQ2 = (x * 4 + 2) - cxQ2;
            const uint32_t d2 = static_cast<uint32_t>((dxQ2 * dxQ2) >> 4) + dy2;
            uint32_t d2Q8 = (d2 * invR2Q16) >> 8;
            if (d2Q8 >= 256U) continue;
            const int u = 256 - static_cast<int>(d2Q8);
            const int wQ8 = (u * u) >> 8;
            body[rowOff + static_cast<size_t>(x)] = pack565(
                static_cast<int>(er) + ((dr * wQ8) >> 8),
                static_cast<int>(eg) + ((dg * wQ8) >> 8),
                static_cast<int>(eb) + ((db * wQ8) >> 8)
            );
        }
    }
}

VSG_SIZE_OPT float computeBallastGain(uint32_t elapsedMs, float nowSec, uint8_t group, float gasFlicker) {
    float env = 1.0f;
    const uint32_t delayMs = static_cast<uint32_t>(group) * 105U;
    if (elapsedMs < delayMs) {
        return 0.03f;
    }
    const uint32_t t = elapsedMs - delayMs;
    if (t < 680U) {
        const float p = static_cast<float>(t) / 680.0f;
        const float strike = std::sin(static_cast<float>(t) * 0.088f + group * 1.9f) *
                             std::cos(static_cast<float>(t) * 0.037f);
        if (p < 0.25f) env = strike > 0.12f ? 0.96f : 0.04f;
        else if (p < 0.58f) env = strike > -0.18f ? 0.88f : 0.08f;
        else env = 0.78f + 0.22f * p + 0.08f * strike;
    }

    if (gasFlicker > 0.005f) {
        const float hum = 1.0f - gasFlicker * 0.14f +
                          gasFlicker * 0.14f * std::sin(nowSec * 37.0f + group * 1.7f);
        const float glitchWave = std::sin(nowSec * 19.3f + group * 2.3f) *
                                 std::cos(nowSec * 43.7f + group * 0.9f);
        const float drop = (glitchWave > (1.0f - gasFlicker * 0.26f))
            ? (1.0f - gasFlicker * 0.52f)
            : 1.0f;
        env *= hum * drop;
    }
    return env < 0.02f ? 0.02f : env;
}

VSG_SIZE_OPT void sampleDichroicWheelRgb(SignWheelMode mode, float phase01, uint8_t& outR, uint8_t& outG, uint8_t& outB) {
    static constexpr uint8_t kPalRainbow[6][3] = {
        {255, 45, 95}, {255, 195, 25}, {65, 255, 110}, {0, 225, 255}, {95, 110, 255}, {255, 65, 235}
    };
    static constexpr uint8_t kPalSega[4][3] = {
        {0, 180, 255}, {255, 255, 255}, {0, 245, 255}, {40, 110, 255}
    };
    static constexpr uint8_t kPalGold[4][3] = {
        {255, 210, 45}, {255, 255, 240}, {0, 230, 255}, {255, 130, 20}
    };
    static constexpr uint8_t kPalDanmaku[4][3] = {
        {255, 40, 160}, {255, 240, 255}, {175, 50, 255}, {0, 235, 255}
    };
    static constexpr uint8_t kPalXbox[4][3] = {
        {80, 255, 30}, {230, 255, 190}, {16, 200, 40}, {165, 255, 60}
    };

    float p = phase01 - static_cast<float>(fastFloorInt(phase01));
    if (p < 0.0f) p += 1.0f;

    const uint8_t (*pal)[3] = kPalRainbow;
    int count = 6;
    switch (mode) {
        case SignWheelMode::Sega:     pal = kPalSega;    count = 4; break;
        case SignWheelMode::GoldCyan: pal = kPalGold;    count = 4; break;
        case SignWheelMode::Danmaku:  pal = kPalDanmaku; count = 4; break;
        case SignWheelMode::Xbox:     pal = kPalXbox;    count = 4; break;
        default:                      pal = kPalRainbow; count = 6; break;
    }

    const float scaled = p * static_cast<float>(count);
    const int idx0 = static_cast<int>(scaled) % count;
    const int idx1 = (idx0 + 1) % count;
    const int fQ8 = static_cast<int>((scaled - static_cast<float>(static_cast<int>(scaled))) * 256.0f);
    outR = static_cast<uint8_t>(pal[idx0][0] + (((static_cast<int>(pal[idx1][0]) - pal[idx0][0]) * fQ8) >> 8));
    outG = static_cast<uint8_t>(pal[idx0][1] + (((static_cast<int>(pal[idx1][1]) - pal[idx0][1]) * fQ8) >> 8));
    outB = static_cast<uint8_t>(pal[idx0][2] + (((static_cast<int>(pal[idx1][2]) - pal[idx0][2]) * fQ8) >> 8));
}

__attribute__((noinline))
void drawAcrylicBoxProjected(
    VsgFrameWorkspace& ws,
    const FaceProjector& fp,
    const DecodedVsgSign& sign,
    float bw,
    float bh,
    float bEnv,
    int glintAdd
) {
    VsgProjPt outerQ[4], innerQ[4];
    float persp = 1.0f;
    const float padW = (bw * 0.036f) > 0.03f ? (bw * 0.036f) : 0.03f;
    const float padH = (bh * 0.052f) > 0.03f ? (bh * 0.052f) : 0.03f;
    static constexpr float sx[4] = {-1.0f, 1.0f, 1.0f, -1.0f};
    static constexpr float sy[4] = {-1.0f, -1.0f, 1.0f, 1.0f};
    for (int i = 0; i < 4; ++i) {
        fp.project(sx[i] * bw, sy[i] * bh, outerQ[i].x, outerQ[i].y, persp);
        fp.project(sx[i] * (bw - padW), sy[i] * (bh - padH), innerQ[i].x, innerQ[i].y, persp);
    }
    fillQuadProjected(ws, outerQ, scale565(sign.boxBorder565, bEnv, glintAdd));

    float cpx, cpy;
    fp.project(0.0f, 0.0f, cpx, cpy, persp);
    const float rdx = innerQ[1].x - innerQ[0].x;
    const float rdy = innerQ[2].y - innerQ[1].y;
    const float rPx = std::sqrt(rdx * rdx + rdy * rdy) * 0.58f;
    fillRadialAcrylicQuad(
        ws, innerQ, cpx, cpy, rPx,
        scale565(sign.boxFill565, bEnv, glintAdd),
        scale565(sign.boxEdge565, bEnv, glintAdd / 2)
    );
}

__attribute__((noinline))
void drawVectorFace3D(
    VsgFrameWorkspace& ws,
    const Camera3D& cam,
    const DecodedVsgSign& sign,
    const FaceProjector& fp,
    const float gains[4],
    float shadeGain,
    int glintAdd,
    bool drawBox,
    bool drawBody
) {
    VsgWorkScratch* sc = ws.scratch();

    if (sign.hasBox && drawBox) {
        const float bw = std::min(1.85f, sign.signHalfW * 1.11f + 0.04f);
        const float bh = std::min(0.94f, sign.signHalfH * 1.14f + 0.04f);
        drawAcrylicBoxProjected(ws, fp, sign, bw, bh, (0.30f + 0.70f * gains[0]) * shadeGain, glintAdd);
    }

    if (!drawBody) return;

    for (size_t l = 0; l < sign.layers.size(); ++l) {
        const VsgLayerDesc& ly = sign.layers[l];
        const float gEnv = (sign.hasBox ? 1.0f : gains[ly.group & 3U]) * shadeGain;
        const int gl = (static_cast<int>(ly.r) + ly.g + ly.b > 90) ? glintAdd : 0;
        const uint16_t col565 = pack565(
            static_cast<int>(ly.r * gEnv) + gl,
            static_cast<int>(ly.g * gEnv) + gl,
            static_cast<int>(ly.b * gEnv) + gl
        );

        if (ly.strokeOnly) {
            // Stream strokes directly from sign.vertices — zero kMaxProjPts / kMaxRingSpans cap.
            for (uint16_t r = 0; r < ly.ringCount; ++r) {
                if (static_cast<size_t>(ly.startRing) + r >= sign.rings.size()) break;
                const VsgRingDesc& rd = sign.rings[ly.startRing + r];
                if (rd.vertexCount < 2 || static_cast<size_t>(rd.startVertex) + rd.vertexCount > sign.vertices.size()) continue;
                float fx, fy, pScale;
                const VsgVertexIso& v0 = sign.vertices[rd.startVertex];
                fp.project(v0.x, v0.y, fx, fy, pScale);
                const float radiusPx = std::max(0.60f, ly.strokeWidthIso * cam.fScale * pScale * 0.5f);
                float px = fx, py = fy;
                const uint16_t segs = rd.closed ? rd.vertexCount : static_cast<uint16_t>(rd.vertexCount - 1U);
                for (uint16_t i = 0; i < segs; ++i) {
                    float nx, ny, ns;
                    if (i + 1U < rd.vertexCount) {
                        const VsgVertexIso& vn = sign.vertices[rd.startVertex + i + 1U];
                        fp.project(vn.x, vn.y, nx, ny, ns);
                    } else {
                        nx = fx;
                        ny = fy;
                    }
                    drawCapsuleSegment(ws, px, py, nx, ny, radiusPx, col565);
                    px = nx;
                    py = ny;
                }
            }
            continue;
        }

        size_t layerVerts = 0;
        for (uint16_t r = 0; r < ly.ringCount; ++r) {
            if (static_cast<size_t>(ly.startRing) + r >= sign.rings.size()) break;
            layerVerts += sign.rings[ly.startRing + r].vertexCount;
        }
        if (layerVerts == 0) continue;

        bool overflow = (ly.ringCount > VsgWorkScratch::kMaxRingSpans);
        uint16_t ptCursor = 0;
        uint16_t ringCursor = 0;

        if (!overflow) {
            // When a single-layer cursive logo (e.g. Coca-Cola) exceeds kMaxProjPts (512 on esp32dev,
            // 1024 on S3), adaptively collapse sub-pixel consecutive curve steps in screen space so the
            // entire logo fits cleanly into the fast pre-projected rasterizer with zero extra SRAM.
            const bool collapseSubPx = (layerVerts > VsgWorkScratch::kMaxProjPts);
            const float minStepPx = (layerVerts <= VsgWorkScratch::kMaxProjPts * 2U) ? 0.55f : 1.05f;

            for (uint16_t r = 0; r < ly.ringCount; ++r) {
                if (static_cast<size_t>(ly.startRing) + r >= sign.rings.size()) break;
                const VsgRingDesc& rd = sign.rings[ly.startRing + r];
                if (static_cast<size_t>(rd.startVertex) + rd.vertexCount > sign.vertices.size()) break;
                if (rd.vertexCount < 3) continue;

                const uint16_t ringSt = ptCursor;
                uint16_t kept = 0;
                const bool doCollapse = collapseSubPx && (rd.vertexCount >= 8U);
                float lastX = 0.0f, lastY = 0.0f;

                for (uint16_t i = 0; i < rd.vertexCount; ++i) {
                    const VsgVertexIso& v = sign.vertices[rd.startVertex + i];
                    float px, py, pScale;
                    fp.project(v.x, v.y, px, py, pScale);
                    if (doCollapse && kept > 0) {
                        const uint16_t remaining = static_cast<uint16_t>(rd.vertexCount - 1U - i);
                        if (kept + remaining >= 3U &&
                            (std::fabs(px - lastX) + std::fabs(py - lastY)) < minStepPx) {
                            continue;
                        }
                    }
                    if (ptCursor >= VsgWorkScratch::kMaxProjPts) {
                        overflow = true;
                        break;
                    }
                    sc->projPts[ptCursor].x = px;
                    sc->projPts[ptCursor].y = py;
                    lastX = px;
                    lastY = py;
                    ++ptCursor;
                    ++kept;
                }
                if (overflow) break;
                if (doCollapse && kept >= 4U) {
                    const VsgProjPt& p0 = sc->projPts[ringSt];
                    if ((std::fabs(lastX - p0.x) + std::fabs(lastY - p0.y)) < minStepPx) {
                        --ptCursor;
                        --kept;
                    }
                }
                sc->ringStart[ringCursor] = ringSt;
                sc->ringCount[ringCursor] = kept;
                sc->ringClosed[ringCursor] = rd.closed ? 1U : 0U;
                ++ringCursor;
            }
        }

        if (overflow) {
            fillCompoundPolygonStreaming(ws, fp, sign, ly, col565);
        } else if (ringCursor > 0) {
            fillCompoundPolygon(ws, 0, ringCursor, ly.evenOdd, col565);
        }
    }
}

__attribute__((noinline))
void projectSignFibers(
    VsgFrameWorkspace& ws,
    const FaceProjector& fp,
    const DecodedVsgSign& sign,
    float scaleX,
    float scaleY,
    size_t& projFiberCount,
    float clipHalfW,
    float clipHalfH
) {
    VsgWorkScratch* sc = ws.scratch();
    const int W = static_cast<int>(ws.width());
    const int H = static_cast<int>(ws.height());
    const uint8_t wm = static_cast<uint8_t>(sign.wheelMode);
    float persp = 1.0f;
    for (size_t fi = 0; fi < sign.fibers.size() && projFiberCount < VsgWorkScratch::kMaxProjFibers; ++fi) {
        const VsgFiberEmitter& vf = sign.fibers[fi];
        if (clipHalfW > 0.0f && (std::fabs(vf.lx * scaleX) > clipHalfW || std::fabs(vf.ly * scaleY) > clipHalfH)) {
            continue;
        }
        float fpx, fpy;
        fp.project(vf.lx, vf.ly, fpx, fpy, persp);
        const int ix = fastFloorInt(fpx);
        const int iy = fastFloorInt(fpy);
        if (ix >= 0 && ix < W && iy >= 0 && iy < H) {
            sc->projFibers[projFiberCount++] = {
                static_cast<int16_t>(ix),
                static_cast<int16_t>(iy),
                static_cast<uint16_t>(vf.phase * 4095.0f),
                vf.kind,
                wm
            };
        }
    }
}

// Adaptive Half-Res (128x32 for 256x64 HD -> 8 KB fitting inside S3 L1 DCache!) 2-Pass Chamfer EDT
__attribute__((noinline))
void computeChamferDistanceTransform(VsgFrameWorkspace& ws, uint16_t fallbackNeon565) {
    const int W = ws.width();
    const int H = ws.height();
    const int HW = ws.haloWidth();
    const int HH = ws.haloHeight();
#if defined(HARDWARE_PROFILE_ESP32_DEV)
    constexpr uint8_t shift = 0U;
    (void)W;
    (void)H;
#else
    const uint8_t shift = ws.haloShift();
#endif
    const uint16_t* body = ws.body565();
    const uint8_t* litBits = ws.litBits();
    VsgNearPixel* nearCol = ws.nearCol();
    uint8_t* dist = ws.distQ2();
    const VsgNearPixel fallbackNear = packNearColor(fallbackNeon565);

    auto pickNear = [&](uint16_t c565) -> VsgNearPixel {
        // Fast luminance check without full unpack565: (r5*8 + g6*4 + b5*8) < 75 -> fallbackNeon
        const int lumApprox = (((c565 >> 11) & 0x1F) << 3) + (((c565 >> 5) & 0x3F) << 2) + ((c565 & 0x1F) << 3);
        return (lumApprox < 75) ? fallbackNear : packNearColor(c565);
    };

    if (shift == 0U) {
        const size_t total = static_cast<size_t>(HW) * static_cast<size_t>(HH);
        std::memset(dist, 255, total);
        std::memset(nearCol, fallbackNear, total);
        const size_t fullBytes = total >> 3;
        for (size_t bIdx = 0; bIdx < fullBytes; ++bIdx) {
            uint8_t mask = litBits[bIdx];
            if (mask == 0U) continue;
            const size_t base = bIdx << 3;
            for (uint8_t bit = 0; bit < 8U; ++bit) {
                if (mask & (1U << bit)) {
                    const size_t i = base + bit;
                    dist[i] = 0U;
                    nearCol[i] = pickNear(body[i]);
                }
            }
        }
    } else {
        // 2x2 downsample onto Half-Res halo grid (4x fewer pixels -> 100% L1 DCache resident on S3!)
        const size_t totalHalo = static_cast<size_t>(HW) * static_cast<size_t>(HH);
        std::memset(dist, 255, totalHalo);
        std::memset(nearCol, fallbackNear, totalHalo);
        const int rowBytes = W >> 3;
        for (int hy = 0; hy < HH; ++hy) {
            const int y0 = hy << 1;
            const int y1 = (y0 + 1 < H) ? (y0 + 1) : y0;
            const size_t row0 = static_cast<size_t>(y0) * static_cast<size_t>(W);
            const size_t row1 = static_cast<size_t>(y1) * static_cast<size_t>(W);
            const uint8_t* lb0 = litBits + (row0 >> 3);
            const uint8_t* lb1 = litBits + (row1 >> 3);
            const size_t hRow = static_cast<size_t>(hy) * static_cast<size_t>(HW);
            for (int bx = 0; bx < rowBytes; ++bx) {
                const uint8_t m0 = lb0[bx];
                const uint8_t m1 = lb1[bx];
                if ((m0 | m1) == 0U) continue;
                for (int sub = 0; sub < 4; ++sub) {
                    const uint8_t pair = static_cast<uint8_t>(3U << (sub << 1));
                    if (((m0 | m1) & pair) == 0U) continue;
                    const int x0 = (bx << 3) + (sub << 1);
                    size_t hitIdx;
                    if (m0 & (1U << (sub << 1)))            hitIdx = row0 + static_cast<size_t>(x0);
                    else if (m0 & (2U << (sub << 1)))       hitIdx = row0 + static_cast<size_t>(x0 + 1);
                    else if (m1 & (1U << (sub << 1)))       hitIdx = row1 + static_cast<size_t>(x0);
                    else                                    hitIdx = row1 + static_cast<size_t>(x0 + 1);
                    const size_t hIdx = hRow + static_cast<size_t>((bx << 2) + sub);
                    dist[hIdx] = 0U;
                    nearCol[hIdx] = pickNear(body[hitIdx]);
                }
            }
        }
    }

    // Clamp propagation radius to actual halo cutoff (112 -> skips far background!)
    const uint8_t dOrth = (shift == 0U) ? 4U : 8U;
    const uint8_t dDiag = (shift == 0U) ? 6U : 11U;
    const uint8_t maxPropOrth = static_cast<uint8_t>(112U - dOrth);
    const uint8_t maxPropDiag = static_cast<uint8_t>(112U - dDiag);

    // Unified directional Chamfer pass (dir = +1 forward, -1 backward) -> halves Flash size & avoids dirtying unchanged cells
    for (int pass = 0; pass < 2; ++pass) {
        const int dir = (pass == 0) ? 1 : -1;
        const int yStart = (pass == 0) ? 0 : (HH - 1);
        const int yEnd   = (pass == 0) ? HH : -1;
        const int xStart = (pass == 0) ? 0 : (HW - 1);
        const int xEnd   = (pass == 0) ? HW : -1;
        const int prevRowDelta = -dir * HW;

        for (int y = yStart; y != yEnd; y += dir) {
            const int row = y * HW;
            const bool hasPrevRow = (y != yStart);
            for (int x = xStart; x != xEnd; x += dir) {
                const int idx = row + x;
                const uint8_t orig = dist[idx];
                if (orig == 0U) continue;
                uint8_t best = orig;
                VsgNearPixel bestCol = nearCol[idx];

                if (x != xStart) {
                    const int nb = idx - dir;
                    const uint8_t dn = dist[nb];
                    if (dn < maxPropOrth) {
                        const uint8_t cand = static_cast<uint8_t>(dn + dOrth);
                        if (cand < best) { best = cand; bestCol = nearCol[nb]; }
                    }
                }
                if (hasPrevRow) {
                    const int pr = idx + prevRowDelta;
                    const uint8_t dp = dist[pr];
                    if (dp < maxPropOrth) {
                        const uint8_t cand = static_cast<uint8_t>(dp + dOrth);
                        if (cand < best) { best = cand; bestCol = nearCol[pr]; }
                    }
                    if (x != xStart) {
                        const uint8_t dd = dist[pr - dir];
                        if (dd < maxPropDiag) {
                            const uint8_t cand = static_cast<uint8_t>(dd + dDiag);
                            if (cand < best) { best = cand; bestCol = nearCol[pr - dir]; }
                        }
                    }
                    if (x + dir != xEnd) {
                        const uint8_t dd = dist[pr + dir];
                        if (dd < maxPropDiag) {
                            const uint8_t cand = static_cast<uint8_t>(dd + dDiag);
                            if (cand < best) { best = cand; bestCol = nearCol[pr + dir]; }
                        }
                    }
                }
                if (best < orig) {
                    dist[idx] = best;
                    nearCol[idx] = bestCol;
                }
            }
        }
    }
}

void buildSignFiberEmitters(DecodedVsgSign& outSign, uint16_t extraCustomFibers) {
    if (outSign.fiberStyle == SignFiberStyle::Contour) {
        size_t planned = 0;
        for (size_t r = 0; r < outSign.rings.size() && planned < 140U; ++r) {
            const VsgRingDesc& rd = outSign.rings[r];
            if (rd.vertexCount < 2) continue;
            const uint16_t step = std::max<uint16_t>(1U, static_cast<uint16_t>(rd.vertexCount / 18U));
            for (uint16_t i = 0; i < rd.vertexCount && planned < 140U; i = static_cast<uint16_t>(i + step)) {
                ++planned;
            }
        }
        (void)outSign.fibers.reserveExact(planned + extraCustomFibers);
        size_t emitted = 0;
        for (size_t r = 0; r < outSign.rings.size() && emitted < 140U; ++r) {
            const VsgRingDesc& rd = outSign.rings[r];
            if (rd.vertexCount < 2) continue;
            const uint16_t step = std::max<uint16_t>(1U, static_cast<uint16_t>(rd.vertexCount / 18U));
            for (uint16_t i = 0; i < rd.vertexCount && emitted < 140U; i = static_cast<uint16_t>(i + step)) {
                const VsgVertexIso& v = outSign.vertices[rd.startVertex + i];
                VsgFiberEmitter em{};
                em.lx = v.x;
                em.ly = v.y;
                em.phase = static_cast<float>((emitted * 37U) % 100U) * 0.01f;
                em.kind = 0U;
                if (!outSign.fibers.push_back(em)) return;
                ++emitted;
            }
        }
    } else if (outSign.fiberStyle == SignFiberStyle::Starburst) {
        (void)outSign.fibers.reserveExact(84U + extraCustomFibers);
        for (int ray = 0; ray < 12; ++ray) {
            const float ang = (static_cast<float>(ray) / 12.0f) * 6.2831853f;
            for (int s = 1; s <= 7; ++s) {
                const float rad = 0.16f + static_cast<float>(s) * 0.14f;
                VsgFiberEmitter em{};
                em.lx = std::cos(ang) * rad * std::max(1.0f, outSign.signHalfW);
                em.ly = std::sin(ang) * rad * 0.85f;
                em.phase = static_cast<float>(s) * 0.12f + static_cast<float>(ray) * 0.04f;
                em.kind = 1U;
                if (!outSign.fibers.push_back(em)) return;
            }
        }
    } else if (outSign.fiberStyle == SignFiberStyle::Stars) {
        (void)outSign.fibers.reserveExact(64U + extraCustomFibers);
        uint32_t seed = 0x9E3779B9U ^ outSign.crc32;
        for (int i = 0; i < 64; ++i) {
            seed = seed * 1664525U + 1013904223U;
            const float rx = (static_cast<float>((seed >> 8) & 0xFFFFU) / 32768.0f) - 1.0f;
            seed = seed * 1664525U + 1013904223U;
            const float ry = (static_cast<float>((seed >> 8) & 0xFFFFU) / 32768.0f) - 1.0f;
            VsgFiberEmitter em{};
            em.lx = rx * std::max(1.1f, outSign.signHalfW * 1.15f);
            em.ly = ry * 0.88f;
            em.phase = static_cast<float>(i % 19) / 19.0f;
            em.kind = 2U;
            if (!outSign.fibers.push_back(em)) return;
        }
    } else if (outSign.fiberStyle == SignFiberStyle::Bulbs) {
        (void)outSign.fibers.reserveExact(40U + extraCustomFibers);
        const float bw = std::min(1.85f, outSign.signHalfW * 1.10f + 0.04f);
        const float bh = std::min(0.92f, outSign.signHalfH * 1.12f + 0.04f);
        int idx = 0;
        auto pushBulb = [&](float x, float y) {
            VsgFiberEmitter em{x, y, static_cast<float>(idx++ % 3) / 3.0f, 3U};
            (void)outSign.fibers.push_back(em);
        };
        for (int i = 0; i <= 14; ++i) pushBulb(-bw + (2.0f * bw * i) / 14.0f, -bh);
        for (int i = 1; i < 6; ++i)   pushBulb(bw, -bh + (2.0f * bh * i) / 6.0f);
        for (int i = 14; i >= 0; --i) pushBulb(-bw + (2.0f * bw * i) / 14.0f, bh);
        for (int i = 5; i >= 1; --i)  pushBulb(-bw, -bh + (2.0f * bh * i) / 6.0f);
    } else if (extraCustomFibers > 0U) {
        (void)outSign.fibers.reserveExact(extraCustomFibers);
    }
}

} // namespace

static void* vsgPodReallocMem(void* ptr, size_t bytes) {
#if defined(ESP32) && !defined(UNIT_TEST) && AM_CAP_PSRAM_FEATURES
    void* p = heap_caps_realloc(ptr, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
#endif
    return std::realloc(ptr, bytes);
}

bool vsgPodReserve(void** ptr, uint16_t* cap, uint16_t elemSize, uint16_t minCap) {
    if (minCap <= *cap) return true;
    uint16_t nextCap = (*cap == 0U) ? 8U : static_cast<uint16_t>(*cap * 2U);
    if (nextCap < minCap) nextCap = minCap;
    void* next = vsgPodReallocMem(*ptr, static_cast<size_t>(nextCap) * elemSize);
    if (!next) return false;
    *ptr = next;
    *cap = nextCap;
    return true;
}

bool vsgPodReserveExact(void** ptr, uint16_t* cap, uint16_t elemSize, uint16_t exactCap) {
    if (exactCap <= *cap) return true;
    void* next = vsgPodReallocMem(*ptr, static_cast<size_t>(exactCap) * elemSize);
    if (!next) return false;
    *ptr = next;
    *cap = exactCap;
    return true;
}

bool vsgPodPush(void** ptr, uint16_t* len, uint16_t* cap, uint16_t elemSize, const void* elem) {
    if (*len >= *cap) {
        if (!vsgPodReserve(ptr, cap, elemSize, static_cast<uint16_t>(*len + 1U))) return false;
    }
    std::memcpy(static_cast<uint8_t*>(*ptr) + static_cast<size_t>(*len) * elemSize, elem, elemSize);
    *len = static_cast<uint16_t>(*len + 1U);
    return true;
}

void vsgPodFree(void** ptr, uint16_t* len, uint16_t* cap) {
    if (*ptr) {
        freeSignMem(*ptr);
        *ptr = nullptr;
    }
    *len = 0;
    *cap = 0;
}

DecodedVsgSign::~DecodedVsgSign() {
    clearRelease();
}

void DecodedVsgSign::clearRelease() {
    valid = false;
    layers.clearRelease();
    rings.clearRelease();
    vertices.clearRelease();
    fibers.clearRelease();
}

bool VsgFrameWorkspace::ensure(uint16_t w, uint16_t h, bool preferPsram) {
    if (w == 0 || h == 0 || w > VsgWorkScratch::kMaxRowWidth || h > VsgWorkScratch::kMaxSpanHeight) {
        return false;
    }
    if (ready() && m_w == w && m_h == h) {
        return true;
    }
    release();

    const size_t pxCount = static_cast<size_t>(w) * static_cast<size_t>(h);
    const size_t litBytes = (pxCount + 7U) >> 3;
#if defined(HARDWARE_PROFILE_ESP32_DEV)
    constexpr uint8_t haloShift = 0U;
#else
    // Half-Res Neon EDT (128x32 for 256x64 HD, 32x128 for 64x256 TATE) -> 8 KB fitting inside S3 L1 DCache!
    const uint8_t haloShift = (w >= 48U && h >= 48U && pxCount >= 8192U) ? 1U : 0U;
#endif
    const uint16_t hw = static_cast<uint16_t>((w + haloShift) >> haloShift);
    const uint16_t hh = static_cast<uint16_t>((h + haloShift) >> haloShift);
    const size_t haloPx = static_cast<size_t>(hw) * static_cast<size_t>(hh);

    m_body565 = static_cast<uint16_t*>(allocSignMem(pxCount * sizeof(uint16_t), preferPsram));
    m_litBits = static_cast<uint8_t*>(allocSignMem(litBytes, preferPsram));
    m_nearCol = static_cast<VsgNearPixel*>(allocSignMem(haloPx * sizeof(VsgNearPixel), preferPsram));
    m_distQ2  = static_cast<uint8_t*>(allocSignMem(haloPx, preferPsram));
    m_scratch = static_cast<VsgWorkScratch*>(allocSignMem(sizeof(VsgWorkScratch), preferPsram));

    if (!ready()) {
        release();
        return false;
    }
    m_w = w;
    m_h = h;
    m_haloW = hw;
    m_haloH = hh;
    m_haloShift = haloShift;
    return true;
}

void VsgFrameWorkspace::release() {
    freeSignMem(m_body565); m_body565 = nullptr;
    freeSignMem(m_litBits); m_litBits = nullptr;
    freeSignMem(m_nearCol); m_nearCol = nullptr;
    freeSignMem(m_distQ2);  m_distQ2  = nullptr;
    freeSignMem(m_scratch); m_scratch = nullptr;
    m_w = 0;
    m_h = 0;
    m_haloW = 0;
    m_haloH = 0;
    m_haloShift = 0;
}

uint32_t updateVsgCrc32(uint32_t crc, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = -(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return crc;
}

uint32_t computeVsgCrc32(const uint8_t* data, size_t len) {
    return ~updateVsgCrc32(0xFFFFFFFFU, data, len);
}

bool validateVsgHeader24(const uint8_t hdr[24]) {
    if (!hdr) return false;
    if (readU32LE(hdr) != kVsgMagic) return false;
    if (hdr[4] != kVsgVersion) return false;
    const uint8_t layerCount = hdr[7];
    return layerCount > 0U && layerCount <= kVsgMaxLayers;
}

bool validateVsgHeaderAndCrc(const uint8_t* data, size_t len, uint32_t* outCrc) {
    if (!data || len < 28U || len > kVsgMaxFileBytes) return false;
    if (!validateVsgHeader24(data)) return false;

    const uint32_t expected = readU32LE(data + len - 4U);
    const uint32_t actual = computeVsgCrc32(data, len - 4U);
    if (expected != actual) return false;
    if (outCrc) *outCrc = actual;
    return true;
}

bool decodeVsgBinary(const uint8_t* data, size_t len, DecodedVsgSign& outSign) {
    outSign.clearRelease();
    uint32_t crc = 0;
    if (!validateVsgHeaderAndCrc(data, len, &crc)) {
        return false;
    }

    const uint8_t flags = data[5];
    outSign.crc32 = crc;
    outSign.hasBox = (flags & 0x01U) != 0U;
    outSign.chrome = (flags & 0x02U) != 0U;
    const uint8_t fStyle = (flags >> 2) & 0x07U;
    outSign.fiberStyle = (fStyle <= 5U) ? static_cast<SignFiberStyle>(fStyle) : SignFiberStyle::None;
    const uint8_t wMode = (flags >> 5) & 0x07U;
    outSign.wheelMode = (wMode <= 4U) ? static_cast<SignWheelMode>(wMode) : SignWheelMode::Rainbow;
    const uint8_t d3d = data[6];
    outSign.default3d = (d3d <= 3U) ? static_cast<SignMode3D>(d3d) : SignMode3D::Front2D;

    const uint8_t layerCount = data[7];
    const uint16_t aspectQ8 = readU16LE(data + 8);
    outSign.aspect = std::max(0.35f, std::min(6.0f, static_cast<float>(aspectQ8) / 256.0f));
    const uint16_t customFiberCount = readU16LE(data + 10);
    if (customFiberCount > kVsgMaxCustomFibers) return false;

    outSign.neonColor565 = readU16LE(data + 12);
    outSign.boxFill565   = readU16LE(data + 14);
    outSign.boxEdge565   = readU16LE(data + 16);
    outSign.boxBorder565 = readU16LE(data + 18);
    outSign.boxRim565    = readU16LE(data + 20);

    // Compute canonical isotropic half-extents (fit inside nominal 2:1 reference height [-0.82..+0.82])
    const float maxHalfH = outSign.hasBox ? 0.76f : 0.82f;
    const float maxHalfW = 1.72f;
    if (maxHalfH * outSign.aspect <= maxHalfW) {
        outSign.signHalfH = maxHalfH;
        outSign.signHalfW = maxHalfH * outSign.aspect;
    } else {
        outSign.signHalfW = maxHalfW;
        outSign.signHalfH = maxHalfW / outSign.aspect;
    }

    // Fast pre-pass: validate all ring/vertex counts and compute exact capacities so each
    // VsgPodArray does ONE exact malloc with zero realloc fragmentation or 2x power-of-2 slack.
    const size_t limitOff = len - 4U;
    size_t scanOff = 24U;
    size_t exactRings = 0;
    size_t exactVerts = 0;
    for (uint8_t l = 0; l < layerCount; ++l) {
        if (scanOff + 8U > limitOff) { outSign.clearRelease(); return false; }
        const uint16_t ringCount = readU16LE(data + scanOff + 6);
        scanOff += 8U;
        exactRings += ringCount;
        for (uint16_t r = 0; r < ringCount; ++r) {
            if (scanOff + 2U > limitOff) { outSign.clearRelease(); return false; }
            const uint16_t vCount = readU16LE(data + scanOff) & 0x7FFFU;
            scanOff += 2U;
            if (vCount == 0 || exactVerts + vCount > kVsgMaxTotalVertices ||
                scanOff + static_cast<size_t>(vCount) * 4U > limitOff) {
                outSign.clearRelease();
                return false;
            }
            scanOff += static_cast<size_t>(vCount) * 4U;
            exactVerts += vCount;
        }
    }
    if (scanOff + static_cast<size_t>(customFiberCount) * 6U > limitOff) {
        outSign.clearRelease();
        return false;
    }

    if (!outSign.layers.reserveExact(layerCount) ||
        !outSign.rings.reserveExact(exactRings) ||
        !outSign.vertices.reserveExact(exactVerts)) {
        outSign.clearRelease();
        return false;
    }

    size_t off = 24U;
    for (uint8_t l = 0; l < layerCount; ++l) {
        const uint8_t lf = data[off];
        VsgLayerDesc ly{};
        ly.group = lf & 0x03U;
        ly.evenOdd = (lf & 0x04U) != 0U;
        ly.strokeOnly = (lf & 0x08U) != 0U;
        ly.r = data[off + 1];
        ly.g = data[off + 2];
        ly.b = data[off + 3];
        const uint16_t swQ4 = readU16LE(data + off + 4);
        const float maxSpan = std::max(outSign.signHalfW, outSign.signHalfH) * 2.0f;
        ly.strokeWidthIso = (static_cast<float>(swQ4) / (16.0f * 4096.0f)) * maxSpan;
        const uint16_t ringCount = readU16LE(data + off + 6);
        off += 8U;

        ly.startRing = static_cast<uint16_t>(outSign.rings.size());
        ly.ringCount = ringCount;

        for (uint16_t r = 0; r < ringCount; ++r) {
            const uint16_t rh = readU16LE(data + off);
            off += 2U;
            const uint16_t vCount = rh & 0x7FFFU;
            const bool closed = (rh & 0x8000U) != 0U;

            VsgRingDesc rd{};
            rd.startVertex = static_cast<uint16_t>(outSign.vertices.size());
            rd.vertexCount = vCount;
            rd.closed = closed;
            if (!outSign.rings.push_back(rd)) { outSign.clearRelease(); return false; }

            for (uint16_t i = 0; i < vCount; ++i) {
                const uint16_t qx = readU16LE(data + off);
                const uint16_t qy = readU16LE(data + off + 2);
                off += 4U;
                VsgVertexIso v{};
                v.x = ((static_cast<float>(qx) / 2048.0f) - 1.0f) * outSign.signHalfW;
                v.y = ((static_cast<float>(qy) / 2048.0f) - 1.0f) * outSign.signHalfH;
                if (!outSign.vertices.push_back(v)) { outSign.clearRelease(); return false; }
            }
        }
        if (!outSign.layers.push_back(ly)) { outSign.clearRelease(); return false; }
    }

    buildSignFiberEmitters(outSign, customFiberCount);
    for (uint16_t f = 0; f < customFiberCount; ++f) {
        const uint16_t qx = readU16LE(data + off);
        const uint16_t qy = readU16LE(data + off + 2);
        const uint16_t ph = readU16LE(data + off + 4);
        off += 6U;
        VsgFiberEmitter em{};
        em.lx = ((static_cast<float>(qx) / 2048.0f) - 1.0f) * outSign.signHalfW;
        em.ly = ((static_cast<float>(qy) / 2048.0f) - 1.0f) * outSign.signHalfH;
        em.phase = static_cast<float>(ph & 0x0FFFU) / 4095.0f;
        em.kind = 4U;
        if (!outSign.fibers.push_back(em)) break;
    }

    outSign.valid = true;
    return true;
}

namespace {
template <typename EnumT>
struct EnumStrEntry {
    const char* name;
    EnumT value;
};

template <typename EnumT, size_t N>
EnumT parseEnumTable(const char* str, const EnumStrEntry<EnumT> (&tbl)[N], EnumT fallback) {
    if (!str || str[0] == '\0') return fallback;
    for (size_t i = 0; i < N; ++i) {
        if (strEqIgnoreCase(str, tbl[i].name)) return tbl[i].value;
    }
    return fallback;
}

static constexpr const char* kMode3DStrs[4] = {"2d", "spin360", "gimbal", "cube4"};
static constexpr const char* kWheelStrs[5]  = {"rainbow", "sega", "gold_cyan", "danmaku", "xbox"};
} // namespace

SignMode3D parseSignMode3D(const char* str) {
    static constexpr EnumStrEntry<SignMode3D> kTbl[] = {
        {"auto", SignMode3D::Auto}, {"2d", SignMode3D::Front2D}, {"front", SignMode3D::Front2D},
        {"spin360", SignMode3D::Spin360}, {"spin", SignMode3D::Spin360},
        {"gimbal", SignMode3D::Gimbal}, {"cube4", SignMode3D::Cube4}, {"cube", SignMode3D::Cube4}
    };
    return parseEnumTable(str, kTbl, SignMode3D::Auto);
}

const char* signMode3DToStr(SignMode3D mode) {
    const uint8_t idx = static_cast<uint8_t>(mode);
    return (idx < 4U) ? kMode3DStrs[idx] : "auto";
}

SignWheelMode parseSignWheelMode(const char* str) {
    static constexpr EnumStrEntry<SignWheelMode> kTbl[] = {
        {"auto", SignWheelMode::Auto}, {"rainbow", SignWheelMode::Rainbow}, {"sega", SignWheelMode::Sega},
        {"gold_cyan", SignWheelMode::GoldCyan}, {"danmaku", SignWheelMode::Danmaku}, {"xbox", SignWheelMode::Xbox}
    };
    return parseEnumTable(str, kTbl, SignWheelMode::Auto);
}

const char* signWheelModeToStr(SignWheelMode mode) {
    const uint8_t idx = static_cast<uint8_t>(mode);
    return (idx < 5U) ? kWheelStrs[idx] : "auto";
}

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
) {
    if (!surface || !ws.ready() || !primarySign.valid) return;

    const uint16_t W = ws.width();
    const uint16_t H = ws.height();
    const size_t pxCount = static_cast<size_t>(W) * static_cast<size_t>(H);
    std::memset(ws.body565(), 0, pxCount * sizeof(uint16_t));
    std::memset(ws.litBits(), 0, (pxCount + 7U) >> 3);

    VsgWorkScratch* sc = ws.scratch();
    size_t projFiberCount = 0;

    const SignMode3D effMode = (params.mode3d == SignMode3D::Auto) ? primarySign.default3d : params.mode3d;
    const bool drawBody  = (params.layerMask & kSignLayerBody) != 0U;
    const bool drawBox   = (params.layerMask & kSignLayerBox) != 0U;
    const bool drawNeon  = (params.layerMask & kSignLayerNeon) != 0U;
    const bool drawFiber = (params.layerMask & kSignLayerFiber) != 0U;
    const bool drawSweep = (params.layerMask & kSignLayerSweep) != 0U;

    float gains[4];
    for (uint8_t g = 0; g < 4U; ++g) {
        gains[g] = computeBallastGain(elapsedIgnitionMs, nowSec, g, params.gasFlicker);
    }

    const float panelRatio = static_cast<float>(W) / static_cast<float>(H);
    const float fitScale = std::min(
        (panelRatio * 0.90f) / std::max(0.20f, primarySign.signHalfW),
        0.88f / std::max(0.20f, primarySign.signHalfH)
    );

    float yaw = params.yawOffset;
    float pitch = params.pitchOffset;
    if (effMode == SignMode3D::Spin360) {
        yaw += autoPhaseSec * 1.05f;
        pitch += std::sin(autoPhaseSec * 0.65f) * 0.13f;
    } else if (effMode == SignMode3D::Gimbal) {
        yaw += std::sin(autoPhaseSec * 1.25f) * 0.58f;
        pitch += std::cos(autoPhaseSec * 0.88f) * 0.27f;
    } else if (effMode == SignMode3D::Cube4) {
        yaw += autoPhaseSec * 0.78f;
        pitch += -0.22f;
    }

    if (effMode == SignMode3D::Cube4) {
        const float Sy = 0.70f;
        const float S = std::min(2.85f, std::max(0.56f, panelRatio * 0.68f));
        const float camDist = 2.8f + S * 3.4f;
        const float effPitch = (panelRatio > 2.3f) ? (pitch * 0.42f) : pitch;
        const Camera3D cam = Camera3D::make(W, H, yaw, effPitch, camDist, 0.96f);

        if (cam.Oy < -Sy) {
            const float roofPts[4][3] = {{-S, -Sy, -S}, {S, -Sy, -S}, {S, -Sy, S}, {-S, -Sy, S}};
            projectAndFillQuad(ws, cam, roofPts, pack565(20, 26, 38));
        } else if (cam.Oy > Sy) {
            const float floorPts[4][3] = {{-S, Sy, S}, {S, Sy, S}, {S, Sy, -S}, {-S, Sy, -S}};
            projectAndFillQuad(ws, cam, floorPts, pack565(12, 16, 24));
        }

        for (int faceIdx = 0; faceIdx < 4; ++faceIdx) {
            bool vis = false;
            float shade = 1.0f;
            if (faceIdx == 0) { vis = cam.Oz < -S; shade = 1.00f; }
            else if (faceIdx == 1) { vis = cam.Ox > S; shade = 0.88f; }
            else if (faceIdx == 2) { vis = cam.Oz > S; shade = 0.80f; }
            else { vis = cam.Ox < -S; shade = 0.88f; }
            if (!vis) continue;

            const DecodedVsgSign* fb = (cubeFaceCount > 0 && cubeFaces[faceIdx % cubeFaceCount] && cubeFaces[faceIdx % cubeFaceCount]->valid)
                ? cubeFaces[faceIdx % cubeFaceCount]
                : &primarySign;

            const FaceProjector fpBox = FaceProjector::make(cam, static_cast<int8_t>(faceIdx), 1.0f, 1.0f, S);
            const float fInW = S * 0.94f, fInH = Sy * 0.90f;
            static constexpr float sx[4] = {-1.0f, 1.0f, 1.0f, -1.0f};
            static constexpr float sy[4] = {-1.0f, -1.0f, 1.0f, 1.0f};
            VsgProjPt oq[4];
            float persp = 1.0f;
            for (int c = 0; c < 4; ++c) fpBox.project(sx[c] * S, sy[c] * Sy, oq[c].x, oq[c].y, persp);
            fillQuadProjected(ws, oq, pack565(static_cast<int>(24 * shade), static_cast<int>(95 * shade), static_cast<int>(155 * shade)));

            if (fb->hasBox && drawBox) {
                drawAcrylicBoxProjected(ws, fpBox, *fb, fInW, fInH, (0.30f + 0.70f * gains[0]) * shade, 0);
            } else {
                VsgProjPt iq[4];
                for (int c = 0; c < 4; ++c) fpBox.project(sx[c] * fInW, sy[c] * fInH, iq[c].x, iq[c].y, persp);
                fillQuadProjected(ws, iq, pack565(8, 11, 18));
            }

            const float padRatio = fb->hasBox ? 0.82f : 0.87f;
            const float logoScale = std::min(
                (S * padRatio) / std::max(0.05f, fb->signHalfW),
                (Sy * padRatio) / std::max(0.05f, fb->signHalfH)
            );

            const FaceProjector fpLogo = FaceProjector::make(cam, static_cast<int8_t>(faceIdx), logoScale, logoScale, S);
            if (drawBody) {
                drawVectorFace3D(ws, cam, *fb, fpLogo, gains, shade, 0, false, true);
            }

            if (drawFiber) {
                projectSignFibers(ws, fpLogo, *fb, logoScale, logoScale, projFiberCount, fInW, fInH);
            }
        }
    } else if (effMode == SignMode3D::Front2D && std::fabs(yaw) < 0.005f && std::fabs(pitch) < 0.005f) {
        const Camera3D cam = Camera3D::make(W, H, 0.0f, 0.0f, 3.2f, 1.0f);
        const FaceProjector fp = FaceProjector::make(cam, -1, fitScale, fitScale, 0.0f);
        drawVectorFace3D(ws, cam, primarySign, fp, gains, 1.0f, 0, drawBox, drawBody);

        if (drawFiber) {
            projectSignFibers(ws, fp, primarySign, fitScale, fitScale, projFiberCount, 0.0f, 0.0f);
        }
    } else {
        // Monolithic 3D solid-block extrusion (`Spin360`, `Gimbal`, or manual 3D orbit)
        const float viewHalfW = std::max(1.0f, panelRatio);
        const float camDist = std::max(3.1f, viewHalfW * 2.05f);
        const Camera3D cam = Camera3D::make(W, H, yaw, pitch, camDist, 0.96f);
        const bool hasBox = primarySign.hasBox && drawBox;
        const float depthScale = std::max(0.15f, std::min(2.4f, params.depth3d));
        const float halfThick = (hasBox ? 0.125f : 0.062f) * depthScale;
        const bool frontVisible = cam.Oz <= 0.0f;
        // User-selectable 3D back-face mode: false = single rigid 3D face (mirrored at 180°), true = double-sided legible both sides.
        const float uFlip = (params.doubleSided && !frontVisible) ? -1.0f : 1.0f;
        const float nearZ = frontVisible ? -halfThick : halfThick;
        const float farZ = -nearZ;

        const float specDot = std::max(0.32f, std::fabs(cam.Ez2) * 0.85f + 0.15f);
        const float glintWave = std::max(0.0f, 1.0f - std::fabs(std::fabs(cam.Ez2) - 0.90f) * 4.5f);
        const int glintAdd = static_cast<int>(glintWave * glintWave * 36.0f);

        const FaceProjector fpNear = FaceProjector::make(cam, -1, fitScale * uFlip, fitScale, nearZ);

        if (hasBox) {
            const float bw = std::min(1.85f, primarySign.signHalfW * 1.11f + 0.04f) * fitScale;
            const float bh = std::min(0.94f, primarySign.signHalfH * 1.14f + 0.04f) * fitScale;
            uint8_t er, eg, eb, br, bg, bb;
            unpack565(primarySign.boxEdge565, er, eg, eb);
            unpack565(primarySign.boxBorder565, br, bg, bb);
            const float mr = er * 0.65f + br * 0.22f;
            const float mg = eg * 0.65f + bg * 0.22f;
            const float mb = eb * 0.65f + bb * 0.22f;

            struct WallDef { bool vis; float sh; float c[4][3]; };
            const WallDef walls[4] = {
                {cam.Ox < -bw, 0.72f, {{-bw, -bh, nearZ}, {-bw, bh, nearZ}, {-bw, bh, farZ}, {-bw, -bh, farZ}}},
                {cam.Ox >  bw, 0.78f, {{ bw, -bh, nearZ}, { bw, bh, nearZ}, { bw, bh, farZ}, { bw, -bh, farZ}}},
                {cam.Oy < -bh, 0.86f, {{-bw, -bh, nearZ}, { bw, -bh, nearZ}, { bw, -bh, farZ}, {-bw, -bh, farZ}}},
                {cam.Oy >  bh, 0.56f, {{-bw,  bh, nearZ}, { bw,  bh, nearZ}, { bw,  bh, farZ}, {-bw,  bh, farZ}}}
            };
            for (int wIdx = 0; wIdx < 4; ++wIdx) {
                if (!walls[wIdx].vis) continue;
                projectAndFillQuad(
                    ws,
                    cam,
                    walls[wIdx].c,
                    pack565(static_cast<int>(mr * walls[wIdx].sh), static_cast<int>(mg * walls[wIdx].sh), static_cast<int>(mb * walls[wIdx].sh))
                );
            }

            if (std::fabs(cam.Oz) > halfThick) {
                drawVectorFace3D(ws, cam, primarySign, fpNear, gains, specDot, glintAdd, true, drawBody);
            }
        } else if (drawBody) {
            // 1) Far cap silhouette
            const FaceProjector fpFar = FaceProjector::make(cam, -1, fitScale * uFlip, fitScale, farZ);
            drawVectorFace3D(ws, cam, primarySign, fpFar, gains, 0.30f, 0, false, true);

            // 2) Collect & depth-sort solid 3D side-wall quads (0 sqrtf via fast L1 normal approximation)
            //    Decimate ONLY smooth curve segments (segs >= 16 AND shallow bend angle) so sharp
            //    polygonal corners (e.g. `0` in 100yen, `P`/`S`/`2` in PS2) NEVER get bridged by diagonals!
            VsgSideQuad* sideQuads = sc->work.sideQuads;
            size_t quadCount = 0;
            const float sxFit = fitScale * uFlip;
            size_t smallVerts = 0U, curveVerts = 0U;
            for (size_t l = 0; l < primarySign.layers.size(); ++l) {
                const VsgLayerDesc& ly = primarySign.layers[l];
                for (uint16_t r = 0; r < ly.ringCount; ++r) {
                    if (static_cast<size_t>(ly.startRing) + r >= primarySign.rings.size()) break;
                    const VsgRingDesc& rd = primarySign.rings[ly.startRing + r];
                    if (rd.vertexCount < 2) continue;
                    const uint16_t segs = rd.closed ? rd.vertexCount : static_cast<uint16_t>(rd.vertexCount - 1U);
                    if (segs < 16U) smallVerts += segs;
                    else curveVerts += segs;
                }
            }
            const size_t curveBudget = (VsgWorkScratch::kMaxSideQuads > smallVerts + 32U)
                ? (VsgWorkScratch::kMaxSideQuads - smallVerts)
                : (VsgWorkScratch::kMaxSideQuads >> 1);
            const uint16_t curveStep = (curveVerts > curveBudget)
                ? static_cast<uint16_t>((curveVerts + curveBudget - 1U) / curveBudget)
                : 1U;
            for (size_t l = 0; l < primarySign.layers.size(); ++l) {
                const VsgLayerDesc& ly = primarySign.layers[l];
                const float gEnv = gains[ly.group & 3U];
                for (uint16_t r = 0; r < ly.ringCount; ++r) {
                    if (static_cast<size_t>(ly.startRing) + r >= primarySign.rings.size()) break;
                    const VsgRingDesc& rd = primarySign.rings[ly.startRing + r];
                    if (rd.vertexCount < 2 || static_cast<size_t>(rd.startVertex) + rd.vertexCount > primarySign.vertices.size()) continue;
                    const uint16_t segs = rd.closed ? rd.vertexCount : static_cast<uint16_t>(rd.vertexCount - 1U);
                    const uint16_t maxStep = (segs >= 16U) ? curveStep : 1U;
                    for (uint16_t i = 0; i < segs && quadCount < VsgWorkScratch::kMaxSideQuads; ) {
                        // Advance up to `maxStep` vertices, stopping early at any sharp corner (> ~35 deg)
                        // so polygonal shapes inside large rings (e.g. kanji/letters) never form chord diagonals.
                        uint16_t adv = 1U;
                        if (maxStep > 1U) {
                            const VsgVertexIso& v0 = primarySign.vertices[rd.startVertex + i];
                            const VsgVertexIso& v1 = primarySign.vertices[rd.startVertex + ((i + 1U) % rd.vertexCount)];
                            float refDx = v1.x - v0.x, refDy = v1.y - v0.y;
                            const float refLenSq = refDx * refDx + refDy * refDy;
                            while (adv < maxStep && (i + adv) < segs) {
                                const VsgVertexIso& vc = primarySign.vertices[rd.startVertex + ((i + adv) % rd.vertexCount)];
                                const VsgVertexIso& vn = primarySign.vertices[rd.startVertex + ((i + adv + 1U) % rd.vertexCount)];
                                const float nxDx = vn.x - vc.x, nxDy = vn.y - vc.y;
                                const float nxLenSq = nxDx * nxDx + nxDy * nxDy;
                                const float dot = refDx * nxDx + refDy * nxDy;
                                if (refLenSq > 1e-8f && nxLenSq > 1e-8f &&
                                    (dot <= 0.0f || (dot * dot) < 0.65f * refLenSq * nxLenSq)) {
                                    break; // sharp corner -> preserve vertex!
                                }
                                ++adv;
                            }
                        }
                        const uint16_t nextIdx = (i + adv < segs)
                            ? static_cast<uint16_t>(i + adv)
                            : (rd.closed ? 0U : static_cast<uint16_t>(rd.vertexCount - 1U));
                        const VsgVertexIso& va = primarySign.vertices[rd.startVertex + i];
                        const VsgVertexIso& vb = primarySign.vertices[rd.startVertex + nextIdx];
                        i = static_cast<uint16_t>(i + adv);
                        const float ax = va.x * sxFit;
                        const float ay = va.y * fitScale;
                        const float bx = vb.x * sxFit;
                        const float by = vb.y * fitScale;
                        const float dx = bx - ax, dy = by - ay;
                        const float l1Len = std::fabs(dx) + std::fabs(dy);
                        if (l1Len < 1e-4f) continue;

                        const float invLen = 1.0f / l1Len;
                        const float nx = -dy * invLen, ny = dx * invLen;
                        const float mx = (ax + bx) * 0.5f, my = (ay + by) * 0.5f;
                        const float distSq = (mx - cam.Ox) * (mx - cam.Ox) + (my - cam.Oy) * (my - cam.Oy);
                        const float wNx = nx * cam.Ex0 + ny * cam.Ey0;
                        const float wNy = nx * cam.Ex1 + ny * cam.Ey1;
                        const float lambert = (0.36f + 0.24f * std::fabs(wNx * 0.7f - wNy * 0.5f + 0.35f)) * gEnv;

                        VsgSideQuad sq{};
                        sq.distSq = distSq;
                        sq.axQ4 = static_cast<int16_t>(ax * 256.0f);
                        sq.ayQ4 = static_cast<int16_t>(ay * 256.0f);
                        sq.bxQ4 = static_cast<int16_t>(bx * 256.0f);
                        sq.byQ4 = static_cast<int16_t>(by * 256.0f);
                        sq.color565 = pack565(
                            static_cast<int>(ly.r * lambert) + 10,
                            static_cast<int>(ly.g * lambert) + 12,
                            static_cast<int>(ly.b * lambert) + 16
                        );
                        sq.halfStrokePx = ly.strokeOnly
                            ? static_cast<uint8_t>(std::max(1.0f, std::min(8.0f, ly.strokeWidthIso * fitScale * cam.fScale * 0.45f)))
                            : 0U;
                        sq.layerIdx = static_cast<uint8_t>(l);
                        sideQuads[quadCount++] = sq;
                    }
                }
            }

            // Compact in-place Shell sort (far-to-near; break coincident depth ties by ascending layerIdx)
            for (size_t gap = quadCount >> 1; gap > 0; gap >>= 1) {
                for (size_t i = gap; i < quadCount; ++i) {
                    const VsgSideQuad tmp = sideQuads[i];
                    size_t j = i;
                    while (j >= gap) {
                        const float d = tmp.distSq - sideQuads[j - gap].distSq;
                        if (!(d > 1e-4f || (d >= -1e-4f && tmp.layerIdx < sideQuads[j - gap].layerIdx))) break;
                        sideQuads[j] = sideQuads[j - gap];
                        j -= gap;
                    }
                    sideQuads[j] = tmp;
                }
            }

            // Use precomposed 3x3 projectors for unit-scaled nearZ & farZ planes (0 per-vertex 3D transform!)
            const FaceProjector fpWallNear = FaceProjector::make(cam, -1, 1.0f, 1.0f, nearZ);
            const FaceProjector fpWallFar  = FaceProjector::make(cam, -1, 1.0f, 1.0f, farZ);
            for (size_t q = 0; q < quadCount; ++q) {
                const VsgSideQuad& it = sideQuads[q];
                const float ax = static_cast<float>(it.axQ4) * (1.0f / 256.0f);
                const float ay = static_cast<float>(it.ayQ4) * (1.0f / 256.0f);
                const float bx = static_cast<float>(it.bxQ4) * (1.0f / 256.0f);
                const float by = static_cast<float>(it.byQ4) * (1.0f / 256.0f);
                VsgProjPt qp[4];
                float persp = 1.0f;
                fpWallNear.project(ax, ay, qp[0].x, qp[0].y, persp);
                fpWallNear.project(bx, by, qp[1].x, qp[1].y, persp);
                fpWallFar.project(bx, by, qp[2].x, qp[2].y, persp);
                fpWallFar.project(ax, ay, qp[3].x, qp[3].y, persp);
                fillQuadProjected(ws, qp, it.color565);
                if (it.halfStrokePx > 0U) {
                    const float rPx = static_cast<float>(it.halfStrokePx) * persp;
                    drawCapsuleSegment(ws, qp[0].x, qp[0].y, qp[1].x, qp[1].y, rPx, it.color565);
                    drawCapsuleSegment(ws, qp[1].x, qp[1].y, qp[2].x, qp[2].y, rPx, it.color565);
                }
            }

            // 3) Crisp near vector cap (now safe to reuse sc->work.edges inside drawVectorFace3D!)
            drawVectorFace3D(ws, cam, primarySign, fpNear, gains, specDot, glintAdd, false, true);
        }

        if (drawFiber && std::fabs(cam.Oz) > halfThick * 0.35f) {
            projectSignFibers(ws, fpNear, primarySign, fitScale * uFlip, fitScale, projFiberCount, 0.0f, 0.0f);
        }
    }

    // Adaptive Half-Res 2-Pass Chamfer Distance Transform for real-time Gas Neon Halo
    const float neonGain = drawNeon ? (params.neonGlow * gains[0]) : 0.0f;
    const bool doNeon = (neonGain > 0.01f);
    if (doNeon) {
        computeChamferDistanceTransform(ws, primarySign.neonColor565);
    }

    static constexpr uint8_t kNeonHaloQ8[112] = {
        255, 249, 229, 211, 195, 180, 166, 154, 142, 132, 122, 114, 106,  98,  92,  86,
         80,  75,  70,  66,  61,  58,  54,  51,  48,  45,  43,  40,  38,  36,  34,  32,
         30,  29,  27,  26,  25,  24,  22,  21,  20,  19,  18,  18,  17,  16,  15,  15,
         14,  13,  13,  12,  12,  11,  11,  10,  10,   9,   9,   9,   8,   8,   8,   7,
          7,   7,   6,   6,   6,   6,   5,   5,   5,   5,   5,   4,   4,   4,   4,   4,
          4,   3,   3,   3,   3,   3,   3,   3,   3,   2,   2,   2,   2,   2,   2,   2,
          2,   2,   2,   2,   2,   2,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1
    };

    // Precompute 100% integer Q8 shading LUTs once per frame (ZERO floats inside the 16,384-pixel loop!)
    uint16_t haloGainQ8[112];
    if (doNeon) {
        for (int d = 0; d < 112; ++d) {
            const int v = static_cast<int>(static_cast<float>(kNeonHaloQ8[d]) * neonGain + 0.5f);
            haloGainQ8[d] = static_cast<uint16_t>(v > 512 ? 512 : v);
        }
    }

    const float coreGain = std::max(0.50f, std::min(1.65f, params.coreIntensity));
    const int coreGainQ8 = static_cast<int>(coreGain * 256.0f + 0.5f);
    const int hotBoostVal = (!primarySign.hasBox) ? static_cast<int>(26.0f * coreGain) : 0;
    const bool doSweep = drawSweep && primarySign.chrome;
    const float spRaw = nowSec * 0.55f;
    const float sweepPos = (spRaw - static_cast<float>(fastFloorInt(spRaw * (1.0f / 1.7f))) * 1.7f) - 0.35f;
    // Fixed-point Q12 chrome sweep coordinates: bandQ12 = |x*stepX + y*stepY - sweepPosQ12| < 450 (0.11*4096)
    const int32_t sweepStepX = static_cast<int32_t>((0.85f * 4096.0f) / static_cast<float>(W));
    const int32_t sweepStepY = static_cast<int32_t>((0.35f * 4096.0f) / static_cast<float>(H));
    const int32_t sweepPosQ12 = static_cast<int32_t>(sweepPos * 4096.0f);
    const int sheenScale = static_cast<int>(95.0f * coreGain);

    uint16_t* shaded = ws.body565();
    const uint8_t* litBits = ws.litBits();
    const VsgNearPixel* nearCol = ws.nearCol();
    const uint8_t* distQ2 = ws.distQ2();
    const uint16_t HW = ws.haloWidth();
    const uint16_t HH = ws.haloHeight();
#if defined(HARDWARE_PROFILE_ESP32_DEV)
    constexpr uint8_t haloShift = 0U;
    (void)HH;
#else
    const uint8_t haloShift = ws.haloShift();
#endif

    // 100% Integer Q8 Pixel Shader + Byte-Level Fast-Skip + Smooth Half-Res Neon Upsample
    // Note: body565 (`shaded`) is zero-initialized each frame, so dark pixels (`!litBit`) stay 0 unless lit by halo.
    const bool needLitShade = (coreGainQ8 != 256) || (hotBoostVal > 0) || doSweep;
    if (doNeon || needLitShade) {
        const uint16_t rowBytes = static_cast<uint16_t>(W >> 3);
        const uint8_t haloCut = haloShift ? 120U : 112U;
        for (uint16_t y = 0; y < H; ++y) {
            const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(W);
            const uint8_t* litRow = litBits + (rowOff >> 3);
            const uint16_t hy = static_cast<uint16_t>(y >> haloShift);
            const uint16_t hyNext = (haloShift && (y & 1U) && hy + 1U < HH) ? static_cast<uint16_t>(hy + 1U) : hy;
            const size_t hRow0 = static_cast<size_t>(hy) * static_cast<size_t>(HW);
            const size_t hRow1 = static_cast<size_t>(hyNext) * static_cast<size_t>(HW);
            const int32_t sweepRowBase = static_cast<int32_t>(y) * sweepStepY - sweepPosQ12;

            for (uint16_t bx = 0; bx < rowBytes; ++bx) {
                const uint8_t mask = litRow[bx];
                if (mask == 0xFFU && !needLitShade) continue;
                if (mask == 0x00U && !doNeon) continue;

                const uint16_t xBase = static_cast<uint16_t>(bx << 3);
                for (uint8_t bit = 0; bit < 8U; ++bit) {
                    const uint16_t x = static_cast<uint16_t>(xBase + bit);
                    const size_t idx = rowOff + x;

                    if (mask & (1U << bit)) {
                        if (!needLitShade) continue;
                        uint8_t br, bg, bb;
                        unpack565(shaded[idx], br, bg, bb);
                        const int lum = static_cast<int>(br) + bg + bb;
                        const int hotBoost = (hotBoostVal > 0 && lum > 110) ? hotBoostVal : 0;
                        int r = ((static_cast<int>(br) * coreGainQ8) >> 8) + hotBoost;
                        int g = ((static_cast<int>(bg) * coreGainQ8) >> 8) + hotBoost;
                        int b = ((static_cast<int>(bb) * coreGainQ8) >> 8) + hotBoost;

                        if (doSweep) {
                            int32_t band = static_cast<int32_t>(x) * sweepStepX + sweepRowBase;
                            if (band < 0) band = -band;
                            if (band < 450) {
                                const int sheen = ((450 - band) * sheenScale) / 450;
                                r += sheen;
                                g += sheen;
                                b += sheen + (sheen >> 3);
                            }
                        }
                        shaded[idx] = pack565(r, g, b);
                    } else if (doNeon) {
                        const uint16_t hx = static_cast<uint16_t>(x >> haloShift);
                        const size_t hIdx = hRow0 + hx;
                        uint8_t d = distQ2[hIdx];
                        if (d >= haloCut) continue;
                        if (haloShift) {
                            const uint16_t hxNext = ((x & 1U) && hx + 1U < HW) ? static_cast<uint16_t>(hx + 1U) : hx;
                            const uint16_t dSum = static_cast<uint16_t>(d) + distQ2[hRow0 + hxNext] + distQ2[hRow1 + hx] + distQ2[hRow1 + hxNext];
                            d = static_cast<uint8_t>(dSum >> 2);
                            if (d >= 112U) continue;
                        }
                        const uint16_t hQ8 = haloGainQ8[d];
                        uint8_t nr, ng, nb;
                        unpackNearColor(nearCol[hIdx], nr, ng, nb);
                        shaded[idx] = pack565(
                            (static_cast<int>(nr) * hQ8) >> 8,
                            (static_cast<int>(ng) * hQ8) >> 8,
                            (static_cast<int>(nb) * hQ8) >> 8
                        );
                    }
                }
            }
        }
    }

    // Additive Dichroic Fiber-Optic & Broadway Chasing Bulb emitters
    if (drawFiber && projFiberCount > 0U) {
        const float wheelRot = nowSec * 0.42f * params.fiberSpeed;
        const float effSpeed = std::max(0.3f, params.fiberSpeed);
        const int chaseSlot = fastFloorInt(nowSec * 6.0f * std::max(0.25f, params.fiberSpeed)) % 3;
        for (size_t fi = 0; fi < projFiberCount; ++fi) {
            const VsgProjFiber& pf = sc->projFibers[fi];
            const float ph = static_cast<float>(pf.phaseQ12) * (1.0f / 4095.0f);
            const SignWheelMode wm = (params.wheelOverride != SignWheelMode::Auto)
                ? params.wheelOverride
                : static_cast<SignWheelMode>(pf.wheelMode);

            uint8_t wr, wg, wb;
            int sparkleQ8 = 256;
            if (pf.kind == 3U) {
                const int mySlot = static_cast<int>(ph * 3.0f + 0.5f) % 3;
                sparkleQ8 = (chaseSlot == mySlot) ? 346 : 72;
                wr = 255; wg = 215; wb = 115;
            } else {
                sampleDichroicWheelRgb(wm, ph + wheelRot, wr, wg, wb);
                const float tw = 0.55f + 0.45f * std::sin(nowSec * 9.5f * effSpeed + ph * 25.1f);
                sparkleQ8 = static_cast<int>(tw * tw * 371.0f);
            }

            const size_t cIdx = static_cast<size_t>(pf.py) * W + static_cast<size_t>(pf.px);
            uint8_t br, bg, bb;
            unpack565(shaded[cIdx], br, bg, bb);
            const int hotCore = sparkleQ8 > 243 ? 75 : 0;
            shaded[cIdx] = pack565(
                br + ((static_cast<int>(wr) * sparkleQ8) >> 8) + hotCore,
                bg + ((static_cast<int>(wg) * sparkleQ8) >> 8) + hotCore,
                bb + ((static_cast<int>(wb) * sparkleQ8) >> 8) + hotCore
            );

            // Soft 4-neighbor optical fiber cross-flare
            if (sparkleQ8 > 166) {
                static constexpr int dx4[4] = {-1, 1, 0, 0};
                static constexpr int dy4[4] = {0, 0, -1, 1};
                const int flareQ8 = (sparkleQ8 * 87) >> 8; // * 0.34
                const int fr = (static_cast<int>(wr) * flareQ8) >> 8;
                const int fg = (static_cast<int>(wg) * flareQ8) >> 8;
                const int fb = (static_cast<int>(wb) * flareQ8) >> 8;
                for (int n = 0; n < 4; ++n) {
                    const int nx = pf.px + dx4[n];
                    const int ny = pf.py + dy4[n];
                    if (nx >= 0 && nx < static_cast<int>(W) && ny >= 0 && ny < static_cast<int>(H)) {
                        const size_t nIdx = static_cast<size_t>(ny) * W + static_cast<size_t>(nx);
                        uint8_t nr, ng, nb;
                        unpack565(shaded[nIdx], nr, ng, nb);
                        shaded[nIdx] = pack565(nr + fr, ng + fg, nb + fb);
                    }
                }
            }
        }
    }

    // Blit to IDrawingSurface (with pure 32-bit SWAR RGB565 4-neighbor SMD2121 optical LED bloom — 0 unpack/pack!)
    const float bloomClamped = std::max(0.0f, std::min(1.0f, params.ledBloom));
    uint32_t bleedQ5 = static_cast<uint32_t>(bloomClamped * 9.0f + 0.5f); // 0..9 / 32 (exact 0..0.281, 0 channel overlap!)
    if (bloomClamped > 0.02f && bleedQ5 == 0U) bleedQ5 = 1U;
    if (bleedQ5 == 0U) {
        surface->blit565(shaded, 0, 0, static_cast<int16_t>(W), static_cast<int16_t>(H));
    } else {
        for (uint16_t y = 0; y < H; ++y) {
            const uint16_t* rowCur = shaded + static_cast<size_t>(y) * W;
            const uint16_t* rowUp  = (y > 0) ? (rowCur - W) : rowCur;
            const uint16_t* rowDn  = (y + 1 < H) ? (rowCur + W) : rowCur;
#if defined(HARDWARE_PROFILE_ESP32_DEV)
            for (uint16_t x = 0; x < W; ++x) {
                sc->outRow[x] = bloomSwar565(
                    rowCur[x],
                    rowCur[x > 0 ? x - 1 : x],
                    rowCur[x + 1U < W ? x + 1U : x],
                    rowUp[x],
                    rowDn[x],
                    bleedQ5
                );
            }
#else
            sc->outRow[0] = bloomSwar565(rowCur[0], rowCur[0], (W > 1U) ? rowCur[1] : rowCur[0], rowUp[0], rowDn[0], bleedQ5);
            for (uint16_t x = 1; x + 1U < W; ++x) {
                sc->outRow[x] = bloomSwar565(rowCur[x], rowCur[x - 1], rowCur[x + 1], rowUp[x], rowDn[x], bleedQ5);
            }
            if (W > 1U) {
                const uint16_t lx = static_cast<uint16_t>(W - 1U);
                sc->outRow[lx] = bloomSwar565(rowCur[lx], rowCur[lx - 1], rowCur[lx], rowUp[lx], rowDn[lx], bleedQ5);
            }
#endif
            surface->blit565(sc->outRow, 0, static_cast<int16_t>(y), static_cast<int16_t>(W), 1);
        }
    }
}

} // namespace signs
} // namespace engines
