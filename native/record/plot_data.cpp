/*
 * plot_data.cpp - 按接收块和文本行解析采样值，计算通道窗口统计。
 */
#include "record/plot_data.h"
#include "session/receive_format.h"
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>

QString PlotParser::configure(int mode, int sep, const QString &regex, const QString &header,
                              const QString &fields)
{
    static const QStringList separators{",", "\\s+", "\\t", ";", "[,\\s;]+"};
    reset();
    mode_ = -1;
    fields_.clear();
    if (mode == 2) {
        if (!Frames::hexBytes(header, header_))
            return "plot_header_bad";
        if (!fields.trimmed().isEmpty()) {
            const auto rules = Frames::parse(fields);
            if (rules.size() != 1 || fields.contains('|') || fields.contains('\n'))
                return "plot_fields_bad";
            fields_ = rules.front().fields;
            for (auto &field : fields_)
                if (field.type.endsWith('x'))
                    field.type.chop(1);
        }
    } else if (mode == 1) {
        if (regex.trimmed().isEmpty())
            return {};
        pattern_ = QRegularExpression(regex.trimmed(), QRegularExpression::UseUnicodePropertiesOption);
        if (!pattern_.isValid())
            return "plot_regex_bad";
    } else if (mode == 3) {
        pattern_ = QRegularExpression(
            R"(tag=dlog(?:\s+sn\s*\([^)]*\))?\s*m\*(\d+)\s*\(([^)]*)\))",
            QRegularExpression::CaseInsensitiveOption);
    } else {
        pattern_ = QRegularExpression(separators.value(sep, ","),
                                      QRegularExpression::UseUnicodePropertiesOption);
    }
    mode_ = mode;
    return {};
}

void PlotParser::reset()
{
    tail_.clear();
    partial_.clear();
    discarding_ = false;
}

/**
 * numericField() - 解出二进制数值，单精度字段保留全部有效位
 * @bytes: 包含帧头的接收块
 * @field: 帧解析模块校验过的字段，已去除显示后缀
 *
 * Return: 解码值，越界、非数值字段或非有限值返回 NaN。
 */
static double numericField(const QByteArray &bytes, const Frames::Field &field)
{
    if (field.type.startsWith("hex") || field.type.startsWith("str")
        || field.offset > bytes.size() - field.size)
        return qQNaN();
    if (!field.type.startsWith('f'))
        return Frames::read(bytes, field).toDouble();

    const auto *ptr = bytes.constData() + field.offset;
    const quint32 bits = field.type.endsWith("be") ? qFromBigEndian<quint32>(ptr)
                                                   : qFromLittleEndian<quint32>(ptr);
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return std::isfinite(value) ? value : qQNaN();
}

void PlotParser::feed(const QByteArray &bytes, const QString &codec, const Consumer &accept, bool datagram)
{
    if (mode_ < 0 || bytes.isEmpty())
        return;
    if (mode_ == 2) {
        /* 帧头仅过滤接收块前缀，不在有效载荷中另找起点。 */
        if (!bytes.startsWith(header_))
            return;
        QVector<double> values;
        QStringList names;
        bool valid = false;
        for (const auto &field : fields_) {
            const auto value = numericField(bytes, field);
            names.append(field.name);
            values.append(value);
            valid |= std::isfinite(value);
        }
        if (valid)
            accept(values, names);
        return;
    }

    constexpr qsizetype maxLine = 65536;
    const auto previous = tail_.size();
    tail_ += ReceiveFormat::decode(bytes, codec.isEmpty() || codec == "auto" ? "utf-8" : codec,
                                   partial_);
    if (datagram) {
        if (!partial_.isEmpty()) {
            tail_ += QChar::ReplacementCharacter;
            partial_.clear();
        }
        tail_ += '\n';
    }
    qsizetype begin = 0;
    for (qsizetype i = previous; i < tail_.size(); ++i) {
        const auto c = tail_.at(i);
        if (c != '\n' && c != '\r')
            continue;
        if (!discarding_ && i > begin && i - begin <= maxLine)
            parseLine(tail_.mid(begin, i - begin).trimmed(), accept);
        discarding_ = false;
        begin = i + 1;
    }
    if (begin)
        tail_.remove(0, begin);
    if (discarding_ || tail_.size() > maxLine) {
        discarding_ = true;
        tail_.clear();
    }
}

