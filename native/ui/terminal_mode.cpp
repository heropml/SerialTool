/*
 * terminal_mode.cpp - 将原生文本编辑操作同步为设备按键并解释轻量 VT 流。
 *
 * 输入行按字形边界增量提交，只有发送成功的步骤才更新快照。
 * 接收区可见回显与原始传输统计彼此独立。
 */
#include "ui/terminal_mode.h"
#include "session/setting_value.h"
#include "ui/task_guard.h"
#include "session/receive_format.h"
#include "session/session_store.h"
#include "ui/resources.h"
#include "ui/sidebar.h"
#include <QApplication>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QInputMethod>
#include <QKeyEvent>
#include <QLabel>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSettings>
#include <QStackedLayout>
#include <QTextBlock>
#include <QTextBoundaryFinder>
#include <QTextEdit>
#include <algorithm>
#include <utility>

namespace {
enum {
    Foreground = QTextFormat::UserProperty + 420,
    Background, Bold, Underline, Reverse
};

/**
 * ansiColor() - 按原版明暗主题解析基本色、色立方、灰阶与真彩色
 * @value: 0 到 255 的索引或 QColor
 * @bright: 基本前景是否取高亮色
 *
 * Return: 当前主题下的实际颜色。
 */
QColor ansiColor(const QVariant &value, bool bright)
{
    if (value.metaType().id() == QMetaType::QColor)
        return value.value<QColor>();
    static const char *const palette[2][16] = {
        {"#1C1C1E", "#C41A16", "#007400", "#8A6D00", "#0B5FCE", "#A626A4", "#007D85", "#6E6E6E",
         "#5A5A5A", "#E0453A", "#1A8A1A", "#A67C00", "#2A7FE8", "#B944B7", "#0F9BA5", "#3A3A3A"},
        {"#6B6B6B", "#F14C4C", "#23D18B", "#F5F543", "#3B8EEA", "#D670D6", "#29B8DB", "#E5E5E5",
         "#808080", "#FF6B6B", "#4EE39A", "#FFFF7A", "#6BB1FF", "#E68FE6", "#5FD7E8", "#FFFFFF"}
    };
    int n = qBound(0, value.toInt(), 255);
    if (n < 16)
        return QColor(palette[uiColor("mode") == "dark"][bright && n < 8 ? n + 8 : n]);
    if (n < 232) {
        auto component = [](int v) { return v ? 55 + 40 * v : 0; };
        n -= 16;
        return QColor(component(n / 36), component(n / 6 % 6), component(n % 6));
    }
    int gray = 8 + 10 * (n - 232);
    return QColor(gray, gray, gray);
}

/**
 * positions() - 建立 Qt 字形边界索引，保留组合字符与代理对
 * @text: 当前单行文本
 *
 * Return: 包含行首零和行尾的 UTF-16 位置数组。
 */
QList<int> positions(const QString &text)
{
    QList<int> result{0};
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
    for (int pos = finder.toNextBoundary(); pos >= 0; pos = finder.toNextBoundary())
        result.append(pos);
    return result;
}

/**
 * indexAt() - 查找输入框位置对应的逻辑按键下标
 * @offsets: 包含末尾的单调边界数组
 * @pos: UTF-16 偏移
 *
 * Return: 对应位置或向右取整后的字形下标，不超过行长。
 */
int indexAt(const QList<int> &offsets, int pos)
{
    return int(std::lower_bound(offsets.cbegin(), offsets.cend(), qMin(pos, offsets.last()))
               - offsets.cbegin());
}

/**
 * control() - 执行一个完整的 CSI 行编辑或样式命令
 * @cursor: 文档中当前的终端光标
 * @seq: 包含 ESC 和末尾控制字母的序列
 * @style: 该来源的持久 ANSI 样式
 */
void control(QTextCursor &cursor, const QString &seq, QTextCharFormat &style)
{
    const auto params = seq.mid(2, seq.size() - 3);
    const QChar final = seq.back();
    if (final == 'm') {
        TerminalMode::applySgr(style, params);
    } else if (final == 'K' || final == 'J') {
        if (params.isEmpty() || params == "0") {
            cursor.movePosition(final == 'K' ? QTextCursor::EndOfBlock : QTextCursor::End,
                                QTextCursor::KeepAnchor);
            cursor.removeSelectedText();
        } else if (final == 'J' && params == "2") {
            cursor.select(QTextCursor::Document);
            cursor.removeSelectedText();
        }
    } else if (final == 'D' || final == 'C') {
        const bool left = final == 'D';
        int count = 1;
        if (!params.isEmpty() && std::all_of(params.cbegin(), params.cend(),
                                              [](QChar c) { return c.isDigit(); })) {
            bool ok;
            count = params.toInt(&ok);
            count = ok ? qMin(count, 100000) : 100000;
        }
        while (count-- && !(left ? cursor.atBlockStart() : cursor.atBlockEnd()))
            if (!cursor.movePosition(left ? QTextCursor::PreviousCharacter : QTextCursor::NextCharacter))
                break;
    }
}
}

