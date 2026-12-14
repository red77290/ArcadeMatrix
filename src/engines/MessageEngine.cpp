#include "MessageEngine.h"
#include "../core/drawing/ArcadeFallbackBannerStyle.h"
#include "../core/drawing/MarqueeFitGeometry.h"
#include "fonts/ArcadeFonts.h"

#ifndef pgm_read_byte
#define pgm_read_byte(addr) (*(reinterpret_cast<const uint8_t*>(addr)))
#endif
#ifndef pgm_read_word
#define pgm_read_word(addr) (*(reinterpret_cast<const uint16_t*>(addr)))
#endif

MessageEngine::MessageEngine() : active(false), customFont(nullptr) {}

void MessageEngine::setCustomFont(GFXfont* font) {
    customFont = font;
    m_renderFont = font;
}

EngineError MessageEngine::initialize(EngineContext* context, const EngineConfig* engineConfig) {
    if (context) matrixDisplay = context->getSurface();
    if (engineConfig) onConfigChanged(engineConfig);
    return EngineError::OK;
}

void MessageEngine::activate() {
    if (m_customAmfPath.length() > 0 && customFont == nullptr) {
        if (fontLoader.loadFromSD(m_customAmfPath.c_str())) {
            customFont = fontLoader.getFont();
        }
    }
    if (m_arcade3dStyle) {
        active = true;
        startTime = millis();
        lastUpdate = millis();
        int matrixW = matrixDisplay ? matrixDisplay->width() : 128;
        int matrixH = matrixDisplay ? matrixDisplay->height() : 32;
        m_lastSurfaceW = matrixW;
        m_lastSurfaceH = matrixH;
        m_configuredDir = ScrollDir::STATIC;
        measureCurrentMessage(matrixW, matrixH);
        return;
    }
    const bool preserveSyncLock = m_sync8BitLock;
    active = true;
    startTime = millis();
    lastUpdate = millis();
    displayMessage(currentMsg);
    m_sync8BitLock = preserveSyncLock;
}

void MessageEngine::deactivate() {
    // drop any message still parked for the render core, otherwise update() would re-activate us right after
    portENTER_CRITICAL(&pendingMux);
    pendingFlag = false;
    portEXIT_CRITICAL(&pendingMux);
    active = false;
    m_arcade3dStyle = false;
    m_sync8BitLock = false;
    if (m_customAmfPath.length() > 0) {
        fontLoader.unload();
        customFont = nullptr;
        m_renderFont = nullptr;
    }
}

void MessageEngine::resume() {
    lastUpdate = millis();
}

MessageEngine::ScrollDir MessageEngine::parseScrollDir(const String& dir) {
    if (dir.equalsIgnoreCase("rtl") || dir.equalsIgnoreCase("left")) return ScrollDir::RTL;
    if (dir.equalsIgnoreCase("ltr") || dir.equalsIgnoreCase("right")) return ScrollDir::LTR;
    if (dir.equalsIgnoreCase("ttb") || dir.equalsIgnoreCase("down")) return ScrollDir::TTB;
    if (dir.equalsIgnoreCase("btt") || dir.equalsIgnoreCase("up")) return ScrollDir::BTT;
    return ScrollDir::STATIC;
}

