/*
 * script_runner.cpp - 脚本进程的握手、按需收流和发送背压。
 *
 * 管道每次只处理一个请求，前两个大端 uint32 分别为总长和 JSON 头长，
 * 后跟 JSON 头和原始字节。会话和代次由父进程绑定，不接受子进程指定。
 */
#include "automation/script_runner.h"
#include "session/session_store.h"
#include <QFile>
#include <QJsonDocument>
#include <QtEndian>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

namespace {
constexpr qsizetype MaxBuffer = 1 << 20;
constexpr qsizetype MaxHeader = 4096;
}

ScriptRunner::ScriptRunner(SessionStore &sessions, QObject *parent)
    : QObject(parent), sessions_(sessions), id_(sessions.current().id),
      generation_(sessions.current().generation)
{
    timer_.setSingleShot(true);
    timer_.setTimerType(Qt::PreciseTimer);
    connect(&timer_, &QTimer::timeout, this, [this] {
        if (started_)
            reply();
        else
            finish("error", "Script worker handshake timed out");
    });
    connect(&process_, &QProcess::readyReadStandardOutput, this, &ScriptRunner::dispatch);
    connect(&process_, &QProcess::errorOccurred, this, [this] {
        finish("error", process_.errorString());
    });
    connect(&process_, &QProcess::finished, this, [this] {
        finish("error", "Script worker disconnected");
        closeGroup();
        deleteLater();
    });
}

ScriptRunner::~ScriptRunner()
{
    process_.disconnect(this);
    closeGroup();
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(1000);
    }
}

/**
 * bindGroup() - 在交付代码前确认解释器拥有独立的可回收进程组
 *
 * Return: 进程和普通子进程可随本轮一并回收时为真。
 */
bool ScriptRunner::bindGroup()
{
    const auto pid = process_.processId();
    if (pid <= 0)
        return false;
#ifdef Q_OS_WIN
    job_ = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        return false;
    const auto child = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, DWORD(pid));
    if (!child)
        return false;
    const bool ok = AssignProcessToJobObject(job_, child);
    CloseHandle(child);
    return ok;
#else
    if (::getpgid(pid_t(pid)) != pid)
        return false;
    group_ = pid;
    return true;
#endif
}

/**
 * closeGroup() - 仅回收本轮握手时绑定的进程组，重复调用无操作
 */
void ScriptRunner::closeGroup()
{
#ifdef Q_OS_WIN
    if (job_) {
        CloseHandle(job_);
        job_ = nullptr;
    }
#else
    if (group_ > 0) {
        ::kill(-pid_t(group_), SIGKILL);
        group_ = 0;
    }
#endif
}

void ScriptRunner::start(const QString &code)
{
    QFile script(":/script_worker.py");
    if (!script.open(QIODevice::ReadOnly))
        return finish("error", script.errorString());
    code_ = code.toUtf8();
    if (code_.size() > MaxBuffer)
        return finish("error", "Script exceeds 1 MiB");
#ifdef Q_OS_WIN
    const QString python = qEnvironmentVariable("COMMTOOL_PYTHON", "python");
#else
    const QString python = qEnvironmentVariable("COMMTOOL_PYTHON", "python3");
#endif
    process_.setStandardErrorFile(QProcess::nullDevice());
    timer_.start(5000);
    process_.start(python, {"-I", "-B", "-u", "-X", "utf8", "-c", QString::fromUtf8(script.readAll())});
}

/**
 * index() - 按稳定标识重新定位脚本的连接
 *
 * Return: 当前下标，已断开或被替换时为 -1。
 */
int ScriptRunner::index() const
{
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto &s = sessions_.at(i);
        if (s.id == id_ && s.open && s.generation == generation_)
            return i;
    }
    return -1;
}

bool ScriptRunner::valid() const
{
    return !done_ && index() >= 0 && sessions_.task(id_) == "script";
}

/**
 * begin() - 等待旧 Modbus 请求的隔离时间，期间不得向脚本交付收发
 */
void ScriptRunner::begin()
{
    if (!valid())
        return stop();
    const auto wait = sessions_.quietMs(id_);
    if (wait > 0) {
        QTimer::singleShot(wait, Qt::PreciseTimer, this, &ScriptRunner::begin);
        return;
    }
    started_ = true;
    reply(code_);
    code_.clear();
}

/**
 * dispatch() - 校验一帧请求，发送或排入限时接收
 */
