/*
 * xfer.cpp - 事件驱动的 XMODEM、YMODEM 与原始文件传输。
 *
 * 线路只在所属线程收发。协议每次只保留待确认的单块，接收写临时文件，
 * 超时和取消不覆盖原文件。YMODEM 文件名仅作显示，不能决定本地路径。
 */
#include "transfer/xfer.h"
#include <QFileInfo>
#include <QtEndian>
#include <numeric>

namespace {
constexpr quint8 soh = 0x01, stx = 0x02, eot = 0x04, ack = 0x06, nak = 0x15;
constexpr quint8 can = 0x18, requestCrc = 0x43, padding = 0x1a;
constexpr int startMs = 3000, blockMs = 2000, maxStart = 20, maxBlock = 10;

/**
 * checkBytes() - 按起传协商方式生成块尾校验
 * @payload: 已补齐的 128 或 1024 字节
 * @crc: 为真使用 CRC，否则使用八位和
 *
 * Return: 一个校验字节或大端 CRC 双字节。
 */
QByteArray checkBytes(const QByteArray &payload, bool crc)
{
    if (!crc)
        return QByteArray(1, char(std::accumulate(payload.cbegin(), payload.cend(), 0)));
    const auto n = Xfer::crc16(payload);
    return QByteArray(1, char(n >> 8)) + char(n);
}

/**
 * packet() - 构造一个待确认块
 * @number: 序号，按 256 取模
 * @payload: 已补齐的块
 * @crc: 使用 CRC 或校验和
 *
 * Return: 包括头、序号及其反码、载荷和校验的完整帧。
 */
QByteArray packet(int number, const QByteArray &payload, bool crc)
{
    QByteArray out(1, payload.size() == 128 ? char(soh) : char(stx));
    out += char(number);
    out += char(255 - number);
    return out + payload + checkBytes(payload, crc);
}
}

quint16 Xfer::crc16(const QByteArray &data)
{
    quint16 value = 0;
    for (quint8 b : data) {
        value ^= quint16(b << 8);
        for (int i = 0; i < 8; ++i)
            value = quint16((value << 1) ^ ((value & 0x8000) ? 0x1021 : 0));
    }
    return value;
}

Xfer::Xfer(Writer writer, QObject *parent)
    : QObject(parent), writer_(std::move(writer))
{
    pending_.setSingleShot(true);
    timeout_.setSingleShot(true);
    connect(&pending_, &QTimer::timeout, this, &Xfer::pump);
    connect(&timeout_, &QTimer::timeout, this, &Xfer::expire);
}

QString Xfer::start(const QString &path, const QString &mode, bool send, int chunk, int delayMs)
{
    const QStringList modes{"xmodem", "xmodem-crc", "xmodem1k", "ymodem", "raw"};
    if (!writer_ || phase_ != Phase::Idle || !modes.contains(mode) || (mode == "raw" && !send))
        return "invalid transfer mode";
    send_ = send;
    crc_ = mode != "xmodem";
    ymodem_ = mode == "ymodem";
    chunk_ = mode == "raw" ? qBound(1, chunk, 65535) : (ymodem_ || mode == "xmodem1k") ? 1024 : 128;
    delay_ = qBound(0, delayMs, 10000);
    if (send_) {
        source_.setFileName(path);
        if (!source_.open(QFile::ReadOnly))
            return source_.errorString();
        total_ = source_.size();
    } else {
        destination_.setFileName(path);
        if (!destination_.open(QFile::WriteOnly))
            return destination_.errorString();
    }
    phase_ = mode == "raw" ? Phase::Raw : Phase::Start;
    pending_.start(0);
    return {};
}

void Xfer::feed(const QByteArray &data)
{
    if (phase_ == Phase::Done || phase_ == Phase::Raw || phase_ == Phase::Idle || data.isEmpty())
        return;
    if (buffer_.size() + data.size() > 4 * 1024 * 1024)
        return finish("input buffer limit reached");
    buffer_.append(data);
    if (!pending_.isActive())
        pending_.start(0);
}

void Xfer::cancel()
{
    finish("__cancelled__");
}

/**
 * finish() - 只发送一次完成通知，失败时放弃接收文件
 * @error: 协议错误、取消标识或空串
 */
void Xfer::finish(QString error)
{
    if (phase_ == Phase::Done || phase_ == Phase::Idle)
        return;
    phase_ = Phase::Done;
    timeout_.stop();
    pending_.stop();
    source_.close();
    if (destination_.isOpen()) {
        if (!error.isEmpty())
            destination_.cancelWriting();
        if (!destination_.commit() && error.isEmpty())
            error = destination_.errorString();
    }
    emit finished(error, done_, name_);
}

/**
 * pump() - 按到达顺序消费粘连的控制字或完整帧
 */
