/*
 * soak_mixed.cpp - 在隐藏的主窗口轮流操作模拟串口、TCP 和 UDP。
 *
 * 只连接 loop:// 和 IPv4 本地回环。由 soak_mixed.py 在独立进程运行，
 * 使用临时配置，按有界窗口逐字节比对，长测不保存逐帧日志。
 */
#include "ui/main_window.h"
#include "ui/periodic_timer.h"
#include "ui/resources.h"
#include <QApplication>
#include <QAbstractButton>
#include <QTextDocument>
#include <QElapsedTimer>
#include <QComboBox>
#include "soak_probe.h"
#include <QGraphicsEffect>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkDatagram>
#include <QNetworkProxy>
#include <QTabBar>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTextStream>
#include <QUdpSocket>
#include <QThread>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include <algorithm>
#include <array>

namespace {
constexpr int channels = 3;
const bool bulk = qEnvironmentVariableIntValue("COMMTOOL_MIXED_BULK") == 1;
const int lineBytes = bulk ? 2048 : 96;
constexpr int lines = 512;
constexpr int interval = 10;

/**
 * struct Samples - 长测期间持续计数，内存与测试时长无关
 * @bins: 堆上的 0.1 毫秒直方图，最后一桶含所有不小于 1 秒的操作
 * @count: 已计入的完整样本数
 * @maximum: 未截断的最长耗时，纳秒
 * @over50: 超过 50 毫秒的样本数
 * @over100: 超过 100 毫秒的样本数
 */
struct Samples {
    QList<quint32> bins = QList<quint32>(10001, 0);
    qint64 count = 0, maximum = 0, over50 = 0, over100 = 0;

    /**
     * add() - 把一次操作按耗时归入直方图
     * @ns: 非负的耗时，纳秒
     */
    void add(qint64 ns)
    {
        ++bins[qMin<qint64>(10000, ns / 100000)];
        ++count;
        maximum = qMax(maximum, ns);
        over50 += ns > 50000000;
        over100 += ns > 100000000;
    }

    /**
     * percentile() - 查询最近秩分位数的桶下界
     * @p: 1 至 100 的整数百分位
     *
     * Return: 毫秒，无样本时为零。
     */
    double percentile(int p) const
    {
        qint64 rank = (count * p + 99) / 100;
        for (qsizetype i = 0; i < bins.size(); ++i) {
            rank -= bins[i];
            if (rank <= 0)
                return i / 10.0;
        }
        return 1000.0;
    }

    /**
     * result() - 汇总所有时段的分位数及长耗时次数
     *
     * Return: 毫秒统计对象，无样本时仅含次数。
     */
    QJsonObject result() const
    {
        if (!count)
            return {{"count", 0}};
        return {{"count", count}, {"p50_ms", percentile(50)}, {"p95_ms", percentile(95)},
                {"p99_ms", percentile(99)}, {"max_ms", maximum / 1e6},
                {"over_50_ms", over50}, {"over_100_ms", over100}};
    }
};

/**
 * traceRecord() - 立即输出单条诊断，避免长测结束前中断丢失记录
 * @tag: 固定 ASCII 记录类型
 * @value: 仅含计时、计数或对象类型的统计
 */
void traceRecord(const char *tag, const QJsonObject &value)
{
    QTextStream(stdout) << tag << ' ' << QJsonDocument(value).toJson(QJsonDocument::Compact) << Qt::endl;
}

#ifdef Q_OS_WIN
/**
 * guiCpuTicks() - 查询当前 GUI 线程累计的内核和用户态运行时间
 *
 * Return: 以百纳秒表示的累计时间，查询失败返回零。实际精度受系统记账粒度限制。
 */
quint64 guiCpuTicks()
{
    FILETIME created{}, ended{}, kernel{}, user{};
    if (!GetThreadTimes(GetCurrentThread(), &created, &ended, &kernel, &user))
        return 0;
    return (quint64(kernel.dwHighDateTime) << 32) + kernel.dwLowDateTime
        + (quint64(user.dwHighDateTime) << 32) + user.dwLowDateTime;
}
#endif

class TimedApplication final : public QApplication {
public:
    using QApplication::QApplication;
    QElapsedTimer elapsed;
    QWidget *viewport = nullptr;
    qint64 switchAt = -1, painted = -1;
    Samples switched, updated, painting, switchPaint, closing, opening, settingsUpdates, checkpoints;
    qint64 intervalMax = 0, busyNs = 0, updateNs = 0, viewportNs = 0;
    int intervalType = 0;
    QByteArray intervalName, slowTimer;
    qint64 timerMax = 0;
#ifdef Q_OS_WIN
    quint64 startTicks = 0;
#endif

