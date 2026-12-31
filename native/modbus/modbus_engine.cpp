/*
 * modbus_engine.cpp - 串行调度主站请求并为每个会话维护独立的从站。
 *
 * 只消费 SessionStore 已记录的原始块，不改动终端和协议分析的显示缓冲。
 * 会话标识定位连接，代次隔离重连，任务令牌隔离停止后的定时器。
 */
#include "modbus/modbus_engine.h"
#include "modbus/modbus_codec.h"
#include "session/session_store.h"
#include <QElapsedTimer>
#include <QTimer>
#include <climits>
#include <cmath>
#include <utility>

namespace {

/**
 * struct Job - 一组单次读写、轮询或扫描任务
 * @name: 任务所有者
 * @rules: 提交时冻结的轮询行
 * @variant: 已解析传输类型
 * @timeout: 基本超时，毫秒
 * @repeat: 是否循环
 * @echo: 是否剥离线路回显
 * @paused: 暂不派发下一条
 * @due: 每一启用行最早可发送的单调时间，毫秒
 * @row: 当前在途行，无请求时为 -1
 * @budget: 含串行传输时间的请求超时，毫秒
 * @tx: 本条请求的完整报文
 * @buffer: 本条响应的残片
 * @strip: 正在等待本地回显
 */
struct Job {
    QString name;
    QVariantList rules;
    QString variant;
    int timeout;
    bool repeat;
    bool echo;
    bool paused = false;
    QMap<int, qint64> due;
    int row = -1;
    int budget = 0;
    QByteArray tx, buffer;
    bool strip = false;
};

/**
 * struct Bus - 一个标签的链路运行状态
 * @id: 会话唯一标识
 * @generation: 打开时的连接代次，关闭为零
 * @serial: 调度令牌，递增使遗留超时或唤醒失效
 * @tid: 最近使用的 TCP 事务号
 * @guard: 无事务号线路的静默截止时间，毫秒
 * @silence: t3.5，向上取整为毫秒
 * @charMs: 串口每字符所需毫秒数，网络为零
 * @active: 占用会话的主站任务
 * @saved: 因设备扫描或单次读写而挂起的轮询
 * @config: 原始从站配置
 * @bank: 从站寄存器及动态值状态
 * @epoch: 从站动态值时间原点，毫秒
 * @slaveTicket: 配置变更和主从切换时取消旧应答
 * @requests: 以来源为键的从站请求残片
 * @echo: 模拟回环待剥离的从站回复副本
 */
struct Bus {
    QString id;
    quint64 generation = 0, serial = 0;
    quint16 tid = 0;
    qint64 guard = 0;
    int silence = 2;
    double charMs = 0;
    std::shared_ptr<Job> active, saved;
    QVariantMap config;
    Modbus::Bank bank;
    qint64 epoch = 0;
    quint64 slaveTicket = 0;
    QHash<QString, QByteArray> requests;
    QByteArray echo;
};

using Port = std::shared_ptr<Bus>;

/**
 * variantOf() - 自动选择连接所用的默认 Modbus 类型
 * @name: 已配置的传输类型
 * @protocol: 会话的链路类型
 *
 * Return: 小写传输类型，保留未知值供调用方拒绝。
 */
QString variantOf(QString name, const QString &protocol)
{
    name = name.toLower();
    return name.isEmpty() || name == "auto" ? (protocol.startsWith("TCP") ? "tcp" : "rtu") : name;
}

/**
 * wireBudget() - 为等待中的串口请求增加请求与响应的总传输时间
 * @job: 已填好请求帧及当前行的主站任务
 * @charMs: 单字符耗时，非串口为零
 *
 * Return: 总超时，毫秒，最大为计时器可表示的 INT_MAX。
 */
int wireBudget(const Job &job, double charMs)
{
    if (charMs == 0)
        return job.timeout;
    const auto rule = job.rules.at(job.row).toMap();
    const int fc = rule.value("func").toInt(), qty = rule.value("qty").toInt();
    int length = 8;
    if (fc == 1 || fc == 2)
        length = 5 + (qty + 7) / 8;
    else if (fc == 3 || fc == 4 || fc == 23)
        length = 5 + qty * 2;
    else if (fc == 22)
        length = 10;
    else if (fc == 17 || fc == 43)
        length = 256;
    if (job.variant == "ascii")
        length = 2 * length + 1;
    return int(qMin<qint64>(INT_MAX, job.timeout + qint64(charMs * (job.tx.size() + length))));
}

/**
 * updateTiming() - 以当前串口字段更新字符时间和帧间最小静默
 * @bus: 目标运行状态
 * @s: 当前会话的串口字段，仅读取
 */
void updateTiming(Bus &bus, const SessionData &s)
{
    const int baud = qMax(300, s.fields.value("ser_baud", 9600).toInt());
    const double bits = 1 + qBound(5, s.fields.value("ser_databits", 8).toInt(), 8)
        + (s.fields.value("ser_parity", "None").toString() == "None" ? 0 : 1)
        + qBound(1.0, s.fields.value("ser_stopbits", 1).toDouble(), 2.0);
    bus.charMs = s.protocol == "Serial" ? 1000.0 * bits / baud : 0;
    bus.silence = baud > 19200 ? 2 : qMax(2, int(std::ceil(3.5 * bus.charMs)));
}

}

