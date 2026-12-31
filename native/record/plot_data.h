/*
 * plot_data.h - 波形和仪表盘共用的逐块数据解析，以及波形窗口统计。
 * 每个接收源单独持有解析器，按到达次序同步调用。
 */
#pragma once

#include "protocol/frames.h"
#include <QPointF>
#include <QRegularExpression>
#include <functional>

class PlotParser {
public:
    using Consumer = std::function<void(const QVector<double> &, const QStringList &)>;

    /**
     * configure() - 设置解析模式并丢弃上一模式的未完成行
     * @mode: 0 分隔符、1 正则表达式、2 二进制、3 DLOG
     * @sep: 0 逗号、1 空白、2 制表、3 分号、4 自动
     * @regex: 匹配一行的表达式，未指定捕获组时使用完整匹配
     * @header: 十六进制帧头，可为空
     * @fields: 逗号分隔的字段定义，字节偏移相对于帧头
     *
     * Return: 空串表示成功，错误时返回对应提示键并停止解析。
     */
    QString configure(int mode, int sep, const QString &regex, const QString &header,
                      const QString &fields);

    /**
     * reset() - 保留解析配置，清除未完成行和超限行丢弃状态
     */
    void reset();

    /**
     * feed() - 处理一个接收块，文本按行、二进制按块解析
     * @bytes: 原始数据，调用期间有效。文本行超过 65536 个 UTF-16 代码单元时整行丢弃
     * @codec: 会话文本编码，自动模式按 UTF-8
     * @accept: 每行至少有一个有限数值时同步调用，缺值保留为 NaN，分隔和正则
     *          模式下名称列表为空。两个引用仅在回调期间有效，不得重入本对象
     * @datagram: 数据报结束时提交最后一行，不向下一报文传递残片
     */
    void feed(const QByteArray &bytes, const QString &codec, const Consumer &accept, bool datagram = false);

private:
    void parseLine(const QString &line, const Consumer &accept) const;
    int mode_ = 0;
    QString tail_;
    bool discarding_ = false;
    QRegularExpression pattern_{","};
    QByteArray header_, partial_;
    QList<Frames::Field> fields_;
};

/**
 * struct PlotSample - 同时保存绘图坐标和跳转用的绝对时刻
 * @x: 样本序号或自首个样本开始的秒数
 * @value: 该通道的有限数值
 * @wallMs: Unix 纪元起的毫秒数，零表示无对应记录
 */
struct PlotSample {
    double x, value;
    qint64 wallMs;
};

using PlotSeries = QVector<PlotSample>;

/**
 * struct PlotStats - 通道当前窗口的统计结果
 * @count: 有限样本数，为零时其余字段均为零
 * @minimum: 最小值
 * @maximum: 最大值
 * @mean: 算术平均值
 * @deviation: 总体标准差
 */
struct PlotStats {
    int count = 0;
    double minimum = 0, maximum = 0, mean = 0, deviation = 0;
};

/**
 * plotStats() - 在归一化区间求通道的平均值和总体标准差
 * @series: 单个通道当前窗口，忽略非有限值
 *
 * Return: 本次统计结果。
 */
PlotStats plotStats(const PlotSeries &series);

/**
 * plotPairs() - 按公共采样坐标对齐 XY 的两列数据
 * @first: 按采样先后排列的横坐标通道
 * @second: 按采样先后排列的纵坐标通道
 *
 * Return: 新序列的横纵坐标分别为两列数值，剔除缺失或非有限的点。
 */
PlotSeries plotPairs(const PlotSeries &first, const PlotSeries &second);

/**
 * plotBins() - 对原始通道生成等宽直方图
 * @series: 当前窗口的输入点
 *
 * Return: 横坐标为区间中心，纵坐标为计数。非空时分 20 组，常量合为 1 组。
 */
PlotSeries plotBins(const PlotSeries &series);