void TerminalMode::applySgr(QTextCharFormat &style, const QString &params)
{
    QList<int> codes;
    for (const auto &raw : params.split(';')) {
        const auto token = raw.trimmed();
        if (!std::all_of(token.cbegin(), token.cend(), [](QChar c) { return c.isDigit(); }))
            return;
        codes.append(token.left(6).toInt());
    }
    auto byte = [&codes](int index) { return qBound(0, codes[index], 255); };
    for (int i = 0; i < codes.size(); ++i) {
        const int code = codes[i];
        if (!code)
            style = QTextCharFormat();
        else if (code == 1 || code == 22)
            style.setProperty(Bold, code == 1);
        else if (code == 4 || code == 24)
            style.setProperty(Underline, code == 4);
        else if (code == 7 || code == 27)
            style.setProperty(Reverse, code == 7);
        else if (code == 39 || code == 49)
            style.clearProperty(code == 39 ? Foreground : Background);
        else if ((30 <= code && code <= 37) || (90 <= code && code <= 97))
            style.setProperty(Foreground, code % 10 + (code >= 90 ? 8 : 0));
        else if ((40 <= code && code <= 47) || (100 <= code && code <= 107))
            style.setProperty(Background, code % 10 + (code >= 100 ? 8 : 0));
        else if (code == 38 || code == 48) {
            const int key = code == 38 ? Foreground : Background;
            if (codes.value(i + 1) == 5 && i + 2 < codes.size()) {
                style.setProperty(key, byte(i + 2));
                i += 2;
            } else if (codes.value(i + 1) == 2 && i + 4 < codes.size()) {
                style.setProperty(key, QColor(byte(i + 2), byte(i + 3), byte(i + 4)));
                i += 4;
            } else {
                break;
            }
        }
    }
}

QTextCharFormat TerminalMode::colors(const QTextCharFormat &style, bool enabled, const QString &role)
{
    QTextCharFormat result = enabled ? style : QTextCharFormat();
    result.setProperty(QTextFormat::UserProperty, role);
    const bool reverse = result.boolProperty(Reverse);
    const bool bold = result.boolProperty(Bold);
    auto fg = result.property(reverse ? Background : Foreground);
    auto bg = result.property(reverse ? Foreground : Background);
    result.setForeground(fg.isValid() ? ansiColor(fg, bold) : QColor(uiColor(reverse ? "bg" : role)));
    if (bg.isValid())
        result.setBackground(ansiColor(bg, false));
    else if (reverse)
        result.setBackground(QColor(uiColor("fg")));
    if (bold)
        result.setFontWeight(QFont::Bold);
    if (result.boolProperty(Underline))
        result.setFontUnderline(true);
    return result;
}

