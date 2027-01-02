/*
 * script_tools.cpp - 脚本库管理、控制台、宏录制和按会话分派的脚本运行。
 *
 * 运行时连接始终由 GUI 线程持有。切换标签只改变可见输出，不迁移在途任务。
 */
#include "ui/script_tools.h"
#include "automation/script_runner.h"
#include "session/session_store.h"
#include "ui/appearance.h"
#include "ui/controls.h"
#include "ui/delete_dialog.h"
#include <QFileDialog>
#include <QInputDialog>
#include <QJsonDocument>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSet>
#include <QSplitter>
#include <QStyle>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace {
constexpr int MaxScripts = 50;
constexpr int MaxChars = 200000;
constexpr int MaxLines = 5000;
constexpr int MaxImport = 5 * 1024 * 1024;
constexpr auto WindowFlags = Qt::Window | Qt::WindowMinimizeButtonHint
    | Qt::WindowMaximizeButtonHint | Qt::WindowCloseButtonHint | Qt::WindowSystemMenuHint
    | Qt::WindowTitleHint;
const QString DefaultCode = QStringLiteral(R"(# CommTool 脚本控制台 —— 点「?」看完整 API
# send/recv/expect/sleep/log/check/hexs

log("开始自检")
send("AT\r\n")
r = expect("OK", timeout=1000)
check(r is not None, "AT 应答 OK")

send(hexs("01 03 00 00 00 01 84 0A"))        # Modbus 读保持寄存器（末两字节是 CRC）
r = expect(hexs("01 03"), timeout=500)
check(r is not None, "Modbus 有响应")

log("完成")
)");

/**
 * limited() - 按 Unicode 码点保留文本开头，避免截断代理对
 * @text: 原始文本
 * @limit: 正整数，最多保留的字符数
 *
 * Return: 限长后的副本。
 */
QString limited(const QString &text, int limit)
{
    if (text.size() <= limit)
        return text;
    auto chars = text.toUcs4();
    return QString::fromUcs4(chars.constData(), qMin<qsizetype>(limit, chars.size()));
}

/**
 * parseLibrary() - 从配置或文件中读取至多 50 个有效脚本条目
 * @data: UTF-8 JSON 数组
 *
 * Return: 保留名称非空的脚本，允许空源码，格式错误时为空。
 */
QJsonArray parseLibrary(const QByteArray &data)
{
    QJsonArray result;
    const auto items = QJsonDocument::fromJson(data).array();
    for (int i = 0; i < items.size() && i < MaxScripts; ++i) {
        const auto item = items[i].toObject();
        const auto name = limited(item["name"].toString().trimmed(), 80);
        if (!name.isEmpty())
            result.append(QJsonObject{{"name", name}, {"code", limited(item["code"].toString(), MaxChars)}});
    }
    return result;
}

/**
 * consoleStyle() - 保留原版输入框、按钮和分隔器样式
 *
 * Return: 含当前配色的 Qt 样式表。
 */
QString consoleStyle()
{
    return uiColor("dialog_style") + toolStyle(R"(
        QPushButton#PlotGhostBtn {background:%1;color:%2;border:1px solid %3;border-radius:6px;
            font-family:'Segoe UI';font-size:12px;padding:3px 12px 5px;}
        QPushButton#PlotGhostBtn:hover {background:%4;}
        QPushButton#PlotPrimaryBtn, QPushButton#PlotDangerBtn {
            background:%5;color:white;border:0px;border-radius:9px;font-family:'Segoe UI';
            font-size:12px;font-weight:600;padding:5px 16px;}
        QPushButton#PlotPrimaryBtn:hover {background:%6;}
        QPushButton#PlotPrimaryBtn:pressed {background:%7;}
        QPushButton#PlotDangerBtn {background:%8;}
        QPushButton#PlotDangerBtn:hover {background:%9;}
        QPushButton#PlotHelpBtn {background:transparent;color:%10;border:1px solid %3;
            border-radius:13px;font-family:'Segoe UI';font-size:13px;font-weight:bold;}
        QPushButton#PlotHelpBtn:hover {background:%4;color:%5;}
        QComboBox#ScScript, QComboBox#ScScript:hover, QComboBox#ScScript:focus, QComboBox#ScScript:on {
            background:%1;color:%2;border:1px solid %3;selection-background-color:%1;selection-color:%2;}
        QPlainTextEdit#ScCode, QPlainTextEdit#ScOut {background:%11;color:%2;
            border:1px solid %3;border-radius:6px;selection-background-color:%5;selection-color:#FFFFFF;}
        QSplitter#ScSplit::handle:vertical {height:5px;background:transparent;}
        QSplitter#ScSplit::handle:vertical:hover {background:%5;}
    )").arg(uiColor("input_bg"), uiColor("text"), uiColor("separator"), uiColor("ghost_hover"),
           uiColor("accent"), uiColor("accent_hover"), uiColor("accent_pressed"), uiColor("danger"),
           uiColor("danger_hover"), uiColor("text_sec"), uiColor("card_bg"));
}
}

