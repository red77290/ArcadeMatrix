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
#endif

namespace engines {
namespace signs {

namespace {

inline void* allocSignMem(size_t bytes, bool preferPsram) {
    if (bytes == 0) return nullptr;
#if defined(ESP32) && !defined(UNIT_TEST)
    if (preferPsram) {
        void* p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (p) return p;
    }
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

VSG_SIZE_OPT uint16_t scale565(uint16_t c, float gain, int addAll = 0) {
    uint8_t r, g, b;
    unpack565(c, r, g, b);
    return pack565(
        static_cast<int>(r * gain) + addAll,
        static_cast<int>(g * gain) + addAll,
        static_cast<int>(b * gain) + addAll
    );
}

inline bool strEqIgnoreCase(const char* a, const char* b) {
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

    inline void project(float lx, float ly, float lz, float& outX, float& outY, float& outPersp) const {
        const float wx = lx * Ex0 + ly * Ey0 + lz * Ez0;
        const float wy = lx * Ex1 + ly * Ey1 + lz * Ez1;
        const float wz = lx * Ex2 + ly * Ey2 + lz * Ez2;
        const float zc = std::max(0.18f, wz + camDist);
        outPersp = camDist / zc;
        outX = halfW + wx * fScale * outPersp;
        outY = halfH + wy * fScale * outPersp;
    }
};

void fillCompoundPolygon(
    VsgFrameWorkspace& ws,
    uint16_t ringOffset,
    uint16_t ringCount,
    bool evenOdd,
    uint16_t color565
) {
    VsgWorkScratch* sc = ws.scratch();
    const int16_t W = static_cast<int16_t>(ws.width());
    const int16_t H = static_cast<int16_t>(ws.height());
    uint16_t* body = ws.body565();
    uint8_t* cov = ws.cov8();

    float minYf = 1e9f, maxYf = -1e9f;
    for (uint16_t r = 0; r < ringCount; ++r) {
        const uint16_t idx = static_cast<uint16_t>(ringOffset + r);
        const uint16_t n = sc->ringCount[idx];
        if (n < 3) continue;
        const uint16_t st = sc->ringStart[idx];
        for (uint16_t i = 0; i < n; ++i) {
            const float py = sc->projPts[st + i].y;
            if (py < minYf) minYf = py;
            if (py > maxYf) maxYf = py;
        }
    }
    if (minYf > maxYf) return;

    const int16_t y0 = std::max<int16_t>(0, static_cast<int16_t>(std::floor(minYf)));
    const int16_t y1 = std::min<int16_t>(static_cast<int16_t>(H - 1), static_cast<int16_t>(std::ceil(maxYf)));

    for (int16_t y = y0; y <= y1; ++y) {
        const float sy = static_cast<float>(y) + 0.5f;
        size_t hitCount = 0;

        for (uint16_t r = 0; r < ringCount; ++r) {
            const uint16_t idx = static_cast<uint16_t>(ringOffset + r);
            const uint16_t n = sc->ringCount[idx];
            if (n < 3) continue;
            const uint16_t st = sc->ringStart[idx];

            for (uint16_t i = 0; i < n; ++i) {
                const VsgProjPt& a = sc->projPts[st + i];
                const VsgProjPt& b = sc->projPts[st + ((i + 1U) % n)];
                if ((a.y <= sy && b.y > sy) || (b.y <= sy && a.y > sy)) {
                    if (hitCount < 64U) {
                        sc->xHits[hitCount].x = a.x + ((sy - a.y) / (b.y - a.y)) * (b.x - a.x);
                        sc->xHits[hitCount].dir = (b.y > a.y) ? 1 : -1;
                        ++hitCount;
                    }
                }
            }
        }

        if (hitCount < 2U) continue;
        for (size_t i = 1; i < hitCount; ++i) {
            const VsgScanHit key = sc->xHits[i];
            size_t j = i;
            while (j > 0 && sc->xHits[j - 1].x > key.x) {
                sc->xHits[j] = sc->xHits[j - 1];
                --j;
            }
            sc->xHits[j] = key;
        }

        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(W);
        if (evenOdd) {
            const size_t pairs = hitCount & ~size_t(1);
            for (size_t k = 0; k < pairs; k += 2) {
                const int16_t xa = std::max<int16_t>(0, static_cast<int16_t>(std::ceil(sc->xHits[k].x - 0.5f)));
                const int16_t xb = std::min<int16_t>(static_cast<int16_t>(W - 1), static_cast<int16_t>(std::floor(sc->xHits[k + 1].x - 0.5f)));
                for (int16_t x = xa; x <= xb; ++x) {
                    body[rowOff + x] = color565;
                    cov[rowOff + x] = 255U;
                }
            }
        } else {
            int winding = 0;
            float spanStart = 0.0f;
            for (size_t k = 0; k < hitCount; ++k) {
                const int prev = winding;
                winding += sc->xHits[k].dir;
                if (prev == 0 && winding != 0) {
                    spanStart = sc->xHits[k].x;
                } else if (prev != 0 && winding == 0) {
                    const int16_t xa = std::max<int16_t>(0, static_cast<int16_t>(std::ceil(spanStart - 0.5f)));
                    const int16_t xb = std::min<int16_t>(static_cast<int16_t>(W - 1), static_cast<int16_t>(std::floor(sc->xHits[k].x - 0.5f)));
                    for (int16_t x = xa; x <= xb; ++x) {
                        body[rowOff + x] = color565;
                        cov[rowOff + x] = 255U;
                    }
                }
            }
        }
    }
}

void drawCapsuleSegment(
    VsgFrameWorkspace& ws,
    float ax,
    float ay,
    float bx,
    float by,
    float radiusPx,
    uint16_t color565
) {
    const int16_t W = static_cast<int16_t>(ws.width());
    const int16_t H = static_cast<int16_t>(ws.height());
    uint16_t* body = ws.body565();
    uint8_t* cov = ws.cov8();

    const float r = std::max(0.55f, radiusPx);
    const float rSq = r * r;
    const int16_t x0 = std::max<int16_t>(0, static_cast<int16_t>(std::floor(std::min(ax, bx) - r)));
    const int16_t x1 = std::min<int16_t>(static_cast<int16_t>(W - 1), static_cast<int16_t>(std::ceil(std::max(ax, bx) + r)));
    const int16_t y0 = std::max<int16_t>(0, static_cast<int16_t>(std::floor(std::min(ay, by) - r)));
    const int16_t y1 = std::min<int16_t>(static_cast<int16_t>(H - 1), static_cast<int16_t>(std::ceil(std::max(ay, by) + r)));
    if (x0 > x1 || y0 > y1) return;

    const float vx = bx - ax;
    const float vy = by - ay;
    const float lenSq = vx * vx + vy * vy;

    for (int16_t y = y0; y <= y1; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(W);
        for (int16_t x = x0; x <= x1; ++x) {
            const float px = static_cast<float>(x) + 0.5f;
            float t = 0.0f;
            if (lenSq > 1e-5f) {
                t = ((px - ax) * vx + (py - ay) * vy) / lenSq;
                if (t < 0.0f) t = 0.0f;
                else if (t > 1.0f) t = 1.0f;
            }
            const float dx = px - (ax + t * vx);
            const float dy = py - (ay + t * vy);
            if (dx * dx + dy * dy <= rSq) {
                body[rowOff + x] = color565;
                cov[rowOff + x] = 255U;
            }
        }
    }
}

__attribute__((noinline))
void fillQuadProjected(
    VsgFrameWorkspace& ws,
    const VsgProjPt q[4],
    uint16_t color565
) {
    VsgWorkScratch* sc = ws.scratch();
    sc->projPts[0] = q[0];
    sc->projPts[1] = q[1];
    sc->projPts[2] = q[2];
    sc->projPts[3] = q[3];
    sc->ringStart[0] = 0;
    sc->ringCount[0] = 4;
    sc->ringClosed[0] = 1;
    fillCompoundPolygon(ws, 0, 1, true, color565);
}

void fillRadialAcrylicQuad(
    VsgFrameWorkspace& ws,
    const VsgProjPt q[4],
    float cx,
    float cy,
    float radiusPx,
    uint16_t center565,
    uint16_t edge565
) {
    // Fill base with edge color, then blend warm backlit center hotspot inside quad
    fillQuadProjected(ws, q, edge565);
    uint8_t cr, cg, cb, er, eg, eb;
    unpack565(center565, cr, cg, cb);
    unpack565(edge565, er, eg, eb);

    const int16_t W = static_cast<int16_t>(ws.width());
    const int16_t H = static_cast<int16_t>(ws.height());
    uint16_t* body = ws.body565();

    float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
    for (int i = 0; i < 4; ++i) {
        if (q[i].x < minX) minX = q[i].x;
        if (q[i].x > maxX) maxX = q[i].x;
        if (q[i].y < minY) minY = q[i].y;
        if (q[i].y > maxY) maxY = q[i].y;
    }
    const int16_t x0 = std::max<int16_t>(0, static_cast<int16_t>(std::floor(minX)));
    const int16_t x1 = std::min<int16_t>(static_cast<int16_t>(W - 1), static_cast<int16_t>(std::ceil(maxX)));
    const int16_t y0 = std::max<int16_t>(0, static_cast<int16_t>(std::floor(minY)));
    const int16_t y1 = std::min<int16_t>(static_cast<int16_t>(H - 1), static_cast<int16_t>(std::ceil(maxY)));
    const float invR = 1.0f / std::max(4.0f, radiusPx);

    for (int16_t y = y0; y <= y1; ++y) {
        const float py = static_cast<float>(y) + 0.5f;
        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(W);
        for (int16_t x = x0; x <= x1; ++x) {
            if (body[rowOff + x] != edge565) continue;
            const float px = static_cast<float>(x) + 0.5f;
            const float d = std::sqrt((px - cx) * (px - cx) + (py - cy) * (py - cy)) * invR;
            const float t = d > 1.0f ? 1.0f : d;
            const float wCenter = 1.0f - t * t * (3.0f - 2.0f * t);
            body[rowOff + x] = pack565(
                static_cast<int>(er + (cr - er) * wCenter),
                static_cast<int>(eg + (cg - eg) * wCenter),
                static_cast<int>(eb + (cb - eb) * wCenter)
            );
        }
    }
}

float computeBallastGain(uint32_t elapsedMs, float nowSec, uint8_t group, float gasFlicker) {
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

void sampleDichroicWheelRgb(SignWheelMode mode, float phase01, uint8_t& outR, uint8_t& outG, uint8_t& outB) {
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

    float p = phase01 - std::floor(phase01);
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
    const float f = scaled - std::floor(scaled);
    outR = static_cast<uint8_t>(pal[idx0][0] + (pal[idx1][0] - pal[idx0][0]) * f);
    outG = static_cast<uint8_t>(pal[idx0][1] + (pal[idx1][1] - pal[idx0][1]) * f);
    outB = static_cast<uint8_t>(pal[idx0][2] + (pal[idx1][2] - pal[idx0][2]) * f);
}

struct FaceMapSpec {
    int8_t cubeFace; // -1 = planar XY at z=planeZ; 0..3 = Cube4 face at radius planeZ
    float scaleX;
    float scaleY;
    float planeZ;

    void map(float lx, float ly, float& x3, float& y3, float& z3) const {
        const float u = lx * scaleX;
        const float v = ly * scaleY;
        y3 = v;
        if (cubeFace < 0) {
            x3 = u; z3 = planeZ;
        } else if (cubeFace == 0) {
            x3 = u; z3 = -planeZ;
        } else if (cubeFace == 1) {
            x3 = planeZ; z3 = u;
        } else if (cubeFace == 2) {
            x3 = -u; z3 = planeZ;
        } else {
            x3 = -planeZ; z3 = -u;
        }
    }
};

__attribute__((noinline))
void drawVectorFace3D(
    VsgFrameWorkspace& ws,
    const Camera3D& cam,
    const DecodedVsgSign& sign,
    const FaceMapSpec& mapper,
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
        const float bEnv = (0.30f + 0.70f * gains[0]) * shadeGain;

        VsgProjPt outerQ[4];
        float persp = 1.0f;
        const float corners[4][2] = {{-bw, -bh}, {bw, -bh}, {bw, bh}, {-bw, bh}};
        for (int i = 0; i < 4; ++i) {
            float x3, y3, z3;
            mapper.map(corners[i][0], corners[i][1], x3, y3, z3);
            cam.project(x3, y3, z3, outerQ[i].x, outerQ[i].y, persp);
        }
        fillQuadProjected(ws, outerQ, scale565(sign.boxBorder565, bEnv, glintAdd));

        const float padW = std::max(0.03f, bw * 0.036f);
        const float padH = std::max(0.03f, bh * 0.052f);
        VsgProjPt innerQ[4];
        const float inCorners[4][2] = {
            {-bw + padW, -bh + padH}, {bw - padW, -bh + padH},
            {bw - padW, bh - padH},   {-bw + padW, bh - padH}
        };
        for (int i = 0; i < 4; ++i) {
            float x3, y3, z3;
            mapper.map(inCorners[i][0], inCorners[i][1], x3, y3, z3);
            cam.project(x3, y3, z3, innerQ[i].x, innerQ[i].y, persp);
        }
        float cx3, cy3, cz3, cpx, cpy;
        mapper.map(0.0f, 0.0f, cx3, cy3, cz3);
        cam.project(cx3, cy3, cz3, cpx, cpy, persp);
        const float rdx = innerQ[1].x - innerQ[0].x;
        const float rdy = innerQ[2].y - innerQ[1].y;
        const float rPx = std::sqrt(rdx * rdx + rdy * rdy) * 0.58f;
        fillRadialAcrylicQuad(
            ws,
            innerQ,
            cpx,
            cpy,
            rPx,
            scale565(sign.boxFill565, bEnv, glintAdd),
            scale565(sign.boxEdge565, bEnv, glintAdd / 2)
        );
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

        uint16_t ptCursor = 0;
        uint16_t ringCursor = 0;
        float avgScale = 1.0f;

        for (uint16_t r = 0; r < ly.ringCount; ++r) {
            if (ringCursor >= VsgWorkScratch::kMaxRingSpans) break;
            const VsgRingDesc& rd = sign.rings[ly.startRing + r];
            if (ptCursor + rd.vertexCount > VsgWorkScratch::kMaxProjPts) break;

            sc->ringStart[ringCursor] = ptCursor;
            sc->ringCount[ringCursor] = rd.vertexCount;
            sc->ringClosed[ringCursor] = rd.closed ? 1U : 0U;

            for (uint16_t i = 0; i < rd.vertexCount; ++i) {
                const VsgVertexIso& v = sign.vertices[rd.startVertex + i];
                float x3, y3, z3, pScale;
                mapper.map(v.x, v.y, x3, y3, z3);
                cam.project(x3, y3, z3, sc->projPts[ptCursor].x, sc->projPts[ptCursor].y, pScale);
                if (i == 0) avgScale = pScale;
                ++ptCursor;
            }
            ++ringCursor;
        }

        if (ringCursor == 0) continue;

        if (ly.strokeOnly) {
            const float radiusPx = std::max(0.60f, ly.strokeWidthIso * cam.fScale * avgScale * 0.5f);
            for (uint16_t r = 0; r < ringCursor; ++r) {
                const uint16_t n = sc->ringCount[r];
                if (n < 2) continue;
                const uint16_t st = sc->ringStart[r];
                const uint16_t segs = sc->ringClosed[r] ? n : static_cast<uint16_t>(n - 1U);
                for (uint16_t i = 0; i < segs; ++i) {
                    const VsgProjPt& a = sc->projPts[st + i];
                    const VsgProjPt& b = sc->projPts[st + ((i + 1U) % n)];
                    drawCapsuleSegment(ws, a.x, a.y, b.x, b.y, radiusPx, col565);
                }
            }
        } else {
            fillCompoundPolygon(ws, 0, ringCursor, ly.evenOdd, col565);
        }
    }
}

__attribute__((noinline))
void computeChamferDistanceTransform(VsgFrameWorkspace& ws, uint16_t fallbackNeon565) {
    const int W = ws.width();
    const int H = ws.height();
    const uint16_t* body = ws.body565();
    const uint8_t* cov = ws.cov8();
    uint16_t* nearCol = ws.near565();
    uint8_t* dist = ws.distQ2();

    // Initialize: inside lit glyph -> dist=0, nearCol=body (or fallbackNeon if dark ink on lightbox)
    for (int i = 0; i < W * H; ++i) {
        if (cov[i] >= 110U) {
            dist[i] = 0U;
            uint8_t r, g, b;
            unpack565(body[i], r, g, b);
            nearCol[i] = (static_cast<int>(r) + g + b < 75) ? fallbackNeon565 : body[i];
        } else {
            dist[i] = 255U;
            nearCol[i] = fallbackNeon565;
        }
    }

    // Forward pass (Chamfer 4-6 in Q2 units => orthogonal=4 (1.0px), diagonal=6 (1.5px))
    for (int y = 0; y < H; ++y) {
        const int row = y * W;
        for (int x = 0; x < W; ++x) {
            const int idx = row + x;
            uint8_t best = dist[idx];
            if (best == 0U) continue;
            uint16_t bestCol = nearCol[idx];

            if (x > 0 && dist[idx - 1] < 250U) {
                const uint8_t cand = static_cast<uint8_t>(dist[idx - 1] + 4U);
                if (cand < best) { best = cand; bestCol = nearCol[idx - 1]; }
            }
            if (y > 0) {
                const int up = idx - W;
                if (dist[up] < 250U) {
                    const uint8_t cand = static_cast<uint8_t>(dist[up] + 4U);
                    if (cand < best) { best = cand; bestCol = nearCol[up]; }
                }
                if (x > 0 && dist[up - 1] < 248U) {
                    const uint8_t cand = static_cast<uint8_t>(dist[up - 1] + 6U);
                    if (cand < best) { best = cand; bestCol = nearCol[up - 1]; }
                }
                if (x + 1 < W && dist[up + 1] < 248U) {
                    const uint8_t cand = static_cast<uint8_t>(dist[up + 1] + 6U);
                    if (cand < best) { best = cand; bestCol = nearCol[up + 1]; }
                }
            }
            dist[idx] = best;
            nearCol[idx] = bestCol;
        }
    }

    // Backward pass
    for (int y = H - 1; y >= 0; --y) {
        const int row = y * W;
        for (int x = W - 1; x >= 0; --x) {
            const int idx = row + x;
            uint8_t best = dist[idx];
            if (best == 0U) continue;
            uint16_t bestCol = nearCol[idx];

            if (x + 1 < W && dist[idx + 1] < 250U) {
                const uint8_t cand = static_cast<uint8_t>(dist[idx + 1] + 4U);
                if (cand < best) { best = cand; bestCol = nearCol[idx + 1]; }
            }
            if (y + 1 < H) {
                const int dn = idx + W;
                if (dist[dn] < 250U) {
                    const uint8_t cand = static_cast<uint8_t>(dist[dn] + 4U);
                    if (cand < best) { best = cand; bestCol = nearCol[dn]; }
                }
                if (x + 1 < W && dist[dn + 1] < 248U) {
                    const uint8_t cand = static_cast<uint8_t>(dist[dn + 1] + 6U);
                    if (cand < best) { best = cand; bestCol = nearCol[dn + 1]; }
                }
                if (x > 0 && dist[dn - 1] < 248U) {
                    const uint8_t cand = static_cast<uint8_t>(dist[dn - 1] + 6U);
                    if (cand < best) { best = cand; bestCol = nearCol[dn - 1]; }
                }
            }
            dist[idx] = best;
            nearCol[idx] = bestCol;
        }
    }
}

void buildSignFiberEmitters(DecodedVsgSign& outSign) {
    if (outSign.fiberStyle == SignFiberStyle::Contour) {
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
                outSign.fibers.push_back(em);
                ++emitted;
            }
        }
    } else if (outSign.fiberStyle == SignFiberStyle::Starburst) {
        for (int ray = 0; ray < 12; ++ray) {
            const float ang = (static_cast<float>(ray) / 12.0f) * 6.2831853f;
            for (int s = 1; s <= 7; ++s) {
                const float rad = 0.16f + static_cast<float>(s) * 0.14f;
                VsgFiberEmitter em{};
                em.lx = std::cos(ang) * rad * std::max(1.0f, outSign.signHalfW);
                em.ly = std::sin(ang) * rad * 0.85f;
                em.phase = static_cast<float>(s) * 0.12f + static_cast<float>(ray) * 0.04f;
                em.kind = 1U;
                outSign.fibers.push_back(em);
            }
        }
    } else if (outSign.fiberStyle == SignFiberStyle::Stars) {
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
            outSign.fibers.push_back(em);
        }
    } else if (outSign.fiberStyle == SignFiberStyle::Bulbs) {
        const float bw = std::min(1.85f, outSign.signHalfW * 1.10f + 0.04f);
        const float bh = std::min(0.92f, outSign.signHalfH * 1.12f + 0.04f);
        const int nx = 14;
        const int ny = 6;
        int idx = 0;
        for (int i = 0; i <= nx; ++i) {
            const float x = -bw + (2.0f * bw * i) / nx;
            outSign.fibers.push_back({x, -bh, static_cast<float>(idx++ % 3) / 3.0f, 3U});
        }
        for (int i = 1; i < ny; ++i) {
            const float y = -bh + (2.0f * bh * i) / ny;
            outSign.fibers.push_back({bw, y, static_cast<float>(idx++ % 3) / 3.0f, 3U});
        }
        for (int i = nx; i >= 0; --i) {
            const float x = -bw + (2.0f * bw * i) / nx;
            outSign.fibers.push_back({x, bh, static_cast<float>(idx++ % 3) / 3.0f, 3U});
        }
        for (int i = ny - 1; i >= 1; --i) {
            const float y = -bh + (2.0f * bh * i) / ny;
            outSign.fibers.push_back({-bw, y, static_cast<float>(idx++ % 3) / 3.0f, 3U});
        }
    }
}

} // namespace

