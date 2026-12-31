/*
 * network_link.cpp - Qt 事件循环中的 TCP 多客户端路由与 UDP 收发。
 *
 * 每次打开使用新的套接字。关闭先解除所有信号，再取消底层 I/O，
 * 以免主动断开触发重连，或上代套接字修改新连接的状态。
 */
#include "transport/network_link.h"
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUdpSocket>
#include <utility>
#ifdef Q_OS_MACOS
#include <cerrno>
#include <sys/socket.h>
#endif

namespace {
constexpr qint64 maxPending = 4 * 1024 * 1024;
constexpr qsizetype maxPayload = 65507;
constexpr int connectTimeoutMs = 10000;

/**
 * endpoint() - 拼接与原版一致的端点标识
 * @address: 本地或远程地址
 * @port: 端口号
 *
 * Return: 可直接显示或用作 TCP 发送目标的地址与端口。
 */
QString endpoint(const QHostAddress &address, quint16 port)
{
    return address.toString() + ':' + QString::number(port);
}

/**
 * peerKey() - 读取 TCP 套接字的远端标识
 * @socket: 已建立连接的套接字
 *
 * Return: 用于区分服务端各客户端数据流的键。
 */
QString peerKey(const QTcpSocket *socket)
{
    return endpoint(socket->peerAddress(), socket->peerPort());
}

/**
 * interfaceFor() - 根据本地 IPv4 地址查找网卡
 * @address: 要在网卡上匹配的地址，任意地址使用默认路由
 *
 * Return: 对应网络接口，找不到或使用默认路由时返回无效接口。
 */
QNetworkInterface interfaceFor(const QHostAddress &address)
{
    if (address == QHostAddress::AnyIPv4)
        return {};
    const auto interfaces = QNetworkInterface::allInterfaces();
    for (const auto &iface : interfaces) {
        const auto entries = iface.addressEntries();
        for (const auto &entry : entries)
            if (entry.ip() == address)
                return iface;
    }
    return {};
}

/**
 * socketReason() - 将 Qt 的套接字错误归类到已有提示
 * @error: 打开连接、监听或绑定时的错误码
 *
 * Return: 已知错误的提示键，其他错误保留 Qt 错误编号。
 */
QString socketReason(QAbstractSocket::SocketError error)
{
    switch (error) {
    case QAbstractSocket::ConnectionRefusedError:
        return "err_hint_refused";
    case QAbstractSocket::RemoteHostClosedError:
        return "net_peer_closed";
    case QAbstractSocket::SocketAccessError:
        return "err_hint_permission";
    case QAbstractSocket::AddressInUseError:
        return "err_hint_addr_in_use";
    case QAbstractSocket::SocketAddressNotAvailableError:
        return "err_not_local_ip";
    case QAbstractSocket::SocketTimeoutError:
        return "err_conn_timeout";
    case QAbstractSocket::HostNotFoundError:
        return "err_hint_host";
    case QAbstractSocket::NetworkError:
        return "err_hint_unreachable";
    default:
        return QString("SocketError %1").arg(int(error));
    }
}

/**
 * rejectWrite() - 返回一次非致命的发送失败
 * @error: 接收翻译键的可选输出参数
 * @key: 提示的翻译键
 *
 * Return: 固定为 false，调用方无需拆分错误处理和返回路径。
 */
bool rejectWrite(QString *error, const QString &key)
{
    if (error)
        *error = key;
    return false;
}
}

NetworkLink::NetworkLink(QObject *parent) : Link(parent) {}

NetworkLink::~NetworkLink()
{
    stop();
}

/**
 * fail() - 释放本次连接并向会话报告错误
 * @reason: 原版语言目录中的提示键
 */
void NetworkLink::fail(const QString &reason)
{
    stop();
    emit failed(reason);
}

