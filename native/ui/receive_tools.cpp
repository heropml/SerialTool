/*
 * receive_tools.cpp - 接收区的搜索、筛选、关键字分组、书签和选区校验。
 *
 * 使用 QTextCursor 的 UTF-16 坐标和附加选区，不向原始正文插入标记。
 */
#include "ui/receive_tools.h"
#include "ui/list_dialog_style.h"
#include "session/session_store.h"
#include "ui/controls.h"
#include "ui/sidebar.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QColorDialog>
#include <QDialog>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMouseEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QStatusBar>
#include <QTextBlock>
#include <algorithm>
#include <utility>

namespace {
constexpr int pageSize = 2000;
constexpr int selectionLimit = 16 * 1024;
constexpr int convertLimit = 64 * 1024;

/**
 * matchPattern() - 构造关键字与查找栏共用的匹配表达式
 * @term: 用户输入的查找内容
 * @mode: plain、regex 或 hex
 * @sensitive: 是否区分大小写
 *
 * Return: 输入非法、为空或正则存在嵌套重复时返回永不命中的表达式。
 */
QRegularExpression matchPattern(QString term, const QString &mode, bool sensitive)
{
    static const QRegularExpression never("(?!)");
    if (term.isEmpty())
        return never;
    if (mode == "hex") {
        term.remove(QRegularExpression("(?i)0x|[\\s,]+"));
        if (term.isEmpty() || term.size() % 2 || term.contains(QRegularExpression("[^0-9a-fA-F]")))
            return never;
        term = QString::fromLatin1(QByteArray::fromHex(term.toLatin1()).toHex(' ').toUpper())
                   .replace(" ", "\\s*");
    } else if (mode == "regex") {
        static const QRegularExpression nested(R"(\([^()]*[+*}][^()]*\)[+*{])");
        if (term.size() > 4096 || nested.match(term).hasMatch())
            return never;
        term.prepend("(*LIMIT_MATCH=100000)(*LIMIT_DEPTH=256)");
    } else {
        term = QRegularExpression::escape(term);
    }
    QRegularExpression result(term, QRegularExpression::UseUnicodePropertiesOption);
    if (!sensitive)
        result.setPatternOptions(result.patternOptions() | QRegularExpression::CaseInsensitiveOption);
    return result.isValid() ? result : never;
}

/**
 * range() - 建立追加时不会自动吞入新内容的选区
 * @doc: 原始接收文档
 * @start: UTF-16 起点
 * @end: 不含的终点
 *
 * Return: 由 Qt 跟踪文档变化的光标副本。
 */
QTextCursor range(QTextDocument *doc, int start, int end)
{
    QTextCursor cursor(doc);
    cursor.setPosition(start);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    cursor.setKeepPositionOnInsert(true);
    return cursor;
}

/**
 * dumpColumn() - 定位转储行中的字节列
 * @line: 包含偏移与 ASCII 列的完整行
 *
 * Return: 不含结束位置的范围，非转储行返回空区间。
 */
QPair<int, int> dumpColumn(const QString &line)
{
    static const QRegularExpression offset("^[0-9A-Fa-f]{8}  ");
    const int end = line.indexOf(" |", 10);
    if (end < 10 || !offset.match(line).hasMatch())
        return {};
    return {10, end};
}

/**
 * visibleHex() - 仅保留转储的字节列，屏蔽其他列并保持原始坐标
 * @text: 搜索使用的原文副本
 */
void visibleHex(QString &text)
{
    for (int start = 0; start < text.size();) {
        const int newline = text.indexOf('\n', start);
        const int end = newline < 0 ? int(text.size()) : newline;
        const auto cols = dumpColumn(text.mid(start, end - start));
        std::fill(text.begin() + start, text.begin() + start + cols.first, QChar('|'));
        std::fill(text.begin() + start + cols.second, text.begin() + end, QChar('|'));
        start = end + 1;
    }
}

/**
 * paintButton() - 以色块显示规则的实际颜色
 * @button: 所属行的颜色按钮
 * @color: 目标颜色
 */
void paintButton(QPushButton *button, const QColor &color)
{
    button->setProperty("color", color.name());
    button->setStyleSheet("background:" + color.name() + ";border-radius:5px;border:1px solid #999;");
}
}

ReceiveTools::ReceiveTools(SessionStore &sessions, QSettings &settings, SideBar *side,
                           QTextEdit *output, QHBoxLayout *receiveRow, QWidget *parent)
    : QObject(parent), sessions_(sessions), settings_(settings), side_(side), output_(output), window_(parent)
{
    setObjectName("ReceiveTools");
    group_ = nullptr;
    filter_ = nullptr;
    for (int i = 0; i < receiveRow->count(); ++i) {
        auto *w = receiveRow->itemAt(i)->widget();
        if (!w)
            continue;
        if (w->objectName() == "KeywordGroup")
            group_ = qobject_cast<QComboBox *>(w);
        const QString key = w->property("ui_key").toString();
        if (key == "filter_highlight")
            filter_ = qobject_cast<QPushButton *>(w);
        if (key == "kw_highlight")
            connect(qobject_cast<QPushButton *>(w), &QPushButton::clicked, this, &ReceiveTools::editor);
    }
    Q_ASSERT(filter_ && group_);
    filter_->setCheckable(true);
    bottom_ = command("to_bottom", "ToBottomBtn");
    bottom_->setParent(output_);
    bottom_->hide();
    connect(bottom_, &QPushButton::clicked, this, [this] {
        auto *scroll = output_->verticalScrollBar();
        scroll->setValue(scroll->maximum());
    });
    for (auto *timer : {&debounce_, &change_, &save_, &selection_})
        timer->setSingleShot(true);
    connect(&selection_, &QTimer::timeout, this, &ReceiveTools::checksum);
    connect(&save_, &QTimer::timeout, this, &ReceiveTools::commitRules);
    connect(side_->btn_clear, &QPushButton::clicked, this, [this] { clearMarks(doc_); });
    connect(&change_, &QTimer::timeout, this, [this] {
        if (doc_ && doc_ == output_->document() && dirty_ >= 0) {
            scan(std::exchange(dirty_, -1));
            updateSearch(false);
        }
    });
    connect(group_, &QComboBox::currentIndexChanged, this, [this](int i) {
        active_ = i - 1;
        saveGroups();
        activate();
    });
    connect(filter_, &QPushButton::toggled, this, [this](bool on) {
        settings_.setValue("filter_highlight", on);
        activate();
    });
    makeSearch();
    window_->installEventFilter(this);
    output_ = nullptr;
    setOutput(output);
    auto *saveConfig = new QShortcut(QKeySequence("Ctrl+Shift+S"), window_);
    auto *openConfig = new QShortcut(QKeySequence("Ctrl+Shift+O"), window_);
    connect(saveConfig, &QShortcut::activated, this, &ReceiveTools::exportSettings);
    connect(openConfig, &QShortcut::activated, this, &ReceiveTools::importSettings);
    auto *find = new QShortcut(QKeySequence::Find, window_);
    connect(find, &QShortcut::activated, this, &ReceiveTools::openSearch);
    for (int delta : {-1, 0, 1}) {
        auto key = delta ? (delta < 0 ? "Shift+F2" : "F2") : "Ctrl+F2";
        auto *shortcut = new QShortcut(QKeySequence(key), window_);
        connect(shortcut, &QShortcut::activated, this, [this, delta] { bookmark(delta); });
    }
    reload();
}

