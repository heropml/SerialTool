/*
 * terminal.cpp - 终端两张卡片、侧栏联动、虚拟连接和独立显示状态。
 */
#include "ui/main_window.h"
#include "session/setting_value.h"
#include "ui/card_shadow.h"
#include "ui/sidebar.h"
#include "ui/controls.h"
#include "ui/terminal_mode.h"
#include "ui/send_tools.h"
#include "ui/frame_tools.h"
#include "ui/trigger_tools.h"
#include <QMessageBox>
#include "ui/receive_tools.h"
#include <QApplication>
#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QStackedLayout>
#include <QSplitter>
#include <QStatusBar>
#include <QTextEdit>
#include <QTextBlock>
#include <utility>

namespace {
/**
 * terminalCard() - 构建与原版相同的卡片外框和间距
 * @title: 卡片标题键
 *
 * Return: 所属卡片的布局，调用方把 parentWidget() 交给父布局。
 */
QVBoxLayout *terminalCard(const QString &title)
{
    auto *card = new QFrame;
    card->setObjectName("Card");
    card->setGraphicsEffect(new CardShadow(card));
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(20, 16, 20, 16);
    layout->setSpacing(10);
    auto *header = textLabel(title, "CardTitle");
    header->setFont(uiFont(13, true));
    header->setMinimumHeight(23);
    layout->addWidget(header);
    return layout;
}

/**
 * byteCount() - 按原版精度显示累计字节数
 * @count: 非负字节数
 *
 * Return: B、KB 或 MB 字符串。
 */
QString byteCount(quint64 count)
{
    if (count < 1024)
        return QString::number(count) + " B";
    if (count < 1048576)
        return QString::number(count / 1024., 'f', 1) + " KB";
    return QString::number(count / 1048576., 'f', 2) + " MB";
}
}

/**
 * buildReceive() - 创建数据区、快捷开始栏和接收操作
 *
 * Return: 由终端布局持有的接收卡片。
 */
QWidget *MainWindow::buildReceive()
{
    auto *layout = terminalCard("data_area");
    auto *title = layout->itemAt(0)->widget();
    layout->removeWidget(title);
    receiveRow_ = new QHBoxLayout;
    receiveRow_->setSpacing(6);
    receiveRow_->addWidget(title);
    receiveRow_->addWidget(legend_ = new QLabel);
    auto *line = new QFrame;
    line->setObjectName("TitleSeparator");
    line->setFrameShape(QFrame::VLine);
    receiveRow_->addWidget(divider_ = line);
    quick_ = new QFrame;
    quick_->setObjectName("QuickStartBar");
    auto *quickRow = new QHBoxLayout(quick_);
    quickRow->setContentsMargins(0, 0, 0, 0);
    quickRow->setSpacing(6);
    quickRow->addWidget(textLabel("quick_start", "QuickStartTitle"));
    quickRow->addWidget(quickVirtual_ = command("quick_virtual", "QuickStartBtn"));
    connect(quickVirtual_, &QPushButton::clicked, this, [this] {
        if (sessions_.current().generation)
            return;
        side_->cb_proto->setCurrentText("Virtual");
        side_->sw_vconn_loop->setChecked(true);
        storeTab();
        sessions_.openVirtual(true);
        input_->setFocus();
    });
    quickRow->addWidget(quickRecent_ = command("quick_recent", "QuickStartBtn"));
    quickRecent_->hide();
    connect(quickRecent_, &QPushButton::clicked, this, [this] {
        const auto path = refreshQuickRecent();
        if (!path.isEmpty())
            openProject(path);
    });
    for (const auto &key : QStringList{"quick_example", "project_new"}) {
        auto *b = command(key, "QuickStartBtn");
        connect(b, &QPushButton::clicked, this, [this, key] {
            if (key == "quick_example")
                openProject(":/fixed_header_demo.ctproj");
            else
                newProject();
        });
        quickRow->addWidget(b);
    }
    quickRow->addStretch();
    receiveRow_->addWidget(quick_);
    receiveRow_->addStretch();
    auto *group = new QComboBox;
    group->setObjectName("KeywordGroup");
    group->setMinimumWidth(96);
    group->addItem(trKey("kw_group_off"));
    receiveRow_->addWidget(group);
    for (const auto &key : QStringList{"kw_highlight", "filter_highlight"}) {
        auto *b = command(key);
        receiveRow_->addWidget(b);
    }
    for (int delta : {-1, 1}) {
        auto *b = new QPushButton(delta > 0 ? "A+" : "A−");
        b->setObjectName("IconBtn");
        b->setFixedSize(34, 30);
        b->setProperty("ui_tip", delta > 0 ? "font_inc" : "font_dec");
        connect(b, &QPushButton::clicked, this, [this, delta] {
            const auto size = qBound(7, fontSize_ + delta, 28);
            if (fontSize_ == size)
                return;
            fontSize_ = size;
            for (auto *view : std::as_const(views_))
                view->setFont(monoFont(fontSize_));
            for (auto *doc : std::as_const(documents_))
                doc->setDefaultFont(monoFont(fontSize_));
            statusBar()->showMessage(trKey("font_size_msg").replace("{size}", QString::number(fontSize_)), 2000);
            saveTimer_.start();
        });
        receiveRow_->addWidget(b);
    }
    layout->addLayout(receiveRow_);
    receivers_ = new QStackedLayout;
    layout->addLayout(receivers_, 1);
    output_ = newReceiver();
    return layout->parentWidget();
}

