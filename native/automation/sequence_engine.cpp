/*
 * sequence_engine.cpp - 兼容序列 JSON、捕获规则及按会话调度的异步收发。
 */
#include "automation/sequence_engine.h"
#include "automation/reply_engine.h"
#include "automation/trigger_match.h"
#include "protocol/frames.h"
#include "session/session_store.h"
#include "ui/resources.h"
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>

namespace Sequence {
namespace {
const QRegularExpression validName("^[A-Za-z_][A-Za-z_0-9]*$");
const QString nextAssignment = R"(\s*[A-Za-z_][A-Za-z_0-9]*\s*=)";
const QString boundary = "[;,](?=" + nextAssignment + "|\\s*$)";

/**
 * extractorNumber() - 校验结构化提取规则中的十进制偏移或长度
 * @value: JSON 字段，未指定时取零
 *
 * Return: 非负字节数，负数归零，非法输入返回 -1。超大十进制文本饱和后由提取器拒绝越界。
 */
int extractorNumber(const QJsonValue &value)
{
    if (value.isUndefined())
        return 0;
    if (value.isDouble()) {
        const auto number = value.toDouble();
        return number > INT_MAX ? -1 : int(qMax(0., number));
    }
    bool ok;
    const int number = Reply::ruleInt(value.toString(), &ok);
    return ok ? qMax(0, number) : -1;
}
}

/**
 * backslashes() - 统计分隔符之前连续的反斜线
 * @text: 原始表达式或字面值
 * @end: 从零开始的分隔位置，可等于字符串长度
 *
 * Return: 连续反斜线个数。
 */
static qsizetype backslashes(const QString &text, qsizetype end)
{
    qsizetype start = end;
    while (start && text.at(start - 1) == '\\')
        --start;
    return end - start;
}

QString describe(const QJsonArray &specs)
{
    QStringList parts;
    for (const auto &spec : specs) {
        const auto o = spec.toObject();
        auto name = o.value("as").toString();
        if (name.isEmpty())
            name = o.value("name").toString();
        name = name.trimmed();
        if (!validName.match(name).hasMatch())
            continue;
        const auto kind = o["kind"].toString().trimmed().toLower();
        auto pattern = o["pattern"].toString();
        /* 正则量词和普通字面量原样显示，只有形似下一条规则时才转义分隔符。 */
        static const QRegularExpression embedded(boundary);
        static const QRegularExpression expression("[;,](?=" + nextAssignment + ")");
        auto separators = (kind == "regex" ? expression : embedded).globalMatch(pattern);
        QString escaped;
        qsizetype start = 0;
        while (separators.hasNext()) {
            const auto pos = separators.next().capturedStart();
            escaped += pattern.mid(start, pos - start) + QString(backslashes(pattern, pos) + 1, '\\');
            start = pos;
        }
        pattern = escaped + pattern.mid(start);
        QString text = name + "=" + kind;
        if (kind == "text") {
            if (!pattern.isEmpty())
                text += ":" + pattern;
        } else if (kind == "hex" || kind == "modbus") {
            const int offset = extractorNumber(o.value("offset"));
            if (offset < 0)
                continue;
            if (kind == "hex") {
                auto raw = o.value("length");
                if (raw.isUndefined() || raw.isNull() || raw == 0 || raw == "")
                    raw = o.value("len");
                const int length = extractorNumber(raw);
                if (length < 0)
                    continue;
                text += ":" + QString::number(offset) + ":" + QString::number(length);
            } else {
                text += ":" + o["type"].toString("u16be") + ":" + QString::number(offset);
            }
        } else if (kind == "regex") {
            auto group = o.value("group").toVariant().toString();
            if (group.isEmpty())
                group = "1";
            bool numeric;
            group.toInt(&numeric);
            text += ":" + pattern + ":" + (numeric ? QString() : QString("group=")) + group;
        } else {
            continue;
        }
        /* 仅在后续还有规则时转义末尾反斜线，空格始终属于字面值。 */
        if (!parts.isEmpty())
            parts.last() += QString(backslashes(parts.last(), parts.last().size()), '\\');
        parts << text;
        if (parts.size() >= 32)
            break;
    }
    return parts.join("; ");
}

QJsonArray parseExtractors(const QString &dsl)
{
    static const QRegularExpression separator(boundary + R"(|(?<=\\)[;,](?=\s*[;,])" + nextAssignment + ")");
    auto matches = separator.globalMatch(dsl);
    QStringList items;
    QString current;
    qsizetype start = 0;
    while (matches.hasNext()) {
        const auto pos = matches.next().capturedStart();
        const auto count = backslashes(dsl, pos);
        current += dsl.mid(start, pos - start - count / 2 - count % 2);
        if (count % 2) {
            current += dsl.at(pos);
        } else {
            items << current;
            current.clear();
        }
        start = pos + 1;
    }
    items << current + dsl.mid(start);
    QJsonArray result;
    for (const auto &item : items) {
        const auto eq = item.indexOf('=');
        const auto name = item.left(eq).trimmed();
        if (eq <= 0 || !validName.match(name).hasMatch())
            continue;
        auto parts = item.mid(eq + 1).trimmed().split(':');
        const auto kind = parts.takeFirst().trimmed().toLower();
        QJsonObject spec{{"as", name.left(64)}, {"kind", kind}};
        if (kind == "text") {
            const auto colon = item.indexOf(':', eq + 1);
            spec["pattern"] = colon < 0 ? QString() : item.mid(colon + 1);
        } else if (kind == "regex" && !parts.isEmpty()) {
            QJsonValue group(1);
            if (parts.size() > 1) {
                const auto last = parts.last().trimmed();
                bool ok;
                int number = last.toInt(&ok);
                if (ok) {
                    group = number;
                    parts.removeLast();
                } else if (last.startsWith("group=") && validName.match(last.mid(6)).hasMatch()) {
                    group = last.mid(6);
                    parts.removeLast();
                }
            }
            const auto pattern = parts.join(':');
            if (pattern.isEmpty())
                continue;
            spec["group"] = group;
            spec["pattern"] = pattern;
        } else if ((kind == "hex" || kind == "modbus") && parts.size() >= 2) {
            const int offset = extractorNumber(parts.at(kind == "hex" ? 0 : 1));
            if (offset < 0)
                continue;
            spec["offset"] = offset;
            if (kind == "hex") {
                const auto len = extractorNumber(parts.at(1));
                if (len < 0)
                    continue;
                spec["length"] = len;
            } else {
                spec["type"] = parts.first().isEmpty() ? QString("u16be") : parts.first();
            }
        } else {
            continue;
        }
        result.append(spec);
        if (result.size() == 32)
            break;
    }
    return result;
}

QString readSteps(const QString &path, QJsonArray &steps)
{
    QFile file(path);
    constexpr qint64 limit = 5 * 1024 * 1024;
    if (!file.open(QFile::ReadOnly))
        return trKey("seq_steps_import_fail").replace("{e}", file.errorString());
    if (file.size() > limit)
        return trKey("seq_steps_import_large");
    const auto bytes = file.read(limit + 1);
    if (bytes.size() > limit)
        return trKey("seq_steps_import_large");
    QJsonParseError error;
    const auto data = QJsonDocument::fromJson(bytes, &error).array();
    if (error.error != QJsonParseError::NoError)
        return trKey("seq_steps_import_fail").replace("{e}", error.errorString());
    const QString bad = trKey("seq_steps_import_bad");
    if (data.isEmpty() || data.size() > 500)
        return bad;
    const QHash<QString, int> limits{{"cs", int(catalog()["checksums"].toArray().size() - 1)},
                                    {"mode", 2}, {"timeout", INT_MAX}, {"delay", INT_MAX}, {"retry", 999}};
    QJsonArray normalized;
    for (const auto &value : data) {
        if (!value.isObject())
            return bad;
        auto s = value.toObject();
        for (const auto key : {"on", "send_hex", "expect_hex"})
            if (s.contains(key) && !s.value(key).isBool())
                return bad;
        for (const auto key : {"name", "send", "expect", "extract_dsl"})
            if (s.contains(key) && !s.value(key).isString())
                return bad;
        for (auto i = limits.cbegin(); i != limits.cend(); ++i) {
            if (!s.contains(i.key()))
                continue;
            const int n = s.value(i.key()).toInt(-1);
            if (n < 0 || n > i.value())
                return bad;
        }
        if (s.contains("on_timeout") && s.value("on_timeout") != "continue" && s.value("on_timeout") != "stop")
            return bad;
        if (s.contains("extract") && !s.value("extract").isArray())
            return bad;
        s["retry"] = s.value("retry").toInt();
        auto dsl = s.value("extract_dsl").toString();
        if (dsl.trimmed().isEmpty())
            dsl = describe(s.value("extract").toArray());
        if (dsl.isEmpty())
            dsl = s.value("vars").toString();
        s["extract_dsl"] = dsl;
        s["extract"] = parseExtractors(dsl);
        normalized.append(s);
    }
    steps = normalized;
    return {};
}

/**
 * expand() - 单次展开变量，双美元符号允许保留字面形式
 * @text: 发送或期望模板
 * @vars: 本轮可用变量
 * @missing: 依出现次序追加未定义的变量名
 *
 * Return: 替换后的字符串，不对变量内容作二次展开。
 */
static QString expand(const QString &text, const QJsonObject &vars, QStringList &missing)
{
    static const QRegularExpression token(R"(\$\$\{|\$\{([A-Za-z_][A-Za-z_0-9]*)\})");
    QString result;
    qsizetype offset = 0;
    auto it = token.globalMatch(text);
    while (it.hasNext()) {
        const auto match = it.next();
        result += text.mid(offset, match.capturedStart() - offset);
        const auto name = match.captured(1);
        if (name.isEmpty())
            result += "${";
        else if (vars.contains(name))
            result += vars[name].toString();
        else if (!missing.contains(name))
            missing << name;
        offset = match.capturedEnd();
    }
    return result + text.mid(offset);
}

/**
 * extract() - 解码本步命中后需要保留的变量值
 * @spec: 经语法检查的一条提取规则
 * @rx: 累积原始应答
 * @text: 按会话编码解码的应答
 *
 * Return: 成功时为文本，未命中或字段越界为 null。
 */
static QString extract(const QJsonObject &spec, const QByteArray &rx, const QString &text)
{
    const auto kind = spec["kind"].toString();
    const auto off = spec["offset"].toInt();
    const auto pattern = spec["pattern"].toString();
    if (kind == "text")
        return pattern.isEmpty() ? text : text.contains(pattern) ? pattern : QString();
    if (kind == "hex") {
        int length = spec["length"].toInt();
        if (length <= 0 || off < 0 || off > rx.size() - length)
            return {};
        return QString::fromLatin1(rx.mid(off, length).toHex());
    }
    if (kind == "modbus")
        return Frames::readVariable(rx, off, spec["type"].toString());
    if (kind == "regex" && !pattern.isEmpty() && pattern.size() <= 4096) {
        const auto re = Trigger::regex(pattern);
        if (!re.isValid())
            return {};
        const auto match = re.match(text);
        if (match.hasMatch())
            return spec["group"].isString() ? match.captured(spec["group"].toString())
                                            : match.captured(spec["group"].toInt(1));
    }
    return {};
}

Run::Run(SessionStore &store, QObject *parent) : QObject(parent), sessions_(store)
{
    timer_.setSingleShot(true);
    timer_.setTimerType(Qt::PreciseTimer);
    connect(&timer_, &QTimer::timeout, this, &Run::advance);
    connect(&store, &SessionStore::traffic, this, &Run::receive);
    connect(&store, &SessionStore::linkUpdated, this, &Run::recheck);
    connect(&store, &SessionStore::changed, this, &Run::recheck);
}

/**
 * index() - 按稳定标识和代次重新定位，绝不回落到活动标签
 *
 * Return: 会话下标，已关闭或重新连接时为 -1。
 */
int Run::index() const
{
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto &s = sessions_.at(i);
        if (s.id == id_ && s.generation == generation_ && s.open)
            return i;
    }
    return -1;
}

