/*
 * frame_tools_test.cpp - 组帧、字段、构造器字节和非模态窗口联调。
 *
 * 仅用内存 Virtual，会话设置位于临时目录。
 */
#include "ui_state.h"
#include "protocol/frames.h"
#include "session/session_store.h"
#include "ui/frame_tools.h"
#include "ui/resources.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFileDialog>
#include <QJsonDocument>
#include <QMessageBox>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QTabWidget>
#include <QTextDocument>
#include <QtTest>

namespace {
/**
 * action() - 查找本窗口内指定原版翻译键的按钮
 * @dialog: 帧窗口
 * @key: 按钮语言键
 *
 * Return: 窗口管理的按钮，找不到返回空指针。
 */
QPushButton *action(QWidget *dialog, const QString &key)
{
    for (auto *button : dialog->findChildren<QPushButton *>())
        if (button->property("ui_key") == key)
            return button;
    return nullptr;
}
}

class FrameToolsTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 使用预览版控件风格并禁止扫描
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
     * fields() - 读写整数边界、浮点、字符串、自动长度和校验
     */
    void fields()
    {
        QJsonArray rows{QJsonArray{"hex", "hex", "AA 55"}, QJsonArray{"length", "u8", ""},
                        QJsonArray{"num", "i16le", "-0x100"}, QJsonArray{"num", "f32be", "1.5"},
                        QJsonArray{"ascii", "ascii", "AT"}, QJsonArray{"checksum", 3, ""}};
        QByteArray frame;
        int error;
        QVERIFY(Frames::build(rows, frame, error).isEmpty());
        QCOMPARE(error, -1);
        QCOMPARE(frame.left(11), QByteArray::fromHex("AA550900FF3FC000004154"));
        QCOMPARE(frame.size(), 12);
        QStringList invalid;
        const auto rules = Frames::parse("# ignored\nAA 55 | len=2:u8x, n=3:i16lex, f=5:f32be, 9:str2, "
                                         "0:hex2, 99:i8\nbad | 0:u8\nx=0:u64\n0:u8", &invalid);
        QCOMPARE(invalid.size(), 2);
        QCOMPARE(rules.size(), 2);
        const auto first = rules.first();
        QCOMPARE(first.header, QByteArray::fromHex("aa55"));
        QStringList decoded;
        for (const auto &field : first.fields)
            decoded.append(Frames::read(frame, field));
        QCOMPARE(decoded, QStringList({"0x9", "-0x100", "1.5", "AT", "AA 55", ""}));
        QVERIFY(decoded.last().isNull());
        for (const auto &bad : {QJsonArray{"num", "i8", "128"}, QJsonArray{"num", "u16be", "-1"},
                                QJsonArray{"num", "u32le", "4294967296"}, QJsonArray{"length", "u16le", ""},
                                QJsonArray{"hex", "hex", "F01"}, QJsonArray{"ascii", "ascii", "中"},
                                QJsonArray{"checksum", 0, ""}, QJsonArray{"unknown", "u8", "5"}}) {
            rows[2] = bad;
            QVERIFY(!Frames::build(rows, frame, error).isEmpty());
            QCOMPARE(error, 2);
            QVERIFY(frame.isEmpty());
        }
        rows[2] = QJsonArray{"ascii", "ascii", QString(256, 'A')};
        QVERIFY(!Frames::build(rows, frame, error).isEmpty());
        QCOMPARE(error, 1);
        QVERIFY(!Frames::build({QJsonArray{"checksum", 1, ""}}, frame, error).isEmpty());
    }

    /**
     * stream() - 分片、粘包、噪声、重同步和 TCP 对端隔离
     */
    void stream()
    {
        Frames::Stream stream;
        QJsonObject cfg{{"on", true}, {"header", "AA 55"}, {"len_off", 2}, {"len_width", 1}, {"max_frame", 16}};
        const auto a = QByteArray::fromHex("aa55050102");
        const auto b = QByteArray::fromHex("aa550403");
        const QString tcp = "TCP Server";
        QCOMPARE(stream.feed(a + b, tcp, "A"), QList<QByteArray>({a + b}));
        stream.configure(cfg);
        QVERIFY(stream.feed("noise" + a.left(1), tcp, "A").isEmpty());
        QCOMPARE(stream.stats.skipped, 5u);
        QCOMPARE(stream.feed(b + b, tcp, "B"), QList<QByteArray>({b, b}));
        QCOMPARE(stream.feed(a.mid(1) + b, tcp, "A"), QList<QByteArray>({a, b}));
        QCOMPARE(stream.feed(QByteArray::fromHex("aa5501aa55ff") + b, tcp, "A"), QList<QByteArray>({b}));
        QCOMPARE(stream.stats.bad, 1u);
        QCOMPARE(stream.stats.oversize, 1u);
        QCOMPARE(stream.feed(a.left(2), "UDP", "A"), QList<QByteArray>({a.left(2)}));
        cfg["udp_stream"] = true;
        stream.configure(cfg);
        for (const auto protocol : {"UDP", "UDP Multicast"}) {
            QVERIFY(stream.feed(a.left(2), protocol, "A").isEmpty());
            QCOMPARE(stream.feed(b, protocol, "B"), QList<QByteArray>({b}));
            QCOMPARE(stream.feed(a.mid(2), protocol, "A"), QList<QByteArray>({a}));
            for (int i = 0; i < 300; ++i)
                stream.feed(a.left(2), protocol, QString::number(i));
            QVERIFY(stream.tails.size() <= 64);
            QCOMPARE(stream.feed(a.mid(2), protocol, "299"), QList<QByteArray>({a}));
            stream.configure(cfg);
        }
        for (bool big : {false, true}) {
            for (int width : {2, 4}) {
                cfg["len_width"] = width;
                cfg["len_extra"] = width + 2;
                cfg["len_be"] = big;
                stream.configure(cfg);
                QByteArray length(width, 0);
                length[big ? width - 1 : 0] = 1;
                auto full = a.left(2) + length + "!";
                QVERIFY(stream.feed(full.chopped(1), tcp, "A").isEmpty());
                QCOMPARE(stream.feed("!", tcp, "A"), QList<QByteArray>({full}));
            }
        }
    }

    /**
     * limits() - 验证长帧续收、超限重同步与长度字段配置边界
     */
    void limits()
    {
        Frames::Stream stream;
        stream.configure({{"on", true}, {"header", "AA"}, {"len_off", 1}, {"len_width", 4},
                          {"len_extra", 5}, {"max_frame", 10000000}});
        QCOMPARE(stream.limit, 1024 * 1024);
        const QString serial = "Serial";
        auto valid = QByteArray::fromHex("aa01000000ff");
        auto huge = QByteArray::fromHex("aaffffffff");
        QCOMPARE(stream.feed(huge + valid, serial, {}), QList<QByteArray>{valid});
        QCOMPARE(stream.stats.oversize, 1u);
        const auto large = QByteArray::fromHex("aa00000100") + QByteArray(65536, 'A');
        QVERIFY(stream.feed(large.left(8205), serial, {}).isEmpty());
        QCOMPARE(stream.stats.waiting, 8205u);
        const QList<QByteArray> expectedFrames{large, valid};
        QCOMPARE(stream.feed(large.mid(8205) + valid, serial, {}), expectedFrames);
        QCOMPARE(stream.stats.waiting, 0u);
        stream.configure({{"on", true}, {"header", "AA"}, {"len_off", 1}, {"len_width", 4},
                          {"len_extra", 5}, {"max_frame", 8192}});
        QCOMPARE(stream.feed(large.left(8205) + valid, serial, {}), QList<QByteArray>{valid});
        QCOMPARE(stream.stats.oversize, 2u);
        QCOMPARE(stream.stats.waiting, 0u);
        stream.configure({{"on", true}, {"header", "A?"}, {"max_frame", 1}, {"len_width", 3}});
        QCOMPARE(stream.width, 2);
        QCOMPARE(stream.limit, 16);
        QCOMPARE(stream.feed(huge, serial, {}), QList<QByteArray>{huge});
        QByteArray result;
        int bad;
        for (int i = 1; i <= 9; ++i) {
            QJsonArray rows{QJsonArray{"ascii", "ascii", "123456789"}, QJsonArray{"checksum", i, ""}};
            QVERIFY(Frames::build(rows, result, bad).isEmpty());
            QByteArray expected("123456789");
            QVERIFY(SessionStore::appendChecksum(expected, i));
            QCOMPARE(result, expected);
        }
    }

    /**
     * liveStream() - 旧键迁移、切换会话、重连、实时诊断以及 CSV 导出
     */
    void liveStream()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("stream.ini"), QSettings::IniFormat);
        settings.setValue("frame_header", "AA 55");
        settings.setValue("frame_fields", "cmd=3:u8x, text=4:str2, tail=6:u8");
        settings.setValue("stream_frame", R"({"on":true,"header":"AA55","len_off":2,"len_width":1})");
        SessionStore sessions;
        QWidget parent;
        parent.setAttribute(Qt::WA_DontShowOnScreen);
        FrameTools tools(&parent, settings, sessions);
        tools.showParser();
        auto *dialog = parent.findChild<QDialog *>("FrameParseDialog");
        auto *tabs = dialog->findChild<QTabWidget *>("FrameTabs");
        QCOMPARE(tabs->count(), 2);
        auto *table = qobject_cast<QTableWidget *>(tabs->widget(1));
        QVERIFY(table);
        QVERIFY(sessions.openVirtual(false));
        const QByteArray first = QByteArray::fromHex("aa550610412c");
        const QByteArray second = QByteArray::fromHex("aa5506204222");
        sessions.inject(first.left(3));
        QTRY_COMPARE(sessions.current().frames.size(), 1);
        QCOMPARE(table->rowCount(), 0);
        QCOMPARE(sessions.add(), 1);
        QVERIFY(sessions.openVirtual(false));
        sessions.inject(first.mid(3) + second);
        QTRY_COMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 2)->text(), QString("0x20"));
        QVERIFY(sessions.select(0));
        sessions.inject(first.mid(3) + first);
        QTRY_COMPARE(table->rowCount(), 3);
        QCOMPARE(table->item(1, 3)->text(), QString("A,"));
        QCOMPARE(table->item(1, 4)->text(), QString());
        QCOMPARE(sessions.current().frames.first().data, first.left(3));
        auto *diag = dialog->findChild<QLabel *>("FrameDiag");
        QTRY_VERIFY(diag->text().contains("越界 2"));
        sessions.inject(first.left(4));
        QTRY_COMPARE(sessions.current().frames.size(), 3);
        QVERIFY(sessions.closeVirtual());
        QVERIFY(sessions.openVirtual(false));
        sessions.inject(first.mid(4) + second);
        QTRY_COMPARE(table->rowCount(), 4);
        tabs->setCurrentIndex(1);
        const auto path = temp.filePath("frames.csv");
        QTimer picker;
        connect(&picker, &QTimer::timeout, dialog, [dialog, path, &picker] {
            if (auto *save = dialog->findChild<QFileDialog *>(); save && save->isVisible()) {
                save->selectFile(path);
                static_cast<QDialog *>(save)->accept();
                if (!save->isVisible())
                    picker.stop();
            }
        });
        picker.start(100);
        QTimer::singleShot(4000, dialog, [dialog] {
            if (auto *save = dialog->findChild<QFileDialog *>())
                save->reject();
        });
        action(dialog, "plot_export")->click();
        QFile csv(path);
        QVERIFY(csv.open(QIODevice::ReadOnly));
        const auto contents = csv.readAll();
        QVERIFY(contents.startsWith(QByteArray::fromHex("efbbbf")));
        QVERIFY(contents.contains(",\"A,\","));
        QCOMPARE(contents.count("\r\n"), 5);
        tools.closeWindows();
        QVERIFY(!dialog->isVisible());
        sessions.inject(first);
        QTRY_COMPARE(sessions.current().frames.last().data, first);
        tools.showParser();
        QTRY_VERIFY(diag->text().contains("越界 2"));
        QCOMPARE(table->rowCount(), 4);
        tools.closeWindows();
        parent.close();
        QCOMPARE(settings.value("frame_rules").toString(), QString("AA 55 | cmd=3:u8x, text=4:str2, tail=6:u8"));
    }

    /**
     * templateChoices() - 过滤异常记录，取消套用、删除和同名覆盖后重载模板
     */
    void templateChoices()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("builder.ini"), QSettings::IniFormat);
        const QString items = R"([null,{},{"id":"a","name":"First","fields":[["num","u8","42"]]},)"
                              R"({"id":"a","name":"Alias","fields":[["num","u8","1"]]},)"
                              R"({"id":"b","name":"Other","fields":[["num","u8","9"]]}])";
        ini.setValue("frame_templates", items);
        ini.setValue("frame_template_active", "a");
        ini.setValue("frame_builder_fields", R"([["num","u8","23"]])");
        SessionStore sessions;
        QWidget parent;
        parent.setAttribute(Qt::WA_DontShowOnScreen);
        FrameTools tools(&parent, ini, sessions);
        tools.showBuilder();
        auto *dlg = parent.findChild<QDialog *>("FrameBuilderDialog");
        QVERIFY(dlg);
        QComboBox *saved = nullptr;
        for (auto *box : dlg->findChildren<QComboBox *>())
            if (box->findData("b") > 0)
                saved = box;
        QVERIFY(saved);
        QCOMPARE(saved->count(), 3);
        auto *output = dlg->findChild<QLineEdit *>("FbOut");
        const auto choose = [&](QString key, bool accept) {
            QObject callbacks;
            bool asked = false;
            QTimer watcher;
            connect(&watcher, &QTimer::timeout, &callbacks, [&] {
                auto *modal = QApplication::activeModalWidget();
                if (auto *input = qobject_cast<QInputDialog *>(modal)) {
                    input->setTextValue(" Other ");
                    input->accept();
                } else if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                    asked = true;
                    if (accept)
                        box->button(QMessageBox::Yes)->click();
                    else
                        box->button(QMessageBox::No)->click();
                }
            });
            watcher.start(15);
            if (key.isEmpty()) {
                saved->setCurrentIndex(2);
                saved->activated(2);
            } else {
                auto *button = action(dlg, key);
                QVERIFY(button);
                button->click();
            }
            QVERIFY(asked);
        };
        for (const auto *key : {"", "fb_saved_delete", "fb_saved_save"}) {
            choose(key, false);
            QCOMPARE(ini.value("frame_templates").toString(), items);
            QCOMPARE(saved->currentData().toString(), QString("a"));
            QCOMPARE(output->text(), QString("17"));
        }
        choose("", true);
        tools.reload();
        QCOMPARE(saved->currentData().toString(), QString("b"));
        QCOMPARE(output->text(), QString("09"));
        choose("fb_saved_delete", true);
        tools.reload();
        QCOMPARE(saved->currentIndex(), 0);
        QCOMPARE(saved->count(), 2);
        QVERIFY(!action(dlg, "fb_saved_delete")->isEnabled());
        QCOMPARE(output->text(), QString("09"));
        QCOMPARE(sessions.current().txPackets, quint64(0));
    }

    /**
     * templates() - 加载模板并保留未知字段，禁止退化为普通整型发送
     */
    void templates()
    {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("builder.ini"), QSettings::IniFormat);
        settings.setValue("frame_templates", R"([{"id":"at1","name":"AT1","fields":[["ascii","ascii","AT1"]]}])");
        settings.setValue("frame_template_active", "at1");
        settings.setValue("frame_builder_fields", R"([["opaque","u8","23","value"]])");
        SessionStore sessions;
        QWidget parent;
        parent.setAttribute(Qt::WA_DontShowOnScreen);
        FrameTools tools(&parent, settings, sessions);
        tools.showBuilder();
        auto *dialog = parent.findChild<QDialog *>("FrameBuilderDialog");
        QVERIFY(dialog);
        QVERIFY(!action(dialog, "fb_send")->isEnabled());
        QVERIFY(action(dialog, "fb_saved_delete")->isEnabled());
        auto *type = dialog->findChild<QFrame *>("MsRow")->findChild<QComboBox *>();
        QVERIFY(type->currentText().contains("opaque"));
        type->setCurrentIndex(0);
        QCOMPARE(dialog->findChild<QLineEdit *>("FbOut")->text(), QString("17"));
        settings.setValue("frame_builder_fields", R"([["ascii","ascii","AT"],["hex","hex","0D 0A"]])");
        tools.reload();
        QCOMPARE(dialog->findChild<QLineEdit *>("FbOut")->text(), QString("41 54 0D 0A"));
        setUiLanguage("en");
        tools.refresh();
        QCOMPARE(dialog->windowTitle(), trKey("fb_title"));
        setUiLanguage("zh");
        tools.refresh();
        parent.close();
    }

    /**
     * windows() - 从构造器发送到 Virtual 回环，核对逐字段解析和两份默认窗口截图
     */
    void windows()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("frames.ini"), QSettings::IniFormat);
        SessionStore sessions;
        QWidget parent;
        parent.setAttribute(Qt::WA_DontShowOnScreen);
        parent.setStyleSheet(uiColor("style"));
        FrameTools tools(&parent, settings, sessions);
        QVERIFY(sessions.openVirtual(true));
        tools.showBuilder();
        tools.showParser();
        auto *builder = parent.findChild<QDialog *>("FrameBuilderDialog");
        auto *parser = parent.findChild<QDialog *>("FrameParseDialog");
        QVERIFY(builder && parser);
        const auto root = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        if (!root.isEmpty()) {
            QVERIFY(QDir().mkpath(root));
            QTest::qWait(240);
            QVERIFY(captureUiState(builder, QDir(root).filePath("frame-builder.png")));
            QVERIFY(captureUiState(parser, QDir(root).filePath("frame-parser.png")));
        }
        const auto expected = QByteArray::fromHex("010300000001840a");
        const auto preview = QString::fromLatin1(expected.toHex(' ').toUpper());
        QCOMPARE(builder->findChild<QLineEdit *>("FbOut")->text(), preview);
        parser->findChild<QLineEdit *>("RuleHeader")->setText("01");
        parser->findChild<QLineEdit *>("RuleFields")->setText("fc=1:u8x, n=4:u16be");
        action(parser, "frame_apply")->click();
        parser->findChild<QCheckBox *>("FrameHlChk")->setChecked(true);
        QSignalSpy filled(&tools, &FrameTools::fillRequested);
        action(builder, "fb_fill")->click();
        QCOMPARE(filled.count(), 1);
        QCOMPARE(filled.first().first().toByteArray(), expected);
        sessions.current().display["append_nl"] = true;
        sessions.current().display["checksum"] = 5;
        action(builder, "fb_send")->click();
        QTRY_COMPARE(sessions.current().frames.size(), 2);
        QCOMPARE(sessions.current().frames.last().data, expected);
        const auto tables = parser->findChildren<QTableWidget *>("FrameTable");
        QCOMPARE(tables.size(), 2);
        for (auto *table : tables) {
            QCOMPARE(table->rowCount(), 1);
            QCOMPARE(table->item(0, table->columnCount() - 1)->text(), preview);
            if (table->horizontalHeaderItem(2)->text() == "fc")
                QCOMPARE(table->item(0, 2)->text(), QString("0x3"));
        }
        QTextDocument doc(preview);
        QTextCursor cursor(&doc);
        tools.highlight(cursor, 0, expected);
        cursor.setPosition(4);
        QVERIFY(cursor.charFormat().toolTip().contains("fc=0x3"));
        parser->findChild<QCheckBox *>("FrameHlChk")->setChecked(false);
        QVERIFY(cursor.charFormat().toolTip().isEmpty());
        builder->findChild<QLineEdit *>("FieldValue")->setText("256");
        QVERIFY(!action(builder, "fb_send")->isEnabled());
        QVERIFY(!action(builder, "fb_fill")->isEnabled());
        action(parser, "plot_pause")->click();
        sessions.inject(expected);
        QTRY_COMPARE(sessions.current().frames.size(), 3);
        QCOMPARE(tables.first()->rowCount(), 1);
        action(parser, "plot_clear")->click();
        QCOMPARE(tables.first()->rowCount(), 0);
        tools.closeWindows();
        parent.close();
        QVERIFY(!parser->isVisible() && !builder->isVisible());
    }
};

QTEST_MAIN(FrameToolsTest)
#include "frame_tools_test.moc"