void MessageEngine::onConfigChanged(const EngineConfig* config) {
    if (config) {
        currentMsg.text = config->getString("text", "ArcadeMatrix");
        
        String colorStr = config->getString("color", "#ffffff");
        if (colorStr.startsWith("#")) colorStr = colorStr.substring(1);
        long val = strtol(colorStr.c_str(), NULL, 16);
        currentMsg.color = ((val >> 16) & 0xFF) << 11 | ((val >> 8) & 0xFF) << 5 | (val & 0xFF);
        
        currentMsg.size = config->getInt("size", 1);
        currentMsg.direction = config->getString("direction", "rtl");
        currentMsg.speed = config->getInt("speed", 50);
        currentMsg.timeoutSeconds = 0; // Infinite timeout when rotating
        
        // Font loading logic
        String fontSetting = config->getString("font", "Default");
        if (fontSetting.isEmpty() || fontSetting.equalsIgnoreCase("Default")) {
            fontSetting = config->getString("font_path", "");
        }

        m_customAmfPath = "";
        if (fontSetting.equalsIgnoreCase("PressStart2P")) {
            fontLoader.unload();
            customFont = (GFXfont*)&PressStart2P9pt7b;
        } else if (fontSetting.equalsIgnoreCase("namco")) {
            fontLoader.unload();
            customFont = (GFXfont*)&namco__9pt7b;
        } else if (fontSetting.equalsIgnoreCase("FreeSansBold")) {
            fontLoader.unload();
            customFont = (GFXfont*)&FreeSansBold9pt7b;
        } else if (fontSetting.equalsIgnoreCase("FreeMonoBold")) {
            fontLoader.unload();
            customFont = (GFXfont*)&FreeMonoBold9pt7b;
        } else if (fontSetting.equalsIgnoreCase("RetroGaming")) {
            fontLoader.unload();
            customFont = (GFXfont*)&Retro_Gaming9pt7b;
        } else if (fontSetting.endsWith(".amf") || fontSetting.startsWith("/")) {
            m_customAmfPath = fontSetting;
            if (active && fontLoader.loadFromSD(fontSetting.c_str())) {
                customFont = fontLoader.getFont();
            } else {
                fontLoader.unload();
                customFont = nullptr;
            }
        } else {
            fontLoader.unload();
            customFont = nullptr;
        }

        displayMessage(currentMsg);
    }
}