ScriptTools::ScriptTools(QWidget *parent, QSettings &settings, SessionStore &sessions)
    : QDialog(parent, WindowFlags), settings_(settings), sessions_(sessions)
{
    setObjectName("ScriptConsoleDialog");
    setMinimumSize(640, 420);
    resize(900, 620);
    connect(&sessions_, &SessionStore::traffic, this, &ScriptTools::traffic);
    connect(&sessions_, &SessionStore::changed, this, &ScriptTools::reconcile);
    connect(&sessions_, &SessionStore::linkUpdated, this, &ScriptTools::reconcile);
    connect(this, &QDialog::finished, this, [this] {
        for (auto *runner : runners_.values())
            runner->stop();
        save();
    });
}

/**
 * build() - 构建脚本管理栏、可拖动编辑和输出区域以及状态栏
 */
void ScriptTools::build()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);
    auto *bar = new QHBoxLayout;
    bar->setSpacing(8);
    root->addLayout(bar);
    bar->addWidget(textLabel("sc_script", ""));
    names_ = new QComboBox;
    names_->setObjectName("ScScript");
    names_->setFocusPolicy(Qt::NoFocus);
    names_->setMinimumWidth(160);
    names_->setFixedHeight(28);
    controls_ << names_;
    bar->addWidget(names_);
    connect(names_, &QComboBox::currentIndexChanged, this, [this](int index) {
        choose(index);
        save();
    });
    const auto button = [this, bar](const QString &key, auto handler) {
        auto *b = command(key, "PlotGhostBtn");
        b->setFixedHeight(25);
        controls_ << b;
        bar->addWidget(b);
        connect(b, &QPushButton::clicked, this, handler);
        return b;
    };
    button("sc_new", [this] { appendScript(trKey("sc_default_name"), DefaultCode); });
    button("sc_rename", &ScriptTools::renameScript);
    button("sc_delete", &ScriptTools::removeScript);
    bar->addSpacing(8);
    button("sc_import", &ScriptTools::importLibrary);
    button("sc_export", &ScriptTools::exportLibrary);
    bar->addStretch();
    record_ = button("sc_rec", &ScriptTools::toggleRecord);
    run_ = command("sc_run", "PlotPrimaryBtn");
    stop_ = command("sc_stop", "PlotDangerBtn");
    for (auto *b : {run_, stop_}) {
        b->setMinimumSize(68, 34);
        bar->addWidget(b);
    }
    connect(run_, &QPushButton::clicked, this, &ScriptTools::run);
    connect(stop_, &QPushButton::clicked, this, [this] {
        if (auto *runner = runners_.value(sessions_.current().id))
            runner->stop();
    });
    help_ = new QPushButton("?");
    help_->setObjectName("PlotHelpBtn");
    help_->setFixedSize(26, 26);
    help_->setCursor(Qt::PointingHandCursor);
    connect(help_, &QPushButton::clicked, this, &ScriptTools::help);
    bar->addWidget(help_);
    auto *split = new QSplitter(Qt::Vertical);
    split->setObjectName("ScSplit");
    split->setChildrenCollapsible(false);
    editor_ = new QPlainTextEdit;
    editor_->setObjectName("ScCode");
    editor_->setFont(monoFont(11));
    editor_->setTabStopDistance(4 * editor_->fontMetrics().horizontalAdvance(' '));
    controls_ << editor_;
    connect(editor_, &QPlainTextEdit::textChanged, this, &ScriptTools::saveText);
    output_ = new QPlainTextEdit;
    output_->setObjectName("ScOut");
    output_->setReadOnly(true);
    output_->setFont(monoFont(11));
    output_->document()->setMaximumBlockCount(MaxLines);
    split->addWidget(editor_);
    split->addWidget(output_);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    split->setSizes({360, 200});
    root->addWidget(split, 1);
    auto *foot = new QHBoxLayout;
    foot->setSpacing(8);
    status_ = new QLabel;
    status_->setObjectName("MsHint");
    status_->setTextFormat(Qt::PlainText);
    foot->addWidget(status_, 1);
    auto *clear = command("sc_clear_out", "PlotGhostBtn");
    clear->setFixedHeight(25);
    foot->addWidget(clear);
    connect(clear, &QPushButton::clicked, this, [this] {
        logs_.remove(sessions_.current().id);
        output_->clear();
    });
    root->addLayout(foot);
    reloadConfig();
}

