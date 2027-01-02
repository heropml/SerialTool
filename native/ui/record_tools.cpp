/*
 * record_tools.cpp - 在窗口线程录制原始流、定时回放与比较录制。
 *
 * 每个会话独立保留采集内容和播放进度，连接代次变化时终止当前任务。
 */
#include "ui/export_target.h"
#include "ui/record_tools.h"
#include "ui/task_guard.h"
#include "record/record_pcap.h"
#include "session/session_store.h"
#include "ui/appearance.h"
#include "ui/controls.h"
#include <QCheckBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QHeaderView>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QScrollArea>
#include <QSettings>
#include <QStyle>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <chrono>
#include <cmath>

namespace {
constexpr auto flags = Qt::Window | Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint
                       | Qt::WindowCloseButtonHint | Qt::WindowSystemMenuHint | Qt::WindowTitleHint;
const QString recordingFilter = QStringLiteral("CommTool 录制 (*.ctrec);;All Files (*)");

/**
 * label() - 填写计数及时间模板
 * @key: 翻译键
 * @n: 非负记录数
 * @seconds: 持续时间，秒
 *
 * Return: 本地化文字，时长保留一位小数。
 */
QString label(const QString &key, qsizetype n, double seconds = 0)
{
    return trKey(key).replace("{n}", QString::number(n))
                     .replace("{sec}", QString::number(seconds, 'f', 1));
}

/**
 * rowLayout() - 加入一行等间隔操作控件
 * @root: 接管行布局的纵向布局
 *
 * Return: 间距八个逻辑像素的行布局。
 */
QHBoxLayout *rowLayout(QVBoxLayout *root)
{
    auto *row = new QHBoxLayout;
    row->setSpacing(8);
    root->addLayout(row);
    return row;
}

/**
 * helpWindow() - 打开当前工具的主题化说明
 * @parent: 调用窗口
 * @prefix: rr 或 rd
 */
void helpWindow(QDialog *parent, const QString &prefix)
{
    QDialog dlg(parent, flags);
    dlg.setWindowTitle(trKey(prefix + "_help_title"));
    dlg.resize(720, prefix == "rr" ? 480 : 460);
    auto *root = new QVBoxLayout(&dlg);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(8);
    auto *text = new QLabel(trKey(prefix + "_help"));
    text->setWordWrap(true);
    text->setTextFormat(Qt::RichText);
    text->setAlignment(Qt::AlignTop);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *scroll = new QScrollArea;
    scroll->setWidget(text);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    root->addWidget(scroll, 1);
    auto *close = command("dlg_close", "PlotGhostBtn");
    QObject::connect(close, &QPushButton::clicked, &dlg, &QDialog::accept);
    root->addWidget(close, 0, Qt::AlignRight);
    dlg.setStyleSheet(toolStyle(QStringLiteral("QDialog{background:%1;}QLabel{color:%2;background:transparent;"
        "font:12px 'Segoe UI';}QScrollArea{background:transparent;border:1px solid %3;border-radius:6px;}"
        "QScrollArea > QWidget > QWidget{background:transparent;}"
        "QPushButton#PlotGhostBtn{font:12px 'Segoe UI';padding:5px 16px;}"))
        .arg(uiColor("window_bg"), uiColor("text"), uiColor("separator")));
    dlg.exec();
}

/**
 * styleDialog() - 同步两个工具窗共用的语言和配色
 * @dialog: 已创建控件的工具窗
 * @diff: 比较窗口为真
 */
void styleDialog(QDialog *dialog, bool diff)
{
    const auto title = trKey(diff ? "rd_title" : "rr_title");
    dialog->setWindowTitle(title);
    for (auto *button : dialog->findChildren<QAbstractButton *>())
        if (button->property("ui_key").isValid())
            button->setText(trKey(button->property("ui_key").toString()));
    for (auto *text : dialog->findChildren<QLabel *>())
        if (text->property("ui_key").isValid())
            text->setText(trKey(text->property("ui_key").toString()));
    auto style = uiColor("dialog_style") + toolStyle(QStringLiteral(R"(
        QPushButton#PlotGhostBtn {background:%1;color:%2;border:1px solid %3;border-radius:6px;
            font-family:'Segoe UI';font-size:12px;padding:4px 12px;}
        QPushButton#PlotGhostBtn:hover {background:%4;}
        QPushButton#PlotPrimaryBtn, QPushButton#PlotDangerBtn {background:%5;color:white;border:0;
            border-radius:6px;font-family:'Segoe UI';font-size:12px;font-weight:700;padding:4px 16px;}
        QPushButton#PlotPrimaryBtn:hover {background:%6;}
        QPushButton#PlotDangerBtn {background:%7;}
        QPushButton#PlotDangerBtn:hover {background:%8;}
        QPushButton#PlotHelpBtn {background:transparent;color:%9;border:1px solid %3;
            border-radius:13px;font-family:'Segoe UI';font-size:13px;font-weight:bold;}
        QPushButton#PlotHelpBtn:hover {background:%4;color:%5;}
        QPlainTextEdit#RrInfo, QTableWidget#DiffTable {background:%10;color:%2;
            border:1px solid %3;border-radius:6px;}
        QProgressBar#RrBar {background:%1;border:1px solid %3;border-radius:6px;height:16px;
            text-align:center;font-family:'Segoe UI';font-size:10px;color:%2;}
        QProgressBar#RrBar::chunk {background:%5;border-radius:5px;}
        QTableWidget#DiffTable {gridline-color:%3;alternate-background-color:%1;}
        QTableWidget#DiffTable::item:selected {background:%5;color:white;}
        QHeaderView::section {background:%1;color:%9;border:0;border-bottom:1px solid %3;
            padding:4px 8px;font-family:'Segoe UI';font-size:11px;}
    )")).arg(uiColor("input_bg"), uiColor("text"), uiColor("separator"), uiColor("ghost_hover"),
            uiColor("accent"), uiColor("accent_hover"), uiColor("danger"), uiColor("danger_hover"),
            uiColor("text_sec"), uiColor("card_bg"));
    if (diff)
        style += QStringLiteral("QPushButton#PlotGhostBtn:disabled{color:%1;}"
             "QPushButton#PlotPrimaryBtn:disabled{background:%2;color:%1;}")
             .arg(uiColor("text_sec"), uiColor("input_bg"));
