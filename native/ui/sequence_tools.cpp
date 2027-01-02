/*
 * sequence_tools.cpp - 非模态序列卡片、跨会话状态与报告文件适配。
 */
#include "ui/export_target.h"
#include "ui/sequence_tools.h"
#include "automation/sequence_engine.h"
#include "session/session_store.h"
#include "ui/appearance.h"
#include "ui/controls.h"
#include <QCheckBox>
#include <QCloseEvent>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QIntValidator>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSplitter>
#include <QTemporaryDir>
#include <QToolTip>
#include <memory>

namespace {
const QStringList modes{"seq_mode_contains", "seq_mode_equals", "seq_mode_prefix"};
const QStringList actions{"seq_onfail_stop", "seq_onfail_continue"};
const QStringList columns{"seq_col_name", "seq_col_send", "seq_col_extract", "HEX", "seq_col_cs",
                          "seq_col_expect", "HEX", "seq_col_mode", "seq_col_timeout", "seq_col_onfail",
                          "seq_col_delay", "seq_col_retry"};

/**
 * choices() - 根据稳定字段名选择下拉项对应的文案键
 * @field: cs、mode 或 on_timeout
 *
 * Return: 按原版索引排列的键列表。
 */
QStringList choices(const QString &field)
{
    if (field == "cs")
        return catalog()["checksums"].toVariant().toStringList();
    return field == "mode" ? modes : actions;
}

/**
 * comboWidth() - 用原版字体计算最宽选项及箭头空间
 * @field: 下拉字段名
 *
 * Return: 逻辑像素。
 */
int comboWidth(const QString &field)
{
    auto font = uiFont(10);
    font.setPixelSize(11);
    QFontMetrics metrics(font);
    int width = field == "cs" ? 60 : 56;
    for (const auto &key : choices(field))
        width = qMax(width, metrics.horizontalAdvance(trKey(key)) + 32);
    return width;
}

/**
 * verdict() - 从运行快照生成单轮或多轮汇总
 * @summary: 已完成的运行快照
 *
 * Return: 当前语言的汇总，未运行时为空。
 */
QString verdict(const QJsonObject &summary)
{
    if (summary.isEmpty())
        return {};
    const int loops = summary["loops"].toInt();
    const int rounds = summary["rounds"].toInt();
    auto fraction = trKey(rounds < loops ? "seq_rounds_partial" : "seq_rounds_frac")
        .replace("{rp}", QString::number(summary["rounds_pass"].toInt()))
        .replace("{rt}", QString::number(rounds)).replace("{loops}", QString::number(loops));
    return trKey(loops > 1 ? "seq_summary_loops" : "seq_summary").replace("{rounds}", fraction)
        .replace("{ok}", QString::number(summary["ok"].toInt()))
        .replace("{total}", QString::number(summary["total"].toInt()))
        .replace("{ms}", QString::number(summary["ms"].toInteger()))
        .replace("{verdict}", trKey(summary["pass"].toBool() ? "seq_pass" : "seq_fail"));
}

/**
 * writeFile() - 使用同目录临时文件防止写入失败破坏已有用例
 * @path: 已确认的目标
 * @bytes: 文件内容
 *
 * Return: 成功为空，失败为系统错误。
 */
QString writeFile(const QString &path, const QByteArray &bytes)
{
    QSaveFile file(path);
    if (!file.open(QFile::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return file.errorString();
    return {};
}
}

SequenceTools::SequenceTools(QWidget *parent, QSettings &settings, SessionStore &sessions)
    : QDialog(parent, Qt::Window | Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint
                      | Qt::WindowCloseButtonHint | Qt::WindowSystemMenuHint | Qt::WindowTitleHint),
      settings_(settings), sessions_(sessions)
{
    setObjectName("SequenceDialog");
    setMinimumSize(880, 320);
    resize(1140, 460);
    saveTimer_.setSingleShot(true);
    connect(&saveTimer_, &QTimer::timeout, this, &SequenceTools::save);
    paintTimer_.setSingleShot(true);
    connect(&paintTimer_, &QTimer::timeout, this, &SequenceTools::updateResults);
    connect(&sessions_, &SessionStore::changed, this, [this] {
        QSet<QString> alive;
        for (int i = 0; i < sessions_.count(); ++i)
            alive.insert(sessions_.at(i).id);
        for (const auto &id : runs_.keys())
            if (!alive.contains(id))
                forget(id);
        if (!pendingId_.isEmpty() && sessions_.current().id != pendingId_) {
            ++request_;
            pendingId_.clear();
            loading_ = false;
        }
        updateResults();
    });
}

void SequenceTools::showDialog()
{
    if (!rows_) {
        build();
        reloadConfig();
    }
    refresh();
    show();
    raise();
    activateWindow();
}

/**
 * build() - 按旧版尺寸生成顶栏、表头及可滚动步骤区
 */
void SequenceTools::build()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(6);
    auto *top = new QHBoxLayout;
    top->setSpacing(8);
    root->addLayout(top);
    auto button = [top](const QString &key) {
        auto *b = command(key, "PlotGhostBtn");
        b->setAutoDefault(false);
        top->addWidget(b);
        return b;
    };
    run_ = button("seq_run");
    run_->setMinimumHeight(30);
    stop_ = button("seq_stop");
    add_ = button("seq_add");
    steps_ = button("seq_steps_menu");
    loopLabel_ = textLabel("seq_loops", "");
    top->addWidget(loopLabel_);
    loops_ = new QLineEdit;
    loops_->setObjectName("sequence_loops");
    loops_->setFixedWidth(46);
    loops_->setValidator(new QIntValidator(1, 100000, loops_));
    top->addWidget(loops_);
    stopFail_ = new QCheckBox;
    top->addWidget(stopFail_);
    csv_ = button("seq_csv_btn");
    clear_ = button("seq_csv_clear");
    datasetLabel_ = new QLabel;
    datasetLabel_->setObjectName("MsHint");
    datasetLabel_->setMaximumWidth(260);
    top->addWidget(datasetLabel_);
    top->addStretch();
    summary_ = new QLabel;
    summary_->setObjectName("SeqSummary");
    summary_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    top->addWidget(summary_);
    export_ = button("seq_export");
    help_ = button("?");
    help_->setObjectName("ArHelpBtn");
    help_->setFixedSize(26, 26);
    hint_ = textLabel("seq_hint", "ArDesc");
    hint_->setWordWrap(true);
    root->addWidget(hint_);
    auto *hdr = new QWidget;
    auto *layout = new QHBoxLayout(hdr);
    layout->setContentsMargins(10, 1, 10, 2);
    layout->setSpacing(6);
    auto *lead = new QLabel;
    lead->setFixedWidth(22);
    layout->addWidget(lead);
    const auto values = settings_.value("sequence_split").toString().split(',');
    sizes_ = values.size() == 2 && values.at(0).toInt() > 0 && values.at(1).toInt() > 0
        ? QList<int>{values.at(0).toInt(), values.at(1).toInt()} : QList<int>{300, 440};
    QList<QWidget *> headings;
    for (const auto &key : columns)
        headings << textLabel(key, "SeqHdr");
    header_ = split(layout, headings);
    auto *res = textLabel("seq_col_result", "SeqHdr");
    res->setFixedWidth(170);
    res->setAlignment(Qt::AlignCenter);
    layout->addWidget(res);
    auto *spacer = new QWidget;
    spacer->setFixedWidth(24);
    layout->addWidget(spacer);
    root->addWidget(hdr);

    auto *host = new QWidget;
    host->setObjectName("MsListHost");
    rows_ = new QVBoxLayout(host);
    rows_->setContentsMargins(0, 0, 0, 0);
    rows_->setSpacing(5);
    rows_->addStretch();
    auto *scroll = new QScrollArea;
    scroll->setObjectName("MsScroll");
    scroll->setWidget(host);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *bar = scroll->verticalScrollBar();
    connect(bar, &QScrollBar::rangeChanged, this, [layout, bar](int low, int high) {
        layout->setContentsMargins(10, 1, 10 + (high > low ? bar->sizeHint().width() : 0), 2);
    });
    root->addWidget(scroll, 1);
    connect(run_, &QPushButton::clicked, this, &SequenceTools::run);
    connect(stop_, &QPushButton::clicked, this, &SequenceTools::stopCurrent);
    connect(add_, &QPushButton::clicked, this, [this] {
        appendRow({});
        edit();
        updateResults();
    });
    connect(steps_, &QPushButton::clicked, this, &SequenceTools::stepsMenu);
    connect(help_, &QPushButton::clicked, this, &SequenceTools::showHelp);
    connect(loops_, &QLineEdit::editingFinished, this, &SequenceTools::saveLoops);
    connect(stopFail_, &QCheckBox::toggled, this, &SequenceTools::saveLoops);
    connect(csv_, &QPushButton::clicked, this, [this] {
        auto path = QFileDialog::getOpenFileName(this, trKey("seq_csv_pick_title"), path_, "CSV (*.csv);;All (*.*)");
        if (!path.isEmpty())
            loadCsv(path);
    });
    connect(clear_, &QPushButton::clicked, this, [this] {
        ++request_;
        loading_ = false;
        path_.clear();
        dataset_ = {};
        settings_.setValue("sequence_csv_path", path_);
        updateDataset();
        notice(trKey("seq_csv_cleared"));
    });
    connect(export_, &QPushButton::clicked, this, [this] {
        auto *task = runs_.value(sessions_.current().id);
        if (!task)
            return;
        QString filter;
        auto stamp = task->summary().value("started_at").toString().remove('-').remove(' ').remove(':');
        auto path = QFileDialog::getSaveFileName(this, trKey("seq_export"), "CommTool_seq_report_" + stamp,
            "HTML (*.html);;CSV (*.csv);;Excel (*.xlsx);;JUnit XML (*.xml)", &filter);
        const auto selectedPath = path;
        if (path.isEmpty())
            return;
        if (!QStringList{"xlsx", "xml", "csv", "htm", "html"}.contains(QFileInfo(path).suffix().toLower()))
            path += filter.section('*', 1).section(')', 0, 0);
        if (!confirmExportTarget(this, selectedPath, path))
            return;
        exportReport(path);
    });
    connect(this, &SequenceTools::reportReady, this, [this](const QString &path, const QString &error) {
        notice(error.isEmpty() ? trKey("seq_export_ok").replace("{path}", path)
                               : trKey("seq_export_fail").replace("{e}", error));
    });
}

/**
 * split() - 为表头或卡片创建统一列宽的左右两组
 * @box: 含前置启用列的行布局
 * @fields: 左五列和右七列的控件
 *
 * Return: 已接入同步调整的分隔器，由布局所属控件持有。
 */
QSplitter *SequenceTools::split(QHBoxLayout *box, QList<QWidget *> fields)
{
    const QList<int> widths{90, 0, 0, 34, comboWidth("cs"), 0, 34, comboWidth("mode"),
                            58, comboWidth("on_timeout"), 54, 46};
    auto *splitter = new QSplitter(Qt::Horizontal);
    splitter->setObjectName("MsColSplit");
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(8);
    QHBoxLayout *group = nullptr;
    for (int i = 0; i < fields.size(); ++i) {
        if (i == 0 || i == 5) {
            auto *host = new QWidget;
            group = new QHBoxLayout(host);
            group->setContentsMargins(0, 0, 0, 0);
            group->setSpacing(6);
            splitter->addWidget(host);
        }
        if (widths.at(i))
            fields.at(i)->setFixedWidth(widths.at(i));
        else
            fields.at(i)->setMinimumWidth(60);
        group->addWidget(fields.at(i), int(widths.at(i) == 0));
    }
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(sizes_);
    connect(splitter, &QSplitter::splitterMoved, this, [this, splitter] {
        sizes_ = splitter->sizes();
        for (auto *other : findChildren<QSplitter *>("MsColSplit"))
            if (other != splitter)
                other->setSizes(sizes_);
        settings_.setValue("sequence_split", QString("%1,%2").arg(sizes_.first()).arg(sizes_.last()));
    });
    box->addWidget(splitter, 1);
    return splitter;
}

/**
 * appendRow() - 新建一张可编辑卡片
 * @step: 已校验的旧格式步骤，空对象表示默认空行
 */
void SequenceTools::appendRow(const QJsonObject &step)
{
    auto *frame = new QFrame;
    frame->setObjectName("MsRow");
    auto *row = new QHBoxLayout(frame);
    row->setContentsMargins(10, 5, 10, 5);
    row->setSpacing(6);
    auto check = [this, &step](const QString &key) {
        auto *w = new QCheckBox;
        w->setObjectName(key);
        w->setChecked(step[key].toBool(key == "on"));
        connect(w, &QCheckBox::toggled, this, &SequenceTools::edit);
        return w;
    };
    auto line = [this, &step](const QString &key) {
        QString text = step[key].toVariant().toString();
        if (key == "extract_dsl" && text.isEmpty())
            text = Sequence::describe(step["extract"].toArray());
        if (key == "extract_dsl" && text.isEmpty())
            text = step["vars"].toString();
        auto *w = new QLineEdit(text);
        w->setObjectName(key);
        if (key == "timeout" || key == "delay" || key == "retry") {
            w->setValidator(new QIntValidator(0, key == "retry" ? 999 : INT_MAX, w));
            w->setText(QString::number(step[key].toInt(key == "timeout" ? 1000 : 0)));
        }
        if (key == "extract_dsl" || key == "send" || key == "expect")
            w->setPlaceholderText(trKey("seq_" + key.section('_', 0, 0) + "_ph"));
        if (key == "extract_dsl" || key == "retry")
            w->setToolTip(tipHtml(trKey("seq_" + key.section('_', 0, 0) + "_tip")));
        connect(w, &QLineEdit::textChanged, this, &SequenceTools::edit);
        return w;
    };
    auto combo = [this, &step](const QString &key) {
        auto *w = new QComboBox;
        w->setObjectName(key);
        for (const auto &keyName : choices(key))
            w->addItem(trKey(keyName), keyName);
        int idx = key == "on_timeout" ? int(step[key] == "continue") : step[key].toInt();
        w->setCurrentIndex(idx >= 0 && idx < w->count() ? idx : 0);
        connect(w, &QComboBox::currentIndexChanged, this, &SequenceTools::edit);
        return w;
    };
    auto *on = check("on");
    on->setFixedWidth(22);
    row->addWidget(on);
    split(row, {line("name"), line("send"), line("extract_dsl"), check("send_hex"), combo("cs"),
                line("expect"), check("expect_hex"), combo("mode"), line("timeout"),
                combo("on_timeout"), line("delay"), line("retry")});
    auto *result = new QLabel;
    result->setObjectName("seq_result");
    result->setFixedWidth(170);
    result->setAlignment(Qt::AlignCenter);
    row->addWidget(result);
    auto *remove = command("✕", "MsDelBtn");
    remove->setAutoDefault(false);
    remove->setFixedWidth(24);
    row->addWidget(remove);
    connect(remove, &QPushButton::clicked, this, [this, frame] {
        rows_->removeWidget(frame);
        frame->hide();
        frame->deleteLater();
        edit();
        updateResults();
    });
    rows_->insertWidget(rows_->count() - 1, frame);
    appearance().styleCombos(frame);
}

/**
 * populate() - 重建列表并保留导入步骤的原始顺序
 * @steps: 已验证的步骤，空数组显示一张空白模板
 */
void SequenceTools::populate(const QJsonArray &steps)
{
    while (rows_->count() > 1)
        delete rows_->itemAt(0)->widget();
    for (const auto &value : steps)
        if (value.isObject())
            appendRow(value.toObject());
    if (rows_->count() == 1)
        appendRow({});
    updateResults();
}

/**
 * collect() - 同时保存提取 DSL 和原版使用的结构化规则
 *
 * Return: 按界面顺序排列的步骤快照。
 */
QJsonArray SequenceTools::collect() const
{
    QJsonArray steps;
    for (int i = 0; i < rows_->count() - 1; ++i) {
        auto *frame = rows_->itemAt(i)->widget();
        QJsonObject step;
        for (auto *w : frame->findChildren<QCheckBox *>())
            step[w->objectName()] = w->isChecked();
        for (auto *w : frame->findChildren<QComboBox *>())
            step[w->objectName()] = w->currentIndex();
        step["on_timeout"] = step.value("on_timeout").toInt() ? "continue" : "stop";
        for (auto *w : frame->findChildren<QLineEdit *>()) {
            const auto name = w->objectName();
            if (w->validator()) {
                bool ok;
                const int value = w->text().toInt(&ok);
                step[name] = ok ? qBound(0, value, name == "retry" ? 999 : INT_MAX)
                                : name == "timeout" ? 1000 : 0;
            } else {
                step[name] = w->text();
            }
        }
        const auto dsl = step.value("extract_dsl").toString();
        step["extract_dsl"] = dsl;
        step["extract"] = Sequence::parseExtractors(dsl);
        steps.append(step);
    }
    return steps;
}

/**
 * edit() - 编辑后延迟四百毫秒写盘，丢弃当前会话上次完成的结果
 */
void SequenceTools::edit()
{
    if (!running()) {
        forget(sessions_.current().id);
        updateResults();
    }
    dirty_ = true;
    saveTimer_.start(400);
}

void SequenceTools::save()
{
    if (!rows_ || !dirty_)
        return;
    saveTimer_.stop();
    dirty_ = false;
    settings_.setValue("sequence_rules", QString::fromUtf8(QJsonDocument(collect()).toJson(QJsonDocument::Compact)));
    settings_.sync();
}

/**
 * saveLoops() - 绑定 CSV 时不覆盖原有手动循环次数
 */
void SequenceTools::saveLoops()
{
    settings_.setValue("sequence_stop_on_fail", stopFail_->isChecked());
    if (!dataset_.isEmpty())
        return;
    if (loops_->text().toInt() < 1)
        notice(trKey("seq_loops_invalid"));
    manualLoops_ = qBound(1, loops_->text().toInt(), 100000);
    loops_->setText(QString::number(manualLoops_));
    settings_.setValue("sequence_loops", manualLoops_);
}

void SequenceTools::reloadConfig()
{
    dirty_ = false;
    saveTimer_.stop();
    stopAll();
    for (const auto &id : runs_.keys())
        forget(id);
    if (!rows_)
        return;
    manualLoops_ = qBound(1, settings_.value("sequence_loops", 1).toInt(), 100000);
    const QSignalBlocker block(stopFail_);
    stopFail_->setChecked(settings_.value("sequence_stop_on_fail", false).toBool());
    path_ = settings_.value("sequence_csv_path").toString().trimmed();
    dataset_ = {};
    auto rules = QJsonDocument::fromJson(settings_.value("sequence_rules").toString().toUtf8()).array();
    populate(rules.size() <= 500 ? rules : QJsonArray{});
    updateDataset();
    if (!path_.isEmpty())
        loadCsv(path_);
}

/**
 * updateDataset() - 显示 CSV 的列名和行数，缺失文件保留解绑入口
 */
void SequenceTools::updateDataset()
{
    const int rows = dataset_.value("rows").toArray().size();
    loops_->setText(QString::number(rows ? rows : manualLoops_));
    datasetLabel_->setText(rows ? dataset_.value("status").toString() :
                           path_.isEmpty() ? QString() : trKey("seq_csv_stale"));
    datasetLabel_->setToolTip(tipHtml(path_));
    updateResults();
}

/**
 * invoke() - 独立进程调用受信资源中的 CSV 和报告模块
 * @request: 不含代码的 UTF-8 JSON 参数
 * @done: GUI 线程接收结果和错误，窗口销毁时取消
 */
void SequenceTools::invoke(QJsonObject request, std::function<void(QByteArray, QString)> done)
{
    auto dir = std::make_shared<QTemporaryDir>();
    if (!dir->isValid() || !QDir(dir->path()).mkdir("automation")) {
        done({}, dir->errorString().isEmpty() ? trKey("seq_export_none") : dir->errorString());
        return;
    }
    for (const QString &name : {"sequence_files.py", "seq_context.py", "sequence_dataset.py",
                                "seq_report.py", "junit_report.py"}) {
        QFile src(":/sequence/" + name);
        auto path = dir->filePath(name == "sequence_files.py" ? name : "automation/" + name);
        if (!src.copy(path)) {
            done({}, src.errorString());
            return;
        }
    }
    if (request.value("format") == "xlsx") {
        QFile helper(":/structured_excel.py");
        if (!helper.copy(dir->filePath("automation/structured_excel.py"))) {
            done({}, helper.errorString());
            return;
        }
    }
    if (auto error = writeFile(dir->filePath("automation/__init__.py"), {}); !error.isEmpty()) {
        done({}, error);
        return;
    }
    QJsonObject strings;
    const auto language = catalog()["tr"][uiLanguage()].toObject();
    for (auto i = language.constBegin(); i != language.constEnd(); ++i)
        if (i.key().startsWith("seq_"))
            strings[i.key()] = i.value();
    request["strings"] = strings;
    auto *process = new QProcess(this);
    connect(process, &QProcess::errorOccurred, this, [process, done](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) {
            process->deleteLater();
            done({}, process->errorString());
        }
    });
    connect(process, &QProcess::finished, this, [process, dir, done](int code, QProcess::ExitStatus status) {
        auto error = QString::fromUtf8(process->readAllStandardError()).trimmed();
        if (status == QProcess::NormalExit && !code)
            done(process->readAllStandardOutput(), {});
        else
            done({}, error.isEmpty() ? process->errorString() : error);
        process->deleteLater();
    });
    QTimer::singleShot(60000, process, &QProcess::kill);
#ifdef Q_OS_WIN
    const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python");
#else
    const auto python = qEnvironmentVariable("COMMTOOL_PYTHON", "python3");
#endif
    process->start(python, {"-I", "-B", "-X", "utf8", dir->filePath("sequence_files.py")});
    process->write(QJsonDocument(request).toJson(QJsonDocument::Compact));
    process->closeWriteChannel();
}