/**
 * recheck() - 链路失效立即终止，不等下一次定时器
 */
void Run::recheck()
{
    if (active_ && index() < 0)
        stop();
}

QString Run::start(const QJsonArray &steps, int loops, bool stopOnFail, const QJsonObject &dataset)
{
    const auto &s = sessions_.current();
    if (active_ || !s.open)
        return trKey("seq_need_conn");
    bool runnable = false;
    for (const QJsonValue step : steps)
        if (step["on"].toBool(true) && (!step["send"].toString().trimmed().isEmpty()
                || !step["expect"].toString().trimmed().isEmpty()))
            runnable = true;
    if (!runnable || steps.size() > 500)
        return trKey("seq_no_steps");
    id_ = s.id;
    generation_ = s.generation;
    auto error = sessions_.claimTask(id_, "sequence");
    if (!error.isEmpty())
        return error;
    rounds_ = {};
    results_ = {};
    summary_ = {};
    step_ = passed_ = total_ = passedRounds_ = 0;
    steps_ = steps;
    /* 从会话设置直接启动的任务也可能带有未校验的旧式 JSON 字段。 */
    for (qsizetype i = 0; i < steps_.size(); ++i) {
        auto step = steps_.at(i).toObject();
        const auto specs = step.value("extract").toArray();
        if (!specs.isEmpty()) {
            step["extract"] = parseExtractors(describe(specs));
            steps_.replace(i, step);
        }
    }
    dataset_ = dataset;
    auto rows = dataset["rows"].toArray();
    loops_ = qBound(1, rows.isEmpty() ? loops : int(rows.size()), 100000);
    stopOnFail_ = stopOnFail;
    active_ = true;
    clock_.start();
    started_ = QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss");
    schedule(Action::Acquire);
    emit updated();
    return {};
}

