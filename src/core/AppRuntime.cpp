#include "AppRuntime.h"
#include <FS.h>
#include <SPI.h>
#include "SDUtils.h"
#include "../include/HardwareProfile.h"
#include <WiFi.h>
#include <ESPmDNS.h>
#include <esp_task_wdt.h>
#include <nvs_flash.h>
#include "Logger.h"
#include "MemTrace.h"
#include "RenderStats.h"
#include "SdSpace.h"
#include "CpuLoad.h"
#include <time.h>
#include <lwip/dns.h>
#if defined(ESP32)
#include <esp_idf_version.h>
#include <esp_log.h>
#include <lwip/sockets.h>
#include <fcntl.h>
#include <errno.h>
#endif
#if defined(USE_RTC) && USE_RTC
#include "RTCUtils.h"
#include "esp_sntp.h"

static void time_sync_notification_cb(struct timeval *tv) {
    struct tm timeinfo;
    gmtime_r(&tv->tv_sec, &timeinfo);
    writeRTC(timeinfo);
    Serial.println("RTC updated with UTC time from NTP");
}
#endif

#include "../include/core/EngineRegistry.h"
#include "../engines/EngineRegistrar.h"
#include "../engines/GifEngine.h"
#include "ConfigSanitizer.h"
#include "../hal/HardwareHAL.h"
#include "../hal/GyroHAL.h"
#include "AudioHub.h"
#include "Core0Lifecycle.h"
#include <esp_ota_ops.h>
#include "BuildInfo.h"
#include "../hal/BoardProfile.h"
#include "drawing/DisplaySurfaceFactory.h"
#include "drawing/PipelineSelectionPolicy.h"

ConfigLoader config;
SemaphoreHandle_t sdMutex = nullptr;
TaskHandle_t s_sdOwnerTask = nullptr;
uint32_t s_sdRecursionCount = 0;
std::mutex configMutex;
#if !USE_SD_MMC
SdFs sd;
#endif
MatrixEngine matrixEngine;
OverlayManager overlayManager;
RotationManager* rotationManager = nullptr;
VisualizerEngine* visualizerEngine = nullptr;
GifEngine* gifEngine = nullptr;
AppRuntime app;

static void onPreSyncEvictRotation(void* ctx) {
    (void)ctx;
    if (rotationManager && rotationManager->getActiveEngineCount() > 0) {
        rotationManager->evictAllActiveEnginesForMemory();
    }
}

ConfigLoader& AppRuntime::getConfig() {
    return config;
}

void AppRuntime::requestWebUiSyncWindow(uint32_t durationMs) {
    if (hardwareHAL.capabilities().hasPsram || !canEngageWebUiSync()) {
        return;
    }
    const uint32_t nowMs = millis();
    const uint32_t effectiveMs = WebUiSyncEngine::acquireOrExtendWindowMs(nowMs, durationMs);
    if (effectiveMs == 0U) {
        return;
    }
    DisplayRequest req(
        DisplaySourceId::WEBUI_SYNC,
        DisplayPriority::WEBUI_SYNC,
        RequestLifecycle::TIMED,
        /*pre=*/false,
        0,
        EngineHandle("webui_sync", "webui_sync_main"),
        effectiveMs,
        nowMs,
        /*allowOv=*/false,
        /*clear=*/true,
        /*realtime=*/false
    );
    m_displayArbiter.submitRequest(req, /*restartTimer=*/true);
}

void AppRuntime::releaseWebUiSyncWindow() {
    if (hardwareHAL.capabilities().hasPsram) {
        return;
    }
    WebUiSyncEngine::resetState();
    m_displayArbiter.cancelRequest(DisplaySourceId::WEBUI_SYNC);
}

void AppRuntime::requestSignGithubSync(void (*workerFn)(void*)) {
    if (!workerFn || m_signSyncWorkerActive.load(std::memory_order_acquire)) {
        return;
    }
    m_signSyncWorkerFn = workerFn;
    m_signSyncStartPending.store(true, std::memory_order_release);
}

void AppRuntime::notifySignGithubSyncDone() {
    m_signSyncWorkerActive.store(false, std::memory_order_release);
}

void AppRuntime::releaseDmaPanelOnCore1() {
    if (m_drawingSurface) {
        m_drawingSurface->setPresentationBackend(nullptr);
        if (!m_drawingSurface->hasCanvas()) {
            static_cast<DirectDmaSurface*>(m_drawingSurface.get())->bindDisplay(nullptr, &matrixEngine);
        }
    }
    if (m_appCtx) {
        m_appCtx->setMatrix(nullptr);
    }
    matrixEngine.releasePanel();
}

void AppRuntime::restoreDmaPanelOnCore1(uint8_t depth) {
    (void)matrixEngine.reconfigurePresentationPipeline(depth);
    if (m_appCtx) {
        m_appCtx->setMatrix(matrixEngine.getDisplay());
    }
    if (m_drawingSurface) {
        m_drawingSurface->setPresentationBackend(matrixEngine.getPresentationBackend());
        if (!m_drawingSurface->hasCanvas()) {
            static_cast<DirectDmaSurface*>(m_drawingSurface.get())->bindDisplay(matrixEngine.getDisplay(), &matrixEngine);
        }
    }
    displayOrientationManager.begin(matrixEngine.getDisplay());
    displayOrientationManager.setSurface(m_drawingSurface.get());
}

String getPosixTimezone(String tz) {
    if (tz == "Europe/Paris" || tz == "Europe/Berlin" || tz == "Europe/Madrid" || tz == "Europe/Rome" || tz == "Europe/Brussels" || tz == "Europe/Amsterdam" || tz == "Europe/Vienna" || tz == "Europe/Zurich" || tz == "Europe/Warsaw" || tz == "Europe/Prague" || tz == "Europe/Stockholm" || tz == "Europe/Oslo" || tz == "Europe/Copenhagen") return "CET-1CEST,M3.5.0,M10.5.0/3";
    if (tz == "Europe/London" || tz == "Europe/Lisbon" || tz == "Atlantic/Canary") return "GMT0BST,M3.5.0/1,M10.5.0";
    if (tz == "Europe/Dublin") return "GMT0IST,M3.5.0/1,M10.5.0";
    if (tz == "Europe/Athens" || tz == "Europe/Helsinki" || tz == "Europe/Bucharest" || tz == "Europe/Kyiv" || tz == "Europe/Sofia" || tz == "Europe/Tallinn" || tz == "Europe/Riga" || tz == "Europe/Vilnius") return "EET-2EEST,M3.5.0/3,M10.5.0/4";
    if (tz == "Europe/Moscow") return "MSK-3";
    if (tz == "Europe/Istanbul") return "TRT-3";
    if (tz == "Atlantic/Reykjavik") return "GMT0";
    if (tz == "Atlantic/Azores") return "AZOT1AZOST,M3.5.0/0,M10.5.0/1";
    if (tz == "America/New_York" || tz == "America/Montreal" || tz == "America/Toronto" || tz == "America/Detroit" || tz == "America/Indiana/Indianapolis") return "EST5EDT,M3.2.0,M11.1.0";
    if (tz == "America/Chicago" || tz == "America/Winnipeg") return "CST6CDT,M3.2.0,M11.1.0";
    if (tz == "America/Mexico_City") return "CST6";
    if (tz == "America/Phoenix") return "MST7";
    if (tz == "America/Denver" || tz == "America/Boise" || tz == "America/Edmonton") return "MST7MDT,M3.2.0,M11.1.0";
    if (tz == "America/Los_Angeles" || tz == "America/Vancouver" || tz == "America/Tijuana") return "PST8PDT,M3.2.0,M11.1.0";
    if (tz == "America/Anchorage") return "AKST9AKDT,M3.2.0,M11.1.0";
    if (tz == "America/Halifax") return "AST4ADT,M3.2.0,M11.1.0";
    if (tz == "America/St_Johns") return "NST3:30NDT,M3.2.0,M11.1.0";
    if (tz == "Pacific/Honolulu") return "HST10";
    if (tz == "America/Sao_Paulo") return "BRT3";
    if (tz == "America/Buenos_Aires") return "ART3";
    if (tz == "America/Bogota") return "COT5";
    if (tz == "America/Lima") return "PET5";
    if (tz == "America/Santiago") return "CLT4CLST,M9.1.6/24,M4.1.6/24";
    if (tz == "Africa/Cairo") return "EET-2EEST,M4.5.5/0,M10.5.5/24";
    if (tz == "Africa/Johannesburg") return "SAST-2";
    if (tz == "Africa/Casablanca") return "WEST-1";
    if (tz == "Africa/Nairobi") return "EAT-3";
    if (tz == "Africa/Lagos") return "WAT-1";
    if (tz == "Asia/Jerusalem") return "IST-2IDT,M3.4.4/26,M10.5.0";
    if (tz == "Asia/Riyadh") return "AST-3";
    if (tz == "Asia/Dubai") return "GST-4";
    if (tz == "Asia/Tehran") return "IRST-3:30";
    if (tz == "Asia/Karachi") return "PKT-5";
    if (tz == "Asia/Kolkata") return "IST-5:30";
    if (tz == "Asia/Dhaka") return "BST-6";
    if (tz == "Asia/Bangkok" || tz == "Asia/Jakarta") return "ICT-7";
    if (tz == "Asia/Singapore" || tz == "Asia/Hong_Kong" || tz == "Asia/Shanghai" || tz == "Asia/Taipei" || tz == "Asia/Manila") return "CST-8";
    if (tz == "Asia/Tokyo") return "JST-9";
    if (tz == "Asia/Seoul") return "KST-9";
    if (tz == "Australia/Sydney" || tz == "Australia/Melbourne") return "AEST-10AEDT,M10.1.0,M4.1.0/3";
    if (tz == "Australia/Brisbane") return "AEST-10";
    if (tz == "Australia/Adelaide") return "ACST-9:30ACDT,M10.1.0,M4.1.0/3";
    if (tz == "Australia/Perth") return "AWST-8";
    if (tz == "Pacific/Guam") return "ChST-10";
    if (tz == "Pacific/Auckland") return "NZST-12NZDT,M9.5.0,M4.1.0/3";
    if (tz == "Pacific/Fiji") return "FJT-12";
    if (tz == "UTC" || tz == "GMT") return "UTC0";
    return tz;
}

AppRuntime::AppRuntime() {}

AppRuntime::~AppRuntime() {
    delete rotationManager;
    delete m_appCtx;
    delete static_cast<IEngine*>(visualizerEngine);
    delete m_messageEngine;
    delete m_marqueeEngine;
    delete gifEngine;
    delete m_webServer;
    delete m_frontendListener;
    delete m_inGameShowcaseEngine;
    delete m_syncCelebrationEngine;
    delete m_webUiSyncEngine;
    delete m_signPreemptEngine;
    if (m_preallocatedCanvasBuffer) {
        free(m_preallocatedCanvasBuffer);
        m_preallocatedCanvasBuffer = nullptr;
    }
}

