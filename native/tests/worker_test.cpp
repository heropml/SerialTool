/*
 * worker_test.cpp - 使用同一个测试程序的 --worker 子进程验证异步通道。
 * 子进程仅模拟协议，不依赖 Python 解释器、外部命令或真实设备。
 */

#include "workers/worker_channel.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTest>
#include <QtEndian>

#include <cstdio>
#include <limits>
#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#endif

namespace {

/**
 * receive() - 阻塞读取父进程的一帧并独立解析长度
 * @header: 成功时写入 JSON 控制头
 * @payload: 成功时写入原始负载
 *
 * Context: 仅在测试子进程使用。
 * Return: 收到合法帧返回 true，关闭管道或非法数据返回 false。
 */
bool receive(QJsonObject &header, QByteArray &payload)
{
    quint32 lengths[2];
    if (std::fread(lengths, 1, sizeof(lengths), stdin) != sizeof(lengths))
        return false;
    const auto size = qFromBigEndian(lengths[0]);
    const auto metadata = qFromBigEndian(lengths[1]);
    if (metadata > WorkerChannel::MaxHeader || size < metadata ||
        size - metadata > WorkerChannel::MaxPayload)
        return false;
    QByteArray body(size, Qt::Uninitialized);
    if (std::fread(body.data(), 1, size, stdin) != size)
        return false;
    header = QJsonDocument::fromJson(body.left(metadata)).object();
    payload = body.mid(metadata);
    return header.value("v").toInt() == WorkerChannel::Protocol;
}

/**
 * respond() - 通过二进制标准输出回复父进程
 * @header: 测试响应头
 * @payload: 原始负载
 * @split: 为真时故意拆开长度字段和正文，模拟部分读取
 *
 * Context: 仅在测试子进程使用。
 */
void respond(const QJsonObject &header, const QByteArray &payload, bool split)
{
    const auto json = QJsonDocument(header).toJson(QJsonDocument::Compact);
    const QByteArray body = json + payload;
    const quint32 lengths[] = {qToBigEndian(quint32(body.size())),
                               qToBigEndian(quint32(json.size()))};
    const QByteArray prefix(reinterpret_cast<const char *>(lengths), sizeof(lengths));
    if (split) {
        std::fwrite(prefix.constData(), 1, 3, stdout);
        std::fflush(stdout);
        QThread::msleep(20);
        std::fwrite(prefix.constData() + 3, 1, 5, stdout);
        std::fflush(stdout);
        QThread::msleep(20);
    } else {
        std::fwrite(prefix.constData(), 1, 8, stdout);
    }
    std::fwrite(body.constData(), 1, body.size(), stdout);
    std::fflush(stdout);
}

/**
 * worker() - 模拟正常收发、非法握手和在途故障
 * @mode: 握手期故障类型或 normal
 *
 * Context: 仅在测试子进程使用，可阻塞等待协议和模拟超时。
 * Return: 管道正常关闭时返回 0，测试故障或请求无效时返回非零值。
 */
int worker(const QString &mode)
{
#ifdef Q_OS_WIN
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    QJsonObject header;
    QByteArray payload;
    if (!receive(header, payload) || header.value("op").toString() != "hello" || !payload.isEmpty())
        return 1;
    if (mode == "silent")
        QThread::sleep(10);
    if (mode == "large") {
        const quint32 lengths[] = {qToBigEndian(quint32(0xffffffff)), qToBigEndian(quint32(4))};
        std::fwrite(lengths, 1, 8, stdout);
        std::fflush(stdout);
    } else {
        std::fputs("diagnostics only\n", stderr);
        respond({{"v", mode == "version" ? 2 : WorkerChannel::Protocol}, {"op", "ready"}},
                {}, mode == "fragment");
    }
    while (receive(header, payload)) {
        const QString op = header.value("op").toString();
        if (op == "exit")
            return 2;
        if (op == "block")
            QThread::sleep(10);
        if (op == "stale")
            header["generation"] = "0";
        if (op == "wrongSession")
            header["session"] = "foreign";
        if (op == "wrongId")
            header["id"] = "-1";
        if (op == "fail")
            header["error"] = "rejected";
        if (header.value("timeout_ms").toInt() <= 0)
            return 3;
        respond(header, payload, op == "echo");
    }
    return 0;
}

} /* namespace */

