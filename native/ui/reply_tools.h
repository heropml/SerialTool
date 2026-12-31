/*
 * reply_tools.h - 自动应答设置、仿真和每会话发送控制
 *
 * 主窗口持有所有依赖，接口均在 GUI 线程使用。
 */
#pragma once

#include "automation/reply_engine.h"
#include <QDialog>
#include <QTimer>

class QSettings;
class QCheckBox;
class QLabel;
class QVBoxLayout;
class ModbusTools;
class SessionStore;

class ReplyTools final : public QDialog {
    Q_OBJECT
public:
    /**
     * ReplyTools() - 载入旧版规则并订阅所有会话接收块
     * @parent: 主窗口
     * @settings: 仅使用当前配置副本
     * @sessions: 连接和发送记录所属的会话库
     * @modbus: 提供现有从机编辑入口
     */
    ReplyTools(QWidget *parent, QSettings &settings, SessionStore &sessions, ModbusTools &modbus);

    /**
     * showDialog() - 显示或激活非模态设置窗口
     */
    void showDialog();

    /**
     * toggle() - 切换当前标签应答开关
     */
    void toggle();

    /**
     * refresh() - 同步标签状态和外观，取消过期连接的运行任务
     */
    void refresh();

    /**
     * reload() - 从已通过授权的本地设置副本重新装入全部规则
     */
    void reload();

    /**
     * commit() - 导出或替换配置前保存当前编辑，以行标识保留统计及冷却
     */
    void commit();

    /**
     * stopAll() - 提交草稿并停止全部应答及脚本
     */
    void stopAll();

    /**
     * inFlight() - 判断是否正在提交自动应答
     *
     * Return: 当前发送由本引擎触发时为真。
     */
    bool inFlight() const;

    /**
     * applyFault() - 对规则和 Modbus 响应应用同一故障配置
     * @data: 待发送字节
     * @note: 输出本帧的故障提示，由调用方在发送后立即显示
     *
     * Return: 处理后的自有字节，空串表示故意丢弃。
     */
    QByteArray applyFault(const QByteArray &data, QString &note);

signals:
    /**
     * stateChanged() - 应答设置或启用状态发生变化
     */
    void stateChanged();

    /**
     * notice() - 通知所属会话的故障或脚本消息
     * @id: 会话标识
     * @text: 已本地化的提示
     */
    void notice(QString id, QString text);

private:
    void reset(const QString &id);
    Reply::Engine *engine(int index);
    bool allowed(int index) const;
    void build();
    void append(QVariantMap rule);
    void stats();
    void editSegments(QWidget *row);
    void tester(QWidget *row = nullptr);
    void help(const QString &key);
    void updateRow(QWidget *row);
    void hideEvent(QHideEvent *event) override;

    QSettings &settings_;
    SessionStore &sessions_;
    ModbusTools &modbus_;
    Reply::Config config_;
    QHash<QString, Reply::Engine *> engines_;
    QHash<QString, quint8> sequence_;
    QHash<QString, QHash<int, qint64>> last_;
    QTimer save_, stats_;
    QCheckBox *on_ = nullptr, *sm_ = nullptr;
    QLabel *current_, *banner_;
    QPushButton *slave_;
    QVBoxLayout *rows_;
    QWidget *body_ = nullptr;
    QList<QWidget *> rulesOnly_;
    QString language_, style_;
    bool stopped_ = false, sending_ = false, dirty_ = false;
    int rid_ = 0;
};
