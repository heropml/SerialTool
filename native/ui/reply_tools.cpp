/*
 * reply_tools.cpp - 仿真规则表、应答预览和连接代次管理
 *
 * 预览独占工作进程，实发按接收时的会话和网络来源寻址。
 */
#include "ui/reply_tools.h"
#include "ui/task_guard.h"
#include "ui/controls.h"
#include "ui/modbus_tools.h"
#include "session/session_store.h"
#include <QCheckBox>
#include <QHideEvent>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QRandomGenerator>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSettings>
#include <QSplitter>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace {
constexpr auto flags = Qt::Window | Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint
                       | Qt::WindowCloseButtonHint | Qt::WindowSystemMenuHint | Qt::WindowTitleHint;

/**
 * encoding() - 应答自动编码固定使用 UTF-8
 * @s: 会话
 *
 * Return: Python 及主发送区可识别的编码名称。
 */
QString encoding(const SessionData &s)
{
    const auto codec = s.display.value("encoding", "auto").toString();
    return codec.isEmpty() || codec == "auto" ? QString("utf-8") : codec;
}

/**
 * combo() - 建立匹配模式或校验算法下拉框
 * @mode: 为真时使用匹配模式
 * @value: 保存的零基项号
 *
 * Return: 由调用者添加到布局的控件。
 */
QComboBox *combo(bool mode, int value)
{
    auto *box = new QComboBox;
    const QStringList keys = mode ? QStringList{"ar_mode_contains", "ar_mode_equals", "ar_mode_prefix"}
        : QStringList{"ck_none", "ck_sum", "ck_neg_sum", "ck_xor", "ck_crc8", "ck_modbus",
                      "ck_ccitt", "ck_crc32", "ck_add16", "ck_mobus"};
    for (const auto &key : keys)
        box->addItem(trKey(key));
    box->setCurrentIndex(value >= 0 && value < box->count() ? value : 0);
    return box;
}

/**
 * replyScroll() - 创建可调整大小的透明滚动区
 * @content: 所有权转入滚动区的内容控件
 *
 * Return: 待加入布局的容器。
 */
QScrollArea *replyScroll(QWidget *content)
{
    auto *area = new QScrollArea;
    area->setObjectName("ArScroll");
    area->setWidget(content);
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    area->viewport()->setAutoFillBackground(false);
    return area;
}

/**
 * buttons() - 为子编辑器添加确定和取消按钮
 * @dialog: 需要关闭的窗口
 * @layout: 底部按钮行
 */
void buttons(QDialog &dialog, QHBoxLayout *layout)
{
    auto *cancel = new QPushButton(uiLanguage() == "en" ? "Cancel" : "取消");
    auto *ok = new QPushButton(uiLanguage() == "en" ? "OK" : uiLanguage() == "zh" ? "确定" : "確定");
    cancel->setObjectName("PlotGhostBtn");
    ok->setObjectName("PlotGhostBtn");
    QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(ok, &QPushButton::clicked, &dialog, &QDialog::accept);
    layout->addStretch();
    layout->addWidget(cancel);
    layout->addWidget(ok);
}

/**
 * store() - 以旧版紧凑 JSON 文本保存设置
 * @settings: 配置副本
 * @key: 完整旧版键名
 * @value: 值对象或列表
 */
void store(QSettings &settings, const QString &key, const QVariant &value)
{
    settings.setValue(key, QString::fromUtf8(QJsonDocument::fromVariant(value).toJson(QJsonDocument::Compact)));
}
}

ReplyTools::ReplyTools(QWidget *parent, QSettings &settings, SessionStore &sessions, ModbusTools &modbus)
    : QDialog(parent, flags), settings_(settings), sessions_(sessions), modbus_(modbus)
{
    setObjectName("AutoReplyDialog");
    setMinimumSize(720, 360);
    resize(960, 460);
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    save_.setSingleShot(true);
    save_.setInterval(300);
    connect(&save_, &QTimer::timeout, this, &ReplyTools::commit);
    stats_.setInterval(700);
    connect(&stats_, &QTimer::timeout, this, &ReplyTools::stats);
    connect(&sessions_, &SessionStore::traffic, this, [this](int index, bool tx, const QByteArray &data) {
        if (!allowed(index) || config_.rules.isEmpty())
            return;
        const auto &s = sessions_.at(index);
        const bool loop = (s.protocol == "Virtual" && s.loopback) || s.endpoint == "loop://";
        if (tx && !loop)
            return;
        auto *run = engine(index);
        if (tx) {
            auto &pending = run->echoes;
            if (pending.isEmpty() || (pending.back() < 0) != sending_)
                pending.enqueue(0);
            pending.back() += sending_ ? -data.size() : data.size();
            return;
        }
        run->codec = encoding(s);
        const auto peer = s.frames.isEmpty() ? QString() : s.frames.last().peer;
        /* 模拟驱动可能拆分或合并回环块。只剔除由本引擎发送的区间，终端和统计仍保留原始字节。 */
        if (!loop || run->echoes.isEmpty()) {
            run->feed(data, peer, s.lastReadNs);
            return;
        }
        qsizetype pos = 0;
        QByteArray request;
        while (pos < data.size() && !run->echoes.isEmpty()) {
            auto &left = run->echoes.head();
            const auto n = qMin(qAbs(left), data.size() - pos);
            if (left > 0)
                request.append(data.constData() + pos, n);
            left += left > 0 ? -n : n;
            pos += n;
            if (!left)
                run->echoes.dequeue();
        }
        request.append(data.mid(pos));
        if (!request.isEmpty())
            run->feed(request, peer, s.lastReadNs);
    });
    connect(&sessions_, &SessionStore::changed, this, &ReplyTools::refresh);
    connect(&sessions_, &SessionStore::linkUpdated, this, &ReplyTools::refresh);
    connect(&sessions_, &SessionStore::taskChanged, this, &ReplyTools::refresh);
    connect(&modbus_, &ModbusTools::stateChanged, this, &ReplyTools::refresh);
    reload();
}

