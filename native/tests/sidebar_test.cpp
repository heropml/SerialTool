/*
 * sidebar_test.cpp - 在隔离配置下验证 M3 连接表单、目标选择和预设管理。
 *
 * 禁用系统串口枚举，只操作控件和模拟状态，不请求打开连接。
 */
#include "ui/appearance.h"
#include "ui/connection_presets.h"
#include "ui/resources.h"
#include "ui/sidebar.h"

#include <QCheckBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

namespace {

/**
 * action() - 按稳定的翻译键定位管理器内操作按钮
 * @manager: 预设管理窗口，调用期间有效
 * @key: 不随语言变化的预设动作键
 *
 * Return: 由管理窗口持有的按钮，缺失时返回空指针。
 */
QPushButton *action(ConnectionPresets *manager, const QString &key)
{
    for (auto *button : manager->findChildren<QPushButton *>())
        if (button->property("presetKey").toString() == key)
            return button;
    return nullptr;
}

/**
 * seed() - 提供顺序、名称与最近使用时间不同的旧版配置
 * @settings: 测试持有的临时配置文件
 */
void seed(QSettings &settings)
{
    const QJsonArray entries{
        QJsonObject{{"id", "s"}, {"name", "alpha"}, {"net_proto", "Serial"},
                    {"ser_port", "loop://"}, {"ser_baud", "230400"}},
        QJsonObject{{"id", "u"}, {"name", "beta"}, {"net_proto", "UDP"},
                    {"net_remote_ip", "192.0.2.4"}, {"net_remote_port", "3000"},
                    {"net_use_remote", "off"}, {"last_used", 123.0}},
        QJsonObject{{"id", "t"}, {"name", "gamma"}, {"net_proto", "TCP Client"},
                    {"net_remote_ip", "127.0.0.1"}, {"net_remote_port", "8080"}}
    };
    settings.setValue("connection_presets", QString::fromUtf8(QJsonDocument(entries).toJson()));
}

/**
 * selectPreset() - 模拟从快速选择框主动选取预设
 * @combo: 由侧栏持有的快速选择框
 * @id: 稳定的预设标识，允许列表最近使用顺序改变
 */
void selectPreset(QComboBox *combo, const QString &id)
{
    const int index = combo->findData(id);
    QVERIFY(index > 0);
    combo->setCurrentIndex(index);
    emit combo->activated(index);
}

}

class SidebarTest final : public QObject {
    Q_OBJECT

private slots:
    /**
     * initTestCase() - 使用与主程序相同的字体和主题，禁止扫描物理设备
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qApp->setStyle("Fusion");
        qApp->setFont(uiFont(10));
        setUiLanguage("zh");
    }

    /**
     * datagramsAndTargets() - 隔离 UDP 动态对端和固定地址，验证 TCP 客户端变更
     */
    void datagramsAndTargets()
    {
        SideBar side;
        QSignalSpy edits(&side, &SideBar::fieldsEdited);
        QSignalSpy targets(&side, &SideBar::targetChanged);
        auto *ip = side.findChild<QLineEdit *>("ed_remote_ip");
        auto *port = side.findChild<QLineEdit *>("ed_remote_port");
        auto *toggle = side.findChild<QAbstractButton *>("sw_udp_remote");
        auto *peer = side.findChild<QComboBox *>("cb_target");
        auto *row = side.findChild<QWidget *>("row_target_client");
        QVERIFY(ip && port && toggle && peer && row);

        side.setFields({{"net_proto", "UDP"}, {"net_remote_ip", "192.0.2.4"},
                        {"net_remote_port", "3000"}, {"net_use_remote", "false"}});
        QVERIFY(!ip->isEnabled());
        side.setLinkState("open");
        side.setPeers({"127.0.0.1:1001"}, {});
        QCOMPARE(ip->text(), QString("127.0.0.1"));
        QCOMPARE(port->text(), QString("1001"));
        side.setPeers({"127.0.0.1:1002"}, {});
        QCOMPARE(port->text(), QString("1002"));
        QCOMPARE(side.fields().value("net_remote_ip").toString(), QString("192.0.2.4"));
        QCOMPARE(side.fields().value("net_remote_port").toString(), QString("3000"));
        QCOMPARE(edits.count(), 0);
        QVERIFY(!toggle->isEnabled());
        side.setLinkState("closed");
        QCOMPARE(ip->text(), QString("192.0.2.4"));
        toggle->click();
        QVERIFY(ip->isEnabled());
        QCOMPARE(edits.count(), 1);
        side.setLinkState("open");
        side.setPeers({"127.0.0.1:2001"}, {});
        QCOMPARE(ip->text(), QString("192.0.2.4"));
        QCOMPARE(port->text(), QString("3000"));

        side.setLinkState("closed");
        side.setFields({{"net_proto", "TCP Server"}});
        QVERIFY(row->isHidden());
        side.setLinkState("open");
        side.setPeers({}, {});
        QVERIFY(row->isHidden());
        const QString first = "127.0.0.1:5001";
        const QString second = "127.0.0.1:5002";
        side.setPeers({first, second}, second);
        QCOMPARE(targets.count(), 0);
        QCOMPARE(peer->count(), 3);
        QCOMPARE(peer->currentData().toString(), second);
        QVERIFY(!row->isHidden());
        peer->setCurrentIndex(1);
        QCOMPARE(targets.count(), 1);
        QCOMPARE(targets.first().first().toString(), first);
        side.setPeers({second}, first);
        QCOMPARE(peer->currentIndex(), 0);
        QVERIFY(peer->currentData().toString().isEmpty());
        QCOMPARE(targets.count(), 1);
        side.setPeers({}, {}, true);
        QVERIFY(!row->isHidden());
        QCOMPARE(peer->count(), 1);
        side.setLinkState("closed");
        QVERIFY(row->isHidden());
        QCOMPARE(edits.count(), 1);
    }

