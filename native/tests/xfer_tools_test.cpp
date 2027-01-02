/*
 * xfer_tools_test.cpp - 文件收发的双向协议、损坏重试和窗口验收。
 *
 * 仅使用内存对接、Virtual 和模拟串口 loop://；每个目标均为临时文件。
 */
#include "ui_state.h"
#include "transfer/xfer.h"
#include "ui/xfer_tools.h"
#include "ui/resources.h"
#include "session/session_store.h"
#include <QComboBox>
#include <QDialog>
#include <QProgressBar>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QtTest>

namespace {
/**
 * store() - 写入临时测试文件
 * @path: 完整路径
 * @bytes: 自持有的测试数据
 */
void store(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    QVERIFY(file.open(QFile::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}

/**
 * contents() - 读取接收文件
 * @path: 测试目录中的目标
 *
 * Return: 原始数据，无法打开时为空。
 */
QByteArray contents(const QString &path)
{
    QFile file(path);
    return file.open(QFile::ReadOnly) ? file.readAll() : QByteArray();
}

class Fixture final : public QWidget {
public:
    QTemporaryDir dir;
    QSettings settings{dir.filePath("settings.ini"), QSettings::IniFormat};
    SessionStore sessions;
    XferTools tools{this, settings, sessions};

    /**
     * Fixture() - 在无屏环境中创建真实窗口
     */
    Fixture()
    {
        qApp->installEventFilter(this);
        tools.showDialog();
    }

    /**
     * eventFilter() - 测试时禁止展示窗口
     * @object: 事件的接收者
     * @event: 即将投递的事件
     *
     * Return: 始终允许后续分派。
     */
    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (event->type() == QEvent::Polish)
            if (auto *dlg = qobject_cast<QDialog *>(object))
                dlg->setAttribute(Qt::WA_DontShowOnScreen);
        return false;
    }

    /**
     * click() - 根据翻译键点击真实按钮
     * @key: 目标按钮的文案标识
     */
    void click(const QString &key)
    {
        for (auto *w : findChildren<QPushButton *>())
            if (w->property("ui_key").toString() == key) {
                QVERIFY(w->isEnabled());
                w->click();
                return;
            }
        QFAIL("missing button");
    }

    /**
     * select() - 绕过原生文件选择器提供测试路径
     * @path: 当前测试目录下的文件
     */
    void select(const QString &path)
    {
        QVERIFY(QMetaObject::invokeMethod(&tools, "selectFile", Qt::DirectConnection, Q_ARG(QString, path)));
    }
};
}

class XferToolsTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 固定界面风格并禁用设备扫描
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
     * cancelHuge() - 大文件默认取消，不发送数据、不占用连接
     */
    void cancelHuge()
    {
        Fixture f;
        QVERIFY(f.sessions.openVirtual(false));
        QFile file(f.dir.filePath("large.bin"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.resize(100 * 1024 * 1024 + 1));
        file.close();
        f.select(file.fileName());
        bool asked = false;
        QTimer::singleShot(0, &f, [&] {
            if (auto *box = f.findChild<QMessageBox *>()) {
                asked = box->text() == trKey("xfer_huge").replace("{n}", "101")
                        && box->defaultButton() == box->button(QMessageBox::No);
                box->reject();
            }
        });
        f.click("xfer_start");
        QVERIFY(asked);
        QVERIFY(!f.tools.running());
        QVERIFY(f.sessions.task(f.sessions.current().id).isEmpty());
        QCOMPARE(f.sessions.current().txBytes, 0u);
    }

    /**
     * dialog() - 核对默认界面、原始模式方向禁用和多标签取消
     */
    void dialog()
    {
        Fixture f;
        auto *dialog = f.findChild<QDialog *>("XferDialog");
        QVERIFY(dialog);
        QCOMPARE(dialog->size(), QSize(560, 480));
#ifdef Q_OS_MACOS
        auto *log = dialog->findChild<QTextEdit *>("XferLog");
        QVERIFY(log);
        QCOMPARE(log->font().families(), monoFont(10).families());
#endif
        auto *mode = f.findChild<QComboBox *>();
        QCOMPARE(mode->currentData().toString(), "xmodem-crc");
        const auto shots = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        if (!shots.isEmpty()) {
            QVERIFY(QDir().mkpath(shots));
            QTest::qWait(160);
            QVERIFY(captureUiState(dialog, QDir(shots).filePath("xfer.png")));
        }
        const auto radios = f.findChildren<QRadioButton *>();
        QCOMPARE(radios.size(), 2);
        radios[1]->click();
        mode->setCurrentIndex(4);
        QVERIFY(radios[0]->isChecked());
        QVERIFY(!radios[1]->isEnabled());
        mode->setCurrentIndex(3);
        QVERIFY(radios[1]->isEnabled());
        auto &s = f.sessions;
        s.openVirtual(false);
        const auto path = f.dir.filePath("收.bin");
        store(path, "original");
        radios[1]->click();
        f.select(path);
        f.click("xfer_start");
        QTRY_COMPARE(s.current().txPackets, 1u);
        QVERIFY(f.tools.running());
        QCOMPARE(s.task(s.current().id), "transfer");
        QVERIFY(!s.claimTask(s.current().id, "script").isEmpty());
        s.inject(QByteArray::fromHex("0100ff"));
        QTest::qWait(20);
        QCOMPARE(s.current().rxPackets, 0u);
        s.add();
        QVERIFY(!f.tools.running());
        s.openVirtual(false);
        f.select(path);
        f.click("xfer_start");
        QVERIFY(f.tools.running());
        f.click("xfer_cancel");
        QVERIFY(!f.tools.running());
        s.select(0);
        QVERIFY(f.tools.running());
        s.closeLink();
        QVERIFY(!f.tools.running());
        QVERIFY(s.task(s.current().id).isEmpty());
        QCOMPARE(contents(path), "original");
        for (const auto &lang : {"en", "zh_tw", "zh"}) {
            setUiLanguage(lang);
            f.tools.refresh();
            QCOMPARE(dialog->windowTitle(), trKey("xfer_title"));
            QCOMPARE(mode->currentText(), trKey("xfer_proto_ymodem"));
            QCOMPARE(radios[1]->text(), trKey("xfer_dir_recv"));
        }
    }

    /**
     * virtualPair() - 两个真实标签同时独占各自的虚拟连接，传输期间切换标签
     */
    void virtualPair()
    {
        Fixture f;
        auto &s = f.sessions;
        s.openVirtual(false);
        const auto file = f.dir.filePath("设备日志.bin");
        const auto output = f.dir.filePath("本地输出.bin");
        const QByteArray data = QByteArray(5 * 1024 + 9, char(0xff)) + QByteArray::fromHex("0A00001A");
        store(file, data);
        auto *mode = f.findChild<QComboBox *>();
        connect(&s, &SessionStore::traffic, this, [&s](int i, bool tx, const QByteArray &block) {
            if (tx)
                s.injectAt(1 - i, block);
        });
        mode->setCurrentIndex(3);
        f.select(file);
        f.click("xfer_start");
        QCOMPARE(s.add(), 1);
        s.openVirtual(false);
        mode->setCurrentIndex(3);
        f.findChildren<QRadioButton *>()[1]->click();
        f.select(output);
        f.click("xfer_start");
        QCOMPARE(s.task(s.at(0).id), "transfer");
        QCOMPARE(s.task(s.at(1).id), "transfer");
        QSignalSpy notices(&f.tools, &XferTools::notice);
        s.select(0);
        QTRY_VERIFY_WITH_TIMEOUT(!f.tools.running(), 5000);
        QVERIFY(s.task(s.at(1).id).isEmpty());
        QCOMPARE(contents(output), data);
        QCOMPARE(notices.size(), 2);
        QVERIFY(!notices.at(0).at(1).toBool());
        QVERIFY(!notices.at(1).at(1).toBool());
        QCOMPARE(s.at(0).rxBytes, 0u);
        QCOMPARE(s.at(1).rxBytes, 0u);
        s.inject("OK");
        QTRY_COMPARE(s.current().rxBytes, 2u);
    }

    /**
     * backgroundResult() - 后台传输取消或重试耗尽时通知主窗且不修改前台任务
     */
    void backgroundResult()
    {
        for (const bool cancel : {true, false}) {
            Fixture f;
            auto &s = f.sessions;
            QVERIFY(s.openVirtual(false));
            const auto path = f.dir.filePath("payload.bin");
            store(path, "data");
            f.select(path);
            f.click("xfer_start");
            QVERIFY(f.tools.running());
            QCOMPARE(s.add(), 1);
            QVERIFY(s.openVirtual(false));
            QSignalSpy notices(&f.tools, &XferTools::notice);
            const auto input = cancel ? QByteArray(1, 0x18) : "C" + QByteArray(10, 0x15);
            QCOMPARE(s.injectAt(0, input), input.size());
            QTRY_VERIFY(s.task(s.at(0).id).isEmpty());
            QCOMPARE(notices.size(), 1);
            QVERIFY(notices.first().at(1).toBool());
            QCOMPARE(notices.first().at(0).toString() == trKey("xfer_cancelled"), cancel);
            QCOMPARE(s.currentIndex(), 1);
            QVERIFY(!f.tools.running());
            QCOMPARE(s.current().txBytes, 0u);
        }
    }

    /**
     * pair_data() - 选择尾块、回绕及空文件场景
     */
    void pair_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<int>("size");
        QTest::newRow("sum-wrap") << QString("xmodem") << 33000;
        QTest::newRow("crc") << QString("xmodem-crc") << 129;
        QTest::newRow("1k-short") << QString("xmodem1k") << 1025;
        QTest::newRow("1k-long") << QString("xmodem1k") << 1337;
        QTest::newRow("y-header") << QString("ymodem") << 2057;
        QTest::newRow("y-empty") << QString("ymodem") << 0;
        QTest::newRow("x-empty") << QString("xmodem") << 0;
    }