void AppRuntime::initialize() {
    BoardProfile::current().applyPowerQuirks();
    MemTrace::arm();
    Serial.begin(115200);
    delay(1000);
    
    // Explicitly enforce maximum CPU frequency (240MHz on ESP32 / ESP32-S3) to prevent
    // clock throttling after software resets (e.g. esp_restart() after OTA)
    setCpuFrequencyMhz(240);
    LOGI("System", "CPU Frequency: %u MHz | APB Frequency: %u MHz",
         (unsigned)getCpuFrequencyMhz(), (unsigned)(getApbFrequency() / 1000000));

    // 1. Initialize HAL first so auto-detection can be used by Registrar
    hardwareHAL.begin();
    EngineRegistrar::registerAll();
    MemTrace::mark("after HAL + registry");
    
    randomSeed(esp_random());

    const esp_partition_t* runningPartition = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state;
    if (runningPartition && esp_ota_get_state_partition(runningPartition, &ota_state) == ESP_OK) {
        if (ota_state == ESP_OTA_IMG_NEW || ota_state == ESP_OTA_IMG_PENDING_VERIFY) {
            esp_ota_mark_app_valid_cancel_rollback();
            LOGI("OTA", "New OTA partition marked valid, rollback cancelled.");
        }
    }
    LOGI("System", "Starting ArcadeMatrix v%s (commit %s) from partition '%s' (0x%08x)",
         FIRMWARE_VERSION, BUILD_GIT_COMMIT,
         runningPartition ? runningPartition->label : "app0",
         runningPartition ? (unsigned)runningPartition->address : 0);

    // Hardware watchdog: 30s timeout initialized early to prevent TG1WDT reset during boot
    constexpr uint32_t WDT_TIMEOUT_S = 30;
#if defined(ESP_IDF_VERSION) && (ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0))
    esp_task_wdt_config_t wdtCfg = {};
    wdtCfg.timeout_ms = WDT_TIMEOUT_S * 1000U;
    wdtCfg.idle_core_mask = (1U << portNUM_PROCESSORS) - 1U;
    wdtCfg.trigger_panic = true;
    if (esp_task_wdt_reconfigure(&wdtCfg) != ESP_OK) {
        esp_task_wdt_init(&wdtCfg);
    }
#else
    esp_task_wdt_init(WDT_TIMEOUT_S, true);
#endif
    esp_task_wdt_add(NULL);

#if defined(USE_RTC) && USE_RTC
    // The I2C bus is already up: hardwareHAL.begin() owns Wire.begin() plus the tuned clock and
    // timeout. Re-initializing it here would silently reset those settings.
    if (initRTC()) {
        struct tm timeinfo;
        if (readRTC(timeinfo)) {
            struct timeval tv;
            char* oldTZ = getenv("TZ");
            setenv("TZ", "", 1);
            tzset();
            tv.tv_sec = mktime(&timeinfo);
            if (oldTZ) setenv("TZ", oldTZ, 1);
            else unsetenv("TZ");
            tzset();
            tv.tv_usec = 0;
            settimeofday(&tv, NULL);
            Serial.println("System time set from Hardware RTC (UTC)");
        } else {
            Serial.println("Failed to read Hardware RTC");
        }
    } else {
        Serial.println("Failed to init Hardware RTC");
    }
    sntp_set_time_sync_notification_cb(time_sync_notification_cb);
#endif

    sdMutex = xSemaphoreCreateMutex();

    if (hardwareHAL.capabilities().hasPsram) {
        LOGI("System", "PSRAM Detected: Total Hardware = %u MB (%u bytes), Currently Free = %u bytes",
             hardwareHAL.capabilities().psramBytes / (1024 * 1024), hardwareHAL.capabilities().psramBytes, ESP.getFreePsram());
    } else {
        LOGI("System", "No PSRAM detected on hardware.");
    }

    // =========================================================================
    // STEP 1: MOUNT MICRO SD STORAGE
    // =========================================================================
    if (!BoardProfile::current().beginStorage()) {
        LOGW("SD", "Storage unavailable at boot. Starting in Safe Mode (Flash defaults).");
    } else {
        SdSpace::start();
    }
    CpuLoad::start();
    MemTrace::mark("after SD mount");

    // =========================================================================
    // STEP 2: LOAD & SANITIZE CONFIGURATION
    // =========================================================================
    uint32_t preConfigFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (!config.loadFromSD("/config.json")) {
        LOGW("Config", "/config.json not found or failed to parse. Using defaults.");
        ConfigSanitizer::sanitize(config, true);
        config.publishSnapshot();
    } else {
        LOGI("Config", "Configuration loaded from /config.json.");
    }
    uint32_t postConfigFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    uint32_t postConfigLargest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    uint32_t postConfigLargestDma = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    LOGI("Config", "ConfigLoader DRAM telemetry: freeInternal=%u (delta=%d), largestInternal=%u, largestDma=%u",
         postConfigFree, (int)(postConfigFree - preConfigFree), postConfigLargest, postConfigLargestDma);
    MemTrace::mark("after config load");

    // Pre-validate matrix geometry against board profile limits BEFORE allocating the SRAM1 canvas
    // so an invalid/corrupted geometry (e.g. 256x64 on ESP32_STD) never starves heap or bootloops.
    {
        const DisplayCapabilities& dispCaps = BoardProfile::current().display();
        uint32_t cfgChain = (config.matrix.chainLength > 0) ? static_cast<uint32_t>(config.matrix.chainLength) : 1U;
        uint32_t reqTotalW = static_cast<uint32_t>(config.matrix.width > 0 ? config.matrix.width : 0) * cfgChain;
        uint32_t reqTotalH = static_cast<uint32_t>(config.matrix.height > 0 ? config.matrix.height : 0);
        if (reqTotalW == 0 || reqTotalH == 0 || reqTotalW > dispCaps.maxWidth || reqTotalH > dispCaps.maxHeight) {
            m_matrixRecovery.safeModeActive = true;
            m_matrixRecovery.rejectedWidth = config.matrix.width;
            m_matrixRecovery.rejectedHeight = config.matrix.height;
            m_matrixRecovery.rejectedChain = config.matrix.chainLength;
            m_matrixRecovery.rejectedColorDepth = config.matrix.colorDepth;
            m_matrixRecovery.rejectedLatchBlanking = config.matrix.latchBlanking;
            snprintf(
                m_matrixRecovery.reason,
                sizeof(m_matrixRecovery.reason),
                "Requested geometry %ux%u (%dx%d Chain %d) exceeds board limit (%ux%u)",
                (unsigned)reqTotalW,
                (unsigned)reqTotalH,
                config.matrix.width,
                config.matrix.height,
                config.matrix.chainLength,
                (unsigned)dispCaps.maxWidth,
                (unsigned)dispCaps.maxHeight
            );
            LOGE("Matrix", "SAFE FALLBACK: %s. Recovering safe matrix geometry...", m_matrixRecovery.reason);

            MatrixConfig recovered = config.matrix;
            if (!config.tryLoadFallbackMatrixFromBackups(recovered, dispCaps.maxWidth, dispCaps.maxHeight)) {
                recovered.width = 64;
                recovered.height = 32;
                recovered.chainLength = 1;
            }
            recovered.colorDepth = 0;
            recovered.dynamicColorDepth = true;
            if (recovered.latchBlanking < 1 || recovered.latchBlanking > 4) {
                recovered.latchBlanking = 4;
            }
            recovered.render_pipeline = "auto";
            recovered.matrix_power = true;
            config.mutate([&](ConfigLoader& c) {
                c.matrix = recovered;
            });
        }
    }

    std::unique_ptr<ConfigSnapshotGuard> guardHolder(new ConfigSnapshotGuard(config.acquireSnapshot()));
    const ConfigSnapshot* snapPtr = &guardHolder->get();
    #define snapshot (*snapPtr)

    LOGI("Matrix", "Matrix Config: %dx%d, Chain: %d, Power: %s, Brightness: %d%%",
         snapshot.matrix.width, snapshot.matrix.height, snapshot.matrix.chainLength,
         snapshot.matrix.matrix_power ? "ON" : "OFF", snapshot.matrix.powerLimitPercent);
    if (!snapshot.matrix.matrix_power) {
        LOGW("Matrix", "Matrix display is configured OFF (matrix_power=false). Panel will remain dark until turned ON via WebUI/API.");
    }
    if (snapshot.matrix.powerLimitPercent == 0) {
        LOGW("Matrix", "Matrix brightness is 0%%. Display will appear dark.");
    }

    // Early allocation of off-screen canvas in SRAM1 (non-DMA) for boards without PSRAM.
    // By allocating before WiFi and WebServer consume SRAM1 (0x3ffb...), the 8 KB canvas lands
    // in CPU-only internal RAM, preserving 8,192 bytes of contiguous DMA-capable memory in SRAM2.
    if (!hardwareHAL.capabilities().hasPsram) {
        uint16_t totalW = snapshot.matrix.width * (snapshot.matrix.chainLength > 0 ? snapshot.matrix.chainLength : 1);
        uint16_t totalH = snapshot.matrix.height;
        size_t canvasBytes = (size_t)totalW * totalH * sizeof(uint16_t);
        m_preallocatedCanvasBuffer = static_cast<uint16_t*>(heap_caps_malloc(canvasBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (m_preallocatedCanvasBuffer) {
            LOGI("AppRuntime", "Pre-allocated %u KB canvas in SRAM1 at %p (preserving SRAM2 for DMA/TLS)",
                 (unsigned)(canvasBytes / 1024), m_preallocatedCanvasBuffer);
        } else {
            LOGW("AppRuntime", "Early canvas pre-allocation failed; will allocate dynamically at Step 5.");
        }
    }

    // =========================================================================
    // STEP 3: HEAL NVS PARTITION & PRE-INITIALIZE WI-FI
    // =========================================================================
    LOGI("System", "Step 3: Initializing NVS...");
    esp_task_wdt_reset();
    esp_err_t nvsErr = nvs_flash_init();
    if (nvsErr == ESP_ERR_NVS_NO_FREE_PAGES || nvsErr == ESP_ERR_NVS_NEW_VERSION_FOUND || nvsErr == ESP_ERR_NOT_FOUND) {
        LOGW("System", "NVS initialization issue (%d). Formatting NVS partition...", (int)nvsErr);
        const esp_partition_t* nvsPart = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, NULL);
        if (nvsPart != nullptr) {
            for (size_t offset = 0; offset < nvsPart->size; offset += 4096) {
                esp_task_wdt_reset();
                esp_partition_erase_range(nvsPart, offset, 4096);
                delay(5);
            }
        } else {
            esp_task_wdt_reset();
            nvs_flash_erase();
        }
        esp_task_wdt_reset();
        nvsErr = nvs_flash_init();
    }
    if (nvsErr != ESP_OK) {
        LOGE("System", "Failed to initialize NVS: %d (Wi-Fi may fail)", (int)nvsErr);
    } else {
        LOGI("System", "NVS flash partition ready.");
    }

    // Step 3b: Connect Wi-Fi & establish network baseline BEFORE HUB75 DMA allocations.
    // Packing lwIP, DHCP, DNS, and mDNS into the Persistent System Zone guarantees
    // they never fragment the volatile Sandbox Zone.
    LOGI("System", "Step 3b: Initializing WiFi & networking baseline...");
    esp_task_wdt_reset();
    WiFi.persistent(false);

    static auto registerMdnsServices = []() {
        static bool s_servicesRegistered = false;
        if (s_servicesRegistered) return;
        s_servicesRegistered = true;
        MDNS.addService("http", "tcp", 80);
#if defined(HARDWARE_PROFILE_WAVESHARE_S3)
        MDNS.addService("upnp", "tcp", 80);
        MDNS.addService("mediarenderer", "tcp", 80);
#endif
    };

    static String s_wifiHostname;
    s_wifiHostname = snapshot.wifi.hostname;
    static bool s_mdnsStarted = false;
    auto startMdns = []() {
        if (s_mdnsStarted) return;
        if (MDNS.begin(s_wifiHostname.c_str())) {
            s_mdnsStarted = true;
            LOGI("WiFi", "mDNS responder started: http://%s.local", s_wifiHostname.c_str());
            registerMdnsServices();
        }
    };

    WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
        if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
            LOGW("WiFi", "Wi-Fi disconnected (reason: %d)", info.wifi_sta_disconnected.reason);
        } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
            BoardProfile::current().configureWifiTxPower();
            WiFi.setSleep(false);
            LOGI("WiFi", "Wi-Fi Connected! IP Address: %s", WiFi.localIP().toString().c_str());
            const ip_addr_t* dhcpDns = dns_getserver(0);
            ip_addr_t routerDns;
            if (dhcpDns && !ip_addr_isany(dhcpDns)) {
                routerDns = *dhcpDns;
                dns_setserver(2, &routerDns);
            }
            ip_addr_t dns0, dns1;
            IP_ADDR4(&dns0, 1, 1, 1, 1);
            IP_ADDR4(&dns1, 8, 8, 8, 8);
            dns_setserver(0, &dns0);
            dns_setserver(1, &dns1);
            LOGI("WiFi", "DNS configured: 1.1.1.1 (primary), 8.8.8.8 (secondary)");

            if (!s_mdnsStarted && MDNS.begin(s_wifiHostname.c_str())) {
                s_mdnsStarted = true;
                LOGI("WiFi", "mDNS responder started: http://%s.local", s_wifiHostname.c_str());
                registerMdnsServices();
            }
        }
    });

    bool wifiConnected = false;
    if (snapshot.wifi.ssid.length() > 0) {
        WiFi.mode(WIFI_STA);
        WiFi.setHostname(snapshot.wifi.hostname.c_str());
        WiFi.setAutoReconnect(true);
        Serial.printf("Connecting to Wi-Fi: %s\n", snapshot.wifi.ssid.c_str());
        WiFi.begin(snapshot.wifi.ssid.c_str(), snapshot.wifi.password.c_str());
        BoardProfile::current().configureWifiTxPower();
        WiFi.setSleep(false);

        constexpr int WIFI_MAX_ATTEMPTS = 150; // 15 seconds maximum wait for association & DHCP lease
        int attempts = 0;
        while ((WiFi.status() != WL_CONNECTED || WiFi.localIP() == IPAddress(0, 0, 0, 0)) && attempts < WIFI_MAX_ATTEMPTS) {
            delay(100);
            esp_task_wdt_reset();
            attempts++;
            if (attempts % 10 == 0) {
                Serial.printf("Waiting for Wi-Fi connection... (%d s)\n", attempts / 10);
            }
        }
        if (WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0)) {
            wifiConnected = true;
            LOGI("WiFi", "Wi-Fi Connected! IP Address: %s", WiFi.localIP().toString().c_str());
            startMdns();
            configTzTime(getPosixTimezone(snapshot.system.timezone).c_str(), "pool.ntp.org");
            delay(150); // Allow lwIP, DHCP and mDNS FreeRTOS tasks to settle allocations in Persistent Zone
            esp_task_wdt_reset();
        } else {
            LOGW("WiFi", "Wi-Fi connection timed out after %d s. Starting dual Access Point (AP) & Station mode...", WIFI_MAX_ATTEMPTS / 10);
            WiFi.disconnect(false, false);
            delay(50);
            WiFi.mode(WIFI_AP_STA);
            WiFi.softAP("ArcadeMatrix", "12345678");
            LOGI("WiFi", "AP Mode active. SSID: 'ArcadeMatrix' (key: '12345678') | IP: %s", WiFi.softAPIP().toString().c_str());
            WiFi.begin(snapshot.wifi.ssid.c_str(), snapshot.wifi.password.c_str());
            BoardProfile::current().configureWifiTxPower();
            WiFi.setSleep(false);
        }
    } else {
        Serial.println("No Wi-Fi credentials provided. Starting Access Point (AP) Mode.");
        WiFi.mode(WIFI_AP);
        WiFi.softAP("ArcadeMatrix", "12345678");
        LOGI("WiFi", "AP Mode active. SSID: 'ArcadeMatrix' (key: '12345678') | IP: %s", WiFi.softAPIP().toString().c_str());
    }
    MemTrace::mark("after WiFi init");

    // Pre-initialize WebServer and start async_tcp task early at heap baseline before HUB75 DMA allocations
    LOGI("System", "Step 3c: Starting WebServer and async_tcp task at heap baseline...");
    m_webServer = new WebServerAPI(80, nullptr);
    m_webServer->begin();
