/*
 * project_test.cpp - 使用临时配置验证向导、工程切换和原版互读。
 */
#include "ui_state.h"
#include "project/project.h"
#include "ui/main_window.h"
#include "ui/project_wizard.h"
#include "ui/resources.h"
#include <QComboBox>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTextEdit>
#include <QtTest>

class ProjectTest : public QObject {
    Q_OBJECT
private slots:
    /**
     * initTestCase() - 固定字体和隔离设备访问
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
    }

    /**
     * importedSendOptions_data() - 覆盖数字索引取整、无效回退和超出 32 位的旧配置
     */
    void importedSendOptions_data()
    {
        QTest::addColumn<QVariant>("checksum");
        QTest::addColumn<QVariant>("newline");
        QTest::addColumn<QByteArray>("expected");
        QTest::newRow("valid") << QVariant(1) << QVariant(1) << QByteArray("4142430ad0");
        QTest::newRow("outside") << QVariant(999) << QVariant(999) << QByteArray("4142430d0a");
        QTest::newRow("wide") << QVariant(4294967297LL) << QVariant(4294967297LL) << QByteArray("4142430d0a");
        QTest::newRow("decimal") << QVariant(2.9) << QVariant(0.6) << QByteArray("4142430d0a22");
        QTest::newRow("text") << QVariant("oops") << QVariant("") << QByteArray("4142430d0a");
    }

    /**
     * importedSendOptions() - 读取工程后由主窗向虚拟连接发送并核对完整字节
     */
    void importedSendOptions()
    {
        QFETCH(QVariant, checksum);
        QFETCH(QVariant, newline);
        QFETCH(QByteArray, expected);
        QTemporaryDir dir;
        const auto path = dir.filePath("options.ctproj");
        const QVariantMap options{{"net_proto", "Virtual"}, {"send_text", "ABC"}, {"checksum_idx", checksum},
                                  {"append_newline", true}, {"append_nl_mode", newline}};
        QVERIFY(Project::save(path, options, "options", {}).isEmpty());
        QSettings settings(dir.filePath("options.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        QVERIFY(window.openProject(path));
        QVERIFY(window.sessions_.openVirtual(false));
        window.sendDraft();
        const auto &s = window.sessions_.current();
        QTRY_COMPARE(s.txPackets, 1u);
        QCOMPARE(s.frames.constLast().data.toHex(), expected);
    }

    /**
     * terminalControls() - 连续导入开关两种工程，关键字组与过滤按钮跟随当前终端模式
     */
    void terminalControls()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("filter.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        for (bool on : {true, false, true}) {
            QVERIFY(window.replaceProject({{"net_proto", "Virtual"}, {"terminal_mode", on}}));
            auto *group = window.findChild<QComboBox *>("KeywordGroup");
            QVERIFY(group);
            QCOMPARE(group->isEnabled(), !on);
            bool found = false;
            for (auto *b : window.findChildren<QPushButton *>()) {
                if (b->property("ui_key") == "filter_highlight") {
                    QCOMPARE(b->isEnabled(), !on);
                    found = true;
                }
            }
            QVERIFY(found);
        }
    }

    /**
     * importedEnter() - 用终端控件实按回车验证非法索引不会意外发送 LF 或 CRLF
     */
    void importedEnter()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("enter.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        for (const auto &value : QVariantList{999, 4294967297LL, 0.9, -1, 1, 2}) {
            QVERIFY(window.replaceProject({{"net_proto", "Virtual"}, {"terminal_mode", true},
                                           {"terminal_enter", value}}));
            QVERIFY(window.sessions_.openVirtual(false));
            auto *toggle = window.findChild<QAbstractButton *>("sw_terminal");
            QVERIFY(toggle && toggle->isChecked());
            for (auto *editor : window.findChildren<QTextEdit *>("SendBox"))
                if (editor->isVisible() && editor != window.input_)
                    QTest::keyClick(editor, Qt::Key_Return);
            const auto &s = window.sessions_.current();
            QTRY_COMPARE(s.txPackets, 1u);
            const auto expected = value.toDouble() == 2 ? "\r\n" : value.toDouble() == 1 ? "\n" : "\r";
            QCOMPARE(s.frames.constLast().data, QByteArray(expected));
            window.sessions_.closeLink();
        }
    }

