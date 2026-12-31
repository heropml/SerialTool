/*
 * sidebar.h - 终端的连接、接收和发送设置面板。
 *
 * 作为水平 QSplitter 的第一项使用。界面持有所有子控件，调用者仅在
 * GUI 线程访问它们。切换会话时先恢复控件值，最后设置连接状态。
 */
#pragma once

#include <QAbstractButton>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QVariantMap>
#include <QWidget>

class ConnectionPresets;
class QFrame;
class QLabel;
class QPropertyAnimation;
class QScrollArea;
class QSettings;
class QTimer;
class QVBoxLayout;

class SideBar final : public QWidget
{
    Q_OBJECT

public:
    /**
     * SideBar() - 创建默认固定的三张设置卡片
     * @parent: Qt 父控件，允许稍后加入分隔条
     */
    explicit SideBar(QWidget *parent = nullptr);

    /**
     * createToggle() - 创建与侧栏相同的主题开关
     * @name: 控件对象名
     * @checked: 初始选中状态
     *
     * Return: 无父控件的开关，由调用方加入布局并接管。
     */
    static QAbstractButton *createToggle(const QString &name, bool checked);

    /**
     * refresh() - 根据当前语言、皮肤和字体更新字段、图标和列宽
     */
    void refresh();

    /**
     * setConnected() - 同步当前会话的控件可用性和打开按钮
     * @connected: 当前连接是否已打开
     */
    void setConnected(bool connected);

    /**
     * fields() - 获取当前表单的连接快照
     *
     * Return: 与 v2.0.0 conn_fields 同名的值副本，不含 UDP 动态对端。
     */
    QVariantMap fields() const;

    /**
     * setFields() - 静默恢复会话或预设，不触发发送、开关连接或在线改参
     * @fields: v2.0.0 连接快照，缺少的参数使用表单默认值
     */
    void setFields(const QVariantMap &fields);

    /**
     * setLinkState() - 同步当前会话的连接状态、可编辑项及操作按钮
     * @state: closed、opening、open 或 retrying
     */
    void setLinkState(const QString &state);

    /**
     * setPeers() - 刷新 TCP 发送目标或显示 UDP 最近对端
     * @peers: IP:端口格式的对端列表，UDP 只使用第一项
     * @target: 目标客户端标识，空串代表全部
     * @hadClient: 本轮监听曾有连接，最后一个客户端退出后保留全部选项
     */
    void setPeers(const QStringList &peers, const QString &target, bool hadClient = false);

    /**
     * setLines() - 刷新串口输入状态灯
     * @lines: cts、dsr、dcd、ri 布尔值，未知时显示灰色
     */
    void setLines(const QVariantMap &lines);

    /**
     * initPresets() - 绑定本窗口配置并加载连接预设
     * @settings: 调用方持有，生命周期须覆盖此侧栏
     *
     * Context: 每个窗口在首次恢复会话前调用一次。
     */
    void initPresets(QSettings &settings);

    /**
     * setPinned() - 在固定侧栏与悬停滑出之间切换
     * @pinned: 为真时固定在分隔条中
     *
     * Context: 加入主窗口的水平分隔条后调用。
     */
    void setPinned(bool pinned);

    /**
     * isPinned() - 查询侧栏是否固定
     *
     * Return: 固定时为真，自动隐藏时为假。
     */
    bool isPinned() const;

    /**
     * splitState() - 保存分隔条的固定布局
     *
     * Return: 可直接用于 QSplitter::restoreState() 的字节串。未固定时
     * 返回收起前的布局，尚未加入分隔条时返回空串。
     */
    QByteArray splitState() const;

