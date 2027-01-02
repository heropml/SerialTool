/*
 * modbus_tools.cpp - 编排单次、周期读写及从机规则编辑，独立于协议字节处理
 *
 * 界面按原版全局行号回填结果，草稿期间不使用旧行号。
 */
#include "ui/modbus_tools.h"
#include "ui/resources.h"
#include "modbus/modbus_codec.h"
#include "modbus/modbus_engine.h"
#include "session/session_store.h"
#include <algorithm>
#include <utility>
#include <QCheckBox>
#include <QComboBox>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSplitter>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>

namespace {
const QList<QPair<int, QString>> functions{
    {1, "mbm_f1"}, {2, "mbm_f2"}, {3, "mbm_f3"}, {4, "mbm_f4"}, {5, "mbm_f5"}, {6, "mbm_f6"},
    {15, "mbm_f7"}, {16, "mbm_f8"}, {8, "mbm_f8d"}, {11, "mbm_f11"}, {17, "mbm_f17"},
    {22, "mbm_f22"}, {23, "mbm_f23"}, {43, "mbm_f43"}};
const QList<int> minimums{80, 44, 92, 50, 100, 50, 80};

/**
 * jsonText() - 将编辑结果保存为兼容旧版的 JSON 字符串
 * @value: 可持久化的列表或配置对象
 *
 * Return: 无缩进 UTF-8 内容转成的字符串。
 */
QString jsonText(const QVariant &value)
{
    return QString::fromUtf8(QJsonDocument::fromVariant(value).toJson(QJsonDocument::Compact));
}

/**
 * number() - 使用轮询表与组帧共用的整数规则校验编辑值
 * @text: 待转换的原始输入
 * @fallback: 空白、格式错误或溢出时的返回值
 *
 * Return: 有符号整数或指定回退值。
 */
int number(QString text, int fallback = -1)
{
    bool ok;
    const int value = Modbus::parseInteger(text, &ok);
    return ok ? value : fallback;
}

/**
 * joinValues() - 还原寄存器值列表的编辑文本
 * @list: 整数列表
 * @sep: 分隔符
 *
 * Return: 按原顺序连接的字符串。
 */
QString joinValues(const QVariantList &list, const QString &sep = ", ")
{
    QStringList parts;
    for (const auto &v : list)
        parts << (v.isNull() || v.toString() == "-1" ? QStringLiteral("?") : v.toString());
    return parts.join(sep);
}

/**
 * quantity() - 按所选功能展示数量、写值或复合参数
 * @r: 已保存的规则
 *
 * Return: 编辑框中的原始文字。
 */
QString quantity(const QVariantMap &r)
{
    const int fc = r.value("func", 3).toInt();
    if (r.contains("draft_qty"))
        return r.value("draft_qty").toString();
    const auto qty = r.value("qty", 1).toString();
    if (fc <= 4)
        return qty;
    if (fc == 15 || fc == 16)
        return joinValues(r.value("wvals").toList());
    if (fc == 23) {
        const auto wa = r.value("write_addr", r.value("rw").toMap().value("write_addr", r.value("addr")));
        return qty + " @ " + joinValues({wa}) + " : " + joinValues(r.value("wvals").toList(), " ");
    }
    if (fc == 8 || fc == 22 || fc == 43) {
        auto a = r.value("diag_sub", fc == 8 ? 0 : fc == 22 ? 65535 : 1);
        auto b = r.value("diag_data", r.value("wval", 0));
        if (fc != 8) {
            a = r.value(fc == 22 ? "and_mask" : "read_code", a);
            b = r.value(fc == 22 ? "or_mask" : "object_id", b);
        }
        return joinValues({a, b}, ":");
    }
    return r.value("wval").toString();
}

/**
 * parseRule() - 在提交前完整检查单行，包括多值写入和读写组合
 * @fc: 下拉框的功能码值
 * @unit: 从机地址或 TCP 单元号
 * @address: 读或写起始地址
 * @raw: 数量及附加参数编辑框内容
 * @period: 轮询间隔，毫秒
 *
 * Return: 规范化规则，输入不合法返回空对象且不发送部分内容。
 */
QVariantMap parseRule(int fc, int unit, int address, QString raw, int period)
{
    if (unit < 0 || unit > 255 || address < 0 || address > 65535 || period < 20)
        return {};
    QVariantMap r{{"enabled", true}, {"func", fc}, {"unit", unit}, {"addr", address},
                  {"period", period}, {"qty", 1}};
    raw = raw.trimmed();
    const int val = number(raw);
    if (fc <= 4) {
        if (val < 1 || val > (fc <= 2 ? 2000 : 125) || address + val > 65536)
            return {};
        r["qty"] = val;
    } else if (fc == 5 || fc == 6) {
        if (val < 0 || val > (fc == 5 ? 1 : 65535))
            return {};
        r["wval"] = val;
    } else if (fc == 8 || fc == 22 || fc == 43) {
        const bool colon = raw.contains(':');
        const auto left = (colon ? raw.section(':', 0, 0) : fc == 43 ? raw : QString()).trimmed();
        const auto right = (colon ? raw.section(':', 1) : fc == 43 ? QString() : raw).trimmed();
        const int first = left.isEmpty() ? (fc == 43 ? 1 : fc == 22 ? 65535 : 0) : number(left);
        const int second = right.isEmpty() ? 0 : number(right);
        const int limit = fc == 43 ? 255 : 65535;
        if (first < 0 || first > limit || second < 0 || second > limit)
            return {};
        r["diag_sub"] = first;
        r["diag_data"] = second;
        r["wval"] = fc == 22 ? first : second;
        if (fc != 8) {
            r[fc == 22 ? "and_mask" : "read_code"] = first;
            r[fc == 22 ? "or_mask" : "object_id"] = second;
        }
    } else if (fc == 15 || fc == 16 || fc == 23) {
        const QRegularExpression sep("[,\\s]+");
        int wa = address;
        if (fc == 23) {
            int count;
            if (raw.contains('@') && raw.indexOf(':') > raw.indexOf('@')) {
                count = number(raw.section('@', 0, 0));
                wa = number(raw.section('@', 1).section(':', 0, 0));
                raw = raw.section(':', 1);
            } else {
                auto words = raw.split(sep, Qt::SkipEmptyParts);
                if (words.size() < 2)
                    return {};
                count = number(words.takeFirst());
                raw = words.join(" ");
            }
            if (count < 1 || count > 125 || address + count > 65536 || wa < 0 || wa > 65535)
                return {};
            r["qty"] = count;
            r["write_addr"] = wa;
        }
        QVariantList values;
        for (const auto &word : raw.split(sep, Qt::SkipEmptyParts)) {
            const int v = number(word);
            if (v < 0 || v > (fc == 15 ? 1 : 65535))
                return {};
            values << v;
        }
        if (values.isEmpty() || values.size() > (fc == 15 ? 1968 : fc == 16 ? 123 : 121)
            || wa + values.size() > 65536)
            return {};
        r["wvals"] = values;
        if (fc != 23)
            r["qty"] = int(values.size());
    }
    return r;
}

/**
 * hexWord() - 生成四位大写寄存器值
 * @v: 16 位无符号数
 *
 * Return: 不含前缀的十六进制文字。
 */
QString hexWord(const QVariant &v)
{
    return QString::number(v.toUInt(), 16).toUpper().rightJustified(4, '0');
}

/**
 * formatResult() - 按原版同时显示十进制、十六进制和诊断字段
 * @data: 引擎发出的已解码结果
 * @fc: 原请求功能码
 *
 * Return: 成功结果或翻译后的错误原因。
 */
QString formatResult(const QVariantMap &data, int fc)
{
    const auto status = data.value("status").toString();
    if (status != "mbm_st_ok")
        return trKey(status).replace("{code}", data.value("exception").toString());
    if (data.contains("regs")) {
        const auto regs = data.value("regs").toList();
        QStringList hex;
        for (const auto &v : regs)
            hex << hexWord(v);
        return joinValues(regs, " ") + "  (0x " + hex.join(" ") + ")";
    }
    if (data.contains("bits")) {
        QStringList bits;
        for (const auto &v : data.value("bits").toList())
            bits << (v.toBool() ? "1" : "0");
        return bits.join(" ");
    }
    if (data.contains("echo")) {
        const auto pair = data.value("echo").toList();
        const bool multi = fc == 15 || fc == 16;
        return trKey(multi ? "mbm_st_written_multi" : "mbm_st_written")
            .replace("{addr}", pair.value(0).toString()).replace(multi ? "{n}" : "{val}", pair.value(1).toString());
    }
    if (data.contains("diag")) {
        const auto pair = data.value("diag").toList();
        return trKey("mbm_st_diag").replace("{sub}", pair.value(0).toString())
            .replace("{val}", pair.value(1).toString() + " (0x" + hexWord(pair.value(1)) + ")");
    }
    if (data.contains("event_count"))
        return trKey("mbm_st_events").replace("{status}", data.value("event_status").toString())
            .replace("{n}", data.value("event_count").toString());
    if (data.contains("server_id"))
        return trKey("mbm_st_serverid").replace("{sid}", SessionStore::decodeText(data.value("server_id").toByteArray(), "ascii"))
            .replace("{run}", trKey(data.value("run").toBool() ? "mbm_st_run_on" : "mbm_st_run_off"));
    if (data.contains("mask")) {
        const auto mask = data.value("mask").toList();
        return trKey("mbm_st_mask").replace("{addr}", mask.value(0).toString())
            .replace("{aand:04X}", hexWord(mask.value(1))).replace("{oor:04X}", hexWord(mask.value(2)));
    }
    if (data.contains("device_id")) {
        const auto device = data.value("device_id").toMap();
        const auto objects = device.value("objects").toMap();
        QStringList text;
        for (int i = 0; i < 256; ++i) {
            const auto key = QString::number(i);
            if (objects.contains(key))
                text << key + "=" + QString::fromUtf8(objects.value(key).toByteArray());
        }
        return trKey("mbm_st_devid").replace("{code}", device.value("read_code").toString())
            .replace("{objs}", text.isEmpty() ? "-" : text.join("; "));
    }
    return trKey("mbm_st_ok");
}

/**
 * dialogStyle() - 叠加原版列表窗的按钮、拖动条和状态栏样式
 * @slave: 从机编辑器使用更大的按钮边距
 *
 * Return: 按当前皮肤组合的样式表。
 */
QString dialogStyle(bool slave)
{
    QString style = uiColor("dialog_style");
    style += toolStyle(QStringLiteral(R"(
        QPushButton#PlotGhostBtn { background-color:%1; color:%2; border:1px solid %3;
            border-radius:6px; font-family:'Segoe UI'; font-size:12px; padding:%4; }
        QPushButton#PlotGhostBtn:hover { background-color:%5; }
        QPushButton#ArDelBtn, QPushButton#ArHelpBtn { background:transparent; color:%6;
            border:1px solid %3; border-radius:6px; font-size:13px; padding:0; }
        QPushButton#ArDelBtn:hover { background-color:%5; color:%7; }
        QPushButton#ArHelpBtn {border-radius:12px; font-family:'Segoe UI'; font-weight:bold;}
        QPushButton#ArHelpBtn:hover {background-color:%5; color:%8;}
        QLabel#ArDesc, QLabel#ArCsHint { color:%6; font-size:11px; }
        QLabel#MbmVal { color:%2; font-family:'Consolas'; font-size:12px; }
        QLabel#MbmSt { color:%6; font-size:12px; }
        QScrollArea#ArScroll { background:transparent; border:1px solid %3; border-radius:6px; }
        QScrollArea#ArScroll > QWidget > QWidget, QWidget#ArRow { background:transparent; }
        QSplitter#MbmSplit::handle {background:%3; margin:4px 1px; border-radius:2px;}
        QSplitter#MbmSplit::handle:hover {background:%8;}
    )")).arg(uiColor("input_bg"), uiColor("text"), uiColor("separator"), slave ? "5px 16px 4px 16px" : "4px 12px 3px 12px",
            uiColor("ghost_hover"), uiColor("text_sec"), uiColor("danger"), uiColor("accent"));