void ReplyTools::reload()
{
    save_.stop();
    dirty_ = false;
    for (const auto &id : engines_.keys())
        reset(id);
    sequence_.clear();
    last_.clear();
    const auto read = [this](const QString &key) {
        return QJsonDocument::fromJson(settings_.value("autoreply_" + key).toString().toUtf8());
    };
    config_.frame = read("frame").object().toVariantMap();
    config_.sm = read("sm").object().toVariantMap();
    config_.fault = read("fault").object().toVariantMap();
    for (const QString key : {"drop", "badcrc", "badlen"})
        config_.fault[key] = qBound(0, Reply::ruleInt(config_.fault.value(key)), 100);
    config_.rules.clear();
    const auto rules = read("rules").array();
    for (const auto &value : rules) {
        if (!value.isObject())
            continue;
        auto rule = value.toObject().toVariantMap();
        rule["_rid"] = ++rid_;
        rule.remove("_hits");
        config_.rules.append(rule);
    }
    if (body_)
        build();
    refresh();
}

bool ReplyTools::inFlight() const
{
    return sending_;
}

void ReplyTools::stopAll()
{
    stopped_ = true;
    commit();
    stats_.stop();
    for (const auto &id : engines_.keys())
        reset(id);
}

void ReplyTools::toggle()
{
    commit();
    auto &s = sessions_.current();
    const bool on = !s.otherPreferences.value("ar_enabled").toBool();
    const auto task = sessions_.task(s.id);
    if (on && (task == "scan" || task == "script" || task == "sequence"
               || task == "transfer" || sessions_.isDriving(s.id))) {
        emit notice(s.id, taskNotice(task));
    } else {
        s.otherPreferences["ar_enabled"] = on;
        settings_.setValue("autoreply_on", on);
        reset(s.id);
        modbus_.refresh();
        emit stateChanged();
    }
    refresh();
}

QByteArray ReplyTools::applyFault(const QByteArray &data, QString &note)
{
    note.clear();
    if (data.isEmpty() || !config_.fault.value("on").toBool())
        return data;
    const auto inject = [this](const QString &kind) {
        return QRandomGenerator::global()->generateDouble() * 100 < config_.fault.value(kind).toInt();
    };
    if (inject("drop")) {
        note = trKey("ar_fault_note_drop");
        return {};
    }
    auto out = data;
    QStringList tags;
    if (out.size() > 1 && inject("badlen")) {
        out.chop(1);
        tags.append(trKey("ar_fault_badlen_short"));
    }
    if (inject("badcrc")) {
        out.back() ^= char(255);
        tags.append(trKey("ar_fault_badcrc_short"));
    }
    if (!tags.isEmpty())
        note = trKey("ar_fault_note_corrupt").replace("{what}", tags.join(" + "));
    return out;
}

/**
 * allowed() - 确认连接和收发任务允许规则应答
 * @index: 当前有效的会话下标
 *
 * Return: 连接打开且此会话由规则引擎接管时为真。
 */
bool ReplyTools::allowed(int index) const
{
    const auto &s = sessions_.at(index);
    const auto task = sessions_.task(s.id);
    return !stopped_ && s.open && s.otherPreferences.value("ar_enabled").toBool()
        && !modbus_.slaveEnabled() && (task == "replay" ? !sessions_.isDriving(s.id) : !blocksManualSend(task));
}

/**
 * reset() - 取消旧批次，保留会话序号和冷却历史
 * @id: 会话标识
 */
void ReplyTools::reset(const QString &id)
{
    if (auto *run = engines_.take(id)) {
        sequence_[id] = run->sequence;
        last_[id] = run->last;
        run->cancel();
        run->deleteLater();
    }
}

/**
 * engine() - 查找或建立绑定当前连接的引擎
 * @index: 会话下标
 *
 * Return: 由窗口管理的运行副本，连接关闭或会话级复位时失效。
 */
Reply::Engine *ReplyTools::engine(int index)
{
    const auto &s = sessions_.at(index);
    const auto id = s.id;
    auto *prior = engines_.value(id);
    const bool resume = prior && prior->generation == s.generation;
    if (resume && !prior->cancelled())
        return prior;
    const auto state = resume ? prior->state : QString();
    reset(id);
    auto *run = new Reply::Engine(config_, id, s.generation, this, s.protocol);
    run->syncPeers(s.peerEpochs);
    if (resume)
        run->state = state;
    engines_.insert(id, run);
    run->sequence = sequence_.value(id);
    run->last = last_.value(id);
    connect(run, &Reply::Engine::notice, this, [this, id](const QString &text) { emit notice(id, text); });
    run->sendFrame = [this, id, run](const QByteArray &data, const QString &peer) {
        for (int i = 0; i < sessions_.count(); ++i) {
            const auto &owner = sessions_.at(i);
            if (owner.id != id || owner.generation != run->generation || engines_.value(id) != run || !allowed(i))
                continue;
            QString note;
            const auto out = applyFault(data, note);
            QScopedValueRollback<bool> guard(sending_, true);
            const bool fixed = owner.protocol == "UDP" && owner.fields.value("net_use_remote").toBool();
            const bool sent = !out.isEmpty() && sessions_.sendBytesAt(i, out, fixed ? QString() : peer, false).isEmpty();
            if (!note.isEmpty() && (sent || out.isEmpty()))
                emit notice(id, note);
            return sent;
        }
        return false;
    };
    return run;
}

