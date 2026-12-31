/*
 * terminal_stamp.h - 终端行的记录和波形跳转时间。
 *
 * 由 QTextBlock 接管，随历史裁剪一起释放，不把时间写入文档格式表。
 */
#pragma once

#include <QTextBlock>

/**
 * struct TerminalStamp - 含时间戳前缀的终端行元数据
 * @timeMs: 该前缀对应帧的 Unix 毫秒时间
 */
struct TerminalStamp final : QTextBlockUserData {
    qint64 timeMs;

    /**
     * TerminalStamp() - 记录帧的采集时间
     * @value: 自 Unix 纪元起的毫秒数
     */
    explicit TerminalStamp(qint64 value) : timeMs(value) {}
};