#ifdef Q_OS_WIN
    if (slave)
        style += "QLabel#ArCsHint {margin-top:-1px; margin-bottom:-1px;}"
                 "QLabel#ArCsHint[opening=\"true\"] {margin:-1px 0 1px 0;}";
#endif
    if (!slave)
        style += QStringLiteral("QCheckBox#ArEnable {font-size:13px; font-weight:bold;}"
                                "QCheckBox::indicator {width:15px; height:15px;}"
                                "QCheckBox::indicator:checked {border:2px solid %1;}")
                     .arg(uiColor("accent_hover"));
    return style;
}

/**
 * button() - 创建可按翻译键检索的操作按钮
 * @key: 语言键或固定符号
 * @name: 原版样式选择器
 *
 * Return: 由外层布局接管的按钮。
 */
QPushButton *button(const QString &key, const QString &name = "PlotGhostBtn")
{
    auto *btn = new QPushButton(trKey(key));
    btn->setObjectName(name);
    btn->setProperty("mbKey", key);
    btn->setAutoDefault(false);
    if (name == "ArDelBtn")
        btn->setFixedSize(26, 26);
    return btn;
}

/**
 * label() - 创建可随窗口语言更新的标签
 * @key: 语言资源键
 * @name: 样式选择器
 *
 * Return: 由布局接管的标签。
 */
QLabel *label(const QString &key, const QString &name = {})
{
    auto *item = new QLabel(trKey(key));
    item->setObjectName(name);
    item->setProperty("mbKey", key);
    return item;
}

/**
 * edit() - 构造固定或自适应宽度的文本框
 * @key: 自动化对象名
 * @value: 初始值
 * @width: 像素宽度，零表示自动
 *
 * Return: 由布局接管的输入框。
 */
QLineEdit *edit(const QString &key, const QVariant &value, int width = 0)
{
    auto *item = new QLineEdit(value.toString());
    item->setObjectName(key);
    if (width)
        item->setFixedWidth(width);
    return item;
}

/**
 * serverField() - 展示从机标识并保存未编辑的二进制原件
 * @key: 编辑控件对象名
 * @value: 从机配置中的字符串或字节数组
 * @width: 编辑框宽度，单位为逻辑像素
 *
 * Return: 由调用方布局接管的输入框。
 */
QLineEdit *serverField(const QString &key, const QVariant &value, int width)
{
    if (value.typeId() != QMetaType::QVariantList)
        return edit(key, value, width);
    auto *field = edit(key, QString::fromUtf8(Modbus::serverId(value)), width);
    field->setProperty("originalBytes", value);
    return field;
}

/**
 * saveServer() - 未编辑标识时保留原始字节数组，防止非 UTF-8 标识被改写
 * @config: 要写入从机标识的配置
 * @field: 对应顶层从机或子站的标识编辑框
 */
void saveServer(QVariantMap &config, const QLineEdit *field)
{
    const auto original = field->property("originalBytes");
    if (original.isValid() && field->text() == QString::fromUtf8(Modbus::serverId(original)))
        config["server_id"] = original;
    else if (!field->text().trimmed().isEmpty())
        config["server_id"] = field->text().trimmed();
}

/**
 * rowHost() - 构造带末尾弹簧的滚动列表
 * @root: 列表所属布局
 * @height: 像素高度，零为可伸展
 *
 * Return: 容纳所有可编辑行的纵向布局。
 */
QVBoxLayout *rowHost(QVBoxLayout *root, int height = 0)
{
    auto *host = new QWidget;
    auto *layout = new QVBoxLayout(host);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    layout->addStretch();
    auto *area = new QScrollArea;
    area->setObjectName("ArScroll");
    area->setWidget(host);
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    if (height)
        area->setFixedHeight(height);
    else
        area->setMinimumHeight(70);
    root->addWidget(area, height ? 0 : 1);
    return layout;
}

