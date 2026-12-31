/*
 * script_runner.h - 为每轮受信控制台脚本建立独立管道和有界收流队列。
 *
 * 所有接口均在 GUI 线程调用。进程与连接代次一一绑定，不能复用。
 */
#pragma once

#include <QJsonObject>
#include <QProcess>
#include <QQueue>
#include <QTimer>

class SessionStore;

class ScriptRunner final : public QObject {
    Q_OBJECT
public:
    /**
     * ScriptRunner() - 绑定已经认领任务的会话和连接代次
     * @sessions: 由调用方持有的会话表，须覆盖本轮运行期
     * @parent: 负责回收本轮任务的控制台
     */
    ScriptRunner(SessionStore &sessions, QObject *parent);

    /**
     * ~ScriptRunner() - 窗口退出期间回收未处理完毕的进程，禁止回调控制台
     *
     * Context: 正常结束异步回收，提前销毁时可能等待进程退出。
     */
    ~ScriptRunner() override;

    /**
     * start() - 启动一次独立解释器，等待连接安静后下发代码
     * @code: 已确认执行的脚本文本，按值保存
     */
    void start(const QString &code);

    /**
     * feed() - 排入已按所属会话分流的接收字节，最多保留 1 MiB
     * @data: 当前接收块，方法返回后无需保留
     */
    void feed(const QByteArray &data);

    /**
     * valid() - 检查连接是否仍为脚本启动时的连接
     *
     * Return: 任务和连接代次均匹配时为真。
     */
    bool valid() const;

    /**
     * stop() - 撤销未完成读写并终止进程，已结束时无操作
     */
    void stop();

signals:
    /**
     * output() - 通知宿主将文字写入本轮所属会话
     * @line: 已解码的日志或错误说明
     */
    void output(QString line);

    /**
     * finished() - 每轮仅发出一次的终态
     * @result: ok、checks、error 或 stopped
     * @passed: 已通过断言数
     * @failed: 失败断言数
     */
    void finished(QString result, int passed, int failed);

private:
    bool bindGroup();
    void closeGroup();
    int index() const;
    void dispatch();
    void reply(const QByteArray &payload = {});
    void begin();
    void warnTruncated();
    void finish(const QString &result, const QString &error = {});

    SessionStore &sessions_;
    const QString id_;
    const quint64 generation_;
    QProcess process_;
#ifdef Q_OS_WIN
    void *job_ = nullptr;
#else
    qint64 group_ = 0;
#endif
    QTimer timer_;
    QQueue<QByteArray> pending_;
    qsizetype queued_ = 0;
    QByteArray buffer_, code_;
    QJsonObject request_;
    int serial_ = 0;
    int passed_ = 0;
    int failed_ = 0;
    bool started_ = false;
    bool truncated_ = false;
    bool done_ = false;
};
