/*
 * dashboard_tools.cpp - 按活动连接解析接收流，分批刷新仪表和设备告警
 */
#include "ui/dashboard_tools.h"
#include "ui/frame_tools.h"
#include "session/session_store.h"
#include "ui/appearance.h"
#include "ui/controls.h"
#include <QBoxLayout>
#include <QEvent>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPainter>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSettings>
#include <QStyle>
#include <QtMath>
#include <cmath>

namespace {
const QStringList modes{"delim", "regex", "hex"};
const QStringList separators{"comma", "space", "tab", "semicolon", "auto"};
const QStringList kinds{"number", "gauge", "led", "progress"};
constexpr int maxTiles = 64;
constexpr auto warningColor = "#E6A23C";

/**
 * mixed() - 将告警色叠加在当前主题卡片上
 * @color: 告警颜色
 * @amount: 前景占比，范围 0 至 1
 *
 * Return: 调和后的十六进制颜色。
 */
QString mixed(const QColor &color, double amount)
{
    const QColor base(uiColor("card_bg"));
    return QColor::fromRgbF(base.redF() * (1 - amount) + color.redF() * amount,
                            base.greenF() * (1 - amount) + color.greenF() * amount,
                            base.blueF() * (1 - amount) + color.blueF() * amount).name();
}

/**
 * numberText() - 格式化仪表数值
 * @value: 当前读数
 *
 * Return: 小于 10 的 15 次方的整数按原值显示，其他值取六位有效数字。
 */
QString numberText(double value)
{
    if (!std::isfinite(value))
        return "--";
    if (value == std::trunc(value) && std::abs(value) < 1e15)
        return QString::number(qint64(value));
    return QString::number(value, 'g', 6);
}

class Indicator final : public QWidget {
public:
    int kind = 0;
    double ratio = 0;
    QString text, level;
    QColor accent;

private:
    /**
     * paintEvent() - 在卡片区域绘制指针、状态灯或进度条
     * @event: Qt 借用的重绘事件
     */
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event)
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const double w = width(), h = height();
        QFont font("Segoe UI", kind == 2 ? 12 : 10);
        font.setBold(true);
        p.setFont(font);
        if (kind == 1) {
            const double r = qMin(w, h * 1.4) * .38;
            const QPointF center(.5 * w, .72 * h);
            const QRectF rect(center.x() - r, center.y() - r, 2 * r, 2 * r);
            QColor bg = accent;
            bg.setAlpha(50);
            p.setPen(QPen(bg, 6, Qt::SolidLine, Qt::RoundCap));
            p.drawArc(rect, 225 * 16, -270 * 16);
            p.setPen(QPen(accent, 6, Qt::SolidLine, Qt::RoundCap));
            p.drawArc(rect, 225 * 16, int(-270 * 16 * ratio));
            const auto angle = qDegreesToRadians(225 - 270 * ratio);
            p.setPen(QPen(accent, 2));
            p.drawLine(center, center + QPointF(std::cos(angle), -std::sin(angle)) * (r - 4));
            p.setPen(QColor("#888888"));
            p.drawText(QRectF(0, h * .55, w, h * .4), Qt::AlignCenter, text);
        } else if (kind == 2) {
            const int d = qMin(28, height() - 8);
            const QRect circle(10, (height() - d) / 2, d, d);
            const QColor color(level == "alarm" ? "#E03131" : level == "warn" ? warningColor : "#32D74B");
            p.setBrush(color);
            p.setPen(Qt::NoPen);
            p.drawEllipse(circle);
            QColor glow = color;
            glow.setAlpha(90);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(glow, 3));
            p.drawEllipse(circle.adjusted(-2, -2, 2, 2));
            p.setPen(color);
            p.drawText(QRectF(d + 18, 0, w - d - 26, h), Qt::AlignVCenter | Qt::AlignLeft, text);
        } else {
            const QRectF track(8, height() / 2, w - 16, 12);
            QColor bg = accent;
            bg.setAlpha(40);
            p.setPen(Qt::NoPen);
            p.setBrush(bg);
            p.drawRoundedRect(track, 6, 6);
            if (ratio > 0) {
                p.setBrush(accent);
                p.drawRoundedRect(QRectF(8, track.y(), track.width() * ratio, 12), 6, 6);
            }
            p.setPen(accent);
            p.drawText(QRectF(8, 2, w - 16, track.y() - 2), Qt::AlignLeft | Qt::AlignVCenter, text);
        }
    }
};
}