/**
 * loadCsv() - 每次运行重新读取 CSV，忽略过期加载结果
 * @path: 数据集路径
 * @start: 读取成功后是否继续本次运行
 */
void SequenceTools::loadCsv(const QString &path, bool start)
{
    if (start) {
        pendingId_ = sessions_.current().id;
        pendingGeneration_ = sessions_.current().generation;
        emit stateChanged();
    }
    loading_ = true;
    updateResults();
    invoke({{"dataset", path}}, [this, path, start, token = ++request_](QByteArray bytes, QString error) {
        if (token != request_)
            return;
        loading_ = false;
        const auto data = QJsonDocument::fromJson(bytes).object();
        const bool ok = start && pendingId_ == sessions_.current().id &&
            pendingGeneration_ == sessions_.current().generation;
        pendingId_.clear();
        if (data.value("rows").toArray().isEmpty()) {
            if (path == path_)
                dataset_ = {};
            notice(data.value("error").toString(trKey("seq_csv_load_failed").replace("{e}", error)));
        } else {
            dataset_ = data;
            path_ = data.value("path").toString();
            settings_.setValue("sequence_csv_path", path_);
            if (ok) {
                this->start();
            } else {
                auto text = trKey("seq_csv_loaded").replace("{n}", QString::number(data["rows"].toArray().size()));
                if (data["truncated"].toBool())
                    text += " " + trKey("seq_csv_truncated").replace("{n}", "10000");
                notice(text);
            }
        }
        updateDataset();
        emit stateChanged();
    });
}

