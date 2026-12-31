/*
 * serial_link.cpp - 在串口专属线程执行读写、参数事务和控制线操作。
 *
 * 外部连接代次之外，内部再按启动序号过滤关闭前已发出的排队事件。
 * pySerial 进程只接收白名单串口字段。数据帧与诊断输出走不同管道。
 */
#include "serial_link.h"

#include <QCoreApplication>
#include <QFile>
#include <QMutex>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QScopedValueRollback>
#include <QSerialPort>
#include <QTimer>
#include <QtEndian>
#include <atomic>
#include <chrono>

namespace {
constexpr qsizetype MaxQueued = 4 * 1024 * 1024;
constexpr qsizetype MaxHeader = 16 * 1024;
constexpr qsizetype Prefix = 8;

const QMap<QString, QSerialPort::Parity> parities {
    {"None", QSerialPort::NoParity}, {"Even", QSerialPort::EvenParity},
    {"Odd", QSerialPort::OddParity}, {"Mark", QSerialPort::MarkParity},
    {"Space", QSerialPort::SpaceParity}
};
const QMap<QString, QSerialPort::StopBits> stops {
    {"1", QSerialPort::OneStop}, {"1.5", QSerialPort::OneAndHalfStop}, {"2", QSerialPort::TwoStop}
};
const QMap<QString, QSerialPort::FlowControl> flows {
    {"None", QSerialPort::NoFlowControl}, {"RTS/CTS", QSerialPort::HardwareControl},
    {"XON/XOFF", QSerialPort::SoftwareControl}
};
const QVariantMap defaults {
    {"ser_baud", "115200"}, {"ser_databits", "8"}, {"ser_parity", "None"},
    {"ser_stopbits", "1"}, {"ser_flow", "None"}
};

/**
 * updated() - 从表单中仅提取允许在线修改的五个参数
 * @base: 已生效参数，首次打开时为完整原始字段
 * @fields: 表单参数快照
 *
 * Return: 保留端口和控制线状态的候选配置。
 */
QVariantMap updated(QVariantMap base, const QVariantMap &fields)
{
    for (auto it = defaults.cbegin(); it != defaults.cend(); ++it)
        base[it.key()] = fields.value(it.key(), base.value(it.key(), it.value())).toString().trimmed();
    return base;
}

/**
 * validate() - 在更改驱动前验证所有输入和平台限制
 * @fields: 已补齐默认项的串口字段
 * @python: 选择 pySerial 后端时为 true
 *
 * Return: 通过时为空，否则返回原版翻译键或具体不支持的参数。
 */
QString validate(const QVariantMap &fields, bool python)
{
    if (fields.value("ser_port").toString().trimmed().isEmpty())
        return "err_no_port";
    if (fields.value("ser_baud").toString().toInt() <= 0)
        return "err_bad_baud";
    const int bits = fields.value("ser_databits").toString().toInt();
    const auto parity = fields.value("ser_parity").toString();
    const auto stop = fields.value("ser_stopbits").toString();
    if (bits < 5 || bits > 8 || !parities.contains(parity) || !stops.contains(stop)
        || !flows.contains(fields.value("ser_flow").toString()))
        return "Invalid serial parameters";
#ifndef Q_OS_WIN
    if (!python && stop == "1.5")
        return "QSerialPort does not support 1.5 stop bits on this platform";
#else
    Q_UNUSED(python);
#endif
#ifdef Q_OS_MACOS
    if (!python && (parity == "Mark" || parity == "Space"))
        return "QSerialPort does not support Mark/Space parity on macOS";
#endif
    return {};
}

/**
 * pythonSettings() - 仅复制适配进程需要的格式字段
 * @fields: 当前会话配置快照
 *
 * Return: 与 pySerial 构造参数同名的 JSON 对象。
 */
QJsonObject pythonSettings(const QVariantMap &fields)
{
    const QString flow = fields.value("ser_flow").toString();
    return {{"baudrate", fields.value("ser_baud").toInt()},
            {"bytesize", fields.value("ser_databits").toInt()},
            {"parity", fields.value("ser_parity").toString().left(1)},
            {"stopbits", fields.value("ser_stopbits").toDouble()},
            {"rtscts", flow == "RTS/CTS"}, {"xonxoff", flow == "XON/XOFF"}};
}
/* 应用退出时，仍在回收模拟进程的线程必须先结束。 */
class LoopThread final : public QThread {
public:
    using QThread::QThread;

