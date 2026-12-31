/*
 * session_store.h - CommTool 会话、收发记录与连接接口
 *
 * 所有操作都在 SessionStore 所属的事件循环中执行。调用方持有配置文件，
 * 负责窗口锁、界面草稿同步和最终落盘。会话标识跨重启保留，连接代次不保留。
 */
#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVariantMap>
#include <functional>

class QSettings;
class Link;

/**
 * struct SessionFrame - 一次成功的发送或接收
 * @tx: 发送为 true，接收为 false
 * @data: 自持有的原始字节，包含已追加的换行与校验
 * @time: 收发的本地墙钟时间，串口接收按读取时刻扣除跨线程排队延迟
 * @peer: 网络对端标识，非网络连接为空
 * @boundary: 与上次接收间隔达到分包阈值
 * @recordMacro: 发送时允许作为宏步骤录制
 * @marker: 仅显示队列可有的告警装饰行，线路账本恒为空
 */
struct SessionFrame {
    bool tx;
    QByteArray data;
    QDateTime time;
    QString peer;
    bool boundary = false;
    bool recordMacro = true;
    QString marker;
};

/**
 * struct SessionData - 单个标签的状态
 * @id: 稳定的非空标识，由会话管理器分配和校验
 * @customTitle: 用户名称，空串代表自动命名
 * @titleIndex: 自动名称序号，从 1 开始，自定义名称时为 0
 * @protocol: 连接表单类型，仅在断开时由界面修改
 * @draft: 尚未发送的多行文本
 * @fields: 当前标签的连接表单，其余字段沿用 conn_fields 中的键
 * @display: 当前标签的显示与发送选项，沿用 display_opts 中的键
 * @otherPreferences: 会话选项及持久化的任务意愿
 * @loopback: 发送时是否把原始字节排入异步回环
 * @open: 由会话管理器维护的实际连接状态
 * @generation: 本次打开的唯一代次，关闭或重启后失效
 * @rxBytes: 接收字节总数
 * @txBytes: 发送字节总数
 * @rxPackets: 接收块总数
 * @txPackets: 发送包总数
 * @frames: 最近收发的原始块，从旧到新，超过 1000 块或 8 MiB 移除头部，始终保留最近一块
 * @historyBytes: 当前保留的原始字节数
 * @link: 会话管理器拥有的端点，虚拟连接或等待重连时为空
 * @endpoint: 实际打开的串口名或网络端点
 * @peers: TCP 客户端列表或 UDP 动态回复地址
 * @peerEpochs: TCP 服务端在线端点对应的非零连接编号，端口复用时重新分配
 * @hadClient: 本轮 TCP 监听是否已有客户端接入过
 * @target: 当前 TCP 发送目标，空串代表全部
 * @lines: 最近一次串口控制线状态，或仅在当前连接有效的 RTT 探针与控制块状态
 * @retryProbe: RTT 自动重连锁定的实际探针，手动关闭时清空，不写回配置
 * @attempts: 自上次成功连接以来的重试次数
 * @retryMs: 等待重连的毫秒数，非等待时为零
 * @missing: 串口连续缺失的扫描次数
 * @lastReadNs: 上次参与分包的单调时刻，纳秒，负数表示暂无有效时刻
 * @lastGapMs: 上次用于分包的间隔毫秒数，零表示未启用
 * @closePending: 等待关闭标签决定时阻止自动重试和周期发送
 * @retryDeferred: 确认期间有重试到期，取消时重新调度
 * @rxErrors: 链路打开失败、接收错误或异常断开次数
 * @txErrors: 驱动拒绝或异步发送失败次数
 * @seqTimeouts: 序列等待超时次数
 * @mbTimeouts: Modbus 请求超时次数
 * @connTimeouts: 连接超时次数
 * @protocolFrames: 启用串口流式分帧后得到的完整帧数
 * @gapGroups: 时间分包组数，与原始接收块计数分开
 */
