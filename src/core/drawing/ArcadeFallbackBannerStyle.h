#pragma once

#include <cstddef>
#include <cstdint>

namespace core {
namespace drawing {

/**
 * @struct ArcadeBannerMetrics
 * @brief Pure multi-resolution layout metrics for the full-panel bi-color 3D arcade fallback marquee.
 */
struct ArcadeBannerMetrics {
    bool use12ptFont;       ///< true -> PressStart2P12pt7b (~21px), false -> PressStart2P9pt7b (~15px)
    uint8_t scale;          ///< Integer glyph scale multiplier (1 or 2)
    uint8_t extrudeDepth;   ///< 3D diagonal extrusion depth in pixels (1, 2, or 4)
    uint8_t railThickness;  ///< Top/bottom framing rail thickness in pixels (0, 1, or 2)
    int scrollSpeedMs;      ///< Scroll step interval in ms/px (lower = faster)
};

/**
 * @brief Selects full-panel arcade typography and 3D depth for any YOKO or TATE matrix geometry.
 *
 * Parity contract with ArcadeMatrix_RPI (`BaseRenderer` / `MessageEngine`):
 * - `256x64`, `128x64`, `64x64`: ~42px face + 4px 3D depth (72% panel height), 2px rails
 * - `128x32`, `64x32`:           ~21px face + 2px 3D depth (72% panel height), 1px rails
 * - `64x128`, `64x256` (TATE):   ~21px face + 2px 3D depth, 2px framing rails
 * - `< 28px` height / `32x128`:  ~15px face + 1px 3D depth
 */
inline ArcadeBannerMetrics computeArcadeBannerMetrics(int surfaceW, int surfaceH) {
    if (surfaceW <= 0) surfaceW = 128;
    if (surfaceH <= 0) surfaceH = 32;

    const bool portrait = (surfaceH > surfaceW);
    const int refH = portrait ? (surfaceW / 2) : surfaceH;

    ArcadeBannerMetrics m;
    if (!portrait && refH >= 56) {
        m.use12ptFont = true;
        m.scale = 2;
        m.extrudeDepth = 4;
        m.railThickness = 2;
        m.scrollSpeedMs = 16;
    } else if (refH >= 28) {
        m.use12ptFont = true;
        m.scale = 1;
        m.extrudeDepth = 2;
        m.railThickness = (surfaceH >= 48) ? 2 : 1;
        m.scrollSpeedMs = 24;
    } else {
        m.use12ptFont = false;
        m.scale = 1;
        m.extrudeDepth = 1;
        m.railThickness = (surfaceH >= 24) ? 1 : 0;
        m.scrollSpeedMs = 30;
    }
    return m;
}

/**
 * @brief RGB565 bi-color 3D arcade palette matching ArcadeMatrix_RPI (`#FFF5B8` / `#FFC400` / `#FF3800` + crimson 3D).
 */
struct ArcadeBannerPalette565 {
    static inline constexpr uint16_t pack565(uint8_t r, uint8_t g, uint8_t b) {
        return static_cast<uint16_t>(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3));
    }

