/*
 * bridge_tools_test.cpp - 用本机回环和模拟串口验证桥接、网关及窗口。
 * 测试始终使用临时配置，不枚举、不打开物理设备。
 */
#include "ui_state.h"
#include "bridge/bridge_engine.h"
#include "ui/bridge_tools.h"
#include "ui/resources.h"
#include "session/session_store.h"
#include "transport/link.h"
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUdpSocket>
#include <QtTest>

namespace {
/**
 * portNumber() - 预留并释放本地回环临时端口
 * @tcp: 为真时使用 TCP，否则使用 UDP
 *
 * Return: 分配的端口，系统拒绝时为零。
 */
quint16 portNumber(bool tcp)
{
    if (tcp) {
        QTcpServer socket;
        return socket.listen(QHostAddress::LocalHost) ? socket.serverPort() : 0;
    }
    QUdpSocket socket;
    return socket.bind(QHostAddress::LocalHost, 0) ? socket.localPort() : 0;
}

/**
 * local() - 生成回环端点设置
 * @protocol: UDP、TCP Server 或 TCP Client
 * @port: 本地监听端口
 * @remote: 可选的固定对端端口
 *
 * Return: 只使用回环地址的连接快照。
 */
QVariantMap local(const QString &protocol, quint16 port, quint16 remote = 0)
{
    return {{"net_proto", protocol}, {"net_local_ip", "127.0.0.1"}, {"net_local_port", port},
            {"net_remote_ip", "127.0.0.1"}, {"net_remote_port", remote}, {"net_use_remote", remote != 0}};
}

/**
 * serial() - 构造唯一允许的模拟串口
 *
 * Return: pySerial 内存回环的连接参数。
 */
QVariantMap serial()
{
    return {{"net_proto", "Serial"}, {"ser_port", "loop://"}, {"ser_baud", "115200"}};
}

/**
 * checked() - 为测试用 RTU 报文附加低字节在前的 CRC
 * @hex: 不含 CRC 的十六进制字符串
 *
 * Return: 完整的二进制 RTU 帧。
 */
QByteArray checked(const QByteArray &hex)
{
    auto bytes = QByteArray::fromHex(hex);
    SessionStore::appendChecksum(bytes, 5);
    return bytes;
}
}

class BridgeToolsTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 固定语言和字体，并强制模拟串口与本机直连
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
        qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::NoProxy));
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        setUiLanguage("zh");
    }

    /**
     * window() - 从工具栏建立 UDP 和模拟串口桥接并检查字节日志和配置恢复
     */
    void window()
    {
        QTemporaryDir dir;
        QSettings cfg(dir.filePath("test.ini"), QSettings::IniFormat);
        BridgeTools dialog(nullptr, cfg);
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.showDialog();
        const auto shots = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        if (!shots.isEmpty()) {
            QVERIFY(QDir().mkpath(shots));
            QTest::qWait(150);
            QVERIFY(captureUiState(&dialog, QDir(shots).filePath("bridge-tool.png")));
        }
        auto *start = dialog.findChild<QPushButton *>("DialogPrimaryBtn");
        auto *stop = dialog.findChild<QPushButton *>("DialogDangerBtn");
        auto *output = dialog.findChild<QPlainTextEdit *>("BgLogText");
        auto *gw = dialog.findChild<QCheckBox *>("BgGwCheck");
        const auto toggles = dialog.findChildren<QPushButton *>("BgToggleBtn");
        QCOMPARE(toggles.size(), 2);
        QVERIFY(start && stop && output && gw);
        auto *ip = dialog.findChild<QComboBox *>("bridge/side_a_udp_local_ip");
        QVERIFY(ip);
        ip->addItem("stale");
        ip->setCurrentText("127.0.0.2");
        for (auto *scan : dialog.findChildren<QPushButton *>("BgScanBtn"))
            scan->click();
        QCOMPARE(ip->findText("stale"), -1);
        QCOMPARE(ip->currentText(), "127.0.0.2");
        QSignalSpy errors(&dialog, &BridgeTools::notice);
        start->click();
        QCOMPARE(errors.size(), 1);
        QVERIFY(!dialog.running());
        QUdpSocket socket;
        QVERIFY(socket.bind(QHostAddress::LocalHost, 0));
        const auto port = portNumber(false);
        QVERIFY(port);
        dialog.findChild<QComboBox *>("bridge/side_a_type")->setCurrentIndex(3);
        dialog.findChild<QComboBox *>("bridge/side_a_udp_local_ip")->setCurrentText("127.0.0.1");
        dialog.findChild<QLineEdit *>("bridge/side_a_udp_local_port")->setText(QString::number(port));
        dialog.findChild<QAbstractButton *>("bridge/side_a_udp_spec_remote")->setChecked(true);
        dialog.findChild<QLineEdit *>("bridge/side_a_udp_remote_port")->setText(QString::number(socket.localPort()));
        QCOMPARE(dialog.findChild<QComboBox *>("bridge/side_b_serial_port")->currentData().toString(), "loop://");
        dialog.findChild<QCheckBox *>("bg_log_enable")->setChecked(true);
        for (auto *button : toggles) {
            button->click();
            QTRY_COMPARE_WITH_TIMEOUT(button->text(), trKey("bg_close"), 8000);
        }
        QVERIFY(output->toPlainText().contains("Side A: " + trKey("bg_connected")));
        QVERIFY(output->toPlainText().contains("Side B: " + trKey("bg_connected")));
        start->click();
        QVERIFY(dialog.running());
        QVERIFY(!gw->isEnabled());
        dialog.showMinimized();
        QCoreApplication::processEvents();
        QVERIFY(dialog.running());
        QCOMPARE(socket.writeDatagram("ABC", QHostAddress::LocalHost, port), 3);
        QTRY_VERIFY_WITH_TIMEOUT(socket.hasPendingDatagrams(), 6000);
        QCOMPARE(socket.receiveDatagram().data(), "ABC");
        dialog.showDialog();
        QVERIFY(!dialog.isMinimized());
        QVERIFY(dialog.running());
        QVERIFY(output->toPlainText().contains("A→B: 41 42 43"));
        QVERIFY(output->toPlainText().contains("B→A: 41 42 43"));
        dialog.findChild<QCheckBox *>("bg_log_hex")->setChecked(false);
        socket.writeDatagram("S\n", QHostAddress::LocalHost, port);
        QTRY_VERIFY(output->toPlainText().contains("B→A: S\\n"));
        stop->click();
        QVERIFY(!dialog.running());
        start->click();
        QVERIFY(dialog.running());
        dialog.close();
        QVERIFY(!dialog.running());
        QCOMPARE(cfg.value("bridge/side_a_type").toInt(), 3);
        QCOMPARE(cfg.value("bridge/side_b_serial_port").toString(), "loop://");
        dialog.showDialog();
        for (auto *button : toggles)
            QCOMPARE(button->text(), trKey("bg_open"));
        QVERIFY(!dialog.running());
        dialog.stopAll();
    }

    /**
     * links() - 验证监听无目标、单侧失败回收、双向透传和 TCP 客户端断线
     */
    void links()
    {
        BridgeEngine bridge;
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const auto listenPort = portNumber(true);
        QVERIFY(listenPort);
        bridge.open(0, local("TCP Server", listenPort));
        bridge.open(1, local("TCP Server", listenPort));
        QTRY_VERIFY(bridge.side(0).opened && !bridge.side(1).link);
        bridge.open(1, local("TCP Client", 0, server.serverPort()));
        QTRY_VERIFY(bridge.side(1).opened && server.hasPendingConnections());
        auto *b = server.nextPendingConnection();
        QCOMPARE(bridge.start(), "bg_wait_target");
        QCOMPARE(bridge.waiting(), "A");
        QTcpSocket a;
        a.connectToHost(QHostAddress::LocalHost, listenPort);
        QTRY_VERIFY(bridge.waiting().isEmpty());
        QVERIFY(bridge.start().isEmpty());
        QSignalSpy forwarded(&bridge, &BridgeEngine::forwarded);
        a.write("PING");
        QTRY_COMPARE(b->bytesAvailable(), 4);
        QCOMPARE(b->readAll(), "PING");
        b->write("OK");
        QTRY_COMPARE(a.bytesAvailable(), 2);
        QCOMPARE(a.readAll(), "OK");
        QCOMPARE(forwarded.size(), 2);
        QCOMPARE(bridge.side(0).rx, 4);
        QCOMPARE(bridge.side(1).tx, 4);
        QCOMPARE(bridge.side(0).tx, 2);
        QTRY_VERIFY_WITH_TIMEOUT(bridge.side(1).rate > 0, 2500);
        QSignalSpy failures(&bridge, &BridgeEngine::error);
        a.disconnectFromHost();
        QTRY_COMPARE(bridge.waiting(), QString("A"));
        b->write("lost");
        QTRY_COMPARE(failures.size(), 1);
        QCOMPARE(failures.first().at(1).toString(), QString("net_no_target"));
        b->write("lost again");
        QTRY_COMPARE(bridge.side(1).rx, 16);
        QCOMPARE(failures.size(), 1);
        QCOMPARE(bridge.side(0).tx, 2);
        QVERIFY(bridge.running());
        a.connectToHost(QHostAddress::LocalHost, listenPort);
        QTRY_VERIFY(bridge.waiting().isEmpty());
        b->write("back");
        QTRY_COMPARE(a.bytesAvailable(), 4);
        QCOMPARE(a.readAll(), QByteArray("back"));
        b->disconnectFromHost();
        QTRY_VERIFY(!bridge.running());
        QVERIFY(bridge.side(0).opened);
        QVERIFY(!bridge.side(1).link);
        QCOMPARE(bridge.side(0).rate, 0);
        QCOMPARE(bridge.side(1).tx, 4);
    }

    /**
     * emptyDatagram() - UDP 空包建立回送地址，但不计为载荷或转发事件
     */
    void emptyDatagram()
    {
        QUdpSocket a, b;
        QVERIFY(a.bind(QHostAddress::LocalHost, 0));
        QVERIFY(b.bind(QHostAddress::LocalHost, 0));
        BridgeEngine bridge;
        const auto left = portNumber(false);
        bridge.open(0, local("UDP", left));
        const auto right = portNumber(false);
        bridge.open(1, local("UDP", right, b.localPort()));
        QCOMPARE(bridge.waiting(), "A");
        QCOMPARE(a.writeDatagram(QByteArray(), QHostAddress::LocalHost, left), 0);
        QTRY_VERIFY(bridge.waiting().isEmpty());
        QVERIFY(bridge.start().isEmpty());
        QSignalSpy sent(&bridge, &BridgeEngine::forwarded);
        QCOMPARE(a.writeDatagram(QByteArray(), QHostAddress::LocalHost, left), 0);
        QCOMPARE(b.writeDatagram("X", QHostAddress::LocalHost, right), 1);
        QTRY_VERIFY(a.hasPendingDatagrams());
        QCOMPARE(a.receiveDatagram().data(), "X");
        QCOMPARE(sent.count(), 1);
        QCOMPARE(bridge.side(0).rx, 0u);
        QVERIFY(!b.hasPendingDatagrams());
    }

    /**
     * ipv6Loopback() - 透传两端显式绑定 IPv6 回环并双向收发
     */
    void ipv6Loopback()
    {
        const QHostAddress loopback(QHostAddress::LocalHostIPv6);
        QTcpServer probe;
        QUdpSocket peer, reserve;
        if (!probe.listen(loopback, 0) || !peer.bind(loopback, 0))
            QSKIP("IPv6 loopback unavailable");
        QVERIFY(reserve.bind(loopback, 0));
        const auto tcp = probe.serverPort(), udp = reserve.localPort();
        probe.close();
        reserve.close();
        BridgeEngine bridge;
        auto server = local("TCP Server", tcp);
        auto datagram = local("UDP", udp);
        server["net_local_ip"] = "::1";
        datagram["net_local_ip"] = "::1";
        bridge.open(0, server);
        bridge.open(1, datagram);
        QVERIFY(bridge.side(0).opened);
        QVERIFY(bridge.side(1).opened);
        QTcpSocket client;
        client.connectToHost(loopback, tcp);
        QCOMPARE(peer.writeDatagram("hello", loopback, udp), 5);
        QTRY_VERIFY(bridge.waiting().isEmpty());
        QVERIFY(bridge.start().isEmpty());
        QCOMPARE(client.write("A"), 1);
        QTRY_VERIFY(peer.hasPendingDatagrams());
        QCOMPARE(peer.receiveDatagram().data(), "A");
        QCOMPARE(peer.writeDatagram("B", loopback, udp), 1);
        QTRY_COMPARE(client.bytesAvailable(), 1);
        QCOMPARE(client.readAll(), "B");
    }

    /**
     * slowBroadcast() - 广播时仅一个接收方成功不得计为完整桥接
     */
    void slowBroadcast()
    {
        BridgeEngine bridge;
        const auto port = portNumber(true);
        QUdpSocket source;
        QVERIFY(source.bind(QHostAddress::LocalHost, 0));
        QVERIFY(port);
        bridge.open(0, local("UDP", portNumber(false), source.localPort()));
        bridge.open(1, local("TCP Server", port));
        QTcpSocket slow, fast;
        slow.connectToHost(QHostAddress::LocalHost, port);
        QTRY_COMPARE(bridge.side(1).link->peers().size(), 1);
        fast.connectToHost(QHostAddress::LocalHost, port);
        QTRY_COMPARE(bridge.side(1).link->peers().size(), 2);
        QVERIFY(bridge.start().isEmpty());
        auto *server = bridge.side(1).link;
        QSignalSpy forwarded(&bridge, &BridgeEngine::forwarded);
        QSignalSpy errors(&bridge, &BridgeEngine::error);
        /* 同一事件循环内占满首个连接的写队列，第二个连接仍可接收。 */
        QVERIFY(server->send(QByteArray(4 * 1024 * 1024, 'x'), server->peers().first(), nullptr));
        emit bridge.side(0).link->received("A", {});
        emit bridge.side(0).link->received("B", {});
        QCOMPARE(bridge.side(1).tx, 0u);
        QCOMPARE(forwarded.count(), 0);
        QCOMPARE(errors.count(), 1);
        QCOMPARE(errors.first().at(1).toString(), QString("net_send_failed"));
        QVERIFY(server->send("C", {}, nullptr));
        QTRY_COMPARE(fast.bytesAvailable(), 3);
        QCOMPARE(fast.readAll(), QByteArray("ABC"));
    }

    /**
     * oversizedStream() - 只在桥接流转 UDP 路径拆包，并核对实际字节与统计
     */
    void oversizedStream()
    {
        QTcpServer source;
        QUdpSocket sink;
        QVERIFY(source.listen(QHostAddress::LocalHost));
        QVERIFY(sink.bind(QHostAddress::LocalHost, 0));
        sink.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 256 * 1024);
        BridgeEngine bridge;
        bridge.open(0, local("TCP Client", 0, source.serverPort()));
        bridge.open(1, local("UDP", portNumber(false), sink.localPort()));
        QTRY_VERIFY(bridge.side(0).opened);
        QVERIFY(bridge.start().isEmpty());
        QSignalSpy errors(&bridge, &BridgeEngine::error);
        QSignalSpy log(&bridge, &BridgeEngine::forwarded);
        QByteArray stream(65508, Qt::Uninitialized);
        for (qsizetype i = 0; i < stream.size(); ++i)
            stream[i] = char(i % 251);
        /* 独立测量本机回环实际允许的块长，普通 UDP 发送不得自行拆分。 */
        qsizetype block = 65507;
        while (!bridge.side(1).link->send(stream.left(block), {}, nullptr)) {
            QVERIFY(block > 1);
            block /= 2;
        }
        QTRY_VERIFY(sink.hasPendingDatagrams());
        QCOMPARE(sink.receiveDatagram().data(), stream.left(block));
        QVERIFY(!sink.hasPendingDatagrams());
        /* 不依赖 TCP readAll() 在不同操作系统上的切块时机。 */
        emit bridge.side(0).link->received(stream, {});
        QCOMPARE(bridge.side(1).tx, quint64(stream.size()));
        QCOMPARE(log.count(), 1);
        QCOMPARE(log.first()[1].toByteArray(), stream);
        QByteArray received;
        while (received.size() < stream.size()) {
            QTRY_VERIFY(sink.hasPendingDatagrams());
            const auto packet = sink.receiveDatagram().data();
            QCOMPARE(packet.size(), qMin(block, stream.size() - received.size()));
            received += packet;
        }
        QCOMPARE(received, stream);
        QVERIFY(!bridge.side(1).link->send(stream, {}, nullptr));
        QVERIFY(!sink.hasPendingDatagrams());
        QVERIFY(errors.isEmpty());
    }

    /**
     * gatewayUdpPeers() - 轮换十七个来源并重用第一个，响应始终回到原端口
     */
    void gatewayUdpPeers()
    {
        BridgeEngine bridge;
        QUdpSocket responder, clients[17];
        QVERIFY(responder.bind(QHostAddress::LocalHost, 0));
        for (auto &client : clients)
            QVERIFY(client.bind(QHostAddress::LocalHost, 0));
        const auto input = portNumber(false);
        bridge.open(0, local("UDP", input, clients[0].localPort()));
        const auto output = portNumber(false);
        bridge.open(1, local("UDP", output, responder.localPort()));
        QVERIFY(bridge.start(true, {}, 3000).isEmpty());
        QSignalSpy errors(&bridge, &BridgeEngine::error);
        const auto frame = checked("01060001000a");
        auto mbap = QByteArray::fromHex("00010000000601060001000a");
        for (int i = 0; i < 18; ++i) {
            auto &client = clients[i % 17];
            mbap[1] = char(i + 1);
            QCOMPARE(client.writeDatagram(mbap, QHostAddress::LocalHost, input), mbap.size());
            QTRY_VERIFY(responder.hasPendingDatagrams());
            QCOMPARE(responder.receiveDatagram().data(), frame);
            QCOMPARE(responder.writeDatagram(frame, QHostAddress::LocalHost, output), frame.size());
            QTRY_VERIFY(client.hasPendingDatagrams());
            QCOMPARE(client.receiveDatagram().data(), mbap);
        }
        QCOMPARE(bridge.side(1).tx, 18u * 8u);
        QCOMPARE(bridge.side(0).tx, 18u * 12u);
        QVERIFY(errors.isEmpty());
    }

    /**
     * gateway() - 隔离多客户端分片、排队、失效响应、映射、超时和断开
     */
    void gateway()
    {
        BridgeEngine bridge;
        QUdpSocket device;
        QVERIFY(device.bind(QHostAddress::LocalHost, 0));
        const auto server = portNumber(true), udp = portNumber(false);
        QVERIFY(server && udp);
        bridge.open(0, local("TCP Server", server));
        bridge.open(1, local("UDP", udp, device.localPort()));
        QTcpSocket first, second;
        first.connectToHost(QHostAddress::LocalHost, server);
        second.connectToHost(QHostAddress::LocalHost, server);
        QTRY_COMPARE(bridge.side(0).link->peers().size(), 2);
        QCOMPARE(bridge.start(true, "1=256"), "bg_gw_unit_map_bad");
        QVERIFY(bridge.start(true, "1:7, 2=8", 1500).isEmpty());
        const auto a = QByteArray::fromHex("123400000006010300000001");
        const auto b = QByteArray::fromHex("abab00000006020300000001");
        first.write(a.left(4));
        second.write(b);
        QTRY_VERIFY(device.hasPendingDatagrams());
        QCOMPARE(device.receiveDatagram().data(), checked("080300000001"));
        first.write(a.mid(4));
        const auto respond = [&device, udp](const QByteArray &bytes) {
            device.writeDatagram(bytes, QHostAddress::LocalHost, udp);
        };
        respond(QByteArray::fromHex("08030200ff0000"));
        respond(checked("0703020001"));
        respond(checked("0803020002"));
        QTRY_COMPARE(second.bytesAvailable(), 11);
        QCOMPARE(second.readAll(), QByteArray::fromHex("abab000000050203020002"));
        QCOMPARE(first.bytesAvailable(), 0);
        QTRY_VERIFY(device.hasPendingDatagrams());
        QCOMPARE(device.receiveDatagram().data(), checked("070300000001"));
        const auto exception = checked("078302");
        respond(exception.left(2));
        respond(exception.mid(2));
        QTRY_COMPARE(first.bytesAvailable(), 9);
        QCOMPARE(first.readAll(), QByteArray::fromHex("123400000003018302"));
        first.write(QByteArray::fromHex("1122000000060108000b0000"));
        QTRY_VERIFY(device.hasPendingDatagrams());
        QCOMPARE(device.receiveDatagram().data(), checked("0708000b0000"));
        respond(checked("0708000b1234"));
        QTRY_COMPARE(first.bytesAvailable(), 12);
        QCOMPARE(first.readAll(), QByteArray::fromHex("1122000000060108000b1234"));
        bridge.stop();
        QVERIFY(bridge.start(true, {}, 70).isEmpty());
        first.write(a + a);
        QTRY_VERIFY(device.hasPendingDatagrams());
        device.receiveDatagram();
        QTRY_COMPARE(first.bytesAvailable(), 9);
        QCOMPARE(first.readAll(), QByteArray::fromHex("12340000000301830b"));
        QVERIFY(!device.hasPendingDatagrams());
        respond(checked("0103020055"));
        QTRY_VERIFY(device.hasPendingDatagrams());
        device.receiveDatagram();
        bridge.stop();
        QVERIFY(bridge.start(true, {}, 1000).isEmpty());
        respond(checked("0103020056"));
        first.write(a + a);
        QTRY_VERIFY(device.hasPendingDatagrams());
        device.receiveDatagram();
        first.abort();
        QTRY_COMPARE(bridge.side(0).link->peers().size(), 1);
        respond(checked("0103020057"));
        second.write(b);
        QTRY_VERIFY(device.hasPendingDatagrams());
        QCOMPARE(device.receiveDatagram().data(), checked("020300000001"));
        QCOMPARE(second.bytesAvailable(), 0);
        bridge.close(1);
        QVERIFY(!bridge.running());
    }

    /**
     * serialGateway() - 经 pySerial 内存回环核对写寄存器响应和广播
     */
    void serialGateway()
    {
        BridgeEngine bridge;
        const auto listenPort = portNumber(true);
        QVERIFY(listenPort);
        bridge.open(0, local("TCP Server", listenPort));
        bridge.open(1, serial());
        QTcpSocket client;
        client.connectToHost(QHostAddress::LocalHost, listenPort);
        QTRY_VERIFY_WITH_TIMEOUT(bridge.waiting().isEmpty(), 8000);
        QVERIFY(bridge.start(true, "2=7", 2500).isEmpty());
        const auto write = QByteArray::fromHex("000100000006020600100011");
        client.write(write);
        QTRY_COMPARE(client.bytesAvailable(), write.size());
        QCOMPARE(client.readAll(), write);
        client.write(QByteArray::fromHex("000200000006000600100011"));
        QTRY_COMPARE(bridge.side(1).tx, 16);
        QTRY_COMPARE(bridge.side(1).rx, 16);
        QCOMPARE(client.bytesAvailable(), 0);
        bridge.close(0);
        QVERIFY(!bridge.running());
    }
};

QTEST_MAIN(BridgeToolsTest)
#include "bridge_tools_test.moc"