void ReceiveTools::setOutput(QTextEdit *view)
{
    if (view == output_)
        return;
    if (output_) {
        output_->removeEventFilter(this);
        output_->viewport()->removeEventFilter(this);
        disconnect(output_, nullptr, this, nullptr);
        disconnect(output_->verticalScrollBar(), nullptr, this, nullptr);
        const bool searching = !bar_->isHidden();
        bottom_->setParent(view);
        bar_->setParent(view);
        bar_->setVisible(searching);
    }
    output_ = view;
    auto *scroll = view->verticalScrollBar();
    connect(scroll, &QScrollBar::valueChanged, this, &ReceiveTools::moveControls);
    /* 追加与裁剪先改变范围，随后才恢复滚动位置，避免中途闪现回底按钮。 */
    connect(scroll, &QScrollBar::rangeChanged, this, &ReceiveTools::moveControls, Qt::QueuedConnection);
    view->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(view, &QTextEdit::customContextMenuRequested, this, &ReceiveTools::contextMenu);
    connect(view, &QTextEdit::selectionChanged, this, [this] { selection_.start(120); });
    viewport_ = view->viewport();
    viewport_->installEventFilter(this);
    view->installEventFilter(this);
}

void ReceiveTools::sync()
{
    if (!check_) {
        if (auto *host = qobject_cast<QMainWindow *>(window_)) {
            auto *status = host->statusBar();
            status->addWidget(separator_ = new QLabel("│"));
            status->addWidget(check_ = new QLabel);
            check_->setObjectName("SelectionChecksum");
            check_->hide();
            separator_->hide();
        }
    }
    const bool terminal = sessions_.current().display.value("terminal_on").toBool();
    const bool changed = terminal_ != terminal;
    terminal_ = terminal;
    if (changed) {
        filter_->setEnabled(!terminal);
        group_->setEnabled(!terminal);
    }
    if (doc_ == output_->document()) {
        if (changed)
            activate();
        return;
    }
    change_.stop();
    dirty_ = mark_ = -1;
    clicked_ = {};
    doc_ = output_->document();
    if (!marks_.contains(doc_)) {
        marks_.insert(doc_, {});
        connect(doc_, &QObject::destroyed, this, [this, doc = doc_.data()] { marks_.remove(doc); });
    }
    if (changed)
        activate();
    else
        scan(0);
    updateSearch(true);
    moveControls();
    checksum();
}

void ReceiveTools::reload()
{
    save_.stop();
    const QSignalBlocker guard(filter_);
    const auto flag = settings_.value("filter_highlight", false).toString().trimmed().toLower();
    filter_->setChecked(flag == "true" || flag == "1" || flag == "on" || flag == "yes");
    refresh();
}

void ReceiveTools::flushPending()
{
    if (save_.isActive())
        commitRules();
}

void ReceiveTools::refresh()
{
    flushPending();
    groups_ = {};
    active_ = -1;
    const QString name = settings_.value("keyword_active").toString();
    const auto saved = QJsonDocument::fromJson(settings_.value("keyword_groups").toString().toUtf8()).array();
    for (const auto &item : saved) {
        if (!item.toObject().value("rules").isArray())
            continue;
        if (active_ < 0 && !name.isEmpty() && item.toObject().value("name").toString() == name)
            active_ = int(groups_.size());
        groups_.append(item);
    }
    if (groups_.isEmpty()) {
        const auto legacy = QJsonDocument::fromJson(settings_.value("keyword_rules").toString().toUtf8()).array();
        groups_.append(QJsonObject{{"name", trKey("kw_default_group")}, {"rules", legacy}});
        if (name == trKey("kw_default_group"))
            active_ = 0;
        saveGroups();
    }
    fillGroups();
    activate();
    term_->setPlaceholderText(trKey("search_ph"));
    for (int i = 0; i < mode_->count(); ++i)
        mode_->setItemText(i, trKey("search_mode_" + mode_->itemData(i).toString()));
    bar_->setStyleSheet(QString(
        "QWidget {background:%1;border:1px solid %2;border-radius:8px;color:%3;}"
        "QLineEdit {background:%4;border-radius:6px;padding:3px 6px;}"
        "QLabel {background:transparent;border:none;color:%5;padding:0 2px;}"
        "QPushButton {background:%6;border:none;border-radius:6px;}"
        "QPushButton:hover {background:%7;} QPushButton:checked {background:%8;color:white;}")
        .arg(uiColor("card_bg"), uiColor("separator"), uiColor("text"), uiColor("input_bg"),
             uiColor("text_sec"), uiColor("ghost_bg"), uiColor("ghost_hover"), uiColor("accent")));
    for (auto *w : bar_->findChildren<QWidget *>())
        if (w->property("ui_tip").isValid())
            w->setToolTip(trKey(w->property("ui_tip").toString()));
    bottom_->setText(trKey("to_bottom"));
    if (editor_) {
        editor_->setWindowTitle(trKey("kw_title"));
        editor_->setStyleSheet(listDialogStyle());
        fillList();
    }
    moveControls();
}