void ScriptTools::showDialog()
{
    if (!editor_)
        build();
    if (parentWidget()->testAttribute(Qt::WA_DontShowOnScreen))
        setAttribute(Qt::WA_DontShowOnScreen);
    refresh();
    show();
    raise();
    activateWindow();
    editor_->setFocus();
}

void ScriptTools::refresh()
{
    if (!editor_)
        return;
    setWindowTitle(trKey("sc_title"));
    for (auto *button : findChildren<QPushButton *>()) {
        const auto key = button->property("ui_key").toString();
        if (!key.isEmpty())
            button->setText(trKey(key));
    }
    for (auto *label : findChildren<QLabel *>())
        if (label->property("ui_key") == "sc_script")
            label->setText(trKey("sc_script"));
    help_->setToolTip(tipHtml(trKey("sc_help_btn")));
    const auto style = consoleStyle();
    if (styleSheet() != style) {
        setStyleSheet(style);
        appearance().styleCombos(this);
    }
    sync();
}

/**
 * help() - 展示可复制的原版 API 说明
 */
void ScriptTools::help()
{
    QDialog dialog(this, WindowFlags);
    dialog.setWindowTitle(trKey("sc_help_title"));
    dialog.resize(760, 560);
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(8);
    auto *text = new QLabel(trKey("sc_help"));
    text->setWordWrap(true);
    text->setTextFormat(Qt::RichText);
    text->setAlignment(Qt::AlignTop);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *scroll = new QScrollArea;
    scroll->setWidget(text);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setStyleSheet("QScrollArea{background:transparent;border:1px solid "
                          + uiColor("separator") + ";border-radius:6px;}");
    layout->addWidget(scroll, 1);
    auto *close = new QPushButton(uiLanguage() == "zh" ? "关闭" : uiLanguage() == "zh_tw" ? "關閉" : "Close");
    close->setObjectName("PlotGhostBtn");
    layout->addWidget(close, 0, Qt::AlignRight);
    connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.exec();
}

void ScriptTools::reloadConfig()
{
    if (!editor_)
        return;
    scripts_ = parseLibrary(settings_.value("script_lib").toString().toUtf8());
    if (scripts_.isEmpty())
        scripts_.append(QJsonObject{{"name", trKey("sc_default_name")}, {"code", DefaultCode}});
    /* 老配置可能含同名脚本。保留首次出现的原名，避免生成的后缀占用后面的已有名称。 */
    QSet<QString> reserved, seen;
    for (const auto &entry : std::as_const(scripts_))
        reserved.insert(entry.toObject()["name"].toString());
    for (int i = 0; i < scripts_.size(); ++i) {
        auto entry = scripts_.at(i).toObject();
        const auto base = entry["name"].toString();
        if (seen.contains(base)) {
            int n = 2;
            QString candidate;
            do {
                const auto suffix = " " + QString::number(n++);
                candidate = limited(base, 80 - suffix.size()) + suffix;
            } while (reserved.contains(candidate));
            entry["name"] = candidate;
            reserved.insert(candidate);
            scripts_[i] = entry;
        }
        seen.insert(base);
    }
    const auto name = settings_.value("script_active").toString();
    int index = 0;
    for (int i = 0; i < scripts_.size(); ++i)
        if (scripts_[i].toObject().value("name").toString() == name) {
            index = i;
            break;
        }
    choose(index);
}

