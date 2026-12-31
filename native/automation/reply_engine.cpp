/*
 * reply_engine.cpp - 模式匹配、分段组帧、状态队列和应答脚本
 *
 * 发送时由宿主再次核对连接代次。
 */
#include "automation/reply_engine.h"
#include "automation/trigger_match.h"
#include "session/session_store.h"
#include "ui/resources.h"
#include "workers/worker_channel.h"
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <chrono>
#include <utility>

namespace Reply {
namespace {
/**
 * monotonic() - 取得与接收时刻同源的单调时间
 *
 * Return: 纳秒刻度。
 */
qint64 monotonic()
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

/**
 * checksum() - 复用主发送区计算校验
 * @data: 数据副本
 * @algo: 算法编号
 *
 * Return: 仅校验字节，无效时为空。
 */
QByteArray checksum(QByteArray data, int algo)
{
    const auto n = data.size();
    return n && algo > 0 && SessionStore::appendChecksum(data, algo) ? data.mid(n) : QByteArray{};
}

/**
 * verify() - 比对收包尾校验
 * @data: 输入帧
 * @algo: 算法编号
 *
 * Return: 非正索引或校验通过时为真。
 */
bool verify(const QByteArray &data, int algo)
{
    const auto n = checksum("0", algo).size();
    return algo <= 0 || (n && data.size() > n && data.right(n) == checksum(data.chopped(n), algo));
}

/**
 * compose() - 依次写入内层和尾校验
 * @part: 已替换的应答段
 * @rule: 命中规则
 * @codec: 发送编码
 *
 * Return: 最终字节，非法 HEX 为空。
 */
QByteArray compose(const QString &part, const QVariantMap &rule, const QString &codec)
{
    auto data = rule.value("reply_hex", true).toBool() ? parseHex(part) : SessionStore::encodeText(part, codec);
    if (data.isEmpty())
        return {};
    const auto segments = rule.value("cs_segs").toList();
    for (const auto &s : segments) {
        const auto seg = s.toMap();
        const auto index = [&](const QString &key, qsizetype fallback) -> qsizetype {
            if (!seg.contains(key) || (key != "start" && seg.value(key).toString().isEmpty()))
                return fallback;
            bool ok;
            const int n = ruleInt(seg.value(key), &ok);
            return !ok ? -1 : n < 0 ? data.size() + n : n;
        };
        const auto lo = index("start", 0), hi = index("end", data.size()-1);
        if (lo < 0 || hi < lo || hi >= data.size())
            continue;
        const auto cs = checksum(data.mid(lo, hi-lo+1), ruleInt(seg.value("algo")));
        if (seg.value("at").toString().isEmpty())
            data += cs;
        else if (auto at = index("at", 0); at >= 0 && at+cs.size() <= data.size())
            data.replace(at, cs.size(), cs);
    }
    data += checksum(data, ruleInt(rule.value("cs")));
    return data;
}

/**
 * operandByte() - 提取应答运算常量的低八位
 * @digits: 模板正则已匹配的十进制或带 0x 前缀的十六进制数
 *
 * Return: 加法和异或所需的低字节。
 */
quint8 operandByte(QStringView digits)
{
    if (digits.startsWith(u"0x"))
        return quint8(digits.sliced(2).right(2).toUInt(nullptr, 16));
    /* 10 的八次方是 256 的倍数，更高位不影响结果。 */
    bool ok;
    const auto low = digits.right(8).toUInt(&ok);
    if (ok)
        return quint8(low);
    quint8 byte = 0;
    for (const auto c : digits.toUcs4())
        byte = quint8(byte * 10 + QChar::digitValue(c));
    return byte;
}

/**
 * substitute() - 替换序号、时间、字节切片及运算
 * @text: 模板段
 * @data: 请求帧
 * @hex: 使用十六进制
 * @seq: 序号，按段递增
 * @captures: 当前正则匹配结果，非正则模式为空
 *
 * Return: 展开后的文本。
 */
QString substitute(QString text, const QByteArray &data, bool hex, quint8 &seq,
                   const QRegularExpressionMatch &captures)
{
    static const QRegularExpression pattern(R"(\{(?:r(\d+)(?:([+^])(0x[0-9a-fA-F]+|\d+)|-(\d+))?|([0-9]+))\})",
                                             QRegularExpression::UseUnicodePropertiesOption);
    const auto show = [hex](const QByteArray &v) {
        return QString::fromLatin1(hex ? v.toHex(' ').toUpper() : v);
    };
    if (text.contains("{ts}")) {
        QByteArray bytes;
        const auto now = QDateTime::currentMSecsSinceEpoch();
        for (int shift : {24, 16, 8, 0})
            bytes += char(now >> shift);
        text.replace("{ts}", show(bytes));
    }
    if (text.contains("{seq}"))
        text.replace("{seq}", show(QByteArray(1, char(++seq))));
    QString result;
    qsizetype pos = 0;
    auto it = pattern.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        result.append(QStringView(text).mid(pos, m.capturedStart() - pos));
        pos = m.capturedEnd();
        bool ok;
        /* 捕获值只作为数据追加，不能再次解释其中的占位符。 */
        if (m.hasCaptured(5)) {
            const int group = m.captured(5).toInt(&ok);
            if (ok && captures.hasMatch() && group <= captures.regularExpression().captureCount())
                result += captures.captured(group);
            else
                result += m.captured();
            if (result.size() > (8 << 20))
                return {};
            continue;
        }
        auto n = ruleInt(m.captured(1), &ok);
        if (!ok)
            continue;
        if (m.hasCaptured(4)) {
            auto end = ruleInt(m.captured(4), &ok);
            if (!ok)
                continue;
            if (end < n)
                std::swap(end, n);
            result += show(data.mid(n, qsizetype(end)-n+1));
        } else if (n < data.size()) {
            quint8 b = data.at(n);
            const auto k = operandByte(m.capturedView(3));
            if (m.captured(2) == "+")
                b += k;
            if (m.captured(2) == "^")
                b ^= k;
            result += show(QByteArray(1, char(b)));
        }
        if (result.size() > (8 << 20))
            return {};
    }
    return result + text.mid(pos);
}
}