    /**
     * ~LoopThread() - 为应用关闭时尚未收到 finished 的模拟会话兜底
     *
     * Context: 应用线程析构，可能等待辅助进程清理。
     */
    ~LoopThread() override
    {
        quit();
        wait();
    }
};
} /* namespace */

class SerialIo final : public QObject {
public:
    /**
     * SerialIo() - 创建工作线程内部的串口对象
     * @owner: 由会话线程持有，销毁前先调用 detach 或等待工作线程结束
     * @epoch: 本次打开的内部序号
     */
    SerialIo(SerialLink *owner, quint64 epoch) : owner_(owner), epoch_(epoch)
    {
        reset_->setSingleShot(true);
        reset_->setTimerType(Qt::PreciseTimer);
        break_->setSingleShot(true);
        break_->setTimerType(Qt::PreciseTimer);
        connect(reset_, &QTimer::timeout, this, [this] { output("dtr", dtr()); });
        connect(break_, &QTimer::timeout, this, [this] { output("break", false); });
        connect(poll_, &QTimer::timeout, this, &SerialIo::readLines);
    }

    /**
     * detach() - 切断旧模拟线程对会话的访问，不等待子进程退出
     *
     * Context: 仅会话线程在线程退出请求之前调用，与 post 互斥。
     */
    void detach()
    {
        QMutexLocker lock(&route_);
        owner_ = nullptr;
    }

    /**
     * ~SerialIo() - 在所属线程终止全部 I/O 后再交还资源
     */
    ~SerialIo() override
    {
        stopped_ = true;
        if (port_ && port_->isOpen()) {
            if (break_->isActive())
                port_->setBreakEnabled(false);
            if (reset_->isActive())
                port_->setDataTerminalReady(dtr());
            port_->close();
        }
        if (child_ && child_->state() != QProcess::NotRunning) {
            child_->disconnect(this);
            child_->closeWriteChannel();
            if (!child_->waitForFinished(250)) {
                child_->kill();
                child_->waitForFinished(500);
            }
        }
    }

    /**
     * open() - 选择后端，按指定参数打开一次
     * @fields: 完整会话参数，副本归工作线程所有
     * @backend: qserialport 或 pyserial
     */
    void open(const QVariantMap &fields, const QString &backend)
    {
        active_ = updated(fields, fields);
        const bool python = backend == "pyserial";
        /* 隔离模拟窗口，即使加载了带真实端口名的预设也不能访问该端口。 */
        if (qEnvironmentVariableIntValue("COMMTOOL_SIMULATE_SERIAL")
            && (!python || active_.value("ser_port").toString() != "loop://"))
            return fail("err_no_port");
        if (!python && backend != "qserialport")
            return fail("Unknown serial backend: " + backend);
        const QString error = validate(active_, python);
        if (!error.isEmpty())
            return fail(error);
        if (python)
            return startPython();

        port_ = new QSerialPort(this);
        port_->setPortName(active_.value("ser_port").toString());
        connect(port_, &QSerialPort::bytesWritten, this, [this](qint64 size) {
            reserved_.fetch_sub(size, std::memory_order_relaxed);
        });
        connect(port_, &QSerialPort::readyRead, this, [this] {
            deliver(port_->readAll());
        });
        connect(port_, &QSerialPort::errorOccurred, this, [this](QSerialPort::SerialPortError code) {
            if (stopped_ || configuring_ || code == QSerialPort::NoError
                || code == QSerialPort::TimeoutError || code == QSerialPort::NotOpenError
                || code == QSerialPort::UnsupportedOperationError
                || (controlActive_ && code == QSerialPort::UnknownError))
                return;
            fail(port_->errorString());
        });
        {
            QScopedValueRollback<bool> guard(configuring_, true);
            if (!apply(active_) || !port_->open(QIODevice::ReadWrite))
                return fail(port_->errorString());
            /* 部分驱动和伪终端不支持控制线。初始设置遵循会话的用户选择。 */
            port_->setDataTerminalReady(dtr());
            if (active_.value("ser_flow") != "RTS/CTS")
                port_->setRequestToSend(active_.value("serial_rts", true).toBool());
            port_->clearError();
        }
        opened();
    }

