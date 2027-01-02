/*
 * resources.h - 当前窗口进程的语言、字体与外观资源。
 *
 * 每个配置槽位独占一个 GUI 进程。所有接口在 GUI 线程使用。
 */
#pragma once

#include <QFont>
#include <QIcon>
#include <QJsonObject>

class Appearance;

/**
 * catalog() - 读取构建时打包的翻译与工作台目录
 *
 * Return: 只读共享目录，底层数据在进程退出时释放。
 */
const QJsonObject &catalog();

/**
 * appearance() - 取得进程内的外观管理器
 *
 * Return: 由资源模块持有的引用。
 */
Appearance &appearance();

/**
 * uiLanguage() - 读取当前界面语言
 *
 * Return: zh、en 或 zh_tw。
 */
QString uiLanguage();

/**
 * setUiLanguage() - 选择语言，不支持的值回落到简体中文
 * @id: 持久化的语言标识
 */
void setUiLanguage(const QString &id);

/**
 * trKey() - 解析原版字符串，保留花括号格式参数
 * @key: 语言资源键
 *
 * Return: 已翻译文字，缺少翻译时返回键名。
 */
QString trKey(const QString &key);

/**
 * tipHtml() - 让 Qt 对长提示自动换行
 * @text: 已翻译的提示文字，可含换行或完整 HTML
 *
 * Return: 保留已有富文本，纯文本转义并换行，空串保持为空。
 */
QString tipHtml(const QString &text);

/**
 * uiColor() - 查询当前皮肤的有效色值
 * @key: 原版配色角色
 *
 * Return: 用于样式表或 QColor 的字符串。
 */
QString uiColor(const QString &key);

/**
 * isGlass() - 查询当前是否选中玻璃皮肤
 *
 * Return: 使用玻璃绘制时为真。
 */
bool isGlass();

/**
 * actionIcon() - 取得主操作图标
 * @name: power、send 或 refresh
 *
 * Return: 当前皮肤对应图标，经典配色下可为空。
 */
QIcon actionIcon(const QString &name);

/**
 * uiFont() - 创建跨平台界面字体
 * @pt: 字号，单位为磅
 * @bold: 是否采用半粗体
 *
 * Return: 可直接设置到部件的字体。
 */
QFont uiFont(int pt, bool bold = false);

/**
 * monoFont() - 创建跨平台等宽字体
 * @pt: 字号，单位为磅
 *
 * Return: 用于收发正文的字体。
 */
QFont monoFont(int pt);

/** 将工具窗口内嵌样式的字体映射到当前平台。 */
QString toolStyle(QString style);
