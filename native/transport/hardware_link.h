/*
 * hardware_link.h - BLE 与 J-Link 的无界面驱动进程及会话端点
 *
 * GUI 线程创建与调用。每个进程独占一个连接、扫描或目录请求。
 */
#pragma once

#include "transport/link.h"
#include <QJsonObject>
#include <QPointer>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>

class HardwareWorker final : public QObject {
    Q_OBJECT
public:
    /**
     * HardwareWorker() - 创建由应用托管的单次驱动请求
     *
     * 仅在堆上创建，进程退出后自动回收，外部以 QPointer 引用。
     */
    HardwareWorker();

    /**
     * ~HardwareWorker() - 应用退出时终止尚未完成的子进程
     */
    ~HardwareWorker() override;

    /**
     * start() - 启动单次请求，目录枚举及打开操作带超时
     * @request: action 为 open、catalog、probes 或 scan 的参数快照
     */
    void start(const QVariantMap &request);

    /**
     * write() - 排入一次二进制写入
     * @data: 非空的应用层负载，返回前已复制
     *
     * Return: 已交给驱动进程队列时为真。
     */
    bool write(const QByteArray &data);

    /**
     * stop() - 立即停止转交结果，异步关闭，超时则结束进程
     */
    void stop();

signals:
    /**
     * packet() - 转交来自当前驱动进程的一条完整消息
     * @event: 按 event 区分的独立 JSON 对象
     */
    void packet(QJsonObject event);

    /**
     * failed() - 报告意外退出、超时或后端异常
     * @reason: 优先使用原有语言键
     */
    void failed(QString reason);

private:
    void finish(const QString &error);
    void drain();
    bool prepare();
    QTemporaryDir directory_;
    QProcess process_;
    QTimer deadline_;
    QString errorKey_;
    bool stopped_ = false;
};

class HardwareLink final : public Link {
    Q_OBJECT
public:
    using Link::Link;

    /**
     * ~HardwareLink() - 让仍在运行的驱动异步收尾
     */
    ~HardwareLink() override;

    /**
     * start() - 保留探针并启动一次硬件连接
     * @fields: 含 net_proto、UUID 或 RTT 参数的会话快照
     */
    void start(const QVariantMap &fields) override;

    /**
     * stop() - 切断会话事件，探针保留至驱动进程退出
     */
    void stop() override;

    /**
     * send() - 在 256 KiB 的未确认字节上限内入队
     * @data: 待发送的非空原始字节
     * @target: 硬件单端点，忽略此字段
     * @error: 可空，失败时设置语言键
     *
     * Return: 排入队列为真，未连接、超限或写失败为假。
     */
    bool send(const QByteArray &data, const QString &target, QString *error) override;

private:
    void receivedPacket(const QJsonObject &packet);
    QPointer<HardwareWorker> worker_;
    qsizetype queued_ = 0;
    bool ready_ = false, rtt_ = false;
};
