#include <Arduino.h>
#include "core/AppRuntime.h"
#include "hal/BoardProfile.h"
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"

#if !defined(PIO_UNIT_TESTING) && !defined(UNIT_TEST)
#if defined(AM_CAP_PSRAM_FEATURES) && AM_CAP_PSRAM_FEATURES
// Provide 12 KB loopTask stack headroom on ESP32-S3 (SD_MMC/FATFS/PNGdec during FrontendSync navigation).
SET_LOOP_TASK_STACK_SIZE(12 * 1024);
#endif
void setup() {
#if defined(HARDWARE_PROFILE_ESP32_DEV)
    WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);
#endif
    BoardProfile::current().applyPowerQuirks();
    app.initialize();
}

void loop() {
    app.update();
}
#endif

