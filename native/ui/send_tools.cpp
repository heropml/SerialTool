/*
 * send_tools.cpp - 按会话调度发送命令，管理窗口共享的命令分组、模板和历史。
 *
 * 定时器保存稳定标识，每次发送前重新核对连接代次，禁止后台任务切换活动页。
 */
#include "ui/send_tools.h"
#include "ui/list_dialog_style.h"
#include "ui/periodic_timer.h"
#include "ui/task_guard.h"
#include "session/session_store.h"
#include "ui/controls.h"
#include "ui/sidebar.h"
#include "ui/indicator_box.h"
#include <QDialog>
#include <QDrag>
#include <QDropEvent>
#include <QFileDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputMethod>
#include <QJsonArray>
#include <QJsonDocument>
#include <QListWidget>
#include <QMimeData>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QTextEdit>
#include <QTimer>
#include <utility>

namespace {
/**
 * readArray() - 读取原版以字符串保存的 JSON 列表
 * @settings: 当前窗口配置
 * @key: 配置键
 *
 * Return: 缺失或损坏时返回空数组。
 */
QJsonArray readArray(QSettings &settings, const QString &key)
{
    return QJsonDocument::fromJson(settings.value(key).toString().toUtf8()).array();
}

/**
 * saveList() - 将字典序列写为原版兼容的 JSON 字符串
 * @settings: 当前窗口配置
 * @key: 配置键
 * @items: 各条的值副本
 */
void saveList(QSettings &settings, const QString &key, const QList<QVariantMap> &items)
{
    QJsonArray data;
    for (const auto &item : items)
        data.append(QJsonObject::fromVariantMap(item));
    settings.setValue(key, QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact)));
}

/**
 * normalizeSnippets() - 规整模板字段，限制外部文件带入的内容长度
 * @target: 当前窗口模板，追加至多 500 条总量
 * @items: 解析完成的输入列表
 */
void normalizeSnippets(QList<QVariantMap> &target, const QJsonArray &items)
{
    for (const auto &value : items) {
        if (target.size() >= 500)
            break;
        if (!value.isObject())
            continue;
        const auto row = value.toObject().toVariantMap();
        const auto flag = row.value("hex").toString().trimmed().toLower();
        target.append(QVariantMap{{"name", row.value("name").toString().left(200)},
                                  {"text", row.value("text").toString().left(20000)},
                                  {"hex", !QStringList{"", "0", "false", "no", "off"}.contains(flag)}});
    }
}

/**
 * makeButton() - 向原版操作行追加一个可翻译按钮
 * @row: 目标布局
 * @key: 文案键
 * @style: 样式表控件名
 *
 * Return: 由目标布局所在窗口拥有的按钮。
 */
QPushButton *makeButton(QBoxLayout *row, const QString &key, const QString &style = "MsGhostBtn")
{
    auto *button = command(key, style);
    if (style == "MsGhostBtn")
        button->setMinimumHeight(30);
    button->setAutoDefault(false);
    row->addWidget(button);
    return button;
}

/**
 * itemIndex() - 从搜索结果查找原数据下标
 * @list: 历史或模板结果列表
 *
 * Return: 未选中时返回 -1。
 */
int itemIndex(QListWidget *list)
{
    return list->currentItem() ? list->currentItem()->data(Qt::UserRole).toInt() : -1;
}
}

SendTools::SendTools(SessionStore &sessions, QSettings &settings, SideBar *side, QTextEdit *input,
                     QHBoxLayout *multi, QHBoxLayout *actions, QWidget *parent)
    : QObject(parent), sessions_(sessions), settings_(settings), side_(side), input_(input), host_(parent)
{
    period_ = side->findChild<QAbstractButton *>("sw_period");
    interval_ = side->findChild<QLineEdit *>("ed_period_ms");
    group_ = qobject_cast<QComboBox *>(multi->itemAt(2)->widget());
    group_->setObjectName("cb_ms_group");
    cycle_ = qobject_cast<QPushButton *>(multi->itemAt(1)->widget());
    auto *host = multi->itemAt(3)->widget();
    multi->removeWidget(host);
    auto *scroll = new QScrollArea;
    scroll->setObjectName("MsQuickScroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setFixedHeight(38);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    host->setMinimumHeight(0);
    host->setMaximumHeight(QWIDGETSIZE_MAX);
    scroll->setWidget(host);
    host->setAutoFillBackground(false);
    scroll->viewport()->setAutoFillBackground(false);
    multi->addWidget(scroll, 1);
    quick_ = new QHBoxLayout(host);
    quick_->setContentsMargins(0, 0, 0, 0);
    quick_->setSpacing(6);
    quick_->setSizeConstraint(QLayout::SetMinAndMaxSize);
    for (auto *layout : {multi, actions}) {
        for (int i = 0; i < layout->count(); ++i) {
            auto *button = qobject_cast<QPushButton *>(layout->itemAt(i)->widget());
            if (!button)
                continue;
            const auto key = button->property("ui_key").toString();
            if (key == "multi_send")
                connect(button, &QPushButton::clicked, this, &SendTools::openGroups);
            if (key == "snip_title")
                connect(button, &QPushButton::clicked, this, &SendTools::openSnippets);
            if (key == "send_hist_btn")
                connect(button, &QPushButton::clicked, this, &SendTools::openHistory);
        }
    }
    refresh_ = new QTimer(this);
    refresh_->setSingleShot(true);
    connect(refresh_, &QTimer::timeout, this, &SendTools::rebuildQuick);
    connect(group_, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index < 0 || index >= groups_.size())
            return;
        selected_ = index;
        settings_.setValue("multi_send_group_idx", index);
        rebuildQuick();
    });
    connect(cycle_, &QPushButton::clicked, this, &SendTools::toggleCycle);
    connect(period_, &QAbstractButton::toggled, this, &SendTools::togglePeriod);
    connect(interval_, &QLineEdit::textChanged, this, [this](const QString &ms) {
        sessions_.current().otherPreferences.insert("period_ms", ms);
    });
    loadLists();
}

/**
 * loadLists() - 兼容旧版平铺命令与分组，刷新静态数据和快捷按钮
 * @keepHistory: 为真时保留内存中的个人历史，避免重载覆盖尚未写入的条目
 */
