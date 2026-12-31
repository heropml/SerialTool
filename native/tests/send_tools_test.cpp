/*
 * send_tools_test.cpp - 在临时配置和离线 Virtual 会话验证发送命令、定时器及工具窗口。
 *
 * 禁用设备发现，不打开串口或网络端点。
 */
#include "ui/send_tools.h"
#include "ui/periodic_timer.h"
#include "ui/controls.h"
#include "ui/sidebar.h"
#include "session/session_store.h"
#include <QCheckBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QtTest>

namespace {
class Fixture final : public QWidget {
public:
    QTemporaryDir folder;
    QSettings settings{folder.filePath("test.ini"), QSettings::IniFormat};
    SessionStore store;
    SideBar side;
    QTextEdit input;
    SendTools *tools;
    QPushButton *cycle;

    /**
     * Fixture() - 使用与主窗同序的控件，预置旧版平铺多条配置
     */
    Fixture()
    {
        setAttribute(Qt::WA_DontShowOnScreen);
        settings.setValue("multi_send_items", R"([{"name":"old","data":"41 {count}","hex":true,
                           "checked":true,"delay":20,"cs":0,"nl":2}])");
        auto *root = new QVBoxLayout(this);
        auto *multi = new QHBoxLayout;
        auto *actions = new QHBoxLayout;
        root->addLayout(multi);
        root->addLayout(actions);
        multi->addWidget(command("multi_send"));
        multi->addWidget(cycle = command("ms_cycle"));
        multi->addWidget(new QComboBox);
        multi->addWidget(new QWidget);
        actions->addWidget(command("snip_title"));
        actions->addWidget(command("send_hist_btn"));
        tools = new SendTools(store, settings, &side, &input, multi, actions, this);
        connect(&store, &SessionStore::changed, tools, &SendTools::sync);
        store.openVirtual(false);
        qApp->installEventFilter(this);
    }

    /**
     * eventFilter() - 工具窗口排版和绘制仍使用当前平台，避免抢占桌面
     * @obj: Qt 正在处理的对象
     * @event: 待处理的事件
     *
     * Return: 始终放行事件。
     */
    bool eventFilter(QObject *obj, QEvent *event) override
    {
        if (event->type() == QEvent::Polish) {
            if (auto *dialog = qobject_cast<QDialog *>(obj))
                dialog->setAttribute(Qt::WA_DontShowOnScreen);
        }
        return false;
    }

    /**
     * click() - 通过翻译键点击发送动作
     * @key: 原版按钮键名
     */
    void click(const QString &key)
    {
        for (auto *button : findChildren<QPushButton *>()) {
            if (button->property("ui_key") == key) {
                button->click();
                return;
            }
        }
        QFAIL(qPrintable(key));
    }
};
}

class SendToolsTest final : public QObject {
    Q_OBJECT

private slots:
    /**
     * initTestCase() - 初始化离线环境
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
    }

    /**
     * periodicClock() - 重新启动、回调停止和跨时钟后端切换不能多发
     */
    void periodicClock()
    {
        PeriodicTimer clock;
        int count = 0;
        connect(&clock, &PeriodicTimer::timeout, this, [&] {
            if (++count == 1)
                clock.start(120);
            else
                clock.stop();
        });
        clock.start(10);
        QVERIFY(clock.isActive());
        QTRY_COMPARE(count, 2);
        QVERIFY(!clock.isActive());
        clock.start(10);
        QTRY_COMPARE(count, 3);
        clock.start(10);
        clock.stop();
        QTest::qWait(70);
        QCOMPARE(count, 3);
        QVERIFY(!clock.highResolution());
    }

