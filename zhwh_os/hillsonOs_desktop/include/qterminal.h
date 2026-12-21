/**
 * @file qterminal.h
 * @brief Virtual terminal widget — command input and output
 */
#ifndef QTERMINAL_H
#define QTERMINAL_H

#include "qwidget.h"
#include "chinese_ime.h"

class QDesktop;
class QDesktopWindow;

QDesktopWindow *createTerminalApp(QDesktop *desktop);

class QTerminal : public QWidget {
public:
    QTerminal(QWidget *parent, const char *name);
    ~QTerminal() override;

    void paintEvent(QPainter *painter) override;
    const char *className() const override { return "QTerminal"; }

    bool keyPress(int scancode, bool shift);
    bool keyPressQt(int qtKey, int unicode, int modifiers);
    bool periodic();
    bool hasRunningExec() const { return m_execPid >= 0; }
    void cancelExec();
    void scrollUp();
    void scrollDown();

private:
    void executeCommand(const char *cmd);
    void appendOutput(const char *s);
    void appendPrompt();
    void runBuiltin(const char *cmd);

    char *m_buf;       // output buffer
    int   m_bufLen;
    int   m_bufMax;
    char  m_cmdBuf[256];
    int   m_cmdLen;
    int   m_cmdCursor;
    chinese_ime_t m_ime;
    int   m_scrollOffset;
    char  m_history[20][256];  // command history
    int   m_histCount;
    int   m_histIdx;
    bool  m_usbLogPaging;
    int   m_usbLogOffset;
    int   m_ttyId;
    int   m_execPid;
    bool  m_agentChatMode;
    bool  m_agentAskPending;
    int   m_agentToolCalls;
    uint32_t m_agentLastPoll;
    int   m_udpServerSocket;
    int   m_udpServerPort;
    uint32_t m_udpServerPackets;
    uint32_t m_udpServerBytes;
    char  m_arpInterface[16];

    void showUsbLogPage();
    bool drainTtyOutput();
    void runAgentAsk(const char *prompt);
    void runArpCommand(const char *args);
    void runUdpServerCommand(const char *args);
    bool pollUdpServer();
    bool insertUtf8(const char *text);
};

#endif // QTERMINAL_H
