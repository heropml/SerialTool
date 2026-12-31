/*
 * render.cpp - 按会话合并排版，保留接收边界、颜色、日志和用户选区。
 *
 * 仅在 GUI 线程操作文档。原始流量统计在会话层先行完成。
 */
#include "ui/main_window.h"
#include "ui/terminal_stamp.h"
#include "session/receive_format.h"
#include "ui/receive_tools.h"
#include "ui/resources.h"
#include "ui/terminal_mode.h"
#include "ui/frame_tools.h"
#include <QRegularExpression>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextEdit>
#include <QVarLengthArray>
#include <utility>

namespace {
constexpr qsizetype renderBytes = 64 * 1024;

/**
 * prefix() - 在分包边界生成原版时间戳和方向箭头
 * @doc: 保存相对时间起点的会话文档
 * @frame: 带方向与接收时间的原始帧
 * @mode: 时间戳格式标识
 *
 * Return: 含尾部空格的时间戳。
 */
QString prefix(QTextDocument *doc, const SessionFrame &frame, const QString &mode)
{
    QString text;
    if (mode == "epoch")
        text = QString::number(frame.time.toMSecsSinceEpoch() / 1000., 'f', 3);
    else if (mode == "relative") {
        if (!doc->property("anchor").isValid())
            doc->setProperty("anchor", frame.time);
        const auto delta = doc->property("anchor").toDateTime().msecsTo(frame.time);
        text = (delta >= 0 ? "+" : "") + QString::number(delta / 1000., 'f', 3);
    } else {
        text = frame.time.toString(mode == "time" ? "HH:mm:ss.zzz" : "yyyy/MM/dd HH:mm:ss.zzz");
    }
    return "[" + text + (frame.tx ? "] → " : "] ← ");
}

}

void TerminalMode::plainAnsi(QString &text, QString &pending, QTextCharFormat &style,
                             QList<QPair<int, QTextCharFormat>> &changes)
{
    if (pending.isEmpty() && !text.contains(QChar(27)))
        return;
    /* 超长串只保留其类别，跨包的 ESC + 反斜线仍作为一个结束符处理。 */
    const bool dropping = pending == QStringLiteral("\0csi");
    const auto raw = (dropping ? QStringLiteral("\x1b[") : pending) + text;
    pending.clear();
    text.clear();
    for (qsizetype i = 0; i < raw.size();) {
        const auto esc = raw.indexOf(QChar(27), i);
        if (esc < 0) {
            text += raw.mid(i);
            break;
        }
        text += raw.mid(i, esc - i);
        i = esc + 1;
        if (i < raw.size()) {
            const auto code = raw.at(i++);
            if (code == '[') {
                while (i < raw.size() && !(raw.at(i) >= '@' && raw.at(i) <= '~'))
                    ++i;
                if (i < raw.size()) {
                    if (raw.at(i) == 'm' && !(dropping && esc == 0) && i - esc <= 4096) {
                        TerminalMode::applySgr(style, raw.mid(esc + 2, i - esc - 2));
                        changes.append({int(text.size()), style});
                    }
                    ++i;
                    continue;
                }
                if ((dropping && esc == 0) || raw.size() - esc > 4096) {
                    pending = QStringLiteral("\0csi");
                    break;
                }
            } else if (code == ']' || code == 'P' || code == '^' || code == '_') {
                while (i < raw.size() && raw.at(i) != QChar(7)
                       && !(raw.at(i) == QChar(27) && i + 1 < raw.size() && raw.at(i + 1) == '\\'))
                    ++i;
                if (i < raw.size()) {
                    i += raw.at(i) == QChar(7) ? 1 : 2;
                    continue;
                }
                if (raw.size() - esc > 4096) {
                    pending = raw.mid(esc, 2);
                    if (raw.endsWith(QChar(27)))
                        pending += QChar(27);
                    break;
                }
            } else if (code >= ' ' && code <= '/') {
                while (i < raw.size() && raw.at(i) >= ' ' && raw.at(i) <= '/')
                    ++i;
                if (i < raw.size()) {
                    ++i;
                    continue;
                }
                pending = raw.mid(esc, 2);
                break;
            } else {
                continue;
            }
        }
        if (raw.size() - esc <= 4096)
            pending = raw.mid(esc);
        break;
    }
}

