/*
 * trigger_tools.cpp - 触发告警、跨块解码、统计和规则编辑。
 *
 * GUI 线程只投递动作快照。DNS、HTTP 和子命令由独立工作进程处理。
 */
#include "ui/trigger_tools.h"
#include "automation/trigger_match.h"
#include "session/session_store.h"
#include "session/receive_format.h"
#include "ui/controls.h"
#include "ui/delete_dialog.h"
#include "ui/appearance.h"
#include "ui/terminal_mode.h"
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QFile>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QListWidget>
#include <QScopedValueRollback>
#include <QSettings>
#include <QStandardItemModel>

namespace {
const QStringList scopes{"rx","tx","both"};

/**
 * resource() - 从程序内置资源读取执行器代码
 * @name: 不含扩展名的内置文件名
 *
 * Return: UTF-8 解码后的源码，缺失时返回空串。
 */
QString resource(const QString &name)
{
    QFile f(":/" + name + ".py");
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}
}

TriggerTools::TriggerTools(QWidget *parent, QSettings &settings, SessionStore &sessions)
    : QObject(parent), parent_(parent), settings_(settings), sessions_(sessions)
{
    clock_.start();
    edit_.setSingleShot(true);
    edit_.setInterval(400);
    timer_.setInterval(1000);
    connect(&timer_, &QTimer::timeout, this, &TriggerTools::stats);
    connect(&edit_, &QTimer::timeout, this, &TriggerTools::save);
    connect(&sessions_, &SessionStore::traffic, this, &TriggerTools::feed);
    connect(&worker_, &QProcess::readyReadStandardOutput, this, [this] {
        while (worker_.canReadLine()) {
            const auto total = worker_.readLine().trimmed().toInt();
            dropped_ += qMax(0, total - reported_);
            reported_ = total;
            if (!pending_.isEmpty())
                pending_.dequeue();
        }
    });
    auto reset = [this] {
        while (!pending_.isEmpty())
            dropped_ += pending_.dequeue();
        reported_ = 0;
    };
    connect(&worker_, &QProcess::finished, this, reset);
    connect(&worker_, &QProcess::errorOccurred, this, reset);
    reload();
}

TriggerTools::~TriggerTools()
{
    if (!stopping_ && worker_.state() != QProcess::NotRunning) {
        worker_.closeWriteChannel();
        worker_.waitForFinished(2600);
    }
}

void TriggerTools::reload()
{
    edit_.stop();
    current_ = -1;
    rules_.clear();
    const auto raw = settings_.value("triggers").toString().toUtf8();
    bool migrate = false;
    for (const auto &value : QJsonDocument::fromJson(raw).array()) {
        if (!value.isObject() || rules_.size() >= 200)
            continue;
        auto row = value.toObject().toVariantMap();
        if (!row.contains("webhook_allow_insecure") && !row.value("webhook_url").toString().trimmed().isEmpty()) {
            row["webhook_allow_insecure"] = true;
            migrate = true;
        }
        rules_.append(Trigger::normalize(row));
    }
    if (migrate)
        save();
    else
        compile();
    if (dialog_)
        populate();
}

bool TriggerTools::active() const
{
    return active_;
}

void TriggerTools::resetSessionStreams(const QString &id)
{
    const auto prefix = id + '/';
    streams_.removeIf([&prefix](auto it) { return it.key().startsWith(prefix); });
}

qint64 TriggerTools::hits(int row, const QString &id) const
{
    qint64 count = 0;
    for (auto it = counts_.cbegin(); it != counts_.cend(); ++it)
        if (id.isEmpty() || it.key() == id)
            count += it.value().value(row).n;
    return count;
}

/**
 * compile() - 缓存启用规则的匹配数据，清除旧流的半字符和冷却状态
 */
