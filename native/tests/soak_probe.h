/*
 * soak_probe.h - Windows 压测进程默认堆与 GUI 等待链的可选采样。
 *
 * 仅在 soak_mixed 开启相应环境变量后工作，不暂停被测线程。
 */
#pragma once
#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#include <wct.h>
#include <QFile>
#include <QTextStream>
#include <QJsonArray>
#include <QJsonDocument>
#include <QElapsedTimer>
#include <atomic>
#include <thread>

class SoakProbe {
    std::atomic<qint64> stamp_ = -1;
    std::atomic_bool stop_ = false;
    std::thread watcher_;
    DWORD gui_ = GetCurrentThreadId();
    QElapsedTimer time_;
    bool heap_ = qEnvironmentVariableIntValue("COMMTOOL_HEAP_SAMPLES") == 1;
    int minute_ = -1;

    /**
     * watch() - 检查独立观察线程和事件循环的响应间隔
     *
     * Context: 观察线程。只查询当前进程，不记录操作系统资源名称。
     */
    void watch()
    {
        QFile log(qEnvironmentVariable("COMMTOOL_WAIT_FILE"));
        if (!log.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            return;
        auto chain = OpenThreadWaitChainSession(0, nullptr);
        qint64 previous = 0;
        while (!stop_.load()) {
            Sleep(25);
            const auto now = time_.elapsed();
            const auto last = stamp_.load();
            const auto gap = now - previous;
            previous = now;
            if (last < 0 || (now - last < 85 && gap < 85))
                continue;
            QJsonArray nodes;
            WAITCHAIN_NODE_INFO entries[WCT_MAX_NODE_COUNT]{};
            DWORD n = WCT_MAX_NODE_COUNT;
            BOOL cycle = FALSE;
            const auto start = time_.nsecsElapsed();
            const bool valid = chain && GetThreadWaitChain(chain, 0, 0, gui_, &n, entries, &cycle);
            const auto cost = (time_.nsecsElapsed() - start) / 1000;
            if (valid) {
                for (DWORD i = 0; i < n; ++i)
                    nodes.append(QJsonArray{int(entries[i].ObjectType), int(entries[i].ObjectStatus)});
            }
            MEMORYSTATUSEX mem{};
            mem.dwLength = sizeof(mem);
            GlobalMemoryStatusEx(&mem);
            const QJsonObject sample{{"last", last}, {"now", now}, {"observer_gap", gap},
                                     {"query_us", cost}, {"cycle", bool(cycle)}, {"chain", nodes},
                                     {"available_mib", qint64(mem.ullAvailPhys >> 20)}};
            log.write(QJsonDocument(sample).toJson(QJsonDocument::Compact) + '\n');
            log.flush();
        }
        if (chain)
            CloseThreadWaitChainSession(chain);
    }

public:
    /**
     * SoakProbe() - 在 GUI 线程启动可选的独立等待链观察器
     */
    SoakProbe()
    {
        if (qEnvironmentVariableIsEmpty("COMMTOOL_WAIT_FILE"))
            return;
        time_.start();
        watcher_ = std::thread([this] { watch(); });
    }

    /**
     * ~SoakProbe() - 在 GUI 线程退出前回收观察器
     */
    ~SoakProbe()
    {
        if (watcher_.joinable()) {
            stop_.store(true);
            watcher_.join();
        }
    }

    /**
     * tick() - 更新 GUI 活跃时刻，每分钟采集默认堆用量
     * @ms: 有效负载开始后的单调毫秒数
     *
     * Context: GUI 线程。堆摘要同时报告查询耗时，不对堆执行整理。
     */
    void tick(qint64 ms)
    {
        if (watcher_.joinable())
            stamp_.store(time_.elapsed());
        if (!heap_ || ms / 60000 == minute_)
            return;
        minute_ = int(ms / 60000);
        HEAP_SUMMARY summary{};
        summary.cb = sizeof(summary);
        QElapsedTimer timer;
        timer.start();
        if (!HeapSummary(GetProcessHeap(), 0, &summary))
            return;
        const auto us = timer.nsecsElapsed() / 1000;
        const QJsonObject data{{"minute", minute_}, {"query_us", us},
                               {"allocated", qint64(summary.cbAllocated)},
                               {"committed", qint64(summary.cbCommitted)},
                               {"offset_ms", watcher_.joinable() ? stamp_.load() - ms : 0}};
        QTextStream(stdout) << "HEAP " << QJsonDocument(data).toJson(QJsonDocument::Compact) << Qt::endl;
    }
};
#endif
