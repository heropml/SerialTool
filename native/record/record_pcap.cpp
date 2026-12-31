/*
 * record_pcap.cpp - 合成以太网帧，不采集网卡流量，不模拟握手或重传。
 */
#include "record/record_pcap.h"
#include "session/session_store.h"
#include "transport/link.h"
#include <QDataStream>
#include <QFile>
#include <QNetworkInterface>
#include <QSaveFile>
#include <QTcpSocket>
#include <QtEndian>
#include <cmath>

namespace Record {
namespace {
using Peer = QPair<quint32, quint16>;
using Sequence = QPair<quint32, quint32>;

/**
 * parse() - 解析 IPv4 对端
 * @item: 地址与端口数组，或地址:端口字符串
 *
 * Return: 主机字节序的地址和端口，失败时均为零。
 */
Peer parse(const QJsonValue &item)
{
    const auto pair = item.toArray();
    const auto text = item.toString();
    const auto host = pair.size() == 2 ? pair.at(0).toString() : text.section(':', 0, -2);
    const auto port = (pair.size() == 2 ? pair.at(1).toVariant().toString()
                                        : text.section(':', -1)).toUShort();
    QHostAddress ip(host.trimmed());
    if (host.count('.') != 3 || ip.protocol() != QAbstractSocket::IPv4Protocol || !port)
        return {};
    return {ip.toIPv4Address(), port};
}

/**
 * peers() - 规范化单个对端或广播收件人列表
 * @item: 事件 p 字段或快照 peers 字段
 *
 * Return: 按原顺序去重后的有效地址列表。
 */
QList<Peer> peers(const QJsonValue &item)
{
    auto p = parse(item);
    if (p.second)
        return {p};
    QList<Peer> result;
    const auto list = item.toArray();
    for (const auto &v : list) {
        p = parse(v);
        if (p.second && !result.contains(p))
            result.append(p);
    }
    return result;
}

/**
 * endpoints() - 验证快照并兼容旧版省略本地端点的录制
 * @link: 录制头中的端点快照
 * @local: 输出本地端点
 * @remote: 输出远端地址，服务器可留空
 *
 * Return: 支持合成抓包时为真。
 */
bool endpoints(const QJsonObject &link, Peer &local, Peer &remote)
{
    const auto proto = link["proto"].toString();
    const bool server = proto == "TCP Server";
    auto ip = link["local_ip"].toString();
    if (ip.isEmpty())
        ip = "10.0.0.1";
    auto port = link["local_port"];
    if (!server && (port.isUndefined() || port.isNull() || port == ""))
        port = 40000;
    local = parse(QJsonArray{ip, port});
    remote = parse(QJsonArray{link["remote_ip"], link["remote_port"]});
    if (!local.first || !local.second || (!server && !remote.second))
        return false;
    if (proto == "UDP Multicast")
        return QHostAddress(remote.first).isMulticast();
    return server || proto == "TCP Client" || proto == "UDP";
}

/**
 * checksum() - 求网络字节序反码和校验
 * @bytes: IPv4 首部或含伪首部的传输层报文
 *
 * Return: 主机字节序的 16 位校验和。
 */
quint16 checksum(const QByteArray &bytes)
{
    quint32 sum = 0;
    for (int i = 1; i < bytes.size(); i += 2)
        sum += qFromBigEndian<quint16>(bytes.constData() + i - 1);
    if (bytes.size() % 2)
        sum += quint8(bytes.back()) << 8;
    while (sum >> 16)
        sum = (sum & 65535) + (sum >> 16);
    return quint16(~sum);
}

/**
 * frame() - 构造单个以太网帧并推进对应 TCP 方向的序号
 * @src: 发送端点
 * @dst: 接收端点
 * @tx: 本地发送为真
 * @tcp: 为假时合成 UDP
 * @multicast: 使用组播目的 MAC
 * @seq: 当前 TCP 流的双向序号，UDP 忽略
 * @data: 已按 IPv4 包大小限制切分的应用载荷
 *
 * Return: 含链路层头部的报文字节。
 */
QByteArray frame(Peer src, Peer dst, bool tx, bool tcp, bool multicast, Sequence &seq,
                 const QByteArray &data)
{
    const auto proto = quint8(tcp ? 6 : 17);
    const auto size = quint16(data.size() + (tcp ? 20 : 8));
    QByteArray pseudo;
    QDataStream p(&pseudo, QIODevice::WriteOnly);
    p << src.first << dst.first << quint8(0) << proto << size << src.second << dst.second;
    if (tcp) {
        auto &number = tx ? seq.first : seq.second;
        p << number << (tx ? seq.second : seq.first) << quint16(0x5018) << quint16(65535)
          << quint32(0);
        number += quint32(data.size());
    } else {
        p << size << quint16(0);
    }
    pseudo.append(data);
    auto check = checksum(pseudo);
    if (!tcp && !check)
        check = 0xffff;
    qToBigEndian(check, pseudo.data() + 12 + (tcp ? 16 : 6));
    QByteArray ip;
    QDataStream h(&ip, QIODevice::WriteOnly);
    h << quint16(0x4500) << quint16(size + 20) << quint16(0) << quint16(0x4000)
      << quint8(64) << proto << quint16(0) << src.first << dst.first;
    qToBigEndian(checksum(ip), ip.data() + 10);
    QByteArray eth = QByteArray::fromHex(tx ? "0200000000020200000000010800"
                                            : "0200000000010200000000020800");
    if (multicast) {
        eth[0] = 1;
        qToBigEndian(quint32(0x5e000000 | (dst.first & 0x007fffff)), eth.data() + 2);
    }
    return eth + ip + pseudo.mid(12);
}

/**
 * writePacket() - 写入传统包记录或带四字节对齐的增强包块
 * @stream: 小端输出流
 * @ng: 为真写 PCAPNG
 * @time: Unix 秒
 * @packet: 完整合成以太网帧
 *
 * Return: 时间戳可表示且写入成功为真。
 */
bool writePacket(QDataStream &stream, bool ng, double time, const QByteArray &packet)
{
    if (!std::isfinite(time) || time >= (ng ? 1.84e13 : 4294967296.))
        return false;
    time = qMax(0., time);
    const auto n = quint32(packet.size());
    const auto pad = (4 - n % 4) % 4;
    const auto total = 32u + n + pad;
    if (ng) {
        const auto us = quint64(std::round(time * 1e6));
        stream << 6u << total << 0u << quint32(us >> 32) << quint32(us);
    } else {
        const auto us = quint64(time) * 1000000 + quint64(std::round((time - std::floor(time)) * 1e6));
        stream << quint32(us / 1000000) << quint32(us % 1000000);
    }
    stream << n << n;
    stream.writeRawData(packet.constData(), n);
    if (ng) {
        stream.writeRawData("\0\0\0", pad);
        stream << total;
    }
    return stream.status() == QDataStream::Ok;
}
}

QJsonObject snapshot(const SessionData &session)
{
    const auto proto = session.protocol;
    const auto &fields = session.fields;
    const bool server = proto == "TCP Server", multicast = proto == "UDP Multicast";
    if (proto != "TCP Client" && !server && !multicast
        && !(proto == "UDP" && fields.value("net_use_remote").toBool()))
        return {};
    auto remoteIp = fields.value(multicast ? "net_group_addr" : "net_remote_ip").toString();
    int port = session.endpoint.section(':', -1).toUShort();
    int remotePort = multicast ? port : fields.value("net_remote_port").toInt();
    auto localIp = fields.value("net_local_ip").toString();
    QJsonArray clients;
    if (server) {
        for (const auto &address : session.peers) {
            auto p = parse(address);
            if (p.second)
                clients.append(QJsonArray{QHostAddress(p.first).toString(), int(p.second)});
        }
        const auto chosen = parse(session.target.isEmpty() && session.peers.size() == 1
                                  ? session.peers.first() : session.target);
        remoteIp = chosen.second ? QHostAddress(chosen.first).toString() : QString();
        remotePort = chosen.second;
    } else if (proto == "TCP Client" && session.link) {
        if (auto socket = session.link->findChild<QTcpSocket *>()) {
            localIp = socket->localAddress().toString();
            port = socket->localPort();
            remoteIp = socket->peerAddress().toString();
            remotePort = socket->peerPort();
        } else {
            return {};
        }
    }
    if (!QHostAddress(localIp).toIPv4Address()) {
        const auto remote = QHostAddress(remoteIp);
        localIp.clear();
        const auto interfaces = QNetworkInterface::allInterfaces();
        for (const auto &iface : interfaces) {
            if (!iface.flags().testFlag(QNetworkInterface::IsUp))
                continue;
            const auto entries = iface.addressEntries();
            for (const auto &entry : entries) {
                const auto ip = entry.ip();
                if (ip.protocol() != QAbstractSocket::IPv4Protocol || ip.isLoopback() != remote.isLoopback())
                    continue;
                if (localIp.isEmpty() || remote.isInSubnet(ip, entry.prefixLength()))
                    localIp = ip.toString();
            }
        }
        if (localIp.isEmpty())
            return {};
    }
    QJsonObject link{{"proto", proto}, {"local_ip", localIp}, {"local_port", port}};
    if (remotePort) {
        link["remote_ip"] = remoteIp;
        link["remote_port"] = remotePort;
    }
    if (!clients.isEmpty())
        link["peers"] = clients;
    Peer a, b;
    return endpoints(link, a, b) ? link : QJsonObject();
}

QStringList exportPeers(const Capture &capture)
{
    Peer local, remote;
    if (!endpoints(capture.link, local, remote))
        return {};
    QList<Peer> targets = peers(capture.link["peers"]);
    if (remote.second && !targets.contains(remote))
        targets.append(remote);
    if (capture.link["proto"] == "TCP Server")
        for (const auto &event : capture.events)
            for (const auto &p : peers(event.peer))
                if (!targets.contains(p))
                    targets.append(p);
    QStringList names;
    for (const auto &target : std::as_const(targets))
        names << QHostAddress(target.first).toString() + ':' + QString::number(target.second);
    return names;
}

QString savePcap(const QString &path, const Capture &capture, int &packets)
{
    packets = 0;
    const auto &link = capture.link;
    const auto proto = link["proto"].toString();
    const bool tcp = proto.startsWith("TCP"), multi = proto == "UDP Multicast";
    const bool ng = path.endsWith(".pcapng", Qt::CaseInsensitive);
    Peer local, remote;
    if (!endpoints(link, local, remote) || capture.events.isEmpty())
        return QStringLiteral("缺少有效的 IPv4 端点或数据");
    QSaveFile file(path);
    if (!file.open(QFile::WriteOnly))
        return file.errorString();
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    if (ng)
        out << 0x0a0d0d0au << 28u << 0x1a2b3c4du << 1u << quint64(-1) << 28u
            << 1u << 20u << 1u << 65549u << 20u;
    else
        out << 0xa1b2c3d4u << quint16(2) << quint16(4) << 0u << 0u << 65549u << 1u;
    QHash<Peer, Sequence> states;
    QList<Peer> known;
    if (remote.second)
        known.append(remote);
    int count = 0;
    for (const auto &e : capture.events) {
        if (!tcp && e.bytes.size() > 65507)
            return QStringLiteral("UDP 载荷超过 65507 字节");
        QList<Peer> targets{remote};
        if (proto == "TCP Server") {
            targets = peers(e.peer);
            if (e.peer == "__all__")
                targets = known;
            if (targets.isEmpty() && remote.second)
                targets.append(remote);
            if (targets.isEmpty())
                return QStringLiteral("缺少 TCP 客户端地址");
        }
        for (const auto &target : std::as_const(targets)) {
            if (!states.contains(target)) {
                states.insert(target, {1000, 2000});
                if (!known.contains(target))
                    known.append(target);
            }
            auto src = e.tx ? local : target;
            const auto dst = e.tx || multi ? target : local;
            if (multi && !e.tx) {
                src = e.peer.isUndefined() || e.peer.isNull()
                      ? parse(QJsonArray{link["rx_peer_ip"], link["rx_peer_port"]}) : parse(e.peer);
                if (!src.second)
                    return QStringLiteral("缺少组播来源地址");
            }
            const int limit = tcp ? 65495 : 65507;
            for (qsizetype i = 0; i < e.bytes.size(); i += limit) {
                const auto packet = frame(src, dst, e.tx, tcp, multi, states[target], e.bytes.mid(i, limit));
                if (!writePacket(out, ng, capture.wall.toDouble() + e.time, packet))
                    return file.error() == QFile::NoError ? QStringLiteral("时间戳越界") : file.errorString();
                ++count;
            }
        }
    }
    if (!file.commit())
        return file.errorString();
    packets = count;
    return {};
}
}