    /**
     * enqueue() - 将跨线程在途数据和驱动积压一起计入限额
     * @data: 非空发送内容，排队事件按值保留到写入时
     *
     * Context: 仅会话线程提交，工作线程只在完成写入后归还额度。
     * Return: 入队成功为空串，超过字节或事件上限时返回拒绝原因。
     */
    QString enqueue(const QByteArray &data)
    {
        if (data.size() > MaxQueued - reserved_.load(std::memory_order_relaxed))
            return "Serial output buffer limit reached (4 MiB)";
        if (queued_.load(std::memory_order_relaxed) >= 8192)
            return "Serial write queue full";
        reserved_.fetch_add(data.size(), std::memory_order_relaxed);
        queued_.fetch_add(1, std::memory_order_relaxed);
        QMetaObject::invokeMethod(this, [this, data] {
            queued_.fetch_sub(1, std::memory_order_relaxed);
            if (stopped_)
                return;
            if (child_) {
                if (request({{"op", "send"}}, data))
                    pendingBytes_ += data.size();
            } else if (port_->write(data) != data.size()) {
                fail("Serial write failed: " + port_->errorString());
            }
        }, Qt::QueuedConnection);
        return {};
    }

    /**
     * change() - 验证并整体替换当前通信格式，拒绝后恢复旧参数
     * @fields: 会话侧的目标参数
     */
    void change(const QVariantMap &fields)
    {
        if (stopped_)
            return;
        if (!inFlight_.isEmpty()) {
            deferred_ = updated(inFlight_, fields);
            return;
        }
        const auto proposed = updated(active_, fields);
        const QString error = validate(proposed, child_ != nullptr);
        if (!error.isEmpty()) {
            warn(error);
            return publish(false);
        }
        if (child_) {
            inFlight_ = proposed;
            request({{"op", "configure"}, {"settings", pythonSettings(proposed)}});
            return;
        }
        QScopedValueRollback<bool> guard(configuring_, true);
        const bool applied = apply(proposed);
        if (applied) {
            commit(proposed);
        } else {
            const QString reason = port_->errorString();
            if (!apply(active_))
                return fail(reason + " / rollback: " + port_->errorString());
            warn(reason);
        }
        publish(applied);
    }

    /**
     * control() - 派发控制操作，脉冲定时器不跨串口实例
     * @action: 操作名称
     * @on: 开关目标值
     */
    void control(const QString &action, bool on)
    {
        if (stopped_)
            return;
        if (action == "lines")
            return readLines();
        if (action == "reset") {
            output("dtr", false);
            reset_->start(120);
        } else if (action == "break") {
            output("break", true);
            break_->start(250);
        } else if (action == "dtr" || action == "rts") {
            active_["serial_" + action] = on;
            if (action == "dtr" && reset_->isActive())
                return;
            output(action, on);
        }
    }

private:
    /**
     * post() - 异步回到会话线程，过滤旧连接的排队事件
     * @notify: 只按值捕获数据的回调，执行时参数为仍然有效的会话侧对象
     */
    template<typename Callback>
    void post(Callback notify)
    {
        QMutexLocker lock(&route_);
        if (!owner_)
            return;
        QMetaObject::invokeMethod(owner_, [owner = owner_, id = epoch_, notify] {
            if (owner->epoch_ == id)
                notify(owner);
        }, Qt::QueuedConnection);
    }

    /**
     * opened() - 通知打开并开始周期采集输入线
     */
    void opened()
    {
        post([name = active_.value("ser_port").toString()](SerialLink *link) {
            link->ready_ = true;
            emit link->connected(name);
        });
        poll_->start(500);
        readLines();
    }

