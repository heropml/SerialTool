/*
 * structured.h - 结构化记录的列定义、查询、文件交换和协议采样
 *
 * 文件接口可在工作线程使用，调用者须在任务期间保留只读快照。
 */
#pragma once

#include "protocol/frames.h"
#include <QVariantMap>

namespace Structured {
constexpr int maxRows = 200000;
constexpr int displayRows = 5000;

/**
 * struct Row - 与旧版结构化记录交换的一个样本
 * @timestamp: Unix 时间，秒
 * @source: protocol 或 modbus，允许保留历史自定义来源
 * @tag: 标签名称，最多 120 字符
 * @value: 原始数值或文本，非有限数值记为空
 * @unit: 物理单位
 * @raw: 空格分隔的十六进制原始值
 * @slave: 从机号，协议来源留空
 * @function: 功能码
 * @address: 零基地址
 * @displayAddress: 按寄存器地址基转换后的显示地址
 * @level: 空串、warn 或 alarm
 */
struct Row {
    double timestamp;
    QString source, tag;
    QVariant value;
    QString unit, raw;
    QVariant slave, function, address, displayAddress;
    QString level;

    /**
     * fromMap() - 规整协议或寄存器样本
     * @item: 以 CSV 表头为键的源字段
     *
     * Return: 自持有的样本，非法时间回退到当前墙钟。
     */
    static Row fromMap(const QVariantMap &item);

    /**
     * matches() - 按来源、标签或值筛选
     * @sourceFilter: 来源，空串表示全部
     * @query: 去掉首尾空白的查询文字，可空
     *
     * Return: 满足所有过滤条件时为真，忽略大小写。
     */
    bool matches(const QString &sourceFilter, const QString &query) const;

    /**
     * columns() - 转换为文件交换列
     *
     * Return: 按原版列序排列的值，时间保留六位小数。
     */
    QVariantList columns() const;
};

/**
 * decode() - 解码首个命中的帧规则，保留数值精度
 * @rules: 已按优先级排列的规则
 * @bytes: 一帧完整数据
 *
 * Return: 仅包含成功解析字段的样本，按字段顺序排列。
 */
QList<Row> decode(const QList<Frames::Rule> &rules, const QByteArray &bytes);

/**
 * load() - 校验并读取最多 64 MiB 的 UTF-8 CSV
 * @path: 本地文件路径
 * @rows: 成功时以按时间稳定排序的至多 20 万行替换内容
 * @truncated: 成功时返回是否遇到超过行数限制的数据
 *
 * Return: 成功返回空串，失败返回说明且保留原有数据。
 */
QString load(const QString &path, QList<Row> &rows, bool &truncated);

/**
 * save() - 原子导出全部匹配行到 CSV 或 XLSX
 * @path: 本地目标文件，扩展名 xlsx 表示 Excel
 * @rows: 完整的只读数据快照
 * @indexes: 匹配行下标，顺序决定输出顺序
 *
 * Context: 文件读写和 Excel 子进程等待均可能阻塞。
 * Return: 成功返回空串，失败返回说明。
 */
QString save(const QString &path, const QList<Row> &rows, const QList<int> &indexes);
}
