/*
 * live_log.cpp - 隔离后台日志、展开文件名并在更换日志段之前验证新文件。
 */
#include "ui/live_log.h"
#include "ui/resources.h"
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <limits>

namespace {
/**
 * marker() - 用当前界面语言生成原版段头或段尾
 * @key: 日志标记的翻译键
 * @now: 写入时的本地时间
 *
 * Return: 包含换行的 UTF-8 字节。
 */
QByteArray marker(const QString &key, const QDateTime &now)
{
    return trKey(key).replace("{time}", now.toString("yyyy-MM-dd HH:mm:ss")).toUtf8();
}
}

LiveLog::~LiveLog()
{
    for (const auto &id : entries_.keys())
        stop(id);
}

qint64 LiveLog::limit(const QString &text)
{
    static const QRegularExpression re(R"((\d+(?:\.\d+)?)\s*([KkMmGg]?))");
    const auto m = re.match(text);
    const auto unit = m.captured(2).toUpper();
    const double bytes = m.captured(1).toDouble() * (unit == "G" ? 1073741824 : unit == "K" ? 1024 : 1048576);
    return bytes < double(std::numeric_limits<qint64>::max()) ? qint64(bytes) : 0;
}

QString LiveLog::path(const QString &base, QString token, int segment, const QDateTime &now)
{
    static const QRegularExpression vars("%(datetime|date|time|port|n)", QRegularExpression::CaseInsensitiveOption);
    token.replace(QRegularExpression(R"([<>:"/\\|?*\x00-\x1f])"), "_");
    token.remove(QRegularExpression("^[ .]+|[ .]+$"));
    const auto seq = QString::number(segment).rightJustified(3, '0');
    QString result;
    qsizetype pos = 0;
    auto it = vars.globalMatch(base);
    while (it.hasNext()) {
        const auto match = it.next();
        result += base.mid(pos, match.capturedStart() - pos);
        const auto key = match.captured(1).toLower();
        result += key == "port" ? (token.isEmpty() ? "conn" : token)
            : key == "n" ? seq : now.toString(key == "time" ? "HHmmss"
                                            : key == "date" ? "yyyyMMdd" : "yyyyMMdd_HHmmss");
        pos = match.capturedEnd();
    }
    result += base.mid(pos);
    if (segment && !base.contains("%n", Qt::CaseInsensitive)) {
        const auto dot = result.lastIndexOf('.');
        const auto slash = qMax(result.lastIndexOf('/'), result.lastIndexOf('\\'));
        result.insert(dot > slash + 1 ? dot : result.size(), "_" + seq);
    }
    return result;
}

/**
 * open() - 新段打开成功后才关闭旧段，保留失败前的可写文件
 * @id: 标签标识
 * @next: 新段的配置副本
 * @now: 段开始时间
 *
 * Return: 失败时为通知文本，否则为空。
 */
QString LiveLog::open(const QString &id, Entry next, const QDateTime &now)
{
    const auto dest = path(next.base, next.token, next.segment, now);
    QFileInfo info(dest);
    for (auto it = entries_.cbegin(); it != entries_.cend(); ++it) {
        if (it.key() != id && it->file && QFileInfo(it->file->fileName()) == info)
            return trKey("err_log_path_busy").replace("{path}", dest);
    }
    auto existing = entries_.find(id);
    if (existing != entries_.end() && existing->file && QFileInfo(existing->file->fileName()) == info) {
        next.file = existing->file;
        next.date = now.date();
        next.newline = existing->newline;
        *existing = next;
        return {};
    }
    QDir().mkpath(info.absolutePath());
    auto file = QSharedPointer<QFile>::create(dest);
    const auto header = marker("log_header", now);
    if (!file->open(QIODevice::Append | QIODevice::Text)
        || file->write(header) != header.size() || !file->flush())
        return trKey("err_open_log").replace("{e}", file->errorString());
    stop(id);
    next.date = now.date();
    next.file = file;
    next.newline = true;
    entries_.insert(id, next);
    return {};
}

QString LiveLog::start(const QString &id, const QString &base, const QString &token, qint64 size,
                       const QDateTime &now, int segment)
{
    Entry entry;
    entry.segment = qBound(0, segment, 999999999);
    entry.base = base;
    entry.token = token;
    entry.size = size;
    return open(id, entry, now);
}

QString LiveLog::write(const QString &id, const QString &text, bool block, const QDateTime &now)
{
    auto it = entries_.find(id);
    if (it == entries_.end() || !it->file)
        return {};
    auto bytes = text.toUtf8();
    if (block && !it->newline)
        bytes.prepend('\n');
    if (bytes.isEmpty())
        return {};
    if (it->file->write(bytes) != bytes.size() || !it->file->flush()) {
        auto error = trKey("err_log_write").replace("{e}", it->file->errorString());
        stop(id);
        return error;
    }
    it->newline = bytes.endsWith('\n');
    const bool rollover = it->date != now.date() &&
        (it->base.contains("%date", Qt::CaseInsensitive) || it->base.contains("%time", Qt::CaseInsensitive));
    if (!rollover && (it->size <= 0 || it->file->pos() < it->size))
        return {};
    auto next = *it;
    next.segment = rollover ? 0 : next.segment + 1;
    const auto error = open(id, next, now);
    return error.isEmpty() ? QString() : trKey("err_log_rotate").replace("{e}", error);
}

bool LiveLog::requested(const QString &id) const
{
    return entries_.contains(id);
}

void LiveLog::remember(const QString &id, QJsonObject &options) const
{
    const auto it = entries_.constFind(id);
    if (it == entries_.cend())
        return;
    options["log_base_path"] = it->base;
    options["log_seg"] = it->segment;
}

QString LiveLog::current(const QString &id) const
{
    const auto it = entries_.constFind(id);
    return it != entries_.cend() && it->file ? it->file->fileName() : QString();
}

void LiveLog::stop(const QString &id, bool retain)
{
    auto it = entries_.find(id);
    if (it == entries_.end())
        return;
    if (it->file) {
        it->file->write(marker("log_footer", QDateTime::currentDateTime()));
        it->file->close();
        it->file.clear();
    }
    if (!retain)
        entries_.erase(it);
}

QString LiveLog::resume(const QString &id)
{
    const auto entry = entries_.value(id);
    if (entry.base.isEmpty() || entry.file)
        return {};
    const auto error = open(id, entry, QDateTime::currentDateTime());
    if (!error.isEmpty())
        stop(id);
    return error;
}

void LiveLog::resize(const QString &id, qint64 size)
{
    if (entries_.contains(id))
        entries_[id].size = size;
}
