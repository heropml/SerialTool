/*
 * network_test.cpp - 用本机回环重放双 TCP 客户端及 UDP、组播收发。
 *
 * 测试只使用系统分配的临时端口，组播只在回环接口运行。
 */
#include "transport/network_link.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUdpSocket>
#include <QtTest>

namespace {
class ShortWriter final : public QTcpSocket {
public:
    /**
     * ShortWriter() - 创建不访问网络的已连接写入替身
     * @parent: 负责回收套接字的链路
     */
    explicit ShortWriter(QObject *parent) : QTcpSocket(parent)
    {
        setSocketState(ConnectedState);
        setOpenMode(QIODevice::ReadWrite);
    }

    /**
     * writeData() - 接受除末字节之外的全部数据
     * @bytes: 本次尝试写出的字节
     * @size: 字节数，测试输入始终大于一
     *
     * Return: 接受的前缀字节数。
     */
    qint64 writeData(const char *bytes, qint64 size) override
    {
        prefix.append(bytes, size - 1);
        return size - 1;
    }

    QByteArray prefix;
};

/**
 * localFields() - 生成监听本地回环地址的配置
 * @protocol: 原版网络协议名称
 * @port: 本次测试分配的端口
 *
 * Return: 可交给连接对象的配置副本。
 */
QVariantMap localFields(const QString &protocol, quint16 port)
{
    return {{"net_proto", protocol}, {"net_local_ip", "127.0.0.1"},
            {"net_local_port", QString::number(port)}};
}

/**
 * clientFields() - 生成指向本机回环服务的客户端配置
 * @port: 对端 TCP 端口号
 *
 * Return: 可以直接打开的 TCP 客户端配置。
 */
QVariantMap clientFields(quint16 port)
{
    return {{"net_proto", "TCP Client"}, {"net_remote_ip", "127.0.0.1"},
            {"net_remote_port", QString::number(port)}};
}

/**
 * udpPort() - 用临时套接字查找空闲回环端口
 *
 * Return: 系统分配的本地 UDP 端口，失败返回 0。
 */
quint16 udpPort()
{
    QUdpSocket socket;
    socket.setProxy(QNetworkProxy::NoProxy);
    if (!socket.bind(QHostAddress::LocalHost, 0))
        return 0;
    return socket.localPort();
}
}

class NetworkTest final : public QObject {
    Q_OBJECT

private slots:
    /**
     * initTestCase() - 关闭测试进程的网络代理，避免回环受代理配置影响
     */
    void initTestCase()
    {
        QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    }

    /**
     * shortClientWrite() - 客户端半帧已入队时销毁流并只报告一次致命错误
     */
    void shortClientWrite()
    {
        NetworkLink client;
        auto *socket = new ShortWriter(&client);
        client.client_ = socket;
        QSignalSpy failures(&client, &Link::failed);
        QString reason;
        QVERIFY(!client.send("abcd", {}, &reason));
        QCOMPARE(socket->prefix, QByteArray("abc"));
        QCOMPARE(reason, QString("net_send_failed"));
        QCOMPARE(failures.count(), 1);
        QVERIFY(!client.send("next", {}, &reason));
        QCOMPARE(reason, QString("net_not_open"));
        QCOMPARE(failures.count(), 1);
    }

