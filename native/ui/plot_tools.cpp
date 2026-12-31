/*
 * plot_tools.cpp - 波形和 I/O 速率曲线的实时绘制、查看与导出。
 * 接收信号只更新有限窗口，绘制由可见窗口的定时器合并。
 */
#include "ui/plot_tools.h"
#include "ui/frame_tools.h"
#include "session/session_store.h"
#include "ui/appearance.h"
#include "ui/controls.h"
#include <QCheckBox>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QSet>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSaveFile>
#include <QScrollArea>
#include <QSettings>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <limits>

namespace {
const QStringList rateTags{"rx_Bps", "tx_Bps", "rx_pps", "tx_pps"};
constexpr auto plotWindowFlags = Qt::Window | Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint
                             | Qt::WindowCloseButtonHint | Qt::WindowSystemMenuHint | Qt::WindowTitleHint;

/**
 * struct Scale - 使用局部单位表示一个坐标轴的可见区间，避免极值跨度溢出
 * @unit: 每个局部单位对应的实际数值
 * @low: 左端或下端，局部单位
 * @high: 右端或上端，局部单位
 */
struct Scale {
    double unit = 1, low = 0, high = 1;

    /**
     * fit() - 以数据上下界和留白计算初始范围
     * @a: 最小值，无数据时为正无穷
     * @b: 最大值，无数据时为负无穷
     * @padding: 两侧留白占数据跨度的比例
     */
    void fit(double a, double b, double padding)
    {
        if (a > b) {
            *this = {};
            return;
        }
        const auto magnitude = qMax(qAbs(a), qAbs(b));
        unit = magnitude > 1e100 || (magnitude > 0 && magnitude < 1e-100) ? magnitude : 1.;
        a /= unit;
        b /= unit;
        const double margin = qMax((b - a) * padding, magnitude / unit * 1e-15);
        const double extra = a == b ? qMax(.5, qAbs(a) * .05) : margin;
        low = a - extra;
        high = b + extra;
    }

    /**
     * fraction() - 将真实数值映射到坐标轴上的相对位置
     * @value: 原始数据坐标
     *
     * Return: 从下界起算的比例，截断极远的屏幕外坐标。
     */
    double fraction(double value) const
    {
        return std::clamp((value / unit - low) / (high - low), -1000., 1000.);
    }

    /**
     * valueAt() - 将鼠标位置还原为采样单位
     * @portion: 在坐标轴上的相对位置
     *
     * Return: 实际坐标，超过浮点范围时取同号有限极值。
     */
    double valueAt(double portion) const
    {
        constexpr auto bound = std::numeric_limits<double>::max();
        return std::clamp((low + portion * (high - low)) * unit, -bound, bound);
    }

    /**
     * transform() - 围绕参考点缩放并平移区间
     * @factor: 正数，小于 1 表示放大
     * @anchor: 参考点的相对位置
     * @shift: 平移量占当前可视范围的比例
     */
    void transform(double factor, double anchor, double shift)
    {
        const double span = high - low;
        const double begin = low + (anchor * (1. - factor) + shift) * span;
        const double end = begin + factor * span;
        if (std::isfinite(begin) && std::isfinite(end)
            && end - begin > qMax(qAbs(begin), qAbs(end)) * 1e-14
            && end - begin > 1e-150 && end - begin < 1e150) {
            low = begin;
            high = end;
        }
    }
};

/**
 * fourDigits() - 格式化光标坐标和统计值
 * @value: 以采样单位表示的数值
 *
 * Return: 四位有效数字文本。
 */
QString fourDigits(double value)
{
    return QString::number(value, 'g', 4);
}

class PlotHint final : public QLabel {
public:
    /**
     * PlotHint() - 创建可换行的曲线提示或光标读数
     * @key: 说明的翻译键，空串表示使用实时读数
     */
    explicit PlotHint(const QString &key)
    {
        setObjectName("MsHint");
        setProperty("ui_key", key);
        setTextFormat(Qt::PlainText);
        setWordWrap(true);
    }

    /**
     * heightForWidth() - 按文本行数扣除 Windows Qt6 GDI 增加的行距
     * @width: 布局分配的宽度，逻辑像素
     *
     * Return: 保留旧版提示栏行高的逻辑像素数。
     */
    int heightForWidth(int width) const override
    {
        const int height = QLabel::heightForWidth(width);
#ifdef Q_OS_WIN
        if (fontMetrics().height() == 15)
            return height - 1 - height / 15;
#endif
        return height;
    }

    /**
     * minimumSizeHint() - 允许短光标文本使用单行高度
     *
     * Return: 仅压缩行距的最小尺寸。
     */
    QSize minimumSizeHint() const override
    {
        auto hint = QLabel::minimumSizeHint();
        hint.setHeight(qMin(hint.height(), heightForWidth(32767)));
        return hint;
    }
};
}

class PlotCanvas final : public QWidget {
public:
    /**
     * PlotCanvas() - 启用鼠标追踪和局部刷新
     * @owner: 持有本画布和全部采样通道的窗口
     */
    explicit PlotCanvas(PlotTools *owner) : QWidget(owner), dialog_(*owner)
    {
        setObjectName("plot_canvas");
        setFocusPolicy(Qt::ClickFocus);
        setMouseTracking(true);
        setAttribute(Qt::WA_OpaquePaintEvent);
    }

