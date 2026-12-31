/*
 * business_runner.cpp - 使用 business_diff.py 生成的可信样本运行离线业务对照。
 *
 * 脚本会在子进程实际执行，只能指定本次测试创建的目录。
 */
#include "automation/reply_engine.h"
#include "automation/script_runner.h"
#include "automation/sequence_engine.h"
#include "modbus/modbus_codec.h"
#include "session/session_store.h"
#include "serial_replay.h"
#include "ui/resources.h"
#include <QApplication>
#include <QtTest>

/**
 * hex() - 编码原始载荷
 * @data: 只读数据
 *
 * Return: 小写十六进制文本。
 */
static QString hex(const QByteArray &data)
{
    return QString::fromLatin1(data.toHex());
}

/**
 * bytes() - 解码生成器写入的测试字节
 * @value: 十六进制 JSON 字符串
 *
 * Return: 拥有独立存储的字节数组。
 */
static QByteArray bytes(const QJsonValue &value)
{
    return QByteArray::fromHex(value.toString().toLatin1());
}

/**
 * exercise() - 使用虚拟会话实际执行应答、子进程脚本或自动化步骤
 * @name: 测试分组
 * @item: 生成器写入的规则、脚本或序列
 *
 * Return: 按事件顺序记录的两方向字节及任务状态。
 */
static QJsonArray exercise(const QString &name, const QJsonValue &item)
{
    QJsonArray tx, rx, status;
    SessionStore store;
    if (!store.openVirtual(name != "reply"))
        qFatal("Virtual open failed");
    QObject::connect(&store, &SessionStore::traffic, &store, [&](int, bool sending, const QByteArray &data) {
        (sending ? tx : rx).append(hex(data));
    });
    const auto id = store.current().id;
    if (name == "reply") {
        const auto c = item.toArray();
        Reply::Config config;
        config.rules.append(c[0].toObject().toVariantMap());
        Reply::Engine engine(config, id, store.current().generation, &store);
        engine.codec = "utf-8";
        engine.sendFrame = [&](const QByteArray &data, const QString &) { return store.sendBytes(data).isEmpty(); };
        QObject::connect(&store, &SessionStore::traffic, &engine, [&](int, bool sent, const QByteArray &data) {
            if (!sent)
                engine.feed(data, {}, 0);
        });
        store.inject(bytes(c[1]));
        QTest::qWait(25);
    } else if (name == "script") {
        if (!store.claimTask(id, "script").isEmpty())
            qFatal("Script busy");
        auto *runner = new ScriptRunner(store, &store);
        QObject::connect(&store, &SessionStore::traffic, runner, [runner](int, bool sending, const QByteArray &data) {
            if (!sending)
                runner->feed(data);
        });
        QObject::connect(runner, &ScriptRunner::finished, &store, [&](const QString &result, int, int) {
            status.append(result == "ok");
        });
        runner->start(item.toString());
        if (!QTest::qWaitFor([&] { return !status.isEmpty(); }, 10000))
            qFatal("Script timeout");
        store.releaseTask(id, "script");
    } else {
        Sequence::Run run(store, &store);
        if (!run.start(item.toArray(), 1, true, {}).isEmpty()
            || !QTest::qWaitFor([&] { return !run.running(); }, 8000))
            qFatal("Sequence failed to finish");
        for (const auto &step : run.results())
            status.append(step.toObject()["status"]);
    }
    QCoreApplication::processEvents();
    return {tx, rx, status};
}

/**
 * sample() - 运行单个输入并保留字节或解析值
 * @name: 样本所属业务
 * @item: 生成的测试项
 *
 * Return: 对应原版观测结果的 JSON 值。
 */
