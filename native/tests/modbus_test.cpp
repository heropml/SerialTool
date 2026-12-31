/*
 * modbus_test.cpp - 按原版固定字节与本机模拟链路验证 Modbus 主从站。
 *
 * 不枚举物理设备。串口只使用 pySerial 的 loop://，TCP 只用本机回环。
 */
#include "modbus/modbus_codec.h"
#include "modbus/modbus_engine.h"
#include "session/session_store.h"
#include "transport/link.h"
#include <QCryptographicHash>
#include <QNetworkProxy>
#include <QTcpServer>
#include <QUdpSocket>
#include <QNetworkDatagram>
#include <QtTest>
#include <tuple>

namespace {

class MemoryLink final : public Link {
public:
    using Link::Link;
    QByteArray sent;
    QString destination;

    /**
     * start() - 直接确认内存链路，不接触物理端口
     * @fields: 会话配置，仅取协议名作为端点
     */
    void start(const QVariantMap &fields) override
    {
        emit connected(fields.value("net_proto").toString());
    }

    /**
     * stop() - 测试链路没有需释放的端点
     */
    void stop() override {}

    /**
     * send() - 记录内存链路最近一次发送
     * @data: 完整待发帧
     * @target: 目标端点标识
     * @error: 本链路始终成功，不写入错误
     *
     * Return: 始终为真。
     */
    bool send(const QByteArray &data, const QString &target, QString *error) override
    {
        Q_UNUSED(error);
        sent = data;
        destination = target;
        return true;
    }
};

/**
 * sample() - 生成一条与固定数据对应的原版轮询行
 * @fc: 十进制功能码
 *
 * Return: 可写入控制器的规则副本。
 */
QVariantMap sample(int fc)
{
    QVariantMap r{{"unit", 7}, {"func", fc}, {"addr", 10}, {"qty", fc < 3 ? 9 : 2}, {"period", 20},
                  {"wval", fc == 5 ? 1 : 65530}, {"diag_sub", 0}, {"diag_data", 0xabcd},
                  {"and_mask", 0xff00}, {"or_mask", 0x45}, {"write_addr", 11},
                  {"read_code", 1}, {"object_id", 0}};
    if (fc == 15)
        r["wvals"] = QVariantList{1, 0, 1, 1, 1, 0, 1, 1, 1};
    else if (fc == 16)
        r["wvals"] = QVariantList{11, 22};
    else if (fc == 23)
        r["wvals"] = QVariantList{4321, 65535};
    return r;
}

/**
 * config() - 建立包含四个地址区的测试站
 *
 * Return: 从机地址为 7 的独立配置。
 */
QVariantMap config()
{
    return {{"on", true}, {"addr", 7}, {"coils", QVariantMap{{"10", 1}, {"18", 1}}},
            {"discrete", QVariantMap{{"11", 1}}}, {"holding", QVariantMap{{"10", 0x1234}, {"11", 0xff01}}},
            {"input", QVariantMap{{"11", 42}}}};
}

/**
 * exchangeFrame() - 用给定从站模型应答一次请求
 * @bank: 测试从站
 * @rule: 主站请求字段
 * @ms: 动态值时间，毫秒
 *
 * Return: 解码后的结果。
 */
QVariantMap exchangeFrame(Modbus::Bank &bank, const QVariantMap &rule, qint64 ms = 0)
{
    const auto tx = Modbus::request(rule, "rtu", 0);
    return Modbus::response(tx, bank.reply(tx, "rtu", ms), "rtu");
}

}

class ModbusTest final : public QObject {
    Q_OBJECT

private slots:
    /**
     * initTestCase() - 锁定模拟串口与回环网络环境
     */
    void initTestCase()
    {
        qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
        qputenv("COMMTOOL_TEST_NO_PORTS", "1");
        qputenv("COMMTOOL_SERIAL_BACKEND", "pyserial");
        QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    }

