/*
 * terminal_actions.cpp - 终端日志、配置副本、快速开始和应答入口。
 *
 * 从外部文件只读取当前阶段支持的参数，不执行脚本、不自动连接。
 */
#include "ui/export_target.h"
#include "ui/main_window.h"
#include "session/setting_value.h"
#include "ui/controls.h"
#include "ui/receive_tools.h"
#include "ui/send_tools.h"
#include "ui/sidebar.h"
#include "ui/terminal_mode.h"
#include "ui/frame_tools.h"
#include "ui/modbus_tools.h"
#include "ui/trigger_tools.h"
#include "ui/sequence_tools.h"
#include "ui/reply_tools.h"
#include "ui/script_tools.h"
#include "automation/import_gate.h"
#include "ui/task_guard.h"
#include "project/project.h"
#include "ui/connection_presets.h"
#include "ui/device_center.h"
#include "ui/plot_tools.h"
#include "ui/dashboard_tools.h"
#include "ui/structured_tools.h"
#include <QMessageBox>
#include <QDir>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QStatusBar>
#include <QTextEdit>


/**
 * readFile() - 以普通发送区的编码和 HEX 设置载入本地文件
 * @path: 用户选择或拖入的文件路径
 */
void MainWindow::readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        statusBar()->showMessage(trKey("err_read_failed").replace("{e}", file.errorString()), 3500);
        return;
    }
    const auto data = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        statusBar()->showMessage(trKey("err_read_failed").replace("{e}", file.errorString()), 3500);
        return;
    }
    auto encoding = side_->cb_encoding->currentData().toString();
    if (encoding == "auto")
        encoding = "utf-8";
    input_->setPlainText(side_->sw_tx_hex->isChecked() ? QString::fromLatin1(data.toHex(' ').toUpper())
                                                       : SessionStore::decodeText(data, encoding));
    settings_.setValue("send_last_dir", QFileInfo(path).absolutePath());
}

/**
 * logState() - 显示当前会话实际打开的文件，完整路径放在提示中
 */
void MainWindow::logState()
{
    const auto path = logs_.current(sessions_.current().id);
    auto *toggle = findChild<QAbstractButton *>("sw_log_file");
    const QSignalBlocker block(toggle);
    toggle->setChecked(!path.isEmpty());
    logPath_->setVisible(!path.isEmpty());
    logPath_->setText("📝 " + logPath_->fontMetrics().elidedText(path, Qt::ElideMiddle, qMax(120, width() - 800)) + "  │");
    logPath_->setToolTip(path);
}

/**
 * toggleLog() - 选择新的日志路径或手动停止记录
 * @on: 开启时为真
 *
 * Context: 文件选择期间允许原连接完成握手，不得将结果给已替换的连接。
 */
void MainWindow::toggleLog(bool on)
{
    flushFrames();
    const auto id = sessions_.current().id;
    const auto gen = sessions_.current().generation;
    const bool restoring = reprompt_.remove(id);
    const auto preferences = sessions_.current().otherPreferences;
    const auto base = restoring ? preferences.value("log_base_path").toString() : QString();
    if (!on) {
        const auto old = logs_.current(id);
        logs_.stop(id);
        statusBar()->showMessage(trKey("log_stopped").replace("{path}", old), 3000);
    } else {
        logs_.stop(id);
        const auto name = QDateTime::currentDateTime().toString("'data_log_'yyyyMMdd_HHmmss'.log'");
        const auto path = QFileDialog::getSaveFileName(this, trKey("dlg_log_path"),
            base.isEmpty() ? QDir(settings_.value("log_last_dir").toString()).filePath(name) : base,
            trKey("filter_text"));
        const auto &s = sessions_.current();
        if (!path.isEmpty() && s.id == id && (!gen || gen == s.generation)) {
            QString token = s.protocol;
            if (token == "Serial")
                token = side_->fields().value("ser_port").toString();
            else if (token == "BLE" || token == "RTT") {
                const auto device = side_->fields().value(token == "BLE" ? "ble_address" : "rtt_device").toString().trimmed();
                if (!device.isEmpty())
                    token = device;
            } else if (token == "TCP Client") {
                const auto fields = side_->fields();
                const auto host = fields.value("net_remote_ip").toString().trimmed();
                const auto port = fields.value("net_remote_port").toString().trimmed();
                if (!host.isEmpty() && !port.isEmpty())
                    token = host + "_" + port;
            }
            const auto limit = LiveLog::limit(findChild<QComboBox *>("cb_log_split")->currentText());
            const int segment = path == base ? preferences.value("log_seg").toInt() : 0;
            auto error = logs_.start(id, path, token, limit, QDateTime::currentDateTime(), segment);
            if (error.isEmpty()) {
                settings_.setValue("log_last_dir", QFileInfo(path).absolutePath());
                error = trKey("log_started").replace("{path}", logs_.current(id));
            }
            statusBar()->showMessage(error, 3500);
        }
    }
    logState();
    refreshTabs();
    saveTimer_.start();
}