TerminalMode::TerminalMode(SessionStore &sessions, QSettings &settings, SideBar *side,
                           QTextEdit *input, QTextEdit *output, QHBoxLayout *editors, QWidget *parent)
    : QObject(parent), sessions_(sessions), settings_(settings), side_(side), input_(input),
      output_(output), editor_(new QTextEdit(input->parentWidget())),
      mode_(side->findChild<QAbstractButton *>("sw_terminal")),
      echo_(side->findChild<QAbstractButton *>("sw_term_echo")),
      period_(side->findChild<QAbstractButton *>("sw_period")),
      enter_(side->findChild<QComboBox *>("cb_term_enter"))
{
    editor_->setObjectName("SendBox");
    editor_->setProperty("terminalEditor", true);
    editor_->setFont(monoFont(10));
    editor_->setAcceptRichText(false);
    editor_->setFixedHeight(64);
    editor_->hide();
    editors->addWidget(editor_, 1);
    editor_->installEventFilter(this);
    editor_->viewport()->installEventFilter(this);
    connect(editor_->document(), &QTextDocument::contentsChange, this,
            [this](int pos, int, int) { change_ = pos; });
    connect(editor_, &QTextEdit::textChanged, this, &TerminalMode::edited);
    connect(editor_, &QTextEdit::cursorPositionChanged, this, &TerminalMode::moved);
    connect(input_, &QTextEdit::textChanged, this, &TerminalMode::updateEditors);
    for (auto *btn : input_->parentWidget()->findChildren<QPushButton *>())
        if (btn->property("ui_key") == "clear")
            connect(btn, &QPushButton::clicked, editor_, &QTextEdit::clear);
    for (const auto *name : {"cb_view_mode", "cb_hexdump_width", "cb_numview_type",
                             "sw_show_timestamp", "sw_packet_split", "ed_packet_timeout",
                             "sw_line_split", "cb_line_nl", "sw_tx_hex", "sw_append_newline",
                             "cb_append_nl", "sw_period", "ed_period_ms", "cb_checksum", "sw_freeze_view"})
        if (auto *widget = side->findChild<QWidget *>(name))
            exclusive_.append(widget);
    const QStringList keys{"view_mode", "show_timestamp", "packet_split", "line_split",
                           "hex_send", "append_newline", "period", "checksum", "freeze_view"};
    for (auto *label : side->findChildren<QLabel *>())
        if (keys.contains(label->property("tr_text").toString()))
            labels_.append(label);
    {
        QSignalBlocker a(echo_), b(enter_);
        echo_->setChecked(settings.value("terminal_echo", false).toBool());
        enter_->setCurrentIndex(SettingValue::choice(settings.value("terminal_enter"), enter_->count()));
    }
    connect(mode_, &QAbstractButton::toggled, this, &TerminalMode::toggle);
    connect(echo_, &QAbstractButton::toggled, this, [this](bool on) {
        settings_.setValue("terminal_echo", on);
        for (auto &state : states_) {
            hide(state);
            show(state);
        }
    });
    connect(enter_, &QComboBox::currentIndexChanged, this, [this](int index) {
        settings_.setValue("terminal_enter", index);
    });
    elapsed_.start();
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &TerminalMode::expire);
}

bool TerminalMode::active() const
{
    return mode_->isChecked();
}

bool TerminalMode::editing() const
{
    return editing_;
}

bool TerminalMode::shouldSubmit() const
{
    return active() && sessions_.current().open
           && (!editor_->document()->isEmpty() || input_->document()->isEmpty());
}

bool TerminalMode::handle(QEvent *event)
{
    return active() && event->type() == QEvent::ToolTip;
}

void TerminalMode::submit()
{
    if (!active() || !sessions_.current().open || sessions_.current().id != current_)
        return;
    QGuiApplication::inputMethod()->commit();
    if (finishLine(states_[current_]))
        restore();
    editor_->setFocus();
}

void TerminalMode::collectOptions(QVariantMap &fields) const
{
    fields["terminal_echo"] = echo_->isChecked();
    fields["terminal_enter"] = enter_->currentIndex();
}

void TerminalMode::clear()
{
    auto &state = states_[current_];
    state.start = state.preview = state.vt = {};
    state.streams.clear();
    state.visible.clear();
    state.expected.clear();
    state.buffer.clear();
}

/**
 * toggle() - 清空上一模式的运行状态并执行发送与冻结互斥
 * @on: 用户选中的终端开关
 */
void TerminalMode::toggle(bool on)
{
    if (updating_ || current_ != sessions_.current().id)
        return;
    emit switching();
    discard(current_);
    auto &s = sessions_.current();
    s.display["terminal_on"] = on;
    settings_.setValue("terminal_mode", on);
    if (on) {
        input_->clear();
        period_->setChecked(false);
        emit entering();
    }
    sync();
    emit notice(trKey(on ? "term_on" : "term_off"));
}