struct SessionData {
    QString id;
    QString customTitle;
    int titleIndex = 1;
    QString protocol = QStringLiteral("Serial");
    QString draft;
    QVariantMap fields;
    QVariantMap display;
    QJsonObject otherPreferences;
    bool loopback = false;
    bool open = false;
    quint64 generation = 0;
    quint64 rxBytes = 0;
    quint64 txBytes = 0;
    quint64 rxPackets = 0;
    quint64 txPackets = 0;
    QList<SessionFrame> frames;
    qsizetype historyBytes = 0;
    Link *link = nullptr;
    QString endpoint;
    QStringList peers;
    QHash<QString, quint64> peerEpochs;
    bool hadClient = false;
    QString target;
    QVariantMap lines;
    QString retryProbe;
    int attempts = 0;
    int retryMs = 0;
    int missing = 0;
    qint64 lastReadNs = -1;
    int lastGapMs = 0;
    bool closePending = false, retryDeferred = false;
    quint64 rxErrors = 0, txErrors = 0, seqTimeouts = 0, mbTimeouts = 0, connTimeouts = 0;
    quint64 protocolFrames = 0;
    quint64 gapGroups = 0;

    /**
     * state() - 返回用于控制表单和按钮的连接状态
     *
     * Return: closed、opening、open 或 retrying。
     */
    QString state() const
    {
        return open ? "open" : retryMs ? "retrying" : generation ? "opening" : "closed";
    }
};

class SessionStore final : public QObject {
    Q_OBJECT
public:
    static constexpr int MaxSessions = 8;
    static constexpr qsizetype MaxInject = 1 << 20;

    using LinkFactory = std::function<Link *(QObject *parent, const QString &protocol)>;

    /**
     * SessionStore() - 初始化一个关闭的默认标签
     * @parent: 管理本对象生命周期的父对象，可为空
     * @factory: 测试用端点工厂，默认按协议构造生产端点
     */
    explicit SessionStore(QObject *parent = nullptr, LinkFactory factory = {});

    /**
     * ~SessionStore() - 取消重试并关闭全部连接
     */
    ~SessionStore() override;

    /**
     * openLink() - 依当前标签保存的参数打开连接，失败时发出 linkError
     */
    void openLink();

    /**
     * closeLink() - 手动关闭当前会话或取消等待中的重试
     */
    void closeLink();

    /**
     * reconfigure() - 仅将可热改项目提交给当前串口
     * @fields: 当前表单内容，设备名和协议不可热改
     */
    void reconfigure(const QVariantMap &fields);

    /**
     * serialControl() - 操作当前已打开串口的控制线
     * @action: dtr、rts、reset、break 或 lines
     * @on: dtr 或 rts 的目标状态，其他操作忽略
     */
    void serialControl(const QString &action, bool on);

    /**
     * scanPorts() - 按每轮枚举结果检测拔出及重插，覆盖后台会话
     * @devices: 本轮可用串口名
     */
    void scanPorts(const QStringList &devices);

    /**
     * sendBytes() - 发送原始字节并只在接受时记账
     * @data: 已编码的完整数据，调用期间有效
     * @target: TCP 指定地址，空串使用当前选择
     *
     * Return: 成功为空串，失败为提示键。
     */
    QString sendBytes(const QByteArray &data, const QString &target = {});

    /**
     * sendBytesAt() - 向指定会话发送并记录，保持当前标签不变
     * @index: 发送时重新定位的会话下标
     * @data: 非空字节数组，发送期间由调用方持有
     * @target: TCP 或 UDP 回送端点，留空时使用该会话选择
     * @recordMacro: 允许宏记录该次传输，自动应答为假，手动终端按键为真
     *
     * Return: 成功为空串，否则为提示键。
     */
    QString sendBytesAt(int index, const QByteArray &data, const QString &target = {},
                        bool recordMacro = true);