    /**
     * replayClients() - 按原版双客户端轨迹回源、广播并关闭第二个连接
     */
    void replayClients()
    {
        QFile file(QFINDTESTDATA("reference-v2.0.0.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto steps = QJsonDocument::fromJson(file.readAll()).object()["tcp_clients"].toArray();
        QCOMPARE(steps.size(), 5);

        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
        const auto port = probe.serverPort();
        probe.close();
        NetworkLink server, a, b;
        QSignalSpy open(&server, &Link::connected);
        QSignalSpy changed(&server, &Link::peersChanged);
        QSignalSpy errors(&server, &Link::failed);
        QSignalSpy clientOpen(&a, &Link::connected);
        QSignalSpy clientDrop(&a, &Link::failed);
        QSignalSpy warnings(&server, &Link::warning);
        server.start(localFields("TCP Server", port));
        QCOMPARE(open.size(), 1);
        const auto address = "127.0.0.1:" + QString::number(port);
        QCOMPARE(open.at(0).at(0).toString(), address);
        QString error;
        QVERIFY(!server.send("no peer", {}, &error));
        QCOMPARE(error, QString("net_no_target"));
        QByteArray inputA, inputB;
        connect(&a, &Link::received, this, [&](const QByteArray &data, const QString &peer) {
            QCOMPARE(peer, address);
            inputA += data;
        });
        connect(&b, &Link::received, this, [&](const QByteArray &data) { inputB += data; });
        connect(&server, &Link::received, this, [&](const QByteArray &data, const QString &peer) {
            QVERIFY(server.peers().contains(peer));
            QVERIFY(server.send(data, peer, nullptr));
        });
        a.start(clientFields(port));
        QTRY_COMPARE(clientOpen.size(), 1);
        QTRY_COMPARE(server.peers().size(), 1);
        b.start(clientFields(port));
        QTRY_COMPARE(server.peers().size(), 2);
        const auto targets = server.peers();
        QVERIFY(targets.at(0) != targets.at(1));
        QCOMPARE(changed.last().at(0).toStringList(), targets);
        for (const auto &value : steps) {
            const auto row = value.toObject();
            const auto op = row["op"].toString();
            if (op == "close") {
                b.stop();
                QTRY_COMPARE(server.peers().size(), 1);
                QVERIFY(!server.send("old", targets.at(1), &error));
                QCOMPARE(error, QString("net_no_target"));
                continue;
            }
            const auto data = QByteArray::fromHex(row["hex"].toString().toLatin1());
            if (op == "broadcast")
                QVERIFY(server.send(data, "__all__", &error));
            else {
                auto &source = row["id"] == "A" ? a : b;
                QVERIFY(source.send(data, {}, &error));
            }
            const auto expected = row["received"].toObject();
            QTRY_COMPARE(inputA.toHex(), expected["A"].toString().toLatin1());
            QTRY_COMPARE(inputB.toHex(), expected["B"].toString().toLatin1());
        }
        const QByteArray excess(4 * 1024 * 1024 + 1, 'x');
        QVERIFY(!server.send(excess, {}, &error));
        QVERIFY(!server.send(excess, {}, &error));
        QCOMPARE(error, QString("net_send_failed"));
        QCOMPARE(warnings.size(), 1);
        QCOMPARE(errors.size(), 0);
        QVERIFY(server.send("ok", {}, &error));
        QTRY_VERIFY(inputA.endsWith("ok"));
        QVERIFY(!server.send(excess, {}, &error));
        QCOMPARE(warnings.size(), 2);
        server.stop();
        QTRY_COMPARE(clientDrop.size(), 1);
        QVERIFY(server.peers().isEmpty());
        QCOMPARE(errors.size(), 0);
    }

    /**
     * connectLifecycle() - 验证拒绝连接、连接中取消及复用同一对象的清理
     */
    void connectLifecycle()
    {
        QTcpServer listener;
        QVERIFY(listener.listen(QHostAddress::LocalHost, 0));
        const auto fields = clientFields(listener.serverPort());
        listener.close();
        NetworkLink client;
        QSignalSpy opened(&client, &Link::connected);
        QSignalSpy failed(&client, &Link::failed);
        client.start(fields);
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 12000);
        const auto reason = failed.first().first().toString();
#ifdef Q_OS_MACOS
        /* Darwin 上关闭的回环端口也可能经 Qt 报告为网络不可达。 */
        QVERIFY2(reason == "err_hint_refused" || reason == "err_hint_unreachable", qPrintable(reason));
#else
        QCOMPARE(reason, QString("err_hint_refused"));
#endif
        QCOMPARE(opened.count(), 0);
        failed.clear();
        client.start(fields);
        client.stop();
        client.stop();
        QVERIFY(listener.listen(QHostAddress::LocalHost, 0));
        client.start(clientFields(listener.serverPort()));
        QTRY_COMPARE(opened.count(), 1);
        QTRY_VERIFY(listener.hasPendingConnections());
        QCOMPARE(failed.count(), 0);
        client.stop();
        QString error;
        QVERIFY(!client.send("after stop", {}, &error));
        QCOMPARE(error, QString("net_not_open"));
        QCOMPARE(failed.count(), 0);
    }

    /**
     * datagrams() - 验证逐包交付、动态回复、指定远端、长度限制和目标清理
     */
    void datagrams()
    {
        NetworkLink udp;
        QSignalSpy received(&udp, &Link::received);
        QSignalSpy errors(&udp, &Link::failed);
        QUdpSocket first, second;
        QVERIFY(first.bind(QHostAddress::LocalHost, 0));
        QVERIFY(second.bind(QHostAddress::LocalHost, 0));
        const auto port = udpPort();
        QVERIFY(port);
        auto fields = localFields("UDP", port);
        fields["net_remote_ip"] = "127.0.0.1";
        fields["net_remote_port"] = first.localPort();
        fields["net_use_remote"] = false;
        udp.start(fields);
        QCOMPARE(errors.count(), 0);
        QString error;
        QVERIFY(!udp.send("pre", {}, &error));
        QCOMPARE(error, QString("net_no_target"));
        const QByteArray binary = QByteArray::fromHex("00ff0d0a");
        QCOMPARE(first.writeDatagram(binary, QHostAddress::LocalHost, port), binary.size());
        QCOMPARE(first.writeDatagram("2", QHostAddress::LocalHost, port), 1);
        QTRY_COMPARE(received.count(), 2);
        QCOMPARE(received.at(0).at(0).toByteArray(), binary);
        QCOMPARE(received.at(1).at(0).toByteArray(), QByteArray("2"));
        QCOMPARE(received.at(0).at(1).toString(), "127.0.0.1:" + QString::number(first.localPort()));
        QVERIFY(udp.send(binary, {}, &error));
        QTRY_VERIFY(first.hasPendingDatagrams());
        QCOMPARE(first.receiveDatagram().data(), binary);
        QCOMPARE(second.writeDatagram("3", QHostAddress::LocalHost, port), 1);
        QTRY_COMPARE(received.count(), 3);
        QVERIFY(udp.send("reply", {}, &error));
        QTRY_VERIFY(second.hasPendingDatagrams());
        QCOMPARE(second.receiveDatagram().data(), QByteArray("reply"));
        QVERIFY(!first.hasPendingDatagrams());
        udp.start(fields);
        QVERIFY(!udp.send("stale", {}, &error));
        QCOMPARE(error, QString("net_no_target"));
        fields["net_use_remote"] = true;
        udp.start(fields);
        QCOMPARE(second.writeDatagram("4", QHostAddress::LocalHost, port), 1);
        QTRY_COMPARE(received.count(), 4);
        QVERIFY(!udp.send(QByteArray(65508, 'x'), {}, &error));
        QCOMPARE(error, QString("net_send_failed"));
        QVERIFY(udp.send("fixed", {}, &error));
        QTRY_VERIFY(first.hasPendingDatagrams());
        QCOMPARE(first.receiveDatagram().data(), QByteArray("fixed"));
        QVERIFY(!second.hasPendingDatagrams());
        QCOMPARE(errors.count(), 0);
    }

    /**
     * invalidParameters() - 无效配置不能降级到通配地址或随机端口
     */
    void invalidParameters()
    {
        NetworkLink link;
        QSignalSpy failed(&link, &Link::failed);
        QSignalSpy opened(&link, &Link::connected);
        auto invalid = [&](const QVariantMap &fields, const QString &key) {
            link.start(fields);
            QCOMPARE(failed.count(), 1);
            QCOMPARE(failed.takeFirst().first().toString(), key);
            QCOMPARE(opened.count(), 0);
        };
        auto udp = localFields("UDP", 0);
        invalid(udp, "err_bad_port");
        udp["net_local_port"] = "65536";
        invalid(udp, "err_bad_port");
        udp["net_local_ip"] = "no-such-interface";
        invalid(udp, "err_not_local_ip");
        for (const auto *protocol : {"UDP", "TCP Server"}) {
            auto empty = localFields(protocol, 0);
            empty["net_local_ip"] = "";
            invalid(empty, "err_not_local_ip");
            empty["net_local_ip"] = "::";
            invalid(empty, "err_not_local_ip");
        }
        auto tcp = clientFields(0);
        invalid(tcp, "err_bad_port");
        tcp["net_remote_ip"] = "localhost";
        invalid(tcp, "err_bad_ip");
        auto multi = localFields("UDP Multicast", 5678);
        multi["net_group_addr"] = "127.0.0.1";
        invalid(multi, "err_not_multicast");
        multi["net_group_addr"] = "239.0.0";
        invalid(multi, "err_not_multicast");
        QUdpSocket owner;
        QVERIFY(owner.bind(QHostAddress::LocalHost, 0, QUdpSocket::DontShareAddress));
        link.start(localFields("UDP", owner.localPort()));
        QCOMPARE(failed.count(), 1);
        QCOMPARE(opened.count(), 0);
        QTcpServer listener;
        QVERIFY(listener.listen(QHostAddress::LocalHost, 0));
        link.start(localFields("TCP Server", listener.serverPort()));
        QCOMPARE(failed.count(), 2);
        QCOMPARE(opened.count(), 0);
    }

    /**
     * multicastLoopback() - 在同一回环网卡验证入组、共享端口、退组和重开
     */
    void multicastLoopback()
    {
        const auto port = udpPort();
        QVERIFY(port);
        auto fields = localFields("UDP Multicast", port);
        fields["net_group_addr"] = "239.255.42.77";
        NetworkLink sender, receiver;
        QSignalSpy opened(&sender, &Link::connected);
        QSignalSpy joined(&receiver, &Link::connected);
        QSignalSpy received(&receiver, &Link::received);
        sender.start(fields);
        if (opened.isEmpty())
            QSKIP("Loopback multicast membership unavailable on this host");
        receiver.start(fields);
        QCOMPARE(joined.count(), 1);
        auto *socket = sender.findChild<QUdpSocket *>();
        QVERIFY(socket);
        const auto iface = socket->multicastInterface();
        if (!iface.isValid() || !iface.flags().testFlag(QNetworkInterface::IsLoopBack))
            QSKIP("No verified loopback multicast interface");
        QCOMPARE(socket->socketOption(QAbstractSocket::MulticastTtlOption).toInt(), 16);
        socket->setSocketOption(QAbstractSocket::MulticastTtlOption, 0);
        QVERIFY(socket->socketOption(QAbstractSocket::MulticastLoopbackOption).toInt());
        QVERIFY(sender.send("hello", {}, nullptr));
        QTRY_COMPARE_WITH_TIMEOUT(received.count(), 1, 1500);
        QCOMPARE(received.at(0).at(0).toByteArray(), QByteArray("hello"));
        receiver.stop();
        receiver.start(fields);
        QCOMPARE(joined.count(), 2);
        QVERIFY(sender.send("again", {}, nullptr));
        QTRY_COMPARE_WITH_TIMEOUT(received.count(), 2, 1500);
        QCOMPARE(received.at(1).at(0).toByteArray(), QByteArray("again"));
        sender.stop();
        receiver.stop();
    }
};

QTEST_GUILESS_MAIN(NetworkTest)
#include "network_test.moc"