void SendTools::loadLists(bool keepHistory)
{
    nav_ = -1;
    selected_ = 0;
    pending_.clear();
    snippets_.clear();
    groups_.clear();
    if (!keepHistory) {
        historyEdited_ = false;
        history_.clear();
        const auto history = readArray(settings_, "send_history");
        for (qsizetype i = qMax<qsizetype>(0, history.size() - 100); i < history.size(); ++i)
            history_.append(history.at(i).toVariant().toString());
    }
    const auto data = QJsonDocument::fromJson(settings_.value("snippets").toString().toUtf8());
    if (data.isArray()) {
        normalizeSnippets(snippets_, data.array());
    } else {
        snippets_ = {{{"name", "AT 查版本"}, {"text", "AT+VERSION?\r\n"}, {"hex", false}},
                     {{"name", "Modbus 读保持寄存器"}, {"text", "01 03 00 00 00 02 C4 0B"}, {"hex", true}},
                     {{"name", "复位帧示例"}, {"text", "AA 55 00 FF"}, {"hex", true}}};
        saveList(settings_, "snippets", snippets_);
    }
    for (const auto &item : readArray(settings_, "multi_send_groups")) {
        if (item.toObject().value("items").isArray())
            groups_.append(item.toObject().toVariantMap());
    }
    if (groups_.isEmpty()) {
        groups_.append(QVariantMap{{"name", trKey("kw_default_group")},
                                   {"items", readArray(settings_, "multi_send_items").toVariantList()}});
        saveGroups();
        settings_.remove("multi_send_items");
    }
    selected_ = settings_.value("multi_send_group_idx", 0).toInt();
    if (selected_ < 0 || selected_ >= groups_.size())
        selected_ = 0;
    rebuildQuick();
}

void SendTools::reload(bool keepHistory)
{
    stopAll();
    refresh_->stop();
    for (auto *pointer : {&groupDialog_, &snippetDialog_, &historyDialog_}) {
        if (*pointer) {
            (*pointer)->hide();
            (*pointer)->deleteLater();
            pointer->clear();
        }
    }
    active_.clear();
    loadLists(keepHistory);
    sync();
}

bool SendTools::busy() const
{
    return !task(sessions_.current().id).isEmpty();
}

QString SendTools::task(const QString &id) const
{
    const auto it = jobs_.constFind(id);
    if (it == jobs_.cend())
        return {};
    if (!it->ops.isEmpty())
        return "dsl";
    if (it->period->isActive())
        return "periodic";
    return it->cycle->isActive() ? "multi" : "";
}

/**
 * owner() - 核对会话与连接代次
 * @id: 计时器创建时捕获的会话标识
 *
 * Return: 当前有效的会话下标，缺失、重连或断开返回 -1。
 */
int SendTools::owner(const QString &id) const
{
    const auto it = jobs_.constFind(id);
    if (it != jobs_.cend()) {
        for (int i = 0; i < sessions_.count(); ++i) {
            const auto &s = sessions_.at(i);
            if (s.id == id && s.open && s.generation == it->generation)
                return i;
        }
    }
    return -1;
}

void SendTools::sync()
{
    for (auto it = jobs_.begin(); it != jobs_.end();) {
        if (owner(it.key()) >= 0) {
            ++it;
            continue;
        }
        it->period->stop();
        it->period->deleteLater();
        for (auto *timer : {it->cycle, it->step}) {
            timer->stop();
            timer->deleteLater();
        }
        it = jobs_.erase(it);
    }
    for (auto it = schedules_.begin(); it != schedules_.end();) {
        int i = 0;
        while (i < sessions_.count() && sessions_.at(i).id != it.key())
            ++i;
        if (i == sessions_.count() || !sessions_.at(i).generation
            || (!sessions_.at(i).open && sessions_.at(i).protocol == "TCP Server"))
            it = schedules_.erase(it);
        else
            ++it;
    }
    for (int tab = 0; tab < sessions_.count(); ++tab) {
        const auto &s = sessions_.at(tab);
        if (!s.open || jobs_.contains(s.id)
            || (tab != sessions_.currentIndex() && !scheduled(s.id)))
            continue;
        Job task{s.generation, new PeriodicTimer(this), new QTimer(this), new QTimer(this)};
        for (auto *timer : {task.cycle, task.step})
            timer->setTimerType(Qt::PreciseTimer);
        task.cycle->setSingleShot(true);
        task.step->setSingleShot(true);
        connect(task.period, &PeriodicTimer::timeout, this, [this, id = s.id] {
            const int i = owner(id);
            if (i >= 0 && !sessions_.at(i).closePending && jobs_[id].ops.isEmpty())
                execute(i, i == sessions_.currentIndex() ? input_->toPlainText() : sessions_.at(i).draft, true);
        });
        connect(task.cycle, &QTimer::timeout, this, [this, id = s.id] { tick(id); });
        connect(task.step, &QTimer::timeout, this, [this, id = s.id] { advance(id); });
        jobs_.insert(s.id, task);
        if (scheduled(s.id)) {
            if (sessions_.task(s.id).isEmpty())
                task.period->start(schedules_.value(s.id));
            else
                schedules_.remove(s.id);
        }
    }
    const auto &s = sessions_.current();
    if (active_ != s.id) {
        active_ = s.id;
        nav_ = -1;
        pending_.clear();
        const QSignalBlocker guard(interval_);
        const auto period = s.otherPreferences.value("period_ms");
        interval_->setText(period.isUndefined() || period.isNull() ? "1000" : period.toVariant().toString());
    }
    updateButtons();
}

void SendTools::stopAll()
{
    schedules_.clear();
    for (auto &task : jobs_) {
        task.period->stop();
        task.cycle->stop();
        task.step->stop();
        task.ops.clear();
    }
    updateButtons();
}

/**
 * updateButtons() - 将当前标签的任务状态静默写回控件
 */
void SendTools::updateButtons()
{
    const auto it = jobs_.constFind(sessions_.current().id);
    const QSignalBlocker guard(period_);
    period_->setChecked(it != jobs_.cend() && it->period->isActive());
    const auto key = it != jobs_.cend() && it->cycle->isActive() ? "ms_cycle_stop" : "ms_cycle";
    cycle_->setProperty("ui_key", key);
    cycle_->setText(trKey(key));
}

/**
 * togglePeriod() - 检查间隔、连接状态和任务互斥后启停定时发送
 * @on: 新的开关状态
 */
void SendTools::togglePeriod(bool on)
{
    const auto id = sessions_.current().id;
    const int ms = interval_->text().toInt();
    if (!on) {
        schedules_.remove(id);
        if (jobs_.contains(id))
            jobs_[id].period->stop();
    } else if (ms < 10) {
        emit notice(trKey("err_period_bad").replace("{e}", trKey("err_min_period")));
    } else if (owner(id) < 0) {
        emit notice(trKey("net_not_open"));
    } else if (busy() || !sessions_.task(id).isEmpty()) {
        emit notice(taskNotice(busy() ? task(id) : sessions_.task(id)));
    } else {
        schedules_[id] = ms;
        jobs_[id].period->start(ms);
    }
    updateButtons();
    emit scheduleChanged();
}

