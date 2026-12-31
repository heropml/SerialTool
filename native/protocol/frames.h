/*
 * frames.h - 二进制帧构造、字段提取及按来源隔离的流式分帧。
 *
 * 每个会话独立持有分析状态；不得与应答引擎或 Modbus 共享残片。
 */
#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QVariant>

namespace Frames {
/**
 * struct Field - 帧头起算的定长字段
 * @name: 用户标签，未指定时为偏移及类型
 * @offset: 零基字节偏移
 * @type: 小写类型，保留数值的 x 显示后缀
 * @size: 读取字节数，零表示不可读取
 */
struct Field {
    QString name;
    int offset;
    QString type;
    int size;
};

/**
 * struct Rule - 一行解析规则
 * @header: 用于前缀匹配的字节，空串匹配任意输入
 * @label: 原帧头文字或星号
 * @fields: 按配置顺序排列的字段
 */
struct Rule {
    QByteArray header;
    QString label;
    QList<Field> fields;
};

/**
 * struct Diagnostics - 当前会话的解析统计
 * @chunks: 接收块数
 * @frames: 分帧产生的完整分析单元数
 * @matched: 命中规则的帧数
 * @fields: 已成功读取字段数
 * @waiting: 最近来源等待续接的字节数
 * @skipped: 跳过的噪声字节数
 * @bad: 总长不足以容纳长度字段的次数
 * @oversize: 声明长度超过限制的次数
 * @oob: 字段越界次数
 * @reason: 最后一次丢弃原因或字段越界提示键后缀
 * @sample: 最多 16 字节的 HEX 摘要
 */
struct Diagnostics {
    quint64 chunks = 0, frames = 0, matched = 0, fields = 0;
    quint64 waiting = 0, skipped = 0, bad = 0, oversize = 0, oob = 0;
    QString reason, sample;
};

/**
 * struct Stream - 分帧参数及各客户端的残片
 * @header: 非空时可启用组帧
 * @on: 用户开启协议帧模式
 * @udp: UDP 显式允许跨报文拼接
 * @big: 大端读取长度
 * @offset: 长度字段相对帧起点的偏移，字节
 * @width: 长度字段字节数，1、2 或 4
 * @extra: 声明值之外需计入总长的字节数
 * @limit: 帧长上限，16 至 1048576 字节
 * @tails: 来源到残片的映射，重连或配置变更时清空
 * @udpSources: 仍有残片的 UDP 来源，按最近使用顺序最多保留 64 个
 * @stats: 与本会话关联的累计统计
 */
struct Stream {
    QByteArray header;
    bool on = false, udp = false, big = false;
    int offset = 0, width = 2, extra = 0, limit = 4096;
    QHash<QString, QByteArray> tails;
    QStringList udpSources;
    Diagnostics stats;

    /**
     * configure() - 载入组帧设置并丢弃旧规则残片，保留累计统计
     * @cfg: 与 stream_frame 对应的配置对象
     */
    void configure(const QJsonObject &cfg);

    /**
     * feed() - 接收一个原始块并更新统计
     * @data: 自本次读取取得的字节，调用方保有所有权
     * @protocol: 会话连接类型
     * @source: TCP 服务端的客户端标识或 UDP 来源地址和端口
     *
     * Return: 自持有的完整帧列表，默认每块一帧。
     */
    QList<QByteArray> feed(const QByteArray &data, const QString &protocol, const QString &source);
};

/**
 * types() - 列出构造和解析通用的数值类型
 *
 * Return: 按原版顺序排列的只读静态列表。
 */
const QStringList &types();

/**
 * hexBytes() - 严格解析帧头或构造字段的十六进制输入
 * @text: 可含空格或逗号的文本
 * @result: 成功时写入对应字节
 *
 * Return: 输入为合法的完整字节串时为真，含空串。
 */
bool hexBytes(QString text, QByteArray &result);

/**
 * build() - 校验并构造完整帧，长度字段覆盖余下所有字节
 * @rows: 依次为类别、类型、值和可选名称的数组列表
 * @result: 成功时给出完整帧，失败时清空
 * @errorRow: 失败行从 0 开始，成功为 -1
 *
 * Return: 空串表示成功，否则返回出错字段和原因。
 */
QString build(const QJsonArray &rows, QByteArray &result, int &errorRow);

/**
 * parse() - 逐行解析帧头和字段定义，忽略空行与注释
 * @text: frame_rules 原文
 * @invalid: 可选，追加无法解析的行
 *
 * Return: 保持匹配优先顺序的所有有效规则。
 */
QList<Rule> parse(const QString &text, QStringList *invalid = nullptr);

/**
 * read() - 按定义解码并格式化单个字段
 * @data: 从帧首开始的完整数据
 * @field: 已验证类型和宽度的字段
 * @variable: 序列变量保留原版浮点文本精度，默认使用表格显示精度
 *
 * Return: 字段文本，越界时为 null 字符串。
 */
QString read(const QByteArray &data, const Field &field, bool variable = false);

/**
 * readVariable() - 严格按原版字段名提取序列变量，数值后缀 x 只影响表格显示
 * @data: 原始应答，仅在调用期间借用
 * @offset: 从帧首开始的零基字节偏移
 * @type: 区分大小写的字段类型
 *
 * Return: 变量文本，类型无效或越界时为 null 字符串。
 */
QString readVariable(const QByteArray &data, int offset, const QString &type);
}