#if defined(ESP32)
    // Eagerly initialize ESP-IDF lazy per-subsystem locks (`s_uart_lock` in VFS UART and
    // `async_tcp`'s thread-local LwIP `sys_thread_sem_get()` semaphore) while ~78 KB of 8-bit
    // internal DRAM is free, guaranteeing they can never fail with `abort()` under peak runtime load.
    ESP_LOGI("System", "Pre-warming VFS UART and AsyncTCP LwIP thread semaphores");
    fflush(stdout);
    {
        int warmFd = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (warmFd >= 0) {
            int fl = lwip_fcntl(warmFd, F_GETFL, 0);
            lwip_fcntl(warmFd, F_SETFL, fl | O_NONBLOCK);
            struct sockaddr_in warmAddr{};
            warmAddr.sin_family = AF_INET;
            warmAddr.sin_port = htons(80);
            IPAddress lip = WiFi.localIP();
            warmAddr.sin_addr.s_addr = (lip[0] != 0)
                ? static_cast<uint32_t>(lip)
                : htonl(INADDR_LOOPBACK);
            int crc = lwip_connect(warmFd, reinterpret_cast<struct sockaddr*>(&warmAddr), sizeof(warmAddr));
            if (crc == 0 || errno == EINPROGRESS) {
                fd_set wfds;
                FD_ZERO(&wfds);
                FD_SET(warmFd, &wfds);
                struct timeval wtv = {0, 40000};
                if (lwip_select(warmFd + 1, nullptr, &wfds, nullptr, &wtv) > 0) {
                    static const char kWarmReq[] = "GET /__warmup HTTP/1.0\r\nConnection: close\r\n\r\n";
                    (void)lwip_send(warmFd, kWarmReq, sizeof(kWarmReq) - 1U, 0);
                    fd_set rfds;
                    FD_ZERO(&rfds);
                    FD_SET(warmFd, &rfds);
                    struct timeval rtv = {0, 50000};
                    if (lwip_select(warmFd + 1, &rfds, nullptr, nullptr, &rtv) > 0) {
                        char sink[32];
                        (void)lwip_recv(warmFd, sink, sizeof(sink), 0);
                    }
                }
            }
            struct linger lin = {1, 0};
            lwip_setsockopt(warmFd, SOL_SOCKET, SO_LINGER, &lin, sizeof(lin));
            lwip_close(warmFd);
        }
    }
#endif
    MemTrace::mark("after early web server begin");

    // Step 3d: AudioHub & Core0 lifecycle dispatcher before HUB75 DMA allocations
#if AM_CAP_AUDIO_SUBSYSTEM
    audioHub.begin();
#endif
    Core0LifecycleDispatcher::instance().begin();

    // Step 3e: Pre-allocate ALL permanent runtime & engine singletons in the Persistent System Zone
    // BEFORE Step 4 (`matrixEngine.begin()`) touches DRAM1 Pool 3 (`docs/MEMORY_OPTIMIZATIONS_FR.md` §2.11).
    // Placing every permanent object below HUB75 DMA guarantees `releasePanel()` always coalesces 100%
    // of the Volatile Sandbox Zone (`~52 KB` contiguous `MALLOC_CAP_DMA`) for `4-bit <-> 8-bit` upgrades.
    uint16_t totalWidth = snapshot.matrix.width * (snapshot.matrix.chainLength > 0 ? snapshot.matrix.chainLength : 1);
    uint16_t totalHeight = snapshot.matrix.height;
    bool hasPsram = hardwareHAL.capabilities().hasPsram;

    auto surfaceResult = DisplaySurfaceFactory::createSurface(
        nullptr,
        totalWidth,
        totalHeight,
        snapshot.matrix.render_pipeline,
        m_preallocatedCanvasBuffer
    );
    m_drawingSurface = std::move(surfaceResult.surface);
    LOGI("AppRuntime", "Display surface pre-allocated in Persistent Zone: %s (%s)",
         m_drawingSurface ? "OK" : "FAILED", surfaceResult.reasonText);

    rotationManager = new RotationManager();
    m_appCtx = new AppEngineContext(m_drawingSurface.get(), nullptr, nullptr);
    rotationManager->setEngineContext(m_appCtx);
    rotationManager->setSlotTransition(snapshot.matrix.slot_transition, snapshot.matrix.slot_transition_duration_ms);
    overlayManager.initialize(m_appCtx, &config);

    m_displayRuntime.begin(m_appCtx, &matrixEngine, rotationManager,
                           &overlayManager, &displayOrientationManager, &m_displayArbiter);
    m_displayRuntime.setSurface(m_drawingSurface.get());
    MemTrace::mark("after display runtime");

#if AM_CAP_AUDIO_SUBSYSTEM
    auto desc = EngineRegistry::getDescriptor("audiovisualizer");
    if (desc && desc->available && desc->factory) {
        auto visPtr = desc->factory();
        visualizerEngine = static_cast<VisualizerEngine*>(visPtr.release());
    }
    MemTrace::mark("after visualizer engine");
#endif

    auto msgDesc = EngineRegistry::getDescriptor("message");
    if (msgDesc && msgDesc->factory) {
        auto msgPtr = msgDesc->factory();
        m_messageEngine = static_cast<MessageEngine*>(msgPtr.release());
    }
    MemTrace::mark("after message engine");

    auto gifDesc = EngineRegistry::getDescriptor("gifs");
    if (gifDesc && gifDesc->factory) {
        auto gifPtr = gifDesc->factory();
        gifEngine = static_cast<GifEngine*>(gifPtr.release());
    }
    MemTrace::mark("after gif engine");

    const auto* clockInst = snapshot.getInstance("clock_main");
    String fontPath = clockInst ? clockInst->config.getString("clock_font_path") : "";
    if (fontPath.length() > 0 && m_messageEngine) {
        if (m_customFontLoader.loadFromSD(fontPath.c_str())) {
            m_messageEngine->setCustomFont(m_customFontLoader.getFont());
            Serial.println("Custom font applied to MessageEngine.");
        } else {
            Serial.println("Warning: custom_font_path set but failed to load; using default font.");
        }
    }

    auto marqueeDesc = EngineRegistry::getDescriptor("marquee");
    if (marqueeDesc && marqueeDesc->factory) {
        auto marqPtr = marqueeDesc->factory();
        m_marqueeEngine = static_cast<MarqueeEngine*>(marqPtr.release());
    }
    MemTrace::mark("after marquee engine");

    m_inGameShowcaseEngine = new InGameShowcaseEngine();
    m_syncCelebrationEngine = new SyncCelebrationEngine();
    m_webUiSyncEngine = new WebUiSyncEngine();
    m_signPreemptEngine = new SignEngine(true);

    m_webServer->setMessageEngine(m_messageEngine);
