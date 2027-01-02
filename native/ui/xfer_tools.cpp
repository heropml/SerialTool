/*
 * xfer_tools.cpp - 按会话管理文件传输、进度和临时接收文件。
 *
 * 传输启动时绑定标签、连接代次和发送目标，异步恢复前均复核所属关系。
 */
#include "ui/xfer_tools.h"
#include "session/session_store.h"
#include "transfer/xfer.h"
#include "ui/controls.h"
#include <QButtonGroup>
#include <QFileDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QRadioButton>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QTextEdit>
#include <QVBoxLayout>

namespace {
constexpr auto flags = Qt::Window | Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint
                       | Qt::WindowCloseButtonHint | Qt::WindowSystemMenuHint | Qt::WindowTitleHint;
const QStringList modes{"xmodem", "xmodem-crc", "xmodem1k", "ymodem", "raw"};
const QStringList labels{"xfer_proto_xmodem", "xfer_proto_xmodem_crc", "xfer_proto_1k",
                         "xfer_proto_ymodem", "xfer_proto_raw"};
}

/**
 * struct XferTools::State - 单标签的编辑状态与传输任务
 * @job: 所属控制器持有的任务，结束后清空
 * @generation: 本次任务的连接代次
 * @target: 启动时锁定的 TCP 或 UDP 目标，其他连接留空
 * @path: 用户选择的本地文件
 * @lines: 当前标签的日志
 * @send: 发送为真
 * @mode: 协议下拉框的索引
 * @chunk: 原始分块大小，1 至 65535 字节
 * @delay: 原始块间延时，0 至 10000 毫秒
 * @done: 有效传输字节数
 * @total: 文件大小，未知为 -1
 * @complete: 已成功结束
 * @started: 已经实际启动协议定时器
 */
struct XferTools::State {
    Xfer *job = nullptr;
    quint64 generation = 0;
    QString target, path;
    QStringList lines;
    bool send = true;
    int mode = 1, chunk = 1024, delay = 0;
    qint64 done = 0, total = 0;
    bool complete = false, started = false;
};

XferTools::XferTools(QWidget *parent, QSettings &settings, SessionStore &sessions)
    : QObject(parent), sessions_(sessions)
{
    Q_UNUSED(settings);
    connect(&sessions_, &SessionStore::transferRx, this,
            [this](int i, const QByteArray &data, const QString &peer) {
        const auto &s = sessions_.at(i);
        const auto state = states_.value(s.id);
        if (!state || !state->job || state->generation != s.generation || !state->started)
            return;
        if (!state->target.isEmpty() && state->target != "__all__" && state->target != peer)
            return;
        state->job->feed(data);
    });
    auto reconcile = [this] {
        for (const auto &id : states_.keys()) {
            const int i = locate(id);
            const auto state = states_.value(id);
            if (!state)
                continue;
            if (i < 0 || !sessions_.at(i).open || sessions_.at(i).generation != state->generation)
                cancel(id);
            if (i < 0)
                states_.remove(id);
        }
        sync();
    };
    connect(&sessions_, &SessionStore::changed, this, reconcile);
    connect(&sessions_, &SessionStore::linkUpdated, this, reconcile);
}

/**
 * locate() - 取当前会话位置
 * @id: 稳定的标签标识
 *
 * Return: 从零开始的标签下标，已删除时为 -1。
 */
int XferTools::locate(const QString &id) const
{
    for (int i = 0; i < sessions_.count(); ++i)
        if (sessions_.at(i).id == id)
            return i;
    return -1;
}

/**
 * current() - 按需分配当前标签的表单与运行状态
 *
 * Return: 可跨界面信号调用的共享引用。
 */
std::shared_ptr<XferTools::State> XferTools::current()
{
    auto &state = states_[sessions_.current().id];
    if (!state)
        state = std::make_shared<State>();
    return state;
}

bool XferTools::running() const
{
    const auto state = states_.value(sessions_.current().id);
    return state && state->job;
}

void XferTools::showDialog()
{
    if (!dialog_)
        build();
    refresh();
    dialog_->show();
    dialog_->raise();
    dialog_->activateWindow();
}

/**
 * build() - 建立非模态单实例对话框及五种传输模式
 */
