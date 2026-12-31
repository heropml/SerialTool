/*
 * main.cpp - 启动 CommTool 进程并管理窗口配置、生命周期日志。
 *
 * 正常启动首次复制旧配置，模拟模式不读取旧配置。模拟模式可选用程序旁的独立目录。
 * 指定旧配置时只复制一次，不回写来源。
 */
#include "app/profile.h"
#include "app/diagnostics.h"
#include "automation/import_gate.h"
#include "ui/main_window.h"
#include "ui/resources.h"
#include "ui/appearance.h"
#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QMessageBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTimer>
#include <QTextStream>
#include <cstdlib>
#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#include <shobjidl.h>
#endif

namespace {
/**
 * startupWarning() - 在创建窗口前按主配置的主题和语言显示启动提示
 * @directory: 当前运行模式专用配置目录
 * @key: 内置警告标题对应的正文键
 *
 * Context: 应用已初始化，GUI 线程同步等待用户关闭提示。
 */
void startupWarning(const QString &directory, const QString &key)
{
    const QSettings settings(profilePath(directory, 1), QSettings::IniFormat);
    setUiLanguage(settings.value("language", "zh").toString());
    const auto theme = settings.value("theme", "default").toString();
    const bool glass = QStringList{"moonlight", "aurora", "pine", "sunset"}.contains(theme);
    const auto mode = glass ? settings.value("appearance", "system") : settings.value("classic_appearance", "original");
    QMessageBox box(QMessageBox::Warning, trKey("app_title"), trKey(key), QMessageBox::Ok);
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    box.setOption(QMessageBox::Option::DontUseNativeDialog);
#endif
    appearance().apply(&box, theme, mode.toString());
    box.setStyleSheet(uiColor("dialog_style"));
    box.exec();
}
}

/**
 * main() - 启动原生窗口，事件循环返回后释放配置锁
 * @argc: 命令行参数个数
 * @argv: 由平台传入并保持到退出的参数数组
 *
 * Return: Qt 事件循环退出码，无法取得配置返回 2，复制失败返回 3。
 */
int main(int argc, char **argv)
{
#ifdef Q_OS_WIN
    SetCurrentProcessExplicitAppUserModelID(L"Tools.CommTool.1.0");
    /* 保留 Qt 5 在 Windows 上的点阵字体效果，同时允许外部指定平台插件。 */
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "windows:fontengine=gdi");
#endif
    QApplication app(argc, argv);
    Diagnostics::installCounters();
    app.setApplicationName("CommToolQt6");
    const auto preview = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    app.setApplicationName("CommTool");
#ifdef Q_OS_WIN
    const auto runtime = app.applicationDirPath() + "/runtime/python.exe";
#elif defined(Q_OS_MACOS)
    const auto runtime = app.applicationDirPath() + "/../Resources/runtime/bin/python3";
#else
    const auto runtime = app.applicationDirPath() + "/../runtime/bin/python3";
