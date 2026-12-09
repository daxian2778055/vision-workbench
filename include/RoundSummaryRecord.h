#pragma once

#include "InspectionRecord.h"
#include "RoundResult.h"

#include <QString>

namespace vfp::domain {

/// 轮次汇总记录的唯一映射规则。
/// 仍然使用既有 inspection_results 表与“(整轮汇总)”节点名；
/// runId/roundId 同时写入记录值，由 AppDatabase 持久化到可空轮次列。
/// 前置条件：只用于**非中止**轮（调用方在 aborted 分支跳过；半截流程不得写成 NG/OK 汇总）。
/// timestamp 由调用方保证是轮末结算后的 UTC 时间。
inline InspectionRecord roundSummaryRecord(const RoundResult &result)
{
    const bool finalPassed = result.finalPassed;
    InspectionRecord record;
    record.flowName = result.flowName.isEmpty()
        ? QStringLiteral("(未命名流程)") : result.flowName;
    record.nodeName = kRoundSummaryNodeName;
    // finalPassed 可以包含上报入队/异步发送失败；result.passed 只是工件/算法判定。
    record.passed = finalPassed;
    record.value = finalPassed ? QStringLiteral("OK") : QStringLiteral("NG");
    // 轮末 UTC 时间：AppDatabase 批量 INSERT 会写 timestamp 列，汇总行据此可按
    // 精确轮末时刻查询/分组（普通节点行无有效 timestamp 时仍用 SQLite 默认值）。
    record.timestamp = result.finishedAt;
    record.runId = result.runId;
    record.roundId = result.roundId;
    if (hasRoundIdentity(result.runId, result.roundId)) {
        // 每轮至多一条汇总：使用由轮次身份派生的稳定 ID，重复映射/重放不会产生第二条。
        record.recordId = QStringLiteral("summary-") + QString::fromLatin1(
            QCryptographicHash::hash(result.runId.toUtf8() + '\x1f'
                                         + QByteArray::number(result.roundId),
                                     QCryptographicHash::Sha256).toHex());
    }
    return record;
}

} // namespace vfp::domain
