/*
 * bridge_engine.cpp - 双向透传及按 TCP 来源隔离的半双工 Modbus 网关。
 * 链路断开时取消本轮事务，不能把断开前的响应发送到新连接。
 */
#include "bridge/bridge_engine.h"
#include "modbus/modbus_codec.h"
#include "session/session_store.h"
#include "transport/network_link.h"
#include "transport/serial_link.h"
#include <QRegularExpression>
#include <QtEndian>

BridgeEngine::BridgeEngine(QObject *parent) : QObject(parent)
{
    connect(&sample_, &QTimer::timeout, this, [this] {
        const qint64 elapsed = interval_.restart();
        for (auto &side : sides_) {
            side.rate = (side.tx - side.mark) * 1000 / qMax<qint64>(elapsed, 1);
            side.mark = side.tx;
        }
        emit statistics();
    });
    connect(&tick_, &QTimer::timeout, this, &BridgeEngine::pump);
}

BridgeEngine::~BridgeEngine()
{
    active_ = false;
    for (auto &side : sides_)
        if (side.link) {
            disconnect(side.link, nullptr, this, nullptr);
            side.link->stop();
        }
}

const BridgeEngine::Side &BridgeEngine::side(int index) const
{
    return sides_[index];
}

void BridgeEngine::open(int index, const QVariantMap &fields)
{
    auto &side = sides_[index];
    if (side.link)
        return;
    side.fields = fields;
    side.lastPeer.clear();
    if (fields.value("net_proto") == "Serial")
        side.link = new SerialLink(this);
    else
        side.link = new NetworkLink(this);
    auto *link = side.link;
    connect(link, &Link::connected, this, [this, index] {
        sides_[index].opened = true;
        emit stateChanged();
    });
    connect(link, &Link::failed, this, [this, index](const QString &reason) {
        close(index);
        emit error(index, reason);
    });
    connect(link, &Link::warning, this, [this, index](const QString &reason) {
        emit error(index, reason);
    });
    connect(link, &Link::received, this, [this, index](const QByteArray &bytes, const QString &peer) {
        receive(index, bytes, peer);
    });
    connect(link, &Link::peersChanged, this, [this, index](const QStringList &clients) {
        if (index == 0 && active_ && gateway_)
            forget(clients);
        emit stateChanged();
    });
    link->start(fields);
    emit stateChanged();
}

void BridgeEngine::close(int index)
{
    auto &side = sides_[index];
    if (!side.link)
        return;
    stop(index ? "Side B disconnected" : "Side A disconnected");
    auto *link = side.link;
    side.link = nullptr;
    side.opened = false;
    disconnect(link, nullptr, this, nullptr);
    link->stop();
    link->deleteLater();
    emit stateChanged();
}

QString BridgeEngine::waiting() const
{
    QStringList wait;
    for (int i = 0; i < 2; ++i) {
        const auto &side = sides_[i];
        const auto protocol = side.fields.value("net_proto").toString();
        if (!side.opened || (protocol == "TCP Server" && side.link->peers().isEmpty())
            || (protocol == "UDP" && !side.fields.value("net_use_remote").toBool() && side.lastPeer.isEmpty()))
            wait.append(i ? "B" : "A");
    }
    return wait.join('/');
}

QString BridgeEngine::start(bool gateway, const QString &mapping, int timeoutMs)
{
    if (active_ || !sides_[0].opened || !sides_[1].opened)
        return "bg_need_both";
    const auto &left = sides_[0].fields, &right = sides_[1].fields;
    if (left.value("net_proto") == "Serial" && right.value("net_proto") == "Serial"
        && left.value("ser_port") == right.value("ser_port"))
        return "bg_same_port";
    if (!waiting().isEmpty())
        return "bg_wait_target";
    reset();
    if (gateway) {
        static const QRegularExpression space("[,;\\s]+");
        static const QRegularExpression item("^([0-9]+)[:=]([0-9]+)$");
        for (const auto &token : mapping.split(space, Qt::SkipEmptyParts)) {
            const auto match = item.match(token);
            bool one, two;
            const auto a = match.captured(1).toUInt(&one), b = match.captured(2).toUInt(&two);
            if (!match.hasMatch() || !one || !two || a > 255 || b > 255)
                return "bg_gw_unit_map_bad";
            unitMap_.insert(a, b);
        }
    }
    for (auto &side : sides_) {
        side.tx = side.rx = side.mark = side.rate = 0;
        side.failed = false;
    }
    active_ = true;
    gateway_ = gateway;
    timeout_ = qBound(50, timeoutMs, 30000);
    clock_.start();
    interval_.start();
    sample_.start(1000);
    if (gateway)
        tick_.start(50);
    emit stateChanged();
    emit statistics();
    return {};
}

/**
 * reset() - 丢弃所有未完成的转换和超时恢复状态
 */
void BridgeEngine::reset()
{
    buffers_.clear();
    pending_.reset();
    queue_.clear();
    unitMap_.clear();
    serial_.clear();
    quietUntil_ = deadline_ = 0;
}

void BridgeEngine::stop(const QString &reason)
{
    if (!active_)
        return;
    active_ = false;
    sample_.stop();
    tick_.stop();
    reset();
    for (auto &side : sides_)
        side.rate = 0;
    emit statistics();
    emit stopped(reason);
    emit stateChanged();
}

bool BridgeEngine::running() const
{
    return active_;
}

/**
 * receive() - 收到一块数据时记录来源并按模式投递
 * @index: 0 为 A 端，1 为 B 端
 * @data: 本次自链路读取的字节
 * @peer: TCP 客户端或 UDP 数据报的地址和端口
 */
