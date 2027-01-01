/*
 * update_tools_test.cpp - 关于对话框和更新服务的全离线测试。
 *
 * 网络层只读取内存替身，安装包测试数据仅写入临时目录，绝不执行。
 */
#include "ui_state.h"
#include "ui/update_tools.h"
#include "ui/resources.h"
#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QNetworkReply>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>
#include <cstring>

namespace {
using namespace Updates;

class MemoryReply final : public QNetworkReply {
public:
    /**
     * MemoryReply() - 在下个事件循环提供内存数据
     * @request: 待模拟的请求
     * @payload: 自持有的响应，空数组模拟失败
     * @owner: 测试用网络管理器
     */
    MemoryReply(const QNetworkRequest &request, const QByteArray &payload, QObject *owner)
        : QNetworkReply(owner), payload_(payload)
    {
        setUrl(request.url());
        setRequest(request);
        setOperation(QNetworkAccessManager::GetOperation);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, payload.isEmpty() ? 404 : 200);
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
        QTimer::singleShot(0, this, [this] {
            if (isFinished())
                return;
            if (payload_.isEmpty())
                setError(ContentNotFoundError, "404");
            else
                emit readyRead();
            if (!isFinished()) {
                setFinished(true);
                emit finished();
            }
        });
    }

    /**
     * abort() - 取消未完成的内存响应
     */
    void abort() override
    {
        if (!isFinished()) {
            setError(OperationCanceledError, "cancelled");
            setFinished(true);
            emit finished();
        }
    }

    /**
     * bytesAvailable() - 当前可读取的响应字节数
     *
     * Return: 尚未消费的字节数。
     */
    qint64 bytesAvailable() const override
    {
        return payload_.size() - offset_;
    }

protected:
    /**
     * readData() - 每次最多交付 37 字节，验证跨块摘要
     * @data: 调用方提供的缓冲区
     * @limit: 缓冲区可写字节数
     *
     * Return: 实际字节数，读完为 -1。
     */
    qint64 readData(char *data, qint64 limit) override
    {
        const auto n = qMin<qint64>(37, qMin(bytesAvailable(), limit));
        if (!n)
            return -1;
        std::memcpy(data, payload_.constData() + offset_, size_t(n));
        offset_ += n;
        return n;
    }

private:
    QByteArray payload_;
    qint64 offset_ = 0;
};

class MemoryNetwork final : public QNetworkAccessManager {
public:
    QList<QByteArray> payloads;
    QList<QUrl> requested;

protected:
    /**
     * createRequest() - 截获全部请求，不调用基类网络实现
     * @operation: 请求类型
     * @request: Qt 生成的请求
     * @device: 测试无上传数据
     *
     * Return: 由本对象持有的内存响应。
     */
    QNetworkReply *createRequest(Operation operation, const QNetworkRequest &request,
                                 QIODevice *device) override
    {
        Q_UNUSED(operation);
        Q_UNUSED(device);
        requested.append(request.url());
        return new MemoryReply(request, payloads.isEmpty() ? QByteArray() : payloads.takeFirst(), this);
    }
};

/**
 * sha() - 计算内存测试载荷的校验文本
 * @bytes: 用作假安装包的数据
 *
 * Return: 小写十六进制 SHA-256。
 */
QByteArray sha(const QByteArray &bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

/**
 * contents() - 读取临时文件以核对下载结果
 * @path: 测试目录内的文件
 *
 * Return: 读到的字节，失败时为空。
 */
QByteArray contents(const QString &path)
{
    QFile file(path);
    return file.open(QFile::ReadOnly) ? file.readAll() : QByteArray();
}
}

class UpdateToolsTest final : public QObject {
    Q_OBJECT
protected:
    /**
     * eventFilter() - 禁止测试时显示桌面窗口
     * @object: 事件接收者
     * @event: Qt 事件
     *
     * Return: 允许后续事件分派。
     */
    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (event->type() == QEvent::Polish)
            if (auto *dlg = qobject_cast<QDialog *>(object))
                dlg->setAttribute(Qt::WA_DontShowOnScreen);
        return false;
    }