void TriggerTools::compile()
{
    active_ = text_ = false;
    keep_ = 0;
    streams_.clear();
    counts_.clear();
    last_.clear();
    patterns_.clear();
    needles_.clear();
    errors_.clear();
    for (int i = 0; i < rules_.size(); ++i) {
        const auto &r = rules_.at(i);
        auto pat = r.value("pattern").toString();
        if (pat.isEmpty())
            continue;
        const bool hex = r.value("hex").toBool();
        const auto mode = r.value("mode").toInt();
        int size = int(pat.size());
        if (hex) {
            static const QRegularExpression delimiters("(?i)0x|[\\s,]+",
                                                       QRegularExpression::UseUnicodePropertiesOption);
            pat.remove(delimiters);
            if (pat.isEmpty() || pat.size() % 2 || pat.contains(QRegularExpression("[^0-9a-fA-F]")))
                errors_[i] = "trg_bad_hex";
            else
                needles_[i] = QByteArray::fromHex(pat.toLatin1());
            size = int(needles_.value(i).size());
        } else if (mode == 3) {
            patterns_[i] = Trigger::regex(pat);
            if (!patterns_[i].isValid())
                errors_[i] = "trg_bad_regex";
            size = 257;
        }
        if (r.value("on").toBool()) {
            active_ = true;
            text_ |= !hex;
            keep_ = qMax(keep_, size - 1);
        }
    }
    emit stateChanged();
}

/**
 * feed() - 按会话方向和来源增量匹配，UDP 不跨数据报拼接
 * @index: 本次同步信号的会话下标
 * @tx: 真为发送方向
 * @data: 会话刚登记的数据块
 */
void TriggerTools::feed(int index, bool tx, const QByteArray &data)
{
    if (!active_ || stopping_)
        return;
    const auto &s = sessions_.at(index);
    const auto dir = tx ? QStringLiteral("tx") : QStringLiteral("rx");
    const auto encoding = s.display.value("encoding", "auto").toString();
    const bool datagram = s.protocol.startsWith("UDP");
    const auto key = s.id + "/" + QString::number(s.generation) + "/" + dir + "/" + encoding
                     + "/" + s.frames.constLast().peer;
    if (!datagram && streams_.size() >= 256 && !streams_.contains(key))
        streams_.erase(streams_.begin());
    Tail temporary;
    auto &tail = datagram ? temporary : streams_[key];
    const auto offset = tail.raw.size();
    const auto start = tail.text.size();
    const auto bytes = tail.raw.isEmpty() ? data : tail.raw + data;
    tail.raw = needles_.isEmpty() ? QByteArray() : bytes.right(keep_);
    QString body;
    if (text_) {
        /* UDP 包尾即输入结束，自动编码也要在此处决定是否回退 GBK。 */
        body = datagram
            ? SessionStore::decodeText(data, encoding)
            : ReceiveFormat::decode(data, encoding, tail.partial);
        if (!tail.ansi.isEmpty() || body.contains(QChar(27))) {
            QTextCharFormat style;
            QList<QPair<int, QTextCharFormat>> changes;
            TerminalMode::plainAnsi(body, tail.ansi, style, changes);
        }
        body.prepend(tail.text);
        tail.text = body.right(keep_);
    }
    const auto now = clock_.elapsed();
    for (int i = 0; i < rules_.size(); ++i) {
        const auto &r = rules_.at(i);
        const auto scope = r.value("scope").toString();
        const auto pat = r.value("pattern").toString();
        if (!r.value("on").toBool() || pat.isEmpty() || errors_.contains(i)
            || (scope != dir && scope != "both"))
            continue;
        const int mode = r.value("mode").toInt();
        if (r.value("hex").toBool()) {
            const auto needle = needles_.value(i);
            const auto chunk = QByteArrayView(bytes).mid(offset);
            const bool ok = mode == 1 ? chunk == needle : mode == 2 ? chunk.startsWith(needle) :
                bytes.indexOf(needle, qMax(qsizetype(0), offset - needle.size() + 1)) >= 0;
            if (!ok)
                continue;
        } else if (!Trigger::match(mode, pat, patterns_.value(i), body, start)) {
            continue;
        }
        auto &stat = counts_[s.id][i];
        ++stat.n;
        last_[i] = QTime::currentTime().toString("HH:mm:ss");
        if (stat.n < r.value("min_hits").toInt() || stat.n % r.value("every_n").toInt() || now < stat.next)
            continue;
        stat.next = now + r.value("cooldown").toInt();
        fire(s, i, dir, stat.n);
    }
}

