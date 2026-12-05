/**
 * @file qdesktopwindow.cpp
 * @brief QDesktopWindow implementation
 */
#include "qdesktopwindow.h"
#include "qpainter.h"

QDesktopWindow::QDesktopWindow(QWidget *parent, const char *name, const char *title)
    : QWidget(parent, name)
{
    m_title = nullptr;
    m_content = nullptr;
    m_focused = false;
    m_maximized = false;
    m_restoreX = m_restoreY = 0;
    m_restoreW = m_restoreH = 0;
    // Allocate and copy title
    int len = 0; while (title[len]) len++;
    m_title = new char[len + 1];
    for (int i = 0; i <= len; i++) m_title[i] = title[i];
}

QDesktopWindow::~QDesktopWindow() {
    // Content is rendered explicitly inside the window's clipped client area,
    // so keep it out of QObject's automatic child render walk.
    delete m_content;
    delete[] m_title;
}

void QDesktopWindow::setContent(QWidget *content) {
    if (m_content == content) return;
    delete m_content;
    m_content = content;
    if (m_content) {
        m_content->setParent(nullptr);
        m_content->setGeometry(0, 0,
            m_w - 2 * BORDER_W,
            m_h - TITLE_H - 3 * BORDER_W);
    }
}

void QDesktopWindow::setGeometry(int x, int y, int w, int h) {
    const int minW = 240;
    const int minH = 180;
    if (w < minW) w = minW;
    if (h < minH) h = minH;
    QWidget::setGeometry(x, y, w, h);
    if (m_content) {
        m_content->setGeometry(0, 0,
            w - 2 * BORDER_W,
            h - TITLE_H - 3 * BORDER_W);
    }
}

void QDesktopWindow::setTitle(const char *title) {
    delete[] m_title;
    int len = 0; while (title[len]) len++;
    m_title = new char[len + 1];
    for (int i = 0; i <= len; i++) m_title[i] = title[i];
}

void QDesktopWindow::setFocused(bool f) {
    m_focused = f;
}

void QDesktopWindow::renderContent(QPainter *painter) {
    int cx = m_x + BORDER_W;
    int cy = m_y + TITLE_H + BORDER_W;
    int cw = m_w - 2 * BORDER_W;
    int ch = m_h - TITLE_H - 2 * BORDER_W;
    painter->setClipRect(cx, cy, cw, ch);
    painter->setColor(COLOR_WHITE);
    painter->fillRect(cx, cy, cw, ch);
    if (m_content && m_content->isVisible()) {
        painter->setColor(COLOR_BLACK);
        m_content->render(painter, cx, cy);
    }
    painter->clearClip();
}

void QDesktopWindow::toggleMaximize(int desktopWidth, int desktopHeight,
                                    int taskbarHeight) {
    if (!m_maximized) {
        m_restoreX = m_x;
        m_restoreY = m_y;
        m_restoreW = m_w;
        m_restoreH = m_h;
        setGeometry(0, 0, desktopWidth, desktopHeight - taskbarHeight);
        m_maximized = true;
    } else {
        setGeometry(m_restoreX, m_restoreY, m_restoreW, m_restoreH);
        m_maximized = false;
    }
}

QDesktopWindow::HitZone QDesktopWindow::hitTest(int px, int py) const {
    int lx = px - m_x;
    int ly = py - m_y;

    // Outside window
    if (lx < 0 || ly < 0 || lx >= m_w || ly >= m_h)
        return HIT_NONE;

    // Close button
    if (lx >= closeX() && lx < closeX() + closeW() &&
        ly >= closeY() && ly < closeY() + closeH())
        return HIT_CLOSE;
    if (lx >= maximizeX() && lx < maximizeX() + closeW() &&
        ly >= closeY() && ly < closeY() + closeH())
        return HIT_MAXIMIZE;
    if (lx >= minimizeX() && lx < minimizeX() + closeW() &&
        ly >= closeY() && ly < closeY() + closeH())
        return HIT_MINIMIZE;

    // Edges for resize (check corners first)
    bool onLeft  = (lx < EDGE_SZ * 2);
    bool onRight = (lx >= m_w - EDGE_SZ * 2);
    bool onTop   = (ly < EDGE_SZ * 2);
    bool onBot   = (ly >= m_h - EDGE_SZ * 2);

    if (onTop && onLeft)   return HIT_EDGE_NW;
    if (onTop && onRight)  return HIT_EDGE_NE;
    if (onBot && onLeft)   return HIT_EDGE_SW;
    if (onBot && onRight)  return HIT_EDGE_SE;
    if (onTop)            return HIT_EDGE_N;
    if (onBot)            return HIT_EDGE_S;
    if (onLeft)           return HIT_EDGE_W;
    if (onRight)          return HIT_EDGE_E;

    // Title bar
    if (ly < TITLE_H + BORDER_W)
        return HIT_TITLEBAR;

    // Content area
    if (lx >= BORDER_W && lx < m_w - BORDER_W &&
        ly >= TITLE_H + BORDER_W && ly < m_h - BORDER_W)
        return HIT_CONTENT;

    return HIT_CONTENT;
}

void QDesktopWindow::paintEvent(QPainter *painter) {
    int x = m_x, y = m_y;  // absolute screen position (set by render())

    // Window background
    painter->setColor(0x00E0E0E0);
    painter->fillRect(x, y, m_w, m_h);

    // Title bar
    uint32_t titleColor = m_focused ? 0x000060C0 : 0x00808080;
    painter->setColor(titleColor);
    painter->fillRect(x + BORDER_W, y + BORDER_W, m_w - 2*BORDER_W, TITLE_H);

    // Title text
    if (m_title) {
        painter->setColor(COLOR_WHITE);
        painter->drawText(x + BORDER_W + 4, y + BORDER_W + 4, m_title);
    }

    // Window controls: minimize, maximize/restore, close.
    int mnx = x + minimizeX();
    int mxx = x + maximizeX();
    int cx = x + closeX(), cy = y + closeY();
    painter->setColor(0x003A5F8A);
    painter->fillRect(mnx, cy, closeW(), closeH());
    painter->fillRect(mxx, cy, closeW(), closeH());
    painter->setColor(0x00C42B1C);
    painter->fillRect(cx, cy, closeW(), closeH());
    painter->setColor(COLOR_WHITE);
    painter->fillRect(mnx + 5, cy + 12, 10, 2);
    painter->drawRect(mxx + 5, cy + 4, 10, 9);
    if (m_maximized)
        painter->drawRect(mxx + 7, cy + 2, 10, 9);
    painter->drawLine(cx + 6, cy + 5, cx + 14, cy + 13);
    painter->drawLine(cx + 14, cy + 5, cx + 6, cy + 13);

    // Border
    uint32_t borderColor = 0x00606060;
    painter->setColor(borderColor);
    painter->fillRect(x, y, m_w, BORDER_W);
    painter->fillRect(x, y + m_h - BORDER_W, m_w, BORDER_W);
    painter->fillRect(x, y, BORDER_W, m_h);
    painter->fillRect(x + m_w - BORDER_W, y, BORDER_W, m_h);

    renderContent(painter);
}