void BridgeEngine::receive(int index, const QByteArray &data, const QString &peer)
{
    auto &side = sides_[index];
    side.lastPeer = peer;
    if (!active_ || data.isEmpty())
        return;
    side.rx += data.size();
    if (!gateway_)
        forward(index, data);
    else if (index == 1)
        rtu(data);
    else {
        const auto proto = side.fields.value("net_proto").toString();
        tcp(data, proto == "TCP Server" || proto == "UDP" ? peer : QString());
    }
}

/**
 * forward() - 仅将发送队列已接受的数据纳入转发统计和日志
 * @from: 0 表示发往 B，1 表示发往 A
 * @data: 原始数据或转换后的完整帧
 * @target: 响应指定的 TCP 或 UDP 客户端，普通透传为空
 */
void BridgeEngine::forward(int from, const QByteArray &data, const QString &target)
{
    auto &destination = sides_[1 - from];
    if (!active_ || !destination.opened)
        return;
    QString reason;
    auto *link = destination.link;
    const auto sent = link->sendBridge(data, target, &reason);
    /* 短写等致命错误会在 sendBridge() 返回前同步关闭连接。 */
    if (!active_ || destination.link != link)
        return;
    destination.tx += sent;
    if (sent == data.size())
        destination.failed = false;
    if (sent > 0)
        emit forwarded(from, data.left(sent));
    if (sent != data.size() && !destination.failed && (!gateway_ || reason != "net_no_target")) {
        destination.failed = true;
        emit error(1 - from, reason);
    }
}

/**
 * forget() - 清理离开的客户端，等待在途响应完成后丢弃
 * @clients: TCP 服务端当前仍已连接的全部标识
 */
void BridgeEngine::forget(const QStringList &clients)
{
    for (auto it = buffers_.begin(); it != buffers_.end();)
        if (clients.contains(it.key()))
            ++it;
        else
            it = buffers_.erase(it);
    queue_.removeIf([&clients](const Request &item) { return !clients.contains(item.client); });
    if (pending_ && !clients.contains(pending_->client))
        pending_->gone = true;
}

/**
 * tcp() - 按来源重组 MBAP 请求并将其中的单元号映射到串行地址
 * @bytes: 当前来源本次到达的字节
 * @client: 独立来源键，单连接使用空串
 */
void BridgeEngine::tcp(const QByteArray &bytes, const QString &client)
{
    /* UDP 按独立报文解析，不让残缺报文占用流重组槽或污染下一包。 */
    const bool datagram = sides_[0].fields.value("net_proto").toString().startsWith("UDP");
    if (!datagram && buffers_.size() >= 16 && !buffers_.contains(client))
        return;
    QByteArray packet;
    auto &buffer = datagram ? packet : buffers_[client];
    buffer.append(bytes);
    qsizetype offset = 0;
    while (buffer.size() - offset >= 6) {
        const auto *start = buffer.constData() + offset;
        const int length = qFromBigEndian<quint16>(start + 4);
        if (length < 2 || length > 254) {
            ++offset;
            continue;
        }
        if (buffer.size() - offset < 6 + length)
            break;
        if (!qFromBigEndian<quint16>(start + 2) && queue_.size() < 32) {
            const int unit = quint8(start[6]);
            auto request = buffer.mid(offset + 6, length);
            request[0] = char(unitMap_.value(unit, unit));
            SessionStore::appendChecksum(request, 5);
            queue_.enqueue({client, buffer.mid(offset, 4), char(unit), request});
        }
        offset += 6 + length;
    }
    if (!datagram) {
        buffer.remove(0, offset);
        if (buffer.isEmpty())
            buffers_.remove(client);
    }
    pump();
}

/**
 * rtu() - 从串行流中提取匹配在途请求且通过 CRC 的响应
 * @bytes: 可能包含残帧或噪声的输入
 */
void BridgeEngine::rtu(const QByteArray &bytes)
{
    if (!pending_)
        return;
    serial_ += bytes;
    while (pending_) {
        const auto frame = Modbus::take(serial_, "rtu", pending_->rtu);
        if (frame.isEmpty())
            break;
        const auto status = Modbus::response(pending_->rtu, frame, "rtu").value("status").toString();
        if (status == "mbm_st_ok" || status == "mbm_st_exc") {
            reply(frame.mid(1, frame.size() - 3));
            break;
        }
    }
    pump();
}

/**
 * reply() - 恢复原事务号和单元号，定向返回发起方
 * @pdu: 从机正常或异常响应的功能码及后续数据
 */
void BridgeEngine::reply(const QByteArray &pdu)
{
    const auto request = *pending_;
    pending_.reset();
    serial_.clear();
    if (request.gone)
        return;
    QByteArray frame = request.prefix;
    frame.append(char(0)).append(char(pdu.size() + 1)).append(request.unit).append(pdu);
    forward(1, frame, request.client);
}

/**
 * pump() - 总线空闲时取下一笔，超时回 0x0B 并留出 200 毫秒恢复时间
 */
void BridgeEngine::pump()
{
    if (!active_ || !gateway_)
        return;
    const qint64 now = clock_.elapsed();
    if (pending_ && now >= deadline_) {
        QByteArray pdu;
        pdu.append(char(0x80 | quint8(pending_->rtu.at(1)))).append(char(0x0b));
        quietUntil_ = now + 200;
        reply(pdu);
    }
    if (now < quietUntil_)
        return;
    int broadcasts = 0;
    while (active_ && !pending_ && !queue_.isEmpty()) {
        const auto item = queue_.dequeue();
        if (item.rtu.at(0) != 0) {
            pending_ = item;
            deadline_ = now + timeout_;
        }
        forward(0, item.rtu);
        if (++broadcasts == 4)
            break;
    }
}
