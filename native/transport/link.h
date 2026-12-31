/*
 * link.h - 一个连接代次的终端传输接口。
 *
 * 在会话的 Qt 事件线程调用。每次连接创建新的 Link，停止后丢弃；
 * 不保留外部传入的引用，跨线程工作仅在对应适配器内部进行。
 */
#pragma once

#include <QObject>
#include <QStringList>
#include <QVariantMap>

class Link : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;

    /**
     * start() - 启动一次连接，最终通知 connected 或 failed
     * @fields: 按原版 conn_fields 命名的独立参数快照
     */
    virtual void start(const QVariantMap &fields) = 0;

    /**
     * stop() - 取消连接及后续事件并释放端点，可重复调用
     */
    virtual void stop() = 0;

    /**
     * send() - 尝试将完整数据交给发送队列
     * @data: 本次发送的原始字节
     * @target: 目标对端，空表示默认路由或全部 TCP 客户端
     * @error: 失败时接收错误信息，可为空
     *
     * Return: 已接受发送为真，不代表对端已收到。
     */
    virtual bool send(const QByteArray &data, const QString &target, QString *error) = 0;

    /**
     * sendBroadcast() - 广播并返回录制所需的本次收件人
     * @data: 本次要写入的完整字节
     * @recipients: 输出完整接受写入的 TCP 客户端键，调用方持有
     * @error: 失败时写入错误信息，可为空
     *
     * 支持部分成功的链路必须重载此接口，不能从连接列表推断实际收件人。
     *
     * Return: 至少一个目标接受完整写入为真。
     */
    virtual bool sendBroadcast(const QByteArray &data, QStringList &recipients, QString *error)
    {
        recipients = peers();
        if (send(data, "__all__", error))
            return true;
        recipients.clear();
        return false;
    }

    /**
     * sendBridge() - 为桥接提交一块数据并报告各目标共同接受的字节数
     * @data: 本次转发的原始数据
     * @target: 回包的指定对端，空表示默认目标
     * @error: 未能全部提交时接收错误原因，可为空
     *
     * Return: 已接受的前缀字节数，单目标默认只接受整块。
     */
    virtual qsizetype sendBridge(const QByteArray &data, const QString &target, QString *error)
    {
        return send(data, target, error) ? data.size() : 0;
    }

    /**
     * peers() - 获取当前 TCP 服务端连接列表
     *
     * Return: 各客户端的地址与端口，其他连接返回空列表。
     */
    virtual QStringList peers() const { return {}; }

    /**
     * reconfigure() - 向串口提交新参数，成功后发出 configured
     * @fields: 更新后的参数快照，其他连接忽略
     */
    virtual void reconfigure(const QVariantMap &fields) { Q_UNUSED(fields); }

    /**
     * control() - 请求修改串口控制线或发送控制信号
     * @action: 后端支持的控制项
     * @on: 目标开关值，脉冲操作忽略
     */
    virtual void control(const QString &action, bool on) { Q_UNUSED(action); Q_UNUSED(on); }

signals:
    /**
     * connected() - 报告打开成功
     * @endpoint: 实际连接的端点说明
     */
    void connected(QString endpoint);

    /**
     * failed() - 报告无法继续的连接错误
     * @reason: 失败原因
     */
    void failed(QString reason);

    /**
     * received() - 转交独立的接收块或单个数据报
     * @data: 本次原始字节，动态 UDP 空报文仅刷新对端
     * @peer: 对端标识，串口为空
     */
    void received(QByteArray data, QString peer);

    /**
     * peersChanged() - 通知服务端对端列表发生变化
     * @peers: 更新后的全部客户端
     */
    void peersChanged(QStringList peers);

    /**
     * warning() - 报告不需要断开的提示
     * @reason: 错误信息或原版翻译键
     */
    void warning(QString reason);

    /**
     * configured() - 同步改参结束时驱动实际使用的串口参数
     * @fields: 成功生效或回退后的配置
     * @applied: 本次请求已生效为真，验证失败或驱动回滚为假
     */
    void configured(QVariantMap fields, bool applied);

    /**
     * linesChanged() - 更新串口控制线或 RTT 的连接状态
     * @lines: 控制线开关表，或本次探针序列号和控制块状态
     */
    void linesChanged(QVariantMap lines);
};
