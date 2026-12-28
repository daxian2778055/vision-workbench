#include "FlowRuntimeStats.h"

#include <QJsonValue>
#include <algorithm>
#include <cmath>

#if defined(Q_OS_WIN)
#  include <windows.h>
#  include <psapi.h>
#endif

PhaseProfileSummary summarizePhaseProfile(const PhaseProfile &profile)
{
    PhaseProfileSummary summary;
    summary.phase = profile.phase;
    summary.calls = profile.calls;
    summary.totalUs = profile.totalUs;
    summary.maxUs = profile.maxUs;
    summary.samplesTruncated = profile.samplesTruncated;
    if (profile.samplesUs.isEmpty())
        return summary;

    QVector<qint64> sorted = profile.samplesUs;
    std::sort(sorted.begin(), sorted.end());
    const int count = sorted.size();
    const auto nearestRank = [count, &sorted](double ratio) -> qint64 {
        // 最近秩：rank=ceil(ratio*N)，限定在 [1,N]；N=1 时各分位相同。
        int rank = static_cast<int>(std::ceil(ratio * count));
        rank = qBound(1, rank, count);
        return sorted.at(rank - 1);
    };
    // mean/total/max 始终覆盖全部 calls；分位数只基于（可能已封顶的）保留样本。
    summary.meanUs = double(profile.totalUs) / double(profile.calls);
    summary.p50Us = nearestRank(0.50);
    summary.p95Us = nearestRank(0.95);
    summary.p99Us = nearestRank(0.99);
    summary.maxUs = profile.maxUs;
    return summary;
}

QJsonObject phaseProfileToJson(const PhaseProfileSummary &summary)
{
    return QJsonObject{
        {QStringLiteral("phase"), summary.phase},
        {QStringLiteral("calls"), qint64(summary.calls)},
        {QStringLiteral("total_us"), summary.totalUs},
        {QStringLiteral("mean_us"), summary.meanUs},
        {QStringLiteral("p50_us"), summary.p50Us},
        {QStringLiteral("p95_us"), summary.p95Us},
        {QStringLiteral("p99_us"), summary.p99Us},
        {QStringLiteral("max_us"), summary.maxUs},
        {QStringLiteral("samples_truncated"), summary.samplesTruncated},
    };
}

void FlowRuntimeStats::reset()
{
    rounds = 0;
    failedRounds = 0;
    lastRoundMs = 0;
    maxRoundMs = 0;
    totalRoundMs = 0;
    processHandleCount = 0;
    processWorkingSetBytes = 0;
    nodes.clear();
    phases.clear();
    roundMsSamples.clear();
}

void FlowRuntimeStats::sampleProcessResources()
{
#if defined(Q_OS_WIN)
    DWORD handles = 0;
    if (GetProcessHandleCount(GetCurrentProcess(), &handles)) {
        processHandleCount = handles;
    }

    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        processWorkingSetBytes = static_cast<quint64>(pmc.WorkingSetSize);
    }
#else
    // 非 Windows 暂不采样（保留字段，便于后续接入 /proc 等实现）
    processHandleCount = 0;
    processWorkingSetBytes = 0;
#endif
}

void FlowRuntimeStats::onNodeExecuted(const QString &nodeName, bool success, qint64 elapsedMs)
{
    NodeRuntimeStat &stat = nodes[nodeName];
    ++stat.executions;
    if (!success) {
        ++stat.failures;
    }
    if (elapsedMs > 0) {
        stat.totalMs += elapsedMs;
        if (elapsedMs > stat.maxMs) {
            stat.maxMs = elapsedMs;
        }
    }
}

void FlowRuntimeStats::onNodeSkipped(const QString &nodeName)
{
    ++nodes[nodeName].skipped;
}

void FlowRuntimeStats::onRoundFinished(qint64 roundMs, bool hadFailure)
{
    ++rounds;
    if (hadFailure) {
        ++failedRounds;
    }
    lastRoundMs = roundMs;
    totalRoundMs += roundMs;
    if (roundMs > maxRoundMs) {
        maxRoundMs = roundMs;
    }
}

void FlowRuntimeStats::onRoundSample(qint64 roundMs)
{
    // WS-23：20 万条封顶（与分段画像同口径），长跑画像不能自身变成无界内存增长。
    constexpr int kMaxRoundSamples = 200000;
    if (roundMsSamples.size() < kMaxRoundSamples)
        roundMsSamples.append(roundMs);
}

void FlowRuntimeStats::onPhaseSample(const QString &phase, qint64 elapsedUs)
{
    // 20 万样本/阶段封顶：长跑画像不能自身变成无界内存增长。
    constexpr int kMaxRetainedPhaseSamples = 200000;
    const qint64 sampleUs = qMax<qint64>(0, elapsedUs);
    PhaseProfile &profile = phases[phase];
    if (profile.phase.isEmpty())
        profile.phase = phase;
    ++profile.calls;
    if (profile.samplesUs.size() < kMaxRetainedPhaseSamples) {
        profile.samplesUs.append(sampleUs);
    } else {
        profile.samplesTruncated = true;
    }
    profile.totalUs += sampleUs;
    if (sampleUs > profile.maxUs)
        profile.maxUs = sampleUs;
}

double FlowRuntimeStats::avgRoundMs() const
{
    return rounds > 0 ? double(totalRoundMs) / double(rounds) : 0.0;
}

QString FlowRuntimeStats::formatBytes(quint64 bytes)
{
    const double mb = double(bytes) / (1024.0 * 1024.0);
    return QString::number(mb, 'f', 1) + QStringLiteral("MB");
}

QString FlowRuntimeStats::summary() const
{
    quint64 totalFails = 0;
    quint64 totalSkips = 0;
    QString slowestNode;
    qint64 slowestMaxMs = 0;
    for (auto it = nodes.cbegin(); it != nodes.cend(); ++it) {
        totalFails += it.value().failures;
        totalSkips += it.value().skipped;
        if (it.value().maxMs > slowestMaxMs) {
            slowestMaxMs = it.value().maxMs;
            slowestNode = it.key();
        }
    }

    QString text = QStringLiteral("rounds=%1 avg=%2ms last=%3ms max=%4ms failRounds=%5 fails=%6 skips=%7 "
                                  "handles=%8 mem=%9 nodes=%10")
                       .arg(rounds)
                       .arg(QString::number(avgRoundMs(), 'f', 1))
                       .arg(lastRoundMs)
                       .arg(maxRoundMs)
                       .arg(failedRounds)
                       .arg(totalFails)
                       .arg(totalSkips)
                       .arg(processHandleCount)
                       .arg(formatBytes(processWorkingSetBytes))
                       .arg(nodes.size());

    if (slowestMaxMs > 0) {
        text += QStringLiteral(" slowest=%1(%2ms)").arg(slowestNode).arg(slowestMaxMs);
    }
    return text;
}