#if AM_CAP_AUDIO_SUBSYSTEM
    m_webServer->setVisualizerEngine(visualizerEngine);
#endif
    m_webServer->setMarqueeEngine(m_marqueeEngine);

    m_lastConsoleAutoPower = snapshot.mqtt.auto_sync_console_power;
    m_lastConsoleHost = snapshot.mqtt.console_host;
    m_consolePresence.reset(millis());
    const bool bootEffectiveMqtt = core::ConsolePresencePolicy::resolveEffectiveSyncEnabled(
        snapshot.mqtt.enabled,
        snapshot.mqtt.auto_sync_console_power,
        snapshot.mqtt.console_host.c_str(),
        m_consolePresence.consoleOnline
    );
    m_lastMqttEnabled = bootEffectiveMqtt;
    m_lastMqttBroker = snapshot.mqtt.broker;
    m_lastMqttPort = snapshot.mqtt.port;
    m_lastMqttUser = snapshot.mqtt.user;
    m_lastMqttPass = snapshot.mqtt.pass;
    if (snapshot.mqtt.enabled) {
        m_frontendListener = new FrontendSyncEngine(
            snapshot.mqtt,
            gifEngine,
            m_messageEngine,
            m_inGameShowcaseEngine,
            m_syncCelebrationEngine
        );
        m_frontendListener->setPreSyncEvictHook(onPreSyncEvictRotation, this);
    }

    rotationManager->begin(config);
#if AM_CAP_AUDIO_SUBSYSTEM
    audioSessionManager.begin();
    audioSessionManager.update(snapshot);
#endif
    MemTrace::mark("after persistent singletons");

    // =========================================================================
    // STEP 4: INITIALIZE MATRIX DISPLAY (TOP OF VOLATILE SANDBOX ZONE)
    // =========================================================================
    EngineRequirements bootReq;
    if (bootEffectiveMqtt) {
        // Console Sync immediately takes ownership after the IP banner: boot directly into 8-bit HUB75 DMA
        // instead of sizing for background rotation TLS/GIF slots that will be evicted on tick 1.
        bootReq.preferredColorDepth = 8;
    } else {
        // Aggregate requirements across all enabled engines in the active rotation
        for (const auto& entry : snapshot.rotation) {
            for (const auto& inst : snapshot.instances) {
                if (inst.instance_id == entry.instance_id) {
                    const EngineDescriptor* rDesc = EngineRegistry::getDescriptor(inst.engine_id.c_str());
                    if (rDesc) {
                        bootReq.mergeWith(rDesc->requirements.scaledForGeometry(totalWidth, snapshot.matrix.height, hasPsram));
                    }
                }
            }
        }
    }

    const int bootColorDepth = (bootEffectiveMqtt && snapshot.matrix.colorDepth < 8)
        ? 8
        : snapshot.matrix.colorDepth;

    auto sel = PipelineSelectionPolicy::evaluate(
        totalWidth,
        snapshot.matrix.height,
        bootColorDepth,
        snapshot.matrix.render_pipeline,
        hasPsram,
#if defined(ESP32)
        MemoryBudgetConstraints(
            heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            heap_caps_get_free_size(MALLOC_CAP_DMA),
            heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
            heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)
        ),
#else
        MemoryBudgetConstraints(),
#endif
        bootReq,
        m_preallocatedCanvasBuffer != nullptr
    );

    LOGI("Matrix", "Initializing matrix engine: %dx%d (Chain: %d, Driver: %s, ConfiguredDepth: %d, EffectiveDepth: %u, Pipeline: %s)...",
         snapshot.matrix.width, snapshot.matrix.height, snapshot.matrix.chainLength,
         snapshot.matrix.panelType.c_str(), snapshot.matrix.colorDepth, sel.effectiveColorDepth, sel.reasonText);

    bool matrixReady = false;
    bool tier3GeometryChanged = false;
    if (sel.valid && matrixEngine.begin(snapshot.matrix, sel.effectiveColorDepth)) {
        matrixReady = true;
    } else {
        if (!m_matrixRecovery.safeModeActive) {
            m_matrixRecovery.safeModeActive = true;
            m_matrixRecovery.rejectedWidth = snapshot.matrix.width;
            m_matrixRecovery.rejectedHeight = snapshot.matrix.height;
            m_matrixRecovery.rejectedChain = snapshot.matrix.chainLength;
            m_matrixRecovery.rejectedColorDepth = snapshot.matrix.colorDepth;
            m_matrixRecovery.rejectedLatchBlanking = snapshot.matrix.latchBlanking;
            snprintf(
                m_matrixRecovery.reason,
                sizeof(m_matrixRecovery.reason),
                "HUB75 DMA allocation failed for %dx%d Chain %d (Depth %d, LatchBlanking %d): %s",
                snapshot.matrix.width,
                snapshot.matrix.height,
                snapshot.matrix.chainLength,
                snapshot.matrix.colorDepth,
                snapshot.matrix.latchBlanking,
                sel.reasonText ? sel.reasonText : "OOM"
            );
        }
        LOGE("Matrix", "Primary matrix init failed (%s). Engaging progressive Safe Fallback ladder (Zero-Bootloop)...",
             m_matrixRecovery.reason);

        MatrixConfig workingMat = snapshot.matrix;
        workingMat.colorDepth = 0;
        workingMat.dynamicColorDepth = true;
        workingMat.latchBlanking = 4;
        workingMat.render_pipeline = "auto";
        workingMat.matrix_power = true;

        const uint8_t safeDepths[2] = { 4, 2 };
        const DisplayCapabilities& dispCaps = BoardProfile::current().display();
        uint32_t curTotalW = static_cast<uint32_t>(workingMat.width) *
                             static_cast<uint32_t>(workingMat.chainLength > 0 ? workingMat.chainLength : 1);
        if (curTotalW <= dispCaps.maxWidth && static_cast<uint32_t>(workingMat.height) <= dispCaps.maxHeight) {
            for (uint8_t d : safeDepths) {
                esp_task_wdt_reset();
                if (matrixEngine.begin(workingMat, d)) {
                    matrixReady = true;
                    LOGW("Matrix", "SAFE FALLBACK TIER 2 SUCCEEDED: %dx%d Chain %d @ %u-bit, latchBlanking=4",
                         workingMat.width, workingMat.height, workingMat.chainLength, (unsigned)d);
                    break;
                }
            }
        }

        if (!matrixReady) {
            m_drawingSurface.reset();
            if (m_preallocatedCanvasBuffer && (curTotalW != 64U || workingMat.height != 32)) {
                heap_caps_free(m_preallocatedCanvasBuffer);
                m_preallocatedCanvasBuffer = nullptr;
            }
            workingMat.width = 64;
            workingMat.height = 32;
            workingMat.chainLength = 1;
            tier3GeometryChanged = true;
            for (uint8_t d : safeDepths) {
                esp_task_wdt_reset();
                if (matrixEngine.begin(workingMat, d)) {
                    matrixReady = true;
                    LOGW("Matrix", "SAFE FALLBACK TIER 3 SUCCEEDED: minimal 64x32 Chain 1 @ %u-bit", (unsigned)d);
                    break;
                }
            }
        }

        if (matrixReady) {
            guardHolder.reset();
            config.mutate([&](ConfigLoader& c) {
                c.matrix = workingMat;
            });
            guardHolder.reset(new ConfigSnapshotGuard(config.acquireSnapshot()));
            snapPtr = &guardHolder->get();
        } else {
            m_matrixRecovery.headlessMode = true;
            m_drawingSurface.reset();
            if (m_appCtx) {
                m_appCtx->setSurface(nullptr);
            }
            m_displayRuntime.setSurface(nullptr);
            if (m_preallocatedCanvasBuffer) {
                heap_caps_free(m_preallocatedCanvasBuffer);
                m_preallocatedCanvasBuffer = nullptr;
            }
            LOGE("Matrix", "HEADLESS SAFE RECOVERY MODE ENGAGED: All HUB75 DMA allocations failed. WebUI & HTTP API remain online for recovery!");
        }
    }

    if (m_matrixRecovery.headlessMode) {
        m_lastReconciledVersion = snapshot.version;
        MemTrace::mark("boot complete (headless safe mode)");
        MemTrace::arm();
        LOGW("System", "Setup complete in Headless Safe Recovery Mode. Open WebUI Hardware tab to revert settings.");
        return;
    }

    totalWidth = snapshot.matrix.width * (snapshot.matrix.chainLength > 0 ? snapshot.matrix.chainLength : 1);
    totalHeight = snapshot.matrix.height;
    if (tier3GeometryChanged || !m_drawingSurface) {
        auto fbSurfRes = DisplaySurfaceFactory::createSurface(
            &matrixEngine,
            totalWidth,
            totalHeight,
            snapshot.matrix.render_pipeline,
            m_preallocatedCanvasBuffer
        );
        m_drawingSurface = std::move(fbSurfRes.surface);
        if (m_appCtx) {
            m_appCtx->setSurface(m_drawingSurface.get());
        }
        m_displayRuntime.setSurface(m_drawingSurface.get());
    } else {
        m_drawingSurface->setPresentationBackend(matrixEngine.getPresentationBackend());
        if (!m_drawingSurface->hasCanvas()) {
            static_cast<DirectDmaSurface*>(m_drawingSurface.get())->bindDisplay(matrixEngine.getDisplay(), &matrixEngine);
        }
    }
    if (m_appCtx) {
        m_appCtx->setMatrix(matrixEngine.getDisplay());
    }

    // Commit Frame 0 (deterministic black frame) via backend as sole presentation authority
    matrixEngine.commitFirstFrame();
    matrixEngine.setBrightness(snapshot.matrix.powerLimitPercent);
    m_lastAppliedBrightness = snapshot.matrix.powerLimitPercent;
    LOGI("System", "Free Heap after Matrix init: %d bytes", ESP.getFreeHeap());
    MemTrace::mark("after matrix begin (DMA)");

    // NOTE: begin() does NOT re-probe the gyroscope (that's HardwareHAL's job); it only
    // captures the Adafruit_GFX display pointer and reads its real width()/height() to seed
    // _geometry. Without this call, _display stays nullptr forever, applyGeometryAndNotify()
    // silently no-ops on every subsequent call, and _geometry stays stuck at its
    // default-constructed 64x32 for the entire session -- causing every geometry-aware engine
    // (e.g. Dashboard) to lay out for a tiny 64x32 canvas instead of the real panel size.
    displayOrientationManager.begin(matrixEngine.getDisplay());
    displayOrientationManager.setRotationOffset(snapshot.matrix.rotation_offset);
    displayOrientationManager.setTransitionEffect(snapshot.matrix.rotation_transition);
    displayOrientationManager.setTransitionDuration(snapshot.matrix.rotation_transition_duration_ms);

    uint8_t initialRotation = (snapshot.matrix.auto_rotate && gyroHAL.isAvailable()) 
        ? (gyroHAL.getOrientation().suggestedRotation + snapshot.matrix.rotation_offset) % 4
        : (snapshot.matrix.rotation_offset % 4);
    displayOrientationManager.setRotation(initialRotation, false);
    displayOrientationManager.setSurface(m_drawingSurface.get());
    if (m_drawingSurface) {
        m_drawingSurface->setRotation(displayOrientationManager.getRotation());
    }

    // Bind pre-allocated preemption engines now that `displayOrientationManager` holds the live panel geometry
