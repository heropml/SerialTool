/*
 * main_window.cpp - 组装窗口、持久化和跨工作区的界面事件。
 *
 * 所有事件由 GUI 线程分发。原版设置只从预览目录中的副本读取。
 */
#include "ui/main_window.h"
#include "project/project.h"
#include "session/setting_value.h"
#include "ui/update_tools.h"
#include "ui/structured_tools.h"
#include <QHelpEvent>
#include <QToolTip>
#include "ui/appearance.h"
#include "ui/controls.h"
#include "ui/sidebar.h"
#include "ui/send_tools.h"
#include "ui/receive_tools.h"
#include "ui/terminal_mode.h"
#include "ui/device_center.h"
#include "ui/frame_tools.h"
#include "ui/modbus_tools.h"
#include "ui/toolbox.h"
#include "ui/script_tools.h"
#include "ui/sequence_tools.h"
#include "ui/reply_tools.h"
#include "ui/trigger_tools.h"
#include <QApplication>
#include <QCloseEvent>
#include <QGraphicsEffect>
#include <QInputMethod>
#include <QMimeData>
#include <QJsonArray>
#include <QMouseEvent>
#include <QScopedValueRollback>
#include <QSplitter>
#include <QStackedLayout>
#include <QStatusBar>
#include <QTextEdit>
#include <QWindow>
#include <QScreen>
#include <QHoverEvent>
#include <QtConcurrentRun>
#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#include <dwmapi.h>

/**
 * tintTitle() - 将已创建的子窗系统标题栏同步到当前主题
 * @widget: Qt 持有的窗口或子控件，不主动创建原生句柄
 */
