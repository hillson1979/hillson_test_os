#include "qaiassistant.h"
#include "qdesktop.h"
#include "qdesktopwindow.h"
#include "qpainter.h"
#include "../ai/agent/agent.h"
#include "../qt/include/qnamespace_qt.h"

extern "C" {
#include "libuser_minimal.h"
unsigned int time_seconds(void);
}

static int text_equal(const char *a, const char *b)
{
    int i = 0;
    if (!a || !b) return 0;
    while (a[i] && b[i] && a[i] == b[i]) ++i;
    return a[i] == 0 && b[i] == 0;
}

QIAssistant::QIAssistant(QWidget *parent, const char *name)
    : QWidget(parent, name)
{
    m_bgColor = 0x00101824;
    m_outputLen = 0;
    m_commandLen = 0;
    m_scrollOffset = 0;
    m_output[0] = 0;
    m_command[0] = 0;
    appendLine("HILLSON OS AI ASSISTANT 0.1");
    appendLine("Native desktop panel | i386 user space");
    appendLine("Model backend: not connected yet");
    appendLine("Type help for available commands.");
    appendLine("");
    append("> ");
}

QIAssistant::~QIAssistant() {}

void QIAssistant::append(const char *s)
{
    if (!s) return;
    while (*s) {
        if (m_outputLen >= (int)sizeof(m_output) - 2) {
            int cut = 1024;
            while (cut < m_outputLen && m_output[cut] != '\n') ++cut;
            if (cut >= m_outputLen) cut = m_outputLen / 2;
            int remain = m_outputLen - cut;
            for (int i = 0; i < remain; ++i) m_output[i] = m_output[cut + i];
            m_outputLen = remain;
        }
        m_output[m_outputLen++] = *s++;
    }
    m_output[m_outputLen] = 0;
    int lines = 1;
    for (int i = 0; i < m_outputLen; ++i) if (m_output[i] == '\n') ++lines;
    int visible = (m_h > 30) ? (m_h - 42) / 10 : 1;
    m_scrollOffset = lines > visible ? lines - visible : 0;
}

void QIAssistant::appendLine(const char *s)
{
    append(s);
    append("\n");
}

void QIAssistant::appendNumber(uint32_t value)
{
    char tmp[11];
    int n = 0;
    if (value == 0) { append("0"); return; }
    while (value && n < 10) {
        tmp[n++] = (char)('0' + value % 10);
        value /= 10;
    }
    while (n) {
        char c[2] = { tmp[--n], 0 };
        append(c);
    }
}

void QIAssistant::showHelp()
{
    appendLine("Commands:");
    appendLine("  help       - show this help");
    appendLine("  status     - memory and RTC status");
    appendLine("  diagnose   - read-only memory diagnostic");
    appendLine("  note TEXT  - save a note in /ai_memory.log");
    appendLine("  memory     - display saved notes");
    appendLine("  clear      - clear this window");
    appendLine("  ask TEXT   - model conversation (backend pending)");
}

void QIAssistant::showStatus()
{
    struct ai_mem_stats st;
    appendLine("[System status]");
    append("RTC seconds since midnight: ");
    appendNumber(time_seconds());
    appendLine("");
    if (ai_get_mem_stats(&st) == 0) {
        append("Total pages: "); appendNumber(st.total_pages); appendLine("");
        append("Free pages : "); appendNumber(st.free_pages); appendLine("");
        append("Used pages : "); appendNumber(st.used_pages); appendLine("");
        appendLine("Page size  : 4096 bytes (current i386 paging)");
    } else {
        appendLine("Memory statistics syscall failed.");
    }
}

void QIAssistant::runDiagnostics()
{
    struct ai_mem_stats st;
    appendLine("[Read-only diagnostics]");
    if (ai_get_mem_stats(&st) != 0) {
        appendLine("[WARN] SYS_GET_MEM_STATS failed.");
        (void)ai_memory_append("desktop diagnostic: memory statistics syscall failed");
        return;
    }
    appendLine("[OK] Kernel memory statistics syscall responded.");
    if (!st.total_pages) {
        appendLine("[WARN] Total managed pages is zero.");
        (void)ai_memory_append("desktop diagnostic: zero managed pages");
    } else if (st.free_pages * 10U < st.total_pages) {
        appendLine("[WARN] Free pages are below 10 percent.");
        (void)ai_memory_append("desktop diagnostic: low free memory");
    } else {
        appendLine("[OK] Free-page threshold passed.");
        (void)ai_memory_append("desktop diagnostic: memory check passed");
    }
    appendLine("No hardware state was changed.");
}

void QIAssistant::showMemory()
{
    char buf[2048];
    int n = ai_memory_read(buf, sizeof(buf));
    appendLine("[AI memory]");
    if (n < 0) {
        appendLine("No memory file found. Add a note first.");
        return;
    }
    if (!n) {
        appendLine("(empty)");
        return;
    }
    append(buf);
    if (buf[n - 1] != '\n') append("\n");
}

