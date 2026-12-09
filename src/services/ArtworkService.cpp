#include "../hal/BuildCapabilities.h"
#include "ArtworkService.h"

#if !AM_CAP_PSRAM_FEATURES && !AM_CAP_AUDIO_SUBSYSTEM

ArtworkService artworkService;

ArtworkService::ArtworkService()
    : _activeBitmapBuffer(nullptr), _retiredBitmapBuffer(nullptr),
      _width(0), _height(0), _generation(0), _hasPsram(false) {}
ArtworkService::~ArtworkService() {}
void ArtworkService::clear() {}
String ArtworkService::normalizeArtworkUrl(const String& url) { return url; }
String ArtworkService::resolveArtworkDownloadUrl(const String& url, int, int, bool) { return url; }
String ArtworkService::loadArtwork(const String&, int, int) { return String(); }
ArtworkSnapshot ArtworkService::getSnapshot() const { return ArtworkSnapshot{}; }
const uint16_t* ArtworkService::getArtworkBitmap(const char*, int& width, int& height) {
    width = 0;
    height = 0;
    return nullptr;
}
const uint16_t* ArtworkService::getArtworkBitmap(const String&, int& width, int& height) {
    width = 0;
    height = 0;
    return nullptr;
}

#else

#include "../core/Logger.h"
#include <cstdlib>
#include <cstring>
#include <memory>

#if defined(ARDUINO)
#include "../core/NetworkBudget.h"
#include "../core/net/SecureHttpClient.h"
#include <WiFi.h>
#include <WiFiClient.h>
#include <HTTPClient.h>
#include <esp_heap_caps.h>
#endif

ArtworkService artworkService;

ArtworkService::ArtworkService()
    : _activeBitmapBuffer(nullptr), _retiredBitmapBuffer(nullptr),
      _width(0), _height(0), _generation(0), _hasPsram(false) {
#if defined(ARDUINO) && defined(ESP32)
    _hasPsram = psramFound();
#endif
}

ArtworkService::~ArtworkService() {
    clear();
}

void ArtworkService::clear() {
    std::lock_guard<std::mutex> lock(_mutex);
    uint16_t* active = const_cast<uint16_t*>(_activeBitmapBuffer.load(std::memory_order_relaxed));
    if (active) {
        free(active);
        _activeBitmapBuffer.store(nullptr, std::memory_order_release);
    }
    if (_retiredBitmapBuffer) {
        free(_retiredBitmapBuffer);
        _retiredBitmapBuffer = nullptr;
    }
    _width.store(0, std::memory_order_relaxed);
    _height.store(0, std::memory_order_relaxed);
    _currentArtworkId = "";
    _currentUrl = "";
    _currentArtworkTimestamp.store(0, std::memory_order_release);
    _generation.fetch_add(1, std::memory_order_release);
}

namespace {

bool parseIpv4Octets(const String& host, int outOctets[4]) {
    const char* s = host.c_str();
    if (!s || *s == '\0') return false;
    for (int i = 0; i < 4; ++i) {
        if (*s < '0' || *s > '9') return false;
        int val = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            val = val * 10 + (*s - '0');
            if (val > 255) return false;
            ++s;
            ++digits;
        }
        if (digits == 0) return false;
        outOctets[i] = val;
        if (i < 3) {
            if (*s != '.') return false;
            ++s;
        }
    }
    return *s == '\0';
}

