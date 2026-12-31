/*
 * terminal_mode_test.cpp - 验证逐键输入、回显去重与 VT 控制序列。
 *
 * 只使用进程内 Virtual 和手工喂入的字节，不扫描或打开物理端口。
 */
#include "ui/terminal_mode.h"
#include "ui/resources.h"
#include "ui/sidebar.h"
#include "session/session_store.h"
#include <QHBoxLayout>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QtTest>

namespace {
/**
 * struct Fixture - 隔离每个用例的终端运行环境
 * @dir: 独立的临时目录
 * @settings: 只在本例内使用的配置
 * @sessions: 使用虚拟端点的会话管理器
 * @host: 隐藏容器，拥有输入控件
 * @side: 真实侧栏
 * @input: 断线和普通发送使用的草稿
 * @output: 接收显示
 * @row: 发送编辑器所在布局
 * @mode: 终端控制器
 * @editor: 在线终端行
 * @toggle: 模式开关
 * @echo: 本地预览开关
 * @ending: 行结束符选项
 */
struct Fixture {
    QTemporaryDir dir;
    QSettings settings{dir.filePath("profile.ini"), QSettings::IniFormat};
    SessionStore sessions;
    QWidget host;
    SideBar side;
    QTextEdit input{&host}, output;
    QHBoxLayout row{&host};
    TerminalMode mode{sessions, settings, &side, &input, &output, &row, &host};
    QTextEdit *editor = host.findChildren<QTextEdit *>("SendBox").first();
    QAbstractButton *toggle = side.findChild<QAbstractButton *>("sw_terminal");
    QAbstractButton *echo = side.findChild<QAbstractButton *>("sw_term_echo");
    QComboBox *ending = side.findChild<QComboBox *>("cb_term_enter");

    /**
     * Fixture() - 同步虚拟连接生命周期并打开逐键终端
     */
    Fixture()
    {
        row.insertWidget(0, &input);
        QObject::connect(&sessions, &SessionStore::changed, &mode, &TerminalMode::sync);
        QObject::connect(&sessions, &SessionStore::traffic, &mode, [this](int i, bool tx) {
            if (tx && mode.editing())
                return;
            const auto &s = sessions.at(i);
            QTextCursor cursor(output.document());
            mode.render(cursor, s.frames.last(), s.id, s.display);
        });
        mode.sync();
        sessions.openVirtual(false);
        toggle->click();
    }

    /**
     * tx() - 收集模拟设备实际收到的全部按键
     *
     * Return: 当前标签按发送先后拼接的字节。
     */
    QByteArray tx() const
    {
        QByteArray data;
        for (const auto &frame : sessions.at(sessions.currentIndex()).frames)
            if (frame.tx)
                data.append(frame.data);
        return data;
    }

    /**
     * rx() - 同步喂入一个来源的接收片段
     * @data: 原始线路字节
     * @source: 模拟多客户端时的对端标识
     */
    void rx(const QByteArray &data, const QString &source = {})
    {
        QTextCursor cursor(output.document());
        const auto &s = sessions.current();
        QVERIFY(mode.render(cursor, {false, data, {}, source}, s.id, s.display));
    }
};
}

class TerminalModeTest final : public QObject
{
    Q_OBJECT

private slots:
    /**
     * initTestCase() - 预先关闭设备发现，采用主程序字体
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
    }

    /**
     * plainEscapes() - 验证普通接收模式跨包字符集切换和超长控制串的恢复
     */
    void plainEscapes()
    {
        QString pending;
        QTextCharFormat style;
        QList<QPair<int, QTextCharFormat>> changes;
        const auto feed = [&](QString text) {
            TerminalMode::plainAnsi(text, pending, style, changes);
            return text;
        };
        QCOMPARE(feed("A\x1b("), QString("A"));
        QCOMPARE(feed("BC"), QString("C"));
        QVERIFY(feed("\x1b[" + QString(5000, '1')).isEmpty());
        QVERIFY(pending.size() < 10);
        QCOMPARE(feed("31mD"), QString("D"));
        QVERIFY(changes.isEmpty());
        QVERIFY(feed("\x1b]" + QString(5000, 'x') + "\x1b").isEmpty());
        QCOMPARE(feed("\\OK"), QString("OK"));
        QVERIFY(pending.isEmpty());
    }

