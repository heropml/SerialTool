/*
 * frames.cpp - 原版二进制字段语法、构造器和分析专用组帧实现。
 */
#include "protocol/frames.h"
#include "session/session_store.h"
#include "session/setting_value.h"
#include <QLocale>
#include <QRegularExpression>
#include <QtEndian>
#include <cmath>
#include <cstring>

namespace Frames {
const QStringList &types()
{
    static const QStringList names{"u8", "i8", "u16le", "u16be", "i16le", "i16be",
                                   "u32le", "u32be", "i32le", "i32be", "f32le", "f32be"};
    return names;
}

bool hexBytes(QString text, QByteArray &result)
{
    text.remove(' ').remove(',');
    static const QRegularExpression invalid("[^0-9A-Fa-f\\s]");
    if (text.contains(invalid))
        return false;
    static const QRegularExpression space("\\s+");
    const auto parts = text.split(space, Qt::SkipEmptyParts);
    for (const auto &part : parts)
        if (part.size() % 2)
            return false;
    result = QByteArray::fromHex(text.toLatin1());
    return true;
}

/**
 * widthOf() - 识别合法字段并计算字节宽度
 * @type: 小写字段类型
 *
 * Return: 非负宽度，-1 为非法类型。
 */
static int widthOf(QString type)
{
    for (const auto &prefix : {"hex", "str"}) {
        if (!type.startsWith(prefix))
            continue;
        static const QRegularExpression sized("^(?:hex|str)[0-9]+$");
        bool ok;
        int width = type.mid(3).toInt(&ok);
        return ok && sized.match(type).hasMatch() ? width : -1;
    }
    if (type.endsWith('x'))
        type.chop(1);
    if (!types().contains(type))
        return -1;
    return type.endsWith('8') ? 1 : type.contains("16") ? 2 : 4;
}

/**
 * pack() - 编码一个有界整数或单精度浮点数
 * @type: 构造器数值类型
 * @text: 十进制或带 0x 前缀的整数、浮点数字符串
 * @result: 成功时覆盖为编码字节
 *
 * Return: 类型和数值都合法时为真。
 */
static bool pack(const QString &type, const QString &text, QByteArray &result)
{
    if (!types().contains(type))
        return false;
    const int width = widthOf(type);
    /* 原版数字字段接受十进制 Unicode 数字。先检查分隔符位置再去除下划线。 */
    QString value;
    for (const auto c : text.trimmed().toUcs4()) {
        if (QChar::isDigit(c))
            value += QChar(ushort('0' + QChar::digitValue(c)));
        else if (c < 128)
            value += QChar(ushort(c));
        else
            return false;
    }
    static const QRegularExpression hex("^[+-]?0[xX]");
    const bool hexadecimal = !type.startsWith('f') && hex.match(value).hasMatch();
    if (value.contains('_')) {
        static const QRegularExpression decimalSep("(?<![0-9])_|_(?![0-9])");
        static const QRegularExpression hexSep("(?<![0-9a-fA-FxX])_|_(?![0-9a-fA-F])");
        if ((hexadecimal ? hexSep : decimalSep).match(value).hasMatch())
            return false;
        value.remove('_');
    }
    bool ok;
    quint32 bits;
    if (type.startsWith('f')) {
        /* 与 struct.pack 一样先解析为双精度，允许极小值舍入为有符号零。 */
        const double number = value.toDouble(&ok);
        if (!ok || (std::isfinite(number) && std::abs(number) >= 0x1.ffffffp127))
            return false;
        const float packed = float(number);
        std::memcpy(&bits, &packed, sizeof(bits));
    } else {
        const qint64 number = value.toLongLong(&ok, hexadecimal ? 16 : 10);
        const bool sign = type.startsWith('i');
        const qint64 bound = qint64(1) << (width * 8 - int(sign));
        if (!ok || number < (sign ? -bound : 0) || number >= bound)
            return false;
        bits = quint32(number);
    }
    result.resize(width);
    for (int i = 0; i < width; ++i)
        result[type.endsWith("be") ? width - 1 - i : i] = char(bits >> (i * 8));
    return true;
}

QString build(const QJsonArray &rows, QByteArray &result, int &errorRow)
{
    result.clear();
    QList<QByteArray> parts;
    qsizetype total = 0;
    const auto fail = [&errorRow](const QString &why) {
        return QString("field %1: %2").arg(errorRow + 1).arg(why);
    };
    for (errorRow = 0; errorRow < rows.size(); ++errorRow) {
        const auto row = rows.at(errorRow).toArray();
        const auto kind = row.at(0).toString();
        const auto type = row.at(1).toVariant().toString();
        const auto text = row.at(2).toVariant().toString();
        QByteArray part;
        if (kind == "num") {
            if (!pack(type, text, part))
                return fail(type + " out of range or invalid");
        } else if (kind == "hex" && type == "hex") {
            if (!hexBytes(text, part))
                return fail("invalid HEX");
        } else if (kind == "ascii" && type == "ascii") {
            for (const auto c : text)
                if (c.unicode() > 127)
                    return fail("invalid ASCII");
            part = text.toLatin1();
        } else if (kind == "length" && (type == "u8" || type == "u16be")) {
            part.resize(widthOf(type));
        } else if (kind == "checksum") {
            if (!total)
                return fail("checksum requires preceding data");
            if (type.toInt() <= 0 || !SessionStore::appendChecksum(part, type.toInt()))
                return fail("invalid checksum");
        } else {
            return fail(kind + ":" + type + " (?)");
        }
        parts.append(part);
        total += part.size();
    }
    QByteArray frame;
    frame.reserve(total);
    for (errorRow = 0; errorRow < parts.size(); ++errorRow) {
        const auto row = rows.at(errorRow).toArray();
        const auto kind = row.at(0).toString();
        const auto type = row.at(1).toVariant().toString();
        auto &part = parts[errorRow];
        if (kind == "checksum") {
            SessionStore::appendChecksum(frame, type.toInt());
            continue;
        }
        if (kind == "length" && !pack(type, QString::number(total - frame.size() - part.size()), part))
            return fail("length overflow");
        frame.append(part);
    }
    errorRow = -1;
    result = std::move(frame);
    return {};
}

QList<Rule> parse(const QString &text, QStringList *invalid)
{
    QList<Rule> rules;
    for (auto line : text.split('\n')) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith('#'))
            continue;
        auto sep = line.indexOf('|');
        Rule rule;
        rule.label = sep < 0 ? QString() : line.left(sep).trimmed();
        bool good = hexBytes(rule.label, rule.header);
        if (rule.label.isEmpty())
            rule.label = "*";
        for (auto part : line.mid(sep + 1).split(',')) {
            part = part.trimmed();
            if (part.isEmpty())
                continue;
            const auto eq = part.indexOf('=');
            QString name = eq < 0 ? QString() : part.left(eq).trimmed();
            const QString body = part.mid(eq + 1).trimmed();
            const auto colon = body.indexOf(':');
            bool ok;
            int offset = body.left(colon).toInt(&ok);
            QString type = body.mid(colon + 1).trimmed().toLower();
            const int size = widthOf(type);
            if (colon < 0 || !ok || offset < 0 || size < 0) {
                good = false;
                break;
            }
            rule.fields.append(Field{name.isEmpty() ? body : name, offset, type, size});
        }
        if (good && !rule.fields.isEmpty())
            rules.append(rule);
        else if (invalid)
            invalid->append(line);
    }
    return rules;
}

