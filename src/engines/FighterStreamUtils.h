/**
 * @file FighterStreamUtils.h
 * @brief Zero-heap CSV roster reservoir sampling and clipped sprite tile geometry helpers for FighterEngine.
 *
 * Kept header-only and free of SD/RTOS dependencies so host native tests can verify 100% of the
 * streaming pair selection, >32px pack filtering, and scanline tile clipping deterministically.
 */
#ifndef FIGHTER_STREAM_UTILS_H
#define FIGHTER_STREAM_UTILS_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace FighterStreamUtils {

struct FighterMeta {
    char name[32];
    int16_t height;
    int16_t ground_y;
    int16_t head_y;
    int16_t origin_x;
    int16_t width_px;
};

struct StreamSpriteBox {
    int16_t dstX;
    int16_t dstY;
    uint16_t w;
    uint16_t h;
    uint16_t pixelOffset;
};

typedef int (*IndexStreamReadFn)(void* ctx, uint8_t* dst, size_t len);
typedef bool (*IndexStreamSeekFn)(void* ctx, uint32_t offset);
typedef uint32_t (*IndexRandFn)(void* ctx);
typedef void (*IndexEntryVisitFn)(void* visitCtx, const FighterMeta& meta);

inline int fighterRenderedHeight(const FighterMeta& m) {
    const int h = static_cast<int>(m.ground_y) - static_cast<int>(m.head_y);
    if (h > 0) return h;
    return (m.height > 0) ? static_cast<int>(m.height) : 32;
}

inline bool parseFighterIndexCsvLine(char* line, FighterMeta& entry) {
    if (!line) return false;
    while (*line == ' ' || *line == '\t') line++;
    if (*line == '\0' || *line == '.' || *line == '#') return false;
    char* c1 = strchr(line, ',');
    if (!c1) return false;
    *c1 = '\0';
    char* c2 = strchr(c1 + 1, ',');
    if (c2) *c2 = '\0';
    char* c3 = c2 ? strchr(c2 + 1, ',') : nullptr;
    if (c3) *c3 = '\0';
    char* c4 = c3 ? strchr(c3 + 1, ',') : nullptr;
    if (c4) *c4 = '\0';
    char* c5 = c4 ? strchr(c4 + 1, ',') : nullptr;
    if (c5) *c5 = '\0';

    if (line[0] == '\0') return false;
    strncpy(entry.name, line, sizeof(entry.name) - 1U);
    entry.name[sizeof(entry.name) - 1U] = '\0';
    entry.height = static_cast<int16_t>(atoi(c1 + 1));
    entry.ground_y = static_cast<int16_t>(c2 ? atoi(c2 + 1) : 0);
    entry.origin_x = static_cast<int16_t>(c3 ? atoi(c3 + 1) : 0);
    entry.width_px = static_cast<int16_t>(c4 ? atoi(c4 + 1) : 32);
    entry.head_y = static_cast<int16_t>(c5 ? atoi(c5 + 1) : 0);
    return true;
}

inline bool scanFighterIndexStreamLines(
    IndexStreamReadFn readFn,
    void* ioCtx,
    volatile bool* shouldAbort,
    IndexEntryVisitFn visitFn,
    void* visitCtx
) {
    uint8_t chunk[256];
    char lineBuf[96];
    size_t lineLen = 0U;
    bool overflow = false;

    while (true) {
        if (shouldAbort && *shouldAbort) return false;
        const int nRead = readFn(ioCtx, chunk, sizeof(chunk));
        if (nRead <= 0) break;
        for (int i = 0; i < nRead; ++i) {
            const char c = static_cast<char>(chunk[i]);
            if (c == '\r') continue;
            if (c == '\n') {
                if (!overflow && lineLen > 0U) {
                    lineBuf[lineLen] = '\0';
                    FighterMeta meta;
                    if (parseFighterIndexCsvLine(lineBuf, meta)) {
                        visitFn(visitCtx, meta);
                    }
                }
                lineLen = 0U;
                overflow = false;
            } else if (!overflow) {
                if (lineLen + 1U < sizeof(lineBuf)) {
                    lineBuf[lineLen++] = c;
                } else {
                    overflow = true;
                }
            }
        }
    }
    if (!overflow && lineLen > 0U) {
        lineBuf[lineLen] = '\0';
        FighterMeta meta;
        if (parseFighterIndexCsvLine(lineBuf, meta)) {
            visitFn(visitCtx, meta);
        }
    }
    return !(shouldAbort && *shouldAbort);
}