bool isPrivateOrLocalArtworkHost(const String& rawHost) {
    if (rawHost.isEmpty()) return true;
    String host = rawHost;
    host.toLowerCase();
    if (host.startsWith("[") && host.endsWith("]") && host.length() >= 2U) {
        host = host.substring(1, host.length() - 1);
    }
    if (host == "localhost" || host == "::1" || host.startsWith("fe80:") ||
        host.startsWith("fc") || host.startsWith("fd")) {
        return true;
    }
    if (host.endsWith(".local") || host.endsWith(".lan") || host.endsWith(".home.arpa")) {
        return true;
    }
    int octets[4] = {0, 0, 0, 0};
    if (parseIpv4Octets(host, octets)) {
        const int a = octets[0];
        const int b = octets[1];
        if (a == 0 || a == 10 || a == 127) return true;
        if (a == 169 && b == 254) return true;
        if (a == 192 && b == 168) return true;
        if (a == 172 && b >= 16 && b <= 31) return true;
        if (a == 100 && b >= 64 && b <= 127) return true;
        return false;
    }
    // Single-label NetBIOS/mDNS LAN hostname without public TLD dot (e.g. http://jellyfin:8096/...)
    if (host.indexOf('.') == -1) {
        return true;
    }
    return false;
}

String extractUrlHost(const String& url) {
    int schemeIdx = url.indexOf("://");
    if (schemeIdx < 0) return "";
    const int authorityStart = schemeIdx + 3;
    int authorityEnd = static_cast<int>(url.length());
    for (int i = authorityStart; i < authorityEnd; ++i) {
        const char c = url[i];
        if (c == '/' || c == '?' || c == '#') {
            authorityEnd = i;
            break;
        }
    }
    String authority = url.substring(authorityStart, authorityEnd);
    const int atPos = authority.lastIndexOf('@');
    if (atPos >= 0) {
        authority = authority.substring(atPos + 1);
    }
    if (authority.startsWith("[")) {
        const int closeBracket = authority.indexOf(']');
        if (closeBracket >= 0) {
            return authority.substring(0, closeBracket + 1);
        }
    }
    const int colonPos = authority.indexOf(':');
    if (colonPos >= 0) {
        return authority.substring(0, colonPos);
    }
    return authority;
}

String percentEncodeUrlComponent(const String& input) {
    static const char kHex[] = "0123456789ABCDEF";
    String encoded;
#if defined(ARDUINO)
    encoded.reserve(input.length() + 24U);
#endif
    for (size_t i = 0; i < input.length(); ++i) {
        const uint8_t b = static_cast<uint8_t>(input[i]);
        const bool unreserved =
            (b >= 'A' && b <= 'Z') ||
            (b >= 'a' && b <= 'z') ||
            (b >= '0' && b <= '9') ||
            b == '-' || b == '_' || b == '.' || b == '~';
        if (unreserved) {
            encoded += static_cast<char>(b);
        } else {
            encoded += '%';
            encoded += kHex[(b >> 4) & 0x0FU];
            encoded += kHex[b & 0x0FU];
        }
    }
    return encoded;
}

String applyGoogleCdnSizeParam(const String& url) {
    if (url.indexOf("googleusercontent.com") != -1 || url.indexOf("ggpht.com") != -1) {
        const int eqPos = url.lastIndexOf('=');
        if (eqPos != -1 && eqPos > static_cast<int>(url.length()) - 20) {
            return url.substring(0, eqPos) + "=w64-h64-c";
        }
        return url + "=w64-h64-c";
    }
    return url;
}

} // namespace

String ArtworkService::normalizeArtworkUrl(const String& url) {
    if (url.isEmpty()) return "";
    String result = url;
    // Prefer plain HTTP to bypass TLS memory footprint and avoid contention with persistent Cast TLS socket
    if (result.startsWith("https://")) {
        result = "http://" + result.substring(8);
    }
    return applyGoogleCdnSizeParam(result);
}

