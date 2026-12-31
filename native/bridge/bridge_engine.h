/*
 * bridge_engine.h - 两端独立连接的桥接和 Modbus TCP/RTU 转换。
 * 由界面线程独占，连接对象及其事件均在本线程操作。
 */
#pragma once

#include <QElapsedTimer>
#include <QQueue>
#include <QTimer>
#include <QVariantMap>
#include <optional>

class Link;

class BridgeEngine final : public QObject {
    Q_OBJECT
public:
    /**
     * struct Side - 独立端点的当前状态
     * @link: 引擎拥有的端点，打开中也非空
     * @fields: 打开时的配置快照
     * @lastPeer: 未指定远端时 UDP 最近的回发地址
     * @opened: 底层已通知打开完成
     * @failed: 一次连续发送失败只提示一次
     * @rx: 本轮桥接收到的字节数
     * @tx: 本轮成功交给发送队列的字节数
     * @mark: 上一轮采集时的累计发送字节数
     * @rate: 最近采集的发送速率，字节每秒
     */
    struct Side {
        Link *link = nullptr;
        QVariantMap fields;
        QString lastPeer;
        bool opened = false, failed = false;
        quint64 rx = 0, tx = 0, mark = 0, rate = 0;
    };

    /**
     * BridgeEngine() - 初始化空闲桥接
     * @parent: 所属的对话框或测试对象
     */
    explicit BridgeEngine(QObject *parent = nullptr);

    /**
     * ~BridgeEngine() - 关闭仍持有的连接
     */
    ~BridgeEngine() override;

    /**
     * side() - 查询桥接端点状态
     * @index: 0 为 A 端，1 为 B 端
     *
     * Return: 引擎持有的状态，下一次连接事件可能改变其中的字段。
     */
    const Side &side(int index) const;

    /**
     * open() - 以独立快照打开尚未连接的一端
     * @index: 0 为 A 端，1 为 B 端
     * @fields: 与 SessionStore 一致的 ser_ 和 net_ 字段，net_proto 为 Serial 时用串口
     */
    void open(int index, const QVariantMap &fields);

    /**
     * close() - 停止转发并释放指定端点，包括正在建立的连接
     * @index: 0 为 A 端，1 为 B 端
     */
    void close(int index);

    /**
     * waiting() - 查询缺少可发送目标的端点
     *
     * Return: A、B 或 A/B，无需等待时为空串。
     */
    QString waiting() const;

    /**
     * start() - 在两端就绪后开始独立的一轮转发
     * @gateway: 启用 A 端 MBAP 与 B 端 RTU 帧转换
     * @mapping: TCP 单元号与 RTU 从机地址映射，如 1:7,2=10
     * @timeoutMs: 从机响应超时，限于 50 至 30000 毫秒
     *
     * Return: 成功返回空串，失败返回提示键。
     */
    QString start(bool gateway = false, const QString &mapping = {}, int timeoutMs = 1000);

    /**
     * stop() - 停止转发并丢弃队列和残帧，保持两端连接
     * @reason: 用于日志和状态提示的停止原因
     */
    void stop(const QString &reason = {});

    /**
     * running() - 查询是否正在转发
     *
     * Return: 桥接运行中为真。
     */
    bool running() const;

signals:
    /**
     * stateChanged() - 端点连接或桥接状态变化
     */
    void stateChanged();

    /**
     * statistics() - 端点累计量和速率已更新
     */
    void statistics();

    /**
     * forwarded() - 记录已接受的转发字节
     * @from: 0 表示 A 至 B，1 表示 B 至 A
     * @data: 已提交到发送队列的原始帧，自持有字节
     */
    void forwarded(int from, QByteArray data);

    /**
     * error() - 通知端点错误或告警
     * @index: 0 为 A 端，1 为 B 端
     * @reason: 翻译键或后端给出的文本
     */
    void error(int index, QString reason);

    /**
     * stopped() - 报告运行中的桥接已停止
     * @reason: 日志所用原因
     */
    void stopped(QString reason);

private:
    /**
     * struct Request - 队列或 RTU 总线上一笔未结束的请求
     * @client: 原 TCP 客户端标识，单连接时为空
     * @prefix: 原始 MBAP 的事务和协议标识
     * @unit: 映射前的 TCP 单元号
     * @rtu: 已加入映射地址和 CRC 的 RTU 请求
     * @gone: 请求已发出后客户端断开，响应应当丢弃
     */
    struct Request {
        QString client;
        QByteArray prefix;
        char unit;
        QByteArray rtu;
        bool gone = false;
    };

    void receive(int index, const QByteArray &data, const QString &peer);
    void forward(int from, const QByteArray &data, const QString &target = {});
    void forget(const QStringList &clients);
    void tcp(const QByteArray &bytes, const QString &client);
    void rtu(const QByteArray &bytes);
    void reply(const QByteArray &pdu);
    void pump();
    void reset();

    Side sides_[2];
    bool active_ = false, gateway_ = false;
    QTimer sample_, tick_;
    QElapsedTimer clock_, interval_;
    QHash<int, int> unitMap_;
    QHash<QString, QByteArray> buffers_;
    QQueue<Request> queue_;
    std::optional<Request> pending_;
    QByteArray serial_;
    int timeout_ = 1000;
    qint64 deadline_ = 0, quietUntil_ = 0;
};