/**
 * saveGroups() - 按原版 JSON 格式持久化规则及生效组名
 */
void ReceiveTools::saveGroups()
{
    settings_.setValue("keyword_groups", QString::fromUtf8(QJsonDocument(groups_).toJson(QJsonDocument::Compact)));
    settings_.setValue("keyword_active", active_ < 0 ? QString() : groups_.at(active_).toObject()["name"].toString());
    settings_.remove("keyword_rules");
    settings_.sync();
}

/**
 * fillGroups() - 重建标题栏下拉，不触发分组激活信号
 */
void ReceiveTools::fillGroups()
{
    QSignalBlocker guard(group_);
    group_->clear();
    group_->addItem(trKey("kw_group_off"), -1);
    for (int i = 0; i < groups_.size(); ++i)
        group_->addItem(groups_.at(i).toObject()["name"].toString(), i);
    group_->setCurrentIndex(active_ + 1);
}

/**
 * activate() - 预编译当前生效组，不修改编辑目标
 */
void ReceiveTools::activate()
{
    rules_.clear();
    if (active_ >= 0 && !sessions_.current().display.value("terminal_on").toBool()) {
        const auto items = groups_.at(active_).toObject()["rules"].toArray();
        for (const auto &value : items) {
            const auto rule = value.toObject();
            const auto text = rule["pattern"].toString();
            if (!rule["enabled"].toBool(true) || text.isEmpty())
                continue;
            const auto mode = rule["match"].toString("plain");
            const QColor color(rule["color"].toString("#FFD60A"));
            QTextCharFormat style;
            if (rule["mode"].toString("bg") == "bg") {
                style.setBackground(color);
                style.setForeground(QColor(qGray(color.rgb()) > 140 ? "#1C1C1E" : "#FFFFFF"));
            } else {
                style.setForeground(color);
            }
            rules_.append({matchPattern(text, mode, mode == "plain"), rule["scope"].toString("both"),
                           style, mode == "hex"});
        }
    }
    if (doc_) {
        scan(0);
        paint();
    }
}

void ReceiveTools::clearMarks(QTextDocument *doc)
{
    if (!doc)
        return;
    if (auto it = marks_.find(doc); it != marks_.end())
        it->clear();
    if (doc != doc_)
        return;
    clicked_ = {};
    mark_ = -1;
    colors_.clear();
    updateSearch(true);
    checksum();
}

void ReceiveTools::appended(QTextDocument *doc, int from)
{
    if (doc != doc_ || !doc)
        return;
    if (rules_.isEmpty() && bar_->isHidden() && marks_.value(doc).isEmpty() && clicked_.isNull())
        return;
    /* 滚动缓冲区截去旧行时，前次未刷新的起点也要相应前移。 */
    const int previous = doc->property("keywordLength").toInt();
    const int cut = qMax(0, previous - from);
    doc->setProperty("keywordLength", doc->characterCount() - 1);
    if (cut && !bar_->isHidden()) {
        starts_ = {0};
        current_ = 0;
    }
    dirty_ = dirty_ < 0 ? from : qMin(qMax(0, dirty_ - cut), from);
    if (!change_.isActive())
        change_.start(100);
}

/**
 * scan() - 从受影响行开始重算颜色和折叠，过滤不受叠加选区总数限制
 * @from: 最早变化的 UTF-16 位置
 */
void ReceiveTools::scan(int from)
{
    if (from <= 0)
        colors_.clear();
    const bool filter = filter_->isChecked() && !rules_.isEmpty();
    if (rules_.isEmpty() && !doc_->property("keywordFiltered").toBool())
        return;
    auto block = doc_->findBlock(qBound(0, from, doc_->characterCount() - 1));
    const int start = block.position();
    colors_.removeIf([start](const auto &s) {
        return !s.cursor.hasSelection() || s.cursor.selectionEnd() > start;
    });
    bool dirty = false;
    for (; block.isValid(); block = block.next()) {
        bool hit = false;
        for (auto it = block.begin(); !it.atEnd() && !rules_.isEmpty();) {
            auto frag = it.fragment();
            ++it;
            if (!frag.isValid())
                continue;
            const auto role = frag.charFormat().property(QTextFormat::UserProperty).toString();
            if (role == "ts")
                continue;
            QString body = frag.text();
            while (!it.atEnd() && it.fragment().charFormat().property(QTextFormat::UserProperty).toString() == role) {
                body += it.fragment().text();
                ++it;
            }
            for (const auto &rule : std::as_const(rules_)) {
                if ((rule.scope == "tx" && role != "tx") || (rule.scope == "rx" && role == "tx"))
                    continue;
                QString text = body;
                if (rule.hex && side_->cb_view_mode->currentData() == "dump")
                    visibleHex(text);
                auto matches = rule.pattern.globalMatch(text);
                while (matches.hasNext()) {
                    const auto match = matches.next();
                    if (!match.capturedLength())
                        continue;
                    hit = true;
                    if (colors_.size() >= pageSize)
                        break;
                    colors_.append({range(doc_, frag.position() + match.capturedStart(),
                                          frag.position() + match.capturedEnd()), rule.style});
                }
            }
        }
        if (block.isVisible() != (!filter || hit)) {
            block.setVisible(!filter || hit);
            block.setLineCount(block.isVisible() ? 1 : 0);
            dirty = true;
        }
    }
    doc_->setProperty("keywordFiltered", filter);
    if (dirty) {
        doc_->markContentsDirty(start, doc_->characterCount() - start);
        output_->viewport()->update();
    }
}