String ArtworkService::resolveArtworkDownloadUrl(const String& url, int targetWidth, int targetHeight, bool usePngProxy) {
    String trimmed = url;
    trimmed.trim();
    if (trimmed.isEmpty()) return "";
    if (!usePngProxy) {
        return normalizeArtworkUrl(trimmed);
    }

    String lowerPrefix = trimmed.substring(0, (trimmed.length() < 8U) ? trimmed.length() : 8U);
    lowerPrefix.toLowerCase();
    const bool isHttp = lowerPrefix.startsWith("http://");
    const bool isHttps = lowerPrefix.startsWith("https://");
    if (!isHttp && !isHttps) {
        return normalizeArtworkUrl(trimmed);
    }

    String host = extractUrlHost(trimmed);
    String lowerHost = host;
    lowerHost.toLowerCase();

    if (lowerHost == "images.weserv.nl" || lowerHost == "wsrv.nl") {
        String plain = isHttps ? ("http://" + trimmed.substring(8)) : trimmed;
        if (plain.indexOf("output=") == -1) {
            plain += (plain.indexOf('?') == -1) ? "?output=png" : "&output=png";
        }
        return plain;
    }

    if (isPrivateOrLocalArtworkHost(lowerHost)) {
        return normalizeArtworkUrl(trimmed);
    }

    const int w = (targetWidth <= 0) ? 32 : ((targetWidth > 128) ? 128 : targetWidth);
    const int h = (targetHeight <= 0) ? 32 : ((targetHeight > 128) ? 128 : targetHeight);
    const String upstream = applyGoogleCdnSizeParam(trimmed);
    return "http://images.weserv.nl/?url=" + percentEncodeUrlComponent(upstream) +
           "&w=" + String(w) + "&h=" + String(h) + "&fit=cover&output=png";
}

#if defined(ARDUINO)
#if !AM_CAP_PNGDEC
#include "../core/drawing/LitePngDecoder.h"
#else
#include <PNGdec.h>
#ifdef INTELSHORT
#undef INTELSHORT
#endif
#ifdef INTELLONG
#undef INTELLONG
#endif
#ifdef MOTOSHORT
#undef MOTOSHORT
#endif
#ifdef MOTOLONG
#undef MOTOLONG
#endif
#endif
#if AM_CAP_JPEGDEC
#include <JPEGDEC.h>
#endif

static uint16_t* s_targetBuf = nullptr;
static int s_targetW = 0;
static int s_targetH = 0;
static int s_srcH = 0;

#if !AM_CAP_PNGDEC
static bool litePngArtworkRowToBuffer(int y, int width, const uint16_t* rgb565Row, void* /*userCtx*/) {
    if (!s_targetBuf || !rgb565Row || width <= 0 || s_targetW <= 0 || s_targetH <= 0) return false;
    const int srcH = (s_srcH > 0) ? s_srcH : s_targetH;
    const int targetY = (y * s_targetH) / srcH;
    if (targetY < 0 || targetY >= s_targetH) return true;
    const int rowBucketStart = (targetY * srcH) / s_targetH;
    if (y != rowBucketStart) return true;
    for (int tx = 0; tx < s_targetW; ++tx) {
        const int srcX = (tx * width) / s_targetW;
        if (srcX >= 0 && srcX < width) {
            s_targetBuf[targetY * s_targetW + tx] = rgb565Row[srcX];
        }
    }
    return true;
}
#else
static PNG* s_currentPng = nullptr;

static int pngDrawToBuffer(PNGDRAW *pDraw) {
    if (!s_targetBuf || !s_currentPng || pDraw->y >= s_targetH) return 0;

    uint16_t lineBuf[128];
    s_currentPng->getLineAsRGB565(pDraw, lineBuf, PNG_RGB565_LITTLE_ENDIAN, 0x00000000);

    int copyW = min((int)pDraw->iWidth, s_targetW);
    for (int x = 0; x < copyW; x++) {
        s_targetBuf[pDraw->y * s_targetW + x] = lineBuf[x];
    }
    return 1;
}
#endif

#if AM_CAP_JPEGDEC
static int jpegDrawToBuffer(JPEGDRAW *pDraw) {
    if (!s_targetBuf || pDraw->y >= s_targetH) return 0;
    int copyW = min((int)pDraw->iWidth, s_targetW - (int)pDraw->x);
    int copyH = min((int)pDraw->iHeight, s_targetH - (int)pDraw->y);
    if (copyW <= 0 || copyH <= 0) return 1;

    for (int y = 0; y < copyH; y++) {
        int targetY = pDraw->y + y;
        if (targetY >= s_targetH) break;
        uint16_t* dst = &s_targetBuf[targetY * s_targetW + pDraw->x];
        const uint16_t* src = &pDraw->pPixels[y * pDraw->iWidth];
        memcpy(dst, src, copyW * sizeof(uint16_t));
    }
    return 1;
}
#endif