/**
 * save() - 将脚本库和选中名称保存至当前配置副本
 */
void ScriptTools::save()
{
    if (scripts_.isEmpty())
        return;
    settings_.setValue("script_lib", QString::fromUtf8(QJsonDocument(scripts_).toJson(QJsonDocument::Compact)));
    settings_.setValue("script_active", names_->currentText());
}

/**
 * choose() - 同步下拉列表和编辑区，不触发递归保存
 * @index: 从零起的脚本下标
 */
void ScriptTools::choose(int index)
{
    if (index < 0 || index >= scripts_.size())
        return;
    QSignalBlocker names(names_), code(editor_);
    active_ = index;
    warned_ = false;
    names_->clear();
    for (const auto &item : std::as_const(scripts_))
        names_->addItem(item.toObject()["name"].toString());
    names_->setCurrentIndex(index);
    editor_->setPlainText(scripts_[index].toObject()["code"].toString());
}

/**
 * saveText() - 编辑时同步执行长度限制，避免显示和持久化的源码不一致
 */
void ScriptTools::saveText()
{
    const auto raw = editor_->toPlainText();
    const auto code = limited(raw, MaxChars);
    if (code != raw) {
        QSignalBlocker block(editor_);
        editor_->setPlainText(code);
        editor_->moveCursor(QTextCursor::End);
        if (!warned_)
            notice(trKey("sc_code_too_long").replace("{n}", QString::number(MaxChars)));
    }
    warned_ = code != raw;
    scripts_[active_] = QJsonObject{{"name", names_->currentText()}, {"code", code}};
    save();
}

/**
 * uniqueName() - 为同名条目加空格和数字后缀
 * @base: 非空名称
 *
 * Return: 最长 80 字符的可用名称。
 */
QString ScriptTools::uniqueName(const QString &base) const
{
    QString name = limited(base, 80);
    int n = 2;
    while (names_->findText(name) >= 0) {
        const auto suffix = " " + QString::number(n++);
        name = limited(base, 80 - suffix.size()) + suffix;
    }
    return name;
}

/**
 * appendScript() - 新建并选中一个脚本，不自动执行
 * @name: 初始名称
 * @code: 已限长源码
 */
void ScriptTools::appendScript(const QString &name, const QString &code)
{
    if (scripts_.size() >= MaxScripts)
        return notice(trKey("sc_max").replace("{n}", QString::number(MaxScripts)));
    scripts_.append(QJsonObject{{"name", uniqueName(name)}, {"code", code}});
    choose(scripts_.size() - 1);
    save();
}

/**
 * renameScript() - 重命名当前脚本，取消时保留原值
 */
void ScriptTools::renameScript()
{
    bool ok = false;
    const auto value = limited(QInputDialog::getText(this, trKey("sc_rename"), trKey("sc_name_prompt"),
                                                     QLineEdit::Normal, names_->currentText(), &ok).trimmed(), 80);
    if (ok && !value.isEmpty() && value != names_->currentText()) {
        names_->setItemText(active_, uniqueName(value));
        saveText();
    }
}

/**
 * removeScript() - 确认后删除选中脚本，保留至少一个条目
 */
void ScriptTools::removeScript()
{
    if (scripts_.size() <= 1)
        return notice(trKey("sc_keep_one"));
    const auto message = trKey("sc_delete_warn").replace("{name}", names_->currentText());
    if (!confirmDeletion(this, trKey("sc_delete"), message, trKey("sc_delete")))
        return;
    scripts_.removeAt(active_);
    choose(qMax(0, active_ - 1));
    save();
}

/**
 * importLibrary() - 只在文件校验和显式授权后合并脚本，默认拒绝
 */