#if AM_CAP_AUDIO_SUBSYSTEM
    if (visualizerEngine) {
        static_cast<IEngine*>(visualizerEngine)->initialize(m_appCtx, nullptr);
        m_displayRuntime.registerSourceEngine(DisplaySourceId::VISUALIZER, visualizerEngine, EngineHandle("audiovisualizer", "visualizer_main"));
    }
#endif
    if (m_messageEngine) {
        m_messageEngine->initialize(m_appCtx, nullptr);
        m_displayRuntime.registerSourceEngine(DisplaySourceId::MQTT, m_messageEngine, EngineHandle("message", "message_main"));
    }
    if (gifEngine) {
        gifEngine->initialize(m_appCtx, nullptr);
        m_displayRuntime.registerSourceEngine(DisplaySourceId::GIF, gifEngine, EngineHandle("gifs", "gifs_marquee"));
    }
    if (m_marqueeEngine) {
        m_marqueeEngine->initialize(m_appCtx, nullptr);
        m_displayRuntime.registerSourceEngine(DisplaySourceId::MARQUEE, m_marqueeEngine, EngineHandle("marquee", "marquee_main"));
    }
    if (m_inGameShowcaseEngine) {
        m_inGameShowcaseEngine->initialize(m_appCtx, nullptr);
        m_displayRuntime.registerSourceEngine(
            DisplaySourceId::INGAME_SHOWCASE,
            m_inGameShowcaseEngine,
            EngineHandle("ingame_showcase", "ingame_showcase_main")
        );
    }
    if (m_syncCelebrationEngine) {
        m_syncCelebrationEngine->initialize(m_appCtx, nullptr);
        m_displayRuntime.registerSourceEngine(
            DisplaySourceId::SYNC_CELEBRATION,
            m_syncCelebrationEngine,
            EngineHandle("sync_celebration", "sync_celebration_main")
        );
    }
    if (m_webUiSyncEngine) {
        m_webUiSyncEngine->initialize(m_appCtx, nullptr);
        m_displayRuntime.registerSourceEngine(
            DisplaySourceId::WEBUI_SYNC,
            m_webUiSyncEngine,
            EngineHandle("webui_sync", "webui_sync_main")
        );
    }
    if (m_signPreemptEngine) {
        m_signPreemptEngine->initialize(m_appCtx, nullptr);
        m_displayRuntime.registerSourceEngine(
            DisplaySourceId::SIGN_PREEMPT,
            m_signPreemptEngine,
            EngineHandle("sign_preempt", "sign_preempt_main")
        );
    }

    if (wifiConnected) {
        String ipMsg = "IP: " + WiFi.localIP().toString();
        if (m_matrixRecovery.safeModeActive) {
            ipMsg += " [SAFE MODE]";
        }
        MessageConfig ipConfig = {ipMsg, m_matrixRecovery.safeModeActive ? (uint16_t)0xFD20 : (uint16_t)0x07E0, 1, "rtl", 35, 1};
        m_messageEngine->displayMessage(ipConfig);
    } else {
        String apMsg = "Offline Mode (AP: ArcadeMatrix)";
        MessageConfig failConfig = {apMsg, 0xF800, 1, "rtl", 50, 1};
        m_messageEngine->displayMessage(failConfig);
    }

    // Allow message to finish scrolling before main loop
    LOGD("System", "Waiting for MessageEngine to finish...");
    unsigned long startWait = millis();
    while (m_messageEngine && m_messageEngine->isActive()) {
        esp_task_wdt_reset();
        if (m_drawingSurface) {
            m_drawingSurface->clear(0);
            m_messageEngine->update(m_appCtx);
            m_messageEngine->render(m_appCtx);
            m_drawingSurface->present();
        } else if (matrixEngine.getDisplay()) {
            matrixEngine.getDisplay()->fillScreen(0);
            m_messageEngine->update(m_appCtx);
            m_messageEngine->render(m_appCtx);
            matrixEngine.present();
        } else {
            m_messageEngine->deactivate();
            break;
        }
        delay(10);
        if (millis() - startWait > 15000) {
            LOGW("System", "MessageEngine wait timeout! Force stopping.");
            m_messageEngine->deactivate();
            break;
        }
    }
    if (m_drawingSurface) {
        m_drawingSurface->clear(0);
        m_drawingSurface->present();
    }
    LOGD("System", "MessageEngine finished.");

    // Start FrontendSyncEngine AFTER the boot IP scroll so `m_beginMs` (3.5s Showcase broker probe window)
    // starts fresh on entry into `loop()`, with `m_frontendListener` already pinned in the Persistent Zone.
    if (bootEffectiveMqtt && m_frontendListener) {
        const uint16_t curW = m_drawingSurface ? static_cast<uint16_t>(m_drawingSurface->width()) : totalWidth;
        const uint16_t curH = m_drawingSurface ? static_cast<uint16_t>(m_drawingSurface->height()) : totalHeight;
        m_frontendListener->updateRuntimeConfig(snapshot.mqtt, snapshot.showcase, snapshot.system.lang, curW, curH);
        m_frontendListener->begin();
        if (m_appCtx) {
            m_appCtx->setEventBus(m_frontendListener);
        }
    }

    m_lastReconciledVersion = snapshot.version;
    #undef snapshot

    MemTrace::mark("boot complete (webserver up)");
    MemTrace::arm();
    LOGI("System", "Setup complete. Entering loop().");
}

bool AppRuntime::handleNightMode(const ConfigSnapshot& snapshot) {
    bool is_night = false;
    struct tm timeinfo;
    if (snapshot.system.night_mode_enabled) {
        if (getLocalTime(&timeinfo, 0)) {
            int now_min = timeinfo.tm_hour * 60 + timeinfo.tm_min;
            int off_h = 23, off_m = 0, wake_h = 7, wake_m = 0;
            sscanf(snapshot.system.turn_off_at.c_str(), "%d:%d", &off_h, &off_m);
            sscanf(snapshot.system.wake_up_at.c_str(), "%d:%d", &wake_h, &wake_m);
            int off_min = off_h * 60 + off_m;
            int wake_min = wake_h * 60 + wake_m;
            if (off_min > wake_min) {
                is_night = (now_min >= off_min || now_min < wake_min);
            } else {
                is_night = (now_min >= off_min && now_min < wake_min);
            }
        } else {
            static unsigned long lastTimeWarn = 0;
            if (millis() - lastTimeWarn > 60000) {
                lastTimeWarn = millis();
                LOGW("System", "Night mode enabled but system clock is not synchronized (NTP/RTC pending).");
            }
        }
    }
    
    uint8_t targetBrightness = is_night ? (uint8_t)snapshot.system.night_brightness : (uint8_t)snapshot.matrix.powerLimitPercent;
    if (is_night && targetBrightness == 0) {
        return false;
    }

    if (m_lastAppliedBrightness != (int)targetBrightness) {
        m_lastAppliedBrightness = targetBrightness;
        matrixEngine.setBrightness(targetBrightness);
    }
    return true;
}

void AppRuntime::closeConsoleProbeSocket() {
#if defined(ESP32) && !defined(UNIT_TEST)
    if (m_consoleProbeSockFd >= 0) {
        ::close(m_consoleProbeSockFd);
        m_consoleProbeSockFd = -1;
    }
#else
    m_consoleProbeSockFd = -1;
#endif
}

bool AppRuntime::startConsoleAsyncTcpProbe(uint32_t ipRaw, uint8_t portIdx, uint32_t nowMs) {
    closeConsoleProbeSocket();
#if defined(ESP32) && !defined(UNIT_TEST)
    if (ipRaw == 0U || portIdx > 1U) {
        return false;
    }
    const uint16_t port = (portIdx == 0U)
        ? core::ConsolePresencePolicy::PRIMARY_PROBE_PORT
        : core::ConsolePresencePolicy::FALLBACK_PROBE_PORT;

    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return false;
    }
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }

    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ipRaw;
    addr.sin_port = htons(port);

    int rc = ::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
    if (rc == 0) {
        ::close(fd);
        m_consoleProbeResolvedIpRaw.store(ipRaw, std::memory_order_release);
        m_consoleProbeReachable.store(true, std::memory_order_release);
        m_consoleProbeResultReady.store(true, std::memory_order_release);
        return true;
    }
    const int err = errno;
    if (err != EINPROGRESS) {
        ::close(fd);
        if (core::ConsolePresencePolicy::isTcpConnectErrAlive(err) || err == ECONNREFUSED) {
            m_consoleProbeResolvedIpRaw.store(ipRaw, std::memory_order_release);
            m_consoleProbeReachable.store(true, std::memory_order_release);
            m_consoleProbeResultReady.store(true, std::memory_order_release);
            return true;
        }
        if (portIdx == 0U) {
            return startConsoleAsyncTcpProbe(ipRaw, 1U, nowMs);
        }
        m_consoleProbeResolvedIpRaw.store(0U, std::memory_order_release);
        m_consoleProbeReachable.store(false, std::memory_order_release);
        m_consoleProbeResultReady.store(true, std::memory_order_release);
        return true;
    }

    m_consoleProbeSockFd = fd;
    m_consoleProbePortIdx = portIdx;
    m_consoleProbeStartedMs = nowMs;
    return true;
#else
    (void)ipRaw;
    (void)portIdx;
    (void)nowMs;
    return false;
#endif
}

void AppRuntime::pollConsoleAsyncTcpProbe(uint32_t nowMs) {
#if defined(ESP32) && !defined(UNIT_TEST)
    if (m_consoleProbeSockFd < 0) {
        return;
    }
    if (WiFi.status() != WL_CONNECTED) {
        closeConsoleProbeSocket();
        return;
    }

    fd_set wfds;
    fd_set efds;
    FD_ZERO(&wfds);
    FD_ZERO(&efds);
    FD_SET(m_consoleProbeSockFd, &wfds);
    FD_SET(m_consoleProbeSockFd, &efds);
    struct timeval zeroTv{0, 0};

    const int sel = ::select(m_consoleProbeSockFd + 1, nullptr, &wfds, &efds, &zeroTv);
    if (sel > 0) {
        int sockerr = ETIMEDOUT;
        socklen_t len = sizeof(sockerr);
        ::getsockopt(m_consoleProbeSockFd, SOL_SOCKET, SO_ERROR, &sockerr, &len);
        const uint8_t curIdx = m_consoleProbePortIdx;
        closeConsoleProbeSocket();

        if (core::ConsolePresencePolicy::isTcpConnectErrAlive(sockerr) || sockerr == ECONNREFUSED) {
            m_consoleProbeResolvedIpRaw.store(m_consoleCachedIpRaw, std::memory_order_release);
            m_consoleProbeReachable.store(true, std::memory_order_release);
            m_consoleProbeResultReady.store(true, std::memory_order_release);
            return;
        }
        if (curIdx == 0U && m_consoleCachedIpRaw != 0U) {
            (void)startConsoleAsyncTcpProbe(m_consoleCachedIpRaw, 1U, nowMs);
            return;
        }
        m_consoleProbeResolvedIpRaw.store(0U, std::memory_order_release);
        m_consoleProbeReachable.store(false, std::memory_order_release);
        m_consoleProbeResultReady.store(true, std::memory_order_release);
        return;
    }

    if (sel < 0 ||
        static_cast<uint32_t>(nowMs - m_consoleProbeStartedMs) >= core::ConsolePresencePolicy::TCP_PROBE_TIMEOUT_MS) {
        const uint8_t curIdx = m_consoleProbePortIdx;
        closeConsoleProbeSocket();
        if (curIdx == 0U && m_consoleCachedIpRaw != 0U) {
            (void)startConsoleAsyncTcpProbe(m_consoleCachedIpRaw, 1U, nowMs);
            return;
        }
        m_consoleProbeResolvedIpRaw.store(0U, std::memory_order_release);
        m_consoleProbeReachable.store(false, std::memory_order_release);
        m_consoleProbeResultReady.store(true, std::memory_order_release);
    }
#else
    (void)nowMs;
#endif
}

