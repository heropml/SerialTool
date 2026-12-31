/*
 * connection_presets.cpp - 实现连接预设快选、编辑、导入及导出。
 *
 * 管理器始终用稳定标识定位条目，最近使用排序或筛选不能改变编辑对象。
 */
#include "ui/export_target.h"
#include "ui/connection_presets.h"

#include "ui/resources.h"
#include "ui/sidebar.h"

#include <QCheckBox>
#include <QDateTime>
#include <QFileDialog>
#include <QHideEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QSettings>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>

namespace {

constexpr int maxPresets = 100;
constexpr int maxName = 200;
constexpr int maxNote = 500;

/**
 * freshId() - 为新建、复制及导入的预设分配标识
 *
 * Return: 32 位无分隔符的 UUID 文本。
 */
QString freshId()
{
    return QUuid::createUuid().toString(QUuid::Id128);
}

/**
 * limited() - 按 Unicode 码点截取前缀，与旧版字段长度限制一致
 * @text: 原始文字
 * @length: 最多保留的码点数
 *
 * Return: 不切断代理对的前缀。
 */
QString limited(const QString &text, int length)
{
    if (text.size() <= length)
        return text;
    const auto codes = text.toUcs4();
    return QString::fromUcs4(codes.constData(), qMin(qsizetype(length), codes.size()));
}

/**
 * normalize() - 转换一条预设并清理无效的标识、名称和备注
 * @raw: 含连接字段和元数据的预设
 *
 * Return: 可写回 settings.ini 或交换文件的旧版结构。
 */
QVariantMap normalize(const QVariantMap &raw)
{
    auto fields = ConnectionPresets::normalizedFields(raw);
    const auto name = limited(raw.value("name").toString(), maxName).trimmed();
    const auto id = raw.value("id").toString().trimmed().left(64);
    fields["id"] = id.isEmpty() ? freshId() : id;
    fields["name"] = name.isEmpty() ? QString("Untitled") : name;
    fields["note"] = limited(raw.value("note").toString(), maxNote);
    fields["last_used"] = raw.value("last_used").toDouble();
    return fields;
}

/**
 * summary() - 用与原版相同的协议、设备和地址格式生成摘要
 * @item: 已规范化的单条预设
 *
 * Return: 用于快速选择框、筛选和详情区的纯文本摘要。
 */
QString summary(const QVariantMap &item)
{
    const auto value = [&item](const QString &key) {
        const auto text = item.value(key).toString();
        return text.isEmpty() ? QString("?") : text;
    };
    const auto proto = value("net_proto");
    QString detail;
    if (proto == "Serial")
        detail = value("ser_port") + " @ " + value("ser_baud");
    else if (proto == "TCP Client")
        detail = value("net_remote_ip") + ":" + value("net_remote_port");
    else if (proto == "Virtual")
        detail = item.value("vconn_loopback").toBool() ? "loopback" : "sink";
    else if (proto == "BLE")
        detail = value("ble_name") == "?" ? value("ble_address") : value("ble_name");
    else if (proto == "RTT")
        detail = value("rtt_device");
    else {
        detail = value("net_local_ip") + ":" + value("net_local_port");
        if (proto == "UDP Multicast")
            detail.prepend(value("net_group_addr") + " / ");
    }
    return proto + " | " + detail;
}

/**
 * label() - 拼接快选与管理列表的显示名称
 * @item: 已规范化的单条预设
 *
 * Return: 纯文本显示名称。
 */
QString label(const QVariantMap &item)
{
    return item.value("name").toString() + " - " + summary(item);
}

/**
 * jsonItems() - 将有序预设转换为 JSON 数组
 * @items: 原始保存顺序的预设列表
 *
 * Return: 含完整预设的数组，不附带 UI 索引。
 */
QJsonArray jsonItems(const QList<QVariantMap> &items)
{
    QJsonArray array;
    for (const auto &item : items)
        array.append(QJsonObject::fromVariantMap(item));
    return array;
}

/**
 * styleSheetForDialog() - 按主窗配色生成管理器和提示框样式
 *
 * Return: 可直接设置给 QDialog 的样式表。
 */
QString styleSheetForDialog()
{
    return QString(
        "QDialog{background:%1;color:%2;}"
        "QDialog QLabel,QDialog QCheckBox{background:transparent;color:%2;font-size:12px;}"
        "QLabel#MsHint{color:%3;}"
        "QPushButton{background:%4;color:%2;border:1px solid %5;border-radius:6px;"
        "font-size:12px;padding:5px 12px;}"
        "QPushButton:hover{background:%6;}"
        "QPushButton#PlotPrimaryBtn,QPushButton#MsPrimaryBtn{background:%7;color:white;"
        "border:0px;padding:5px 16px;font-weight:600;}"
        "QPushButton#PlotPrimaryBtn:hover,QPushButton#MsPrimaryBtn:hover{background:%8;}"
        "QPushButton:disabled,QPushButton#PlotPrimaryBtn:disabled{background:%4;color:%3;}"
        "QPushButton#MsGhostBtn,QPushButton#MsPrimaryBtn{font-size:13px;border-radius:9px;}"
        "QListWidget#SnipList{background:%9;color:%2;border:1px solid %5;border-radius:6px;outline:0;}"
        "QListWidget#SnipList::item{padding:5px 8px;border-radius:4px;}"
        "QListWidget#SnipList::item:selected{background:%7;color:white;}"
        "QDialog QLineEdit,QPlainTextEdit#SnipBody{background:%4;color:%2;border:1px solid %5;"
        "border-radius:6px;selection-background-color:%7;}"
        "QDialog QLineEdit{padding:5px 8px;min-height:18px;max-height:24px;}"
        "QDialog QLineEdit:focus{border-color:%7;}"
        "QLineEdit#ThemedTextInput{min-height:22px;padding:5px 9px;}")
        .arg(uiColor("window_bg"), uiColor("text"), uiColor("text_sec"), uiColor("input_bg"),
             uiColor("separator"), uiColor("ghost_hover"), uiColor("accent"),
             uiColor("accent_hover"), uiColor("card_bg"));
}

/**
 * prompt() - 打开原版风格的命名或删除确认对话框
 * @parent: 由调用者持有的父窗口
 * @text: 命名时传入默认名称并接收输入，删除时传入待删除名称
 * @deleting: 为真时只请求删除确认
 *
 * Context: 在 GUI 线程启动嵌套事件循环。
 * Return: 用户明确接受为真，取消或关闭时为假。
 */
bool prompt(QWidget *parent, QString &text, bool deleting)
{
    QDialog dialog(parent);
    dialog.setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    dialog.setWindowTitle(trKey(deleting ? "cpreset_del_title" : "cpreset_save_title"));
    dialog.setMinimumWidth(380);
    dialog.setStyleSheet(styleSheetForDialog());
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(12);
    auto *hint = new QLabel(deleting ? trKey("cpreset_del_confirm").replace("{name}", text)
                                    : trKey("cpreset_save_prompt"));
    hint->setTextFormat(Qt::PlainText);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    QLineEdit *input = nullptr;
    if (!deleting) {
        input = new QLineEdit(text);
        input->setObjectName("ThemedTextInput");
        input->selectAll();
        layout->addWidget(input);
    }
    auto *buttons = new QHBoxLayout;
    buttons->setSpacing(8);
    buttons->addStretch(1);
    const auto accept = uiLanguage() == "en" ? "OK" : (uiLanguage() == "zh_tw" ? "確定" : "确定");
    auto *ok = new QPushButton(deleting ? trKey("cpreset_del") : QString(accept));
    auto *cancel = new QPushButton(trKey("cancel"));
    ok->setObjectName("MsPrimaryBtn");
    cancel->setObjectName("MsGhostBtn");
    if (deleting)
        ok->setStyleSheet("background:" + uiColor("danger") + ";color:white;");
    for (auto *button : {ok, cancel}) {
        button->setMinimumSize(88, 32);
        buttons->addWidget(button);
    }
    (deleting ? cancel : ok)->setDefault(true);
    QObject::connect(ok, &QPushButton::clicked, &dialog, &QDialog::accept);
    QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    layout->addLayout(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return false;
    if (input)
        text = limited(input->text().trimmed(), maxName);
    return true;
}

}

QVariantMap ConnectionPresets::normalizedFields(const QVariantMap &input)
{
    static const QVariantMap defaults{
        {"net_proto", "Serial"}, {"ser_port", ""}, {"ser_baud", "115200"},
        {"ser_databits", "8"}, {"ser_parity", "None"}, {"ser_stopbits", "1"},
        {"ser_flow", "None"}, {"serial_dtr", true}, {"serial_rts", true},
        {"net_local_ip", "0.0.0.0"}, {"net_local_port", "8080"}, {"net_remote_ip", ""},
        {"net_remote_port", ""}, {"net_use_remote", false}, {"net_group_addr", "239.0.0.1"},
        {"vconn_loopback", false}, {"auto_reconnect", true},
        {"ble_address", ""}, {"ble_name", ""}, {"ble_profile", "fff0"},
        {"ble_service_uuid", "FFF0"}, {"ble_write_uuid", "FFF2"}, {"ble_notify_uuid", "FFF1"},
        {"ble_write_mode", "auto"}, {"rtt_device", ""}, {"rtt_interface", "SWD"},
        {"rtt_speed", "4000"}, {"rtt_address", ""}, {"rtt_channel", "0"},
        {"rtt_probe", ""}, {"rtt_reset", false}
    };
    auto result = defaults;
    for (auto it = result.begin(); it != result.end(); ++it) {
        const auto value = input.value(it.key());
        if (value.isNull())
            continue;
        if (it.value().typeId() != QMetaType::Bool)
            it.value() = value.toString();
        else if (value.typeId() == QMetaType::QString) {
            const auto text = value.toString().trimmed().toLower();
            it.value() = !text.isEmpty() && text != "false" && text != "0" && text != "no" && text != "off";
        } else
            it.value() = value.toBool();
    }
    return result;
}

ConnectionPresets::ConnectionPresets(SideBar *side, QSettings &settings, QComboBox *combo)
    : QDialog(side), side_(side), settings_(settings), combo_(combo)
{
    setObjectName("ConnectionPresets");
    setWindowFlags(Qt::Window | Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint
                   | Qt::WindowCloseButtonHint | Qt::WindowSystemMenuHint | Qt::WindowTitleHint);
    setMinimumSize(720, 420);
    resize(860, 520);

    buildEditor();
    timer_.setSingleShot(true);
    timer_.setInterval(300);
    connect(&timer_, &QTimer::timeout, this, &ConnectionPresets::flush);
    connect(combo_, &QComboBox::activated, this, [this](int index) {
        if (index > 0)
            apply(combo_->itemData(index).toString());
    });
    reloadConfig();
}

void ConnectionPresets::reloadConfig()
{
    timer_.stop();
    dirty_ = false;
    selected_.clear();
    items_.clear();
    const auto raw = settings_.value("connection_presets").toString().toUtf8();
    for (const auto &entry : QJsonDocument::fromJson(raw).array()) {
        if (!entry.isObject() || items_.size() == maxPresets)
            continue;
        auto item = normalize(entry.toObject().toVariantMap());
        if (indexOf(item["id"].toString()) >= 0)
            item["id"] = freshId();
        items_.append(item);
    }
    refresh();
    reload();
}

/**
 * buildEditor() - 组装左侧查找列表、右侧详情编辑区和预设操作行
 */
void ConnectionPresets::buildEditor()
{
    auto *root = new QHBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(12);
    auto *host = new QWidget;
    host->setFixedWidth(300);
    root->addWidget(host);
    auto *left = new QVBoxLayout(host);
    left->setContentsMargins(0, 0, 0, 0);
    left->setSpacing(8);
    auto *right = new QVBoxLayout;
    right->setSpacing(8);
    root->addLayout(right, 1);

    const auto hint = [](const QString &key) {
        auto *widget = new QLabel;
        widget->setObjectName("MsHint");
        widget->setProperty("presetKey", key);
        widget->setTextFormat(Qt::PlainText);
        return widget;
    };
    const auto button = [this](QHBoxLayout *row, const QString &key, void (ConnectionPresets::*action)()) {
        auto *b = new QPushButton;
        b->setObjectName(key == "cpreset_apply" ? "PlotPrimaryBtn" : "PlotGhostBtn");
        b->setProperty("presetKey", key);
        row->addWidget(b);
        if (action)
            connect(b, &QPushButton::clicked, this, action);
        return b;
    };
    left->addWidget(hint("cpreset_list_label"));
    search_ = new QLineEdit;
    search_->setObjectName("SnipSearch");
    left->addWidget(search_);
    list_ = new QListWidget;
    list_->setObjectName("SnipList");
    left->addWidget(list_, 1);
    auto *ops = new QHBoxLayout;
    ops->setSpacing(6);
    left->addLayout(ops);
    button(ops, "cpreset_save_current", &ConnectionPresets::saveCurrent);
    editors_ << button(ops, "cpreset_copy", &ConnectionPresets::duplicate);
    editors_ << button(ops, "cpreset_del", &ConnectionPresets::erase);
    auto *io = new QHBoxLayout;
    io->setSpacing(6);
    left->addLayout(io);
    button(io, "cpreset_import", &ConnectionPresets::importItems);
    button(io, "cpreset_export", &ConnectionPresets::exportItems);
    right->addWidget(hint("cpreset_name_label"));
    name_ = new QLineEdit;
    name_->setObjectName("SnipName");
    right->addWidget(name_);
    right->addWidget(hint("cpreset_note_label"));
    note_ = new QPlainTextEdit;
    note_->setObjectName("SnipBody");
    note_->setMaximumHeight(90);
    right->addWidget(note_);
    summary_ = hint({});
    summary_->setWordWrap(true);
    right->addWidget(summary_);
    reconnect_ = new QCheckBox;
    reconnect_->setObjectName("SnipHex");
    reconnect_->setProperty("presetKey", "cpreset_auto_reconnect");
    right->addWidget(reconnect_);
    auto *actions = new QHBoxLayout;
    actions->setSpacing(8);
    actions->addStretch(1);
    editors_ << name_ << note_ << reconnect_;
    editors_ << button(actions, "cpreset_update_fields", &ConnectionPresets::updateFromForm);
    auto *applyButton = button(actions, "cpreset_apply", nullptr);
    editors_ << applyButton;
    right->addLayout(actions);
    auto *tip = hint("cpreset_hint");
    tip->setWordWrap(true);
    right->addWidget(tip);
    right->addStretch(1);
    auto edited = [this] {
        if (!loading_ && !selected_.isEmpty()) {
            dirty_ = true;
            timer_.start();
        }
    };
    connect(name_, &QLineEdit::textChanged, this, edited);
    connect(note_, &QPlainTextEdit::textChanged, this, edited);
    connect(reconnect_, &QCheckBox::toggled, this, edited);
    connect(search_, &QLineEdit::textChanged, this, [this] { reload(); });
    connect(list_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        flush();
        edit(item ? item->data(Qt::UserRole).toString() : QString());
    });
    connect(list_, &QListWidget::itemDoubleClicked, this, [this] { apply(selected_); });
    connect(applyButton, &QPushButton::clicked, this, [this] { apply(selected_); });
}

