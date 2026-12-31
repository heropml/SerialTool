/*
 * trigger_tools_test.cpp - 验证 M6 工作台、告警计数、独占接管与导入授权。
 *
 * 使用独立临时配置和内存会话。外部动作只交给信号记录器。
 */
#include "ui_state.h"
#include "automation/import_gate.h"
#include "automation/trigger_match.h"
#include "modbus/modbus_engine.h"
#include "ui/main_window.h"
#include "ui/resources.h"
#include "ui/trigger_tools.h"
#include <QComboBox>
#include <QDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTextEdit>
#include <QUdpSocket>
#include <QtTest>

namespace {
/**
 * click() - 通过稳定键激活工作台或编辑器中的按钮
 * @w: 受测窗口
 * @key: 工具键或翻译键
 */
void click(QWidget &w, const QString &key)
{
    for (auto *b : w.findChildren<QPushButton *>()) {
        if (b->property("ui_key").toString() == key || b->property("tool").toString() == key) {
            b->click();
            return;
        }
    }
    QFAIL(qPrintable(key));
}

/**
 * capture() - 将原生窗口渲染到可选的对照目录
 * @w: 已显示的窗口
 * @name: 文件名，不含扩展名
 */
void capture(QWidget &w, const QString &name)
{
    const auto dir = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
    if (dir.isEmpty())
        return;
    QVERIFY(QDir().mkpath(dir));
    QTest::qWait(180);
    QVERIFY(captureUiState(&w, dir + "/" + name + ".png"));
}
}

class TriggerTest final : public QObject {
    Q_OBJECT

    /**
     * eventFilter() - 首次布局时隐藏真实桌面窗口
     * @object: Qt 事件目标
     * @event: 事件循环持有的事件
     *
     * Return: 假，事件继续传递。
     */
    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (event->type() == QEvent::Polish)
            if (auto *dialog = qobject_cast<QDialog *>(object))
                dialog->setAttribute(Qt::WA_DontShowOnScreen);
        return false;
    }

