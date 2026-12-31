/*
 * dashboard_tools.h - 非模态仪表盘、操作面板显示配置及通用记录帮助
 *
 * 仅 GUI 线程使用，按当前活动会话隔离接收和回放。
 */
#pragma once

#include "record/dashboard.h"
#include "ui/plot_stream.h"
#include <QDialog>
#include <QTimer>

class SessionStore;
class FrameTools;
class QSettings;
class QLineEdit;
class QComboBox;
class QLabel;
class QPushButton;
class QScrollArea;
class DashboardTile;

/**
 * recordHelp() - 打开本地化的可选取富文本帮助
 * @owner: 拥有模态窗口的工具
 * @topic: 原版翻译前缀 dash 或 structured
 */
void recordHelp(QWidget *owner, const QString &topic);

class DashboardTools final : public QDialog {
    Q_OBJECT
public:
    /**
     * DashboardTools() - 创建仪表工具并订阅会话接收
     * @parent: 接管工具窗口的主窗
     * @settings: 主窗持有的配置
     * @sessions: 主窗持有的会话集合
     * @frames: 主窗持有的组帧器，独立窗口传空时订阅原始流
     */
    DashboardTools(QWidget *parent, QSettings &settings, SessionStore &sessions, FrameTools *frames = nullptr);

    /**
     * showDialog() - 显示或激活仪表盘
     */
    void showDialog();

    /**
     * refresh() - 重译控件并应用当前主题，保留测量值
     */
    void refresh();

    /**
     * reload() - 丢弃旧数据，读取工程及面板配置
     */
    void reload();

    /**
     * stopAll() - 隐藏窗口并停止显示刷新和未完成的解析
     */
    void stopAll();

    /**
     * samples() - 更新当前会话的数值
     * @id: 稳定会话标识
     * @values: 已过滤的标签到实数的映射
     */
    void samples(const QString &id, const QVariantMap &values);

    /**
     * named() - 将设备中心勾选的标签显示到仪表
     * @id: 稳定会话标识
     * @rows: 解码后的寄存器样本列表
     */
    void named(const QString &id, const QVariantList &rows);

    /**
     * replay() - 回放带单位和告警等级的单条记录
     * @id: 回放所在的会话标识
     * @row: 含 tag、value、unit 和 level 的样本
     */
    void replay(const QString &id, const QVariantMap &row);

private:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void configure();
    void persist();
    void clearTiles();
    void arrange();
    void updateTiles();
    void acceptValue(const QString &name, double value, const QVariantMap &meta = {});
    void feedRows(const QString &id, const QVariantList &rows, bool replaying);
    void received(int index, bool tx, const QByteArray &bytes);

    QSettings &settings_;
    SessionStore &sessions_;
    QComboBox *mode_, *separator_, *kind_;
    QLineEdit *regex_, *header_, *fields_, *limits_;
    QLabel *modeLabel_, *limitLabel_, *kindLabel_, *hint_, *error_;
    QPushButton *pause_, *clear_, *help_;
    QWidget *host_;
    QScrollArea *scroll_;
    QTimer timer_, blink_, dismiss_;
    PlotStream parser_;
    QHash<QString, Dashboard::Range> thresholds_;
    QHash<QString, DashboardTile *> tiles_;
    QStringList order_;
    bool paused_ = false, loading_ = false, phase_ = false;
};