    /**
     * sendTextAt() - 依据任务自己的选项编码并提交指定会话
     * @index: 当前会话列表的下标，允许后台会话
     * @text: 待编码文本或十六进制输入
     * @options: 格式、编码、换行和校验选项快照
     *
     * Return: 成功为空串，否则为提示键。
     */
    QString sendTextAt(int index, const QString &text, const QVariantMap &options);

    /**
     * encodeText() - 把完整发送文本转换成所选编码
     * @text: 非空原文
     * @codec: 界面编码标识
     *
     * Return: 自持有的发送字节，自动模式为 UTF-8，不支持的编码返回空数组。
     */
    static QByteArray encodeText(const QString &text, QString codec);

    /**
     * appendChecksum() - 按旧版的选项索引和字节序追加发送校验
     * @data: 已按需添加换行的字节数组，由调用方持有
     * @index: 0 为无校验，1 至 9 为发送区既有算法
     *
     * Return: 索引有效为 true，未知算法不发送数据。
     */
    static bool appendChecksum(QByteArray &data, int index);

    /**
     * preferences() - 读写指定会话的附加持久化字段
     * @index: 调用者已核实的会话下标，范围为 0 到 count() - 1
     *
     * Return: 会话持有的 JSON 对象引用，增删或恢复后必须重新获取。
     */
    QJsonObject &preferences(int index);

    /**
     * count() - 查询当前窗口的会话数
     *
     * Return: 范围为 1 至 8 的标签数。
     */
    int count() const;

    /**
     * currentIndex() - 查询当前标签下标
     *
     * Return: 范围为 0 至 count() - 1 的下标。
     */
    int currentIndex() const;

    /**
     * current() - 获取当前会话，用于同步表单、草稿与显示选项
     *
     * Return: 本对象所有的会话引用，增删、切换和恢复后需重新获取。
     */
    SessionData &current();

    /**
     * at() - 查看指定会话
     * @index: 已校验的标签下标，范围为 0 至 count() - 1
     *
     * Return: 本对象所有的只读引用，增删或恢复后失效。
     */
    const SessionData &at(int index) const;

    /**
     * setClosePending() - 暂挂标签重试，取消关闭时恢复到期任务
     * @index: 当前有效的会话下标
     * @pending: 正在等待关闭确认时为真
     */
    void setClosePending(int index, bool pending);

    enum class Event { SequenceTimeout, ModbusTimeout, ProtocolFrame };

    /**
     * noteEvent() - 将业务统计累加至原会话
     * @index: 会话下标，失效时忽略
     * @event: 序列超时、主站超时或串口协议帧
     * @count: 本次事件数量
     */
    void noteEvent(int index, Event event, quint64 count = 1);

    /**
     * add() - 添加并激活一个独立的空白会话
     *
     * Return: 新会话下标，已达到上限时为 -1。
     */
    int add();

    /**
     * select() - 切换当前标签，保留原连接和待处理的回环事件
     * @index: 目标标签的零基下标
     *
     * Return: 找到标签时为 true。
     */
    bool select(int index);

    /**
     * remove() - 在界面确认关闭后丢弃指定标签及其连接
     * @index: 要关闭的标签的零基下标
     *
     * Return: 成功为 true，标签不存在或仅剩一个标签时为 false。
     */
    bool remove(int index);

    /**
     * rename() - 设置标签自定义名称
     * @index: 要改名的标签的零基下标
     * @name: 去掉首尾空白后最多保留 40 个字符，空串恢复自动名
     *
     * Return: 找到标签时为 true。
     */
    bool rename(int index, const QString &name);

    /**
     * openVirtual() - 在当前会话打开离线连接
     * @loopback: 为 true 时向事件循环投递发送内容
     *
     * Return: 新开或已经打开虚拟连接时为 true。
     */
    bool openVirtual(bool loopback);

    /**
     * closeVirtual() - 关闭当前连接并作废尚未分派的接收
     *
     * Return: 本次关闭了连接时为 true。
     */
    bool closeVirtual();

