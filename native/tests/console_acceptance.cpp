/*
 * console_acceptance.cpp - 手动验证已授权的 Linux 串口控制台。
 *
 * 仅在已确认空闲的 shell 上运行，不登录，打开时指定 DTR 和 RTS 为关闭，不输出终端内容。
 */
#include "transport/serial_link.h"
#include <QtTest>

class ConsoleAcceptance final : public QObject {
    Q_OBJECT
private slots:
    /**
     * linuxConsole() - 反复打开指定端口并按提示符核对只读命令的独立回显
     *
     * Context: 操作者已确认目标为 115200 8N1 的空闲 Linux shell。
     */
    void linuxConsole()
    {
        const auto port = qEnvironmentVariable("COMMTOOL_LINUX_CONSOLE");
        if (port.isEmpty() || qEnvironmentVariableIntValue("COMMTOOL_LIVE_ACCEPTANCE") != 1)
            QSKIP("Explicit Linux console selection required");
        qputenv("COMMTOOL_SERIAL_BACKEND", "qserialport");
        for (int cycle = 0; cycle < 3; ++cycle) {
            QByteArray data;
            SerialLink link;
            QSignalSpy up(&link, &Link::connected);
            QSignalSpy errors(&link, &Link::failed);
            connect(&link, &Link::received, this, [&](const QByteArray &packet) {
                data += packet;
            });
            link.start({{"net_proto","Serial"},{"ser_port",port},{"ser_baud","115200"},
                        {"serial_dtr",false},{"serial_rts",false}});
            QTRY_VERIFY_WITH_TIMEOUT(up.size() || errors.size(), 5000);
            if (errors.size())
                QFAIL(qPrintable(errors.first().first().toString()));
            QCOMPARE(up.first().first().toString(), port);
            QString reason;
            QTest::qWait(300);
            QVERIFY(data.isEmpty());
            QVERIFY(link.send("\r", {}, &reason));
            QTRY_VERIFY_WITH_TIMEOUT(data.endsWith("# ") || data.endsWith("$ "), 3000);
            const auto prompt = data.mid(data.lastIndexOf('\n') + 1);
            QVERIFY(prompt.contains('@') && prompt.contains(':'));
            const auto marker = QByteArray::number(cycle);
            data.clear();
            QVERIFY(link.send("uname -s && printf 'CT_OK_%s\\n' " + marker + "\r", {}, &reason));
            QTRY_VERIFY_WITH_TIMEOUT(data.endsWith(prompt), 3500);
            QVERIFY(data.replace("\r", "").contains("\nLinux\nCT_OK_" + marker + "\n"));
            QVERIFY(errors.isEmpty());
            link.stop();
            qInfo() << "Linux round trip" << cycle + 1 << "OK";
        }
    }
};
QTEST_GUILESS_MAIN(ConsoleAcceptance)
#include "console_acceptance.moc"
