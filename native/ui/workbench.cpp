/*
 * workbench.cpp - 标题栏、工作台导航、工具入口与会话标签。
 */
#include "ui/main_window.h"
#include "ui/appearance.h"
#include "ui/sidebar.h"
#include <QWidgetAction>
#include "ui/controls.h"
#include "ui/task_guard.h"
#include "ui/send_tools.h"
#include <QApplication>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QDir>
#include <QGridLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QProcess>
#include <QStackedLayout>
#include <QTabBar>
#include <QStyle>
#include <QStatusBar>
#include <QTextDocument>
#include <QTextEdit>

namespace {
const QStringList pageKeys{"terminal", "protocol", "simulation", "automation", "data", "bridge"};
const QStringList classicIds{"default", "mist", "dark", "one_half_lt", "one_half_dk", "solar_lt",
                             "solar_dk", "tango_dk", "campbell", "ubuntu"};

/**
 * lineIcon() - 按当前主题绘制工作台图标
 * @kind: folder、plus、dot 或 close
 * @color: 线条或圆点颜色
 *
 * Return: 设备像素比为 2 的图标。
 */
QIcon lineIcon(const QString &kind, const QColor &color)
{
    int size = (kind == "folder" || kind == "plus") ? 16 : 12;
    QPixmap pm(size * 2, size * 2);
    pm.setDevicePixelRatio(2);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(color, kind == "plus" ? 1.6 : 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (kind == "folder") {
        p.drawRoundedRect(QRectF(2.25, 5, 11.5, 8), 1.5, 1.5);
        p.drawPolyline(QPolygonF{{3.1, 5}, {3.1, 3.5}, {7, 3.5}, {8.3, 5}});
    } else if (kind == "plus") {
        p.drawLine(QLineF(3.75, 8, 12.25, 8));
        p.drawLine(QLineF(8, 3.75, 8, 12.25));
    } else if (kind == "dot") {
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        p.drawEllipse(QRectF(3, 3, 6, 6));
    } else {
        p.drawLine(QLineF(3.25, 3.25, 8.75, 8.75));
        p.drawLine(QLineF(3.25, 8.75, 8.75, 3.25));
    }
    p.end();
    return QIcon(pm);
}

class ChromeButton final : public QPushButton {
public:
    enum Kind { Minimize, Maximize, Close, Project };

    /**
     * ChromeButton() - 设置窗口按钮或工程下拉的尺寸
     * @kind: 所绘图形的类型
     */
    explicit ChromeButton(Kind kind) : kind_(kind)
    {
        setFocusPolicy(Qt::NoFocus);
        if (kind_ == Project) {
            setObjectName("ProjectBtn");
            setProperty("ui_key", "project_menu");
            setFixedHeight(30);
            setMinimumWidth(76);
            setMaximumWidth(200);
            setIconSize({16, 16});
        } else {
            setObjectName(kind_ == Close ? "CloseBtn" : "CtrlBtn");
            setFixedSize(46, 36);
        }
    }

private:
    /**
     * paintEvent() - 绘制不依赖字形的标题栏符号
     * @event: 本轮绘制区域
     */
    void paintEvent(QPaintEvent *event) override
    {
        QPushButton::paintEvent(event);
        QPainter p(this);
        QColor color = kind_ == Close && underMouse() ? QColor(Qt::white)
                                                     : palette().color(QPalette::ButtonText);
        p.setPen(color);
        if (kind_ == Project) {
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(QPen(color, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            const qreal x = width() - 13;
            p.drawPolyline(QPolygonF{{x - 3, 14}, {x, 17}, {x + 3, 14}});
        } else if (kind_ == Minimize) {
            p.drawLine(18, 18, 27, 18);
        } else if (kind_ == Close) {
            p.drawLine(18, 13, 27, 22);
            p.drawLine(18, 22, 27, 13);
        } else if (window()->isMaximized()) {
            p.drawRect(18, 15, 7, 7);
            p.drawRect(20, 13, 7, 7);
        } else {
            p.drawRect(18, 13, 9, 9);
        }
    }
    Kind kind_;
};

/**
 * separator() - 建立工具栏间隔线
 * @name: 对应原版样式选择器
 *
 * Return: 由调用布局接管的分隔线。
 */
QFrame *separator(const QString &name)
{
    auto *frame = new QFrame;
    frame->setObjectName(name);
    frame->setFrameShape(QFrame::VLine);
    return frame;
}

/**
 * menuStyle() - 根据有效配色生成弹出菜单样式
 *
 * Return: 菜单使用的样式表。
 */
QString menuStyle()
{
    return QString("QMenu{background:%1;color:%2;border:1px solid %3;border-radius:8px;padding:4px;}"
                   "QMenu::item{padding:6px 18px;border-radius:5px;}"
                   "QMenu::item:selected{background:%4;color:white;}"
                   "QMenu::item:disabled{color:%5;}"
                   "QMenu::separator{height:1px;background:%3;margin:5px 10px;}")
        .arg(uiColor("card_bg"), uiColor("text"), uiColor("separator"), uiColor("accent"), uiColor("text_sec"));
}
}

/**
 * buildTitle() - 构建语言及两级外观选择器，保持明暗偏好独立
 *
 * Return: 窗口接管的标题栏。
 */
QWidget *MainWindow::buildTitle()
{
    auto *bar = new QWidget;
    bar->setObjectName("TitleBar");
    bar->setFixedHeight(36);
    bar->setAttribute(Qt::WA_StyledBackground);
    auto *row = new QHBoxLayout(bar);
    row->setContentsMargins(10, 0, 0, 0);
    row->setSpacing(6);
    auto *icon = new QLabel;
    icon->setFixedSize(18, 18);
    icon->setPixmap(windowIcon().pixmap(16, 16));
    row->addWidget(icon);
    row->addWidget(title_ = new QLabel);
    row->addSpacing(12);
    auto combo = [row](const QString &id, int width) {
        auto *control = new QComboBox;
        control->setObjectName(id);
        control->setMinimumWidth(width);
        control->setFixedHeight(26);
        row->addWidget(control);
        return control;
    };
    language_ = combo("Language", 96);
    language_->addItem(trKey("lang_zh"), "zh");
    language_->addItem(trKey("lang_en"), "en");
    language_->addItem(trKey("lang_tw"), "zh_tw");
    selectValue(language_, uiLanguage());
    skin_ = combo("Skin", 120);
    skin_->setIconSize({16, 16});
    for (const auto &id : QStringList{"classic", "moonlight", "aurora", "pine", "sunset"})
        skin_->addItem(appearance().skinIcon(id), trKey("theme_" + id), id);
    palette_ = combo("ClassicPalette", 155);
    palette_->setIconSize({24, 14});
    for (const auto &id : classicIds)
        palette_->addItem(trKey("theme_" + id), id);
    glassMode_ = combo("GlassAppearance", 100);
    classicMode_ = combo("ClassicAppearance", 100);
    for (const auto &id : QStringList{"system", "light", "dark"})
        glassMode_->addItem(trKey("appearance_" + id), id);
    for (const auto &id : QStringList{"original", "system"})
        classicMode_->addItem(trKey("appearance_" + id), id);
    const auto saved = settings_.value("theme", "default").toString();
    selectValue(skin_, saved);
    selectValue(palette_, classicIds.contains(saved) ? saved : settings_.value("classic_palette").toString());
    selectValue(glassMode_, settings_.value("appearance"));
    selectValue(classicMode_, settings_.value("classic_appearance"));
    connect(language_, &QComboBox::currentIndexChanged, this, [this] {
        setUiLanguage(language_->currentData().toString());
        retranslate();
        applyStyle(true);
    });
    for (auto *box : {skin_, palette_, glassMode_, classicMode_})
        connect(box, &QComboBox::currentIndexChanged, this, [this] { applyStyle(true); });
    connect(skin_, &QComboBox::activated, this, [this](int index) {
        if (!index)
            QTimer::singleShot(0, palette_, &QComboBox::showPopup);
    });
    row->addStretch();
    row->addWidget(help_ = command("help", "TbHelpBtn"));
    help_->setFixedHeight(26);
    connect(help_, &QPushButton::clicked, this, &MainWindow::helpMenu);
#ifndef Q_OS_MACOS
    auto *mini = new ChromeButton(ChromeButton::Minimize);
    auto *maxi = new ChromeButton(ChromeButton::Maximize);
    auto *closeButton = new ChromeButton(ChromeButton::Close);
    row->addWidget(mini);
    row->addWidget(maxi);
    row->addWidget(closeButton);
    connect(mini, &QPushButton::clicked, this, &QWidget::showMinimized);
    connect(maxi, &QPushButton::clicked, this, [this] {
        isMaximized() ? showNormal() : showMaximized();
    });
    connect(closeButton, &QPushButton::clicked, this, &QWidget::close);
#endif
    return bar;
}

/**
 * buildWorkbench() - 构造六页导航和只在终端页出现的会话条
 *
 * Return: 由根布局接管的工作台。
 */
QWidget *MainWindow::buildWorkbench()
{
    auto *bar = new QWidget;
    bar->setObjectName("WorkbenchBar");
    auto *row = new QHBoxLayout(bar);
    row->setContentsMargins(20, 5, 20, 5);
    row->setSpacing(6);
    row->addWidget(textLabel("workbench_label", "WorkbenchLabel"));
    for (int i = 0; i < pageKeys.size(); ++i) {
        auto *button = command("wb_" + pageKeys[i], "WorkbenchBtn");
        button->setFixedHeight(30);
        button->setProperty("page", pageKeys[i]);
        row->addWidget(button);
        navigation_.append(button);
        connect(button, &QPushButton::clicked, this, [this, i] { selectPage(i); });
    }
    row->addStretch(1);
    row->addWidget(sessionSeparator_ = separator("SessionSeparator"));
    strip_ = new QWidget;
    strip_->setObjectName("SessionTabBar");
    auto *sessions = new QHBoxLayout(strip_);
    sessions->setContentsMargins(6, 2, 6, 2);
    sessions->setSpacing(6);
    sessions->addWidget(textLabel("session_list", "SessionStripLabel"));
    tabs_ = new QTabBar;
    tabs_->setObjectName("SessionTabs");
    tabs_->setExpanding(false);
    tabs_->setDocumentMode(true);
    tabs_->setDrawBase(false);
    tabs_->setUsesScrollButtons(true);
    tabs_->setElideMode(Qt::ElideRight);
    tabs_->setFixedHeight(30);
    tabs_->setIconSize({12, 12});
    sessions->addWidget(tabs_, 1);
    add_ = new QPushButton;
    add_->setObjectName("SessionAddBtn");
    add_->setFixedSize(28, 28);
    add_->setFocusPolicy(Qt::NoFocus);
    sessions->addWidget(add_);
    connect(tabs_, &QTabBar::currentChanged, this, [this](int index) {
        if (index < 0 || index == sessions_.currentIndex())
            return;
        storeTab();
        sessions_.select(index);
    });
    connect(tabs_, &QTabBar::tabBarDoubleClicked, this, &MainWindow::renameTab);
    connect(add_, &QPushButton::clicked, this, [this] {
        storeTab();
        if (sessions_.add() < 0)
            statusBar()->showMessage(trKey("session_limit").replace("{n}", "8"), 2500);
    });
    row->addWidget(strip_);
    row->addWidget(separator("WorkbenchSeparator"));
    project_ = new ChromeButton(ChromeButton::Project);
    connect(project_, &QPushButton::clicked, this, &MainWindow::projectMenu);
    row->addWidget(project_);
    return bar;
}

/**
 * buildWorkspace() - 从原版目录构建协议、仿真、自动化、数据或桥接页
 * @key: 工作区 ID
 *
 * Return: 由堆叠布局接管的页面。
 */
QWidget *MainWindow::buildWorkspace(const QString &key)
{
    auto *page = new QWidget;
    page->setObjectName("WorkspacePage");
    auto *outer = new QVBoxLayout(page);
    outer->setContentsMargins(34, 28, 34, 28);
    outer->setSpacing(8);
    outer->addWidget(textLabel("wb_" + key, "WorkspacePageTitle"));
    auto *subtitle = textLabel("workspace_" + key + "_tip", "WorkspacePageSubtitle");
    subtitle->setWordWrap(true);
    outer->addWidget(subtitle);
    outer->addSpacing(15);
    auto icon = [](const QString &glyph) {
        auto *label = new QLabel(glyph);
        label->setObjectName("WorkspaceToolIcon");
        label->setFixedSize(42, 42);
        label->setAlignment(Qt::AlignCenter);
        return label;
    };
    if (key == "protocol") {
        auto *panel = new QFrame;
        panel->setObjectName("WorkspaceTemplatePanel");
        auto *row = new QHBoxLayout(panel);
        row->setContentsMargins(18, 13, 14, 13);
        row->setSpacing(12);
        row->addWidget(icon("T"));
        auto *labels = new QVBoxLayout;
        labels->setSpacing(2);
        labels->addWidget(textLabel("workspace_template_title", "WorkspaceToolTitle"));
        preview_ = new QLabel;
        preview_->setObjectName("WorkspaceTemplatePreview");
        labels->addWidget(preview_);
        row->addLayout(labels, 1);
        templates_ = new QComboBox;
        templates_->setObjectName("ProtocolTemplate");
        templates_->setMinimumWidth(150);
        for (const QJsonValue item : catalog()["templates"].toArray())
            templates_->addItem(trKey(item["label"].toString()), item["id"].toString());
        connect(templates_, &QComboBox::currentIndexChanged, this, &MainWindow::updatePreview);
        row->addWidget(templates_);
        auto *apply = command("workspace_template_apply", "WorkspaceOpenBtn");
        apply->setFixedHeight(30);
        connect(apply, &QPushButton::clicked, this, &MainWindow::applyTemplate);
        row->addWidget(apply);
        outer->addWidget(panel);
        outer->addSpacing(8);
    }
    auto *grid = new QGridLayout;
    grid->setSpacing(14);
    for (int i = 0; i < 3; ++i)
        grid->setColumnStretch(i, 1);
    int index = 0;
    for (auto spec : catalog()["tools"][key].toArray()) {
        const QString id = spec[0].toString();
        auto *card = new QFrame;
        card->setObjectName("WorkspaceToolCard");
        card->setMinimumHeight(86);
        auto *row = new QHBoxLayout(card);
        row->setContentsMargins(18, 14, 18, 14);
        row->setSpacing(12);
        row->addWidget(icon(spec[1].toString()), 0, Qt::AlignVCenter);
        auto *title = textLabel(id, "WorkspaceToolTitle");
        title->setWordWrap(true);
        row->addWidget(title, 1, Qt::AlignVCenter);
        const bool enabled = QStringList{"ar_title","mbm_open","trg_title"}.contains(id);
        if (enabled || QStringList{"seq_title","bg_title","structured_title","device_title"}.contains(id)) {
            auto *badge = textLabel(enabled ? "workspace_inactive" : "workspace_stopped",
                                    "WorkspaceStatusBadge");
            badge->setAlignment(Qt::AlignCenter);
            badge->setProperty("active", "false");
            badge->setProperty("statusFor", id);
            row->addWidget(badge, 0, Qt::AlignVCenter);
        }
        auto *open = command("workspace_open", "WorkspaceOpenBtn");
        open->setFixedHeight(30);
        open->setProperty("tool", id);
        connect(open, &QPushButton::clicked, this, [this, id] { openTool(id); });
        row->addWidget(open, 0, Qt::AlignVCenter);
        grid->addWidget(card, index / 3, index % 3);
        ++index;
    }
    outer->addLayout(grid);
    outer->addStretch();
    return page;
}

/**
 * updatePreview() - 同步所选协议模板的连接和数据格式摘要
 */
void MainWindow::updatePreview()
{
    const auto item = catalog()["templates"][templates_->currentIndex()];
    auto flag = [&item](const QString &key) {
        return trKey(item[key].toBool() ? "workspace_yes" : "workspace_no");
    };
    preview_->setText(trKey("workspace_template_preview")
        .replace("{connection}", item["connection"].toString())
        .replace("{rx}", flag("rx")).replace("{tx}", flag("tx")).replace("{framed}", flag("framed")));
}

/**
 * selectPage() - 切换导航高亮与当前工作区，保持后台会话运行
 * @index: 导航下标，无效时回到终端
 */
void MainWindow::selectPage(int index)
{
    if (index < 0 || index >= navigation_.size())
        index = 0;
    pages_->setCurrentIndex(index);
    for (int i = 0; i < navigation_.size(); ++i) {
        auto *button = navigation_[i];
        button->setProperty("active", i == index ? "true" : "false");
        button->style()->unpolish(button);
        button->style()->polish(button);
        button->update();
    }
    strip_->setVisible(index == 0);
    sessionSeparator_->setVisible(index == 0);
    if (!loading_)
        saveTimer_.start();
}

/**
 * refreshTabs() - 保持标签与稳定 ID 对应，更新状态点和关闭按钮
 */
void MainWindow::refreshTabs()
{
    const QSignalBlocker blocker(tabs_);
    /* 复用同一图标的缩放缓存，避免每次切页重建所有标签的像素图。 */
    const auto icon = [this](const QString &kind, const QColor &color) {
        const auto key = qMakePair(kind, color.rgba());
        const auto found = tabIcons_.constFind(key);
        if (found != tabIcons_.cend())
            return found.value();
        if (tabIcons_.size() >= 32)
            tabIcons_.clear();
        return tabIcons_.insert(key, lineIcon(kind, color)).value();
    };
    const auto folder = icon("folder", QColor(uiColor("text_sec")));
    const auto plus = icon("plus", QColor(uiColor("text")));
    if (project_->icon().cacheKey() != folder.cacheKey())
        project_->setIcon(folder);
    if (add_->icon().cacheKey() != plus.cacheKey())
        add_->setIcon(plus);
    add_->setToolTip(trKey("session_new"));
    while (tabs_->count() > sessions_.count())
        tabs_->removeTab(tabs_->count() - 1);
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto &s = sessions_.at(i);
        QString name = s.customTitle;
        if (name.isEmpty()) {
            name = trKey("session_default");
            if (s.titleIndex > 1)
                name += "-" + QString::number(s.titleIndex);
            if (s.protocol == "Serial") {
                const auto port = s.fields.value("ser_port").toString();
                if (!port.isEmpty())
                    name = port;
            } else if (s.protocol == "BLE" || s.protocol == "RTT") {
                name = s.protocol == "BLE" ? s.fields.value("ble_name").toString().trimmed() : QString();
                if (name.isEmpty())
                    name = s.fields.value(s.protocol == "BLE" ? "ble_address" : "rtt_device").toString().trimmed();
                if (name.isEmpty())
                    name = s.protocol;
            } else if (s.protocol == "TCP Client" && !s.fields.value("net_remote_ip").toString().isEmpty()
                       && !s.fields.value("net_remote_port").toString().isEmpty()) {
                name = s.fields.value("net_remote_ip").toString() + "_" + s.fields.value("net_remote_port").toString();
            } else {
                name = s.protocol;
            }
        }
        if (tabs_->count() == i)
            tabs_->addTab(name);
        if (tabs_->tabData(i) != s.id)
            tabs_->setTabData(i, s.id);
        if (tabs_->tabText(i) != name)
            tabs_->setTabText(i, name);
        auto color = i == sessions_.currentIndex() ? QColor(Qt::white) : QColor(uiColor("text_sec"));
        const auto dot = s.open ? QColor("#34C759") : s.generation ? QColor("#FF9500") : color;
        const auto stateIcon = icon("dot", dot);
        if (tabs_->tabIcon(i).cacheKey() != stateIcon.cacheKey())
            tabs_->setTabIcon(i, stateIcon);
        const auto key = s.open ? "session_tip_connected" : s.generation ? "session_tip_reconnecting" : "session_tip_closed";
        auto endpoint = s.endpoint;
        if (endpoint.isEmpty()) {
            if (s.protocol == "Serial")
                endpoint = s.fields.value("ser_port").toString();
            else if (s.protocol == "BLE" || s.protocol == "RTT")
                endpoint = s.fields.value(s.protocol == "BLE" ? "ble_address" : "rtt_device").toString();
            else if (s.protocol.startsWith("TCP") || s.protocol.startsWith("UDP")) {
                const QString prefix = s.protocol == "TCP Client" ? "net_remote_" : "net_local_";
                endpoint = s.fields.value(s.protocol == "UDP Multicast" ? "net_group_addr" : prefix + "ip").toString();
                const auto port = s.fields.value(prefix + "port").toString();
                if (!port.isEmpty())
                    endpoint += ":" + port;
            }
        }
        QStringList tips{(s.protocol + " " + endpoint).trimmed() + " · " + trKey(key)};
        if (sendTools_ && sendTools_->scheduled(s.id))
            tips << trKey("session_tip_period_on");
        if (isHardBusy(sessions_.task(s.id)))
            tips << trKey("session_tip_engine_busy");
        if (!logs_.current(s.id).isEmpty())
            tips << trKey("session_tip_log_on");
        else if (logs_.requested(s.id) || reprompt_.contains(s.id))
            tips << trKey("session_tip_log_wanted");
        tabs_->setTabToolTip(i, tips.join('\n'));
        auto *button = qobject_cast<QPushButton *>(tabs_->tabButton(i, QTabBar::RightSide));
        if (sessions_.count() == 1) {
            if (button) {
                tabs_->setTabButton(i, QTabBar::RightSide, nullptr);
                button->deleteLater();
            }
            continue;
        }
        if (!button) {
            button = new QPushButton(tabs_);
            button->setObjectName("SessionCloseBtn");
            button->setFixedSize(18, 18);
            button->setIconSize({12, 12});
            button->setFlat(true);
            button->setFocusPolicy(Qt::NoFocus);
            connect(button, &QPushButton::clicked, this, [this, button] {
                closeTab(button->property("session_id").toString());
            });
            tabs_->setTabButton(i, QTabBar::RightSide, button);
        }
        button->setProperty("session_id", s.id);
        button->setToolTip(trKey("session_close"));
        const auto closeIcon = icon("close", color);
        if (button->icon().cacheKey() != closeIcon.cacheKey())
            button->setIcon(closeIcon);
    }
    tabs_->setCurrentIndex(sessions_.currentIndex());
}

/**
 * closeTab() - 确认后只关闭目标会话
 * @id: 关闭按钮被点击时对应的会话标识
 */
void MainWindow::closeTab(const QString &id)
{
    for (int i = 0; i < sessions_.count(); ++i) {
        if (sessions_.at(i).id != id)
            continue;
        const auto blocked = [this, id] {
            const auto task = sessions_.task(id);
            if (isHardBusy(task))
                statusBar()->showMessage(taskNotice(task), 4000);
            return isHardBusy(task);
        };
        if (blocked())
            return;
        const QString key = sessions_.at(i).generation ? "session_close_confirm_open" : "session_close_confirm";
        QMessageBox dialog(QMessageBox::Question, trKey("session_close"),
                           trKey(key).replace("{name}", tabs_->tabText(i)), QMessageBox::NoButton, this);
        auto *close = dialog.addButton(trKey("session_close"), QMessageBox::AcceptRole);
        dialog.addButton(trKey("cancel"), QMessageBox::RejectRole);
        sessions_.setClosePending(i, true);
        dialog.exec();
        if (i >= sessions_.count() || sessions_.at(i).id != id)
            return;
        if (dialog.clickedButton() == close && !blocked()) {
            storeTab();
            forgetTab(i);
        } else {
            sessions_.setClosePending(i, false);
        }
        return;
    }
}

/**
 * forgetTab() - 在用户已确认的关闭或模板切换中移除一个旧标签
 * @index: 要关闭的有效标签下标，至少保留一个标签
 */
void MainWindow::forgetTab(int index)
{
    if (sessions_.count() <= 1)
        return;
    const auto id = sessions_.at(index).id;
    flushFrames();
    resetStreams(sessions_.at(index));
    logs_.stop(id);
    sessions_.remove(index);
    previous_.remove(id);
    rates_.remove(id);
    details_.remove(id);
    cursors_.remove(id);
    scrollPositions_.remove(id);
    pendingFrames_.remove(id);
    selections_.remove(id);
    reprompt_.remove(id);
    pendingPeriods_.remove(id);
    streams_.remove(id);
    renderedGeneration_.remove(id);
    documents_.remove(id);
    if (auto *view = views_.take(id)) {
        /* 模板替换后立即查询 RecvBox 时，不能命中等待延迟销毁的旧视图。 */
        view->setObjectName({});
        receivers_->removeWidget(view);
        view->deleteLater();
    }
}

/**
 * renameTab() - 双击会话改名，空值恢复自动名称
 * @index: 被双击的标签下标，空白处为负
 */
void MainWindow::renameTab(int index)
{
    if (index < 0 || index >= sessions_.count())
        return;
    QInputDialog dialog(this);
    dialog.setWindowTitle(trKey("session_rename"));
    dialog.setLabelText(trKey("session_rename_prompt"));
    dialog.setTextValue(sessions_.at(index).customTitle);
    dialog.setCancelButtonText(trKey("cancel"));
    dialog.setOkButtonText(trKey("save"));
    if (dialog.exec() == QDialog::Accepted)
        sessions_.rename(index, dialog.textValue());
}

/**
 * statMenu() - 显示当前会话的流量图和计数清零菜单
 * @pos: 状态栏内的右键位置，单位为逻辑像素
 */
void MainWindow::statMenu(const QPoint &pos)
{
    QMenu menu(statusBar());
    menu.setStyleSheet(menuStyle());
    const auto id = sessions_.current().id;
    menu.addAction(trKey("plot_io_graph"), this, [this] { openTool("plot_io_graph"); });
    menu.addAction(trKey("stat_reset"), this, [this, id] {
        if (sessions_.current().id != id)
            return;
        previous_.remove(id);
        rates_.remove(id);
        details_.remove(id);
        sessions_.resetCounters();
        updateStats();
    });
    menu.exec(statusBar()->mapToGlobal(pos));
}

/**
 * projectMenu() - 提供工程操作、最近记录、只读示例和启动恢复入口
 */
void MainWindow::projectMenu()
{
    QMenu menu(this);
    menu.setStyleSheet(menuStyle());
    menu.addAction(trKey("project_new"), this, &MainWindow::newProject);
    menu.addAction(trKey("project_open"), this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, trKey("project_open"), {}, trKey("project_filter"));
        if (!path.isEmpty())
            openProject(path);
    });
    const auto paths = recentProjects();
    if (!paths.isEmpty()) {
        auto *recent = menu.addMenu(trKey("project_recent"));
        recent->setToolTipsVisible(true);
        for (const auto &path : paths) {
            auto *action = recent->addAction(QFileInfo(path).fileName().replace("&", "&&"),
                                             this, [this, path] { openProject(path); });
            action->setToolTip(path);
        }
        recent->addSeparator();
        recent->addAction(trKey("project_recent_clear"), this, [this] {
            settings_.setValue("recent_projects", "[]");
            settings_.sync();
            refreshQuickRecent();
        });
    }
    const auto files = QDir(":/").entryList({"*.ctproj"}, QDir::Files);
    if (!files.isEmpty()) {
        auto *examples = menu.addMenu(trKey("quick_example"));
        for (const auto &file : files)
            examples->addAction(file, this, [this, file] { openProject(":/" + file); });
    }
    menu.addSeparator();
    menu.addAction(trKey("project_save"), this, [this] { saveProject(); });
    menu.addAction(trKey("project_save_as"), this, [this] { saveProject(true); });
    if (!projectName_.isEmpty() || !projectPath_.isEmpty()) {
        menu.addSeparator();
        menu.addAction(trKey("project_close"), this, [this] {
            if (confirmSwitch())
                setProject({}, {}, {});
        });
    }
    menu.addSeparator();
    auto *restore = new QWidgetAction(&menu);
    restore->setText(trKey("project_restore_on_startup"));
    restore->setCheckable(true);
    restore->setChecked(settings_.value("restore_last_project", true).toBool());
    auto *row = new QWidget;
    row->setObjectName("ProjectRestoreRow");
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(19, 5, 10, 5);
    layout->setSpacing(18);
    auto *label = textLabel("project_restore_on_startup", "ProjectRestoreLabel");
    auto *toggle = SideBar::createToggle("ProjectRestoreSwitch", restore->isChecked());
    toggle->setAccessibleName(restore->text());
    label->setBuddy(toggle);
    layout->addWidget(label, 1);
    layout->addWidget(toggle);
    restore->setDefaultWidget(row);
    menu.addAction(restore);
    connect(toggle, &QAbstractButton::toggled, restore, &QAction::setChecked);
    connect(restore, &QAction::toggled, toggle, &QAbstractButton::setChecked);
    connect(restore, &QAction::toggled, this, [this](bool on) {
        settings_.setValue("restore_last_project", on);
        settings_.sync();
    });
    menu.exec(project_->mapToGlobal(QPoint(0, project_->height())));
}

