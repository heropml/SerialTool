/*
 * profile.cpp - 在独立目录内按原顺序分配八个窗口槽位。
 */
#include "app/profile.h"
#include <QDir>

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