/**
 * helpButton() - 给主从窗口添加统一的可滚动帮助
 * @row: 标题栏布局
 * @prefix: 说明标题和正文资源键前缀
 */
void helpButton(QHBoxLayout *row, const QString &prefix)
{
    auto *btn = button("?", "ArHelpBtn");
    btn->setFixedSize(prefix == "mbm" ? QSize(26, 26) : QSize(24, 24));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setToolTip(trKey("mbm_help_btn"));
    row->addWidget(btn);
    QObject::connect(btn, &QPushButton::clicked, btn, [btn, prefix] {
        QDialog dlg(btn->window());
        dlg.setWindowTitle(trKey(prefix + "_help_title"));
        dlg.resize(640, 460);
        auto *root = new QVBoxLayout(&dlg);
        auto *text = label(prefix + "_help");
        text->setText(text->text().replace("{{", "{").replace("}}", "}"));
        text->setWordWrap(true);
        text->setAlignment(Qt::AlignTop | Qt::AlignLeft);
        text->setTextInteractionFlags(Qt::TextSelectableByMouse);
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setWidget(text);
        root->addWidget(scroll, 1);
        auto *close = button("dlg_close");
        QObject::connect(close, &QPushButton::clicked, &dlg, &QDialog::accept);
        root->addWidget(close, 0, Qt::AlignRight);
        dlg.exec();
    });
}

/**
 * functionBox() - 填入原版顺序的 Modbus 功能下拉
 * @code: 默认功能码
 * @single: 单次模式仅允许前六种功能
 *
 * Return: 由调用方布局接管的下拉框。
 */
QComboBox *functionBox(int code, bool single)
{
    auto *box = new QComboBox;
    box->setObjectName(single ? "mbm_os_func" : "mbm_func");
    for (const auto &item : functions.mid(0, single ? 6 : -1))
        box->addItem(trKey(item.second), item.first);
    const int index = box->findData(code);
    box->setCurrentIndex(index < 0 ? 2 : index);
    return box;
}
}

ModbusTools::ModbusTools(QWidget *parent, QSettings &settings, SessionStore &sessions, ModbusEngine &engine)
    : QDialog(parent, Qt::Window | Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint
                      | Qt::WindowSystemMenuHint | Qt::WindowTitleHint),
      settings_(settings), sessions_(sessions), engine_(engine)
{
    setObjectName("ModbusMasterDialog");
    reload();
    connect(&sessions, &SessionStore::changed, this, &ModbusTools::updateSessions);
    connect(&sessions, &SessionStore::linkUpdated, this, &ModbusTools::updateSessions);
    connect(&engine, &ModbusEngine::result, this, &ModbusTools::showResult);
    connect(&engine, &ModbusEngine::finished, this, [this](const QString &id, const QString &owner) {
        if (owner == "oneshot" && shots_.value(id) == trKey("mbm_os_running"))
            shots_[id] = trKey("mbm_os_cancelled");
        QTimer::singleShot(0, this, &ModbusTools::paintResults);
    });
}

void ModbusTools::reload()
{
    auto &sessions = sessions_;
    rules_.clear();
    views_.clear();
    view_.clear();
    enabled_.clear();
    results_.clear();
    shots_.clear();
    slaveModes_.clear();
    const auto read = [this](const QString &key) {
        return QJsonDocument::fromJson(settings_.value(key).toString().toUtf8()).toVariant();
    };
    for (const auto &rule : read("modbus_master").toList())
        if (rule.canConvert<QVariantMap>())
            rules_ << Modbus::normalizePoll(rule.toMap());
    slave_ = Modbus::normalizeSlave(read("autoreply_modbus").toMap());
    views_ << QString();
    for (const auto &entry : read("modbus_master_views").toList()) {
        const auto name = entry.toString().left(40);
        if (!name.isEmpty() && !views_.contains(name))
            views_ << name;
        if (views_.size() == 33)
            break;
    }
    for (const auto &rule : std::as_const(rules_))
        views_ << rule.toMap().value("group").toString();
    views_.removeDuplicates();
    variant_ = settings_.value("modbus_master_variant").toString();
    echo_ = settings_.value("modbus_master_echo", false).toBool();
    for (int i = 0; i < sessions.count(); ++i) {
        const auto &session = sessions.at(i);
        const auto &options = session.otherPreferences;
        const bool legacy = sessions.count() == 1 && settings_.value("modbus_master_on", false).toBool();
        const bool wanted = options.value("mbm_wanted").toBool(options.value("mbm_enabled").toBool(legacy));
        if (wanted && !session.open && !options.value("ar_enabled").toBool())
            enabled_.insert(session.id);
    }
    if (tabs_)
        rebuild();
    refresh();
}

void ModbusTools::showMaster()
{
    if (!tabs_)
        build();
    refresh();
    showNormal();
    raise();
    activateWindow();
}

/**
 * build() - 按旧版布局构造主站顶栏、单次控制、视图与共享分栏
 */