void SequenceTools::exportReport(const QString &path)
{
    auto *task = runs_.value(sessions_.current().id);
    if (!task || task->running() || task->results().isEmpty()) {
        emit reportReady(path, trKey("seq_export_none"));
        return;
    }
    QJsonObject req{{"format", QFileInfo(path).suffix().toLower()}, {"summary", task->summary()},
                    {"line", verdict(task->summary())}};
    for (const QString &key : {"cs", "mode"}) {
        QJsonArray items;
        for (const auto &item : choices(key))
            items.append(trKey(item));
        req[key == "cs" ? "checksums" : "modes"] = items;
    }
    invoke(req, [this, path](QByteArray bytes, QString error) {
        if (error.isEmpty())
            error = bytes.isEmpty() ? trKey("seq_export_none") : writeFile(path, bytes);
        emit reportReady(path, error);
    });
}

/**
 * run() - 提交编辑并在绑定 CSV 时先重新加载文件
 */
void SequenceTools::run()
{
    if (running() || loading_)
        return;
    saveLoops();
    dirty_ = true;
    save();
    if (path_.isEmpty())
        start();
    else
        loadCsv(path_, true);
}

/**
 * start() - 锁定当前会话和步骤快照，失败时保留上次结果
 */
void SequenceTools::start()
{
    const auto id = sessions_.current().id;
    auto *task = new Sequence::Run(sessions_, this);
    const auto error = task->start(collect(), manualLoops_, stopFail_->isChecked(), dataset_);
    if (!error.isEmpty()) {
        task->deleteLater();
        notice(error);
        return;
    }
    forget(id);
    runs_[id] = task;
    connect(task, &Sequence::Run::warning, this, [this, id](const QString &message) {
        if (sessions_.current().id == id)
            notice(message);
    });
    connect(task, &Sequence::Run::updated, this, [this, task] {
        if (task->running()) {
            if (!paintTimer_.isActive())
                paintTimer_.start(16);
        } else {
            updateResults();
            emit stateChanged();
        }
    });
    updateResults();
    emit stateChanged();
}