#ifdef Q_OS_WIN
    style += "QPushButton#PlotGhostBtn{padding:3px 12px 4px 12px;}"
             "QLabel#MsHint{margin-top:-1px;margin-bottom:-1px;}";
#endif
    if (style != dialog->styleSheet()) {
        dialog->setStyleSheet(style);
        appearance().styleCombos(dialog);
    }
}

/**
 * signedTime() - 用显式正负号显示时间差
 * @delta: 偏差秒数
 *
 * Return: 三位小数字符串。
 */
QString signedTime(double delta)
{
    return (delta < 0 ? "" : "+") + QString::number(delta, 'f', 3);
}

/**
 * targetName() - 确认将要驱动的实际目标
 * @s: 发送所用的会话
 *
 * Return: 包含协议名和目标的字符串，不可发送时为空。
 */
QString targetName(const SessionData &s)
{
    if (!s.open)
        return {};
    if (s.protocol == "TCP Server") {
        if (s.target.isEmpty() || s.target == "__all__" || !s.peers.contains(s.target))
            return {};
        return s.protocol + " " + s.endpoint + " → " + s.target;
    }
    if (s.protocol == "UDP") {
        if (s.fields.value("net_use_remote").toBool())
            return s.protocol + " " + s.fields.value("net_remote_ip").toString() + ":"
                   + s.fields.value("net_remote_port").toString();
        return s.peers.isEmpty() ? QString() : s.protocol + " " + s.peers.last();
    }
    return (s.protocol + " " + s.endpoint).trimmed();
}
}

/**
 * struct RecordTools::Run - 一个会话持有的录制和回放状态
 * @capture: 已载入或正在采集的数据
 * @file: 来源文件名，空串表示本次录制
 * @task: recording、replay 或空闲
 * @generation: 绑定的连接代次
 * @indices: 方向筛选后可派发的事件下标
 * @target: 经确认的实发目标
 * @clock: 本次录制开始或继续播放以来的单调时钟
 * @wallStart: 开始录制时的 Unix 秒，仅采样一次
 * @steadyStart: 录制开始对应的驱动单调时刻，纳秒
 * @offset: 时钟起点对应的媒体秒数
 * @speed: 速度倍率，最快为 1000
 * @index: 已派发的条数
 * @failures: 发送失败累计数
 * @consecutive: 连续失败数
 * @paused: 是否暂停
 * @loop: 是否循环
 * @drive: 是否实发 TX
 * @waiting: 是否仍在等候前一任务的静默期
 */
struct RecordTools::Run {
    Record::Capture capture;
    QString file, task;
    quint64 generation = 0;
    QList<int> indices;
    QString target;
    QElapsedTimer clock;
    double wallStart = 0;
    qint64 steadyStart = 0;
    double offset = 0, speed = 1;
    int index = 0, failures = 0, consecutive = 0;
    bool paused = false, loop = false, drive = false, waiting = false;
};