class DashboardTile final : public QFrame {
public:
    /**
     * DashboardTile() - 建立可原位切换显示种类的固定大小卡片
     * @host: 所属的可滚动内容窗口
     * @name: 通道名，按纯文本显示
     */
    DashboardTile(QWidget *host, const QString &name) : QFrame(host)
    {
        setFixedSize(168, 110);
        setObjectName("DashTile");
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(12, 8, 12, 8);
        layout->setSpacing(2);
        auto *label = new QLabel(name);
        label->setObjectName("DashName");
        label->setTextFormat(Qt::PlainText);
        label->setToolTip(tipHtml(name));
        layout->addWidget(label);
        layout->addWidget(indicator_ = new Indicator, 1);
        layout->addWidget(number_ = new QWidget, 1);
        auto *row = new QHBoxLayout(number_);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(4);
        row->addWidget(valueLabel_ = new QLabel("--"), 0, Qt::AlignBottom);
        row->addWidget(unitLabel_ = new QLabel, 0, Qt::AlignBottom);
        row->addStretch();
        valueLabel_->setObjectName("DashVal");
        unitLabel_->setObjectName("DashUnit");
        unitLabel_->setTextFormat(Qt::PlainText);
        show();
    }

    /**
     * display() - 同步最新读数、量程和告警闪烁相位
     * @kind: 0 数值、1 指针、2 状态灯、3 进度条
     * @limits: 该通道的阈值配置
     * @phase: 当前闪烁相位
     */
    void display(int kind, const Dashboard::Range &limits, bool phase)
    {
        const auto level = limits.alarm(value) ? QString("alarm") : deviceLevel;
        const QString state = level == "alarm" ? (phase ? "alert2" : "alert") : level == "warn" ? "warn" : "";
        if (property("state").toString() != state) {
            setProperty("state", state);
            for (auto *widget : {static_cast<QWidget *>(this), static_cast<QWidget *>(valueLabel_)}) {
                widget->style()->unpolish(widget);
                widget->style()->polish(widget);
                widget->update();
            }
        }
        if (!dirty && indicator_->kind == kind)
            return;
        dirty = false;
        const auto text = numberText(value);
        const auto unit = limits.unit.isEmpty() ? deviceUnit : limits.unit;
        number_->setVisible(!kind);
        indicator_->setVisible(kind != 0);
        valueLabel_->setText(text);
        unitLabel_->setText(unit);
        indicator_->kind = kind;
        indicator_->level = level;
        indicator_->text = unit.isEmpty() ? text : text + " " + unit;
        indicator_->accent = QColor(level == "alarm" ? uiColor("danger")
                                    : level == "warn" ? QString(warningColor) : uiColor("accent"));
        indicator_->ratio = limits.ratio(value);
        indicator_->update();
    }

    bool dirty = true;
    double value = 0;
    QString deviceUnit, deviceLevel;

private:
    Indicator *indicator_;
    QWidget *number_;
    QLabel *valueLabel_, *unitLabel_;
};

void recordHelp(QWidget *owner, const QString &topic)
{
    QDialog dialog(owner, Qt::Window);
    dialog.resize(720, 500);
    dialog.setWindowTitle(trKey(topic + "_help_title"));
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(8);
    auto *body = new QLabel(trKey(topic + "_help"));
    body->setWordWrap(true);
    body->setTextFormat(Qt::RichText);
    body->setAlignment(Qt::AlignTop);
    body->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *scroll = new QScrollArea;
    scroll->setWidget(body);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    layout->addWidget(scroll, 1);
    auto *close = new QPushButton(uiLanguage() == "en" ? "Close" : uiLanguage() == "zh_tw" ? "關閉" : "关闭");
    close->setObjectName("PlotGhostBtn");
    layout->addWidget(close, 0, Qt::AlignRight);
    QObject::connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.setStyleSheet(QString(
        "QDialog{background:%1} QLabel{color:%2;background:transparent;font:12px 'Segoe UI'}"
        "QScrollArea{background:transparent;border:1px solid %3;border-radius:6px}"
        "QScrollArea>QWidget>QWidget{background:transparent}"
        "QPushButton#PlotGhostBtn{background:%4;color:%2;border:1px solid %3;border-radius:6px;"
        "font:12px 'Segoe UI';padding:5px 16px} QPushButton#PlotGhostBtn:hover{background:%5}")
        .arg(uiColor("window_bg"), uiColor("text"), uiColor("separator"),
             uiColor("input_bg"), uiColor("ghost_hover")));
    dialog.exec();
}