bool SequenceTools::running() const
{
    auto id = sessions_.current().id;
    auto *task = runs_.value(id);
    return (!pendingId_.isEmpty() && pendingId_ == id) || (task && task->running());
}

/**
 * forget() - 删除已关闭会话或被新执行覆盖的运行副本
 * @id: 稳定会话标识
 */
void SequenceTools::forget(const QString &id)
{
    if (auto *task = runs_.take(id)) {
        task->stop();
        task->deleteLater();
    }
}

/**
 * stopCurrent() - 只撤销当前标签的运行和异步启动
 */
void SequenceTools::stopCurrent()
{
    if (!pendingId_.isEmpty()) {
        ++request_;
        pendingId_.clear();
        loading_ = false;
        emit stateChanged();
    }
    if (auto *task = runs_.value(sessions_.current().id))
        task->stop();
    updateResults();
}

void SequenceTools::stopAll()
{
    ++request_;
    pendingId_.clear();
    loading_ = false;
    for (auto *task : runs_.values())
        task->stop();
    save();
}

/**
 * updateResults() - 按当前标签显示逐步结果，并在汇总区提示其他运行中的标签
 */
void SequenceTools::updateResults()
{
    if (!rows_)
        return;
    const bool active = running();
    auto *run = runs_.value(sessions_.current().id);
    const auto results = run ? run->results() : QJsonArray{};
    const auto summary = run ? run->summary() : QJsonObject{};
    const auto accent = uiColor("accent"), danger = uiColor("danger"), normal = uiColor("text_sec");
    for (int i = 0; i < rows_->count() - 1; ++i) {
        auto *frame = rows_->itemAt(i)->widget();
        auto *label = frame->findChild<QLabel *>("seq_result");
        const auto rec = results.at(i).toObject();
        const auto status = rec.value("status").toString("pending");
        const int attempt = rec.value("attempt").toInt(1);
        auto text = trKey("seq_st_" + status).replace("{n}", QString::number(attempt));
        if (status == "pass")
            text = "✓ " + QString::number(rec.value("ms").toInteger()) + "ms";
        if (status == "fail")
            text = "✗ " + trKey(rec.value("detail_key").toString("seq_st_fail"));
        if (attempt > 1 && (status == "pass" || status == "sent" || status == "fail"))
            text += " " + trKey("seq_attempt").replace("{n}", QString::number(attempt));
        const auto color = status == "pass" || status == "sent" ? accent : status == "fail" ? danger : normal;
        label->setText(text);
        label->setToolTip(tipHtml(text));
        const auto style = "color:" + color + ";background:transparent;";
        if (label->styleSheet() != style)
            label->setStyleSheet(style);
        frame->findChild<QPushButton *>("MsDelBtn")->setEnabled(!active);
    }
    QStringList progress;
    if (run && run->running())
        progress << run->progress();
    for (int i = 0; i < sessions_.count(); ++i) {
        if (i == sessions_.currentIndex())
            continue;
        const auto &s = sessions_.at(i);
        auto *other = runs_.value(s.id);
        if (other && other->running()) {
            auto title = s.customTitle.isEmpty() ? trKey("session_default") : s.customTitle;
            if (s.customTitle.isEmpty() && s.titleIndex > 1)
                title += "-" + QString::number(s.titleIndex);
            progress << other->progress(title);
        }
    }
    summary_->setText(progress.isEmpty() ? verdict(summary) : progress.join(trKey("seq_running_others_sep")));
    const auto color = !progress.isEmpty() || summary.value("pass").toBool() ? accent : danger;
    summary_->setStyleSheet(summary_->text().isEmpty() ? QString() : "color:" + color + ";font-weight:600;");
    run_->setEnabled(!active && !loading_);
    stop_->setEnabled(active);
    add_->setEnabled(!active && rows_->count() <= 500);
    steps_->setEnabled(!active);
    stopFail_->setEnabled(!active);
    csv_->setEnabled(!active && !loading_);
    clear_->setEnabled(!active && !path_.isEmpty());
    loops_->setEnabled(!active && dataset_.isEmpty());
    loopLabel_->setEnabled(loops_->isEnabled());
    export_->setEnabled(!active && !results.isEmpty() && !summary.isEmpty());
    const QString style = active ? toolStyle("QPushButton,QPushButton:disabled{background:" + accent +
        ";color:#fff;border:0;border-radius:8px;font-family:'Segoe UI';font-size:12px;"
        "font-weight:600;padding:5px 14px;}") : QString();
    if (run_->styleSheet() != style)
        run_->setStyleSheet(style);
}