class WorkerTest final : public QObject {
    Q_OBJECT

private slots:
    /**
     * roundTrip() - 验证拆包、并发背压、二进制往返、进程错误与正常退出
     */
    void roundTrip()
    {
        WorkerChannel channel;
        QSignalSpy ready(&channel, &WorkerChannel::ready);
        QSignalSpy completed(&channel, &WorkerChannel::completed);
        QSignalSpy stopped(&channel, &WorkerChannel::stopped);
        const auto app = QCoreApplication::applicationFilePath();
        QVERIFY(!channel.start("relative.exe", {}));
        QVERIFY(!channel.start(app, {}, 0));
        QVERIFY(channel.start(app, {"--worker", "fragment"}));
        QVERIFY(!channel.start(app, {}));
        QVERIFY(!channel.request("a", 1, "echo", {}));
        QTRY_COMPARE(ready.count(), 1);
        const auto generation = std::numeric_limits<quint64>::max();
        const QByteArray sample = QByteArray::fromHex("000a0d1a8081ff");
        QVERIFY(!channel.request("a", 1, "ready", sample));
        QVERIFY(!channel.request(QString(WorkerChannel::MaxHeader, 'a'), 1, "echo", sample));
        QVERIFY(!channel.request("a", 1, "echo", QByteArray(WorkerChannel::MaxPayload + 1, 'x')));
        const auto id = channel.request("会话 A", generation, "echo", sample);
        QVERIFY(id);
        QVERIFY(!channel.request("b", 2, "echo", {}));
        QTRY_COMPARE(completed.count(), 1);
        QCOMPARE(completed[0][0].toULongLong(), id);
        QCOMPARE(completed[0][1].toByteArray(), sample);
        QVERIFY(completed[0][2].toString().isEmpty());
        QVERIFY(channel.request("b", 2, "fail", {}));
        QTRY_COMPARE(completed.count(), 2);
        QCOMPARE(completed[1][2].toString(), QString("rejected"));
        const QByteArray maximum(WorkerChannel::MaxPayload, 'x');
        QVERIFY(channel.request("c", 3, "echo", maximum));
        QTRY_COMPARE(completed.count(), 3);
        QCOMPARE(completed[2][1].toByteArray(), maximum);
        channel.stop();
        channel.stop();
        QTRY_COMPARE(stopped.count(), 1);
        QVERIFY(stopped[0][0].toString().isEmpty());
    }

    /**
     * startup() - 验证启动失败、协议版本、非法长度、握手超时及再次启动
     */
    void startup()
    {
        WorkerChannel channel;
        QSignalSpy ready(&channel, &WorkerChannel::ready);
        QSignalSpy stopped(&channel, &WorkerChannel::stopped);
        const auto app = QCoreApplication::applicationFilePath();
        QVERIFY(channel.start(app + ".missing", {}));
        QTRY_COMPARE(stopped.count(), 1);
        QCOMPARE(stopped.takeFirst()[0].toString(), QString("start"));
        for (const QString mode : {"version", "large", "silent"}) {
            QVERIFY(channel.start(app, {"--worker", mode}, mode == "silent" ? 100 : 3000));
            QTRY_COMPARE(stopped.count(), 1);
            QCOMPARE(stopped.takeFirst()[0].toString(), mode == "silent" ? QString("timeout") : QString("protocol"));
            QVERIFY(ready.isEmpty());
        }
        QVERIFY(channel.start(app, {"--worker", "silent"}));
        channel.cancel();
        QTRY_COMPARE(stopped.count(), 1);
        QCOMPARE(stopped.takeFirst()[0].toString(), QString("cancelled"));
        QVERIFY(channel.start(app, {"--worker", "normal"}));
        QTRY_COMPARE(ready.count(), 1);
        channel.stop();
        QTRY_COMPARE(stopped.count(), 1);
    }

    /**
     * interrupted_data() - 列出在途请求失败原因与预期通道终态
     */
    void interrupted_data()
    {
        QTest::addColumn<QString>("action");
        QTest::addColumn<QString>("reason");
        QTest::newRow("disconnect") << QString("exit") << QString("exited");
        QTest::newRow("late reply") << QString("stale") << QString("protocol");
        QTest::newRow("foreign session") << QString("wrongSession") << QString("protocol");
        QTest::newRow("foreign id") << QString("wrongId") << QString("protocol");
        QTest::newRow("request timeout") << QString("block") << QString("timeout");
        QTest::newRow("cancel") << QString("block") << QString("cancelled");
    }

    /**
     * interrupted() - 验证取消、失联或错误归属均只通知一次
     */
    void interrupted()
    {
        QFETCH(QString, action);
        QFETCH(QString, reason);
        WorkerChannel channel;
        QSignalSpy ready(&channel, &WorkerChannel::ready);
        QSignalSpy completed(&channel, &WorkerChannel::completed);
        QSignalSpy stopped(&channel, &WorkerChannel::stopped);
        QVERIFY(channel.start(QCoreApplication::applicationFilePath(), {"--worker", "normal"}));
        QTRY_COMPARE(ready.count(), 1);
        const auto id = channel.request("a", 9, action, "test", reason == "timeout" ? 100 : 3000);
        QVERIFY(id);
        if (reason == "cancelled") {
            channel.cancel();
            channel.cancel();
        }
        QTRY_COMPARE(stopped.count(), 1);
        QCOMPARE(completed.count(), 1);
        QCOMPARE(completed[0][0].toULongLong(), id);
        QVERIFY(completed[0][1].toByteArray().isEmpty());
        QCOMPARE(completed[0][2].toString(), reason);
        QCOMPARE(stopped[0][0].toString(), reason);
    }
};

/**
 * main() - 分派测试驱动或独立工作进程
 * @argc: 命令行项数
 * @argv: 由运行库提供的命令行参数
 *
 * Return: Qt Test 或模拟工作进程的退出码。
 */
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc == 3 && app.arguments().at(1) == "--worker")
        return worker(app.arguments().at(2));
    WorkerTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "worker_test.moc"
