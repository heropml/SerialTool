/*
 * frame_tools.cpp - 二进制帧构造器、协议解析表和接收区字段标注。
 *
 * 主窗口关闭时提交当前编辑；配置导入时直接丢弃前一份待提交编辑。
 */
#include "ui/frame_tools.h"
#include "modbus/modbus_engine.h"
#include "ui/task_guard.h"
#include "session/session_store.h"
#include "ui/controls.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDrag>
#include <QDropEvent>
#include <QFileDialog>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QTableWidget>
#include <QTextDocument>
#include <QTimer>
#include <QToolTip>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>

namespace {
/**
 * matchingRule() - 为首条匹配规则累计诊断，后台流无需构造表格或字段文本
 * @rules: 当前有效规则
 * @data: 单帧原始内容
 * @stats: 所属会话或离线样本的统计
 *
 * Return: 首个匹配规则的下标，不匹配时返回 -1。
 */
int matchingRule(const QList<Frames::Rule> &rules, const QByteArray &data, Frames::Diagnostics &stats)
{
    for (int i = 0; i < rules.size(); ++i) {
        const auto &rule = rules.at(i);
        if (!data.startsWith(rule.header))
            continue;
        ++stats.matched;
        for (const auto &field : rule.fields) {
            if (field.size > 0 && field.offset >= 0 && field.offset <= data.size() - field.size) {
                ++stats.fields;
            } else {
                ++stats.oob;
                if (stats.reason.isEmpty())
                    stats.reason = "field_oob";
            }
        }
        return i;
    }
    return -1;
}

/**
 * loadJson() - 兼容持久化字符串和导入的原生 JSON
 * @value: 配置值
 *
 * Return: 解析后的对象或数组，非法或过长时为空。
 */
QJsonDocument loadJson(const QVariant &value)
{
    if (value.metaType().id() != QMetaType::QString)
        return QJsonDocument::fromVariant(value);
    const auto text = value.toString();
    return text.size() <= 2 * 1024 * 1024 ? QJsonDocument::fromJson(text.toUtf8()) : QJsonDocument();
}

/**
 * saveJson() - 按旧版配置格式存储 JSON 字符串
 * @settings: 主窗口配置
 * @key: 稳定配置键
 * @doc: 本次覆盖的对象或数组
 */
void saveJson(QSettings &settings, const QString &key, const QJsonDocument &doc)
{
    settings.setValue(key, QString::fromUtf8(doc.toJson(QJsonDocument::Compact)));
}

/**
 * showNotice() - 在当前工具窗口内短时提示操作结果
 * @widget: 定位控件
 * @text: 已替换文案变量的提示
 */
void showNotice(QWidget *widget, const QString &text)
{
    QToolTip::showText(widget->mapToGlobal(QPoint(15, 15)), tipHtml(text), widget, {}, 3500);
}

/**
 * frameHelp() - 显示可滚动和复制的内置帮助
 * @parent: 发起请求的工具窗口
 * @key: 帮助文案键
 */
void frameHelp(QWidget *parent, const QString &key)
{
    QDialog dialog(parent, Qt::Window);
    dialog.resize(760, 540);
    dialog.setWindowTitle(trKey(key + "_title"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *scroll = new QScrollArea;
    auto *label = new QLabel(trKey(key));
    label->setWordWrap(true);
    label->setTextFormat(Qt::RichText);
    label->setAlignment(Qt::AlignTop);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    scroll->setWidgetResizable(true);
    scroll->setWidget(label);
    layout->addWidget(scroll, 1);
    auto *close = command("close", "PlotGhostBtn");
    if (close->text() == "close")
        close->setText(uiLanguage() == "zh" ? "关闭" : uiLanguage() == "zh_tw" ? "關閉" : "Close");
    layout->addWidget(close, 0, Qt::AlignRight);
    QObject::connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.exec();
}

/**
 * refreshDialog() - 更新窗口内语言键与当前主题配色
 * @dialog: 窗口
 * @title: 标题键
 * @style: 工具特有的样式，按色名替换方括号变量
 */
void refreshDialog(QDialog *dialog, const QString &title, QString style)
{
    dialog->setWindowTitle(trKey(title));
    for (auto *w : dialog->findChildren<QWidget *>()) {
        const auto key = w->property("ui_key").toString();
        if (!key.isEmpty())
            w->setProperty("text", trKey(key));
    }
    for (const auto &name : {"text", "text_sec", "accent", "danger", "separator", "card_bg",
                             "input_bg", "ghost_bg", "ghost_hover"})
        style.replace("[" + QString(name) + "]", uiColor(name));
    dialog->setStyleSheet(uiColor("dialog_style") + toolStyle(style));
}

/**
 * frameButton() - 向工具栏追加无默认回车动作的按钮
 * @row: 接管按钮的布局
 * @key: 语言键
 * @name: 样式选择器
 *
 * Return: 由工具窗口持有的按钮。
 */
QPushButton *frameButton(QHBoxLayout *row, const QString &key, const QString &name = "PlotGhostBtn")
{
    auto *button = command(key, name);
    button->setAutoDefault(false);
#ifdef Q_OS_WIN
    /* Qt 6 的 Fusion 在 12 像素字号下为按钮多留了一个逻辑像素。 */
    if (name == "PlotGhostBtn" || name == "PlotPrimaryBtn")
        button->setFixedHeight(name == "PlotGhostBtn" ? 25 : 23);
#endif
    row->addWidget(button);
    return button;
}

/**
 * standardFields() - 获取内置协议示例
 * @index: 1 读寄存器、2 写单寄存器、3 AT
 *
 * Return: 包含名称的构造器行列表。
 */
QJsonArray standardFields(int index)
{
    if (index == 3)
        return {QJsonArray{"ascii", "ascii", "AT", "cmd"}, QJsonArray{"hex", "hex", "0D 0A", "CRLF"}};
    return {QJsonArray{"num", "u8", "1", "unit"}, QJsonArray{"num", "u8", index == 2 ? "6" : "3", "func"},
            QJsonArray{"num", "u16be", "0", "addr"},
            QJsonArray{"num", "u16be", index == 2 ? "0" : "1", index == 2 ? "value" : "qty"},
            QJsonArray{"checksum", 5, "", "CRC16"}};
}

/**
 * templateFields() - 按原版模板上限规范化有效字段，保留类型的 JSON 值
 * @fields: 配置中的字段数组
 *
 * Return: 最多 500 行，值和名称分别保留 4096 与 120 个字符。
 */
QJsonArray templateFields(const QJsonArray &fields)
{
    QJsonArray normalized;
    for (const auto value : fields) {
        const auto row = value.toArray();
        if (row.size() < 3)
            continue;
        normalized.append(QJsonArray{row.at(0).toVariant().toString().left(32), row.at(1),
                                     row.at(2).toVariant().toString().left(4096),
                                     row.at(3).toVariant().toString().left(120)});
        if (normalized.size() == 500)
            break;
    }
    return normalized;
}

/**
 * fieldTypes() - 构造类型下拉项，校验索引沿用发送卡
 *
 * Return: 含类别、稳定类型和显示文本的三元组列表。
 */
QJsonArray fieldTypes()
{
    QJsonArray items;
    for (const auto &key : Frames::types())
        items.append(QJsonArray{"num", key, key});
    for (const auto &key : {"ascii", "hex"})
        items.append(QJsonArray{key, key, key});
    int index = 0;
    for (const auto &key : {"ck_sum", "ck_neg_sum", "ck_xor", "ck_crc8", "ck_modbus",
                            "ck_ccitt", "ck_crc32", "ck_add16", "ck_mobus"})
        items.append(QJsonArray{"checksum", ++index, trKey("fb_type_checksum") + ": " + trKey(key)});
    for (const auto &key : {"u8", "u16be"})
        items.append(QJsonArray{"length", key, trKey("fb_type_length") + ": " + key});
    return items;
}
}

class FrameBuilder final : public QDialog {
public:
    /**
     * FrameBuilder() - 构建可同步调整列宽和拖放排序的字段列表
     * @parent: 拥有该窗口的主窗口
     * @settings: 主窗口设置
     * @sessions: 发送时使用的会话集合
     * @tools: 主窗口的帧工具控制器
     */
    FrameBuilder(QWidget *parent, QSettings &settings, SessionStore &sessions, FrameTools &tools)
        : QDialog(parent, Qt::Window), settings_(settings)
    {
        setObjectName("FrameBuilderDialog");
        setMinimumSize(680, 300);
        resize(860, 420);
        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(12, 12, 12, 12);
        root->setSpacing(6);
        auto *top = new QHBoxLayout;
        top->setSpacing(8);
        root->addLayout(top);
        top->addWidget(textLabel("fb_template", ""));
        top->addWidget(preset_ = new QComboBox);
        preset_->setFixedSize(150, 22);
        for (const auto &key : {"custom", "modbus_read", "modbus_write", "at"})
            preset_->addItem("", "fb_tmpl_" + QString(key));
        connect(preset_, &QComboBox::activated, this, [this](int index) {
            if (index > 0 && confirm(preset_->currentText()))
                replaceRows(standardFields(index), true);
            preset_->setCurrentIndex(0);
        });
        connect(frameButton(top, "fb_add"), &QPushButton::clicked, this, [this] {
            if (rows_.size() >= 500)
                return showNotice(this, trKey("fb_fields_limit").replace("{n}", "500"));
            addRow({"num", "u8", "0", ""});
            rebuild(true);
        });
        top->addStretch();
        fill_ = frameButton(top, "fb_fill");
        send_ = frameButton(top, "fb_send", "DialogPrimaryBtn");
        send_->setMinimumHeight(30);
        connect(fill_, &QPushButton::clicked, this, [this, &tools] {
            if (!bytes_.isEmpty())
                emit tools.fillRequested(bytes_);
        });
        connect(send_, &QPushButton::clicked, this, [this, &sessions] {
            if (bytes_.isEmpty())
                return;
            const auto task = sessions.task(sessions.current().id);
            if (blocksManualSend(task) || task == "dsl") {
                showNotice(this, taskNotice(task));
                return;
            }
            const auto result = sessions.sendBytes(bytes_);
            showNotice(this, trKey(result.isEmpty() ? "fb_sent" : "fb_send_fail"));
        });
        help_ = frameButton(top, "?", "ArHelpBtn");
        help_->setFixedSize(26, 26);
        connect(help_, &QPushButton::clicked, this, [this] { frameHelp(this, "fb_help"); });

        auto *saved = new QHBoxLayout;
        saved->setSpacing(8);
        root->addLayout(saved);
        saved->addWidget(textLabel("fb_saved", ""));
        saved->addWidget(saved_ = new QComboBox);
        saved_->setMinimumWidth(180);
        saved_->setFixedHeight(22);
        connect(saved_, &QComboBox::activated, this, [this](int index) {
            const auto id = saved_->currentData().toString();
            if (index > 0) {
                if (!confirm(saved_->currentText()))
                    return updateSaved();
                replaceRows(templates_.at(index - 1).toObject()["fields"].toArray(), true);
            }
            persist(id);
        });
        connect(frameButton(saved, "fb_saved_save"), &QPushButton::clicked, this, &FrameBuilder::saveTemplate);
        remove_ = frameButton(saved, "fb_saved_delete");
        connect(remove_, &QPushButton::clicked, this, [this] {
            int row = saved_->currentIndex() - 1;
            if (row >= 0 && QMessageBox::question(this, trKey("fb_saved_delete"),
                trKey("fb_saved_delete_confirm").replace("{name}", saved_->currentText()),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes) {
                templates_.removeAt(row);
                persist("");
            }
        });
        saved->addStretch();
        auto *hint = textLabel("fb_hint", "ArDesc");
        hint->setWordWrap(true);
        root->addWidget(hint);

        auto *hdr = new QWidget;
        auto *head = new QHBoxLayout(hdr);
        head->setContentsMargins(10, 2, 10, 2);
        head->setSpacing(6);
        head->addSpacing(18);
        head->addWidget(header_ = makeSplitter(), 1);
        for (const auto &key : {"fb_col_name", "fb_col_type", "fb_col_value"}) {
            auto *label = textLabel(key, "SeqHdr");
            label->setMinimumWidth(56);
            label->setFixedHeight(18);
            header_->addWidget(label);
        }
        head->addSpacing(24);
        root->addWidget(hdr);
        host_ = new QWidget;
        host_->setObjectName("MsListHost");
        host_->setAcceptDrops(true);
        host_->installEventFilter(this);
        column_ = new QVBoxLayout(host_);
        column_->setContentsMargins(0, 0, 0, 0);
        column_->setSpacing(5);
        column_->addStretch();
        auto *scroll = new QScrollArea;
        scroll->setObjectName("MsScroll");
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setWidget(host_);
        root->addWidget(scroll, 1);
        auto *bar = scroll->verticalScrollBar();
        connect(bar, &QScrollBar::rangeChanged, this, [head, bar](int low, int high) {
            head->setContentsMargins(10, 2, 10 + (high > low ? bar->sizeHint().width() : 0), 2);
        });

        auto *bottom = new QHBoxLayout;
        bottom->setSpacing(8);
        bottom->addWidget(textLabel("fb_out", ""));
        bottom->addWidget(output_ = new QLineEdit, 1);
        output_->setReadOnly(true);
        output_->setMaxLength(3 * 1024 * 1024);
        output_->setObjectName("FbOut");
        bottom->addWidget(count_ = new QLabel);
        root->addLayout(bottom);
        reload();
        refresh();
    }

    /**
     * reload() - 重新载入保存的列宽、模板及编辑行
     */
    void reload()
    {
        widths_.clear();
        for (const auto &s : settings_.value("frame_builder_split").toString().split(',')) {
            if (s.toInt() < 1 || s.toInt() > 10000) {
                widths_.clear();
                break;
            }
            widths_.append(s.toInt());
        }
        if (widths_.size() != 3) {
            QFont font = uiFont(10);
            font.setPixelSize(11);
            int width = 90;
            for (const auto item : fieldTypes())
                width = qMax(width, QFontMetrics(font).horizontalAdvance(item.toArray().at(2).toString()) + 32);
            widths_ = {120, width, 300};
        }
        header_->setSizes(widths_);
        templates_ = {};
        QSet<QString> seen;
        const auto rawTemplates = settings_.value("frame_templates");
        for (const auto value : loadJson(rawTemplates).array()) {
            auto item = value.toObject();
            auto id = item.value("id").toString().left(64);
            if (id.isEmpty())
                id = QUuid::createUuid().toString(QUuid::Id128);
            const QString name = item.value("name").toString().trimmed().left(80);
            const auto fields = templateFields(item.value("fields").toArray());
            if (seen.contains(id) || name.isEmpty() || fields.isEmpty())
                continue;
            item["id"] = id;
            item["name"] = name;
            item["fields"] = fields;
            templates_.append(item);
            seen.insert(id);
            if (templates_.size() == 100)
                break;
        }
        updateSaved();
        const auto rawFields = settings_.value("frame_builder_fields");
        const auto fields = loadJson(rawFields).array();
        replaceRows(fields.isEmpty() ? standardFields(1) : fields, false);
        QString warning;
        if (rawFields.toString().size() > 2 * 1024 * 1024 || rawTemplates.toString().size() > 2 * 1024 * 1024)
            warning = trKey("fb_config_too_large");
        else if (fields.size() > 500)
            warning = trKey("fb_fields_limit").replace("{n}", "500");
        if (!warning.isEmpty())
            QTimer::singleShot(0, this, [this, warning] { showNotice(this, warning); });
    }

    /**
     * refresh() - 重译当前字段类型及模板文案，保留选项
     */
    void refresh()
    {
        refreshDialog(this, "fb_title", R"(
            QLabel#ArDesc, QLabel#SeqHdr {color:[text_sec]; font-size:11px;}
            QLabel#SeqHdr {font-weight:bold;}
            QLabel#MsDragGrip {color:[text_sec]; font-size:13px;}
            QLabel#MsDragGrip:hover {color:[accent];}
            QSplitter#MsColSplit {background:transparent;}
            QSplitter#MsColSplit::handle {background:[separator]; margin:5px 3px; border-radius:1px;}
            QSplitter#MsColSplit::handle:hover {background:[accent]; margin:3px 3px;}
            QLineEdit#FbOut {font-family:'Consolas';}
            QPushButton#DialogPrimaryBtn {background:[accent]; color:white; border:0; border-radius:8px;
                font-family:'Segoe UI'; font-size:12px; font-weight:bold; padding:5px 16px;}
            QPushButton#DialogPrimaryBtn:disabled {background:[separator];color:[text_sec];}
            QPushButton#PlotGhostBtn {background:[ghost_bg];color:[text];border:0;border-radius:8px;
                font-family:'Segoe UI';font-size:12px;padding:5px 14px;}
            QPushButton#ArHelpBtn {background:[ghost_bg];color:[text_sec];border:0;border-radius:13px;
                font-family:'Segoe UI';font-size:14px;font-weight:bold;}
            QPushButton#PlotGhostBtn:hover, QPushButton#ArHelpBtn:hover {background:[ghost_hover];}
        )");
        help_->setToolTip(trKey("fb_help_btn"));
#ifdef Q_OS_WIN
        /* 中文提示在最小宽度下仍为单行，英文允许自动折行。 */
        auto *hint = findChild<QLabel *>("ArDesc");
        hint->setMaximumHeight(uiLanguage() == "en" ? QWIDGETSIZE_MAX : 13);
#endif
        for (int i = 0; i < preset_->count(); ++i)
            preset_->setItemText(i, trKey(preset_->itemData(i).toString()));
        updateSaved();
        const auto items = fieldTypes();
        for (auto *row : std::as_const(rows_)) {
            auto *combo = row->findChild<QComboBox *>();
            for (int i = 0; i < items.size(); ++i)
                combo->setItemText(i, items[i].toArray().at(2).toString());
            auto *value = row->findChild<QLineEdit *>("FieldValue");
            if (!value->isEnabled())
                value->setPlaceholderText(trKey("fb_auto"));
        }
        rebuild(false);
    }

private:
    /**
     * makeSplitter() - 创建共享同组宽度的可拖拽三列
     *
     * Return: 由行布局接管的控件。
     */
    QSplitter *makeSplitter()
    {
        auto *split = new QSplitter(Qt::Horizontal);
        split->setObjectName("MsColSplit");
        split->setChildrenCollapsible(false);
        split->setHandleWidth(8);
        connect(split, &QSplitter::splitterMoved, this, [this, split] {
            widths_ = split->sizes();
            QStringList values;
            for (int width : std::as_const(widths_))
                values.append(QString::number(width));
            settings_.setValue("frame_builder_split", values.join(','));
            for (auto *other : findChildren<QSplitter *>("MsColSplit"))
                if (other != split)
                    other->setSizes(widths_);
        });
        return split;
    }