void ScriptTools::importLibrary()
{
    const auto path = QFileDialog::getOpenFileName(this, trKey("sc_import"), {}, "JSON (*.json);;All Files (*)");
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return notice(trKey("err_open_failed").replace("{e}", file.errorString()));
    const auto data = file.read(MaxImport + 1);
    const auto items = data.size() > MaxImport ? QJsonArray{} : parseLibrary(data);
    if (items.isEmpty())
        return notice(trKey("sc_import_bad"));
    const auto warning = trKey("sc_import_warn").replace("{n}", QString::number(items.size()));
    if (QMessageBox::question(this, trKey("sc_import_title"), warning, QMessageBox::Yes | QMessageBox::No,
                              QMessageBox::No) != QMessageBox::Yes)
        return;
    int added = 0;
    const QSignalBlocker block(names_);
    for (const auto &item : items) {
        if (scripts_.size() >= MaxScripts)
            break;
        auto script = item.toObject();
        script["name"] = uniqueName(script["name"].toString());
        names_->addItem(script["name"].toString());
        scripts_.append(script);
        ++added;
    }
    if (added) {
        choose(scripts_.size() - 1);
        save();
    }
    if (added < items.size())
        notice(trKey("sc_import_partial").replace("{n}", QString::number(added))
                   .replace("{skipped}", QString::number(items.size() - added))
                   .replace("{max}", QString::number(MaxScripts)));
}

/**
 * exportLibrary() - 以 UTF-8 JSON 原子写入当前脚本库
 */
void ScriptTools::exportLibrary()
{
    const auto path = QFileDialog::getSaveFileName(this, trKey("sc_export"), "commtool_scripts.json",
                                                    "JSON (*.json);;All Files (*)");
    if (path.isEmpty())
        return;
    QSaveFile file(path);
    const auto data = QJsonDocument(scripts_).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        return notice(trKey("err_save_failed").replace("{e}", file.errorString()));
    notice(trKey("saved_to").replace("{path}", path), false);
}

bool ScriptTools::running() const
{
    return running(sessions_.current().id);
}

bool ScriptTools::running(const QString &id) const
{
    return runners_.contains(id);
}

bool ScriptTools::recording(const QString &id) const
{
    const auto it = recordings_.constFind(id);
    return it != recordings_.cend() && it->clock.isValid();
}

/**
 * run() - 认领当前会话后启动一个独立进程，结束信号只清理原任务
 */
void ScriptTools::run()
{
    const auto id = sessions_.current().id;
    if (running() || recording(id))
        return;
    const auto code = editor_->toPlainText();
    const auto error = !sessions_.current().open ? trKey("net_not_open")
        : code.trimmed().isEmpty() ? trKey("sc_code_empty") : sessions_.claimTask(id, "script");
    if (!error.isEmpty()) {
        notice(error);
        append(id, "✕ " + error);
        QMessageBox::warning(this, trKey("sc_title"), error);
        return;
    }
    auto *runner = new ScriptRunner(sessions_, this);
    runners_.insert(id, runner);
    logs_.remove(id);
    output_->clear();
    append(id, trKey("sc_started"));
    connect(runner, &ScriptRunner::output, this, [this, id](const QString &line) { append(id, line); });
    connect(runner, &ScriptRunner::finished, this,
            [this, id, runner](const QString &result, int passed, int failed) {
        if (runners_.value(id) != runner)
            return;
        runners_.remove(id);
        const QString key = result == "stopped" ? "sc_done_stopped"
            : result == "checks" ? "sc_done_fail" : result == "ok" ? "sc_done_ok" : "sc_done_error";
        append(id, trKey(key).replace("{ok}", QString::number(passed))
                              .replace("{fail}", QString::number(failed)));
        sessions_.releaseTask(id, "script");
        sync();
        emit stateChanged();
    });
    sync();
    emit stateChanged();
    if (runner->valid())
        runner->start(code);
    else
        runner->stop();
}

/**
 * reconcile() - 连接断开或标签移除时取消旧任务，标签切换时同步日志
 */
void ScriptTools::reconcile()
{
    if (!editor_)
        return;
    for (auto *runner : runners_.values())
        if (!runner->valid())
            runner->stop();
    QSet<QString> live;
    for (int i = 0; i < sessions_.count(); ++i)
        live.insert(sessions_.at(i).id);
    for (const auto &id : logs_.keys())
        if (!live.contains(id))
            logs_.remove(id);
    for (const auto &id : recordings_.keys()) {
        if (!live.contains(id)) {
            recordings_.remove(id);
            sessions_.releaseTask(id, "macro");
        }
    }
    if (visibleId_ != sessions_.current().id)
        sync();
}