void ReplyTools::showDialog()
{
    if (!body_)
        build();
    refresh();
    showNormal();
    raise();
    activateWindow();
    stats_.start();
}

void ReplyTools::refresh()
{
    QSet<QString> ids;
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto &s = sessions_.at(i);
        ids.insert(s.id);
        auto *run = engines_.value(s.id);
        if (!run)
            continue;
        if (s.generation != run->generation || !s.open || !s.otherPreferences.value("ar_enabled").toBool()
            || modbus_.slaveEnabled() || stopped_) {
            reset(s.id);
        } else if (!allowed(i)) {
            /* 临时独占只撤销待发送批次，同一代次交还链路时恢复握手状态。 */
            run->cancel();
        } else if (run->cancelled()) {
            engine(i);
        } else if (s.protocol == "TCP Server") {
            run->syncPeers(s.peerEpochs);
        }
    }
    for (const auto &id : engines_.keys())
        if (!ids.contains(id))
            reset(id);
    for (const auto &id : sequence_.keys()) {
        if (!ids.contains(id)) {
            sequence_.remove(id);
            last_.remove(id);
        }
    }
    if (!body_)
        return;
    if (language_ != uiLanguage() || style_ != uiColor("dialog_style")) {
        language_ = uiLanguage();
        style_ = uiColor("dialog_style");
        commit();
        build();
    }
    const QSignalBlocker blocker(on_);
    on_->setChecked(sessions_.current().otherPreferences.value("ar_enabled").toBool());
    const bool slave = modbus_.slaveEnabled();
    for (auto *w : std::as_const(rulesOnly_))
        w->setVisible(!slave);
    slave_->setText(trKey("ar_modbus") + (slave ? " ●" : ""));
    banner_->setVisible(slave);
    stats();
}

/**
 * hideEvent() - 关闭编辑器时提交仍未到期的草稿
 * @event: 当前隐藏事件
 */
void ReplyTools::hideEvent(QHideEvent *event)
{
    stats_.stop();
    commit();
    QDialog::hideEvent(event);
}

/**
 * build() - 按当前配色和语言、已有规则重建编辑区域
 */
void ReplyTools::build()
{
    delete body_;
    body_ = new QWidget;
    layout()->addWidget(body_);
    rulesOnly_.clear();
    style_ = uiColor("dialog_style");
    language_ = uiLanguage();
    setWindowTitle(trKey("ar_title"));
    setStyleSheet(style_ + toolStyle(QStringLiteral(R"(
QPushButton#PlotGhostBtn {background:%1;color:%2;border:1px solid %3;border-radius:6px;
    font-family:'Segoe UI';font-size:12px;padding:3px 12px 5px;}
QPushButton#PlotGhostBtn:hover {background:%4;}
QPushButton#ArDelBtn {background:transparent;color:%5;border:1px solid %3;border-radius:6px;font-size:13px;}
QPushButton#ArDelBtn:hover {background:%4;color:%6;}
QPushButton#ArSegBtn {background:transparent;color:%5;border:1px solid %3;border-radius:6px;
    font-family:'Segoe UI';font-size:11px;padding:3px 8px;}
QPushButton#ArSegBtn:hover,QPushButton#ArHelpBtn:hover {background:%4;color:%7;}
QLabel#ArHits,QLabel#ArDesc,QLabel#ArCsHint {color:%5;font-family:'Segoe UI';font-size:11px;}
QLabel#ArModbusBanner {color:%7;font-family:'Segoe UI';font-size:12px;font-weight:600;}
QPushButton#ArHelpBtn {background:transparent;color:%5;border:1px solid %3;border-radius:13px;
    font-family:'Segoe UI';font-size:13px;font-weight:bold;}
QCheckBox#ArEnable {color:%2;font-family:'Segoe UI';font-size:13px;font-weight:600;}
QComboBox {padding:3px 7px 1px;}
QComboBox#verify,QComboBox#cs,QComboBox#ar_frame_len_be {padding-right:8px;}
QFrame#ArFrameBox,QScrollArea#ArScroll {background:transparent;border:1px solid %3;border-radius:6px;}
QScrollArea#ArScroll > QWidget > QWidget,QWidget#ArRow {background:transparent;}
QSplitter#ArRowSplit::handle {background:%3;margin:5px 1px;border-radius:2px;}
QSplitter#ArRowSplit::handle:hover {background:%7;}
QLineEdit:disabled,QComboBox:disabled {background:%8;color:%5;border:1px solid %3;}
QCheckBox:disabled,QLabel:disabled {color:%5;}
QPlainTextEdit#ArScriptEdit {background:%1;color:%2;border:1px solid %3;border-radius:6px;
    font-family:'Consolas';font-size:12px;}
