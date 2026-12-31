/*
 * worker_channel.cpp - 父进程侧的任务帧收发、超时与进程回收。
 * 不记录用户负载，子进程的标准错误与协议管道分离。
 */

#include "worker_channel.h"

#include <QDir>
#include <QJsonDocument>
#include <QPointer>
#include <QtEndian>

namespace {

constexpr qsizetype Prefix = 2 * sizeof(quint32);
constexpr qsizetype MaxFrame = Prefix + WorkerChannel::MaxHeader + WorkerChannel::MaxPayload;

/**
 * encode() - 将 JSON 头和原始负载编码为有界任务帧
 * @header: 控制字段，压缩为 UTF-8 后不得超过 4 KiB
 * @payload: 原始字节，最多 1 MiB
 *
 * Return: 独立的帧缓冲，超限时为空。
 */
QByteArray encode(const QJsonObject &header, const QByteArray &payload)
{
    const QByteArray json = QJsonDocument(header).toJson(QJsonDocument::Compact);
    if (json.size() > WorkerChannel::MaxHeader || payload.size() > WorkerChannel::MaxPayload)
        return {};
    QByteArray frame(Prefix, Qt::Uninitialized);
    qToBigEndian<quint32>(quint32(json.size() + payload.size()), frame.data());
    qToBigEndian<quint32>(quint32(json.size()), frame.data() + sizeof(quint32));
    frame += json;
    frame += payload;
    return frame;
}

} /* namespace */

WorkerChannel::WorkerChannel(QObject *parent)
    : QObject(parent), process_(this), timer_(this)
{
    timer_.setSingleShot(true);
    timer_.setTimerType(Qt::PreciseTimer);
    process_.setStandardErrorFile(QProcess::nullDevice());
    connect(&timer_, &QTimer::timeout, this, [this] {
        if (phase_ == Phase::Stopping)
            process_.kill();
        else if (phase_ == Phase::Handshake || phase_ == Phase::Waiting)
            shutdown("timeout");
    });
    connect(&process_, &QProcess::started, this, [this] {
        if (phase_ == Phase::Stopping) {
            process_.kill();
            return;
        }
        const auto hello = encode({{"v", Protocol}, {"op", "hello"}}, {});
        if (process_.write(hello) != hello.size())
            shutdown("write");
    });
    connect(&process_, &QProcess::readyReadStandardOutput, this, &WorkerChannel::readFrame);
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            if (phase_ != Phase::Stopping)
                reason_ = "start";
            finish();
        } else if (error == QProcess::WriteError || error == QProcess::ReadError) {
            shutdown("io");
        }
    });
    connect(&process_, &QProcess::finished, this, [this] {
        if (phase_ != Phase::Stopping)
            reason_ = "exited";
        finish();
    });
}

WorkerChannel::~WorkerChannel()
{
    timer_.stop();
    process_.disconnect(this);
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(1000);
    }
}

bool WorkerChannel::start(const QString &program, const QStringList &arguments, int timeoutMs)
{
    if (phase_ != Phase::Idle || !QDir::isAbsolutePath(program) || timeoutMs <= 0)
        return false;
    reason_.clear();
    input_.clear();
    phase_ = Phase::Handshake;
    timer_.start(timeoutMs);
    process_.start(program, arguments);
    return true;
}

quint64 WorkerChannel::request(const QString &session, quint64 generation,
                               const QString &operation, const QByteArray &payload,
                               int timeoutMs)
{
    if (phase_ != Phase::Ready || session.isEmpty() || operation.isEmpty() ||
        operation == "hello" || operation == "ready" || timeoutMs <= 0 ||
        session.size() > MaxHeader || operation.size() > MaxHeader || payload.size() > MaxPayload)
        return 0;
    if (++nextId_ == 0)
        ++nextId_;
    const quint64 id = nextId_;
    const QJsonObject header{{"v", Protocol}, {"op", operation}, {"id", QString::number(id)},
                             {"session", session}, {"generation", QString::number(generation)},
                             {"timeout_ms", timeoutMs}};
    const auto frame = encode(header, payload);
    if (frame.isEmpty())
        return 0;
    pending_ = header;
    phase_ = Phase::Waiting;
    timer_.start(timeoutMs);
    if (process_.write(frame) != frame.size())
        shutdown("write");
    return id;
}

