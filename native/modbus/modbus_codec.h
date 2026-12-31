/*
 * modbus_codec.h - 不依赖控件的 Modbus 报文编解码和多从机模型。
 *
 * 调用方独占流缓冲和从机运行副本，所有时间均为单调时钟毫秒。
 */
#pragma once

#include <QHash>
#include <QVariantMap>

namespace Modbus {

/**
 * parseInteger() - 读取十进制或带 0x、0o、0b 前缀的旧版整数，校验数字分隔符
 * @text: 原始单元格文字，允许首尾空白
 * @ok: 非空，接收格式和范围检查结果
 * @bitfield: 位域使用原版自动进制规则，拒绝 01 一类有歧义的前导零
 *
 * Return: 有符号整数，格式错误或溢出返回零并清除成功标志。
 */
int parseInteger(QString text, bool *ok, bool bitfield = false);

/**
 * serverId() - 将从机标识转换为 FC17 响应和编辑器共用的原始字节
 * @value: 字符串、字节串或旧配置中每项为 0 至 255 的整数数组
 *
 * Return: 最多 250 字节，非法数组返回空串。
 */
QByteArray serverId(const QVariant &value);

/**
 * normalizePoll() - 统一旧版轮询行的启用标志、数字进制和复合参数
 * @rule: 配置、编辑器或主站任务提供的单行副本
 *
 * Return: 供编辑和调度使用的副本，非法参数仍须由 request() 拒绝。
 */
QVariantMap normalizePoll(QVariantMap rule);

/**
 * normalizeSlave() - 统一单站及多站四个寄存器区的地址和初值
 * @config: 窗口保存或载入的从站配置副本
 *
 * Return: 不带地址前导零的配置副本，保留动态规则及其他配置。
 */
QVariantMap normalizeSlave(QVariantMap config);

/**
 * request() - 验证轮询字段并构建完整请求
 * @rule: 含 unit、func、addr 以及相应功能码参数的轮询行
 * @variant: rtu、tcp 或 ascii
 * @tid: TCP 事务号，0 至 65535，其他传输忽略
 * @error: 可选失败提示键输出，成功时清空
 *
 * Return: 可直接发送的自持有字节数组，非法参数返回空数组。
 */
QByteArray request(const QVariantMap &rule, const QString &variant, quint16 tid, QString *error = nullptr);

/**
 * take() - 从独立来源的流提取一条完整帧
 * @buffer: 就地移除已消费字节，保留后续帧或残片
 * @variant: rtu、tcp 或 ascii
 * @sent: 主站已发请求，作为期望响应的依据。从站切请求时传空
 *
 * Return: 完整原始报文，需等待更多数据时为空。
 */
QByteArray take(QByteArray &buffer, const QString &variant, const QByteArray &sent = {});

/**
 * response() - 核对事务、功能、写入回显以及数据长度
 * @sent: 完整请求
 * @received: 完整候选响应
 * @variant: rtu、tcp 或 ascii
 *
 * Return: 带 status 的解析结果，其他事务或校验失败返回空映射。
 */
QVariantMap response(const QByteArray &sent, const QByteArray &received, const QString &variant);

class Bank {
public:
    /**
     * reset() - 从持久化配置建立独立的一个或多个从机
     * @config: 原版从机映射，按值复制，重复地址仅保留首个
     */
    void reset(const QVariantMap &config);

    /**
     * reply() - 处理一条完整请求，写入修改仅作用于本实例
     * @frame: 原始报文，调用期间有效
     * @variant: rtu、tcp 或 ascii
     * @elapsedMs: 距最近一次初始化的非负毫秒数
     *
     * Return: 完整应答字节，无匹配、坏校验或串行广播时为空。
     */
    QByteArray reply(const QByteArray &frame, const QString &variant, qint64 elapsedMs);

private:
    QHash<int, QVariantMap> devices_;
};

}
