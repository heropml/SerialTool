/*
 * close_dialog.h - 托盘关闭选择，允许在没有系统托盘时单独验证弹窗。
 *
 * 仅在 GUI 线程创建和调用，每次询问使用一个新实例。
 */
#pragma once

#include <QDialog>

class QCheckBox;
class QSettings;

class CloseDialog final : public QDialog {
public:
    /**
     * CloseDialog() - 采用当前语言和配色创建未勾选的关闭弹窗
     */
    CloseDialog();

    /**
     * selectedAction() - 读取本次操作，仅在用户确认且勾选时保存
     * @settings: 当前窗口持有的配置，在调用期间借用
     *
     * Return: 最小化返回 tray，退出返回 quit，取消返回空字符串。
     */
    QString selectedAction(QSettings &settings) const;

private:
    void mousePressEvent(QMouseEvent *event) override;
    QCheckBox *remember_;
};