/**
 * paint() - 合并规则、当前行、书签和搜索，按原版顺序叠加
 */
void ReceiveTools::paint()
{
    if (!doc_ || output_->document() != doc_)
        return;
    QList<QTextEdit::ExtraSelection> all = colors_;
    auto row = [&](const QTextCursor &cursor, QColor color) {
        QTextCharFormat style;
        style.setBackground(color);
        style.setProperty(QTextFormat::FullWidthSelection, true);
        all.append({cursor, style});
    };
    const bool dark = QColor(uiColor("card_bg")).lightness() < 128;
    if (!clicked_.isNull())
        row(clicked_, dark ? QColor(255, 255, 255, 46) : QColor(0, 0, 0, 38));
    for (const auto &cursor : std::as_const(marks_[doc_]))
        row(cursor, QColor(255, 149, 0, dark ? 90 : 70));
    for (int i = 0; i < matches_.size(); ++i) {
        QTextCharFormat style;
        style.setBackground(QColor(i == current_ ? "#FFA940" : "#FFE58F"));
        style.setForeground(QColor("#1C1C1E"));
        all.append({matches_.at(i), style});
    }
    output_->setExtraSelections(all);
}

/**
 * editor() - 创建并复用非模态分组编辑器
 */
void ReceiveTools::editor()
{
    if (!editor_) {
        editor_ = new QDialog(window_, Qt::Window | Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint);
        editor_->setMinimumSize(720, 380);
        editor_->resize(860, 460);
        editor_->installEventFilter(this);
        auto *root = new QHBoxLayout(editor_);
        root->setContentsMargins(16, 16, 16, 16);
        root->setSpacing(12);
        auto *left = new QWidget;
        left->setFixedWidth(180);
        root->addWidget(left);
        auto *groups = new QVBoxLayout(left);
        groups->setContentsMargins(9, 9, 9, 9);
        groups->setSpacing(6);
        auto *buttons = new QHBoxLayout;
        auto *create = command("kw_new_group", "MsGhostBtn");
        remove_ = command("kw_del_group", "MsGhostBtn");
        for (auto *button : {create, remove_}) {
            button->setMinimumHeight(30);
            buttons->addWidget(button, 1);
        }
        groups->addLayout(buttons);
        list_ = new QListWidget;
        list_->setObjectName("KwGroupList");
        groups->addWidget(list_, 1);
        auto *tip = textLabel("kw_group_tip", "MsHint");
        tip->setWordWrap(true);
        groups->addWidget(tip);
        auto *right = new QVBoxLayout;
        root->addLayout(right, 1);
        right->setSpacing(10);
        auto *scroll = new QScrollArea;
        scroll->setObjectName("MsScroll");
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        auto *host = new QWidget;
        host->setObjectName("MsListHost");
        rows_ = new QVBoxLayout(host);
        rows_->setContentsMargins(0, 0, 0, 0);
        rows_->setSpacing(6);
        rows_->addStretch();
        scroll->setWidget(host);
        right->addWidget(scroll, 1);
        auto *add = command("kw_add", "MsGhostBtn");
        add->setMinimumHeight(32);
        right->addWidget(add);
        auto *hint = textLabel("kw_hint", "MsHint");
        hint->setWordWrap(true);
        right->addWidget(hint);
        edit_ = qMax(active_, 0);
        connect(add, &QPushButton::clicked, this, [this] {
            addRule({{"enabled", false}});
            commitRules();
        });
        connect(create, &QPushButton::clicked, this, [this] {
            if (save_.isActive())
                commitRules();
            const auto base = trKey("kw_new_group_default");
            auto name = base;
            for (int n = 2; !list_->findItems(name, Qt::MatchExactly).isEmpty(); ++n)
                name = base + QString::number(n);
            edit_ = int(groups_.size());
            groups_.append(QJsonObject{{"name", name}, {"rules", QJsonArray()}});
            saveGroups();
            fillGroups();
            fillList();
            list_->editItem(list_->currentItem());
        });
        connect(remove_, &QPushButton::clicked, this, [this] {
            if (groups_.size() <= 1)
                return;
            save_.stop();
            groups_.removeAt(edit_);
            if (active_ == edit_)
                active_ = -1;
            else if (active_ > edit_)
                --active_;
            saveGroups();
            fillGroups();
            fillList();
            activate();
        });
        connect(list_, &QListWidget::currentRowChanged, this, [this](int i) {
            if (i < 0)
                return;
            if (save_.isActive())
                commitRules();
            edit_ = i;
            fillRules();
        });
        connect(list_, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
            const int i = list_->row(item);
            if (i < 0)
                return;
            auto group = groups_.at(i).toObject();
            const auto text = item->text().trimmed();
            QSignalBlocker guard(list_);
            if (text.isEmpty() || list_->findItems(text, Qt::MatchExactly).size() > 1) {
                item->setText(group["name"].toString());
                return;
            }
            item->setText(text);
            group["name"] = text;
            groups_[i] = group;
            saveGroups();
            fillGroups();
        });
    }
    refresh();
    editor_->show();
    editor_->raise();
    editor_->activateWindow();
}

/**
 * fillList() - 重建可重命名的分组列表
 */
void ReceiveTools::fillList()
{
    QSignalBlocker guard(list_);
    list_->clear();
    for (const auto &group : std::as_const(groups_)) {
        auto *item = new QListWidgetItem(group.toObject()["name"].toString(), list_);
        item->setFlags(item->flags() | Qt::ItemIsEditable);
    }
    edit_ = qBound(0, edit_, list_->count() - 1);
    list_->setCurrentRow(edit_);
    remove_->setEnabled(list_->count() > 1);
    fillRules();
}

/**
 * fillRules() - 只加载当前编辑组的行
 */
void ReceiveTools::fillRules()
{
    while (rows_->count() > 1) {
        auto *item = rows_->takeAt(0);
        item->widget()->hide();
        item->widget()->deleteLater();
        delete item;
    }
    const auto items = groups_.at(edit_).toObject()["rules"].toArray();
    for (const auto &rule : items)
        addRule(rule.toObject());
    if (items.isEmpty())
        addRule({{"enabled", false}});
}

