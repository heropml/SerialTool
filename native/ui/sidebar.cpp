/*
 * sidebar.cpp - 三卡布局、按连接类型切换字段和可停靠侧栏。
 *
 * 控件和动画在 GUI 线程运行。连接生命周期与实际收发由会话管理。
 */
#include "ui/sidebar.h"

#include "ui/card_shadow.h"
#include "ui/connection_presets.h"
#include "ui/resources.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCompleter>
#include <QCursor>
#include <QFrame>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QHideEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QNetworkInterface>
#include <QPainter>
#include <QPropertyAnimation>
#include <QScrollArea>
#include <QSerialPortInfo>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedLayout>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace {

constexpr int stripWidth = 22;
constexpr int fieldWidth = 90;
constexpr int translationRole = Qt::UserRole + 1;

/* 滑块位置由动画插值。阻塞信号的会话恢复仍须按实际 checked 状态绘制。 */
class Toggle final : public QAbstractButton
{
public:
    /**
     * Toggle() - 设置固定尺寸并连接滑块动画
     * @name: 该开关的自动化测试标识
     * @checked: 初始开关值
     */
    explicit Toggle(const QString &name, bool checked = false)
    {
        setObjectName(name);
        setFixedSize(40, 24);
        setLayoutDirection(Qt::LeftToRight);
        setCheckable(true);
        setChecked(checked);
        setCursor(Qt::PointingHandCursor);
        animation_.setDuration(160);
        animation_.setEasingCurve(QEasingCurve::OutCubic);
        connect(&animation_, &QVariantAnimation::valueChanged, this, [this] { update(); });
        connect(this, &QAbstractButton::toggled, this, [this](bool on) {
            const int start = animation_.state() == QAbstractAnimation::Running
                    ? animation_.currentValue().toInt() : (on ? 2 : 18);
            animation_.stop();
            if (isVisible()) {
                animation_.setStartValue(start);
                animation_.setEndValue(on ? 18 : 2);
                animation_.start();
            }
        });
    }

private:
    /**
     * paintEvent() - 使用当前配色绘制开关轨道和带投影的旋钮
     * @event: Qt 传入的重绘事件
     */
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event)
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        if (!isEnabled())
            p.setOpacity(0.35);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(uiColor(isChecked() ? "accent" : "separator")));
        p.drawRoundedRect(0, 0, 40, 24, 12, 12);
        int x = isChecked() ? 18 : 2;
        if (animation_.state() == QAbstractAnimation::Running && animation_.endValue().toInt() == x)
            x = animation_.currentValue().toInt();
        p.setBrush(QColor(0, 0, 0, 40));
        p.drawEllipse(x, 3, 20, 20);
        p.setBrush(Qt::white);
        p.drawEllipse(x, 2, 20, 20);
    }

    QVariantAnimation animation_;
};

class Choice final : public QComboBox
{
public:
    /**
     * Choice() - 创建滚轮保护的下拉框
     * @name: 用于界面自动化的稳定标识
     * @values: 不需要翻译的选项，原值同时保存为用户数据
     * @editable: 是否接受手动输入
     */
    explicit Choice(const QString &name, const QStringList &values = {}, bool editable = false)
    {
        setObjectName(name);
        setEditable(editable);
        /*
         * 主窗 QSS 使用 16 像素内容区、上下各 2 像素留白和 1 像素边框。
         * Qt 6 在部分平台对有选项的组合框还会额外增加一像素高度。
         */
        setFixedHeight(22);
        for (const auto &v : values)
            addItem(v, v);
    }

    /**
     * addKey() - 增加切换语言时随之更新的选项
     * @key: 翻译表键
     * @data: 不随语言更改的值
     */
    void addKey(const QString &key, const QString &data = {})
    {
        addItem(trKey(key), data);
        setItemData(count() - 1, key, translationRole);
    }

private:
    /**
     * wheelEvent() - 忽略下拉框本体接收的滚轮事件以防误改选项
     * @event: Qt 传入的滚轮事件，弹出列表单独处理其滚轮输入
     */
    void wheelEvent(QWheelEvent *event) override
    {
        event->ignore();
    }
};

class Milliseconds final : public QLineEdit
{
public:
    /**
     * Milliseconds() - 在可编辑数值右侧显示固定单位
     * @name: 控件标识
     * @value: 初始时间，单位为毫秒
     */
    Milliseconds(const QString &name, int value) : QLineEdit(QString::number(value))
    {
        setObjectName(name);
        setAlignment(Qt::AlignRight);
        unit_ = new QLabel("ms", this);
        unit_->setFont(uiFont(11));
        unit_->setProperty("theme_color_role", "secondary");
        unit_->setAttribute(Qt::WA_TransparentForMouseEvents);
        unit_->adjustSize();
        setTextMargins(0, 0, unit_->width() + 8, 0);
    }

private:
    /**
     * resizeEvent() - 重新对齐右侧的毫秒单位
     * @event: Qt 尺寸变化事件
     */
    void resizeEvent(QResizeEvent *event) override
    {
        QLineEdit::resizeEvent(event);
        unit_->move(width() - unit_->width() - 7, (height() - unit_->height()) / 2);
    }

    QLabel *unit_;
};

class Strip final : public QWidget
{
    /**
     * paintEvent() - 绘制贴在终端左缘的纵向设置标签
     * @event: Qt 重绘事件
     */
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event)
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(QColor(uiColor("separator")), 1));
        p.setBrush(QColor(uiColor(underMouse() ? "ghost_hover" : "card_bg")));
        p.drawRoundedRect(QRectF(2.5, 0.5, width() - 5, height() - 1), 5, 5);
        p.setPen(QColor(uiColor("text_sec")));
        p.setFont(uiFont(10));
        p.translate(0, height());
        p.rotate(-90);
        p.drawText(QRect(0, 0, height() - 10, width()),
                   Qt::AlignRight | Qt::AlignVCenter, trKey("sidebar_tab"));
    }
};

/**
 * pinIcon() - 绘制图钉
 * @pinned: 固定时显示竖直图钉，否则旋转九十度
 *
 * Return: 自持有像素数据的 14 逻辑像素图标。
 */
QIcon pinIcon(bool pinned)
{
    QPixmap pix(28, 28);
    pix.setDevicePixelRatio(2);
    pix.fill(Qt::transparent);
    QPainter p(&pix);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(uiColor("text_sec")), 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.translate(7, 7);
    if (!pinned)
        p.rotate(90);
    p.drawLine(QLineF(-3.2, -4.2, 3.2, -4.2));
    p.drawLine(QLineF(-2.2, -4.2, -2.2, 0.6));
    p.drawLine(QLineF(2.2, -4.2, 2.2, 0.6));
    p.drawLine(QLineF(-4.0, 0.6, 4.0, 0.6));
    p.drawLine(QLineF(0.0, 0.6, 0.0, 4.6));
    p.end();
    return QIcon(pix);
}

/**
 * makeLabel() - 创建可自动切换文字和颜色的设置项标签
 * @key: 翻译键
 * @heading: 使用加粗的卡片标题样式
 *
 * Return: 由调用者放入布局托管的新标签。
 */
QLabel *makeLabel(const QString &key, bool heading = false)
{
    auto *label = new QLabel(trKey(key));
    label->setFont(uiFont(heading ? 12 : 11, heading));
    label->setProperty("tr_text", key);
    label->setProperty("theme_color_role", heading ? "primary" : "secondary");
    label->setProperty("tr_tooltip", key + "_tip");
    return label;
}

/**
 * button() - 创建带样式名称和翻译键的按钮
 * @styleName: 原版 QSS 中的对象名称
 * @key: 翻译键，纯图标按钮可留空
 *
 * Return: 由调用者加入布局托管的新按钮。
 */
QPushButton *button(const QString &styleName, const QString &key = {})
{
    auto *b = new QPushButton;
    b->setObjectName(styleName);
    if (!key.isEmpty()) {
        b->setText(trKey(key));
        b->setProperty("tr_text", key);
        b->setProperty("tr_tooltip", key + "_tip");
    }
    return b;
}