QString Run::progress(const QString &other) const
{
    const auto key = !other.isEmpty() ? "seq_running_other" : loops_ > 1 ? "seq_running_round" : "seq_running_at";
    return trKey(key).replace("{i}", QString::number(qMin(step_ + 1, int(steps_.size()))))
        .replace("{n}", QString::number(steps_.size())).replace("{n_loops}", QString::number(loops_))
        .replace("{r}", QString::number(qMin(loops_, int(rounds_.size()) + 1))).replace("{name}", other);
}

/**
 * schedule() - 单一计时器负责后继动作，停止时一次撤销
 * @action: 到期时执行的动作
 * @ms: 非负延迟，单位毫秒
 */
void Run::schedule(Action action, int ms)
{
    action_ = action;
    timer_.start(qMax(0, ms));
}

/**
 * advance() - 先核对会话代次和重试静默时间，再处理下一状态
 */
void Run::advance()
{
    recheck();
    if (!active_)
        return;
    switch (action_) {
    case Action::Acquire:
        if (int ms = sessions_.quietMs(id_); ms > 0) {
            schedule(Action::Acquire, ms);
            return;
        }
        beginRound();
        break;
    case Action::Round:
        beginRound();
        break;
    case Action::Step:
        do {
            ++step_;
        } while (step_ < steps_.size() && !steps_.at(step_)["on"].toBool(true));
        if (step_ == steps_.size()) {
            endRound(false);
            return;
        }
        current_ = steps_.at(step_).toObject();
        stepStart_ = clock_.elapsed();
        attempt_ = 1;
        execute();
        break;
    case Action::Wait:
        sessions_.noteEvent(index(), SessionStore::Event::SequenceTimeout);
        failure("seq_st_fail");
        break;
    case Action::Retry:
        if (auto wait = qMin(quiet_, deadline_) - clock_.elapsed(); wait > 0)
            schedule(Action::Retry, int(wait));
        else
            execute();
        break;
    case Action::Finish:
        endRound(false);
        break;
    }
}