/**
 * newReceiver() - 为首次显示的会话建立独立的接收文档和视图
 *
 * Return: 接收卡片持有的编辑框，关闭标签时随文档一起释放。
 */
QTextEdit *MainWindow::newReceiver()
{
    auto *view = new QTextEdit;
    view->setReadOnly(true);
    view->setObjectName("RecvBox");
    view->setFont(monoFont(fontSize_));
    view->setProperty("ui_tip", "sel_chk_hint");
    view->document()->setUndoRedoEnabled(false);
    receivers_->addWidget(view);
    return view;
}

/**
 * buildSend() - 构造纯文本发送编辑区与原版操作行
 *
 * Return: 由终端布局持有的发送卡片。
 */
QWidget *MainWindow::buildSend()
{
    auto *layout = terminalCard("send_area");
    multi_ = new QHBoxLayout;
    multi_->setSpacing(6);
    for (const auto &key : QStringList{"multi_send", "ms_cycle"}) {
        auto *b = command(key);
        b->setProperty("sendColumn", true);
        multi_->addWidget(b);
    }
    auto *group = new QComboBox;
    group->setMinimumWidth(110);
    group->setFixedHeight(28);
    group->addItem(trKey("kw_default_group"));
    multi_->addWidget(group);
    auto *host = new QWidget;
    host->setObjectName("MsQuickHost");
    host->setFixedHeight(38);
    multi_->addWidget(host, 1);
    layout->addLayout(multi_);
    input_ = new QTextEdit;
    input_->setObjectName("SendBox");
    input_->setAcceptRichText(false);
    input_->setFont(monoFont(10));
    input_->setFixedHeight(64);
    input_->setProperty("ui_tip", "send_box_tip");
    editors_ = new QHBoxLayout;
    editors_->addWidget(input_, 1);
    sendRows_ = new QVBoxLayout;
    sendRows_->setSpacing(10);
    sendRows_->addLayout(editors_);
    layout->addLayout(sendRows_);
    actions_ = new QHBoxLayout;
    actions_->setSpacing(6);
    for (const auto &key : QStringList{"read_file", "clear", "ar_open", "snip_title",
                                       "send_hist_btn", "xfer_title"}) {
        auto *b = command(key);
        b->setProperty(actions_->count() < 3 ? "sendColumn" : "sendAction", true);
        actions_->addWidget(b);
        if (key == "clear") {
            connect(b, &QPushButton::clicked, input_, &QTextEdit::clear);
        } else if (key == "read_file") {
            connect(b, &QPushButton::clicked, this, [this] {
                const auto path = QFileDialog::getOpenFileName(this, trKey("dlg_load_file"),
                    settings_.value("send_last_dir").toString(), trKey("filter_all"));
                if (!path.isEmpty())
                    readFile(path);
            });
        } else if (key == "ar_open") {
            reply_ = b;
            replyTimer_.setSingleShot(true);
            connect(b, &QPushButton::clicked, this, [this] {
                reply_->setChecked(sessions_.current().otherPreferences.value("ar_enabled").toBool());
                replyTimer_.start(QApplication::doubleClickInterval());
            });
            connect(&replyTimer_, &QTimer::timeout, this, &MainWindow::replyDialog);
        } else if (key == "xfer_title") {
            connect(b, &QPushButton::clicked, this, [this] { openTool("xfer_title"); });
        }
    }
    actions_->addStretch();
    send_ = command("send_btn", "PrimaryBtn");
    send_->setMinimumSize(120, 36);
    send_->setProperty("ui_tip", "send_btn_tip");
    connect(send_, &QPushButton::clicked, this, [this] {
        if (terminalMode_->shouldSubmit())
            terminalMode_->submit();
        else
            sendDraft();
    });
    actions_->addWidget(send_);
    sendRows_->addLayout(actions_);
    extraActions_ = new QHBoxLayout;
    extraActions_->setSpacing(actions_->spacing());
    sendRows_->addLayout(extraActions_);
    return layout->parentWidget();
}

/**
 * buildTerminal() - 连接会话表单与虚拟连接，组装左右分隔布局
 *
 * Return: 工作区持有的终端页。
 */