/**
 * addCard() - 创建侧栏卡片，保留原版边距、行距和阴影
 * @host: 侧栏的垂直布局
 * @stretch: 卡片获得剩余高度的伸缩因子
 *
 * Return: 归卡片所有的内容布局。
 */
QVBoxLayout *addCard(QVBoxLayout *host, int stretch = 0)
{
    auto *frame = new QFrame;
    frame->setObjectName("Card");
    frame->setGraphicsEffect(new CardShadow(frame));
    auto *card = new QVBoxLayout(frame);
    card->setContentsMargins(14, 10, 14, 10);
    card->setSpacing(6);
    host->addWidget(frame, stretch);
    return card;
}

/**
 * rowLayout() - 创建不额外占用边距的水平字段布局
 * @spacing: 控件之间的逻辑像素间距
 *
 * Return: 新容器拥有的布局，调用者负责将容器加入上层布局。
 */
QHBoxLayout *rowLayout(int spacing = 6)
{
    auto *row = new QHBoxLayout(new QWidget);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(spacing);
    return row;
}

/**
 * optionsGrid() - 创建标签、开关、值三列设置布局
 * @frame: 已有的容器，空指针时稍后通过父布局管理
 *
 * Return: 归传入容器或上层卡片所有的网格布局。
 */
QGridLayout *optionsGrid(QWidget *frame = nullptr)
{
    auto *grid = frame ? new QGridLayout(frame) : new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setColumnStretch(0, 1);
    grid->setColumnMinimumWidth(1, fieldWidth);
    grid->setColumnMinimumWidth(2, fieldWidth);
    grid->setSpacing(6);
    return grid;
}

/**
 * option() - 在设置网格中增加一行
 * @grid: 接收控件的布局
 * @row: 从零开始的行号
 * @key: 标签翻译键
 * @control: 主控件，仅有输入框时传空指针
 * @field: 右侧附加输入框，未提供时主控件占最右列
 */
void option(QGridLayout *grid, int row, const QString &key,
            QWidget *control, QWidget *field = nullptr)
{
    grid->addWidget(makeLabel(key), row, 0);
    if (control)
        grid->addWidget(control, row, field ? 1 : 2, Qt::AlignRight);
    if (field) {
        field->setFixedWidth(fieldWidth);
        grid->addWidget(field, row, 2, Qt::AlignRight);
    }
}

/**
 * section() - 加入折叠标题和正文
 * @card: 外层内容布局
 * @name: 标题的控件标识
 * @key: 标题翻译键
 * @body: 初始隐藏的正文，加入布局后由该卡片管理
 *
 * Return: 点击可控制正文显隐的标题按钮。
 */
QAbstractButton *section(QVBoxLayout *card, const QString &name,
                         const QString &key, QWidget *body)
{
    auto *box = new QVBoxLayout;
    box->setSpacing(4);
    auto *toggle = new QPushButton;
    toggle->setObjectName(name);
    toggle->setProperty("section_key", key);
    toggle->setFont(uiFont(11));
    toggle->setCheckable(true);
    toggle->setFlat(true);
    toggle->setCursor(Qt::PointingHandCursor);
    body->hide();
    QObject::connect(toggle, &QAbstractButton::toggled, body, [toggle, body, key](bool expanded) {
        toggle->setText((expanded ? QStringLiteral("▾ ") : QStringLiteral("▸ ")) + trKey(key));
        body->setVisible(expanded);
    });
    box->addWidget(toggle);
    box->addWidget(body);
    card->addLayout(box);
    return toggle;
}
} /* namespace */

QAbstractButton *SideBar::createToggle(const QString &name, bool checked)
{
    return new Toggle(name, checked);
}

SideBar::SideBar(QWidget *parent) : QWidget(parent)
{
    setObjectName("SidebarRow");
    setMinimumWidth(minWidth_);
    setMaximumWidth(380);

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->setSizeConstraint(QLayout::SetNoConstraint);
    scroll_ = new QScrollArea;
    scroll_->setWidgetResizable(true);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setObjectName("Sidebar");
    auto *host = new QWidget;
    host->setObjectName("SidebarHost");
    auto *cards = new QVBoxLayout(host);
    cards->setContentsMargins(0, 0, 0, 0);
    cards->setSpacing(10);
    buildConnection(addCard(cards));
    buildData(addCard(cards, 1));
    buildSend(addCard(cards));
    scroll_->setWidget(host);
    outer->addWidget(scroll_);

    strip_ = new Strip;
    strip_->setObjectName("SidebarStrip");
    strip_->setFixedWidth(stripWidth);
    strip_->setCursor(Qt::PointingHandCursor);
    strip_->installEventFilter(this);
    strip_->hide();
    outer->addWidget(strip_);

    flyout_ = new QFrame(this);
    flyout_->setObjectName("SidebarFlyout");
    flyout_->hide();
    auto *flyoutLayout = new QVBoxLayout(flyout_);
    flyoutLayout->setContentsMargins(0, 0, 0, 0);

    slide_ = new QPropertyAnimation(flyout_, "pos", this);
    slide_->setDuration(130);
    slide_->setEasingCurve(QEasingCurve::OutCubic);
    connect(slide_, &QPropertyAnimation::finished, this, [this] {
        if (closing_)
            flyout_->hide();
        closing_ = false;
    });
    openTimer_ = new QTimer(this);
    openTimer_->setSingleShot(true);
    openTimer_->setInterval(90);
    connect(openTimer_, &QTimer::timeout, this, &SideBar::showPanel);
    pollTimer_ = new QTimer(this);
    pollTimer_->setInterval(220);
    connect(pollTimer_, &QTimer::timeout, this, &SideBar::pollPanel);
    refresh();
    if (!qEnvironmentVariableIntValue("COMMTOOL_TEST_NO_PORTS")) {
        auto *scan = new QTimer(this);
        connect(scan, &QTimer::timeout, this, &SideBar::refreshPorts);
        scan->start(1500);
        QTimer::singleShot(0, this, &SideBar::refreshPorts);
    } else if (qEnvironmentVariable("COMMTOOL_SERIAL_BACKEND").trimmed().toLower() == "pyserial") {
        devices_.emplaceBack("loop://", "loop://");
        populatePorts({});
    }
}

/**
 * SideBar::buildConnection() - 构造连接设置和各协议独立的输入字段
 * @card: 侧栏第一张卡片拥有的布局
 */