DashboardTools::DashboardTools(QWidget *parent, QSettings &settings, SessionStore &sessions, FrameTools *frames)
    : QDialog(parent, Qt::Window), settings_(settings), sessions_(sessions)
{
    setObjectName("DashboardDialog");
    setMinimumSize(560, 340);
    resize(820, 520);
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(12, 12, 12, 12);
    outer->setSpacing(8);
    auto *bar = new QHBoxLayout;
    bar->setSpacing(8);
    bar->addWidget(modeLabel_ = textLabel("plot_mode", ""));
    bar->addWidget(mode_ = new QComboBox);
    bar->addWidget(separator_ = new QComboBox);
    mode_->setObjectName("DashMode");
    separator_->setObjectName("DashSeparator");
    mode_->addItems(modes);
    separator_->addItems(separators);
    bar->addWidget(regex_ = new QLineEdit, 1);
    bar->addWidget(header_ = new QLineEdit);
    header_->setMaximumWidth(110);
    bar->addWidget(fields_ = new QLineEdit, 1);
    fields_->setToolTip(tipHtml(Frames::types().join(' ')));
    regex_->setObjectName("DashRegex");
    fields_->setObjectName("DashFields");
    header_->setObjectName("DashHeader");
    bar->addSpacing(8);
    bar->addWidget(pause_ = command("plot_pause", "PlotGhostBtn"));
    bar->addWidget(clear_ = command("plot_clear", "PlotGhostBtn"));
    bar->addWidget(help_ = new QPushButton("?"));
    help_->setObjectName("PlotHelpBtn");
    help_->setFixedSize(26, 26);
    help_->setCursor(Qt::PointingHandCursor);
    outer->addLayout(bar);
    auto *row = new QHBoxLayout;
    row->setSpacing(8);
    row->addWidget(limitLabel_ = textLabel("dash_thresh", ""));
    row->addWidget(limits_ = new QLineEdit, 1);
    limits_->setObjectName("DashThresholds");
    row->addWidget(kindLabel_ = textLabel("dash_widget", ""));
    row->addWidget(kind_ = new QComboBox);
    kind_->setObjectName("DashWidget");
    kind_->addItems(kinds);
#ifdef Q_OS_WIN
    /* Fusion 在 Qt 6 下额外保留了一行字距，沿用原版 96 DPI 的逻辑行高。 */
    for (auto *box : {mode_, separator_, kind_})
        box->setFixedHeight(22);
    pause_->setFixedHeight(25);
    clear_->setFixedHeight(25);
#endif
    outer->addLayout(row);
    scroll_ = new QScrollArea;
    scroll_->setObjectName("DashScroll");
    scroll_->setWidget(host_ = new QWidget);
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->viewport()->installEventFilter(this);
    outer->addWidget(scroll_, 1);
    hint_ = textLabel("dash_hint", "MsHint");
    hint_->setWordWrap(true);
#ifdef Q_OS_WIN
    hint_->setStyleSheet("font:11px 'Segoe UI'");
#endif
    outer->addWidget(hint_);
    error_ = new QLabel(this);
    error_->setObjectName("DashError");
    error_->setAttribute(Qt::WA_TransparentForMouseEvents);
    error_->setWordWrap(true);
    error_->hide();
    dismiss_.setSingleShot(true);
    connect(&dismiss_, &QTimer::timeout, error_, &QWidget::hide);

    connect(mode_, &QComboBox::currentIndexChanged, this, &DashboardTools::configure);
    connect(separator_, &QComboBox::currentIndexChanged, this, &DashboardTools::configure);
    for (auto *edit : {regex_, fields_, header_})
        connect(edit, &QLineEdit::editingFinished, this, &DashboardTools::configure);
    connect(kind_, &QComboBox::currentIndexChanged, this, &DashboardTools::persist);
    connect(limits_, &QLineEdit::editingFinished, this, &DashboardTools::persist);
    connect(clear_, &QPushButton::clicked, this, &DashboardTools::clearTiles);
    connect(pause_, &QPushButton::clicked, this, [this] {
        paused_ = !paused_;
        parser_.reset();
        pause_->setProperty("ui_key", paused_ ? "plot_resume" : "plot_pause");
        pause_->setText(trKey(pause_->property("ui_key").toString()));
    });
    connect(help_, &QPushButton::clicked, this, [this] { recordHelp(this, "dash"); });
    connect(&timer_, &QTimer::timeout, this, &DashboardTools::updateTiles);
    connect(&blink_, &QTimer::timeout, this, [this] { phase_ = !phase_; updateTiles(); });
    if (frames) {
        connect(frames, &FrameTools::frameReady, this, [this](int index, const QByteArray &data) {
            received(index, false, data);
        });
    } else {
        connect(&sessions_, &SessionStore::traffic, this, &DashboardTools::received);
    }
    const auto prune = [this] { parser_.sync(sessions_.current()); };
    connect(&sessions_, &SessionStore::changed, this, prune);
    connect(&sessions_, &SessionStore::linkUpdated, this, prune);
    reload();
    refresh();
}

