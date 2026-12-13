#include "Esp32DevProfile.h"

#if defined(HARDWARE_PROFILE_ESP32_DEV)

#include <SPI.h>
#include <SdFat.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"
#include "../../core/Logger.h"
#include "../../../include/HardwareProfile.h"

extern SdFs sd;

Esp32DevProfile::Esp32DevProfile() {
    m_memory.hasPsram = false;
    m_memory.internalRamBytes = 320 * 1024;
    m_memory.psramBytes = 0;
    m_memory.flashBytes = 4 * 1024 * 1024;
    m_memory.tier = MemoryTier::CONSTRAINED;

    m_storage.supportsSdMmc = false;
    m_storage.supportsSdSpi = true;
    m_storage.sdMounted = false;
    m_storage.defaultSckMhz = 25;

    m_display.defaultColorDepth = 6; // Conservative default for constrained hardware (6 bits/channel = 64 levels)
    m_display.maxWidth = 128;
    m_display.maxHeight = 64;
    m_display.maxPanels = 2;
    m_display.supportsDoubleBuffering = true;
    m_display.supportsWideCanvas = true;
}

extern "C" void __wrap_esp_brownout_init(void) {
    // Intercept and bypass ESP-IDF early brownout detector initialization.
    // Disable brownout reset on ESP32-DEV due to validated false-positive transient voltage dips
    // during HUB75/Wi-Fi operation. This does not electrically stabilize supply rails,
    // but prevents spurious watchdog resets during startup transients.
}

extern "C" esp_err_t __real_esp_wifi_init(const wifi_init_config_t* config);

// Memory sandbox policy: the Wi-Fi driver is permanent system infrastructure, so its buffer pools
// are sized for a single-client web UI instead of the throughput-oriented IDF defaults. The
// dynamic RX pool (2308 B per buffer) is what burst to 12-23 KB and fragmented the heap.
// Constraints from the IDF: rx_ba_win <= 2 * static_rx_buf_num and rx_ba_win <= dynamic_rx_buf_num.
extern "C" esp_err_t __wrap_esp_wifi_init(const wifi_init_config_t* config) {
    wifi_init_config_t tuned = *config;
    constexpr int kStaticRxBufs  = 6;
    constexpr int kDynamicRxBufs = 12;
    constexpr int kRxBaWin       = 6;
    if (tuned.static_rx_buf_num > kStaticRxBufs)   tuned.static_rx_buf_num = kStaticRxBufs;
    if (tuned.dynamic_rx_buf_num > kDynamicRxBufs) tuned.dynamic_rx_buf_num = kDynamicRxBufs;
    if (tuned.rx_ba_win > kRxBaWin)                tuned.rx_ba_win = kRxBaWin;
    return __real_esp_wifi_init(&tuned);
}

void Esp32DevProfile::applyPowerQuirks() {
    // Disable brownout detector on classic ESP32 due to validated false-positive transient
    // voltage dips during HUB75 and Wi-Fi operation.
    WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);
}

void Esp32DevProfile::configureWifiTxPower() {
    // Cap Wi-Fi TX power to 17dBm to prevent instantaneous ~500mA RF surges on weak USB rails
    WiFi.setTxPower(WIFI_POWER_17dBm);
}

