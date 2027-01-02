/*
 * desktop.cpp - 配置切换、托盘、诊断包与更新入口。
 * 配置操作只使用当前独立目录内固定的八个槽位。
 */
#include "ui/export_target.h"
#include "ui/task_guard.h"
#include <QDateTime>
#include "ui/main_window.h"
#include "ui/close_dialog.h"
#include "app/diagnostics.h"
#include "ui/resources.h"
#include "ui/appearance.h"
#include "ui/update_tools.h"
#include "ui/trigger_tools.h"
#include <QApplication>
#include "ui/indicator_box.h"
#include <QFileDialog>
#include <QGraphicsDropShadowEffect>
#include <QLabel>
#include <QMenu>
#include <QWindow>
#include <QMouseEvent>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QSystemTrayIcon>
#include <QVBoxLayout>

Profile MainWindow::takeProfile()
{
    return std::move(nextProfile_);
}

/**
 * switchProfile() - 先独占并检查目标配置，原配置保存成功后才结束当前事件循环
 * @number: 目标槽位号，范围 1 至 8
 */
void MainWindow::switchProfile(int number)
{
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto task = sessions_.task(sessions_.at(i).id);
        if (isHardBusy(task)) {
            statusBar()->showMessage(taskNotice(task), 4000);
            return;
        }
    }
    auto target = lockProfile(QFileInfo(settings_.fileName()).absolutePath(), number);
    if (!target.slot) {
        statusBar()->showMessage(trKey("profile_switch_busy"), 4000);
        return;
    }
    QSettings check(target.path, QSettings::IniFormat);
    check.sync();
    save();
    if (check.status() != QSettings::NoError || !check.isWritable() || settings_.status() != QSettings::NoError) {
        statusBar()->showMessage(trKey("profile_save_fail").replace("{err}", target.path), 5000);
        return;
    }
    target.geometry = saveGeometry();
    forceQuit_ = true;
    if (close())
        nextProfile_ = std::move(target);
}

/**
 * removeProfile() - 仅允许删除已确认且无人使用的编号配置
 * @number: 待删除的编号，范围 2 至 8
 */
void MainWindow::removeProfile(int number)
{
    if (number < 2 || number > 8 || number == slot_)
        return;
    auto target = lockProfile(QFileInfo(settings_.fileName()).absolutePath(), number);
    if (!target.slot) {
        statusBar()->showMessage(trKey("profile_delete_busy"), 4000);
        return;
    }
    const auto name = trKey("profile_n").replace("{n}", QString::number(number));
    QMessageBox confirm(QMessageBox::Question, trKey("profile_delete_title"),
                        trKey("profile_delete_body").replace("{name}", name),
                        QMessageBox::Yes | QMessageBox::Cancel, this);
    confirm.setDefaultButton(QMessageBox::Cancel);
    confirm.setStyleSheet(uiColor("dialog_style"));
    if (confirm.exec() != QMessageBox::Yes)
        return;
    /* 不删除其他进程持有的 QSettings 写锁。 */
    QLockFile writer(target.path + ".lock");
    if (!writer.tryLock(0)) {
        statusBar()->showMessage(trKey("profile_delete_busy"), 4000);
        return;
    }
    const bool removed = QFile::remove(target.path);
    statusBar()->showMessage(trKey(removed ? "profile_deleted" : "profile_delete_fail").replace("{name}", name), 4000);
}

/**
 * exportDiagnostics() - 用户选择本地目标后导出脱敏诊断文件
 */
void MainWindow::exportDiagnostics()
{
    auto path = QFileDialog::getSaveFileName(this, trKey("diagnostics_export"),
        QDateTime::currentDateTime().toString("'CommTool_diagnostics_'yyyyMMdd_HHmmss'.zip'"), "ZIP (*.zip)");
    const auto selectedPath = path;
    if (path.isEmpty())
        return;
    if (!path.endsWith(".zip", Qt::CaseInsensitive))
        path += ".zip";
    if (!confirmExportTarget(this, selectedPath, path))
        return;
    save();
    const auto error = Diagnostics::bundle(settings_, path);
    statusBar()->showMessage(error.isEmpty() ? trKey("diagnostics_exported").replace("{path}", path)
                                            : trKey("diagnostics_failed").replace("{e}", error), 6000);
}

