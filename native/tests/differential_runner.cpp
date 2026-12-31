/*
 * differential_runner.cpp - 在独立进程中按 differential.py 生成的样本记录 Qt 6 行为。
 *
 * 仅使用脚本创建的临时目录、离屏文件对话框和虚拟回环。
 */
#include "ui/main_window.h"
#include "serial_replay.h"
#include "ui/resources.h"
#include <QApplication>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPushButton>
#include <QTabBar>
#include <QTextEdit>
#include <QtTest>

/**
 * readObject() - 读取测试数据或窗口导出的配置
 * @path: JSON 文件绝对路径
 *
 * Return: 非空的根对象，读取失败时终止测试。
 */
static QJsonObject readObject(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        qFatal("Cannot open %s", qPrintable(path));
    const auto object = QJsonDocument::fromJson(file.readAll()).object();
    if (object.isEmpty())
        qFatal("Invalid JSON: %s", qPrintable(path));
    return object;
}

/**
 * writeRecords() - 将一次运行的观测记录保存到独立文件
 * @path: 结果路径
 * @rows: 按输入顺序记录的数据
 */
static void writeRecords(const QString &path, const QJsonArray &rows)
{
    QFile file(path);
    const auto bytes = QJsonDocument(rows).toJson(QJsonDocument::Compact);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) || file.write(bytes) != bytes.size())
        qFatal("Cannot save %s", qPrintable(path));
}

/**
 * capture() - 记录一次操作经过会话层的实际收发，核对回环与标签归属
 * @store: 连接已打开的会话集合
 * @action: 同步发送操作，可在回环前切换标签
 *
 * Return: 分别以十六进制表示的发送和接收字节，拒绝发送时均为空。
 */
static QJsonArray capture(SessionStore &store, const std::function<void()> &action)
{
    const int sender = store.currentIndex();
    QJsonArray tx, rx;
    const auto handle = QObject::connect(&store, &SessionStore::traffic, &store,
        [&](int index, bool sending, const QByteArray &bytes) {
            if (index != sender)
                qFatal("Cross-session traffic");
            (sending ? tx : rx).append(QString::fromLatin1(bytes.toHex()));
        });
    action();
    QCoreApplication::processEvents();
    QObject::disconnect(handle);
    if (tx != rx || tx.size() > 1)
        qFatal("Unexpected loopback");
    return tx.isEmpty() ? QJsonArray{"", ""} : QJsonArray{tx.first(), rx.first()};
}

class DifferentialRunner {
    /**
     * transfer() - 通过主窗的文件对话框执行导入、导出或取消
     * @w: 测试窗口
     * @importing: 为真时导入
     * @path: 测试文件绝对路径，空串代表取消
     */
    static void transfer(MainWindow &w, bool importing, const QString &path = {})
    {
        bool shown = false;
        QTimer::singleShot(0, &w, [&] {
            auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                qFatal("Missing file dialog");
            shown = true;
            if (path.isEmpty()) {
                dialog->reject();
                return;
            }
            dialog->setDirectory(QFileInfo(path).absolutePath());
            dialog->selectFile(QFileInfo(path).fileName());
            QMetaObject::invokeMethod(dialog, "accept", Qt::QueuedConnection);
        });
        QTimer watchdog;
        QObject::connect(&watchdog, &QTimer::timeout, &w, [] { qFatal("Dialog timeout"); });
        watchdog.start(5000);
        w.transferSettings(importing);
        if (!shown)
            qFatal("Dialog not shown");
    }

    /**
     * wire() - 遍历发送选项组合，保留被拒绝的样本
     * @cases: 原始文本、HEX 开关、换行、校验及编码
     *
     * Return: 按样本顺序排列的收发字节。
     */
    static QJsonArray wire(const QJsonArray &cases)
    {
        SessionStore store;
        if (!store.openVirtual(true))
            qFatal("Open failed");
        QJsonArray rows;
        for (const auto &value : cases) {
            const auto c = value.toArray();
            const int nl = c[2].toInt();
            const QVariantMap options{{"tx_hex", c[1].toBool()}, {"append_nl_on", nl != 0},
                {"append_nl", nl - 1}, {"checksum", c[3].toInt()}, {"encoding", c[4].toString()}};
            rows.append(capture(store, [&] { store.sendTextAt(0, c[0].toString(), options); }));
        }
        return rows;
    }