/**
 * @brief Two-pass reservoir-sampled fighter pair selector directly over an `index.txt` stream (0 heap).
 * @param maxRenderedHeight Optional upper bound on standing sprite height (`ground_y - head_y`), e.g. `48`
 *                          on classic ESP32 without PSRAM to reject accidental `fighters_64` packs cleanly
 *                          while accepting 100% of `fighters_32` and chibi packs (`0` = no limit).
 * @param outRejectedOversize Optional counter incremented for entries exceeding `maxRenderedHeight`.
 */
inline bool selectFighterPairFromIndexStream(
    IndexStreamReadFn readFn,
    IndexStreamSeekFn seekFn,
    IndexRandFn randFn,
    void* ioCtx,
    void* randCtx,
    FighterMeta& outP1,
    FighterMeta& outP2,
    int& outTotalCount,
    volatile bool* shouldAbort = nullptr,
    int maxRenderedHeight = 0,
    int* outRejectedOversize = nullptr
) {
    outTotalCount = 0;
    if (outRejectedOversize) *outRejectedOversize = 0;
    memset(&outP1, 0, sizeof(outP1));
    memset(&outP2, 0, sizeof(outP2));
    if (!readFn || !seekFn || !randFn) return false;

    struct Pass1State {
        IndexRandFn randFn;
        void* randCtx;
        FighterMeta* outP1;
        int maxH;
        int total;
        int rejected;
        int p1Ordinal;
        static void visit(void* raw, const FighterMeta& m) {
            Pass1State* st = static_cast<Pass1State*>(raw);
            const int rh = fighterRenderedHeight(m);
            if (st->maxH > 0 && rh > st->maxH) {
                ++st->rejected;
                return;
            }
            const uint32_t idx = static_cast<uint32_t>(st->total++);
            if ((st->randFn(st->randCtx) % (idx + 1U)) == 0U) {
                *(st->outP1) = m;
                st->p1Ordinal = static_cast<int>(idx);
            }
        }
    };

    Pass1State p1St;
    p1St.randFn = randFn;
    p1St.randCtx = randCtx;
    p1St.outP1 = &outP1;
    p1St.maxH = maxRenderedHeight;
    p1St.total = 0;
    p1St.rejected = 0;
    p1St.p1Ordinal = -1;

    const bool pass1Ok = scanFighterIndexStreamLines(readFn, ioCtx, shouldAbort, &Pass1State::visit, &p1St);
    outTotalCount = p1St.total;
    if (outRejectedOversize) *outRejectedOversize = p1St.rejected;
    if (!pass1Ok || p1St.total < 2 || p1St.p1Ordinal < 0) return false;
    if (!seekFn(ioCtx, 0U)) return false;

    struct Pass2State {
        IndexRandFn randFn;
        void* randCtx;
        const FighterMeta* p1;
        int p1Ordinal;
        int h1;
        int maxH;
        int curOrdinal;
        uint32_t goodMatches;
        FighterMeta bestGood;
        FighterMeta bestFallback;
        bool hasFallback;
        int32_t bestMinH;
        int32_t bestMaxH;
        static void visit(void* raw, const FighterMeta& cand) {
            Pass2State* st = static_cast<Pass2State*>(raw);
            const int h2 = fighterRenderedHeight(cand);
            if (st->maxH > 0 && h2 > st->maxH) return;
            const int ord = st->curOrdinal++;
            if (ord == st->p1Ordinal || strcmp(cand.name, st->p1->name) == 0) return;

            const int32_t minH = (st->h1 < h2) ? st->h1 : h2;
            const int32_t maxH = (st->h1 > h2) ? st->h1 : h2;
            if (maxH <= 0) return;

            if (!st->hasFallback || (minH * st->bestMaxH > st->bestMinH * maxH)) {
                st->bestFallback = cand;
                st->bestMinH = minH;
                st->bestMaxH = maxH;
                st->hasFallback = true;
            }
            if (minH * 5 >= maxH * 4) {
                ++st->goodMatches;
                if ((st->randFn(st->randCtx) % st->goodMatches) == 0U) {
                    st->bestGood = cand;
                }
            }
        }
    };

    Pass2State p2St;
    memset(&p2St, 0, sizeof(p2St));
    p2St.randFn = randFn;
    p2St.randCtx = randCtx;
    p2St.p1 = &outP1;
    p2St.p1Ordinal = p1St.p1Ordinal;
    p2St.h1 = fighterRenderedHeight(outP1);
    p2St.maxH = maxRenderedHeight;
    p2St.bestMaxH = 1;

    const bool pass2Ok = scanFighterIndexStreamLines(readFn, ioCtx, shouldAbort, &Pass2State::visit, &p2St);
    if (!pass2Ok) return false;
    if (p2St.goodMatches > 0U) {
        outP2 = p2St.bestGood;
        return true;
    }
    if (p2St.hasFallback) {
        outP2 = p2St.bestFallback;
        return true;
    }
    return false;
}