void WorkerChannel::cancel()
{
    if (phase_ == Phase::Handshake || phase_ == Phase::Waiting)
        shutdown("cancelled");
}

void WorkerChannel::stop()
{
    if (phase_ == Phase::Ready)
        shutdown({});
    else
        cancel();
}

/**
 * readFrame() - 累积不完整的前缀和负载，校验单次响应的版本和归属
 *
 * 单请求通道在收到完整响应前不会提交下一条请求，多出的字节视为协议错误。
 */
void WorkerChannel::readFrame()
{
    if (phase_ == Phase::Stopping || phase_ == Phase::Idle) {
        process_.readAllStandardOutput();
        return;
    }
    if (phase_ == Phase::Ready || process_.bytesAvailable() > MaxFrame - input_.size()) {
        shutdown("protocol");
        return;
    }
    input_ += process_.readAllStandardOutput();
    if (input_.size() < Prefix)
        return;
    const qsizetype total = qFromBigEndian<quint32>(input_.constData());
    const qsizetype headerSize = qFromBigEndian<quint32>(input_.constData() + sizeof(quint32));
    if (headerSize < 2 || headerSize > MaxHeader || total < headerSize ||
        total - headerSize > MaxPayload || input_.size() > Prefix + total) {
        shutdown("protocol");
        return;
    }
    if (input_.size() < Prefix + total)
        return;
    const auto header = QJsonDocument::fromJson(input_.mid(Prefix, headerSize)).object();
    const auto payload = input_.mid(Prefix + headerSize);
    input_.clear();
    if (header.value("v") != QJsonValue(Protocol)) {
        shutdown("protocol");
        return;
    }
    if (phase_ == Phase::Handshake) {
        if (header.value("op").toString() != "ready" || !payload.isEmpty() || header.contains("error")) {
            shutdown("protocol");
            return;
        }
        timer_.stop();
        phase_ = Phase::Ready;
        emit ready();
        return;
    }
    for (const auto &key : {"op", "id", "session", "generation"}) {
        if (header.value(key) != pending_.value(key)) {
            shutdown("protocol");
            return;
        }
    }
    if (header.contains("error") && !header.value("error").isString()) {
        shutdown("protocol");
        return;
    }
    timer_.stop();
    pending_ = {};
    phase_ = Phase::Ready;
    emit completed(nextId_, payload, header.value("error").toString());
}

/**
 * shutdown() - 结束当前任务并阻止新请求，最终通知由 finish() 统一发出
 * @reason: 空串为正常关闭，其他错误要求立即终止进程
 */
void WorkerChannel::shutdown(const QString &reason)
{
    if (phase_ == Phase::Stopping || phase_ == Phase::Idle)
        return;
    phase_ = Phase::Stopping;
    reason_ = reason;
    timer_.stop();
    if (process_.state() == QProcess::NotRunning) {
        finish();
    } else if (reason.isEmpty()) {
        timer_.start(250);
        process_.closeWriteChannel();
    } else {
        process_.kill();
    }
}

/**
 * finish() - 回收通道状态，确保失败请求只结算一次
 *
 * 先结算在途请求再通知停止，防止完成回调提前重新启动并复用旧状态。
 */
void WorkerChannel::finish()
{
    if (phase_ == Phase::Idle)
        return;
    timer_.stop();
    phase_ = Phase::Stopping;
    input_.clear();
    if (!pending_.isEmpty()) {
        pending_ = {};
        const QPointer<WorkerChannel> guard(this);
        emit completed(nextId_, {}, reason_);
        if (!guard)
            return;
    }
    phase_ = Phase::Idle;
    emit stopped(reason_);
}