    /**
     * golden() - 与 v2.0.0 的 build_rtu_request 和 ModbusSlave.handle 逐字节比对
     */
    void golden()
    {
        const QList<std::tuple<int, QByteArray, QByteArray>> cases{
            {1, "0701000a0009dc68", "0701020101f1ac"},
            {2, "0702000a00099868", "070202020030d8"},
            {3, "0703000a0002e46f", "0703041234ff0158b5"},
            {4, "0704000a000251af", "0704040000002a1c5b"},
            {5, "0705000aff00ac5e", "0705000aff00ac5e"},
            {6, "0706000afffa681d", "0706000afffa681d"},
            {8, "07080000abcd5ec8", "07080000abcd5ec8"},
            {11, "070b4247", "070b0000000165ad"},
            {15, "070f000a000902dd0156e6", "070f000a0009b5a9"},
            {16, "0710000a000204000b00169d54", "0710000a000261ac"},
            {17, "0711c38c", "071109436f6d6d546f6f6cffb77f"},
            {22, "0716000aff0000451fca", "0716000aff0000451fca"},
            {23, "0717000a0002000b00020410e1ffff4daf", "071704123410e11619"},
            {43, "072b0e0100f877", "072b0e01810000030008436f6d6d546f6f6c0105536c6176650203312e3080c0"},
        };
        for (const auto &[fc, tx, rx] : cases) {
            const auto frame = Modbus::request(sample(fc), "rtu", 0);
            QCOMPARE(frame.toHex(), tx);
            Modbus::Bank bank;
            bank.reset(config());
            QCOMPARE(bank.reply(frame, "rtu", 0).toHex(), rx);
            for (const QString &mode : {"rtu", "tcp", "ascii"}) {
                bank.reset(config());
                const auto q = Modbus::request(sample(fc), mode, 0x1208);
                const auto a = bank.reply(q, mode, 0);
                QVERIFY(!a.isEmpty());
                const auto info = Modbus::response(q, a, mode);
                QCOMPARE(info.value("status").toString(), "mbm_st_ok");
                if (fc == 1 || fc == 2)
                    QCOMPARE(info.value("bits").toList().size(), 9);
                for (int i = 0; i < q.size(); ++i) {
                    auto bytes = q.left(i);
                    QVERIFY(Modbus::take(bytes, mode).isEmpty());
                    bytes += q.mid(i) + q;
                    QCOMPARE(Modbus::take(bytes, mode), q);
                    QCOMPARE(bytes, q);
                }
                for (int i = 0; i < a.size(); ++i) {
                    auto bytes = a.left(i);
                    QVERIFY(Modbus::take(bytes, mode, q).isEmpty());
                    bytes += a.mid(i) + a;
                    QCOMPARE(Modbus::take(bytes, mode, q), a);
                    QCOMPARE(bytes, a);
                }
            }
        }
        QCOMPARE(Modbus::request(sample(3), "tcp", 0x1208).toHex(), "1208000000060703000a0002");
        QCOMPARE(Modbus::request(sample(3), "ascii", 0), ":0703000A0002EA\r\n");
    }

    /**
     * legacyPairs() - 旧版掩码和设备标识复合字段按原报文发送，显式无效字段不回退
     */
    void legacyPairs()
    {
        QVariantMap mask{{"unit", 1}, {"func", 22}, {"addr", 1}, {"wval", "0xFF00:1"}};
        QVariantMap device{{"unit", 1}, {"func", 43}, {"wval", "2:7"}};
        QCOMPARE(Modbus::request(mask, "rtu", 0).toHex(), "01160001ff0000013a12");
        QCOMPARE(Modbus::request(device, "rtu", 0).toHex(), "012b0e02073145");
        device.insert("qty", device.take("wval"));
        QCOMPARE(Modbus::request(device, "rtu", 0).toHex(), "012b0e02073145");
        mask["wval"] = ":1";
        device["wval"] = "2:";
        QCOMPARE(Modbus::request(mask, "tcp", 0).right(4).toHex(), "ffff0001");
        QCOMPARE(Modbus::request(device, "tcp", 0).right(2).toHex(), "0200");
        mask["wval"] = "1:2:3";
        device["wval"] = "2:256";
        QVERIFY(Modbus::request(mask, "rtu", 0).isEmpty());
        QVERIFY(Modbus::request(device, "rtu", 0).isEmpty());
        mask["or_mask"] = 42;
        device["object_id"] = 42;
        QCOMPARE(Modbus::request(mask, "tcp", 0).right(4).toHex(), "ffff002a");
        QCOMPARE(Modbus::request(device, "tcp", 0).right(2).toHex(), "012a");
        mask["and_mask"] = QVariant();
        device["read_code"] = QVariant();
        QVERIFY(Modbus::request(mask, "rtu", 0).isEmpty());
        QVERIFY(Modbus::request(device, "rtu", 0).isEmpty());
    }

    /**
     * legacySchedule() - 周期和单元号按与组包相同的进制解释，串行单播必须等应答
     */
    void legacySchedule()
    {
        for (const QString &mode : {"rtu", "ascii"}) {
            SessionStore store;
            ModbusEngine engine(store);
            QVERIFY(store.openVirtual(false));
            const auto id = store.current().id;
            QSignalSpy results(&engine, &ModbusEngine::result);
            QVariantMap rule{{"unit", "0x01"}, {"addr", "0001"}, {"func", "0x06"},
                             {"wval", "10"}, {"period", "0x3e8"}};
            QVERIFY(engine.start(id, {rule}, mode, 1000, true).isEmpty());
            QTRY_VERIFY(!results.isEmpty() || store.current().txPackets == 1);
            QCOMPARE(store.current().txPackets, quint64(1));
            QVERIFY(results.isEmpty());
            const auto frame = store.current().frames.last().data;
            if (mode == "rtu")
                QCOMPARE(frame.toHex(), "01060001000a580d");
            QCOMPARE(store.inject(frame), frame.size());
            QTRY_COMPARE(results.size(), 1);
            const auto answer = results.takeFirst()[3].toMap();
            QCOMPARE(answer.value("status").toString(), "mbm_st_ok");
            QCOMPARE(answer.value("unit").toInt(), 1);
            QCOMPARE(answer.value("func").toInt(), 6);
            engine.stop(id);
            rule["unit"] = "0x00";
            QVERIFY(engine.start(id, {rule}, mode, 1000, true).isEmpty());
            QTRY_COMPARE(results.size(), 1);
            QCOMPARE(results.takeFirst()[3].toMap().value("status").toString(), "mbm_st_broadcast");
            engine.stop(id);
            rule["period"] = "0x80000000";
            QVERIFY(engine.start(id, {rule}, mode, 1000, true).isEmpty());
            QTRY_COMPARE(results.size(), 1);
            QCOMPARE(results.first()[3].toMap().value("status").toString(), "mbm_st_badparam");
            QCOMPARE(store.current().txPackets, quint64(2));
        }
    }

