/*
 * hardware_tools.cpp - BLE 扫描筛选和 RTT 驱动目录
 *
 * 目录与扫描分别使用独立进程，只把选中项交回打开窗口的会话。
 */
#include "ui/hardware_tools.h"
#include "session/session_store.h"
#include "transport/hardware_link.h"
#include "ui/appearance.h"
#include "ui/controls.h"
#include "ui/sidebar.h"
#include <QAbstractTableModel>
#include <QApplication>
#include <QBoxLayout>
#include <QGridLayout>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QHeaderView>
#include <QHideEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QScreen>
#include <QSettings>
#include <QSlider>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStyle>
#include <QTableWidget>

namespace {
const QStringList ruleNames{"hide_empty", "named_only", "connectable", "has_uuid",
                            "has_mfr", "hide_stale", "last_used"};
const QStringList deviceColumns{"vendor", "name", "core", "flash", "ram"};

/**
 * jsonSetting() - 读取旧版 JSON 对象设置
 * @settings: 当前配置
 * @name: 设置键
 *
 * Return: 无效或缺失时为空对象。
 */
QJsonObject jsonSetting(QSettings &settings, const QString &name)
{
    return QJsonDocument::fromJson(settings.value(name).toByteArray()).object();
}

/**
 * translateChildren() - 重译工具按钮、标签与复选框
 * @window: 包含 ui_key 控件的顶层窗口
 */
void translateChildren(QWidget *window)
{
    for (auto *item : window->findChildren<QWidget *>()) {
        const auto key = item->property("ui_key").toString();
        if (key.isEmpty())
            continue;
        if (auto *button = qobject_cast<QAbstractButton *>(item))
            button->setText(trKey(key));
        if (auto *label = qobject_cast<QLabel *>(item))
            label->setText(trKey(key));
    }
}

/**
 * rowLayout() - 建立采用原版间距的水平布局
 * @root: 接管布局的纵向容器
 *
 * Return: 新行的布局。
 */
QHBoxLayout *rowLayout(QVBoxLayout *root)
{
    auto *layout = new QHBoxLayout;
    layout->setSpacing(6);
    root->addLayout(layout);
    return layout;
}

/**
 * prepareTable() - 配置单选只读表格的行高、列宽和排序
 * @view: 所属工具持有的表格
 * @widths: 初始列宽，逻辑像素
 * @ble: BLE 表允许移动表头，RTT 表拉伸最后一列
 */
void prepareTable(QTableView *view, const QList<int> &widths, bool ble)
{
    view->verticalHeader()->hide();
    view->verticalHeader()->setDefaultSectionSize(ble ? 26 : 24);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setShowGrid(false);
    view->setAlternatingRowColors(true);
    view->setFont(monoFont(10));
    view->setSortingEnabled(true);
    view->sortByColumn(-1, Qt::AscendingOrder);
    auto *header = view->horizontalHeader();
    header->setStretchLastSection(!ble);
    header->setSectionsMovable(ble);
    header->setFirstSectionMovable(false);
    header->setMinimumSectionSize(48);
    header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    for (int col = 0; col < widths.size(); ++col)
        view->setColumnWidth(col, widths.at(col));
}

/**
 * dialogStyle() - 生成硬件工具共用的搜索、表格及应用主题
 *
 * Return: 当前主题的完整样式表。
 */
QString dialogStyle()
{
    return uiColor("dialog_style") + toolStyle(
        "QLineEdit#SnipSearch{background:%1;border:1px solid %2;border-radius:6px;padding:6px 10px;"
        "color:%3;font:12px 'Segoe UI'} QLineEdit#SnipSearch:focus{border-color:%4;background:%5}"
        "QTableView{background:%6;alternate-background-color:%7;color:%3;border:1px solid %2;"
        "border-radius:8px;gridline-color:%2;outline:0;selection-background-color:%4;selection-color:white}"
        "QTableView::item{padding:2px 6px} QHeaderView::section{background:%7;color:%8;border:0;"
        "border-bottom:1px solid %2;padding:4px 6px;font:11px 'Segoe UI'}")
        .arg(uiColor("input_bg"), uiColor("separator"), uiColor("text"), uiColor("accent"),
             uiColor("input_focus_bg"), uiColor("card_bg"), uiColor("window_bg"), uiColor("text_sec"));
}

/**
 * capacity() - 以 B、KB 或 MB 显示存储容量
 * @bytes: 原始字节数，零表示未知
 *
 * Return: 最多一位小数的显示值或破折号。
 */
QString capacity(qint64 bytes)
{
    if (bytes <= 0)
        return "—";
    if (bytes < 1024)
        return QString::number(bytes) + " B";
    const bool mb = bytes >= (1 << 20);
    auto text = QString::number(bytes / (mb ? 1048576. : 1024.), 'f', 1);
    if (text.endsWith(".0"))
        text.chop(2);
    return text + (mb ? " MB" : " KB");
}

class Devices final : public QAbstractTableModel {
public:
    using QAbstractTableModel::QAbstractTableModel;
    QJsonArray rows;

    /**
     * reset() - 原子替换只读驱动目录
     * @devices: 目录进程返回的全部设备
     */
    void reset(const QJsonArray &devices)
    {
        beginResetModel();
        rows = devices;
        endResetModel();
    }

    /**
     * rowCount() - 读取驱动设备数量
     * @parent: 模型父索引
     *
     * Return: 只有根下包含设备行。
     */
    int rowCount(const QModelIndex &parent) const override
    {
        return parent.isValid() ? 0 : int(rows.size());
    }

    /**
     * columnCount() - 读取驱动字段数
     * @parent: 模型父索引
     *
     * Return: 根下为五列，其余为零。
     */
    int columnCount(const QModelIndex &parent) const override
    {
        return parent.isValid() ? 0 : 5;
    }

