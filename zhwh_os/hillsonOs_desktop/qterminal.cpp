/**
 * @file qterminal.cpp
 * @brief Virtual terminal â€?command-line interface in a desktop window
 *
 * Supports: help, lspci, net, usb, mem, clear, echo, fb
 */
#include "qterminal.h"
#include "qdesktop.h"
#include "qdesktopwindow.h"
#include "qpainter.h"
#include "qaiassistant.h"
#include "../ai/models/online/deepseek/deepseek_api.h"
#include "../qt/include/qnamespace_qt.h"
#include "chinese_utf8.h"

extern "C" {
#include "libuser.h"
#include "../ai/agent/include/agent.h"
int lsdisk(const char *path, char *buf, int max);
int lspci(void);
int net_ifconfig(void);
int net_ping(const char *ip);
int rtl8139_init_user(void);
int e1000_init_user(const char *dev);
int net_set_device(const char *name);
int net_ifup(const char *dev);
int net_arp(const char *dev, int scan);
int net_dump_regs(const char *dev);
int net_send_udp(const char *ip, int port, const char *data, int len);
int net_bind_udp(int port);
int net_recv_udp(char *buf, int len);
int net_poll_rx(void);
int wifi_scan(void);
int wifi_connect(const char *ssid, const char *password);
int wifi_disconnect(void);
int execv(const char *path, char *const argv[]);
}
extern "C" void desktop_ai_load_pump(uint32_t percent, int force_redraw);

#define TERM_BUF_MAX 131072
static QDesktop *g_terminalDesktop;
static char g_agentGatewayIP[16];
static unsigned int g_agentRequestId;
static char g_printerTextBuffer[4097];

static void decstr(int v, char *out);

static bool term_equal(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b && *a == *b) { ++a; ++b; }
    return *a == 0 && *b == 0;
}

static bool term_valid_ipv4(const char *ip) {
    int octets = 0;
    while (ip && *ip) {
        int value = 0, digits = 0;
        while (*ip >= '0' && *ip <= '9') {
            value = value * 10 + (*ip++ - '0');
            if (value > 255) return false;
            ++digits;
        }
        if (!digits) return false;
        ++octets;
        if (*ip == '.') ++ip;
        else return *ip == 0 && octets == 4;
    }
    return false;
}

static bool term_parse_ipv4(const char *text, uint32_t *result) {
    uint32_t ip = 0;
    if (!text || !result) return false;
    for (int part = 0; part < 4; ++part) {
        int value = 0, digits = 0;
        while (*text >= '0' && *text <= '9') {
            value = value * 10 + (*text++ - '0');
            if (value > 255) return false;
            ++digits;
        }
        if (!digits) return false;
        ip = (ip << 8) | (uint32_t)value;
        if (part < 3) {
            if (*text++ != '.') return false;
        } else if (*text) return false;
    }
    *result = ip;
    return true;
}

static bool term_parse_mac(const char *text, uint8_t mac[6]) {
    int length = 0;
    if (!text || !mac) return false;
    while (text[length] && text[length] != ' ') ++length;
    if (length != 17) return false;
    for (int i = 0; i < 6; ++i) {
        int hi, lo;
        char a = text[i * 3], b = text[i * 3 + 1];
        if (a >= '0' && a <= '9') hi = a - '0';
        else if (a >= 'a' && a <= 'f') hi = a - 'a' + 10;
        else if (a >= 'A' && a <= 'F') hi = a - 'A' + 10;
        else return false;
        if (b >= '0' && b <= '9') lo = b - '0';
        else if (b >= 'a' && b <= 'f') lo = b - 'a' + 10;
        else if (b >= 'A' && b <= 'F') lo = b - 'A' + 10;
        else return false;
        mac[i] = (uint8_t)((hi << 4) | lo);
        if (i < 5 && text[i * 3 + 2] != ':') return false;
    }
    return true;
}

static bool term_agent_call(const char *text, char *name, int cap) {
    const char *marker = "[[CALL:";
    while (*text) {
        int i = 0;
        while (marker[i] && text[i] == marker[i]) ++i;
        if (!marker[i]) {
            text += i;
            const char *start = text;
            while (*text && *text != ']' && *text != ' ' && *text != '\n') ++text;
            int n = (int)(text - start);
            if (*text == ']' && text[1] == ']' && n > 0 && n < cap) {
                for (int j = 0; j < n; ++j) name[j] = start[j];
                name[n] = 0;
                return term_equal(name, "system_status") || term_equal(name, "memory_check");
            }
        } else ++text;
    }
    return false;
}

static int terminal_run_readonly_agent(const char *name, char *out, int cap) {
    struct ai_mem_stats st;
    if (ai_get_mem_stats(&st) != 0) return -1;
    if (term_equal(name,"system_status")) {
        char a[16],b[16],c[16]; decstr((int)st.total_pages,a); decstr((int)st.free_pages,b); decstr((int)st.used_pages,c);
        int n=0; const char *p="Memory pages total="; while(*p && n<cap-1)out[n++]=*p++;
        p=a; while(*p&&n<cap-1)out[n++]=*p++; p=" free="; while(*p&&n<cap-1)out[n++]=*p++;
        p=b; while(*p&&n<cap-1)out[n++]=*p++; p=" used="; while(*p&&n<cap-1)out[n++]=*p++;
        p=c; while(*p&&n<cap-1)out[n++]=*p++; out[n]=0; return 0;
    }
    if (term_equal(name,"memory_check")) {
        const char *p=(st.total_pages && st.free_pages*10u>=st.total_pages) ?
            "Diagnostic passed: free memory threshold OK" : "Diagnostic warning: low or unavailable memory";
        int n=0; while(*p && n<cap-1)out[n++]=*p++; out[n]=0;
        return st.total_pages && st.free_pages*10u>=st.total_pages ? 0 : 1;
    }
    return -1;
}

void QTerminal::runAgentAsk(const char *prompt) {
    if (!g_agentGatewayIP[0]) { appendOutput("Agent bridge not set. Use: ai agent server <IPv4>\n"); return; }
    if (m_agentAskPending) { appendOutput("[ai agent] A request is already in progress.\n"); return; }
    int rc = deepseek_api_begin(g_agentGatewayIP, 7778,
                                ++g_agentRequestId, prompt);
    if (rc < 0) {
        appendOutput(rc == -7 ? "[ai agent] Another DeepSeek request is active.\n" :
                     "[ai agent] Could not send UDP request; see AI window diagnostics.\n");
        return;
    }
    m_agentAskPending = true;
    m_agentToolCalls = 0;
    m_agentLastPoll = time_seconds();
    appendOutput("[ai agent] Request queued; network send is asynchronous; waiting up to 60 seconds.\n");
}

// PS/2 Set1 scancode â†?ASCII (US QWERTY, no shift handling here â€?shift passed in)
static char sc2a(int sc, bool sh) {
    static const char t1[] = {
        0,0,'1','2','3','4','5','6','7','8','9','0','-','=','\b',
        '\t','q','w','e','r','t','y','u','i','o','p','[',']','\n',
        0,'a','s','d','f','g','h','j','k','l',';','\'','`',
        0,'\\','z','x','c','v','b','n','m',',','.','/',0,'*',0,' '
    };
    static const char t2[] = {
        0,0,'!','@','#','$','%','^','&','*','(',')','_','+','\b',
        '\t','Q','W','E','R','T','Y','U','I','O','P','{','}','\n',
        0,'A','S','D','F','G','H','J','K','L',':','"','~',
        0,'|','Z','X','C','V','B','N','M','<','>','?',0,'*',0,' '
    };
    if (sc >= (int)sizeof(t1)) return 0;
    return sh ? t2[sc] : t1[sc];
}

// Hex helpers
static char hex(uint8_t n) { return "0123456789ABCDEF"[n & 0xF]; }

static void decstr(int v, char *out) {
    char tmp[16];
    int p = 0;
    int o = 0;
    if (v < 0) {
        out[o++] = '-';
        v = -v;
    }
    do {
        tmp[p++] = (char)('0' + (v % 10));
        v /= 10;
    } while (v && p < (int)sizeof(tmp));
    while (p > 0)
        out[o++] = tmp[--p];
    out[o] = 0;
}

static int termLineCount(const char *s) {
    int lines = 1;
    if (!s || !*s)
        return 0;
    while (*s) {
        if (*s == '\n')
            lines++;
        s++;
    }
    return lines;
}

QTerminal::QTerminal(QWidget *parent, const char *name)
    : QWidget(parent, name)
{
    m_bgColor = 0x00101018;
    m_bufMax = TERM_BUF_MAX;
    m_buf = new char[m_bufMax];
    m_buf[0] = 0; m_bufLen = 0;
    m_cmdLen = 0; m_cmdCursor = 0; m_cmdBuf[0] = 0;
    chinese_ime_init(&m_ime);
    m_scrollOffset = 0;
    m_histCount = 0; m_histIdx = -1;
    m_usbLogPaging = false;
    m_usbLogOffset = 0;
    m_ttyId = tty_create();
    m_execPid = -1;
    m_agentChatMode = false;
    m_agentAskPending = false;
    m_agentToolCalls = 0;
    m_agentLastPoll = time_seconds();
    m_udpServerSocket = -1;
    m_udpServerPort = 0;
    m_udpServerPackets = 0;
    m_udpServerBytes = 0;
    m_arpInterface[0] = 'a'; m_arpInterface[1] = 'u';
    m_arpInterface[2] = 't'; m_arpInterface[3] = 'o';
    m_arpInterface[4] = 0;
    for (int i = 0; i < 20; i++) m_history[i][0] = 0;
    appendOutput("HillsonOS Terminal v1.0\nType 'help' for commands.\n");
    appendPrompt();
}

QTerminal::~QTerminal() {
    if (m_udpServerSocket >= 0)
        net_socket_close(m_udpServerSocket);
    delete[] m_buf;
}

bool QTerminal::drainTtyOutput() {
    if (m_ttyId < 0) return false;
    bool received = false;
    char chunk[513];
    for (int pass = 0; pass < 16; ++pass) {
        int n = tty_read(m_ttyId, chunk, 512);
        if (n <= 0) break;
        received = true;
        chunk[n] = 0;
        appendOutput(chunk);
        if (n < 512) break;
    }
    return received;
}