/**
 * toggleCycle() - 在当前标签立即发第一条，或取消该标签的多条循环
 */
void SendTools::toggleCycle()
{
    const auto id = sessions_.current().id;
    if (refresh_->isActive())
        rebuildQuick();
    if (jobs_.contains(id) && jobs_[id].cycle->isActive())
        jobs_[id].cycle->stop();
    else if (busy() || !sessions_.task(id).isEmpty())
        emit notice(taskNotice(busy() ? task(id) : sessions_.task(id)));
    else if (sequence_.isEmpty())
        emit notice(trKey("ms_none_checked"));
    else if (owner(id) < 0)
        emit notice(trKey("net_not_open"));
    else {
        jobs_[id].cycleSent = 0;
        tick(id);
    }
    updateButtons();
}

/**
 * tick() - 发送下一条已勾选命令，错误时不再排入下一次超时
 * @id: 循环所属的会话
 */
void SendTools::tick(const QString &id)
{
    /* 不能在快捷栏延迟刷新期间继续发送旧值或已取消勾选的行。 */
    if (refresh_->isActive())
        rebuildQuick();
    const int index = owner(id);
    if (index < 0 || sequence_.isEmpty())
        return;
    /* 只在取行时按当前长度取余，运行中更改勾选不会丢失已发条数。 */
    const auto row = sequence_.at(jobs_[id].cycleSent % sequence_.size());
    bool valid;
    const auto delay = row.value("delay", 1000).toInt(&valid);
    if (sendRow(index, row) && owner(id) >= 0 && !sequence_.isEmpty()) {
        auto &job = jobs_[id];
        ++job.cycleSent;
        job.cycle->start(valid ? qMax(1, delay) : 1000);
    } else {
        updateButtons();
    }
}

/**
 * sendRow() - 按条目自身格式发送一条命令
 * @index: 接收该命令的会话下标
 * @row: 含数据及独立格式选项的条目
 *
 * Return: 整条写入成功返回真。
 */
bool SendTools::sendRow(int index, const QVariantMap &row)
{
    if (!jobs_.value(sessions_.at(index).id).ops.isEmpty()) {
        emit notice(trKey("dsl_busy"));
        return false;
    }
    return transmit(index, row.value("data").toString(), row.value("hex").toBool(), row);
}

/**
 * transmit() - 展开动态字段并走统一发送入口，失败不消耗计数
 * @index: 目标会话下标
 * @text: 未替换的命令原文
 * @mode: -1 沿用会话、0 文本、1 十六进制
 * @row: 可选的多条发送独立选项
 *
 * Return: 写入并记账后返回真。
 */
bool SendTools::transmit(int index, const QString &text, int mode, const QVariantMap &row)
{
    const auto &session = sessions_.at(index);
    const auto role = sessions_.task(session.id);
    if (blocksManualSend(role)) {
        emit notice(taskNotice(role));
        return false;
    }
    auto options = session.display;
    if (index == sessions_.currentIndex()) {
        options["tx_hex"] = side_->sw_tx_hex->isChecked();
        options["append_nl_on"] = side_->sw_append_nl->isChecked();
        options["append_nl"] = side_->cb_append_nl->currentIndex();
        options["checksum"] = side_->cb_checksum->currentIndex();
        options["encoding"] = side_->cb_encoding->currentData();
    }
    if (mode >= 0)
        options["tx_hex"] = mode != 0;
    if (!row.isEmpty()) {
        const auto nl = qBound(0, row.value("nl").toInt(), 3);
        options["append_nl_on"] = nl > 0;
        options["append_nl"] = qMax(0, nl - 1);
        options["checksum"] = row.value("cs").toInt();
    }
    const auto id = session.id;
    auto count = quint8(session.otherPreferences.value("send_count").toVariant().toInt());
    const auto expanded = SendPlan::expand(text, options.value("tx_hex").toBool(), count);
    const auto error = sessions_.sendTextAt(index, expanded, options);
    if (!error.isEmpty()) {
        if (error != "empty" && id == sessions_.current().id) {
            auto text = trKey(error);
            if (error == "err_hex_bad")
                text.replace("{e}", trKey("err_hex_invalid_chars").replace("{chars}", sessions_.errorDetail()));
            emit notice(text);
        }
        return false;
    }
    const int current = owner(id);
    if (current >= 0 && text.contains("{count}"))
        sessions_.preferences(current).insert("send_count", int(count));
    return true;
}

void SendTools::sendDraft()
{
    if (auto *im = QGuiApplication::inputMethod())
        im->commit();
    execute(sessions_.currentIndex(), input_->toPlainText(), false);
}

/**
 * execute() - 手动或定时提交原文，语法错误时不发送任何片段
 * @index: 目标标签下标
 * @text: 发送框草稿快照
 * @periodic: 定时触发时避免重复的忙提示
 */
void SendTools::execute(int index, const QString &text, bool periodic)
{
    if (text.isEmpty())
        return;
    const auto id = sessions_.at(index).id;
    if (owner(id) < 0) {
        emit notice(trKey("net_not_open"));
        return;
    }
    auto &job = jobs_[id];
    if (!job.ops.isEmpty()) {
        if (!periodic)
            emit notice(trKey("dsl_busy"));
        return;
    }
    if (text.contains("\\!(")) {
        const auto role = sessions_.task(id);
        if (!role.isEmpty() && role != "periodic") {
            emit notice(taskNotice(role));
            return;
        }
        if (job.cycle->isActive()) {
            emit notice(trKey("io_exclusive_busy").replace("{tasks}", trKey("io_task_multi")));
            return;
        }
        const auto error = SendPlan::compile(text, job.ops);
        if (error.isEmpty()) {
            job.next = 0;
            qint64 delay = 0;
            int sends = 0;
            for (const auto &op : std::as_const(job.ops)) {
                if (op.delay < 0)
                    ++sends;
                else
                    delay += op.delay;
            }
            if (sends > 1 || delay)
                emit notice(trKey("dsl_started").replace("{n}", QString::number(sends))
                            .replace("{ms}", QString::number(delay)));
            pushHistory(text);
            advance(id);
            return;
        }
        emit notice(trKey("dsl_bad").replace("{e}", error));
    } else if (transmit(index, text, -1)) {
        pushHistory(text);
        return;
    }
    if (owner(id) >= 0) {
        schedules_.remove(id);
        jobs_[id].period->stop();
        emit scheduleChanged();
    }
    updateButtons();
}

/**
 * advance() - 每次事件只运行一个指令，等待期间允许切页或取消
 * @id: 拥有时序命令的标签
 */
