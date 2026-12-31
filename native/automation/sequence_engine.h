/*
 * sequence_engine.h - 每个会话独立的序列状态机和步骤格式。
 *
 * 仅限 GUI 线程。一次执行持有规则和 CSV 数据快照，接收原始字节而非渲染文本。
 */
#pragma once

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QTimer>

class SessionStore;

namespace Sequence {
/**
 * readSteps() - 严格读取旧格式步骤数组
 * @path: 待读取的 JSON 文件
 * @steps: 成功时替换为归一化步骤，失败不变
 *
 * Return: 成功为空，否则为本地化错误。
 */
QString readSteps(const QString &path, QJsonArray &steps);

/**
 * parseExtractors() - 从紧凑语法提取最多 32 项有效规则
 * @dsl: 分号或逗号后接变量赋值时分隔规则，反斜杠可转义模式内的分隔符
 *
 * Return: 与原程序兼容的规则对象数组。
 */
QJsonArray parseExtractors(const QString &dsl);

/**
 * describe() - 将旧文件提取规则恢复为可编辑的紧凑语法
 * @specs: 提取规则数组
 *
 * Return: 各规则以分号分隔的文本。
 */
QString describe(const QJsonArray &specs);

class Run final : public QObject {
    Q_OBJECT
public:
    /**
     * Run() - 绑定会话，待 start() 认领成功后才收发
     * @store: 由主窗口持有的会话集合
     * @parent: 负责回收本次执行的窗口
     */
    Run(SessionStore &store, QObject *parent);

    /**
     * start() - 为当前会话启动一项新任务
     * @steps: 不超过 500 个步骤
     * @loops: 手动轮次，限 1 至 100000
     * @stopOnFail: 若为真，首轮失败后停止后续轮次
     * @dataset: 可选数据集，绑定时以有效行数覆盖手动轮次
     *
     * Return: 成功为空，否则为本地化错误。
     */
    QString start(const QJsonArray &steps, int loops, bool stopOnFail, const QJsonObject &dataset);

    /**
     * stop() - 撤销所有后续发送，保留可导出的已执行步骤
     */
    void stop();

    /**
     * running() - 检查是否仍在独占收发
     *
     * Return: 等待总线释放、步进、等待应答及重试时为真。
     */
    bool running() const { return active_; }

    /**
     * results() - 取当前或最后一轮的逐步结果
     *
     * Return: 与步骤下标对应的结果数组。
     */
    QJsonArray results() const { return results_; }

    /**
     * summary() - 取报告快照
     *
     * Return: 尚未结束时为空，结束后包含逐轮结果和运行参数。
     */
    QJsonObject summary() const { return summary_; }

    /**
     * progress() - 格式化实时进度
     * @other: 背景标签名，空串代表前台
     *
     * Return: 当前步骤和轮次的本地化文本。
     */
    QString progress(const QString &other = {}) const;

signals:
    /**
     * updated() - 步骤、结果或执行状态已改变
     */
    void updated();

    /**
     * warning() - 当前步骤缺少变量
     * @message: 本地化错误
     */
    void warning(QString message);

private:
    enum class Action { Acquire, Round, Step, Wait, Retry, Finish };
    int index() const;
    void recheck();
    void schedule(Action action, int ms = 0);
    void advance();
    void beginRound();
    void execute();
    void receive(int tab, bool tx, const QByteArray &bytes);
    void record(const QString &status, const QString &error = {}, const QJsonObject &values = {},
                const QStringList &detailNames = {});
    void failure(const QString &key);
    void endRound(bool stopped);
    void finish(bool stopped);

    SessionStore &sessions_;
    QString id_, started_, expect_;
    quint64 generation_ = 0;
    QJsonArray steps_, results_, rounds_;
    QJsonObject summary_, dataset_, current_, vars_;
    QStringList order_;
    int loops_ = 1, step_ = 0, attempt_ = 1;
    int passed_ = 0, total_ = 0, passedRounds_ = 0;
    bool stopOnFail_ = false, active_ = false;
    QElapsedTimer clock_;
    qint64 roundStart_ = 0, stepStart_ = 0, quiet_ = 0, deadline_ = 0;
    QByteArray rx_;
    Action action_ = Action::Acquire;
    QTimer timer_;
};
}
