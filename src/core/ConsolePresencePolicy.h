#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace core {

/**
 * Pure, zero-allocation state machine for opt-in 60 s TCP console presence auto-sync.
 *
 * When `autoSyncConsolePower` is enabled and `consoleHost` is configured:
 * - Probes the console's TCP port 22 (SSH) or 80 (HTTP) once every 60 s from a background Core 0 task
 *   (initial probe 3 s after boot/activation so an already-powered cabinet syncs promptly).
 * - When the console transitions from online to unreachable, schedules 1 fast confirmation retry
 *   3 s later to avoid false fallback on a transient Wi-Fi hiccup; on the 2nd consecutive miss,
 *   releases FrontendSync cleanly so the DMD resumes idle Clock/Rotation automatically.
 * - When `autoSyncConsolePower` is false (default), zero probes run and `mqtt.enabled` behaves
 *   identically to manual mode.
 */
struct ConsolePresencePolicy {
    static constexpr uint32_t INITIAL_PROBE_DELAY_MS = 3000U;
    static constexpr uint32_t PROBE_INTERVAL_MS = 60000U;
    static constexpr uint32_t CONFIRM_OFFLINE_RETRY_MS = 3000U;
    static constexpr uint16_t TCP_PROBE_TIMEOUT_MS = 900U;
    static constexpr uint16_t PRIMARY_PROBE_PORT = 22U;
    static constexpr uint16_t FALLBACK_PROBE_PORT = 80U;

    bool consoleOnline = false;
    bool initialized = false;
    uint8_t consecutiveMisses = 0;
    uint32_t lastEventMs = 0;
    uint32_t nextDelayMs = INITIAL_PROBE_DELAY_MS;

    static bool isValidHostString(const char* raw) {
        if (!raw || raw[0] == '\0') {
            return false;
        }
        size_t len = 0;
        for (const char* p = raw; *p != '\0'; ++p) {
            char c = *p;
            bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
            if (!ok) {
                return false;
            }
            if (++len > 63U) {
                return false;
            }
        }
        return len > 0U;
    }

    static bool isGatingActive(bool mqttEnabled, bool autoPowerEnabled, const char* consoleHost = nullptr) {
        if (!mqttEnabled || !autoPowerEnabled) {
            return false;
        }
        if (consoleHost != nullptr && consoleHost[0] != '\0' && !isValidHostString(consoleHost)) {
            return false;
        }
        return true;
    }

    static bool resolveEffectiveSyncEnabled(
        bool mqttEnabled,
        bool autoPowerEnabled,
        const char* consoleHost,
        bool consoleOnlineState
    ) {
        if (!mqttEnabled) {
            return false;
        }
        if (!isGatingActive(mqttEnabled, autoPowerEnabled, consoleHost)) {
            return true;
        }
        return consoleOnlineState;
    }

    /// True if `sockErr` from `getsockopt(SO_ERROR)` / `connect()` proves a live TCP/IP stack answered (`SYN-ACK` or `RST`).
    static bool isTcpConnectErrAlive(int sockErr) {
        return sockErr == 0 || sockErr == 111; // 111 == LwIP/Linux ECONNREFUSED (active TCP RST from powered-on host)
    }

    /// Extract bare mDNS host label for single-label (`recalbox`) or `.local` (`recalbox.local`) LAN names.
    static bool extractMdnsBaseName(const char* rawHost, char* outBase, size_t outCap) {
        if (!rawHost || !outBase || outCap < 2U || !isValidHostString(rawHost)) {
            return false;
        }
        size_t len = strlen(rawHost);
        bool allDigitsOrDots = true;
        const char* firstDot = nullptr;
        for (size_t i = 0; i < len; ++i) {
            char c = rawHost[i];
            if (!((c >= '0' && c <= '9') || c == '.')) {
                allDigitsOrDots = false;
            }
            if (c == '.' && !firstDot) {
                firstDot = rawHost + i;
            }
        }
        if (allDigitsOrDots) {
            return false; // IPv4 literal
        }
        size_t copyLen = 0U;
        if (!firstDot) {
            copyLen = len; // Bare LAN hostname (`recalbox`, `batocera`, `retropie`)
        } else if (len > 6U) {
            const char* tail = rawHost + (len - 6U);
            const bool isLocalSuffix =
                tail[0] == '.' &&
                (tail[1] == 'l' || tail[1] == 'L') &&
                (tail[2] == 'o' || tail[2] == 'O') &&
                (tail[3] == 'c' || tail[3] == 'C') &&
                (tail[4] == 'a' || tail[4] == 'A') &&
                (tail[5] == 'l' || tail[5] == 'L') &&
                firstDot == tail;
            if (!isLocalSuffix) {
                return false;
            }
            copyLen = len - 6U;
        } else {
            return false;
        }
        if (copyLen == 0U || copyLen >= outCap) {
            return false;
        }
        memcpy(outBase, rawHost, copyLen);
        outBase[copyLen] = '\0';
        return true;
    }

    void reset(uint32_t nowMs) {
        consoleOnline = false;
        initialized = true;
        consecutiveMisses = 0;
        lastEventMs = nowMs;
        nextDelayMs = INITIAL_PROBE_DELAY_MS;
    }

    bool shouldProbeNow(uint32_t nowMs) {
        if (!initialized) {
            initialized = true;
            lastEventMs = nowMs;
            nextDelayMs = INITIAL_PROBE_DELAY_MS;
            return false;
        }
        return static_cast<uint32_t>(nowMs - lastEventMs) >= nextDelayMs;
    }

    /// Record a completed probe result. Returns true if `consoleOnline` changed state.
    bool recordProbeResult(bool reachable, uint32_t nowMs) {
        initialized = true;
        lastEventMs = nowMs;
        if (reachable) {
            consecutiveMisses = 0;
            nextDelayMs = PROBE_INTERVAL_MS;
            if (!consoleOnline) {
                consoleOnline = true;
                return true;
            }
            return false;
        }

        if (consoleOnline && consecutiveMisses == 0U) {
            consecutiveMisses = 1U;
            nextDelayMs = CONFIRM_OFFLINE_RETRY_MS;
            return false;
        }

        consecutiveMisses = 0;
        nextDelayMs = PROBE_INTERVAL_MS;
        if (consoleOnline) {
            consoleOnline = false;
            return true;
        }
        return false;
    }
};

} // namespace core
