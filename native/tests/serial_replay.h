/*
 * serial_replay.h - 离线差异测试共用的回环串口采集。
 */
#pragma once

#include "transport/serial_link.h"
#include <QtTest>

/**
 * serialReplay() - 使用 pySerial 内存串口回送全部成功生成的字节
 * @stream: 按实际发送顺序串接的数据
 *
 * Return: 写入及合并读取的两条完整字节流，短写或接收超时终止测试。
 */
inline QJsonArray serialReplay(const QByteArray &stream)
{
    QByteArray received;
    qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
    SerialLink link;
    QSignalSpy ready(&link, &Link::connected);
    QObject::connect(&link, &Link::received, &link, [&](const QByteArray &bytes) { received += bytes; });
    QObject::connect(&link, &Link::failed, &link, [](const QString &error) {
        qFatal("Serial error: %s", qPrintable(error));
    });
    link.start({{"net_proto", "Serial"}, {"ser_port", "loop://"}, {"ser_baud", "115200"}});
    if ((ready.isEmpty() && !ready.wait(6000)) || ready.first().first().toString() != "loop://")
        qFatal("Serial open failed");
    for (qsizetype pos = 0; pos < stream.size(); pos += 1024)
        if (!link.send(stream.mid(pos, 1024), {}, nullptr))
            qFatal("Serial write failed");
    if (stream.isEmpty() || !QTest::qWaitFor([&] { return received.size() >= stream.size(); }, 20000)
        || received != stream)
        qFatal("Serial byte mismatch");
    link.stop();
    return {QString::fromLatin1(stream.toHex()), QString::fromLatin1(received.toHex())};
}
