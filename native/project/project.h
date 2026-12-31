/*
 * project.h - CommTool 配置白名单与工程文件读写。
 * 本模块只处理数据，调用方须在应用前完成可执行资源的授权。
 */
#pragma once

#include <QVariantMap>

namespace Project {
/**
 * keys() - 取得编译时从原版配置生成的键集合
 * @personal: 为真时包含本机六项偏好
 *
 * Return: 可导出键，顺序与原版一致。
 */
QStringList keys(bool personal = false);

/**
 * filtered() - 过滤未知字段并将容器转为 INI 兼容字符串
 * @values: 借用的原始设置
 * @personal: 是否保留个人偏好
 *
 * Return: 可写入配置文件的独立副本。
 */
QVariantMap filtered(const QVariantMap &values, bool personal = false);

/**
 * invalidCollection() - 校验导入工程和配置中的列表结构
 * @values: 经 filtered() 转为 INI 字符串形式的设置
 *
 * Return: 首个无效字段名，列表结构均可识别时返回空串。
 */
QString invalidCollection(const QVariantMap &values);

/**
 * load() - 校验 v1 或 v2 文件并按资源优先规则合并设置
 * @path: 本地文件或 Qt 资源路径
 * @values: 成功时写入合并结果，仍需交给授权门控
 * @name: 成功时写入工程名
 * @meta: 成功时写入元数据
 *
 * Return: 空串表示成功，否则为文件或格式错误说明。
 */
QString load(const QString &path, QVariantMap &values, QString &name, QVariantMap &meta);

/**
 * save() - 同目录原子写入 v2 工程和结构化资源
 * @path: 用户选定的本地文件
 * @values: 当前会话的设置快照
 * @name: 工程名
 * @meta: 设备、模板及视图等元数据
 *
 * Return: 空串表示成功，大小超限或落盘失败返回错误说明。
 */
QString save(const QString &path, const QVariantMap &values, const QString &name, const QVariantMap &meta);
}
