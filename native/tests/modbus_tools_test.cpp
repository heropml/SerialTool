/*
 * modbus_tools_test.cpp - 在 Virtual 会话上验证主从编辑、发送归属与离线窗口采样
 *
 * 仅注入内存字节，不枚举或打开设备。每项测试使用临时配置。
 */
#include "ui_state.h"
#include "ui/device_center.h"
#include "ui/modbus_tools.h"
#include "ui/resources.h"
#include "modbus/modbus_codec.h"
#include "modbus/modbus_engine.h"
#include "session/session_store.h"
#include <QCheckBox>
#include <QComboBox>
#include <QJsonDocument>
#include <QLabel>
#include <QInputDialog>
#include <QMessageBox>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QTabBar>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

namespace {
class Fixture final : public QWidget {
public:
    QTemporaryDir dir;
    QSettings ini{dir.filePath("test.ini"), QSettings::IniFormat};
    SessionStore sessions;
    ModbusEngine engine{sessions};
    ModbusTools dialog{this, ini, sessions, engine};

    /**
     * Fixture() - 禁止在桌面弹出真实窗口
     */
    Fixture()
    {
        setAttribute(Qt::WA_DontShowOnScreen);
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        qApp->installEventFilter(this);
        sessions.openVirtual(false);
    }

    /**
     * eventFilter() - 对从站和子对话框应用同一隐藏策略
     * @obj: 下发事件的对象
     * @event: 当前事件
     *
     * Return: 始终放行，让真实控件完成排版。
     */
    bool eventFilter(QObject *obj, QEvent *event) override
    {
        if (event->type() == QEvent::Polish)
            if (auto *window = qobject_cast<QDialog *>(obj))
                window->setAttribute(Qt::WA_DontShowOnScreen);
        return false;
    }

    /**
     * click() - 点击对应的翻译键按钮
     * @key: 按钮保存的原版资源键
     */
    void click(const QString &key)
    {
        for (auto *btn : findChildren<QPushButton *>()) {
            if (btn->property("mbKey").toString() == key) {
                btn->click();
                return;
            }
        }
        QFAIL(qPrintable(key));
    }

    /**
     * table() - 读回已落盘的全局轮询表
     *
     * Return: 规则副本。
     */
    QVariantList table() const
    {
        return QJsonDocument::fromJson(ini.value("modbus_master").toString().toUtf8()).toVariant().toList();
    }
};

/**
 * capture() - 在指定截图目录写入真实窗口图
 * @window: 已布局的主从对话框
 * @name: 不带扩展名的文件名
 */
void capture(QWidget *window, const QString &name)
{
    const auto root = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
    if (root.isEmpty())
        return;
    QVERIFY(QDir().mkpath(root));
    QTest::qWait(150);
    QVERIFY(captureUiState(window, QDir(root).filePath(name + ".png")));
}
}

class ModbusToolsTest : public QObject {
    Q_OBJECT

private slots:
    /**
     * initTestCase() - 沿用正式应用的字体和样式
     */
    void initTestCase()
    {
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        setUiLanguage("zh");
    }

    /**
     * poll() - 编辑不写线，应用后按会话调度，停用后不再发包
     */
    void poll()
    {
        Fixture f;
        auto &dlg = f.dialog;
        dlg.showMaster();
        QCOMPARE(dlg.size(), QSize(1040, 460));
        capture(&dlg, "modbus-master");
        f.click("mbm_add");
        auto *enable = dlg.findChild<QCheckBox *>("ArEnable");
        QVERIFY(enable);
        auto *func = dlg.findChild<QComboBox *>("mbm_func");
        QCOMPARE(func->count(), 14);
        auto *qty = dlg.findChild<QLineEdit *>("mbm_qty");
        func->setCurrentIndex(func->findData(8));
        QCOMPARE(qty->text(), QString("0:1"));
        func->setCurrentIndex(func->findData(3));
        QCOMPARE(qty->text(), QString("1"));
        enable->click();
        QVERIFY(!dlg.polling());
        QCOMPARE(f.sessions.current().txPackets, quint64(0));
        f.click("mbm_apply");
        QCOMPARE(f.table().size(), 1);
        enable->click();
        QTRY_COMPARE(f.sessions.current().txPackets, quint64(1));
        QCOMPARE(f.sessions.current().frames.last().data, QByteArray::fromHex("010300000001840A"));
        const auto reply = QByteArray::fromHex("0103021234B533");
        QCOMPARE(f.sessions.inject(reply), reply.size());
        auto *val = dlg.findChild<QLabel *>("MbmVal");
        QTRY_COMPARE(val->text(), QString("4660  (0x 1234)"));
        QCOMPARE(f.sessions.add(), 1);
        QVERIFY(!dlg.polling());
        QCOMPARE(val->text(), QString("—"));
        QVERIFY(f.sessions.select(0));
        QVERIFY(dlg.polling());
        QCOMPARE(val->text(), QString("4660  (0x 1234)"));
        enable->click();
        QVERIFY(f.engine.owner(f.sessions.current().id).isEmpty());
    }

