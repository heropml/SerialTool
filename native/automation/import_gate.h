/*
 * import_gate.h - 导入设置时独立授权每类可执行内容。
 */
#pragma once
#include <QVariantMap>
#include <functional>

class QWidget;

namespace Automation {
enum class Decision { Keep, Strip, Cancel };
using Ask = std::function<Decision(const QString &, int)>;

/**
 * readOptions() - 读取原版配置或工程中的设置字典
 * @path: JSON 文件路径或内置示例资源名
 * @values: 成功时写入设置，失败不改变
 *
 * Return: 成功为空串，失败为可显示的错误。
 */
QString readOptions(const QString &path, QVariantMap &values);

/**
 * authorize() - 检查工程、配置或 INI 副本中的三类可执行内容
 * @values: 平铺的配置，成功后改为授权结果，取消时原样保留
 * @ask: 同步传入翻译键前缀和非空项数，无回调时拒绝保留
 *
 * Return: 完成检查返回真，用户取消整个导入返回假。
 */
bool authorize(QVariantMap &values, const Ask &ask);

/**
 * confirmImport() - 分别询问是否保留触发动作、应答脚本和控制台脚本
 * @parent: 窗口所有者，启动时可为空
 * @values: 将写入副本的配置字典
 *
 * Return: 用户未取消导入为真，选择否时仅剥离对应内容。
 */
bool confirmImport(QWidget *parent, QVariantMap &values);
}