void ConnectionPresets::refresh()
{
    setWindowTitle(trKey("cpreset_title"));
    setStyleSheet(styleSheetForDialog());
    for (auto *w : findChildren<QWidget *>()) {
        const auto key = w->property("presetKey").toString();
        if (!key.isEmpty())
            w->setProperty("text", trKey(key));
    }
    search_->setPlaceholderText(trKey("cpreset_search_ph"));
    rebuildCombo(combo_->currentData().toString());
}

void ConnectionPresets::openManager()
{
    reload(combo_->currentData().toString());
    show();
    raise();
    activateWindow();
}

/**
 * indexOf() - 按稳定标识查询底层下标
 * @id: 预设唯一标识
 *
 * Return: 从零开始的下标，找不到时为 -1。
 */
int ConnectionPresets::indexOf(const QString &id) const
{
    for (int i = 0; i < items_.size(); ++i)
        if (items_.at(i).value("id").toString() == id)
            return i;
    return -1;
}

/**
 * rebuildCombo() - 重建快速选择列表，最近使用时间相同时按名称排序
 * @id: 需要保留的稳定标识，缺失时选择占位符
 */
void ConnectionPresets::rebuildCombo(const QString &id)
{
    const QSignalBlocker guard(combo_);
    combo_->clear();
    combo_->addItem(trKey("cpreset_none"));
    auto sorted = items_;
    std::stable_sort(sorted.begin(), sorted.end(), [](const QVariantMap &a, const QVariantMap &b) {
        const auto lhs = a.value("last_used").toDouble();
        const auto rhs = b.value("last_used").toDouble();
        if (lhs != rhs)
            return lhs > rhs;
        return a.value("name").toString().compare(b.value("name").toString(), Qt::CaseInsensitive) < 0;
    });
    for (const auto &item : std::as_const(sorted))
        combo_->addItem(label(item), item.value("id"));
    combo_->setCurrentIndex(qMax(0, combo_->findData(id)));
}