    /**
     * program() - 命令大小写、转义、前缀、边界及错误原子性
     */
    void program()
    {
        QList<SendStep> steps;
        QVERIFY(SendPlan::compile(R"(a\!(repeat 2)\!(HEX)ff\!(Wait0)\!(text)b)", steps).isEmpty());
        QCOMPARE(steps.size(), 7);
        QCOMPARE(steps[0].mode, -1);
        QCOMPARE(steps[1].mode, 1);
        QCOMPARE(steps[5].delay, 0);
        QCOMPARE(steps[6].text, QString("b"));
        QVERIFY(SendPlan::compile(R"(\\!(Wait5))", steps).isEmpty());
        QCOMPARE(steps[0].text, QString("\\!(Wait5)"));
        QVERIFY(SendPlan::compile(R"(\!(Repeat10000)A\!(Delay86400000))", steps).isEmpty());
        QCOMPARE(steps.size(), 20000);
        for (const QString &source : {"x\\!(bad)", "a\\!(wait)", "a\\!(hex2)", "a\\!(Delay86400001)",
                                      "a\\!(Repeat0)b", "\\!(Repeat10001)a", "\\!(Wait1)", "a\\!(Repeat1)",
                                      "a\\!(Repeat10000)x\\!(Wait1)", "\\!(repeat2)\\!(repeat3)X",
                                      "a\\!(broken", "b\\!(Delay99999999999999999)"}) {
            QVERIFY2(!SendPlan::compile(source, steps).isEmpty(), qPrintable(source));
            QVERIFY(steps.isEmpty());
        }
        quint8 count = 255;
        QCOMPARE(SendPlan::expand("{count} {count}", true, count), QString("00 00"));
        QCOMPARE(count, quint8(0));
        QCOMPARE(SendPlan::expand("{ts}", true, count).size(), 11);
        QCOMPARE(SendPlan::expand("{rand0}{rand}{rand999}", false, count).size(), 258);
    }

    /**
     * sendAndCancel() - 失败回滚计数，切页仍使用原会话，关闭后丢弃尾段
     */
    void sendAndCancel()
    {
        Fixture f;
        f.input.setPlainText("\\!(hex){count} XX\\!(wait1)41");
        f.tools->sendDraft();
        QCOMPARE(f.store.current().txPackets, 0);
        QVERIFY(!f.tools->busy());
        f.input.setPlainText("\\!(Repeat2)\\!(hex){count}\\!(Delay20)\\!(text)ok");
        f.tools->sendDraft();
        QCOMPARE(f.store.current().frames.last().data.toHex(), QByteArray("01"));
        QVERIFY(f.tools->busy());
        QCOMPARE(f.store.add(), 1);
        QVERIFY(f.store.openVirtual(false));
        QTRY_COMPARE(f.store.at(0).txPackets, 4);
        QCOMPARE(f.store.at(0).frames.last().data, QByteArray("ok"));
        QCOMPARE(f.store.at(0).otherPreferences.value("send_count").toInt(), 2);
        QCOMPARE(f.store.at(1).txPackets, 0);
        f.input.setPlainText("before\\!(wait40)never");
        f.tools->sendDraft();
        QCOMPARE(f.store.current().txPackets, 1);
        QVERIFY(f.store.closeVirtual());
        QVERIFY(f.store.openVirtual(false));
        QTest::qWait(75);
        QCOMPARE(f.store.current().txPackets, 1);
        QVERIFY(!f.tools->busy());
    }

    /**
     * periodicAndCycles() - 时间下限、失败停发、后台循环、组切换与持久化
     */
    void periodicAndCycles()
    {
        Fixture f;
        auto *ms = f.side.findChild<QLineEdit *>("ed_period_ms");
        auto *period = f.side.findChild<QAbstractButton *>("sw_period");
        QVERIFY(ms && period);
        ms->setText("9");
        period->setChecked(true);
        QVERIFY(!period->isChecked());
        ms->setText("15");
        f.input.setPlainText("x");
        period->setChecked(true);
        QTRY_VERIFY(f.store.current().txPackets > 0);
        f.side.sw_tx_hex->setChecked(true);
        QTRY_VERIFY(!period->isChecked());
        QVERIFY(!f.tools->busy());
        QVERIFY(!f.settings.contains("multi_send_items"));
        const auto before = f.store.current().txPackets;
        f.cycle->click();
        QCOMPARE(f.store.current().txPackets, before + 1);
        QCOMPARE(f.store.current().frames.last().data.toHex(), QByteArray("41010a"));
        QCOMPARE(f.store.add(), 1);
        f.store.openVirtual(false);
        QCOMPARE(ms->text(), QString("1000"));
        QTRY_VERIFY(f.store.at(0).txPackets >= before + 3);
        QCOMPARE(f.store.at(1).txPackets, 0);
        f.tools->stopAll();
        QVERIFY(f.store.select(0));
        QCOMPARE(ms->text(), QString("15"));
        QVERIFY(!f.tools->busy());
        const auto stopped = f.store.current().txPackets;
        QTest::qWait(60);
        QCOMPARE(f.store.current().txPackets, stopped);
        f.store.save(f.settings);
        SessionStore restored;
        QVERIFY(restored.restore(f.settings));
        QCOMPARE(restored.current().otherPreferences.value("period_ms").toString(), QString("15"));
        QVERIFY(!restored.current().open);
    }