    /**
     * reset() - 回到自动缩放并清除旧的光标和统计
     */
    void reset()
    {
        manual_ = cursorVisible_ = false;
        if (dialog_.cursor_)
            dialog_.cursor_->clear();
        dialog_.dirty_ = true;
        update();
    }

private:
    /**
     * rebuild() - 按视图和通道勾选重新对齐数据并确定坐标轴范围
     */
    void rebuild()
    {
        dialog_.dirty_ = false;
        statsValid_ = false;
        selected_.clear();
        for (int i = 0; i < dialog_.channels_.size(); ++i)
            if (dialog_.channels_.at(i).toggle->isChecked())
                selected_.append(i);
        view_ = dialog_.view_->currentIndex();
        dual_ = view_ == 0 && dialog_.dual_->isChecked();
        derived_.clear();
        if (view_ == 1) {
            if (selected_.size() >= 2)
                derived_ = plotPairs(dialog_.channels_.at(selected_[0]).points,
                                     dialog_.channels_.at(selected_[1]).points);
            selected_.resize(qMin(1, int(selected_.size())));
        } else if (view_ == 2 && !selected_.isEmpty()) {
            derived_ = plotBins(dialog_.channels_.at(selected_[0]).points);
            selected_.resize(1);
        }
        if (manual_)
            return;
        constexpr double inf = std::numeric_limits<double>::infinity();
        double xmin = inf, xmax = -inf, ymin[] = {inf, inf}, ymax[] = {-inf, -inf};
        for (int i : std::as_const(selected_)) {
            const int right = dual_ && i > 0;
            for (const auto &point : series(i)) {
                xmin = qMin(xmin, point.x);
                xmax = qMax(xmax, point.x);
                ymin[right] = qMin(ymin[right], point.value);
                ymax[right] = qMax(ymax[right], point.value);
            }
        }
        if (view_ == 2 && xmin <= xmax)
            ymin[0] = 0;
        x_.fit(xmin, xmax, view_ == 2 ? .065 : .035);
        for (int i = 0; i < 2; ++i)
            y_[i].fit(ymin[i], ymax[i], .055);
    }

    /**
     * series() - 取得可见曲线或视图计算结果
     * @index: 已勾选的通道下标
     *
     * Return: 重建或样本变更前有效的点集引用。
     */
    const PlotSeries &series(int index) const
    {
        return view_ ? derived_ : dialog_.channels_.at(index).points;
    }

    /**
     * mapPoint() - 转换到画布的逻辑像素
     * @point: 当前视图的数据点
     * @channel: 原通道下标，用于选择双 Y 轴
     *
     * Return: 画布内的浮点位置，允许落在绘图区之外。
     */
    QPointF mapPoint(const PlotSample &point, int channel) const
    {
        return {area_.left() + x_.fraction(point.x) * area_.width(),
                area_.bottom() - y_[dual_ && channel > 0].fraction(point.value) * area_.height()};
    }

    /**
     * drawScale() - 绘制主次网格与原始单位刻度
     * @p: 当前绘制事件持有的画笔
     * @scale: 待绘制坐标轴
     * @edge: 下、左或右边界
     */
    void drawScale(QPainter &p, const Scale &scale, Qt::Edge edge)
    {
        const bool bottom = edge == Qt::BottomEdge;
        const double span = scale.high - scale.low;
        const double length = bottom ? area_.width() : area_.height();
        const double nominal = span / qMax(2., length / (bottom ? 80. : 60.));
        const double power = std::pow(10., std::floor(std::log10(nominal)));
        const double step = nominal <= power ? power : nominal <= 2 * power ? 2 * power
                            : nominal <= 5 * power ? 5 * power : 10 * power;
        if (step <= 0 || !std::isfinite(step))
            return;
        const double start = std::ceil(scale.low / step) * step;
        const QColor separator(uiColor("separator")), text(uiColor("text"));
        const QFontMetrics fm(p.font());
        const int ticks = int(span / step) + 2;
        for (int i = -4; i < ticks * 5; ++i) {
            const double local = start + step * i / 5.;
            const double ratio = (local - scale.low) / span;
            if (ratio < 0 || ratio > 1)
                continue;
            const double pos = bottom ? area_.left() + ratio * length : area_.bottom() - ratio * length;
            const bool major = i % 5 == 0;
            if (edge != Qt::RightEdge) {
                auto grid = separator;
                grid.setAlphaF(grid.alphaF() * (major ? .3 : .13));
                p.setPen(grid);
                if (bottom)
                    p.drawLine(QPointF(pos, area_.top()), QPointF(pos, area_.bottom()));
                else
                    p.drawLine(QPointF(area_.left(), pos), QPointF(area_.right(), pos));
            }
            if (!major)
                continue;
            const double value = qAbs(local) < step * 1.e-9 ? 0 : local * scale.unit;
            if (!std::isfinite(value))
                continue;
            const auto label = QString::number(value, 'g', 5);
            const int width = fm.horizontalAdvance(label);
            p.setPen(text);
            if (bottom) {
                if (pos - .5 * width > area_.left() && pos + .5 * width < area_.right())
                    p.drawText(QRectF(pos - width * .5 - 2, area_.bottom() + 1, width + 4, 16),
                               Qt::AlignCenter, label);
            } else if (pos - 7 > area_.top() && pos + 7 < area_.bottom()) {
                const bool left = edge == Qt::LeftEdge;
                p.drawText(QRectF(left ? 0 : area_.right() + 4, pos - 8,
                                  left ? area_.left() - 4 : this->width() - area_.right() - 4, 16),
                           (left ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter, label);
            }
        }
    }

    /**
     * paintEvent() - 在一次合并重绘内画完坐标轴、当前数据和十字光标
     * @event: Qt 提供的重绘区域
     */
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event);
        if (dialog_.dirty_)
            rebuild();
        QPainter p(this);
        p.fillRect(rect(), QColor(uiColor("card_bg")));
        p.setFont(uiFont(10));
        const auto axisWidth = [&p](const Scale &scale) {
            const QFontMetrics fm(p.font());
            const auto lo = fm.horizontalAdvance(fourDigits(scale.valueAt(0)));
            const auto hi = fm.horizontalAdvance(fourDigits(scale.valueAt(1)));
            return qMax(22, qMax(lo, hi) + 7);
        };
        const int left = axisWidth(y_[0]), right = dual_ ? axisWidth(y_[1]) : 1;
        area_ = QRectF(left, 1, width() - left - right, height() - 43);
        if (area_.width() <= 0 || area_.height() <= 0)
            return;
        drawScale(p, x_, Qt::BottomEdge);
        drawScale(p, y_[0], Qt::LeftEdge);
        if (dual_)
            drawScale(p, y_[1], Qt::RightEdge);
        p.setPen(QColor(uiColor("separator")));
        p.drawLine(area_.topLeft(), area_.bottomLeft());
        p.drawLine(area_.bottomLeft(), area_.bottomRight());
        if (dual_)
            p.drawLine(area_.topRight(), area_.bottomRight());
        p.setPen(QColor(uiColor("text")));
        p.drawText(QRectF(area_.left(), area_.bottom() + 20, area_.width(), 20),
                   Qt::AlignCenter, dialog_.axis_->currentText());

