/*
 * record_file.h - .ctrec v1 收发原文、时钟与本地目录。
 */
#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QList>

namespace Record {

/**
 * struct Event - 持有完整收发数据和可选对端
 * @time: 相对第一帧的秒数
 * @tx: 发送为真
 * @bytes: 非空原始数据，最多 65536 字节
 * @peer: 对端、广播列表或未指定
 */
struct Event {
    double time;
    bool tx;
    QByteArray bytes;
    QJsonValue peer = QJsonValue::Undefined;
};

/**
 * struct Capture - 单次录制或加载的会话
 * @events: 按时间稳定排列的事件，自持有
 * @link: 用于合成抓包的网络端点
 * @wall: 第一帧的 Unix 秒，未提供时为未定义值
 * @note: 文件备注
 * @created: 文件头的创建时间文本
 * @badLines: 已跳过的坏行数
 * @rx: 接收事件数
 * @bytes: 原始字节总数
 * @truncated: 已达到事件上限
 * @severalSenders: 组播已有多个发送端，不能使用单一源地址
 */
struct Capture {
    QList<Event> events;
    QJsonObject link;
    QJsonValue wall = QJsonValue::Undefined;
    QString note, created;
    int badLines = 0;
    int rx = 0;
    qint64 bytes = 0;
    bool truncated = false;
    bool severalSenders = false;

    /**
     * append() - 收录事件，大帧切块并保持相同时间的线路顺序
     * @stamp: 接收或发送的 Unix 秒
     * @tx: 发送为真
     * @data: 借用的完整原始数据
     * @peer: 收发时的地址与端口
     * @peers: TCP 广播当时的收件人
     */
    void append(double stamp, bool tx, const QByteArray &data, const QString &peer,
                const QStringList &peers);

    /**
     * load() - 校验并读取 .ctrec 文件，失败时保留原录制
     * @path: 来源路径
     *
     * Return: 成功为空，失败为说明。
     */
    QString load(const QString &path);

    /**
     * save() - 以原子替换保存当前录制
     * @path: 用户确认的目标文件
     *
     * Return: 成功为空，失败为说明。
     */
    QString save(const QString &path) const;
};

/**
 * recent() - 读取本地目录，可同时登记刚保存或加载的录制
 * @indexPath: 配置副本所在目录的 session-catalog.json
 * @path: 待登记路径，留空仅读取
 *
 * Return: 最多 200 个仍存在的历史项，最近的排在前面。
 */
QJsonArray recent(const QString &indexPath, const QString &path = {});
}
