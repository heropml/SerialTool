/*
 * main_window.h - CommTool 主窗口与工作区控制器。
 *
 * 每个进程只有一个主窗口。会话拥有通信状态，Qt 父子树拥有控件。
 */
#pragma once

#include <functional>

#include "session/session_store.h"
#include "app/profile.h"
#include "ui/live_log.h"
#include <QTextCharFormat>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QThreadPool>
#include <QIcon>
#include <QMainWindow>
#include <QSettings>
#include <QTimer>
#include <array>

class QComboBox;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QSplitter;
class QStackedLayout;
class QTabBar;
class QTextEdit;
class QTextDocument;
class QTextCursor;
class QVBoxLayout;
class SideBar;
class ReceiveTools;
class SendTools;
class TerminalMode;
class ModbusEngine;
class ModbusTools;
class FrameTools;
class DeviceCenter;
class Toolbox;
class ReplyTools;
class ScriptTools;
class TriggerTools;
class SequenceTools;
class RecordTools;
class PlotTools;
class StructuredTools;
class DashboardTools;
class HardwareTools;
class BridgeTools;
class XferTools;
class UpdateTools;
class QSystemTrayIcon;

class MainWindow final : public QMainWindow {
public:
    /**
     * MainWindow() - 读取隔离的配置并构建主界面，启动时不连接设备
     * @settings: 已取得独占锁的配置，调用方持有至窗口销毁
     * @slotNumber: 窗口编号，1 为主配置
     * @switchGeometry: 切换前窗口的几何快照，空值时按配置文件恢复
     */
    explicit MainWindow(QSettings &settings, int slotNumber = 1, const QByteArray &switchGeometry = {});

    /**
     * ~MainWindow() - 等待本窗口最后一次自动保存结束再交还配置锁
     *
     * Context: 界面线程析构，可能等待文件写入。
     */
    ~MainWindow() override;

    /**
     * takeProfile() - 事件循环结束后移交已锁定的下一个配置
     *
     * Return: 用户切换的目标，正常退出时槽位为零。
     */
    Profile takeProfile();