    /**
     * pair() - 两端状态机对接，拆帧、损坏、重传、重复块和填充校验
     */
    void pair()
    {
        QFETCH(QString, mode);
        QFETCH(int, size);
        QCOMPARE(Xfer::crc16("123456789"), quint16(0x31c3));
        QTemporaryDir dir;
        const auto src = dir.filePath("温度.bin"), dst = dir.filePath("result.bin");
        QByteArray bytes(size, 0);
        for (int i = 0; i < size; ++i)
            bytes[i] = char(i);
        store(src, bytes);
        Xfer *source = nullptr;
        bool damaged = false, duplicate = false;
        int rejected = 0, padded = 0;
        Xfer receiver([&](const QByteArray &answer) {
            if (damaged && answer == QByteArray(1, 0x15))
                ++rejected;
            if (duplicate && answer == QByteArray(1, 0x06)) {
                duplicate = false;
                return QString();
            }
            source->feed(answer);
            return QString();
        });
        Xfer sender([&](const QByteArray &frame) {
            QByteArray part(frame);
            const bool data = frame.size() > 1 && (frame[1] != 0 || mode != "ymodem");
            if (data && !damaged) {
                part[3] ^= 1;
                damaged = true;
            } else if (data) {
                if (padded == 0) {
                    duplicate = true;
                    receiver.feed(frame);
                }
                padded += frame.front() == 1 ? 128 : 1024;
            }
            receiver.feed(part.left(2));
            receiver.feed(part.mid(2));
            return QString();
        });
        source = &sender;
        QSignalSpy sent(&sender, &Xfer::finished), received(&receiver, &Xfer::finished);
        QVERIFY(sender.start(src, mode, true).isEmpty());
        QVERIFY(receiver.start(dst, mode, false).isEmpty());
        /* 128 字节分块跨越一轮序号时，需等待至少 256 次异步确认。 */
        const int timeout = size > 255 * 128 ? 30000 : 5000;
        QTRY_COMPARE_WITH_TIMEOUT(sent.size(), 1, timeout);
        QTRY_COMPARE_WITH_TIMEOUT(received.size(), 1, 5000);
        QCOMPARE(sent.first().at(0).toString(), QString());
        QCOMPARE(received.first().at(0).toString(), QString());
        QCOMPARE(sent.first().at(1).toInt(), size);
        QCOMPARE(rejected, size ? 1 : 0);
        QVERIFY(QFileInfo::exists(dst));
        if (mode == "ymodem") {
            QCOMPARE(received.first().at(2).toString(), "温度.bin");
            QCOMPARE(contents(dst), bytes);
        } else {
            QCOMPARE(contents(dst), bytes.leftJustified(padded, 0x1a));
            if (size == 1025)
                QCOMPARE(padded, 1152);
        }
    }