/**
 * fire() - 按原版顺序执行界面动作并投递授权事件
 * @s: 当前会话，调用期间有效
 * @row: 已命中且通过门限的规则
 * @dir: rx 或 tx
 * @count: 当前会话的累计命中次数
 */
void TriggerTools::fire(const SessionData &s, int row, const QString &dir, qint64 count)
{
    const auto r = rules_.at(row);
    auto name = r.value("name").toString();
    if (name.isEmpty())
        name = r.value("pattern").toString();
    if (r.value("beep").toBool())
        QApplication::beep();
    if (r.value("notify").toBool()) {
        const auto msg = trKey("trg_fired").replace("{dir}", dir.toUpper()).replace("{name}", name);
        emit notification(msg);
    }
    if (r.value("mark").toBool())
        emit marker(s.id, "⚠ " + trKey("trg_mark_prefix") + " " + name);
    if (Trigger::actionCount(r))
        emit externalRequested({{"rule", r}, {"name", name}, {"direction", dir},
                                {"hits", count}, {"session", s.id}});
}

void TriggerTools::dispatch(const QVariantMap &event)
{
    if (stopping_)
        return;
    /* 工作进程本身最多并发八个动作。限制管道未确认事件，防止高频触发耗尽内存。 */
    const auto actions = Trigger::actionCount(event.value("rule").toMap());
    if (!actions)
        return;
    if (pending_.size() >= 8) {
        dropped_ += actions;
        return;
    }
    if (worker_.state() == QProcess::NotRunning) {
#ifdef Q_OS_WIN
        const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python");
#else
        const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python3");
#endif
        const auto code = resource("trigger_worker");
        const QJsonObject modules{{"trigger_safe", resource("trigger_safe")},
                                  {"trigger_actions", resource("trigger_actions")}};
        worker_.start(python, {"-I", "-B", "-u", "-X", "utf8", "-c", code});
        worker_.write(QJsonDocument(modules).toJson(QJsonDocument::Compact) + '\n');
    }
    pending_.enqueue(actions);
    worker_.write(QJsonDocument::fromVariant(event).toJson(QJsonDocument::Compact) + '\n');
}

void TriggerTools::shutdown()
{
    stopping_ = true;
    flush();
    if (dialog_)
        dialog_->close();
    if (worker_.state() != QProcess::NotRunning) {
        worker_.closeWriteChannel();
        if (!worker_.waitForFinished(3200)) {
            worker_.kill();
            worker_.waitForFinished(1000);
        }
    }
}

/**
 * build() - 首次打开时建立原版双栏规则编辑器
 */
