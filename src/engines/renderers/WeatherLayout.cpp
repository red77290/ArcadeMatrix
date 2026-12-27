#include "WeatherLayout.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../../core/drawing/IDrawingSurface.h"
#include "WeatherIcon.h"

namespace weather_layout {

namespace {

// Adafruit GFX draws the built-in font's degree glyph (CP437 0xF8) for 0xF7 while CP437 mode is off.
constexpr char kDegree = (char)0xF7;

int textW(const char* t, int size) {
    size_t n = strlen(t);
    return n ? (int)n * 6 * size - size : 0;
}

void cut(char* t, int maxChars) {
    if ((int)strlen(t) > maxChars) {
        if (maxChars > 3) t[maxChars - 1] = '.';
        t[maxChars] = '\0';
    }
}

/// Long text when it fits `w`, else the short one, else the short one cut ("Partl." style).
void fitText(const char* longText, const char* shortText, int w, int size, char* out, size_t cap) {
    if (longText[0] && textW(longText, size) <= w) { strlcpy(out, longText, cap); return; }
    strlcpy(out, shortText[0] ? shortText : longText, cap);
    int maxChars = (w + size) / (6 * size);
    if (maxChars < 1) maxChars = 1;
    if ((size_t)maxChars < cap) cut(out, maxChars);
}

void printAt(IDrawingSurface* m, int x, int y, const char* t, uint16_t c) {
    m->setTextColor(c);
    m->setCursor(x, y);
    m->print(t);
}

void printCentered(IDrawingSurface* m, int areaX, int areaW, int y, int size, const char* t, uint16_t c) {
    printAt(m, areaX + (areaW - textW(t, size)) / 2, y, t, c);
}

void printShadowed(IDrawingSurface* m, int x, int y, const char* t, uint16_t c, uint16_t shadow) {
    printAt(m, x + 1, y + 1, t, shadow);
    printAt(m, x, y, t, c);
}

}  // namespace

void setRange(Page& p, float low, float high, bool fahrenheit) {
    const char unit = fahrenheit ? 'F' : 'C';
    p.fahrenheit = fahrenheit;
    p.topIsHigh = fahrenheit;
    snprintf(p.top, sizeof(p.top), "%ld%c%c", lroundf(fahrenheit ? high : low), kDegree, unit);
    snprintf(p.bottom, sizeof(p.bottom), "%ld%c%c", lroundf(fahrenheit ? low : high), kDegree, unit);
}

void draw(IDrawingSurface* m, const Page& p, int ox, int oy, uint16_t shadow) {
    if (!m) return;
    m->setFont(nullptr);
    m->cp437(false);   // the degree byte relies on it (another engine may have left it on)
    m->setTextWrap(false);

    const int mw = m->width(), mh = m->height();
    const uint16_t white = m->color565(255, 255, 255);
    const uint16_t cyan = m->color565(120, 200, 255);       // the low
    const uint16_t orange = m->color565(255, 150, 50);      // the high
    const uint16_t colorLabel = m->color565(180, 180, 255);
    const uint16_t colorDesc = m->color565(210, 210, 210);
    const uint16_t topColor = p.isNow ? white : (p.topIsHigh ? orange : cyan);
    const uint16_t bottomColor = p.isNow ? colorDesc : (p.topIsHigh ? cyan : orange);
    const char* icon = p.icon ? p.icon : "";

    const bool wide = mw >= 256 && mh >= 64;
    const bool mid = !wide && mw >= 128 && mh <= 32;
    const bool mid64 = !wide && mw >= 128 && mh >= 64;
    if (mid64) {
        // 128x64 (and vertically centred on 128x128): double-size icon on the left; day and the
        // two temperatures stacked in the right column; condition (or now line 2) along the bottom.
        const int baseY = (mh - 64) / 2 + oy;
        const int iconX = 4 + ox;
        WeatherIcon::draw(m, icon, iconX, 4 + baseY, 2);
        const int colX = iconX + 48 + 4;
        const int colW = mw - 4 + ox - colX;
        char text[40];
        m->setTextSize(1);
        fitText(p.labelLong, p.label, colW, 1, text, sizeof(text));
        printCentered(m, colX, colW, 4 + baseY, 1, text, colorLabel);

        const int ts = (textW(p.top, 2) <= colW && (p.isNow || textW(p.bottom, 2) <= colW)) ? 2 : 1;
        m->setTextSize(ts);
        if (p.isNow) {
            printShadowed(m, colX + (colW - textW(p.top, ts)) / 2, 24 + baseY, p.top, topColor, shadow);
        } else {
            printShadowed(m, colX + (colW - textW(p.top, ts)) / 2, 16 + baseY, p.top, topColor, shadow);
            printShadowed(m, colX + (colW - textW(p.bottom, ts)) / 2, 34 + baseY, p.bottom, bottomColor, shadow);
        }

        m->setTextSize(1);
        if (p.isNow) fitText(p.bottom, p.bottomShort, mw - 4, 1, text, sizeof(text));
        else fitText(p.descLong, p.desc, mw - 4, 1, text, sizeof(text));
        printCentered(m, ox, mw, 55 + baseY, 1, text, colorDesc);
        return;
    }
    if (wide || mid) {
        const int s = wide ? 2 : 1;
        const int margin = wide ? 8 : 4;
        const int iconX = margin + ox;
        WeatherIcon::draw(m, icon, iconX, (mh - 24 * s) / 2 + oy, s);
        const int row1 = (wide ? 10 : 4) + oy;
        const int row2 = (wide ? 38 : 18) + oy;
        const int rightEdge = mw - margin + ox;
        const int midX = iconX + 24 * s + margin;

        // A now page's second line must start at or after the label column, else its short form.
        const char* bottom = p.bottom;
        if (p.isNow && p.bottomShort[0] && rightEdge - textW(p.bottom, s) < midX) bottom = p.bottomShort;

        m->setTextSize(s);
        printShadowed(m, rightEdge - textW(p.top, s), row1, p.top, topColor, shadow);
        printShadowed(m, rightEdge - textW(bottom, s), row2, bottom, bottomColor, shadow);

        // The widest temperature sets the middle column (on a now page only the reading does).
        const int tempW = p.isNow ? textW(p.top, s)
                                  : (textW(p.top, s) > textW(bottom, s) ? textW(p.top, s) : textW(bottom, s));
        const int midW = rightEdge - tempW - margin - midX;
        char text[40];
        if (wide) {
            strlcpy(text, (p.labelLong[0] && textW(p.labelLong, 2) <= midW) ? p.labelLong : p.label, sizeof(text));
            m->setTextSize(2);
            printAt(m, midX, row1, text, colorLabel);
            if (!p.isNow && (p.descLong[0] || p.desc[0])) {
                const char* desc = p.descLong[0] ? p.descLong : p.desc;
                int size = textW(desc, 2) <= midW ? 2 : 1;
                if (size == 1 && textW(desc, 1) > midW) desc = p.desc;   // last resort: short form
                m->setTextSize(size);
                printAt(m, midX, size == 2 ? row2 : row2 + 4, desc, colorDesc);
            }
        } else {
            fitText(p.labelLong, p.label, midW, 1, text, sizeof(text));
            printAt(m, midX, row1, text, colorLabel);
            if (!p.isNow && (p.descLong[0] || p.desc[0])) {
                fitText(p.descLong, p.desc, midW, 1, text, sizeof(text));
                printAt(m, midX, row2, text, colorDesc);
            }
        }
        return;
    }

    m->setTextSize(1);
    if (mw <= 64 && mh <= 32) {
        // 64x32: label, both temperatures on one line, condition.
        const int iconX = 2 + ox;
        WeatherIcon::draw(m, icon, iconX, (mh - 24) / 2 + oy, 1);
        const int rightX = iconX + 26;
        const int maxChars = (mw - rightX - 1) / 6 > 1 ? (mw - rightX - 1) / 6 : 1;
        printAt(m, rightX, 2 + oy, p.label, colorLabel);
        printAt(m, rightX, 11 + oy, p.top, topColor);
        if (!p.isNow) {
            printAt(m, rightX + (int)strlen(p.top) * 6 + 2, 11 + oy, p.bottom, bottomColor);
        }
        char text[40];
        strlcpy(text, p.isNow ? (p.bottomShort[0] ? p.bottomShort : p.bottom) : p.desc, sizeof(text));
        cut(text, maxChars);
        printAt(m, rightX, 21 + oy, text, colorDesc);
        return;
    }

    // Square / vertical panels (64x64, 32x64): everything centred in a column. Each text line has
    // the full width, so the unabbreviated day and condition are used whenever they fit.
    WeatherIcon::draw(m, icon, (mw - 24) / 2 + ox, 14 + oy, 1);
    char text[40];
    fitText(p.labelLong, p.label, mw - 2, 1, text, sizeof(text));
    printCentered(m, ox, mw, 3 + oy, 1, text, colorLabel);
    if (p.isNow) fitText(p.bottom, p.bottomShort, mw - 2, 1, text, sizeof(text));
    else fitText(p.descLong, p.desc, mw - 2, 1, text, sizeof(text));
    printCentered(m, ox, mw, 40 + oy, 1, text, colorDesc);
    printCentered(m, ox, mw, 49 + oy, 1, p.top, topColor);
    if (!p.isNow) {
        printCentered(m, ox, mw, 57 + oy, 1, p.bottom, bottomColor);
    }
}

}  // namespace weather_layout