void XferTools::build()
{
    auto *dialog = dialog_ = new QDialog(qobject_cast<QWidget *>(parent()), flags);
    dialog->setObjectName("XferDialog");
    dialog->setMinimumSize(520, 440);
    dialog->resize(560, 480);
    auto *root = new QVBoxLayout(dialog);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(8);
    auto row = [root] {
        auto *layout = new QHBoxLayout;
        root->addLayout(layout);
        return layout;
    };
    auto *line = row();
    auto *hint = textLabel("xfer_hint", "XferHint");
    hint->setWordWrap(true);
    line->addWidget(hint, 1);
    line->addWidget(help_ = command("?", "ArHelpBtn"), 0, Qt::AlignTop);
    help_->setFixedSize(26, 26);

    line = row();
    line->addWidget(direction_ = textLabel("xfer_dir", ""));
    line->addSpacing(8);
    line->addWidget(send_ = new QRadioButton);
    line->addSpacing(6);
    line->addWidget(receive_ = new QRadioButton);
    line->addStretch(1);
    auto *group = new QButtonGroup(dialog);
    group->addButton(send_, 0);
    group->addButton(receive_, 1);
    send_->setChecked(true);

    line = row();
    line->addWidget(protocol_ = textLabel("xfer_proto", ""));
    line->addSpacing(8);
    line->addWidget(mode_ = new QComboBox, 1);
    for (const auto &key : modes)
        mode_->addItem("", key);
    mode_->setCurrentIndex(1);

    root->addWidget(raw_ = new QWidget);
    line = new QHBoxLayout(raw_);
    line->setContentsMargins(0, 0, 0, 0);
    line->addWidget(textLabel("xfer_chunk", ""));
    line->addSpacing(6);
    line->addWidget(chunk_ = new QSpinBox);
    chunk_->setRange(1, 65535);
    chunk_->setValue(1024);
    chunk_->setSuffix(" B");
    line->addSpacing(16);
    line->addWidget(textLabel("xfer_delay", ""));
    line->addSpacing(6);
    line->addWidget(delay_ = new QSpinBox);
    delay_->setRange(0, 10000);
    delay_->setSuffix(" ms");
    line->addStretch(1);
    raw_->hide();

    line = row();
    line->addWidget(file_ = new QLabel);
    line->addSpacing(8);
    line->addWidget(path_ = new QLineEdit, 1);
    path_->setReadOnly(true);
    line->addWidget(browse_ = command("xfer_browse", "MsGhostBtn"));
    browse_->setMinimumHeight(30);
    root->addWidget(bar_ = new QProgressBar);
    root->addWidget(log_ = new QTextEdit, 1);
    log_->setReadOnly(true);
    log_->setObjectName("XferLog");
    log_->document()->setMaximumBlockCount(2000);
    line = row();
    line->addStretch(1);
    line->addWidget(start_ = command("xfer_start", "MsPrimaryBtn"));
    start_->setMinimumHeight(32);
    line->addWidget(cancel_ = command("xfer_cancel", "MsGhostBtn"));
    cancel_->setMinimumHeight(30);
    connect(dialog, &QDialog::finished, this, &XferTools::stopAll);
    connect(help_, &QPushButton::clicked, this, &XferTools::showHelp);
    connect(start_, &QPushButton::clicked, this, &XferTools::start);
    connect(cancel_, &QPushButton::clicked, this, [this] { cancel(sessions_.current().id); });
    connect(browse_, &QPushButton::clicked, this, [this] {
        const auto state = current();
        const auto path = state->send
            ? QFileDialog::getOpenFileName(dialog_, trKey("xfer_pick_send"))
            : QFileDialog::getSaveFileName(dialog_, trKey("xfer_pick_recv"));
        if (!path.isEmpty() && state == current())
            selectFile(path);
    });
    connect(mode_, &QComboBox::currentIndexChanged, this, [this](int index) {
        auto state = current();
        state->mode = index;
        if (modes.at(index) == "raw" && !state->send) {
            state->send = true;
            state->path.clear();
            state->done = 0;
            state->complete = false;
        }
        sync();
    });
    connect(send_, &QRadioButton::toggled, this, [this](bool on) {
        auto state = current();
        state->send = on;
        state->done = 0;
        state->complete = false;
        selectFile({});
    });
    connect(chunk_, &QSpinBox::valueChanged, this, [this](int n) { current()->chunk = n; });
    connect(delay_, &QSpinBox::valueChanged, this, [this](int n) { current()->delay = n; });
}