    /**
     * addRow() - 建立可拖拽编辑的一行，未识别类型保留并报错
     * @field: 类别、类型、值及可选名称
     */
    void addRow(const QJsonArray &field)
    {
        auto *row = new QFrame;
        row->setObjectName("MsRow");
        auto *line = new QHBoxLayout(row);
        line->setContentsMargins(10, 5, 10, 5);
        line->setSpacing(6);
        auto *grip = new QLabel("☰");
        grip->setObjectName("MsDragGrip");
        grip->setFixedWidth(18);
        grip->setAlignment(Qt::AlignCenter);
        grip->setCursor(Qt::OpenHandCursor);
        grip->installEventFilter(this);
        line->addWidget(grip);
        auto *split = makeSplitter();
        auto *name = new QLineEdit(field.at(3).toVariant().toString());
        name->setObjectName("FieldName");
        auto *type = new QComboBox;
        auto *value = new QLineEdit(field.at(2).toVariant().toString());
        value->setObjectName("FieldValue");
        int index = -1;
        for (const auto item : fieldTypes()) {
            const auto spec = item.toArray();
            if (spec.at(0) == field.at(0) && spec.at(1).toVariant().toString() == field.at(1).toVariant().toString())
                index = type->count();
            type->addItem(spec.at(2).toString(), QVariant::fromValue(spec));
        }
        if (index < 0) {
            index = type->count();
            type->addItem(field.at(0).toString() + ":" + field.at(1).toVariant().toString() + " (?)",
                          QVariant::fromValue(field));
        }
        type->setCurrentIndex(index);
        split->addWidget(name);
        split->addWidget(type);
        split->addWidget(value);
        for (int n = 0; n < 3; ++n)
            split->widget(n)->setMinimumWidth(56);
        split->setSizes(widths_);
        line->addWidget(split, 1);
        const auto enable = [type, value] {
            const auto kind = type->currentData().toJsonArray().at(0).toString();
            bool automatic = kind == "checksum" || kind == "length";
            value->setEnabled(!automatic);
            value->setPlaceholderText(automatic ? trKey("fb_auto") : QString());
            if (automatic)
                value->clear();
        };
        enable();
        connect(type, &QComboBox::currentIndexChanged, this, [this, enable] { enable(); rebuild(true); });
        for (auto *edit : {name, value})
            connect(edit, &QLineEdit::textChanged, this, [this] { rebuild(true); });
        auto *erase = frameButton(line, "✕", "MsDelBtn");
        erase->setFixedWidth(24);
        connect(erase, &QPushButton::clicked, this, [this, row] {
            rows_.removeOne(row);
            column_->removeWidget(row);
            row->hide();
            row->deleteLater();
            rebuild(true);
        });
        column_->insertWidget(rows_.size(), row);
        rows_.append(row);
    }

