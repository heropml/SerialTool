/*
 * appearance.cpp - 使用原版配色表绘制 Qt 6 窗口、玻璃背景和下拉预览。
 * 只在 GUI 线程访问窗口和位图，接收数据时复用缓存。
 */

#include "appearance.h"
#include "ui/resources.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QEvent>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QSettings>
#include <QStyleHints>
#include <QStyledItemDelegate>
#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#endif

#include <algorithm>
#include <cmath>

namespace {

/**
 * catalogue() - 读取构建时从原版导出的资源，整个进程只解析一次。
 *
 * Return: 所有窗口共享的只读配色表。缺失或非法资源属于构建错误。
 */
const QJsonObject &catalogue()
{
    static const QJsonObject data = [] {
        QFile resource(":/theme.json");
        if (!resource.open(QIODevice::ReadOnly))
            qFatal("Missing CommTool theme resource");
        const auto root = QJsonDocument::fromJson(resource.readAll()).object();
        if (!root.value("palettes").toObject().contains("default"))
            qFatal("Invalid CommTool theme resource");
        return root;
    }();
    return data;
}

/**
 * systemIsDark() - 查询桌面模式，兼容 Fusion 和 macOS 强制 Aqua 外观。
 *
 * Return: 系统偏好深色时返回 true，偏好不可用时取窗口调色板。
 */
bool systemIsDark()
{
#ifdef Q_OS_WIN
    QSettings preferences("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion"
                          "\\Themes\\Personalize", QSettings::NativeFormat);
    const QVariant light = preferences.value("AppsUseLightTheme");
    if (light.isValid())
        return !light.toBool();
#elif defined(Q_OS_MACOS)
    const QSettings preferences(QSettings::NativeFormat, QSettings::UserScope,
                                "Apple Global Domain");
    return preferences.value("AppleInterfaceStyle").toString() == "Dark";
#endif
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const auto scheme = QGuiApplication::styleHints()->colorScheme();
    if (scheme != Qt::ColorScheme::Unknown)
        return scheme == Qt::ColorScheme::Dark;
#endif
    return QGuiApplication::palette().color(QPalette::Window).lightness() < 128;
}

/**
 * resolvedId() - 将用户保存的 ID 和独立明暗偏好映射到实际配色。
 * @id: 原版配置中的主题 ID。
 * @mode: original、system、light 或 dark。
 *
 * Return: 配色表中实际使用的 ID，不回写配置。
 */
QString resolvedId(const QString &id, const QString &mode)
{
    const auto choices = catalogue().value("modes").toObject().value(id).toObject();
    if (choices.isEmpty())
        return "default";
    if (mode == "system")
        return choices.value(systemIsDark() ? "dark" : "light").toString();
    return choices.value(mode).toString(id);
}

/**
 * loadPalette() - 解析配色实例，月白的强调色随系统高亮色变化。
 * @resolved: 已解析的配色 ID。
 * @hue: 月白系统强调色的色相，0 至 359 度，-1 表示无彩色。
 *
 * Return: 含终端、控件和完整 QSS 的独立配色值。
 */
QJsonObject loadPalette(const QString &resolved, int hue = -1)
{
    auto result = catalogue().value("palettes").toObject().value(resolved).toObject();
    if (result.contains("hues")) {
        const auto tables = result.take("hues").toArray();
        for (auto it = result.begin(); it != result.end(); ++it) {
            QString value = it.value().toString();
            if (!value.contains('@'))
                continue;
            for (qsizetype i = 0; i < tables.size(); ++i) {
                const auto values = tables.at(i).toArray();
                value.replace(QString("@%1@").arg(i), values.at(hue < 0 ? 360 : hue).toString());
            }
            it.value() = value;
        }
    }
#ifndef Q_OS_WIN
    for (const QString key : {"style", "dialog_style"}) {
        auto style = result.value(key).toString();
        style.replace("'Segoe UI Symbol'", "'" + QFont::substitute("Segoe UI Symbol") + "'");
        style.replace("'Segoe UI'", "'" + uiFont(10).family() + "'");
        style.replace("'Consolas'", "'" + monoFont(10).family() + "'");
        result.insert(key, style);
    }
#endif
    if (!result.contains("ink"))
        result.insert("ink", result.value("accent"));
    return result;
}

/**
 * gradient() - 从原点到指定终点均匀插入色标。
 * @x: 终点横坐标，单位为逻辑像素。
 * @y: 终点纵坐标，单位为逻辑像素。
 * @colors: 顺序色标，至少两个。
 *
 * Return: 线性渐变画刷的颜色定义。
 */
QLinearGradient gradient(qreal x, qreal y, const QStringList &colors)
{
    QLinearGradient result(0, 0, x, y);
    for (qsizetype i = 0; i < colors.size(); ++i)
        result.setColorAt(qreal(i) / (colors.size() - 1), QColor(colors.at(i)));
    return result;
}

/**
 * glow() - 从指定颜色向外渐隐至透明。
 * @p: 当前背景画笔。
 * @x: 圆心横坐标，单位为逻辑像素。
 * @y: 圆心纵坐标，单位为逻辑像素。
 * @radius: 光晕半径，单位为逻辑像素。
 * @color: 中心颜色。
 */
void glow(QPainter &p, qreal x, qreal y, qreal radius, QColor color)
{
    QRadialGradient g(x, y, radius);
    g.setColorAt(0, color);
    color.setAlpha(0);
    g.setColorAt(1, color);
    p.fillRect(QRectF(x - radius, y - radius, radius * 2, radius * 2), g);
}

/**
 * paintArcs() - 绘制月白或极光的斜向渐变、弧线和高光。
 * @p: 当前背景画笔。
 * @w: 窗口宽度，单位为逻辑像素。
 * @h: 窗口高度，单位为逻辑像素。
 * @aurora: true 表示极光，false 表示月白。
 * @dark: 是否使用深色。
 */
void paintArcs(QPainter &p, qreal w, qreal h, bool aurora, bool dark)
{
    QStringList colors;
    if (aurora)
        colors = dark ? QStringList{"#06456D", "#171E42", "#4D2E88"}
                      : QStringList{"#81E6FB", "#E1E9FF", "#B299FB"};
    else
        colors = dark ? QStringList{"#303C50", "#1B1E26", "#384860"}
                      : QStringList{"#D6E6FC", "#F7F9FE", "#C1D9F4"};
    p.fillRect(QRectF(0, 0, w, h), gradient(w, h, colors));
    if (aurora) {
        glow(p, 0, h, w * .6, QColor(dark ? "#086FEA" : "#1E91FD"));
        glow(p, w, 0, w * .42, QColor(dark ? "#B243E2" : "#FF9CD8"));
        glow(p, w * .25, -30, w * .35, QColor(dark ? "#08789C" : "#95FFFF"));
        glow(p, w * .7, h, w * .54, QColor(dark ? "#7944E5" : "#A787FF"));
    } else {
        glow(p, 0, h, w * .6, QColor(dark ? "#5278A4" : "#94BEF3"));
        glow(p, w, 0, w * .42, QColor(dark ? "#638BB2" : "#FFFFFF"));
    }
    constexpr qreal bands[][3] = {{.14, -.54, .82}, {.96, -.52, .42}, {.02, 1.32, .47}};
    for (auto &[x, y, r] : bands) {
        QRadialGradient g(w * x, h * y, w * r);
        g.setColorAt(0, QColor(255, 255, 255, 0));
        g.setColorAt(.92, QColor(255, 255, 255, 6));
        g.setColorAt(1, dark ? QColor(181, 236, 255, 48) : QColor(255, 255, 255, 155));
        p.setPen(QPen(QColor(255, 255, 255, 65), 1));
        p.setBrush(g);
        p.drawEllipse(QPointF(w * x, h * y), w * r, w * r);
    }
}

/**
 * paintLandscape() - 按原版逻辑像素比例绘制天光、群山、湖面和松林。
 * @p: 当前背景画笔。
 * @w: 窗口宽度，单位为逻辑像素。
 * @h: 窗口高度，单位为逻辑像素。
 * @pine: true 表示松岚，false 表示落霞。
 * @dark: 是否使用深色。
 */
void paintLandscape(QPainter &p, qreal w, qreal h, bool pine, bool dark)
{
    QStringList sky, ridges;
    if (pine) {
        sky = dark ? QStringList{"#0B303F", "#416D71", "#173A3A", "#0D4447"}
                   : QStringList{"#A3D9D1", "#EBF8E9", "#ACDCD5", "#78C2B2"};
        ridges = dark ? QStringList{"#2F6367", "#175158", "#103942"}
                      : QStringList{"#99C8B9", "#68A99C", "#287C72"};
    } else {
        sky = dark ? QStringList{"#381D3B", "#A65A60", "#46243D", "#843A53"}
                   : QStringList{"#FFB397", "#FFE6BA", "#FFCDA8", "#F8947A"};
        ridges = dark ? QStringList{"#84445E", "#592F4C", "#381F3D"}
                      : QStringList{"#EC9182", "#CB6474", "#914B71"};
    }
    QLinearGradient g(0, 0, 0, h);
    const qreal stops[] = {0, 76 / h, .46, 1};
    for (int i = 0; i < 4; ++i)
        g.setColorAt(stops[i], QColor(sky.at(i)));
    p.fillRect(QRectF(0, 0, w, h), g);
    const qreal x = w * .65;
    glow(p, x, 24, pine ? 85 : 128, QColor(pine && dark ? "#91F5DC" : "#FFDF9C"));
    p.setPen(Qt::NoPen);
    p.setBrush(pine ? QColor(dark ? "#BCFFED" : "#FFFFE8")
                    : QColor(dark ? "#FFC16F" : "#FFFFCD"));
    const qreal radius = pine ? 12 : 17;
    p.drawEllipse(QPointF(x, 24), radius, radius);
    p.setPen(QPen(QColor(255, 255, 243, 115), 1.25));
    constexpr int clouds[][3] = {{-125, 13, 68}, {42, 19, 93}, {69, 23, 22}, {-83, 30, 48}};
    for (auto &[dx, y, length] : clouds)
        p.drawLine(QPointF(x + dx, y), QPointF(x + dx + length, y));
    p.setPen(Qt::NoPen);

    constexpr qreal heights[][15] = {
        {27, 54, 25, 36, 16, 45, 30, 48, 36, 53, 24, 10, 33, 14, 43},
        {42, 65, 41, 48, 34, 55, 46, 58, 44, 63, 43, 31, 45, 27, 21},
    };
    for (int i = 0; i < 2; ++i) {
        QPainterPath path(QPointF(0, heights[i][0]));
        for (int j = 1; j < 15; ++j) {
            const qreal end = j * w / 14, y = heights[i][j];
            if (pine)
                path.lineTo(end, y);
            else
                path.quadTo(end - w / 28, y, end, (y + heights[i][std::min(j + 1, 14)]) / 2);
        }
        path.lineTo(w, 150);
        path.lineTo(0, 150);
        p.fillPath(path, gradient(0, 150, {ridges[i], ridges[i], "#00000000"}));
    }
    p.setPen(QPen(QColor(255, 248, 218, 120), 1.3));
    constexpr int reflections[][3] = {{68, 0, 55}, {72, -5, 32}, {75, 5, 22}, {80, -2, 14}, {85, 0, 8}};
    for (auto &[y, offset, width] : reflections)
        p.drawLine(QPointF(x + offset - width / 2., y), QPointF(x + offset + width / 2., y));
    p.setPen(Qt::NoPen);
    for (int i = 0; i < 3; ++i) {
        const qreal y = h - 154 + i * 47;
        QPainterPath hill(QPointF(0, y));
        hill.cubicTo(w * .32, h + 90, w * .63, h + 34, w, y - 42);
        hill.lineTo(w, h);
        hill.lineTo(0, h);
        p.fillPath(hill, QColor(ridges[i]));
    }
    if (!pine)
        return;

    p.setBrush(QColor(ridges.last()));
    for (int j = 0; j < 155; ++j) {
        const qreal u = (j + .28 * std::cos(j * 5)) / 154;
        const qreal slope = 49 * std::pow(std::abs(2 * u - 1), 6)
                          + 22 * std::exp(-std::pow((u - .54) / .055, 2));
        const qreal height = (slope + 7) * (.53 + (j * 37 % 47) / 58.);
        if (height < 7)
            continue;
        for (int k = 0; k < 3; ++k) {
            const qreal y = h - height * (1 - k * .24);
            const qreal r = height * (.11 + k * .04);
            p.drawPolygon(QPolygonF{{u * w, y}, {u * w - r, y + .54 * height},
                                    {u * w + r, y + .54 * height}});
        }
    }
}

class Backdrop final : public QWidget {
public:
    using QWidget::QWidget;