    /**
     * historyChoices() - 空历史、无匹配和选中后删除均按实际源索引处理
     */
    void historyChoices()
    {
        Fixture f;
        f.input.setPlainText("keep draft");
        f.click("send_hist_btn");
        auto exercise = [&](bool empty) {
            auto *dialog = f.findChild<QDialog *>("SendHistoryDialog");
            QVERIFY(dialog);
            auto *query = dialog->findChild<QLineEdit *>("SnipSearch");
            auto *list = dialog->findChild<QListWidget *>("SnipList");
            QPushButton *fill = nullptr;
            QPushButton *remove = nullptr;
            for (auto *button : dialog->findChildren<QPushButton *>()) {
                if (button->property("ui_key") == "send_hist_fill")
                    fill = button;
                if (button->property("ui_key") == "send_hist_del")
                    remove = button;
            }
            QVERIFY(query && list && fill && remove);
            QCOMPARE(list->count(), empty ? 0 : 3);
            if (!empty)
                query->setText("missing");
            QVERIFY(fill->isEnabled() && !remove->isEnabled());
            QTest::mouseClick(fill, Qt::LeftButton);
            QCOMPARE(f.input.toPlainText(), QString("keep draft"));
            if (empty)
                return;
            query->setText("ABC");
            QCOMPARE(list->count(), 2);
            list->setCurrentRow(1);
            fill->click();
            QCOMPARE(f.input.toPlainText(), QString("abc first"));
            remove->click();
            QCOMPARE(list->count(), 1);
            QCOMPARE(f.tools->historySnapshot(), QString(R"(["skip","ABC last"])"));
            remove->click();
            QVERIFY(fill->isEnabled() && !remove->isEnabled());
            fill->click();
            QCOMPARE(f.input.toPlainText(), QString("abc first"));
            QCOMPARE(f.tools->historySnapshot(), QString(R"(["skip"])"));
        };
        exercise(true);
        f.settings.setValue("send_history", R"(["abc first","skip","ABC last"])");
        f.tools->reload();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        f.click("send_hist_btn");
        exercise(false);
        QCOMPARE(f.store.current().txPackets, quint64(0));
    }

