/*
 * send_tools.h - 发送历史、模板、多条命令和按会话驱动的发送任务。
 *
 * 所有回调由主窗口事件循环串行处理。仅自动重连允许恢复本次已授权的周期任务。
 */
#pragma once
#include "session/send_plan.h"
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QVariantMap>

class SessionStore;
class SideBar;
class QSettings;
class QHBoxLayout;
class QLineEdit;
class QPushButton;
class QComboBox;
class QAbstractButton;
class QTextEdit;
class QDialog;
class QTimer;
class PeriodicTimer;
class QListWidget;
class QCheckBox;
class QVBoxLayout;

class SendTools final : public QObject {
    Q_OBJECT
public:
    /**
     * SendTools() - 绑定已有的发送栏和侧栏，读入本窗口配置
     * @sessions: 主窗口拥有的会话集合
     * @settings: 窗口独占的配置，须存活至关闭
     * @side: 发送参数所在侧栏
     * @input: 普通草稿编辑器
     * @multi: 多条分组和快捷按钮所在布局
     * @actions: 模板及历史按钮所在布局
     * @parent: 拥有此对象的主窗口
     */
    SendTools(SessionStore &sessions, QSettings &settings, SideBar *side, QTextEdit *input,
              QHBoxLayout *multi, QHBoxLayout *actions, QWidget *parent);

    /**
     * sendDraft() - 手动执行当前草稿，时序命令分步异步执行
     */
    void sendDraft();

    /**
     * sync() - 切换标签或连接时作废旧任务，显示当前会话的状态
     */
    void sync();

    /**
     * scheduled() - 查询本次已开启且可能等待重连的周期发送
     * @id: 会话标识
     *
     * Return: 有有效周期时为真。
     */
    bool scheduled(const QString &id) const { return schedules_.contains(id); }

    /**
     * refresh() - 在语言或主题切换后更新已有工具窗口，不改变发送任务
     */
    void refresh();

    /**
     * reload() - 停止任务并重载配置中的分组和模板，不恢复自动发送
     * @keepHistory: 导入工程时保留本窗口历史，默认从配置重新读取
     */
    void reload(bool keepHistory = false);

    /**
     * historySnapshot() - 获取本窗口变更过的发送历史
     *
     * Return: 最近一百条的 JSON 数组字符串，未修改过时返回空字符串。
     */
    QString historySnapshot() const;

    /**
     * stopAll() - 取消全部标签的定时、多条循环和时序发送
     */
    void stopAll();

    /**
     * busy() - 检查当前标签是否有尚未完成的发送任务
     *
     * Return: 至少有一个任务时为真。
     */
    bool busy() const;

    /**
     * task() - 查询指定会话的发送任务
     * @id: 稳定会话标识
     *
     * Return: periodic、multi、dsl 或空串。
     */
    QString task(const QString &id) const;

    /**
     * history() - 在发送历史与未发送的草稿间导航
     * @step: -1 为上一条，1 为下一条
     *
     * Return: 已处理按键时为真。
     */
    bool history(int step);

signals:
    /**
     * scheduleChanged() - 刷新标签提示和持久化状态
     */
    void scheduleChanged();

    /**
     * historyChanged() - 通知主窗口合并保存最新发送历史
     */
    void historyChanged();

    /**
     * notice() - 通知窗口展示非阻塞提示
     * @text: 已本地化的说明
     */
    void notice(const QString &text);

private:
    /**
     * struct Job - 单个连接代次的发送任务
     * @generation: 有效连接代次
     * @period: 定时发送时钟，由发送工具持有
     * @cycle: 多条发送的单次延时，由发送工具持有
     * @step: 命令间的单次延时，由发送工具持有
     * @cycleSent: 本轮循环成功发送的条数，改变勾选项时保留
     * @ops: 展开后的时序指令
     * @next: 下一条指令下标
     */
    struct Job {
        quint64 generation;
        PeriodicTimer *period;
        QTimer *cycle;
        QTimer *step;
        quint64 cycleSent = 0;
        QList<SendStep> ops;
        int next = 0;
    };

    int owner(const QString &id) const;
    void loadLists(bool keepHistory = false);
    void updateButtons();
    void togglePeriod(bool on);
    void toggleCycle();
    void tick(const QString &id);
    void advance(const QString &id);
    void execute(int index, const QString &text, bool periodic);
    bool transmit(int index, const QString &text, int mode, const QVariantMap &row = {});
    bool sendRow(int index, const QVariantMap &row);
    void pushHistory(QString text);
    void openHistory();
    void refreshHistory();
    void openSnippets();
    void saveGroups();
    void rebuildQuick();
    void openGroups();
    void loadRows();
    void addRow(const QVariantMap &row);
    void commitRows();
    void checkAll();
    void showDialog(QDialog *dialog, const QString &title);
    void styleDialog(QDialog *dialog, const QString &title);

    SessionStore &sessions_;
    QSettings &settings_;
    SideBar *side_;
    QTextEdit *input_;
    QWidget *host_;
    QAbstractButton *period_;
    QLineEdit *interval_;
    QPushButton *cycle_;
    QComboBox *group_;
    QHBoxLayout *quick_;
    QHash<QString, Job> jobs_;
    QHash<QString, int> schedules_;
    QString active_, pending_;
    int nav_ = -1;
    QStringList history_;
    bool historyEdited_ = false;
    QList<QVariantMap> groups_, sequence_, snippets_;
    int selected_ = 0;
    QPointer<QDialog> historyDialog_, snippetDialog_, groupDialog_;
    QListWidget *groupList_;
    QCheckBox *all_;
    QVBoxLayout *rows_;
    QTimer *refresh_;
};
