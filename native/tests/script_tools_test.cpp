/*
 * script_tools_test.cpp - 控制台库、进程通信、取消、会话隔离和宏回放。
 *
 * 只运行内置测试脚本，连接仅为 Virtual 或 pySerial loop://。
 */
#include "ui_state.h"
#include "session/session_store.h"
#include "ui/resources.h"
#include "ui/script_tools.h"
#include <QApplication>
#include <QComboBox>
#include <QFileDialog>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QtTest>

namespace {
/**
 * struct Console - 每例独立的隐藏式控制台
 * @dir: 临时目录
 * @settings: 独立脚本库
 * @sessions: 仅供本例使用的会话
 * @parent: 隐藏的父窗口
 * @tools: 被测控制台
 * @editor: 用户代码区
 * @output: 当前会话的输出区
 */
struct Console {
    QTemporaryDir dir;
    QSettings settings{dir.filePath("script.ini"), QSettings::IniFormat};
    SessionStore sessions;
    QWidget parent;
    ScriptTools tools{&parent, settings, sessions};
    QPlainTextEdit *editor;
    QPlainTextEdit *output;

    /**
     * Console() - 创建隐藏控件，默认不打开任何连接
     */
    Console()
    {
        parent.setAttribute(Qt::WA_DontShowOnScreen);
        parent.setStyleSheet(uiColor("style"));
        tools.showDialog();
        editor = tools.findChild<QPlainTextEdit *>("ScCode");
        output = tools.findChild<QPlainTextEdit *>("ScOut");
    }

    /**
     * click() - 按翻译键操作控制台
     * @key: 操作对应的原版语言键
     */
    void click(const QString &key)
    {
        for (auto *button : tools.findChildren<QPushButton *>())
            if (button->property("ui_key") == key) {
                button->click();
                return;
            }
        QFAIL("missing script button");
    }

    /**
     * run() - 写入并执行本例的测试内容
     * @code: 测试脚本
     */
    void run(const QString &code)
    {
        editor->setPlainText(code);
        click("sc_run");
    }
};
}

class ScriptToolsTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 禁止系统端口和原生文件框，沿用预览字体与样式
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
        qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        qApp->setWindowIcon(QIcon(":/icon.ico"));
    }

    /**
     * duplicateSelection() - 老配置的重名脚本可分别编辑、选中和恢复
     */
    void duplicateSelection()
    {
        Console c;
        const auto raw = R"([{"name":"task","code":"first"},{"name":"task","code":"second"},
                              {"name":"task 2","code":"third"}])";
        c.settings.setValue("script_lib", raw);
        c.settings.setValue("script_active", "task 2");
        c.tools.reloadConfig();
        auto *box = c.tools.findChild<QComboBox *>("ScScript");
        QVERIFY(box);
        QCOMPARE(box->count(), 3);
        QCOMPARE(box->currentIndex(), 2);
        QCOMPARE(c.editor->toPlainText(), QString("third"));
        QCOMPARE(c.settings.value("script_lib").toString(), QString::fromUtf8(raw));
        box->setCurrentIndex(1);
        QCOMPARE(box->currentText(), QString("task 3"));
        QCOMPARE(c.editor->toPlainText(), QString("second"));
        c.editor->setPlainText("edited");
        c.settings.sync();
        c.tools.reloadConfig();
        QCOMPARE(box->currentIndex(), 1);
        QCOMPARE(c.editor->toPlainText(), QString("edited"));
        box->setCurrentIndex(0);
        QCOMPARE(c.editor->toPlainText(), QString("first"));
        QCOMPARE(c.sessions.current().txPackets, quint64(0));
    }

    /**
     * library() - 默认脚本、限长、重载、导入拒绝和授权后不自动执行
     */
    void library()
    {
        Console c;
        QCOMPARE(c.tools.size(), QSize(900, 620));
        const auto root = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        if (!root.isEmpty()) {
            QVERIFY(QDir().mkpath(root));
            QTest::qWait(240);
            QVERIFY(captureUiState(&c.tools, QDir(root).filePath("script.png")));
        }
        auto *names = c.tools.findChild<QComboBox *>("ScScript");
        QVERIFY(names);
        QCOMPARE(names->count(), 1);
        QVERIFY(c.editor->toPlainText().contains("send(\"AT\\r\\n\")"));
        c.click("sc_new");
        QCOMPARE(names->count(), 2);
        c.editor->setPlainText(QString(200022, 'x'));
        QCOMPARE(c.editor->toPlainText().size(), 200000);
        c.editor->setPlainText("log('edit')");
        c.tools.reloadConfig();
        QCOMPARE(names->currentIndex(), 1);
        QCOMPARE(c.editor->toPlainText(), "log('edit')");
        QFile library(c.dir.filePath("lib.json"));
        QVERIFY(library.open(QIODevice::WriteOnly));
        library.write(R"json([{"name":"导入","code":"send('manual')"}])json");
        library.close();
        QVERIFY(c.sessions.openVirtual(true));
        for (bool allow : {false, true}) {
            QTimer timer;
            timer.setInterval(60);
            bool asked = false;
            connect(&timer, &QTimer::timeout, &c.tools, [&] {
                if (auto *box = c.tools.findChild<QMessageBox *>(); box && box->isVisible()) {
                    asked = true;
                    box->button(allow ? QMessageBox::Yes : QMessageBox::No)->click();
                } else if (auto *picker = c.tools.findChild<QFileDialog *>(); picker && picker->isVisible()) {
                    picker->setDirectory(c.dir.path());
                    auto *edit = picker->findChild<QLineEdit *>("fileNameEdit");
                    QVERIFY(edit);
                    edit->setText("lib.json");
                    QCOMPARE(picker->selectedFiles(), QStringList{library.fileName()});
                    static_cast<QDialog *>(picker)->accept();
                }
            });
            timer.start();
            QTimer::singleShot(15000, &timer, [] {
                if (auto *dialog = qobject_cast<QDialog *>(qApp->activeModalWidget()))
                    dialog->reject();
            });
            c.click("sc_import");
            QVERIFY(asked);
            QCOMPARE(names->count(), allow ? 3 : 2);
            QCOMPARE(c.sessions.current().txBytes, 0);
            QVERIFY(!c.tools.running());
        }
        QCOMPARE(c.editor->toPlainText(), "send('manual')");
    }

    /**
     * simulated() - 经模拟串口校验原始字节、标准输出隔离和七个脚本 API
     */
    void simulated()
    {
        Console c;
        c.sessions.current().fields = {{"ser_port", "loop://"}, {"ser_baud", "115200"}};
        c.sessions.openLink();
        QTRY_VERIFY(c.sessions.current().open);
        c.run(R"py(print("stdout")
log("start")
check(send("0x41, 42 00 FF", hex=True) == 4, "len")
check(expect("41 42", hex=True) == b"AB", "prefix")
check(expect(hexs("00 FF")) == b"\x00\xff", "tail")
sleep(10)
check(recv(timeout=0) == b"", "empty")
check(expect("missing", timeout=20) is None, "timeout")
)py");
        QTRY_VERIFY(!c.tools.running());
        const auto expected = trKey("sc_done_ok").replace("{ok}", "5").replace("{fail}", "0");
        QVERIFY2(c.output->toPlainText().contains(expected), qPrintable(c.output->toPlainText()));
        QCOMPARE(c.sessions.current().txBytes, 4);
        QCOMPARE(c.sessions.current().rxBytes, 4);
        QVERIFY(c.sessions.task(c.sessions.current().id).isEmpty());
        c.sessions.closeLink();
    }

    /**
     * chunks() - 跨分片匹配，超时未消费字节和队列截断只告警一次
     */
    void chunks()
    {
        Console c;
        QVERIFY(c.sessions.openVirtual(false));
        c.run(R"py(check(expect("BCD") == b"ABCD")
check(recv(0) == b"tail")
check(expect("no", 20) is None)
check(recv() == b"left")
)py");
        c.sessions.inject("AB");
        c.sessions.inject("CDtail");
        c.sessions.inject("left");
        QTRY_VERIFY(!c.tools.running());
        const auto ok = trKey("sc_done_ok").replace("{ok}", "4").replace("{fail}", "0");
        QVERIFY2(c.output->toPlainText().contains(ok), qPrintable(c.output->toPlainText()));
        c.run("sleep(100)\ncheck(expect('BC', 0) == b'ABC')\ncheck(recv(0) == b'D')");
        c.sessions.inject("AB");
        c.sessions.inject("CD");
        QTRY_VERIFY(!c.tools.running());
        QVERIFY(c.output->toPlainText().contains(trKey("sc_done_ok").replace("{ok}", "2").replace("{fail}", "0")));
        c.run("sleep(100)\ncheck(recv() == b'z')");
        c.sessions.inject(QByteArray(1 << 20, 'x'));
        c.sessions.inject(QByteArray(1 << 20, 'y'));
        c.sessions.inject("z");
        QTRY_VERIFY(!c.tools.running());
        QCOMPARE(c.output->toPlainText().count("1024 KB"), 1);
        QVERIFY(c.output->toPlainText().contains("✓ check"));
    }

    /**
     * boundaryMatch() - 新块使等待缓存超过上限时先提取跨边界模式并保存剩余字节
     */
    void boundaryMatch()
    {
        Console c;
        QVERIFY(c.sessions.openVirtual(false));
        connect(&c.sessions, &SessionStore::traffic, &c.sessions, [&](int, bool tx, const QByteArray &data) {
            if (tx && data == "ready")
                c.sessions.inject("B" + QByteArray((1 << 20) - 1, 'x'));
        });
        c.run("expect('missing', 100)\nsend('ready')\ncheck(expect('AB', 5000)==b'AB')\n"
              "check(len(recv(0))==1048575)");
        c.sessions.inject("A");
        QTRY_VERIFY_WITH_TIMEOUT(!c.tools.running(), 8000);
        const auto ok = trKey("sc_done_ok").replace("{ok}", "2").replace("{fail}", "0");
        QVERIFY2(c.output->toPlainText().contains(ok), qPrintable(c.output->toPlainText()));
    }

    /**
     * ownership() - 两标签并行、独立日志、停止死循环、断线重开时旧轮不发送
     */
    void ownership()
    {
        Console c;
        QVERIFY(c.sessions.openVirtual(true));
        const auto first = c.sessions.current().id;
        c.run("log('first')\nsleep(120)\nsend('one')\ncheck(expect('one') == b'one')");
        QVERIFY(c.tools.running(first));
        QCOMPARE(c.sessions.add(), 1);
        QVERIFY(c.sessions.openVirtual(true));
        c.run("log('second')\nwhile True: pass");
        QTRY_VERIFY(c.output->toPlainText().contains("second"));
        QTRY_VERIFY(!c.tools.running(first));
        QVERIFY(!c.output->toPlainText().contains("first"));
        QVERIFY(c.tools.running());
        QCOMPARE(c.sessions.at(0).txBytes, 3);
        QCOMPARE(c.sessions.at(1).txBytes, 0);
        c.click("sc_stop");
        QVERIFY(!c.tools.running());
        c.run("sleep(90)\nsend('old')");
        QVERIFY(c.sessions.closeVirtual());
        QVERIFY(c.sessions.openVirtual(true));
        QTest::qWait(200);
        QCOMPARE(c.sessions.current().txBytes, 0);
        QVERIFY(!c.tools.running());
        QVERIFY(c.sessions.select(0));
        QVERIFY(c.output->toPlainText().contains("first"));
        QVERIFY(!c.output->toPlainText().contains("second"));
        c.click("sc_clear_out");
        QVERIFY(c.output->toPlainText().isEmpty());
        c.run("log('wait')\nrecv(60000)");
        QTRY_VERIFY(c.output->toPlainText().contains("wait"));
        c.tools.close();
        QVERIFY(!c.tools.running());
    }

    /**
     * errors() - 语法错误、超时参数错误和失败断言均可回收
     */
    void errors()
    {
        Console c;
        QVERIFY(c.sessions.openVirtual(false));
        c.run("if:");
        QTRY_VERIFY(!c.tools.running());
        QVERIFY(c.output->toPlainText().contains("语法错误"));
        c.run("recv(-1)");
        QTRY_VERIFY(!c.tools.running());
        QVERIFY(c.output->toPlainText().contains("ValueError"));
        c.run("check(False, 'assertion')");
        QTRY_VERIFY(!c.tools.running());
        QVERIFY(c.output->toPlainText().contains("✗ assertion"));
        QVERIFY(c.output->toPlainText().contains(trKey("sc_done_fail").replace("{ok}", "0")
                                                                      .replace("{fail}", "1")));
    }

    /**
     * macro() - 录制转义字节、二进制和时间间隔，生成后回放核对实际发送
     */
    void macro()
    {
        Console c;
        QVERIFY(c.sessions.openVirtual(true));
        const auto first = c.sessions.current().id;
        c.click("sc_rec");
        QVERIFY(c.tools.recording(first));
        const QByteArray text = "AT\"\\\r\n";
        const auto binary = QByteArray::fromHex("ff00");
        QVERIFY(c.sessions.sendBytes(text).isEmpty());
        QTRY_COMPARE(c.sessions.current().rxPackets, 1);
        QTest::qWait(90);
        QVERIFY(c.sessions.sendBytes(binary).isEmpty());
        QTRY_COMPARE(c.sessions.current().rxPackets, 2);
        c.click("sc_rec");
        QVERIFY(!c.tools.recording(first));
        const auto code = c.editor->toPlainText();
        QVERIFY(code.contains("sleep("));
        QVERIFY(code.contains("send(hexs(\"FF 00\"))"));
        QCOMPARE(code.count("check("), 2);
        c.click("sc_run");
        QTRY_VERIFY(!c.tools.running());
        QCOMPARE(c.sessions.current().txPackets, 4);
        QCOMPARE(c.sessions.current().frames.at(4).data, text);
        QCOMPARE(c.sessions.current().frames.at(6).data, binary);
        QVERIFY(c.output->toPlainText().contains(trKey("sc_done_ok").replace("{ok}", "2")
                                                                    .replace("{fail}", "0")));
        c.click("sc_rec");
        QVERIFY(c.sessions.sendBytesAt(0, "ignored", {}, false).isEmpty());
        QTRY_COMPARE(c.sessions.current().rxPackets, 5);
        c.click("sc_rec");
        QVERIFY(!c.editor->toPlainText().contains("send("));
    }
};

QTEST_MAIN(ScriptToolsTest)
#include "script_tools_test.moc"