void SequenceTools::refresh()
{
    if (!rows_)
        return;
    auto style = uiColor("dialog_style") + toolStyle(QStringLiteral(R"(
        QLabel#ArDesc {color:%1;font-size:11px;}
        QLabel#SeqHdr {color:%1;font-size:11px;font-weight:bold;margin-top:-1px;margin-bottom:-1px;}
        QLabel#SeqSummary {font-size:12px;}
        QPushButton#PlotGhostBtn {background-color:%2;color:%3;border:0px;border-radius:8px;
            font-family:'Segoe UI';font-size:12px;padding:5px 14px;}
        QPushButton#PlotGhostBtn:hover {background-color:%4;}
        QPushButton#PlotGhostBtn:disabled {color:%1;}
        QPushButton#ArHelpBtn {background-color:%2;color:%1;border:0px;border-radius:13px;
            font-family:'Segoe UI';font-size:14px;font-weight:600;}
        QPushButton#ArHelpBtn:hover {background-color:%4;color:%3;}
        QSplitter#MsColSplit {background:transparent;}
        QSplitter#MsColSplit::handle {background:%5;margin:5px 3px;border-radius:1px;}
        QSplitter#MsColSplit::handle:hover {background:%6;margin:3px 3px;}
    )")).arg(uiColor("text_sec"), uiColor("ghost_bg"), uiColor("text"), uiColor("ghost_hover"),
            uiColor("separator"), uiColor("accent"));
