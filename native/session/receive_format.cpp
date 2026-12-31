/*
 * receive_format.cpp - 在 TCP、串口和虚拟字节流上增量解码接收文本。
 */
#include "session/receive_format.h"
#include "session/session_store.h"
#include <QStringDecoder>
#include <QtEndian>
#include <cstring>
#include <utility>

namespace {
/**
 * partial() - 求编码序列结尾的不完整字符长度
 * @data: 旧余数与新输入的连接结果
 * @codec: 小写的界面编码标识
 *
 * Return: 等待下一块继续解码的字节数，范围 0 到 3。
 */
qsizetype partial(const QByteArray &data, const QString &codec)
{
    if (codec == "utf-8" || codec == "auto" || codec.isEmpty()) {
        for (qsizetype n = 1; n <= 3 && n <= data.size(); ++n) {
            const auto c = quint8(data.at(data.size() - n));
            if ((c & 0xc0) == 0x80)
                continue;
            const int width = c >= 0xf0 && c <= 0xf4 ? 4 : c >= 0xe0 && c < 0xf0 ? 3
                            : c >= 0xc2 && c < 0xe0 ? 2 : 1;
            if (n >= 2) {
                const auto second = quint8(data.at(data.size() - n + 1));
                if ((c == 0xe0 && second < 0xa0) || (c == 0xed && second > 0x9f)
                    || (c == 0xf0 && second < 0x90) || (c == 0xf4 && second > 0x8f))
                    return 0;
            }
            return n < width ? n : 0;
        }
    }
    return 0;
}
}

QString ReceiveFormat::decode(const QByteArray &data, const QString &encoding, QByteArray &tail)
{
    auto bytes = tail.isEmpty() ? data : tail + data;
    auto codec = encoding.toLower();
    /* 非法首字节后仍可开始合法字符，必须由同一次查表决定消费量和余数。 */
    if (codec == "gbk" || codec == "gb2312" || codec == "big5" || codec == "gb18030")
        return SessionStore::decodeText(bytes, codec, &tail);
    auto n = partial(bytes, codec);
    if (codec == "auto" || codec.isEmpty()) {
        const auto prefix = QByteArrayView(bytes).first(bytes.size() - n);
        QStringDecoder utf8(QStringDecoder::Utf8,
                            QStringConverter::Flag::Stateless | QStringConverter::Flag::ConvertInitialBom);
        const QString text = utf8(prefix);
        if (utf8.hasError()) {
            tail.clear();
            return SessionStore::decodeText(bytes, "gbk");
        }
        tail = bytes.right(n);
        return text;
    }
    tail = bytes.right(n);
    return SessionStore::decodeText(bytes.left(bytes.size() - n), codec);
}

QString ReceiveFormat::dump(const QByteArray &data, int width)
{
    if (width != 8 && width != 16 && width != 32 && width != 64)
        width = 16;
    QString output;
    output.reserve(data.size() * 5);
    for (qsizetype i = 0; i < data.size(); i += width) {
        if (i)
            output += '\n';
        const auto chunk = data.mid(i, width);
        const int half = width / 2;
        const auto col = chunk.left(half).toHex(' ') + "  " + chunk.mid(half).toHex(' ');
        output += QString::number(i, 16).rightJustified(8, '0').toUpper() + "  ";
        output += QString::fromLatin1(col.toUpper()).leftJustified(width * 3) + " |";
        for (uchar c : chunk)
            output += QLatin1Char(c >= 32 && c <= 126 ? c : '.');
        output += '|';
    }
    return output;
}

QString ReceiveFormat::numeric(const QByteArray &data, const QString &type, bool big, QByteArray &tail)
{
    const auto bytes = tail.isEmpty() ? data : tail + data;
    const bool sign = type.startsWith('i');
    const bool real = type == "f32";
    const int size = type.endsWith('8') ? 1 : type.endsWith("32") ? 4 : 2;
    const int width = real ? 12 : (size == 1 ? 3 : size == 2 ? 5 : 10) + int(sign);
    const int per = size == 4 ? 8 : 16;
    const qsizetype count = bytes.size() / size;
    tail = bytes.mid(count * size);
    QString out;
    out.reserve(count * (width + 1));
    for (qsizetype i = 0; i < count; ++i) {
        const auto *p = bytes.constData() + i * size;
        const quint32 bits = size == 1 ? quint8(*p)
            : size == 2 ? (big ? qFromBigEndian<quint16>(p) : qFromLittleEndian<quint16>(p))
                        : (big ? qFromBigEndian<quint32>(p) : qFromLittleEndian<quint32>(p));
        QString value;
        if (real) {
            float number;
            std::memcpy(&number, &bits, sizeof(number));
            value = bits == 0x80000000u ? "-0" : QString::number(number, 'g', 6);
        } else if (sign) {
            value = QString::number(size == 1 ? qint8(bits) : size == 2 ? qint16(bits) : qint32(bits));
        } else {
            value = QString::number(bits);
        }
        if (i)
            out += i % per ? ' ' : '\n';
        out += value.rightJustified(width);
    }
    return out;
}
