/*
 * structured.cpp - 结构化样本解码、筛选和原子文件导出
 */
#include "record/structured.h"
#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace Structured {
namespace {
const QStringList header{"timestamp", "source", "tag", "value", "unit", "raw",
                         "slave", "function", "address", "display_address", "level"};

/**
 * csvLine() - 生成带 CRLF 的一行 CSV
 * @columns: 按表头顺序排列的值
 *
 * Return: 转义双引号、换行和逗号后的 UTF-8 字节。
 */
QByteArray csvLine(const QVariantList &columns)
{
    QStringList line;
    for (const auto &value : columns) {
        QString text = value.toString();
        if (text.contains(',') || text.contains('"') || text.contains('\n') || text.contains('\r'))
            text = '"' + text.replace("\"", "\"\"") + '"';
        line.append(text);
    }
    return line.join(',').toUtf8() + "\r\n";
}

/**
 * writeExcel() - 将临时 JSON 行交给隔离的工作簿写入进程
 * @dir: 本次导出的私有临时目录，调用方负责清理
 * @file: 已打开的原子目标，仅在生成成功后复制数据
 *
 * Return: 成功返回空串，失败返回子进程或文件错误。
 */
QString writeExcel(const QTemporaryDir &dir, QSaveFile &file)
{
    QFile code(":/structured_excel.py");
    if (!code.open(QIODevice::ReadOnly))
        return code.errorString();
#ifdef Q_OS_WIN
    const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python");
#else
    const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python3");
#endif
    QProcess worker;
    const auto target = dir.filePath("samples.xlsx");
    worker.start(python, {"-I", "-B", "-X", "utf8", "-c", QString::fromUtf8(code.readAll()),
                          dir.filePath("rows.jsonl"), target});
    if (!worker.waitForFinished(180000)) {
        worker.kill();
        worker.waitForFinished();
        return worker.errorString();
    }
    if (worker.exitStatus() != QProcess::NormalExit || worker.exitCode() != 0) {
        const auto error = QString::fromUtf8(worker.readAllStandardError()).trimmed();
        return error.isEmpty() ? worker.errorString() : error;
    }
    QFile result(target);
    if (!result.open(QIODevice::ReadOnly))
        return result.errorString();
    while (!result.atEnd()) {
        const auto block = result.read(1 << 20);
        if (block.isEmpty())
            return result.errorString();
        if (file.write(block) != block.size())
            return file.errorString();
    }
    return {};
}
}

Row Row::fromMap(const QVariantMap &item)
{
    bool ok;
    const auto timestamp = item.value("timestamp").toDouble(&ok);
    auto value = item.value("value");
    if (value.typeId() == QMetaType::Double && !std::isfinite(value.toDouble()))
        value = QString();
    return {ok && std::isfinite(timestamp) ? timestamp : QDateTime::currentMSecsSinceEpoch() / 1000.,
            item.value("source", "protocol").toString().left(32), item.value("tag").toString().left(120),
            value, item.value("unit").toString().left(32), item.value("raw").toString().left(4096),
            item.value("slave"), item.value("function"), item.value("address"),
            item.value("display_address", item.value("address")), item.value("level").toString().left(8)};
}

bool Row::matches(const QString &sourceFilter, const QString &query) const
{
    return (sourceFilter.isEmpty() || !source.compare(sourceFilter, Qt::CaseInsensitive))
        && (query.isEmpty() || tag.contains(query, Qt::CaseInsensitive)
            || value.toString().contains(query, Qt::CaseInsensitive));
}

QVariantList Row::columns() const
{
    return {QString::number(timestamp, 'f', 6), source, tag, value, unit, raw,
            slave, function, address, displayAddress, level};
}

