/*
 * export_target.h - 文件选择后校验补全扩展名得到的实际写入路径。
 */
#pragma once
#include "ui/resources.h"
#include <QFileInfo>
#include <QMessageBox>

/**
 * confirmExportTarget() - 补全后缀导致目标改变时重新确认覆盖
 * @parent: 持有确认框的窗口
 * @selected: 文件对话框已经确认的路径
 * @target: 实际将写入的路径
 *
 * Context: 界面线程，确认时进入模态事件循环。
 * Return: 路径非空且无需额外确认或用户明确同意覆盖时为真。
 */
inline bool confirmExportTarget(QWidget *parent, const QString &selected, const QString &target)
{
    if (selected.isEmpty() || target.isEmpty())
        return false;
    if (selected == target || !QFileInfo::exists(target))
        return true;
    const auto title = uiLanguage() == "en" ? "Replace existing file?"
        : uiLanguage() == "zh_tw" ? "是否覆蓋已有檔案？" : "是否覆盖已有文件？";
    QMessageBox box(QMessageBox::Question, title, QString(title) + "\n" + target,
                    QMessageBox::Yes | QMessageBox::No, parent);
    box.setTextFormat(Qt::PlainText);
    box.setDefaultButton(QMessageBox::No);
    return box.exec() == QMessageBox::Yes;
}
