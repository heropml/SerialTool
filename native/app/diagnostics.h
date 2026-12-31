/*
 * diagnostics.h - 按配置分离的生命周期日志与脱敏支持包。
 * 写入仅限已定义的事件、类别和数字状态，禁止记录线路正文。
 */
#pragma once
#include <QSettings>

namespace Diagnostics {
enum class Event { Start, Stop, Connected, Disconnected, LinkFailure, ProjectOpened, ProjectSaved };

/**
 * installCounters() - 只统计 Qt 警告与严重错误次数，保留原有消息处理器
 *
 * Context: QApplication 创建后、启动辅助线程前调用一次。
 */
void installCounters();

/**
 * note() - 向当前配置日志追加一项事件，达到上限时轮转
 * @profile: 配置文件绝对路径
 * @event: 生命周期事件
 * @status: 数字状态、会话序号或进程退出码
 * @reason: 连接错误提示键或原始错误，日志只记录预设分类
 *
 * Context: 限持有配置锁的 GUI 线程。
 */
void note(const QString &profile, Event event, int status = 0, const QString &reason = {});

/**
 * bundle() - 导出系统信息、脱敏配置清单和当前配置的应用日志
 * @settings: 调用期间有效的本地配置
 * @destination: 用户确认的 ZIP 文件名
 *
 * Context: 导出时同步查询辅助进程版本，失败时保留空版本号。
 * Return: 成功返回空串，否则为写入错误。
 */
QString bundle(const QSettings &settings, const QString &destination);
}
