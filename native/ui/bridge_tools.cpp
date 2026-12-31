/*
 * bridge_tools.cpp - 保留双端独立参数、转发日志、统计及网关工具栏。
 * 扫描只填充列表，不自动建立连接。
 */
#include "ui/bridge_tools.h"
#include "session/receive_format.h"
#include "ui/appearance.h"
#include "ui/controls.h"
#include <QCheckBox>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QHideEvent>
#include <QLineEdit>
#include <QNetworkInterface>
#include <QPainter>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QSerialPortInfo>
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QtConcurrentRun>
#include <cmath>

namespace {
constexpr auto bridgeFlags = Qt::Window | Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint
                             | Qt::WindowCloseButtonHint | Qt::WindowSystemMenuHint | Qt::WindowTitleHint;

/**
 * timeoutSeconds() - 按旧版范围规范化网关超时
 * @value: 设置或输入框的文本，单位为秒
 *
 * Return: 0.05 至 30 秒，无效输入为 1 秒。
 */
double timeoutSeconds(const QString &value)
{
    bool ok;
    const double n = value.toDouble(&ok);
    return ok && std::isfinite(n) ? qBound(.05, n, 30.) : 1.;
}

/**
 * timeoutText() - 保留整数秒的小数显示
 * @value: 已归一化的秒数
 *
 * Return: 可以再次由设置读取的文本。
 */
QString timeoutText(double value)
{
    return std::floor(value) == value ? QString::number(value, 'f', 1) : QString::number(value);
}

/**
 * byteText() - 显示十进制流量大小
 * @n: 字节数或每秒速率
 *
 * Return: 带 B、KB 或 MB 的文本。
 */
QString byteText(quint64 n)
{
    if (n >= 1000000)
        return QString::number(n / 1.e6, 'f', 1) + " MB";
    if (n >= 1000)
        return QString::number(n / 1.e3, 'f', 1) + " KB";
    return QString::number(n) + " B";
}

class RemoteSwitch final : public QAbstractButton {
public:
    /**
     * RemoteSwitch() - 构造与工作台同尺寸的指定远程开关
     */
    RemoteSwitch()
    {
        setFixedSize(40, 24);
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
    }

private:
    /**
     * paintEvent() - 使用当前主题绘制开关
     * @event: Qt 绘制事件
     */
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        if (!isEnabled())
            p.setOpacity(.35);
        p.setBrush(QColor(uiColor(isChecked() ? "accent" : "separator")));
        p.drawRoundedRect(rect(), 12, 12);
        p.setBrush(Qt::white);
        p.drawEllipse(isChecked() ? 18 : 2, 2, 20, 20);
    }
};
}