void DashboardTools::showDialog()
{
    if (parentWidget() && parentWidget()->testAttribute(Qt::WA_DontShowOnScreen))
        setAttribute(Qt::WA_DontShowOnScreen);
    showNormal();
    raise();
    activateWindow();
}

void DashboardTools::refresh()
{
    setWindowTitle(trKey("dash_title"));
    for (auto *label : {modeLabel_, limitLabel_, kindLabel_, hint_})
        label->setText(trKey(label->property("ui_key").toString()));
    for (int i = 0; i < modes.size(); ++i)
        mode_->setItemText(i, trKey("plot_mode_" + modes.at(i)));
    for (int i = 0; i < separators.size(); ++i)
        separator_->setItemText(i, trKey("plot_sep_" + separators.at(i)));
    for (int i = 0; i < kinds.size(); ++i)
        kind_->setItemText(i, trKey("dash_widget_" + kinds.at(i)));
    regex_->setPlaceholderText(trKey("plot_regex_ph"));
    header_->setPlaceholderText(trKey("plot_header_ph"));
    fields_->setPlaceholderText(trKey("plot_fields_ph"));
    limits_->setPlaceholderText(trKey("dash_thresh_ph"));
    pause_->setText(trKey(paused_ ? "plot_resume" : "plot_pause"));
    clear_->setText(trKey("plot_clear"));
    help_->setToolTip(tipHtml(trKey("plot_help_btn")));
    const QColor alarm(uiColor("danger"));
    setStyleSheet(uiColor("dialog_style") + QString(
        "QPushButton#PlotGhostBtn{background:%1;color:%2;border:1px solid %3;border-radius:6px;"
        "font:12px 'Segoe UI';padding:4px 12px} QPushButton#PlotGhostBtn:hover{background:%4}"
        "QPushButton#PlotHelpBtn{background:transparent;color:%5;border:1px solid %3;border-radius:13px;"
        "font:bold 13px 'Segoe UI'} QPushButton#PlotHelpBtn:hover{background:%4;color:%6}"
        "QScrollArea#DashScroll{background:transparent;border:0}"
        "QScrollArea#DashScroll>QWidget>QWidget{background:transparent}"
        "QFrame#DashTile{background:%7;border:1px solid %3;border-radius:10px}"
        "QFrame#DashTile[state=warn]{background:%8;border-color:#E6A23C}"
        "QFrame#DashTile[state=alert]{background:%9;border-color:%10}"
        "QFrame#DashTile[state=alert2]{background:%11;border-color:%10}"
        "QLabel#DashError{background:%7;color:%10;border:1px solid %10;border-radius:6px;padding:8px}"
        "QLabel#DashName{color:%5;font:12px 'Segoe UI'}"
        "QLabel#DashVal{color:%2;font:600 26px 'Segoe UI'}"
        "QLabel#DashUnit{color:%5;font:12px 'Segoe UI';padding-bottom:4px}"
        "QFrame#DashTile[state=warn] QLabel#DashVal{color:#E6A23C}"
        "QFrame#DashTile[state=alert] QLabel#DashVal,QFrame#DashTile[state=alert2] QLabel#DashVal{color:%10}")
        .arg(uiColor("input_bg"), uiColor("text"), uiColor("separator"), uiColor("ghost_hover"),
             uiColor("text_sec"), uiColor("accent"), uiColor("card_bg"), mixed(QColor(warningColor), .2),
             mixed(alarm, .2), alarm.name(), mixed(alarm, .42)));
    appearance().styleCombos(this);
    for (auto *tile : std::as_const(tiles_))
        tile->dirty = true;
    updateTiles();
}