        p.setClipRect(area_);
        p.setRenderHint(QPainter::Antialiasing);
        for (int index : std::as_const(selected_)) {
            const auto &points = series(index);
            if (points.isEmpty())
                continue;
            const auto color = dialog_.channels_.at(index).color;
            if (view_ == 2) {
                const auto first = mapPoint(points.first(), index);
                const auto last = mapPoint(points.last(), index);
                const auto bar = points.size() > 1 ? .8 * (last.x() - first.x()) / (points.size() - 1)
                                                   : .48 * area_.width();
                const auto baseline = mapPoint({0, 0, 0}, index).y();
                for (const auto &bin : points) {
                    const auto pos = mapPoint(bin, index);
                    p.fillRect(QRectF(pos.x() - .5 * bar, pos.y(), bar, baseline - pos.y()), color);
                }
            } else if (points.size() == 1) {
                /* 只有起点的路径不会着色，首个样本不能等到下一秒才可见。 */
                p.setPen(QPen(color, 4, Qt::SolidLine, Qt::RoundCap));
                p.drawPoint(mapPoint(points.first(), index));
            } else {
                p.setPen(QPen(color, 2));
                QPainterPath path;
                path.moveTo(mapPoint(points.first(), index));
                for (qsizetype i = 1; i < points.size(); ++i)
                    path.lineTo(mapPoint(points.at(i), index));
                p.drawPath(path);
            }
        }
        if (cursorVisible_) {
            p.setPen(QPen(QColor("#888888"), 1, Qt::DashLine));
            p.drawLine(QPointF(mouse_.x(), area_.top()), QPointF(mouse_.x(), area_.bottom()));
            p.drawLine(QPointF(area_.left(), mouse_.y()), QPointF(area_.right(), mouse_.y()));
            updateCursor();
        }
    }

    /**
     * updateCursor() - 同步原始坐标和全部已勾选通道的窗口统计
     */
    void updateCursor()
    {
        if (!statsValid_) {
            QStringList parts;
            for (const auto &channel : std::as_const(dialog_.channels_)) {
                if (!channel.toggle->isChecked())
                    continue;
                const auto s = plotStats(channel.points);
                if (s.count)
                    parts << QString("%1: n=%2 min=%3 max=%4 mean=%5 std=%6")
                                 .arg(channel.toggle->text(), QString::number(s.count),
                                      fourDigits(s.minimum), fourDigits(s.maximum),
                                      fourDigits(s.mean), fourDigits(s.deviation));
            }
            statistics_ = parts.isEmpty() ? QString() : "  |  " + parts.join("  ");
            statsValid_ = true;
        }
        const auto x = x_.valueAt((mouse_.x() - area_.left()) / area_.width());
        const auto y = y_[0].valueAt((area_.bottom() - mouse_.y()) / area_.height());
        const auto label = trKey("plot_cursor_fmt").replace("{x:.4g}", fourDigits(x))
                               .replace("{y:.4g}", fourDigits(y)).replace("{stats}", statistics_);
        if (label != dialog_.cursor_->text())
            dialog_.cursor_->setText(label);
    }

    /**
     * mouseMoveEvent() - 平移可见范围并追踪鼠标
     * @event: 本次鼠标位置和按键
     */
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (area_.isEmpty())
            return;
        const auto pos = event->position();
        if (event->buttons() & Qt::LeftButton) {
            const auto delta = pos - mouse_;
            x_.transform(1, 0, -delta.x() / area_.width());
            for (auto &axis : y_)
                axis.transform(1, 0, delta.y() / area_.height());
            manual_ = true;
        }
        mouse_ = pos;
        cursorVisible_ = !dialog_.throughput_ && area_.contains(pos);
        if (!cursorVisible_)
            dialog_.cursor_->clear();
        update();
    }

    /**
     * leaveEvent() - 移出绘图区后隐藏十字线
     * @event: Qt 的离开事件
     */
    void leaveEvent(QEvent *event) override
    {
        cursorVisible_ = false;
        dialog_.cursor_->clear();
        update();
        QWidget::leaveEvent(event);
    }

    /**
     * mousePressEvent() - 记录平移起点，右键恢复自动范围
     * @event: 本次鼠标位置和按键
     */
    void mousePressEvent(QMouseEvent *event) override
    {
        mouse_ = event->position();
        if (event->button() == Qt::RightButton || event->button() == Qt::MiddleButton)
            reset();
    }

    /**
     * wheelEvent() - 绕指针缩放，刻度区域仅缩放对应轴
     * @event: 鼠标位置和滚轮增量
     */
    void wheelEvent(QWheelEvent *event) override
    {
        if (area_.isEmpty())
            return;
        const auto pos = event->position();
        const double factor = std::pow(.8, event->angleDelta().y() / 120.);
        if (pos.x() >= area_.left() && pos.x() <= area_.right())
            x_.transform(factor, (pos.x() - area_.left()) / area_.width(), 0);
        if (pos.y() <= area_.bottom())
            for (auto &axis : y_)
                axis.transform(factor, (area_.bottom() - pos.y()) / area_.height(), 0);
        manual_ = true;
        event->accept();
        update();
    }

    /**
     * mouseDoubleClickEvent() - 按屏幕距离选取最近的数据点并请求记录跳转
     * @event: 双击的画布位置
     */
    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton || dialog_.throughput_ || !area_.contains(event->position()))
            return;
        if (dialog_.dirty_)
            rebuild();
        double best = std::numeric_limits<double>::infinity();
        qint64 wall = 0;
        for (int index : std::as_const(selected_)) {
            for (const auto &point : series(index)) {
                if (point.wallMs <= 0)
                    continue;
                const auto distance = (mapPoint(point, index) - event->position()).manhattanLength();
                if (distance < best) {
                    best = distance;
                    wall = point.wallMs;
                }
            }
        }
        if (wall)
            emit dialog_.jumpRequested(wall);
    }

    PlotTools &dialog_;
    QVector<int> selected_;
    PlotSeries derived_;
    Scale x_, y_[2];
    QRectF area_;
    QPointF mouse_;
    QString statistics_;
    int view_ = 0;
    bool dual_ = false, manual_ = false, cursorVisible_ = false, statsValid_ = false;
};