/**
 * queueFrame() - 为当前会话排队，保持数值、转储和报文边界
 * @index: 刚收到或发送数据的会话下标
 */
void MainWindow::queueFrame(int index)
{
    const auto &s = sessions_.at(index);
    const auto &frame = s.frames.constLast();
    auto &stats = details_[s.id][frame.tx ? 1 : 0];
    stats.sampleMs = frame.time.toMSecsSinceEpoch();
    const auto size = frame.data.size();
    if (!stats.smallest || size < stats.smallest)
        stats.smallest = size;
    stats.largest = qMax(stats.largest, size);
    ++stats.sizes[size <= 16 ? 0 : size <= 64 ? 1 : size <= 256 ? 2
                  : size <= 1024 ? 3 : size <= 4096 ? 4 : 5];
    if (!documents_.contains(s.id) || (frame.tx && terminalMode_->editing()))
        return;
    auto &queue = pendingFrames_[s.id];
    queuedBytes_ += frame.data.size();
    const bool continuous = !frame.tx && !s.protocol.startsWith("UDP")
        && !(s.display.value("rx_hex").toBool() && frameTools_->highlighting())
        && !s.display.value("numview_on").toBool() && !s.display.value("hexdump_on").toBool()
        && !s.display.value("terminal_on").toBool() && !s.display.value("show_timestamp").toBool();
    if (continuous && !queue.isEmpty() && !queue.last().tx && !frame.boundary
        && queue.last().peer == frame.peer && queue.last().data.size() + frame.data.size() <= renderBytes) {
        queue.last().data.append(frame.data);
    } else if (continuous && frame.data.size() > renderBytes) {
        /* 只在真实换行处切开长文本，保留包边界和跨块字符。 */
        qsizetype from = 0;
        while (frame.data.size() - from > renderBytes) {
            const auto cut = frame.data.lastIndexOf('\n', from + renderBytes - 1) + 1;
            if (cut <= from)
                break;
            queue.append({false, frame.data.mid(from, cut - from), frame.time, frame.peer,
                          !from && frame.boundary});
            from = cut;
        }
        queue.append({false, frame.data.mid(from), frame.time, frame.peer, !from && frame.boundary});
    } else {
        queue.append(frame);
    }
    if (s.protocol == "Virtual" || queuedBytes_ >= 8 * 1024 * 1024 || queue.size() >= 8192) {
        flushFrames();
    } else if (queuedBytes_ >= renderBytes && (!renderTimer_.isActive() || renderTimer_.remainingTime() > 1)) {
        renderTimer_.start(0);
    } else if (!renderTimer_.isActive()) {
        /* 短消息保持低延迟，大块输入合并同一个刷新周期的排版。 */
        const bool bulk = queuedBytes_ >= 2048 || (s.protocol == "Serial" && queuedBytes_ >= 1024);
        const int period = bulk ? 16 : 8;
        const qint64 elapsed = lastFlush_.isValid() ? lastFlush_.elapsed() : period;
        renderTimer_.start(int(qMax<qint64>(0, period - elapsed)));
    }
}

/**
 * flushFrames() - 一次排版一个文档，裁剪后恢复选区及滚动位置
 *
 * Context: GUI 线程。切换标签、关闭端点和更改显示选项前也需调用。
 */
void MainWindow::flushFrames()
{
    renderBatch(true);
}

/**
 * renderBatch() - 普通刷新按批次让出事件循环，切换显示或保存时完整排空
 * @drain: 为真时排空指定范围，否则按批次处理
 * @only: 需要同步排空的会话标识，空串表示全部会话
 */