QByteArray parseHex(QString text)
{
    static const QRegularExpression block(R"(/\*[\s\S]*?\*/)");
    static const QRegularExpression line(R"((?://|#)[^\n]*)");
    static const QRegularExpression separators(R"([ \t\r\n:,;\-])");
    static const QRegularExpression hex(R"(\A[0-9a-fA-F]+\z)");
    text.remove(block).remove(line).remove("0x").remove("0X").remove(separators);
    return text.size() % 2 || !hex.match(text).hasMatch() ? QByteArray{} : QByteArray::fromHex(text.toLatin1());
}

bool hexMatch(const QString &pattern, const QByteArray &data, int mode)
{
    static const QRegularExpression space(R"(\s+)", QRegularExpression::UseUnicodePropertiesOption);
    QByteArray values, masks;
    int half = 0;
    const auto tokens = pattern.trimmed().toUpper().split(space);
    for (const auto &token : tokens) {
        if (token.startsWith("B:")) {
            if (half || token.size() != 10)
                return false;
            int value = 0, mask = 0;
            for (auto bit : QStringView(token).mid(2)) {
                if (bit != 'X' && bit != '1' && bit != '0')
                    return false;
                value = value * 2 + (bit == '1');
                mask = mask * 2 + (bit != 'X');
            }
            values += char(value);
            masks += char(mask);
            continue;
        }
        for (auto c : token) {
            const auto n = QStringLiteral("0123456789ABCDEF").indexOf(c);
            if (n < 0 && c != 'X' && c != '?')
                return false;
            if (!half) {
                values += char(0);
                masks += char(0);
            }
            const int shift = half ? 0 : 4;
            if (n >= 0) {
                values.back() |= char(n << shift);
                masks.back() |= char(15 << shift);
            }
            half ^= 1;
        }
    }
    if (half || values.isEmpty() || values.size() > data.size() ||
        (mode == 1 && values.size() != data.size()))
        return false;
    const auto max = mode == 1 || mode == 2 ? 0 : data.size() - values.size();
    if (masks.count(char(255)) == masks.size())
        return max ? data.contains(values) : data.startsWith(values);
    for (qsizetype i = 0; i <= max; ++i) {
        qsizetype j = 0;
        while (j < values.size() && char(data.at(i+j) & masks.at(j)) == values.at(j))
            ++j;
        if (j == values.size())
            return true;
    }
    return false;
}

Engine::Engine(Config &config, const QString &id, quint64 generation, QObject *parent,
               const QString &protocol)
    : QObject(parent), state(config.sm.value("init").toString().trimmed()), generation(generation),
      config_(config), id_(id), protocol_(protocol)
{
    reframe();
}

