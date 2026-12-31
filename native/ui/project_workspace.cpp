/*
 * project_workspace.cpp - 工程生命周期、授权、原子保存和最近项目。
 * 完成授权和持久化检查后才替换工作区，不从工程自动打开硬件。
 */
#include "ui/export_target.h"
#include "ui/main_window.h"
#include "project/project.h"
#include "app/diagnostics.h"
#include "ui/project_wizard.h"
#include "ui/sidebar.h"
#include "ui/controls.h"
#include "ui/reply_tools.h"
#include "ui/sequence_tools.h"
#include "ui/trigger_tools.h"
#include "ui/receive_tools.h"
#include <QFileDialog>
#include <QSet>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMessageBox>
#include <QStatusBar>

namespace {
/**
 * projectIdentity() - 生成供历史记录去重和失效清理使用的本地路径
 * @path: 非空工程文件名，可含系统原生路径分隔符
 *
 * Return: 清理后的绝对路径，在 Windows 上忽略大小写。
 */
QString projectIdentity(const QString &path)
{
    auto absolute = QFileInfo(path).absoluteFilePath();
#ifdef Q_OS_WIN
    absolute = absolute.toCaseFolded();
#endif
    return absolute;
}

/**
 * removeRecent() - 移除指向同一工程的历史路径
 * @paths: 需原地更新的历史列表
 * @path: 非空工程文件名
 */
void removeRecent(QStringList &paths, const QString &path)
{
    const auto target = projectIdentity(path);
    paths.removeIf([&](const QString &item) { return projectIdentity(item) == target; });
}

/**
 * choosePath() - 选择保存目标并补齐工程后缀
 * @parent: 发起操作的窗口
 * @name: 建议文件名，不含后缀
 *
 * Return: 文件路径，取消时为空。
 */
QString choosePath(QWidget *parent, const QString &name)
{
    auto path = QFileDialog::getSaveFileName(parent, trKey("project_save"),
        (name.isEmpty() ? "CommTool_project" : name) + ".ctproj", trKey("project_filter"));
    const auto selectedPath = path;
    if (!path.isEmpty() && !path.endsWith(".ctproj", Qt::CaseInsensitive))
        path += ".ctproj";
    if (!confirmExportTarget(parent, selectedPath, path))
        return {};
    return path;
}
}

/**
 * recentProjects() - 读取最近使用的有效路径，清理失效和重复的历史记录
 *
 * Return: 至多八项，最近使用的排在前面。
 */
QStringList MainWindow::recentProjects() const
{
    QStringList paths;
    const auto raw = settings_.value("recent_projects");
    const auto items = raw.typeId() == QMetaType::QStringList || raw.typeId() == QMetaType::QVariantList
        ? QJsonArray::fromVariantList(raw.toList()) : QJsonDocument::fromJson(raw.toByteArray()).array();
    QSet<QString> seen;
    for (const auto &item : items) {
        const auto path = item.toString();
        if (path.isEmpty() || path.startsWith(":/") || !QFileInfo(path).isFile())
            continue;
        const auto key = projectIdentity(path);
        if (seen.contains(key))
            continue;
        seen.insert(key);
        paths << QFileInfo(path).absoluteFilePath();
        if (paths.size() == 8)
            break;
    }
    const auto clean = QJsonArray::fromStringList(paths);
    if (items != clean)
        settings_.setValue("recent_projects", QString::fromUtf8(QJsonDocument(clean).toJson(QJsonDocument::Compact)));
    return paths;
}

/**
 * refreshQuickRecent() - 让快速开始入口始终指向最近一个仍存在的工程
 *
 * Return: 最近的有效路径，无可用工程时返回空串。
 */
QString MainWindow::refreshQuickRecent()
{
    const auto path = recentProjects().value(0);
    quickRecent_->setToolTip(path);
    quickRecent_->setVisible(!path.isEmpty());
    fitActions();
    return path;
}

/**
 * setProject() - 在成功切换后登记工程身份和未修改基准
 * @name: 当前工程名，空串代表关闭
 * @path: 本地文件或内置资源路径，关闭时为空
 * @meta: 工程元数据
 */
void MainWindow::setProject(const QString &name, const QString &path, const QVariantMap &meta)
{
    projectName_ = name;
    projectMeta_ = meta;
    projectPath_ = path.isEmpty() || path.startsWith(":/") ? QString() : QFileInfo(path).absoluteFilePath();
    auto recent = recentProjects();
    if (path.isEmpty())
        settings_.remove("last_project_path");
    else if (!projectPath_.isEmpty()) {
        removeRecent(recent, projectPath_);
        recent.prepend(projectPath_);
        settings_.setValue("last_project_path", projectPath_);
    }
    settings_.setValue("recent_projects", QString::fromUtf8(
        QJsonDocument(QJsonArray::fromStringList(recent.mid(0, 8))).toJson(QJsonDocument::Compact)));
    refreshQuickRecent();
    baseline_ = name.isEmpty() || path.startsWith(":/") ? QVariantMap{} : snapshot();
    projectLabel();
    saveTimer_.start();
}

