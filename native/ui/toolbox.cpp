/*
 * toolbox.cpp - 进制、字节序、位号和校验的即时换算。
 *
 * 常用校验与会话发送共用实现，计算不访问任何连接。
 */
#include "ui/toolbox.h"
#include "ui/controls.h"
#include "session/session_store.h"
#include <QCheckBox>
#include <QGridLayout>
#include <QJsonArray>
#include <QLineEdit>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <QRegularExpression>
#include <QTabWidget>
#include <QTabBar>
#include <QEvent>
#include <QtEndian>
#include <cstring>

namespace {
const QStringList seq{"hex","text","dec","bin"};
const QStringList num{"dec","hex","bin","oct","bits"};
const QStringList widths{"8","16","32","64"};
const QRegularExpression separator("[,\\s]+");

/**
 * check() - 创建带稳定语言键的开关
 * @key: 工具箱翻译键后缀
 * @on: 初值
 *
 * Return: 由调用方布局接管的复选框。
 */
QCheckBox *check(const QString &key, bool on = false)
{
    auto *box = new QCheckBox(trKey("tb_" + key));
    box->setObjectName("tb_" + key);
    box->setProperty("ui_key", box->objectName());
    box->setChecked(on);
    return box;
}

/**
 * mark() - 按输入是否合法更新编辑框边框
 * @ed: 当前输入
 * @ok: 输入是否可用
 */
void mark(QLineEdit *ed, bool ok)
{
    ed->setStyleSheet(ok ? QString() : "border:1px solid " + uiColor("danger"));
}

/**
 * crcParameter() - 解析有符号十六进制参数并按校验宽度截取低位
 * @text: 可带正负号、0x 前缀和数字分隔符的输入
 * @mask: 校验宽度对应的低位掩码
 * @value: 成功时写入掩码内的无符号数
 *
 * Return: 全部字符有效且至少有一位数字时为真。
 */
bool crcParameter(QString text, quint64 mask, quint64 &value)
{
    text = text.trimmed();
    const bool negative = text.startsWith('-');
    if (negative || text.startsWith('+'))
        text.remove(0, 1);
    if (text.startsWith("0x", Qt::CaseInsensitive))
        text.remove(0, 2);
    static const QRegularExpression valid(R"(\A[0-9a-fA-F]+(?:_[0-9a-fA-F]+)*\z)");
    if (!valid.match(text).hasMatch())
        return false;
    /* 原版接受任意精度整数，先校验整串，再只解析能影响结果的低 64 位。 */
    bool ok;
    const auto magnitude = text.remove('_').right(16).toULongLong(&ok, 16);
    if (ok)
        value = (negative ? quint64(0) - magnitude : magnitude) & mask;
    return ok;
}

/**
 * parse() - 按输入类型解码字节序列
 * @s: 文本或一串字节
 * @key: hex、text、dec、bin
 * @out: 成功时得到有效字节
 *
 * Return: 非法字符、半个字节或越界返回假。
 */
bool parse(QString s, const QString &key, QByteArray &out)
{
    out.clear();
    if (key == "text")
        out = s.toUtf8();
    else if (key == "hex") {
        s.remove(separator);
        if (s.size() % 2 || s.contains(QRegularExpression("[^0-9a-fA-F]")))
            return false;
        out = QByteArray::fromHex(s.toLatin1());
    } else {
        for (const auto &part : s.split(separator, Qt::SkipEmptyParts)) {
            bool ok;
            const auto byte = part.toUInt(&ok, key == "bin" ? 2 : 10);
            if (!ok || byte > 255 || (key == "bin" && (part.size() > 8 || part.contains(QRegularExpression("[^01]")))))
                return false;
            out += char(byte);
        }
    }
    return true;
}

/**
 * utfText() - 转义 UTF-8 无效字节并保留其余文字
 * @data: 有效序列和任意二进制混合数据
 *
 * Return: 不可解码的字节以小写十六进制表示。
 */
QString utfText(QByteArrayView data)
{
    QString out;
    while (!data.isEmpty()) {
        const quint8 c = data.front();
        const auto n = c < 128 ? 1 : c < 224 ? 2 : c < 240 ? 3 : 4;
        if (data.size() >= n && data.first(n).isValidUtf8()) {
            out += QString::fromUtf8(data.first(n));
            data = data.sliced(n);
        } else {
            out += QString("\\x%1").arg(c, 2, 16, QChar('0'));
            data = data.sliced(1);
        }
    }
    return out;
}

/**
 * reflect() - 反转低位部分
 * @v: 输入原码
 * @n: 位宽，8 至 64
 *
 * Return: 反转后未使用高位为零的值。
 */
quint64 reflect(quint64 v, int n)
{
    quint64 result = 0;
    for (int i = 0; i < n; ++i)
        result = (result << 1) | ((v >> i) & 1);
    return result;
}
}