    /**
     * cycleSelection() - 首次发送后增加勾选行，按累计成功条数选择下一条
     */
    void cycleSelection()
    {
        Fixture f;
        f.settings.setValue("multi_send_groups", R"([{"name":"test","items":[
            {"data":"41","checked":true,"hex":true,"delay":150},
            {"data":"42","checked":false,"hex":true,"delay":150}]}])");
        f.tools->reload();
        f.click("multi_send");
        const auto rows = f.findChildren<QWidget *>("MsRow");
        QCOMPARE(rows.size(), 2);
        auto *second = rows.last()->findChild<QCheckBox *>();
        QVERIFY(second && !second->isChecked());
        f.cycle->click();
        QCOMPARE(f.store.current().txPackets, 1u);
        second->click();
        QTRY_VERIFY(f.store.current().txPackets >= 2);
        f.cycle->click();
        QCOMPARE(f.store.current().frames.at(0).data, QByteArray("A"));
        QCOMPARE(f.store.current().frames.at(1).data, QByteArray("B"));
    }

    /**
     * pendingCycle() - 编辑后立即快捷发送、启动和停止循环，验证回环字节及恢复
     */
    void pendingCycle()
    {
        Fixture f;
        f.click("multi_send");
        auto *data = f.findChild<QLineEdit *>("MsData");
        auto *quick = f.findChild<QPushButton *>("MsQuickBtn");
        auto *all = f.findChild<QCheckBox *>("MsSelectAll");
        QVERIFY(data && quick && all);
        data->setText("42");
        quick->click();
        QCOMPARE(f.store.current().txPackets, quint64(1));
        QCOMPARE(f.store.current().frames.last().data, QByteArray("B\n"));
        data->setText("43");
        f.cycle->click();
        QCOMPARE(f.store.current().frames.last().data, QByteArray("C\n"));
        data->setText("44");
        QTRY_VERIFY(f.store.current().txPackets >= 3);
        QCOMPARE(f.store.current().frames.last().data, QByteArray("D\n"));
        all->click();
        const auto before = f.store.current().txPackets;
        QTRY_VERIFY(!f.tools->busy());
        QCOMPARE(f.store.current().txPackets, before);
        f.tools->reload();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        f.cycle->click();
        QCOMPARE(f.store.current().txPackets, before);
        f.click("multi_send");
        QCOMPARE(f.findChild<QLineEdit *>("MsData")->text(), QString("44"));
        QCOMPARE(f.findChild<QCheckBox *>("MsSelectAll")->checkState(), Qt::Unchecked);
    }

    /**
     * groupButtons() - 最后一组不可删，新增和删除后同步两处列表及按钮
     */
    void groupButtons()
    {
        Fixture f;
        f.click("multi_send");
        auto *dialog = f.findChild<QDialog *>("MultiSendDialog");
        QVERIFY(dialog);
        auto *list = dialog->findChild<QListWidget *>("KwGroupList");
        auto *groups = f.findChild<QComboBox *>("cb_ms_group");
        QPushButton *remove = nullptr;
        for (auto *b : dialog->findChildren<QPushButton *>())
            if (b->property("ui_key") == "kw_del_group")
                remove = b;
        QVERIFY(remove && list && groups);
        QCOMPARE(list->count(), 1);
        QVERIFY(!remove->isEnabled());
        f.click("kw_new_group");
        QCOMPARE(list->count(), 2);
        QCOMPARE(groups->count(), 2);
        QVERIFY(remove->isEnabled());
        remove->click();
        QCOMPARE(groups->count(), 1);
        QCOMPARE(list->count(), 1);
        QVERIFY(!remove->isEnabled());
        dialog->close();
        f.click("multi_send");
        QVERIFY(!remove->isEnabled());
    }

    /**
     * editors() - 模板过滤编辑、历史去重、草稿恢复和多条快捷按钮同步
     */
    void editors()
    {
        Fixture f;
        f.click("snip_title");
        auto *dialog = f.findChild<QDialog *>("SnippetsDialog");
        QVERIFY(dialog);
        auto *query = dialog->findChild<QLineEdit *>("SnipSearch");
        auto *list = dialog->findChild<QListWidget *>();
        auto *body = dialog->findChild<QPlainTextEdit *>("SnipBody");
        QVERIFY(query && list && body);
        query->setText("AA 55");
        QCOMPARE(list->count(), 1);
        body->setPlainText("ab 03");
        f.click("snip_send");
        QCOMPARE(f.store.current().frames.last().data.toHex(), QByteArray("ab03"));
        f.tools->sendDraft();
        f.input.setPlainText("draft");
        QVERIFY(f.tools->history(-1));
        QCOMPARE(f.input.toPlainText(), QString("ab 03"));
        QVERIFY(f.tools->history(1));
        QCOMPARE(f.input.toPlainText(), QString("draft"));
        f.click("send_hist_btn");
        auto *picker = f.findChild<QDialog *>("SendHistoryDialog");
        QVERIFY(picker);
        QCOMPARE(picker->findChild<QListWidget *>()->count(), 1);
        f.click("send_hist_del");
        QVERIFY(!f.tools->history(-1));
        f.click("multi_send");
        auto *groups = f.findChild<QDialog *>("MultiSendDialog");
        QVERIFY(groups);
        auto *name = groups->findChild<QLineEdit *>("MsName");
        QVERIFY(name);
        name->setText("new quick");
        groups->close();
        QTRY_COMPARE(f.findChildren<QPushButton *>("MsQuickBtn").size(), 1);
        auto *button = f.findChild<QPushButton *>("MsQuickBtn");
        QCOMPARE(button->text(), QString("new quick"));
        button->click();
        QCOMPARE(f.store.current().frames.last().data.toHex(), QByteArray("41010a"));
        f.tools->refresh();
        f.cycle->click();
        QVERIFY(f.tools->busy());
        const auto sent = f.store.current().txPackets;
        f.settings.setValue("multi_send_groups", R"([{"name":"new","items":[]}])");
        f.settings.setValue("send_history", R"(["restored"])");
        f.tools->reload();
        QVERIFY(!f.tools->busy());
        QTest::qWait(60);
        QCOMPARE(f.store.current().txPackets, sent);
        QCOMPARE(f.findChild<QComboBox *>("cb_ms_group")->currentText(), QString("new"));
        QVERIFY(f.tools->history(-1));
        QCOMPARE(f.input.toPlainText(), QString("restored"));
    }
};

QTEST_MAIN(SendToolsTest)
#include "send_tools_test.moc"
