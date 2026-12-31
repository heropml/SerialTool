/*
 * delete_dialog.h - 脚本和触发规则共用的删除确认框。
 * 仅在 GUI 线程同步询问，不保留调用方传入的对象。
 */
#pragma once

#include <QString>

class QWidget;

/**
 * confirmDeletion() - 在当前主题下确认删除，默认焦点为取消
 * @parent: 发起操作的窗口，须在询问期间保持有效
 * @title: 卡片内的本地化标题
 * @body: 含待删除条目名称的纯文本
 * @action: 删除按钮的本地化文案
 *
 * Context: GUI 线程，进入嵌套事件循环直至用户关闭弹窗。
 * Return: 仅在用户明确确认删除时返回真。
 */
bool confirmDeletion(QWidget *parent, const QString &title, const QString &body, const QString &action);