static bool decodeImageData(uint8_t* imgData, size_t bytesRead, uint16_t* targetBuf, int targetW, int targetH) {
    if (!imgData || bytesRead < 10) {
        if (imgData) free(imgData);
        return false;
    }
    s_targetBuf = targetBuf;
    s_targetW = targetW;
    s_targetH = targetH;
    s_srcH = targetH;

    bool decoded = false;
#if AM_CAP_JPEGDEC
    // 1. Try JPEG decode if JPEG header (0xFF 0xD8)
    if (bytesRead >= 2 && imgData[0] == 0xFF && imgData[1] == 0xD8) {
        auto* jpg = new (std::nothrow) JPEGDEC();
        if (jpg) {
            if (jpg->openRAM(imgData, bytesRead, jpegDrawToBuffer)) {
                if (jpg->decode(0, 0, 0)) {
                    decoded = true;
                }
                jpg->close();
            }
            delete jpg;
        }
    }
#endif

    // 2. Fallback to PNG decode
    if (!decoded) {
#if !AM_CAP_PNGDEC
        core::drawing::LitePngMemoryCursor cursor;
        core::drawing::LitePngStreamIo io;
        core::drawing::initLitePngMemoryStream(imgData, bytesRead, cursor, io);
        core::drawing::LitePngDecoder decoder;
        if (decoder.open(io, 128U, 128U)) {
            s_srcH = static_cast<int>(decoder.height());
            decoded = decoder.decode(&litePngArtworkRowToBuffer, nullptr);
        }
        decoder.close();
#else
        auto* png = new (std::nothrow) PNG();
        if (png) {
            s_currentPng = png;
            int rc = png->openRAM(imgData, bytesRead, pngDrawToBuffer);
            if (rc == PNG_SUCCESS) {
                png->decode(NULL, 0);
                png->close();
                decoded = true;
            }
            s_currentPng = nullptr;
            delete png;
        }
#endif
    }

    free(imgData);
    return decoded;
}