    /**
     * eventFilter() - 仅接受本列表手柄开始的内部移动
     * @watched: 手柄或列表容器
     * @event: 鼠标或拖放事件，所有权不转移
     *
     * Return: 已接管时为真。
     */
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched != host_ && event->type() == QEvent::MouseMove
            && (static_cast<QMouseEvent *>(event)->buttons() & Qt::LeftButton)) {
            auto *row = qobject_cast<QWidget *>(watched->parent());
            if (!rows_.contains(row))
                return false;
            QDrag drag(row);
            auto *data = new QMimeData;
            data->setData("application/x-fbfield-row", "1");
            drag.setMimeData(data);
            drag.setPixmap(row->grab());
            drag.exec(Qt::MoveAction);
            return true;
        }
        if (watched == host_ && (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove
                                 || event->type() == QEvent::Drop)) {
            auto *drop = static_cast<QDropEvent *>(event);
            auto *row = qobject_cast<QWidget *>(drop->source());
            int from = rows_.indexOf(row);
            if (from < 0 || !drop->mimeData()->hasFormat("application/x-fbfield-row"))
                return false;
            if (event->type() == QEvent::Drop) {
                int to = 0;
                for (auto *other : std::as_const(rows_))
                    if (drop->position().y() >= other->geometry().center().y())
                        ++to;
                if (to > from)
                    --to;
                rows_.move(from, to);
                column_->removeWidget(row);
                column_->insertWidget(to, row);
                rebuild(true);
            }
            drop->acceptProposedAction();
            return true;
        }
        return QDialog::eventFilter(watched, event);
    }

    /**
     * replaceRows() - 批量替换列表后只拼帧一次
     * @fields: 最多取 500 个有效字段
     * @save: 是否写入当前草稿
     */
    void replaceRows(const QJsonArray &fields, bool save)
    {
        for (auto *row : std::as_const(rows_)) {
            column_->removeWidget(row);
            delete row;
        }
        rows_.clear();
        for (const auto field : fields) {
            if (field.toArray().size() >= 3)
                addRow(field.toArray());
            if (rows_.size() == 500)
                break;
        }
        rebuild(save);
    }

    /**
     * rebuild() - 重新拼出实时 HEX，错误时禁用两种发送入口
     * @save: 本次是编辑操作，需写入配置缓存
     */
    void rebuild(bool save)
    {
        fields_ = {};
        for (auto *row : std::as_const(rows_)) {
            const auto spec = row->findChild<QComboBox *>()->currentData().toJsonArray();
            fields_.append(QJsonArray{spec.at(0), spec.at(1), row->findChild<QLineEdit *>("FieldValue")->text(),
                                      row->findChild<QLineEdit *>("FieldName")->text()});
        }
        if (save)
            saveJson(settings_, "frame_builder_fields", QJsonDocument(fields_));
        int bad;
        QString error = Frames::build(fields_, bytes_, bad);
        for (int i = 0; i < rows_.size(); ++i) {
            auto *edit = rows_[i]->findChild<QLineEdit *>("FieldValue");
            edit->setStyleSheet(i == bad ? "border:1px solid " + uiColor("danger") : "");
        }
        count_->setText(error.isEmpty() ? trKey("fb_bytes").replace("{n}", QString::number(bytes_.size()))
                                        : trKey("fb_err").replace("{e}", error));
        count_->setStyleSheet("color:" + uiColor(error.isEmpty() ? "text_sec" : "danger"));
        output_->setText(QString::fromLatin1(bytes_.toHex(' ').toUpper()));
        fill_->setEnabled(!bytes_.isEmpty());
        send_->setEnabled(!bytes_.isEmpty());
    }

    /**
     * confirm() - 确认套用模板覆盖当前内容
     * @name: 模板显示名称
     *
     * Return: 当前无字段或用户确认时为真。
     */
    bool confirm(const QString &name)
    {
        return rows_.isEmpty() || QMessageBox::question(this, trKey("fb_tmpl_apply"),
            trKey("fb_tmpl_apply_confirm").replace("{name}", name)) == QMessageBox::Yes;
    }

    /**
     * updateSaved() - 同步模板列表与当前选择
     */
    void updateSaved()
    {
        saved_->clear();
        saved_->addItem(trKey("fb_saved_choose"), "");
        for (const auto value : std::as_const(templates_)) {
            auto item = value.toObject();
            saved_->addItem(item.value("name").toString(), item.value("id").toString());
        }
        selectValue(saved_, settings_.value("frame_template_active", ""));
        remove_->setEnabled(saved_->currentIndex() > 0);
    }

    /**
     * persist() - 写入模板集合和选择状态
     * @id: 选中模板，空串清空选择
     */
    void persist(const QString &id)
    {
        saveJson(settings_, "frame_templates", QJsonDocument(templates_));
        settings_.setValue("frame_template_active", id);
        updateSaved();
    }

    /**
     * saveTemplate() - 新建或编辑模板，重名需确认后覆盖
     */
    void saveTemplate()
    {
        if (fields_.isEmpty())
            return;
        bool ok;
        auto id = saved_->currentData().toString();
        QString name = QInputDialog::getText(this, trKey("fb_saved_save"), trKey("fb_saved_name"),
            QLineEdit::Normal, id.isEmpty() ? QString() : saved_->currentText(), &ok).trimmed().left(80);
        if (!ok || name.isEmpty())
            return;
        if (id.isEmpty())
            id = QUuid::createUuid().toString(QUuid::Id128);
        QJsonArray updated;
        updated.append(QJsonObject{{"name", name}, {"id", id}, {"fields", templateFields(fields_)},
                                   {"updated", QDateTime::currentMSecsSinceEpoch() / 1000.}});
        bool confirmed = false;
        for (const auto value : std::as_const(templates_)) {
            auto item = value.toObject();
            if (item.value("id").toString() == id)
                continue;
            if (item.value("name").toString() == name) {
                if (!confirmed && QMessageBox::question(this, trKey("fb_saved_overwrite"),
                    trKey("fb_saved_overwrite_confirm").replace("{name}", name),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
                    return;
                confirmed = true;
            } else if (updated.size() < 100) {
                updated.append(item);
            }
        }
        templates_ = updated;
        persist(id);
        showNotice(this, trKey("fb_saved_done").replace("{name}", name));
    }

    QSettings &settings_;
    QComboBox *preset_, *saved_;
    QPushButton *fill_, *send_, *remove_, *help_;
    QLabel *count_;
    QLineEdit *output_;
    QSplitter *header_;
    QWidget *host_;
    QVBoxLayout *column_;
    QList<int> widths_;
    QList<QWidget *> rows_;
    QJsonArray fields_, templates_;
    QByteArray bytes_;
};


namespace {
/**
 * csvPart() - 按 CSV 语法转义单元格内的引号、逗号和换行
 * @cell: 未转义文本
 *
 * Return: UTF-8 单元格，不含行分隔符。
 */
QByteArray csvPart(const QString &cell)
{
    auto text = cell.toUtf8();
    if (text.contains('"') || text.contains(',') || text.contains('\r') || text.contains('\n'))
        return '"' + text.replace("\"", "\"\"") + '"';
    return text;
}

class FrameTable final : public QTableWidget {
public:
    /**
     * FrameTable() - 建立只读表格并支持多选行复制、跟随最新记录
     * @columns: 包含序号在内的初始列宽，单位为逻辑像素
     */
    explicit FrameTable(const QList<int> &columns)
    {
        setObjectName("FrameTable");
        setEditTriggers(NoEditTriggers);
        setSelectionBehavior(SelectRows);
        setSelectionMode(ExtendedSelection);
        setVerticalScrollMode(ScrollPerItem);
        verticalHeader()->hide();
        horizontalHeader()->setSectionsClickable(false);
        horizontalHeader()->setHighlightSections(false);
        setColumnCount(columns.size());
        for (int i = 0; i < columns.size(); ++i)
            setColumnWidth(i, columns[i]);
        auto *copy = new QShortcut(QKeySequence::Copy, this);
        copy->setContext(Qt::WidgetWithChildrenShortcut);
        connect(copy, &QShortcut::activated, this, &FrameTable::copyRows);
        latest_ = command("to_bottom", "PlotToBottom");
        latest_->setParent(this);
        latest_->hide();
        latest_->setAutoDefault(false);
        auto *bar = verticalScrollBar();
        connect(bar, &QScrollBar::valueChanged, this, [this, bar] {
            follow_ = bar->value() >= bar->maximum() - 2;
            positionButton();
        });
        connect(latest_, &QPushButton::clicked, this, [this] {
            follow_ = true;
            latest_->hide();
            QTimer::singleShot(0, this, &QTableWidget::scrollToBottom);
        });
    }

    /**
     * copyRows() - 复制选中行为制表符分隔的文本
     */
    void copyRows()
    {
        auto selected = selectionModel()->selectedRows();
        std::sort(selected.begin(), selected.end(), [](const QModelIndex &a, const QModelIndex &b) {
            return a.row() < b.row();
        });
        QStringList lines;
        for (const auto &index : selected) {
            QStringList values;
            for (int col = 0; col < columnCount(); ++col)
                values.append(item(index.row(), col)->text());
            lines.append(values.join('\t'));
        }
        if (!lines.isEmpty())
            QApplication::clipboard()->setText(lines.join('\n'));
    }

    /**
     * append() - 追加完整记录并维持 1000 行环形上限
     * @values: 除序号以外各列文本
     */
    void append(QStringList values)
    {
        const bool follow = follow_;
        const int previous = verticalScrollBar()->value();
        const int row = rowCount();
        values.prepend(QString::number(++sequence_));
        insertRow(row);
        for (int col = 0; col < values.size(); ++col)
            setItem(row, col, new QTableWidgetItem(values[col]));
        if (row == 1000)
            removeRow(0);
        if (follow)
            scrollToBottom();
        else if (row == 1000)
            verticalScrollBar()->setValue(qMax(0, previous - 1));
        follow_ = follow;
        positionButton();
    }

    /**
     * clearRows() - 清空数据并重新开始序号
     */
    void clearRows()
    {
        setRowCount(0);
        sequence_ = 0;
        follow_ = true;
        latest_->hide();
    }

    /**
     * saveCsv() - 以 UTF-8 BOM 保存表头和当前保留的记录
     * @path: 用户指定的目标路径
     *
     * Return: 空串表示成功，失败返回文件错误。
     */
    QString saveCsv(const QString &path) const
    {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write("\xef\xbb\xbf", 3) != 3)
            return file.errorString();
        for (int row = -1; row < rowCount(); ++row) {
            QByteArray line;
            for (int c = 0; c < columnCount(); ++c) {
                if (c)
                    line.append(',');
                line.append(csvPart((row < 0 ? horizontalHeaderItem(c) : item(row, c))->text()));
            }
            line.append("\r\n");
            if (file.write(line) != line.size())
                return file.errorString();
        }
        return file.commit() ? QString() : file.errorString();
    }

private:
    /**
     * positionButton() - 在可见区右下角定位回到底部按钮
     */
    void positionButton()
    {
        latest_->setVisible(!follow_ && verticalScrollBar()->maximum());
        if (follow_)
            return;
        latest_->adjustSize();
        auto box = viewport()->geometry();
        latest_->move(qMax(0, box.right() - latest_->width() - 13),
                      qMax(0, box.bottom() - latest_->height() - 11));
        latest_->raise();
    }

    /**
     * resizeEvent() - 在窗口大小变化后重新定位按钮
     * @event: Qt 提供的尺寸事件
     */
    void resizeEvent(QResizeEvent *event) override
    {
        QTableWidget::resizeEvent(event);
        if (latest_)
            positionButton();
    }

    QPushButton *latest_ = nullptr;
    bool follow_ = true;
    quint64 sequence_ = 0;
};
}

