#include "PokedexClock.h"

#if !defined(HARDWARE_PROFILE_ESP32_DEV)

#include "PokedexAssets.h"
#include "PokedexFont.h"
#include "ClockwiseScene.h"
#include "ClockFaceFont.h"
#include "ClockSpriteBank.h"
#include <stdio.h>
#include <time.h>

namespace ClockSpriteBank {
SpriteFrameRef pokedexClockGetSpriteRef(CameoSprite sprite, uint8_t frameIndex) {
    SpriteFrameRef ref;
    ref.maskColor = 0x0000;
    if (sprite == CameoSprite::PIKACHU) {
        static const uint16_t* const POKES[7] = { pokemon1, pokemon2, pokemon3, pokemon4, pokemon5, pokemon6, pokemon7 };
        ref.pixels565 = POKES[frameIndex % 7];
        ref.w = 16;
        ref.h = 16;
    }
    return ref;
}
} // namespace ClockSpriteBank

namespace {
// Colours and positions as they are in the original face.
constexpr uint16_t LIGHT_GREEN = 0x754d;
constexpr uint16_t DARK_GREEN  = 0x0264;
constexpr uint16_t DARK_BLUE   = 0x016D;
constexpr uint16_t LIGHT_BLUE  = 0x24fe;
constexpr uint16_t LIGHT_BLACK = 0x10c4;

const uint16_t* const CREATURES[] = { pokemon1, pokemon2, pokemon3, pokemon4,
                                      pokemon5, pokemon6, pokemon7 };
constexpr int CREATURE_COUNT = 7;
}  // namespace

PokedexClock::PokedexClock(IDrawingSurface* display, const EngineConfig* config)
    : ClockFace(display, config) {
    storedTime = { 0, 0, 0 };
}

void PokedexClock::draw(const TimeData& t) {
    storedTime = t;
}

void PokedexClock::drawFace(int w, int h) {
    using namespace ClockwiseScene;
    const int d = divisor(h);

    drawBackground(matrix, POKEDEX_BG, w, h);
    drawSprite(matrix, CREATURES[spriteIndex % CREATURE_COUNT], 16, 16, 8, 21, w, h, 0x0000);

    // Time, in the face's own font.
    matrix->setFont(&PKMN_RBYGSC4pt7b);
    matrix->setTextSize(1);
    char buf[8];
    snprintf(buf, sizeof(buf), "%d", storedTime.hours);
    matrix->setTextColor(0xFFFF);      // same here: the device's readout is 4 pt
    matrix->setCursor(mapX(35, w, h), mapY(22, h));
    matrix->print(buf);
    snprintf(buf, sizeof(buf), "%02d", storedTime.minutes);
    matrix->setCursor(mapX(46, w, h), mapY(30, h));
    matrix->print(buf);
    matrix->setFont(nullptr);

    // Weekday marker: two rows of four, as in the original.
    int wd = 0;
    {
        // Sunday = 0, matching the source face's weekday numbering.
        time_t nowT = time(nullptr);
        struct tm currentTime = {};
        if (nowT > 1600000000 && localtime_r(&nowT, &currentTime)) {
            wd = (currentTime.tm_wday >= 0 && currentTime.tm_wday <= 6) ? currentTime.tm_wday : 0;
        } else {
            wd = (storedTime.tm_wday <= 6) ? storedTime.tm_wday : 0;
        }
    }
    int x = 36 + ((wd > 3 ? (wd - 4) : wd) * 6);
    int y = 35 + (wd > 3 ? 5 : 0);
    matrix->fillRect(mapX(x, w, h), mapY(y, h), 5 / d ? 5 / d : 1, 4 / d ? 4 / d : 1, DARK_BLUE);

    // Seconds bar across the minute.
    if (storedTime.seconds == 0) {
        matrix->fillRect(mapX(9, w, h), mapY(53, h), 11 / d, 5 / d ? 5 / d : 1, LIGHT_GREEN);
    } else {
        int len = ((10 * storedTime.seconds) / 59) + 1;
        matrix->fillRect(mapX(9, w, h), mapY(53, h), (len / d) ? (len / d) : 1, 5 / d ? 5 / d : 1,
                         DARK_GREEN);
    }

    // Blinking lamp.
    uint16_t lamp = ((millis() / 500) & 1) ? 0x07FF : LIGHT_BLUE;
    matrix->fillRect(mapX(5, w, h), mapY(4, h), 2, 4 / d ? 4 / d : 1, lamp);
    matrix->fillRect(mapX(4, w, h), mapY(5, h), 4 / d ? 4 / d : 1, 2, lamp);
    (void)LIGHT_BLACK;
}

void PokedexClock::update() {
    if (!matrix) return;
    const int w = matrix->width();
    const int h = matrix->height();


    if (lastMinute != storedTime.minutes) {
        lastMinute = storedTime.minutes;
        spriteIndex = (uint8_t)(millis() % CREATURE_COUNT);   // a different creature each minute
        m_dirty = 2;
    }
    if (lastSecond != storedTime.seconds) {   // the bar and the lamp move every second
        lastSecond = storedTime.seconds;
        m_dirty = 2;
    }
    if (consumeExternalDraw() && m_dirty < 2) m_dirty = 2;
    if (m_dirty == 0) { m_hasFrame = false; return; }
    m_dirty--;
    m_hasFrame = true;

    drawFace(w, h);
}

void PokedexClock::onDisplayGeometryChanged(const DisplayGeometry& geometry) {
    m_dirty = 2;
    lastMinute = -1;
    lastSecond = -1;
}

#endif // !HARDWARE_PROFILE_ESP32_DEV