QPlainTextEdit#ArScriptEdit:disabled {background:%8;color:%5;}
)")).arg(uiColor("input_bg"), uiColor("text"), uiColor("separator"), uiColor("ghost_hover"),
        uiColor("text_sec"), uiColor("danger"), uiColor("accent"), uiColor("window_bg")));
    auto *root = new QVBoxLayout(body_);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(6);
    auto *top = new QHBoxLayout;
    top->setContentsMargins(9, 0, 0, 0);
    on_ = new QCheckBox(trKey("ar_enable"));
    on_->setObjectName("ArEnable");
    connect(on_, &QCheckBox::toggled, this, &ReplyTools::toggle);
    top->addWidget(on_);
    top->addStretch();
    auto *test = command("ar_test", "PlotGhostBtn");
    auto *zero = command("ar_reset_stats", "PlotGhostBtn");
    slave_ = command("ar_modbus", "PlotGhostBtn");
    slave_->setToolTip(tipHtml(trKey("ar_modbus_tip")));
    auto *add = command("ar_add", "PlotGhostBtn");
    rulesOnly_ = {test, zero, add};
    connect(test, &QPushButton::clicked, this, [this] { tester(); });
    connect(zero, &QPushButton::clicked, this, [this] {
        for (auto &r : config_.rules)
            r.remove("_hits");
        stats();
    });
    connect(slave_, &QPushButton::clicked, this, [this] {
        commit();
        modbus_.showSlave();
        refresh();
    });
    auto touch = [this] { dirty_ = true; save_.start(); };
    connect(add, &QPushButton::clicked, this, [this, touch] { append({}); touch(); });
    for (auto *button : {test, zero, slave_, add})
        top->addWidget(button);
    const auto helpButton = [this](const QString &key, int size) {
        auto *button = new QPushButton("?");
        button->setObjectName("ArHelpBtn");
        button->setFixedSize(size, size);
        button->setCursor(Qt::PointingHandCursor);
        button->setToolTip(trKey(key == "ar" ? "ar_help_btn" : key + "_help_title"));
        connect(button, &QPushButton::clicked, this, [this, key] { help(key); });
        return button;
    };
    top->addWidget(helpButton("ar", 26));
    root->addLayout(top);
    banner_ = textLabel("ar_modbus_active", "ArModbusBanner");
    banner_->setWordWrap(true);
    banner_->setContentsMargins(9, 0, 0, 0);
    root->addWidget(banner_);

    for (const QString key : {"frame", "fault", "sm"}) {
        const auto cfg = key == "frame" ? config_.frame : key == "fault" ? config_.fault : config_.sm;
        const auto prefix = "ar_" + key + "_";
        auto *box = new QFrame;
        box->setObjectName("ArFrameBox");
        if (key != "fault")
            rulesOnly_.append(box);
        auto *row = new QHBoxLayout(box);
        row->setContentsMargins(8, 6, 8, 6);
        row->setSpacing(6);
        auto *check = new QCheckBox(trKey(prefix + "on"));
        check->setObjectName(prefix + "on");
        check->setToolTip(tipHtml(trKey(prefix + "tip")));
        check->setChecked(cfg.value("on").toBool());
        connect(check, &QCheckBox::toggled, this, touch);
        row->addWidget(check);
        const auto edit = [&](const QString &field, const QString &label, int width, QString fallback) {
            row->addWidget(new QLabel(trKey(prefix + label)));
            auto *line = new QLineEdit(cfg.value(field, fallback).toString());
            line->setObjectName(prefix + field);
            line->setMaximumWidth(width);
            row->addWidget(line);
            connect(line, &QLineEdit::textChanged, this, touch);
            return line;
        };
        if (key == "frame") {
            edit("header", "hdr", 110, {});
            edit("len_off", "off", 46, "0");
            row->addWidget(new QLabel(trKey("ar_frame_width")));
            auto *width = new QComboBox;
            width->setObjectName("ar_frame_len_width");
            width->addItems({"1", "2", "4"});
            const int bytes = Reply::ruleInt(cfg.value("len_width", 2));
            width->setCurrentText(QString::number(bytes == 1 || bytes == 4 ? bytes : 2));
            auto *endian = new QComboBox;
            endian->setObjectName("ar_frame_len_be");
            endian->addItems({"LE", "BE"});
            endian->setCurrentIndex(cfg.value("len_be").toBool());
            for (auto *choice : {width, endian}) {
                row->addWidget(choice);
                connect(choice, &QComboBox::currentIndexChanged, this, touch);
            }
            edit("len_extra", "extra", 46, "0");
        } else if (key == "fault") {
            for (const QString field : {"drop", "badcrc", "badlen"}) {
                edit(field, field, 44, "0");
                row->addWidget(new QLabel("%"));
            }
        } else {
            sm_ = check;
            connect(sm_, &QCheckBox::toggled, this, [this] {
                for (int i = 0; i < rows_->count()-1; ++i)
                    updateRow(rows_->itemAt(i)->widget());
            });
            edit("init", "init", 90, {})->setPlaceholderText(trKey("ar_sm_init_ph"));
            row->addWidget(new QLabel(trKey("ar_sm_cur")));
            current_ = new QLabel;
            current_->setObjectName("ArHits");
            row->addWidget(current_);
            auto *resetButton = command("ar_sm_reset", "PlotGhostBtn");
            connect(resetButton, &QPushButton::clicked, this, [this] {
                commit();
                reset(sessions_.current().id);
                stats();
            });
            row->addWidget(resetButton);
        }
        row->addStretch();
        row->addWidget(textLabel(prefix + "desc", "ArDesc"));
        row->addWidget(helpButton("ar_" + key, 24));
        root->addWidget(box);
    }
    auto *host = new QWidget;
    rows_ = new QVBoxLayout(host);
    rows_->setContentsMargins(0, 0, 0, 0);
    rows_->setSpacing(4);
    rows_->addStretch();
    auto *area = replyScroll(host);
    rulesOnly_.append(area);
    root->addWidget(area, 100);
    root->addStretch(1);
    for (const auto &rule : std::as_const(config_.rules))
        append(rule);
    if (config_.rules.isEmpty())
        append({});
}