void MessageEngine::measureCurrentMessage(int matrixW, int matrixH) {
    if (m_arcade3dStyle) {
        const core::drawing::ArcadeBannerMetrics m =
            core::drawing::computeArcadeBannerMetrics(matrixW, matrixH);
        m_arcadeFont = m.use12ptFont ? &PressStart2P12pt7b : &PressStart2P9pt7b;
        m_arcadeScale = m.scale;
        m_arcadeDepth = m.extrudeDepth;
        m_arcadeRailThickness = m.railThickness;
        currentMsg.speed = m.scrollSpeedMs;
        m_renderFont = nullptr;

        int penX = 0;
        int minX = 32767;
        int maxX = -32768;
        int minY = 32767;
        int maxY = -32768;
        bool hasGlyphPixels = false;

        const uint16_t first = pgm_read_word(&m_arcadeFont->first);
        const uint16_t last = pgm_read_word(&m_arcadeFont->last);
        const GFXglyph* glyphs = m_arcadeFont->glyph;
        const char* s = currentMsg.text.c_str();

        for (size_t i = 0U; s[i] != '\0'; ++i) {
            uint8_t c = static_cast<uint8_t>(s[i]);
            if (c < first || c > last) {
                c = (first <= ' ' && ' ' <= last) ? static_cast<uint8_t>(' ') : static_cast<uint8_t>(first);
            }
            const GFXglyph* g = &glyphs[c - first];
            const uint8_t gw = pgm_read_byte(&g->width);
            const uint8_t gh = pgm_read_byte(&g->height);
            const uint8_t xAdv = pgm_read_byte(&g->xAdvance);
            const int8_t xo = static_cast<int8_t>(pgm_read_byte(&g->xOffset));
            const int8_t yo = static_cast<int8_t>(pgm_read_byte(&g->yOffset));
            if (c != ' ' && gw > 0U && gh > 0U) {
                const int gx0 = penX + static_cast<int>(xo) * static_cast<int>(m_arcadeScale);
                const int gx1 = gx0 + static_cast<int>(gw) * static_cast<int>(m_arcadeScale);
                const int gy0 = static_cast<int>(yo) * static_cast<int>(m_arcadeScale);
                const int gy1 = gy0 + static_cast<int>(gh) * static_cast<int>(m_arcadeScale);
                if (gx0 < minX) minX = gx0;
                if (gx1 > maxX) maxX = gx1;
                if (gy0 < minY) minY = gy0;
                if (gy1 > maxY) maxY = gy1;
                hasGlyphPixels = true;
            }
            penX += static_cast<int>(xAdv) * static_cast<int>(m_arcadeScale);
        }

        if (hasGlyphPixels) {
            m_boundsX1 = minX;
            m_boundsY1 = minY;
            textWidth = (maxX - minX) + static_cast<int>(m_arcadeDepth);
            textHeight = (maxY - minY) + static_cast<int>(m_arcadeDepth);
        } else {
            m_boundsX1 = 0;
            m_boundsY1 = 0;
            textWidth = 0;
            textHeight = 0;
        }

        const int margin = (matrixW >= 64) ? 4 : 2;
        m_effectiveDir = (textWidth > (matrixW - margin)) ? ScrollDir::RTL : ScrollDir::STATIC;

        int centeredX = 0;
        int centeredY = 0;
        core::drawing::computeTextVisualCenter(
            matrixW, matrixH, m_boundsX1, m_boundsY1, textWidth, textHeight, currentMsg.offsetY,
            centeredX, centeredY
        );
        cursorX = (m_effectiveDir == ScrollDir::RTL) ? static_cast<float>(matrixW - m_boundsX1) : static_cast<float>(centeredX);
        cursorY = static_cast<float>(centeredY);
        return;
    }

    const int sz = (currentMsg.size > 0) ? (int)currentMsg.size : 1;
    m_renderFont = customFont;

    auto measureDefaultFont = [&]() {
        const int len = (int)currentMsg.text.length();
        m_boundsX1 = 0;
        m_boundsY1 = 0;
        textWidth = (len > 0) ? ((len * 6 - 1) * sz) : 0;
        textHeight = 7 * sz;
    };

    if (m_renderFont != nullptr && matrixDisplay != nullptr) {
        int16_t x1 = 0, y1 = 0;
        uint16_t w = 0, h = 0;
        matrixDisplay->setFont(m_renderFont);
        matrixDisplay->setTextSize(sz);
        matrixDisplay->getTextBounds(currentMsg.text.c_str(), 0, 0, &x1, &y1, &w, &h);
        m_boundsX1 = x1;
        m_boundsY1 = y1;
        textWidth = (int)w;
        textHeight = (int)h;

        // If static text overflows display width with custom font, fall back to built-in 5x7 for THIS message
        // without permanently destroying `customFont` for subsequent shorter messages.
        if (m_configuredDir == ScrollDir::STATIC && textWidth > matrixW) {
            m_renderFont = nullptr;
            measureDefaultFont();
        }
    } else {
        m_renderFont = nullptr;
        measureDefaultFont();
    }

    // If static text still exceeds display width (e.g. 64x32 or rotated portrait matrix), auto-switch to scrolling
    m_effectiveDir = (m_configuredDir == ScrollDir::STATIC && textWidth > matrixW)
        ? ScrollDir::RTL
        : m_configuredDir;

    int centeredX = 0;
    int centeredY = 0;
    core::drawing::computeTextVisualCenter(
        matrixW, matrixH, m_boundsX1, m_boundsY1, textWidth, textHeight, currentMsg.offsetY,
        centeredX, centeredY
    );

    if (m_effectiveDir == ScrollDir::RTL) {
        cursorX = (float)(matrixW - m_boundsX1);
        cursorY = (float)centeredY;
    } else if (m_effectiveDir == ScrollDir::LTR) {
        cursorX = (float)(-textWidth - m_boundsX1);
        cursorY = (float)centeredY;
    } else if (m_effectiveDir == ScrollDir::TTB) {
        cursorX = (float)centeredX;
        cursorY = (float)(-textHeight - m_boundsY1);
    } else if (m_effectiveDir == ScrollDir::BTT) {
        cursorX = (float)centeredX;
        cursorY = (float)(matrixH - m_boundsY1);
    } else {
        cursorX = (float)centeredX;
        cursorY = (float)centeredY;
    }
}

void MessageEngine::displayMessage(const MessageConfig& config) {
    m_arcade3dStyle = false;
    m_sync8BitLock = false;
    currentMsg = config;
    if (currentMsg.size == 0) currentMsg.size = 1;
    active = true;
    startTime = millis();
    lastUpdate = millis();

    int matrixW = matrixDisplay ? matrixDisplay->width() : 128;
    int matrixH = matrixDisplay ? matrixDisplay->height() : 64;
    m_lastSurfaceW = matrixW;
    m_lastSurfaceH = matrixH;
    m_configuredDir = parseScrollDir(currentMsg.direction);
    measureCurrentMessage(matrixW, matrixH);
}

void MessageEngine::displaySyncWaitingMessage(const MessageConfig& config) {
    displayMessage(config);
    m_sync8BitLock = true;
    m_needsPipelineReeval = true;
}

