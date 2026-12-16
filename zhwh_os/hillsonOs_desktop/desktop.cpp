/**
 * @file desktop.cpp
 * @brief HillsonOS Desktop — main entry point
 *
 * Graphical desktop with wallpaper, taskbar, clock, icons,
 * window management, text editor, and USB monitor.
 */
#include "qpainter.h"
#include "qdesktop.h"
#include "qdesktopwindow.h"
#include "qtexteditorapp.h"
#include "qusbmonitor.h"
#include "qsysinfo.h"
#include "qterminal.h"
#include "qaiassistant.h"
#include "include/qkbdhillson_qws.h"
#include "include/qnamespace_qt.h"

extern "C" {
#include "libuser_minimal.h"
}

#define SYS_GUI_INPUT_READ 72
#define SYS_YIELD 3

typedef struct { uint32_t type; int x; int y; uint32_t pressed; } input_event_t;

static int read_input(input_event_t *ev, int type) {
    int r;
    __asm__ volatile("int $0x80":"=a"(r):"a"(SYS_GUI_INPUT_READ),"b"(ev),"c"(type):"memory","cc");
    return r;
}
static void yield_cpu() {
    __asm__ volatile("int $0x80"::"a"(SYS_YIELD):"memory","cc");
}

struct ai_load_pump_state {
    QDesktop *desktop;
    fb_info_t *fb;
    uint32_t *fb_virt;
    int pitch_pixels;
    int *mx, *my, *lcx, *lcy;
    bool *cursor_visible;
    int *cursor_bg_x, *cursor_bg_y;
    uint32_t *cursor_bg;
    QPainter *painter;
    uint32_t *paint_strip;
    uint32_t last_percent;
};
static ai_load_pump_state *g_ai_load_pump_state;
static QHillsonKeyboardHandler g_kbd;

