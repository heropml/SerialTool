/*
 * structured_tools.h - 结构化记录、检索和时间轴回放
 *
 * 对外方法仅在主窗 GUI 线程调用。会话切换不会接收后台样本。
 */
#pragma once

#include "record/structured.h"
#include <QDialog>
#include <QElapsedTimer>
#include <QPointer>
#include <QTimer>

class SessionStore;
class FrameTools;
class QSettings;
class QComboBox;
class QLineEdit;
class QTableView;
class QPushButton;
class QLabel;
class SampleTable;

class StructuredTools final : public QDialog {
    Q_OBJECT
public:
    /**
     * StructuredTools() - 创建当前主窗独占的记录和回放窗口
     * @parent: 接管窗口的主窗
     * @settings: 主窗持有的配置
     * @sessions: 主窗持有的会话集合
     * @frames: 同窗帧解析器，独立使用且不显示流诊断时可为空
     */
    StructuredTools(QWidget *parent, QSettings &settings, SessionStore &sessions, FrameTools *frames = nullptr);

    /**
     * showDialog() - 显示最新的筛选结果并激活窗口
     */
    void showDialog();

    /**
     * refresh() - 重译界面与表头，更新主题
     */
    void refresh();

    /**
     * reload() - 导入工程时清理记录、回放和旧规则
     */
    void reload();

    /**
     * stopAll() - 停止记录及回放并使在途导入结果失效
     */
    void stopAll();

    /**
     * recording() - 查询结构化记录开关
     *
     * Return: 正在收集当前会话的样本时为真。
     */
    bool recording() const;

    /**
     * samples() - 录入已解码的设备寄存器数据
     * @id: 产生数据的稳定会话标识
     * @rows: 按寄存器排列的样本列表
     */
    void samples(const QString &id, const QVariantList &rows);

    /**
     * frame() - 按当前解析规则处理完整协议帧
     * @id: 产生数据的稳定会话标识
     * @bytes: 已完成组帧的原始字节
     */
    void frame(const QString &id, const QByteArray &bytes);

    /**
     * jumpTo() - 在最近 5000 条匹配记录中定位时间最近的一行
     * @wallMs: Unix 墙钟时间，毫秒
     */
    void jumpTo(qint64 wallMs);

signals:
    /**
     * stateChanged() - 通知工作区同步记录状态
     */
    void stateChanged();

    /**
     * replayed() - 发布可用于波形的数值记录
     * @id: 回放启动时的会话标识
     * @values: 单个标签与数值
     * @timestampMs: 回放源记录的 Unix 毫秒时间，无有效时间时为 -1
     */
    void replayed(QString id, QVariantMap values, qint64 timestampMs);

    /**
     * replayRow() - 发布携带单位和阈值等级的回放样本
     * @id: 回放启动时的会话标识
     * @row: 含 tag、value、unit 和 level 的样本
     */
    void replayRow(QString id, QVariantMap row);

    /**
     * message() - 向主窗口报告回放状态或操作结果
     * @text: 可直接显示的本地化文字
     * @error: 导入或导出失败时为真
     */
    void message(QString text, bool error = false);

private:
    void hideEvent(QHideEvent *event) override;
    void syncState();
    void setRecording(bool enabled);
    void append(const QList<Structured::Row> &batch);
    void rebuild();
    void updateRows();
    void stopReplay();
    void toggleReplay();
    void pauseReplay();
    void tick();
    void openCsv();
    void exportRows();
    void trackSession();

    QSettings &settings_;
    SessionStore &sessions_;
    QTableView *table_;
    SampleTable *model_;
    QComboBox *speed_, *source_;
    QLineEdit *search_;
    QPushButton *record_, *open_, *save_, *clear_, *pause_, *play_, *help_;
    QLabel *status_;
    QTimer timer_, searchTimer_, flush_;
    QElapsedTimer clock_;
    QList<Structured::Row> rows_;
    QList<int> filtered_;
    QString filterSource_, query_, currentId_, spec_;
    QList<Frames::Rule> rules_;
    QPointer<FrameTools> frames_;
    quint64 generation_ = 0, pending_ = 0;
    double elapsed_ = 0., speedFactor_ = 1.;
    int cursor_ = 0, processed_ = 0;
    bool recording_ = false, paused_ = false, truncated_ = false;
};
