#include "qaiassistant.h"
#include "qdesktop.h"
#include "qdesktopwindow.h"
#include "qpainter.h"
#include "../ai/agent/include/agent.h"
#include "../ai/agent/include/orchestrator.h"
#include "../ai/agent/include/ebpf.h"
#include "../ai/models/online/deepseek/deepseek_api.h"
#include "../qt/include/qnamespace_qt.h"
#include "chinese_utf8.h"

extern "C" {
#include "libuser.h"
}
extern "C" void desktop_ai_load_pump(uint32_t percent, int force_redraw);

#define AI_GATEWAY_PORT 7778

static char g_aiGatewayIP[16];
static uint32_t g_aiRequestId;
static int text_equal(const char *a, const char *b);
static int orch_status_agent(const char *input, char *out, uint32_t cap);
static int orch_diagnostic_agent(const char *input, char *out, uint32_t cap);

#define AI_DISPLAY_ROW_BYTES 512

/* Return the start of the next visual row.  A visual row ends either at an
 * explicit newline or when the next complete UTF-8 codepoint would cross the
 * available pixel width.  Keeping wrapping here (rather than truncating a
 * byte buffer in paintEvent) guarantees that no UTF-8 sequence is split and
 * that every byte is eventually displayed. */
static const char *ai_next_visual_row(const char *text, int max_pixels,
                                      char *row, int row_capacity)
{
    const char *p = text;
    int pixels = 0;
    int bytes = 0;

    if (row && row_capacity > 0) row[0] = 0;
    if (!text || !*text) return text;
    if (max_pixels < 8) max_pixels = 8;

    while (*p) {
        uint32_t codepoint;
        int available = 0;
        int used;
        int glyph_width;

        if (*p == '\n') {
            ++p;
            break;
        }
        while (available < 4 && p[available]) ++available;
        used = chinese_utf8_decode(p, available, &codepoint);
        if (used <= 0) used = 1;
        glyph_width = (codepoint >= 32u && codepoint <= 126u) ? 8 : 16;

        if (pixels > 0 && pixels + glyph_width > max_pixels) break;
        if (row && bytes + used >= row_capacity) break;
        if (row) {
            for (int i = 0; i < used; ++i) row[bytes + i] = p[i];
        }
        bytes += used;
        pixels += glyph_width;
        p += used;
    }
    if (row && row_capacity > 0) row[bytes] = 0;
    return p;
}

static int ai_visual_row_count(const char *text, int max_pixels)
{
    int rows = 0;
    const char *p = text;
    while (p && *p) {
        const char *next = ai_next_visual_row(p, max_pixels, 0, 0);
        if (!next || next <= p) break;
        p = next;
        ++rows;
    }
    return rows;
}

static int ai_log_rows_for_layout(int available, int has_log,
                                  int load_active)
{
    int line_height = QPainter::textLineHeight();
    int total_rows;
    int output_rows;
    int log_rows;

    if (!has_log || available <= line_height + 5) return 0;
    total_rows = available / line_height;
    if (total_rows < 3) return 1;

    /* During model loading the trace is the primary content.  During normal
     * chat reserve half of the body for wrapped assistant output, otherwise
     * the live-log panel would leave only one visible response row. */
    output_rows = load_active ? 1 : total_rows / 2;
    if (!load_active && output_rows < 4) output_rows = 4;
    log_rows = total_rows - output_rows - 1; /* one row is the log heading */
    return log_rows > 0 ? log_rows : 1;
}

/* Local GGUF inference was removed.  Keep the UI commands explicit instead
 * of retaining a link-time dependency on the deleted inference module. */
static int ai_inference_model_is_loaded(void) { return 0; }
static int ai_inference_test_load_model(uint32_t, void (*)(uint32_t)) { return -1; }
static int ai_inference_load_model(void (*)(uint32_t)) { return -1; }

static int ai_valid_ipv4(const char *ip)
{
    int octets = 0;
    const char *p = ip;
    if (!p || !*p) return 0;
    while (*p) {
        int value = 0, digits = 0;
        while (*p >= '0' && *p <= '9') {
            value = value * 10 + (*p++ - '0');
            if (value > 255) return 0;
            ++digits;
        }
        if (!digits) return 0;
        ++octets;
        if (*p == '.') { ++p; continue; }
        return *p == 0 && octets == 4;
    }
    return 0;
}

