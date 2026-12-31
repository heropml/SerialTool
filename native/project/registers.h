/*
 * registers.h - 设备定义与 Modbus 标签转换，不依赖窗口或端口。
 */
#pragma once
#include <QVariant>

namespace Registers {
inline const QStringList types{"u16","i16","u32","i32","f32","u64","i64","f64","bit"};
inline const QStringList orders{"AB","BA","ABCD","CDAB","BADC","DCBA",
                                "ABCDEFGH","GHEFCDAB","BADCFEHG","HGFEDCBA"};

/**
 * normalize() - 按原版键名补齐一条定义并统一为协议零基地址
 * @input: 原始配置、CSV 行或界面显示地址
 *
 * Return: 可序列化的独立定义，包含协议地址和显示地址。
 */
QVariantMap normalize(const QVariantMap &input);

/**
 * validRead() - 严格校验设备表生成轮询请求所需的原始输入
 * @slave: 从机号，0 到 255
 * @display: 表格中尚未回退为默认值的显示地址
 * @base: 表格地址基，只接受 0 或 1
 * @quantity: 连续寄存器数，1 到 125
 *
 * Return: 从机号和完整读取区间均合法时为真。
 */
bool validRead(const QString &slave, const QString &display, int base, int quantity);

/**
 * merge() - 按从站、功能码、地址合并扫描命中，保留既有解码参数
 * @before: 原有寄存器
 * @found: 扫描成功的定义
 *
 * Return: 依原有次序去重的新列表，最多 2000 条。
 */
QVariantList merge(const QVariantList &before, const QVariantList &found);

/**
 * migrate() - 迁移改名后的绘图和仪表盘标签
 * @before: 修改前的寄存器定义
 * @after: 待保存定义
 * @tags: 原有联动名称
 *
 * Return: 去重后的名称，删除已移除的唯一项，重名时不猜测。
 */
QStringList migrate(const QVariantList &before, const QVariantList &after, const QStringList &tags);

/**
 * samples() - 将成功读回的寄存器按定义解码，包括原始值的位域
 * @definitions: 已规范化的寄存器表
 * @response: 主站结果，含 unit、func、addr、regs
 *
 * Return: 命中的标签样本，跳过不完整或非有限数值。
 */
QVariantList samples(const QVariantList &definitions, const QVariantMap &response);

/**
 * readCsv() - 读入 UTF-8 表格，支持引号、换行和 BOM
 * @path: 输入文件路径
 * @rows: 成功时替换的定义，最多 2000 条
 *
 * Return: 成功返回空串，失败返回提示。
 */
QString readCsv(const QString &path, QVariantList &rows);

/**
 * writeCsv() - 原子写入与 Python 字段同序的 CSV
 * @path: 输出路径
 * @rows: 规范化的寄存器表
 *
 * Return: 成功返回空串，失败返回提示。
 */
QString writeCsv(const QString &path, const QVariantList &rows);
}