class ModbusEngine::State {
public:
    ModbusEngine &engine;
    SessionStore &store;
    std::function<QByteArray(const QByteArray &, QString &)> replyFilter;
    QSet<QString> suspended;
    QElapsedTimer clock;
    QHash<QString, Port> ports;

    /**
     * State() - 建立所有会话共用的单调时钟
     * @parent: 事件接收者
     * @sessions: 活动会话列表
     */
    State(ModbusEngine &parent, SessionStore &sessions) : engine(parent), store(sessions)
    {
        clock.start();
    }

    /**
     * index() - 使用稳定标识重新查找标签
     * @id: 会话标识
     *
     * Return: 当前零基位置，不存在返回 -1。
     */
    int index(const QString &id) const
    {
        for (int i = 0; i < store.count(); ++i)
            if (store.at(i).id == id)
                return i;
        return -1;
    }

    /**
     * port() - 按需为会话创建运行副本
     * @s: 对应的活动会话
     *
     * Return: 持有运行副本的共享指针。
     */
    Port port(const SessionData &s)
    {
        auto &p = ports[s.id];
        if (!p) {
            p = std::make_shared<Bus>();
            p->id = s.id;
            p->generation = s.open ? s.generation : 0;
            updateTiming(*p, s);
        }
        return p;
    }

    /**
     * cancelReplies() - 使待发回复和残片作废
     * @p: 要清理的会话
     */
    void cancelReplies(const Port &p)
    {
        ++p->slaveTicket;
        p->requests.clear();
        p->echo.clear();
    }

    /**
     * sync() - 断开、移除或换代后撤销旧连接的全部任务
     */
    void sync()
    {
        const auto snapshot = ports.values();
        for (const auto &p : snapshot) {
            const int i = index(p->id);
            const auto generation = i >= 0 && store.at(i).open ? store.at(i).generation : 0;
            if (i >= 0) {
                const auto &s = store.at(i);
                updateTiming(*p, s);
                if (s.protocol == "TCP Server")
                    p->requests.removeIf([&](const auto &it) { return !s.peerEpochs.contains(it.key()); });
                if (p->generation == generation)
                    continue;
            } else {
                ports.remove(p->id);
            }
            p->generation = generation;
            ++p->serial;
            p->guard = 0;
            cancelReplies(p);
            p->bank.reset(p->config);
            p->epoch = clock.elapsed();
            const auto prev = std::exchange(p->active, nullptr);
            const auto saved = std::exchange(p->saved, nullptr);
            if (prev)
                emit engine.finished(p->id, prev->name);
            if (saved)
                emit engine.finished(p->id, saved->name);
        }
    }

