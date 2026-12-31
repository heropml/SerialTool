/*
 * sequence_tools_test.cpp - 序列引擎和编辑器验收。
 *
 * 仅使用 Virtual、pySerial loop:// 和临时目录，禁止访问物理串口及用户配置。
 */
#include "ui_state.h"
#include "automation/sequence_engine.h"
#include "ui/sequence_tools.h"
#include "ui/resources.h"
#include "session/session_store.h"
#include <QComboBox>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QProcess>
#include <QTemporaryDir>
#include <QXmlStreamReader>
#include <QtTest>

namespace {
class Fixture final : public QWidget {
public:
    QTemporaryDir dir;
    QSettings settings{dir.filePath("test.ini"), QSettings::IniFormat};
    SessionStore sessions;
    SequenceTools dialog{this, settings, sessions};

    /**
     * Fixture() - 隐藏测试窗口并打开虚拟回环
     */
    Fixture()
    {
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        sessions.openVirtual(true);
    }

    /**
     * button() - 查找当前翻译所对应的按钮
     * @key: 原版文案键
     *
     * Return: 由对话框持有的按钮，未找到时为空。
     */
    QPushButton *button(const QString &key)
    {
        for (auto *w : dialog.findChildren<QPushButton *>())
            if (w->property("ui_key").toString() == key)
                return w;
        return nullptr;
    }
};

/**
 * write() - 用给定字节覆盖临时文件
 * @path: 临时目录中的目标
 * @bytes: 原始数据
 */
void write(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    QVERIFY(file.open(QFile::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}
}

class SequenceToolsTest final : public QObject {
    Q_OBJECT

private slots:
    /**
     * initTestCase() - 使用与桌面预览相同的样式和字体
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        setUiLanguage("zh");
    }

    /**
     * editor() - 检查原版默认窗口、编辑保存、重载及失效结果清理
     */
    void editor()
    {
        Fixture f;
        f.dialog.showDialog();
        QCOMPARE(f.dialog.findChild<QComboBox *>("cs")->count(), catalog()["checksums"].toArray().size());
        const auto shots = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        if (!shots.isEmpty()) {
            QVERIFY(QDir().mkpath(shots));
            QTest::qWait(140);
            QVERIFY(captureUiState(&f.dialog, QDir(shots).filePath("sequence.png")));
        }
        auto *send = f.dialog.findChild<QLineEdit *>("send");
        QVERIFY(send);
        send->setText("PING");
        f.dialog.findChild<QLineEdit *>("expect")->setText("PING");
        f.button("seq_add")->click();
        f.dialog.findChildren<QLineEdit *>("send").last()->setText("DONE");
        f.button("seq_run")->click();
        QVERIFY(f.dialog.running());
        QTRY_VERIFY(!f.dialog.running());
        QCOMPARE(f.sessions.current().txPackets, quint64(2));
        QVERIFY(f.button("seq_export")->isEnabled());
        send->setText("PONG");
        QVERIFY(!f.button("seq_export")->isEnabled());
        f.dialog.close();
        f.dialog.reloadConfig();
        auto edits = f.dialog.findChildren<QLineEdit *>("send");
        QCOMPARE(edits.size(), 2);
        QCOMPARE(edits.first()->text(), QString("PONG"));
        QCOMPARE(edits.last()->text(), QString("DONE"));
    }

    /**
     * receiveOverflow() - 超限接收停止本轮，不得自动重试写入或运行下一条
     */
    void receiveOverflow()
    {
        Fixture f;
        Sequence::Run run(f.sessions, &f);
        const QJsonArray steps{QJsonObject{{"send", "A"}, {"expect", "NEVER"}, {"expect_hex", true},
            {"timeout", 5000}, {"retry", 3}, {"on_timeout", "continue"}}, QJsonObject{{"send", "B"}}};
        QVERIFY(run.start(steps, 1, false, {}).isEmpty());
        QTRY_COMPARE(f.sessions.current().rxPackets, 1u);
        f.sessions.inject(QByteArray(1 << 20, 'x'));
        QTRY_VERIFY(!run.running());
        QCOMPARE(f.sessions.current().txPackets, 1u);
        QCOMPARE(run.results().first().toObject()["detail_key"].toString(), "seq_st_rx_overflow");
        QVERIFY(!run.summary()["pass"].toBool());
    }

    /**
     * limits() - JSON 上限、旧字段兼容以及拒绝非法类型且不改旧步骤
     */
    void limits()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath("seq.json");
        QJsonArray data;
        for (int i = 0; i < 500; ++i)
            data.append(QJsonObject{{"name", QString::number(i)}});
        write(path, QJsonDocument(data).toJson());
        QJsonArray out;
        QVERIFY(Sequence::readSteps(path, out).isEmpty());
        QCOMPARE(out.size(), 500);
        QCOMPARE(out.last().toObject().value("name").toString(), QString("499"));
        data.append(QJsonObject{});
        write(path, QJsonDocument(data).toJson());
        QVERIFY(!Sequence::readSteps(path, out).isEmpty());
        for (const QByteArray &bytes : {"[]", "[null]", "[{\"timeout\":true}]", "[{\"retry\":1000}]",
                                        "[{\"mode\":3}]", "[{\"on\":0}]", "[{\"delay\":2147483648}]"}) {
            write(path, bytes);
            QVERIFY(!Sequence::readSteps(path, out).isEmpty());
        }
        write(path, QByteArray(5 * 1024 * 1024 + 1, ' '));
        QCOMPARE(Sequence::readSteps(path, out), trKey("seq_steps_import_large"));
        QCOMPARE(out.size(), 500);
        write(path, QByteArray::fromHex("efbbbf") + R"([{"send":"OK","extract":[{"as":"a","kind":"text"}]}])");
        QVERIFY(Sequence::readSteps(path, out).isEmpty());
        QCOMPARE(out.at(0)["extract_dsl"].toString(), QString("a=text"));
    }

    /**
     * literalSpaces() - 导入和重新编码保留字面值末尾的反斜线与空格
     */
    void literalSpaces()
    {
        Fixture f;
        const auto path = f.dir.filePath("space.json");
        write(path, R"([{"send":"A","extract_dsl":"x=text:ACK  "},{"send":"B","extract_dsl":"y=text:Z\\ "}])");
        QJsonArray steps;
        QVERIFY(Sequence::readSteps(path, steps).isEmpty());
        QCOMPARE(steps.size(), 2);
        QCOMPARE(steps.at(0)["extract"].toArray().at(0)["pattern"].toString(), "ACK  ");
        QCOMPARE(steps.at(1)["extract"].toArray().at(0)["pattern"].toString(), "Z\\ ");
        for (const auto &text : QStringList{"end\\ ", "end\\", "end\\\\", "x\\;b=text", "x;z=text "}) {
            QJsonArray specs{QJsonObject{{"as", "a"}, {"kind", "text"}, {"pattern", text}},
                             QJsonObject{{"as", "b"}, {"kind", "text"}, {"pattern", text}}};
            QCOMPARE(Sequence::parseExtractors(Sequence::describe(specs)), specs);
        }
    }

    /**
     * extractorRoundTrip() - 连续分隔符、转义及形似赋值的文本往返不丢字符
     */
    void extractorRoundTrip()
    {
        const QStringList fragments{"", ";", ",", "\\", " ", "x=", "a=text", ";b=", "\\;", "\\\\,"};
        for (const auto &x : fragments)
            for (const auto &y : fragments)
                for (const auto &z : fragments) {
                    const auto text = "start" + x + y + z;
                    const QJsonArray specs{
                        QJsonObject{{"as", "x"}, {"kind", "text"}, {"pattern", text}},
                        QJsonObject{{"as", "y"}, {"kind", "regex"}, {"pattern", text}, {"group", 1}},
                        QJsonObject{{"as", "z"}, {"kind", "text"}, {"pattern", text}}};
                    const auto dsl = Sequence::describe(specs);
                    QVERIFY2(Sequence::parseExtractors(dsl) == specs, qPrintable(dsl));
                }
    }

    /**
     * structuredExtract() - 导入带分隔符的提取规则，编辑保存并通过虚拟回环实际捕获
     */
    void structuredExtract()
    {
        Fixture f;
        const auto path = f.dir.filePath("extract.json");
        write(path, R"json([{"send":"ERR=123;a,b;next=text","expect":"ERR=","extract":[
            {"as":"n","kind":"regex","pattern":"ERR=([0-9]{1,3})"},
            {"as":"s","kind":"text","pattern":"a,b;next=text"}]},
            {"send":"${n}/${s}","expect":"123/a,b;next=text","mode":1}])json");
        QJsonArray out;
        QVERIFY(Sequence::readSteps(path, out).isEmpty());
        const auto specs = out.first().toObject().value("extract").toArray();
        QCOMPARE(specs.size(), 2);
        QCOMPARE(specs.at(0)["pattern"].toString(), QString("ERR=([0-9]{1,3})"));
        QCOMPARE(specs.at(1)["pattern"].toString(), QString("a,b;next=text"));
        QCOMPARE(Sequence::parseExtractors("n=regex:ERR=([0-9]{1,3}):1,h=hex:0:2;").size(), 2);
        const QJsonArray punctuation{
            QJsonObject{{"as", "a"}, {"kind", "text"}, {"pattern", "a\\"}},
            QJsonObject{{"as", "b"}, {"kind", "text"}, {"pattern", "a,b;"}},
            QJsonObject{{"as", "c"}, {"kind", "text"}, {"pattern", "ACK  "}}
        };
        QCOMPARE(Sequence::parseExtractors(Sequence::describe(punctuation)), punctuation);
        f.settings.setValue("sequence_rules", QString::fromUtf8(QJsonDocument(out).toJson()));
        f.dialog.showDialog();
        auto *name = f.dialog.findChild<QLineEdit *>("name");
        QVERIFY(name);
        name->setText("edited");
        f.dialog.close();
        const auto saved = QJsonDocument::fromJson(f.settings.value("sequence_rules").toString().toUtf8()).array();
        QCOMPARE(saved.at(0)["extract"].toArray(), specs);
        Sequence::Run task(f.sessions, this);
        QVERIFY(task.start(saved, 1, false, {}).isEmpty());
        QTRY_VERIFY(!task.running());
        QCOMPARE(task.results().at(1)["tx"].toString(), QString("123/a,b;next=text"));
        QCOMPARE(task.results().at(1)["status"].toString(), QString("pass"));
        const auto literal = QJsonDocument::fromJson(R"([{"send":"ACK  END","expect":"END",
            "extract":[{"as":"value","kind":"text","pattern":"ACK  "}]},
            {"send":"${value}!","expect":"ACK  !","mode":1}])").array();
        QVERIFY(task.start(literal, 1, false, {}).isEmpty());
        QTRY_VERIFY(!task.running());
        QCOMPARE(task.results().at(1)["tx"].toString(), QString("ACK  !"));
        QCOMPARE(task.results().at(1)["status"].toString(), QString("pass"));
    }

    /**
     * invalidExtractors() - 拒绝非法偏移和长度，不得把缺失变量按首字节发送
     */
    void invalidExtractors()
    {
        Fixture f;
        const auto path = f.dir.filePath("offset.json");
        const QByteArray json = R"([{"send":"A","expect":"A","extract":[
            {"as":"a","kind":"hex","offset":"bad","length":1},
            {"as":"b","kind":"modbus","type":"u8","offset":"oops"},
            {"as":"c","kind":"hex","offset":0,"length":"bad"},
            {"as":"d","kind":"hex","offset":4294967296,"length":1},
            {"as":" valid ","kind":"hex","length":0,"len":1}]},
            {"send":"${a}"}])";
        write(path, json);
        QJsonArray imported;
        QVERIFY(Sequence::readSteps(path, imported).isEmpty());
        QCOMPARE(imported.at(0)["extract_dsl"].toString(), "valid=hex:0:1");
        Sequence::Run task(f.sessions, this);
        for (const auto &rows : {imported, QJsonDocument::fromJson(json).array()}) {
            const auto sent = f.sessions.current().txPackets;
            QVERIFY(task.start(rows, 1, false, {}).isEmpty());
            QTRY_VERIFY(!task.running());
            QCOMPARE(f.sessions.current().txPackets, sent + 1);
            QCOMPARE(task.results().at(1)["detail_key"].toString(), "seq_st_var_missing");
        }
    }

    /**
     * strictFieldTypes() - 非法字段不生成变量，阻止后续发送；合法数值后缀仅影响表格
     */
    void strictFieldTypes()
    {
        Fixture f;
        Sequence::Run task(f.sessions, this);
        for (const QString type : {"hex2x", "str2x", "u8xx", "U16BE", "u16be", "u8x", "hex2"}) {
            const auto sent = f.sessions.current().txPackets;
            const QJsonArray steps{
                QJsonObject{{"send", "AB"}, {"expect", "AB"},
                            {"extract_dsl", "x=modbus:" + type + ":0"}},
                QJsonObject{{"send", "TX=${x}"}}
            };
            QVERIFY(task.start(steps, 1, false, {}).isEmpty());
            QTRY_VERIFY(!task.running());
            if (type == "u16be" || type == "u8x" || type == "hex2") {
                QCOMPARE(f.sessions.current().txPackets, sent + 2);
                QCOMPARE(task.results().at(1)["tx"].toString(),
                         type == "u16be" ? "TX=16706" : type == "u8x" ? "TX=65" : "TX=41 42");
            } else {
                QCOMPARE(f.sessions.current().txPackets, sent + 1);
                QCOMPARE(task.results().at(1)["detail_key"].toString(), "seq_st_var_missing");
            }
        }
    }

    /**
     * extractorOrder() - 数字分隔符兼容 JSON 和 DSL，摘要保留前四个成功变量及其最后值
     */
    void extractorOrder()
    {
        Fixture f;
        Sequence::Run task(f.sessions, this);
        const QJsonArray steps{
            QJsonObject{{"send","AB"}, {"expect","AB"},
                        {"extract_dsl","z=hex:0:1;x=hex:0_1:1;a=hex:0:1;z=hex:1:1;b=hex:1:1;y=hex:0:1"}},
            QJsonObject{{"send","TX=${x}"}}
        };
        QVERIFY(task.start(steps, 1, false, {}).isEmpty());
        QTRY_VERIFY(!task.running());
        QCOMPARE(f.sessions.current().txPackets, 2u);
        QCOMPARE(task.results().at(1)["tx"].toString(), "TX=42");
        QCOMPARE(task.results().at(0)["detail"].toString(), "z=42,x=42,a=41,b=42");
        QCOMPARE(task.results().at(0)["extracted"]["y"].toString(), "41");
        const auto json = QJsonDocument::fromJson(
            R"([{"as":"x","kind":"hex","offset":"0_1","length":"0_1"}])");
        QCOMPARE(Sequence::describe(json.array()), "x=hex:1:1");
        for (const QString bad : {"_1", "1_", "0__1", "+_1"})
            QVERIFY(Sequence::parseExtractors("x=hex:" + bad + ":1").isEmpty());
    }

    /**
     * floatExtraction() - 将原版大小端浮点变量逐字节回送，保留零符号和指数精度
     */
    void floatExtraction()
    {
        Fixture f;
        Sequence::Run task(f.sessions, this);
        const QJsonArray steps{
            QJsonObject{{"send", "3F9E0652 0000803F 80000000 3727C5AC 7F7FFFFF"}, {"send_hex", true},
                        {"expect", "3F9E"}, {"expect_hex", true},
                        {"extract_dsl", "v=modbus:f32be:0;i=modbus:f32le:4;z=modbus:f32be:8;"
                                        "s=modbus:f32be:12;l=modbus:f32be:16"}},
            QJsonObject{{"send", "TX=${v}/${i}/${z}/${s}/${l}"}}
        };
        QVERIFY(task.start(steps, 1, false, {}).isEmpty());
        QTRY_VERIFY(!task.running());
        QCOMPARE(f.sessions.current().txPackets, 2u);
        QCOMPARE(task.results().at(1)["tx"].toString(),
                 "TX=1.2345678806304932/1.0/-0.0/9.999999747378752e-06/3.4028234663852886e+38");
    }

    /**
     * capture() - 文本和 HEX 命中，跨步提取替换及跨轮清零
     */
    void capture()
    {
        Fixture f;
        Sequence::Run task(f.sessions, this);
        QJsonArray steps{
            QJsonObject{{"on", false}, {"send", "BAD"}},
            QJsonObject{{"send", "SN:42"}, {"expect", "SN:"}, {"mode", 2},
                        {"extract_dsl", "n=regex:SN:(?P<id>[0-9]+):group=id;h=hex:1:1;u=modbus:u8:0;s=text:SN"}},
            QJsonObject{{"send", "${n}${h}${u}${s}$${test}"}, {"expect", "424e83SN$${test}"}, {"mode", 1}},
            QJsonObject{{"send", "AC 81"}, {"send_hex", true}, {"expect", "A? b:1xxxxxx1"},
                        {"expect_hex", true}, {"mode", 1}},
            QJsonObject{{"send", "${missing}"}, {"retry", 999}, {"on_timeout", "continue"}},
            QJsonObject{{"send", "tail"}}
        };
        QVERIFY(task.start(steps, 2, false, {}).isEmpty());
        QTRY_VERIFY(!task.running());
        QCOMPARE(f.sessions.current().txPackets, quint64(8));
        QCOMPARE(task.results().at(2)["tx"].toString(), QString("424e83SN${test}"));
        QCOMPARE(task.results().at(3)["status"].toString(), QString("pass"));
        QCOMPARE(task.results().at(4)["attempt"].toInt(), 1);
        QCOMPARE(task.results().at(5)["status"].toString(), QString("sent"));
        QCOMPARE(task.summary().value("ok").toInt(), 8);
        QCOMPARE(task.summary().value("total").toInt(), 10);
        QVERIFY(!task.summary().value("pass").toBool());
    }

    /**
     * isolation() - 迟到帧隔离、手动撤销、任务互斥及断线换代
     */
    void isolation()
    {
        Fixture f;
        f.sessions.current().loopback = false;
        Sequence::Run first(f.sessions, this);
        QVERIFY(first.start({QJsonObject{{"send", "Q"}, {"expect", "OK"}, {"timeout", 200},
                                         {"retry", 1}, {"delay", 120}}}, 1, false, {}).isEmpty());
        QVERIFY(!f.sessions.claimTask(f.sessions.current().id, "script").isEmpty());
        QTRY_COMPARE(first.results().at(0)["status"].toString(), QString("retry"));
        f.sessions.inject("OK");
        QTRY_COMPARE(f.sessions.current().txPackets, quint64(2));
        QVERIFY(first.running());
        f.sessions.inject("O");
        f.sessions.inject("K");
        QTRY_VERIFY(!first.running());
        QCOMPARE(first.results().at(0)["attempt"].toInt(), 2);
        QVERIFY(first.summary().value("pass").toBool());
        Sequence::Run cancel(f.sessions, this);
        QVERIFY(cancel.start({QJsonObject{{"send", "a"}, {"delay", 130}},
                              QJsonObject{{"send", "forbidden"}}}, 5, false, {}).isEmpty());
        QTRY_COMPARE(f.sessions.current().txPackets, quint64(3));
        cancel.stop();
        QVERIFY(cancel.summary().value("stopped").toBool());
        Sequence::Run fail(f.sessions, this);
        QVERIFY(fail.start({QJsonObject{{"expect", "x"}, {"timeout", 10}}}, 10, true, {}).isEmpty());
        QTRY_VERIFY(!fail.running());
        QCOMPARE(fail.summary().value("rounds").toInt(), 1);
        Sequence::Run disconnect(f.sessions, this);
        QVERIFY(disconnect.start({QJsonObject{{"expect", "K"}, {"timeout", 5000}}}, 1, false, {}).isEmpty());
        QTRY_COMPARE(disconnect.results().at(0)["status"].toString(), QString("waiting"));
        f.sessions.closeVirtual();
        QVERIFY(!disconnect.running());
        QVERIFY(disconnect.summary().value("stopped").toBool());
        f.sessions.openVirtual(true);
        QTest::qWait(145);
        QCOMPARE(f.sessions.current().txPackets, quint64(3));
    }

    /**
     * serial() - 使用独立模拟串口核验发送校验、静默窗和应答字节
     */
    void serial()
    {
        SessionStore sessions;
        sessions.current().fields = {{"ser_port", "loop://"}, {"ser_baud", "115200"}};
        sessions.openLink();
        QTRY_VERIFY_WITH_TIMEOUT(sessions.current().open, 10000);
        QCOMPARE(sessions.current().endpoint, QString("loop://"));
        Sequence::Run task(sessions, this);
        QVERIFY(task.start({QJsonObject{{"send", "01 03 00 00 00 01"}, {"send_hex", true},
                                        {"cs", 5}, {"expect", "01 03 00 00 00 01 84 0A"},
                                        {"expect_hex", true}, {"mode", 1}, {"timeout", 3000}}},
                           1, false, {}).isEmpty());
        sessions.deferTask(sessions.current().id, 120);
        QTest::qWait(30);
        QCOMPARE(sessions.current().txBytes, quint64(0));
        QTRY_VERIFY_WITH_TIMEOUT(!task.running(), 5000);
        QVERIFY(task.summary().value("pass").toBool());
        QCOMPARE(task.results().at(0)["rx_hex"].toString(), QString("010300000001840a"));
        QCOMPARE(sessions.current().txBytes, quint64(8));
        QCOMPARE(sessions.current().rxBytes, quint64(8));
        sessions.closeLink();
    }

    /**
     * tabs() - 切换活动标签不改变已运行任务的收发归属
     */
    void tabs()
    {
        Fixture f;
        f.dialog.showDialog();
        f.dialog.findChild<QLineEdit *>("send")->setText("tab");
        f.dialog.findChild<QLineEdit *>("expect")->setText("tab");
        f.dialog.findChild<QLineEdit *>("delay")->setText("80");
        f.dialog.findChild<QLineEdit *>("sequence_loops")->setText("2");
        f.button("seq_run")->click();
        QVERIFY(f.dialog.running());
        f.sessions.add();
        f.sessions.openVirtual(true);
        QVERIFY(!f.dialog.running());
        f.button("seq_run")->click();
        QVERIFY(f.dialog.running());
        f.button("seq_stop")->click();
        QVERIFY(!f.dialog.running());
        QTRY_COMPARE(f.sessions.at(0).txPackets, quint64(2));
        QCOMPARE(f.sessions.at(1).txPackets, quint64(0));
        f.sessions.select(0);
        QTRY_VERIFY(!f.dialog.running());
    }

    /**
     * isolatedExcel() - 在标准库和常规隔离环境中校验文字、错误字面量及单元格上限
     */
    void isolatedExcel()
    {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir("automation"));
        QVERIFY(QFile::copy(":/structured_excel.py", dir.filePath("automation/structured_excel.py")));
        QVERIFY(QFile::copy(":/sequence/seq_report.py", dir.filePath("automation/seq_report.py")));
        QProcess worker;