    /**
     * setSkin() - 在皮肤或明暗模式改变时丢弃上一幅背景。
     * @skin: 玻璃皮肤 ID，空串表示经典。
     * @dark: 是否为深色。
     */
    void setSkin(const QString &skin, bool dark)
    {
        if (skin_ == skin && dark_ == dark)
            return;
        skin_ = skin;
        dark_ = dark;
        cache_ = QPixmap();
        update();
    }

private:
    /**
     * paintEvent() - 窗口尺寸或缩放改变时重建缓存，普通重绘只复制位图。
     * @event: Qt 提供的绘制事件，仅在回调期间有效。
     */
    void paintEvent(QPaintEvent *event) override
    {
        if (skin_.isEmpty()) {
            QWidget::paintEvent(event);
            return;
        }
        const auto ratio = devicePixelRatioF();
        if (cache_.isNull() || size_ != size() || cache_.devicePixelRatio() != ratio) {
            size_ = size();
            cache_ = QPixmap(size_ * ratio);
            cache_.setDevicePixelRatio(ratio);
            QPainter p(&cache_);
            p.setRenderHint(QPainter::Antialiasing);
            if (skin_ == "pine" || skin_ == "sunset")
                paintLandscape(p, width(), height(), skin_ == "pine", dark_);
            else
                paintArcs(p, width(), height(), skin_ == "aurora", dark_);
        }
        QPainter(this).drawPixmap(0, 0, cache_);
    }