class BridgePanel final : public QFrame {
public:
    /**
     * BridgePanel() - 构造一侧连接面板和四种协议页面
     * @index: 0 为 A 端，1 为 B 端
     * @engine: 窗口持有的转发引擎
     */
    BridgePanel(int index, BridgeEngine &engine)
        : index_(index), engine_(engine), prefix_(index ? "bridge/side_b_" : "bridge/side_a_")
    {
        setObjectName("BgSideFrame");
        auto *wrapper = new QVBoxLayout(this);
        wrapper->setContentsMargins(8, 6, 8, 6);
        wrapper->setSpacing(4);
        const auto side = index ? QString("B") : QString("A");
        auto *title = new QLabel(side);
        title->setObjectName("BgSideLabel");
        title->setFixedHeight(15);
        wrapper->addWidget(title);
        auto *body = new QWidget;
        wrapper->addWidget(body, 1);
        auto *root = new QVBoxLayout(body);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(6);
        auto *subtitle = new QLabel("Side " + side);
        subtitle->setObjectName("BgSideLabel");
        subtitle->setFixedHeight(15);
        root->addWidget(subtitle);
        const auto row = [root](int spacing) {
            auto *line = new QHBoxLayout;
            line->setSpacing(spacing);
            root->addLayout(line);
            return line;
        };
        const auto caption = [](const QString &key) {
            auto *label = textLabel(key, "");
            label->setFixedWidth(60);
            return label;
        };
        auto *protocol = row(6);
        protocol->addWidget(caption("bg_type"));
        type_ = new QComboBox;
        type_->setObjectName(prefix_ + "type");
        type_->addItems({"Serial", "TCP Client", "TCP Server", "UDP"});
        type_->setFixedHeight(22);
        protocol->addWidget(type_, 1);
        pages_ = new QStackedWidget;
        pages_->setMinimumHeight(156);
        root->addWidget(pages_);
        const auto page = [this] {
            auto *panel = new QWidget;
            auto *grid = new QGridLayout(panel);
            grid->setContentsMargins(0, 4, 0, 4);
            grid->setHorizontalSpacing(6);
            grid->setVerticalSpacing(6);
            pages_->addWidget(panel);
            return grid;
        };
        const auto choice = [this, caption](QGridLayout *grid, int r, const QString &key,
                                           const QString &name, const QStringList &items, bool editable) {
            auto *box = new QComboBox;
            box->setObjectName(prefix_ + name);
            box->setEditable(editable);
            box->addItems(items);
            box->setFixedHeight(22);
            box->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            grid->addWidget(caption(key), r, 0);
            grid->addWidget(box, r, 1, 1, r && name.startsWith("serial_") ? 2 : 1);
            fields_.insert(name, box);
            return box;
        };
        const auto edit = [this, caption](QGridLayout *grid, int r, const QString &key,
                                          const QString &name, const QString &initial) {
            auto *input = new QLineEdit(initial);
            input->setObjectName(prefix_ + name);
            input->setFixedHeight(24);
            grid->addWidget(caption(key), r, 0);
            grid->addWidget(input, r, 1);
            edits_.insert(name, input);
            return input;
        };

        auto *serial = page();
        port_ = choice(serial, 0, "bg_port", "serial_port", {}, false);
        scan_ = new QPushButton("⟳");
        scan_->setObjectName("BgScanBtn");
        scan_->setFixedSize(30, 26);
        serial->addWidget(scan_, 0, 2);
        const QStringList speeds{"1200", "2400", "4800", "9600", "19200", "38400", "57600",
                                 "115200", "230400", "256000", "460800", "500000", "512000",
                                 "600000", "750000", "921600", "1000000", "1500000", "2000000"};
        choice(serial, 1, "bg_baud", "serial_baud", speeds, true)->setCurrentText("115200");
        choice(serial, 2, "bg_databits", "serial_databits", {"5", "6", "7", "8"}, false)->setCurrentText("8");
        choice(serial, 3, "bg_parity", "serial_parity", {"None", "Even", "Odd", "Mark", "Space"}, false);
        choice(serial, 4, "bg_stopbits", "serial_stopbits", {"1", "1.5", "2"}, false);
        auto *client = page();
        edit(client, 0, "bg_remote_ip", "tc_remote_ip", "127.0.0.1");
        edit(client, 1, "bg_remote_port", "tc_remote_port", "8888");
        auto *server = page();
        const QStringList ips{"0.0.0.0", "127.0.0.1"};
        choice(server, 0, "bg_local_ip", "ts_local_ip", ips, true);
        edit(server, 1, "bg_local_port", "ts_local_port", "8888");
        auto *udp = page();
        choice(udp, 0, "bg_local_ip", "udp_local_ip", ips, true);
        edit(udp, 1, "bg_local_port", "udp_local_port", "9999");
        remote_ = new RemoteSwitch;
        remote_->setObjectName(prefix_ + "udp_spec_remote");
        udp->addWidget(caption("bg_spec_remote"), 2, 0);
        udp->addWidget(remote_, 2, 1, Qt::AlignLeft | Qt::AlignVCenter);
        auto *address = edit(udp, 3, "bg_remote_ip", "udp_remote_ip", "127.0.0.1");
        auto *port = edit(udp, 4, "bg_remote_port", "udp_remote_port", "0");
        for (auto *input : {address, port}) {
            input->setEnabled(false);
            connect(remote_, &QAbstractButton::toggled, input, &QWidget::setEnabled);
        }
        connect(type_, &QComboBox::currentIndexChanged, pages_, &QStackedWidget::setCurrentIndex);
        auto *actions = row(8);
        status_ = new QLabel;
        status_->setObjectName("BgStatus");
        actions->addWidget(status_, 1);
        open_ = new QPushButton;
        open_->setObjectName("BgToggleBtn");
        open_->setFixedHeight(25);
        actions->addWidget(open_);
        auto *totals = row(12);
        rx_ = new QLabel("RX: 0");
        tx_ = new QLabel("TX: 0");
        for (auto *label : {rx_, tx_}) {
            label->setObjectName("BgStat");
            label->setFixedHeight(10);
            totals->addWidget(label);
        }
        totals->addStretch();
        root->addStretch();
        connect(scan_, &QPushButton::clicked, this, &BridgePanel::scan);
        connect(open_, &QPushButton::clicked, this, [this] {
            if (engine_.side(index_).link)
                engine_.close(index_);
            else
                engine_.open(index_, parameters());
        });
    }