void SideBar::buildConnection(QVBoxLayout *card)
{
    auto *title = rowLayout();
    title->addWidget(makeLabel("conn_settings", true));
    title->addStretch();
    pin_ = button("SidebarPinBtn");
    pin_->setFixedSize(20, 20);
    pin_->setIconSize(QSize(14, 14));
    pin_->setCursor(Qt::PointingHandCursor);
    pin_->setFocusPolicy(Qt::NoFocus);
    title->addWidget(pin_);
    connect(pin_, &QPushButton::clicked, this, [this] {
        QTimer::singleShot(0, this, [this] { setPinned(!pinned_); });
    });
    card->addWidget(title->parentWidget());

    auto row = [this, card](const QString &key, QWidget *field, const QStringList &types = {}) {
        auto *line = rowLayout();
        auto *label = makeLabel(key);
        label->setProperty("tr_fixedw", true);
        if (key == "vconn_loopback")
            label->setProperty("tr_tooltip", "vconn_tip");
        line->addWidget(label);
        line->addWidget(field, 1);
        if (auto *toggle = qobject_cast<QAbstractButton *>(field); toggle && toggle->isCheckable())
            line->addStretch();
        auto *wrapper = line->parentWidget();
        wrapper->setObjectName("row_" + key);
        wrapper->setProperty("types", types);
        card->addWidget(wrapper);
        if (!types.isEmpty())
            connectionRows_.append(wrapper);
        return wrapper;
    };

    auto *presetRow = rowLayout();
    auto *presets = new Choice("cb_conn_preset");
    presets_ = presets;
    presets->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    presets->setMinimumContentsLength(12);
    presets->addKey("cpreset_none");
    presetRow->addWidget(presets, 1);
    presetRow->addWidget(savePreset_ = button("GhostBtnSm", "cpreset_save_btn"));
    presetRow->addWidget(managePresets_ = button("GhostBtnSm", "cpreset_manage_btn"));
    presetRow_ = row("cpreset_label", presetRow->parentWidget());

    QStringList protocols{"Serial", "UDP", "UDP Multicast", "TCP Server", "TCP Client", "Virtual"};
#ifdef Q_OS_WIN
    protocols.append("BLE");
#endif
    protocols.append("RTT");
    cb_proto = new Choice("cb_proto", protocols);
    row("protocol_type", cb_proto);

    auto *portRow = rowLayout();
    ports_ = new Choice("cb_port");
    ports_->setMinimumWidth(100);
    ports_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    connect(ports_, &QComboBox::activated, this, [this] {
        restorePort_.clear();
        missingCount_ = 0;
        explicitEmpty_ = ports_->currentData().toString().isEmpty();
        emit fieldsEdited();
    });
    portRow->addWidget(ports_, 1);
    refreshButton_ = button("IconBtn");
    refreshButton_->setFixedSize(30, 26);
    connect(refreshButton_, &QPushButton::clicked, this, &SideBar::refreshPorts);
    portRow->addWidget(refreshButton_);
    row("port", portRow->parentWidget(), {"Serial"});

    auto *baud = new Choice("cb_baud",
        {"1200", "2400", "4800", "9600", "19200", "38400", "57600", "115200",
         "230400", "256000", "460800", "500000", "512000", "600000", "750000",
         "921600", "1000000", "1500000", "2000000"}, true);
    baud->setCurrentText("115200");
    row("baud_rate", baud, {"Serial"});
    auto *bits = new Choice("cb_databits", {"5", "6", "7", "8"});
    bits->setCurrentText("8");
    row("data_bits", bits, {"Serial"});
    auto *parity = new Choice("cb_parity", {"None", "Even", "Odd", "Mark", "Space"});
    auto *stop = new Choice("cb_stopbits", {"1", "1.5", "2"});
    auto *flow = new Choice("cb_flow", {"None", "RTS/CTS", "XON/XOFF"});
    row("parity", parity, {"Serial"});
    row("stop_bits", stop, {"Serial"});
    row("flow_control", flow, {"Serial"});
    choices_ = {{"ser_baud", baud}, {"ser_databits", bits}, {"ser_parity", parity},
                {"ser_stopbits", stop}, {"ser_flow", flow}};
    /* 仅在用户选定档位或提交手输波特率时申请在线改参。 */
    for (auto *box : std::as_const(choices_))
        connect(box, &QComboBox::activated, this, &SideBar::fieldsEdited);
    connect(baud->lineEdit(), &QLineEdit::editingFinished, this, &SideBar::fieldsEdited);

    QStringList localIps{"0.0.0.0"};
    for (const auto &addr : QNetworkInterface::allAddresses()) {
        if (addr.protocol() == QAbstractSocket::IPv4Protocol && !localIps.contains(addr.toString()))
            localIps.append(addr.toString());
    }
    const QStringList localTypes{"TCP Server", "UDP", "UDP Multicast"};
    auto *local = new Choice("cb_local_ip", localIps, true);
    local->setMinimumWidth(100);
    choices_.insert("net_local_ip", local);
    row("local_ip", local, localTypes);
    connect(local, &QComboBox::currentTextChanged, this, &SideBar::fieldsEdited);
    auto *group = new QLineEdit("239.0.0.1");
    group->setObjectName("ed_group");
    auto *localPort = new QLineEdit("8080");
    localPort->setObjectName("ed_local_port");
    row("group_addr", group, {"UDP Multicast"});
    row("local_port", localPort, localTypes);
    udpRemote_ = new Toggle("sw_udp_remote");
    row("use_remote", udpRemote_, {"UDP"});
    remoteIp_ = new QLineEdit;
    remoteIp_->setObjectName("ed_remote_ip");
    remotePort_ = new QLineEdit;
    remotePort_->setObjectName("ed_remote_port");
    row("remote_ip", remoteIp_, {"TCP Client", "UDP"});
    row("remote_port", remotePort_, {"TCP Client", "UDP"});
    edits_ = {{"net_remote_ip", remoteIp_}, {"net_remote_port", remotePort_},
              {"net_group_addr", group}, {"net_local_port", localPort}};
    for (auto *edit : std::as_const(edits_)) {
        edit->setFixedHeight(22);
        connect(edit, &QLineEdit::textEdited, this, &SideBar::fieldsEdited);
    }
    target_ = new Choice("cb_target");
    target_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    targetRow_ = row("target_client", target_, {"TCP Server"});
    connect(target_, &QComboBox::currentIndexChanged, this, [this] {
        emit targetChanged(target_->currentData().toString());
    });

    sw_vconn_loop = new Toggle("sw_vconn_loop");
    sw_vconn_loop->setProperty("tr_tooltip", "vconn_tip");
    row("vconn_loopback", sw_vconn_loop, {"Virtual"});

#ifdef Q_OS_WIN
    auto *scan = rowLayout();
    auto *scanButton = button("PrimaryBtn", "ble_scan");
    connect(scanButton, &QPushButton::clicked, this, [this] { emit hardwareRequested("ble_scan"); });
    scan->addWidget(scanButton);
    scan->addStretch();
    row("ble_scan", scan->parentWidget(), {"BLE"});
    auto *name = new QLineEdit;
    name->setReadOnly(true);
    row("ble_name", name, {"BLE"});
    auto *address = new QLineEdit;
    row("ble_address", address, {"BLE"});
    auto *bleProfile = new Choice("cb_ble_profile",
        {"FFF0", "FFE0", "Nordic UART", "Microchip UART", "Custom"});
    row("ble_profile", bleProfile, {"BLE"});
    auto *service = new QLineEdit("fff0");
    row("ble_service_uuid", service, {"BLE"});
    auto *writeRow = rowLayout();
    auto *write = new QLineEdit("fff2");
    auto *notify = new QLineEdit("fff1");
    writeRow->addWidget(write, 1);
    auto *swap = button("GhostBtnSm", "ble_swap");
    writeRow->addWidget(swap);
    row("ble_write_uuid", writeRow->parentWidget(), {"BLE"});
    row("ble_notify_uuid", notify, {"BLE"});
    auto *mode = new Choice("cb_ble_write_mode", {"Auto", "Write", "Write NR"});
    row("ble_write_mode", mode, {"BLE"});
    const QStringList profiles{"fff0", "ffe0", "nus", "microchip", "custom"};
    const QStringList modes{"auto", "write", "wwr"};
    for (int i = 0; i < profiles.size(); ++i)
        bleProfile->setItemData(i, profiles[i]);
    for (int i = 0; i < modes.size(); ++i)
        mode->setItemData(i, modes[i]);
    choices_.insert("ble_profile", bleProfile);
    choices_.insert("ble_write_mode", mode);
    edits_.insert("ble_address", address);
    edits_.insert("ble_name", name);
    edits_.insert("ble_service_uuid", service);
    edits_.insert("ble_write_uuid", write);
    edits_.insert("ble_notify_uuid", notify);
    connect(swap, &QPushButton::clicked, this, [write, notify, bleProfile] {
        const QString value = write->text();
        write->setText(notify->text());
        notify->setText(value);
        bleProfile->setCurrentIndex(bleProfile->findData("custom"));
    });
    connect(bleProfile, &QComboBox::currentIndexChanged, this, [service, write, notify](int i) {
        static const QList<QStringList> uuids{
            {"fff0", "fff2", "fff1"}, {"ffe0", "ffe1", "ffe1"},
            {"6e400001-b5a3-f393-e0a9-e50e24dcca9e", "6e400002-b5a3-f393-e0a9-e50e24dcca9e",
             "6e400003-b5a3-f393-e0a9-e50e24dcca9e"},
            {"49535343-fe7d-4ae5-8fa9-9fafd205e455", "49535343-8841-43f4-a8d4-ecbe34729bb3",
             "49535343-1e4d-4bd9-ba61-23c647249616"}
        };
        if (i >= 0 && i < uuids.size()) {
            service->setText(uuids[i][0]);
            write->setText(uuids[i][1]);
            notify->setText(uuids[i][2]);
        }
    });
#endif

    auto *devices = new Choice("cb_rtt_device",
        {"Cortex-M0", "Cortex-M3", "Cortex-M4", "Cortex-M7", "Cortex-M23", "Cortex-M33",
         "Cortex-M55", "nRF52840_xxAA", "nRF5340_xxAA_APP", "STM32F103C8", "STM32F407VG",
         "STM32H743VI", "STM32L432KC", "GD32F303CC", "AT32F403ACGT7"}, true);
    devices->setInsertPolicy(QComboBox::NoInsert);
    devices->setCurrentText({});
    devices->setMaxVisibleItems(20);
    devices->setProperty("tr_tooltip", "rtt_device_tip");
    devices->completer()->setCaseSensitivity(Qt::CaseInsensitive);
    devices->completer()->setFilterMode(Qt::MatchContains);
    auto *picker = button("GhostBtnSm");
    picker->setText("…");
    picker->setFixedWidth(28);
    picker->setProperty("tr_tooltip", "rtt_dev_pick_tip");
    connect(picker, &QPushButton::clicked, this, [this] { emit hardwareRequested("rtt_device"); });
    auto *deviceRow = rowLayout(4);
    deviceRow->addWidget(devices, 1);
    deviceRow->addWidget(picker);
    row("rtt_device", deviceRow->parentWidget(), {"RTT"});
    auto *probe = new Choice("cb_rtt_probe", {}, true);
    probe->addKey("rtt_probe_auto");
    probe->setInsertPolicy(QComboBox::NoInsert);
    row("rtt_probe", probe, {"RTT"});
    auto *iface = new Choice("cb_rtt_interface", {"SWD", "JTAG"});
    row("rtt_interface", iface, {"RTT"});
    probe->installEventFilter(this);
    probe->lineEdit()->installEventFilter(this);
    auto *speed = new Choice("cb_rtt_speed", {}, true);
    for (int khz : {5, 10, 20, 30, 50, 100, 200, 300, 400, 500, 600, 750, 900, 1000,
                    1200, 1334, 1600, 2000, 2667, 3200, 4000, 4800, 6000, 8000, 12000,
                    15000, 20000, 25000, 30000, 40000, 50000})
        speed->addItem(QString::number(khz) + " kHz", khz);
    speed->setCurrentText("4000 kHz");
    speed->setMaxVisibleItems(16);
    speed->setInsertPolicy(QComboBox::NoInsert);
    row("rtt_speed", speed, {"RTT"});
    auto *addr = new QLineEdit;
    addr->setProperty("tr_placeholder", "rtt_address_ph");
    row("rtt_address", addr, {"RTT"});
    auto *channel = new Choice("cb_rtt_channel");
    for (int i = 0; i < 16; ++i)
        channel->addItem(QString::number(i), i);
    row("rtt_channel", channel, {"RTT"});
    resetProbe_ = new Toggle("sw_rtt_reset");
    row("rtt_reset", resetProbe_, {"RTT"});
    connect(resetProbe_, &QAbstractButton::toggled, this, &SideBar::fieldsEdited);
    choices_.insert("rtt_device", devices);
    choices_.insert("rtt_interface", iface);
    choices_.insert("rtt_speed", speed);
    choices_.insert("rtt_channel", channel);
    choices_.insert("rtt_probe", probe);
    edits_.insert("rtt_address", addr);
    for (auto it = choices_.cbegin(); it != choices_.cend(); ++it)
        if (it.key().startsWith("rtt_") || it.key().startsWith("ble_"))
            connect(it.value(), &QComboBox::currentTextChanged, this, &SideBar::fieldsEdited);
    for (auto it = edits_.cbegin(); it != edits_.cend(); ++it)
        if (it.key().startsWith("rtt_") || it.key().startsWith("ble_"))
            connect(it.value(), &QLineEdit::textChanged, this, &SideBar::fieldsEdited);

    btn_open = button("PrimaryBtn");
    btn_open->setMinimumHeight(34);
    card->addWidget(btn_open);
    buildControlLines(card);
    connect(flow, &QComboBox::currentTextChanged, this, [this](const QString &value) {
        rts_->setEnabled(value != "RTS/CTS");
    });
    connect(cb_proto, &QComboBox::currentIndexChanged, this, &SideBar::updateFields);
    connect(udpRemote_, &QAbstractButton::toggled, this, &SideBar::updateFields);
    connect(cb_proto, &QComboBox::currentIndexChanged, this, &SideBar::fieldsEdited);
    connect(udpRemote_, &QAbstractButton::toggled, this, &SideBar::fieldsEdited);
    connect(sw_vconn_loop, &QAbstractButton::toggled, this, &SideBar::fieldsEdited);
}