/**
 * @brief Computes the screen-clipped destination box `[dstX..dstX+w) x [dstY..dstY+h)` and source
 *        scanline range `[outVisY0..outVisY1)` for a sprite of size `(srcW, srcH)` drawn at `(cmdX, cmdY)`.
 */
inline void computeClippedSpriteBox(
    int cmdX,
    int cmdY,
    uint16_t srcW,
    uint16_t srcH,
    int screenW,
    int screenH,
    int scale,
    size_t maxPixels,
    uint16_t pixelOffset,
    StreamSpriteBox& outBox,
    int& outVisY0,
    int& outVisY1
) {
    outBox.dstX = 0;
    outBox.dstY = 0;
    outBox.w = 0U;
    outBox.h = 0U;
    outBox.pixelOffset = pixelOffset;
    outVisY0 = 0;
    outVisY1 = 0;

    if (srcW == 0U || srcH == 0U || screenW <= 0 || screenH <= 0 || scale < 1 || maxPixels == 0U) {
        return;
    }

    const int spriteW = static_cast<int>(srcW) * scale;
    const int spriteH = static_cast<int>(srcH) * scale;
    const int x0 = (cmdX > 0) ? cmdX : 0;
    const int y0 = (cmdY > 0) ? cmdY : 0;
    const int x1 = ((cmdX + spriteW) < screenW) ? (cmdX + spriteW) : screenW;
    const int y1 = ((cmdY + spriteH) < screenH) ? (cmdY + spriteH) : screenH;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    int boxW = x1 - x0;
    int boxH = y1 - y0;
    if (static_cast<size_t>(boxW) * static_cast<size_t>(boxH) > maxPixels) {
        boxH = static_cast<int>(maxPixels / static_cast<size_t>(boxW));
        if (boxH <= 0) {
            return;
        }
    }

    const int topClipNum = -cmdY - (scale - 1);
    const int visY0 = (topClipNum > 0) ? ((-cmdY) / scale) : 0;
    const int maxVisRows = ((y0 + boxH) - cmdY + scale - 1) / scale;
    const int visY1 = (static_cast<int>(srcH) < maxVisRows) ? static_cast<int>(srcH) : maxVisRows;
    if (visY0 >= visY1) {
        return;
    }

    outBox.dstX = static_cast<int16_t>(x0);
    outBox.dstY = static_cast<int16_t>(y0);
    outBox.w = static_cast<uint16_t>(boxW);
    outBox.h = static_cast<uint16_t>(boxH);
    outVisY0 = visY0;
    outVisY1 = visY1;
}

} // namespace FighterStreamUtils

#endif // FIGHTER_STREAM_UTILS_H