/**
 * addRule() - 新建启用框、方向、匹配模式、着色和删除按钮
 * @rule: 原版关键字规则，省略字段使用默认值
 */
void ReceiveTools::addRule(const QJsonObject &rule)
{
    auto *row = new QFrame;
    row->setObjectName("MsRow");
    auto *layout = new QHBoxLayout(row);
    layout->setSpacing(6);
    layout->setContentsMargins(8, 4, 8, 4);
    auto changed = [this] { save_.start(300); };
    auto *enabled = new QCheckBox;
    enabled->setChecked(rule["enabled"].toBool(true));
    connect(enabled, &QCheckBox::toggled, this, changed);
    layout->addWidget(enabled);
    auto *edit = new QLineEdit(rule["pattern"].toString());
    edit->setPlaceholderText(trKey("kw_placeholder"));
    connect(edit, &QLineEdit::textChanged, this, changed);
    layout->addWidget(edit, 1);
    auto addChoice = [&](const QString &key, const QStringList &choices, int width) {
        auto *box = new QComboBox;
        box->setObjectName(key);
        box->setFixedWidth(width);
        for (const auto &id : choices)
            box->addItem(trKey("kw_" + key + "_" + id), id);
        selectValue(box, rule[key].toString());
        layout->addWidget(box);
        connect(box, &QComboBox::currentIndexChanged, this, changed);
    };
    addChoice("scope", {"both", "rx", "tx"}, 74);
    addChoice("match", {"plain", "regex", "hex"}, 74);
    addChoice("mode", {"bg", "fg"}, 78);
    auto *color = new QPushButton;
    color->setObjectName("KwColorBtn");
    color->setFixedSize(40, 24);
    static const QStringList palette{"#FFD60A", "#FF453A", "#32D74B", "#0A84FF", "#BF5AF2", "#FF9F0A"};
    paintButton(color, QColor(rule["color"].toString(palette[(rows_->count() - 1) % palette.size()])));
    layout->addWidget(color);
    connect(color, &QPushButton::clicked, this, [this, color] {
        QPointer<QPushButton> guard(color);
        const auto selected = QColorDialog::getColor(QColor(color->property("color").toString()), editor_,
                                                     trKey("kw_color"));
        if (guard && selected.isValid()) {
            paintButton(color, selected);
            commitRules();
        }
    });
    auto *erase = new QPushButton("✕");
    erase->setObjectName("MsDelBtn");
    erase->setFixedWidth(28);
    layout->addWidget(erase);
    connect(erase, &QPushButton::clicked, this, [this, row] {
        rows_->removeWidget(row);
        row->hide();
        row->deleteLater();
        commitRules();
    });
    rows_->insertWidget(rows_->count() - 1, row);
}

/**
 * commitRules() - 合并短时编辑并立即刷新生效组
 */
void ReceiveTools::commitRules()
{
    save_.stop();
    QJsonArray items;
    for (int i = 0; i < rows_->count() - 1; ++i) {
        auto *w = rows_->itemAt(i)->widget();
        QJsonObject item{{"enabled", w->findChild<QCheckBox *>()->isChecked()},
                         {"pattern", w->findChild<QLineEdit *>()->text()},
                         {"color", w->findChild<QPushButton *>("KwColorBtn")->property("color").toString()}};
        for (const auto *key : {"scope", "match", "mode"})
            item[key] = w->findChild<QComboBox *>(key)->currentData().toString();
        items.append(item);
    }
    auto group = groups_.at(edit_).toObject();
    group["rules"] = items;
    groups_[edit_] = group;
    saveGroups();
    if (active_ == edit_)
        activate();
}

/**
 * makeSearch() - 创建默认隐藏的查找浮层
 */
void ReceiveTools::makeSearch()
{
    bar_ = new QWidget(output_);
    bar_->setObjectName("SearchBar");
    bar_->hide();
    auto *row = new QHBoxLayout(bar_);
    row->setContentsMargins(8, 6, 8, 6);
    row->setSpacing(6);
    term_ = new QLineEdit;
    term_->setObjectName("SearchText");
    term_->setFixedWidth(180);
    row->addWidget(term_);
    mode_ = new QComboBox;
    mode_->setObjectName("SearchMode");
    mode_->setProperty("ui_tip", "search_mode");
    for (const QString &id : {"plain", "regex", "hex"})
        mode_->addItem(QString(), id);
    mode_->setFixedWidth(54);
    row->addWidget(mode_);
    auto button = [&](const QString &text, const QString &key) {
        auto *b = new QPushButton(text);
        b->setObjectName(key);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedSize(26, 26);
        if (!key.isEmpty())
            b->setProperty("ui_tip", key);
        row->addWidget(b);
        return b;
    };
    sensitive_ = button("Aa", "search_case");
    sensitive_->setCheckable(true);
    sensitive_->setFixedWidth(30);
    count_ = new QLabel;
    count_->setObjectName("SearchCount");
    row->addWidget(count_);
    auto *previous = button("▲", "search_prev");
    auto *next = button("▼", "search_next");
    auto *close = button("✕", {});
    for (auto *w : bar_->findChildren<QWidget *>())
        w->installEventFilter(this);
    auto execute = [this] {
        debounce_.stop();
        updateSearch(true);
    };
    connect(&debounce_, &QTimer::timeout, this, execute);
    connect(term_, &QLineEdit::textChanged, this, [this] { debounce_.start(150); });
    connect(mode_, &QComboBox::currentIndexChanged, this, execute);
    connect(sensitive_, &QPushButton::toggled, this, execute);
    connect(previous, &QPushButton::clicked, this, [this] { navigate(-1); });
    connect(next, &QPushButton::clicked, this, [this] { navigate(1); });
    connect(close, &QPushButton::clicked, this, &ReceiveTools::closeSearch);
    connect(term_, &QLineEdit::returnPressed, this, [this] { navigate(1); });
}