void MessageEngine::displayArcadeMarquee(const String& text, unsigned long timeoutSeconds) {
    char cleanBuf[128];
    const size_t len = core::drawing::normalizeArcadeBannerTitle(text.c_str(), cleanBuf, sizeof(cleanBuf));
    currentMsg.text = (len > 0U) ? String(cleanBuf) : String("UNKNOWN");
    currentMsg.color = core::drawing::ArcadeBannerPalette565::topGold();
    currentMsg.size = 1;
    currentMsg.direction = "none";
    currentMsg.speed = 24;
    currentMsg.timeoutSeconds = timeoutSeconds;
    currentMsg.offsetY = 0;

    m_needsPipelineReeval = true;
    m_arcade3dStyle = true;
    m_sync8BitLock = false;
    active = true;
    startTime = millis();
    lastUpdate = millis();

    int matrixW = matrixDisplay ? matrixDisplay->width() : 128;
    int matrixH = matrixDisplay ? matrixDisplay->height() : 32;
    m_lastSurfaceW = matrixW;
    m_lastSurfaceH = matrixH;
    m_configuredDir = ScrollDir::STATIC;
    measureCurrentMessage(matrixW, matrixH);
}

void MessageEngine::queueMessage(const MessageConfig& config) {
    portENTER_CRITICAL(&pendingMux);
    pendingMsg = config;
    pendingFlag = true;
    portEXIT_CRITICAL(&pendingMux);
    active = true;   // so the arbiter routes the display to us; the text itself is applied on the render core
}

void MessageEngine::update(EngineContext* context) {
    if (pendingFlag) {
        MessageConfig cfg;
        portENTER_CRITICAL(&pendingMux);
        cfg = pendingMsg;
        pendingFlag = false;
        portEXIT_CRITICAL(&pendingMux);
        displayMessage(cfg);
    }
    if (!active) return;
    
    auto* matrix = context ? context->getSurface() : nullptr;
    if (!matrix) return;
    matrixDisplay = matrix;

    const int curW = matrix->width();
    const int curH = matrix->height();
    if (curW != m_lastSurfaceW || curH != m_lastSurfaceH) {
        m_lastSurfaceW = curW;
        m_lastSurfaceH = curH;
        measureCurrentMessage(curW, curH);
    }

    if (currentMsg.timeoutSeconds > 0 && millis() - startTime > (currentMsg.timeoutSeconds * 1000)) {
        active = false;
        return;
    }

    int centeredX = 0;
    int centeredY = 0;
    core::drawing::computeTextVisualCenter(
        curW, curH, m_boundsX1, m_boundsY1, textWidth, textHeight, currentMsg.offsetY,
        centeredX, centeredY
    );

    if (m_effectiveDir == ScrollDir::STATIC) {
        cursorX = (float)centeredX;
        cursorY = (float)centeredY;
        lastUpdate = millis();
        return;
    }
    
    uint32_t now = millis();
    float dt = (float)(now - lastUpdate);
    lastUpdate = now;
    if (dt > 100.0f) dt = 16.6f; // Clamped to prevent jumps on pause or stall
    if (dt <= 0.0f) return;

    float speedMs = (float)max(1, currentMsg.speed);
    float movePx = dt / speedMs;

    if (m_effectiveDir == ScrollDir::RTL) {
        cursorX -= movePx;
        if ((cursorX + (float)m_boundsX1 + (float)textWidth) < 0.0f) cursorX = (float)(curW - m_boundsX1);
        cursorY = (float)centeredY;
    } else if (m_effectiveDir == ScrollDir::LTR) {
        cursorX += movePx;
        if ((cursorX + (float)m_boundsX1) > (float)curW) cursorX = (float)(-textWidth - m_boundsX1);
        cursorY = (float)centeredY;
    } else if (m_effectiveDir == ScrollDir::TTB) {
        cursorY += movePx;
        if ((cursorY + (float)m_boundsY1) > (float)curH) cursorY = (float)(-textHeight - m_boundsY1);
        cursorX = (float)centeredX;
    } else if (m_effectiveDir == ScrollDir::BTT) {
        cursorY -= movePx;
        if ((cursorY + (float)m_boundsY1 + (float)textHeight) < 0.0f) cursorY = (float)(curH - m_boundsY1);
        cursorX = (float)centeredX;
    }
}

