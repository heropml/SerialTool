/*
 * appearance.h - CommTool 每个窗口独立的配色、背景及标题栏图标。
 * 在 QApplication 创建后由 GUI 线程调用。
 */

#pragma once

#include <QHash>
#include <QIcon>
#include <QJsonObject>
#include <QPointer>
#include <QWidget>

class Appearance {
public:
    /**
     * Appearance() - 从程序资源加载配色表，初始选用经典默认色。
     */
    Appearance();

    /**
     * styleCombos() - 将弹出菜单和箭头样式应用到新建页面
     * @page: 含下拉框的有效页面
     */
    void styleCombos(QWidget *page) const;

    /**
     * createBackdrop() - 创建主窗口的中央背景控件。
     * @parent: 接管控件所有权的窗口。
     *
     * 一个外观实例服务一个窗口，后续 apply() 更新最近创建的背景。
     *
     * Return: 新建的背景控件，生命周期由 Qt 父子关系管理。
     */
    QWidget *createBackdrop(QWidget *parent);

    /**
     * apply() - 按当前偏好设置窗口样式、背景及下拉菜单。
     * @window: 已建好控件树的主窗口。
     * @themeId: 用户选中的配色或玻璃皮肤 ID，无效时回退到 default。
     * @mode: 经典的 original 或 system，玻璃的 system、light 或 dark。
     *
     * Context: GUI 线程。跟随系统时应在桌面外观变化后重新调用。
     */
    void apply(QWidget *window, const QString &themeId, const QString &mode);

    /**
     * color() - 查询当前实际生效的颜色或模式。
     * @key: 原版主题或控件配色键，如 bg、fg、ts、tx、accent、mode。
     *
     * Return: 对应的字符串，未知键返回空串。
     */
    QString color(const QString &key) const;

    /**
     * glass() - 检查是否启用了玻璃皮肤。
     *
     * Return: 当前有效主题包含玻璃背景时返回 true。
     */
    bool glass() const;

    /**
     * skinIcon() - 绘制一级皮肤菜单的圆形预览。
     * @id: classic、moonlight、aurora、pine 或 sunset。
     *
     * Return: 16 逻辑像素图标，未知 ID 使用经典预览。
     */
    QIcon skinIcon(const QString &id) const;

    /**
     * paletteIcon() - 绘制经典配色的窗口缩略图。
     * @id: 经典配色 ID。
     * @mode: original 或 system。
     *
     * Return: 对应实际生效配色的缓存图标。
     */
    QIcon paletteIcon(const QString &id, const QString &mode) const;

    /**
     * actionIcon() - 绘制玻璃主题的操作图标。
     * @name: send、power 或 refresh。
     *
     * Return: 16 逻辑像素图标。经典模式或未知名称返回空图标。
     */
    QIcon actionIcon(const QString &name) const;

private:
    QJsonObject palette_;
    QString effectiveId_ = "default";
    int accentHue_ = -1;
    QPointer<QWidget> backdrop_;
    mutable QHash<QString, QIcon> previews_;
};