    /**
     * data() - 读取设备属性，容量排序使用字节数
     * @index: 当前单元格
     * @role: 显示或排序角色
     *
     * Return: 格式化显示值或原始数值。
     */
    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || (role != Qt::DisplayRole && role != Qt::UserRole))
            return {};
        const auto item = rows.at(index.row());
        const auto value = item[index.column() ? deviceColumns.at(index.column()) : QString("manufacturer")];
        if (index.column() >= 3 && role == Qt::DisplayRole)
            return capacity(value.toInteger());
        return value.toVariant();
    }

    /**
     * headerData() - 返回本地化的器件列名
     * @section: 列号
     * @orientation: 表头方向
     * @role: 显示角色
     *
     * Return: 列名或无效值。
     */
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation == Qt::Horizontal && role == Qt::DisplayRole)
            return trKey("rtt_dev_col_" + deviceColumns.value(section));
        return {};
    }
};

class DeviceFilter final : public QSortFilterProxyModel {
public:
    using QSortFilterProxyModel::QSortFilterProxyModel;

    /**
     * apply() - 按厂商、内核和空格分隔的关键词筛选
     * @vendor: 厂商全称，空串为全部
     * @core: 内核全称，空串为全部
     * @query: 需同时匹配的多个词
     */
    void apply(const QString &vendor, const QString &core, const QString &query)
    {
        vendor_ = vendor;
        core_ = core;
        terms_ = query.simplified().split(' ', Qt::SkipEmptyParts);
        invalidateFilter();
    }

private:
    /**
     * filterAcceptsRow() - 将一条设备的三个文本列联合匹配
     * @row: 源模型行下标
     * @parent: 父索引
     *
     * Return: 所有条件均满足时为真。
     */
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override
    {
        const auto cell = [this, row, parent](int col) { return sourceModel()->index(row, col, parent).data().toString(); };
        if ((!vendor_.isEmpty() && cell(0) != vendor_) || (!core_.isEmpty() && cell(2) != core_))
            return false;
        if (terms_.isEmpty())
            return true;
        const auto text = cell(0) + " " + cell(1) + " " + cell(2);
        for (const auto &term : terms_)
            if (!text.contains(term, Qt::CaseInsensitive))
                return false;
        return true;
    }
    QString vendor_, core_;
    QStringList terms_;
};

class NumericCell final : public QTableWidgetItem {
public:
    using QTableWidgetItem::QTableWidgetItem;
    /**
     * operator<() - 广播信号质量、功率及观测间隔按数值排序
     * @other: 同列的另一个单元格
     *
     * Return: 自身数值更小时为真。
     */
    bool operator<(const QTableWidgetItem &other) const override
    {
        return data(Qt::UserRole).toInt() < other.data(Qt::UserRole).toInt();
    }
};
}

class RttDeviceDialog final : public QDialog {
public:
    /**
     * RttDeviceDialog() - 创建可检索、排序的非模态器件目录
     * @owner: 接管窗口的主窗
     */
    explicit RttDeviceDialog(QWidget *owner) : QDialog(owner, Qt::Window)
    {
        setObjectName("RttDeviceDialog");
        setMinimumSize(720, 460);
        resize(880, 620);
        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(14, 14, 14, 14);
        root->setSpacing(8);
        auto *top = rowLayout(root);
        top->addWidget(vendor_ = new QComboBox);
        top->addWidget(core_ = new QComboBox);
        vendor_->setMinimumWidth(150);
        core_->setMinimumWidth(130);
        for (auto *box : {vendor_, core_}) {
            box->setMaxVisibleItems(20);
            box->addItem("", "");
            connect(box, &QComboBox::currentIndexChanged, this, &RttDeviceDialog::filter);
        }
        top->addWidget(search = new QLineEdit, 1);
        search->setObjectName("SnipSearch");
        search->setClearButtonEnabled(true);
        connect(search, &QLineEdit::textChanged, this, &RttDeviceDialog::filter);
        auto *reset = command("rtt_dev_reset", "MsGhostBtn");
        reset->setMinimumHeight(28);
        top->addWidget(reset);
        connect(reset, &QPushButton::clicked, this, [this] {
            search->clear();
            vendor_->setCurrentIndex(0);
            core_->setCurrentIndex(0);
        });
        devices_ = new Devices(this);
        proxy_ = new DeviceFilter(this);
        proxy_->setSourceModel(devices_);
        proxy_->setSortCaseSensitivity(Qt::CaseInsensitive);
        proxy_->setSortRole(Qt::UserRole);
        table_ = new QTableView;
        table_->setObjectName("RttDeviceTable");
        table_->setModel(proxy_);
        prepareTable(table_, {150, 240, 130, 90, 90}, false);
#ifdef Q_OS_WIN
        search->setFixedHeight(31);
        vendor_->setFixedHeight(22);
        core_->setFixedHeight(22);
        table_->horizontalHeader()->setFixedHeight(28);
#endif
        root->addWidget(table_, 1);
        auto *driver = rowLayout(root);
        driver->addWidget(driver_ = new QLabel, 1);
        driver_->setObjectName("MsHint");
        driver_->setTextFormat(Qt::PlainText);
        driver_->setWordWrap(true);
        driver->addWidget(change = command("rtt_dev_driver_change", "MsGhostBtn"));
        change->setMinimumHeight(28);
        auto *actions = rowLayout(root);
        actions->addWidget(count_ = new QLabel, 1);
        count_->setObjectName("MsHint");
        actions->addWidget(use = command("rtt_dev_use", "MsGhostBtn"));
        auto *close = command("cancel", "MsGhostBtn");
        actions->addWidget(close);
        for (auto *button : {use, close})
            button->setMinimumSize(88, 30);
        connect(close, &QPushButton::clicked, this, &QDialog::hide);
        connect(table_, &QAbstractItemView::doubleClicked, use, &QPushButton::click);
        refresh();
    }