#ifdef Q_OS_WIN
    style += "QPushButton#PlotGhostBtn{padding:4px 14px 5px 14px;}"
             "QLabel#ArDesc{margin-top:-1px;}";
#endif
    if (style != style_) {
        style_ = style;
        setStyleSheet(style);
        appearance().styleCombos(this);
    }
    if (language_ != uiLanguage()) {
        language_ = uiLanguage();
        setWindowTitle(trKey("seq_title"));
        for (auto *w : findChildren<QPushButton *>())
            if (w->property("ui_key").isValid())
                w->setText(trKey(w->property("ui_key").toString()));
        for (auto *w : findChildren<QLabel *>())
            if (w->property("ui_key").isValid())
                w->setText(trKey(w->property("ui_key").toString()));
        for (auto *w : findChildren<QComboBox *>())
            for (int i = 0; i < w->count(); ++i)
                w->setItemText(i, trKey(w->itemData(i).toString()));
        for (auto *w : findChildren<QLineEdit *>()) {
            const auto key = w->objectName().section('_', 0, 0);
            if (key == "send" || key == "extract" || key == "expect")
                w->setPlaceholderText(trKey("seq_" + key + "_ph"));
            if (key == "extract" || key == "retry")
                w->setToolTip(tipHtml(trKey("seq_" + key + "_tip")));
        }
        stopFail_->setText(trKey("seq_stop_on_fail"));
        loops_->setToolTip(tipHtml(trKey("seq_loops_tip")));
        csv_->setToolTip(tipHtml(trKey("seq_csv_tip")));
        clear_->setToolTip(tipHtml(trKey("seq_csv_clear_tip")));
        help_->setToolTip(tipHtml(trKey("seq_help_btn")));
        updateDataset();
    }
    updateResults();
}