/* Remote DeepSeek may request only these registered, read-only local agents.
 * Never interpret model output as a shell command or arbitrary syscall. */
static int ai_run_remote_agent(const char *name, char *result, uint32_t cap)
{
    if (!text_equal(name, "system_status") &&
        !text_equal(name, "memory_check")) return -1;
    return ai_orch_run_agent(name, "", result, cap);
}

static int ai_find_agent_call(const char *text, char *name, uint32_t cap)
{
    static const char marker[] = "[[CALL:";
    const char *p = text;
    while (*p) {
        uint32_t i = 0;
        while (marker[i] && p[i] == marker[i]) ++i;
        if (!marker[i]) {
            p += i;
            const char *start = p;
            while (*p && *p != ']' && *p != ':' && *p != ' ' && *p != '\n') ++p;
            uint32_t n = (uint32_t)(p - start);
            if (*p == ']' && p[1] == ']' && n > 0 && n < cap) {
                for (uint32_t j = 0; j < n; ++j) name[j] = start[j];
                name[n] = 0;
                if (text_equal(name, "system_status") ||
                    text_equal(name, "memory_check")) return 1;
            }
        } else {
            ++p;
        }
    }
    return 0;
}

static int read_ai_log(char *buffer, uint32_t capacity)
{
    int result;
    __asm__ volatile("int $0x80"
        : "=a"(result)
        : "a"(94), "b"(buffer), "c"(capacity)
        : "memory", "cc");
    return result;
}

static int save_ai_log()
{
    int result;
    __asm__ volatile("int $0x80"
        : "=a"(result)
        : "a"(92)
        : "memory", "cc");
    return result;
}