    /**
     * serialControls() - 验证在线改参时机、RTS 硬件流控互斥和静默恢复
     */
    void serialControls()
    {
        SideBar side;
        QSignalSpy edits(&side, &SideBar::fieldsEdited);
        QSignalSpy controls(&side, &SideBar::serialControl);
        auto *baud = side.findChild<QComboBox *>("cb_baud");
        auto *port = side.findChild<QComboBox *>("cb_port");
        auto *flow = side.findChild<QComboBox *>("cb_flow");
        auto *rts = side.findChild<QAbstractButton *>("sw_rts");
        auto *box = side.findChild<QWidget *>("box_ctrl");
        QVERIFY(baud && port && flow && rts && box);
        side.setFields({{"net_proto", "Serial"}, {"ser_port", "loop://"}, {"ser_baud", "230400"}});
        QCOMPARE(port->currentData().toString(), QString("loop://"));
        QCOMPARE(baud->currentText(), QString("230400"));
        QVERIFY(box->isHidden());
        side.setLinkState("opening");
        QVERIFY(!port->isEnabled() && !baud->isEnabled());
        side.setLinkState("open");
        QVERIFY(!side.cb_proto->isEnabled() && !port->isEnabled());
        QVERIFY(baud->isEnabled() && !box->isHidden());
        baud->setCurrentText("123");
        baud->setCurrentText("123456");
        QCOMPARE(edits.count(), 0);
        emit baud->lineEdit()->editingFinished();
        QCOMPARE(edits.count(), 1);
        QCOMPARE(side.fields().value("ser_baud").toString(), QString("123456"));
        rts->click();
        QCOMPARE(controls.count(), 1);
        QCOMPARE(controls.first().first().toString(), QString("rts"));
        QVERIFY(!controls.first().last().toBool());
        flow->setCurrentText("RTS/CTS");
        QVERIFY(!rts->isEnabled());
        side.setFields({{"net_proto", "Serial"}, {"ser_flow", "None"}, {"serial_rts", true},
                        {"ser_port", ""}, {"ser_baud", "115200"}});
        QVERIFY(rts->isEnabled() && rts->isChecked());
        QVERIFY(port->currentData().toString().isEmpty());
        QCOMPARE(edits.count(), 1);
        QCOMPARE(controls.count(), 1);
        side.setLinkState("closed");
        QVERIFY(box->isHidden() && port->isEnabled());
    }

