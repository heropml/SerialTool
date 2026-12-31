/*
 * hardware_link.cpp - 独立 BLE、RTT 驱动进程的寿命、探针保留和收发流控
 */
#include "transport/hardware_link.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>

namespace {
constexpr int queueLimit = 256 * 1024;
QHash<HardwareWorker *, QString> probes;
QString previousProbe;

/**
 * serialKey() - 统一自动模式与有前导零的序列号
 * @value: 输入的探针序列号
 *
 * Return: 自动选择为空字符串，数字去掉前导零。
 */
QString serialKey(QString value)
{
    value = value.trimmed();
    if (value == "-" || !value.compare("auto", Qt::CaseInsensitive)
        || value == "自动" || value == "自動")
        return {};
    bool ok;
    const auto serial = value.toULongLong(&ok);
    return ok ? QString::number(serial) : value;
}
}

HardwareWorker::HardwareWorker() : QObject(QCoreApplication::instance())
{
    deadline_.setSingleShot(true);
    connect(&deadline_, &QTimer::timeout, this, [this] { finish(errorKey_); });
    connect(&process_, &QProcess::readyReadStandardOutput, this, &HardwareWorker::drain);
    connect(&process_, &QProcess::readyReadStandardError, this, [this] { process_.readAllStandardError(); });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finish(process_.errorString());
    });
    connect(&process_, &QProcess::finished, this, [this] {
        drain();
        finish(errorKey_);
    });
}

HardwareWorker::~HardwareWorker()
{
    probes.remove(this);
    stopped_ = true;
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(1000);
    }
}

/**
 * prepare() - 将内置驱动解包到私有临时目录
 *
 * 驱动通过辅助进程提供的回调与主程序通信。
 * 驱动进程以隔离模式启动，不从用户工程目录加载代码。
 *
 * Return: 文件完整写入为真。
 */
bool HardwareWorker::prepare()
{
    if (!directory_.isValid() || !QDir(directory_.path()).mkdir("transport"))
        return false;
    QFile package(directory_.filePath("transport/__init__.py"));
    if (!package.open(QIODevice::WriteOnly))
        return false;
    package.close();
    for (const auto &name : QStringList{"hardware_helper", "rtt_io", "rtt_worker", "ble_io", "ble_uuid"}) {
        const bool main = name == "hardware_helper";
        QFile source((main ? ":/" : ":/drivers/") + name + ".py");
        QFile target(directory_.filePath((main ? "" : "transport/") + name + ".py"));
        if (!source.open(QIODevice::ReadOnly) || !target.open(QIODevice::WriteOnly))
            return false;
        const QByteArray bytes = source.readAll();
        if (bytes.isEmpty() || target.write(bytes) != bytes.size() || !target.flush())
            return false;
    }
    return true;
}

void HardwareWorker::start(const QVariantMap &request)
{
    const auto action = request.value("action").toString();
    const bool rtt = request.value("net_proto") == "RTT" || action == "catalog" || action == "probes";
    errorKey_ = rtt ? "rtt_err_timeout" : "ble_err_gone";
    if (qEnvironmentVariableIntValue("COMMTOOL_TEST_NO_PORTS")
        && !qEnvironmentVariableIntValue("COMMTOOL_SIMULATE_HARDWARE")) {
        finish("Hardware access disabled");
        return;
    }
    if (!prepare()) {
        finish(QStringLiteral("Cannot prepare hardware driver resources"));
        return;
    }
#ifdef Q_OS_WIN
    const auto program = qEnvironmentVariable("COMMTOOL_PYTHON", "python");
#else
    const auto program = qEnvironmentVariable("COMMTOOL_PYTHON", "python3");
#endif
    if (action != "scan") {
        const bool sim = qEnvironmentVariableIntValue("COMMTOOL_SIMULATE_HARDWARE");
        deadline_.start(sim && qEnvironmentVariable("COMMTOOL_HARDWARE_CASE") == "hang" ? 900 : 20000);
    }
    process_.setReadChannel(QProcess::StandardOutput);
    process_.start(program, {"-I", "-B", "-X", "utf8", directory_.filePath("hardware_helper.py")});
    process_.write(QJsonDocument::fromVariant(request).toJson(QJsonDocument::Compact) + '\n');
}

bool HardwareWorker::write(const QByteArray &data)
{
    if (stopped_ || process_.state() != QProcess::Running)
        return false;
    const auto encoded = data.toBase64() + '\n';
    return process_.write(encoded) == encoded.size();
}