bool QTerminal::periodic() {
    bool output_changed = false;

    /* Always make one bounded network progress step.  ARP replies and queued
     * packets must progress even when the terminal UDP server is disabled. */
    net_poll_rx_step();

    if (m_udpServerSocket >= 0) {
        output_changed = pollUdpServer() || output_changed;
    }

    if (m_agentAskPending) {
        uint32_t now = time_seconds();
        if (now != m_agentLastPoll) {
            char answer[1200];
            m_agentLastPoll = now;
            int rc = deepseek_api_poll(answer, sizeof(answer));
            if (rc != 0) {
                m_agentAskPending = false;
                output_changed = true;
                if (rc < 0) {
                    appendOutput(rc == -5 ? "[ai agent] Bridge timed out after 60 seconds.\n" :
                                            "[ai agent] Remote request failed.\n");
                } else {
                    char tool[32];
                    if (term_agent_call(answer, tool, sizeof(tool))) {
                        if (m_agentToolCalls >= 3) {
                            appendOutput("[ai agent] Tool-call limit reached.\n");
                        } else {
                            char result[160], followup[256];
                            appendOutput("[ai agent] Running read-only local agent: ");
                            appendOutput(tool);
                            appendOutput("\n");
                            if (terminal_run_readonly_agent(tool, result,
                                                           sizeof(result)) != 0) {
                                appendOutput("[ai agent] Local agent failed.\n");
                            } else {
                                const char *p = "Agent result: ";
                                int n = 0;
                                while (*p && n < (int)sizeof(followup) - 1)
                                    followup[n++] = *p++;
                                p = result;
                                while (*p && n < (int)sizeof(followup) - 1)
                                    followup[n++] = *p++;
                                followup[n] = 0;
                                rc = deepseek_api_begin(g_agentGatewayIP, 7778,
                                                        ++g_agentRequestId, followup);
                                if (rc == 0) {
                                    ++m_agentToolCalls;
                                    m_agentAskPending = true;
                                    m_agentLastPoll = now;
                                    appendOutput("[ai agent] Sending local result to DeepSeek...\n");
                                } else {
                                    appendOutput("[ai agent] Could not send local result.\n");
                                }
                            }
                        }
                    } else {
                        appendOutput("DeepSeek: ");
                        appendOutput(answer);
                        appendOutput("\n");
                    }
                }
            }
        }
    }

    if (m_execPid < 0) return output_changed;

    output_changed = drainTtyOutput() || output_changed;
    int state = task_state(m_execPid);
    if (state < 0 || state == 2) {
        int pid = m_execPid;
        m_execPid = -1;
        appendOutput("\nexec finished (pid=");
        char number[16]; decstr(pid, number); appendOutput(number);
        appendOutput(state < 0 ? ", status unavailable)\n" : ", exited)\n");
        return true;
    }
    return output_changed;
}

bool QTerminal::pollUdpServer() {
    bool changed = false;
    char data[1401];

    /* The kernel queue contains at most four datagrams.  Capping the work per
     * GUI iteration prevents a busy sender from starving keyboard/mouse. */
    for (int pass = 0; pass < 4; ++pass) {
        struct net_sockaddr source;
        int n = net_socket_recvfrom(m_udpServerSocket, data, 1400, &source);
        if (n == -1) break;              /* non-blocking: queue is empty */
        if (n < 0) {
            appendOutput("[udp server] receive error; server stopped.\n");
            net_socket_close(m_udpServerSocket);
            m_udpServerSocket = -1;
            m_udpServerPort = 0;
            return true;
        }

        ++m_udpServerPackets;
        m_udpServerBytes += (uint32_t)n;
        changed = true;

        char number[16], ip[16];
        int pos = 0;
        for (int octet = 3; octet >= 0; --octet) {
            char part[4];
            decstr((int)((source.addr >> (octet * 8)) & 255u), part);
            for (int i = 0; part[i]; ++i) ip[pos++] = part[i];
            if (octet) ip[pos++] = '.';
        }
        ip[pos] = 0;
        appendOutput("[udp server] from "); appendOutput(ip);
        appendOutput(":"); decstr((int)source.port, number); appendOutput(number);
        appendOutput(" bytes="); decstr(n, number); appendOutput(number);
        appendOutput(" data=\"");
        int preview = n < 96 ? n : 96;
        char printable[97];
        for (int i = 0; i < preview; ++i) {
            unsigned char c = (unsigned char)data[i];
            printable[i] = (c >= 32 && c <= 126) ? (char)c : '.';
        }
        printable[preview] = 0;
        appendOutput(printable);
        appendOutput(n > preview ? "...\"\n" : "\"\n");

        /* Echo the datagram so a Windows client can verify both directions. */
        int sent = net_socket_sendto(m_udpServerSocket, ip, source.port, data, n);
        if (sent < 0)
            appendOutput("[udp server] echo send failed (ARP/network not ready).\n");
    }
    return changed;
}

void QTerminal::cancelExec() {
    if (m_execPid < 0) return;
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret)
                     : "a"(102), "b"(m_execPid) : "memory", "cc");
    appendOutput(ret == 0 ? "\nexec: cancel requested; waiting for child to yield\n" :
                            "\nexec: cancel request failed\n");
}

void QTerminal::appendOutput(const char *s) {
    while (*s) {
        if (m_bufLen >= m_bufMax - 2) {
            /* ç¼“å†²æ»¡äº†: åˆ é™¤å‰?1024 å­—èŠ‚åˆ°ä¸‹ä¸€æ¢è¡Œ */
            int cut = 4096;
            while (cut < m_bufLen && m_buf[cut] != '\n') cut++;
            if (cut >= m_bufLen) cut = m_bufLen / 2;
            int remain = m_bufLen - cut;
            for (int i = 0; i < remain; i++) m_buf[i] = m_buf[cut + i];
            m_bufLen = remain;
        }
        m_buf[m_bufLen++] = *s++;
    }
    m_buf[m_bufLen] = 0;

    int maxLines = (m_h > 12) ? ((m_h - 4) / 10) : 1;
    int totalLines = termLineCount(m_buf);
    m_scrollOffset = totalLines > maxLines ? (totalLines - maxLines) : 0;
}

void QTerminal::appendPrompt() {
    appendOutput(m_agentChatMode ? "\nask> " : "\n> ");
}

static int setConnectLogCapture(int enabled) {
    int ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(54), "b"(enabled)
                     : "memory", "cc");
    return ret;
}

void QTerminal::showUsbLogPage() {
    static char ubuf[1024];
    int len;
    __asm__ volatile("int $0x80":"=a"(len):
                     "a"(90),"b"(ubuf),"c"((int)sizeof(ubuf)),
                     "d"(m_usbLogOffset):"memory");
    if (len <= 0) {
        m_usbLogPaging = false;
        appendOutput("\nNo more USB log data.\n> ");
        return;
    }
    m_usbLogOffset += len;
    ubuf[len] = 0;
    appendOutput(ubuf);
    if (len == (int)sizeof(ubuf) - 1 ||
        m_usbLogOffset % ((int)sizeof(ubuf) - 1) == 0) {
        appendOutput("\n[Enter: next page | Esc: stop]\n");
    } else {
        m_usbLogPaging = false;
        appendOutput("\n[USB log end]\n> ");
    }
}

void QTerminal::scrollUp() { if (m_scrollOffset > 0) m_scrollOffset--; }
void QTerminal::scrollDown() {
    int maxLines = (m_h > 12) ? ((m_h - 4) / 10) : 1;
    int totalLines = termLineCount(m_buf);
    int maxOffset = totalLines > maxLines ? (totalLines - maxLines) : 0;
    if (m_scrollOffset < maxOffset) m_scrollOffset++;
}

void QTerminal::executeCommand(const char *cmd) {
    /* Commit the separately drawn editable line to output history. */
    appendOutput(cmd);
    appendOutput("\n");
    if (m_agentChatMode) {
        const char *p = cmd;
        while (*p == ' ') ++p;
        if (term_equal(p, "exit")) {
            m_agentChatMode = false;
            appendOutput("[ai agent] Conversation mode ended.\n");
        } else if (*p) {
            runAgentAsk(p);
        }
    } else {
        runBuiltin(cmd);
    }
    m_cmdLen = 0; m_cmdCursor = 0; m_cmdBuf[0] = 0;
    appendPrompt();
}

