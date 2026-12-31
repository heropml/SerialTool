/*
 * plot_stream.h - 波形与仪表盘各自持有的行解析状态。
 * 仅在 GUI 线程同步处理接收信号，切换会话或连接代次时丢弃残行。
 */
#pragma once

#include "record/plot_data.h"
#include "session/session_store.h"

class PlotStream {
public:
    /**
     * configure() - 设置解析规则并清理各客户端的旧输入
     * @mode: 解析模式索引
     * @separator: 分隔符索引
     * @regex: 文本正则
     * @header: 二进制帧头
     * @fields: 字段定义
     *
     * Return: 成功返回空字符串，否则返回错误翻译键。
     */
    QString configure(int mode, int separator, const QString &regex,
                      const QString &header, const QString &fields)
    {
        clients_.clear();
        return parser_.configure(mode, separator, regex, header, fields);
    }

    /**
     * reset() - 清除所有来源的半行，保留解析配置与既有采样
     */
    void reset()
    {
        parser_.reset();
        clients_.clear();
    }

    /**
     * sync() - 清理过期连接的残行
     * @s: 当前活动会话
     */
    void sync(const SessionData &s)
    {
        select(s);
        clients_.removeIf([&s](auto it) { return !s.peers.contains(it.key()); });
    }

    /**
     * feed() - 按 TCP 对端隔离半行，UDP 按数据报或组帧结果结束文本行
     * @s: 当前接收块已入账的会话
     * @bytes: 当前接收块或已拆出的完整帧
     * @accept: 仅在本次调用内同步消费解析结果
     */
    void feed(const SessionData &s, const QByteArray &bytes, const PlotParser::Consumer &accept)
    {
        select(s);
        if (s.protocol == "TCP Server") {
            if (s.frames.isEmpty() || s.frames.constLast().peer.isEmpty())
                return;
            const auto &peer = s.frames.constLast().peer;
            auto it = clients_.find(peer);
            if (it == clients_.end())
                it = clients_.insert(peer, parser_);
            it->feed(bytes, codec_, accept);
        } else {
            parser_.feed(bytes, codec_, accept, s.protocol.startsWith("UDP"));
        }
    }

private:
    /**
     * select() - 确认半行仍属于当前连接与编码
     * @s: 当前活动会话
     */
    void select(const SessionData &s)
    {
        const auto codec = s.display.value("encoding", "auto").toString();
        if (s.id == id_ && s.generation == generation_ && codec == codec_)
            return;
        reset();
        id_ = s.id;
        generation_ = s.generation;
        codec_ = codec;
    }

    PlotParser parser_;
    QHash<QString, PlotParser> clients_;
    QString id_, codec_;
    quint64 generation_ = 0;
};
