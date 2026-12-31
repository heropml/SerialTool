/*
 * gui_bench.cpp - 隐藏主窗口的 TCP 接收与事件循环基准。
 *
 * 由 bench_gui.py 启动。测试只在回环接口接收固定行，禁止串口探测。
 */
#include "ui/main_window.h"
#include "ui/resources.h"
#include "ui/sidebar.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTextStream>

/**
 * main() - 等待接收区完整呈现测试文本，记录每次事件循环心跳的实际间隔
 * @argc: 命令行参数数量，包含程序名
 * @argv: 程序名、TCP 回环端口、期望接收的文本行数
 *
 * Return: 完整匹配为 0，参数或配置失败为 2，监听失败为 3，超时或内容不符为 4。
 */
int main(int argc, char **argv)
{
    qputenv("COMMTOOL_TEST_NO_PORTS", "1");
    QApplication app(argc, argv);
    app.setStyle("Fusion");
    app.setFont(uiFont(10));
    app.setWindowIcon(QIcon(":/icon.ico"));
    const auto args = app.arguments();
    const auto port = args.value(1).toUShort();
    const auto lines = args.value(2).toInt();
    QTemporaryDir profile;
    if (!port || lines < 1 || lines > 9999 || !profile.isValid())
        return 2;
    QString expected;
    expected.reserve(lines * 64);
    for (int i = 0; i < lines; ++i)
        expected += QString("%1:").arg(i, 4, 10, QChar('0')) + QString(58, 'a') + '\n';

    QSettings settings(profile.filePath("settings.ini"), QSettings::IniFormat);
    MainWindow win(settings);
    win.setAttribute(Qt::WA_DontShowOnScreen);
    win.resize(1140, 740);
    win.show();
    auto *side = win.findChild<SideBar *>();
    auto *box = win.findChild<QTextEdit *>("RecvBox");
    if (!side || !box)
        return 2;
    side->setFields({{"net_proto", "TCP Server"}, {"net_local_ip", "127.0.0.1"},
                     {"net_local_port", QString::number(port)}, {"auto_reconnect", false}});
    if (side->cb_proto->currentText() != "TCP Server")
        return 3;
    side->btn_open->click();
    auto *listener = win.findChild<QTcpServer *>();
    if (!listener || !listener->isListening() || listener->serverAddress() != QHostAddress::LocalHost)
        return 3;

    QElapsedTimer elapsed;
    QTimer heartbeat;
    heartbeat.setTimerType(Qt::PreciseTimer);
    QJsonArray ticks;
    qint64 previous = 0;
    qint64 complete = 0;
    QObject::connect(listener, &QTcpServer::newConnection, &win, [&] {
        /* 首次连接后让两版先完成目标下拉框和窗口布局的更新。 */
        QTimer::singleShot(250, &win, [&] {
            elapsed.start();
            heartbeat.start(10);
            QTextStream(stdout) << "START" << Qt::endl;
        });
    });
    QObject::connect(box->document(), &QTextDocument::contentsChanged, &win, [&] {
        if (!complete && elapsed.isValid() && box->document()->characterCount() >= expected.size() + 1)
            complete = elapsed.nsecsElapsed();
    });
    QObject::connect(&heartbeat, &QTimer::timeout, &win, [&] {
        const auto ns = elapsed.nsecsElapsed();
        ticks.append(ns - previous);
        previous = ns;
        if (complete)
            app.quit();
    });
    QTimer::singleShot(30000, &win, [&app] { app.exit(4); });
    QTextStream(stdout) << "READY " << qVersion() << Qt::endl;
    const auto status = app.exec();
    heartbeat.stop();
    const auto text = box->toPlainText();
    const QJsonObject row{{"complete_ns", complete}, {"tick_ns", ticks}, {"characters", text.size()},
                          {"exact", text == expected}, {"tail", text.right(64)},
                          {"width", win.width()}, {"height", win.height()}};
    QTextStream(stdout) << "RESULT " << QJsonDocument(row).toJson(QJsonDocument::Compact)
                        << Qt::endl;
    win.close();
    return !status && complete && text == expected ? 0 : 4;
}
