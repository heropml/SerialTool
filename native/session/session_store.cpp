/*
 * session_store.cpp - 会话的事件归属、格式转换、统计与存档
 *
 * 收发仅在对象所属线程运行。异步接收以连接代次寻址，
 * 不捕获可能因增删标签、切换配置而失效的下标或引用。
 */
#include "session_store.h"
#include "setting_value.h"
#include "transport/link.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStringConverter>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <utility>

namespace {
/**
 * retainedBytes() - 为异步发送与历史帧保留有效载荷
 * @data: 调用期间有效的原始数据，可以借用外部缓冲区
 *
 * Return: 自持有的数组，预留空间超过 256 字节时只复制有效部分。
 */
QByteArray retainedBytes(const QByteArray &data)
{
    if (!data.capacity() || data.capacity() - data.size() > 256)
        return QByteArray(data.constData(), data.size());
    return data;
}
}

void SessionStore::setTaskPolicy(std::function<QString(const QString &)> query,
                                 std::function<QString(const QString &)> message)
{
    query_ = std::move(query);
    busyText_ = std::move(message);
}

QString SessionStore::task(const QString &id) const
{
    const auto current = tasks_.value(id);
    return current.isEmpty() && query_ ? query_(id) : current;
}

QString SessionStore::claimTask(const QString &id, const QString &name)
{
    const auto busy = task(id);
    if (!busy.isEmpty() && !(busy == "master" && (name == "sequence" || name == "script"
        || name == "replay" || name == "transfer")))
        return busyText_ ? busyText_(busy) : busy;
    if ((name != "script" && name != "sequence" && name != "macro"
         && name != "recording" && name != "replay" && name != "transfer") ||
        std::none_of(sessions.cbegin(), sessions.cend(), [&](const auto &s) { return s.id == id; }))
        return "Invalid session or task";
    tasks_[id] = name;
    emit taskChanged(id);
    return {};
}

void SessionStore::releaseTask(const QString &id, const QString &name)
{
    if (!name.isEmpty() && tasks_.value(id) == name) {
        tasks_.remove(id);
        driving_.remove(id);
        guards_.remove(id);
        emit taskChanged(id);
    }
}

void SessionStore::setReplayDrive(const QString &id, bool enabled)
{
    if (tasks_.value(id) != "replay" || enabled == driving_.contains(id))
        return;
    if (enabled)
        driving_.insert(id);
    else
        driving_.remove(id);
    emit taskChanged(id);
}

bool SessionStore::isDriving(const QString &id) const
{
    return driving_.contains(id);
}

void SessionStore::deferTask(const QString &id, int ms)
{
    if (tasks_.contains(id) && ms > quietMs(id))
        guards_[id] = QDeadlineTimer(ms, Qt::PreciseTimer);
}

int SessionStore::quietMs(const QString &id) const
{
    return int(guards_.value(id).remainingTime());
}