QWidget *MainWindow::buildTerminal()
{
    auto *content = new QWidget;
    content->setObjectName("Content");
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(20, 12, 20, 12);
    splitter_ = new QSplitter(Qt::Horizontal);
    splitter_->setHandleWidth(8);
    splitter_->setChildrenCollapsible(false);
    side_ = new SideBar;
    side_->initPresets(settings_);
    splitter_->addWidget(side_);
    auto *right = new QWidget;
    auto *stack = new QVBoxLayout(right);
    stack->setContentsMargins(0, 0, 0, 0);
    stack->setSpacing(10);
    stack->addWidget(receiveCard_ = buildReceive(), 1);
    stack->addWidget(buildSend());
    splitter_->addWidget(right);
    splitter_->setStretchFactor(0, 0);
    splitter_->setStretchFactor(1, 1);
    splitter_->setSizes({300, 840});
    layout->addWidget(splitter_);
    connect(side_, &SideBar::notice, this, [this](const QString &text) {
        statusBar()->showMessage(text, 3500);
    });
    connect(side_, &SideBar::serialControl, &sessions_, &SessionStore::serialControl);
    connect(side_, &SideBar::portsScanned, &sessions_, &SessionStore::scanPorts);
    connect(side_, &SideBar::targetChanged, this, [this](const QString &peer) {
        if (!loading_)
            sessions_.current().target = peer;
    });
    connect(side_, &SideBar::fieldsEdited, this, [this] {
        if (loading_)
            return;
        const auto &s = sessions_.current();
        const auto fields = side_->fields();
        const auto selected = fields.value("ser_port").toString();
        if (s.open) {
            sessions_.reconfigure(fields);
        } else {
            if (s.retryMs && s.protocol == "Serial" && !selected.isEmpty()
                && selected != s.fields.value("ser_port").toString()) {
                sessions_.closeLink();
                side_->setFields(fields);
            }
            storeTab();
        }
        saveTimer_.start();
    });
    connect(side_->btn_open, &QPushButton::clicked, this, [this] {
        storeTab();
        statusBar()->clearMessage();
        const auto &s = sessions_.current();
        if (s.generation)
            sessions_.closeLink();
        else {
            if (s.protocol == "RTT")
                sessions_.current().fields["rtt_dll_path"] = settings_.value("rtt_dll_path");
            sessions_.openLink();
        }
    });
    connect(side_->btn_clear, &QPushButton::clicked, this, [this] {
        flushFrames();
        streams_.remove(loadedId_);
        terminalMode_->clear();
        sessions_.clear();
        output_->clear();
        output_->document()->setProperty("anchor", {});
        previous_.remove(loadedId_);
        rates_.remove(loadedId_);
        details_.remove(loadedId_);
        updateStats();
    });
    connect(side_->btn_save, &QPushButton::clicked, this, [this] {
        flushFrames();
        const auto name = QDateTime::currentDateTime().toString("'save_log_'yyyyMMdd_HHmmss'.log'");
        QString path = QFileDialog::getSaveFileName(this, trKey("dlg_save_data"),
            QDir(settings_.value("save_last_dir").toString()).filePath(name), trKey("filter_text_save"));
        if (path.isEmpty())
            return;
        QSaveFile file(path);
        auto bytes = output_->toPlainText().toUtf8();
        if (!file.open(QIODevice::WriteOnly | QIODevice::Text) || file.write(bytes) != bytes.size() || !file.commit()) {
            statusBar()->showMessage(trKey("err_save_failed").replace("{e}", file.errorString()), 3000);
        } else {
            settings_.setValue("save_last_dir", QFileInfo(path).absolutePath());
            statusBar()->showMessage(trKey("saved_to").replace("{path}", path), 3000);
        }
    });
    connect(side_->sw_wrap, &QAbstractButton::toggled, this, [this](bool enabled) {
        const auto mode = enabled ? QTextEdit::WidgetWidth : QTextEdit::NoWrap;
        for (auto *view : std::as_const(views_))
            view->setLineWrapMode(mode);
    });
    auto changed = [this] {
        if (loading_)
            return;
        flushFrames();
        storeTab();
        updateStats();
        saveTimer_.start();
    };
    connect(input_, &QTextEdit::textChanged, this, [this] {
        if (!loading_)
            saveTimer_.start();
    });
    for (auto *b : side_->findChildren<QAbstractButton *>())
        connect(b, &QAbstractButton::toggled, this, changed);
    for (auto *box : side_->findChildren<QComboBox *>())
        connect(box, &QComboBox::currentIndexChanged, this, changed);
    connect(side_->ed_max_lines, &QLineEdit::editingFinished, this, [this, changed] {
        bool valid;
        const auto text = side_->ed_max_lines->text().trimmed();
        const auto value = text.toInt(&valid);
        int n = output_->document()->maximumBlockCount();
        if (valid) {
            n = qBound(100, value, 1000000);
        } else {
            /* 纯数字超出 int 范围才钳位，无效文本不能截断当前文档。 */
            static const QRegularExpression integer(R"(\A[+-]?[0-9]+\z)");
            if (integer.match(text).hasMatch())
                n = text.startsWith('-') ? 100 : 1000000;
        }
        side_->ed_max_lines->setText(QString::number(n));
        settings_.setValue("max_lines", n);
        for (auto *document : std::as_const(documents_))
            document->setMaximumBlockCount(n);
        changed();
    });
    connect(side_->findChild<QLineEdit *>("ed_packet_timeout"), &QLineEdit::editingFinished, this, changed);
    connect(side_, &SideBar::pinChanged, this, [this] { saveTimer_.start(); });
    connect(side_->findChild<QAbstractButton *>("sw_log_file"), &QAbstractButton::clicked,
            this, &MainWindow::toggleLog);
    connect(side_->findChild<QComboBox *>("cb_log_split"), &QComboBox::currentTextChanged, this, changed);
    connect(splitter_, &QSplitter::splitterMoved, this, [this] { fitActions(); saveTimer_.start(); });
    return content;
}

