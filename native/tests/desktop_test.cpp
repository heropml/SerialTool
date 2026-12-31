/*
 * desktop_test.cpp - 隔离窗口配置、诊断包和工具入口端到端检查。
 * 所有窗口隐藏运行，禁止真实硬件、托盘和公网更新。
 */
#include <atomic>
#include <QSemaphore>
#include <QClipboard>
#include <QSystemTrayIcon>
#include <QInputDialog>
#include <QTcpServer>
#include <QTcpSocket>
#include "app/diagnostics.h"
#include "ui_state.h"
#include "ui/project_wizard.h"
#include "ui/main_window.h"
#include "ui/close_dialog.h"
#include "ui/appearance.h"
#include "ui/toolbox.h"
#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#include <dwmapi.h>
#endif
#include <QCheckBox>
#include <QRadioButton>
#include <QSaveFile>
#include "ui/record_tools.h"
#include "ui/trigger_tools.h"
#include <QPlainTextEdit>
#include "ui/script_tools.h"
#include "ui/sequence_tools.h"
#include "ui/update_tools.h"
#include "ui/bridge_tools.h"
#include "ui/plot_tools.h"
#include "ui/dashboard_tools.h"
#include "ui/structured_tools.h"
#include "ui/hardware_tools.h"
#include "ui/xfer_tools.h"
#include "ui/sidebar.h"
#include "ui/send_tools.h"
#include "ui/resources.h"
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QFileDialog>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QScopeGuard>
#include <QTableWidget>
#include <QListWidget>
#include "ui/device_center.h"
#include "ui/connection_presets.h"
#include <QMenu>
#include <QShortcut>
#include <QStatusBar>
#include <QContextMenuEvent>
#include "ui/receive_tools.h"
#include <QMessageBox>
#include <QPushButton>
#include <QTextEdit>
#include <QTabBar>
#include <QtTest>

namespace {
class ObservedSettings final : public QSettings {
public:
    using QSettings::QSettings;
    int writes = 0;

    /**
     * event() - 统计主线程自动提交配置的请求，仍由 Qt 负责写入
     * @event: 本次事件分发期间有效的事件
     *
     * Return: QSettings 对该事件的处理结果。
     */
    bool event(QEvent *event) override
    {
        if (event->type() == QEvent::UpdateRequest)
            ++writes;
        return QSettings::event(event);
    }
};
}