Toolbox::Toolbox(QWidget *parent) : QDialog(parent, Qt::Window)
{
    setObjectName("ToolboxDialog");
    setMinimumSize(640, 560);
    resize(760, 620);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);
    tabs_ = new QTabWidget;
    layout->addWidget(tabs_);
    tabs_->addTab(converter(), "");
    tabs_->addTab(checksums(), "");
    help_ = new QPushButton("?", tabs_);
    help_->setObjectName("ArHelpBtn");
    help_->setProperty("ui_tip", "tb_help_btn");
    help_->setFixedSize(24, 24);
    help_->setCursor(Qt::PointingHandCursor);
    tabs_->installEventFilter(this);
    connect(help_, &QPushButton::clicked, this, [this] {
        QDialog dialog(this);
        dialog.setWindowTitle(trKey("tb_help_title"));
        dialog.resize(640, 460);
        auto *layout = new QVBoxLayout(&dialog);
        auto *content = new QTextBrowser;
        content->setHtml(trKey("tb_help"));
        layout->addWidget(content, 1);
        auto *close = command("dlg_close");
        layout->addWidget(close, 0, Qt::AlignRight);
        connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
        dialog.exec();
    });
    refresh();
}

/**
 * eventFilter() - 跟随页签宽度调整帮助按钮，避免被角落控件裁切
 * @object: 当前页签
 * @event: Qt 提供的布局或显示事件
 *
 * Return: 继续按默认方式分派事件。
 */
bool Toolbox::eventFilter(QObject *object, QEvent *event)
{
    if (object == tabs_ && (event->type() == QEvent::Resize || event->type() == QEvent::Show
                           || event->type() == QEvent::LayoutRequest)) {
        const auto bar = tabs_->tabBar()->geometry();
        help_->move(tabs_->width() - 30, bar.y() + qMax(0, (bar.height() - 24) / 2));
        help_->raise();
    }
    return false;
}

/**
 * edit() - 创建单行输入或结果框
 * @key: 页内字段标识
 * @locked: 真表示只读
 *
 * Return: 交由页面布局管理的文本框。
 */
QLineEdit *Toolbox::edit(const QString &key, bool locked)
{
    auto *e = new QLineEdit;
    e->setObjectName("TbMono");
    e->setProperty("field", key);
    e->setReadOnly(locked);
    fields_[key] = e;
    return e;
}

/**
 * converter() - 建立双向转换与首值解释控件
 *
 * Return: 由标签页持有的转换页面。
 */