/**
 * openSearch() - 使用单行选区预填查找栏
 */
void ReceiveTools::openSearch()
{
    if (!doc_ || !output_->isVisibleTo(window_))
        return;
    const auto selection = output_->textCursor();
    if (selection.hasSelection() && selection.selectionEnd() - selection.selectionStart() <= term_->maxLength()
        && !selection.selectedText().contains(QChar::ParagraphSeparator))
        term_->setText(selection.selectedText());
    debounce_.stop();
    bar_->show();
    term_->setFocus();
    term_->selectAll();
    updateSearch(true);
}

/**
 * closeSearch() - 移除查找叠层，保留上一次输入
 */
void ReceiveTools::closeSearch()
{
    debounce_.stop();
    bar_->hide();
    matches_.clear();
    output_->setFocus();
    paint();
}

/**
 * updateSearch() - 在关键词、模式改变或文档截断后重置分页
 * @reset: 是否清空上一查询的扫描起点
 */
void ReceiveTools::updateSearch(bool reset)
{
    if (!doc_)
        return;
    if (bar_->isHidden()) {
        matches_.clear();
        paint();
        return;
    }
    if (reset || doc_->characterCount() < characters_) {
        starts_ = {0};
        current_ = 0;
        query_ = matchPattern(term_->text(), mode_->currentData().toString(), sensitive_->isChecked());
    }
    page(0);
    if (matches_.isEmpty() && starts_.size() > 1) {
        starts_ = {0};
        page(0);
    }
    goToMatch(reset);
}

/**
 * page() - 从当前起点收集一页，反向回绕时单次扫描至末页
 * @direction: 负数取末页，其他值加载当前页
 */
void ReceiveTools::page(int direction)
{
    more_ = false;
    matches_.clear();
    revision_ = doc_->revision();
    characters_ = doc_->characterCount();
    if (term_->text().isEmpty())
        return;
    QString text = doc_->toPlainText();
    if (mode_->currentData() == "hex" && side_->cb_view_mode->currentData() == "dump")
        visibleHex(text);
    auto it = query_.globalMatch(text, starts_.last());
    while (it.hasNext()) {
        const auto match = it.next();
        if (!match.capturedLength())
            continue;
        if (matches_.size() == pageSize) {
            if (direction >= 0) {
                more_ = true;
                break;
            }
            starts_.append(matches_.last().selectionEnd());
            matches_.clear();
        }
        matches_.append(range(doc_, match.capturedStart(), match.capturedEnd()));
    }
}

/**
 * navigate() - 跳转并按需跨页或回绕
 * @step: 正数向后，负数向前
 */
void ReceiveTools::navigate(int step)
{
    if (debounce_.isActive()) {
        debounce_.stop();
        updateSearch(true);
        return;
    }
    if (revision_ != doc_->revision())
        updateSearch(false);
    if (matches_.isEmpty())
        return;
    current_ += step;
    if (current_ >= matches_.size()) {
        if (more_)
            starts_.append(matches_.last().selectionEnd());
        else
            starts_ = {0};
        page(0);
        current_ = 0;
    } else if (current_ < 0) {
        if (starts_.size() > 1) {
            starts_.removeLast();
            page(0);
        } else {
            page(-1);
        }
        current_ = int(matches_.size()) - 1;
    }
    goToMatch();
}

/**
 * goToMatch() - 更新当前页计数、叠层颜色和光标位置
 * @focus: 用户主动查找时定位光标，后台追加只更新叠层
 */
void ReceiveTools::goToMatch(bool focus)
{
    if (matches_.isEmpty()) {
        count_->setText(term_->text().isEmpty() ? QString() : trKey("search_no_match"));
    } else {
        current_ = qBound(0, current_, int(matches_.size()) - 1);
        const int base = int(starts_.size() - 1) * pageSize;
        count_->setText(QString("%1/%2%3").arg(base + current_ + 1).arg(base + matches_.size())
                            .arg(more_ ? "+" : ""));
        if (focus) {
            output_->setTextCursor(matches_.at(current_));
            output_->ensureCursorVisible();
        }
    }
    paint();
    moveControls();
}

/**
 * moveControls() - 随滚动范围和视口大小调整浮动按钮与查找栏
 */
void ReceiveTools::moveControls()
{
    if (!output_ || !viewport_ || !bar_)
        return;
    const auto size = viewport_->size();
    auto *scroll = output_->verticalScrollBar();
    const bool show = scroll->value() < scroll->maximum() - 4;
    if (bottom_->isHidden() == show)
        bottom_->setVisible(show);
    if (show) {
        bottom_->adjustSize();
        bottom_->move(qMax(0, size.width() - bottom_->width() - 12),
                      qMax(0, size.height() - bottom_->height() - 12));
        bottom_->raise();
    }
    if (!bar_->isHidden()) {
        bar_->adjustSize();
        bar_->move(qMax(0, size.width() - bar_->width() - 12), 12);
        bar_->raise();
    }
}

/**
 * bookmark() - 在当前会话上切换标记或导航到标记位置
 * @delta: 零切换，负数回退，正数前进
 */
void ReceiveTools::bookmark(int delta)
{
    if (!doc_ || !output_->isVisibleTo(window_))
        return;
    auto &list = marks_[doc_];
    const auto block = output_->textCursor().block();
    if (!delta) {
        const auto removed = list.removeIf([&block](const QTextCursor &c) { return c.block() == block; });
        if (!removed) {
            QTextCursor cursor(block);
            cursor.setKeepPositionOnInsert(true);
            list.append(cursor);
            std::sort(list.begin(), list.end(), [](const QTextCursor &a, const QTextCursor &b) {
                return a.position() < b.position();
            });
        }
        mark_ = -1;
    } else if (list.isEmpty()) {
        emit notice(trKey("bm_empty"));
        return;
    } else {
        const int n = int(list.size());
        if (mark_ < 0) {
            mark_ = 0;
            while (mark_ < n && list.at(mark_).blockNumber() < block.blockNumber())
                ++mark_;
            if (delta < 0 && (mark_ == n || list.at(mark_).block() != block))
                mark_ = (mark_ + n - 1) % n;
            mark_ %= n;
        } else {
            mark_ = (mark_ + delta + n) % n;
        }
        clicked_ = list.at(mark_);
        output_->setTextCursor(clicked_);
        output_->ensureCursorVisible();
    }
    paint();
}

