/*
 * device_center.cpp - 设备定义编辑、CSV、联动标签及按会话隔离的扫描。
 */
#include "ui/export_target.h"
#include "ui/device_center.h"
#include "ui/dashboard_tools.h"
#include "ui/controls.h"
#include "ui/appearance.h"
#include "ui/modbus_tools.h"
#include "modbus/modbus_engine.h"
#include "project/registers.h"
#include "session/session_store.h"
#include <QCloseEvent>
#include <QFileDialog>
#include <QHeaderView>
#include <QJsonDocument>
#include <QMenu>
#include <QMessageBox>
#include <QProgressBar>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {
const QStringList columns{"enabled","name","slave","func","address","type","order","bit","scale",
                           "offset","unit","addr_base","bitfields","warn","alarm"};

/**
 * readList() - 读取与旧版共用的 JSON 数组键
 * @settings: 独立配置副本
 * @key: 配置键
 *
 * Return: 数组内容，无效时为空。
 */
QVariantList readList(QSettings &settings, const QString &key)
{
    return QJsonDocument::fromJson(settings.value(key).toByteArray()).toVariant().toList();
}

/**
 * saveList() - 将表格或标签集合写成旧版 JSON 字符串
 * @settings: 独立配置副本
 * @key: 配置键
 * @rows: 列表内容
 */
void saveList(QSettings &settings, const QString &key, const QVariant &rows)
{
    settings.setValue(key, QString::fromUtf8(QJsonDocument::fromVariant(rows).toJson(QJsonDocument::Compact)));
}
}

DeviceCenter::DeviceCenter(QWidget *parent, QSettings &settings, SessionStore &sessions,
                           ModbusEngine &engine, ModbusTools &tools)
    : QDialog(parent, Qt::Window), settings_(settings), sessions_(sessions), engine_(engine), tools_(tools)
{
    setObjectName("DeviceCenterDialog");
    setMinimumSize(900, 520);
    resize(1120, 650);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 12, 12);
    tabs_ = new QTabWidget;
    layout->addWidget(tabs_);
    tabs_->addTab(registerPage(), "");
    tabs_->addTab(scanPage(), "");
    connect(&sessions, &SessionStore::changed, this, [this] {
        QSet<QString> live;
        for (int i = 0; i < sessions_.count(); ++i)
            live.insert(sessions_.at(i).id);
        scans_.removeIf([&live](auto it) { return !live.contains(it.key()); });
        repaintScan();
    });
    connect(&engine, &ModbusEngine::result, this,
            [this](const QString &id, const QString &owner, int row, const QVariantMap &data) {
        if (owner == "scan" && scans_.contains(id) && row >= 0 && row < scans_[id].rules.size()) {
            scans_[id].done.insert(row, data);
            if (id == sessions_.current().id)
                repaintScan(row);
        }
        if (data.value("status") != "mbm_st_ok" || !data.contains("regs") || definitions_.isEmpty())
            return;
        const auto batch = Registers::samples(definitions_, data);
        if (batch.isEmpty())
            return;
        emit decoded(id, batch);
        if (owner != "scan")
            emit measurements(id, batch);
    });
    connect(&engine, &ModbusEngine::finished, this, [this](const QString &id, const QString &owner) {
        if (owner != "scan" || !scans_.contains(id))
            return;
        auto &scan = scans_[id];
        scan.cancelled = scan.done.size() < scan.rules.size();
        if (id == sessions_.current().id)
            repaintScan();
        emit stateChanged();
    });
    reload();
    refresh();
}

/**
 * registerPage() - 生成原版列顺序的定义页
 *
 * Return: 由设备中心页签接管的控件。
 */
QWidget *DeviceCenter::registerPage()
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    auto *bar = new QHBoxLayout;
    auto button = [&](const QString &key, auto fn) {
        auto *b = command("device_" + key, "PlotGhostBtn");
        connect(b, &QPushButton::clicked, this, fn);
        bar->addWidget(b);
    };
    button("add", [this] { addRow({{"address", table_->rowCount()}}); });
    button("delete", [this] {
        for (int i = table_->rowCount() - 1; i >= 0; --i)
            if (table_->selectionModel()->rowIntersectsSelection(i))
                table_->removeRow(i);
    });
    button("import", [this] { transfer(true); });
    button("export", [this] { transfer(false); });
    bar->addStretch();
    button("apply", [this] {
        save();
        if (settings_.status() == QSettings::NoError)
            emit linksChanged(trKey("device_saved"));
    });
    auto *help = new QPushButton("?");
    help->setObjectName("PlotHelpBtn");
    help->setFixedSize(26, 26);
    help->setProperty("ui_tip", "device_help_btn");
    help->setToolTip(tipHtml(trKey("device_help_btn")));
    connect(help, &QPushButton::clicked, this, [this] {
        recordHelp(this, "device");
    });
    bar->addWidget(help);
    layout->addLayout(bar);
    table_ = new QTableWidget(0, int(columns.size()));
    table_->setObjectName("DeviceRegisterTable");
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setAlternatingRowColors(true);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table_, &QWidget::customContextMenuRequested, this, &DeviceCenter::menu);
    layout->addWidget(table_, 1);
    return page;
}