QWidget *Toolbox::converter()
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4,8,4,4);
    layout->setSpacing(6);
    auto addField = [&](const QString &key, const QString &id) {
        auto *row = new QHBoxLayout;
        auto *label = textLabel("tb_" + key, "TbFieldLbl");
        label->setFixedWidth(68);
        row->addWidget(label);
        auto *entry = edit(key);
        row->addWidget(entry, 1);
        connect(entry, &QLineEdit::textEdited, this, [this,key,id] {
            if (key.startsWith("seq_"))
                sequence(id);
            else
                number(id);
        });
        layout->addLayout(row);
    };
    layout->addWidget(textLabel("tb_seq_title","TbSection"));
    for (const auto &key : seq)
        addField("seq_" + key, key);
    auto heading = [&](const QString &title, const QString &label, QComboBox *combo) {
        auto *bar = new QHBoxLayout;
        bar->setSpacing(8);
        bar->addWidget(textLabel("tb_" + title,"TbSection"));
        bar->addStretch();
        bar->addWidget(textLabel("tb_" + label,""));
        combo->setFixedWidth(64);
        bar->addWidget(combo);
        layout->addLayout(bar);
        return bar;
    };
    order_ = new QComboBox;
    order_->addItems({"BE", "LE"});
    heading("interp_title","endian",order_);
    connect(order_, &QComboBox::currentIndexChanged, this, &Toolbox::interpret);
    auto *grid = new QGridLayout;
    grid->setVerticalSpacing(4);
    grid->setHorizontalSpacing(6);
    int i = 0;
    for (const auto &key : QStringList{"ascii","u16","i16","u32","i32","f32"}) {
        int col = (i % 2) * 2;
        grid->setColumnMinimumWidth(col, 68);
        grid->setColumnStretch(col + 1, 1);
        grid->addWidget(textLabel("tb_interp_" + key,"TbFieldLbl"), i/2, col);
        grid->addWidget(edit(key, true), i/2, col + 1);
        ++i;
    }
    layout->addLayout(grid);
    layout->addSpacing(6);
    width_ = new QComboBox;
    width_->addItems(widths);
    width_->setCurrentIndex(2);
    auto *bar = heading("val_title","width",width_);
    bar->addWidget(signed_ = check("signed"));
    connect(width_, &QComboBox::currentIndexChanged, this, [this] { number(); });
    connect(signed_, &QCheckBox::toggled, this, [this] { number(); });
    for (const auto &key : num)
        addField(key == "bits" ? key : "val_" + key, key);
    layout->addStretch();
    auto *hint = textLabel("tb_conv_hint","TbHint");
    hint->setWordWrap(true);
    layout->addWidget(hint);
    return page;
}

/**
 * sequence() - 保留用户正在编辑的输入，同步其余三种表示
 * @key: 输入表示类型
 */
void Toolbox::sequence(const QString &key)
{
    auto *active = fields_.value("seq_" + key);
    QByteArray data;
    const auto ok = parse(active->text(), key, data);
    mark(active, ok);
    if (!ok)
        return;
    bytes_ = data;
    QStringList dec, bin;
    for (quint8 c : std::as_const(data)) {
        dec << QString::number(c);
        bin << QString::number(c,2).rightJustified(8,'0');
    }
    const QStringList values{QString::fromLatin1(data.toHex(' ').toUpper()), utfText(data), dec.join(' '), bin.join(' ')};
    for (int i = 0; i < seq.size(); ++i) {
        auto *ed = fields_.value("seq_" + seq.at(i));
        if (ed != active) {
            ed->setText(values.at(i));
            mark(ed,true);
        }
    }
    interpret();
}

/**
 * interpret() - 按所选字节序解释前两个或四个字节，数据不足时留空
 */
void Toolbox::interpret()
{
    const bool le = order_->currentIndex();
    QString ascii;
    for (quint8 c : std::as_const(bytes_))
        ascii += c >= 32 && c <= 126 ? QChar(c) : QChar('.');
    fields_["ascii"]->setText(ascii);
    for (auto key : {"u16","i16","u32","i32","f32"})
        fields_[key]->clear();
    if (bytes_.size() >= 2) {
        const auto n = le ? qFromLittleEndian<quint16>(bytes_.constData()) : qFromBigEndian<quint16>(bytes_.constData());
        fields_["u16"]->setText(QString::number(n));
        fields_["i16"]->setText(QString::number(qint16(n)));
    }
    if (bytes_.size() >= 4) {
        const auto n = le ? qFromLittleEndian<quint32>(bytes_.constData()) : qFromBigEndian<quint32>(bytes_.constData());
        fields_["u32"]->setText(QString::number(n));
        fields_["i32"]->setText(QString::number(qint32(n)));
        float f;
        std::memcpy(&f, &n, sizeof(f));
        fields_["f32"]->setText(QString::number(f));
    }
}

/**
 * number() - 按选定位宽解释有符号值或位置列表
 * @key: 正在输入的进制或 bits，空串表示按原值重排
 */