    /**
     * refresh() - 重译工具栏和表头并应用主题
     */
    void refresh()
    {
        setWindowTitle(trKey("rtt_dev_title"));
        search->setPlaceholderText(trKey("rtt_dev_search_ph"));
        vendor_->setItemText(0, trKey("rtt_dev_all_vendors"));
        core_->setItemText(0, trKey("rtt_dev_all_cores"));
        driver_->setText(path_.isEmpty() ? trKey("rtt_dev_driver_missing")
                                          : trKey("rtt_dev_driver").replace("{path}", path_));
        translateChildren(this);
        setStyleSheet(dialogStyle());
        emit devices_->headerDataChanged(Qt::Horizontal, 0, 4);
        filter();
    }

    /**
     * load() - 刷新设备和下拉候选并保留仍可用的筛选条件
     * @devices: 可用设备的完整目录
     * @path: 实际驱动路径，空串表示内置候选
     */
    void load(const QJsonArray &devices, const QString &path)
    {
        path_ = path;
        devices_->reset(devices);
        for (auto *combo : {vendor_, core_}) {
            const QSignalBlocker guard(combo);
            const auto keep = combo->currentData();
            const auto key = combo == vendor_ ? "manufacturer" : "core";
            QSet<QString> unique;
            for (const auto &device : devices)
                unique.insert(device.toObject().value(key).toString().trimmed());
            unique.remove("");
            auto values = unique.values();
            std::sort(values.begin(), values.end(), [](const QString &a, const QString &b) {
                const bool left = a.startsWith("0x", Qt::CaseInsensitive);
                const bool right = b.startsWith("0x", Qt::CaseInsensitive);
                return left == right ? a.compare(b, Qt::CaseInsensitive) < 0 : !left;
            });
            combo->clear();
            combo->addItem("", "");
            for (const auto &value : values)
                combo->addItem(value, value);
            selectValue(combo, keep);
        }
        refresh();
    }

    /**
     * selectDevice() - 将已配置的器件滚动到视口中央
     * @name: 器件名称
     */
    void selectDevice(const QString &name)
    {
        if (name.isEmpty())
            return;
        for (int i = 0; i < proxy_->rowCount(); ++i) {
            const auto index = proxy_->index(i, 1);
            if (index.data().toString() == name) {
                table_->setCurrentIndex(index);
                table_->scrollTo(index, QAbstractItemView::PositionAtCenter);
                break;
            }
        }
    }

    /**
     * selection() - 查询当前选中设备
     *
     * Return: 器件名，未选中时为空。
     */
    QString selection() const
    {
        return table_->currentIndex().siblingAtColumn(1).data().toString();
    }

    QPushButton *change, *use;
    QLineEdit *search;

private:
    /**
     * filter() - 刷新目录显示和统计数量
     */
    void filter()
    {
        proxy_->apply(vendor_->currentData().toString(), core_->currentData().toString(), search->text());
        count_->setText(trKey("rtt_dev_count").replace("{shown}", QString::number(proxy_->rowCount()))
                        .replace("{total}", QString::number(devices_->rows.size())));
    }

    QComboBox *vendor_, *core_;
    QTableView *table_;
    QLabel *driver_, *count_;
    Devices *devices_;
    DeviceFilter *proxy_;
    QString path_;
};

class BleScanDialog final : public QDialog {
public:
    /**
     * BleScanDialog() - 创建 BLE 广播、详情和筛选面板
     * @owner: 接管窗口的主窗
     * @settings: 当前窗口配置
     * @tools: 上报扫描错误的控制器
     */
    BleScanDialog(QWidget *owner, QSettings &settings, HardwareTools &tools)
        : QDialog(owner, Qt::Window), settings_(settings), tools_(tools)
    {
        setObjectName("BleScanDialog");
        setMinimumSize(900, 500);
        resize(1020, 640);
        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(14, 14, 14, 14);
        root->setSpacing(8);
        auto *top = rowLayout(root);
        top->addWidget(start_ = command("ble_scan_go", "BleScanStartBtn"));
        top->addWidget(stop_ = command("ble_scan_halt", "BleScanStopBtn"));
        top->addWidget(filter_ = command("ble_scan_filter", "BleFilterBtn"));
        top->addWidget(rssi_ = command("ble_scan_rssi_filter", "BleRssiBtn"));
        top->addWidget(count_ = new QLabel, 1);
        count_->setObjectName("MsHint");
        for (auto *button : {start_, stop_, filter_})
            button->setMinimumSize(96, 32);
        rssi_->setMinimumHeight(32);
        connect(start_, &QPushButton::clicked, this, &BleScanDialog::scan);
        connect(stop_, &QPushButton::clicked, this, &BleScanDialog::stop);
        rowLayout(root)->addWidget(search_ = new QLineEdit, 1);
        search_->setObjectName("SnipSearch");
        search_->setClearButtonEnabled(true);
#ifdef Q_OS_WIN
        search_->setFixedHeight(31);
#endif
        connect(search_, &QLineEdit::textChanged, this, &BleScanDialog::apply);
        auto *split = new QSplitter(Qt::Vertical);
        split->setObjectName("BleScanSplit");
        split->setChildrenCollapsible(false);
        split->setHandleWidth(8);
        table_ = new QTableWidget(0, 9);
        table_->setObjectName("BleScanTable");
        prepareTable(table_, {52, 168, 138, 148, 88, 48, 56, 56, 160}, true);
        split->addWidget(table_);
        auto *panel = new QWidget;
        auto *layout = new QVBoxLayout(panel);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(4);
        auto *header = rowLayout(layout);
        header->addWidget(textLabel("ble_scan_detail", "MsHint"), 1);
        header->addWidget(copy_ = command("ble_scan_copy", "MsGhostBtn"));
        copy_->setMinimumHeight(29);
        layout->addWidget(detail_ = new QPlainTextEdit, 1);
        detail_->setObjectName("BleAdvDetail");
        detail_->setReadOnly(true);
        detail_->setMinimumHeight(96);
        detail_->setFont(monoFont(10));
        split->addWidget(panel);
        split->setStretchFactor(0, 1);
        split->setStretchFactor(1, 0);
        split->setSizes({400, 196});
        root->addWidget(split, 1);
        auto *hint = textLabel("ble_scan_hint", "MsHint");
        hint->setWordWrap(true);
#ifdef Q_OS_WIN
        hint->setStyleSheet("font:11px 'Segoe UI'");
#endif
        root->addWidget(hint);
        auto *actions = rowLayout(root);
        actions->addWidget(use = command("ble_scan_use", "MsPrimaryBtn"));
        actions->addStretch();
        auto *close = command("cancel", "MsGhostBtn");
        actions->addWidget(close);
        use->setMinimumHeight(32);
        close->setMinimumHeight(32);
        connect(close, &QPushButton::clicked, this, &QDialog::close);
        connect(table_, &QTableWidget::itemDoubleClicked, use, &QPushButton::click);
        connect(table_, &QTableWidget::itemSelectionChanged, this, &BleScanDialog::details);
        connect(table_->horizontalHeader(), &QHeaderView::sortIndicatorChanged, this,
                &BleScanDialog::apply, Qt::QueuedConnection);
        connect(copy_, &QPushButton::clicked, this, [this] {
            QApplication::clipboard()->setText(detail_->toPlainText());
        });
        connect(&stale_, &QTimer::timeout, this, &BleScanDialog::apply);
        batch_.setSingleShot(true);
        batch_.setInterval(100);
        connect(&batch_, &QTimer::timeout, this, &BleScanDialog::flush);
        clock_.start();
        buildFilters();
        refresh();
    }