#ifdef Q_OS_WIN
        const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python");
#else
        const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python3");
#endif
        worker.setWorkingDirectory(dir.path());
        const QString source = R"py(
import sys, pathlib, json, zipfile, xml.etree.ElementTree as ET
sys.path.insert(0, str(pathlib.Path.cwd()))
from automation import structured_excel, seq_report
values = ['=2+3', ' 温度<&> ', 1.25, True, '#N/A', '中'*32767] + ['x'] * 22
pathlib.Path('rows').write_text(json.dumps(values), encoding='utf8')
structured_excel.main('rows', 'samples.xlsx')
seq_report.build_xlsx('test', [], 'ok', ['header'], [{'cells':values}], 'report.xlsx')
for name in ('samples.xlsx', 'report.xlsx'):
    with zipfile.ZipFile(name) as z:
        assert z.testzip() is None
        for entry in z.namelist():
            ET.fromstring(z.read(entry))
        root = ET.fromstring(z.read('xl/worksheets/sheet1.xml'))
        assert not root.findall('.//{*}f')
        cells = root.findall('.//{*}row')[-1].findall('{*}c')
        assert cells[0].attrib['t']=='inlineStr' and cells[0].find('.//{*}t').text == values[0]
        assert cells[1].find('.//{*}t').text == values[1]
        assert cells[2].find('{*}v').text=='1.25' and cells[3].attrib['t']=='b'
        assert cells[4].attrib['t']=='inlineStr' and cells[4].find('.//{*}t').text == '#N/A'
        assert cells[5].find('.//{*}t').text == values[5]
        assert cells[-1].attrib['r'].startswith('AB')