void ScriptRunner::dispatch()
{
    if (!valid())
        return stop();
    buffer_ += process_.readAllStandardOutput();
    if (buffer_.size() < 8)
        return;
    const auto length = qFromBigEndian<quint32>(buffer_.data());
    const auto header = qFromBigEndian<quint32>(buffer_.data() + 4);
    if (header > MaxHeader || length < header || length - header > MaxBuffer
        || !request_.isEmpty() || buffer_.size() > length + 8)
        return finish("error", "Invalid script frame");
    if (buffer_.size() < length + 8)
        return;
    request_ = QJsonDocument::fromJson(buffer_.mid(8, header)).object();
    const auto payload = buffer_.mid(8 + header);
    buffer_.clear();
    const QString op = request_["op"].toString();
    if (request_["v"].toInt() != 1 || request_["id"].toInt() != ++serial_
        || (op == "ready") == started_)
        return finish("error", "Invalid script request");
    passed_ = request_["passed"].toInt();
    failed_ = request_["failed"].toInt();
    if (op == "ready") {
        timer_.stop();
        if (!bindGroup())
            return finish("error", "Cannot isolate script process group");
        begin();
    } else if (op == "recv") {
        const auto timeout = request_["timeout"].toInteger(-1);
        if (timeout < 0)
            return finish("error", "Invalid receive timeout");
        if (!timeout && request_["snapshot"].toBool()) {
            /* 只取此刻已在队列中的数据，跨块匹配不续期，普通 recv 仍按块读取。 */
            QByteArray bytes;
            bytes.reserve(queued_);
            while (!pending_.isEmpty())
                bytes += pending_.dequeue();
            queued_ = 0;
            reply(bytes);
        } else if (!pending_.isEmpty()) {
            const auto data = pending_.dequeue();
            queued_ -= data.size();
            reply(data);
        } else if (timeout == 0) {
            reply();
        } else {
            timer_.start(int(qMin<qint64>(timeout, INT_MAX)));
        }
    } else if (op == "send") {
        const bool ok = !payload.isEmpty() && sessions_.sendBytesAt(index(), payload).isEmpty();
        reply(ok ? "1" : "0");
    } else if (op == "log") {
        emit output(QString::fromUtf8(payload));
        reply();
    } else if (op == "truncated") {
        warnTruncated();
        reply();
    } else if (op == "done") {
        reply();
        finish(QString::fromLatin1(payload));
    } else {
        finish("error", "Unknown script operation");
    }
}

/**
 * reply() - 回送当前请求的确认帧，在确认前工作进程不得发起下一次请求
 * @payload: 结果字节，复制入进程写队列
 */
void ScriptRunner::reply(const QByteArray &payload)
{
    if (done_)
        return;
    timer_.stop();
    const auto header = QJsonDocument(request_).toJson(QJsonDocument::Compact);
    request_ = {};
    QByteArray frame(8, Qt::Uninitialized);
    qToBigEndian<quint32>(header.size() + payload.size(), frame.data());
    qToBigEndian<quint32>(header.size(), frame.data() + 4);
    frame += header;
    frame += payload;
    if (process_.write(frame) != frame.size())
        finish("error", process_.errorString());
}

void ScriptRunner::feed(const QByteArray &data)
{
    if (data.isEmpty() || !valid() || sessions_.quietMs(id_) > 0)
        return;
    if (data.size() > MaxBuffer)
        warnTruncated();
    const auto chunk = data.right(MaxBuffer);
    if (request_.value("op").toString() == "recv")
        return reply(chunk);
    while (queued_ + chunk.size() > MaxBuffer) {
        queued_ -= pending_.dequeue().size();
        warnTruncated();
    }
    queued_ += chunk.size();
    pending_.enqueue(chunk);
}

/**
 * warnTruncated() - 脚本整个运行期间只提示一次接收截断
 */
void ScriptRunner::warnTruncated()
{
    if (truncated_)
        return;
    truncated_ = true;
    emit output("⚠ 接收缓冲超过 1024 KB 已截断最旧数据，若匹配模式恰好跨越截断点将匹配不到");
}

void ScriptRunner::stop()
{
    finish("stopped");
}

/**
 * finish() - 先使请求失效再终止解释器，避免退出信号二次结算
 * @result: 脚本结束原因
 * @error: 进程或协议错误说明，可为空
 */
void ScriptRunner::finish(const QString &result, const QString &error)
{
    if (done_)
        return;
    done_ = true;
    timer_.stop();
    if (process_.state() == QProcess::NotRunning) {
        deleteLater();
    } else if (result == "stopped" || !error.isEmpty()) {
        closeGroup();
        process_.kill();
    } else {
        process_.closeWriteChannel();
        QTimer::singleShot(250, &process_, &QProcess::kill);
    }
    if (!error.isEmpty())
        emit output(error);
    emit finished(result, passed_, failed_);
}