class FrameParser final : public QDialog {
public:
    /**
     * FrameParser() - 建立非模态规则、组帧诊断和结果表窗口
     * @parent: 主窗口
     * @tools: 与主窗口同寿命的帧控制器
     */
    FrameParser(QWidget *parent, FrameTools &tools) : QDialog(parent, Qt::Window), tools_(tools)
    {
        setObjectName("FrameParseDialog");
        setMinimumSize(620, 420);
        resize(900, 580);
        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(12, 12, 12, 12);
        root->setSpacing(6);
        auto *split = new QSplitter(Qt::Vertical);
        root->addWidget(split, 1);
        split->setObjectName("FrameSplit");
        split->setChildrenCollapsible(false);
        auto *top = new QWidget;
        auto *layout = new QVBoxLayout(top);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(6);
        auto *head = new QHBoxLayout;
        head->addWidget(textLabel("frame_rules", ""));
        head->addStretch();
        help_ = frameButton(head, "?", "FrameHelpBtn");
        help_->setFixedSize(26, 26);
        connect(help_, &QPushButton::clicked, this, [this] { frameHelp(this, "frame_help"); });
        layout->addLayout(head);
        auto *scroll = new QScrollArea;
        scroll->setObjectName("FrameRulesScroll");
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setMinimumHeight(54);
        scroll->viewport()->setAutoFillBackground(false);
        auto *host = new QWidget;
        column_ = new QVBoxLayout(host);
        column_->setContentsMargins(0, 0, 0, 0);
        column_->setSpacing(4);
        column_->addStretch();
        scroll->setWidget(host);
        host->setAutoFillBackground(false);
        layout->addWidget(scroll, 1);

        auto *box = new QFrame;
        box->setObjectName("FrameStreamBox");
        auto *stream = new QHBoxLayout(box);
        stream->setContentsMargins(8, 4, 8, 4);
        stream->setSpacing(6);
        stream->addWidget(enabled_ = new QCheckBox);
        enabled_->setObjectName("FrameStreamOn");
        stream->addWidget(header_ = new QLineEdit);
        header_->setMaximumWidth(96);
        stream->addWidget(textLabel("ar_frame_off", ""));
        stream->addWidget(offset_ = new QLineEdit);
        offset_->setMaximumWidth(40);
        stream->addWidget(width_ = new QComboBox);
        width_->addItems({"1", "2", "4"});
        stream->addWidget(endian_ = new QComboBox);
        endian_->addItems({"LE", "BE"});
        stream->addWidget(textLabel("ar_frame_extra", ""));
        stream->addWidget(extra_ = new QLineEdit);
        extra_->setMaximumWidth(40);
        stream->addWidget(udp_ = new QCheckBox);
        auto *copy = frameButton(stream, "frame_copy_ar");
        stream->addStretch();
        layout->addWidget(box);
        pending_.setSingleShot(true);
        pending_.setInterval(400);
        connect(&pending_, &QTimer::timeout, this, &FrameParser::commitStream);
        const auto schedule = [this] {
            if (!loading_)
                pending_.start();
        };
        for (auto *edit : {header_, offset_, extra_})
            connect(edit, &QLineEdit::textChanged, this, schedule);
        for (auto *combo : {width_, endian_})
            connect(combo, &QComboBox::currentIndexChanged, this, schedule);
        for (auto *check : {enabled_, udp_})
            connect(check, &QCheckBox::toggled, this, &FrameParser::commitStream);
        connect(copy, &QPushButton::clicked, this, [this] {
            auto cfg = loadJson(tools_.settings_.value("autoreply_frame")).object();
            cfg["on"] = true;
            cfg["udp_stream"] = udp_->isChecked();
            loadStream(cfg);
            commitStream();
        });
        auto *buttons = new QHBoxLayout;
        buttons->setSpacing(8);
        connect(frameButton(buttons, "frame_add_rule"), &QPushButton::clicked, this, [this] { addRule(); });
        connect(frameButton(buttons, "frame_apply", "PlotPrimaryBtn"), &QPushButton::clicked,
                this, &FrameParser::apply);
        buttons->addStretch();
        buttons->addWidget(mark_ = new QCheckBox);
        mark_->setObjectName("FrameHlChk");
        connect(mark_, &QCheckBox::toggled, this, [this](bool on) {
            if (loading_)
                return;
            tools_.marking_ = on;
            tools_.settings_.setValue("proto_highlight", on);
            if (!on)
                tools_.clearHighlights();
            else if (!tools_.sessions_.current().display.value("rx_hex").toBool())
                showNotice(this, trKey("proto_hl_need_hex"));
            else if (tools_.rules_.isEmpty())
                showNotice(this, trKey("proto_hl_no_rules"));
        });
        pause_ = frameButton(buttons, "plot_pause");
        connect(pause_, &QPushButton::clicked, this, [this] {
            paused_ = !paused_;
            pause_->setText(trKey(paused_ ? "plot_resume" : "plot_pause"));
        });
        connect(frameButton(buttons, "plot_clear"), &QPushButton::clicked, this, [this] {
            for (auto *table : std::as_const(tables_))
                table->clearRows();
        });
        connect(frameButton(buttons, "plot_export"), &QPushButton::clicked, this, &FrameParser::exportCsv);
        layout->addLayout(buttons);
        auto *diag = new QHBoxLayout;
        diag->setSpacing(8);
        diag->addWidget(status_ = new QLabel, 1);
        status_->setObjectName("FrameDiag");
        status_->setMinimumWidth(0);
        status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        connect(frameButton(diag, "frame_diag_reset"), &QPushButton::clicked, this, [this] {
            auto it = tools_.streams_.find(tools_.sessions_.current().id);
            if (it != tools_.streams_.end())
                it->stats = {};
            emit tools_.diagnosticsReset();
            diagnostics();
        });
        layout->addLayout(diag);
        connect(&ticker_, &QTimer::timeout, this, &FrameParser::diagnostics);
        tabs_ = new QTabWidget;
        tabs_->setObjectName("FrameTabs");
        split->addWidget(top);
        split->addWidget(tabs_);
        split->setStretchFactor(0, 0);
        split->setStretchFactor(1, 1);
        split->setSizes({165, 380});
        reload();
        refresh();
    }

