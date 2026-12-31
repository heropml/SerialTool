/*
 * serial_link.h - 独占串口的 Qt 与 pySerial 后端。
 *
 * 会话线程持有本对象。端口、子进程和计时器只在专属线程内访问。
 */
#pragma once

#include "transport/link.h"
#include <QThread>

class SerialIo;

class SerialLink final : public Link {
public:
    /**
     * SerialLink() - 创建尚未占用端口的连接
     * @parent: 接管本对象的会话或测试对象，可为空
     */
    explicit SerialLink(QObject *parent = nullptr);

    /**
     * ~SerialLink() - 停止串口并解除工作线程与会话的关联
     *
     * Context: 在会话线程析构，可能等待驱动关闭。
     */
    ~SerialLink() override;

    /**
     * start() - 按 COMMTOOL_SERIAL_BACKEND 选择串口实现并异步打开
     * @fields: 当前会话的完整连接字段，ser_port 必填
     *
     * 每次调用先释放此前的端口。打开结果通过 connected 或 failed 通知。
     */
    void start(const QVariantMap &fields) override;

    /**
     * stop() - 取消待处理事件并关闭端口，允许重复调用
     *
     * Context: 会话线程调用，独占端口等待驱动关闭，主线程的内存回环异步回收。
     */
    void stop() override;

    /**
     * send() - 将数据交给串口写队列
     * @data: 非空原始数据，调用期间由发送方持有
     * @target: 串口不使用目标地址
     * @error: 拒绝时接收错误文本，允许为空
     *
     * Context: 会话线程异步提交，后续驱动写入错误通过 failed 通知。
     * Return: 全部入队返回 true，未连接、空数据、超过 4 MiB 或排队已满时返回 false。
     */
    bool send(const QByteArray &data, const QString &target, QString *error) override;

    /**
     * reconfigure() - 在线更改波特率、数据位、校验、停止位和流控
     * @fields: 原版连接字段，新值不允许替换端口
     *
     * configured 返回最终生效的配置，回滚失败时改发 failed。
     */
    void reconfigure(const QVariantMap &fields) override;

    /**
     * control() - 请求输出线变更、复位、Break 或输入状态
     * @action: dtr、rts、reset、break 或 lines
     * @on: DTR 和 RTS 的新电平，其他操作忽略
     *
     * reset 拉低 DTR 120 ms 后恢复用户选择。break 拉低 TX 250 ms。
     */
    void control(const QString &action, bool on) override;

private:
    friend class SerialIo;
    QThread *thread_ = nullptr;
    SerialIo *io_ = nullptr;
    quint64 epoch_ = 0;
    bool ready_ = false;
};
