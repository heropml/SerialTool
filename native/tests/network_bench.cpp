/*
 * network_bench.cpp - 通过实际 M3 传输层为本机基准程序回送原始字节。
 *
 * 只监听 IPv4 回环地址。TCP 随客户端断开退出，UDP 用保留的结束报文。
 */
#include "transport/network_link.h"
#include <QCoreApplication>
#include <QTextStream>
#include <QTimer>

/**
 * main() - 在指定回环端口启动单个原生回送端
 * @argc: 命令行参数数量，包含程序名
 * @argv: 程序名、tcp 或 udp、十进制端口号
 *
 * Return: 正常退出为 0，参数错误为 2，打开或传输失败为 3，超时为 4。
 */
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    const bool udp = args.value(1) == "udp";
    const auto port = args.value(2).toUShort();
    if (args.size() != 3 || (!udp && args.value(1) != "tcp") || !port)
        return 2;
    NetworkLink link;
    bool ready = false;
    QObject::connect(&link, &Link::connected, &app, [&ready](const QString &) {
        ready = true;
        QTextStream(stdout) << "READY " << qVersion() << Qt::endl;
    });
    QObject::connect(&link, &Link::failed, &app, [&app](const QString &reason) {
        QTextStream(stderr) << reason << Qt::endl;
        app.exit(3);
    });
    QObject::connect(&link, &Link::received, &app, [&](const QByteArray &data, const QString &peer) {
        if (udp && data == "STOP") {
            app.quit();
            return;
        }
        QString error;
        if (!link.send(data, peer, &error)) {
            QTextStream(stderr) << error << Qt::endl;
            app.exit(3);
        }
    });
    QObject::connect(&link, &Link::peersChanged, &app, [&](const QStringList &peers) {
        if (!udp && peers.isEmpty())
            app.quit();
    });
    QTimer::singleShot(90000, &app, [&app] { app.exit(4); });
    link.start({{"net_proto", udp ? "UDP" : "TCP Server"},
                {"net_local_ip", "127.0.0.1"}, {"net_local_port", port}});
    if (!ready)
        return 3;
    return app.exec();
}