    /**
     * schedule() - 异步安排下一次调度，避免同步回环和连续错误导致递归
     * @p: 被调度会话
     * @delay: 延迟毫秒数，零表示下一轮事件循环
     */
    void schedule(const Port &p, qint64 delay = 0)
    {
        const auto token = ++p->serial;
        QTimer::singleShot(int(qBound(0LL, delay, qint64(INT_MAX))), Qt::PreciseTimer, &engine,
                           [this, ref = std::weak_ptr<Bus>(p), token] {
            if (const auto bus = ref.lock(); bus && bus->serial == token && bus->active)
                tick(bus);
        });
    }

    /**
     * isolate() - 中断或超时后隔离没有事务号的迟到响应
     * @p: 有在途请求的会话
     */
    void isolate(const Port &p)
    {
        const auto &job = *p->active;
        if (job.row >= 0 && job.variant != "tcp")
            p->guard = qMax(p->guard, clock.elapsed() + qMax(60, job.budget));
    }

    /**
     * finish() - 释放占用，必要时恢复临时挂起的主站
     * @p: 任务所在会话
     */
    void finish(const Port &p)
    {
        ++p->serial;
        const auto name = p->active->name;
        isolate(p);
        p->active = std::exchange(p->saved, nullptr);
        if (p->active)
            schedule(p);
        emit engine.finished(p->id, name);
    }

    /**
     * complete() - 一个请求结束，填充结果并异步安排下一行
     * @p: 当前任务所属的会话
     * @data: 成功字段或错误状态的副本
     * @rx: 已经匹配的完整原始响应，超时等情况为空
     */
    void complete(const Port &p, QVariantMap data, const QByteArray &rx = {})
    {
        const auto job = p->active;
        const int row = job->row;
        const auto rule = job->rules.at(row).toMap();
        const auto status = data.value("status").toString();
        if (status == "mbm_st_timeout") {
            store.noteEvent(index(p->id), SessionStore::Event::ModbusTimeout);
            isolate(p);
        } else if (job->variant != "tcp" && !job->tx.isEmpty()) {
            const auto n = status == "mbm_st_broadcast" ? job->tx.size() : job->variant == "ascii" ? rx.size() : 0;
            p->guard = clock.elapsed() + p->silence + qint64(std::ceil(n * p->charMs));
        }
        data["tx"] = job->tx;
        data["rx"] = rx;
        for (const auto key : {"unit", "func", "addr", "qty"})
            data[key] = rule.value(key);
        job->row = -1;
        job->buffer.clear();
        schedule(p);
        emit engine.result(p->id, job->name, row, data);
    }

    /**
     * tick() - 超时或从到期规则中选择下一条，先注册在途状态再发往链路
     * @p: 令牌验证通过的会话
     */
    void tick(const Port &p)
    {
        const auto job = p->active;
        const int i = index(p->id);
        if (i < 0 || !store.at(i).open || p->generation != store.at(i).generation) {
            sync();
            return;
        }
        if (job->row >= 0) {
            complete(p, {{"status", "mbm_st_timeout"}});
            return;
        }
        if (job->due.isEmpty()) {
            finish(p);
            return;
        }
        if (job->paused || suspended.contains(p->id))
            return;
        auto next = job->due.constBegin();
        for (auto it = next; it != job->due.constEnd(); ++it)
            if (it.value() < next.value())
                next = it;
        const auto now = clock.elapsed();
        const auto due = qMax(p->guard, next.value());
        if (due > now) {
            schedule(p, due - now);
            return;
        }
        job->row = next.key();
        const auto r = job->rules.at(job->row).toMap();
        const int period = r.value("period", 1000).toInt();
        if (job->repeat)
            job->due[job->row] = now + (period < 20 ? 1000 : period);
        else
            job->due.remove(job->row);
        if (job->repeat && period < 20) {
            job->tx.clear();
            complete(p, {{"status", "mbm_st_badparam"}});
            return;
        }
        QString error;
        job->tx = Modbus::request(r, job->variant, ++p->tid, &error);
        if (job->tx.isEmpty()) {
            complete(p, {{"status", error}});
            return;
        }
        const bool broadcast = job->variant != "tcp" && r.value("unit").toInt() == 0;
        job->strip = job->echo && job->variant != "tcp";
        job->budget = wireBudget(*job, p->charMs);
        schedule(p, job->budget);
        const auto token = p->serial;
        const bool ok = store.sendBytesAt(i, job->tx).isEmpty();
        if (token == p->serial && (!ok || broadcast))
            complete(p, {{"status", ok ? "mbm_st_broadcast" : "mbm_st_senderr"}});
    }