void QTerminal::runBuiltin(const char *cmd) {
    // Skip leading spaces
    while (*cmd == ' ') cmd++;
    if (!*cmd) return;

    const char *rebootCommand = "reboot";
    int rebootLen = 0;
    while (rebootCommand[rebootLen] && cmd[rebootLen] == rebootCommand[rebootLen])
        ++rebootLen;
    if (!rebootCommand[rebootLen]) {
        const char *arg = cmd + rebootLen;
        while (*arg == ' ') ++arg;
        if (!*arg) {
            int result;
            __asm__ volatile("int $0x80" : "=a"(result) : "a"(93) : "memory", "cc");
            appendOutput("Reboot failed: hardware reset did not complete.\n");
            return;
        }
    }

    if (cmd[0]=='l' && cmd[1]=='s' && (cmd[2]==0 || cmd[2]==' ')) {
        const char *a = cmd + 2;
        while (*a == ' ') a++;
        if (!*a) a = "/";
        appendOutput("--- "); appendOutput(a); appendOutput(" ---\n");
        char lbuf[4096];
        int n = lsdisk(a, lbuf, sizeof(lbuf));
        lbuf[sizeof(lbuf) - 1] = 0;
        appendOutput(lbuf);
        if (n < 0 && lbuf[0] == 0)
            appendOutput("ls: failed\n");
        else if (n == 0 && lbuf[0] == 0)
            appendOutput("(empty)\n");
        return;
    }
    if (cmd[0]=='h' && cmd[1]=='e' && cmd[2]=='l' && cmd[3]=='p') {
        appendOutput("Commands:\n");
        appendOutput("  reboot         - restart the computer immediately\n");
        appendOutput("  help ls lspci net usb mem fb clear echo exec java log cat printer\n");
        appendOutput("  log            - show kernel log\n");
        appendOutput("  log usb        - show recent USB driver log\n");
        appendOutput("  log mouse      - show USB mouse/HID state and reports\n");
        appendOutput("  net init rtl  - init RTL8139 NIC\n");
        appendOutput("  net init e1k  - init E1000 NIC\n");
        appendOutput("  usb init      - show USB init state (kernel-managed)\n");
        appendOutput("  usb log       - show USB driver log\n");
        appendOutput("  usb log display on|off - control USB log desktop output\n");
        appendOutput("  usb log save  - save USB driver log to /usb/USB.log\n");
        appendOutput("  ai start      - open the AI assistant window\n");
        appendOutput("  ai agent server <IPv4> - set remote Granite bridge\n");
        appendOutput("  ai agent ask <question> - run remote-backed local Agent\n");
        appendOutput("  ai log save   - save AI runtime log to /usb/AI.log\n");
        appendOutput("  usb status    - show asynchronous USB state\n");
        appendOutput("  ifconfig | net.if - show network interfaces\n");
        appendOutput("  net.up        - bring interface up\n");
        appendOutput("  arp | arp -a  - show ARP table\n");
        appendOutput("  arp <IPv4>    - resolve an IPv4 address\n");
        appendOutput("  arp -d [IPv4] - clear all or one ARP entry\n");
        appendOutput("  arp -i <dev>  - select ARP interface (default: auto)\n");
        appendOutput("  net.arp       - compatibility alias for arp -a\n");
        appendOutput("  net.regs      - dump NIC registers\n");
        appendOutput("  USB logs auto-send via UDP broadcast :9999 (netdebug)\n");
        appendOutput("  ping <ip>     - ping IP address\n");
        appendOutput("  udp_send <ip> <port> <message> - send UDP via wlan1 (max 1472 bytes)\n");
        appendOutput("  udp server start <port> - start non-blocking UDP echo server\n");
        appendOutput("  udp server status|stop  - inspect or stop UDP server\n");
        appendOutput("  net.use <device|auto> - select device for ping and net.send\n");
        appendOutput("  wifi scan | wifi status | wifi disconnect\n");
        appendOutput("  wifi connect <ssid> <password> (quote SSID with spaces)\n");
        appendOutput("  wifi connectlog <ssid> <password> - connect and page full USB log\n");
        appendOutput("  connectlog    - page through the last connect USB log\n");
        appendOutput("  exec <path>   - run ELF program\n");
        appendOutput("  exec log save - save this terminal's exec output to /usb/EXEC.log\n");
        appendOutput("  printer scan | list | status <index> | test <index>\n");
        appendOutput("  printer print <index> <txt-path> - render text as PWG Raster (built-in: /test.txt)\n");
        return;
    }
    if (cmd[0]=='p' && cmd[1]=='r' && cmd[2]=='i' && cmd[3]=='n' &&
        cmd[4]=='t' && cmd[5]=='e' && cmd[6]=='r' &&
        (cmd[7]==0 || cmd[7]==' ')) {
        const char *a=cmd+7; while(*a==' ')++a;
        struct printer_discovered items[8];
        if (term_equal(a,"scan")) {
            appendOutput("Scanning for IPP printers...\n");
            int n=printer_scan();
            if(n<0){appendOutput("Scan failed: connect and configure IPv4 first.\n");return;}
            n=printer_list(items,8);
            if(n<=0){appendOutput("No IPP printers found.\n");return;}
            appendOutput("Discovered printers:\n");
            for(int i=0;i<n;++i){char x[16];decstr(i,x);appendOutput("[");appendOutput(x);appendOutput("] ");appendOutput(items[i].name);appendOutput("\n");}
            return;
        }
        if(term_equal(a,"list")) {
            int n=printer_list(items,8);
            if(n<=0){appendOutput("No cached printers. Run `printer scan`.\n");return;}
            for(int i=0;i<n;++i){char x[16];decstr(i,x);appendOutput("[");appendOutput(x);appendOutput("] ");appendOutput(items[i].name);appendOutput(" ");
                for(int o=3;o>=0;--o){decstr((items[i].address>>(o*8))&255,x);appendOutput(x);appendOutput(o?".":":");}
                decstr(items[i].port,x);appendOutput(x);appendOutput(items[i].path);appendOutput("\n");}
            return;
        }
        bool print=a[0]=='p'&&a[1]=='r'&&a[2]=='i'&&a[3]=='n'&&a[4]=='t'&&a[5]==' ';
        if(print) {
            const char *p=a+6; int index=0,digits=0;
            while(*p>='0'&&*p<='9'){index=index*10+(*p++-'0');++digits;}
            while(*p==' ')++p;
            if(!digits||!*p){appendOutput("Usage: printer print <index> <txt-path>\n");return;}
            /* The terminal has no per-process working directory yet.  Treat
             * a simple relative name as a file in the ramfs root so both
             * `test.txt` and `/test.txt` select the built-in test document. */
            char resolvedPath[256]; const char *path=p;
            if(*p!='/') {
                int pathLength=0;
                while(p[pathLength]&&pathLength<(int)sizeof(resolvedPath)-2)
                    ++pathLength;
                if(p[pathLength]){appendOutput("Text file path is too long.\n");return;}
                resolvedPath[0]='/';
                for(int i=0;i<=pathLength;++i)resolvedPath[i+1]=p[i];
                path=resolvedPath;
            }
            int fd=open(path,O_RDONLY);
            /* SYS_OPEN returns -1 on failure.  A valid opaque kernel file
             * handle can have its sign bit set, so fd<0 is not a safe test. */
            if(fd==-1){appendOutput("Cannot open text file: ");appendOutput(path);
                appendOutput(". Built-in test file is /test.txt; run `ls /`.\n");return;}
            int total=0,n=0;
            while(total<(int)sizeof(g_printerTextBuffer) &&
                  (n=read(fd,g_printerTextBuffer+total,
                          (int)sizeof(g_printerTextBuffer)-total))>0)
                total+=n;
            close(fd);
            if(n<0){appendOutput("Cannot read text file.\n");return;}
            if(total==0){appendOutput("Text file is empty.\n");return;}
            if(total>4096){appendOutput("Text file is too large; maximum is 4096 bytes.\n");return;}
            appendOutput("Rendering text as PWG Raster and submitting...\n");
            int rc=printer_print_text(index,g_printerTextBuffer,total);
            if(rc==0)appendOutput("Printer accepted the PWG Raster document.\n");
            else if(rc==-10)appendOutput("TCP connection failed.\n");
            else if(rc==-11)appendOutput("Print data transmission failed.\n");
            else if(rc==-12)appendOutput("No HTTP/IPP response.\n");
            else if(rc==-13)appendOutput("Printer rejected the PWG Raster job; check UDP IPP status.\n");
            else if(rc==-15)appendOutput("Could not generate the PWG Raster document.\n");
            else if(rc==-20)appendOutput("IPPS requires TLS, which is not available.\n");
            else appendOutput("Invalid printer index, file length, or print failure.\n");
            return;
        }
        bool test=a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t'&&a[4]==' ';
        bool status=a[0]=='s'&&a[1]=='t'&&a[2]=='a'&&a[3]=='t'&&a[4]=='u'&&a[5]=='s'&&a[6]==' ';
        if(test||status){const char *p=a+(test?5:7);int index=0,digits=0;while(*p>='0'&&*p<='9'){index=index*10+(*p++-'0');++digits;}
            if(!digits||*p){appendOutput("Usage: printer status <index> | printer test <index>\n");return;}
            if(test){appendOutput("Submitting PWG Raster test page...\n");int rc=printer_test(index);
                if(rc==0)appendOutput("Printer queued the test page.\n");
                else if(rc==-10)appendOutput("TCP connection failed.\n");
                else if(rc==-11)appendOutput("Print data transmission failed.\n");
                else if(rc==-12)appendOutput("No HTTP/IPP response.\n");
                else if(rc==-13)appendOutput("Printer rejected the IPP/PWG Raster job.\n");
                else if(rc==-15)appendOutput("Could not generate the PWG Raster test page.\n");
                else if(rc==-20)appendOutput("IPPS requires TLS, which is not available.\n");
                else appendOutput("Invalid printer index or print failure.\n");return;}
            struct printer_discovered item;if(printer_status(index,&item)<0){appendOutput("Invalid printer index.\n");return;}
            char x[16];appendOutput("Name: ");appendOutput(item.name);appendOutput("\nAddress: ");for(int o=3;o>=0;--o){decstr((item.address>>(o*8))&255,x);appendOutput(x);appendOutput(o?".":"\n");}
            appendOutput("Port: ");decstr(item.port,x);appendOutput(x);appendOutput("\nPath: ");appendOutput(item.path);appendOutput(item.secure?"\nProtocol: IPPS\n":"\nProtocol: IPP\n");return;}
        appendOutput("Usage: printer scan | list | status <index> | test <index> | print <index> <txt-path>\n");return;
    }
    if (cmd[0]=='c' && cmd[1]=='l' && cmd[2]=='e' && cmd[3]=='a' && cmd[4]=='r') {
        m_bufLen = 0; m_buf[0] = 0;
        return;
    }
    if (cmd[0]=='c' && cmd[1]=='o' && cmd[2]=='n' && cmd[3]=='n' && cmd[4]=='e' && cmd[5]=='c' && cmd[6]=='t' && cmd[7]=='l' && cmd[8]=='o' && cmd[9]=='g' && cmd[10]==0) {
        m_usbLogOffset = 0;
        m_usbLogPaging = true;
        showUsbLogPage();
        return;
    }
    if (cmd[0]=='e' && cmd[1]=='c' && cmd[2]=='h' && cmd[3]=='o') {
        const char *a = cmd + 4;
        while (*a == ' ') a++;
        appendOutput(a); appendOutput("\n");
        return;
    }
    if (cmd[0]=='l' && cmd[1]=='s' && cmd[2]=='p' && cmd[3]=='c') {
        appendOutput("--- PCI Devices ---\n");
        lspci();
        return;
    }
    if ((cmd[0]=='i' && cmd[1]=='f' && cmd[2]=='c' && cmd[3]=='o' &&
         cmd[4]=='n' && cmd[5]=='f' && cmd[6]=='i' && cmd[7]=='g' && cmd[8]==0) ||
        (cmd[0]=='n' && cmd[1]=='e' && cmd[2]=='t' && cmd[3]=='.' &&
         cmd[4]=='i' && cmd[5]=='f' && cmd[6]==0)) {
        struct net_ifinfo {
            char name[16];
            uint8_t mac[6];
            uint16_t mtu;
            uint32_t ip, netmask, gateway, flags;
        } info[16];
        int count;
        __asm__ volatile("int $0x80" : "=a"(count)
                         : "a"(95), "b"(info), "c"(16)
                         : "memory", "cc");
        appendOutput("Network interfaces:\n");
        if (count < 0) {
            appendOutput("  ifconfig: interface query failed\n");
            return;
        }
        if (count == 0) {
            appendOutput("  (no interfaces)\n");
            return;
        }
        for (int i = 0; i < count; ++i) {
            char number[16], byte[3];
            appendOutput(info[i].name);
            appendOutput((info[i].flags & 2u) ? "  [selected]" : "");
            appendOutput((info[i].flags & 4u) ? "  connected\n" :
                         ((info[i].flags & 1u) ? "  available\n" : "  down\n"));
            appendOutput("  mac ");
            for (int b = 0; b < 6; ++b) {
                byte[0] = hex(info[i].mac[b] >> 4);
                byte[1] = hex(info[i].mac[b]); byte[2] = 0;
                appendOutput(byte); appendOutput(b == 5 ? "\n" : ":");
            }
            uint32_t values[3] = {info[i].ip, info[i].netmask, info[i].gateway};
            const char *labels[3] = {"  inet ", "  mask ", "  gateway "};
            for (int v = 0; v < 3; ++v) {
                appendOutput(labels[v]);
                for (int o = 3; o >= 0; --o) {
                    decstr((int)((values[v] >> (o * 8)) & 255u), number);
                    appendOutput(number); appendOutput(o ? "." : "\n");
                }
            }
            appendOutput("  mtu "); decstr(info[i].mtu, number);
            appendOutput(number); appendOutput("\n");
        }
        return;
    }
    if (cmd[0]=='n' && cmd[1]=='e' && cmd[2]=='t' && cmd[3]=='l' && cmd[4]=='o' && cmd[5]=='g') {
        const char *a = cmd + 6; while(*a==' ') a++;
        if(a[0]=='o' && a[1]=='f' && a[2]=='f') {
            appendOutput("netlog off\n");
        } else if(*a) {
            char ip[32], kw[64]; int i=0, port=9999; kw[0]=0;
            while(a[i] && a[i]!=' ' && i<30) { ip[i]=a[i]; i++; } ip[i]=0;
            if(a[i]==' ') { i++; port=0; while(a[i]>='0'&&a[i]<='9'){port=port*10+(a[i]-'0');i++;} }
            if(a[i]==' ') { i++; int j=0; while(a[i]&&j<62) kw[j++]=a[i++]; kw[j]=0; }

            /* 1. sys82: read USB log, filter via edx */
            static char kbuf[4096]; int len = 0;
            __asm__ volatile("int $0x80"
                : "=a"(len)
                : "a"(82), "b"(kbuf), "c"(4096), "d"(kw)
                : "memory");

            /* 2. ç”¨å’Œnet.sendå®Œå…¨ä¸€æ ·çš„æ–¹å¼å‘é€?*/
            if (len > 0) {
                extern int net_send_udp(const char *ip, int port, const char *data, int len);
                int sent = 0;
                while (sent < len) {
                    int chunk = (len - sent > 1400) ? 1400 : (len - sent);
                    net_send_udp(ip, port, kbuf + sent, chunk);
                    sent += chunk;
                }
            }

            char tmp[64]; int p=0; const char *s="netlog -> "; while(*s)tmp[p++]=*s++;
            s=ip; while(*s)tmp[p++]=*s++; tmp[p++]=':';
            int pn=port; char pd[6]; int pi=0; do{pd[pi++]='0'+pn%10;pn/=10;}while(pn);
            while(pi)tmp[p++]=pd[--pi]; tmp[p++]='(';
            pn=len; pi=0; do{pd[pi++]='0'+pn%10;pn/=10;}while(pn);
            while(pi)tmp[p++]=pd[--pi]; tmp[p++]='b'; tmp[p++]=')';
            tmp[p++]='\n'; tmp[p]=0;
            appendOutput(tmp);
        } else {
            appendOutput("usage: netlog <ip> [port]\n");
        }
        return;
    }
    if (cmd[0]=='w' && cmd[1]=='i' && cmd[2]=='f' && cmd[3]=='i' && (cmd[4]==0 || cmd[4]==' ')) {
        const char *a = cmd + 4; while (*a == ' ') a++;
        if (a[0]=='s' && a[1]=='c' && a[2]=='a' && a[3]=='n' && a[4]==0) {
            appendOutput("Scanning Wi-Fi channel 1 (sample mode)...\n");
            int ret = wifi_scan();
            if (ret >= 0) { char n[16]; decstr(ret, n); appendOutput("Scan complete: "); appendOutput(n); appendOutput(" network(s). See 'log usb' for details.\n"); }
            else appendOutput("Wi-Fi scan failed; run `wifi status` and check USB enumeration.\n");
            return;
        }
        if (a[0]=='s' && a[1]=='t' && a[2]=='a' && a[3]=='t' && a[4]=='u' && a[5]=='s' && a[6]==0) {
            int state; __asm__ volatile("int $0x80":"=a"(state):"a"(35):"memory");
            static const char *names[]={"absent","firmware loading","ready","scanning","target found","authenticating","associating","WPA2 handshake","connected","failed"};
            appendOutput("Wi-Fi: "); appendOutput(state>=0 && state<10 ? names[state] : "unavailable"); appendOutput("\n");
            if (state == 8) {
                struct wifi_ifinfo {
                    char name[16]; uint8_t mac[6]; uint16_t mtu;
                    uint32_t ip, netmask, gateway, flags;
                } info[16];
                int count;
                __asm__ volatile("int $0x80" : "=a"(count)
                                 : "a"(95), "b"(info), "c"(16)
                                 : "memory", "cc");
                for (int i = 0; i < count; ++i) {
                    if (!(info[i].flags & 4u)) continue;
                    char number[16], byte[3];
                    appendOutput("Interface: "); appendOutput(info[i].name);
                    appendOutput((info[i].flags & 2u) ? " (selected)\n" : "\n");
                    appendOutput("MAC: ");
                    for (int b = 0; b < 6; ++b) {
                        byte[0]=hex(info[i].mac[b]>>4); byte[1]=hex(info[i].mac[b]); byte[2]=0;
                        appendOutput(byte); appendOutput(b==5 ? "\n" : ":");
                    }
                    uint32_t values[3]={info[i].ip,info[i].netmask,info[i].gateway};
                    const char *labels[3]={"IPv4: ","Netmask: ","Gateway: "};
                    for (int v=0;v<3;++v) {
                        appendOutput(labels[v]);
                        for (int o=3;o>=0;--o) {
                            decstr((int)((values[v]>>(o*8))&255u),number);
                            appendOutput(number); appendOutput(o ? "." : "\n");
                        }
                    }
                }
            } else if (state >= 0 && state != 0) {
                appendOutput("Use: wifi connect <SSID> <password>\n");
            }
            return;
        }
        if (a[0]=='d' && a[1]=='i' && a[2]=='s' && a[3]=='c' && a[4]=='o' && a[5]=='n' && a[6]=='n' && a[7]=='e' && a[8]=='c' && a[9]=='t' && a[10]==0) {
            appendOutput(wifi_disconnect()==0 ? "Wi-Fi disconnected.\n" : "Wi-Fi adapter is absent.\n"); return;
        }
        int captureConnectLog = 0;
        if (a[0]=='c' && a[1]=='o' && a[2]=='n' && a[3]=='n' && a[4]=='e' && a[5]=='c' && a[6]=='t' && a[7]=='l' && a[8]=='o' && a[9]=='g' && a[10]==' ') {
            captureConnectLog = 1;
            a += 10;
        } else if (a[0]=='c' && a[1]=='o' && a[2]=='n' && a[3]=='n' && a[4]=='e' && a[5]=='c' && a[6]=='t' && a[7]==' ') {
            a += 8;
        } else {
            appendOutput("Usage: wifi scan | wifi connect <ssid> <password> | wifi connectlog <ssid> <password> | wifi status | wifi disconnect\n");
            return;
        }
        {
            char ssid[33], password[64]; int si=0, pi=0; while(*a==' ')a++;
            if (*a=='"') { a++; while(*a && *a!='"' && si<32)ssid[si++]=*a++; if(*a=='"')a++; }
            else while(*a && *a!=' ' && si<32)ssid[si++]=*a++;
            ssid[si]=0; while(*a==' ')a++; while(*a && pi<63)password[pi++]=*a++; password[pi]=0;
            if (!si || !pi) { appendOutput("Usage: wifi connect <ssid> <password>\n"); return; }
            if (captureConnectLog)
                setConnectLogCapture(1);
            appendOutput("Connecting to "); appendOutput(ssid); appendOutput("...\n");
            int ret=wifi_connect(ssid,password); for(pi=0;pi<(int)sizeof(password);pi++)password[pi]=0;
            if(ret==0)appendOutput("Wi-Fi connected.\n");
            else if(ret==-95)appendOutput("Associated with AP; WPA2 EAPOL handshake is pending.\n");
            else if(ret==-2)appendOutput("SSID not found.\n");
            else if(ret==-22)appendOutput("Invalid SSID or WPA2 password (8-63 characters).\n");
            else if(ret==-110)appendOutput("Wi-Fi connection timed out; check AP, password, and DHCP.\n");
            else if(ret==-19)appendOutput("Wi-Fi adapter is unavailable or firmware is not ready.\n");
            else if(ret==-5)appendOutput("Wi-Fi device rejected the request or DHCP failed.\n");
            else { appendOutput("Connection failed ret="); char errbuf[16]; decstr(ret, errbuf); appendOutput(errbuf); appendOutput(". Check Wi-Fi kernel log.\n"); }
            if (captureConnectLog) {
                m_usbLogOffset = 0;
                m_usbLogPaging = true;
                showUsbLogPage();
            }
            return;
        }
    }
    if (cmd[0]=='u' && cmd[1]=='s' && cmd[2]=='b' && cmd[3]==' ') {
        const char *a = cmd + 4; while (*a == ' ') a++;
        if (a[0]=='i' && a[1]=='n' && a[2]=='i' && a[3]=='t' && a[4]==0) {
            appendOutput("USB init is kernel-managed; use 'usb status' to follow progress.\n");
            int ret;
            __asm__ volatile("int $0x80":"=a"(ret):"a"(83):"memory");
            if (ret < 0) appendOutput("USB status query failed.\n");
            return;
        }
        if (a[0]=='l' && a[1]=='o' && a[2]=='g') {
            const char *p = a + 3; while (*p == ' ') p++;
            if (p[0]=='d' && p[1]=='i' && p[2]=='s' && p[3]=='p' &&
                p[4]=='l' && p[5]=='a' && p[6]=='y' && p[7]==' ') {
                const char *mode = p + 8;
                int enabled;
                if (mode[0]=='o' && mode[1]=='n' && mode[2]==0) {
                    __asm__ volatile("int $0x80" : "=a"(enabled) :
                                     "a"(86), "b"(1) : "memory");
                    appendOutput("USB log desktop display: ON\n");
                } else if (mode[0]=='o' && mode[1]=='f' && mode[2]=='f' && mode[3]==0) {
                    __asm__ volatile("int $0x80" : "=a"(enabled) :
                                     "a"(86), "b"(0) : "memory");
                    appendOutput("USB log desktop display: OFF\n");
                } else {
                    appendOutput("Usage: usb log display on|off\n");
                }
                return;
            }
            if (p[0]=='s' && p[1]=='a' && p[2]=='v' && p[3]=='e' && p[4]==0) {
                int ret;
                __asm__ volatile("int $0x80":"=a"(ret):"a"(84):"memory");
                appendOutput(ret == 0 ? "Saved to /usb/USB.log\n" :
                                        "Save failed: USB disk/file is not ready.\n");
            } else {
                m_usbLogOffset = 0;
                m_usbLogPaging = true;
                appendOutput("USB log: Enter = next page, Esc = stop\n");
                showUsbLogPage();
            }
            return;
        }
        if (a[0]=='s' && a[1]=='t' && a[2]=='a' && a[3]=='t' &&
            a[4]=='u' && a[5]=='s' && a[6]==0) {
            int state;
            __asm__ volatile("int $0x80":"=a"(state):"a"(85):"memory");
            if (state == 0) appendOutput("USB: off\n");
            else if (state == 1) appendOutput("USB: scanning PCI\n");
            else if (state == 2) appendOutput("USB: xHCI found, asynchronous start pending\n");
            else if (state == 3) appendOutput("USB: controller ready, scanning ports\n");
            else if (state == 4) appendOutput("USB: port scan complete\n");
            else if (state == 5) appendOutput("USB: controller starting in background\n");
            else if (state == 6) appendOutput("USB: controller reset complete, ring setup pending\n");
            else appendOutput("USB: initialization failed\n");
            return;
        }
        appendOutput("Usage: usb init | usb status | usb log | usb log save\n");
        return;
    }
    if (cmd[0]=='a' && cmd[1]=='i' && cmd[2]==' ' && cmd[3]=='a' &&
        cmd[4]=='g' && cmd[5]=='e' && cmd[6]=='n' && cmd[7]=='t' &&
        cmd[8]==' ' ) {
        const char *arg=cmd+9; while(*arg==' ') ++arg;
        if (arg[0]=='s' && arg[1]=='e' && arg[2]=='r' && arg[3]=='v' &&
            arg[4]=='e' && arg[5]=='r' && arg[6]==' ') {
            const char *ip=arg+7; while(*ip==' ') ++ip;
            if (!term_valid_ipv4(ip)) appendOutput("Usage: ai agent server <bridge IPv4>\n");
            else {
                int i=0; while(ip[i] && i<(int)sizeof(g_agentGatewayIP)-1) { g_agentGatewayIP[i]=ip[i]; ++i; }
                g_agentGatewayIP[i]=0;
                appendOutput("AI Agent bridge set to "); appendOutput(g_agentGatewayIP); appendOutput("\n");
            }
        } else if (arg[0]=='a' && arg[1]=='s' && arg[2]=='k' && arg[3]==' ') {
            const char *prompt=arg+4; while(*prompt==' ') ++prompt;
            if (!*prompt) appendOutput("Usage: ai agent ask <question>\n");
            else if (!g_agentGatewayIP[0])
                appendOutput("Agent bridge not set. Use: ai agent server <IPv4>\n");
            else {
                m_agentChatMode = true;
                runAgentAsk(prompt);
            }
        } else {
            appendOutput("Usage: ai agent server <bridge IPv4> | ai agent ask <question>\n");
        }
        return;
    }
    if (cmd[0]=='a' && cmd[1]=='i' && cmd[2]==' ' && cmd[3]=='l' &&
        cmd[4]=='o' && cmd[5]=='g') {
        const char *p = cmd + 6;
        while (*p == ' ') p++;
        if (p[0]=='s' && p[1]=='a' && p[2]=='v' && p[3]=='e' && p[4]==0) {
            int ret;
            __asm__ volatile("int $0x80" : "=a"(ret) : "a"(92) : "memory");
            appendOutput(ret == 0 ? "Saved AI log to /usb/AI.log\n" :
                                    "AI log save failed: no log or USB disk not ready.\n");
        } else {
            appendOutput("Usage: ai log save\n");
        }
        return;
    }
    if (cmd[0]=='u' && cmd[1]=='s' && cmd[2]=='b' && cmd[3]==0) {
        int info = 0;
        __asm__ volatile("int $0x80":"=a"(info):"a"(76),"b"(0):"memory");
        appendOutput("USB Mouse: EP=0x"); char hx[3]; hx[0]=hex(info>>4);hx[1]=hex(info);hx[2]=0; appendOutput(hx);
        appendOutput(" MaxPkt="); char ds[4]; int v=(info>>8)&0xFF; ds[0]='0'+v/100;ds[1]='0'+(v/10)%10;ds[2]='0'+v%10;ds[3]=0; appendOutput(ds);
        appendOutput(" Interval="); v=(info>>16)&0xFF; ds[0]='0'+v/100;ds[1]='0'+(v/10)%10;ds[2]='0'+v%10; appendOutput(ds);
        appendOutput("\n");
        return;
    }
    if (cmd[0]=='k' && cmd[1]=='l' && cmd[2]=='o' && cmd[3]=='g' && cmd[4]=='.') {
        appendOutput("Flushing kernel log via UDP...\n");
        __asm__ volatile("int $0x80"::"a"(81):"memory");
        appendOutput("Done.\n");
        return;
    }
    if (cmd[0]=='m' && cmd[1]=='e' && cmd[2]=='m') {
        appendOutput("--- Memory Stats ---\n");
        __asm__ volatile("int $0x80"::"a"(4):"memory");
        return;
    }
    if (cmd[0]=='f' && cmd[1]=='b') {
        fb_info_t fb;
        if (gui_get_fb_info(&fb)==0) {
            appendOutput("Framebuffer: "); char t[32];
            int p=0;t[p++]='0'+fb.width/1000;t[p++]='0'+(fb.width/100)%10;t[p++]='0'+(fb.width/10)%10;t[p++]='0'+fb.width%10;
            t[p++]='x'; int h=fb.height; t[p++]='0'+h/1000;t[p++]='0'+(h/100)%10;t[p++]='0'+(h/10)%10;t[p++]='0'+h%10;
            t[p++]=' '; t[p++]='0'+fb.bpp/10; t[p++]='0'+fb.bpp%10; t[p++]='b';t[p++]='p';t[p++]='p';t[p]=0;
            appendOutput(t); appendOutput("\n");
        }
        return;
    }
    if (cmd[0]=='a' && cmd[1]=='r' && cmd[2]=='p' &&
        (cmd[3]==0 || cmd[3]==' ')) {
        runArpCommand(cmd + 3);
        return;
    }
    if (cmd[0]=='u' && cmd[1]=='d' && cmd[2]=='p' &&
        (cmd[3]==0 || cmd[3]==' ')) {
        const char *a = cmd + 3;
        while (*a == ' ') ++a;
        if (a[0]=='s' && a[1]=='e' && a[2]=='r' && a[3]=='v' &&
            a[4]=='e' && a[5]=='r' && (a[6]==0 || a[6]==' ')) {
            runUdpServerCommand(a + 6);
            return;
        }
        appendOutput("Usage: udp server start <port> | status | stop\n");
        return;
    }
    if (cmd[0]=='u' && cmd[1]=='d' && cmd[2]=='p' && cmd[3]=='_' &&
        cmd[4]=='s' && cmd[5]=='e' && cmd[6]=='n' && cmd[7]=='d' &&
        (cmd[8]==0 || cmd[8]==' ')) {
        const char *a = cmd + 8;
        char ip[16]; int count=0, port=0, digits=0;
        while (*a==' ') a++;
        /* Validate exactly four decimal IPv4 octets before the syscall. */
        for (int part=0; part<4; part++) {
            int value=0, n=0;
            while (*a>='0' && *a<='9' && n<3) {
                value=value*10+(*a-'0'); ip[count++]=*a++; n++;
            }
            if (!n || value>255 || (part<3 ? *a!='.' : *a!=' ')) {
                appendOutput("Usage: udp_send <IPv4> <port 1..65535> <message>\n");
                return;
            }
            if (part<3) ip[count++]=*a++;
        }
        ip[count]=0;
        while (*a==' ') a++;
        while (*a>='0' && *a<='9' && digits<5) {
            port=port*10+(*a++-'0'); digits++;
        }
        if (!digits || port<1 || port>65535 || *a!=' ') {
            appendOutput("Usage: udp_send <IPv4> <port 1..65535> <message>\n");
            return;
        }
        while (*a==' ') a++;
        int len=0; while (a[len] && len<=1472) len++;
        if (!len || len>1472) {
            appendOutput("UDP message must contain 1..1472 bytes.\n");
            return;
        }
        /* Keep wlan1 selected for subsequent ping/net.send diagnostics. */
        int r=net_set_device("wlan1");
        if (r>=0) r=net_send_udp(ip,port,a,len);
        char value[16], reverse[12]; int n=0, p=0;
        unsigned int v=(unsigned int)(r<0 ? -r : len);
        do { reverse[n++]='0'+v%10; v/=10; } while(v);
        if (r<0) value[p++]='-';
        while(n) value[p++]=reverse[--n]; value[p]=0;
        if (r<0) {
            appendOutput("UDP send failed via wlan1, error=");
            appendOutput(value); appendOutput(". Check Wi-Fi connection and ARP.\n");
        } else {
            appendOutput("UDP submitted via wlan1 to "); appendOutput(ip);
            appendOutput(", payload bytes="); appendOutput(value);
            appendOutput(". Confirm delivery on the server.\n");
        }
        return;
    }
    if (cmd[0]=='p' && cmd[1]=='i' && cmd[2]=='n' && cmd[3]=='g') {
        const char *a = cmd + 4;
        while (*a == ' ') a++;
        appendOutput("Pinging "); appendOutput(a); appendOutput("...\n");
        net_ping(a);
        return;
    }
    if (cmd[0]=='n' && cmd[1]=='e' && cmd[2]=='t' && cmd[3]=='.') {
        if (cmd[4]=='u' && cmd[5]=='s' && cmd[6]=='e' &&
            (cmd[7]==0 || cmd[7]==' ')) {
            const char *a=cmd+7; while(*a==' ') a++;
            char name[16]; int n=0;
            while(a[n] && a[n]!=' ' && n<15) { name[n]=a[n]; n++; }
            name[n]=0;
            const char *tail=a+n; while(*tail==' ') tail++;
            if (!n || *tail) { appendOutput("Usage: net.use <device|auto>\n"); return; }
            if (net_set_device(name)<0) appendOutput("Device selection failed.\n");
            else { appendOutput("Selected network device: "); appendOutput(name); appendOutput("\n"); }
            return;
        }
        if (cmd[4]=='i' && cmd[5]=='n' && cmd[6]=='i' && cmd[7]=='t') {
            const char *a = cmd + 8;
            while (*a == ' ') a++;
            printf("net.init===%s\n", a);
            if (a[0]=='r' && a[1]=='t' && a[2]=='l') {
                appendOutput("Init RTL8139...\n"); rtl8139_init_user();
            } else if (a[0]=='e' && a[1]=='1' && a[2]=='k') {
                appendOutput("Init E1000...\n"); e1000_init_user("eth0");
            } else appendOutput("Usage: net.init rtl|e1k\n");
            return;
        }
        if (cmd[4]=='u' && cmd[5]=='p') { appendOutput("Bringing interface up...\n"); net_ifup("eth0"); return; }
        if (cmd[4]=='a' && cmd[5]=='r' && cmd[6]=='p' && cmd[7]==0) {
            runArpCommand("");
            return;
        }
        if (cmd[4]=='r' && cmd[5]=='e' && cmd[6]=='g') { appendOutput("NIC registers:\n"); net_dump_regs("eth0"); return; }
        if (cmd[4]=='s' && cmd[5]=='e' && cmd[6]=='n' && cmd[7]=='d') {
            /* net.send <ip> <port> <message> */
            const char *a = cmd + 8; while(*a==' ') a++;
            char ip[32]; int i=0, port=0;
            while(a[i] && a[i]!=' ' && i<30) { ip[i]=a[i]; i++; } ip[i]=0;
            while(a[i]==' ') i++;
            while(a[i]>='0' && a[i]<='9') { port=port*10+(a[i]-'0'); i++; }
            while(a[i]==' ') i++;
            const char *msg = a + i;
            if(ip[0] && port>0 && msg[0]) {
                int len=0; while(msg[len]) len++;
                int r = net_send_udp(ip, port, msg, len);
                char buf[80]; int p=0; const char *s="UDP "; while(*s)buf[p++]=*s++;
                if(r>=0){ s="OK -> "; while(*s)buf[p++]=*s++; }
                else { s="FAIL -> "; while(*s)buf[p++]=*s++; }
                s=ip; while(*s)buf[p++]=*s++; buf[p++]=':';
                int pn=port; char pd[6]; int pi=0; do{pd[pi++]='0'+pn%10;pn/=10;}while(pn);
                while(pi)buf[p++]=pd[--pi]; buf[p++]=' '; buf[p++]='(';
                char rv[4]; rv[0]='0'+len; rv[1]='b'; rv[2]=')'; rv[3]=0;
                s=rv; while(*s)buf[p++]=*s++; buf[p++]='\n'; buf[p]=0;
                appendOutput(buf);
            } else {
                appendOutput("usage: net.send <ip> <port> <message>\n");
            }
            return;
        }
        appendOutput("Unknown net command\n");
        return;
    }
    if (cmd[0]=='a' && cmd[1]=='i' && cmd[2]==' ' &&
        cmd[3]=='s' && cmd[4]=='t' && cmd[5]=='a' && cmd[6]=='r' && cmd[7]=='t') {
        const char *tail = cmd + 8;
        while (*tail == ' ') ++tail;
        if (*tail == 0) {
            QDesktopWindow *win = g_terminalDesktop
                ? g_terminalDesktop->findWindowByTitle("Hillson AI Terminal") : nullptr;
            if (!win && g_terminalDesktop) win = createAIAssistantApp(g_terminalDesktop);
            if (win) {
                g_terminalDesktop->focusWindow(win);
                appendOutput("AI assistant window opened (same action as clicking the desktop icon).\n");
            } else {
                appendOutput("Could not open AI terminal.\n");
            }
        } else {
            appendOutput("Usage: ai start\n");
        }
        return;
    }
    if (cmd[0]=='n' && cmd[1]=='e' && cmd[2]=='t' && cmd[3]==' ') {
        const char *a = cmd + 4; while (*a == ' ') a++;
        if (a[0]=='i' && a[1]=='n' && a[2]=='i' && a[3]=='t' && a[4]==' ') {
            a += 5; while (*a == ' ') a++;
            if (a[0]=='r' && a[1]=='t' && a[2]=='l' && a[3]==0) {
                appendOutput("Initializing RTL8139...\n");
                int ret = rtl8139_init_user();
                appendOutput(ret >= 0 ? "RTL8139 initialization completed.\n" :
                                        "RTL8139 initialization failed.\n");
            } else if (a[0]=='e' && a[1]=='1' && a[2]=='k' && a[3]==0) {
                appendOutput("Initializing E1000...\n");
                int ret = e1000_init_user("eth0");
                appendOutput(ret >= 0 ? "E1000 initialization completed.\n" :
                                        "E1000 initialization failed or unsupported.\n");
            } else appendOutput("Usage: net init rtl | net init e1k\n");
            return;
        }
        appendOutput("Usage: net init rtl | net init e1k\n");
        return;
    }
    if (cmd[0]=='j' && cmd[1]=='a' && cmd[2]=='v' && cmd[3]=='a') {
        const char *a = cmd + 4;
        while (*a == ' ') a++;
        const char *cn = *a ? a : "HelloWorld";
        appendOutput("java "); appendOutput(cn); appendOutput("\n");
        if (m_ttyId >= 0) (void)tty_bind(m_ttyId);
        int pid = spawn("/jvm.elf", cn);
        if (pid >= 0) drainTtyOutput();
        else appendOutput("spawn failed\n");
#if 0 /* legacy /console.log scan removed in favor of the window PTY queue */
        /* Some early process paths report the newly spawned task as pid 0
         * even though the child is scheduled and runs correctly.  Treat
         * zero as a valid spawn result; only a negative value is failure. */
        if (pid >= 0) {
            /* Java is asynchronous.  Return control to the desktop after
             * one scheduling turn; the JVM may continue and exit later. */
            yield();
            /* è¯?console.log, åŒ¹é… [Interp] ldc æå–å­—ç¬¦ä¸?*/
            int fd = open("/console.log", 0);
            appendOutput(fd >= 0 ? "[java] console.log opened\n" : "[java] console.log open failed\n");
            if (fd >= 0) {
                char buf[4096]; int total = 0;
                /* One bounded snapshot read: do not loop in the desktop
                 * command handler while a live console pseudo-file changes. */
                int n = read(fd, buf, 4000);
                if (n > 0) total = n;
                appendOutput("[java] console.log read complete\n");
                close(fd);
                buf[total] = 0;
                char *p = buf;
                while (*p) {
                    /* æ‰‹åŠ¨åŒ¹é… "[Interp] ldc \"" */
                    char *ldc = 0;
                    for (char *s = p; *s; s++) {
                        if (s[0]=='[' && s[1]=='I' && s[2]=='n' && s[3]=='t' && s[4]=='e' &&
                            s[5]=='r' && s[6]=='p' && s[7]==']' && s[8]==' ' && s[9]=='l' &&
                            s[10]=='d' && s[11]=='c' && s[12]==' ') { ldc = s; break; }
                    }
                    if (!ldc) break;
                    ldc += 13;
                    if (*ldc == '"') ldc++;
                    char *e = ldc;
                    while (*e && *e != '"' && *e != '\n') e++;
                    if (e > ldc) { char s = *e; *e = 0; appendOutput(ldc); appendOutput("\n"); *e = s; }
                    p = e + 1;
                }
                if (total == 0)
                    appendOutput("[java] /console.log is empty\n");
            } else {
                appendOutput("[java] cannot open /console.log\n");
            }
        } else {
            appendOutput("spawn failed\n");
        }
#endif
        return;
    }
    if (cmd[0]=='e' && cmd[1]=='x' && cmd[2]=='e' && cmd[3]=='c') {
        const char *a = cmd + 4;
        while (*a == ' ') a++;
        if (a[0]=='l' && a[1]=='o' && a[2]=='g' && a[3]==' ' &&
            a[4]=='s' && a[5]=='a' && a[6]=='v' && a[7]=='e' && a[8]==0) {
            int ret;
            __asm__ volatile("int $0x80" : "=a"(ret) : "a"(101) : "memory", "cc");
            appendOutput(ret == 0 ? "Saved exec output to /usb/EXEC.log\n" :
                                    "Exec log save failed: no output or USB disk not ready.\n");
            return;
        }
        if (!*a) { appendOutput("Usage: exec <path> [args...]\n"); return; }
        /* Tokenize a bounded command line into the standard execv argv[]
         * layout. Quotes are not supported; longrun uses simple tokens. */
        char exec_args[8][128];
        char *exec_argv[9];
        int exec_argc = 0;
        const char *scan = a;
        while (*scan) {
            while (*scan == ' ' || *scan == '\t') scan++;
            if (!*scan) break;
            if (exec_argc == 8) {
                appendOutput("exec: too many arguments (maximum 8)\n");
                return;
            }
            int n = 0;
            while (*scan && *scan != ' ' && *scan != '\t') {
                if (n >= 127) {
                    appendOutput("exec: argument too long (maximum 127 chars)\n");
                    return;
                }
                exec_args[exec_argc][n++] = *scan++;
            }
            exec_args[exec_argc][n] = 0;
            exec_argv[exec_argc] = exec_args[exec_argc];
            exec_argc++;
        }
        exec_argv[exec_argc] = 0;
        /* fork+exec（对标 Linux）：子进程独立地址空间加载新程序，
         * 父进程轮询子进程状态直到退出（对标 waitpid 的轮询版）。
         * 终端事件循环阻塞在等待里，屏幕由子程序独占，体验同 spawn。 */
        if (m_ttyId >= 0) (void)tty_bind(m_ttyId);
        int pid = fork();
        if (pid == 0) {
            execv(exec_args[0], exec_argv);
            exit(1);  /* execv 失败，子进程退出 */
        }
        if (pid < 0) { appendOutput("fork failed\n"); return; }
        m_execPid = pid;
        appendOutput("exec started (pid=");
        char pid_text[16]; decstr(pid, pid_text); appendOutput(pid_text);
        appendOutput("); press Esc to cancel\n");
        return;
    }
    if (cmd[0]=='l' && cmd[1]=='o' && cmd[2]=='g') {
        const char *a = cmd + 3; while (*a == ' ') a++;
        if (a[0]=='m' && a[1]=='o' && a[2]=='u' && a[3]=='s' &&
            a[4]=='e' && a[5]==0) {
            static char ubuf[8192];
            int len;
            __asm__ volatile("int $0x80":"=a"(len):
                             "a"(82), "b"(ubuf), "c"((int)sizeof(ubuf)),
                             "d"(0):"memory");
            appendOutput("--- USB mouse variables/log ---\n");
            int info;
            __asm__ volatile("int $0x80":"=a"(info):
                             "a"(76), "b"(0):"memory");
            appendOutput("endpoint=0x");
            char hx[3]; hx[0]=hex((uint8_t)(info >> 4));
            hx[1]=hex((uint8_t)info); hx[2]=0; appendOutput(hx);
            appendOutput(" maxpkt=");
            char ds[16]; decstr((info >> 8) & 0xFF, ds); appendOutput(ds);
            appendOutput(" interval="); decstr((info >> 16) & 0xFF, ds);
            appendOutput(ds); appendOutput(" setproto=");
            decstr((info >> 24) & 0xFF, ds); appendOutput(ds);
            appendOutput("\n");
            int dma_lo, dma_hi;
            __asm__ volatile("int $0x80":"=a"(dma_lo):
                             "a"(76), "b"(1):"memory");
            __asm__ volatile("int $0x80":"=a"(dma_hi):
                             "a"(76), "b"(2):"memory");
            appendOutput("last-dma=");
            for (int b = 0; b < 4; b++) {
                char byte_hex[3];
                uint8_t value = (uint8_t)((dma_lo >> (b * 8)) & 0xFF);
                byte_hex[0] = hex(value >> 4); byte_hex[1] = hex(value); byte_hex[2] = 0;
                appendOutput(byte_hex); appendOutput(b == 3 ? " " : ":");
            }
            for (int b = 0; b < 4; b++) {
                char byte_hex[3];
                uint8_t value = (uint8_t)((dma_hi >> (b * 8)) & 0xFF);
                byte_hex[0] = hex(value >> 4); byte_hex[1] = hex(value); byte_hex[2] = 0;
                appendOutput(byte_hex); appendOutput(b == 3 ? "\n" : ":");
            }
            if (len > 0) {
            const char *patterns[7] = {
                "mouse", "HID", "hid", "usb_mouse", "ep=3", "dci=3",
                "event high water"
            };
                int line_start = 0;
                for (int i = 0; i <= len; i++) {
                    if (i < len && ubuf[i] != '\n') continue;
                    int match = 0;
                    for (int p = 0; p < 7 && !match; p++) {
                        int plen = 0;
                        while (patterns[p][plen]) plen++;
                        for (int j = line_start; j + plen <= i; j++) {
                            int same = 1;
                            for (int k = 0; k < plen; k++) {
                                if (ubuf[j + k] != patterns[p][k]) {
                                    same = 0;
                                    break;
                                }
                            }
                            if (same) { match = 1; break; }
                        }
                    }
                    if (match) {
                        char saved = ubuf[i];
                        ubuf[i] = 0;
                        appendOutput(ubuf + line_start);
                        appendOutput("\n");
                        ubuf[i] = saved;
                    }
                    line_start = i + 1;
                }
            } else appendOutput("No USB mouse log available.\n");
            return;
        }
        if (a[0]=='u' && a[1]=='s' && a[2]=='b' && a[3]==0) {
            static char ubuf[8192];
            int len;
            __asm__ volatile("int $0x80":"=a"(len):
                             "a"(82), "b"(ubuf), "c"((int)sizeof(ubuf)),
                             "d"(0):"memory");
            if (len > 0) appendOutput(ubuf);
            else appendOutput("No USB log available.\n");
            return;
        }
        const char *log_path = "/kern.log";
        int fd = open(log_path, 0);
        if (fd < 0) { appendOutput("Cannot open\n"); return; }
        /* åªè¯»æœ€å?1024 å­—èŠ‚ */
        char lbuf[1024]; int total = 0, n;
        while ((n = read(fd, lbuf + total, 1000 - total)) > 0) total += n;
        close(fd);
        if (total > 1024/2) {
            /* ä»Žä¸­é—´æˆªæ–? è·³è¿‡å‰åŠ */
            int start = total - 800; if (start < 0) start = 0;
            char *p = lbuf + start;
            *(lbuf + total) = 0;
            appendOutput("...(truncated)\n");
            appendOutput(p);
        } else {
            lbuf[total] = 0;
            appendOutput(lbuf);
        }
        return;
    }
    if (cmd[0]=='c' && cmd[1]=='a' && cmd[2]=='t') {
        const char *a = cmd + 3;
        while (*a == ' ') a++;
        if (!*a) { appendOutput("Usage: cat <path>\n"); return; }
        /* QTerminal has no current-directory state yet.  Resolve a simple
         * relative name against the ramfs root, matching `printer print`.
         * SYS_OPEN returns an opaque kernel pointer in an int; a valid handle
         * may have its sign bit set, and only -1 denotes failure. */
        char resolvedPath[256];
        const char *path = a;
        if (*a != '/') {
            int pathLength = 0;
            while (a[pathLength] &&
                   pathLength < (int)sizeof(resolvedPath) - 2)
                ++pathLength;
            if (a[pathLength]) {
                appendOutput("Path is too long.\n");
                return;
            }
            resolvedPath[0] = '/';
            for (int i = 0; i <= pathLength; ++i)
                resolvedPath[i + 1] = a[i];
            path = resolvedPath;
        }
        int fd = open(path, O_RDONLY);
        if (fd == -1) {
            appendOutput("Cannot open: ");
            appendOutput(path);
            appendOutput("\n");
            return;
        }
        char cbuf[256];
        int n;
        while ((n = read(fd, cbuf, 255)) > 0) {
            cbuf[n] = 0;
            appendOutput(cbuf);
        }
        close(fd);
        if (n < 0)
            appendOutput("\nRead failed.\n");
        return;
    }
    appendOutput("Unknown: "); appendOutput(cmd); appendOutput("\n");
}