/**
 * fitActions() - 根据实际排版宽度移动快速开始与发送按钮
 */
void MainWindow::fitActions()
{
    if (loading_ || !receiveCard_->isVisible())
        return;
    auto *layout = static_cast<QVBoxLayout *>(receiveCard_->layout());
    const bool inRow = receiveRow_->indexOf(quick_) >= 0;
    quick_->layout()->invalidate();
    receiveRow_->invalidate();
    int width = output_->width();
    int need = receiveRow_->sizeHint().width();
    if (!inRow)
        need += quick_->sizeHint().width() + divider_->sizeHint().width() + 2 * receiveRow_->spacing() + 12;
    if (inRow && width < need) {
        receiveRow_->removeWidget(quick_);
        layout->insertWidget(1, quick_);
        divider_->hide();
    } else if (!inRow && width >= need) {
        layout->removeWidget(quick_);
        receiveRow_->insertWidget(3, quick_);
        divider_->show();
    }
    const bool beside = editors_->indexOf(send_) >= 0;
    /* 英文字体较宽时，即使移走发送按钮，六个操作也可能放不下。 */
    const bool wrapped = extraActions_->count() != 0;
    int buttonsWidth = 5 * actions_->spacing();
    for (int i = 0; i < 6; ++i) {
        auto *item = wrapped && i >= 3 ? extraActions_->itemAt(i - 3) : actions_->itemAt(i);
        buttonsWidth += qMax(item->minimumSize().width(), item->sizeHint().width());
    }
    if ((width < buttonsWidth) != wrapped) {
        if (wrapped) {
            for (int i = 0; i < 3; ++i)
                actions_->insertItem(3 + i, extraActions_->takeAt(0));
            delete extraActions_->takeAt(0);
        } else {
            for (int i = 0; i < 3; ++i)
                extraActions_->addItem(actions_->takeAt(3));
            extraActions_->addStretch();
        }
    }
    need = buttonsWidth + qMax(send_->minimumWidth(), send_->sizeHint().width()) + actions_->spacing();
    if ((width < need) != beside) {
        (beside ? editors_ : actions_)->removeWidget(send_);
        (beside ? actions_ : editors_)->addWidget(send_);
    }
    /* 玻璃边框占两行像素，发送按钮独占底栏时缩短中间间距以对齐卡片底边。 */
    const int gap = isGlass() && actions_->indexOf(send_) >= 0 ? 8 : 10;
    if (sendRows_->spacing() != gap)
        sendRows_->setSpacing(gap);
}

/**
 * storeTab() - 在离开会话或保存前捕获当前草稿、选区和表单
 */
void MainWindow::storeTab()
{
    auto &s = sessions_.current();
    if (loading_ || s.id != loadedId_)
        return;
    auto *scroll = output_->verticalScrollBar();
    scrollPositions_[s.id] = scroll->value() == scroll->maximum() ? -1 : scroll->value();
    if (!s.generation) {
        s.fields = side_->fields();
        s.protocol = side_->cb_proto->currentText();
    }
    s.loopback = side_->sw_vconn_loop->isChecked();
    s.draft = input_->toPlainText();
    auto cursor = input_->textCursor();
    cursors_[s.id] = {cursor.anchor(), cursor.position()};
    auto &d = s.display;
    const auto *num = findChild<QComboBox *>("cb_numview_type");
    const auto pieces = num->currentText().toLower().split(' ');
    const QVariantList spec{pieces.value(0), pieces.value(1, "le")};
    const bool ansi = findChild<QAbstractButton *>("sw_ansi")->isChecked();
    const bool split = findChild<QAbstractButton *>("sw_line_split")->isChecked();
    const int newline = findChild<QComboBox *>("cb_line_nl")->currentIndex();
    const bool encodingChanged = d.value("encoding", "auto") != side_->cb_encoding->currentData();
    if (encodingChanged && triggers_)
        triggers_->resetSessionStreams(s.id);
    if (d.value("view", "text") != side_->cb_view_mode->currentData() || encodingChanged
        || (d.value("numview_on").toBool() && d.value("numview_spec").toList() != spec)
        || d.value("ansi_on").toBool() != ansi || d.value("line_split").toBool() != split
        || d.value("line_nl").toInt() != newline || d.value("terminal_on").toBool() != terminalMode_->active())
        resetStreams(s);
    if (d.value("ts_format").toString() != side_->cb_ts_format->currentData().toString())
        output_->document()->setProperty("anchor", {});
    d["numview_spec"] = spec;
    d["hexdump_on"] = side_->cb_view_mode->currentData() == "dump";
    d["numview_on"] = side_->cb_view_mode->currentData() == "num";
    d["hexdump_width"] = findChild<QComboBox *>("cb_hexdump_width")->currentText();
    d["ansi_on"] = ansi;
    d["line_nl"] = newline;
    d["line_split"] = split;
    d["log_split"] = findChild<QComboBox *>("cb_log_split")->currentText();
    logs_.resize(s.id, LiveLog::limit(d["log_split"].toString()));
    const auto selected = output_->textCursor();
    selections_[s.id] = {selected.anchor(), selected.position()};
    /* 数值和转储视图暂时接管显示，不能抹掉原配置独立保存的 HEX 开关。 */
    if (!d.value("numview_on").toBool() && !d.value("hexdump_on").toBool())
        d["rx_hex"] = side_->cb_view_mode->currentData() == "hex";
    d["view"] = side_->cb_view_mode->currentData();
    d["tx_hex"] = side_->sw_tx_hex->isChecked();
    d["encoding"] = side_->cb_encoding->currentData();
    d["append_nl_on"] = side_->sw_append_nl->isChecked();
    d["append_nl"] = side_->cb_append_nl->currentIndex();
    d["checksum"] = side_->cb_checksum->currentIndex();
    d["show_timestamp"] = side_->sw_show_timestamp->isChecked();
    d["packet_split"] = findChild<QAbstractButton *>("sw_packet_split")->isChecked();
    d["packet_timeout"] = findChild<QLineEdit *>("ed_packet_timeout")->text();
    d["ts_format"] = side_->cb_ts_format->currentData();
    d["freeze_view"] = side_->sw_freeze_view->isChecked();
    d["max_lines"] = QString::number(output_->document()->maximumBlockCount());
}

