/*
 * session_test.cpp - 离线连接、标签隔离与旧格式配置回归
 *
 * 使用 Qt 核心事件循环与独立临时配置，不打开设备或实际用户文件。
 */
#include "session/session_store.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

class SessionTest final : public QObject {
    Q_OBJECT

private slots:
    /**
     * tabLifecycle() - 检查自动序号、重名、移除邻居和标签上限
     */
    void tabLifecycle()
    {
        SessionStore store;
        QCOMPARE(store.count(), 1);
        QVERIFY(!store.remove(0));
        QVERIFY(!store.select(-1));
        QVERIFY(!store.rename(1, "invalid"));
        const QString original = store.current().id;
        for (int i = 1; i < SessionStore::MaxSessions; ++i) {
            QCOMPARE(store.add(), i);
            QCOMPARE(store.currentIndex(), i);
            QCOMPARE(store.current().titleIndex, i + 1);
        }
        QCOMPARE(store.add(), -1);
        QVERIFY(!store.select(8));
        QVERIFY(!store.remove(-1));
        QVERIFY(store.rename(0, QString(42, QChar('a'))));
        QCOMPARE(store.at(0).customTitle.size(), 40);
        QVERIFY(store.rename(0, QStringLiteral("  设备甲  ")));
        QVERIFY(store.rename(1, QStringLiteral("设备甲")));
        QCOMPARE(store.at(0).customTitle, store.at(1).customTitle);
        QVERIFY(store.rename(1, "  "));
        QCOMPARE(store.at(1).titleIndex, 1);
        QVERIFY(store.select(2));
        const QString neighbor = store.at(3).id;
        QVERIFY(store.remove(2));
        QCOMPARE(store.current().id, neighbor);
        QCOMPARE(store.currentIndex(), 2);
        QVERIFY(store.remove(1));
        QCOMPARE(store.current().id, neighbor);
        QCOMPARE(store.currentIndex(), 1);
        QCOMPARE(store.at(0).id, original);
        QVERIFY(store.select(store.count() - 1));
        QVERIFY(store.remove(store.currentIndex()));
        QCOMPARE(store.currentIndex(), store.count() - 1);
    }

    /**
     * dualVirtual() - 在线切换标签并交错发送文本和带注释的 HEX
     */
    void dualVirtual()
    {
        SessionStore store;
        QSignalSpy events(&store, &SessionStore::traffic);
        QCOMPARE(store.sendText("closed"), QStringLiteral("net_not_open"));
        QVERIFY(store.openVirtual(true));
        store.current().draft = QStringLiteral("你好");
        const auto text = store.current().draft.toUtf8();
        QVERIFY(store.sendText(store.current().draft).isEmpty());
        QCOMPARE(events.size(), 1);
        QCOMPARE(store.current().rxBytes, 0u);
        QCOMPARE(store.add(), 1);
        QVERIFY(store.current().draft.isEmpty());
        QVERIFY(store.openVirtual(true));
        store.current().draft = "0xAA:00/* one\n two */-0XFF,01;02 // c\n F0 # end";
        store.current().display.insert("tx_hex", true);
        const auto bytes = QByteArray::fromHex("aa00ff0102f0");
        QVERIFY(store.sendText(store.current().draft).isEmpty());
        QCOMPARE(events.size(), 2);
        QVERIFY(store.select(0));
        QTRY_COMPARE(events.size(), 4);
        QCOMPARE(store.current().draft.toUtf8(), text);
        QVERIFY(!store.at(0).display.value("tx_hex").toBool());
        QCOMPARE(store.at(0).frames.at(1).data, text);
        QCOMPARE(store.at(1).frames.at(1).data, bytes);
        for (int i : {0, 1}) {
            const auto &session = store.at(i);
            QCOMPARE(session.frames.size(), 2);
            QVERIFY(session.frames.at(0).tx);
            QVERIFY(!session.frames.at(1).tx);
            QCOMPARE(session.frames.at(0).data, session.frames.at(1).data);
            QCOMPARE(session.txBytes, quint64(session.frames.at(0).data.size()));
            QCOMPARE(session.txBytes, session.rxBytes);
            QCOMPARE(session.rxPackets, 1u);
            QCOMPARE(session.txPackets, 1u);
        }
        store.clear();
        QVERIFY(store.current().frames.isEmpty());
        QCOMPARE(store.at(0).rxBytes, 0u);
        QCOMPARE(store.at(1).rxPackets, 1u);
        QCOMPARE(store.at(1).frames.size(), 2);
    }

