/*
 * terminal_mode.h - 逐键终端编辑、设备回显与流式 VT 行控制。
 *
 * 只在 GUI 线程使用。普通草稿和终端行分别由两个编辑框持有。
 */
#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QPointer>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTimer>
#include <QVariantMap>

class QAbstractButton;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QSettings;
class QTextEdit;
class SessionStore;
class SideBar;
struct SessionFrame;

class TerminalMode final : public QObject
{
    Q_OBJECT
public:
    /**
     * TerminalMode() - 在发送卡内加入独立的逐键输入框
     * @sessions: 窗口持有的会话及传输端点
     * @settings: 窗口独享的配置
     * @side: 发送及显示选项所在侧栏
     * @input: 普通发送草稿
     * @output: 当前接收视图
     * @editors: 发送卡原有编辑框横向布局
     * @parent: 主窗口，负责销毁控制器
     */
    TerminalMode(SessionStore &sessions, QSettings &settings, SideBar *side,
                 QTextEdit *input, QTextEdit *output, QHBoxLayout *editors, QWidget *parent);

    /**
     * active() - 查询当前标签的终端模式
     *
     * Return: 已启用终端时为真，与连接状态无关。
     */
    bool active() const;

    /**
     * editing() - 判断当前正在登记的发送块是否属于逐键操作
     *
     * Return: 在逐键发送的同步信号中为真，此时不得再次回显发送块。
     */
    bool editing() const;

    /**
     * shouldSubmit() - 判断发送按钮应提交当前行还是发送普通草稿
     *
     * Return: 在线终端有输入或普通草稿为空时为真。
     */
    bool shouldSubmit() const;

    /**
     * submit() - 提交输入法并只发送当前终端行的结束符
     */
    void submit();

    /**
     * sync() - 恢复当前标签的模式、输入、光标和控件状态
     *
     * Context: 在切换接收文档、端点或语言后调用。
     */
    void sync();

    /**
     * setOutput() - 在同步终端输入状态之前切换回显目标
     * @view: 当前会话持有的有效接收视图
     */
    void setOutput(QTextEdit *view) { output_ = view; }

    /**
     * collectOptions() - 把全局回显及回车选项加入快照，切换标签时不触发写盘
     * @fields: 调用方持有的窗口或工程配置
     *
     * Context: 在界面线程读取当前控件值。
     */
    void collectOptions(QVariantMap &fields) const;

    /**
     * clear() - 清除当前文档已失效的控制串和回显状态
     */
    void clear();

    /**
     * handle() - 处理普通发送框进入终端后不再适用的提示
     * @event: 普通发送框收到的事件，调用方持有
     *
     * Return: 已处理时为真。
     */
    bool handle(QEvent *event);

    /**
     * render() - 以会话和来源隔离的终端状态渲染原始块
     * @cursor: 目标文档的编辑光标，调用方控制批次
     * @frame: 会话持有的接收块
     * @sessionId: 原始所属标签标识
     * @opts: 该标签的显示参数
     *
     * Return: 已处理终端帧时为真，普通显示返回假。
     */
    bool render(QTextCursor &cursor, const SessionFrame &frame, const QString &sessionId,
                const QVariantMap &opts);

    /**
     * plainAnsi() - 去除控制序列并记录每次样式切换的正文偏移
     * @text: 已解码的输入，返回时只剩正文
     * @pending: 上一个数据块未完成的控制串，最多保留 4096 字符
     * @style: 来源独有的持续样式
     * @changes: 输出的字符偏移和新样式
     */
    static void plainAnsi(QString &text, QString &pending, QTextCharFormat &style,
                          QList<QPair<int, QTextCharFormat>> &changes);

    /**
     * applySgr() - 累加一条 SGR 参数中的颜色和属性
     * @style: 当前来源的持久样式，原地更新
     * @params: 去掉 CSI 开头及末尾 m 的参数
     */
    static void applySgr(QTextCharFormat &style, const QString &params);

