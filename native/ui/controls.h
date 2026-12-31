/*
 * controls.h - 沿用原版样式选择器与语言键构造工作台控件。
 */
#pragma once
#include "ui/resources.h"
#include <QComboBox>
#include <QLabel>
#include <QPushButton>

/**
 * textLabel() - 构造可随语言切换的文字
 * @key: 原版语言键
 * @name: 样式表控件名
 *
 * Return: 新标签，调用方负责放入布局。
 */
inline QLabel *textLabel(const QString &key, const QString &name)
{
    auto *label = new QLabel(trKey(key));
    label->setObjectName(name);
    label->setProperty("ui_key", key);
    return label;
}

/**
 * command() - 创建绑定文案的按钮
 * @key: 原版语言键
 * @name: 样式表控件名
 *
 * Return: 新按钮，调用方负责加入布局。
 */
inline QPushButton *command(const QString &key, const QString &name = "GhostBtn")
{
    auto *button = new QPushButton(trKey(key));
    button->setObjectName(name);
    button->setProperty("ui_key", key);
    button->setCursor(Qt::PointingHandCursor);
    return button;
}

/**
 * selectValue() - 以稳定标识选择下拉项
 * @box: 已填充的选择框
 * @value: 目标标识，不存在时选择第一项
 */
inline void selectValue(QComboBox *box, const QVariant &value)
{
    box->setCurrentIndex(qMax(0, box->findData(value)));
}