/**
 * parseLine() - 应用正则、DLOG 缩放或分隔规则
 * @line: 已去除首尾空白的完整行
 * @accept: 有有效数时同步接收按原始列号排列的数值
 */
void PlotParser::parseLine(const QString &line, const Consumer &accept) const
{
    if (line.isEmpty())
        return;
    QStringList tokens, names;
    double scale = 1;
    if (mode_ == 0) {
        tokens = pattern_.pattern() == "," ? line.split(',') : line.split(pattern_);
    } else {
        const auto match = pattern_.match(line);
        if (!match.hasMatch())
            return;
        if (mode_ == 3) {
            bool ok;
            const int precision = match.captured(1).toInt(&ok);
            if (!ok || precision > 308)
                return;
            scale = std::pow(10., precision);
            static const QRegularExpression separator("[,\\s]+");
            tokens = match.captured(2).split(separator, Qt::SkipEmptyParts);
        } else {
            const auto groups = pattern_.captureCount();
            for (int i = groups ? 1 : 0; i <= groups; ++i)
                tokens.append(match.captured(i));
        }
    }

    QVector<double> values;
    values.reserve(tokens.size());
    bool valid = false;
    for (const auto &token : std::as_const(tokens)) {
        bool ok;
        const double value = token.toDouble(&ok) / scale;
        ok &= std::isfinite(value);
        values.append(ok ? value : qQNaN());
        valid |= ok;
        if (mode_ == 3)
            names.append(QString("DLOG%1").arg(values.size()));
    }
    if (valid)
        accept(values, names);
}

PlotStats plotStats(const PlotSeries &series)
{
    PlotStats result;
    for (const auto &point : series) {
        const double y = point.value;
        if (!std::isfinite(y))
            continue;
        if (!result.count || y < result.minimum)
            result.minimum = y;
        if (!result.count || y > result.maximum)
            result.maximum = y;
        ++result.count;
    }
    const double scale = qMax(qAbs(result.minimum), qAbs(result.maximum));
    if (!scale)
        return result;
    double sum = 0, compensation = 0;
    for (const auto &point : series) {
        if (!std::isfinite(point.value))
            continue;
        const double v = point.value / scale, next = sum + v;
        compensation += qAbs(sum) >= qAbs(v) ? (sum - next) + v : (v - next) + sum;
        sum = next;
    }
    const double mean = std::clamp((sum + compensation) / result.count, -1., 1.);
    double variance = 0;
    for (const auto &point : series) {
        if (!std::isfinite(point.value))
            continue;
        const double difference = point.value / scale - mean;
        variance += difference * difference;
    }
    result.mean = mean * scale;
    result.deviation = std::min(1., std::sqrt(variance / result.count)) * scale;
    return result;
}

PlotSeries plotPairs(const PlotSeries &first, const PlotSeries &second)
{
    PlotSeries result;
    qsizetype i = 0, j = 0;
    while (i < first.size() && j < second.size()) {
        const auto &a = first.at(i);
        const auto &b = second.at(j);
        if (a.x < b.x || !std::isfinite(a.x)) {
            ++i;
        } else if (b.x < a.x || !std::isfinite(b.x)) {
            ++j;
        } else {
            while (i + 1 < first.size() && first.at(i + 1).x == a.x)
                ++i;
            while (j + 1 < second.size() && second.at(j + 1).x == b.x)
                ++j;
            const auto &x = first.at(i);
            const auto &y = second.at(j);
            if (std::isfinite(x.value) && std::isfinite(y.value))
                result.append({x.value, y.value, x.wallMs});
            ++i;
            ++j;
        }
    }
    return result;
}

PlotSeries plotBins(const PlotSeries &series)
{
    const auto stats = plotStats(series);
    if (!stats.count)
        return {};
    if (stats.minimum == stats.maximum)
        return {{stats.minimum, double(stats.count), 0}};

    constexpr int count = 20;
    const auto scale = qMax(qAbs(stats.minimum), qAbs(stats.maximum));
    const auto start = stats.minimum / scale;
    const auto step = (stats.maximum / scale - start) / count;
    PlotSeries bins;
    for (int i = 0; i < count; ++i)
        bins.append({std::clamp(start + (i + .5) * step, -1., 1.) * scale, 0, 0});
    for (const auto &point : series)
        if (std::isfinite(point.value))
            ++bins[std::clamp(int((point.value / scale - start) / step), 0, count - 1)].value;
    return bins;
}