/**
 * projectLabel() - 更新工程按钮及未保存标记
 */
void MainWindow::projectLabel()
{
    if (projectName_.isEmpty()) {
        project_->setText(trKey("project_menu"));
        project_->setToolTip(trKey("project_menu"));
        return;
    }
    const auto suffix = snapshot() != baseline_ ? " *" : "";
    project_->setText(project_->fontMetrics().elidedText(projectName_ + suffix, Qt::ElideMiddle, 172));
    project_->setToolTip(projectPath_.isEmpty() ? projectName_ : projectPath_);
}

/**
 * confirmSwitch() - 在退出和工程切换前处理待保存的配置
 *
 * Return: 无变更、保存成功或明确放弃时为真，取消及保存失败阻止后续操作。
 */
bool MainWindow::confirmSwitch()
{
    flushEditors();
    if (projectName_.isEmpty())
        return true;
    if (baseline_ == snapshot())
        return true;
    QMessageBox dialog(QMessageBox::Question, trKey("project_unsaved_title"),
        trKey("project_unsaved_body").replace("{name}", projectName_), QMessageBox::NoButton, this);
    auto *write = dialog.addButton(trKey("project_save"), QMessageBox::AcceptRole);
    auto *discard = dialog.addButton(trKey("project_discard"), QMessageBox::DestructiveRole);
    dialog.addButton(trKey("cancel"), QMessageBox::RejectRole);
    dialog.exec();
    return dialog.clickedButton() == discard || (dialog.clickedButton() == write && saveProject());
}

/**
 * replaceProject() - 先检查配置可写性，再以独立未连接会话应用新设置
 * @options: 已合并资源并确认授权的配置
 * @personal: 导入普通配置时包含个人偏好，工程切换时排除
 * @saveNew: 可选的新工程写入回调，配置写盘后同步执行，非空错误会触发回滚
 *
 * Return: 成功替换为真，落盘失败恢复原有配置并保留会话。
 */
bool MainWindow::replaceProject(const QVariantMap &options, bool personal,
                                const std::function<QString()> &saveNew)
{
    const auto keys = Project::keys(personal) + QStringList{"frame_header", "frame_fields"};
    const auto incoming = Project::filtered(options, personal);
    QVariantMap old;
    for (const auto &key : keys)
        if (settings_.contains(key))
            old[key] = settings_.value(key);
    const auto replace = [&](const QVariantMap &values) {
        for (const auto &key : keys) {
            if (values.contains(key))
                settings_.setValue(key, values.value(key));
            else
                settings_.remove(key);
        }
        settings_.sync();
    };
    replace(incoming);
    if (settings_.status() != QSettings::NoError) {
        replace(old);
        statusBar()->showMessage(trKey("project_apply_fail").replace("{err}", settings_.fileName()), 5000);
        return false;
    }
    if (saveNew) {
        const auto error = saveNew();
        if (!error.isEmpty()) {
            replace(old);
            statusBar()->showMessage(trKey("project_save_fail").replace("{err}", error), 5000);
            return false;
        }
    }
    stopData();
    while (sessions_.count() > 1)
        forgetTab(sessions_.count() - 1);
    sessions_.add();
    forgetTab(0);
    sessions_.rename(0, {});
    fontSize_ = 10;
    side_->setFields({});
    auto initial = incoming;
    /* 工程切换不能沿用上一工程的换行开关或文档容量。 */
    if (!initial.contains("wrap"))
        initial["wrap"] = true;
    if (!initial.contains("max_lines"))
        initial["max_lines"] = 10000;
    for (const QString key : {"terminal_enter", "terminal_echo", "terminal_mode", "autoreply_on"})
        if (!initial.contains(key))
            initial[key] = 0;
    applyTerminalSettings(initial);
    selectPage(0);
    return true;
}

/**
 * restoreProject() - 仅在空闲启动阶段尝试恢复上次成功打开的文件
 */