/**
 * append() - 创建共享左右分隔比例的规则行
 * @rule: 兼容旧版命名的规则副本
 */
void ReplyTools::append(QVariantMap rule)
{
    auto *row = new QWidget;
    row->setObjectName("ArRow");
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(8, 3, 6, 3);
    layout->setSpacing(0);
    if (!rule.contains("_rid"))
        rule["_rid"] = ++rid_;
    row->setProperty("rule", rule);
    const auto changed = [this] { dirty_ = true; save_.start(); };
    auto *split = new QSplitter(Qt::Horizontal);
    split->setObjectName("ArRowSplit");
    split->setChildrenCollapsible(false);
    split->setHandleWidth(8);
    auto *side = layout;
    const auto addSide = [&] {
        auto *host = new QWidget;
        split->addWidget(host);
        side = new QHBoxLayout(host);
        side->setContentsMargins(0, 0, 0, 0);
        side->setSpacing(6);
    };
    auto label = [&](const QString &key) {
        auto *text = new QLabel(trKey("ar_" + key));
        text->setObjectName("lbl_" + key);
        side->addWidget(text);
    };
    auto check = [&](const QString &key) {
        auto *cb = new QCheckBox(key == "on" ? "" : "HEX");
        cb->setObjectName(key);
        cb->setChecked(rule.value(key, true).toBool());
        connect(cb, &QCheckBox::toggled, this, changed);
        side->addWidget(cb);
    };
    auto edit = [&](const QString &key, int width = 0, QString fallback = {}) {
        auto *line = new QLineEdit(rule.value(key, fallback).toString());
        line->setObjectName(key);
        if (width)
            line->setMaximumWidth(width);
        if (fallback.isEmpty())
            line->setPlaceholderText(trKey("ar_" + key + "_ph"));
        if (width)
            line->setToolTip(tipHtml(trKey("ar_" + key + "_tip")));
        connect(line, &QLineEdit::textChanged, this, changed);
        side->addWidget(line, width ? 0 : 1);
    };
    auto choice = [&](const QString &key) {
        auto *box = combo(key == "mode", Reply::ruleInt(rule.value(key)));
        box->setObjectName(key);
        connect(box, &QComboBox::currentIndexChanged, this, changed);
        if (key == "verify")
            box->setToolTip(tipHtml(trKey("ar_verify_tip")));
        if (key == "mode") {
            auto *hex = split->findChild<QCheckBox *>("match_hex");
            const auto syncModes = [box](bool binary) {
                if (binary && box->count() == 4) {
                    if (box->currentIndex() == 3)
                        box->setCurrentIndex(0);
                    box->removeItem(3);
                } else if (!binary && box->count() == 3) {
                    box->addItem(uiLanguage() == "en" ? "Regex" : uiLanguage() == "zh" ? "正则" : "正則");
                }
                box->setToolTip(binary ? QString() : uiLanguage() == "en" ? "Use {1}, {2} for captured groups."
                    : uiLanguage() == "zh" ? "正则回复中使用 {1}、{2} 引用捕获组。"
                                           : "正則回覆中使用 {1}、{2} 引用擷取群組。");
            };
            const QSignalBlocker guard(box);
            syncModes(hex->isChecked());
            if (!hex->isChecked() && Reply::ruleInt(rule.value("mode")) == 3)
                box->setCurrentIndex(3);
            connect(hex, &QCheckBox::toggled, box, syncModes);
        }
        side->addWidget(box);
    };
    check("on");
    addSide();
    edit("when", 80);
    label("match");
    edit("match");
    auto *mask = new QPushButton("?");
    mask->setObjectName("ArHelpBtn");
    mask->setFixedSize(20, 20);
    mask->setCursor(Qt::PointingHandCursor);
    mask->setToolTip(tipHtml(trKey("ar_mask_help")));
    connect(mask, &QPushButton::clicked, row, [this, mask] {
        auto *popup = new QDialog(this, Qt::Popup);
        popup->setAttribute(Qt::WA_DeleteOnClose);
        auto *v = new QVBoxLayout(popup);
        auto *lbl = new QLabel(trKey("ar_mask_help"));
        lbl->setTextFormat(Qt::RichText);
        lbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(lbl);
        popup->move(mask->mapToGlobal(QPoint(0, mask->height()+4)));
        popup->show();
    });
    side->addWidget(mask);
    check("match_hex");
    choice("mode");
    label("verify");
    choice("verify");
    label("gap");
    edit("gap", 56, "0");
    side->addWidget(new QLabel("ms"));
    addSide();
    side->addWidget(new QLabel("→"));
    label("reply");
    edit("reply");
    check("reply_hex");
    choice("cs");
    for (const QString key : {"cs", "script"}) {
        auto *button = command("ar_" + key + "_btn", "ArSegBtn");
        button->setToolTip(tipHtml(trKey("ar_" + key + "_tip")));
        connect(button, &QPushButton::clicked, row, [this, row, key] {
            if (key == "cs")
                editSegments(row);
            else
                tester(row);
        });
        side->addWidget(button);
    }
    label("delay");
    edit("delay", 72, "0");
    side->addWidget(new QLabel("ms"));
    label("cooldown");
    edit("cooldown", 56, "0");
    side->addWidget(new QLabel("ms"));
    edit("goto", 80);
    layout->addWidget(split, 1);
    layout->addSpacing(6);
    auto *hits = new QLabel(trKey("ar_hits").replace("{n}", "0"));
    hits->setObjectName("ArHits");
    hits->setToolTip(tipHtml(trKey("ar_hits_tip")));
    layout->addWidget(hits);
    layout->addSpacing(6);
    auto *del = new QPushButton("✕");
    del->setObjectName("ArDelBtn");
    del->setFixedSize(26, 26);
    connect(del, &QPushButton::clicked, row, [this, row, changed] {
        rows_->removeWidget(row);
        row->hide();
        row->deleteLater();
        changed();
    });
    layout->addWidget(del);
    const auto sizes = QJsonDocument::fromJson(settings_.value("autoreply_split").toString().toUtf8()).array();
    split->setSizes(sizes.size() == 2 ? QList<int>{sizes[0].toInt(),sizes[1].toInt()} : QList<int>{360,480});
    connect(split, &QSplitter::splitterMoved, row, [this, split] {
        const auto sizes = split->sizes();
        for (auto *peer : body_->findChildren<QSplitter *>("ArRowSplit"))
            if (peer != split)
                peer->setSizes(sizes);
        store(settings_, "autoreply_split", QVariantList{sizes[0], sizes[1]});
    });
    rows_->insertWidget(rows_->count()-1, row);
    updateRow(row);
}