    /**
     * lineAndDraft() - 在线逐键、选区、输入法、终端提交和独立草稿
     */
    void lineAndDraft()
    {
        Fixture f;
        QVERIFY(f.mode.active());
        QVERIFY(!f.editor->isHidden());
        QVERIFY(f.input.isHidden());
        f.echo->setChecked(true);
        f.ending->setCurrentIndex(2);
        QTest::keyClicks(f.editor, "helx");
        QTest::keyClick(f.editor, Qt::Key_Backspace);
        QTest::keyClicks(f.editor, "p");
        QCOMPARE(f.output.toPlainText(), QString("help"));
        for (const auto &frame : f.sessions.current().frames)
            QVERIFY(!frame.tx || frame.recordMacro);
        QCOMPARE(f.tx(), QByteArray("helx\x7f" "p"));
        QInputMethodEvent preedit("ceshi", {});
        QApplication::sendEvent(f.editor, &preedit);
        QCOMPARE(f.tx(), QByteArray("helx\x7f" "p"));
        QInputMethodEvent commit;
        commit.setCommitString("测试");
        QApplication::sendEvent(f.editor, &commit);
        QCOMPARE(f.tx(), QByteArray("helx\x7f" "p测试"));
        f.input.setPlainText("preset");
        QVERIFY(f.mode.shouldSubmit());
        f.mode.submit();
        QCOMPARE(f.output.toPlainText(), QString("help测试\n"));
        QCOMPARE(f.tx(), QByteArray("helx\x7f" "p测试\r\n"));
        QCOMPARE(f.input.toPlainText(), QString("preset"));
        QVERIFY(!f.mode.shouldSubmit());
        f.sessions.closeVirtual();
        QVERIFY(f.editor->isHidden());
        QVERIFY(!f.input.isHidden());
        f.input.insertPlainText("offline");
        QCOMPARE(f.tx(), QByteArray("helx\x7f" "p测试\r\n"));
    }

    /**
     * incrementalEdits() - 移动、替换、撤销和多行输入逐笔校验已发字节
     */
    void incrementalEdits()
    {
        Fixture f;
        QTest::keyClicks(f.editor, "ac");
        QTest::keyClick(f.editor, Qt::Key_Left);
        QTest::keyClicks(f.editor, "b");
        QTest::keyClick(f.editor, Qt::Key_Delete);
        QCOMPARE(f.tx(), QByteArray("ac\x1b[Db\x1b[3~"));
        QCOMPARE(f.editor->toPlainText(), QString("ab"));
        f.editor->undo();
        QCOMPARE(f.editor->toPlainText(), QString("abc"));
        f.editor->redo();
        QCOMPARE(f.editor->toPlainText(), QString("ab"));
        f.editor->selectAll();
        f.editor->insertPlainText("first\nsecond");
        QCOMPARE(f.editor->toPlainText(), QString("second"));
        QVERIFY(f.tx().endsWith("first\rsecond"));
        f.editor->undo();
        QCOMPARE(f.editor->toPlainText(), QString());
        f.editor->redo();
        QCOMPARE(f.editor->toPlainText(), QString("second"));
        QTest::keyClick(f.editor, Qt::Key_Return);
        QVERIFY(f.tx().endsWith("second\r"));
        QCOMPARE(f.output.toPlainText(), QString("first\nsecond\n"));
    }

    /**
     * switching() - 标签独立保存当前行，进入终端会停止定时任务并取消冻结
     */
    void switching()
    {
        Fixture f;
        QTest::keyClicks(f.editor, "ac");
        QTest::keyClick(f.editor, Qt::Key_Left);
        f.sessions.add();
        QVERIFY(!f.mode.active());
        QVERIFY(f.editor->isHidden());
        f.side.sw_freeze_view->setChecked(true);
        QSignalSpy entering(&f.mode, &TerminalMode::entering);
        f.toggle->click();
        QCOMPARE(entering.size(), 1);
        QVERIFY(!f.side.sw_freeze_view->isChecked());
        QVERIFY(!f.side.sw_freeze_view->isEnabled());
        QVERIFY(!f.side.sw_tx_hex->isEnabled());
        QVERIFY(f.side.sec_send_term->isChecked());
        QVERIFY(f.side.cb_encoding->isEnabled());
        f.toggle->click();
        QVERIFY(f.side.sw_tx_hex->isEnabled());
        f.sessions.select(0);
        QVERIFY(f.mode.active());
        QTest::keyClicks(f.editor, "b");
        QCOMPARE(f.editor->toPlainText(), QString("abc"));
        QCOMPARE(f.tx(), QByteArray("ac\x1b[Db"));
    }