void TerminalMode::sync()
{
    if (updating_)
        return;
    QScopedValueRollback<bool> lock(updating_, true);
    auto &s = sessions_.current();
    if (!s.display.contains("terminal_on"))
        s.display["terminal_on"] = current_.isEmpty() && settings_.value("terminal_mode", false).toBool();
    const bool on = s.display.value("terminal_on").toBool();
    for (const auto &id : states_.keys()) {
        bool keep = false;
        for (int i = 0; i < sessions_.count(); ++i) {
            const auto &entry = sessions_.at(i);
            if (entry.id != id)
                continue;
            auto &state = states_[id];
            keep = entry.generation == state.generation;
            if (keep && entry.protocol == "TCP Server")
                for (const auto &peer : state.streams.keys())
                    if (!entry.peers.contains(peer))
                        state.streams.remove(peer);
            break;
        }
        if (!keep)
            discard(id);
    }
    const bool restoreLine = current_ != s.id || !states_.contains(s.id);
    current_ = s.id;
    states_[current_].generation = s.generation;
    if (restoreLine)
        restore();
    {
        QSignalBlocker block(mode_);
        mode_->setChecked(on);
    }
    if (on) {
        s.display["freeze_view"] = false;
        side_->sec_send_term->setChecked(true);
        side_->sw_freeze_view->setChecked(false);
    }
    if (disabled_ != on) {
        disabled_ = on;
        for (auto *widget : std::as_const(exclusive_))
            widget->setEnabled(!on);
        for (auto *label : std::as_const(labels_)) {
            if (on) {
                auto *effect = new QGraphicsOpacityEffect(label);
                effect->setOpacity(0.4);
                label->setGraphicsEffect(effect);
            } else {
                label->setGraphicsEffect(nullptr);
            }
        }
    }
    if (auto *ansi = side_->findChild<QWidget *>("sw_ansi")) {
        auto *host = ansi->parentWidget()->parentWidget();
        if (auto *stack = qobject_cast<QStackedLayout *>(host->layout()))
            stack->setCurrentIndex(on ? 0 : side_->cb_view_mode->currentIndex());
    }
    editor_->setPlaceholderText(trKey("term_send_ph"));
    updateEditors();
}

/**
 * updateEditors() - 在线时显示当前行，已有普通草稿时并排保留两个输入框
 */
void TerminalMode::updateEditors()
{
    const bool live = active() && sessions_.current().open;
    const bool draft = !live || !input_->document()->isEmpty();
    const bool focusLive = live && input_->hasFocus() && (editor_->isHidden() || !draft);
    const bool focusDraft = !live && editor_->hasFocus();
    editor_->setVisible(live);
    input_->setVisible(draft);
    if (focusLive)
        editor_->setFocus();
    else if (focusDraft)
        input_->setFocus();
}

/**
 * restore() - 将设备确认的行恢复到编辑器，避免由程序同步触发二次发送
 * @undoable: 多行粘贴后允许撤销最后一行
 */
void TerminalMode::restore(bool undoable)
{
    const auto &state = states_[current_];
    QSignalBlocker suppress(editor_);
    if (undoable) {
        editor_->clear();
        editor_->insertPlainText(state.text);
    } else {
        editor_->setPlainText(state.text);
    }
    auto cursor = editor_->textCursor();
    cursor.setPosition(state.position);
    editor_->setTextCursor(cursor);
}

/**
 * eventFilter() - 拦截逐键框的提交及控制字符，保留原生编辑和组合输入
 * @object: 逐键输入框或其视口
 * @event: 原始 Qt 事件
 *
 * Return: 已消费终端按键时为真。
 */
bool TerminalMode::eventFilter(QObject *object, QEvent *event)
{
    if (event->type() != QEvent::KeyPress && event->type() != QEvent::MouseButtonRelease)
        return false;
    if (!active() || !sessions_.current().open || current_ != sessions_.current().id)
        return false;
    if (object == editor_->viewport() && event->type() == QEvent::MouseButtonRelease) {
        moved();
        return false;
    }
    if (object != editor_ || event->type() != QEvent::KeyPress)
        return false;
    const auto *key = static_cast<QKeyEvent *>(event);
    const int code = key->key();
    if (code == Qt::Key_Return || code == Qt::Key_Enter) {
        if (!key->isAutoRepeat())
            submit();
        return true;
    }
    if (key->matches(QKeySequence::Copy) && !editor_->textCursor().hasSelection()) {
        if (send(QByteArray(1, '\x03'))) {
            auto &state = states_[current_];
            hide(state);
            state.start = {};
            state.text.clear();
            state.position = 0;
            restore();
        }
        return true;
    }
    if (key->modifiers() == Qt::NoModifier
        && (code == Qt::Key_Up || code == Qt::Key_Down || code == Qt::Key_Escape)) {
        send(code == Qt::Key_Up ? "\x1b[A" : code == Qt::Key_Down ? "\x1b[B" : "\x1b");
        return true;
    }
    if (key->modifiers() == Qt::ControlModifier && code >= Qt::Key_A && code <= Qt::Key_Z
        && !QStringLiteral("ACVXYZ").contains(QChar(code))) {
        send(QByteArray(1, char(code - Qt::Key_A + 1)));
        return true;
    }
    return false;
}