/**
 * beginRound() - 清除上轮捕获值并注入对应 CSV 数据行
 */
void Run::beginRound()
{
    step_ = -1;
    roundStart_ = clock_.elapsed();
    vars_ = dataset_.value("rows").toArray().at(rounds_.size())["seeds"].toObject();
    order_ = vars_.keys();
    results_ = {};
    for (const QJsonValue item : std::as_const(steps_))
        results_.append(QJsonObject{{"status", item["on"].toBool(true) ? "pending" : "skip"},
                                    {"ms", 0}, {"detail", ""}});
    schedule(Action::Step);
}

/**
 * execute() - 展开模板后发送到原会话，纯等待步骤不发送
 */
void Run::execute()
{
    rx_.clear();
    QStringList missing;
    const auto send = expand(current_.value("send").toString(), vars_, missing);
    expect_ = expand(current_.value("expect").toString(), vars_, missing).trimmed();
    if (!missing.isEmpty()) {
        emit warning(trKey("seq_var_missing").replace("{names}", missing.join(", ")));
        failure("seq_st_var_missing");
        return;
    }
    const auto indexNow = index();
    if (indexNow < 0) {
        stop();
        return;
    }
    const bool sending = !send.trimmed().isEmpty();
    if (sending) {
        auto options = sessions_.at(indexNow).display;
        options["tx_hex"] = current_.value("send_hex").toBool();
        options["checksum"] = current_.value("cs").toInt();
        const auto error = sessions_.sendTextAt(indexNow, send, options);
        if (!active_)
            return;
        if (!error.isEmpty()) {
            failure("seq_st_send_fail");
            return;
        }
        auto rec = results_.at(step_).toObject();
        rec["tx"] = send;
        results_.replace(step_, rec);
    }
    if (expect_.isEmpty()) {
        record(sending ? "sent" : "skip");
        schedule(Action::Step, current_.value("delay").toInt());
    } else {
        record("waiting");
        schedule(Action::Wait, qMax(1, current_.value("timeout").toInt(1000)));
    }
}