    /**
     * slaveAddressKeys() - 从机四区均接受带前导零的十进制地址，支持单站与多站
     */
    void slaveAddressKeys()
    {
        const QVariantMap data{{"0008", 123}, {"bad", 2}};
        const QVariantMap bits{{"0008", true}};
        const QVariantMap unit{{"addr", 1}, {"holding", data}, {"input", data},
                               {"coils", bits}, {"discrete", bits}};
        for (bool multi : {false, true}) {
            Modbus::Bank bank;
            bank.reset(multi ? QVariantMap{{"slaves", QVariantList{unit}}} : unit);
            for (int fc : {1, 2, 3, 4}) {
                const QVariantMap row{{"unit", 1}, {"addr", 8}, {"qty", 1}, {"func", fc}};
                const auto response = exchangeFrame(bank, row, 0);
                QCOMPARE(response.value("status").toString(), "mbm_st_ok");
                const auto values = response.value(fc <= 2 ? "bits" : "regs").toList();
                QCOMPARE(values.value(0).toInt(), fc <= 2 ? 1 : 123);
            }
        }
    }

    /**
     * strictLengths() - 多余请求字段返回异常，错误报文不能改变保持寄存器
     */
    void strictLengths()
    {
        Modbus::Bank bank;
        bank.reset(config());
        for (int fc : {1, 2, 3, 4, 5, 6, 11, 15, 16, 17, 22, 23, 43}) {
            auto request = Modbus::request(sample(fc), "tcp", 7);
            QVERIFY(!request.isEmpty());
            request.append(char(0));
            request[5] = char(request.size() - 6);
            const auto reply = bank.reply(request, "tcp", 0);
            QCOMPARE(reply.mid(7).toHex(), QByteArray(1, char(fc | 128)).toHex() + "03");
        }
        auto read = Modbus::request(sample(3), "rtu", 0);
        QCOMPARE(bank.reply(read, "rtu", 0).toHex(), "0703041234ff0158b5");
    }

    /**
     * edgeRequests() - 检查空诊断回环、流式起点回退与单对象异常
     */
    void edgeRequests()
    {
        Modbus::Bank bank;
        bank.reset(config());
        bool ok;
        Modbus::parseInteger("+01", &ok, true);
        QVERIFY(!ok);
        QCOMPARE(Modbus::parseInteger("+01", &ok, false), 1);
        QVERIFY(ok);
        const auto empty = QByteArray::fromHex("00010000000407080000");
        QCOMPARE(bank.reply(empty, "tcp", 0), empty);
        QCOMPARE(bank.reply(QByteArray::fromHex("00010000000507080000ff"), "tcp", 0).toHex(),
                 "000100000003078803");
        for (int code : {1, 2, 3, 4}) {
            auto rule = sample(43);
            rule["read_code"] = code;
            rule["object_id"] = 255;
            auto req = Modbus::request(rule, "tcp", 1);
            QVERIFY(!req.isEmpty());
            auto reply = bank.reply(req, "tcp", 0);
            if (code == 4) {
                QCOMPARE(reply.toHex(), "00010000000307ab02");
            } else {
                rule["object_id"] = 0;
                QCOMPARE(reply, bank.reply(Modbus::request(rule, "tcp", 1), "tcp", 0));
                QVERIFY(reply.contains("CommTool"));
            }
        }
    }

    /**
     * nextDeviceObject() - 大对象必须能从上页返回的标识继续读取
     */
    void nextDeviceObject()
    {
        Modbus::Bank bank;
        auto setup = config();
        setup["device_id_objects"] = QVariantMap{{"0", QByteArray(240, 'a')}, {"1", "remaining"}};
        bank.reset(setup);
        auto query = sample(43);
        auto request = Modbus::request(query, "tcp", 1);
        auto first = bank.reply(request, "tcp", 0);
        QCOMPARE(quint8(first.at(11)), 255);
        QCOMPARE(quint8(first.at(12)), 1);
        query["object_id"] = quint8(first.at(12));
        request = Modbus::request(query, "tcp", 2);
        auto last = bank.reply(request, "tcp", 0);
        QCOMPARE(quint8(last.at(11)), 0);
        QCOMPARE(quint8(last.at(13)), 2);
        QCOMPARE(quint8(last.at(14)), 1);
        QVERIFY(last.contains("remaining"));
    }