    /**
     * load() - 导入单侧的连接草稿，不自动打开
     * @settings: 当前配置
     */
    void load(QSettings &settings)
    {
        type_->setCurrentIndex(qBound(0, settings.value(prefix_ + "type", 0).toInt(), 3));
        for (auto it = fields_.cbegin(); it != fields_.cend(); ++it) {
            auto *box = it.value();
            const auto value = settings.value(prefix_ + it.key(), box->currentText()).toString();
            if (box == port_) {
                if (!value.isEmpty() && box->findData(value) < 0)
                    box->addItem(value, value);
                box->setCurrentIndex(box->findData(value));
            } else {
                box->setCurrentText(value);
            }
        }
        for (auto it = edits_.cbegin(); it != edits_.cend(); ++it)
            it.value()->setText(settings.value(prefix_ + it.key(), it.value()->text()).toString());
        remote_->setChecked(settings.value(remote_->objectName(), false).toBool());
        scan();
    }

    /**
     * save() - 保存所有协议页当前字段
     * @settings: 由主窗持有的配置
     */
    void save(QSettings &settings) const
    {
        settings.setValue(type_->objectName(), type_->currentIndex());
        for (auto it = fields_.cbegin(); it != fields_.cend(); ++it)
            settings.setValue(prefix_ + it.key(), it.value() == port_ ? port_->currentData().toString()
                                                                      : it.value()->currentText());
        for (auto it = edits_.cbegin(); it != edits_.cend(); ++it)
            settings.setValue(prefix_ + it.key(), it.value()->text());
        settings.setValue(remote_->objectName(), remote_->isChecked());
    }

    /**
     * sync() - 同步端点连接、取消、断开及桥接运行时禁用状态
     */
    void sync()
    {
        const auto &side = engine_.side(index_);
        const bool pending = side.link && !side.opened;
        open_->setText(trKey(side.opened ? "bg_close" : pending ? "bg_cancel" : "bg_open"));
        status_->setText(trKey(side.opened ? "bg_connected" : pending ? "bg_connecting" : "bg_disconnected"));
        open_->setProperty("state", side.opened ? "open" : "");
        open_->style()->unpolish(open_);
        open_->style()->polish(open_);
        open_->setEnabled(!engine_.running());
        type_->setEnabled(!side.link);
        pages_->setEnabled(!side.link);
        scan_->setToolTip(tipHtml(trKey("bg_refresh_ports")));
        remote_->update();
    }

