/*
 * plot_tools_test.cpp - 验证波形解析、统计、交互和临时吞吐视图。
 * 只使用虚拟回环和临时配置，禁止访问本机串口。
 */
#include "ui_state.h"
#include "record/plot_data.h"
#include "session/session_store.h"
#include "ui/appearance.h"
#include "ui/plot_tools.h"
#include "ui/resources.h"
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>
#include <cmath>

namespace {
class Fixture final : public QWidget {
public:
    QTemporaryDir dir;
    QSettings settings{dir.filePath("test.ini"), QSettings::IniFormat};
    SessionStore sessions;
    PlotTools dialog{this, settings, sessions};

    /**
     * Fixture() - 构造不可见窗口和虚拟回环
     */
    Fixture()
    {
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        sessions.openVirtual(true);
        dialog.showDialog();
    }

    /**
     * csv() - 导出并重新读取当前数据
     *
     * Return: 含字节序标记的原始文件，失败时为空。
     */
    QByteArray csv()
    {
        QFile file(dir.filePath("plot.csv"));
        if (!dialog.exportCsv(file.fileName()) || !file.open(QIODevice::ReadOnly))
            return {};
        return file.readAll();
    }

    /**
     * box() - 按配置键取得下拉框
     * @key: 旧版绘图配置键
     *
     * Return: 对话框拥有的控件指针。
     */
    QComboBox *box(const QString &key)
    {
        return dialog.findChild<QComboBox *>(key);
    }

    /**
     * button() - 取得工具栏中的按钮
     * @key: 翻译键
     *
     * Return: 存在时返回按钮，否则返回空指针。
     */
    QPushButton *button(const QString &key)
    {
        for (auto *button : dialog.findChildren<QPushButton *>())
            if (button->property("ui_key").toString() == key)
                return button;
        return nullptr;
    }
};
}

class PlotToolsTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 隔离设备和固定截图字体
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        setUiLanguage("zh");
    }

    /**
     * longLines() - 拆包位置不得将超限行的尾部误识别成新样本
     */
    void longLines()
    {
        PlotParser parser;
        QVector<double> samples;
        const auto take = [&](const QVector<double> &v, const QStringList &) { samples << v.last(); };
        const auto bad = QByteArray(65536, 'x') + ",999";
        for (int split : {0, 65535, 65536, 65537, 65540}) {
            samples.clear();
            parser.feed(bad.left(split), "auto", take);
            parser.feed(bad.mid(split) + ",123\r\n7\n", "auto", take);
            QCOMPARE(samples, QVector<double>{7});
        }
        parser.feed(bad, "auto", take);
        parser.reset();
        parser.feed(QByteArray(65535, ' ') + "8\n", "auto", take);
        parser.feed(bad, "auto", take, true);
        parser.feed("9", "auto", take, true);
        QCOMPARE(samples, QVector<double>({7, 8, 9}));
    }

    /**
     * parser() - 验证跨包文本、缺失列、DLOG 缩放、严格帧头和大小端数值
     */
    void parser()
    {
        PlotParser parser;
        QVector<double> values;
        QStringList names;
        int count = 0;
        const auto feed = [&](const QByteArray &data) {
            parser.feed(data, "auto", [&](const QVector<double> &numbers, const QStringList &labels) {
                ++count;
                values = numbers;
                names = labels;
            });
        };
        feed("1,,");
        feed("-2.5\r\n");
        QCOMPARE(count, 1);
        QCOMPARE(values.size(), 3);
        QVERIFY(std::isnan(values.at(1)));
        QCOMPARE(values.at(2), -2.5);
        QVERIFY(names.isEmpty());
        QVERIFY(parser.configure(0, 4, {}, {}, {}).isEmpty());
        feed("  17;  22 ,\t33\r");
        QCOMPARE(values, QVector<double>({17, 22, 33}));
        QCOMPARE(parser.configure(1, 0, "(", {}, {}), QString("plot_regex_bad"));
        feed("3\n");
        QCOMPARE(count, 2);
        QVERIFY(parser.configure(1, 0, "温度=(\\d+)(?: 湿度=(\\d+))?", {}, {}).isEmpty());
        const auto line = QString("温度=85\n").toUtf8();
        feed(line.left(1));
        feed(line.mid(1));
        QCOMPARE(count, 3);
        QCOMPARE(values.size(), 2);
        QCOMPARE(values.first(), 85.);
        QVERIFY(std::isnan(values.last()));
        QVERIFY(parser.configure(2, 0, {}, "aa 55", "i=2:i16le,b=4:u8x,f=5:f32be,s=9:str1").isEmpty());
        feed(QByteArray::fromHex("00aa55ffff7f"));
        QCOMPARE(count, 3);
        feed(QByteArray::fromHex("aa55feff7f3fa0000032"));
        QCOMPARE(names, QStringList({"i", "b", "f", "s"}));
        QCOMPARE(values.mid(0, 3), QVector<double>({-2, 127, 1.25}));
        QVERIFY(std::isnan(values.last()));
        QCOMPARE(parser.configure(2, 0, {}, "a", "0:u8"), QString("plot_header_bad"));
        feed("x");
        QCOMPARE(count, 4);
        QCOMPARE(parser.configure(2, 0, {}, "", "-1:u8"), QString("plot_fields_bad"));
        QVERIFY(parser.configure(3, 0, {}, {}, {}).isEmpty());
        feed("1,2,3\nTAG=DLOG M*400(12,23)\n<tag> tag=dlog SN(12) M*2(-123, 456 99)\n");
        QCOMPARE(count, 5);
        QCOMPARE(values, QVector<double>({-1.23, 4.56, .99}));
        QCOMPARE(names, QStringList({"DLOG1", "DLOG2", "DLOG3"}));
    }

    /**
     * stats() - 统计跳过非有限值，验证缺失样本的对齐和极大值直方图
     */
    void stats()
    {
        const PlotSeries first{{1, 1, 1}, {2, 2, 2}, {3, 3, 3}, {4, qQNaN(), 4}};
        const auto pairs = plotPairs(first, {{1, 10, 1}, {3, 30, 3}, {4, 40, 4}});
        QCOMPARE(pairs.size(), 2);
        QCOMPARE(pairs.at(1).x, 3.);
        QCOMPARE(pairs.at(1).value, 30.);
        const auto last = plotPairs({{1, 1, 2}, {1, 2, 3}}, {{1, 3, 1}, {1, 4, 3}});
        QCOMPARE(last.size(), 1);
        QCOMPARE(last.first().x, 2.);
        QCOMPARE(last.first().value, 4.);
        const auto stats = plotStats(first);
        QCOMPARE(stats.count, 3);
        QCOMPARE(stats.mean, 2.);
        QCOMPARE(stats.deviation, std::sqrt(2. / 3.));
        const PlotSeries extreme{{1, -1.e308, 0}, {2, 1.e308, 0}, {3, qInf(), 0}};
        QCOMPARE(plotStats(extreme).mean, 0.);
        QCOMPARE(plotStats(extreme).deviation, 1.e308);
        auto bins = plotBins(extreme);
        QCOMPARE(bins.size(), 20);
        QCOMPARE(bins.first().value, 1.);
        QCOMPARE(bins.last().value, 1.);
        for (const auto &point : bins)
            QVERIFY(std::isfinite(point.x));
        QCOMPARE(plotBins({{1, 42, 0}, {2, 42, 0}}).first().value, 2.);
        QVERIFY(plotBins({}).isEmpty());
    }

    /**
     * windows() - 检查旧版控件、两类窗口的截图和视图恢复
     */
    void windows()
    {
        Fixture f;
        const auto shots = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        const auto capture = [&](const QString &name) {
            if (!shots.isEmpty()) {
                QVERIFY(QDir().mkpath(shots));
                QTest::qWait(160);
                QVERIFY(captureUiState(&f.dialog, QDir(shots).filePath(name)));
            }
        };
        QCOMPARE(f.dialog.windowTitle(), trKey("plot_title"));
        QCOMPARE(f.box("plot_maxpts")->currentData().toInt(), 1000);
        capture("plot.png");
        f.dialog.showDialog(true);
        capture("io-graph.png");
        QCOMPARE(f.box("plot_xaxis")->currentIndex(), 1);
        QVERIFY(!f.box("plot_view")->isEnabled());
        QCOMPARE(f.dialog.findChildren<QCheckBox *>("plot_channel").size(), 4);
        f.dialog.close();
        f.dialog.showDialog();
        QCOMPARE(f.box("plot_xaxis")->currentIndex(), 0);
        QVERIFY(f.box("plot_view")->isEnabled());
    }

    /**
     * interaction() - 检查跨包回环、命名样本、光标、跳转、暂停及导出
     */
    void interaction()
    {
        Fixture f;
        const auto id = f.sessions.current().id;
        QVERIFY(f.sessions.sendBytes("1,2\n3,\n4,5\n").isEmpty());
        QTRY_COMPARE(f.dialog.findChildren<QCheckBox *>("plot_channel").size(), 2);
        const auto original = f.csv();
        QVERIFY(original.startsWith("\xef\xbb\xbf" "CH1_x,CH1,CH2_x,CH2\r\n"));
        QVERIFY(original.contains("0,1,0,2\r\n1,3,2,5\r\n2,4,,\r\n"));
        f.dialog.samples("unknown", {{"held", 3}});
        QCOMPARE(f.csv(), original);
        f.button("plot_pause")->click();
        f.dialog.samples(id, {{"held", 3}});
        QCOMPARE(f.csv(), original);
        f.button("plot_pause")->click();
        f.dialog.samples(id, {{"sensor,\"1\"", 15}, {"v", 16}});
        const auto csv = f.csv();
        QVERIFY(csv.contains("\"sensor,\"\"1\"\"_x\",\"sensor,\"\"1\"\"\",v_x,v"));
        QVERIFY(csv.contains("3,15,3,16\r\n"));

        auto *canvas = f.dialog.findChild<QWidget *>("plot_canvas");
        QVERIFY(!canvas->grab().isNull());
        QSignalSpy jump(&f.dialog, &PlotTools::jumpRequested);
        QTest::mouseDClick(canvas, Qt::LeftButton, {}, canvas->rect().center());
        QCOMPARE(jump.size(), 1);
        const auto pos = canvas->rect().center();
        QMouseEvent move(QEvent::MouseMove, pos, pos, Qt::NoButton, {}, {});
        QApplication::sendEvent(canvas, &move);
        canvas->grab();
        bool found = false;
        for (const auto *label : f.dialog.findChildren<QLabel *>("MsHint"))
            found |= label->text().contains("CH1: n=3 min=1 max=4");
        QVERIFY(found);
        auto *dual = f.dialog.findChild<QCheckBox *>("plot_dual_y");
        dual->setChecked(true);
        for (int i : {0, 1, 2}) {
            f.box("plot_view")->setCurrentIndex(i);
            QVERIFY(!canvas->grab().isNull());
        }
        f.dialog.showDialog(true);
        QCOMPARE(f.box("plot_view")->currentIndex(), 0);
        QVERIFY(!dual->isChecked());
        f.dialog.samples(id, {{"rx_Bps", 42}, {"v", 88}});
        QVERIFY(!f.csv().contains("sensor"));
        QVERIFY(f.csv().contains(",42,"));
        f.dialog.showDialog();
        QCOMPARE(f.box("plot_view")->currentIndex(), 2);
        QVERIFY(dual->isChecked());
        QVERIFY(f.csv().contains("0,1,0,2,3,15,3,16"));
        f.button("plot_clear")->click();
        QVERIFY(f.csv().isEmpty());
    }

    /**
     * historyJump() - 双击历史采样使用采集时刻而非回放时刻
     */
    void historyJump()
    {
        Fixture f;
        auto *canvas = f.dialog.findChild<QWidget *>("plot_canvas");
        QVERIFY(canvas);
        f.dialog.samples(f.sessions.current().id, {{"V", 2}}, 12345678);
        QVERIFY(!canvas->grab().isNull());
        QSignalSpy jump(&f.dialog, &PlotTools::jumpRequested);
        QTest::mouseDClick(canvas, Qt::LeftButton, {}, canvas->rect().center());
        QCOMPARE(jump.size(), 1);
        QCOMPARE(jump.first().first().toLongLong(), 12345678LL);
    }

    /**
     * rateAndReload() - 核实速率采样、活动标签切换、旧配置导入和窗口上限
     */
    void rateAndReload()
    {
        Fixture f;
        f.dialog.showDialog(true, {321, 3, 456, 4});
        const auto seed = f.csv();
        QVERIFY(seed.endsWith("0,321,0,456,0,3,0,4\r\n"));
        f.dialog.showDialog(true);
        QCOMPARE(f.csv(), seed);
        QVERIFY(f.sessions.sendBytes(QByteArray(4096, '1')).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(f.csv().count('\n') >= 3, 2500);
        auto rates = f.csv().split('\n').at(2).trimmed().split(',');
        QCOMPARE(rates.size(), 8);
        QVERIFY(rates.at(1).toDouble() > 0);
        QCOMPARE(rates.at(1), rates.at(3));
        QCOMPARE(rates.at(5), rates.at(7));
        QCOMPARE(f.sessions.add(), 1);
        QCOMPARE(f.csv().count('\n'), 1);
        f.settings.setValue("plot_view", 2);
        f.settings.setValue("plot_dual_y", "yes");
        f.settings.setValue("plot_mode", 3);
        f.settings.setValue("plot_maxpts", 200);
        f.dialog.reload();
        QCOMPARE(f.box("plot_mode")->currentIndex(), 3);
        QCOMPARE(f.box("plot_view")->currentIndex(), 2);
        QVERIFY(f.dialog.findChild<QCheckBox *>("plot_dual_y")->isChecked());
        for (int i = 0; i < 300; ++i)
            f.dialog.samples(f.sessions.current().id, {{"V", i}});
        const auto csv = f.csv();
        QCOMPARE(csv.count('\n'), 201);
        QVERIFY(csv.contains("\r\n100,100\r\n"));
        QVERIFY(csv.endsWith("299,299\r\n"));
        f.dialog.stopAll();
        QVERIFY(!f.dialog.isVisible());
    }

    /**
     * colors() - 玻璃明暗和语言切换不能重排通道或清除数据
     */
    void colors()
    {
        Fixture f;
        f.dialog.samples(f.sessions.current().id, {{"V", 3}, {"W", 2}});
        auto *channel = f.dialog.findChildren<QCheckBox *>("plot_channel").first();
        channel->setChecked(false);
        const auto csv = f.csv();
        appearance().apply(&f, "moonlight", "light");
        setUiLanguage("en");
        f.dialog.refresh();
        QVERIFY(channel->styleSheet().contains("#cd3027"));
        QVERIFY(!channel->isChecked());
        QCOMPARE(f.csv(), csv);
        appearance().apply(&f, "moonlight", "dark");
        f.dialog.refresh();
        QVERIFY(channel->styleSheet().contains("#ff453a"));
        QVERIFY(!channel->isChecked());
        QCOMPARE(f.csv(), csv);
        appearance().apply(&f, "default", "original");
        setUiLanguage("zh");
    }
};

QTEST_MAIN(PlotToolsTest)
#include "plot_tools_test.moc"