    /**
     * scan() - 开始一轮广播扫描并清除上轮结果
     */
    void scan()
    {
        if (worker_)
            return;
        table_->setRowCount(0);
        batch_.stop();
        changed_.clear();
        dirty_.clear();
        observations_.clear();
        addresses_.clear();
        worker_ = new HardwareWorker;
        connect(worker_, &HardwareWorker::packet, this, &BleScanDialog::observed);
        connect(worker_, &HardwareWorker::failed, this, [this](const QString &reason) {
            stop();
            count_->setText(trKey(reason));
            emit tools_.message(trKey(reason));
        });
        stale_.start(1000);
        apply();
        worker_->start({{"action", "scan"}});
    }

    /**
     * stop() - 结束扫描，保留已有广播供选择
     */
    void stop()
    {
        if (worker_) {
            worker_->disconnect(this);
            worker_->stop();
            worker_.clear();
        }
        flush();
    }

    /**
     * selection() - 获取当前选择的地址和可选名称
     *
     * Return: 有效选择对应的侧栏字段，无选择或已隐藏时为空。
     */
    QVariantMap selection() const
    {
        const int row = table_->currentRow();
        if (row < 0 || table_->isRowHidden(row) || !table_->item(row, 2))
            return {};
        const auto address = table_->item(row, 2)->text();
        return {{"ble_address", address}, {"ble_name", observations_.value(address).value("name")}};
    }

    /**
     * refresh() - 应用当前主题和界面语言并恢复本配置的筛选偏好
     */
    void refresh()
    {
        setWindowTitle(trKey("ble_scan_title"));
        translateChildren(this);
        master_->setAccessibleName(trKey("ble_filt_enable"));
        threshold_->setAccessibleName(trKey("ble_scan_rssi_filter"));
        filter_->setToolTip(tipHtml(trKey("ble_scan_filter_tip")));
        search_->setPlaceholderText(trKey("ble_scan_search_ph"));
        QStringList headers;
        for (const auto &key : {"no", "name", "addr", "uuid", "rssi", "tx", "conn", "int", "mfr"})
            headers << trKey(QString("ble_col_") + key);
        table_->setHorizontalHeaderLabels(headers);
        restoring_ = true;
        master_->setChecked(settings_.value("ble_filt_on", true).toBool());
        threshold_->setChecked(settings_.value("ble_rssi_filter_on", false).toBool());
        slider_->setValue(settings_.value("ble_rssi_min", -84).toInt());
        const auto rules = jsonSetting(settings_, "ble_filt_rules");
        for (const auto &key : ruleNames)
            checks_.value(key)->setChecked(rules.value(key).toBool(key == "hide_empty"));
        restoring_ = false;
        setStyleSheet(dialogStyle() + QString(
            "QLabel#MsHint{color:%1;font-size:11px} QLabel#MsHint[scanning=true]{color:%2;font-weight:600}"
            "QSplitter#BleScanSplit::handle:vertical{height:8px;background:transparent}"
            "QSplitter#BleScanSplit::handle:vertical:hover{background:%2}"
            "QTableWidget#BleScanTable{padding:2px;gridline-color:transparent}"
            "QTableWidget#BleScanTable::item{padding:4px 8px} QTableWidget#BleScanTable::item:selected{background:%2;color:white}"
            "QHeaderView::section{background:%3;border-right:1px solid %4;padding:6px 8px}"
            "QPlainTextEdit#BleAdvDetail{background:%5;color:%6;border:1px solid %4;border-radius:8px;padding:6px 8px}"
            "QPushButton,QPushButton#MsGhostBtn{background:%3;color:%6;border:1px solid %4;border-radius:8px;padding:6px 14px}"
            "QPushButton:hover{background:%7} QPushButton#MsGhostBtn:disabled{color:%1}"
            "QDialog#BleFilterPopup,QDialog#BleRssiPopup{border:1px solid %4;border-radius:8px}"
            "QPushButton#BlePopupClose{padding:0;font-size:16px}"
            "QPushButton#BleFilterBtn,QPushButton#BleRssiBtn{font-weight:600}"
            "QPushButton#BleRssiBtn{padding:6px 12px}"
            "QPushButton#BleFilterBtn[active=true], QPushButton#BleRssiBtn[active=true],"
            "QPushButton#BleScanStartBtn,QPushButton#MsPrimaryBtn{background:%2;color:white;border:none;font-weight:600}"
            "QPushButton#BleScanStopBtn{background:%8;color:white;border:none;font-weight:600}"
            "QPushButton#BleScanStopBtn:disabled{background:%3;color:%1;border:1px solid %4}"
            "QPushButton#BleScanStartBtn:disabled{background:%4;color:%1}"
            "QPushButton#BleScanStartBtn:hover,QPushButton#MsPrimaryBtn:hover{background:%9}"
            "QPushButton#BleScanStopBtn:hover{background:%10}"
            "QLabel#BleRssiValue{color:%2;font-weight:600} QSlider#BleRssiSlider::groove:horizontal"
            "{height:4px;background:%4;border-radius:2px} QSlider#BleRssiSlider::sub-page:horizontal{background:%2}"
            "QSlider#BleRssiSlider::handle:horizontal{width:14px;height:14px;margin:-6px 0;background:%2;border-radius:7px}")
            .arg(uiColor("text_sec"), uiColor("accent"), uiColor("card_bg"), uiColor("separator"),
                 uiColor("input_bg"), uiColor("text"), uiColor("ghost_hover"), uiColor("danger"),
                 uiColor("accent_hover"), uiColor("danger_hover")));
        for (int i = 0; i < table_->rowCount(); ++i) {
            const auto name = observations_.value(table_->item(i, 2)->text()).value("name").toString();
            if (name.isEmpty())
                table_->item(i, 1)->setText(trKey("ble_unnamed"));
        }
        apply();
    }