    /**
     * reload() - 用当前配置重建规则编辑区和结果表
     */
    void reload()
    {
        pending_.stop();
        qDeleteAll(rows_);
        rows_.clear();
        for (auto line : tools_.rawRules_.split('\n')) {
            line = line.trimmed();
            if (line.isEmpty() || line.startsWith('#'))
                continue;
            const auto split = line.indexOf('|');
            addRule(split < 0 ? QString() : line.left(split).trimmed(), line.mid(split + 1).trimmed());
        }
        if (rows_.isEmpty())
            addRule();
        loadStream(tools_.cfg_);
        loading_ = true;
        mark_->setChecked(tools_.marking_);
        loading_ = false;
        buildTabs();
        diagnostics();
    }

    /**
     * refresh() - 应用当前主题和语言，保留结果表记录
     */
    void refresh()
    {
        refreshDialog(this, "frame_title", R"(
            QPushButton#PlotGhostBtn {background:[input_bg];color:[text];border:1px solid [separator];
                border-radius:6px;font-family:'Segoe UI';font-size:12px;padding:4px 12px;}
            QPushButton#PlotGhostBtn:hover, QPushButton#FrameDelBtn:hover {background:[ghost_hover];}
            QPushButton#PlotPrimaryBtn {background:[accent];color:white;border:0;border-radius:6px;
                font-family:'Segoe UI';font-size:12px;font-weight:bold;padding:4px 16px;}
            QPushButton#FrameDelBtn,QPushButton#FrameHelpBtn {background:transparent;color:[text_sec];
                border:1px solid [separator];border-radius:6px;font-size:13px;}
            QPushButton#FrameDelBtn:hover {color:[danger];}
            QPushButton#FrameHelpBtn {border-radius:13px;font-family:'Segoe UI';font-weight:bold;}
            QPushButton#PlotToBottom {background:[accent];color:white;border:0;border-radius:13px;
                padding:4px 12px;font-family:'Segoe UI';font-size:11px;}
            QCheckBox#FrameHlChk {color:[text];font-family:'Segoe UI';font-size:12px;spacing:5px;}
            QScrollArea#FrameRulesScroll,QFrame#FrameStreamBox {background:transparent;
                border:1px solid [separator];border-radius:6px;}
            QLabel#FrameDiag {color:[text_sec];font-family:'Segoe UI';font-size:11px;}
            QScrollArea#FrameRulesScroll > QWidget > QWidget, QWidget#FrameRuleRow {background:transparent;}
            QSplitter#FrameSplit::handle:vertical {height:5px;background:transparent;}
            QSplitter#FrameSplit::handle:vertical:hover {background:[accent];}
            QTabWidget::pane {border:1px solid [separator];border-radius:8px;top:-1px;}
            QTabBar::tab {background:[input_bg];color:[text_sec];padding:5px 12px;border:1px solid [separator];
                border-bottom:0;margin-right:2px;border-top-left-radius:6px;border-top-right-radius:6px;
                font-family:'Segoe UI';font-size:11px;}
            QTabBar::tab:selected {background:[card_bg];color:[text];}
            QTableWidget#FrameTable {background:[card_bg];color:[text];gridline-color:[separator];border:0;
                font-family:'Consolas';font-size:12px;outline:0;}
            QTableWidget#FrameTable::item {padding:2px 6px;}
            QTableWidget#FrameTable::item:selected {background:[accent];color:white;}
            QHeaderView::section {background:[input_bg];color:[text_sec];border:0;border-right:1px solid [separator];
                border-bottom:1px solid [separator];padding:4px 6px;font-family:'Segoe UI';font-size:11px;}
        )");
        help_->setToolTip(trKey("frame_help_btn"));
        pause_->setText(trKey(paused_ ? "plot_resume" : "plot_pause"));
        enabled_->setText(trKey("frame_stream_on"));
        enabled_->setToolTip(tipHtml(trKey("frame_stream_tip")));
        mark_->setText(trKey("proto_highlight"));
        mark_->setToolTip(tipHtml(trKey("proto_hl_tip")));
        udp_->setText(trKey("frame_udp_stream"));
        udp_->setToolTip(tipHtml(trKey("frame_udp_stream_tip")));
        header_->setPlaceholderText(trKey("frame_hdr"));
        for (auto *row : std::as_const(rows_)) {
            row->findChild<QLineEdit *>("RuleHeader")->setPlaceholderText(trKey("frame_hdr"));
            row->findChild<QLineEdit *>("RuleFields")->setPlaceholderText(trKey("frame_fields_ph"));
        }
        translateTabs();
        diagnostics();
    }

    /**
     * feed() - 匹配首条规则并追加总表与独立字段表
     * @data: 一个完整分析单元
     * @stats: 所属会话或离线样本的统计
     */
    void feed(const QByteArray &data, Frames::Diagnostics &stats)
    {
        const int i = matchingRule(tools_.rules_, data, stats);
        if (paused_ || i < 0)
            return;
        const auto &rule = tools_.rules_.at(i);
        const auto stamp = QTime::currentTime().toString("HH:mm:ss");
        QStringList summary;
        QStringList values{stamp};
        for (const auto &field : rule.fields) {
            const QString value = Frames::read(data, field);
            values.append(value);
            if (!value.isNull())
                summary.append(field.name + '=' + value);
        }
        if (summary.isEmpty())
            return;
        auto raw = QString::fromLatin1(data.toHex(' ').toUpper());
        tables_.first()->append({stamp, rule.label, summary.join(' '), raw});
        values.append(raw);
        tables_[i + 1]->append(values);
    }

    /**
     * flushPending() - 同步规则草稿，仅在组帧参数有变更时重配数据流
     */
    void flushPending()
    {
        saveRules();
        if (pending_.isActive())
            commitStream();
    }

    /**
     * commitStream() - 提交生效的组帧参数并清理旧规则残片
     */
    void commitStream()
    {
        if (loading_)
            return;
        pending_.stop();
        tools_.cfg_ = {{"on", enabled_->isChecked()}, {"udp_stream", udp_->isChecked()},
                       {"header", header_->text().trimmed()}, {"len_off", qMax(0, offset_->text().toInt())},
                       {"len_width", width_->currentText().toInt()}, {"len_be", endian_->currentIndex() == 1},
                       {"len_extra", qMax(0, extra_->text().toInt())},
                       {"max_frame", tools_.cfg_.value("max_frame").toInt(4096)}};
        saveJson(tools_.settings_, "stream_frame", QJsonDocument(tools_.cfg_));
        for (auto &stream : tools_.streams_)
            stream.configure(tools_.cfg_);
        diagnostics();
    }