    /**
     * consumeResponse() - 控制接收上限、剥离回显并匹配当前请求
     * @p: 当前主站
     * @bytes: 同一代次的新字节，函数内复制
     */
    void consumeResponse(const Port &p, const QByteArray &bytes)
    {
        auto &job = *p->active;
        if (job.row < 0)
            return;
        job.buffer += bytes;
        if (job.buffer.size() > 4096)
            job.buffer.remove(0, job.buffer.size() - 4096);
        if (job.strip) {
            const auto pos = job.buffer.indexOf(job.tx);
            if (pos < 0)
                return;
            job.buffer.remove(0, pos + job.tx.size());
            job.strip = false;
        }
        while (!job.buffer.isEmpty()) {
            const auto frame = Modbus::take(job.buffer, job.variant, job.tx);
            if (frame.isEmpty())
                break;
            const auto data = Modbus::response(job.tx, frame, job.variant);
            if (!data.isEmpty()) {
                complete(p, data, frame);
                return;
            }
        }
    }

    /**
     * replyTo() - 校验完整从站帧并异步回发，避免在接收回调内递归发送
     * @p: 接收帧的连接状态
     * @frame: 含传输头或校验的请求
     * @variant: 已选择的封装格式
     * @target: 指定对端，留空使用配置目的地
     */
    void replyTo(const Port &p, const QByteArray &frame, const QString &variant, const QString &target)
    {
        const auto reply = p->bank.reply(frame, variant, clock.elapsed() - p->epoch);
        if (reply.isEmpty())
            return;
        const int owner = index(p->id);
        if (owner < 0)
            return;
        const auto epoch = store.at(owner).peerEpochs.value(target);
        QTimer::singleShot(0, &engine, [this, ref = std::weak_ptr<Bus>(p), reply, target, epoch,
                                        ticket = p->slaveTicket] {
            const auto bus = ref.lock();
            if (!bus || bus->slaveTicket != ticket || bus->active)
                return;
            const int i = index(bus->id);
            if (i < 0 || !store.at(i).open || store.at(i).generation != bus->generation)
                return;
            const auto &link = store.at(i);
            if (link.protocol == "TCP Server" && (!epoch || link.peerEpochs.value(target) != epoch))
                return;
            QString note;
            const auto output = replyFilter ? replyFilter(reply, note) : reply;
            if (output.isEmpty()) {
                if (!note.isEmpty())
                    emit engine.replyNotice(bus->id, note);
                return;
            }
            if ((link.protocol == "Virtual" && link.loopback) || link.endpoint == "loop://")
                bus->echo += output;
            if (!store.sendBytesAt(i, output, target, false).isEmpty())
                bus->echo.clear();
            else if (!note.isEmpty())
                emit engine.replyNotice(bus->id, note);
        });
    }