private slots:
    /**
     * initTestCase() - 禁用实际端口并对齐原版字体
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
     * dialogs() - 验证工作台所有入口、编辑去抖、即时关闭、装饰标记与持久化
     */
    void dialogs()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("preview.ini"),QSettings::IniFormat);
        MainWindow win(ini);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        for (const QString key : {"ar_title","seq_title","sc_title","trg_title"}) {
            click(win, key);
            QDialog *shown = nullptr;
            for (auto *d : win.findChildren<QDialog *>())
                if (d->isVisible() && d->windowTitle() == trKey(key))
                    shown = d;
            QVERIFY2(shown,qPrintable(key));
            if (key != "trg_title") {
                shown->close();
                continue;
            }
            capture(*shown, "triggers");
            click(*shown,"trg_add");
            capture(*shown, "trigger-editor");
            for (auto *widget : shown->findChildren<QWidget *>()) {
                const auto key = widget->property("triggerField").toString();
                if (key == "beep" || key == "notify" || key == "mark")
                    widget->setProperty("checked", key == "mark");
                if (key == "pattern")
                    widget->setProperty("text", "FAULT");
            }
            shown->close();
        }
        QVERIFY(ini.value("triggers").toString().contains("FAULT"));
        auto *sessions = win.findChild<SessionStore *>();
        QVERIFY(sessions && sessions->openVirtual(false));
        auto *alerts = win.findChild<TriggerTools *>();
        QVERIFY(alerts && alerts->active());
        QSignalSpy markers(alerts, &TriggerTools::marker);
        QCOMPARE(sessions->inject("FAULT"), 5);
        QTRY_COMPARE(markers.size(),1);
        const auto editors = win.findChildren<QTextEdit *>();
        QTRY_VERIFY(std::any_of(editors.cbegin(), editors.cend(), [](auto *edit) {
            return edit->toPlainText().contains("⚠");
        }));
        QCOMPARE(sessions->current().frames.size(), 1);
        QCOMPARE(sessions->current().txBytes, 0);
        alerts->showDialog();
        auto *dialog = win.findChild<QDialog *>("TriggersDialog");
        QVERIFY(dialog);
        auto *list = dialog->findChild<QListWidget *>();
        QVERIFY(list && list->count() == 1);
        QVERIFY(list->item(0)->text().endsWith("×1"));
        dialog->close();
        win.close();
    }

    /**
     * actionCounts() - 背压丢弃数只包含非空且显式启用的外部动作
     */
    void actionCounts()
    {
        QVariantMap rule{{"webhook", true}, {"run_cmd_on", true}, {"run_cmd", "  "}};
        QCOMPARE(Trigger::actionCount(rule), 0);
        rule["webhook_url"] = "https://example.invalid";
        QCOMPARE(Trigger::actionCount(rule), 1);
        rule["run_cmd"] = "test";
        QCOMPARE(Trigger::actionCount(rule), 2);
        rule["webhook"] = false;
        QCOMPARE(Trigger::actionCount(rule), 1);
    }

    /**
     * numericLimits() - 恢复超大阈值、错误模式、Unicode 边界和 HEX 正则冲突
     */
    void numericLimits()
    {
        const QString huge(50, '9');
        const auto label = QString(99, 'a') + QString::fromUtf8("🙂");
        auto rule = Trigger::normalize({{"name",label + "X"},{"mode",2.8},{"scope"," Tx "},
                                        {"min_hits",huge},{"every_n","2147483648"},{"cooldown",huge}});
        QCOMPARE(rule["name"].toString(), label);
        QCOMPARE(rule["mode"].toInt(), 0);
        QCOMPARE(rule["scope"].toString(), QString("tx"));
        QCOMPARE(rule["min_hits"].toInt(), 1000000);
        QCOMPARE(rule["every_n"].toInt(), 1000000);
        QCOMPARE(rule["cooldown"].toInt(), 3600000);
        rule = Trigger::normalize({{"mode",3},{"hex","yes"},{"min_hits","-99"},
                                   {"every_n","3.0"},{"cooldown",huge + "x"}});
        QCOMPARE(rule["mode"].toInt(), 0);
        QCOMPARE(rule["min_hits"].toInt(), 1);
        QCOMPARE(rule["every_n"].toInt(), 1);
        QCOMPARE(rule["cooldown"].toInt(), 3000);
        QTemporaryDir dir;
        QSettings ini(dir.filePath("threshold.ini"), QSettings::IniFormat);
        ini.setValue("triggers", R"([{"pattern":"OK","mark":true,"notify":false,"beep":false,
                                      "min_hits":"99999999999999"}])");
        SessionStore sessions;
        QWidget parent;
        TriggerTools alerts(&parent, ini, sessions);
        QSignalSpy marks(&alerts, &TriggerTools::marker);
        QVERIFY(sessions.openVirtual(false));
        QCOMPARE(sessions.inject("OK"), 2);
        QTRY_COMPARE(alerts.hits(0), 1);
        QCOMPARE(marks.count(), 0);
    }

    /**
     * legacyThresholds() - 带分隔符的旧门限和匹配方式不能回退为首包打标
     */
    void legacyThresholds()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("limits.ini"), QSettings::IniFormat);
        ini.setValue("triggers", R"([
            {"pattern":"A","min_hits":"1_000","mark":true,"beep":false,"notify":false},
            {"pattern":"A","mode":"0_1","mark":true,"beep":false,"notify":false},
            {"pattern":"A","every_n":"0_2","mark":true,"beep":false,"notify":false}])");
        QWidget parent;
        SessionStore sessions;
        TriggerTools alerts(&parent, ini, sessions);
        QSignalSpy marks(&alerts, &TriggerTools::marker);
        QVERIFY(sessions.openVirtual(false));
        sessions.inject("ABC");
        QTRY_COMPARE(alerts.hits(0), 1);
        QCOMPARE(alerts.hits(1), 0);
        QCOMPARE(marks.count(), 0);
        sessions.inject("A");
        QTRY_COMPARE(marks.count(), 2);
        QCOMPARE(alerts.hits(1), 1);
        QCOMPARE(alerts.hits(2), 2);
        const auto rule = Trigger::normalize({{"cooldown", "5_000"}, {"every_n", "0__2"}});
        QCOMPARE(rule.value("cooldown").toInt(), 5000);
        QCOMPARE(rule.value("every_n").toInt(), 1);
    }

    /**
     * exactBoundaries() - 拆开的 UTF-8 签名、全角 HEX 分隔符和正则绝对结尾
     */
    void exactBoundaries()
    {
        for (const QString codec : {"utf-8", "auto"}) {
            QTemporaryDir dir;
            QSettings ini(dir.filePath("boundaries.ini"), QSettings::IniFormat);
            ini.setValue("triggers", R"([
                {"pattern":"OK","mode":1,"beep":false,"notify":false},
                {"pattern":"4F\u30004B","hex":true,"beep":false,"notify":false},
                {"pattern":"OK\\Z","mode":3,"beep":false,"notify":false}])");
            QWidget parent;
            SessionStore sessions;
            TriggerTools alerts(&parent, ini, sessions);
            QVERIFY(sessions.openVirtual(false));
            sessions.current().display["encoding"] = codec;
            sessions.inject(QByteArray::fromHex("efbb"));
            QTRY_COMPARE(sessions.current().rxPackets, 1u);
            sessions.inject(QByteArray::fromHex("bf4f4b"));
            QTRY_COMPARE(sessions.current().rxPackets, 2u);
            QCOMPARE(alerts.hits(0), 0);
            QCOMPARE(alerts.hits(1), 1);
            QCOMPARE(alerts.hits(2), 1);
            sessions.inject("OK\n");
            QTRY_COMPARE(sessions.current().rxPackets, 3u);
            QCOMPARE(alerts.hits(0), 1);
            QCOMPARE(alerts.hits(1), 2);
            QCOMPARE(alerts.hits(2), 1);
            sessions.inject("OK");
            QTRY_COMPARE(alerts.hits(2), 2);
        }
        QVERIFY(Trigger::regex(R"(OK\\Z)").match(R"(OK\Z)").hasMatch());
        QVERIFY(Trigger::regex("OK$").match("OK\n").hasMatch());
    }

    /**
     * streams() - 验证拆帧、半字符、ANSI、方向、阈值、次数与跨会话冷却隔离
     */
    void streams()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("test.ini"),QSettings::IniFormat);
        ini.setValue("triggers", R"([
            {"pattern":"ERROR","scope":"both","min_hits":2,"every_n":2,"cooldown":30000,
             "beep":false,"notify":false,"run_cmd_on":true,"run_cmd":"test {hits}"},
            {"pattern":"0x52,52","hex":true,"beep":false,"notify":false},
            {"pattern":"^ERROR","mode":3,"beep":false,"notify":false},
            {"pattern":"警报","beep":false,"notify":false},
            {"pattern":"ERROR","mode":1,"scope":"tx","beep":false,"notify":false},
            {"pattern":"ERROR","mode":2,"beep":false,"notify":false}
        ])");
        QWidget owner;
        SessionStore sessions;
        TriggerTools alerts(&owner, ini, sessions);
        QSignalSpy events(&alerts, &TriggerTools::externalRequested);
        for (int i = 0; i < 2; ++i) {
            if (i)
                QVERIFY(sessions.add() >= 0);
            QVERIFY(sessions.openVirtual(false));
            const auto id = sessions.current().id;
            sessions.inject("\x1b[3");
            sessions.inject("2mER");
            sessions.inject("ROR");
            sessions.inject("!");
            QTRY_COMPARE(alerts.hits(0,id), 1);
            QCOMPARE(alerts.hits(1,id), 1);
            QCOMPARE(alerts.hits(5,id), 0);
            QCOMPARE(events.size(),i);
            QVERIFY(sessions.sendBytes(" ERROR\r\n").isEmpty());
            QCOMPARE(events.size(),i+1);
            const auto event = events.last().first().toMap();
            QCOMPARE(event["session"].toString(),id);
            QCOMPARE(event["hits"].toInt(),2);
            QCOMPARE(event["direction"].toString(),"tx");
            sessions.inject("ERROR\n");
            sessions.inject("ERROR\n");
            const auto bytes = QStringLiteral("警报").toUtf8();
            sessions.inject(bytes.left(2));
            sessions.inject(bytes.mid(2));
            QTRY_COMPARE(alerts.hits(3,id), 1);
            QCOMPARE(alerts.hits(0,id), 4);
            /* 原版的正则也在拼接流上补查一次，首包 ER 与第二包 ROR 合计一次。 */
            QCOMPARE(alerts.hits(2,id), 3);
            QCOMPARE(alerts.hits(4,id), 1);
            QCOMPARE(alerts.hits(5,id), 2);
            QCOMPARE(events.size(),i+1);
        }
        QCOMPARE(alerts.hits(0), 8);
        alerts.reload();
        QCOMPARE(alerts.hits(0), 0);
    }

    /**
     * udpBoundary() - 本机数据报尾部的不完整字符不可使全等规则误报
     */
    void udpBoundary()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("udp.ini"), QSettings::IniFormat);
        ini.setValue("triggers", R"([{"pattern":"OK","mode":1,"beep":false,"notify":false}])");
        QWidget owner;
        SessionStore sessions;
        TriggerTools alerts(&owner, ini, sessions);
        QUdpSocket probe, sender;
        QVERIFY(probe.bind(QHostAddress::LocalHost, 0));
        const auto port = probe.localPort();
        probe.close();
        auto &s = sessions.current();
        s.protocol = "UDP";
        s.fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", port}, {"net_use_remote", false}};
        s.display["encoding"] = "utf-8";
        sessions.openLink();
        QTRY_VERIFY(s.open);
        QCOMPARE(sender.writeDatagram(QByteArray::fromHex("4f4be4"), QHostAddress::LocalHost, port), 3);
        QTRY_COMPARE(s.rxPackets, 1u);
        QCOMPARE(alerts.hits(0), 0);
        QCOMPARE(sender.writeDatagram(QByteArray("OK"), QHostAddress::LocalHost, port), 2);
        QTRY_COMPARE(alerts.hits(0), 1);
        s.display["encoding"] = "gbk";
        QCOMPARE(sender.writeDatagram(QByteArray::fromHex("4f4bd6"), QHostAddress::LocalHost, port), 3);
        QTRY_COMPARE(s.rxPackets, 3u);
        QCOMPARE(alerts.hits(0), 1);
        QCOMPARE(sender.writeDatagram(QByteArray("OK"), QHostAddress::LocalHost, port), 2);
        QTRY_COMPARE(alerts.hits(0), 2);
        s.display["encoding"] = "auto";
        QCOMPARE(sender.writeDatagram(QByteArray::fromHex("4f4be4"), QHostAddress::LocalHost, port), 3);
        QTRY_COMPARE(s.rxPackets, 5u);
        QCOMPARE(alerts.hits(0), 2);
        sessions.closeLink();
    }

    /**
     * changeCodec() - 切回原编码不复用旧尾部，保留本会话命中数及后台会话尾部
     */
    void changeCodec()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("codec.ini"), QSettings::IniFormat);
        ini.setValue("triggers", R"([{"pattern":"ERROR","beep":false,"notify":false}])");
        MainWindow win(ini);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        auto *sessions = win.findChild<SessionStore *>();
        auto *alerts = win.findChild<TriggerTools *>();
        auto *codec = win.findChild<QComboBox *>("cb_encoding");
        QVERIFY(sessions && alerts && codec);
        QVERIFY(sessions->openVirtual(false));
        const auto other = sessions->current().id;
        sessions->inject("ERR");
        QTRY_COMPARE(sessions->current().rxPackets, 1u);
        QCOMPARE(sessions->add(), 1);
        QVERIFY(sessions->openVirtual(false));
        const auto id = sessions->current().id;
        codec->setCurrentIndex(codec->findData("utf-8"));
        sessions->inject("ERROR");
        QTRY_COMPARE(alerts->hits(0, id), 1);
        sessions->inject("ERR");
        QTRY_COMPARE(sessions->current().rxPackets, 2u);
        codec->setCurrentIndex(codec->findData("gbk"));
        QCOMPARE(sessions->current().display.value("encoding").toString(), "gbk");
        sessions->inject("X");
        QTRY_COMPARE(sessions->current().rxPackets, 3u);
        codec->setCurrentIndex(codec->findData("utf-8"));
        QCOMPARE(sessions->current().display.value("encoding").toString(), "utf-8");
        sessions->inject("OR");
        QTRY_COMPARE(sessions->current().rxPackets, 4u);
        QCOMPARE(alerts->hits(0, id), 1);
        sessions->injectAt(0, "OR");
        QTRY_COMPARE(alerts->hits(0, other), 1);
        win.close();
    }

    /**
     * patterns() - 对齐原版正则保护样本、数值边界和旧版布尔字段
     */
    void patterns()
    {
        for (const QString p : {"(a+)+$", "(\\w+\\s?)*$", "(\\w|\\w\\w){10,15}$",
                 "(a|ab){12,16}c", "((a|ab){5,8}){5,8}c", "(\\d?){5,12}$", "([x"})
            QVERIFY2(!Trigger::regex(p).isValid(), qPrintable(p));
        for (const QString p : {"^(ERROR|WARN)-\\d{1,3}$","(ERR|WARN|INFO){1,20}",
                 "(a|b|c){1,50}$","(\\d|[a-f]){1,30}$","(\\w|\\w\\w){2,8}$"})
            QVERIFY2(Trigger::regex(p).isValid(), qPrintable(p));
        const auto r = Trigger::normalize({{"hex",true},{"mode",3},{"cooldown",4000000},
                                           {"on","off"},{"every_n",0}});
        QCOMPARE(r.value("mode").toInt(),0);
        QCOMPARE(r.value("cooldown").toInt(),3600000);
        QCOMPARE(r.value("every_n").toInt(),1);
        QVERIFY(!r.value("on").toBool());
    }

    /**
     * importGate() - 同时覆盖数组与 JSON 字符串，拒绝和取消不产生副作用
     */
    void importGate()
    {
        using Automation::Decision;
        const QVariantMap input{
            {"triggers", QVariantList{
                QVariantMap{{"webhook_url","http://example.invalid"},{"webhook",true}},
                QVariantMap{{"run_cmd","never"},{"webhook_url","https://example.invalid"},
                            {"webhook_allow_insecure",false}}}},
            {"script_lib",QVariantList{QVariantMap{{"code","never"}}}},
            {"script_active","foo"},{"autoreply_rules",R"([{"script":"never","name":"test"}])"}};
        for (const auto decision : {Decision::Keep, Decision::Strip, Decision::Cancel}) {
            auto values = input;
            int questions = 0;
            const auto ok = Automation::authorize(values,[&](const QString &, int n) {
                questions += n;
                return questions == 4 ? decision : decision == Decision::Cancel ? Decision::Strip : decision;
            });
            QCOMPARE(questions,4);
            QCOMPARE(ok, decision != Decision::Cancel);
            if (!ok) {
                QCOMPARE(values,input);
                continue;
            }
            const auto rows = QJsonDocument::fromJson(values["triggers"].toByteArray()).array();
            QCOMPARE(rows.size(), 2);
            if (decision == Decision::Keep) {
                QVERIFY(rows.at(0)["webhook_allow_insecure"].toBool());
                QCOMPARE(rows.at(1)["webhook_allow_insecure"],QJsonValue(false));
                QVERIFY(values["script_lib"].toString().contains("never"));
            } else {
                QVERIFY(!values.contains("script_active") && !values.contains("script_lib"));
                QVERIFY(rows.at(0).toObject().isEmpty() && rows.at(1).toObject().isEmpty());
                QVERIFY(!values["autoreply_rules"].toString().contains("script"));
                QVERIFY(values["autoreply_rules"].toString().contains("test"));
            }
        }
    }

    /**
     * projectImport() - 从临时工程及普通配置读取等价内容，资源覆盖后再次授权
     */
    void projectImport()
    {
        using Automation::Decision;
        QTemporaryDir dir;
        const QVariantList code{QVariantMap{{"name","sample"},{"code","untrusted"}}};
        const QVariantList rules{QVariantMap{{"script","untrusted"},{"match","AB"}}};
        const QVariantList actions{QVariantMap{{"run_cmd_on",true},{"run_cmd","mock"}}};
        for (const bool project : {false, true}) {
            QVariantMap base{{"script_lib",project ? QVariantList{} : code},
                             {"autoreply_rules",rules},{"triggers",actions}};
            QVariantMap payload{{"settings",base}};
            if (project) {
                QVariantMap resources{{"scripts",code},{"sequences",QVariantList{QVariantMap{{"send","AA"}}}}};
                payload["resources"] = QVariantMap{{"automation",resources}};
            }
            QFile file(dir.filePath(project ? "sample.ctproj" : "sample.json"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            const auto bytes = QJsonDocument::fromVariant(payload).toJson();
            QCOMPARE(file.write(bytes), bytes.size());
            file.close();
            QVariantMap read;
            QVERIFY(Automation::readOptions(file.fileName(),read).isEmpty());
            if (project)
                QCOMPARE(read["sequence_rules"].toList().size(),1);
            for (const auto choice : {Decision::Keep, Decision::Strip, Decision::Cancel}) {
                auto values = read;
                QStringList prompts;
                const bool ok = Automation::authorize(values,[&](const QString &kind, int) {
                    prompts << kind;
                    return kind == "trg" ? choice : choice == Decision::Cancel ? Decision::Keep : choice;
                });
                QCOMPARE(prompts,QStringList({"ar_script","sc","trg"}));
                QCOMPARE(ok,choice != Decision::Cancel);
                if (!ok) {
                    QCOMPARE(values,read);
                    continue;
                }
                const auto out = QJsonDocument::fromVariant(values).toJson();
                QCOMPARE(out.contains("untrusted"),choice == Decision::Keep);
                QCOMPARE(out.contains("run_cmd"),choice == Decision::Keep);
                QVERIFY(out.contains("AB"));
            }
        }
    }

    /**
     * ownership() - 脚本接管时取消在途请求，结束恢复原来的主站，不影响其他标签
     */
    void ownership()
    {
        SessionStore sessions;
        ModbusEngine engine(sessions);
        sessions.setTaskPolicy([&](const QString &id) { return engine.owner(id); }, {});
        QVERIFY(sessions.openVirtual(false));
        const auto id = sessions.current().id;
        const QVariantMap rule{{"unit",7},{"func",3},{"addr",10},{"qty",2},{"period",20}};
        QVERIFY(engine.start(id,{rule},"rtu",200,true).isEmpty());
        QTRY_COMPARE(sessions.current().txPackets, 1);
        QVERIFY(!sessions.claimTask(id,"macro").isEmpty());
        QVERIFY(sessions.claimTask(id,"script").isEmpty());
        QVERIFY(sessions.quietMs(id) > 0);
        QVERIFY(!sessions.claimTask(id,"sequence").isEmpty());
        QTest::qWait(275);
        QCOMPARE(sessions.current().txPackets, 1);
        QVERIFY(sessions.add() >= 0);
        QVERIFY(sessions.openVirtual(false));
        const auto second = sessions.current().id;
        QVERIFY(sessions.claimTask(second,"sequence").isEmpty());
        sessions.releaseTask(id,"script");
        QTRY_VERIFY(sessions.at(0).txPackets > 1);
        QCOMPARE(sessions.task(second),"sequence");
        sessions.releaseTask(second,"sequence");
        engine.stop(id);
    }
};

QTEST_MAIN(TriggerTest)
#include "trigger_tools_test.moc"