private:
    /**
     * loadStream() - 恢复组帧选项，避免逐项写回
     * @cfg: 组帧配置
     */
    void loadStream(const QJsonObject &cfg)
    {
        loading_ = true;
        Frames::Stream stream;
        stream.configure(cfg);
        enabled_->setChecked(stream.on);
        header_->setText(cfg.value("header").toString());
        offset_->setText(QString::number(stream.offset));
        width_->setCurrentText(QString::number(stream.width));
        endian_->setCurrentIndex(stream.big);
        extra_->setText(QString::number(stream.extra));
        udp_->setChecked(stream.udp);
        loading_ = false;
    }

    /**
     * addRule() - 在规则列表末尾新增一行
     * @header: 可选的帧头前缀
     * @fields: 字段定义
     */
    void addRule(const QString &header = {}, const QString &fields = {})
    {
        auto *row = new QWidget;
        row->setObjectName("FrameRuleRow");
        auto *line = new QHBoxLayout(row);
        line->setContentsMargins(6, 3, 6, 3);
        line->setSpacing(6);
        auto *number = new QLabel(QString::number(rows_.size() + 1));
        number->setObjectName("FrameRuleNo");
        number->setMinimumWidth(18);
        line->addWidget(number);
        line->addWidget(textLabel("frame_hdr", ""));
        auto *prefix = new QLineEdit(header);
        prefix->setObjectName("RuleHeader");
        prefix->setMaximumWidth(96);
        prefix->setPlaceholderText(trKey("frame_hdr"));
        line->addWidget(prefix);
        line->addWidget(textLabel("frame_fld", ""));
        auto *edit = new QLineEdit(fields);
        edit->setObjectName("RuleFields");
        edit->setToolTip(Frames::types().join(' ') + " hexN strN · u8x → 0x69");
        edit->setPlaceholderText(trKey("frame_fields_ph"));
        line->addWidget(edit, 1);
        auto *erase = frameButton(line, "✕", "FrameDelBtn");
        erase->setFixedSize(26, 26);
        connect(erase, &QPushButton::clicked, this, [this, row] {
            rows_.removeOne(row);
            column_->removeWidget(row);
            row->hide();
            row->deleteLater();
            for (int i = 0; i < rows_.size(); ++i)
                rows_[i]->findChild<QLabel *>("FrameRuleNo")->setText(QString::number(i + 1));
            apply();
        });
        column_->insertWidget(rows_.size(), row);
        rows_.append(row);
    }

    /**
     * saveRules() - 保留未应用的编辑行，清除已迁移的单规则键
     */
    void saveRules()
    {
        QStringList lines;
        for (auto *row : std::as_const(rows_)) {
            const auto header = row->findChild<QLineEdit *>("RuleHeader")->text().trimmed();
            const auto fields = row->findChild<QLineEdit *>("RuleFields")->text().trimmed();
            if (!fields.isEmpty())
                lines.append(header.isEmpty() ? fields : header + " | " + fields);
        }
        tools_.rawRules_ = lines.join('\n');
        tools_.settings_.setValue("frame_rules", tools_.rawRules_);
        tools_.settings_.remove("frame_header");
        tools_.settings_.remove("frame_fields");
    }

    /**
     * apply() - 使所有合法规则生效并重建表格
     */
    void apply()
    {
        saveRules();
        QStringList invalid;
        tools_.rules_ = Frames::parse(tools_.rawRules_, &invalid);
        if (!invalid.isEmpty())
            showNotice(this, trKey("frame_rule_bad").replace("{line}", invalid.first()));
        buildTabs();
    }

    /**
     * translateTabs() - 更新结果标签和各列标题
     */
    void translateTabs()
    {
        tabs_->setTabText(0, trKey("frame_tab_all"));
        tables_.first()->setHorizontalHeaderLabels({"#", trKey("frame_col_time"), trKey("frame_col_rule"),
                                                    trKey("frame_col_fields"), trKey("frame_col_raw")});
        for (int i = 0; i < tools_.rules_.size(); ++i) {
            QStringList labels{"#", trKey("frame_col_time")};
            for (const auto &field : tools_.rules_.at(i).fields)
                labels.append(field.name);
            labels.append(trKey("frame_col_raw"));
            tables_[i + 1]->setHorizontalHeaderLabels(labels);
        }
    }

    /**
     * buildTabs() - 每条规则创建一张按字段分列的表
     */
    void buildTabs()
    {
        tabs_->clear();
        qDeleteAll(tables_);
        tables_.clear();
        tables_.append(new FrameTable({46, 80, 56, 280, 460}));
        tabs_->addTab(tables_.first(), trKey("frame_tab_all"));
        for (const auto &rule : std::as_const(tools_.rules_)) {
            QList<int> sizes{46, 80};
            for (int i = 0; i < rule.fields.size(); ++i)
                sizes.append(90);
            sizes.append(460);
            tables_.append(new FrameTable(sizes));
            tabs_->addTab(tables_.last(), rule.label);
        }
        for (auto *table : std::as_const(tables_)) {
            table->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(table, &QTableWidget::customContextMenuRequested, this, [this, table](QPoint pos) {
                QMenu menu(this);
                auto *copy = menu.addAction(trKey("ctx_copy"));
                auto *all = menu.addAction(trKey("ctx_select_all"));
                auto *paste = menu.addAction(uiLanguage() == "zh" ? "粘贴 HEX 样本" : uiLanguage() == "zh_tw" ? "貼上 HEX 樣本" : "Paste HEX sample");
                auto *choice = menu.exec(table->viewport()->mapToGlobal(pos));
                if (choice == copy)
                    table->copyRows();
                else if (choice == all)
                    table->selectAll();
                else if (choice == paste)
                    pasteSample();
            });
            auto *shortcut = new QShortcut(QKeySequence::Paste, table);
            shortcut->setContext(Qt::WidgetWithChildrenShortcut);
            connect(shortcut, &QShortcut::activated, this, &FrameParser::pasteSample);
        }
        translateTabs();
    }

    /**
     * pasteSample() - 用独立组帧缓存离线解析剪贴板 HEX，不写入会话或设备
     */
    void pasteSample()
    {
        const auto text = QApplication::clipboard()->text();
        QByteArray data;
        if (text.size() > 3 * 1024 * 1024 || !Frames::hexBytes(text, data) || data.isEmpty()) {
            showNotice(this, trKey("frame_rule_bad").replace("{line}", "HEX"));
            return;
        }
        Frames::Stream local;
        local.configure(tools_.cfg_);
        for (const auto &frame : local.feed(data, "Virtual", {}))
            feed(frame, local.stats);
        if (!local.stats.matched)
            showNotice(this, uiLanguage() == "zh" ? "没有匹配的帧" : uiLanguage() == "zh_tw" ? "沒有匹配的幀" : "No matching frame");
    }

    /**
     * exportCsv() - 将当前标签已有的记录保存到用户指定路径
     */
    void exportCsv()
    {
        auto *table = tables_.at(tabs_->currentIndex());
        if (!table->rowCount())
            return showNotice(this, trKey("plot_no_data"));
        const auto path = QFileDialog::getSaveFileName(this, trKey("frame_export_title"),
                                                       "frames.csv", "CSV (*.csv);;All Files (*)");
        if (path.isEmpty())
            return;
        const auto error = table->saveCsv(path);
        showNotice(this, error.isEmpty() ? trKey("saved_to").replace("{path}", path)
                                         : trKey("err_save_failed").replace("{e}", error));
    }

    /**
     * diagnostics() - 显示活动会话累计统计、最近异常及等待数据长度
     */
    void diagnostics()
    {
        if (!tools_.cfg_.value("on").toBool()) {
            status_->setText(trKey("frame_diag_chunk"));
            status_->setToolTip({});
            return;
        }
        const auto s = tools_.diagnostics();
        QString text = trKey("frame_diag_summary").replace("{chunks}", QString::number(s.chunks))
            .replace("{frames}", QString::number(s.frames)).replace("{matched}", QString::number(s.matched))
            .replace("{fields}", QString::number(s.fields));
        if (s.waiting)
            text += "  " + trKey("frame_diag_wait").replace("{waiting}", QString::number(s.waiting));
        if (!s.reason.isEmpty())
            text += "  " + trKey("frame_diag_" + s.reason).replace("{sample}", s.sample);
        if (s.skipped || s.bad || s.oversize || s.oob)
            text += "  " + trKey("frame_diag_counts").replace("{skip}", QString::number(s.skipped))
                .replace("{bad}", QString::number(s.bad)).replace("{over}", QString::number(s.oversize))
                .replace("{oob}", QString::number(s.oob));
        status_->setText(text);
        status_->setToolTip(text);
    }

    /**
     * showEvent() - 恢复定时诊断刷新
     * @event: Qt 显示事件
     */
    void showEvent(QShowEvent *event) override
    {
        QDialog::showEvent(event);
        ticker_.start(500);
        diagnostics();
    }

    /**
     * hideEvent() - 暂停刷新并提交正在编辑的组帧参数
     * @event: Qt 隐藏事件
     */
    void hideEvent(QHideEvent *event) override
    {
        ticker_.stop();
        flushPending();
        QDialog::hideEvent(event);
    }

    FrameTools &tools_;
    QTimer ticker_, pending_;
    QVBoxLayout *column_;
    QList<QWidget *> rows_;
    QList<FrameTable *> tables_;
    QTabWidget *tabs_;
    QPushButton *help_, *pause_;
    QCheckBox *enabled_, *udp_, *mark_;
    QLineEdit *header_, *offset_, *extra_;
    QComboBox *width_, *endian_;
    QLabel *status_;
    bool loading_ = false, paused_ = false;
};