bool QTerminal::keyPress(int sc, bool sh) {
    // Skip release codes
    if (sc & 0x80) return false;
    int raw = sc & 0x7F;
    if (sc & 0xE000) raw = sc & 0xFF;

    if (m_usbLogPaging) {
        if (raw == 0x01) {
            m_usbLogPaging = false;
            appendOutput("\nUSB log paging stopped.\n> ");
            return true;
        }
        if (raw == 0x1C || raw == 0x5A) {
            showUsbLogPage();
            return true;
        }
        return true;
    }

    // Enter
    if (raw == 0x1C || raw == 0x5A) {
        m_cmdBuf[m_cmdLen] = 0;
        if (m_cmdLen > 0) executeCommand(m_cmdBuf);
        else { appendOutput("\n"); appendPrompt(); }
        return true;
    }
    // Up arrow (PS/2: E0 48)
    if (raw == 0x48 && (sc & 0xE000)) {
        return keyPressQt(Qt::Key_Up, 0, false);
    }
    // Down arrow (PS/2: E0 50)
    if (raw == 0x50 && (sc & 0xE000)) {
        return keyPressQt(Qt::Key_Down, 0, false);
    }
    if (raw == 0x4B && (sc & 0xE000)) return keyPressQt(Qt::Key_Left, 0, false);
    if (raw == 0x4D && (sc & 0xE000)) return keyPressQt(Qt::Key_Right, 0, false);
    if (raw == 0x53 && (sc & 0xE000)) return keyPressQt(Qt::Key_Delete, 0, false);
    // Backspace
    if (raw == 0x0E || raw == 0x66) {
        if (m_cmdCursor > 0) {
            for (int i = m_cmdCursor - 1; i < m_cmdLen - 1; ++i) m_cmdBuf[i] = m_cmdBuf[i + 1];
            --m_cmdLen; --m_cmdCursor; m_cmdBuf[m_cmdLen] = 0;
        }
        return true;
    }
    // Printable characters
    char ch = sc2a(raw, sh);
    if (ch >= 32 && ch <= 126) {
        if (m_cmdLen < 250) {
            for (int i = m_cmdLen; i > m_cmdCursor; --i) m_cmdBuf[i] = m_cmdBuf[i - 1];
            m_cmdBuf[m_cmdCursor++] = ch;
            ++m_cmdLen;
            // appendOutput expects a null-terminated string â€?wrap ch in a proper buffer
        }
        return true;
    }
    return false;
}

