/*
 * registers.cpp - 设备表规范化、扫描合并、响应解码与 CSV 交换。
 */
#include "project/registers.h"
#include "modbus/modbus_codec.h"
#include <QDateTime>
#include <QFile>
#include <QSaveFile>
#include <QSet>
#include <QtEndian>
#include <cmath>
#include <cstring>

namespace Registers {
namespace {
const QStringList fields{"enabled","name","slave","function","address","addr_base","display_address",
    "type","order","bit","bitfields","scale","offset","unit","warn_lo","warn_hi","alarm_lo","alarm_hi"};

/**
 * width() - 计算一个量占用的寄存器数
 * @type: 规范化类型
 *
 * Return: 1、2 或 4。
 */
int width(const QString &type)
{
    return type.endsWith("64") ? 4 : type.endsWith("32") ? 2 : 1;
}

/**
 * identity() - 将从机号、功能码、协议地址打包为同一标识
 * @record: 规范化定义
 *
 * Return: 对应的无符号 32 位值。
 */
quint32 identity(const QVariantMap &record)
{
    return (record.value("slave").toUInt() << 24) | (record.value("function").toUInt() << 16)
           | record.value("address").toUInt();
}

/**
 * unpack() - 从重排后的原码读取有限数值
 * @raw: 按定义重排的无符号原码
 * @first: 首个寄存器，bit 类型始终基于未重排的值
 * @rec: 规范化定义
 *
 * Return: 乘以倍率、加上偏移后的工程量。
 */
double unpack(quint64 raw, quint16 first, const QVariantMap &rec)
{
    auto type = rec.value("type").toString();
    double value = double(raw);
    if (type == "bit")
        value = (first >> rec.value("bit").toInt()) & 1;
    else if (type == "f64")
        std::memcpy(&value, &raw, sizeof(value));
    else if (type == "f32") {
        float single;
        quint32 bits = quint32(raw);
        std::memcpy(&single, &bits, sizeof(single));
        value = single;
    } else if (type.startsWith('i')) {
        const int shift = 64 - 16 * width(type);
        value = double(qint64(raw << shift) >> shift);
    }
    return value * rec.value("scale").toDouble() + rec.value("offset").toDouble();
}
}

QVariantMap normalize(const QVariantMap &input)
{
    auto integer = [&](const QString &key, int fallback, int low, int high) {
        bool ok;
        const int n = Modbus::parseInteger(input.value(key).toString(), &ok);
        return ok && n >= low && n <= high ? n : fallback;
    };
    auto type = input.value("type").toString().toLower();
    if (!types.contains(type))
        type = "u16";
    auto order = input.value("order").toString().toUpper();
    const int bytes = width(type) * 2;
    if (!orders.contains(order) || order.size() != bytes)
        order = QString("ABCDEFGH").left(bytes);
    const int base = integer("addr_base", 0, INT_MIN, INT_MAX);
    const int delta = base == 1 ? 1 : 0;
    const int addr = input.value("address").toString().isEmpty()
        ? integer("display_address", delta, delta, 65535 + delta) - delta
        : integer("address", 0, 0, 65535);
    auto name = input.value("name").toString().left(80);
    const auto flag = input.value("enabled", true);
    const auto enabled = flag.toString().trimmed().toLower();
    QVariantMap result{{"type", type}, {"order", order}, {"address", addr}, {"addr_base", base},
        {"display_address", qint64(addr) + base}, {"slave", integer("slave", 1, 0, 255)},
        {"function", integer("function", 3, 3, 4)}, {"bit", integer("bit", 0, 0, 15)},
        {"name", name.isEmpty() ? QString("R%1").arg(addr) : name},
        {"unit", input.value("unit").toString().left(32)},
        {"enabled", flag.isNull() || !QStringList{"", "0", "false", "off", "no"}.contains(enabled)},
        {"bitfields", input.value("bitfields").toString().left(200)}};
    for (const auto &key : QStringList{"scale","offset","warn_lo","warn_hi","alarm_lo","alarm_hi"}) {
        bool ok;
        const double val = input.value(key).toDouble(&ok);
        result[key] = ok && std::isfinite(val) ? QVariant(val)
                    : key == "scale" ? QVariant(1.) : key == "offset" ? QVariant(0.) : QVariant();
    }
    return result;
}

bool validRead(const QString &slave, const QString &display, int base, int quantity)
{
    bool ok;
    const int unit = Modbus::parseInteger(slave, &ok);
    if (!ok || unit < 0 || unit > 255 || (base != 0 && base != 1) || quantity < 1 || quantity > 125)
        return false;
    const int start = Modbus::parseInteger(display, &ok);
    return ok && start >= base && start <= 65536 + base - quantity;
}

QVariantList merge(const QVariantList &before, const QVariantList &found)
{
    QVariantList rows;
    QHash<quint32, int> index;
    for (auto *source : {&before, &found}) {
        for (const auto &item : *source) {
            auto rec = normalize(item.toMap());
            const auto key = identity(rec);
            if (!index.contains(key)) {
                if (rows.size() >= 2000)
                    continue;
                index.insert(key, int(rows.size()));
                rows.append(rec);
            } else if (source == &found) {
                auto old = rows.at(index[key]).toMap();
                old["name"] = rec.value("name");
                rows[index[key]] = old;
            }
        }
    }
    return rows;
}

QStringList migrate(const QVariantList &before, const QVariantList &after, const QStringList &tags)
{
    QMultiHash<QString, quint32> old;
    QMultiHash<quint32, QString> changed;
    for (const auto &r : before)
        old.insert(r.toMap().value("name").toString(), identity(r.toMap()));
    for (const auto &r : after)
        changed.insert(identity(r.toMap()), r.toMap().value("name").toString());
    QStringList out;
    for (const auto &tag : tags) {
        if (old.count(tag) == 1) {
            const auto key = old.value(tag);
            if (!changed.contains(key))
                continue;
            if (changed.count(key) == 1) {
                out.append(changed.value(key));
                continue;
            }
        }
        out.append(tag);
    }
    out.removeDuplicates();
    out.sort();
    return out;
}

QVariantList samples(const QVariantList &definitions, const QVariantMap &response)
{
    const auto regs = response.value("regs").toList();
    const int fc = response.value("func").toInt();
    const auto timestamp = QDateTime::currentMSecsSinceEpoch() / 1000.;
    QVariantList out;
    for (const auto &row : definitions) {
        const auto rec = row.toMap();
        const int pos = rec.value("address").toInt() - response.value("addr").toInt();
        const int n = width(rec.value("type").toString());
        if (!rec.value("enabled").toBool() || rec.value("slave").toInt() != response.value("unit").toInt()
            || rec.value("function").toInt() != (fc == 0x17 ? 3 : fc) || pos < 0 || pos + n > regs.size())
            continue;
        QByteArray raw;
        QStringList words;
        for (int i = 0; i < n; ++i) {
            const auto word = quint16(regs.at(pos + i).toUInt());
            raw += char(word >> 8);
            raw += char(word);
            words << QString("%1").arg(word, 4, 16, QChar('0')).toUpper();
        }
        quint64 packed = 0;
        for (const auto c : rec.value("order").toString())
            packed = (packed << 8) | quint8(raw.at(c.unicode() - 'A'));
        const auto value = unpack(packed, quint16(regs.at(pos).toUInt()), rec);
        if (!std::isfinite(value))
            continue;
        QString level;
        for (const auto &s : QStringList{"alarm", "warn"}) {
            const auto lo = rec.value(s + "_lo"), hi = rec.value(s + "_hi");
            if ((!lo.isNull() && value <= lo.toDouble()) || (!hi.isNull() && value >= hi.toDouble())) {
                level = s;
                break;
            }
        }
        const auto tag = rec.value("name").toString();
        QVariantMap sample{{"tag", tag}, {"timestamp", timestamp}, {"source", "modbus"},
            {"value", value}, {"level", level}, {"raw", words.join(' ')}};
        for (auto key : {"slave","function","address","display_address","unit"})
            sample[key] = rec.value(key);
        out.append(sample);
        sample["unit"] = sample["level"] = "";
        QHash<QString, qsizetype> bitRows;
        quint64 taken = 0;
        int count = 0;
        for (const auto &part : rec.value("bitfields").toString().replace(';', ',').split(',')) {
            const auto parts = part.split(':');
            bool a, b;
            const int offset = Modbus::parseInteger(parts.value(0), &a, true);
            const int bits = Modbus::parseInteger(parts.value(1), &b, true);
            if (!a || !b || offset < 0 || offset > 63 || bits < 1 || bits > 64 - offset)
                continue;
            const auto mask = (~quint64(0) >> (64 - bits)) << offset;
            if (taken & mask)
                continue;
            taken |= mask;
            const auto name = parts.value(2).trimmed().left(40);
            const auto key = tag + "." + (name.isEmpty() ? QString("b%1").arg(offset) : name);
            sample["tag"] = key;
            sample["value"] = (packed & mask) >> offset;
            /* 原版字典按首次出现顺序输出同名位域的最后一个值，仅在本寄存器内去重。 */
            const auto previous = bitRows.constFind(key);
            if (previous == bitRows.cend()) {
                bitRows.insert(key, out.size());
                out.append(sample);
            } else {
                out[previous.value()] = sample;
            }
            if (++count == 32)
                break;
        }
    }
    return out;
}

QString readCsv(const QString &path, QVariantList &rows)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return file.errorString();
    const auto bytes = file.read((16 << 20) + 1);
    if (file.error() != QFile::NoError)
        return file.errorString();
    if (bytes.size() > (16 << 20) || !bytes.isValidUtf8())
        return "Invalid UTF-8 CSV or file exceeds 16 MiB";
    auto text = QString::fromUtf8(bytes);
    text += '\n';
    QStringList header, line;
    QVariantList next;
    QString field;
    bool quoted = false;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const auto c = text.at(i);
        if (c == '"') {
            if (quoted && text.at(i + 1) == '"') {
                field += '"';
                ++i;
            } else if (quoted || field.isEmpty()) {
                quoted = !quoted;
            } else {
                field += c;
            }
        } else if (!quoted && (c == '\r' || c == '\n' || c == ',')) {
            line.append(field);
            field.clear();
            if (line.size() > 256)
                return "Too many CSV columns";
            if (c == ',')
                continue;
            if (line.size() > 1 || !line.first().isEmpty()) {
                if (header.isEmpty()) {
                    header = line;
                    if (!header.contains("address") && !header.contains("display_address"))
                        return "CSV requires address or display_address";
                } else {
                    if (next.size() >= 2000)
                        return "CSV exceeds 2000 registers";
                    QVariantMap rec;
                    for (qsizetype j = 0; j < qMin(header.size(), line.size()); ++j)
                        rec[header.at(j)] = line.at(j);
                    /* 导入时不能把缺失或越界的地址默认为寄存器 0。 */
                    const bool display = rec.value("address").toString().isEmpty();
                    const auto address = rec.value(display ? "display_address" : "address")
                                             .toString().trimmed().toLower();
                    bool ok = false;
                    const int value = Modbus::parseInteger(address, &ok);
                    const auto normalized = normalize(rec);
                    const int base = display && normalized.value("addr_base").toInt() == 1 ? 1 : 0;
                    if (!ok || value < base || value > 65535 + base)
                        return QString("Invalid register address in CSV record %1").arg(next.size() + 1);
                    next.append(normalized);
                }
            }
            line.clear();
        } else {
            field += c;
        }
    }
    if (quoted || header.isEmpty() || next.isEmpty())
        return "Invalid or empty CSV";
    rows = next;
    return {};
}

QString writeCsv(const QString &path, const QVariantList &rows)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return file.errorString();
    QByteArray data = "\xef\xbb\xbf" + fields.join(',').toUtf8() + "\r\n";
    for (const auto &row : rows) {
        const auto rec = row.toMap();
        QStringList line;
        for (const auto &key : fields) {
            QString s = rec.value(key).toString();
            if (key == "enabled")
                s = rec.value(key).toBool() ? "True" : "False";
            if (s.contains(',') || s.contains('"') || s.contains('\n') || s.contains('\r'))
                s = '"' + s.replace("\"", "\"\"") + '"';
            line.append(s);
        }
        data += line.join(',').toUtf8() + "\r\n";
    }
    if (file.write(data) != data.size() || !file.commit())
        return file.errorString();
    return {};
}
}
