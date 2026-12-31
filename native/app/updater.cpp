/*
 * updater.cpp - 兼容旧版三平台更新清单，异步校验并保存用户选定的下载。
 *
 * 自动检查只读取清单。下载不执行安装，不接受明文重定向或无校验的文件。
 */
#include "app/updater.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QVersionNumber>
#include <algorithm>
#include <optional>
#include <tuple>

namespace Updates {
namespace {
using Version = std::tuple<QVersionNumber, bool, QString, qulonglong>;

/**
 * parse() - 按旧版规则解析主版本与预发布序号
 * @text: 版本原文
 *
 * Return: 可比较的版本元组，格式错误或数值溢出时为空。
 */
std::optional<Version> parse(const QString &text)
{
    static const QRegularExpression pattern(
        R"(^[vV]?([0-9]+(?:\.[0-9]+)*)(?:-([a-zA-Z0-9._-]+))?$)");
    static const QRegularExpression suffix(R"(^([a-zA-Z]+)([0-9]*)$)");
    const auto match = pattern.match(text.trimmed());
    if (!match.hasMatch())
        return {};
    qsizetype consumed = 0;
    auto base = QVersionNumber::fromString(match.captured(1), &consumed);
    if (consumed != match.capturedLength(1) || base.isNull())
        return {};
    auto pre = match.captured(2).toLower();
    const auto tail = suffix.match(pre);
    qulonglong n = 0;
    if (tail.hasMatch()) {
        pre = tail.captured(1);
        if (!tail.captured(2).isEmpty()) {
            bool ok = false;
            n = tail.captured(2).toULongLong(&ok);
            if (!ok)
                return {};
        }
    }
    return Version{base.normalized(), pre.isEmpty(), pre, n};
}

/**
 * secure() - 限制版本清单及下载目标的协议
 * @url: 待访问的完整地址
 *
 * Return: 有主机、无内嵌凭据且使用 HTTPS 时为真。
 */
bool secure(const QUrl &url)
{
    return url.isValid() && url.scheme() == "https" && !url.host().isEmpty() && url.userInfo().isEmpty();
}

/**
 * rank() - 为海外平台优先尝试 GitHub 的安装包
 * @url: 已校验的 HTTPS 候选地址
 *
 * Return: GitHub 为零，其他站点为一，Gitee 为二。
 */
int rank(const QUrl &url)
{
    const auto host = url.host().toLower();
    if (host == "github.com" || host.endsWith(".github.com") ||
        host == "githubusercontent.com" || host.endsWith(".githubusercontent.com"))
        return 0;
    return host == "gitee.com" || host.endsWith(".gitee.com") ? 2 : 1;
}
}

Platform platform()
{
#if defined(Q_OS_WIN)
    return Platform::Windows;
#elif defined(Q_OS_MACOS)
    return Platform::Mac;
#else
    return Platform::Linux;
#endif
}

Release manifest(const QJsonObject &object, const QString &local, Platform target)
{
    Release result;
    const auto version = object.value("version").toString().trimmed();
    const auto remote = parse(version), current = parse(local);
    if (!remote || !current)
        return {};
    result.version = version;
    result.newer = *remote > *current;
    result.platform = target;
    result.notes = object.value("notes").toString();
    const QString ext = target == Platform::Mac ? "_mac" : target == Platform::Linux ? "_linux" : "";
    const auto raw = object.value("url" + ext);
    const auto links = raw.isArray() ? raw.toArray() : QJsonArray{raw};
    QSet<QString> seen;
    for (const auto &entry : links) {
        const auto link = entry.toString().trimmed();
        const QUrl url(link, QUrl::StrictMode);
        if (secure(url) && !seen.contains(link.toLower())) {
            result.urls << url;
            seen.insert(link.toLower());
        }
    }
    if (target != Platform::Windows)
        std::stable_sort(result.urls.begin(), result.urls.end(),
                         [](const auto &a, const auto &b) { return rank(a) < rank(b); });
    const auto digest = object.value("sha256" + ext).toString().trimmed().toLower().toLatin1();
    if (digest.size() == 64 && QByteArray::fromHex(digest).toHex() == digest)
        result.digest = digest;
    const auto size = object.value("size" + ext);
    result.size = qMax<qint64>(0, size.isString() ? size.toString().toLongLong() : size.toInteger());
    return result;
}

bool offline()
{
    return qEnvironmentVariableIsSet("COMMTOOL_SIMULATE_SERIAL")
        || qEnvironmentVariableIsSet("COMMTOOL_SIMULATE_HARDWARE")
        || qEnvironmentVariableIsSet("COMMTOOL_TEST_NO_PORTS")
        || qEnvironmentVariableIsSet("COMMTOOL_CAPTURE_DIR")
        || qEnvironmentVariableIsSet("COMMTOOL_NO_UPDATE")
        || qEnvironmentVariable("QT_QPA_PLATFORM").startsWith("offscreen")
        || QCoreApplication::applicationName() != "CommTool";
}

Updater::Updater(QObject *parent, QNetworkAccessManager *substitute)
    : QObject(parent), network_(substitute), substitute_(substitute != nullptr)
{
    timeout_.setSingleShot(true);
    connect(&timeout_, &QTimer::timeout, this, [this] {
        next("updater_no_source");
    });
}

Updater::~Updater()
{
    cancel();
}

void Updater::check(const QString &version)
{
    cancel();
    local_ = version;
    sources_ = {QUrl("https://gitee.com/heropml/SerialTool/raw/CommTool/latest.json"),
                QUrl("https://raw.githubusercontent.com/heropml/SerialTool/CommTool/latest.json")};
    next("updater_no_source");
}

void Updater::download(const Release &release, const QString &path)
{
    cancel();
    if (release.size <= 0 || release.digest.size() != 64 ||
        QByteArray::fromHex(release.digest).toHex() != release.digest)
        return emit downloaded({}, "updater_unverified");
    if (path.isEmpty())
        return emit downloaded({}, "updater_cancelled");
    release_ = release;
    path_ = path;
    for (const auto &url : release.urls)
        if (secure(url))
            sources_.append(url);
    next("updater_bad_url");
}

/**
 * discard() - 断开旧响应后取消网络和半成品写入
 */
void Updater::discard()
{
    timeout_.stop();
    if (auto *reply = std::exchange(reply_, nullptr)) {
        reply->disconnect(this);
        if (reply->isRunning())
            reply->abort();
        reply->deleteLater();
    }
    if (output_.isOpen()) {
        output_.cancelWriting();
        output_.commit();
    }
    data_.clear();
    trailer_.clear();
    hash_.reset();
    received_ = 0;
}

void Updater::cancel()
{
    discard();
    sources_.clear();
    fallback_ = {};
    path_.clear();
}

/**
 * next() - 依次启用下一候选源，全部失败时才报告错误
 * @error: 上一候选的失败原因
 */
void Updater::next(const QString &error)
{
    discard();
    if (!substitute_ && offline()) {
        if (path_.isEmpty())
            emit checked({}, "updater_no_source");
        else
            emit downloaded({}, "updater_no_source");
        return;
    }
    if (sources_.isEmpty()) {
        if (path_.isEmpty() && !fallback_.version.isEmpty()) {
            const auto info = fallback_;
            fallback_ = {};
            return emit checked(info, {});
        }
        if (path_.isEmpty())
            emit checked({}, error);
        else
            emit downloaded({}, error);
        return;
    }
    if (!path_.isEmpty()) {
        output_.setFileName(path_);
        if (!output_.open(QIODevice::WriteOnly))
            return emit downloaded({}, output_.errorString());
    }
    if (!network_)
        network_ = new QNetworkAccessManager(this);
    QNetworkRequest request(sources_.takeFirst());
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setMaximumRedirectsAllowed(8);
    request.setRawHeader("User-Agent", "Mozilla/5.0 CommTool");
    request.setRawHeader("Accept-Encoding", "identity");
    if (path_.isEmpty())
        request.setRawHeader("Accept", "application/json, text/plain, */*");
    auto *reply = reply_ = network_->get(request);
    reply->setReadBufferSize(256 * 1024);
    timeout_.start(path_.isEmpty() ? 8000 : 30000);
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
        if (reply != reply_)
            return;
        const auto error = consume();
        if (!error.isEmpty())
            next(error);
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        if (reply == reply_)
            complete();
    });
}