    static inline constexpr uint16_t topGleam() { return pack565(255, 245, 184); }   // #FFF5B8
    static inline constexpr uint16_t topGold() { return pack565(255, 196, 0); }      // #FFC400
    static inline constexpr uint16_t bottomFire() { return pack565(255, 56, 0); }    // #FF3800
    static inline constexpr uint16_t extrudeMid() { return pack565(168, 12, 30); }   // #A80C1E
    static inline constexpr uint16_t extrudeFar() { return pack565(90, 6, 24); }     // #5A0618
    static inline constexpr uint16_t railAccent() { return pack565(122, 20, 0); }    // #7A1400
};

/**
 * @brief Returns the bi-color face color for pixel row `relY` inside a glyph band of height `faceH`.
 */
inline uint16_t pickArcadeFaceColor565(int relY, int faceH) {
    if (faceH <= 1) return ArcadeBannerPalette565::topGold();
    if (relY < 0) relY = 0;
    if (relY * 6 < faceH) {
        return ArcadeBannerPalette565::topGleam();
    }
    if (relY * 2 < faceH) {
        return ArcadeBannerPalette565::topGold();
    }
    return ArcadeBannerPalette565::bottomFire();
}

/**
 * @brief Folds UTF-8 Latin accents and lowercases into clean uppercase printable ASCII (`0x20..0x7E`)
 *        for `PressStart2P` GFXfont rendering, with zero heap allocation.
 */
inline size_t normalizeArcadeBannerTitle(const char* src, char* dst, size_t dstCap) {
    if (!dst || dstCap == 0U) return 0U;
    dst[0] = '\0';
    if (!src) return 0U;

    size_t out = 0U;
    bool prevSpace = true;
    auto pushChar = [&](char ch) {
        if (out + 1U >= dstCap) return;
        if (ch == ' ') {
            if (prevSpace) return;
            prevSpace = true;
            dst[out++] = ' ';
            return;
        }
        prevSpace = false;
        dst[out++] = ch;
    };

    const unsigned char* p = reinterpret_cast<const unsigned char*>(src);
    while (*p != '\0' && (out + 1U) < dstCap) {
        const unsigned char b0 = *p++;
        if (b0 < 0x80U) {
            if (b0 >= 'a' && b0 <= 'z') {
                pushChar(static_cast<char>(b0 - 'a' + 'A'));
            } else if (b0 >= 0x20U && b0 <= 0x7EU) {
                pushChar(static_cast<char>(b0));
            } else {
                pushChar(' ');
            }
            continue;
        }
        // UTF-8 2-byte Latin-1 supplement (`U+00C0..U+00FF`)
        if ((b0 == 0xC3U || b0 == 0xC2U) && *p != '\0') {
            const unsigned char b1 = *p++;
            if (b0 == 0xC3U) {
                if ((b1 >= 0x80U && b1 <= 0x85U) || (b1 >= 0xA0U && b1 <= 0xA5U)) pushChar('A');
                else if (b1 == 0x87U || b1 == 0xA7U) pushChar('C');
                else if ((b1 >= 0x88U && b1 <= 0x8BU) || (b1 >= 0xA8U && b1 <= 0xABU)) pushChar('E');
                else if ((b1 >= 0x8CU && b1 <= 0x8FU) || (b1 >= 0xACU && b1 <= 0xAFU)) pushChar('I');
                else if (b1 == 0x91U || b1 == 0xB1U) pushChar('N');
                else if ((b1 >= 0x92U && b1 <= 0x96U) || (b1 >= 0xB2U && b1 <= 0xB6U) || b1 == 0x98U || b1 == 0xB8U) pushChar('O');
                else if ((b1 >= 0x99U && b1 <= 0x9CU) || (b1 >= 0xB9U && b1 <= 0xBCU)) pushChar('U');
                else if (b1 == 0x9DU || b1 == 0xBDU || b1 == 0xBFU) pushChar('Y');
                else if (b1 == 0x97U) pushChar('X');
            } else if (b0 == 0xC2U && b1 == 0xA0U) {
                pushChar(' ');
            }
            continue;
        }
        // UTF-8 3-byte typography (smart quotes / dashes)
        if (b0 == 0xE2U && p[0] != '\0' && p[1] != '\0') {
            const unsigned char b1 = p[0];
            const unsigned char b2 = p[1];
            p += 2;
            if (b1 == 0x80U && (b2 == 0x93U || b2 == 0x94U)) pushChar('-');
            else if (b1 == 0x80U && (b2 == 0x98U || b2 == 0x99U)) pushChar('\'');
            else if (b1 == 0x80U && (b2 == 0x9CU || b2 == 0x9DU)) pushChar('"');
            continue;
        }
        // Skip remaining UTF-8 continuation bytes
        while ((*p & 0xC0U) == 0x80U) ++p;
    }

    while (out > 0U && dst[out - 1U] == ' ') {
        --out;
    }
    dst[out] = '\0';
    return out;
}

} // namespace drawing
} // namespace core
