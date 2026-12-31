/*
 * serial_gui_bench.cpp - 在临时主窗口逐笔点击发送并核对模拟串口和完整终端。
 *
 * 只供 bench_serial_gui.py 启动。固定使用 pySerial 内存回环。
 */
#include "ui/main_window.h"
#include "ui/resources.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTextStream>
#include <QTimer>

/**
 * main() - 从首次发送测到最后一个回包及收发文档提交
 * @argc: 参数数量
 * @argv: 程序名和 Qt 平台参数
 *
 * Return: 成功为 0，环境错误为 2，超时、连接或内容错误为 4。
 */
int main(int argc, char **argv)
{
    qputenv("COMMTOOL_TEST_NO_PORTS", "1");
    qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
    qputenv("COMMTOOL_SIMULATE_HARDWARE", "1");
    qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
    qputenv("COMMTOOL_NO_UPDATE", "1");
    QApplication app(argc, argv);
    app.setStyle("Fusion");
    app.setFont(uiFont(10));
    QTemporaryDir folder;
    if (!folder.isValid())
        return 2;
    QSettings settings(folder.filePath("serial.ini"), QSettings::IniFormat);
    MainWindow win(settings);
    win.setAttribute(Qt::WA_DontShowOnScreen);
    win.resize(1140, 740);
    win.show();
    auto *store = win.findChild<SessionStore *>();
    auto *box = win.findChild<QTextEdit *>("RecvBox");
    QTextEdit *input = nullptr;
    for (auto *edit : win.findChildren<QTextEdit *>("SendBox"))
        if (!edit->property("terminalEditor").toBool())
            input = edit;
    QPushButton *send = nullptr;
    for (auto *button : win.findChildren<QPushButton *>())
        if (button->property("ui_key") == "send_btn")
            send = button;
    if (!input || !box || !send || !store)
        return 2;

    constexpr int count = 1024;
    QByteArray draft;
    for (int i = 0; i < 4; ++i)
        draft += "L" + QByteArray::number(i) + ":" + QByteArray(252, 'a') + '\n';
    const auto expected = QString::fromLatin1(draft).repeated(count * 2);
    input->setPlainText(QString::fromLatin1(draft));
    auto &s = store->current();
    s.protocol = "Serial";
    s.fields = {{"net_proto", "Serial"}, {"ser_port", "loop://"}, {"ser_baud", "115200"},
                {"auto_reconnect", false}};
    QElapsedTimer clock;
    QTimer pulse, step;
    pulse.setTimerType(Qt::PreciseTimer);
    step.setSingleShot(true);
    QJsonArray ticks;
    QByteArray reply;
    qint64 previous = 0, received = 0, rendered = 0;
    int sent = 0;
    QObject::connect(store, &SessionStore::linkError, &win, [&](int, const QString &error) {
        qWarning() << error;
        app.exit(4);
    });
    QObject::connect(store, &SessionStore::traffic, &win, [&](int, bool tx, const QByteArray &data) {
        if (tx)
            return;
        reply += data;
        if (!draft.startsWith(reply))
            return app.exit(4);
        if (reply.size() == draft.size()) {
            reply.clear();
            if (sent == count)
                received = clock.nsecsElapsed();
            else
                step.start(0);
        }
    });
    QObject::connect(&step, &QTimer::timeout, &win, [&] {
        if (!s.open) {
            step.start(10);
            return;
        }
        if (s.endpoint != "loop://")
            return app.exit(4);
        if (!clock.isValid()) {
            clock.start();
            pulse.start(10);
        }
        ++sent;
        send->click();
    });
    QObject::connect(box->document(), &QTextDocument::contentsChanged, &win, [&] {
        if (clock.isValid() && !rendered && box->document()->characterCount() - 1 >= expected.size())
            rendered = clock.nsecsElapsed();
    });
    QObject::connect(&pulse, &QTimer::timeout, &win, [&] {
        const auto now = clock.nsecsElapsed();
        ticks.append(now - previous);
        previous = now;
        if (received && rendered)
            app.quit();
    });
    store->openLink();
    step.start(250);
    QTimer::singleShot(45000, &app, [&] { app.exit(4); });
    const int status = app.exec();
    const auto text = box->toPlainText();
    const bool exact = received && rendered && sent == count && text == expected
        && s.rxBytes == count * draft.size() && s.txBytes == s.rxBytes;
    const QJsonObject row{{"rx_ns", received}, {"render_ns", rendered}, {"tick_ns", ticks},
        {"sent", sent}, {"characters", text.size()}, {"exact", exact}, {"qt", qVersion()}};
    QTextStream(stdout) << "RESULT " << QJsonDocument(row).toJson(QJsonDocument::Compact) << Qt::endl;
    win.close();
    return !status && exact ? 0 : 4;
}