    /**
     * consumeRequest() - 按来源切分请求，原路发送回复且不递归进入收发记录
     * @p: 从站运行副本
     * @s: 与本次接收对应的活动会话
     * @bytes: 仅本次调用持有的新字节
     */
    void consumeRequest(const Port &p, const SessionData &s, const QByteArray &bytes)
    {
        const auto configured = p->config.value("variant").toString().trimmed();
        const auto variant = configured.isEmpty() ? QStringLiteral("rtu") : variantOf(configured, s.protocol);
        const auto peer = s.frames.isEmpty() ? QString() : s.frames.constLast().peer;
        const bool udp = s.protocol.startsWith("UDP");
        if ((udp || s.protocol == "TCP Server") && peer.isEmpty())
            return;
        /* 固定 UDP 使用配置目的地。组播仍定向回应来源，避免写回显被全组作为新请求执行。 */
        const auto target = s.protocol == "UDP" && s.fields.value("net_use_remote").toBool()
                ? QString() : peer;
        QByteArray datagram;
        auto &buf = udp ? datagram : p->requests[peer];
        buf += bytes;
        if (!p->echo.isEmpty()) {
            if (p->echo.startsWith(buf) && p->echo.size() > buf.size())
                return;
            if (buf.startsWith(p->echo))
                buf.remove(0, p->echo.size());
            p->echo.clear();
        }
        while (!buf.isEmpty()) {
            auto frame = Modbus::take(buf, variant);
            if (frame.isEmpty()) {
                /* 6 字节回环可能恰好是长帧的前缀。数据报有边界，字节流须等待静默。 */
                if (variant == "rtu" && buf.size() == 6 && buf[1] == 8 && !buf[2] && !buf[3]) {
                    if (udp) {
                        replyTo(p, buf, variant, target);
                    } else {
                        const int wait = s.protocol == "Serial" ? p->silence : 50;
                        QTimer::singleShot(wait, &engine, [this, ref = std::weak_ptr<Bus>(p),
                                peer, target, ticket = p->slaveTicket, prefix = buf] {
                            const auto bus = ref.lock();
                            if (!bus || bus->slaveTicket != ticket || bus->active || suspended.contains(bus->id))
                                return;
                            /* 捕获的共享副本使后续追加发生分离，避免消费下一帧的相同前缀。 */
                            auto it = bus->requests.find(peer);
                            if (it == bus->requests.end() || it->constData() != prefix.constData())
                                return;
                            bus->requests.erase(it);
                            replyTo(bus, prefix, "rtu", target);
                        });
                    }
                }
                if (buf.size() > 513)
                    buf.remove(0, buf.size() - 513);
                return;
            }
            replyTo(p, frame, variant, target);
        }
    }

    /**
     * receive() - 把一份接收块交给当前会话占用的角色
     * @i: 已记录接收的标签下标
     * @bytes: 账本原始输入，调用期间有效
     */
    void receive(int i, const QByteArray &bytes)
    {
        if (i < 0 || i >= store.count())
            return;
        const auto &s = store.at(i);
        const auto p = ports.value(s.id);
        if (!p || !s.open || p->generation != s.generation || suspended.contains(s.id))
            return;
        const auto now = clock.elapsed();
        if (now < p->guard && (!p->active || p->active->row < 0)) {
            p->guard = qMax(p->guard, now + p->silence);
            return;
        }
        if (p->active)
            consumeResponse(p, bytes);
        else if (p->config.value("on").toBool())
            consumeRequest(p, s, bytes);
    }
};

ModbusEngine::ModbusEngine(SessionStore &store, QObject *parent)
    : QObject(parent), state_(std::make_unique<State>(*this, store))
{
    connect(&store, &SessionStore::traffic, this, [this](int i, bool tx, const QByteArray &bytes) {
        if (tx || i < 0 || i >= state_->store.count())
            return;
        const auto &s = state_->store.at(i);
        const auto p = state_->ports.value(s.id);
        const bool pending = p && p->generation == s.generation && p->active
                && p->active->row >= 0 && !state_->suspended.contains(s.id);
        /* 完成最后一段可能同步清空任务。先保存这次接收所属的状态。 */
        const auto generation = s.generation;
        const auto id = s.id;
        state_->receive(i, bytes);
        if (i < state_->store.count() && state_->store.at(i).generation == generation
            && state_->store.at(i).id == id)
            emit analysisInput(i, bytes, pending);
    });
    connect(&store, &SessionStore::changed, this, [this] { state_->sync(); });
    connect(&store, &SessionStore::linkUpdated, this, [this] { state_->sync(); });
    connect(&store, &SessionStore::taskChanged, this, [this](const QString &id) {
        const auto role = state_->store.task(id);
        const auto p = state_->ports.value(id);
        const bool replay = role == "replay" && (state_->store.isDriving(id) || (p && p->active));
        if (role != "sequence" && role != "script" && role != "transfer" && !replay) {
            if (state_->suspended.remove(id) && p && p->active)
                state_->schedule(p);
            return;
        }
        state_->suspended.insert(id);
        if (!p)
            return;
        state_->cancelReplies(p);
        if (p->active) {
            ++p->serial;
            auto &job = *p->active;
            if (job.row >= 0) {
                p->guard = qMax(p->guard, state_->clock.elapsed() + job.budget);
                job.row = -1;
                job.buffer.clear();
            }
        }
        state_->store.deferTask(id, int(p->guard - state_->clock.elapsed()));
    });
}