    /**
     * intervalResult() - 记录相邻两次心跳间的事件分发和绘制时间
     *
     * Return: 本区间最慢事件和累计毫秒数，嵌套绘制已包含在外层事件中。
     */
    QJsonObject intervalResult() const
    {
        QJsonObject result{{"longest_ms", intervalMax / 1e6}, {"class", QString::fromLatin1(intervalName)},
                {"type", intervalType}, {"busy_ms", busyNs / 1e6},
                {"timer", QString::fromLatin1(slowTimer)}, {"timer_ms", timerMax / 1e6},
                {"updates_ms", updateNs / 1e6}, {"viewport_ms", viewportNs / 1e6}};
#ifdef Q_OS_WIN
        const auto endTicks = guiCpuTicks();
        if (startTicks && endTicks >= startTicks)
            result["gui_cpu_ms"] = (endTicks - startTicks) / 10000.;
#endif
        return result;
    }

    /**
     * beginInterval() - 开始下一次 GUI 心跳的统计
     */
    void beginInterval()
    {
#ifdef Q_OS_WIN
        startTicks = guiCpuTicks();
#endif
        intervalMax = busyNs = updateNs = viewportNs = 0;
        intervalType = 0;
        intervalName.clear();
        timerMax = 0;
        slowTimer.clear();
    }
    int depth = 0;

    /**
     * notify() - 分别计时消息分发、终端绘制和整个窗口刷新
     * @receiver: Qt 持有的目标，分发后可能已销毁
     * @event: 仅在分发期间有效的事件
     *
     * Return: Qt 事件分发结果。
     */
    bool notify(QObject *receiver, QEvent *event) override
    {
        if (QThread::currentThread() != thread() || !elapsed.isValid())
            return QApplication::notify(receiver, event);
        const auto type = event->type();
        const bool update = type == QEvent::UpdateRequest;
        const bool writing = update && qobject_cast<QSettings *>(receiver);
        const bool paint = type == QEvent::Paint && receiver == viewport;
        const bool timer = (type == QEvent::Timer && qobject_cast<QTimer *>(receiver))
            || type == QEvent::WinEventAct;
        if (depth && !paint && !update && !timer)
            return QApplication::notify(receiver, event);
        auto name = QByteArray(receiver->metaObject()->className());
        if (timer && !receiver->objectName().isEmpty())
            name += "/" + receiver->objectName().toUtf8();
        const auto start = elapsed.nsecsElapsed();
        ++depth;
        const auto handled = QApplication::notify(receiver, event);
        --depth;
        const auto end = elapsed.nsecsElapsed();
        if (!depth)
            busyNs += end - start;
        if (timer && name == "QTimer/Checkpoint")
            checkpoints.add(end - start);
        if (timer && end - start > timerMax) {
            slowTimer = name;
            timerMax = end - start;
        }
        if (end - start > intervalMax) {
            intervalMax = end - start;
            intervalType = int(type);
            intervalName = name;
        }
        if (paint) {
            viewportNs += end - start;
            painting.add(end - start);
            painted = end;
        }
        if (writing)
            settingsUpdates.add(end - start);
        if (update && !writing) {
            updateNs += end - start;
            updated.add(end - start);
            if (switchAt >= 0 && painted >= switchAt) {
                switchPaint.add(end - switchAt);
                switchAt = -1;
            }
        }
        return handled;
    }
};


/**
 * struct Channel - 单条回环线路的独立检查状态
 * @protocol: 会话协议名
 * @pending: 已受理且尚未回送的有序字节，最多 32 行
 * @last: 最后提交的一整行，供停流后检查终端渲染
 * @sent: 迄今提交行数，断连后继续计数
 * @received: 已核对的原始字节数
 * @peak: 在途字节数峰值
 * @reopens: 已完成的断开重连次数
 * @generation: 上次成功打开的连接代次
 */
struct Channel {
    QString protocol;
    QByteArray pending, last;
    qint64 sent = 0, received = 0, peak = 0;
    int reopens = 0;
    quint64 generation = 0;
};

/**
 * sample() - 构造包含会话序号、代次和连续行号的可打印负载
 * @index: 零基会话序号
 * @channel: 本次发送前的检查状态
 *
 * Return: 常规模式为 96 字节，大流量模式为 16 行共 2048 字节，含换行。
 */
QByteArray sample(int index, const Channel &channel)
{
    auto tag = QByteArray::number(index) + "/" + QByteArray::number(channel.generation)
             + "/" + QByteArray::number(channel.sent) + "/";
    const int rows = bulk ? 16 : 1;
    return (tag.leftJustified(lineBytes / rows - 1, char('A' + channel.sent % 26)) + '\n').repeated(rows);
}

}