/**
 * loadTab() - 原子恢复当前会话，避免设置过程反写其他标签
 */
void MainWindow::loadTab()
{
    const auto &s = sessions_.current();
    QScopedValueRollback<bool> lock(loading_, true);
    const bool switched = s.id != loadedId_;
    if (switched) {
        /* 只同步排版即将显示的文档，后台接收仍由原有刷新队列处理。 */
        renderBatch(true, s.id);
        loadedId_ = s.id;
        const auto &d = s.display;
        findChild<QAbstractButton *>("sw_packet_split")->setChecked(d.value("packet_split").toBool());
        findChild<QLineEdit *>("ed_packet_timeout")->setText(d.value("packet_timeout", "20").toString());
        const auto mode = d.value("hexdump_on").toBool() ? "dump" : d.value("numview_on").toBool()
            ? "num" : d.value("rx_hex").toBool() ? "hex" : "text";
        selectValue(side_->cb_view_mode, d.value("view", mode));
        findChild<QAbstractButton *>("sw_ansi")->setChecked(d.value("ansi_on").toBool());
        findChild<QAbstractButton *>("sw_line_split")->setChecked(d.value("line_split").toBool());
        auto *lineMode = findChild<QComboBox *>("cb_line_nl");
        lineMode->setCurrentIndex(SettingValue::choice(d.value("line_nl"), lineMode->count()));
        findChild<QComboBox *>("cb_hexdump_width")->setCurrentText(d.value("hexdump_width", "16").toString());
        const auto spec = d.value("numview_spec").toList();
        auto type = spec.value(0, "u16").toString();
        if (!type.endsWith('8'))
            type += " " + spec.value(1, "le").toString().toUpper();
        findChild<QComboBox *>("cb_numview_type")->setCurrentText(type);
        auto *size = findChild<QComboBox *>("cb_log_split");
        size->setCurrentText(d.value("log_split", size->itemText(0)).toString());
        selectValue(side_->cb_encoding, d.value("encoding", "auto"));
        selectValue(side_->cb_ts_format, d.value("ts_format", "absolute"));
        side_->sw_show_timestamp->setChecked(d.value("show_timestamp").toBool());
        side_->sw_tx_hex->setChecked(d.value("tx_hex").toBool());
        side_->sw_append_nl->setChecked(d.value("append_nl_on").toBool());
        side_->cb_append_nl->setCurrentIndex(SettingValue::choice(d.value("append_nl"), side_->cb_append_nl->count()));
        side_->cb_checksum->setCurrentIndex(SettingValue::choice(d.value("checksum"), side_->cb_checksum->count()));
        side_->sw_freeze_view->setChecked(d.value("freeze_view").toBool());
        const auto globalLimit = saving_.isRunning() ? savingDefaults_.value("max_lines")
                                                     : settings_.value("max_lines");
        const auto limit = globalLimit.isValid() ? globalLimit : d.value("max_lines");
        side_->ed_max_lines->setText(QString::number(SettingValue::bounded(limit, 100, 1000000, 10000)));
        /* 草稿虽已删空，撤销记录也不能带入下一个标签。 */
        if (!s.draft.isEmpty() || !input_->document()->isEmpty()
            || input_->document()->isUndoAvailable() || input_->document()->isRedoAvailable())
            input_->setPlainText(s.draft);
        auto cursor = input_->textCursor();
        auto positions = cursors_.value(s.id, {int(s.draft.size()), int(s.draft.size())});
        cursor.setPosition(qMin(positions.first, int(s.draft.size())));
        cursor.setPosition(qMin(positions.second, int(s.draft.size())), QTextCursor::KeepAnchor);
        input_->setTextCursor(cursor);
        /* 保持文档绑定，切换时不再重新排版整段滚动历史。 */
        if (!views_.contains(s.id)) {
            auto *view = views_.isEmpty() ? output_ : newReceiver();
            views_.insert(s.id, view);
            documents_.insert(s.id, view->document());
        }
        auto *doc = documents_.value(s.id);
        const auto font = monoFont(fontSize_);
        if (doc->defaultFont() != font)
            doc->setDefaultFont(font);
        const int blocks = side_->ed_max_lines->text().toInt();
        if (doc->maximumBlockCount() != blocks)
            doc->setMaximumBlockCount(blocks);
        auto *next = views_.value(s.id);
        if (output_ != next) {
            const bool focused = output_->hasFocus();
            output_ = next;
            terminalMode_->setOutput(next);
            receiveTools_->setOutput(next);
            receivers_->setCurrentWidget(next);
            if (focused)
                next->setFocus();
        }
        const auto wrap = side_->sw_wrap->isChecked() ? QTextEdit::WidgetWidth : QTextEdit::NoWrap;
        if (output_->lineWrapMode() != wrap)
            output_->setLineWrapMode(wrap);
        auto *scroll = output_->verticalScrollBar();
        if (selections_.contains(s.id)) {
            const auto range = selections_.value(s.id);
            auto sel = output_->textCursor();
            const int last = output_->document()->characterCount() - 1;
            sel.setPosition(qMin(range.first, last));
            sel.setPosition(qMin(range.second, last), QTextCursor::KeepAnchor);
            if (sel != output_->textCursor() || sel.anchor() != output_->textCursor().anchor())
                output_->setTextCursor(sel);
        }
        const int y = scrollPositions_.value(s.id, -1);
        scroll->setValue(y < 0 ? scroll->maximum() : y);
    }
    syncLink(sessions_.currentIndex(), switched);
    receiveTools_->sync();
}

