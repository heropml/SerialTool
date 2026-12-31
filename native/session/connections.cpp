/*
 * connections.cpp - 管理串口和网络端点、重连及后台会话路由。
 *
 * 操作限会话线程。每次尝试及每次退避均分配独立代次，
 * 任何回调都不能通过活动下标推断连接归属。
 */
#include "session/session_store.h"
#include "transport/network_link.h"
#include "transport/serial_link.h"
#include "transport/hardware_link.h"
#include <QTimer>
#include <utility>

namespace {
/**
 * bindsPort() - 判断是否独占本地监听端口
 * @protocol: 原版协议标识
 *
 * Return: TCP 服务端、UDP 和组播返回真。
 */
bool bindsPort(const QString &protocol)
{
    return protocol == "TCP Server" || protocol == "UDP" || protocol == "UDP Multicast";
}
}

/**
 * conflict() - 检查同窗内串口、硬件端点及监听地址的冲突
 * @index: 正在尝试打开的会话下标
 *
 * Return: 已占用资源的标签下标，无冲突时返回 -1。
 */
int SessionStore::conflict(int index) const
{
    const auto &s = at(index);
    for (int i = 0; i < count(); ++i) {
        const auto &b = at(i);
        if (i == index || !b.link)
            continue;
        if (s.protocol == b.protocol && (s.protocol == "Serial" || s.protocol == "RTT" || s.protocol == "BLE")) {
            const QString key = s.protocol == "RTT" ? "rtt_probe" : s.protocol == "BLE" ? "ble_address" : "ser_port";
            auto device = s.fields.value(key).toString().trimmed();
            auto other = b.fields.value(key).toString().trimmed();
            if (s.protocol == "RTT") {
                if (device.isEmpty())
                    device = s.retryProbe;
                if (other.isEmpty())
                    other = b.lines.value(key, b.retryProbe).toString();
                bool ok = false;
                const auto number = device.toULongLong(&ok);
                if (ok)
                    device = QString::number(number);
                const auto occupied = other.toULongLong(&ok);
                if (ok)
                    other = QString::number(occupied);
            }
            if (s.protocol == "BLE") {
                device.remove(':').remove('-');
                other.remove(':').remove('-');
            }
            if (!device.isEmpty() && !device.compare(other, Qt::CaseInsensitive))
                return i;
        }
        if (bindsPort(s.protocol) && bindsPort(b.protocol)
            && s.fields.value("net_local_port").toInt() == b.fields.value("net_local_port").toInt()) {
            const auto ip = s.fields.value("net_local_ip").toString().trimmed();
            const auto other = b.fields.value("net_local_ip").toString().trimmed();
            const QStringList any{"", "0.0.0.0", "::", "::0"};
            if (ip == other || any.contains(ip) || any.contains(other))
                return i;
        }
    }
    return -1;
}

void SessionStore::openLink()
{
    auto &s = current();
    if (s.generation)
        return;
    if (s.protocol == "Virtual") {
        openVirtual(s.loopback);
        return;
    }
    if (s.protocol != "Serial" && s.protocol != "TCP Client" && !bindsPort(s.protocol)
        && s.protocol != "BLE" && s.protocol != "RTT") {
        emit linkError(active, "net_not_open");
        return;
    }
    s.fields["net_proto"] = s.protocol;
    startLink(active);
}

/**
 * startLink() - 创建一个新代次，先安装信号再调用可能同步成功的 start
 * @index: 目标标签下标，允许后台标签
 */