/**
 * scanPage() - 设置扫描范围及结果控件
 *
 * Return: 由设备中心页签接管的控件。
 */
QWidget *DeviceCenter::scanPage()
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    auto *bar = new QHBoxLayout;
    auto spin = [&](const QString &key, int bottom, int top, int initial) {
        auto *box = new QSpinBox;
        box->setObjectName(key);
        box->setRange(bottom, top);
        box->setValue(initial);
        bar->addWidget(box);
        return box;
    };
    bar->addWidget(textLabel("device_scan_mode", ""));
    bar->addWidget(mode_ = new QComboBox);
    mode_->setObjectName("ScanMode");
    mode_->addItems({"", ""});
    bar->addWidget(slaveLabel_ = textLabel("device_col_slave", ""));
    slave_ = spin("ScanSlave", 0, 255, 1);
    bar->addWidget(textLabel("device_scan_from", ""));
    first_ = spin("ScanStart", 0, 247, 1);
    bar->addWidget(textLabel("device_scan_end", ""));
    last_ = spin("ScanEnd", 0, 247, 10);
    bar->addWidget(textLabel("device_col_func", ""));
    bar->addWidget(function_ = new QComboBox);
    function_->addItems({"03", "04"});
    bar->addWidget(textLabel("device_scan_timeout", ""));
    timeout_ = spin("ScanTimeout", 50, 5000, 300);
    timeout_->setSuffix(" ms");
    bar->addWidget(start_ = command("device_scan_start", "PlotGhostBtn"));
    stop_ = command("device_scan_stop", "PlotGhostBtn");
    bar->addWidget(stop_);
    bar->addStretch();
    layout->addLayout(bar);
    layout->addWidget(progress_ = new QProgressBar);
    results_ = new QTableWidget(0, 4);
    results_->setObjectName("ScanResults");
    results_->setSelectionBehavior(QAbstractItemView::SelectRows);
    results_->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(results_, 1);
    auto *bottom = new QHBoxLayout;
    bottom->addWidget(summary_ = new QLabel, 1);
    bottom->addWidget(add_ = command("device_scan_add_results", "PlotGhostBtn"));
    layout->addLayout(bottom);
    connect(mode_, &QComboBox::currentIndexChanged, this, [this](int i) {
        first_->setMaximum(i ? 65535 : 247);
        last_->setMaximum(first_->maximum());
        repaintScan();
    });
    connect(start_, &QPushButton::clicked, this, &DeviceCenter::begin);
    connect(stop_, &QPushButton::clicked, this, [this] {
        const auto id = sessions_.current().id;
        if (engine_.owner(id) == "scan")
            engine_.stop(id, "scan");
    });
    connect(add_, &QPushButton::clicked, this, [this] {
        const auto scan = scans_.value(sessions_.current().id);
        if (!scan.byAddress)
            return;
        QVariantList found;
        for (auto it = scan.done.begin(); it != scan.done.end(); ++it) {
            if (it.value().value("status") != "mbm_st_ok")
                continue;
            const auto row = scan.rules.at(it.key()).toMap();
            found.append(QVariantMap{{"name", row["name"]}, {"slave", row["unit"]},
                                     {"address", row["addr"]}, {"function", row["func"]}});
        }
        if (!found.isEmpty()) {
            replace(Registers::merge(collect(), found));
            tabs_->setCurrentIndex(0);
        }
    });
    return page;
}

/**
 * addRow() - 在表尾添加一条定义
 * @record: 用户数据，可省略默认项
 */