void Xfer::pump()
{
    if (phase_ == Phase::Done || phase_ == Phase::Idle)
        return;
    if (phase_ == Phase::Raw)
        return writeRaw();
    if (phase_ == Phase::Start && !timeout_.isActive())
        waitFor(Phase::Start);
    int budget = 64;
    while (phase_ != Phase::Done && !buffer_.isEmpty() && budget-- > 0) {
        if (send_) {
            const auto c = quint8(buffer_.front());
            buffer_.remove(0, 1);
            reply(c);
        } else if (!receive()) {
            return;
        }
    }
    if (phase_ != Phase::Done && !buffer_.isEmpty())
        pending_.start(0);
}

/**
 * writeRaw() - 分块发送原文，遇到串口队列暂满时从本块继续
 */
void Xfer::writeRaw()
{
    for (int n = 0; n < 32 && phase_ == Phase::Raw; ++n) {
        if (done_ >= total_)
            return finish();
        if (last_.isEmpty()) {
            const auto want = qMin<qint64>(total_ - done_, chunk_);
            last_ = source_.read(want);
            if (last_.size() != want)
                return finish(source_.errorString());
        }
        const auto error = writer_(last_);
        if (phase_ == Phase::Done)
            return;
        if (!error.isEmpty()) {
            if (error.startsWith("Serial output buffer limit reached") && ++retries_ <= 6000)
                return pending_.start(20);
            return finish(error);
        }
        retries_ = 0;
        done_ += last_.size();
        last_.clear();
        emit progress(done_, total_);
        if (done_ == total_)
            return finish();
        if (delay_)
            break;
    }
    if (phase_ == Phase::Raw)
        pending_.start(delay_);
}

/**
 * write() - 同步交付一个协议帧，发送失败立即结束任务
 * @data: 完整控制字或传输块
 *
 * Return: 发送成功且任务未被同步取消时为真。
 */
bool Xfer::write(const QByteArray &data)
{
    const auto error = writer_(data);
    if (!error.isEmpty())
        finish(error);
    return phase_ != Phase::Done;
}

/**
 * waitFor() - 等待起传、下一文件或批次结束握手
 * @phase: Start、DataStart 或 BatchStart
 */
void Xfer::waitFor(Phase phase)
{
    phase_ = phase;
    retries_ = 0;
    timeout_.start(startMs);
    if (!send_)
        write(QByteArray(1, char(crc_ ? requestCrc : nak)));
}

/**
 * sendBlock() - 缓存完整帧，重发时不重新读取源文件
 * @phase: 当前等待确认的协议阶段
 * @frame: 含校验的数据块或单字节 EOT
 */
void Xfer::sendBlock(Phase phase, const QByteArray &frame)
{
    phase_ = phase;
    last_ = frame;
    retries_ = 0;
    timeout_.start(blockMs);
    write(last_);
}

/**
 * nextBlock() - 读取下一块，剩余不超过 128 字节时使用短块
 */
void Xfer::nextBlock()
{
    if (done_ >= total_)
        return sendBlock(Phase::End, QByteArray(1, char(eot)));
    const int size = total_ - done_ <= 128 ? 128 : chunk_;
    valid_ = int(qMin<qint64>(total_ - done_, size));
    const auto data = source_.read(valid_);
    if (data.size() != valid_)
        return finish(source_.errorString());
    sendBlock(Phase::Data, packet(number_, data.leftJustified(size, char(padding)), crc_));
}

/**
 * reply() - 推进发送端握手、数据、结束与批次关闭阶段
 * @code: 对端单字节应答
 */
void Xfer::reply(quint8 code)
{
    if (code == can)
        return cancel();
    if (phase_ == Phase::Start || phase_ == Phase::DataStart || phase_ == Phase::BatchStart) {
        if (code != requestCrc && (code != nak || crc_))
            return retry();
        crc_ = code == requestCrc;
        if (phase_ == Phase::Start && ymodem_) {
            const auto metadata = '\0' + QByteArray::number(total_) + " 0" + '\0';
            auto base = QFileInfo(source_).fileName().toUtf8();
            if (base.size() + metadata.size() > 128) {
                base.truncate(128 - metadata.size());
                while (!base.isEmpty() && !base.isValidUtf8())
                    base.chop(1);
            }
            return sendBlock(Phase::Header, packet(0, (base + metadata).leftJustified(128, '\0'), true));
        }
        if (phase_ == Phase::BatchStart)
            return sendBlock(Phase::Batch, packet(0, QByteArray(128, '\0'), true));
        return nextBlock();
    }
    if (code != ack)
        return retry();
    if (phase_ == Phase::Header)
        return waitFor(Phase::DataStart);
    if (phase_ == Phase::End && ymodem_)
        return waitFor(Phase::BatchStart);
    if (phase_ == Phase::End || phase_ == Phase::Batch)
        return finish();
    done_ += valid_;
    number_ = (number_ + 1) & 255;
    emit progress(done_, total_);
    if (phase_ != Phase::Done)
        nextBlock();
}