void DashboardTools::reload()
{
    const QScopedValueRollback<bool> guard(loading_, true);
    const auto cfg = Dashboard::read(settings_);
    mode_->setCurrentIndex(qBound(0, cfg.value("dash_mode").toInt(), 2));
    separator_->setCurrentIndex(qBound(0, cfg.value("dash_sep").toInt(), 4));
    regex_->setText(cfg.value("dash_regex").toString());
    fields_->setText(cfg.value("dash_fields").toString());
    header_->setText(cfg.value("dash_header").toString());
    limits_->setText(cfg.value("dash_thresholds").toString());
    thresholds_ = Dashboard::thresholds(limits_->text());
    kind_->setCurrentIndex(qMax(0, int(kinds.indexOf(cfg.value("dash_widget").toString().trimmed().toLower()))));
    configure();
}

void DashboardTools::stopAll()
{
    hide();
    parser_.reset();
}

void DashboardTools::samples(const QString &id, const QVariantMap &values)
{
    if (paused_ || !isVisible() || id != sessions_.current().id)
        return;
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        bool ok;
        const auto value = it.value().toDouble(&ok);
        if (ok)
            acceptValue(it.key(), value);
    }
}

void DashboardTools::named(const QString &id, const QVariantList &rows)
{
    feedRows(id, rows, false);
}

void DashboardTools::replay(const QString &id, const QVariantMap &row)
{
    feedRows(id, {row}, true);
}

/**
 * feedRows() - 按设备中心的标签选择分发结构化读数
 * @id: 采样来源会话
 * @rows: 设备样本或单个回放样本
 * @replaying: 回放时在未选择标签的情况下接收全部数值
 */
void DashboardTools::feedRows(const QString &id, const QVariantList &rows, bool replaying)
{
    if (!isVisible() || paused_ || id != sessions_.current().id)
        return;
    const auto tags = QJsonDocument::fromJson(settings_.value("device_dash_tags").toByteArray())
                          .toVariant().toStringList();
    for (const auto &item : rows) {
        const auto row = item.toMap();
        const auto name = row.value("tag").toString();
        if (!tags.contains(name) && !(tags.isEmpty() && replaying))
            continue;
        const auto value = row.value("value");
        if (value.typeId() != QMetaType::QString && value.isValid())
            acceptValue(name, value.toDouble(), row);
    }
}

/**
 * received() - 分离不同 TCP 客户端的未完成行并解析活动接收流
 * @index: 信号同步分派时的会话下标
 * @tx: 发送数据为真，应跳过
 * @bytes: 已入账的完整字节块
 */
void DashboardTools::received(int index, bool tx, const QByteArray &bytes)
{
    if (tx || !isVisible() || paused_ || index != sessions_.currentIndex())
        return;
    const auto &s = sessions_.at(index);
    parser_.feed(s, bytes, [this](const QVector<double> &row, const QStringList &names) {
        for (int i = 0; i < row.size(); ++i) {
            if (std::isfinite(row.at(i)))
                acceptValue(i < names.size() ? names.at(i) : QString("CH%1").arg(i + 1), row.at(i));
        }
    });
}

/**
 * acceptValue() - 复用已有卡片，最多创建 64 张
 * @name: 非空通道标签
 * @value: 最新数值
 * @meta: 来自寄存器或回放时携带的单位和阈值等级
 */