    /**
     * tabs() - 在回环事件分派和重连计时期间切换主窗标签
     * @settings: 此窗口独占的配置
     * @cases: 发送标签和十六进制负载
     *
     * Return: 每次发送的收发字节和三个标签的接收计数增量。
     */
    static QJsonArray tabs(QSettings &settings, const QJsonArray &cases)
    {
        MainWindow w(settings);
        w.show();
        auto &s = w.sessions_;
        for (int i = 0; i < 3; ++i) {
            if (i)
                w.add_->click();
            w.quickVirtual_->click();
            if (s.currentIndex() != i || !s.current().open || !s.current().loopback)
                qFatal("Tab open failed");
        }
        QJsonArray rows;
        for (const auto &value : cases) {
            const auto c = value.toArray();
            const int i = c[0].toInt();
            w.tabs_->setCurrentIndex(i);
            if (rows.size() % 30 == 0) {
                if (!s.simulateDrop() || !s.at(i).retryMs)
                    qFatal("Missing retry");
                w.tabs_->setCurrentIndex((i + 1) % 3);
                if (!QTest::qWaitFor([&] { return s.at(i).open; }, 4000))
                    qFatal("Retry failed");
                w.tabs_->setCurrentIndex(i);
            }
            if (s.currentIndex() != i)
                qFatal("Wrong tab");
            const quint64 before[] = {s.at(0).rxBytes, s.at(1).rxBytes, s.at(2).rxBytes};
            auto pair = capture(s, [&] {
                s.sendTextAt(i, c[1].toString(), {{"tx_hex", true}});
                w.tabs_->setCurrentIndex((i + 1) % 3);
            });
            QJsonArray delta;
            for (int j = 0; j < 3; ++j)
                delta.append(qint64(s.at(j).rxBytes - before[j]));
            rows.append(QJsonArray{pair, delta});
        }
        return rows;
    }

public:
    /**
     * run() - 分进程执行首次导入与重新启动后的对照采集
     * @dir: 测试脚本独占的目录
     * @phase: save 导入并落盘，restore 仅读取上次配置
     */
    static void run(const QDir &dir, const QString &phase)
    {
        const auto data = readObject(dir.filePath("cases.json"));
        if (phase == "save") {
            const auto packets = wire(data["wire"].toArray());
            writeRecords(dir.filePath("new-wire.json"), packets);
            QByteArray stream;
            for (const auto &row : packets)
                stream += QByteArray::fromHex(row.toArray().first().toString().toLatin1());
            writeRecords(dir.filePath("new-serial.json"), serialReplay(stream));
            QSettings settings(dir.filePath("new-tabs.ini"), QSettings::IniFormat);
            writeRecords(dir.filePath("new-tabs.json"), tabs(settings, data["tabs"].toArray()));
        }
        QJsonArray rows;
        const auto cases = data["profiles"].toArray();
        for (const auto &value : cases) {
            const auto id = QString::number(rows.size());
            QSettings settings(dir.filePath("new-" + id + ".ini"), QSettings::IniFormat);
            MainWindow w(settings);
            w.show();
            if (phase == "save")
                transfer(w, true, dir.filePath("in-" + id + ".json"));
            const auto path = dir.filePath("new-" + phase + "-" + id + ".json");
            transfer(w, false, path);
            const auto exported = readObject(path)["settings"].toObject();
            QJsonObject state;
            for (const auto &key : data["keys"].toArray())
                state[key.toString()] = exported.value(key.toString());
            auto &s = w.sessions_;
            if (s.current().generation || s.current().txPackets || s.current().rxPackets)
                qFatal("Unexpected activity after load");
            w.quickVirtual_->click();
            if (!s.current().open || !s.current().loopback)
                qFatal("Open failed");
            const auto token = s.current().generation;
            transfer(w, true);
            transfer(w, false);
            if (!s.current().open || s.current().generation != token
                || w.input_->toPlainText() != value.toObject()["send_text"].toString())
                qFatal("Cancellation or draft mismatch: %s", qPrintable(id));
            const auto pair = capture(s, [&] { w.send_->click(); });
            if (pair.at(0).toString().isEmpty())
                qFatal("Missing draft transmission");
            rows.append(QJsonArray{pair, state});
            s.closeLink();
            w.save();
        }
        writeRecords(dir.filePath("new-" + phase + ".json"), rows);
    }
};

/**
 * main() - 在隔离的 Qt 应用中启动采集
 * @argc: 参数数量
 * @argv: 程序名、测试目录与阶段
 *
 * Return: 正常完成返回零，参数错误返回二。
 */
int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("COMMTOOL_TEST_NO_PORTS", "1");
    qputenv("COMMTOOL_NO_UPDATE", "1");
    qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
    qputenv("COMMTOOL_SIMULATE_HARDWARE", "1");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    app.setStyle("Fusion");
    app.setFont(uiFont(10));
    setUiLanguage("zh");
    const auto args = app.arguments();
    if (args.size() != 3 || (args[2] != "save" && args[2] != "restore"))
        return 2;
    DifferentialRunner::run(QDir(args[1]), args[2]);
    return 0;
}
