/*
 * project_wizard.cpp - 在设备和协议改变时同步模板推荐值。
 */
#include "ui/project_wizard.h"
#include "ui/resources.h"
#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>

namespace {
class NamePage final : public QWizardPage {
public:
    QLineEdit *name = nullptr;
    /**
     * isComplete() - 排除空白工程名
     *
     * Return: 名称至少有一个非空白字符时为真。
     */
    bool isComplete() const override
    {
        return name && !name->text().trimmed().isEmpty();
    }
};
}

ProjectWizard::ProjectWizard(const QStringList &connections, QWidget *parent) : QWizard(parent)
{
    const auto t = [](const QString &key) { return trKey("project_wizard_" + key); };
    setWindowTitle(t("title"));
    setWizardStyle(ModernStyle);
    setMinimumSize(620, 430);
    const auto step = [this, t](const QString &key, QWizardPage *page = nullptr) {
        if (!page)
            page = new QWizardPage;
        page->setTitle(t("step_" + key));
        page->setSubTitle(t("step_" + key + "_tip"));
        addPage(page);
        return page;
    };
    auto *page = new NamePage;
    auto *form = new QFormLayout(step("device", page));
    name_ = page->name = new QLineEdit(t("default_name"));
    name_->selectAll();
    connect(name_, &QLineEdit::textChanged, page, &QWizardPage::completeChanged);
    form->addRow(t("name"), name_);
    form->addRow(t("device"), device_ = new QComboBox);
    const auto specs = catalog()["devices"].toArray();
    for (const auto &spec : specs)
        device_->addItem(trKey("project_device_" + spec[0].toString()), spec[0].toString());
    (new QFormLayout(step("connection")))->addRow(t("connection"), connection_ = new QComboBox);
    connection_->addItems(connections);
    (new QFormLayout(step("protocol")))->addRow(t("protocol"), protocol_ = new QComboBox);
    for (const QJsonValue spec : catalog()["templates"].toArray())
        protocol_->addItem(trKey(spec["label"].toString()), spec["id"].toString());
    auto *display = new QVBoxLayout(step("display"));
    auto *log = new QCheckBox(t("view_terminal"));
    log->setChecked(true);
    log->setEnabled(false);
    display->addWidget(log);
    display->addWidget(hex_ = new QCheckBox(t("view_hex")));
    display->addWidget(timestamp_ = new QCheckBox(t("view_timestamp")));
    display->addWidget(plot_ = new QCheckBox(t("view_plot")));
    display->addWidget(dashboard_ = new QCheckBox(t("view_dashboard")));
    timestamp_->setChecked(true);
    display->addStretch();
    auto *last = new QVBoxLayout(step("save"));
    auto *summary = new QLabel;
    summary->setTextFormat(Qt::PlainText);
    summary->setWordWrap(true);
    last->addWidget(summary);
    last->addStretch();
    connect(this, &QWizard::currentIdChanged, this, [this, t, summary](int id) {
        if (id == 0) {
            name_->setFocus(Qt::OtherFocusReason);
            name_->selectAll();
        } else if (id == 1) {
            connection_->setFocus(Qt::OtherFocusReason);
        } else if (id == 2) {
            protocol_->setFocus(Qt::OtherFocusReason);
        } else if (id == 3) {
            hex_->setFocus(Qt::OtherFocusReason);
        } else if (id == 4) {
            button(FinishButton)->setFocus(Qt::OtherFocusReason);
        }
        if (id == 4)
            summary->setText(t("summary").replace("{device}", device_->currentText())
                .replace("{connection}", connection_->currentText()).replace("{protocol}", protocol_->currentText())
                .replace("{name}", name_->text().trimmed()));
    });
    connect(protocol_, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index < 0)
            return;
        const auto spec = catalog()["templates"][index];
        connection_->setCurrentText(spec["force"].toString());
        hex_->setChecked(spec["rx"].toBool());
        timestamp_->setChecked(true);
        plot_->setChecked(false);
        dashboard_->setChecked(false);
    });
    connect(device_, &QComboBox::currentIndexChanged, this, [this, specs](int index) {
        if (index < 0 || index >= specs.size())
            return;
        const int matching = protocol_->findData(specs.at(index)[1].toString());
        if (matching >= 0)
            protocol_->setCurrentIndex(matching);
        connection_->setCurrentText(specs.at(index)[2].toString());
    });
    connection_->setCurrentText("Serial");
    setButtonText(BackButton, t("back"));
    setButtonText(NextButton, t("next"));
    setButtonText(FinishButton, t("finish"));
    setButtonText(CancelButton, trKey("cancel"));
    for (const auto btn : {NextButton, FinishButton})
        button(btn)->setObjectName("WizardPrimaryBtn");
    QString style = R"(
        QWizard{background-color:@window_bg}
        QWizard QWidget{color:@text;background-color:transparent}
        QWizard QLineEdit,QWizard QComboBox{background-color:@input_bg;border:1px solid @separator;
            border-radius:6px;padding:4px 8px;min-height:26px}
        QWizard QComboBox::drop-down{border:0px;width:22px}
        QWizard QCheckBox{spacing:8px} QWizard QCheckBox::indicator{width:16px;height:16px}
        QFrame#qt_wizard_header{background-color:@card_bg;border:0px;border-bottom:1px solid @separator}
        QLabel#qt_wizard_title{font-size:16px;font-weight:600} QLabel#qt_wizard_subtitle{color:@text_sec}
        )";
#ifndef Q_OS_WIN
    style += R"(
        QPushButton{background-color:@ghost_bg;color:@text;border:1px solid @separator;border-radius:6px;
            padding:5px 14px;min-height:28px}
        QPushButton:hover{background-color:@ghost_hover} QPushButton:pressed{background-color:@ghost_pressed}
        QPushButton#WizardPrimaryBtn{background-color:@accent;color:white;border:1px solid @accent}
        QPushButton#WizardPrimaryBtn:hover{background-color:@accent_hover}
        QPushButton#WizardPrimaryBtn:pressed{background-color:@accent_pressed}
        QPushButton#WizardPrimaryBtn:disabled{background-color:@separator;color:@text_sec})";
#else
    style += R"(
        QWizard QPushButton{border:1px solid @separator;border-radius:2px;
            background:qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 @card_bg,stop:1 @input_bg)}
        QWizard QPushButton:disabled{color:@text_sec}
        QWizard QPushButton:hover{border-color:@accent}
        QWizard QPushButton:pressed{background:@ghost_pressed})";
    for (const auto btn : {BackButton, NextButton, FinishButton, CancelButton})
        button(btn)->setFixedSize(80, 25);
#endif
    for (const QString key : {"window_bg","text_sec","text","input_bg","separator","card_bg",
                              "ghost_bg","ghost_hover","ghost_pressed","accent_hover","accent_pressed","accent"})
        style.replace("@" + key, uiColor(key));
    setStyleSheet(style);
}

QVariantMap ProjectWizard::metadata() const
{
    const QVariantMap views{{"terminal", true}, {"hex", hex_->isChecked()}, {"timestamp", timestamp_->isChecked()},
                            {"plot", plot_->isChecked()}, {"dashboard", dashboard_->isChecked()}};
    return {{"name", name_->text().trimmed()}, {"device_type", device_->currentData()},
            {"device_label", device_->currentText()}, {"connection_type", connection_->currentText()},
            {"protocol_template", protocol_->currentData()}, {"protocol_label", protocol_->currentText()},
            {"views", views}};
}