PlotTools::PlotTools(QWidget *parent, QSettings &settings, SessionStore &sessions, FrameTools *frames)
    : QDialog(parent, plotWindowFlags), settings_(settings), sessions_(sessions)
{
    setObjectName("PlotDialog");
    setMinimumSize(640, 380);
    resize(880, 540);
    const auto receive = [this](int index, bool tx, const QByteArray &data) {
        if (tx || !isVisible() || paused_ || throughput_ || sessions_.currentIndex() != index)
            return;
        parser_.feed(sessions_.at(index), data, [this](const QVector<double> &values, const QStringList &names) {
            append(values, names, false);
        });
    };
    if (frames) {
        connect(frames, &FrameTools::frameReady, this, [receive](int index, const QByteArray &data) {
            receive(index, false, data);
        });
    } else {
        connect(&sessions_, &SessionStore::traffic, this, receive);
    }
    connect(&sessions_, &SessionStore::linkUpdated, this, [this] {
        parser_.sync(sessions_.current());
    });
    connect(&sessions_, &SessionStore::changed, this, [this] {
        if (!isVisible() || session_ == sessions_.current().id)
            return;
        parser_.reset();
        resetRates();
        if (throughput_) {
            for (const auto &name : rateTags)
                channels_[tags_.value(name)].points.clear();
            throughputTime_.invalidate();
            canvas_->reset();
        }
    });
    connect(&redraw_, &QTimer::timeout, this, [this] {
        if (dirty_)
            canvas_->update();
    });
    connect(&rates_, &QTimer::timeout, this, &PlotTools::tickRates);
}

void PlotTools::showDialog(bool throughput, const QList<quint64> &initialRates)
{
    if (!canvas_) {
        build();
        refresh();
        reload();
    }
    const bool first = !isVisible();
    const bool enterRates = throughput && !throughput_;
    setThroughput(throughput);
    refresh();
    if (first || enterRates) {
        resetRates();
        rates_.start(1000);
    }
    if (enterRates && !paused_) {
        /* 状态栏按收发方向排列，曲线按字节速率、包速率分组。 */
        append({double(initialRates.value(0)), double(initialRates.value(2)),
                double(initialRates.value(1)), double(initialRates.value(3))}, rateTags, true);
    }
    if (first)
        redraw_.start(33);
    show();
    if (first)
        canvas_->setFocus(Qt::OtherFocusReason);
    raise();
    activateWindow();
}

/**
 * build() - 构造原版顺序的工具栏、曲线区、通道栏和提示
 */