    QString skin_;
    bool dark_ = false;
    QSize size_;
    QPixmap cache_;
};

class Chevron final : public QWidget {
public:
    /**
     * Chevron() - 添加不占用鼠标命中范围的下拉箭头。
     * @combo: 持有箭头的下拉框。
     */
    explicit Chevron(QComboBox *combo) : QWidget(combo)
    {
        setObjectName("ComboChevron");
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFixedSize(16, 16);
        combo->installEventFilter(this);
        if (combo->lineEdit())
            combo->lineEdit()->installEventFilter(this);
        move(combo->width() - 20, (combo->height() - 16) / 2);
        show();
    }

    /**
     * setColor() - 同步当前主题的辅助文字色。
     * @color: 箭头线条颜色。
     */
    void setColor(const QColor &color)
    {
        if (color != color_) {
            color_ = color;
            update();
        }
    }

private:
    /**
     * eventFilter() - 使箭头靠右居中，避免滚动时更改未展开的选项。
     * @object: 下拉框或它的编辑器。
     * @event: Qt 提供的事件，借用至回调结束。
     *
     * Return: 消费滚轮时返回 true，其余交还控件。
     */
    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (event->type() == QEvent::Resize && object == parentWidget()) {
            const auto *resize = static_cast<QResizeEvent *>(event);
            move(resize->size().width() - 20, (resize->size().height() - 16) / 2);
        }
        if (event->type() == QEvent::Wheel) {
            auto *combo = qobject_cast<QComboBox *>(parentWidget());
            if (combo && !combo->view()->isVisible())
                return true;
        }
        return false;
    }