/**
 * helpMenu() - 切换窗口配置，仅在有可删除的编号配置时提供删除子菜单
 */
void MainWindow::helpMenu()
{
    QMenu menu(this);
    menu.setStyleSheet(menuStyle());
    auto *profiles = menu.addMenu(trKey("open_profile"));
    QMenu *remove = nullptr;
    const auto root = QFileInfo(settings_.fileName()).absolutePath();
    for (int i = 1; i <= 8; ++i) {
        if (!QFileInfo(profilePath(root, i)).isFile())
            continue;
        const auto name = i == 1 ? trKey("profile_main") : trKey("profile_n").replace("{n}", QString::number(i));
        if (i == slot_) {
            profiles->addAction(trKey("profile_current").replace("{name}", name))->setEnabled(false);
            continue;
        }
        const auto lock = lockProfile(root, i);
        const auto text = lock.slot ? name : trKey("profile_busy").replace("{name}", name);
        profiles->addAction(text, this, [this, i] { switchProfile(i); })->setEnabled(lock.slot != 0);
        if (i > 1 && lock.slot && QFileInfo(lock.path).isFile()) {
            if (!remove)
                remove = menu.addMenu(trKey("delete_profile"));
            remove->addAction(text, this, [this, i] { removeProfile(i); });
        }
    }
    if (!profiles->isEmpty())
        profiles->addSeparator();
    profiles->addAction(trKey("new_window_auto"), this, [this] {
        save();
        auto args = qEnvironmentVariableIntValue("COMMTOOL_SIMULATE_SERIAL")
            ? QStringList{"--simulate-serial"} : QStringList{};
        if (!args.isEmpty() && QCoreApplication::arguments().contains("--local-simulation"))
            args << "--local-simulation";
        QProcess child;
        child.setProgram(QCoreApplication::applicationFilePath());
        child.setArguments(args);
        if (!child.startDetached())
            statusBar()->showMessage(trKey("err_new_window").replace("{e}", child.errorString()), 5000);
    });
    if (!settings_.value("close_behavior").toString().isEmpty())
        menu.addAction(trKey("close_prompt"), this, [this] { settings_.remove("close_behavior"); });
    menu.addSeparator();
    menu.addAction(trKey("diagnostics_export"), this, &MainWindow::exportDiagnostics);
    menu.addAction(trKey("about"), this, [this] { openTool("about"); });
    menu.exec(help_->mapToGlobal(QPoint(0, help_->height())));
}