bool VsgFrameWorkspace::ensure(uint16_t w, uint16_t h, bool preferPsram) {
    if (w == 0 || h == 0 || w > VsgWorkScratch::kMaxRowWidth || h > 256U) {
        return false;
    }
    if (ready() && m_w == w && m_h == h) {
        return true;
    }
    release();

    const size_t pxCount = static_cast<size_t>(w) * static_cast<size_t>(h);
    m_body565 = static_cast<uint16_t*>(allocSignMem(pxCount * sizeof(uint16_t), preferPsram));
    m_near565 = static_cast<uint16_t*>(allocSignMem(pxCount * sizeof(uint16_t), preferPsram));
    m_distQ2  = static_cast<uint8_t*>(allocSignMem(pxCount, preferPsram));
    m_cov8    = static_cast<uint8_t*>(allocSignMem(pxCount, preferPsram));
    m_scratch = static_cast<VsgWorkScratch*>(allocSignMem(sizeof(VsgWorkScratch), preferPsram));

    if (!ready()) {
        release();
        return false;
    }
    m_w = w;
    m_h = h;
    return true;
}

void VsgFrameWorkspace::release() {
    freeSignMem(m_body565); m_body565 = nullptr;
    freeSignMem(m_near565); m_near565 = nullptr;
    freeSignMem(m_distQ2);  m_distQ2  = nullptr;
    freeSignMem(m_cov8);    m_cov8    = nullptr;
    freeSignMem(m_scratch); m_scratch = nullptr;
    m_w = 0;
    m_h = 0;
}

