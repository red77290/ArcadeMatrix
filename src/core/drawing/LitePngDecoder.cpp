#include "LitePngDecoder.h"

#include <stdlib.h>
#include <string.h>

#if defined(ESP32)
#include <esp_heap_caps.h>
#endif

#if defined(__GNUC__) && !defined(__clang__)
#if defined(HARDWARE_PROFILE_ESP32_DEV)
#pragma GCC optimize("Os")
#else
#pragma GCC optimize("O2")
#endif
#endif

namespace core {
namespace drawing {

namespace {

static inline uint32_t readBe32(const uint8_t b[4]) {
    return (static_cast<uint32_t>(b[0]) << 24) |
           (static_cast<uint32_t>(b[1]) << 16) |
           (static_cast<uint32_t>(b[2]) << 8) |
           static_cast<uint32_t>(b[3]);
}

static inline uint16_t rgb888To565(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint16_t>(
        ((static_cast<uint16_t>(r) & 0xF8U) << 8) |
        ((static_cast<uint16_t>(g) & 0xFCU) << 3) |
        (static_cast<uint16_t>(b) >> 3)
    );
}

static inline uint16_t blendOverBlack565(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (a == 255U) return rgb888To565(r, g, b);
    if (a == 0U) return 0U;
    const uint8_t br = static_cast<uint8_t>((static_cast<uint32_t>(r) * a + 127U) / 255U);
    const uint8_t bg = static_cast<uint8_t>((static_cast<uint32_t>(g) * a + 127U) / 255U);
    const uint8_t bb = static_cast<uint8_t>((static_cast<uint32_t>(b) * a + 127U) / 255U);
    return rgb888To565(br, bg, bb);
}

size_t memoryStreamRead(void* userCtx, uint8_t* dst, size_t len) {
    LitePngMemoryCursor* cur = static_cast<LitePngMemoryCursor*>(userCtx);
    if (!cur || !cur->data || cur->pos >= cur->size || len == 0U) return 0U;
    const size_t avail = cur->size - cur->pos;
    const size_t n = (len < avail) ? len : avail;
    memcpy(dst, cur->data + cur->pos, n);
    cur->pos += n;
    return n;
}

bool memoryStreamSkip(void* userCtx, size_t count) {
    LitePngMemoryCursor* cur = static_cast<LitePngMemoryCursor*>(userCtx);
    if (!cur || count > (cur->size - cur->pos)) return false;
    cur->pos += count;
    return true;
}

template <size_t MaxSyms>
struct HuffmanTable {
    uint16_t count[16];
    uint16_t symbol[MaxSyms];
    uint16_t fast[256]; // 0 = slow/unassigned; otherwise ((len << 9) | sym) for len <= 8
};

template <size_t MaxSyms>
bool buildHuffmanTable(
    HuffmanTable<MaxSyms>& tbl,
    const uint8_t* lengths,
    size_t numSyms,
    bool allowEmpty
) {
    if (numSyms > MaxSyms) return false;
    memset(tbl.count, 0, sizeof(tbl.count));
    memset(tbl.fast, 0, sizeof(tbl.fast));

    for (size_t s = 0U; s < numSyms; ++s) {
        if (lengths[s] > 15U) return false;
        tbl.count[lengths[s]]++;
    }
    if (tbl.count[0] == numSyms) {
        return allowEmpty;
    }

    int left = 1;
    for (int len = 1; len <= 15; ++len) {
        left <<= 1;
        left -= static_cast<int>(tbl.count[len]);
        if (left < 0) {
            return false; // Over-subscribed Huffman code lengths
        }
    }

    uint16_t offs[16];
    uint16_t nextCode[16];
    offs[0] = 0U;
    offs[1] = 0U;
    uint16_t code = 0U;
    for (int len = 1; len <= 15; ++len) {
        if (len > 1) {
            offs[len] = static_cast<uint16_t>(offs[len - 1] + tbl.count[len - 1]);
        }
        code = static_cast<uint16_t>((code + (len > 1 ? tbl.count[len - 1] : 0U)) << 1);
        nextCode[len] = code;
    }

    for (size_t sym = 0U; sym < numSyms; ++sym) {
        const uint8_t len = lengths[sym];
        if (len == 0U) continue;
        tbl.symbol[offs[len]++] = static_cast<uint16_t>(sym);
        const uint16_t c = nextCode[len]++;
        if (len <= 8U) {
            uint8_t rev = 0U;
            for (uint8_t b = 0U; b < len; ++b) {
                if ((c >> (len - 1U - b)) & 1U) {
                    rev = static_cast<uint8_t>(rev | (1U << b));
                }
            }
            const uint16_t entry = static_cast<uint16_t>((static_cast<uint16_t>(len) << 9) | sym);
            const uint16_t step = static_cast<uint16_t>(1U << len);
            for (uint16_t idx = rev; idx < 256U; idx = static_cast<uint16_t>(idx + step)) {
                tbl.fast[idx] = entry;
            }
        }
    }
    return true;
}

struct PaletteScratch {
    uint8_t rgb[256 * 3];
    uint8_t alpha[256];
};

static const uint16_t kLenBase[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};

static const uint8_t kLenExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};

static const uint16_t kDistBase[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};

static const uint8_t kDistExtra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

static const uint8_t kCodeLenOrder[19] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

} // namespace

struct LitePngDecoder::InflateWork {
    uint8_t readBuf[512];
    size_t readPos;
    size_t readLen;
    HuffmanTable<288> litlen;
    HuffmanTable<32> dist;
    HuffmanTable<19> codelen;
    uint8_t lengths[320];
};

void initLitePngMemoryStream(
    const uint8_t* data,
    size_t size,
    LitePngMemoryCursor& cursor,
    LitePngStreamIo& outIo
) {
    cursor.data = data;
    cursor.size = size;
    cursor.pos = 0U;
    outIo = LitePngStreamIo();
    outIo.userCtx = &cursor;
    outIo.read = &memoryStreamRead;
    outIo.skip = &memoryStreamSkip;
}

LitePngDecoder::LitePngDecoder() {
    for (size_t i = 0U; i < kMaxWindowPages; ++i) {
        m_winPages[i] = nullptr;
        m_winPageSizes[i] = 0U;
    }
}

LitePngDecoder::~LitePngDecoder() {
    close();
}

void* LitePngDecoder::allocTracked(size_t bytes) {
    if (bytes == 0U) bytes = 1U;
    void* ptr = nullptr;
    if (m_io.allocFn) {
        ptr = m_io.allocFn(bytes, m_io.allocCtx);
    } else {
#if defined(ESP32)
        ptr = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
#else
        ptr = malloc(bytes);
#endif
    }
    if (!ptr) {
        return nullptr;
    }
    m_stats.allocCount++;
    m_stats.currentAllocatedBytes += bytes;
    if (m_stats.currentAllocatedBytes > m_stats.peakAllocatedBytes) {
        m_stats.peakAllocatedBytes = m_stats.currentAllocatedBytes;
    }
    if (bytes > m_stats.maxSingleBlockBytes) {
        m_stats.maxSingleBlockBytes = bytes;
    }
    return ptr;
}

void LitePngDecoder::freeTracked(void* ptr, size_t bytes) {
    if (!ptr) return;
    if (m_io.freeFn) {
        m_io.freeFn(ptr, m_io.allocCtx);
    } else {
#if defined(ESP32)
        heap_caps_free(ptr);
#else
        free(ptr);
#endif
    }
    m_stats.freeCount++;
    if (m_stats.currentAllocatedBytes >= bytes) {
        m_stats.currentAllocatedBytes -= bytes;
    } else {
        m_stats.currentAllocatedBytes = 0U;
    }
}

void LitePngDecoder::freeWorkingBuffers() {
    for (size_t i = 0U; i < kMaxWindowPages; ++i) {
        if (m_winPages[i]) {
            freeTracked(m_winPages[i], m_winPageSizes[i]);
            m_winPages[i] = nullptr;
            m_winPageSizes[i] = 0U;
        }
    }
    if (m_work) {
        freeTracked(m_work, m_workAllocBytes);
        m_work = nullptr;
        m_workAllocBytes = 0U;
    }
    if (m_rgb565Row) {
        freeTracked(m_rgb565Row, m_rgb565RowAllocBytes);
        m_rgb565Row = nullptr;
        m_rgb565RowAllocBytes = 0U;
    }
    if (m_currRow) {
        freeTracked(m_currRow, m_currRowAllocBytes);
        m_currRow = nullptr;
        m_currRowAllocBytes = 0U;
    }
    if (m_prevRow) {
        freeTracked(m_prevRow, m_prevRowAllocBytes);
        m_prevRow = nullptr;
        m_prevRowAllocBytes = 0U;
    }
}

void LitePngDecoder::close() {
    freeWorkingBuffers();
    if (m_palette565) {
        freeTracked(m_palette565, m_paletteAllocBytes);
        m_palette565 = nullptr;
        m_paletteAllocBytes = 0U;
    }
    m_readyToDecode = false;
    m_idatEnded = true;
    m_idatRemaining = 0U;
}

bool LitePngDecoder::readExact(uint8_t* dst, size_t len) {
    if (!m_io.read) return false;
    size_t got = 0U;
    while (got < len) {
        const size_t n = m_io.read(m_io.userCtx, dst + got, len - got);
        if (n == 0U) return false;
        got += n;
    }
    return true;
}

bool LitePngDecoder::skipBytes(size_t count) {
    if (count == 0U) return true;
    if (m_io.skip) {
        return m_io.skip(m_io.userCtx, count);
    }
    uint8_t scratch[64];
    size_t rem = count;
    while (rem > 0U) {
        const size_t chunk = (rem > sizeof(scratch)) ? sizeof(scratch) : rem;
        if (!readExact(scratch, chunk)) return false;
        rem -= chunk;
    }
    return true;
}

bool LitePngDecoder::open(
    const LitePngStreamIo& io,
    uint16_t maxWidth,
    uint16_t maxHeight
) {
    close();
    m_io = io;
    m_stats = LitePngDecodeStats();
    m_width = 0U;
    m_height = 0U;
    m_bitDepth = 0U;
    m_colorType = 0U;
    m_channels = 0U;
    m_filterBpp = 1U;
    m_rowBytes = 0U;
    m_rawImageBytes = 0U;
    m_hasTrnsKey = false;
    m_trnsGray16 = 0U;
    m_trnsR16 = 0U;
    m_trnsG16 = 0U;
    m_trnsB16 = 0U;
    m_idatEnded = false;
    m_idatRemaining = 0U;
    m_readyToDecode = false;

    if (!m_io.read || maxWidth == 0U || maxHeight == 0U) {
        return false;
    }

    static const uint8_t kPngSig[8] = {0x89U, 'P', 'N', 'G', 0x0DU, 0x0AU, 0x1AU, 0x0AU};
    uint8_t sig[8];
    if (!readExact(sig, sizeof(sig)) || memcmp(sig, kPngSig, sizeof(sig)) != 0) {
        return false;
    }

    uint8_t hdrChunk[8];
    uint8_t ihdr[13];
    if (!readExact(hdrChunk, sizeof(hdrChunk)) ||
        readBe32(hdrChunk) != 13U ||
        memcmp(hdrChunk + 4, "IHDR", 4) != 0 ||
        !readExact(ihdr, sizeof(ihdr)) ||
        !skipBytes(4U)) {
        return false;
    }

    const uint32_t w32 = readBe32(ihdr);
    const uint32_t h32 = readBe32(ihdr + 4);
    const uint8_t bd = ihdr[8];
    const uint8_t ct = ihdr[9];
    const uint8_t comp = ihdr[10];
    const uint8_t filt = ihdr[11];
    const uint8_t interlace = ihdr[12];

    if (w32 == 0U || h32 == 0U || w32 > maxWidth || h32 > maxHeight || w32 > 4096U || h32 > 4096U) {
        return false;
    }
    if (comp != 0U || filt != 0U || interlace != 0U) {
        return false;
    }

    uint8_t channels = 0U;
    switch (ct) {
        case 0U: // Grayscale: 1, 2, 4, 8, 16
            if (bd != 1U && bd != 2U && bd != 4U && bd != 8U && bd != 16U) return false;
            channels = 1U;
            break;
        case 2U: // Truecolor RGB: 8, 16
            if (bd != 8U && bd != 16U) return false;
            channels = 3U;
            break;
        case 3U: // Indexed palette: 1, 2, 4, 8
            if (bd != 1U && bd != 2U && bd != 4U && bd != 8U) return false;
            channels = 1U;
            break;
        case 4U: // Grayscale + Alpha: 8, 16
            if (bd != 8U && bd != 16U) return false;
            channels = 2U;
            break;
        case 6U: // Truecolor + Alpha: 8, 16
            if (bd != 8U && bd != 16U) return false;
            channels = 4U;
            break;
        default:
            return false;
    }

    m_width = static_cast<uint16_t>(w32);
    m_height = static_cast<uint16_t>(h32);
    m_bitDepth = bd;
    m_colorType = ct;
    m_channels = channels;
    m_filterBpp = static_cast<uint8_t>((static_cast<uint16_t>(channels) * bd + 7U) >> 3);
    if (m_filterBpp == 0U) m_filterBpp = 1U;
    m_rowBytes = (static_cast<size_t>(m_width) * channels * bd + 7U) >> 3;
    m_rawImageBytes = static_cast<size_t>(m_height) * (1U + m_rowBytes);

    m_stats.width = m_width;
    m_stats.height = m_height;
    m_stats.bitDepth = m_bitDepth;
    m_stats.colorType = m_colorType;
    m_stats.rawImageBytes = m_rawImageBytes;

    PaletteScratch* palScratch = nullptr;
    size_t plteEntries = 0U;
    bool seenPlte = false;

    if (m_colorType == 3U) {
        palScratch = static_cast<PaletteScratch*>(allocTracked(sizeof(PaletteScratch)));
        if (!palScratch) {
            close();
            return false;
        }
        memset(palScratch->rgb, 0, sizeof(palScratch->rgb));
        memset(palScratch->alpha, 255, sizeof(palScratch->alpha));
    }

    bool foundIdat = false;
    for (uint16_t chunkIdx = 0U; chunkIdx < 256U; ++chunkIdx) {
        uint8_t chHdr[8];
        if (!readExact(chHdr, sizeof(chHdr))) {
            break;
        }
        const uint32_t chLen = readBe32(chHdr);
        if (chLen > 0x7FFFFFFFU) {
            break;
        }
        const uint8_t* chType = chHdr + 4;

        if (memcmp(chType, "IDAT", 4) == 0) {
            if (m_colorType == 3U) {
                if (!seenPlte || !palScratch) {
                    break;
                }
                const size_t palBytes = 256U * sizeof(uint16_t);
                m_palette565 = static_cast<uint16_t*>(allocTracked(palBytes));
                if (!m_palette565) {
                    break;
                }
                m_paletteAllocBytes = palBytes;
                for (size_t i = 0U; i < 256U; ++i) {
                    if (i < plteEntries) {
                        m_palette565[i] = blendOverBlack565(
                            palScratch->rgb[i * 3U + 0U],
                            palScratch->rgb[i * 3U + 1U],
                            palScratch->rgb[i * 3U + 2U],
                            palScratch->alpha[i]
                        );
                    } else {
                        m_palette565[i] = 0U;
                    }
                }
                freeTracked(palScratch, sizeof(PaletteScratch));
                palScratch = nullptr;
            }
            m_idatRemaining = chLen;
            foundIdat = true;
            break;
        } else if (memcmp(chType, "PLTE", 4) == 0) {
            if (chLen < 3U || chLen > 768U || (chLen % 3U) != 0U) {
                break;
            }
            if (m_colorType == 3U && palScratch) {
                if (!readExact(palScratch->rgb, chLen) || !skipBytes(4U)) {
                    break;
                }
                plteEntries = chLen / 3U;
                seenPlte = true;
            } else {
                if (!skipBytes(static_cast<size_t>(chLen) + 4U)) break;
            }
        } else if (memcmp(chType, "tRNS", 4) == 0) {
            if (m_colorType == 3U && palScratch) {
                const size_t toRead = (chLen <= 256U) ? static_cast<size_t>(chLen) : 256U;
                if (!readExact(palScratch->alpha, toRead)) break;
                if (!skipBytes((static_cast<size_t>(chLen) - toRead) + 4U)) break;
            } else if (m_colorType == 0U && chLen == 2U) {
                uint8_t tb[2];
                if (!readExact(tb, 2U) || !skipBytes(4U)) break;
                m_trnsGray16 = static_cast<uint16_t>((static_cast<uint16_t>(tb[0]) << 8) | tb[1]);
                m_hasTrnsKey = true;
            } else if (m_colorType == 2U && chLen == 6U) {
                uint8_t tb[6];
                if (!readExact(tb, 6U) || !skipBytes(4U)) break;
                m_trnsR16 = static_cast<uint16_t>((static_cast<uint16_t>(tb[0]) << 8) | tb[1]);
                m_trnsG16 = static_cast<uint16_t>((static_cast<uint16_t>(tb[2]) << 8) | tb[3]);
                m_trnsB16 = static_cast<uint16_t>((static_cast<uint16_t>(tb[4]) << 8) | tb[5]);
                m_hasTrnsKey = true;
            } else {
                if (!skipBytes(static_cast<size_t>(chLen) + 4U)) break;
            }
        } else if (memcmp(chType, "IEND", 4) == 0) {
            break;
        } else {
            if (!skipBytes(static_cast<size_t>(chLen) + 4U)) break;
        }
    }

    if (palScratch) {
        freeTracked(palScratch, sizeof(PaletteScratch));
        palScratch = nullptr;
    }

    if (!foundIdat) {
        close();
        return false;
    }

    m_readyToDecode = true;
    return true;
}

bool LitePngDecoder::nextIdatByte(uint8_t& outByte) {
    if (!m_work) return false;
    if (m_work->readPos < m_work->readLen) {
        outByte = m_work->readBuf[m_work->readPos++];
        return true;
    }
    if (m_idatEnded) {
        return false;
    }

    while (m_idatRemaining == 0U) {
        // Skip 4-byte CRC of completed IDAT chunk and inspect next chunk header
        uint8_t nextHdr[8];
        if (!skipBytes(4U) || !readExact(nextHdr, sizeof(nextHdr))) {
            m_idatEnded = true;
            return false;
        }
        const uint32_t nextLen = readBe32(nextHdr);
        if (nextLen > 0x7FFFFFFFU || memcmp(nextHdr + 4, "IDAT", 4) != 0) {
            m_idatEnded = true;
            return false;
        }
        m_idatRemaining = nextLen;
    }

    const size_t cap = sizeof(m_work->readBuf);
    const size_t want = (m_idatRemaining < cap) ? static_cast<size_t>(m_idatRemaining) : cap;
    const size_t got = m_io.read(m_io.userCtx, m_work->readBuf, want);
    if (got == 0U) {
        m_idatEnded = true;
        return false;
    }
    m_idatRemaining -= static_cast<uint32_t>(got);
    m_work->readPos = 1U;
    m_work->readLen = got;
    outByte = m_work->readBuf[0];
    return true;
}

bool LitePngDecoder::ensureBits(uint8_t count) {
    while (m_bitCount < count) {
        if (m_bitCount > 24U) break;
        uint8_t b = 0U;
        if (!nextIdatByte(b)) {
            return m_bitCount >= count;
        }
        m_bitBuf |= (static_cast<uint32_t>(b) << m_bitCount);
        m_bitCount = static_cast<uint8_t>(m_bitCount + 8U);
    }
    return true;
}

bool LitePngDecoder::getBits(uint8_t count, uint32_t& outBits) {
    if (count == 0U) {
        outBits = 0U;
        return true;
    }
    if (!ensureBits(count)) {
        return false;
    }
    outBits = m_bitBuf & ((1UL << count) - 1UL);
    m_bitBuf >>= count;
    m_bitCount = static_cast<uint8_t>(m_bitCount - count);
    return true;
}

void LitePngDecoder::alignToByteBoundary() {
    const uint8_t drop = static_cast<uint8_t>(m_bitCount & 7U);
    m_bitBuf >>= drop;
    m_bitCount = static_cast<uint8_t>(m_bitCount - drop);
}

bool LitePngDecoder::readAlignedByte(uint8_t& outByte) {
    if (m_bitCount >= 8U) {
        outByte = static_cast<uint8_t>(m_bitBuf & 0xFFU);
        m_bitBuf >>= 8;
        m_bitCount = static_cast<uint8_t>(m_bitCount - 8U);
        return true;
    }
    m_bitBuf = 0U;
    m_bitCount = 0U;
    return nextIdatByte(outByte);
}

template <typename TableT>
int LitePngDecoder::decodeHuffmanSymbol(const TableT& tbl) {
    ensureBits(15U);
    const uint16_t f = tbl.fast[m_bitBuf & 0xFFU];
    if (f != 0U) {
        const uint8_t len = static_cast<uint8_t>(f >> 9);
        if (len <= m_bitCount) {
            m_bitBuf >>= len;
            m_bitCount = static_cast<uint8_t>(m_bitCount - len);
            return static_cast<int>(f & 0x1FFU);
        }
    }
    int code = 0;
    int first = 0;
    int index = 0;
    for (int len = 1; len <= 15; ++len) {
        if (m_bitCount == 0U && !ensureBits(1U)) {
            return -1;
        }
        code |= static_cast<int>(m_bitBuf & 1U);
        m_bitBuf >>= 1;
        m_bitCount--;
        const int cnt = static_cast<int>(tbl.count[len]);
        if (code - cnt < first) {
            return static_cast<int>(tbl.symbol[index + (code - first)]);
        }
        index += cnt;
        first += cnt;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

bool LitePngDecoder::allocateWindowPages(size_t zlibWinMax) {
    size_t totalWinBytes = 0U;
    if (m_rawImageBytes <= 32768U) {
        m_linearWindow = true;
        m_winMask = 0U;
        totalWinBytes = (m_rawImageBytes > 0U) ? m_rawImageBytes : 1U;
    } else {
        m_linearWindow = false;
        totalWinBytes = zlibWinMax;
        m_winMask = zlibWinMax - 1U;
    }

    size_t rem = totalWinBytes;
    for (size_t p = 0U; p < kMaxWindowPages && rem > 0U; ++p) {
        const size_t pgSz = (rem > kWindowPageBytes) ? kWindowPageBytes : rem;
        m_winPages[p] = static_cast<uint8_t*>(allocTracked(pgSz));
        if (!m_winPages[p]) {
            return false;
        }
        m_winPageSizes[p] = pgSz;
        rem -= pgSz;
    }
    return rem == 0U;
}

bool LitePngDecoder::unfilterCurrentRow(uint8_t filterType) {
    const size_t bpp = m_filterBpp;
    const size_t n = m_rowBytes;
    uint8_t* cur = m_currRow;
    const uint8_t* prev = m_prevRow;

    switch (filterType) {
        case 0U: // None
            return true;
        case 1U: // Sub
            for (size_t i = bpp; i < n; ++i) {
                cur[i] = static_cast<uint8_t>(cur[i] + cur[i - bpp]);
            }
            return true;
        case 2U: // Up
            for (size_t i = 0U; i < n; ++i) {
                cur[i] = static_cast<uint8_t>(cur[i] + prev[i]);
            }
            return true;
        case 3U: // Average
            for (size_t i = 0U; i < n; ++i) {
                const uint32_t a = (i >= bpp) ? cur[i - bpp] : 0U;
                const uint32_t b = prev[i];
                cur[i] = static_cast<uint8_t>(cur[i] + ((a + b) >> 1));
            }
            return true;
        case 4U: // Paeth
            for (size_t i = 0U; i < n; ++i) {
                const int a = (i >= bpp) ? static_cast<int>(cur[i - bpp]) : 0;
                const int b = static_cast<int>(prev[i]);
                const int c = (i >= bpp) ? static_cast<int>(prev[i - bpp]) : 0;
                const int p = a + b - c;
                const int pa = (p >= a) ? (p - a) : (a - p);
                const int pb = (p >= b) ? (p - b) : (b - p);
                const int pc = (p >= c) ? (p - c) : (c - p);
                const int pr = (pa <= pb && pa <= pc) ? a : ((pb <= pc) ? b : c);
                cur[i] = static_cast<uint8_t>(cur[i] + pr);
            }
            return true;
        default:
            return false;
    }
}

void LitePngDecoder::convertRowToRgb565(const uint8_t* srcRow, uint16_t* dst565) const {
    const uint16_t w = m_width;

    switch (m_colorType) {
        case 3U: { // Indexed-color palette (1, 2, 4, 8-bit)
            const uint16_t* pal = m_palette565;
            if (m_bitDepth == 8U) {
                for (uint16_t x = 0U; x < w; ++x) {
                    dst565[x] = pal[srcRow[x]];
                }
            } else if (m_bitDepth == 4U) {
                for (uint16_t x = 0U; x < w; ++x) {
                    const uint8_t byteVal = srcRow[x >> 1];
                    const uint8_t idx = (x & 1U) ? (byteVal & 0x0FU) : (byteVal >> 4);
                    dst565[x] = pal[idx];
                }
            } else if (m_bitDepth == 2U) {
                for (uint16_t x = 0U; x < w; ++x) {
                    const uint8_t shift = static_cast<uint8_t>(6U - ((x & 3U) << 1));
                    const uint8_t idx = (srcRow[x >> 2] >> shift) & 0x03U;
                    dst565[x] = pal[idx];
                }
            } else { // 1-bit
                for (uint16_t x = 0U; x < w; ++x) {
                    const uint8_t shift = static_cast<uint8_t>(7U - (x & 7U));
                    const uint8_t idx = (srcRow[x >> 3] >> shift) & 0x01U;
                    dst565[x] = pal[idx];
                }
            }
            break;
        }

        case 2U: { // Truecolor RGB (8 or 16-bit)
            if (m_bitDepth == 8U) {
                const uint8_t tr = static_cast<uint8_t>(m_trnsR16 & 0xFFU);
                const uint8_t tg = static_cast<uint8_t>(m_trnsG16 & 0xFFU);
                const uint8_t tb = static_cast<uint8_t>(m_trnsB16 & 0xFFU);
                for (uint16_t x = 0U; x < w; ++x) {
                    const uint8_t r = srcRow[x * 3U + 0U];
                    const uint8_t g = srcRow[x * 3U + 1U];
                    const uint8_t b = srcRow[x * 3U + 2U];
                    if (m_hasTrnsKey && r == tr && g == tg && b == tb) {
                        dst565[x] = 0U;
                    } else {
                        dst565[x] = rgb888To565(r, g, b);
                    }
                }
            } else { // 16-bit RGB
                for (uint16_t x = 0U; x < w; ++x) {
                    const size_t off = static_cast<size_t>(x) * 6U;
                    if (m_hasTrnsKey) {
                        const uint16_t r16 = static_cast<uint16_t>((static_cast<uint16_t>(srcRow[off + 0U]) << 8) | srcRow[off + 1U]);
                        const uint16_t g16 = static_cast<uint16_t>((static_cast<uint16_t>(srcRow[off + 2U]) << 8) | srcRow[off + 3U]);
                        const uint16_t b16 = static_cast<uint16_t>((static_cast<uint16_t>(srcRow[off + 4U]) << 8) | srcRow[off + 5U]);
                        if (r16 == m_trnsR16 && g16 == m_trnsG16 && b16 == m_trnsB16) {
                            dst565[x] = 0U;
                            continue;
                        }
                    }
                    dst565[x] = rgb888To565(srcRow[off + 0U], srcRow[off + 2U], srcRow[off + 4U]);
                }
            }
            break;
        }

        case 6U: { // Truecolor + Alpha RGBA (8 or 16-bit)
            if (m_bitDepth == 8U) {
                for (uint16_t x = 0U; x < w; ++x) {
                    const size_t off = static_cast<size_t>(x) * 4U;
                    dst565[x] = blendOverBlack565(
                        srcRow[off + 0U],
                        srcRow[off + 1U],
                        srcRow[off + 2U],
                        srcRow[off + 3U]
                    );
                }
            } else { // 16-bit RGBA
                for (uint16_t x = 0U; x < w; ++x) {
                    const size_t off = static_cast<size_t>(x) * 8U;
                    dst565[x] = blendOverBlack565(
                        srcRow[off + 0U],
                        srcRow[off + 2U],
                        srcRow[off + 4U],
                        srcRow[off + 6U]
                    );
                }
            }
            break;
        }

        case 0U: { // Grayscale (1, 2, 4, 8, 16-bit)
            if (m_bitDepth == 8U) {
                const uint8_t tg = static_cast<uint8_t>(m_trnsGray16 & 0xFFU);
                for (uint16_t x = 0U; x < w; ++x) {
                    const uint8_t v = srcRow[x];
                    dst565[x] = (m_hasTrnsKey && v == tg) ? 0U : rgb888To565(v, v, v);
                }
            } else if (m_bitDepth == 4U) {
                const uint8_t tg = static_cast<uint8_t>(m_trnsGray16 & 0x0FU);
                for (uint16_t x = 0U; x < w; ++x) {
                    const uint8_t byteVal = srcRow[x >> 1];
                    const uint8_t s = (x & 1U) ? (byteVal & 0x0FU) : (byteVal >> 4);
                    const uint8_t v = static_cast<uint8_t>((s << 4) | s);
                    dst565[x] = (m_hasTrnsKey && s == tg) ? 0U : rgb888To565(v, v, v);
                }
            } else if (m_bitDepth == 2U) {
                const uint8_t tg = static_cast<uint8_t>(m_trnsGray16 & 0x03U);
                for (uint16_t x = 0U; x < w; ++x) {
                    const uint8_t shift = static_cast<uint8_t>(6U - ((x & 3U) << 1));
                    const uint8_t s = (srcRow[x >> 2] >> shift) & 0x03U;
                    const uint8_t v = static_cast<uint8_t>(s * 85U);
                    dst565[x] = (m_hasTrnsKey && s == tg) ? 0U : rgb888To565(v, v, v);
                }
            } else if (m_bitDepth == 1U) {
                const uint8_t tg = static_cast<uint8_t>(m_trnsGray16 & 0x01U);
                for (uint16_t x = 0U; x < w; ++x) {
                    const uint8_t shift = static_cast<uint8_t>(7U - (x & 7U));
                    const uint8_t s = (srcRow[x >> 3] >> shift) & 0x01U;
                    const uint8_t v = s ? 255U : 0U;
                    dst565[x] = (m_hasTrnsKey && s == tg) ? 0U : rgb888To565(v, v, v);
                }
            } else { // 16-bit Grayscale
                for (uint16_t x = 0U; x < w; ++x) {
                    const size_t off = static_cast<size_t>(x) * 2U;
                    const uint16_t s16 = static_cast<uint16_t>((static_cast<uint16_t>(srcRow[off]) << 8) | srcRow[off + 1U]);
                    const uint8_t v = srcRow[off];
                    dst565[x] = (m_hasTrnsKey && s16 == m_trnsGray16) ? 0U : rgb888To565(v, v, v);
                }
            }
            break;
        }

        case 4U: { // Grayscale + Alpha (8 or 16-bit)
            if (m_bitDepth == 8U) {
                for (uint16_t x = 0U; x < w; ++x) {
                    const uint8_t v = srcRow[x * 2U + 0U];
                    const uint8_t a = srcRow[x * 2U + 1U];
                    dst565[x] = blendOverBlack565(v, v, v, a);
                }
            } else {
                for (uint16_t x = 0U; x < w; ++x) {
                    const uint8_t v = srcRow[x * 4U + 0U];
                    const uint8_t a = srcRow[x * 4U + 2U];
                    dst565[x] = blendOverBlack565(v, v, v, a);
                }
            }
            break;
        }

        default:
            memset(dst565, 0, static_cast<size_t>(w) * sizeof(uint16_t));
            break;
    }
}

bool LitePngDecoder::emitDecodedByte(uint8_t b, LitePngRowCallback onRow, void* rowUserCtx) {
    if (m_outPos >= m_rawImageBytes) {
        return false;
    }

    const size_t wIdx = m_linearWindow ? m_outPos : (m_outPos & m_winMask);
    m_winPages[wIdx >> kWindowPageShift][wIdx & kWindowPageMask] = b;
    m_outPos++;

    if (m_scanlinePos == 0U) {
        if (b > 4U) {
            return false;
        }
        m_curFilter = b;
        m_scanlinePos = 1U;
    } else {
        m_currRow[m_scanlinePos - 1U] = b;
        m_scanlinePos++;
        if (m_scanlinePos > m_rowBytes) {
            if (!unfilterCurrentRow(m_curFilter)) {
                return false;
            }
            convertRowToRgb565(m_currRow, m_rgb565Row);
            if (!onRow(static_cast<int>(m_curY), static_cast<int>(m_width), m_rgb565Row, rowUserCtx)) {
                return false;
            }
            uint8_t* tmp = m_prevRow;
            m_prevRow = m_currRow;
            m_currRow = tmp;
            m_scanlinePos = 0U;
            m_curY++;
        }
    }
    return true;
}

bool LitePngDecoder::decode(LitePngRowCallback onRow, void* rowUserCtx) {
    if (!m_readyToDecode || !onRow) {
        return false;
    }
    m_readyToDecode = false;

    struct ScopeGuard {
        LitePngDecoder* self;
        ~ScopeGuard() { self->close(); }
    } cleanup = {this};
    (void)cleanup;

    m_workAllocBytes = sizeof(InflateWork);
    m_work = static_cast<InflateWork*>(allocTracked(m_workAllocBytes));
    m_prevRowAllocBytes = m_rowBytes;
    m_prevRow = static_cast<uint8_t*>(allocTracked(m_prevRowAllocBytes));
    m_currRowAllocBytes = m_rowBytes;
    m_currRow = static_cast<uint8_t*>(allocTracked(m_currRowAllocBytes));
    m_rgb565RowAllocBytes = static_cast<size_t>(m_width) * sizeof(uint16_t);
    m_rgb565Row = static_cast<uint16_t*>(allocTracked(m_rgb565RowAllocBytes));

    if (!m_work || !m_prevRow || !m_currRow || !m_rgb565Row) {
        return false;
    }

    m_work->readPos = 0U;
    m_work->readLen = 0U;
    memset(m_prevRow, 0, m_rowBytes);
    memset(m_currRow, 0, m_rowBytes);

    m_bitBuf = 0U;
    m_bitCount = 0U;
    m_outPos = 0U;
    m_scanlinePos = 0U;
    m_curFilter = 0U;
    m_curY = 0U;

    // 2-byte RFC 1950 zlib stream header (CMF, FLG)
    uint8_t cmf = 0U;
    uint8_t flg = 0U;
    if (!nextIdatByte(cmf) || !nextIdatByte(flg)) {
        return false;
    }
    if ((cmf & 0x0FU) != 8U) return false;
    const uint8_t cinfo = static_cast<uint8_t>((cmf >> 4) & 0x0FU);
    if (cinfo > 7U) return false;
    if ((((static_cast<uint16_t>(cmf) << 8) | flg) % 31U) != 0U) return false;
    if ((flg & 0x20U) != 0U) return false; // Preset dictionary forbidden in PNG

    const size_t zlibWinMax = static_cast<size_t>(1U) << (cinfo + 8U);
    if (!allocateWindowPages(zlibWinMax)) {
        return false;
    }

    uint32_t bfinal = 0U;
    do {
        uint32_t btype = 0U;
        if (!getBits(1U, bfinal) || !getBits(2U, btype)) {
            return false;
        }

        if (btype == 0U) {
            // Stored uncompressed block
            alignToByteBoundary();
            uint8_t lh[4];
            for (int i = 0; i < 4; ++i) {
                if (!readAlignedByte(lh[i])) return false;
            }
            const uint16_t len = static_cast<uint16_t>(lh[0] | (static_cast<uint16_t>(lh[1]) << 8));
            const uint16_t nlen = static_cast<uint16_t>(lh[2] | (static_cast<uint16_t>(lh[3]) << 8));
            if (len != static_cast<uint16_t>(~nlen)) {
                return false;
            }
            if (m_outPos + len > m_rawImageBytes) {
                return false;
            }
            for (uint16_t i = 0U; i < len; ++i) {
                uint8_t b = 0U;
                if (!readAlignedByte(b) || !emitDecodedByte(b, onRow, rowUserCtx)) {
                    return false;
                }
            }
        } else if (btype == 1U || btype == 2U) {
            if (btype == 1U) {
                for (size_t i = 0U; i <= 143U; ++i) m_work->lengths[i] = 8U;
                for (size_t i = 144U; i <= 255U; ++i) m_work->lengths[i] = 9U;
                for (size_t i = 256U; i <= 279U; ++i) m_work->lengths[i] = 7U;
                for (size_t i = 280U; i <= 287U; ++i) m_work->lengths[i] = 8U;
                if (!buildHuffmanTable(m_work->litlen, m_work->lengths, 288U, false)) return false;

                for (size_t i = 0U; i < 32U; ++i) m_work->lengths[i] = 5U;
                if (!buildHuffmanTable(m_work->dist, m_work->lengths, 32U, false)) return false;
            } else {
                uint32_t hlit = 0U;
                uint32_t hdist = 0U;
                uint32_t hclen = 0U;
                if (!getBits(5U, hlit) || !getBits(5U, hdist) || !getBits(4U, hclen)) {
                    return false;
                }
                const size_t nlit = static_cast<size_t>(hlit) + 257U;
                const size_t ndist = static_cast<size_t>(hdist) + 1U;
                const size_t nclen = static_cast<size_t>(hclen) + 4U;
                if (nlit > 286U || ndist > 32U) {
                    return false;
                }

                memset(m_work->lengths, 0, 19U);
                for (size_t i = 0U; i < nclen; ++i) {
                    uint32_t cl = 0U;
                    if (!getBits(3U, cl)) return false;
                    m_work->lengths[kCodeLenOrder[i]] = static_cast<uint8_t>(cl);
                }
                if (!buildHuffmanTable(m_work->codelen, m_work->lengths, 19U, false)) {
                    return false;
                }

                const size_t totalCodes = nlit + ndist;
                size_t idx = 0U;
                while (idx < totalCodes) {
                    const int sym = decodeHuffmanSymbol(m_work->codelen);
                    if (sym < 0) return false;
                    if (sym < 16) {
                        m_work->lengths[idx++] = static_cast<uint8_t>(sym);
                    } else {
                        uint8_t repVal = 0U;
                        uint32_t repCount = 0U;
                        if (sym == 16) {
                            if (idx == 0U) return false;
                            uint32_t extra = 0U;
                            if (!getBits(2U, extra)) return false;
                            repVal = m_work->lengths[idx - 1U];
                            repCount = 3U + extra;
                        } else if (sym == 17) {
                            uint32_t extra = 0U;
                            if (!getBits(3U, extra)) return false;
                            repCount = 3U + extra;
                        } else if (sym == 18) {
                            uint32_t extra = 0U;
                            if (!getBits(7U, extra)) return false;
                            repCount = 11U + extra;
                        } else {
                            return false;
                        }
                        if (idx + repCount > totalCodes) return false;
                        for (uint32_t r = 0U; r < repCount; ++r) {
                            m_work->lengths[idx++] = repVal;
                        }
                    }
                }

                // End-of-block symbol 256 must always be present in literal/length tree
                if (m_work->lengths[256] == 0U) {
                    return false;
                }
                if (!buildHuffmanTable(m_work->litlen, m_work->lengths, nlit, false) ||
                    !buildHuffmanTable(m_work->dist, m_work->lengths + nlit, ndist, true)) {
                    return false;
                }
            }

            for (;;) {
                const int sym = decodeHuffmanSymbol(m_work->litlen);
                if (sym < 0) {
                    return false;
                }
                if (sym < 256) {
                    if (!emitDecodedByte(static_cast<uint8_t>(sym), onRow, rowUserCtx)) {
                        return false;
                    }
                } else if (sym == 256) {
                    break;
                } else {
                    const int lenIdx = sym - 257;
                    if (lenIdx >= 29) return false;
                    uint32_t lenExtra = 0U;
                    if (!getBits(kLenExtra[lenIdx], lenExtra)) return false;
                    const size_t copyLen = static_cast<size_t>(kLenBase[lenIdx]) + lenExtra;

                    const int distSym = decodeHuffmanSymbol(m_work->dist);
                    if (distSym < 0 || distSym >= 30) return false;
                    uint32_t distExtra = 0U;
                    if (!getBits(kDistExtra[distSym], distExtra)) return false;
                    const size_t dist = static_cast<size_t>(kDistBase[distSym]) + distExtra;

                    if (dist == 0U || dist > m_outPos) return false;
                    if (!m_linearWindow && dist > (m_winMask + 1U)) return false;
                    if (m_outPos + copyLen > m_rawImageBytes) return false;

                    for (size_t i = 0U; i < copyLen; ++i) {
                        const size_t srcPos = m_outPos - dist;
                        const size_t rIdx = m_linearWindow ? srcPos : (srcPos & m_winMask);
                        const uint8_t b = m_winPages[rIdx >> kWindowPageShift][rIdx & kWindowPageMask];
                        if (!emitDecodedByte(b, onRow, rowUserCtx)) {
                            return false;
                        }
                    }
                }
            }
        } else {
            return false;
        }
    } while (bfinal == 0U);

    return (m_outPos == m_rawImageBytes) && (m_curY == m_height);
}

} // namespace drawing
} // namespace core
