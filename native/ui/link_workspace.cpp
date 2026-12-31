/*
 * link_workspace.cpp - 将驱动选择、双端桥和传输任务绑定到窗口生命周期。
 */
#include "ui/main_window.h"
#include "ui/bridge_tools.h"
#include "ui/hardware_tools.h"
#include "ui/sidebar.h"
#include "ui/xfer_tools.h"
#include "app/diagnostics.h"
#include <QComboBox>
#include <QStatusBar>

/**
 * initLinks() - 绑定独立的硬件目录和会话工具，初始化时不访问驱动
 */
void MainWindow::initLinks()
{
    hardware_ = new HardwareTools(this, settings_, sessions_);
    bridge_ = new BridgeTools(this, settings_);
    xfer_ = new XferTools(this, settings_, sessions_);
    const auto message = [this](const QString &text, bool error) {
        statusBar()->showMessage(text, error ? 6500 : 3500);
    };
    connect(bridge_, &BridgeTools::notice, this, message);
    connect(xfer_, &XferTools::notice, this, message);
    connect(bridge_, &BridgeTools::stateChanged, this, &MainWindow::updateBadges);
    connect(hardware_, &HardwareTools::message, this, [message](const QString &text) { message(text, true); });
    connect(side_, &SideBar::hardwareRequested, this, [this](const QString &key) {
        if (key == "ble_scan")
            hardware_->showBle();
        else if (key == "rtt_device")
            hardware_->showRtt();
        else if (key == "rtt_probe")
            hardware_->refreshProbes();
    });
    connect(hardware_, &HardwareTools::fieldsSelected, this, [this](const QString &id, const QVariantMap &changes) {
        const auto &s = sessions_.current();
        if (s.id != id || s.generation)
            return;
        auto fields = side_->fields();
        fields.insert(changes);
        side_->setFields(fields);
        storeTab();
        saveTimer_.start();
    });
    const auto populate = [this](const QString &name, const QStringList &items, int keep) {
        auto *box = side_->findChild<QComboBox *>(name);
        if (!box)
            return;
        const QSignalBlocker guard(box);
        const auto selected = box->currentText();
        while (box->count() > keep)
            box->removeItem(box->count() - 1);
        box->addItems(items);
        box->setCurrentText(selected);
    };
    connect(hardware_, &HardwareTools::probesReady, this, [populate](const QStringList &items) {
        populate("cb_rtt_probe", items, 1);
    });
    connect(&sessions_, &SessionStore::linkError, this, [this](int index, const QString &reason) {
        Diagnostics::note(settings_.fileName(), Diagnostics::Event::LinkFailure, index + 1, reason);
    });
    connect(&sessions_, &SessionStore::linkUpdated, this, [this](int index, bool restore) {
        if (restore)
            Diagnostics::note(settings_.fileName(), sessions_.at(index).open ? Diagnostics::Event::Connected
                              : Diagnostics::Event::Disconnected, index + 1);
    });
}

/**
 * refreshLinks() - 将语言和主题变化传递到独立窗口
 */
void MainWindow::refreshLinks()
{
    if (!hardware_)
        return;
    hardware_->refresh();
    xfer_->refresh();
    bridge_->refresh();
}

/**
 * stopLinks() - 在连接释放前撤销扫描、桥接与文件任务
 */
void MainWindow::stopLinks()
{
    hardware_->stopAll();
    bridge_->stopAll();
    xfer_->stopAll();
}