void DashboardTools::acceptValue(const QString &name, double value, const QVariantMap &meta)
{
    if (name.isEmpty() || !std::isfinite(value))
        return;
    auto *tile = tiles_.value(name);
    if (!tile) {
        if (tiles_.size() >= maxTiles)
            return;
        tile = new DashboardTile(host_, name);
        tiles_.insert(name, tile);
        order_.append(name);
        arrange();
    }
    tile->value = value;
    tile->dirty = true;
    if (!meta.isEmpty()) {
        tile->deviceLevel = meta.value("level").toString();
        const auto unit = meta.value("unit").toString();
        if (!unit.isEmpty())
            tile->deviceUnit = unit;
    }
}

/**
 * configure() - 重新建立相应模式的解析器，仅用户更改时写回配置
 */
void DashboardTools::configure()
{
    const int mode = mode_->currentIndex();
    separator_->setVisible(mode == 0);
    regex_->setVisible(mode == 1);
    fields_->setVisible(mode == 2);
    header_->setVisible(mode == 2);
    clearTiles();
    const auto error = parser_.configure(mode, separator_->currentIndex(), regex_->text(),
                                         header_->text(), fields_->text());
    dismiss_.stop();
    error_->hide();
    if (!error.isEmpty() && !loading_ && isVisible()) {
        error_->setText(trKey(error));
        error_->setMaximumWidth(width() - 32);
        error_->adjustSize();
        error_->move((width() - error_->width()) / 2, scroll_->y() + 12);
        error_->show();
        error_->raise();
        dismiss_.start(3500);
    }
    persist();
}

/**
 * persist() - 同步显示种类和阈值，不破坏已收到的数值与解析残片
 */
void DashboardTools::persist()
{
    if (loading_)
        return;
    Dashboard::save(settings_, {{"dash_mode", mode_->currentIndex()}, {"dash_sep", separator_->currentIndex()},
                                {"dash_header", header_->text()}, {"dash_fields", fields_->text()},
                                {"dash_regex", regex_->text()}, {"dash_thresholds", limits_->text()},
                                {"dash_widget", kinds.value(kind_->currentIndex())}});
    thresholds_ = Dashboard::thresholds(limits_->text());
    for (auto *tile : std::as_const(tiles_))
        tile->dirty = true;
    updateTiles();
}

/**
 * clearTiles() - 清空全部通道和值并复位流边界
 */
void DashboardTools::clearTiles()
{
    parser_.reset();
    qDeleteAll(tiles_);
    tiles_.clear();
    order_.clear();
    arrange();
}

/**
 * arrange() - 按可用宽度和通道首次出现的顺序自动换行
 */
void DashboardTools::arrange()
{
    const int columns = qMax(1, (scroll_->viewport()->width() + 6) / 178);
    for (int i = 0; i < order_.size(); ++i)
        tiles_.value(order_.at(i))->move(2 + (i % columns) * 178, 2 + (i / columns) * 120);
    host_->setMinimumHeight(qMax(0, int((order_.size() + columns - 1) / columns) * 120 - 6));
}

/**
 * updateTiles() - 对最近改变的读数执行一次显示更新
 */
void DashboardTools::updateTiles()
{
    for (auto it = tiles_.cbegin(); it != tiles_.cend(); ++it)
        it.value()->display(kind_->currentIndex(), thresholds_.value(it.key()), phase_);
}

/**
 * eventFilter() - 可视区域宽度变化后重排仪表
 * @watched: 受监控的视口
 * @event: Qt 借用的事件
 *
 * Return: 保留父类的事件处理结果。
 */
bool DashboardTools::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == scroll_->viewport() && event->type() == QEvent::Resize)
        arrange();
    return QDialog::eventFilter(watched, event);
}

/**
 * showEvent() - 恢复每秒十次合并刷新及每半秒一次的告警闪烁
 * @event: Qt 借用的显示事件
 */
void DashboardTools::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    timer_.start(100);
    blink_.start(500);
    arrange();
}

/**
 * hideEvent() - 离开仪表时暂停定时器，丢弃解析残片
 * @event: Qt 借用的隐藏事件
 */
void DashboardTools::hideEvent(QHideEvent *event)
{
    timer_.stop();
    blink_.stop();
    dismiss_.stop();
    error_->hide();
    parser_.reset();
    QDialog::hideEvent(event);
}