static void tintTitle(QWidget *widget)
{
    if (!widget || !widget->isWindow() || !widget->internalWinId()
        || (widget->windowType() != Qt::Dialog && widget->windowType() != Qt::Window)
        || widget->windowFlags().testFlag(Qt::FramelessWindowHint))
        return;
    const BOOL dark = uiColor("mode") == "dark";
    const auto handle = reinterpret_cast<HWND>(widget->internalWinId());
    if (FAILED(DwmSetWindowAttribute(handle, 20, &dark, sizeof(dark))))
        DwmSetWindowAttribute(handle, 19, &dark, sizeof(dark));
    if (widget->isVisible())
        SetWindowPos(handle, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE
                     | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    RedrawWindow(handle, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_NOCHILDREN);
}
#endif

/**
 * serialFailure() - 为驱动或系统报错提供本地化的串口操作提示
 * @reason: 原始报错或统一错误键，保留无法分类的错误
 * @wasOpen: 为真时显示传输中断提示
 *
 * Return: 当前窗口语言的提示文本。
 */
static QString serialFailure(const QString &reason, bool wasOpen)
{
    const auto error = reason.toLower();
    QString hint;
    if (error.contains("clearcommerror") || error.contains("disconnected") || error.contains("i/o error")
        || error.contains("device was removed") || error.contains("broken pipe")
        || error.contains("errno 32]") || error.contains("errno 104]")
        || error.contains("errno 5]") || error.contains("设备不识别"))
        hint = "err_hint_disconnected";
    else if (error.contains("permission") || error.contains("denied") || error.contains("busy")
             || error.contains("could not exclusively lock") || error.contains("errno 13]")
             || error.contains("in use") || error.contains("拒绝") || error.contains("占用"))
        hint = "err_hint_permission";
    else if (error.contains("no such file") || error.contains("not found") || error.contains("cannot find")
             || error.contains("filenotfound") || error.contains("errno 2]")
             || error.contains("找不到") || error.contains("不存在"))
        hint = "err_hint_port_missing";
    const auto detail = hint.isEmpty() ? trKey(reason) : trKey(hint) + " · " + reason;
    return trKey(wasOpen ? "err_serial_runtime" : "err_open_failed").replace("{e}", detail);
}

MainWindow::MainWindow(QSettings &settings, int slotNumber, const QByteArray &switchGeometry)
    : settings_(settings), slot_(slotNumber), sessions_(this)
{
#ifndef Q_OS_MACOS
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowMinMaxButtonsHint);
    setAttribute(Qt::WA_Hover);
#endif
    resize(1140, 740);
    setMinimumSize(960, 600);
    setUiLanguage(settings_.value("language", "zh").toString());
    fontSize_ = SettingValue::bounded(settings_.value("recv_font_size"), 7, 28, 10);
    const bool restored = sessions_.restore(settings_);
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto &s = sessions_.at(i);
        if (s.otherPreferences.value("period_on").toBool())
            pendingPeriods_.insert(s.id);
        if (s.otherPreferences.value("log_wanted").toBool())
            reprompt_.insert(s.id);
    }
    if (!restored && settings_.contains("autoreply_on") && !settings_.value("modbus_master_on").toBool())
        sessions_.current().otherPreferences["ar_enabled"] = settings_.value("autoreply_on").toBool();
    auto *central = appearance().createBackdrop(this);
    central->setObjectName("Central");
    setCentralWidget(central);
    auto *root = new QVBoxLayout(central);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    root->addWidget(titleBar_ = buildTitle());
    root->addWidget(buildWorkbench());
    auto *host = new QWidget;
    host->setObjectName("WorkspaceHost");
    pages_ = new QStackedLayout(host);
    pages_->setContentsMargins(0, 0, 0, 0);
    root->addWidget(host, 1);
    pages_->addWidget(buildTerminal());
    refreshQuickRecent();
    int currentPage = 0;
    for (int i = 1; i < navigation_.size(); ++i) {
        const auto id = navigation_[i]->property("page").toString();
        pages_->addWidget(buildWorkspace(id));
        if (id == settings_.value("active_workspace").toString())
            currentPage = i;
    }
    buildStatus();
    sendTools_ = new SendTools(sessions_, settings_, side_, input_, multi_, actions_, this);
    receiveTools_ = new ReceiveTools(sessions_, settings_, side_, output_, receiveRow_, this);
    terminalMode_ = new TerminalMode(sessions_, settings_, side_, input_, output_, editors_, this);
    auto notify = [this](const QString &text) { statusBar()->showMessage(text, 3500); };
    connect(sendTools_, &SendTools::notice, this, notify);
    connect(sendTools_, &SendTools::historyChanged, this, [this] { saveTimer_.start(); });
    connect(receiveTools_, &ReceiveTools::notice, this, notify);
    connect(receiveTools_, &ReceiveTools::importSettings, this, [this] { transferSettings(true); });
    connect(receiveTools_, &ReceiveTools::exportSettings, this, [this] { transferSettings(false); });
    connect(terminalMode_, &TerminalMode::notice, this, notify);
    connect(side_->findChild<QAbstractButton *>("sw_terminal"), &QAbstractButton::toggled,
            receiveTools_, &ReceiveTools::sync);
    connect(terminalMode_, &TerminalMode::screenCleared, receiveTools_, &ReceiveTools::clearMarks);
    connect(terminalMode_, &TerminalMode::entering, sendTools_, &SendTools::stopAll);
    connect(terminalMode_, &TerminalMode::switching, this, &MainWindow::flushFrames);
    connect(terminalMode_, &TerminalMode::logged, this,
            [this](const QString &id, const QString &text, bool) { logText(id, text, false); });
    /* 独立复用一个写入线程，不与其他工具的耗时任务竞争全局线程池。 */
    savePool_.setMaxThreadCount(1);
    savePool_.setExpiryTimeout(-1);
    saveTimer_.setParent(this);
    saveTimer_.setSingleShot(true);
    saveTimer_.setInterval(750);
    /* 连续切换或输入时也定期保存，空闲窗口不做文件写入。 */
    auto *checkpoint = new QTimer(this);
    checkpoint->setObjectName("Checkpoint");
    saveTimer_.setObjectName("SaveSettings");
    connect(checkpoint, &QTimer::timeout, this, [this] {
        if (saveTimer_.isActive() && !loading_) {
            saveTimer_.stop();
            save(true);
        }
    });
    checkpoint->start(5000);
    connect(&saveTimer_, &QTimer::timeout, this, [this] { save(true); });
    connect(&saving_, &QFutureWatcher<bool>::finished, this, [this] {
        if (!saving_.result())
            statusBar()->showMessage(trKey("profile_save_fail_title"), 4000);
    });
    connect(&systemTimer_, &QTimer::timeout, this, [this] { applyStyle(false); });
    connect(sendTools_, &SendTools::scheduleChanged, this, [this] {
        refreshTabs();
        saveTimer_.start();
    });
    connect(&sessions_, &SessionStore::taskChanged, this, &MainWindow::refreshTabs);
    connect(&sessions_, &SessionStore::changed, this, &MainWindow::loadTab);
    connect(&sessions_, &SessionStore::linkUpdated, this, &MainWindow::syncLink);
    connect(&sessions_, &SessionStore::serialConfigured, this, [this](int index) {
        if (index == sessions_.currentIndex()) {
            const auto fields = sessions_.at(index).fields;
            const auto params = fields.value("ser_baud").toString() + " "
                    + fields.value("ser_databits", 8).toString()
                    + fields.value("ser_parity", "N").toString().left(1).toUpper()
                    + fields.value("ser_stopbits", 1).toString();
            statusBar()->showMessage(trKey("live_params_applied").replace("{p}", params), 3000);
        }
    });
    connect(&sessions_, &SessionStore::linkError, this, [this](int index, const QString &reason, bool wasOpen) {
        const auto &s = sessions_.at(index);
        auto text = trKey(reason).replace("{port}", s.fields.value("ser_port").toString());
        if (reason == "session_conflict")
            text.replace("{name}", tabs_->tabText(sessions_.errorDetail().toInt() - 1));
        else if (s.protocol == "Serial" && !s.open && reason != "serial_removed" && reason != "err_no_port")
            text = serialFailure(reason, wasOpen);
        else if (!wasOpen && !s.open && (reason.startsWith("err_hint_") || reason == "err_conn_timeout"
                                        || reason == "err_not_local_ip" || reason.startsWith("SocketError "))) {
            if (s.protocol == "TCP Client")
                text = trKey("err_connect_failed").replace("{e}", text);
            else if (s.protocol == "TCP Server")
                text = trKey("err_listen_failed").replace("{e}", text);
            else if (s.protocol.startsWith("UDP"))
                text = trKey("err_bind_failed").replace("{e}", text);
        }
        if (s.retryMs)
            text += " · " + trKey("auto_reconnect_in").replace("{sec}", QString::number(s.retryMs / 1000.));
        if (index != sessions_.currentIndex())
            text.prepend(tabs_->tabText(index) + " · ");
        statusBar()->showMessage(text, 4000);
    });
    renderTimer_.setObjectName("RenderBatch");
    renderTimer_.setSingleShot(true);
    renderTimer_.setTimerType(Qt::PreciseTimer);
    connect(&renderTimer_, &QTimer::timeout, this, [this] { renderBatch(false); });
    connect(&sessions_, &SessionStore::traffic, this, &MainWindow::queueFrame);
    initProtocol();
    initData();
    initLinks();
    selectPage(currentPage);
    /* 早期 Qt 6 将换行保存在会话中，缺少全局键时只迁移当前会话的选择。 */
    const auto wrap = settings_.value("wrap", sessions_.current().display.value("wrap", true));
    side_->sw_wrap->setChecked(QStringList{"1", "true", "yes", "on"}.contains(wrap.toString().trimmed().toLower()));
    loadTab();
    retranslate();
    applyStyle(true);
    side_->sec_recv_more->setChecked(settings_.value("recv_more", false).toBool());
    side_->sec_send_term->setChecked(settings_.value("send_term", false).toBool());
    terminalMode_->sync();
    const auto saved = switchGeometry.isEmpty() ? settings_.value("geometry").toByteArray() : switchGeometry;
    if (!saved.isEmpty() && restoreGeometry(saved)
        && !isMaximized() && !isFullScreen()) {
        /* 副屏拔出或缩放变化后，标题栏必须仍有可拖动的区域。 */
        bool reachable = false;
        const QRect title(pos(), QSize(width(), 36));
        for (auto *screen : QGuiApplication::screens()) {
            const auto overlap = screen->availableGeometry().intersected(title);
            reachable |= overlap.width() >= 120 && overlap.height() >= 24;
        }
        if (!reachable && screen()) {
            const auto area = screen()->availableGeometry();
            resize(size().boundedTo(area.size()));
            move(area.left() + qMax(0, (area.width() - width()) / 2),
                 area.top() + qMax(0, (area.height() - height()) / 2));
        }
    }
    if (settings_.contains("h_splitter"))
        splitter_->restoreState(settings_.value("h_splitter").toByteArray());
    side_->setPinned(!settings_.value("sidebar_autohide", false).toBool());
    loading_ = false;
    /* 早期 INI 没有 sessions_v1，按原版单会话的平铺键迁移。 */
    if (!restored && !settings_.contains("sessions_v1")
        && (settings_.contains("net_proto") || settings_.contains("send_text")
            || settings_.contains("ser_port") || settings_.contains("rx_hex"))) {
        QVariantMap legacy;
        for (const auto &key : Project::keys())
            if (settings_.contains(key))
                legacy[key] = settings_.value(key);
        applyTerminalSettings(legacy);
    }
    initDesktop();
    qApp->installEventFilter(this);
    QTimer::singleShot(0, this, &MainWindow::fitActions);
    QTimer::singleShot(0, this, &MainWindow::restoreProject);
}

