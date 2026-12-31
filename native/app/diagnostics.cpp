/*
 * diagnostics.cpp - 有界滚动日志与脱敏 ZIP 导出。
 */
#include "app/diagnostics.h"
#include "ui/resources.h"
#include "project/project.h"
#include <atomic>
#include <utility>
#include <QProcess>
#include <QRegularExpression>
#include <QDataStream>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

namespace Diagnostics {
namespace {
constexpr int limit = 2 << 20;
constexpr int backups = 3;
std::atomic_uint qtWarnings{0}, qtErrors{0};
QtMessageHandler originalHandler = nullptr;

/**
 * countMessages() - 汇总告警级别，不保存消息正文和源文件路径
 * @type: Qt 消息级别
 * @context: 原始调用现场，仅透传
 * @message: 原始文本，仅透传
 *
 * Context: 可在任意线程调用。
 */
void countMessages(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    if (type == QtWarningMsg)
        ++qtWarnings;
    else if (type == QtCriticalMsg || type == QtFatalMsg)
        ++qtErrors;
    if (originalHandler)
        originalHandler(type, context, message);
}

/**
 * failureClass() - 将驱动错误归入固定类别
 * @reason: 内置提示键或不受信任的外部消息
 *
 * Return: 编译时定义的类别，未知错误统一归入 other。
 */
QByteArray failureClass(const QString &reason)
{
    if (reason == "session_conflict")
        return "conflict";
    if (reason == "err_hint_permission")
        return "permission";
    if (reason == "err_conn_timeout" || reason == "rtt_err_timeout")
        return "timeout";
    if (reason.startsWith("rtt_"))
        return "rtt";
    if (reason.startsWith("ble_"))
        return "ble";
    if (reason.startsWith("serial_") || reason == "err_no_port")
        return "serial";
    if (reason.startsWith("net_") || reason.startsWith("err_hint_"))
        return "network";
    return "other";
}

/**
 * filteredLog() - 只导出本程序定义的日志格式，跳过外部文本和截断行
 * @file: 已打开的只读日志，读取至多 2 MiB
 *
 * Return: 仅含时间、事件、数字状态和可选分类的完整行。
 */
QByteArray filteredLog(QFile &file)
{
    static const QRegularExpression format(QStringLiteral(
        R"(^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z (start|stop|connected|disconnected|project_opened|project_saved|link_error) -?\d{1,10}( (conflict|permission|timeout|rtt|ble|serial|network|other))?$)"));
    const auto data = file.read(limit);
    QByteArray filtered;
    qsizetype pos = 0;
    while (pos < data.size()) {
        const auto end = data.indexOf('\n', pos);
        if (end < 0)
            break;
        if (end - pos >= 31 && end - pos <= 96) {
            const auto line = data.mid(pos, end - pos);
            if (format.match(QString::fromLatin1(line)).hasMatch())
                filtered += line + '\n';
        }
        pos = end + 1;
    }
    return filtered;
}

/**
 * dependencies() - 读取隔离解释器及受支持模块的版本号
 *
 * Context: 仅在用户要求导出时启动进程，最多等待启动和执行各一秒。
 * Return: 固定键的版本表，缺失和非数字版本为空。
 */
QJsonObject dependencies()
{
    QJsonObject result{{"Qt", qVersion()}};
    const QStringList packages{"pyserial", "openpyxl", "bleak", "pylink-square", "psutil"};
    result.insert("Python", QJsonValue::Null);
    for (const auto &name : packages)
        result.insert(name, QJsonValue::Null);
#ifdef Q_OS_WIN
    const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python");
#else
    const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python3");
#endif
    QProcess probe;
    probe.setStandardErrorFile(QProcess::nullDevice());
    probe.start(python, QStringList{"-I", "-B", "-c", R"(
import importlib.metadata, json, platform, sys
versions = {"Python": platform.python_version()}
for name in sys.argv[1:]:
    try:
        versions[name] = importlib.metadata.version(name)
    except importlib.metadata.PackageNotFoundError:
        pass
print(json.dumps(versions))
)"} + packages);
    if (!probe.waitForStarted(1000) || !probe.waitForFinished(1000)) {
        probe.kill();
        return result;
    }
    const auto values = QJsonDocument::fromJson(probe.read(2048)).object();
    static const QRegularExpression version(QStringLiteral(R"(^[0-9]{1,6}(\.[0-9]{1,6}){1,3}$)"));
    for (auto it = result.begin(); it != result.end(); ++it) {
        const auto text = values.value(it.key()).toString();
        if (it.key() != "Qt" && version.match(text).hasMatch())
            it.value() = text;
    }
    return result;
}

/**
 * checksum() - 计算 ZIP 条目要求的 CRC32
 * @bytes: 单个文件内容，最大 2 MiB 或配置键清单
 *
 * Return: 标准 IEEE CRC32。
 */
quint32 checksum(const QByteArray &bytes)
{
    quint32 crc = ~quint32(0);
    for (const auto byte : bytes) {
        crc ^= quint8(byte);
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
    }
    return ~crc;
}
}

void installCounters()
{
    static const auto previous = qInstallMessageHandler(countMessages);
    originalHandler = previous;
}

void note(const QString &profile, Event event, int status, const QString &reason)
{
    static const char *const labels[]{"start", "stop", "connected", "disconnected", "link_error",
                                       "project_opened", "project_saved"};
    if (event == Event::Start) {
        qtWarnings = 0;
        qtErrors = 0;
    }
    auto line = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toUtf8()
        + " " + labels[int(event)] + " " + QByteArray::number(status);
    if (event == Event::LinkFailure)
        line += " " + failureClass(reason);
    line += '\n';
    const auto path = profile + ".log";
    if (QFileInfo(path).isSymLink())
        return;
    if (QFileInfo(path).size() + line.size() > limit) {
        QFile::remove(path + ".3");
        for (int i = backups; i > 0; --i) {
            const auto source = i == 1 ? path : path + "." + QString::number(i - 1);
            if (QFileInfo(source).isFile() && !QFile::rename(source, path + "." + QString::number(i)))
                return;
        }
    }
    QFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Append))
        file.write(line);
}

