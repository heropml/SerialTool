/*
 * protocol_workspace.cpp - 绑定协议工具、会话任务状态和原版协议预设。
 *
 * 应用模板会替换当前标签集合。用户确认前不修改连接或配置。
 */
#include "ui/main_window.h"
#include "ui/task_guard.h"
#include "ui/record_tools.h"
#include "ui/bridge_tools.h"
#include "ui/xfer_tools.h"
#include "ui/update_tools.h"
#include "ui/plot_tools.h"
#include "ui/dashboard_tools.h"
#include "ui/structured_tools.h"
#include "modbus/modbus_engine.h"
#include "ui/controls.h"
#include "ui/device_center.h"
#include "ui/frame_tools.h"
#include "ui/modbus_tools.h"
#include "ui/send_tools.h"
#include "ui/sidebar.h"
#include "ui/toolbox.h"
#include "ui/script_tools.h"
#include "ui/sequence_tools.h"
#include "ui/reply_tools.h"
#include "ui/trigger_tools.h"
#include <QJsonArray>
#include <QMessageBox>
#include <QStatusBar>
#include <QStyle>
#include <QTextEdit>

/**
 * initProtocol() - 在原始流量入口就绪后绑定独立的主从机和协议分析器
 */
void MainWindow::initProtocol()
{
    engine_ = new ModbusEngine(sessions_, this);
    modbus_ = new ModbusTools(this, settings_, sessions_, *engine_);
    frameTools_ = new FrameTools(this, settings_, sessions_, engine_);
    sessions_.setTaskPolicy([this](const QString &id) {
        const auto owner = engine_->owner(id);
        return owner.isEmpty() ? sendTools_->task(id) : owner;
    }, taskNotice);
    replies_ = new ReplyTools(this, settings_, sessions_, *modbus_);
    connect(engine_, &ModbusEngine::started, replies_, &ReplyTools::refresh);
    connect(engine_, &ModbusEngine::finished, replies_, &ReplyTools::refresh);
    scripts_ = new ScriptTools(this, settings_, sessions_);
    sequences_ = new SequenceTools(this, settings_, sessions_);
    triggers_ = new TriggerTools(this, settings_, sessions_);
    engine_->setReplyFilter([this](const QByteArray &data, QString &note) {
        return replies_->applyFault(data, note);
    });
    connect(engine_, &ModbusEngine::replyNotice, replies_, &ReplyTools::notice);
    connect(replies_, &ReplyTools::stateChanged, this, [this] {
        modbus_->refresh();
        updateBadges();
        saveTimer_.start();
    });
    const auto mark = [this](const QString &id, const QString &text) {
        if (!documents_.contains(id))
            return;
        /* 仅在显示队列中插入装饰行，不进入线路账本、触发器或脚本输入。 */
        pendingFrames_[id].append({false, {}, QDateTime::currentDateTime(), {}, false, false, text});
        if (!renderTimer_.isActive())
            renderTimer_.start(0);
    };
    connect(replies_, &ReplyTools::notice, this, [this, mark](const QString &id, const QString &text) {
        mark(id, text);
        if (id.isEmpty() || id == sessions_.current().id)
            statusBar()->showMessage(text, 3500);
    });
    connect(scripts_, &ScriptTools::stateChanged, this, &MainWindow::updateBadges);
    connect(sequences_, &SequenceTools::stateChanged, this, &MainWindow::updateBadges);
    connect(triggers_, &TriggerTools::stateChanged, this, &MainWindow::updateBadges);
    connect(triggers_, &TriggerTools::externalRequested, triggers_, &TriggerTools::dispatch);
    connect(triggers_, &TriggerTools::notice, this, [this](const QString &text) {
        statusBar()->showMessage(text, 5000);
    });
    connect(triggers_, &TriggerTools::marker, this, mark);
    connect(frameTools_, &FrameTools::fillRequested, this, [this](const QByteArray &data) {
        side_->sw_tx_hex->setChecked(true);
        input_->setPlainText(QString::fromLatin1(data.toHex(' ').toUpper()));
        statusBar()->showMessage(trKey("fb_filled"), 3500);
    });
    connect(modbus_, &ModbusTools::stateChanged, this, &MainWindow::updateBadges);
    connect(&sessions_, &SessionStore::changed, this, &MainWindow::updateBadges);
}

/**
 * refreshProtocol() - 主窗口语言和配色变化后刷新所有已打开的协议窗口
 */
void MainWindow::refreshProtocol()
{
    if (!engine_)
        return;
    refreshData();
    refreshLinks();
    refreshDesktop();
    frameTools_->refresh();
    modbus_->refresh();
    replies_->refresh();
    scripts_->refresh();
    sequences_->refresh();
    triggers_->refresh();
    if (devices_)
        devices_->refresh();
    if (toolbox_)
        toolbox_->refresh();
    updateBadges();
}

/**
 * updateBadges() - 汇总所有会话的状态，自动应答开关只反映当前标签
 */