/**
 * save() - 将规范化预设列表写入旧版 JSON 字符串键，并同步快速选择
 * @id: 非空时选中该标识，否则保留原选择
 */
void ConnectionPresets::save(const QString &id)
{
    const auto json = QJsonDocument(jsonItems(items_)).toJson(QJsonDocument::Compact);
    settings_.setValue("connection_presets", QString::fromUtf8(json));
    settings_.sync();
    rebuildCombo(id.isEmpty() ? combo_->currentData().toString() : id);
    if (settings_.status() != QSettings::NoError)
        emit side_->notice(trKey("profile_save_fail_title"));
}

/**
 * reload() - 按当前过滤条件刷新管理器，先提交上一次编辑
 * @id: 优先保留的标识，空串时沿用上一次选择
 */
void ConnectionPresets::reload(const QString &id)
{
    flush();
    const auto keep = id.isEmpty() ? selected_ : id;
    const auto query = search_->text().trimmed();
    const QSignalBlocker guard(list_);
    list_->clear();
    int selectedRow = 0;
    for (const auto &item : std::as_const(items_)) {
        const auto title = label(item);
        QString searchable = title;
        for (const QString &key : {"note", "ser_port", "net_remote_ip", "net_local_ip",
                                    "ble_address", "ble_name", "rtt_device", "rtt_probe"})
            searchable += " " + item.value(key).toString();
        if (!searchable.contains(query, Qt::CaseInsensitive))
            continue;
        auto *row = new QListWidgetItem(title, list_);
        row->setData(Qt::UserRole, item.value("id"));
        if (item.value("id").toString() == keep)
            selectedRow = list_->row(row);
    }
    list_->setCurrentRow(list_->count() ? selectedRow : -1);
    edit(list_->currentItem() ? list_->currentItem()->data(Qt::UserRole).toString() : QString());
}