/**
 * eventFilter() - 处理查找退出、单击行、浮层位置和分组窗口关闭
 * @object: 被监视的控件
 * @event: 当前事件，仅在回调期间有效
 *
 * Return: 拦截的按键返回 true，其他事件交还原控件处理。
 */
bool ReceiveTools::eventFilter(QObject *object, QEvent *event)
{
    if (object == window_) {
        if (event->type() == QEvent::Close && save_.isActive())
            commitRules();
        return false;
    }
    if (object == editor_) {
        if (event->type() == QEvent::Hide && save_.isActive())
            commitRules();
        return false;
    }
    if (object == viewport_ && output_) {
        if (event->type() == QEvent::Resize)
            moveControls();
        if (event->type() == QEvent::MouseButtonPress) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton) {
                clicked_ = QTextCursor(output_->cursorForPosition(mouse->position().toPoint()).block());
                clicked_.setKeepPositionOnInsert(true);
                paint();
            }
        }
    }
    if (event->type() == QEvent::KeyPress && bar_ && !bar_->isHidden()) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Escape) {
            closeSearch();
            return true;
        }
        if (object == term_ && key->key() == Qt::Key_Return && key->modifiers() == Qt::ShiftModifier) {
            navigate(-1);
            return true;
        }
    }
    return false;
}

/**
 * contextMenu() - 按原版顺序构造接收区右键菜单
 * @pos: 视口内的请求位置
 */
void ReceiveTools::contextMenu(const QPoint &pos)
{
    QMenu menu(output_);
    menu.setStyleSheet(QString(
        "QMenu {background:%1;color:%2;border:1px solid %3;border-radius:8px;padding:4px;}"
        "QMenu::item {padding:5px 18px;border-radius:5px;}"
        "QMenu::item:selected {background:%4;color:#fff;} QMenu::item:disabled {color:%5;}"
        "QMenu::separator {height:1px;background:%3;margin:4px 8px;}")
        .arg(uiColor("card_bg"), uiColor("text"), uiColor("separator"), uiColor("accent"), uiColor("text_sec")));
    const bool selected = output_->textCursor().hasSelection();
    const bool text = !output_->document()->isEmpty();
    menu.addAction(trKey("search"), this, &ReceiveTools::openSearch);
    menu.addSeparator();
    menu.addAction(trKey("ctx_copy"), output_, &QTextEdit::copy)->setEnabled(selected);
    menu.addAction(trKey("ctx_select_all"), output_, &QTextEdit::selectAll)->setEnabled(text);
    menu.addSeparator();
    menu.addAction(trKey("clear"), side_->btn_clear, &QPushButton::click)->setEnabled(text);
    menu.addAction(trKey("save"), side_->btn_save, &QPushButton::click)->setEnabled(text);
    menu.addSeparator();
    menu.addAction(trKey("ctx_to_text"), this, [this] { convert(false); })->setEnabled(selected);
    menu.addAction(trKey("ctx_to_hex"), this, [this] { convert(true); })->setEnabled(selected);
    menu.addSeparator();
    menu.addAction(trKey("cfg_export"), this, &ReceiveTools::exportSettings);
    menu.addAction(trKey("cfg_import"), this, &ReceiveTools::importSettings);
    menu.exec(output_->viewport()->mapToGlobal(pos));
}

namespace {
/**
 * extractBytes() - 从保存了视图属性的正文中提取完整选中的 HEX 字节
 * @cursor: 接收区选区
 * @limit: 允许的最大字节数，超限后只多返回一字节
 * @body: 可选的归一化原文副本，不含时间戳和方向标记
 *
 * Return: 纯 HEX 选区的字节，非 HEX、混合格式或没有完整字节时为空。
 */
QByteArray extractBytes(const QTextCursor &cursor, int limit, QString *body = nullptr)
{
    const int start = cursor.selectionStart();
    const int end = cursor.selectionEnd();
    QByteArray data;
    bool plain = false;
    bool hasHex = false;
    static const QRegularExpression token("(?<![a-fA-F0-9])[a-fA-F0-9]{2}(?![a-fA-F0-9])");
    for (auto block = cursor.document()->findBlock(start); block.isValid() && block.position() < end;
         block = block.next()) {
        auto cols = dumpColumn(block.text());
        if (cols.second > 0) {
            /* 普通文本恰似转储时仍须保留用户输入的完整内容。 */
            bool dump = false;
            for (auto it = block.begin(); !it.atEnd() && !dump; ++it)
                dump = it.fragment().charFormat().property(QTextFormat::UserProperty + 1).toBool();
            if (!dump)
                cols = {};
        }
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto frag = it.fragment();
            if (!frag.isValid())
                continue;
            int lo = qMax(start - frag.position(), 0);
            int hi = qMin(end - frag.position(), frag.length());
            if (hi <= lo)
                continue;
            const auto fmt = frag.charFormat();
            if (fmt.property(QTextFormat::UserProperty) == "ts")
                continue;
            const bool hex = fmt.property(QTextFormat::UserProperty + 1).toBool();
            if (cols.second > 0) {
                const int offset = frag.position() - block.position();
                lo = qMax(lo, cols.first - offset);
                hi = qMin(hi, cols.second - offset);
                if (hi <= lo)
                    continue;
            }
            if (body)
                *body += frag.text().mid(lo, hi - lo);
            if (!hex) {
                if (!body)
                    return {};
                plain = true;
                continue;
            }
            hasHex = true;
            const auto text = frag.text();
            auto tokens = token.globalMatch(text, lo);
            while (tokens.hasNext()) {
                const auto match = tokens.next();
                if (match.capturedEnd() > hi)
                    break;
                data.append(char(match.capturedView().toUInt(nullptr, 16)));
                if (data.size() > limit)
                    return data;
            }
        }
        if (body && block.position() + block.length() <= end)
            *body += '\n';
    }
    if (body && hasHex && !plain)
        body->clear();
    return plain ? QByteArray() : data;
}