void SendTools::advance(const QString &id)
{
    const int index = owner(id);
    if (index < 0)
        return;
    auto &job = jobs_[id];
    if (job.next >= job.ops.size()) {
        job.ops.clear();
        return;
    }
    const auto op = job.ops.at(job.next++);
    if (op.delay >= 0) {
        job.step->start(op.delay);
    } else if (transmit(index, op.text, op.mode)) {
        if (owner(id) >= 0 && !jobs_[id].ops.isEmpty())
            jobs_[id].step->start(0);
    } else if (owner(id) >= 0) {
        jobs_[id].ops.clear();
        schedules_.remove(id);
        jobs_[id].period->stop();
        emit scheduleChanged();
        updateButtons();
    }
}

/**
 * showDialog() - 应用原版列表工具的颜色角色并唤起非模态窗口
 * @dialog: 由主窗口持有的单例
 * @title: 标题翻译键
 */
void SendTools::showDialog(QDialog *dialog, const QString &title)
{
    styleDialog(dialog, title);
    dialog->showNormal();
    dialog->raise();
    dialog->activateWindow();
}

/**
 * styleDialog() - 应用当前主题并刷新工具窗文案，不改变焦点和可见性
 * @dialog: 已创建的非模态窗口
 * @title: 标题翻译键
 */
void SendTools::styleDialog(QDialog *dialog, const QString &title)
{
    dialog->setWindowTitle(trKey(title));
    for (auto *widget : dialog->findChildren<QWidget *>()) {
        const auto key = widget->property("ui_key").toString();
        if (!key.isEmpty())
            widget->setProperty("text", trKey(key));
    }
    dialog->setStyleSheet(listDialogStyle());
}

QString SendTools::historySnapshot() const
{
    if (!historyEdited_)
        return {};
    return QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(history_)).toJson(QJsonDocument::Compact));
}

/**
 * pushHistory() - 按原文去除尾部换行、相邻去重并保留最近一百条
 * @text: 尚未替换动态字段的内容
 */
void SendTools::pushHistory(QString text)
{
    nav_ = -1;
    pending_.clear();
    while (text.endsWith('\r') || text.endsWith('\n'))
        text.chop(1);
    if (text.isEmpty() || (!history_.isEmpty() && text == history_.last()))
        return;
    history_.append(text);
    if (history_.size() > 100)
        history_.removeFirst();
    historyEdited_ = true;
    emit historyChanged();
    if (historyDialog_ && historyDialog_->isVisible())
        refreshHistory();
}

bool SendTools::history(int step)
{
    if (history_.isEmpty() || (nav_ < 0 && step > 0))
        return false;
    if (nav_ < 0) {
        pending_ = input_->toPlainText();
        nav_ = int(history_.size()) - 1;
    } else if (nav_ == 0 && step < 0) {
        return true;
    } else {
        nav_ += step;
        if (nav_ >= history_.size())
            nav_ = -1;
    }
    input_->setPlainText(nav_ < 0 ? pending_ : history_.at(nav_));
    input_->moveCursor(QTextCursor::End);
    return true;
}

/**
 * refreshHistory() - 按倒序显示筛选结果，保留各条的原始下标
 */
void SendTools::refreshHistory()
{
    auto *list = historyDialog_->findChild<QListWidget *>();
    const auto query = historyDialog_->findChild<QLineEdit *>()->text().trimmed();
    list->clear();
    for (int i = int(history_.size()) - 1; i >= 0; --i) {
        const auto &text = history_[i];
        if (!text.contains(query, Qt::CaseInsensitive))
            continue;
        auto label = text.simplified();
        if (label.size() > 72)
            label = label.left(71) + "…";
        auto *item = new QListWidgetItem(label, list);
        item->setData(Qt::UserRole, i);
        item->setToolTip(text.toHtmlEscaped());
    }
    auto *empty = historyDialog_->findChild<QLabel *>("HintLabel");
    empty->setVisible(!list->count());
    empty->setText(trKey(history_.isEmpty() ? "send_hist_empty" : "send_hist_no_match"));
    if (list->count())
        list->setCurrentRow(0);
}

/**
 * openHistory() - 打开发送历史的全文检索、回填与删除窗口
 */
void SendTools::openHistory()
{
    if (!historyDialog_) {
        auto *dialog = new QDialog(host_, Qt::Window);
        historyDialog_ = dialog;
        dialog->setObjectName("SendHistoryDialog");
        dialog->setMinimumSize(420, 360);
        dialog->resize(520, 440);
        auto *layout = new QVBoxLayout(dialog);
        layout->setContentsMargins(14, 14, 14, 14);
        layout->setSpacing(8);
        auto *search = new QLineEdit;
        search->setObjectName("SnipSearch");
        layout->addWidget(search);
        layout->addWidget(textLabel("send_hist_empty", "HintLabel"));
        auto *list = new QListWidget;
        list->setObjectName("SnipList");
        list->setFont(monoFont(10));
        layout->addWidget(list, 1);
        auto *buttons = new QHBoxLayout;
        layout->addLayout(buttons);
        auto *fill = makeButton(buttons, "send_hist_fill");
        auto *remove = makeButton(buttons, "send_hist_del");
        remove->setEnabled(false);
        buttons->addStretch();
        connect(makeButton(buttons, "cancel"), &QPushButton::clicked, dialog, &QDialog::close);
        connect(search, &QLineEdit::textChanged, this, &SendTools::refreshHistory);
        connect(list, &QListWidget::currentItemChanged, remove, [remove](QListWidgetItem *item) {
            remove->setEnabled(item != nullptr);
        });
        connect(list, &QListWidget::itemDoubleClicked, fill, &QPushButton::click);
        connect(fill, &QPushButton::clicked, this, [this, list] {
            const int index = itemIndex(list);
            if (index >= 0 && index < history_.size()) {
                nav_ = index;
                pending_.clear();
                input_->setPlainText(history_.at(index));
                input_->moveCursor(QTextCursor::End);
                input_->setFocus();
            }
        });
        connect(remove, &QPushButton::clicked, this, [this, list] {
            const int index = itemIndex(list);
            if (index < 0 || index >= history_.size())
                return;
            const int row = list->currentRow();
            history_.removeAt(index);
            if (nav_ == index)
                nav_ = -1;
            else if (nav_ > index)
                --nav_;
            historyEdited_ = true;
            emit historyChanged();
            refreshHistory();
            list->setCurrentRow(qMin(row, list->count() - 1));
        });
        for (const auto key : {Qt::Key_Backspace, Qt::Key_Delete}) {
            auto *shortcut = new QShortcut(QKeySequence(key), list);
            shortcut->setContext(Qt::WidgetWithChildrenShortcut);
            connect(shortcut, &QShortcut::activated, remove, &QPushButton::click);
        }
    }
    auto *search = historyDialog_->findChild<QLineEdit *>();
    search->setPlaceholderText(trKey("send_hist_search_ph"));
    refreshHistory();
    showDialog(historyDialog_, "send_hist_title");
    search->setFocus();
    search->selectAll();
}

