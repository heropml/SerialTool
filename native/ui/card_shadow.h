/*
 * card_shadow.h - 复用终端和侧栏卡片的静态阴影，不缓存子控件或正文。
 *
 * 仅用于背景沿纵轴渐变或纯色的 Card，GUI 线程调用。
 */
#pragma once

#include "ui/resources.h"
#include <QGraphicsDropShadowEffect>
#include <QGraphicsPixmapItem>
#include <QGraphicsScene>
#include <QPainter>
#include <QStyle>
#include <QStyleOption>
#include <QWidget>
#include <utility>

class CardShadow final : public QGraphicsDropShadowEffect {
public:
    /**
     * CardShadow() - 安装与原卡片一致的投影参数
     * @card: 拥有效果的卡片
     */
    explicit CardShadow(QWidget *card) : QGraphicsDropShadowEffect(card), card_(card)
    {
        setBlurRadius(20);
        setColor(QColor(0, 0, 0, 20));
        setOffset(0, 2);
    }

protected:
    /**
     * draw() - 复用背景投影并直接绘制实时控件
     * @painter: Qt 提供的目标画笔，仅本次绘制可用
     *
     * Context: 非平移变换或不支持的样式使用 Qt 原生效果。
     */
    void draw(QPainter *painter) override
    {
        const auto rect = sourceBoundingRect().toAlignedRect();
        const auto ratio = painter->device()->devicePixelRatioF();
        if (rect != card_->rect() || painter->worldTransform().type() > QTransform::TxTranslate
            || rect.width() < templateWidth || rect.height() < 48 || ratio < 1 || ratio > 4) {
            QGraphicsDropShadowEffect::draw(painter);
            return;
        }
        const auto key = uiColor("card_bg") + uiColor("card_border") + uiColor("skin") + uiColor("mode");
        if (style_ != key || ratio_ != ratio) {
            shadows_.clear();
            style_ = key;
            ratio_ = ratio;
        }
        const int height = rect.height() + 2 * padding;
        auto shadow = shadows_.value(height);
        if (shadow.isNull()) {
            shadow = makeShadow(rect.height(), ratio);
            if (shadow.isNull()) {
                QGraphicsDropShadowEffect::draw(painter);
                return;
            }
            if (shadows_.size() >= 3)
                shadows_.erase(shadows_.begin());
            shadows_.insert(height, shadow);
        }
        /* 只拉伸纵向渐变中部的平直部分，圆角和两侧的投影按原像素绘制。 */
        const int side = templateWidth / 2 + padding - 4;
        const qreal sourceSide = side * ratio;
        const int y = -padding;
        painter->drawPixmap(QRectF(-padding, y, side, height), shadow,
                            QRectF(0, 0, sourceSide, shadow.height()));
        painter->drawPixmap(QRectF(side - padding, y, rect.width() + 2 * padding - 2 * side, height),
                            shadow, QRectF(sourceSide, 0, shadow.width() - 2 * sourceSide, shadow.height()));
        painter->drawPixmap(QRectF(rect.width() + padding - side, y, side, height), shadow,
                            QRectF(shadow.width() - sourceSide, 0, sourceSide, shadow.height()));
        QPoint origin;
        /* 使用原生阴影的设备坐标和边距，避免 125% 等缩放下发生半像素偏移。 */
        const auto content = sourcePixmap(Qt::DeviceCoordinates, &origin, PadToEffectiveBoundingRect);
        painter->save();
        painter->setWorldTransform(QTransform());
        painter->drawPixmap(origin, content);
        painter->restore();
    }

private:
    /**
     * makeShadow() - 仅用样式表背景的透明度生成投影模板
     * @height: 卡片逻辑高度，至少 48 像素
     * @ratio: 目标设备每个逻辑像素对应的物理像素数
     *
     * Return: 物理像素投影图，无法取得背景时返回空图。
     */
    QPixmap makeShadow(int height, qreal ratio) const
    {
        QPixmap mask(QSize(templateWidth, height) * ratio);
        mask.fill(Qt::transparent);
        QPainter pen(&mask);
        pen.scale(ratio, ratio);
        QStyleOption option;
        option.initFrom(card_);
        option.rect = QRect(0, 0, templateWidth, height);
        card_->style()->drawPrimitive(QStyle::PE_Widget, &option, &pen, card_);
        pen.setCompositionMode(QPainter::CompositionMode_SourceIn);
        pen.fillRect(option.rect, Qt::white);
        pen.end();

        /* 在透明底上绘制白色卡片和黑色投影，分离出半透明玻璃后面的投影。 */
        QGraphicsScene scene;
        auto *item = scene.addPixmap(mask);
        auto *effect = new QGraphicsDropShadowEffect;
        effect->setColor(Qt::black);
        effect->setBlurRadius(blurRadius());
        effect->setOffset(offset() * ratio);
        item->setGraphicsEffect(effect);
        const int pad = qRound(padding * ratio);
        QImage image(mask.size() + QSize(2 * pad, 2 * pad), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter buffer(&image);
        scene.render(&buffer, image.rect(), QRect(-pad, -pad, image.width(), image.height()));
        buffer.end();
        if (image.isNull() || !qRed(image.pixel(image.width() / 2, image.height() / 2)))
            return {};
        const int opacity = color().alpha();
        for (int y = 0; y < image.height(); ++y) {
            auto *row = reinterpret_cast<QRgb *>(image.scanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                /* 预乘白色的红通道等于源透明度。完全不透明处的投影不可见。 */
                const int src = qRed(row[x]);
                const int inv = 255 - src;
                const int alpha = inv ? ((qAlpha(row[x]) - src) * opacity + inv / 2) / inv : 0;
                row[x] = qRgba(0, 0, 0, alpha);
            }
        }
        return QPixmap::fromImage(std::move(image));
    }

    friend class UiTest;
    static constexpr int padding = 20;
    static constexpr int templateWidth = 128;
    QWidget *card_;
    QHash<int, QPixmap> shadows_;
    QString style_;
    qreal ratio_ = 0;
};
