/*
 * project_wizard.h - 五步收集设备、连接、协议和视图，不直接写入当前工程。
 */
#pragma once
#include <QWizard>

class QLineEdit;
class QComboBox;
class QCheckBox;

class ProjectWizard final : public QWizard {
public:
    /**
     * ProjectWizard() - 构建按平台可用连接裁剪的向导
     * @connections: 主窗口当前提供的连接类型
     * @parent: 向导所属窗口
     */
    ProjectWizard(const QStringList &connections, QWidget *parent);

    /**
     * metadata() - 收集用户确认的工程名、模板和视图
     *
     * Return: 与原版 result_data 相同的字典。
     */
    QVariantMap metadata() const;

private:
    QLineEdit *name_;
    QComboBox *device_, *connection_, *protocol_;
    QCheckBox *hex_, *timestamp_, *plot_, *dashboard_;
};