/**
 * unsignedValue() - 读取非对齐的 1、2 或 4 字节无符号值
 * @ptr: 至少含 width 个字节的有效内存
 * @width: 字节宽度
 * @big: 大端序时为真
 *
 * Return: 零扩展的数值。
 */
static quint32 unsignedValue(const char *ptr, int width, bool big)
{
    if (width == 1)
        return quint8(*ptr);
    if (width == 2)
        return big ? qFromBigEndian<quint16>(ptr) : qFromLittleEndian<quint16>(ptr);
    return big ? qFromBigEndian<quint32>(ptr) : qFromLittleEndian<quint32>(ptr);
}

/**
 * variableFloat() - 按旧版 Python 浮点变量的规则格式化序列参数
 * @value: 从四字节字段提升为双精度的数值
 *
 * Return: 可往返转换的最短文本，普通整数值保留小数点和一位零。
 */
static QString variableFloat(double value)
{
    if (value == 0)
        return std::signbit(value) ? "-0.0" : "0.0";
    if (!std::isfinite(value))
        return QString::number(value);
    const bool scientific = std::abs(value) < 1e-4 || std::abs(value) >= 1e16;
    auto text = QString::number(value, scientific ? 'e' : 'f', QLocale::FloatingPointShortest);
    if (!scientific && !text.contains('.'))
        text += ".0";
    return text;
}