void MainWindow::restoreProject()
{
    if (!projectName_.isEmpty() || !settings_.value("restore_last_project", true).toBool())
        return;
    const auto path = settings_.value("last_project_path").toString();
    if (path.isEmpty())
        return;
    bool invalid = false;
    if (!QFileInfo(path).isFile() || (!openProject(path, true, &invalid) && invalid)) {
        settings_.remove("last_project_path");
        auto paths = recentProjects();
        removeRecent(paths, path);
        settings_.setValue("recent_projects", QString::fromUtf8(
            QJsonDocument(QJsonArray::fromStringList(paths)).toJson(QJsonDocument::Compact)));
        refreshQuickRecent();
        settings_.sync();
    }
}

/**
 * openProject() - 载入文件或内置示例，执行统一的导入授权
 * @path: 文件路径或只读资源
 * @restore: 启动恢复时不显示常规通知
 * @invalid: 非空时写入工程读取或解析失败标志，用户取消不算失败
 *
 * Return: 已成功切换到目标工程时为真。
 */
bool MainWindow::openProject(const QString &path, bool restore, bool *invalid)
{
    QVariantMap values, meta;
    QString name;
    const auto error = Project::load(path, values, name, meta);
    if (invalid)
        *invalid = !error.isEmpty();
    if (!error.isEmpty()) {
        if (!restore)
            statusBar()->showMessage(trKey("project_open_fail").replace("{err}", error), 5000);
        return false;
    }
    if (!confirmSwitch() || !prepareImport(values) || !replaceProject(values))
        return false;
    Diagnostics::note(settings_.fileName(), Diagnostics::Event::ProjectOpened);
    setProject(name, path, meta);
    if (!restore)
        statusBar()->showMessage(trKey("project_opened").replace("{path}", path), 4000);
    return true;
}

/**
 * saveProject() - 以当前视图和已提交的工具资源写入工程
 * @saveAs: 忽略当前文件名并选择新路径
 * @path: 已确认的保存目标，留空时根据工程身份选择
 *
 * Return: 工程写入并更新基准后为真。
 */
bool MainWindow::saveProject(bool saveAs, QString path)
{
    if (path.isEmpty())
        path = saveAs || projectPath_.isEmpty() ? choosePath(this, projectName_) : projectPath_;
    if (path.isEmpty())
        return false;
    flushEditors();
    const auto values = snapshot();
    const auto name = projectName_.isEmpty() ? trKey("project_untitled") : projectName_;
    auto meta = projectMeta_;
    meta["connection_type"] = values.value("net_proto");
    auto views = meta.value("views").toMap();
    views["terminal"] = true;
    views["hex"] = values.value("rx_hex");
    views["timestamp"] = values.value("show_timestamp");
    meta["views"] = views;
    const auto error = Project::save(path, values, name, meta);
    if (!error.isEmpty()) {
        statusBar()->showMessage(trKey("project_save_fail").replace("{err}", error), 5000);
        return false;
    }
    Diagnostics::note(settings_.fileName(), Diagnostics::Event::ProjectSaved);
    setProject(name, path, meta);
    statusBar()->showMessage(trKey("project_saved").replace("{path}", projectPath_), 4000);
    return true;
}

/**
 * newProject() - 先收集向导选项和文件路径，保存模板成功后再切换工作区
 */
void MainWindow::newProject()
{
    QStringList connections;
    for (int i = 0; i < side_->cb_proto->count(); ++i)
        connections << side_->cb_proto->itemText(i);
    ProjectWizard wizard(connections, this);
    if (wizard.exec() != QDialog::Accepted || !confirmSwitch())
        return;
    QMessageBox box(QMessageBox::Question, trKey("project_reset_title"), trKey("project_reset_body"),
                    QMessageBox::NoButton, this);
    auto *ok = box.addButton(trKey("project_reset_ok"), QMessageBox::AcceptRole);
    box.addButton(trKey("cancel"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() != ok)
        return;
    const auto meta = wizard.metadata();
    const auto name = meta.value("name").toString();
    const auto path = choosePath(this, name);
    if (path.isEmpty())
        return;
    const auto views = meta.value("views").toMap();
    QVariantMap values;
    for (const QJsonValue spec : catalog()["templates"].toArray())
        if (spec["id"].toString() == meta.value("protocol_template").toString())
            values = spec["settings"].toObject().toVariantMap();
    values["net_proto"] = meta.value("connection_type");
    values["rx_hex"] = views.value("hex");
    values["show_timestamp"] = views.value("timestamp");
    if (!prepareImport(values))
        return;
    if (!replaceProject(values, false, [&] { return Project::save(path, values, name, meta); }))
        return;
    Diagnostics::note(settings_.fileName(), Diagnostics::Event::ProjectSaved);
    setProject(name, path, meta);
    if (views.value("plot").toBool())
        openTool("plot_open");
    if (views.value("dashboard").toBool())
        openTool("dash_open");
}
