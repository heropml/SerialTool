/*
 * protocol_test.cpp - 协议工作台、设备定义、主站扫描和工具箱集成测试。
 *
 * 测试仅使用临时配置、Virtual 和 pySerial loop://，不扫描物理设备。
 */
#include "ui_state.h"
#include "ui/main_window.h"
#include "ui/resources.h"
#include "ui/device_center.h"
#include "ui/modbus_tools.h"
#include "ui/frame_tools.h"
#include "ui/toolbox.h"
#include "ui/sidebar.h"
#include "modbus/modbus_engine.h"
#include "modbus/modbus_codec.h"
#include "project/registers.h"
#include <QMessageBox>
#include <QPushButton>
#include <QLineEdit>
#include <QTableWidget>
#include <QCheckBox>
#include <QSpinBox>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTextBrowser>
#include <QtTest>

namespace {
/**
 * click() - 根据工具标识或资源键触发真实按钮
 * @window: 按钮所属窗口
 * @key: 非翻译标识
 */
void click(QWidget &window, const QString &key)
{
    for (auto *b : window.findChildren<QPushButton *>()) {
        if (b->property("ui_key").toString() == key || b->property("tool").toString() == key) {
            b->click();
            return;
        }
    }
    QFAIL(qPrintable(key));
}

/**
 * capture() - 在启用采样时保存对照图
 * @window: 已完成布局的对话框
 * @key: 与原版样本相同的文件名，省略扩展名
 */
void capture(QWidget *window, const QString &key)
{
    const auto path = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
    if (!path.isEmpty()) {
        QVERIFY(QDir().mkpath(path));
        QTest::qWait(180);
        QVERIFY(captureUiState(window, path + "/" + key + ".png"));
    }
}

/**
 * confirm() - 在下次对话框事件循环选择确认或取消
 * @accept: 是否同意切换
 */
void confirm(bool accept)
{
    QTimer::singleShot(40, qApp, [accept] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box) {
            for (auto *w : QApplication::topLevelWidgets())
                if (w->isVisible() && qobject_cast<QMessageBox *>(w))
                    box = qobject_cast<QMessageBox *>(w);
        }
        QVERIFY(box);
        for (auto *button : box->buttons())
            if (box->buttonRole(button) == (accept ? QMessageBox::AcceptRole : QMessageBox::RejectRole)) {
                button->click();
                return;
            }
        box->reject();
    });
}
}

class ProtocolTest final : public QObject {
    Q_OBJECT
    /**
     * eventFilter() - 在窗口创建时阻止实际弹出，仍使用平台原生字体
     * @object: 事件目标
     * @event: 当前事件
     *
     * Return: 始终放行。
     */
    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (event->type() == QEvent::Polish)
            if (auto *dlg = qobject_cast<QDialog *>(object))
                dlg->setAttribute(Qt::WA_DontShowOnScreen);
        return false;
    }