void MessageEngine::drawArcadeGfxTextPass(
    IDrawingSurface* matrix,
    const GFXfont* font,
    int scale,
    int baseX,
    int baseY,
    int faceTopY,
    int faceH,
    int offsetX,
    int offsetY,
    bool bicolorFace,
    uint16_t solidColor
) {
    if (!matrix || !font || scale <= 0) return;
    const int surfW = matrix->width();
    const int surfH = matrix->height();
    const uint16_t first = pgm_read_word(&font->first);
    const uint16_t last = pgm_read_word(&font->last);
    const GFXglyph* glyphs = font->glyph;
    const uint8_t* bitmap = font->bitmap;
    const char* s = currentMsg.text.c_str();

    int penX = baseX + offsetX;
    const int penY = baseY + offsetY;

    for (size_t i = 0U; s[i] != '\0'; ++i) {
        uint8_t c = static_cast<uint8_t>(s[i]);
        if (c < first || c > last) {
            c = (first <= ' ' && ' ' <= last) ? static_cast<uint8_t>(' ') : static_cast<uint8_t>(first);
        }
        const GFXglyph* g = &glyphs[c - first];
        const uint8_t xAdv = pgm_read_byte(&g->xAdvance);
        const int advPx = static_cast<int>(xAdv) * scale;

        if (c != ' ') {
            const uint8_t gw = pgm_read_byte(&g->width);
            const uint8_t gh = pgm_read_byte(&g->height);
            const int8_t xo = static_cast<int8_t>(pgm_read_byte(&g->xOffset));
            const int8_t yo = static_cast<int8_t>(pgm_read_byte(&g->yOffset));
            const int gx0 = penX + static_cast<int>(xo) * scale;
            const int gx1 = gx0 + static_cast<int>(gw) * scale;

            // Fast horizontal cull: skip glyphs completely off-screen
            if (gw > 0U && gh > 0U && gx1 > 0 && gx0 < surfW) {
                uint16_t bo = pgm_read_word(&g->bitmapOffset);
                uint8_t bit = 0U;
                uint8_t bits = 0U;
                const int gy0 = penY + static_cast<int>(yo) * scale;

                for (uint8_t yy = 0U; yy < gh; ++yy) {
                    const int pyBase = gy0 + static_cast<int>(yy) * scale;
                    for (uint8_t xx = 0U; xx < gw; ++xx) {
                        if ((bit++ & 7U) == 0U) {
                            bits = pgm_read_byte(&bitmap[bo++]);
                        }
                        if (bits & 0x80U) {
                            const int px0 = gx0 + static_cast<int>(xx) * scale;
                            int cx0 = px0;
                            int cx1 = px0 + scale;
                            if (cx0 < 0) cx0 = 0;
                            if (cx1 > surfW) cx1 = surfW;
                            if (cx1 > cx0) {
                                for (int sy = 0; sy < scale; ++sy) {
                                    const int py = pyBase + sy;
                                    if (py >= 0 && py < surfH) {
                                        const uint16_t col = bicolorFace
                                            ? core::drawing::pickArcadeFaceColor565(py - faceTopY, faceH)
                                            : solidColor;
                                        if (cx1 - cx0 == 1) {
                                            matrix->drawPixel(static_cast<int16_t>(cx0), static_cast<int16_t>(py), col);
                                        } else {
                                            matrix->drawFastHLine(
                                                static_cast<int16_t>(cx0),
                                                static_cast<int16_t>(py),
                                                static_cast<int16_t>(cx1 - cx0),
                                                col
                                            );
                                        }
                                    }
                                }
                            }
                        }
                        bits <<= 1;
                    }
                }
            }
        }
        penX += advPx;
        if (penX >= surfW) break;
    }
}