    /**
     * stats() - 显示引擎累计的字节数
     */
    void stats()
    {
        const auto &side = engine_.side(index_);
        rx_->setText("RX: " + QLocale(QLocale::English).toString(side.rx));
        tx_->setText("TX: " + QLocale(QLocale::English).toString(side.tx));
    }

private:
    /**
     * scan() - 刷新本机 IP 并枚举端口，保留用户手填地址
     */
    void scan()
    {
        QStringList ips{"0.0.0.0", "127.0.0.1"};
        if (!qEnvironmentVariableIntValue("COMMTOOL_TEST_NO_PORTS"))
            for (const auto &address : QNetworkInterface::allAddresses())
                if (address.protocol() == QAbstractSocket::IPv4Protocol && !ips.contains(address.toString()))
                    ips.append(address.toString());
        for (const auto key : {"ts_local_ip", "udp_local_ip"}) {
            auto *box = fields_.value(key);
            const auto previous = box->currentText();
            const QSignalBlocker guard(box);
            box->clear();
            box->addItems(ips);
            box->setCurrentText(previous);
        }
        if (qEnvironmentVariableIntValue("COMMTOOL_SIMULATE_SERIAL")) {
            port_->clear();
            port_->addItem("loop://", "loop://");
            return;
        }
        if (qEnvironmentVariableIntValue("COMMTOOL_TEST_NO_PORTS"))
            return;
        if (scanning_)
            return;
        scanning_ = true;
        using Ports = QList<QPair<QString, QString>>;
        auto *watcher = new QFutureWatcher<Ports>(this);
        connect(watcher, &QFutureWatcher<Ports>::finished, this, [this, watcher] {
            scanning_ = false;
            const auto previous = port_->currentData().toString();
            if (!engine_.side(index_).link) {
                port_->clear();
                const auto ports = watcher->result();
                for (const auto &item : ports)
                    port_->addItem(item.second, item.first);
                selectValue(port_, previous);
            }
            watcher->deleteLater();
        });
        watcher->setFuture(QtConcurrent::run([] {
            Ports ports;
            for (const auto &port : QSerialPortInfo::availablePorts()) {
                const auto name = port.portName();
                const auto label = port.description().isEmpty() ? name : name + " (" + port.description() + ')';
                ports.append({name, label});
            }
            return ports;
        }));
    }

    /**
     * parameters() - 将当前页字段转换为 Link 参数
     *
     * Return: 自持有的连接快照。
     */
    QVariantMap parameters() const
    {
        QVariantMap cfg{{"net_proto", type_->currentText()}};
        if (type_->currentIndex() == 0) {
            cfg["ser_port"] = port_->currentData();
            for (const auto &field : QStringList{"baud", "databits", "parity", "stopbits"})
                cfg["ser_" + field] = fields_["serial_" + field]->currentText();
            cfg["ser_flow"] = "None";
        } else {
            const bool client = type_->currentIndex() == 1, udp = type_->currentIndex() == 3;
            const auto key = udp ? QString("udp_") : client ? QString("tc_") : QString("ts_");
            if (!client) {
                cfg["net_local_ip"] = fields_[key + "local_ip"]->currentText();
                cfg["net_local_port"] = edits_[key + "local_port"]->text();
            }
            if (client || udp) {
                cfg["net_use_remote"] = remote_->isChecked();
                cfg["net_remote_ip"] = edits_[key + "remote_ip"]->text();
                cfg["net_remote_port"] = edits_[key + "remote_port"]->text();
            }
        }
        return cfg;
    }

    int index_;
    BridgeEngine &engine_;
    QString prefix_;
    QComboBox *type_, *port_;
    QStackedWidget *pages_;
    RemoteSwitch *remote_;
    QPushButton *scan_, *open_;
    QLabel *status_, *rx_, *tx_;
    QHash<QString, QComboBox *> fields_;
    QHash<QString, QLineEdit *> edits_;
    bool scanning_ = false;
};

BridgeTools::BridgeTools(QWidget *parent, QSettings &settings)
    : QDialog(parent, bridgeFlags), settings_(settings)
{
    setObjectName("BridgeDialog");
    setMinimumSize(820, 560);
    resize(860, 600);
    connect(&engine_, &BridgeEngine::stateChanged, this, [this] {
        for (int i = 0; i < 2; ++i) {
            const bool open = engine_.side(i).opened;
            if (opened_[i] != open) {
                opened_[i] = open;
                note(QString("Side %1: %2").arg(i ? "B" : "A", trKey(open ? "bg_connected" : "bg_disconnected")));
            }
        }
        sync();
        emit stateChanged();
    });
    connect(&engine_, &BridgeEngine::statistics, this, &BridgeTools::stats);
    connect(&engine_, &BridgeEngine::forwarded, this, &BridgeTools::log);
    connect(&engine_, &BridgeEngine::error, this, [this](int side, const QString &reason) {
        const auto text = trKey(reason == "err_no_port" ? "bg_need_port" : reason);
        note(QString("Side %1 error: %2").arg(side ? "B" : "A", text));
        emit notice(QString("Side %1: %2").arg(side ? "B" : "A", text), true);
    });
    connect(&engine_, &BridgeEngine::stopped, this, [this](const QString &reason) {
        tails_[0].clear();
        tails_[1].clear();
        note("Bridge stopped: " + reason);
        if (reason != "User stopped" && reason != "Dialog closed")
            emit notice(trKey("bg_stopped_reason").replace("{reason}", reason), false);
    });
}