/**
 * logText() - 将普通正文或逐键终端回显写到原标签
 * @id: 产生正文的会话标识
 * @text: 解码后的日志文本
 * @block: 是否按需从新行开始
 */
void MainWindow::logText(const QString &id, const QString &text, bool block)
{
    const auto old = logs_.current(id);
    if (old.isEmpty())
        return;
    const auto message = logs_.write(id, text, block);
    if (!message.isEmpty())
        statusBar()->showMessage(message, 5000);
    if (old != logs_.current(id)) {
        if (id == loadedId_)
            logState();
        refreshTabs();
        saveTimer_.start();
    }
}

/**
 * prepareImport() - 授权所有可执行资源后再确认断开受影响的连接
 * @options: 从配置或工程读取的平铺字典，成功后仅含已授权的执行内容
 *
 * Return: 可继续应用设置为真，取消、任务占用或不可写时为假。
 */
bool MainWindow::prepareImport(QVariantMap &options)
{
    const bool hadValues = !options.isEmpty();
    if (!Automation::confirmImport(this, options) || (hadValues && options.isEmpty()))
        return false;
    if (!settings_.isWritable()) {
        statusBar()->showMessage(trKey("profile_save_fail_title"), 4000);
        return false;
    }
    bool connected = false;
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto &session = sessions_.at(i);
        const auto task = sessions_.task(session.id);
        if (isHardBusy(task)) {
            statusBar()->showMessage(taskNotice(task), 4000);
            return false;
        }
        connected |= session.generation != 0;
    }
    if (!connected)
        return true;
    QMessageBox box(QMessageBox::Question, trKey("project_disconnect_title"),
        trKey("project_disconnect_body"), QMessageBox::NoButton, this);
    auto *yes = box.addButton(trKey("project_disconnect"), QMessageBox::AcceptRole);
    box.addButton(trKey("cancel"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() != yes)
        return false;
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto task = sessions_.task(sessions_.at(i).id);
        if (isHardBusy(task)) {
            statusBar()->showMessage(taskNotice(task), 4000);
            return false;
        }
    }
    storeTab();
    const int selected = sessions_.currentIndex();
    sendTools_->stopAll();
    sequences_->stopAll();
    for (int i = 0; i < sessions_.count(); ++i) {
        if (sessions_.at(i).generation) {
            sessions_.select(i);
            sessions_.closeLink();
        }
    }
    sessions_.select(selected);
    return true;
}

/**
 * flushEditors() - 在读取配置快照或替换工程前提交各窗口尚未落盘的编辑
 *
 * Context: 界面线程，可能同步写入当前配置。
 */
void MainWindow::flushEditors()
{
    receiveTools_->flushPending();
    triggers_->flush();
    replies_->commit();
    sequences_->save();
    if (auto *presets = side_->findChild<ConnectionPresets *>())
        presets->flush();
    frameTools_->flushPending();
    devices_->flushPending();
}

/**
 * transferSettings() - 用原版 JSON 外壳导入导出终端、协议和自动化配置
 * @importing: 读取为真，保存为假
 */
void MainWindow::transferSettings(bool importing)
{
    if (importing) {
        const auto path = QFileDialog::getOpenFileName(this, trKey("cfg_import"), {}, "JSON (*.json)");
        if (path.isEmpty())
            return;
        QVariantMap values;
        const auto error = Automation::readOptions(path, values);
        if (!error.isEmpty()) {
            statusBar()->showMessage(trKey("cfg_import_fail").replace("{err}", error), 4000);
            return;
        }
        values = Project::filtered(values, true);
        const auto invalid = Project::invalidCollection(values);
        if (!invalid.isEmpty()) {
            statusBar()->showMessage(trKey("cfg_import_fail").replace("{err}", invalid), 4000);
            return;
        }
        if (values.isEmpty()) {
            statusBar()->showMessage(trKey("cfg_import_fail").replace("{err}", uiLanguage() == "en" ? "No recognized settings" :
                    uiLanguage() == "zh_tw" ? "沒有可識別的設定項" : "没有可识别的配置项"), 4000);
            return;
        }
        if (!prepareImport(values))
            return;
        flushEditors();
        auto merged = snapshot(true);
        merged.insert(values);
        if (!replaceProject(merged, true))
            return;
        save();
        if (settings_.status() != QSettings::NoError) {
            statusBar()->showMessage(trKey("profile_save_fail_title"), 4000);
            return;
        }
        statusBar()->showMessage(trKey("cfg_imported").replace("{n}", QString::number(values.size())), 3000);
        return;
    }
    auto path = QFileDialog::getSaveFileName(this, trKey("cfg_export"), "CommTool_config.json", "JSON (*.json)");
    const auto selectedPath = path;
    if (path.isEmpty())
        return;
    if (!path.endsWith(".json", Qt::CaseInsensitive))
        path += ".json";
    if (!confirmExportTarget(this, selectedPath, path))
        return;
    save();
    const auto values = snapshot(true);
    QSaveFile file(path);
    const auto bytes = QJsonDocument(QJsonObject{{"_app", "CommTool"}, {"_version", catalog()["version"]},
        {"settings", QJsonObject::fromVariantMap(values)}}).toJson();
    const bool ok = file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
    statusBar()->showMessage(ok ? trKey("cfg_exported").replace("{path}", path)
                                 : trKey("cfg_export_fail").replace("{err}", file.errorString()), 4000);
}