/**
 * receive() - 仅在期望状态累积应答，迟到字节只延长重试静默窗
 * @tab: 收包标签下标
 * @tx: 真表示发包事件，忽略
 * @bytes: 本次收到的连续字节
 */
void Run::receive(int tab, bool tx, const QByteArray &bytes)
{
    if (tx || !active_ || tab != index())
        return;
    if (action_ == Action::Retry) {
        quiet_ = clock_.elapsed() + 50;
        return;
    }
    if (action_ != Action::Wait)
        return;
    /* 超过单步容量时终止本轮，不能把截断后的数据按原偏移提取或重发写操作。 */
    constexpr qsizetype receiveLimit = 1 << 20;
    if (bytes.size() > receiveLimit - rx_.size()) {
        schedule(Action::Finish);
        record("fail", "seq_st_rx_overflow");
        rx_.clear();
        return;
    }
    rx_ += bytes;
    const auto codec = sessions_.at(tab).display.value("encoding", "auto").toString();
    const bool hex = current_.value("expect_hex").toBool();
    const auto mode = current_.value("mode").toInt();
    const auto text = SessionStore::decodeText(rx_, codec == "auto" ? "utf-8" : codec);
    const bool matched = hex ? Reply::hexMatch(expect_, rx_, mode) :
        mode == 1 ? text.trimmed() == expect_ : mode == 2 ? text.startsWith(expect_) : text.contains(expect_);
    if (!matched)
        return;
    QJsonObject values;
    QStringList detailNames;
    auto specs = current_.value("extract").toArray();
    if (specs.isEmpty())
        specs = parseExtractors(current_.value("extract_dsl").toString(current_.value("vars").toString()));
    for (const QJsonValue v : std::as_const(specs)) {
        const auto name = v["as"].toString();
        const auto val = extract(v.toObject(), rx_, text);
        if (val.isNull())
            continue;
        if (!vars_.contains(name))
            order_.append(name);
        if (order_.size() > 200)
            vars_.remove(order_.takeFirst());
        /* 摘要只显示前四个不同变量，重复赋值沿用首次位置和最终值。 */
        if (detailNames.size() < 4 && !values.contains(name))
            detailNames.append(name);
        values[name] = val.left(4000);
        vars_[name] = val.left(4000);
    }
    record("pass", {}, values, detailNames);
    schedule(Action::Step, current_.value("delay").toInt());
}

/**
 * record() - 更新步骤结果和截至本次尝试的累计时长
 * @status: 与报告共享的状态标识
 * @error: 失败文案键，可为空
 * @values: 成功捕获的变量
 * @detailNames: 按提取顺序保留的最多四个摘要变量名
 */
