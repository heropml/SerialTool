/*
 * dashboard.cpp - 量程计算及非执行式操作面板配置读写
 */
#include "record/dashboard.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <cmath>

namespace Dashboard {
namespace {
const QStringList keys{"dash_mode", "dash_sep", "dash_regex", "dash_header", "dash_fields",
                       "dash_widget", "dash_thresholds"};

/**
 * activePanel() - 按持久标识查找活动面板
 * @settings: 所属窗口配置
 * @panels: 从 operator_panels 读取的资源列表
 *
 * Return: 零基下标，未指定或失效时返回 -1。
 */
int activePanel(QSettings &settings, const QJsonArray &panels)
{
    const auto id = settings.value("operator_panel_active", "dashboard-main").toString();
    if (!id.isEmpty())
        for (int i = 0; i < panels.size(); ++i)
            if (panels.at(i)["id"].toString() == id)
                return i;
    return -1;
}
}

double Range::ratio(double value) const
{
    if (!std::isfinite(value))
        return 0;
    double l = low.value_or(0), h = high.value_or(100);
    if (!low && high)
        l = h - (h ? std::abs(h) : 1.);
    if (!high && low)
        h = l + (l ? std::abs(l) : 1.);
    if (!std::isfinite(l) || !std::isfinite(h) || l == h)
        return value <= l ? 0. : 1.;
    return qBound(0., (value - l) / (h - l), 1.);
}

bool Range::alarm(double value) const
{
    return (low && value < *low) || (high && value > *high);
}

QHash<QString, Range> thresholds(const QString &text)
{
    QHash<QString, Range> result;
    for (const auto &token : text.split(',')) {
        const auto parts = token.split(':');
        const auto name = parts.value(0).trimmed();
        if (name.isEmpty())
            continue;
        const auto bounds = parts.value(1).split('~');
        Range range;
        if (bounds.size() == 2) {
            for (int i = 0; i < 2; ++i) {
                if (bounds.at(i).trimmed().isEmpty())
                    continue;
                bool ok;
                const double value = bounds.at(i).toDouble(&ok);
                if (!ok || !std::isfinite(value)) {
                    range = {};
                    break;
                }
                (i ? range.high : range.low) = value;
            }
        }
        range.unit = parts.value(2).trimmed();
        result.insert(name, range);
    }
    return result;
}

QVariantMap read(QSettings &settings)
{
    const auto panels = QJsonDocument::fromJson(settings.value("operator_panels").toString().toUtf8()).array();
    const int index = activePanel(settings, panels);
    const auto active = index < 0 ? QJsonObject() : panels.at(index)["dashboard"].toObject();
    QVariantMap config;
    for (const auto &key : keys)
        config.insert(key, settings.value(key, active.value(key).toVariant()));
    return config;
}

void save(QSettings &settings, const QVariantMap &config)
{
    auto panels = QJsonDocument::fromJson(settings.value("operator_panels").toString().toUtf8()).array();
    const int index = activePanel(settings, panels);
    auto panel = index < 0 ? QJsonObject() : panels.at(index).toObject();
    auto dashboard = panel.value("dashboard").toObject();
    for (const auto &key : keys) {
        if (config.contains(key)) {
            settings.setValue(key, config.value(key));
            dashboard.insert(key, QJsonValue::fromVariant(config.value(key)));
        }
    }
    if (index >= 0) {
        panel.insert("dashboard", dashboard);
        panels.replace(index, panel);
        settings.setValue("operator_panels", QString::fromUtf8(QJsonDocument(panels).toJson(QJsonDocument::Compact)));
    }
}
}