    /**
     * readings() - 异常保留上次成功值，广播显示成功，设备标识使用 UTF-8
     */
    void readings()
    {
        Fixture f;
        QVERIFY(f.dialog.applyRules({QVariantMap{{"func", 43}}}));
        f.dialog.showMaster();
        auto *val = f.dialog.findChild<QLabel *>("MbmVal");
        auto *status = f.dialog.findChild<QLabel *>("MbmSt");
        QVERIFY(val && status);
        const auto id = f.sessions.current().id;
        emit f.engine.result(id, "master", 0, {{"status", "mbm_st_ok"},
                                               {"server_id", QByteArray::fromHex("4944ff")}});
        QVERIFY(val->text().contains(QStringLiteral("ID\ufffd")));
        const QVariantMap objects{{"0", QString("温控器").toUtf8()}};
        const QVariantMap device{{"read_code", 1}, {"objects", objects}};
        emit f.engine.result(id, "master", 0, {{"status", "mbm_st_ok"}, {"device_id", device}});
        QVERIFY(val->text().contains("温控器"));
        const auto ok = val->text();
        emit f.engine.result(id, "master", 0, {{"status", "mbm_st_timeout"}});
        QCOMPARE(val->text(), ok);
        QCOMPARE(status->text(), trKey("mbm_st_timeout"));
        emit f.engine.result(id, "master", 0, {{"status", "mbm_st_broadcast"}});
        QCOMPARE(val->text(), trKey("mbm_st_broadcast"));
        QCOMPARE(status->text(), trKey("mbm_st_ok"));
    }