void ModbusTools::build()
{
    setMinimumSize(820, 360);
    resize(1040, 460);
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(6);
    auto *top = new QHBoxLayout;
    root->addLayout(top);
    top->setContentsMargins(9, 0, 0, 0);
    top->addWidget(on_ = new QCheckBox);
    on_->setObjectName("ArEnable");
    top->addSpacing(14);
    top->addWidget(label("mbm_variant"));
    top->addWidget(transport_ = new QComboBox);
    transport_->setObjectName("mbm_variant");
    transport_->setFixedWidth(150);
    for (const auto &name : QStringList{"", "rtu", "tcp", "ascii"})
        transport_->addItem("", name);
    top->addSpacing(14);
    top->addWidget(localEcho_ = new QCheckBox);
    localEcho_->setObjectName("mbm_echo");
    top->addStretch();
    top->addWidget(apply_ = button("mbm_apply"));
    auto *add = button("mbm_add");
    top->addWidget(add);
    helpButton(top, "mbm");

    auto *once = new QHBoxLayout;
    once->setContentsMargins(9, 0, 0, 0);
    once->setSpacing(6);
    root->addLayout(once);
    once->addWidget(label("mbm_os_label", "ArDesc"));
    once->addWidget(unit_ = edit("mbm_os_unit", 1, 44));
    once->addWidget(function_ = functionBox(3, true));
    function_->setMinimumWidth(120);
    once->addWidget(address_ = edit("mbm_os_addr", 0, 64));
    once->addWidget(qty_ = edit("mbm_os_qty", 1, 88));
    once->addWidget(run_ = button("mbm_os_run"));
    once->addWidget(cancel_ = button("mbm_os_cancel"));
    once->addWidget(result_ = label("", "ArDesc"), 1);
    result_->setMinimumWidth(160);
    result_->setProperty("mbKey", QVariant());
    result_->setTextFormat(Qt::PlainText);
    result_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *views = new QHBoxLayout;
    root->addLayout(views);
    views->addWidget(tabs_ = new QTabBar, 1);
    tabs_->setDrawBase(false);
#ifdef Q_OS_WIN
    tabs_->setFixedHeight(28);
#endif
    auto *plus = button("+");
    auto *minus = button("-");
    for (auto *b : {plus, minus}) {
        b->setFixedWidth(28);
        views->addWidget(b);
    }
    auto *hint = label("mbm_hint", "ArDesc");
    hint->setContentsMargins(9, 0, 0, 0);
    hint->setWordWrap(true);
    root->addWidget(hint);
    auto *header = new QWidget;
    auto *line = new QHBoxLayout(header);
    line->setContentsMargins(10, 1, 7, 2);
    line->setSpacing(6);
    line->addWidget(new QLabel);
    line->itemAt(0)->widget()->setFixedWidth(22);
    for (const auto &width : settings_.value("modbus_master_split").toString().split(','))
        widths_ << width.toInt();
    if (widths_.size() != 7 || std::any_of(widths_.cbegin(), widths_.cend(), [](int n) { return n < 1; }))
        widths_ = {130, 64, 120, 70, 200, 70, 170};
    line->addWidget(header_ = splitter(), 1);
    for (const auto &key : QStringList{"name", "unit", "func", "addr", "qty", "period", "value"}) {
        auto *field = label("mbm_col_" + key);
        field->setMinimumWidth(minimums.at(header_->count()));
        header_->addWidget(field);
    }
    header_->setSizes(widths_);
    auto *status = label("mbm_col_status");
    status->setFixedWidth(120);
    line->addWidget(status);
    auto *blank = new QWidget;
    blank->setFixedWidth(26);
    line->addWidget(blank);
    root->addWidget(header);
    rows_ = rowHost(root);
    auto *bar = findChild<QScrollArea *>("ArScroll")->verticalScrollBar();
    connect(bar, &QScrollBar::rangeChanged, this, [line, bar](int lo, int hi) {
        line->setContentsMargins(10, 1, 7 + (hi > lo ? bar->sizeHint().width() : 0), 2);
    });
    connect(on_, &QCheckBox::toggled, this, [this](bool checked) {
        const auto id = sessions_.current().id;
        if (engine_.owner(id) == "scan" || engine_.owner(id) == "oneshot" || (checked && dirty_)) {
            notice(trKey(dirty_ ? "mbm_apply_first" : "mbm_os_failed"));
        } else if (checked) {
            sessions_.current().otherPreferences["ar_enabled"] = false;
            updateSessions();
            enabled_.insert(id);
            activate(id);
        } else {
            enabled_.remove(id);
            engine_.stop(id);
            results_.remove(id);
        }
        save();
        paintResults();
        emit stateChanged();
    });
    connect(transport_, &QComboBox::currentIndexChanged, this, [this] {
        if (dirty_ || busy()) {
            notice(trKey(dirty_ ? "mbm_apply_first" : "mbm_os_failed"));
            refresh();
            return;
        }
        variant_ = transport_->currentData().toString();
        restart();
    });
    connect(localEcho_, &QCheckBox::toggled, this, [this](bool value) {
        if (dirty_ || busy()) {
            notice(trKey(dirty_ ? "mbm_apply_first" : "mbm_os_failed"));
            refresh();
            return;
        }
        echo_ = value;
        restart();
    });
    connect(add, &QPushButton::clicked, this, [this] { appendRow({}, -1); dirty(); });
    connect(apply_, &QPushButton::clicked, this, &ModbusTools::commit);
    connect(run_, &QPushButton::clicked, this, &ModbusTools::shot);
    connect(cancel_, &QPushButton::clicked, this, [this] {
        engine_.stop(sessions_.current().id, "oneshot");
    });
    connect(function_, &QComboBox::currentIndexChanged, this, [this] {
        shots_.remove(sessions_.current().id);
        refresh();
    });
    connect(tabs_, &QTabBar::currentChanged, this, [this](int index) {
        if (index < 0)
            return;
        if (!dirty_ || commit())
            view_ = views_.value(index);
        else {
            const QSignalBlocker block(tabs_);
            tabs_->setCurrentIndex(views_.indexOf(view_));
            return;
        }
        rebuild();
    });
    connect(plus, &QPushButton::clicked, this, [this] {
        const auto name = QInputDialog::getText(this, trKey("mbm_view_add"), trKey("mbm_view_name"))
                              .trimmed().left(40);
        if (name.isEmpty())
            return;
        if (!views_.contains(name) && views_.size() >= 33) {
            notice(uiLanguage() == "en" ? "Up to 32 custom views" :
                   uiLanguage() == "zh_tw" ? "最多 32 個自訂視圖" : "最多 32 个自定义视图");
            return;
        }
        if (dirty_ && !commit())
            return;
        if (!views_.contains(name))
            views_ << name;
        view_ = name;
        rebuild();
        save();
    });
    connect(minus, &QPushButton::clicked, this, [this] {
        if (view_.isEmpty() || busy())
            return;
        const int count = rows_->count() - 1;
        const auto text = trKey("mbm_view_del_body").replace("{name}", view_).replace("{n}", QString::number(count));
        if (QMessageBox::question(this, trKey("mbm_view_del_title"), text, QMessageBox::Yes | QMessageBox::No,
                                  QMessageBox::No) != QMessageBox::Yes || busy() || (dirty_ && !commit()))
            return;
        for (auto &v : rules_) {
            auto r = v.toMap();
            if (r.value("group").toString() == view_) {
                r["group"] = "";
                v = r;
            }
        }
        views_.removeAll(view_);
        view_.clear();
        rebuild();
        save();
    });
    rebuild();
}

/**
 * splitter() - 同步表头和所有数据行的拖动列宽并保存
 *
 * Return: 由布局接管的横向七列分隔器。
 */
QSplitter *ModbusTools::splitter()
{
    auto *split = new QSplitter(Qt::Horizontal);
    split->setObjectName("MbmSplit");
    split->setChildrenCollapsible(false);
    split->setHandleWidth(8);
    connect(split, &QSplitter::splitterMoved, this, [this, split] {
        widths_ = split->sizes();
        QStringList text;
        for (int width : std::as_const(widths_))
            text << QString::number(width);
        settings_.setValue("modbus_master_split", text.join(','));
        for (auto *other : findChildren<QSplitter *>("MbmSplit"))
            if (other != split)
                other->setSizes(widths_);
    });
    return split;
}

/**
 * rebuild() - 选择视图并重建对全局规则行的映射
 */
void ModbusTools::rebuild()
{
    const QSignalBlocker block(tabs_);
    while (tabs_->count())
        tabs_->removeTab(0);
    for (const auto &view : std::as_const(views_))
        tabs_->addTab(view.isEmpty() ? trKey("mbm_view_default") : QString(view).replace("&", "&&"));
    tabs_->setCurrentIndex(views_.indexOf(view_));
    while (rows_->count() > 1)
        delete rows_->itemAt(0)->widget();
    for (int i = 0; i < rules_.size(); ++i) {
        const auto rule = rules_.at(i).toMap();
        if (rule.value("group").toString() == view_)
            appendRow(rule, i);
    }
    dirty_ = false;
    apply_->setEnabled(false);
    paintResults();
}

/**
 * appendRow() - 创建可编辑规则，切换功能码时修正参数文本形状
 * @rule: 原始规则，空为默认读保持寄存器
 * @source: 对应全局规则号，新增草稿为负
 */
void ModbusTools::appendRow(const QVariantMap &rule, int source)
{
    auto *row = new QWidget;
    row->setObjectName("ArRow");
    row->setProperty("source", source);
    auto *line = new QHBoxLayout(row);
    line->setContentsMargins(9, 0, 6, 0);
    line->setSpacing(6);
    auto *enable = new QCheckBox;
    enable->setFixedWidth(22);
    enable->setChecked(rule.value("enabled", true).toBool());
    line->addWidget(enable);
    auto *split = splitter();
    line->addWidget(split, 1);
    auto *func = functionBox(rule.value("func", 3).toInt(), false);
    auto *qty = edit("mbm_qty", quantity(rule));
    auto *result = label("—", "MbmVal");
    result->setProperty("mbKey", QVariant());
    result->setTextFormat(Qt::PlainText);
    result->setTextInteractionFlags(Qt::TextSelectableByMouse);
    result->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    const QList<QWidget *> cols{edit("mbm_name", rule.value("name")), edit("mbm_unit", rule.value("unit", 1)),
                                 func, edit("mbm_addr", rule.value("addr", 0)), qty,
                                 edit("mbm_period", rule.value("period", 1000)), result};
    for (int i = 0; i < cols.size(); ++i) {
        cols[i]->setMinimumWidth(minimums.at(i));
        split->addWidget(cols[i]);
    }
    split->setSizes(widths_);
    auto *status = label("—", "MbmSt");
    status->setProperty("mbKey", QVariant());
    status->setFixedWidth(120);
    line->addWidget(status);
    auto *del = button("✕", "ArDelBtn");
    line->addWidget(del);
    rows_->insertWidget(rows_->count() - 1, row);
    connect(del, &QPushButton::clicked, this, [this, row] {
        rows_->removeWidget(row);
        row->hide();
        row->deleteLater();
        dirty();
    });
    connect(enable, &QCheckBox::toggled, this, &ModbusTools::dirty);
    for (auto *field : row->findChildren<QLineEdit *>())
        connect(field, &QLineEdit::textChanged, this, &ModbusTools::dirty);
    connect(func, &QComboBox::currentIndexChanged, this, [this, func, qty] {
        const int fc = func->currentData().toInt();
        const auto value = qty->text().trimmed();
        if (fc == 8 || fc == 22 || fc == 43) {
            if (!value.contains(':'))
                qty->setText(fc == 43 ? "1:0" : (fc == 8 ? "0:" : "0xFFFF:") + (value.isEmpty() ? "0" : value));
        } else if (value.count(':') == 1 && !value.contains('@')) {
            const auto right = value.section(':', 1);
            qty->setText(fc <= 4 && number(right) < 1 ? "1" : right);
        }
        dirty();
        refresh();
    });
    qty->setToolTip(tipHtml(trKey("mbm_qty_tip")));
}