/**
 * retranslate() - 翻译固定键和菜单，不更改连接、草稿或自定义标签
 */
void MainWindow::retranslate()
{
    QScopedValueRollback<bool> guard(loading_, true);
    QString title = trKey("app_title");
    if (slot_ > 1)
        title += QString(" (%1)").arg(slot_);
    setWindowTitle(title);
    title_->setText(title);
    for (auto *item : findChildren<QWidget *>()) {
        const auto key = item->property("ui_key").toString();
        if (!key.isEmpty())
            item->setProperty("text", trKey(key));
        auto tip = item->property("ui_tip").toString();
        if (tip.isEmpty() && !key.isEmpty() && trKey(key + "_tip") != key + "_tip")
            tip = key + "_tip";
        if (!tip.isEmpty())
            item->setToolTip(tipHtml(trKey(tip)));
    }
    for (auto *box : {skin_, palette_, glassMode_, classicMode_}) {
        const QSignalBlocker blocker(box);
        const bool mode = box == glassMode_ || box == classicMode_;
        for (int i = 0; i < box->count(); ++i)
            box->setItemText(i, trKey((mode ? "appearance_" : "theme_") + box->itemData(i).toString()));
        box->setToolTip(tipHtml(trKey(mode ? "appearance_tip" : box == skin_ ? "theme_tip" : "classic_palette_tip")));
    }
    input_->setPlaceholderText(trKey("send_placeholder"));
    findChild<QComboBox *>("KeywordGroup")->setItemText(0, trKey("kw_group_off"));
    for (int i = 0; i < templates_->count(); ++i)
        templates_->setItemText(i, trKey(catalog()["templates"][i]["label"].toString()));
    updatePreview();
}

