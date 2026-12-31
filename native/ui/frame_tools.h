/*
 * frame_tools.h - 帧构造、流式解析和主窗口 HEX 字段标注。
 *
 * 仅在 GUI 线程使用，不修改原始会话数据。
 */
#pragma once

#include "protocol/frames.h"
#include <QObject>
#include <QTextCursor>
#include <QTextCharFormat>

class QSettings;
class SessionStore;
class ModbusEngine;
class FrameBuilder;
class FrameParser;

class FrameTools final : public QObject {
    Q_OBJECT
public:
    /**
     * FrameTools() - 绑定当前窗口和会话的原始接收信号
     * @parent: 拥有控制器和两个非模态窗口的主窗口
     * @settings: 外部持有的窗口设置，覆盖所有窗口操作
     * @sessions: 主窗口持有的会话集合
     * @engine: 由主窗口持有，独立使用时传空并直接订阅会话
     */
    FrameTools(QWidget *parent, QSettings &settings, SessionStore &sessions, ModbusEngine *engine = nullptr);

    /**
     * ~FrameTools() - 释放延迟创建的两个工具窗口
     */
    ~FrameTools() override;

    /**
     * showBuilder() - 显示或激活单实例构造器
     */
    void showBuilder();

    /**
     * showParser() - 显示或激活单实例解析窗口
     */
    void showParser();

    /**
     * closeWindows() - 主窗口确认退出后关闭已创建的帧工具窗口
     *
     * Context: 界面线程，须在会话和配置销毁前调用。
     */
    void closeWindows();

    /**
     * reload() - 外部配置替换后重新加载规则、组帧参数和字段
     */
    void reload();

    /**
     * flushPending() - 保存解析规则草稿并提交等待生效的组帧参数
     *
     * Context: 界面线程，读取配置快照前调用。
     */
    void flushPending();

    /**
     * refresh() - 切换语言和主题，保留用户输入及表格
     */
    void refresh();

    /**
     * diagnostics() - 取得当前标签的流解析统计
     *
     * Return: 当前会话的统计副本，尚未收到数据时各计数为零。
     */
    Frames::Diagnostics diagnostics() const;

    /**
     * hasAnalysis() - 判断结构化记录是否应显示当前会话的协议诊断
     *
     * Return: 已启用有效组帧器或存在可匹配规则时为真。
     */
    bool hasAnalysis() const;

    /**
     * highlighting() - 查看协议字段标注开关
     *
     * Return: 已启用字段标注且有有效规则时为真。
     */
    bool highlighting() const;

    /**
     * splitting() - 判断是否配置了串口流式分帧
     *
     * Return: 分帧开启且帧头非空时为真。
     */
    bool splitting() const;

    /**
     * highlight() - 标注一个普通 HEX 接收块中的命中字段
     * @cursor: 目标文档游标副本
     * @bodyStart: HEX 正文首字符的文档位置，单位为 UTF-16 码元
     * @data: 与正文一一对应的原始字节
     */
    void highlight(QTextCursor cursor, int bodyStart, const QByteArray &data);

signals:
    /**
     * diagnosticsReset() - 当前会话的诊断已清零，保留历史记录
     */
    void diagnosticsReset();

    /**
     * frameReady() - 在流分帧完成后提交一条接收帧
     * @index: 同步分派期间有效的会话下标
     * @frame: 槽同步借用的帧副本
     * @pending: 当前接收块是否属于主站等待响应期间
     */
    void frameReady(int index, const QByteArray &frame, bool pending);

    /**
     * fillRequested() - 请求将完整帧以 HEX 形式写入当前发送框
     * @data: 信号分发期间有效的帧，不含外加换行
     */
    void fillRequested(const QByteArray &data);

private:
    friend class FrameParser;
    void received(int index, const QByteArray &data, bool pending);
    void prune();
    void clearHighlights();
    QWidget *window_;
    QSettings &settings_;
    SessionStore &sessions_;
    FrameBuilder *builder_ = nullptr;
    FrameParser *parser_ = nullptr;
    QList<Frames::Rule> rules_;
    QString rawRules_;
    QJsonObject cfg_;
    QHash<QString, Frames::Stream> streams_;
    QHash<QString, quint64> generations_;
    bool marking_ = false;
    QList<QPair<QTextCursor, QTextCharFormat>> marks_;
};