private slots:
    /**
     * initTestCase() - 使用与预览一致的应用字体并阻断设备枚举
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS","1");
        qputenv("COMMTOOL_SIMULATE_SERIAL","1");
        qputenv("COMMTOOL_SERIAL_BACKEND","pyserial");
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        qApp->installEventFilter(this);
    }

    /**
     * registers() - 核对原版解码向量、重复身份和 CSV 引号及失败回退
     */
    void registers()
    {
        auto r = Registers::normalize({{"type","u32"},{"order","CDAB"},{"scale",0.1},{"name","a,\"b\n中"},
            {"unit","℃"},{"bitfields","0:3:mode;2:1:conflict;16:1:run"},{"addr_base",1},
            {"display_address","0xB"},{"warn_hi",50},{"alarm_hi",40000}});
        QCOMPARE(r["address"].toInt(), 10);
        QVariantMap data{{"unit",1},{"func",23},{"addr",10},{"regs",QVariantList{2,1}}};
        const auto batch = Registers::samples({r}, data);
        QCOMPARE(batch.size(), 3);
        QCOMPARE(batch.first().toMap()["value"].toDouble(), 6553.8);
        QCOMPARE(batch.first().toMap()["raw"].toString(), "0002 0001");
        QCOMPARE(batch.first().toMap()["level"].toString(), "warn");
        QCOMPARE(batch.last().toMap()["value"].toUInt(), 1u);
        QCOMPARE(batch.at(1).toMap()["value"].toUInt(), 2u);
        auto updated = Registers::normalize({{"address",10},{"name","R10"}});
        const auto both = Registers::merge({r,r}, {updated});
        QCOMPARE(both.size(),1);
        QCOMPARE(both[0].toMap()["type"].toString(),"u32");
        QCOMPARE(both[0].toMap()["scale"].toDouble(),0.1);
        QCOMPARE(Registers::migrate({r}, both, {r["name"].toString()}),QStringList{"R10"});
        updated["function"] = 4;
        QVERIFY(Registers::migrate({r},{updated},{r["name"].toString()}).isEmpty());
        data["regs"] = QVariantList{0xffff,0xfffe};
        for (auto type : {"i16","i32","u16","u32","bit","f32","i64","u64","f64"}) {
            const auto reg = Registers::normalize({{"address",10},{"type", type},{"bit",2}});
            const auto rows = Registers::samples({reg}, data);
            if (QString(type).endsWith("64") || QString(type) == "f32")
                QVERIFY(rows.isEmpty());
            else {
                const QMap<QString,double> expected{{"i16",-1},{"i32",-2},{"u16",65535},{"u32",4294967294.},{"bit",1}};
                QCOMPARE(rows.first().toMap()["value"].toDouble(),expected[type]);
            }
        }
        data["regs"] = QVariantList{0x3ff0,0,0,0};
        auto reg = Registers::normalize({{"type","f64"},{"address",10}});
        QCOMPARE(Registers::samples({reg},data).first().toMap()["value"].toDouble(),1.);
        QTemporaryDir dir;
        const auto path = dir.filePath("table.csv");
        QVERIFY(Registers::writeCsv(path,{r}).isEmpty());
        QVariantList loaded;
        QVERIFY(Registers::readCsv(path,loaded).isEmpty());
        QCOMPARE(loaded.first().toMap(), r);
        QFile bad(path);
        QVERIFY(bad.open(QIODevice::WriteOnly));
        bad.write("address,name\r\n3,\"unclosed");
        bad.close();
        QVERIFY(!Registers::readCsv(path,loaded).isEmpty());
        QCOMPARE(loaded.first().toMap(),r);
        for (const auto &invalid : {"address,name\n", "address,name\n,empty\n",
                                    "address,name\n1,ok\n65536,overflow\n", "address,name\nxyz,bad\n",
                                    "display_address,addr_base\n0,1\n"}) {
            QVERIFY(bad.open(QIODevice::WriteOnly));
            bad.write(invalid);
            bad.close();
            QVERIFY(!Registers::readCsv(path,loaded).isEmpty());
            QCOMPARE(loaded, QVariantList{r});
        }
    }

    /**
     * templates() - 核对八套预设、确认取消、清空旧字段和主窗口 HEX 提示
     */
    void templates()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("test.ini"),QSettings::IniFormat);
        ini.setValue("frame_fields","old=2:u8");
        MainWindow win(ini);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        auto *sessions = win.findChild<SessionStore *>();
        auto *combo = win.findChild<QComboBox *>("ProtocolTemplate");
        auto *side = win.findChild<SideBar *>();
        QVERIFY(sessions && side && combo);
        QCOMPARE(combo->count(),8);
        const auto id = sessions->current().id;
        confirm(false);
        click(win,"workspace_template_apply");
        QCOMPARE(sessions->current().id,id);
        QCOMPARE(sessions->add(),1);
        for (int i : {0,1,2,3,4,6,7,5}) {
            combo->setCurrentIndex(i);
            confirm(true);
            click(win,"workspace_template_apply");
            QCOMPARE(sessions->count(),1);
            QVERIFY(!ini.contains("frame_fields"));
            QCOMPARE(sessions->current().protocol, i == 2 ? "TCP Client" : "Serial");
            QCOMPARE(side->cb_checksum->currentIndex(),i == 1 ? 5 : 0);
            QCOMPARE(side->sw_tx_hex->isChecked(), i == 1 || i == 2 || i == 5);
            QCOMPARE(side->sw_append_nl->isChecked(),i == 4);
            QCOMPARE(ini.value("proto_highlight").toBool(),i == 1 || i == 2 || i == 5);
        }
        auto *frames = win.findChild<FrameTools *>();
        QVERIFY(frames && frames->highlighting());
        QVERIFY(sessions->openVirtual(false));
        const auto raw = QByteArray::fromHex("aa55010411223344");
        QCOMPARE(sessions->inject(raw),raw.size());
        auto *rx = win.findChild<QTextEdit *>("RecvBox");
        QCOMPARE(rx, win.receiveView());
        QCOMPARE(win.findChildren<QTextEdit *>("RecvBox").size(), 1);
        QTRY_VERIFY(rx->toPlainText().contains("AA 55 01 04 11 22 33 44"));
        auto cursor = rx->document()->find("01 04");
        QVERIFY(!cursor.isNull());
        QVERIFY(cursor.charFormat().toolTip().contains("长度"));
        QCOMPARE(sessions->current().frames.last().data,raw);
        side->sw_append_nl->setChecked(true);
        side->cb_checksum->setCurrentIndex(2);
        side->sw_tx_hex->setChecked(false);
        auto *terminal = win.findChild<QAbstractButton *>("sw_terminal");
        auto *tabs = win.findChild<QTabBar *>();
        QVERIFY(terminal && tabs);
        terminal->click();
        QVERIFY(terminal->isChecked());
        click(win, "wb_protocol");
        QVERIFY(!tabs->isVisible());
        frames->fillRequested(raw);
        QVERIFY(!tabs->isVisible());
        QVERIFY(terminal->isChecked());
        QVERIFY(side->sw_tx_hex->isChecked());
        QVERIFY(side->sw_append_nl->isChecked());
        QCOMPARE(side->cb_checksum->currentIndex(), 2);
        QCOMPARE(win.findChild<QTextEdit *>("SendBox")->toPlainText(),"AA 55 01 04 11 22 33 44");
        QCOMPARE(sessions->current().txPackets,0u);
        win.close();
    }

    /**
     * toolbox() - 从工作台打开工具箱，验证编辑联动、位操作和两条 CRC 计算路径
     */
    void toolbox()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("test.ini"),QSettings::IniFormat);
        MainWindow win(ini);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        click(win,"tb_title");
        auto *dlg = win.findChild<Toolbox *>();
        QVERIFY(dlg && dlg->isVisible());
        capture(dlg,"toolbox");
        auto field = [dlg](const QString &key) -> QLineEdit * {
            for (auto *ed : dlg->findChildren<QLineEdit *>())
                if (ed->property("field") == key)
                    return ed;
            return nullptr;
        };
        QTest::keyClicks(field("seq_hex"), "41,42ff");
        QCOMPARE(field("seq_text")->text(),"AB\\xff");
        QCOMPARE(field("u16")->text(),"16706");
        QTest::keyClicks(field("bits"),"1,3,7");
        QCOMPARE(field("val_hex")->text(),"0000008A");
        field("val_bin")->selectAll();
        QTest::keyClicks(field("val_bin"), "0b10101");
        QCOMPARE(field("val_dec")->text(), "21");
        field("val_oct")->selectAll();
        QTest::keyClicks(field("val_oct"), "0O17");
        QCOMPARE(field("val_dec")->text(), "15");
        bool richHelp = false;
        QTimer::singleShot(10, dlg, [&] {
            if (auto *help = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                auto *text = help->findChild<QTextBrowser *>();
                richHelp = text && !text->toPlainText().isEmpty();
                help->accept();
            }
        });
        dlg->findChild<QPushButton *>("ArHelpBtn")->click();
        QVERIFY(richHelp);
        dlg->findChild<QTabWidget *>()->setCurrentIndex(1);
        capture(dlg,"checksum");
        field("data")->setText("31 32 33 34 35 36 37 38 39");
        QCOMPARE(field("ck_modbus")->text(),"37 4B");
        QCOMPARE(field("result")->text(),"37 4B");
        QCOMPARE(field("ck_mobus")->text().size(),2);
        for (const auto *value : {"-1", "-0x1", "0xFFFF", "1FFFFFFFFFFFFFFFF"}) {
            field("init")->setText(value);
            QCOMPARE(field("result")->text(), "37 4B");
        }
        for (const auto *value : {"-", "0x", "-ZZ", "GFFFFFFFFFFFFFFFF"}) {
            field("init")->setText(value);
            QVERIFY(field("result")->text().isEmpty());
        }
        field("init")->setText("FFFF");
        field("data")->clear();
        QVERIFY(field("result")->text().isEmpty());
        QVERIFY(field("ck_modbus")->text().isEmpty());
        field("data")->setText("FF G");
        QVERIFY(field("result")->text().isEmpty());
        QVERIFY(field("ck_modbus")->text().isEmpty());
        win.close();
    }

    /**
     * longFrames() - 独立保存两个来源超过 8 KiB 的合法残片，拒绝短于帧头的声明
     */
    void longFrames()
    {
        Frames::Stream parser;
        parser.configure({{"on", true}, {"header", "AA55"}, {"len_off", 2},
                          {"len_width", 2}, {"len_be", true}, {"max_frame", 16384}});
        const auto packet = QByteArray::fromHex("aa554000") + QByteArray(16380, 'x');
        QVERIFY(parser.feed(packet.left(9000), "TCP Server", "a").isEmpty());
        QVERIFY(parser.feed(packet.left(12000), "TCP Server", "b").isEmpty());
        QCOMPARE(parser.feed(packet.mid(9000), "TCP Server", "a"), QList<QByteArray>{packet});
        QCOMPARE(parser.feed(packet.mid(12000), "TCP Server", "b"), QList<QByteArray>{packet});
        QCOMPARE(parser.stats.skipped, 0u);
        parser.configure({{"on", true}, {"header", "01aa"}, {"len_width", 1}});
        QVERIFY(parser.feed(QByteArray::fromHex("01aa"), "Virtual", {}).isEmpty());
        QCOMPARE(parser.stats.bad, 1u);
    }

    /**
     * buildNumbers() - 核对分隔符、全角数字、浮点下溢及失败后无半帧
     */
    void buildNumbers()
    {
        int index;
        QByteArray frame;
        QJsonArray fields{QJsonArray{"num", "u16be", "0xA_B"}, QJsonArray{"num", "u8", "１_２"},
                          QJsonArray{"num", "f32le", "-1e-60"}};
        QVERIFY(Frames::build(fields, frame, index).isEmpty());
        QCOMPARE(frame.toHex(), "00ab0c00000080");
        for (const QString &text : {"1__2", "_3", "1_", "1._5", "1e_3", "3.5e38"}) {
            fields[2] = QJsonArray{"num", "f32be", text};
            QVERIFY(!Frames::build(fields, frame, index).isEmpty());
            QCOMPARE(index, 2);
            QVERIFY(frame.isEmpty());
        }
    }

    /**
     * simulatedStream() - 通过模拟串口验证拆包、粘包、解析字段和原始收发字节
     */
    void simulatedStream()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("test.ini"),QSettings::IniFormat);
        ini.setValue("frame_rules", "AA 55 | cmd=3:u8x, value=4:u16be");
        ini.setValue("stream_frame", R"({"on":true,"header":"AA55","len_off":2,"len_width":1})");
        MainWindow win(ini);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        click(win,"frame_open");
        auto *tabs = win.findChild<QTabWidget *>("FrameTabs");
        QVERIFY(tabs);
        auto *rows = qobject_cast<QTableWidget *>(tabs->widget(1));
        QVERIFY(rows);
        auto *store = win.findChild<SessionStore *>();
        store->current().fields = {{"ser_port","loop://"},{"ser_baud","115200"}};
        store->openLink();
        QTRY_VERIFY_WITH_TIMEOUT(store->current().open, 10000);
        QCOMPARE(store->current().endpoint,"loop://");
        const auto first = QByteArray::fromHex("aa550610002a");
        const auto second = QByteArray::fromHex("aa5506200100");
        QVERIFY(store->sendBytes(first.left(3)).isEmpty());
        QTRY_COMPARE(store->current().rxBytes,3u);
        QCOMPARE(rows->rowCount(),0);
        QVERIFY(store->sendBytes(first.mid(3) + second).isEmpty());
        QTRY_COMPARE(rows->rowCount(),2);
        QCOMPARE(rows->item(0,2)->text(),"0x10");
        QCOMPARE(rows->item(0,3)->text(),"42");
        QCOMPARE(rows->item(1,3)->text(),"256");
        QByteArray tx, rx;
        for (const auto &frame : std::as_const(store->current().frames))
            (frame.tx ? tx : rx) += frame.data;
        QCOMPARE(tx, first + second);
        QCOMPARE(rx, tx);
        store->closeLink();
        win.close();
    }

    /**
     * dialogs() - 从主窗口真实入口打开工具，覆盖嵌套自动应答和取消
     */
    void dialogs()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("test.ini"), QSettings::IniFormat);
        MainWindow win(ini);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        for (auto key : {"fb_title","frame_open","mbm_open"}) {
            click(win,key);
            const QString name = key == QString("fb_title") ? "FrameBuilderDialog"
                : key == QString("frame_open") ? "FrameParseDialog" : "ModbusMasterDialog";
            auto *dialog = win.findChild<QDialog *>(name);
            QVERIFY(dialog && dialog->isVisible());
            capture(dialog, name == "FrameBuilderDialog" ? "active-frame-builder"
                : name == "FrameParseDialog" ? "active-frame-parser" : "active-modbus-master");
            dialog->close();
        }
        bool shown = false;
        QTimer::singleShot(50, &win, [&] {
            auto *reply = win.findChild<QDialog *>("AutoReplyDialog");
            QVERIFY(reply);
            QTimer::singleShot(50, &win, [&] {
                auto *slave = win.findChild<QDialog *>("ModbusSlaveDialog");
                QVERIFY(slave);
                shown = slave->isVisible();
                capture(slave, "active-modbus-slave");
                slave->reject();
            });
            click(*reply,"ar_modbus");
            reply->reject();
        });
        click(win,"ar_title");
        QTRY_VERIFY(shown);
        QVERIFY(!win.findChild<ModbusTools *>()->slaveEnabled());
        win.close();
    }

    /**
     * deviceScan() - 从工作台扫描内存从站，应用表格并在切换标签后重放响应
     */
    void deviceScan()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("test.ini"),QSettings::IniFormat);
        MainWindow win(ini);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        click(win,"device_title");
        auto *dlg = win.findChild<DeviceCenter *>();
        QVERIFY(dlg && dlg->isVisible());
        capture(dlg,"device");
        auto *tabs = dlg->findChild<QTabWidget *>();
        tabs->setCurrentIndex(1);
        capture(dlg,"scan");
        auto *sessions = win.findChild<SessionStore *>();
        auto *engine = win.findChild<ModbusEngine *>();
        auto *scan = dlg->findChild<QTableWidget *>("ScanResults");
        auto *table = dlg->findChild<QTableWidget *>("DeviceRegisterTable");
        auto *mode = dlg->findChild<QComboBox *>("ScanMode");
        QVERIFY(sessions && engine && scan && table && mode);
        QPushButton *stop = nullptr, *add = nullptr;
        for (auto *button : dlg->findChildren<QPushButton *>()) {
            if (button->property("ui_key") == "device_scan_stop")
                stop = button;
            if (button->property("ui_key") == "device_scan_add_results")
                add = button;
        }
        QVERIFY(stop && add && stop->isEnabled());
        stop->click();
        QCOMPARE(scan->rowCount(), 0);
        QVERIFY(sessions->openVirtual(false));
        const auto id = sessions->current().id;
        mode->setCurrentIndex(1);
        QVERIFY(!add->isEnabled());
        auto *end = dlg->findChild<QSpinBox *>("ScanEnd");
        end->setValue(513);
        click(*dlg,"device_scan_start");
        QVERIFY(engine->owner(id).isEmpty());
        end->setValue(2);
        Modbus::Bank bank;
        bank.reset({{"on",true},{"addr",1},{"holding",QVariantMap{{"1",42},{"2",256}}}});
        connect(sessions, &SessionStore::traffic, &win, [sessions,&bank](int index) {
            const auto frame = sessions->at(index).frames.constLast();
            if (frame.tx) {
                const auto response = bank.reply(frame.data,"rtu",0);
                if (!response.isEmpty())
                    sessions->inject(response);
            }
        });
        click(*dlg,"device_scan_start");
        QCOMPARE(engine->owner(id),"scan");
        QVERIFY(stop->isEnabled() && !add->isEnabled());
        QTRY_VERIFY(engine->owner(id).isEmpty());
        QVERIFY(stop->isEnabled() && add->isEnabled());
        stop->click();
        QVERIFY(add->isEnabled());
        QCOMPARE(scan->rowCount(),2);
        QCOMPARE(scan->item(0,3)->text(),"42  (0x 002A)");
        QCOMPARE(scan->item(1,3)->text(),"256  (0x 0100)");
        click(*dlg,"device_scan_add_results");
        QCOMPARE(tabs->currentIndex(),0);
        QCOMPARE(table->rowCount(),2);
        table->item(0,8)->setText("0.5");
        QSignalSpy saved(dlg, &DeviceCenter::linksChanged);
        click(*dlg,"device_apply");
        QCOMPARE(saved.count(), 1);
        QCOMPARE(saved.first().first().toString(), trKey("device_saved"));
        QSignalSpy decoded(dlg,&DeviceCenter::decoded);
        QSignalSpy measurements(dlg,&DeviceCenter::measurements);
        tabs->setCurrentIndex(1);
        click(*dlg,"device_scan_start");
        QTRY_COMPARE(decoded.count(),2);
        QCOMPARE(measurements.count(), 0);
        QCOMPARE(decoded.first().at(0).toString(), id);
        QCOMPARE(decoded.first().at(1).toList().first().toMap()["value"].toDouble(),21.);
        QCOMPARE(sessions->add(),1);
        QCOMPARE(scan->rowCount(),0);
        sessions->select(0);
        QCOMPARE(scan->rowCount(),2);
        click(*dlg,"device_scan_add_results");
        QCOMPARE(table->rowCount(),2);
        QCOMPARE(table->item(0,8)->text(),"0.5");
        tabs->setCurrentIndex(1);
        mode->setCurrentIndex(0);
        click(*dlg,"device_scan_start");
        click(*dlg,"device_scan_stop");
        QVERIFY(engine->owner(id).isEmpty());
        auto *tools = win.findChild<ModbusTools *>();
        QVERIFY(tools && tools->applyDevice({{"unit",1},{"func",3},{"addr",1},{"qty",1},{"period",1000}}));
        click(win,"mbm_open");
        QVERIFY(tools->isVisible());
        win.close();
        QVERIFY(!dlg->isVisible() && !tools->isVisible());
    }
};

QTEST_MAIN(ProtocolTest)
#include "protocol_test.moc"