QString bundle(const QSettings &settings, const QString &destination)
{
    const auto now = QDateTime::currentDateTimeUtc();
    const auto allKeys = settings.allKeys();
    QStringList keys;
    /* 仅补充固定的应用键名，未知插件键可能直接含有设备名或路径。 */
    auto known = Project::keys(true) + QStringList{"language", "theme", "appearance", "auto_update_check",
        "last_project_path", "recent_projects", "sessions", "history", "restore_last_project",
        "classic_appearance", "classic_palette", "window_geometry", "window_state"};
    known.removeDuplicates();
    for (const auto &key : std::as_const(known))
        if (allKeys.contains(key))
            keys << key;
    const QHash<QString, QStringList> choices{
        {"language", {"zh", "zh_tw", "en"}},
        {"theme", {"default", "mist", "dark", "one_half_lt", "one_half_dk", "solar_lt", "solar_dk",
                   "tango_dk", "campbell", "ubuntu", "moonlight", "aurora", "pine", "sunset"}},
        {"net_proto", {"Serial", "TCP Client", "TCP Server", "UDP", "UDP Multicast", "Virtual", "BLE", "RTT"}},
        {"encoding", {"UTF-8", "GBK", "GB2312", "GB18030", "Big5", "ASCII", "Latin-1"}},
        {"ts_format", {"absolute", "time", "relative", "epoch"}}
    };
    QJsonObject safe;
    for (auto it = choices.cbegin(); it != choices.cend(); ++it) {
        const auto value = settings.value(it.key()).toString();
        if (it.value().contains(value))
            safe[it.key()] = value;
    }
    for (const QString key : {"rx_hex", "tx_hex", "show_timestamp", "line_split", "auto_update_check"}) {
        const auto value = settings.value(key).toString().toLower();
        if (value == "true" || value == "false" || value == "0" || value == "1")
            safe[key] = value == "true" || value == "1";
    }
    QMap<QByteArray, QByteArray> entries;
    entries["system.json"] = QJsonDocument(QJsonObject{
        {"generated_at", now.toString(Qt::ISODateWithMs)}, {"platform", QSysInfo::prettyProductName()},
        {"machine", QSysInfo::currentCpuArchitecture()}, {"app_version", catalog()["version"]},
        {"qt_warnings", qint64(qtWarnings.load())}, {"qt_errors", qint64(qtErrors.load())},
        {"dependencies", dependencies()}}).toJson();
    entries["settings-redacted.json"] = QJsonDocument(QJsonObject{
        {"keys", QJsonArray::fromStringList(keys)}, {"key_count", int(allKeys.size())}, {"safe_values", safe}}).toJson();
    for (int i = 0; i <= backups; ++i) {
        const auto suffix = i ? "." + QString::number(i) : QString();
        QFile log(settings.fileName() + ".log" + suffix);
        if (!QFileInfo(log).isSymLink() && log.open(QIODevice::ReadOnly))
            entries["logs/commtool.log" + suffix.toLatin1()] = filteredLog(log);
    }
    QSaveFile file(destination);
    if (!file.open(QIODevice::WriteOnly))
        return file.errorString();
    QByteArray index;
    QDataStream out(&file), central(&index, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    central.setByteOrder(QDataStream::LittleEndian);
    const auto date = now.date();
    const auto time = now.time();
    const quint16 day = ((date.year() - 1980) << 9) | (date.month() << 5) | date.day();
    const quint16 clock = (time.hour() << 11) | (time.minute() << 5) | (time.second() >> 1);
    constexpr quint16 zero = 0;
    for (auto it = entries.cbegin(); it != entries.cend(); ++it) {
        const auto &name = it.key();
        const auto &data = it.value();
        const quint32 offset = file.pos(), size = data.size(), crc = checksum(data);
        /* ZIP 方法 8 只使用 DEFLATE 负载，去掉 Qt 长度、zlib 头和 Adler 校验。 */
        QByteArray packed;
#ifndef QT_NO_COMPRESS
        if (!data.isEmpty()) {
            const auto block = qCompress(data);
            if (block.size() > 10 && block.size() - 10 < data.size())
                packed = block.mid(6, block.size() - 10);
        }
#endif
        const auto &payload = packed.isEmpty() ? data : packed;
        const quint16 method = packed.isEmpty() ? 0 : 8;
        out << quint32(0x04034b50);
        central << quint32(0x02014b50) << quint16(20);
        for (auto *stream : {&out, &central})
            *stream << quint16(20) << zero << method << clock << day << crc << quint32(payload.size()) << size
                    << quint16(name.size()) << zero;
        central << zero << zero << zero << quint32(0) << offset;
        central.writeRawData(name.constData(), name.size());
        out.writeRawData(name.constData(), name.size());
        out.writeRawData(payload.constData(), payload.size());
    }
    const quint32 start = file.pos();
    out.writeRawData(index.constData(), index.size());
    out << quint32(0x06054b50) << zero << zero << quint16(entries.size()) << quint16(entries.size())
        << quint32(index.size()) << start << zero;
    if (out.status() != QDataStream::Ok || central.status() != QDataStream::Ok || !file.commit())
        return file.errorString();
    return {};
}
}