    /**
     * presetProtection() - 核对最近使用排序、连接期间拒绝切换及断开后恢复
     */
    void presetProtection()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        QSettings settings(tmp.filePath("settings.ini"), QSettings::IniFormat);
        seed(settings);
        SideBar side;
        side.initPresets(settings);
        auto *combo = side.findChild<QComboBox *>("cb_conn_preset");
        QVERIFY(combo);
        QSignalSpy edits(&side, &SideBar::fieldsEdited);
        QSignalSpy notices(&side, &SideBar::notice);
        QCOMPARE(combo->count(), 4);
        QCOMPARE(combo->itemData(1).toString(), QString("u"));
        QCOMPARE(combo->itemData(2).toString(), QString("s"));
        selectPreset(combo, "t");
        QCOMPARE(combo->itemData(1).toString(), QString("t"));
        QCOMPARE(edits.count(), 1);
        const auto snapshot = side.fields();
        const auto json = settings.value("connection_presets");
        for (const QString &state : {"opening", "open", "retrying"}) {
            side.setLinkState(state);
            selectPreset(combo, "u");
            QCOMPARE(combo->currentIndex(), 0);
            QCOMPARE(side.fields(), snapshot);
            QCOMPARE(edits.count(), 1);
            QCOMPARE(settings.value("connection_presets"), json);
            QCOMPARE(notices.last().first().toString(), trKey("cpreset_need_close"));
        }
        side.setLinkState("closed");
        selectPreset(combo, "s");
        QCOMPARE(edits.count(), 2);
        QCOMPARE(side.fields().value("ser_baud").toString(), QString("230400"));
        QCOMPARE(side.fields().value("ser_port").toString(), QString("loop://"));
        QCOMPARE(combo->currentData().toString(), QString("s"));
    }

    /**
     * presetEditor() - 验证筛选后编辑、复制、覆盖、应用、删除及重启恢复
     */
    void presetEditor()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto path = tmp.filePath("settings.ini");
        QString copyId;
        {
            QSettings settings(path, QSettings::IniFormat);
            seed(settings);
            SideBar side;
            side.initPresets(settings);
            auto *manager = side.findChild<ConnectionPresets *>();
            QVERIFY(manager);
            auto *name = manager->findChild<QLineEdit *>("SnipName");
            auto *search = manager->findChild<QLineEdit *>("SnipSearch");
            auto *note = manager->findChild<QPlainTextEdit *>("SnipBody");
            auto *reconnect = manager->findChild<QCheckBox *>("SnipHex");
            auto *list = manager->findChild<QListWidget *>("SnipList");
            auto *combo = side.findChild<QComboBox *>("cb_conn_preset");
            auto *copy = action(manager, "cpreset_copy");
            auto *update = action(manager, "cpreset_update_fields");
            auto *apply = action(manager, "cpreset_apply");
            auto *remove = action(manager, "cpreset_del");
            QVERIFY(name && search && note && reconnect && list && combo && copy && update && apply && remove);
            search->setText("192.0.2.4");
            QCOMPARE(list->count(), 1);
            name->setText("设备乙");
            note->setPlainText("登记备注");
            search->clear();
            QCOMPARE(list->count(), 3);
            QCOMPARE(name->text(), QString("设备乙"));
            copy->click();
            QCOMPARE(list->count(), 4);
            copyId = list->currentItem()->data(Qt::UserRole).toString();
            QVERIFY(!copyId.isEmpty() && copyId != "u");
            name->setText("设备副本");
            reconnect->setChecked(false);
            side.setFields({{"net_proto", "TCP Server"}, {"net_local_port", "4321"}});
            update->click();
            side.setFields({{"net_proto", "UDP"}});
            apply->click();
            QCOMPARE(combo->currentData().toString(), copyId);
            QCOMPARE(side.fields().value("net_proto").toString(), QString("TCP Server"));
            QCOMPARE(side.fields().value("net_local_port").toString(), QString("4321"));
            QVERIFY(!side.fields().value("auto_reconnect").toBool());
            QCOMPARE(note->toPlainText(), QString("登记备注"));
            search->setText("alpha");
            QCOMPARE(list->count(), 1);
            QTimer::singleShot(0, manager, [] {
                if (auto *dialog = qobject_cast<QDialog *>(qApp->activeModalWidget()))
                    dialog->accept();
            });
            remove->click();
            QCOMPARE(combo->count(), 4);
            QCOMPARE(combo->findData("s"), -1);
        }
        QSettings restored(path, QSettings::IniFormat);
        SideBar next;
        next.initPresets(restored);
        auto *combo = next.findChild<QComboBox *>("cb_conn_preset");
        QVERIFY(combo);
        QCOMPARE(combo->itemData(1).toString(), copyId);
        selectPreset(combo, "u");
        QCOMPARE(next.fields().value("net_proto").toString(), QString("UDP"));
        QCOMPARE(next.fields().value("net_remote_ip").toString(), QString("192.0.2.4"));
        QVERIFY(combo->currentText().startsWith("设备乙 - UDP"));
    }
};

QTEST_MAIN(SidebarTest)
#include "sidebar_test.moc"