void Engine::syncPeers(const QHash<QString, quint64> &peers)
{
    if (protocol_ != "TCP Server" || stopped_ || clients_ == peers)
        return;
    for (const auto &peer : clients_.keys()) {
        const auto epoch = clients_.value(peer);
        if (peers.value(peer) == epoch)
            continue;
        stream_.tails.remove(peer);
        buffers_.remove(peer);
        flush(peer);
        if (waitingClient_ == epoch) {
            waitingClient_ = 0;
            release();
        }
    }
    queue_.removeIf([&](const auto &item) {
        if (peers.value(item.second) == clients_.value(item.second))
            return false;
        queuedBytes_ -= item.first.size();
        return true;
    });
    clients_ = peers;
}

void Engine::reframe()
{
    for (auto *timer : std::as_const(timers_)) {
        timer->stop();
        timer->deleteLater();
    }
    timers_.clear();
    received_.clear();
    buffers_.clear();
    overflow_.clear();
    gap_ = 0;
    stream_.configure(QJsonObject::fromVariantMap(config_.frame));
    /* 应答规则的显式长度组帧同样适用于 UDP，复用按来源淘汰残片的逻辑。 */
    stream_.udp = true;
    for (const auto &r : std::as_const(config_.rules))
        if (r.value("on", true).toBool())
            gap_ = qMax(gap_, ruleInt(r.value("gap")));
}

void Engine::cancel()
{
    if (stopped_)
        return;
    stopped_ = true;
    pending_ = {};
    if (worker_)
        worker_->stop();
    queue_.clear();
}

bool Engine::cancelled() const
{
    return stopped_;
}

void Engine::feed(const QByteArray &data, const QString &peer, qint64 nowNs)
{
    if (stopped_ || config_.rules.isEmpty())
        return;
    if (protocol_ == "TCP Server" && !clients_.contains(peer))
        return;
    if (stream_.on && !stream_.header.isEmpty()) {
        const bool udp = protocol_.startsWith("UDP");
        const auto frames = stream_.feed(data, udp ? "UDP" : "TCP Server", peer);
        if (!udp && (stream_.tails.value(peer).isEmpty() || stream_.tails.size() > 256))
            stream_.tails.remove(peer);
        for (const auto &frame : frames)
            dispatch(frame, peer);
    } else if (gap_ > 0) {
        if (nowNs < 0)
            nowNs = monotonic();
        const qint64 ns = qint64(gap_) * 1000000;
        if (received_.contains(peer) && nowNs - received_.value(peer) >= ns)
            flush(peer);
        if (!timers_.contains(peer)) {
            if (timers_.size() >= 256)
                return;
            auto *timer = new QTimer(this);
            timer->setSingleShot(true);
            timer->setTimerType(Qt::PreciseTimer);
            connect(timer, &QTimer::timeout, this, [this, peer] { flush(peer); });
            timers_.insert(peer, timer);
        }
        if (!overflow_.contains(peer)) {
            if (buffers_.value(peer).size() + data.size() > (1 << 20)) {
                overflow_.insert(peer);
                buffers_.remove(peer);
                emit notice(trKey("ar_gap_overflow"));
            } else {
                buffers_[peer].append(data);
            }
        }
        received_.insert(peer, nowNs);
        const auto remaining = (nowNs - monotonic() + ns + 999999) / 1000000;
        timers_.value(peer)->start(int(qBound(1LL, remaining, qint64(gap_))));
    } else {
        dispatch(data, peer);
    }
}

/**
 * flush() - 取出静默前的完整帧
 * @peer: 原对端
 */
void Engine::flush(const QString &peer)
{
    if (auto *timer = timers_.take(peer)) {
        timer->stop();
        timer->deleteLater();
    }
    received_.remove(peer);
    overflow_.remove(peer);
    const auto frame = buffers_.take(peer);
    if (!frame.isEmpty())
        dispatch(frame, peer);
}

/**
 * dispatch() - 脚本处理或等待状态跳转期间依次缓存输入
 * @frame: 完整帧
 * @peer: 原对端
 */
void Engine::dispatch(const QByteArray &frame, const QString &peer)
{
    if (stopped_)
        return;
    if (busy_) {
        if (queue_.size() < 256 && queuedBytes_ + frame.size() <= (8 << 20)) {
            queue_.enqueue({frame, peer});
            queuedBytes_ += frame.size();
        }
        return;
    }
    busy_ = true;
    const auto epoch = clients_.value(peer);
    match(frame, [this, peer, epoch](Plan result) {
        if (epoch != clients_.value(peer))
            return release();
        if (!result.error.isEmpty())
            emit notice(trKey("ar_script_err").replace("{e}", result.error));
        if (result.badHex)
            emit notice(trKey("ar_test_bad_hex"));
        const bool transition = !result.next.isEmpty() && !result.parts.isEmpty();
        if (transition)
            waitingClient_ = epoch;
        if (!result.parts.isEmpty())
            schedule(std::move(result), peer, 0, transition, epoch);
        if (!transition)
            release();
    }, false, {});
}