    /**
     * simulateDrop() - 模拟连接意外断开
     * @reason: 传递给错误信号的原因，空串使用默认提示
     *
     * Return: 原连接处于打开状态时为 true。
     */
    bool simulateDrop(const QString &reason = {});

    /**
     * inject() - 异步注入设备发来的数据
     * @data: 注入的字节，函数返回后不依赖调用方的缓冲区
     *
     * Return: 排入队列的字节数，最多 1 MiB，已断开或无数据时为 0。
     */
    qsizetype inject(const QByteArray &data);

    /**
     * injectAt() - 向指定虚拟会话异步注入接收副本
     * @index: 投递时的零基会话序号
     * @data: 当次调用借用的原始字节
     *
     * Return: 已入队的字节数，上限 1 MiB，无效序号或非在线虚拟连接返回零。
     */
    qsizetype injectAt(int index, const QByteArray &data);

    /**
     * sendText() - 依照当前标签的 HEX、编码、换行与校验选项发送
     * @text: 编辑框原文，由调用方持有
     *
     * Return: 成功返回空串，空输入返回 "empty"，其余失败返回翻译键。
     */
    QString sendText(const QString &text);

    /**
     * errorDetail() - 获取最近一次发送失败的补充信息
     *
     * Return: 非法 HEX 字符列表，无详情时为空。
     */
    QString errorDetail() const;

    /**
     * decodeText() - 解码一个完整文本块
     * @data: 原始字节，调用期间有效
     * @encoding: 界面编码标识，auto 优先使用 UTF-8
     * @doubleByteTail: 仅供 GBK、GB2312、Big5 或 GB18030 分块解码，指向独立的
     *                 输出缓冲以接收末尾最多三个不完整字节，传空指针时直接替换残片
     *
     * Return: 解码后的文本，无法表示的字节使用替代字符。
     */
    static QString decodeText(const QByteArray &data, const QString &encoding,
                              QByteArray *doubleByteTail = nullptr);

    /**
     * clear() - 清除当前会话收发缓存并将计数清零
     */
    void clear();

    /**
     * resetCounters() - 仅清零当前会话计数，保留收发缓存
     */
    void resetCounters();

    /**
     * settingsSnapshot() - 复制全部标签设置和当前标签标识，供独立写入
     *
     * Context: 会话线程调用。
     * Return: 不含连接对象或收发正文的配置快照。
     */
    QVariantMap settingsSnapshot() const;

    /**
     * deferredSettings() - 捕获持久化字段，延后执行 JSON 编码
     *
     * Context: 会话线程调用。返回的任务可在任意线程独立执行。
     * Return: 自持有配置副本的编码任务，不引用会话、连接及收发历史。
     */
    std::function<QVariantMap()> deferredSettings() const;

    /**
     * save() - 写入标签设置和当前标签标识，不持久化连接和收发正文
     * @settings: 调用方持有的窗口配置副本，调用方负责同步
     */
    void save(QSettings &settings) const;

    /**
     * restore() - 恢复标签列表，重建标识并保持所有连接关闭
     * @settings: 调用方持有的窗口配置副本
     *
     * Return: 已替换列表为 true，无有效配置时保留现有会话并返回 false。
     */
    bool restore(QSettings &settings);

    /**
     * setTaskPolicy() - 绑定既有发送器和主站任务查询与提示翻译
     * @query: 在本线程按会话标识返回任务名，空串表示空闲
     * @message: 按任务名返回本地化的忙提示
     */
    void setTaskPolicy(std::function<QString(const QString &)> query,
                       std::function<QString(const QString &)> message);

    /**
     * task() - 查询会话上的自动化任务或原有端口占用
     * @id: 稳定会话标识
     *
     * Return: 空串表示空闲，其余为任务名。
     */
    QString task(const QString &id) const;