/**
 * SideBar::buildControlLines() - 在打开按钮下布置串口输出开关、脉冲及输入状态灯
 * @card: 连接卡片布局，拥有所有控件
 */
void SideBar::buildControlLines(QVBoxLayout *card)
{
    lineBox_ = new QWidget;
    lineBox_->setObjectName("box_ctrl");
    auto *layout = new QVBoxLayout(lineBox_);
    layout->setContentsMargins(0, 8, 0, 0);
    layout->setSpacing(6);
    layout->addWidget(makeLabel("ctrl_line", true));
    auto *out = new QHBoxLayout;
    out->setSpacing(4);
    for (const QString &name : {"dtr", "rts"}) {
        auto *label = new QLabel(name.toUpper());
        label->setObjectName("CtrlLbl");
        out->addWidget(label);
        auto *toggle = new Toggle("sw_" + name, true);
        toggle->setProperty("tr_tooltip", "ctrl_" + name + "_tip");
        (name == "dtr" ? dtr_ : rts_) = toggle;
        out->addWidget(toggle);
        out->addStretch(1);
        connect(toggle, &QAbstractButton::toggled, this, [this, name](bool on) {
            if (settings_)
                settings_->setValue("serial_" + name, on);
            emit serialControl(name, on);
        });
    }
    for (const QString &action : {"reset", "break"}) {
        auto *b = button("GhostBtnSm", "ctrl_" + action);
        out->addWidget(b);
        if (action == "reset")
            out->addStretch(1);
        connect(b, &QPushButton::clicked, this, [this, action] { emit serialControl(action, true); });
    }
    layout->addLayout(out);
    auto *in = new QHBoxLayout;
    in->setSpacing(0);
    for (const QString &name : {"cts", "dsr", "dcd", "ri"}) {
        auto *label = new QLabel(name.toUpper());
        label->setObjectName("CtrlLbl");
        in->addWidget(label);
        in->addSpacing(5);
        auto *dot = new QLabel("●");
        dot->setObjectName("CtrlDot");
        dot->setProperty("line", name);
        dots_.insert(name, dot);
        in->addWidget(dot);
        if (name != "ri")
            in->addStretch(1);
    }
    layout->addLayout(in);
    card->addWidget(lineBox_);
}

/**
 * SideBar::buildData() - 创建显示方式附加选项、日志折叠区及保存按钮
 * @card: 中间可伸缩卡片拥有的布局
 */