/**
 * openSnippets() - 维护模板库，按真实下标编辑和填入，导入时保留原有数据
 */
void SendTools::openSnippets()
{
    if (snippetDialog_) {
        snippetDialog_->findChild<QLineEdit *>("SnipSearch")->setPlaceholderText(trKey("snip_search_ph"));
        showDialog(snippetDialog_, "snip_title");
        return;
    }
    auto *dialog = new QDialog(host_, Qt::Window);
    snippetDialog_ = dialog;
    dialog->setObjectName("SnippetsDialog");
    dialog->setMinimumSize(720, 420);
    dialog->resize(860, 520);
    auto *layout = new QHBoxLayout(dialog);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(12);
    auto *left = new QWidget;
    left->setFixedWidth(280);
    layout->addWidget(left);
    auto *column = new QVBoxLayout(left);
    column->setSpacing(8);
    auto *query = new QLineEdit;
    query->setObjectName("SnipSearch");
    query->setPlaceholderText(trKey("snip_search_ph"));
    column->addWidget(query);
    auto *list = new QListWidget;
    list->setObjectName("SnipList");
    column->addWidget(list, 1);
    auto *buttons = new QHBoxLayout;
    column->addLayout(buttons);
    auto *add = makeButton(buttons, "snip_add", "PlotGhostBtn");
    auto *remove = makeButton(buttons, "snip_del", "PlotGhostBtn");
    auto *io = new QHBoxLayout;
    column->addLayout(io);
    auto *read = makeButton(io, "snip_import", "PlotGhostBtn");
    auto *write = makeButton(io, "snip_export", "PlotGhostBtn");
    auto *editor = new QVBoxLayout;
    editor->setSpacing(8);
    layout->addLayout(editor, 1);
    editor->addWidget(textLabel("snip_name_label", "MsHint"));
    auto *name = new QLineEdit;
    name->setObjectName("SnipName");
    name->setMaxLength(200);
    editor->addWidget(name);
    editor->addWidget(textLabel("snip_body_label", "MsHint"));
    auto *body = new QPlainTextEdit;
    body->setObjectName("SnipBody");
    body->setFont(monoFont(10));
    editor->addWidget(body, 1);
    auto *hex = new IndicatorBox(trKey("snip_hex"));
    hex->setObjectName("SnipHex");
    hex->setProperty("ui_key", "snip_hex");
    editor->addWidget(hex);
    auto *actions = new QHBoxLayout;
    editor->addLayout(actions);
    actions->addStretch();
    auto *fill = makeButton(actions, "snip_fill", "PlotGhostBtn");
    auto *send = makeButton(actions, "snip_send", "PlotPrimaryBtn");
    auto *hint = textLabel("snip_hint", "MsHint");
    hint->setWordWrap(true);
    editor->addWidget(hint);
    auto label = [](const QVariantMap &item) {
        auto text = item.value("name").toString();
        if (text.isEmpty())
            text = item.value("text").toString().simplified().left(30);
        return (item.value("hex").toBool() ? "HEX  " : "TXT  ") + text;
    };
    auto load = [this, list, name, body, hex, fill, send, remove] {
        const int index = itemIndex(list);
        const auto item = snippets_.value(index);
        const QSignalBlocker a(name), b(body), c(hex);
        name->setText(item.value("name").toString());
        body->setPlainText(item.value("text").toString());
        hex->setChecked(item.value("hex").toBool());
        for (auto *widget : QList<QWidget *>{name, body, hex, fill, send, remove})
            widget->setEnabled(index >= 0);
    };
    auto reload = [this, list, query, label, load](int selected) {
        const QSignalBlocker guard(list);
        list->clear();
        const auto filter = query->text().trimmed();
        int target = 0;
        for (int i = 0; i < snippets_.size(); ++i) {
            const auto &snippet = snippets_[i];
            if (!snippet.value("name").toString().contains(filter, Qt::CaseInsensitive)
                && !snippet.value("text").toString().contains(filter, Qt::CaseInsensitive))
                continue;
            auto *item = new QListWidgetItem(label(snippet), list);
            item->setData(Qt::UserRole, i);
            if (i == selected)
                target = list->count() - 1;
        }
        list->setCurrentRow(target);
        load();
    };
    auto commit = [this, list, name, body, hex, label] {
        const int index = itemIndex(list);
        if (index < 0 || index >= snippets_.size())
            return;
        auto &snippet = snippets_[index];
        snippet["name"] = name->text();
        snippet["hex"] = hex->isChecked();
        const auto value = body->toPlainText();
        if (value.size() > 20000) {
            const QSignalBlocker guard(body);
            body->setPlainText(value.left(20000));
            body->moveCursor(QTextCursor::End);
        }
        snippet["text"] = value.left(20000);
        list->currentItem()->setText(label(snippet));
        saveList(settings_, "snippets", snippets_);
    };
    connect(query, &QLineEdit::textChanged, this, [list, reload] { reload(itemIndex(list)); });
    connect(name, &QLineEdit::textChanged, this, commit);
    connect(body, &QPlainTextEdit::textChanged, this, commit);
    connect(hex, &QCheckBox::toggled, this, commit);
    connect(list, &QListWidget::currentRowChanged, this, load);
    connect(add, &QPushButton::clicked, this, [this, query, name, reload] {
        if (snippets_.size() >= 500)
            return emit notice(trKey("snip_full").replace("{n}", "500"));
        snippets_.append(QVariantMap{{"name", trKey("snip_new_name")}, {"text", ""}, {"hex", false}});
        query->clear();
        reload(int(snippets_.size()) - 1);
        name->setFocus();
        name->selectAll();
        saveList(settings_, "snippets", snippets_);
    });
    connect(remove, &QPushButton::clicked, this, [this, list, reload] {
        const int index = itemIndex(list);
        if (index < 0)
            return;
        snippets_.removeAt(index);
        reload(qMin(index, int(snippets_.size()) - 1));
        saveList(settings_, "snippets", snippets_);
    });
    auto apply = [this, list](bool now) {
        const int index = itemIndex(list);
        if (index < 0)
            return;
        const auto item = snippets_.at(index);
        side_->sw_tx_hex->setChecked(item.value("hex").toBool());
        input_->setPlainText(item.value("text").toString());
        if (now)
            sendDraft();
        else
            emit notice(trKey("snip_filled"));
    };
    connect(list, &QListWidget::itemDoubleClicked, fill, &QPushButton::click);
    connect(fill, &QPushButton::clicked, this, [apply] { apply(false); });
    connect(send, &QPushButton::clicked, this, [apply] { apply(true); });
    connect(read, &QPushButton::clicked, this, [this, dialog, query, reload] {
        const auto path = QFileDialog::getOpenFileName(dialog, trKey("snip_import"), {}, "JSON (*.json)");
        if (path.isEmpty())
            return;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return emit notice(trKey("snip_import_failed").replace("{e}", file.errorString()));
        QJsonParseError error;
        const auto doc = QJsonDocument::fromJson(file.readAll(), &error);
        const auto object = doc.object();
        const auto rows = doc.isArray() ? doc.array()
            : object.value("snippets").isArray() ? object.value("snippets").toArray()
                                                 : object.value("items").toArray();
        if (doc.isNull())
            return emit notice(trKey("snip_import_failed").replace("{e}", error.errorString()));
        const auto previous = snippets_.size();
        normalizeSnippets(snippets_, rows);
        if (snippets_.size() == previous)
            return emit notice(previous >= 500 ? trKey("snip_full").replace("{n}", "500")
                                               : trKey("snip_import_empty"));
        saveList(settings_, "snippets", snippets_);
        query->clear();
        reload(0);
        emit notice(trKey("snip_imported").replace("{n}", QString::number(snippets_.size() - previous)));
    });
    connect(write, &QPushButton::clicked, this, [this, dialog] {
        if (snippets_.isEmpty())
            return emit notice(trKey("snip_export_empty"));
        const auto path = QFileDialog::getSaveFileName(dialog, trKey("snip_export"),
                                                        "snippets.json", "JSON (*.json)");
        if (path.isEmpty())
            return;
        QJsonArray items;
        for (const auto &item : std::as_const(snippets_))
            items.append(QJsonObject::fromVariantMap(item));
        const auto bytes = QJsonDocument(QJsonObject{{"type", "commtool-snippets"},
                                                    {"version", 1}, {"snippets", items}}).toJson();
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
            return emit notice(trKey("snip_export_failed").replace("{e}", file.errorString()));
        emit notice(trKey("snip_exported").replace("{path}", path));
    });
    reload(0);
    showDialog(dialog, "snip_title");
}