    QPushButton *use;

private:
    /**
     * buildFilters() - 构建过滤规则和 RSSI 阈值浮层
     */
    void buildFilters()
    {
        const auto popup = [this](QPushButton *button, const QString &name, int width) {
            auto *dialog = new QDialog(this, Qt::Popup);
            dialog->setObjectName(name);
            dialog->installEventFilter(this);
            dialog->setMinimumWidth(width);
            auto *layout = new QVBoxLayout(dialog);
            layout->setContentsMargins(16, 14, 16, 16);
            layout->setSpacing(10);
            auto *title = textLabel(button->property("ui_key").toString(), "");
            title->setFont(uiFont(14, true));
            auto *header = rowLayout(layout);
            header->addWidget(title, 1);
            auto *close = new QPushButton(QStringLiteral("×"));
            close->setObjectName("BlePopupClose");
            close->setFixedSize(26, 26);
            close->setAutoDefault(false);
            header->addWidget(close);
            connect(close, &QPushButton::clicked, dialog, &QDialog::reject);
            connect(button, &QPushButton::clicked, dialog, [button, dialog] {
                if (dialog->isVisible()) {
                    dialog->hide();
                    return;
                }
                if (dialog->property("suppressReopen").toBool()) {
                    dialog->setProperty("suppressReopen", false);
                    return;
                }
                dialog->adjustSize();
                auto pos = button->mapToGlobal(QPoint(0, button->height() + 6));
                const auto area = button->screen()->availableGeometry();
                pos.setX(qMax(area.left(), qMin(pos.x(), area.right() - dialog->width())));
                if (pos.y() + dialog->height() > area.bottom())
                    pos.setY(button->mapToGlobal(QPoint(0, -dialog->height() - 6)).y());
                dialog->move(pos);
                dialog->show();
            });
            return layout;
        };
        const auto check = [this](const QString &key) {
            auto *box = new QCheckBox;
            box->setObjectName(key);
            box->setProperty("ui_key", key);
            connect(box, &QCheckBox::toggled, this, &BleScanDialog::saveFilters);
            return box;
        };
        const auto toggle = [this](QVBoxLayout *panel, const QString &key) {
            auto *line = rowLayout(panel);
            auto *label = textLabel(key, "");
            auto *button = SideBar::createToggle(key, false);
            label->setBuddy(button);
            line->addWidget(label, 1);
            line->addWidget(button);
            connect(button, &QAbstractButton::toggled, this, &BleScanDialog::saveFilters);
            return button;
        };
        auto *filter = popup(filter_, "BleFilterPopup", 460);
        master_ = toggle(filter, "ble_filt_enable");
        filter->addWidget(textLabel("ble_filt_rules", "MsHint"));
        auto *grid = new QGridLayout;
        filter->addLayout(grid);
        int cell = 0;
        for (auto key : ruleNames) {
            grid->addWidget(checks_[key] = check("ble_filt_" + key), cell / 2, cell % 2);
            ++cell;
        }
        auto *rssi = popup(rssi_, "BleRssiPopup", 380);
        threshold_ = toggle(rssi, "ble_scan_rssi_filter");
        rssi->addWidget(textLabel("ble_scan_rssi_threshold", ""));
        rssi->addWidget(current_ = new QLabel);
        current_->setObjectName("BleRssiValue");
        auto *slider = rowLayout(rssi);
        slider->addWidget(new QLabel("-100"));
        slider->addWidget(slider_ = new QSlider(Qt::Horizontal), 1);
        slider_->setObjectName("BleRssiSlider");
        slider_->setRange(-100, -30);
        slider->addWidget(new QLabel("-30"));
        rssi->addWidget(hint_ = new QLabel);
        hint_->setWordWrap(true);
        hint_->setObjectName("MsHint");
        connect(slider_, &QSlider::valueChanged, this, &BleScanDialog::saveFilters);
    }

    /**
     * saveFilters() - 保存本窗口的 BLE 偏好并即时重新筛选
     */
    void saveFilters()
    {
        if (restoring_)
            return;
        QJsonObject rules;
        for (const auto &key : ruleNames)
            rules.insert(key, checks_.value(key)->isChecked());
        settings_.setValue("ble_filt_on", master_->isChecked());
        settings_.setValue("ble_filt_rules", QString::fromUtf8(QJsonDocument(rules).toJson(QJsonDocument::Compact)));
        settings_.setValue("ble_rssi_filter_on", threshold_->isChecked());
        settings_.setValue("ble_rssi_min", slider_->value());
        apply();
    }