values = ['中'*32768]
pathlib.Path('rows').write_text(json.dumps(values), encoding='utf8')
for writer in (lambda: structured_excel.main('rows', 'too-big.xlsx'),
               lambda: seq_report.build_xlsx('t', [], '', [], [{'cells':values}], 'large.xlsx')):
    try:
        writer()
    except ValueError as exc:
        assert '32767' in str(exc)
    else:
        raise AssertionError('silent truncation')
)py";
        for (bool standardOnly : {true, false}) {
            QStringList args{"-I", "-B", "-X", "utf8", "-c", source};
            if (standardOnly)
                args.prepend("-S");
            worker.start(python, args);
            QVERIFY(worker.waitForFinished(20000));
            QVERIFY2(worker.exitCode() == 0, worker.readAllStandardError().constData());
        }
    }

    /**
     * files() - CSV 重新加载、变量和四种报告的真实文件检查
     */
    void files()
    {
        Fixture f;
        const auto csv = f.dir.filePath("inputs.csv");
        write(csv, "id,cmd\nx,1\n");
        f.settings.setValue("sequence_csv_path", csv);
        f.settings.setValue("sequence_loops", 5);
        f.dialog.showDialog();
        QTRY_VERIFY_WITH_TIMEOUT(f.button("seq_run")->isEnabled(), 8000);
        auto *loops = f.dialog.findChild<QLineEdit *>("sequence_loops");
        QCOMPARE(loops->text(), QString("1"));
        write(csv, "id,cmd\n=evil,one\n,,\nB,\"two,two\"\n");
        f.dialog.findChild<QLineEdit *>("send")->setText("${cmd}");
        f.dialog.findChild<QLineEdit *>("expect")->setText("${cmd}");
        f.button("seq_run")->click();
        QTRY_VERIFY_WITH_TIMEOUT(f.button("seq_export")->isEnabled(), 8000);
        QCOMPARE(f.sessions.current().txPackets, quint64(2));
        QCOMPARE(f.sessions.current().frames.at(2).data, QByteArray("two,two"));
        QCOMPARE(loops->text(), QString("2"));
        QCOMPARE(f.settings.value("sequence_loops").toInt(), 5);
        for (const QString &ext : {"csv", "html", "xml", "xlsx"}) {
            QSignalSpy done(&f.dialog, &SequenceTools::reportReady);
            QFile out(f.dir.filePath("test." + ext));
            f.dialog.exportReport(out.fileName());
            QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 15000);
            QCOMPARE(done.at(0).at(1).toString(), QString());
            QVERIFY(out.open(QFile::ReadOnly));
            const auto bytes = out.readAll();
            if (ext == "html") {
                QVERIFY(bytes.contains("TX=two,two"));
                QVERIFY(bytes.contains("RX=6f6e65"));
            } else if (ext == "csv") {
                QVERIFY(bytes.startsWith(QByteArray::fromHex("efbbbf")));
                QVERIFY(bytes.contains("'=evil"));
            } else if (ext == "xml") {
                QVERIFY(bytes.contains("tests=\"2\""));
                QXmlStreamReader xml(bytes);
                while (!xml.atEnd())
                    xml.readNext();
                QVERIFY(!xml.hasError());
            } else {
                QVERIFY(bytes.startsWith("PK"));
                QVERIFY(bytes.contains("xl/worksheets/sheet1.xml"));
            }
        }
    }
};

QTEST_MAIN(SequenceToolsTest)
#include "sequence_tools_test.moc"