void PlotTools::build()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);
    auto *bar = new QHBoxLayout;
    bar->setSpacing(8);
    root->addLayout(bar);

    const auto combo = [bar](const QString &key) {
        auto *box = new QComboBox;
        box->setObjectName(key);
        box->setFixedHeight(22);
        bar->addWidget(box);
        return box;
    };
    const auto edit = [bar](const QString &key, int stretch) {
        auto *field = new QLineEdit;
        field->setObjectName(key);
        bar->addWidget(field, stretch);
        return field;
    };
    bar->addWidget(textLabel("plot_mode", ""));
    mode_ = combo("plot_mode");
    separator_ = combo("plot_sep");
    regex_ = edit("plot_regex", 1);
    header_ = edit("plot_hex_header", 0);
    header_->setMaximumWidth(120);
    fields_ = edit("plot_hex_fields", 1);
    fields_->setToolTip(tipHtml(Frames::types().join(' ')));
    bar->addWidget(textLabel("plot_window", ""));
    limit_ = combo("plot_maxpts");
    limit_->setMinimumWidth(64);
    for (int points : {200, 500, 1000, 2000, 5000})
        limit_->addItem(QString::number(points), points);
    bar->addWidget(textLabel("plot_xaxis", ""));
    axis_ = combo("plot_xaxis");
    viewLabel_ = textLabel("plot_view", "");
    bar->addWidget(viewLabel_);
    view_ = combo("plot_view");
    view_->setMinimumWidth(72);
    dual_ = new QCheckBox;
    dual_->setObjectName("plot_dual_y");
    bar->addWidget(dual_);
    bar->addSpacing(8);
    pause_ = command("plot_pause", "PlotGhostBtn");
    auto *wipe = command("plot_clear", "PlotGhostBtn");
    auto *saveCsv = command("plot_export", "PlotGhostBtn");
    help_ = new QPushButton("?");
    help_->setObjectName("PlotHelpBtn");
    help_->setFixedSize(26, 26);
    help_->setCursor(Qt::PointingHandCursor);
    for (auto *button : {pause_, wipe, saveCsv, help_}) {
        button->setAutoDefault(false);
        if (button != help_)
            button->setFixedHeight(25);
        bar->addWidget(button);
    }

    canvas_ = new PlotCanvas(this);
    root->addWidget(canvas_, 1);
    auto *panel = new QWidget;
    legend_ = new QHBoxLayout(panel);
    legend_->setContentsMargins(2, 0, 2, 0);
    legend_->setSpacing(12);
    legend_->addStretch(1);
    auto *scroll = new QScrollArea;
    scroll->setObjectName("PlotChScroll");
    scroll->setWidget(panel);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setFixedHeight(38);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->viewport()->setAutoFillBackground(false);
    panel->setAutoFillBackground(false);
    root->addWidget(scroll);
    root->addWidget(new PlotHint("plot_hint"));
    cursor_ = new PlotHint(QString());
    cursor_->setMinimumHeight(13);
    root->addWidget(cursor_);

    for (auto *box : {mode_, separator_})
        connect(box, &QComboBox::currentIndexChanged, this, [this] {
            if (!loading_)
                configure();
        });
    for (auto *field : {regex_, header_, fields_})
        connect(field, &QLineEdit::editingFinished, this, [this, field] {
            if (!loading_ && field->isModified()) {
                field->setModified(false);
                configure();
            }
        });
    connect(axis_, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (loading_)
            return;
        if (throughput_) {
            setThroughput(false);
            if (index == axis_->currentIndex())
                return;
            const QSignalBlocker block(axis_);
            axis_->setCurrentIndex(index);
        }
        clear();
        save();
    });
    const auto viewChanged = [this] {
        if (!loading_) {
            canvas_->reset();
            save();
        }
    };
    connect(view_, &QComboBox::currentIndexChanged, this, viewChanged);
    connect(dual_, &QCheckBox::toggled, this, viewChanged);
    connect(limit_, &QComboBox::currentIndexChanged, this, [this] {
        if (loading_)
            return;
        capacity_ = limit_->currentData().toInt();
        for (auto &channel : channels_)
            if (channel.points.size() > capacity_)
                channel.points.remove(0, channel.points.size() - capacity_);
        for (auto &points : savedPoints_)
            if (points.size() > capacity_)
                points.remove(0, points.size() - capacity_);
        dirty_ = true;
        save();
    });
    connect(pause_, &QPushButton::clicked, this, [this] {
        parser_.reset();
        paused_ = !paused_;
        pause_->setText(trKey(paused_ ? "plot_resume" : "plot_pause"));
    });
    connect(wipe, &QPushButton::clicked, this, &PlotTools::clear);
    connect(saveCsv, &QPushButton::clicked, this, [this] {
        if (channels_.isEmpty()) {
            emit notice(trKey("plot_no_data"), true);
            return;
        }
        const auto path = QFileDialog::getSaveFileName(this, trKey("plot_export_title"), "plot_data.csv",
                                                        "CSV (*.csv);;All Files (*)");
        if (!path.isEmpty())
            exportCsv(path);
    });
    connect(help_, &QPushButton::clicked, this, &PlotTools::help);
}

/**
 * save() - 写入旧版配置键，临时速率视图保留普通波形选项
 */
void PlotTools::save()
{
    if (loading_ || !canvas_)
        return;
    settings_.setValue("plot_mode", mode_->currentIndex());
    settings_.setValue("plot_sep", separator_->currentIndex());
    for (auto *field : {regex_, header_, fields_})
        settings_.setValue(field->objectName(), field->text());
    settings_.setValue("plot_maxpts", capacity_);
    settings_.setValue("plot_view", throughput_ ? savedView_ : view_->currentIndex());
    settings_.setValue("plot_xaxis", throughput_ ? savedAxis_ : axis_->currentIndex());
    settings_.setValue("plot_dual_y", throughput_ ? savedDual_ : dual_->isChecked());
}

