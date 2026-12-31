/*
 * connection_presets.h - 连接预设的快速选择、管理窗口和旧版配置兼容。
 *
 * 所有方法在 GUI 线程调用。主窗口持有配置并负责会话切换。
 */
#pragma once

#include <QDialog>
#include <QTimer>
#include <QVariantMap>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSettings;
class SideBar;

class ConnectionPresets final : public QDialog {
    Q_OBJECT
public:
    /**
     * ConnectionPresets() - 载入当前窗口的预设并绑定快速选择框
     * @side: 拥有本窗口的侧栏
     * @settings: 生命周期覆盖侧栏的配置副本
     * @combo: 由侧栏持有的快速选择框
     */
    ConnectionPresets(SideBar *side, QSettings &settings, QComboBox *combo);

    /**
     * normalizedFields() - 提取旧版连接预设中的参数，兼容文本型开关
     * @input: 表单快照或从旧版 JSON 导入的预设
     *
     * Return: 仅含连接字段的副本，缺失字段按旧版默认值补齐。
     */
    static QVariantMap normalizedFields(const QVariantMap &input);

    /**
     * markUsed() - 在侧栏成功应用后更新使用时间和排列顺序
     * @id: 窗口内唯一的预设标识
     */
    void markUsed(const QString &id);

    /**
     * saveCurrent() - 弹出命名框，确认后新增或覆盖同名预设
     */
    void saveCurrent();

    /**
     * openManager() - 显示非模态管理窗口并恢复所选条目
     */
    void openManager();

    /**
     * refresh() - 在语言或外观切换后更新文字及配色
     */
    void refresh();

    /**
     * reloadConfig() - 丢弃旧工程待写的预设编辑，改用新工程列表
     */
    void reloadConfig();

    /**
     * flush() - 将当前预设未到期的名称、备注和重连修改写回原配置
     *
     * Context: 界面线程，切换配置前调用。
     */
    void flush();

signals:
    /**
     * applyRequested() - 申请将指定参数恢复到当前会话，侧栏决定是否接纳
     * @preset: 带标识、名称和备注的完整预设副本
     */
    void applyRequested(QVariantMap preset);

private:
    void buildEditor();
    void reload(const QString &id = {});
    void edit(const QString &id);
    void rebuildCombo(const QString &id);
    void save(const QString &id = {});
    void apply(const QString &id);
    void updateFromForm();
    void duplicate();
    void erase();
    void importItems();
    void exportItems();
    bool full();
    int indexOf(const QString &id) const;
    void hideEvent(QHideEvent *event) override;

    SideBar *side_;
    QSettings &settings_;
    QComboBox *combo_;
    QList<QVariantMap> items_;
    QTimer timer_;
    QString selected_;
    bool loading_ = false;
    bool dirty_ = false;
    QLineEdit *search_, *name_;
    QPlainTextEdit *note_;
    QListWidget *list_;
    QLabel *summary_;
    QCheckBox *reconnect_;
    QList<QWidget *> editors_;
};