/**
 * updateRow() - 按状态机和脚本开关更新列、按钮和置灰提示
 * @row: 编辑器中的单一规则行
 */
void ReplyTools::updateRow(QWidget *row)
{
    const auto rule = row->property("rule").toMap();
    const auto n = rule.value("cs_segs").toList().size();
    const auto active = rule.value("script_on", true).toBool() && !rule.value("script").toString().trimmed().isEmpty();
    for (auto *button : row->findChildren<QPushButton *>("ArSegBtn")) {
        if (button->property("ui_key").toString() == "ar_cs_btn") {
            button->setText(trKey("ar_cs_btn") + (n ? QString(" (%1)").arg(n) : QString()));
            button->setEnabled(!active);
        } else {
            button->setStyleSheet(active ? QString("QPushButton#ArSegBtn {color:%1;border:1px solid %1;font-weight:700;}")
                                  .arg(uiColor("accent")) : QString());
        }
    }
    for (const auto *key : {"lbl_reply", "reply", "reply_hex", "cs"})
        row->findChild<QWidget *>(key)->setEnabled(!active);
    row->findChild<QLineEdit *>("reply")->setToolTip(active ? tipHtml(trKey("ar_script_mode_tip")) : "");
    for (const auto *key : {"when", "goto"})
        row->findChild<QLineEdit *>(key)->setVisible(sm_->isChecked());
}

void ReplyTools::commit()
{
    if (!body_ || !dirty_)
        return;
    dirty_ = false;
    save_.stop();
    QHash<int, int> hits;
    for (const auto &r : std::as_const(config_.rules))
        hits.insert(r.value("_rid").toInt(), r.value("_hits").toInt());
    const auto sm = config_.sm;
    const auto field = [this](const QString &key) {
        return body_->findChild<QLineEdit *>(key)->text().trimmed();
    };
    config_.frame = {{"on", body_->findChild<QCheckBox *>("ar_frame_on")->isChecked()},
                     {"header", field("ar_frame_header")},
                     {"len_off", qMax(0, Reply::ruleInt(field("ar_frame_len_off")))},
                     {"len_width", body_->findChild<QComboBox *>("ar_frame_len_width")->currentText().toInt()},
                     {"len_be", body_->findChild<QComboBox *>("ar_frame_len_be")->currentIndex() == 1},
                     {"len_extra", qMax(0, Reply::ruleInt(field("ar_frame_len_extra")))}};
    config_.sm = {{"on", sm_->isChecked()}, {"init", field("ar_sm_init")}};
    config_.fault = {{"on", body_->findChild<QCheckBox *>("ar_fault_on")->isChecked()}};
    for (const QString key : {"drop", "badcrc", "badlen"})
        config_.fault[key] = qBound(0, Reply::ruleInt(field("ar_fault_" + key)), 100);
    config_.rules.clear();
    QVariantList saved;
    for (int i = 0; i < rows_->count()-1; ++i) {
        auto *row = rows_->itemAt(i)->widget();
        auto r = row->property("rule").toMap();
        for (const auto *key : {"on", "match_hex", "reply_hex"})
            r[key] = row->findChild<QCheckBox *>(key)->isChecked();
        for (const auto *key : {"mode", "verify", "cs"})
            r[key] = row->findChild<QComboBox *>(key)->currentIndex();
        for (const auto *key : {"match", "reply", "delay", "when", "goto"})
            r[key] = row->findChild<QLineEdit *>(key)->text();
        for (const auto *key : {"gap", "cooldown"})
            r[key] = qMax(0, Reply::ruleInt(row->findChild<QLineEdit *>(key)->text()));
        r["_hits"] = hits.value(r.value("_rid").toInt());
        config_.rules.append(r);
        for (const auto &key : r.keys())
            if (key.startsWith('_'))
                r.remove(key);
        saved.append(r);
    }
    store(settings_, "autoreply_rules", saved);
    store(settings_, "autoreply_frame", config_.frame);
    store(settings_, "autoreply_fault", config_.fault);
    store(settings_, "autoreply_sm", config_.sm);
    const bool resetState = sm.value("on").toBool() != config_.sm.value("on").toBool()
        || sm.value("init").toString().trimmed() != config_.sm.value("init").toString();
    for (const auto &id : engines_.keys()) {
        if (resetState)
            reset(id);
        else
            engines_.value(id)->reframe();
    }
    emit stateChanged();
}