void MessageEngine::renderArcade3dMarquee(IDrawingSurface* matrix) {
    matrix->clear(0);
    if (!m_arcadeFont || currentMsg.text.length() == 0) return;

    const int surfW = matrix->width();
    const int surfH = matrix->height();
    const int baseX = static_cast<int>(roundf(cursorX));
    const int baseY = static_cast<int>(roundf(cursorY));
    const int depth = static_cast<int>(m_arcadeDepth);
    const int faceTopY = baseY + m_boundsY1;
    const int faceH = (textHeight > depth) ? (textHeight - depth) : textHeight;

    // Top & bottom arcade marquee framing rails
    if (m_arcadeRailThickness > 0U && surfW > 0 && surfH >= 24) {
        const uint16_t railCol = core::drawing::ArcadeBannerPalette565::railAccent();
        const int railH = static_cast<int>(m_arcadeRailThickness);
        int topRailY = 0;
        int botRailY = surfH - railH;
        if (surfH > 64) {
            topRailY = faceTopY - 6 - railH;
            if (topRailY < 0) topRailY = 0;
            botRailY = faceTopY + textHeight + 5;
            if (botRailY + railH > surfH) botRailY = surfH - railH;
        }
        for (int r = 0; r < railH; ++r) {
            matrix->drawFastHLine(0, static_cast<int16_t>(topRailY + r), static_cast<int16_t>(surfW), railCol);
            matrix->drawFastHLine(0, static_cast<int16_t>(botRailY + r), static_cast<int16_t>(surfW), railCol);
        }
    }

    // Pass 1: Stepped 3D crimson/ruby diagonal extrusion behind the letters
    for (int d = depth; d >= 1; --d) {
        const uint16_t extrudeCol = (d == depth && depth >= 2)
            ? core::drawing::ArcadeBannerPalette565::extrudeFar()
            : core::drawing::ArcadeBannerPalette565::extrudeMid();
        drawArcadeGfxTextPass(
            matrix, m_arcadeFont, static_cast<int>(m_arcadeScale),
            baseX, baseY, faceTopY, faceH,
            d, d, false, extrudeCol
        );
    }

    // Pass 2: Crisp bi-color metallic gold-top / fiery orange-red-bottom face
    drawArcadeGfxTextPass(
        matrix, m_arcadeFont, static_cast<int>(m_arcadeScale),
        baseX, baseY, faceTopY, faceH,
        0, 0, true, core::drawing::ArcadeBannerPalette565::topGold()
    );
}

void MessageEngine::render(EngineContext* context) {
    if (!active) return;
    auto* matrix = context ? context->getSurface() : nullptr;
    if (!matrix) return;

    if (m_arcade3dStyle) {
        renderArcade3dMarquee(matrix);
        return;
    }

    matrix->fillScreen(0);
    matrix->setFont(m_renderFont);
    matrix->setTextSize(currentMsg.size > 0 ? currentMsg.size : 1);
    matrix->setTextColor(currentMsg.color);
    matrix->setCursor((int16_t)roundf(cursorX), (int16_t)roundf(cursorY));
    matrix->print(currentMsg.text);
}

EngineDescriptor MessageEngineDescriptorHandler::getDescriptor() const {
    EngineDescriptor desc_msg;
    desc_msg.metadata = {"message", "Message", "display", FIRMWARE_VERSION};
    desc_msg.capabilities.realtime = true;
    desc_msg.requirements.targetFps = 60;
    desc_msg.requirements.prefersDoubleBuffer = true;
    desc_msg.requirements.supportsSingleBuffer = true;
    desc_msg.requirements.internalPersistentBytes = 5000;
    desc_msg.schema.fields = {
        ConfigField("text", ConfigType::STRING, "Message Text", "Text banner or message to display", "ArcadeMatrix", true, "", "", "", "", "", false, "", ValidationPolicy::Accept),
        ConfigField("color", ConfigType::COLOR, "Text Color", "Hex color code (#RRGGBB)", "#ffffff", false, "", "", "", "", "", false, "", ValidationPolicy::Accept),
        ConfigField("size", ConfigType::INTEGER, "Font Size", "Text scale multiplier", "1", false, "1", "4", "1", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("direction", ConfigType::ENUM, "Direction", "Scroll direction or static", "rtl", false, "", "", "", "rtl,ltr,ttb,btt,static", "", false, "", ValidationPolicy::FallbackDefault),
        ConfigField("speed", ConfigType::INTEGER, "Speed (ms)", "Scroll delay per step (lower is faster)", "50", false, "10", "200", "5", "", "", false, "", ValidationPolicy::Clamp),
        ConfigField("font", ConfigType::ENUM, "Font", "Display typeface", "Default", false, "", "", "", "", "/api/fonts", false, "", ValidationPolicy::FallbackDefault)
    };
    desc_msg.factory = []() { return std::unique_ptr<IEngine>(new MessageEngine()); };
    return desc_msg;
}