class DesktopTest : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 锁定模拟环境
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
        qputenv("COMMTOOL_SIMULATE_HARDWARE", "1");
        qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
    }

    /**
     * closeChoice() - 核对弹窗指示框可见、键鼠切换以及仅确认后记住选择
     */
    void closeChoice()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("choice.ini"), QSettings::IniFormat);
        const auto shots = qEnvironmentVariable("COMMTOOL_CLOSE_SHOTS");
        QWidget owner;
        for (const auto *skin : {"default", "aurora", "pine", "moonlight", "sunset"}) {
            for (const auto *mode : {"light", "dark"}) {
                appearance().apply(&owner, skin, mode);
                CloseDialog dialog;
                dialog.setAttribute(Qt::WA_DontShowOnScreen);
                dialog.show();
                QCoreApplication::processEvents();
                auto *check = dialog.findChild<QCheckBox *>();
                QVERIFY(check && check->isVisible() && !check->isChecked());
                const auto base = QDir(shots).filePath(QString("%1-%2").arg(skin, mode));
                if (!shots.isEmpty())
                    QVERIFY(dialog.grab().save(base + "-off.png"));
                const auto off = check->grab().toImage();
                const auto ratio = off.devicePixelRatio();
                const auto center = off.height() / 2;
                const auto inside = off.pixelColor(qRound(8 * ratio), center);
                bool border = false;
                for (int x = 0; x < qRound(5 * ratio); ++x) {
                    const auto pixel = off.pixelColor(x, center);
                    border |= qAbs(pixel.lightness() - inside.lightness()) > 25 && pixel.alpha() > 120;
                }
                QVERIFY2(border, qPrintable(base));
                QTest::mouseClick(check, Qt::LeftButton, {}, {8, check->height() / 2});
                QVERIFY(check->isChecked());
                const auto on = check->grab().toImage();
                QVERIFY(on.pixelColor(qRound(4 * ratio), center - qRound(3 * ratio)) != inside);
                if (!shots.isEmpty())
                    QVERIFY(dialog.grab().save(base + "-on.png"));
                QTest::mouseClick(check, Qt::LeftButton, {}, {30, check->height() / 2});
                QVERIFY(!check->isChecked());
                QTest::keyClick(check, Qt::Key_Space);
                QVERIFY(check->isChecked());
                dialog.reject();
                QVERIFY(dialog.selectedAction(settings).isEmpty());
                QVERIFY(!settings.contains("close_behavior"));
            }
        }
        appearance().apply(&owner, "default", "original");
        for (const auto *key : {"close_cancel", "close_minimize", "close_quit"}) {
            for (bool remember : {false, true}) {
                settings.remove("close_behavior");
                CloseDialog dialog;
                dialog.setAttribute(Qt::WA_DontShowOnScreen);
                dialog.show();
                dialog.findChild<QCheckBox *>()->setChecked(remember);
                for (auto *button : dialog.findChildren<QPushButton *>())
                    if (button->text() == trKey(key))
                        button->click();
                QVERIFY(!dialog.isVisible());
                const QString choice = QString(key) == "close_cancel" ? "" :
                                       QString(key) == "close_quit" ? "quit" : "tray";
                QCOMPARE(dialog.selectedAction(settings), choice);
                QCOMPARE(settings.value("close_behavior").toString(), remember ? choice : QString());
            }
        }
    }

    /**
     * standardButtons() - 切换三语后核对原生确认按钮和文本菜单
     */
    void standardButtons()
    {
        for (const auto *lang : {"zh_tw", "en", "zh"}) {
            setUiLanguage(lang);
            QMessageBox box(QMessageBox::Question, "title", "text",
                            QMessageBox::Save | QMessageBox::Cancel);
            const auto saved = box.button(QMessageBox::Save)->text().remove('&');
            const auto expected = uiLanguage() == "en" ? "Save" : uiLanguage() == "zh" ? "保存" : "儲存";
            QVERIFY2(saved.startsWith(expected), qPrintable(saved));
            const auto copy = QCoreApplication::translate("QLineEdit", "&Copy");
            QCOMPARE(copy, uiLanguage() == "en" ? "&Copy" : uiLanguage() == "zh" ? "复制(&C)" : "複製(&C)");
        }
    }

    /**
     * diagnosticPrivacy() - 旧日志轮转三次后用标准库验证 ZIP 结构、校验和及白名单
     */
    void diagnosticPrivacy()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath("settings-3.ini");
        QSettings settings(path, QSettings::IniFormat);
        for (const QString key : {"send_text", "script_lib", "triggers", "last_project_path", "history",
                                   "sessions", "device_registers", "webhook_url", "secret-never-export/path", "theme"})
            settings.setValue(key, "secret-never-export");
        settings.setValue("language", "zh_tw");
        for (int i = 0; i < 5; ++i) {
            QFile file(path + ".log");
            QVERIFY(file.open(QIODevice::WriteOnly));
            const auto record = "2026-01-01T00:00:00.000Z start " + QByteArray::number(i) + "\nsecret-never-export\n";
            QCOMPARE(file.write(record.leftJustified(2 << 20, 'x')), 2 << 20);
            file.close();
            Diagnostics::note(path, Diagnostics::Event::Start, 3);
        }
        Diagnostics::note(dir.filePath("settings-2.ini"), Diagnostics::Event::Stop, 42);
        Diagnostics::note(path, Diagnostics::Event::LinkFailure, 1, "session_conflict");
        Diagnostics::note(path, Diagnostics::Event::LinkFailure, 2, "secret-never-export\n");
        const auto zip = dir.filePath("诊断.zip");
        QVERIFY(Diagnostics::bundle(settings, zip).isEmpty());
        QProcess check;
        check.start(qEnvironmentVariable("COMMTOOL_PYTHON", "python"), {"-I", "-B", "-c", R"(
import sys, zipfile, json
with zipfile.ZipFile(sys.argv[1]) as z:
    assert z.testzip() is None
    assert len(z.namelist())==6
    assert all(b'secret-never-export' not in z.read(f) for f in z.namelist())
    assert b'start 3' in z.read('logs/commtool.log') and b'stop 42' not in z.read('logs/commtool.log')
    assert z.read('logs/commtool.log.3')==b'2026-01-01T00:00:00.000Z start 2\n'
    assert b'link_error 1 conflict' in z.read('logs/commtool.log')
    assert b'link_error 2 other' in z.read('logs/commtool.log')
    settings = json.loads(z.read('settings-redacted.json'))
    assert settings['safe_values']=={'language':'zh_tw'}
    assert 'last_project_path' in settings['keys'] and 'sessions' in settings['keys']
    assert z.getinfo('settings-redacted.json').compress_type == zipfile.ZIP_DEFLATED
    system = json.loads(z.read('system.json'))
    assert system['dependencies']['Qt'].startswith('6.')
    assert system['dependencies']['Python'].startswith('3.')
    assert 'pyserial' in system['dependencies'] and 'openpyxl' in system['dependencies']
    assert system['qt_warnings'] >= 0 and system['qt_errors'] >= 0
)", zip});
        QVERIFY(check.waitForFinished(15000));
        QVERIFY2(check.exitCode() == 0, check.readAllStandardError().constData());
    }

    /**
     * openToolAppearance() - 已打开的非模态工具随主窗切换语言及 Windows 标题栏主题
     */
    void openToolAppearance()
    {
        QTemporaryDir dir;
        QSettings ini(dir.filePath("appearance.ini"), QSettings::IniFormat);
        MainWindow window(ini);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        window.toolbox_ = new Toolbox(&window);
        window.toolbox_->setAttribute(Qt::WA_DontShowOnScreen);
        window.devices_->setAttribute(Qt::WA_DontShowOnScreen);
        window.openTool("tb_title");
        window.openTool("device_title");
        const QList<QWidget *> tools{window.toolbox_, window.devices_};
        window.skin_->setCurrentIndex(window.skin_->findData("aurora"));
        for (const auto mode : {"dark", "light", "dark"}) {
            window.glassMode_->setCurrentIndex(window.glassMode_->findData(mode));
            QCoreApplication::processEvents();
            QCOMPARE(uiColor("mode"), QString(mode));
#ifdef Q_OS_WIN
            if (QApplication::platformName() == "windows") {
                for (auto *tool : tools) {
                    BOOL dark = FALSE;
                    const auto handle = reinterpret_cast<HWND>(tool->winId());
                    if (SUCCEEDED(DwmGetWindowAttribute(handle, 20, &dark, sizeof(dark))))
                        QCOMPARE(bool(dark), QString(mode) == "dark");
                }
            }
#endif
        }
        for (const auto language : {"en", "zh_tw", "zh"}) {
            window.language_->setCurrentIndex(window.language_->findData(language));
            bool help = false;
            for (auto *tool : tools) {
                int checked = 0;
                for (auto *item : tool->findChildren<QWidget *>()) {
                    if (item->property("ui_tip") == "device_help_btn") {
                        QCOMPARE(item->toolTip(), tipHtml(trKey("device_help_btn")));
                        help = true;
                    }
                    const auto key = item->property("ui_key").toString();
                    if (key.isEmpty() || !item->property("text").isValid())
                        continue;
                    QCOMPARE(item->property("text").toString(), trKey(key));
                    ++checked;
                }
                QVERIFY(checked >= 14);
            }
            QVERIFY(help);
        }
    }

    /**
     * statusDetails() - 未连接时组播标签显示组地址，文件日志与版本文字之间保留分隔
     */
    void statusDetails()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("details.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        auto &s = window.sessions_.current();
        s.protocol = "UDP Multicast";
        s.fields = {{"net_local_ip", "127.0.0.1"}, {"net_group_addr", "239.255.42.37"},
                    {"net_local_port", 6000}};
        window.refreshTabs();
        QVERIFY(window.tabs_->tabToolTip(0).contains("239.255.42.37:6000"));
        QVERIFY(window.logs_.start(s.id, dir.filePath("a.log"), "UDP", 0).isEmpty());
        window.logState();
        QVERIFY(window.logPath_->text().endsWith("│"));
    }

    /**
     * serialMessages() - 区分串口打开失败、运行中断线和热更新完成
     */
    void serialMessages()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("messages.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        auto &store = window.sessions_;
        store.current().protocol = "Serial";
        for (const auto reason : {"[Errno 32]", "device was removed", "broken pipe", "[Errno 104]"}) {
            emit store.linkError(0, reason, true);
            QVERIFY(window.statusBar()->currentMessage().contains(trKey("err_hint_disconnected")));
        }
        for (const auto reason : {"[Errno 13]", "could not exclusively lock"}) {
            emit store.linkError(0, reason);
            QVERIFY(window.statusBar()->currentMessage().contains(trKey("err_hint_permission")));
        }
        for (const auto reason : {"[Errno 2]", "FileNotFoundError"}) {
            emit store.linkError(0, reason);
            QVERIFY(window.statusBar()->currentMessage().contains(trKey("err_hint_port_missing")));
        }
        emit store.linkError(0, "Permission denied");
        QCOMPARE(window.statusBar()->currentMessage(),
                 trKey("err_open_failed").replace("{e}", trKey("err_hint_permission") + " · Permission denied"));
        emit store.linkError(0, "No such file or directory");
        QVERIFY(window.statusBar()->currentMessage().contains(trKey("err_hint_port_missing")));
        emit store.linkError(0, "ClearCommError failed", true);
        QCOMPARE(window.statusBar()->currentMessage(),
                 trKey("err_serial_runtime").replace("{e}", trKey("err_hint_disconnected") + " · ClearCommError failed"));
        store.current().fields["ser_baud"] = "115200";
        emit store.serialConfigured(0);
        QVERIFY(window.statusBar()->currentMessage().contains("115200 8N1"));
        for (const auto protocol : {"TCP Client", "TCP Server", "UDP", "UDP Multicast"}) {
            store.current().protocol = protocol;
            const auto key = store.current().protocol == "TCP Client" ? "err_connect_failed"
                    : store.current().protocol == "TCP Server" ? "err_listen_failed" : "err_bind_failed";
            emit store.linkError(0, "err_hint_permission");
            QCOMPARE(window.statusBar()->currentMessage(), trKey(key).replace("{e}", trKey("err_hint_permission")));
        }
    }

    /**
     * legacySettings() - 从无 sessions_v1 的平铺配置恢复旧版草稿和连接选项
     */
    void legacySettings()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("old.ini"), QSettings::IniFormat);
        settings.setValue("net_proto", "Virtual");
        settings.setValue("rx_hex", true);
        settings.setValue("tx_hex", true);
        settings.setValue("send_text", "AA 55");
        settings.setValue("terminal_echo", true);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QCOMPARE(window.sessions_.current().protocol, QString("Virtual"));
        QVERIFY(!window.sessions_.current().generation);
        QVERIFY(window.sessions_.current().display.value("tx_hex").toBool());
        QCOMPARE(window.input_->toPlainText(), QString("AA 55"));
        QVERIFY(window.openProject(":/fixed_header_demo.ctproj"));
        QVERIFY(!window.snapshot().value("terminal_echo").toBool());
        QVERIFY(window.saveProject(true, dir.filePath("copy.ctproj")));
        QVERIFY(window.close());
    }

    /**
     * sharedWrap() - 在全部会话同步换行模式并从窗口设置恢复
     */
    void sharedWrap()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("wrap.ini"), QSettings::IniFormat);
        {
            MainWindow window(settings);
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.show();
            auto *wrap = window.findChild<QAbstractButton *>("sw_wrap");
            QVERIFY(wrap);
            auto *first = window.output_;
            QCOMPARE(window.sessions_.add(), 1);
            auto *second = window.output_;
            QVERIFY(first != second);
            wrap->setChecked(false);
            QCOMPARE(first->lineWrapMode(), QTextEdit::NoWrap);
            window.tabs_->setCurrentIndex(0);
            QVERIFY(!wrap->isChecked());
            wrap->setChecked(true);
            QCOMPARE(second->lineWrapMode(), QTextEdit::WidgetWidth);
            window.applyTerminalSettings({{"wrap", false}});
            QCOMPARE(second->lineWrapMode(), QTextEdit::NoWrap);
            QVERIFY(!window.snapshot().value("wrap").toBool());
            QVERIFY(window.close());
        }
        QVERIFY(!settings.value("wrap", true).toBool());
        MainWindow restored(settings);
        restored.setAttribute(Qt::WA_DontShowOnScreen);
        restored.show();
        QCOMPARE(restored.output_->lineWrapMode(), QTextEdit::NoWrap);
        restored.tabs_->setCurrentIndex(1);
        QCOMPARE(restored.output_->lineWrapMode(), QTextEdit::NoWrap);
    }

    /**
     * switchWithoutWrite() - 切换标签不在主线程重复写终端配置，关闭后保留控制项
     */
    void switchWithoutWrite()
    {
        QTemporaryDir dir;
        ObservedSettings settings(dir.filePath("switch.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto *echo = window.findChild<QAbstractButton *>("sw_term_echo");
        auto *ending = window.findChild<QComboBox *>("cb_term_enter");
        QVERIFY(echo && ending);
        echo->setChecked(true);
        ending->setCurrentIndex(2);
        QCOMPARE(window.sessions_.add(), 1);
        QCoreApplication::sendPostedEvents(&settings, QEvent::UpdateRequest);
        QVERIFY(settings.writes > 0);
        settings.writes = 0;
        for (int i = 0; i < 12; ++i) {
            window.tabs_->setCurrentIndex(i % 2);
            QCOMPARE(window.sessions_.currentIndex(), i % 2);
            QCoreApplication::sendPostedEvents(&settings, QEvent::UpdateRequest);
        }
        QCOMPARE(settings.writes, 0);
        QVERIFY(window.close());
        QCOMPARE(settings.value("terminal_enter").toInt(), 2);
        QVERIFY(settings.value("terminal_echo").toBool());
    }

    /**
     * autosave() - 验证后台快照落盘且关闭时的新草稿不会被旧快照覆盖
     */
    void autosave()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("autosave.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        window.input_->setPlainText("first");
        QTRY_VERIFY_WITH_TIMEOUT(settings.value("sessions_v1").toString().contains("first"), 5000);
        window.sessions_.openVirtual(true);
        window.input_->setPlainText("queued");
        window.sendDraft();
        window.sendTools_->reload(true);
        QCOMPARE(window.sendTools_->historySnapshot(), QString(R"(["queued"])"));
        window.save(true);
        window.input_->setPlainText("final");
        QVERIFY(window.close());
        SessionStore restored;
        QVERIFY(restored.restore(settings));
        QCOMPARE(restored.current().draft, QString("final"));
        QCOMPARE(settings.value("send_history").toString(), QString(R"(["queued"])"));
    }

    /**
     * deleteProfileMenu() - 仅列出空闲编号配置，取消后保留文件，确认后刷新菜单
     */
    void deleteProfileMenu()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        auto current = lockProfile(dir.path(), 4);
        QCOMPARE(current.slot, 4);
        QSettings settings(current.path, QSettings::IniFormat);
        settings.setValue("language", "zh");
        settings.sync();
        MainWindow window(settings, 4);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QCoreApplication::processEvents();

        auto inspect = [&](bool available, QMessageBox::StandardButton answer) {
            bool opened = false, confirmed = false;
            QObject callbacks;
            QTimer poll;
            connect(&poll, &QTimer::timeout, &callbacks, [&] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu || menu->parentWidget() != &window || !menu->isVisible())
                    return;
                poll.stop();
                menu->close();
                opened = true;
                auto *open = menu->actions().first()->menu();
                QVERIFY(open);
                QStringList expected;
                for (int i = 1; i <= 8; ++i) {
                    if (!QFileInfo(profilePath(dir.path(), i)).isFile())
                        continue;
                    const auto name = i == 1 ? trKey("profile_main")
                                             : trKey("profile_n").replace("{n}", QString::number(i));
                    if (i == 4 || (i == 2 && !available))
                        expected << trKey(i == 4 ? "profile_current" : "profile_busy").replace("{name}", name);
                    else
                        expected << name;
                }
                expected << trKey("new_window_auto");
                QStringList actual;
                for (auto *item : open->actions())
                    if (!item->isSeparator())
                        actual << item->text();
                QCOMPARE(actual, expected);
                const auto folder = qEnvironmentVariable("COMMTOOL_MENU_SHOTS");
                if (expected.size() == 2 && !folder.isEmpty()) {
                    QDir().mkpath(folder);
                    open->setAttribute(Qt::WA_DontShowOnScreen);
                    open->ensurePolished();
                    open->resize(open->sizeHint());
                    QVERIFY(open->grab().save(folder + "/open-profile.png"));
                    QVERIFY(menu->grab().save(folder + "/help.png"));
                }
                QAction *entry = nullptr;
                for (auto *action : menu->actions())
                    if (action->text() == trKey("delete_profile"))
                        entry = action;
                QCOMPARE(bool(entry), available);
                if (!entry)
                    return;
                QVERIFY(entry->isEnabled() && entry->menu());
                const auto items = entry->menu()->actions();
                QCOMPARE(items.size(), 1);
                QCOMPARE(items.first()->text(), trKey("profile_n").replace("{n}", "2"));
                QVERIFY(items.first()->isEnabled());
                QTimer::singleShot(0, &callbacks, [&] {
                    auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                    if (box) {
                        confirmed = true;
                        box->button(answer)->click();
                    }
                });
                items.first()->trigger();
            });
            /* Cocoa 首次激活窗口时可能先收起弹窗，仅在尚未触发动作时重新打开。 */
            QElapsedTimer elapsed;
            elapsed.start();
            poll.start(10);
            do {
                window.helpMenu();
                if (!opened)
                    QTest::qWait(20);
            } while (!opened && elapsed.elapsed() < 2000);
            QVERIFY(opened);
            QCOMPARE(confirmed, available);
        };
        inspect(false, QMessageBox::Cancel);
        const auto main = dir.filePath("settings.ini");
        const auto other = dir.filePath("settings-2.ini");
        for (const auto &path : {main, other}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.close();
        }
        {
            const auto busy = lockProfile(dir.path(), 2);
            QCOMPARE(busy.slot, 2);
            inspect(false, QMessageBox::Cancel);
        }
        inspect(true, QMessageBox::Cancel);
        QVERIFY(QFile::exists(other));
        inspect(true, QMessageBox::Yes);
        QVERIFY(!QFile::exists(other));
        QVERIFY(QFile::exists(main) && QFile::exists(current.path));
        inspect(false, QMessageBox::Cancel);
    }

    /**
     * profileGeometry() - 切换时沿用当前窗口几何，单独启动仍读取目标存档
     */
    void profileGeometry()
    {
        QTemporaryDir dir;
        auto first = acquireProfile(dir.path(), 1);
        QSettings source(first.path, QSettings::IniFormat);
        QSettings other(profilePath(dir.path(), 2), QSettings::IniFormat);
        QWidget saved;
        saved.setGeometry(12, 14, 980, 630);
        other.setValue("geometry", saved.saveGeometry());
        other.sync();
        MainWindow window(source);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        window.setGeometry(24, 28, 1080, 690);
        const auto geometry = window.saveGeometry();
        /* 小屏离屏平台会收窄窗口，按相同屏幕和最小尺寸独立恢复一份。 */
        QWidget expected(nullptr, window.windowFlags());
        expected.setMinimumSize(window.minimumSize());
        QVERIFY(expected.restoreGeometry(geometry));
        const auto previous = other.value("geometry");
        window.switchProfile(2);
        const auto next = window.takeProfile();
        QCOMPARE(next.slot, 2);
        QCOMPARE(next.geometry, geometry);
        QCOMPARE(other.value("geometry"), previous);
        MainWindow switched(other, next.slot, next.geometry);
        QCOMPARE(switched.size(), expected.size());
        QCOMPARE(switched.pos(), expected.pos());
    }

    /**
     * profileSwitch() - 在八个锁全满时拒绝新窗口，切换后保持锁及旧草稿
     */
    void profileSwitch()
    {
        QTemporaryDir dir;
        auto current = acquireProfile(dir.path(), 1);
        std::vector<Profile> held;
        for (int index = 2; index <= 8; ++index) {
            held.push_back(acquireProfile(dir.path(), 1));
            QCOMPARE(held.back().slot, index);
        }
        QVERIFY(!acquireProfile(dir.path(), 1).slot);
        QSettings settings(current.path, QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        window.input_->setPlainText("保留草稿");
        window.switchProfile(8);
        QVERIFY(window.isVisible());
        held.pop_back();
        const auto id = window.sessions_.current().id;
        QVERIFY(window.sessions_.claimTask(id, "script").isEmpty());
        window.switchProfile(8);
        QVERIFY(window.isVisible());
        QVERIFY(!window.takeProfile().slot);
        window.sessions_.releaseTask(id, "script");
        window.switchProfile(8);
        QVERIFY(!window.isVisible());
        const auto next = window.takeProfile();
        QCOMPARE(next.slot, 8);
        QVERIFY(!lockProfile(dir.path(), 8).slot);
        SessionStore restored;
        QVERIFY(restored.restore(settings));
        QCOMPARE(restored.current().draft, QString("保留草稿"));
    }

    /**
     * projectEntries() - 核对最近工程的新增、切换、清空和无工程时的菜单
     */
    void projectEntries()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QCoreApplication::processEvents();
        auto inspect = [&](const QString &path, bool clear) {
            QObject callbacks;
            bool opened = false;
            QTimer::singleShot(0, &callbacks, [&] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu)
                    return;
                menu->close();
                opened = true;
                QMenu *recent = nullptr;
                bool close = false;
                for (auto *item : menu->actions()) {
                    if (item->text() == trKey("project_recent"))
                        recent = item->menu();
                    if (item->text() == trKey("project_close"))
                        close = true;
                    if (item->menu())
                        QVERIFY(!item->menu()->isEmpty());
                }
                QCOMPARE(close, !window.projectName_.isEmpty());
                QCOMPARE(bool(recent), !path.isEmpty());
                if (recent) {
                    QCOMPARE(recent->actions().first()->text(), QFileInfo(path).fileName());
                    QCOMPARE(recent->actions().first()->toolTip(), path);
                    if (clear)
                        recent->actions().last()->trigger();
                }
            });
            window.project_->click();
            QVERIFY(opened);
        };
        inspect({}, false);
        QVERIFY(window.quickRecent_->isHidden());
        const auto first = dir.filePath("first.ctproj");
        const auto second = dir.filePath("second.ctproj");
        QVERIFY(window.saveProject(true, first));
        inspect(first, false);
        QVERIFY(window.quickRecent_->isVisible());
        QVERIFY(window.saveProject(true, second));
        QCOMPARE(window.quickRecent_->toolTip(), second);
        window.setProject({}, {}, {});
        QTest::mouseClick(window.quickRecent_, Qt::LeftButton);
        QCOMPARE(window.projectPath_, second);
        inspect(second, true);
        QVERIFY(window.quickRecent_->isHidden());
        inspect({}, false);
        QVERIFY(QFile::exists(first) && QFile::exists(second));
    }

    /**
     * statusEntries() - 从收发标签右键打开图表、重置统计并保留终端正文
     */
    void statusEntries()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QCoreApplication::processEvents();
        auto &sessions = window.sessions_;
        QVERIFY(sessions.openVirtual(true));
        QVERIFY(sessions.sendBytes("example").isEmpty());
        QTRY_COMPARE(sessions.current().rxBytes, 7u);
        const auto text = window.output_->toPlainText();
        QVERIFY(text.contains("example"));
        auto choose = [&](QLabel *label, const QString &key) {
            bool called = false;
            QObject callbacks;
            QTimer::singleShot(0, &callbacks, [&] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu)
                    return;
                menu->close();
                for (auto *action : menu->actions())
                    if (action->text() == trKey(key)) {
                        called = true;
                        action->trigger();
                    }
            });
            const auto pos = label->rect().center();
            QContextMenuEvent event(QContextMenuEvent::Mouse, pos, label->mapToGlobal(pos));
            QApplication::sendEvent(label, &event);
            QVERIFY(called);
        };
        QVERIFY(window.statTip(false).contains("min=7 avg=7.0 max=7"));
        QVERIFY(window.statTip(true).contains("&lt;=16:1"));
        QTest::mouseClick(window.tx_, Qt::LeftButton);
        QVERIFY(!window.structured_->isVisible());
        choose(window.rx_, "plot_io_graph");
        QVERIFY(window.plot_->isVisible());
        window.plot_->hide();
        sessions.noteEvent(0, SessionStore::Event::SequenceTimeout);
        sessions.noteEvent(0, SessionStore::Event::ModbusTimeout, 2);
        QVERIFY(window.statTip(true).contains("seq=1 mbm=2 conn=0"));
        choose(window.tx_, "stat_reset");
        QVERIFY(window.statTip(false).contains("seq=0 mbm=0 conn=0"));
        QCOMPARE(sessions.current().rxBytes, 0u);
        QCOMPARE(sessions.current().txPackets, 0u);
        QVERIFY(!window.statTip(false).contains("min="));
        QCOMPARE(window.output_->toPlainText(), text);
        QVERIFY(sessions.current().open);
        QVERIFY(sessions.sendBytes("ok").isEmpty());
        QTRY_COMPARE(sessions.current().rxBytes, 2u);
        disconnect(window.receiveTools_, nullptr, &window, nullptr);
        QSignalSpy save(window.receiveTools_, &ReceiveTools::exportSettings);
        QSignalSpy load(window.receiveTools_, &ReceiveTools::importSettings);
        for (auto *key : window.findChildren<QShortcut *>())
            if (key->key() == QKeySequence("Ctrl+Shift+S") || key->key() == QKeySequence("Ctrl+Shift+O"))
                key->activated();
        QCOMPARE(save.size(), 1);
        QCOMPARE(load.size(), 1);
        QObject callbacks;
        bool checked = false;
        QTimer::singleShot(0, &callbacks, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            menu->close();
            for (auto *item : menu->actions()) {
                if (item->text() == trKey("cfg_export") || item->text() == trKey("cfg_import"))
                    item->trigger();
                if (item->text() == trKey("ctx_select_all")) {
                    QVERIFY(item->isEnabled());
                    item->trigger();
                    checked = true;
                }
            }
        });
        window.output_->customContextMenuRequested(QPoint(5, 5));
        QVERIFY(checked);
        QVERIFY(window.output_->textCursor().hasSelection());
        QCOMPARE(save.size(), 2);
        QCOMPARE(load.size(), 2);
    }

    /**
     * nativeFiles() - 在隔离目录中通过原生对话框检查文件操作入口
     *
     * Context: 仅由 windows_dialogs.py 启动，驱动按进程标识验证原生文件框。
     */
    void nativeFiles()
    {
        const auto dir = qEnvironmentVariable("COMMTOOL_NATIVE_CASES");
        if (dir.isEmpty())
            return;
        QDir root(dir);
        QVERIFY(root.exists());
        QVERIFY(!QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs));
        QSettings settings(root.filePath("test.ini"), QSettings::IniFormat);
        settings.setValue("connection_presets", "[{\"name\":\"serial\",\"net_proto\":\"Serial\",\"ser_port\":\"loop://\"}]");
        settings.setValue("sequence_rules", "[{\"send\":\"ABC\",\"expect\":\"ABC\",\"timeout\":500}]");
        settings.setValue("snippets", "[{\"name\":\"test\",\"text\":\"hello\"}]");
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QTest::qWait(100);
        auto ask = [&](QString tag, QString mode = "cancel", QString file = {}) {
            QSaveFile request(root.filePath("request"));
            QVERIFY(request.open(QIODevice::WriteOnly));
            request.write((tag + "|" + mode + "|" + file).toUtf8());
            QVERIFY(request.commit());
        };
        auto button = [](QString key, int index = 0) -> QPushButton * {
            for (auto *host : QApplication::topLevelWidgets()) {
                if (!host->isVisible())
                    continue;
                for (auto *b : host->findChildren<QPushButton *>()) {
                    if (b->window() == host && b->isVisible() && b->isEnabled()
                        && (b->property("ui_key") == key || b->property("presetKey") == key)
                        && index-- == 0)
                        return b;
                }
            }
            return nullptr;
        };
        auto click = [&](QString key, QString mode = "cancel", QString leaf = {}, int index = 0) {
            auto *b = button(key, index);
            QVERIFY2(b, qPrintable(key));
            auto tag = key;
            if (key == "seq_steps_menu")
                tag = mode == "save" ? "steps-out" : "steps-in";
            if (key == "plot_export" && leaf == "frames.csv")
                tag = "frame-export";
            if (key == "xfer_browse")
                tag = mode == "save" ? "xfer-receive" : "xfer-send";
            ask(tag, mode, leaf);
            b->click();
        };
        auto data = [&](QString leaf) {
            QFile file(root.filePath(leaf));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        auto menu = [&](QString key) {
            QTimer::singleShot(50, &window, [key] {
                auto *popup = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                QVERIFY(popup);
                for (auto *action : popup->actions()) {
                    if (action->text() == trKey(key)) {
                        popup->setActiveAction(action);
                        QTest::keyClick(popup, Qt::Key_Return);
                        return;
                    }
                }
                popup->close();
                QFAIL(qPrintable(key));
            });
        };
        QTimer messages;
        connect(&messages, &QTimer::timeout, &window, [] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                box->reject();
        });
        messages.start(100);
        window.input_->setPlainText("before");
        const QString target = "中文 样例.json";
        ask("cfg-out", "save", target);
        window.transferSettings(false);
        const auto exported = data(target);
        QVERIFY(exported.contains("before"));
        window.input_->setPlainText("pending");
        ask("overwrite", "decline", target);
        window.transferSettings(false);
        QCOMPARE(data(target), exported);
        ask("invalid", "bad", "no-such-file.json");
        window.transferSettings(true);
        QCOMPARE(window.input_->toPlainText(), "pending");
        ask("bad-name", "bad", "非法<名称>.json");
        window.transferSettings(false);
        QCOMPARE(window.input_->toPlainText(), "pending");
        QFile bad(root.filePath("bad.json"));
        QVERIFY(bad.open(QIODevice::WriteOnly));
        bad.write("{\"settings\":{\"device_registers\":[42],\"send_text\":\"lost\"}}");
        bad.close();
        const auto before = settings.value("device_registers");
        ask("malformed", "open", "bad.json");
        window.transferSettings(true);
        QCOMPARE(window.input_->toPlainText(), "pending");
        QCOMPARE(settings.value("device_registers"), before);
        QVERIFY(window.statusBar()->currentMessage().contains("device_registers"));
        ask("cfg-in", "open", target);
        window.transferSettings(true);
        QCOMPARE(window.input_->toPlainText(), "before");
        SessionStore restored;
        QVERIFY(restored.restore(settings));
        QCOMPARE(restored.count(), 1);
        QCOMPARE(restored.current().draft, "before");
        ask("no-extension", "save", "无后缀");
        window.transferSettings(false);
        QVERIFY(!data("无后缀.json").isEmpty());
        click("read_file");
        QCOMPARE(window.input_->toPlainText(), "before");
        window.output_->setPlainText("receiver");
        ask("recv-save", "save", "收发.log");
        window.side_->btn_save->click();
        QVERIFY(data("收发.log").contains("receiver"));
        ask("live-log");
        window.toggleLog(true);
        QVERIFY(window.logs_.current(window.sessions_.current().id).isEmpty());
        ask("diagnostics", "save", "diagnostics.zip");
        window.exportDiagnostics();
        QVERIFY(data("diagnostics.zip").startsWith("PK"));
        ask("project-save", "save", "工程.ctproj");
        menu("project_save_as");
        window.project_->click();
        QVERIFY(!data("工程.ctproj").isEmpty());
        ask("project-open", "open", "工程.ctproj");
        menu("project_open");
        window.project_->click();
        QVERIFY(window.projectPath_.endsWith("工程.ctproj"));
        auto *presets = window.side_->findChild<ConnectionPresets *>();
        QVERIFY(presets);
        presets->setAttribute(Qt::WA_DontShowOnScreen);
        presets->openManager();
        click("cpreset_import");
        click("cpreset_export", "save", "presets.json");
        QVERIFY(!data("presets.json").isEmpty());
        presets->close();
        window.openTool("device_title");
        QVERIFY(button("device_add"));
        button("device_add")->click();
        click("device_export", "save", "table.csv");
        QVERIFY(data("table.csv").contains("address"));
        click("device_import", "open", "table.csv");
        window.devices_->close();
        window.openTool("sc_title");
        click("sc_import");
        click("sc_export", "save", "scripts.json");
        QVERIFY(!data("scripts.json").isEmpty());
        window.scripts_->close();
        QVERIFY(button("snip_title"));
        button("snip_title")->click();
        click("snip_import");
        click("snip_export", "save", "snips.json");
        QVERIFY(!data("snips.json").isEmpty());
        button("snip_export")->window()->close();
        window.openTool("xfer_title");
        click("xfer_browse");
        auto *xfer = button("xfer_browse")->window();
        for (auto *radio : xfer->findChildren<QRadioButton *>())
            if (radio->text() == trKey("xfer_dir_recv"))
                radio->click();
        click("xfer_browse", "save", "receive.bin");
        QVERIFY(!QFileInfo::exists(root.filePath("receive.bin")));
        xfer->close();
        window.hardware_->showRtt();
        QTRY_VERIFY_WITH_TIMEOUT(button("rtt_dev_driver_change"), 8000);
        click("rtt_dev_driver_change");
        button("rtt_dev_driver_change")->window()->close();
        ask("installer-target");
        Updates::Release release;
        release.platform = Updates::Platform::Windows;
        release.version = "3.0.0";
        QVERIFY(UpdateTools::chooseInstaller(&window, "CommTool", release).isEmpty());
        window.openTool("structured_title");
        click("structured_open");
        click("structured_save", "save", "structured.csv");
        QTRY_VERIFY_WITH_TIMEOUT(!data("structured.csv").isEmpty(), 8000);
        window.structured_->close();
        window.openTool("plot_open");
        window.plot_->samples(window.sessions_.current().id, {{"sample", 1.5}});
        click("plot_export", "save", "plot.csv");
        QTRY_VERIFY(!data("plot.csv").isEmpty());
        window.plot_->close();
        window.openTool("frame_open");
        auto *fields = window.findChild<QLineEdit *>("RuleFields");
        QVERIFY(fields);
        fields->setText("code=0:u8x");
        QVERIFY(button("frame_apply"));
        button("frame_apply")->click();
        QVERIFY(window.sessions_.openVirtual(true));
        QVERIFY(window.sessions_.sendBytes("ABC").isEmpty());
        QTRY_COMPARE(window.sessions_.current().rxBytes, 3u);
        auto *table = window.findChild<QTableWidget *>("FrameTable");
        QVERIFY(table);
        QTRY_COMPARE(table->rowCount(), 1);
        click("plot_export", "save", "frames.csv");
        QVERIFY(!data("frames.csv").isEmpty());
        button("plot_export")->window()->close();
        window.openTool("seq_title");
        click("seq_csv_btn");
        menu("seq_steps_export");
        click("seq_steps_menu", "save", "steps.json");
        QVERIFY(!data("steps.json").isEmpty());
        menu("seq_steps_import");
        click("seq_steps_menu", "open", "steps.json");
        QVERIFY(button("seq_run"));
        button("seq_run")->click();
        QTRY_VERIFY_WITH_TIMEOUT(button("seq_export"), 8000);
        click("seq_export", "save", "report.html");
        QTRY_VERIFY_WITH_TIMEOUT(!data("report.html").isEmpty(), 15000);
        window.sequences_->close();
        window.sessions_.closeLink();
        Record::Capture cap;
        cap.link = {{"proto", "UDP"}, {"local_ip", "127.0.0.1"}, {"local_port", 7500},
                    {"remote_ip", "127.0.0.2"}, {"remote_port", 8000}};
        cap.append(250., false, "RX", "127.0.0.2:8000", {});
        QVERIFY(cap.save(root.filePath("a.ctrec")).isEmpty());
        cap.append(251., true, "TX", {}, {});
        QVERIFY(cap.save(root.filePath("b.ctrec")).isEmpty());
        window.openTool("rr_title");
        click("rr_load", "open", "b.ctrec");
        click("rr_save", "save", "copy.ctrec");
        QVERIFY(!data("copy.ctrec").isEmpty());
        click("rr_export_pcap", "save", "capture.pcapng");
        QVERIFY(data("capture.pcapng").startsWith(QByteArray::fromHex("0a0d0d0a")));
        button("rr_save")->window()->close();
        window.openTool("rd_title");
        click("rd_choose", "open", "a.ctrec");
        click("rd_choose", "open", "b.ctrec", 1);
        QVERIFY(button("rd_compare"));
        button("rd_compare")->click();
        click("rd_export", "save", "diff.csv");
        QVERIFY(!data("diff.csv").isEmpty());
        QVERIFY(!QFileInfo::exists(root.filePath("request")));
    }

    /**
     * fileDialogs() - 通过 Qt 文件选择器核对取消、错误、覆盖、导出和导入恢复
     */
    void fileDialogs()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto ini = dir.filePath("settings.ini");
        const auto target = dir.filePath("中文 路径.json");
        const auto bad = dir.filePath("bad.json");
        const auto original = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        const auto reset = qScopeGuard([original] {
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, original);
        });
        {
            QSettings settings(ini, QSettings::IniFormat);
            MainWindow window(settings);
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.show();
            QCoreApplication::processEvents();
            auto choose = [&](bool importing, const QString &path, bool decline = false,
                              QPushButton *button = nullptr) {
                QTimer poll;
                bool selected = false, rejected = false;
                connect(&poll, &QTimer::timeout, &window, [&] {
                    auto *modal = QApplication::activeModalWidget();
                    if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                        if (!button && importing && box->icon() == QMessageBox::Warning
                            && box->text() == trKey("sc_import_warn").replace("{n}", "1")) {
                            for (auto *choice : box->buttons()) {
                                if (box->buttonRole(choice) == QMessageBox::NoRole) {
                                    choice->click();
                                    return;
                                }
                            }
                        }
                        if (!importing && path == dir.filePath("blocked")
                            && box->text().contains(dir.filePath("blocked.json"))
                            && box->button(QMessageBox::Yes)) {
                            box->button(QMessageBox::Yes)->click();
                            return;
                        }
                        rejected = true;
                        box->reject();
                        return;
                    }
                    auto *dialog = qobject_cast<QFileDialog *>(modal);
                    if (!dialog)
                        return;
                    if (selected || path.isEmpty()) {
                        selected = true;
                        dialog->reject();
                        return;
                    }
                    selected = true;
                    dialog->setDirectory(dir.path());
                    auto *edit = dialog->findChild<QLineEdit *>("fileNameEdit");
                    if (!edit) {
                        dialog->reject();
                        QFAIL("Missing Qt file name editor");
                    }
                    edit->setText(path);
                    QTimer::singleShot(0, dialog, &QDialog::accept);
                });
                poll.start(50);
                if (button)
                    button->click();
                else if (importing)
                    window.receiveTools_->importSettings();
                else
                    window.receiveTools_->exportSettings();
                QVERIFY(selected);
                QCOMPARE(rejected, decline);
            };
            auto *presets = window.side_->findChild<ConnectionPresets *>();
            QVERIFY(presets);
            presets->setAttribute(Qt::WA_DontShowOnScreen);
            presets->openManager();
            QPushButton *read = nullptr, *write = nullptr;
            for (auto *b : presets->findChildren<QPushButton *>()) {
                if (b->property("presetKey") == "cpreset_import")
                    read = b;
                if (b->property("presetKey") == "cpreset_export")
                    write = b;
            }
            QVERIFY(read && write);
            const auto presetPath = dir.filePath("预设.json");
            QFile seed(presetPath);
            QVERIFY(seed.open(QIODevice::WriteOnly));
            seed.write("[{\"name\":\"demo\",\"net_proto\":\"Serial\",\"ser_port\":\"loop://\"}]");
            seed.close();
            choose(true, {}, false, read);
            choose(true, presetPath, false, read);
            QVERIFY(settings.value("connection_presets").toString().contains("demo"));
            const auto presetOut = dir.filePath("预设导出.json");
            choose(false, {}, false, write);
            choose(false, presetOut, false, write);
            QFile exported(presetOut);
            QVERIFY(exported.open(QIODevice::ReadOnly));
            const auto items = QJsonDocument::fromJson(exported.readAll()).object()["presets"].toArray();
            QCOMPARE(items.size(), 1);
            QCOMPARE(items.first().toObject()["ser_port"].toString(), QString("loop://"));
            presets->close();
            auto findAction = [](QWidget *root, const QString &key) -> QPushButton * {
                for (auto *b : root->findChildren<QPushButton *>())
                    if (b->property("ui_key").toString() == key && b->isVisible())
                        return b;
                return nullptr;
            };
            auto *readFile = findAction(&window, "read_file");
            QVERIFY(readFile);
            window.input_->setPlainText("untouched");
            choose(true, {}, false, readFile);
            QCOMPARE(window.input_->toPlainText(), QString("untouched"));
            const auto textFile = dir.filePath("测试 文本.txt");
            QFile txt(textFile);
            QVERIFY(txt.open(QIODevice::WriteOnly));
            txt.write("ABC");
            txt.close();
            window.side_->sw_tx_hex->setChecked(true);
            choose(true, textFile, false, readFile);
            QCOMPARE(window.input_->toPlainText(), QString("41 42 43"));
            window.side_->sw_tx_hex->setChecked(false);
            choose(true, textFile, false, readFile);
            QCOMPARE(window.input_->toPlainText(), QString("ABC"));
            const QList<QPair<QString, QStringList>> tools{
                {"device_title", {"device_import", "device_export"}},
                {"sc_title", {"sc_import", "sc_export"}},
                {"rr_title", {"rr_load"}},
                {"structured_title", {"structured_open"}},
                {"seq_title", {"seq_csv_btn"}},
                {"xfer_title", {"xfer_browse"}}
            };
            for (const auto &[id, keys] : tools) {
                window.openTool(id);
                QDialog *tool = nullptr;
                for (auto *w : QApplication::topLevelWidgets())
                    if (w->isVisible() && qobject_cast<QDialog *>(w) && findAction(w, keys.first()))
                        tool = qobject_cast<QDialog *>(w);
                QVERIFY2(tool, qPrintable(id));
                for (const auto &key : keys) {
                    auto *button = findAction(tool, key);
                    QVERIFY2(button && button->isEnabled(), qPrintable(key));
                    choose(true, {}, false, button);
                    QVERIFY(tool->isVisible());
                    if (key == "sc_import") {
                        const auto before = settings.value("script_lib");
                        QFile library(dir.filePath("scripts.json"));
                        QVERIFY(library.open(QIODevice::WriteOnly));
                        library.write("[{\"name\":\"rejected\",\"code\":\"pass\"}]");
                        library.close();
                        choose(true, library.fileName(), true, button);
                        QCOMPARE(settings.value("script_lib"), before);
                    }
                }
                QVERIFY(tool->close());
                QCOMPARE(window.input_->toPlainText(), QString("ABC"));
            }
            window.input_->setPlainText("draft-first");
            choose(true, {});
            choose(false, {});
            QCOMPARE(window.input_->toPlainText(), QString("draft-first"));
            QVERIFY(!QFileInfo::exists(target));
            choose(false, target);
            QFile saved(target);
            QVERIFY2(saved.open(QIODevice::ReadOnly), qPrintable(window.statusBar()->currentMessage()));
            const auto bytes = saved.readAll();
            saved.close();
            const auto payload = QJsonDocument::fromJson(bytes).object();
            QCOMPARE(payload["settings"]["send_text"].toString(), QString("draft-first"));
            QVERIFY(payload["settings"].toObject().contains("theme"));
            QVERIFY(QDir().mkdir(dir.filePath("blocked.json")));
            choose(false, dir.filePath("blocked"));
            QVERIFY(QFileInfo(dir.filePath("blocked.json")).isDir());
            QVERIFY(window.statusBar()->currentMessage().startsWith(trKey("cfg_export_fail").section("{err}", 0, 0)));
            window.input_->setPlainText("keep-on-cancel");
            choose(false, target, true);
            choose(false, target.chopped(5), true);
            QVERIFY(saved.open(QIODevice::ReadOnly));
            QCOMPARE(saved.readAll(), bytes);
            saved.close();
            for (const auto &invalid : {QByteArray("{"), QByteArray("[]"),
                                        QByteArray("{\"settings\":42}"), QByteArray("{\"unrecognized\":5}"),
                                        QByteArray("{\"send_text\":\"bad\",\"device_registers\":[42]}"),
                                        QByteArray("{\"device_plot_tags\":[{}]}"),
                                        QByteArray(R"({"send_text":"bad","multi_send_groups":[{"items":[42]}]})"),
                                        QByteArray(R"({"send_text":"bad","frame_templates":[{"fields":[["num","u8"]]}]})"),
                                        QByteArray(R"({"send_text":"bad","frame_builder_fields":[0]})"),
                                        QByteArray(R"({"send_text":"bad","modbus_master_views":[false]})"),
                                        QByteArray(R"({"send_text":"bad","modbus_master":"{}"})"),
                                        QByteArray("{\"send_text\":\"bad\",\"device_registers\":\"broken\"}")}) {
                QFile file(bad);
                QVERIFY(file.open(QIODevice::WriteOnly));
                QCOMPARE(file.write(invalid), invalid.size());
                file.close();
                window.statusBar()->clearMessage();
                choose(true, bad);
                QVERIFY(!window.statusBar()->currentMessage().isEmpty());
                QCOMPARE(window.input_->toPlainText(), QString("keep-on-cancel"));
            }
            QVERIFY(window.sessions_.add() >= 0);
            QCOMPARE(window.sessions_.count(), 2);
            window.input_->setPlainText("second");
            QFile scriptsOnly(dir.filePath("only-library.json"));
            QVERIFY(scriptsOnly.open(QIODevice::WriteOnly));
            scriptsOnly.write("{\"settings\":{\"script_lib\":[{\"name\":\"decline\",\"code\":\"pass\"}]}}");
            scriptsOnly.close();
            choose(true, scriptsOnly.fileName());
            QCOMPARE(window.sessions_.count(), 2);
            QCOMPARE(window.input_->toPlainText(), QString("second"));
            QVERIFY(window.sessions_.openVirtual(true));
            choose(true, target, true);
            QCOMPARE(window.sessions_.count(), 2);
            QVERIFY(window.sessions_.current().open);
            QCOMPARE(window.input_->toPlainText(), QString("second"));
            window.sessions_.closeLink();
            choose(true, target);
            QCOMPARE(window.sessions_.count(), 1);
            QVERIFY(!window.sessions_.current().open);
            QCOMPARE(window.input_->toPlainText(), QString("draft-first"));
            SessionStore restored;
            QVERIFY(restored.restore(settings));
            QCOMPARE(restored.count(), 1);
            QCOMPARE(restored.current().draft, QString("draft-first"));
            QVERIFY(window.close());
        }
        QSettings settings(ini, QSettings::IniFormat);
        MainWindow reopened(settings);
        QCOMPARE(reopened.sessions_.count(), 1);
        QCOMPARE(reopened.input_->toPlainText(), QString("draft-first"));
    }

    /**
     * deleteChoices() - 核对脚本和规则的确认卡片及删除后重建窗口的选中项
     */
    void deleteChoices()
    {
        QTemporaryDir dir;
        const auto ini = dir.filePath("choices.ini");
        const QString name = "<b>R&D</b>";
        {
            QSettings settings(ini, QSettings::IniFormat);
            settings.setValue("script_lib", R"([{"name":"main","code":"base"},{"name":"<b>R&D</b>","code":"draft"}])");
            settings.setValue("script_active", name);
            settings.setValue("triggers", R"([{"name":"<b>R&D</b>","pattern":"ABC"},{"name":"keep","pattern":"XYZ"}])");
            MainWindow window(settings);
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.show();
            window.openTool("sc_title");
            window.openTool("trg_title");
            auto *scripts = window.findChild<QComboBox *>("ScScript");
            auto *rules = window.findChild<QListWidget *>("TrgList");
            auto *editor = window.findChild<QPlainTextEdit *>("ScCode");
            QVERIFY(scripts && rules && editor);
            QCOMPARE(scripts->currentText(), name);
            QCOMPARE(editor->toPlainText(), QString("draft"));
            QCOMPARE(rules->count(), 2);
            for (const bool script : {true, false}) {
                const QString key = script ? "sc_delete" : "trg_del";
                const QString title = trKey(script ? "sc_delete" : "trg_del_title");
                const QString value = script ? "script_lib" : "triggers";
                const auto initial = settings.value(value);
                QPushButton *button = nullptr;
                for (auto *item : window.findChildren<QPushButton *>())
                    if (item->property("ui_key") == key)
                        button = item;
                QVERIFY(button && button->isEnabled());
                for (int step = 0; step < 5; ++step) {
                    QObject callbacks;
                    bool correct = false;
                    QTimer::singleShot(20, &callbacks, [&] {
                        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                        if (!dialog)
                            return;
                        auto *remove = dialog->findChild<QPushButton *>("DialogDangerBtn");
                        auto *cancel = dialog->findChild<QPushButton *>("DialogGhostBtn");
                        auto *body = dialog->findChild<QLabel *>("DialogBody");
                        bool heading = false;
                        for (auto *label : dialog->findChildren<QLabel *>())
                            heading |= label->text() == title;
                        correct = dialog->windowTitle().isEmpty() && dialog->windowFlags().testFlag(Qt::FramelessWindowHint)
                                  && heading && body && body->textFormat() == Qt::PlainText && body->text().contains(name)
                                  && cancel && cancel->text() == trKey("cancel") && cancel->isDefault()
                                  && remove && remove->text() == trKey(key) && !remove->autoDefault();
                        if (!correct || step == 3)
                            dialog->close();
                        else if (step < 2)
                            QTest::keyClick(dialog, step ? Qt::Key_Escape : Qt::Key_Return);
                        else
                            QTest::mouseClick(step == 2 ? cancel : remove, Qt::LeftButton);
                        if (dialog->isVisible()) {
                            correct = false;
                            dialog->reject();
                        }
                    });
                    button->click();
                    QVERIFY(correct);
                    QCOMPARE(script ? scripts->count() : rules->count(), step < 4 ? 2 : 1);
                    if (step < 4)
                        QCOMPARE(settings.value(value), initial);
                }
            }
            QCOMPARE(editor->toPlainText(), QString("base"));
            QCOMPARE(window.sessions_.current().txPackets, quint64(0));
            QVERIFY(window.close());
        }
        QSettings settings(ini, QSettings::IniFormat);
        MainWindow restored(settings);
        restored.setAttribute(Qt::WA_DontShowOnScreen);
        restored.show();
        restored.openTool("sc_title");
        restored.openTool("trg_title");
        auto *scripts = restored.findChild<QComboBox *>("ScScript");
        auto *rules = restored.findChild<QListWidget *>("TrgList");
        QVERIFY(scripts && rules);
        QCOMPARE(scripts->count(), 1);
        QCOMPARE(scripts->currentText(), QString("main"));
        QCOMPARE(rules->count(), 1);
        QVERIFY(rules->item(0)->text().contains("keep"));
        QVERIFY(restored.close());
    }

    /**
     * cancelWithEditors() - 取消主窗关闭保留二级窗口和未应用的轮询草稿
     */
    void cancelWithEditors()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("modbus_master", R"([{"name":"initial","func":3}])");
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QCoreApplication::processEvents();
        QVERIFY(window.saveProject(true, dir.filePath("cancel.ctproj")));
        for (const auto *key : {"fb_title", "frame_open", "mbm_open"})
            window.openTool(key);
        auto *builder = window.findChild<QDialog *>("FrameBuilderDialog");
        auto *parser = window.findChild<QDialog *>("FrameParseDialog");
        auto *master = window.findChild<QDialog *>("ModbusMasterDialog");
        QVERIFY(builder && parser && master);
        auto *draft = master->findChild<QLineEdit *>("mbm_name");
        QVERIFY(draft);
        draft->setText("draft");
        parser->findChild<QLineEdit *>("RuleFields")->setText("cancel:u16");
        QVERIFY(builder->isVisible() && parser->isVisible() && master->isVisible());
        QObject callbacks;
        bool asked = false;
        QTimer::singleShot(20, &callbacks, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                asked = box->text() == trKey("project_unsaved_body").replace("{name}", window.projectName_);
                QTest::keyClick(box, Qt::Key_Escape);
            }
        });
        QVERIFY(!window.close());
        QVERIFY(asked);
        QVERIFY(builder->isVisible() && parser->isVisible() && master->isVisible());
        QCOMPARE(draft->text(), QString("draft"));
        QVERIFY(!settings.value("modbus_master").toString().contains("draft"));
        QVERIFY(window.saveProject());
        QVERIFY(window.close());
        QVERIFY(!builder->isVisible() && !parser->isVisible() && !master->isVisible());
        QSettings restored(settings.fileName(), QSettings::IniFormat);
        QVERIFY(restored.value("frame_rules").toString().contains("cancel:u16"));
    }

    /**
     * recentAliases() - 旧版路径分隔符、失效记录和同名异目录工程的持久化
     */
    void recentAliases()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QCoreApplication::processEvents();
        const auto path = dir.filePath("R&D.ctproj");
        QVERIFY(window.saveProject(true, path));
        QVERIFY(QDir(dir.path()).mkdir("other"));
        const auto other = dir.filePath("other/R&D.ctproj");
        QVERIFY(QFile::copy(path, other));
        QStringList paths{dir.filePath("gone.ctproj"), QDir::toNativeSeparators(path), other, path};