    /**
     * reject() - 拒发非法参数，忽略损坏或属于其他事务的报文
     */
    void reject()
    {
        for (int fc : {1, 2, 3, 4, 15, 16, 23}) {
            auto rule = sample(fc);
            rule["addr"] = 65535;
            QVERIFY(Modbus::request(rule, "rtu", 0).isEmpty());
            rule = sample(fc);
            rule[fc < 5 ? "qty" : "wvals"] = QVariant();
            QVERIFY(Modbus::request(rule, "tcp", 0).isEmpty());
        }
        auto r = sample(6);
        for (auto v : QVariantList{-1, 1.5, 65536, "xyz", QVariant()}) {
            r["wval"] = v;
            QVERIFY(Modbus::request(r, "rtu", 0).isEmpty());
        }
        for (const auto *unit : {"0x+0", "0x 1", "0x0x0", "0o-0", "0b+1"}) {
            auto malformed = sample(6);
            malformed["unit"] = unit;
            QVERIFY(Modbus::request(malformed, "rtu", 0).isEmpty());
        }
        Modbus::Bank bank;
        bank.reset(config());
        for (const QString &mode : {"rtu", "tcp", "ascii"}) {
            const auto q = Modbus::request(sample(3), mode, 0x1208);
            const auto good = bank.reply(q, mode, 0);
            auto bad = good;
            bad[1] ^= 1;
            QVERIFY(Modbus::response(q, bad, mode).isEmpty());
            if (mode != "tcp") {
                auto bytes = QByteArray("noise") + bad + good;
                QCOMPARE(Modbus::take(bytes, mode, q), good);
                QVERIFY(bytes.isEmpty());
            }
        }
        auto wrong = Modbus::request(sample(5), "tcp", 7);
        auto echo = wrong;
        echo[10] = 0;
        QCOMPARE(Modbus::response(wrong, echo, "tcp").value("status").toString(), "mbm_st_badresp");
        const auto exc = bank.reply(QByteArray::fromHex("0001000000060703ffff0002"), "tcp", 0);
        QCOMPARE(exc.toHex(), "000100000003078302");
        QCOMPARE(bank.reply(QByteArray::fromHex("0001000000020740"), "tcp", 0).toHex(), "00010000000307c001");
        auto legacy = sample(16);
        legacy["wvals"] = "0x0b, 022";
        QCOMPARE(Modbus::request(legacy, "rtu", 1), Modbus::request(sample(16), "rtu", 1));
        legacy["wvals"] = "11, bad, 22";
        QVERIFY(Modbus::request(legacy, "rtu", 1).isEmpty());
        legacy = sample(23);
        legacy.remove("write_addr");
        legacy["rw"] = QVariantMap{{"write_addr", QVariant()}};
        QVERIFY(Modbus::request(legacy, "rtu", 1).isEmpty());
        auto id = Modbus::request(sample(17), "tcp", 1);
        auto reply = bank.reply(id, "tcp", 0);
        reply.back() = 1;
        QVERIFY(!Modbus::response(id, reply, "tcp").value("run").toBool());
    }

    /**
     * emptyEcho() - 完整空回环在静默后应答，碰撞前缀后紧跟数据时只应答长帧
     */
    void emptyEcho()
    {
        SessionStore store;
        ModbusEngine engine(store);
        QVERIFY(store.openVirtual(false));
        engine.setSlave(store.current().id, {{"on", true}, {"addr", 1}});
        const auto shortFrame = QByteArray::fromHex("01080000801a");
        store.inject(shortFrame);
        QTRY_COMPARE(store.current().txPackets, 1u);
        QCOMPARE(store.current().frames.last().data, shortFrame);
        store.inject(shortFrame);
        store.inject(QByteArray::fromHex("ccdd9559"));
        QTRY_COMPARE(store.current().txPackets, 2u);
        QCOMPARE(store.current().frames.last().data.toHex(), "01080000801accdd9559");
        QTest::qWait(80);
        QCOMPARE(store.current().txPackets, 2u);
    }

    /**
     * resync() - 区分短诊断、变长回环、帧内校验碰撞和非法长度前缀
     */
    void resync()
    {
        Modbus::Bank bank;
        bank.reset({{"addr", 1}});
        QVERIFY(bank.reply(":0103FC\r\n", "ascii", 0).isEmpty());
        const auto read = QByteArray::fromHex("010300000001840a");
        for (const auto hex : {"01080000801accdd9559", "01080000aabbccddcca3", "0108000c801f", "016300001234c8b5"}) {
            const auto q = QByteArray::fromHex(hex);
            for (int i = 0; i < q.size(); ++i) {
                auto bytes = q.left(i);
                QVERIFY(Modbus::take(bytes, "rtu").isEmpty());
                bytes += q.mid(i) + read;
                QCOMPARE(Modbus::take(bytes, "rtu"), q);
                QCOMPARE(bytes, read);
            }
        }
        auto unknown = QByteArray::fromHex("016300001234c8b5");
        QCOMPARE(bank.reply(unknown, "rtu", 0).toHex(), "01e301a8f0");
        auto bad = QByteArray::fromHex("991000000001ff") + read;
        QCOMPARE(Modbus::take(bad, "rtu"), read);
        auto partial = QByteArray::fromHex("01100000000408") + read;
        const auto copy = partial;
        QVERIFY(Modbus::take(partial, "rtu").isEmpty());
        QCOMPARE(partial, copy);
        auto collision = QByteArray::fromHex("01080000000121cbccdd9559");
        QCOMPARE(Modbus::take(collision, "rtu").toHex(), "01080000000121cb");
    }

