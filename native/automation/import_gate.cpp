/*
 * import_gate.cpp - 统一解析 JSON 字符串和数组，确认以前不写配置。
 */
#include "automation/import_gate.h"
#include "ui/resources.h"
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMessageBox>
#include <QPushButton>

namespace Automation {
QString readOptions(const QString &path, QVariantMap &values)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return file.errorString();
    if (file.size() > (16 << 20))
        return "File exceeds 16 MiB";
    QJsonParseError error;
    const auto bytes = file.read((16 << 20) + 1);
    if (file.error() != QFileDevice::NoError)
        return file.errorString();
    if (bytes.size() > (16 << 20))
        return "File exceeds 16 MiB";
    const auto json = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError)
        return error.errorString();
    const auto root = json.object();
    if (root.contains("settings") && !root.value("settings").isObject())
        return "Invalid CommTool settings";
    auto object = root.contains("settings") ? root.value("settings").toObject() : root;
    const auto automation = root["resources"]["automation"].toObject();
    if (automation.contains("scripts"))
        object["script_lib"] = automation.value("scripts");
    if (automation.contains("sequences"))
        object["sequence_rules"] = automation.value("sequences");
    if (object.isEmpty())
        return "Invalid CommTool settings";
    values = object.toVariantMap();
    return {};
}

bool authorize(QVariantMap &values, const Ask &ask)
{
    auto copy = values;
    for (const QString key : {"autoreply_rules", "script_lib", "triggers"}) {
        if (!copy.contains(key))
            continue;
        const auto raw = copy.value(key);
        const auto doc = raw.typeId() == QMetaType::QVariantList ? QJsonDocument::fromVariant(raw)
            : QJsonDocument::fromJson(raw.toString().toUtf8());
        if (!doc.isArray()) {
            copy.remove(key);
            continue;
        }
        const bool trigger = key == "triggers", library = key == "script_lib";
        const auto fields = trigger ? QStringList{"webhook_url","run_cmd"}
                                    : QStringList{library ? "code" : "script"};
        auto rows = doc.array();
        int count = 0;
        for (const auto &row : std::as_const(rows))
            for (const auto &field : fields)
                if (!row[field].toVariant().toString().trimmed().isEmpty()) {
                    ++count;
                    break;
                }
        const auto prefix = trigger ? "trg" : library ? "sc" : "ar_script";
        const auto choice = count && ask ? ask(prefix, count) : Decision::Strip;
        if (choice == Decision::Cancel)
            return false;
        if (library && count && choice == Decision::Strip) {
            copy.remove(key);
            copy.remove("script_active");
            continue;
        }
        for (int i = 0; i < rows.size(); ++i) {
            if (!rows.at(i).isObject())
                continue;
            auto row = rows.at(i).toObject();
            if (choice == Decision::Strip && count) {
                for (const auto &field : fields)
                    row.remove(field);
                if (trigger)
                    for (const auto field : {"webhook", "webhook_allow_insecure", "run_cmd_on"})
                        row.remove(field);
            } else if (trigger && choice == Decision::Keep && !row.contains("webhook_allow_insecure")
                       && !row.value("webhook_url").toString().trimmed().isEmpty()) {
                row["webhook_allow_insecure"] = true;
            }
            rows[i] = row;
        }
        copy[key] = QString::fromUtf8(QJsonDocument(rows).toJson(QJsonDocument::Compact));
    }
    values = copy;
    return true;
}

bool confirmImport(QWidget *parent, QVariantMap &values)
{
    return authorize(values, [parent](const QString &prefix, int n) {
        QMessageBox box(QMessageBox::Warning, trKey(prefix + "_import_title"),
                        trKey(prefix + "_import_warn").replace("{n}", QString::number(n)),
                        QMessageBox::NoButton, parent);
        box.setTextFormat(Qt::PlainText);
        auto *keep = box.addButton(uiLanguage() == "en" ? "Yes" : "是", QMessageBox::YesRole);
        auto *strip = box.addButton(uiLanguage() == "en" ? "No" : "否", QMessageBox::NoRole);
        box.addButton(trKey("cancel"), QMessageBox::RejectRole);
        box.setDefaultButton(strip);
        box.exec();
        return box.clickedButton() == keep ? Decision::Keep :
               box.clickedButton() == strip ? Decision::Strip : Decision::Cancel;
    });
}
}