#endif
    /* PowerShell 可传入显式空值，按未指定解释器处理。 */
    if (qEnvironmentVariableIsEmpty("COMMTOOL_PYTHON"))
        qunsetenv("COMMTOOL_PYTHON");
    if (!qEnvironmentVariableIsSet("COMMTOOL_PYTHON") && QFileInfo(runtime).isExecutable()) {
#ifdef Q_OS_WIN
        /* 安装路径可能包含当前 ANSI 代码页以外的字符。 */
        _wputenv_s(L"COMMTOOL_PYTHON", runtime.toStdWString().c_str());
#else
        qputenv("COMMTOOL_PYTHON", runtime.toUtf8());
#endif
    }
    app.setApplicationVersion(catalog()["version"].toString());
    app.setStyle("Fusion");
    app.setFont(uiFont(10));
    app.setWindowIcon(QIcon(":/icon.ico"));
    QCommandLineParser args;
    args.addHelpOption();
    args.addVersionOption();
    args.addOption({"profile", "Preferred profile (1-8)", "number"});
    args.addOption({"copy-profile", "Copy a v2 INI to an unused profile slot", "ini"});
    args.addOption({"smoke", "Run a hidden Virtual and loop:// self-test (requires --simulate-serial)"});
    args.addOption({"simulate-serial", "Use an isolated profile and pySerial loop:// only"});
    args.addOption({"local-simulation", "Store simulated profiles beside the executable (requires --simulate-serial)"});
    args.process(app);
    const bool smoke = args.isSet("smoke");
    if ((smoke || args.isSet("local-simulation")) && !args.isSet("simulate-serial"))
        return 2;
    auto home = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (args.isSet("simulate-serial")) {
        if (args.isSet("local-simulation"))
            home = QCoreApplication::applicationDirPath();
        home += "/simulation";
        qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
        qputenv("COMMTOOL_SIMULATE_HARDWARE", "1");
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
    }
    std::unique_ptr<QTemporaryDir> isolated;
    if (smoke) {
        if (args.isSet("copy-profile"))
            return 2;
        isolated = std::make_unique<QTemporaryDir>();
        if (!isolated->isValid())
            return 4;
        home = isolated->path();
    }
    QString directory = home + "/config";
    if (!args.isSet("simulate-serial")) {
        const auto roaming = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        const auto legacy = QDir::homePath() + "/CommTool";
        QStringList sources;
        QString legacyPrimary;
#ifdef Q_OS_MACOS
        directory = roaming + "/config-v3";
#else
        auto base = app.applicationDirPath();
#ifdef Q_OS_LINUX
        if (QFileInfo::exists(base + "/../.commtool-managed"))
            base = QDir::cleanPath(base + "/..");
#endif
        sources << base + "/config" << base;
        const auto portable = base + "/config-v3";
        const auto installed = roaming + "/config-v3";
        const bool previous = QFileInfo(portable).isDir();
        const bool portableUpgrade = !QFileInfo(installed).exists()
            && (QFileInfo(base + "/config").isDir() || QFileInfo::exists(base + "/settings.ini"));
        /* Windows 目录属性不能反映当前用户的实际写入权限。 */
        QTemporaryFile probe((previous ? portable : base) + "/.commtool-write-XXXXXX");
        directory = (previous || portableUpgrade) && probe.open() ? portable : installed;
        legacyPrimary = QDir(qEnvironmentVariable("APPDATA", QDir::homePath()))
                            .filePath("NetworkTool/settings.ini");
#endif
        sources << roaming + "/config" << roaming << legacy + "/config" << legacy
                << preview + "/config";
#ifndef Q_OS_MACOS
        if (previous && directory != portable) {
            /* 只复制该版仍保留的槽位，避免重新导入用户已经删除的配置。 */
            sources = QStringList{portable};
            legacyPrimary.clear();
        }
#endif
        sources.removeDuplicates();
        const auto result = migrateProfiles(directory, sources, [](QVariantMap &values) {
            setUiLanguage(values.value("language", "zh").toString());
            return Automation::confirmImport(nullptr, values);
        }, legacyPrimary);
        if (!result.isEmpty()) {
            if (result != "cancel")
                startupWarning(directory, result);
            return 3;
        }
    }
    auto profile = acquireProfile(directory, args.value("profile").toInt());
    if (!profile.slot) {
        const QFileInfo folder(directory);
        startupWarning(directory, folder.isDir() && folder.isWritable() ? "max_windows" : "startup_config_unavailable");
        return 2;
    }
    if (args.isSet("copy-profile")) {
        const auto path = args.value("copy-profile");
        if (!QFileInfo(path).isReadable() || !QFileInfo(path).isFile() || QFile::exists(profile.path)) {
            startupWarning(directory, "startup_copy_failed");
            return 3;
        }
        QSettings source(path, QSettings::IniFormat);
        QVariantMap values;
        for (const auto &key : source.allKeys())
            values[key] = source.value(key);
        if (source.status() != QSettings::NoError) {
            startupWarning(directory, "startup_copy_failed");
            return 3;
        }
        if (!Automation::confirmImport(nullptr, values))
            return 3;
        QSettings output(profile.path, QSettings::IniFormat);
        for (auto it = values.cbegin(); it != values.cend(); ++it)
            output.setValue(it.key(), it.value());
        output.sync();
        if (output.status() != QSettings::NoError) {
            startupWarning(directory, "startup_config_unavailable");
            return 3;
        }
    }
    app.setProperty("commtoolDesktop", !smoke);
    int result = 0;
    while (profile.slot) {
        Diagnostics::note(profile.path, Diagnostics::Event::Start, profile.slot);
        Profile next;
        {
            QSettings settings(profile.path, QSettings::IniFormat);
            MainWindow window(settings, profile.slot, profile.geometry);
            window.setAttribute(Qt::WA_DontShowOnScreen, smoke);
            window.show();
            if (smoke) {
                auto *store = window.findChild<SessionStore *>();
                QTimer::singleShot(15000, &window, [store] {
                    const auto &s = store->current();
                    QTextStream(stderr) << "Loop timeout: " << s.protocol << " TX=" << s.txBytes
                                        << " RX=" << s.rxBytes << Qt::endl;
                    QCoreApplication::exit(5);
                });
                QObject::connect(store, &SessionStore::linkError, &window, [](int, const QString &error) {
                    QTextStream(stderr) << "Loop error: " << error << Qt::endl;
                    QCoreApplication::exit(6);
                });
                QObject::connect(store, &SessionStore::traffic, &window,
                    [store, &window](int index, bool tx, const QByteArray &bytes) {
                        if (tx || bytes != "qt6-loop")
                            return;
                        const bool done = store->at(index).protocol == "Serial";
                        QTimer::singleShot(0, &window, [store, &window, done] {
                            store->closeLink();
                            if (done) {
                                window.close();
                                QCoreApplication::exit(0);
                                return;
                            }
                            auto &s = store->current();
                            s.protocol = "Serial";
                            s.fields["ser_port"] = "loop://";
                            s.fields["ser_baud"] = "115200";
                            store->openLink();
                        });
                    });
                QObject::connect(store, &SessionStore::linkUpdated, &window, [store](int index, bool restore) {
                    if (restore && store->at(index).open && store->at(index).txPackets == 1)
                        store->sendBytes("qt6-loop");
                });
                QTimer::singleShot(0, &window, [store] { store->openVirtual(true); store->sendBytes("qt6-loop"); });
            }
            result = app.exec();
            next = window.takeProfile();
        }
        Diagnostics::note(profile.path, Diagnostics::Event::Stop, result);
        profile = std::move(next);
    }
    return result;
}
