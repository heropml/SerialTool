/*
 * script_tools.h - 脚本控制台、共享脚本库与按会话隔离的录制和运行。
 *
 * 在 GUI 线程使用。导入只更新脚本库，只有主动点击运行才能启动脚本。
 */
#pragma once

#include <QDialog>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>

class QLabel;
class QComboBox;
class QPushButton;
class QPlainTextEdit;
class QSettings;
class ScriptRunner;
class SessionStore;

class ScriptTools final : public QDialog {
    Q_OBJECT
public:
    /**
     * ScriptTools() - 绑定窗口的配置和会话，首次打开才创建编辑器
     * @parent: 接管非模态窗口的主窗口
     * @settings: 主窗口持有的配置副本
     * @sessions: 主窗口持有的会话表
     */
    ScriptTools(QWidget *parent, QSettings &settings, SessionStore &sessions);

    /**
     * showDialog() - 打开或激活控制台并聚焦代码区
     */
    void showDialog();

    /**
     * refresh() - 更新配色、语言和当前会话状态，不覆盖编辑内容
     */
    void refresh();

    /**
     * running() - 查询当前标签的脚本运行状态
     *
     * Return: 脚本正启动或运行时为真。
     */
    bool running() const;

    /**
     * running() - 查询指定标签是否正在运行脚本
     * @id: 会话标识
     *
     * Return: 已绑定本轮进程时为真。
     */
    bool running(const QString &id) const;

    /**
     * recording() - 查询指定标签是否正在采集收发
     * @id: 会话标识
     *
     * Return: 已启动宏录制时为真。
     */
    bool recording(const QString &id) const;

    /**
     * reloadConfig() - 导入配置后重载已批准的脚本库，不执行其中内容
     */
    void reloadConfig();

    /**
     * stopAll() - 停止本窗口全部脚本和宏，保存已录制的步骤
     */
    void stopAll();

signals:
    /**
     * stateChanged() - 通知主窗脚本或宏已开始或结束
     */
    void stateChanged();

private:
    /**
     * struct Event - 一次实际发生的收发
     * @ms: 相对于录制起点的毫秒数
     * @tx: 发送为真，接收为假
     * @data: 保留的前 4096 字节
     */
    struct Event {
        qint64 ms;
        bool tx;
        QByteArray data;
    };

    /**
     * struct Recording - 单个会话持有的录制内容
     * @clock: 采集期间有效的单调时钟，停止后作废
     * @events: 按到达顺序保留的前 2000 项
     * @truncated: 是否发生过事件数量截断
     */
    struct Recording {
        QElapsedTimer clock;
        QList<Event> events;
        bool truncated = false;
    };

    void build();
    void help();
    void save();
    void choose(int index);
    void saveText();
    void renameScript();
    void removeScript();
    void importLibrary();
    void exportLibrary();
    void appendScript(const QString &name, const QString &code);
    QString uniqueName(const QString &base) const;
    void toggleRecord();
    void saveRecording(const QString &id);
    QString generate(const Recording &macro) const;
    void traffic(int index, bool tx, const QByteArray &data);
    void run();
    void reconcile();
    void sync();
    void append(const QString &id, const QString &line);
    void notice(const QString &message, bool error = true);

    QSettings &settings_;
    SessionStore &sessions_;
    QHash<QString, ScriptRunner *> runners_;
    QHash<QString, Recording> recordings_;
    QHash<QString, QStringList> logs_;
    QJsonArray scripts_;
    QString visibleId_;
    int active_ = 0;
    bool warned_ = false;
    QComboBox *names_ = nullptr;
    QPlainTextEdit *editor_ = nullptr;
    QPlainTextEdit *output_ = nullptr;
    QLabel *status_ = nullptr;
    QPushButton *record_ = nullptr;
    QPushButton *run_ = nullptr;
    QPushButton *stop_ = nullptr;
    QPushButton *help_ = nullptr;
    QList<QWidget *> controls_;
};