/**
 * stats() - 按规则身份同步命中次数和当前标签的状态机
 */
void ReplyTools::stats()
{
    auto *run = engines_.value(sessions_.current().id);
    const auto state = run ? run->state : config_.sm.value("init").toString();
    current_->setText(state.isEmpty() ? trKey("ar_sm_empty") : state);
    QHash<int, int> hits;
    for (const auto &r : std::as_const(config_.rules))
        hits.insert(r.value("_rid").toInt(), r.value("_hits").toInt());
    for (int i = 0; i < rows_->count()-1; ++i) {
        auto *row = rows_->itemAt(i)->widget();
        const auto n = hits.value(row->property("rule").toMap().value("_rid").toInt());
        row->findChild<QLabel *>("ArHits")->setText(trKey("ar_hits").replace("{n}", QString::number(n)));
    }
}

/**
 * help() - 显示可复制示例的帮助窗口
 * @key: 各栏帮助文案的共同前缀
 */
void ReplyTools::help(const QString &key)
{
    QDialog dialog(this, flags);
    dialog.setWindowTitle(trKey(key + "_help_title"));
    dialog.resize(760, 520);
    auto *v = new QVBoxLayout(&dialog);
    v->setContentsMargins(14, 14, 14, 14);
    v->setSpacing(8);
    auto *label = new QLabel(trKey(key + "_help"));
    label->setWordWrap(true);
    label->setTextFormat(Qt::RichText);
    label->setAlignment(Qt::AlignTop);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    v->addWidget(replyScroll(label), 1);
    auto *close = new QPushButton(language_ == "en" ? "Close" : language_ == "zh" ? "关闭" : "關閉");
    close->setObjectName("PlotGhostBtn");
    connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    v->addWidget(close, 0, Qt::AlignRight);
    dialog.exec();
}

/**
 * editSegments() - 编辑指定规则的内层校验段
 * @row: 所属规则行
 */
void ReplyTools::editSegments(QWidget *row)
{
    auto rule = row->property("rule").toMap();
    QDialog dialog(this, flags);
    dialog.setWindowTitle(trKey("ar_cs_title"));
    dialog.resize(600, 380);
    auto *v = new QVBoxLayout(&dialog);
    v->setContentsMargins(14, 14, 14, 14);
    v->setSpacing(8);
    auto *hint = textLabel("ar_cs_help", "ArCsHint");
    hint->setWordWrap(true);
    v->addWidget(hint);
    auto *header = new QHBoxLayout;
    const QStringList keys = {"algo", "start", "end", "at"};
    const QList<int> widths = {150, 60, 60, 80};
    for (int i = 0; i < keys.size(); ++i) {
        auto *label = new QLabel(trKey("ar_cs_" + keys[i]));
        label->setFixedWidth(widths[i]);
        header->addWidget(label);
    }
    header->addStretch();
    v->addLayout(header);
    auto *host = new QWidget;
    auto *rows = new QVBoxLayout(host);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(4);
    rows->addStretch();
    v->addWidget(replyScroll(host), 1);
    const auto add = [=](const QVariantMap &seg) {
        auto *item = new QWidget;
        auto *h = new QHBoxLayout(item);
        h->setContentsMargins(0, 0, 0, 0);
        auto *alg = combo(false, Reply::ruleInt(seg.value("algo")));
        alg->setFixedWidth(widths[0]);
        h->addWidget(alg);
        for (int i = 1; i < keys.size(); ++i) {
            auto *line = new QLineEdit(seg.value(keys[i], i == 1 ? "0" : "").toString());
            line->setFixedWidth(widths[i]);
            line->setObjectName(keys[i]);
            h->addWidget(line);
        }
        auto *del = new QPushButton("✕");
        del->setObjectName("ArDelBtn");
        del->setFixedSize(26, 26);
        connect(del, &QPushButton::clicked, item, [item, rows] {
            rows->removeWidget(item);
            item->hide();
            item->deleteLater();
        });
        h->addWidget(del);
        h->addStretch();
        rows->insertWidget(rows->count()-1, item);
    };
    const auto existing = rule.value("cs_segs").toList();
    for (const auto &s : existing)
        add(s.toMap());
    auto *bottom = new QHBoxLayout;
    auto *addButton = command("ar_cs_add", "PlotGhostBtn");
    bottom->addWidget(addButton);
    connect(addButton, &QPushButton::clicked, &dialog, [add] { add({}); });
    buttons(dialog, bottom);
    v->addLayout(bottom);
    if (!dialog.exec())
        return;
    QVariantList segments;
    for (int i = 0; i < rows->count()-1; ++i) {
        auto *item = rows->itemAt(i)->widget();
        const auto algo = item->findChild<QComboBox *>()->currentIndex();
        if (algo <= 0)
            continue;
        QVariantMap seg{{"algo", algo}};
        for (const auto *key : {"start", "end", "at"}) {
            const auto text = item->findChild<QLineEdit *>(key)->text().trimmed();
            bool ok;
            const int offset = Reply::ruleInt(text, &ok);
            /* 非法结束位置表示帧尾，非法写入位置表示追加。 */
            seg[key] = ok || QLatin1StringView(key) == u"start" ? QVariant(offset) : QVariant();
        }
        segments.append(seg);
    }
    rule["cs_segs"] = segments;
    row->setProperty("rule", rule);
    updateRow(row);
    dirty_ = true;
    save_.start();
}