/**
 * send() - 将单个终端按键或一段已编码的输入交付会话
 * @data: 本次发送的完整字节，调用期间有效
 *
 * Return: 连接未改变且完整接受时为真。
 */
bool TerminalMode::send(const QByteArray &data)
{
    const auto generation = sessions_.current().generation;
    if (current_ != sessions_.current().id || !sessions_.current().open || data.isEmpty())
        return false;
    const auto role = sessions_.task(current_);
    if (blocksManualSend(role)) {
        emit notice(taskNotice(role));
        return false;
    }
    QScopedValueRollback<bool> sending(editing_, true);
    const auto error = sessions_.sendBytesAt(sessions_.currentIndex(), data);
    if (!error.isEmpty())
        emit notice(trKey(error));
    return error.isEmpty() && current_ == sessions_.current().id
           && generation == sessions_.current().generation;
}

/**
 * moveTo() - 每成功发送一次箭头才推进一次设备光标
 * @state: 当前会话可写快照
 * @target: 目标 UTF-16 偏移，自动调整到完整字形边界
 *
 * Return: 全程移动成功时为真，失败时保留已执行位置。
 */
bool TerminalMode::moveTo(State &state, int target)
{
    if (target == state.position)
        return true;
    const auto offsets = positions(state.text);
    const int end = indexAt(offsets, target);
    int index = indexAt(offsets, state.position);
    const int step = end < index ? -1 : 1;
    while (index != end) {
        if (!send(step < 0 ? "\x1b[D" : "\x1b[C"))
            return false;
        index += step;
        state.position = offsets[index];
    }
    return true;
}

/**
 * replace() - 将一次原生编辑变为设备移动、删除和插入操作
 * @state: 当前会话已成功发送的行及光标
 * @next: 编辑器的新行，不含结束符
 * @change: Qt 报告的变更起始 UTF-16 偏移
 *
 * Return: 所有操作成功时为真。相同的前后缀按编辑位置消歧。
 */
bool TerminalMode::replace(State &state, const QString &next, int change)
{
    if (next == state.text)
        return true;
    const auto oldPos = positions(state.text);
    const auto newPos = positions(next);
    const int oldLength = int(oldPos.size()) - 1;
    const int newLength = int(newPos.size()) - 1;
    const int limit = qMin(oldLength, newLength);
    auto same = [&](int a, int b) {
        return QStringView(state.text).mid(oldPos[a], oldPos[a + 1] - oldPos[a])
               == QStringView(next).mid(newPos[b], newPos[b + 1] - newPos[b]);
    };
    int prefix = 0, suffix = 0;
    while (prefix < limit && same(prefix, prefix))
        ++prefix;
    while (suffix < limit && same(oldLength - suffix - 1, newLength - suffix - 1))
        ++suffix;
    const int preserved = qMin(limit, prefix + suffix);
    const int start = qMin(prefix, qMax(preserved - suffix, indexAt(oldPos, change)));
    const int oldEnd = start + oldLength - preserved;
    const int newEnd = start + newLength - preserved;
    const bool backwards = state.position == oldPos[oldEnd] && oldEnd > start;
    if (!backwards && !moveTo(state, oldPos[start]))
        return false;
    for (int i = start; i < oldEnd; ++i) {
        const int at = backwards ? oldEnd - 1 - (i - start) : i;
        const int size = oldPos[at + 1] - oldPos[at];
        if (!send(backwards ? "\x7f" : "\x1b[3~"))
            return false;
        if (backwards)
            state.position -= size;
        state.text.remove(state.position, size);
    }
    if (start < newEnd) {
        const auto text = next.mid(newPos[start], newPos[newEnd] - newPos[start]);
        auto data = SessionStore::encodeText(text, side_->cb_encoding->currentData().toString());
        if (data.isEmpty() || !send(data))
            return false;
        state.text.insert(state.position, text);
        state.position += int(text.size());
    }
    return true;
}

/**
 * moved() - 只在原生选区收起时同步光标，拖选与复制不发送任何数据
 */
void TerminalMode::moved()
{
    if (updating_ || !active() || !sessions_.current().open || current_ != sessions_.current().id)
        return;
    auto cursor = editor_->textCursor();
    if (cursor.hasSelection() || QApplication::mouseButtons().testFlag(Qt::LeftButton))
        return;
    auto &state = states_[current_];
    if (state.position == cursor.position() || editor_->toPlainText() != state.text)
        return;
    if (!moveTo(state, cursor.position()) && sessions_.current().open) {
        QSignalBlocker suppress(editor_);
        cursor.setPosition(state.position);
        editor_->setTextCursor(cursor);
    }
}

