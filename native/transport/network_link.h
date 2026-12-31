/*
 * network_link.h - 一个会话的 Qt TCP 或 UDP 端点。
 *
 * 使用所属线程的事件循环，所有信号在该线程同步发出。
 * 信号处理函数可停止链路，销毁对象请使用 deleteLater()。
 */
#pragma once

#include "transport/link.h"
#include <QHostAddress>
#include <QNetworkInterface>

class QTcpServer;
class QTcpSocket;
class QUdpSocket;

class NetworkLink final : public Link {
public:
    /**
     * NetworkLink() - 创建未绑定的网络连接
     * @parent: 管理本对象生命周期的父对象，可为空
     */
    explicit NetworkLink(QObject *parent = nullptr);

    /**
     * ~NetworkLink() - 退出组播并释放所有监听、连接和定时器
     */
    ~NetworkLink() override;

    /**
     * start() - 根据会话快照创建 TCP 服务端、客户端、UDP 或组播端点
     * @fields: 原版 net_proto 和 net_* 参数，使用 1 到 65535 端口
     *
     * Context: 在事件线程调用。TCP 客户端异步连接，最长等待 10 秒。
     * 其他端点在本次调用内通知打开结果。失败时发送原版翻译键。
     */
    void start(const QVariantMap &fields) override;

    /**
     * stop() - 取消连接并清除目标及最近对端，手动停止不产生失败通知
     */
    void stop() override;

    /**
     * send() - 提交一条 TCP 字节流写入或一份独立的 UDP 数据报
     * @data: 本次要写出的字节，调用方在返回后可释放
     * @target: TCP 服务端客户端键或 UDP 指定对端，空时按默认路由发送
     * @error: 失败时写入翻译键，可为空
     *
     * Return: 至少一个目标接受完整数据为真。达到 TCP 单连接 4 MiB
     * 待写上限或 UDP 数据报超过 65507 字节时不向相应目标写入。
     */
    bool send(const QByteArray &data, const QString &target, QString *error) override;

    /**
     * sendBroadcast() - 逐个检查 TCP 服务端写入结果并记录成功的客户端
     * @data: 要发给每个已连接客户端的完整载荷
     * @recipients: 按接入顺序写入接受整帧的客户端标识，调用方持有
     * @error: 全部失败时写入提示键，可为空
     *
     * Return: 至少一个客户端接受整帧为真，非服务端或没有成功目标为假。
     */
    bool sendBroadcast(const QByteArray &data, QStringList &recipients, QString *error) override;

    /**
     * sendBridge() - 按桥接要求广播 TCP 流或拆分超长 UDP 数据块
     * @data: 从桥接另一端读取或转换得到的字节
     * @target: 指定客户端或 UDP 对端，空时使用默认路由
     * @error: 未完整发送时写入失败提示键，可为空
     *
     * Return: TCP 全部目标均接受完整块时返回块长，其他情况返回零。
     * UDP 返回成功写入的数据报总字节数，每报最多 65507 字节，受系统上限约束。
     */
    qsizetype sendBridge(const QByteArray &data, const QString &target, QString *error) override;

    /**
     * peers() - 枚举 TCP 服务端当前的可选发送目标
     *
     * Return: 按接入顺序排列的 IP:端口，其他连接模式返回空列表。
     */
    QStringList peers() const override;

private:
    friend class NetworkTest;
    void fail(const QString &reason);
    void listen(const QHostAddress &local, quint16 port);
    void acceptPeers(QTcpServer *server);
    void removePeer(QTcpSocket *socket);
    void dial(const QHostAddress &address, quint16 port);
    void bindDatagram(const QHostAddress &local, quint16 port, const QHostAddress &group);
    void readDatagrams(QUdpSocket *socket);
    bool sendUdp(const QByteArray &data, const QString &target, QString *error, qsizetype *progress);
    bool sendTcp(const QByteArray &data, const QString &target, QString *error, bool bridge,
                 QStringList *recipients = nullptr);

    QTcpServer *server_ = nullptr;
    QTcpSocket *client_ = nullptr;
    QUdpSocket *udp_ = nullptr;
    QList<QTcpSocket *> accepted_;
    bool congested_ = false;
    QHostAddress destination_;
    quint16 destinationPort_ = 0;
    bool fixedDestination_ = false;
    QHostAddress joinedGroup_;
    QNetworkInterface groupInterface_;
};