    /**
     * describe() - 拼装可复制的广播详情
     * @info: 合并广播、扫描响应和上次连接时间的记录
     *
     * Return: 以换行分隔的本地化纯文本。
     */
    QString describe(const QVariantMap &info) const
    {
        QStringList lines;
        const auto add = [&](const QString &key, const QString &field, const QString &pattern = "{n}") {
            const auto value = info.value(field).toString();
            if (!value.isEmpty())
                lines << trKey(key).replace(pattern, value);
        };
        add("ble_adv_rssi", "rssi");
        add("ble_adv_tx", "power");
        if (!info.value("connectable").isNull())
            lines << trKey(info.value("connectable").toBool() ? "ble_adv_conn_yes" : "ble_adv_conn_no");
        add("ble_adv_type", "kind", "{kind}");
        add("ble_adv_interval", "interval");
        if (!info.value("flags").isNull()) {
            QStringList flags;
            for (const auto &key : info.value("flagKeys").toStringList())
                flags << trKey("ble_flag_" + key);
            lines << trKey("ble_adv_flags").replace("{bits}", flags.join(", "))
                .replace("{n}", QString("%1").arg(info.value("flags").toInt(), 2, 16, QChar('0')).toUpper());
        }
        add("ble_adv_appearance", "appearance", "{label}");
        add("ble_adv_svc_n", "count");
        if (!info.value("uuids").toString().isEmpty())
            lines << trKey("ble_adv_uuids") << info.value("uuids").toString();
        add("ble_adv_last_connect", "last", "{when}");
        if (!info.value("manufacturer").toList().isEmpty())
            lines << trKey("ble_adv_mfr") << info.value("manufacturer").toStringList();
        if (!info.value("service").toList().isEmpty())
            lines << trKey("ble_adv_svc_data") << info.value("service").toStringList();
        if (!info.value("raw").toString().isEmpty())
            lines << trKey(info.value("rebuilt").toBool() ? "ble_adv_raw_rebuilt" : "ble_adv_raw")
                  << info.value("raw").toString();
        return lines.join('\n');
    }

    /**
     * observed() - 按地址更新广播并计算观测间隔
     * @event: 包含广播详情的驱动进程事件
     */
    void observed(const QJsonObject &event)
    {
        const auto address = event.value("address").toString().toUpper();
        if (address.isEmpty())
            return;
        auto info = event.toVariantMap();
        const auto old = observations_.value(address);
        const auto now = clock_.elapsed();
        const auto dt = now - old.value("seen", now).toLongLong();
        if (dt >= 20 && dt <= 12000)
            info["interval"] = qRound(dt * .4 + old.value("interval", dt).toDouble() * .6);
        else if (old.contains("interval"))
            info["interval"] = old.value("interval");
        info["seen"] = now;
        observations_[address] = info;
        if (!dirty_.contains(address)) {
            changed_.append(address);
            dirty_.insert(address);
        }
        if (!batch_.isActive())
            batch_.start();
    }

    /**
     * flush() - 同一地址仅绘制最新广播，批次内只排序和过滤一次
     */
    void flush()
    {
        batch_.stop();
        const QSignalBlocker guard(table_);
        table_->setSortingEnabled(false);
        for (const auto &address : std::as_const(changed_))
            updateRow(address, observations_.value(address));
        changed_.clear();
        dirty_.clear();
        table_->setSortingEnabled(true);
        apply();
    }

    /**
     * updateRow() - 写入或替换一个地址对应的广播列
     * @address: 标准大写 BLE 地址
     * @info: 已合并广播及扫描响应的记录
     */
    void updateRow(const QString &address, const QVariantMap &info)
    {
        if (!addresses_.contains(address)) {
            int index = table_->rowCount();
            table_->insertRow(index);
            addresses_[address] = new QTableWidgetItem(address);
            table_->setItem(index, 2, addresses_.value(address));
            auto *number = new QTableWidgetItem;
            number->setTextAlignment(Qt::AlignCenter);
            table_->setItem(index, 0, number);
        }
        const int row = addresses_.value(address)->row();
        const auto name = info.value("name").toString();
        table_->setItem(row, 1, new QTableWidgetItem(name.isEmpty() ? trKey("ble_unnamed") : name));
        table_->setItem(row, 3, new QTableWidgetItem(info.value("uid").toString()));
        table_->setItem(row, 8, new QTableWidgetItem(info.value("mfr").toString()));
        const auto numeric = [this, row](int column, const QString &text, int value) {
            auto *item = new NumericCell(text);
            item->setData(Qt::UserRole, value);
            item->setTextAlignment(column == 6 ? Qt::AlignCenter : Qt::AlignRight | Qt::AlignVCenter);
            table_->setItem(row, column, item);
        };
        numeric(4, info.value("rssiText").toString(), info.value("rssi").isNull() ? -999 : info.value("rssi").toInt());
        const auto power = info.value("power");
        numeric(5, power.isNull() ? "" : (power.toInt() >= 0 ? "+" : "") + power.toString(),
                power.isNull() ? -999 : power.toInt());
        const auto connectable = info.value("connectable");
        numeric(6, connectable.isNull() ? trKey("ble_uuid_none") : connectable.toBool() ? "●" : "○",
                connectable.isNull() ? -1 : int(connectable.toBool()));
        numeric(7, info.value("interval", trKey("ble_uuid_none")).toString(), info.value("interval", -1).toInt());
    }