void MainWindow::updateBadges()
{
    bool scanning = false, polling = modbus_->polling(), answering = false;
    bool sequence = sequences_ && sequences_->running();
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto &s = sessions_.at(i);
        const auto owner = engine_->owner(s.id);
        polling |= owner == "master";
        scanning |= owner == "scan";
        sequence |= sessions_.task(s.id) == "sequence";
        answering |= s.otherPreferences.value("ar_enabled").toBool();
    }
    reply_->setChecked(sessions_.current().otherPreferences.value("ar_enabled").toBool());
    for (auto *badge : findChildren<QLabel *>("WorkspaceStatusBadge")) {
        const auto name = badge->property("statusFor").toString();
        if (name != "device_title" && name != "mbm_open" && name != "ar_title"
            && name != "seq_title" && name != "trg_title" && name != "structured_title" && name != "bg_title")
            continue;
        const bool scan = name == "device_title";
        const bool running = name == "bg_title" ? bridge_ && bridge_->running() :
                             name == "structured_title" ? structured_ && structured_->recording() : scan ? scanning : name == "ar_title" ? answering :
                             name == "seq_title" ? sequence :
                             name == "trg_title" ? triggers_->active() : polling;
        const auto label = (scan || name == "seq_title" || name == "structured_title" || name == "bg_title") ? (running ? "workspace_running" : "workspace_stopped")
                                : (running ? "workspace_enabled" : "workspace_inactive");
        badge->setProperty("ui_key", label);
        badge->setText(trKey(label));
        if (badge->property("active").toBool() != running) {
            badge->setProperty("active", running ? "true" : "false");
            badge->style()->unpolish(badge);
            badge->style()->polish(badge);
        }
    }
}

/**
 * openTool() - 按稳定标识打开对应工具，按需构建窗口
 * @id: 工作台目录中的工具键
 */
void MainWindow::openTool(const QString &id)
{
    if (id == "xfer_title")
        xfer_->showDialog();
    else if (id == "bg_title")
        bridge_->showDialog();
    else if (id == "about")
        updater_->showDialog();
    else if (id == "rr_title")
        records_->showDialog();
    else if (id == "rd_title")
        records_->showDiff();
    else if (id == "plot_open" || id == "plot_io_graph")
        plot_->showDialog(id == "plot_io_graph", rates_.value(sessions_.current().id));
    else if (id == "dash_open")
        dashboard_->showDialog();
    else if (id == "structured_title")
        structured_->showDialog();
    else if (id == "fb_title")
        frameTools_->showBuilder();
    else if (id == "frame_open")
        frameTools_->showParser();
    else if (id == "mbm_open")
        modbus_->showMaster();
    else if (id == "ar_title")
        replyDialog();
    else if (id == "trg_title")
        triggers_->showDialog();
    else if (id == "seq_title")
        sequences_->showDialog();
    else if (id == "sc_title")
        scripts_->showDialog();
    else if (id == "tb_title" || id == "device_title") {
        if (id == "tb_title" && !toolbox_)
            toolbox_ = new Toolbox(this);
        QDialog *dialog = id == "device_title" ? static_cast<QDialog *>(devices_) : toolbox_;
        dialog->showNormal();
        dialog->raise();
        dialog->activateWindow();
    }
}

/**
 * applyTemplate() - 确认断开并以单个未连接会话载入协议模板
 *
 * Context: 对话框允许嵌套事件，持久化模板失败时保留原会话。
 */
void MainWindow::applyTemplate()
{
    auto confirm = [this](const QString &title, const QString &text, const QString &ok) {
        QMessageBox box(QMessageBox::Question, trKey(title), text, QMessageBox::NoButton, this);
        auto *yes = box.addButton(trKey(ok), QMessageBox::AcceptRole);
        box.addButton(trKey("cancel"), QMessageBox::RejectRole);
        box.exec();
        return box.clickedButton() == yes;
    };
    const auto name = templates_->currentText();
    auto preset = catalog()["templates"][templates_->currentIndex()]["settings"].toObject().toVariantMap();
    if (preset.isEmpty() || !confirm("workspace_template_title",
        trKey("workspace_template_confirm").replace("{name}", name), "workspace_template_apply"))
        return;
    if (!confirmSwitch() || !prepareImport(preset))
        return;
    QVariantMap previous;
    const auto keys = preset.keys() + QStringList{"frame_header", "frame_fields"};
    for (const auto &key : keys) {
        if (settings_.contains(key))
            previous[key] = settings_.value(key);
        if (preset.contains(key))
            settings_.setValue(key, preset.value(key));
        else
            settings_.remove(key);
    }
    settings_.sync();
    if (settings_.status() != QSettings::NoError) {
        for (const auto &key : keys) {
            if (previous.contains(key))
                settings_.setValue(key, previous.value(key));
            else
                settings_.remove(key);
        }
        statusBar()->showMessage(trKey("workspace_template_fail").replace("{err}", settings_.fileName()), 4000);
        return;
    }
    storeTab();
    scripts_->stopAll();
    sequences_->stopAll();
    sendTools_->stopAll();
    while (sessions_.count() > 1)
        forgetTab(sessions_.count() - 1);
    sessions_.add();
    forgetTab(0);
    sessions_.rename(0, {});
    applyTerminalSettings(preset);
    save();
    statusBar()->showMessage(trKey("workspace_template_applied").replace("{name}", name), 3500);
}