/**
 * edit() - 在详情面板恢复所选项，不触发自动保存
 * @id: 选择的预设标识，空串表示清空并禁用编辑器
 */
void ConnectionPresets::edit(const QString &id)
{
    const QScopedValueRollback<bool> guard(loading_, true);
    const int index = indexOf(id);
    const auto item = items_.value(index);
    selected_ = item.value("id").toString();
    for (auto *widget : std::as_const(editors_))
        widget->setEnabled(index >= 0);
    name_->setText(item.value("name").toString());
    note_->setPlainText(item.value("note").toString());
    reconnect_->setChecked(item.value("auto_reconnect", true).toBool());
    summary_->setText(index >= 0 ? summary(item) : QString());
}

void ConnectionPresets::flush()
{
    timer_.stop();
    if (!dirty_)
        return;
    dirty_ = false;
    const int index = indexOf(selected_);
    if (index < 0)
        return;
    auto &item = items_[index];
    item["name"] = name_->text();
    item["note"] = note_->toPlainText();
    item["auto_reconnect"] = reconnect_->isChecked();
    item = normalize(item);
    save();
    for (int row = 0; row < list_->count(); ++row) {
        auto *entry = list_->item(row);
        if (entry->data(Qt::UserRole).toString() == selected_)
            entry->setText(label(item));
    }
}