    /**
     * nestedViewPreferences() - 数值视图保留 HEX 偏好，导入与重启使用相同的文本字段规则
     */
    void nestedViewPreferences()
    {
        QTemporaryDir dir;
        const auto ini = dir.filePath("numeric.ini");
        for (bool initial : {true, false}) {
            QSettings settings(ini, QSettings::IniFormat);
            MainWindow window(settings);
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.show();
            if (initial)
                QVERIFY(window.replaceProject({{"net_proto", "Virtual"}, {"numview", true}, {"rx_hex", true},
                                               {"max_lines", 2.75}, {"ser_baud", " 2 "}, {"send_text", "draft"}}));
            const auto options = window.snapshot(true);
            QVERIFY(options.value("rx_hex").toBool());
            QVERIFY(options.value("numview").toBool());
            QCOMPARE(options.value("ser_baud").toString(), " 2 ");
            QCOMPARE(options.value("max_lines").toString(), "10000");
            QCOMPARE(window.output_->document()->maximumBlockCount(), 10000);
            auto *view = window.findChild<QComboBox *>("cb_view_mode");
            QVERIFY(view);
            QCOMPARE(view->currentData().toString(), "num");
            QVERIFY(!window.sessions_.current().generation);
            if (!initial) {
                view->setCurrentIndex(view->findData("text"));
                QVERIFY(!window.snapshot().value("rx_hex").toBool());
            }
            QVERIFY(window.close());
        }
    }