RecordTools::RecordTools(QWidget *parent, QSettings &settings, SessionStore &sessions)
    : QObject(parent), sessions_(sessions),
      indexPath_(QFileInfo(settings.fileName()).absoluteDir().filePath("session-catalog.json"))
{
    connect(&sessions_, &SessionStore::traffic, this, [this](int index, bool tx, const QByteArray &data,
                                                            const QStringList &recipients) {
        const auto &s = sessions_.at(index);
        const auto run = runs_.value(s.id);
        if (!run || run->task != "recording" || run->generation != s.generation || s.frames.isEmpty())
            return;
        const auto &frame = s.frames.constLast();
        /* RX 保留驱动采样时刻，避免跨线程排队使接收与发送顺序颠倒。 */
        const qint64 elapsed = !tx && s.lastReadNs >= 0 ? s.lastReadNs - run->steadyStart
                                                        : run->clock.nsecsElapsed();
        run->capture.append(run->wallStart + elapsed * 1.e-9, tx, data, frame.peer, recipients);
        if (run->capture.truncated) {
            finish(s.id);
            emit notice(uiLanguage() == "en" ? "Recording limit reached (200000)"
                : uiLanguage() == "zh_tw" ? "已達錄製上限（200000 條）" : "已达录制上限（200000 条）");
        }
    });
    auto reconcile = [this] {
        for (const auto &id : runs_.keys()) {
            const int i = locate(id);
            const auto run = runs_.value(id);
            if (i < 0 || !sessions_.at(i).open || sessions_.at(i).generation != run->generation)
                finish(id);
            if (i < 0)
                runs_.remove(id);
        }
        sync();
    };
    connect(&sessions_, &SessionStore::changed, this, reconcile);
    connect(&sessions_, &SessionStore::linkUpdated, this, reconcile);
    timer_.setInterval(20);
    connect(&timer_, &QTimer::timeout, this, [this] {
        timer_.stop();
        for (const auto &id : runs_.keys()) {
            dispatch(id, false);
            const auto run = runs_.value(id);
            if (run && run->task == "replay" && !run->paused)
                timer_.start();
        }
    });
    statsTimer_.setInterval(1000);
    connect(&statsTimer_, &QTimer::timeout, this, &RecordTools::updateStats);
}

/**
 * locate() - 在派发之前按稳定标识重新查找标签
 * @id: 会话标识
 *
 * Return: 标签下标，已移除时为 -1。
 */
int RecordTools::locate(const QString &id) const
{
    for (int i = 0; i < sessions_.count(); ++i)
        if (sessions_.at(i).id == id)
            return i;
    return -1;
}

/**
 * current() - 延迟创建当前标签的录制状态
 *
 * Return: 跨信号调用仍然有效的共享引用。
 */
std::shared_ptr<RecordTools::Run> RecordTools::current()
{
    auto &run = runs_[sessions_.current().id];
    if (!run)
        run = std::make_shared<Run>();
    return run;
}

bool RecordTools::recording() const
{
    const auto run = runs_.value(sessions_.current().id);
    return run && run->task == "recording";
}

bool RecordTools::replaying() const
{
    const auto run = runs_.value(sessions_.current().id);
    return run && run->task == "replay";
}

void RecordTools::showDialog()
{
    if (!dialog_)
        build();
    refresh();
    history();
    dialog_->show();
    dialog_->raise();
    dialog_->activateWindow();
}

void RecordTools::showDiff()
{
    if (!diff_)
        buildDiff();
    refresh();
    diff_->show();
    diff_->raise();
    diff_->activateWindow();
}

/**
 * build() - 按原版顺序创建录制、回放和进度区
 */
void RecordTools::build()
{
    auto *dlg = dialog_ = new QDialog(qobject_cast<QWidget *>(parent()), flags);
    dlg->setObjectName("RecReplayDialog");
    dlg->setMinimumSize(560, 380);
    dlg->resize(760, 480);
    auto *root = new QVBoxLayout(dlg);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);
    auto *row = rowLayout(root);
    row->addWidget(textLabel("rr_record", ""));
    row->addWidget(rec_ = command("rr_rec", "PlotGhostBtn"));
    row->addWidget(stat_ = new QLabel, 1);
    stat_->setObjectName("MsHint");
    row->addWidget(save_ = command("rr_save", "PlotGhostBtn"));
    row->addWidget(pcap_ = command("rr_export_pcap", "PlotGhostBtn"));

    row = rowLayout(root);
    row->addWidget(textLabel("rr_replay", ""));
    row->addWidget(load_ = command("rr_load", "PlotGhostBtn"));
    row->addWidget(recent_ = new QComboBox);
    recent_->setMinimumWidth(150);
    row->addWidget(textLabel("rr_speed", ""));
    row->addWidget(speed_ = new QComboBox);
    speed_->setFocusPolicy(Qt::NoFocus);
    speed_->setFixedHeight(28);
    for (double speed : {0.5, 1., 2., 5., 1000.})
        speed_->addItem(QString::number(speed) + "x", speed);
    speed_->setCurrentIndex(1);
    row->addWidget(loop_ = new QCheckBox);
    row->addWidget(pause_ = command("rr_pause", "PlotGhostBtn"));
    row->addWidget(step_ = command("rr_step", "PlotGhostBtn"));
    row->addWidget(position_ = new QLineEdit("0"));
    position_->setFixedWidth(64);
    row->addWidget(seek_ = command("rr_seek", "PlotGhostBtn"));
    for (auto *button : {pause_, step_, seek_})
        button->setFixedHeight(28);
    row->addWidget(include_ = new QCheckBox);
    row->addWidget(drive_ = new QCheckBox);
    row->addStretch(1);
    row->addWidget(play_ = command("rr_play", "PlotPrimaryBtn"));
    row->addWidget(stop_ = command("rr_stop", "PlotDangerBtn"));
    for (auto *button : {play_, stop_})
        button->setMinimumSize(68, 34);
    stop_->hide();
    row->addWidget(help_ = command("?", "PlotHelpBtn"));
    help_->setFixedSize(26, 26);

    root->addWidget(progress_ = new QProgressBar);
    progress_->setObjectName("RrBar");
    progress_->setRange(0, 100);
    root->addWidget(log_ = new QPlainTextEdit, 1);
    log_->setObjectName("RrInfo");
    log_->setReadOnly(true);
    log_->setFont(monoFont(11));
    log_->setMaximumBlockCount(2000);
    auto *hint = textLabel("rr_hint", "MsHint");
    hint->setWordWrap(true);
    root->addWidget(hint);

    connect(dlg, &QDialog::finished, this, &RecordTools::stopAll);
    connect(rec_, &QPushButton::clicked, this, &RecordTools::toggleRecord);
    connect(save_, &QPushButton::clicked, this, [this] { save(false); });
    connect(pcap_, &QPushButton::clicked, this, [this] { save(true); });
    connect(load_, &QPushButton::clicked, this, [this] {
        load(QFileDialog::getOpenFileName(dialog_, trKey("rr_load"), {}, recordingFilter));
    });
    connect(recent_, &QComboBox::activated, this, [this] { load(recent_->currentData().toString()); });
    connect(drive_, &QCheckBox::toggled, this, [this](bool drive) {
        if (drive)
            include_->setChecked(false);
        sync();
    });
    connect(play_, &QPushButton::clicked, this, &RecordTools::startReplay);
    connect(stop_, &QPushButton::clicked, this, [this] { finish(sessions_.current().id); });
    connect(pause_, &QPushButton::clicked, this, &RecordTools::pause);
    connect(step_, &QPushButton::clicked, this, [this] { dispatch(sessions_.current().id, true); });
    connect(seek_, &QPushButton::clicked, this, &RecordTools::seek);
    connect(help_, &QPushButton::clicked, this, [this] { helpWindow(dialog_, "rr"); });
}

