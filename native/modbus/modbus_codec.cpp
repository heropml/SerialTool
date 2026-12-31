/*
 * modbus_codec.cpp - 原版 Modbus RTU、ASCII、TCP 报文与多从机数据模型。
 *
 * 内部报文统一为站号加 PDU，切帧和响应匹配保留线路原始字节。
 */
#include "modbus/modbus_codec.h"
#include <QCryptographicHash>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <random>
#include <utility>

Q_DECLARE_METATYPE(std::mt19937)

namespace Modbus {

int parseInteger(QString text, bool *ok, bool bitfield)
{
    text = text.trimmed().toLower();
    *ok = false;
    static const QRegularExpression valid(
        R"(\A(?:[+-]?[0-9]+(?:_[0-9]+)*|0x_?[0-9a-f]+(?:_[0-9a-f]+)*|0o_?[0-7]+(?:_[0-7]+)*|0b_?[01]+(?:_[01]+)*)\z)");
    if (!valid.match(text).hasMatch())
        return 0;
    text.remove('_');
    const int base = text.startsWith("0x") ? 16 : text.startsWith("0o") ? 8 : text.startsWith("0b") ? 2 : 10;
    if (base != 10)
        text.remove(0, 2);
    const int result = text.toInt(ok, base);
    const int sign = text.startsWith('+') || text.startsWith('-') ? 1 : 0;
    if (bitfield && base == 10 && result && text.at(sign) == '0') {
        *ok = false;
        return 0;
    }
    return result;
}

QByteArray serverId(const QVariant &value)
{
    if (value.typeId() != QMetaType::QVariantList)
        return value.toByteArray().left(250);
    QByteArray bytes;
    const auto items = value.toList();
    for (const auto &item : items) {
        bool ok;
        const int byte = item.toString().toInt(&ok);
        if (!ok || byte < 0 || byte > 255)
            return {};
        if (bytes.size() < 250)
            bytes += char(byte);
    }
    return bytes;
}

namespace {

/**
 * byte() - 取一个无符号字节
 * @data: 已确认长度的字节视图
 * @i: 零基偏移
 *
 * Return: 0 至 255。
 */
int byte(QByteArrayView data, int i)
{
    return quint8(data[i]);
}

/**
 * word() - 取一个大端字
 * @data: 已确认长度的报文视图
 * @i: 两字节字段起始偏移
 *
 * Return: 0 至 65535。
 */
int word(QByteArrayView data, int i)
{
    return qFromBigEndian<quint16>(data.data() + i);
}

/**
 * append() - 以大端顺序写入两字节
 * @out: 追加到此字节数组
 * @value: 已验证的无符号 16 位值
 */
void append(QByteArray &out, int value)
{
    out += char(value >> 8);
    out += char(value);
}

/**
 * advance() - 把一个字节计入 RTU 校验
 * @crc: 当前校验值，初始为 0xffff
 * @b: 待计入的字节
 *
 * Return: 更新后的校验值。
 */
quint16 advance(quint16 crc, quint8 b)
{
    crc ^= b;
    for (int i = 0; i < 8; ++i)
        crc = quint16((crc >> 1) ^ ((crc & 1) ? 0xa001 : 0));
    return crc;
}

/**
 * checksum() - 计算 Modbus CRC16
 * @bytes: 参与计算的连续字节
 *
 * Return: 数值形式的 CRC，含正确尾校验的完整帧返回零。
 */
quint16 checksum(QByteArrayView bytes)
{
    quint16 crc = 0xffff;
    for (auto b : bytes)
        crc = advance(crc, quint8(b));
    return crc;
}

/**
 * wrap() - 追加校验或构造 MBAP
 * @body: 含站号的 PDU 副本
 * @variant: 已验证的传输类型
 * @tid: TCP 事务号
 *
 * Return: 带线路封装的完整字节。
 */
QByteArray wrap(QByteArray body, const QString &variant, int tid)
{
    if (variant == "tcp") {
        QByteArray header;
        append(header, tid);
        append(header, 0);
        append(header, int(body.size()));
        return header + body;
    }
    if (variant == "ascii") {
        quint8 lrc = 0;
        for (auto b : body)
            lrc -= quint8(b);
        body += char(lrc);
        return ":" + body.toHex().toUpper() + "\r\n";
    }
    const auto crc = checksum(body);
    body += char(crc);
    body += char(crc >> 8);
    return body;
}

/**
 * unwrap() - 检查线路长度与校验
 * @raw: 一条完整的线路报文
 * @variant: 传输类型
 *
 * Return: 站号和 PDU，非法时为空。
 */
QByteArray unwrap(const QByteArray &raw, const QString &variant)
{
    if (variant == "tcp") {
        if (raw.size() < 8 || raw.size() > 260 || word(raw, 2) || word(raw, 4) + 6 != raw.size())
            return {};
        return raw.mid(6);
    }
    if (variant == "ascii") {
        if (raw.size() < 7 || raw.size() > 513 || !raw.startsWith(':'))
            return {};
        auto hex = raw.mid(1);
        while (hex.endsWith('\r') || hex.endsWith('\n'))
            hex.chop(1);
        const auto bytes = QByteArray::fromHex(hex);
        if (bytes.size() < 3 || bytes.size() > 255 || bytes.toHex() != hex.toLower())
            return {};
        quint8 sum = 0;
        for (auto b : bytes)
            sum += quint8(b);
        return sum == 0 ? bytes.chopped(1) : QByteArray();
    }
    if (variant == "rtu" && raw.size() >= 4 && raw.size() <= 256 && checksum(raw) == 0)
        return raw.chopped(2);
    return {};
}

/**
 * number() - 严格转换用户字段，前导零仍按十进制读取
 * @value: 数字或含 0x、0o、0b 可选前缀的文本
 * @max: 最大允许值，最小为零
 *
 * Return: 合法整数，空值、越界或非整数返回 -1。
 */
int number(const QVariant &value, int max = 65535)
{
    if (!value.isValid() || value.isNull())
        return -1;
    if (value.typeId() == QMetaType::Bool)
        return int(value.toBool());
    if (value.typeId() != QMetaType::QString) {
        bool converted;
        const double result = value.toDouble(&converted);
        return converted && result >= 0 && result <= max && result == std::trunc(result) ? int(result) : -1;
    }
    bool ok;
    const auto result = parseInteger(value.toString(), &ok);
    return ok && result >= 0 && result <= max ? result : -1;
}

/**
 * writeValues() - 按值拆分旧表的多写字符串，数组中的每一项固定占一个位置
 * @rule: FC15、FC16 或 FC23 轮询行
 * @fc: 十进制功能码
 *
 * Return: 按目标地址排序的整数列表，非法单元保留 -1 使整组不可发送。
 */
QVariantList writeValues(const QVariantMap &rule, int fc)
{
    auto input = rule.value("wvals");
    if (!rule.contains("wvals") && !rule.contains("wval") && fc == 23) {
        input = rule.value("rw").toMap().value("write_vals");
    } else if (!rule.contains("wvals")) {
        const auto scalar = rule.value("wval");
        input = scalar;
        if (!scalar.isNull() && scalar.typeId() != QMetaType::QString
            && !scalar.canConvert<QVariantList>())
            input = QVariantList{scalar};
    } else if ((input.isNull() || (input.typeId() == QMetaType::QString && input.toString().isEmpty())
                || (input.typeId() == QMetaType::QVariantList && input.toList().isEmpty()))
               && rule.value("wval").typeId() == QMetaType::QString) {
        /* 兼容旧表的文本编辑值。显式空数组不得启用隐藏的数字默认值。 */
        input = rule.value("wval");
    }
    QVariantList values;
    if (input.typeId() == QMetaType::QString) {
        const auto words = input.toString().replace(',', ' ').simplified().split(' ', Qt::SkipEmptyParts);
        for (const auto &word : words)
            values.append(word);
    } else {
        values = input.toList();
    }
    for (auto &value : values)
        value = number(value, fc == 15 ? 1 : 65535);
    return values;
}

/**
 * writeAddress() - 读取 FC23 顶层或嵌套写地址
 * @rule: 原始或已规范化的读写行
 *
 * Return: 两处均未指定才沿用读地址，显式无效值返回 -1。
 */
int writeAddress(const QVariantMap &rule)
{
    const auto rw = rule.value("rw").toMap();
    auto address = rule.value("write_addr");
    if (address.isNull() && rw.contains("write_addr"))
        address = rw.value("write_addr");
    if (!rule.contains("write_addr") && !rw.contains("write_addr"))
        address = rule.value("addr", rw.value("read_addr", 0));
    return number(address);
}

/**
 * pollPair() - 读取掩码写或设备标识的专用字段，兼容旧表中的冒号分隔值
 * @rule: 轮询行，任一专用键存在时均不再解析旧值
 * @fc: 十进制功能码 22 或 43
 *
 * Return: 两个整数，非法项以 -1 标记，重复加载也不会回退到有效默认值。
 */
QPair<int, int> pollPair(const QVariantMap &rule, int fc)
{
    const bool mask = fc == 22;
    const QString first = mask ? "and_mask" : "read_code";
    const QString second = mask ? "or_mask" : "object_id";
    const int maximum = mask ? 65535 : 255;
    const int initial = mask ? 65535 : 1;
    const auto field = [maximum](const QVariant &value, int fallback) {
        if (value.typeId() == QMetaType::QString && value.toString().isEmpty())
            return fallback;
        return number(value, maximum);
    };
    if (rule.contains(first) || rule.contains(second))
        return {field(rule.value(first, initial), initial), field(rule.value(second, 0), 0)};
    const auto raw = rule.value("wval", mask ? QVariant(0) : rule.value("qty", 1));
    if (raw.isNull())
        return {-1, -1};
    const auto text = raw.toString().trimmed();
    const auto colon = text.indexOf(':');
    if (colon < 0)
        return mask ? qMakePair(initial, field(raw, 0)) : qMakePair(field(raw, initial), 0);
    return {field(text.left(colon).trimmed(), initial), field(text.mid(colon + 1).trimmed(), 0)};
}

/**
 * normalizeAddresses() - 将单个从站的四张稀疏表按十进制地址和旧版初值规则转换
 * @device: 待就地更新的从站配置，不遍历子站
 */
void normalizeAddresses(QVariantMap &device)
{
    for (const auto *space : {"coils", "discrete", "holding", "input"}) {
        if (!device.contains(space))
            continue;
        const auto source = device.value(space).toMap();
        const bool bit = QByteArrayView(space) == "coils" || QByteArrayView(space) == "discrete";
        QVariantMap cells;
        for (auto it = source.cbegin(); it != source.cend(); ++it) {
            bool ok;
            const auto address = it.key().toInt(&ok, 10);
            if (!ok || address < 0 || address > 65535)
                continue;
            const auto key = QString::number(address);
            const auto &value = it.value();
            if (bit) {
                /* 兼容非零数值，显式关闭和未知文本不能因字符串非空而置位。 */
                if (value.typeId() == QMetaType::QString) {
                    const auto text = value.toString().trimmed().toLower();
                    const auto n = text.toLongLong(&ok);
                    cells[key] = ok ? n != 0 : text == "true" || text == "on" || text == "yes";
                } else {
                    cells[key] = value.toDouble() != 0;
                }
            } else if (value.typeId() == QMetaType::Double) {
                const double initial = value.toDouble();
                if (std::isfinite(initial))
                    cells[key] = int(std::fmod(std::trunc(initial), 65536.)) & 65535;
            } else {
                const auto initial = value.toLongLong(&ok);
                if (ok)
                    cells[key] = int(initial & 65535);
            }
        }
        device[space] = cells;
    }
}

/**
 * canBroadcast() - 识别可广播的纯写功能码
 * @fc: 请求功能码
 *
 * Return: 允许串行广播时为真。
 */
bool canBroadcast(int fc)
{
    return fc == 5 || fc == 6 || fc == 15 || fc == 16 || fc == 22;
}

/**
 * frameSize() - 根据报文头推断 RTU 帧长度
 * @data: 至少两字节的候选帧
 * @response: 主站等待响应时为真
 *
 * Return: 正值含 CRC，零表示帧头不全，负值表示未知功能或格式不合法。
 */
int frameSize(QByteArrayView data, bool response)
{
    const int fc = byte(data, 1);
    if (response) {
        if (fc & 0x80)
            return 5;
        if ((fc >= 1 && fc <= 4) || fc == 17 || fc == 23)
            return data.size() >= 3 ? 5 + byte(data, 2) : 0;
        if (fc == 43) {
            if (data.size() < 8)
                return 0;
            int off = 8;
            for (int i = 0; i < byte(data, 7); ++i) {
                if (off + 2 > data.size())
                    return 0;
                off += 2 + byte(data, off + 1);
                if (off > 254)
                    return -1;
            }
            return off + 2;
        }
        return fc == 22 ? 10 : 8;
    }
    if ((fc >= 1 && fc <= 6) || fc == 8)
        return 8;
    if (fc == 11 || fc == 17)
        return 4;
    if (fc == 22)
        return 10;
    if (fc == 43)
        return 7;
    if (fc == 15 || fc == 16)
        return data.size() >= 7 ? 9 + byte(data, 6) : 0;
    if (fc == 23)
        return data.size() >= 11 ? 13 + byte(data, 10) : 0;
    return -1;
}

/**
 * blindSize() - 为未知功能码或变长诊断请求寻找校验正确的帧尾
 * @data: 从候选帧首字节起的视图，最多检查 256 字节
 * @loopback: 流中诊断子功能零至少含一个数据字，空回环由上层确认帧间隔
 *
 * Return: 校验通过的报文长度，未找到返回零。
 */
int blindSize(QByteArrayView data, bool loopback)
{
    quint16 crc = 0xffff;
    for (int i = 0; i < qMin<qsizetype>(256, data.size()); ++i) {
        crc = advance(crc, quint8(data[i]));
        if (i >= 3 && !crc && (!loopback || (i >= 7 && (i & 1))))
            return i + 1;
    }
    return 0;
}

/**
 * trustedPrefix() - 识别必须完整保留的多写请求头，防止把数据区误作另一条请求
 * @data: 至少四字节的待收全 RTU 请求
 *
 * Return: 头部未收全或数量与字节计数一致时返回真。
 */
bool trustedPrefix(QByteArrayView data)
{
    const int fc = byte(data, 1);
    if (fc == 15 || fc == 16) {
        if (data.size() < 7)
            return true;
        const int n = word(data, 4);
        return n > 0 && n <= (fc == 15 ? 1968 : 123)
            && byte(data, 6) == (fc == 15 ? (n + 7) / 8 : 2 * n);
    }
    if (fc == 23) {
        if (data.size() < 11)
            return true;
        const int read = word(data, 4), write = word(data, 8);
        return read > 0 && read <= 125 && write > 0 && write <= 121 && byte(data, 10) == write * 2;
    }
    return false;
}

}

QVariantMap normalizePoll(QVariantMap rule)
{
    const auto flag = rule.value("enabled", true);
    const auto text = flag.toString().trimmed().toLower();
    rule["enabled"] = flag.isNull() || (!text.isEmpty() && text != "0" && text != "false"
                                       && text != "off" && text != "no");
    if (rule.contains("draft_qty"))
        return rule;
    if (number(rule.value("func"), 255) == 23) {
        const auto rw = rule.value("rw").toMap();
        if (!rule.contains("addr") && rw.contains("read_addr"))
            rule["addr"] = rw.value("read_addr");
        if (!rule.contains("qty") && rw.contains("read_qty"))
            rule["qty"] = rw.value("read_qty");
    }
    /* 调度、广播判断及设备采样读取同一份整数快照，不能再按十进制二次解释。 */
    for (const auto *key : {"unit", "addr", "qty", "period"}) {
        if (!rule.contains(key))
            continue;
        const auto value = number(rule.value(key), INT_MAX);
        if (value >= 0)
            rule[key] = value;
    }
    /* QVariant::toInt() 会把 5.9 和 15.9 舍入到写入功能码。旧版对非法功能码使用 FC03。 */
    int fc = number(rule.value("func", 3), 255);
    if (!(fc >= 1 && fc <= 6) && fc != 8 && fc != 11 && fc != 15 && fc != 16
        && fc != 17 && fc != 22 && fc != 23 && fc != 43)
        fc = 3;
    rule["func"] = fc;
    if (!rule.contains("unit"))
        rule["unit"] = 1;
    if ((fc <= 4 || fc == 23) && !rule.contains("qty"))
        rule["qty"] = 1;
    if (fc == 15 || fc == 16 || fc == 23) {
        auto values = writeValues(rule, fc);
        /* 保留无效元素的位置，避免保存内部错误码或移位后写错寄存器。 */
        for (auto &value : values)
            if (value.toInt() < 0)
                value = QVariant();
        rule["wvals"] = values;
        rule.remove("wval");
        if (fc == 23)
            rule["write_addr"] = writeAddress(rule);
    }
    if (fc == 8) {
        const auto sub = rule.value("diag_sub", 0);
        rule["diag_sub"] = sub.typeId() == QMetaType::QString && sub.toString().isEmpty() ? 0 : number(sub);
        const int data = number(rule.value("wval", rule.value("diag_data", 0)));
        rule["diag_data"] = data;
        rule["wval"] = data;
    }
    if (fc == 22 || fc == 43) {
        const auto pair = pollPair(rule, fc);
        rule[fc == 22 ? "and_mask" : "read_code"] = fc == 43 && !pair.first ? 1 : pair.first;
        rule[fc == 22 ? "or_mask" : "object_id"] = pair.second;
    }
    return rule;
}

QVariantMap normalizeSlave(QVariantMap config)
{
    normalizeAddresses(config);
    if (config.contains("slaves")) {
        auto entries = config.value("slaves").toList();
        for (auto &entry : entries) {
            if (!entry.canConvert<QVariantMap>())
                continue;
            auto device = entry.toMap();
            normalizeAddresses(device);
            entry = device;
        }
        config["slaves"] = entries;
    }
    return config;
}

QByteArray request(const QVariantMap &rule, const QString &variant, quint16 tid, QString *error)
{
    if (error)
        *error = "mbm_st_badparam";
    const int unit = number(rule.value("unit", 1), variant == "tcp" ? 255 : 247);
    const int fc = number(rule.value("func"), 255);
    const auto rw = fc == 23 ? rule.value("rw").toMap() : QVariantMap{};
    const int addr = number(rule.value("addr", rw.value("read_addr", 0)));
    const int qty = number(rule.value("qty", rw.value("read_qty", 1)));
    if (rule.contains("draft_qty") || unit < 0 || fc < 0 || addr < 0 || number(rule.value("period", 0), INT_MAX) < 0
        || (variant != "tcp" && variant != "rtu" && variant != "ascii"))
        return {};
    if (!unit && variant != "tcp" && !canBroadcast(fc)) {
        if (error)
            *error = "mbm_st_broadcast_nowrite";
        return {};
    }
    QByteArray body;
    body += char(unit);
    body += char(fc);
    if ((fc >= 1 && fc <= 4) || fc == 23) {
        if (qty < 1 || qty > (fc < 3 ? 2000 : 125) || addr + qty > 65536)
            return {};
        append(body, addr);
        append(body, qty);
    }
    if (fc == 5 || fc == 6) {
        const int val = number(rule.value("wval"), fc == 5 ? 1 : 65535);
        if (val < 0) {
            if (error)
                *error = "mbm_st_noval";
            return {};
        }
        append(body, addr);
        append(body, fc == 5 ? val * 0xff00 : val);
    } else if (fc == 15 || fc == 16 || fc == 23) {
        const int start = fc == 23 ? writeAddress(rule) : addr;
        const auto vals = writeValues(rule, fc);
        const int limit = fc == 15 ? 1968 : fc == 16 ? 123 : 121;
        if (start < 0 || start + vals.size() > 65536)
            return {};
        if (error)
            *error = "mbm_st_noval";
        if (vals.isEmpty() || vals.size() > limit)
            return {};
        append(body, start);
        append(body, int(vals.size()));
        QByteArray packed;
        if (fc == 15)
            packed.fill(0, (vals.size() + 7) / 8);
        for (int i = 0; i < vals.size(); ++i) {
            const auto val = vals.at(i).toInt();
            if (val < 0)
                return {};
            if (fc == 15)
                packed[i / 8] |= char(val << (i % 8));
            else
                append(packed, val);
        }
        body += char(packed.size());
        body += packed;
    } else if (fc == 8) {
        const int a = number(rule.value("diag_sub", 0));
        const int b = number(rule.value("diag_data", rule.value("wval", 0)));
        if (a < 0 || b < 0)
            return {};
        append(body, a);
        append(body, b);
    } else if (fc == 22 || fc == 43) {
        const auto [first, second] = pollPair(rule, fc);
        if (first < 0 || second < 0)
            return {};
        if (fc == 22) {
            append(body, addr);
            append(body, first);
            append(body, second);
        } else {
            if (number(rule.value("mei", 14)) != 14)
                return {};
            body += char(14);
            body += char(first ? first : 1);
            body += char(second);
        }
    } else if ((fc < 1 || fc > 4) && fc != 11 && fc != 17) {
        return {};
    }
    if (error)
        error->clear();
    return wrap(body, variant, tid);
}

QByteArray take(QByteArray &buffer, const QString &variant, const QByteArray &sent)
{
    const bool master = !sent.isEmpty();
    const auto expected = unwrap(sent, variant);
    if (master && expected.isEmpty())
        return {};
    if (variant == "ascii") {
        while (!buffer.isEmpty()) {
            const auto end = buffer.indexOf('\n');
            if (end < 0) {
                const auto start = buffer.lastIndexOf(':');
                if (start < 0 || buffer.size() - start > 512)
                    buffer.clear();
                else
                    buffer.remove(0, start);
                break;
            }
            const auto start = buffer.lastIndexOf(':', end);
            const auto frame = start < 0 ? QByteArray() : buffer.mid(start, end - start + 1);
            buffer.remove(0, end + 1);
            if (!unwrap(frame, variant).isEmpty())
                return frame;
        }
        return {};
    }
    const bool tcp = variant == "tcp";
    const int minimum = tcp ? 6 : 4;
    const auto bytes = QByteArrayView(buffer);
    qsizetype keep = bytes.size();
    for (qsizetype pos = 0; pos + minimum <= bytes.size(); ++pos) {
        const auto part = bytes.sliced(pos);
        int n;
        if (tcp) {
            if (word(part, 2) || word(part, 4) < 2 || word(part, 4) > 254)
                continue;
            n = 6 + word(part, 4);
            if (part.size() < n) {
                keep = qMin(keep, pos);
                if (!master || word(part, 0) == word(sent, 0))
                    break;
                continue;
            }
        } else {
            const auto fc = byte(part, 1);
            if (master && (part[0] != expected[0] || (fc & 0x7f) != byte(expected, 1)))
                continue;
            n = frameSize(part, master);
            if (!master && n < 0) {
                if (pos > 512)
                    continue;
                n = blindSize(part, false);
            } else if (!master && fc == 8 && (part.size() < 8 || checksum(part.first(8)))) {
                if (!word(part, 2))
                    n = blindSize(part, true);
                else if (part.size() >= 6 && !checksum(part.first(6)))
                    n = 6;
            }
            if (n > 256)
                continue;
            if (!n || n > part.size()) {
                keep = qMin(keep, pos);
                if (!master && pos == 0 && trustedPrefix(part))
                    break;
                continue;
            }
            if (n < 0 || checksum(part.first(n)))
                continue;
        }
        auto frame = buffer.mid(pos, n);
        buffer.remove(0, pos + n);
        return frame;
    }
    buffer.remove(0, qMin(keep, qMax<qsizetype>(0, bytes.size() - minimum + 1)));
    return {};
}

QVariantMap response(const QByteArray &sent, const QByteArray &received, const QString &variant)
{
    const auto tx = unwrap(sent, variant);
    const auto rx = unwrap(received, variant);
    if (tx.isEmpty() || rx.isEmpty() || tx[0] != rx[0] || (variant == "tcp" && word(sent, 0) != word(received, 0))
        || tx[1] != (rx[1] & 127))
        return {};
    const auto fc = byte(tx, 1);
    const QVariantMap bad{{"status", "mbm_st_badresp"}};
    if (byte(rx, 1) & 128)
        return rx.size() == 3 ? QVariantMap{{"status", "mbm_st_exc"}, {"exception", byte(rx, 2)}} : bad;
    QVariantMap result{{"status", "mbm_st_ok"}};
    if ((fc >= 1 && fc <= 4) || fc == 23) {
        if (tx.size() < 6 || rx.size() < 3)
            return bad;
        const int count = word(tx, 4);
        const int bytes = fc < 3 ? (count + 7) / 8 : count * 2;
        if (!count || byte(rx, 2) != bytes || rx.size() != bytes + 3)
            return bad;
        QVariantList values;
        for (int i = 0; i < count; ++i)
            values.append(fc < 3 ? (byte(rx, 3 + i / 8) >> (i % 8)) & 1 : word(rx, 3 + 2 * i));
        result[fc < 3 ? "bits" : "regs"] = values;
    } else if (fc == 5 || fc == 6 || fc == 8 || fc == 15 || fc == 16 || fc == 22) {
        const int size = fc == 22 ? 8 : 6;
        /* FC08 仅子功能 0 要求数据回显，其余子功能返回的是诊断值。 */
        const int echo = fc == 8 && tx.size() == 6 && word(tx, 2) != 0 ? 4 : size;
        if (rx.size() != size || tx.size() < size || tx.left(echo) != rx.left(echo))
            return bad;
        QVariantList values{word(rx, 2), word(rx, 4)};
        if (fc == 22)
            values.append(word(rx, 6));
        result[fc == 22 ? "mask" : fc == 8 ? "diag" : "echo"] = values;
    } else if (fc == 11 && rx.size() == 6) {
        result["event_status"] = word(rx, 2);
        result["event_count"] = word(rx, 4);
    } else if (fc == 17 && rx.size() >= 5 && byte(rx, 2) == rx.size() - 3) {
        result["server_id"] = rx.mid(3, rx.size() - 4);
        result["run"] = quint8(rx.back()) == 0xff;
        result["additional"] = QByteArray();
    } else if (fc == 43 && tx.size() == 5 && rx.size() >= 8 && byte(rx, 2) == 14 && rx[3] == tx[3]) {
        QVariantMap objects;
        int pos = 8;
        for (int i = 0; i < byte(rx, 7); ++i) {
            if (pos + 2 > rx.size())
                return bad;
            const int len = byte(rx, pos + 1);
            if (pos + 2 + len > rx.size())
                return bad;
            objects[QString::number(byte(rx, pos))] = rx.mid(pos + 2, len);
            pos += 2 + len;
        }
        if (pos != rx.size())
            return bad;
        result["device_id"] = QVariantMap{{"read_code", byte(rx, 3)}, {"conformity", byte(rx, 4)},
                                        {"more", rx[5] != 0}, {"next_id", byte(rx, 6)}, {"objects", objects}};
    } else {
        return bad;
    }
    return result;
}

namespace {

/**
 * seedWords() - 按原版 random.Random 的输入类型转成低位字在前的种子
 * @seed: 已指定的整数、浮点数、文本或字节数组
 *
 * Return: 非空的 32 位字列表，字符串使用 Python 的版本 2 种子格式。
 */
QList<quint32> seedWords(const QVariant &seed)
{
    QList<quint32> words;
    if (seed.typeId() == QMetaType::QString || seed.typeId() == QMetaType::QByteArray) {
        auto bytes = seed.toByteArray();
        bytes += QCryptographicHash::hash(bytes, QCryptographicHash::Sha512);
        for (auto i = bytes.size(); i > 0;) {
            quint32 word = 0;
            for (int bit = 0; i > 0 && bit < 32; bit += 8)
                word |= quint32(quint8(bytes.at(--i))) << bit;
            words.append(word);
        }
        while (words.size() > 1 && words.last() == 0)
            words.removeLast();
        return words;
    }
    quint64 n = seed.toULongLong();
    if (seed.typeId() == QMetaType::Double || seed.typeId() == QMetaType::Float) {
        /* 64 位 Python 的有限浮点种子取数值散列，模数为 2^61 - 1。 */
        const double value = seed.toDouble();
        if (!std::isfinite(value))
            return {0};
        int exponent = 0;
        const auto mantissa = quint64(std::ldexp(std::frexp(std::abs(value), &exponent), 53));
        const int shift = ((exponent - 53) % 61 + 61) % 61;
        n = ((mantissa << shift) & ((1ULL << 61) - 1)) | (mantissa >> (61 - shift));
        if (value < 0)
            n = 0ULL - (n == 1 ? 2 : n);
    } else if (seed.typeId() != QMetaType::ULongLong && seed.toLongLong() < 0) {
        n = 0ULL - quint64(seed.toLongLong());
    }
    words.append(quint32(n));
    if (n >> 32)
        words.append(quint32(n >> 32));
    return words;
}

/**
 * struct RegisterSeed - 为标准库 MT19937 提供与原版一致的数组初始化
 * @words: 低位字在前的种子，至少一项
 */
struct RegisterSeed {
    QList<quint32> words;
    using result_type = quint32;