/**
 * retry() - 起传最多二十轮，单块最多十次，文件已确认后允许缺少批次结束
 */
void Xfer::retry()
{
    const bool opening = phase_ == Phase::Start || phase_ == Phase::DataStart || phase_ == Phase::BatchStart;
    if (++retries_ >= (opening ? maxStart : maxBlock)) {
        if (phase_ == Phase::BatchStart || phase_ == Phase::Batch)
            return finish();
        if (opening)
            return finish(send_ ? "no start char from receiver" : "no response from sender");
        return finish(phase_ == Phase::End ? "EOT not acknowledged" :
                      QString("block %1 not acknowledged").arg(phase_ == Phase::Header ? 0 : number_));
    }
    timeout_.start(opening ? startMs : blockMs);
    if (!send_)
        write(QByteArray(1, char(crc_ ? requestCrc : nak)));
    else if (!opening)
        write(last_);
}

/**
 * expire() - 到期重发或丢弃未收完的块并请求重传
 */
void Xfer::expire()
{
    if (phase_ == Phase::Done)
        return;
    if (!send_ && (phase_ == Phase::Data || !buffer_.isEmpty()))
        return reject();
    retry();
}

/**
 * reject() - 放弃损坏块并发送 NAK，连续失败有界退出
 */
void Xfer::reject()
{
    buffer_.clear();
    if (++retries_ >= maxBlock)
        return finish("timeout waiting for block");
    timeout_.start(blockMs);
    write(QByteArray(1, char(nak)));
}

/**
 * receive() - 完整帧到齐后校验并提交，半帧保留到下一次读取
 *
 * Return: 当前帧已消费且可继续处理时为真。
 */
bool Xfer::receive()
{
    const auto header = quint8(buffer_.front());
    if (header == can) {
        cancel();
        return false;
    }
    if (header == eot && (!ymodem_ || phase_ != Phase::Start)) {
        buffer_.remove(0, 1);
        if (total_ >= 0 && done_ < total_) {
            finish("file ended before declared size");
            return false;
        }
        if (!write(QByteArray(1, char(ack))))
            return false;
        if (ymodem_)
            waitFor(Phase::BatchStart);
        else
            finish();
        return true;
    }
    if (header != soh && header != stx) {
        reject();
        return false;
    }
    const int size = header == soh ? 128 : 1024;
    const int n = 3 + size + (crc_ ? 2 : 1);
    if (buffer_.size() < n) {
        timeout_.start(blockMs);
        return false;
    }
    const auto seq = quint8(buffer_[1]);
    const auto payload = buffer_.mid(3, size);
    if (seq + quint8(buffer_[2]) != 255 || checkBytes(payload, crc_) != buffer_.mid(3 + size, n - 3 - size)) {
        reject();
        return false;
    }
    buffer_.remove(0, n);
    retries_ = 0;
    accept(seq, payload);
    return true;
}

/**
 * accept() - 解析文件头并仅将新序号的有效字节写入临时文件
 * @number: 已验证反码和校验值的块号
 * @payload: 含尾部填充的完整载荷
 */
void Xfer::accept(quint8 number, const QByteArray &payload)
{
    if (ymodem_ && (phase_ == Phase::Start || phase_ == Phase::BatchStart)) {
        if (number != 0)
            return finish("bad YMODEM header block");
        const auto nul = payload.indexOf('\0');
        if (nul < 0)
            return finish("bad YMODEM header block");
        if (phase_ == Phase::BatchStart || !nul) {
            if (write(QByteArray(1, char(ack))))
                finish();
            return;
        }
        name_ = QString::fromUtf8(payload.left(nul));
        const auto metadata = payload.mid(nul + 1).split('\0').first().trimmed();
        bool ok = false;
        const auto size = metadata.split(' ').first().toLongLong(&ok);
        total_ = ok && size >= 0 ? size : -1;
        if (write(QByteArray(1, char(ack))))
            waitFor(Phase::DataStart);
        return;
    }
    if (number != number_ && number != ((number_ - 1) & 255))
        return finish(QString("block sequence error: got %1 expected %2").arg(number).arg(number_));
    if (number == number_) {
        const auto n = total_ < 0 ? payload.size() : qMin<qint64>(total_ - done_, payload.size());
        if (destination_.write(payload.constData(), n) != n)
            return finish(destination_.errorString());
        done_ += n;
        number_ = (number_ + 1) & 255;
        emit progress(done_, total_);
        if (phase_ == Phase::Done)
            return;
    }
    if (phase_ == Phase::DataStart && number == 0) {
        if (write(QByteArray(1, char(ack))))
            waitFor(Phase::DataStart);
        return;
    }
    phase_ = Phase::Data;
    timeout_.start(blockMs);
    write(QByteArray(1, char(ack)));
}