void QTerminal::paintEvent(QPainter *painter) {
    int x = m_x, y = m_y;
    painter->setColor(m_bgColor);
    painter->fillRect(x, y, m_w, m_h);

    painter->setColor(0x0000FF00);
    const int lineHeight = QPainter::textLineHeight();
    int imeHeight = m_ime.enabled ? lineHeight : 0;
    int maxLines = (m_h - 4 - lineHeight - imeHeight) / lineHeight;
    int ly = y + 4, col = 0, drawn = 0;
    char *p = m_buf ? m_buf : (char *)"";
    // Skip scrolled lines
    int skip = m_scrollOffset;
    while (skip > 0 && *p) {
        while (*p && *p != '\n') p++;
        if (*p == '\n') p++;
        skip--;
    }
    while (*p && drawn < maxLines && ly < y + m_h - lineHeight - imeHeight) {
        char row[256]; int n = 0;
        while (*p && *p != '\n' && n < (int)sizeof(row) - 1) {
            if (*p != '\r') row[n++] = *p;
            ++p;
        }
        while (*p && *p != '\n') ++p;
        if (*p == '\n') ++p;
        n = chinese_utf8_prefix(row, n, n);
        row[n] = 0;
        painter->setClipRect(x + 4, ly, m_w - 8, lineHeight);
        painter->drawText(x + 4, ly, row);
        painter->clearClip();
        ly += lineHeight; col = 0; ++drawn;
    }

    /* Keep a static insertion caret visible at the input position. */
    int totalLines = termLineCount(m_buf);
    int maxOffset = totalLines > maxLines ? totalLines - maxLines : 0;
    /* The command buffer is independent of scrollback.  Always paint it at
     * the bottom row so keyboard input remains visible even while output is
     * scrolled or the buffer has just been truncated. */
    if (1) {
        int prompt_col = 0;
        /* ly is the baseline of the unterminated prompt line because the
         * renderer advances only after seeing a newline. */
        /* Keep the editable prompt anchored to the terminal's last row.  The
         * output loop may stop before that row when the buffer is full. */
        int inputY = y + m_h - lineHeight - imeHeight;
        int inputX = x + 4 + (prompt_col + 2) * 8;
        painter->setClipRect(inputX, inputY, m_w - (inputX - x) - 4, lineHeight);
        painter->drawText(inputX, inputY, m_cmdBuf);
        int caretX = inputX + painter->textWidthBytes(m_cmdBuf, m_cmdCursor);
        if (caretX >= x + m_w - 2) caretX = x + m_w - 3;
        painter->fillRect(caretX, inputY, 2, lineHeight - 2);
        painter->clearClip();
        if (m_ime.enabled) {
            char candidates[128];
            painter->setColor(0x0000D8FF);
            painter->drawText(x + 4, y + m_h - lineHeight,
                              chinese_ime_candidates(&m_ime, candidates,
                                                     sizeof(candidates)));
        }
    }
}
// Desktop integration
extern "C" void term_keyPress(void *w, int sc, bool sh) { ((QTerminal*)w)->keyPress(sc, sh); }
extern "C" void term_qtKeyPress(void *w, int qtKey, int uni, int modifiers) { ((QTerminal*)w)->keyPressQt(qtKey, uni, modifiers); }

