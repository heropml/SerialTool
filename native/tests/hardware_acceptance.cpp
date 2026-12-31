/*
 * hardware_acceptance.cpp - 手动检查真实 BLE 广播及指定探针的 RTT 上行。
 *
 * 不打开串口、不连接 BLE、不请求复位或下行发送。仅在用户已确认的设备上运行。
 * 连接前由 Qt 后端禁止 J-Link 自动复位重试。
 */
#include "ui/hardware_tools.h"
#include "ui/resources.h"
#include "session/session_store.h"
#include "transport/hardware_link.h"
#include "ui/main_window.h"
#include <QTabBar>
#include <QApplication>
#include <QDialog>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QtTest>

class HardwareAcceptance final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 确保本次明确启用真机验收且没有使用虚拟设备
     */
    void initTestCase()
    {
        QVERIFY(qEnvironmentVariableIntValue("COMMTOOL_LIVE_ACCEPTANCE") == 1);
        QVERIFY(!qEnvironmentVariableIntValue("COMMTOOL_SIMULATE_HARDWARE"));
        QVERIFY(!qEnvironmentVariableIntValue("COMMTOOL_TEST_NO_PORTS"));
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
    }

    /**
     * cleanup() - 等待驱动停止及探针释放
     */
    void cleanup()
    {
        QTRY_VERIFY_WITH_TIMEOUT(qApp->findChildren<HardwareWorker *>().isEmpty(), 8000);
    }

    /**
     * scan() - 从真实广播中筛选一项并检查选中结果，不记录设备标识
     */
    void scan()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("scan.ini"), QSettings::IniFormat);
        SessionStore sessions;
        QWidget parent;
        parent.setAttribute(Qt::WA_DontShowOnScreen);
        HardwareTools tools(&parent, settings, sessions);
        QSignalSpy picked(&tools, &HardwareTools::fieldsSelected);
        connect(&tools, &HardwareTools::message, this, [](const QString &s) { qInfo() << s; });
        tools.showBle();
        auto *dialog = parent.findChild<QDialog *>("BleScanDialog");
        QVERIFY(dialog);
        auto *table = dialog->findChild<QTableWidget *>("BleScanTable");
        auto *search = dialog->findChild<QLineEdit *>("SnipSearch");
        auto *detail = dialog->findChild<QPlainTextEdit *>("BleAdvDetail");
        QVERIFY(table && search && detail);
        QTest::qWait(9000);
        int row = -1, visible = 0;
        for (int i = 0; i < table->rowCount(); ++i)
            if (!table->isRowHidden(i)) {
                ++visible;
                row = i;
            }
        qInfo() << "BLE rows" << table->rowCount() << "visible" << visible;
        QVERIFY(row >= 0);
        const auto address = table->item(row, 2)->text();
        QVERIFY(!address.isEmpty());
        search->setText(address);
        int count = 0;
        for (int i = 0; i < table->rowCount(); ++i)
            if (!table->isRowHidden(i))
                ++count;
        QCOMPARE(count, 1);
        table->selectRow(row);
        QVERIFY(!detail->toPlainText().isEmpty());
        for (auto *b : dialog->findChildren<QPushButton *>())
            if (b->property("ui_key") == "ble_scan_use")
                b->click();
        QCOMPARE(picked.count(), 1);
        QVERIFY(picked.first().at(1).toMap().value("ble_address").toString() == address);
        QVERIFY(!sessions.current().generation);
        QVERIFY(!dialog->isVisible());
    }

    /**
     * rttSoak() - 反复连接同一探针，切换空标签并核对前后台接收计数
     *
     * Context: 仅用于已授权的探针，最后一次连接保持指定秒数。
     */
    void rttSoak()
    {
        const int seconds = qEnvironmentVariableIntValue("COMMTOOL_RTT_SECONDS");
        if (seconds <= 0 || qEnvironmentVariableIntValue("COMMTOOL_LIVE_RTT") != 1)
            QSKIP("Opt-in RTT soak only");
        const auto serial = qEnvironmentVariable("COMMTOOL_LIVE_PROBE");
        const auto chip = qEnvironmentVariable("COMMTOOL_LIVE_DEVICE");
        QVERIFY(!serial.isEmpty() && !chip.isEmpty());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("soak.ini"), QSettings::IniFormat);
        settings.setValue("theme", "aurora");
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto *store = window.findChild<SessionStore *>();
        auto *tabs = window.findChild<QTabBar *>("SessionTabs");
        QVERIFY(store && tabs);
        QCOMPARE(store->count(), 1);
        QCOMPARE(store->add(), 1);
        connect(store, &SessionStore::linkError, this, [](int index, const QString &reason) {
            qInfo() << "link" << index << reason;
        });
        int switches = 0;
        quint64 total = 0, background = 0;
        for (int cycle = 0; cycle <= 10; ++cycle) {
            tabs->setCurrentIndex(0);
            QCOMPARE(store->currentIndex(), 0);
            auto &s = store->current();
            s.protocol = "RTT";
            s.fields = {{"net_proto","RTT"},{"rtt_device",chip},{"rtt_probe",serial},
                        {"rtt_interface","SWD"},{"rtt_speed","4000 kHz"},{"rtt_channel",0},
                        {"auto_reconnect",false},{"rtt_reset",false},
                        {"rtt_dll_path",qEnvironmentVariable("COMMTOOL_LIVE_DRIVER")}};
            store->openLink();
            QTRY_VERIFY_WITH_TIMEOUT(store->at(0).open, 23000);
            QElapsedTimer elapsed;
            elapsed.start();
            int report = 60000;
            while (elapsed.elapsed() < (cycle == 10 ? seconds * 1000LL : 3000LL)) {
                const int index = 1 - store->currentIndex();
                tabs->setCurrentIndex(index);
                ++switches;
                QCOMPARE(store->currentIndex(), index);
                const auto before = store->at(0).rxBytes;
                QTest::qWait(500);
                QVERIFY(store->at(0).open);
                QCOMPARE(store->at(0).fields.value("rtt_probe").toString(), serial);
                QCOMPARE(store->at(0).txBytes, 0ULL);
                QCOMPARE(store->at(1).rxBytes, 0ULL);
                QCOMPARE(store->at(1).generation, 0ULL);
                const auto delta = store->at(0).rxBytes - before;
                total += delta;
                if (index)
                    background += delta;
                if (elapsed.elapsed() >= report) {
                    qInfo() << "seconds" << report / 1000 << "bytes" << total
                            << "background" << background << "switches" << switches;
                    report += 60000;
                }
            }
            tabs->setCurrentIndex(0);
            store->closeLink();
            QTRY_VERIFY_WITH_TIMEOUT(qApp->findChildren<HardwareWorker *>().isEmpty(), 8000);
            qInfo() << "session" << cycle + 1 << "total" << total << "background"
                    << background << "switches" << switches;
        }
        QVERIFY(total > 0 && background > 0);
    }

    /**
     * rtt() - 枚举指定探针和器件后接收通道零上行，仅读取字节计数
     */
    void rtt()
    {
        if (qEnvironmentVariableIntValue("COMMTOOL_LIVE_RTT") != 1)
            QSKIP("Set COMMTOOL_LIVE_RTT=1 for a live attach-only test.");
        const auto serial = qEnvironmentVariable("COMMTOOL_LIVE_PROBE");
        const auto chip = qEnvironmentVariable("COMMTOOL_LIVE_DEVICE");
        const auto path = qEnvironmentVariable("COMMTOOL_LIVE_DRIVER");
        QVERIFY(!serial.isEmpty() && !chip.isEmpty());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("probe.ini"), QSettings::IniFormat);
        settings.setValue("rtt_dll_path", path);
        SessionStore sessions;
        QWidget parent;
        parent.setAttribute(Qt::WA_DontShowOnScreen);
        HardwareTools tools(&parent, settings, sessions);
        QSignalSpy probes(&tools, &HardwareTools::probesReady);
        connect(&tools, &HardwareTools::message, this, [](const QString &s) { qInfo() << s; });
        tools.showRtt();
        QTRY_VERIFY_WITH_TIMEOUT(!probes.isEmpty(), 24000);
        auto *dialog = parent.findChild<QDialog *>("RttDeviceDialog");
        QVERIFY(dialog);
        auto *table = dialog->findChild<QTableView *>("RttDeviceTable");
        auto *search = dialog->findChild<QLineEdit *>("SnipSearch");
        QVERIFY(table && search);
        const auto ids = probes.first().first().toStringList();
        qInfo() << "catalog" << table->model()->rowCount() << "probes" << ids;
        QVERIFY(ids.contains(serial));
        search->setText(chip);
        QTRY_VERIFY(table->model()->rowCount() > 0);
        dialog->close();
        HardwareLink link;
        QSignalSpy connected(&link, &Link::connected);
        QSignalSpy errors(&link, &Link::failed);
        qint64 bytes = 0;
        int chunks = 0;
        connect(&link, &Link::received, this, [&](const QByteArray &block) {
            bytes += block.size();
            ++chunks;
        });
        connect(&link, &Link::warning, this, [](const QString &s) { qInfo() << "notice" << s; });
        connect(&link, &Link::failed, this, [](const QString &s) { qInfo() << "failed" << s; });
        link.start({{"net_proto","RTT"},{"rtt_device",chip},{"rtt_probe",serial},
                    {"rtt_interface","SWD"},{"rtt_speed","4000 kHz"},{"rtt_channel",0},
                    {"rtt_reset",false},{"rtt_dll_path",path}});
        QTRY_VERIFY_WITH_TIMEOUT(!connected.isEmpty() || !errors.isEmpty(), 23000);
        QVERIFY(errors.isEmpty());
        qInfo() << "connected" << connected.first().first().toString();
        QTest::qWait(12000);
        link.stop();
        qInfo() << "RTT received" << bytes << "bytes in" << chunks << "blocks";
        QVERIFY(errors.isEmpty());
        QVERIFY(bytes > 0);
    }
};
QTEST_MAIN(HardwareAcceptance)
#include "hardware_acceptance.moc"
