/*
 * dashboard_tools_test.cpp - 仪表盘、面板资源、结构化文件和回放的隔离回归
 *
 * 仅使用临时设置与内存 Virtual 会话，不枚举系统设备。
 */
#include "ui_state.h"
#include "ui/dashboard_tools.h"
#include "ui/device_center.h"
#include "ui/frame_tools.h"
#include "ui/main_window.h"
#include "ui/plot_tools.h"
#include "project/registers.h"
#include "modbus/modbus_engine.h"
#include "ui/structured_tools.h"
#include "session/session_store.h"
#include "ui/controls.h"
#include <QApplication>
#include <QFrame>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QLabel>
#include <QProcess>
#include <QSettings>
#include <QTableView>
#include "ui/reply_tools.h"
#include "ui/modbus_tools.h"
#include <QTcpServer>
#include <QTcpSocket>
#include <QUdpSocket>
#include <QSpinBox>
#include <QComboBox>
#include <QtTest>

namespace {
/**
 * button() - 以当前语言键查找工具按钮
 * @dialog: 所属工具窗口
 * @key: 按钮翻译键
 *
 * Return: 窗口持有的按钮，缺失返回空指针。
 */
QPushButton *button(QWidget &dialog, const QString &key)
{
    for (auto *item : dialog.findChildren<QPushButton *>())
        if (item->property("ui_key") == key)
            return item;
    return nullptr;
}
}

class DashboardToolsTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 固定测试平台风格，禁用设备探测
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qputenv("COMMTOOL_SIMULATE_HARDWARE", "1");
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        qApp->setWindowIcon(QIcon(":/icon.ico"));
    }

    /**
     * dialogs() - 保存原版初始尺寸截图，校验工具窗口翻译和重开
     */
    void dialogs()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("ui.ini"), QSettings::IniFormat);
        SessionStore sessions;
        QWidget owner;
        owner.setAttribute(Qt::WA_DontShowOnScreen);
        DashboardTools dash(&owner, settings, sessions);
        StructuredTools data(&owner, settings, sessions);
        dash.showDialog();
        data.showDialog();
        QCOMPARE(dash.size(), QSize(820, 520));
        QCOMPARE(data.size(), QSize(1050, 620));
        const auto root = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        if (!root.isEmpty()) {
            QVERIFY(QDir().mkpath(root));
            QTest::qWait(200);
            QVERIFY(captureUiState(&dash, QDir(root).filePath("dashboard.png")));
            QVERIFY(captureUiState(&data, QDir(root).filePath("structured.png")));
        }
        for (const auto &language : {"en", "zh_tw", "zh"}) {
            setUiLanguage(language);
            dash.refresh();
            data.refresh();
            QCOMPARE(dash.windowTitle(), trKey("dash_title"));
            QCOMPARE(data.windowTitle(), trKey("structured_title"));
        }
        dash.stopAll();
        data.stopAll();
        QVERIFY(!dash.isVisible() && !data.isVisible());
    }

    /**
     * parseErrors() - 错误浮层不覆盖固定帮助，加载旧配置时静默，纠正输入立即清除
     */
    void parseErrors()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("errors.ini"), QSettings::IniFormat);
        SessionStore sessions;
        QWidget owner;
        owner.setAttribute(Qt::WA_DontShowOnScreen);
        DashboardTools dash(&owner, settings, sessions);
        dash.showDialog();
        auto *mode = dash.findChild<QComboBox *>("DashMode");
        auto *regex = dash.findChild<QLineEdit *>("DashRegex");
        auto *header = dash.findChild<QLineEdit *>("DashHeader");
        auto *fields = dash.findChild<QLineEdit *>("DashFields");
        auto *error = dash.findChild<QLabel *>("DashError");
        auto *hint = dash.findChild<QLabel *>("MsHint");
        QVERIFY(mode && regex && header && fields && error && hint);
        regex->setText("(");
        mode->setCurrentIndex(1);
        QVERIFY(error->isVisible());
        QCOMPARE(error->text(), trKey("plot_regex_bad"));
        QCOMPARE(hint->text(), trKey("dash_hint"));
        dash.reload();
        QVERIFY(error->isHidden());
        header->setText("zz");
        fields->setText("|");
        mode->setCurrentIndex(2);
        QVERIFY(error->isVisible());
        QCOMPARE(error->text(), trKey("plot_header_bad"));
        header->setText("AA");
        emit header->editingFinished();
        QCOMPARE(error->text(), trKey("plot_fields_bad"));
        fields->setText("1:u8");
        emit fields->editingFinished();
        QVERIFY(error->isHidden());
        QCOMPARE(hint->text(), trKey("dash_hint"));
    }

    /**
     * panels() - 保留活动面板及动作，校验单边、无效和缺省量程
     */
    void panels()
    {
        const auto limits = Dashboard::thresholds("a:~30:V,b:-10~:A,c:bad~5:W,d:3~3");
        QCOMPARE(limits.value("a").ratio(15), .5);
        QVERIFY(!limits.value("a").alarm(-50));
        QVERIFY(limits.value("a").alarm(31));
        QCOMPARE(limits.value("b").ratio(-5), .5);
        QCOMPARE(limits.value("c").unit, "W");
        QCOMPARE(limits.value("c").ratio(75), .75);
        QCOMPARE(limits.value("d").ratio(3), 0.);
        QTemporaryDir temp;
        QSettings settings(temp.filePath("panels.ini"), QSettings::IniFormat);
        settings.setValue("operator_panel_active", "p2");
        settings.setValue("operator_panels", R"([{"id":"p1"},{"id":"p2","dashboard":{"dash_widget":"led","other":1},"actions":[{"send":"test"}]}])");
        SessionStore sessions;
        QSignalSpy spy(&sessions, &SessionStore::traffic);
        QWidget owner;
        DashboardTools dash(&owner, settings, sessions);
        auto *kind = dash.findChild<QComboBox *>("DashWidget");
        QCOMPARE(kind->currentIndex(), 2);
        kind->setCurrentIndex(1);
        const auto panels = QJsonDocument::fromJson(settings.value("operator_panels").toByteArray()).array();
        QCOMPARE(panels.size(), 2);
        QCOMPARE(panels.at(0)["id"].toString(), "p1");
        QCOMPARE(panels.at(1)["dashboard"]["dash_widget"].toString(), "gauge");
        QCOMPARE(panels.at(1)["dashboard"]["other"].toInt(), 1);
        QCOMPARE(panels.at(1)["actions"][0]["send"].toString(), "test");
        QCOMPARE(settings.value("operator_panel_active").toString(), "p2");
        QCOMPARE(spy.count(), 0);
    }

    /**
     * channels() - 校验跨块、暂停、视图切换、通道上限和后台隔离
     */
    void channels()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("channels.ini"), QSettings::IniFormat);
        settings.setValue("dash_thresholds", "CH1:0~10:V");
        settings.setValue("device_dash_tags", R"(["电流"])");
        SessionStore sessions;
        QVERIFY(sessions.openVirtual(false));
        QWidget owner;
        owner.setAttribute(Qt::WA_DontShowOnScreen);
        DashboardTools dash(&owner, settings, sessions);
        dash.showDialog();
        const auto id = sessions.current().id;
        QCOMPARE(sessions.inject("1"), 1);
        QCOMPARE(sessions.inject("2\n"), 2);
        QTRY_VERIFY(dash.findChild<QLabel *>("DashVal"));
        auto *value = dash.findChild<QLabel *>("DashVal");
        QTRY_COMPARE(value->text(), "12");
        QCOMPARE(dash.findChild<QLabel *>("DashUnit")->text(), "V");
        QVERIFY(dash.findChild<QFrame *>("DashTile")->property("state").toString().startsWith("alert"));
        auto *kind = dash.findChild<QComboBox *>("DashWidget");
        for (int i : {1, 2, 3, 0}) {
            kind->setCurrentIndex(i);
            QVERIFY(!dash.grab().isNull());
            QCOMPARE(value->text(), "12");
        }
        QCOMPARE(sessions.inject("3"), 1);
        QTRY_COMPARE(sessions.current().rxPackets, 3);
        button(dash, "plot_pause")->click();
        button(dash, "plot_resume")->click();
        QCOMPARE(sessions.inject("4\n"), 2);
        QTRY_COMPARE(value->text(), "4");
        dash.samples("background", {{"CH1", 77}, {"CH2", 42}});
        dash.named(id, {QVariantMap{{"tag", "other"}, {"value", 11}}});
        QCOMPARE(dash.findChildren<QFrame *>("DashTile").size(), 1);
        dash.named(id, {QVariantMap{{"tag", "电流"}, {"value", 11.5}, {"unit", "A"}, {"level", "warn"}}});
        QTRY_COMPARE(dash.findChildren<QFrame *>("DashTile").size(), 2);
        QTRY_COMPARE(dash.findChildren<QFrame *>("DashTile").last()->property("state").toString(), "warn");
        button(dash, "plot_clear")->click();
        QCOMPARE(sessions.inject(QByteArray("9,").repeated(100) + "\n"), 201);
        QTRY_COMPARE(dash.findChildren<QFrame *>("DashTile").size(), 64);
        settings.setValue("dash_mode", 2);
        settings.setValue("dash_header", "AA");
        settings.setValue("dash_fields", "test=1:u16le");
        dash.reload();
        QCOMPARE(sessions.inject(QByteArray::fromHex("aa0501")), 3);
        QTRY_VERIFY(dash.findChild<QLabel *>("DashVal"));
        QTRY_COMPARE(dash.findChild<QLabel *>("DashVal")->text(), "261");
        settings.setValue("dash_mode", 1);
        settings.setValue("dash_regex", R"(电压=(\d+))");
        dash.reload();
        const auto bytes = QString("电压=42\n").toUtf8();
        sessions.inject(bytes.left(2));
        sessions.inject(bytes.mid(2));
        QTRY_VERIFY(dash.findChild<QLabel *>("DashVal"));
        QTRY_COMPARE(dash.findChild<QLabel *>("DashVal")->text(), "42");
    }

    /**
     * files() - CSV 和 Excel 导出处理时间精度、空值、换行、引号及失败回滚
     */
    void files()
    {
        QTemporaryDir temp;
        const auto path = temp.filePath("记录.csv");
        auto first = Structured::Row::fromMap({{"timestamp", 10.123456}, {"tag", "=a,\"b\"\n中文"},
            {"value", 1.123456789123}, {"address", 6}, {"display_address", 7}, {"level", "alarm"}});
        auto second = Structured::Row::fromMap({{"timestamp", 9.}, {"tag", "b"}, {"value", qQNaN()}});
        QList<Structured::Row> rows{first, second};
        QVERIFY(Structured::save(path, rows, {0, 1}).isEmpty());
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readLine(), QByteArray("\xef\xbb\xbftimestamp,source,tag,value,unit,raw,slave,function,address,display_address,level\r\n"));
        file.close();
        bool truncated;
        QVERIFY(Structured::load(path, rows, truncated).isEmpty());
        QVERIFY(!truncated);
        QCOMPARE(rows.size(), 2);
        QVERIFY(rows.first().value.toString().isEmpty());
        QCOMPARE(rows.last().timestamp, first.timestamp);
        QCOMPARE(rows.last().value.toDouble(), first.value.toDouble());
        QCOMPARE(rows.last().tag, first.tag);
        QCOMPARE(rows.last().displayAddress.toInt(), 7);
        QCOMPARE(rows.last().level, "alarm");
        QVERIFY(!Structured::save(temp.path(), rows, {1}).isEmpty());
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("timestamp,tag,value\n9,\"bad\n");
        file.close();
        QVERIFY(!Structured::load(path, rows, truncated).isEmpty());
        QCOMPARE(rows.size(), 2);
        if (!qEnvironmentVariableIsEmpty("COMMTOOL_TEST_XLSX")) {
            const auto excel = temp.filePath("记录.xlsx");
            const auto error = Structured::save(excel, rows, {1});
            QVERIFY2(error.isEmpty(), qPrintable(error));
            QFile book(excel);
            QVERIFY(book.open(QIODevice::ReadOnly));
            const auto original = book.readAll();
            QVERIFY(original.startsWith("PK"));
            book.close();
            auto oversized = first;
            oversized.tag = QString(32768, 'x');
            QVERIFY(Structured::save(excel, {oversized}, {0}).contains("32767"));
            QVERIFY(book.open(QIODevice::ReadOnly));
            QCOMPARE(book.readAll(), original);
            book.close();
            QProcess reader;
#ifdef Q_OS_WIN
            const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python");
#else
            const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python3");
#endif
            reader.start(python, {"-I", "-B", "-X", "utf8", "-c",
                                  "from openpyxl import load_workbook\n"
                                  "import sys\n"
                                  "sheet=load_workbook(sys.argv[1])['Samples']\n"
                                  "assert sheet.max_row == 2 and sheet.max_column == 11\n"
                                  "assert sheet['C2'].data_type == 's' and sheet['C2'].value == sys.argv[2]\n"
                                  "assert sheet['K2'].value == 'alarm' and sheet['D2'].data_type == 'n'",
                                  excel, first.tag});
            QVERIFY(reader.waitForFinished(30000));
            QVERIFY2(reader.exitCode() == 0, reader.readAllStandardError().constData());
        }
    }

    /**
     * historyLimit() - 仅显示末 5000 条，查询和导出仍能访问完整历史
     */
    void historyLimit()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("history.ini"), QSettings::IniFormat);
        SessionStore sessions;
        QWidget owner;
        owner.setAttribute(Qt::WA_DontShowOnScreen);
        StructuredTools data(&owner, settings, sessions);
        data.showDialog();
        button(data, "structured_start")->click();
        data.hide();
        QList<Structured::Row> rows;
        QList<int> indexes;
        QVariantList batch;
        for (int i = 0; i < 5003; ++i) {
            const QVariantMap row{{"tag", "通道"}, {"value", i}, {"timestamp", 1000. + i}};
            rows.append(Structured::Row::fromMap(row));
            indexes.append(i);
            batch.append(row);
        }
        data.samples(sessions.current().id, batch);
        data.showDialog();
        button(data, "structured_stop")->click();
        auto *table = data.findChild<QTableView *>("StructuredTable");
        QCOMPARE(table->model()->rowCount(), 5000);
        QCOMPARE(table->model()->index(0, 3).data().toString(), "3");
        QCOMPARE(table->model()->index(4999, 3).data().toString(), "5002");
        data.findChild<QLineEdit *>("StructuredSearch")->setText("0");
        QTRY_COMPARE(table->model()->index(0, 3).data().toString(), "0");
        const auto path = temp.filePath("history.csv");
        QVERIFY(Structured::save(path, rows, indexes).isEmpty());
        rows.clear();
        bool truncated;
        QVERIFY(Structured::load(path, rows, truncated).isEmpty());
        QCOMPARE(rows.size(), 5003);
        QCOMPARE(rows.first().value.toInt(), 0);
    }

    /**
     * recordingReconnect() - 同一目标重连后继续采样，用户停录后不得自动重启
     */
    void recordingReconnect()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("reconnect.ini"), QSettings::IniFormat);
        settings.setValue("frame_rules", "AA | A=1:u8");
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto *sessions = window.findChild<SessionStore *>();
        auto *data = window.findChild<StructuredTools *>();
        QVERIFY(data && sessions && sessions->openVirtual(false));
        data->showDialog();
        button(*data, "structured_start")->click();
        auto *table = data->findChild<QTableView *>("StructuredTable");
        QVERIFY(table);
        const auto id = sessions->current().id;
        sessions->inject(QByteArray::fromHex("aa01"));
        QTRY_COMPARE(table->model()->rowCount(), 1);
        QVERIFY(sessions->simulateDrop("lost"));
        QTRY_VERIFY(sessions->current().open);
        QCOMPARE(sessions->current().id, id);
        QVERIFY(data->recording());
        sessions->inject(QByteArray::fromHex("aa02"));
        QTRY_COMPARE(table->model()->rowCount(), 2);
        QCOMPARE(table->model()->index(1, 3).data().toInt(), 2);
        QVERIFY(sessions->simulateDrop("lost"));
        button(*data, "structured_stop")->click();
        QTRY_VERIFY(sessions->current().open);
        QVERIFY(!data->recording());
    }

    /**
     * registerBom() - 导出再导入时保持禁用，外部文件的地址首列也可带 BOM
     */
    void registerBom()
    {
        QTemporaryDir temp;
        QFile file(temp.filePath("registers.csv"));
        QVariantList rows;
        QVERIFY(Registers::writeCsv(file.fileName(), {QVariantMap{{"enabled", false}, {"address", 42}}}).isEmpty());
        QVERIFY(Registers::readCsv(file.fileName(), rows).isEmpty());
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().toMap().value("address").toInt(), 42);
        QCOMPARE(rows.first().toMap().value("enabled"), QVariant(false));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("\xef\xbb\xbf" "address,enabled\r\n65535,False\r\n");
        file.close();
        QVERIFY(Registers::readCsv(file.fileName(), rows).isEmpty());
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().toMap().value("address").toInt(), 65535);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("\xef\xbb\xbf" "display_address,addr_base,enabled\r\n65536,1,False\r\n");
        file.close();
        QVERIFY(Registers::readCsv(file.fileName(), rows).isEmpty());
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().toMap().value("address").toInt(), 65535);
        QCOMPARE(rows.first().toMap().value("enabled"), QVariant(false));
    }

    /**
     * plotPeers() - 两个 TCP 客户端交错分行，波形和仪表盘不得拼接不同来源
     */
    void plotPeers()
    {
        QTemporaryDir temp;
        QSettings ini(temp.filePath("peers.ini"), QSettings::IniFormat);
        MainWindow w(ini);
        w.setAttribute(Qt::WA_DontShowOnScreen);
        w.show();
        auto *s = w.findChild<SessionStore *>();
        auto *p = w.findChild<PlotTools *>();
        auto *d = w.findChild<DashboardTools *>();
        QVERIFY(s && p && d);
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
        const auto port = probe.serverPort();
        probe.close();
        s->current().protocol = "TCP Server";
        s->current().fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", port}};
        s->openLink();
        QTRY_VERIFY(s->current().open);
        p->showDialog();
        d->showDialog();
        QTcpSocket a, b;
        a.connectToHost(QHostAddress::LocalHost, port);
        b.connectToHost(QHostAddress::LocalHost, port);
        QTRY_COMPARE(s->current().peers.size(), 2);
        QCOMPARE(a.write("12"), 2);
        QTRY_COMPARE(s->current().rxBytes, 2u);
        QCOMPARE(b.write("34,7\n"), 5);
        QTRY_COMPARE(s->current().rxBytes, 7u);
        QCOMPARE(a.write("56,8\n"), 5);
        QTRY_COMPARE(s->current().rxBytes, 12u);
        QFile csv(temp.filePath("peers.csv"));
        QVERIFY(p->exportCsv(csv.fileName()) && csv.open(QIODevice::ReadOnly));
        const auto lines = csv.readAll().split('\n');
        QCOMPARE(lines.value(1).split(',').value(1), "34");
        QCOMPARE(lines.value(2).split(',').value(1), "1256");
        QTRY_VERIFY(d->findChild<QLabel *>("DashVal"));
        QTRY_COMPARE(d->findChild<QLabel *>("DashVal")->text(), "1256");
    }

    /**
     * plotDatagrams() - 两个 UDP 端口轮流发送无换行数字，数据报之间不允许拼接
     */
    void plotDatagrams()
    {
        QTemporaryDir temp;
        QSettings ini(temp.filePath("udp.ini"), QSettings::IniFormat);
        MainWindow w(ini);
        w.setAttribute(Qt::WA_DontShowOnScreen);
        w.show();
        auto *s = w.findChild<SessionStore *>();
        auto *p = w.findChild<PlotTools *>();
        auto *d = w.findChild<DashboardTools *>();
        QVERIFY(s && p && d);
        QUdpSocket probe, a, b;
        QVERIFY(probe.bind(QHostAddress::LocalHost, 0));
        const auto port = probe.localPort();
        probe.close();
        s->current().protocol = "UDP";
        s->current().fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", port}};
        s->openLink();
        QTRY_VERIFY(s->current().open);
        p->showDialog();
        d->showDialog();
        QCOMPARE(a.writeDatagram("12", QHostAddress::LocalHost, port), 2);
        QTRY_COMPARE(s->current().rxPackets, 1u);
        QCOMPARE(b.writeDatagram("34\n", QHostAddress::LocalHost, port), 3);
        QTRY_COMPARE(s->current().rxPackets, 2u);
        QFile csv(temp.filePath("udp.csv"));
        QVERIFY(p->exportCsv(csv.fileName()) && csv.open(QIODevice::ReadOnly));
        const auto lines = csv.readAll().split('\n');
        QCOMPARE(lines.value(1).split(',').value(1).trimmed(), "12");
        QCOMPARE(lines.value(2).split(',').value(1).trimmed(), "34");
        QTRY_VERIFY(d->findChild<QLabel *>("DashVal"));
        QTRY_COMPARE(d->findChild<QLabel *>("DashVal")->text(), "34");
    }

    /**
     * plotBoundary_data() - 覆盖每类切断未完成行的操作
     */
    void plotBoundary_data()
    {
        QTest::addColumn<QString>("action");
        for (const auto key : {"pause", "reconnect", "graph", "codec", "tab"})
            QTest::newRow(key) << QString(key);
    }

    /**
     * plotBoundary() - 中途切换显示和链路后只显示新数据
     */
    void plotBoundary()
    {
        QFETCH(QString, action);
        QTemporaryDir temp;
        QSettings ini(temp.filePath("boundary.ini"), QSettings::IniFormat);
        MainWindow w(ini);
        w.setAttribute(Qt::WA_DontShowOnScreen);
        w.show();
        auto *s = w.findChild<SessionStore *>();
        auto *p = w.findChild<PlotTools *>();
        QVERIFY(s && p && s->openVirtual(false));
        p->showDialog();
        s->inject("12");
        QTRY_COMPARE(s->current().rxBytes, 2u);
        if (action == "pause") {
            auto *pause = button(*p, "plot_pause");
            QVERIFY(pause);
            pause->click();
            s->inject("0\n");
            QTRY_COMPARE(s->current().rxBytes, 4u);
            pause->click();
        } else if (action == "reconnect") {
            QVERIFY(s->closeVirtual());
            QVERIFY(s->openVirtual(false));
        } else if (action == "graph") {
            p->showDialog(true);
            p->showDialog(false);
        } else if (action == "tab") {
            QCOMPARE(s->add(), 1);
            QVERIFY(s->select(0));
        } else {
            s->current().display["encoding"] = "gbk";
        }
        const auto n = s->current().rxBytes;
        s->inject("34,7\n");
        QTRY_COMPARE(s->current().rxBytes, n + 5);
        QFile csv(temp.filePath("samples.csv"));
        QVERIFY(p->exportCsv(csv.fileName()) && csv.open(QIODevice::ReadOnly));
        const auto bytes = csv.readAll();
        QVERIFY2(bytes.contains(",34,") && !bytes.contains(",1234,"), bytes.constData());
    }

    /**
     * interleavedReply_data() - 覆盖跨窗扫描与单次请求的退出方式
     */
    void interleavedReply_data()
    {
        QTest::addColumn<bool>("scan");
        QTest::addColumn<QString>("exitMode");
        QTest::newRow("scan-ok") << true << QString("ok");
        QTest::newRow("scan-timeout") << true << QString("timeout");
        QTest::newRow("oneshot-ok") << false << QString("ok");
        QTest::newRow("oneshot-cancel") << false << QString("cancel");
    }

    /**
     * interleavedReply() - 独占期间刷新应答窗，释放后无需再次刷新即可继续握手
     */
    void interleavedReply()
    {
        QFETCH(bool, scan);
        QFETCH(QString, exitMode);
        QTemporaryDir temp;
        QSettings ini(temp.filePath("tasks.ini"), QSettings::IniFormat);
        ini.setValue("autoreply_sm", R"({"on":true,"init":"a"})");
        ini.setValue("autoreply_rules", R"([{"match":"AA","when":"a","goto":"b","reply":"BB"},
                                            {"match":"CC","when":"b","reply":"DD"}])");
        MainWindow w(ini);
        w.setAttribute(Qt::WA_DontShowOnScreen);
        w.show();
        auto *s = w.findChild<SessionStore *>();
        auto *r = w.findChild<ReplyTools *>();
        auto *m = w.findChild<ModbusTools *>();
        auto *d = w.findChild<DeviceCenter *>();
        auto *e = w.findChild<ModbusEngine *>();
        QVERIFY(s && r && m && d && e && s->openVirtual(false));
        for (QWidget *dialog : QList<QWidget *>{r, m, d})
            dialog->setAttribute(Qt::WA_DontShowOnScreen);
        r->toggle();
        s->inject(QByteArray::fromHex("aa"));
        QTRY_COMPARE(s->current().txPackets, 1u);
        QCOMPARE(s->current().frames.last().data.toHex(), "bb");
        QSignalSpy results(e, &ModbusEngine::result);
        const auto id = s->current().id;
        QPushButton *cancel = nullptr;
        if (scan) {
            d->show();
            d->findChild<QSpinBox *>("ScanEnd")->setValue(1);
            d->findChild<QSpinBox *>("ScanTimeout")->setValue(exitMode == "ok" ? 3000 : 400);
            button(*d, "device_scan_start")->click();
        } else {
            m->showMaster();
            auto *func = m->findChild<QComboBox *>("mbm_os_func");
            func->setCurrentIndex(func->findData(3));
            for (auto *b : m->findChildren<QPushButton *>()) {
                if (b->property("mbKey") == "mbm_os_cancel")
                    cancel = b;
                if (b->property("mbKey") == "mbm_os_run")
                    b->click();
            }
            QVERIFY(cancel);
        }
        QTRY_COMPARE(s->current().txPackets, 2u);
        QCOMPARE(e->owner(id), scan ? "scan" : "oneshot");
        r->showDialog();
        if (exitMode == "ok")
            s->inject(QByteArray::fromHex("01030200017984"));
        else if (exitMode == "cancel")
            cancel->click();
        QTRY_VERIFY(e->owner(id).isEmpty());
        if (exitMode != "cancel") {
            QCOMPARE(results.size(), 1);
            QCOMPARE(results.first().last().toMap().value("status").toString(),
                     exitMode == "ok" ? "mbm_st_ok" : "mbm_st_timeout");
        }
        s->inject(QByteArray::fromHex("cc"));
        QTRY_COMPARE_WITH_TIMEOUT(s->current().txPackets, 3u, 1200);
        QCOMPARE(s->current().frames.last().data.toHex(), "dd");
    }

    /**
     * analysisFanout() - 校验拆包和粘包在三个窗口中只消费一次且保持接收顺序
     */
    void analysisFanout()
    {
        QTemporaryDir temp;
        QSettings ini(temp.filePath("frames.ini"), QSettings::IniFormat);
        ini.setValue("frame_rules", "AA 55 | cmd=3:u8");
        ini.setValue("stream_frame", R"({"on":true,"header":"AA55","len_off":2,"len_width":1})");
        for (const auto &prefix : QStringList{"plot_hex", "dash"}) {
            ini.setValue(prefix + "_header", "AA 55");
            ini.setValue(prefix + "_fields", "cmd=3:u8");
        }
        ini.setValue("plot_mode", 2);
        ini.setValue("dash_mode", 2);
        MainWindow window(ini);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto *s = window.findChild<SessionStore *>();
        auto *data = window.findChild<StructuredTools *>();
        auto *plot = window.findChild<PlotTools *>();
        auto *dash = window.findChild<DashboardTools *>();
        auto *frames = window.findChild<FrameTools *>();
        QVERIFY(s && data && plot && dash && frames && s->openVirtual(false));
        plot->showDialog();
        dash->showDialog();
        data->showDialog();
        button(*data, "structured_start")->click();
        auto *table = data->findChild<QTableView *>("StructuredTable");
        QVERIFY(table);
        for (const auto hex : {"aa55040b", "aa5504", "16", "aa550421aa55042c"})
            s->inject(QByteArray::fromHex(hex));
        QTRY_COMPARE(table->model()->rowCount(), 4);
        QCOMPARE(frames->diagnostics().matched, 4);
        for (int i = 0; i < 4; ++i)
            QCOMPARE(table->model()->index(i, 3).data().toInt(), 11 * (i + 1));
        QTRY_VERIFY(dash->findChild<QLabel *>("DashVal"));
        QTRY_COMPARE(dash->findChild<QLabel *>("DashVal")->text(), "44");
        QFile csv(temp.filePath("plot.csv"));
        QVERIFY(plot->exportCsv(csv.fileName()));
        QVERIFY(csv.open(QIODevice::ReadOnly));
        const auto lines = csv.readAll().split('\n');
        QList<int> samples;
        for (const auto &line : lines.mid(1)) {
            const auto cell = line.split(',').value(1).trimmed();
            if (!cell.isEmpty())
                samples << cell.toInt();
        }
        QCOMPARE(samples, QList<int>({11, 22, 33, 44}));
        QCOMPARE(s->current().rxPackets, 4);
    }

    /**
     * masterAndProtocol() - 解析窗关闭时统计普通接收，主站响应不重复记为通用协议
     */
    void masterAndProtocol()
    {
        QTemporaryDir temp;
        QSettings ini(temp.filePath("master.ini"), QSettings::IniFormat);
        ini.setValue("frame_rules", "01 03 | reg=4:u8, outside=9:u8");
        MainWindow window(ini);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto *s = window.findChild<SessionStore *>();
        auto *data = window.findChild<StructuredTools *>();
        auto *frames = window.findChild<FrameTools *>();
        auto *engine = window.findChild<ModbusEngine *>();
        QVERIFY(s && engine && data && frames && s->openVirtual(false));
        data->showDialog();
        button(*data, "structured_start")->click();
        auto *table = data->findChild<QTableView *>("StructuredTable");
        QVERIFY(table);
        const auto rx = QByteArray::fromHex("01030200017984");
        s->inject(rx);
        QTRY_COMPARE(table->model()->rowCount(), 1);
        QCOMPARE(frames->diagnostics().matched, 1);
        QCOMPARE(frames->diagnostics().fields, 1);
        QCOMPARE(frames->diagnostics().oob, 1);
        QSignalSpy results(engine, &ModbusEngine::result);
        const QVariantMap rule{{"func", 3}, {"unit", 1}, {"addr", 0}, {"qty", 1}};
        QVERIFY(engine->start(s->current().id, {rule}, "rtu", 2000).isEmpty());
        QTRY_COMPARE(s->current().txPackets, 1);
        s->inject(rx.left(5));
        s->inject(rx.mid(5));
        QTRY_COMPARE(results.size(), 1);
        QCOMPARE(results.first().last().toMap().value("status").toString(), "mbm_st_ok");
        QTRY_VERIFY(engine->owner(s->current().id).isEmpty());
        QVERIFY(engine->start(s->current().id, {rule}, "rtu", 2000).isEmpty());
        QTRY_COMPARE(s->current().txPackets, 2);
        s->inject(rx);
        QTRY_COMPARE(results.size(), 2);
        QCOMPARE(results.last().last().toMap().value("status").toString(), "mbm_st_ok");
        s->inject(QByteArray::fromHex("0103020002"));
        QTRY_COMPARE(s->current().rxPackets, 5);
        QTRY_COMPARE(table->model()->rowCount(), 2);
        QCOMPARE(table->model()->index(1, 3).data().toInt(), 2);

        /* 后台主站等待期间，前台普通协议数据仍应入表。 */
        const auto first = s->current().id;
        QVERIFY(engine->start(first, {rule}, "rtu", 3000).isEmpty());
        QTRY_COMPARE(s->current().txPackets, 3);
        QCOMPARE(s->add(), 1);
        QVERIFY(s->openVirtual(false));
        QVERIFY(data->recording());
        s->inject(QByteArray::fromHex("0103020003"));
        QTRY_COMPARE(table->model()->rowCount(), 3);
        QCOMPARE(table->model()->index(2, 3).data().toInt(), 3);
        s->injectAt(0, rx);
        QTRY_COMPARE(results.size(), 3);
        QCOMPARE(results.last().last().toMap().value("status").toString(), "mbm_st_ok");
        QVERIFY(s->select(0));
        QTRY_COMPARE(table->model()->rowCount(), 3);
        QTRY_VERIFY(engine->owner(first).isEmpty());

        /* 超时释放主站后，下一包同前缀数据恢复普通规则解析。 */
        QVERIFY(engine->start(first, {rule}, "rtu", 150).isEmpty());
        QTRY_COMPARE(results.size(), 4);
        QCOMPARE(results.last().last().toMap().value("status").toString(), "mbm_st_timeout");
        QTRY_VERIFY(engine->owner(first).isEmpty());
        s->inject(QByteArray::fromHex("0103020004"));
        QTRY_COMPARE(table->model()->rowCount(), 4);
        QCOMPARE(table->model()->index(3, 3).data().toInt(), 4);
    }

    /**
     * noRules() - 普通分块接收不显示未启用的协议分析统计
     */
    void noRules()
    {
        QTemporaryDir temp;
        QSettings ini(temp.filePath("plain.ini"), QSettings::IniFormat);
        MainWindow w(ini);
        w.setAttribute(Qt::WA_DontShowOnScreen);
        w.show();
        auto *s = w.findChild<SessionStore *>();
        auto *data = w.findChild<StructuredTools *>();
        auto *frames = w.findChild<FrameTools *>();
        QVERIFY(s && data && frames && s->openVirtual(false));
        data->showDialog();
        auto *status = data->findChild<QLabel *>("StructuredStatus");
        QVERIFY(status);
        const auto initial = status->text();
        s->inject("plain");
        QTRY_COMPARE(frames->diagnostics().frames, 1);
        QVERIFY(!frames->hasAnalysis());
        data->refresh();
        QCOMPARE(status->text(), initial);
    }

    /**
     * sharedDiagnostics() - 重置和切换标签后两个窗口读取同一份诊断，保留记录行
     */
    void sharedDiagnostics()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("stats.ini"), QSettings::IniFormat);
        settings.setValue("frame_rules", "AA 55 | cmd=3:u8");
        settings.setValue("stream_frame", R"({"on":true,"header":"AA55","len_off":2,"len_width":1})");
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto *sessions = window.findChild<SessionStore *>();
        auto *data = window.findChild<StructuredTools *>();
        auto *frames = window.findChild<FrameTools *>();
        QVERIFY(data && sessions && frames && sessions->openVirtual(false));
        frames->showParser();
        data->showDialog();
        button(*data, "structured_start")->click();
        auto *diag = window.findChild<QLabel *>("FrameDiag");
        auto *status = data->findChild<QLabel *>("StructuredStatus");
        auto *table = data->findChild<QTableView *>("StructuredTable");
        auto *reset = button(window, "frame_diag_reset");
        QVERIFY(status && diag && reset && table);
        const auto frame = QByteArray::fromHex("aa550610412c");
        sessions->inject(frame + frame);
        QTRY_COMPARE(table->model()->rowCount(), 2);
        QTRY_VERIFY(diag->text().contains("帧 2"));
        QVERIFY(status->text().contains(diag->text()));
        reset->click();
        QVERIFY(!status->text().contains("帧 2"));
        sessions->inject(frame);
        QTRY_COMPARE(table->model()->rowCount(), 3);
        QTRY_VERIFY(diag->text().contains("帧 1"));
        QVERIFY(status->text().contains(diag->text()));
        QCOMPARE(sessions->add(), 1);
        QVERIFY(!status->text().contains("帧 1"));
        QVERIFY(sessions->select(0));
        QTRY_VERIFY(status->text().contains("帧 1"));
    }

    /**
     * duplicateMeasurements() - 一次响应的同名测点共享横坐标且全部写入波形
     */
    void duplicateMeasurements()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("plot.ini"), QSettings::IniFormat);
        settings.setValue("device_plot_tags", R"(["T"])");
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto *sessions = window.findChild<SessionStore *>();
        auto *device = window.findChild<DeviceCenter *>();
        auto *plot = window.findChild<PlotTools *>();
        QVERIFY(sessions && device && plot && sessions->openVirtual(false));
        plot->setAttribute(Qt::WA_DontShowOnScreen);
        plot->showDialog();
        const auto a = Registers::normalize({{"name", "T"}, {"address", 0}});
        const auto b = Registers::normalize({{"name", "T"}, {"address", 1}});
        const auto rows = Registers::samples({a, b}, {{"regs", QVariantList{10, 20}},
                                                       {"func", 3}, {"unit", 1}, {"addr", 0}});
        QCOMPARE(rows.size(), 2);
        emit device->measurements(sessions->current().id, rows);
        emit device->measurements(sessions->current().id, {rows.first()});
        QFile csv(temp.filePath("points.csv"));
        QVERIFY(plot->exportCsv(csv.fileName()));
        QVERIFY(csv.open(QIODevice::ReadOnly));
        const auto lines = csv.readAll().trimmed().replace("\r", "").split('\n');
        QCOMPARE(lines.size(), 4);
        QCOMPARE(lines[1].split(',').first(), lines[2].split(',').first());
        QCOMPARE(lines[1].split(',').last(), "10");
        QCOMPARE(lines[2].split(',').last(), "20");
        QCOMPARE(lines[3].split(',').last(), "10");
    }

    /**
     * duplicateBitfields() - 单条寄存器内重名位域保留末值和首次出现的顺序
     */
    void duplicateBitfields()
    {
        const auto def = Registers::normalize({{"name", "T"}, {"address", 0},
                                               {"bitfields", "0:1:flag,2:1:other,1:1:flag"}});
        const auto rows = Registers::samples({def}, {{"regs", QVariantList{5}}, {"func", 3},
                                                      {"unit", 1}, {"addr", 0}});
        QCOMPARE(rows.size(), 3);
        QCOMPARE(rows[1].toMap().value("tag").toString(), "T.flag");
        QCOMPARE(rows[1].toMap().value("value").toInt(), 0);
        QCOMPARE(rows[2].toMap().value("tag").toString(), "T.other");
        QCOMPARE(rows[2].toMap().value("value").toInt(), 1);
    }

    /**
     * timeline() - 校验协议及设备数据、后台隔离、变速、暂停、筛选、跳转与断开
     */
    void timeline()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("timeline.ini"), QSettings::IniFormat);
        settings.setValue("frame_rules", "AA | A=1:u8x,B=2:f32be,C=50:u8");
        SessionStore sessions;
        QVERIFY(sessions.openVirtual(false));
        const auto id = sessions.current().id;
        QWidget owner;
        owner.setAttribute(Qt::WA_DontShowOnScreen);
        StructuredTools data(&owner, settings, sessions);
        QSignalSpy replayed(&data, &StructuredTools::replayed);
        data.showDialog();
        button(data, "structured_start")->click();
        data.frame(id, QByteArray::fromHex("aa0f3f800001"));
        data.frame("other", QByteArray::fromHex("aa0f3f800001"));
        const QVariantMap first{{"source", "modbus"}, {"tag", "电压"}, {"value", 3.5}, {"timestamp", 10.}};
        auto last = first;
        last["value"] = 8.;
        last["timestamp"] = 11.;
        data.samples("background", {last});
        data.samples(id, {first, last});
        button(data, "structured_stop")->click();
        auto *table = data.findChild<QTableView *>("StructuredTable");
        QCOMPARE(table->model()->rowCount(), 4);
        QCOMPARE(table->model()->index(0, 3).data().toString(), "15");
        QCOMPARE(table->model()->index(1, 3).data().toString(), "1.00000012");
        auto *source = data.findChild<QComboBox *>("StructuredSource");
        source->setCurrentIndex(1);
        QCOMPARE(table->model()->rowCount(), 2);
        auto *speed = data.findChild<QComboBox *>("StructuredSpeed");
        speed->setCurrentIndex(0);
        button(data, "structured_replay")->click();
        QTRY_COMPARE(replayed.size(), 1);
        QCOMPARE(replayed.first().at(2).toLongLong(), 10000LL);
        button(data, "structured_replay_pause")->click();
        speed->setCurrentIndex(3);
        QTest::qWait(250);
        QCOMPARE(replayed.size(), 1);
        button(data, "structured_replay_resume")->click();
        QTRY_COMPARE(replayed.size(), 2);
        QCOMPARE(replayed.last().at(2).toLongLong(), 11000LL);
        button(data, "structured_replay")->click();
        button(data, "structured_replay_pause")->click();
        source->setCurrentIndex(2);
        QVERIFY(button(data, "structured_replay"));
        source->setCurrentIndex(1);
        data.findChild<QLineEdit *>("StructuredSearch")->setText("missing-xyz");
        data.hide();
        data.jumpTo(10990);
        QVERIFY(!data.isVisible());
        data.findChild<QLineEdit *>("StructuredSearch")->clear();
        data.jumpTo(10990);
        QVERIFY(data.isVisible());
        QCOMPARE(table->currentIndex().row(), 1);
        data.findChild<QLineEdit *>("StructuredSearch")->setText("3.5");
        QTRY_COMPARE(table->model()->rowCount(), 1);
        button(data, "structured_start")->click();
        QVERIFY(sessions.closeVirtual());
        QVERIFY(!data.recording());
        data.reload();
        QCOMPARE(table->model()->rowCount(), 0);
    }
};

QTEST_MAIN(DashboardToolsTest)
#include "dashboard_tools_test.moc"