/**
 * tester() - 预览整帧匹配或编辑并试运行单条应答脚本
 * @row: 空指针为离线匹配，非空时为脚本所在行
 */
void ReplyTools::tester(QWidget *row)
{
    commit();
    auto rule = row ? row->property("rule").toMap() : QVariantMap{};
    QDialog dialog(this, flags);
    dialog.setWindowTitle(trKey(row ? "ar_script_title" : "ar_test_title"));
    dialog.resize(row ? QSize(660, 500) : QSize(560, 340));
    auto *v = new QVBoxLayout(&dialog);
    v->setContentsMargins(14, 14, 14, 14);
    v->setSpacing(8);
    auto *hint = textLabel(row ? "ar_script_help" : "ar_test_hint", "ArCsHint");
    hint->setWordWrap(true);
    v->addWidget(hint);
    QPlainTextEdit *editor = nullptr;
    QCheckBox *enabled = nullptr;
    if (row) {
        hint->setTextFormat(Qt::RichText);
        editor = new QPlainTextEdit;
        editor->setObjectName("ArScriptEdit");
        const auto source = rule.value("script").toString().trimmed();
        editor->setPlainText(source.isEmpty() ? trKey("ar_script_tmpl") : source);
        v->addWidget(editor, 1);
    }
    auto *h = new QHBoxLayout;
    auto *input = new QLineEdit;
    input->setPlaceholderText(trKey(row ? "ar_script_test_ph" : "ar_test_ph"));
    auto *test = command("ar_test_run", "PlotGhostBtn");
    test->setAutoDefault(false);
    h->addWidget(input, 1);
    h->addWidget(test);
    v->addLayout(h);
    auto *out = new QLabel;
    out->setTextFormat(Qt::PlainText);
    out->setWordWrap(true);
    out->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if (row) {
        v->addWidget(out);
        auto *bottom = new QHBoxLayout;
        enabled = new QCheckBox(trKey("ar_script_enable"));
        enabled->setChecked(rule.value("script_on", true).toBool());
        editor->setEnabled(enabled->isChecked());
        connect(enabled, &QCheckBox::toggled, editor, &QWidget::setEnabled);
        bottom->addWidget(enabled);
        buttons(dialog, bottom);
        v->addLayout(bottom);
    } else {
        out->setObjectName("ArTestOut");
        out->setAlignment(Qt::AlignTop);
        v->addWidget(replyScroll(out), 1);
    }
    const auto id = sessions_.current().id;
    Reply::Engine preview(config_, id, 0, &dialog);
    connect(input, &QLineEdit::returnPressed, test, &QPushButton::click);
    connect(test, &QPushButton::clicked, &dialog, [=, &preview] {
        const auto data = Reply::parseHex(input->text());
        if (data.isEmpty()) {
            out->setText(trKey("ar_test_bad_hex"));
            return;
        }
        if (auto *live = engines_.value(id)) {
            preview.sequence = live->sequence;
            preview.state = live->state;
        } else {
            preview.sequence = sequence_.value(id);
            preview.state = config_.sm.value("init").toString();
        }
        preview.codec = encoding(sessions_.current());
        test->setEnabled(false);
        const bool sm = config_.sm.value("on").toBool();
        const auto state = preview.state.isEmpty() ? trKey("ar_sm_empty") : preview.state;
        preview.preview(data, [=](Reply::Plan plan) {
            test->setEnabled(true);
            QStringList parts, lines;
            for (const auto &data : plan.parts)
                parts.append(data.isEmpty() ? trKey("ar_test_reply_bad") : QString::fromLatin1(data.toHex(' ').toUpper()));
            const auto error = trKey("ar_script_err").replace("{e}", plan.error);
            if (row) {
                out->setText(!plan.error.isEmpty() ? error : parts.isEmpty() ? trKey("ar_script_none") : parts.join(" | "));
                return;
            }
            if (sm)
                lines << trKey("ar_test_state").replace("{s}", state);
            if (plan.index < 0) {
                lines << trKey(plan.skipped ? "ar_test_state_skip" : "ar_test_no_match").replace("{s}", state);
            } else {
                lines << trKey("ar_test_matched").replace("{n}", QString::number(plan.index + 1));
                if (!plan.verified)
                    lines << trKey("ar_test_verify_fail");
                else if (!plan.error.isEmpty())
                    lines << error;
                else if (parts.isEmpty())
                    lines << trKey("ar_test_no_reply");
                for (const auto &part : parts)
                    lines << "→ " + part;
                if (!plan.next.isEmpty() && !plan.parts.value(0).isEmpty())
                    lines << trKey("ar_test_goto").replace("{s}", plan.next);
            }
            out->setText(lines.join('\n'));
        }, editor ? editor->toPlainText() + "\n" : QString());
    });
    if (dialog.exec() && row) {
        rule["script"] = editor->toPlainText().trimmed();
        rule["script_on"] = enabled->isChecked();
        row->setProperty("rule", rule);
        updateRow(row);
        dirty_ = true;
        save_.start();
    }
}
