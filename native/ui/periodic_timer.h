/*
 * periodic_timer.h - 短周期发送时钟，使用所属线程的事件循环。
 *
 * 必须在同一线程创建、启停和销毁，不补发阻塞期间错过的周期。
 */
#pragma once
#include <QElapsedTimer>
#include <QTimer>

class QWinEventNotifier;

class PeriodicTimer final : public QObject {
    Q_OBJECT
public:
    /**
     * PeriodicTimer() - 创建未启动的重复定时器
     * @parent: 负责回收定时器的对象，栈上使用可为空
     */
    explicit PeriodicTimer(QObject *parent = nullptr);

    /**
     * ~PeriodicTimer() - 取消尚未投递的到期通知并释放系统资源
     */
    ~PeriodicTimer() override;

    /**
     * start() - 重新从当前时刻计算下一次发送时间
     * @ms: 正整数毫秒，非正值停止
     */
    void start(int ms);

    /**
     * stop() - 停止后续通知，可在到期回调内调用
     */
    void stop();

    /**
     * isActive() - 查询是否已启用定时发送
     *
     * Return: 运行中为真。
     */
    bool isActive() const;

    /**
     * highResolution() - 查询实际启用的时钟后端
     *
     * Return: 当前使用 Windows 高精度等待计时器时为真。
     */
    bool highResolution() const;

signals:
    /**
     * timeout() - 在事件循环中通知一次已到期的发送
     */
    void timeout();

private:
    QTimer fallback_;
#ifdef Q_OS_WIN
    void arm();
    void dispatch();
    QWinEventNotifier *notifier_ = nullptr;
    QElapsedTimer elapsed_;
    qint64 nextNs_ = 0;
    int interval_ = 0;
    quint64 generation_ = 0;
#endif
};