ModbusEngine::~ModbusEngine() = default;

void ModbusEngine::setReplyFilter(std::function<QByteArray(const QByteArray &, QString &)> filter)
{
    state_->replyFilter = std::move(filter);
}

QString ModbusEngine::start(const QString &id, const QVariantList &rules, const QString &variant,
                            int timeoutMs, bool repeat, bool localEcho, const QString &owner)
{
    const int i = state_->index(id);
    if (i < 0 || !state_->store.at(i).open)
        return "net_not_open";
    const auto task = state_->store.task(id);
    if (!task.isEmpty() && task != "master")
        return "mbm_os_failed";
    const auto &s = state_->store.at(i);
    if (s.protocol != "Serial" && s.protocol != "TCP Client" && s.protocol != "Virtual"
        && s.protocol != "BLE" && s.protocol != "RTT")
        return "mbm_reconnect_first";
    const auto mode = variantOf(variant, s.protocol);
    if ((mode != "rtu" && mode != "tcp" && mode != "ascii") || timeoutMs < 1 || owner.isEmpty())
        return "mbm_st_badparam";
    const auto p = state_->port(s);
    const bool temporary = owner == "scan" || owner == "oneshot";
    if ((p->active && (!temporary || p->active->name != "master" || !p->active->repeat))
        || (!temporary && p->config.value("on").toBool()))
        return "mbm_os_failed";
    auto job = std::make_shared<Job>();
    job->name = owner;
    job->rules.reserve(rules.size());
    job->variant = mode;
    job->timeout = timeoutMs;
    job->repeat = repeat;
    job->echo = localEcho;
    for (int row = 0; row < rules.size(); ++row) {
        const auto rule = Modbus::normalizePoll(rules.at(row).toMap());
        job->rules.append(rule);
        if (rule.value("enabled").toBool())
            job->due[row] = 0;
    }
    if (job->due.isEmpty())
        return "mbm_st_badparam";
    if (p->active) {
        state_->isolate(p);
        p->active->row = -1;
        p->active->buffer.clear();
        p->saved = p->active;
    }
    state_->cancelReplies(p);
    p->active = job;
    state_->schedule(p);
    emit started(id);
    return {};
}

void ModbusEngine::stop(const QString &id, const QString &owner)
{
    const auto p = state_->ports.value(id);
    if (!p)
        return;
    if (p->saved && p->saved->name == owner) {
        p->saved.reset();
        emit finished(id, owner);
    } else if (p->active && p->active->name == owner) {
        state_->finish(p);
    }
}

void ModbusEngine::pause(const QString &id, bool paused)
{
    const auto p = state_->ports.value(id);
    if (!p || !p->active)
        return;
    const auto job = p->saved ? p->saved : p->active;
    job->paused = paused;
    if (job == p->active && job->row < 0 && !paused)
        state_->schedule(p);
}

QString ModbusEngine::owner(const QString &id) const
{
    const auto p = state_->ports.value(id);
    return p && p->active ? p->active->name : QString();
}

void ModbusEngine::setSlave(const QString &id, const QVariantMap &config)
{
    const int i = state_->index(id);
    if (i < 0)
        return;
    const auto p = state_->port(state_->store.at(i));
    state_->cancelReplies(p);
    p->config = config;
    p->epoch = state_->clock.elapsed();
    p->bank.reset(config);
    if (config.value("on").toBool()) {
        if (p->saved)
            stop(id, QString(p->saved->name));
        if (p->active && p->active->name != "scan" && p->active->name != "oneshot")
            state_->finish(p);
    }
}

QVariantMap ModbusEngine::slave(const QString &id) const
{
    const auto p = state_->ports.value(id);
    return p ? p->config : QVariantMap();
}
