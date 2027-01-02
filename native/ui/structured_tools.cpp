/*
 * structured_tools.cpp - 实时采样、筛选、文件交换及按单调时钟回放
 *
 * 表格只保留屏幕所需的最后 5000 行，导出始终使用整个筛选集。
 */
#include "ui/export_target.h"
#include "ui/structured_tools.h"
#include "ui/frame_tools.h"
#include "session/session_store.h"
#include "ui/appearance.h"
#include "ui/controls.h"
#include "ui/dashboard_tools.h"
#include <QAbstractTableModel>
#include <QBoxLayout>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QSettings>
#include <QTableView>
#include <QtConcurrentRun>
#include <cmath>

namespace {
const QStringList columns{"time", "source", "tag", "value", "unit", "level", "raw"};

/**
 * struct ImportResult - 在工作线程准备的独立数据
 * @rows: 成功读取的新样本
 * @error: 失败时的错误信息
 * @truncated: 是否超过 20 万条记录限制
 */
struct ImportResult {
    QList<Structured::Row> rows;
    QString error;
    bool truncated = false;
};

/**
 * valueText() - 生成原版列表数值文本
 * @value: 数值、文本或缺失值
 *
 * Return: 浮点数取九位有效数字，其他值按原文显示。
 */
QString valueText(const QVariant &value)
{
    return value.typeId() == QMetaType::Double ? QString::number(value.toDouble(), 'g', 9)
                                               : value.toString();
}
}

class SampleTable final : public QAbstractTableModel {
public:
    using QAbstractTableModel::QAbstractTableModel;
    QList<Structured::Row> shown;

    /**
     * replace() - 截取最新可见样本，作为一次回放的稳定快照
     * @rows: 当前已收录的完整数据
     * @matches: 所有符合筛选条件的行下标
     */
    void replace(const QList<Structured::Row> &rows, const QList<int> &matches)
    {
        beginResetModel();
        shown.clear();
        const int first = qMax(0, int(matches.size()) - Structured::displayRows);
        for (int i = first; i < matches.size(); ++i)
            shown.append(rows.at(matches.at(i)));
        endResetModel();
    }

    /**
     * retranslate() - 更新已显示的级别文案和表头
     */
    void retranslate()
    {
        emit headerDataChanged(Qt::Horizontal, 0, int(columns.size()) - 1);
        if (!shown.isEmpty())
            emit dataChanged(index(0, 5), index(int(shown.size()) - 1, 5));
    }

    /**
     * rowCount() - 查询当前可见行数
     * @parent: 根索引或单元格索引
     *
     * Return: 根下为可见行数，其余为零。
     */
    int rowCount(const QModelIndex &parent) const override
    {
        return parent.isValid() ? 0 : int(shown.size());
    }

    /**
     * columnCount() - 查询本表列数
     * @parent: 根索引或单元格索引
     *
     * Return: 根下为七列，其余为零。
     */
    int columnCount(const QModelIndex &parent) const override
    {
        return parent.isValid() ? 0 : int(columns.size());
    }

    /**
     * headerData() - 使用当前语言解析表头
     * @section: 从零开始的列或行号
     * @orientation: 横向为表头，纵向为行号
     * @role: Qt 表头数据角色
     *
     * Return: 本地化列名或 Qt 默认数据。
     */
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation == Qt::Horizontal && role == Qt::DisplayRole)
            return trKey("structured_col_" + columns.value(section));
        return QAbstractTableModel::headerData(section, orientation, role);
    }

    /**
     * data() - 仅在绘制可见单元格时转换样本
     * @index: 行列位置
     * @role: Qt 数据角色
     *
     * Return: 显示文本，无对应数据时返回无效值。
     */
    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || index.row() >= shown.size() || role != Qt::DisplayRole)
            return {};
        const auto &row = shown.at(index.row());
        switch (index.column()) {
        case 0:
            if (std::abs(row.timestamp) >= 9e15)
                return {};
            return QDateTime::fromMSecsSinceEpoch(qint64(row.timestamp * 1000.))
                .toString("yyyy-MM-dd HH:mm:ss.zzz");
        case 1: return row.source;
        case 2: return row.tag;
        case 3: return valueText(row.value);
        case 4: return row.unit;
        case 5: return row.level == "warn" || row.level == "alarm"
                    ? trKey("structured_level_" + row.level) : QString();
        case 6: return row.raw;
        default: return {};
        }
    }
};