    /**
     * paintEvent() - 绘制与经典和玻璃主题共用的折线箭头。
     * @event: Qt 提供的绘制事件。
     */
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(color_, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(QPolygonF{{5, 7}, {8, 10}, {11, 7}});
    }

    QColor color_;
};

class SkinDelegate final : public QStyledItemDelegate {
public:
    /**
     * SkinDelegate() - 保留原版皮肤和配色下拉列表的缩略图及选中标记。
     * @combo: 拥有此委托的下拉框。
     */
    explicit SkinDelegate(QComboBox *combo) : QStyledItemDelegate(combo), combo_(combo) {}

    /**
     * sizeHint() - 按当前语言的文字和缩略图宽度确定菜单项大小。
     * @option: Qt 提供的样式参数。
     * @index: 当前菜单项索引。
     *
     * Return: 菜单项尺寸，单位为逻辑像素。
     */
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        Q_UNUSED(option);
        const auto fm = combo_->fontMetrics();
        const auto width = combo_->iconSize().width() + 30 + fm.horizontalAdvance(combo_->itemText(index.row()));
        return QSize(width, std::max(28, fm.height() + 10));
    }

    /**
     * paint() - 绘制菜单项，悬停高亮和当前值的勾选分别判断。
     * @painter: 视图借出的画笔，返回前恢复状态。
     * @option: 视图提供的样式及绘制区域。
     * @index: 菜单项索引。
     */
    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        const auto rect = option.rect;
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        if (selected) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(option.palette.highlight());
            painter->drawRoundedRect(rect.adjusted(0, 1, 0, -1), 5, 5);
        }
        const auto icon = combo_->iconSize();
        const int y = rect.y() + (rect.height() - icon.height()) / 2;
        combo_->itemIcon(index.row()).paint(painter, QRect(QPoint(rect.x() + 4, y), icon));
        const auto color = option.palette.color(selected ? QPalette::HighlightedText : QPalette::Text);
        painter->setPen(color);
        painter->setFont(combo_->font());
        const auto label = rect.adjusted(icon.width() + 10, 0, -20, 0);
        const auto text = combo_->fontMetrics().elidedText(combo_->itemText(index.row()), Qt::ElideRight, label.width());
        painter->drawText(label, Qt::AlignLeft | Qt::AlignVCenter, text);
        if (index.row() == combo_->currentIndex()) {
            painter->setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->translate(rect.right() - 10, rect.center().y());
            painter->drawLine(-4, 0, -1, 3);
            painter->drawLine(-1, 3, 4, -3);
        }
        painter->restore();
    }

