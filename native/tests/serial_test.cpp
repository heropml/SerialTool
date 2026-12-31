/*
 * serial_test.cpp - 只用本地无效设备名、伪终端和 pySerial loop:// 验证串口。
 *
 * 不枚举或打开实际串口。COMMTOOL_BENCH=1 时额外测量模拟链路往返延迟。
 */
#include "transport/serial_link.h"
#include <QProcess>
#include <QtEndian>
#include <QtTest>
#include <algorithm>
#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#endif

namespace {
/**
 * loopFields() - 构造只会进入 pySerial 内存回环的配置
 *
 * Return: 新的 115200 8N1 串口快照。
 */
QVariantMap loopFields()
{
    return {{"net_proto", "Serial"}, {"ser_port", "loop://"}, {"ser_baud", "115200"}};
}

/**
 * openLoop() - 启动回环适配进程，等待成功或返回错误
 * @link: 测试拥有的串口
 *
 * Return: 成功为空串，否则为启动失败的原因。
 */
QString openLoop(SerialLink &link)
{
    qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
    QEventLoop loop;
    QString result = "No pySerial reply";
    QObject::connect(&link, &Link::connected, &loop, [&](const QString &port) {
        result = port == "loop://" ? QString() : "Unexpected serial endpoint";
        loop.quit();
    });
    QObject::connect(&link, &Link::failed, &loop, [&](const QString &reason) {
        result = reason;
        loop.quit();
    });
    QTimer::singleShot(6000, &loop, &QEventLoop::quit);
    link.start(loopFields());
    loop.exec();
    return result;
}
} /* namespace */

class SerialTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * init() - 每例从默认 Qt 串口实现开始，禁止沿用外部后端
     */
    void init()
    {
        qputenv("COMMTOOL_SERIAL_BACKEND", "qserialport");
    }

    /**
     * simulatedOnly() - 模拟模式禁止使用原生驱动或在适配器中指定其他端点
     */
    void simulatedOnly()
    {
        SerialLink link;
        QSignalSpy errors(&link, &Link::failed);
        qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
        link.start(loopFields());
        QTRY_COMPARE(errors.size(), 1);
        QCOMPARE(errors.last()[0].toString(), QString("err_no_port"));
        qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
        link.start({{"ser_port", "/dev/CommTool-invalid-*"}});
        QTRY_COMPARE(errors.size(), 2);
        QCOMPARE(errors.last()[0].toString(), QString("err_no_port"));
        const auto message = openLoop(link);
        qunsetenv("COMMTOOL_SIMULATE_SERIAL");
        QVERIFY2(message.isEmpty(), qPrintable(message));
    }

    /**
     * rejectedOpen() - 预检拒绝不应打开端口，驱动打开失败只报告一次
     */
    void rejectedOpen()
    {
        SerialLink link;
        QSignalSpy error(&link, &Link::failed);
        QSignalSpy opened(&link, &Link::connected);
        link.start({});
        QTRY_COMPARE(error.size(), 1);
        QCOMPARE(error.last()[0].toString(), QString("err_no_port"));
        const QString missing = "/dev/CommTool-invalid-*-" + QUuid::createUuid().toString();
        const QVariantMap fields{{"ser_port", missing}};
        auto wrong = fields;
        wrong.insert("ser_baud", "2147483648");
        link.start(wrong);
        QTRY_COMPARE(error.size(), 2);
        QCOMPARE(error.last()[0].toString(), QString("err_bad_baud"));
        wrong = fields;
        wrong.insert("ser_parity", "Invalid");
        link.start(wrong);
        QTRY_COMPARE(error.size(), 3);
        QCOMPARE(error.last()[0].toString(), QString("Invalid serial parameters"));
        link.start(fields);
        QTRY_COMPARE(error.size(), 4);
        QVERIFY(!error.last()[0].toString().isEmpty());
        QCOMPARE(opened.size(), 0);
        QString reason;
        QVERIFY(!link.send("x", {}, &reason));
        QVERIFY(!reason.isEmpty());
        link.stop();
        link.stop();
    }

    /**
     * loopback() - 检查二进制写入、分块合并、积压保护和停止后的旧事件
     */
    void loopback()
    {
        SerialLink link;
        QByteArray received;
        connect(&link, &Link::received, &link, [&](const QByteArray &data, const QString &peer) {
            QVERIFY(peer.isEmpty());
            QVERIFY(link.property("lastReadNs").toLongLong() > 0);
            received += data;
        });
        QCOMPARE(openLoop(link), QString());
        QByteArray payload;
        for (int n = 0; n < 256; ++n)
            payload.append(char(n));
        QString error;
        QVERIFY(!link.send(QByteArray(4 * 1024 * 1024 + 1, 'x'), {}, &error));
        QVERIFY(error.contains("4 MiB"));
        QVERIFY(link.send(payload, {}, &error));
        QVERIFY(error.isEmpty());
        QTRY_COMPARE(received, payload);
        QVERIFY(link.send("stale", {}, nullptr));
        link.stop();
        QCOMPARE(openLoop(link), QString());
        QVERIFY(link.send("new", {}, nullptr));
        QTRY_COMPARE(received, payload + "new");
        link.stop();
        QVERIFY(!link.send(payload, {}, nullptr));
    }

    /**
     * burst() - 混合排入长短帧，核对回环分块、发送顺序和重开隔离
     */
    void burst()
    {
        SerialLink link;
        QCOMPARE(openLoop(link), QString());
        QByteArray expected, reply;
        QSignalSpy errors(&link, &Link::failed);
        connect(&link, &Link::received, &link, [&](const QByteArray &data) { reply += data; });
        for (int i = 0; i < 128; ++i) {
            QByteArray block(i % 16 ? 113 : 16385, char(i));
            expected += block;
            QVERIFY(link.send(block, {}, nullptr));
            block.fill('x');
        }
        QTRY_COMPARE_WITH_TIMEOUT(reply, expected, 10000);
        QCOMPARE(errors.size(), 0);
        for (int i = 0; i < 100; ++i)
            QVERIFY(link.send("discard", {}, nullptr));
        link.stop();
        QCOMPARE(openLoop(link), QString());
        QVERIFY(link.send("next", {}, nullptr));
        QTRY_COMPARE(reply, expected + "next");
    }

    /**
     * liveSettings() - 仅提交串口格式，端口不可替换，无效改参保持原连接
     */
    void liveSettings()
    {
        SerialLink link;
        QCOMPARE(openLoop(link), QString());
        QSignalSpy configs(&link, &Link::configured);
        QSignalSpy warnings(&link, &Link::warning);
        QSignalSpy errors(&link, &Link::failed);
        QSignalSpy rx(&link, &Link::received);
        link.reconfigure({{"ser_port", "blocked"}, {"ser_baud", "230400"}, {"ser_parity", "Odd"},
                          {"ser_stopbits", "2"}, {"ser_databits", "7"}, {"ser_flow", "XON/XOFF"}});
        QTRY_COMPARE(configs.size(), 1);
        QVERIFY(configs.last()[1].toBool());
        const auto good = configs.last()[0].toMap();
        QCOMPARE(good["ser_port"].toString(), QString("loop://"));
        QCOMPARE(good["ser_baud"].toString(), QString("230400"));
        QCOMPARE(good["ser_parity"].toString(), QString("Odd"));
        QCOMPARE(good["ser_stopbits"].toString(), QString("2"));
        QCOMPARE(good["ser_databits"].toString(), QString("7"));
        QCOMPARE(good["ser_flow"].toString(), QString("XON/XOFF"));
        link.reconfigure({{"ser_baud", "0"}});
        QTRY_COMPARE(configs.size(), 2);
        QCOMPARE(configs.last()[0].toMap(), good);
        QVERIFY(!configs.last()[1].toBool());
        QCOMPARE(warnings.size(), 1);
        QCOMPARE(warnings.last()[0].toString(), QString("err_bad_baud"));
        QVERIFY(link.send("a", {}, nullptr));
        QTRY_COMPARE(rx.size(), 1);
        QCOMPARE(rx.first()[0].toByteArray(), QByteArray("a"));
        QCOMPARE(errors.size(), 0);
    }

    /**
     * rollback() - 模拟驱动修改一半后拒绝，确认恢复及二次失败的上抛路径
     */
    void rollback()
    {
        QFile helper(":/serial_helper.py");
        QVERIFY(helper.open(QIODevice::ReadOnly));
        const auto script = QString("__name__ = 'probe'\n") + QString::fromUtf8(helper.readAll()) + R"(
class Device:
    baudrate = 115200
    parity = "N"
    rtscts = False
    xonxoff = False
    broken = False
    def apply_settings(self, settings):
        self.baudrate = settings["baudrate"]
        if self.broken or settings["parity"] == "M":
            raise OSError("driver rejected change")
        self.parity = settings["parity"]
device = Device()
reports = []
def emit(op, **fields):
    reports.append((op, fields))
fields = dict(baudrate=9600, parity="M", rtscts=False, xonxoff=False)
reconfigure(device, fields)
assert device.baudrate == 115200 and device.parity == "N"
assert reports == [("configured", {"reason": "driver rejected change"})]
device.broken = True
try:
    reconfigure(device, fields)
except OSError:
    assert len(reports) == 1 and not changing.is_set()
else:
    raise AssertionError("Rollback error was suppressed")
)";
#ifdef Q_OS_WIN
        const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python");
#else
        const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python3");