void PlotTools::reload()
{
    if (!canvas_)
        return;
    setThroughput(false);
    loading_ = true;
    for (auto *box : {mode_, separator_, axis_, view_})
        box->setCurrentIndex(qBound(0, settings_.value(box->objectName(), 0).toInt(), box->count() - 1));
    for (auto *field : {regex_, header_, fields_})
        field->setText(settings_.value(field->objectName()).toString());
    const auto capacity = limit_->findData(settings_.value("plot_maxpts", 1000).toInt());
    limit_->setCurrentIndex(capacity >= 0 ? capacity : 2);
    capacity_ = limit_->currentData().toInt();
    const auto dual = settings_.value("plot_dual_y").toString().toLower();
    dual_->setChecked(dual == "1" || dual == "true" || dual == "yes");
    configure();
    loading_ = false;
}

/**
 * configure() - 切换解析控件并防止新旧列含义混用
 */
void PlotTools::configure()
{
    clear();
    const int mode = mode_->currentIndex();
    separator_->setVisible(mode == 0);
    regex_->setVisible(mode == 1);
    header_->setVisible(mode == 2);
    fields_->setVisible(mode == 2);
    const auto error = parser_.configure(mode, separator_->currentIndex(), regex_->text(),
                                         header_->text(), fields_->text());
    if (!error.isEmpty() && !loading_)
        emit notice(trKey(error), true);
    save();
}

/**
 * clear() - 放弃临时视图和所有普通采样，重置横轴起点与未完成行
 */
void PlotTools::clear()
{
    setThroughput(false);
    for (auto &channel : channels_)
        delete channel.toggle;
    channels_.clear();
    positions_.clear();
    tags_.clear();
    sequence_ = 0;
    time_.invalidate();
    parser_.reset();
    canvas_->reset();
}

/**
 * setThroughput() - 临时切换至速率通道或还原之前的采样和选择
 * @enabled: 为真时进入 I/O Graph，重复请求不清除新数据
 */
void PlotTools::setThroughput(bool enabled)
{
    if (enabled == throughput_)
        return;
    const QSignalBlocker axisBlock(axis_), viewBlock(view_), dualBlock(dual_);
    parser_.reset();
    throughput_ = enabled;
    dual_->setEnabled(!enabled);
    view_->setEnabled(!enabled);
    viewLabel_->setEnabled(!enabled);
    if (enabled) {
        savedAxis_ = axis_->currentIndex();
        savedDual_ = dual_->isChecked();
        savedView_ = view_->currentIndex();
        axis_->setCurrentIndex(1);
        view_->setCurrentIndex(0);
        dual_->setChecked(false);
        for (auto &channel : channels_) {
            savedPoints_.append(channel.points);
            savedChecks_.append(channel.toggle->isChecked());
            channel.toggle->setChecked(false);
        }
        for (const auto &tag : rateTags) {
            const auto index = channel(-1, tag);
            channels_[index].points.clear();
            channels_[index].toggle->setChecked(true);
        }
        throughputTime_.invalidate();
    } else {
        axis_->setCurrentIndex(savedAxis_);
        dual_->setChecked(savedDual_);
        view_->setCurrentIndex(savedView_);
        for (int i = 0; i < channels_.size(); ++i) {
            channels_[i].points = savedPoints_.value(i);
            channels_[i].toggle->setChecked(savedChecks_.value(i));
        }
        savedPoints_.clear();
        savedChecks_.clear();
    }
    canvas_->reset();
}

/**
 * resetRates() - 从活动会话的当前累计计数开始新一段速率计算
 */
void PlotTools::resetRates()
{
    const auto &session = sessions_.current();
    session_ = session.id;
    counters_ = {session.rxBytes, session.txBytes, session.rxPackets, session.txPackets};
    rateTime_.start();
}

/**
 * tickRates() - 按真实采样间隔计算每秒字节数和包数，兼容计数清零
 */
void PlotTools::tickRates()
{
    const auto &session = sessions_.current();
    const std::array<quint64, 4> current{session.rxBytes, session.txBytes, session.rxPackets, session.txPackets};
    const auto seconds = rateTime_.nsecsElapsed() / 1.e9;
    if (!paused_ && session_ == session.id && seconds > 0) {
        QVector<double> values;
        for (int i = 0; i < 4; ++i)
            values.append(std::floor((current[i] - qMin(current[i], counters_[i])) / seconds));
        append(values, rateTags, true);
    }
    resetRates();
}

/**
 * channel() - 按位置或标签查找通道，首次出现时增加选择框
 * @position: 原始列的下标，命名通道传 -1
 * @name: 标签名或解析字段名，空时使用 CH 序号
 *
 * Return: 对应的通道下标。
 */
int PlotTools::channel(int position, const QString &name)
{
    const int known = position < 0 ? tags_.value(name, -1) : positions_.value(position, -1);
    if (known >= 0)
        return known;
    const int index = int(channels_.size());
    auto *toggle = new QCheckBox(name.isEmpty() ? QString("CH%1").arg(index + 1) : name);
    toggle->setChecked(true);
    toggle->setObjectName("plot_channel");
    legend_->insertWidget(legend_->count() - 1, toggle);
    channels_.append(Channel{{}, toggle, {}});
    refreshColor(index);
    if (position < 0)
        tags_.insert(name, index);
    else
        positions_.insert(position, index);
    connect(toggle, &QCheckBox::toggled, this, [this] {
        dirty_ = true;
        canvas_->update();
    });
    return index;
}

