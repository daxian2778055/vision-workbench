#pragma once

#include <QHash>
#include <QString>
#include <QVector>
#include <QJsonObject>

/// 单节点运行统计（累计值，供现场长跑诊断）
struct NodeRuntimeStat
{
    quint64 executions = 0;   ///< 实际执行次数（不含跳过）
    quint64 failures = 0;     ///< 执行失败次数
    quint64 skipped = 0;      ///< 被跳过次数（未激活分支 / 循环体由外层调度）
    qint64  totalMs = 0;      ///< 累计执行耗时
    qint64  maxMs = 0;        ///< 单次最大耗时
};

/// OP-070：单个阶段的原始样本（微秒）。只在显式开启分段画像时记录，
/// 默认关闭以避免 QVector 追加与计时进入生产热路径。
struct PhaseProfile
{
    QString phase;
    quint64 calls = 0;
    QVector<qint64> samplesUs;
    qint64 totalUs = 0;
    qint64 maxUs = 0;
    bool samplesTruncated = false;  ///< 达到样本上限后只继续累计 calls/total/max
};

/// 分段汇总：count/total/mean/p50/p95/p99/max；分位数使用最近秩，不插值。
struct PhaseProfileSummary
{
    QString phase;
    quint64 calls = 0;
    qint64 totalUs = 0;
    double meanUs = 0.0;
    qint64 p50Us = 0;
    qint64 p95Us = 0;
    qint64 p99Us = 0;
    qint64 maxUs = 0;
    bool samplesTruncated = false;
};

/// 把一个阶段的原始样本汇总为可序列化结果；空样本返回 calls=0 的空汇总。
PhaseProfileSummary summarizePhaseProfile(const PhaseProfile &profile);
QJsonObject phaseProfileToJson(const PhaseProfileSummary &summary);

/// 流程运行期统计：轮次 / 每节点耗时与失败 / 进程句柄与内存。
///
/// 用途：现场连续运行（8~24h）时观测节拍是否漂移、失败率、句柄与内存是否持续增长。
/// 说明：计数器为累计值，跨轮保留；线程安全由持有者（FlowExecutor）加锁保证。
class FlowRuntimeStats
{
public:
    // ---- 流程级 ----
    quint64 rounds = 0;          ///< 已完成轮次
    quint64 failedRounds = 0;    ///< 含失败节点的轮次
    qint64  lastRoundMs = 0;     ///< 最近一轮耗时
    qint64  maxRoundMs = 0;      ///< 单轮最大耗时
    qint64  totalRoundMs = 0;    ///< 累计轮次耗时

    // ---- 进程级（最近一次采样）----
    quint64 processHandleCount = 0;      ///< 进程句柄数：持续增长通常意味着句柄泄漏
    quint64 processWorkingSetBytes = 0;  ///< 进程工作集字节数

    // ---- 节点级 ----
    QHash<QString, NodeRuntimeStat> nodes;  ///< 节点全名 -> 统计

    // ---- OP-070 分段画像（仅显式开启时非空）----
    QHash<QString, PhaseProfile> phases;

    // ---- WS-23 节拍样本（仅显式开启时记录）----
    QVector<qint64> roundMsSamples;   ///< 每轮耗时样本（ms），最多 200000 条

    void reset();

    /// 采样当前进程资源（Windows 生效；其它平台置 0）
    void sampleProcessResources();

    /// 单行摘要（日志输出用）
    QString summary() const;

    /// 平均轮次耗时（ms）
    double avgRoundMs() const;

    // ---- 记录入口（由执行器调用）----
    void onNodeExecuted(const QString &nodeName, bool success, qint64 elapsedMs);
    void onNodeSkipped(const QString &nodeName);
    void onRoundFinished(qint64 roundMs, bool hadFailure);
    /// OP-070：记录一个阶段样本（微秒）；phase 使用固定 ASCII 键，便于脚本跨版本解析。
    void onPhaseSample(const QString &phase, qint64 elapsedUs);
    /// WS-23：记录一轮耗时样本（ms），供多流程节拍波动统计；20 万条封顶。
    void onRoundSample(qint64 roundMs);

private:
    static QString formatBytes(quint64 bytes);
};