bool QTerminal::insertUtf8(const char *text) {
    int bytes = 0;
    if (!text) return false;
    while (text[bytes]) ++bytes;
    if (!bytes || m_cmdLen + bytes >= (int)sizeof(m_cmdBuf)) return false;
    for (int i = m_cmdLen; i >= m_cmdCursor; --i)
        m_cmdBuf[i + bytes] = m_cmdBuf[i];
    for (int i = 0; i < bytes; ++i) m_cmdBuf[m_cmdCursor + i] = text[i];
    m_cmdCursor += bytes;
    m_cmdLen += bytes;
    m_histIdx = -1;
    return true;
}

void QTerminal::runArpCommand(const char *args) {
    while (*args == ' ') ++args;

    if (args[0]=='-' && args[1]=='i' && args[2]==' ') {
        const char *name = args + 3;
        int n = 0;
        while (*name == ' ') ++name;
        while (name[n] && name[n] != ' ' && n < 15) {
            m_arpInterface[n] = name[n];
            ++n;
        }
        m_arpInterface[n] = 0;
        const char *tail = name + n;
        while (*tail == ' ') ++tail;
        if (!n || *tail) {
            appendOutput("Usage: arp -i <interface|auto>\n");
            return;
        }
        appendOutput("ARP interface: "); appendOutput(m_arpInterface);
        appendOutput("\n");
        return;
    }

    if (args[0]=='-' && args[1]=='s' && args[2]==' ') {
        const char *ip_text = args + 3;
        uint32_t ip;
        struct net_arp_info entry;
        int n = 0;
        while (*ip_text == ' ') ++ip_text;
        while (ip_text[n] && ip_text[n] != ' ') ++n;
        if (n == 0 || n >= 16) {
            appendOutput("Usage: arp -s <IPv4> <MAC>\n");
            return;
        }
        char ip_buf[16];
        for (int i = 0; i < n; ++i) ip_buf[i] = ip_text[i];
        ip_buf[n] = 0;
        const char *mac_text = ip_text + n;
        while (*mac_text == ' ') ++mac_text;
        const char *mac_end = mac_text;
        while (*mac_end && *mac_end != ' ') ++mac_end;
        while (*mac_end == ' ') ++mac_end;
        if (!term_parse_ipv4(ip_buf, &ip) ||
            !term_parse_mac(mac_text, entry.mac) || *mac_end) {
            appendOutput("Usage: arp -s <IPv4> <MAC> (example: arp -s 192.168.0.100 02:11:22:33:44:55)\n");
            return;
        }
        int result = net_arp_control(m_arpInterface, NET_ARP_SET_STATIC,
                                     ip, &entry, 1);
        if (result == 0) appendOutput("Static ARP entry added. Use `arp -a` to view it.\n");
        else if (result == -2) appendOutput("arp: ARP table is full\n");
        else appendOutput("arp: failed to add static entry\n");
        return;
    }

    if (args[0]=='-' && args[1]=='d' &&
        (args[2]==0 || args[2]==' ')) {
        const char *ip_text = args + 2;
        while (*ip_text == ' ') ++ip_text;
        uint32_t ip = 0;
        if (*ip_text && !term_parse_ipv4(ip_text, &ip)) {
            appendOutput("Usage: arp -d [IPv4] (removes dynamic and static entries)\n");
            return;
        }
        int removed = net_arp_control(m_arpInterface, NET_ARP_CLEAR, ip, 0, 0);
        if (removed < 0) appendOutput("arp: clear failed\n");
        else {
            char number[16]; decstr(removed, number);
            appendOutput("ARP entries removed: "); appendOutput(number);
            appendOutput("\n");
        }
        return;
    }

    if (*args && !(args[0]=='-' && args[1]=='a' && args[2]==0)) {
        uint32_t ip;
        if (!term_parse_ipv4(args, &ip)) {
            appendOutput("Usage: arp | arp -a | arp <IPv4> | arp -d [IPv4] | arp -s <IPv4> <MAC> | arp -i <interface>\n");
            return;
        }
        int result = net_arp_control(m_arpInterface, NET_ARP_RESOLVE,
                                     ip, 0, 0);
        if (result == 1)
            appendOutput("ARP entry is already cached. Use `arp -a` to view it.\n");
        else if (result == 0)
            appendOutput("ARP request sent asynchronously. Use `arp -a` to view the reply.\n");
        else if (result == -2) {
            appendOutput("arp: interface not found: ");
            appendOutput(m_arpInterface); appendOutput("\n");
        } else
            appendOutput("arp: resolve failed\n");
        return;
    }

    struct net_arp_info entries[8];
    int count = net_arp_control(m_arpInterface, NET_ARP_SHOW, 0,
                                entries, 8);
    if (count < 0) {
        appendOutput("arp: table query failed\n");
        return;
    }
    appendOutput("Address          HWaddress           Age Type\n");
    if (count == 0) {
        appendOutput("(ARP cache is empty)\n");
        return;
    }
    for (int i = 0; i < count; ++i) {
        char line[80], number[16];
        int p = 0;
        for (int o = 3; o >= 0; --o) {
            char part[4]; decstr((int)((entries[i].ip >> (o * 8)) & 255u), part);
            for (int j = 0; part[j]; ++j) line[p++] = part[j];
            if (o) line[p++] = '.';
        }
        while (p < 17) line[p++] = ' ';
        for (int b = 0; b < 6; ++b) {
            line[p++] = hex(entries[i].mac[b] >> 4);
            line[p++] = hex(entries[i].mac[b]);
            if (b != 5) line[p++] = ':';
        }
        line[p++] = ' '; line[p++] = ' ';
        decstr((int)entries[i].age_seconds, number);
        for (int j = 0; number[j]; ++j) line[p++] = number[j];
        line[p++] = 's'; line[p++] = '\n'; line[p] = 0;
        line[p - 1] = ' ';
        line[p++] = entries[i].reserved ? 'S' : 'D';
        line[p++] = '\n'; line[p] = 0;
        appendOutput(line);
    }
}