StructuredTools::StructuredTools(QWidget *parent, QSettings &settings, SessionStore &sessions, FrameTools *frames)
    : QDialog(parent, Qt::Window), settings_(settings), sessions_(sessions), frames_(frames)
{
    setObjectName("StructuredRecordDialog");
    setMinimumSize(760, 440);
    resize(1050, 620);
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(12, 12, 12, 12);
    auto *bar = new QHBoxLayout;
    bar->addWidget(record_ = command("structured_start", "PlotGhostBtn"));
    bar->addWidget(clear_ = command("structured_clear", "PlotGhostBtn"));
    bar->addWidget(open_ = command("structured_open", "PlotGhostBtn"));
    bar->addWidget(save_ = command("structured_save", "PlotGhostBtn"));
    bar->addWidget(speed_ = new QComboBox);
    speed_->setObjectName("StructuredSpeed");
    for (double factor : {.5, 1., 2., 5.})
        speed_->addItem(QString::number(factor) + "x", factor);
    speed_->setCurrentIndex(1);
    bar->addWidget(pause_ = command("structured_replay_pause", "PlotGhostBtn"));
    bar->addWidget(play_ = command("structured_replay", "PlotGhostBtn"));
    bar->addStretch(1);
    bar->addWidget(source_ = new QComboBox);
    source_->setObjectName("StructuredSource");
    source_->addItem("", "");
    source_->addItem("Modbus", "modbus");
    source_->addItem("Protocol", "protocol");
#ifdef Q_OS_WIN
    for (auto *box : {speed_, source_})
        box->setFixedHeight(22);
#endif
    bar->addWidget(search_ = new QLineEdit);
    search_->setObjectName("StructuredSearch");
    bar->addWidget(help_ = new QPushButton("?"));
    help_->setObjectName("PlotHelpBtn");
    help_->setFixedSize(26, 26);
    help_->setCursor(Qt::PointingHandCursor);
    outer->addLayout(bar);
    table_ = new QTableView;
    table_->setObjectName("StructuredTable");
    table_->setModel(model_ = new SampleTable(table_));
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->horizontalHeader()->setStretchLastSection(true);
    outer->addWidget(table_, 1);
    outer->addWidget(status_ = new QLabel);
    status_->setObjectName("StructuredStatus");
    status_->setTextFormat(Qt::PlainText);
    timer_.setInterval(20);
    searchTimer_.setSingleShot(true);
    searchTimer_.setInterval(200);
    flush_.setSingleShot(true);
    flush_.setInterval(100);
    connect(&timer_, &QTimer::timeout, this, &StructuredTools::tick);
    connect(&flush_, &QTimer::timeout, this, &StructuredTools::updateRows);
    connect(&searchTimer_, &QTimer::timeout, this, &StructuredTools::rebuild);
    connect(search_, &QLineEdit::textChanged, this, [this] { searchTimer_.start(); });
    connect(source_, &QComboBox::currentIndexChanged, this, &StructuredTools::rebuild);
    connect(record_, &QPushButton::clicked, this, [this] { setRecording(!recording_); });
    connect(clear_, &QPushButton::clicked, this, [this] {
        ++pending_;
        open_->setEnabled(true);
        rows_.clear();
        truncated_ = false;
        rebuild();
    });
    connect(open_, &QPushButton::clicked, this, &StructuredTools::openCsv);
    connect(save_, &QPushButton::clicked, this, &StructuredTools::exportRows);
    connect(help_, &QPushButton::clicked, this, [this] { recordHelp(this, "structured"); });
    connect(play_, &QPushButton::clicked, this, &StructuredTools::toggleReplay);
    connect(pause_, &QPushButton::clicked, this, &StructuredTools::pauseReplay);
    connect(speed_, &QComboBox::currentIndexChanged, this, [this] {
        if (timer_.isActive())
            elapsed_ += clock_.restart() * .001 * speedFactor_;
        speedFactor_ = speed_->currentData().toDouble();
    });
    connect(&sessions_, &SessionStore::changed, this, &StructuredTools::trackSession);
    connect(&sessions_, &SessionStore::linkUpdated, this, &StructuredTools::trackSession);
    if (frames_) {
        connect(frames_, &FrameTools::diagnosticsReset, this, &StructuredTools::syncState);
        connect(&sessions_, &SessionStore::traffic, this, [this](int index, bool tx) {
            if (!tx && index == sessions_.currentIndex() && isVisible() && !flush_.isActive()
                && !timer_.isActive() && !paused_)
                flush_.start();
        });
    }
    trackSession();
    refresh();
}