void BridgeTools::showDialog()
{
    if (!output_)
        build();
    if (!isVisible())
        load();
    refresh();
    if (isMinimized())
        showNormal();
    else
        show();
    output_->setFocus(Qt::OtherFocusReason);
    raise();
    activateWindow();
}

bool BridgeTools::running() const
{
    return engine_.running();
}

void BridgeTools::stopAll()
{
    engine_.stop("Dialog closed");
    engine_.close(0);
    engine_.close(1);
    hide();
}

/**
 * hideEvent() - 关闭或按 Escape 均结束桥接，不保留隐藏连接
 * @event: Qt 隐藏事件
 */
void BridgeTools::hideEvent(QHideEvent *event)
{
    /* 系统最小化也会发来隐藏事件，此时窗口仍处于打开状态。 */
    if (!event->spontaneous()) {
        engine_.stop("Dialog closed");
        engine_.close(0);
        engine_.close(1);
        if (output_)
            save();
    }
    QDialog::hideEvent(event);
}

/**
 * build() - 构造分栏、方向统计、网关和转发日志
 */
void BridgeTools::build()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(6);
    auto *splitter = new QSplitter;
    splitter->setObjectName("BgPanelsSplitter");
    for (int i = 0; i < 2; ++i) {
        side_[i] = new BridgePanel(i, engine_);
        splitter->addWidget(side_[i]);
        splitter->setStretchFactor(i, 1);
    }
    root->addWidget(splitter, 1);
    const auto row = [root](int spacing) {
        auto *line = new QHBoxLayout;
        line->setSpacing(spacing);
        root->addLayout(line);
        return line;
    };
    auto *controls = row(10);
    for (int i = 0; i < 2; ++i) {
        total_[i] = new QLabel(i ? "B→A: 0 B" : "A→B: 0 B");
        total_[i]->setObjectName("BgCount");
        controls->addWidget(total_[i]);
    }
    controls->addStretch();
    state_ = new QLabel;
    state_->setObjectName("BgBridgeStatus");
    controls->addWidget(state_);
    gateway_ = new QCheckBox;
    gateway_->setObjectName("BgGwCheck");
    controls->addWidget(gateway_);
    start_ = command("bg_start", "DialogPrimaryBtn");
    stop_ = command("bg_stop", "DialogDangerBtn");
    for (auto *button : {start_, stop_}) {
        button->setFixedHeight(28);
        controls->addWidget(button);
    }
    help_ = new QPushButton("?");
    help_->setFixedSize(24, 24);
    help_->setObjectName("ArHelpBtn");
    help_->setCursor(Qt::PointingHandCursor);
    controls->addWidget(help_);
    auto *options = row(8);
    timeoutLabel_ = textLabel("bg_gw_timeout", "BgStat");
    options->addWidget(timeoutLabel_);
    timeout_ = new QLineEdit;
    timeout_->setFixedWidth(52);
    timeout_->setAlignment(Qt::AlignCenter);
    options->addWidget(timeout_);
    mapLabel_ = textLabel("bg_gw_unit_map", "BgStat");
    options->addWidget(mapLabel_);
    map_ = new QLineEdit;
    map_->setMinimumWidth(120);
    options->addWidget(map_, 1);
    for (auto *input : {timeout_, map_}) {
        input->setObjectName("BgGwField");
        input->setFixedHeight(22);
    }
    auto *title = textLabel("bg_log_title", "TbSection");
    title->setFixedHeight(15);
    root->addWidget(title);
    auto *tools = row(8);
    logging_ = new QCheckBox;
    hex_ = new QCheckBox;
    logging_->setObjectName("bg_log_enable");
    hex_->setObjectName("bg_log_hex");
    for (auto *box : {logging_, hex_}) {
        tools->addWidget(box);
        connect(box, &QCheckBox::toggled, this, [this] {
            tails_[0].clear();
            tails_[1].clear();
        });
    }
    auto *clear = command("bg_log_clear", "PlotGhostBtn");
    clear->setFixedHeight(25);
    tools->addWidget(clear);
    tools->addStretch();
    tools->addWidget(textLabel("bg_max_lines", ""));
    maxLines_ = new QLineEdit;
    maxLines_->setObjectName("BgMaxLines");
    maxLines_->setFixedSize(50, 22);
    tools->addWidget(maxLines_);
    output_ = new QPlainTextEdit;
    output_->setReadOnly(true);
    output_->setObjectName("BgLogText");
    root->addWidget(output_, 1);
    connect(start_, &QPushButton::clicked, this, &BridgeTools::start);
    connect(stop_, &QPushButton::clicked, this, [this] { engine_.stop("User stopped"); });
    connect(gateway_, &QCheckBox::toggled, this, &BridgeTools::sync);
    connect(help_, &QPushButton::clicked, this, &BridgeTools::help);
    connect(clear, &QPushButton::clicked, output_, &QPlainTextEdit::clear);
    connect(maxLines_, &QLineEdit::editingFinished, this, &BridgeTools::limit);
    for (auto *button : findChildren<QPushButton *>())
        button->setAutoDefault(false);
}

