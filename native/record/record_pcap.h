/*
 * record_pcap.h - 将应用层事件合成为以太网 IPv4 抓包。
 */
#pragma once
#include "record/record_file.h"
struct SessionData;

namespace Record {

/**
 * snapshot() - 取得实际绑定端口和导出所需的地址
 * @session: 借用的已打开会话
 *
 * Context: 在会话线程调用，仅读取既有套接字。
 * Return: 不支持导出时为空。
 */
QJsonObject snapshot(const SessionData &session);

/**
 * exportPeers() - 取出需要确认的导出对端
 * @capture: 自持有事件的录制
 *
 * Return: 可导出的地址端口列表，不支持该链路时为空。
 */
QStringList exportPeers(const Capture &capture);

/**
 * savePcap() - 将原始应用数据写成合成 PCAP 或 PCAPNG
 * @path: 目标路径，后缀 .pcapng 时使用增强包块
 * @capture: 录制的原始事件
 * @packets: 输出已提交的数据包数量
 *
 * Return: 成功为空，失败为说明。
 */
QString savePcap(const QString &path, const Capture &capture, int &packets);
}
