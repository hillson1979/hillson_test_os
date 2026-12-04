#include "qaiassistant.h"
#include "qdesktop.h"
#include "qdesktopwindow.h"
#include "qpainter.h"
#include "../ai/agent/include/agent.h"
#include "../ai/agent/include/orchestrator.h"
#include "../ai/inference/include/transformer.h"
#include "../qt/include/qnamespace_qt.h"

extern "C" {
#include "libuser_minimal.h"
unsigned int time_seconds(void);
}
extern "C" void desktop_ai_load_pump(uint32_t percent, int force_redraw);

static int read_ai_log(char *buffer, uint32_t capacity)
{
    int result;
    __asm__ volatile("int $0x80"
        : "=a"(result)
        : "a"(94), "b"(buffer), "c"(capacity)
        : "memory", "cc");
    return result;
}

static int orch_status_agent(const char *, char *out, uint32_t cap)
{
    struct ai_mem_stats st;
    if (!out || cap < 2 || ai_get_mem_stats(&st) != 0) return -1;
    const char *prefix = "Memory status OK: total=";
    uint32_t n = 0;
    while (*prefix && n + 1 < cap) out[n++] = *prefix++;
    char rev[12]; int k = 0;
    uint32_t v = st.total_pages;
    do { rev[k++] = (char)('0' + v % 10); v /= 10; } while (v && k < 11);
    while (k && n + 1 < cap) out[n++] = rev[--k];
    if (n + 1 < cap) out[n++] = ' ';
    if (n + 1 < cap) out[n++] = 'p';
    out[n] = 0;
    return 0;
}

static int orch_diagnostic_agent(const char *, char *out, uint32_t cap)
{
    struct ai_mem_stats st;
    if (!out || cap < 2 || ai_get_mem_stats(&st) != 0) return -1;
    const char *msg = (st.total_pages && st.free_pages * 10U >= st.total_pages)
        ? "Diagnostic passed: free memory threshold OK"
        : "Diagnostic warning: low or unavailable memory";
    uint32_t i = 0;
    while (msg[i] && i + 1 < cap) { out[i] = msg[i]; ++i; }
    out[i] = 0;
    return (st.total_pages && st.free_pages * 10U >= st.total_pages) ? 0 : 1;
}

static int g_orchestratorReady = 0;
static uint32_t g_lastOrchTask = 0;
static QIAssistant *g_aiAssistant = 0;

static void ai_load_progress(uint32_t percent)
{
    int log_changed = 0;
    if (g_aiAssistant) {
        g_aiAssistant->reportLoadProgress(percent);
        log_changed = g_aiAssistant->refreshLiveLog() ? 1 : 0;
    }
    desktop_ai_load_pump(percent, log_changed);
}

static int text_equal(const char *a, const char *b)
{
    int i = 0;
    if (!a || !b) return 0;
    while (a[i] && b[i] && a[i] == b[i]) ++i;
    return a[i] == 0 && b[i] == 0;
}

static int parse_test_size(const char *text, uint32_t *bytes)
{
    if (!text || !bytes || *text < '0' || *text > '9') return 0;
    uint32_t value = 0;
    while (*text >= '0' && *text <= '9') {
        uint32_t digit = (uint32_t)(*text++ - '0');
        if (value > (0x7FFFFFFFu - digit) / 10u) return 0;
        value = value * 10u + digit;
    }
    uint32_t multiplier = 1;
    if (*text == 'K' || *text == 'k') { multiplier = 1024u; ++text; }
    else if (*text == 'M' || *text == 'm') { multiplier = 1024u * 1024u; ++text; }
    if (*text == 'B' || *text == 'b') ++text;
    if (*text != '\0' || value == 0 || value > 0x7FFFFFFFu / multiplier)
        return 0;
    *bytes = value * multiplier;
    return 1;
}