    /**
     * legacySave() - 改名和重载均保持旧表写入行禁用、复合参数不变，轮询只发读请求
     */
    void legacySave()
    {
        Fixture f;
        f.ini.setValue("modbus_master", R"([
            {"func":6,"unit":"0x01","enabled":" OFF ","wval":10},
            {"func":22,"unit":1,"addr":1,"enabled":"no","wval":"0xFF00:1"},
            {"func":43,"unit":1,"enabled":"false","wval":"2:7"},
            {"func":5,"unit":1,"enabled":"0","wval":1},
            {"func":6,"unit":1,"enabled":"","wval":1},
            {"func":3,"unit":"0x01","period":"0x3e8","qty":1,"name":"read"}])");
        f.dialog.reload();
        f.dialog.showMaster();
        const auto rows = f.dialog.findChildren<QWidget *>("ArRow");
        QCOMPARE(rows.size(), 6);
        for (int i = 0; i < rows.size(); ++i)
            QCOMPARE(rows[i]->findChild<QCheckBox *>()->isChecked(), i == 5);
        rows.last()->findChild<QLineEdit *>("mbm_name")->setText("renamed");
        f.click("mbm_apply");
        const auto saved = f.table();
        QCOMPARE(saved.size(), 6);
        QCOMPARE(saved.last().toMap().value("name").toString(), "renamed");
        QCOMPARE(saved.last().toMap().value("period").toInt(), 1000);
        for (int i = 0; i < saved.size(); ++i)
            QCOMPARE(saved[i].toMap().value("enabled").toBool(), i == 5);
        QCOMPARE(Modbus::request(saved[1].toMap(), "rtu", 0).toHex(), "01160001ff0000013a12");
        QCOMPARE(Modbus::request(saved[2].toMap(), "rtu", 0).toHex(), "012b0e02073145");
        f.dialog.reload();
        f.dialog.findChild<QCheckBox *>("ArEnable")->click();
        QTRY_COMPARE(f.sessions.current().txPackets, quint64(1));
        QCOMPARE(f.sessions.current().frames.last().data.toHex(), "010300000001840a");
        f.dialog.findChild<QCheckBox *>("ArEnable")->click();
    }

    /**
     * importedPoll_data() - 旧表的字符串、空数组、缺省值及复合字段对应的原版 RTU 请求
     */
    void importedPoll_data()
    {
        QTest::addColumn<QString>("row");
        QTest::addColumn<QByteArray>("frame");
        QTest::newRow("scalar16") << QString(R"({"func":16,"wval":12})")
                                  << QByteArray("01100000000102000ca655");
        QTest::newRow("nested23")
            << QString(R"({"func":23,"rw":{"write_addr":7,"write_vals":[8],"read_addr":9,"read_qty":2}})")
            << QByteArray("01170009000200070001020008c4e5");
        QTest::newRow("multi16") << QString(R"({"unit":1,"func":16,"wvals":"10,20"})")
                                 << QByteArray("01100000000204000a0014d3a2");
        QTest::newRow("multi23") << QString(R"({"func":23,"write_addr":10,"wvals":"10,20"})")
                                 << QByteArray("011700000001000a000204000a0014973d");
        QTest::newRow("fallback15") << QString(R"({"func":15,"wval":"1,0","wvals":[]})")
                                    << QByteArray("010f0000000201011f57");
        QTest::newRow("fallback16") << QString(R"({"func":16,"wval":"10,20"})")
                                    << QByteArray("01100000000204000a0014d3a2");
        QTest::newRow("fallback23")
            << QString(R"({"func":23,"write_addr":null,"rw":{"write_addr":7},"wvals":[],"wval":"10,20"})")
            << QByteArray("0117000000010007000204000a001456a4");
        QTest::newRow("defaults") << QString(R"({"func":3})") << QByteArray("010300000001840a");
        QTest::newRow("diag") << QString(R"({"func":8,"diag_sub":"","diag_data":9,"wval":2})")
                              << QByteArray("01080000000261ca");
        QTest::newRow("id") << QString(R"({"func":43,"read_code":0,"object_id":7})")
                            << QByteArray("012b0e010731b5");
        QTest::newRow("binary") << QString(R"({"func":6,"wval":"0b11"})") << QByteArray("010600000003c9cb");
        QTest::newRow("octal") << QString(R"({"func":16,"wvals":["0b10","0o10"]})")
                               << QByteArray("011000000002040002000853a9");
        QTest::newRow("separator") << QString(R"({"func":6,"wval":"1_000"})") << QByteArray("0106000003e88974");
    }

    /**
     * importedPoll() - 首次轮询与只改名称后在新窗口重新载入的写入目标和值完全一致
     */
    void importedPoll()
    {
        QFETCH(QString, row);
        QFETCH(QByteArray, frame);
        auto config = "[" + row + "]";
        for (int pass = 0; pass < 2; ++pass) {
            Fixture f;
            f.ini.setValue("modbus_master", config);
            f.dialog.reload();
            f.dialog.showMaster();
            auto *enable = f.dialog.findChild<QCheckBox *>("ArEnable");
            enable->click();
            QTRY_COMPARE(f.sessions.current().txPackets, quint64(1));
            QCOMPARE(f.sessions.current().frames.last().data.toHex(), frame);
            enable->click();
            if (!pass) {
                f.dialog.findChild<QLineEdit *>("mbm_name")->setText("renamed");
                f.click("mbm_apply");
                QCOMPARE(f.table().first().toMap().value("name").toString(), "renamed");
                config = f.ini.value("modbus_master").toString();
            }
        }
    }

    /**
     * invalidWriteReload() - 改变协议触发保存后，无效占位不能丢失或变成可写的零
     */
    void invalidWriteReload()
    {
        Fixture f;
        f.ini.setValue("modbus_master", R"([{"func":16,"wvals":[10,"bad",20]}])");
        f.dialog.reload();
        f.dialog.setVariant("ascii");
        QSettings disk(f.ini.fileName(), QSettings::IniFormat);
        const auto rows = QJsonDocument::fromJson(disk.value("modbus_master").toByteArray()).array();
        QCOMPARE(rows.size(), 1);
        const auto values = rows.first()["wvals"].toArray();
        QCOMPARE(values.size(), 3);
        QVERIFY(values.at(1).isNull());
        auto rule = Modbus::normalizePoll(rows.first().toObject().toVariantMap());
        QVERIFY(Modbus::request(rule, "rtu", 1).isEmpty());
    }

    /**
     * invalidImportedPoll() - 非法多写不能拆成单字，显式错误诊断值和写地址不能回退
     */
    void invalidImportedPoll()
    {
        Fixture f;
        const QString config = R"([
            {"unit":1,"func":15,"wvals":"10"},
            {"unit":1,"func":16,"wvals":"99999"},
            {"unit":1,"func":16,"wvals":[1,"",2]},
            {"unit":1,"func":23,"qty":1,"write_addr":null,"wvals":[10]},
            {"unit":1,"func":8,"diag_data":3,"wval":null}])";
        f.ini.setValue("modbus_master", config);
        f.dialog.reload();
        f.dialog.showMaster();
        QSignalSpy results(&f.engine, &ModbusEngine::result);
        auto *enable = f.dialog.findChild<QCheckBox *>("ArEnable");
        enable->click();
        QTRY_VERIFY(results.size() >= 5);
        enable->click();
        QCOMPARE(f.sessions.current().txPackets, quint64(0));
        const auto before = f.ini.value("modbus_master");
        const auto rows = f.dialog.findChildren<QWidget *>("ArRow");
        QCOMPARE(rows.size(), 5);
        for (auto *row : rows) {
            QVERIFY(!row->findChild<QLineEdit *>("mbm_qty")->text().contains("-1"));
            row->findChild<QLineEdit *>("mbm_name")->setText("renamed");
            f.click("mbm_apply");
            QCOMPARE(f.ini.value("modbus_master"), before);
            row->findChild<QCheckBox *>()->setChecked(false);
        }
        f.click("mbm_apply");
        for (const auto &row : f.table()) {
            QVERIFY(!row.toMap().value("enabled").toBool());
            QVERIFY(row.toMap().contains("draft_qty"));
        }
    }

    /**
     * invalidFunction() - 小数或未知功能码按旧版回退为读取，不能取整成单写或多写
     */
    void invalidFunction()
    {
        Fixture f;
        f.ini.setValue("modbus_master", R"([
            {"unit":1,"func":5.9,"qty":1,"wval":10},
            {"unit":1,"func":15.9,"qty":1,"wvals":[20]},
            {"unit":1,"func":99,"qty":1,"wval":30}])");
        f.dialog.reload();
        f.dialog.showMaster();
        const auto functions = f.dialog.findChildren<QComboBox *>("mbm_func");
        QCOMPARE(functions.size(), 3);
        for (auto *box : functions)
            QCOMPARE(box->currentData().toInt(), 3);
        f.dialog.findChild<QLineEdit *>("mbm_name")->setText("changed");
        f.click("mbm_apply");
        for (const auto &row : f.table())
            QCOMPARE(Modbus::request(row.toMap(), "rtu", 0).toHex(), "010300000001840a");
        QCOMPARE(f.sessions.current().txPackets, quint64(0));
    }

    /**
     * disabledDraft() - 禁用行保留非法输入，重新启用仍检查范围和省略项
     */
    void disabledDraft()
    {
        Fixture f;
        QVERIFY(f.dialog.applyRules({QVariantMap{{"func", 43}, {"enabled", false}}}));
        f.dialog.showMaster();
        auto *qty = f.dialog.findChild<QLineEdit *>("mbm_qty");
        auto *enable = f.dialog.findChild<QWidget *>("ArRow")->findChild<QCheckBox *>();
        QVERIFY(qty && enable);
        qty->setText("256:");
        f.click("mbm_apply");
        QCOMPARE(f.table().first().toMap().value("draft_qty").toString(), "256:");
        enable->click();
        f.click("mbm_apply");
        QVERIFY(!f.table().first().toMap().value("enabled").toBool());
        qty->setText("255:");
        f.click("mbm_apply");
        QCOMPARE(f.table().first().toMap().value("read_code").toInt(), 255);
        QCOMPARE(f.table().first().toMap().value("object_id").toInt(), 0);
        qty->setText(":42");
        f.click("mbm_apply");
        QCOMPARE(f.table().first().toMap().value("read_code").toInt(), 1);
        QCOMPARE(f.table().first().toMap().value("object_id").toInt(), 42);
    }

    /**
     * edit() - 核对复合写入参数、整组拒绝和跨视图行号
     */
    void edit()
    {
        Fixture f;
        auto &dlg = f.dialog;
        QVERIFY(dlg.applyRules({QVariantMap{{"func", 3}, {"name", "A"}},
                                QVariantMap{{"func", 4}, {"name", "B"}, {"group", "other"}}}));
        dlg.showMaster();
        auto *func = dlg.findChild<QComboBox *>("mbm_func");
        auto *qty = dlg.findChild<QLineEdit *>("mbm_qty");
        func->setCurrentIndex(func->findData(23));
        qty->setText("3 @ 10 : 1 xx 2");
        f.click("mbm_apply");
        QCOMPARE(f.table().at(0).toMap().value("func").toInt(), 3);
        QVERIFY(!dlg.applyDevice({{"func", 2}}));
        qty->setText("3 @ 10 : 1 0x12 2");
        f.click("mbm_apply");
        const auto row = f.table().first().toMap();
        QCOMPARE(row.value("write_addr").toInt(), 10);
        QCOMPARE(row.value("wvals").toList().at(1).toInt(), 18);
        QCOMPARE(row.value("qty").toInt(), 3);
        QCOMPARE(f.table().last().toMap().value("name").toString(), QString("B"));
        dlg.findChild<QTabBar *>()->setCurrentIndex(1);
        QCOMPARE(dlg.findChild<QLineEdit *>("mbm_name")->text(), QString("B"));
        setUiLanguage("en");
        dlg.refresh();
        QCOMPARE(dlg.findChild<QComboBox *>("mbm_func")->currentData().toInt(), 4);
        setUiLanguage("zh");
        dlg.refresh();
        QCOMPARE(f.sessions.current().txPackets, quint64(0));
    }

    /**
     * once() - 一次性读写、输入边界及取消均不改动轮询表
     */
    void once()
    {
        Fixture f;
        auto &dlg = f.dialog;
        dlg.showMaster();
        auto *func = dlg.findChild<QComboBox *>("mbm_os_func");
        QCOMPARE(func->count(), 6);
        func->setCurrentIndex(func->findData(5));
        auto *qty = dlg.findChild<QLineEdit *>("mbm_os_qty");
        qty->setText("2");
        f.click("mbm_os_run");
        QCOMPARE(f.sessions.current().txPackets, quint64(0));
        qty->setText("1");
        dlg.setVariant("ascii");
        f.click("mbm_os_run");
        QTRY_COMPARE(f.sessions.current().txPackets, quint64(1));
        QCOMPARE(f.sessions.current().frames.last().data, QByteArray(":01050000FF00FB\r\n"));
        f.click("mbm_os_cancel");
        QVERIFY(f.engine.owner(f.sessions.current().id).isEmpty());
        QVERIFY(f.table().isEmpty());
    }

    /**
     * viewMenu() - 复核视图去重上限、取消删除时的草稿和确认后的分组恢复
     */
    void viewMenu()
    {
        Fixture f;
        auto &dlg = f.dialog;
        QStringList views;
        for (int i = 0; i < 20; ++i)
            views << "" << "A";
        views << "R&D";
        for (int i = 0; i < 35; ++i)
            views << "G" + QString::number(i);
        f.ini.setValue("modbus_master_views", QJsonDocument::fromVariant(views).toJson());
        f.ini.setValue("modbus_master", R"([{"name":"saved","group":"A","func":3}])");
        dlg.reload();
        dlg.showMaster();
        auto *tabs = dlg.findChild<QTabBar *>();
        QVERIFY(tabs);
        QCOMPARE(tabs->count(), 33);
        QCOMPARE(tabs->tabText(2), QString("R&&D"));
        tabs->setCurrentIndex(1);
        auto *draft = dlg.findChild<QLineEdit *>("mbm_name");
        QVERIFY(draft);
        draft->setText("draft");
        auto add = [&](QString text, bool accept) {
            QObject callbacks;
            bool asked = false;
            QTimer::singleShot(20, &callbacks, [&] {
                if (auto *box = qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
                    asked = true;
                    box->setTextValue(text);
                    if (accept)
                        box->accept();
                    else
                        box->reject();
                }
            });
            f.click("+");
            QVERIFY(asked);
        };
        add("cancelled", false);
        add("overflow", true);
        QCOMPARE(tabs->currentIndex(), 1);
        QCOMPARE(f.table().first().toMap()["name"].toString(), QString("saved"));
        auto remove = [&](bool confirm) {
            QObject callbacks;
            bool safe = false;
            QTimer::singleShot(20, &callbacks, [&] {
                if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                    safe = box->defaultButton() == box->button(QMessageBox::No);
                    if (confirm)
                        box->button(QMessageBox::Yes)->click();
                    else
                        QTest::keyClick(box, Qt::Key_Escape);
                }
            });
            f.click("-");
            QVERIFY(safe);
        };
        remove(false);
        QCOMPARE(f.table().first().toMap()["name"].toString(), QString("saved"));
        QCOMPARE(draft->text(), QString("draft"));
        QCOMPARE(tabs->currentIndex(), 1);
        remove(true);
        QCOMPARE(tabs->count(), 32);
        QCOMPARE(f.table().first().toMap()["name"].toString(), QString("draft"));
        QVERIFY(f.table().first().toMap()["group"].toString().isEmpty());
        add(" R&D ", true);
        QCOMPARE(tabs->currentIndex(), 1);
        QCOMPARE(tabs->count(), 32);
        add("added", true);
        dlg.reload();
        QCOMPARE(tabs->count(), 33);
        QCOMPARE(tabs->tabText(32), QString("added"));
        QCOMPARE(f.sessions.current().txPackets, quint64(0));
    }

    /**
     * legacySlaveValues() - 在虚拟链路上核对窗口加载及再次确认后的线圈、寄存器和原始标识
     */
    void legacySlaveValues()
    {
        Fixture f;
        auto &s = f.sessions;
        s.current().otherPreferences["ar_enabled"] = true;
        f.ini.setValue("autoreply_modbus", R"({"on":true,"addr":1,"coils":{"0":2,"1":"true","2":0,
              "3":"0","4":"false","5":" OFF ","6":"no","7":"unknown"},
            "holding":{"0":1.9},"server_id":[65,66]})");
        f.dialog.reload();
        const auto check = [&](int func, int qty, const QByteArray &body) {
            const auto frame = Modbus::request({{"unit", 1}, {"func", func}, {"addr", 0}, {"qty", qty}}, "rtu", 0);
            const auto before = s.current().txPackets;
            QCOMPARE(s.inject(frame), frame.size());
            QTRY_COMPARE(s.current().txPackets, before + 1);
            QCOMPARE(s.current().frames.last().data.chopped(2).toHex(), body);
        };
        for (int pass = 0; pass < 2; ++pass) {
            check(1, 8, "01010103");
            check(3, 1, "0103020001");
            check(17, 1, "0111034142ff");
            if (!pass) {
                QString text;
                QTimer::singleShot(0, &f, [&] {
                    auto *dlg = f.findChild<QDialog *>("ModbusSlaveDialog");
                    text = dlg->findChild<QLineEdit *>("ar_modbus_server_id")->text();
                    f.click("ok");
                    if (dlg->isVisible())
                        dlg->reject();
                });
                f.dialog.showSlave();
                QCOMPARE(text, "AB");
                const auto saved = QJsonDocument::fromJson(f.ini.value("autoreply_modbus").toByteArray());
                QCOMPARE(saved.toVariant().toMap().value("server_id").toList(), QVariantList({65, 66}));
                f.dialog.reload();
            }
        }
    }

    /**
     * legacyDeviceLinks() - 编辑并恢复设备定义，实际主站响应仅触发匹配地址和合法位域
     */
    void legacyDeviceLinks()
    {
        Fixture f;
        f.ini.setValue("device_registers", R"([
            {"name":"other","address":"1_0"},
            {"name":"here","enabled":null,"address":0,"bitfields":"01:1:wrong,0o1:1:flag"}])");
        f.ini.setValue("modbus_master", R"([{"func":3,"unit":1,"addr":0,"qty":1}])");
        f.dialog.reload();
        f.dialog.showMaster();
        DeviceCenter center(&f, f.ini, f.sessions, f.engine, f.dialog);
        center.setAttribute(Qt::WA_DontShowOnScreen);
        center.show();
        auto *table = center.findChild<QTableWidget *>("DeviceRegisterTable");
        QVERIFY(table);
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 4)->text(), "10");
        QCOMPARE(table->item(1, 0)->checkState(), Qt::Checked);
        table->item(1, 1)->setText("renamed");
        center.flushPending();
        center.reload();
        QCOMPARE(table->item(0, 4)->text(), "10");
        QCOMPARE(table->item(1, 1)->text(), "renamed");
        QSignalSpy samples(&center, &DeviceCenter::measurements);
        QSignalSpy decoded(&center, &DeviceCenter::decoded);
        auto *enable = f.dialog.findChild<QCheckBox *>("ArEnable");
        enable->click();
        QTRY_COMPARE(f.sessions.current().txPackets, quint64(1));
        QCOMPARE(f.sessions.current().frames.last().data.toHex(), "010300000001840a");
        const auto reply = QByteArray::fromHex("01030200023985");
        QCOMPARE(f.sessions.inject(reply), reply.size());
        QTRY_COMPARE(samples.size(), 1);
        QCOMPARE(decoded.size(), 1);
        QCOMPARE(decoded.first(), samples.first());
        const auto rows = samples.first()[1].toList();
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows[0].toMap().value("tag").toString(), "renamed");
        QCOMPARE(rows[0].toMap().value("value").toDouble(), 2.);
        QCOMPARE(rows[1].toMap().value("tag").toString(), "renamed.flag");
        QCOMPARE(rows[1].toMap().value("value").toUInt(), 1u);
        enable->click();
    }

    /**
     * slaveReapply() - 从机确认重建寄存器与一次性异常计数，切页、取消和刷新保留运行值
     */
    void slaveReapply()
    {
        Fixture f;
        f.sessions.current().otherPreferences["ar_enabled"] = true;
        QTimer::singleShot(0, &f, [&] {
            auto *dlg = f.findChild<QDialog *>("ModbusSlaveDialog");
            dlg->findChild<QCheckBox *>("ar_modbus_on")->click();
            dlg->findChild<QCheckBox *>("ar_modbus_exc_on")->click();
            dlg->findChild<QLineEdit *>("ar_modbus_exc_funcs")->setText("3");
            dlg->findChild<QComboBox *>("ar_modbus_exc_mode")->setCurrentIndex(1);
            f.click("ar_modbus_slaves_add");
            dlg->findChild<QLineEdit *>("extra")->setText(R"({"holding":{"0001":10}})");
            f.click("ok");
            if (dlg->isVisible())
                dlg->reject();
        });
        f.dialog.showSlave();
        auto &s = f.sessions;
        QVERIFY(f.engine.slave(s.current().id).value("on").toBool());
        const auto read = Modbus::request({{"unit", 1}, {"func", 3}, {"addr", 1}, {"qty", 1}}, "rtu", 0);
        const auto write = Modbus::request({{"unit", 1}, {"func", 6}, {"addr", 1}, {"wval", 20}}, "rtu", 0);
        const auto check = [&](const QByteArray &frame, const QByteArray &body) {
            const auto before = s.current().txPackets;
            QCOMPARE(s.inject(frame), frame.size());
            QTRY_COMPARE(s.current().txPackets, before + 1);
            QCOMPARE(s.current().frames.last().data.chopped(2).toHex(), body);
        };
        check(read, "018304");
        check(read, "010302000a");
        check(write, "010600010014");
        QCOMPARE(s.add(), 1);
        QVERIFY(s.select(0));
        f.dialog.refresh();
        QTimer::singleShot(0, &f, [&] { f.click("cancel"); });
        f.dialog.showSlave();
        check(read, "0103020014");
        const auto applied = f.engine.slave(s.current().id);
        QTimer::singleShot(0, &f, [&] { f.click("ok"); });
        f.dialog.showSlave();
        QCOMPARE(f.engine.slave(s.current().id), applied);
        check(read, "018304");
        check(read, "010302000a");
    }

    /**
     * slaveValidation() - 连续输入错误不得关窗、覆盖已应用配置或放宽异常过滤
     */
    void slaveValidation()
    {
        Fixture f;
        const auto before = f.ini.value("autoreply_modbus");
        int rejected = 0;
        QTimer::singleShot(10, &f, [&] {
            auto *dlg = f.findChild<QDialog *>("ModbusSlaveDialog");
            if (!dlg)
                return;
            auto *error = dlg->findChild<QLabel *>("SlaveInputError");
            const auto check = [&](const QString &key, const QString &bad, const QString &good) {
                auto *field = dlg->findChild<QLineEdit *>(key);
                if (!field || !error)
                    return;
                error->hide();
                field->setText(bad);
                f.click("ok");
                if (dlg->isVisible() && error->isVisible() && f.ini.value("autoreply_modbus") == before)
                    ++rejected;
                field->setText(good);
            };
            check("ar_modbus_addr", "248", "1");
            check("ar_modbus_exc_code", "0", "4");
            check("ar_modbus_exc_n", "-2", "2");
            check("ar_modbus_exc_funcs", "3;bad", "3;0x06");
            check("ar_modbus_exc_addrs", "65536", "65535");
            check("ar_modbus_exc_addrs", ",;", "65535");
            dlg->findChild<QLineEdit *>("start")->setText("65535");
            check("values", "1,2", "1");
            f.click("ar_modbus_dyn_add");
            check("addr", "-1", "0");
            check("period_ms", "nan", "1000");
            dlg->findChild<QLineEdit *>("min")->setText("10");
            check("max", "9", "10");
            f.click("ar_modbus_slaves_add");
            check("extra", "[]", "{}");
            f.click("ar_modbus_slaves_add");
            f.click("ok");
            if (dlg->isVisible() && error && error->text() == trKey("ar_modbus_slaves_bad"))
                ++rejected;
            f.click("cancel");
        });
        f.dialog.showSlave();
        QCOMPARE(rejected, 12);
        QCOMPARE(f.ini.value("autoreply_modbus"), before);
        QTimer::singleShot(10, &f, [&] {
            auto *dlg = f.findChild<QDialog *>("ModbusSlaveDialog");
            dlg->findChild<QLineEdit *>("ar_modbus_exc_funcs")->setText("3;0x06");
            dlg->findChild<QLineEdit *>("ar_modbus_exc_addrs")->setText("0,65535");
            f.click("ar_modbus_dyn_add");
            for (const auto *key : {"step", "max", "period_ms"})
                dlg->findChild<QLineEdit *>(key)->setText("0");
            f.click("ok");
            if (dlg->isVisible())
                dlg->reject();
        });
        f.dialog.showSlave();
        f.dialog.reload();
        const auto cfg = QJsonDocument::fromJson(f.ini.value("autoreply_modbus").toByteArray()).toVariant().toMap();
        const auto filters = cfg.value("exception").toMap();
        QCOMPARE(filters.value("funcs").toList(), QVariantList({3, 6}));
        QCOMPARE(filters.value("addrs").toList(), QVariantList({0, 65535}));
        const auto dyn = cfg.value("dynamics").toList().value(0).toMap();
        QCOMPARE(dyn.value("max").toInt(), 0);
        QCOMPARE(dyn.value("step").toInt(), 1);
        QCOMPARE(dyn.value("period_ms").toInt(), 1000);
        QCOMPARE(f.sessions.current().txPackets, quint64(0));
    }

    /**
     * restore() - 还原后台轮询意愿和未在从机表暴露的动态参数
     */
    void restore()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("restore.ini"), QSettings::IniFormat);
        SessionStore store;
        store.preferences(0)["mbm_wanted"] = true;
        QCOMPARE(store.add(), 1);
        store.save(ini);
        ini.setValue("modbus_master_on", true);
        ini.setValue("autoreply_modbus", R"({"dynamics":[{"mode":"random","phase":0.25,"seed":11}]})");
        SessionStore sessions;
        QVERIFY(sessions.restore(ini));
        ModbusEngine engine(sessions);
        Fixture host;
        ModbusTools tools(&host, ini, sessions, engine);
        QVERIFY(!tools.polling());
        QVERIFY(sessions.select(0));
        QVERIFY(tools.polling());
        QTimer::singleShot(0, &host, [&] { host.click("ok"); });
        tools.showSlave();
        const auto values = engine.slave(sessions.current().id).value("dynamics").toList();
        QCOMPARE(values.size(), 1);
        QCOMPARE(values.first().toMap().value("phase").toDouble(), 0.25);
        QCOMPARE(values.first().toMap().value("seed").toInt(), 11);
        QCOMPARE(sessions.current().txPackets, quint64(0));
    }

    /**
     * slave() - 应答只在选中会话启动，复核动态和异常配置及真实响应字节
     */
    void slave()
    {
        Fixture f;
        QTimer::singleShot(0, &f, [&] {
            auto *slave = f.findChild<QDialog *>("ModbusSlaveDialog");
            if (!slave)
                return;
            capture(slave, "modbus-slave");
            slave->findChild<QCheckBox *>("ar_modbus_on")->click();
            slave->findChild<QLineEdit *>("values")->setText("0x1234, 10");
            f.click("ar_modbus_dyn_add");
            slave->findChild<QLineEdit *>("addr")->setText("2");
            slave->findChild<QLineEdit *>("max")->setText("0");
            slave->findChild<QCheckBox *>("ar_modbus_exc_on")->click();
            slave->findChild<QLineEdit *>("ar_modbus_exc_funcs")->setText("6");
            slave->findChild<QComboBox *>("ar_modbus_exc_mode")->setCurrentIndex(1);
            f.click("ok");
        });
        f.dialog.showSlave();
        QVERIFY(f.dialog.slaveEnabled());
        const auto id = f.sessions.current().id;
        QVERIFY(!f.sessions.current().otherPreferences.value("ar_enabled").toBool());
        QVERIFY(!f.engine.slave(id).value("on").toBool());
        f.sessions.current().otherPreferences["ar_enabled"] = true;
        f.dialog.refresh();
        const auto config = f.engine.slave(id);
        QCOMPARE(config.value("holding").toMap().value("1").toInt(), 10);
        QCOMPARE(config.value("dynamics").toList().first().toMap().value("max").toInt(), 0);
        QCOMPARE(config.value("exception").toMap().value("mode").toString(), QString("once"));
        QCOMPARE(f.sessions.inject(QByteArray::fromHex("010300000001840A")), 8);
        QTRY_COMPARE(f.sessions.current().txPackets, quint64(1));
        QCOMPARE(f.sessions.current().frames.last().data, QByteArray::fromHex("0103021234B533"));
        QCOMPARE(f.sessions.add(), 1);
        QVERIFY(f.sessions.openVirtual(false));
        QVERIFY(!f.engine.slave(f.sessions.current().id).value("on").toBool());
        QVERIFY(f.engine.slave(id).value("on").toBool());
        QVERIFY(f.sessions.select(0));
        f.sessions.current().otherPreferences["ar_enabled"] = false;
        f.dialog.refresh();
        QVERIFY(!f.engine.slave(id).value("on").toBool());
    }
};

QTEST_MAIN(ModbusToolsTest)
#include "modbus_tools_test.moc"
