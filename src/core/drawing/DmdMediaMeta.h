#pragma once

#include <cstddef>
#include <cstdint>

namespace core {
namespace drawing {

/**
 * @brief Zero-heap embedded Showcase media metadata parser (`DMDMETA:{...}`).
 *
 * Extracts the `12-hex` canonical render signature (`sig`) from either:
 * - `.dmdz` (`DMDZ` v2 lossless True-RGB565) `DMDM` EOF trailer (`<= 384` tail bytes), or
 * - `.gif` (`GIF89a` `0x21 0xFE` Comment Extension) header (`<= 1,024` head bytes).
 *
 * Compatible with `-std=gnu++11`, zero dynamic allocations, zero `String`.
 */
class DmdMediaMeta {
public:
    static constexpr size_t DMDZ_TAIL_READ_BYTES = 384U;
    static constexpr size_t GIF_HEAD_READ_BYTES = 1024U;

    /**
     * @brief Extract `"sig"` from a raw tail (`.dmdz`) or head (`.gif`) byte buffer.
     * @return `true` when a valid `6..24` hex/alphanumeric signature was written to `outSig`.
     */
    static bool extractEmbeddedRenderSig(
        const uint8_t* buf,
        size_t len,
        char* outSig,
        size_t outCap
    );

    /**
     * @brief Case-insensitive `.dmdz` extension check (zero heap).
     */
    static bool hasDmdzExtension(const char* path);

#if defined(ESP32) && !defined(UNIT_TEST)
    /**
     * @brief Core 0 helper: reads only the final `384 B` (`.dmdz`) or initial `1,024 B` (`.gif`)
     *        from `sdPath` under a short `SdLockGuard` and extracts `outSig`.
     *        Reuses `scratchBuf` when provided (`0` stack buffer & `0` heap alloc on `esp32dev`).
     */
    static bool readEmbeddedRenderSigFromSd(
        const char* sdPath,
        char* outSig,
        size_t outCap,
        uint8_t* scratchBuf = nullptr,
        size_t scratchCap = 0U
    );
#endif
};

} // namespace drawing
} // namespace core