void TriggerTools::build()
{
    dialog_ = new QDialog(parent_, Qt::Window | Qt::WindowMinMaxButtonsHint |
        Qt::WindowCloseButtonHint | Qt::WindowTitleHint | Qt::WindowSystemMenuHint);
    dialog_->setObjectName("TriggersDialog");
    dialog_->setMinimumSize(760, 460);
    dialog_->resize(880, 540);
    auto *root = new QHBoxLayout(dialog_);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(12);
    auto *host = new QWidget;
    host->setFixedWidth(300);
    auto *left = new QVBoxLayout(host);
    left->setSpacing(8);
    auto hint = [](const QString &key) {
        auto *label = textLabel("trg_" + key, "MsHint");
#ifdef Q_OS_WIN
        if (key != "hint")
            label->setFixedHeight(key == "list" || key == "actions" ? 13 : 14);
#endif
        return label;
    };
    left->addWidget(hint("list"));
    list_ = new QListWidget;
    list_->setObjectName("TrgList");
    left->addWidget(list_, 1);
    auto *ops = new QHBoxLayout;
    ops->setSpacing(6);
    auto *add = command("trg_add","PlotGhostBtn");
    auto *del = command("trg_del","PlotGhostBtn");
    auto *reset = command("trg_reset","PlotGhostBtn");
    ops->addWidget(add);
    ops->addWidget(del);
    left->addLayout(ops);
    left->addWidget(reset);
#ifdef Q_OS_WIN
    for (auto *button : {add,del,reset})
        button->setFixedHeight(27);
#endif
    root->addWidget(host);
    auto *right = new QVBoxLayout;
    right->setSpacing(8);
    root->addLayout(right, 1);
    auto modified = [this] {
        if (!loading_) {
            syncMode();
            edit_.start();
        }
    };
    auto check = [&](const QString &field, const QString &key) {
        auto *box = new QCheckBox;
        controls_[field] = box;
        box->setProperty("ui_key", "trg_" + key);
        connect(box, &QCheckBox::toggled, this, modified);
        return box;
    };
    auto edit = [&](const QString &field, int width = 0) {
        auto *input = new QLineEdit;
        controls_[field] = input;
        input->setObjectName("TrgInput");
        if (width)
            input->setFixedWidth(width);
        connect(input, &QLineEdit::textChanged, this, modified);
        return input;
    };
    right->addWidget(check("on","enabled"));
    auto *grid = new QGridLayout;
    grid->setSpacing(8);
    for (int row = 0; row < 2; ++row) {
        const QString key = row ? "pattern" : "name";
        grid->addWidget(hint(key), row, 0);
        grid->addWidget(edit(key), row, 1, 1, 3);
    }
    mode_ = new QComboBox;
    scope_ = new QComboBox;
#ifdef Q_OS_WIN
    mode_->setFixedHeight(22);
    scope_->setFixedHeight(22);
#endif
    controls_["mode"] = mode_;
    controls_["scope"] = scope_;
    connect(mode_, &QComboBox::currentIndexChanged, this, modified);
    connect(scope_, &QComboBox::currentIndexChanged, this, modified);
    grid->addWidget(hint("mode"), 2, 0);
    grid->addWidget(mode_, 2, 1);
    grid->addWidget(check("hex","hex"), 2, 2, 1, 2);
    grid->addWidget(hint("scope"), 3, 0);
    grid->addWidget(scope_, 3, 1);
    grid->addWidget(hint("cooldown"), 3, 2);
    grid->addWidget(edit("cooldown",90), 3, 3);
    grid->setColumnStretch(1, 1);
    right->addLayout(grid);
    right->addWidget(hint("actions"));
    auto line = [&](int gap = 8) {
        auto *row = new QHBoxLayout;
        row->setSpacing(gap);
        right->addLayout(row);
        return row;
    };
    auto *acts = line(12);
    for (const auto key : {"beep","notify","mark"})
        acts->addWidget(check(key,key));
    acts->addStretch();
    auto *hook = line();
    hook->addWidget(check("webhook","webhook"));
    hook->addWidget(edit("webhook_url"),1);
    right->addWidget(check("webhook_allow_insecure","webhook_insecure"));
    auto *run = line();
    run->addWidget(check("run_cmd_on","run"));
    run->addWidget(edit("run_cmd"),1);
    auto *gate = line();
    for (const auto key : {"min_hits","every_n"}) {
        gate->addWidget(hint(key));
        gate->addWidget(edit(key,56));
    }
    gate->addStretch();
    hits_ = new QLabel;
    hits_->setObjectName("TrgHits");
#ifdef Q_OS_WIN
    hits_->setFixedHeight(14);
#endif
    error_ = new QLabel;
    error_->setObjectName("TrgErr");
    lost_ = new QLabel;
    lost_->setObjectName("TrgDropped");
    for (auto *label : {hits_, error_, lost_}) {
        label->setWordWrap(label != hits_);
        right->addWidget(label);
    }
    right->addStretch();
    auto *description = hint("hint");
    description->setWordWrap(true);
    description->setTextFormat(Qt::RichText);
    right->addWidget(description);
    for (auto it = controls_.cbegin(); it != controls_.cend(); ++it)
        it.value()->setProperty("triggerField", it.key());
    connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (!loading_) {
            flush();
            select(row);
        }
    });
    connect(add, &QPushButton::clicked, this, [this] {
        flush();
        if (rules_.size() >= 200) {
            emit notice(trKey("trg_full").replace("{n}","200"));
            return;
        }
        current_ = -1;
        rules_.append(Trigger::normalize({{"name",trKey("trg_new")},{"pattern","ERROR"}}));
        save();
        current_ = int(rules_.size()) - 1;
        populate();
    });
    connect(del, &QPushButton::clicked, this, [this] {
        flush();
        if (current_ < 0)
            return;
        const auto message = trKey("trg_del_body").replace("{name}", rules_.at(current_).value("name").toString());
        if (confirmDeletion(dialog_, trKey("trg_del_title"), message, trKey("trg_del"))) {
            const auto row = current_;
            rules_.removeAt(row);
            current_ = -1;
            save();
            current_ = qMin(row, int(rules_.size()) - 1);
            populate();
        }
    });
    connect(reset, &QPushButton::clicked, this, [this] {
        flush();
        dropped_ = 0;
        counts_.clear();
        last_.clear();
        stats();
    });
    connect(dialog_, &QDialog::finished, this, [this] {
        flush();
        timer_.stop();
    });
    refresh();
}