    /**
     * foldedEcho() - 本地预览不写日志，精确匹配带结束符的跨包设备回显
     */
    void foldedEcho()
    {
        Fixture f;
        QSignalSpy logs(&f.mode, &TerminalMode::logged);
        f.echo->setChecked(true);
        QTest::keyClicks(f.editor, "help");
        QVERIFY(logs.isEmpty());
        f.rx("he");
        QCOMPARE(f.output.toPlainText(), QString("help"));
        for (const auto &frame : f.sessions.current().frames)
            QVERIFY(!frame.tx || frame.recordMacro);
        f.mode.submit();
        for (const auto *part : {"l", "p", "\r", "\n", "helpful\r\n"})
            f.rx(part);
        QCOMPARE(f.output.toPlainText(), QString("help\nhelpful\n"));
        QString text;
        for (const auto &row : logs)
            text += row[1].toString();
        QCOMPARE(text, f.output.toPlainText());
        QTest::keyClicks(f.editor, "ping");
        f.mode.submit();
        f.rx("pi");
        f.sessions.closeVirtual();
        QCOMPARE(f.output.toPlainText(), QString("help\nhelpful\nping\npi"));
    }

    /**
     * controls() - 校验中断、选区不发、方向键、Tab 和 Esc
     */
    void controls()
    {
        Fixture f;
        QTest::keyClicks(f.editor, "abc");
        f.editor->selectAll();
        QCOMPARE(f.tx(), QByteArray("abc"));
        QTest::keyClick(f.editor, Qt::Key_End);
        QTest::keySequence(f.editor, QKeySequence(QKeySequence::Copy));
        QCOMPARE(f.editor->toPlainText(), QString());
        QTest::keyClick(f.editor, Qt::Key_Up);
        QTest::keyClick(f.editor, Qt::Key_Down);
        QTest::keyClick(f.editor, Qt::Key_Tab);
        QTest::keyClick(f.editor, Qt::Key_Escape);
        QCOMPARE(f.tx(), QByteArray("abc\x03\x1b[A\x1b[B\t\x1b"));
    }

    /**
     * largeBurst() - 验证多行批量提交、文档头部裁剪后以及跨包换行时的光标
     */
    void largeBurst()
    {
        Fixture f;
        f.output.document()->setMaximumBlockCount(100);
        QSignalSpy logs(&f.mode, &TerminalMode::logged);
        const auto line = QByteArray(62, 'A') + "\r\n";
        f.rx(line.repeated(4096) + "012345\r");
        f.rx("OK\x1b[K\r");
        f.rx("\nend");
        QCOMPARE(logs.first()[1].toString(), (QString(62, 'A') + '\n').repeated(4096) + "012345");
        QCOMPARE(f.output.document()->blockCount(), 100);
        QVERIFY(f.output.toPlainText().endsWith("\nOK\nend"));
    }

    /**
     * vtStreams() - 跨包光标控制、覆盖、着色和独立 TCP 客户端
     */
    void vtStreams()
    {
        Fixture f;
        f.sessions.current().display["ansi_on"] = true;
        f.rx("progress 10%\rOK\x1b[");
        f.rx("K\r\nhello\b!");
        QCOMPARE(f.output.toPlainText(), QString("OK\nhell!"));
        f.rx("\x1b[2Jabc\x1b[2DX\x1b[CZ");
        QCOMPARE(f.output.toPlainText(), QString("aXcZ"));
        f.rx("\x1b]title");
        f.rx(QByteArray(160, 'x') + "\x1b");
        f.rx("\\O\x1b(BK");
        QCOMPARE(f.output.toPlainText(), QString("aXcZOK"));
        f.sessions.current().protocol = "TCP Server";
        f.rx("\x1b[31", "A");
        f.rx("visible", "B");
        f.rx("m色", "A");
        QCOMPARE(f.output.toPlainText(), QString("aXcZOKvisible色"));
        QTextCursor cursor(f.output.document());
        cursor.movePosition(QTextCursor::End);
        QCOMPARE(cursor.charFormat().foreground().color(),
                 QColor(uiColor("mode") == "dark" ? "#F14C4C" : "#C41A16"));
        f.rx("\x1b[38;2;1;2;3;4mU", "B");
        cursor.movePosition(QTextCursor::End);
        QCOMPARE(cursor.charFormat().foreground().color(), QColor(1, 2, 3));
        QVERIFY(cursor.charFormat().fontUnderline());
        f.rx("\x1b[0m\x1b[2J", "B");
        QCOMPARE(f.output.toPlainText(), QString());
    }
};

QTEST_MAIN(TerminalModeTest)
#include "terminal_mode_test.moc"