void SideBar::buildData(QVBoxLayout *card)
{
    card->addWidget(makeLabel("data_area", true));
    auto *grid = optionsGrid();
    card->addLayout(grid);
    auto *view = new Choice("cb_view_mode");
    cb_view_mode = view;
    for (const QString &id : {"text", "hex", "dump", "num"})
        view->addKey("view_" + id, id);
    view->setProperty("tr_tooltip", "view_mode_tip");
    auto *extra = new QWidget;
    extra->setFixedWidth(fieldWidth);
    auto *stack = new QStackedLayout(extra);
    stack->setContentsMargins(0, 0, 0, 0);
    auto *ansi = rowLayout(4);
    ansi->addStretch();
    auto *ansiLabel = makeLabel("ansi_color");
    ansiLabel->setProperty("tr_tooltip", "ansi_tip");
    ansi->addWidget(ansiLabel);
    auto *color = new Toggle("sw_ansi");
    color->setProperty("tr_tooltip", "ansi_tip");
    ansi->addWidget(color);
    stack->addWidget(ansi->parentWidget());
    stack->addWidget(new QWidget);
    auto *dump = new Choice("cb_hexdump_width", {"8", "16", "32", "64"});
    dump->setCurrentText("16");
    dump->setProperty("tr_tooltip", "hexdump_width_tip");
    stack->addWidget(dump);
    auto *numeric = new Choice("cb_numview_type",
        {"u8", "i8", "u16 LE", "u16 BE", "i16 LE", "i16 BE", "u32 LE", "u32 BE",
         "i32 LE", "i32 BE", "f32 LE", "f32 BE"});
    numeric->setProperty("tr_tooltip", "numview_type_tip");
    stack->addWidget(numeric);
    connect(view, &QComboBox::currentIndexChanged, stack, &QStackedLayout::setCurrentIndex);
    option(grid, 0, "view_mode", extra, cb_view_mode);

    auto *encoding = new Choice("cb_encoding");
    cb_encoding = encoding;
    encoding->addKey("encoding_auto", "auto");
    for (const QString &codec : {"UTF-8", "GBK", "GB2312", "GB18030", "Big5", "ASCII", "Latin-1"})
        encoding->addItem(codec, codec.toLower());
    option(grid, 1, "encoding", nullptr, encoding);
    sw_wrap = new Toggle("sw_wrap", true);
    option(grid, 2, "auto_wrap", sw_wrap);
    sw_show_timestamp = new Toggle("sw_show_timestamp");
    auto *ts = new Choice("cb_ts_format");
    cb_ts_format = ts;
    for (const QString &id : {"absolute", "time", "relative", "epoch"})
        ts->addKey("ts_fmt_" + id, id);
    option(grid, 3, "show_timestamp", sw_show_timestamp, ts);
    option(grid, 4, "packet_split", new Toggle("sw_packet_split"),
           new Milliseconds("ed_packet_timeout", 20));

    auto *body = new QWidget;
    auto *more = optionsGrid(body);
    auto *nl = new Choice("cb_line_nl");
    nl->addKey("nl_auto");
    nl->addItems({"CRLF", "LF", "CR"});
    option(more, 0, "line_split", new Toggle("sw_line_split"), nl);
    auto *logging = new Toggle("sw_log_file");
    logging->setProperty("tr_tooltip", "log_vars_tip");
    auto *split = new Choice("cb_log_split", {}, true);
    split->addKey("log_split_none");
    split->addItems({"1M", "2M", "5M", "10M", "20M", "50M", "100M"});
    split->setProperty("tr_tooltip", "log_split_tip");
    option(more, 1, "real_time_log", logging, split);
    ed_max_lines = new QLineEdit("10000");
    ed_max_lines->setObjectName("ed_max_lines");
    ed_max_lines->setAlignment(Qt::AlignRight);
    option(more, 2, "max_lines", nullptr, ed_max_lines);
    sw_freeze_view = new Toggle("sw_freeze_view");
    sw_freeze_view->setProperty("tr_tooltip", "freeze_view_tip");
    option(more, 3, "freeze_view", sw_freeze_view);
    sec_recv_more = section(card, "sec_recv_more", "more_settings", body);
    card->addStretch(1);

    auto *actions = new QHBoxLayout;
    actions->setSpacing(6);
    btn_save = button("GhostBtn", "save");
    btn_save->setFixedWidth(fieldWidth);
    btn_clear = button("GhostBtn", "clear");
    btn_clear->setFixedWidth(fieldWidth);
    actions->addWidget(btn_save);
    actions->addStretch();
    actions->addWidget(btn_clear);
    card->addLayout(actions);
}

/**
 * SideBar::buildSend() - 创建发送格式和终端折叠设置
 * @card: 侧栏底部卡片拥有的布局
 */
void SideBar::buildSend(QVBoxLayout *card)
{
    card->addWidget(makeLabel("send_area", true));
    auto *grid = optionsGrid();
    card->addLayout(grid);
    sw_tx_hex = new Toggle("sw_tx_hex");
    option(grid, 0, "hex_send", sw_tx_hex);
    sw_append_nl = new Toggle("sw_append_newline");
    cb_append_nl = new Choice("cb_append_nl", {"CRLF", "LF", "CR"});
    option(grid, 1, "append_newline", sw_append_nl, cb_append_nl);
    auto *period = new Toggle("sw_period");
    option(grid, 2, "period", period, new Milliseconds("ed_period_ms", 1000));
    auto *cs = new Choice("cb_checksum");
    cb_checksum = cs;
    for (const QString &key : {"ck_none", "ck_sum", "ck_neg_sum", "ck_xor", "ck_crc8",
                               "ck_modbus", "ck_ccitt", "ck_crc32", "ck_add16", "ck_mobus"})
        cs->addKey(key, key);
    option(grid, 3, "checksum", nullptr, cb_checksum);

    auto *frame = new QFrame;
    frame->setObjectName("SettingsGroup");
    auto *term = optionsGrid(frame);
    term->setColumnMinimumWidth(1, 0);
    term->setContentsMargins(10, 6, 10, 6);
    auto *terminal = new Toggle("sw_terminal");
    option(term, 0, "term_mode", terminal);
    option(term, 1, "term_echo", new Toggle("sw_term_echo"));
    option(term, 2, "term_enter", nullptr, new Choice("cb_term_enter", {"CR", "LF", "CRLF"}));
    sec_send_term = section(card, "sec_send_term", "term_mode", frame);
}

namespace {

/**
 * serialChip() - 用原版 VID/PID 表补充串口芯片标识
 * @port: 当前系统枚举项
 *
 * Return: 优先芯片型号，再取已知厂商，未知留空。
 */
QString serialChip(const QSerialPortInfo &port)
{
    if (!port.hasVendorIdentifier())
        return {};
    static const QHash<quint32, QString> models{
        {0x1a867523, "CH340"}, {0x1a867522, "CH340K"}, {0x1a865523, "CH341"},
        {0x1a865512, "CH341"}, {0x1a8655d3, "CH343"}, {0x1a8655d4, "CH9102"},
        {0x1a8655d2, "CH9102"}, {0x1a8655d5, "CH9103"}, {0x10c4ea60, "CP2102"},
        {0x10c4ea61, "CP2102N"}, {0x10c4ea63, "CP2102N"}, {0x10c4ea70, "CP2105"},
        {0x10c4ea71, "CP2108"}, {0x04036001, "FT232R"}, {0x04036010, "FT2232"},
        {0x04036011, "FT4232"}, {0x04036014, "FT232H"}, {0x04036015, "FT-X"},
        {0x067b2303, "PL2303"}, {0x067b23a3, "PL2303GC"}, {0x067b23c3, "PL2303GT"},
        {0x067b23d3, "PL2303GS"}
    };
    static const QHash<quint16, QString> vendors{
        {0x1a86, "WCH"}, {0x10c4, "Silicon Labs"}, {0x0403, "FTDI"}, {0x067b, "Prolific"},
        {0x2341, "Arduino"}, {0x239a, "Adafruit"}, {0x1b4f, "SparkFun"}, {0x303a, "Espressif"},
        {0x2e8a, "Raspberry Pi"}, {0x1fc9, "NXP"}, {0x0483, "STMicro"}
    };
    const auto id = quint32(port.vendorIdentifier()) << 16 | port.productIdentifier();
    return models.value(id, vendors.value(port.vendorIdentifier()));
}

/**
 * scanDevices() - 枚举串口并按设备名称、描述、芯片型号生成标签
 *
 * Context: 在线程池中调用，不触碰窗口或打开端口。
 * Return: 设备标识及其显示文字。可选 pySerial 后端附带模拟回环项。
 */
QList<QPair<QString, QString>> scanDevices()
{
    QList<QPair<QString, QString>> result;
    for (const auto &port : QSerialPortInfo::availablePorts()) {
#ifdef Q_OS_WIN
        const QString device = port.portName();
#else
        const QString device = port.systemLocation();
#endif
        QString description = port.description().remove(device);
        while (!description.isEmpty() && QString(" ()-").contains(description.front()))
            description.remove(0, 1);
        while (!description.isEmpty() && QString(" ()-").contains(description.back()))
            description.chop(1);
        const auto chip = serialChip(port);
        QStringList parts{device};
        if (!description.isEmpty())
            parts << description;
        if (!chip.isEmpty() && !description.contains(chip, Qt::CaseInsensitive))
            parts << chip;
        result.emplaceBack(device, parts.join("  "));
    }
    if (qEnvironmentVariable("COMMTOOL_SERIAL_BACKEND").trimmed().toLower() == "pyserial")
        result.emplaceBack("loop://", "loop://");
    return result;
}
}