void AppRuntime::consolePresenceProbeTaskFunc(void* param) {
    AppRuntime* self = static_cast<AppRuntime*>(param);
    bool reachable = false;
    uint32_t resolvedIpRaw = 0U;

#if defined(ESP32) && !defined(UNIT_TEST)
    auto probeBlockingIpv4 = [](uint32_t ipRaw) -> bool {
        if (ipRaw == 0U || ipRaw == 0xFFFFFFFFU) {
            return false;
        }
        const uint16_t ports[2] = {
            core::ConsolePresencePolicy::PRIMARY_PROBE_PORT,
            core::ConsolePresencePolicy::FALLBACK_PROBE_PORT,
        };
        for (uint16_t port : ports) {
            int fd = ::socket(AF_INET, SOCK_STREAM, 0);
            if (fd < 0) {
                continue;
            }
            int flags = ::fcntl(fd, F_GETFL, 0);
            if (flags >= 0) {
                ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            }
            struct sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = ipRaw;
            addr.sin_port = htons(port);

            int rc = ::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
            if (rc == 0) {
                ::close(fd);
                return true;
            }
            if (errno != EINPROGRESS) {
                const int err = errno;
                ::close(fd);
                if (core::ConsolePresencePolicy::isTcpConnectErrAlive(err) || err == ECONNREFUSED) {
                    return true;
                }
                continue;
            }

            fd_set wfds;
            fd_set efds;
            FD_ZERO(&wfds);
            FD_ZERO(&efds);
            FD_SET(fd, &wfds);
            FD_SET(fd, &efds);
            struct timeval tv{};
            tv.tv_sec = core::ConsolePresencePolicy::TCP_PROBE_TIMEOUT_MS / 1000U;
            tv.tv_usec = (core::ConsolePresencePolicy::TCP_PROBE_TIMEOUT_MS % 1000U) * 1000U;

            const int sel = ::select(fd + 1, nullptr, &wfds, &efds, &tv);
            if (sel > 0) {
                int sockerr = ETIMEDOUT;
                socklen_t len = sizeof(sockerr);
                ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &sockerr, &len);
                ::close(fd);
                if (core::ConsolePresencePolicy::isTcpConnectErrAlive(sockerr) || sockerr == ECONNREFUSED) {
                    return true;
                }
            } else {
                ::close(fd);
            }
        }
        return false;
    };

    auto resolveHostToIpRaw = [](const char* rawHost) -> uint32_t {
        if (!rawHost || rawHost[0] == '\0') {
            return 0U;
        }
        IPAddress ip;
        if (ip.fromString(rawHost)) {
            const uint32_t raw = static_cast<uint32_t>(ip);
            return (raw != 0U && raw != 0xFFFFFFFFU) ? raw : 0U;
        }
        char mdnsBase[64] = "";
        if (core::ConsolePresencePolicy::extractMdnsBaseName(rawHost, mdnsBase, sizeof(mdnsBase))) {
            IPAddress mip = MDNS.queryHost(mdnsBase, 550);
            const uint32_t mraw = static_cast<uint32_t>(mip);
            if (mraw != 0U && mraw != 0xFFFFFFFFU) {
                return mraw;
            }
        }
        if (strchr(rawHost, '.') != nullptr && WiFi.hostByName(rawHost, ip)) {
            const uint32_t draw = static_cast<uint32_t>(ip);
            if (draw != 0U && draw != 0xFFFFFFFFU) {
                return draw;
            }
        }
        return 0U;
    };

    if (self) {
        if (self->m_consoleProbeHostBuf[0] != '\0') {
            const uint32_t ipRaw = resolveHostToIpRaw(self->m_consoleProbeHostBuf);
            if (ipRaw != 0U && probeBlockingIpv4(ipRaw)) {
                resolvedIpRaw = ipRaw;
                reachable = true;
            }
        } else {
            // Zero-config cabinet auto-discovery when `console_host` is left empty
            static const char* const kStandardCabinetMdns[3] = {
                "recalbox",
                "batocera",
                "retropie",
            };
            for (const char* cand : kStandardCabinetMdns) {
                IPAddress mip = MDNS.queryHost(cand, 450);
                const uint32_t mraw = static_cast<uint32_t>(mip);
                if (mraw != 0U && mraw != 0xFFFFFFFFU && probeBlockingIpv4(mraw)) {
                    resolvedIpRaw = mraw;
                    reachable = true;
                    break;
                }
            }
        }
    }
#endif

    if (self) {
        self->m_consoleProbeResolvedIpRaw.store(reachable ? resolvedIpRaw : 0U, std::memory_order_release);
        self->m_consoleProbeReachable.store(reachable, std::memory_order_release);
        self->m_consoleProbeResultReady.store(true, std::memory_order_release);
        self->m_consoleProbeInFlight.store(false, std::memory_order_release);
    }
    vTaskDelete(nullptr);
}

void AppRuntime::tickConsolePresenceProbe(const ConfigSnapshot& snapshot) {
    const uint32_t nowMs = millis();
    if (snapshot.mqtt.auto_sync_console_power != m_lastConsoleAutoPower ||
        snapshot.mqtt.console_host != m_lastConsoleHost) {
        m_lastConsoleAutoPower = snapshot.mqtt.auto_sync_console_power;
        m_lastConsoleHost = snapshot.mqtt.console_host;
        closeConsoleProbeSocket();
        m_consoleCachedIpRaw = 0U;
        m_consoleHostIsLiteralIp = false;
        m_consolePresence.reset(nowMs);
        m_consoleProbeResultReady.store(false, std::memory_order_release);
    }

    if (!core::ConsolePresencePolicy::isGatingActive(
            snapshot.mqtt.enabled,
            snapshot.mqtt.auto_sync_console_power,
            snapshot.mqtt.console_host.c_str())) {
        closeConsoleProbeSocket();
        return;
    }

    pollConsoleAsyncTcpProbe(nowMs);

    if (m_consoleProbeResultReady.exchange(false, std::memory_order_acq_rel)) {
        const bool reachable = m_consoleProbeReachable.load(std::memory_order_acquire);
        const uint32_t resolvedRaw = m_consoleProbeResolvedIpRaw.load(std::memory_order_acquire);
        if (reachable && resolvedRaw != 0U) {
            m_consoleCachedIpRaw = resolvedRaw;
        }
        const bool stateChanged = m_consolePresence.recordProbeResult(reachable, nowMs);
        if (!reachable && !m_consolePresence.consoleOnline && !m_consoleHostIsLiteralIp) {
            // Clear stale mDNS IP once confirmed offline so DHCP IP changes are picked up on next boot
            m_consoleCachedIpRaw = 0U;
        }
        if (stateChanged) {
            IPAddress dispIp(m_consoleCachedIpRaw);
            String dispHost = snapshot.mqtt.console_host.length() > 0
                ? snapshot.mqtt.console_host
                : (m_consoleCachedIpRaw != 0U ? dispIp.toString() : String("auto"));
            LOGI(
                "RetroFrontend",
                "Console '%s' %s -> sync %s",
                dispHost.c_str(),
                reachable ? "ONLINE" : "OFFLINE",
                reachable ? "ON" : "PAUSED"
            );
            syncMqtt(snapshot);
        }
    }

    if (WiFi.status() != WL_CONNECTED ||
        m_consoleProbeSockFd >= 0 ||
        m_consoleProbeInFlight.load(std::memory_order_acquire) ||
        !m_consolePresence.shouldProbeNow(nowMs)) {
        return;
    }

    if (WebUiSyncEngine::isRequested()) {
        m_consolePresence.lastEventMs = nowMs;
        m_consolePresence.nextDelayMs = 5000U;
        return;
    }

    // Derive effective target host: explicit `console_host`, else external `mqtt.broker`, else auto-mDNS (`""`).
    const char* effectiveHost = snapshot.mqtt.console_host.c_str();
    if (effectiveHost[0] == '\0' &&
        !snapshot.mqtt.use_showcase_broker &&
        snapshot.mqtt.broker.length() > 0 &&
        snapshot.mqtt.broker != "127.0.0.1" &&
        !snapshot.mqtt.broker.equalsIgnoreCase("localhost") &&
        core::ConsolePresencePolicy::isValidHostString(snapshot.mqtt.broker.c_str())) {
        effectiveHost = snapshot.mqtt.broker.c_str();
    }

    if (m_consoleCachedIpRaw == 0U && effectiveHost[0] != '\0') {
        IPAddress litIp;
        if (litIp.fromString(effectiveHost)) {
            const uint32_t raw = static_cast<uint32_t>(litIp);
            if (raw != 0U && raw != 0xFFFFFFFFU) {
                m_consoleCachedIpRaw = raw;
                m_consoleHostIsLiteralIp = true;
            }
        }
    }

    // Fast 0-byte non-blocking LwIP path whenever a literal or previously resolved IPv4 is cached
    // (never blocked by heap fragmentation during 8-bit Showcase streams or AnimatedGIF playback!).
    if (m_consoleCachedIpRaw != 0U) {
        m_consolePresence.lastEventMs = nowMs;
        if (!startConsoleAsyncTcpProbe(m_consoleCachedIpRaw, 0U, nowMs)) {
            m_consolePresence.nextDelayMs = 5000U;
        }
        return;
    }

    // mDNS / hostname resolution path (runs on Core 0 only while console IP is not yet cached):
    // requires only 6 KB contiguous block (`3072 B` stack + UDP packet), never 16 KB.
    if (heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < 6144U) {
        m_consolePresence.lastEventMs = nowMs;
        m_consolePresence.nextDelayMs = 5000U;
        return;
    }

    strncpy(m_consoleProbeHostBuf, effectiveHost, sizeof(m_consoleProbeHostBuf) - 1U);
    m_consoleProbeHostBuf[sizeof(m_consoleProbeHostBuf) - 1U] = '\0';
    m_consoleProbeInFlight.store(true, std::memory_order_release);
    m_consolePresence.lastEventMs = nowMs;

    BaseType_t ok = xTaskCreatePinnedToCore(
        consolePresenceProbeTaskFunc,
        "ConProbe",
        3072,
        this,
        1,
        nullptr,
        0
    );
    if (ok != pdPASS) {
        m_consoleProbeInFlight.store(false, std::memory_order_release);
        m_consolePresence.nextDelayMs = 10000U;
    }
}