void DeviceCenter::addRow(const QVariantMap &record)
{
    int row = table_->rowCount();
    if (row >= 2000)
        return;
    table_->insertRow(row);
    const auto rec = Registers::normalize(record);
    for (int i = 0; i < columns.size(); ++i) {
        const auto key = columns.at(i);
        if (i == 3 || i == 5 || i == 6 || i == 11) {
            auto *box = new QComboBox;
            box->addItems(i == 3 ? QStringList{"03","04"} : i == 5 ? Registers::types
                          : i == 6 ? Registers::orders : QStringList{"0","1"});
            box->setCurrentText(i == 3 ? "0" + rec["function"].toString() : rec[key].toString());
            table_->setCellWidget(row, i, box);
        } else {
            auto *cell = new QTableWidgetItem;
            if (i == 0)
                cell->setCheckState(rec[key].toBool() ? Qt::Checked : Qt::Unchecked);
            else if (i >= 13) {
                const auto range = rec[key + "_lo"].toString() + ":" + rec[key + "_hi"].toString();
                if (range != ":")
                    cell->setText(range);
            } else
                cell->setText(rec[i == 4 ? QString("display_address") : key].toString());
            table_->setItem(row, i, cell);
        }
    }
}

/**
 * collect() - 把表格显示地址和阈值转换为存储形式
 *
 * Return: 以当前行序保存的配置副本。
 */
QVariantList DeviceCenter::collect() const
{
    QVariantList rows;
    for (int row = 0; row < table_->rowCount(); ++row) {
        QVariantMap rec;
        for (int i = 0; i < columns.size(); ++i) {
            auto key = columns.at(i);
            auto *cell = table_->item(row, i);
            if (!i) {
                rec[key] = cell->checkState() == Qt::Checked;
                continue;
            }
            const auto text = cell ? cell->text().trimmed()
                : static_cast<QComboBox *>(table_->cellWidget(row, i))->currentText();
            if (i >= 13) {
                rec[key + "_lo"] = text.section(':', 0, 0);
                rec[key + "_hi"] = text.section(':', 1, 1);
            } else
                rec[i == 3 ? QString("function") : i == 4 ? QString("display_address") : key] = text;
        }
        rows.append(Registers::normalize(rec));
    }
    return rows;
}

/**
 * replace() - 替换设备表，不立即写入用户设置
 * @rows: 设备定义
 */
void DeviceCenter::replace(const QVariantList &rows)
{
    table_->setUpdatesEnabled(false);
    table_->setRowCount(0);
    for (const auto &r : rows)
        addRow(r.toMap());
    table_->setUpdatesEnabled(true);
}

void DeviceCenter::reload()
{
    definitions_.clear();
    for (const auto &row : readList(settings_, "device_registers").mid(0, 2000))
        if (row.canConvert<QVariantMap>())
            definitions_.append(Registers::normalize(row.toMap()));
    replace(definitions_);
}

void DeviceCenter::flushPending()
{
    if (isVisible() && collect() != definitions_)
        save();
}

/**
 * save() - 同步改名与删除，并持久化应用的寄存器定义
 */
void DeviceCenter::save()
{
    const auto rows = collect();
    for (auto key : {"device_plot_tags", "device_dash_tags"}) {
        const auto tags = QVariant(readList(settings_, key)).toStringList();
        saveList(settings_, key, Registers::migrate(definitions_, rows, tags));
    }
    definitions_ = rows;
    saveList(settings_, "device_registers", rows);
    settings_.sync();
    if (settings_.status() == QSettings::NoError)
        emit definitionsSaved();
    if (settings_.status() != QSettings::NoError)
        QMessageBox::warning(this, windowTitle(), trKey("profile_save_fail_title"));
}

/**
 * transfer() - 完成文件选择后导入或导出表格
 * @importing: 为真则导入，解析失败保留当前表格
 */
void DeviceCenter::transfer(bool importing)
{
    auto path = importing ? QFileDialog::getOpenFileName(this, trKey("device_import"), {}, "CSV (*.csv)")
                          : QFileDialog::getSaveFileName(this, trKey("device_export"), "registers.csv", "CSV (*.csv)");
    const auto selectedPath = path;
    if (path.isEmpty())
        return;
    if (!importing && !path.endsWith(".csv", Qt::CaseInsensitive))
        path += ".csv";
    if (!confirmExportTarget(this, selectedPath, path))
        return;
    QVariantList rows;
    const auto error = importing ? Registers::readCsv(path, rows) : Registers::writeCsv(path, collect());
    if (!error.isEmpty())
        QMessageBox::warning(this, windowTitle(), error);
    else if (importing)
        replace(rows);
}

/**
 * menu() - 维护所选定义与图表、仪表盘的联动或生成主站请求
 * @pos: 表格视口坐标
 */