    /**
     * deliver() - 在工作线程为每个接收块记录单调时间
     * @data: 由捕获对象独立持有的串口字节
     */
    void deliver(const QByteArray &data)
    {
        if (stopped_ || data.isEmpty())
            return;
        using namespace std::chrono;
        const auto at = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
        post([data, at](SerialLink *link) {
            link->setProperty("lastReadNs", qint64(at));
            emit link->received(data, {});
        });
    }

    /**
     * warn() - 通知非致命错误，连接继续有效
     * @reason: 错误文本或原版翻译键
     */
    void warn(const QString &reason)
    {
        post([reason](SerialLink *link) { emit link->warning(reason); });
    }

    /**
     * fail() - 只报告第一次致命错误，在会话线程回收连接
     * @reason: 断开原因
     */
    void fail(const QString &reason)
    {
        if (stopped_)
            return;
        stopped_ = true;
        poll_->stop();
        post([reason](SerialLink *link) {
            link->stop();
            emit link->failed(reason);
        });
    }

    /**
     * apply() - 逐项下发预先验证的串口参数
     * @fields: 目标配置
     *
     * Return: 全部得到驱动接受时为 true。
     */
    bool apply(const QVariantMap &fields)
    {
        return port_->setBaudRate(fields.value("ser_baud").toInt())
            && port_->setDataBits(QSerialPort::DataBits(fields.value("ser_databits").toInt()))
            && port_->setParity(parities.value(fields.value("ser_parity").toString()))
            && port_->setStopBits(stops.value(fields.value("ser_stopbits").toString()))
            && port_->setFlowControl(flows.value(fields.value("ser_flow").toString()));
    }

    /**
     * commit() - 在驱动接受参数后更新快照，保留异步期间的控制线意愿
     * @fields: 最近一次成功的串口参数
     */
    void commit(const QVariantMap &fields)
    {
        const bool wasHardware = active_.value("ser_flow") == "RTS/CTS";
        active_ = updated(active_, fields);
        if (wasHardware && active_.value("ser_flow") != "RTS/CTS")
            output("rts", active_.value("serial_rts", true).toBool());
    }

    /**
     * publish() - 在参数提交或回滚后同步会话侧控件
     * @applied: 当前请求是否通过检查并由驱动接受
     */
    void publish(bool applied)
    {
        post([fields = active_, applied](SerialLink *link) { emit link->configured(fields, applied); });
    }

    /**
     * dtr() - 取会话选择的 DTR 电平
     *
     * Return: 尚未明确选择时为 true。
     */
    bool dtr() const
    {
        return active_.value("serial_dtr", true).toBool();
    }

    /**
     * output() - 设置单个控制信号，硬件流控时不干预 RTS
     * @name: dtr、rts 或 break
     * @on: 所需电平或是否启用 Break
     */
    void output(const QString &name, bool on)
    {
        if (stopped_ || (name == "rts" && active_.value("ser_flow") == "RTS/CTS"))
            return;
        if (child_) {
            request({{"op", name}, {"on", on}});
            return;
        }
        QScopedValueRollback<bool> guard(controlActive_, true);
        const bool ok = name == "dtr" ? port_->setDataTerminalReady(on)
            : name == "rts" ? port_->setRequestToSend(on) : port_->setBreakEnabled(on);
        if (!ok && !stopped_)
            warn(port_->errorString());
    }

    /**
     * readLines() - 读取输入线，不支持的状态保持未知
     */
    void readLines()
    {
        if (stopped_)
            return;
        if (child_) {
            request({{"op", "lines"}});
            return;
        }
        QScopedValueRollback<bool> guard(controlActive_, true);
        port_->clearError();
        const auto pins = port_->pinoutSignals();
        const bool known = port_->error() == QSerialPort::NoError;
        auto state = [known, pins](QSerialPort::PinoutSignal bit) {
            return known ? QVariant(pins.testFlag(bit)) : QVariant();
        };
        const QVariantMap result{{"cts", state(QSerialPort::ClearToSendSignal)},
            {"dsr", state(QSerialPort::DataSetReadySignal)}, {"dcd", state(QSerialPort::DataCarrierDetectSignal)},
            {"ri", state(QSerialPort::RingIndicatorSignal)}};
        if (!stopped_)
            post([result](SerialLink *link) { emit link->linesChanged(result); });
    }