/**
 * SideBar::refreshPorts() - 周期扫描与手动刷新共用同一后台任务
 *
 * Context: 由 GUI 线程调用，每次完成都通知会话层处理各自的插拔计数。
 */
void SideBar::refreshPorts()
{
    if (scanning_ || qEnvironmentVariableIntValue("COMMTOOL_TEST_NO_PORTS"))
        return;
    scanning_ = true;
    auto *watcher = new QFutureWatcher<decltype(devices_)>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        watcher->deleteLater();
        scanning_ = false;
        const auto result = watcher->result();
        QStringList devices;
        for (const auto &entry : result)
            devices.append(entry.first);
        emit portsScanned(devices);
        if (ports_->view()->isVisible())
            return;
        const bool changed = devices_ != result;
        devices_ = result;
        if (cb_proto->currentText() == "Serial" && (linkState_ == "open" || linkState_ == "opening"))
            return;
        auto selected = ports_->currentData().toString();
        if (!restorePort_.isEmpty() && devices.contains(restorePort_)) {
            selected = restorePort_;
            restorePort_.clear();
        } else if (!selected.isEmpty() && !devices.contains(selected)) {
            ++missingCount_;
            if (linkState_ != "retrying" && missingCount_ > 3 && selected != "loop://")
                selected.clear();
        } else {
            missingCount_ = 0;
        }
        if (changed || selected != ports_->currentData().toString() || !ports_->count())
            populatePorts(selected);
    });
    watcher->setFuture(QtConcurrent::run(scanDevices));
}

/**
 * SideBar::populatePorts() - 重建最近一次扫描结果，保留显式空选择和缺失的设备
 * @selected: 原始端口名，空串在普通新会话中允许选择第一个真实端口
 */
void SideBar::populatePorts(const QString &selected)
{
    const QSignalBlocker guard(ports_);
    ports_->clear();
    if (explicitEmpty_ || (devices_.isEmpty() && !qEnvironmentVariableIntValue("COMMTOOL_TEST_NO_PORTS"))) {
        ports_->addItem(trKey("no_ports"), QString());
        ports_->setItemData(0, "no_ports", translationRole);
    }
    for (const auto &entry : std::as_const(devices_))
        ports_->addItem(entry.second, entry.first);
    if (selected.isEmpty())
        return;
    if (ports_->findData(selected) < 0) {
        ports_->addItem(trKey("port_missing").replace("{port}", selected), selected);
        ports_->setItemData(ports_->count() - 1, "port_missing", translationRole);
    }
    ports_->setCurrentIndex(ports_->findData(selected));
}

/**
 * SideBar::updateFields() - 按当前类型和连接状态同步字段显隐与按钮文字
 */
void SideBar::updateFields()
{
    const QString proto = cb_proto->currentText();
    const bool busy = linkState_ != "closed";
    const bool connected = linkState_ == "open";
    for (auto *line : connectionRows_) {
        bool visible = line->property("types").toStringList().contains(proto);
        if (line == targetRow_)
            visible = visible && connected && target_->count();
        line->setVisible(visible);
        if (visible && (proto == "BLE" || proto == "RTT"))
            line->setEnabled(!busy);
    }
    const bool remote = proto == "TCP Client" || (proto == "UDP" && udpRemote_->isChecked());
    remoteIp_->setEnabled(remote && !busy);
    remotePort_->setEnabled(remote && !busy);
    cb_proto->setEnabled(!busy);
    ports_->setEnabled(!busy || linkState_ == "retrying");
    refreshButton_->setEnabled(ports_->isEnabled());
    for (const QString &key : {"ser_baud", "ser_databits", "ser_parity", "ser_stopbits", "ser_flow"})
        choices_[key]->setEnabled(!busy || connected);
    choices_["net_local_ip"]->setEnabled(!busy);
    edits_["net_local_port"]->setEnabled(!busy);
    edits_["net_group_addr"]->setEnabled(!busy);
    udpRemote_->setEnabled(!busy);
    lineBox_->setVisible(proto == "Serial" && connected);
    rts_->setEnabled(choices_["ser_flow"]->currentText() != "RTS/CTS");
    QString key;
    if (proto == "Virtual")
        key = busy ? "btn_vconn_close" : "btn_vconn_open";
    else if (proto == "Serial")
        key = busy ? "btn_serial_close" : "btn_serial_open";
    else if (proto == "TCP Server")
        key = busy ? "btn_listen_stop" : "btn_listen";
    else if (proto.startsWith("UDP"))
        key = busy ? "btn_udp_close" : "btn_udp_open";
    else
        key = busy ? "btn_disconnect" : "btn_connect";
    btn_open->setText(trKey(key));
    const QString state = busy ? "open" : "closed";
    if (btn_open->property("state").toString() != state) {
        btn_open->setProperty("state", state);
        btn_open->style()->unpolish(btn_open);
        btn_open->style()->polish(btn_open);
        btn_open->update();
    }
}

void SideBar::setConnected(bool connected)
{
    setLinkState(connected ? "open" : "closed");
}

void SideBar::setLinkState(const QString &state)
{
    if (state == linkState_)
        return;
    linkState_ = state;
    if (state != "open") {
        setLines({});
        setPeers({}, {});
    }
    updateFields();
}

void SideBar::setLines(const QVariantMap &lines)
{
    lines_ = lines;
    for (auto it = dots_.cbegin(); it != dots_.cend(); ++it) {
        const QString color = lines.value(it.key()).toBool() ? "#2ecc71" : uiColor("separator");
        const auto style = "color:" + color + ";font-size:13px;";
        if (it.value()->styleSheet() != style)
            it.value()->setStyleSheet(style);
    }
}

void SideBar::setPeers(const QStringList &peers, const QString &target, bool hadClient)
{
    const auto proto = cb_proto->currentText();
    const bool dynamic = proto == "UDP" && !udpRemote_->isChecked() && !peers.isEmpty();
    if (dynamic && !showingPeer_) {
        values_["net_remote_ip"] = remoteIp_->text();
        values_["net_remote_port"] = remotePort_->text();
    }
    if (dynamic || showingPeer_) {
        const QSignalBlocker ip(remoteIp_), port(remotePort_);
        remoteIp_->setText(dynamic ? peers.first().section(':', 0, -2) : values_["net_remote_ip"].toString());
        remotePort_->setText(dynamic ? peers.first().section(':', -1) : values_["net_remote_port"].toString());
    }
    showingPeer_ = dynamic;
    const QSignalBlocker blocker(target_);
    const bool server = proto == "TCP Server" && linkState_ == "open"
        && (hadClient || !peers.isEmpty());
    if (server != bool(target_->count()) || peers_ != peers) {
        peers_ = peers;
        target_->clear();
        if (server) {
            target_->addItem(trKey("client_all"), QString());
            target_->setItemData(0, "client_all", translationRole);
            for (const auto &peer : peers)
                target_->addItem(peer, peer);
        }
        targetRow_->setVisible(server);
    }
    if (server)
        target_->setCurrentIndex(qMax(0, target_->findData(target)));
}