/**
 * edited() - 同步键入、组合输入提交、粘贴、撤销和重做
 */
void TerminalMode::edited()
{
    if (updating_ || !active() || !sessions_.current().open || current_ != sessions_.current().id)
        return;
    const auto text = editor_->toPlainText();
    auto &state = states_[current_];
    if (text == state.text)
        return;
    const auto lines = text.split('\n');
    int position = editor_->textCursor().position();
    int start = change_;
    hide(state);
    bool ok = true;
    for (int i = 0; i < lines.size(); ++i) {
        const auto &line = lines[i];
        if (!line.isEmpty() && state.start.isNull()) {
            state.start = QTextCursor(output_->document());
            state.start.movePosition(QTextCursor::End);
            state.start.setKeepPositionOnInsert(true);
        }
        ok = replace(state, line, start);
        if (ok && i + 1 == lines.size())
            ok = moveTo(state, qMax(0, position));
        if (!ok || i + 1 == lines.size())
            break;
        ok = finishLine(state);
        if (!ok)
            break;
        position -= int(line.size()) + 1;
        start = 0;
    }
    if (!sessions_.current().open)
        return;
    if (!ok || lines.size() > 1)
        restore(ok);
    show(state);
}

/**
 * received() - 识别输入起点后由设备原样回送的前缀
 * @state: 当前终端的输入及起点
 *
 * Return: 回显前缀及该行是否已经换行。
 */
QPair<QString, bool> TerminalMode::received(const State &state) const
{
    if (state.start.isNull())
        return {};
    QTextCursor cursor(state.start);
    cursor.clearSelection();
    const auto block = cursor.block();
    if (block.position() + block.length() - 1 - cursor.position() > state.text.size())
        return {};
    cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
    const auto tail = cursor.selectedText();
    if (block != cursor.document()->lastBlock())
        return tail == state.text ? qMakePair(tail, true) : QPair<QString, bool>();
    return state.text.startsWith(tail) ? qMakePair(tail, false) : QPair<QString, bool>();
}

/**
 * hide() - 只移除仍与快照一致的未确认预览，避免误删异步正文
 * @state: 预览所属会话
 */
void TerminalMode::hide(State &state)
{
    auto cursor = state.preview;
    state.preview = {};
    if (!cursor.isNull()) {
        const auto end = cursor.position() + state.visible.size();
        if (end < cursor.document()->characterCount()) {
            cursor.clearSelection();
            cursor.setPosition(int(end), QTextCursor::KeepAnchor);
            if (cursor.selectedText() == state.visible)
                cursor.removeSelectedText();
        }
    }
    state.visible.clear();
}

/**
 * show() - 预览本地输入尚未被设备回显的部分
 * @state: 预览所属会话，允许后台文档
 */
void TerminalMode::show(State &state)
{
    if (!echo_->isChecked() || state.start.isNull() || state.text.isEmpty())
        return;
    state.visible = state.text.mid(received(state).first.size());
    if (state.visible.isEmpty())
        return;
    state.preview = QTextCursor(state.start.document());
    state.preview.movePosition(QTextCursor::End);
    state.preview.setKeepPositionOnInsert(true);
    QTextCursor writer(state.preview);
    writer.setKeepPositionOnInsert(false);
    writer.insertText(state.visible, colors({}, false, "fg"));
}

/**
 * finishLine() - 仅补发送行结束符并合并已接收前缀，保留原始收发计数
 * @state: 当前终端行
 *
 * Return: 结束符发送成功时为真。
 */
bool TerminalMode::finishLine(State &state)
{
    const int index = enter_->currentIndex();
    if (!send(index == 1 ? "\n" : index == 2 ? "\r\n" : "\r"))
        return false;
    hide(state);
    const auto &proto = sessions_.current().protocol;
    const bool single = proto != "TCP Server" && !proto.startsWith("UDP");
    const auto seen = single ? received(state) : QPair<QString, bool>();
    state.start = {};
    auto *scroll = output_->verticalScrollBar();
    const bool follow = scroll->value() >= scroll->maximum() - 4;
    if ((!state.text.isEmpty() && !seen.second) || (state.text.isEmpty() && echo_->isChecked())) {
        QTextCursor writer(output_->document());
        writer.movePosition(QTextCursor::End);
        const auto suffix = state.text.mid(seen.first.size());
        QString text = suffix + '\n';
        if (!state.text.isEmpty() && seen.first.isEmpty() && !writer.atBlockStart())
            text.prepend('\n');
        writer.insertText(text, colors({}, false, "tx"));
        state.vt = writer;
        state.vt.setKeepPositionOnInsert(true);
        emit logged(current_, text, true);
        if (single) {
            state.expected.append({suffix, elapsed_.elapsed() + 1500});
            if (!timer_.isActive())
                timer_.start(1500);
        }
    }
    state.text.clear();
    state.position = 0;
    if (follow)
        scroll->setValue(scroll->maximum());
    return true;
}