void DeviceCenter::menu(const QPoint &pos)
{
    const auto clicked = table_->rowAt(pos.y());
    if (clicked >= 0 && !table_->selectionModel()->rowIntersectsSelection(clicked))
        table_->selectRow(clicked);
    const auto rows = collect();
    QStringList names;
    QVariantList rules;
    const int fallback = table_->selectionModel()->hasSelection() ? -1 : table_->currentRow();
    bool valid = true;
    for (int row = 0; row < rows.size(); ++row) {
        if (row != fallback && !table_->selectionModel()->rowIntersectsSelection(row))
            continue;
        const auto r = rows.at(row).toMap();
        const auto type = r["type"].toString();
        const int quantity = type.endsWith("64") ? 4 : type.endsWith("32") ? 2 : 1;
        valid &= Registers::validRead(table_->item(row, 2)->text(), table_->item(row, 4)->text(),
                                     r["addr_base"].toInt(), quantity);
        names.append(r["name"].toString());
        rules.append(QVariantMap{{"name",r["name"]},{"unit",r["slave"]},{"enabled",r["enabled"]},
            {"addr",r["address"]},{"func",r["function"]},{"period",1000},
            {"qty",quantity}});
    }
    if (rules.isEmpty())
        return;
    names.removeDuplicates();
    QMenu menu(this);
    for (const auto &key : QStringList{"plot", "dash"}) {
        const auto setting = "device_" + key + "_tags";
        auto tags = QVariant(readList(settings_, setting)).toStringList();
        tags = Registers::migrate(definitions_, rows, tags);
        int missing = 0;
        for (const auto &name : std::as_const(names))
            missing += !tags.contains(name);
        const auto label = trKey("device_link_" + key + (missing ? "_add" : "_remove"))
            .replace("{n}", QString::number(missing ? missing : names.size()));
        menu.addAction(label, this, [this, key, setting, tags, names, missing]() mutable {
            save();
            for (const auto &name : std::as_const(names)) {
                tags.removeAll(name);
                if (missing)
                    tags.append(name);
            }
            saveList(settings_, setting, tags);
            settings_.sync();
            if (settings_.status() == QSettings::NoError) {
                emit linksChanged(trKey("device_link_done").replace("{name}", trKey("device_link_" + key))
                                  .replace("{n}", QString::number(names.size())));
            } else {
                QMessageBox::warning(this, windowTitle(), trKey("profile_save_fail_title"));
            }
        });
    }
    menu.addSeparator();
    menu.addAction(trKey("mbm_open") + "…", this, [this, rules, valid] {
        if (!valid) {
            QMessageBox::warning(this, trKey("mbm_open"), trKey("mbm_st_badparam"));
            return;
        }
        const auto prompt = uiLanguage() == "en" ? "Replace the current polling table with the selected registers?"
            : uiLanguage() == "zh_tw" ? "以選中暫存器替換目前輪詢表？" : "用选中的寄存器替换当前轮询表？";
        if (QMessageBox::question(this, trKey("mbm_open"), prompt, QMessageBox::Yes | QMessageBox::No,
                                  QMessageBox::No) == QMessageBox::Yes) {
            if (!tools_.applyRules(rules)) {
                QMessageBox::warning(this, trKey("mbm_open"), tools_.replacementError());
                return;
            }
            save();
            tools_.showMaster();
        }
    });
    menu.exec(table_->viewport()->mapToGlobal(pos));
}

/**
 * begin() - 使用当前会话顺序探测单寄存器，最多 512 项
 */
void DeviceCenter::begin()
{
    const int lo = first_->value(), hi = last_->value();
    if (lo > hi || hi - lo >= 512) {
        summary_->setText(trKey(lo > hi ? "device_scan_bad_range" : "device_scan_too_large")
                          .replace("{limit}", "512"));
        return;
    }
    const auto id = sessions_.current().id;
    Scan scan;
    scan.byAddress = mode_->currentIndex() == 1;
    for (int i = lo; i <= hi; ++i) {
        scan.rules.append(QVariantMap{{"enabled", true}, {"unit", scan.byAddress ? slave_->value() : i},
            {"name", QString(scan.byAddress ? "R%1" : "Slave %1").arg(i)},
            {"func", function_->currentIndex() + 3}, {"addr", scan.byAddress ? i : 0},
            {"qty", 1}, {"period", 1000}});
    }
    auto variant = tools_.variant();
    if (variant.isEmpty())
        variant = "auto";
    auto error = engine_.start(id, scan.rules, variant, timeout_->value(), false,
                               settings_.value("modbus_master_echo", false).toBool(), "scan");
    if (!error.isEmpty()) {
        summary_->setText(trKey(error));
        return;
    }
    scans_.insert(id, scan);
    repaintScan();
    emit stateChanged();
}