extern "C" void desktop_ai_load_pump(uint32_t percent, int force_redraw) {
    ai_load_pump_state *s = g_ai_load_pump_state;
    if (!s || !s->desktop) return;
    yield_cpu();

    /* Do not replay key-repeat events as empty commands after a synchronous
     * model load or network request returns. */
    while (g_kbd.poll()) { }

    input_event_t ev;
    int got_input = 0;
    while (read_input(&ev, 2) == 1) {
        got_input = 1;
        if (*s->cursor_visible) {
            for (int dy = -12; dy <= 12; ++dy)
                for (int dx = -12; dx <= 12; ++dx) {
                    int x = *s->cursor_bg_x + dx, y = *s->cursor_bg_y + dy;
                    int i = (dy + 12) * 25 + dx + 12;
                    if (x >= 0 && x < (int)s->fb->width && y >= 0 && y < (int)s->fb->height)
                        s->fb_virt[y * s->pitch_pixels + x] = s->cursor_bg[i];
                }
            *s->cursor_visible = false;
        }
        *s->mx = ev.x; *s->my = ev.y;
        if (*s->mx < 0) *s->mx = 0;
        if (*s->my < 0) *s->my = 0;
        if (*s->mx >= (int)s->fb->width) *s->mx = (int)s->fb->width - 1;
        if (*s->my >= (int)s->fb->height) *s->my = (int)s->fb->height - 1;
        /* Track the cursor only. Routing clicks to the desktop while a
         * synchronous AI command runs on the focused window would let a
         * click on the title bar delete that window out from under
         * executeCommand() (use-after-free, permanent freeze). */
    }

    /* Repaint after mouse motion or a changed progress value, but do not
     * repaint for every small USB read. */
    if (!got_input && !force_redraw && s->last_percent == percent) return;
    s->last_percent = percent;
    int width = (int)s->fb->width, height = (int)s->fb->height;

    /* Repaint only the focused window region. A full-desktop repaint on
     * every progress change (every 4K read in a 16K test) rendered all
     * windows 48 strips deep and froze the screen during the load. */
    int repX = 0, repY = 0, repW = width, repH = height;
    QDesktopWindow *fw = s->desktop->focusedWindow();
    if (fw && fw->isVisible()) {
        repX = fw->x() - 4; repY = fw->y() - 4;
        repW = fw->width() + 8; repH = fw->height() + 8;
        if (repX < 0) { repW += repX; repX = 0; }
        if (repY < 0) { repH += repY; repY = 0; }
        if (repX + repW > width) repW = width - repX;
        if (repY + repH > height) repH = height - repY;
        if (repW <= 0 || repH <= 0) { repX = 0; repY = 0; repW = width; repH = height; }
    }
    for (int top = repY; top < repY + repH; top += 16) {
        int rows = repY + repH - top;
        if (rows > 16) rows = 16;
        s->painter->setSurfaceOriginY(top);
        s->painter->setClipRect(repX, top, repW, rows);
        s->desktop->render(s->painter);
        s->painter->clearClip();
        for (int row = 0; row < rows; ++row) {
            uint32_t *dst = s->fb_virt + (top + row) * s->pitch_pixels + repX;
            const uint32_t *src = s->paint_strip + row * width + repX;
            for (int col = 0; col < repW; ++col)
                if (dst[col] != src[col]) dst[col] = src[col];
        }
    }

    *s->cursor_bg_x = *s->mx; *s->cursor_bg_y = *s->my;
    for (int dy = -12; dy <= 12; ++dy)
        for (int dx = -12; dx <= 12; ++dx) {
            int x = *s->mx + dx, y = *s->my + dy;
            int i = (dy + 12) * 25 + dx + 12;
            s->cursor_bg[i] = (x >= 0 && x < width && y >= 0 && y < height)
                ? s->fb_virt[y * s->pitch_pixels + x] : 0;
        }
    for (int dy = -12; dy <= 12; ++dy)
        if (*s->my + dy >= 0 && *s->my + dy < height)
            s->fb_virt[(*s->my + dy) * s->pitch_pixels + *s->mx] = 0x00FFFFFF;
    for (int dx = -12; dx <= 12; ++dx)
        if (*s->mx + dx >= 0 && *s->mx + dx < width)
            s->fb_virt[*s->my * s->pitch_pixels + *s->mx + dx] = 0x00FFFFFF;
    for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx)
            if (*s->my + dy >= 0 && *s->my + dy < height &&
                *s->mx + dx >= 0 && *s->mx + dx < width)
                s->fb_virt[(*s->my + dy) * s->pitch_pixels + *s->mx + dx] = 0x00FFFF00;
    *s->cursor_visible = true;
    *s->lcx = *s->mx; *s->lcy = *s->my;
}
extern "C" void aiassistant_periodic(void);

// Qt keyboard handler — replaces manual scancode parsing
// Icon click callbacks
static QDesktop *g_desktop = nullptr;

static bool focusExistingWindow(const char *title) {
    if (!g_desktop) return false;
    QDesktopWindow *win = g_desktop->findWindowByTitle(title);
    if (!win) return false;
    win->show();
    g_desktop->focusWindow(win);
    return true;
}

static void launchEditor(void *userData) {
    if (!g_desktop) return;
    if (focusExistingWindow("Text Editor")) return;
    createTextEditorApp(g_desktop);
}

static void launchUsbMonitor(void *userData) {
    if (!g_desktop) return;
    if (focusExistingWindow("USB Monitor")) return;
    createUsbMonitorApp(g_desktop);
}

static void launchSysInfo(void *userData) {
    if (!g_desktop) return;
    if (focusExistingWindow("System Info")) return;
    createSysInfoApp(g_desktop);
}

static void launchTerminal(void *userData) {
    if (!g_desktop) return;
    if (focusExistingWindow("Terminal")) return;
    createTerminalApp(g_desktop);
}