static int orch_status_agent(const char *, char *out, uint32_t cap)
{
    struct ai_mem_stats st;
    if (!out || cap < 2 || ai_get_mem_stats(&st) != 0) return -1;
    const char *prefix = "Memory pages total=";
    uint32_t n = 0;
    while (*prefix && n + 1 < cap) out[n++] = *prefix++;
    const uint32_t values[] = { st.total_pages, st.free_pages, st.used_pages };
    const char *labels[] = { " free=", " used=", "" };
    for (uint32_t item = 0; item < 3 && n + 1 < cap; ++item) {
        char rev[12]; int k = 0;
        uint32_t v = values[item];
        do { rev[k++] = (char)('0' + v % 10); v /= 10; } while (v && k < 11);
        while (k && n + 1 < cap) out[n++] = rev[--k];
        if (item < 2) {
            const char *label = labels[item];
            while (*label && n + 1 < cap) out[n++] = *label++;
        }
    }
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
static QIAssistant *g_aiWindow = 0;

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
    m_commandCursor = 0;
    chinese_ime_init(&m_ime);
    m_historyCount = 0;
    m_historyIndex = -1;
    for (int i = 0; i < 20; ++i) m_history[i][0] = 0;
    m_scrollOffset = 0;
    m_loadPercent = 0;
    m_loadActive = false;
    m_chatMode = false;
    m_liveLogLen = 0;
    m_lastEbpfRun = time_seconds();
    m_ttyId = tty_create();
    m_remotePending = false;
    m_remoteToolCalls = 0;
    m_remoteLastPoll = time_seconds();
    m_remoteOriginalPrompt[0] = 0;
    m_liveLog[0] = 0;
    m_output[0] = 0;
    m_command[0] = 0;
    g_aiWindow = this;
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

QIAssistant::~QIAssistant() { if (g_aiWindow == this) g_aiWindow = 0; }

static int ai_append_decimal(char *out, int used, int value, int cap)
{
    char digits[12];
    unsigned int v = (unsigned int)value;
    int n = 0;
    do { digits[n++] = (char)('0' + v % 10u); v /= 10u; } while (v && n < (int)sizeof(digits));
    while (n && used < cap) out[used++] = digits[--n];
    return used;
}

void QIAssistant::runEbpfAgent(bool automatic)
{
    struct ai_ebpf_event event;
    char report[1100];
    int used = 0, count = 0, rc;
    const char *p = automatic ? "periodic eBPF-Lite; " : "manual eBPF-Lite; ";
    while (*p && used < (int)sizeof(report) - 1) report[used++] = *p++;
    ai_ebpf_report();
    rc = ai_ebpf_selftest();
    p = rc == 0 ? "selftest=PASS; " : "selftest=FAIL; ";
    while (*p && used < (int)sizeof(report) - 1) report[used++] = *p++;
    while (count < 48 && used < (int)sizeof(report) - 24) {
        rc = ai_ebpf_read_kernel_event(&event);
        if (rc <= 0) break;
        if (count) { report[used++] = '|'; report[used++] = ' '; }
        p = "syscall="; while (*p) report[used++] = *p++;
        used = ai_append_decimal(report, used, (int)event.arg0, (int)sizeof(report) - 1);
        ++count;
    }
    if (!count) { p = "kernel_events=none"; while (*p && used < (int)sizeof(report) - 1) report[used++] = *p++; }
    report[used] = 0;
    if (!automatic) {
        appendLine("[ai agent] eBPF-Lite verifier/interpreter command executed.");
        appendLine("[ai agent] Program self-test uses synthetic IRQ/scheduler events.");
        appendLine("[ai agent] Kernel module supplies a bounded syscall-entry event queue.");
        appendLine("[ai agent] Kernel does not execute uploaded eBPF bytecode.");
        append("[ai agent] "); appendLine(report);
    }
    if (!g_aiGatewayIP[0]) {
        if (!automatic) appendLine("[ai agent] Remote log not sent: configure ai agent server first.");
        return;
    }
    rc = net_set_device("wlan1");
    if (rc >= 0) rc = net_send_udp(g_aiGatewayIP, 7778, report, used);
    if (!automatic) {
        if (rc < 0) { append("[ai agent] Remote eBPF log send failed, error="); appendNumber((uint32_t)(-rc)); appendLine(""); }
        else appendLine("[ai agent] Telemetry sent to remote_log.py at UDP 7778.");
    }
}

int QIAssistant::periodicAgent()
{
    int output_changed = 0;
    uint32_t now = time_seconds();
    if (m_remotePending && now != m_remoteLastPoll) {
        char answer[1200];
        m_remoteLastPoll = now;
        int rc = deepseek_api_poll(answer, sizeof(answer));
        if (rc != 0) {
            m_remotePending = false;
            if (rc < 0) {
                if (rc == -5) appendLine("[API] DeepSeek bridge timed out after 60 seconds.");
                else { append("[API] DeepSeek request failed, error="); appendNumber((uint32_t)(-rc)); appendLine(""); }
            } else {
                char agent_name[32];
                if (ai_find_agent_call(answer, agent_name, sizeof(agent_name))) {
                    char agent_result[AI_ORCH_RESULT_MAX];
                    char continuation[504];
                    if (m_remoteToolCalls >= 3) {
                        appendLine("[Agent] Tool-call limit reached; no additional action was run.");
                    } else if (ai_run_remote_agent(agent_name, agent_result,
                                                   sizeof(agent_result)) != 0) {
                        appendLine("[Agent] Tool failed; refusing further tool calls.");
                    } else {
                        ++m_remoteToolCalls;
                        append("[ai agent] Running read-only local agent: ");
                        appendLine(agent_name);
                        const char *prefix = "Agent result: ";
                        int n = 0;
                        while (*prefix && n < (int)sizeof(continuation) - 1)
                            continuation[n++] = *prefix++;
                        for (int i = 0; agent_result[i] &&
                             n < (int)sizeof(continuation) - 1; ++i)
                            continuation[n++] = agent_result[i];
                        prefix = "\nAnswer the original request in its requested "
                                 "language (default: Simplified Chinese)."
                                 "\nOriginal user request: ";
                        while (*prefix && n < (int)sizeof(continuation) - 1)
                            continuation[n++] = *prefix++;
                        for (int i = 0; m_remoteOriginalPrompt[i] &&
                             n < (int)sizeof(continuation) - 1; ++i)
                            continuation[n++] = m_remoteOriginalPrompt[i];
                        continuation[n] = 0;
                        uint32_t request_id = ++g_aiRequestId;
                        rc = deepseek_api_begin(g_aiGatewayIP, AI_GATEWAY_PORT,
                                                request_id, continuation);
                        if (rc == 0) {
                            m_remotePending = true;
                            m_remoteLastPoll = now;
                            appendLine("[ai agent] Continuing with local result...");
                        } else {
                            append("[API] Could not send Agent result, error=");
                            appendNumber((uint32_t)(-rc));
                            appendLine("");
                        }
                    }
                } else {
                    appendLine("[ai agent] DeepSeek response received:");
                    appendLine(answer);
                }
            }
            output_changed = 1;
        }
    }

    if ((uint32_t)(now - m_lastEbpfRun) < 600U) return output_changed;
    m_lastEbpfRun = now;
    runEbpfAgent(true);
    return 1;
}

extern "C" int aiassistant_periodic(void)
{
    return g_aiWindow ? g_aiWindow->periodicAgent() : 0;
}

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
    scrollOutputToEnd();
}