/**
 * syncLink() - 保持后台连接目标和当前表单互不干扰
 * @index: 发生改变的会话下标
 * @restoreFields: 是否切换会话或收到端点确认的参数
 */
void MainWindow::syncLink(int index, bool restoreFields)
{
    const auto &s = sessions_.at(index);
    QScopedValueRollback<bool> guard(loading_, true);
    const auto previous = renderedGeneration_.value(s.id);
    if (s.generation != previous) {
        renderBatch(true, s.id);
        resetStreams(s);
        renderedGeneration_[s.id] = s.generation;
    }
    if (s.protocol == "TCP Server" && streams_.contains(s.id)) {
        for (const auto &source : streams_[s.id].sources.keys()) {
            if (!s.peers.contains(source)) {
                renderBatch(true, s.id);
                flushSource(s, source);
            }
        }
    }
    if (s.retryMs) {
        logs_.stop(s.id, true);
    } else if (previous && !s.generation && logs_.requested(s.id)) {
        logs_.remember(s.id, sessions_.preferences(index));
        logs_.stop(s.id);
        reprompt_.insert(s.id);
    } else if (s.open && logs_.requested(s.id)) {
        const auto error = logs_.resume(s.id);
        if (!error.isEmpty())
            statusBar()->showMessage(error, 4000);
    }
    sendTools_->sync();
    refreshTabs();
    if (index != sessions_.currentIndex())
        return;
    if (restoreFields) {
        auto fields = s.fields;
        fields["net_proto"] = s.protocol;
        fields["vconn_loopback"] = s.loopback;
        if (saving_.isRunning()) {
            for (const QString &key : {"serial_dtr", "serial_rts", "auto_reconnect"})
                if (!fields.contains(key))
                    fields.insert(key, savingDefaults_.value(key));
        }
        side_->setFields(fields);
    }
    side_->setLinkState(s.state());
    side_->setPeers(s.peers, s.target, s.hadClient);
    side_->setLines(s.lines);
    /* 普通连接保留演示入口，点击时由连接所有权检查保护原会话。 */
    quickVirtual_->setEnabled(!s.generation || s.protocol != "Virtual");
    terminalMode_->sync();
    reply_->setCheckable(true);
    reply_->setChecked(s.otherPreferences.value("ar_enabled").toBool());
    logState();
    if (s.open && (reprompt_.contains(s.id) || pendingPeriods_.contains(s.id))) {
        QTimer::singleShot(0, this, [this, id = s.id, generation = s.generation] {
            auto valid = [&] {
                const auto &current = sessions_.current();
                return current.id == id && current.open && current.generation == generation;
            };
            if (!valid() || restoringTasks_)
                return;
            QScopedValueRollback<bool> restoring(restoringTasks_, true);
            if (reprompt_.contains(id))
                toggleLog(true);
            if (valid() && pendingPeriods_.remove(id)) {
                const auto question = uiLanguage() == "en" ? "Resume periodic sending with the current draft?"
                    : uiLanguage() == "zh_tw" ? "使用目前草稿恢復定時傳送？" : "使用当前草稿恢复定时发送？";
                const auto answer = QMessageBox::question(this, windowTitle(), question,
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
                if (answer == QMessageBox::Yes && valid())
                    side_->findChild<QAbstractButton *>("sw_period")->setChecked(true);
                saveTimer_.start();
            }
        });
    }
    updateStats();
    saveTimer_.start();
}

/**
 * sendDraft() - 提交普通文本或 HEX，出错时保留原稿
 */
void MainWindow::sendDraft()
{
    sendTools_->sendDraft();
}

/**
 * redraw() - 刷新所有会话的历史文字颜色，保留选区和文本内容
 */
void MainWindow::redraw()
{
    for (auto *doc : std::as_const(documents_)) {
        QTextCursor cursor(doc);
        cursor.beginEditBlock();
        for (auto block = doc->begin(); block.isValid(); block = block.next()) {
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                const auto part = it.fragment();
                auto format = part.charFormat();
                const auto role = format.property(QTextFormat::UserProperty).toString();
                if (role.isEmpty())
                    continue;
                format = TerminalMode::colors(format, true, role);
                cursor.setPosition(part.position());
                cursor.setPosition(part.position() + part.length(), QTextCursor::KeepAnchor);
                cursor.setCharFormat(format);
            }
        }
        cursor.endEditBlock();
    }
}

