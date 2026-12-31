/*
 * bulk_bench.cpp - 用真实隐藏终端接收本机 TCP 数据，再以发送按钮回传固定草稿。
 *
 * 仅供 bench_bulk.py 作为子进程启动。不要访问用户配置或扫描实际串口。
 */
#include "ui/main_window.h"
#include "ui/resources.h"
#include "ui/sidebar.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QPushButton>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTextStream>
#include <QTimer>

namespace {
constexpr int blocks = 64;
constexpr int linesPerBlock = 64;
constexpr int lineBytes = 256;
constexpr int bytes = blocks * linesPerBlock * lineBytes;

/**
 * payload() - 生成含方向、零填充序号和换行符的 ASCII 测试文本
 * @direction: R 为接收，T 为发送
 * @lines: 行数，限 1 到 4096
 *
 * Return: 每行 256 字节的固定模式文本。
 */
QString payload(QChar direction, int lines)
{
    QString text;
    text.reserve(lines * lineBytes);
    for (int i = 0; i < lines; ++i)
        text += direction + QString("%1:").arg(i, 4, 10, QChar('0')) + QString(249, 'a') + '\n';
    return text;
}
}

/**
 * main() - 启动受控回环监听，记录完整文档提交及事件循环心跳
 * @argc: 含程序名的参数数量
 * @argv: 程序名、临时端口号及目标块间隔毫秒数，零表示不节流
 *
 * Return: 成功为 0，参数或控件缺失为 2，监听异常为 3，超时或数据错误为 4。
 */
int main(int argc, char **argv)
{
    qputenv("COMMTOOL_TEST_NO_PORTS", "1");
    qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
    QApplication app(argc, argv);
    app.setStyle("Fusion");
    app.setFont(uiFont(10));
    app.setWindowIcon(QIcon(":/icon.ico"));
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    const auto args = app.arguments();
    const auto port = args.value(1).toUShort();
    bool valid;
    const int period = args.value(2).toInt(&valid);
    QTemporaryDir folder;
    if (!port || !valid || period < 0 || period > 100 || !folder.isValid())
        return 2;
    const auto rx = payload('R', linesPerBlock * blocks);
    const auto tx = payload('T', linesPerBlock);
    const auto expected = rx + tx.repeated(blocks);
    QSettings settings(folder.filePath("bulk.ini"), QSettings::IniFormat);
    MainWindow win(settings);
    win.setAttribute(Qt::WA_DontShowOnScreen);
    win.resize(1140, 740);
    win.show();
    auto *side = win.findChild<SideBar *>();
    auto *box = win.findChild<QTextEdit *>("RecvBox");
    QTextEdit *input = nullptr;
    for (auto *edit : win.findChildren<QTextEdit *>("SendBox"))
        if (!edit->property("terminalEditor").toBool())
            input = edit;
    QPushButton *send = nullptr;
    for (auto *button : win.findChildren<QPushButton *>())
        if (button->property("ui_key") == "send_btn")
            send = button;
    if (!input || !box || !send || !side)
        return 2;
    input->setPlainText(tx);
    side->setFields({{"net_proto", "TCP Server"}, {"net_local_ip", "127.0.0.1"},
                     {"net_local_port", QString::number(port)}, {"auto_reconnect", false}});
    if (side->cb_proto->currentText() != "TCP Server")
        return 3;
    side->btn_open->click();
    auto *listener = win.findChild<QTcpServer *>();
    if (!listener || !listener->isListening() || listener->serverAddress() != QHostAddress::LocalHost)
        return 3;

    QElapsedTimer clock;
    QTimer pulse, sender;
    pulse.setTimerType(Qt::PreciseTimer);
    sender.setTimerType(Qt::PreciseTimer);
    sender.setSingleShot(true);
    QJsonArray ticks, sends;
    qint64 previous = 0, received = 0, start = 0, complete = 0;
    QObject::connect(listener, &QTcpServer::newConnection, &win, [&] {
        QTimer::singleShot(250, &win, [&] {
            clock.start();
            pulse.start(10);
            QTextStream(stdout) << "START" << Qt::endl;
        });
    });
    QObject::connect(box->document(), &QTextDocument::contentsChanged, &win, [&] {
        if (!clock.isValid())
            return;
        const int count = box->document()->characterCount() - 1;
        if (!received && count >= bytes) {
            received = clock.nsecsElapsed();
            sender.start(0);
        } else if (!complete && start && count >= 2 * bytes) {
            complete = clock.nsecsElapsed();
        }
    });
    QObject::connect(&sender, &QTimer::timeout, &win, [&] {
        if (!start) {
            start = clock.nsecsElapsed();
            QTextStream(stdout) << "TX" << Qt::endl;
        }
        sends.append(clock.nsecsElapsed() - start);
        send->click();
        if (sends.size() < blocks) {
            const auto remaining = sends.size() * period * 1000000LL - (clock.nsecsElapsed() - start);
            sender.start(int(qMax<qint64>(0, (remaining + 999999) / 1000000)));
        }
    });
    QObject::connect(&pulse, &QTimer::timeout, &win, [&] {
        const auto ns = clock.nsecsElapsed();
        ticks.append(ns - previous);
        previous = ns;
        if (complete && sends.size() == blocks) {
            pulse.stop();
            QTimer::singleShot(20, &app, &QCoreApplication::quit);
        }
    });
    QTimer::singleShot(45000, &win, [&app] { app.exit(4); });
    QTextStream(stdout) << "READY " << qVersion() << Qt::endl;
    const int status = app.exec();
    const auto text = box->toPlainText();
    const QJsonObject row{{"rx_complete_ns", received}, {"tx_start_ns", start},
                          {"tx_complete_ns", complete}, {"tick_ns", ticks}, {"click_ns", sends},
                          {"characters", text.size()}, {"exact", text == expected},
                          {"width", win.width()}, {"height", win.height()}};
    QTextStream(stdout) << "RESULT " << QJsonDocument(row).toJson(QJsonDocument::Compact) << Qt::endl;
    win.close();
    return !status && complete && text == expected ? 0 : 4;
}