/**
 * sync() - 按当前会话恢复输出、运行控件及录制状态
 */
void ScriptTools::sync()
{
    if (!editor_)
        return;
    const auto id = sessions_.current().id;
    if (visibleId_ != id) {
        visibleId_ = id;
        output_->setPlainText(logs_.value(id).join('\n'));
        output_->verticalScrollBar()->setValue(output_->verticalScrollBar()->maximum());
    }
    const bool active = running(id);
    const bool rec = recording(id);
    for (auto *control : controls_)
        control->setEnabled(!active);
    run_->setVisible(!active);
    stop_->setVisible(active);
    run_->setEnabled(!rec);
    record_->setText(trKey(rec ? "sc_rec_stop" : "sc_rec"));
    const QString name = rec ? "PlotDangerBtn" : "PlotGhostBtn";
    if (name != record_->objectName()) {
        record_->setObjectName(name);
        record_->setFixedHeight(rec ? 26 : 25);
        record_->style()->unpolish(record_);
        record_->style()->polish(record_);
    }
    notice(trKey(rec ? "sc_rec_running" : active ? "sc_running" : "sc_hint"), false);
}

/**
 * append() - 写入会话日志，只有前台会话会追加到可见编辑器
 * @id: 运行任务所属会话
 * @line: 收到的一条日志
 */
void ScriptTools::append(const QString &id, const QString &line)
{
    auto &lines = logs_[id];
    lines << line.split('\n');
    while (lines.size() > MaxLines)
        lines.removeFirst();
    if (id == visibleId_) {
        output_->appendPlainText(line);
        output_->verticalScrollBar()->setValue(output_->verticalScrollBar()->maximum());
    }
}

/**
 * notice() - 在控制台底栏显示提示
 * @message: 已翻译的正文
 * @error: 错误时使用主题危险色
 */
void ScriptTools::notice(const QString &message, bool error)
{
    status_->setText(message);
    status_->setStyleSheet(error ? "color:" + uiColor("danger") + ";font-weight:600;" : "");
}

/**
 * traffic() - 只将当前任务拥有的原始收流发给脚本，宏只采集实际成功收发
 * @index: 会话表当前下标
 * @tx: 发送为真，接收为假
 * @data: 已记账的原始字节
 */
void ScriptTools::traffic(int index, bool tx, const QByteArray &data)
{
    if ((recordings_.isEmpty() && runners_.isEmpty()) || data.isEmpty())
        return;
    const auto &session = sessions_.at(index);
    if (!tx) {
        if (auto *runner = runners_.value(session.id))
            runner->feed(data);
    }
    if (!recording(session.id)
        || (tx && (session.frames.isEmpty() || !session.frames.constLast().recordMacro)))
        return;
    auto &macro = recordings_[session.id];
    if (macro.events.size() >= 2000) {
        macro.truncated = true;
        return;
    }
    macro.events.append(Event{macro.clock.elapsed(), tx, data.left(4096)});
}

/**
 * toggleRecord() - 开始手动收发录制，或停止并将已有记录存入脚本库
 */
void ScriptTools::toggleRecord()
{
    const auto id = sessions_.current().id;
    if (running(id))
        return;
    if (recording(id)) {
        recordings_[id].clock.invalidate();
        sessions_.releaseTask(id, "macro");
        sync();
        emit stateChanged();
        saveRecording(id);
        return;
    }
    if (recordings_.contains(id))
        return saveRecording(id);
    if (scripts_.size() >= MaxScripts)
        return notice(trKey("sc_max").replace("{n}", QString::number(MaxScripts)));
    const auto error = sessions_.claimTask(id, "macro");
    if (!error.isEmpty())
        return notice(error);
    recordings_[id].clock.start();
    sync();
    emit stateChanged();
    notice(trKey("sc_rec_started"), false);
}

/**
 * saveRecording() - 仅在库有空间时消费录制结果，满时保留供重试
 * @id: 录制归属会话
 */