    /**
     * apply() - 按信号强度、设备属性、过期时间和搜索文字过滤列表
     */
    void apply()
    {
        const bool master = master_->isChecked();
        const bool rssi = master && threshold_->isChecked();
        for (auto *box : std::as_const(checks_))
            box->setEnabled(master);
        threshold_->setEnabled(master);
        slider_->setEnabled(rssi);
        const int level = slider_->value();
        const int bars = (level >= -95) + (level >= -80) + (level >= -65) + (level >= -50);
        current_->setText((bars ? QString("▂▄▆█").left(bars) + "  " : QString())
                          + QString::number(level) + " dBm");
        hint_->setText(trKey("ble_scan_rssi_hint").replace("{n}", QString::number(level)));
        for (QWidget *item : QList<QWidget *>{rssi_, threshold_, slider_, current_})
            item->setToolTip(tipHtml(hint_->text()));
        const auto style = [](QWidget *item, const char *name, bool active) {
            if (item->property(name).isValid() && item->property(name).toBool() == active)
                return;
            item->setProperty(name, active);
            item->style()->unpolish(item);
            item->style()->polish(item);
            item->update();
        };
        style(filter_, "active", master);
        style(rssi_, "active", rssi);
        style(count_, "scanning", !worker_.isNull());
        const auto history = jsonSetting(settings_, "ble_last_connect");
        const auto rule = [this, master](const QString &key) { return master && checks_.value(key)->isChecked(); };
        const auto query = search_->text().trimmed();
        const auto rows = table_->rowCount();
        int shown = 0;
        for (int row = 0; row < rows; ++row) {
            const auto address = table_->item(row, 2)->text();
            auto &info = observations_[address];
            const auto last = history.value(address).toDouble();
            if (last > 0 && last < 9e15)
                info["last"] = QDateTime::fromSecsSinceEpoch(qint64(last)).toString("yyyy-MM-dd HH:mm:ss");
            const auto text = describe(info);
            const bool stale = clock_.elapsed() - info.value("seen").toLongLong() > 8000;
            const bool named = !info.value("name").toString().isEmpty();
            const bool uuid = info.value("count").toInt() > 0;
            const bool maker = !info.value("manufacturer").toList().isEmpty();
            const bool empty = !named && !uuid && !maker && info.value("service").toList().isEmpty();
            QString haystack = text + " " + info.value("extra").toString();
            for (int col = 0; col < 9; ++col) {
                auto *cell = table_->item(row, col);
                cell->setToolTip(text);
                cell->setForeground(stale ? QBrush(QColor(uiColor("text_sec"))) : QBrush());
                if (col)
                    haystack += " " + cell->text();
            }
            const bool hide = (!query.isEmpty() && !haystack.contains(query, Qt::CaseInsensitive))
                || (rule("hide_empty") && empty) || (rule("named_only") && !named)
                || (rule("connectable") && !info.value("connectable").toBool())
                || (rule("has_uuid") && !uuid) || (rule("has_mfr") && !maker)
                || (rule("hide_stale") && stale) || (rule("last_used") && !last)
                || (rssi && (info.value("rssi").isNull() || info.value("rssi").toInt() < slider_->value()));
            table_->setRowHidden(row, hide);
            if (!hide && table_->horizontalHeader()->sortIndicatorSection() != 0)
                table_->item(row, 0)->setData(Qt::DisplayRole, ++shown);
            else if (!hide)
                ++shown;
        }
        const auto key = QString(worker_ ? "ble_scan_status_on" : "ble_scan_status_off")
            + (shown < rows ? "_filt" : "");
        count_->setText(trKey(key).replace("{n}", QString::number(rows)).replace("{shown}", QString::number(shown)));
        start_->setEnabled(!worker_);
        stop_->setEnabled(worker_);
        details();
    }

    /**
     * details() - 同步当前选中项的明细和复制按钮
     */
    void details()
    {
        const auto address = selection().value("ble_address").toString();
        const auto text = address.isEmpty() ? trKey("ble_scan_detail_empty") : describe(observations_.value(address));
        if (detail_->toPlainText() != text)
            detail_->setPlainText(text);
        copy_->setEnabled(!address.isEmpty());
    }

    /**
     * eventFilter() - 防止点击浮层原按钮时释放事件立即重开浮层
     * @object: 受监视的筛选或信号强度浮层
     * @event: Qt 派发的事件
     *
     * Return: 由基类继续派发当前事件。
     */
    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (event->type() == QEvent::Hide && QApplication::mouseButtons() != Qt::NoButton) {
            object->setProperty("suppressReopen", true);
            auto *release = new QTimer(object);
            connect(release, &QTimer::timeout, object, [object, release] {
                if (QApplication::mouseButtons() == Qt::NoButton) {
                    object->setProperty("suppressReopen", false);
                    release->stop();
                    release->deleteLater();
                }
            });
            release->start(30);
        }
        return QDialog::eventFilter(object, event);
    }

    /**
     * hideEvent() - 关闭广播窗口时停止扫描和过期检测
     * @event: Qt 借用的隐藏事件
     */
    void hideEvent(QHideEvent *event) override
    {
        if (!event->spontaneous()) {
            stale_.stop();
            stop();
        }
        QDialog::hideEvent(event);
    }

    QSettings &settings_;
    HardwareTools &tools_;
    QPointer<HardwareWorker> worker_;
    QTableWidget *table_;
    QPlainTextEdit *detail_;
    QLineEdit *search_;
    QLabel *count_, *current_, *hint_;
    QPushButton *start_, *stop_, *copy_, *filter_, *rssi_;
    QAbstractButton *master_, *threshold_;
    QSlider *slider_;
    QHash<QString, QCheckBox *> checks_;
    QHash<QString, QVariantMap> observations_;
    QHash<QString, QTableWidgetItem *> addresses_;
    QStringList changed_;
    QSet<QString> dirty_;
    QElapsedTimer clock_;
    QTimer stale_, batch_;
    bool restoring_ = false;
};

HardwareTools::HardwareTools(QWidget *parent, QSettings &settings, SessionStore &sessions)
    : QObject(parent), window_(parent), settings_(settings), sessions_(sessions)
{
    connect(&sessions_, &SessionStore::changed, this, &HardwareTools::syncSession);
    connect(&sessions_, &SessionStore::linkUpdated, this, &HardwareTools::syncSession);
}

HardwareTools::~HardwareTools()
{
    stopAll();
    delete ble_;
    delete rtt_;
}

