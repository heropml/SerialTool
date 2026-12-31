/*
 * receive_tools_test.cpp - 验证接收区的分组、滚动、查找与选区操作。
 *
 * 所有输入均为内存中的文本片段，不打开设备，不修改系统剪贴板。
 */
#include "session/session_store.h"
#include "ui/controls.h"
#include "ui/receive_tools.h"
#include "ui/sidebar.h"
#include <QHBoxLayout>
#include <QListWidget>
#include <QMainWindow>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QtTest>

namespace {
/**
 * class Receiver - 用临时配置和内存文档模拟接收卡片
 * @dir: 单例临时目录
 * @settings: 本例独享的配置
 * @sessions: 不创建通信连接的会话
 * @side: 提供显示和编码选项
 * @host: 隐藏的测试窗口
 * @output: 接收正文
 * @groups: 标题栏的生效组
 * @filter: 仅显示命中行开关
 * @edit: 关键字编辑按钮
 * @tools: 被测控制器，窗口持有
 */
class Receiver {
public:
    QTemporaryDir dir;
    QSettings settings{dir.filePath("settings.ini"), QSettings::IniFormat};
    SessionStore sessions;
    SideBar side;
    QMainWindow host;
    QTextEdit *output = new QTextEdit;
    QComboBox *groups = new QComboBox;
    QPushButton *filter = command("filter_highlight");
    QPushButton *edit = command("kw_highlight");
    ReceiveTools *tools;

    /**
     * Receiver() - 组装隐藏测试窗口并关联首个文档
     */
    Receiver()
    {
        host.setAttribute(Qt::WA_DontShowOnScreen);
        auto *page = new QWidget;
        auto *layout = new QVBoxLayout(page);
        auto *row = new QHBoxLayout;
        groups->setObjectName("KeywordGroup");
        row->addWidget(groups);
        row->addWidget(edit);
        row->addWidget(filter);
        layout->addLayout(row);
        layout->addWidget(output);
        host.setCentralWidget(page);
        host.resize(920, 400);
        output->setReadOnly(true);
        tools = new ReceiveTools(sessions, settings, &side, output, row, &host);
        tools->sync();
        host.show();
    }

    /**
     * key() - 在无系统焦点的测试窗口直接派发已注册的快捷键
     * @sequence: 预期快捷键
     */
    void key(QKeySequence sequence)
    {
        for (auto *action : host.findChildren<QShortcut *>()) {
            if (action->key() == sequence) {
                emit action->activated();
                return;
            }
        }
        QFAIL("Missing shortcut");
    }
};
}

class ReceiveToolsTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 关闭真实设备枚举，使用固定的样式
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qApp->setStyle("Fusion");
        setUiLanguage("zh");
    }

    /**
     * groups() - 规则按方向匹配且排除时间戳，切换编辑组不影响生效组
     */
    void groups()
    {
        Receiver r;
        r.settings.setValue("keyword_groups", QString::fromUtf8(R"([
            {"name":"RX","rules":[{"scope":"rx","pattern":"ALERT","mode":"fg"}]},
            {"name":"TX","rules":[{"scope":"tx","pattern":"t.*t","match":"regex"}]}
        ])"));
        r.settings.setValue("keyword_active", "RX");
        auto *doc = r.output->document();
        QTextCursor cursor(doc);
        auto put = [&](const QString &role, const QString &data) {
            QTextCharFormat format;
            format.setProperty(QTextFormat::UserProperty, role);
            cursor.insertText(data, format);
        };
        put("ts", "ALERT ");
        put("fg", "ok\nALERT\n");
        put("tx", "ALERT Test");
        r.settings.setValue("filter_highlight", true);
        r.tools->reload();
        QCOMPARE(r.groups->currentText(), "RX");
        QVERIFY(r.filter->isChecked());
        QCOMPARE(r.output->extraSelections().size(), 1);
        QVERIFY(!doc->begin().isVisible());
        QVERIFY(doc->begin().next().isVisible());
        QVERIFY(!doc->lastBlock().isVisible());
        r.sessions.current().display["terminal_on"] = true;
        r.tools->sync();
        QVERIFY(doc->begin().isVisible() && doc->lastBlock().isVisible());
        QVERIFY(r.output->extraSelections().isEmpty());
        QVERIFY(!r.filter->isEnabled());
        r.sessions.current().display["terminal_on"] = false;
        r.tools->sync();
        QVERIFY(r.filter->isChecked() && r.filter->isEnabled());
        QVERIFY(!doc->begin().isVisible());
        r.groups->setCurrentIndex(2);
        QCOMPARE(r.settings.value("keyword_active").toString(), "TX");
        QVERIFY(doc->lastBlock().isVisible());
        QVERIFY(!doc->begin().next().isVisible());
        r.edit->click();
        auto *list = r.host.findChild<QListWidget *>("KwGroupList");
        QVERIFY(list);
        list->setCurrentRow(0);
        QCOMPARE(r.groups->currentText(), "TX");
        r.groups->setCurrentIndex(0);
        QVERIFY(doc->begin().isVisible());
        QVERIFY(doc->begin().next().isVisible());
    }

    /**
     * search() - 验证代理对、分页和回绕、文档截断、正则与转储列过滤
     */
    void search()
    {
        Receiver r;
        auto *bar = r.host.findChild<QWidget *>("SearchBar");
        auto *text = bar->findChild<QLineEdit *>("SearchText");
        auto *mode = bar->findChild<QComboBox *>("SearchMode");
        auto *count = bar->findChild<QLabel *>("SearchCount");
        r.output->setPlainText(QString::fromUtf8("😀") + QString(2001, 'a'));
        r.key(QKeySequence::Find);
        QVERIFY(!bar->isHidden());
        text->setText("A");
        QTRY_COMPARE(count->text(), "1/2000+");
        QCOMPARE(r.output->textCursor().selectionStart(), 2);
        bar->findChild<QPushButton *>("search_prev")->click();
        QCOMPARE(count->text(), "2001/2001");
        bar->findChild<QPushButton *>("search_next")->click();
        QCOMPARE(count->text(), "1/2000+");
        r.output->setPlainText("A1 B2");
        r.tools->appended(r.output->document(), 0);
        QTRY_COMPARE(count->text(), "1/1");
        text->setText("[a-z]\\d");
        mode->setCurrentIndex(1);
        QCOMPARE(count->text(), "1/2");
        r.side.cb_view_mode->setCurrentIndex(2);
        r.output->setPlainText("00000000  41 00 42 |00|");
        text->setText("00");
        mode->setCurrentIndex(2);
        QCOMPARE(count->text(), "1/1");
        QCOMPARE(r.output->textCursor().selectionStart(), 13);
        auto cursor = r.output->textCursor();
        cursor.setPosition(10);
        r.output->setTextCursor(cursor);
        r.output->append("00000001  00 |.|");
        r.tools->appended(r.output->document(), 0);
        QTRY_COMPARE(count->text(), "1/2");
        QCOMPARE(r.output->textCursor().position(), 10);
        QTest::keyClick(text, Qt::Key_Escape);
        QVERIFY(bar->isHidden());
    }

    /**
     * selection() - 核对半字节、装饰、中文换算和两个上限
     */
    void selection()
    {
        Receiver r;
        QTextCursor cursor(r.output->document());
        QTextCharFormat stamp, hex;
        stamp.setProperty(QTextFormat::UserProperty, "ts");
        hex.setProperty(QTextFormat::UserProperty, "fg");
        hex.setProperty(QTextFormat::UserProperty + 1, true);
        cursor.insertText("[12:00] ← ", stamp);
        cursor.insertText("41 42 43", hex);
        cursor.setPosition(0);
        cursor.setPosition(r.output->document()->characterCount() - 2, QTextCursor::KeepAnchor);
        r.output->setTextCursor(cursor);
        QString error;
        QCOMPARE(r.tools->convertedSelection(false, error), "AB");
        QVERIFY(error.isEmpty());
        auto *label = r.host.findChild<QLabel *>("SelectionChecksum");
        QTRY_VERIFY(label->text().contains("XOR 03"));
        QVERIFY(label->toolTip().contains("03"));
        r.output->clear();
        cursor = QTextCursor(r.output->document());
        QTextCharFormat decorations;
        decorations.setProperty(QTextFormat::UserProperty, "fg");
        cursor.insertText("00000000  ", decorations);
        cursor.insertText("41 42", hex);
        cursor.insertText(" |AB|", decorations);
        r.output->selectAll();
        QCOMPARE(r.tools->convertedSelection(true, error), "41 42");
        r.output->clear();
        cursor = QTextCursor(r.output->document());
        cursor.insertText(QString("41 ").repeated(16385), hex);
        r.output->selectAll();
        QTRY_COMPARE(label->text(), trKey("sel_chk_too_big").replace("{n}", "16"));
        r.output->setDocument(new QTextDocument(&r.host));
        r.tools->sync();
        r.output->setPlainText("中文");
        r.output->selectAll();
        QCOMPARE(r.tools->convertedSelection(true, error), "E4 B8 AD E6 96 87");
        r.output->setPlainText(QString("xxxxxxxx\n").repeated(7300));
        r.output->selectAll();
        QVERIFY(r.tools->convertedSelection(true, error).isEmpty());
        QCOMPARE(error, trKey("sel_chk_too_big").replace("{n}", "64"));
    }

    /**
     * navigation() - 书签在文档之间隔离，回到底部按钮跟随滚动
     */
    void navigation()
    {
        Receiver r;
        auto *first = new QTextDocument(&r.host);
        auto *second = new QTextDocument(&r.host);
        first->setPlainText(QString("line\n").repeated(90));
        r.output->setDocument(first);
        r.tools->sync();
        auto cursor = r.output->textCursor();
        cursor.setPosition(5);
        r.output->setTextCursor(cursor);
        r.key(QKeySequence("Ctrl+F2"));
        r.output->setDocument(second);
        r.tools->sync();
        QSignalSpy notice(r.tools, &ReceiveTools::notice);
        r.key(QKeySequence("F2"));
        QCOMPARE(notice.count(), 1);
        r.output->setDocument(first);
        r.tools->sync();
        r.key(QKeySequence("Shift+F2"));
        QCOMPARE(r.output->textCursor().blockNumber(), 1);
        auto *scroll = r.output->verticalScrollBar();
        auto *bottom = r.host.findChild<QPushButton *>("ToBottomBtn");
        QTRY_VERIFY(scroll->maximum() > 0);
        scroll->setValue(0);
        QTRY_VERIFY(!bottom->isHidden());
        bottom->click();
        QCOMPARE(scroll->value(), scroll->maximum());
        QVERIFY(bottom->isHidden());
    }
};

QTEST_MAIN(ReceiveToolsTest)
#include "receive_tools_test.moc"