/**
 * hideEvent() - 在管理器关闭或隐藏前提交未到期的编辑
 * @event: 由 Qt 持有的窗口事件
 */
void ConnectionPresets::hideEvent(QHideEvent *event)
{
    flush();
    QDialog::hideEvent(event);
}

/**
 * apply() - 传递副本以允许接收方重新排序
 * @id: 被选中项的标识
 */
void ConnectionPresets::apply(const QString &id)
{
    flush();
    const int index = indexOf(id);
    if (index >= 0)
        emit applyRequested(items_.at(index));
    else
        emit side_->notice(trKey("cpreset_missing"));
}

void ConnectionPresets::markUsed(const QString &id)
{
    const int index = indexOf(id);
    if (index < 0)
        return;
    auto item = items_.takeAt(index);
    item["last_used"] = QDateTime::currentMSecsSinceEpoch() / 1000.0;
    items_.prepend(item);
    save(id);
    reload(id);
}

/**
 * full() - 检查预设容量并在已满时通知用户
 *
 * Return: 达到 100 项上限时为真。
 */
bool ConnectionPresets::full()
{
    if (items_.size() < maxPresets)
        return false;
    emit side_->notice(trKey("cpreset_full").replace("{n}", QString::number(maxPresets)));
    return true;
}

void ConnectionPresets::saveCurrent()
{
    flush();
    const auto fields = side_->fields();
    const auto index = indexOf(combo_->currentData().toString());
    auto name = items_.value(index).value("name", trKey("cpreset_new_name")).toString();
    if (!prompt(isVisible() ? static_cast<QWidget *>(this) : side_->window(), name, false))
        return;
    if (name.isEmpty()) {
        emit side_->notice(trKey("cpreset_name_empty"));
        return;
    }
    auto it = std::find_if(items_.begin(), items_.end(), [&name](const QVariantMap &item) {
        return item.value("name").toString() == name;
    });
    if (it == items_.end()) {
        if (full())
            return;
        items_.append(QVariantMap{{"name", name}});
        it = items_.end() - 1;
    }
    it->insert(fields);
    *it = normalize(*it);
    const auto id = it->value("id").toString();
    save(id);
    reload(id);
    emit side_->notice(trKey("cpreset_saved").replace("{name}", name));
}