    /**
     * cancelDisconnect() - 取消导入断连确认时保留多个会话与待投递回环事件
     */
    void cancelDisconnect()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("live.ini"), QSettings::IniFormat);
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        auto &store = window.sessions_;
        window.quickVirtual_->click();
        window.input_->setPlainText("first");
        window.add_->click();
        window.quickVirtual_->click();
        window.input_->setPlainText("second");
        QCOMPARE(store.count(), 2);
        const auto first = store.at(0).generation;
        const auto second = store.at(1).generation;
        QVERIFY(first && second);
        QVERIFY(store.sendBytesAt(0, "A").isEmpty());
        QVERIFY(store.sendBytesAt(1, "BB").isEmpty());
        bool asked = false;
        QTimer poll;
        connect(&poll, &QTimer::timeout, &window, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                asked = true;
                box->reject();
            }
        });
        poll.start(10);
        QVariantMap incoming{{"send_text", "replacement"}};
        QVERIFY(!window.prepareImport(incoming));
        poll.stop();
        QVERIFY(asked);
        QCOMPARE(store.count(), 2);
        QCOMPARE(store.currentIndex(), 1);
        QCOMPARE(store.at(0).generation, first);
        QCOMPARE(store.at(1).generation, second);
        QTRY_COMPARE(store.at(0).rxBytes, 1);
        QTRY_COMPARE(store.at(1).rxBytes, 2);
        QCOMPARE(store.at(0).draft, "first");
        QCOMPARE(window.input_->toPlainText(), "second");
    }

    /**
     * importedDisplay() - 核对跨工程的显示默认值、空周期和重启后的关闭开关
     */
    void importedDisplay()
    {
        QTemporaryDir dir;
        const auto ini = dir.filePath("display.ini");
        {
            QSettings settings(ini, QSettings::IniFormat);
            MainWindow window(settings);
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.show();
            QVERIFY(window.replaceProject({{"wrap", false}, {"max_lines", 800}}));
            QCOMPARE(window.output_->lineWrapMode(), QTextEdit::NoWrap);
            QCOMPARE(window.output_->document()->maximumBlockCount(), 800);
            QVERIFY(window.replaceProject({{"net_proto", "Virtual"}}));
            QCOMPARE(window.output_->lineWrapMode(), QTextEdit::WidgetWidth);
            QCOMPARE(window.output_->document()->maximumBlockCount(), 10000);
            QVERIFY(window.replaceProject({{"net_proto", "Virtual"}, {"numview_type", 999},
                                           {"line_nl_mode", 999}, {"recv_font_size", "oops"},
                                           {"max_lines", ""}, {"period_ms", ""}, {"ser_baud", ""},
                                           {"terminal_mode", "off"}, {"terminal_echo", "off"},
                                           {"rtt_reset", "off"}, {"serial_dtr", "no"}, {"serial_rts", "off"}}));
            QCOMPARE(window.output_->document()->maximumBlockCount(), 10000);
            const auto fields = window.snapshot();
            QCOMPARE(fields.value("max_lines").toInt(), 10000);
            QCOMPARE(fields.value("recv_font_size").toInt(), 10);
            QCOMPARE(fields.value("numview_type").toInt(), 2);
            QCOMPARE(fields.value("line_nl_mode").toInt(), 0);
            QCOMPARE(fields.value("ser_baud").toString(), "115200");
            QCOMPARE(fields.value("period_ms").toString(), "");
            QVERIFY(!settings.value("rtt_reset", true).toBool());
            QVERIFY(!settings.value("terminal_mode", true).toBool());
            QVERIFY(window.close());
        }
        QSettings saved(ini, QSettings::IniFormat);
        MainWindow restored(saved);
        restored.setAttribute(Qt::WA_DontShowOnScreen);
        restored.show();
        const auto fields = restored.snapshot();
        for (const QString key : {"rtt_reset", "serial_dtr", "serial_rts", "terminal_mode", "terminal_echo"})
            QVERIFY2(!fields.value(key, true).toBool(), qPrintable(key));
        QCOMPARE(fields.value("period_ms").toString(), "1000");
        QCOMPARE(fields.value("ser_baud").toString(), "115200");
        QCOMPARE(restored.output_->document()->maximumBlockCount(), 10000);
        QCOMPARE(fields.value("numview_type").toInt(), 2);
        QVERIFY(!restored.sessions_.current().generation);
    }

    /**
     * projectFailure() - 配置或新工程无法写入时保留旧配置、旧文件和当前连接
     */
    void projectFailure()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath("existing.ctproj");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("original"), 8);
        file.close();
        for (bool invalidSettings : {false, true}) {
            QSettings ini(invalidSettings ? path + "/test.ini" : dir.filePath("test.ini"), QSettings::IniFormat);
            ini.setValue("max_lines", 567);
            MainWindow w(ini);
            w.setAttribute(Qt::WA_DontShowOnScreen);
            w.show();
            QVERIFY(w.sessions_.openVirtual(false));
            const auto id = w.sessions_.current().id;
            bool called = false;
            QVERIFY(!w.replaceProject({{"max_lines", 123}}, false, [&] {
                called = true;
                return Project::save(invalidSettings ? path : path + "/bad.ctproj", {}, "new", {});
            }));
            QCOMPARE(called, !invalidSettings);
            QCOMPARE(w.sessions_.current().id, id);
            QVERIFY(w.sessions_.current().open);
            if (!invalidSettings)
                QCOMPARE(ini.value("max_lines").toInt(), 567);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), "original");
            file.close();
        }
    }

    /**
     * examples() - 用主窗口打开全部示例并由原版解析器读回另存文件
     */
    void examples()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("test.ini"), QSettings::IniFormat);
        settings.setValue("language", "zh");
        settings.setValue("auto_update_check", false);
        settings.setValue("sequence_csv_path", "OLD");
        MainWindow window(settings);
        window.setAttribute(Qt::WA_DontShowOnScreen);
        window.show();
        const auto files = QDir(":/").entryList({"*.ctproj"}, QDir::Files);
        QCOMPARE(files.size(), 9);
        for (const auto &file : files) {
            const auto previous = settings.value("last_project_path");
            QVERIFY2(window.openProject(":/" + file), qPrintable(file));
            QCOMPARE(settings.value("last_project_path"), previous);
            QCOMPARE(window.sessions_.count(), 1);
            QVERIFY(!window.sessions_.current().generation);
            QVERIFY(window.projectPath_.isEmpty());
            QVERIFY(window.project_->text().endsWith('*'));
            QVERIFY(settings.value("sequence_csv_path") != "OLD");
            QCOMPARE(settings.value("language").toString(), QString("zh"));
            QVERIFY(!settings.value("auto_update_check").toBool());
            QVERIFY(window.saveProject(true, dir.filePath(file)));
            QVERIFY(window.baseline_ == window.snapshot());
        }
        QCOMPARE(window.recentProjects().size(), 8);
        QProcess check;
        const auto root = QFileInfo(QString::fromUtf8(__FILE__)).absoluteDir().absoluteFilePath("compat");
        check.start(qEnvironmentVariable("COMMTOOL_PYTHON", "python"), {"-I", "-B", "-c", R"(
import sys, pathlib
sys.path.insert(0, sys.argv[1])
from project.project_model import load_project, collect_project_resources
from project.config_keys import PROJECT_PERSONAL_KEYS
files=list(pathlib.Path(sys.argv[2]).glob('*.ctproj'))
assert len(files)==9
for f in files:
    obj=load_project(f)
    assert not set(obj['settings']).intersection(PROJECT_PERSONAL_KEYS)
    assert obj['resources']==collect_project_resources(obj['settings']), f
)", root, dir.path()});
        QVERIFY(check.waitForFinished(15000));
        QVERIFY2(check.exitCode() == 0, check.readAllStandardError().constData());
        window.input_->setPlainText("unsaved");
        window.projectLabel();
        QVERIFY(window.project_->text().endsWith('*'));
        QTimer::singleShot(0, [] {
            if (auto *dlg = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                dlg->reject();
        });
        QVERIFY(!window.openProject(":/fixed_header_demo.ctproj"));
        QCOMPARE(window.input_->toPlainText(), QString("unsaved"));
        const auto old = window.projectPath_;
        QVERIFY(!window.saveProject(true, dir.path()));
        QCOMPARE(old, window.projectPath_);
        QVERIFY(window.saveProject());
        QVERIFY(window.confirmSwitch());
        window.close();
    }

    /**
     * cancelRestore() - 取消脚本导入时保留有效的工程路径和原配置
     */
    void cancelRestore()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath("example.ctproj");
        const QVariantMap opts{{"script_lib", R"([{"name":"sample","code":"pass"}])"}, {"send_text","new"}};
        QVERIFY(Project::save(path, opts, "example", {}).isEmpty());
        QSettings settings(dir.filePath("cancel.ini"), QSettings::IniFormat);
        settings.setValue("send_text", "original");
        settings.setValue("restore_last_project", false);
        MainWindow window(settings);
        settings.setValue("restore_last_project", true);
        settings.setValue("last_project_path", path);
        settings.setValue("recent_projects", QString::fromUtf8(QJsonDocument(QJsonArray{path}).toJson()));
        bool asked = false;
        QTimer poll;
        connect(&poll, &QTimer::timeout, &window, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                asked = true;
                box->reject();
            }
        });
        poll.start(10);
        window.restoreProject();
        QVERIFY(asked);
        QCOMPARE(settings.value("last_project_path").toString(), path);
        QCOMPARE(window.recentProjects(), QStringList{path});
        QCOMPARE(window.input_->toPlainText(), QString("original"));
    }

    /**
     * damagedCollections() - 坏资源不得切换会话、覆盖旧文件或反复触发启动恢复
     */
    void damagedCollections()
    {
        QTemporaryDir dir;
        const auto file = dir.filePath("broken.ctproj");
        const auto ini = dir.filePath("guard.ini");
        const auto good = dir.filePath("valid.ctproj");
        const QVariantMap source{{"send_text","original"},{"multi_send_groups",R"([{"name":"G","items":[]}])"}};
        QVERIFY(Project::save(good, source, "valid", {}).isEmpty());
        QFile existing(good);
        QVERIFY(existing.open(QIODevice::ReadOnly));
        const auto bytes = existing.readAll();
        existing.close();
        for (const auto &key : {"multi_send_groups", "frame_templates", "modbus_master", "modbus_master_views",
                                "frame_builder_fields", "script_lib", "triggers"}) {
            auto changed = source;
            changed[key] = "[null]";
            QVERIFY(Project::save(good, changed, "invalid", {}).contains(key));
        }
        QVERIFY(existing.open(QIODevice::ReadOnly));
        QCOMPARE(existing.readAll(), bytes);
        QFile broken(file);
        QVERIFY(broken.open(QIODevice::WriteOnly));
        broken.write(R"({"format":"commtool-project","format_version":2,"settings":{"send_text":"unwanted"},
                         "resources":{"send":{"groups":[{"items":[1,2]}]}}})");
        broken.close();
        {
            QSettings settings(ini, QSettings::IniFormat);
            settings.setValue("send_text", "local");
            settings.setValue("last_project_path", file);
            settings.setValue("recent_projects", QString::fromUtf8(QJsonDocument(
                QJsonArray::fromStringList({file, good})).toJson()));
            MainWindow window(settings);
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.show();
            QCoreApplication::processEvents();
            QVERIFY(!settings.contains("last_project_path"));
            QCOMPARE(window.recentProjects(), QStringList{good});
            QCOMPARE(window.input_->toPlainText(), QString("local"));
            QVERIFY(window.sessions_.openVirtual(false));
            const auto id = window.sessions_.current().id;
            QVERIFY(!window.openProject(file));
            QCOMPARE(window.sessions_.current().id, id);
            QVERIFY(window.sessions_.current().open);
            QCOMPARE(window.input_->toPlainText(), QString("local"));
            window.sessions_.closeLink();
            QVERIFY(window.openProject(good));
            QCOMPARE(window.input_->toPlainText(), QString("original"));
            QVERIFY(window.close());
        }
        QSettings settings(ini, QSettings::IniFormat);
        MainWindow reopened(settings);
        reopened.setAttribute(Qt::WA_DontShowOnScreen);
        reopened.show();
        QCoreApplication::processEvents();
        QCOMPARE(reopened.projectPath_, good);
        QCOMPARE(reopened.input_->toPlainText(), QString("original"));
        QVERIFY(!reopened.sessions_.current().open);
        QVERIFY(reopened.close());
    }

    /**
     * validation() - 白名单、资源覆盖、损坏输入和文件长度限制
     */
    void validation()
    {
        QCOMPARE(Project::keys(true).size(), 121);
        QCOMPARE(Project::keys().size(), 115);
        QTemporaryDir dir;
        QFile file(dir.filePath("v1.ctproj"));
        QVariantMap values, meta;
        QString name;
        const auto read = [&](QByteArray bytes) {
            if (!file.open(QIODevice::WriteOnly))
                return QString("open");
            file.write(bytes);
            file.close();
            return Project::load(file.fileName(), values, name, meta);
        };
        QByteArray v1 = R"({"format":"commtool-project","format_version":1,"settings":{"language":"en","path":"x","wrap":false}})";
        QVERIFY(read(v1).isEmpty());
        QCOMPARE(values.size(), 1);
        QVERIFY(read(v1.replace(":1,", ":3,")).contains("Invalid"));
        QVERIFY(read(QByteArray((16 << 20) + 1, ' ')).contains("16 MiB"));
        QVERIFY(read(R"({"format":"commtool-project","format_version":2,"settings":{"script_lib":"[]"},
            "resources":{"automation":{"scripts":[{"code":"test"}]},"plot":{"plot_mode":2}}})").isEmpty());
        QVERIFY(values.value("script_lib").toString().contains("test"));
        QCOMPARE(values.value("plot_mode").toInt(), 2);
    }

    /**
     * wizard() - 检查空白名称阻断、设备推荐、前后翻页和未提交取消
     */
    void wizard()
    {
        ProjectWizard wizard({"Serial","UDP","UDP Multicast","TCP Server","TCP Client","Virtual","BLE","RTT"}, nullptr);
        wizard.setAttribute(Qt::WA_DontShowOnScreen);
        wizard.show();
        QTest::qWait(160);
        const auto folder = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        if (!folder.isEmpty()) {
            QDir().mkpath(folder);
            QVERIFY(captureUiState(&wizard, folder + "/wizard.png"));
        }
        auto *name = wizard.findChild<QLineEdit *>();
        QCOMPARE(wizard.focusWidget(), name);
        QCOMPARE(name->selectedText(), name->text());
        name->setText("  ");
        QVERIFY(!wizard.button(QWizard::NextButton)->isEnabled());
        name->setText(" UART ");
        for (auto *box : wizard.findChildren<QComboBox *>())
            if (box->findData("modbus") >= 0)
                box->setCurrentIndex(box->findData("modbus"));
        QCOMPARE(wizard.metadata().value("protocol_template").toString(), QString("modbus_rtu"));
        for (int i = 0; i < 4; ++i)
            wizard.next();
        QCOMPARE(wizard.currentId(), 4);
        QCOMPARE(wizard.focusWidget(), wizard.button(QWizard::FinishButton));
        wizard.back();
        QCOMPARE(wizard.currentId(), 3);
        wizard.reject();
        QCOMPARE(wizard.result(), int(QDialog::Rejected));
    }
};
QTEST_MAIN(ProjectTest)
#include "project_test.moc"