    /**
     * replayReference() - 重放由 PyQt5 原版采集的双会话操作并逐块比对
     */
    void replayReference()
    {
        QFile file(QFINDTESTDATA("reference-v2.0.0.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto root = QJsonDocument::fromJson(file.readAll()).object();
        const auto scenario = root.value("dual_virtual").toObject();
        const auto steps = scenario.value("steps").toArray();
        const auto expected = scenario.value("sessions").toObject();
        QCOMPARE(expected.size(), 2);
        QVERIFY(!steps.isEmpty());

        SessionStore store;
        QMap<QString, int> tabs;
        for (const auto &entry : steps) {
            const auto step = entry.toObject();
            const auto op = step.value("op").toString();
            const auto id = step.value("id").toString();
            if (op == "open") {
                QVERIFY(!tabs.contains(id));
                if (!tabs.isEmpty())
                    QVERIFY(store.add() >= 0);
                tabs.insert(id, store.currentIndex());
                QVERIFY(store.openVirtual(step.value("loopback").toBool()));
                continue;
            }
            QVERIFY(tabs.contains(id));
            const auto previous = store.currentIndex();
            QVERIFY(store.select(tabs.value(id)));
            const auto received = store.current().rxPackets;
            if (op == "inject") {
                const auto data = QByteArray::fromHex(step.value("hex").toString().toLatin1());
                QCOMPARE(store.inject(data), data.size());
                QVERIFY(store.select(previous));
            } else {
                QVERIFY(op == "send_text" || op == "send_hex");
                store.current().display["tx_hex"] = op == "send_hex";
                store.current().draft = step.value("value").toString();
                QVERIFY(store.sendText(store.current().draft).isEmpty());
            }
            QCOMPARE(store.at(tabs.value(id)).rxPackets, received);
            QTRY_COMPARE(store.at(tabs.value(id)).rxPackets, received + 1);
        }
        QCOMPARE(store.currentIndex(), tabs.value("B"));
        for (const auto &name : expected.keys()) {
            const auto oracle = expected.value(name).toObject();
            const auto &session = store.at(tabs.value(name));
            QCOMPARE(session.draft, oracle.value("draft").toString());
            QCOMPARE(session.display.value("tx_hex").toBool(), oracle.value("tx_hex").toBool());
            QCOMPARE(session.txBytes, quint64(oracle.value("tx_bytes").toInteger()));
            QCOMPARE(session.rxBytes, quint64(oracle.value("rx_bytes").toInteger()));
            QJsonArray tx, rx;
            for (const auto &frame : session.frames)
                (frame.tx ? tx : rx).append(QString::fromLatin1(frame.data.toHex()));
            QCOMPARE(tx, oracle.value("tx").toArray());
            QCOMPARE(rx, oracle.value("rx").toArray());
        }
        const auto after = scenario.value("after_close_B").toObject();
        QVERIFY(store.remove(tabs.value("B")));
        QVERIFY(store.sendText(after.value("send_text").toString()).isEmpty());
        QTRY_COMPARE(store.current().rxBytes, quint64(after.value("rx_bytes").toInteger()));
        QCOMPARE(store.current().txBytes, quint64(after.value("tx_bytes").toInteger()));
        QCOMPARE(store.current().frames.last().data.toHex(), after.value("rx_last").toString().toLatin1());
    }

    /**
     * staleEvents() - 重连、删除前置标签和删后新建均不得串流
     */
    void staleEvents()
    {
        SessionStore store;
        QVERIFY(store.openVirtual(true));
        QVERIFY(store.sendText("before").isEmpty());
        QVERIFY(store.closeVirtual());
        QVERIFY(store.openVirtual(true));
        QVERIFY(store.sendText("after").isEmpty());
        QTRY_COMPARE(store.current().rxPackets, 1u);
        QCOMPARE(store.current().frames.last().data, QByteArray("after"));
        QVERIFY(store.sendText("discard").isEmpty());
        QCOMPARE(store.add(), 1);
        QVERIFY(store.openVirtual(true));
        QVERIFY(store.sendText("keep").isEmpty());
        QVERIFY(store.remove(0));
        QCOMPARE(store.add(), 1);
        QVERIFY(store.openVirtual(true));
        QTRY_COMPARE(store.at(0).rxPackets, 1u);
        QCOMPARE(store.at(0).frames.last().data, QByteArray("keep"));
        QVERIFY(store.at(1).frames.isEmpty());
        store.select(0);
        QVERIFY(store.sendText("again").isEmpty());
        QTRY_COMPARE(store.at(0).rxPackets, 2u);
    }

    /**
     * rejectInvalid() - 拒绝空输入、奇数位和损坏字符，禁止部分写入
     */
    void rejectInvalid()
    {
        SessionStore store;
        QVERIFY(store.openVirtual(false));
        store.current().display["tx_hex"] = true;
        QCOMPARE(store.sendText(""), QStringLiteral("empty"));
        QCOMPARE(store.sendText("/* hi */ // a\n # b"), QStringLiteral("empty"));
        QCOMPARE(store.sendText("0x0FF"), QStringLiteral("err_hex_odd"));
        QCOMPARE(store.sendText("ZZ,AA,Y"), QStringLiteral("err_hex_bad"));
        QCOMPARE(store.errorDetail(), QStringLiteral("'Y' 'Z'"));
        QCOMPARE(store.sendText("AA/*"), QStringLiteral("err_hex_bad"));
        QCOMPARE(store.current().txPackets, 0u);
        QVERIFY(store.current().frames.isEmpty());
        QVERIFY(store.sendText("00FF").isEmpty());
        QVERIFY(store.errorDetail().isEmpty());
        QCoreApplication::processEvents();
        QCOMPARE(store.current().txBytes, 2u);
        QCOMPARE(store.current().rxBytes, 0u);
    }

    /**
     * formatOptions() - 比较原版换行和十种校验选项的已知结果
     */
    void formatOptions()
    {
        SessionStore store;
        QVERIFY(store.openVirtual(false));
        const QList<QByteArray> suffixes = {"", "dd", "22", "31", "f4", "374b",
                                             "29b1", "cbf43926", "01dd", "a2"};
        for (int i = 0; i < suffixes.size(); ++i) {
            store.current().display["checksum"] = i;
            QVERIFY(store.sendText("123456789").isEmpty());
            QCOMPARE(store.current().frames.last().data,
                     QByteArray("123456789") + QByteArray::fromHex(suffixes.at(i)));
        }
        store.current().display["append_nl_on"] = true;
        store.current().display["checksum"] = 1;
        const QList<QByteArray> expected = {"410d0a58", "410a4b", "410d4e"};
        for (int i = 0; i < expected.size(); ++i) {
            store.current().display["append_nl"] = i;
            QVERIFY(store.sendText("A").isEmpty());
            QCOMPARE(store.current().frames.last().data, QByteArray::fromHex(expected.at(i)));
        }
        store.resetCounters();
        QCOMPARE(store.current().txBytes, 0u);
        QCOMPARE(store.current().frames.size(), 13);
    }

    /**
     * encodings() - 验证自动文本传输、替代字符及本机编码往返
     */
    void encodings()
    {
        SessionStore store;
        QVERIFY(store.openVirtual(false));
        const QString text = QStringLiteral("中文");
        QVERIFY(store.sendText(text).isEmpty());
        QCOMPARE(store.current().frames.last().data, text.toUtf8());
        store.current().display["encoding"] = "ascii";
        QVERIFY(store.sendText(text).isEmpty());
        QCOMPARE(store.current().frames.last().data, QByteArray("??"));
        store.current().display["encoding"] = "latin-1";
        QVERIFY(store.sendText(QStringLiteral("café")).isEmpty());
        QCOMPARE(store.current().frames.last().data, QByteArray::fromHex("636166e9"));
        for (const auto *codec : {"gbk", "gb2312", "big5", "gb18030"}) {
            store.current().display["encoding"] = codec;
            QVERIFY(store.sendText(text).isEmpty());
            const auto data = store.current().frames.last().data;
            QCOMPARE(SessionStore::decodeText(data, codec), text);
        }
        QCOMPARE(SessionStore::decodeText(QByteArray::fromHex("d6d0cec4"), "auto"), text);
        QCOMPARE(SessionStore::encodeText(text, "big5"), QByteArray::fromHex("a4a4a4e5"));
        QCOMPARE(SessionStore::encodeText(text, "gbk"), QByteArray::fromHex("d6d0cec4"));
        QCOMPARE(SessionStore::decodeText(QByteArray::fromHex("d6d000cec4"), "gb18030"), QStringLiteral("中\0文"));
    }

    /**
     * strictCodecs() - 区分系统扩展码位、共享码位和不可编码的补充平面字符
     */
    void strictCodecs()
    {
        const auto text = QStringLiteral("測試€\U0001f642");
        QCOMPARE(SessionStore::encodeText(text, "gb2312"), QByteArray("????"));
        QCOMPARE(SessionStore::encodeText(text, "gbk"), QByteArray::fromHex("9c79d4873f3f"));
        QCOMPARE(SessionStore::encodeText(text, "big5"), QByteArray::fromHex("b4fab8d53f3f"));
        QCOMPARE(SessionStore::decodeText(QByteArray::fromHex("a1a4a1aa"), "gb2312"), QStringLiteral("・―"));
        QCOMPARE(SessionStore::decodeText(QByteArray::fromHex("a1a4a1aa"), "gbk"), QStringLiteral("·—"));
        QCOMPARE(SessionStore::decodeText(QByteArray::fromHex("9c79"), "gb2312"), QStringLiteral("\ufffdy"));
        SessionStore store;
        QVERIFY(store.openVirtual(true));
        QSignalSpy traffic(&store, &SessionStore::traffic);
        QVERIFY(store.sendTextAt(0, QStringLiteral("测试4\U0001f642"), {{"encoding", "gb2312"},
            {"append_nl_on", true}, {"append_nl", 1}, {"checksum", 4}}).isEmpty());
        QTRY_COMPARE(traffic.size(), 2);
        for (int i = 0; i < 2; ++i) {
            QCOMPARE(traffic[i][1].toBool(), i == 0);
            QCOMPARE(traffic[i][2].toByteArray(), QByteArray::fromHex("b2e2cad4343f0ae3"));
        }
    }

    /**
     * isolatedSettings() - 延迟编码不读取之后的草稿、连接字段或当前标签
     */
    void isolatedSettings()
    {
        std::function<QVariantMap()> encode;
        QVariantMap expected;
        {
            SessionStore store;
            store.current().draft = "before";
            store.current().fields["ser_port"] = "loop://";
            expected = store.settingsSnapshot();
            encode = store.deferredSettings();
            store.current().draft = "after";
            store.current().fields.clear();
            store.add();
        }
        QCOMPARE(encode(), expected);
    }

    /**
     * retainedHistory() - 验证异步回环拥有数据且不会长期持有超大预留区
     */
    void retainedHistory()
    {
        SessionStore store;
        QVERIFY(store.openVirtual(true));
        char source[] = "data";
        QVERIFY(store.sendBytes(QByteArray::fromRawData(source, 4)).isEmpty());
        source[0] = 'x';
        QTRY_COMPARE(store.current().rxPackets, 1u);
        QByteArray shortFrame("data");
        shortFrame.reserve(1 << 20);
        QVERIFY(store.sendBytes(shortFrame).isEmpty());
        QTRY_COMPARE(store.current().rxPackets, 2u);
        QCOMPARE(store.current().historyBytes, 16);
        for (const auto &frame : store.current().frames) {
            QCOMPARE(frame.data, QByteArray("data"));
            QVERIFY(frame.data.capacity() <= frame.data.size() + 256);
        }
    }

    /**
     * historyReuse() - 核对等长回收、共享帧只读和按字节淘汰
     */
    void historyReuse()
    {
        SessionStore store;
        QVERIFY(store.openVirtual(false));
        const auto &s = store.current();
        for (int i = 0; i < 1000; ++i)
            QVERIFY(store.sendBytes(QByteArray(2048, char(i))).isEmpty());
        const auto address = quintptr(s.frames.first().data.constData());
        const auto held = s.frames.at(1).data;
        QVERIFY(store.sendBytes(QByteArray(2048, 'x')).isEmpty());
        QCOMPARE(quintptr(s.frames.last().data.constData()), address);
        QCOMPARE(s.frames.last().data, QByteArray(2048, 'x'));
        QVERIFY(store.sendBytes(QByteArray(2048, 'y')).isEmpty());
        QCOMPARE(held, QByteArray(2048, char(1)));
        QCOMPARE(s.frames.last().data, QByteArray(2048, 'y'));
        QCOMPARE(s.frames.size(), 1000);
        QCOMPARE(s.historyBytes, 2048000);
        for (int i = 0; i < 9; ++i)
            QVERIFY(store.sendBytes(QByteArray(1 << 20, char(i))).isEmpty());
        QCOMPARE(s.historyBytes, 8 << 20);
        QCOMPARE(s.frames.size(), 8);
        QCOMPARE(s.frames.first().data.at(0), char(1));
    }

    /**
     * injectedInput() - 验证输入所有权、注入上限和掉线回调中的标签切换
     */
    void injectedInput()
    {
        SessionStore store;
        QSignalSpy errors(&store, &SessionStore::linkError);
        QCOMPARE(store.inject("offline"), 0);
        QVERIFY(store.openVirtual(false));
        char source[] = "test";
        QCOMPARE(store.inject(QByteArray::fromRawData(source, 4)), 4);
        source[0] = 'z';
        QCOMPARE(store.inject(QByteArray(SessionStore::MaxInject + 1, 'a')), SessionStore::MaxInject);
        QCOMPARE(store.current().rxPackets, 0u);
        QTRY_COMPARE(store.current().rxPackets, 2u);
        QCOMPARE(store.current().frames.first().data, QByteArray("test"));
        QCOMPARE(store.current().frames.last().data.size(), SessionStore::MaxInject);
        store.add();
        store.openVirtual(false);
        store.select(0);
        connect(&store, &SessionStore::linkError, &store, [&store] { store.select(1); });
        QCOMPARE(store.inject("discard"), 7);
        QVERIFY(store.simulateDrop("lost"));
        QCoreApplication::processEvents();
        QCOMPARE(errors.size(), 1);
        QCOMPARE(errors.first().at(1).toString(), QStringLiteral("lost"));
        QVERIFY(!store.at(0).open);
        QCOMPARE(store.at(0).rxPackets, 2u);
        QVERIFY(store.at(1).open);
        QCOMPARE(store.at(1).rxPackets, 0u);
        QTRY_VERIFY_WITH_TIMEOUT(store.at(0).open, 3000);
        QCOMPARE(store.currentIndex(), 1);
        store.current().fields["auto_reconnect"] = false;
        QVERIFY(store.simulateDrop());
        QCOMPARE(store.current().generation, 0u);
    }

    /**
     * saveRestore() - 验证配置往返和同一标识恢复后的代次隔离
     */
    void saveRestore()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath("settings.ini");
        SessionStore store;
        store.current().draft = QStringLiteral("中文\nПривет\n");
        store.current().fields.insert("ser_baud", "115200");
        store.current().display.insert("show_timestamp", true);
        store.add();
        QVERIFY(store.rename(1, QStringLiteral("第二个")));
        QVERIFY(store.openVirtual(true));
        QVERIFY(store.sendText("transient payload").isEmpty());
        const auto id = store.current().id;
        {
            QSettings writes(path, QSettings::IniFormat);
            store.save(writes);
            writes.sync();
            QCOMPARE(writes.status(), QSettings::NoError);
        }
        QSettings reads(path, QSettings::IniFormat);
        QVERIFY(!reads.value("sessions_v1").toString().contains("transient payload"));
        QVERIFY(store.restore(reads));
        QCOMPARE(store.count(), 2);
        QCOMPARE(store.at(0).fields.value("ser_baud").toString(), QStringLiteral("115200"));
        QVERIFY(store.at(0).display.value("show_timestamp").toBool());
        QCOMPARE(store.at(0).draft, QStringLiteral("中文\nПривет\n"));
        QCOMPARE(store.currentIndex(), 1);
        QCOMPARE(store.current().id, id);
        QCOMPARE(store.current().customTitle, QStringLiteral("第二个"));
        QCOMPARE(store.current().protocol, QStringLiteral("Virtual"));
        QVERIFY(store.current().loopback);
        QVERIFY(!store.current().open);
        QVERIFY(store.openVirtual(true));
        QCoreApplication::processEvents();
        QVERIFY(store.current().frames.isEmpty());
        QCOMPARE(store.current().txBytes, 0u);
        QCOMPARE(store.current().rxBytes, 0u);
    }

    /**
     * repairSettings() - 修复旧记录、重名标识及缺项，拒绝无效配置
     */
    void repairSettings()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QSettings settings(temp.filePath("settings.ini"), QSettings::IniFormat);
        SessionStore store;
        const auto original = store.current().id;
        for (const auto *bad : {"", "invalid", "{}", "[]", "[false,3,null]"}) {
            settings.setValue("sessions_v1", bad);
            QVERIFY(!store.restore(settings));
            QCOMPARE(store.current().id, original);
        }
        settings.setValue("sessions_v1", QStringLiteral(R"([
            {"id":"abc","title":"Session-2","conn_fields":{"vconn_loopback":"off"},
             "display_opts":{"tx_hex":"no"},"log_wanted":true},
            {"id":"abc","title_index":2},
            {"id":"","custom_title":"Session-4"},
            {},{},{},{},{},{}
        ])"));
        settings.setValue("active_session_id", "missing");
        QVERIFY(store.restore(settings));
        QCOMPARE(store.count(), SessionStore::MaxSessions);
        QCOMPARE(store.currentIndex(), 0);
        QCOMPARE(store.at(0).id, QStringLiteral("abc"));
        QCOMPARE(store.at(0).titleIndex, 2);
        QCOMPARE(store.at(1).titleIndex, 3);
        QCOMPARE(store.at(2).customTitle, QStringLiteral("Session-4"));
        QVERIFY(!store.at(0).loopback);
        QVERIFY(!store.at(0).display.value("tx_hex").toBool());
        QSet<QString> ids;
        for (int i = 0; i < store.count(); ++i) {
            QVERIFY(!store.at(i).id.isEmpty());
            QVERIFY(!ids.contains(store.at(i).id));
            ids.insert(store.at(i).id);
        }
        store.save(settings);
        const auto rows = QJsonDocument::fromJson(settings.value("sessions_v1").toString().toUtf8()).array();
        QVERIFY(rows.first().toObject().value("log_wanted").toBool());
    }
};

QTEST_GUILESS_MAIN(SessionTest)
#include "session_test.moc"