void AppRuntime::syncMqtt(const ConfigSnapshot& snapshot) {
    const bool effectiveMqttEnabled = core::ConsolePresencePolicy::resolveEffectiveSyncEnabled(
        snapshot.mqtt.enabled,
        snapshot.mqtt.auto_sync_console_power,
        snapshot.mqtt.console_host.c_str(),
        m_consolePresence.consoleOnline
    );
    const uint16_t curW = m_drawingSurface ? static_cast<uint16_t>(m_drawingSurface->width()) : 128;
    const uint16_t curH = m_drawingSurface ? static_cast<uint16_t>(m_drawingSurface->height()) : 32;
    const bool needsInit = (effectiveMqttEnabled && m_frontendListener == nullptr);
    const bool needsTeardownObj = (!snapshot.mqtt.enabled && m_frontendListener != nullptr);
    const bool credsChanged = effectiveMqttEnabled && (
        snapshot.mqtt.broker != m_lastMqttBroker ||
        snapshot.mqtt.port != m_lastMqttPort ||
        snapshot.mqtt.user != m_lastMqttUser ||
        snapshot.mqtt.pass != m_lastMqttPass
    );

    if (needsInit || needsTeardownObj || effectiveMqttEnabled != m_lastMqttEnabled || credsChanged) {
        m_lastMqttEnabled = effectiveMqttEnabled;
        m_lastMqttBroker = snapshot.mqtt.broker;
        m_lastMqttPort = snapshot.mqtt.port;
        m_lastMqttUser = snapshot.mqtt.user;
        m_lastMqttPass = snapshot.mqtt.pass;

        if (effectiveMqttEnabled) {
            if (rotationManager && rotationManager->getActiveEngineCount() > 0) {
                rotationManager->evictAllActiveEnginesForMemory();
            }
            if (!m_frontendListener) {
                const bool releaseDmaForPersistentPlacement =
                    !hardwareHAL.capabilities().hasPsram && matrixEngine.getDisplay() != nullptr;
                if (releaseDmaForPersistentPlacement) {
                    releaseDmaPanelOnCore1();
                }

                m_frontendListener = new FrontendSyncEngine(
                    snapshot.mqtt,
                    gifEngine,
                    m_messageEngine,
                    m_inGameShowcaseEngine,
                    m_syncCelebrationEngine
                );
                m_frontendListener->setPreSyncEvictHook(onPreSyncEvictRotation, this);

                if (releaseDmaForPersistentPlacement) {
                    restoreDmaPanelOnCore1(8);
                }
            } else {
                m_frontendListener->stop();
            }
            m_frontendListener->updateRuntimeConfig(snapshot.mqtt, snapshot.showcase, snapshot.system.lang, curW, curH);
            m_frontendListener->begin();
            if (m_appCtx) {
                m_appCtx->setEventBus(m_frontendListener);
            }
        } else {
            if (m_frontendListener) {
                m_frontendListener->stop();
                if (m_appCtx) {
                    m_appCtx->setEventBus(nullptr);
                }
                if (!snapshot.mqtt.enabled) {
                    delete m_frontendListener;
                    m_frontendListener = nullptr;
                }
            }
            if (m_messageEngine) {
                m_messageEngine->deactivate();
            }
            if (gifEngine) {
                gifEngine->stop();
            }
            m_displayArbiter.cancelRequest(DisplaySourceId::SYNC_CELEBRATION);
        }
    } else if (m_frontendListener && effectiveMqttEnabled) {
        m_frontendListener->updateRuntimeConfig(snapshot.mqtt, snapshot.showcase, snapshot.system.lang, curW, curH);
    }

    if (m_frontendListener && effectiveMqttEnabled) {
        m_frontendListener->loop();
    }
}

void AppRuntime::evaluateDisplayRequests(const ConfigSnapshot& snapshot) {
#if AM_CAP_AUDIO_SUBSYSTEM
    if (visualizerEngine) {
        bool visRequested = false;
        const EngineInstanceSnapshot* activeInst = nullptr;
        for (const auto& inst : snapshot.instances) {
            if (inst.engine_id == "audiovisualizer" || inst.engine_id == "visualizer") {
                bool enabled = inst.config.getBool("enabled", true);
                bool priorityMode = inst.config.getBool("priority_mode", false);
                bool autoOnAudio = inst.config.getBool("auto_on_audio", false);
                bool isAudioStreaming = (audioSessionManager.getActiveSession().state == AudioSessionState::STREAMING);
                if (enabled && (priorityMode || (autoOnAudio && isAudioStreaming))) {
                    visRequested = true;
                    activeInst = &inst;
                    break;
                }
            }
        }

        EngineHandle handle = EngineHandle("audiovisualizer", activeInst ? activeInst->instance_id.c_str() : "visualizer_main");
        if (visRequested) {
            if (activeInst) static_cast<IEngine*>(visualizerEngine)->onConfigChanged(&activeInst->config);
            if (!m_syncVis.active || m_syncVis.handle != handle) {
                m_syncVis.active = true;
                m_syncVis.handle = handle;
                DisplayRequest req{DisplaySourceId::VISUALIZER, DisplayPriority::VISUALIZER, RequestLifecycle::UNTIL_CANCELLED, true};
                req.engineHandle = handle;
                m_displayArbiter.submitRequest(req);
            }
        } else {
            if (m_syncVis.active) {
                m_syncVis.active = false;
                m_syncVis.handle = EngineHandle();
                m_displayArbiter.cancelRequest(DisplaySourceId::VISUALIZER);
            }
        }
    }
#endif

    if (m_marqueeEngine) {
        bool active = m_marqueeEngine->isActive() && m_marqueeEngine->hasRawBuffer();
        EngineHandle handle("marquee", "marquee_main");
        if (active) {
            if (!m_syncMarquee.active || m_syncMarquee.handle != handle) {
                m_syncMarquee.active = true;
                m_syncMarquee.handle = handle;
                DisplayRequest req{DisplaySourceId::MARQUEE, DisplayPriority::MARQUEE, RequestLifecycle::UNTIL_CANCELLED, true};
                req.engineHandle = handle;
                req.allowsOverlay = snapshot.mqtt.allow_overlay;
                m_displayArbiter.submitRequest(req);
            }
        } else {
            if (m_syncMarquee.active) {
                m_syncMarquee.active = false;
                m_syncMarquee.handle = EngineHandle();
                m_displayArbiter.cancelRequest(DisplaySourceId::MARQUEE);
            }
        }
    }

    if (m_messageEngine) {
        bool active = m_messageEngine->isActive();
        EngineHandle handle("message", "message_main");
        if (active) {
            if (!m_syncMqtt.active || m_syncMqtt.handle != handle) {
                m_syncMqtt.active = true;
                m_syncMqtt.handle = handle;
                DisplayRequest req{DisplaySourceId::MQTT, DisplayPriority::MQTT, RequestLifecycle::UNTIL_CANCELLED, true};
                req.engineHandle = handle;
                req.allowsOverlay = snapshot.mqtt.allow_overlay;
                req.isRealtime = true;
                m_displayArbiter.submitRequest(req);
            }
        } else {
            if (m_syncMqtt.active) {
                m_syncMqtt.active = false;
                m_syncMqtt.handle = EngineHandle();
                m_displayArbiter.cancelRequest(DisplaySourceId::MQTT);
            }
        }
    }

    if (gifEngine) {
        bool active = gifEngine->isActive();
        EngineHandle handle("gifs", "gifs_marquee");
        if (active) {
            DisplayPriority priority = (m_frontendListener && m_frontendListener->isPlaying())
                ? DisplayPriority::MQTT
                : DisplayPriority::GIF;
            if (!m_syncGif.active || m_syncGif.handle != handle || m_syncGif.priority != priority) {
                m_syncGif.active = true;
                m_syncGif.handle = handle;
                m_syncGif.priority = priority;
                DisplayRequest req{DisplaySourceId::GIF, priority, RequestLifecycle::UNTIL_CANCELLED, true};
                req.engineHandle = handle;
                req.allowsOverlay = false;
                req.isRealtime = true;
                m_displayArbiter.submitRequest(req);
            }
        } else {
            if (m_syncGif.active) {
                m_syncGif.active = false;
                m_syncGif.handle = EngineHandle();
                m_syncGif.priority = DisplayPriority::GIF;
                m_displayArbiter.cancelRequest(DisplaySourceId::GIF);
            }
        }
    }

    if (m_inGameShowcaseEngine) {
        bool inGameActive = (m_frontendListener != nullptr) && m_frontendListener->wantsInGameShowcaseDisplay();
        EngineHandle handle("ingame_showcase", "ingame_showcase_main");
        if (inGameActive) {
            if (!m_syncInGameShowcase.active || m_syncInGameShowcase.handle != handle) {
                m_syncInGameShowcase.active = true;
                m_syncInGameShowcase.handle = handle;
                DisplayRequest req{DisplaySourceId::INGAME_SHOWCASE, DisplayPriority::INGAME_SHOWCASE, RequestLifecycle::UNTIL_CANCELLED, true};
                req.engineHandle = handle;
                req.allowsOverlay = snapshot.mqtt.allow_overlay;
                req.needsClear = false;
                req.isRealtime = true;
                m_displayArbiter.submitRequest(req);
            }
        } else {
            if (m_syncInGameShowcase.active) {
                m_syncInGameShowcase.active = false;
                m_syncInGameShowcase.handle = EngineHandle();
                m_displayArbiter.cancelRequest(DisplaySourceId::INGAME_SHOWCASE);
            }
        }
    }

    if (m_syncCelebrationEngine) {
        uint32_t celebSeq = m_syncCelebrationEngine->pendingTriggerSeq();
        if (celebSeq != 0U && celebSeq != m_lastCelebrationSeq) {
            m_lastCelebrationSeq = celebSeq;
            if (snapshot.mqtt.sync_celebrate_events) {
                const uint32_t nowMs = millis();
                DisplayRequest req(
                    DisplaySourceId::SYNC_CELEBRATION,
                    DisplayPriority::SYNC_CELEBRATION,
                    RequestLifecycle::TIMED,
                    /*pre=*/true,
                    celebSeq,
                    EngineHandle("sync_celebration", "sync_celebration_main"),
                    SyncCelebrationEngine::kCelebrationDurationMs,
                    nowMs,
                    /*allowOv=*/false,
                    /*clear=*/true,
                    /*realtime=*/true
                );
                m_displayArbiter.submitRequest(req, /*restartTimer=*/true);
            }
        }
    }

    if (m_signPreemptEngine) {
        const SignLiveStatePod signLive = SignPreemptController::instance().readState();
        EngineHandle handle("sign_preempt", "sign_preempt_main");
        if (signLive.pinned) {
            if (!m_syncSignPreempt.active || m_syncSignPreempt.requestId != signLive.requestSeq) {
                m_syncSignPreempt.active = true;
                m_syncSignPreempt.requestId = signLive.requestSeq;
                m_syncSignPreempt.handle = handle;
                DisplayRequest req{
                    DisplaySourceId::SIGN_PREEMPT,
                    DisplayPriority::SIGN_PREEMPT,
                    RequestLifecycle::UNTIL_CANCELLED,
                    /*pre=*/true
                };
                req.requestId = signLive.requestSeq;
                req.engineHandle = handle;
                req.allowsOverlay = false;
                req.needsClear = false;
                req.isRealtime = true;
                m_displayArbiter.submitRequest(req);
            }
        } else if (m_syncSignPreempt.active) {
            m_syncSignPreempt.active = false;
            m_syncSignPreempt.requestId = 0;
            m_syncSignPreempt.handle = EngineHandle();
            m_displayArbiter.cancelRequest(DisplaySourceId::SIGN_PREEMPT);
        }
    }
}

