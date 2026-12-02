/**
 * @file qpainter.cpp
 * @brief QPainter implementation — framebuffer drawing
 */

#include "qpainter.h"
#include "font8x8.h"

QPainter::QPainter(uint32_t *framebuffer, int width, int height, int pitch)
    : m_fb(framebuffer)
    , m_width(width)
    , m_height(height)
    , m_pitch(pitch)
    , m_pitchPx(pitch / 4)     // pitch is in bytes, 4 bytes per pixel
    , m_color(COLOR_BLACK)
    , m_clipEnabled(false)
    , m_clipX(0), m_clipY(0), m_clipW(0), m_clipH(0)
    , m_clipDepth(0)
{
}

// ============================================================
//  Color
// ============================================================
void QPainter::setColor(uint32_t rgba) {
    m_color = rgba;
}

// ============================================================
//  Pixel
// ============================================================
void QPainter::drawPixel(int x, int y) {
    if (x < 0 || x >= m_width || y < 0 || y >= m_height) return;
    if (isClipped(x, y)) return;
    m_fb[(y - m_originY) * m_pitchPx + x] = m_color;
}

// ============================================================
//  Filled rectangle
// ============================================================
void QPainter::fillRect(int x, int y, int w, int h) {
    // Clamp to screen
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > m_width)  w = m_width  - x;
    if (y + h > m_height) h = m_height - y;
    if (m_clipEnabled) {
        int left = x > m_clipX ? x : m_clipX;
        int top = y > m_clipY ? y : m_clipY;
        int right = x + w < m_clipX + m_clipW ? x + w : m_clipX + m_clipW;
        int bottom = y + h < m_clipY + m_clipH ? y + h : m_clipY + m_clipH;
        x = left; y = top;
        w = right > left ? right - left : 0;
        h = bottom > top ? bottom - top : 0;
    }
    if (w <= 0 || h <= 0) return;

    for (int row = y; row < y + h; row++)
        for (int col = x; col < x + w; col++)
            m_fb[(row - m_originY) * m_pitchPx + col] = m_color;
}

// ============================================================
//  Outlined rectangle
// ============================================================
void QPainter::drawRect(int x, int y, int w, int h) {
    // Top and bottom edges
    for (int i = 0; i < w; i++) {
        drawPixel(x + i, y);
        drawPixel(x + i, y + h - 1);
    }
    // Left and right edges
    for (int i = 0; i < h; i++) {
        drawPixel(x, y + i);
        drawPixel(x + w - 1, y + i);
    }
}

// ============================================================
//  Line (Bresenham)
// ============================================================
void QPainter::drawLine(int x1, int y1, int x2, int y2) {
    int dx = x2 - x1;
    int dy = y2 - y1;
    int sx = (dx > 0) ? 1 : -1;
    int sy = (dy > 0) ? 1 : -1;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;

    int err = dx - dy;
    while (true) {
        drawPixel(x1, y1);
        if (x1 == x2 && y1 == y2) break;
        int e2 = err * 2;
        if (e2 > -dy) { err -= dy; x1 += sx; }
        if (e2 <  dx) { err += dx; y1 += sy; }
    }
}

// ============================================================
//  Text
// ============================================================
void QPainter::drawChar(int x, int y, char ch) {
    if (ch < 32 || ch > 126) return;
    const unsigned char *glyph = font8x8_data[(unsigned char)ch - 32];

    for (int row = 0; row < 8; row++) {
        unsigned char bits = glyph[row];
        for (int col = 0; col < 8; col++) {
            if (bits & (0x80 >> col)) {
                drawPixel(x + col, y + row);
            }
        }
    }
}

void QPainter::drawText(int x, int y, const char *text) {
    if (!text) return;
    int cx = x;
    while (*text) {
        if (*text == '\n') {
            cx = x;
            y += 8;
        } else {
            drawChar(cx, y, *text);
            cx += 8;  // 8px per character
        }
        text++;
    }
}

int QPainter::textWidth(const char *text) const {
    if (!text) return 0;
    int len = 0;
    while (*text++) len++;
    return len * 8;
}

// ============================================================
//  Full screen
// ============================================================
void QPainter::clear(uint32_t color) {
    uint32_t saved = m_color;
    m_color = color;
    fillRect(0, 0, m_width, m_height);
    m_color = saved;
}

// ============================================================
//  Clip
// ============================================================
void QPainter::setClipRect(int x, int y, int w, int h) {
    if (m_clipDepth < (int)(sizeof(m_clipStack) / sizeof(m_clipStack[0]))) {
        ClipState *saved = &m_clipStack[m_clipDepth++];
        saved->enabled = m_clipEnabled;
        saved->x = m_clipX; saved->y = m_clipY;
        saved->w = m_clipW; saved->h = m_clipH;
    }
    if (m_clipEnabled) {
        int left = x > m_clipX ? x : m_clipX;
        int top = y > m_clipY ? y : m_clipY;
        int rightA = x + w, rightB = m_clipX + m_clipW;
        int bottomA = y + h, bottomB = m_clipY + m_clipH;
        int right = rightA < rightB ? rightA : rightB;
        int bottom = bottomA < bottomB ? bottomA : bottomB;
        x = left; y = top;
        w = right > left ? right - left : 0;
        h = bottom > top ? bottom - top : 0;
    }
    m_clipEnabled = true;
    m_clipX = x; m_clipY = y; m_clipW = w; m_clipH = h;
}

void QPainter::clearClip() {
    if (m_clipDepth > 0) {
        const ClipState *saved = &m_clipStack[--m_clipDepth];
        m_clipEnabled = saved->enabled;
        m_clipX = saved->x; m_clipY = saved->y;
        m_clipW = saved->w; m_clipH = saved->h;
    } else {
        m_clipEnabled = false;
        m_clipX = m_clipY = m_clipW = m_clipH = 0;
    }
}

bool QPainter::isClipped(int x, int y) const {
    if (!m_clipEnabled) return false;
    return (x < m_clipX || x >= m_clipX + m_clipW ||
            y < m_clipY || y >= m_clipY + m_clipH);
}