QList<Row> decode(const QList<Frames::Rule> &rules, const QByteArray &bytes)
{
    QList<Row> rows;
    const double timestamp = QDateTime::currentMSecsSinceEpoch() / 1000.;
    for (const auto &rule : rules) {
        if (!bytes.startsWith(rule.header))
            continue;
        for (auto field : rule.fields) {
            if (field.type.endsWith('x'))
                field.type.chop(1);
            const auto text = Frames::read(bytes, field);
            if (text.isNull())
                continue;
            const auto raw = bytes.mid(field.offset, field.size);
            QVariant value = text;
            if (field.type.startsWith('f') && field.size == 4) {
                /* 显示层只保留六位有效数字，存储时直接读取 IEEE 754 原值。 */
                const quint32 bits = field.type.endsWith("be") ? qFromBigEndian<quint32>(raw.constData())
                                                               : qFromLittleEndian<quint32>(raw.constData());
                float number;
                std::memcpy(&number, &bits, sizeof(number));
                value = double(number);
            } else if (field.type.startsWith('i') || field.type.startsWith('u')) {
                value = text.toLongLong();
            }
            rows.append(Row::fromMap({{"timestamp", timestamp}, {"tag", field.name}, {"value", value},
                                       {"raw", QString::fromLatin1(raw.toHex(' ').toUpper())}}));
        }
        break;
    }
    return rows;
}

QString load(const QString &path, QList<Row> &rows, bool &truncated)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return file.errorString();
    const auto bytes = file.read((64 << 20) + 1);
    if (file.error() != QFile::NoError)
        return file.errorString();
    if (bytes.size() > (64 << 20))
        return "CSV file is too large";
    if (!bytes.isValidUtf8())
        return "Invalid UTF-8 CSV";
    const auto text = QString::fromUtf8(bytes) + '\n';
    QStringList fields, line;
    QList<Row> result;
    QString field;
    bool quoted = false, overflow = false;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const auto c = text.at(i);
        if (c == '"' && (quoted || field.isEmpty())) {
            if (quoted && text.at(i + 1) == '"') {
                field += '"';
                ++i;
            } else {
                quoted = !quoted;
            }
        } else if (quoted || (c != ',' && c != '\r' && c != '\n')) {
            field += c;
        } else {
            line.append(field);
            field.clear();
            if (line.size() > 256)
                return "Too many CSV columns";
            if (c == ',')
                continue;
            if (line.size() == 1 && line.first().isEmpty()) {
                line.clear();
                continue;
            }
            if (fields.isEmpty()) {
                fields = line;
                if (!fields.contains("timestamp") || !fields.contains("tag") || !fields.contains("value"))
                    return "Invalid structured CSV";
            } else if (result.size() >= maxRows) {
                overflow = true;
                break;
            } else {
                QVariantMap item;
                for (int col = 0; col < qMin(fields.size(), line.size()); ++col)
                    item.insert(fields.at(col), line.at(col));
                bool ok;
                const auto number = item.value("value").toDouble(&ok);
                if (ok)
                    item["value"] = number;
                result.append(Row::fromMap(item));
            }
            line.clear();
        }
    }
    if (quoted || fields.isEmpty())
        return "Invalid structured CSV";
    std::stable_sort(result.begin(), result.end(), [](const Row &a, const Row &b) {
        return a.timestamp < b.timestamp;
    });
    rows.swap(result);
    truncated = overflow;
    return {};
}

QString save(const QString &path, const QList<Row> &rows, const QList<int> &indexes)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return file.errorString();
    const bool excel = path.endsWith(".xlsx", Qt::CaseInsensitive);
    QTemporaryDir dir;
    QFile spool;
    QIODevice *out = &file;
    if (excel) {
        if (!dir.isValid())
            return dir.errorString();
        spool.setFileName(dir.filePath("rows.jsonl"));
        if (!spool.open(QIODevice::WriteOnly))
            return spool.errorString();
        out = &spool;
    } else if (file.write("\xef\xbb\xbf", 3) != 3) {
        return file.errorString();
    }
    const auto write = [out, excel](const QVariantList &values) {
        const auto line = excel
            ? QJsonDocument(QJsonArray::fromVariantList(values)).toJson(QJsonDocument::Compact) + '\n'
            : csvLine(values);
        return out->write(line) == line.size();
    };
    if (!write(QVariant(header).toList()))
        return out->errorString();
    for (int index : indexes) {
        if (index < 0 || index >= rows.size())
            return "Invalid row index";
        if (!write(rows.at(index).columns()))
            return out->errorString();
    }
    if (excel) {
        if (!spool.flush())
            return spool.errorString();
        spool.close();
        const auto error = writeExcel(dir, file);
        if (!error.isEmpty())
            return error;
    }
    return file.commit() ? QString() : file.errorString();
}
}