#ifdef Q_OS_WIN
        paths << path.toUpper();
#endif
        settings.setValue("recent_projects", QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(paths)).toJson()));
        QCOMPARE(window.refreshQuickRecent(), path);
        QCOMPARE(window.recentProjects(), QStringList({path, other}));
        settings.sync();
        QSettings readback(settings.fileName(), QSettings::IniFormat);
        QCOMPARE(QJsonDocument::fromJson(readback.value("recent_projects").toByteArray()).array(),
                 QJsonArray::fromStringList({path, other}));
        QObject callbacks;
        bool chosen = false;
        QTimer::singleShot(10, &callbacks, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            menu->close();
            for (auto *item : menu->actions()) {
                if (item->text() != trKey("project_recent"))
                    continue;
                auto actions = item->menu()->actions();
                QCOMPARE(actions.size(), 4);
                QCOMPARE(actions[0]->text(), QString("R&&D.ctproj"));
                QCOMPARE(actions[1]->toolTip(), other);
                actions[1]->trigger();
                chosen = true;
            }
        });
        window.project_->click();
        QVERIFY(chosen);
        QCOMPARE(window.projectPath_, other);
        QCOMPARE(window.quickRecent_->toolTip(), other);
    }

    /**
     * registerMenu() - 验证设备多选、空白回退、替换取消和异常地址整组拒绝
     */
    void registerMenu()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        const QString records = R"([{"name":"A"},{"name":"B","address":1},{"name":"C","address":2}])";
        settings.setValue("device_registers", records);
        settings.setValue("device_plot_tags", R"(["A"])");
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        window.openTool("device_title");
        QCoreApplication::processEvents();
        auto *table = window.devices_->findChild<QTableWidget *>("DeviceRegisterTable");
        QVERIFY(table && table->rowCount() == 3);
        auto invoke = [&](int row, int index, const QString &label, QMessageBox::StandardButton answer,
                          const QString &warning = {}) {
            QObject callbacks;
            bool opened = false;
            QString text;
            QStringList questions;
            QTimer watcher;
            connect(&watcher, &QTimer::timeout, &callbacks, [&] {
                if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                    questions << box->text();
                    auto *button = box->button(box->icon() == QMessageBox::Warning ? QMessageBox::Ok : answer);
                    if (button)
                        button->click();
                    else
                        box->reject();
                }
            });
            watcher.start(10);
            QTimer::singleShot(10, &callbacks, [&] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu)
                    return;
                opened = true;
                if (index < 0 || menu->actions().size() <= index) {
                    QTest::keyClick(menu, Qt::Key_Escape);
                    return;
                }
                auto *item = menu->actions().at(index);
                text = item->text();
                menu->setActiveAction(item);
                QTest::keyClick(menu, Qt::Key_Return);
            });
            const QPoint point = row < 0 ? QPoint(5, table->viewport()->height() - 2)
                                        : table->visualItemRect(table->item(row, 1)).center();
            table->customContextMenuRequested(point);
            QVERIFY(opened);
            QCOMPARE(text, label);
            if (!warning.isEmpty())
                QCOMPARE(questions.value(questions.size() - 1), warning);
            else
                QCOMPARE(questions.size(), index == 3 ? 1 : 0);
        };
        const auto master = trKey("mbm_open") + "…";
        table->setCurrentCell(0, 1);
        table->clearSelection();
        invoke(-1, -1, {}, QMessageBox::No);
        QCOMPARE(settings.value("device_registers").toString(), records);
        invoke(-1, 1, trKey("device_link_dash_add").replace("{n}", "1"), QMessageBox::No);
        QVERIFY(settings.value("device_dash_tags").toString().contains("A"));
        table->setRangeSelected(QTableWidgetSelectionRange(0, 0, 1, 1), true);
        invoke(1, 0, trKey("device_link_plot_add").replace("{n}", "1"), QMessageBox::No);
        invoke(0, 0, trKey("device_link_plot_remove").replace("{n}", "2"), QMessageBox::No);
        QCOMPARE(settings.value("device_plot_tags").toString(), QString("[]"));
        invoke(2, 1, trKey("device_link_dash_add").replace("{n}", "1"), QMessageBox::No);
        QVERIFY(!settings.value("device_dash_tags").toString().contains("B"));
        QVERIFY(settings.value("device_dash_tags").toString().contains("C"));
        const auto old = settings.value("modbus_master");
        const auto before = settings.value("device_registers");
        auto *addr = table->item(2, 4);
        qobject_cast<QComboBox *>(table->cellWidget(2, 5))->setCurrentText("f64");
        qobject_cast<QComboBox *>(table->cellWidget(2, 11))->setCurrentText("1");
        table->setRangeSelected(QTableWidgetSelectionRange(1, 0, 2, 1), true);
        for (const auto *bad : {"", "0", "0x10000", "65534", "2147483648", "3.5", "-1"}) {
            addr->setText(bad);
            invoke(2, 3, master, QMessageBox::No, trKey("mbm_st_badparam"));
        }
        addr->setText("0xfffd");
        table->item(2, 2)->setText("256");
        invoke(2, 3, master, QMessageBox::No, trKey("mbm_st_badparam"));
        table->item(2, 2)->setText("0x01");
        invoke(2, 3, master, QMessageBox::No);
        QCOMPARE(settings.value("modbus_master"), old);
        QCOMPARE(settings.value("device_registers"), before);
        invoke(2, 3, master, QMessageBox::Yes);
        const auto saved = settings.value("modbus_master");
        const auto rules = QJsonDocument::fromJson(saved.toByteArray()).array();
        QCOMPARE(rules.size(), 2);
        QCOMPARE(rules[1].toObject()["addr"].toInt(), 65532);
        QCOMPARE(rules[1].toObject()["qty"].toInt(), 4);
        auto *draft = window.findChild<QLineEdit *>("mbm_name");
        QVERIFY(draft);
        draft->setText("pending");
        addr->setText("42");
        invoke(2, 3, master, QMessageBox::Yes, trKey("mbm_apply_first"));
        QCOMPARE(settings.value("modbus_master"), saved);
        QCOMPARE(draft->text(), QString("pending"));
        QCOMPARE(window.sessions_.current().txPackets, quint64(0));
    }

    /**
     * editorRestart() - 右键联动、编辑后立即保存并重建窗口检查工程和配置恢复
     */
    void editorRestart()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto ini = dir.filePath("settings.ini");
        const auto project = dir.filePath("restart.ctproj");
        {
            QSettings settings(ini, QSettings::IniFormat);
            settings.setValue("connection_presets", "[{\"id\":\"s\",\"name\":\"old\",\"net_proto\":\"Serial\",\"ser_port\":\"loop://\"}]");
            MainWindow window(settings);
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.show();
            QCoreApplication::processEvents();
            window.openTool("device_title");
            auto *devices = window.devices_;
            auto *table = devices->findChild<QTableWidget *>("DeviceRegisterTable");
            QVERIFY(table);
            for (auto *b : devices->findChildren<QPushButton *>())
                if (b->property("ui_key") == "device_add")
                    QTest::mouseClick(b, Qt::LeftButton);
            QCOMPARE(table->rowCount(), 1);
            table->item(0, 1)->setText("Valve");
            table->selectRow(0);
            auto toggle = [&](int index, const QString &key) {
                QObject callbacks;
                bool triggered = false;
                QTimer::singleShot(0, &callbacks, [&] {
                    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                    if (!menu)
                        return;
                    menu->close();
                    QVERIFY(menu->actions().size() > index);
                    auto *action = menu->actions().at(index);
                    QCOMPARE(action->text(), trKey(key).replace("{n}", "1"));
                    action->trigger();
                    triggered = true;
                });
                table->customContextMenuRequested(table->visualItemRect(table->item(0, 1)).center());
                QVERIFY(triggered);
            };
            QSignalSpy notices(devices, &DeviceCenter::linksChanged);
            toggle(0, "device_link_plot_add");
            toggle(1, "device_link_dash_add");
            toggle(1, "device_link_dash_remove");
            QCOMPARE(notices.size(), 3);
            QCOMPARE(window.statusBar()->currentMessage(), notices.last().first().toString());
            QVERIFY(!window.statusBar()->currentMessage().contains('{'));
            QVERIFY(!settings.value("device_dash_tags").toString().contains("Valve"));
            window.projectName_ = "Audit";
            window.baseline_ = window.snapshot();
            window.projectLabel();
            QVERIFY(!window.project_->text().endsWith('*'));
            table->item(0, 1)->setText("ValveEsc");
            QTest::keyClick(devices, Qt::Key_Escape);
            QVERIFY(!devices->isVisible());
            QVERIFY(settings.value("device_registers").toString().contains("ValveEsc"));
            QVERIFY(window.project_->text().endsWith('*'));
            window.projectName_.clear();
            window.projectLabel();
            window.openTool("device_title");
            table->item(0, 1)->setText("ValveFinal");
            window.openTool("frame_open");
            auto *rule = window.findChild<QLineEdit *>("RuleFields");
            QVERIFY(rule);
            rule->setText("level:u16");
            auto *manager = window.side_->findChild<ConnectionPresets *>();
            QVERIFY(manager);
            manager->setAttribute(Qt::WA_DontShowOnScreen);
            manager->openManager();
            auto *name = manager->findChild<QLineEdit *>("SnipName");
            QVERIFY(name && name->isEnabled());
            name->selectAll();
            QTest::keyClicks(name, "simulated");
            QVERIFY(window.saveProject(false, project));
            QFile file(project);
            QVERIFY(file.open(QIODevice::ReadOnly));
            const auto bytes = file.readAll();
            QVERIFY(bytes.contains("ValveFinal"));
            QVERIFY(bytes.contains("level:u16"));
            QVERIFY(settings.value("connection_presets").toString().contains("simulated"));
            QVERIFY(settings.value("device_plot_tags").toString().contains("ValveFinal"));
            window.save();
        }
        for (bool restore : {true, false}) {
            QSettings settings(ini, QSettings::IniFormat);
            QCOMPARE(settings.value("restore_last_project", true).toBool(), restore);
            MainWindow window(settings);
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.show();
            QCoreApplication::processEvents();
            QCOMPARE(window.projectPath_, restore ? project : QString());
            window.openTool("device_title");
            auto *table = window.devices_->findChild<QTableWidget *>("DeviceRegisterTable");
            QVERIFY(table);
            QCOMPARE(table->rowCount(), 1);
            QCOMPARE(table->item(0, 1)->text(), QString("ValveFinal"));
            QVERIFY(settings.value("device_plot_tags").toString().contains("ValveFinal"));
            QVERIFY(settings.value("connection_presets").toString().contains("simulated"));
            window.openTool("frame_open");
            auto *rule = window.findChild<QLineEdit *>("RuleFields");
            QVERIFY(rule);
            QCOMPARE(rule->text(), QString("level:u16"));
            QObject callbacks;
            bool toggled = false;
            QTimer::singleShot(0, &callbacks, [&] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu)
                    return;
                auto *toggle = menu->findChild<QAbstractButton *>("ProjectRestoreSwitch");
                if (toggle && toggle->isVisible() && toggle->isChecked() == restore) {
                    QTest::mouseClick(toggle, Qt::LeftButton);
                    toggled = toggle->isChecked() != restore;
                }
                menu->close();
            });
            window.project_->click();
            QVERIFY(toggled);
            QCOMPARE(settings.value("restore_last_project").toBool(), !restore);
        }
    }

    /**
     * keywordSnapshot() - 验证规则编辑后立即保存工程能取到尚未定时写入的修改
     */
    void keywordSnapshot()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QPushButton *button = nullptr;
        for (auto *item : window.findChildren<QPushButton *>()) {
            if (item->property("ui_key").toString() == "kw_highlight"
                    || item->property("tr_text").toString() == "kw_highlight") {
                button = item;
                break;
            }
        }
        QVERIFY(button && button->isVisible() && button->isEnabled());
        for (int attempt = 0; attempt < 2; ++attempt) {
            QTest::mouseClick(button, Qt::LeftButton);
            QFrame *row = nullptr;
            for (auto *item : window.findChildren<QFrame *>("MsRow")) {
                if (item->isVisible() && item->window()->windowTitle() == trKey("kw_title")) {
                    row = item;
                    break;
                }
            }
            QVERIFY(row);
            auto *pattern = row->findChild<QLineEdit *>();
            QVERIFY(pattern);
            if (!attempt) {
                pattern->setText("keyword-before-save");
                const auto path = dir.filePath("keyword.json");
                QVERIFY(window.saveProject(false, path));
                QFile saved(path);
                QVERIFY(saved.open(QIODevice::ReadOnly));
                QVERIFY(saved.readAll().contains("keyword-before-save"));
            } else {
                QCOMPARE(pattern->text(), QString("keyword-before-save"));
            }
            QVERIFY(row->window()->close());
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
    }

    /**
     * editorEntries() - 检查二级窗口复用、查找栏和工程向导
     */
    void editorEntries()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.resize(1320, 940);
        window.show();
        QTest::qWait(150);
        const auto folder = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        auto save = [&](QWidget *widget, const QString &key) {
            if (folder.isEmpty())
                return;
            QTest::qWait(120);
            QVERIFY(QDir().mkpath(folder));
            QVERIFY(captureUiState(widget, folder + "/" + key + ".png"));
        };
        for (const QString key : {"cpreset_manage_btn", "kw_highlight", "multi_send", "snip_title", "send_hist_btn"}) {
            QPushButton *button = nullptr;
            for (auto *item : window.findChildren<QPushButton *>()) {
                if (item->property("ui_key").toString() == key || item->property("tr_text").toString() == key) {
                    button = item;
                    break;
                }
            }
            QVERIFY2(button && button->isVisible() && button->isEnabled(), qPrintable(key));
            for (int attempt = 0; attempt < 2; ++attempt) {
                QTest::mouseClick(button, Qt::LeftButton);
                QDialog *opened = nullptr;
                for (auto *item : QApplication::topLevelWidgets())
                    if (auto *dialog = qobject_cast<QDialog *>(item); dialog && dialog->isVisible())
                        opened = dialog;
                QVERIFY2(opened, qPrintable(key));
                if (!attempt)
                    save(opened, key);
                QVERIFY(opened->close());
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        }
        bool found = false;
        for (auto *key : window.findChildren<QShortcut *>()) {
            if (key->key() == QKeySequence(QKeySequence::Find)) {
                key->activated();
                found = true;
                break;
            }
        }
        QVERIFY(found);
        save(&window, "search");
        QStringList connections;
        auto *combo = window.side_->cb_proto;
        for (int i = 0; i < combo->count(); ++i)
            connections << combo->itemText(i);
        ProjectWizard wizard(connections, &window);
        wizard.setAttribute(Qt::WA_DontShowOnScreen);
        wizard.show();
        for (int step = 1; step <= 4; ++step) {
            QTest::mouseClick(wizard.button(QWizard::NextButton), Qt::LeftButton);
            QCOMPARE(wizard.currentId(), step);
            save(&wizard, QString("wizard-%1").arg(step));
        }
        wizard.reject();
    }

    /**
     * toolButtons() - 点击工作区卡片，确保每一个入口都显示工具窗口
     */
    void toolButtons()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("buttons.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QSet<QString> tools;
        for (auto *page : window.navigation_) {
            QTest::mouseClick(page, Qt::LeftButton);
            for (auto *button : window.findChildren<QPushButton *>("WorkspaceOpenBtn")) {
                const auto key = button->property("tool").toString();
                if (!button->isVisible() || key.isEmpty())
                    continue;
                QVERIFY2(button->isEnabled(), qPrintable(key));
                QTest::mouseClick(button, Qt::LeftButton);
                QDialog *opened = nullptr;
                for (auto *widget : QApplication::topLevelWidgets()) {
                    auto *dialog = qobject_cast<QDialog *>(widget);
                    if (dialog && dialog->isVisible()) {
                        opened = dialog;
                        break;
                    }
                }
                QVERIFY2(opened, qPrintable(key));
                qInfo() << "opened:" << key << opened->windowTitle();
                tools.insert(key);
                const auto title = opened->windowTitle();
                QVERIFY2(!title.isEmpty(), qPrintable(key));
                QVERIFY2(opened->close(), qPrintable(key));
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                QTest::mouseClick(button, Qt::LeftButton);
                QDialog *again = nullptr;
                for (auto *widget : QApplication::topLevelWidgets()) {
                    auto *dialog = qobject_cast<QDialog *>(widget);
                    if (dialog && dialog->isVisible() && dialog->windowTitle() == title) {
                        again = dialog;
                        break;
                    }
                }
                QVERIFY2(again, qPrintable(key));
                QVERIFY2(again->close(), qPrintable(key));
            }
        }
        class Observer : public QObject {
        public:
            /**
             * count() - 获取用于检查按钮信号连接数的成员函数指针
             *
             * Return: 可作用于被测按钮的 QObject 成员函数指针。
             */
            static auto count() { return &Observer::receivers; }
        };
        int buttons = 0;
        for (auto *b : window.findChildren<QPushButton *>()) {
            ++buttons;
            const auto count = Observer::count();
            if (!(b->*count)(SIGNAL(clicked(bool))) && !(b->*count)(SIGNAL(toggled(bool)))
                && !(b->*count)(SIGNAL(pressed())) && !(b->*count)(SIGNAL(released())) && !b->menu())
                QFAIL(qPrintable(b->window()->windowTitle() + " / " + b->objectName() + " / " + b->text()));
        }
        qInfo() << "tools:" << tools.size() << buttons;
        QCOMPARE(tools.size(), 16);
        QVERIFY(window.close());
    }

    /**
     * delayedSettings() - 在后台写入持锁时切换标签，检查是否等待磁盘
     *
     * Context: 仅在临时文件注册测试格式，写入超时后自动放行。
     */
    void delayedSettings()
    {
        static QSemaphore entered, release;
        static std::atomic_bool delay = false;
        static const auto format = QSettings::registerFormat("ctslow",
            [](QIODevice &, QSettings::SettingsMap &) { return true; },
            [](QIODevice &file, const QSettings::SettingsMap &) {
                if (delay.exchange(false)) {
                    entered.release();
                    release.tryAcquire(1, 900);
                }
                return file.write("ok") == 2;
            });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("slow.ctslow"), format);
        settings.setValue("max_lines", 1234);
        settings.setValue("serial_dtr", false);
        settings.setValue("serial_rts", true);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        window.sessions_.current().fields.remove("serial_dtr");
        window.sessions_.current().fields["serial_rts"] = false;
        QCOMPARE(window.sessions_.add(), 1);
        auto *tabs = window.findChild<QTabBar *>("SessionTabs");
        QVERIFY(tabs);
        settings.sync();
        window.input_->setPlainText("unsaved");
        delay = true;
        window.save(true);
        QVERIFY(entered.tryAcquire(1, 5000));
        QElapsedTimer elapsed;
        elapsed.start();
        tabs->setCurrentIndex(0);
        const auto ms = elapsed.elapsed();
        release.release();
        window.saving_.waitForFinished();
        qInfo() << "switch during slow save (ms)" << ms;
        QCOMPARE(window.sessions_.currentIndex(), 0);
        QCOMPARE(window.side_->ed_max_lines->text(), QString("1234"));
        const auto restored = window.side_->fields();
        QCOMPARE(restored.value("serial_dtr").toBool(), false);
        QCOMPARE(restored.value("serial_rts").toBool(), false);
        QCOMPARE(settings.value("serial_rts").toBool(), true);
        QVERIFY(ms < 500);
    }

    /**
     * combinedTraffic() - 在模拟串口和 Virtual 回环间切换，核对同时运行的数据工具和脚本
     *
     * Context: 使用临时配置和内存回环，长测次数由 COMMTOOL_COMBO_ROUNDS 指定。
     */
    void combinedTraffic()
    {
        const int rounds = qBound(1, qEnvironmentVariableIntValue("COMMTOOL_COMBO_ROUNDS"), 10000);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("combined.ini"), QSettings::IniFormat);
        settings.setValue("theme", "aurora");
        settings.setValue("frame_rules", "31 | sample=2:u8");
        settings.setValue("triggers", R"([{"pattern":"1,2","scope":"rx","mark":true,"beep":false,"notify":false}])");
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto *tabs = window.findChild<QTabBar *>("SessionTabs");
        QVERIFY(tabs);
        auto &store = window.sessions_;
        QSignalSpy errors(&store, &SessionStore::linkError);
        for (int i = 0; i < 2; ++i) {
            if (i)
                QCOMPARE(store.add(), i);
            auto &s = store.current();
            s.protocol = "Serial";
            s.fields = {{"net_proto","Serial"},{"ser_port","loop://"},{"ser_baud","115200"},
                        {"auto_reconnect",false}};
            store.openLink();
            if (i) {
                QTRY_COMPARE(errors.size(), 1);
                QCOMPARE(errors.takeFirst().at(1).toString(), QString("session_conflict"));
                window.side_->cb_proto->setCurrentText("Virtual");
                window.side_->sw_vconn_loop->setChecked(true);
                window.side_->btn_open->click();
            }
            QTRY_VERIFY_WITH_TIMEOUT(store.at(i).open, 6000);
        }
        tabs->setCurrentIndex(0);
        for (const QString key : {"rr_title","plot_open","dash_open","structured_title",
                                  "frame_open","trg_title","sc_title"})
            window.openTool(key);
        const auto button = [&](const QString &key) -> QPushButton * {
            for (auto *b : window.findChildren<QPushButton *>())
                if (b->property("ui_key") == key && b->isVisible())
                    return b;
            return nullptr;
        };
        auto *record = button("rr_rec");
        auto *capture = button("structured_start");
        auto *script = window.scripts_->findChild<QPlainTextEdit *>("ScCode");
        auto *run = button("sc_run");
        auto *table = window.structured_->findChild<QTableView *>("StructuredTable");
        QVERIFY(record && capture && script && run && table);
        QSignalSpy marks(window.triggers_, &TriggerTools::marker);
        record->click();
        capture->click();
        QVERIFY(window.records_->recording() && window.structured_->recording());
        quint64 rx[2] = {};
        for (int round = 0; round < rounds; ++round) {
            tabs->setCurrentIndex(0);
            QCOMPARE(store.currentIndex(), 0);
            QVERIFY(window.records_->recording());
            QVERIFY(window.structured_->recording());
            const auto block = QByteArray("1,2\n").repeated(64);
            QVERIFY(store.sendBytes(block).isEmpty());
            rx[0] += block.size();
            QTRY_COMPARE(store.at(0).rxBytes, rx[0]);
            if (!round) {
                QTRY_VERIFY(!marks.isEmpty());
                QTRY_VERIFY(window.dashboard_->findChild<QLabel *>("DashVal"));
                QTRY_VERIFY(table->model()->rowCount() > 0);
            }
            if (round % 10 == 0) {
                const auto path = dir.filePath("波形 data.csv");
                QVERIFY(window.plot_->exportCsv(path));
                QFile csv(path);
                QVERIFY(csv.open(QIODevice::ReadOnly));
                QVERIFY(csv.readAll().contains("CH1"));
                csv.close();
            }
            tabs->setCurrentIndex(1);
            QCOMPARE(store.currentIndex(), 1);
            QVERIFY(!window.records_->recording());
            if (round % 10 == 0) {
                script->setPlainText("sleep(60)\nsend('7,8\\n')");
                run->click();
                QVERIFY(window.scripts_->running());
            } else {
                QVERIFY(store.sendBytes("7,8\n").isEmpty());
            }
            rx[1] += 4;
            tabs->setCurrentIndex(0);
            QVERIFY(store.at(1).loopback);
            QTRY_COMPARE_WITH_TIMEOUT(store.at(1).txBytes, rx[1], 4000);
            QTRY_COMPARE_WITH_TIMEOUT(store.at(1).rxBytes, rx[1], 4000);
            QTRY_VERIFY(!window.scripts_->running(store.at(1).id));
            for (int i = 0; i < 2; ++i) {
                QVERIFY(store.at(i).open);
                QCOMPARE(store.at(i).txBytes, rx[i]);
                QCOMPARE(store.at(i).rxBytes, rx[i]);
            }
            if (round % 5 == 4) {
                window.plot_->close();
                window.dashboard_->close();
                window.openTool("plot_open");
                window.openTool("dash_open");
                QVERIFY(window.plot_->isVisible() && window.dashboard_->isVisible());
            }
        }
        QVERIFY(errors.isEmpty());
        record->click();
        QVERIFY(!window.records_->recording());
        auto *stop = button("structured_stop");
        QVERIFY(stop);
        stop->click();
        QVERIFY(!window.structured_->recording());
        qInfo() << "rounds" << rounds << "rows" << table->model()->rowCount()
                << "triggers" << marks.size() << "rx" << rx[0] << rx[1];
        store.closeLink();
        tabs->setCurrentIndex(1);
        store.closeLink();
    }

    /**
     * toolbarAndTray() - 核对终端按钮、标签命名和未发布到桌面的托盘菜单
     */
    void toolbarAndTray()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("toolbar.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto *pin = window.findChild<QPushButton *>("SidebarPinBtn");
        QVERIFY(pin && window.side_->isPinned());
        pin->click();
        QTRY_VERIFY(!window.side_->isPinned());
        auto *strip = window.findChild<QWidget *>("SidebarStrip");
        QVERIFY(strip && strip->isVisible());
        QTest::mouseClick(strip, Qt::LeftButton);
        QTRY_VERIFY(pin->isVisible());
        pin->click();
        QTRY_VERIFY(window.side_->isPinned());
        const int font = window.fontSize_;
        auto press = [&](const QString &key) {
            for (auto *b : window.findChildren<QPushButton *>())
                if (b->isVisible() && (b->property("ui_tip") == key
                    || (b->property("ui_key") == key && b->property("sendColumn").toBool()))) {
                    b->click();
                    return;
                }
            QFAIL(qPrintable(key));
        };
        press("font_inc");
        QCOMPARE(window.fontSize_, font + 1);
        press("font_dec");
        QCOMPARE(window.fontSize_, font);
        for (int limit : {7, 28}) {
            window.fontSize_ = limit;
            window.statusBar()->showMessage("unchanged");
            press(limit == 7 ? "font_dec" : "font_inc");
            QCOMPARE(window.statusBar()->currentMessage(), "unchanged");
        }
        window.fontSize_ = font;
        window.quickVirtual_->click();
        QVERIFY(window.sessions_.current().open);
        window.input_->setPlainText("toolbar");
        window.send_->click();
        QTRY_VERIFY(window.output_->toPlainText().contains("toolbar"));
        press("clear");
        QVERIFY(window.input_->toPlainText().isEmpty());
        window.add_->click();
        QCOMPARE(window.tabs_->count(), 2);
        QTimer::singleShot(10, &window, [] {
            if (auto *d = qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
                d->setTextValue("new name");
                d->accept();
            }
        });
        window.tabs_->tabBarDoubleClicked(1);
        QCOMPARE(window.tabs_->tabText(1), QString("new name"));
        window.tabs_->setCurrentIndex(0);
        QVERIFY(window.output_->toPlainText().contains("toolbar"));
        window.side_->btn_clear->click();
        QVERIFY(window.output_->toPlainText().isEmpty());
        window.configureTray();
        auto *tray = window.tray_;
        QVERIFY(tray && !tray->isVisible());
        tray->activated(QSystemTrayIcon::Trigger);
        QVERIFY(window.isHidden());
        tray->activated(QSystemTrayIcon::DoubleClick);
        QVERIFY(window.isVisible());
        window.hide();
        const auto actions = tray->contextMenu()->actions();
        QCOMPARE(actions.size(), 4);
        actions.first()->trigger();
        QVERIFY(window.isVisible());
        actions[1]->trigger();
        auto *about = window.findChild<QDialog *>("AboutDialog");
        QVERIFY(about && about->isVisible());
        about->reject();
        window.triggers_->notification("test");
        QCOMPARE(window.findChildren<QSystemTrayIcon *>().size(), 1);
        actions.last()->trigger();
        QVERIFY(window.isHidden());
    }

    /**
     * clipboardMenus() - 在隔离剪贴板核对接收区与帧表的右键操作
     *
     * Context: 限 offscreen 插件，防止覆盖桌面剪贴板。
     */
    void clipboardMenus()
    {
        if (QGuiApplication::platformName() != "offscreen")
            QSKIP("Run with QT_QPA_PLATFORM=offscreen");
        QTemporaryDir dir;
        QSettings settings(dir.filePath("clipboard.ini"), QSettings::IniFormat);
        settings.setValue("frame_rules", "01 | fc=1:u8");
        MainWindow window(settings);
        window.show();
        const auto pick = [&](QWidget *view, const QString &label) {
            bool fired = false;
            QObject receiver;
            QTimer::singleShot(20, &receiver, [&] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu)
                    return;
                for (auto *action : menu->actions()) {
                    if (action->text() == label && action->isEnabled()) {
                        menu->setActiveAction(action);
                        fired = true;
                        QTest::keyClick(menu, Qt::Key_Return);
                        return;
                    }
                }
                menu->close();
            });
            view->customContextMenuRequested(QPoint(8, 8));
            QVERIFY2(fired, qPrintable(label));
        };
        auto *clip = QApplication::clipboard();
        auto *view = window.output_;
        const auto cancelMenu = [&](bool content, bool selected) {
            QObject callbacks;
            QMap<QString, bool> state;
            const auto before = view->toPlainText();
            QTimer::singleShot(10, &callbacks, [&] {
                if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
                    for (auto *action : menu->actions())
                        if (!action->isSeparator())
                            state.insert(action->text(), action->isEnabled());
                    QTest::keyClick(menu, Qt::Key_Escape);
                }
            });
            view->customContextMenuRequested(QPoint(8, 8));
            QCOMPARE(state.size(), 9);
            for (const auto *key : {"ctx_copy", "ctx_to_text", "ctx_to_hex"})
                QCOMPARE(state.value(trKey(key)), selected);
            for (const auto *key : {"ctx_select_all", "save", "clear"})
                QCOMPARE(state.value(trKey(key)), content);
            for (const auto *key : {"search", "cfg_import", "cfg_export"})
                QVERIFY(state.value(trKey(key)));
            QCOMPARE(view->toPlainText(), before);
            QCOMPARE(view->textCursor().hasSelection(), selected);
        };
        view->clear();
        cancelMenu(false, false);
        view->setPlainText("AB");
        cancelMenu(true, false);
        pick(view, trKey("ctx_select_all"));
        cancelMenu(true, true);
        pick(view, trKey("ctx_copy"));
        QCOMPARE(clip->text(), QString("AB"));
        pick(view, trKey("ctx_to_hex"));
        QCOMPARE(clip->text(), QString("41 42"));
        QVERIFY(QApplication::activeModalWidget());
        QApplication::activeModalWidget()->close();
        view->setPlainText("41 42");
        view->selectAll();
        pick(view, trKey("ctx_to_text"));
        QCOMPARE(clip->text(), QString("AB"));
        QVERIFY(QApplication::activeModalWidget());
        QApplication::activeModalWidget()->close();
        pick(view, trKey("clear"));
        QVERIFY(view->toPlainText().isEmpty());
        window.openTool("frame_open");
        auto *table = window.findChild<QTableWidget *>("FrameTable");
        QVERIFY(table);
        for (const auto *sample : {"", "01 0", "zz 03", "no data"}) {
            clip->setText(sample);
            pick(table, "粘贴 HEX 样本");
            QCOMPARE(table->rowCount(), 0);
        }
        clip->setText("01 03 00 00");
        pick(table, "粘贴 HEX 样本");
        QCOMPARE(table->rowCount(), 1);
        pick(table, trKey("ctx_select_all"));
        pick(table, trKey("ctx_copy"));
        QVERIFY(clip->text().contains("01 03 00 00"));
        QVERIFY(clip->text().contains('\t'));
        QCOMPARE(window.sessions_.current().txBytes, 0u);
        QVERIFY(window.close());
    }

    /**
     * tabStats() - 验证模拟串口分组与协议帧计数、任务提示和清零
     */
    void tabStats()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("stats.ini"), QSettings::IniFormat);
        settings.setValue("stream_frame", R"({"on":true,"header":"AA","len_width":1,"len_off":1,"len_extra":2})");
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto &store = window.sessions_;
        auto &s = store.current();
        s.protocol = "Serial";
        s.fields = {{"net_proto","Serial"},{"ser_port","loop://"},{"ser_baud","115200"}};
        store.openLink();
        QTRY_VERIFY_WITH_TIMEOUT(s.open, 6000);
        s.display["packet_split"] = true;
        QVERIFY(store.sendBytes(QByteArray::fromHex("aa0101aa0102")).isEmpty());
        QTRY_COMPARE(s.protocolFrames, 2u);
        QTRY_VERIFY(s.gapGroups >= 1);
        window.updateStats();
        QVERIFY(window.rx_->text().contains("2 个协议帧"));
        QVERIFY(window.rx_->text().contains("个时间分包"));
        QVERIFY(store.claimTask(s.id, "script").isEmpty());
        QVERIFY(window.tabs_->tabToolTip(0).contains(trKey("session_tip_engine_busy")));
        store.releaseTask(s.id, "script");
        QVERIFY(!window.tabs_->tabToolTip(0).contains(trKey("session_tip_engine_busy")));
        store.resetCounters();
        QCOMPARE(s.protocolFrames, 0u);
        QCOMPARE(s.gapGroups, 0u);
        QVERIFY(window.close());
    }

    /**
     * actionParity() - 用与原版共用的操作清单逐个点击，记录可见状态与二级窗口
     *
     * Context: 限隔离测试环境。禁止打开外部连接，嵌套对话框统一取消。
     */
    void actionParity()
    {
        const auto path = qEnvironmentVariable("COMMTOOL_ACTION_LOG");
        if (path.isEmpty())
            QSKIP("Run separately with COMMTOOL_ACTION_LOG");
        QFile input(QFINDTESTDATA("action_cases.json"));
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto cases = QJsonDocument::fromJson(input.readAll()).object();
        QVERIFY(!cases.isEmpty());
        QFile out(path);
        QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const auto original = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        const auto restore = qScopeGuard([original] {
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, original);
        });
        for (auto it = cases.constBegin(); it != cases.constEnd(); ++it) {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            QSettings settings(dir.filePath("actions.ini"), QSettings::IniFormat);
            MainWindow window(settings);
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.show();
            const auto spec = it.value().toArray();
            const auto key = spec.first().toString();
            if (key == it.key()) {
                for (auto *b : window.findChildren<QPushButton *>())
                    if (b->isVisible() && (b->property("ui_key") == key || b->property("tr_text") == key)) {
                        b->click();
                        break;
                    }
            } else {
                window.openTool(key);
            }
            QTest::qWait(60);
            QPointer<QDialog> dialog;
            for (auto *w : QApplication::topLevelWidgets())
                if (w->isVisible() && qobject_cast<QDialog *>(w))
                    dialog = qobject_cast<QDialog *>(w);
            QVERIFY2(dialog, qPrintable(it.key()));
            auto buttons = [&] {
                QList<QAbstractButton *> list;
                if (dialog)
                    for (auto *b : dialog->findChildren<QAbstractButton *>())
                        if (b->isVisible() && b->window() == dialog)
                            list << b;
                return list;
            };
            for (const auto &entry : spec.last().toArray()) {
                QJsonArray row{it.key(), entry};
                const auto visible = buttons();
                QPointer<QAbstractButton> button;
                for (auto *b : visible)
                    if (b->text().trimmed() == entry.toString()) {
                        button = b;
                        break;
                    }
                if (!button || !button->isEnabled()) {
                    QVERIFY2(button && it.key() == "rec-diff",
                             qPrintable(it.key() + " / " + entry.toString()));
                    row.append("disabled");
                } else {
                    QJsonArray opened;
                    const auto dismiss = [&] {
                        for (auto *w : QApplication::topLevelWidgets()) {
                            if (w == dialog || !w->isVisible() || w == &window)
                                continue;
                            if (qobject_cast<QDialog *>(w) || qobject_cast<QMenu *>(w)) {
                                const auto kind = qobject_cast<QMenu *>(w) ? "menu" : "dialog";
                                opened.append(w->windowTitle().isEmpty() ? kind : w->windowTitle());
                                w->close();
                            }
                        }
                    };
                    QTimer timer;
                    connect(&timer, &QTimer::timeout, &window, dismiss);
                    timer.start(25);
                    qInfo() << it.key() << entry;
                    button->click();
                    QTest::qWait(55);
                    timer.stop();
                    dismiss();
                    if (entry.toString() == "?")
                        QVERIFY2(!opened.isEmpty(), qPrintable(it.key()));
                    row.append("click");
                    row.append(int(buttons().size() - visible.size()));
                    row.append(opened);
                }
                out.write("ACTION " + QJsonDocument(row).toJson(QJsonDocument::Compact) + '\n');
                QVERIFY(out.flush());
                QVERIFY(!window.sessions_.current().generation);
            }
            if (dialog)
                dialog->close();
            QVERIFY(window.close());
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
    }

    /**
     * reconnectAndCancel() - 核对前后台定时发送、关闭等待、断线取消和手动停止
     *
     * Context: 仅使用本机 TCP 服务端和模拟串口回环。
     */
    void reconnectAndCancel()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("schedule.ini"), QSettings::IniFormat);
        QTcpServer listener;
        QVERIFY(listener.listen(QHostAddress::LocalHost));
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto &store = window.sessions_;
        auto *side = window.side_;
        auto *tabs = window.findChild<QTabBar *>("SessionTabs");
        auto *period = side->findChild<QAbstractButton *>("sw_period");
        auto *ms = side->findChild<QLineEdit *>("ed_period_ms");
        QVERIFY(tabs && period && ms);
        side->setFields({{"net_proto","TCP Client"}, {"net_remote_ip","127.0.0.1"},
                         {"net_remote_port",QString::number(listener.serverPort())},
                         {"net_local_ip","127.0.0.1"}, {"auto_reconnect",true}});
        side->btn_open->click();
        QTRY_VERIFY(store.current().open && listener.hasPendingConnections());
        auto *peer = listener.nextPendingConnection();
        const auto id = store.current().id;
        window.input_->setPlainText("PING");
        ms->setText("60");
        period->click();
        QTRY_VERIFY(peer->bytesAvailable() >= 4);
        QVERIFY(peer->readAll().contains("PING"));
        QVERIFY(tabs->tabToolTip(0).contains(trKey("session_tip_period_on")));
        window.storeTab();
        QCOMPARE(store.add(), 1);
        auto &s = store.current();
        s.protocol = "Serial";
        s.fields = {{"net_proto","Serial"},{"ser_port","loop://"},{"ser_baud","115200"}};
        store.openLink();
        QTRY_VERIFY_WITH_TIMEOUT(store.current().open, 6000);
        window.input_->setPlainText("LOCAL");
        ms->setText("50");
        period->click();
        QTRY_VERIFY(store.at(1).rxPackets > 1);
        const auto log = dir.filePath("reconnect.log");
        QVERIFY(window.logs_.start(id, log, "TCP", 0).isEmpty());
        window.refreshTabs();
        QVERIFY(tabs->tabToolTip(0).contains(trKey("session_tip_log_on")));
        auto *closeButton = qobject_cast<QPushButton *>(tabs->tabButton(0, QTabBar::RightSide));
        QVERIFY(closeButton);
        bool paused = false, otherActive = false;
        const auto before = store.at(0).txPackets;
        const auto other = store.at(1).txPackets;
        QTimer::singleShot(400, &window, [&] {
            paused = before == store.at(0).txPackets;
            otherActive = store.at(1).txPackets > other;
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                box->reject();
        });
        closeButton->click();
        QVERIFY(paused && otherActive);
        QTRY_VERIFY(store.at(0).txPackets > before);
        peer->abort();
        QTRY_VERIFY(store.at(0).retryMs > 0);
        QVERIFY(tabs->tabToolTip(0).contains(trKey("session_tip_log_wanted")));
        QVERIFY(window.logs_.current(id).isEmpty());
        bool deferred = false;
        QTimer::singleShot(1400, &window, [&] {
            deferred = !listener.hasPendingConnections() && store.at(0).retryDeferred;
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                box->reject();
        });
        closeButton->click();
        QVERIFY(deferred);
        QTRY_VERIFY(listener.hasPendingConnections() && store.at(0).open);
        peer = listener.nextPendingConnection();
        QTRY_VERIFY(peer->bytesAvailable() >= 4);
        const auto received = peer->readAll();
        QCOMPARE(window.logs_.current(id), log);
        peer->write("AFTER-RETRY");
        QTRY_VERIFY(store.at(0).rxBytes >= 11);
        window.flushFrames();
        QFile restoredLog(log);
        QVERIFY(restoredLog.open(QIODevice::ReadOnly));
        QVERIFY(restoredLog.readAll().contains("AFTER-RETRY"));
        restoredLog.close();
        QVERIFY(received.contains("PING") && !received.contains("LOCAL"));
        QCOMPARE(store.currentIndex(), 1);
        tabs->setCurrentIndex(0);
        QVERIFY(period->isChecked());
        QCOMPARE(window.input_->toPlainText(), QString("PING"));
        QVERIFY(store.current().rxErrors >= 1);
        window.toggleLog(false);
        side->btn_open->click();
        QVERIFY(!window.sendTools_->scheduled(id));
        side->btn_open->click();
        QTRY_VERIFY(listener.hasPendingConnections() && store.at(0).open);
        peer = listener.nextPendingConnection();
        QTest::qWait(250);
        QCOMPARE(peer->bytesAvailable(), 0);
        QTimer::singleShot(0, &window, [] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                for (auto *button : box->buttons())
                    if (box->buttonRole(button) == QMessageBox::AcceptRole) {
                        button->click();
                        return;
                    }
        });
        closeButton->click();
        QCOMPARE(store.count(), 1);
        QCOMPARE(store.current().protocol, QString("Serial"));
        const auto last = store.current().rxPackets;
        QTRY_VERIFY(store.current().rxPackets > last);
        QVERIFY(window.close());
    }

    /**
     * restartIntent() - 跨进程以同一临时配置重建窗口，未确认时禁止自动写入
     */
    void restartIntent()
    {
        QTemporaryDir dir;
        const auto previous = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        const auto resetDialogs = qScopeGuard([previous] {
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, previous);
        });
        QVERIFY(dir.isValid());
        const auto child = qEnvironmentVariable("COMMTOOL_RESTART_FIXTURE");
        const QDir root(child.isEmpty() ? dir.path() : child);
        const auto path = root.filePath("restore.ini");
        const auto log = root.filePath("capture.log");
        if (!child.isEmpty()) {
            QVERIFY(!QFileInfo::exists(path) && !QFileInfo::exists(root.filePath("capture_003.log")));
            QSettings settings(path, QSettings::IniFormat);
            MainWindow window(settings);
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.show();
            auto &store = window.sessions_;
            window.side_->cb_proto->setCurrentText("Virtual");
            window.side_->sw_vconn_loop->setChecked(true);
            window.side_->btn_open->click();
            QVERIFY(store.current().open);
            window.input_->setPlainText("RESTORE");
            window.findChild<QLineEdit *>("ed_period_ms")->setText("40");
            window.findChild<QAbstractButton *>("sw_period")->click();
            QTRY_VERIFY(store.current().rxPackets > 1);
            QVERIFY(window.logs_.start(store.current().id, log, "Virtual", 0,
                                      QDateTime::currentDateTime(), 3).isEmpty());
            QVERIFY(window.close());
        }
        if (!child.isEmpty())
            return;
        QProcess writer;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("COMMTOOL_RESTART_FIXTURE", dir.path());
        writer.setProcessEnvironment(env);
        writer.start(QCoreApplication::applicationFilePath(), {"restartIntent"});
        QVERIFY(writer.waitForFinished(20000));
        QCOMPARE(writer.exitStatus(), QProcess::NormalExit);
        QVERIFY2(writer.exitCode() == 0, writer.readAllStandardOutput().constData());
        QSettings settings(path, QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto &s = window.sessions_.current();
        QVERIFY(!s.open && !s.generation && !s.txPackets);
        QVERIFY(window.pendingPeriods_.contains(s.id));
        QVERIFY(window.reprompt_.contains(s.id));
        QCOMPARE(s.otherPreferences.value("log_seg").toInt(), 3);
        QCOMPARE(s.otherPreferences.value("log_base_path").toString(), log);
        QCOMPARE(s.draft, QString("RESTORE"));
        QTimer poll;
        bool refused = false, confirmed = false;
        connect(&poll, &QTimer::timeout, &window, [&] {
            auto *modal = QApplication::activeModalWidget();
            if (auto *file = qobject_cast<QFileDialog *>(modal)) {
                refused = file->selectedFiles().value(0) == log;
                file->reject();
            } else if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                confirmed = !s.txPackets && box->button(QMessageBox::Yes);
                if (confirmed)
                    box->button(QMessageBox::Yes)->click();
                else
                    box->reject();
            }
        });
        poll.start(20);
        window.side_->btn_open->click();
        QTRY_VERIFY(confirmed && refused);
        poll.stop();
        QTRY_VERIFY(s.rxPackets > 1);
        QVERIFY(!window.logs_.requested(s.id));
        window.findChild<QAbstractButton *>("sw_period")->click();
        QVERIFY(window.close());
        const auto saved = QJsonDocument::fromJson(settings.value("sessions_v1").toByteArray()).array().first().toObject();
        QVERIFY(!saved.value("period_on").toBool() && !saved.value("log_wanted").toBool());
    }

    /**
     * workspace() - 验证状态栏、模拟硬件表单、三语、回放和切换任务冲突
     */
    void workspace()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("isolated.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto &sessions = window.sessions_;
        auto *side = window.side_;
        QTest::mouseClick(window.rx_, Qt::LeftButton);
        QVERIFY(!window.structured_->isVisible());
        QCOMPARE(window.statusBar()->currentMessage(), trKey("stat_jump_empty"));
        window.openTool("structured_title");
        QVERIFY(window.structured_->isVisible());
        window.structured_->hide();
        for (const QString key : {"plot_open", "dash_open", "structured_title", "bg_title", "xfer_title",
                                  "rr_title", "rd_title", "about"})
            window.openTool(key);
        QVERIFY(window.dashboard_->isVisible());
        QVERIFY(window.structured_->isVisible());
        QVERIFY(window.bridge_->isVisible());
        for (const QString lang : {"en", "zh_tw", "zh"}) {
            window.language_->setCurrentIndex(window.language_->findData(lang));
            QCOMPARE(uiLanguage(), lang);
            QCOMPARE(window.windowTitle(), trKey("app_title"));
        }
        side->setFields({{"net_proto", "RTT"}, {"rtt_speed","1200"}, {"rtt_probe","920000001"},
                         {"rtt_device","Cortex-M4"}, {"rtt_reset",true}});
        const auto fields = side->fields();
        QCOMPARE(fields.value("rtt_speed").toString(), QString("1200"));
        QCOMPARE(fields.value("rtt_probe").toString(), QString("920000001"));
        QVERIFY(fields.value("rtt_reset").toBool());
        side->btn_open->click();
        QTRY_VERIFY_WITH_TIMEOUT(sessions.current().open, 5000);
        const auto id = sessions.current().id;
        QVERIFY(sessions.claimTask(id, "transfer").isEmpty());
        QVERIFY(!window.openProject(":/fixed_header_demo.ctproj"));
        QCOMPARE(sessions.current().id, id);
        QVERIFY(sessions.current().open);
        sessions.releaseTask(id, "transfer");
        sessions.closeLink();
        QVERIFY(sessions.openVirtual(false));
        QVERIFY(sessions.claimTask(id, "replay").isEmpty());
        QVERIFY(!sessions.isDriving(id));
        sessions.setReplayDrive(id, true);
        QVERIFY(sessions.isDriving(id));
        sessions.releaseTask(id, "replay");
        QVERIFY(!sessions.isDriving(id));
        QVERIFY(window.close());
    }
};
QTEST_MAIN(DesktopTest)
#include "desktop_test.moc"
