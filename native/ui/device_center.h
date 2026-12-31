/*
 * device_center.h - 设备表、标签与当前会话的 Modbus 扫描窗口。
 */
#pragma once
#include <QDialog>
#include <QVariant>
class ModbusEngine;
class ModbusTools;
class SessionStore;
class QSettings;
class QTableWidget;
class QTabWidget;
class QComboBox;
class QSpinBox;
class QProgressBar;
class QLabel;
class QPushButton;

class DeviceCenter final : public QDialog {
    Q_OBJECT
public:
    /**
     * DeviceCenter() - 创建非模态设备管理窗口
     * @parent: 持有本窗口的主窗口
     * @settings: 共享的预览配置，须在窗口使用期间有效
     * @sessions: 确定发起扫描的会话
     * @engine: 管理在途请求和超时
     * @tools: 提供传输方式和主站配置入口
     */
    DeviceCenter(QWidget *parent, QSettings &settings, SessionStore &sessions,
                 ModbusEngine &engine, ModbusTools &tools);

    /**
     * refresh() - 更新语言和主题，不覆盖尚未应用的单元格
     */
    void refresh();

    /**
     * reload() - 从配置恢复设备定义及联动标签
     */
    void reload();

    /**
     * flushPending() - 表格内容变化时同步寄存器与关联标签
     *
     * Context: 界面线程，可能同步写入当前配置。
     */
    void flushPending();

signals:
    /**
     * definitionsSaved() - 通知工程窗口重新检查已持久化的改动
     */
    void definitionsSaved();

    /**
     * stateChanged() - 扫描启动或停止后更新工作台徽标
     */
    void stateChanged();

    /**
     * linksChanged() - 寄存器表或设备联动标签已成功写入当前配置
     * @message: 含目标视图与选中数量的本地化提示
     */
    void linksChanged(QString message);

    /**
     * decoded() - 已命中寄存器定义的读结果
     * @id: 发起请求的会话
     * @samples: 含时间、标签、值、单位和等级的样本副本
     */
    void decoded(QString id, QVariantList samples);

    /**
     * measurements() - 向数据工作台提供非扫描请求的读结果
     * @id: 所属会话
     * @samples: 与 decoded 相同的样本副本
     */
    void measurements(QString id, QVariantList samples);

private:
    /**
     * struct Scan - 按会话保留的一轮扫描
     * @rules: 按目标顺序排列的单次读取请求
     * @done: 已完成的行及结果，键为零基行号
     * @byAddress: 真表示扫地址，假表示扫从机
     * @cancelled: 已由用户停止或连接中断
     */
    struct Scan {
        QVariantList rules;
        QMap<int, QVariantMap> done;
        bool byAddress = false;
        bool cancelled = false;
    };
    QSettings &settings_;
    SessionStore &sessions_;
    ModbusEngine &engine_;
    ModbusTools &tools_;
    QTabWidget *tabs_;
    QTableWidget *table_, *results_;
    QComboBox *mode_, *function_;
    QLabel *slaveLabel_, *summary_;
    QSpinBox *slave_, *first_, *last_, *timeout_;
    QPushButton *start_, *stop_, *add_;
    QProgressBar *progress_;
    QVariantList definitions_;
    QHash<QString, Scan> scans_;

    QWidget *registerPage();
    QWidget *scanPage();
    void addRow(const QVariantMap &record);
    QVariantList collect() const;
    void replace(const QVariantList &rows);
    void save();
    void transfer(bool importing);
    void menu(const QPoint &pos);
    void begin();
    void repaintScan(int row = -1);
    void reject() override;
};