/**
 * stepsMenu() - 按旧版格式导出或校验、确认后整体替换步骤
 */
void SequenceTools::stepsMenu()
{
    QMenu menu(this);
    auto *write = menu.addAction(trKey("seq_steps_export"));
    auto *read = menu.addAction(trKey("seq_steps_import"));
    auto *choice = menu.exec(steps_->mapToGlobal(QPoint(0, steps_->height())));
    if (choice == write) {
        auto path = QFileDialog::getSaveFileName(this, write->text(), "CommTool_sequence.json", "JSON (*.json)");
        const auto selectedPath = path;
        if (path.isEmpty())
            return;
        if (!path.endsWith(".json", Qt::CaseInsensitive))
            path += ".json";
        if (!confirmExportTarget(this, selectedPath, path))
            return;
        const auto error = writeFile(path, QJsonDocument(collect()).toJson());
        notice(error.isEmpty() ? trKey("seq_steps_export_ok").replace("{path}", path)
                               : trKey("seq_steps_export_fail").replace("{e}", error));
    } else if (choice == read) {
        const auto path = QFileDialog::getOpenFileName(this, read->text(), {}, "JSON (*.json)");
        if (path.isEmpty() || running())
            return;
        QJsonArray data;
        const auto error = Sequence::readSteps(path, data);
        if (!error.isEmpty()) {
            notice(error);
            return;
        }
        const auto n = QString::number(data.size());
        if (QMessageBox::question(this, read->text(), trKey("seq_steps_import_confirm").replace("{n}", n),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        forget(sessions_.current().id);
        populate(data);
        dirty_ = true;
        save();
        notice(trKey("seq_steps_imported").replace("{n}", n));
    }
}

/**
 * showHelp() - 以可选中和滚动的富文本展示原版示例
 */
void SequenceTools::showHelp()
{
    QDialog dlg(this, windowFlags());
    dlg.resize(780, 560);
    dlg.setWindowTitle(trKey("seq_help_title"));
    auto *v = new QVBoxLayout(&dlg);
    v->setContentsMargins(14, 14, 14, 14);
    v->setSpacing(8);
    auto *text = new QLabel(trKey("seq_help"));
    text->setTextFormat(Qt::RichText);
    text->setWordWrap(true);
    text->setAlignment(Qt::AlignTop);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *scroll = new QScrollArea;
    scroll->setWidget(text);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    v->addWidget(scroll, 1);
    auto *close = command(uiLanguage() == "en" ? "Close" : uiLanguage() == "zh" ? "关闭" : "關閉", "PlotGhostBtn");
    v->addWidget(close, 0, Qt::AlignRight);
    connect(close, &QPushButton::clicked, &dlg, &QDialog::accept);
    dlg.exec();
}

/**
 * notice() - 使用非阻塞提示显示操作结果
 * @text: 已翻译文案
 */
void SequenceTools::notice(const QString &text)
{
    if (isVisible() && !testAttribute(Qt::WA_DontShowOnScreen))
        QToolTip::showText(mapToGlobal(QPoint(16, 48)), tipHtml(text), this);
}

/**
 * closeEvent() - 关闭编辑器时立即保存，但保留正在运行的会话
 * @event: Qt 传入的关闭请求
 */
void SequenceTools::closeEvent(QCloseEvent *event)
{
    save();
    QDialog::closeEvent(event);
}