void Toolbox::number(const QString &key)
{
    const auto width = width_->currentText().toInt();
    const quint64 mask = ~quint64(0) >> (64 - width);
    if (!key.isEmpty()) {
        auto *ed = fields_.value(key == "bits" ? key : "val_" + key);
        auto s = ed->text().trimmed();
        quint64 next = 0;
        bool ok = true;
        if (key == "bits") {
            for (const auto &t : s.split(separator, Qt::SkipEmptyParts)) {
                const auto bit = t.toUInt(&ok);
                if (!ok || bit >= unsigned(width)) {
                    ok = false;
                    break;
                }
                next |= quint64(1) << bit;
            }
        } else {
            const int bases[]{10,16,2,8};
            const bool negative = s.startsWith('-');
            auto digits = s.mid(negative || s.startsWith('+') ? 1 : 0);
            if ((key == "bin" && digits.startsWith("0b", Qt::CaseInsensitive))
                || (key == "oct" && digits.startsWith("0o", Qt::CaseInsensitive)))
                digits.remove(0, 2);
            next = digits.toULongLong(&ok, bases[num.indexOf(key)]);
            if (digits.startsWith('+') || digits.startsWith('-') || digits.startsWith(' '))
                ok = false;
            if (negative)
                next = quint64(0) - next;
            else if (next > mask)
                ok = false;
        }
        mark(ed, ok);
        if (!ok)
            return;
        raw_ = next;
    }
    raw_ &= mask;
    QStringList bits;
    for (int i = 0; i < width; ++i)
        if ((raw_ >> i) & 1)
            bits << QString::number(i);
    const bool negative = signed_->isChecked() && (raw_ >> (width - 1));
    const QStringList values{negative ? QString::number(qint64(raw_ | ~mask)) : QString::number(raw_),
        QString::number(raw_, 16).rightJustified(width / 4,'0').toUpper(),
        QString::number(raw_, 2).rightJustified(width,'0'), QString::number(raw_, 8), bits.join(", ")};
    for (int i = 0; i < num.size(); ++i) {
        auto id = num.at(i);
        if (key == id)
            continue;
        auto *ed = fields_.value(id == "bits" ? id : "val_" + id);
        mark(ed, true);
        ed->setText(values.at(i));
    }
}

/**
 * checksums() - 建立发送区同序的校验结果和自定义 CRC 参数页
 *
 * Return: 由标签页持有的校验页面。
 */
QWidget *Toolbox::checksums()
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4,8,4,4);
    layout->setSpacing(6);
    auto *grid = new QGridLayout;
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(6);
    grid->addWidget(textLabel("tb_ck_input","TbFieldLbl"),0,0);
    grid->addWidget(edit("data"),0,1);
    grid->addWidget(text_ = check("ck_text"),0,2);
    grid->addWidget(textLabel("tb_ck_result","TbSection"),1,0,1,3);
    const auto keys = catalog()["checksums"].toArray();
    for (int i = 1; i < keys.size(); ++i) {
        const auto key = keys.at(i).toString();
        grid->addWidget(textLabel(key,"TbFieldLbl"),i+1,0);
        grid->addWidget(edit(key,true),i+1,1);
    }
    grid->setColumnStretch(1,1);
    layout->addLayout(grid);
    layout->addWidget(textLabel("tb_ck_custom","TbSection"));
    auto *custom = new QGridLayout;
    custom->setHorizontalSpacing(8);
    custom->setVerticalSpacing(5);
    int i = 0;
    for (const auto &key : QStringList{"width","poly","init","xor","refin","refout","order","result"}) {
        const auto name = "tb_crc_" + key;
        const int row = i < 4 ? i/2 : i == 7 ? 3 : 2;
        const int col = i == 6 || (i < 4 && (i%2)) ? 2 : 0;
        QWidget *widget;
        if (i == 4 || i == 5) {
            auto *box = check("crc_" + key, true);
            (i == 4 ? refIn_ : refOut_) = box;
            custom->addWidget(box,row,i-4);
            widget = box;
        } else {
            auto *label = textLabel(name,"TbFieldLbl");
            custom->addWidget(label,row,col);
            label->setProperty("ui_tip", name + "_tip");
            if (i == 0 || i == 6) {
                auto *combo = new QComboBox;
                combo->addItems(i == 0 ? widths : QStringList{"BE","LE"});
                combo->setCurrentIndex(1);
                (i == 0 ? crcWidth_ : crcOrder_) = combo;
                widget = combo;
            } else {
                auto *ed = edit(key, i == 7);
                ed->setText(i == 1 ? "8005" : i == 2 ? "FFFF" : i == 3 ? "0000" : "");
                widget = ed;
            }
            custom->addWidget(widget,row,col+1,1,i == 7 ? 3 : 1);
        }
        if (i != 7)
            widget->setProperty("ui_tip", name + "_tip");
        ++i;
    }
    custom->setColumnStretch(3,1);
    layout->addLayout(custom);
    layout->addStretch();
    auto *hint = textLabel("tb_ck_hint","TbHint");
    hint->setWordWrap(true);
    layout->addWidget(hint);
    for (auto key : {"data","poly","init","xor"})
        connect(fields_[key], &QLineEdit::textChanged, this, &Toolbox::compute);
    for (auto *box : {text_,refIn_,refOut_})
        connect(box, &QCheckBox::toggled, this, &Toolbox::compute);
    for (auto *box : {crcOrder_,crcWidth_})
        connect(box, &QComboBox::currentIndexChanged, this, &Toolbox::compute);
    return page;
}

