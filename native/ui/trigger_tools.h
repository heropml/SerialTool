/*
 * trigger_tools.h - 触发告警规则编辑、逐流匹配及异步外部动作。
 *
 * 在会话所在的 GUI 线程中使用。只有主窗口显式接通外部动作信号才会启动执行器。
 */
#pragma once
#include <QElapsedTimer>
#include <QProcess>
#include <QQueue>
#include <QRegularExpression>
#include <QTimer>
#include <QVariantMap>

class QComboBox;
class QDialog;
class QLabel;
class QListWidget;
class QSettings;
class SessionStore;
struct SessionData;

class TriggerTools final : public QObject {
    Q_OBJECT
public:
    /**
     * TriggerTools() - 从受信的本地设置构建会话独立的告警规则
     * @parent: 拥有工具及其对话框的主窗口
     * @settings: 本进程持有的独立配置
     * @sessions: 提供原始收发信号的会话管理器
     */
    TriggerTools(QWidget *parent, QSettings &settings, SessionStore &sessions);

    /**
     * ~TriggerTools() - 回收仍未退出的动作进程
     */
    ~TriggerTools() override;

    /**
     * showDialog() - 显示非模态告警编辑器并启动统计刷新
     */
    void showDialog();

    /**
     * refresh() - 刷新主题和翻译，保留未提交的编辑内容
     */
    void refresh();

    /**
     * reload() - 加载已授权的规则，更换规则时重置运行统计
     */
    void reload();

    /**
     * resetSessionStreams() - 编码切换时清除本会话的解码和匹配残片
     * @id: 需要清除所有方向与来源的会话标识
     *
     * 已累计的命中次数和冷却状态保持不变。
     */
    void resetSessionStreams(const QString &id);

    /**
     * active() - 检查是否有启用且匹配内容非空的规则
     *
     * Return: 存在这样的规则时为真。
     */
    bool active() const;

    /**
     * hits() - 查询运行时命中数，包含冷却内的命中
     * @row: 从零起的规则号
     * @id: 稳定会话标识，省略时合计所有会话
     *
     * Return: 命中次数，未知规则为零。
     */
    qint64 hits(int row, const QString &id = {}) const;

    /**
     * dispatch() - 交给独立进程执行一项已授权的外部动作事件
     * @event: 来自 externalRequested() 的快照
     */
    void dispatch(const QVariantMap &event);

    /**
     * flush() - 立即提交尚在防抖窗口中的输入
     */
    void flush();

    /**
     * shutdown() - 提交草稿并收回外部程序，退出窗口时调用
     *
     * Context: 回收任务时可能短暂阻塞。
     */
    void shutdown();

signals:
    /**
     * notification() - 使用所属窗口的托盘发送通知
     * @message: 已本地化的告警内容
     */
    void notification(QString message);

    /**
     * stateChanged() - 已替换规则集，刷新工作台状态
     */
    void stateChanged();

    /**
     * externalRequested() - 通知动作执行器，接收端可替换为测试记录器
     * @event: 命中规则、会话、方向、名称与该会话计数的副本
     */
    void externalRequested(QVariantMap event);

    /**
     * marker() - 在对应会话内添加非线路标记
     * @id: 稳定会话标识
     * @text: 已翻译的标记文本
     */
    void marker(QString id, QString text);

    /**
     * notice() - 规则编辑达到数量上限时提示窗口
     * @text: 提示正文
     */
    void notice(QString text);

private:
    /**
     * struct Tail - 同一会话、方向及数据源的解码状态
     * @raw: HEX 匹配时保留的末尾字节
     * @partial: 解码未完成的字符
     * @text: 文本匹配时保留的末尾正文
     * @ansi: 未闭合的终端转义序列
     */
    struct Tail {
        QByteArray raw, partial;
        QString text, ansi;
    };
    /**
     * struct Stat - 每会话和规则独立的计数与动作冷却
     * @n: 总命中次数
     * @next: 允许下次动作的单调时刻，毫秒
     */
    struct Stat {
        qint64 n = 0, next = 0;
    };

    void build();
    void select(int row);
    void save();
    void populate();
    void syncMode();
    void stats();
    void compile();
    void feed(int index, bool tx, const QByteArray &data);
    void fire(const SessionData &s, int row, const QString &dir, qint64 count);

    QWidget *parent_;
    QSettings &settings_;
    SessionStore &sessions_;
    QList<QVariantMap> rules_;
    QHash<int, QByteArray> needles_;
    QHash<int, QRegularExpression> patterns_;
    QHash<int, QString> errors_, last_;
    QHash<QString, QHash<int, Stat>> counts_;
    QHash<QString, Tail> streams_;
    int keep_ = 0;
    bool active_ = false, text_ = false;
    QElapsedTimer clock_;
    QProcess worker_;
    QQueue<int> pending_;
    qint64 dropped_ = 0;
    int reported_ = 0;
    bool stopping_ = false;
    QDialog *dialog_ = nullptr;
    QListWidget *list_ = nullptr;
    QHash<QString, QWidget *> controls_;
    QComboBox *mode_ = nullptr, *scope_ = nullptr;
    QLabel *hits_ = nullptr, *error_ = nullptr, *lost_ = nullptr;
    int current_ = -1;
    bool loading_ = false;
    QTimer edit_, timer_;
};