/**
 * applyStyle() - 更新背景、经典预览、卡片、图标和历史日志角色
 * @force: 语言或用户选择变化时强制重排，系统轮询时跳过未变的外观
 */
void MainWindow::applyStyle(bool force)
{
    const bool classic = skin_->currentIndex() == 0;
    const auto id = (classic ? palette_ : skin_)->currentData().toString();
    const auto mode = (classic ? classicMode_ : glassMode_)->currentData().toString();
    QScopedValueRollback<bool> guard(loading_, true);
    palette_->setVisible(classic);
    classicMode_->setVisible(classic);
    glassMode_->setVisible(!classic);
    const bool watchPalette = mode == "system" || id == "moonlight";
    if (watchPalette && !systemTimer_.isActive())
        systemTimer_.start(2000);
    else if (!watchPalette)
        systemTimer_.stop();
    appearance().apply(this, id, mode);
    const auto stamp = id + mode + uiColor("mode") + uiColor("accent");
    if (stamp == themeStamp_ && !force)
        return;
    themeStamp_ = stamp;
#ifdef Q_OS_WIN
    for (auto *child : findChildren<QWidget *>())
        if (child->isWindow() && child->isVisible())
            tintTitle(child);
#endif
    if (classic) {
        for (int i = 0; i < palette_->count(); ++i)
            palette_->setItemIcon(i, appearance().paletteIcon(palette_->itemData(i).toString(), mode));
    }
    title_->setStyleSheet("background:transparent;color:" + uiColor("text_sec"));
    legend_->setText(QString("<span style='color:%1'>%2</span>&nbsp;&nbsp;<span style='color:%3'>%4</span>")
                     .arg(uiColor("text_sec"), trKey("legend_rx"), uiColor("tx"), trKey("legend_tx")));
    send_->setIcon(actionIcon("send"));
    receiveCard_->graphicsEffect()->setEnabled(classic);
    side_->refresh();
    if (terminalMode_)
        terminalMode_->sync();
    if (receiveTools_)
        receiveTools_->refresh();
    if (sendTools_)
        sendTools_->refresh();
    refreshProtocol();
    refreshTabs();
    updateStats();
    redraw();
    for (int i = 0; i < 3; ++i) {
        auto *a = multi_->itemAt(i)->widget();
        auto *b = actions_->itemAt(i)->widget();
        for (auto *w : {a, b}) {
            w->setMinimumWidth(0);
            w->setMaximumWidth(QWIDGETSIZE_MAX);
            w->ensurePolished();
        }
        int width = qMax(i == 2 ? 110 : 0, qMax(a->sizeHint().width(), b->sizeHint().width()));
        a->setFixedWidth(width);
        b->setFixedWidth(width);
    }
    QTimer::singleShot(0, this, &MainWindow::fitActions);
    saveTimer_.start();
}


