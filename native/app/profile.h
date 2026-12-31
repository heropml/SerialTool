/*
 * profile.h - CommTool的进程级配置槽位。
 *
 * 保持锁对象至 QSettings 完成最后一次同步。
 */
#pragma once
#include <QLockFile>
#include <QVariantMap>
#include <functional>
#include <memory>

/**
 * struct Profile - 当前进程独占的配置
 * @slot: 从 1 开始的槽位号，0 表示尚未取得锁
 * @path: 选中的 INI 路径
 * @lock: 所属窗口的独占锁，与 QSettings 的内部锁分开
 * @geometry: 切换配置时移交的窗口位置、尺寸和状态，首次启动为空
 */
struct Profile {
    int slot = 0;
    QString path;
    std::unique_ptr<QLockFile> lock;
    QByteArray geometry;
};

/**
 * acquireProfile() - 优先取得指定窗口，忙时按顺序选择其他空闲项
 * @directory: 配置根目录
 * @preferred: 1 至 8，其他值表示自动选择
 *
 * Return: 含锁的配置对象；无法创建目录或已全满时槽位为 0。
 */
Profile acquireProfile(const QString &directory, int preferred);

/**
 * profilePath() - 构造指定配置的文件路径，不新建文件或申请锁
 * @directory: 当前窗口的配置目录
 * @number: 主配置为 1，编号配置为 2 至 8
 *
 * Return: 配置文件路径，编号越界时为空。
 */
QString profilePath(const QString &directory, int number);

/**
 * lockProfile() - 只申请指定配置，不在冲突时回退到其他编号
 * @directory: 已存在的配置根目录
 * @number: 槽位号 1 至 8
 *
 * Return: 持有排他锁的槽位，失败时槽位为零。
 */
Profile lockProfile(const QString &directory, int number);

/**
 * migrateProfiles() - 首次启动时从旧目录按槽位复制八份配置
 * @destination: 新版专用目录，已存在时保留其中全部内容
 * @sources: 按优先级从高到低排列的旧配置目录
 * @approve: 同步审核待写入的配置，返回假表示取消整批导入
 * @legacyPrimary: 所有目录都缺少主配置时可用的旧版单文件路径，空串表示无
 *
 * Context: 在 GUI 线程创建首个窗口之前调用，可能等待锁或显示授权对话框。
 * Return: 成功返回空串，取消返回 cancel，其他错误返回启动提示键。
 */
QString migrateProfiles(const QString &destination, const QStringList &sources,
                        const std::function<bool(QVariantMap &)> &approve,
                        const QString &legacyPrimary = {});
