/*
 * update_tools.cpp - 关于卡片、版本徽标和正式版下载。
 *
 * 仅允许启动当前平台已校验且用户确认的新版本安装包。
 */
#include "ui/update_tools.h"
#include "ui/controls.h"
#include "ui/indicator_box.h"
#include <QDesktopServices>
#include <QMessageBox>
#include <QFileInfo>
#include <QProcess>
#include <QFileDialog>
#include <QGraphicsDropShadowEffect>
#include <QMouseEvent>
#include <QScrollArea>
#include <QSettings>
#include <QVBoxLayout>
#include <QWindow>

namespace {
class AboutDialog final : public QDialog {
public:
    using QDialog::QDialog;

protected:
    /**
     * mousePressEvent() - 从无边框卡片的空白位置开始系统拖动
     * @event: 当前鼠标事件，子控件已消费的点击不会进入这里
     */
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && windowHandle() && windowHandle()->startSystemMove())
            event->accept();
        else
            QDialog::mousePressEvent(event);
    }
};

/**
 * localized() - 提供 Qt6 候选版本专用提示
 * @zh: 简体文案
 * @tw: 繁体文案
 * @en: 英文文案
 *
 * Return: 符合应用语言的文本。
 */
QString localized(const QString &zh, const QString &tw, const QString &en)
{
    return uiLanguage() == "en" ? en : uiLanguage() == "zh_tw" ? tw : zh;
}

/**
 * installerName() - 按正式版现有命名推荐保存文件名
 * @info: 已经通过清单版本解析的发布信息
 *
 * Return: 仅含文件名，不使用下载链接中的路径。
 */
QString installerName(const Updates::Release &info)
{
    auto ver = info.version;
    if (ver.startsWith('v', Qt::CaseInsensitive))
        ver.remove(0, 1);
    if (info.platform == Updates::Platform::Mac)
        return "CommTool_v" + ver + ".dmg";
    return "CommTool_Setup_v" + ver +
           (info.platform == Updates::Platform::Windows ? ".exe" : "_linux_x86_64.run");
}
}