/**
 * append() - 同一行或响应使用同一个横坐标，缺失数据保留列号
 * @values: 按原始列排列的值，非有限值不画点
 * @names: 空列表、对应字段名或标签
 * @named: 为真时按标签查找，与位置列独立
 * @timestampMs: 原样本 Unix 毫秒时间，负值时使用当前时间
 */
void PlotTools::append(const QVector<double> &values, const QStringList &names, bool named, qint64 timestampMs)
{
    auto &clock = throughput_ ? throughputTime_ : time_;
    const auto stamp = timestampMs < 0 ? QDateTime::currentMSecsSinceEpoch() : timestampMs;
    double x = 0;
    bool appended = false;
    for (int i = 0; i < values.size(); ++i) {
        if (!std::isfinite(values.at(i)))
            continue;
        const auto name = names.value(i);
        const bool rate = named && rateTags.contains(name);
        if ((named && name.isEmpty()) || (throughput_ && !rate))
            continue;
        if (!appended) {
            x = axis_->currentIndex() ? (clock.isValid() ? clock.nsecsElapsed() / 1.e9 : 0)
                                      : double(sequence_);
            if (!clock.isValid())
                clock.start();
            appended = true;
        }
        const auto index = channel(named ? -1 : i, name);
        auto &points = channels_[index].points;
        if (points.size() == capacity_)
            points.removeFirst();
        points.append({x, values.at(i), rate ? 0 : stamp});
    }
    if (appended) {
        if (!throughput_)
            ++sequence_;
        dirty_ = true;
    }
}

void PlotTools::deviceSamples(const QString &id, const QVariantList &rows)
{
    if (!isVisible() || paused_ || throughput_ || id != sessions_.current().id || rows.isEmpty())
        return;
    const auto tags = QJsonDocument::fromJson(settings_.value("device_plot_tags").toByteArray()).array();
    if (tags.isEmpty())
        return;
    QSet<QString> selected;
    for (const auto &tag : tags)
        selected.insert(tag.toString());
    QStringList names;
    QVector<double> numbers;
    qint64 stamp = -1;
    for (const auto &item : rows) {
        const auto row = item.toMap();
        const auto tag = row.value("tag").toString();
        if (!selected.contains(tag))
            continue;
        bool ok;
        const double value = row.value("value").toDouble(&ok);
        if (!ok || !std::isfinite(value))
            continue;
        const double seconds = row.value("timestamp", -1).toDouble();
        if (stamp < 0 && seconds > 0 && seconds < 9e15)
            stamp = qRound64(seconds * 1000.);
        names.append(tag);
        numbers.append(value);
    }
    append(numbers, names, true, stamp);
}

void PlotTools::samples(const QString &id, const QVariantMap &values, qint64 timestampMs)
{
    if (!isVisible() || paused_ || id != sessions_.current().id || values.isEmpty())
        return;
    QVector<double> numbers;
    for (const auto &value : values) {
        bool ok;
        const auto number = value.toDouble(&ok);
        numbers.append(ok ? number : qQNaN());
    }
    append(numbers, values.keys(), true, timestampMs);
}

/**
 * refreshColor() - 按通道顺序选择曲线和图例颜色
 * @index: 有效的通道下标
 */
void PlotTools::refreshColor(int index)
{
    static const QStringList normal{"#FF453A", "#32D74B", "#0A84FF", "#FF9F0A", "#BF5AF2",
                                    "#5AC8FA", "#FFD60A", "#FF2D55", "#30D158", "#64D2FF",
                                    "#AC8E68", "#8E8E93"};
    static const QStringList light{"#CD3027", "#138035", "#125CCA", "#B05800", "#9436BE",
                                   "#007991", "#907000", "#C01C58", "#007454", "#266BA0",
                                   "#825835", "#646476"};
    const auto &palette = isGlass() && uiColor("mode") != "dark" ? light : normal;
    auto &channel = channels_[index];
    channel.color = QColor(palette[index % palette.size()]);
    channel.toggle->setStyleSheet("color:" + channel.color.name() + ";font-weight:600;");
}

