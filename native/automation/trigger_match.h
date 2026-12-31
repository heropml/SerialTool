/*
 * trigger_match.h - 与配置格式兼容的触发器字段清洗与流式匹配。
 */
#pragma once
#include <QVariantMap>
#include <QRegularExpression>

namespace Trigger {
/**
 * normalize() - 统一导入、编辑和本地规则，限制字段大小
 * @row: 原始规则副本，不自动授予旧版网络权限
 *
 * Return: 含全部默认字段的合法规则。
 */
QVariantMap normalize(const QVariantMap &row);

/**
 * actionCount() - 统计已启用且目标非空的外部动作
 * @rule: 规范化的规则快照
 *
 * Return: 待执行的 Webhook 和本机命令数，取值为 0、1、2。
 */
int actionCount(const QVariantMap &rule);

/**
 * regex() - 拒绝重复放大歧义的表达式并限制回溯
 * @pattern: 用户正则原文
 *
 * Return: 已编译的表达式，拒绝时 isValid() 为假。
 */
QRegularExpression regex(const QString &pattern);

/**
 * match() - 跨读取块补全匹配，仅统计结束于本次新块的命中
 * @mode: 0 包含、1 相等、2 前缀、3 正则
 * @pattern: 字面匹配内容
 * @re: 文本正则，非正则时可为空
 * @full: 已拼接回看窗口的正文
 * @start: 本块第一字符下标，单位为 UTF-16 码元
 *
 * Return: 命中为真。
 */
bool match(int mode, const QString &pattern, const QRegularExpression &re,
           const QString &full, qsizetype start);
}