/**
 * selectFile() - 设置当前标签的源文件或接收目标
 * @path: 本地路径，空串表示取消已有选择
 */
void XferTools::selectFile(const QString &path)
{
    if (!running()) {
        current()->path = path;
        sync();
    }
}

/**
 * sync() - 从当前会话恢复输入项和运行状态，原始流仅允许发送
 */
void XferTools::sync()
{
    if (!dialog_)
        return;
    const auto state = current();
    const bool raw = modes.at(state->mode) == "raw";
    const bool busy = state->job != nullptr;
    const QSignalBlocker blockSend(send_), blockMode(mode_), blockSize(chunk_), blockDelay(delay_);
    (state->send ? send_ : receive_)->setChecked(true);
    send_->setEnabled(!busy);
    receive_->setEnabled(!busy && !raw);
    mode_->setCurrentIndex(state->mode);
    mode_->setEnabled(!busy);
    raw_->setVisible(raw);
    raw_->setEnabled(!busy);
    chunk_->setValue(state->chunk);
    delay_->setValue(state->delay);
    file_->setText(trKey(state->send ? "xfer_file" : "xfer_save"));
    const auto &path = state->path;
    path_->setText(!path.isEmpty() && state->send
        ? QString("%1  (%2 B)").arg(path).arg(QFileInfo(path).size()) : path);
    browse_->setEnabled(!busy);
    start_->setEnabled(!busy);
    cancel_->setEnabled(busy);
    log_->setPlainText(state->lines.join('\n'));
    log_->moveCursor(QTextCursor::End);
    updateBar();
}

/**
 * updateBar() - 在未知总量时显示已收字节，已知时显示百分比
 */
void XferTools::updateBar()
{
    const auto state = current();
    if (state->job && state->total < 0) {
        bar_->setRange(0, 0);
        bar_->setFormat(QString("%1 B").arg(state->done));
        bar_->setValue(0);
        return;
    }
    bar_->setRange(0, 10000);
    bar_->setFormat("%p%");
    bar_->setValue(state->complete ? 10000 :
                   state->total > 0 ? int(10000. * state->done / state->total) : 0);
}

void XferTools::refresh()
{
    if (!dialog_)
        return;
    dialog_->setWindowTitle(trKey("xfer_title"));
    for (auto *text : dialog_->findChildren<QLabel *>())
        if (text->property("ui_key").isValid())
            text->setText(trKey(text->property("ui_key").toString()));
    for (auto *btn : dialog_->findChildren<QPushButton *>())
        if (btn->property("ui_key").isValid())
            btn->setText(trKey(btn->property("ui_key").toString()));
    help_->setToolTip(tipHtml(trKey("xfer_help_btn")));
    send_->setText(trKey("xfer_dir_send"));
    receive_->setText(trKey("xfer_dir_recv"));
    for (int i = 0; i < labels.size(); ++i)
        mode_->setItemText(i, trKey(labels.at(i)));
    int w = 0;
    for (auto *key : {"xfer_dir", "xfer_proto", "xfer_file", "xfer_save"})
        w = qMax(w, direction_->fontMetrics().horizontalAdvance(trKey(key)));
    for (auto *label : {direction_, protocol_, file_})
        label->setFixedWidth(w + 2);
#ifdef Q_OS_MACOS
    const QString logFonts = "'" + monoFont(10).family() + "'";
#else
    const QString logFonts = "'Consolas','Courier New',monospace";
#endif
    auto style = uiColor("dialog_style") + toolStyle(QStringLiteral(R"(
        QLabel#XferHint {color:%1;font-size:11px;}
        QTextEdit#XferLog {background:%2;color:%3;border:1px solid %4;
            border-radius:6px;font-family:%10;font-size:11px;}
        QProgressBar {border:1px solid %4;border-radius:6px;background:%2;
            height:16px;text-align:center;color:%3;}
        QProgressBar::chunk {background:%5;border-radius:5px;}
        QPushButton#MsPrimaryBtn {background:%5;color:white;border:0;
            border-radius:9px;font-family:'Segoe UI';font-size:13px;font-weight:600;padding:6px 14px;}
        QPushButton#MsPrimaryBtn:hover {background:%6;}
        QPushButton#MsPrimaryBtn:pressed {background:%7;}
        QPushButton#MsPrimaryBtn:disabled {background:%4;color:%1;}
        QPushButton#MsGhostBtn:disabled {color:%1;}
        QPushButton#ArHelpBtn {background:%8;color:%1;border:0;
            border-radius:13px;font-family:'Segoe UI';font-size:14px;font-weight:600;}
        QPushButton#ArHelpBtn:hover {background:%9;color:%3;}
    )")).arg(uiColor("text_sec"), uiColor("card_bg"), uiColor("text"), uiColor("separator"),
            uiColor("accent"), uiColor("accent_hover"), uiColor("accent_pressed"),
            uiColor("ghost_bg"), uiColor("ghost_hover"), logFonts);