void StructuredTools::showDialog()
{
    if (parentWidget() && parentWidget()->testAttribute(Qt::WA_DontShowOnScreen))
        setAttribute(Qt::WA_DontShowOnScreen);
    if (!isVisible())
        rebuild();
    showNormal();
    raise();
    activateWindow();
}

void StructuredTools::refresh()
{
    setWindowTitle(trKey("structured_title"));
    for (auto *button : {open_, save_, clear_})
        button->setText(trKey(button->property("ui_key").toString()));
    search_->setPlaceholderText(trKey("structured_search"));
    source_->setItemText(0, trKey("structured_all_sources"));
    help_->setToolTip(tipHtml(trKey("structured_help_btn")));
    model_->retranslate();
    setStyleSheet(uiColor("dialog_style") + toolStyle(
        "QDialog{background:%1;color:%2} QTableView{background:%3;color:%2;"
        "alternate-background-color:%4;border:1px solid %5}"
        "QHeaderView::section{background:%4;color:%2;border:0;border-right:1px solid %5;padding:6px}"
        "QPushButton#PlotGhostBtn{background:%4;color:%2;border:1px solid %5;border-radius:6px;padding:5px 12px}"
        "QPushButton#PlotGhostBtn:hover{background:%6} QPushButton#PlotHelpBtn{background:transparent;"
        "color:%7;border:1px solid %5;border-radius:13px;font:bold 13px 'Segoe UI'}"
        "QPushButton#PlotHelpBtn:hover{background:%6;color:%8}")
        .arg(uiColor("window_bg"), uiColor("text"), uiColor("card_bg"), uiColor("input_bg"),
             uiColor("separator"), uiColor("ghost_hover"), uiColor("text_sec"), uiColor("accent")));
    appearance().styleCombos(this);
    syncState();
}

void StructuredTools::reload()
{
    stopAll();
    rows_.clear();
    truncated_ = false;
    rules_.clear();
    spec_.clear();
    rebuild();
}

void StructuredTools::stopAll()
{
    ++pending_;
    open_->setEnabled(true);
    stopReplay();
    setRecording(false);
    searchTimer_.stop();
    flush_.stop();
    hide();
}

bool StructuredTools::recording() const
{
    return recording_;
}

void StructuredTools::samples(const QString &id, const QVariantList &rows)
{
    if (!recording_ || id != sessions_.current().id || truncated_)
        return;
    QList<Structured::Row> batch;
    for (const auto &item : rows)
        batch.append(Structured::Row::fromMap(item.toMap()));
    append(batch);
}

void StructuredTools::frame(const QString &id, const QByteArray &bytes)
{
    if (!recording_ || id != sessions_.current().id || truncated_)
        return;
    auto spec = settings_.value("frame_rules").toString();
    if (spec.isEmpty() && !settings_.value("frame_fields").toString().trimmed().isEmpty())
        spec = settings_.value("frame_header").toString() + " | " + settings_.value("frame_fields").toString();
    if (spec != spec_) {
        spec_ = spec;
        rules_ = Frames::parse(spec);
    }
    append(Structured::decode(rules_, bytes));
}

void StructuredTools::jumpTo(qint64 wallMs)
{
    if (rows_.isEmpty())
        return;
    /* 隐藏窗口会停掉筛选定时器，定位前按当前输入重算一次。 */
    rebuild();
    if (model_->shown.isEmpty())
        return;
    if (parentWidget() && parentWidget()->testAttribute(Qt::WA_DontShowOnScreen))
        setAttribute(Qt::WA_DontShowOnScreen);
    showNormal();
    raise();
    activateWindow();
    int nearest = -1;
    double best = 0;
    for (int i = 0; i < model_->shown.size(); ++i) {
        const auto delta = std::abs(model_->shown.at(i).timestamp - wallMs * .001);
        if (nearest == -1 || delta < best) {
            nearest = i;
            best = delta;
        }
    }
    if (nearest >= 0) {
        table_->selectRow(nearest);
        table_->scrollTo(model_->index(nearest, 0));
    }
}

/**
 * trackSession() - 切换时停止旧会话回放，同一目标自动重连保留记录开关
 */