/**
 * main() - 驱动真实会话收发、标签切换、排空重连和终端检查
 * @argc: 参数个数，含程序名
 * @argv: 程序名和持续负载秒数，10 秒至 24 小时
 *
 * Return: 0 表示全部核验通过，2 表示配置错误，3 表示回环不可用，4 表示运行失败。
 */
int main(int argc, char **argv)
{
    qputenv("COMMTOOL_TEST_NO_PORTS", "1");
    qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
    qputenv("COMMTOOL_SIMULATE_HARDWARE", "1");
    qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
    qputenv("COMMTOOL_NO_UPDATE", "1");
    TimedApplication app(argc, argv);
    app.setStyle("Fusion");
    app.setFont(uiFont(10));
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    const int seconds = app.arguments().value(1).toInt();
    QTemporaryDir folder;
    if (seconds < 10 || seconds > 86400 || !folder.isValid())
        return 2;

    QTcpServer tcp;
    QUdpSocket udp, reservation;
    if (!tcp.listen(QHostAddress::LocalHost) || !udp.bind(QHostAddress::LocalHost, 0)
        || !reservation.bind(QHostAddress::LocalHost, 0))
        return 3;
    const auto localPort = reservation.localPort();
    QString error;
    std::array<Channel, channels> paths{{{"Serial"}, {"TCP Client"}, {"UDP"}}};
    QSettings settings(folder.filePath("soak.ini"), QSettings::IniFormat);
    settings.setValue("max_lines", lines);
    const auto skin = qEnvironmentVariable("COMMTOOL_MIXED_SKIN", "classic");
    settings.setValue("theme", skin == "classic" ? QString("default") : skin);
    settings.setValue("appearance", "light");
    MainWindow window(settings);
    window.setAttribute(Qt::WA_DontShowOnScreen);
    window.resize(1140, 740);
    window.show();
    auto *choice = window.findChild<QComboBox *>("Skin");
    if (!choice || choice->currentData().toString() != skin)
        return 2;
    auto *store = window.findChild<SessionStore *>();
    auto *tabs = window.findChild<QTabBar *>("SessionTabs");
    auto *terminal = window.findChild<QTextEdit *>("RecvBox");
    if (!store || !tabs || !terminal || store->count() != 1)
        return 2;

    QObject::connect(&tcp, &QTcpServer::newConnection, &window, [&] {
        while (auto *client = tcp.nextPendingConnection()) {
            QObject::connect(client, &QTcpSocket::disconnected, client, &QObject::deleteLater);
            QObject::connect(client, &QTcpSocket::readyRead, &window, [&, client] {
                const auto payload = client->readAll();
                if (client->write(payload) != payload.size())
                    error = "TCP echo write";
            });
        }
    });
    QObject::connect(&udp, &QUdpSocket::readyRead, &window, [&] {
        while (udp.hasPendingDatagrams()) {
            const auto data = udp.receiveDatagram();
            if (data.senderAddress() != QHostAddress::LocalHost || data.senderPort() != localPort
                || udp.writeDatagram(data.data(), QHostAddress::LocalHost, localPort) != data.data().size()) {
                error = "UDP echo peer/write";
                break;
            }
        }
    });
    QObject::connect(store, &SessionStore::linkError, &window, [&](int i, const QString &reason) {
        error = QString("link %1 %2").arg(i).arg(reason);
    });
    QObject::connect(store, &SessionStore::traffic, &window, [&](int i, bool tx, const QByteArray &data) {
        if (tx || !error.isEmpty())
            return;
        auto &path = paths.at(i);
        if (data.isEmpty() || !path.pending.startsWith(data) || (i == 2 && data.size() != lineBytes)) {
            error = QString("unexpected bytes on %1 at offset %2").arg(i).arg(path.received);
            return;
        }
        path.pending.remove(0, data.size());
        path.received += data.size();
    });

    const bool timestamps = qEnvironmentVariableIntValue("COMMTOOL_MIXED_TIMESTAMPS");
    auto *stamp = window.findChild<QAbstractButton *>("sw_show_timestamp");
    if (!stamp)
        return 2;
    for (int i = 0; i < channels; ++i) {
        if (i && store->add() != i)
            return 2;
        stamp->setChecked(timestamps);
        auto &s = store->current();
        s.display["show_timestamp"] = timestamps;
        s.protocol = paths[i].protocol;
        s.fields = {{"net_proto", s.protocol}, {"auto_reconnect", false},
                    {"ser_port", "loop://"}, {"ser_baud", "115200"},
                    {"net_local_ip", "127.0.0.1"}, {"net_local_port", localPort},
                    {"net_remote_ip", "127.0.0.1"}, {"net_use_remote", true},
                    {"net_remote_port", i == 1 ? tcp.serverPort() : udp.localPort()}};
        if (i == 2)
            reservation.close();
        store->openLink();
    }

    const auto probe = qEnvironmentVariable("COMMTOOL_MIXED_PROBE");
    if (probe == "no-shadow") {
        for (auto *card : window.findChildren<QWidget *>("Card"))
            if (auto *effect = card->graphicsEffect())
                effect->setEnabled(false);
    } else if (probe == "no-checkpoint") {
        for (auto *timer : window.findChildren<QTimer *>(QString(), Qt::FindDirectChildrenOnly))
            if (timer->interval() == 5000)
                timer->stop();
    }
    app.viewport = terminal->viewport();
    auto &clock = app.elapsed;
    QElapsedTimer startup;
    qint64 lastTick = 0;
    startup.start();
    /* 加速复现只用于分离控件切换和端点重建，不纳入吞吐及延迟对照。 */
    if (probe == "tabs-only" || probe == "udp-only" || probe == "serial-only" || probe == "tcp-only") {
        const int endpoint = probe == "serial-only" ? 0 : probe == "tcp-only" ? 1 : 2;
        QTimer burst;
        QElapsedTimer elapsed;
        int iterations = 0;
        QObject::connect(&burst, &QTimer::timeout, &window, [&] {
            if (!error.isEmpty() || startup.elapsed() > seconds * 1000 + 12000)
                return app.exit(4);
            if (!elapsed.isValid()) {
                if (!store->at(0).open || !store->at(1).open || !store->at(2).open)
                    return;
                tabs->setCurrentIndex(endpoint);
                elapsed.start();
            }
            if (elapsed.elapsed() >= seconds * 1000)
                return app.quit();
            for (int j = 0; j < 8; ++j) {
                if (probe == "tabs-only") {
                    tabs->setCurrentIndex((store->currentIndex() + 1) % channels);
                } else {
                    if (!store->at(endpoint).open)
                        break;
                    store->closeLink();
                    store->openLink();
                }
                if (++iterations % (endpoint == 0 ? 50 : 512) == 0)
                    traceRecord("BATCH", {{"count", iterations}, {"ms", elapsed.elapsed()},
                        {"widgets", QApplication::allWidgets().size()},
                        {"objects", window.findChildren<QObject *>().size()}});
            }
        });
        burst.start(endpoint == 0 ? 5 : 0);
        const auto status = app.exec();
        burst.stop();
        traceRecord("BATCH", {{"count", iterations}, {"ms", elapsed.elapsed()}, {"error", error}});
        window.close();
        return status || !iterations ? 4 : 0;
    }
#ifdef Q_OS_WIN
    SoakProbe diagnostics;
#endif
    PeriodicTimer timer;
    timer.setObjectName("TrafficDriver");
    Samples pulse, hourlyPulse;
    Samples afterTab, afterReopen, streaming;
    std::array<Samples, channels> reconnect;
    qint64 reopenStart = 0;
    bool tabChanged = false;
    int previousMinute = 0;
    QJsonObject firstFive;
    int switches = 0, reopens = 0, closing = -1, checking = 0;
    qint64 switchNs = 0, sendNs = 0, closeNs = 0, openNs = 0;
    auto switchTo = [&](int index) {
        const auto start = clock.nsecsElapsed();
        if (tabs->currentIndex() == index)
            return;
        tabChanged = true;
        app.switchAt = start;
        tabs->setCurrentIndex(index);
        app.viewport = window.receiveView()->viewport();
        app.switched.add(clock.nsecsElapsed() - start);
        switchNs = qMax(switchNs, clock.nsecsElapsed() - start);
    };
    const qint64 periodMs = qMin(5000, seconds * 200);
    qint64 nextCycle = periodMs, nextSwitch = 500, opening = -1, drained = -1, verifyAt = 0;
    const qint64 duration = seconds * 1000;
    QObject::connect(&timer, &PeriodicTimer::timeout, &window, [&] {
        if (!error.isEmpty())
            return app.exit(4);
        if (!clock.isValid()) {
            for (int i = 0; i < channels; ++i) {
                if (!store->at(i).open) {
                    if (startup.elapsed() >= 10000)
                        error = QString("open timeout %1").arg(i);
                    return;
                }
                paths[i].generation = store->at(i).generation;
            }
            if (store->at(0).endpoint != "loop://")
                error = "wrong serial port";
            clock.start();
            return;
        }
        const auto ms = clock.elapsed();
        if (drained < 0) {
            const auto before = lastTick;
            lastTick = clock.nsecsElapsed();
            const auto gap = lastTick - before;
            pulse.add(gap);
            hourlyPulse.add(gap);
            /* 一段心跳只归到一类，重连优先于同时发生的切页。 */
            const int stage = opening >= 0 ? 2 : tabChanged ? 1 : 0;
            auto &group = stage == 2 ? afterReopen : stage == 1 ? afterTab : streaming;
            group.add(gap);
            tabChanged = false;
            if (gap > 50000000) {
                auto info = app.intervalResult();
                info["start_ms"] = before / 1e6;
                info["gap_ms"] = gap / 1e6;
                info["stage"] = stage;
                info["reopens"] = reopens;
                info["switches"] = switches;
                traceRecord("STALL", info);
            }
            app.beginInterval();
        }
#ifdef Q_OS_WIN
        diagnostics.tick(ms);
#endif
        if (ms > duration + 15000) {
            error = "drain timeout";
            return;
        }
        if (ms / 60000 > previousMinute) {
            previousMinute = ms / 60000;
            int formats = 0, blocks = 0;
            for (auto *view : window.findChildren<QTextEdit *>("RecvBox")) {
                formats += view->document()->allFormats().size();
                blocks += view->document()->blockCount();
            }
            qint64 payload = 0, reserved = 0;
            for (int i = 0; i < channels; ++i) {
                for (const auto &frame : store->at(i).frames) {
                    payload += frame.data.size();
                    reserved += frame.data.capacity();
                }
            }
            QJsonArray received, submitted;
            for (const auto &path : paths) {
                received.append(path.received);
                submitted.append(qint64(path.sent) * lineBytes);
            }
            QJsonObject point{{"history_bytes", payload}, {"history_capacity", reserved},
                              {"rx_by_link", received}, {"tx_by_link", submitted},
                              {"hour_heartbeat", hourlyPulse.result()},
                              {"minute", previousMinute}, {"switches", switches}, {"reopens", reopens},
                              {"heartbeat", pulse.result()}, {"switch_paint", app.switchPaint.result()},
                              {"rx_bytes", paths[0].received + paths[1].received + paths[2].received},
                              {"formats", formats}, {"blocks", blocks},
                              {"widgets", QApplication::allWidgets().size()},
                              {"workers", app.findChildren<QThread *>().size()},
                              {"objects", window.findChildren<QObject *>().size()}};
            if (previousMinute == 5)
                firstFive = point;
            traceRecord("PROGRESS", point);
            if (previousMinute % 60 == 0)
                hourlyPulse = Samples{};
        }
        if (ms < duration && ms >= nextSwitch) {
            const int next = (store->currentIndex() + 1) % channels;
            switchTo(next);
            if (store->currentIndex() != next)
                error = "tab switch";
            ++switches;
            nextSwitch = ms + 500;
        }
        if (ms >= nextCycle && ms < duration - 1000 && closing < 0)
            closing = reopens % channels;
        bool empty = true;
        for (int i = 0; i < channels; ++i) {
            auto &path = paths[i];
            const auto &s = store->at(i);
            if (s.frames.size() > 1000 || s.historyBytes > (8 << 20)) {
                error = "history bounds";
                return;
            }
            if (i == closing && path.pending.isEmpty()) {
                if (opening < 0) {
                    switchTo(i);
                    if (store->currentIndex() != i || !s.open) {
                        error = "wrong tab on reconnect";
                        return;
                    }
                    const auto closeStart = clock.nsecsElapsed();
                    reopenStart = closeStart;
                    store->closeLink();
                    app.closing.add(clock.nsecsElapsed() - closeStart);
                    closeNs = qMax(closeNs, clock.nsecsElapsed() - closeStart);
                    if (s.open || s.generation) {
                        error = "close";
                        return;
                    }
                    opening = ms;
                    const auto openStart = clock.nsecsElapsed();
                    store->openLink();
                    app.opening.add(clock.nsecsElapsed() - openStart);
                    openNs = qMax(openNs, clock.nsecsElapsed() - openStart);
                } else if (s.open) {
                    if (!s.generation || s.generation == path.generation
                        || (i == 0 && s.endpoint != "loop://")) {
                        error = "stale generation";
                        return;
                    }
                    path.generation = s.generation;
                    reconnect[i].add(clock.nsecsElapsed() - reopenStart);
                    ++path.reopens;
                    ++reopens;
                    opening = closing = -1;
                    nextCycle = ms + periodMs;
                } else if (ms - opening > 10000) {
                    error = "reopen timeout";
                }
                continue;
            }
            if (!s.open || s.generation != path.generation) {
                error = "unexpected disconnect";
                return;
            }
            if (ms < duration && i != closing && (bulk || pulse.count % 2 == 0)
                && path.pending.size() <= 31 * lineBytes) {
                path.last = sample(i, path);
                path.pending += path.last;
                path.peak = qMax<qint64>(path.peak, path.pending.size());
                const auto sendStart = clock.nsecsElapsed();
                const auto failure = store->sendBytesAt(i, path.last);
                sendNs = qMax(sendNs, clock.nsecsElapsed() - sendStart);
                if (!failure.isEmpty()) {
                    error = "send " + failure;
                    return;
                }
                ++path.sent;
            }
            empty &= path.pending.isEmpty();
        }
        if (ms < duration || !empty || closing >= 0)
            return;
        if (drained < 0) {
            drained = ms;
            verifyAt = ms + 500;
        }
        if (ms < verifyAt)
            return;
        if (checking == channels)
            return app.quit();
        const auto &path = paths[checking];
        const auto &s = store->at(checking);
        tabs->setCurrentIndex(checking);
        terminal = window.receiveView();
        app.viewport = terminal->viewport();
        if (stamp->isChecked() != timestamps || !path.sent || !path.reopens || path.sent * lineBytes != path.received
            || s.rxBytes != quint64(path.received) || s.txBytes != s.rxBytes
            || s.txPackets != quint64(path.sent)) {
            error = QString("accounting %1").arg(checking);
            return;
        }
        if (terminal->document()->blockCount() > lines
            || !terminal->toPlainText().contains(QString::fromLatin1(path.last.trimmed()))) {
            if (ms - verifyAt > 3000)
                error = QString("terminal %1").arg(checking);
            return;
        }
        ++checking;
        verifyAt = ms + 100;
    });
    timer.start(interval);
    const bool highResolution = timer.highResolution();
    const int status = app.exec();
    timer.stop();
    clock.invalidate();
    int formats = 0;
    for (auto *view : window.findChildren<QTextEdit *>("RecvBox"))
        formats += view->document()->allFormats().size();
    QJsonArray data;
    for (int i = 0; i < channels; ++i) {
        const auto &path = paths[i];
        const auto &s = store->at(i);
        data.append(QJsonObject{{"protocol", path.protocol}, {"sent", path.sent},
            {"tx_bytes", qint64(s.txBytes)}, {"rx_bytes", path.received}, {"reopens", path.reopens},
            {"peak_pending_bytes", path.peak}, {"pending_bytes", path.pending.size()},
            {"reconnect_ms", reconnect[i].result()}, {"history_blocks", s.frames.size()}});
        store->select(i);
        store->closeLink();
    }
    auto heartbeat = pulse.result();
    heartbeat["target_ms"] = interval;
    const bool ok = !status && error.isEmpty() && switches > 0 && checking == channels;
    const QJsonObject result{{"ok", ok}, {"error", error}, {"qt", qVersion()},
        {"duration_ms", duration}, {"drain_ms", drained < 0 ? -1 : drained - duration},
        {"skin", skin}, {"dpr", window.devicePixelRatioF()}, {"switches", switches}, {"channels", data}, {"heartbeat", heartbeat},
        {"max_gui_call_ms", QJsonObject{{"switch", switchNs / 1e6}, {"send", sendNs / 1e6},
            {"close", closeNs / 1e6}, {"open_request", openNs / 1e6}}},
        {"timing", QJsonObject{{"switch", app.switched.result()}, {"update", app.updated.result()},
            {"settings", app.settingsUpdates.result()}, {"checkpoint", app.checkpoints.result()},
            {"tick_switch", afterTab.result()}, {"tick_reopening", afterReopen.result()},
            {"tick_streaming", streaming.result()},
            {"viewport", app.painting.result()}, {"switch_paint", app.switchPaint.result()},
            {"close", app.closing.result()}, {"open_request", app.opening.result()}}},
        {"high_resolution", highResolution}, {"first_five", firstFive}, {"probe", probe}, {"timestamps", timestamps}, {"formats", formats},
        {"terminals_checked", checking}, {"line_limit", lines}, {"line_bytes", lineBytes}};
    traceRecord("RESULT", result);
    window.close();
    return ok ? 0 : 4;
}
