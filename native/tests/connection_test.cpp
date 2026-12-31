/*
 * connection_test.cpp - 在会话层验证后台路由、断线重试、参数恢复与串口时间分包。
 *
 * 所有端点都由测试工厂提供，不枚举或打开设备，不创建网络连接。
 */
#include "session/session_store.h"
#include "transport/link.h"
#include <QtTest>
#include <memory>

namespace {
class FakeLink final : public Link {
public:
    using Link::Link;

    /**
     * start() - 捕获会话交给本代驱动的配置
     * @fields: 打开时的字段快照
     */
    void start(const QVariantMap &fields) override
    {
        initial = fields;
        if (automatic)
            emit connected(fields.value("ser_port", fields.value("net_remote_ip")).toString());
    }

    /**
     * stop() - 记录关闭并同步报告一个清理期间产生的旧错误
     */
    void stop() override
    {
        ++stops;
        emit failed("obsolete error");
    }

    /**
     * send() - 记录已接受的发送目标和完整字节
     * @data: 发送数据
     * @target: 指定目标或空串
     * @error: 拒绝发送时的原因，允许为空
     *
     * Return: 设置积压时为 false，否则接受。
     */
    bool send(const QByteArray &data, const QString &target, QString *error) override
    {
        if (busy) {
            emit warning("net_send_failed");
            if (error)
                *error = "queue full";
            return false;
        }
        sent = data;
        destination = target;
        return true;
    }

    /**
     * reconfigure() - 捕获候选配置，由用例决定何时确认或回滚
     * @fields: 驱动待处理的参数
     */
    void reconfigure(const QVariantMap &fields) override
    {
        requested = fields;
    }

    /**
     * control() - 捕获当前会话的控制线请求
     * @action: 控制线名
     * @on: 目标电平
     */
    void control(const QString &action, bool on) override
    {
        outputs[action] = on;
    }

    bool automatic = true;
    bool busy = false;
    int stops = 0;
    QVariantMap initial, requested, outputs;
    QByteArray sent;
    QString destination;
};

class Fixture {
public:
    bool autoOpen = true;
    QStringList protocols;
    SessionStore store{nullptr, [this](QObject *parent, const QString &protocol) {
        protocols.append(protocol);
        auto *link = new FakeLink(parent);
        link->automatic = autoOpen;
        return link;
    }};

    /**
     * open() - 给活动会话安装模拟端点
     * @protocol: 连接类型
     * @fields: 仅用于本次尝试的连接设置
     *
     * Return: 打开后仍存在的端点指针，冲突时为空。事件循环可能回收已关闭端点。
     */
    FakeLink *open(const QString &protocol, const QVariantMap &fields)
    {
        store.current().protocol = protocol;
        store.current().fields = fields;
        store.openLink();
        return static_cast<FakeLink *>(store.current().link);
    }
};
} /* namespace */

class ConnectionTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * serialTiming() - 重放旧版 20 ms 分包边界前后各 1 µs 的三组事件
     */
    void serialTiming()
    {
        QFile file(QFINDTESTDATA("reference-v2.0.0.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto cases = QJsonDocument::fromJson(file.readAll()).object().value("serial_timing").toArray();
        QCOMPARE(cases.size(), 3);
        for (const auto &entry : cases) {
            const auto scenario = entry.toObject();
            Fixture f;
            auto *serial = f.open("Serial", {{"ser_port", "mock-A"}});
            QVERIFY(serial);
            auto &s = f.store.current();
            s.display["packet_split"] = true;
            s.display["packet_timeout"] = scenario.value("threshold_us").toInt() / 1000;
            const auto events = scenario.value("inputs").toArray();
            for (const auto &event : events) {
                const auto pair = event.toArray();
                const auto ns = pair[0].toInteger() * 1000;
                serial->setProperty("lastReadNs", ns);
                emit serial->received(QByteArray::fromHex(pair[1].toString().toLatin1()), {});
            }
            QCOMPARE(s.rxPackets, quint64(scenario.value("rx_packets").toInt()));
            QCOMPARE(s.rxBytes, quint64(scenario.value("rx_bytes").toInt()));
            QCOMPARE(s.gapGroups, quint64(scenario.value("gap_groups").toInt()));
            QList<QByteArray> groups;
            for (const auto &frame : std::as_const(s.frames)) {
                if (groups.isEmpty() || frame.boundary)
                    groups.append(QByteArray());
                groups.last().append(frame.data);
            }
            const auto expected = scenario.value("reply_frames").toArray();
            QCOMPARE(groups.size(), expected.size());
            for (int i = 0; i < groups.size(); ++i)
                QCOMPARE(groups[i].toHex(), expected[i].toString().toLatin1());
            QCOMPARE(QString::fromUtf8(groups.join('\n')), scenario.value("text").toString());
            f.store.resetCounters();
            QCOMPARE(s.lastReadNs, -1);
            QCOMPARE(s.gapGroups, quint64(0));
            for (const auto key : {"terminal_on", "hexdump_on", "numview_on"}) {
                s.display[key] = true;
                emit serial->received("raw", {});
                QCOMPARE(s.gapGroups, 0u);
                s.display[key] = false;
            }
            emit serial->received("a", {});
            QCOMPARE(s.gapGroups, 1u);
            s.display["packet_timeout"] = 123;
            emit serial->received("b", {});
            QCOMPARE(s.gapGroups, 2u);
        }
    }

    /**
     * serialReinsert() - 短暂漏扫不掉线，连续三轮缺失才掉线，原串口重新出现立即重连
     */
    void serialReinsert()
    {
        Fixture f;
        auto &store = f.store;
        auto *port = f.open("Serial", {{"ser_port", "mock-A"}, {"ser_baud", "115200"}});
        QVERIFY(port);
        const auto original = port->initial;
        const auto generation = store.current().generation;
        store.scanPorts({});
        store.scanPorts({});
        QVERIFY(store.current().open);
        store.scanPorts({"mock-A"});
        QCOMPARE(store.current().missing, 0);
        store.scanPorts({});
        store.scanPorts({});
        QCOMPARE(store.current().missing, 2);
        QSignalSpy errors(&store, &SessionStore::linkError);
        store.scanPorts({});
        QCOMPARE(port->stops, 1);
        QCOMPARE(errors.count(), 1);
        QCOMPARE(errors.last()[1].toString(), QString("serial_removed"));
        QCOMPARE(store.current().retryMs, 500);
        QCOMPARE(store.current().state(), QString("retrying"));
        QCOMPARE(store.add(), 1);
        auto *other = f.open("Serial", {{"ser_port", "mock-B"}, {"ser_baud", "9600"}});
        QVERIFY(other);
        store.scanPorts({"mock-B"});
        QCOMPARE(f.protocols.size(), 2);
        store.scanPorts({"mock-A", "mock-B"});
        QVERIFY(store.at(0).open);
        QCOMPARE(store.at(0).attempts, 0);
        QVERIFY(store.at(0).generation != generation);
        auto *again = static_cast<FakeLink *>(store.at(0).link);
        QVERIFY(again);
        QCOMPARE(again->initial, original);
        QCOMPARE(store.current().link, other);
        QTest::qWait(550);
        QCOMPARE(f.protocols.size(), 3);
        QCOMPARE(store.at(0).link, again);
    }

    /**
     * serialAbsent() - 重试时仍缺失不调用驱动，主动关闭后重新插入不启动连接
     */
    void serialAbsent()
    {
        Fixture f;
        auto &store = f.store;
        QVERIFY(f.open("Serial", {{"ser_port", "mock-A"}}));
        for (int i = 0; i < 3; ++i)
            store.scanPorts({});
        QTRY_COMPARE_WITH_TIMEOUT(store.current().attempts, 1, 2000);
        QCOMPARE(store.current().retryMs, 1000);
        QCOMPARE(f.protocols.size(), 1);
        store.closeLink();
        store.scanPorts({"mock-A"});
        QCOMPARE(store.current().state(), QString("closed"));
        QCOMPARE(f.protocols.size(), 1);
    }

    /**
     * serialRollback() - 新端口不可热换，改参回退不得覆盖稍后修改的控制线与重连项
     */
    void serialRollback()
    {
        Fixture f;
        auto &store = f.store;
        auto *port = f.open("Serial", {{"ser_port", "mock-A"}, {"ser_baud", "115200"},
                                      {"serial_rts", true}, {"auto_reconnect", true}});
        QVERIFY(port);
        QSignalSpy changed(&store, &SessionStore::linkUpdated);
        QSignalSpy errors(&store, &SessionStore::linkError);
        QSignalSpy applied(&store, &SessionStore::serialConfigured);
        store.reconfigure({{"ser_port", "mock-B"}, {"ser_baud", "9600"}});
        QCOMPARE(port->requested.value("ser_port").toString(), QString("mock-A"));
        QCOMPARE(port->requested.value("ser_baud").toString(), QString("9600"));
        QCOMPARE(store.current().fields.value("ser_baud").toString(), QString("115200"));
        store.serialControl("rts", false);
        QCOMPARE(port->outputs.value("rts").toBool(), false);
        store.current().fields["auto_reconnect"] = false;
        emit port->warning("driver rejected change");
        emit port->configured(port->initial, false);
        QCOMPARE(changed.last()[1].toBool(), true);
        QCOMPARE(errors.size(), 1);
        QCOMPARE(applied.size(), 0);
        QVERIFY(store.current().open);
        QCOMPARE(store.current().fields.value("ser_baud").toString(), QString("115200"));
        QCOMPARE(store.current().fields.value("serial_rts").toBool(), false);
        QCOMPARE(store.current().fields.value("auto_reconnect").toBool(), false);
        store.reconfigure({{"ser_baud", "230400"}});
        emit port->configured(port->requested, true);
        QCOMPARE(applied.size(), 1);
        QCOMPARE(store.current().fields.value("ser_baud").toString(), QString("230400"));
        emit port->linesChanged({{"cts", true}});
        QVERIFY(store.current().lines.value("cts").toBool());
        emit port->failed("rollback failed");
        QCOMPARE(store.current().state(), QString("closed"));
        QVERIFY(store.current().lines.isEmpty());
    }

    /**
     * netRetry() - TCP 连接在后台意外断开，按原目标重试并在成功后清零退避
     */
    void netRetry()
    {
        Fixture f;
        auto &store = f.store;
        auto *tcp = f.open("TCP Client", {{"net_remote_ip", "192.0.2.1"}, {"net_remote_port", 8001}});
        QVERIFY(tcp);
        const auto original = tcp->initial;
        emit tcp->failed("peer closed");
        QCOMPARE(store.current().retryMs, 1000);
        QCOMPARE(store.add(), 1);
        auto *udp = f.open("UDP", {{"net_local_port", 8002}});
        QVERIFY(udp);
        f.autoOpen = false;
        QTRY_COMPARE_WITH_TIMEOUT(f.protocols.size(), 3, 3000);
        QCOMPARE(f.protocols.last(), QString("TCP Client"));
        auto *retry = static_cast<FakeLink *>(store.at(0).link);
        QVERIFY(retry);
        QCOMPARE(retry->initial, original);
        QCOMPARE(store.at(0).state(), QString("opening"));
        emit retry->failed("err_conn_timeout");
        QCOMPARE(store.at(0).connTimeouts, 1u);
        QCOMPARE(store.at(0).rxErrors, 2u);
        QCOMPARE(store.current().connTimeouts, 0u);
        QCOMPARE(store.at(0).retryMs, 2000);
        QCOMPARE(store.current().link, udp);
        f.autoOpen = true;
        QTRY_VERIFY_WITH_TIMEOUT(store.at(0).open, 4000);
        QCOMPARE(store.at(0).attempts, 0);
        QCOMPARE(store.at(0).retryMs, 0);
        QCOMPARE(store.currentIndex(), 1);
        QCOMPARE(store.current().link, udp);
    }

    /**
     * connectionFailures() - 首开失败与重试均计入 RX 错误，串口重试避免重复提示
     */
    void connectionFailures()
    {
        Fixture f;
        auto &store = f.store;
        f.autoOpen = false;
        QSignalSpy errors(&store, &SessionStore::linkError);
        auto *initial = f.open("Serial", {{"ser_port", "mock-A"}});
        QVERIFY(initial);
        emit initial->failed("first open failed");
        QCOMPARE(errors.count(), 1);
        const auto initialErrors = store.current().rxErrors;
        store.openLink();
        emit store.current().link->connected("mock-A");
        emit store.current().link->failed("disconnected");
        QCOMPARE(errors.count(), 2);
        QTRY_VERIFY_WITH_TIMEOUT(store.current().link && store.current().attempts == 1, 3000);
        emit store.current().link->failed("retry failed");
        QVERIFY(store.current().retryMs > 0);
        QCOMPARE(errors.count(), 2);
        QCOMPARE(initialErrors, 1u);
        QCOMPARE(store.current().rxErrors, 3u);
    }

    /**
     * cancelAndInitialFailure() - 手动首次失败和用户取消均不得留下后台连接
     */
    void cancelAndInitialFailure()
    {
        Fixture f;
        auto &store = f.store;
        f.autoOpen = false;
        auto *first = f.open("TCP Client", {{"net_remote_ip", "192.0.2.2"}});
        QVERIFY(first);
        QCOMPARE(store.current().state(), QString("opening"));
        emit first->failed("first open failed");
        QCOMPARE(store.current().state(), QString("closed"));
        f.autoOpen = true;
        store.openLink();
        emit store.current().link->failed("connection lost");
        QCOMPARE(store.current().state(), QString("retrying"));
        store.closeLink();
        QCOMPARE(store.current().state(), QString("closed"));
        QTest::qWait(1100);
        QCOMPARE(f.protocols.size(), 2);
        QVERIFY(!store.current().link);
    }

    /**
     * staleSignals() - 已排队的旧连接收发和错误不能影响同标签的新一代连接
     */
    void staleSignals()
    {
        Fixture f;
        auto &store = f.store;
        auto *old = f.open("TCP Server", {{"net_local_port", 9000}});
        QVERIFY(old);
        const auto first = store.current().generation;
        QSignalSpy errors(&store, &SessionStore::linkError);
        std::unique_ptr<QThread> sender(QThread::create([old] {
            emit old->received("stale", "old-peer");
            emit old->peersChanged({"old-peer"});
            emit old->failed("stale failure");
        }));
        sender->start();
        QVERIFY(sender->wait(2000));
        store.closeLink();
        store.openLink();
        const auto generation = store.current().generation;
        QVERIFY(generation != first);
        QCoreApplication::sendPostedEvents(&store, QEvent::MetaCall);
        QCOMPARE(store.current().generation, generation);
        QVERIFY(store.current().open);
        QVERIFY(store.current().peers.isEmpty());
        QCOMPARE(store.current().rxBytes, quint64(0));
        QCOMPARE(errors.count(), 0);
    }

    /**
     * routes() - 后台 UDP 来源、TCP 定向和广播在删除中间标签后仍归属原连接
     */
    void routes()
    {
        Fixture f;
        auto &store = f.store;
        auto *udp = f.open("UDP", {{"net_local_port", 9000}});
        QVERIFY(udp);
        QCOMPARE(store.add(), 1);
        auto *tcp = f.open("TCP Server", {{"net_local_port", 9001}});
        QVERIFY(tcp);
        emit udp->received("U", "peer-A");
        QCOMPARE(store.at(0).peers, QStringList{"peer-A"});
        QCOMPARE(store.at(0).frames.last().peer, QString("peer-A"));
        QCOMPARE(store.current().rxBytes, quint64(0));
        emit tcp->peersChanged({"A", "B"});
        store.current().target = "B";
        QVERIFY(store.sendText("private").isEmpty());
        QCOMPARE(tcp->destination, QString("B"));
        QVERIFY(store.sendBytes("reply", "A").isEmpty());
        QCOMPARE(tcp->destination, QString("A"));
        QCOMPARE(store.current().target, QString("B"));
        emit tcp->peersChanged({"A"});
        QVERIFY(store.current().target.isEmpty());
        QVERIFY(store.sendText("broadcast").isEmpty());
        QVERIFY(tcp->destination.isEmpty());
        tcp->busy = true;
        QCOMPARE(store.sendText("overflow"), QString("queue full"));
        QCOMPARE(store.current().txErrors, 1u);
        QCOMPARE(store.current().txPackets, quint64(3));
        QCOMPARE(store.add(), 2);
        auto *serial = f.open("Serial", {{"ser_port", "mock-A"}});
        QVERIFY(serial);
        QVERIFY(store.remove(1));
        QCOMPARE(tcp->stops, 1);
        emit serial->received("S", {});
        emit udp->received("UU", "peer-B");
        QCOMPARE(store.at(0).peers, QStringList{"peer-B"});
        QCOMPARE(store.at(0).rxBytes, quint64(3));
        QCOMPARE(store.at(1).rxBytes, quint64(1));
        QCOMPARE(store.current().link, serial);
    }

    /**
     * retryConflict() - 退避时端口被另一标签接管，停止后续重连
     */
    void retryConflict()
    {
        Fixture f;
        const QVariantMap fields{{"net_local_port", 9876}, {"net_local_ip", "127.0.0.1"}};
        auto *udp = f.open("UDP", fields);
        QVERIFY(udp);
        emit udp->failed("net_peer_closed");
        QVERIFY(f.store.at(0).retryMs > 0);
        f.store.add();
        QVERIFY(f.open("UDP", fields));
        QSignalSpy errors(&f.store, &SessionStore::linkError);
        QTRY_COMPARE_WITH_TIMEOUT(errors.size(), 1, 4000);
        QCOMPARE(errors.first().at(1).toString(), QString("session_conflict"));
        QVERIFY(!f.store.at(0).retryMs);
        QVERIFY(!f.store.at(0).generation);
        QVERIFY(f.store.at(1).open);
        f.store.add();
        QVERIFY(f.open("BLE", {{"ble_address", "AA:BB:CC:DD:EE:FF"}}));
        f.store.add();
        QVERIFY(!f.open("BLE", {{"ble_address", "aa-bb-cc-dd-ee-ff"}}));
    }

    /**
     * conflicts() - 拒绝同名串口和通配地址端口冲突，不中断原会话
     */
    void conflicts()
    {
        Fixture f;
        auto &store = f.store;
        auto *serial = f.open("Serial", {{"ser_port", "mock-A"}});
        QVERIFY(serial);
        store.add();
        QSignalSpy errors(&store, &SessionStore::linkError);
        QVERIFY(!f.open("Serial", {{"ser_port", "MOCK-A"}}));
        QCOMPARE(errors.size(), 1);
        QCOMPARE(errors.last()[1].toString(), QString("session_conflict"));
        QVERIFY(store.at(0).open);
        auto *udp = f.open("UDP", {{"net_local_ip", "0.0.0.0"}, {"net_local_port", 8000}});
        QVERIFY(udp);
        store.add();
        QVERIFY(!f.open("TCP Server", {{"net_local_ip", "127.0.0.1"}, {"net_local_port", 8000}}));
        QCOMPARE(errors.size(), 2);
        QCOMPARE(f.protocols.size(), 2);
        QVERIFY(store.at(1).open);
        QVERIFY(f.open("RTT", {{"rtt_probe", "000123"}}));
        store.add();
        QVERIFY(!f.open("RTT", {{"rtt_probe", "123"}}));
        QCOMPARE(errors.last()[1].toString(), QString("session_conflict"));
        f.autoOpen = false;
        auto *bad = f.open("UDP", {{"net_local_port", 0}});
        QVERIFY(bad);
        emit bad->failed("err_bad_port");
        QCOMPARE(store.current().rxErrors, 0u);
        for (const auto reason : {"err_bad_baud", "rtt_err_bad_speed", "rtt_err_bad_channel", "rtt_err_no_device"}) {
            auto *invalid = f.open(QString(reason).startsWith("rtt") ? "RTT" : "Serial", {});
            QVERIFY(invalid);
            emit invalid->failed(reason);
            QCOMPARE(store.current().rxErrors, 0u);
        }
    }
};

QTEST_GUILESS_MAIN(ConnectionTest)
#include "connection_test.moc"