FrameTools::FrameTools(QWidget *parent, QSettings &settings, SessionStore &sessions, ModbusEngine *engine)
    : QObject(parent), window_(parent), settings_(settings), sessions_(sessions)
{
    reload();
    if (engine) {
        connect(engine, &ModbusEngine::analysisInput, this, &FrameTools::received);
    } else {
        connect(&sessions_, &SessionStore::traffic, this, [this](int index, bool tx, const QByteArray &data) {
            if (!tx)
                received(index, data, false);
        });
    }
    connect(&sessions_, &SessionStore::changed, this, &FrameTools::prune);
    connect(&sessions_, &SessionStore::linkUpdated, this, &FrameTools::prune);
}

FrameTools::~FrameTools()
{
    delete parser_;
    delete builder_;
}

void FrameTools::showBuilder()
{
    if (!builder_)
        builder_ = new FrameBuilder(window_, settings_, sessions_, *this);
    if (window_->testAttribute(Qt::WA_DontShowOnScreen))
        builder_->setAttribute(Qt::WA_DontShowOnScreen);
    builder_->showNormal();
    builder_->raise();
    builder_->activateWindow();
}

void FrameTools::showParser()
{
    if (!parser_)
        parser_ = new FrameParser(window_, *this);
    if (window_->testAttribute(Qt::WA_DontShowOnScreen))
        parser_->setAttribute(Qt::WA_DontShowOnScreen);
    parser_->showNormal();
    parser_->raise();
    parser_->activateWindow();
}