/**
 * applyTerminalSettings() - 只恢复已支持的配置键，禁止启动任务
 * @options: 已完成外部动作和脚本授权的原版配置字典
 */
void MainWindow::applyTerminalSettings(const QVariantMap &options)
{
    if (sessions_.current().generation)
        return;
    flushFrames();
    {
        QScopedValueRollback<bool> guard(loading_, true);
        auto imported = Project::filtered(options, true);
        if (imported.contains("ser_baud") && imported.value("ser_baud").toString().trimmed().isEmpty())
            imported["ser_baud"] = "115200";
        const auto flag = [&](const QString &key) {
            const auto value = options.value(key);
            if (value.typeId() != QMetaType::QString)
                return value.toBool();
            const auto text = value.toString().trimmed().toLower();
            return text == "true" || text == "1" || text == "yes" || text == "on";
        };
        /* 保存已解析的开关，防止重启后把非空的 off 字符串当成开启。 */
        for (const QString key : {"terminal_mode", "rtt_reset", "serial_dtr", "serial_rts"})
            if (imported.contains(key))
                imported[key] = flag(key);
        auto fields = side_->fields();
        for (auto it = fields.begin(); it != fields.end(); ++it)
            if (imported.contains(it.key()))
                it.value() = imported.value(it.key());
        side_->setFields(fields);
        const auto set = [&](const char *name, const char *key) {
            if (options.contains(key)) {
                const bool enabled = flag(key);
                imported[key] = enabled;
                findChild<QAbstractButton *>(name)->setChecked(enabled);
            }
        };
        set("sw_ansi", "ansi_color");
        set("sw_line_split", "line_split");
        set("sw_packet_split", "packet_split");
        set("sw_freeze_view", "freeze_view");
        set("sw_show_timestamp", "show_timestamp");
        set("sw_wrap", "wrap");
        set("sw_tx_hex", "tx_hex");
        set("sw_append_newline", "append_newline");
        set("sw_term_echo", "terminal_echo");
        const auto index = [&](const char *name, const char *key, int fallback = 0) {
            if (!options.contains(key))
                return;
            auto *box = findChild<QComboBox *>(name);
            const auto selected = SettingValue::choice(options.value(key), box->count(), fallback);
            box->setCurrentIndex(selected);
            imported[key] = selected;
        };
        index("cb_numview_type", "numview_type", 2);
        index("cb_checksum", "checksum_idx");
        index("cb_append_nl", "append_nl_mode");
        index("cb_line_nl", "line_nl_mode");
        index("cb_term_enter", "terminal_enter");
        if (options.contains("encoding"))
            selectValue(side_->cb_encoding, options.value("encoding").toString().toLower());
        if (options.contains("ts_format"))
            selectValue(side_->cb_ts_format, options.value("ts_format"));
        if (options.contains("hexdump_width"))
            findChild<QComboBox *>("cb_hexdump_width")->setCurrentText(options.value("hexdump_width").toString());
        if (options.contains("log_split"))
            findChild<QComboBox *>("cb_log_split")->setCurrentText(options.value("log_split").toString());
        sessions_.current().display["rx_hex"] = flag("rx_hex");
        selectValue(side_->cb_view_mode, flag("hexdump_view") ? "dump" : flag("numview") ? "num"
                                                          : flag("rx_hex") ? "hex" : "text");
        if (options.contains("period_ms")) {
            sessions_.current().otherPreferences["period_ms"] = options.value("period_ms").toString();
            findChild<QLineEdit *>("ed_period_ms")->setText(options.value("period_ms").toString());
        }
        if (options.contains("packet_timeout"))
            findChild<QLineEdit *>("ed_packet_timeout")->setText(options.value("packet_timeout").toString());
        if (options.contains("max_lines")) {
            const auto limit = SettingValue::bounded(options.value("max_lines").toString(), 100, 1000000, 10000);
            side_->ed_max_lines->setText(QString::number(limit));
            imported["max_lines"] = limit;
            for (auto *doc : std::as_const(documents_))
                doc->setMaximumBlockCount(limit);
        }
        if (options.contains("recv_font_size")) {
            fontSize_ = SettingValue::bounded(options.value("recv_font_size"), 7, 28, 10);
            imported["recv_font_size"] = fontSize_;
        }
        output_->document()->setDefaultFont(monoFont(fontSize_));
        output_->setLineWrapMode(side_->sw_wrap->isChecked() ? QTextEdit::WidgetWidth : QTextEdit::NoWrap);
        for (auto it = imported.cbegin(); it != imported.cend(); ++it)
            settings_.setValue(it.key(), it.value());
        if (options.contains("language"))
            selectValue(language_, options.value("language"));
        if (options.contains("theme")) {
            const auto theme = options.value("theme");
            skin_->setCurrentIndex(qMax(0, skin_->findData(theme)));
            if (palette_->findData(theme) >= 0)
                selectValue(palette_, theme);
        }
        for (auto *box : {palette_, glassMode_, classicMode_}) {
            const QString key = box == palette_ ? "classic_palette" :
                                box == glassMode_ ? "appearance" : "classic_appearance";
            if (options.contains(key))
                selectValue(box, options.value(key));
        }
        if (options.contains("terminal_mode"))
            sessions_.current().display["terminal_on"] = flag("terminal_mode");
        if (options.contains("autoreply_on")) {
            const bool enabled = flag("autoreply_on") && !flag("modbus_master_on");
            sessions_.current().otherPreferences["ar_enabled"] = enabled;
            settings_.setValue("autoreply_on", enabled);
            modbus_->refresh();
            updateBadges();
        }
        triggers_->reload();
        scripts_->reloadConfig();
        sequences_->reloadConfig();
        modbus_->reload();
        replies_->reload();
        if (auto *presets = side_->findChild<ConnectionPresets *>())
            presets->reloadConfig();
        devices_->reload();
        plot_->reload();
        dashboard_->reload();
        structured_->reload();
        sendTools_->reload(true);
        frameTools_->reload();
        receiveTools_->reload();
        terminalMode_->sync();
        receiveTools_->sync();
        if (options.contains("send_text"))
            input_->setPlainText(options.value("send_text").toString());
    }
    storeTab();
    saveTimer_.start();
}

