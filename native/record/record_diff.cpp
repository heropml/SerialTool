/*
 * record_diff.cpp - Hirschberg 对齐和无截断差异导出。
 */
#include "record/record_diff.h"
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <cmath>

namespace Record {
namespace {
using Events = QList<Event>;
using Pairs = QList<QPair<int, int>>;

/**
 * same() - 比较不包含时间和网络端点的事件键
 * @a: 第一条事件
 * @b: 第二条事件
 *
 * Return: 方向和数据都一致时为真。
 */
bool same(const Event &a, const Event &b)
{
    return a.tx == b.tx && a.bytes == b.bytes;
}

/**
 * lengths() - 用一行滚动数组求与 B 各前缀的公共子序列长度
 * @a: A 侧序列
 * @b: B 侧序列
 * @i: A 的起点
 * @n: A 参与的条数
 * @j: B 的起点
 * @m: B 参与的条数
 * @step: 正向 1 或反向 -1
 *
 * Return: 含空前缀的 m+1 个长度。
 */
QList<int> lengths(const Events &a, const Events &b, int i, int n, int j, int m, int step)
{
    QList<int> row(m + 1, 0);
    for (int x = 0; x < n; ++x) {
        int diag = 0;
        for (int y = 0; y < m; ++y) {
            const int above = row[y + 1];
            row[y + 1] = same(a[i + x * step], b[j + y * step]) ? diag + 1 : qMax(above, row[y]);
            diag = above;
        }
    }
    return row;
}

/**
 * align() - 递归选出 LCS 的原始下标，并列时按旧版选择最靠左的切分点
 * @a: A 的全部事件
 * @b: B 的全部事件
 * @i: A 起点
 * @n: A 长度
 * @j: B 起点
 * @m: B 长度
 * @hits: 按原顺序追加匹配的序号对
 */
void align(const Events &a, const Events &b, int i, int n, int j, int m, Pairs &hits)
{
    if (!n || !m)
        return;
    if (n == 1) {
        for (int y = j; y < j + m; ++y)
            if (same(a[i], b[y])) {
                hits.append({i, y});
                break;
            }
        return;
    }
    const int mid = n / 2;
    int split = 0;
    {
        const auto left = lengths(a, b, i, mid, j, m, 1);
        const auto right = lengths(a, b, i + n - 1, n - mid, j + m - 1, m, -1);
        for (int y = 1; y <= m; ++y)
            if (left[y] + right[m-y] > left[split] + right[m-split])
                split = y;
    }
    align(a, b, i, mid, j, split, hits);
    align(a, b, i + mid, n - mid, j + split, m - split, hits);
}

/**
 * direction() - 写入录制方向标识
 * @event: 事件或空指针
 *
 * Return: rx、tx 或空串。
 */
QString direction(const Event *event)
{
    return !event ? QString() : event->tx ? "tx" : "rx";
}
}

void Diff::compare()
{
    rows.clear();
    maxDt = 0;
    identical = true;
    const auto &a = source[0].events;
    const auto &b = source[1].events;
    const int n = int(a.size()), m = int(b.size());
    degraded = qint64(n) * m >= 500000;
    auto add = [&](int i, int j) {
        const QString kind = i < 0 ? "only_b" : j < 0 ? "only_a" : same(a[i], b[j]) ? "same" : "diff";
        const auto dt = i < 0 || j < 0 ? 0. : std::round((b[j].time - a[i].time) * 1e4) / 1e4;
        if (qAbs(dt) > qAbs(maxDt))
            maxDt = dt;
        identical &= kind == "same";
        rows.append({kind, i, j, dt});
    };
    if (degraded) {
        for (int i = 0; i < qMax(n, m); ++i)
            add(i < n ? i : -1, i < m ? i : -1);
        return;
    }
    Pairs hits;
    align(a, b, 0, n, 0, m, hits);
    hits.append({n, m});
    int i = 0, j = 0;
    for (const auto &[endA, endB] : std::as_const(hits)) {
        while (i < endA) {
            const bool paired = j < endB && a[i].tx == b[j].tx;
            add(i++, paired ? j++ : -1);
        }
        while (j < endB)
            add(-1, j++);
        if (i < n)
            add(i++, j++);
    }
}

QList<Row> Diff::filter(bool onlyDiff, const QString &dir, double minDt) const
{
    QList<Row> result;
    for (const auto &r : rows) {
        if ((onlyDiff && r.kind == "same") || (r.a >= 0 && r.b >= 0 && qAbs(r.dt) < minDt))
            continue;
        const auto &e = r.a >= 0 ? source[0].events[r.a] : source[1].events[r.b];
        if (dir.isEmpty() || direction(&e) == dir)
            result.append(r);
    }
    return result;
}

QString Diff::save(const QString &path, const QList<Row> &filtered) const
{
    QSaveFile file(path);
    if (!file.open(QFile::WriteOnly))
        return file.errorString();
    const bool json = path.endsWith(".jsonl", Qt::CaseInsensitive);
    QByteArray header("\xEF\xBB\xBF");
    if (!json)
        header += "kind,index_a,index_b,dir,time_a,time_b,dt,first_diff,bytes_a,bytes_b";
    if (file.write(header) != header.size())
        return file.errorString();
    for (const auto &r : filtered) {
        const Event *a = r.a < 0 ? nullptr : &source[0].events[r.a];
        const Event *b = r.b < 0 ? nullptr : &source[1].events[r.b];
        const auto hexA = a ? a->bytes.toHex(' ').toUpper() : QByteArray();
        const auto hexB = b ? b->bytes.toHex(' ').toUpper() : QByteArray();
        QByteArray line;
        if (json) {
            QJsonObject item{{"kind", r.kind}, {"ia", a ? QJsonValue(r.a) : QJsonValue()},
                {"ib", b ? QJsonValue(r.b) : QJsonValue()},
                {"dir_a", a ? QJsonValue(direction(a)) : QJsonValue()},
                {"dir_b", b ? QJsonValue(direction(b)) : QJsonValue()},
                {"t_a", a ? QJsonValue(a->time) : QJsonValue()},
                {"t_b", b ? QJsonValue(b->time) : QJsonValue()},
                {"dt", a && b ? QJsonValue(r.dt) : QJsonValue()},
                {"bytes_a", QString::fromLatin1(hexA)}, {"bytes_b", QString::fromLatin1(hexB)}};
            line = QJsonDocument(item).toJson(QJsonDocument::Compact) + '\n';
        } else {
            QString offset;
            if (r.kind == "diff") {
                qsizetype k = 0;
                while (k < a->bytes.size() && k < b->bytes.size() && a->bytes[k] == b->bytes[k])
                    ++k;
                offset = QString::number(k);
            }
            const QStringList cells{r.kind, a ? QString::number(r.a) : "",
                b ? QString::number(r.b) : "", direction(a ? a : b),
                a ? QString::number(a->time, 'f', 4) : "", b ? QString::number(b->time, 'f', 4) : "",
                a && b ? QString::number(r.dt, 'f', 4) : "", offset};
            line = '\n' + cells.join(',').toUtf8() + ',' + hexA + ',' + hexB;
        }
        if (file.write(line) != line.size())
            return file.errorString();
    }
    if (!file.commit())
        return file.errorString();
    return {};
}
}