QIAssistant::QIAssistant(QWidget *parent, const char *name)
    : QWidget(parent, name)
{
    m_bgColor = 0x00101824;
    m_outputLen = 0;
    m_commandLen = 0;
    m_scrollOffset = 0;
    m_loadPercent = 0;
    m_loadActive = false;
    m_liveLogLen = 0;
    m_liveLog[0] = 0;
    m_output[0] = 0;
    m_command[0] = 0;
    appendLine("HILLSON OS AI ASSISTANT 0.1");
    appendLine("Native desktop panel | i386 user space");
    appendLine("Model file: `ai file load --test SIZE` tests USB; `--all` loads it");
    appendLine("Type help for available commands.");
    if (!g_orchestratorReady) {
        ai_orch_init();
        ai_orch_register_agent("system_status", "Read system memory status", orch_status_agent);
        ai_orch_register_agent("memory_check", "Run a read-only memory check", orch_diagnostic_agent);
        g_orchestratorReady = 1;
    }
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
    appendLine("  ask TEXT   - model chat (not yet connected)");
    appendLine("  ai file load --test SIZE - test bytes (e.g. 1M, 5M, 100M; K/M)");
    appendLine("  ai file load --all - load and retain the complete GGUF model");
    appendLine("  ai log       - show the newest AI runtime log in this window");
    appendLine("  agents     - list registered agents");
    appendLine("  plan check - submit a two-step diagnostic workflow");
    appendLine("  tick       - execute one workflow step");
    appendLine("  tasks      - show latest workflow status");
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
    } else if (ai_starts_with(cmd, "ai file load --test ")) {
        uint32_t test_bytes;
        if (!parse_test_size(cmd + 20, &test_bytes)) {
            appendLine("[Usage] ai file load --test SIZE (examples: 1M, 5M, 100M; K/M)");
        } else {
            append("[Model test] Streaming up to ");
            appendNumber(test_bytes);
            appendLine(" bytes from /usb; no weight allocation.");
            beginLoadProgress();
            g_aiAssistant = this;
            /* Show the command and the newest log before entering any
             * synchronous filesystem/USB operation. */
            refreshLiveLog();
            desktop_ai_load_pump(0, 1);
            int rc = ai_inference_test_load_model(test_bytes, ai_load_progress);
            g_aiAssistant = 0;
            endLoadProgress(rc == 0);
            appendLine(rc == 0 ? "[Model test] Passed; no model remains loaded." :
                                 "[Model test] Failed; inspect `ai log`.");
        }
    } else if (text_equal(cmd, "ai file load --all") || text_equal(cmd, "ai file load")) {
        if (ai_inference_model_is_loaded()) {
            appendLine("[Model] Local GGUF is already loaded.");
        } else {
            appendLine("[Model] Starting local GGUF load from /usb...");
            beginLoadProgress();
            g_aiAssistant = this;
            int rc = ai_inference_load_model(ai_load_progress);
            g_aiAssistant = 0;
            endLoadProgress(rc == 0);
            appendLine(rc == 0 ? "[Model] Load complete; model is resident." :
                                 "[Model] Load failed; check /usb model and system log.");
        }
    } else if (text_equal(cmd, "ai log")) {
        char log[6000];
        int n = read_ai_log(log, sizeof(log));
        if (n < 0) appendLine("[AI log] Could not read AI runtime log.");
        else if (n == 0) appendLine("[AI log] No entries yet.");
        else {
            appendLine("[AI log] Newest entries (tail):");
            append(log);
            if (log[n - 1] != '\n') appendLine("");
        }
    } else if (ai_starts_with(cmd, "note ")) {
        int n = ai_memory_append(cmd + 5);
        appendLine(n >= 0 ? "[OK] Note saved to /ai_memory.log" :
                            "[ERROR] Could not save note.");
    } else if (text_equal(cmd, "agents")) {
        struct ai_orch_agent_info info;
        appendLine("[Registered agents]");
        for (uint32_t i = 0; i < ai_orch_agent_count(); ++i) {
            if (ai_orch_get_agent(i, &info) == 0) {
                append(info.name); append(" - "); appendLine(info.description);
            }
        }
    } else if (text_equal(cmd, "plan check")) {
        const struct ai_orch_step plan[] = {
            { "system_status", "read memory status" },
            { "memory_check", "check free memory threshold" }
        };
        int rc = ai_orch_submit_plan("System health check", plan, 2, &g_lastOrchTask);
        if (rc == 0) { append("[OK] Workflow queued, task #"); appendNumber(g_lastOrchTask); appendLine(""); }
        else appendLine("[ERROR] Could not queue workflow (queue full or agent missing).");
    } else if (text_equal(cmd, "tick")) {
        int rc = ai_orch_tick();
        struct ai_orch_task_info info;
        if (g_lastOrchTask && ai_orch_get_task(g_lastOrchTask, &info) == 0) {
            append("Task #"); appendNumber(info.id); append(" step "); appendNumber(info.current_step);
            append("/"); appendNumber(info.step_count); appendLine("");
            if (info.result[0]) appendLine(info.result);
            if (info.state == AI_ORCH_TASK_SUCCEEDED) appendLine("[DONE] Workflow completed.");
            else if (info.state == AI_ORCH_TASK_FAILED) appendLine("[FAILED] Workflow stopped.");
        } else appendLine(rc == 0 ? "No queued workflow." : "Workflow step executed.");
    } else if (text_equal(cmd, "tasks")) {
        struct ai_orch_task_info info;
        if (!g_lastOrchTask || ai_orch_get_task(g_lastOrchTask, &info) != 0) appendLine("No workflow submitted.");
        else {
            append("Task #"); appendNumber(info.id); append(" "); appendLine(info.name);
            append("State: "); appendNumber(info.state); append(" | step "); appendNumber(info.current_step);
            append("/"); appendNumber(info.step_count); appendLine("");
            if (info.result[0]) appendLine(info.result);
        }
    } else if (ai_starts_with(cmd, "ask ")) {
        appendLine("[Model] Use `ai file load --all` to load the local model first.");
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

void QIAssistant::reportLoadProgress(uint32_t percent)
{
    if (percent > 100) percent = 100;
    m_loadPercent = percent;
}

bool QIAssistant::refreshLiveLog()
{
    char snapshot[4096];
    int n = read_ai_log(snapshot, sizeof(snapshot));
    if (n < 0) return false;
    if (n >= (int)sizeof(m_liveLog)) n = sizeof(m_liveLog) - 1;
    if (n == m_liveLogLen) {
        int same = 1;
        for (int i = 0; i < n; ++i)
            if (snapshot[i] != m_liveLog[i]) { same = 0; break; }
        if (same) return false;
    }
    for (int i = 0; i < n; ++i) m_liveLog[i] = snapshot[i];
    m_liveLog[n] = 0;
    m_liveLogLen = n;
    return true;
}

void QIAssistant::beginLoadProgress()
{
    m_loadPercent = 0;
    m_loadActive = true;
}

void QIAssistant::endLoadProgress(bool success)
{
    m_loadPercent = success ? 100 : m_loadPercent;
    m_loadActive = false;
}

void QIAssistant::paintEvent(QPainter *painter)
{
    int x = m_x, y = m_y;
    painter->setColor(m_bgColor);
    painter->fillRect(x, y, m_w, m_h);
    painter->setColor(0x0000D8FF);
    painter->drawText(x + 8, y + 6, "Hillson AI | help status diagnose note memory ask ai file load ai log");
    painter->setColor(0x00A0A0A0);
    painter->drawLine(x + 4, y + 20, x + m_w - 8, y + 20);

    if (m_loadActive) {
        int barX = x + 8, barY = y + 25, barW = m_w - 16;
        painter->setColor(0x00304050);
        painter->fillRect(barX, barY, barW, 10);
        painter->setColor(0x0000D8FF);
        painter->fillRect(barX, barY, (barW * (int)m_loadPercent) / 100, 10);
        char progress[32] = "Loading model: ";
        int n = 15;
        if (m_loadPercent >= 100) progress[n++] = '1', progress[n++] = '0', progress[n++] = '0';
        else if (m_loadPercent >= 10) progress[n++] = '0' + (m_loadPercent / 10), progress[n++] = '0' + (m_loadPercent % 10);
        else progress[n++] = '0' + m_loadPercent;
        progress[n++] = '%'; progress[n] = 0;
        painter->setColor(0x00FFFFFF);
        painter->drawText(barX + 4, barY + 1, progress);
    }

    int bodyY = m_loadActive ? 38 : 24;
    int logRows = 0;
    if (m_liveLogLen > 0) {
        const char *p = m_liveLog;
        int lines = 0;
        while (*p) { if (*p++ == '\n') ++lines; }
        logRows = lines < 4 ? lines : 4;
        if (logRows == 0) logRows = 1;
        int skipLines = lines - logRows;
        p = m_liveLog;
        while (skipLines > 0 && *p) { if (*p++ == '\n') --skipLines; }
        painter->setColor(0x0000D8FF);
        painter->drawText(x + 8, y + bodyY + 1, "Live AI log:");
        ++bodyY;
        for (int row = 0; row < logRows; ++row) {
            char text[128]; int n = 0;
            while (*p && *p != '\n' && n < 126) text[n++] = *p++;
            while (*p && *p != '\n') ++p;
            if (*p == '\n') ++p;
            text[n] = 0;
            painter->setColor(0x00B8D8A8);
            painter->drawText(x + 8, y + bodyY + 1 + row * 9, text);
        }
        bodyY += logRows * 9 + 5;
    }
    painter->setClipRect(x + 4, y + bodyY, m_w - 8, m_h - bodyY - 24);
    int visible = (m_h - bodyY - 24) / 10;
    int line = 0, skip = m_scrollOffset;
    const char *p = m_output;
    while (skip > 0 && *p) {
        while (*p && *p != '\n') ++p;
        if (*p == '\n') ++p;
        --skip;
    }
    int py = y + bodyY + 2;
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
    painter->setColor(0x0000FF80);
    painter->drawText(x + 8, y + m_h - 14, ">");
    painter->drawText(x + 20, y + m_h - 14, m_command);
}

QDesktopWindow *createAIAssistantApp(QDesktop *desktop)
{
    if (!desktop) return nullptr;
    QIAssistant *app = new QIAssistant(nullptr, "ai-assistant");
    app->setGeometry(0, 0, 700 - 2 * QDesktopWindow::BORDER_W,
                     420 - QDesktopWindow::TITLE_H - 3 * QDesktopWindow::BORDER_W);
    return desktop->addWindow("Hillson AI Terminal", app, 700, 420);
}

extern "C" bool aiassistant_qtKeyPress(void *widget, int qtKey, int unicode, bool shift)
{
    if (!widget) return false;
    return ((QIAssistant*)widget)->keyPressQt(qtKey, unicode, shift);
}
