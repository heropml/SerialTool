/*
 * setting_value.h - 工程、窗口设置和会话存档共用的整数转换。
 *
 * 规则解析和恢复设置共用转换，调用方负责指定有效范围。
 */
#pragma once

#include <QVariant>

namespace SettingValue {
/**
 * ruleInt() - 将规则中的数字转换为有符号整数，超范围时饱和
 * @value: 十进制数值或文本，数字间允许单个下划线
 * @ok: 可选输出，非法或空输入时写入 false
 *
 * Return: 转换后的数值，非法输入返回 0。
 */
int ruleInt(const QVariant &value, bool *ok = nullptr);

/**
 * bounded() - 解析原版十进制整数设置并限制到允许范围
 * @value: JSON 数值、布尔值或十进制整数字符串
 * @low: 最小允许值，含边界
 * @high: 最大允许值，含边界
 * @fallback: 缺失或格式错误时使用的范围内默认值
 *
 * Return: 数值按原版向零截断，限制在指定范围内。格式错误时返回默认值。
 */
int bounded(const QVariant &value, int low, int high, int fallback);

/**
 * choice() - 按选项数量恢复索引，避免无效值选中最后一种发送方式
 * @value: 待解析的原版索引
 * @count: 可用选项数，必须为正
 * @fallback: 有效的默认索引
 *
 * Return: 范围内的索引，缺失、格式错误或越界时返回默认索引。
 */
int choice(const QVariant &value, int count, int fallback = 0);
}