private:
    QComboBox *combo_;
};

/**
 * applyCombo() - 设置弹窗底色、箭头与皮肤列表委托，不主动弹出列表。
 * @combo: 主窗口内的下拉框。
 * @palette: 实际生效的窗口配色。
 */
void applyCombo(QComboBox *combo, const QJsonObject &palette)
{
    auto *arrow = dynamic_cast<Chevron *>(
        combo->findChild<QWidget *>("ComboChevron", Qt::FindDirectChildrenOnly));
    if (!arrow)
        arrow = new Chevron(combo);
    arrow->setColor(QColor(palette.value("text_sec").toString()));
    auto *view = combo->view();
    const auto qss = QString("background-color: %1;").arg(palette.value("combo_dropdown_bg").toString());
    auto *popup = view->window();
    if (popup != combo->window() && popup->styleSheet() != qss)
        popup->setStyleSheet(qss);
    if ((combo->objectName() == "Skin" || combo->objectName() == "ClassicPalette")
        && !dynamic_cast<SkinDelegate *>(combo->itemDelegate())) {
        combo->setItemDelegate(new SkinDelegate(combo));
        view->setIconSize(combo->iconSize());
    }
}

/**
 * iconCanvas() - 分配透明的双倍分辨率图标画布。
 * @size: 实际像素大小。
 *
 * Return: 设备像素比为 2 的空白位图。
 */
QPixmap iconCanvas(const QSize &size)
{
    QPixmap pixmap(size);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    return pixmap;
}

} /* namespace */

Appearance::Appearance() : palette_(loadPalette("default")) {}

QWidget *Appearance::createBackdrop(QWidget *parent)
{
    auto *panel = new Backdrop(parent);
    panel->setObjectName("Central");
    panel->setAttribute(Qt::WA_StyledBackground);
    panel->setSkin(color("skin"), color("mode") == "dark");
    backdrop_ = panel;
    return panel;
}

void Appearance::apply(QWidget *window, const QString &themeId, const QString &mode)
{
    const auto key = resolvedId(themeId, mode);
    int hue = -1;
    if (themeId == "moonlight") {
#ifdef Q_OS_WIN
        /* Qt 5 的 Highlight 使用 Windows 选区颜色，Qt 6 会改取桌面强调色。 */
        const COLORREF rgb = GetSysColor(COLOR_HIGHLIGHT);
        hue = QColor(GetRValue(rgb), GetGValue(rgb), GetBValue(rgb)).hue();
#else
        hue = QGuiApplication::palette().color(QPalette::Highlight).hue();
#endif
    }
    if (effectiveId_ != key || accentHue_ != hue) {
        effectiveId_ = key;
        accentHue_ = hue;
        palette_ = loadPalette(key, hue);
    }
    if (backdrop_)
        static_cast<Backdrop *>(backdrop_.data())->setSkin(color("skin"), color("mode") == "dark");
    const auto qss = palette_.value("style").toString();
    if (qss != window->styleSheet())
        window->setStyleSheet(qss);
    styleCombos(window);
}

