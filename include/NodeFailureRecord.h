#pragma once

#include <QString>

namespace vfp::domain {

/// 流程失败报警正文：保留算子名，并在有 lastError 时附上本轮原因。
inline QString composeNodeFailureAlarm(const QString &nodeName,
                                       const QString &lastError,
                                       bool exceptionPath)
{
    QString message = exceptionPath
        ? QStringLiteral("算子执行异常: %1").arg(nodeName)
        : QStringLiteral("算子执行失败: %1").arg(nodeName);
    const QString reason = lastError.trimmed();
    if (!reason.isEmpty())
        message += QStringLiteral("：") + reason;
    return message;
}

/// 检查明细「值」列：成功且有输出记 OK；失败优先写 lastError，否则写 NG，避免空单元格。
/// 整轮汇总仍由 roundSummaryRecord() 写 OK/NG，不走本函数。
inline QString composeNodeInspectionValue(bool success,
                                          bool hasOutput,
                                          const QString &lastError)
{
    if (success)
        return hasOutput ? QStringLiteral("OK") : QString();
    const QString reason = lastError.trimmed();
    return reason.isEmpty() ? QStringLiteral("NG") : reason;
}

} // namespace vfp::domain