void MainWindow::renderBatch(bool drain, const QString &only)
{
    if (pendingFrames_.isEmpty() || (!only.isEmpty() && !pendingFrames_.contains(only)))
        return;
    renderTimer_.stop();
    lastFlush_.start();
    const int count = sessions_.count();
    const int first = drain ? 0 : nextRender_;
    for (int offset = 0; offset < count; ++offset) {
        const int i = (first + offset) % count;
        const auto &s = sessions_.at(i);
        if (!only.isEmpty() && only != s.id)
            continue;
        auto it = pendingFrames_.find(s.id);
        if (it == pendingFrames_.end())
            continue;
        QVarLengthArray<SessionFrame, 8> frames;
        qsizetype bytes = 0;
        while (!it->isEmpty() && (drain || frames.isEmpty()
               || (frames.size() < 256 && bytes + it->first().data.size() <= renderBytes))) {
            bytes += it->first().data.size();
            frames.append(it->takeFirst());
        }
        if (it->isEmpty())
            pendingFrames_.erase(it);
        queuedBytes_ -= bytes;
        auto *doc = documents_.value(s.id);
        if (!doc || frames.isEmpty())
            continue;
        const bool visible = doc == output_->document();
        auto *scroll = visible ? output_->verticalScrollBar() : nullptr;
        const int y = visible ? scroll->value() : 0;
        const bool follow = visible && y >= scroll->maximum() - 4;
        const auto sel = visible ? output_->textCursor() : QTextCursor();
        const auto range = visible ? qMakePair(sel.anchor(), sel.position()) : selections_.value(s.id);
        const int from = doc->characterCount() - 1;
        QTextCursor cursor(doc);
        cursor.setPosition(from);
        cursor.beginEditBlock();
        for (const auto &frame : frames)
            renderFrame(cursor, frame, s);
        const int budget = qMax(100, doc->maximumBlockCount()) * 256;
        const int before = doc->characterCount() - 1;
        if (before > budget) {
            cursor.setPosition(0);
            cursor.setPosition(before - budget, QTextCursor::KeepAnchor);
            cursor.removeSelectedText();
        }
        cursor.endEditBlock();
        const int last = doc->characterCount() - 1;
        const int cut = qMax(0, before - last);
        if (range.first != range.second) {
            auto a = qBound(0, range.first - cut, last);
            auto b = qBound(0, range.second - cut, last);
            selections_[s.id] = {a, b};
            if (visible) {
                cursor.setPosition(a);
                cursor.setPosition(b, QTextCursor::KeepAnchor);
                output_->setTextCursor(cursor);
            }
        }
        if (!s.display.value("freeze_view").toBool())
            receiveTools_->appended(doc, qMax(0, from - cut));
        if (visible)
            scroll->setValue(follow ? scroll->maximum() : y);
        /* 单个文档排版已占用本轮预算时，先让事件循环处理输入和重绘。 */
        if (!drain && lastFlush_.elapsed() >= 4) {
            nextRender_ = (i + 1) % count;
            break;
        }
    }
    if (!pendingFrames_.isEmpty())
        renderTimer_.start(0);
    /* 批量流量只合并状态栏重排，连接切换与主动排空仍同步更新。 */
    if (drain && only.isEmpty())
        updateStats();
    else if (!statsTimer_.isActive())
        statsTimer_.start();
}

/**
 * flushSource() - 显式输出残余数值字节并释放单个来源的分块状态
 * @s: 仍持有旧格式的接收会话
 * @peer: TCP 客户端标识，其他协议使用空串
 */