namespace {
class RowGrip final : public QLabel {
    /**
     * mousePressEvent() - 用当前行作为拖放源和预览
     * @event: 控件坐标内的鼠标事件
     */
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton)
            return QLabel::mousePressEvent(event);
        auto *row = parentWidget();
        auto *drag = new QDrag(row);
        auto *data = new QMimeData;
        data->setData("application/x-mssend-row", "1");
        drag->setMimeData(data);
        drag->setPixmap(row->grab());
        drag->setHotSpot({12, row->height() / 2});
        drag->exec(Qt::MoveAction);
    }
};

class RowList final : public QWidget {
public:
    std::function<void()> changed;

private:
    /**
     * dragEnterEvent() - 仅接受本列表内现存的命令行
     * @event: Qt 传入的进入事件
     */
    void dragEnterEvent(QDragEnterEvent *event) override
    {
        auto *source = qobject_cast<QWidget *>(event->source());
        if (source && layout()->indexOf(source) >= 0 && event->mimeData()->hasFormat("application/x-mssend-row"))
            event->acceptProposedAction();
    }

    /**
     * dropEvent() - 依据落点相对于行中心的位置插入并保存新顺序
     * @event: Qt 传入的放置事件
     */
    void dropEvent(QDropEvent *event) override
    {
        auto *row = qobject_cast<QWidget *>(event->source());
        if (!row || layout()->indexOf(row) < 0)
            return;
        auto *rows = static_cast<QVBoxLayout *>(layout());
        rows->removeWidget(row);
        int dest = 0;
        while (dest < rows->count() - 1
               && event->position().y() >= rows->itemAt(dest)->widget()->geometry().center().y())
            ++dest;
        rows->insertWidget(dest, row);
        event->acceptProposedAction();
        changed();
    }
};

class CommandRow final : public QFrame {
public:
    QCheckBox *checked, *hex;
    QLineEdit *name, *data, *delay;
    QComboBox *newline, *checksum;
    QSplitter *split;
    QPushButton *send, *remove;

    /**
     * CommandRow() - 根据原版命令字段构造单行控件
     * @item: 已存盘记录或空字典
     * @checksums: 侧栏提供的同序校验名称
     * @sizes: 持久化的名称与内容列宽，以逗号分隔
     */
    CommandRow(const QVariantMap &item, QComboBox *checksums, const QString &sizes)
    {
        setObjectName("MsRow");
        auto *row = new QHBoxLayout(this);
        row->setContentsMargins(8, 4, 8, 4);
        row->setSpacing(6);
        row->addWidget(checked = new IndicatorBox);
        checked->setChecked(item.value("checked").toBool());
        auto *grip = new RowGrip;
        grip->setObjectName("MsDragGrip");
        grip->setText("☰");
        grip->setFixedWidth(18);
        grip->setAlignment(Qt::AlignCenter);
        grip->setCursor(Qt::OpenHandCursor);
        grip->setToolTip(uiLanguage() == "en" ? "Drag to reorder" :
                         uiLanguage() == "zh_tw" ? "按住拖動改變順序" : "按住拖动改变顺序");
        row->addWidget(grip);
        split = new QSplitter;
        split->setObjectName("MsNameSplit");
        split->setChildrenCollapsible(false);
        split->setHandleWidth(8);
        split->addWidget(name = new QLineEdit(item.value("name").toString()));
        name->setObjectName("MsName");
        name->setPlaceholderText(trKey("ms_name_ph"));
        name->setMinimumWidth(40);
        split->addWidget(data = new QLineEdit(item.value("data").toString()));
        data->setObjectName("MsData");
        data->setPlaceholderText(trKey("ms_placeholder"));
        const int left = sizes.section(',', 0, 0).toInt(), right = sizes.section(',', 1, 1).toInt();
        if (left > 0 && right > 0)
            split->setSizes({left, right});
        else
            split->setSizes({90, 460});
        row->addWidget(split, 1);
        row->addWidget(delay = new QLineEdit(item.value("delay", 1000).toString()));
        delay->setObjectName("MsDelay");
        delay->setToolTip(trKey("ms_delay_tip"));
        delay->setFixedWidth(58);
        delay->setPlaceholderText("ms");
        row->addWidget(hex = new IndicatorBox("HEX"));
        hex->setChecked(item.value("hex").toBool());
        row->addWidget(newline = new QComboBox);
        newline->addItems({trKey("ms_nl_none"), "CRLF", "LF", "CR"});
        newline->setCurrentIndex(qBound(0, item.value("nl").toInt(), 3));
        newline->setFixedWidth(66);
        row->addWidget(checksum = new QComboBox);
        for (int i = 0; i < checksums->count(); ++i)
            checksum->addItem(checksums->itemText(i));
        checksum->setCurrentIndex(qBound(0, item.value("cs").toInt(), checksum->count() - 1));
        checksum->setFixedWidth(104);
        send = makeButton(row, "ms_send_one", "MsSendBtn");
        row->addWidget(remove = new QPushButton("✕"));
        remove->setObjectName("MsDelBtn");
        remove->setFixedWidth(28);
        remove->setAutoDefault(false);
    }

