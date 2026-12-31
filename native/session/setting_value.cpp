/*
 * setting_value.cpp - 原版配置中十进制整数、数值范围和下拉索引的转换。
 */
#include "session/setting_value.h"
#include <climits>

namespace SettingValue {
int ruleInt(const QVariant &value, bool *ok)
{
    if (value.isNull()) {
        if (ok)
            *ok = false;
        return 0;
    }
    if (ok)
        *ok = true;
    if (value.typeId() == QMetaType::Int || value.typeId() == QMetaType::LongLong)
        return int(qBound(qint64(INT_MIN), value.toLongLong(), qint64(INT_MAX)));
    if (value.typeId() == QMetaType::Bool)
        return value.toBool();
    if (value.typeId() == QMetaType::Double && qIsFinite(value.toDouble()))
        return int(qBound(double(INT_MIN), value.toDouble(), double(INT_MAX)));
    const auto text = value.toString().trimmed();
    bool valid;
    const auto n = text.toInt(&valid);
    if (valid)
        return n;
    /* 保留超长整数的方向，防止校验编号或长度回绕成小整数。 */
    const bool negative = text.startsWith('-');
    const auto digits = QStringView(text).sliced(negative || text.startsWith('+') ? 1 : 0);
    qint64 magnitude = 0;
    valid = false;
    for (const auto c : digits.toUcs4()) {
        if (valid && c == '_') {
            valid = false;
            continue;
        }
        if (!QChar::isDigit(c)) {
            valid = false;
            break;
        }
        valid = true;
        magnitude = qMin(qint64(INT_MAX) + negative, magnitude * 10 + QChar::digitValue(c));
    }
    if (ok)
        *ok = valid;
    return valid ? int(negative ? -magnitude : magnitude) : 0;
}

int bounded(const QVariant &value, int low, int high, int fallback)
{
    bool ok;
    const auto n = ruleInt(value, &ok);
    return ok ? qBound(low, n, high) : fallback;
}

int choice(const QVariant &value, int count, int fallback)
{
    const int index = bounded(value, -1, count, fallback);
    return index >= 0 && index < count ? index : fallback;
}
}
