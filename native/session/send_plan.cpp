/*
 * send_plan.cpp - 保留时序命令、转义和动态字段的原版语义。
 */
#include "session/send_plan.h"
#include <QDateTime>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QtEndian>
#include <utility>

QString SendPlan::compile(const QString &source, QList<SendStep> &steps)
{
    steps.clear();
    if (source.isEmpty())
        return {};
    static const QRegularExpression token(QStringLiteral(R"(\\!\(\s*([A-Za-z]+)\s*([0-9]*)\s*\))"));
    constexpr int limit = 20000;
    int mode = -1, repeat = 1, start = -1;
    QList<SendStep> result;
    QString buffer;
    bool sends = false;
    auto flush = [&] {
        if (mode == 1) {
            static const QRegularExpression ends(QStringLiteral(R"(^[\r\n]+|[\r\n]+$)"));
            buffer.remove(ends);
        }
        if (!buffer.isEmpty()) {
            result.append(SendStep{buffer, mode});
            buffer.clear();
            sends = true;
        }
    };
    for (qsizetype pos = 0; pos < source.size();) {
        if (result.size() > limit)
            return "指令过多（上限 20000 条）";
        if (source.at(pos) == '\\' && pos + 1 < source.size() && source.at(pos + 1) == '\\') {
            buffer += '\\';
            pos += 2;
            continue;
        }
        if (!QStringView(source).sliced(pos).startsWith(u"\\!(")) {
            buffer += source.at(pos++);
            continue;
        }
        const auto match = token.match(source, pos, QRegularExpression::NormalMatch,
                                       QRegularExpression::AnchorAtOffsetMatchOption);
        if (!match.hasMatch())
            return "指令格式错误，请使用 \\!(Delay500) 这类写法";
        flush();
        pos = match.capturedEnd();
        const auto label = match.captured(1);
        const auto name = label.toLower();
        const auto number = match.captured(2);
        bool valid;
        const int value = number.toInt(&valid);
        if (name == "delay" || name == "wait") {
            if (number.isEmpty())
                return label + " 需要毫秒数，如 \\!(Delay500)";
            if (!valid || value > 86400000)
                return "延时过大（上限 86400000 ms）";
            result.append(SendStep{{}, -1, value});
        } else if (name == "repeat") {
            if (start >= 0)
                return "Repeat 只能出现一次";
            if (number.isEmpty())
                return "Repeat 需要次数，如 \\!(Repeat3)";
            if (!valid || value > 10000)
                return "Repeat 次数过多（上限 10000）";
            if (!value)
                return "Repeat 次数至少为 1";
            start = int(result.size());
            repeat = value;
        } else if (name == "hex" || name == "text") {
            if (!number.isEmpty())
                return (name == "hex" ? QString("Hex") : QString("Text")) + " 不接受参数";
            mode = name == "hex" ? 1 : 0;
        } else {
            return QString("未知指令 \\!(%1)").arg(label);
        }
    }
    flush();
    if (start >= 0) {
        const auto body = result.mid(start);
        if (body.isEmpty())
            return "Repeat 之后没有可重复的内容";
        if (body.size() * repeat > limit - start)
            return "展开后指令过多（上限 20000 条）";
        for (int i = 1; i < repeat; ++i)
            result += body;
    }
    if (result.size() > limit)
        return "指令过多（上限 20000 条）";
    if (!sends)
        return "没有可发送的内容";
    steps = std::move(result);
    return {};
}

QString SendPlan::expand(const QString &source, bool hex, quint8 &count)
{
    if (!source.contains('{'))
        return source;
    auto bytes = [hex](const QByteArray &data) {
        return QString::fromLatin1(hex ? data.toHex(' ').toUpper() : data);
    };
    auto input = source;
    if (input.contains("{count}"))
        input.replace("{count}", bytes(QByteArray(1, char(++count))));
    if (input.contains("{ts}")) {
        QByteArray stamp(4, Qt::Uninitialized);
        qToBigEndian(quint32(QDateTime::currentMSecsSinceEpoch()), stamp.data());
        input.replace("{ts}", bytes(stamp));
    }
    if (!input.contains("{rand"))
        return input;
    static const QRegularExpression token(QStringLiteral(R"(\{rand([0-9]*)\})"));
    auto matches = token.globalMatch(input);
    QString output;
    qsizetype pos = 0;
    while (matches.hasNext()) {
        const auto match = matches.next();
        const auto number = match.captured(1);
        bool valid;
        const auto n = number.toInt(&valid);
        const int size = number.isEmpty() ? 1 : valid ? qBound(1, n, 256) : 256;
        QByteArray data(size, Qt::Uninitialized);
        for (char &b : data)
            b = char(QRandomGenerator::global()->bounded(256));
        output += QStringView(input).sliced(pos, match.capturedStart() - pos);
        output += bytes(data);
        pos = match.capturedEnd();
    }
    output += QStringView(input).sliced(pos);
    return output;
}