/**
 * snapshot() - 收集当前表单及已提交工具配置，忽略机器路径和窗口几何
 * @personal: 配置导出包含个人偏好，工程文件不包含
 *
 * Return: 可导出的键值副本。
 */
QVariantMap MainWindow::snapshot(bool personal)
{
    storeTab();
    const auto &s = sessions_.current();
    auto values = side_->fields();
    const auto &d = s.display;
    for (const auto &key : {"rx_hex", "tx_hex", "show_timestamp", "ts_format", "freeze_view",
             "packet_split", "packet_timeout", "line_split", "max_lines", "encoding",
             "hexdump_width", "log_split"})
        values[key] = d.value(key);
    values["wrap"] = side_->sw_wrap->isChecked();
    values["send_text"] = input_->toPlainText();
    values["autoreply_on"] = s.otherPreferences.value("ar_enabled").toBool();
    values["append_newline"] = d.value("append_nl_on");
    values["append_nl_mode"] = d.value("append_nl");
    values["checksum_idx"] = d.value("checksum");
    values["hexdump_view"] = d.value("hexdump_on");
    values["numview"] = d.value("numview_on");
    values["numview_type"] = findChild<QComboBox *>("cb_numview_type")->currentIndex();
    values["line_nl_mode"] = d.value("line_nl");
    values["ansi_color"] = d.value("ansi_on");
    values["terminal_mode"] = terminalMode_->active();
    terminalMode_->collectOptions(values);
    values["period_ms"] = findChild<QLineEdit *>("ed_period_ms")->text();
    values["recv_font_size"] = fontSize_;
    if (personal) {
        values["theme"] = (skin_->currentIndex() ? skin_ : palette_)->currentData();
        values["classic_palette"] = palette_->currentData();
        values["appearance"] = glassMode_->currentData();
        values["classic_appearance"] = classicMode_->currentData();
        values["language"] = uiLanguage();
    }
    for (const auto &key : Project::keys(personal))
        if (!values.contains(key) && settings_.contains(key))
            values[key] = settings_.value(key);
    return Project::filtered(values, personal);
}

/**
 * toggleReply() - 双击切换当前会话的应答开关
 */
void MainWindow::toggleReply()
{
    replies_->toggle();
}

/**
 * replyDialog() - 打开原版应答规则、仿真及从机编辑入口
 */
void MainWindow::replyDialog()
{
    reply_->setChecked(sessions_.current().otherPreferences.value("ar_enabled").toBool());
    replies_->showDialog();
}
