/*
 * sequence_tools.h - 序列编辑、会话调度、CSV 绑定和报告导出。
 *
 * 编辑器为非模态单实例，关闭编辑器不停止后台会话。
 */
#pragma once

#include <QDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QTimer>
#include <functional>

class QCheckBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QProcess;
class QPushButton;
class QSettings;
class QSplitter;
class QTemporaryDir;
class QVBoxLayout;
class SessionStore;
namespace Sequence { class Run; }

class SequenceTools final : public QDialog {
    Q_OBJECT
public:
    /**
     * SequenceTools() - 连接会话信号，首次打开再构建编辑器
     * @parent: 持有本窗口的主窗
     * @settings: 由主窗口持有的设置
     * @sessions: 由主窗口持有的会话集合
     */
    SequenceTools(QWidget *parent, QSettings &settings, SessionStore &sessions);

    /**
     * showDialog() - 显示序列窗口，保留草稿和各会话的执行状态
     */
    void showDialog();

    /**
     * refresh() - 更新当前标签的结果、主题及翻译
     */
    void refresh();

    /**
     * running() - 查看当前标签的运行状态
     *
     * Return: 本标签正在执行或已请求用 CSV 启动时为真。
     */
    bool running() const;

    /**
     * stopAll() - 窗口退出或导入配置前取消所有运行和待启动操作
     */
    void stopAll();

    /**
     * reloadConfig() - 从当前配置重新载入规则与循环参数
     */
    void reloadConfig();

    /**
     * save() - 提交尚在防抖窗口中的步骤变更
     */
    void save();

    /**
     * exportReport() - 使用当前会话的最终结果异步导出报告
     * @path: 文件路径，按扩展名选择 HTML、CSV、XLSX 或 XML
     */
    void exportReport(const QString &path);

signals:
    /**
     * stateChanged() - 提醒主窗口更新运行标志
     */
    void stateChanged();

    /**
     * reportReady() - 通知报告的原子写入结果
     * @path: 请求的目标路径
     * @error: 成功为空，否则为本地化错误
     */
    void reportReady(QString path, QString error);

private:
    void build();
    void appendRow(const QJsonObject &step);
    void populate(const QJsonArray &steps);
    QSplitter *split(QHBoxLayout *box, QList<QWidget *> fields);
    QJsonArray collect() const;
    void edit();
    void saveLoops();
    void updateResults();
    void updateDataset();
    void loadCsv(const QString &path, bool start = false);
    void invoke(QJsonObject request, std::function<void(QByteArray, QString)> done);
    void run();
    void stopCurrent();
    void start();
    void forget(const QString &id);
    void stepsMenu();
    void showHelp();
    void notice(const QString &text);
    void closeEvent(QCloseEvent *event) override;

    QSettings &settings_;
    SessionStore &sessions_;
    QHash<QString, Sequence::Run *> runs_;
    QVBoxLayout *rows_ = nullptr;
    QSplitter *header_;
    QList<int> sizes_;
    QTimer saveTimer_, paintTimer_;
    QPushButton *run_, *stop_, *add_, *steps_, *export_, *help_, *csv_, *clear_;
    QLabel *loopLabel_, *summary_, *datasetLabel_, *hint_;
    QCheckBox *stopFail_;
    QLineEdit *loops_;
    int manualLoops_ = 1;
    QJsonObject dataset_;
    QString path_, style_, language_, pendingId_;
    quint64 request_ = 0, pendingGeneration_ = 0;
    bool loading_ = false, dirty_ = false;
};