#endif
        QProcess process;
        process.start(python, {"-P", "-B", "-X", "utf8", "-c", script});
        QVERIFY(process.waitForFinished(5000));
        QVERIFY2(process.exitCode() == 0, process.readAllStandardError().constData());
    }

    /**
     * lines() - 验证模拟调制解调器状态、复位恢复和硬件接管 RTS
     */
    void lines()
    {
        SerialLink link;
        QSignalSpy lines(&link, &Link::linesChanged);
        QSignalSpy configs(&link, &Link::configured);
        QSignalSpy errors(&link, &Link::failed);
        QCOMPARE(openLoop(link), QString());
        QTRY_VERIFY(!lines.isEmpty());
        const auto pins = [&] { return lines.last()[0].toMap(); };
        QCOMPARE(pins().size(), 4);
        QVERIFY(pins()["cts"].toBool());
        QVERIFY(pins()["dsr"].toBool());
        link.control("rts", false);
        link.control("dtr", false);
        link.control("lines", true);
        QTRY_VERIFY(!pins()["cts"].toBool() && !pins()["dsr"].toBool());
        link.control("dtr", true);
        link.control("reset", true);
        link.control("break", true);
        QTest::qWait(160);
        link.control("lines", true);
        QTRY_VERIFY(pins()["dsr"].toBool());
        link.reconfigure({{"ser_flow", "RTS/CTS"}});
        QTRY_COMPARE(configs.size(), 1);
        link.control("rts", true);
        link.control("lines", true);
        QTest::qWait(140);
        QVERIFY(!pins()["cts"].toBool());
        link.reconfigure({{"ser_flow", "None"}});
        QTRY_COMPARE(configs.size(), 2);
        link.control("lines", true);
        QTRY_VERIFY(pins()["cts"].toBool());
        QCOMPARE(errors.size(), 0);
    }

#ifdef Q_OS_UNIX
    /**
     * pseudoTerminal() - 通过新建的本机伪终端驱动 Qt 串口双向收发
     */
    void pseudoTerminal()
    {
        const int fd = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
        QVERIFY(fd >= 0);
        QFile master;
        QVERIFY(master.open(fd, QIODevice::ReadWrite | QIODevice::Unbuffered, QFileDevice::AutoCloseHandle));
        QVERIFY(grantpt(fd) == 0 && unlockpt(fd) == 0);
        const auto slave = QString::fromLocal8Bit(ptsname(fd));
        QVERIFY(!slave.isEmpty());
        SerialLink link;
        QSignalSpy connectSpy(&link, &Link::connected);
        QSignalSpy errors(&link, &Link::failed);
        QSignalSpy rx(&link, &Link::received);
        QSignalSpy configs(&link, &Link::configured);
        link.start({{"ser_port", slave}});
        QTRY_VERIFY(!connectSpy.isEmpty() || !errors.isEmpty());
        QVERIFY2(!connectSpy.isEmpty(), errors.isEmpty() ? "No reply" : qPrintable(errors.first()[0].toString()));
        QCOMPARE(master.write("from-pty"), qint64(8));
        QTRY_VERIFY(!rx.isEmpty());
        QCOMPARE(rx.first()[0].toByteArray(), QByteArray("from-pty"));
        QVERIFY(link.send("to-pty", {}, nullptr));
        QByteArray data;
        QTRY_VERIFY((data += master.read(32)).size() >= 6);
        QCOMPARE(data, QByteArray("to-pty"));
        link.reconfigure({{"ser_stopbits", "1.5"}});
        QTRY_COMPARE(configs.size(), 1);
        QCOMPARE(configs.last()[0].toMap().value("ser_stopbits").toString(), QString("1"));
        link.stop();
    }
#endif

    /**
     * speed() - 模拟串口单次在途往返计时，选用小包或带唯一序号的大包
     *
     * Context: 仅通过 pySerial 内存回环，吞吐时间含校验，不含预热和启动。
     */
    void speed()
    {
        if (qEnvironmentVariableIntValue("COMMTOOL_BENCH") != 1)
            return;
        const bool bulk = qEnvironmentVariableIntValue("COMMTOOL_BULK") == 1;
        const int size = bulk ? 1024 : 64;
        const int count = bulk ? 1024 : 100;
        QElapsedTimer total;
        SerialLink link;
        QCOMPARE(openLoop(link), QString());
        QList<qint64> samples;
        QByteArray reply;
        QEventLoop wait;
        QTimer timeout;
        timeout.setSingleShot(true);
        connect(&timeout, &QTimer::timeout, &wait, &QEventLoop::quit);
        connect(&link, &Link::received, &wait, [&](const QByteArray &data) {
            reply += data;
            if (reply.size() >= size)
                wait.quit();
        });
        for (int i = -5; i < count; ++i) {
            if (i == 0)
                total.start();
            QByteArray data(size, char((i + 5) & 255));
            if (bulk)
                qToBigEndian<quint32>(quint32(i + 5), data.data());
            reply.clear();
            timeout.start(2000);
            QElapsedTimer elapsed;
            elapsed.start();
            QVERIFY(link.send(data, {}, nullptr));
            wait.exec();
            const qint64 ns = elapsed.nsecsElapsed();
            timeout.stop();
            QCOMPARE(reply, data);
            if (i >= 0)
                samples.append(ns);
        }
        const auto elapsedNs = total.nsecsElapsed();
        std::sort(samples.begin(), samples.end());
        qInfo("pySerial loop:// %d bytes, %d RTT, p50 %.3f ms, p95 %.3f ms, total %lld ns",
              size, count, samples[count / 2 - 1] / 1e6, samples[(95 * count + 99) / 100 - 1] / 1e6,
              static_cast<long long>(elapsedNs));
    }
};

QTEST_GUILESS_MAIN(SerialTest)
#include "serial_test.moc"