uint32_t computeVsgCrc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = -(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

bool validateVsgHeaderAndCrc(const uint8_t* data, size_t len, uint32_t* outCrc) {
    if (!data || len < 28U || len > kVsgMaxFileBytes) return false;
    if (readU32LE(data) != kVsgMagic) return false;
    if (data[4] != kVsgVersion) return false;
    const uint8_t layerCount = data[7];
    if (layerCount == 0 || layerCount > kVsgMaxLayers) return false;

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

    size_t off = 24U;
    const size_t limitOff = len - 4U;
    size_t totalVerts = 0;

    outSign.layers.reserve(layerCount);
    for (uint8_t l = 0; l < layerCount; ++l) {
        if (off + 8U > limitOff) { outSign.clearRelease(); return false; }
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
            if (off + 2U > limitOff) { outSign.clearRelease(); return false; }
            const uint16_t rh = readU16LE(data + off);
            off += 2U;
            const uint16_t vCount = rh & 0x7FFFU;
            const bool closed = (rh & 0x8000U) != 0U;
            if (vCount == 0 || totalVerts + vCount > kVsgMaxTotalVertices || off + static_cast<size_t>(vCount) * 4U > limitOff) {
                outSign.clearRelease();
                return false;
            }

            VsgRingDesc rd{};
            rd.startVertex = static_cast<uint16_t>(outSign.vertices.size());
            rd.vertexCount = vCount;
            rd.closed = closed;
            outSign.rings.push_back(rd);

            for (uint16_t i = 0; i < vCount; ++i) {
                const uint16_t qx = readU16LE(data + off);
                const uint16_t qy = readU16LE(data + off + 2);
                off += 4U;
                VsgVertexIso v{};
                v.x = ((static_cast<float>(qx) / 2048.0f) - 1.0f) * outSign.signHalfW;
                v.y = ((static_cast<float>(qy) / 2048.0f) - 1.0f) * outSign.signHalfH;
                outSign.vertices.push_back(v);
            }
            totalVerts += vCount;
        }
        outSign.layers.push_back(ly);
    }

    if (off + static_cast<size_t>(customFiberCount) * 6U > limitOff) {
        outSign.clearRelease();
        return false;
    }

    buildSignFiberEmitters(outSign);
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
        outSign.fibers.push_back(em);
    }

    outSign.valid = true;
    return true;
}