    /**
     * dynamicAndBroadcast() - 覆盖时间函数、写入覆盖、广播静默和多站注入次数
     */
    void dynamicAndBroadcast()
    {
        Modbus::Bank bank;
        auto cfg = config();
        auto r = sample(3);
        const auto read = [&](qint64 ms) {
            return exchangeFrame(bank, r, ms).value("regs").toList().value(0).toInt();
        };
        for (const QString &mode : {"inc", "dec", "static", "random", "sine", "ramp"}) {
            const QVariantMap rule{{"mode", mode}, {"space", "holding"}, {"addr", 10}, {"value", 17},
                                   {"min", 10}, {"max", 30}, {"period_ms", 100}, {"step", 2}, {"seed", 5}};
            cfg["dynamics"] = QVariantList{rule};
            bank.reset(cfg);
            const int v = read(125);
            if (mode == "random") {
                QVERIFY(v >= 10 && v <= 30);
                QCOMPARE(read(155), v);
            } else {
                const QMap<QString, int> expected{{"inc", 12}, {"dec", 28}, {"static", 17}, {"sine", 30}, {"ramp", 15}};
                QCOMPARE(v, expected.value(mode));
            }
            exchangeFrame(bank, sample(6));
            QCOMPARE(read(500), 65530);
        }
        cfg["dynamics"] = QVariantList{QVariantMap{{"addr", 10}, {"space", "HOLDING"},
                                                   {"mode", "INC"}, {"min", -5}, {"max", 99}}};
        bank.reset(cfg);
        QCOMPARE(read(1000), 1);
        cfg.remove("dynamics");
        cfg["slaves"] = QVariantList{config(), QVariantMap{{"addr", 9}}};
        auto write = sample(6);
        write["unit"] = 0;
        bank.reset(cfg);
        QVERIFY(exchangeFrame(bank, write).isEmpty());
        QCOMPARE(read(0), 65530);
        r["unit"] = 9;
        QCOMPARE(read(0), 65530);
        r["unit"] = 0;
        QString error;
        QVERIFY(Modbus::request(r, "ascii", 0, &error).isEmpty());
        QCOMPARE(error, "mbm_st_broadcast_nowrite");
        cfg["exception"] = QVariantMap{{"enabled", true}, {"mode", "n"}, {"n", 2}, {"code", 6},
                                      {"funcs", QVariantList{23}}, {"addrs", QVariantList{11}}};
        bank.reset(cfg);
        for (int i = 0; i < 2; ++i)
            QCOMPARE(exchangeFrame(bank, sample(23)).value("exception").toInt(), 6);
        QCOMPARE(exchangeFrame(bank, sample(23)).value("regs").toList(), QVariantList({4660, 4321}));
        exchangeFrame(bank, sample(22));
        r["unit"] = 7;
        QCOMPARE(read(0), 0x1245);
    }

    /**
     * randomRegisters() - 以原版 random.Random(seed).randint 的定值核对跨周期序列
     */
    void randomRegisters()
    {
        Modbus::Bank bank;
        auto cfg = config();
        const auto r = sample(3);
        const auto read = [&](int ms) {
            return exchangeFrame(bank, r, ms).value("regs").toList().value(0).toInt();
        };
        const QList<QPair<QVariant, QList<int>>> cases{
            {0, {22, 23, 11, 18, 26, 25, 22, 19}},
            {5, {29, 18, 21, 30, 26, 10, 24, 17}},
            {-5, {29, 18, 21, 30, 26, 10, 24, 17}},
            {1099511627779LL, {17, 11, 27, 13, 28, 19, 23, 17}},
            {"5", {21, 18, 26, 11, 26, 17, 24, 28}},
            {"串口", {25, 23, 19, 14, 14, 18, 27, 29}},
            {42.5, {27, 18, 10, 18, 12, 15, 30, 24}},
            {-1.5, {24, 10, 18, 13, 28, 26, 12, 26}}
        };
        QVariantMap rule{{"mode", "random"}, {"addr", 10}, {"min", 10}, {"max", 30}, {"period_ms", 100}};
        for (const auto &[seed, expected] : cases) {
            rule["seed"] = seed;
            cfg["dynamics"] = QVariantList{rule};
            bank.reset(cfg);
            for (int i = 0; i < expected.size(); ++i) {
                QCOMPARE(read(i * 500), expected[i]);
                QCOMPARE(read(i * 500 + 99), expected[i]);
            }
            bank.reset(cfg);
            QCOMPARE(read(0), expected.first());
        }
        rule["seed"] = 42;
        rule["min"] = 0;
        rule["max"] = 65535;
        cfg["dynamics"] = QVariantList{rule};
        bank.reset(cfg);
        QByteArray values;
        for (int i = 0; i < 1000; ++i) {
            const auto v = read(i * 100);
            values.append(char(v >> 8)).append(char(v));
            if (i == 0 || i == 624 || i == 999)
                QCOMPARE(v, i == 0 ? 14592 : i == 624 ? 63464 : 59600);
        }
        /* 原版 Random(42) 连续 1000 次 randint(0, 65535)，以大端 16 位串联。 */
        QCOMPARE(QCryptographicHash::hash(values, QCryptographicHash::Sha256).toHex(),
                 "4e8f64c156ad236428481127ecf065fe2aad256a18b5bf545a1b97c343dab92b");
    }