void NetworkLink::start(const QVariantMap &fields)
{
    stop();
    const QString protocol = fields.value("net_proto").toString();
    const bool client = protocol == "TCP Client";
    const bool server = protocol == "TCP Server";
    const bool group = protocol == "UDP Multicast";
    if (!client && !server && !group && protocol != "UDP")
        return fail("net_not_open");

    const auto ip = fields.value("net_local_ip", "0.0.0.0").toString().trimmed();
    const QHostAddress local(ip);
    const auto port = fields.value("net_local_port").toString().trimmed().toUShort();
    if (!client) {
        /* 桥接可显式绑定 IPv6 回环，空地址不得扩大为通配监听。 */
        const bool loopback6 = !group && local == QHostAddress::LocalHostIPv6;
        if (!loopback6 && (local.protocol() != QAbstractSocket::IPv4Protocol || local.toString() != ip
            || (local != QHostAddress::AnyIPv4 && local != QHostAddress::LocalHost
                && !interfaceFor(local).isValid())))
            return fail("err_not_local_ip");
        if (!port)
            return fail("err_bad_port");
    }
    if (server)
        return listen(local, port);
    if (group) {
        const auto text = fields.value("net_group_addr").toString().trimmed();
        const QHostAddress address(text);
        if (address.protocol() != QAbstractSocket::IPv4Protocol || !address.isMulticast()
            || text.count('.') != 3)
            return fail("err_not_multicast");
        return bindDatagram(local, port, address);
    }
    if (client || fields.value("net_use_remote").toBool()) {
        const QHostAddress remote(fields.value("net_remote_ip").toString().trimmed());
        const auto remotePort = fields.value("net_remote_port").toString().trimmed().toUShort();
        if (remote.isNull())
            return fail("err_bad_ip");
        if (!remotePort)
            return fail("err_bad_port");
        if (client)
            return dial(remote, remotePort);
        fixedDestination_ = true;
        destination_ = remote;
        destinationPort_ = remotePort;
    }
    bindDatagram(local, port, {});
}

/**
 * listen() - 开始监听并接管新到达的 TCP 客户端
 * @local: 本机 IPv4、任意 IPv4 或 IPv6 回环地址
 * @port: 有效的本地端口
 */
void NetworkLink::listen(const QHostAddress &local, quint16 port)
{
    auto *server = server_ = new QTcpServer(this);
    server->setProxy(QNetworkProxy::NoProxy);
    connect(server, &QTcpServer::newConnection, this, [this, server] {
        acceptPeers(server);
    });
    if (!server->listen(local, port))
        return fail(socketReason(server->serverError()));
    emit connected(endpoint(server->serverAddress(), server->serverPort()));
}

/**
 * acceptPeers() - 接收所有等待建立的连接，每个来源独立读写
 * @server: 发出新连接信号的监听器
 */
void NetworkLink::acceptPeers(QTcpServer *server)
{
    if (server_ != server)
        return;
    while (server->hasPendingConnections()) {
        auto *socket = server->nextPendingConnection();
        if (!socket)
            break;
        accepted_.append(socket);
        const auto key = peerKey(socket);
        connect(socket, &QTcpSocket::readyRead, this, [this, socket, key] {
            if (!accepted_.contains(socket))
                return;
            const auto data = socket->readAll();
            if (!data.isEmpty())
                emit received(data, key);
        });
        connect(socket, &QTcpSocket::disconnected, this, [this, socket] { removePeer(socket); });
        connect(socket, &QTcpSocket::errorOccurred, this, [this, socket] { removePeer(socket); });
    }
    emit peersChanged(peers());
}

/**
 * removePeer() - 仅移除已断开或发生写入错误的服务端客户端
 * @socket: 本次需要摘除的套接字，已移除时直接返回
 */
void NetworkLink::removePeer(QTcpSocket *socket)
{
    if (!accepted_.removeOne(socket))
        return;
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
    emit peersChanged(peers());
}

QStringList NetworkLink::peers() const
{
    QStringList keys;
    for (auto *socket : accepted_)
        keys.append(peerKey(socket));
    return keys;
}

/**
 * dial() - 直连指定主机，连接阶段用一次性定时器守护
 * @address: 远端 IP 字面量
 * @port: 远端端口
 */
void NetworkLink::dial(const QHostAddress &address, quint16 port)
{
    auto *socket = client_ = new QTcpSocket(this);
    socket->setProxy(QNetworkProxy::NoProxy);
    auto *timer = new QTimer(socket);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this, socket] {
        if (socket == client_ && socket->state() != QAbstractSocket::ConnectedState)
            fail("err_conn_timeout");
    });
    connect(socket, &QTcpSocket::connected, this, [this, socket, timer] {
        if (socket != client_)
            return;
#ifdef Q_OS_MACOS
        /* Darwin 可能在拒绝连接时先通知可写，确认内核已有对端再发布连接。 */
        const int fd = int(socket->socketDescriptor());
        int error = 0;
        socklen_t length = sizeof(error);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0)
            error = errno;
        sockaddr_storage peer{};
        length = sizeof(peer);
        if (!error && ::getpeername(fd, reinterpret_cast<sockaddr *>(&peer), &length) < 0)
            error = errno;
        if (error)
            return fail(error == ECONNREFUSED ? "err_hint_refused" : "err_hint_unreachable");
#endif
        timer->stop();
        emit connected(peerKey(socket));
    });
    connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
        if (socket != client_)
            return;
        const auto data = socket->readAll();
        if (!data.isEmpty())
            emit received(data, peerKey(socket));
    });
    connect(socket, &QTcpSocket::errorOccurred, this,
            [this, socket](QAbstractSocket::SocketError code) {
        if (socket == client_)
            fail(socketReason(code));
    });
    connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
        if (socket == client_)
            fail("net_peer_closed");
    });
    timer->start(connectTimeoutMs);
    socket->connectToHost(address, port);
}