/**
 * dirty() - 阻止未应用编辑触发总线请求或误显示旧结果
 */
void ModbusTools::dirty()
{
    dirty_ = true;
    apply_->setEnabled(true);
    paintResults();
}

/**
 * commit() - 检查并原位替换当前视图，其他组的条目相对次序不变
 *
 * Return: 忙或任一行非法时返回假，原活动表不变。
 */
bool ModbusTools::commit()
{
    if (busy()) {
        notice(trKey("mbm_os_failed"));
        return false;
    }
    QVariantList edited;
    for (int i = 0; i + 1 < rows_->count(); ++i) {
        auto *row = rows_->itemAt(i)->widget();
        const auto text = [row](const QString &key) {
            return row->findChild<QLineEdit *>("mbm_" + key)->text();
        };
        const int fc = row->findChild<QComboBox *>()->currentData().toInt();
        auto rule = parseRule(fc, number(text("unit")), number(text("addr")), text("qty"), number(text("period")));
        const bool enabled = row->findChild<QCheckBox *>()->isChecked();
        if (rule.isEmpty()) {
            if (enabled) {
                notice(trKey("mbm_st_badparam"));
                return false;
            }
            /* 禁用的草稿不参与调度，保留输入以便再次编辑，重新启用时仍须完整校验。 */
            rule = {{"func", fc}, {"unit", text("unit")}, {"addr", text("addr")},
                    {"draft_qty", text("qty")}, {"period", text("period")}};
        }
        rule["enabled"] = enabled;
        rule["group"] = view_;
        rule["name"] = text("name");
        edited << rule;
    }
    QVariantList merged;
    int next = 0;
    const auto insert = [&] {
        rows_->itemAt(next)->widget()->setProperty("source", int(merged.size()));
        merged << edited.at(next++);
    };
    for (const auto &v : std::as_const(rules_)) {
        if (v.toMap().value("group").toString() != view_)
            merged << v;
        else if (next < edited.size())
            insert();
    }
    while (next < edited.size())
        insert();
    rules_ = merged;
    dirty_ = false;
    apply_->setEnabled(false);
    restart();
    return true;
}

/**
 * save() - 只持久化已应用的配置，不写入在途任务和结果缓存
 */
void ModbusTools::save()
{
    for (int i = 0; i < sessions_.count(); ++i) {
        const bool wanted = enabled_.contains(sessions_.at(i).id);
        sessions_.preferences(i)["mbm_enabled"] = wanted;
        sessions_.preferences(i)["mbm_wanted"] = wanted;
    }
    settings_.setValue("modbus_master", jsonText(rules_));
    settings_.setValue("modbus_master_views", jsonText(views_.mid(1)));
    settings_.setValue("modbus_master_on", polling());
    settings_.setValue("modbus_master_echo", echo_);
    settings_.setValue("modbus_master_variant", variant_);
    settings_.setValue("autoreply_modbus", jsonText(slave_));
    settings_.sync();
    if (settings_.status() == QSettings::NoError)
        emit configurationSaved();
}

/**
 * busy() - 检查是否有正在借用主站调度器的短任务
 *
 * Return: 任一会话有扫描或单次请求时返回真。
 */
bool ModbusTools::busy() const
{
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto owner = engine_.owner(sessions_.at(i).id);
        if (!owner.isEmpty() && owner != "master")
            return true;
    }
    return false;
}

/**
 * updateSessions() - 新连接恢复指定会话的任务，切换页面不改变归属
 */
void ModbusTools::updateSessions()
{
    QSet<QString> live;
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto &s = sessions_.at(i);
        const auto id = s.id;
        live.insert(id);
        const bool answering = s.otherPreferences.value("ar_enabled").toBool();
        const bool serving = slaveEnabled() && answering;
        if (answering && enabled_.remove(id)) {
            engine_.stop(id);
            sessions_.preferences(i)["mbm_enabled"] = false;
            sessions_.preferences(i)["mbm_wanted"] = false;
            results_.remove(id);
        }
        const auto generation = s.open ? s.generation : 0;
        const bool changed = generations_.value(id) != generation;
        generations_[id] = generation;
        if (changed) {
            results_.remove(id);
            shots_.remove(id);
        }
        if (changed || !slaveModes_.contains(id) || slaveModes_.value(id) != serving) {
            slaveModes_[id] = serving;
            auto config = slave_;
            config["on"] = serving;
            engine_.setSlave(id, config);
        }
        if (changed && generation && enabled_.contains(id))
            activate(id);
    }
    for (const auto &id : generations_.keys()) {
        if (live.contains(id))
            continue;
        enabled_.remove(id);
        results_.remove(id);
        shots_.remove(id);
        generations_.remove(id);
        slaveModes_.remove(id);
    }
    paintResults();
}

/**
 * activate() - 仅为已连接且勾选轮询的指定会话派发整表
 * @id: 持有轮询任务的会话标识
 */
void ModbusTools::activate(const QString &id)
{
    if (!generations_.value(id) || !enabled_.contains(id))
        return;
    if (std::none_of(rules_.cbegin(), rules_.cend(), [](const QVariant &r) {
            return r.toMap().value("enabled", true).toBool();
        }))
        return;
    const auto error = engine_.start(id, rules_, variant_.isEmpty() ? "auto" : variant_, 1000, true, echo_);
    if (!error.isEmpty()) {
        enabled_.remove(id);
        if (sessions_.current().id == id)
            notice(trKey(error));
    }
}

/**
 * stopAll() - 停止主机任务，保持从机和其他模块独立
 */
void ModbusTools::stopAll()
{
    const auto old = enabled_;
    enabled_.clear();
    for (const auto &id : old)
        engine_.stop(id);
    results_.clear();
}

/**
 * restart() - 用刚应用的全局规则更新所有已勾选的会话
 */
void ModbusTools::restart()
{
    const auto old = enabled_;
    stopAll();
    enabled_ = old;
    for (const auto &id : old)
        activate(id);
    save();
    paintResults();
    emit stateChanged();
}

bool ModbusTools::applyDevice(const QVariantMap &device)
{
    return applyRules({device});
}

QString ModbusTools::replacementError() const
{
    if (dirty_)
        return trKey("mbm_apply_first");
    return busy() ? trKey("mbm_os_failed") : QString();
}

bool ModbusTools::applyRules(const QVariantList &rules)
{
    if (dirty_ || busy())
        return false;
    stopAll();
    rules_.clear();
    rules_.reserve(rules.size());
    for (const auto &rule : rules) {
        rules_ << Modbus::normalizePoll(rule.toMap());
        views_ << rule.toMap().value("group").toString();
    }
    view_ = rules_.value(0).toMap().value("group").toString();
    views_.removeDuplicates();
    save();
    if (tabs_)
        rebuild();
    emit stateChanged();
    return true;
}