void RecordTools::refresh()
{
    if (dialog_) {
        styleDialog(dialog_, false);
        loop_->setText(trKey("rr_loop"));
        include_->setText(trKey("rr_include_tx"));
        drive_->setText(trKey("rr_drive_tx"));
        drive_->setToolTip(tipHtml(trKey("rr_drive_tx_tip")));
        pcap_->setToolTip(tipHtml(trKey("rr_export_pcap_tip")));
        help_->setToolTip(tipHtml(trKey("rr_help_btn")));
        position_->setPlaceholderText(trKey("rr_seek_ph"));
        speed_->setItemText(4, trKey("rr_speed_max"));
        recent_->setItemText(0, trKey("rr_recent"));
        sync();
    }
    if (diff_) {
        styleDialog(diff_, true);
        onlyDiff_->setText(trKey("rd_only_diff"));
        diffHelp_->setToolTip(tipHtml(trKey("rd_help_btn")));
        table_->setHorizontalHeaderLabels({trKey("rd_col_kind"), trKey("rd_col_ia"), trKey("rd_col_ib"),
                                           trKey("rd_col_dt"), trKey("rd_col_a"), trKey("rd_col_b")});
        for (int side : {0, 1}) {
            const auto &path = files_[side];
            names_[side]->setText(path.isEmpty() ? trKey("rd_none")
                : label("rd_loaded", result_.source[side].events.size()).replace("{f}", QFileInfo(path).fileName()));
            names_[side]->setToolTip(tipHtml(path));
        }
        fill();
    }
}

/**
 * sync() - 依据当前标签的任务更换按钮和进度
 */
void RecordTools::sync()
{
    if (!dialog_)
        return;
    const auto run = current();
    const bool rec = recording(), play = replaying(), idle = !rec && !play;
    rec_->setText(trKey(rec ? "rr_rec_stop" : "rr_rec"));
    const QString name = rec ? "PlotDangerBtn" : "PlotGhostBtn";
    if (name != rec_->objectName()) {
        rec_->setObjectName(name);
        rec_->style()->unpolish(rec_);
        rec_->style()->polish(rec_);
    }
    rec_->setEnabled(!play);
    for (auto *widget : QList<QWidget *>{load_, recent_, save_, pcap_, speed_, loop_, drive_, play_})
        widget->setEnabled(idle);
    include_->setEnabled(idle && !drive_->isChecked());
    for (auto *widget : QList<QWidget *>{pause_, step_, seek_, position_})
        widget->setEnabled(play);
    pause_->setText(trKey(play && run->paused ? "rr_resume" : "rr_pause"));
    play_->setVisible(!play);
    stop_->setVisible(play);
    if (play)
        progress_->setValue(int(100 * run->index / run->indices.size()));
    else if (progress_->value() >= 0)
        progress_->setValue(0);
    updateStats();
}

/**
 * updateStats() - 使用增量计数刷新录制状态
 */
void RecordTools::updateStats()
{
    const auto run = current();
    const auto &cap = run->capture;
    if (recording())
        stat_->setText(label("rr_recording", cap.events.size()));
    else if (cap.events.isEmpty())
        stat_->setText(trKey("rr_empty"));
    else
        stat_->setText(label("rr_loaded_stat", cap.events.size(), cap.events.last().time)
            .replace("{rx}", QString::number(cap.rx)).replace("{bytes}", QString::number(cap.bytes))
            .replace("{name}", run->file.isEmpty() ? trKey("rr_src_live") : run->file));
    stat_->setToolTip(tipHtml(cap.note));
}

/**
 * toggleRecord() - 申请独占采集或结束当前标签的录制
 */