void Appearance::styleCombos(QWidget *page) const
{
    for (auto *combo : page->findChildren<QComboBox *>())
        if (combo->window() == page->window())
            applyCombo(combo, palette_);
}

QString Appearance::color(const QString &key) const
{
    return palette_.value(key).toString();
}

bool Appearance::glass() const
{
    return palette_.contains("skin");
}

QIcon Appearance::skinIcon(const QString &id) const
{
    static const QHash<QString, QStringList> colors = {
        {"classic", {"#FAFAFC", "#969DA8", "#242832"}},
        {"moonlight", {"#FAFFFF", "#9CCAFF", "#326CA8"}},
        {"aurora", {"#05F5F4", "#365CF7", "#FC56DE"}},
        {"pine", {"#ABF7D6", "#32B19C", "#045349"}},
        {"sunset", {"#FFDD80", "#F37A53", "#AD275D"}},
    };
    QPixmap canvas = iconCanvas({32, 32});
    QPainter p(&canvas);
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(gradient(6, 16, colors.value(id, colors.value("classic"))));
    p.setPen(QPen(QColor(0, 0, 0, 35), .5));
    p.drawEllipse(QRectF(1, 1, 14, 14));
    p.end();
    return QIcon(canvas);
}

QIcon Appearance::paletteIcon(const QString &id, const QString &mode) const
{
    const auto key = resolvedId(id, mode);
    if (previews_.contains(key))
        return previews_.value(key);
    const auto values = loadPalette(key);
    const auto pen = [&values](const QString &name) { return QColor(values.value(name).toString()); };
    QPixmap canvas = iconCanvas({60, 36});
    QPainter p(&canvas);
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath frame;
    frame.addRoundedRect(QRectF(.5, .5, 29, 17), 3, 3);
    p.setClipPath(frame);
    p.fillPath(frame, pen("window_bg"));
    p.fillRect(0, 0, 30, 4, pen("input_bg"));
    p.fillRect(0, 4, 10, 14, pen("card_bg"));
    p.fillRect(10, 4, 20, 14, pen("bg"));
    p.fillRect(9, 4, 1, 14, pen("separator"));
    p.setPen(Qt::NoPen);
    p.setBrush(pen("text_sec"));
    for (int x : {3, 5, 7})
        p.drawEllipse(QPointF(x, 2.25), .6, .6);
    p.setBrush(pen("accent"));
    p.drawRoundedRect(QRectF(2, 12, 6, 3), 1, 1);
    p.drawRoundedRect(QRectF(21, 12, 6, 3), 1, 1);
    for (int y : {6, 9})
        p.fillRect(2, y, 6, 1, pen("text_sec"));
    p.setPen(QPen(pen("tx"), 1.5, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(13, 6, 23, 6);
    p.setPen(QPen(pen("fg"), 1.5, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(13, 9, 26, 9);
    p.setPen(QPen(pen("ts"), 1.5, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(13, 13, 17, 13);
    p.setClipping(false);
    auto edge = pen("text");
    edge.setAlpha(105);
    p.setPen(QPen(edge, .75));
    p.setBrush(Qt::NoBrush);
    p.drawPath(frame);
    p.end();
    const QIcon icon(canvas);
    previews_.insert(key, icon);
    return icon;
}

QIcon Appearance::actionIcon(const QString &name) const
{
    if (!glass())
        return {};
    QPixmap canvas = iconCanvas({32, 32});
    QPainter p(&canvas);
    p.setRenderHint(QPainter::Antialiasing);
    const auto ink = name == "refresh" ? QColor(color("ink")) : QColor(Qt::white);
    p.setPen(QPen(ink, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (name == "send") {
        p.drawPolygon(QPolygonF{{1.5, 7}, {14, 2}, {9, 14.5}, {7, 9}});
        p.drawLine(QPointF(7, 9), QPointF(14, 2));
    } else if (name == "power") {
        p.drawArc(QRectF(2.5, 2.5, 11, 11), 125 * 16, 290 * 16);
        p.drawLine(8, 1, 8, 7);
    } else if (name == "refresh") {
        p.drawArc(QRectF(2.5, 2.5, 11, 11), 30 * 16, 305 * 16);
        p.drawPolyline(QPolygonF{{13, 2}, {13, 6}, {9, 6}});
    } else {
        return {};
    }
    p.end();
    return QIcon(canvas);
}