bool Esp32DevProfile::beginStorage() {
    m_storage.sdMounted = false;

    // 1. Release SD CS pin from any hardware peripheral mapping and ensure it is driven HIGH (deselected)
    pinMatrixOutDetach(SD_CS_PIN, false, false);
    pinMode(SD_CS_PIN, OUTPUT);
    digitalWrite(SD_CS_PIN, HIGH);

    // 2. Enable internal pull-up on MISO line to prevent floating state on passive microSD boards
    pinMode(VSPI_MISO, INPUT_PULLUP);

    // 3. Initialize VSPI bus without assigning a hardware SS pin so CS remains pure software GPIO for SdFat
    SPI.begin(VSPI_SCK, VSPI_MISO, VSPI_MOSI, -1);

    // 4. Send at least 74 clock cycles with CS=HIGH (SD spec requires >=74 cycles to switch from SD bus to SPI mode)
    SPI.beginTransaction(SPISettings(1000000, MSBFIRST, SPI_MODE0));
    for (int i = 0; i < 20; ++i) {
        SPI.transfer(0xFF);
    }
    SPI.endTransaction();
    digitalWrite(SD_CS_PIN, HIGH);
    delay(10);

    // 5. Auto-fallback frequency ladder: 25 -> 16 -> 10 -> 4 MHz with SHARED_SPI | USER_SPI_BEGIN.
    //    CRITICAL (greiman/SdFat#349): NEVER use DEDICATED_SPI on ESP32 Arduino 2.x with FreeRTOS
    //    multi-task SD access (Core 0 ArtWorker/WebServer + Core 1 GifEngine/AppRuntime): DEDICATED_SPI
    //    holds ESP32 HAL `SPI.beginTransaction()` (`spi->lock`) across calls, causing an immediate
    //    `SPI_MUTEX_UNLOCK()` FreeRTOS panic / reboot loop when another task accesses the SD card.
    const uint8_t freqs[] = {25, 16, 10, 4};
    for (uint8_t f : freqs) {
        SdSpiConfig spiConfig(SD_CS_PIN, SHARED_SPI | USER_SPI_BEGIN, SD_SCK_MHZ(f), &SPI);
        if (sd.begin(spiConfig)) {
            m_storage.sdMounted = true;
            m_storage.defaultSckMhz = f;
            if (f == 25) {
                LOGI("SD", "SD Card mounted successfully at %u MHz.", (unsigned)f);
            } else {
                LOGW("SD", "SD Card mounted at fallback frequency: %u MHz.", (unsigned)f);
            }
            return true;
        }
        delay(10);
    }

    LOGE("SD", "SD Card mount failed (code=0x%X, data=0x%X). Starting in Safe Mode (Flash defaults, Wi-Fi & WebServer active).",
         sd.sdErrorCode(), sd.sdErrorData());
    return false;
}

void Esp32DevProfile::endStorage() {
    sd.end();
    m_storage.sdMounted = false;
}

bool Esp32DevProfile::isStorageAvailable() const {
    return m_storage.sdMounted;
}

uint64_t Esp32DevProfile::getStorageTotalBytes() {
    if (!m_storage.sdMounted || !sd.vol()) return 0;
    uint32_t clusterCount = sd.vol()->clusterCount();
    uint32_t secPerCluster = sd.vol()->sectorsPerCluster();
    return (uint64_t)clusterCount * secPerCluster * 512ULL;
}

uint64_t Esp32DevProfile::getStorageFreeBytes() {
    if (!m_storage.sdMounted || !sd.vol()) return 0;
    uint32_t volFree = sd.vol()->freeClusterCount();
    uint32_t secPerCluster = sd.vol()->sectorsPerCluster();
    return (uint64_t)volFree * secPerCluster * 512ULL;
}

void Esp32DevProfile::populateMatrixPins(HUB75_I2S_CFG::i2s_pins& pins) {
    pins.r1 = MATRIX_R1_PIN;
    pins.g1 = MATRIX_G1_PIN;
    pins.b1 = MATRIX_B1_PIN;
    pins.r2 = MATRIX_R2_PIN;
    pins.g2 = MATRIX_G2_PIN;
    pins.b2 = MATRIX_B2_PIN;
    pins.a  = MATRIX_A_PIN;
    pins.b  = MATRIX_B_PIN;
    pins.c  = MATRIX_C_PIN;
    pins.d  = MATRIX_D_PIN;
    pins.e  = MATRIX_E_PIN;
    pins.lat = MATRIX_LAT_PIN;
    pins.oe  = MATRIX_OE_PIN;
    pins.clk = MATRIX_CLK_PIN;
}

#endif // HARDWARE_PROFILE_ESP32_DEV
