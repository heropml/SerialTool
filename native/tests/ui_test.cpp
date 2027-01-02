/*
 * ui_test.cpp - 在真实主窗口上回归 M2 会话、外观和配置隔离。
 *
 * 使用临时目录与虚拟连接。设置 COMMTOOL_CAPTURE_DIR 时额外输出原始截图。
 */
#include "ui_state.h"
#include "app/profile.h"
#include "ui/main_window.h"
#include "ui/resources.h"
#include "ui/card_shadow.h"
#include "ui/sidebar.h"
#include <QGraphicsEffect>
#include <QInputDialog>
#include <QInputMethodEvent>
#include <QMessageBox>
#include <QScrollBar>
#include <QSplitter>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QtTest>
#include <utility>
#include <vector>

namespace {
/**
 * button() - 按原版语言键查找实际按钮
 * @win: 测试窗口
 * @key: 文案的稳定键
 *
 * Return: 窗口持有的按钮，缺失时终止当前测试。
 */
QPushButton *button(MainWindow &win, const QString &key)
{
    for (auto *b : win.findChildren<QPushButton *>())
        if (b->property("ui_key") == key)
            return b;
    qFatal("Missing control %s", qPrintable(key));
    return nullptr;
}

/**
 * choose() - 按稳定 ID 在原生界面中选择选项
 * @win: 测试窗口
 * @name: 选择框名称
 * @value: 用户数据
 */
void choose(MainWindow &win, const QString &name, const QString &value)
{
    auto *combo = win.findChild<QComboBox *>(name);
    QVERIFY(combo);
    const auto pos = combo->findData(value);
    QVERIFY2(pos >= 0, qPrintable(name + "/" + value));
    combo->setCurrentIndex(pos);
    QCoreApplication::processEvents();
}

/**
 * capture() - 在动画结束后按原版基准名称导出窗口
 * @win: 测试窗口
 * @name: 截图文件名，不含扩展名
 */
void capture(MainWindow &win, const QString &name)
{
    const auto root = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
    QTest::qWait(root.isEmpty() ? 5 : 230);
    if (root.isEmpty())
        return;
    QVERIFY(QDir().mkpath(root));
    qInfo() << name << win.size() << win.findChild<QSplitter *>()->sizes()
            << win.centralWidget()->height() << win.findChild<QTextEdit *>("RecvBox")->geometry();
    const auto file = QDir(root).filePath(name + ".png");
    QVERIFY(captureUiState(&win, file));
}
}