static bool fetchAndDecode(const String& downloadUrl, uint16_t* targetBuf, int targetW, int targetH, bool hasPsram, int redirectDepth = 0) {
    if (redirectDepth > 3) {
        LOGW("ArtworkService", "Exceeded max redirects (3) for %s", downloadUrl.c_str());
        return false;
    }

    const bool isHttps = downloadUrl.startsWith("https://");

    if (isHttps) {
        net::SecureHttpOptions options;
        options.requestTimeoutMs = 4000;
        options.handshakeTimeoutSec = 4;
        options.userAgent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36";
        options.followRedirects = true;

        auto response = net::SecureHttpClient::get(downloadUrl, options);
        if (!response.ok()) {
            LOGW("ArtworkService", "HTTPS GET failed with code: %d for %s", response.statusCode(), downloadUrl.c_str());
            return false;
        }

        size_t maxAlloc = 16 * 1024;
        uint8_t* imgData = hasPsram ? 
            (uint8_t*)heap_caps_malloc(maxAlloc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) :
            (uint8_t*)malloc(maxAlloc);

        if (!imgData) {
            LOGE("ArtworkService", "Failed to allocate download buffer (%u bytes)", (unsigned)maxAlloc);
            return false;
        }

        Stream& stream = response.stream();
        size_t bytesRead = 0;
        uint32_t startRead = millis();
        while (bytesRead < maxAlloc) {
            size_t avail = stream.available();
            if (avail) {
                size_t toRead = min(avail, maxAlloc - bytesRead);
                int r = stream.readBytes(reinterpret_cast<char*>(imgData + bytesRead), toRead);
                if (r > 0) bytesRead += r;
                startRead = millis();
            } else {
                if (millis() - startRead > 1500) break;
                delay(2);
            }
        }

        if (bytesRead < 10) {
            LOGW("ArtworkService", "Image download was empty or too small (%u bytes) for %s", (unsigned)bytesRead, downloadUrl.c_str());
            free(imgData);
            return false;
        }

        return decodeImageData(imgData, bytesRead, targetBuf, targetW, targetH);
    }

    // Plain HTTP fallback
    NetworkBudget::acquireHttp();

    HTTPClient http;
    http.setTimeout(4000);
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    http.setUserAgent("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36");

    WiFiClient plainClient;
    if (!http.begin(plainClient, downloadUrl)) {
        LOGW("ArtworkService", "HTTP begin failed for URL: %s", downloadUrl.c_str());
        NetworkBudget::releaseHttp();
        return false;
    }

    int httpCode = http.GET();
    if (httpCode == HTTP_CODE_MOVED_PERMANENTLY || httpCode == HTTP_CODE_FOUND ||
        httpCode == HTTP_CODE_SEE_OTHER || httpCode == HTTP_CODE_TEMPORARY_REDIRECT) {
        String newUrl = http.getLocation();
        http.end();
        plainClient.stop();
        NetworkBudget::releaseHttp();

        if (newUrl.isEmpty()) {
            LOGW("ArtworkService", "Redirect with empty Location header for %s", downloadUrl.c_str());
            return false;
        }
        LOGI("ArtworkService", "Redirect (%d) -> %s", httpCode, newUrl.c_str());
        return fetchAndDecode(newUrl, targetBuf, targetW, targetH, hasPsram, redirectDepth + 1);
    }

    if (httpCode != HTTP_CODE_OK) {
        LOGW("ArtworkService", "HTTP GET failed with code: %d for %s", httpCode, downloadUrl.c_str());
        http.end();
        plainClient.stop();
        NetworkBudget::releaseHttp();
        return false;
    }

    size_t maxAlloc = 16 * 1024;
    uint8_t* imgData = hasPsram ? 
        (uint8_t*)heap_caps_malloc(maxAlloc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) :
        (uint8_t*)malloc(maxAlloc);

    if (!imgData) {
        LOGE("ArtworkService", "Failed to allocate download buffer (%u bytes)", (unsigned)maxAlloc);
        http.end();
        plainClient.stop();
        NetworkBudget::releaseHttp();
        return false;
    }

    WiFiClient* stream = http.getStreamPtr();
    size_t bytesRead = 0;
    uint32_t startRead = millis();
    while (http.connected() && bytesRead < maxAlloc) {
        size_t avail = stream->available();
        if (avail) {
            size_t toRead = min(avail, maxAlloc - bytesRead);
            int r = stream->readBytes(reinterpret_cast<char*>(imgData + bytesRead), toRead);
            if (r > 0) bytesRead += r;
            startRead = millis();
        } else {
            if (millis() - startRead > 1500) break;
            delay(2);
        }
    }
    http.end();
    plainClient.stop();
    NetworkBudget::releaseHttp();

    return decodeImageData(imgData, bytesRead, targetBuf, targetW, targetH);
}
#endif // defined(ARDUINO)