void HardwareWorker::stop()
{
    finish({});
}

/**
 * finish() - 撤销在途事件，等待释放完成后才交还探针
 * @error: 首次异常时报告的原因，主动停止为空
 */
void HardwareWorker::finish(const QString &error)
{
    if (!stopped_) {
        stopped_ = true;
        deadline_.stop();
        if (process_.state() != QProcess::NotRunning) {
            process_.closeWriteChannel();
            QTimer::singleShot(1600, &process_, &QProcess::kill);
        }
        if (!error.isEmpty())
            emit failed(error);
    }
    if (process_.state() == QProcess::NotRunning) {
        probes.remove(this);
        deleteLater();
    }
}

/**
 * drain() - 消费完整的 JSON 行，忽略收尾期间的异步输出
 */
void HardwareWorker::drain()
{
    while (process_.canReadLine()) {
        const auto line = process_.readLine();
        if (stopped_)
            continue;
        const auto event = QJsonDocument::fromJson(line).object();
        const auto kind = event.value("event").toString();
        if (kind == "error") {
            finish(event.value("reason").toString(errorKey_));
        } else if (kind == "catalog") {
            emit packet(event);
            finish({});
        } else if (!kind.isEmpty()) {
            if (kind == "open") {
                deadline_.stop();
                errorKey_ = event.contains("probe") ? "rtt_err_gone" : "ble_err_gone";
            }
            emit packet(event);
        }
    }
}

HardwareLink::~HardwareLink()
{
    stop();
}

void HardwareLink::start(const QVariantMap &fields)
{
    stop();
    auto request = fields;
    request["action"] = "open";
    rtt_ = fields.value("net_proto") == "RTT";
    const auto serial = serialKey(fields.value("rtt_probe").toString());
    if (rtt_) {
        if (!probes.isEmpty() && (serial.isEmpty() || probes.values().contains(QString())
                                  || probes.values().contains(serial))) {
            emit failed("rtt_err_busy");
            return;
        }
        request["rtt_probe"] = serial;
        request["previous"] = previousProbe;
    }
    worker_ = new HardwareWorker;
    if (rtt_)
        probes.insert(worker_, serial);
    connect(worker_, &HardwareWorker::packet, this, &HardwareLink::receivedPacket);
    connect(worker_, &HardwareWorker::failed, this, [this](const QString &reason) {
        ready_ = false;
        emit failed(reason);
    });
    worker_->start(request);
}

void HardwareLink::stop()
{
    ready_ = false;
    queued_ = 0;
    if (worker_) {
        worker_->disconnect(this);
        worker_->stop();
        worker_.clear();
    }
}

bool HardwareLink::send(const QByteArray &data, const QString &target, QString *error)
{
    Q_UNUSED(target)
    if (!ready_ || !worker_ || data.isEmpty() || data.size() > queueLimit - queued_
        || !worker_->write(data)) {
        if (error)
            *error = "net_send_failed";
        return false;
    }
    queued_ += data.size();
    return true;
}

/**
 * receivedPacket() - 更新序列号和发送窗口并路由数据
 * @packet: 当前代次的单条驱动消息
 */
void HardwareLink::receivedPacket(const QJsonObject &packet)
{
    const auto kind = packet.value("event").toString();
    if (kind == "open") {
        ready_ = true;
        auto endpoint = packet.value("endpoint").toString();
        if (rtt_) {
            const auto serial = serialKey(packet.value("probe").toString());
            if (!serial.isEmpty()) {
                probes[worker_] = previousProbe = serial;
                endpoint += " · " + serial;
            }
            /* 自动探针识别结果只属于本次连接，不能改写用户的选择。 */
            emit linesChanged({{"rtt_probe", serial}, {"rtt_ready", packet.value("control_block_seen").toBool()}});
        } else {
            endpoint += " · MTU " + QString::number(packet.value("mtu").toInt(23));
        }
        if (ready_)
            emit connected(endpoint);
    } else if (kind == "rtt_ready" && ready_ && rtt_) {
        emit linesChanged({{"rtt_probe", probes.value(worker_)}, {"rtt_ready", true}});
    } else if (kind == "rx" && ready_) {
        const auto data = QByteArray::fromBase64(packet.value("data").toString().toLatin1());
        if (!data.isEmpty())
            emit received(data, {});
    } else if (kind == "notice") {
        emit warning(packet.value("reason").toString());
    } else if (kind == "ack") {
        queued_ -= qBound(qsizetype(0), qsizetype(packet.value("bytes").toInt()), queued_);
    }
}
