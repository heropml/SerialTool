/*
 * worker_channel.h - CommTool 独立任务进程的异步握手和单请求通道。
 *
 * 每个通道独占一个 QProcess，所有接口由通道所属事件循环串行调用。
 * 标准输入输出只传二进制帧。工作进程应重定向用户脚本输出，不得混入协议。
 * 帧由两个大端 32 位长度、UTF-8 JSON 头、原始字节组成。第一个长度为
 * JSON 和负载的总字节数，第二个为 JSON 字节数。握手 hello/ready 无负载。
 * 响应须原样带回 v、id、session、generation、op，可加 error 字符串。
 */
#pragma once

#include <QJsonObject>
#include <QProcess>
#include <QTimer>

class WorkerChannel final : public QObject {
    Q_OBJECT

public:
    static constexpr int Protocol = 1;
    static constexpr qsizetype MaxHeader = 4096;
    static constexpr qsizetype MaxPayload = 1024 * 1024;

    /**
     * WorkerChannel() - 建立未启动的任务通道
     * @parent: 接管通道所有权的父对象，可为空
     */
    explicit WorkerChannel(QObject *parent = nullptr);

    /**
     * ~WorkerChannel() - 最后回收仍在运行的进程，不再通知调用方
     *
     * Context: 可能等待系统回收进程，正常退出应先 stop() 并等待 stopped()。
     */
    ~WorkerChannel() override;

    /**
     * start() - 异步启动指定的兼容进程并校验版本
     * @program: 调用方选定的工作进程可执行文件，使用绝对路径
     * @arguments: 逐项传递的启动参数，不经 shell
     * @timeoutMs: 含启动和握手的等待上限，单位毫秒，必须为正数
     *
     * Return: 已接受启动请求返回 true，忙或参数无效时返回 false。
     */
    bool start(const QString &program, const QStringList &arguments, int timeoutMs = 3000);

    /**
     * request() - 发送一项与当前会话和连接代次绑定的任务
     * @session: 非空的稳定会话标识
     * @generation: 由调用方分配的连接代次，协议使用十进制字符串
     * @operation: 操作名，不允许空串、hello 或 ready
     * @payload: 原始负载，最多 1 MiB，调用返回后无需保留原缓冲
     * @timeoutMs: 从提交起的正整数超时，单位毫秒，写入头部并由父进程计时
     *
     * 每次只接受一个在途请求。调用方收到结果后仍应检查会话和代次是否有效。
     *
     * Return: 非零请求号，未就绪、参数非法或超限时返回 0。
     */
    quint64 request(const QString &session, quint64 generation, const QString &operation,
                    const QByteArray &payload, int timeoutMs = 3000);

    /**
     * cancel() - 取消握手或在途任务并强制结束该通道的工作进程
     *
     * 取消会使整个通道失效，收到 stopped() 后可重新启动。
     */
    void cancel();

    /**
     * stop() - 空闲时关闭输入等待退出，超过 250 毫秒强制回收
     *
     * 握手期间或存在在途任务时等价于 cancel()。
     */
    void stop();

signals:
    /**
     * ready() - 握手已通过，可以发送任务
     */
    void ready();

    /**
     * completed() - 返回请求的唯一终态
     * @id: 由 request() 返回的请求号
     * @payload: 自持有的结果字节，通道失败时为空
     * @error: 成功时为空，失败时为工作进程或通道错误
     */
    void completed(quint64 id, QByteArray payload, QString error);

    /**
     * stopped() - 进程已回收，可重新启动
     * @reason: 正常关闭为空，其余为启动、协议、超时、取消或退出原因
     */
    void stopped(QString reason);

private:
    enum class Phase { Idle, Handshake, Ready, Waiting, Stopping };
    void readFrame();
    void shutdown(const QString &reason);
    void finish();

    QProcess process_;
    QTimer timer_;
    Phase phase_ = Phase::Idle;
    QByteArray input_;
    QJsonObject pending_;
    quint64 nextId_ = 0;
    QString reason_;
};
