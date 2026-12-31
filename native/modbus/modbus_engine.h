/*
 * modbus_engine.h - 将主站调度和从站应答绑定到独立会话。
 *
 * 所有接口在 SessionStore 的事件循环中调用，不跨线程操作链路。
 */
#pragma once

#include <QObject>
#include <QVariantMap>
#include <memory>
#include <functional>

class SessionStore;

class ModbusEngine final : public QObject {
    Q_OBJECT
public:
    /**
     * ModbusEngine() - 监听连接及原始接收事件
     * @store: 持有连接的会话管理器，事件处理期间须存在
     * @parent: 控制器的可选所有者
     */
    explicit ModbusEngine(SessionStore &store, QObject *parent = nullptr);

    /**
     * ~ModbusEngine() - 销毁所有在途任务，不再投递结果
     */
    ~ModbusEngine() override;

    /**
     * start() - 在会话上异步启动一组主站读写
     * @id: 已连接的会话标识
     * @rules: 原版轮询字段的映射列表，复制保存，period 以毫秒计
     * @variant: auto、rtu、ascii 或 tcp
     * @timeoutMs: 基本响应超时毫秒数，至少 1，串口另加线路时间
     * @repeat: 真时按每行周期重复，否则执行一轮
     * @localEcho: RTU 与 ASCII 是否先剥离本地请求回显
     * @owner: 非空任务名，用于隔离设备扫描和主站操作
     *
     * Return: 已接受返回空串，拒绝返回翻译键。逐行校验失败由 result 报告。
     */
    QString start(const QString &id, const QVariantList &rules, const QString &variant,
                  int timeoutMs, bool repeat = false, bool localEcho = false,
                  const QString &owner = QStringLiteral("master"));

    /**
     * stop() - 取消本会话中匹配指定来源的任务
     * @id: 会话标识
     * @owner: 要取消的任务名
     */
    void stop(const QString &id, const QString &owner = QStringLiteral("master"));

    /**
     * pause() - 暂停或恢复派发，已发送的请求仍可完成或超时
     * @id: 会话标识
     * @paused: 真为暂停，假为恢复
     */
    void pause(const QString &id, bool paused);

    /**
     * owner() - 查询当前会话上占用总线的主站任务
     * @id: 会话标识
     *
     * Return: 任务名，空串表示没有主站任务。
     */
    QString owner(const QString &id) const;

    /**
     * setSlave() - 重建从站副本，即使配置相同也恢复初值、清空残帧和异常计数
     * @id: 会话标识
     * @config: 配置副本，含 on、variant、addr、四张稀疏表、dynamics、exception 或 slaves
     *
     * 启用时取消同会话的周期主站任务。普通视图刷新不应调用此接口。
     */
    void setSlave(const QString &id, const QVariantMap &config);

    /**
     * slave() - 读取原始配置，运行时寄存器回写不覆盖配置
     * @id: 会话标识
     *
     * Return: 该会话已设置的从站配置副本，未设置返回空映射。
     */
    QVariantMap slave(const QString &id) const;

    /**
     * setReplyFilter() - 在从站发送前应用故障模拟
     * @filter: 同步接收完整应答并填充本帧提示，返回空字节即丢弃，空回调禁用
     */
    void setReplyFilter(std::function<QByteArray(const QByteArray &, QString &)> filter);

signals:
    /**
     * replyNotice() - 在下一帧发送前通知本次故障注入结果
     * @id: 会话标识
     * @text: 已本地化的提示
     */
    void replyNotice(QString id, QString text);

    /**
     * started() - 通知其他工具当前会话已由主站任务接管
     * @id: 会话标识
     */
    void started(QString id);

    /**
     * analysisInput() - 向分析器提交接收块及应答处理前的主站状态
     * @index: 本次同步分派期间有效的会话下标
     * @bytes: 原始接收块，槽函数同步借用
     * @pending: 同代次主站正在等待响应，通用协议记录应跳过该块
     */
    void analysisInput(int index, const QByteArray &bytes, bool pending);

    /**
     * result() - 主站一行完成或失败
     * @id: 发起任务的会话
     * @owner: 任务名
     * @row: 规则原始列表中从零起的行号
     * @data: 自有副本，含 status 翻译键、tx、rx 以及相应功能码的结果字段
     */
    void result(QString id, QString owner, int row, QVariantMap data);

    /**
     * finished() - 任务完成、取消或断线
     * @id: 发起任务的会话
     * @owner: 已释放的任务名
     */
    void finished(QString id, QString owner);

private:
    class State;
    std::unique_ptr<State> state_;
};