/**
 * start() - 校验映射和两端状态，成功后冻结参数
 */
void BridgeTools::start()
{
    const double seconds = timeoutSeconds(timeout_->text());
    const auto error = engine_.start(gateway_->isChecked(), map_->text(), qRound(1000 * seconds));
    if (!error.isEmpty()) {
        emit notice(trKey(error).replace("{side}", engine_.waiting()), true);
        return;
    }
    timeout_->setText(timeoutText(seconds));
    note("Bridge started");
}

/**
 * sync() - 同步面板和启动停止按钮，根据桥接状态启用网关选项
 */
void BridgeTools::sync()
{
    const bool active = running();
    for (auto *panel : side_)
        panel->sync();
    start_->setVisible(!active);
    stop_->setVisible(active);
    gateway_->setEnabled(!active);
    const bool edit = !active && gateway_->isChecked();
    timeout_->setEnabled(edit);
    map_->setEnabled(edit);
    timeoutLabel_->setEnabled(edit);
    mapLabel_->setEnabled(edit);
    state_->setText(trKey(active ? "bg_bridging" : "bg_stopped_status"));
}

/**
 * stats() - 以实际发送端的累计量和速率更新方向统计
 */
void BridgeTools::stats()
{
    for (int i = 0; i < 2; ++i) {
        side_[i]->stats();
        const auto &to = engine_.side(1 - i);
        total_[i]->setText(QString("%1: %2 (%3/s)").arg(i ? "B→A" : "A→B", byteText(to.tx), byteText(to.rate)));
    }
}

/**
 * note() - 追加桥接状态和错误的时间记录
 * @message: 单条状态文本
 */
void BridgeTools::note(const QString &message)
{
    output_->appendPlainText(QTime::currentTime().toString("[HH:mm:ss] ") + message);
}

/**
 * log() - 按方向独立解码成功转发的数据，每条最多预览 4096 字节
 * @from: 0 为 A 至 B，1 为 B 至 A
 * @data: 转换后的实际发送帧
 */