static QJsonValue sample(const QString &name, const QJsonValue &item)
{
    const auto c = item.toArray();
    if (name == "build") {
        QByteArray result;
        int row;
        const auto error = Frames::build(c, result, row);
        if (!error.isEmpty() && !result.isEmpty())
            qFatal("Partial frame escaped");
        return hex(result);
    }
    if (name == "read") {
        const auto type = c[2].toString();
        const auto offset = c[1].toInt();
        const auto data = bytes(c[0]);
        const auto rules = Frames::parse("value=" + QString::number(offset) + ":" + type);
        if (rules.isEmpty())
            return QString();
        const auto &field = rules.first().fields.first();
        return Frames::readVariable(data, field.offset, field.type);
    }
    if (name == "stream") {
        Frames::Stream parser;
        parser.configure(c[0].toObject());
        QJsonArray frames;
        for (const auto &chunk : c[1].toArray())
            for (const auto &frame : parser.feed(bytes(chunk), "Virtual", {}))
                frames.append(hex(frame));
        return frames;
    }
    if (name == "master") {
        const auto poll = Modbus::normalizePoll(c[2].toObject().toVariantMap());
        const auto mode = c[0].toString();
        const auto request = Modbus::request(poll, mode, quint16(c[1].toInt()));
        if (!request.isEmpty() && poll.value("unit").toInt() == 1) {
            Modbus::Bank bank;
            bank.reset({{"on", true}, {"addr", 1}});
            const auto answer = bank.reply(request, mode, 0);
            auto queue = answer;
            if (answer.isEmpty() || Modbus::take(queue, mode, request) != answer || !queue.isEmpty()
                || Modbus::response(request, answer, mode).value("status") != "mbm_st_ok")
                qFatal("Master round-trip failed %s %s", qPrintable(mode), request.toHex().constData());
            auto damaged = answer;
            damaged[mode == "tcp" ? 0 : 2] ^= 1;
            if (!Modbus::response(request, damaged, mode).isEmpty())
                qFatal("Corrupt or unrelated response accepted");
        }
        return hex(request);
    }
    if (name == "slave") {
        Modbus::Bank bank;
        bank.reset({{"on", true}, {"addr", 1}});
        QJsonArray answers;
        for (int i : {1, 2})
            answers.append(hex(bank.reply(bytes(c[i]), c[0].toString(), 0)));
        return answers;
    }
    return exercise(name, item);
}

/**
 * main() - 读取隔离目录并逐业务输出对照记录
 * @argc: 参数个数
 * @argv: 程序名和生成器目录
 *
 * Return: 成功为零，参数错误为二。
 */
int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("COMMTOOL_TEST_NO_PORTS", "1");
    qputenv("COMMTOOL_SIMULATE_SERIAL", "1");
    qputenv("COMMTOOL_SIMULATE_HARDWARE", "1");
    QApplication app(argc, argv);
    if (app.arguments().size() != 2)
        return 2;
    setUiLanguage("zh");
    const QDir folder(app.arguments().at(1));
    QFile file(folder.filePath("cases.json"));
    if (!file.open(QIODevice::ReadOnly))
        qFatal("Missing cases");
    const auto groups = QJsonDocument::fromJson(file.readAll()).object();
    if (groups.isEmpty())
        qFatal("Empty cases");
    QByteArray stream;
    for (auto it = groups.begin(); it != groups.end(); ++it) {
        QJsonArray results;
        for (const auto &item : it.value().toArray()) {
            const auto result = sample(it.key(), item);
            results.append(result);
            if (it.key() == "build" || it.key() == "master")
                stream += bytes(result);
            if (it.key() == "slave")
                for (const auto &answer : result.toArray())
                    stream += bytes(answer);
            if (it.key() == "reply" || it.key() == "script" || it.key() == "sequence")
                for (const auto &packet : result.toArray().first().toArray())
                    stream += bytes(packet);
        }
        QFile output(folder.filePath("new-" + it.key() + ".json"));
        const auto data = QJsonDocument(results).toJson(QJsonDocument::Compact);
        if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly) || output.write(data) != data.size())
            qFatal("Cannot write results");
    }
    QFile serial(folder.filePath("new-serial.json"));
    const auto record = QJsonDocument(serialReplay(stream)).toJson(QJsonDocument::Compact);
    if (!serial.open(QIODevice::NewOnly | QIODevice::WriteOnly) || serial.write(record) != record.size())
        qFatal("Cannot save serial capture");
    return 0;
}
