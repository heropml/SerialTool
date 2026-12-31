/*
 * plot_tools.h - 数据波形图和临时 I/O 速率视图。
 * 会话和配置由主窗口持有，所有入口仅在界面线程使用。
 */
#pragma once

#include "ui/plot_stream.h"
#include <QColor>
#include <QDialog>
#include <QElapsedTimer>
#include <QTimer>
#include <QVariantMap>
#include <array>

class QComboBox;
class QCheckBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSettings;
class SessionStore;
class FrameTools;
class PlotCanvas;

class PlotTools final : public QDialog {
    Q_OBJECT
public:
    /**
     * PlotTools() - 订阅活动会话的接收事件，首次打开时构造控件
     * @parent: 持有本窗口的主窗
     * @settings: 本进程的配置副本
     * @sessions: 主窗持有的会话集合
     * @frames: 主窗持有的组帧器，独立窗口传空时订阅原始流
     */
    PlotTools(QWidget *parent, QSettings &settings, SessionStore &sessions, FrameTools *frames = nullptr);

    /**
     * showDialog() - 打开或激活现有波形窗口
     * @throughput: 为真时临时显示收发字节和包速率，退出时恢复普通波形
     * @initialRates: 当前会话最近一秒的接收字节、接收包、发送字节、发送包，缺省为零
     */
    void showDialog(bool throughput = false, const QList<quint64> &initialRates = {});

    /**
     * deviceSamples() - 按响应顺序绘制已选设备标签，保留同名的多个采样
     * @id: 产生本次响应的会话标识
     * @rows: 同一次解码得到的标签、数值和以秒为单位的时间戳
     */
    void deviceSamples(const QString &id, const QVariantList &rows);

    /**
     * samples() - 以一个共同横坐标追加一次解析或设备响应中的采样
     * @id: 事件所属的会话标识，忽略非活动会话
     * @values: 名称到数值的映射，忽略空名称和非有限数
     * @timestampMs: 原样本的 Unix 毫秒时间，负值时使用当前时间
     */
    void samples(const QString &id, const QVariantMap &values, qint64 timestampMs = -1);

    /**
     * refresh() - 应用当前语言和主题，保持已有数据与通道状态
     */
    void refresh();

    /**
     * reload() - 导入配置后清空旧通道并加载解析与显示选项
     */
    void reload();

    /**
     * stopAll() - 隐藏窗口、停止采样定时器并退出临时视图
     */
    void stopAll();

    /**
     * exportCsv() - 按每通道两列的旧版格式导出当前窗口，含 UTF-8 字节序标记
     * @path: 目标文件路径，失败时保留原文件并通过 notice 报告原因
     *
     * Return: 文件已完整提交时为真。
     */
    bool exportCsv(const QString &path);

signals:
    /**
     * jumpRequested() - 请求定位结构化记录中时间最近的一行
     * @timestampMs: 选中样本自 Unix 纪元起的毫秒数
     */
    void jumpRequested(qint64 timestampMs);

    /**
     * notice() - 报告解析配置和文件操作结果
     * @text: 已翻译的提示
     * @error: 失败时为真
     */
    void notice(QString text, bool error);

private:
    friend class PlotCanvas;
    /**
     * struct Channel - 一条独立的滚动曲线
     * @points: 按采样先后排列，最多保留窗口设定的点数
     * @toggle: 通道栏持有的选择框，标题即通道名
     * @color: 与当前主题及通道顺序对应的画笔颜色
     */
    struct Channel {
        PlotSeries points;
        QCheckBox *toggle;
        QColor color;
    };

    void build();
    void help();
    void save();
    void configure();
    void clear();
    void setThroughput(bool enabled);
    void refreshColor(int index);
    void resetRates();
    void tickRates();
    int channel(int position, const QString &name);
    void append(const QVector<double> &values, const QStringList &names, bool named, qint64 timestampMs = -1);
    void hideEvent(QHideEvent *event) override;

    QSettings &settings_;
    SessionStore &sessions_;
    PlotStream parser_;
    QTimer redraw_, rates_;
    QElapsedTimer time_, rateTime_, throughputTime_;
    std::array<quint64, 4> counters_{};
    QString session_;
    QVector<Channel> channels_;
    QHash<int, int> positions_;
    QHash<QString, int> tags_;
    QVector<PlotSeries> savedPoints_;
    QVector<bool> savedChecks_;
    int savedAxis_ = 0, savedView_ = 0;
    bool savedDual_ = false;
    qint64 sequence_ = 0;
    int capacity_ = 1000;
    bool loading_ = false, paused_ = false, throughput_ = false, dirty_ = false;

    PlotCanvas *canvas_ = nullptr;
    QHBoxLayout *legend_ = nullptr;
    QLabel *cursor_ = nullptr, *viewLabel_ = nullptr;
    QCheckBox *dual_ = nullptr;
    QComboBox *mode_ = nullptr, *separator_ = nullptr, *axis_ = nullptr;
    QComboBox *view_ = nullptr, *limit_ = nullptr;
    QLineEdit *regex_ = nullptr, *header_ = nullptr, *fields_ = nullptr;
    QPushButton *pause_ = nullptr, *help_ = nullptr;
};
