/*
 * delete_dialog.cpp - 无边框删除卡片和键盘取消行为。
 */
#include "ui/delete_dialog.h"
#include "ui/resources.h"
#include <QDialog>
#include <QGraphicsDropShadowEffect>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWindow>

namespace {
class DeleteDialog final : public QDialog {
public:
    using QDialog::QDialog;

private:
    /**
     * mousePressEvent() - 从卡片空白处拖动窗口，正文仍可选中
     * @event: 当前鼠标按下事件，随调用返回失效
     */
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && windowHandle() && windowHandle()->startSystemMove())
            return;
        QDialog::mousePressEvent(event);
    }
};
}

bool confirmDeletion(QWidget *parent, const QString &title, const QString &body, const QString &action)
{
    DeleteDialog dialog(parent, Qt::Dialog | Qt::FramelessWindowHint);
#ifdef Q_OS_MACOS
    dialog.setWindowFlag(Qt::NoDropShadowWindowHint);
#endif
    dialog.setAccessibleName(title);
    dialog.setAttribute(Qt::WA_TranslucentBackground);
    dialog.setMinimumWidth(360);
    dialog.setMaximumWidth(520);
    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(16, 16, 16, 16);
    auto *card = new QFrame;
    card->setObjectName("DialogCard");
    outer->addWidget(card);
    auto *shadow = new QGraphicsDropShadowEffect(card);
    shadow->setBlurRadius(28);
    shadow->setColor(QColor(0, 0, 0, 80));
    shadow->setOffset(0, 4);
    card->setGraphicsEffect(shadow);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(24, 22, 24, 18);
    layout->setSpacing(14);
    auto *icon = new QLabel("✕");
    icon->setObjectName("DialogStatusIcon");
    icon->setFixedSize(44, 44);
    icon->setAlignment(Qt::AlignCenter);
    layout->addWidget(icon, 0, Qt::AlignCenter);
    auto *heading = new QLabel(title);
    heading->setFont(uiFont(14, true));
    heading->setAlignment(Qt::AlignCenter);
    layout->addWidget(heading);
    auto *message = new QLabel(body);
    message->setObjectName("DialogBody");
    message->setTextFormat(Qt::PlainText);
    message->setAlignment(Qt::AlignCenter);
    message->setTextInteractionFlags(Qt::TextSelectableByMouse);
    message->setWordWrap(true);
    message->setMinimumWidth(0);
    layout->addWidget(message);
    auto *buttons = new QHBoxLayout;
    auto *cancel = new QPushButton(trKey("cancel"));
    auto *remove = new QPushButton(action);
    cancel->setObjectName("DialogGhostBtn");
    remove->setObjectName("DialogDangerBtn");
    buttons->addStretch();
    for (auto *button : {cancel, remove}) {
        button->setMinimumSize(120, 36);
        buttons->addWidget(button);
    }
    buttons->addStretch();
    layout->addLayout(buttons);
    remove->setAutoDefault(false);
    cancel->setDefault(true);
    cancel->setFocus();
    QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(remove, &QPushButton::clicked, &dialog, &QDialog::accept);
    card->setStyleSheet(toolStyle(QStringLiteral(R"(
        QFrame#DialogCard {background:%1;border-radius:14px;}
        QLabel {background:transparent;color:%2;}
        QLabel#DialogStatusIcon {background:%3;color:white;border-radius:22px;font: bold 22px 'Segoe UI';}
        QLabel#DialogBody {color:%4;font:12px 'Segoe UI';}
        QPushButton {border:0;border-radius:9px;padding:6px 14px;font:600 13px 'Segoe UI';}
        QPushButton#DialogDangerBtn {background:%3;color:white;}
        QPushButton#DialogDangerBtn:hover {background:%5;}
        QPushButton#DialogGhostBtn {background:%6;color:%2;font-weight:500;}
        QPushButton#DialogGhostBtn:hover {background:%7;}
        QPushButton#DialogGhostBtn:pressed {background:%8;}
    )")).arg(uiColor("card_bg"), uiColor("text"), uiColor("danger"), uiColor("text_sec"),
            uiColor("danger_hover"), uiColor("ghost_bg"), uiColor("ghost_hover"), uiColor("ghost_pressed")));
    return dialog.exec() == QDialog::Accepted;
}