/**
 * release() - 整批结束后让出事件循环并依次处理缓存
 */
void Engine::release()
{
    if (!queue_.isEmpty()) {
        QTimer::singleShot(0, this, [this] {
            if (stopped_)
                return;
            if (queue_.isEmpty()) {
                busy_ = false;
                return;
            }
            const auto item = queue_.dequeue();
            queuedBytes_ -= item.first.size();
            busy_ = false;
            dispatch(item.first, item.second);
        });
    } else {
        busy_ = false;
    }
}

/**
 * schedule() - 为每段独立抽取延时，首段成功才推进状态
 * @plan: 持有响应字节的计划
 * @peer: 原对端
 * @part: 零基段号
 * @transition: 是否占有状态机队列
 * @epoch: 本次 TCP 客户端连接序号，其他协议为零
 */
void Engine::schedule(Plan plan, const QString &peer, int part, bool transition, quint64 epoch)
{
    auto ms = plan.low;
    if (plan.high > plan.low)
        ms += int(QRandomGenerator::global()->bounded(quint32(plan.high - plan.low) + 1));
    QTimer::singleShot(qMax(part ? 1 : 0, ms), Qt::PreciseTimer, this,
                       [this, plan = std::move(plan), peer, part, transition, epoch]() mutable {
        if (stopped_ || epoch != clients_.value(peer))
            return;
        const auto &data = plan.parts.at(part);
        const bool ok = !data.isEmpty() && sendFrame && sendFrame(data, peer);
        if (epoch != clients_.value(peer))
            return;
        if (transition && part == 0 && ok)
            state = plan.next;
        if (part + 1 < plan.parts.size())
            schedule(std::move(plan), peer, part + 1, transition, epoch);
        else if (transition) {
            waitingClient_ = 0;
            release();
        }
    });
}

void Engine::preview(const QByteArray &data, Done done, const QString &code)
{
    if (!pending_)
        match(data, std::move(done), true, code);
}

/**
 * match() - 选择第一条匹配规则并生成计划
 * @data: 请求字节
 * @done: 完成回调
 * @preview: 启用只读预览
 * @code: 编辑器测试的脚本，空串表示按规则匹配
 */
void Engine::match(const QByteArray &data, Done done, bool preview, const QString &code)
{
    Plan result;
    if (!code.isEmpty()) {
        script(data, code, 1, quint8(sequence + 1), result, std::move(done));
        return;
    }
    const bool sm = config_.sm.value("on").toBool();
    QString decoded;
    for (int i = 0; i < config_.rules.size(); ++i) {
        auto &r = config_.rules[i];
        const auto pattern = r.value("match").toString().trimmed();
        if (!r.value("on", true).toBool() || pattern.isEmpty())
            continue;
        const auto mode = ruleInt(r.value("mode"));
        QRegularExpressionMatch captures;
        if (r.value("match_hex", true).toBool()) {
            if (!hexMatch(pattern, data, mode))
                continue;
        } else {
            if (decoded.isNull())
                decoded = SessionStore::decodeText(data, codec);
            if (mode == 3) {
                const auto regex = Trigger::regex(pattern);
                if (!regex.isValid() || !(captures = regex.match(decoded)).hasMatch())
                    continue;
            } else if (!(mode == 1 ? decoded.trimmed() == pattern :
                         mode == 2 ? decoded.startsWith(pattern) : decoded.contains(pattern))) {
                continue;
            }
        }
        const auto max = ruleInt(r.value("max_len"));
        if (data.size() < ruleInt(r.value("min_len")) || (max > 0 && data.size() > max))
            continue;
        if (sm) {
            QStringList states;
            const auto tokens = r.value("when").toString().split(',');
            for (const auto &token : tokens)
                if (!token.trimmed().isEmpty())
                    states.append(token.trimmed());
            if (!states.isEmpty() && !states.contains(state)) {
                result.skipped = true;
                continue;
            }
        }
        result.index = i;
        result.verified = verify(data, ruleInt(r.value("verify")));
        if (!result.verified)
            break;
        const int hits = r.value("_hits").toInt() + 1;
        if (!preview) {
            r["_hits"] = hits;
            const int key = r.value("_rid", i).toInt();
            const auto now = monotonic();
            if (last.contains(key) && now - last.value(key) < ruleInt(r.value("cooldown")) * 1000000LL)
                break;
            last.insert(key, now);
        }
        const auto delay = r.value("delay").toString().trimmed();
        const auto dash = delay.indexOf('-', 1);
        result.low = qMax(0, ruleInt(delay.left(dash)));
        result.high = dash < 0 ? result.low : qMax(0, ruleInt(delay.mid(dash+1)));
        if (result.low > result.high)
            std::swap(result.low, result.high);
        if (sm)
            result.next = r.value("goto").toString().trimmed();
        const auto source = r.value("script").toString().trimmed();
        if (!source.isEmpty() && r.value("script_on", true).toBool()) {
            const auto seq = quint8(sequence + 1);
            script(data, source, hits, seq, result, [this, seq, preview, done = std::move(done)](Plan plan) {
                /* 原版编译成功后才生成 ctx，运行期异常和超时仍占用本次序号。 */
                if (!preview && !plan.compileFailed)
                    sequence = seq;
                done(std::move(plan));
            });
            return;
        }
        auto seq = sequence;
        const auto parts = r.value("reply").toString().split('|');
        for (auto part : parts) {
            part = part.trimmed();
            if (part.isEmpty())
                continue;
            part = substitute(part, data, r.value("reply_hex", true).toBool(), seq, captures);
            const auto bytes = compose(part, r, codec);
            if (bytes.isEmpty() && !part.isEmpty() && r.value("reply_hex", true).toBool())
                result.badHex = true;
            result.parts.append(bytes);
        }
        if (!preview)
            sequence = seq;
        break;
    }
    done(std::move(result));
}

