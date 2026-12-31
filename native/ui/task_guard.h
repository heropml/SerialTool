/*
 * task_guard.h - 统一翻译发送占用提示和手动发送门控。
 */
#pragma once

#include "ui/resources.h"

/**
 * taskNotice() - 按原版任务名显示本地化占用提示
 * @name: 调度器或发送器提供的非空任务名
 *
 * Return: 带具体任务名称的提示。
 */
inline QString taskNotice(const QString &name)
{
    const auto key = name == "scan" ? "device_scan" :
                     name == "master" || name == "oneshot" ? "modbus" : name;
    return trKey("io_exclusive_busy").replace("{tasks}", trKey("io_task_" + key));
}

/**
 * isHardBusy() - 识别不能被关闭标签或切换工程自动中断的任务
 * @task: 当前会话的任务名
 *
 * Return: 任务必须由用户在所属工具中显式结束时为真。
 */
inline bool isHardBusy(const QString &task)
{
    return !task.isEmpty() && task != "periodic" && task != "multi";
}

/**
 * blocksManualSend() - 判断当前任务是否独占收发流
 * @name: 会话当前任务名，可为空
 *
 * Return: 手动发送会干扰当前任务时为真。宏录制允许记录手动发送。
 */
inline bool blocksManualSend(const QString &name)
{
    return name == "sequence" || name == "script" || name == "scan"
           || name == "master" || name == "oneshot" || name == "replay" || name == "transfer";
}
