#pragma once

#include <Arduino.h>
#include <atomic>
#ifdef ESP32
#include <esp_heap_caps.h>
#endif

/**
 * @file NetworkBudget.h
 * @brief Internal DRAM admission control for TLS sessions.
 *
 * Provides admission thresholds and telemetry for TLS sessions and HTTP transactions.
 * mbedTLS on this board uses the stock ESP-IDF/Arduino allocator (100% internal DRAM,
 * never PSRAM -- see HardwareHAL::begin() for why: any mbedTLS PSRAM traffic contends
 * with the PSRAM-resident HUB75 framebuffer's GDMA engine and corrupts the display).
 * Because mbedTLS's ~32KB combined TLS record buffers and lwIP's PCBs/socket tables/
 * AsyncTCP buffers all compete for the same limited internal DRAM, every TLS handshake
 * must be admission-gated and serialized (see ScopedTlsHandshakeLock below).
 *
 * Safety boundaries:
 * - Hard safety limit: freeInternal >= 30 KB, largestInternalBlock >= 16896 bytes.
 * - Healthy target under nominal streaming: freeInternal >= 50 KB.
 */
namespace NetworkBudget {

/// Admission heuristic watermark for internal DRAM (needs dual ~16.9 KB record buffers + ~8 KB context/BIGNUM + ~14 KB Core 0 margin).
/// NOTE: This is an admission control watermark, not an allocation guarantee.
static constexpr uint32_t TLS_MIN_FREE_INTERNAL = 45u * 1024u; // 46,080 bytes

/// Contiguous allocation watermark to satisfy a single 16 KB mbedTLS record buffer (16384 + headers/MAC).
static constexpr uint32_t TLS_MIN_LARGEST_BLOCK = 16717u;

/// Contiguous watermark for a full TLS session.
/// Calibrated for ESP32 with dual SRAM banks where dual 16.7 KB record buffers span pools.
static constexpr uint32_t TLS_MIN_COMBINED_BLOCK = 28672u; // 28 KB

/// Healthy operation target for internal DRAM with active stream.
static constexpr uint32_t HEALTHY_FREE_INTERNAL_TARGET = 50u * 1024u; // 51,200 bytes

/// Minimum free internal DMA-capable memory to satisfy hardware SHA and SDMMC bounce buffers.
static constexpr uint32_t TLS_MIN_FREE_DMA = 16384u; // 16 KB
static constexpr uint32_t TLS_MIN_LARGEST_DMA_BLOCK = 4096u; // 4 KB for esp-sha buffer

/**
 * @brief Primary mutually-exclusive DMD network/UI activity on memory-constrained boards (`esp32dev`).
 *
 * Enforces single-activity discipline on non-PSRAM hardware:
 * - `Idle`      : Pure Core 1 rendering (e.g. Card scroll / procedural fallback) — 0 active stream/MQTT sockets.
 * - `Mqtt`      : Scoped MQTT broker transaction (config / retained card claim / events).
 * - `Stream`    : Active raw TCP `DMDS` `.rgb565.stream` playback — 0 MQTT sockets open.
 * - `WebUiSync` : Priority WebUI SPA load window (`DisplaySourceId::WEBUI_SYNC`) — engines evicted, 0 background probes.
 * Punctuated HTTP API requests remain lightweight and non-blocking across all states once the SPA is loaded.
 */
enum class DmdNetActivity : uint8_t {
    Idle = 0,
    Mqtt = 1,
    Stream = 2,
    WebUiSync = 3
};

inline std::atomic<uint8_t>& dmdNetActivityStorage() {
    static std::atomic<uint8_t> s_activity{static_cast<uint8_t>(DmdNetActivity::Idle)};
    return s_activity;
}

inline DmdNetActivity getDmdNetActivity() {
    return static_cast<DmdNetActivity>(dmdNetActivityStorage().load(std::memory_order_acquire));
}

inline void setDmdNetActivity(DmdNetActivity act) {
    if (act == DmdNetActivity::WebUiSync) {
        dmdNetActivityStorage().store(static_cast<uint8_t>(act), std::memory_order_release);
        return;
    }
    // Never overwrite an active `WebUiSync` preemption window with lower-priority worker state
    uint8_t cur = dmdNetActivityStorage().load(std::memory_order_acquire);
    while (cur != static_cast<uint8_t>(DmdNetActivity::WebUiSync)) {
        if (dmdNetActivityStorage().compare_exchange_weak(
                cur,
                static_cast<uint8_t>(act),
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            break;
        }
    }
}

inline void clearDmdNetActivityIf(DmdNetActivity expected) {
    uint8_t exp = static_cast<uint8_t>(expected);
    dmdNetActivityStorage().compare_exchange_strong(
        exp,
        static_cast<uint8_t>(DmdNetActivity::Idle),
        std::memory_order_acq_rel,
        std::memory_order_acquire
    );
}

/**
 * @class ScopedDmdNetActivity
 * @brief Zero-heap RAII guard marking an active `Mqtt` or `Stream` turn and restoring `Idle` on exit.
 */
class ScopedDmdNetActivity {
public:
    explicit ScopedDmdNetActivity(DmdNetActivity act) : m_act(act) {
        setDmdNetActivity(m_act);
    }
    ~ScopedDmdNetActivity() {
        clearDmdNetActivityIf(m_act);
    }
    ScopedDmdNetActivity(const ScopedDmdNetActivity&) = delete;
    ScopedDmdNetActivity& operator=(const ScopedDmdNetActivity&) = delete;

private:
    DmdNetActivity m_act;
};

inline std::atomic<bool>& otaUpdateActiveStorage() {
    static std::atomic<bool> s_otaActive{false};
    return s_otaActive;
}

inline void setOtaUpdateActive(bool active) {
    otaUpdateActiveStorage().store(active, std::memory_order_release);
}

inline bool isOtaUpdateActive() {
    return otaUpdateActiveStorage().load(std::memory_order_acquire);
}

#ifdef ESP32
/**
 * @brief Returns the total free internal DRAM in bytes.
 */
inline uint32_t freeInternal() {
    return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
}

/**
 * @brief Returns the largest contiguous free internal DRAM block in bytes.
 */
inline uint32_t largestInternalBlock() {
    return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
}

/**
 * @brief Evaluates whether internal DRAM can accommodate both mbedTLS record buffers (in + out)
 *        plus required BIGNUM working limbs for RSA certificate verification.
 *
 * On ESP32, internal SRAM is split across dual physical banks (SRAM1 + SRAM2).
 * Dual 16,717 B record buffers require >= 33,434 B contiguous if allocated in a single block.
 * If largestBlock >= 35 KB and freeInternal >= 45 KB, the single block easily accommodates both buffers.
 * If largestBlock is below 35 KB, probes whether two simultaneous record buffers can allocate across pools.
 */
/**
 * @brief Tracks high-bandwidth HTTP bulk transfers on Core 0 (e.g. initial WebUI SPA or large catalog streaming)
 * to prevent concurrent TLS bursts and memory contention on non-PSRAM hardware (Invariant 8).
 */
inline std::atomic<uint32_t>& getBulkTransferUntilMs() {
    static std::atomic<uint32_t> s_untilMs{0};
    return s_untilMs;
}

inline void markBulkTransferActive(uint32_t durationMs = 3000) {
    uint32_t newUntil = millis() + durationMs;
    uint32_t current = getBulkTransferUntilMs().load(std::memory_order_relaxed);
    if (newUntil > current) {
        getBulkTransferUntilMs().store(newUntil, std::memory_order_release);
    }
}

inline void clearBulkTransfer() {
    getBulkTransferUntilMs().store(0, std::memory_order_release);
}

inline bool isBulkTransferActive() {
    uint32_t until = getBulkTransferUntilMs().load(std::memory_order_acquire);
    return (until > 0 && millis() < until);
}

inline bool hasTlsRecordBufferHeadroom() {
    if (isBulkTransferActive()) {
        return false;
    }
    const uint32_t largest = largestInternalBlock();
    if (largest < TLS_MIN_LARGEST_BLOCK) {
        return false;
    }
    if (largest >= TLS_MIN_COMBINED_BLOCK && freeInternal() >= TLS_MIN_FREE_INTERNAL) {
        return true;
    }
    void* b1 = heap_caps_malloc(TLS_MIN_LARGEST_BLOCK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!b1) return false;
    void* b2 = heap_caps_malloc(8192, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    heap_caps_free(b1);
    if (!b2) return false;
    heap_caps_free(b2);
    return true;
}

/**
 * @brief Returns the total free internal DMA-capable memory in bytes.
 */
inline uint32_t freeDmaInternal() {
    return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
}

/**
 * @brief Returns the largest contiguous free internal DMA-capable block in bytes.
 */
inline uint32_t largestDmaInternalBlock() {
    return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
}

/**
 * @brief Thread-safe telemetry counter tracking rejected TLS attempts.
 */
inline std::atomic<uint32_t>& getTlsDeniedCount() {
    static std::atomic<uint32_t> count{0};
    return count;
}

/**
 * @brief Tells whether a TLS handshake may reasonably be attempted right now.
 *
 * Checks total free internal DRAM, dual-buffer contiguous capacity (mbedTLS in/out buffers),
 * and DMA-capable heap for hardware SHA acceleration (esp-sha buffer allocation).
 *
 * @return true when there is enough internal DRAM and DMA headroom for a TLS session.
 */
inline bool canStartTlsSession() {
    if (isBulkTransferActive()) {
        getTlsDeniedCount().fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const uint32_t free = freeInternal();
    const uint32_t largest = largestInternalBlock();
    const uint32_t freeDma = freeDmaInternal();
    const uint32_t largestDma = largestDmaInternalBlock();
    const bool hasBuffers = hasTlsRecordBufferHeadroom();
    const bool admitted = (free >= TLS_MIN_FREE_INTERNAL && hasBuffers &&
                           largest >= TLS_MIN_COMBINED_BLOCK &&
                           freeDma >= TLS_MIN_FREE_DMA && largestDma >= TLS_MIN_LARGEST_DMA_BLOCK);
    if (!admitted) {
        getTlsDeniedCount().fetch_add(1, std::memory_order_relaxed);
        static std::atomic<uint32_t> lastDenialLogMs{0};
        uint32_t now = millis();
        uint32_t last = lastDenialLogMs.load(std::memory_order_relaxed);
        if (now - last > 10000 && lastDenialLogMs.compare_exchange_strong(last, now)) {
            log_w("TLS admission denied: free=%u (req %u), largest=%u (req %u), freeDma=%u (req %u), largestDma=%u (req %u), buffers=%s, total denied=%u",
                  free, TLS_MIN_FREE_INTERNAL, largest, TLS_MIN_COMBINED_BLOCK,
                  freeDma, TLS_MIN_FREE_DMA, largestDma, TLS_MIN_LARGEST_DMA_BLOCK,
                  hasBuffers ? "OK" : "INSUFFICIENT",
                  getTlsDeniedCount().load(std::memory_order_relaxed));
        }
    }
    return admitted;
}

inline uint32_t freePsram() {
    return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

inline SemaphoreHandle_t getTlsHandshakeMutex() {
    static SemaphoreHandle_t s_handshakeMutex = xSemaphoreCreateMutex();
    return s_handshakeMutex;
}

/**
 * @class ScopedTlsHandshakeLock
 * @brief Scoped lock for heavy TLS handshakes on Core 0.
 *
 * Invariant: Must only be held during the initial TLS handshake (connect()),
 * NEVER across the entire HTTP response transfer, to prevent starving other network tasks.
 *
 * Atomicity: the internal-DRAM admission check (canStartTlsSession()) is re-validated
 * HERE, while holding the handshake mutex, immediately before reporting success to the
 * caller. A separate "check budget, then separately try to acquire this lock" sequence
 * at the call site is NOT sufficient on its own: if the mutex is contended, an arbitrary
 * amount of time can pass waiting for it (up to the timeout), during which another task's
 * concurrent TLS handshake -- or any other internal-DRAM allocation (SD reads, JSON
 * parsing, sockets) -- can invalidate that earlier check by the time this task actually
 * gets the mutex. Re-checking here, atomically with acquiring the lock, closes that
 * TOCTOU window with respect to every other TLS handshake in the system (the dominant,
 * ~32KB-at-a-time source of internal DRAM pressure): nothing else can begin a TLS
 * handshake between "admission confirmed" and the reservation (this lock) being held.
 * Callers may still perform their own cheap canStartTlsSession() pre-check before even
 * attempting to construct this lock, purely as an optimization to avoid blocking on an
 * already-known-insufficient budget -- but that pre-check is never authoritative; only
 * this constructor's post-lock re-check is.
 */
class ScopedTlsHandshakeLock {
public:
    explicit ScopedTlsHandshakeLock(TickType_t timeout = pdMS_TO_TICKS(5000))
        : _locked(false), _deniedByBudget(false) {
        SemaphoreHandle_t m = getTlsHandshakeMutex();
        if (m && xSemaphoreTake(m, timeout) == pdTRUE) {
            // Authoritative admission check, performed atomically under the mutex: no other
            // TLS handshake can be in flight or start while we hold this lock, so this is the
            // freshest possible view of internal DRAM immediately before the caller connects.
            if (canStartTlsSession()) {
                _locked = true;
            } else {
                _deniedByBudget = true;
                xSemaphoreGive(m);
            }
        }
    }

    ~ScopedTlsHandshakeLock() {
        unlock();
    }

    void unlock() {
        if (_locked) {
            SemaphoreHandle_t m = getTlsHandshakeMutex();
            if (m) xSemaphoreGive(m);
            _locked = false;
        }
    }

    bool isLocked() const { return _locked; }
    explicit operator bool() const { return _locked; }
    bool isDeniedByBudget() const { return _deniedByBudget; }
    bool isContended() const { return !_locked && !_deniedByBudget; }

    ScopedTlsHandshakeLock(const ScopedTlsHandshakeLock&) = delete;
    ScopedTlsHandshakeLock& operator=(const ScopedTlsHandshakeLock&) = delete;

private:
    bool _locked;
    bool _deniedByBudget;
};

#else // !ESP32 (Native host / mock)

inline uint32_t freeInternal() { return 160000; }
inline uint32_t largestInternalBlock() { return 80000; }
inline bool hasTlsRecordBufferHeadroom() { return true; }
inline uint32_t freeDmaInternal() { return 60000; }
inline uint32_t largestDmaInternalBlock() { return 40000; }
inline std::atomic<uint32_t>& getTlsDeniedCount() {
    static std::atomic<uint32_t> count{0};
    return count;
}
inline bool canStartTlsSession() { return true; }
inline uint32_t freePsram() { return 0; }

class ScopedTlsHandshakeLock {
public:
    explicit ScopedTlsHandshakeLock(uint32_t timeout = 5000) : _locked(true), _deniedByBudget(false) { (void)timeout; }
    ~ScopedTlsHandshakeLock() = default;
    void unlock() { _locked = false; }
    bool isLocked() const { return _locked; }
    explicit operator bool() const { return _locked; }
    bool isDeniedByBudget() const { return _deniedByBudget; }
    bool isContended() const { return false; }
private:
    bool _locked;
    bool _deniedByBudget;
};

#endif

/**
 * @brief Architectural gate for plain HTTP connections.
 * Plain HTTP does not allocate mbedTLS context, consuming only ~1.5 KB DRAM.
 */
inline bool acquireHttp() {
    return true;
}

/**
 * @brief Releases plain HTTP connection reservation.
 */
inline void releaseHttp() {
}

} // namespace NetworkBudget
