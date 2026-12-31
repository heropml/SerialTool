/*
 * dashboard.h - 仪表盘量程、保护阈值及操作面板配置
 */
#pragma once

#include <QHash>
#include <QVariantMap>
#include <optional>

class QSettings;

namespace Dashboard {
/**
 * struct Range - 单个仪表的阈值和显示单位
 * @low: 可选下限，严格低于时报警
 * @high: 可选上限，严格高于时报警
 * @unit: 非空时优先于设备寄存器的单位
 */
struct Range {
    std::optional<double> low, high;
    QString unit;

    /**
     * ratio() - 将值换算到指针和进度条的量程
     * @value: 当前通道数值
     *
     * Return: 夹紧到 0 至 1 的进度，双边缺省使用 0 至 100。
     */
    double ratio(double value) const;

    /**
     * alarm() - 判断是否超出已设置的任一阈值
     * @value: 当前通道数值
     *
     * Return: 超出范围为真，恰好在边界为假。
     */
    bool alarm(double value) const;
};

/**
 * thresholds() - 解析逗号分隔的名称、上下界和单位
 * @text: dash_thresholds 的原文
 *
 * Return: 按名称索引的范围，数值非法时仅保留单位。
 */
QHash<QString, Range> thresholds(const QString &text);

/**
 * read() - 提取当前仪表盘配置和活动面板中的缺省项
 * @settings: 所属窗口的配置
 *
 * Return: 仅含仪表盘字段的副本。
 */
QVariantMap read(QSettings &settings);

/**
 * save() - 更新仪表盘和当前操作面板的显示配置
 * @settings: 所属窗口持有的配置，调用方负责同步
 * @config: 本次要保存的仪表盘字段
 *
 * 原样保留面板标识、选择和动作数据，绝不调度动作。
 */
void save(QSettings &settings, const QVariantMap &config);
}