QVariantMap SideBar::fields() const
{
    QVariantMap saved = values_;
    saved["net_proto"] = cb_proto->currentText();
    saved["ser_port"] = ports_->currentData().toString();
    saved["serial_dtr"] = dtr_->isChecked();
    saved["serial_rts"] = rts_->isChecked();
    saved["vconn_loopback"] = sw_vconn_loop->isChecked();
    saved["net_use_remote"] = udpRemote_->isChecked();
    saved["rtt_reset"] = resetProbe_->isChecked();
    for (auto it = choices_.cbegin(); it != choices_.cend(); ++it) {
        const auto key = it.key();
        /* 导出保留可编辑波特率的原文，驱动在校验前自行去除首尾空白。 */
        const auto text = key == "ser_baud" ? it.value()->currentText() : it.value()->currentText().trimmed();
        if (key.startsWith("ble_"))
            saved[key] = it.value()->currentData();
        else if (key == "rtt_probe")
            saved[key] = text == it.value()->itemText(0) ? QString() : text;
        else if (key == "rtt_speed")
            saved[key] = text.section(' ', 0, 0);
        else
            saved[key] = text;
    }
    for (auto it = edits_.cbegin(); it != edits_.cend(); ++it) {
        if (!showingPeer_ || (it.value() != remoteIp_ && it.value() != remotePort_))
            saved[it.key()] = it.value()->text();
    }
    return saved;
}

void SideBar::setFields(const QVariantMap &fields)
{
    values_ = ConnectionPresets::normalizedFields(fields);
    for (const QString &key : {"serial_dtr", "serial_rts", "auto_reconnect"}) {
        if (settings_ && !fields.contains(key))
            values_[key] = settings_->value(key, true).toBool();
    }
    showingPeer_ = false;
    const QSignalBlocker protocol(cb_proto);
    cb_proto->setCurrentText(values_["net_proto"].toString());
    for (auto it = choices_.cbegin(); it != choices_.cend(); ++it) {
        const QSignalBlocker guard(it.value());
        const auto value = values_.value(it.key()).toString();
        if (it.key().startsWith("ble_"))
            it.value()->setCurrentIndex(qMax(0, it.value()->findData(value.toLower())));
        else if (it.key() == "rtt_speed")
            it.value()->setCurrentText(value.section(' ', 0, 0) + " kHz");
        else if (it.key() == "rtt_probe" && value.isEmpty())
            it.value()->setCurrentText(it.value()->itemText(0));
        else
            it.value()->setCurrentText(value);
    }
    for (auto it = edits_.cbegin(); it != edits_.cend(); ++it) {
        const QSignalBlocker guard(it.value());
        it.value()->setText(values_[it.key()].toString());
    }
    const auto toggle = [this](QAbstractButton *button, const QString &key) {
        const QSignalBlocker guard(button);
        button->setChecked(values_[key].toBool());
    };
    toggle(resetProbe_, "rtt_reset");
    toggle(dtr_, "serial_dtr");
    toggle(rts_, "serial_rts");
    toggle(sw_vconn_loop, "vconn_loopback");
    toggle(udpRemote_, "net_use_remote");
    const auto port = values_["ser_port"].toString();
    explicitEmpty_ = fields.contains("ser_port") && port.isEmpty();
    restorePort_ = port;
    missingCount_ = 0;
    populatePorts(port);
    updateFields();
}

void SideBar::initPresets(QSettings &settings)
{
    if (manager_)
        return;
    settings_ = &settings;
    manager_ = new ConnectionPresets(this, settings, presets_);
    connect(savePreset_, &QPushButton::clicked, manager_, &ConnectionPresets::saveCurrent);
    connect(managePresets_, &QPushButton::clicked, manager_, &ConnectionPresets::openManager);
    connect(manager_, &ConnectionPresets::applyRequested, this, &SideBar::applyPreset);
}

/**
 * SideBar::applyPreset() - 只在关闭状态下更新表单和默认设置
 * @preset: 含稳定标识和参数的预设副本
 */
void SideBar::applyPreset(const QVariantMap &preset)
{
    if (linkState_ != "closed") {
        presets_->setCurrentIndex(0);
        emit notice(trKey("cpreset_need_close"));
        return;
    }
    if (cb_proto->findText(preset.value("net_proto").toString()) < 0) {
        presets_->setCurrentIndex(0);
        emit notice(trKey("cpreset_missing"));
        return;
    }
    setFields(preset);
    for (const QString &key : {"serial_dtr", "serial_rts", "auto_reconnect"})
        settings_->setValue(key, values_.value(key));
    manager_->markUsed(preset.value("id").toString());
    emit fieldsEdited();
    emit notice(trKey("cpreset_applied").replace("{name}", preset.value("name").toString()));
}

void SideBar::refresh()
{
    /* 原版切语言时本轮布局仍保留旧预设栏所需宽度，防止重排中途裁字。 */
    const bool switchingLanguage = presets_->itemText(0) != trKey("cpreset_none");
    const int oldPresetWidth = switchingLanguage ? presets_->parentWidget()->minimumSizeHint().width() : 0;
    const QFontMetrics metrics(uiFont(11));
    int labelWidth = 44;
    for (const QString &key : {"protocol_type", "cpreset_label", "local_ip", "local_port",
                               "group_addr", "remote_ip", "remote_port", "target_client",
                               "use_remote", "port", "baud_rate", "data_bits", "parity", "stop_bits",
                               "vconn_loopback", "ble_profile", "ble_write_mode", "rtt_device",
                               "rtt_probe", "rtt_interface", "rtt_speed", "rtt_address",
                               "rtt_channel", "rtt_reset"})
        labelWidth = qMax(labelWidth, metrics.horizontalAdvance(trKey(key)) + 9);

    for (auto *w : scroll_->widget()->findChildren<QWidget *>()) {
        const QString key = w->property("tr_text").toString();
        const QString tip = w->property("tr_tooltip").toString();
        if (!tip.isEmpty() && trKey(tip) != tip)
            w->setToolTip(tipHtml(trKey(tip)));
        if (auto *label = qobject_cast<QLabel *>(w)) {
            if (!key.isEmpty())
                label->setText(trKey(key));
            if (label->property("tr_fixedw").toBool())
                label->setFixedWidth(labelWidth);
            const auto role = label->property("theme_color_role").toString();
            if (!role.isEmpty())
                label->setStyleSheet("color:" + uiColor(role == "primary" ? "text" : "text_sec")
                                     + "; background:transparent;");
        } else if (auto *btn = qobject_cast<QAbstractButton *>(w)) {
            if (!key.isEmpty())
                btn->setText(trKey(key));
            const QString title = btn->property("section_key").toString();
            if (!title.isEmpty()) {
                btn->setText((btn->isChecked() ? QStringLiteral("▾ ") : QStringLiteral("▸ ")) + trKey(title));
                btn->setStyleSheet("border:none; background:transparent; padding:0; text-align:left;"
                                   "color:" + uiColor("text_sec") + ";");
                btn->setFixedHeight(btn->fontMetrics().height());
            }
            btn->update();
        } else if (auto *combo = qobject_cast<QComboBox *>(w)) {
            const QSignalBlocker guard(combo);
            for (int i = 0; i < combo->count(); ++i) {
                const QString item = combo->itemData(i, translationRole).toString();
                if (item.isEmpty())
                    continue;
                const bool preserve = combo->isEditable() && combo->currentIndex() == i &&
                        combo->currentText() != combo->itemText(i);
                const QString typed = combo->currentText();
                combo->setItemText(i, trKey(item).replace("{port}", combo->itemData(i).toString()));
                if (preserve)
                    combo->setEditText(typed);
            }
        } else if (auto *edit = qobject_cast<QLineEdit *>(w)) {
            const QString text = edit->property("tr_placeholder").toString();
            if (!text.isEmpty())
                edit->setPlaceholderText(trKey(text));
        }
    }
    presets_->setMinimumWidth(qMax(100, presets_->fontMetrics().horizontalAdvance(trKey("cpreset_none")) + 38));
    /* 预设栏按钮用原版的中英文字宽作下限，同时适应不同系统的字体度量。 */
    for (auto *btn : presetRow_->findChildren<QPushButton *>("GhostBtnSm")) {
        const int pad = isGlass() ? 12 : 16;
        const int minTextWidth = uiLanguage() == "en" ? 25 : 26;
        btn->setMinimumWidth(qMax(minTextWidth, btn->fontMetrics().horizontalAdvance(btn->text())) + pad);
    }
    presetRow_->layout()->invalidate();
    const int languageWidth = uiLanguage() == "en" ? 345 : 305;
    const int rowWidth = qMax(presetRow_->minimumSizeHint().width(), labelWidth + 6 + oldPresetWidth);
    /* 构造时尚未套用样式，不能把 Fusion 的默认按钮宽度写入分隔条。 */
    minWidth_ = window()->styleSheet().isEmpty() ? languageWidth
            : qBound(languageWidth, rowWidth + 40, 380);
    if (pinned_)
        setMinimumWidth(minWidth_);
    else
        flyout_->resize(qBound(minWidth_, dockWidth_, 380), height());
    btn_open->setIcon(isGlass() ? actionIcon("power") : QIcon());
    refreshButton_->setIcon(isGlass() ? actionIcon("refresh") : QIcon());
    refreshButton_->setText(isGlass() ? QString() : QStringLiteral("⟳"));
    flyout_->setStyleSheet("QFrame#SidebarFlyout { background:" + uiColor("window_bg")
                           + "; border-right:1px solid " + uiColor("separator") + "; }");
    strip_->setToolTip(tipHtml(trKey("sidebar_strip_tip")));
    strip_->update();
    setLines(lines_);
    if (manager_)
        manager_->refresh();
    updatePin();
    updateFields();
}

