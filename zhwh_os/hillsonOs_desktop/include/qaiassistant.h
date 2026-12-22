#ifndef QAIASSISTANT_H
#define QAIASSISTANT_H
#include "qwidget.h"
#include "chinese_ime.h"
class QDesktop;
class QDesktopWindow;
QDesktopWindow *createAIAssistantApp(QDesktop *desktop);
class QIAssistant : public QWidget {
public:
    QIAssistant(QWidget *parent, const char *name);
    ~QIAssistant() override;
    void paintEvent(QPainter *painter) override;
    const char *className() const override { return "QIAssistant"; }
    bool keyPressQt(int qtKey, int unicode, int modifiers);
    void reportLoadProgress(uint32_t percent);
    bool refreshLiveLog();
    int periodicAgent();
    void beginLoadProgress();
    void endLoadProgress(bool success);
private:
    void append(const char *text);
    void appendLine(const char *text);
    void appendNumber(uint32_t value);
    void executeCommand();
    void showHelp();
    void showStatus();
    void runDiagnostics();
    void showMemory();
    void askGranite(const char *prompt);
    void runEbpfAgent(bool automatic);
    bool insertUtf8(const char *text);
    int outputTextWidth() const;
    int outputVisibleRows() const;
    int outputLineCount() const;
    void scrollOutputToEnd();
    char m_output[8192];
    int m_outputLen;
    char m_command[192];
    int m_commandLen;
    int m_commandCursor;
    chinese_ime_t m_ime;
    char m_history[20][192];
    int m_historyCount;
    int m_historyIndex;
    int m_scrollOffset;
    uint32_t m_loadPercent;
    bool m_loadActive;
    bool m_chatMode;
    char m_liveLog[16384];
    int m_liveLogLen;
    uint32_t m_lastEbpfRun;
    int m_ttyId;
    bool m_remotePending;
    int m_remoteToolCalls;
    uint32_t m_remoteLastPoll;
    char m_remoteOriginalPrompt[192];
};

extern "C" bool aiassistant_qtKeyPress(void *widget, int qtKey,
                                        int unicode, int modifiers);
#endif