    /**
     * generate() - 用 MT19937 的 init_by_array 初始化标准库引擎
     * @first: 由引擎提供的状态区起点
     * @last: 尾后位置，范围恰好包含 624 个字
     */
    template<class Iterator>
    void generate(Iterator first, Iterator last)
    {
        std::array<quint32, std::mt19937::state_size> state;
        Q_ASSERT(last - first == int(state.size()));
        Q_UNUSED(last);
        state[0] = 19650218U;
        const auto mix = [](quint32 prev) { return prev ^ (prev >> 30); };
        for (quint32 i = 1; i < state.size(); ++i)
            state[i] = 1812433253U * mix(state[i - 1]) + i;
        quint32 i = 1;
        const auto next = [&] {
            if (++i == state.size()) {
                state.front() = state.back();
                i = 1;
            }
        };
        const auto count = qMax<qsizetype>(qsizetype(state.size()), words.size());
        for (qsizetype k = 0; k < count; ++k) {
            const auto j = k % words.size();
            state[i] = (state[i] ^ (mix(state[i - 1]) * 1664525U)) + words.at(j) + quint32(j);
            next();
        }
        for (quint32 k = 1; k < state.size(); ++k) {
            state[i] = (state[i] ^ (mix(state[i - 1]) * 1566083941U)) - i;
            next();
        }
        state.front() = 0x80000000U;
        std::copy(state.begin(), state.end(), first);
    }
};

/**
 * nextRandom() - 复现原版 randint 的高位拒绝采样
 * @state: 此站此地址独有的引擎，首次读取时建立
 * @seed: 原始种子，未指定时使用进程随机源
 * @range: 闭区间跨度加一，2 至 65536
 *
 * Return: 从零到 range - 1 的一个整数。
 */
int nextRandom(QVariant &state, const QVariant &seed, int range)
{
    if (seed.isNull())
        return QRandomGenerator::global()->bounded(range);
    if (state.metaType() != QMetaType::fromType<std::mt19937>()) {
        RegisterSeed init{seedWords(seed)};
        state = QVariant::fromValue(std::mt19937(init));
    }
    auto &rng = *static_cast<std::mt19937 *>(state.data());
    const int shift = qCountLeadingZeroBits(quint32(range));
    int value;
    do {
        value = int(rng() >> shift);
    } while (value >= range);
    return value;
}

/**
 * readCell() - 读取静态或按时间变化的数据点
 * @dev: 当前从机，随机值在一个周期内缓存
 * @space: 原版地址区名称
 * @address: 零基地址，0 至 65535
 * @ms: 该从机运行的毫秒数
 *
 * Return: 位区为 0 或 1，字区为 16 位整数。
 */
int readCell(QVariantMap &dev, const QString &space, int address, qint64 ms)
{
    const auto key = QString::number(address);
    const auto point = space + key;
    const auto r = dev.value("_dyn").toMap().value(point).toMap();
    const bool bit = space == "coils" || space == "discrete";
    const int mask = bit ? 1 : 65535;
    const int fallback = dev.value(space).toMap().value(key).toInt() & mask;
    if (r.isEmpty())
        return fallback;
    const auto mode = r.value("mode", "static").toString();
    if (mode == "static")
        return r.value("value").toString().isEmpty() ? fallback : qBound(0, r.value("value").toInt(), 65535) & mask;
    int lo = qBound(0, r.value("min").toInt(), 65535);
    int hi = qBound(0, r.value("max", 65535).toInt(), 65535);
    if (lo > hi)
        qSwap(lo, hi);
    const int span = hi - lo;
    if (span == 0)
        return lo & mask;
    const int step = qBound(1, r.value("step", 1).toInt(), 65535);
    const int period = r.value("period_ms").toInt();
    const double cycles = double(ms) / (period == 0 ? 1000 : qMax(1, period));
    const auto bucket = qint64(cycles);
    const int delta = int(((bucket % (span + 1)) * step) % (span + 1));
    int v = fallback;
    if (mode == "inc")
        v = lo + delta;
    if (mode == "dec")
        v = hi - delta;
    if (mode == "sine") {
        const double phase = r.value("phase").toDouble();
        if (std::isfinite(phase))
            v = lo + int(std::nearbyint((1 + std::sin(cycles * 6.283185307179586 + phase)) * span / 2));
    }
    if (mode == "ramp")
        v = lo + int(std::nearbyint((cycles - bucket) * span));
    if (mode == "random") {
        const auto id = "_rand" + point;
        if (dev.value(id, -1).toLongLong() != bucket) {
            dev[id] = bucket;
            dev[id + "v"] = lo + nextRandom(dev[id + "rng"], r.value("seed"), span + 1);
        }
        v = dev.value(id + "v").toInt();
    }
    return v & mask;
}

/**
 * injectCode() - 依据功能、地址和已命中次数决定异常注入
 * @dev: 当前从机运行状态
 * @request: 含站号的请求，至少两字节
 *
 * Return: 异常码，零表示正常执行。
 */
int injectCode(QVariantMap &dev, const QByteArray &request)
{
    const auto policy = dev.value("exception").toMap();
    if (!policy.value("enabled").toBool())
        return 0;
    const auto fc = byte(request, 1);
    const auto funcs = policy.value("funcs").toList();
    const auto addrs = policy.value("addrs").toList();
    if (!funcs.isEmpty() && !funcs.contains(fc))
        return 0;
    if (!addrs.isEmpty()) {
        if (request.size() < 4 || (!canBroadcast(fc) && !(fc >= 1 && fc <= 4) && fc != 23))
            return 0;
        if (!addrs.contains(word(request, 2)) && !(fc == 23 && request.size() >= 8 && addrs.contains(word(request, 6))))
            return 0;
    }
    const auto mode = policy.value("mode").toString().toLower();
    if (mode == "n" || mode == "once") {
        const int limit = mode == "once" ? 1 : qBound(1, policy.value("n", 1).toInt(), 10000);
        const int hits = dev.value("_hits").toInt();
        if (hits >= limit)
            return 0;
        dev["_hits"] = hits + 1;
    }
    return qBound(1, policy.value("code", 4).toInt(), 255);
}

/**
 * execute() - 执行单个从机请求，先验证整个地址区间再修改数据
 * @dev: 独立的从机运行状态
 * @req: 含站号的请求，至少两字节
 * @ms: 动态值时间基准，毫秒
 * @broadcast: 串行广播禁止注入异常
 *
 * Return: 含站号的正常或异常响应，缺少所需字段时静默丢弃并返回空数组。
 */
QByteArray execute(QVariantMap &dev, const QByteArray &req, qint64 ms, bool broadcast)
{
    const int fc = byte(req, 1);
    QByteArray out = req.left(2);
    const auto error = [&](int code) {
        return req.left(1) + char(fc | 128) + char(code);
    };
    const int events = (dev.value("_count").toInt() + 1) & 65535;
    dev["_count"] = events;
    if (!broadcast)
        if (const int code = injectCode(dev, req))
            return error(code);
    const int addr = req.size() >= 4 ? word(req, 2) : 0;
    const int qty = req.size() >= 6 ? word(req, 4) : 0;
    if ((fc == 8 && req.size() < 4) || ((fc >= 1 && fc <= 6) && req.size() < 6)
        || ((fc == 15 || fc == 16) && req.size() < 7) || (fc == 23 && req.size() < 11))
        return {};
    /* 固定长度请求不能吞掉后缀，避免把损坏的报文当成正常读操作。 */
    if (((fc >= 1 && fc <= 4) && req.size() != 6)
        || ((fc == 11 || fc == 17) && req.size() != 2))
        return error(3);
    if (fc == 8)
        return !addr && !(req.size() % 2) ? req : error(3);
    if (fc == 11) {
        append(out, 0);
        append(out, events);
        return out;
    }
    if (fc == 17) {
        auto id = serverId(dev.value("server_id", "CommTool"));
        if (id.isEmpty())
            id += char(0);
        return out + char(id.size() + 1) + id + char(255);
    }
    if (fc == 43) {
        if (req.size() != 5)
            return error(3);
        if (byte(req, 2) != 14)
            return error(1);
        const int code = byte(req, 3), target = byte(req, 4);
        if (code < 1 || code > 4)
            return error(3);
        QMap<int, QByteArray> objects{{0, "CommTool"}, {1, "Slave"}, {2, "1.0"}};
        const auto custom = dev.value("device_id_objects").toMap();
        for (auto it = custom.begin(); it != custom.end(); ++it) {
            const int id = number(it.key(), 255);
            if (id >= 0)
                objects[id] = it.value().toByteArray().left(240);
        }
        if (code == 4 && !objects.contains(target))
            return error(2);
        /* 流式访问的未知起点从对象零重读，单对象访问保持非法地址异常。 */
        const auto eligible = [code](int id) {
            return code == 1 ? id <= 2 : code != 2 || id < 128;
        };
        const int first = objects.contains(target) && eligible(target) ? target : 0;
        out += req.mid(2, 2);
        out += char(128 + (code == 4 ? 1 : code));
        out += QByteArray(3, 0);
        int packed = 0;
        for (auto it = objects.begin(); it != objects.end(); ++it) {
            const int id = it.key();
            /* 继续读取时从上次返回的 next_id 开始，避免一直重复第一页。 */
            if (id < first || !eligible(id) || (code == 4 && id != target))
                continue;
            if (out.size() + it.value().size() + 2 > 254) {
                out[5] = char(255);
                out[6] = char(id);
                break;
            }
            out += char(id);
            out += char(it.value().size());
            out += it.value();
            ++packed;
        }
        if (!packed)
            return error(2);
        out[7] = char(packed);
        return out;
    }
    if (!canBroadcast(fc) && !(fc >= 1 && fc <= 4) && fc != 23)
        return error(1);
    if (req.size() < 6)
        return error(3);
    if ((fc >= 1 && fc <= 4) || fc == 23) {
        if (qty < 1 || qty > (fc <= 2 ? 2000 : 125))
            return error(3);
        if (addr + qty > 65536)
            return error(2);
    }
    if (fc == 1 || fc == 2) {
        QByteArray bits((qty + 7) / 8, 0);
        for (int i = 0; i < qty; ++i)
            bits[i / 8] |= char(readCell(dev, fc == 1 ? "coils" : "discrete", addr + i, ms) << (i % 8));
        return out + char(bits.size()) + bits;
    }
    if (canBroadcast(fc) || fc == 23) {
        const QString space = (fc == 5 || fc == 15) ? "coils" : "holding";
        const bool multi = fc == 15 || fc == 16 || fc == 23;
        const int pos = fc == 23 ? 6 : 2;
        if (req.size() < pos + (multi ? 5 : fc == 22 ? 6 : 4))
            return error(3);
        const int start = word(req, pos), n = multi ? word(req, pos + 2) : 1;
        if (multi) {
            const int len = byte(req, pos + 4);
            if (n < 1 || n > (fc == 15 ? 1968 : fc == 16 ? 123 : 121)
                || len != (fc == 15 ? (n + 7) / 8 : 2 * n) || req.size() != pos + 5 + len)
                return error(3);
            if (start + n > 65536)
                return error(2);
        } else if ((fc == 5 && qty && qty != 0xff00) || req.size() != (fc == 22 ? 8 : 6)) {
            return error(3);
        }
        auto table = dev.value(space).toMap();
        auto dyn = dev.value("_dyn").toMap();
        for (int i = 0; i < n; ++i) {
            const auto key = QString::number(start + i);
            int v = qty;
            if (fc == 5)
                v = qty != 0;
            else if (fc == 22)
                v = (readCell(dev, space, addr, ms) & qty) | (word(req, 6) & ~qty);
            else if (fc == 15)
                v = (byte(req, pos + 5 + i / 8) >> (i % 8)) & 1;
            else if (multi)
                v = word(req, pos + 5 + 2 * i);
            table[key] = v;
            dyn.remove(space + key);
        }
        dev[space] = table;
        dev["_dyn"] = dyn;
        if (fc != 23)
            return req.left(fc == 22 ? 8 : 6);
    }
    out += char(qty * 2);
    for (int i = 0; i < qty; ++i)
        append(out, readCell(dev, fc == 4 ? "input" : "holding", addr + i, ms));
    return out;
}
}

void Bank::reset(const QVariantMap &config)
{
    devices_.clear();
    if (!config.value("on", true).toBool())
        return;
    auto entries = config.value("slaves").toList();
    if (entries.isEmpty())
        entries.append(config);
    for (const auto &entry : std::as_const(entries)) {
        if (!entry.canConvert<QVariantMap>())
            continue;
        auto device = entry.toMap();
        const int addr = qBound(1, device.value("addr", 1).toInt(), 247);
        if (devices_.contains(addr))
            continue;
        normalizeAddresses(device);
        for (const auto &key : QStringList{"dynamics", "exception", "server_id"}) {
            const auto val = device.value(key);
            if ((!val.isValid() || val.isNull() || (key == "dynamics" && val.toList().isEmpty())
                 || (key == "exception" && val.toMap().isEmpty())) && config.contains(key))
                device[key] = config.value(key);
        }
        QVariantMap dyn;
        const auto rules = device.value("dynamics").toList();
        int count = 0;
        for (const auto &item : rules) {
            if (!item.canConvert<QVariantMap>())
                continue;
            auto rule = item.toMap();
            auto space = rule.value("space").toString().toLower();
            if (space != "coils" && space != "input" && space != "discrete")
                space = "holding";
            const auto mode = rule.value("mode").toString().toLower();
            rule["mode"] = QStringList{"inc", "dec", "sine", "ramp", "random"}.contains(mode) ? mode : "static";
            dyn[space + QString::number(qBound(0, rule.value("addr").toInt(), 65535))] = rule;
            if (++count == 256)
                break;
        }
        device["_dyn"] = dyn;
        device["_count"] = device["_hits"] = 0;
        devices_.insert(addr, device);
    }
}

QByteArray Bank::reply(const QByteArray &frame, const QString &variant, qint64 elapsedMs)
{
    const auto body = unwrap(frame, variant);
    if (body.isEmpty())
        return {};
    const int unit = byte(body, 0);
    if (!unit && variant != "tcp") {
        if (canBroadcast(byte(body, 1)))
            for (auto &dev : devices_)
                execute(dev, body, elapsedMs, true);
        return {};
    }
    if (!devices_.contains(unit))
        return {};
    const auto result = execute(devices_[unit], body, elapsedMs, false);
    return result.isEmpty() ? QByteArray() : wrap(result, variant, variant == "tcp" ? word(frame, 0) : 0);
}

}