void SessionStore::startLink(int index)
{
    auto &s = sessions[index];
    const auto generation = s.generation = ++nextGeneration;
    s.retryMs = 0;
    const int busy = conflict(index);
    if (busy >= 0) {
        detail = QString::number(busy + 1);
        failLink(generation, "session_conflict");
        return;
    }
    if (factory_)
        s.link = factory_(this, s.protocol);
    else if (s.protocol == "Serial")
        s.link = new SerialLink(this);
    else if (s.protocol == "BLE" || s.protocol == "RTT")
        s.link = new HardwareLink(this);
    else
        s.link = new NetworkLink(this);
    auto *link = s.link;
    connect(link, &Link::connected, this, [this, generation](const QString &endpoint) {
        const int i = owner(generation);
        if (i < 0)
            return;
        auto &session = sessions[i];
        session.open = true;
        session.endpoint = endpoint;
        session.attempts = session.missing = 0;
        emit linkUpdated(i, true);
    });
    connect(link, &Link::failed, this, [this, generation](const QString &reason) {
        failLink(generation, reason);
    });
    connect(link, &Link::warning, this, [this, generation](const QString &reason) {
        const int i = owner(generation);
        if (i >= 0) {
            if (reason == "net_send_failed")
                ++sessions[i].txErrors;
            emit linkError(i, reason);
        }
    });
    connect(link, &Link::received, this, [this, generation](const QByteArray &bytes, const QString &peer) {
        const int i = owner(generation);
        if (i < 0 || !at(i).open)
            return;
        auto &session = sessions[i];
        const bool newPeer = session.protocol == "UDP" && !session.fields.value("net_use_remote").toBool()
            && !peer.isEmpty() && session.peers.value(0) != peer;
        if (newPeer)
            session.peers = {peer};
        qint64 ns = -1;
        if (session.protocol == "Serial") {
            const auto time = session.link->property("lastReadNs");
            if (time.isValid())
                ns = time.toLongLong();
        }
        /* 动态 UDP 空报文只切换回复地址，不成为接收帧或任务输入。 */
        if (!bytes.isEmpty())
            record(i, false, bytes, peer, ns);
        const int updated = newPeer ? owner(generation) : -1;
        if (updated >= 0)
            emit linkUpdated(updated, false);
    });
    connect(link, &Link::peersChanged, this, [this, generation](const QStringList &peers) {
        const int i = owner(generation);
        if (i < 0)
            return;
        auto &session = sessions[i];
        session.peers = peers;
        if (session.protocol == "TCP Server") {
            /* 地址和端口可复用，延迟回包必须能识别上一次连接。 */
            QHash<QString, quint64> online;
            for (const auto &peer : peers) {
                const auto epoch = session.peerEpochs.value(peer);
                online.insert(peer, epoch ? epoch : ++nextPeerEpoch);
            }
            session.peerEpochs.swap(online);
            session.hadClient |= !peers.isEmpty();
        }
        if (!peers.contains(session.target))
            session.target.clear();
        emit linkUpdated(i, false);
    });
    connect(link, &Link::configured, this, [this, generation](const QVariantMap &fields, bool applied) {
        const int i = owner(generation);
        if (i < 0)
            return;
        for (const auto &key : {"ser_baud", "ser_databits", "ser_parity", "ser_stopbits", "ser_flow"})
            if (fields.contains(key))
                sessions[i].fields[key] = fields.value(key);
        emit linkUpdated(i, true);
        if (applied && owner(generation) == i && at(i).open)
            emit serialConfigured(i);
    });
    connect(link, &Link::linesChanged, this, [this, generation](const QVariantMap &lines) {
        const int i = owner(generation);
        if (i < 0 || at(i).lines == lines)
            return;
        sessions[i].lines = lines;
        emit linkUpdated(i, false);
    });
    auto snapshot = s.fields;
    if (s.protocol == "RTT" && !s.retryProbe.isEmpty())
        snapshot["rtt_probe"] = s.retryProbe;
    emit linkUpdated(index, false);
    if (owner(generation) >= 0)
        link->start(snapshot);
}

/**
 * release() - 先作废代次，再停止驱动并释放会话运行状态
 * @s: 正在关闭的会话，保留连接快照、草稿及历史
 *
 * Context: 关闭串口时可能等待专属线程退出。
 */
void SessionStore::release(SessionData &s)
{
    s.generation = 0;
    s.open = false;
    s.retryDeferred = false;
    s.retryMs = s.missing = s.attempts = 0;
    s.lastReadNs = -1;
    s.lastGapMs = 0;
    s.endpoint.clear();
    s.peers.clear();
    s.peerEpochs.clear();
    s.hadClient = false;
    s.target.clear();
    s.lines.clear();
    s.retryProbe.clear();
    if (auto *link = std::exchange(s.link, nullptr)) {
        link->disconnect(this);
        link->stop();
        link->deleteLater();
    }
}

void SessionStore::closeLink()
{
    if (!current().generation)
        return;
    release(current());
    emit linkUpdated(active, true);
}

/**
 * failLink() - 按原版策略区分首次打开失败与意外掉线
 * @generation: 发生故障的连接代次
 * @reason: 后端错误键或消息
 */