String ArtworkService::loadArtwork(const String& url, int targetWidth, int targetHeight) {
    if (url.isEmpty() || targetWidth <= 0 || targetHeight <= 0) return "";

#if !defined(ARDUINO)
    return "";
#else
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (url == _currentUrl && !_currentArtworkId.isEmpty() &&
            targetWidth == _width.load(std::memory_order_relaxed) &&
            targetHeight == _height.load(std::memory_order_relaxed)) {
            return _currentArtworkId; // Cache hit
        }
    }

    _hasPsram = psramFound();
    if (WiFi.status() != WL_CONNECTED) return "";

    const bool usePngProxy = (AM_CAP_JPEGDEC == 0);
    String effectiveUrl = resolveArtworkDownloadUrl(url, targetWidth, targetHeight, usePngProxy);

    size_t bufSize = targetWidth * targetHeight * sizeof(uint16_t);
    uint16_t* newBitmapBuffer = nullptr;
    if (_hasPsram) {
        newBitmapBuffer = (uint16_t*)heap_caps_malloc(bufSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    } else {
        newBitmapBuffer = (uint16_t*)malloc(bufSize);
    }

    if (!newBitmapBuffer) {
        LOGE("ArtworkService", "Failed to allocate %u bytes for new artwork buffer!", (unsigned)bufSize);
        return "";
    }
    memset(newBitmapBuffer, 0, bufSize);

    LOGI("ArtworkService", "Fetching album cover: %s (direct %s, %dx%d)",
         effectiveUrl.c_str(), effectiveUrl.startsWith("https://") ? "HTTPS" : "HTTP", targetWidth, targetHeight);

    bool decoded = fetchAndDecode(effectiveUrl, newBitmapBuffer, targetWidth, targetHeight, _hasPsram);

    if (!decoded) {
        LOGW("ArtworkService", "Failed to decode image from URL: %s", effectiveUrl.c_str());
        free(newBitmapBuffer);
        return "";
    }

    // Publish new snapshot generation and retire previous buffer
    uint32_t ts = millis();
    if (ts == 0) ts = 1;
    String newId = "art_" + String(ts);
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_retiredBitmapBuffer) {
            free(_retiredBitmapBuffer);
            _retiredBitmapBuffer = nullptr;
        }
        _retiredBitmapBuffer = const_cast<uint16_t*>(_activeBitmapBuffer.load(std::memory_order_relaxed));
        _width.store(targetWidth, std::memory_order_relaxed);
        _height.store(targetHeight, std::memory_order_relaxed);
        _activeBitmapBuffer.store(newBitmapBuffer, std::memory_order_release);
        _currentUrl = url;
        _currentArtworkId = newId;
        _currentArtworkTimestamp.store(ts, std::memory_order_release);
        _generation.fetch_add(1, std::memory_order_release);
    }

    LOGI("ArtworkService", "Album artwork published successfully (ID: %s, gen: %u, %dx%d)",
         newId.c_str(), _generation.load(std::memory_order_relaxed), targetWidth, targetHeight);
    return newId;
#endif
}

ArtworkSnapshot ArtworkService::getSnapshot() const {
    ArtworkSnapshot snap;
    snap.bitmap = _activeBitmapBuffer.load(std::memory_order_acquire);
    snap.width = _width.load(std::memory_order_relaxed);
    snap.height = _height.load(std::memory_order_relaxed);
    snap.stride = snap.width;
    snap.generation = _generation.load(std::memory_order_relaxed);
    return snap;
}

const uint16_t* ArtworkService::getArtworkBitmap(const char* artworkId, int& width, int& height) {
    if (!artworkId || strlen(artworkId) <= 4 || strncmp(artworkId, "art_", 4) != 0) {
        width = 0;
        height = 0;
        return nullptr;
    }
    uint32_t reqTs = (uint32_t)strtoul(artworkId + 4, nullptr, 10);
    if (reqTs == 0 || reqTs != _currentArtworkTimestamp.load(std::memory_order_acquire)) {
        width = 0;
        height = 0;
        return nullptr;
    }
    const uint16_t* buf = _activeBitmapBuffer.load(std::memory_order_acquire);
    if (!buf) {
        width = 0;
        height = 0;
        return nullptr;
    }
    width = _width.load(std::memory_order_relaxed);
    height = _height.load(std::memory_order_relaxed);
    return buf;
}

const uint16_t* ArtworkService::getArtworkBitmap(const String& artworkId, int& width, int& height) {
    return getArtworkBitmap(artworkId.c_str(), width, height);
}

#endif // AM_CAP_PSRAM_FEATURES || AM_CAP_AUDIO_SUBSYSTEM
