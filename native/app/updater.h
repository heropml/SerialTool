/*
 * updater.h - 正式版清单、平台选择和有界校验下载。
 *
 * 仅下载用户确认的文件，启动新版安装程序由界面层另行确认。
 */
#pragma once
#include <QCryptographicHash>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QSaveFile>
#include <QTimer>

namespace Updates {
enum class Platform { Windows, Mac, Linux };

/**
 * struct Release - 当前平台对应的清单项
 * @version: 清单版本，非法时为空
 * @notes: 更新说明原文，显示时按纯文本处理
 * @urls: 有效的 HTTPS 候选链接，按尝试顺序排列
 * @digest: 规范化的小写 SHA-256 十六进制文本，非法时为空
 * @size: 预期文件大小，字节，缺失或无效为零
 * @newer: 清单版本高于当前版本时为真
 * @platform: 此项所对应的平台
 */
struct Release {
    QString version, notes;
    QList<QUrl> urls;
    QByteArray digest;
    qint64 size = 0;
    bool newer = false;
    Platform platform = Platform::Windows;
};

/**
 * platform() - 取得编译目标对应的下载平台
 *
 * Return: Windows、Mac 或 Linux。
 */
Platform platform();

/**
 * manifest() - 按清单中各平台既有字段选择候选链接并比较版本
 * @object: 已解码的清单
 * @local: 本机版本，允许 v 前缀及预发布后缀
 * @target: 当前需要的安装包平台
 *
 * Return: 对应平台的发布信息，版本无效时返回空项。
 */
Release manifest(const QJsonObject &object, const QString &local, Platform target);

/**
 * offline() - 判断当前窗口是否处于禁止联网的模拟或测试模式
 *
 * Return: 不允许发送真实网络请求时为真。
 */
bool offline();

class Updater final : public QObject {
    Q_OBJECT
public:
    /**
     * Updater() - 初始化独立的清单或下载请求
     * @parent: 持有本对象的窗口控制器
     * @substitute: 仅供测试的本地网络替身，非空时应比本对象存活更久
     */
    explicit Updater(QObject *parent = nullptr, QNetworkAccessManager *substitute = nullptr);

    /**
     * ~Updater() - 退出时取消未完成请求和临时文件
     */
    ~Updater() override;

    /**
     * check() - 优先使用完整新版，首站滞后或字段缺失时核对备站清单
     * @version: 当前程序版本
     */
    void check(const QString &version);

    /**
     * download() - 下载用户选择的安装包，通过校验后原子提交文件
     * @release: 选中平台的发布信息，包括大小和 SHA-256
     * @path: 经用户确认的本地保存位置
     */
    void download(const Release &release, const QString &path);

    /**
     * cancel() - 取消本次请求，丢弃未完成的写入且不发出完成信号
     */
    void cancel();

signals:
    /**
     * checked() - 完成本次版本检查
     * @release: 成功时为合法的清单项
     * @error: 失败时为错误键或系统消息，成功为空
     */
    void checked(Updates::Release release, QString error);

    /**
     * progress() - 已经写入临时文件的下载进度
     * @received: 已接收字节
     * @total: 清单指定的文件字节数
     */
    void progress(qint64 received, qint64 total);

    /**
     * downloaded() - 成功提交文件或所有来源失败
     * @path: 已校验文件的路径，失败时为空
     * @error: 错误键或系统消息，成功时为空
     */
    void downloaded(QString path, QString error);

private:
    void next(const QString &error);
    void discard();
    QString consume();
    void complete();

    QNetworkAccessManager *network_;
    bool substitute_;
    QNetworkReply *reply_ = nullptr;
    QTimer timeout_;
    QString local_, path_;
    Release release_, fallback_;
    QList<QUrl> sources_;
    QByteArray data_, trailer_;
    QCryptographicHash hash_{QCryptographicHash::Sha256};
    QSaveFile output_;
    qint64 received_ = 0;
};
}
Q_DECLARE_METATYPE(Updates::Release)