void SessionStore::failLink(quint64 generation, const QString &reason)
{
    const int index = owner(generation);
    if (index < 0)
        return;
    auto &s = sessions[index];
    const bool serial = s.protocol == "Serial";
    if (reason == "err_conn_timeout")
        ++s.connTimeouts;
    const bool wasOpen = s.open;
    const int attempts = s.attempts;
    /* 端口仍缺失的定时扫描和本窗口内的资源冲突没有实际打开驱动。 */
    const bool invalid = reason == "err_bad_port" || reason == "err_bad_ip" || reason == "err_not_local_ip"
            || reason == "err_not_multicast" || reason == "err_no_port" || reason == "ble_err_bad_uuid"
            || reason == "ble_err_no_address" || reason == "rtt_err_bad_address"
            || reason == "err_bad_baud" || reason == "rtt_err_bad_speed"
            || reason == "rtt_err_bad_channel" || reason == "rtt_err_no_device";
    if (wasOpen || (s.link && !invalid)) {
        if (reason == "net_send_failed")
            ++s.txErrors;
        else
            ++s.rxErrors;
    }
    const auto probe = s.protocol == "RTT" ? s.lines.value("rtt_probe", s.retryProbe).toString() : QString();
    const bool again = reason != "session_conflict" && (s.open || attempts > 0)
        && s.fields.value("auto_reconnect", true).toBool()
        && ((!serial && s.protocol != "BLE") || attempts < 10)
        && (s.protocol != "RTT" || attempts < 5);
    release(s);
    if (again) {
        s.retryProbe = probe;
        s.attempts = attempts;
        s.generation = ++nextGeneration;
        s.retryMs = serial ? qMin(5000, 500 * (attempts + 1))
                           : qMin(30000, 1000 << qMin(5, attempts));
        QTimer::singleShot(s.retryMs, Qt::PreciseTimer, this,
                           [this, token = s.generation] { retry(token); });
    }
    const auto id = s.id;
    emit linkUpdated(index, true);
    /* 串口第一次掉线和最终放弃时均提示，连续自动重试只更新状态和计数。 */
    const bool silentRetry = serial && !wasOpen && attempts > 0 && again;
    if (!silentRetry && index < count() && at(index).id == id)
        emit linkError(index, reason, wasOpen);
}

void SessionStore::setClosePending(int index, bool pending)
{
    auto &s = sessions[index];
    s.closePending = pending;
    if (!pending && std::exchange(s.retryDeferred, false) && s.retryMs)
        QTimer::singleShot(500, this, [this, token = s.generation] { retry(token); });
}

/**
 * retry() - 重试原端点，串口缺失时只消耗本次尝试次数
 * @generation: 此次等待的代次，用户关闭后失效
 */
void SessionStore::retry(quint64 generation)
{
    const int i = owner(generation);
    if (i < 0 || !at(i).retryMs)
        return;
    auto &s = sessions[i];
    if (s.closePending) {
        s.retryDeferred = true;
        return;
    }
    if (s.protocol == "Virtual") {
        s.retryMs = s.attempts = 0;
        s.generation = ++nextGeneration;
        s.open = true;
        emit linkUpdated(i, true);
        return;
    }
    ++s.attempts;
    const QString device = s.fields.value("ser_port").toString();
    if (s.protocol == "Serial" && scanned_ && !device.contains("://") && !ports_.contains(device)) {
        failLink(generation, "serial_removed");
        return;
    }
    startLink(i);
}

void SessionStore::scanPorts(const QStringList &devices)
{
    const auto previous = ports_;
    scanned_ = true;
    ports_ = devices;
    QList<quint64> removed, returned;
    for (auto &s : sessions) {
        if (s.protocol != "Serial" || !s.generation)
            continue;
        const auto port = s.fields.value("ser_port").toString();
        if (port.contains("://"))
            continue;
        if (devices.contains(port)) {
            s.missing = 0;
            if (s.retryMs && !previous.contains(port))
                returned.append(s.generation);
        } else if (s.open && ++s.missing >= 3) {
            removed.append(s.generation);
        }
    }
    for (auto generation : removed)
        failLink(generation, "serial_removed");
    for (auto generation : returned)
        retry(generation);
}

void SessionStore::reconfigure(const QVariantMap &fields)
{
    const auto &s = current();
    if (!s.open || !s.link || s.protocol != "Serial")
        return;
    QVariantMap changed = s.fields;
    for (const auto &key : {"ser_baud", "ser_databits", "ser_parity", "ser_stopbits", "ser_flow"})
        if (fields.contains(key))
            changed[key] = fields.value(key);
    if (changed != s.fields)
        s.link->reconfigure(changed);
}

void SessionStore::serialControl(const QString &action, bool on)
{
    const auto &s = current();
    if (s.open && s.link && s.protocol == "Serial") {
        if (action == "dtr" || action == "rts")
            current().fields["serial_" + action] = on;
        s.link->control(action, on);
    }
}