void QTerminal::runUdpServerCommand(const char *args) {
    while (*args == ' ') ++args;
    if (term_equal(args, "status")) {
        if (m_udpServerSocket < 0) {
            appendOutput("UDP server: stopped\n");
        } else {
            char number[16];
            appendOutput("UDP server: listening on 0.0.0.0:");
            decstr(m_udpServerPort, number); appendOutput(number);
            appendOutput(" packets="); decstr((int)m_udpServerPackets, number); appendOutput(number);
            appendOutput(" bytes="); decstr((int)m_udpServerBytes, number); appendOutput(number);
            appendOutput(" echo=on\n");
        }
        return;
    }
    if (term_equal(args, "stop")) {
        if (m_udpServerSocket < 0) {
            appendOutput("UDP server is not running.\n");
        } else {
            net_socket_close(m_udpServerSocket);
            m_udpServerSocket = -1;
            m_udpServerPort = 0;
            appendOutput("UDP server stopped.\n");
        }
        return;
    }

    const char *port_text = args;
    if (args[0]=='s' && args[1]=='t' && args[2]=='a' && args[3]=='r' &&
        args[4]=='t' && args[5]==' ') {
        port_text = args + 6;
        while (*port_text == ' ') ++port_text;
    }
    int port = 0, digits = 0;
    while (*port_text >= '0' && *port_text <= '9' && digits < 5) {
        port = port * 10 + (*port_text++ - '0');
        ++digits;
    }
    while (*port_text == ' ') ++port_text;
    if (!digits || *port_text || port < 1 || port > 65535) {
        appendOutput("Usage: udp server start <port 1..65535> | status | stop\n");
        return;
    }
    if (m_udpServerSocket >= 0) {
        appendOutput("UDP server is already running; stop it first.\n");
        return;
    }
    int socket_fd = net_socket();
    if (socket_fd < 0) {
        appendOutput("UDP server start failed: no socket slots available.\n");
        return;
    }
    int result = net_socket_bind(socket_fd, port);
    if (result < 0) {
        net_socket_close(socket_fd);
        appendOutput(result == -2 ? "UDP server start failed: port is already in use.\n" :
                                    "UDP server start failed: initialize/select a network interface first.\n");
        return;
    }
    m_udpServerSocket = socket_fd;
    m_udpServerPort = port;
    m_udpServerPackets = 0;
    m_udpServerBytes = 0;
    char number[16]; decstr(port, number);
    appendOutput("UDP echo server listening on 0.0.0.0:");
    appendOutput(number);
    appendOutput(" (non-blocking).\n");
}