void QIAssistant::executeCommand()
{
    m_command[m_commandLen] = 0;
    appendLine("");
    const char *cmd = m_command;
    while (*cmd == ' ') ++cmd;

    if (text_equal(cmd, "help")) showHelp();
    else if (text_equal(cmd, "status")) showStatus();
    else if (text_equal(cmd, "diagnose")) runDiagnostics();
    else if (text_equal(cmd, "memory")) showMemory();
    else if (text_equal(cmd, "clear")) {
        m_outputLen = 0;
        m_output[0] = 0;
        m_scrollOffset = 0;
    } else if (ai_starts_with(cmd, "note ")) {
        int n = ai_memory_append(cmd + 5);
        appendLine(n >= 0 ? "[OK] Note saved to /ai_memory.log" :
                            "[ERROR] Could not save note.");
    } else if (ai_starts_with(cmd, "ask ")) {
        appendLine("[Model] No inference session is connected to this desktop yet.");
        appendLine("The existing GGUF/Transformer engine is separate from the Agent.");
        appendLine("Next integration: tokenizer + generation API + output callback.");
    } else if (*cmd) appendLine("Unknown command. Type help.");

    m_commandLen = 0;
    m_command[0] = 0;
    append("> ");
}

bool QIAssistant::keyPressQt(int qtKey, int unicode, bool /*shift*/)
{
    if (qtKey == Qt::Key_Return || qtKey == Qt::Key_Enter) {
        executeCommand();
        return true;
    }
    if (qtKey == Qt::Key_Backspace) {
        if (m_commandLen > 0) {
            --m_commandLen;
            m_command[m_commandLen] = 0;
            if (m_outputLen > 0) {
                --m_outputLen;
                m_output[m_outputLen] = 0;
            }
        }
        return true;
    }
    if (qtKey == Qt::Key_Up) {
        if (m_scrollOffset > 0) --m_scrollOffset;
        return true;
    }
    if (qtKey == Qt::Key_Down) {
        ++m_scrollOffset;
        return true;
    }
    if (unicode >= 32 && unicode <= 126 && m_commandLen < (int)sizeof(m_command) - 1) {
        m_command[m_commandLen++] = (char)unicode;
        m_command[m_commandLen] = 0;
        char t[2] = { (char)unicode, 0 };
        append(t);
        return true;
    }
    return false;
}

void QIAssistant::paintEvent(QPainter *painter)
{
    int x = m_x, y = m_y;
    painter->setColor(m_bgColor);
    painter->fillRect(x, y, m_w, m_h);
    painter->setColor(0x0000D8FF);
    painter->drawText(x + 8, y + 6, "Hillson AI | help status diagnose note memory ask");
    painter->setColor(0x00A0A0A0);
    painter->drawLine(x + 4, y + 20, x + m_w - 8, y + 20);

    painter->setClipRect(x + 4, y + 24, m_w - 8, m_h - 48);
    int visible = (m_h - 48) / 10;
    int line = 0, skip = m_scrollOffset;
    const char *p = m_output;
    while (skip > 0 && *p) {
        while (*p && *p != '\n') ++p;
        if (*p == '\n') ++p;
        --skip;
    }
    int py = y + 26;
    while (*p && line < visible) {
        const char *start = p;
        while (*p && *p != '\n') ++p;
        int len = (int)(p - start);
        char row[128];
        int copy = len < 127 ? len : 127;
        for (int i = 0; i < copy; ++i) row[i] = start[i];
        row[copy] = 0;
        painter->setColor(0x00D0E8D0);
        painter->drawText(x + 8, py, row);
        if (*p == '\n') ++p;
        py += 10;
        ++line;
    }
    painter->clearClip();

    painter->setColor(0x00FFFFFF);
    painter->drawLine(x + 4, y + m_h - 18, x + m_w - 8, y + m_h - 18);
    painter->setColor(0x0000FF80);
    painter->drawText(x + 8, y + m_h - 14, ">");
    painter->drawText(x + 20, y + m_h - 14, m_command);
}

QDesktopWindow *createAIAssistantApp(QDesktop *desktop)
{
    if (!desktop) return nullptr;
    QIAssistant *app = new QIAssistant(nullptr, "ai-assistant");
    app->setGeometry(0, 0, 700 - 2 * QDesktopWindow::BORDER_W,
                     480 - QDesktopWindow::TITLE_H - 3 * QDesktopWindow::BORDER_W);
    return desktop->addWindow("Hillson AI Assistant", app, 700, 480);
}

extern "C" bool aiassistant_qtKeyPress(void *widget, int qtKey, int unicode, bool shift)
{
    if (!widget) return false;
    return ((QIAssistant*)widget)->keyPressQt(qtKey, unicode, shift);
}
