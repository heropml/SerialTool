/*
 * project.cpp - 在 CommTool 工程资源和 QSettings 平铺配置间双向转换。
 */
#include "project/project.h"
#include "ui/resources.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

namespace Project {
namespace {
constexpr qsizetype maxBytes = 16 << 20;
/* 资源组、组内字段和旧版配置键。 */
const QStringList collections[] = {
    {"device", "registers", "device_registers"}, {"device", "plot_tags", "device_plot_tags"},
    {"device", "dash_tags", "device_dash_tags"}, {"send", "snippets", "snippets"},
    {"send", "groups", "multi_send_groups"}, {"send", "frame_templates", "frame_templates"},
    {"connection", "presets", "connection_presets"}, {"automation", "sequences", "sequence_rules"},
    {"automation", "scripts", "script_lib"}, {"operator_panels", "items", "operator_panels"}
};
}

QStringList keys(bool personal)
{
    static const auto all = catalog()["keys"].toVariant().toStringList();
    static const auto local = catalog()["personal"].toVariant().toStringList();
    auto result = all;
    if (!personal)
        for (const auto &key : local)
            result.removeAll(key);
    return result;
}

QVariantMap filtered(const QVariantMap &values, bool personal)
{
    QVariantMap result;
    for (const auto &key : keys(personal)) {
        const auto it = values.constFind(key);
        if (it == values.constEnd() || it->isNull())
            continue;
        const auto json = QJsonDocument::fromVariant(*it);
        result[key] = json.isNull() ? *it : QVariant(QString::fromUtf8(json.toJson(QJsonDocument::Compact)));
    }
    return result;
}

QString invalidCollection(const QVariantMap &values)
{
    for (const QString key : {"device_registers", "device_plot_tags", "device_dash_tags", "connection_presets",
                              "keyword_groups", "snippets", "sequence_rules", "script_lib", "triggers",
                              "autoreply_rules", "multi_send_groups", "modbus_master", "modbus_master_views",
                              "frame_templates", "frame_builder_fields"}) {
        const auto raw = values.value(key).toString().trimmed();
        if (raw.isEmpty())
            continue;
        const auto doc = QJsonDocument::fromJson(raw.toUtf8());
        if (!doc.isArray())
            return key;
        const bool strings = key == "device_plot_tags" || key == "device_dash_tags" || key == "modbus_master_views";
        for (const auto &entry : doc.array()) {
            if (strings) {
                if (!entry.isString())
                    return key;
            } else if (key == "frame_builder_fields") {
                if (!entry.isArray() || entry.toArray().size() < 3)
                    return key;
            } else if (!entry.isObject()) {
                return key;
            } else if (key == "multi_send_groups" || key == "frame_templates") {
                const bool group = key == "multi_send_groups";
                const auto rows = entry.toObject().value(group ? "items" : "fields");
                if (!rows.isArray())
                    return key;
                for (const auto &row : rows.toArray())
                    if (group ? !row.isObject() : !row.isArray() || row.toArray().size() < 3)
                        return key;
            }
        }
    }
    return {};
}

QString load(const QString &path, QVariantMap &values, QString &name, QVariantMap &meta)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return file.errorString();
    const auto data = file.read(maxBytes + 1);
    if (data.size() > maxBytes)
        return "Project exceeds 16 MiB";
    QJsonParseError error;
    const auto root = QJsonDocument::fromJson(data, &error).object();
    if (error.error)
        return error.errorString();
    const int version = root["format_version"].toInt();
    if (root["format"] != "commtool-project" || (version != 1 && version != 2)
        || !root["settings"].isObject() || (root.contains("metadata") && !root["metadata"].isObject())
        || (version == 2 && root.contains("resources") && !root["resources"].isObject()))
        return "Invalid CommTool project or unsupported version";
    auto dataMap = root["settings"].toObject();
    const auto resources = root["resources"].toObject();
    for (const auto &spec : collections) {
        const auto container = resources[spec[0]].toObject();
        if (container.contains(spec[1])) {
            if (!container.value(spec[1]).isArray())
                return "Invalid project resource " + spec[2];
            dataMap[spec[2]] = container.value(spec[1]);
        }
    }
    for (const QString group : {"dashboard", "plot"}) {
        const auto item = resources[group].toObject();
        for (const auto &key : catalog()[group].toArray())
            if (item.contains(key.toString()))
                dataMap[key.toString()] = item.value(key.toString());
    }
    if (resources["send"].toObject().contains("frame_template_active"))
        dataMap["frame_template_active"] = resources["send"]["frame_template_active"];
    if (resources["operator_panels"].toObject().contains("active"))
        dataMap["operator_panel_active"] = resources["operator_panels"]["active"];
    const auto incoming = filtered(dataMap.toVariantMap());
    const auto invalid = invalidCollection(incoming);
    if (!invalid.isEmpty())
        return "Invalid project setting " + invalid;
    name = root["name"].toString();
    if (name.isEmpty())
        name = QFileInfo(path).completeBaseName();
    meta = root["metadata"].toObject().toVariantMap();
    values = incoming;
    return {};
}

QString save(const QString &path, const QVariantMap &values, const QString &name, const QVariantMap &meta)
{
    const auto config = filtered(values);
    const auto invalid = invalidCollection(config);
    if (!invalid.isEmpty())
        return "Invalid project setting " + invalid;
    QVariantMap resources;
    for (const auto &spec : collections) {
        auto group = resources.value(spec[0]).toMap();
        group[spec[1]] = QJsonDocument::fromJson(config.value(spec[2]).toByteArray()).array().toVariantList();
        resources[spec[0]] = group;
    }
    for (const QString group : {"dashboard", "plot"}) {
        QVariantMap item;
        for (const auto &key : catalog()[group].toArray())
            if (config.contains(key.toString()))
                item[key.toString()] = config.value(key.toString());
        resources[group] = item;
    }
    auto send = resources.value("send").toMap();
    send["frame_template_active"] = config.value("frame_template_active", "");
    resources["send"] = send;
    auto panels = resources.value("operator_panels").toMap().value("items").toList();
    if (panels.isEmpty() && !resources.value("dashboard").toMap().isEmpty())
        panels << QVariantMap{{"id", "dashboard-main"}, {"name", "Main panel"},
                              {"dashboard", resources.value("dashboard")}, {"actions", QVariantList{}}};
    resources["operator_panels"] = QVariantMap{{"items", panels},
        {"active", config.value("operator_panel_active", panels.isEmpty() ? "" : "dashboard-main")}};
    const auto bytes = QJsonDocument::fromVariant(QVariantMap{{"format", "commtool-project"},
        {"format_version", 2}, {"app_version", catalog()["version"].toString()},
        {"name", name}, {"metadata", meta}, {"settings", config}, {"resources", resources}}).toJson();
    if (bytes.size() > maxBytes)
        return "Project exceeds 16 MiB";
    const auto dir = QFileInfo(path).absoluteDir();
    if (!dir.mkpath("."))
        return dir.path();
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return file.errorString();
    return {};
}
}