#ifdef Q_OS_WIN
    style += "QLabel#XferHint{margin-top:-2px;margin-bottom:-2px;}";
    mode_->setFixedHeight(22);
    path_->setFixedHeight(26);
#endif
    if (style != dialog_->styleSheet())
        dialog_->setStyleSheet(style);
    sync();
}

/**
 * showHelp() - 创建可选中复制的协议说明
 */
void XferTools::showHelp()
{
    QDialog dlg(dialog_, flags);
    dlg.setWindowTitle(trKey("xfer_help_title"));
    dlg.resize(640, 440);
    auto *root = new QVBoxLayout(&dlg);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(8);
    auto *text = new QLabel(trKey("xfer_help"));
    text->setWordWrap(true);
    text->setTextFormat(Qt::RichText);
    text->setAlignment(Qt::AlignTop);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *scroll = new QScrollArea;
    scroll->setWidget(text);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    root->addWidget(scroll, 1);
    auto *button = command("dlg_close", "MsGhostBtn");
    button->setMinimumHeight(30);
    connect(button, &QPushButton::clicked, &dlg, &QDialog::accept);
    root->addWidget(button, 0, Qt::AlignRight);
    dlg.setStyleSheet(uiColor("dialog_style") + toolStyle(QStringLiteral("QDialog{background:%1;}QLabel{color:%2;background:transparent;"
        "font:12px 'Segoe UI';}QScrollArea{background:transparent;border:1px solid %3;border-radius:6px;}"
        "QScrollArea > QWidget > QWidget{background:transparent;}"))
        .arg(uiColor("window_bg"), uiColor("text"), uiColor("separator")));
    dlg.exec();
}

/**
 * start() - 校验参数并申请当前会话独占，防止跨标签或重连后误发
 */
