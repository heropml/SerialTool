/*
 * reply_tools_test.cpp - 仿真规则、回包归属、脚本进程和编辑器测试
 *
 * 使用独立临时设置、Virtual、pySerial loop:// 和本机回环，不访问真实串口。
 */
#include "ui_state.h"
#include "transport/link.h"
#include "ui/reply_tools.h"
#include "ui/resources.h"
#include "ui/modbus_tools.h"
#include "session/session_store.h"
#include "modbus/modbus_engine.h"
#include <QCheckBox>
#include <QPushButton>
#include <QDialog>
#include <QTimer>
#include <QJsonDocument>
#include <QJsonArray>
#include <QProcess>
#include <QLineEdit>
#include <QComboBox>
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUdpSocket>
#include <QtTest>

namespace {
class Fixture final : public QWidget {
public:
    QTemporaryDir dir;
    QSettings ini{dir.filePath("reply.ini"), QSettings::IniFormat};
    SessionStore sessions;
    ModbusEngine engine{sessions};
    ModbusTools modbus{this, ini, sessions, engine};
    ReplyTools dialog{this, ini, sessions, modbus};

    /**
     * Fixture() - 隐藏测试窗口并建立非自回环的内存连接
     */
    Fixture()
    {
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        modbus.setAttribute(Qt::WA_DontShowOnScreen);
        sessions.openVirtual(false);
    }

    /**
     * rules() - 加载测试规则后打开自动应答
     * @json: 兼容旧版的应答规则列表
     */
    void rules(const QString &json)
    {
        ini.setValue("autoreply_rules", json);
        dialog.reload();
        if (!sessions.current().otherPreferences.value("ar_enabled").toBool())
            dialog.toggle();
    }
};
}

class ReplyToolsTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 固定字体、语言和测试进程代理
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
        qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        setUiLanguage("zh");
        QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    }

    /**
     * matchModes() - 文本正则可恢复，切回 HEX 后与实际匹配引擎一致
     */
    void matchModes()
    {
        Fixture f;
        f.dialog.showDialog();
        auto *hex = f.dialog.findChild<QCheckBox *>("match_hex");
        auto *mode = f.dialog.findChild<QComboBox *>("mode");
        QVERIFY(hex && mode && hex->isChecked());
        QCOMPARE(mode->count(), 3);
        hex->click();
        QCOMPARE(mode->count(), 4);
        mode->setCurrentIndex(3);
        f.dialog.findChild<QLineEdit *>("match")->setText("A(.*)");
        f.dialog.findChild<QLineEdit *>("reply")->setText("41");
        f.dialog.close();
        f.dialog.reload();
        f.dialog.showDialog();
        mode = f.dialog.findChild<QComboBox *>("mode");
        hex = f.dialog.findChild<QCheckBox *>("match_hex");
        QVERIFY(hex && mode && !hex->isChecked());
        QCOMPARE(mode->currentIndex(), 3);
        hex->click();
        QCOMPARE(mode->count(), 3);
        QCOMPARE(mode->currentIndex(), 0);
        mode->setCurrentIndex(2);
        hex->click();
        QCOMPARE(mode->currentIndex(), 2);
        hex->click();
        QCOMPARE(mode->currentIndex(), 2);
    }

    /**
     * editing() - 对照默认窗口并用控件编辑规则、关闭后读回
     */
    void editing()
    {
        Fixture f;
        f.dialog.showDialog();
        const auto root = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        if (!root.isEmpty()) {
            QVERIFY(QDir().mkpath(root));
            QTest::qWait(150);
            QVERIFY(captureUiState(&f.dialog, QDir(root).filePath("auto-reply.png")));
        }
        f.dialog.findChild<QLineEdit *>("match")->setText("A? b:1xxxxxx1");
        f.dialog.findChild<QLineEdit *>("reply")->setText("{r1} {seq} | {r0+1} {r1^0xff}");
        f.dialog.findChild<QCheckBox *>("ArEnable")->click();
        f.dialog.close();
        QVERIFY(!f.ini.value("autoreply_rules").toString().contains("_hits"));
        f.dialog.reload();
        f.sessions.inject(QByteArray::fromHex("AA81"));
        QTRY_COMPARE(f.sessions.current().txPackets, 2u);
        const auto frames = f.sessions.current().frames;
        QCOMPARE(frames.at(1).data.toHex(), "8101");
        QCOMPARE(frames.at(2).data.toHex(), "ab7e");
        QVERIFY(!frames.at(2).recordMacro);
    }

    /**
     * segmentEditor() - 取消保留原段，非法偏移按默认位置保存并验证重载后的回包
     */
    void segmentEditor()
    {
        Fixture f;
        f.rules(R"([{"match":"AA","reply":"11 22 44","cs_segs":[{"algo":1,"at":0},{"algo":0}]}])");
        f.dialog.showDialog();
        QPushButton *edit = nullptr;
        for (auto *b : f.dialog.findChildren<QPushButton *>("ArSegBtn"))
            if (b->property("ui_key") == "ar_cs_btn")
                edit = b;
        QVERIFY(edit && edit->isEnabled());
        for (bool accept : {false, true}) {
            bool visited = false;
            QTimer::singleShot(0, &f.dialog, [&] {
                auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dlg)
                    return;
                const auto fields = dlg->findChildren<QLineEdit *>("at");
                if (fields.size() != 2 || fields.first()->text() != "0") {
                    dlg->reject();
                    return;
                }
                visited = true;
                for (const auto *name : {"start", "end", "at"})
                    dlg->findChild<QLineEdit *>(name)->setText("invalid");
                dlg->done(accept ? QDialog::Accepted : QDialog::Rejected);
            });
            edit->click();
            QVERIFY(visited);
        }
        f.dialog.close();
        f.dialog.reload();
        const auto rules = QJsonDocument::fromJson(f.ini.value("autoreply_rules").toByteArray()).array();
        QVERIFY(!rules.isEmpty());
        QCOMPARE(rules.first().toObject()["cs_segs"].toArray().size(), 1);
        f.sessions.inject(QByteArray::fromHex("AA"));
        QTRY_COMPARE(f.sessions.current().txPackets, 1u);
        QCOMPARE(f.sessions.current().frames.at(1).data.toHex(), "11224477");
    }

    /**
     * compareLegacy() - 对相同输入逐帧对照旧版纯逻辑的规则命中、校验及各段字节
     */
    void compareLegacy()
    {
        QProcess oracle;
        const auto source = QFINDTESTDATA("automation_vectors.py");
        QVERIFY(!source.isEmpty());
        oracle.start(qEnvironmentVariable("COMMTOOL_PYTHON"), {"-I", "-B", "-X", "utf8", source});
        QVERIFY(oracle.waitForFinished(15000));
        QVERIFY2(oracle.exitCode() == 0, oracle.readAllStandardError().constData());
        const auto rows = QJsonDocument::fromJson(oracle.readAllStandardOutput()).array();
        QCOMPARE(rows.size(), 743);
        for (const auto &value : rows) {
            const auto row = value.toObject();
            Reply::Config config;
            config.rules.append(row["rule"].toObject().toVariantMap());
            Reply::Engine engine(config, "preview", 0, nullptr);
            engine.codec = "utf-8";
            engine.sequence = quint8(row["seq"].toInt());
            Reply::Plan plan;
            engine.preview(QByteArray::fromHex(row["data"].toString().toLatin1()),
                           [&](const Reply::Plan &p) { plan = p; });
            QJsonArray parts;
            for (const auto &part : std::as_const(plan.parts))
                parts.append(QString::fromLatin1(part.toHex()));
            const auto context = QJsonDocument(row).toJson(QJsonDocument::Compact);
            QVERIFY2((plan.index == 0) == row["hit"].toBool(), context.constData());
            QVERIFY2(plan.verified == row["verified"].toBool(), context.constData());
            QVERIFY2(parts == row["parts"].toArray(), context.constData());
            QCOMPARE(engine.sequence, row["seq"].toInt());
        }
    }

    /**
     * patterns() - HEX 位掩码、前缀、相等和含捕获的文本正则
     */
    void patterns()
    {
        QVERIFY(Reply::hexMatch("A b10000000", QByteArray::fromHex("ab10000000"), 1));
        QVERIFY(Reply::hexMatch("A? ?2 xX b:01xxx01x", QByteArray::fromHex("11ad72aa43"), 0));
        QVERIFY(!Reply::hexMatch("?D ?2", QByteArray::fromHex("11ad72"), 2));
        QVERIFY(!Reply::hexMatch("b:1xxxxxx", "A", 0));
        QVERIFY(!Reply::hexMatch("??", "AB", 1));
        Fixture f;
        f.rules(R"json([{"match":"(ab)([0-9]+)","mode":3,"match_hex":false,
                       "reply":"{2}-{1}","reply_hex":false}])json");
        f.sessions.inject("ab42");
        QTRY_COMPARE(f.sessions.current().txPackets, 1u);
        QCOMPARE(f.sessions.current().frames.last().data, "42-ab");
    }

    /**
     * literalCaptures() - 可选组未命中时为空，捕获的占位符不触发二次展开
     */
    void literalCaptures()
    {
        Fixture f;
        f.rules(R"json([{"match":"^ID=([^,]+)(?:,([A-Z]+))?$","mode":3,"match_hex":false,
                       "reply":"{1}/{2}","reply_hex":false}])json");
        f.sessions.inject("ID={seq}{r0}");
        QTRY_COMPARE(f.sessions.current().txPackets, 1u);
        QCOMPARE(f.sessions.current().frames.last().data, "{seq}{r0}/");
    }

    /**
     * fragments() - 按长度拆分粘包，在延时多段发送后释放状态队列
     */
    void fragments()
    {
        Fixture f;
        f.ini.setValue("autoreply_frame", R"({"on":true,"header":"AA","len_off":1,"len_width":1})");
        f.ini.setValue("autoreply_sm", R"({"on":true,"init":"a"})");
        f.rules(R"([{"match":"AA","when":"a","goto":"b","delay":"4-8","reply":"01|02"},
                     {"match":"AA","when":"b","reply":"{r0-2} 00","cs":3,
                      "cs_segs":[{"algo":1,"start":0,"end":-2,"at":-1}]}])");
        f.sessions.inject(QByteArray::fromHex("99aa03"));
        f.sessions.inject(QByteArray::fromHex("01aa0302"));
        QTRY_COMPARE(f.sessions.current().txPackets, 3u);
        const auto frames = f.sessions.current().frames;
        QCOMPARE(frames.at(2).data.toHex(), "01");
        QCOMPARE(frames.at(3).data.toHex(), "02");
        QCOMPARE(frames.at(4).data.toHex(), "aa0302af04");
    }

    /**
     * silence() - 静默分帧、收校验、冷却及跨会话隔离
     */
    void silence()
    {
        Fixture f;
        f.rules(R"([{"match":"01","gap":50,"verify":1,"cooldown":3000,"reply":"{seq}"},
                     {"match":"01","reply":"11"}])");
        f.sessions.inject(QByteArray::fromHex("010200"));
        QTRY_COMPARE(f.sessions.current().rxPackets, 1u);
        QTest::qWait(80);
        QCOMPARE(f.sessions.current().txPackets, 0u);
        f.sessions.inject(QByteArray::fromHex("0102"));
        f.sessions.inject(QByteArray::fromHex("03"));
        QTRY_COMPARE(f.sessions.current().txPackets, 1u);
        f.sessions.inject(QByteArray::fromHex("010203"));
        QTRY_COMPARE(f.sessions.current().rxPackets, 4u);
        f.sessions.add();
        f.sessions.openVirtual(false);
        f.dialog.toggle();
        f.sessions.inject(QByteArray::fromHex("010203"));
        QTRY_COMPARE(f.sessions.current().txPackets, 1u);
        QCOMPARE(f.sessions.current().frames.last().data.toHex(), "01");
        QCOMPARE(f.sessions.at(0).txPackets, 1u);
    }

    /**
     * editInFlight() - 改规则保留多段计划及已排队整帧，后续匹配使用新内容
     */
    void editInFlight()
    {
        Fixture f;
        f.ini.setValue("autoreply_sm", R"({"on":true,"init":"a"})");
        f.rules(R"([{"match":"41","when":"a","goto":"b","reply":"01|02","delay":250},
                     {"match":"42","when":"b","reply":"03"}])");
        f.dialog.showDialog();
        auto replies = f.dialog.findChildren<QLineEdit *>("reply");
        QCOMPARE(replies.size(), 2);
        f.sessions.inject("A");
        f.sessions.inject("B");
        QTRY_COMPARE(f.sessions.current().rxPackets, 2u);
        replies.first()->setText("05");
        replies.last()->setText("04");
        f.dialog.commit();
        QTRY_COMPARE(f.sessions.current().txPackets, 3u);
        const auto frames = f.sessions.current().frames;
        QCOMPARE(frames.at(2).data.toHex(), "01");
        QCOMPARE(frames.at(3).data.toHex(), "02");
        QCOMPARE(frames.at(4).data.toHex(), "04");
    }

    /**
     * resetFraming() - 改分帧后旧半包不与新数据拼接，改初态会取消旧状态的延时计划
     */
    void resetFraming()
    {
        Fixture f;
        f.ini.setValue("autoreply_sm", R"({"on":true,"init":"a"})");
        f.rules(R"([{"match":"4142","gap":200,"reply":"01","delay":150}])");
        f.dialog.showDialog();
        f.sessions.inject("A");
        QTRY_COMPARE(f.sessions.current().rxPackets, 1u);
        auto *gap = f.dialog.findChild<QLineEdit *>("gap");
        auto *initial = f.dialog.findChild<QLineEdit *>("ar_sm_init");
        QVERIFY(gap && initial);
        gap->setText("0");
        f.dialog.commit();
        f.sessions.inject("B");
        QTRY_COMPARE(f.sessions.current().rxPackets, 2u);
        QTest::qWait(400);
        QCOMPARE(f.sessions.current().txPackets, 0u);
        f.sessions.inject("AB");
        QTRY_COMPARE(f.sessions.current().rxPackets, 3u);
        initial->setText("b");
        f.dialog.commit();
        QTest::qWait(240);
        QCOMPARE(f.sessions.current().txPackets, 0u);
        f.sessions.inject("AB");
        QTRY_COMPARE(f.sessions.current().txPackets, 1u);
    }

    /**
     * scriptQueue() - 编译失败不占序号，修改配置不会终止在途脚本和脚本后面的普通帧
     */
    void scriptQueue()
    {
        Fixture f;
        f.rules(R"json([{"match":"41","script":"def reply(frame, ctx) return 1"},
            {"match":"42","script":"def reply(frame, ctx): return bytes([ctx.seq])"},
            {"match":"43","reply":"{seq}"},
            {"match":"44","reply":"zz"}])json");
        f.dialog.showDialog();
        QSignalSpy notices(&f.dialog, &ReplyTools::notice);
        auto *drop = f.dialog.findChild<QLineEdit *>("ar_fault_drop");
        QVERIFY(drop);
        for (char c : QByteArray("ABCD"))
            f.sessions.inject(QByteArray(1, c));
        QTRY_COMPARE(f.sessions.current().rxPackets, 4u);
        drop->setText("5");
        f.dialog.commit();
        QTRY_COMPARE(notices.size(), 2);
        QTRY_COMPARE(f.sessions.current().txPackets, 2u);
        QVERIFY(notices.first().at(1).toString().contains("SyntaxError"));
        QCOMPARE(notices.last().at(1).toString(), trKey("ar_test_bad_hex"));
        const auto frames = f.sessions.current().frames;
        QCOMPARE(frames.at(frames.size()-2).data.toHex(), "01");
        QCOMPARE(frames.last().data.toHex(), "02");
    }

    /**
     * frameNumberBounds() - 恢复或编辑时超大长度参数不能回绕成有效帧
     */
    void frameNumberBounds()
    {
        Fixture f;
        f.ini.setValue("autoreply_frame",
                       R"({"on":true,"header":"AA","len_off":4294967297,"len_width":1})");
        f.rules(R"([{"match":"AA 03 00","mode":1,"reply":"BB CC"}])");
        const auto bytes = QByteArray::fromHex("aa0300");
        auto &s = f.sessions;
        s.inject(bytes);
        QTRY_COMPARE(s.current().rxPackets, 1u);
        QTest::qWait(40);
        QCOMPARE(s.current().txPackets, 0u);
        f.dialog.showDialog();
        auto *off = f.dialog.findChild<QLineEdit *>("ar_frame_len_off");
        auto *extra = f.dialog.findChild<QLineEdit *>("ar_frame_len_extra");
        QVERIFY(off && extra);
        off->setText("1");
        extra->setText("4294967296");
        f.dialog.commit();
        const auto stored = QJsonDocument::fromJson(f.ini.value("autoreply_frame").toByteArray()).object();
        QVERIFY(stored.value("len_extra").toInt() > 4096);
        s.inject(bytes);
        QTRY_COMPARE(s.current().rxPackets, 2u);
        QTest::qWait(40);
        QCOMPARE(s.current().txPackets, 0u);
        extra->setText("0");
        f.dialog.commit();
        f.dialog.reload();
        s.inject(bytes);
        QTRY_COMPARE(s.current().txPackets, 1u);
        QCOMPARE(s.current().frames.last().data.toHex(), "bbcc");
    }

    /**
     * faultNumberBounds() - 超大旧版百分比在装载、编辑和实际回复时均限制为百分之百
     */
    void faultNumberBounds()
    {
        for (const QString key : {"badlen", "drop", "badcrc"}) {
            Fixture f;
            f.ini.setValue("autoreply_fault", QString(R"({"on":true,"%1":4294967296})").arg(key));
            f.rules(R"([{"match":"41","reply":"BB CC"}])");
            QSignalSpy notes(&f.dialog, &ReplyTools::notice);
            f.sessions.inject("A");
            QTRY_COMPARE(notes.count(), 1);
            if (key == "drop") {
                QCOMPARE(f.sessions.current().txPackets, 0u);
            } else {
                QCOMPARE(f.sessions.current().txPackets, 1u);
                QCOMPARE(f.sessions.current().frames.last().data.toHex(), key == "badlen" ? "bb" : "bb33");
            }
            f.dialog.showDialog();
            auto *value = f.dialog.findChild<QLineEdit *>("ar_fault_" + key);
            QVERIFY(value);
            QCOMPARE(value->text(), "100");
            value->setText("4294967296");
            f.dialog.commit();
            const auto stored = QJsonDocument::fromJson(f.ini.value("autoreply_fault").toByteArray()).object();
            QCOMPARE(stored.value(key).toInt(), 100);
        }
    }

    /**
     * leadingBom() - UTF-8 签名字节参与文本全等匹配，普通 OK 才能发出应答
     */
    void leadingBom()
    {
        Fixture f;
        auto &s = f.sessions;
        s.current().display["encoding"] = "utf-8";
        f.rules(R"([{"match":"OK","match_hex":false,"mode":1,"reply":"AA"}])");
        s.inject(QByteArray::fromHex("efbbbf4f4b"));
        QTRY_COMPARE(s.current().rxPackets, 1u);
        QTest::qWait(40);
        QCOMPARE(s.current().txPackets, 0u);
        s.inject("OK");
        QTRY_COMPARE(s.current().txPackets, 1u);
        QCOMPARE(s.current().frames.last().data.toHex(), "aa");
    }

    /**
     * faultOrder() - 同一接收块触发多个响应时逐帧检查故障注记顺序
     */
    void faultOrder()
    {
        Fixture f;
        f.ini.setValue("autoreply_fault", R"({"on":true,"badcrc":100})");
        f.ini.setValue("autoreply_frame", R"({"on":true,"header":"AA","len_off":1,"len_width":1})");
        f.rules(R"([{"match":"AA","reply":"{r2} FF"}])");
        QStringList events;
        connect(&f.sessions, &SessionStore::traffic, &f, [&](int, bool tx, const QByteArray &bytes) {
            if (tx)
                events << QString::fromLatin1(bytes.toHex());
        });
        connect(&f.dialog, &ReplyTools::notice, &f, [&] { events << "fault"; });
        f.sessions.inject(QByteArray::fromHex("aa0301aa0302"));
        QTRY_COMPARE(events.size(), 4);
        QCOMPARE(events, QStringList({"0100", "fault", "0200", "fault"}));
    }

    /**
     * faults() - 确定性丢弃、坏长度和坏校验模拟
     */
    void faults()
    {
        Fixture f;
        f.ini.setValue("autoreply_fault", R"({"on":true,"drop":100})");
        f.rules(R"([{"match":"41","reply":"010203"}])");
        QSignalSpy notes(&f.dialog, &ReplyTools::notice);
        f.sessions.inject("A");
        QTRY_COMPARE(notes.count(), 1);
        QCOMPARE(f.sessions.current().txPackets, 0u);
        f.ini.setValue("autoreply_fault", R"({"on":true,"badcrc":100,"badlen":100})");
        f.dialog.reload();
        bool recorded = false;
        connect(&f.dialog, &ReplyTools::notice, &f, [&] { recorded = f.sessions.current().txPackets == 1; });
        f.sessions.inject("A");
        QTRY_VERIFY(recorded);
        QCOMPARE(f.sessions.current().txPackets, 1u);
        QCOMPARE(f.sessions.current().frames.last().data.toHex(), "01fd");
    }

    /**
     * cancel() - 关闭、重连、其他任务接管均使旧延时批次作废
     */
    void cancel()
    {
        Fixture f;
        auto &s = f.sessions;
        f.rules(R"([{"match":"41","reply":"01","delay":120}])");
        s.inject("A");
        QTRY_COMPARE(s.current().rxPackets, 1u);
        f.dialog.toggle();
        f.dialog.toggle();
        s.inject("A");
        QTRY_COMPARE(s.current().rxPackets, 2u);
        s.closeVirtual();
        s.openVirtual(false);
        s.inject("A");
        QTRY_COMPARE(s.current().rxPackets, 3u);
        QVERIFY(s.claimTask(s.current().id, "script").isEmpty());
        s.releaseTask(s.current().id, "script");
        QTest::qWait(180);
        QCOMPARE(s.current().txPackets, 0u);
        s.inject("A");
        QTRY_COMPARE(s.current().rxPackets, 4u);
        s.add();
        s.openVirtual(false);
        QTRY_COMPARE(s.at(0).txPackets, 1u);
        QCOMPARE(s.current().txPackets, 0u);
    }

    /**
     * taskHandoff() - 临时接管保留完成的状态跳转，换代后必须重新握手
     */
    void taskHandoff()
    {
        for (const auto &task : {"script", "sequence", "transfer", "replay"}) {
            Fixture f;
            f.ini.setValue("autoreply_sm", R"({"on":true,"init":"a"})");
            f.rules(R"([{"match":"41","when":"a","goto":"b","reply":"01"},
                        {"match":"42","when":"b","reply":"02"}])");
            auto &s = f.sessions;
            const auto id = s.current().id;
            s.inject("A");
            QTRY_COMPARE(s.current().txPackets, 1u);
            QVERIFY(s.claimTask(id, task).isEmpty());
            if (QString(task) == "replay")
                s.setReplayDrive(id, true);
            QSignalSpy transfer(&s, &SessionStore::transferRx);
            s.inject("B");
            if (QString(task) == "transfer") {
                QTRY_COMPARE(transfer.size(), 1);
                QCOMPARE(transfer.first()[1].toByteArray(), "B");
                QCOMPARE(s.current().rxPackets, 1u);
            } else {
                QTRY_COMPARE(s.current().rxPackets, 2u);
            }
            QCOMPARE(s.current().txPackets, 1u);
            s.releaseTask(id, task);
            s.inject("B");
            QTRY_COMPARE(s.current().txPackets, 2u);
            QCOMPARE(s.current().frames.last().data.toHex(), "02");
            QVERIFY(s.claimTask(id, task).isEmpty());
            QVERIFY(s.closeVirtual());
            QVERIFY(s.openVirtual(false));
            s.releaseTask(id, task);
            s.inject("A");
            QTRY_COMPARE(s.current().txPackets, 3u);
            QCOMPARE(s.current().frames.last().data.toHex(), "01");
        }
    }

    /**
     * ownEcho() - 自回环的全匹配规则只能对原始请求回复一次
     */
    void ownEcho()
    {
        Fixture f;
        auto &s = f.sessions;
        s.closeVirtual();
        QVERIFY(s.openVirtual(true));
        f.rules(R"([{"match":"??","reply":"AA","delay":5}])");
        QVERIFY(s.sendBytes("A").isEmpty());
        QTRY_VERIFY(s.current().rxPackets >= 2);
        QTest::qWait(80);
        QCOMPARE(s.current().txPackets, 2u);
        QCOMPARE(s.current().rxPackets, 2u);
        QCOMPARE(s.current().frames.last().data.toHex(), "aa");
    }

    /**
     * simulatedSerial() - 用模拟串口回环核对应答请求及回复
     */
    void simulatedSerial()
    {
        Fixture f;
        auto &s = f.sessions;
        s.closeVirtual();
        s.current().protocol = "Serial";
        s.current().fields = {{"ser_port", "loop://"}, {"ser_baud", "115200"}};
        f.rules(R"([{"match":"AA BB","mode":1,"reply":"55 {r1}","cs":1,"gap":25},{"match":"00 00 FF","mode":1,"reply":"{r0+4294967297} {r1^0x100000001}","gap":25}])");
        s.openLink();
        QTRY_VERIFY_WITH_TIMEOUT(s.current().open, 10000);
        QCOMPARE(s.current().endpoint, "loop://");
        QVERIFY(s.sendBytes(QByteArray::fromHex("aabb")).isEmpty());
        QTRY_COMPARE(s.current().rxBytes, 5u);
        QCOMPARE(s.current().txPackets, 2u);
        QByteArray all;
        for (const auto &frame : std::as_const(s.current().frames))
            if (!frame.tx)
                all += frame.data;
        QCOMPARE(all.toHex(), "aabb55bb10");
        QVERIFY(s.sendBytes(QByteArray::fromHex("0000ff")).isEmpty());
        QTRY_COMPARE(s.current().rxBytes, 10u);
        QCOMPARE(s.current().txPackets, 4u);
        all.clear();
        for (const auto &frame : std::as_const(s.current().frames))
            if (!frame.tx)
                all += frame.data;
        QCOMPARE(all.toHex(), "aabb55bb100000ff0101");
        s.closeLink();
    }

    /**
     * tcp() - 服务端按原客户端分别组帧并定向返回，禁止广播
     */
    void tcp()
    {
        Fixture f;
        auto &s = f.sessions;
        s.closeVirtual();
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
        const auto port = probe.serverPort();
        probe.close();
        s.current().protocol = "TCP Server";
        s.current().fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", port}};
        s.openLink();
        QTRY_VERIFY(s.current().open);
        f.ini.setValue("autoreply_frame", R"({"on":true,"header":"AB","len_off":1,"len_width":1})");
        f.rules(R"([{"match":"AB 03 ??","reply":"{r2}","delay":20}])");
        QTcpSocket a, b;
        a.connectToHost(QHostAddress::LocalHost, port);
        b.connectToHost(QHostAddress::LocalHost, port);
        QTRY_COMPARE(s.current().peers.size(), 2);
        QCOMPARE(a.write(QByteArray::fromHex("ab03")), 2);
        QTRY_COMPARE(s.current().rxBytes, 2u);
        QCOMPARE(b.write(QByteArray::fromHex("ab0342")), 3);
        QTRY_COMPARE(s.current().rxBytes, 5u);
        QCOMPARE(a.write("A"), 1);
        QTRY_VERIFY(a.bytesAvailable() && b.bytesAvailable());
        QCOMPARE(a.readAll(), "A");
        QCOMPARE(b.readAll(), "B");
    }

    /**
     * tcpReuse() - 原端口重连后不得继承旧半帧、静默计时器或延迟回复
     */
    void tcpReuse()
    {
        Fixture f;
        auto &s = f.sessions;
        s.closeVirtual();
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
        const auto port = probe.serverPort();
        probe.close();
        s.current().protocol = "TCP Server";
        s.current().fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", port}};
        s.openLink();
        QTRY_VERIFY(s.current().open);
        QTcpSocket a, b;
        a.connectToHost(QHostAddress::LocalHost, port);
        QTRY_COMPARE(s.current().peers.size(), 1);
        const auto first = s.current().peers.first();
        b.connectToHost(QHostAddress::LocalHost, port);
        QTRY_COMPARE(s.current().peers.size(), 2);
        const auto both = s.current().peers;
        auto remaining = both;
        remaining.removeAll(first);
        auto *link = s.current().link;
        const auto input = [&](const QString &peer, const QByteArray &data) {
            emit link->received(data, peer == "A" ? first : remaining.first());
        };
        /* 复用相同端点的事件顺序由测试驱动注入，回包仍发往实际回环套接字。 */
        const auto reconnect = [&] {
            emit link->peersChanged(remaining);
            emit link->peersChanged(both);
        };
        f.ini.setValue("autoreply_frame", R"({"on":true,"header":"AB","len_off":1,"len_width":1})");
        f.rules(R"([{"match":"AB 03 ??","reply":"{r2}","delay":50}])");
        input("A", QByteArray::fromHex("ab0341ab03"));
        input("B", QByteArray::fromHex("ab03"));
        reconnect();
        input("A", "x");
        input("B", "y");
        QTRY_COMPARE(b.bytesAvailable(), 1);
        QCOMPARE(s.current().txPackets, 1u);
        QCOMPARE(b.readAll(), "y");
        QCOMPARE(a.bytesAvailable(), 0);
        f.ini.remove("autoreply_frame");
        f.rules(R"([{"match":"??","reply":"{r0}","gap":40}])");
        input("A", "a");
        input("B", "b");
        reconnect();
        input("A", "c");
        QTRY_COMPARE(a.bytesAvailable(), 1);
        QTRY_COMPARE(b.bytesAvailable(), 1);
        QCOMPARE(a.readAll(), "c");
        QCOMPARE(b.readAll(), "b");
        QCOMPARE(s.current().txPackets, 3u);
        const auto &frames = s.current().frames;
        const auto replies = frames.last().data + frames.at(frames.size() - 2).data;
        QVERIFY(replies == "bc" || replies == "cb");

        f.ini.setValue("autoreply_sm", R"({"on":true,"init":"ready"})");
        f.rules(R"([{"match":"41","reply":"58","when":"ready","goto":"bad","delay":600},
                     {"match":"42","reply":"59","when":"ready"}])");
        input("A", "A");
        input("A", "B");
        input("B", "B");
        reconnect();
        QTRY_COMPARE_WITH_TIMEOUT(s.current().txPackets, 4u, 300);
        QCOMPARE(s.current().frames.last().data, "Y");
        QTest::qWait(650);
        QCOMPARE(s.current().txPackets, 4u);
    }

    /**
     * udpChurn() - 大量临时端口留下半帧后，新来源仍能组帧并独立收取回复
     */
    void udpChurn()
    {
        Fixture f;
        auto &s = f.sessions;
        s.closeVirtual();
        QUdpSocket probe, client;
        QVERIFY(probe.bind(QHostAddress::LocalHost, 0));
        const auto port = probe.localPort();
        probe.close();
        s.current().protocol = "UDP";
        s.current().fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", port},
                              {"net_use_remote", false}};
        s.openLink();
        QTRY_VERIFY(s.current().open);
        f.ini.setValue("autoreply_frame", R"({"on":true,"header":"AB","len_off":1,"len_width":1})");
        f.rules(R"([{"match":"AB 03 ??","reply":"{r2}"}])");
        QVERIFY(client.bind(QHostAddress::LocalHost, 0));
        for (int i = 0; i < 256; ++i) {
            auto *peer = new QUdpSocket(&f);
            QVERIFY(peer->bind(QHostAddress::LocalHost, 0));
            QCOMPARE(peer->writeDatagram(QByteArray::fromHex("ab03"), QHostAddress::LocalHost, port), 2);
            if ((i + 1) % 32 == 0)
                QTRY_COMPARE(s.current().rxBytes, quint64((i + 1) * 2));
        }
        QCOMPARE(client.writeDatagram(QByteArray::fromHex("ab03"), QHostAddress::LocalHost, port), 2);
        QCOMPARE(client.writeDatagram("A", QHostAddress::LocalHost, port), 1);
        QTRY_COMPARE(s.current().rxBytes, 515u);
        QTRY_VERIFY_WITH_TIMEOUT(client.hasPendingDatagrams(), 1500);
        QCOMPARE(client.receiveDatagram().data(), "A");
    }

    /**
     * fixedUdp() - 指定目标时不得把回复泄露给来源临时端口
     */
    void fixedUdp()
    {
        Fixture f;
        auto &s = f.sessions;
        s.closeVirtual();
        QUdpSocket source, target, probe;
        QVERIFY(source.bind(QHostAddress::LocalHost, 0));
        QVERIFY(target.bind(QHostAddress::LocalHost, 0));
        QVERIFY(probe.bind(QHostAddress::LocalHost, 0));
        const auto port = probe.localPort();
        probe.close();
        s.current().protocol = "UDP";
        s.current().fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", port},
                              {"net_use_remote", true}, {"net_remote_ip", "127.0.0.1"},
                              {"net_remote_port", target.localPort()}};
        s.openLink();
        QTRY_VERIFY(s.current().open);
        f.rules(R"([{"match":"AA","reply":"BB","delay":30}])");
        QCOMPARE(source.writeDatagram(QByteArray::fromHex("aa"), QHostAddress::LocalHost, port), 1);
        QTRY_VERIFY(source.hasPendingDatagrams() || target.hasPendingDatagrams());
        QVERIFY(!source.hasPendingDatagrams());
        QCOMPARE(target.receiveDatagram().data().toHex(), "bb");
    }

    /**
     * udp() - 两个来源交错投递，延迟回复仍发回原端口
     */
    void udp()
    {
        Fixture f;
        auto &s = f.sessions;
        s.closeVirtual();
        QUdpSocket a, b, probe;
        QVERIFY(a.bind(QHostAddress::LocalHost, 0));
        QVERIFY(b.bind(QHostAddress::LocalHost, 0));
        QVERIFY(probe.bind(QHostAddress::LocalHost, 0));
        const auto port = probe.localPort();
        probe.close();
        s.current().protocol = "UDP";
        s.current().fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", port},
                              {"net_use_remote", false}};
        s.openLink();
        QTRY_VERIFY(s.current().open);
        f.rules(R"([{"match":"??","reply":"{r0} FF","delay":50}])");
        QCOMPARE(a.writeDatagram("a", QHostAddress::LocalHost, port), 1);
        QCOMPARE(b.writeDatagram("b", QHostAddress::LocalHost, port), 1);
        QTRY_VERIFY(a.hasPendingDatagrams() && b.hasPendingDatagrams());
        QCOMPARE(a.receiveDatagram().data().toHex(), "61ff");
        QCOMPARE(b.receiveDatagram().data().toHex(), "62ff");
    }

    /**
     * scripts() - 分离预览和实发，覆盖脚本辅助函数、异常、超时和恢复
     */
    void scripts()
    {
        Fixture f;
        const QString source = R"(def reply(frame, ctx):
    print("output")
    if frame == b'A':
        return None
    if frame == b'B':
        raise ValueError("bad")
    if frame == b'C':
        while True: pass
    assert ctx.tohex(ctx.hexbytes("0x81")) == "81"
    assert ctx.crc16(b"123456789") == b"\x37\x4b"
    assert ctx.crc8(b"123456789") == b"\xf4"
    return [bytes([ctx.seq, ctx.hits]), "ok", ctx.xor8(frame) + ctx.sum8(frame)]
)";
        Reply::Config config;
        config.rules.append(QVariantMap{{"match", "??"}, {"script", source}});
        Reply::Engine preview(config, "test", 0, &f);
        preview.codec = "utf-8";
        Reply::Plan result;
        bool done = false;
        preview.preview("D", [&](Reply::Plan plan) { result = plan; done = true; });
        QTRY_VERIFY(done);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.parts.first().toHex(), "0101");
        QCOMPARE(preview.sequence, 0);
        QCOMPARE(config.rules.first().value("_hits").toInt(), 0);
        f.rules(QString::fromUtf8(QJsonDocument(QJsonArray{QJsonObject::fromVariantMap(config.rules.first())})
                                  .toJson(QJsonDocument::Compact)));
        QSignalSpy notes(&f.dialog, &ReplyTools::notice);
        for (char c : QByteArray("DABCD"))
            f.sessions.inject(QByteArray(1, c));
        QTRY_COMPARE_WITH_TIMEOUT(f.sessions.current().txPackets, 6u, 6000);
        QCOMPARE(notes.count(), 2);
        QVERIFY(notes.at(0).at(1).toString().contains("ValueError"));
        QVERIFY(notes.at(1).at(1).toString().contains("1.0"));
        const auto frames = f.sessions.current().frames;
        QCOMPARE(frames.at(frames.size()-3).data.toHex(), "0505");
        QCOMPARE(frames.at(frames.size()-2).data, "ok");
        QCOMPARE(frames.last().data, "DD");
        f.dialog.stopAll();
    }
};

QTEST_MAIN(ReplyToolsTest)
#include "reply_tools_test.moc"