    QComboBox *cb_proto;
    QComboBox *cb_view_mode;
    QComboBox *cb_encoding;
    QComboBox *cb_append_nl;
    QComboBox *cb_ts_format;
    QComboBox *cb_checksum;
    QPushButton *btn_open;
    QPushButton *btn_save;
    QPushButton *btn_clear;
    QAbstractButton *sw_vconn_loop;
    QAbstractButton *sw_tx_hex;
    QAbstractButton *sw_append_nl;
    QAbstractButton *sw_show_timestamp;
    QAbstractButton *sw_freeze_view;
    QAbstractButton *sw_wrap;
    QAbstractButton *sec_recv_more;
    QAbstractButton *sec_send_term;
    QLineEdit *ed_max_lines;

signals:
    /**
     * fieldsEdited() - 用户提交连接参数或应用预设后通知窗口读取表单
     */
    void fieldsEdited();

    /**
     * targetChanged() - 用户选择了 TCP 发送目标
     * @peer: 对端 IP:端口，空串为全部客户端
     */
    void targetChanged(const QString &peer);

    /**
     * serialControl() - 请求当前串口执行控制线动作
     * @action: dtr、rts、reset 或 break
     * @on: DTR/RTS 输出电平，脉冲操作始终传 true
     */
    void serialControl(const QString &action, bool on);

    /**
     * portsScanned() - 向会话管理器提交本轮完整的枚举结果
     * @devices: 实际端口名，不含缺失设备的占位项
     */
    void portsScanned(const QStringList &devices);

    /**
     * notice() - 请求窗口显示连接预设的操作结果
     * @text: 按当前语言翻译的提示
     */
    void notice(const QString &text);

    /**
     * pinChanged() - 通知固定状态已经改变
     * @pinned: 最新的侧栏固定状态
     */
    void pinChanged(bool pinned);

    /**
     * hardwareRequested() - 请求主窗打开硬件选择器或更新探针
     * @key: ble_scan、rtt_device 或 rtt_probe
     */
    void hardwareRequested(const QString &key);

private:
    void buildConnection(QVBoxLayout *card);
    void buildControlLines(QVBoxLayout *card);
    void buildData(QVBoxLayout *card);
    void buildSend(QVBoxLayout *card);
    void updateFields();
    void updatePin();
    void refreshPorts();
    void populatePorts(const QString &selected);
    void applyPreset(const QVariantMap &preset);
    void showPanel();
    void hidePanel(bool immediate);
    void pollPanel();
    void resizeEvent(QResizeEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    bool eventFilter(QObject *object, QEvent *event) override;

    QScrollArea *scroll_;
    QWidget *strip_;
    QFrame *flyout_;
    QPushButton *pin_;
    QPropertyAnimation *slide_;
    QTimer *openTimer_;
    QTimer *pollTimer_;
    QByteArray dockState_;
    int misses_ = 0;
    int dockWidth_ = 305;
    int minWidth_ = 305;
    int handleWidth_ = 8;
    bool pinned_ = true;
    bool closing_ = false;
    QString linkState_ = "closed";

    QComboBox *ports_;
    QComboBox *target_;
    QWidget *targetRow_;
    QWidget *lineBox_;
    QAbstractButton *dtr_, *rts_, *resetProbe_;
    QHash<QString, QLabel *> dots_;
    QVariantMap lines_;
    QVariantMap values_;
    QMap<QString, QComboBox *> choices_;
    QMap<QString, QLineEdit *> edits_;
    QStringList peers_;
    bool showingPeer_ = false;
    bool scanning_ = false;
    bool explicitEmpty_ = false;
    int missingCount_ = 0;
    QString restorePort_;
    QList<QPair<QString, QString>> devices_;
    QComboBox *presets_;
    QPushButton *savePreset_, *managePresets_;
    ConnectionPresets *manager_ = nullptr;
    QSettings *settings_ = nullptr;
    QWidget *presetRow_;
    QPushButton *refreshButton_;
    QAbstractButton *udpRemote_;
    QLineEdit *remoteIp_;
    QLineEdit *remotePort_;
    QList<QWidget *> connectionRows_;
};