void FrameTools::flushPending()
{
    if (parser_ && parser_->isVisible())
        parser_->flushPending();
}

void FrameTools::reload()
{
    clearHighlights();
    rawRules_ = settings_.value("frame_rules").toString();
    if (rawRules_.isEmpty() && !settings_.value("frame_fields").toString().trimmed().isEmpty())
        rawRules_ = settings_.value("frame_header").toString() + " | " + settings_.value("frame_fields").toString();
    rules_ = Frames::parse(rawRules_);
    marking_ = settings_.value("proto_highlight", false).toBool();
    cfg_ = loadJson(settings_.value("stream_frame")).object();
    streams_.clear();
    generations_.clear();
    if (builder_)
        builder_->reload();
    if (parser_)
        parser_->reload();
}

void FrameTools::refresh()
{
    if (builder_)
        builder_->refresh();
    if (parser_)
        parser_->refresh();
}

bool FrameTools::splitting() const
{
    Frames::Stream stream;
    stream.configure(cfg_);
    return stream.on && !stream.header.isEmpty();
}

Frames::Diagnostics FrameTools::diagnostics() const
{
    const auto stream = streams_.constFind(sessions_.current().id);
    return stream == streams_.cend() ? Frames::Diagnostics{} : stream->stats;
}

bool FrameTools::hasAnalysis() const
{
    const auto stream = streams_.constFind(sessions_.current().id);
    return !rules_.isEmpty() || (stream != streams_.cend() && stream->on && !stream->header.isEmpty());
}

bool FrameTools::highlighting() const
{
    return marking_ && !rules_.isEmpty();
}

void FrameTools::highlight(QTextCursor cursor, int bodyStart, const QByteArray &data)
{
    if (!highlighting() || cursor.isNull() || bodyStart < 0)
        return;
    static const QColor palette[] = {QColor("#4C8DFF"), QColor("#34C759"), QColor("#FF9F0A"), QColor("#FF375F"),
                                     QColor("#AF52DE"), QColor("#5AC8FA"), QColor("#FFD60A"), QColor("#FF6482")};
    for (const auto &rule : std::as_const(rules_)) {
        if (!data.startsWith(rule.header))
            continue;
        for (int i = 0; i < rule.fields.size(); ++i) {
            const auto &field = rule.fields.at(i);
            const auto value = Frames::read(data, field);
            if (value.isNull())
                continue;
            const qint64 first = bodyStart + qint64(field.offset) * 3;
            const qint64 end = first + qint64(field.size) * 3 - 1;
            if (end >= cursor.document()->characterCount())
                continue;
            cursor.setPosition(int(first));
            cursor.setPosition(int(end), QTextCursor::KeepAnchor);
            cursor.setKeepPositionOnInsert(true);
            const auto color = palette[i % 8];
            QTextCharFormat format;
            format.setBackground(color);
            format.setForeground(0.299 * color.red() + 0.587 * color.green() + 0.114 * color.blue() > 140
                                 ? QColor("#1C1C1E") : QColor(Qt::white));
            format.setToolTip(tipHtml(rule.label + " · " + field.name + '=' + value));
            if (marks_.size() >= 3000) {
                auto old = marks_.takeFirst();
                if (!old.first.isNull() && old.first.hasSelection())
                    old.first.setCharFormat(old.second);
            }
            marks_.append(qMakePair(cursor, cursor.charFormat()));
            cursor.mergeCharFormat(format);
        }
        break;
    }
}

/**
 * clearHighlights() - 撤销标注并保留原 HEX 属性和角色
 */
void FrameTools::clearHighlights()
{
    while (!marks_.isEmpty()) {
        auto old = marks_.takeLast();
        if (!old.first.isNull() && old.first.hasSelection())
            old.first.setCharFormat(old.second);
    }
}

/**
 * received() - 将接收副本送入独立的分析路径
 * @index: 接收会话下标
 * @data: 原始块，不包含上一个块的残片
 * @pending: 收到此块时主站是否正在等待同会话响应
 */
void FrameTools::received(int index, const QByteArray &data, bool pending)
{
    const auto &session = sessions_.at(index);
    auto &stream = streams_[session.id];
    if (!generations_.contains(session.id) || generations_.value(session.id) != session.generation) {
        stream = {};
        stream.configure(cfg_);
        generations_[session.id] = session.generation;
    }
    const auto peer = session.frames.isEmpty() ? QString() : session.frames.constLast().peer;
    const auto units = stream.feed(data, session.protocol, peer);
    if (session.protocol == "Serial" && stream.on && !stream.header.isEmpty())
        sessions_.noteEvent(index, SessionStore::Event::ProtocolFrame, units.size());
    if (parser_ && parser_->isVisible() && sessions_.currentIndex() == index) {
        for (const auto &unit : units)
            parser_->feed(unit, stream.stats);
    } else if (!rules_.isEmpty()) {
        for (const auto &unit : units)
            matchingRule(rules_, unit, stream.stats);
    }
    for (const auto &unit : units)
        emit frameReady(index, unit, pending);
}

/**
 * prune() - 清理失效会话、连接代次和已离开的 TCP 对端
 */
void FrameTools::prune()
{
    QSet<QString> valid;
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto &session = sessions_.at(i);
        if (generations_.value(session.id) != session.generation)
            continue;
        valid.insert(session.id);
        if (session.protocol == "TCP Server") {
            auto stream = streams_.find(session.id);
            if (stream != streams_.end())
                stream->tails.removeIf([&session](auto it) { return !session.peers.contains(it.key()); });
        }
    }
    for (const auto &id : generations_.keys()) {
        if (!valid.contains(id)) {
            generations_.remove(id);
            streams_.remove(id);
        }
    }
}

void FrameTools::closeWindows()
{
    if (builder_)
        builder_->close();
    if (parser_)
        parser_->close();
}