    void startPython();
    bool request(const QJsonObject &header, const QByteArray &data = {});
    void drain();
    void response(const QJsonObject &header, const QByteArray &data);

    QMutex route_;
    SerialLink *owner_;
    const quint64 epoch_;
    QTimer *reset_ = new QTimer(this);
    QTimer *break_ = new QTimer(this);
    QTimer *poll_ = new QTimer(this);
    QSerialPort *port_ = nullptr;
    QProcess *child_ = nullptr;
    QVariantMap active_, inFlight_, deferred_;
    QByteArray buffer_;
    std::atomic<qint64> reserved_{0};
    std::atomic<int> queued_{0};
    qint64 pendingBytes_ = 0;
    bool stopped_ = false;
    bool configuring_ = false;
    bool controlActive_ = false;
};

/**
 * startPython() - 在隔离进程运行随程序嵌入的 pySerial 适配器
 */
void SerialIo::startPython()
{
    QFile script(":/serial_helper.py");
    if (!script.open(QIODevice::ReadOnly))
        return fail(script.errorString());
    child_ = new QProcess(this);
    connect(child_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        fail(child_->errorString());
    });
    connect(child_, &QProcess::started, this, [this] {
        request({{"op", "open"}, {"port", active_.value("ser_port").toString()},
                 {"dtr", dtr()}, {"rts", active_.value("serial_rts", true).toBool()},
                 {"settings", pythonSettings(active_)}});
    });
    connect(child_, &QProcess::readyReadStandardOutput, this, &SerialIo::drain);
    connect(child_, &QProcess::finished, this, [this] {
        drain();
        const auto reason = QString::fromUtf8(child_->readAllStandardError().right(2048)).trimmed();
        fail(reason.isEmpty() ? "pySerial process terminated" : reason);
    });
    QTimer::singleShot(5000, this, [this] {
        if (!poll_->isActive())
            fail("pySerial open timed out");
    });
#ifdef Q_OS_WIN
    const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python");
#else
    const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python3");
#endif
    child_->start(python, {"-B", "-P", "-u", "-X", "utf8", "-c", QString::fromUtf8(script.readAll())});
}

/**
 * request() - 写入带两个大端长度字段的命令或二进制数据帧
 * @header: 含 op 的控制头，UTF-8 长度最多 16 KiB
 * @data: 可选串口负载，最多 4 MiB
 *
 * Return: 完整提交进程管道时为 true；失败时通知断开。
 */
bool SerialIo::request(const QJsonObject &header, const QByteArray &data)
{
    const auto json = QJsonDocument(header).toJson(QJsonDocument::Compact);
    if (json.size() > MaxHeader || data.size() > MaxQueued) {
        fail("pySerial frame too large");
        return false;
    }
    QByteArray frame;
    frame.reserve(Prefix + json.size() + data.size());
    frame.resize(Prefix);
    qToBigEndian<quint32>(json.size() + data.size(), frame.data());
    qToBigEndian<quint32>(json.size(), frame.data() + 4);
    frame += json;
    frame += data;
    if (child_->write(frame) == frame.size())
        return true;
    fail(child_->errorString());
    return false;
}

/**
 * drain() - 从子进程标准输出拆出完整消息，保留跨块的半帧
 */
void SerialIo::drain()
{
    buffer_ += child_->readAllStandardOutput();
    while (!stopped_ && buffer_.size() >= Prefix) {
        const quint32 total = qFromBigEndian<quint32>(buffer_.constData());
        const quint32 size = qFromBigEndian<quint32>(buffer_.constData() + 4);
        if (size == 0 || size > MaxHeader || total < size || total - size > MaxQueued)
            return fail("Invalid pySerial frame length");
        if (buffer_.size() < Prefix + total)
            break;
        const auto json = QJsonDocument::fromJson(buffer_.mid(Prefix, size));
        const auto data = buffer_.mid(Prefix + size, total - size);
        buffer_.remove(0, Prefix + total);
        response(json.object(), data);
    }
}