/**
 * updateFromForm() - 覆盖条目的连接参数，保留名称、备注和重连偏好
 */
void ConnectionPresets::updateFromForm()
{
    flush();
    const int index = indexOf(selected_);
    if (index < 0)
        return;
    auto &item = items_[index];
    item.insert(side_->fields());
    item["auto_reconnect"] = reconnect_->isChecked();
    item = normalize(item);
    save();
    reload();
    emit side_->notice(trKey("cpreset_updated"));
}

/**
 * duplicate() - 复制选中项并为副本分配新标识和空使用记录
 */
void ConnectionPresets::duplicate()
{
    flush();
    const int index = indexOf(selected_);
    if (index < 0 || full())
        return;
    auto copy = items_.at(index);
    copy["id"] = freshId();
    copy["name"] = limited(copy["name"].toString() + trKey("cpreset_copy_suffix"), maxName);
    copy["last_used"] = 0.0;
    items_.append(copy);
    save();
    reload(copy["id"].toString());
    emit side_->notice(trKey("cpreset_copied").replace("{name}", copy["name"].toString()));
}

/**
 * erase() - 明确确认后按原标识删除条目，不依赖过滤后的行号
 */
void ConnectionPresets::erase()
{
    flush();
    const auto id = selected_;
    auto name = items_.value(indexOf(id)).value("name").toString();
    if (name.isEmpty() || !prompt(this, name, true))
        return;
    const int index = indexOf(id);
    if (index >= 0) {
        items_.removeAt(index);
        save();
        reload();
    }
}