void TriggerTools::showDialog()
{
    if (!dialog_)
        build();
    stats();
    dialog_->showNormal();
    dialog_->raise();
    dialog_->activateWindow();
    timer_.start();
}

void TriggerTools::refresh()
{
    if (!dialog_)
        return;
    flush();
    QScopedValueRollback<bool> lock(loading_, true);
    dialog_->setWindowTitle(trKey("trg_title"));
    for (auto *item : dialog_->findChildren<QWidget *>()) {
        const auto key = item->property("ui_key").toString();
        if (key == "trg_hint") {
            const auto html = trKey(key).toHtmlEscaped().replace("\n","<br>");
            item->setProperty("text", "<div style='line-height:13; -qt-line-height-type:fixed'>" + html + "</div>");
        } else if (!key.isEmpty()) {
            item->setProperty("text", trKey(key));
        }
    }
    for (const QString key : {"cooldown","webhook_url","run_cmd","min_hits","every_n",
                               "webhook_allow_insecure","pattern"}) {
        const QString prefix = "trg_" + (key == "webhook_url" ? "webhook" : key == "run_cmd" ? "run" :
            key == "webhook_allow_insecure" ? "webhook_insecure" : key);
        if (key != "pattern")
            controls_[key]->setToolTip(trKey(prefix + "_tip"));
        if (key == "webhook_url" || key == "run_cmd" || key == "pattern")
            controls_[key]->setProperty("placeholderText", trKey(prefix + "_ph"));
    }
    mode_->clear();
    scope_->clear();
    for (const QString key : {"contains","equals","prefix","regex"})
        mode_->addItem(trKey("trg_m_" + key));
    for (const auto &key : scopes)
        scope_->addItem(trKey("trg_s_" + key));
    dialog_->setStyleSheet(uiColor("dialog_style") + toolStyle(
        "QPushButton#PlotGhostBtn{background-color:%1;color:%2;border:1px solid %3;border-radius:6px;"
        "font-family:'Segoe UI';font-size:12px;padding:5px 12px;}"
        "QPushButton#PlotGhostBtn:hover{background-color:%4;}"
        "QPushButton#PlotGhostBtn:disabled,QLineEdit#TrgInput:disabled{color:%5;}"
        "QListWidget#TrgList{background-color:%6;color:%2;border:1px solid %3;border-radius:6px;outline:0;}"
        "QListWidget#TrgList::item{padding:5px 8px;border-radius:4px;}"
        "QListWidget#TrgList::item:selected{background-color:%7;color:white;}"
        "QLineEdit#TrgInput{background-color:%1;color:%2;border:1px solid %3;border-radius:6px;padding:5px 8px;}"
        "QLabel#TrgHits{color:%7;font-size:12px;font-weight:600;}"
        "QLabel#TrgErr,QLabel#TrgDropped{color:%8;font-size:11px;}")
        .arg(uiColor("input_bg"),uiColor("text"),uiColor("separator"),uiColor("ghost_hover"),
             uiColor("text_sec"),uiColor("card_bg"),uiColor("accent"),uiColor("danger")));
    appearance().styleCombos(dialog_);
    for (auto *edit : dialog_->findChildren<QLineEdit *>("TrgInput")) {
        auto palette = edit->palette();
        palette.setColor(QPalette::PlaceholderText, QColor(uiColor("text_sec")).lighter(160));
        edit->setPalette(palette);
    }
    populate();
}

