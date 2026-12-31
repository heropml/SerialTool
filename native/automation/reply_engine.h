/*
 * reply_engine.h - 自动应答的帧匹配和每个连接独立的运行状态
 *
 * 只在会话所属线程调用。脚本预览使用单独的引擎和子进程。
 */
#pragma once

#include "protocol/frames.h"
#include "session/setting_value.h"
#include <QElapsedTimer>
#include <QQueue>
#include <QVariantMap>
#include <QObject>
#include <functional>

class WorkerChannel;
class QTimer;

namespace Reply {
using SettingValue::ruleInt;

/**
 * hexMatch() - 以旧版半字节和位掩码语法匹配原始字节
 * @pattern: 含空格或连续书写的 HEX 模式
 * @data: 待匹配的帧
 * @mode: 0 包含、1 相等、2 前缀，未知时按包含处理
 *
 * Return: 模式有效且命中时为真。
 */
bool hexMatch(const QString &pattern, const QByteArray &data, int mode);

/**
 * parseHex() - 校验十六进制文本后解码
 * @text: 可含空格、常用分隔符及 0x 前缀的文本
 *
 * Return: 自持有的字节，无效时为空。
 */
QByteArray parseHex(QString text);

/**
 * struct Config - 窗口共享的应答配置和命中统计
 * @rules: 按匹配优先级排列的规则，_rid 和 _hits 仅在运行期存在
 * @frame: 按长度组帧的参数
 * @sm: 状态机开关与初始状态
 * @fault: 三种故障的开关和百分比
 */
struct Config {
    QList<QVariantMap> rules;
    QVariantMap frame, sm, fault;
};

/**
 * struct Plan - 一帧的匹配结果及发送计划
 * @index: 命中的零基规则索引，-1 时无命中
 * @skipped: 是否因状态限制跳过至少一条内容匹配的规则
 * @verified: 尾校验通过或无需校验
 * @error: 脚本错误或超时
 * @compileFailed: 脚本尚未进入执行阶段即编译失败，不占用实时序号
 * @badHex: 至少一段非空 HEX 模板未能解码
 * @next: 首段发送成功后的跳转状态，空串表示保持
 * @parts: 各段自持有字节，空段表示 HEX 配置不正确
 * @low: 每段最小等待毫秒
 * @high: 每段最大等待毫秒
 */
struct Plan {
    int index = -1;
    bool skipped = false, verified = false, compileFailed = false, badHex = false;
    QString error, next;
    QList<QByteArray> parts;
    int low = 0, high = 0;
};

class Engine final : public QObject {
    Q_OBJECT
public:
    using Done = std::function<void(Plan)>;
    using Send = std::function<bool(const QByteArray &, const QString &)>;

    /**
     * Engine() - 为连接或独立的离线预览创建引擎
     * @config: 窗口持有的规则，须覆盖引擎使用期
     * @id: 会话标识
     * @generation: 宿主连接代次，预览可为零
     * @parent: 管理生存期的对象
     * @protocol: 会话协议，离线预览可留空
     */
    Engine(Config &config, const QString &id, quint64 generation, QObject *parent,
           const QString &protocol = {});

    /**
     * syncPeers() - 丢弃离线 TCP 客户端的半帧、静默计时和待发任务
     * @peers: 会话层的在线端点及连接编号，创建引擎和连接变更时同步调用
     */
    void syncPeers(const QHash<QString, quint64> &peers);

    /**
     * feed() - 输入接收块并按来源独立组帧
     * @data: 本次读取的字节，调用结束后可释放
     * @peer: 回复所需的原对端标识
     * @nowNs: 读取时刻的单调时钟纳秒，负值表示未知
     */
    void feed(const QByteArray &data, const QString &peer, qint64 nowNs);

    /**
     * reframe() - 规则保存后清空各对端半包并更新分帧参数
     *
     * 保留已完整接收的帧、发送计划和在途脚本。状态机开关或初态改变时
     * 由宿主另行重建引擎，避免旧批次跳转到新状态机。
     */
    void reframe();

    /**
     * preview() - 只读匹配和组帧，不计数、不排队、不发送
     * @data: 一帧测试数据
     * @done: 结果回调，可能同步完成，引擎销毁后不再回调
     * @code: 非空字符串表示直接测试编辑器脚本
     */
    void preview(const QByteArray &data, Done done, const QString &code = {});

    /**
     * cancel() - 立即禁止后续回调，回收当前脚本并清空队列
     */
    void cancel();

    /**
     * cancelled() - 检查应答引擎是否已撤销全部后续任务
     *
     * Return: 只能读取已完成状态，不能再处理新帧时为真。
     */
    bool cancelled() const;

    /**
     * notice() - 报告运行时的脚本或缓冲区异常
     * @text: 本地化消息
     */
    Q_SIGNAL void notice(QString text);

    QString state, codec;
    quint64 generation;
    quint8 sequence = 0;
    QHash<int, qint64> last;
    /* 模拟回环待收的连续片段。正数为手工请求，负数为引擎自己的应答。 */
    QQueue<qsizetype> echoes;
    Send sendFrame;

private:
    void dispatch(const QByteArray &frame, const QString &peer);
    void flush(const QString &peer);
    void release();
    void schedule(Plan plan, const QString &peer, int part, bool transition, quint64 epoch);
    void match(const QByteArray &data, Done done, bool preview, const QString &code);
    void script(const QByteArray &data, const QString &source, int hits, quint8 seq,
                Plan plan, Done done);
    void settle(const QByteArray &result, const QString &error);

    Config &config_;
    QString id_, protocol_;
    QHash<QString, quint64> clients_;
    quint64 waitingClient_ = 0;
    Frames::Stream stream_;
    QHash<QString, QByteArray> buffers_;
    QHash<QString, qint64> received_;
    QHash<QString, QTimer *> timers_;
    QSet<QString> overflow_;
    QQueue<QPair<QByteArray, QString>> queue_;
    WorkerChannel *worker_ = nullptr;
    QByteArray request_;
    std::function<void(QByteArray, QString)> pending_;
    int gap_ = 0;
    qsizetype queuedBytes_ = 0;
    bool stopped_ = false, busy_ = false;
};
}