void Run::record(const QString &status, const QString &error, const QJsonObject &values,
                 const QStringList &detailNames)
{
    auto rec = results_.at(step_).toObject();
    rec["status"] = status;
    rec["ms"] = status == "waiting" || status == "skip" ? 0 : clock_.elapsed() - stepStart_;
    rec["attempt"] = attempt_;
    rec["detail_key"] = error;
    QStringList detail;
    for (const auto &name : detailNames)
        detail << name + "=" + values.value(name).toString();
    rec["detail"] = detail.join(',');
    if (!values.isEmpty())
        rec["extracted"] = values;
    if (status == "pass" || status == "fail")
        rec["rx_hex"] = QString::fromLatin1(rx_.left(256).toHex()) + (rx_.size() > 256 ? "..." : "");
    results_.replace(step_, rec);
    emit updated();
}

/**
 * failure() - 带最大静默时间的重试，变量未定义时直接执行失败策略
 * @key: 错误文案键
 */
void Run::failure(const QString &key)
{
    const auto delay = current_.value("delay").toInt();
    if (key != "seq_st_var_missing" && attempt_ <= qBound(0, current_.value("retry").toInt(), 999)) {
        ++attempt_;
        quiet_ = clock_.elapsed() + 50;
        deadline_ = clock_.elapsed() + delay + 2000;
        record("retry", key);
        schedule(Action::Retry, qMax(50, delay));
        return;
    }
    record("fail", key);
    if (current_.value("on_timeout") == "continue")
        schedule(Action::Step, delay);
    else
        schedule(Action::Finish);
}

/**
 * endRound() - 封存逐步结果，统计通过数并判断是否进入下一轮
 * @stopped: 用户取消或断开时为真
 */
void Run::endRound(bool stopped)
{
    int ok = 0, total = 0;
    for (const QJsonValue result : std::as_const(results_)) {
        const auto status = result["status"].toString();
        ok += status == "sent" || status == "pass";
        total += status != "skip";
    }
    passed_ += ok;
    total_ += total;
    passedRounds_ += ok == total;
    QJsonObject round{{"round", rounds_.size() + 1}, {"ok", ok}, {"total", total}, {"pass", ok == total},
                      {"ms", clock_.elapsed() - roundStart_}, {"steps", results_}, {"step_defs", steps_}};
    if (const auto rows = dataset_.value("rows").toArray(); !rows.isEmpty()) {
        auto row = rows.at(rounds_.size());
        round["csv_row"] = row["number"];
        round["csv_label"] = row["label"];
    }
    rounds_.append(round);
    if (!stopped && rounds_.size() < loops_ && (!stopOnFail_ || ok == total))
        schedule(Action::Round);
    else
        finish(stopped);
}

/**
 * finish() - 构造报告并释放会话的独占收发权
 * @stopped: 主动取消或断线时为真，报告始终标记不通过
 */
void Run::finish(bool stopped)
{
    active_ = false;
    rx_.clear();
    timer_.stop();
    summary_ = {{"loops", loops_}, {"round_list", rounds_}, {"rounds", rounds_.size()},
                {"rounds_pass", passedRounds_}, {"ok", passed_}, {"total", total_},
                {"ms", clock_.elapsed()}, {"stopped", stopped}, {"stop_on_fail", stopOnFail_},
                {"pass", !stopped && !rounds_.isEmpty() && passedRounds_ == rounds_.size()},
                {"step_count", steps_.size()}, {"started_at", started_}, {"version", catalog()["version"]},
                {"finished_at", QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss")}};
    if (!dataset_.isEmpty()) {
        summary_["csv_path"] = dataset_.value("path");
        summary_["csv_rows"] = dataset_.value("rows").toArray().size();
    }
    sessions_.releaseTask(id_, "sequence");
    emit updated();
}

void Run::stop()
{
    if (!active_)
        return;
    timer_.stop();
    if (action_ == Action::Acquire || action_ == Action::Round) {
        finish(true);
        return;
    }
    if (action_ == Action::Retry || action_ == Action::Wait)
        record("stopped");
    endRound(true);
}
}