    /**
     * snapshot() - 从这一行提取独立的发送参数
     *
     * Return: 可直接持久化的命令字典，延时单位为毫秒。
     */
    QVariantMap snapshot() const
    {
        bool valid;
        const int ms = delay->text().toInt(&valid);
        return {{"name", name->text()}, {"data", data->text()}, {"delay", valid ? qMax(0, ms) : 1000},
                {"checked", checked->isChecked()}, {"hex", hex->isChecked()},
                {"nl", newline->currentIndex()}, {"cs", checksum->currentIndex()}};
    }
};
}

/**
 * saveGroups() - 保留编辑索引与主控发送组之间的区别，按原键保存
 */
void SendTools::saveGroups()
{
    saveList(settings_, "multi_send_groups", groups_);
    settings_.setValue("multi_send_group_idx", selected_);
}

/**
 * rebuildQuick() - 更新快捷按钮及所有标签共享的勾选循环序列
 */
void SendTools::rebuildQuick()
{
    refresh_->stop();
    const QSignalBlocker blocker(group_);
    group_->clear();
    for (int i = 0; i < groups_.size(); ++i)
        group_->addItem(groups_[i].value("name", QString("组%1").arg(i + 1)).toString(), i);
    group_->setCurrentIndex(selected_);
    while (auto *item = quick_->takeAt(0)) {
        if (item->widget()) {
            item->widget()->setEnabled(false);
            item->widget()->hide();
            item->widget()->deleteLater();
        }
        delete item;
    }
    sequence_.clear();
    const auto rows = groups_.at(selected_).value("items").toList();
    for (qsizetype source = 0; source < rows.size(); ++source) {
        const auto row = rows.at(source).toMap();
        const auto text = row.value("data").toString();
        if (text.trimmed().isEmpty())
            continue;
        if (row.value("checked").toBool())
            sequence_.append(row);
        auto label = row.value("name").toString().trimmed();
        if (label.isEmpty())
            label = text;
        if (label.size() > 16)
            label = label.left(15) + "…";
        auto *button = new QPushButton(label);
        button->setObjectName("MsQuickBtn");
        button->setToolTip(tipHtml(text.toHtmlEscaped()));
        quick_->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, source] {
            const auto latest = groups_.at(selected_).value("items").toList().value(source).toMap();
            if (!latest.value("data").toString().trimmed().isEmpty())
                sendRow(sessions_.currentIndex(), latest);
        });
    }
    quick_->addStretch(1);
    if (sequence_.isEmpty()) {
        for (auto &job : jobs_)
            job.cycle->stop();
        updateButtons();
    }
}

/**
 * openGroups() - 打开独立的分组和命令行编辑窗口
 */
void SendTools::openGroups()
{
    if (groupDialog_) {
        showDialog(groupDialog_, "multi_send_title");
        return;
    }
    auto *dialog = new QDialog(host_, Qt::Window);
    groupDialog_ = dialog;
    dialog->setObjectName("MultiSendDialog");
    dialog->setMinimumSize(900, 400);
    dialog->resize(1040, 480);
    auto *layout = new QHBoxLayout(dialog);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);
    auto *left = new QWidget;
    layout->addWidget(left);
    left->setFixedWidth(180);
    auto *column = new QVBoxLayout(left);
    column->setSpacing(6);
    auto *actions = new QHBoxLayout;
    actions->setSpacing(6);
    column->addLayout(actions);
    auto *add = makeButton(actions, "kw_new_group");
    auto *remove = makeButton(actions, "kw_del_group");
    groupList_ = new QListWidget;
    groupList_->setObjectName("KwGroupList");
    column->addWidget(groupList_, 1);
    auto *tip = textLabel("kw_group_tip", "MsHint");
    tip->setWordWrap(true);
    column->addWidget(tip);
    auto *right = new QVBoxLayout;
    right->setSpacing(10);
    layout->addLayout(right, 1);
    auto *header = new QHBoxLayout;
    header->setContentsMargins(8, 0, 8, 0);
    right->addLayout(header);
    header->addWidget(all_ = new IndicatorBox(trKey("ms_select_all")));
    all_->setProperty("ui_key", "ms_select_all");
    all_->setObjectName("MsSelectAll");
    all_->setTristate(true);
    header->addStretch();
    auto *snippets = makeButton(header, "ms_snip_btn");
    snippets->setMinimumHeight(28);
    snippets->setProperty("ui_tip", "ms_snip_btn_tip");
    snippets->setToolTip(trKey("ms_snip_btn_tip"));
    connect(snippets, &QPushButton::clicked, this, &SendTools::openSnippets);
    auto *scroll = new QScrollArea;
    scroll->setObjectName("MsScroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *list = new RowList;
    list->setObjectName("MsListHost");
    list->setAcceptDrops(true);
    list->changed = [this] {
        commitRows();
        rebuildQuick();
    };
    rows_ = new QVBoxLayout(list);
    rows_->setContentsMargins(0, 0, 0, 0);
    rows_->setSpacing(6);
    rows_->addStretch();
    scroll->setWidget(list);
    list->setAutoFillBackground(false);
    scroll->viewport()->setAutoFillBackground(false);
    right->addWidget(scroll, 1);
    auto *more = makeButton(right, "ms_add");
    more->setMinimumHeight(32);
    auto *hint = textLabel("ms_hint", "MsHint");
    hint->setWordWrap(true);
    right->addWidget(hint);
    auto populate = [this, remove](int index) {
        remove->setEnabled(groups_.size() > 1);
        const QSignalBlocker guard(groupList_);
        groupList_->clear();
        for (const auto &group : std::as_const(groups_)) {
            auto *item = new QListWidgetItem(group.value("name").toString(), groupList_);
            item->setFlags(item->flags() | Qt::ItemIsEditable);
        }
        groupList_->setCurrentRow(index);
        loadRows();
    };
    connect(groupList_, &QListWidget::currentRowChanged, this, &SendTools::loadRows);
    connect(groupList_, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
        const int index = groupList_->row(item);
        if (index < 0)
            return;
        const QSignalBlocker guard(groupList_);
        auto text = item->text().trimmed();
        if (text.isEmpty())
            text = groups_.at(index).value("name").toString();
        groups_[index]["name"] = text;
        item->setText(text);
        saveGroups();
        rebuildQuick();
    });
    connect(add, &QPushButton::clicked, this, [this, populate] {
        const auto base = trKey("kw_new_group_default");
        auto name = base;
        int n = 1;
        while (!groupList_->findItems(name, Qt::MatchExactly).isEmpty())
            name = base + QString::number(++n);
        groups_.append(QVariantMap{{"name", name}, {"items", QVariantList{}}});
        saveGroups();
        rebuildQuick();
        populate(int(groups_.size()) - 1);
        groupList_->editItem(groupList_->currentItem());
    });
    connect(remove, &QPushButton::clicked, this, [this, populate] {
        const int index = groupList_->currentRow();
        if (groups_.size() < 2 || index < 0)
            return emit notice(trKey("kw_group_min"));
        groups_.removeAt(index);
        if (index < selected_ || selected_ >= groups_.size())
            --selected_;
        saveGroups();
        rebuildQuick();
        populate(qMin(index, int(groups_.size()) - 1));
    });
    connect(more, &QPushButton::clicked, this, [this] {
        addRow({});
        commitRows();
    });
    connect(all_, &QCheckBox::clicked, this, [this](bool checked) {
        for (int i = 0; i < rows_->count() - 1; ++i) {
            auto *row = static_cast<CommandRow *>(rows_->itemAt(i)->widget());
            const QSignalBlocker guard(row->checked);
            row->checked->setChecked(checked);
        }
        commitRows();
    });
    connect(dialog, &QDialog::finished, this, [this] {
        if (refresh_->isActive())
            rebuildQuick();
    });
    populate(selected_);
    showDialog(dialog, "multi_send_title");
}

