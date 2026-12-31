/*
 * xfer_tools.h - 文件传输窗口与会话独占管理。
 *
 * 主窗先停止全部传输，再关闭连接。所有操作在 GUI 线程调用。
 */
#pragma once
#include <QHash>
#include <QObject>
#include <memory>

class QComboBox;
class QDialog;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QRadioButton;
class QSettings;
class QSpinBox;
class QTextEdit;
class SessionStore;

class XferTools final : public QObject {
    Q_OBJECT
public:
    /**
     * XferTools() - 安装按会话隔离的接收桥和掉线清理
     * @parent: 持有窗口和本对象的主窗
     * @settings: 当前配置，传输路径不落盘
     * @sessions: 主窗持有的会话管理器
     */
    XferTools(QWidget *parent, QSettings &settings, SessionStore &sessions);

    /**
     * showDialog() - 首次创建或重新激活文件传输窗口
     */
    void showDialog();

    /**
     * refresh() - 同步当前语言、主题和标签进度
     */
    void refresh();

    /**
     * stopAll() - 同步取消所有会话的文件传输并释放独占
     */
    void stopAll();

    /**
     * running() - 查询当前标签是否正在发送或接收
     *
     * Return: 已占用当前会话时为真，包括前一任务尚在静默期的状态。
     */
    bool running() const;

signals:
    /**
     * stateChanged() - 通知主窗刷新传输状态
     */
    void stateChanged();

    /**
     * notice() - 显示本地化操作结果
     * @message: 完整提示
     * @error: 错误提示为真
     */
    void notice(QString message, bool error = true);

private slots:
    void selectFile(const QString &path);

private:
    struct State;
    std::shared_ptr<State> current();
    void build();
    void sync();
    void updateBar();
    void showHelp();
    void start();
    void begin(const QString &id);
    void finish(const QString &id, const QString &error, qint64 bytes, const QString &name);
    void cancel(const QString &id);
    int locate(const QString &id) const;

    SessionStore &sessions_;
    QHash<QString, std::shared_ptr<State>> states_;
    QDialog *dialog_ = nullptr;
    QLabel *direction_, *protocol_, *file_;
    QRadioButton *send_, *receive_;
    QPushButton *browse_, *start_, *cancel_, *help_;
    QComboBox *mode_;
    QWidget *raw_;
    QSpinBox *chunk_, *delay_;
    QLineEdit *path_;
    QProgressBar *bar_;
    QTextEdit *log_;
};