    /**
     * timing() - 隔离超时迟到响应，剥离本地回显并检查切页归属
     */
    void timing()
    {
        SessionStore store;
        ModbusEngine engine(store);
        QVERIFY(store.openVirtual(false));
        const auto id = store.current().id;
        QSignalSpy results(&engine, &ModbusEngine::result);
        QSignalSpy done(&engine, &ModbusEngine::finished);
        const auto tx = Modbus::request(sample(6), "rtu", 1);
        auto off = sample(3);
        off["enabled"] = " OFF ";
        QVERIFY(engine.start(id, {sample(6), off, sample(6)}, "rtu", 150, false, true).isEmpty());
        QTRY_COMPARE(store.at(0).txPackets, 1u);
        store.inject("noise" + tx);
        QTRY_COMPARE(results.size(), 1);
        QCOMPARE(results[0][3].toMap()["status"].toString(), "mbm_st_timeout");
        store.inject(tx + tx);
        QTest::qWait(20);
        QCOMPARE(store.at(0).txPackets, 1u);
        QTRY_COMPARE(store.at(0).txPackets, 2u);
        store.inject(tx.left(2));
        store.inject(tx.mid(2) + tx);
        QCOMPARE(store.add(), 1);
        QTRY_COMPARE(results.size(), 2);
        QCOMPARE(results[1][0].toString(), id);
        QCOMPARE(results[1][2].toInt(), 2);
        QCOMPARE(results[1][3].toMap()["status"].toString(), "mbm_st_ok");
        QTRY_COMPARE(done.size(), 1);
        QVERIFY(store.select(0));
        QVERIFY(engine.start(id, {sample(3)}, "rtu", 60, true).isEmpty());
        QTRY_COMPARE(store.at(0).txPackets, 3u);
        store.closeLink();
        QCOMPARE(engine.owner(id), "");
        QVERIFY(store.openVirtual(false));
        QTest::qWait(90);
        QCOMPARE(results.size(), 2);
    }

    /**
     * scheduled() - 主站实际连接本机 TCP 从站，检查写后读、轮询、暂停与扫描恢复
     */
    void scheduled()
    {
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
        const auto port = probe.serverPort();
        probe.close();
        SessionStore store;
        ModbusEngine engine(store);
        const auto slave = store.current().id;
        store.current().protocol = "TCP Server";
        store.current().fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", port}};
        auto tcpSlave = config();
        tcpSlave["variant"] = "tcp";
        engine.setSlave(slave, tcpSlave);
        store.openLink();
        QTRY_VERIFY(store.at(0).open);
        QCOMPARE(store.add(), 1);
        const auto master = store.current().id;
        store.current().protocol = "TCP Client";
        store.current().fields = {{"net_remote_ip", "127.0.0.1"}, {"net_remote_port", port}};
        store.openLink();
        QTRY_VERIFY(store.at(1).open);
        QSignalSpy results(&engine, &ModbusEngine::result);
        QSignalSpy done(&engine, &ModbusEngine::finished);
        auto bad = sample(3);
        bad["qty"] = 0;
        QVERIFY(engine.start(master, {bad, sample(6), sample(3)}, "auto", 500).isEmpty());
        QVERIFY(store.select(0));
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(results.size(), 3);
        QCOMPARE(results[0][3].toMap()["status"].toString(), "mbm_st_badparam");
        QCOMPARE(results[2][3].toMap()["regs"].toList(), QVariantList({65530, 65281}));
        QVERIFY(engine.start(master, {sample(3)}, "tcp", 500, true).isEmpty());
        QTRY_VERIFY(results.size() >= 4);
        engine.pause(master, true);
        QTest::qWait(80);
        const auto before = results.size();
        QTest::qWait(80);
        QCOMPARE(results.size(), before);
        QVERIFY(engine.start(master, {sample(4)}, "tcp", 500, false, false, "scan").isEmpty());
        QTRY_COMPARE(done.size(), 2);
        QCOMPARE(engine.owner(master), "master");
        QCOMPARE(results.last()[3].toMap()["regs"].toList(), QVariantList({0, 42}));
        engine.pause(master, false);
        QTRY_VERIFY(results.size() > before + 1);
        engine.stop(master);
        QCOMPARE(engine.owner(master), "");
    }