int QIAssistant::outputTextWidth() const
{
    int width = m_w - 16;
    return width > 8 ? width : 8;
}

int QIAssistant::outputVisibleRows() const
{
    int body_y = m_loadActive ? 38 : 24;
    int ime_height = m_ime.enabled ? QPainter::textLineHeight() : 0;
    int available = m_h - body_y - 24 - ime_height;
    int log_panel_height = 0;
    int log_rows = ai_log_rows_for_layout(available, m_liveLogLen > 0,
                                          m_loadActive);
    if (log_rows > 0) {
        log_panel_height = (log_rows + 1) * QPainter::textLineHeight();
    }
    int output_height = available - log_panel_height;
    if (output_height < 0) output_height = 0;
    return output_height / QPainter::textLineHeight();
}

int QIAssistant::outputLineCount() const
{
    return ai_visual_row_count(m_output, outputTextWidth());
}

void QIAssistant::scrollOutputToEnd()
{
    int lines = outputLineCount();
    int visible = outputVisibleRows();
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
    appendLine("  ai agent server IPv4 - set DeepSeek host bridge address");
    appendLine("  ai agent ask TEXT - ask DeepSeek as a local read-only Agent");
    appendLine("  ai agent ebpf - run the eBPF-Lite safety sample");
    appendLine("  api server IPv4 - alias for ai agent server");
    appendLine("  ask TEXT   - ask DeepSeek and enter ask> conversation mode");
    appendLine("  exit       - leave ask> conversation mode");
    appendLine("  DeepSeek may call read-only system_status/memory_check agents");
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

void QIAssistant::askGranite(const char *prompt)
{
    if (!g_aiGatewayIP[0]) {
        appendLine("[API] Set relay first: api server <relay IPv4>");
        return;
    }
    if (m_remotePending) {
        appendLine("[API] A DeepSeek request is already in progress.");
        return;
    }
    int originalLen = 0;
    while (prompt[originalLen] &&
           originalLen < (int)sizeof(m_remoteOriginalPrompt) - 1) {
        m_remoteOriginalPrompt[originalLen] = prompt[originalLen];
        ++originalLen;
    }
    m_remoteOriginalPrompt[originalLen] = 0;
    int rc = deepseek_api_begin(g_aiGatewayIP, AI_GATEWAY_PORT,
                                ++g_aiRequestId, prompt);
    if (rc < 0) {
        append("[API] Could not start DeepSeek request, error=");
        appendNumber((uint32_t)(-rc));
        append(" stage=");
        appendNumber((uint32_t)deepseek_api_last_stage());
        append(" transport=");
        int tx = deepseek_api_last_transport_result();
        if (tx < 0) { append("-"); appendNumber((uint32_t)(-tx)); }
        else appendNumber((uint32_t)tx);
        appendLine("");
        return;
    }
    m_remotePending = true;
    m_remoteToolCalls = 0;
    m_remoteLastPoll = time_seconds();
    append("[ai agent] Request queued: request_id=");
    appendNumber(g_aiRequestId);
    appendLine("; network send is asynchronous; waiting up to 60 seconds.");
}

void QIAssistant::executeCommand()
{
    m_command[m_commandLen] = 0;
    appendLine("");
    const char *cmd = m_command;
    while (*cmd == ' ') ++cmd;

    if (*cmd) {
        int slot = m_historyCount % 20;
        int i = 0;
        while (cmd[i] && i < (int)sizeof(m_history[slot]) - 1) {
            m_history[slot][i] = cmd[i];
            ++i;
        }
        m_history[slot][i] = 0;
        ++m_historyCount;
        m_historyIndex = -1;
    }

    if (m_chatMode) {
        if (text_equal(cmd, "exit")) {
            m_chatMode = false;
            appendLine("[API] Conversation mode ended.");
        } else if (*cmd) {
            askGranite(cmd);
        }
        m_commandLen = 0;
        m_commandCursor = 0;
        m_command[0] = 0;
        append(m_chatMode ? "ask> " : "> ");
        return;
    }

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
            /* Never write to USB from inside the read/progress path.  Export
             * only after the synchronous model read has returned, avoiding
             * nested FAT32 I/O against the same device. */
            int log_rc = save_ai_log();
            appendLine(log_rc == 0 ? "[AI log] Automatically saved to /usb/AI.log." :
                                     "[AI log] Automatic save failed; USB may be unavailable.");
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
            /* Keep disk writes out of the USB read callback to prevent
             * reentrant FAT32/MSC activity. */
            int log_rc = save_ai_log();
            appendLine(log_rc == 0 ? "[AI log] Automatically saved to /usb/AI.log." :
                                     "[AI log] Automatic save failed; USB may be unavailable.");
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
    } else if (ai_starts_with(cmd, "ai agent server ") ||
               ai_starts_with(cmd, "api server ")) {
        int prefix_len = ai_starts_with(cmd, "ai agent server ") ? 16 : 11;
        const char *ip = cmd + prefix_len;
        if (!ai_valid_ipv4(ip)) {
            appendLine("[API] Usage: ai agent server <DeepSeek bridge IPv4>");
        } else {
            int i = 0;
            while (ip[i] && i < (int)sizeof(g_aiGatewayIP) - 1) {
                g_aiGatewayIP[i] = ip[i];
                ++i;
            }
            g_aiGatewayIP[i] = 0;
            append("[API] DeepSeek Agent bridge set to "); appendLine(g_aiGatewayIP);
        }
    } else if (text_equal(cmd, "ai agent ebpf")) {
        m_lastEbpfRun = time_seconds();
        runEbpfAgent(false);
    } else if (text_equal(cmd, "ai agent")) {
        appendLine("[ai agent] Remote DeepSeek plus local read-only Agent.");
        appendLine("[ai agent] Commands: ai agent server IPv4 | ai agent ask TEXT | ai agent ebpf");
        appendLine("[ai agent] Kernel syscall events are sampled every 10 minutes.");
    } else if (ai_starts_with(cmd, "ai agent ask ")) {
        const char *prompt = cmd + 13;
        while (*prompt == ' ') ++prompt;
        if (!*prompt) appendLine("[Usage] ai agent ask <question>");
        else if (!g_aiGatewayIP[0])
            appendLine("[API] Set DeepSeek bridge first: ai agent server <bridge IPv4>");
        else {
            m_chatMode = true;
            askGranite(prompt);
        }
    } else if (ai_starts_with(cmd, "ask ")) {
        if (!g_aiGatewayIP[0]) {
            appendLine("[API] Set bridge first: ai agent server <bridge IPv4>");
        } else {
            m_chatMode = true;
            askGranite(cmd + 4);
        }
    } else if (*cmd) appendLine("Unknown command. Type help.");

    m_commandLen = 0;
    m_commandCursor = 0;
    m_command[0] = 0;
    append(m_chatMode ? "ask> " : "> ");
}