void BridgeTools::log(int from, const QByteArray &data)
{
    if (!logging_->isChecked())
        return;
    const auto bytes = data.left(4096);
    const auto omitted = data.size() - bytes.size();
    QString text;
    if (hex_->isChecked())
        text = QString::fromLatin1(bytes.toHex(' ').toUpper());
    else {
        text = omitted ? QString::fromUtf8(bytes) : ReceiveFormat::decode(bytes, "utf-8", tails_[from]);
        if (omitted)
            tails_[from].clear();
        text.replace("\r", "\\r").replace("\n", "\\n");
    }
    if (omitted)
        text += QString(" … (+%1 bytes)").arg(omitted);
    output_->appendPlainText(QTime::currentTime().toString("[HH:mm:ss.zzz] ") + (from ? "B→A: " : "A→B: ") + text);
}

/**
 * limit() - 将日志行数限制到 1 至 100000，错误输入取 5000
 */
void BridgeTools::limit()
{
    bool ok;
    const auto value = maxLines_->text().toInt(&ok);
    const int lines = ok ? qBound(1, value, 100000) : 5000;
    maxLines_->setText(QString::number(lines));
    output_->setMaximumBlockCount(lines);
}

/**
 * load() - 恢复窗口和双侧参数，不启动连接
 */
void BridgeTools::load()
{
    for (auto *panel : side_)
        panel->load(settings_);
    logging_->setChecked(settings_.value("bridge/log_enabled", false).toBool());
    hex_->setChecked(settings_.value("bridge/log_hex", true).toBool());
    maxLines_->setText(settings_.value("bridge/log_max_lines", 5000).toString());
    limit();
    gateway_->setChecked(settings_.value("bridge/modbus_gw", false).toBool());
    timeout_->setText(timeoutText(timeoutSeconds(settings_.value("bridge/gw_timeout_s").toString())));
    map_->setText(settings_.value("bridge/gw_unit_map").toString());
    const auto geometry = settings_.value("bridge/geometry").toByteArray();
    if (!geometry.isEmpty())
        restoreGeometry(geometry);
}

/**
 * save() - 按原有键保存两侧草稿和显示选项
 */
void BridgeTools::save()
{
    limit();
    for (auto *panel : side_)
        panel->save(settings_);
    settings_.setValue("bridge/log_enabled", logging_->isChecked());
    settings_.setValue("bridge/log_hex", hex_->isChecked());
    settings_.setValue("bridge/log_max_lines", maxLines_->text().toInt());
    settings_.setValue("bridge/modbus_gw", gateway_->isChecked());
    settings_.setValue("bridge/gw_timeout_s", timeoutText(timeoutSeconds(timeout_->text())));
    settings_.setValue("bridge/gw_unit_map", map_->text().trimmed());
    settings_.setValue("bridge/geometry", saveGeometry());
}

/**
 * help() - 显示可滚动可复制的原版桥接说明
 */
void BridgeTools::help()
{
    QDialog dialog(this, bridgeFlags);
    dialog.setWindowTitle(trKey("bg_title"));
    dialog.resize(560, 380);
    auto *root = new QVBoxLayout(&dialog);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(8);
    auto *label = new QLabel(trKey("bg_help"));
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setAlignment(Qt::AlignTop);
    auto *scroll = new QScrollArea;
    scroll->setWidget(label);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    root->addWidget(scroll, 1);
    auto *close = new QPushButton(uiLanguage() == "zh" ? "关闭" : uiLanguage() == "zh_tw" ? "關閉" : "Close");
    close->setObjectName("PlotGhostBtn");
    connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    root->addWidget(close, 0, Qt::AlignRight);
    dialog.setStyleSheet(QStringLiteral(R"(
        QDialog { background-color:%1; }
        QLabel { background:transparent; color:%2; font-size:12px; }
        QScrollArea { background:transparent; border:1px solid %3; border-radius:6px; }
        QScrollArea > QWidget > QWidget {background:transparent;}
        QPushButton#PlotGhostBtn { background:%4; color:%2; border:0; border-radius:8px;
                                    padding:6px 16px; font-size:12px; }
        QPushButton#PlotGhostBtn:hover { background:%5; }
    )").arg(uiColor("window_bg"), uiColor("text"), uiColor("separator"), uiColor("ghost_bg"), uiColor("ghost_hover")));
    dialog.exec();
}