/**
 * response() - 将工作进程消息归入本次连接的接收、控制线或改参操作
 * @header: 已解析的响应头
 * @data: 本条消息附带的原始字节
 */
void SerialIo::response(const QJsonObject &header, const QByteArray &data)
{
    const auto op = header.value("op").toString();
    const auto reason = header.value("reason").toString();
    if (op == "open") {
        opened();
    } else if (op == "rx" && !header.contains("size")) {
        deliver(data);
    } else if (op == "sent" || op == "rx") {
        const auto count = header.value("size").toInt();
        if (count <= 0 || count > pendingBytes_ || (op == "rx" && count != data.size()))
            return fail("Invalid pySerial write acknowledgement");
        pendingBytes_ -= count;
        reserved_.fetch_sub(count, std::memory_order_relaxed);
        if (op == "rx")
            deliver(data);
    } else if (op == "lines") {
        post([lines = header.value("lines").toObject().toVariantMap()](SerialLink *link) {
            emit link->linesChanged(lines);
        });
    } else if (op == "configured") {
        if (reason.isEmpty())
            commit(inFlight_);
        else
            warn(reason);
        inFlight_.clear();
        if (deferred_.isEmpty()) {
            publish(reason.isEmpty());
        } else {
            const auto next = deferred_;
            deferred_.clear();
            change(next);
        }
    } else if (op == "warning") {
        warn(reason);
    } else {
        fail(reason.isEmpty() ? "Invalid pySerial response" : reason);
    }
}

SerialLink::SerialLink(QObject *parent) : Link(parent)
{
}

SerialLink::~SerialLink()
{
    stop();
}

void SerialLink::start(const QVariantMap &fields)
{
    stop();
    const auto backend = qEnvironmentVariable("COMMTOOL_SERIAL_BACKEND", "qserialport").trimmed().toLower();
    auto *app = QCoreApplication::instance();
    const bool loop = backend == "pyserial" && fields.value("ser_port") == "loop://"
        && app && app->thread() == QThread::currentThread();
    thread_ = loop ? new LoopThread(app) : new QThread(this);
    io_ = new SerialIo(this, epoch_);
    io_->moveToThread(thread_);
    connect(thread_, &QThread::finished, io_, &QObject::deleteLater);
    connect(thread_, &QThread::started, io_, [io = io_, fields, backend] {
        io->open(fields, backend);
    }, Qt::QueuedConnection);
    thread_->start();
}

void SerialLink::stop()
{
    ++epoch_;
    ready_ = false;
    if (io_) {
        if (thread_->parent() == this) {
            /* 独占设备必须完成释放，随后的打开才能安全复用同一端口。 */
            thread_->quit();
            thread_->wait();
            delete thread_;
        } else {
            io_->detach();
            /* finished 早于工作对象析构，等子进程清理完再让主线程回收线程对象。 */
            connect(io_, &QObject::destroyed, thread_, &QObject::deleteLater);
            thread_->quit();
        }
        thread_ = nullptr;
        io_ = nullptr;
    }
}

bool SerialLink::send(const QByteArray &data, const QString &target, QString *error)
{
    Q_UNUSED(target);
    QString reason;
    if (!ready_)
        reason = "Serial port is closed";
    else if (data.isEmpty())
        reason = "No data";
    else
        reason = io_->enqueue(data);
    if (error)
        *error = reason;
    return reason.isEmpty();
}

void SerialLink::reconfigure(const QVariantMap &fields)
{
    if (ready_)
        QMetaObject::invokeMethod(io_, [io = io_, fields] { io->change(fields); });
}

void SerialLink::control(const QString &action, bool on)
{
    if (ready_)
        QMetaObject::invokeMethod(io_, [io = io_, action, on] { io->control(action, on); });
}
