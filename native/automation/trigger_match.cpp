/*
 * trigger_match.cpp - 规范化触发条件，限制输入规模和正则匹配开销。
 */
#include "automation/trigger_match.h"
#include "session/setting_value.h"

namespace {
/**
 * boundedDecimal() - 按十进制恢复触发参数，超大整数饱和而非回绕
 * @value: 来自配置或编辑框的数值
 * @maximum: 正数上限
 * @fallback: 格式不正确时使用的默认值
 *
 * Return: 负整数返回零，非负整数截到上限，其他输入返回默认值。
 */
int boundedDecimal(const QVariant &value, int maximum, int fallback)
{
    /* 原版先转字符串再读整数，不能把小数截断成合法模式。 */
    return SettingValue::bounded(value.toString(), 0, maximum, fallback);
}
}

QVariantMap Trigger::normalize(const QVariantMap &row)
{
    QVariantMap r;
    for (const QString k : {"name","pattern","webhook_url","run_cmd"}) {
        const auto text = row.value(k).toString();
        const int limit = k == "name" ? 100 : 2000;
        if (text.size() > limit) {
            const auto points = text.toUcs4();
            r[k] = QString::fromUcs4(points.constData(), qMin<qsizetype>(points.size(), limit));
        } else {
            r[k] = text;
        }
    }
    for (const QString k : {"on","hex","beep","notify","mark","webhook","run_cmd_on","webhook_allow_insecure"}) {
        const auto v = row.value(k);
        const bool def = k == "on" || k == "beep" || k == "notify";
        r[k] = v.isNull() ? def : !QStringList{"","false","0","no","off"}.contains(v.toString().trimmed().toLower());
    }
    const int mode = boundedDecimal(row.value("mode"), 4, 0);
    r["mode"] = mode < 0 || mode > 3 || (mode == 3 && r["hex"].toBool()) ? 0 : mode;
    const auto scope = row.value("scope").toString().trimmed().toLower();
    r["scope"] = scope == "tx" || scope == "both" ? scope : "rx";
    for (const QString k : {"cooldown","min_hits","every_n"}) {
        r[k] = k == "cooldown" ? boundedDecimal(row.value(k), 3600000, 3000)
                               : qMax(1, boundedDecimal(row.value(k), 1000000, 1));
    }
    return r;
}

int Trigger::actionCount(const QVariantMap &rule)
{
    const bool hook = rule.value("webhook").toBool() && !rule.value("webhook_url").toString().trimmed().isEmpty();
    const bool command = rule.value("run_cmd_on").toBool() && !rule.value("run_cmd").toString().trimmed().isEmpty();
    return int(hook) + int(command);
}

QRegularExpression Trigger::regex(const QString &pattern)
{
    /* 逐层处理带量词的分组。超过安全重复次数时禁止可变重复和含公共前缀的歧义分支。 */
    static const QRegularExpression group(R"(\((?:\?:)?([^()]*)\)([+*?]|\{(\d+)(,(\d*))?\})?)");
    static const QRegularExpression variable(R"([+*?]|\{\d+,\d*\}|\\[1-9])");
    auto flat = pattern;
    flat.replace(QRegularExpression(R"(\\[()+*?{}|]|\[(?:\\.|[^\]\\])*\])"), "X");
    const QRegularExpression invalid("(");
    while (true) {
        const auto m = group.match(flat);
        if (!m.hasMatch())
            break;
        const auto body = m.captured(1);
        const auto repeat = m.captured(2);
        const int high = m.captured(4).isEmpty() ? m.captured(3).toInt() :
                         m.captured(5).isEmpty() ? 100000 : m.captured(5).toInt();
        const bool large = repeat == "+" || repeat == "*" || high >= 12;
        bool ambiguous = false;
        const auto choices = body.split('|');
        for (int i = 0; i < choices.size() && !ambiguous; ++i)
            for (int j = i + 1; j < choices.size(); ++j)
                if (choices[i].startsWith(choices[j]) || choices[j].startsWith(choices[i])) {
                    ambiguous = true;
                    break;
                }
        if (large && (ambiguous || variable.match(body).hasMatch()))
            return invalid;
        if (high > 1 && body.contains(QChar(1)) && high * body.count(QChar(1)) >= 12)
            return invalid;
        const auto token = ambiguous && high > 1 ? QString(qMin(12, high), QChar(1)) :
                           body.contains(QChar(1)) ? body : QStringLiteral("X");
        flat.replace(m.capturedStart(), m.capturedLength(), token + repeat);
    }
    /* Python 的 \Z 只允许绝对末尾。按转义对扫描，保留匹配字面量的 \\Z。 */
    auto compatible = pattern;
    for (qsizetype i = 0; i + 1 < compatible.size(); ++i) {
        if (compatible.at(i) != '\\')
            continue;
        if (compatible.at(++i) == 'Z')
            compatible[i] = 'z';
    }
    return QRegularExpression("(*LIMIT_MATCH=100000)(*LIMIT_DEPTH=1000)" + compatible,
                              QRegularExpression::UseUnicodePropertiesOption);
}

bool Trigger::match(int mode, const QString &pattern, const QRegularExpression &re,
                    const QString &full, qsizetype start)
{
    const auto chunk = QStringView(full).mid(start);
    if (mode == 1)
        return chunk.trimmed() == pattern;
    if (mode == 2)
        return chunk.trimmed().startsWith(pattern);
    if (mode == 0)
        return full.indexOf(pattern, qMax(qsizetype(0), start - pattern.size() + 1)) >= 0;
    if (re.matchView(chunk).hasMatch())
        return true;
    if (start) {
        auto matches = re.globalMatch(full);
        while (matches.hasNext())
            if (matches.next().capturedEnd() > start)
                return true;
    }
    return false;
}