void HardwareTools::showBle()
{
#ifndef Q_OS_WIN
    if (!qEnvironmentVariableIntValue("COMMTOOL_SIMULATE_HARDWARE")) {
        emit message(trKey("ble_err_windows_only"));
        return;
    }
#endif
    if (sessions_.current().generation)
        return;
    if (!ble_) {
        ble_ = new BleScanDialog(window_, settings_, *this);
        connect(ble_->use, &QPushButton::clicked, this, [this] {
            const auto changes = ble_->selection();
            if (changes.isEmpty())
                return;
            ble_->hide();
            if (bleId_ == sessions_.current().id && !sessions_.current().generation)
                emit fieldsSelected(bleId_, changes);
        });
    }
    bleId_ = sessions_.current().id;
    if (window_->testAttribute(Qt::WA_DontShowOnScreen))
        ble_->setAttribute(Qt::WA_DontShowOnScreen);
    ble_->refresh();
    ble_->showNormal();
    ble_->raise();
    ble_->activateWindow();
    ble_->scan();
}

void HardwareTools::showRtt()
{
    if (!rtt_) {
        rtt_ = new RttDeviceDialog(window_);
        connect(rtt_->use, &QPushButton::clicked, this, [this] {
            const auto name = rtt_->selection();
            if (name.isEmpty())
                return;
            if (rttId_ != sessions_.current().id || sessions_.current().generation) {
                emit message(trKey("rtt_dev_need_close"));
                return;
            }
            rtt_->hide();
            emit fieldsSelected(rttId_, {{"rtt_device", name}});
        });
        connect(rtt_->change, &QPushButton::clicked, this, [this] {
            const QFileInfo info(settings_.value("rtt_dll_path").toString());
            const auto folder = QFileDialog::getExistingDirectory(rtt_, trKey("rtt_dev_driver_pick"),
                info.isDir() ? info.filePath() : info.absolutePath());
            if (!folder.isEmpty())
                catalog(false, folder);
        });
    }
    rttId_ = sessions_.current().id;
    if (window_->testAttribute(Qt::WA_DontShowOnScreen))
        rtt_->setAttribute(Qt::WA_DontShowOnScreen);
    rtt_->showNormal();
    rtt_->raise();
    rtt_->activateWindow();
    rtt_->search->setFocus();
    rtt_->search->selectAll();
    rtt_->selectDevice(sessions_.current().fields.value("rtt_device").toString());
    catalog(false);
}

void HardwareTools::refreshProbes()
{
    catalog(true);
}

void HardwareTools::refresh()
{
    if (ble_)
        ble_->refresh();
    if (rtt_)
        rtt_->refresh();
}

void HardwareTools::stopAll()
{
    if (ble_)
        ble_->hide();
    if (rtt_)
        rtt_->hide();
    if (catalog_) {
        catalog_->disconnect(this);
        catalog_->stop();
        catalog_.clear();
    }
}

/**
 * catalog() - 合并重复的目录或探针请求，手选目录校验通过后才持久化
 * @probesOnly: 仅查询探针，跳过器件目录
 * @directory: 手选驱动目录，为空时按已有偏好发现
 */
void HardwareTools::catalog(bool probesOnly, const QString &directory)
{
    if (catalog_) {
        if (directory.isEmpty() && (probesOnly || !probesOnly_))
            return;
        catalog_->disconnect(this);
        catalog_->stop();
    }
    probesOnly_ = probesOnly;
    catalog_ = new HardwareWorker;
    connect(catalog_, &HardwareWorker::packet, this, [this, directory, probesOnly](const QJsonObject &event) {
        catalog_.clear();
        if (!directory.isEmpty())
            settings_.setValue("rtt_dll_path", directory);
        if (!probesOnly && rtt_) {
            const auto rows = event.value("devices").toArray();
            rtt_->load(rows, event.value("path").toString());
            rtt_->selectDevice(sessions_.current().fields.value("rtt_device").toString());
        }
        emit probesReady(event.value("probes").toVariant().toStringList());
    });
    connect(catalog_, &HardwareWorker::failed, this, [this](const QString &reason) {
        catalog_.clear();
        emit message(trKey(reason));
    });
    catalog_->start({{"action", probesOnly ? "probes" : "catalog"},
                     {"validate", !directory.isEmpty()},
                     {"rtt_dll_path", directory.isEmpty() ? settings_.value("rtt_dll_path").toString() : directory}});
}

/**
 * syncSession() - 结束已离开的扫描，按成功连接更新最近使用的 80 个 BLE 地址
 */
void HardwareTools::syncSession()
{
    const auto &s = sessions_.current();
    if (ble_ && (s.id != bleId_ || s.generation))
        ble_->hide();
    if (rtt_ && s.id != rttId_)
        rtt_->hide();
    QSet<QString> live;
    for (int i = 0; i < sessions_.count(); ++i) {
        const auto &current = sessions_.at(i);
        live.insert(current.id);
        if (!current.open || current.protocol != "BLE" || saved_.value(current.id) == current.generation)
            continue;
        saved_[current.id] = current.generation;
        auto address = current.fields.value("ble_address").toString().trimmed().toUpper().replace('-', ':');
        if (address.isEmpty())
            continue;
        if (address.size() == 12)
            for (int pos = 10; pos > 0; pos -= 2)
                address.insert(pos, ':');
        auto data = jsonSetting(settings_, "ble_last_connect");
        data.insert(address, QDateTime::currentMSecsSinceEpoch() / 1000.);
        auto addresses = data.keys();
        if (addresses.size() > 80) {
            std::sort(addresses.begin(), addresses.end(), [&data](const QString &a, const QString &b) {
                return data.value(a).toDouble() > data.value(b).toDouble();
            });
            for (int j = 80; j < addresses.size(); ++j)
                data.remove(addresses.at(j));
        }
        settings_.setValue("ble_last_connect", QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact)));
    }
    saved_.removeIf([&live](auto it) { return !live.contains(it.key()); });
}
