/*
 * record_file.cpp - 兼容旧版 .ctrec JSON Lines 和最近录制目录。
 */
#include "record/record_file.h"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QSaveFile>
#include <algorithm>
#include <cmath>

namespace Record {
namespace {
constexpr int maxEvents = 200000;
constexpr int maxChunk = 65536;

/**
 * peerPair() - 把地址端口表示转换成文件格式
 * @endpoint: 会话中的 IPv4:端口
 *
 * Return: [地址, 端口] 数组，不可识别时为空。
 */
QJsonArray peerPair(const QString &endpoint)
{
    const QHostAddress host(endpoint.section(':', 0, -2));
    const auto port = endpoint.section(':', -1).toUShort();
    if (!port || host.protocol() != QAbstractSocket::IPv4Protocol)
        return {};
    return {host.toString(), int(port)};
}

/**
 * trackPeer() - 记录组播发送方或服务器本次实际收件人
 * @capture: 接收网络快照更新的录制
 * @tx: 发送为真
 * @endpoint: 收发时的来源或目标地址
 * @clients: 本次 TCP 广播接受完整写入的客户端
 *
 * Return: 事件的 p 字段，不需要时为未定义值。
 */
QJsonValue trackPeer(Capture &capture, bool tx, const QString &endpoint, const QStringList &clients)
{
    auto &link = capture.link;
    const auto proto = link["proto"].toString();
    const auto pair = peerPair(endpoint);
    if (proto == "TCP Server") {
        const bool broadcast = tx && (endpoint.isEmpty() || endpoint == "__all__");
        QJsonArray targets;
        if (broadcast) {
            for (const auto &client : clients) {
                const auto recipient = peerPair(client);
                if (!recipient.isEmpty() && !targets.contains(recipient))
                    targets.append(recipient);
            }
        } else if (!pair.isEmpty()) {
            targets.append(pair);
        } else {
            link = {};
            return QJsonValue::Undefined;
        }
        auto known = link["peers"].toArray();
        for (const auto &recipient : std::as_const(targets))
            if (!known.contains(recipient))
                known.append(recipient);
        link["peers"] = known;
        if (known.size() == 1) {
            link["remote_ip"] = known.at(0).toArray().at(0);
            link["remote_port"] = known.at(0).toArray().at(1);
        } else {
            link.remove("remote_ip");
            link.remove("remote_port");
        }
        if (!broadcast)
            return pair;
        return targets.isEmpty() ? QJsonValue("__all__") : QJsonValue(targets);
    }
    if (proto == "UDP" && (!tx || !endpoint.isEmpty())
        && pair != QJsonArray{link.value("remote_ip"), link.value("remote_port")})
        link = {};
    if (proto == "UDP Multicast" && !tx) {
        if (pair.isEmpty()) {
            link = {};
            return QJsonValue::Undefined;
        }
        if (link.contains("rx_peer_ip") &&
            pair != QJsonArray{link.value("rx_peer_ip"), link.value("rx_peer_port")}) {
            capture.severalSenders = true;
            link.remove("rx_peer_ip");
            link.remove("rx_peer_port");
        }
        if (!capture.severalSenders) {
            link["rx_peer_ip"] = pair.at(0);
            link["rx_peer_port"] = pair.at(1);
        }
        return pair;
    }
    return QJsonValue::Undefined;
}

/**
 * encode() - 编码单行 JSON
 * @object: 借用的头部或事件对象
 *
 * Return: 以 LF 结尾的 UTF-8 字节串。
 */
QByteArray encode(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}
}

void Capture::append(double stamp, bool tx, const QByteArray &data, const QString &peer,
                     const QStringList &peers)
{
    if (data.isEmpty() || truncated)
        return;
    const auto sidecar = link.isEmpty() ? QJsonValue(QJsonValue::Undefined)
                                        : trackPeer(*this, tx, peer, peers);
    if (events.isEmpty())
        wall = stamp;
    if (stamp < wall.toDouble()) {
        for (auto &e : events)
            e.time += wall.toDouble() - stamp;
        wall = stamp;
    }
    const auto t = stamp - wall.toDouble();
    auto pos = events.size();
    if (!events.isEmpty() && t < events.constLast().time)
        pos = std::upper_bound(events.cbegin(), events.cend(), t,
              [](double value, const Event &e) { return value < e.time; }) - events.cbegin();
    for (qsizetype offset = 0; offset < data.size(); offset += maxChunk) {
        if (events.size() >= maxEvents) {
            truncated = true;
            break;
        }
        const auto chunk = data.mid(offset, maxChunk);
        events.insert(pos++, Event{t, tx, chunk, sidecar});
        bytes += chunk.size();
        rx += !tx;
    }
}

QString Capture::load(const QString &path)
{
    QFile file(path);
    if (!file.open(QFile::ReadOnly))
        return file.errorString();
    if (file.size() > (64 << 20))
        return QStringLiteral("文件过大（上限 64 MB）");
    Capture next;
    bool header = false;
    while (!file.atEnd()) {
        const auto line = file.readLine().trimmed();
        if (line.isEmpty())
            continue;
        const auto obj = QJsonDocument::fromJson(line).object();
        if (!header) {
            if (obj["_"] != "ctrec") {
                ++next.badLines;
                continue;
            }
            if (obj["v"].toInt() != 1)
                return QStringLiteral("不支持的录制文件版本：") + obj["v"].toVariant().toString();
            header = true;
            next.note = obj["note"].toString();
            next.created = obj["created"].toString();
            next.link = obj["link"].toObject();
            bool ok = false;
            const auto wallTime = obj["wall_t0"].toVariant().toDouble(&ok);
            if (ok && std::isfinite(wallTime))
                next.wall = wallTime;
            continue;
        }
        bool ok = false;
        const double t = obj["t"].toVariant().toDouble(&ok);
        const auto d = obj["d"].toString();
        auto hex = obj["b"].toString().toLatin1().simplified();
        hex.replace(" ", "");
        const auto chunk = QByteArray::fromHex(hex);
        if (!ok || !std::isfinite(t) || (d != "tx" && d != "rx") || chunk.isEmpty()
            || chunk.size() > maxChunk || chunk.toHex() != hex.toLower()) {
            ++next.badLines;
            continue;
        }
        if (next.events.size() >= maxEvents)
            return QStringLiteral("事件过多（上限 200000 条）");
        next.events.append({qMax(0., t), d == "tx", chunk, obj["p"]});
        next.bytes += chunk.size();
        next.rx += d == "rx";
    }
    if (file.error() != QFileDevice::NoError)
        return file.errorString();
    if (!header)
        return QStringLiteral("不是有效的录制文件（缺文件头）");
    std::stable_sort(next.events.begin(), next.events.end(),
                     [](const Event &a, const Event &b) { return a.time < b.time; });
    *this = std::move(next);
    return {};
}

QString Capture::save(const QString &path) const
{
    QSaveFile file(path);
    if (!file.open(QFile::WriteOnly))
        return file.errorString();
    QJsonObject head{{"_", "ctrec"}, {"v", 1}, {"note", note},
                     {"created", QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss")}};
    if (wall.isDouble())
        head["wall_t0"] = wall;
    QJsonObject meta;
    for (auto key : {"proto", "local_ip", "local_port", "remote_ip", "remote_port",
                     "rx_peer_ip", "rx_peer_port", "peers"})
        if (link.contains(key) && !link[key].isNull() && !(link[key].isString() && link[key].toString().isEmpty()))
            meta[key] = link[key];
    if (meta.value("peers").isArray() && meta.value("peers").toArray().isEmpty())
        meta.remove("peers");
    if (!meta.isEmpty())
        head["link"] = meta;
    auto line = encode(head);
    if (file.write(line) != line.size())
        return file.errorString();
    for (const auto &e : events) {
        QJsonObject item{{"t", std::round(e.time * 1e4) / 1e4}, {"d", e.tx ? "tx" : "rx"},
                         {"b", QString::fromLatin1(e.bytes.toHex(' ').toUpper())}};
        if (!e.peer.isUndefined() && !e.peer.isNull())
            item["p"] = e.peer;
        line = encode(item);
        if (file.write(line) != line.size())
            return file.errorString();
    }
    if (!file.commit())
        return file.errorString();
    return {};
}

QJsonArray recent(const QString &indexPath, const QString &path)
{
    QJsonArray items;
    QFile file(indexPath);
    if (file.open(QFile::ReadOnly) && file.size() <= (2 << 20)) {
        const auto index = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        if (index["version"].toInt() == 1) {
            const auto old = index["items"].toArray();
            for (const auto &entry : old) {
                auto item = entry.toObject();
                const QFileInfo info(item["path"].toString());
                if (!info.isFile() || (!path.isEmpty() && info == QFileInfo(path)))
                    continue;
                item["path"] = info.absoluteFilePath();
                item["size"] = info.size();
                if (item["name"].toString().isEmpty())
                    item["name"] = info.fileName();
                items.append(item);
                if (items.size() == 200)
                    break;
            }
        }
    }
    if (path.isEmpty())
        return items;
    QFile source(path);
    if (!source.open(QFile::ReadOnly))
        return items;
    const auto head = QJsonDocument::fromJson(source.readLine((1 << 20) + 1)).object();
    if (head["_"] != "ctrec" || head["v"].toInt() != 1)
        return items;
    const QFileInfo info(source);
    items.prepend(QJsonObject{{"path", info.absoluteFilePath()}, {"name", info.fileName()},
        {"size", info.size()}, {"modified", info.lastModified().toMSecsSinceEpoch() / 1000.},
        {"created", head["created"].toString().left(80)}, {"note", head["note"].toString().left(240)},
        {"proto", head["link"].toObject()["proto"].toString().left(80)}});
    if (items.size() > 200)
        items.removeLast();
    QDir().mkpath(QFileInfo(indexPath).absolutePath());
    QSaveFile out(indexPath);
    const auto data = encode({{"version", 1}, {"items", items}});
    if (out.open(QFile::WriteOnly) && out.write(data) == data.size())
        out.commit();
    return items;
}
}
