/*
 * profile.cpp - 在独立目录内按原顺序分配八个窗口槽位。
 */
#include "app/profile.h"
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QTemporaryDir>

Profile acquireProfile(const QString &directory, int preferred)
{
    QDir root(directory);
    if (!root.mkpath("."))
        return {};
    QList<int> order{1, 2, 3, 4, 5, 6, 7, 8};
    if (order.removeOne(preferred))
        order.prepend(preferred);
    for (int i : order) {
        auto slot = lockProfile(directory, i);
        if (slot.slot)
            return slot;
    }
    return {};
}

QString profilePath(const QString &directory, int number)
{
    if (number < 1 || number > 8)
        return {};
    const auto name = number == 1 ? QString("settings.ini") : QString("settings-%1.ini").arg(number);
    return QDir(directory).filePath(name);
}

Profile lockProfile(const QString &directory, int number)
{
    const auto path = profilePath(directory, number);
    if (path.isEmpty())
        return {};
    auto lock = std::make_unique<QLockFile>(path + ".mwlock");
    lock->setStaleLockTime(0);
    if (!lock->tryLock(0))
        return {};
    return {number, path, std::move(lock), {}};
}

QString migrateProfiles(const QString &destination, const QStringList &sources,
                        const std::function<bool(QVariantMap &)> &approve,
                        const QString &legacyPrimary)
{
    const QString failed = "startup_migration_failed";
    if (QFileInfo(destination).isDir())
        return {};
    const auto parent = QFileInfo(destination).absolutePath();
    if (!QDir().mkpath(parent))
        return failed;
    QLockFile lock(destination + ".migration.lock");
    lock.setStaleLockTime(0);
    if (!lock.tryLock(5000))
        return failed;
    if (QFileInfo(destination).isDir())
        return {};
    QTemporaryDir stage(parent + "/.migration-XXXXXX");
    if (!stage.isValid())
        return failed;
    for (int i = 1; i <= 8; ++i) {
        QStringList candidates;
        for (const auto &root : sources)
            if (!root.isEmpty())
                candidates << profilePath(root, i);
        if (i == 1 && !legacyPrimary.isEmpty())
            candidates << legacyPrimary;
        for (const auto &path : candidates) {
            const QFileInfo info(path);
            if (!info.exists())
                continue;
            if (!info.isFile() || !info.isReadable() || info.size() > (16 << 20))
                return failed;
            QSettings source(path, QSettings::IniFormat);
            QVariantMap values;
            for (const auto &key : source.allKeys())
                values.insert(key, source.value(key));
            if (source.status() != QSettings::NoError)
                return failed;
            if (values.isEmpty())
                break;
            if (!approve || !approve(values))
                return "cancel";
            QSettings output(profilePath(stage.path(), i), QSettings::IniFormat);
            for (auto it = values.cbegin(); it != values.cend(); ++it)
                output.setValue(it.key(), it.value());
            output.sync();
            if (output.status() != QSettings::NoError)
                return failed;
            break;
        }
    }
    /* 同卷目录一次改名，关闭、取消或坏配置均不会留下半批文件。 */
    if (!QDir().rename(stage.path(), destination))
        return failed;
    stage.setAutoRemove(false);
    return {};
}