/**
 * loadRows() - 从正在编辑的分组恢复所有行，空分组留一个空白输入
 */
void SendTools::loadRows()
{
    while (rows_->count() > 1) {
        auto *item = rows_->takeAt(0);
        auto *widget = item->widget();
        widget->hide();
        widget->deleteLater();
        delete item;
    }
    const auto items = groups_.value(groupList_->currentRow()).value("items").toList();
    if (items.isEmpty())
        addRow({});
    for (const auto &value : items)
        addRow(value.toMap());
    checkAll();
}

/**
 * addRow() - 接入每条独立发送参数及列宽同步
 * @row: 待编辑的发送条目，新增行时允许为空
 */
void SendTools::addRow(const QVariantMap &row)
{
    auto *item = new CommandRow(row, side_->cb_checksum, settings_.value("multi_send_split").toString());
    rows_->insertWidget(rows_->count() - 1, item);
    for (auto *edit : {item->data, item->name, item->delay})
        connect(edit, &QLineEdit::textChanged, this, &SendTools::commitRows);
    for (auto *flag : {item->checked, item->hex})
        connect(flag, &QCheckBox::toggled, this, &SendTools::commitRows);
    for (auto *combo : {item->newline, item->checksum})
        connect(combo, &QComboBox::currentIndexChanged, this, &SendTools::commitRows);
    connect(item->send, &QPushButton::clicked, this, [this, item] {
        sendRow(sessions_.currentIndex(), item->snapshot());
    });
    connect(item->remove, &QPushButton::clicked, this, [this, item] {
        rows_->removeWidget(item);
        item->hide();
        item->deleteLater();
        commitRows();
        rebuildQuick();
    });
    connect(item->split, &QSplitter::splitterMoved, this, [this, item] {
        const auto sizes = item->split->sizes();
        if (sizes.size() != 2)
            return;
        settings_.setValue("multi_send_split", QString("%1,%2").arg(sizes.at(0)).arg(sizes.at(1)));
        for (int i = 0; i < rows_->count() - 1; ++i) {
            auto *other = static_cast<CommandRow *>(rows_->itemAt(i)->widget());
            if (item != other)
                other->split->setSizes(sizes);
        }
    });
}

/**
 * checkAll() - 从全部勾选状态更新三态总开关
 */
void SendTools::checkAll()
{
    int checked = 0;
    const int total = rows_->count() - 1;
    for (int i = 0; i < total; ++i)
        checked += static_cast<CommandRow *>(rows_->itemAt(i)->widget())->checked->isChecked();
    const QSignalBlocker guard(all_);
    all_->setCheckState(!checked ? Qt::Unchecked : checked == total ? Qt::Checked : Qt::PartiallyChecked);
}

/**
 * commitRows() - 更新当前编辑组，连续输入时合并快捷按钮的重建
 */
void SendTools::commitRows()
{
    const int index = groupList_->currentRow();
    if (index < 0 || index >= groups_.size())
        return;
    QVariantList entries;
    for (int i = 0; i < rows_->count() - 1; ++i)
        entries.append(static_cast<CommandRow *>(rows_->itemAt(i)->widget())->snapshot());
    groups_[index]["items"] = entries;
    checkAll();
    saveGroups();
    refresh_->start(300);
}

void SendTools::refresh()
{
    updateButtons();
    if (historyDialog_) {
        styleDialog(historyDialog_, "send_hist_title");
        historyDialog_->findChild<QLineEdit *>("SnipSearch")->setPlaceholderText(trKey("send_hist_search_ph"));
        refreshHistory();
    }
    if (snippetDialog_) {
        styleDialog(snippetDialog_, "snip_title");
        snippetDialog_->findChild<QLineEdit *>("SnipSearch")->setPlaceholderText(trKey("snip_search_ph"));
    }
    if (groupDialog_) {
        styleDialog(groupDialog_, "multi_send_title");
        for (int i = 0; i < rows_->count() - 1; ++i) {
            auto *item = static_cast<CommandRow *>(rows_->itemAt(i)->widget());
            item->name->setPlaceholderText(trKey("ms_name_ph"));
            item->data->setPlaceholderText(trKey("ms_placeholder"));
            item->delay->setToolTip(trKey("ms_delay_tip"));
            item->newline->setItemText(0, trKey("ms_nl_none"));
            for (int n = 0; n < item->checksum->count(); ++n)
                item->checksum->setItemText(n, side_->cb_checksum->itemText(n));
        }
    }
}