/**
 * importItems() - 读取 v1 交换文件或旧版数组，分配新标识后合并
 */
void ConnectionPresets::importItems()
{
    const auto path = QFileDialog::getOpenFileName(this, trKey("cpreset_import"), {}, "JSON (*.json)");
    if (path.isEmpty())
        return;
    flush();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        emit side_->notice(trKey("cpreset_import_failed").replace("{e}", file.errorString()));
        return;
    }
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(file.readAll(), &error);
    QJsonValue array = document.isArray() ? QJsonValue(document.array()) : QJsonValue();
    for (const QString &key : {"presets", "items", "connection_presets"}) {
        if (document.object().value(key).isArray()) {
            array = document.object().value(key);
            break;
        }
    }
    if (!array.isArray()) {
        const auto reason = error.error == QJsonParseError::NoError ? trKey("cpreset_import_empty")
                                                                   : error.errorString();
        emit side_->notice(trKey("cpreset_import_failed").replace("{e}", reason));
        return;
    }
    int added = 0;
    int dropped = 0;
    for (const auto &entry : array.toArray()) {
        if (!entry.isObject())
            continue;
        if (items_.size() >= maxPresets) {
            ++dropped;
            continue;
        }
        auto item = normalize(entry.toObject().toVariantMap());
        item["id"] = freshId();
        items_.append(item);
        ++added;
    }
    if (!added && !dropped) {
        emit side_->notice(trKey("cpreset_import_empty"));
        return;
    }
    save();
    search_->clear();
    reload();
    emit side_->notice(trKey(dropped ? "cpreset_imported_truncated" : "cpreset_imported")
                       .replace("{n}", QString::number(added)).replace("{dropped}", QString::number(dropped))
                       .replace("{max}", QString::number(maxPresets)));
}

/**
 * exportItems() - 原子写出 v1 JSON 交换文件，失败时保留旧文件
 */
void ConnectionPresets::exportItems()
{
    flush();
    if (items_.isEmpty()) {
        emit side_->notice(trKey("cpreset_export_empty"));
        return;
    }
    auto path = QFileDialog::getSaveFileName(this, trKey("cpreset_export"),
                                             "connection_presets.json", "JSON (*.json)");
    const auto selectedPath = path;
    if (path.isEmpty())
        return;
    if (!path.endsWith(".json", Qt::CaseInsensitive))
        path += ".json";
    if (!confirmExportTarget(this, selectedPath, path))
        return;
    const QJsonObject data{{"type", "commtool-connection-presets"}, {"version", 1},
                           {"presets", jsonItems(items_)}};
    const auto bytes = QJsonDocument(data).toJson();
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
        emit side_->notice(trKey("cpreset_export_failed").replace("{e}", output.errorString()));
        return;
    }
    emit side_->notice(trKey("cpreset_exported").replace("{path}", path));
}
