/*
 * send_plan.h - 编译发送框命令并展开动态字段，不读写设备。
 */
#pragma once

#include <QList>
#include <QString>

/**
 * struct SendStep - 单个发送指令或等待指令
 * @text: 待展开的原始文本，等待指令为空
 * @mode: -1 沿用当前模式，0 文本，1 十六进制
 * @delay: 等待毫秒数，-1 表示发送
 */
struct SendStep {
    QString text;
    int mode = -1;
    int delay = -1;
};

namespace SendPlan {
/**
 * compile() - 校验发送命令并有界展开 Repeat 后缀
 * @source: 含反斜杠感叹号指令的输入
 * @steps: 由调用方持有，失败时清空
 *
 * Return: 成功时为空，失败时给出语法或取值说明。
 */
QString compile(const QString &source, QList<SendStep> &steps);

/**
 * expand() - 替换时间戳、随机字节与计数占位符
 * @source: 一次发送的文本
 * @hex: 以空格分隔的十六进制替代对应字节
 * @count: 当前会话上次成功的计数，返回待提交的计数
 *
 * Return: 替换后的输入；只有发送成功时才应写回 count。
 */
QString expand(const QString &source, bool hex, quint8 &count);
}