SignMode3D parseSignMode3D(const char* str) {
    if (!str || str[0] == '\0' || strEqIgnoreCase(str, "auto")) return SignMode3D::Auto;
    if (strEqIgnoreCase(str, "2d") || strEqIgnoreCase(str, "front")) return SignMode3D::Front2D;
    if (strEqIgnoreCase(str, "spin360") || strEqIgnoreCase(str, "spin")) return SignMode3D::Spin360;
    if (strEqIgnoreCase(str, "gimbal")) return SignMode3D::Gimbal;
    if (strEqIgnoreCase(str, "cube4") || strEqIgnoreCase(str, "cube")) return SignMode3D::Cube4;
    return SignMode3D::Auto;
}

const char* signMode3DToStr(SignMode3D mode) {
    switch (mode) {
        case SignMode3D::Front2D: return "2d";
        case SignMode3D::Spin360: return "spin360";
        case SignMode3D::Gimbal:  return "gimbal";
        case SignMode3D::Cube4:   return "cube4";
        default:                  return "auto";
    }
}

SignWheelMode parseSignWheelMode(const char* str) {
    if (!str || str[0] == '\0' || strEqIgnoreCase(str, "auto")) return SignWheelMode::Auto;
    if (strEqIgnoreCase(str, "rainbow")) return SignWheelMode::Rainbow;
    if (strEqIgnoreCase(str, "sega")) return SignWheelMode::Sega;
    if (strEqIgnoreCase(str, "gold_cyan")) return SignWheelMode::GoldCyan;
    if (strEqIgnoreCase(str, "danmaku")) return SignWheelMode::Danmaku;
    if (strEqIgnoreCase(str, "xbox")) return SignWheelMode::Xbox;
    return SignWheelMode::Auto;
}

