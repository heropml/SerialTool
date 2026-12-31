/*
 * terminal_test.cpp - 从主窗口验证 M4 分块格式、逐键模式、日志和终端配置。
 *
 * 使用临时目录、内存 Virtual 端点与模拟的二进制数据，不枚举设备。
 */
#include "ui_state.h"
#include "ui/main_window.h"
#include "ui/terminal_stamp.h"
#include "ui/record_tools.h"
#include "ui/sidebar.h"
#include "ui/resources.h"
#include "session/receive_format.h"
#include <QFileDialog>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextEdit>
#include <QtTest>

namespace {
/**
 * click() - 按原版界面键点击指定按钮
 * @win: 受测主窗口
 * @key: 按钮翻译键
 */
void click(MainWindow &win, const QString &key)
{
    for (auto *button : win.findChildren<QPushButton *>()) {
        if (button->property("ui_key") == key) {
            button->click();
            return;
        }
    }
    QFAIL(qPrintable(key));
}
}

class TerminalTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 禁用扫描，并复用 Windows 预览窗口的样式
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        qApp->setWindowIcon(QIcon(":/icon.ico"));
    }

    /**
     * splitBytePairs_data() - 固定原版严格解码时能映射为一个字符的双字节组合数
     */
    void splitBytePairs_data()
    {
        QTest::addColumn<QString>("codec");
        QTest::addColumn<int>("mapped");
        QTest::newRow("gb2312") << QString("gb2312") << 7445;
        /* 23940 个双字节字符和 1260 个截断的四字节前缀各产生一个字符。 */
        QTest::newRow("gb18030") << QString("gb18030") << 25200;
        QTest::newRow("gbk") << QString("gbk") << 21791;
        QTest::newRow("big5") << QString("big5") << 13710;
    }

    /**
     * splitBytePairs() - 穷举两字节输入，校验任意分包与完整解码一致
     */
    void splitBytePairs()
    {
        QFETCH(QString, codec);
        QFETCH(int, mapped);
        int count = 0;
        for (int word = 0; word <= 0xffff; ++word) {
            const char bytes[] = {char(word >> 8), char(word & 0xff)};
            const QByteArray pair(bytes, 2);
            const auto expected = SessionStore::decodeText(pair, codec);
            QByteArray tail;
            auto text = ReceiveFormat::decode(pair.first(1), codec, tail);
            text += ReceiveFormat::decode(pair.last(1), codec, tail);
            text += SessionStore::decodeText(tail, codec);
            QCOMPARE(text, expected);
            count += expected.size() == 1;
        }
        QCOMPARE(count, mapped);
    }

    /**
     * invalidPrefixes() - 非法序列不能占用下一字符，合法四字节可在任意位置分段
     */
    void invalidPrefixes()
    {
        for (const auto hex : {"e080", "f080", "f490"}) {
            const auto raw = QByteArray::fromHex(hex);
            QByteArray tail;
            QCOMPARE(ReceiveFormat::decode(raw, "auto", tail), SessionStore::decodeText(raw, "gbk"));
            QVERIFY(tail.isEmpty());
            QCOMPARE(ReceiveFormat::decode(raw, "utf-8", tail), QString::fromUtf8(raw));
            QVERIFY(tail.isEmpty());
        }
        const auto raw = QByteArray::fromHex("ff813041d6d081308141d6d0813081309439fc36e3329a35");
        const auto expected = QStringLiteral("\ufffd\ufffd0A中\ufffd0丄中\u0080\U0001f600\U0010ffff");
        for (int i = 0; i <= raw.size(); ++i) {
            QByteArray tail;
            auto decoded = ReceiveFormat::decode(raw.left(i), "gb18030", tail);
            decoded += ReceiveFormat::decode(raw.mid(i), "gb18030", tail);
            QCOMPARE(decoded, expected);
            QVERIFY(tail.isEmpty());
        }
        QCOMPARE(SessionStore::encodeText(expected.right(5), "gb18030"), raw.right(12));
    }

    /**
     * formats() - 检查文本残片、全部转储宽度及定长数值的余数和字节序
     */
    void formats()
    {
        QByteArray tail;
        QCOMPARE(ReceiveFormat::decode("\xe4\xbd", "auto", tail), QString());
        QCOMPARE(ReceiveFormat::decode("\xa0", "auto", tail), QString("你"));
        QVERIFY(tail.isEmpty());
        for (const auto *encoding : {"gbk", "gb2312", "gb18030", "big5"}) {
            const auto bytes = SessionStore::encodeText("中文", encoding);
            QString decoded;
            for (char byte : bytes)
                decoded += ReceiveFormat::decode(QByteArray(1, byte), encoding, tail);
            QCOMPARE(decoded, QString("中文"));
            QVERIFY(tail.isEmpty());
        }
        QCOMPARE(ReceiveFormat::decode(QByteArray::fromHex("81d6"), "gb2312", tail), QStringLiteral("\ufffd"));
        QCOMPARE(tail, QByteArray::fromHex("d6"));
        QCOMPARE(ReceiveFormat::decode(QByteArray::fromHex("d0"), "gb2312", tail), QStringLiteral("中"));
        QVERIFY(tail.isEmpty());
        for (int n : {8, 16, 32, 64}) {
            const auto lines = ReceiveFormat::dump(QByteArray(n + 1, 'A'), n).split('\n');
            QCOMPARE(lines.size(), 2);
            QVERIFY(lines[1].startsWith(QString::number(n, 16).toUpper().rightJustified(8, '0') + "  41"));
            QVERIFY(lines[1].endsWith("|A|"));
        }
        QCOMPARE(ReceiveFormat::numeric("\x01", "u16", false, tail), QString());
        QCOMPARE(ReceiveFormat::numeric("\x02", "u16", false, tail), QString("  513"));
        QCOMPARE(ReceiveFormat::numeric("\xff\xfe", "i16", true, tail), QString("    -2"));
        QCOMPARE(ReceiveFormat::numeric(QByteArray::fromHex("0000c03f"), "f32", false, tail).trimmed(), QString("1.5"));
        for (const auto &type : {"u8", "i8", "u16", "i16", "u32", "i32", "f32"}) {
            for (bool big : {false, true}) {
                const auto result = ReceiveFormat::numeric(QByteArray(4, '\0'), type, big, tail);
                QVERIFY(!result.trimmed().isEmpty());
                QVERIFY(tail.isEmpty());
            }
        }
    }

    /**
     * logs() - 模拟大小和日期轮转、并发占用、重连与轮转失败
     */
    void logs()
    {
        QTemporaryDir temp;
        const auto now = QDateTime(QDate(2026, 12, 29), QTime(11, 0));
        const auto base = temp.filePath("%date-%port-%n.log");
        LiveLog log;
        QCOMPARE(LiveLog::limit("1.5K"), 1536);
        QCOMPARE(LiveLog::limit("2"), 2097152);
        QCOMPARE(LiveLog::limit("none"), 0);
        QCOMPARE(LiveLog::path("test.log", "", 1, now), QString("test_001.log"));
        QVERIFY(log.start("a", base, "loop://", 70, now).isEmpty());
        const auto first = log.current("a");
        QVERIFY(first.endsWith("20261229-loop___-000.log"));
        QVERIFY(!log.start("b", base, "loop://", 0, now).isEmpty());
        QVERIFY(log.write("a", QString(80, 'x'), false, now).isEmpty());
        QVERIFY(log.current("a").endsWith("001.log"));
        log.resize("a", 0);
        QVERIFY(log.write("a", "b", true, now.addDays(1)).isEmpty());
        QVERIFY(log.current("a").endsWith("20261230-loop___-000.log"));
        log.stop("a", true);
        QVERIFY(log.requested("a"));
        QVERIFY(log.current("a").isEmpty());
        QVERIFY(log.resume("a").isEmpty());
        log.stop("a");
        QVERIFY(!log.requested("a"));
        QVERIFY(log.resume("a").isEmpty());
        QVERIFY(log.current("a").isEmpty());
        QFile file(first);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.readAll().contains(QByteArray(80, 'x')));
        const auto daily = temp.filePath("%time.log");
        QVERIFY(log.start("same", daily, "", 0, now).isEmpty());
        QVERIFY(log.write("same", "day2", true, now.addDays(1)).isEmpty());
        QVERIFY(!log.start("blocked", daily, "", 0, now).isEmpty());
        const auto a = temp.filePath("test.log");
        QVERIFY(log.start("a", a, "", 1, now).isEmpty());
        QVERIFY(log.start("b", temp.filePath("test_001.log"), "", 0, now).isEmpty());
        QVERIFY(!log.write("a", "rotate", true, now).isEmpty());
        QCOMPARE(log.current("a"), a);
    }

    /**
     * streams() - 验证分行、相对时间戳、ANSI 残片、选区、冻结与换视图
     */
    void streams()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("t.ini"), QSettings::IniFormat);
        MainWindow win(settings);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        auto *store = win.findChild<SessionStore *>();
        auto *side = win.findChild<SideBar *>();
        auto *output = win.findChild<QTextEdit *>("RecvBox");
        click(win, "quick_virtual");
        win.findChild<QAbstractButton *>("sw_line_split")->setChecked(true);
        side->sw_show_timestamp->setChecked(true);
        side->cb_ts_format->setCurrentIndex(2);
        win.findChild<QAbstractButton *>("sw_packet_split")->setChecked(true);
        store->inject("abc\r");
        QTRY_COMPARE(output->toPlainText(), QString("[+0.000] ← abc"));
        QTest::qWait(30);
        store->inject("\ndef\n");
        QTRY_VERIFY(output->toPlainText().endsWith("← def"));
        QCOMPARE(output->document()->blockCount(), 2);
        side->sw_show_timestamp->setChecked(false);
        win.findChild<QAbstractButton *>("sw_line_split")->setChecked(false);
        win.findChild<QAbstractButton *>("sw_ansi")->setChecked(true);
        side->btn_clear->click();
        store->inject("\x1b[3");
        store->inject("1mRED\x1b[0m plain");
        QTRY_COMPARE(output->toPlainText(), QString("RED plain"));
        auto cursor = output->textCursor();
        cursor.setPosition(1);
        const auto red = cursor.charFormat().foreground().color();
        cursor.setPosition(9);
        QVERIFY(red != cursor.charFormat().foreground().color());
        cursor.setPosition(4, QTextCursor::KeepAnchor);
        output->setTextCursor(cursor);
        store->inject(" xyz");
        QTRY_VERIFY(output->toPlainText().endsWith(" xyz"));
        QCOMPARE(output->textCursor().selectedText(), QString("plain"));
        side->sw_freeze_view->setChecked(true);
        const auto bytes = store->current().rxBytes;
        store->inject("hide");
        QTRY_COMPARE(store->current().rxBytes, bytes + 4);
        QVERIFY(!output->toPlainText().contains("hide"));
        side->sw_freeze_view->setChecked(false);
        side->btn_clear->click();
        side->cb_view_mode->setCurrentIndex(3);
        store->inject("\x01");
        store->inject("\x02");
        QTRY_COMPARE(output->toPlainText().trimmed(), QString("513"));
        store->inject("\x03");
        QTRY_COMPARE(store->current().rxBytes, quint64(3));
        side->cb_view_mode->setCurrentIndex(2);
        QVERIFY(output->toPlainText().endsWith("03"));
        side->btn_clear->click();
        store->inject("AB");
        QTRY_COMPARE(output->toPlainText(), ReceiveFormat::dump("AB", 16));
        win.close();
    }

    /**
     * stampHistory() - 验证历史裁剪不累积格式，记录定位只选中仍在文档的目标行
     */
    void stampHistory()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("t.ini"), QSettings::IniFormat);
        settings.setValue("max_lines", 100);
        MainWindow win(settings);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        auto *store = win.findChild<SessionStore *>();
        auto *side = win.findChild<SideBar *>();
        auto *records = win.findChild<RecordTools *>();
        QVERIFY(store && side && records);
        click(win, "quick_virtual");
        side->sw_show_timestamp->setChecked(true);
        win.findChild<QAbstractButton *>("sw_line_split")->setChecked(true);
        auto *output = win.receiveView();
        auto *doc = output->document();
        for (int i = 0; i < 130; ++i) {
            const auto row = QByteArray::number(i) + "-stamp\n";
            QCOMPARE(store->inject(row), row.size());
            QTest::qWait(i == 104 || i == 105 ? 25 : 2);
        }
        QTRY_VERIFY(output->toPlainText().endsWith("129-stamp"));
        QCOMPARE(doc->blockCount(), 100);
        QVERIFY(doc->allFormats().size() < 24);
        const auto target = doc->findBlockByNumber(75);
        const auto *stamp = dynamic_cast<const TerminalStamp *>(target.userData());
        QVERIFY(stamp);
        QCOMPARE(stamp->timeMs, store->current().frames.at(105).time.toMSecsSinceEpoch());
        records->jumpRequested(stamp->timeMs);
        QVERIFY(output->textCursor().selectedText().contains("105-stamp"));
        side->btn_clear->click();
        QVERIFY(!doc->begin().userData());
    }

    /**
     * freezeAndSwitch() - 通过界面启停真实临时日志，冻结和切换后检查归属
     */
    void freezeAndSwitch()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("t.ini"), QSettings::IniFormat);
        settings.setValue("log_last_dir", temp.path());
        MainWindow win(settings);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        auto *store = win.findChild<SessionStore *>();
        auto *side = win.findChild<SideBar *>();
        auto *output = win.findChild<QTextEdit *>("RecvBox");
        auto *log = win.findChild<QAbstractButton *>("sw_log_file");
        click(win, "quick_virtual");
        const auto path = temp.filePath("body.log");
        QTimer choose;
        connect(&choose, &QTimer::timeout, &win, [&win, &choose, path] {
            auto *dialog = win.findChild<QFileDialog *>();
            if (dialog && dialog->isVisible()) {
                choose.stop();
                /* Qt 在文件名框已有焦点时会保留默认名，显式替换并核验实际路径。 */
                auto *edit = dialog->findChild<QLineEdit *>("fileNameEdit");
                QVERIFY(edit);
                edit->setText(QFileInfo(path).fileName());
                QCOMPARE(dialog->selectedFiles(), QStringList{path});
                static_cast<QDialog *>(dialog)->accept();
            }
        });
        choose.start(25);
        QTimer::singleShot(10000, &win, [&win] {
            if (auto *dialog = win.findChild<QFileDialog *>())
                dialog->reject();
        });
        log->click();
        QVERIFY(!choose.isActive());
        QVERIFY(log->isChecked());
        side->sw_freeze_view->setChecked(true);
        auto *save = win.findChild<QTimer *>("SaveSettings");
        QVERIFY(save);
        save->stop();
        store->inject("frozen");
        QTRY_COMPARE(store->current().rxBytes, quint64(6));
        QTest::qWait(120);
        QVERIFY(!save->isActive());
        QVERIFY(output->toPlainText().isEmpty());
        win.findChild<QPushButton *>("SessionAddBtn")->click();
        QVERIFY(!log->isChecked());
        click(win, "quick_virtual");
        QVERIFY(store->sendBytesAt(0, "background").isEmpty());
        store->inject("second");
        QTRY_COMPARE(store->at(0).rxBytes, quint64(16));
        QTRY_COMPARE(win.receiveView()->toPlainText(), QString("second"));
        win.findChild<QTabBar *>()->setCurrentIndex(0);
        QVERIFY(log->isChecked());
        QVERIFY(output->toPlainText().isEmpty());
        log->click();
        QFile file(path);
        QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(file.errorString() + " " + QDir(temp.path()).entryList().join(',')));
        const auto data = file.readAll();
        QVERIFY(data.contains("frozen"));
        QCOMPARE(data.count("background"), 2);
        QVERIFY(!data.contains("second"));
        win.close();
    }

    /**
     * exampleAndLimits() - 验证内置工程替换旧工作区、终端选项和行数限制
     */
    void exampleAndLimits()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("t.ini"), QSettings::IniFormat);
        MainWindow win(settings);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        auto *store = win.findChild<SessionStore *>();
        auto *side = win.findChild<SideBar *>();
        QPointer<QTextEdit> previous = win.receiveView();
        win.findChild<QTextEdit *>("SendBox")->setPlainText("first");
        click(win, "quick_example");
        auto *output = win.receiveView();
        QVERIFY(output && output != previous.data());
        QCOMPARE(output, win.findChild<QTextEdit *>("RecvBox"));
        QCOMPARE(store->count(), 1);
        QCOMPARE(store->current().protocol, QString("Virtual"));
        QVERIFY(!store->current().open);
        QVERIFY(store->current().display.value("rx_hex").toBool());
        QVERIFY(store->at(0).draft != "first");
        output->setPlainText(QString("x\n").repeated(500));
        side->ed_max_lines->setText("invalid");
        side->sw_wrap->click();
        QCOMPARE(output->document()->blockCount(), 501);
        emit side->ed_max_lines->editingFinished();
        QCOMPARE(output->document()->blockCount(), 501);
        output->clear();
        side->ed_max_lines->setText("9999999999999");
        emit side->ed_max_lines->editingFinished();
        QCOMPARE(output->document()->maximumBlockCount(), 1000000);
        side->ed_max_lines->setText("2");
        emit side->ed_max_lines->editingFinished();
        QCOMPARE(output->document()->maximumBlockCount(), 100);
        side->cb_view_mode->setCurrentIndex(0);
        side->btn_open->click();
        store->inject(QByteArray(30000, 'a'));
        QTRY_COMPARE(output->document()->characterCount(), 25601);
        win.hide();
    }

    /**
     * scenes_data() - 为原版截图对照提供终端模式和接收视图
     */
    void scenes_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<int>("mode");
        QTest::newRow("hex") << QString("view-hex") << 1;
        QTest::newRow("dump") << QString("view-dump") << 2;
        QTest::newRow("numbers") << QString("view-num") << 3;
        QTest::newRow("terminal") << QString("view-terminal") << 4;
        QTest::newRow("options") << QString("view-more") << 5;
    }

    /**
     * scenes() - 在同一规格的隐藏窗口里打开回环并核对显示和收发统计
     */
    void scenes()
    {
        QFETCH(QString, name);
        QFETCH(int, mode);
        QTemporaryDir temp;
        QSettings settings(temp.filePath("t.ini"), QSettings::IniFormat);
        MainWindow win(settings);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.resize(1320, 940);
        win.show();
        auto *side = win.findChild<SideBar *>();
        auto *store = win.findChild<SessionStore *>();
        auto *output = win.findChild<QTextEdit *>("RecvBox");
        click(win, "quick_virtual");
        if (mode < 4) {
            side->cb_view_mode->setCurrentIndex(mode);
            win.findChild<QTextEdit *>("SendBox")->setPlainText("CommTool 0123456789!");
            click(win, "send_btn");
            QTRY_COMPARE(store->current().rxBytes, quint64(20));
            QCOMPARE(store->current().txBytes, quint64(20));
            QVERIFY(output->toPlainText().contains(mode == 1 ? "43 6F" : mode == 2 ? "00000000" : "28483"));
        } else if (mode == 4) {
            win.findChild<QAbstractButton *>("sw_terminal")->click();
            QVERIFY(store->current().display.value("terminal_on").toBool());
            QVERIFY(!side->sw_freeze_view->isEnabled());
        } else {
            side->sec_recv_more->setChecked(true);
            win.findChild<QAbstractButton *>("sw_line_split")->setChecked(true);
        }
        const auto root = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        if (!root.isEmpty()) {
            QTest::qWait(260);
            QVERIFY(captureUiState(&win, QDir(root).filePath(name + ".png")));
        }
        win.close();
    }
};

QTEST_MAIN(TerminalTest)
#include "terminal_test.moc"
