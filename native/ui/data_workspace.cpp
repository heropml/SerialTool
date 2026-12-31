/*
 * data_workspace.cpp - 将终端、设备样本和离线回放连接到各数据视图。
 * 在 GUI 线程按会话标识路由，回放样本不写回采集源。
 */
#include "ui/main_window.h"
#include "ui/terminal_stamp.h"
#include "ui/record_tools.h"
#include "ui/plot_tools.h"
#include "ui/dashboard_tools.h"
#include "ui/structured_tools.h"
#include "ui/device_center.h"
#include "ui/modbus_tools.h"
#include "ui/frame_tools.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QStatusBar>
#include <QTextBlock>
#include <QTextEdit>

/**
 * initData() - 在连接原始流接收器后安装记录、分析和定位接口
 */
void MainWindow::initData()
{
    records_ = new RecordTools(this, settings_, sessions_);
    plot_ = new PlotTools(this, settings_, sessions_, frameTools_);
    dashboard_ = new DashboardTools(this, settings_, sessions_, frameTools_);
    structured_ = new StructuredTools(this, settings_, sessions_, frameTools_);
    devices_ = new DeviceCenter(this, settings_, sessions_, *engine_, *modbus_);
    connect(devices_, &DeviceCenter::definitionsSaved, this, &MainWindow::projectLabel);
    connect(modbus_, &ModbusTools::configurationSaved, this, &MainWindow::projectLabel);
    connect(devices_, &DeviceCenter::stateChanged, this, &MainWindow::updateBadges);
    connect(devices_, &DeviceCenter::linksChanged, this, [this](const QString &message) {
        projectLabel();
        statusBar()->showMessage(message, 3500);
    });
    connect(records_, &RecordTools::stateChanged, this, &MainWindow::updateBadges);
    connect(structured_, &StructuredTools::stateChanged, this, &MainWindow::updateBadges);
    connect(devices_, &DeviceCenter::measurements, structured_, &StructuredTools::samples);
    connect(devices_, &DeviceCenter::measurements, dashboard_, &DashboardTools::named);
    connect(devices_, &DeviceCenter::measurements, plot_, &PlotTools::deviceSamples);
    connect(frameTools_, &FrameTools::frameReady, structured_, [this](int index, const QByteArray &data, bool pending) {
        if (!pending)
            structured_->frame(sessions_.at(index).id, data);
    });
    connect(structured_, &StructuredTools::replayed, this, [this](const QString &id, QVariantMap values, qint64 stamp) {
        const auto tags = QJsonDocument::fromJson(settings_.value("device_plot_tags").toByteArray()).array();
        if (!tags.isEmpty())
            values.removeIf([&tags](auto it) { return !tags.contains(it.key()); });
        if (!values.isEmpty())
            plot_->samples(id, values, stamp);
    });
    connect(structured_, &StructuredTools::replayRow, dashboard_, &DashboardTools::replay);
    connect(records_, &RecordTools::jumpRequested, this, &MainWindow::jumpTo);
    connect(plot_, &PlotTools::jumpRequested, this, &MainWindow::jumpTo);
    const auto notice = [this](const QString &message, bool error) {
        statusBar()->showMessage(message, error ? 6500 : 3500);
    };
    connect(records_, &RecordTools::notice, this, notice);
    connect(plot_, &PlotTools::notice, this, notice);
    connect(structured_, &StructuredTools::message, this, notice);
}

/**
 * jumpTo() - 定位最接近墙钟时间的终端时间戳和结构化记录
 * @timeMs: Unix 纪元起的毫秒数
 */
void MainWindow::jumpTo(qint64 timeMs)
{
    flushFrames();
    structured_->jumpTo(timeMs);
    qint64 distance = std::numeric_limits<qint64>::max();
    QTextCursor best;
    for (auto block = output_->document()->begin(); block.isValid(); block = block.next()) {
        const auto *stamp = dynamic_cast<const TerminalStamp *>(block.userData());
        if (!stamp)
            continue;
        const auto delta = qAbs(stamp->timeMs - timeMs);
        if (delta < distance) {
            best = QTextCursor(block);
            distance = delta;
        }
    }
    if (!best.isNull()) {
        selectPage(0);
        best.select(QTextCursor::BlockUnderCursor);
        output_->setTextCursor(best);
        output_->ensureCursorVisible();
    }
}

/**
 * refreshData() - 同步当前语言和配色，保留图表数据
 */
void MainWindow::refreshData()
{
    if (!records_)
        return;
    records_->refresh();
    plot_->refresh();
    dashboard_->refresh();
    structured_->refresh();
    projectLabel();
}

/**
 * stopData() - 会话销毁前结束回放并刷新写入缓冲
 */
void MainWindow::stopData()
{
    records_->stopAll();
    structured_->stopAll();
    plot_->stopAll();
    dashboard_->stopAll();
}