QString read(const QByteArray &data, const Field &field, bool variable)
{
    const int off = field.offset, width = field.size;
    if (width <= 0 || off < 0 || off > data.size() - width)
        return {};
    QString type = field.type;
    if (type.startsWith("hex"))
        return QString::fromLatin1(data.mid(off, width).toHex(' ').toUpper());
    if (type.startsWith("str")) {
        QString text = QStringLiteral("");
        for (int i = 0; i < width; ++i) {
            const auto byte = quint8(data.at(off + i));
            text += byte < 128 ? QChar(byte) : QChar(QChar::ReplacementCharacter);
        }
        while (text.endsWith(QChar::Null))
            text.chop(1);
        return text;
    }
    if (width != 1 && width != 2 && width != 4)
        return {};
    const bool hex = type.endsWith('x');
    if (hex)
        type.chop(1);
    quint32 bits = unsignedValue(data.constData() + off, width, type.endsWith("be"));
    if (type.startsWith('f')) {
        float value;
        std::memcpy(&value, &bits, sizeof(bits));
        return variable ? variableFloat(value) : QString::number(value, 'g', 6);
    }
    qint64 value = bits;
    if (type.startsWith('i') && bits & (1u << (width * 8 - 1)))
        value -= qint64(1) << (width * 8);
    if (hex)
        return (value < 0 ? "-0x" : "0x") + QString::number(qAbs(value), 16).toUpper();
    return QString::number(value);
}

QString readVariable(const QByteArray &data, int offset, const QString &type)
{
    /* 按原样校验类型，只有合法数值类型可忽略唯一的十六进制显示后缀。 */
    const int width = widthOf(type);
    if (width <= 0)
        return {};
    const auto base = type.endsWith('x') ? type.chopped(1) : type;
    return read(data, Field{{}, offset, base, width}, true);
}

void Stream::configure(const QJsonObject &cfg)
{
    tails.clear();
    udpSources.clear();
    stats.waiting = 0;
    header.clear();
    hexBytes(cfg.value("header").toString(), header);
    const auto get = [&cfg](const char *key, int fallback) {
        bool ok;
        const int number = SettingValue::ruleInt(cfg.value(key).toVariant(), &ok);
        return ok ? qMax(0, number) : fallback;
    };
    on = cfg.value("on").toVariant().toBool();
    udp = cfg.value("udp_stream").toVariant().toBool();
    big = cfg.value("len_be").toVariant().toBool();
    width = get("len_width", 2);
    if (width != 1 && width != 4)
        width = 2;
    offset = get("len_off", 0);
    extra = get("len_extra", 0);
    limit = qBound(16, get("max_frame", 4096), 1024 * 1024);
}

QList<QByteArray> Stream::feed(const QByteArray &data, const QString &protocol, const QString &source)
{
    ++stats.chunks;
    if (!on || header.isEmpty() || (!udp && protocol.startsWith("UDP"))) {
        ++stats.frames;
        stats.waiting = 0;
        return {data};
    }
    const bool datagram = protocol.startsWith("UDP");
    auto &buf = tails[protocol == "TCP Server" || datagram ? source : QString()];
    buf.append(data);
    qsizetype pos = 0;
    const qint64 need = qint64(offset) + width;
    QList<QByteArray> out;
    const auto note = [&](const QString &reason, qsizetype count) {
        stats.reason = reason;
        stats.sample = QString::fromLatin1(buf.mid(pos, qMin<qsizetype>(count, 16)).toHex(' ').toUpper());
    };
    while (pos < buf.size()) {
        qsizetype start = buf.indexOf(header, pos);
        if (start < 0)
            start = qMax(pos, buf.size() - header.size() + 1);
        if (start > pos) {
            note("header_skip", start - pos);
            stats.skipped += start - pos;
            pos = start;
        }
        if (buf.size() - pos < qMax<qint64>(need, header.size()))
            break;
        const qint64 total = qint64(unsignedValue(buf.constData() + pos + offset, width, big)) + extra;
        if (total < qMax<qint64>(need, header.size()) || total > limit) {
            if (total > limit) {
                ++stats.oversize;
                note("oversize", need);
            } else {
                ++stats.bad;
                note("bad_length", need);
            }
            ++pos;
            continue;
        }
        if (total > buf.size() - pos)
            break;
        out.append(buf.mid(pos, total));
        pos += total;
    }
    /* 未收齐的合法帧最多保留配置上限。畸形长度偏移仍受旧的残片上限约束。 */
    const auto cap = need <= limit && header.size() <= limit ? qMax(8192, limit) : 8192;
    if (buf.size() - pos > cap) {
        const auto skipped = buf.size() - pos - 512;
        note("header_skip", skipped);
        stats.skipped += skipped;
        pos += skipped;
    }
    if (pos)
        buf = buf.mid(pos);
    stats.waiting = buf.size();
    if (datagram) {
        udpSources.removeOne(source);
        if (buf.isEmpty()) {
            tails.remove(source);
        } else {
            udpSources.append(source);
            /* UDP 无断连信号。限制未完成报文的来源数，避免临时端口长期累积。 */
            if (udpSources.size() > 64)
                stats.skipped += tails.take(udpSources.takeFirst()).size();
        }
    }
    stats.frames += out.size();
    return out;
}
}