bool ModbusTools::polling() const
{
    return enabled_.contains(sessions_.current().id);
}

bool ModbusTools::slaveEnabled() const
{
    return slave_.value("on").toBool();
}

QString ModbusTools::variant() const
{
    return variant_;
}

void ModbusTools::setVariant(const QString &variant)
{
    if (dirty_ || busy() || !QStringList{"", "rtu", "tcp", "ascii"}.contains(variant))
        return;
    stopAll();
    variant_ = variant;
    save();
    refresh();
    emit stateChanged();
}

void ModbusTools::reloadSlave()
{
    const auto raw = settings_.value("autoreply_modbus").toString().toUtf8();
    slave_ = Modbus::normalizeSlave(QJsonDocument::fromJson(raw).toVariant().toMap());
    slaveModes_.clear();
    updateSessions();
}

void ModbusTools::refresh()
{
    updateSessions();
    if (!tabs_)
        return;
    const auto style = dialogStyle(false);
    if (style_ != style)
        setStyleSheet(style_ = style);
    if (language_ != uiLanguage()) {
        language_ = uiLanguage();
        setWindowTitle(trKey("mbm_title"));
        on_->setText(trKey("mbm_enable"));
        localEcho_->setText(trKey("mbm_echo"));
        localEcho_->setToolTip(tipHtml(trKey("mbm_echo_tip")));
        unit_->setToolTip(trKey("mbm_col_unit"));
        address_->setToolTip(trKey("mbm_col_addr"));
        tabs_->setTabText(0, trKey("mbm_view_default"));
        for (auto *item : findChildren<QLabel *>()) {
            const auto key = item->property("mbKey").toString();
            if (!key.isEmpty())
                item->setText(trKey(key));
            if (key == "mbm_os_label")
                item->setToolTip(tipHtml(trKey("mbm_os_tip")));
        }
        for (auto *btn : findChildren<QPushButton *>()) {
            const auto key = btn->property("mbKey").toString();
            if (!key.isEmpty())
                btn->setText(trKey(key));
            if (key == "+" || key == "-")
                btn->setToolTip(trKey(key == "+" ? "mbm_view_add" : "mbm_view_del"));
            if (key == "?")
                btn->setToolTip(trKey("mbm_help_btn"));
        }
        for (auto *box : findChildren<QComboBox *>()) {
            const QSignalBlocker block(box);
            for (int i = 0; i < box->count(); ++i) {
                if (box == transport_)
                    box->setItemText(i, trKey("mbm_variant_" + (i ? box->itemData(i).toString() : "auto")));
                else if (box->objectName().startsWith("mbm_") && i < functions.size())
                    box->setItemText(i, trKey(functions.at(i).second));
            }
        }
    }
    const QSignalBlocker block(transport_), blockEcho(localEcho_);
    transport_->setCurrentIndex(qMax(0, transport_->findData(variant_)));
    localEcho_->setChecked(echo_);
    const bool write = function_->currentData().toInt() >= 5;
    qty_->setToolTip(tipHtml(trKey(write ? "mbm_os_wval_tip" : "mbm_os_qty_tip")));
    qty_->setPlaceholderText(trKey(write ? "mbm_os_wval_ph" : "mbm_os_qty_ph"));
    for (auto *row : findChildren<QWidget *>("ArRow")) {
        const int code = row->findChild<QComboBox *>()->currentData().toInt();
        QString tip = trKey("mbm_qty_tip");
        if (code == 8 || code == 22 || code == 43)
            tip += "\n" + trKey(code == 8 ? "mbm_diag_sub_tip" : code == 22 ? "mbm_mask_tip" : "mbm_devid_tip");
        row->findChild<QLineEdit *>("mbm_qty")->setToolTip(tipHtml(tip));
    }
}

/**
 * shot() - 通过调度器执行单次读写，不改动周期表
 */
void ModbusTools::shot()
{
    const int code = function_->currentData().toInt();
    const auto value = [](QLineEdit *field, int fallback) {
        return field->text().trimmed().isEmpty() ? fallback : number(field->text());
    };
    const auto rule = parseRule(code, value(unit_, 1), value(address_, 0),
                                qty_->text().trimmed().isEmpty() ? "1" : qty_->text(), 1000);
    if (rule.isEmpty()) {
        notice(trKey("mbm_os_bad_input"));
        return;
    }
    const auto id = sessions_.current().id;
    shots_[id] = trKey("mbm_os_running");
    const auto error = engine_.start(id, {rule}, variant_.isEmpty() ? "auto" : variant_,
                                     1000, false, echo_, "oneshot");
    if (!error.isEmpty())
        shots_[id] = trKey("mbm_os_failed");
    paintResults();
}

/**
 * notice() - 在单次结果栏显示短错误，避免模态弹窗干扰收发
 * @text: 已翻译的文字
 */
void ModbusTools::notice(const QString &text)
{
    shots_[sessions_.current().id] = text;
    paintResults();
}

/**
 * showResult() - 分开缓存轮询和单次结果，不消费扫描模块的信号
 * @id: 任务会话
 * @owner: 任务发起方
 * @index: 全局规则号
 * @data: 引擎解析后的响应
 */
void ModbusTools::showResult(const QString &id, const QString &owner, int index, const QVariantMap &data)
{
    const bool ok = data.value("status") == "mbm_st_ok" || data.value("status") == "mbm_st_broadcast";
    if (owner == "master") {
        auto &entry = results_[id][index];
        const auto last = entry.value("last");
        entry = data;
        if (ok || last.isValid())
            entry["last"] = ok ? QVariant(data) : last;
    } else if (owner == "oneshot") {
        shots_[id] = (ok ? "ok  " : "") + formatResult(data, 0);
    } else {
        return;
    }
    if (id == sessions_.current().id)
        paintResults();
}

/**
 * paintResults() - 使用当前会话、当前视图的全局行号回填
 */
void ModbusTools::paintResults()
{
    if (!tabs_)
        return;
    const auto id = sessions_.current().id;
    const QSignalBlocker block(on_);
    on_->setChecked(polling());
    const auto owner = engine_.owner(id);
    run_->setEnabled(owner.isEmpty() || owner == "master");
    cancel_->setEnabled(owner == "oneshot");
    const auto text = shots_.value(id);
    result_->setText(text);
    result_->setToolTip(tipHtml(text));
    const auto tone = text.isEmpty() ? "text_sec" : text.startsWith("ok ") ? "accent" : "danger";
    result_->setStyleSheet("color:" + uiColor(tone));
    const auto cache = results_.value(id);
    for (int i = 0; i + 1 < rows_->count(); ++i) {
        auto *row = rows_->itemAt(i)->widget();
        const int source = row->property("source").toInt();
        auto *value = row->findChild<QLabel *>("MbmVal");
        auto *status = row->findChild<QLabel *>("MbmSt");
        const auto data = dirty_ ? QVariantMap{} : cache.value(source);
        const auto fc = rules_.value(source).toMap().value("func", 3).toInt();
        const auto display = formatResult(data, fc);
        const bool ok = data.value("status") == "mbm_st_ok" || data.value("status") == "mbm_st_broadcast";
        const auto last = data.value("last").toMap();
        const auto reading = last.isEmpty() ? QString() : formatResult(last, fc);
        value->setText(last.isEmpty() ? "—" : reading);
        value->setToolTip(last.isEmpty() ? QString() : tipHtml(reading));
        status->setText(dirty_ ? trKey("mbm_st_pending") : data.isEmpty() ? "—" : ok ? trKey("mbm_st_ok") : display);
        status->setToolTip(status->text());
        status->setStyleSheet("color:" + uiColor(data.isEmpty() ? "text_sec" : ok ? "accent" : "danger"));
    }
}

