/*
 * transport_ui_test.cpp - 从主窗口验证网络与模拟串口的切换、双向数据和统计。
 *
 * 仅绑定本地回环地址。模拟串口只允许 pySerial 内存回环。
 */
#include "ui_state.h"
#include "ui/main_window.h"
#include "ui/resources.h"
#include "ui/sidebar.h"
#include <QNetworkProxy>
#include <QStatusBar>
#include <QTabBar>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QUdpSocket>
#include <QtTest>

namespace {
/**
 * capture() - 保存同名的 Qt 6 连接界面和供旧版重放的端口号
 * @win: 已显示的隐藏主窗口
 * @slug: 协议标识
 * @state: idle 或 open
 * @port: 仅本机测试分配的端口，零表示不需要端口
 */
void capture(MainWindow &win, const QString &slug, const QString &state, quint16 port)
{
    const auto root = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
    if (root.isEmpty())
        return;
    QVERIFY(QDir().mkpath(root));
    const auto base = QDir(root).filePath(slug);
    if (port) {
        QFile file(base + ".port");
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.write(QByteArray::number(port)) > 0);
    }
    QTest::qWait(240);
    QVERIFY(captureUiState(&win, base + "-" + state + ".png"));
}

/**
 * freePort() - 请求本机 TCP 临时端口
 *
 * Return: 刚释放的端口号，分配失败返回零。
 */
quint16 freePort()
{
    QTcpServer probe;
    return probe.listen(QHostAddress::LocalHost) ? probe.serverPort() : 0;
}

/**
 * config() - 构造回环连接的原版表单
 * @protocol: 协议下拉框文字
 * @port: 本机测试端口号
 *
 * Return: 本地和远程均为 IPv4 回环地址的表单。
 */
QVariantMap config(const QString &protocol, quint16 port)
{
    return {{"net_proto", protocol}, {"net_local_ip", "127.0.0.1"}, {"net_remote_ip", "127.0.0.1"},
            {"net_local_port", QString::number(port)}, {"net_remote_port", QString::number(port)},
            {"auto_reconnect", false}};
}
}

class TransportUiTest final : public QObject {
    Q_OBJECT

private slots:
    /**
     * initTestCase() - 隔离主机代理和物理设备，沿用原版字体
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
        QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        qApp->setWindowIcon(QIcon(":/icon.ico"));
    }

    /**
     * forms_data() - 生成各协议的空闲及开启测试行
     */
    void forms_data()
    {
        QTest::addColumn<QString>("slug");
        QTest::addColumn<QString>("proto");
        QTest::newRow("tcp-server") << QString("tcp-server") << QString("TCP Server");
        QTest::newRow("tcp-client") << QString("tcp-client") << QString("TCP Client");
        QTest::newRow("udp") << QString("udp") << QString("UDP");
        QTest::newRow("multicast") << QString("multicast") << QString("UDP Multicast");
        QTest::newRow("serial") << QString("serial") << QString("Serial");
    }