void AppRuntime::update() {
    esp_task_wdt_reset();

    ConfigSnapshotGuard guard = config.acquireSnapshot();
    const ConfigSnapshot& snapshot = guard.get();

    if (m_matrixRecovery.headlessMode) {
        static unsigned long lastHeadlessWifiCheck = millis();
        if (snapshot.wifi.ssid.length() > 0 && millis() - lastHeadlessWifiCheck > 10000) {
            lastHeadlessWifiCheck = millis();
            if (WiFi.status() != WL_CONNECTED) {
                WiFi.reconnect();
            }
        }
        delay(25);
        return;
    }

    if (m_signSyncStartPending.exchange(false, std::memory_order_acq_rel)) {
        void (*workerFn)(void*) = m_signSyncWorkerFn;
        if (workerFn && !m_signSyncWorkerActive.load(std::memory_order_acquire)) {
            const bool needFullDmdSuspend = !hardwareHAL.capabilities().hasPsram;
            if (needFullDmdSuspend && !m_tlsFullSuspended) {
                // Allow HTTP 200 {"status":"started"} to flush before tearing down HUB75 DMA
                for (int i = 0; i < 10; ++i) {
                    esp_task_wdt_reset();
                    delay(25);
                }
                NetworkBudget::setOtaUpdateActive(true);
                if (m_frontendListener) {
                    m_frontendListener->loop();
                }
                m_displayRuntime.evictOverlaysForMemory();
                if (m_syncSignPreempt.active) {
                    m_syncSignPreempt.active = false;
                    m_syncSignPreempt.requestId = 0;
                    m_syncSignPreempt.handle = EngineHandle();
                    m_displayArbiter.cancelRequest(DisplaySourceId::SIGN_PREEMPT);
                }
                if (m_signPreemptEngine) {
                    m_displayRuntime.purgeEngineReferences(m_signPreemptEngine, "sign_preempt_main");
                    m_signPreemptEngine->deactivate();
                }
                if (gifEngine) {
                    gifEngine->stop();
                }
                if (rotationManager) {
                    rotationManager->evictAllActiveEnginesForMemory();
                    rotationManager->setSuspended(true);
                }
                const uint32_t waitStart = millis();
                while (Core0LifecycleDispatcher::instance().hasPending() && (millis() - waitStart) < 500U) {
                    esp_task_wdt_reset();
                    delay(10);
                }
                const uint8_t curDepth = matrixEngine.getActiveColorDepth();
                m_tlsSavedDepth = (curDepth >= 2U && curDepth <= 8U) ? curDepth : 8U;
                releaseDmaPanelOnCore1();
                m_tlsFullSuspended = true;
                LOGI("AppRuntime", "DMD fully suspended on Core 1 for Sign TLS sync (free=%u, largest=%u)",
                     static_cast<unsigned>(NetworkBudget::freeInternal()),
                     static_cast<unsigned>(NetworkBudget::largestInternalBlock()));
            }
            m_signSyncWorkerActive.store(true, std::memory_order_release);
            const uint32_t stackSz = needFullDmdSuspend ? 14336U : 16384U;
            if (xTaskCreatePinnedToCore(workerFn, "sign_gh_sync", stackSz, nullptr, 1, nullptr, 0) != pdPASS) {
                m_signSyncWorkerActive.store(false, std::memory_order_release);
                LOGE("AppRuntime", "Failed to spawn sign_gh_sync worker (stack=%u, free=%u)",
                     static_cast<unsigned>(stackSz),
                     static_cast<unsigned>(NetworkBudget::freeInternal()));
            }
        }
    }

    if (m_tlsFullSuspended) {
        if (m_signSyncWorkerActive.load(std::memory_order_acquire)) {
            delay(25);
            return;
        }
        // Let Core 0 FreeRTOS Idle task reclaim the self-deleted 14 KB worker stack before reallocating HUB75 DMA
        for (int i = 0; i < 8; ++i) {
            esp_task_wdt_reset();
            delay(25);
        }
        NetworkBudget::setOtaUpdateActive(false);
        restoreDmaPanelOnCore1(m_tlsSavedDepth);
        m_lastAppliedBrightness = -1;
        if (rotationManager) {
            rotationManager->setSuspended(false);
        }
        m_tlsFullSuspended = false;
    }

    tickConsolePresenceProbe(snapshot);
    const bool effectiveMqtt = core::ConsolePresencePolicy::resolveEffectiveSyncEnabled(
        snapshot.mqtt.enabled,
        snapshot.mqtt.auto_sync_console_power,
        snapshot.mqtt.console_host.c_str(),
        m_consolePresence.consoleOnline
    );
    if (snapshot.version != m_lastReconciledVersion ||
        (effectiveMqtt != m_lastMqttEnabled) ||
        (effectiveMqtt && !m_frontendListener) ||
        (!snapshot.mqtt.enabled && m_frontendListener)) {
        m_lastReconciledVersion = snapshot.version;
        syncMqtt(snapshot);
    } else if (m_frontendListener && effectiveMqtt) {
        m_frontendListener->loop();
    }
    evaluateDisplayRequests(snapshot);

#if AM_CAP_AUDIO_SUBSYSTEM
    audioSessionManager.update(snapshot);
#endif

    // Non-blocking Wi-Fi background health check (10 s cadence recovers rapidly from missed 1-shot auto-reconnect)
    static unsigned long lastWifiCheck = millis();
    if (snapshot.wifi.ssid.length() > 0 && millis() - lastWifiCheck > 10000) {
        lastWifiCheck = millis();
        if (WiFi.status() != WL_CONNECTED) {
            LOGW("WiFi", "Wi-Fi disconnected (status=%d), requesting background reconnect...", WiFi.status());
            WiFi.reconnect();
        }
    }

    if (m_displayRuntime.isTransitioning()) {
        m_displayRuntime.renderTransition();
        if (m_drawingSurface) {
            if (m_drawingSurface->isDirty()) {
                m_drawingSurface->present();
            }
        } else if (matrixEngine.getDisplay()) {
            matrixEngine.markExternalDraw();
            matrixEngine.present();
        }
        m_displayRuntime.getScheduler().delayUntilNextFrame(true);
        return;
    }

    if (m_firstLoop) {
        LOGI("System", "Entered first loop() iteration!");
        m_firstLoop = false;
    }

    bool displayActive = snapshot.matrix.matrix_power && handleNightMode(snapshot);

    if (!displayActive) {
        if (m_wasPoweredOn) {
            LOGW("Display", "Matrix output deactivated (matrix_power=%s, night_mode=%s, night_brightness=%d). Blanking panel.",
                 snapshot.matrix.matrix_power ? "true" : "false",
                 snapshot.system.night_mode_enabled ? "true" : "false",
                 snapshot.system.night_brightness);
            matrixEngine.setBrightness(0);
            if (m_drawingSurface) {
                m_drawingSurface->clear(0);
            }
            if (matrixEngine.getDisplay()) {
                matrixEngine.getDisplay()->fillScreen(0);
                matrixEngine.present();
                matrixEngine.getDisplay()->fillScreen(0);
                matrixEngine.present();
            }
            matrixEngine.markExternalDraw();
            m_wasPoweredOn = false;
            m_lastAppliedBrightness = 0;
        }
        if (!hardwareHAL.capabilities().hasPsram &&
            (WebUiSyncEngine::isRequested() || WebUiSyncEngine::isReadyForServing())) {
            m_displayRuntime.update(snapshot);
        }
        delay(100);
        return;
    }
    if (!m_wasPoweredOn) {
        m_wasPoweredOn = true;
        m_lastAppliedBrightness = -1;
        handleNightMode(snapshot);
    }

    // Core 1 cadence probe. A visualizer that "stops and resumes" is either starved of PCM data or
    // running on a stalled render loop; this reports the second case explicitly.
    static unsigned long lastFrameEnd = 0;
    unsigned long tFrameStart = millis();
    g_renderStats.loops++;

    DisplayDecision decision = m_displayRuntime.update(snapshot);
    unsigned long tAfterUpdate = millis();
    FrameRenderResult renderResult = m_displayRuntime.render(decision, m_appCtx);
    unsigned long tAfterRender = millis();

    if (lastFrameEnd != 0) {
        unsigned long framePeriod = tAfterRender - lastFrameEnd;
        if (framePeriod > 100) {
            LOGW("System", "Core 1 frame stall: period=%lu ms (pre=%lu, update=%lu, render=%lu, heap=%u)",
                 framePeriod, tFrameStart - lastFrameEnd, tAfterUpdate - tFrameStart,
                 tAfterRender - tAfterUpdate, (unsigned)ESP.getFreeHeap());
        }
    }
    lastFrameEnd = tAfterRender;

    if (m_displayRuntime.getScheduler().evaluatePresentation(renderResult)) {
        if (m_drawingSurface) {
            m_drawingSurface->present();
        } else if (matrixEngine.getDisplay()) {
            matrixEngine.present();
        }
    }

    // Periodic 5s render performance telemetry to serial logs
    static uint32_t lastPerfLogMs = 0;
    static uint32_t lastLoops = 0, lastPresents = 0, lastGifFrames = 0, lastBlitUs = 0, lastDecodeUs = 0;
    uint32_t nowMs = millis();
    if (nowMs - lastPerfLogMs >= 5000) {
        if (lastPerfLogMs != 0) {
            uint32_t dtMs = nowMs - lastPerfLogMs;
            uint32_t loops = g_renderStats.loops.load();
            uint32_t presents = g_renderStats.presents.load();
            uint32_t gifFrames = g_renderStats.gifFrames.load();
            uint32_t blitUs = g_renderStats.gifBlitMicros.load();
            uint32_t decodeUs = g_renderStats.gifDecodeMicros.load();

            float loopFps = (float)(loops - lastLoops) * 1000.0f / (float)dtMs;
            float presentFps = (float)(presents - lastPresents) * 1000.0f / (float)dtMs;
            uint32_t gf = gifFrames - lastGifFrames;

            if (gf > 0) {
                float gifFps = (float)gf * 1000.0f / (float)dtMs;
                float avgBlit = (float)(blitUs - lastBlitUs) / 1000.0f / (float)gf;
                float avgDecode = (float)(decodeUs - lastDecodeUs) / 1000.0f / (float)gf;
                LOGI("RenderStats", "FPS: %.1f present | GIF: %.1f FPS (blit=%.2f ms, decode=%.2f ms, loop=%.1f)",
                     presentFps, gifFps, avgBlit, avgDecode, loopFps);
            } else {
                LOGI("RenderStats", "FPS: %.1f present | loop=%.1f (freeHeap=%u)",
                     presentFps, loopFps, (unsigned)ESP.getFreeHeap());
            }

            lastLoops = loops;
            lastPresents = presents;
            lastGifFrames = gifFrames;
            lastBlitUs = blitUs;
            lastDecodeUs = decodeUs;
        } else {
            lastLoops = g_renderStats.loops.load();
            lastPresents = g_renderStats.presents.load();
            lastGifFrames = g_renderStats.gifFrames.load();
            lastBlitUs = g_renderStats.gifBlitMicros.load();
            lastDecodeUs = g_renderStats.gifDecodeMicros.load();
        }
        lastPerfLogMs = nowMs;
    }

    bool isRealtime = decision.isRealtime ||
                      (rotationManager && rotationManager->isCurrentRealtime()) ||
                      m_displayRuntime.isOverlayRenderingCombat();
    m_displayRuntime.getScheduler().delayUntilNextFrame(isRealtime, renderResult.nextDueInMs);
}
