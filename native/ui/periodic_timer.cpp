/*
 * periodic_timer.cpp - 不修改全局时钟分辨率的短周期发送调度。
 *
 * Windows 不支持高精度计时器或资源不足时，沿用 Qt 精确定时器。
 */
#include "ui/periodic_timer.h"
#ifdef Q_OS_WIN
#include <QPointer>
#include <QWinEventNotifier>
#include <qt_windows.h>
#endif

PeriodicTimer::PeriodicTimer(QObject *parent) : QObject(parent)
{
    fallback_.setTimerType(Qt::PreciseTimer);
    connect(&fallback_, &QTimer::timeout, this, &PeriodicTimer::timeout);
}

PeriodicTimer::~PeriodicTimer()
{
    stop();
#ifdef Q_OS_WIN
    if (notifier_) {
        const auto handle = notifier_->handle();
        delete notifier_;
        CloseHandle(handle);
    }
#endif
}

void PeriodicTimer::start(int ms)
{
    stop();
    if (ms <= 0)
        return;
#if defined(Q_OS_WIN) && defined(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION)
    if (ms <= 100) {
        if (!notifier_) {
            const auto handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                        TIMER_MODIFY_STATE | SYNCHRONIZE);
            if (handle) {
                notifier_ = new QWinEventNotifier(handle, this);
                notifier_->setEnabled(false);
                notifier_->setObjectName("PeriodicSend");
                connect(notifier_, &QWinEventNotifier::activated, this, &PeriodicTimer::dispatch);
            }
        }
        if (notifier_) {
            interval_ = ms;
            nextNs_ = qint64(ms) * 1000000;
            elapsed_.start();
            notifier_->setEnabled(true);
            arm();
            return;
        }
    }
#endif
    fallback_.start(ms);
}

void PeriodicTimer::stop()
{
    fallback_.stop();
#ifdef Q_OS_WIN
    ++generation_;
    if (interval_) {
        interval_ = 0;
        notifier_->setEnabled(false);
        CancelWaitableTimer(notifier_->handle());
    }
#endif
}

bool PeriodicTimer::isActive() const
{
    return highResolution() || fallback_.isActive();
}

bool PeriodicTimer::highResolution() const
{
#ifdef Q_OS_WIN
    return interval_ > 0;
#else
    return false;
#endif
}

#ifdef Q_OS_WIN
/**
 * arm() - 将下一单调时钟期限换算为负的相对时间，单位为百纳秒
 */
void PeriodicTimer::arm()
{
    LARGE_INTEGER due;
    due.QuadPart = -qMax<qint64>(1, (nextNs_ - elapsed_.nsecsElapsed() + 99) / 100);
    if (notifier_->isEnabled() && SetWaitableTimer(notifier_->handle(), &due, 0, nullptr, nullptr, FALSE))
        return;
    const int ms = interval_;
    stop();
    fallback_.start(ms);
}

/**
 * dispatch() - 丢弃过期通知，回调返回后只安排下一个未来的周期
 *
 * Context: GUI 线程。回调可以停止、重启甚至销毁定时器。
 */
void PeriodicTimer::dispatch()
{
    if (!interval_)
        return;
    if (elapsed_.nsecsElapsed() < nextNs_) {
        arm();
        return;
    }
    const auto token = generation_;
    QPointer<PeriodicTimer> self(this);
    emit timeout();
    if (!self || generation_ != token)
        return;
    const qint64 period = qint64(interval_) * 1000000;
    nextNs_ = (elapsed_.nsecsElapsed() / period + 1) * period;
    arm();
}
#endif