void BridgeTools::refresh()
{
    if (!output_)
        return;
    setWindowTitle(trKey("bg_title"));
    for (auto *label : findChildren<QLabel *>()) {
        const auto key = label->property("ui_key").toString();
        if (!key.isEmpty())
            label->setText(trKey(key));
    }
    for (auto *button : findChildren<QPushButton *>()) {
        const auto key = button->property("ui_key").toString();
        if (!key.isEmpty())
            button->setText(trKey(key));
    }
    gateway_->setText(trKey("bg_modbus_gw"));
    gateway_->setToolTip(tipHtml(trKey("bg_modbus_gw_tip")));
    timeout_->setToolTip(tipHtml(trKey("bg_gw_timeout_tip")));
    map_->setToolTip(tipHtml(trKey("bg_gw_unit_map_tip")));
    map_->setPlaceholderText(trKey("bg_gw_unit_map_ph"));
    logging_->setText(trKey("bg_log_enable"));
    hex_->setText(trKey("bg_log_hex"));
    help_->setToolTip(tipHtml(trKey("bg_help")));

    auto extra = QStringLiteral(R"(
        QLabel#BgSideLabel {font-size:12px; font-weight:bold; color:[text];}
        QLabel#BgStatus {font-size:11px; color:[text];}
        QLabel#BgCount {font-size:11px; color:[text_sec]; font-family:monospace;}
        QLabel#BgBridgeStatus {font-size:11px; color:[accent]; font-weight:600;}
        QLabel#BgStat {font-size:10px; color:[text_sec]; font-family:monospace;}
        QPushButton#ArHelpBtn {background-color:[ghost_bg]; color:[text_sec]; border:0px;
            border-radius:12px; font-size:14px; font-weight:600;}
        QPushButton#ArHelpBtn:hover {background-color:[ghost_hover]; color:[text];}
        QPushButton#BgToggleBtn {background-color:[accent]; color:white; border:0px;
            border-radius:9px; font-size:12px; font-weight:600; padding:5px 18px;}
        QPushButton#BgToggleBtn:hover {background-color:[accent_hover];}
        QPushButton#BgToggleBtn:pressed {background-color:[accent_pressed];}
        QPushButton#BgToggleBtn[state="open"] {background-color:[danger];}
        QPushButton#BgToggleBtn[state="open"]:hover {background-color:[danger_hover];}
        QPushButton#BgScanBtn {background-color:[ghost_bg]; color:[text_sec]; border:0px;
            border-radius:8px; font-size:13px;}
        QPushButton#BgScanBtn:hover {background-color:[ghost_hover]; color:[accent];}
        QPushButton#DialogPrimaryBtn, QPushButton#DialogDangerBtn {background-color:[accent]; color:white;
            border:0px; border-radius:9px; font-size:13px; font-weight:600; padding:6px 14px;}
        QPushButton#DialogPrimaryBtn:hover {background-color:[accent_hover];}
        QPushButton#DialogPrimaryBtn:pressed {background-color:[accent_pressed];}
        QPushButton#DialogDangerBtn {background-color:[danger];}
        QPushButton#DialogDangerBtn:hover {background-color:[danger_hover];}
        QFrame#BgSideFrame {background-color:[card_bg]; border:1px solid [separator]; border-radius:6px;}
        QPlainTextEdit#BgLogText {background-color:[input_bg]; color:[text]; border:1px solid [separator];
            border-radius:4px; font-family:monospace; font-size:11px;}
        QLineEdit#BgMaxLines, QLineEdit#BgGwField {background-color:[input_bg]; color:[text];
            border:1px solid [separator]; border-radius:3px; padding:2px 4px; font-family:monospace; font-size:11px;}
    )");
    for (const auto &key : QStringList{"text", "text_sec", "accent", "ghost_bg", "ghost_hover",
                                       "accent_hover", "accent_pressed", "danger", "danger_hover",
                                       "card_bg", "separator", "input_bg"})
        extra.replace("[" + key + "]", uiColor(key));
    extra.replace("font-family:monospace", "font-family:'" + monoFont(10).family() + "'");
    const auto style = uiColor("dialog_style") + extra;
    if (style != styleSheet())
        setStyleSheet(style);
    appearance().styleCombos(this);
    sync();
}