void StructuredTools::trackSession()
{
    const auto &s = sessions_.current();
    if (s.id == currentId_ && s.generation == generation_)
        return;
    /* 自动重试持有非零代次，主动关闭或放弃重试才释放代次。 */
    if (generation_ && currentId_ == s.id && !s.generation)
        setRecording(false);
    currentId_ = s.id;
    generation_ = s.generation;
    stopReplay();
    if (isVisible())
        updateRows();
}

/**
 * setRecording() - 启停采样并通知工作区
 * @enabled: 目标状态，继续记录时不清空历史
 */
void StructuredTools::setRecording(bool enabled)
{
    if (recording_ == enabled)
        return;
    recording_ = enabled;
    if (!enabled && !timer_.isActive() && !paused_)
        updateRows();
    syncState();
    emit stateChanged();
}

/**
 * append() - 向内存记录器追加数据，延后表格重绘
 * @batch: 全部已规整的字段样本
 */
void StructuredTools::append(const QList<Structured::Row> &batch)
{
    for (const auto &row : batch) {
        if (rows_.size() >= Structured::maxRows) {
            truncated_ = true;
            break;
        }
        if (!row.tag.isEmpty())
            rows_.append(row);
    }
    if (isVisible() && !flush_.isActive() && !timer_.isActive() && !paused_)
        flush_.start();
}

/**
 * rebuild() - 改变筛选时废弃旧回放游标和索引
 */
void StructuredTools::rebuild()
{
    searchTimer_.stop();
    stopReplay();
    processed_ = 0;
    filtered_.clear();
    filterSource_ = source_->currentData().toString();
    query_ = search_->text().trimmed();
    updateRows();
}

/**
 * updateRows() - 只筛选上次刷新以来新增的记录，回放时不覆盖其快照
 */
void StructuredTools::updateRows()
{
    flush_.stop();
    if (timer_.isActive() || paused_)
        return;
    const int previous = int(filtered_.size());
    const bool reset = !processed_;
    while (processed_ < rows_.size()) {
        if (rows_.at(processed_).matches(filterSource_, query_))
            filtered_.append(processed_);
        ++processed_;
    }
    if (reset || previous != filtered_.size())
        model_->replace(rows_, filtered_);
    syncState();
}

/**
 * syncState() - 按真实运行状态同步按钮与记录计数
 */
void StructuredTools::syncState()
{
    const auto setKey = [](QPushButton *button, const QString &key) {
        button->setProperty("ui_key", key);
        button->setText(trKey(key));
    };
    setKey(record_, recording_ ? "structured_stop" : "structured_start");
    setKey(pause_, paused_ ? "structured_replay_resume" : "structured_replay_pause");
    setKey(play_, paused_ || timer_.isActive() ? "structured_replay_stop" : "structured_replay");
    auto text = trKey("structured_status").replace("{count}", QString::number(rows_.size()))
                                         .replace("{shown}", QString::number(filtered_.size()));
    const auto stats = frames_ && frames_->hasAnalysis() ? frames_->diagnostics() : Frames::Diagnostics{};
    if (stats.frames || stats.oob || !stats.reason.isEmpty())
        text += "  ·  " + trKey("frame_diag_summary").replace("{chunks}", QString::number(stats.chunks))
            .replace("{frames}", QString::number(stats.frames)).replace("{matched}", QString::number(stats.matched))
            .replace("{fields}", QString::number(stats.fields));
    if (truncated_)
        text += uiLanguage() == "en" ? "  ·  Row limit reached" : "  ·  已达记录上限";
    status_->setText(text);
}

/**
 * stopReplay() - 结束回放并清除暂停偏移量
 */
void StructuredTools::stopReplay()
{
    timer_.stop();
    paused_ = false;
    elapsed_ = 0;
    cursor_ = 0;
    syncState();
}

/**
 * toggleReplay() - 冻结当前显示的记录开始回放，或结束已启动的回放
 */
void StructuredTools::toggleReplay()
{
    if (paused_ || timer_.isActive()) {
        stopReplay();
        updateRows();
        return;
    }
    if (searchTimer_.isActive())
        rebuild();
    else
        updateRows();
    if (model_->shown.isEmpty())
        return;
    clock_.start();
    timer_.start();
    syncState();
}

/**
 * pauseReplay() - 在切换暂停状态时保存已经过的媒体时间
 */