    /**
     * receiveView() - 查询当前标签的接收视图
     *
     * Context: 界面线程，切换或关闭标签后须重新获取。
     * Return: 窗口持有的当前只读编辑框。
     */
    QTextEdit *receiveView() const { return output_; }

private:
    QWidget *buildTitle();
    QWidget *buildWorkbench();
    QWidget *buildWorkspace(const QString &key);
    QWidget *buildTerminal();
    QWidget *buildReceive();
    QTextEdit *newReceiver();
    QWidget *buildSend();
    void buildStatus();
    void statMenu(const QPoint &pos);
    void updatePreview();
    void initProtocol();
    void refreshProtocol();
    void updateBadges();
    void openTool(const QString &id);
    void applyTemplate();
    void forgetTab(int index);
    void projectMenu();
    void helpMenu();
    void retranslate();
    void applyStyle(bool force);
    void selectPage(int index);
    void refreshTabs();
    void closeTab(const QString &id);
    void renameTab(int index);
    void loadTab();
    void syncLink(int index, bool restoreFields);
    void storeTab();
    void sendDraft();
    void queueFrame(int index);
    void flushFrames();
    void renderBatch(bool drain, const QString &only = {});
    void renderFrame(QTextCursor &cursor, const SessionFrame &frame, const SessionData &s);
    void flushSource(const SessionData &s, const QString &peer);
    void resetStreams(const SessionData &s);
    void toggleLog(bool on);
    void logText(const QString &id, const QString &text, bool block);
    void logState();
    void transferSettings(bool importing);
    bool prepareImport(QVariantMap &options);
    void applyTerminalSettings(const QVariantMap &options);
    void initData();
    void stopData();
    void refreshData();
    void jumpTo(qint64 timeMs);
    void newProject();
    void restoreProject();
    bool openProject(const QString &path, bool restore = false, bool *invalid = nullptr);
    bool saveProject(bool saveAs = false, QString path = {});
    bool confirmSwitch();
    void setProject(const QString &name, const QString &path, const QVariantMap &meta);
    void projectLabel();
    QVariantMap snapshot(bool personal = false);
    bool replaceProject(const QVariantMap &options, bool personal = false,
                        const std::function<QString()> &saveNew = {});
    QStringList recentProjects() const;
    QString refreshQuickRecent();
    friend class ProjectTest;
    friend class DifferentialRunner;
    void readFile(const QString &path);
    void replyDialog();
    void toggleReply();
    void redraw();
    void fitActions();
    void updateStats();
    QString statTip(bool tx) const;
    void flushEditors();
    void save(bool background = false);
    void initLinks();
    void stopLinks();
    void refreshLinks();
    void initDesktop();
    void configureTray();
    void refreshDesktop();
    void exportDiagnostics();
    bool toTray();
    void switchProfile(int number);
    void removeProfile(int number);
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray &type, void *message, qintptr *result) override;
#endif
    bool eventFilter(QObject *object, QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

    QSettings &settings_;
    const int slot_;
    SessionStore sessions_;
    QTimer saveTimer_, rateTimer_, systemTimer_, renderTimer_, statsTimer_;
    QElapsedTimer lastFlush_;
    QThreadPool savePool_;
    QFutureWatcher<bool> saving_;
    QVariantMap savingDefaults_;
    int nextRender_ = 0;
    QString loadedId_, themeStamp_;
    bool loading_ = true;
    int fontSize_ = 10;
    QComboBox *language_, *skin_, *palette_, *glassMode_, *classicMode_, *templates_;
    QLabel *title_, *state_, *rx_, *tx_, *preview_, *legend_;
    QWidget *titleBar_, *strip_, *sessionSeparator_, *quick_, *divider_, *receiveCard_;
    QHBoxLayout *receiveRow_, *multi_, *editors_, *actions_, *extraActions_;
    QVBoxLayout *sendRows_;
    QStackedLayout *pages_;
    QSplitter *splitter_;
    QTabBar *tabs_;
    QHash<QPair<QString, QRgb>, QIcon> tabIcons_;
    QPushButton *add_, *project_, *help_, *send_, *quickVirtual_, *quickRecent_;
    QList<QPushButton *> navigation_;
    SideBar *side_;
    QTextEdit *input_, *output_;
    SendTools *sendTools_ = nullptr;
    TerminalMode *terminalMode_ = nullptr;
    ReceiveTools *receiveTools_ = nullptr;
    ModbusEngine *engine_ = nullptr;
    ModbusTools *modbus_ = nullptr;
    FrameTools *frameTools_ = nullptr;
    DeviceCenter *devices_ = nullptr;
    Toolbox *toolbox_ = nullptr;
    LiveLog logs_;
    QLabel *logPath_ = nullptr;
    QTimer replyTimer_;
    QPushButton *reply_ = nullptr;
    ReplyTools *replies_ = nullptr;
    TriggerTools *triggers_ = nullptr;
    ScriptTools *scripts_ = nullptr;
    SequenceTools *sequences_ = nullptr;
    friend class DesktopTest;
    Profile nextProfile_;
    QSystemTrayIcon *tray_ = nullptr;
    bool forceQuit_ = false;
    UpdateTools *updater_ = nullptr;
    QLabel *version_ = nullptr;
    HardwareTools *hardware_ = nullptr;
    BridgeTools *bridge_ = nullptr;
    XferTools *xfer_ = nullptr;
    RecordTools *records_ = nullptr;
    PlotTools *plot_ = nullptr;
    StructuredTools *structured_ = nullptr;
    DashboardTools *dashboard_ = nullptr;
    QString projectName_, projectPath_;
    QVariantMap projectMeta_, baseline_;
    QSet<QString> reprompt_, pendingPeriods_;
    bool restoringTasks_ = false;
    QHash<QString, QPair<int, int>> selections_;
    QHash<QString, QList<quint64>> previous_, rates_;
    /**
     * struct DirectionStats - 单个会话单方向的状态栏补充统计
     * @peakBytes: 每秒采样的最大字节增量
     * @peakPackets: 每秒采样的最大包数或读取块数
     * @recent: 最近至多 60 次每秒字节增量
     * @smallest: 最小包长，单位为字节，零表示尚无数据
     * @largest: 最大包长，单位为字节
     * @sizes: 按 16、64、256、1024、4096 字节上限及溢出桶分组
     * @sampleMs: 最新采样时间，Unix 纪元毫秒，首次采样前为零
     */
    struct DirectionStats {
        quint64 peakBytes = 0;
        quint64 peakPackets = 0;
        QList<quint64> recent;
        qsizetype smallest = 0;
        qsizetype largest = 0;
        std::array<quint64, 6> sizes{};
        qint64 sampleMs = 0;
    };
    QHash<QString, std::array<DirectionStats, 2>> details_;
    QHash<QString, QPair<int, int>> cursors_;
    QHash<QString, int> scrollPositions_;
    QStackedLayout *receivers_;
    QHash<QString, QTextEdit *> views_;
    QHash<QString, QTextDocument *> documents_;
    QHash<QString, QList<SessionFrame>> pendingFrames_;
    /**
     * struct Source - 同一来源独有的跨读取块解析状态
     * @tail: 文本编码残片或不足一个数值的末尾字节
     * @escape: 尚未读完整的 ANSI 转义序列
     * @style: 当前 SGR 状态
     * @cr: 在自动分行或 CRLF 模式中等待下一字符的回车
     */
    struct Source {
        QByteArray tail;
        QString escape;
        QTextCharFormat style;
        bool cr = false;
    };
    /**
     * struct Stream - 单个接收文档的分块状态
     * @sources: 按 TCP 客户端分开的解码器
     * @direction: 上次正文的角色，空串表示尚未写入
     * @peer: 上次接收来源，用来防止跨来源的回车和换行拼接
     * @line: 上次接收以分隔符结束，下次从新行开始
     */
    struct Stream {
        QHash<QString, Source> sources;
        QString direction;
        QString peer;
        bool line = false;
    };
    QHash<QString, Stream> streams_;
    QHash<QString, quint64> renderedGeneration_;
    qsizetype queuedBytes_ = 0;
};
