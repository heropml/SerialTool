/*
 * indicator_box.h - 为使用纯色选中背景的对话框复选框补绘勾号。
 *
 * 半选状态沿用样式表的方块标记，原生复选框无需使用此类。
 */
#pragma once
#include <QCheckBox>
#include <QPainter>
#include <QStyleOptionButton>

class IndicatorBox final : public QCheckBox {
public:
    using QCheckBox::QCheckBox;

private:
    /**
     * paintEvent() - 在样式表着色的指示框内补绘勾号
     * @event: 由 Qt 持有的本次重绘事件
     */
    void paintEvent(QPaintEvent *event) override
    {
        QCheckBox::paintEvent(event);
        if (checkState() != Qt::Checked)
            return;
        QStyleOptionButton option;
        initStyleOption(&option);
        const auto box = style()->subElementRect(QStyle::SE_CheckBoxIndicator, &option, this);
        QPainter pen(this);
        pen.setRenderHint(QPainter::Antialiasing);
        pen.translate(QRectF(box).center());
        pen.setPen(QPen(Qt::white, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        pen.drawPolyline(QPolygonF{{-4, 0}, {-1, 3}, {4, -3}});
    }
};