#ifdef Q_OS_WIN
/**
 * nativeEvent() - 按所在显示器工作区最大化并交给系统处理边缘缩放
 * @type: Qt 原生事件类型
 * @message: 平台插件在回调期间持有的 MSG 指针
 * @result: 接管消息时写入的系统返回值
 *
 * Return: 本窗口已处理消息时为真。
 */
bool MainWindow::nativeEvent(const QByteArray &type, void *message, qintptr *result)
{
    const auto *msg = static_cast<const MSG *>(message);
    if (msg->message == WM_GETMINMAXINFO) {
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (GetMonitorInfoW(MonitorFromWindow(msg->hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
            auto *info = reinterpret_cast<MINMAXINFO *>(msg->lParam);
            const auto &work = monitor.rcWork;
            info->ptMaxPosition = {work.left - monitor.rcMonitor.left, work.top - monitor.rcMonitor.top};
            info->ptMaxSize = {work.right - work.left, work.bottom - work.top};
            info->ptMinTrackSize = {qRound(minimumWidth() * devicePixelRatioF()),
                                    qRound(minimumHeight() * devicePixelRatioF())};
            *result = 0;
            return true;
        }
    } else if (msg->message == WM_NCHITTEST && !isMaximized() && !isFullScreen()) {
        RECT bounds{};
        POINT point{short(LOWORD(msg->lParam)), short(HIWORD(msg->lParam))};
        if (GetWindowRect(msg->hwnd, &bounds) && PtInRect(&bounds, point)) {
            const int edge = qRound(5 * devicePixelRatioF());
            const int x = point.x < bounds.left + edge ? 0 : point.x >= bounds.right - edge ? 2 : 1;
            const int y = point.y < bounds.top + edge ? 0 : point.y >= bounds.bottom - edge ? 2 : 1;
            static constexpr int hits[3][3] = {{HTTOPLEFT, HTTOP, HTTOPRIGHT},
                                               {HTLEFT, HTCLIENT, HTRIGHT},
                                               {HTBOTTOMLEFT, HTBOTTOM, HTBOTTOMRIGHT}};
            if (x != 1 || y != 1) {
                *result = hits[y][x];
                return true;
            }
        }
    }
    return QMainWindow::nativeEvent(type, message, result);
}

#endif

/**
 * eventFilter() - 处理窗口边缘缩放、标题拖动和普通发送快捷键
 * @object: 接收事件的控件
 * @event: 事件循环持有的输入
 *
 * Return: 接管事件时为真，其他情况由 Qt 继续分发。
 */
bool MainWindow::eventFilter(QObject *object, QEvent *event)
{
#ifdef Q_OS_WIN
    if (event->type() == QEvent::Show || event->type() == QEvent::PaletteChange)
        tintTitle(qobject_cast<QWidget *>(object));
#elif !defined(Q_OS_MACOS)
    if (object == this && event->type() == QEvent::HoverMove) {
        const auto pos = static_cast<QHoverEvent *>(event)->position().toPoint();
        const bool left = pos.x() < 5, top = pos.y() < 5;
        const bool horizontal = left || pos.x() >= width() - 5;
        const bool vertical = top || pos.y() >= height() - 5;
        if (isMaximized() || isFullScreen() || (!horizontal && !vertical)) {
            if (testAttribute(Qt::WA_SetCursor))
                unsetCursor();
        } else {
            const auto shape = horizontal && vertical ? (left == top ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor)
                                                      : horizontal ? Qt::SizeHorCursor : Qt::SizeVerCursor;
            if (cursor().shape() != shape)
                setCursor(shape);
        }
    }
#endif
    if (object == receiveCard_ && (event->type() == QEvent::Resize || event->type() == QEvent::Show))
        QTimer::singleShot(0, this, &MainWindow::fitActions);
    if (object == reply_ && event->type() == QEvent::MouseButtonDblClick
        && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
        replyTimer_.stop();
        reply_->setDown(false);
        toggleReply();
        return true;
    }
    if (object == input_ && terminalMode_->handle(event))
        return true;
    if (object == input_->viewport() && (event->type() == QEvent::DragEnter || event->type() == QEvent::Drop
                                        || event->type() == QEvent::DragMove)) {
        auto *drop = static_cast<QDropEvent *>(event);
        const auto urls = drop->mimeData()->urls();
        if (urls.size() == 1 && urls.first().isLocalFile()) {
            drop->acceptProposedAction();
            if (event->type() == QEvent::Drop)
                readFile(urls.first().toLocalFile());
            return true;
        }
    }
    if (object == version_ && event->type() == QEvent::MouseButtonPress
        && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
        openTool("about");
        return true;
    }
    if (object == rx_ || object == tx_) {
        if (event->type() == QEvent::ToolTip) {
            const auto *help = static_cast<QHelpEvent *>(event);
            QToolTip::showText(help->globalPos(), statTip(object == tx_), object == tx_ ? tx_ : rx_);
            return true;
        }
        if (event->type() == QEvent::MouseButtonPress
            && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
            const auto &s = sessions_.current();
            const auto time = details_.value(s.id)[object == tx_ ? 1 : 0].sampleMs;
            if (time)
                structured_->jumpTo(time);
            else
                statusBar()->showMessage(trKey("stat_jump_empty"), 3000);
            return true;
        }
    }
    if (object == input_ && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->modifiers() == Qt::NoModifier && !input_->textCursor().hasSelection()) {
            const auto cursor = input_->textCursor();
            if ((key->key() == Qt::Key_Up && cursor.blockNumber() == 0)
                || (key->key() == Qt::Key_Down && cursor.blockNumber() == input_->document()->blockCount() - 1)) {
                if (sendTools_->history(key->key() == Qt::Key_Up ? -1 : 1))
                    return true;
            }
        }
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
            && key->modifiers().testFlag(Qt::ControlModifier)) {
            if (!key->isAutoRepeat()) {
                QGuiApplication::inputMethod()->commit();
                sendDraft();
            }
            return true;
        }
    }
#ifndef Q_OS_MACOS
    if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick) {
        auto *w = qobject_cast<QWidget *>(object);
        auto *mouse = static_cast<QMouseEvent *>(event);
        if (!w || w->window() != this || mouse->button() != Qt::LeftButton || !windowHandle())
            return false;
        auto pos = mapFromGlobal(mouse->globalPosition().toPoint());
        Qt::Edges edges;
        if (pos.x() < 5) edges |= Qt::LeftEdge;
        if (pos.x() >= width() - 5) edges |= Qt::RightEdge;
        if (pos.y() < 5) edges |= Qt::TopEdge;
        if (pos.y() >= height() - 5) edges |= Qt::BottomEdge;
        if (edges && !isMaximized())
            return windowHandle()->startSystemResize(edges);
        if (w == titleBar_ || (w->parentWidget() == titleBar_ && qobject_cast<QLabel *>(w))) {
            if (event->type() == QEvent::MouseButtonDblClick)
                isMaximized() ? showNormal() : showMaximized();
            else
                windowHandle()->startSystemMove();
            return true;
        }
    }
