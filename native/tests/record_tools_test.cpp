/*
 * record_tools_test.cpp - 录制、回放、合成抓包和会话比较验收。
 *
 * 串口限定 loop://，其他测试使用临时文件、Virtual 和本机网络回环。
 */
#include "ui_state.h"
#include "record/record_pcap.h"
#include "session/session_store.h"
#include "transport/link.h"
#include "ui/record_tools.h"
#include "ui/task_guard.h"
#include "ui/resources.h"
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QFileDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUdpSocket>
#include <QtEndian>
#include <QtTest>
#include <chrono>

namespace {
/**
 * contents() - 读取临时测试输出
 * @path: 文件完整路径
 *
 * Return: 文件内容，打开失败时为空。
 */
QByteArray contents(const QString &path)
{
    QFile file(path);
    return file.open(QFile::ReadOnly) ? file.readAll() : QByteArray();
}

class Fixture final : public QWidget {
public:
    QTemporaryDir dir;
    QSettings settings{dir.filePath("test.ini"), QSettings::IniFormat};
    SessionStore sessions;
    RecordTools tools{this, settings, sessions};

    /**
     * Fixture() - 在创建对话框之前安装无屏显示过滤器
     */
    Fixture()
    {
        qApp->installEventFilter(this);
        tools.showDialog();
    }

    /**
     * eventFilter() - 保留原生字体和尺寸但不弹出测试窗口
     * @object: 事件的接收对象
     * @event: 借用的 Qt 事件
     *
     * Return: 始终允许事件继续分派。
     */
    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (event->type() == QEvent::Polish)
            if (auto *dlg = qobject_cast<QDialog *>(object))
                dlg->setAttribute(Qt::WA_DontShowOnScreen);
        return false;
    }

    /**
     * click() - 按翻译键触发真实按钮
     * @key: 原版按钮键
     */
    void click(const QString &key)
    {
        for (auto *w : findChildren<QPushButton *>())
            if (w->property("ui_key").toString() == key) {
                QVERIFY(w->isEnabled());
                w->click();
                return;
            }
        QFAIL("missing button");
    }
};
}

class RecordToolsTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 强制使用模拟串口和固定截图外观
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::NoProxy));
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        setUiLanguage("zh");
    }

    /**
     * dialogs() - 验证两个初始窗口的尺寸、语言切换并按需采样
     */
    void dialogs()
    {
        Fixture f;
        f.tools.showDiff();
        const auto shots = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        for (bool diff : {false, true}) {
            auto *dialog = f.findChild<QDialog *>(diff ? "RecDiffDialog" : "RecReplayDialog");
            QVERIFY(dialog);
            QCOMPARE(dialog->size(), diff ? QSize(980, 600) : QSize(760, 480));
            if (!shots.isEmpty()) {
                QVERIFY(QDir().mkpath(shots));
                QTest::qWait(160);
                QVERIFY(captureUiState(dialog, QDir(shots).filePath(diff ? "rec-diff.png" : "record.png")));
            }
        }
        setUiLanguage("en");
        f.tools.refresh();
        QCOMPARE(f.findChild<QDialog *>("RecReplayDialog")->windowTitle(), trKey("rr_title"));
        setUiLanguage("zh_tw");
        f.tools.refresh();
        QCOMPARE(f.findChild<QDialog *>("RecDiffDialog")->windowTitle(), trKey("rd_title"));
        setUiLanguage("zh");
    }

    /**
     * diffDialog() - 从临时录制进行比较、按方向筛选、双击还原墙钟并验证空录制
     */
    void diffDialog()
    {
        Fixture f;
        f.tools.showDiff();
        auto *dialog = f.findChild<QDialog *>("RecDiffDialog");
        auto *table = dialog->findChild<QTableWidget *>();
        auto *direction = dialog->findChild<QComboBox *>();
        QSignalSpy jumps(&f.tools, &RecordTools::jumpRequested);
        for (int i : {0, 1}) {
            Record::Capture cap;
            const auto path = f.dir.filePath(QString("%1.ctrec").arg(i));
            if (i) {
                cap.append(250., false, "RX", {}, {});
                cap.append(250.50, true, "TX", {}, {});
            }
            QVERIFY(cap.save(path).isEmpty());
            QVERIFY(QMetaObject::invokeMethod(&f.tools, "selectDiff", Qt::DirectConnection,
                                              Q_ARG(int, i), Q_ARG(QString, path)));
        }
        f.click("rd_compare");
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 0)->text(), trKey("rd_kind_only_b"));
        direction->setCurrentIndex(2);
        QCOMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 5)->text(), "→ 54 58");
        emit table->cellDoubleClicked(0, 0);
        QCOMPARE(jumps.size(), 1);
        QCOMPARE(jumps.first().first().toLongLong(), 250500);
    }

    /**
     * files() - 验证大帧切块、乱序接收、备注、坏行、读入上限及失效目录
     */
    void files()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath("场景.ctrec"), index = dir.filePath("session-catalog.json");
        Record::Capture a, b;
        a.note = "温度\nA";
        a.append(2, true, QByteArray(65537, 'x'), {}, {});
        a.append(1, false, "a", {}, {});
        a.append(1, false, "b", {}, {});
        QCOMPARE(a.events.size(), 4);
        QCOMPARE(a.events.at(1).bytes, QByteArray("b"));
        QCOMPARE(a.events.at(2).time, 1.);
        QCOMPARE(a.events.at(3).bytes, QByteArray("x"));
        a.link["peers"] = QJsonArray{};
        a.link["rx_peer_ip"] = "";
        QVERIFY(a.save(path).isEmpty());
        QFile file(path);
        QVERIFY(file.open(QFile::ReadOnly));
        const auto header = file.readLine();
        QVERIFY(!header.contains("peers"));
        QVERIFY(!header.contains("rx_peer_ip"));
        file.close();
        QVERIFY(file.open(QFile::Append));
        file.write("bad\n{\"t\":0,\"b\":\"GG\",\"d\":\"rx\"}\n{\"t\":0.5,\"b\":\"00\",\"d\":\"tx\"}\n");
        file.close();
        QVERIFY(b.load(path).isEmpty());
        QCOMPARE(b.badLines, 2);
        QCOMPARE(b.note, a.note);
        QCOMPARE(b.events.at(2).time, 0.5);
        QCOMPARE(b.bytes, 65540);
        QCOMPARE(Record::recent(index, path).size(), 1);
        QCOMPARE(Record::recent(index, path).first().toObject()["note"].toString(), a.note);
        QVERIFY(file.open(QFile::WriteOnly));
        file.write("{\"_\":\"ctrec\",\"v\":2}\n");
        file.close();
        QVERIFY(!b.load(path).isEmpty());
        QCOMPARE(b.events.size(), 5);
        QVERIFY(file.resize((64 << 20) + 1));
        QVERIFY(!b.load(path).isEmpty());
        QVERIFY(file.remove());
        QVERIFY(Record::recent(index).isEmpty());
        a.events.resize(200000);
        a.append(3, true, "x", {}, {});
        QVERIFY(a.truncated);
        QCOMPARE(a.events.size(), 200000);
    }

    /**
     * preciseTiming() - 亚毫秒乱序输入保持原始次序，保存为四位小数
     */
    void preciseTiming()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath("precision.ctrec");
        Record::Capture cap;
        constexpr double wall = 1700000000.;
        cap.append(wall + .000361, true, "C", {}, {});
        cap.append(wall, false, "A", {}, {});
        cap.append(wall + .000172, false, "B", {}, {});
        cap.append(wall + .000361, false, "D", {}, {});
        QCOMPARE(cap.events.at(0).bytes, "A");
        QCOMPARE(cap.events.at(1).bytes, "B");
        QCOMPARE(cap.events.at(2).bytes, "C");
        QCOMPARE(cap.events.at(3).bytes, "D");
        QVERIFY(cap.save(path).isEmpty());
        Record::Capture loaded;
        QVERIFY(loaded.load(path).isEmpty());
        QCOMPARE(loaded.wall.toDouble(), wall);
        QCOMPARE(loaded.events.at(1).time, .0002);
        QCOMPARE(loaded.events.at(2).time, .0004);

        Fixture f;
        auto &s = f.sessions;
        s.openVirtual(false);
        f.click("rr_rec");
        auto &session = s.current();
        using namespace std::chrono;
        const auto before = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
        const auto now = QDateTime::currentDateTime();
        for (int n : {0, 1}) {
            /* 模拟墙钟回拨一小时，驱动时间仍每帧向前 0.15 毫秒。 */
            const auto data = n ? QByteArray("second") : QByteArray("first");
            session.lastReadNs = before + 150000 * n;
            session.frames.append(SessionFrame{false, data, now.addSecs(-3600 * n), {}});
            emit s.traffic(0, false, data);
        }
        f.click("rr_rec");
        f.click("rr_play");
        QTRY_COMPARE(s.current().rxPackets, 2u);
        QCOMPARE(s.current().frames.last().data, "second");
    }

    /**
     * diff() - 逐条检查缺帧、内容变更、时差过滤、导出和降级边界
     */
    void diff()
    {
        QTemporaryDir dir;
        Record::Diff result;
        auto &a = result.source[0].events;
        auto &b = result.source[1].events;
        a = {{0, false, "A"}, {1, true, "B"}, {2, false, "C"}, {3, false, "DA"}};
        b = {{0, false, "A"}, {2.1, false, "C"}, {3.02, false, "DB"}, {4, true, "E"}};
        result.compare();
        QCOMPARE(result.rows.size(), 5);
        QCOMPARE(result.rows[1].kind, "only_a");
        QCOMPARE(result.rows[2].kind, "same");
        QCOMPARE(result.rows[3].kind, "diff");
        QCOMPARE(result.rows[4].kind, "only_b");
        QCOMPARE(result.maxDt, .1);
        QCOMPARE(result.filter(true, "rx", 0).size(), 1);
        QCOMPARE(result.filter(false, "rx", .05).size(), 1);
        auto path = dir.filePath("rows.csv");
        QVERIFY(result.save(path, result.rows).isEmpty());
        QVERIFY(contents(path).contains("diff,3,2,rx,3.0000,3.0200,0.0200,1,44 41,44 42"));
        path = dir.filePath("rows.jsonl");
        QVERIFY(result.save(path, result.rows).isEmpty());
        const auto row = QJsonDocument::fromJson(contents(path).split('\n').at(1)).object();
        QVERIFY(row["ib"].isNull());
        QCOMPARE(row["bytes_a"].toString(), "42");
        a.fill({0, false, "A"}, 1000);
        b.fill({0, false, "A"}, 500);
        result.compare();
        QVERIFY(result.degraded);
        QCOMPARE(result.rows.size(), 1000);
        b.clear();
        result.compare();
        QVERIFY(!result.degraded);
        QCOMPARE(result.rows.size(), 1000);
    }

    /**
     * packets_data() - 旧版 pcap_export 两种格式逐字节对照的 SHA-256
     */
    void packets_data()
    {
        QTest::addColumn<QString>("protocol");
        QTest::addColumn<QByteArray>("pcap");
        QTest::addColumn<QByteArray>("pcapng");
        QTest::newRow("client") << QString("TCP Client")
            << QByteArray("f2a3a03975c4959fce6f8da8e16a236ded0f5dff62577a08806b21e0e044cd4d")
            << QByteArray("598b3ca067ed5ecdee523efd82436b181029a9103d212eda2e724cfefd69588d");
        QTest::newRow("server") << QString("TCP Server")
            << QByteArray("f84838882bfd168832ce715ba1ee3dc6cd92b84b4951621576b4a94ba765eddf")
            << QByteArray("cc0697226079dc289bf49ecdb0f47a2353aa302f1784a0c644b0b3da7c19e024");
        QTest::newRow("udp") << QString("UDP")
            << QByteArray("097b78afca725018326cda4ab6b3eee44c9f1b947ea9b17ce4c7e04398875820")
            << QByteArray("b88b44354f9c21713fdb4a82ea15fa408f2cb2b09dd15c8d979047fd2a44af5e");
        QTest::newRow("multicast") << QString("UDP Multicast")
            << QByteArray("91d51a64113aafe45e9b8424900eddc3fa3ee5c8161cf1b9919ff92c05bef098")
            << QByteArray("42145f7e532c24d6d377bbe4c557f0e23bb9686d0a52d120ff08ac7d0a64c749");
    }

    /**
     * packets() - 校验端点、方向、时钟、校验和、分流及载荷
     */
    void packets()
    {
        QFETCH(QString, protocol);
        QFETCH(QByteArray, pcap);
        QFETCH(QByteArray, pcapng);
        QTemporaryDir dir;
        Record::Capture a, b;
        QVERIFY(Record::exportPeers(a).isEmpty());
        a.link = {{"proto", protocol}, {"local_ip", "127.0.0.1"}, {"local_port", 7500},
                  {"remote_ip", protocol == "UDP Multicast" ? "239.1.2.3" : "127.0.0.2"},
                  {"remote_port", 8000}};
        a.append(123., false, "abc", "127.0.0.2:8000", {});
        a.append(123.125, true, "PAYLOAD", {}, {"127.0.0.2:8000", "127.0.0.3:9000"});
        const auto rec = dir.filePath("test.ctrec");
        QVERIFY(a.save(rec).isEmpty());
        QVERIFY(b.load(rec).isEmpty());
        for (bool ng : {false, true}) {
            const auto path = dir.filePath(ng ? "test.pcapng" : "test.pcap");
            int n;
            QVERIFY(Record::savePcap(path, b, n).isEmpty());
            QCOMPARE(n, protocol == "TCP Server" ? 3 : 2);
            QCOMPARE(QCryptographicHash::hash(contents(path), QCryptographicHash::Sha256).toHex(),
                     ng ? pcapng : pcap);
        }
    }

    /**
     * udpReplayTarget() - 空报文切换回复地址，回放确认和实际发送始终使用同一对端
     */
    void udpReplayTarget()
    {
        Fixture f;
        auto &store = f.sessions;
        QUdpSocket first, second, reserve;
        QVERIFY(first.bind(QHostAddress::LocalHost, 0));
        QVERIFY(second.bind(QHostAddress::LocalHost, 0));
        QVERIFY(reserve.bind(QHostAddress::LocalHost, 0));
        const auto port = reserve.localPort();
        reserve.close();
        auto &s = store.current();
        s.protocol = "UDP";
        s.fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", port}, {"net_use_remote", false}};
        store.openLink();
        QVERIFY(s.open);
        const auto a = "127.0.0.1:" + QString::number(first.localPort());
        const auto b = "127.0.0.1:" + QString::number(second.localPort());
        QCOMPARE(first.writeDatagram("X", QHostAddress::LocalHost, port), 1);
        QTRY_COMPARE(s.peers, QStringList{a});
        f.click("rr_rec");
        QVERIFY(store.sendBytes("test").isEmpty());
        QTRY_VERIFY(first.hasPendingDatagrams());
        QCOMPARE(first.receiveDatagram().data(), "test");
        f.click("rr_rec");
        QCOMPARE(second.writeDatagram(QByteArray(), QHostAddress::LocalHost, port), 0);
        QTRY_COMPARE(s.peers, QStringList{b});
        QCOMPARE(s.rxPackets, 1u);
        QCOMPARE(s.frames.size(), 2);
        for (auto *box : f.findChildren<QCheckBox *>())
            if (box->text() == trKey("rr_drive_tx"))
                box->setChecked(true);
        QTimer answer;
        QString question;
        bool change = false;
        connect(&answer, &QTimer::timeout, &answer, [&] {
            auto *box = qobject_cast<QMessageBox *>(qApp->activeModalWidget());
            if (!box)
                return;
            if (question.isEmpty()) {
                question = box->text();
                if (change)
                    first.writeDatagram(QByteArray(), QHostAddress::LocalHost, port);
            }
            if (!change || s.peers.value(0) == a)
                box->button(QMessageBox::Yes)->click();
        });
        QTimer::singleShot(5000, &answer, [] {
            if (auto *box = qobject_cast<QMessageBox *>(qApp->activeModalWidget()))
                box->reject();
        });
        answer.start(10);
        f.click("rr_play");
        QVERIFY(question.contains(b));
        QTRY_VERIFY(second.hasPendingDatagrams());
        QCOMPARE(second.receiveDatagram().data(), "test");
        QTRY_VERIFY(!f.tools.replaying());
        QVERIFY(!first.hasPendingDatagrams());
        /* 确认期间再次切换对端，必须放弃这次回放。 */
        question.clear();
        change = true;
        QSignalSpy notes(&f.tools, &RecordTools::notice);
        f.click("rr_play");
        answer.stop();
        QVERIFY(question.contains(b));
        QCOMPARE(s.peers, QStringList{a});
        QCOMPARE(notes.size(), 1);
        QCOMPARE(notes.first().first().toString(), trKey("rr_need_open_conn"));
        QVERIFY(!f.tools.replaying());
        QCOMPARE(s.txPackets, 2u);
        QCOMPARE(s.rxPackets, 1u);
    }

    /**
     * broadcastCapture() - TCP 广播部分成功时实际导出的 PCAP 只包含接受整帧的客户端
     */
    void broadcastCapture()
    {
        Fixture f;
        auto &store = f.sessions;
        QTcpServer reserve;
        QVERIFY(reserve.listen(QHostAddress::LocalHost));
        const auto port = reserve.serverPort();
        reserve.close();
        auto &s = store.current();
        s.protocol = "TCP Server";
        s.fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", port}};
        store.openLink();
        QVERIFY(s.open);
        QTcpSocket slow, fast;
        slow.connectToHost(QHostAddress::LocalHost, port);
        QTRY_COMPARE(s.peers.size(), 1);
        fast.connectToHost(QHostAddress::LocalHost, port);
        QTRY_COMPARE(s.peers.size(), 2);
        f.click("rr_rec");
        QVERIFY(f.tools.recording());
        /* 直接占满慢端写队列，同一事件循环内再从会话广播。 */
        constexpr int limit = 4 * 1024 * 1024;
        QVERIFY(s.link->send(QByteArray(limit, 'x'), s.peers.first(), nullptr));
        QVERIFY(store.sendBytes("M").isEmpty());
        f.click("rr_rec");
        QTRY_COMPARE(fast.bytesAvailable(), 1);
        QCOMPARE(fast.readAll(), "M");
        QTRY_COMPARE(slow.bytesAvailable(), limit);
        QVERIFY(!slow.readAll().contains('M'));
        const auto path = f.dir.filePath("broadcast.pcap");
        QTimer save;
        connect(&save, &QTimer::timeout, &save, [&] {
            auto *modal = qApp->activeModalWidget();
            if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                if (auto *yes = box->button(QMessageBox::Yes))
                    yes->click();
                else
                    box->reject();
            } else if (auto *dialog = qobject_cast<QFileDialog *>(modal)) {
                save.stop();
                dialog->setDirectory(f.dir.path());
                auto *edit = dialog->findChild<QLineEdit *>("fileNameEdit");
                QVERIFY(edit);
                edit->setText(path);
                QCOMPARE(dialog->selectedFiles(), QStringList{path});
                QTimer::singleShot(0, dialog, &QDialog::accept);
            }
        });
        QTimer::singleShot(8000, &save, [] {
            if (auto *dialog = qobject_cast<QDialog *>(qApp->activeModalWidget()))
                dialog->reject();
        });
        save.start(25);
        f.click("rr_export_pcap");
        const auto bytes = contents(path);
        /* 全局头 24 字节，单包头 16 字节，随后为以太网、IPv4、TCP 和一个字节。 */
        constexpr int tcp = 24 + 16 + 14 + 20;
        QCOMPARE(bytes.size(), tcp + 20 + 1);
        QCOMPARE(qFromBigEndian<quint16>(bytes.constData() + tcp + 2), fast.localPort());
        QCOMPARE(bytes.back(), 'M');
    }

    /**
     * replay() - 跨标签录制、单步、定位、停止、后台派发及断开清理
     */
    void replay()
    {
        Fixture f;
        auto &s = f.sessions;
        QVERIFY(s.openVirtual(false));
        f.click("rr_rec");
        QVERIFY(f.tools.recording());
        QVERIFY(!s.claimTask(s.current().id, "script").isEmpty());
        QVERIFY(s.sendBytes("TX").isEmpty());
        s.inject("RX1");
        QTRY_COMPARE(s.current().rxPackets, 1u);
        s.inject("RX2");
        QVERIFY(s.add() > 0);
        QTRY_COMPARE(s.at(0).rxPackets, 2u);
        QVERIFY(!f.tools.recording());
        s.select(0);
        f.click("rr_rec");
        f.click("rr_play");
        QVERIFY(!s.isDriving(s.current().id));
        f.click("rr_pause");
        f.click("rr_step");
        QTRY_COMPARE(s.current().rxPackets, 3u);
        QCOMPARE(s.current().frames.last().data, "RX1");
        f.findChild<QLineEdit *>()->setText("0");
        f.click("rr_seek");
        f.click("rr_pause");
        s.select(1);
        QTRY_COMPARE(s.at(0).rxPackets, 5u);
        QCOMPARE(s.current().rxPackets, 0u);
        s.select(0);
        QVERIFY(!f.tools.replaying());
        f.click("rr_play");
        f.click("rr_stop");
        QVERIFY(!f.tools.replaying());
        f.click("rr_rec");
        s.closeLink();
        QVERIFY(!f.tools.recording());
        QVERIFY(s.task(s.current().id).isEmpty());
    }

    /**
     * serial() - 模拟串口原样回放，校验拒绝注入和最快模式两次确认
     */
    void serial()
    {
        Fixture f;
        auto &s = f.sessions;
        s.current().fields = {{"ser_port", "loop://"}, {"ser_baud", "115200"}};
        s.openLink();
        QTRY_VERIFY_WITH_TIMEOUT(s.current().open, 10000);
        QCOMPARE(s.current().endpoint, "loop://");
        f.click("rr_rec");
        const auto bytes = QByteArray::fromHex("000AFF12");
        QVERIFY(s.sendBytes(bytes).isEmpty());
        QTRY_COMPARE(s.current().rxBytes, 4u);
        f.click("rr_rec");
        f.click("rr_play");
        QVERIFY(!f.tools.replaying());
        for (auto *box : f.findChildren<QCheckBox *>())
            if (box->text() == trKey("rr_drive_tx"))
                box->setChecked(true);
        for (auto *speed : f.findChildren<QComboBox *>())
            if (speed->count() == 5)
                speed->setCurrentIndex(4);
        QStringList confirms;
        QPointer<QMessageBox> answered;
        bool occupy = false;
        QTimer answer;
        connect(&answer, &QTimer::timeout, &answer, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(qApp->activeModalWidget())) {
                // Cocoa 关闭弹窗时可能再次触发定时器。每个实例只应答一次。
                if (box == answered || !box->isVisible())
                    return;
                answered = box;
                confirms.append(box->text());
                if (occupy)
                    s.claimTask(s.current().id, "script");
                box->button(QMessageBox::Yes)->click();
            }
        });
        answer.start(10);
        const auto id = s.current().id;
        QSignalSpy notes(&f.tools, &RecordTools::notice);
        QVERIFY(s.claimTask(id, "script").isEmpty());
        f.click("rr_play");
        QVERIFY(confirms.isEmpty());
        QCOMPARE(notes.count(), 1);
        QCOMPARE(notes.first().first().toString(), taskNotice("script"));
        QVERIFY(!f.tools.replaying());
        s.releaseTask(id, "script");
        occupy = true;
        f.click("rr_play");
        QCOMPARE(confirms.size(), 1);
        QVERIFY(confirms.first().contains("loop://"));
        QCOMPARE(notes.count(), 2);
        QVERIFY(!f.tools.replaying());
        QCOMPARE(s.current().txPackets, 1u);
        s.releaseTask(id, "script");
        occupy = false;
        const auto firstPrompt = confirms.first();
        confirms.clear();
        f.click("rr_play");
        answer.stop();
        const auto speedPrompt = trKey("rr_drive_tx_loop_confirm").replace("{loop}", "OFF").replace("{speed}", "Max");
        QCOMPARE(confirms, (QStringList{firstPrompt, speedPrompt}));
        QVERIFY(s.isDriving(s.current().id));
        QTRY_COMPARE(s.current().rxBytes, 8u);
        QVERIFY(!s.isDriving(s.current().id));
        QCOMPARE(s.current().frames.last().data, bytes);
        s.closeLink();
    }
};

QTEST_MAIN(RecordToolsTest)
#include "record_tools_test.moc"