/**
 * populate() - 重建列表并尽可能保持选中项
 */
void TriggerTools::populate()
{
    QScopedValueRollback<bool> lock(loading_, true);
    list_->clear();
    for (int i = 0; i < rules_.size(); ++i)
        list_->addItem(QString());
    const auto row = rules_.isEmpty() ? -1 : current_ < 0 || current_ >= rules_.size() ? 0 : current_;
    list_->setCurrentRow(row);
    select(row);
}

/**
 * select() - 将规则填入右侧编辑区，不触发去抖保存
 * @row: 从零起的规则号，负数表示禁用输入
 */
void TriggerTools::select(int row)
{
    QScopedValueRollback<bool> lock(loading_, true);
    current_ = row;
    const auto r = row < 0 ? Trigger::normalize({}) : rules_.at(row);
    for (auto it = controls_.cbegin(); it != controls_.cend(); ++it) {
        auto *w = it.value();
        w->setEnabled(row >= 0);
        if (auto *box = qobject_cast<QCheckBox *>(w))
            box->setChecked(r.value(it.key()).toBool());
        else if (auto *edit = qobject_cast<QLineEdit *>(w))
            edit->setText(r.value(it.key()).toString());
    }
    mode_->setCurrentIndex(r.value("mode").toInt());
    scope_->setCurrentIndex(int(scopes.indexOf(r.value("scope").toString())));
    syncMode();
    stats();
}

/**
 * syncMode() - 禁止同时选用 HEX 和文本正则
 */
void TriggerTools::syncMode()
{
    const auto hex = controls_["hex"]->property("checked").toBool();
    if (auto *item = static_cast<QStandardItemModel *>(mode_->model())->item(3))
        item->setEnabled(!hex);
    if (hex && mode_->currentIndex() == 3)
        mode_->setCurrentIndex(0);
}

void TriggerTools::flush()
{
    if (edit_.isActive()) {
        edit_.stop();
        save();
    }
}

/**
 * save() - 原位提交字段，规则换代后清空统计
 */
void TriggerTools::save()
{
    if (dialog_ && current_ >= 0 && current_ < rules_.size()) {
        QVariantMap row;
        for (auto it = controls_.cbegin(); it != controls_.cend(); ++it) {
            auto *w = it.value();
            row[it.key()] = w->property(qobject_cast<QCheckBox *>(w) ? "checked" : "text");
        }
        row["mode"] = mode_->currentIndex();
        row["scope"] = scopes.value(scope_->currentIndex());
        rules_[current_] = Trigger::normalize(row);
    }
    QJsonArray array;
    for (const auto &rule : std::as_const(rules_))
        array.append(QJsonObject::fromVariantMap(rule));
    settings_.setValue("triggers", QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
    compile();
    if (dialog_)
        stats();
}

/**
 * stats() - 原位刷新次数和最近命中时间，不抢走编辑器焦点
 */
void TriggerTools::stats()
{
    for (int i = 0; i < qMin(list_->count(), int(rules_.size())); ++i) {
        const auto &r = rules_.at(i);
        auto name = r.value("name").toString();
        if (name.isEmpty())
            name = r.value("pattern").toString();
        if (name.isEmpty())
            name = trKey("trg_unnamed");
        list_->item(i)->setText((r.value("on").toBool() ? "● " : "○ ") + name.left(28)
                                + "    ×" + QString::number(hits(i)));
    }
    const auto wall = last_.value(current_);
    hits_->setText(current_ < 0 ? QString() : trKey(wall.isEmpty() ? "trg_hits_none" : "trg_hits")
        .replace("{n}",QString::number(hits(current_))).replace("{when}",wall));
    error_->setText(errors_.contains(current_) ? trKey(errors_.value(current_)) : QString());
    lost_->setText(dropped_ ? trKey("trg_dropped").replace("{n}",QString::number(dropped_)) : QString());
}