#endif
    return QMainWindow::eventFilter(object, event);
}

MainWindow::~MainWindow()
{
    saving_.waitForFinished();
}

/**
 * save() - 收集窗口和会话设置，定时保存使用独立的配置实例
 * @background: 为真时合并重叠请求并在工作线程写入
 *
 * Context: GUI 线程，切换配置、导出和关闭时串行等待旧写入并同步新值。
 */
void MainWindow::save(bool background)
{
    if (loading_)
        return;
    if (background && saving_.isRunning()) {
        saveTimer_.start();
        return;
    }
    if (!background)
        saving_.waitForFinished();
    storeTab();
    if (background) {
        receiveTools_->flushPending();
        triggers_->flush();
    } else {
        flushEditors();
    }
    projectLabel();
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto &id = sessions_.at(i).id;
        auto &options = sessions_.preferences(i);
        options["period_on"] = sendTools_->scheduled(id) || pendingPeriods_.contains(id);
        options["log_wanted"] = logs_.requested(id) || reprompt_.contains(id);
        logs_.remember(id, options);
    }
    const auto encode = sessions_.deferredSettings();
    QVariantMap fields;
    terminalMode_->collectOptions(fields);
    const auto history = sendTools_->historySnapshot();
    if (!history.isEmpty())
        fields["send_history"] = history;
    fields["active_workspace"] = navigation_[pages_->currentIndex()]->property("page");
    fields["theme"] = (skin_->currentIndex() ? skin_ : palette_)->currentData();
    fields["classic_palette"] = palette_->currentData();
    fields["classic_appearance"] = classicMode_->currentData();
    fields["appearance"] = glassMode_->currentData();
    fields["language"] = uiLanguage();
    fields["recv_font_size"] = fontSize_;
    fields["recv_more"] = side_->sec_recv_more->isChecked();
    fields["send_term"] = side_->sec_send_term->isChecked();
    fields["wrap"] = side_->sw_wrap->isChecked();
    fields["geometry"] = saveGeometry();
    fields["h_splitter"] = side_->splitState();
    fields["sidebar_autohide"] = !side_->isPinned();

    const auto write = [fields, encode](QSettings &target) {
        const auto sessions = encode();
        for (auto it = sessions.cbegin(); it != sessions.cend(); ++it)
            target.setValue(it.key(), it.value());
        for (auto it = fields.cbegin(); it != fields.cend(); ++it)
            target.setValue(it.key(), it.value());
        target.sync();
        return target.status() == QSettings::NoError;
    };
    if (background) {
        /* 同路径的 QSettings 共享写锁。切页时不能等待后台 sync()。 */
        savingDefaults_["max_lines"] = settings_.value("max_lines");
        for (const QString &key : {"serial_dtr", "serial_rts", "auto_reconnect"})
            savingDefaults_[key] = settings_.value(key, true).toBool();
        saving_.setFuture(QtConcurrent::run(&savePool_, [write, path = settings_.fileName(), format = settings_.format()] {
            QSettings target(path, format);
            return write(target);
        }));
    } else if (!write(settings_)) {
        statusBar()->showMessage(trKey("profile_save_fail_title"), 4000);
    }
}

