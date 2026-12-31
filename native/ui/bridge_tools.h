/*
 * bridge_tools.h - 双端桥接窗口的生命周期、配置和状态通知。
 * 只在界面线程操作，离开窗口会停止桥接并关闭两端。
 */
#pragma once

#include "bridge/bridge_engine.h"
#include <QDialog>

class BridgePanel;
class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSettings;

class BridgeTools final : public QDialog {
    Q_OBJECT
public:
    /**
     * BridgeTools() - 准备非模态独立桥接窗口，首次显示时才创建控件
     * @parent: 持有该窗口的主窗口
     * @settings: 主窗维护的当前配置
     */
    BridgeTools(QWidget *parent, QSettings &settings);

    /**
     * showDialog() - 打开或激活桥接窗口
     */
    void showDialog();

    /**
     * refresh() - 更新语言、配色和连接按钮，保留运行中的连接
     */
    void refresh();

    /**
     * stopAll() - 取消在途请求，关闭两端并保存窗口参数
     */
    void stopAll();

    /**
     * running() - 查询是否正在双向转发
     *
     * Return: 已开始桥接时为真。
     */
    bool running() const;

signals:
    /**
     * stateChanged() - 通知主工作区更新桥接状态
     */
    void stateChanged();

    /**
     * notice() - 将提示转交给主窗口
     * @text: 已本地化的说明
     * @error: 错误提示为真
     */
    void notice(QString text, bool error);

private:
    void build();
    void load();
    void save();
    void help();
    void sync();
    void stats();
    void start();
    void limit();
    void note(const QString &message);
    void log(int from, const QByteArray &data);
    void hideEvent(QHideEvent *event) override;
    QSettings &settings_;
    BridgeEngine engine_;
    BridgePanel *side_[2]{};
    QLabel *total_[2]{}, *state_ = nullptr, *timeoutLabel_ = nullptr, *mapLabel_ = nullptr;
    QPushButton *start_ = nullptr, *stop_ = nullptr, *help_ = nullptr;
    QLineEdit *timeout_ = nullptr, *map_ = nullptr, *maxLines_ = nullptr;
    QCheckBox *gateway_ = nullptr, *logging_ = nullptr, *hex_ = nullptr;
    QPlainTextEdit *output_ = nullptr;
    QByteArray tails_[2];
    bool opened_[2]{};
};