void RecordTools::toggleRecord()
{
    const auto id = sessions_.current().id;
    if (recording())
        return finish(id);
    if (!sessions_.current().open)
        return emit notice(trKey("net_not_open"));
    const auto error = sessions_.claimTask(id, "recording");
    if (!error.isEmpty())
        return emit notice(error);
    auto run = current();
    *run = Run();
    run->generation = sessions_.current().generation;
    run->task = "recording";
    run->wallStart = QDateTime::currentMSecsSinceEpoch() * .001;
    run->steadyStart = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    run->clock.start();
    run->capture.link = Record::snapshot(sessions_.current());
    log_->appendPlainText(trKey("rr_rec_started"));
    statsTimer_.start();
    sync();
    emit stateChanged();
}

/**
 * finish() - 停止指定任务，先摘除回放状态再释放占用
 * @id: 所属会话的稳定标识
 * @done: 回放到末尾时为真
 */
void RecordTools::finish(const QString &id, bool done)
{
    const auto run = runs_.value(id);
    if (!run || run->task.isEmpty())
        return;
    const auto task = run->task;
    run->task.clear();
    run->indices.clear();
    const auto &events = run->capture.events;
    if (task == "recording") {
        log_->appendPlainText(label("rr_rec_stopped", events.size(), events.isEmpty() ? 0. : events.last().time));
        if (std::none_of(runs_.cbegin(), runs_.cend(), [](const auto &r) { return r->task == "recording"; }))
            statsTimer_.stop();
    } else {
        log_->appendPlainText(label(done ? "rr_play_done" : "rr_play_stopped", run->index));
        if (run->failures && id == sessions_.current().id)
            emit notice(label("rr_drive_tx_fails", run->failures));
    }
    sessions_.releaseTask(id, task);
    sync();
    emit stateChanged();
}

void RecordTools::stopAll()
{
    timer_.stop();
    statsTimer_.stop();
    for (const auto &id : runs_.keys())
        finish(id);
}

/**
 * history() - 读取并填充历史录制下拉框
 * @path: 成功打开或写入的录制，空串时保留选择
 */
void RecordTools::history(const QString &path)
{
    const auto selected = path.isEmpty() ? recent_->currentData().toString() : QFileInfo(path).absoluteFilePath();
    const auto entries = Record::recent(indexPath_, path);
    recent_->clear();
    recent_->addItem(trKey("rr_recent"), "");
    for (const auto &entry : entries) {
        const auto item = entry.toObject();
        const auto proto = item["proto"].toString();
        recent_->addItem(item["name"].toString() + (proto.isEmpty() ? "" : " · " + proto), item["path"].toString());
        recent_->setItemData(recent_->count() - 1, tipHtml(item["note"].toString()), Qt::ToolTipRole);
    }
    selectValue(recent_, selected);
}

/**
 * load() - 验证并载入录制，失败不影响已有数据
 * @path: 选择的文件路径，空串表示取消
 */
void RecordTools::load(const QString &path)
{
    if (path.isEmpty() || recording() || replaying())
        return;
    Record::Capture cap;
    const auto error = cap.load(path);
    if (!error.isEmpty())
        return emit notice(trKey("rr_load_bad").replace("{e}", error));
    if (cap.events.isEmpty())
        return emit notice(trKey("rr_nothing"));
    auto run = current();
    run->capture = std::move(cap);
    run->file = QFileInfo(path).fileName();
    log_->appendPlainText(label("rr_loaded", run->capture.events.size()).replace("{name}", run->file));
    if (run->capture.badLines)
        log_->appendPlainText(label("rr_load_skipped", run->capture.badLines));
    history(path);
    updateStats();
}

/**
 * save() - 保存录制或合成抓包，导出多客户端前列出收件人
 * @pcap: 为真时导出合成抓包
 */