/**
 * buildStatus() - 构建连接指示、读写计数和版本栏
 */
void MainWindow::buildStatus()
{
    auto *bar = statusBar();
    bar->setSizeGripEnabled(false);
    bar->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(bar, &QWidget::customContextMenuRequested, this, &MainWindow::statMenu);
    bar->setContentsMargins(20, 0, 20, 0);
    bar->addWidget(state_ = new QLabel);
    state_->setContentsMargins(0, 0, 2, 0);
    bar->addWidget(new QLabel("│"));
    bar->addWidget(rx_ = new QLabel);
    bar->addWidget(new QLabel("│"));
    bar->addWidget(tx_ = new QLabel);
    for (auto *stat : {rx_, tx_}) {
        stat->setCursor(Qt::PointingHandCursor);
        stat->setToolTip(trKey("stat_jump_tip"));
    }
    logPath_ = new QLabel;
    logPath_->hide();
    bar->addPermanentWidget(logPath_);
    version_ = new QLabel("v" + catalog()["version"].toString());
    version_->setToolTip("CommTool v" + catalog()["version"].toString());
    version_->setCursor(Qt::PointingHandCursor);
    bar->addPermanentWidget(version_);
    statsTimer_.setSingleShot(true);
    statsTimer_.setInterval(100);
    statsTimer_.setObjectName("StatusRefresh");
    connect(&statsTimer_, &QTimer::timeout, this, &MainWindow::updateStats);
    connect(&rateTimer_, &QTimer::timeout, this, [this] {
        for (int i = 0; i < sessions_.count(); ++i) {
            const auto &s = sessions_.at(i);
            QList<quint64> now{s.rxBytes, s.rxPackets, s.txBytes, s.txPackets};
            auto then = previous_.value(s.id, {0, 0, 0, 0});
            previous_[s.id] = now;
            for (int n = 0; n < now.size(); ++n)
                now[n] -= qMin(now[n], then[n]);
            rates_[s.id] = now;
            const auto wall = QDateTime::currentMSecsSinceEpoch();
            auto &directions = details_[s.id];
            for (int i = 0; i < 2; ++i) {
                auto &d = directions[i];
                if (s.rxPackets || s.txPackets)
                    d.sampleMs = wall;
                d.peakBytes = qMax(d.peakBytes, now[2 * i]);
                d.peakPackets = qMax(d.peakPackets, now[2 * i + 1]);
                if (d.recent.size() == 60)
                    d.recent.removeFirst();
                d.recent.append(now[2 * i]);
            }
        }
        updateStats();
    });
    rateTimer_.start(1000);
}

/**
 * statTip() - 按需生成当前会话状态栏提示，避免在收发路径中排版长文本
 * @tx: 为真时显示发送统计，为假时显示接收统计
 *
 * Return: 当前语言下的统计摘要，串口接收以读取块为单位。
 */