/**
 * convertedText() - 还原可显示的文本，将非法 UTF-8 字节显示为转义
 * @data: 已通过选区长度检查的字节
 * @codec: 发送编码，自动按 UTF-8 处理
 *
 * Return: 可写入剪贴板的结果，保留内嵌空字符。
 */
QString convertedText(const QByteArray &data, const QString &codec)
{
    const bool ascii = codec == "ascii";
    if (!ascii && codec != "utf-8" && codec != "auto" && !codec.isEmpty())
        return SessionStore::decodeText(data, codec);
    QString result;
    for (int i = 0; i < data.size();) {
        const auto lead = quint8(data.at(i));
        if (lead < 128) {
            result += QChar(lead);
            ++i;
            continue;
        }
        const int width = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : 2;
        if (!ascii && i + width <= data.size()) {
            const auto chars = QString::fromUtf8(data.constData() + i, width);
            if (chars.toUtf8() == QByteArrayView(data.constData() + i, width)) {
                result += chars;
                i += width;
                continue;
            }
        }
        result += QString("\\x%1").arg(lead, 2, 16, QLatin1Char('0'));
        ++i;
    }
    return result;
}
}

QString ReceiveTools::convertedSelection(bool toHex, QString &error) const
{
    const auto cursor = output_->textCursor();
    error = trKey("sel_chk_too_big").replace("{n}", QString::number(convertLimit / 1024));
    if (cursor.selectionEnd() - cursor.selectionStart() > convertLimit)
        return {};
    QString raw;
    auto bytes = extractBytes(cursor, convertLimit, &raw);
    const auto codec = side_->cb_encoding->currentData().toString().toLower();
    if (bytes.isEmpty() && !raw.isEmpty()) {
        if (toHex) {
            bytes = SessionStore::encodeText(raw, codec);
            if (convertedText(bytes, codec) != raw) {
                error = trKey("ctx_convert_fail").replace("{e}", codec);
                return {};
            }
        } else {
            raw.remove(QRegularExpression("[\\s,]"));
            if (!(raw.size() % 2) && !raw.contains(QRegularExpression("[^a-fA-F0-9]")))
                bytes = QByteArray::fromHex(raw.toLatin1());
        }
    }
    if (bytes.isEmpty()) {
        error = trKey("ctx_convert_empty");
        return {};
    }
    if (bytes.size() > convertLimit)
        return {};
    error.clear();
    return toHex ? QString::fromLatin1(bytes.toHex(' ').toUpper()) : convertedText(bytes, codec);
}

/**
 * convert() - 转换当前选区，复制并显示结果，保持历史文档不变
 * @toHex: true 输出带空格的大写 HEX，false 将字节解码
 */
void ReceiveTools::convert(bool toHex)
{
    QString error;
    const auto result = convertedSelection(toHex, error);
    if (!error.isEmpty())
        return emit notice(error);
    const auto title = trKey(toHex ? "ctx_to_hex" : "ctx_to_text");
    QApplication::clipboard()->setText(result);
    auto *dialog = new QDialog(window_);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(title);
    auto *layout = new QVBoxLayout(dialog);
    auto *view = new QTextEdit;
    view->setReadOnly(true);
    view->setFont(monoFont(10));
    view->setPlainText(result);
    layout->addWidget(view);
    auto *button = new QPushButton(uiLanguage() == "en" ? "OK" : uiLanguage() == "zh_tw" ? "確定" : "确定");
    button->setObjectName("PrimaryBtn");
    connect(button, &QPushButton::clicked, dialog, &QDialog::accept);
    layout->addWidget(button, 0, Qt::AlignRight);
    dialog->resize(500, 260);
    dialog->open();
    emit notice(trKey("ctx_convert_copied").replace("{kind}", title));
}

/**
 * checksum() - 仅对可完整还原的字节选区计算校验并提供悬停明细
 */
void ReceiveTools::checksum()
{
    if (!check_ || !doc_)
        return;
    const auto cursor = output_->textCursor();
    const auto data = cursor.hasSelection() ? extractBytes(cursor, selectionLimit) : QByteArray();
    separator_->setVisible(!data.isEmpty());
    check_->setVisible(!data.isEmpty());
    check_->setToolTip({});
    if (data.isEmpty()) {
        check_->clear();
        return;
    }
    if (data.size() > selectionLimit) {
        check_->setText(trKey("sel_chk_too_big").replace("{n}", QString::number(selectionLimit / 1024)));
        return;
    }
    const auto size = data.size() >= 1024 ? QString::number(data.size() / 1024., 'f', 1) + " KB"
                                           : QString::number(data.size()) + " B";
    QStringList values{QString()};
    QString rows;
    const auto count = side_->cb_checksum->count();
    for (int i = 1; i < count; ++i) {
        QByteArray bytes = data;
        if (!SessionStore::appendChecksum(bytes, i))
            return;
        values.append(QString::fromLatin1(bytes.sliced(data.size()).toHex(' ').toUpper()));
        rows += "<tr><td>" + side_->cb_checksum->itemText(i).toHtmlEscaped()
                + "</td><td><b>" + values.last() + "</b></td></tr>";
    }
    check_->setText(trKey("sel_chk") + " " + size + " · Modbus " + values.value(5)
                    + "  XOR " + values.value(3) + "  SUM " + values.value(1));
    const auto meta = trKey("sel_chk_popup_meta").replace("{n}", size).replace("{m}", QString::number(count - 1));
    check_->setToolTip("<b>" + trKey("sel_chk_popup_title").toHtmlEscaped() + "</b><br>"
                       + meta.toHtmlEscaped() + "<table cellpadding='3'>" + rows + "</table>");
}