/**
 * SideBar::updatePin() - 同步图钉方向及其下一次操作提示
 */
void SideBar::updatePin()
{
    pin_->setIcon(pinIcon(pinned_));
    pin_->setToolTip(tipHtml(trKey(pinned_ ? "sidebar_autohide_tip" : "sidebar_pin_tip")));
}

bool SideBar::isPinned() const
{
    return pinned_;
}

QByteArray SideBar::splitState() const
{
    if (!pinned_)
        return dockState_;
    auto *split = qobject_cast<QSplitter *>(parentWidget());
    return split ? split->saveState() : QByteArray();
}

void SideBar::setPinned(bool pinned)
{
    auto *split = qobject_cast<QSplitter *>(parentWidget());
    if (pinned_ == pinned || !split || !split->parentWidget())
        return;
    hidePanel(true);
    if (pinned) {
        strip_->hide();
        layout()->addWidget(scroll_);
        scroll_->show();
        flyout_->setParent(this);
        setMaximumWidth(380);
        setMinimumWidth(minWidth_);
        split->setHandleWidth(handleWidth_);
        const int w = qBound(minWidth_, dockWidth_, 380);
        split->setSizes({w, qMax(1, split->width() - w - handleWidth_)});
        dockState_.clear();
    } else {
        dockState_ = split->saveState();
        dockWidth_ = split->sizes().value(0, width());
        handleWidth_ = split->handleWidth();
        /* 浮层作为终端页子控件，避免被 QSplitter 自动当作第三个栏位。 */
        flyout_->setParent(split->parentWidget());
        flyout_->layout()->addWidget(scroll_);
        scroll_->show();
        setFixedWidth(stripWidth);
        strip_->show();
        split->setHandleWidth(0);
        split->setSizes({stripWidth, qMax(1, split->width() - stripWidth)});
    }
    pinned_ = pinned;
    updatePin();
    emit pinChanged(pinned_);
}

/**
 * SideBar::showPanel() - 从终端页左缘滑出设置面板
 */
void SideBar::showPanel()
{
    if (pinned_ || !isVisible())
        return;
    openTimer_->stop();
    slide_->stop();
    closing_ = false;
    misses_ = 0;
    const QPoint origin = mapTo(flyout_->parentWidget(), QPoint(stripWidth, 0));
    flyout_->resize(qBound(minWidth_, dockWidth_, 380), height());
    if (!flyout_->isVisible()) {
        flyout_->move(origin - QPoint(flyout_->width(), 0));
        flyout_->show();
    }
    flyout_->raise();
    slide_->setStartValue(flyout_->pos());
    slide_->setEndValue(origin);
    slide_->start();
    pollTimer_->start();
}

/**
 * SideBar::hidePanel() - 停止悬停等待并收回浮层
 * @immediate: 切换页面或重新固定时为真，跳过动画并立即隐藏
 */
void SideBar::hidePanel(bool immediate)
{
    openTimer_->stop();
    pollTimer_->stop();
    slide_->stop();
    closing_ = false;
    if (flyout_->isHidden())
        return;
    if (immediate) {
        flyout_->hide();
        return;
    }
    closing_ = true;
    slide_->setStartValue(flyout_->pos());
    slide_->setEndValue(mapTo(flyout_->parentWidget(), QPoint(stripWidth - flyout_->width(), 0)));
    slide_->start();
}

/**
 * SideBar::pollPanel() - 连续两次离开且没有编辑或菜单操作时收回浮层
 */
void SideBar::pollPanel()
{
    auto *focus = QApplication::focusWidget();
    auto *combo = qobject_cast<QComboBox *>(focus);
    const bool editing = focus && flyout_->isAncestorOf(focus) &&
            (qobject_cast<QLineEdit *>(focus) || (combo && combo->isEditable()));
    const auto cursor = QCursor::pos();
    if (editing || QApplication::activePopupWidget() || QApplication::activeModalWidget() ||
        flyout_->rect().contains(flyout_->mapFromGlobal(cursor)) ||
        strip_->rect().contains(strip_->mapFromGlobal(cursor))) {
        misses_ = 0;
    } else if (++misses_ >= 2) {
        hidePanel(false);
    }
}

/**
 * SideBar::eventFilter() - 处理竖条悬停、点击和探针列表刷新
 * @object: 被监视的控件
 * @event: 本次 Qt 事件
 *
 * Return: 左键操作由竖条消费时为真，其余交由基类处理。
 */
bool SideBar::eventFilter(QObject *object, QEvent *event)
{
    if (event->type() == QEvent::MouseButtonPress) {
        auto *box = choices_.value("rtt_probe");
        if (box && (object == box || object == box->lineEdit()))
            emit hardwareRequested("rtt_probe");
    }
    if (object == strip_ && !pinned_) {
        if (event->type() == QEvent::Enter) {
            strip_->update();
            if (flyout_->isHidden() || closing_)
                openTimer_->start();
        } else if (event->type() == QEvent::Leave) {
            strip_->update();
            openTimer_->stop();
        } else if (event->type() == QEvent::MouseButtonPress &&
                   static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
            if (flyout_->isHidden() || closing_)
                showPanel();
            else
                hidePanel(false);
            return true;
        }
    }
    return QWidget::eventFilter(object, event);
}

/**
 * SideBar::resizeEvent() - 调整已展开浮层的可用高度
 * @event: 本次尺寸事件
 */
void SideBar::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (!pinned_ && flyout_->isVisible())
        flyout_->resize(flyout_->width(), height());
}

/**
 * SideBar::hideEvent() - 切页、最小化或关闭时取消浮层动画
 * @event: 本次隐藏事件
 */
void SideBar::hideEvent(QHideEvent *event)
{
    hidePanel(true);
    QWidget::hideEvent(event);
}
