/*
 * live_log.h - 每个标签各自拥有的实时文本日志。
 *
 * 所有操作由界面线程串行执行，只在用户选择路径之后打开文件。
 */
#pragma once

#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QJsonObject>
#include <QSharedPointer>

class LiveLog {
public:
    /**
     * ~LiveLog() - 关闭尚未结束的日志段
     */
    ~LiveLog();

    /**
     * limit() - 解析原版文件大小选项，纯数字按 MiB 处理
     * @text: 支持 K、M、G 后缀或小数
     *
     * Return: 正字节数，0 表示不限。
     */
    static qint64 limit(const QString &text);

    /**
     * path() - 展开命名变量并在必要时追加序号
     * @base: 用户选择的模板路径
     * @token: 端口名或网络连接标识
     * @segment: 从 0 开始的段号
     * @now: 本地时刻
     *
     * Return: 该段的实际文件路径。
     */
    static QString path(const QString &base, QString token, int segment, const QDateTime &now);

    /**
     * start() - 追加打开一个标签的日志，拒绝其他标签正在写入的路径
     * @id: 稳定会话标识
     * @base: 用户选择的模板路径
     * @token: 用于替换 %port 的标识
     * @size: 单段上限字节数，0 不限
     * @now: 段开始时间
     * @segment: 已确认恢复的分段号，新日志为零
     *
     * Return: 成功为空串，否则返回已翻译的消息。
     */
    QString start(const QString &id, const QString &base, const QString &token, qint64 size,
                  const QDateTime &now = QDateTime::currentDateTime(), int segment = 0);

    /**
     * remember() - 保存当前日志的模板及分段位置
     * @id: 会话标识
     * @options: 会话偏好，未记录时保持不变
     */
    void remember(const QString &id, QJsonObject &options) const;

    /**
     * write() - 追加 UTF-8 的显示文本并检查轮转条件
     * @id: 目标标签标识
     * @text: 已剥离显示装饰的文本，可含时间戳
     * @block: 是否在需要时补行分隔符
     * @now: 本次写入时刻
     *
     * Return: 无错误为空串，轮转或写入失败返回通知内容。
     */
    QString write(const QString &id, const QString &text, bool block,
                  const QDateTime &now = QDateTime::currentDateTime());

    /**
     * stop() - 刷新并关闭指定标签文件，预留自动重连时的模板
     * @id: 目标标签标识
     * @retain: 是否保留原模板和序号
     */
    void stop(const QString &id, bool retain = false);

    /**
     * current() - 查询已打开文件路径
     * @id: 目标标签标识
     *
     * Return: 无活动文件时为空串。
     */
    QString current(const QString &id) const;

    /**
     * requested() - 判断是否有活动或因自动重连暂时关闭的日志
     * @id: 目标会话标识
     *
     * Return: 有用户选择的日志模板时为真。
     */
    bool requested(const QString &id) const;

    /**
     * resume() - 仅重新打开自动重连前选择的文件
     * @id: 目标标签标识
     *
     * Return: 无错误为空串，失败为通知内容。
     */
    QString resume(const QString &id);

    /**
     * resize() - 修改当前日志的轮转阈值
     * @id: 标签标识
     * @size: 上限字节数，0 不限
     */
    void resize(const QString &id, qint64 size);

private:
    /**
     * struct Entry - 会话的日志文件与轮转状态
     * @base: 模板路径
     * @token: 端口标识
     * @file: 当前段文件，关闭后为空
     * @date: 打开当前段的日期
     * @size: 单段字节限制
     * @segment: 当前段序号
     * @newline: 当前文件末尾是否已有换行
     */
    struct Entry {
        QString base, token;
        QSharedPointer<QFile> file;
        QDate date;
        qint64 size = 0;
        int segment = 0;
        bool newline = true;
    };
    QString open(const QString &id, Entry next, const QDateTime &now);
    QHash<QString, Entry> entries_;
};