const char* signWheelModeToStr(SignWheelMode mode) {
    switch (mode) {
        case SignWheelMode::Rainbow:  return "rainbow";
        case SignWheelMode::Sega:     return "sega";
        case SignWheelMode::GoldCyan: return "gold_cyan";
        case SignWheelMode::Danmaku:  return "danmaku";
        case SignWheelMode::Xbox:     return "xbox";
        default:                      return "auto";
    }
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
    std::memset(ws.cov8(), 0, pxCount);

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
    // Uniform fit scale so primary sign cleanly fits any panel aspect (4:1, 2:1, 1:1, 1:2 TATE)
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

        float persp = 1.0f;
        if (cam.Oy < -Sy) {
            VsgProjPt roof[4];
            cam.project(-S, -Sy, -S, roof[0].x, roof[0].y, persp);
            cam.project( S, -Sy, -S, roof[1].x, roof[1].y, persp);
            cam.project( S, -Sy,  S, roof[2].x, roof[2].y, persp);
            cam.project(-S, -Sy,  S, roof[3].x, roof[3].y, persp);
            fillQuadProjected(ws, roof, pack565(20, 26, 38));
        } else if (cam.Oy > Sy) {
            VsgProjPt floorQ[4];
            cam.project(-S, Sy,  S, floorQ[0].x, floorQ[0].y, persp);
            cam.project( S, Sy,  S, floorQ[1].x, floorQ[1].y, persp);
            cam.project( S, Sy, -S, floorQ[2].x, floorQ[2].y, persp);
            cam.project(-S, Sy, -S, floorQ[3].x, floorQ[3].y, persp);
            fillQuadProjected(ws, floorQ, pack565(12, 16, 24));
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

            auto mapFace = [&](float u, float v, float& x3, float& y3, float& z3) {
                y3 = v;
                if (faceIdx == 0) { x3 = u; z3 = -S; }
                else if (faceIdx == 1) { x3 = S; z3 = u; }
                else if (faceIdx == 2) { x3 = -u; z3 = S; }
                else { x3 = -S; z3 = -u; }
            };

            VsgProjPt fOuter[4], fInner[4];
            const float fInW = S * 0.94f, fInH = Sy * 0.90f;
            const float oc[4][2] = {{-S, -Sy}, {S, -Sy}, {S, Sy}, {-S, Sy}};
            const float ic[4][2] = {{-fInW, -fInH}, {fInW, -fInH}, {fInW, fInH}, {-fInW, fInH}};
            for (int c = 0; c < 4; ++c) {
                float x3, y3, z3;
                mapFace(oc[c][0], oc[c][1], x3, y3, z3);
                cam.project(x3, y3, z3, fOuter[c].x, fOuter[c].y, persp);
                mapFace(ic[c][0], ic[c][1], x3, y3, z3);
                cam.project(x3, y3, z3, fInner[c].x, fInner[c].y, persp);
            }
            fillQuadProjected(ws, fOuter, pack565(static_cast<int>(24 * shade), static_cast<int>(95 * shade), static_cast<int>(155 * shade)));

            if (fb->hasBox && drawBox) {
                const float bEnv = (0.30f + 0.70f * gains[0]) * shade;
                fillQuadProjected(ws, fInner, scale565(fb->boxBorder565, bEnv));
                VsgProjPt acQ[4];
                const float acW = fInW * 0.95f, acH = fInH * 0.91f;
                const float ac[4][2] = {{-acW, -acH}, {acW, -acH}, {acW, acH}, {-acW, acH}};
                for (int c = 0; c < 4; ++c) {
                    float x3, y3, z3;
                    mapFace(ac[c][0], ac[c][1], x3, y3, z3);
                    cam.project(x3, y3, z3, acQ[c].x, acQ[c].y, persp);
                }
                float cx3, cy3, cz3, cpx, cpy;
                mapFace(0.0f, 0.0f, cx3, cy3, cz3);
                cam.project(cx3, cy3, cz3, cpx, cpy, persp);
                const float acDx = acQ[1].x - acQ[0].x;
                const float acDy = acQ[2].y - acQ[1].y;
                const float rPx = std::sqrt(acDx * acDx + acDy * acDy) * 0.58f;
                fillRadialAcrylicQuad(ws, acQ, cpx, cpy, rPx, scale565(fb->boxFill565, bEnv), scale565(fb->boxEdge565, bEnv));
            } else {
                fillQuadProjected(ws, fInner, pack565(8, 11, 18));
            }

            const float padRatio = fb->hasBox ? 0.82f : 0.87f;
            const float logoScale = std::min(
                (S * padRatio) / std::max(0.05f, fb->signHalfW),
                (Sy * padRatio) / std::max(0.05f, fb->signHalfH)
            );

            if (drawBody) {
                const FaceMapSpec fm{static_cast<int8_t>(faceIdx), logoScale, logoScale, S};
                drawVectorFace3D(ws, cam, *fb, fm, gains, shade, 0, false, true);
            }

            if (drawFiber) {
                const uint8_t wm = static_cast<uint8_t>(fb->wheelMode);
                for (size_t fi = 0; fi < fb->fibers.size() && projFiberCount < VsgWorkScratch::kMaxProjFibers; ++fi) {
                    const VsgFiberEmitter& vf = fb->fibers[fi];
                    const float fu = vf.lx * logoScale;
                    const float fv = vf.ly * logoScale;
                    if (std::fabs(fu) > fInW || std::fabs(fv) > fInH) continue;
                    float x3, y3, z3, fpx, fpy;
                    mapFace(fu, fv, x3, y3, z3);
                    cam.project(x3, y3, z3, fpx, fpy, persp);
                    const int16_t ix = static_cast<int16_t>(std::floor(fpx));
                    const int16_t iy = static_cast<int16_t>(std::floor(fpy));
                    if (ix >= 0 && ix < static_cast<int16_t>(W) && iy >= 0 && iy < static_cast<int16_t>(H)) {
                        sc->projFibers[projFiberCount++] = {ix, iy, static_cast<uint16_t>(vf.phase * 4095.0f), vf.kind, wm};
                    }
                }
            }
        }
    } else if (effMode == SignMode3D::Front2D && std::fabs(yaw) < 0.005f && std::fabs(pitch) < 0.005f) {
        const Camera3D cam = Camera3D::make(W, H, 0.0f, 0.0f, 3.2f, 1.0f);
        const FaceMapSpec fm{-1, fitScale, fitScale, 0.0f};
        drawVectorFace3D(ws, cam, primarySign, fm, gains, 1.0f, 0, drawBox, drawBody);

        if (drawFiber) {
            float persp = 1.0f;
            const uint8_t wm = static_cast<uint8_t>(primarySign.wheelMode);
            for (size_t fi = 0; fi < primarySign.fibers.size() && projFiberCount < VsgWorkScratch::kMaxProjFibers; ++fi) {
                const VsgFiberEmitter& vf = primarySign.fibers[fi];
                float fpx, fpy;
                cam.project(vf.lx * fitScale, vf.ly * fitScale, 0.0f, fpx, fpy, persp);
                const int16_t ix = static_cast<int16_t>(std::floor(fpx));
                const int16_t iy = static_cast<int16_t>(std::floor(fpy));
                if (ix >= 0 && ix < static_cast<int16_t>(W) && iy >= 0 && iy < static_cast<int16_t>(H)) {
                    sc->projFibers[projFiberCount++] = {ix, iy, static_cast<uint16_t>(vf.phase * 4095.0f), vf.kind, wm};
                }
            }
        }
    } else {
        // Monolithic 3D solid-block extrusion (`Spin360`, `Gimbal`, or manual 3D orbit!)
        const float viewHalfW = std::max(1.0f, panelRatio);
        const float camDist = std::max(3.1f, viewHalfW * 2.05f);
        const Camera3D cam = Camera3D::make(W, H, yaw, pitch, camDist, 0.96f);
        const bool hasBox = primarySign.hasBox && drawBox;
        const float depthScale = std::max(0.15f, std::min(2.4f, params.depth3d));
        const float halfThick = (hasBox ? 0.125f : 0.062f) * depthScale;
        const bool frontVisible = cam.Oz <= 0.0f;
        const float uFlip = frontVisible ? 1.0f : -1.0f;
        const float nearZ = frontVisible ? -halfThick : halfThick;
        const float farZ = -nearZ;

        const float specDot = std::max(0.32f, std::fabs(cam.Ez2) * 0.85f + 0.15f);
        const float glintWave = std::max(0.0f, 1.0f - std::fabs(std::fabs(cam.Ez2) - 0.90f) * 4.5f);
        const int glintAdd = static_cast<int>(glintWave * glintWave * 36.0f);
        float persp = 1.0f;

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
                VsgProjPt wq[4];
                for (int c = 0; c < 4; ++c) {
                    cam.project(walls[wIdx].c[c][0], walls[wIdx].c[c][1], walls[wIdx].c[c][2], wq[c].x, wq[c].y, persp);
                }
                fillQuadProjected(
                    ws,
                    wq,
                    pack565(static_cast<int>(mr * walls[wIdx].sh), static_cast<int>(mg * walls[wIdx].sh), static_cast<int>(mb * walls[wIdx].sh))
                );
            }

            if (std::fabs(cam.Oz) > halfThick) {
                const FaceMapSpec fm{-1, fitScale * uFlip, fitScale, nearZ};
                drawVectorFace3D(ws, cam, primarySign, fm, gains, specDot, glintAdd, true, drawBody);
            }
        } else if (drawBody) {
            // 1) Far cap silhouette
            const FaceMapSpec fmFar{-1, fitScale * uFlip, fitScale, farZ};
            drawVectorFace3D(ws, cam, primarySign, fmFar, gains, 0.30f, 0, false, true);

            // 2) Collect & depth-sort solid 3D side-wall quads (zero heap allocations)
            size_t quadCount = 0;
            for (size_t l = 0; l < primarySign.layers.size(); ++l) {
                const VsgLayerDesc& ly = primarySign.layers[l];
                const float gEnv = gains[ly.group & 3U];
                for (uint16_t r = 0; r < ly.ringCount; ++r) {
                    const VsgRingDesc& rd = primarySign.rings[ly.startRing + r];
                    if (rd.vertexCount < 2) continue;
                    const uint16_t segs = rd.closed ? rd.vertexCount : static_cast<uint16_t>(rd.vertexCount - 1U);
                    const uint16_t step = (segs > 96U) ? 2U : 1U;
                    for (uint16_t i = 0; i < segs && quadCount < VsgWorkScratch::kMaxSideQuads; i = static_cast<uint16_t>(i + step)) {
                        const VsgVertexIso& va = primarySign.vertices[rd.startVertex + i];
                        const VsgVertexIso& vb = primarySign.vertices[rd.startVertex + ((i + step) % rd.vertexCount)];
                        const float ax = va.x * fitScale * uFlip;
                        const float ay = va.y * fitScale;
                        const float bx = vb.x * fitScale * uFlip;
                        const float by = vb.y * fitScale;
                        const float dx = bx - ax, dy = by - ay;
                        const float segLen = std::sqrt(dx * dx + dy * dy);
                        if (segLen < 1e-4f) continue;

                        const float nx = -dy / segLen, ny = dx / segLen;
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
                        sc->sideQuads[quadCount++] = sq;
                    }
                }
            }

            // Compact in-place Shell sort (far-to-near) avoids std::sort template bloat in Flash
            for (size_t gap = quadCount >> 1; gap > 0; gap >>= 1) {
                for (size_t i = gap; i < quadCount; ++i) {
                    const VsgSideQuad tmp = sc->sideQuads[i];
                    size_t j = i;
                    while (j >= gap && sc->sideQuads[j - gap].distSq < tmp.distSq) {
                        sc->sideQuads[j] = sc->sideQuads[j - gap];
                        j -= gap;
                    }
                    sc->sideQuads[j] = tmp;
                }
            }

            for (size_t q = 0; q < quadCount; ++q) {
                const VsgSideQuad& it = sc->sideQuads[q];
                const float ax = static_cast<float>(it.axQ4) / 256.0f;
                const float ay = static_cast<float>(it.ayQ4) / 256.0f;
                const float bx = static_cast<float>(it.bxQ4) / 256.0f;
                const float by = static_cast<float>(it.byQ4) / 256.0f;
                VsgProjPt qp[4];
                cam.project(ax, ay, nearZ, qp[0].x, qp[0].y, persp);
                cam.project(bx, by, nearZ, qp[1].x, qp[1].y, persp);
                cam.project(bx, by, farZ,  qp[2].x, qp[2].y, persp);
                cam.project(ax, ay, farZ,  qp[3].x, qp[3].y, persp);
                fillQuadProjected(ws, qp, it.color565);
                if (it.halfStrokePx > 0U) {
                    const float rPx = static_cast<float>(it.halfStrokePx) * persp;
                    drawCapsuleSegment(ws, qp[0].x, qp[0].y, qp[1].x, qp[1].y, rPx, it.color565);
                    drawCapsuleSegment(ws, qp[1].x, qp[1].y, qp[2].x, qp[2].y, rPx, it.color565);
                }
            }

            // 3) Crisp near vector cap
            const FaceMapSpec fmNear{-1, fitScale * uFlip, fitScale, nearZ};
            drawVectorFace3D(ws, cam, primarySign, fmNear, gains, specDot, glintAdd, false, true);
        }

        if (drawFiber && std::fabs(cam.Oz) > halfThick * 0.35f) {
            const uint8_t wm = static_cast<uint8_t>(primarySign.wheelMode);
            for (size_t fi = 0; fi < primarySign.fibers.size() && projFiberCount < VsgWorkScratch::kMaxProjFibers; ++fi) {
                const VsgFiberEmitter& vf = primarySign.fibers[fi];
                float fpx, fpy;
                cam.project(vf.lx * fitScale * uFlip, vf.ly * fitScale, nearZ, fpx, fpy, persp);
                const int16_t ix = static_cast<int16_t>(std::floor(fpx));
                const int16_t iy = static_cast<int16_t>(std::floor(fpy));
                if (ix >= 0 && ix < static_cast<int16_t>(W) && iy >= 0 && iy < static_cast<int16_t>(H)) {
                    sc->projFibers[projFiberCount++] = {ix, iy, static_cast<uint16_t>(vf.phase * 4095.0f), vf.kind, wm};
                }
            }
        }
    }

    // 2-Pass Chamfer Distance Transform for real-time Gas Neon Halo
    if (drawNeon && params.neonGlow > 0.01f) {
        computeChamferDistanceTransform(ws, primarySign.neonColor565);
    }

    // Shade each row (body + core intensity + chrome sweep + EDT gas neon halo), apply fiber emitters,
    // and stream through 3-row rolling optical LED bloom buffer directly to `surface->blit565()`!
    static constexpr uint8_t kNeonHaloQ8[112] = {
        255, 249, 229, 211, 195, 180, 166, 154, 142, 132, 122, 114, 106,  98,  92,  86,
         80,  75,  70,  66,  61,  58,  54,  51,  48,  45,  43,  40,  38,  36,  34,  32,
         30,  29,  27,  26,  25,  24,  22,  21,  20,  19,  18,  18,  17,  16,  15,  15,
         14,  13,  13,  12,  12,  11,  11,  10,  10,   9,   9,   9,   8,   8,   8,   7,
          7,   7,   6,   6,   6,   6,   5,   5,   5,   5,   5,   4,   4,   4,   4,   4,
          4,   3,   3,   3,   3,   3,   3,   3,   3,   2,   2,   2,   2,   2,   2,   2,
          2,   2,   2,   2,   2,   2,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1
    };
    const float coreGain = std::max(0.50f, std::min(1.65f, params.coreIntensity));
    const float neonGain = drawNeon ? (params.neonGlow * gains[0]) : 0.0f;
    const float neonScale = neonGain * (1.0f / 255.0f);
    const bool doSweep = drawSweep && primarySign.chrome;
    const float spRaw = nowSec * 0.55f;
    const float sweepPos = (spRaw - std::floor(spRaw * (1.0f / 1.7f)) * 1.7f) - 0.35f;
    const uint16_t* body = ws.body565();
    const uint16_t* nearCol = ws.near565();
    const uint8_t* distQ2 = ws.distQ2();
    const uint8_t* cov = ws.cov8();

    // First compose shaded RGB565 into `body565` in-place so fiber emitters & optical bloom composite cleanly
    uint16_t* shaded = ws.body565();
    for (uint16_t y = 0; y < H; ++y) {
        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(W);
        const float nyNorm = static_cast<float>(y) / static_cast<float>(H);
        for (uint16_t x = 0; x < W; ++x) {
            const size_t idx = rowOff + x;
            int r = 0, g = 0, b = 0;

            if (cov[idx] > 0U) {
                uint8_t br, bg, bb;
                unpack565(body[idx], br, bg, bb);
                const int lum = static_cast<int>(br) + bg + bb;
                const int hotBoost = (!primarySign.hasBox && lum > 110)
                    ? static_cast<int>(26.0f * coreGain)
                    : 0;
                r = static_cast<int>(br * coreGain) + hotBoost;
                g = static_cast<int>(bg * coreGain) + hotBoost;
                b = static_cast<int>(bb * coreGain) + hotBoost;

                if (doSweep) {
                    const float nxNorm = static_cast<float>(x) / static_cast<float>(W);
                    const float band = std::fabs((nxNorm * 0.85f + nyNorm * 0.35f) - sweepPos);
                    if (band < 0.11f) {
                        const int sheen = static_cast<int>((1.0f - band / 0.11f) * 95.0f * coreGain);
                        r += sheen;
                        g += sheen;
                        b += static_cast<int>(sheen * 1.1f);
                    }
                }
            } else if (neonGain > 0.01f && distQ2[idx] < 112U) {
                const float halo = static_cast<float>(kNeonHaloQ8[distQ2[idx]]) * neonScale;
                uint8_t nr, ng, nb;
                unpack565(nearCol[idx], nr, ng, nb);
                r = static_cast<int>(nr * halo);
                g = static_cast<int>(ng * halo);
                b = static_cast<int>(nb * halo);
            }

            shaded[idx] = pack565(r, g, b);
        }
    }

    // Additive Dichroic Fiber-Optic & Broadway Chasing Bulb emitters
    if (drawFiber && projFiberCount > 0U) {
        const float wheelRot = nowSec * 0.42f * params.fiberSpeed;
        for (size_t fi = 0; fi < projFiberCount; ++fi) {
            const VsgProjFiber& pf = sc->projFibers[fi];
            const float ph = static_cast<float>(pf.phaseQ12) / 4095.0f;
            const SignWheelMode wm = (params.wheelOverride != SignWheelMode::Auto)
                ? params.wheelOverride
                : static_cast<SignWheelMode>(pf.wheelMode);

            uint8_t wr, wg, wb;
            float sparkle = 1.0f;
            if (pf.kind == 3U) {
                // 3-phase Broadway marquee bulb chase
                const int chaseSlot = static_cast<int>(std::floor(nowSec * 6.0f * std::max(0.25f, params.fiberSpeed))) % 3;
                const int mySlot = static_cast<int>(std::round(ph * 3.0f)) % 3;
                sparkle = (chaseSlot == mySlot) ? 1.35f : 0.28f;
                wr = 255; wg = 215; wb = 115;
            } else {
                sampleDichroicWheelRgb(wm, ph + wheelRot, wr, wg, wb);
                const float tw = 0.55f + 0.45f * std::sin(nowSec * 9.5f * std::max(0.3f, params.fiberSpeed) + ph * 25.1f);
                sparkle = tw * tw * 1.45f;
            }

            const size_t cIdx = static_cast<size_t>(pf.py) * W + static_cast<size_t>(pf.px);
            uint8_t br, bg, bb;
            unpack565(shaded[cIdx], br, bg, bb);
            const int hotCore = sparkle > 0.95f ? 75 : 0;
            shaded[cIdx] = pack565(
                br + static_cast<int>(wr * sparkle) + hotCore,
                bg + static_cast<int>(wg * sparkle) + hotCore,
                bb + static_cast<int>(wb * sparkle) + hotCore
            );

            // Soft 4-neighbor optical fiber cross-flare
            if (sparkle > 0.65f) {
                const int dx4[4] = {-1, 1, 0, 0};
                const int dy4[4] = {0, 0, -1, 1};
                const float flare = sparkle * 0.34f;
                for (int n = 0; n < 4; ++n) {
                    const int nx = pf.px + dx4[n];
                    const int ny = pf.py + dy4[n];
                    if (nx >= 0 && nx < static_cast<int>(W) && ny >= 0 && ny < static_cast<int>(H)) {
                        const size_t nIdx = static_cast<size_t>(ny) * W + static_cast<size_t>(nx);
                        uint8_t nr, ng, nb;
                        unpack565(shaded[nIdx], nr, ng, nb);
                        shaded[nIdx] = pack565(
                            nr + static_cast<int>(wr * flare),
                            ng + static_cast<int>(wg * flare),
                            nb + static_cast<int>(wb * flare)
                        );
                    }
                }
            }
        }
    }

    // Blit to IDrawingSurface (with optional 4-neighbor SMD2121 optical LED bloom)
    const int bleedQ8 = static_cast<int>(std::max(0.0f, std::min(1.0f, params.ledBloom)) * 36.0f); // 0.14 * 256
    if (bleedQ8 <= 1) {
        surface->blit565(shaded, 0, 0, static_cast<int16_t>(W), static_cast<int16_t>(H));
    } else {
        for (uint16_t y = 0; y < H; ++y) {
            const uint16_t* rowCur = shaded + static_cast<size_t>(y) * W;
            const uint16_t* rowUp  = (y > 0) ? (rowCur - W) : rowCur;
            const uint16_t* rowDn  = (y + 1 < H) ? (rowCur + W) : rowCur;
            for (uint16_t x = 0; x < W; ++x) {
                uint8_t cr, cg, cb, lr, lg, lb, rr, rg, rb, ur, ug, ub, dr, dg, db;
                unpack565(rowCur[x], cr, cg, cb);
                unpack565(rowCur[x > 0 ? x - 1 : x], lr, lg, lb);
                unpack565(rowCur[x + 1 < W ? x + 1 : x], rr, rg, rb);
                unpack565(rowUp[x], ur, ug, ub);
                unpack565(rowDn[x], dr, dg, db);

                const int sumR = static_cast<int>(lr) + rr + ur + dr;
                const int sumG = static_cast<int>(lg) + rg + ug + dg;
                const int sumB = static_cast<int>(lb) + rb + ub + db;
                sc->outRow[x] = pack565(
                    cr + ((sumR * bleedQ8) >> 9),
                    cg + ((sumG * bleedQ8) >> 9),
                    cb + ((sumB * bleedQ8) >> 9)
                );
            }
            surface->blit565(sc->outRow, 0, static_cast<int16_t>(y), static_cast<int16_t>(W), 1);
        }
    }
}

} // namespace signs
} // namespace engines