private slots:
    /**
     * initTestCase() - 强制模拟环境和固定的截图配置
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        qApp->installEventFilter(this);
        setUiLanguage("zh");
    }

    /**
     * about() - 核对窗口、模拟离线提示、开关持久化和关闭清理
     */
    void about()
    {
        QTemporaryDir dir;
        QWidget window;
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        UpdateTools tools(&window, settings);
        QVERIFY(Updates::offline());
        tools.startAutomatic();
        tools.showDialog();
        auto *dialog = window.findChild<QDialog *>("AboutDialog");
        QVERIFY(dialog);
        QVERIFY(dialog->isModal());
        const auto shots = qEnvironmentVariable("COMMTOOL_CAPTURE_DIR");
        if (!shots.isEmpty()) {
            QVERIFY(QDir().mkpath(shots));
            QTest::qWait(160);
            QVERIFY(captureUiState(dialog, QDir(shots).filePath("about.png")));
        }
        auto *toggle = dialog->findChild<QCheckBox *>();
        QVERIFY(toggle->isChecked());
        toggle->click();
        QVERIFY(!settings.value("auto_update_check").toBool());
        toggle->click();
        QVERIFY(settings.value("auto_update_check").toBool());
        dialog->findChild<QPushButton *>("DialogPrimaryBtn")->click();
        bool offline = false;
        for (auto *label : dialog->findChildren<QLabel *>())
            offline |= label->text().contains("模拟模式");
        QVERIFY(offline);
        for (const auto &lang : {"en", "zh_tw", "zh"}) {
            setUiLanguage(lang);
            tools.refresh();
            QCOMPARE(toggle->text(), trKey("auto_check_update"));
            QCOMPARE(dialog->findChild<QPushButton *>("DialogGhostBtn")->text(), trKey("close_cancel"));
        }
        tools.stopAll();
        QVERIFY(!dialog->isVisible());
        tools.showDialog();
        QVERIFY(dialog->isVisible());
        tools.stopAll();
    }

    /**
     * installGuard() - 仅在临时目录验证启动前的文件替换和版本检查
     */
    void installGuard()
    {
        QTemporaryDir dir;
        Release info;
        info.newer = true;
        info.platform = platform();
        const auto path = dir.filePath(info.platform == Platform::Windows ? "test.exe" :
                                       info.platform == Platform::Mac ? "test.dmg" : "test.run");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray bytes("test only");
        QCOMPARE(file.write(bytes), bytes.size());
        file.close();
        info.size = bytes.size();
        info.digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
        QVERIFY(UpdateTools::matchesInstaller(path, info));
        info.newer = false;
        QVERIFY(!UpdateTools::matchesInstaller(path, info));
        info.newer = true;
        QVERIFY(file.copy(path + ".txt"));
        QVERIFY(!UpdateTools::matchesInstaller(path + ".txt", info));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("different"), bytes.size());
        file.close();
        QVERIFY(!UpdateTools::matchesInstaller(path, info));
    }

    /**
     * versions() - 比较预发布序号、位数、旧清单及平台候选顺序
     */
    void versions()
    {
        const QJsonArray links{"https://gitee.com/a", "http://example.invalid/pkg",
            "https://github.com/b", "https://GITHUB.com/b", "file:///example",
            "https://user:pass@example.invalid/file", "https://example.invalid/c"};
        QJsonObject info{{"version", "v2.0.0-rc10"}, {"url", links}, {"url_linux", links},
            {"url_mac", "https://example.invalid/m"}, {"size", 20}, {"size_linux", "22"},
            {"sha256_linux", QString(64, 'F')}, {"sha256", "bad"}};
        const auto win = manifest(info, "v2.0-rc2", Platform::Windows);
        QCOMPARE(win.urls.size(), 3);
        QVERIFY(win.newer);
        QCOMPARE(win.urls.first().host(), "gitee.com");
        QVERIFY(win.digest.isEmpty());
        const auto linuxItem = manifest(info, "2.0.0", Platform::Linux);
        QVERIFY(!linuxItem.newer);
        QCOMPARE(linuxItem.urls.first().host(), "github.com");
        QCOMPARE(linuxItem.urls.last().host(), "gitee.com");
        QCOMPARE(linuxItem.digest, QByteArray(64, 'f'));
        QCOMPARE(linuxItem.size, 22);
        const auto mac = manifest(info, "1.0.0", Platform::Mac);
        QCOMPARE(mac.size, 0);
        QCOMPARE(mac.urls.size(), 1);
        info["version"] = "2.0.0.0";
        QVERIFY(!manifest(info, "v2.0", Platform::Windows).newer);
        QVERIFY(manifest(info, "2.0-rc1", Platform::Windows).newer);
        info["version"] = "not-a-version";
        QVERIFY(manifest(info, "1", Platform::Windows).version.isEmpty());
    }

    /**
     * check() - 内存模拟第一源失败、第二源成功、超长清单及取消
     */
    void check()
    {
        MemoryNetwork network;
        Updater task(nullptr, &network);
        QSignalSpy result(&task, &Updater::checked);
        network.payloads = {"bad json", R"({"version":"2.0.2","notes":"离线"})"};
        task.check("2.0.0");
        QTRY_COMPARE(result.size(), 1);
        QCOMPARE(network.requested.size(), 2);
        QCOMPARE(network.requested.at(0).host(), "gitee.com");
        QCOMPARE(network.requested.at(1).host(), "raw.githubusercontent.com");
        const auto info = result.takeFirst().first().value<Release>();
        QVERIFY(info.newer);
        QCOMPARE(info.notes, "离线");
        network.payloads = {R"({"version":"2.0.0"})", R"({"version":"3.0.1"})"};
        task.check("3.0.0");
        QTRY_COMPARE(result.size(), 1);
        QCOMPARE(result.takeFirst().first().value<Release>().version, "3.0.1");
        network.payloads = {R"({"version":"3.0.0"})", QByteArray()};
        task.check("3.0.0");
        QTRY_COMPARE(result.size(), 1);
        QCOMPARE(result.takeFirst().first().value<Release>().version, "3.0.0");
        network.payloads = {QByteArray((1 << 20) + 1, 'a'), QByteArray()};
        task.check("2.0.0");
        QTRY_COMPARE(result.size(), 1);
        QCOMPARE(result.takeFirst().last().toString(), "404");
        task.check("2.0.0");
        task.cancel();
        QTest::qWait(15);
        QCOMPARE(result.size(), 0);
    }

    /**
     * download() - 多源重试、摘要、大小、文件头、完整性缺失及中途取消
     */
    void download()
    {
        QTemporaryDir dir;
        const auto path = dir.filePath("sample.data");
        MemoryNetwork network;
        Updater task(nullptr, &network);
        QSignalSpy result(&task, &Updater::downloaded);
        const auto payload = "MZ" + QByteArray(128, 'x');
        Release r;
        r.urls = {QUrl("https://example.invalid/a"), QUrl("https://example.invalid/b")};
        r.digest = sha(payload);
        r.size = payload.size();
        network.payloads = {QByteArray(), payload};
        task.download(r, path);
        QTRY_COMPARE(result.size(), 1);
        QCOMPARE(result.takeFirst().first().toString(), path);
        QCOMPARE(contents(path), payload);
        r.urls.removeLast();
        auto fail = [&](const QByteArray &block, const QString &error) {
            network.payloads = {block};
            task.download(r, path);
            QTRY_COMPARE(result.size(), 1);
            QCOMPARE(result.takeFirst().last().toString(), error);
            QCOMPARE(contents(path), payload);
        };
        fail(payload + "x", "updater_bad_size");
        fail(payload.left(4), "updater_bad_size");
        fail("MZ" + QByteArray(128, 'a'), "updater_bad_hash");
        const auto html = QByteArray(payload.size(), '<');
        r.digest = sha(html);
        fail(html, "updater_bad_installer");
        r.platform = Platform::Mac;
        fail(html, "updater_bad_installer");
        const auto dmg = QByteArray(256 * 1024 - 2, 'x') + "koly" + QByteArray(508, '\0');
        r.digest = sha(dmg);
        r.size = dmg.size();
        const auto macPath = dir.filePath("test.dmg");
        network.payloads = {dmg};
        task.download(r, macPath);
        QTRY_COMPARE(result.size(), 1);
        QCOMPARE(result.takeFirst().first().toString(), macPath);
        QCOMPARE(contents(macPath), dmg);
        QVERIFY(QFile::remove(macPath));
        r.platform = Platform::Windows;
        r.size = 0;
        fail(payload, "updater_unverified");
        r.size = payload.size();
        r.digest.clear();
        fail(payload, "updater_unverified");
        r.digest = sha(payload);
        r.urls = {QUrl("http://example.invalid/unsafe")};
        fail(payload, "updater_bad_url");
        r.urls = {QUrl("https://example.invalid/c")};
        network.payloads = {payload};
        connect(&task, &Updater::progress, &task, &Updater::cancel);
        task.download(r, path);
        QTest::qWait(50);
        QCOMPARE(result.size(), 0);
        QCOMPARE(contents(path), payload);
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden).size(), 1);
    }
};

QTEST_MAIN(UpdateToolsTest)
#include "update_tools_test.moc"