/**
 * reconcile() - 折叠带完整行结束符的设备回显，保留不相符的设备正文
 * @state: 当前会话回显队列
 * @text: 该来源刚解码的字符串
 *
 * Return: 未被已提交输入覆盖的接收正文。
 */
QString TerminalMode::reconcile(State &state, QString text)
{
    if (state.expected.isEmpty() || text.isEmpty())
        return text;
    text.prepend(state.buffer);
    state.buffer.clear();
    while (!state.expected.isEmpty() && !text.isEmpty()) {
        const auto &suffix = state.expected.first().first;
        if (suffix.startsWith(text) || text == suffix + '\r') {
            state.buffer = text;
            return {};
        }
        const auto n = suffix.size();
        if (!text.startsWith(suffix) || (text[n] != '\r' && text[n] != '\n')) {
            state.expected.clear();
            break;
        }
        text.remove(0, n + (text.mid(n, 2) == "\r\n" ? 2 : 1));
        state.expected.removeFirst();
    }
    return text;
}

/**
 * expire() - 到期后把尚未认领的回显前缀恢复为正文
 */
void TerminalMode::expire()
{
    const qint64 now = elapsed_.elapsed();
    qint64 next = -1;
    for (auto it = states_.begin(); it != states_.end(); ++it) {
        auto &state = it.value();
        while (!state.expected.isEmpty() && state.expected.first().second <= now) {
            auto suffix = state.expected.takeFirst().first;
            if (!state.buffer.isEmpty() && state.buffer != suffix + '\r' && !state.vt.isNull()) {
                hide(state);
                QTextCursor cursor(state.vt.document());
                append(cursor, state, state.streams[QString()], it.key(), state.buffer, state.streams[QString()].ansi);
                show(state);
            }
            state.buffer.clear();
        }
        if (!state.expected.isEmpty() && (next < 0 || state.expected.first().second < next))
            next = state.expected.first().second;
    }
    if (next < 0)
        timer_.stop();
    else
        timer_.start(int(qMax<qint64>(1, next - now)));
}

/**
 * discard() - 连接代次或终端模式改变时释放旧流状态
 * @id: 需要清理的会话标识
 */
void TerminalMode::discard(const QString &id)
{
    auto state = states_.take(id);
    hide(state);
    if (!state.vt.isNull() && !state.buffer.isEmpty()
        && (state.expected.isEmpty() || state.buffer != state.expected.first().first + '\r')) {
        QTextCursor cursor(state.vt.document());
        append(cursor, state, state.streams[QString()], id, state.buffer, state.streams[QString()].ansi);
    }
}

/**
 * append() - 延续设备光标并解释跨块控制序列，普通文本按连续片段写入
 * @cursor: 调用方持有的文档编辑光标
 * @state: 会话光标和临时回显
 * @stream: 当前来源独占的解码状态
 * @id: 日志所属的会话标识
 * @text: 已解码并去掉重复回显的正文
 * @ansi: 是否显示 ANSI 颜色，不影响控制序列识别
 */