/**
 * consume() - 流式接收有界数据，下载同步累积 SHA-256
 *
 * Return: 成功为空，超过清单上限、声明大小或写入失败时为错误。
 */
QString Updater::consume()
{
    while (reply_ && reply_->bytesAvailable() > 0) {
        const auto block = reply_->read(65536);
        if (block.isEmpty())
            return reply_->errorString();
        if (path_.isEmpty()) {
            if (data_.size() + block.size() > (1 << 20))
                return "updater_bad_size";
            data_.append(block);
        } else {
            if (block.size() > release_.size - received_)
                return "updater_bad_size";
            if (output_.write(block) != block.size())
                return output_.errorString();
            if (data_.size() < 2)
                data_.append(block.left(2 - data_.size()));
            if (release_.platform == Platform::Mac)
                trailer_ = (trailer_ + block.right(512)).right(512);
            hash_.addData(block);
            received_ += block.size();
            timeout_.start(30000);
            emit progress(received_, release_.size);
        }
    }
    return {};
}

/**
 * complete() - 校验最终状态和来源，只有大小、摘要、文件头一致才提交
 */
void Updater::complete()
{
    const auto code = reply_->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (!secure(reply_->url()))
        return next("updater_bad_url");
    if (reply_->error() != QNetworkReply::NoError || code != 200)
        return next(reply_->errorString());
    const auto error = consume();
    if (!reply_)
        return;
    if (!error.isEmpty())
        return next(error);
    if (path_.isEmpty()) {
        const auto info = manifest(QJsonDocument::fromJson(data_).object(), local_, platform());
        if (info.version.isEmpty())
            return next("updater_no_source");
        const bool complete = info.newer && info.size > 0 && !info.digest.isEmpty() && !info.urls.isEmpty();
        if (!complete && !sources_.isEmpty()) {
            fallback_ = info;
            return next("updater_no_source");
        }
        const auto selected = !complete && fallback_.newer
            && *parse(fallback_.version) >= *parse(info.version) ? fallback_ : info;
        cancel();
        return emit checked(selected, {});
    }
    if (received_ != release_.size)
        return next("updater_bad_size");
    if (hash_.result().toHex() != release_.digest)
        return next("updater_bad_hash");
    if ((release_.platform == Platform::Windows && data_ != "MZ")
        || (release_.platform == Platform::Mac && (trailer_.size() != 512 || !trailer_.startsWith("koly")))
        || (release_.platform == Platform::Linux && data_ != "#!"))
        return next("updater_bad_installer");
    if (!output_.commit())
        return next(output_.errorString());
    const auto path = path_;
    cancel();
    emit downloaded(path, {});
}
}