class UiTest final : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 应用主程序样式并核对三种语言的资源键和提示
     */
    void initTestCase()
    {
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        qApp->setWindowIcon(QIcon(":/icon.ico"));
        const auto keys = catalog()["tr"]["zh"].toObject().keys();
        QCOMPARE(keys.size(), 1596);
        for (const auto *lang : {"zh", "zh_tw", "en"}) {
            QCOMPARE(catalog()["tr"][lang].toObject().keys(), keys);
            for (const auto *key : {"max_windows", "startup_config_unavailable", "startup_copy_failed", "startup_migration_failed",
                                    "rtt_err_attach_only", "seq_st_rx_overflow"})
                QVERIFY(!catalog()["tr"][lang][key].toString().isEmpty());
        }
#ifndef Q_OS_WIN
        QVERIFY(QFont::substitutes("Segoe UI").contains(uiFont(10).family(), Qt::CaseInsensitive));
        QVERIFY(QFont::substitutes("Consolas").contains(monoFont(10).family(), Qt::CaseInsensitive));
        QVERIFY(!uiColor("dialog_style").contains("'Segoe UI'"));
#endif
    }

    void toolFonts()
    {
        const QString style = "QLabel{font:12px 'Segoe UI'} QLineEdit{font-family:'Consolas'}";
#ifdef Q_OS_MACOS
        QCOMPARE(toolStyle(style), QString("QLabel{font:12px '%1'} QLineEdit{font-family:'%2'}")
                                       .arg(uiFont(10).family(), monoFont(10).family()));
#else
        QCOMPARE(toolStyle(style), style);
#endif
    }

    /**
     * cardShadows() - 验证经典与玻璃背景在不同缩放下均生成可用的投影
     */
    void cardShadows()
    {
        QTemporaryDir root;
        QSettings settings(root.filePath("style.ini"), QSettings::IniFormat);
        MainWindow win(settings);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.resize(1140, 740);
        win.show();
        for (const auto *skin : {"classic", "aurora"}) {
            choose(win, "Skin", skin);
            const auto image = win.grab();
            QVERIFY(!image.isNull());
            int active = 0;
            for (auto *card : win.findChildren<QFrame *>("Card")) {
                auto *effect = dynamic_cast<CardShadow *>(card->graphicsEffect());
                if (!effect || !effect->isEnabled() || !card->isVisible())
                    continue;
                ++active;
                QVERIFY(!effect->shadows_.isEmpty());
                for (qreal scale : {1., 1.25, 1.5, 1.75, 2.}) {
                    const auto shadow = effect->makeShadow(160, scale).toImage();
                    QVERIFY(!shadow.isNull());
                    const int x = shadow.width() / 2;
                    QVERIFY(qAlpha(shadow.pixel(x, qRound(180 * scale))) > 0);
                    QCOMPARE(qAlpha(shadow.pixel(x, 0)), 0);
                    const int center = qAlpha(shadow.pixel(x, shadow.height() / 2));
                    if (isGlass())
                        QVERIFY(center > 0 && center < 20);
                    else
                        QCOMPARE(center, 0);
                }
                break;
            }
            QVERIFY(active);
        }
        /* 外观资源在进程内共享，恢复后续窗口首次布局用的经典样式。 */
        choose(win, "Skin", "classic");
    }

    /**
     * migrateLegacy() - 旧配置优先级、八槽原子迁移、授权取消与删除后不复活
     */
    void migrateLegacy()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto portable = dir.filePath("绿色/config");
        const auto roaming = dir.filePath("roaming/config");
        const auto dest = dir.filePath("新版/config-v3");
        QVERIFY(QDir().mkpath(portable));
        QVERIFY(QDir().mkpath(roaming));
        for (int i = 1; i <= 8; ++i) {
            QSettings settings(profilePath(roaming, i), QSettings::IniFormat);
            settings.setValue("slot", i);
            settings.setValue("text", "仪表 温度");
            settings.setValue("geometry", QByteArray::fromHex("00ff0001"));
        }
        QSettings first(profilePath(portable, 1), QSettings::IniFormat);
        first.setValue("slot", 99);
        first.sync();
        int asked = 0;
        const QStringList roots{portable, roaming};
        QCOMPARE(migrateProfiles(dest, roots, [&](QVariantMap &) { return ++asked != 8; }), "cancel");
        QVERIFY(!QFileInfo::exists(dest));
        const auto accept = [](QVariantMap &values) { values.remove("unsafe"); return true; };
        QVERIFY(migrateProfiles(dest, roots, accept).isEmpty());
        for (int i = 1; i <= 8; ++i) {
            QSettings settings(profilePath(dest, i), QSettings::IniFormat);
            QCOMPARE(settings.value("slot").toInt(), i == 1 ? 99 : i);
            if (i > 1) {
                QCOMPARE(settings.value("text").toString(), "仪表 温度");
                QCOMPARE(settings.value("geometry").toByteArray().toHex(), "00ff0001");
            }
        }
        QVERIFY(QFile::remove(profilePath(dest, 7)));
        QSettings(profilePath(dest, 1), QSettings::IniFormat).setValue("slot", 10);
        QVERIFY(migrateProfiles(dest, roots, {}).isEmpty());
        QVERIFY(!QFileInfo::exists(profilePath(dest, 7)));
        QCOMPARE(first.value("slot").toInt(), 99);
        QCOMPARE(QSettings(profilePath(dest, 1), QSettings::IniFormat).value("slot").toInt(), 10);
        const auto empty = dir.filePath("empty");
        const auto fallback = dir.filePath("single");
        QVERIFY(QDir().mkpath(empty));
        QFile comment(profilePath(empty, 2));
        QVERIFY(comment.open(QIODevice::WriteOnly));
        comment.write("; no saved options\n[General]\n");
        comment.close();
        QVERIFY(migrateProfiles(fallback, {empty}, accept, profilePath(portable, 1)).isEmpty());
        QCOMPARE(QSettings(profilePath(fallback, 1), QSettings::IniFormat).value("slot").toInt(), 99);
        QVERIFY(!QFileInfo::exists(profilePath(fallback, 2)));
        QFile broken(profilePath(portable, 2));
        QVERIFY(broken.open(QIODevice::WriteOnly));
        broken.write("[broken");
        broken.close();
        const auto other = dir.filePath("bad");
        QCOMPARE(migrateProfiles(other, roots, accept), "startup_migration_failed");
        QVERIFY(!QFileInfo::exists(other));
    }

    /**
     * profiles() - 验证首选槽位冲突、同时八个窗口、释放及复用
     */
    void profiles()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        std::vector<Profile> locks;
        for (int i = 1; i <= 8; ++i) {
            locks.push_back(acquireProfile(root.path(), 1));
            QCOMPARE(locks.back().slot, i);
            QSettings settings(locks.back().path, QSettings::IniFormat);
            settings.setValue("test", i);
            settings.sync();
            QCOMPARE(settings.status(), QSettings::NoError);
        }
        QCOMPARE(acquireProfile(root.path(), 0).slot, 0);
        locks[2].lock.reset();
        QCOMPARE(acquireProfile(root.path(), 0).slot, 3);
    }

    /**
     * wrapSendActions() - 模拟较宽的系统字形，验证窄窗分行和再次放宽后复位
     */
    void wrapSendActions()
    {
        QTemporaryDir root;
        QSettings settings(root.filePath("settings.ini"), QSettings::IniFormat);
        MainWindow win(settings);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.resize(1440, 900);
        win.show();
        QTest::qWait(80);
        for (const auto *key : {"snip_title", "send_hist_btn", "xfer_title"})
            button(win, key)->setMinimumWidth(145);
        auto *first = button(win, "ar_open");
        auto *next = button(win, "snip_title");
        for (int i = 0; i < 2; ++i) {
            win.resize(960, 600);
            QTRY_VERIFY(next->geometry().top() > first->geometry().bottom());
            win.resize(1440, 900);
            QTRY_VERIFY(next->geometry().left() > first->geometry().right()
                        && next->geometry().top() <= first->geometry().bottom());
        }
    }

    /**
     * workspaces() - 重放原版截图路径并校验导航、明暗切换与窄窗布局
     */
    void workspaces()
    {
        QTemporaryDir root;
        QSettings settings(root.filePath("settings.ini"), QSettings::IniFormat);
        MainWindow win(settings);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        QTest::qWait(80);
        QCOMPARE(win.minimumSize(), QSize(960, 600));
        QCOMPARE(win.findChildren<QFrame *>("WorkspaceToolCard").size(), 17);
        win.resize(1320, 940);
        for (const QString &key : {"terminal", "protocol", "simulation", "automation", "data", "bridge"}) {
            button(win, "wb_" + key)->click();
            capture(win, key);
            QCOMPARE(win.findChild<QTabBar *>()->isVisible(), key == "terminal");
        }
        button(win, "wb_terminal")->click();
        QCOMPARE(win.findChild<QComboBox *>("ClassicPalette")->count(), 10);
        for (const QString &key : {"moonlight", "aurora", "pine", "sunset"}) {
            choose(win, "Skin", key);
            for (const QString &mode : {"light", "dark"}) {
                choose(win, "GlassAppearance", mode);
                QCOMPARE(uiColor("mode"), mode);
                QVERIFY(isGlass());
                QVERIFY(!win.findChild<QComboBox *>("ClassicPalette")->isVisible());
                capture(win, key + "-" + mode);
            }
        }
        win.resize(960, 600);
        for (const QString &lang : {"zh", "en", "zh_tw"}) {
            choose(win, "Skin", lang == "zh" ? "pine" : lang == "en" ? "aurora" : "classic");
            choose(win, "Language", lang);
            if (lang == "en")
                choose(win, "GlassAppearance", "light");
            capture(win, "narrow-" + QString(lang).replace('_', '-'));
            QCOMPARE(uiLanguage(), lang);
            QCOMPARE(win.size(), QSize(960, 600));
            auto *send = button(win, "send_btn");
            QVERIFY(send->geometry().right() < send->parentWidget()->width());
            QList<QRect> occupied;
            for (const auto *id : {"read_file", "clear", "ar_open", "snip_title", "send_hist_btn", "xfer_title", "send_btn"}) {
                auto *action = button(win, id);
                QVERIFY2(action->isVisible(), id);
                const QRect bounds(action->mapTo(&win, QPoint()), action->size());
                QVERIFY2(win.rect().contains(bounds), id);
                for (const auto &previous : std::as_const(occupied))
                    QVERIFY2(!previous.intersects(bounds), id);
                occupied.append(bounds);
            }
            auto *quick = win.findChild<QWidget *>("QuickStartBar");
            QVERIFY(quick->width() >= quick->sizeHint().width());
        }
        choose(win, "Language", "zh");
        win.resize(1320, 940);
        choose(win, "ClassicPalette", "dark");
        auto *side = win.findChild<SideBar *>();
        side->cb_proto->setCurrentText("Virtual");
        side->sw_vconn_loop->setChecked(true);
        side->btn_open->click();
        auto *input = win.findChild<QTextEdit *>("SendBox");
        input->setPlainText("CommTool 0123456789");
        button(win, "send_btn")->click();
        auto *output = win.findChild<QTextEdit *>("RecvBox");
        QTRY_COMPARE(output->toPlainText(), QString("CommTool 0123456789\nCommTool 0123456789"));
        capture(win, "virtual-dark");
        for (int i = 0; i < 10; ++i) {
            win.findChild<QComboBox *>("ClassicPalette")->setCurrentIndex(i);
            QVERIFY(!isGlass());
            QCOMPARE(output->toPlainText(), QString("CommTool 0123456789\nCommTool 0123456789"));
        }
        side->setPinned(false);
        QCOMPARE(side->width(), 22);
        auto *strip = win.findChild<QWidget *>("SidebarStrip");
        auto *panel = win.findChild<QWidget *>("SidebarFlyout");
        QVERIFY(strip && panel);
        QTest::mouseClick(strip, Qt::LeftButton);
        QVERIFY(panel->isVisible());
        button(win, "wb_data")->click();
        QVERIFY(panel->isHidden());
        button(win, "wb_terminal")->click();
        QVERIFY(!panel->isVisible());
        side->setPinned(true);
        QVERIFY(side->width() >= 305);
        win.close();
    }

    /**
     * tabOrder() - 检查标题栏焦点顺序、会话上限、取消和关闭中间标签
     */
    void tabOrder()
    {
        QTemporaryDir root;
        QSettings settings(root.filePath("settings.ini"), QSettings::IniFormat);
        MainWindow win(settings);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        QTest::qWait(50);
        auto *language = win.findChild<QComboBox *>("Language");
        auto *tabs = win.findChild<QTabBar *>();
        auto *add = win.findChild<QPushButton *>("SessionAddBtn");
        QVERIFY(language && tabs && add);
        auto nextFocus = [](QWidget *widget) {
            auto *it = widget->nextInFocusChain();
            while (it != widget && !(it->isVisible() && it->isEnabled()
                   && (it->focusPolicy() & Qt::TabFocus)))
                it = it->nextInFocusChain();
            return it;
        };
        auto *skin = nextFocus(language);
        QCOMPARE(skin->objectName(), QString("Skin"));
        QCOMPARE(nextFocus(skin)->objectName(), QString("ClassicPalette"));
        choose(win, "Skin", "pine");
        QCOMPARE(nextFocus(skin)->objectName(), QString("GlassAppearance"));
        auto *side = win.findChild<SideBar *>();
        button(win, "quick_virtual")->click();
        QVERIFY(!side->cb_proto->isEnabled());
        QVERIFY(!button(win, "quick_virtual")->isEnabled());
        for (int i = 0; i < 8; ++i)
            add->click();
        QCOMPARE(tabs->count(), 8);
        const auto last = tabs->tabData(tabs->currentIndex());
        const auto next = tabs->tabData(4);
        auto *close = qobject_cast<QPushButton *>(tabs->tabButton(3, QTabBar::RightSide));
        QVERIFY(close);
        QTimer::singleShot(0, &win, [] {
            if (auto *dialog = qobject_cast<QMessageBox *>(qApp->activeModalWidget()))
                dialog->reject();
        });
        close->click();
        QCOMPARE(tabs->count(), 8);
        QTimer::singleShot(0, &win, [] {
            if (auto *dialog = qobject_cast<QMessageBox *>(qApp->activeModalWidget()))
                for (auto *b : dialog->buttons())
                    if (dialog->buttonRole(b) == QMessageBox::AcceptRole)
                        b->click();
        });
        close->click();
        QCOMPARE(tabs->count(), 7);
        QCOMPARE(tabs->tabData(3), next);
        QCOMPARE(tabs->tabData(tabs->currentIndex()), last);
        tabs->setCurrentIndex(0);
        QVERIFY(!side->cb_proto->isEnabled());
        win.close();
    }

    /**
     * editorState() - 核对中文预编辑、提交、撤销、选区与会话滚动位置
     */
    void editorState()
    {
        QTemporaryDir root;
        QSettings settings(root.filePath("settings.ini"), QSettings::IniFormat);
        MainWindow win(settings);
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        auto *input = win.findChild<QTextEdit *>("SendBox");
        auto *output = win.findChild<QTextEdit *>("RecvBox");
        auto *tabs = win.findChild<QTabBar *>();
        button(win, "quick_virtual")->click();
        QInputMethodEvent preedit("chuan", {});
        QApplication::sendEvent(input, &preedit);
        QVERIFY(input->toPlainText().isEmpty());
        QInputMethodEvent commit;
        commit.setCommitString("串口测试");
        QApplication::sendEvent(input, &commit);
        QCOMPARE(input->toPlainText(), QString("串口测试"));
        input->undo();
        QVERIFY(input->toPlainText().isEmpty());
        input->redo();
        QCOMPARE(input->toPlainText(), QString("串口测试"));
        QVERIFY(output->toPlainText().isEmpty());
        input->setPlainText(QString("一行\n").repeated(120));
        button(win, "send_btn")->click();
        QTRY_COMPARE(output->toPlainText().count("一行"), 240);
        auto *scroll = output->verticalScrollBar();
        auto *search = output->findChild<QWidget *>("SearchBar");
        auto *bottom = output->findChild<QPushButton *>("ToBottomBtn");
        QVERIFY(search && bottom);
        auto selected = output->textCursor();
        selected.setPosition(0);
        selected.setPosition(2, QTextCursor::KeepAnchor);
        output->setTextCursor(selected);
        QTRY_VERIFY(scroll->maximum() > 100);
        scroll->setValue(60);
        auto cursor = input->textCursor();
        cursor.setPosition(2, QTextCursor::KeepAnchor);
        input->setTextCursor(cursor);
        win.findChild<QPushButton *>("SessionAddBtn")->click();
        QVERIFY(win.receiveView() != output);
        QVERIFY(win.receiveView()->toPlainText().isEmpty());
        QCOMPARE(search->parentWidget(), win.receiveView());
        QCOMPARE(bottom->parentWidget(), win.receiveView());
        QVERIFY(!win.receiveView()->textCursor().hasSelection());
        tabs->setCurrentIndex(0);
        QCOMPARE(win.receiveView(), output);
        QCOMPARE(output->textCursor().selectedText(), QString("一行"));
        QCOMPARE(search->parentWidget(), output);
        QCOMPARE(bottom->parentWidget(), output);
        QCOMPARE(input->textCursor().selectedText(), QString("一行"));
        QTRY_COMPARE(scroll->value(), 60);
        bottom->click();
        QTRY_COMPARE(scroll->value(), scroll->maximum());
        win.findChild<SideBar *>()->btn_open->click();
        QCOMPARE(tabs->tabText(0), QString("Virtual"));
        win.close();
    }

    /**
     * twoSessions() - 切页时保留在途回环，验证改名、关闭、草稿和重启恢复
     */
    void twoSessions()
    {
        QTemporaryDir root;
        const auto path = root.filePath("settings.ini");
        {
            QSettings settings(path, QSettings::IniFormat);
            MainWindow win(settings);
            win.setAttribute(Qt::WA_DontShowOnScreen);
            win.show();
            auto *tabs = win.findChild<QTabBar *>();
            auto *input = win.findChild<QTextEdit *>("SendBox");
            auto *output = win.findChild<QTextEdit *>("RecvBox");
            button(win, "quick_virtual")->click();
            input->setPlainText("甲");
            QTest::keyClick(input, Qt::Key_Return, Qt::ControlModifier);
            win.findChild<QPushButton *>("SessionAddBtn")->click();
            QCOMPARE(tabs->count(), 2);
            QVERIFY(input->toPlainText().isEmpty());
            button(win, "quick_virtual")->click();
            win.findChild<SideBar *>()->sw_tx_hex->setChecked(true);
            input->setPlainText("42 42 42");
            button(win, "send_btn")->click();
            button(win, "wb_data")->click();
            QTRY_COMPARE(win.receiveView()->toPlainText(), QString("BBB\nBBB"));
            button(win, "wb_terminal")->click();
            tabs->setCurrentIndex(0);
            QCOMPARE(output->toPlainText(), QString("甲\n甲"));
            QCOMPARE(input->toPlainText(), QString("甲"));
            QTimer::singleShot(0, &win, [] {
                auto *d = qobject_cast<QInputDialog *>(qApp->activeModalWidget());
                if (d) {
                    d->setTextValue("实验 A");
                    d->accept();
                }
            });
            emit tabs->tabBarDoubleClicked(0);
            QCOMPARE(tabs->tabText(0), QString("实验 A"));
            QTimer::singleShot(0, &win, [] {
                auto *d = qobject_cast<QMessageBox *>(qApp->activeModalWidget());
                if (d)
                    for (auto *b : d->buttons())
                        if (d->buttonRole(b) == QMessageBox::AcceptRole)
                            b->click();
            });
            qobject_cast<QPushButton *>(tabs->tabButton(1, QTabBar::RightSide))->click();
            QCOMPARE(tabs->count(), 1);
            input->setPlainText("alive");
            button(win, "send_btn")->click();
            QTRY_VERIFY(output->toPlainText().endsWith("alive\nalive"));
            win.findChild<QPushButton *>("SessionAddBtn")->click();
            input->setPlainText("第二份草稿");
            choose(win, "Skin", "pine");
            choose(win, "GlassAppearance", "dark");
            button(win, "wb_data")->click();
            win.close();
        }
        QSettings settings(path, QSettings::IniFormat);
        MainWindow next(settings);
        next.setAttribute(Qt::WA_DontShowOnScreen);
        next.show();
        auto *tabs = next.findChild<QTabBar *>();
        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->currentIndex(), 1);
        QCOMPARE(button(next, "wb_data")->property("active").toString(), QString("true"));
        QCOMPARE(uiColor("mode"), QString("dark"));
        QVERIFY(isGlass());
        button(next, "wb_terminal")->click();
        QCOMPARE(next.findChild<QTextEdit *>("SendBox")->toPlainText(), QString("第二份草稿"));
        tabs->setCurrentIndex(0);
        QCOMPARE(tabs->tabText(0), QString("实验 A"));
        QCOMPARE(next.findChild<QTextEdit *>("SendBox")->toPlainText(), QString("alive"));
        QVERIFY(next.findChild<QTextEdit *>("RecvBox")->toPlainText().isEmpty());
        QVERIFY(next.findChild<SideBar *>()->cb_proto->isEnabled());
        next.close();
    }
};

QTEST_MAIN(UiTest)
#include "ui_test.moc"