void ScriptTools::saveRecording(const QString &id)
{
    if (recordings_[id].events.isEmpty()) {
        recordings_.remove(id);
        return notice(trKey("sc_rec_empty"));
    }
    if (scripts_.size() >= MaxScripts)
        return notice(trKey("sc_rec_full").replace("{n}", QString::number(MaxScripts)));
    const auto macro = recordings_.take(id);
    int tx = 0;
    for (const auto &event : macro.events)
        tx += event.tx;
    appendScript(trKey("sc_rec_name"), generate(macro));
    notice(trKey("sc_rec_done").replace("{name}", names_->currentText())
               .replace("{tx}", QString::number(tx))
               .replace("{rx}", QString::number(macro.events.size() - tx)), false);
}

namespace {
/**
 * literal() - 生成可回放的 Python 字面量，非打印字节用 hexs 表示
 * @data: 录制的非空字节块
 *
 * Return: 已转义的脚本表达式。
 */
QString literal(const QByteArray &data)
{
    for (uchar c : data)
        if ((c < 32 || c >= 127) && c != 9 && c != 10 && c != 13)
            return "hexs(\"" + QString::fromLatin1(data.toHex(' ').toUpper()) + "\")";
    return "\"" + QString::fromLatin1(data).replace("\\", "\\\\").replace("\"", "\\\"")
        .replace("\r", "\\r").replace("\n", "\\n").replace("\t", "\\t") + "\"";
}

/**
 * eventLabel() - 生成单行 check 标签或未配对接收的注释内容
 * @data: 接收字节
 * @limit: 截取的字符数
 *
 * Return: 不含双引号和反斜线的标签。
 */
QString eventLabel(const QByteArray &data, int limit)
{
    const QByteArray padding(" \t\r\n");
    qsizetype first = 0, end = data.size();
    while (first < end && padding.contains(data.at(first)))
        ++first;
    while (first < end && padding.contains(data.at(end - 1)))
        --end;
    auto text = data.mid(first, end - first);
    if (text.isEmpty() || std::any_of(text.cbegin(), text.cend(), [](uchar c) { return c < 32 || c >= 127; }))
        text = data.toHex(' ').toUpper();
    return QString::fromLatin1(text.left(limit)).remove('\\').replace('"', '\'');
}
}

/**
 * generate() - 将收发间隔与对应回包转换为 Python 脚本
 * @macro: 已停止的录制内容
 *
 * Return: 按整行限制到脚本库上限的完整代码。
 */
QString ScriptTools::generate(const Recording &macro) const
{
    QStringList lines{"# 由「宏录制」自动生成 —— 录制期间的手动收发已翻译成脚本",
                      "# 可自行调整 timeout / 增删 check；API 见「?」", ""};
    qint64 previous = -1;
    const auto &events = macro.events;
    for (int i = 0; i < events.size();) {
        const auto &event = events[i++];
        if (!event.tx) {
            lines << "# 收到(无对应发送): " + eventLabel(event.data, 48);
            previous = event.ms;
            continue;
        }
        if (previous >= 0 && event.ms - previous >= 50)
            lines << QString("sleep(%1)").arg(event.ms - previous);
        lines << "send(" + literal(event.data) + ")";
        previous = event.ms;
        QByteArray rx;
        while (i < events.size() && !events[i].tx) {
            previous = events[i].ms;
            rx += events[i++].data;
        }
        if (!rx.isEmpty()) {
            const auto timeout = qMax<qint64>(200, ((previous - event.ms) * 3 / 100 + 1) * 100);
            lines << "r = expect(" + literal(rx.left(32)) + ", timeout=" + QString::number(timeout) + ")"
                  << "check(r is not None, \"" + eventLabel(rx, 24) + "\")";
        }
    }
    if (macro.truncated)
        lines << "" << "# ⚠ 录制事件超过上限，后续操作未录入";
    auto code = lines.join('\n') + '\n';
    if (code.size() > MaxChars) {
        const QString marker = "# ⚠ 生成脚本超过脚本库上限，后续操作未保存\n";
        code.truncate(code.lastIndexOf('\n', MaxChars - marker.size() - 1) + 1);
        code += marker;
    }
    return code;
}

void ScriptTools::stopAll()
{
    for (auto *runner : runners_.values())
        runner->stop();
    for (const auto &id : recordings_.keys()) {
        if (recording(id)) {
            recordings_[id].clock.invalidate();
            sessions_.releaseTask(id, "macro");
            saveRecording(id);
        }
    }
    sync();
    emit stateChanged();
}