void XferTools::start()
{
    const auto state = current();
    const auto id = sessions_.current().id;
    const auto generation = sessions_.current().generation;
    if (!sessions_.current().open)
        return emit notice(trKey("xfer_need_conn"));
    if (state->job)
        return;
    if (state->path.isEmpty())
        return emit notice(trKey(state->send ? "xfer_need_file" : "xfer_need_save"));
    const QFileInfo info(state->path);
    constexpr qint64 mb = 1024 * 1024;
    if (state->send && info.size() > 100 * mb) {
        const auto size = QString::number((info.size() + mb - 1) / mb);
        QMessageBox confirm(QMessageBox::Question, trKey("xfer_huge_title"),
                            trKey("xfer_huge").replace("{n}", size),
                            QMessageBox::Yes | QMessageBox::No, dialog_);
        confirm.setDefaultButton(QMessageBox::No);
        confirm.setStyleSheet(uiColor("dialog_style"));
        if (confirm.exec() != QMessageBox::Yes)
            return;
    }
    const auto &session = sessions_.current();
    if (session.id != id || session.generation != generation || !session.open)
        return emit notice(trKey("xfer_need_conn"));
    state->target = session.target;
    if (session.protocol == "TCP Server" && state->target.isEmpty())
        state->target = "__all__";
    if (session.protocol == "UDP" && !session.fields.value("net_use_remote").toBool())
        state->target = session.peers.value(0);
    const auto error = sessions_.claimTask(id, "transfer");
    if (!error.isEmpty())
        return emit notice(error);
    state->generation = generation;
    state->complete = false;
    state->started = false;
    state->done = 0;
    state->total = state->send ? info.size() : -1;
    state->lines = {trKey(state->send ? "xfer_log_send" : "xfer_log_recv")
         .replace("{proto}", mode_->currentText()).replace("{n}", QString::number(state->total))
         .replace("{name}", info.fileName())};
    auto *job = state->job = new Xfer([this, id, generation](const QByteArray &bytes) {
        const int i = locate(id);
        const auto state = states_.value(id);
        if (!state || !state->job || i < 0 || sessions_.at(i).generation != generation)
            return trKey("net_not_open");
        return sessions_.sendBytesAt(i, bytes, state->target, false);
    }, this);
    connect(job, &Xfer::progress, this, [this, id, state](qint64 n, qint64 total) {
        state->done = n;
        state->total = total;
        if (sessions_.current().id == id)
            updateBar();
    });
    connect(job, &Xfer::finished, this, [this, id](const QString &error, qint64 bytes, const QString &name) {
        finish(id, error, bytes, name);
    });
    sync();
    emit stateChanged();
    begin(id);
}

/**
 * begin() - 等到前一项任务的响应窗口结束再起传
 * @id: 启动时绑定的标签
 */
void XferTools::begin(const QString &id)
{
    const auto state = states_.value(id);
    if (!state || !state->job || state->started)
        return;
    const auto wait = sessions_.quietMs(id);
    if (wait > 0) {
        auto *job = state->job;
        QTimer::singleShot(wait, job, [this, id, state, job] {
            if (state->job == job)
                begin(id);
        });
        return;
    }
    const auto error = state->job->start(state->path, modes.at(state->mode), state->send,
                                         state->chunk, state->delay);
    if (!error.isEmpty())
        return finish(id, error, 0, {});
    state->started = true;
}

/**
 * finish() - 保留日志与最终进度，释放会话独占
 * @id: 任务所属会话
 * @error: 空表示成功，__cancelled__ 表示用户取消
 * @bytes: 已传输的有效字节数
 * @name: 仅供日志显示的对端文件名
 */
void XferTools::finish(const QString &id, const QString &error, qint64 bytes, const QString &name)
{
    const auto state = states_.value(id);
    if (!state || !state->job)
        return;
    state->job->deleteLater();
    state->job = nullptr;
    state->complete = error.isEmpty();
    state->done = bytes;
    QString message;
    if (error.isEmpty()) {
        const auto n = QString::number(bytes);
        if (!name.isEmpty())
            state->lines << trKey("xfer_log_meta").replace("{n}", n).replace("{name}", name);
        state->lines << trKey(state->send ? "xfer_done_send" : "xfer_done_recv")
                       .replace("{n}", n).replace("{path}", state->path);
        message = trKey(state->send ? "xfer_toast_send" : "xfer_toast_recv").replace("{n}", n);
    } else {
        const auto key = error == "__cancelled__" ? "xfer_cancelled" :
            state->started ? "xfer_failed" : state->send ? "xfer_read_err" : "xfer_write_err";
        message = trKey(key).replace("{msg}", trKey(error));
        state->lines << message;
    }
    state->started = false;
    sessions_.releaseTask(id, "transfer");
    if (sessions_.current().id == id)
        sync();
    emit notice(message, !error.isEmpty());
    emit stateChanged();
}

/**
 * cancel() - 取消单个标签的传输，包括静默期内尚未打开的文件
 * @id: 要取消的标签
 */
void XferTools::cancel(const QString &id)
{
    const auto state = states_.value(id);
    if (!state || !state->job)
        return;
    state->lines << trKey("xfer_cancelling");
    if (state->started)
        state->job->cancel();
    else
        finish(id, "__cancelled__", 0, {});
}

void XferTools::stopAll()
{
    for (const auto &id : states_.keys())
        cancel(id);
}
