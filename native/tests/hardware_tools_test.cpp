/*
 * hardware_tools_test.cpp - 模拟 BLE、RTT、多探针保留和驱动故障
 *
 * 必须同时禁用真实设备并启用驱动模拟。所有设置均在临时目录。
 */
#include "ui_state.h"
#include "ui/hardware_tools.h"
#include "ui/controls.h"
#include "ui/sidebar.h"
#include "ui/main_window.h"
#include <QComboBox>
#include "session/session_store.h"
#include "transport/hardware_link.h"
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QSettings>
#include <QSlider>
#include <QStatusBar>
#include <QTableWidget>
#include <QtTest>

namespace {
/**
 * bleFields() - 模拟 BLE UART 连接参数
 *
 * Return: 包含通知及写入特征的独立参数。
 */
QVariantMap bleFields()
{
    return {{"net_proto", "BLE"}, {"ble_address", "02:00:00:00:00:01"},
            {"ble_service_uuid", "FFF0"}, {"ble_write_uuid", "FFF2"},
            {"ble_notify_uuid", "FFF1"}, {"ble_write_mode", "Write NR"}};
}

/**
 * rttFields() - 模拟 RTT 探针连接参数
 * @serial: 指定序列号，空串为自动
 *
 * Return: 使用 SWD、通道一的独立参数。
 */
QVariantMap rttFields(const QString &serial)
{
    return {{"net_proto", "RTT"}, {"rtt_probe", serial}, {"rtt_channel", 1},
            {"rtt_interface", "SWD"}, {"rtt_device", "Cortex-M4"}, {"rtt_speed", "4000 kHz"}};
}

/**
 * action() - 定位工具按钮
 * @window: 工具窗口
 * @key: 翻译键
 *
 * Return: 窗口持有的按钮或空指针。
 */
QPushButton *action(QWidget *window, const QString &key)
{
    for (auto *item : window->findChildren<QPushButton *>())
        if (item->property("ui_key") == key)
            return item;
    return nullptr;
}
}

class HardwareToolsTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 强制模拟环境并固定截图风格
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qputenv("COMMTOOL_SIMULATE_HARDWARE", "1");
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    }

    /**
     * cleanup() - 等待隔离进程正常交还模拟端点
     */
    void cleanup()
    {
        qunsetenv("COMMTOOL_HARDWARE_CASE");
        QTRY_VERIFY_WITH_TIMEOUT(qApp->findChildren<HardwareWorker *>().isEmpty(), 5000);
    }

    /**
     * dialogs() - 验证模拟发现、广告合并、筛选、选择、器件列与下拉探针
     */
    void dialogs()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("devices.ini"), QSettings::IniFormat);
        SessionStore sessions;
        QWidget parent;
        parent.setAttribute(Qt::WA_DontShowOnScreen);
        HardwareTools tools(&parent, settings, sessions);
        QSignalSpy selection(&tools, &HardwareTools::fieldsSelected);
        QSignalSpy probes(&tools, &HardwareTools::probesReady);
        QSignalSpy events(&tools, &HardwareTools::message);
        tools.showBle();
        tools.showRtt();
        auto *ble = parent.findChild<QDialog *>("BleScanDialog");
        auto *rtt = parent.findChild<QDialog *>("RttDeviceDialog");
        QVERIFY(ble && rtt);
        auto *table = ble->findChild<QTableWidget *>("BleScanTable");
        auto *devices = rtt->findChild<QTableView *>("RttDeviceTable");
        QVERIFY(table && devices);
        QTRY_VERIFY_WITH_TIMEOUT(table->rowCount() == 3 || !events.isEmpty(), 8000);
        QVERIFY2(events.isEmpty(), events.isEmpty() ? "" : qPrintable(events.first().first().toString()));
        QTRY_COMPARE(devices->model()->rowCount(), 2);
        QCOMPARE(probes.size(), 1);
        QCOMPARE(probes.first().first().toStringList(), QStringList({"920000001", "920000002"}));
        QVERIFY(table->isRowHidden(2));
        const auto root = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        if (!root.isEmpty()) {
            QVERIFY(QDir().mkpath(root));
            QTest::qWait(200);
            QVERIFY(captureUiState(ble, QDir(root).filePath("ble-scan.png")));
            QVERIFY(captureUiState(rtt, QDir(root).filePath("rtt-device.png")));
        }
        ble->showMinimized();
        QCoreApplication::processEvents();
        QVERIFY(action(ble, "ble_scan_halt")->isEnabled());
        ble->showNormal();
        table->selectRow(0);
        auto *detail = ble->findChild<QPlainTextEdit *>("BleAdvDetail");
        QVERIFY(detail->toPlainText().contains("Apple"));
        QVERIFY(detail->toPlainText().contains("AA BB"));
        for (const auto &language : {"en", "zh_tw", "zh"}) {
            setUiLanguage(language);
            tools.refresh();
            QCOMPARE(ble->windowTitle(), trKey("ble_scan_title"));
            QCOMPARE(rtt->windowTitle(), trKey("rtt_dev_title"));
            QCOMPARE(devices->model()->headerData(0, Qt::Horizontal).toString(), trKey("rtt_dev_col_vendor"));
            QCOMPARE(table->horizontalHeaderItem(1)->text(), trKey("ble_col_name"));
            QCOMPARE(ble->findChild<QCheckBox *>("ble_filt_has_mfr")->text(), trKey("ble_filt_has_mfr"));
            QVERIFY(detail->toPlainText().contains(trKey("ble_adv_mfr")));
            QVERIFY(detail->toPlainText().contains(trKey("ble_adv_conn_yes")));
            if (!root.isEmpty() && qEnvironmentVariableIntValue("COMMTOOL_CAPTURE_TRANSLATIONS")) {
                QTest::qWait(120);
                QVERIFY(captureUiState(ble, QDir(root).filePath(QString("ble-scan-%1.png").arg(language))));
                QVERIFY(captureUiState(rtt, QDir(root).filePath(QString("rtt-device-%1.png").arg(language))));
            }
        }
        for (const auto *key : {"ble_scan_filter", "ble_scan_rssi_filter"}) {
            auto *button = action(ble, key);
            auto *popup = ble->findChild<QDialog *>(QString(key) == "ble_scan_filter" ? "BleFilterPopup" : "BleRssiPopup");
            QVERIFY(button && popup);
            popup->setAttribute(Qt::WA_DontShowOnScreen);
            button->click();
            QVERIFY(popup->isVisible());
            auto *close = popup->findChild<QPushButton *>("BlePopupClose");
            QVERIFY(close);
            close->click();
            QVERIFY(!popup->isVisible());
            button->click();
            QVERIFY(popup->isVisible());
            button->click();
            QVERIFY(!popup->isVisible());
        }
        auto *search = ble->findChild<QLineEdit *>("SnipSearch");
        QVERIFY(search->isClearButtonEnabled());
        search->setText("180f");
        QVERIFY(table->isRowHidden(0));
        QVERIFY(!table->isRowHidden(1));
        search->clear();
        ble->findChild<QAbstractButton *>("ble_scan_rssi_filter")->setChecked(true);
        ble->findChild<QSlider *>("BleRssiSlider")->setValue(-70);
        QVERIFY(table->isRowHidden(1));
        QCOMPARE(settings.value("ble_rssi_min").toInt(), -70);
        QCOMPARE(ble->findChild<QLabel *>("BleRssiValue")->text(), QString("▂▄  -70 dBm"));
        table->selectRow(0);
        action(ble, "ble_scan_use")->click();
        QCOMPARE(selection.size(), 1);
        QVERIFY(!action(ble, "ble_scan_halt")->isEnabled());
        QCOMPARE(selection.first().at(1).toMap().value("ble_name").toString(), "UART Demo");
        QCOMPARE(selection.first().at(1).toMap().value("ble_address").toString(), "02:00:00:00:00:01");
        rtt->findChild<QLineEdit *>("SnipSearch")->setText("st m7");
        QCOMPARE(devices->model()->rowCount(), 1);
        QCOMPARE(devices->model()->index(0, 3).data().toString(), "2 MB");
        devices->selectRow(0);
        action(rtt, "rtt_dev_use")->click();
        QCOMPARE(selection.size(), 2);
        QCOMPARE(selection.last().at(1).toMap().value("rtt_device").toString(), "STM32H743ZI");
        tools.refreshProbes();
        QTRY_COMPARE(probes.size(), 2);
        tools.stopAll();
    }

    /**
     * hardwareSidebar() - 验证完整器件目录仅显示在选择窗口以及 BLE 手动交换
     */
    void hardwareSidebar()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("sidebar.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        auto *side = window.findChild<SideBar *>();
        QVERIFY(side);
        auto *devices = side->findChild<QComboBox *>("cb_rtt_device");
        QVERIFY(devices);
        const int favorites = devices->count();
        QVERIFY(favorites > 2 && favorites < 100);
        side->setFields(rttFields({}));
        emit side->hardwareRequested("rtt_device");
        auto *table = window.findChild<QTableView *>("RttDeviceTable");
        QVERIFY(table);
        QTRY_COMPARE(table->model()->rowCount(), 2);
        QCOMPARE(devices->count(), favorites);
        QCOMPARE(devices->currentText(), QString("Cortex-M4"));
        QVERIFY(devices->findText("STM32H743ZI") < 0);
#ifdef Q_OS_WIN
        side->setFields(bleFields());
        QPushButton *swap = nullptr;
        for (auto *button : side->findChildren<QPushButton *>())
            if (button->property("tr_text") == "ble_swap")
                swap = button;
        QVERIFY(swap);
        swap->click();
        const auto fields = side->fields();
        QCOMPARE(fields.value("ble_profile").toString(), QString("custom"));
        QCOMPARE(fields.value("ble_write_uuid").toString().toLower(), QString("fff1"));
        QCOMPARE(fields.value("ble_notify_uuid").toString().toLower(), QString("fff2"));
#endif
    }

    /**
     * rttStatus() - 验证探针已连接但控制块尚未出现时的状态栏和自动选择
     */
    void rttStatus()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("status.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        auto *sessions = window.findChild<SessionStore *>();
        QVERIFY(sessions);
        qputenv("COMMTOOL_HARDWARE_CASE", "wait");
        sessions->current().protocol = "RTT";
        sessions->current().fields = rttFields({});
        sessions->openLink();
        QTRY_VERIFY_WITH_TIMEOUT(sessions->current().open, 8000);
        QVERIFY(!sessions->current().lines.value("rtt_ready", true).toBool());
        const auto text = trKey("rtt_waiting_cb").replace("{dev}", "Cortex-M4");
        bool found = false;
        for (auto *label : window.statusBar()->findChildren<QLabel *>())
            found |= label->text() == text;
        QVERIFY(found);
        QVERIFY(window.findChild<SideBar *>()->fields().value("rtt_probe").toString().isEmpty());
        sessions->closeLink();
        QVERIFY(sessions->current().lines.isEmpty());
    }

    /**
     * fragmentedBle() - 检查 BLE 按 MTU 分片、通知返回和队列限额
     */
    void fragmentedBle()
    {
        HardwareLink link;
        QSignalSpy up(&link, &Link::connected);
        QSignalSpy failed(&link, &Link::failed);
        QByteArray output;
        int packets = 0;
        connect(&link, &Link::received, this, [&](const QByteArray &data) { output += data; ++packets; });
        link.start(bleFields());
        QTRY_VERIFY_WITH_TIMEOUT(!up.isEmpty() || !failed.isEmpty(), 8000);
        QVERIFY2(failed.isEmpty(), failed.isEmpty() ? "" : qPrintable(failed.first().first().toString()));
        const auto input = QByteArray::fromHex("00ff0d0a").repeated(34);
        QVERIFY(link.send(input, {}, nullptr));
        QVERIFY(!link.send(QByteArray(256 * 1024, 'x'), {}, nullptr));
        QTRY_COMPARE(output, input);
        QCOMPARE(packets, 7);
        link.stop();
        QVERIFY(!link.send(input, {}, nullptr));
    }

    /**
     * probes() - 自动识别、多探针并发、前导零互斥、短写与异步收尾
     */
    void probes()
    {
        HardwareLink first, second, same;
        QSignalSpy identified(&first, &Link::linesChanged);
        QSignalSpy up(&second, &Link::connected);
        QSignalSpy blocked(&same, &Link::failed);
        QSignalSpy acquired(&same, &Link::connected);
        qputenv("COMMTOOL_HARDWARE_CASE", "slow-close");
        first.start(rttFields({}));
        QTRY_COMPARE(identified.size(), 2);
        QVERIFY(!identified.first().first().toMap().value("rtt_ready").toBool());
        QVERIFY(identified.last().first().toMap().value("rtt_ready").toBool());
        QCOMPARE(identified.first().first().toMap().value("rtt_probe").toString(), "920000001");
        qunsetenv("COMMTOOL_HARDWARE_CASE");
        second.start(rttFields("920000002"));
        QTRY_COMPARE(up.size(), 1);
        same.start(rttFields("0920000001"));
        QCOMPARE(blocked.size(), 1);
        QCOMPARE(blocked.last().first().toString(), "rtt_err_busy");
        const auto input = QByteArray::fromHex("00ff0102").repeated(200);
        QByteArray output;
        connect(&first, &Link::received, this, [&](const QByteArray &data) { output += data; });
        QVERIFY(first.send(input, {}, nullptr));
        QTRY_COMPARE(output, input);
        QElapsedTimer elapsed;
        elapsed.start();
        first.stop();
        QVERIFY(elapsed.elapsed() < 150);
        same.start(rttFields("920000001"));
        QCOMPARE(blocked.size(), 2);
        QTRY_COMPARE(qApp->findChildren<HardwareWorker *>().size(), 1);
        same.start(rttFields("920000001"));
        QTRY_COMPARE(acquired.size(), 1);
        same.stop();
        second.stop();
    }

    /**
     * sessionRouting() - 自动探针断开重连仍保持自动选择，并隔离后台 BLE 与前台视图
     */
    void sessionRouting()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("routing.ini"), QSettings::IniFormat);
        SessionStore sessions;
        QWidget owner;
        owner.setAttribute(Qt::WA_DontShowOnScreen);
        HardwareTools tools(&owner, settings, sessions);
        qputenv("COMMTOOL_HARDWARE_CASE", "drop");
        sessions.current().protocol = "RTT";
        sessions.current().fields = rttFields({});
        sessions.openLink();
        QTRY_VERIFY_WITH_TIMEOUT(sessions.current().open, 8000);
        QVERIFY(sessions.current().fields.value("rtt_probe").toString().isEmpty());
        const auto serial = sessions.current().lines.value("rtt_probe").toString();
        QVERIFY(!serial.isEmpty());
        const auto initial = sessions.current().generation;
        qunsetenv("COMMTOOL_HARDWARE_CASE");
        QVERIFY(sessions.sendBytes("drop").isEmpty());
        QTRY_VERIFY(sessions.current().retryMs > 0);
        QCOMPARE(sessions.add(), 1);
        sessions.current().protocol = "BLE";
        sessions.current().fields = bleFields();
        sessions.openLink();
        QTRY_VERIFY_WITH_TIMEOUT(sessions.current().open, 8000);
        QVERIFY(settings.value("ble_last_connect").toString().contains("02:00:00:00:00:01"));
        QTRY_VERIFY_WITH_TIMEOUT(sessions.at(0).open, 10000);
        QVERIFY(initial != sessions.at(0).generation);
        QVERIFY(sessions.at(0).fields.value("rtt_probe").toString().isEmpty());
        QCOMPARE(sessions.at(0).lines.value("rtt_probe").toString(), serial);
        QTRY_VERIFY(sessions.at(0).lines.value("rtt_ready").toBool());
        QVERIFY(sessions.sendBytesAt(0, "rtt").isEmpty());
        QVERIFY(sessions.sendBytes("ble").isEmpty());
        QTRY_COMPARE(sessions.at(0).rxBytes, 3);
        QTRY_COMPARE(sessions.at(1).rxBytes, 3);
        QCOMPARE(sessions.at(0).frames.constLast().data, QByteArray("rtt"));
        QCOMPARE(sessions.at(1).frames.constLast().data, QByteArray("ble"));
        sessions.closeLink();
        QVERIFY(sessions.select(0));
        sessions.closeLink();
        QVERIFY(!sessions.current().generation);
    }

    /**
     * retryProbe() - 另一会话刷新最近探针也不能改变掉线会话的自动重连目标
     */
    void retryProbe()
    {
        SessionStore sessions;
        qputenv("COMMTOOL_HARDWARE_CASE", "drop");
        sessions.current().protocol = "RTT";
        sessions.current().fields = rttFields({});
        sessions.openLink();
        QTRY_VERIFY_WITH_TIMEOUT(sessions.current().open, 8000);
        const auto first = sessions.current().lines.value("rtt_probe").toString();
        QVERIFY(!first.isEmpty());
        const auto other = first == "920000001" ? QString("920000002") : QString("920000001");
        qunsetenv("COMMTOOL_HARDWARE_CASE");
        sessions.setClosePending(0, true);
        QVERIFY(sessions.sendBytes("drop").isEmpty());
        QTRY_VERIFY(sessions.current().retryMs > 0);
        QCOMPARE(sessions.add(), 1);
        sessions.current().protocol = "RTT";
        sessions.current().fields = rttFields(other);
        sessions.openLink();
        QTRY_VERIFY_WITH_TIMEOUT(sessions.current().open, 8000);
        QCOMPARE(sessions.current().lines.value("rtt_probe").toString(), other);
        sessions.closeLink();
        QTRY_VERIFY_WITH_TIMEOUT(qApp->findChildren<HardwareWorker *>().isEmpty(), 5000);
        sessions.setClosePending(0, false);
        QTRY_VERIFY_WITH_TIMEOUT(sessions.at(0).open, 8000);
        QCOMPARE(sessions.at(0).lines.value("rtt_probe").toString(), first);
        QVERIFY(sessions.at(0).fields.value("rtt_probe").toString().isEmpty());
        QVERIFY(sessions.select(0));
        sessions.closeLink();
        QVERIFY(sessions.current().retryProbe.isEmpty());
    }

    /**
     * recovery_data() - 注入错误、模拟离线与超时场景
     */
    void recovery_data()
    {
        QTest::addColumn<QByteArray>("scenario");
        QTest::addColumn<QVariantMap>("fields");
        QTest::addColumn<QString>("error");
        for (const auto key : {"ble_write_uuid", "ble_notify_uuid"}) {
            auto empty = bleFields();
            empty[key] = "";
            QTest::newRow(key) << QByteArray() << empty << QString("ble_err_bad_uuid");
        }
        auto bad = rttFields({});
        bad["rtt_address"] = "bad input";
        QTest::newRow("address") << QByteArray() << bad << QString("rtt_err_bad_address");
        QTest::newRow("off") << QByteArray("off") << bleFields() << QString("ble_err_bt_off");
        QTest::newRow("drop") << QByteArray("drop") << bleFields() << QString("ble_err_gone");
        QTest::newRow("legacy") << QByteArray("legacy-dll") << rttFields({}) << QString("rtt_err_attach_only");
        QTest::newRow("stuck") << QByteArray("hang") << rttFields({}) << QString("rtt_err_timeout");
        QTest::newRow("exit") << QByteArray("exit") << rttFields({}) << QString("rtt_err_timeout");
    }

    /**
     * recovery() - 错误仅报告一次，超时和异常退出不保留会话
     */
    void recovery()
    {
        QFETCH(QByteArray, scenario);
        QFETCH(QVariantMap, fields);
        QFETCH(QString, error);
        qputenv("COMMTOOL_HARDWARE_CASE", scenario);
        HardwareLink link;
        QSignalSpy up(&link, &Link::connected);
        QSignalSpy failed(&link, &Link::failed);
        link.start(fields);
        if (scenario == "drop") {
            QTRY_COMPARE(up.size(), 1);
            QVERIFY(link.send("test", {}, nullptr));
        }
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 8000);
        QCOMPARE(failed.first().first().toString(), error);
        QVERIFY(!link.send("blocked", {}, nullptr));
        link.stop();
    }

    /**
     * notices() - 控制块出现滞后及缺少下行通道均不导致连接丢失
     */
    void notices()
    {
        for (const auto &scenario : {"wait", "receive"}) {
            qputenv("COMMTOOL_HARDWARE_CASE", scenario);
            HardwareLink link;
            QSignalSpy up(&link, &Link::connected);
            QSignalSpy warning(&link, &Link::warning);
            QSignalSpy failed(&link, &Link::failed);
            QSignalSpy received(&link, &Link::received);
            link.start(rttFields("920000001"));
            QTRY_COMPARE(up.size(), 1);
            if (QByteArray(scenario) == "receive")
                QVERIFY(link.send("test", {}, nullptr));
            QTRY_COMPARE(warning.size(), 1);
            if (QByteArray(scenario) == "receive")
                QTRY_COMPARE(received.size(), 1);
            else
                QCOMPARE(warning.first().first().toString(), "rtt_notice_waiting_cb");
            QCOMPARE(failed.size(), 0);
            link.stop();
            QTRY_VERIFY(qApp->findChildren<HardwareWorker *>().isEmpty());
        }
    }
};

QTEST_MAIN(HardwareToolsTest)
#include "hardware_tools_test.moc"