void MainWindow::flushSource(const SessionData &s, const QString &peer)
{
    auto source = streams_[s.id].sources.take(peer);
    auto *doc = documents_.value(s.id);
    if (!doc)
        return;
    QString rest;
    if (s.display.value("numview_on").toBool() && !source.tail.isEmpty())
        rest = trKey("numview_tail").replace("{data}", QString::fromLatin1(source.tail.toHex(' ').toUpper()));
    else if (source.cr)
        rest = "\n";
    if (rest.isEmpty())
        return;
    logText(s.id, rest, true);
    if (!s.display.value("freeze_view").toBool()) {
        const auto original = output_->textCursor();
        const int from = doc->characterCount() - 1;
        const int anchor = original.anchor(), position = original.position();
        QTextCursor cursor(doc);
        cursor.movePosition(QTextCursor::End);
        if (rest != "\n" && cursor.block().length() > 1)
            cursor.insertBlock();
        cursor.insertText(rest, TerminalMode::colors({}, false, "fg"));
        if (original.document() == doc && anchor != position) {
            const int last = doc->characterCount() - 1;
            cursor.setPosition(qMin(anchor, last));
            cursor.setPosition(qMin(position, last), QTextCursor::KeepAnchor);
            output_->setTextCursor(cursor);
        }
        receiveTools_->appended(doc, qMin(from, doc->characterCount() - 1));
    }
}

/**
 * resetStreams() - 结束连接或更改格式时清理本会话所有来源
 * @s: 仍可访问原文档及旧显示配置的会话
 */
void MainWindow::resetStreams(const SessionData &s)
{
    if (!streams_.contains(s.id))
        return;
    for (const auto &peer : streams_[s.id].sources.keys())
        flushSource(s, peer);
    streams_.remove(s.id);
}

/**
 * renderFrame() - 按原始数据源解码并向显示和日志投递同一正文
 * @cursor: 该会话本批次的文档末尾光标
 * @frame: 收发帧，所有权属于当前批次
 * @s: 会话选项和稳定标识
 */