void TerminalMode::append(QTextCursor &cursor, State &state, Stream &stream,
                          const QString &id, const QString &text, bool ansi)
{
    if (text.isEmpty())
        return;
    if (!state.vt.isNull() && state.vt.document() == cursor.document())
        cursor.setPosition(state.vt.position());
    else
        cursor.movePosition(QTextCursor::End);
    QString loggedText, run;
    auto format = colors(stream.style, ansi, "fg");
    auto flush = [&] {
        if (!run.isEmpty()) {
            cursor.insertText(run, format);
            loggedText.append(run);
            run.clear();
        }
    };
    auto &esc = stream.escape;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const auto c = text[i];
        const bool final = '@' <= c && c <= '~';
        if (stream.discardOsc) {
            stream.discardOsc = !(c == '\a' || (stream.priorEsc && c == '\\'));
            stream.priorEsc = c == '\x1b';
            continue;
        }
        if (stream.discardCsi) {
            stream.discardCsi = !final;
            continue;
        }
        if (!esc.isEmpty()) {
            esc.append(c);
            if (esc.startsWith("\x1b]")) {
                if (c == '\a' || esc.endsWith("\x1b\\")) {
                    esc.clear();
                } else if (esc.size() > 128) {
                    stream.priorEsc = c == '\x1b';
                    stream.discardOsc = true;
                    esc.clear();
                }
            } else if (esc.startsWith("\x1b[")) {
                if (esc.size() > 64) {
                    stream.discardCsi = !final;
                    esc.clear();
                } else if (esc.size() > 2 && final) {
                    control(cursor, esc, stream.style);
                    if (esc == "\x1b[2J") {
                        if (output_->document() == cursor.document())
                            output_->setExtraSelections({});
                        emit screenCleared(cursor.document());
                    }
                    format = colors(stream.style, ansi, "fg");
                    esc.clear();
                }
            } else if (c < ' ' || c > '/' || esc.size() > 16) {
                esc.clear();
            }
            continue;
        }
        if (c == '\x1b') {
            flush();
            esc = c;
        } else if (c == '\b') {
            flush();
            if (!cursor.atBlockStart())
                cursor.movePosition(QTextCursor::PreviousCharacter);
        } else if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n' && cursor.atEnd()) {
            /* 文末连续输出时整批插入，避免每行都提交两次排版。 */
            run.append('\n');
            ++i;
        } else if (c == '\r') {
            flush();
            cursor.movePosition(QTextCursor::StartOfBlock);
        } else if (c == '\n') {
            if (!cursor.atEnd()) {
                flush();
                cursor.movePosition(QTextCursor::End);
            }
            run.append('\n');
        } else if (c == '\t' || (c >= ' ' && c != QChar::ReplacementCharacter && c != '\x7f')) {
            if (!run.isEmpty() || cursor.atBlockEnd()) {
                run.append(c);
            } else {
                flush();
                auto n = c.isHighSurrogate() && i + 1 < text.size() && text[i + 1].isLowSurrogate() ? 2 : 1;
                auto character = text.mid(i, n);
                cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
                cursor.insertText(character, format);
                loggedText.append(character);
                i += n - 1;
            }
        }
    }
    flush();
    state.vt = cursor;
    state.vt.setKeepPositionOnInsert(true);
    if (!loggedText.isEmpty())
        emit logged(id, loggedText, false);
}

bool TerminalMode::render(QTextCursor &cursor, const SessionFrame &frame, const QString &sessionId,
                          const QVariantMap &opts)
{
    if (!opts.value("terminal_on").toBool())
        return false;
    if (!frame.marker.isEmpty()) {
        auto &state = states_[sessionId];
        hide(state);
        cursor.movePosition(QTextCursor::End);
        if (!cursor.atBlockStart())
            cursor.insertBlock();
        cursor.insertText(frame.marker, colors({}, false, "ts"));
        cursor.insertBlock();
        state.vt = cursor;
        state.vt.setKeepPositionOnInsert(true);
        show(state);
        return true;
    }
    if (frame.tx) {
        states_[sessionId].vt = {};
        return editing_;
    }
    const SessionData *session = nullptr;
    for (int i = 0; i < sessions_.count(); ++i)
        if (sessions_.at(i).id == sessionId)
            session = &sessions_.at(i);
    if (!session)
        return true;
    if (states_.contains(sessionId) && states_[sessionId].generation != session->generation)
        discard(sessionId);
    auto &state = states_[sessionId];
    state.generation = session->generation;
    const bool datagram = session->protocol.startsWith("UDP");
    const auto source = session->protocol == "TCP Server" || datagram ? frame.peer : QString();
    if (!state.streams.contains(source) && state.streams.size() >= 128)
        state.streams.erase(state.streams.begin());
    auto &stream = state.streams[source];
    const auto encoding = opts.value("encoding", "auto").toString();
    if (encoding != stream.encoding) {
        stream.tail.clear();
        stream.encoding = encoding;
    }
    auto text = ReceiveFormat::decode(frame.data, encoding, stream.tail);
    if (datagram)
        stream.tail.clear();
    stream.ansi = opts.value("ansi_on").toBool();
    text = reconcile(state, text);
    if (!text.isEmpty()) {
        hide(state);
        append(cursor, state, stream, sessionId, text, opts.value("ansi_on").toBool());
        show(state);
    }
    return true;
}