UpdateTools::UpdateTools(QWidget *parent, QSettings &settings)
    : QObject(parent), settings_(settings)
{
    startup_.setSingleShot(true);
    periodic_.setInterval(6 * 60 * 60 * 1000);
    auto check = [this] {
        if (!checking_ && !Updates::offline() && settings_.value("auto_update_check", true).toBool()) {
            checking_ = true;
            silent_.check(catalog()["version"].toString());
        }
    };
    connect(&startup_, &QTimer::timeout, this, check);
    connect(&periodic_, &QTimer::timeout, this, check);
    connect(&silent_, &Updates::Updater::checked, this,
            [this](const Updates::Release &info, const QString &) {
        checking_ = false;
        if (info.newer && !info.version.isEmpty())
            emit badge(info.version);
    });
    connect(&manual_, &Updates::Updater::checked, this, &UpdateTools::checked);
    connect(&manual_, &Updates::Updater::progress, this, [this](qint64 n, qint64 total) {
        status(trKey("update_downloading").replace("{pct}", QString::number(int(100. * n / total))));
    });
    connect(&manual_, &Updates::Updater::downloaded, this, [this](const QString &path, const QString &error) {
        action_->setEnabled(true);
        if (!error.isEmpty()) {
            fallback_ = true;
            action_->setText(trKey("update_manual_download"));
            return status(trKey("update_dl_failed").replace("{e}", trKey(error)));
        }
        const auto message = localized("安装包已校验并保存。", "安裝包已驗證並儲存。",
                                       "Package verified and saved.") + '\n' + path;
        status(message);
        emit notice(message, false);
        if (!release_.newer || Updates::offline() || !dialog_->isVisible())
            return;
        const auto prompt = localized("安装包已校验。现在打开安装包吗？",
            "安裝包已驗證。現在開啟安裝包嗎？", "Package verified. Open the installer now?");
        if (QMessageBox::question(dialog_, trKey("update_download"), prompt + '\n' + path,
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        pendingInstaller_ = path;
#ifdef Q_OS_MACOS
        if (launchPending())
            status(trKey("update_open_dmg"));
#else
        emit installationRequested();
#endif
        pendingInstaller_.clear();
    });
}

bool UpdateTools::matchesInstaller(const QString &path, const Updates::Release &release)
{
    const QFileInfo info(path);
    const auto suffix = QFileInfo(installerName(release)).suffix();
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return release.newer && release.platform == Updates::platform() && release.size > 0
        && !info.isSymLink() && info.isFile() && !info.suffix().compare(suffix, Qt::CaseInsensitive)
        && file.open(QIODevice::ReadOnly) && file.size() == release.size
        && hash.addData(&file) && hash.result().toHex() == release.digest;
}

bool UpdateTools::launchPending()
{
    if (pendingInstaller_.isEmpty())
        return true;
    const auto path = QFileInfo(pendingInstaller_).absoluteFilePath();
    if (Updates::offline() || !matchesInstaller(path, release_)) {
        status(trKey("updater_bad_installer"));
        return false;
    }
#ifdef Q_OS_LINUX
    const auto script = QStringLiteral("for i in {1..60}; do kill -0 \"$2\" 2>/dev/null || "
                                       "exec /bin/bash \"$1\"; sleep 1; done; exit 1");
    const bool ok = QProcess::startDetached("/bin/bash", {"-c", script, "commtool-update",
        path, QString::number(QCoreApplication::applicationPid())});
#else
    const bool ok = QDesktopServices::openUrl(QUrl::fromLocalFile(path));
#endif
    if (!ok)
        status(localized("无法启动安装程序", "無法啟動安裝程式", "Cannot launch installer") + '\n' + path);
    return ok;
}

void UpdateTools::startAutomatic()
{
    automatic(settings_.value("auto_update_check", true).toBool(), 5000);
}

/**
 * automatic() - 设置静默检查任务，关闭时中止所有在途自动请求
 * @enabled: 用户选中的开关状态
 * @delay: 首次延迟毫秒，开启开关时为零
 */
void UpdateTools::automatic(bool enabled, int delay)
{
    if (enabled && !Updates::offline()) {
        startup_.start(delay);
        periodic_.start();
    } else {
        startup_.stop();
        periodic_.stop();
        silent_.cancel();
        checking_ = false;
    }
}

void UpdateTools::stopAll()
{
    automatic(false, 0);
    manual_.cancel();
    if (dialog_)
        dialog_->reject();
}

void UpdateTools::showDialog()
{
    if (!dialog_)
        build();
    if (!dialog_->isVisible()) {
        reset();
        refresh();
        dialog_->adjustSize();
        dialog_->show();
    }
    dialog_->raise();
    dialog_->activateWindow();
}

/**
 * build() - 按原版构造卡片、按钮、可滚动说明和自动检查开关
 */
void UpdateTools::build()
{
    Qt::WindowFlags flags = Qt::Dialog | Qt::FramelessWindowHint;
#ifdef Q_OS_MACOS
    flags |= Qt::NoDropShadowWindowHint;
#endif
    auto *dialog = dialog_ = new AboutDialog(qobject_cast<QWidget *>(parent()), flags);
    dialog->setObjectName("AboutDialog");
    dialog->setAttribute(Qt::WA_TranslucentBackground);
    dialog->setModal(true);
    dialog->setMinimumWidth(340);
    auto *outer = new QVBoxLayout(dialog);
    outer->setContentsMargins(20, 20, 20, 20);
    auto *card = new QFrame;
    card->setObjectName("DialogCard");
    auto *shadow = new QGraphicsDropShadowEffect(card);
    shadow->setBlurRadius(30);
    shadow->setColor(QColor(0, 0, 0, 60));
    shadow->setOffset(0, 4);
    card->setGraphicsEffect(shadow);
    auto *body = new QVBoxLayout(card);
    body->setContentsMargins(28, 22, 28, 20);
    body->setSpacing(12);
    auto label = [body] {
        auto *text = new QLabel;
        text->setAlignment(Qt::AlignCenter);
        body->addWidget(text);
        return text;
    };
    label()->setPixmap(QIcon(":/icon.ico").pixmap(64, 64));
    name_ = label();
    name_->setFont(uiFont(16, true));
    version_ = label();
    description_ = label();
    description_->setWordWrap(true);
    message_ = new QLabel;
    message_->setAlignment(Qt::AlignCenter);
    message_->setWordWrap(true);
    message_->setTextFormat(Qt::PlainText);
    message_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    scroll_ = new QScrollArea;
    scroll_->setWidget(message_);
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll_->setMaximumHeight(200);
    scroll_->setStyleSheet("QScrollArea{background:transparent;border:0;}"
                           "QScrollArea>QWidget>QWidget{background:transparent;}");
    scroll_->viewport()->setAutoFillBackground(false);
    message_->setAutoFillBackground(false);
    scroll_->hide();
    body->addWidget(scroll_);
    auto *buttons = new QHBoxLayout;
    buttons->setSpacing(10);
    check_ = command("check_update", "DialogPrimaryBtn");
    action_ = command("update_download", "DialogPrimaryBtn");
    close_ = command("close_cancel", "DialogGhostBtn");
    for (auto *button : {check_, action_, close_}) {
        button->setMinimumHeight(36);
        buttons->addWidget(button, 1);
    }
    action_->hide();
    body->addLayout(buttons);
    automatic_ = new IndicatorBox;
    automatic_->setCursor(Qt::PointingHandCursor);
    body->addWidget(automatic_, 0, Qt::AlignHCenter);
    outer->addWidget(card);
    connect(dialog, &QDialog::finished, this, &UpdateTools::reset);
    connect(close_, &QPushButton::clicked, dialog, &QDialog::reject);
    connect(automatic_, &QCheckBox::toggled, this, [this](bool enabled) {
        settings_.setValue("auto_update_check", enabled);
        settings_.sync();
        automatic(enabled, 0);
    });
    connect(check_, &QPushButton::clicked, this, [this] {
        if (Updates::offline())
            return status(localized("模拟模式已禁用联网检查。", "模擬模式已停用連線檢查。",
                                    "Online checks are disabled in simulation mode."));
        check_->setEnabled(false);
        status(trKey("update_checking"));
        manual_.check(catalog()["version"].toString());
    });
    connect(action_, &QPushButton::clicked, this, &UpdateTools::download);
}

/**
 * reset() - 关于窗口关闭或重开时清理上一次结果
 */
void UpdateTools::reset()
{
    manual_.cancel();
    release_ = {};
    fallback_ = false;
    action_->hide();
    action_->setEnabled(true);
    check_->show();
    check_->setEnabled(true);
    message_->clear();
    scroll_->hide();
}

void UpdateTools::refresh()
{
    if (!dialog_)
        return;
    const QSignalBlocker block(automatic_);
    automatic_->setChecked(settings_.value("auto_update_check", true).toBool());
    automatic_->setText(trKey("auto_check_update"));
    name_->setText(trKey("app_title"));
    version_->setText("v" + catalog()["version"].toString());
    description_->setText(trKey("about_desc"));
    check_->setText(trKey("check_update"));
    action_->setText(fallback_ ? trKey("update_manual_download")
                               : trKey("update_download"));
    close_->setText(trKey("close_cancel"));
    name_->setStyleSheet("color:" + uiColor("text") + ";background:transparent;");
    version_->setStyleSheet("color:" + uiColor("text_sec") + ";background:transparent;font-size:12px;");
    description_->setStyleSheet("color:" + uiColor("text_sec") + ";background:transparent;font-size:11px;");
#ifdef Q_OS_WIN
    /* 对齐 Qt5 在 Windows 使用的行框，保留多语言换行所需的高度。 */
    name_->setStyleSheet(name_->styleSheet() + "margin-bottom:-1px;");
    version_->setStyleSheet(version_->styleSheet() + "margin-bottom:-2px;");
    description_->setStyleSheet(description_->styleSheet() + "margin-bottom:-2px;");
#endif
    message_->setStyleSheet("color:" + uiColor("text") + ";background:transparent;font-size:11px;");
    auto style = toolStyle(QStringLiteral(R"(
        QFrame#DialogCard {background:%1;border-radius:14px;}
        QPushButton#DialogPrimaryBtn, QPushButton#DialogGhostBtn {
            background:%2;color:white;border:0;border-radius:9px;font-family:'Segoe UI';
            font-size:13px;font-weight:700;padding:6px 12px;}
        QPushButton#DialogPrimaryBtn:hover {background:%3;}
        QPushButton#DialogPrimaryBtn:pressed {background:%4;}
        QPushButton#DialogGhostBtn {background:%5;color:%6;font-weight:600;}
        QPushButton#DialogGhostBtn:hover {background:%7;}
        QPushButton#DialogGhostBtn:pressed {background:%8;}
        QCheckBox {color:%6;background:transparent;font-family:'Segoe UI';font-size:12px;spacing:6px;}
        QCheckBox::indicator {width:15px;height:15px;border-radius:3px;
            border:1px solid %9;background:%10;}
        QCheckBox::indicator:hover {border:1px solid %2;}
        QCheckBox::indicator:checked {background:%2;border:1px solid %2;}
    )")).arg(uiColor("card_bg"), uiColor("accent"), uiColor("accent_hover"), uiColor("accent_pressed"),
        uiColor("ghost_bg"), uiColor("text"), uiColor("ghost_hover"), uiColor("ghost_pressed"),
        uiColor("separator"), uiColor("input_bg"));
    if (isGlass())
        style += QStringLiteral("QFrame#DialogCard{background:qlineargradient(x1:0,y1:0,x2:1,y2:1,"
                                "stop:0 %1,stop:1 %2);border:1px solid %3;}")
                 .arg(uiColor("card_bg"), uiColor("window_bg"), uiColor("separator"));
    dialog_->setStyleSheet(style);
}

/**
 * status() - 显示纯文本检查结果、下载进度或错误
 * @text: 展示的内容，空串时收起滚动区
 */
void UpdateTools::status(const QString &text)
{
    if (message_->text() == text)
        return;
    message_->setText(text);
    scroll_->setVisible(!text.isEmpty());
    dialog_->adjustSize();
}

/**
 * checked() - 手动检查完成，根据当前平台和校验信息选择操作
 * @release: 已按平台筛选的清单
 * @error: 成功时为空，失败时为错误键或系统消息
 */
void UpdateTools::checked(const Updates::Release &release, const QString &error)
{
    check_->setEnabled(true);
    if (!error.isEmpty())
        return status(trKey("update_failed").replace("{e}", trKey(error)));
    if (!release.newer)
        return status(trKey("update_latest").replace("{ver}", release.version));
    emit badge(release.version);
    release_ = release;
    auto text = trKey("update_found").replace("{ver}", release.version);
    if (!release.notes.isEmpty())
        text += '\n' + release.notes;
    fallback_ = release.urls.isEmpty() || release.digest.isEmpty() || release.size <= 0;
    if (release.urls.isEmpty() && release.platform != Updates::Platform::Windows)
        text += '\n' + trKey(release.platform == Updates::Platform::Mac
                             ? "update_platform_unavailable" : "update_linux_unavailable");
    else if (release.digest.isEmpty())
        text += '\n' + trKey("update_unverified_manual");
    else if (release.size <= 0)
        text += '\n' + localized("清单缺少有效文件大小，请人工下载。", "清單缺少有效檔案大小，請手動下載。",
                                "Package size unavailable. Use the release page.");
    check_->hide();
    action_->show();
    refresh();
    status(text);
}

QString UpdateTools::chooseInstaller(QWidget *parent, const QString &title, const Updates::Release &release)
{
    return QFileDialog::getSaveFileName(parent, title, installerName(release));
}

/**
 * download() - 用户明确选择保存路径后开始下载，旧清单仅允许访问发布页
 */
void UpdateTools::download()
{
    if (Updates::offline())
        return;
    if (fallback_) {
        const QUrl page("https://github.com/heropml/SerialTool/releases");
        if (QDesktopServices::openUrl(page))
            status(trKey("update_open_page"));
        else
            status(page.toDisplayString());
        return;
    }
    const auto path = chooseInstaller(dialog_, action_->text(), release_);
    if (path.isEmpty() || !dialog_->isVisible())
        return;
    action_->setEnabled(false);
    status(trKey("update_downloading").replace("{pct}", "0"));
    manual_.download(release_, path);
}
