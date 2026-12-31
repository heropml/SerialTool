/*
 * modbus_tools.h - 主机轮询表、单次读写和从机寄存器编辑器
 *
 * 所有方法在主窗口的 GUI 线程使用。窗口共享配置，运行数据按会话隔离。
 */
#pragma once

#include <QDialog>
#include <QSet>
#include <QVariantMap>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSettings;
class QSplitter;
class QTabBar;
class QVBoxLayout;
class ModbusEngine;
class SessionStore;

class ModbusTools final : public QDialog {
    Q_OBJECT
public:
    /**
     * ModbusTools() - 从窗口配置恢复规则，延迟创建编辑器
     * @parent: 接管编辑器的主窗
     * @settings: 窗口配置，使用期间由调用方持有
     * @sessions: 当前主窗的会话管理器
     * @engine: 与会话绑定的引擎，只由引擎操作连接
     */
    ModbusTools(QWidget *parent, QSettings &settings, SessionStore &sessions, ModbusEngine &engine);

    /**
     * showMaster() - 打开或激活非模态主机窗口
     */
    void showMaster();

    /**
     * showSlave() - 弹出模态从机配置，仅在确认后应用
     */
    void showSlave();

    /**
     * applyDevice() - 将一条设备读规则装入主机表并停止轮询
     * @device: 含 unit、func、addr、qty 等的规则
     *
     * Return: 载入成功为真，存在未应用草稿或扫描时为假。
     */
    bool applyDevice(const QVariantMap &device);

    /**
     * applyRules() - 从设备中心替换完整主机表，停止旧任务
     * @rules: 按全局行顺序排列的规则副本
     *
     * Return: 成功为真，忙或有草稿时保留旧表并返回假。
     */
    bool applyRules(const QVariantList &rules);

    /**
     * replacementError() - 查询替换主站表的阻塞原因
     *
     * Return: 本地化说明，可替换时为空串。
     */
    QString replacementError() const;

    /**
     * refresh() - 同步会话应答开关、语言与主题，保留编辑草稿
     */
    void refresh();

    /**
     * slaveEnabled() - 查询窗口是否配置了 Modbus 从机
     *
     * Return: 为真时只对启用自动应答的会话提供从机服务。
     */
    bool slaveEnabled() const;

    /**
     * reloadSlave() - 替换已导入的从机设置并使旧运行副本失效
     */
    void reloadSlave();

    /**
     * reload() - 从已切换的配置恢复主从机、分组和轮询意图
     *
     * Context: 切换工程时先断开所有会话。
     */
    void reload();

    /**
     * polling() - 查询当前标签的轮询意愿
     *
     * Return: 用户勾选启用时为真，含等待重连的状态。
     */
    bool polling() const;

    /**
     * variant() - 查询主机传输选项
     *
     * Return: 空串表示自动选择，其他为 rtu、tcp 或 ascii。
     */
    QString variant() const;

    /**
     * setVariant() - 在不启动轮询的情况下应用模板传输方式
     * @variant: rtu、tcp、ascii 或空串
     */
    void setVariant(const QString &variant);

signals:
    /**
     * configurationSaved() - 通知工程窗口重新检查已持久化的改动
     */
    void configurationSaved();

    /**
     * stateChanged() - 通知主窗口刷新轮询与自动应答标记
     */
    void stateChanged();

private:
    void build();
    QSplitter *splitter();
    void rebuild();
    void appendRow(const QVariantMap &rule, int source);
    void dirty();
    bool commit();
    void save();
    void updateSessions();
    void activate(const QString &id);
    void stopAll();
    void restart();
    void shot();
    void showResult(const QString &id, const QString &owner, int index, const QVariantMap &data);
    void paintResults();
    void notice(const QString &text);
    bool busy() const;

    QSettings &settings_;
    SessionStore &sessions_;
    ModbusEngine &engine_;
    QVariantList rules_;
    QVariantMap slave_;
    QStringList views_;
    QString view_, variant_, language_, style_;
    bool echo_ = false, dirty_ = false;
    QSet<QString> enabled_;
    QHash<QString, quint64> generations_;
    QHash<QString, bool> slaveModes_;
    QHash<QString, QHash<int, QVariantMap>> results_;
    QHash<QString, QString> shots_;
    QTabBar *tabs_ = nullptr;
    QCheckBox *on_, *localEcho_;
    QComboBox *transport_, *function_;
    QLineEdit *unit_, *address_, *qty_;
    QPushButton *apply_, *run_, *cancel_;
    QLabel *result_;
    QVBoxLayout *rows_;
    QSplitter *header_;
    QList<int> widths_;
};
