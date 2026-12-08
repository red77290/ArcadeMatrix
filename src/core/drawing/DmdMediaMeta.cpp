#include "DmdMediaMeta.h"

#include <cstring>
#include <new>

#if defined(ESP32) && !defined(UNIT_TEST)
#include "../SDUtils.h"
#include "../SdLockGuard.h"
#endif

#if defined(HARDWARE_PROFILE_ESP32_DEV)
#pragma GCC optimize("Os")
#endif

namespace core {
namespace drawing {

namespace {

constexpr char kMarkerPrefix[] = "DMDMETA:{";
constexpr size_t kMarkerPrefixLen = sizeof(kMarkerPrefix) - 1U;
constexpr char kSigKey[] = "\"sig\":\"";
constexpr size_t kSigKeyLen = sizeof(kSigKey) - 1U;

inline char toLowerAscii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline bool isSigChar(char c) {
    return (c >= '0' && c <= '9') ||
           (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

const uint8_t* findSubslice(
    const uint8_t* hay,
    size_t hayLen,
    const char* needle,
    size_t needleLen
) {
    if (!hay || !needle || needleLen == 0U || hayLen < needleLen) {
        return nullptr;
    }
    const size_t limit = hayLen - needleLen;
    for (size_t i = 0U; i <= limit; ++i) {
        if (memcmp(hay + i, needle, needleLen) == 0) {
            return hay + i;
        }
    }
    return nullptr;
}

bool parseSigFromMarkerSlice(
    const uint8_t* markerStart,
    size_t maxLen,
    char* outSig,
    size_t outCap
) {
    if (!markerStart || maxLen <= kMarkerPrefixLen || !outSig || outCap < 13U) {
        return false;
    }
    if (memcmp(markerStart, kMarkerPrefix, kMarkerPrefixLen) != 0) {
        return false;
    }
    const size_t scanCap = (maxLen > 1024U) ? 1024U : maxLen;
    size_t closeBrace = 0U;
    for (size_t i = kMarkerPrefixLen; i < scanCap; ++i) {
        if (markerStart[i] == static_cast<uint8_t>('}')) {
            closeBrace = i;
            break;
        }
    }
    if (closeBrace == 0U) {
        return false;
    }

    const uint8_t* sigKeyPos = findSubslice(
        markerStart + kMarkerPrefixLen - 1U,
        (closeBrace + 1U) - (kMarkerPrefixLen - 1U),
        kSigKey,
        kSigKeyLen
    );
    if (!sigKeyPos) {
        return false;
    }

    const uint8_t* valPtr = sigKeyPos + kSigKeyLen;
    const uint8_t* endPtr = markerStart + closeBrace;
    size_t sigLen = 0U;
    while ((valPtr + sigLen) < endPtr && valPtr[sigLen] != static_cast<uint8_t>('"')) {
        const char ch = static_cast<char>(valPtr[sigLen]);
        if (!isSigChar(ch) || sigLen >= 24U || (sigLen + 1U) >= outCap) {
            return false;
        }
        outSig[sigLen] = toLowerAscii(ch);
        ++sigLen;
    }
    if (sigLen < 6U || (valPtr + sigLen) >= endPtr || valPtr[sigLen] != static_cast<uint8_t>('"')) {
        outSig[0] = '\0';
        return false;
    }
    outSig[sigLen] = '\0';
    return true;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
bool parseGifCommentBlocksForSig(
    const uint8_t* buf,
    size_t len,
    size_t& ioPos,
    char* outSig,
    size_t outCap
) {
    uint8_t commentJoined[384];
    size_t joinedLen = 0U;
    while (ioPos < len) {
        const uint8_t subLen = buf[ioPos++];
        if (subLen == 0U) {
            break;
        }
        if ((ioPos + subLen) > len) {
            ioPos = len;
            break;
        }
        if (joinedLen < sizeof(commentJoined)) {
            const size_t copyN = ((joinedLen + subLen) <= sizeof(commentJoined))
                ? static_cast<size_t>(subLen)
                : (sizeof(commentJoined) - joinedLen);
            memcpy(commentJoined + joinedLen, buf + ioPos, copyN);
            joinedLen += copyN;
        }
        ioPos += subLen;
    }
    if (joinedLen <= kMarkerPrefixLen) {
        return false;
    }
    const uint8_t* mPos = findSubslice(commentJoined, joinedLen, kMarkerPrefix, kMarkerPrefixLen);
    if (!mPos) {
        return false;
    }
    const size_t rem = joinedLen - static_cast<size_t>(mPos - commentJoined);
    return parseSigFromMarkerSlice(mPos, rem, outSig, outCap);
}

} // namespace

bool DmdMediaMeta::hasDmdzExtension(const char* path) {
    if (!path) {
        return false;
    }
    const size_t n = strlen(path);
    if (n < 5U) {
        return false;
    }
    const char* ext = path + (n - 5U);
    return ext[0] == '.' &&
           toLowerAscii(ext[1]) == 'd' &&
           toLowerAscii(ext[2]) == 'm' &&
           toLowerAscii(ext[3]) == 'd' &&
           toLowerAscii(ext[4]) == 'z';
}

bool DmdMediaMeta::extractEmbeddedRenderSig(
    const uint8_t* buf,
    size_t len,
    char* outSig,
    size_t outCap
) {
    if (outSig && outCap > 0U) {
        outSig[0] = '\0';
    }
    if (!buf || len < 16U || !outSig || outCap < 13U) {
        return false;
    }

    // 1. O(1) check for `.dmdz` `DMDM` EOF trailer: `[0x0000] + "DMDMETA:{...}" + [u16 len] + "DMDM"`
    if (buf[len - 4U] == 'D' &&
        buf[len - 3U] == 'M' &&
        buf[len - 2U] == 'D' &&
        buf[len - 1U] == 'M') {
        const uint16_t markerLen = static_cast<uint16_t>(buf[len - 6U]) |
                                   (static_cast<uint16_t>(buf[len - 5U]) << 8);
        if (markerLen > kMarkerPrefixLen &&
            markerLen <= 1024U &&
            len >= (static_cast<size_t>(markerLen) + 6U)) {
            const size_t start = len - 6U - static_cast<size_t>(markerLen);
            if (parseSigFromMarkerSlice(buf + start, markerLen, outSig, outCap)) {
                return true;
            }
        }
    }

    // 2. Spec-compliant `GIF87a`/`GIF89a` Comment Extension (`0x21 0xFE`) multi-sub-block reassembly
    if (len >= 14U && memcmp(buf, "GIF8", 4U) == 0 && (buf[4] == '9' || buf[4] == '7') && buf[5] == 'a') {
        size_t pos = 13U;
        if ((buf[10] & 0x80U) != 0U) {
            const size_t gctBytes = 3U * (static_cast<size_t>(1U) << ((buf[10] & 0x07U) + 1U));
            pos += gctBytes;
        }
        while ((pos + 2U) < len && buf[pos] == 0x21U) {
            const uint8_t label = buf[pos + 1U];
            pos += 2U;
            if (label == 0xFEU) {
                if (parseGifCommentBlocksForSig(buf, len, pos, outSig, outCap)) {
                    return true;
                }
            } else {
                while (pos < len) {
                    const uint8_t subLen = buf[pos++];
                    if (subLen == 0U) {
                        break;
                    }
                    if ((pos + subLen) > len) {
                        pos = len;
                        break;
                    }
                    pos += subLen;
                }
            }
        }
    }

    // 3. Fallback bounded scan for contiguous `"DMDMETA:{"` slice
    const uint8_t* found = findSubslice(buf, len, kMarkerPrefix, kMarkerPrefixLen);
    if (!found) {
        return false;
    }
    const size_t rem = len - static_cast<size_t>(found - buf);
    return parseSigFromMarkerSlice(found, rem, outSig, outCap);
}

#if defined(ESP32) && !defined(UNIT_TEST)
bool DmdMediaMeta::readEmbeddedRenderSigFromSd(
    const char* sdPath,
    char* outSig,
    size_t outCap,
    uint8_t* scratchBuf,
    size_t scratchCap
) {
    if (outSig && outCap > 0U) {
        outSig[0] = '\0';
    }
    if (!sdPath || sdPath[0] == '\0' || !outSig || outCap < 13U || sdMutex == nullptr) {
        return false;
    }

    const bool isDmdz = hasDmdzExtension(sdPath);
    const size_t maxWindow = isDmdz ? DMDZ_TAIL_READ_BYTES : GIF_HEAD_READ_BYTES;
    uint8_t* workBuf = nullptr;
    bool ownsHeapBuf = false;
    if (scratchBuf != nullptr && scratchCap >= maxWindow) {
        workBuf = scratchBuf;
    } else {
        workBuf = new (std::nothrow) uint8_t[maxWindow];
        if (!workBuf) {
            return false;
        }
        ownsHeapBuf = true;
    }

    size_t bytesRead = 0U;
    {
        SdLockGuard guard(pdMS_TO_TICKS(400));
        if (guard && sd.exists(sdPath)) {
            FsFile f = sd.open(sdPath, FILE_OPEN_READ);
            if (f) {
                const size_t fSize = static_cast<size_t>(f.size());
                if (fSize >= 16U) {
                    const size_t toRead = (fSize > maxWindow) ? maxWindow : fSize;
                    if (isDmdz) {
                        const size_t seekOff = fSize - toRead;
                        if (seekOff == 0U || f.seek(seekOff)) {
                            const int r = f.read(workBuf, toRead);
                            if (r > 0) {
                                bytesRead = static_cast<size_t>(r);
                            }
                        }
                    } else {
                        const int r = f.read(workBuf, toRead);
                        if (r > 0) {
                            bytesRead = static_cast<size_t>(r);
                        }
                    }
                }
                f.close();
            }
        }
    }

    const bool ok = (bytesRead >= 16U) && extractEmbeddedRenderSig(workBuf, bytesRead, outSig, outCap);
    if (ownsHeapBuf) {
        delete[] workBuf;
    }
    return ok;
}
#endif

} // namespace drawing
} // namespace core