/**
 * bindDatagram() - 绑定普通 UDP 或通过指定接口加入 IPv4 组播
 * @local: 普通 UDP 绑定地址，可用 IPv6 回环，组播时为 IPv4 网卡地址
 * @port: 本地端口，组播时同时为目标端口
 * @group: 组播组地址，空表示普通 UDP
 */
void NetworkLink::bindDatagram(const QHostAddress &local, quint16 port, const QHostAddress &group)
{
    auto *socket = udp_ = new QUdpSocket(this);
    socket->setProxy(QNetworkProxy::NoProxy);
    if (group.isNull()) {
        if (!socket->bind(local, port, QUdpSocket::DontShareAddress))
            return fail(socketReason(socket->error()));
    } else {
        groupInterface_ = interfaceFor(local);
        if (local != QHostAddress::AnyIPv4 && !groupInterface_.isValid())
            return fail("err_not_local_ip");
        if (!socket->bind(QHostAddress::AnyIPv4, port,
                          QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint))
            return fail(socketReason(socket->error()));
        const bool joined = groupInterface_.isValid()
            ? socket->joinMulticastGroup(group, groupInterface_)
            : socket->joinMulticastGroup(group);
        if (!joined)
            return fail(socketReason(socket->error()));
        if (groupInterface_.isValid())
            socket->setMulticastInterface(groupInterface_);
        socket->setSocketOption(QAbstractSocket::MulticastTtlOption, 16);
        fixedDestination_ = true;
        joinedGroup_ = destination_ = group;
        destinationPort_ = port;
    }
    connect(socket, &QUdpSocket::readyRead, this, [this, socket] { readDatagrams(socket); });
    emit connected(endpoint(group.isNull() ? local : group, socket->localPort()));
}

/**
 * readDatagrams() - 按报文交付字节，在交付前更新动态回复目标
 * @socket: 本次 readyRead 信号对应的 UDP 套接字
 */
void NetworkLink::readDatagrams(QUdpSocket *socket)
{
    while (udp_ == socket && socket->hasPendingDatagrams()) {
        const auto packet = socket->receiveDatagram();
        if (!packet.isValid())
            break;
        if (!fixedDestination_) {
            destination_ = packet.senderAddress();
            destinationPort_ = quint16(packet.senderPort());
        }
        /* 空数据报也会改变回复目标，必须同时更新会话、回放确认和桥接。 */
        if (!fixedDestination_ || !packet.data().isEmpty())
            emit received(packet.data(), endpoint(packet.senderAddress(), quint16(packet.senderPort())));
    }
}

bool NetworkLink::send(const QByteArray &data, const QString &target, QString *error)
{
    if (error)
        error->clear();
    if (client_ || server_)
        return sendTcp(data, target, error, false);
    return sendUdp(data, target, error, nullptr);
}

/**
 * sendUdp() - 向同一对端提交独立数据报或桥接字节流
 * @data: 仅在调用期间借用的字节
 * @target: 指定对端，留空使用当前默认目的地
 * @error: 失败时写入提示键，允许为空
 * @progress: 桥接时输出已提交的前缀字节数，空指针表示单报文且禁止拆分
 *
 * Return: 全部字节成功提交时为真，桥接失败时不重复投递已提交的前缀。
 */
