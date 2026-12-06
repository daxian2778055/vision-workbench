#pragma once

#include "InspectionRecord.h"
#include "RoundResult.h"

#include <QList>
#include <QString>

/// OP-022 轮末持久化端口。执行器只交付本轮已冻结的记录批次与同一份 RoundResult，
/// 不直接决定事务/重试/落盘位置；应用层可注入真实 AppDatabase 或测试内存端口。
namespace vfp::ports {

class IRoundInspectionSink
{
public:
    virtual ~IRoundInspectionSink() = default;

    /// round 是与 records 同源的冻结轮结果（runId/roundId/algorithmPassed/finalPassed），
    /// 供端口核对批次归属；records 的最后一条（非中止轮）是由它映射出的整轮汇总。
    /// databasePath 为空表示未启用数据库，实现应返回成功且不做 IO。
    /// 返回 false 表示该端口未完成持久化，执行器随后会尝试 JSONL 兜底；
    /// detail 可为空，非空时应带可展示原因。
    virtual bool flushRoundRecords(const vfp::domain::RoundResult &round,
                                   const QString &databasePath,
                                   const QList<InspectionRecord> &records,
                                   QString *detail) = 0;
};

} // namespace vfp::ports
