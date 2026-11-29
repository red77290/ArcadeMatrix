#pragma once

#include <stddef.h>
#include <stdint.h>

namespace core {
namespace drawing {

/**
 * @brief Byte stream callbacks and optional custom allocator hooks for `LitePngDecoder`.
 *
 * Designed specifically for RAM-constrained classic ESP32 (`esp32dev`, ~320 KB internal SRAM,
 * zero PSRAM) where `PNGdec`'s contiguous `sizeof(PNG)` (~45.6 KB) cannot be allocated alongside
 * Wi-Fi, HUB75 DMA, and Console Sync (`PicoMQTT`).
 */
struct LitePngStreamIo {
    void* userCtx = nullptr;
    size_t (*read)(void* userCtx, uint8_t* dst, size_t len) = nullptr;
    bool (*skip)(void* userCtx, size_t count) = nullptr;

    void* (*allocFn)(size_t bytes, void* allocCtx) = nullptr;
    void (*freeFn)(void* ptr, void* allocCtx) = nullptr;
    void* allocCtx = nullptr;
};

struct LitePngMemoryCursor {
    const uint8_t* data = nullptr;
    size_t size = 0U;
    size_t pos = 0U;
};

void initLitePngMemoryStream(
    const uint8_t* data,
    size_t size,
    LitePngMemoryCursor& cursor,
    LitePngStreamIo& outIo
);

/**
 * @brief Invoked once per decoded PNG scanline (`y` in `0 .. height - 1`) with `width` pixels
 *        converted to native little-endian RGB565 (`0bRRRRRGGGGGGBBBBB`), alpha/tRNS composited
 *        onto pure black (`0x0000`). Return `false` to abort decoding early.
 */
typedef bool (*LitePngRowCallback)(
    int y,
    int width,
    const uint16_t* rgb565Row,
    void* userCtx
);

struct LitePngDecodeStats {
    uint16_t width = 0U;
    uint16_t height = 0U;
    uint8_t bitDepth = 0U;
    uint8_t colorType = 0U;
    size_t rawImageBytes = 0U;
    size_t currentAllocatedBytes = 0U;
    size_t peakAllocatedBytes = 0U;
    size_t maxSingleBlockBytes = 0U;
    uint32_t allocCount = 0U;
    uint32_t freeCount = 0U;
};

/**
 * @class LitePngDecoder
 * @brief Streaming, zero-`.bss`, paged-window PNG -> RGB565 scanline decoder for `esp32dev`.
 *
 * Memory architecture:
 * - Zero permanent `.bss` / static RAM when idle.
 * - Sizes the LZ77 sliding dictionary to `min(zlibWindowMax, height * (1 + rowBytes))` and
 *   splits it across up to 4 independent `<= 8,192 B` pages (`kWindowPageBytes`), so the largest
 *   single contiguous allocation never exceeds `8 KB` even on fragmented `esp32dev` heaps:
 *     * `128x32` 4-bit palette PNG (`43%` of Pixelcade): `~5.5 KB` total, `2.6 KB` max block.
 *     * `128x32` 8-bit RGB PNG (`34%` of Pixelcade):     `~15.6 KB` total, `8.0 KB` max block.
 *     * `128x32` 8-bit RGBA PNG (`13%` of Pixelcade):    `~19.8 KB` total, `8.0 KB` max block.
 *     * Oversized `> 32 KB` PNGs (e.g. `305x92`):        `~37.5 KB` total, `8.0 KB` max block.
 * - Supports all non-interlaced W3C PNG color types (`0, 2, 3, 4, 6`), bit depths (`1, 2, 4, 8, 16`),
 *   all 5 scanline filters (`None, Sub, Up, Average, Paeth`), `PLTE`, `tRNS`, and split `IDAT` chunks.
 */
class LitePngDecoder {
public:
    static const size_t kWindowPageShift = 13U;
    static const size_t kWindowPageBytes = 1U << kWindowPageShift; // 8,192 B max contiguous page
    static const size_t kWindowPageMask = kWindowPageBytes - 1U;
    static const size_t kMaxWindowPages = 4U;                      // 4 * 8,192 B = 32,768 B max window

    LitePngDecoder();
    ~LitePngDecoder();

    LitePngDecoder(const LitePngDecoder&) = delete;
    LitePngDecoder& operator=(const LitePngDecoder&) = delete;

    bool open(
        const LitePngStreamIo& io,
        uint16_t maxWidth = 512U,
        uint16_t maxHeight = 512U
    );

    bool decode(LitePngRowCallback onRow, void* rowUserCtx);

    void close();

    uint16_t width() const { return m_width; }
    uint16_t height() const { return m_height; }
    uint8_t bitDepth() const { return m_bitDepth; }
    uint8_t colorType() const { return m_colorType; }
    size_t rawImageBytes() const { return m_rawImageBytes; }
    const LitePngDecodeStats& stats() const { return m_stats; }

    struct InflateWork;

private:
    void* allocTracked(size_t bytes);
    void freeTracked(void* ptr, size_t bytes);
    void freeWorkingBuffers();

    bool readExact(uint8_t* dst, size_t len);
    bool skipBytes(size_t count);
    bool nextIdatByte(uint8_t& outByte);
    bool ensureBits(uint8_t count);
    bool getBits(uint8_t count, uint32_t& outBits);
    void alignToByteBoundary();
    bool readAlignedByte(uint8_t& outByte);
    template <typename TableT>
    int decodeHuffmanSymbol(const TableT& tbl);

    bool allocateWindowPages(size_t zlibWinMax);
    bool emitDecodedByte(uint8_t b, LitePngRowCallback onRow, void* rowUserCtx);
    bool unfilterCurrentRow(uint8_t filterType);
    void convertRowToRgb565(const uint8_t* srcRow, uint16_t* dst565) const;

    LitePngStreamIo m_io;
    LitePngDecodeStats m_stats;

    uint16_t m_width = 0U;
    uint16_t m_height = 0U;
    uint8_t m_bitDepth = 0U;
    uint8_t m_colorType = 0U;
    uint8_t m_channels = 0U;
    uint8_t m_filterBpp = 1U;
    size_t m_rowBytes = 0U;
    size_t m_rawImageBytes = 0U;

    bool m_readyToDecode = false;
    bool m_idatEnded = false;
    uint32_t m_idatRemaining = 0U;

    bool m_hasTrnsKey = false;
    uint16_t m_trnsGray16 = 0U;
    uint16_t m_trnsR16 = 0U;
    uint16_t m_trnsG16 = 0U;
    uint16_t m_trnsB16 = 0U;

    uint16_t* m_palette565 = nullptr;
    size_t m_paletteAllocBytes = 0U;

    uint8_t* m_prevRow = nullptr;
    size_t m_prevRowAllocBytes = 0U;
    uint8_t* m_currRow = nullptr;
    size_t m_currRowAllocBytes = 0U;
    uint16_t* m_rgb565Row = nullptr;
    size_t m_rgb565RowAllocBytes = 0U;

    InflateWork* m_work = nullptr;
    size_t m_workAllocBytes = 0U;

    uint8_t* m_winPages[kMaxWindowPages];
    size_t m_winPageSizes[kMaxWindowPages];
    bool m_linearWindow = true;
    size_t m_winMask = 0U;
    size_t m_outPos = 0U;

    size_t m_scanlinePos = 0U;
    uint8_t m_curFilter = 0U;
    uint16_t m_curY = 0U;

    uint32_t m_bitBuf = 0U;
    uint8_t m_bitCount = 0U;
};

} // namespace drawing
} // namespace core