static void launchAIAssistant(void *userData) {
    if (!g_desktop) return;
    if (focusExistingWindow("Hillson AI Terminal")) return;
    createAIAssistantApp(g_desktop);
}

extern "C" void usbmon_refresh(void *w);
extern "C" void sysinfo_refresh(void *w);

int g_lastScancode = 0;  // for qdesktop debug display

// Bounded offscreen strip; independent of screen height and the C++ heap.
static uint32_t paintStrip[4096 * 16];

int main(void) {
    // Get framebuffer info
    fb_info_t fb;
    if (gui_get_fb_info(&fb) != 0) {
        printf("DESKTOP: Failed to get framebuffer info!\n");
        return -1;
    }

    uint32_t *fb_virt = (uint32_t*)0xF0000000;
    // Guard: ensure fb is mapped
    if (!fb_virt || fb.width == 0 || fb.height == 0) {
        printf("DESKTOP: Invalid framebuffer!\n");
        return -1;
    }

    int pp = fb.pitch / 4;
    if (fb.width > 4096 || fb.pitch < fb.width * 4) {
        printf("DESKTOP: Unsupported framebuffer dimensions!\n");
        return -1;
    }
    QPainter painter(paintStrip, fb.width, fb.height, fb.width * 4);

    auto blitRect = [&](int x, int y, int w, int h) {
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        if (x + w > (int)fb.width) w = (int)fb.width - x;
        if (y + h > (int)fb.height) h = (int)fb.height - y;
        if (w <= 0 || h <= 0) return;
        for (int row = y; row < y + h; ++row) {
            uint32_t *dst = fb_virt + row * pp + x;
            const uint32_t *src = paintStrip + (row - y) * fb.width + x;
            for (int col = 0; col < w; ++col)
                if (dst[col] != src[col]) dst[col] = src[col];
        }
    };

    // Create desktop
    QDesktop desktop(fb.width, fb.height);
    g_desktop = &desktop;

    auto renderRegion = [&](int x, int y, int w, int h, bool contentOnly) {
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        if (x + w > (int)fb.width) w = fb.width - x;
        if (y + h > (int)fb.height) h = fb.height - y;
        if (w <= 0 || h <= 0) return;
        for (int top = y; top < y + h; top += 16) {
            int rows = y + h - top;
            if (rows > 16) rows = 16;
            painter.setSurfaceOriginY(top);
            painter.setClipRect(x, top, w, rows);
            if (contentOnly) {
                QDesktopWindow *fw = desktop.focusedWindow();
                if (fw && fw->isVisible()) fw->renderContent(&painter);
            } else {
                desktop.render(&painter);
            }
            painter.clearClip();
            blitRect(x, top, w, rows);
        }
    };

    // Add desktop icons
    desktop.addIcon(20, 20,  "Term",    0x0040A0A0, launchTerminal,   nullptr);
    desktop.addIcon(20, 110, "Editor",  0x004080C0, launchEditor,    nullptr);
    desktop.addIcon(20, 200, "USB Mon", 0x0040A060, launchUsbMonitor, nullptr);
    desktop.addIcon(20, 290, "SysInfo", 0x00804040, launchSysInfo, nullptr);
    desktop.addIcon(110, 20, "AI", 0x006050A0, launchAIAssistant, nullptr);

    // Auto-open Terminal as default window
    createTerminalApp(&desktop);

    // Mouse cursor state
    int mx = fb.width / 2, my = fb.height / 2;
    int lcx = -1, lcy = -1;
    uint32_t cursorBg[25 * 25];
    bool cursorVisible = false;
    int cursorBgX = 0, cursorBgY = 0;

    auto saveCursorBg = [&](int cx, int cy) {
        cursorBgX = cx;
        cursorBgY = cy;
        for (int dy = -12; dy <= 12; dy++) {
            for (int dx = -12; dx <= 12; dx++) {
                int x = cx + dx;
                int y = cy + dy;
                int i = (dy + 12) * 25 + (dx + 12);
                if (x >= 0 && x < (int)fb.width && y >= 0 && y < (int)fb.height)
                    cursorBg[i] = fb_virt[y * pp + x];
                else
                    cursorBg[i] = 0;
            }
        }
    };

    auto restoreCursorBg = [&]() {
        if (!cursorVisible)
            return;
        for (int dy = -12; dy <= 12; dy++) {
            for (int dx = -12; dx <= 12; dx++) {
                int x = cursorBgX + dx;
                int y = cursorBgY + dy;
                int i = (dy + 12) * 25 + (dx + 12);
                if (x >= 0 && x < (int)fb.width && y >= 0 && y < (int)fb.height)
                    fb_virt[y * pp + x] = cursorBg[i];
            }
        }
        cursorVisible = false;
    };

    auto drawCursor = [&](int cx, int cy) {
        saveCursorBg(cx, cy);
        for (int dy = -12; dy <= 12; dy++)
            if (cy + dy >= 0 && cy + dy < (int)fb.height)
                fb_virt[(cy + dy) * pp + cx] = 0x00FFFFFF;
        for (int dx = -12; dx <= 12; dx++)
            if (cx + dx >= 0 && cx + dx < (int)fb.width)
                fb_virt[cy * pp + (cx + dx)] = 0x00FFFFFF;
        // filled center dot
        for (int dy = -2; dy <= 2; dy++)
            for (int dx = -2; dx <= 2; dx++)
                if (cy+dy >= 0 && cy+dy < (int)fb.height && cx+dx >= 0 && cx+dx < (int)fb.width)
                    fb_virt[(cy+dy)*pp + cx+dx] = 0x00FFFF00;
        cursorVisible = true;
    };

    ai_load_pump_state pumpState = {
        &desktop, &fb, fb_virt, pp, &mx, &my, &lcx, &lcy,
        &cursorVisible, &cursorBgX, &cursorBgY, cursorBg,
        &painter, paintStrip, 0xFFFFFFFFu
    };
    g_ai_load_pump_state = &pumpState;

    // Initial render
    renderRegion(0, 0, fb.width, fb.height, false);

    // Initial cursor
    drawCursor(mx, my);
    lcx = mx; lcy = my;

    // Main event loop
    while (1) {
        yield_cpu();
        aiassistant_periodic();

        desktop.clearDamage();
        bool needRender = false;
        bool keyboardWindowRender = false;

        /* Keep terminal jobs asynchronous so the desktop continues pumping
         * input, mouse movement, and drawing while a child is running. */
        for (int wi = 0; wi < desktop.windowCount(); ++wi) {
            QDesktopWindow *win = desktop.window(wi);
            if (!win || !win->content()) continue;
            const char *cn = win->content()->className();
            if (cn[0] == 'Q' && cn[1] == 'T' && cn[2] == 'e' && cn[3] == 'r' &&
                ((QTerminal *)win->content())->periodic())
                needRender = true;
        }

        // Read mouse
        input_event_t me;
        int mr = read_input(&me, 2);
        if (mr == 1) {
            // Erase old cursor by restoring the saved framebuffer pixels.
            restoreCursorBg();

            mx = me.x; my = me.y;
            if (mx < 0) mx = 0;
            if (my < 0) my = 0;
            if (mx >= (int)fb.width) mx = fb.width - 1;
            if (my >= (int)fb.height) my = fb.height - 1;

            // Handle mouse press AND release (for drag start/end)
            // me.pressed now encodes buttons as bitmask: bit0=L, bit1=R, bit2=M
            desktop.handleMouse(mx, my, me.pressed, &needRender);

            // Update drag on any mouse move while dragging
            if (desktop.isDragging()) {
                QDesktopWindow *dragWin = desktop.focusedWindow();
                int oldX = dragWin ? dragWin->x() : 0;
                int oldY = dragWin ? dragWin->y() : 0;
                int oldW = dragWin ? dragWin->width() : 0;
                int oldH = dragWin ? dragWin->height() : 0;
                desktop.updateDrag(mx, my);
                if (desktop.damageCount() > 0 ||
                    (dragWin && (dragWin->x() != oldX || dragWin->y() != oldY ||
                                 dragWin->width() != oldW || dragWin->height() != oldH)))
                    needRender = true;
            }

            if (!desktop.isDragging() && !needRender) {
                // Cursor-only motion: update the cursor without repainting the desktop.
                drawCursor(mx, my);
                lcx = mx; lcy = my;
            }
        }

        // Read keyboard via Qt/Embedded handler
        while (g_kbd.poll()) {
            int qtKey  = g_kbd.lastKeyCode();
            int uni    = g_kbd.lastUnicode();
            bool isShift = g_kbd.isShift();
            bool isCtrl  = g_kbd.isCtrl();
            bool isAlt   = g_kbd.isAlt();
            g_lastScancode = qtKey;  // show Qt key in debug

            // ===== Global shortcuts =====
            // ESC — close focused window
            if (qtKey == Qt::Key_Escape) {
                QDesktopWindow *fw = desktop.focusedWindow();
                if (fw && fw->content()) {
                    const char *cn = fw->content()->className();
                    if (cn[0] == 'Q' && cn[1] == 'T' && cn[2] == 'e' && cn[3] == 'r') {
                        QTerminal *term = (QTerminal *)fw->content();
                        if (term->hasRunningExec()) {
                            term->cancelExec();
                            needRender = true;
                            continue;
                        }
                    }
                }
                if (desktop.windowCount() > 0) {
                    fw = desktop.focusedWindow();
                    if (fw) {
                        restoreCursorBg();
                        desktop.removeWindow(fw);
                        delete fw;
                        needRender = true;
                        drawCursor(mx, my);
                        lcx = mx; lcy = my;
                    }
                }
                continue;
            }

            // Check if focused window is terminal
            bool isTerm = false;
            bool isTextInput = false;
            QDesktopWindow *fw = desktop.focusedWindow();
            if (fw && fw->content()) {
                const char *cn = fw->content()->className();
                if (cn[0]=='Q' && cn[1]=='T' && cn[2]=='e' && cn[3]=='r') isTerm = true;
                if (isTerm ||
                    (cn[0] == 'Q' && cn[1] == 'I' && cn[2] == 'A') ||
                    (cn[0] == 'Q' && cn[1] == 'T' && cn[2] == 'e'))
                    isTextInput = true;
            }

            // Tab — switch window
            if (qtKey == Qt::Key_Tab) {
                if (desktop.windowCount() > 1) {
                    QDesktopWindow *cur = desktop.focusedWindow();
                    int ci = -1;
                    for (int i = 0; i < desktop.windowCount(); i++) {
                        if (desktop.window(i) == cur) { ci = i; break; }
                    }
                    int ni = (ci + 1) % desktop.windowCount();
                    desktop.focusWindow(desktop.window(ni));
                    needRender = true;
                }
                continue;
            }

            // Arrow keys — move cursor (unless terminal focused)
            if (!isTextInput) {
                int arrowStep = 40;
                bool cursorMoved = false;
                if (qtKey == Qt::Key_Left)  { mx -= arrowStep; cursorMoved = true; }
                if (qtKey == Qt::Key_Right) { mx += arrowStep; cursorMoved = true; }
                if (qtKey == Qt::Key_Up)    { my -= arrowStep; cursorMoved = true; }
                if (qtKey == Qt::Key_Down)  { my += arrowStep; cursorMoved = true; }
                if (cursorMoved) {
                    if (mx < 0) mx = 0; if (my < 0) my = 0;
                    if (mx >= (int)fb.width) mx = fb.width - 1;
                    if (my >= (int)fb.height) my = fb.height - 1;
                    if (desktop.isDragging()) {
                        desktop.updateDrag(mx, my);
                        needRender = true;
                    } else {
                        restoreCursorBg();
                        drawCursor(mx, my);
                        lcx = mx; lcy = my;
                    }
                    continue;
                }
            }

            // Enter / Space — click (unless terminal focused)
            if (!isTextInput && !isTerm &&
                (qtKey == Qt::Key_Return || qtKey == Qt::Key_Enter || qtKey == Qt::Key_Space)) {
                restoreCursorBg();
                desktop.handleMouse(mx, my, 1, &needRender);
                desktop.handleMouse(mx, my, 0, &needRender);
                drawCursor(mx, my);
                lcx = mx; lcy = my;
                continue;
            }

            // F1 — force repaint
            if (qtKey == Qt::Key_F1) {
                needRender = true;
                continue;
            }

            // F5 — refresh
            if (qtKey == Qt::Key_F5) {
                QDesktopWindow *fww = desktop.focusedWindow();
                if (fww && fww->content()) {
                    const char *cnn = fww->content()->className();
                    if (cnn[0] == 'Q' && cnn[1] == 'U')
                        { usbmon_refresh(fww->content()); }
                    if (cnn[0] == 'Q' && cnn[1] == 'S')
                        { sysinfo_refresh(fww->content()); }
                    needRender = true;
                }
                continue;
            }

            // Forward to focused window for text input
            // Pass Qt key code + Unicode char to the widget
            bool contentChanged = false;
            desktop.handleQtKey(qtKey, uni, isShift, &contentChanged);
            if (contentChanged) keyboardWindowRender = true;
        }

        // Render if needed
        if (needRender) {
            restoreCursorBg();
            int damageX, damageY, damageW, damageH;
            int damageCount = desktop.damageCount();
            if (damageCount == 0) {
                renderRegion(0, 0, fb.width, fb.height, false);
            } else {
                int cursorCovered = 0;
                for (int i = 0; i < damageCount; ++i) {
                    if (!desktop.takeDamage(i, &damageX, &damageY,
                                            &damageW, &damageH))
                        continue;
                    renderRegion(damageX, damageY, damageW, damageH, false);
                    if (mx >= damageX - 12 && mx < damageX + damageW + 12 &&
                        my >= damageY - 12 && my < damageY + damageH + 12)
                        cursorCovered = 1;
                }
                if (cursorCovered) cursorVisible = false;
            }
            if (keyboardWindowRender) {
                QDesktopWindow *fw = desktop.focusedWindow();
                if (fw && fw->isVisible()) {
                    renderRegion(fw->x() + QDesktopWindow::BORDER_W,
                             fw->y() + QDesktopWindow::TITLE_H + QDesktopWindow::BORDER_W,
                             fw->width() - 2 * QDesktopWindow::BORDER_W,
                             fw->height() - QDesktopWindow::TITLE_H - 2 * QDesktopWindow::BORDER_W, true);
                }
            }
            // Redraw cursor
            drawCursor(mx, my);
            lcx = mx; lcy = my;
        } else if (keyboardWindowRender) {
            // Restore the cursor before repaint so its saved background cannot
            // later overwrite newly drawn window pixels.
            restoreCursorBg();
            QDesktopWindow *fw = desktop.focusedWindow();
            if (fw && fw->isVisible()) {
                renderRegion(fw->x() + QDesktopWindow::BORDER_W,
                         fw->y() + QDesktopWindow::TITLE_H + QDesktopWindow::BORDER_W,
                         fw->width() - 2 * QDesktopWindow::BORDER_W,
                         fw->height() - QDesktopWindow::TITLE_H - 2 * QDesktopWindow::BORDER_W, true);
            }
            drawCursor(mx, my);
            lcx = mx; lcy = my;
        }
    }

    return 0;
}