void ModbusTools::showSlave()
{
    const auto id = sessions_.current().id;
    const auto cfg = slave_;
    const auto exc = cfg.value("exception").toMap();
    QDialog dlg(parentWidget(), Qt::Window | Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint
                                  | Qt::WindowSystemMenuHint | Qt::WindowTitleHint);
    dlg.setObjectName("ModbusSlaveDialog");
    dlg.setWindowTitle(trKey("ar_modbus_title"));
    dlg.resize(720, 624);
    auto *root = new QVBoxLayout(&dlg);
    root->setContentsMargins(14, 14, 14, 14);
    root->setSpacing(8);
    const auto hint = [root](const QString &key) {
        auto *lb = label("ar_modbus_" + key, "ArCsHint");
        lb->setProperty("opening", key == "hint");
        lb->setWordWrap(true);
#ifdef Q_OS_WIN
        if (key == "hint") {
            /* GDI 下对齐原版 11 像素说明文字的行距，避免挤压寄存器区。 */
            lb->setIndent(0);
            lb->setTextFormat(Qt::RichText);
            lb->setText("<p style='line-height:76%'>" + lb->text().toHtmlEscaped() + "</p>");
        }
#endif
        root->addWidget(lb);
    };
    const auto line = [root](int spacing = 6) {
        auto *row = new QHBoxLayout;
        row->setSpacing(spacing);
        root->addLayout(row);
        return row;
    };
    hint("hint");
    auto *top = line(8);
    auto *on = new QCheckBox(trKey("ar_modbus_on"));
    on->setObjectName("ar_modbus_on");
    on->setChecked(slaveEnabled());
    top->addWidget(on);
    top->addSpacing(12);
    top->addWidget(label("ar_modbus_addr"));
    auto *address = edit("ar_modbus_addr", cfg.value("addr", 1), 60);
    top->addWidget(address);
    top->addSpacing(12);
    top->addWidget(label("ar_modbus_variant"));
    auto *variant = new QComboBox;
    variant->setObjectName("ar_modbus_variant");
    variant->setFixedWidth(90);
    for (const auto &name : QStringList{"rtu", "ascii"})
        variant->addItem(trKey("ar_modbus_variant_" + name), name);
    variant->setCurrentIndex(qMax(0, variant->findData(cfg.value("variant", "rtu"))));
    top->addWidget(variant);
    top->addStretch();
    helpButton(top, "ar_modbus");

    auto *adv = line();
    auto *inject = new QCheckBox(trKey("ar_modbus_exc_on"));
    inject->setObjectName("ar_modbus_exc_on");
    inject->setChecked(exc.value("enabled").toBool());
    adv->addWidget(inject);
    adv->addWidget(label("ar_modbus_exc_code"));
    auto *code = edit("ar_modbus_exc_code", exc.value("code"), 40);
    adv->addWidget(code);
    adv->addWidget(label("ar_modbus_exc_mode"));
    auto *mode = new QComboBox;
    mode->setObjectName("ar_modbus_exc_mode");
    mode->setFixedWidth(90);
    for (const auto &key : QStringList{"always", "once", "n"})
        mode->addItem(trKey("ar_modbus_mode_" + key), key);
    mode->setCurrentIndex(qMax(0, mode->findData(exc.value("mode"))));
    adv->addWidget(mode);
    adv->addWidget(label("ar_modbus_exc_n"));
    auto *nth = edit("ar_modbus_exc_n", exc.value("n", 1), 40);
    adv->addWidget(nth);
    adv->addStretch();
    auto *filters = line();
    const auto filter = [filters, &exc](const QString &key) {
        const auto name = "ar_modbus_exc_" + key;
        filters->addWidget(label(name));
        auto *item = edit(name, joinValues(exc.value(key).toList(), ","));
        item->setPlaceholderText(trKey(name + "_ph"));
        filters->addWidget(item, 1);
        return item;
    };
    auto *funcs = filter("funcs");
    auto *addrs = filter("addrs");
    filters->addWidget(label("ar_modbus_server_id"));
    auto *server = serverField("ar_modbus_server_id", cfg.value("server_id", "CommTool"), 120);
    filters->addWidget(server);

    const auto header = [line](const QList<QPair<QString, int>> &fields, int spacing, int end) {
        auto *row = line(spacing);
        for (const auto &field : fields) {
            auto *lb = label("ar_modbus_" + field.first);
#ifdef Q_OS_WIN
            lb->setFixedHeight(15);
            lb->setContentsMargins(0, 0, 0, 1);
#endif
            if (field.second)
                lb->setFixedWidth(field.second);
            row->addWidget(lb, field.second ? 0 : 1);
        }
        row->addSpacing(end);
    };
    const auto append = [](QVBoxLayout *rows, const QList<QWidget *> &fields, bool reg = false) {
        auto *item = new QWidget;
        auto *row = new QHBoxLayout(item);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(fields.size() > 3 ? 4 : 6);
        for (auto *widget : fields)
            row->addWidget(widget, widget->maximumWidth() == QWIDGETSIZE_MAX ? 1 : 0);
        auto *del = button(reg ? "✕" : "x", "ArDelBtn");
        row->addWidget(del);
        rows->insertWidget(rows->count() - 1, item);
        QObject::connect(del, &QPushButton::clicked, item, [item, rows] {
            rows->removeWidget(item);
            item->hide();
            item->deleteLater();
        });
    };
    hint("slaves_hint");
    header({{"addr", 56}, {"server_id", 100}, {"slaves_extra", 0}}, 6, 28);
    auto *units = rowHost(root, 96);
    const auto addUnit = [units, append](QVariantMap unit) {
        auto *addr = edit("addr", unit.value("addr", 1), 56);
        auto *sid = serverField("sid", unit.value("server_id"), 100);
        unit.remove("addr");
        unit.remove("server_id");
        auto *extra = edit("extra", unit.isEmpty() ? QString() : jsonText(unit));
        extra->setPlaceholderText(trKey("ar_modbus_slaves_extra_ph").replace("{{", "{").replace("}}", "}"));
        append(units, {addr, sid, extra});
    };
    for (const auto &u : cfg.value("slaves").toList())
        addUnit(u.toMap());
    auto *addSlave = button("ar_modbus_slaves_add");
    root->addWidget(addSlave);
    connect(addSlave, &QPushButton::clicked, &dlg, [addUnit] { addUnit({}); });

    const QStringList spaces{"holding", "input", "coils", "discrete"};
    const auto spaceBox = [&spaces](const QString &space, int width) {
        auto *cb = new QComboBox;
        cb->setObjectName("space");
        cb->setFixedWidth(width);
        for (const auto &key : spaces)
            cb->addItem(trKey("ar_mb_" + (key == "coils" ? "coil" : key)), key);
        cb->setCurrentIndex(qMax(0, cb->findData(space)));
        return cb;
    };
    header({{"space", 130}, {"start", 80}, {"values", 0}}, 6, 32);
    auto *registers = rowHost(root);
    const auto addReg = [append, spaceBox, registers](const QString &space, int start, const QString &values) {
        auto *vals = edit("values", values);
        vals->setPlaceholderText("0x1234, 100, 0x00FF …");
        append(registers, {spaceBox(space, 130), edit("start", start, 80), vals}, true);
    };
    for (const auto &key : spaces) {
        const auto values = cfg.value(key).toMap();
        QMap<int, int> sorted;
        for (auto it = values.cbegin(); it != values.cend(); ++it)
            sorted[number(it.key())] = it.value().toInt();
        auto it = sorted.cbegin();
        while (it != sorted.cend()) {
            const auto start = it.key();
            QStringList run;
            while (it != sorted.cend() && it.key() == start + run.size()) {
                run << QString::number(it.value());
                ++it;
            }
            addReg(key, start, run.join(", "));
        }
    }
    if (registers->count() == 1)
        addReg("holding", 0, "");

    hint("dyn_hint");
    header({{"space", 110}, {"dyn_addr", 56}, {"dyn_mode", 80}, {"dyn_step", 48}, {"dyn_min", 48},
            {"dyn_max", 48}, {"dyn_period", 64}}, 4, 28);
    auto *dyn = rowHost(root, 110);
    const auto addDynamic = [dyn, append, spaceBox](const QVariantMap &d) {
        auto *mode = new QComboBox;
        mode->setObjectName("mode");
        mode->setProperty("sourceRule", d);
        mode->setFixedWidth(80);
        for (const auto &name : QStringList{"static", "inc", "dec", "random", "sine", "ramp"})
            mode->addItem(name, name);
        const int index = mode->findData(d.value("mode", "inc"));
        mode->setCurrentIndex(index < 0 ? 1 : index);
        append(dyn, {spaceBox(d.value("space", "holding").toString(), 110), edit("addr", d.value("addr", 0), 56),
                     mode, edit("step", d.value("step", 1), 48), edit("min", d.value("min", 0), 48),
                     edit("max", d.value("max", 65535), 48), edit("period_ms", d.value("period_ms", 1000), 64)});
    };
    for (const auto &d : cfg.value("dynamics").toList())
        addDynamic(d.toMap());

    auto *bottom = new QHBoxLayout;
    root->addLayout(bottom);
    auto *add = button("ar_modbus_add");
    auto *addDyn = button("ar_modbus_dyn_add");
    auto *ok = button("ok");
    ok->setText(uiLanguage() == "zh" ? "确定" : uiLanguage() == "zh_tw" ? "確定" : "OK");
    auto *cancel = button("cancel");
    bottom->addWidget(add);
    bottom->addWidget(addDyn);
    bottom->addStretch();
    bottom->addWidget(cancel);
    bottom->addWidget(ok);
    connect(add, &QPushButton::clicked, &dlg, [addReg] { addReg("holding", 0, ""); });
    connect(addDyn, &QPushButton::clicked, &dlg, [addDynamic] { addDynamic({}); });
    connect(cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
    auto *error = new QLabel;
    error->setObjectName("SlaveInputError");
    error->setWordWrap(true);
    error->hide();
    root->addWidget(error);
    QVariantMap accepted;
    connect(ok, &QPushButton::clicked, &dlg, [&] {
        const auto invalid = [&](QLineEdit *field, const QString &message = QString()) {
            error->setText(message.isEmpty() ? trKey("mbm_st_badparam") : message);
            error->show();
            field->setFocus();
            field->selectAll();
        };
        const auto tokens = [](const QString &text, int limit, QVariantList &values) {
            if (text.trimmed().isEmpty())
                return true;
            for (const auto &part : text.split(QRegularExpression("[,;]"), Qt::SkipEmptyParts)) {
                if (part.trimmed().isEmpty())
                    continue;
                const int n = number(part);
                if (n < 0 || n > limit)
                    return false;
                values << n;
            }
            return !values.isEmpty();
        };
        const int addr = number(address->text());
        if (addr < 1 || addr > 247)
            return invalid(address, trKey("ar_modbus_addr") + " (1–247)");
        QVariantMap out{{"addr", addr}, {"on", on->isChecked()}, {"variant", variant->currentData()}};
        saveServer(out, server);
        const int exception = code->text().trimmed().isEmpty() ? 4 : number(code->text());
        const int times = nth->text().trimmed().isEmpty() ? 1 : number(nth->text());
        if (exception < 1 || exception > 255)
            return invalid(code, trKey("ar_modbus_exc_code") + " (1–255)");
        if (times < 1)
            return invalid(nth, trKey("ar_modbus_exc_n") + " (≥ 1)");
        QVariantList functions, addresses;
        if (!tokens(funcs->text(), 255, functions))
            return invalid(funcs, trKey("ar_modbus_exc_funcs") + " (0–255)");
        if (!tokens(addrs->text(), 65535, addresses))
            return invalid(addrs, trKey("ar_modbus_exc_addrs") + " (0–65535)");
        out["exception"] = QVariantMap{{"enabled", inject->isChecked()}, {"mode", mode->currentData()},
                                       {"code", exception}, {"n", times}, {"funcs", functions}, {"addrs", addresses}};
        QVariantList bank;
        QSet<int> seen;
        const auto text = [](QWidget *row, const QString &key) {
            return row->findChild<QLineEdit *>(key)->text().trimmed();
        };
        for (int i = 0; i + 1 < units->count(); ++i) {
            auto *item = units->itemAt(i)->widget();
            const int unit = number(text(item, "addr"));
            if (unit < 1 || unit > 247 || seen.contains(unit))
                return invalid(item->findChild<QLineEdit *>("addr"), trKey("ar_modbus_slaves_bad"));
            seen.insert(unit);
            const auto raw = text(item, "extra");
            const auto extra = QJsonDocument::fromJson(raw.toUtf8());
            if (!raw.isEmpty() && !extra.isObject())
                return invalid(item->findChild<QLineEdit *>("extra"), trKey("ar_modbus_slaves_bad"));
            auto entry = extra.toVariant().toMap();
            entry["addr"] = unit;
            entry.remove("server_id");
            saveServer(entry, item->findChild<QLineEdit *>("sid"));
            bank << entry;
        }
        if (!bank.isEmpty())
            out["slaves"] = bank;
        for (const auto &key : spaces)
            out[key] = QVariantMap{};
        for (int i = 0; i + 1 < registers->count(); ++i) {
            auto *item = registers->itemAt(i)->widget();
            const auto space = item->findChild<QComboBox *>("space")->currentData().toString();
            const int start = number(text(item, "start"));
            if (start < 0 || start > 65535)
                return invalid(item->findChild<QLineEdit *>("start"), trKey("ar_modbus_start") + " (0–65535)");
            auto map = out.value(space).toMap();
            int offset = 0;
            for (const auto &token : text(item, "values").split(',')) {
                int at = start + offset++;
                if (token.trimmed().isEmpty())
                    continue;
                int v = number(token);
                if (v < 0 || v > 65535 || at > 65535
                    || ((space == "coils" || space == "discrete") && v > 1))
                    return invalid(item->findChild<QLineEdit *>("values"),
                                   trKey(at > 65535 ? "ar_modbus_start" : "ar_modbus_values")
                                   + (at <= 65535 && (space == "coils" || space == "discrete") ? " (0/1)" : " (0–65535)"));
                map[QString::number(at)] = (space == "coils" || space == "discrete") ? QVariant(v != 0) : QVariant(v);
            }
            out[space] = map;
        }
        QVariantList dynamics;
        for (int i = 0; i + 1 < dyn->count(); ++i) {
            auto *item = dyn->itemAt(i)->widget();
            auto entry = item->findChild<QComboBox *>("mode")->property("sourceRule").toMap();
            for (const auto &key : QStringList{"space", "mode"})
                entry[key] = item->findChild<QComboBox *>(key)->currentData();
            for (const auto &key : QStringList{"addr", "min", "max", "step", "period_ms"}) {
                const auto raw = text(item, key);
                const int fallback = key == "max" ? 65535 : key == "step" ? 1 : key == "period_ms" ? 1000 : 0;
                int value = raw.isEmpty() ? fallback : number(raw);
                if (value < 0 || (key != "period_ms" && value > 65535))
                    return invalid(item->findChild<QLineEdit *>(key));
                if (!value && (key == "step" || key == "period_ms"))
                    value = fallback;
                entry[key] = value;
            }
            if (entry["min"].toInt() > entry["max"].toInt())
                return invalid(item->findChild<QLineEdit *>("max"),
                               trKey("ar_modbus_dyn_max") + " ≥ " + trKey("ar_modbus_dyn_min"));
            dynamics << entry;
        }
        out["dynamics"] = dynamics;
        accepted = out;
        dlg.accept();
    });
    dlg.setStyleSheet(dialogStyle(true));
    if (dlg.exec() != QDialog::Accepted || id != sessions_.current().id || accepted.isEmpty())
        return;
    slave_ = Modbus::normalizeSlave(accepted);
    slaveModes_.clear();
    updateSessions();
    save();
    emit stateChanged();
}