void RecordTools::save(bool pcap)
{
    const auto cap = current()->capture;
    if (cap.events.isEmpty())
        return emit notice(trKey("rr_nothing"));
    if (pcap) {
        const auto targets = Record::exportPeers(cap);
        if (targets.isEmpty())
            return emit notice(trKey("rr_pcap_unsupported"));
        if (cap.link["proto"] == "TCP Server" && targets.size() > 1 &&
            QMessageBox::question(dialog_, trKey("rr_pcap_peers_title"),
              label("rr_pcap_peers_confirm", targets.size()).replace("{peers}", targets.join('\n')),
              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
    }
    auto path = QFileDialog::getSaveFileName(dialog_, trKey(pcap ? "rr_export_pcap" : "rr_save"),
        pcap ? "capture.pcap" : "capture.ctrec",
        pcap ? "Wireshark PCAP (*.pcap);;Wireshark PCAPNG (*.pcapng);;All Files (*)" : recordingFilter);
    if (path.isEmpty())
        return;
    int packets = 0;
    const auto error = pcap ? Record::savePcap(path, cap, packets) : cap.save(path);
    if (!error.isEmpty())
        return emit notice(trKey(pcap ? "rr_pcap_failed" : "err_save_failed").replace("{e}", error));
    if (!pcap)
        history(path);
    const auto msg = label(pcap ? "rr_pcap_exported" : "saved_to", packets).replace("{path}", path);
    log_->appendPlainText(pcap ? msg : label("rr_saved", cap.events.size()));
    emit notice(msg, false);
}

/**
 * startReplay() - 选择派发方向，实发前确认目标及可能持续灌包的选项
 */
void RecordTools::startReplay()
{
    auto run = current();
    if (!run->task.isEmpty())
        return;
    const auto &events = std::as_const(run->capture.events);
    if (events.isEmpty())
        return emit notice(trKey("rr_nothing"));
    const auto &s = sessions_.current();
    const auto id = s.id;
    const auto generation = s.generation;
    const auto target = targetName(s);
    const auto available = [this, &id] {
        const auto task = sessions_.task(id);
        if (!task.isEmpty())
            emit notice(taskNotice(task));
        return task.isEmpty();
    };
    if (!available())
        return;
    const bool drive = drive_->isChecked(), loop = loop_->isChecked();
    const auto speed = speed_->currentData().toDouble();
    if (drive ? target.isEmpty() : !s.open || s.protocol != "Virtual")
        return emit notice(trKey(drive ? "rr_need_open_conn" : "rr_need_virtual"));
    QList<int> indices;
    for (int i = 0; i < events.size(); ++i)
        if (drive ? events[i].tx : (!events[i].tx || include_->isChecked()))
            indices.append(i);
    if (indices.isEmpty())
        return emit notice(trKey(drive ? "rr_no_tx" : "rr_no_rx"));
    const auto duration = events[indices.last()].time;
    if (drive) {
        auto confirm = [this, &id, generation, &target, &available](const QString &title, const QString &question) {
            QMessageBox box(QMessageBox::Warning, trKey(title), question,
                            QMessageBox::Yes | QMessageBox::No, dialog_);
            box.setTextFormat(Qt::PlainText);
            box.setDefaultButton(QMessageBox::No);
            if (box.exec() != QMessageBox::Yes)
                return false;
            /* 确认期间可能断线、换标签或被其他任务占用，再次提示前也需复核。 */
            const auto &live = sessions_.current();
            if (id != live.id || live.generation != generation || target != targetName(live)) {
                emit notice(trKey("rr_need_open_conn"));
                return false;
            }
            return available();
        };
        if (!confirm("rr_drive_tx_confirm_title",
                     label("rr_drive_tx_confirm", indices.size(), duration).replace("{conn}", target)))
            return;
        if ((loop || speed >= 1000.) && !confirm("rr_drive_tx_loop_title",
            trKey("rr_drive_tx_loop_confirm").replace("{loop}", loop ? "ON" : "OFF")
                .replace("{speed}", speed >= 1000. ? "Max" : speed_->currentText())))
            return;
    }
    const auto error = sessions_.claimTask(id, "replay");
    if (!error.isEmpty())
        return emit notice(error);
    sessions_.setReplayDrive(id, drive);
    run->task = "replay";
    run->target = target;
    run->generation = generation;
    run->indices = std::move(indices);
    run->loop = loop;
    run->speed = speed;
    run->drive = drive;
    run->offset = 0;
    run->index = run->consecutive = run->failures = 0;
    run->paused = false;
    run->waiting = sessions_.quietMs(id) > 0;
    run->clock.start();
    log_->appendPlainText(label("rr_play_started", run->indices.size(), duration));
    sync();
    timer_.start();
    emit stateChanged();
}

/**
 * pause() - 暂停时冻结媒体位置，继续时从冻结位置重新计时
 */
void RecordTools::pause()
{
    auto run = current();
    if (!replaying())
        return;
    if (run->paused) {
        run->consecutive = 0;
        run->clock.restart();
        timer_.start();
    } else if (!run->waiting) {
        run->offset += run->clock.nsecsElapsed() * 1e-9 * run->speed;
    }
    run->paused = !run->paused;
    sync();
}

/**
 * seek() - 定位到指定相对秒数之后的首条事件，保留暂停状态
 */
void RecordTools::seek()
{
    auto run = current();
    if (!replaying())
        return;
    bool ok = false;
    const auto text = position_->text().trimmed();
    double t = text.toDouble(&ok);
    if ((!ok && !text.isEmpty()) || !std::isfinite(t))
        return;
    t = qMax(0., t);
    const auto &events = std::as_const(run->capture.events);
    const auto &order = std::as_const(run->indices);
    run->index = int(std::lower_bound(order.cbegin(), order.cend(), t,
                       [&](int i, double at) { return events[i].time < at; }) - order.cbegin());
    run->offset = t;
    run->clock.restart();
    if (run->index >= order.size())
        return finish(sessions_.current().id, true);
    sync();
}

/**
 * dispatch() - 单步或按时钟派发，单次最多一千个事件
 * @id: 所属会话的稳定标识
 * @step: 为真先暂停再仅派发下一条
 *
 * Context: 发送时可同步触发断开信号，派发后重新核实运行状态。
 */
void RecordTools::dispatch(const QString &id, bool step)
{
    const auto run = runs_.value(id);
    if (!run || run->task != "replay" || (!step && run->paused) || sessions_.quietMs(id) > 0)
        return;
    if (run->waiting) {
        run->clock.restart();
        run->waiting = false;
    }
    if (step)
        run->paused = true;
    const auto due = run->offset + run->clock.nsecsElapsed() * 1e-9 * run->speed;
    const auto &events = std::as_const(run->capture.events);
    for (int n = 0; n < (step ? 1 : 1000); ++n) {
        const auto &event = events[run->indices.at(run->index)];
        if (!step && event.time > due)
            break;
        const int i = locate(id);
        if (i < 0 || !sessions_.at(i).open || sessions_.at(i).generation != run->generation
            || (run->drive && run->target != targetName(sessions_.at(i))))
            return finish(id);
        const bool ok = run->drive
            ? sessions_.sendBytesAt(i, event.bytes, {}, false).isEmpty()
            : sessions_.injectAt(i, event.bytes) == event.bytes.size();
        if (run->task != "replay")
            return;
        ++run->index;
        if (step)
            run->offset = event.time;
        if (ok) {
            run->consecutive = 0;
        } else {
            ++run->failures;
            if (++run->consecutive >= 3) {
                const auto msg = label("rr_drive_tx_paused", run->failures);
                log_->appendPlainText(msg);
                if (sessions_.current().id != id || run->index >= run->indices.size())
                    return finish(id);
                run->paused = true;
                run->offset = event.time;
                emit notice(msg);
                break;
            }
        }
        if (run->index >= run->indices.size()) {
            if (!run->loop || run->paused)
                return finish(id, true);
            run->index = 0;
            run->offset = 0;
            run->clock.restart();
            break;
        }
    }
    if (sessions_.current().id == id) {
        if (run->paused)
            sync();
        else
            progress_->setValue(int(100 * run->index / run->indices.size()));
    }
}

/**
 * buildDiff() - 创建双文件选择、筛选与差异表格
 */
void RecordTools::buildDiff()
{
    auto *dlg = diff_ = new QDialog(qobject_cast<QWidget *>(parent()), flags);
    dlg->setObjectName("RecDiffDialog");
    dlg->setMinimumSize(680, 420);
    dlg->resize(980, 600);
    auto *root = new QVBoxLayout(dlg);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);
    for (int i : {0, 1}) {
        auto *row = rowLayout(root);
        auto *button = command("rd_choose", "PlotGhostBtn");
        row->addWidget(textLabel(i ? "rd_side_b" : "rd_side_a", ""));
        row->addWidget(button);
        row->addWidget(names_[i] = new QLabel, 1);
        names_[i]->setObjectName("MsHint");
        connect(button, &QPushButton::clicked, this, [this, i] { pick(i); });
    }
    auto *row = rowLayout(root);
    row->addWidget(compare_ = command("rd_compare", "PlotPrimaryBtn"));
    row->addWidget(onlyDiff_ = new QCheckBox);
    onlyDiff_->setChecked(true);
    row->addWidget(direction_ = new QComboBox);
    direction_->addItem("", "");
    direction_->addItem("RX", "rx");
    direction_->addItem("TX", "tx");
    row->addWidget(minDt_ = new QLineEdit);
    minDt_->setFixedWidth(64);
    minDt_->setPlaceholderText("|dt|");
    row->addWidget(summary_ = new QLabel, 1);
    summary_->setObjectName("MsHint");
    row->addWidget(export_ = command("rd_export", "PlotGhostBtn"));
    row->addWidget(diffHelp_ = command("?", "PlotHelpBtn"));
    diffHelp_->setFixedSize(26, 26);
    root->addWidget(table_ = new QTableWidget(0, 6), 1);
    table_->setObjectName("DiffTable");
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->verticalHeader()->hide();
    table_->setAlternatingRowColors(true);
    for (int c = 0; c < 6; ++c)
        table_->horizontalHeader()->setSectionResizeMode(c, c < 4 ? QHeaderView::ResizeToContents
                                                                   : QHeaderView::Stretch);
    auto *hint = textLabel("rd_hint", "MsHint");
    hint->setWordWrap(true);
    root->addWidget(hint);
    connect(compare_, &QPushButton::clicked, this, [this] {
        result_.compare();
        compared_ = true;
        fill();
    });
    connect(onlyDiff_, &QCheckBox::toggled, this, &RecordTools::fill);
    connect(direction_, &QComboBox::currentIndexChanged, this, &RecordTools::fill);
    connect(minDt_, &QLineEdit::editingFinished, this, &RecordTools::fill);
    connect(table_, &QTableWidget::cellDoubleClicked, this, &RecordTools::jump);
    connect(export_, &QPushButton::clicked, this, &RecordTools::exportDiff);
    connect(diffHelp_, &QPushButton::clicked, this, [this] { helpWindow(diff_, "rd"); });
}

/**
 * pick() - 选择比较文件，允许载入零帧的有效录制
 * @side: 0 为 A，1 为 B
 */
void RecordTools::pick(int side)
{
    const auto path = QFileDialog::getOpenFileName(diff_,
        trKey("rd_pick").replace("{s}", side ? "B" : "A"), {}, recordingFilter);
    selectDiff(side, path);
}

/**
 * selectDiff() - 接收已选择的录制并清空上次比较
 * @side: 0 为 A，1 为 B
 * @path: 录制文件，空串表示取消
 */
void RecordTools::selectDiff(int side, const QString &path)
{
    if (path.isEmpty() || side < 0 || side > 1)
        return;
    const auto error = result_.source[side].load(path);
    if (!error.isEmpty())
        return emit notice(trKey("rd_load_failed").replace("{e}", error));
    files_[side] = path;
    compared_ = false;
    result_.rows.clear();
    refresh();
}

/**
 * fill() - 保留完整过滤结果，只绘制前五千行和每帧前二十四字节
 */
void RecordTools::fill()
{
    compare_->setEnabled(!files_[0].isEmpty() && !files_[1].isEmpty());
    filtered_ = result_.filter(onlyDiff_->isChecked(), direction_->currentData().toString(),
                               minDt_->text().toDouble());
    export_->setEnabled(!filtered_.isEmpty());
    table_->setRowCount(0);
    summary_->clear();
    if (!compared_)
        return;
    QHash<QString, int> count;
    for (const auto &row : std::as_const(filtered_))
        ++count[row.kind];
    const int shown = qMin(5000, int(filtered_.size()));
    table_->setRowCount(shown);
    const auto mono = monoFont(9), normal = uiFont(9);
    const QColor changed(uiColor("accent")), missing(uiColor("danger"));
    for (int i = 0; i < shown; ++i) {
        const auto &row = filtered_.at(i);
        const QStringList cells{trKey("rd_kind_" + row.kind),
            row.a < 0 ? "" : QString::number(row.a), row.b < 0 ? "" : QString::number(row.b),
            row.a < 0 || row.b < 0 ? "" : signedTime(row.dt)};
        for (int col = 0; col < 6; ++col) {
            auto *item = new QTableWidgetItem;
            item->setFont(col < 4 ? normal : mono);
            if (col < 4) {
                item->setText(cells.at(col));
                if (col > 0)
                    item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            } else {
                const int idx = col == 4 ? row.a : row.b;
                if (idx >= 0) {
                    const auto &e = result_.source[col - 4].events.at(idx);
                    auto text = (e.tx ? "→ " : "← ") + QString::fromLatin1(e.bytes.left(24).toHex(' ').toUpper());
                    if (e.bytes.size() > 24)
                        text += QStringLiteral(" …(%1B)").arg(e.bytes.size());
                    item->setText(text);
                    item->setToolTip(tipHtml(QString::fromLatin1(e.bytes.toHex(' ').toUpper())));
                }
            }
            if (row.kind != "same")
                item->setForeground(row.kind == "diff" ? changed : missing);
            table_->setItem(i, col, item);
        }
    }
    QStringList parts{trKey("rd_stat").replace("{same}", QString::number(count["same"]))
        .replace("{diff}", QString::number(count["diff"])).replace("{a}", QString::number(count["only_a"]))
        .replace("{b}", QString::number(count["only_b"]))};
    if (result_.identical)
        parts << trKey("rd_identical");
    if (qAbs(result_.maxDt) > 0.0005)
        parts << trKey("rd_max_dt").replace("{v}", signedTime(result_.maxDt));
    if (result_.degraded)
        parts << trKey("rd_degraded");
    if (filtered_.size() > shown)
        parts << label("rd_truncated", shown).replace("{total}", QString::number(filtered_.size()));
    summary_->setText(parts.join("  ·  "));
}

/**
 * jump() - 将相对秒数还原为墙钟时间，先尝试 A 侧
 * @row: 当前表格行号，从零开始
 */
void RecordTools::jump(int row)
{
    if (row < 0 || row >= filtered_.size())
        return;
    const auto &r = filtered_.at(row);
    for (int side : {0, 1}) {
        const int i = side ? r.b : r.a;
        const auto &src = result_.source[side];
        if (i >= 0 && src.wall.isDouble()) {
            const double seconds = src.wall.toDouble() + src.events.at(i).time;
            if (qAbs(seconds) < 9e15)
                return emit jumpRequested(qRound64(1000 * seconds));
        }
    }
    emit notice(trKey("rd_jump_no_wall"));
}

/**
 * exportDiff() - 根据用户选择保存完整筛选结果
 */
void RecordTools::exportDiff()
{
    QString selected;
    auto path = QFileDialog::getSaveFileName(diff_, trKey("rd_export"), "session_diff.csv",
        trKey("rd_csv_filter") + ";;" + trKey("rd_jsonl_filter"), &selected);
    const auto selectedPath = path;
    if (path.isEmpty())
        return;
    const bool json = selected.contains("jsonl", Qt::CaseInsensitive);
    if (json && path.endsWith(".csv", Qt::CaseInsensitive))
        path.chop(4);
    if (!path.endsWith(".csv", Qt::CaseInsensitive) && !path.endsWith(".jsonl", Qt::CaseInsensitive))
        path += json ? ".jsonl" : ".csv";
    if (!confirmExportTarget(diff_, selectedPath, path))
        return;
    const auto error = result_.save(path, filtered_);
    emit notice(error.isEmpty() ? trKey("rd_exported").replace("{path}", path)
                                 : trKey("rd_export_failed").replace("{e}", error), !error.isEmpty());
}