namespace {

/**
 * freshId() - 生成与旧版格式相同的短会话标识
 * @items: 需要避开其标识的当前会话列表
 *
 * Return: 十个十六进制字符。
 */
QString freshId(const QList<SessionData> &items)
{
    QString id;
    do {
        id = QUuid::createUuid().toString(QUuid::Id128).left(10);
    } while (std::any_of(items.cbegin(), items.cend(),
                         [&id](const SessionData &s) { return s.id == id; }));
    return id;
}

/**
 * nextTitle() - 沿用旧版的递增自动命名规则
 * @items: 现有标签
 *
 * Return: 最大自动序号加一，自定义名称不占用序号。
 */
int nextTitle(const QList<SessionData> &items)
{
    int result = 1;
    for (const auto &s : items)
        result = qMax(result, s.titleIndex);
    if (result < std::numeric_limits<int>::max())
        return result + 1;
    int free = 1;
    while (std::any_of(items.cbegin(), items.cend(),
                       [free](const SessionData &s) { return s.titleIndex == free; }))
        ++free;
    return free;
}

/**
 * trimTitle() - 规范化用户输入的会话名，避免截断代理对
 * @name: 输入名称
 *
 * Return: 去除首尾空白后的前 40 个 Unicode 码点。
 */
QString trimTitle(const QString &name)
{
    const auto text = name.trimmed();
    qsizetype end = 0;
    for (int i = 0; i < 40 && end < text.size(); ++i) {
        if (text.at(end++).isHighSurrogate() && end < text.size() && text.at(end).isLowSurrogate())
            ++end;
    }
    return text.left(end).trimmed();
}

/**
 * readFlag() - 按旧版 JSON 存档规则解析布尔值
 * @value: 布尔、数字或字符串形式的配置项
 *
 * Return: 真值、非零数字以及 1、true、yes 和 on 返回 true。
 */
bool readFlag(const QVariant &value)
{
    if (value.typeId() == QMetaType::QString) {
        const auto text = value.toString().trimmed().toLower();
        return text == "true" || text == "yes" || text == "1" || text == "on";
    }
    return value.toBool();
}

/**
 * parseHex() - 校验并解析发送区的十六进制文本
 * @text: 待解析的文本副本，支持 0x 前缀和块、行注释
 * @data: 调用方的结果缓冲，仅在成功时赋值
 * @detail: 调用方的错误详情，仅在有非法字符时赋值
 *
 * Return: 成功为空串，空数据为 empty，其余为原版错误消息键。
 */
QString parseHex(QString text, QByteArray &data, QString &detail)
{
    static const QRegularExpression block(QStringLiteral(R"(/\*.*?\*/)"),
                                          QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression line(QStringLiteral(R"((?://|#)[^\n]*)"));
    static const QRegularExpression separators(QStringLiteral(R"([ \t\r\n:,;\-])"));
    static const QRegularExpression valid(QStringLiteral(R"(\A[0-9a-fA-F]+\z)"));
    text.remove(block).remove(line).remove("0x", Qt::CaseInsensitive).remove(separators);
    if (text.isEmpty())
        return "empty";
    if (!valid.match(text).hasMatch()) {
        QSet<QChar> bad;
        for (const QChar c : text) {
            if (!QStringLiteral("0123456789ABCDEFabcdef").contains(c))
                bad.insert(c);
        }
        auto chars = bad.values();
        std::sort(chars.begin(), chars.end());
        QStringList quoted;
        for (const QChar c : chars)
            quoted.append(QStringLiteral("'%1'").arg(c));
        detail = quoted.join(' ');
        return "err_hex_bad";
    }
    if (text.size() % 2 != 0)
        return "err_hex_odd";
    data = QByteArray::fromHex(text.toLatin1());
    return {};
}

#include "codec_tables.inc"

/**
 * doubleByteMap() - 选择与原版一致的双字节转换表，避免系统代码页扩展
 * @codec: 小写的界面编码标识
 * @encode: 为真时按 Unicode 码点索引，否则按双字节值减去 0x8000 索引
 *
 * Return: 静态只读映射，非双字节编码返回空指针。
 */
const quint16 *doubleByteMap(const QString &codec, bool encode)
{
    if (codec == "gb2312")
        return encode ? gb2312Encode : gb2312Decode;
    if (codec == "gbk")
        return encode ? gbkEncode : gbkDecode;
    if (codec == "big5")
        return encode ? big5Encode : big5Decode;
    return nullptr;
}

/**
 * decodeGb18030() - 逐字符检查双字节和四字节序列，避免坏前缀吞掉后续字符
 * @bytes: 本次完整输入，含上一块保留的前缀
 * @tail: 可选的已清空输出缓冲，仅保留可续接的 1 至 3 字节
 *
 * Return: 解码结果，无法匹配的首字节替换为 U+FFFD。
 */
QString decodeGb18030(const QByteArray &bytes, QByteArray *tail)
{
    QString text;
    text.reserve(bytes.size());
    for (qsizetype i = 0; i < bytes.size(); ++i) {
        const auto a = quint8(bytes.at(i));
        if (a < 128) {
            text += QChar(ushort(a));
            continue;
        }
        const auto left = bytes.size() - i;
        const int b = left >= 2 ? quint8(bytes.at(i + 1)) : -1;
        const int c = left >= 3 ? quint8(bytes.at(i + 2)) : -1;
        const int d = left >= 4 ? quint8(bytes.at(i + 3)) : -1;
        if (a >= 0x81 && a <= 0xfe) {
            const bool digit = b >= '0' && b <= '9';
            const bool third = c >= 0x81 && c <= 0xfe;
            if (left == 1 || (digit && (left == 2 || (left == 3 && third)))) {
                if (tail)
                    *tail = bytes.mid(i);
                else
                    text += QChar::ReplacementCharacter;
                break;
            }
            if (digit && third && d >= '0' && d <= '9') {
                const int ix = (((a - 129) * 10 + b - '0') * 126 + c - 129) * 10 + d - '0';
                if (ix < int(std::size(gbFourDecode))) {
                    text += QChar(gbFourDecode[ix]);
                    i += 3;
                    continue;
                }
                if (ix >= 189000 && ix < 189000 + 0x100000) {
                    const auto point = uint(ix - 189000 + 0x10000);
                    text += QChar(QChar::highSurrogate(point));
                    text += QChar(QChar::lowSurrogate(point));
                    i += 3;
                    continue;
                }
            } else if (const auto point = gb18030Decode[(a - 128) * 256 + b]) {
                text += QChar(point);
                ++i;
                continue;
            }
        }
        text += QChar::ReplacementCharacter;
    }
    return text;
}

} /* namespace */

QByteArray SessionStore::encodeText(const QString &text, QString codec)
{
    codec = codec.toLower();
    if (codec.isEmpty() || codec == "auto" || codec == "utf-8")
        return text.toUtf8();
    if (codec == "ascii" || codec == "latin-1") {
        const uint maxCode = codec == "ascii" ? 127 : 255;
        QByteArray data;
        data.reserve(text.size());
        for (uint c : text.toUcs4())
            data.append(c <= maxCode ? char(c) : '?');
        return data;
    }

    if (const auto *map = doubleByteMap(codec, true)) {
        QByteArray data;
        data.reserve(text.size());
        for (qsizetype i = 0; i < text.size(); ++i) {
            const auto c = text.at(i);
            if (c.unicode() < 128) {
                data.append(char(c.unicode()));
            } else if (const auto pair = map[c.unicode()]) {
                data.append(char(pair >> 8));
                data.append(char(pair & 0xff));
            } else {
                /* 一个不可表示的码点只产生一个问号。 */
                if (c.isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate())
                    ++i;
                data.append('?');
            }
        }
        return data;
    }
    if (codec == "gb18030") {
        QByteArray bytes;
        bytes.reserve(text.size());
        for (uint point : text.toUcs4()) {
            if (point < 128) {
                bytes += char(point);
            } else if (point < 65536 && gb18030Encode[point]) {
                const auto pair = gb18030Encode[point];
                bytes += char(pair >> 8);
                bytes += char(pair & 255);
            } else {
                /* GB18030 的四字节序号按 10、126、10 混合进制拆分。 */
                const auto ix = point < 65536 ? gbFourEncode[point] : point - 65536 + 189000;
                bytes += char(ix / 12600 + 129);
                bytes += char(ix / 1260 % 10 + '0');
                bytes += char(ix / 10 % 126 + 129);
                bytes += char(ix % 10 + '0');
            }
        }
        return bytes;
    }
    QStringEncoder encoder(codec.toLatin1().constData(), QStringConverter::Flag::Stateless);
    if (!encoder.isValid())
        return {};
    return encoder(text);
}

bool SessionStore::appendChecksum(QByteArray &data, int index)
{
    if (index == 0)
        return true;
    if (index < 1 || index > 9)
        return false;

    quint32 reg = index == 7 ? 0xffffffffu : (index == 5 || index == 6) ? 0xffffu : 0;
    for (const unsigned char b : std::as_const(data)) {
        switch (index) {
        case 1:
        case 2:
        case 8:
            reg += b;
            break;
        case 3:
            reg ^= b;
            break;
        case 4:
        case 9:
            reg ^= b;
            for (int i = 0; i < 8; ++i)
                reg = (reg << 1) ^ ((reg & 0x80) ? (index == 4 ? 0x07 : 0x31) : 0);
            break;
        case 5:
        case 7:
            reg ^= b;
            for (int i = 0; i < 8; ++i)
                reg = (reg >> 1) ^ ((reg & 1) ? (index == 5 ? 0xa001 : 0xedb88320u) : 0);
            break;
        case 6:
            reg ^= b << 8;
            for (int i = 0; i < 8; ++i)
                reg = (reg << 1) ^ ((reg & 0x8000) ? 0x1021 : 0);
            break;
        }
    }
    if (index == 2 || index == 7)
        reg = ~reg;
    if (index == 5) {
        data.append(char(reg)).append(char(reg >> 8));
    } else {
        if (index == 7)
            data.append(char(reg >> 24)).append(char(reg >> 16));
        if (index >= 6 && index <= 8)
            data.append(char(reg >> 8));
        data.append(char(reg));
    }
    return true;
}


SessionStore::SessionStore(QObject *parent, LinkFactory factory)
    : QObject(parent), factory_(std::move(factory))
{
    SessionData first;
    first.id = freshId(sessions);
    sessions.append(first);
}

SessionStore::~SessionStore()
{
    for (auto &s : sessions)
        release(s);
}

int SessionStore::count() const
{
    return int(sessions.size());
}

int SessionStore::currentIndex() const
{
    return active;
}

SessionData &SessionStore::current()
{
    return sessions[active];
}

const SessionData &SessionStore::at(int index) const
{
    return sessions.at(index);
}

int SessionStore::add()
{
    if (count() >= MaxSessions)
        return -1;
    SessionData s;
    s.id = freshId(sessions);
    s.titleIndex = nextTitle(sessions);
    const int index = count();
    sessions.append(s);
    active = index;
    emit changed();
    return index;
}

bool SessionStore::select(int index)
{
    if (index < 0 || index >= count())
        return false;
    if (index != active) {
        active = index;
        emit changed();
    }
    return true;
}

bool SessionStore::remove(int index)
{
    if (index < 0 || index >= count() || count() == 1)
        return false;
    release(sessions[index]);
    sessions.removeAt(index);
    if (index < active || active == count())
        --active;
    emit changed();
    return true;
}

bool SessionStore::rename(int index, const QString &name)
{
    if (index < 0 || index >= count())
        return false;
    auto &s = sessions[index];
    s.customTitle = trimTitle(name);
    s.titleIndex = 0;
    if (s.customTitle.isEmpty()) {
        QSet<int> used;
        for (const auto &other : std::as_const(sessions))
            used.insert(other.titleIndex);
        do {
            ++s.titleIndex;
        } while (used.contains(s.titleIndex));
    }
    emit changed();
    return true;
}

bool SessionStore::openVirtual(bool loopback)
{
    auto &s = current();
    if (s.generation)
        return s.open && s.protocol == "Virtual";
    s.protocol = "Virtual";
    s.loopback = loopback;
    s.generation = ++nextGeneration;
    s.open = true;
    emit changed();
    return true;
}

bool SessionStore::closeVirtual()
{
    auto &s = current();
    if (!s.open || s.protocol != "Virtual")
        return false;
    release(s);
    emit changed();
    return true;
}

bool SessionStore::simulateDrop(const QString &reason)
{
    if (!current().open || current().protocol != "Virtual")
        return false;
    failLink(current().generation, reason.isEmpty() ? QStringLiteral("device disconnected") : reason);
    return true;
}

/**
 * owner() - 在标签重排后寻找接收事件所属的连接
 * @generation: 投递时捕获的窗口内唯一连接代次
 *
 * Return: 当前所属标签下标，已关闭或重新连接时返回 -1。
 */
int SessionStore::owner(quint64 generation) const
{
    for (int i = 0; i < count(); ++i) {
        if (generation && at(i).generation == generation)
            return i;
    }
    return -1;
}

/**
 * queueRx() - 将回环或注入数据延迟到事件循环中交付
 * @session: 投递时所属的会话，仅在调用期间借用
 * @data: 自持有的字节数组，按值捕获供下次事件循环读取
 */
void SessionStore::queueRx(const SessionData &session, const QByteArray &data)
{
    QTimer::singleShot(0, this, [this, generation = session.generation, data] {
        const int index = owner(generation);
        if (index >= 0)
            record(index, false, data);
    });
}

qsizetype SessionStore::inject(const QByteArray &data)
{
    return injectAt(currentIndex(), data);
}

qsizetype SessionStore::injectAt(int index, const QByteArray &data)
{
    if (index < 0 || index >= count() || !at(index).open || at(index).protocol != "Virtual" || data.isEmpty())
        return 0;
    const auto size = qMin(data.size(), MaxInject);
    /* fromRawData() 构造的输入也必须脱离调用方生命周期。 */
    queueRx(at(index), QByteArray(data.constData(), size));
    return size;
}

/**
 * record() - 登记一次成功收发后通知消费者
 * @index: 已核实的所属会话下标
 * @tx: 发送为 true，接收为 false
 * @data: 本次收发的原始字节，历史记录和信号均保持数据有效
 * @peer: 本次收发的对端标识，没有时为空
 * @readNs: 驱动取得数据的单调时刻，纳秒，负数表示使用当前时刻
 * @recordMacro: 发送时是否允许录入宏
 * @recipients: 本次 TCP 广播接受完整写入的客户端，仅在录制时提供
 *
 * 记录只用于界面与离线检查，容量限制不影响原始信号和计数。
 */
void SessionStore::record(int index, bool tx, const QByteArray &data, const QString &peer,
                          qint64 readNs, bool recordMacro, const QStringList &recipients)
{
    auto &s = sessions[index];
    if (!tx && tasks_.value(s.id) == "transfer") {
        emit transferRx(index, data, peer);
        return;
    }
    bool boundary = false;
    auto wall = QDateTime::currentDateTime();
    if (tx) {
        ++s.txPackets;
        s.txBytes += data.size();
    } else {
        ++s.rxPackets;
        s.rxBytes += data.size();
        using namespace std::chrono;
        const qint64 now = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
        if (readNs < 0)
            readNs = now;
        else if (readNs <= now)
            wall = wall.addMSecs(-((now - readNs) / 1000000LL));
        if (readFlag(s.display.value("packet_split")) && !readFlag(s.display.value("terminal_on"))
            && !readFlag(s.display.value("hexdump_on")) && !readFlag(s.display.value("numview_on"))) {
            bool ok;
            const auto parsed = s.display.value("packet_timeout", 20).toInt(&ok);
            const auto ms = ok ? qMax(1, parsed) : 20;
            boundary = s.lastReadNs >= 0 && (readNs - s.lastReadNs >= ms * 1000000LL);
            if (s.protocol == "Serial" && (s.lastReadNs < 0 || s.lastGapMs != ms || boundary))
                ++s.gapGroups;
            s.lastGapMs = ms;
            s.lastReadNs = readNs;
        } else {
            s.lastReadNs = -1;
            s.lastGapMs = 0;
        }
    }
    /* 先持有输入。重发数据和来源可能来自本轮要淘汰的历史帧。 */
    QByteArray payload = retainedBytes(data);
    const QString source = peer;
    while (!s.frames.isEmpty()
           && (s.frames.size() >= 1000 || s.historyBytes + payload.size() > (8 << 20))) {
        auto oldest = s.frames.takeFirst();
        s.historyBytes -= oldest.data.size();
        /*
         * 同长的常规数据块循环使用原存储。排版、录制或外部快照仍
         * 持有的块不可覆写，也不要把超大预留区带回历史队列。
         */
        if (payload.size() >= 256 && payload.size() <= 65536
            && oldest.data.size() == payload.size() && oldest.data.isDetached()
            && oldest.data.capacity() >= payload.size()
            && oldest.data.capacity() - payload.size() <= 256) {
            std::memcpy(oldest.data.data(), payload.constData(), payload.size());
            payload = std::move(oldest.data);
        }
    }
    s.frames.append(SessionFrame{tx, payload, wall, source, boundary, recordMacro});
    s.historyBytes += payload.size();
    emit traffic(index, tx, payload, recipients);
}

QString SessionStore::sendText(const QString &text)
{
    return sendTextAt(active, text, current().display);
}

QString SessionStore::sendTextAt(int index, const QString &text, const QVariantMap &options)
{
    detail.clear();
    if (index < 0 || index >= count() || !at(index).open)
        return "net_not_open";
    if (text.isEmpty())
        return "empty";
    QByteArray data;
    if (readFlag(options.value("tx_hex"))) {
        const auto error = parseHex(text, data, detail);
        if (!error.isEmpty())
            return error;
    } else {
        data = encodeText(text, options.value("encoding", "auto").toString());
        if (data.isEmpty())
            return "net_send_failed";
    }
    if (readFlag(options.value("append_nl_on"))) {
        const auto mode = options.value("append_nl").toInt();
        data.append(mode == 1 ? "\n" : mode == 2 ? "\r" : "\r\n");
    }
    if (!appendChecksum(data, options.value("checksum").toInt()))
        return "net_send_failed";
    return sendBytesAt(index, data);
}

QString SessionStore::sendBytes(const QByteArray &data, const QString &target)
{
    return sendBytesAt(active, data, target);
}

QString SessionStore::sendBytesAt(int index, const QByteArray &data, const QString &target,
                                  bool recordMacro)
{
    if (index < 0 || index >= count() || !at(index).open)
        return "net_not_open";
    const auto &s = at(index);
    if (data.isEmpty())
        return "empty";
    const auto generation = s.generation;
    const auto peer = target.isEmpty() ? s.target : target;
    const auto payload = retainedBytes(data);
    QStringList recipients;
    if (s.protocol == "Virtual") {
        if (s.loopback)
            queueRx(s, payload);
    } else {
        QString error;
        /* 拥塞时驱动可在返回失败前同步上报同一次发送错误。 */
        const auto previousErrors = s.txErrors;
        /* 用每次发送自己的列表，防止重入发送覆盖部分成功的广播结果。 */
        const bool track = s.protocol == "TCP Server" && (peer.isEmpty() || peer == "__all__")
            && tasks_.value(s.id) == "recording";
        const bool accepted = s.link && (track ? s.link->sendBroadcast(payload, recipients, &error)
                                                : s.link->send(payload, peer, &error));
        if (!accepted) {
            const auto i = owner(generation);
            if (i >= 0 && sessions[i].txErrors == previousErrors)
                ++sessions[i].txErrors;
            return error.isEmpty() ? QString("net_send_failed") : error;
        }
    }
    index = owner(generation);
    if (index < 0)
        return "net_not_open";
    record(index, true, payload, peer, -1, recordMacro, recipients);
    return {};
}

QJsonObject &SessionStore::preferences(int index)
{
    return sessions[index].otherPreferences;
}

QString SessionStore::errorDetail() const
{
    return detail;
}

QString SessionStore::decodeText(const QByteArray &data, const QString &encoding, QByteArray *doubleByteTail)
{
    if (doubleByteTail)
        doubleByteTail->clear();
    auto codec = encoding.toLower();
    /* 通信载荷不是带签名的文件，字节流开头的 U+FEFF 也属于匹配内容。 */
    constexpr auto flags = QStringConverter::Flag::Stateless | QStringConverter::Flag::ConvertInitialBom;
    if (codec.isEmpty() || codec == "auto") {
        QStringDecoder utf8(QStringDecoder::Utf8, flags);
        const QString decoded = utf8(data);
        if (!utf8.hasError())
            return decoded;
        codec = "gbk";
    }
    if (codec == "latin-1")
        return QString::fromLatin1(data);
    if (codec == "ascii") {
        auto result = QString::fromLatin1(data);
        for (auto &c : result) {
            if (c.unicode() > 127)
                c = QChar(QChar::ReplacementCharacter);
        }
        return result;
    }
    if (const auto *map = doubleByteMap(codec, false)) {
        QString result;
        result.reserve(data.size());
        for (qsizetype i = 0; i < data.size(); ++i) {
            const auto lead = quint8(data.at(i));
            if (lead < 128) {
                result.append(QChar(ushort(lead)));
                continue;
            }
            if (doubleByteTail && i + 1 == data.size()) {
                doubleByteTail->append(char(lead));
                break;
            }
            const auto point = i + 1 < data.size()
                ? map[((lead - 128) << 8) | quint8(data.at(i + 1))] : 0;
            /* 无效组合仅消费首字节，后一个字节可能是 ASCII 或合法首字节。 */
            if (point)
                ++i;
            result.append(QChar(ushort(point ? point : QChar::ReplacementCharacter)));
        }
        return result;
    }
    if (codec == "gb18030")
        return decodeGb18030(data, doubleByteTail);
    QStringDecoder decoder(codec.toLatin1().constData(), flags);
    if (!decoder.isValid())
        return QString::fromUtf8(data);
    return decoder(data);
}

void SessionStore::clear()
{
    current().frames.clear();
    current().historyBytes = 0;
    resetCounters();
}

void SessionStore::noteEvent(int index, Event event, quint64 count)
{
    if (index < 0 || index >= sessions.size())
        return;
    auto &s = sessions[index];
    switch (event) {
    case Event::SequenceTimeout: s.seqTimeouts += count; break;
    case Event::ModbusTimeout: s.mbTimeouts += count; break;
    case Event::ProtocolFrame: s.protocolFrames += count; break;
    }
}

void SessionStore::resetCounters()
{
    auto &s = current();
    s.txBytes = s.rxBytes = s.txPackets = s.rxPackets = 0;
    s.rxErrors = s.txErrors = s.seqTimeouts = s.mbTimeouts = s.connTimeouts = 0;
    s.protocolFrames = s.gapGroups = 0;
    s.lastReadNs = -1;
    s.lastGapMs = 0;
    emit changed();
}

void SessionStore::save(QSettings &settings) const
{
    const auto fields = settingsSnapshot();
    for (auto it = fields.cbegin(); it != fields.cend(); ++it)
        settings.setValue(it.key(), it.value());
}

QVariantMap SessionStore::settingsSnapshot() const
{
    return deferredSettings()();
}

std::function<QVariantMap()> SessionStore::deferredSettings() const
{
    /**
     * struct SavedSession - 在当前线程截取的持久化字段
     * @id: 稳定会话标识
     * @customTitle: 自定义标题，空串表示自动命名
     * @titleIndex: 自动标题序号
     * @protocol: 连接类型
     * @draft: 发送草稿
     * @fields: 连接参数
     * @display: 显示选项
     * @otherPreferences: 其余会话设置
     * @loopback: 虚拟连接回环开关
     */
    struct SavedSession {
        QString id, customTitle;
        int titleIndex;
        QString protocol, draft;
        QVariantMap fields, display;
        QJsonObject otherPreferences;
        bool loopback;
    };
    QList<SavedSession> saved;
    saved.reserve(sessions.size());
    for (const auto &s : sessions)
        saved.append({s.id, s.customTitle, s.titleIndex, s.protocol, s.draft, s.fields,
                      s.display, s.otherPreferences, s.loopback});
    return [saved, selected = at(active).id]() -> QVariantMap {
        QJsonArray rows;
        for (const auto &s : saved) {
            auto fields = s.fields;
            fields.insert("net_proto", s.protocol);
            fields.insert("vconn_loopback", s.loopback);
            QJsonObject row = s.otherPreferences;
            row.insert("id", s.id);
            row.insert("custom_title", s.customTitle);
            row.insert("title_index", s.customTitle.isEmpty() ? QJsonValue(s.titleIndex)
                                                              : QJsonValue(QJsonValue::Null));
            row.insert("title", s.customTitle.isEmpty()
                                ? (s.titleIndex > 1 ? QStringLiteral("Session-%1").arg(s.titleIndex)
                                                    : QStringLiteral("Session"))
                                : s.customTitle);
            row.insert("conn_fields", QJsonObject::fromVariantMap(fields));
            row.insert("display_opts", QJsonObject::fromVariantMap(s.display));
            row.insert("send_draft", s.draft);
            rows.append(row);
        }
        return {{"sessions_v1", QString::fromUtf8(QJsonDocument(rows).toJson(QJsonDocument::Compact))},
                {"active_session_id", selected}};
    };
}

bool SessionStore::restore(QSettings &settings)
{
    const auto raw = settings.value("sessions_v1").toString().toUtf8();
    const auto rows = QJsonDocument::fromJson(raw).array();
    const auto selected = settings.value("active_session_id").toString();
    QList<SessionData> loaded;
    int chosen = 0;
    QSet<QString> ids;
    QSet<int> titles;
    for (const auto &entry : rows) {
        if (!entry.isObject())
            continue;
        const auto row = entry.toObject();
        SessionData s;
        const auto rawId = row.value("id");
        if (rawId.isString() || rawId.isDouble())
            s.id = rawId.toVariant().toString().trimmed();
        if (s.id.isEmpty() || ids.contains(s.id))
            s.id = freshId(loaded);
        ids.insert(s.id);
        if (s.id == selected)
            chosen = int(loaded.size());

        s.customTitle = trimTitle(row.value("custom_title").toString());
        int number = row.value("title_index").toVariant().toInt();
        if (s.customTitle.isEmpty() && !number) {
            const auto title = row.value("title").toString();
            static const QRegularExpression automatic(QStringLiteral(R"(^Session(?:-([0-9]+))?$)"));
            const auto match = automatic.match(title);
            if (match.hasMatch())
                number = match.captured(1).isEmpty() ? 1 : match.captured(1).toInt();
            else
                s.customTitle = trimTitle(title);
        }
        if (s.customTitle.isEmpty()) {
            if (number <= 0)
                number = 1;
            if (titles.contains(number))
                number = nextTitle(loaded);
            s.titleIndex = number;
            titles.insert(number);
        } else {
            s.titleIndex = 0;
        }

        s.fields = row.value("conn_fields").toObject().toVariantMap();
        s.protocol = s.fields.take("net_proto").toString();
        if (s.protocol.isEmpty())
            s.protocol = "Serial";
        s.loopback = readFlag(s.fields.take("vconn_loopback"));
        s.draft = row.value("send_draft").toString();
        s.display = row.value("display_opts").toObject().toVariantMap();
        /* 后台会话可能在首次切到该标签前就使用存档中的发送选项。 */
        if (s.display.contains("checksum"))
            s.display["checksum"] = SettingValue::choice(s.display.value("checksum"), 10);
        if (s.display.contains("append_nl"))
            s.display["append_nl"] = SettingValue::choice(s.display.value("append_nl"), 3);
        for (const auto *key : {"tx_hex", "rx_hex", "append_nl_on", "show_timestamp", "freeze_view",
                                "hexdump", "hexdump_on", "numview_on", "line_split", "packet_split",
                                "ansi_on", "terminal_on", "proto_hl_on"}) {
            if (s.display.contains(key))
                s.display[key] = readFlag(s.display.value(key));
        }
        /* 仅恢复偏好，启动时不打开端口或启动发送。 */
        for (const auto *key : {"period_ms", "period_on", "send_count", "send_target",
                                "log_wanted", "log_base_path", "log_seg", "ar_enabled",
                                "mbm_enabled", "mbm_wanted"}) {
            if (row.contains(key))
                s.otherPreferences.insert(key, row.value(key));
        }
        /* 原版重启时空周期恢复为默认值，导入和同进程切换保留空编辑框。 */
        const auto period = s.otherPreferences.value("period_ms");
        if (period.isString() && period.toString().isEmpty() && !s.otherPreferences.value("period_on").toBool())
            s.otherPreferences.insert("period_ms", "1000");
        loaded.append(s);
        if (loaded.size() == MaxSessions)
            break;
    }
    if (loaded.isEmpty())
        return false;
    for (auto &s : sessions)
        release(s);
    sessions.swap(loaded);
    active = chosen;
    emit changed();
    return true;
}
