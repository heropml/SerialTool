/*
 * hardware_tools.h - Windows BLE 广播选择与 J-Link 器件目录
 *
 * 所有接口在主窗 GUI 线程使用，只有显式请求才启动驱动进程。
 */
#pragma once

#include <QObject>
#include <QPointer>
#include <QVariantMap>

class QWidget;
class QSettings;
class HardwareWorker;
class SessionStore;
class BleScanDialog;
class RttDeviceDialog;

class HardwareTools final : public QObject {
    Q_OBJECT
public:
    /**
     * HardwareTools() - 绑定当前窗口的设置与会话
     * @parent: 接管控制器的主窗口
     * @settings: 主窗口持有的配置
     * @sessions: 主窗口持有的会话集合
     */
    HardwareTools(QWidget *parent, QSettings &settings, SessionStore &sessions);

    /**
     * ~HardwareTools() - 撤销未完成请求并释放两个工具窗口
     */
    ~HardwareTools() override;

    /**
     * showBle() - 打开扫描窗口，按地址合并广播
     */
    void showBle();

    /**
     * showRtt() - 显示器件选择窗口并按需加载目录
     */
    void showRtt();

    /**
     * refreshProbes() - 仅刷新探针下拉列表
     */
    void refreshProbes();

    /**
     * refresh() - 同步主题和语言
     */
    void refresh();

    /**
     * stopAll() - 隐藏工具并停止扫描、目录和探针查询
     */
    void stopAll();

signals:
    /**
     * fieldsSelected() - 通知调用者写回原标签的连接参数
     * @id: 打开选择窗口时的稳定会话标识
     * @changes: BLE 名称及地址或 RTT 目标器件名称
     */
    void fieldsSelected(QString id, QVariantMap changes);

    /**
     * probesReady() - 通知调用者更新探针下拉框
     * @serials: 已发现的探针序列号，不含自动项
     */
    void probesReady(QStringList serials);

    /**
     * message() - 上报驱动或选择错误
     * @text: 可直接显示的本地化提示
     */
    void message(QString text);

private:
    void catalog(bool probesOnly, const QString &directory = {});
    void syncSession();
    QWidget *window_;
    QSettings &settings_;
    SessionStore &sessions_;
    BleScanDialog *ble_ = nullptr;
    RttDeviceDialog *rtt_ = nullptr;
    QPointer<HardwareWorker> catalog_;
    QString bleId_, rttId_;
    QHash<QString, quint64> saved_;
    bool probesOnly_ = false;
};