bool QTerminal::keyPressQt(int qtKey, int uni, int modifiers) {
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
        if (qtKey == Qt::Key_PageUp || uni == '-') {
            chinese_ime_change_page(&m_ime, -1); return true;
        }
        if (qtKey == Qt::Key_PageDown || uni == '=') {
            chinese_ime_change_page(&m_ime, 1); return true;
        }
        if (qtKey == Qt::Key_Return || qtKey == Qt::Key_Enter ||
            uni == ' ' || (uni >= '1' && uni <= '5')) {
            char selected[5];
            int slot = (uni >= '1' && uni <= '5') ? uni - '1' :
                       chinese_ime_selected_slot(&m_ime);
            if (chinese_ime_select(&m_ime, slot, selected)) insertUtf8(selected);
            return true;
        }
    }
    if (m_ime.enabled && chinese_ime_input_letter(&m_ime, uni)) return true;
    if (m_usbLogPaging) {
        if (qtKey == Qt::Key_Escape) {
            m_usbLogPaging = false;
            appendOutput("\nUSB log paging stopped.\n> ");
        } else if (qtKey == Qt::Key_Return || qtKey == Qt::Key_Enter) {
            showUsbLogPage();
        }
        return true;
    }
    // Enter
    if (qtKey == Qt::Key_Return || qtKey == Qt::Key_Enter) {
        m_cmdBuf[m_cmdLen] = 0;
        if (m_cmdLen > 0) {
            /* Save to history */
            int slot = m_histCount % 20;
            int j = 0;
            while (m_cmdBuf[j] && j < 250) { m_history[slot][j] = m_cmdBuf[j]; j++; }
            m_history[slot][j] = 0;
            m_histCount++;
            m_histIdx = -1;
            executeCommand(m_cmdBuf);
        } else { appendOutput("\n"); appendPrompt(); }
        return true;
    }
    // Up arrow â€?history
    if (qtKey == Qt::Key_Up) {
        if (m_histCount == 0) return true;
        if (m_histIdx < 0) m_histIdx = m_histCount - 1;
        else if (m_histIdx > 0) m_histIdx--;
        else m_histIdx = m_histCount - 1;  /* wrap */
        /* Clear current line and show history */
        m_cmdLen = 0; m_cmdBuf[0] = 0;
        m_cmdCursor = 0;
        int slot = m_histIdx % 20;
        const char *h = m_history[slot];
        while (*h && m_cmdLen < 250) m_cmdBuf[m_cmdLen++] = *h++;
        m_cmdBuf[m_cmdLen] = 0;
        m_cmdCursor = m_cmdLen;
        return true;
    }
    // Down arrow â€?newer history
    if (qtKey == Qt::Key_Down) {
        if (m_histCount == 0 || m_histIdx < 0) return true;
        m_histIdx++;
        if (m_histIdx >= m_histCount) { m_histIdx = -1; }
        /* Clear and show */
        m_cmdLen = 0; m_cmdBuf[0] = 0;
        m_cmdCursor = 0;
        if (m_histIdx >= 0) {
            int slot = m_histIdx % 20;
            const char *h = m_history[slot];
            while (*h && m_cmdLen < 250) m_cmdBuf[m_cmdLen++] = *h++;
            m_cmdBuf[m_cmdLen] = 0;
            m_cmdCursor = m_cmdLen;
        }
        return true;
    }
    // Backspace
    if (qtKey == Qt::Key_Backspace) {
        if (m_cmdCursor > 0) {
            int previous = chinese_utf8_prev_offset(m_cmdBuf, m_cmdLen, m_cmdCursor);
            int removed = m_cmdCursor - previous;
            for (int i = previous; i <= m_cmdLen - removed; ++i)
                m_cmdBuf[i] = m_cmdBuf[i + removed];
            m_cmdLen -= removed; m_cmdCursor = previous; m_cmdBuf[m_cmdLen] = 0;
        }
        return true;
    }
    if (qtKey == Qt::Key_Delete) {
        if (m_cmdCursor < m_cmdLen) {
            int next = chinese_utf8_next_offset(m_cmdBuf, m_cmdLen, m_cmdCursor);
            int removed = next - m_cmdCursor;
            for (int i = m_cmdCursor; i <= m_cmdLen - removed; ++i)
                m_cmdBuf[i] = m_cmdBuf[i + removed];
            m_cmdLen -= removed;
            m_cmdBuf[m_cmdLen] = 0;
        }
        return true;
    }
    if (qtKey == Qt::Key_Left) {
        m_cmdCursor = chinese_utf8_prev_offset(m_cmdBuf, m_cmdLen, m_cmdCursor); return true;
    }
    if (qtKey == Qt::Key_Right) {
        m_cmdCursor = chinese_utf8_next_offset(m_cmdBuf, m_cmdLen, m_cmdCursor); return true;
    }
    // Printable characters
    if (uni >= 32) {
        char encoded[5]; int bytes = chinese_utf8_encode((uint32_t)uni, encoded);
        encoded[bytes] = 0;
        return insertUtf8(encoded);
    }
    return false;
}

QDesktopWindow *createTerminalApp(QDesktop *desktop) {
    g_terminalDesktop = desktop;
    int ww = 700, wh = 420;
    QTerminal *term = new QTerminal(nullptr, "terminal");
    term->setGeometry(0, 0,
        ww - 2*QDesktopWindow::BORDER_W,
        wh - QDesktopWindow::TITLE_H - 3*QDesktopWindow::BORDER_W);
    return desktop->addWindow("Terminal", term, ww, wh);
}