    /**
     * claimTask() - 串行申请会话所有权，允许发送任务临时接管轮询
     * @id: 稳定会话标识
     * @name: script、sequence、macro、recording、replay 或 transfer
     *
     * Return: 空串表示已接管，失败返回提示。接管后须遵守 quietMs()。
     */
    QString claimTask(const QString &id, const QString &name);

    /**
     * releaseTask() - 完成或取消时释放本任务的所有权
     * @id: 稳定会话标识
     * @name: 对应的任务名
     */
    void releaseTask(const QString &id, const QString &name);

    /**
     * setReplayDrive() - 指定当前回放是否向连接实发
     * @id: 已获得回放所有权的会话标识
     * @enabled: 实发为真，向虚拟设备注入接收数据为假
     */
    void setReplayDrive(const QString &id, bool enabled);

    /**
     * isDriving() - 判断回放是否需要压制自动应答
     * @id: 稳定会话标识
     *
     * Return: 当前正向连接发送录制的 TX 时为真。
     */
    bool isDriving(const QString &id) const;

    /**
     * deferTask() - 将在途请求的响应超时窗留给原主站
     * @id: 稳定会话标识
     * @ms: 从现在起的正毫秒数
     */
    void deferTask(const QString &id, int ms);

    /**
     * quietMs() - 查询不可收发的剩余时间
     * @id: 稳定会话标识
     *
     * Return: 毫秒数，零表示可开始收发。
     */
    int quietMs(const QString &id) const;

signals:
    /**
     * transferRx() - 将独占接收交给文件传输，绕过终端和自动处理
     * @index: 当前接收会话序号
     * @data: 接收块副本
     * @peer: 对端标识，无对端时为空
     */
    void transferRx(int index, QByteArray data, QString peer);

    /**
     * taskChanged() - 自动化任务接管或释放，接收方同步暂停或恢复旧任务
     * @id: 受影响的稳定会话标识
     */
    void taskChanged(QString id);

    /**
     * traffic() - 通知界面一次已入账的收发
     * @index: 信号发出时的标签下标，须同步消费
     * @tx: 发送为 true
     * @data: 自持有的传输字节
     * @recipients: 录制期间本次 TCP 广播接受整帧的目标，其他情况为空
     */
    void traffic(int index, bool tx, QByteArray data, const QStringList &recipients = {});

    /**
     * changed() - 通知界面标签、连接或清空状态改变
     */
    void changed();

    /**
     * linkError() - 报告连接错误或非致命告警
     * @index: 信号发出时的标签下标
     * @reason: 错误说明
     * @wasOpen: 发生致命错误之前已经建立连接，告警为假
     */
    void linkError(int index, QString reason, bool wasOpen = false);

    /**
     * serialConfigured() - 热更新参数已由驱动确认
     * @index: 仍处于打开状态的串口会话下标
     */
    void serialConfigured(int index);

    /**
     * linkUpdated() - 通知界面更新指定会话的连接信息
     * @index: 事件对应的当前下标
     * @restoreFields: 需要回填驱动确认的参数时为真
     */
    void linkUpdated(int index, bool restoreFields);

private:
    void startLink(int index);
    void release(SessionData &s);
    void failLink(quint64 generation, const QString &reason);
    void retry(quint64 generation);
    int conflict(int index) const;
    void queueRx(const SessionData &session, const QByteArray &data);
    void record(int index, bool tx, const QByteArray &data, const QString &peer = {},
                qint64 readNs = -1, bool recordMacro = true, const QStringList &recipients = {});
    int owner(quint64 generation) const;

    QList<SessionData> sessions;
    int active = 0;
    quint64 nextGeneration = 0, nextPeerEpoch = 0;
    QString detail;
    LinkFactory factory_;
    QStringList ports_;
    bool scanned_ = false;
    QHash<QString, QString> tasks_;
    QSet<QString> driving_;
    QHash<QString, QDeadlineTimer> guards_;
    std::function<QString(const QString &)> query_, busyText_;
};