    /**
     * diagnosticResponse() - 区分回环与计数器响应，同时核对子功能
     */
    void diagnosticResponse()
    {
        auto rule = sample(8);
        const auto loop = Modbus::request(rule, "tcp", 1);
        rule["diag_sub"] = 11;
        rule["diag_data"] = 0;
        const auto counter = Modbus::request(rule, "tcp", 1);
        auto changed = counter;
        changed[changed.size() - 1] = 42;
        const auto reply = Modbus::response(counter, changed, "tcp");
        QCOMPARE(reply.value("status").toString(), "mbm_st_ok");
        QCOMPARE(reply.value("diag").toList(), QVariantList({11, 42}));
        QCOMPARE(Modbus::response(counter, loop, "tcp").value("status").toString(), "mbm_st_badresp");
        changed = loop;
        changed[changed.size() - 1] = 0;
        QCOMPARE(Modbus::response(loop, changed, "tcp").value("status").toString(), "mbm_st_badresp");
    }

    /**
     * udpReplyPath() - 用本机三个端口核对固定远端和动态来源，校验实际接收者
     */
    void udpReplyPath()
    {
        for (bool fixed : {true, false}) {
            QUdpSocket source, remote, probe;
            QVERIFY(source.bind(QHostAddress::LocalHost, 0));
            QVERIFY(remote.bind(QHostAddress::LocalHost, 0));
            QVERIFY(probe.bind(QHostAddress::LocalHost, 0));
            const auto port = probe.localPort();
            probe.close();
            SessionStore store;
            ModbusEngine engine(store);
            auto &s = store.current();
            s.protocol = "UDP";
            s.fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", port}, {"net_use_remote", fixed},
                        {"net_remote_ip", "127.0.0.1"}, {"net_remote_port", remote.localPort()}};
            engine.setSlave(s.id, config());
            store.openLink();
            QTRY_VERIFY(s.open);
            const auto tx = Modbus::request(sample(3), "rtu", 0);
            Modbus::Bank bank;
            bank.reset(config());
            QCOMPARE(source.writeDatagram(tx, QHostAddress::LocalHost, port), tx.size());
            auto &target = fixed ? remote : source;
            QTRY_VERIFY(target.hasPendingDatagrams());
            QCOMPARE(target.receiveDatagram().data(), bank.reply(tx, "rtu", 0));
            QVERIFY(!(fixed ? source : remote).hasPendingDatagrams());
            QCOMPARE(s.txPackets, 1u);
        }
    }

    /**
     * slavePeerReuse() - 客户端重用端点时撤销上一连接排队的从站响应
     */
    void slavePeerReuse()
    {
        MemoryLink *link = nullptr;
        SessionStore store(nullptr, [&](QObject *parent, const QString &) {
            return link = new MemoryLink(parent);
        });
        ModbusEngine engine(store);
        store.current().protocol = "TCP Server";
        store.current().fields = {{"net_local_ip", "127.0.0.1"}, {"net_local_port", 5001}};
        store.openLink();
        QVERIFY(link && store.current().open);
        auto settings = config();
        settings["variant"] = "tcp";
        engine.setSlave(store.current().id, settings);
        emit link->peersChanged({"A", "B"});
        emit link->received(Modbus::request(sample(3), "tcp", 1), "A");
        emit link->received(Modbus::request(sample(3), "tcp", 2), "B");
        emit link->peersChanged({"B"});
        emit link->peersChanged({"A", "B"});
        QTRY_COMPARE(link->destination, "B");
        QCOMPARE(store.current().txPackets, 1u);
        QCOMPARE(link->sent.left(2).toHex(), "0002");
        emit link->received(Modbus::request(sample(3), "tcp", 3), "A");
        QTRY_COMPARE(link->destination, "A");
        QCOMPARE(link->sent.left(2).toHex(), "0003");
    }

    /**
     * slaveDefaults() - 旧版无变体时在 TCP 透传 RTU，固定 UDP 不改投临时来源端口
     */
    void slaveDefaults()
    {
        for (const QString protocol : {"TCP Client", "UDP"}) {
            MemoryLink *link = nullptr;
            SessionStore store(nullptr, [&](QObject *parent, const QString &) {
                return link = new MemoryLink(parent);
            });
            ModbusEngine engine(store);
            store.current().protocol = protocol;
            store.current().fields = {{"net_use_remote", true}, {"net_remote_ip", "127.0.0.1"},
                                      {"net_remote_port", 6001}};
            store.openLink();
            QVERIFY(link && store.current().open);
            for (int form = 0; form < 3; ++form) {
                auto settings = config();
                if (form == 1)
                    settings["variant"] = "";
                if (form == 2)
                    settings["variant"] = QVariant();
                engine.setSlave(store.current().id, settings);
                link->sent.clear();
                const auto tx = Modbus::request(sample(3), "rtu", 0);
                Modbus::Bank bank;
                bank.reset(config());
                emit link->received(tx, protocol == "UDP" ? "127.0.0.1:6100" : "");
                QTRY_COMPARE(link->sent, bank.reply(tx, "rtu", 0));
                QVERIFY(link->destination.isEmpty());
            }
        }
    }

    /**
     * memoryTransports() - 模拟 BLE、RTT 调度与多来源 UDP 从站定向回包
     */
    void memoryTransports()
    {
        for (const QString protocol : {"BLE", "RTT", "UDP", "UDP Multicast"}) {
            MemoryLink *link = nullptr;
            SessionStore store(nullptr, [&](QObject *parent, const QString &) {
                return link = new MemoryLink(parent);
            });
            ModbusEngine engine(store);
            store.current().protocol = protocol;
            store.openLink();
            QVERIFY(link && store.current().open);
            const auto id = store.current().id;
            const auto tx = Modbus::request(sample(3), "rtu", 0);
            Modbus::Bank bank;
            bank.reset(config());
            const auto rx = bank.reply(tx, "rtu", 0);
            if (protocol.startsWith("UDP")) {
                engine.setSlave(id, config());
                const QString first = "127.0.0.1:6001", second = "127.0.0.1:6002";
                emit link->received(tx.left(4), first);
                emit link->received(tx.mid(4), first);
                emit link->received(tx, second);
                QTRY_COMPARE(store.current().txPackets, quint64(1));
                QCOMPARE(link->sent, rx);
                QCOMPARE(link->destination, second);
                emit link->received(tx, first);
                QTRY_COMPARE(store.current().txPackets, quint64(2));
                QCOMPARE(link->destination, first);
            } else {
                QSignalSpy results(&engine, &ModbusEngine::result);
                QVERIFY(engine.start(id, {sample(3)}, "auto", 500, false, false, "scan").isEmpty());
                QTRY_COMPARE(link->sent, tx);
                emit link->received(rx, {});
                QTRY_COMPARE(results.size(), 1);
                QCOMPARE(results.first()[3].toMap().value("status").toString(), "mbm_st_ok");
            }
        }
    }

    /**
     * delayed() - 跳过上一事务的迟到帧，扫描结束恢复被暂停的从站
     */
    void delayed()
    {
        SessionStore store;
        ModbusEngine engine(store);
        QVERIFY(store.openVirtual(false));
        const auto id = store.current().id;
        engine.setSlave(id, config());
        QSignalSpy results(&engine, &ModbusEngine::result);
        QSignalSpy done(&engine, &ModbusEngine::finished);
        QVERIFY(engine.start(id, {sample(3), sample(3)}, "tcp", 500, false, false, "scan").isEmpty());
        QTRY_COMPARE(store.current().txPackets, 1u);
        Modbus::Bank bank;
        bank.reset(config());
        const auto first = bank.reply(store.current().frames.last().data, "tcp", 0);
        store.inject(first);
        QTRY_COMPARE(store.current().txPackets, 2u);
        exchangeFrame(bank, sample(6));
        const auto second = bank.reply(store.current().frames.last().data, "tcp", 0);
        store.inject(first + second.left(4));
        store.inject(second.mid(4));
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(results.size(), 2);
        QCOMPARE(results.last()[3].toMap()["regs"].toList(), QVariantList({65530, 65281}));
        const auto query = Modbus::request(sample(3), "rtu", 0);
        store.inject(query);
        QTRY_COMPARE(store.current().txPackets, 3u);
        QCOMPARE(store.current().frames.last().data.toHex(), "0703041234ff0158b5");
        store.inject(Modbus::request(sample(6), "rtu", 0));
        QTRY_COMPARE(store.current().txPackets, 4u);
        store.inject(query);
        QTRY_COMPARE(store.current().txPackets, 5u);
        QVERIFY(store.current().frames.last().data.toHex().startsWith("070304fffaff01"));
        store.closeLink();
        QVERIFY(store.openVirtual(false));
        store.inject(query);
        QTRY_COMPARE(store.current().txPackets, 6u);
        QCOMPARE(store.current().frames.last().data.toHex(), "0703041234ff0158b5");
    }

    /**
     * serial() - 在 pySerial 内存回环上核验串口收发、从站回复与循环防护
     */
    void serial()
    {
        SessionStore store;
        ModbusEngine engine(store);
        const auto id = store.current().id;
        store.current().fields = {{"ser_port", "loop://"}, {"ser_baud", "115200"}};
        store.openLink();
        QTRY_VERIFY_WITH_TIMEOUT(store.current().open, 10000);
        QCOMPARE(store.current().endpoint, "loop://");
        QSignalSpy results(&engine, &ModbusEngine::result);
        QVERIFY(engine.start(id, {sample(6)}, "rtu", 500).isEmpty());
        QTRY_COMPARE(results.size(), 1);
        QCOMPARE(results.first()[3].toMap()["status"].toString(), "mbm_st_ok");
        QTRY_VERIFY(engine.owner(id).isEmpty());
        QTest::qWait(40);
        engine.setSlave(id, config());
        const auto query = Modbus::request(sample(3), "rtu", 0);
        QVERIFY(store.sendBytes(query).isEmpty());
        QTRY_COMPARE(store.current().rxPackets, 3u);
        QCOMPARE(store.current().frames.last().data.toHex(), "0703041234ff0158b5");
        const auto write = Modbus::request(sample(6), "rtu", 0);
        QVERIFY(store.sendBytes(write).isEmpty());
        QTRY_COMPARE(store.current().rxPackets, 5u);
        QTest::qWait(80);
        QCOMPARE(store.current().txPackets, 5u);
        store.closeLink();
    }
};

QTEST_GUILESS_MAIN(ModbusTest)
#include "modbus_test.moc"