/**
 * compute() - 按校验设置重算所有结果，非法输入不保留旧结果
 */
void Toolbox::compute()
{
    QByteArray data;
    const bool valid = parse(fields_["data"]->text(), text_->isChecked() ? "text" : "hex", data);
    mark(fields_["data"], valid);
    const auto keys = catalog()["checksums"].toArray();
    for (int i = 1; i < keys.size(); ++i) {
        QByteArray frame = data;
        auto *result = fields_[keys.at(i).toString()];
        if (valid && !data.isEmpty() && SessionStore::appendChecksum(frame,i))
            result->setText(QString::fromLatin1(frame.mid(data.size()).toHex(' ').toUpper()));
        else
            result->clear();
    }
    fields_["result"]->clear();
    const int bits = crcWidth_->currentText().toInt();
    const auto mask = ~quint64(0) >> (64 - bits);
    quint64 params[3];
    int i = 0;
    bool success = true;
    for (auto key : {"poly","init","xor"}) {
        auto *ed = fields_[key];
        const bool ok = crcParameter(ed->text(), mask, params[i++]);
        mark(ed, ok || data.isEmpty());
        success &= ok;
    }
    if (!valid || data.isEmpty() || !success)
        return;
    auto crc = params[1] & mask;
    const auto top = quint64(1) << (bits - 1);
    for (quint8 c : std::as_const(data)) {
        crc ^= (refIn_->isChecked() ? reflect(c,8) : quint64(c)) << (bits - 8);
        for (int bit = 0; bit < 8; ++bit)
            crc = ((crc << 1) ^ ((crc & top) ? params[0] : 0)) & mask;
    }
    if (refOut_->isChecked())
        crc = reflect(crc, bits);
    crc ^= params[2];
    QByteArray out;
    for (int pos = 0; pos < bits; pos += 8)
        out += char(crc >> (crcOrder_->currentIndex() ? pos : bits-8-pos));
    fields_["result"]->setText(QString::fromLatin1(out.toHex(' ').toUpper()));
}

void Toolbox::refresh()
{
    setWindowTitle(trKey("tb_title"));
    tabs_->setTabText(0, trKey("tb_tab_convert"));
    tabs_->setTabText(1, trKey("tb_tab_checksum"));
    for (auto *w : findChildren<QWidget *>()) {
        const auto key = w->property("ui_tip").toString();
        if (!key.isEmpty() && trKey(key) != key)
            w->setToolTip(tipHtml(trKey(key)));
    }
    setStyleSheet(uiColor("dialog_style") + toolStyle(
        "QTabWidget::pane{border:1px solid %1;border-radius:8px;top:-1px}"
        "QTabBar::tab{background:%2;color:%3;padding:6px 16px;border-top-left-radius:6px;"
        "border-top-right-radius:6px;margin-right:2px}QTabBar::tab:selected{background:%4;color:white}"
        "QLabel#TbSection{color:%5;font-weight:700;font-size:12px;max-height:15px}"
        "QComboBox{max-height:16px}"
        "QLabel#TbFieldLbl{color:%3;font-size:12px} QLabel#TbHint{color:%3;font-size:11px}"
        "QLineEdit#TbMono{font-family:'Consolas'}QLineEdit#TbMono[readOnly=\"true\"]{background-color:%2}"
        "QPushButton#ArHelpBtn{background-color:%2;color:%3;border:0;border-radius:12px;"
        "font-family:'Segoe UI';font-size:14px;font-weight:700} QPushButton#ArHelpBtn:hover{background:%6;color:%5}")
        .arg(uiColor("separator"),uiColor("ghost_bg"),uiColor("text_sec"),
             uiColor("accent"),uiColor("text"),uiColor("ghost_hover")));
}