/**
 * initDesktop() - 主窗口完成初始化后开启更新调度与系统托盘
 */
void MainWindow::initDesktop()
{
    connect(triggers_, &TriggerTools::notification, this, [this](const QString &message) {
        if (tray_ && tray_->isVisible() && QSystemTrayIcon::isSystemTrayAvailable() && QSystemTrayIcon::supportsMessages())
            tray_->showMessage(trKey("trg_notify_title"), message, QSystemTrayIcon::Warning, 5000);
        else
            statusBar()->showMessage(message, 5000);
    });
    updater_ = new UpdateTools(this, settings_);
    connect(updater_, &UpdateTools::installationRequested, this, [this] {
        forceQuit_ = true;
        close();
    });
    connect(updater_, &UpdateTools::notice, this, [this](const QString &message, bool error) {
        statusBar()->showMessage(message, error ? 6500 : 3500);
    });
    connect(updater_, &UpdateTools::badge, this, [this](const QString &version) {
        version_->setProperty("available", version);
        refreshDesktop();
    });
    if (!qApp->property("commtoolDesktop").toBool())
        return;
    if (!qEnvironmentVariableIntValue("COMMTOOL_TEST_NO_PORTS"))
        updater_->startAutomatic();
    if (!QSystemTrayIcon::isSystemTrayAvailable())
        return;
    configureTray();
    tray_->show();
}

/**
 * configureTray() - 为当前窗口建立唯一托盘菜单和显隐操作
 *
 * Context: 仅在主线程调用一次，由调用方决定是否显示图标。
 */
void MainWindow::configureTray()
{
    tray_ = new QSystemTrayIcon(QIcon(":/icon.ico"), this);
    auto *menu = new QMenu(this);
    tray_->setContextMenu(menu);
    const auto showWindow = [this] {
        if (isMinimized())
            showNormal();
        else
            show();
        raise();
        activateWindow();
    };
    connect(tray_, &QSystemTrayIcon::activated, this, [this, showWindow](auto reason) {
        if (reason != QSystemTrayIcon::Trigger && reason != QSystemTrayIcon::DoubleClick)
            return;
        if (isVisible() && !isMinimized())
            hide();
        else
            showWindow();
    });
    menu->addAction("", this, showWindow);
    menu->addAction("", this, [this] { openTool("about"); });
    menu->addSeparator();
    menu->addAction("", this, [this] { forceQuit_ = true; close(); });
    refreshDesktop();
}

/**
 * refreshDesktop() - 刷新托盘与关于窗口的当前语言和外观
 */
void MainWindow::refreshDesktop()
{
    const auto version = version_->property("available").toString();
    version_->setText(version.isEmpty() ? "v" + catalog()["version"].toString()
                                        : trKey("update_badge").replace("{ver}", version));
    version_->setToolTip(version.isEmpty() ? "CommTool v" + catalog()["version"].toString() :
                         trKey("update_badge_tip").replace("{ver}", version));
    version_->setStyleSheet(version.isEmpty() ? QString() : "font-weight:600;color:" + uiColor("accent"));
    if (updater_)
        updater_->refresh();
    if (!tray_)
        return;
    tray_->setToolTip(windowTitle());
    const auto actions = tray_->contextMenu()->actions();
    actions.at(0)->setText(trKey("tray_show"));
    actions.at(1)->setText(trKey("about"));
    actions.last()->setText(trKey("tray_quit"));
}