QString MainWindow::statTip(bool tx) const
{
    const auto &s = sessions_.at(sessions_.currentIndex());
    const auto d = details_.value(s.id)[tx ? 1 : 0];
    const auto rates = rates_.value(s.id);
    const bool chunks = !tx && s.protocol == "Serial";
    const auto packets = tx ? s.txPackets : s.rxPackets;
    const auto bytes = tx ? s.txBytes : s.rxBytes;
    const auto unit = trKey(chunks ? "stat_chunk_rate_unit" : "stat_pps_unit");
    QStringList lines{trKey(tx ? "stat_tip_tx" : "stat_tip_rx"),
                      trKey(chunks ? "stat_serial_rx_note" : "stat_tip_packet_note")};
    auto add = [&](const QString &key, const QString &value) {
        lines << trKey(key) + ": " + value;
    };
    add("stat_total", byteCount(bytes));
    add(chunks ? "stat_read_chunks" : "stat_packets", QString::number(packets));
    add("stat_rate", byteCount(rates.value(tx ? 2 : 0)) + "/s");
    add(chunks ? "stat_chunk_rate" : "stat_pps", QString::number(rates.value(tx ? 3 : 1)) + " " + unit);
    add("stat_errors", QString::number(tx ? s.txErrors : s.rxErrors));
    add("stat_timeouts", QString("seq=%1 mbm=%2 conn=%3")
        .arg(s.seqTimeouts).arg(s.mbTimeouts).arg(s.connTimeouts));
    add("stat_peak", byteCount(d.peakBytes) + "/s");
    add(chunks ? "stat_peak_chunk_rate" : "stat_peak_pps", QString::number(d.peakPackets) + " " + unit);
    if (packets) {
        add("stat_size", QString("min=%1 avg=%2 max=%3")
            .arg(d.smallest).arg(double(bytes) / packets, 0, 'f', 1).arg(d.largest));
        QStringList hist;
        const QStringList bins{"<=16", "<=64", "<=256", "<=1024", "<=4096", ">4096"};
        for (int i = 0; i < bins.size(); ++i)
            hist << bins.at(i) + ":" + QString::number(d.sizes[i]);
        add("stat_size_hist", hist.join(' '));
    }
    if (!d.recent.isEmpty()) {
        quint64 sum = 0;
        for (auto count : d.recent)
            sum += count;
        add("stat_avg_rate_1m", byteCount(sum / d.recent.size()) + "/s");
    }
    lines << trKey("stat_jump_tip");
    return tipHtml(lines.join('\n'));
}

/**
 * updateStats() - 仅显示当前标签的连接状态、累计数和最近一秒速率
 */
void MainWindow::updateStats()
{
    statsTimer_.stop();
    const auto &s = sessions_.current();
    const bool serial = s.protocol == "Serial";
    QString status;
    if (!s.open)
        status = trKey(s.retryMs ? "session_tip_reconnecting" : s.generation ? "net_connecting" : "state_closed");
    else if (serial)
        status = "● " + s.endpoint + " @ " + s.fields.value("ser_baud").toString();
    else if (s.protocol == "BLE") {
        const auto addr = s.fields.value("ble_address").toString();
        const auto name = s.fields.value("ble_name").toString();
        status = trKey("ble_connected").replace("{name}", name.isEmpty() ? addr : name)
            .replace("{addr}", addr).replace("{mtu}", s.endpoint.section("MTU ", -1));
    } else if (s.protocol == "RTT") {
        status = trKey(s.lines.value("rtt_ready", true).toBool() ? "rtt_connected" : "rtt_waiting_cb")
            .replace("{dev}", s.fields.value("rtt_device").toString())
            .replace("{ch}", s.fields.value("rtt_channel", "0").toString());
    } else if (s.protocol == "Virtual")
        status = trKey(s.loopback ? "vconn_state_loop" : "vconn_state");
    else {
        const auto key = s.protocol == "TCP Client" ? "net_connected"
                       : s.protocol == "TCP Server" ? "net_listening"
                       : s.protocol == "UDP" ? "net_udp_bound" : "net_group_joined";
        status = trKey(key).replace("{addr}", s.endpoint).replace("{proto}", "TCP");
    }
    state_->setText(status);
    const QString style = "color:" + (s.open ? QString("#34C759") : uiColor("danger")) + ";";
    if (state_->styleSheet() != style)
        state_->setStyleSheet(style);
    auto rate = rates_.value(s.id);
    auto stat = [&](int offset, quint64 bytes, quint64 packets, bool chunks) {
        return byteCount(bytes) + " · " + QString::number(packets) + " "
            + trKey(chunks ? "stat_chunk_unit" : "stat_pkt_unit") + " · "
            + byteCount(rate.value(offset)) + "/s · " + QString::number(rate.value(offset + 1)) + " "
            + trKey(chunks ? "stat_chunk_rate_unit" : "stat_pps_unit");
    };
    auto rx = "RX " + stat(0, s.rxBytes, s.rxPackets, serial);
    auto tx = "TX " + stat(2, s.txBytes, s.txPackets, false);
    if (s.rxErrors)
        rx += QString(" · ERR %1").arg(s.rxErrors);
    if (s.txErrors)
        tx += QString(" · ERR %1").arg(s.txErrors);
    if (serial && (s.gapGroups || s.display.value("packet_split").toBool()))
        rx += " · " + trKey("stat_gap_groups").replace("{n}", QString::number(s.gapGroups));
    if (serial && (s.protocolFrames || (frameTools_ && frameTools_->splitting())))
        rx += " · " + trKey("stat_protocol_frames").replace("{n}", QString::number(s.protocolFrames));
    rx_->setText(rx);
    tx_->setText(tx);
}