bool QIAssistant::insertUtf8(const char *text)
{
    int bytes = 0;
    if (!text) return false;
    while (text[bytes]) ++bytes;
    if (!bytes || m_commandLen + bytes >= (int)sizeof(m_command)) return false;
    for (int i = m_commandLen; i >= m_commandCursor; --i)
        m_command[i + bytes] = m_command[i];
    for (int i = 0; i < bytes; ++i) m_command[m_commandCursor + i] = text[i];
    m_commandCursor += bytes;
    m_commandLen += bytes;
    m_historyIndex = -1;
    return true;
}

bool QIAssistant::keyPressQt(int qtKey, int unicode, int modifiers)
{
    if (qtKey == Qt::Key_Space && (modifiers & Qt::ControlModifier)) {
        chinese_ime_toggle(&m_ime);
        return true;
    }
    if (m_ime.enabled && m_ime.composition_len) {
        if (qtKey == Qt::Key_Escape) { chinese_ime_clear(&m_ime); return true; }
        if (qtKey == Qt::Key_Backspace) { chinese_ime_backspace(&m_ime); return true; }
        if (qtKey == Qt::Key_Left) {
            chinese_ime_move_selection(&m_ime, -1); return true;
        }
        if (qtKey == Qt::Key_Right) {
            chinese_ime_move_selection(&m_ime, 1); return true;
        }
        if (qtKey == Qt::Key_Up) {
            chinese_ime_change_page(&m_ime, -1); return true;
        }
        if (qtKey == Qt::Key_Down) {
            chinese_ime_change_page(&m_ime, 1); return true;
        }
        if (qtKey == Qt::Key_PageUp || unicode == '-') {
            chinese_ime_change_page(&m_ime, -1); return true;
        }
        if (qtKey == Qt::Key_PageDown || unicode == '=') {
            chinese_ime_change_page(&m_ime, 1); return true;
        }
        if (qtKey == Qt::Key_Return || qtKey == Qt::Key_Enter ||
            unicode == ' ' || (unicode >= '1' && unicode <= '5')) {
            char selected[5];
            int slot = (unicode >= '1' && unicode <= '5') ? unicode - '1' :
                       chinese_ime_selected_slot(&m_ime);
            if (chinese_ime_select(&m_ime, slot, selected)) insertUtf8(selected);
            return true;
        }
    }
    if (m_ime.enabled && chinese_ime_input_letter(&m_ime, unicode)) return true;
    if (qtKey == Qt::Key_Return || qtKey == Qt::Key_Enter) {
        executeCommand();
        return true;
    }
    if (qtKey == Qt::Key_Backspace) {
        if (m_commandCursor > 0) {
            int previous = chinese_utf8_prev_offset(m_command, m_commandLen,
                                                     m_commandCursor);
            int removed = m_commandCursor - previous;
            for (int i = previous; i <= m_commandLen - removed; ++i)
                m_command[i] = m_command[i + removed];
            m_commandLen -= removed;
            m_commandCursor = previous;
            m_command[m_commandLen] = 0;
        }
        return true;
    }
    if (qtKey == Qt::Key_Delete) {
        if (m_commandCursor < m_commandLen) {
            int next = chinese_utf8_next_offset(m_command, m_commandLen,
                                                 m_commandCursor);
            int removed = next - m_commandCursor;
            for (int i = m_commandCursor; i <= m_commandLen - removed; ++i)
                m_command[i] = m_command[i + removed];
            m_commandLen -= removed;
            m_command[m_commandLen] = 0;
        }
        return true;
    }
    if (qtKey == Qt::Key_Left) {
        m_commandCursor = chinese_utf8_prev_offset(m_command, m_commandLen,
                                                    m_commandCursor); return true;
    }
    if (qtKey == Qt::Key_Right) {
        m_commandCursor = chinese_utf8_next_offset(m_command, m_commandLen,
                                                    m_commandCursor); return true;
    }
    if (qtKey == Qt::Key_Up) {
        if (m_historyCount > 0) {
            if (m_historyIndex < 0) m_historyIndex = m_historyCount - 1;
            else if (m_historyIndex > 0) --m_historyIndex;
            const char *h = m_history[m_historyIndex % 20];
            int n = 0; while (h[n] && n < (int)sizeof(m_command) - 1) { m_command[n] = h[n]; ++n; }
            m_command[n] = 0; m_commandLen = m_commandCursor = n;
        } else if (m_scrollOffset > 0) --m_scrollOffset;
        return true;
    }
    if (qtKey == Qt::Key_Down) {
        if (m_historyIndex >= 0) {
            ++m_historyIndex;
            if (m_historyIndex >= m_historyCount) {
                m_historyIndex = -1; m_commandLen = m_commandCursor = 0; m_command[0] = 0;
            } else {
                const char *h = m_history[m_historyIndex % 20];
                int n = 0; while (h[n] && n < (int)sizeof(m_command) - 1) { m_command[n] = h[n]; ++n; }
                m_command[n] = 0; m_commandLen = m_commandCursor = n;
            }
        } else ++m_scrollOffset;
        return true;
    }
    if (unicode >= 32) {
        char encoded[5]; int bytes = chinese_utf8_encode((uint32_t)unicode, encoded);
        encoded[bytes] = 0;
        return insertUtf8(encoded);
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
    char snapshot[16384];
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
    scrollOutputToEnd();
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
    int imeHeight = m_ime.enabled ? QPainter::textLineHeight() : 0;
    int available = m_h - bodyY - 24 - imeHeight;
    int logRows = ai_log_rows_for_layout(available, m_liveLogLen > 0,
                                         m_loadActive);
    int logPanelHeight = 0;
    if (logRows > 0) {
        logPanelHeight = QPainter::textLineHeight() +
                         logRows * QPainter::textLineHeight();
    }
    int outputHeight = available - logPanelHeight;
    if (outputHeight < 0) outputHeight = 0;
    painter->setClipRect(x + 4, y + bodyY, m_w - 8, outputHeight);
    int visible = outputHeight / QPainter::textLineHeight();
    int totalLines = outputLineCount();
    int maxScroll = totalLines > visible ? totalLines - visible : 0;
    if (m_scrollOffset > maxScroll) m_scrollOffset = maxScroll;
    if (m_scrollOffset < 0) m_scrollOffset = 0;
    int line = 0, skip = m_scrollOffset;
    const char *p = m_output;
    while (skip > 0 && *p) {
        const char *next = ai_next_visual_row(p, outputTextWidth(), 0, 0);
        if (!next || next <= p) break;
        p = next;
        --skip;
    }
    int py = y + bodyY + 2;
    while (*p && line < visible) {
        char row[AI_DISPLAY_ROW_BYTES];
        const char *next = ai_next_visual_row(p, outputTextWidth(), row,
                                              sizeof(row));
        if (!next || next <= p) break;
        painter->setColor(0x00D0E8D0);
        painter->drawText(x + 8, py, row);
        p = next;
        py += QPainter::textLineHeight();
        ++line;
    }
    painter->clearClip();

    /* Keep the live trace docked at the bottom, directly above the command
     * prompt, so it remains visible while command output scrolls above it. */
    if (logRows > 0) {
        int panelX = x + 4;
        /* Fill from the bottom prompt up to the start of command output;
         * unused rows above the newest log lines remain intentionally blank. */
        int panelY = y + m_h - 24 - imeHeight - logPanelHeight;
        int panelW = m_w - 8;
        painter->setColor(0x0018202C);
        painter->fillRect(panelX, panelY, panelW, logPanelHeight);
        painter->setColor(0x0000D8FF);
        painter->drawText(x + 8, panelY + 2, "Live AI log (latest):");

        const char *p = m_liveLog;
        int lines = ai_visual_row_count(m_liveLog, outputTextWidth());
        int skipLines = lines - logRows;
        while (skipLines > 0 && *p) {
            const char *next = ai_next_visual_row(p, outputTextWidth(), 0, 0);
            if (!next || next <= p) break;
            p = next;
            --skipLines;
        }
        for (int row = 0; row < logRows && *p; ++row) {
            char text[AI_DISPLAY_ROW_BYTES];
            const char *next = ai_next_visual_row(p, outputTextWidth(), text,
                                                  sizeof(text));
            if (!next || next <= p) break;
            p = next;
            painter->setColor(0x00B8D8A8);
            painter->drawText(x + 8,
                              panelY + QPainter::textLineHeight() +
                              row * QPainter::textLineHeight(), text);
        }
    }

    painter->setColor(0x00FFFFFF);
    painter->setColor(0x0000FF80);
    int inputY = y + m_h - 14 - imeHeight;
    painter->drawText(x + 8, inputY, ">");
    painter->setClipRect(x + 20, inputY, m_w - 24, QPainter::textLineHeight());
    painter->drawText(x + 20, inputY, m_command);
    int caretX = x + 20 + painter->textWidthBytes(m_command, m_commandCursor);
    painter->fillRect(caretX, inputY, 2, QPainter::textLineHeight() - 2);
    painter->clearClip();
    if (m_ime.enabled) {
        char candidates[128];
        painter->setColor(0x0000D8FF);
        painter->drawText(x + 8, y + m_h - QPainter::textLineHeight(),
                          chinese_ime_candidates(&m_ime, candidates, sizeof(candidates)));
    }
}

QDesktopWindow *createAIAssistantApp(QDesktop *desktop)
{
    if (!desktop) return nullptr;
    QIAssistant *app = new QIAssistant(nullptr, "ai-assistant");
    app->setGeometry(0, 0, 700 - 2 * QDesktopWindow::BORDER_W,
                     420 - QDesktopWindow::TITLE_H - 3 * QDesktopWindow::BORDER_W);
    return desktop->addWindow("Hillson AI Terminal", app, 700, 420);
}

extern "C" bool aiassistant_qtKeyPress(void *widget, int qtKey, int unicode, int modifiers)
{
    if (!widget) return false;
    return ((QIAssistant*)widget)->keyPressQt(qtKey, unicode, modifiers);
}