bool NetworkLink::sendUdp(const QByteArray &data, const QString &target, QString *error,
                          qsizetype *progress)
{
    if (progress)
        *progress = 0;
    if (!udp_)
        return rejectWrite(error, "net_not_open");
    auto address = destination_;
    auto port = destinationPort_;
    /* 延迟应答必须使用接收时的对端，不能读取之后到达的数据报的地址。 */
    if (!target.isEmpty()) {
        const auto separator = target.lastIndexOf(':');
        if (separator < 1 || !address.setAddress(target.left(separator)))
            return rejectWrite(error, "net_no_target");
        port = target.mid(separator + 1).toUShort();
    }
    if (address.isNull() || !port)
        return rejectWrite(error, "net_no_target");
    if (!progress && data.size() > maxPayload)
        return rejectWrite(error, "net_send_failed");

    qsizetype sent = 0, limit = maxPayload;
    do {
        const auto size = qMin(limit, data.size() - sent);
        const auto written = udp_->writeDatagram(data.constData() + sent, size, address, port);
        if (written != size) {
            /* 系统可能拒绝小于协议上限的数据报。仅缩小明确未发出的桥接块。 */
            if (progress && size > 1 && written < 0 && udp_
                && udp_->error() == QAbstractSocket::DatagramTooLargeError) {
                limit = size / 2;
                continue;
            }
            return rejectWrite(error, "net_send_failed");
        }
        sent += size;
        if (progress)
            *progress = sent;
    } while (sent < data.size());
    return true;
}

bool NetworkLink::sendBroadcast(const QByteArray &data, QStringList &recipients, QString *error)
{
    recipients.clear();
    if (error)
        error->clear();
    if (!server_)
        return rejectWrite(error, "net_not_open");
    return sendTcp(data, {}, error, false, &recipients);
}

qsizetype NetworkLink::sendBridge(const QByteArray &data, const QString &target, QString *error)
{
    if (error)
        error->clear();
    if (client_ || server_)
        return sendTcp(data, target, error, true) ? data.size() : 0;
    qsizetype sent;
    sendUdp(data, target, error, &sent);
    return sent;
}

/**
 * sendTcp() - 单播或按接入顺序广播，写缓冲积压不影响其他客户端
 * @data: 本次写入的完整字节
 * @target: 目标键，空或 __all__ 代表广播
 * @error: 可选的失败提示键
 * @bridge: 桥接要求全部目标接受，拥塞错误由桥接引擎统一提示
 * @recipients: 可选的本次成功目标列表，由录制调用方持有
 *
 * Return: 普通发送至少一个目标接受完整写入为真，桥接要求全部成功。
 */
bool NetworkLink::sendTcp(const QByteArray &data, const QString &target, QString *error, bool bridge,
                          QStringList *recipients)
{
    if (client_ && client_->state() != QAbstractSocket::ConnectedState)
        return rejectWrite(error, "net_not_open");
    const auto targets = client_ ? QList<QTcpSocket *>{client_} : accepted_;
    bool found = false;
    bool sent = false;
    bool overflow = false;
    bool incomplete = false;
    for (auto *socket : targets) {
        if (client_ != socket && !accepted_.contains(socket))
            continue;
        if (server_ && !target.isEmpty() && target != "__all__" && target != peerKey(socket))
            continue;
        found = true;
        if (socket->bytesToWrite() + data.size() > maxPending) {
            overflow = true;
            continue;
        }
        const auto count = socket->write(data);
        if (count == data.size()) {
            sent = true;
            if (recipients)
                recipients->append(peerKey(socket));
        } else {
            incomplete = true;
            /* 正数短写已把半帧混入流，后续数据只能走新连接。 */
            if (count > 0 && socket == client_) {
                fail("net_send_failed");
                return rejectWrite(error, "net_send_failed");
            }
            if (count > 0 && accepted_.contains(socket))
                removePeer(socket);
        }
    }
    if (!found)
        return rejectWrite(error, "net_no_target");
    if (bridge)
        return (sent && !overflow && !incomplete) || rejectWrite(error, "net_send_failed");
    const bool notify = overflow && !congested_;
    congested_ = overflow;
    if (notify)
        emit warning("net_send_failed");
    return sent || rejectWrite(error, "net_send_failed");
}

void NetworkLink::stop()
{
    if (auto *server = std::exchange(server_, nullptr)) {
        server->disconnect(this);
        server->close();
        const auto sockets = std::exchange(accepted_, {});
        for (auto *socket : sockets) {
            socket->disconnect(this);
            socket->abort();
        }
        server->deleteLater();
    }
    if (auto *socket = std::exchange(client_, nullptr)) {
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
    }
    if (auto *socket = std::exchange(udp_, nullptr)) {
        socket->disconnect(this);
        if (!joinedGroup_.isNull()) {
            if (groupInterface_.isValid())
                socket->leaveMulticastGroup(joinedGroup_, groupInterface_);
            else
                socket->leaveMulticastGroup(joinedGroup_);
        }
        socket->close();
        socket->deleteLater();
    }
    destination_.clear();
    destinationPort_ = 0;
    fixedDestination_ = false;
    joinedGroup_.clear();
    groupInterface_ = QNetworkInterface();
    congested_ = false;
}
