/*
 * receive_format.h - 终端的分块解码、转储和数值转换。
 *
 * 每个会话、方向和独立数据源各自持有余数，切换格式前结清。
 */
#pragma once

#include <QByteArray>
#include <QString>

class ReceiveFormat {
public:
    /**
     * decode() - 增量解码，保留末尾不完整的多字节字符
     * @data: 本次读取的原始数据，函数不持有引用
     * @encoding: 显示编码，auto 优先 UTF-8，非法时回退 GBK
     * @tail: 调用者持有的同一字节流残片，更新后至多三字节
     *
     * Return: 本次新产生的文本。
     */
    static QString decode(const QByteArray &data, const QString &encoding, QByteArray &tail);

    /**
     * dump() - 用原版的偏移、十六进制和 ASCII 三栏布局生成转储
     * @data: 单个数据块
     * @width: 每行字节数，支持 8、16、32、64，其他值回退为 16
     *
     * Return: 无末尾换行的转储文本。
     */
    static QString dump(const QByteArray &data, int width);

    /**
     * numeric() - 以选定字节序解码整数或单精度浮点数
     * @data: 本次读取的数据
     * @type: u8、i8、u16、i16、u32、i32 或 f32
     * @big: 大端字节序时为真
     * @tail: 调用者持有的余数，函数先拼接并在退出前更新
     *
     * Return: 按类型固定列宽的文本，不含未凑整的字节。
     */
    static QString numeric(const QByteArray &data, const QString &type, bool big, QByteArray &tail);
};
