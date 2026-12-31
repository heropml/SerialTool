/*
 * record_diff.h - 录制差异对齐、过滤与导出。
 */
#pragma once
#include "record/record_file.h"

namespace Record {

/**
 * struct Row - 单条比较结果
 * @kind: same、diff、only_a 或 only_b
 * @a: A 侧零基序号，缺少为 -1
 * @b: B 侧零基序号，缺少为 -1
 * @dt: 双侧存在时 B 减 A 的秒差
 */
struct Row {
    QString kind;
    int a;
    int b;
    double dt;
};

/**
 * struct Diff - 持有两侧录制和按原顺序对齐的结果
 * @source: 下标 0 为 A，1 为 B
 * @rows: 两侧事件的序号，不复制载荷
 * @degraded: 达到 500000 格，按序号对比
 * @identical: 内容和方向全部相同
 * @maxDt: 绝对值最大的时间偏差，单位秒
 */
struct Diff {
    Capture source[2];
    QList<Row> rows;
    bool degraded = false;
    bool identical = true;
    double maxDt = 0;

    /**
     * compare() - 按方向和内容对齐两侧录制
     */
    void compare();

    /**
     * filter() - 应用界面筛选条件
     * @onlyDiff: 隐去相同项
     * @direction: rx、tx 或空串
     * @minDt: 双侧存在时保留的最小绝对时间差，秒
     *
     * Return: 符合条件的行，含显示上限以外部分。
     */
    QList<Row> filter(bool onlyDiff, const QString &direction, double minDt) const;

    /**
     * save() - 导出完整筛选结果，后缀决定 CSV 或 JSONL
     * @path: 经用户确认的文件路径
     * @filtered: 本次对齐后筛出的行
     *
     * Return: 成功为空，失败为说明。
     */
    QString save(const QString &path, const QList<Row> &filtered) const;
};
}