void PlotTools::refresh()
{
    if (!canvas_)
        return;
    setWindowTitle(trKey("plot_title"));
    for (auto *label : findChildren<QLabel *>()) {
        const auto key = label->property("ui_key").toString();
        if (!key.isEmpty())
            label->setText(trKey(key));
    }
    for (auto *button : findChildren<QPushButton *>("PlotGhostBtn"))
        button->setText(trKey(button->property("ui_key").toString()));
    pause_->setText(trKey(paused_ ? "plot_resume" : "plot_pause"));
    const auto choices = [](QComboBox *box, const QStringList &keys) {
        const QSignalBlocker block(box);
        for (int i = 0; i < keys.size(); ++i) {
            if (box->count() == i)
                box->addItem(trKey(keys.at(i)));
            else
                box->setItemText(i, trKey(keys.at(i)));
        }
    };
    choices(mode_, {"plot_mode_delim", "plot_mode_regex", "plot_mode_hex", "plot_mode_dlog"});
    choices(separator_, {"plot_sep_comma", "plot_sep_space", "plot_sep_tab", "plot_sep_semicolon", "plot_sep_auto"});
    choices(axis_, {"plot_x_index", "plot_x_time"});
    choices(view_, {"plot_view_wave", "plot_view_xy", "plot_view_hist"});
    regex_->setPlaceholderText(trKey("plot_regex_ph"));
    header_->setPlaceholderText(trKey("plot_header_ph"));
    fields_->setPlaceholderText(trKey("plot_fields_ph"));
    dual_->setText(trKey("plot_dual_y"));
    dual_->setToolTip(tipHtml(trKey("plot_dual_y_tip")));
    canvas_->setToolTip(tipHtml(trKey("plot_jump_tip")));
    help_->setToolTip(tipHtml(trKey("plot_help_btn")));
    if (cursor_->text().isEmpty() && !throughput_)
        cursor_->setText(trKey("plot_cursor_fmt").replace("{x:.4g}", "0").replace("{y:.4g}", "0")
                             .remove("{stats}"));

    const auto style = uiColor("dialog_style") + QStringLiteral(R"(
        QPushButton#PlotGhostBtn {
            background-color: %1; color: %2;
            border: 1px solid %3; border-radius: 6px;
            font-family: '%7'; font-size: 12px; padding: 4px 12px;
        }
        QPushButton#PlotGhostBtn:hover { background-color: %4; }
        QPushButton#PlotHelpBtn {
            background-color: transparent; color: %5;
            border: 1px solid %3; border-radius: 13px;
            font-family: '%7'; font-size: 13px; font-weight: bold;
        }
        QPushButton#PlotHelpBtn:hover { background-color: %4; color: %6; }
        QScrollArea#PlotChScroll { background: transparent; border: 0px; }
        QScrollArea#PlotChScroll > QWidget > QWidget { background: transparent; }
    )").arg(uiColor("input_bg"), uiColor("text"), uiColor("separator"), uiColor("ghost_hover"),
            uiColor("text_sec"), uiColor("accent"), uiFont(10).family());
    if (style != styleSheet())
        setStyleSheet(style);
    appearance().styleCombos(this);
    for (int i = 0; i < channels_.size(); ++i)
        refreshColor(i);
    dirty_ = true;
    canvas_->update();
}

/**
 * help() - 展示原版可选择和复制的富文本使用说明
 */
void PlotTools::help()
{
    QDialog dialog(this, plotWindowFlags);
    dialog.setWindowTitle(trKey("plot_help_title"));
    dialog.resize(760, 540);
    auto *root = new QVBoxLayout(&dialog);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(8);
    auto *label = new QLabel(trKey("plot_help"));
    label->setTextFormat(Qt::RichText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setWordWrap(true);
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
        QLabel { color:%2; background:transparent; font-size:12px; }
        QScrollArea { background:transparent; border:1px solid %3; border-radius:6px; }
        QScrollArea > QWidget > QWidget { background:transparent; }
        QPushButton#PlotGhostBtn { padding:5px 16px; }
    )").arg(uiColor("window_bg"), uiColor("text"), uiColor("separator")));
    dialog.exec();
}

/**
 * csvTitle() - 转义含逗号、换行或双引号的通道名
 * @text: 一列的原始标题
 *
 * Return: 以 UTF-8 编码的 CSV 标题字段。
 */
static QByteArray csvTitle(QString text)
{
    if (text.contains(',') || text.contains('"') || text.contains('\r') || text.contains('\n'))
        text = '"' + text.replace("\"", "\"\"") + '"';
    return text.toUtf8();
}

bool PlotTools::exportCsv(const QString &path)
{
    QVector<int> indices;
    QList<QByteArray> headers;
    qsizetype rows = 0;
    for (int i = 0; i < channels_.size(); ++i) {
        const auto &channel = channels_.at(i);
        const auto name = channel.toggle->text();
        if (throughput_ && (!rateTags.contains(name) || tags_.value(name, -1) != i))
            continue;
        indices.append(i);
        headers << csvTitle(name + "_x") << csvTitle(name);
        rows = qMax(rows, channel.points.size());
    }
    if (indices.isEmpty()) {
        emit notice(trKey("plot_no_data"), true);
        return false;
    }

    QSaveFile file(path);
    const auto write = [&file](const QByteArray &data) { return file.write(data) == data.size(); };
    bool ok = file.open(QIODevice::WriteOnly) && write("\xef\xbb\xbf" + headers.join(',') + "\r\n");
    for (qsizetype row = 0; ok && row < rows; ++row) {
        QByteArray line;
        for (int index : std::as_const(indices)) {
            if (!line.isEmpty())
                line += ',';
            const auto &points = channels_.at(index).points;
            if (row < points.size()) {
                const auto &point = points.at(row);
                line += QByteArray::number(point.x, 'g', QLocale::FloatingPointShortest);
                line += ',';
                line += QByteArray::number(point.value, 'g', QLocale::FloatingPointShortest);
            } else {
                line += ',';
            }
        }
        ok = write(line + "\r\n");
    }
    ok = ok && file.commit();
    emit notice(ok ? trKey("saved_to").replace("{path}", path)
                   : trKey("err_save_failed").replace("{e}", file.errorString()), !ok);
    return ok;
}

/**
 * hideEvent() - 退出窗口时保存普通波形配置，停止绘制和采样
 * @event: Qt 隐藏事件
 */
void PlotTools::hideEvent(QHideEvent *event)
{
    rates_.stop();
    redraw_.stop();
    parser_.reset();
    setThroughput(false);
    save();
    QDialog::hideEvent(event);
}

void PlotTools::stopAll()
{
    hide();
}