void MainWindow::renderFrame(QTextCursor &cursor, const SessionFrame &frame, const SessionData &s)
{
    const auto &opts = s.display;
    if (terminalMode_->render(cursor, frame, s.id, opts))
        return;
    auto &stream = streams_[s.id];
    if (!frame.marker.isEmpty()) {
        if (!cursor.block().text().isEmpty())
            cursor.insertBlock();
        cursor.insertText(frame.marker, TerminalMode::colors({}, false, "ts"));
        stream.direction.clear();
        return;
    }
    const bool separate = frame.tx || s.protocol.startsWith("UDP");
    Source temp;
    auto &source = separate ? temp : stream.sources[s.protocol == "TCP Server" ? frame.peer : QString()];
    const bool dump = opts.value("hexdump_on").toBool();
    const bool num = opts.value("numview_on").toBool();
    const bool hex = opts.value("rx_hex").toBool();
    const bool ansi = !frame.tx && !dump && !num && !hex && opts.value("ansi_on").toBool();
    const bool frozen = opts.value("freeze_view").toBool();
    const bool stamp = opts.value("show_timestamp").toBool();
    const bool lines = !frame.tx && !dump && !num && !hex && opts.value("line_split").toBool();
    if (lines && s.protocol == "TCP Server" && stream.peer != frame.peer) {
        auto prior = stream.sources.find(stream.peer);
        if (prior != stream.sources.end() && prior->cr) {
            prior->cr = false;
            stream.line = true;
        }
        stream.peer = frame.peer;
    }
    const auto role = frame.tx ? QStringLiteral("tx") : QStringLiteral("fg");
    QString text;
    auto style = source.style;
    QList<QPair<int, QTextCharFormat>> changes;
    const int width = opts.value("hexdump_width", 16).toInt();
    const int nl = qBound(0, opts.value("line_nl").toInt(), 3);
    if (dump) {
        text = ReceiveFormat::dump(frame.data, width);
    } else if (num) {
        const auto spec = opts.value("numview_spec").toList();
        text = ReceiveFormat::numeric(frame.data, spec.value(0, "u16").toString(),
                                      spec.value(1).toString() == "be", source.tail);
        if (separate && !source.tail.isEmpty()) {
            if (!text.isEmpty())
                text += '\n';
            text += trKey("numview_tail").replace("{data}", QString::fromLatin1(source.tail.toHex(' ').toUpper()));
        }
    } else if (hex) {
        text = QString::fromLatin1(frame.data.toHex(' ').toUpper()) + ' ';
    } else {
        const auto codec = opts.value("encoding", "auto").toString();
        text = separate ? SessionStore::decodeText(frame.data, codec)
                        : ReceiveFormat::decode(frame.data, codec, source.tail);
        if (ansi)
            TerminalMode::plainAnsi(text, source.escape, source.style, changes);
    }
    if (text.isEmpty())
        return;
    if (lines && nl <= 1 && !separate) {
        if (source.cr && text.startsWith('\n')) {
            text.remove(0, 1);
            stream.line = true;
            for (auto &change : changes)
                change.first = qMax(0, change.first - 1);
        } else if (source.cr) {
            text.prepend('\r');
            for (auto &change : changes)
                ++change.first;
        }
        source.cr = text.endsWith('\r');
        if (source.cr)
            text.chop(1);
        if (text.isEmpty())
            return;
    }
    bool block = dump || num || frame.tx || frame.boundary || stream.direction != role || stream.line;
    stream.direction = role;
    stream.line = false;
    const bool logging = !logs_.current(s.id).isEmpty();
    auto format = TerminalMode::colors(style, ansi, role);
    format.setProperty(QTextFormat::UserProperty + 1, hex);
    int changed = 0;
    auto output = [&](int start, int end) {
        QString header;
        if (block && stamp && (!frozen || logging))
            header = prefix(cursor.document(), frame, opts.value("ts_format").toString());
        if ((dump || num) && !header.isEmpty())
            header += '\n';
        if (logging)
            logText(s.id, header + text.mid(start, end - start), block);
        if (frozen)
            return;
        if (block && cursor.block().length() > 1)
            cursor.insertBlock();
        if (!header.isEmpty()) {
            cursor.block().setUserData(new TerminalStamp(frame.time.toMSecsSinceEpoch()));
            cursor.insertText(header, TerminalMode::colors({}, false, "ts"));
        }
        if (dump) {
            auto hexFmt = format;
            hexFmt.setProperty(QTextFormat::UserProperty + 1, true);
            const int column = qBound(8, width, 64) * 3;
            for (const auto &line : QStringView(text).split('\n')) {
                if (start++)
                    cursor.insertBlock();
                cursor.insertText(line.left(10).toString(), format);
                cursor.insertText(line.mid(10, column).toString(), hexFmt);
                cursor.insertText(line.mid(10 + column).toString(), format);
            }
            return;
        }
        while (changed < changes.size() && changes[changed].first < end) {
            const auto &change = changes[changed++];
            if (change.first > start)
                cursor.insertText(text.mid(start, change.first - start), format);
            start = qMax(start, change.first);
            format = TerminalMode::colors(change.second, true, role);
        }
        if (end > start) {
            const auto base = cursor.position();
            cursor.insertText(text.mid(start, end - start), format);
            if (hex && !frame.tx && frameTools_->highlighting())
                frameTools_->highlight(cursor, base, frame.data);
        }
    };
    int pos = 0;
    if (lines) {
        static const QRegularExpression separators[]{QRegularExpression("\r\n|\n|\r"),
            QRegularExpression("\r\n"), QRegularExpression("\n"), QRegularExpression("\r")};
        auto matches = separators[nl].globalMatch(text);
        while (matches.hasNext()) {
            const auto match = matches.next();
            output(pos, int(match.capturedStart()));
            block = true;
            pos = int(match.capturedEnd());
        }
        stream.line = pos == text.size();
    }
    if (pos < text.size())
        output(pos, int(text.size()));
}