CloseDialog::CloseDialog() : QDialog(nullptr, Qt::Dialog | Qt::FramelessWindowHint)
{
#ifdef Q_OS_MACOS
    setWindowFlag(Qt::NoDropShadowWindowHint);
#endif
    setAttribute(Qt::WA_TranslucentBackground);
    setMinimumWidth(380);
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(20, 20, 20, 20);
    auto *card = new QFrame;
    card->setObjectName("DialogCard");
    auto *shadow = new QGraphicsDropShadowEffect(card);
    shadow->setBlurRadius(30);
    shadow->setColor(QColor(0, 0, 0, 60));
    shadow->setOffset(0, 4);
    card->setGraphicsEffect(shadow);
    outer->addWidget(card);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(28, 24, 28, 20);
    layout->setSpacing(20);
    auto *title = new QLabel(trKey("close_prompt"));
    title->setFont(uiFont(14, true));
    title->setAlignment(Qt::AlignCenter);
    layout->addWidget(title);
    auto *buttons = new QHBoxLayout;
    buttons->setSpacing(10);
    layout->addLayout(buttons);
    const auto add = [&](const QString &key, const QString &color, const QString &hover, int result) {
        auto *button = new QPushButton(trKey(key));
        button->setMinimumHeight(36);
        button->setStyleSheet(toolStyle("QPushButton{color:%1;background:%2;border:0;border-radius:9px;"
            "font:600 13px 'Segoe UI';padding:6px 12px} QPushButton:hover{background:%3}")
            .arg(result ? "#fff" : uiColor("text"), uiColor(color), uiColor(hover)));
        buttons->addWidget(button, 1);
        connect(button, &QPushButton::clicked, this, [this, result] { done(result); });
    };
    add("close_minimize", "accent", "accent_hover", 1);
    add("close_quit", "danger", "danger_hover", 2);
    add("close_cancel", "ghost_bg", "ghost_hover", 0);
    remember_ = new IndicatorBox(uiLanguage() == "en" ? "Remember my choice" :
                                 uiLanguage() == "zh_tw" ? "記住選擇" : "记住选择");
    layout->addWidget(remember_);
    card->setStyleSheet(QStringLiteral(R"(
        QFrame#DialogCard {background:%1;border-radius:14px;}
        QLabel,QCheckBox {background:transparent;color:%2;}
        QCheckBox {spacing:6px;}
        QCheckBox::indicator {width:15px;height:15px;border-radius:3px;
            border:1px solid %3;background:%4;}
        QCheckBox::indicator:hover,QCheckBox::indicator:focus {border-color:%5;}
        QCheckBox::indicator:checked {background:%5;border-color:%5;}
    )").arg(uiColor("card_bg"), uiColor("text"), uiColor("text_sec"),
            uiColor("input_bg"), uiColor("accent")));
}

/**
 * mousePressEvent() - 在关闭弹窗的非按钮区域按住左键时交给系统拖动
 * @event: Qt 分发的按下事件
 */
void CloseDialog::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && windowHandle() && windowHandle()->startSystemMove()) {
        event->accept();
        return;
    }
    QDialog::mousePressEvent(event);
}

QString CloseDialog::selectedAction(QSettings &settings) const
{
    if (result() != 1 && result() != 2)
        return {};
    const auto choice = result() == 1 ? QStringLiteral("tray") : QStringLiteral("quit");
    if (remember_->isChecked())
        settings.setValue("close_behavior", choice);
    return choice;
}

/**
 * toTray() - 处理关闭时的最小化、退出和取消选择
 *
 * Return: 取消关闭或留在托盘时为真，无托盘或要求退出时为假。
 */
bool MainWindow::toTray()
{
    if (forceQuit_ || !tray_ || !QSystemTrayIcon::isSystemTrayAvailable())
        return false;
    auto choice = settings_.value("close_behavior").toString();
    if (choice != "tray" && choice != "quit") {
        CloseDialog dialog;
        dialog.exec();
        choice = dialog.selectedAction(settings_);
        if (choice.isEmpty())
            return true;
    }
    if (choice == "quit")
        return false;
    hide();
    tray_->showMessage(trKey("app_title"), trKey("tray_minimized").replace("{app}", trKey("app_title")),
                       QSystemTrayIcon::Information, 2000);
    return true;
}