void StructuredTools::pauseReplay()
{
    if (paused_) {
        paused_ = false;
        clock_.start();
        timer_.start();
    } else if (timer_.isActive()) {
        elapsed_ += clock_.elapsed() * .001 * speedFactor_;
        timer_.stop();
        paused_ = true;
    }
    syncState();
}

/**
 * tick() - 按单调时钟顺序发布到期样本，单次最多 256 条
 */
void StructuredTools::tick()
{
    const auto &shown = model_->shown;
    const auto tags = QJsonDocument::fromJson(settings_.value("device_plot_tags").toByteArray()).array();
    const auto elapsed = elapsed_ + clock_.elapsed() * .001 * speedFactor_;
    int last = -1;
    for (int n = 0; n < 256 && cursor_ < shown.size(); ++n) {
        const auto row = shown.at(cursor_);
        if (row.timestamp - shown.first().timestamp > elapsed)
            break;
        last = cursor_++;
        emit message(row.tag + " = " + row.value.toString() + " " + row.unit);
        if (!timer_.isActive())
            return;
        if (row.value.isValid() && row.value.typeId() != QMetaType::QString) {
            emit replayRow(currentId_, {{"tag", row.tag}, {"value", row.value},
                                        {"unit", row.unit}, {"level", row.level}});
            if (tags.isEmpty() || tags.contains(row.tag))
                emit replayed(currentId_, {{row.tag, row.value.toDouble()}},
                              row.timestamp > 0 && row.timestamp < 9e15 ? qRound64(row.timestamp * 1000.) : -1);
        }
        if (!timer_.isActive())
            return;
    }
    if (last >= 0) {
        table_->selectRow(last);
        table_->scrollTo(model_->index(last, 0));
    }
    if (cursor_ >= shown.size()) {
        stopReplay();
        updateRows();
    }
}

/**
 * openCsv() - 在工作线程解析，成功后再原子替换记录并停止采样
 */
void StructuredTools::openCsv()
{
    const auto path = QFileDialog::getOpenFileName(this, trKey("structured_open"), {}, "CSV (*.csv)");
    if (path.isEmpty())
        return;
    open_->setEnabled(false);
    auto *watcher = new QFutureWatcher<ImportResult>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, token = ++pending_] {
        watcher->deleteLater();
        if (token != pending_)
            return;
        open_->setEnabled(true);
        auto result = watcher->result();
        if (!result.error.isEmpty()) {
            status_->setText(result.error);
            emit message(result.error, true);
            return;
        }
        setRecording(false);
        rows_.swap(result.rows);
        truncated_ = result.truncated;
        rebuild();
    });
    watcher->setFuture(QtConcurrent::run([path] {
        ImportResult result;
        result.error = Structured::load(path, result.rows, result.truncated);
        return result;
    }));
}

/**
 * exportRows() - 将完整筛选集的副本交给工作线程写入 CSV 或 Excel
 */
void StructuredTools::exportRows()
{
    QString filter;
    auto path = QFileDialog::getSaveFileName(this, trKey("structured_save"), "structured",
                                              "CSV (*.csv);;Excel (*.xlsx)", &filter);
    const auto selectedPath = path;
    if (path.isEmpty())
        return;
    const bool excel = path.endsWith(".xlsx", Qt::CaseInsensitive) || filter.contains("xlsx");
    const QString suffix = excel ? ".xlsx" : ".csv";
    if (!path.endsWith(suffix, Qt::CaseInsensitive))
        path += suffix;
    if (!confirmExportTarget(this, selectedPath, path))
        return;
    if (searchTimer_.isActive())
        rebuild();
    else
        updateRows();
    save_->setEnabled(false);
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, count = filtered_.size()] {
        watcher->deleteLater();
        save_->setEnabled(true);
        const auto error = watcher->result();
        const auto notice = error.isEmpty() ? trKey("structured_saved").replace("{count}", QString::number(count))
                                            : error;
        status_->setText(notice);
        emit message(notice, !error.isEmpty());
    });
    watcher->setFuture(QtConcurrent::run([path, rows = rows_, indexes = filtered_] {
        return Structured::save(path, rows, indexes);
    }));
}

/**
 * hideEvent() - 关闭窗口时终止回放并保留记录开关
 * @event: Qt 借用的隐藏事件
 */
void StructuredTools::hideEvent(QHideEvent *event)
{
    stopReplay();
    flush_.stop();
    searchTimer_.stop();
    QDialog::hideEvent(event);
}
