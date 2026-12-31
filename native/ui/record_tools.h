/*
 * record_tools.h - 窗口级录制回放及会话比较控制器。
 *
 * 由主窗在界面线程创建，关闭主窗前调用 stopAll()。
 */
#pragma once
#include "record/record_diff.h"
#include <QHash>
#include <QObject>
#include <QTimer>
#include <memory>

class QCheckBox;
class QComboBox;
class QDialog;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSettings;
class QTableWidget;
class SessionStore;

class RecordTools final : public QObject {
    Q_OBJECT
public:
    /**
     * RecordTools() - 将录制与原始线路事件相连
     * @parent: 持有两个单实例工具窗的主窗口
     * @settings: 当前配置副本，仅读取其路径
     * @sessions: 主窗持有的会话管理器
     */
    RecordTools(QWidget *parent, QSettings &settings, SessionStore &sessions);

    /**
     * showDialog() - 打开或激活录制回放窗口
     */
    void showDialog();

    /**
     * showDiff() - 打开或激活会话比较窗口
     */
    void showDiff();

    /**
     * refresh() - 变更语言、主题或会话时更新可见状态
     */
    void refresh();

    /**
     * stopAll() - 结束当前和后台任务，保留本次录制以便重开窗口保存
     */
    void stopAll();

    /**
     * recording() - 查询活动标签的录制状态
     *
     * Return: 当前标签录制中为真。
     */
    bool recording() const;

    /**
     * replaying() - 查询活动标签的回放状态
     *
     * Return: 当前标签正在回放或暂停中为真。
     */
    bool replaying() const;

signals:
    /**
     * stateChanged() - 录制或回放开始、结束
     */
    void stateChanged();

    /**
     * jumpRequested() - 请求主窗定位到比较行对应的墙钟时间
     * @wallMs: Unix 毫秒
     */
    void jumpRequested(qint64 wallMs);

    /**
     * notice() - 向主窗转发操作提示
     * @message: 已本地化的提示
     * @error: 是否采用错误色
     */
    void notice(QString message, bool error = true);

private slots:
    void selectDiff(int side, const QString &path);

private:
    struct Run;
    std::shared_ptr<Run> current();
    int locate(const QString &id) const;
    void build();
    void sync();
    void updateStats();
    void toggleRecord();
    void finish(const QString &id, bool done = false);
    void startReplay();
    void pause();
    void seek();
    void dispatch(const QString &id, bool step);
    void history(const QString &path = {});
    void load(const QString &path);
    void save(bool pcap);
    void buildDiff();
    void pick(int side);
    void fill();
    void jump(int row);
    void exportDiff();

    SessionStore &sessions_;
    QString indexPath_;
    QHash<QString, std::shared_ptr<Run>> runs_;
    QTimer timer_, statsTimer_;
    QDialog *dialog_ = nullptr, *diff_ = nullptr;
    QPushButton *rec_, *save_, *pcap_, *load_, *pause_, *step_, *seek_, *play_, *stop_, *help_;
    QCheckBox *loop_, *include_, *drive_;
    QComboBox *speed_, *recent_;
    QProgressBar *progress_;
    QLineEdit *position_;
    QPlainTextEdit *log_;
    QLabel *stat_;

    Record::Diff result_;
    QList<Record::Row> filtered_;
    bool compared_ = false;
    QString files_[2];
    QLabel *names_[2], *summary_;
    QPushButton *compare_, *export_, *diffHelp_;
    QCheckBox *onlyDiff_;
    QComboBox *direction_;
    QLineEdit *minDt_;
    QTableWidget *table_;
};