/**
 * script() - 启用独占 CPython 进程，单次脚本限时一秒
 * @data: 输入帧
 * @source: 用户脚本
 * @hits: 本次命中数
 * @seq: 本次序号
 * @plan: 匹配结果副本
 * @done: 异步完成回调
 */
void Engine::script(const QByteArray &data, const QString &source, int hits, quint8 seq,
                    Plan plan, Done done)
{
    request_ = QJsonDocument(QJsonObject{{"script", source}, {"seq", int(seq)}, {"hits", hits},
                                         {"state", state}, {"codec", codec},
                                         {"data", QString::fromLatin1(data.toHex())}})
                   .toJson(QJsonDocument::Compact);
    pending_ = [done = std::move(done), plan](QByteArray out, QString error) mutable {
        if (error == "timeout")
            error = trKey("ar_script_timeout").replace("{s}", "1.0");
        plan.error = error;
        const auto response = QJsonDocument::fromJson(out);
        plan.compileFailed = response.object().value("compileFailed").toBool();
        const auto parts = response.array();
        for (const auto &part : parts)
            plan.parts.append(QByteArray::fromHex(part.toString().toLatin1()));
        done(std::move(plan));
    };
    const auto run = [this] {
        if (!stopped_ && !worker_->request(id_, generation, "reply", request_, 1000))
            settle({}, "Reply request too large");
    };
    if (worker_)
        return run();
    QFile worker(":/reply_worker.py"), core(":/auto_reply_core.py");
#ifdef Q_OS_WIN
    const auto program = QStandardPaths::findExecutable(qEnvironmentVariable("COMMTOOL_PYTHON", "python"));
#else
    const auto program = QStandardPaths::findExecutable(qEnvironmentVariable("COMMTOOL_PYTHON", "python3"));
#endif
    if (program.isEmpty() || !worker.open(QIODevice::ReadOnly) || !core.open(QIODevice::ReadOnly))
        return settle({}, "Python runtime unavailable");
    auto *channel = worker_ = new WorkerChannel(this);
    connect(channel, &WorkerChannel::ready, this, run);
    connect(channel, &WorkerChannel::completed, this, [this](quint64, QByteArray result, QString error) {
        settle(result, error);
    });
    connect(channel, &WorkerChannel::stopped, this, [this, channel](const QString &reason) {
        worker_ = nullptr;
        channel->deleteLater();
        settle({}, reason);
    });
    const auto code = QString::fromUtf8(core.readAll()) + "\n" + QString::fromUtf8(worker.readAll());
    if (!channel->start(program, {"-I", "-B", "-X", "utf8", "-c", code}, 5000))
        settle({}, "Python startup failed");
}

/**
 * settle() - 只结算一次当前脚本的结果
 * @result: 工作进程传回的 JSON 字节数组
 * @error: 失败说明，空串表示成功
 */
void Engine::settle(const QByteArray &result, const QString &error)
{
    if (pending_ && !stopped_) {
        auto callback = std::exchange(pending_, {});
        callback(result, error);
    }
}
}