    /**
     * forms() - 通过原生窗口打开连接，核对文本发送、对端回复与关闭状态
     */
    void forms()
    {
        QFETCH(QString, slug);
        QFETCH(QString, proto);
        QTemporaryDir dir;
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        MainWindow win(settings);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.resize(1320, 940);
        win.show();
        auto *side = win.findChild<SideBar *>();
        auto *sessions = win.findChild<SessionStore *>();
        auto *input = win.findChild<QTextEdit *>("SendBox");
        auto *output = win.findChild<QTextEdit *>("RecvBox");
        QVERIFY(side && sessions && input && output);
        QTcpServer listener;
        QUdpSocket udp;
        quint16 port = 8080;
        if (slug == "tcp-client") {
            QVERIFY(listener.listen(QHostAddress::LocalHost));
            port = listener.serverPort();
        } else if (slug == "tcp-server") {
            port = freePort();
        } else if (slug == "udp") {
            QUdpSocket probe;
            QVERIFY(probe.bind(QHostAddress::LocalHost, 0));
            port = probe.localPort();
            QVERIFY(udp.bind(QHostAddress::LocalHost, 0));
        }
        QVERIFY(port);
        auto fields = config(proto, port);
        if (slug == "serial")
            fields["ser_port"] = "loop://";
        side->setFields(fields);
        QCOMPARE(side->cb_proto->currentText(), proto);
        QVERIFY(side->cb_proto->isEnabled());
        capture(win, slug, "idle", port);
        if (slug == "multicast")
            return;
        if (slug == "serial")
            QCOMPARE(side->fields().value("ser_port").toString(), QString("loop://"));
        side->btn_open->click();
        QTRY_VERIFY_WITH_TIMEOUT(sessions->current().open, 5000);
        QVERIFY(!side->cb_proto->isEnabled());
        capture(win, slug, "open", port);
        QPushButton *demo = nullptr;
        for (auto *button : win.findChildren<QPushButton *>())
            if (button->property("ui_key") == "quick_virtual")
                demo = button;
        QVERIFY(demo && demo->isEnabled());
        const auto generation = sessions->current().generation;
        const auto before = side->fields();
        demo->click();
        QCOMPARE(sessions->current().generation, generation);
        QVERIFY(sessions->current().open);
        QCOMPARE(side->fields(), before);
        QTcpSocket client;
        QTcpSocket *socket = nullptr;
        if (slug == "tcp-server") {
            client.connectToHost(QHostAddress::LocalHost, port);
            QTRY_COMPARE(sessions->current().peers.size(), 1);
            socket = &client;
        } else if (slug == "tcp-client") {
            QTRY_VERIFY(listener.hasPendingConnections());
            socket = listener.nextPendingConnection();
            QVERIFY(socket);
        }
        if (socket) {
            QCOMPARE(socket->write("ping"), 4);
        } else if (slug == "udp") {
            QCOMPARE(sessions->sendBytes("no-target"), QString("net_no_target"));
            QCOMPARE(sessions->current().txBytes, 0);
            QCOMPARE(udp.writeDatagram("ping", QHostAddress::LocalHost, port), 4);
        } else {
            auto *baud = side->findChild<QComboBox *>("cb_baud");
            QVERIFY(baud && baud->isEnabled());
            QSignalSpy accepted(sessions, &SessionStore::serialConfigured);
            baud->setCurrentText("57600");
            emit side->fieldsEdited();
            QTRY_COMPARE(sessions->current().fields.value("ser_baud").toString(), QString("57600"));
            QCOMPARE(accepted.count(), 1);
            baud->setCurrentText("0");
            emit side->fieldsEdited();
            QTRY_COMPARE(baud->currentText(), QString("57600"));
            QCOMPARE(accepted.count(), 1);
            QCOMPARE(win.statusBar()->currentMessage(), trKey("err_bad_baud"));
        }
        if (slug != "serial")
            QTRY_COMPARE(output->toPlainText(), QString("ping"));
        if (slug == "udp")
            QCOMPARE(side->findChild<QLineEdit *>("ed_remote_port")->text(), QString::number(udp.localPort()));
        input->setPlainText("pong");
        QTest::keyClick(input, Qt::Key_Return, Qt::ControlModifier);
        if (socket) {
            QTRY_COMPARE(socket->bytesAvailable(), 4);
            QCOMPARE(socket->readAll(), QByteArray("pong"));
        } else if (slug == "udp") {
            QTRY_VERIFY(udp.hasPendingDatagrams());
            QByteArray data(4, 0);
            QCOMPARE(udp.readDatagram(data.data(), data.size()), 4);
            QCOMPARE(data, QByteArray("pong"));
        }
        QTRY_COMPARE(output->toPlainText(), slug == "serial" ? QString("pong\npong") : QString("ping\npong"));
        QCOMPARE(sessions->current().rxBytes, 4);
        QCOMPARE(sessions->current().txBytes, 4);
        side->btn_open->click();
        QCOMPARE(sessions->current().state(), QString("closed"));
        QVERIFY(side->cb_proto->isEnabled());
        win.close();
    }

    /**
     * background() - 验证两个 TCP 客户端的半字符隔离和后台会话的定向回复
     */
    void background()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        MainWindow win(settings);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        auto *side = win.findChild<SideBar *>();
        auto *sessions = win.findChild<SessionStore *>();
        auto *output = win.findChild<QTextEdit *>("RecvBox");
        const auto port = freePort();
        QVERIFY(port);
        side->setFields(config("TCP Server", port));
        side->btn_open->click();
        QTcpSocket a, b;
        a.connectToHost(QHostAddress::LocalHost, port);
        QTRY_COMPARE(sessions->current().peers.size(), 1);
        b.connectToHost(QHostAddress::LocalHost, port);
        QTRY_COMPARE(sessions->current().peers.size(), 2);
        auto *targets = side->findChild<QComboBox *>("cb_target");
        QVERIFY(targets && targets->isVisible());
        QCOMPARE(targets->count(), 3);
        targets->setCurrentIndex(2);
        QCOMPARE(sessions->current().target, sessions->current().peers.at(1));
        QCOMPARE(a.write(QByteArray::fromHex("e4b8")), 2);
        QTRY_COMPARE(sessions->current().rxBytes, 2);
        win.findChild<QPushButton *>("SessionAddBtn")->click();
        QCOMPARE(sessions->currentIndex(), 1);
        QCOMPARE(b.write("B"), 1);
        QTRY_COMPARE(sessions->at(0).rxBytes, 3);
        QCOMPARE(a.write(QByteArray::fromHex("ad")), 1);
        QTRY_COMPARE(sessions->at(0).rxBytes, 4);
        QVERIFY(win.receiveView()->toPlainText().isEmpty());
        side->setPinned(false);
        win.findChild<QTabBar *>()->setCurrentIndex(0);
        side->setPinned(true);
        QTRY_COMPARE(output->toPlainText(), QString("B中"));
        QCOMPARE(targets->currentIndex(), 2);
        QCOMPARE(sessions->sendText("answer"), QString());
        QTRY_COMPARE(b.bytesAvailable(), 6);
        QCOMPARE(b.readAll(), QByteArray("answer"));
        QCOMPARE(a.bytesAvailable(), 0);
        side->btn_clear->click();
        win.findChild<QAbstractButton *>("sw_line_split")->setChecked(true);
        QCOMPARE(a.write("A\r"), 2);
        QTRY_COMPARE(output->toPlainText(), QString("A"));
        QCOMPARE(b.write("B"), 1);
        QTRY_COMPARE(output->toPlainText(), QString("A\nB"));
        b.abort();
        QTRY_COMPARE(targets->count(), 2);
        QCOMPARE(targets->currentIndex(), 0);
        side->btn_open->click();
        win.close();
    }
};

QTEST_MAIN(TransportUiTest)
#include "transport_ui_test.moc"