    /**
     * failures() - 重试次数上限、CAN、手动取消、损坏文件和原始模式限制
     */
    void failures()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath("test.bin");
        store(path, "A");
        QList<QByteArray> packets;
        Xfer sender([&](const QByteArray &p) { packets.append(p); return QString(); });
        QSignalSpy done(&sender, &Xfer::finished);
        QVERIFY(!sender.start(path, "raw", false).isEmpty());
        QVERIFY(sender.start(path, "xmodem-crc", true).isEmpty());
        sender.feed("C" + QByteArray(10, 0x15));
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(packets.size(), 10);
        QCOMPARE(packets.first(), packets.last());
        QVERIFY(!done.first().first().toString().isEmpty());
        for (bool local : {true, false}) {
            Xfer receiver([](const QByteArray &) { return QString(); });
            QSignalSpy stopped(&receiver, &Xfer::finished);
            QVERIFY(receiver.start(path, "ymodem", false).isEmpty());
            if (local)
                receiver.cancel();
            else
                receiver.feed(QByteArray(1, 0x18));
            QTRY_COMPARE(stopped.size(), 1);
            QCOMPARE(stopped.first().first().toString(), "__cancelled__");
            QCOMPARE(contents(path), "A");
        }
    }

    /**
     * serial() - 模拟串口原始分块、块间延时取消和结束后恢复收流
     */
    void serial()
    {
        Fixture f;
        auto &s = f.sessions;
        s.current().fields = {{"ser_port", "loop://"}, {"ser_baud", "115200"}};
        s.openLink();
        QTRY_VERIFY_WITH_TIMEOUT(s.current().open, 10000);
        QCOMPARE(s.current().endpoint, "loop://");
        const auto path = f.dir.filePath("raw.bin");
        store(path, "ABCDEFGHIJ");
        f.findChild<QComboBox *>()->setCurrentIndex(4);
        for (auto *box : f.findChildren<QSpinBox *>())
            box->setValue(box->suffix() == " B" ? 3 : 40);
        f.select(path);
        f.click("xfer_start");
        QTRY_VERIFY(!f.tools.running());
        QCOMPARE(s.current().txPackets, 4u);
        QCOMPARE(s.current().txBytes, 10u);
        auto *bar = f.findChild<QProgressBar *>();
        QCOMPARE(bar->value(), bar->maximum());
        f.click("xfer_start");
        QTRY_VERIFY(s.current().txBytes > 10);
        f.click("xfer_cancel");
        const auto n = s.current().txBytes;
        QTest::qWait(150);
        QCOMPARE(s.current().txBytes, n);
        QCOMPARE(s.sendBytes("OK"), QString());
        QTRY_VERIFY(s.current().frames.last().data.endsWith("OK") && !s.current().frames.last().tx);
        s.closeLink();
    }
};

QTEST_MAIN(XferToolsTest)
#include "xfer_tools_test.moc"
