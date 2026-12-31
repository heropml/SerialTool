/*
 * ui_state.h - 在隔离测试截图时记录当前界面的按钮、选项和可编辑状态。
 *
 * 仅记录控件文案与状态，不读取输入框的内容或用户配置。
 */
#pragma once
#include <QAbstractButton>
#include <QComboBox>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPixmap>

/**
 * captureUiState() - 一并保存截图和该界面实际可见的控件清单
 * @root: 已显示的测试窗口，调用期间由测试夹具持有
 * @path: 测试目录中的 PNG 路径，清单在文件名后附加 .json
 *
 * Context: GUI 线程，测试必须使用临时配置。
 * Return: 截图及清单均已写入时为真。
 */
inline bool captureUiState(QWidget *root, const QString &path)
{
    if (!root->grab().save(path))
        return false;
    QJsonArray items;
    for (auto *widget : root->findChildren<QWidget *>()) {
        if (!widget->isVisible() || widget->window() != root->window())
            continue;
        QJsonObject item;
        if (auto *b = qobject_cast<QAbstractButton *>(widget)) {
            item = {{"kind", "button"}, {"text", b->text()}, {"checked", b->isChecked()}};
        } else if (auto *c = qobject_cast<QComboBox *>(widget)) {
            QJsonArray options;
            for (int i = 0; i < c->count(); ++i)
                options.append(c->itemText(i));
            item = {{"kind", "combo"}, {"text", c->currentText()}, {"count", c->count()},
                    {"editable", c->isEditable()}, {"options", options}};
        } else if (auto *e = qobject_cast<QLineEdit *>(widget)) {
            if (qobject_cast<QComboBox *>(e->parentWidget()))
                continue;
            item = {{"kind", "edit"}, {"readonly", e->isReadOnly()}};
        } else {
            continue;
        }
        const auto pt = widget->mapTo(root, widget->rect().center());
        item["x"] = pt.x();
        item["y"] = pt.y();
        item["enabled"] = widget->isEnabled();
        item["name"] = widget->objectName();
        items.append(item);
    }
    QFile out(path + ".json");
    const auto bytes = QJsonDocument(items).toJson(QJsonDocument::Compact);
    return out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size() && out.flush();
}