    /**
     * colors() - 按当前皮肤解析 ANSI 颜色并保留样式元数据
     * @style: 持久样式或文档历史格式
     * @enabled: 当前插入是否使用 ANSI 着色
     * @role: 无显式前景时使用的调色板键
     *
     * Return: 可直接插入文档的独立格式。
     */
    static QTextCharFormat colors(const QTextCharFormat &style, bool enabled, const QString &role);

signals:
    /**
     * screenCleared() - 终端清屏后通知接收控制器丢弃此前的标记
     * @doc: 会话持有的文档，仅在当前线程同步使用
     */
    void screenCleared(QTextDocument *doc);

    /**
     * notice() - 请求显示发送结果或模式变更提示
     * @text: 已翻译提示
     */
    void notice(const QString &text);

    /**
     * switching() - 请求在切换终端模式前立即提交上一批正文
     */
    void switching();

    /**
     * entering() - 通知停止所有会话的定时任务和多条循环
     */
    void entering();

    /**
     * logged() - 提供去掉控制串和重复回显的日志正文
     * @sessionId: 会话标识，可能属于后台标签
     * @text: 需要写入的正文，未隐式追加换行
     * @tx: 由本地提交时为真
     */
    void logged(const QString &sessionId, const QString &text, bool tx);

private:
    /**
     * struct Stream - 单个来源的控制序列与解码状态
     * @style: 上次 SGR 格式
     * @tail: 未完整解码的字节
     * @encoding: 尾字节使用的编码
     * @escape: 长度受限的未完成转义序列
     * @ansi: 超时冲刷回显时沿用的当前样式开关
     * @discardCsi: 超长 CSI 正在丢弃
     * @discardOsc: 超长 OSC 正在丢弃
     * @priorEsc: 丢弃 OSC 时前一字符为 ESC
     */
    struct Stream {
        QTextCharFormat style;
        QByteArray tail;
        QString encoding;
        QString escape;
        bool ansi = false;
        bool discardCsi = false;
        bool discardOsc = false;
        bool priorEsc = false;
    };

    /**
     * struct State - 仅驻留内存的会话编辑与回显快照
     * @generation: 当前连接代次
     * @text: 已交付的当前行
     * @position: 当前行中设备光标的 UTF-16 偏移
     * @streams: 按来源隔离的解析状态
     * @vt: 随文档头部裁剪移动的终端光标
     * @start: 当前输入开始时文末的固定标记
     * @preview: 可以安全替换的本地预览选区
     * @visible: 当前预览中尚未经设备确认的后缀
     * @expected: 预期设备回显的后缀和单调过期时间，毫秒
     * @buffer: 尚未确认是否为回显的正文
     */
    struct State {
        quint64 generation = 0;
        QString text;
        int position = 0;
        QHash<QString, Stream> streams;
        QTextCursor vt, start, preview;
        QString visible;
        QList<QPair<QString, qint64>> expected;
        QString buffer;
    };

    bool eventFilter(QObject *object, QEvent *event) override;
    void toggle(bool on);
    void updateEditors();
    void restore(bool undoable = false);
    void edited();
    void moved();
    bool send(const QByteArray &data);
    bool moveTo(State &state, int target);
    bool replace(State &state, const QString &next, int change);
    bool finishLine(State &state);
    void hide(State &state);
    void show(State &state);
    QPair<QString, bool> received(const State &state) const;
    QString reconcile(State &state, QString text);
    void expire();
    void discard(const QString &id);
    void append(QTextCursor &cursor, State &state, Stream &stream,
                const QString &id, const QString &text, bool ansi);

    SessionStore &sessions_;
    QSettings &settings_;
    SideBar *side_;
    QTextEdit *input_, *output_, *editor_;
    QAbstractButton *mode_, *echo_, *period_;
    QComboBox *enter_;
    QList<QWidget *> exclusive_;
    QList<QLabel *> labels_;
    QHash<QString, State> states_;
    QString current_;
    QElapsedTimer elapsed_;
    QTimer timer_;
    int change_ = 0;
    bool editing_ = false;
    bool updating_ = false;
    bool disabled_ = false;
};
