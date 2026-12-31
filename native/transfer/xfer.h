/*
 * xfer.h - 原始字节流、XMODEM 和单文件 YMODEM 异步传输。
 *
 * 一个对象只处理一个文件，所有方法和发送回调在同一事件循环调用。
 */
#pragma once
#include <QFile>
#include <QSaveFile>
#include <QTimer>
#include <functional>

class Xfer final : public QObject {
    Q_OBJECT
public:
    using Writer = std::function<QString(const QByteArray &)>;

    /**
     * Xfer() - 准备一次传输的发送回调和超时计时器
     * @writer: 同步接收本次发送的借用字节，成功返回空串，失败返回原因
     * @parent: 管理任务生命周期的对象，传输中不可同步销毁本对象
     */
    Xfer(Writer writer, QObject *parent = nullptr);

    /**
     * start() - 打开文件并开始握手，接收成功后才替换目标
     * @path: 本地文件，接收时只用此路径，忽略对端提供的路径
     * @mode: xmodem、xmodem-crc、xmodem1k、ymodem 或 raw
     * @send: 发送为真，原始模式只发不收
     * @chunk: 原始模式每块 1 至 65535 字节
     * @delayMs: 原始模式块间等待 0 至 10000 毫秒
     *
     * Return: 开始成功时为空，失败返回文件或参数错误且不发完成信号。
     */
    QString start(const QString &path, const QString &mode, bool send,
                  int chunk = 1024, int delayMs = 0);

    /**
     * feed() - 按接收顺序排入字节，自动拼接拆开的块和控制字
     * @data: 接收原文，函数返回后不再依赖调用方缓冲区
     */
    void feed(const QByteArray &data);

    /**
     * cancel() - 同步停止定时器，取消临时文件，不再发包
     */
    void cancel();

    /**
     * crc16() - 计算 XMODEM 块的 CRC
     * @data: 不含序号和头字节的填充后数据
     *
     * Return: 初值零，多项式 0x1021，不反转的 16 位结果。
     */
    static quint16 crc16(const QByteArray &data);

signals:
    /**
     * progress() - 已确认发送或已写入的文件进度
     * @done: 累计有效字节数
     * @total: 预期文件大小，未知为 -1
     */
    void progress(qint64 done, qint64 total);

    /**
     * finished() - 文件关闭并完成或终止本次传输
     * @error: 空串为成功，取消时为 __cancelled__，其余为错误原因
     * @bytes: 已完成字节数
     * @name: 对端文件名，仅供显示，不作为路径
     */
    void finished(QString error, qint64 bytes, QString name);

private:
    enum class Phase { Idle, Raw, Start, Header, DataStart, Data, End, BatchStart, Batch, Done };
    void pump();
    void expire();
    void finish(QString error = {});
    void writeRaw();
    bool write(const QByteArray &data);
    void waitFor(Phase phase);
    void sendBlock(Phase phase, const QByteArray &frame);
    void nextBlock();
    void reply(quint8 code);
    void retry();
    bool receive();
    void reject();
    void accept(quint8 number, const QByteArray &payload);

    Writer writer_;
    Phase phase_ = Phase::Idle;
    QTimer timeout_, pending_;
    QFile source_;
    QSaveFile destination_;
    QByteArray buffer_, last_;
    QString name_;
    qint64 done_ = 0, total_ = -1;
    bool send_ = false, crc_ = true, ymodem_ = false;
    int number_ = 1, chunk_ = 128, delay_ = 0, valid_ = 0, retries_ = 0;
};