/**
 * repaintScan() - 恢复当前标签的扫描进度和接收结果
 * @row: 指定更新行，负数表示重新载入全部
 */
void DeviceCenter::repaintScan(int row)
{
    const auto id = sessions_.current().id;
    const auto scan = scans_.value(id);
    const bool addr = mode_->currentIndex() != 0;
    const bool busy = engine_.owner(id) == "scan";
    mode_->setEnabled(!busy);
    start_->setEnabled(!busy);
    slaveLabel_->setVisible(addr);
    slave_->setVisible(addr);
    add_->setVisible(addr);
    const int total = int(scan.rules.size());
    results_->setRowCount(total);
    progress_->setRange(0, qMax(1, total));
    if (total)
        progress_->setValue(int(scan.done.size()));
    else
        progress_->reset();
    int found = 0;
    for (int i = 0; i < total; ++i) {
        const auto data = scan.done.value(i);
        const auto status = data.value("status").toString();
        found += status == "mbm_st_ok";
        if (row >= 0 && row != i)
            continue;
        const auto rule = scan.rules.at(i).toMap();
        auto result = data.value("regs").toList();
        const auto key = status.isEmpty() ? "device_scan_waiting" : status == "mbm_st_ok" ? "device_scan_status_ok"
            : status == "mbm_st_timeout" ? "mbm_st_timeout" : status == "mbm_st_exc" ? "device_scan_status_exception"
            : "device_scan_status_error";
        QString value;
        if (!status.isEmpty() && status != "mbm_st_ok")
            value = trKey(status).replace("{code}", data.value("exception").toString());
        if (!result.isEmpty())
            value = result.first().toString() + "  (0x " + QString("%1").arg(result.first().toInt(), 4, 16, QChar('0')).toUpper() + ")";
        const QStringList line{QString::number(i + 1), rule[scan.byAddress ? "addr" : "unit"].toString(), trKey(key), value};
        for (int j = 0; j < 4; ++j)
            results_->setItem(i, j, new QTableWidgetItem(line.at(j)));
    }
    add_->setEnabled(addr && scan.byAddress && found > 0 && !busy);
    summary_->setText(scan.cancelled ? trKey("device_scan_cancelled") : !total ? QString()
        : trKey("device_scan_summary").replace("{done}", QString::number(scan.done.size()))
            .replace("{total}", QString::number(total)).replace("{found}", QString::number(found)));
}

void DeviceCenter::refresh()
{
    setWindowTitle(trKey("device_title"));
    tabs_->setTabText(0, trKey("device_register_tab"));
    tabs_->setTabText(1, trKey("device_scan_tab"));
    mode_->setItemText(0, trKey("device_scan_slave"));
    mode_->setItemText(1, trKey("device_scan_register"));
    QStringList names;
    for (const auto &key : columns)
        names << trKey("device_col_" + key);
    table_->setHorizontalHeaderLabels(names);
    results_->setHorizontalHeaderLabels({"#",trKey("device_scan_target"),trKey("device_scan_status"),trKey("device_scan_result")});
    setStyleSheet(uiColor("dialog_style") + toolStyle(
        "QDialog,QWidget{background-color:%1;color:%2} QSpinBox{padding:0 2px;max-height:21px}"
        "QTableWidget{background-color:%3;color:%2;"
        "alternate-background-color:%4;border:1px solid %5} QHeaderView::section{background-color:%4;"
        "color:%2;border:0;border-right:1px solid %5;padding:6px} QPushButton#PlotGhostBtn{background-color:%4;"
        "color:%2;border:1px solid %5;border-radius:6px;padding:5px 12px} QPushButton#PlotGhostBtn:hover{background:%6}"
        "QPushButton#PlotGhostBtn:disabled{color:%7;background:%1;}"
        "QPushButton#PlotHelpBtn{background:transparent;color:%7;border:1px solid %5;border-radius:13px;"
        "font: bold 13px 'Segoe UI'}")
        .arg(uiColor("window_bg"), uiColor("text"),uiColor("card_bg"),uiColor("input_bg"),
             uiColor("separator"),uiColor("ghost_hover"),uiColor("text_sec")));
    appearance().styleCombos(tabs_->widget(1));
    repaintScan();
}

/**
 * reject() - 按 Esc 或关闭窗口时均应用编辑并停止各会话的扫描
 */
void DeviceCenter::reject()
{
    save();
    for (const auto &id : scans_.keys())
        engine_.stop(id, "scan");
    QDialog::reject();
}