/**
 * closeEvent() - 停止自动保存并在窗口资源销毁前完成同步
 * @event: 由窗口系统提供的关闭事件
 */
void MainWindow::closeEvent(QCloseEvent *event)
{
    if (toTray() || !confirmSwitch() || !updater_->launchPending()) {
        forceQuit_ = false;
        event->ignore();
        return;
    }
    updater_->stopAll();
    stopLinks();
    stopData();
    if (devices_ && devices_->isVisible())
        devices_->close();
    if (toolbox_)
        toolbox_->close();
    replyTimer_.stop();
    replies_->stopAll();
    sequences_->stopAll();
    scripts_->stopAll();
    replies_->close();
    sequences_->close();
    scripts_->close();
    triggers_->shutdown();
    frameTools_->closeWindows();
    modbus_->close();
    saveTimer_.stop();
    flushFrames();
    for (int i = 0; i < sessions_.count(); ++i)
        resetStreams(sessions_.at(i));
    save();
    sendTools_->stopAll();
    for (int i = 0; i < sessions_.count(); ++i)
        logs_.stop(sessions_.at(i).id);
    QMainWindow::closeEvent(event);
    if (event->isAccepted() && qApp->property("commtoolDesktop").toBool())
        QCoreApplication::exit(0);
}

/**
 * resizeEvent() - 布局更新后重新核对工具栏宽度
 * @event: 当前窗口尺寸变化
 */
void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    if (!loading_)
        QTimer::singleShot(0, this, &MainWindow::fitActions);
}
