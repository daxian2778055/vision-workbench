#pragma once

#include "FlowRunContext.h"

#include <QDateTime>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>
#include <QVector>
#include <exception>
#include <memory>

/// OP-022：类型化轮末结果。纯 QtCore 值类型，不持有 NodeBase/QWidget/FlowExecutor 指针。
/// 缺值用"键不存在"表达，不能插入 QVariant()——既有 BytePack 编码器会把无效值当成整包失败。
namespace vfp::domain {

struct RoundResult {
    /// 一次获受理的运行会话对应一个随机 UUID；跨进程、重建执行器与重启不重号。
    /// 空 runId 与 roundId=0 表示没有轮次上下文（例如同步局部执行）。
    QString runId;
    /// 本次 run 内从 1 开始的轮序号；与 executorSequence 是不同维度。
    quint64 roundId = 0;
    /// 外部触发号（GlobalTriggerManager 单调序号）；0 = 非外部触发/未提供。
    /// 与 roundId 一起用于和 PLC 触发计数对账。
    quint64 triggerId = 0;
    /// 执行器生命周期内单调递增的序号，供 FlowRoundSnapshot.sequence 和既有
    /// {round.sequence} 通信字段使用；0 表示手工构造未提供，machineValues 回退 roundId。
    quint64 executorSequence = 0;
    /// OP-033：产生本轮的配置版本（参数修订号的稳定聚合）；0 = 旧调用未提供。
    quint64 configurationVersion = 0;
    QString flowName;
    QDateTime finishedAt;
    bool passed = false;      ///< 仅算法/工件结果，不含发送回执
    bool aborted = false;
    QHash<QString, QVariant> values;   ///< "模块号.参数名" / "global.名" 机器键
    /// 本轮实际执行的模块值表（模块号→参数键值），供需要按模块消费的输出/存储适配器使用。
    QHash<int, QVariantMap> moduleVars;
    QStringList diagnostics;           ///< 原因/排空提示；不写 lastError，避免原因键计数漂移
    /// 非中止轮的最终运行判定（可能含上报入队/异步发送失败）。passed 本身仍只表示工件/算法。
    /// 该字段只供轮末输出/存储适配，不允许反向改写已冻结的 passed。
    bool finalPassed = false;
};

struct RoundDelivery {
    bool accepted = false;
    bool sendFailed = false;   ///< 与 RoundResult::passed 完全独立
    QString diagnostic;
    QString runId;
    quint64 roundId = 0;
};

class IRoundOutputPort
{
public:
    virtual ~IRoundOutputPort() = default;
    /// flow 是本轮运行上下文块（局部/手工执行可为空）：端口只可在本次调用内使用，
    /// 用于把发送失败记到本轮桶，不得保存为跨轮状态。
    virtual RoundDelivery deliver(const RoundResult &result,
                                  const std::shared_ptr<FlowRunContext> &flow) = 0;
};

/// 发送请求的轮次身份：随请求一起排队，用于把晚到的发送失败归属到发起它的那一轮。
/// 局部/手工执行没有轮次上下文时保持空 runId 与 roundId=0，调用方不得伪造。
struct SendToken {
    const void *flow = nullptr;   ///< 运行上下文块地址（仅进程内记账键，不解引用）
    QString runId;
    quint64 roundId = 0;
    bool hasRoundIdentity() const { return !runId.isEmpty() && roundId > 0; }
    /// 在请求入队时冻结身份；异步真正写入时不得再读取 FlowRunContext 的当前轮次
    /// （那时它可能已被清除或属于下一轮）。
    static SendToken fromFlow(const std::shared_ptr<FlowRunContext> &flow)
    {
        SendToken token;
        token.flow = flow.get();
        if (flow) {
            const auto identity = flow->roundIdentity();
            token.runId = identity.runId;
            token.roundId = identity.roundId;
        }
        return token;
    }
    /// 请求入口统一补全：显式 token 优先，绝不用上下文的新轮次覆盖它。
    /// 只有流程 key 与轮次身份都未提供时，才从 flow 读取当前身份；
    /// 只提供 runId/roundId 时补上 flow key，只提供流程 key 时保持无身份语义。
    static SendToken forRequest(const std::shared_ptr<FlowRunContext> &flow,
                                const SendToken &token = {})
    {
        SendToken frozen = token;
        if (!frozen.flow && flow) {
            frozen.flow = flow.get();
            if (frozen.runId.isEmpty() && frozen.roundId == 0) {
                const auto identity = flow->roundIdentity();
                frozen.runId = identity.runId;
                frozen.roundId = identity.roundId;
            }
        }
        return frozen;
    }
    /// 回执是否属于本请求：无身份请求不要求回执身份（兼容局部执行）。
    bool acceptsReceipt(const RoundDelivery &receipt) const
    {
        if (!hasRoundIdentity())
            return true;
        if (!receipt.runId.isEmpty() && receipt.runId != runId)
            return false;
        if (receipt.roundId != 0 && receipt.roundId != roundId)
            return false;
        return true;
    }
};

struct RoundDispatchSummary {
    bool passed = false;       ///< 只来自入参 result.passed
    bool sendFailed = false;   ///< 只来自回执 sendFailed
    QStringList diagnostics;
};

/// globals 为 "变量名→值"，moduleVars 为 "模块号→(参数名→值)"；保持 RoundVariableFeed 的键法。
inline RoundResult makeRoundResult(const QString &runId, quint64 roundId,
                                   const QString &flowName, bool algorithmPassed,
                                   bool aborted, const QVariantMap &globals,
                                   const QHash<int, QVariantMap> &moduleVars)
{
    RoundResult result;
    result.runId = runId;
    result.roundId = roundId;
    result.executorSequence = roundId;   // 纯领域手工构造默认两者相同；生产执行器显式覆盖
    result.flowName = flowName;
    result.finishedAt = QDateTime::currentDateTimeUtc();
    result.passed = algorithmPassed;
    result.aborted = aborted;
    result.moduleVars = moduleVars;
    for (auto it = globals.constBegin(); it != globals.constEnd(); ++it)
        result.values.insert(QStringLiteral("global.%1").arg(it.key()), it.value());
    for (auto it = moduleVars.constBegin(); it != moduleVars.constEnd(); ++it) {
        for (auto jt = it.value().constBegin(); jt != it.value().constEnd(); ++jt) {
            if (!jt.value().isValid() || jt.value().isNull())
                continue;   // 缺值不插键，不回退上轮、不补 0
            result.values.insert(QStringLiteral("%1.%2").arg(it.key()).arg(jt.key()), jt.value());
        }
    }
    return result;
}

/// 从已冻结的机器键（RoundVariableFeed/roundPayload 的产物）构造轮结果。
/// 只搬运本轮实际存在的键；不读取节点、不补默认值，避免测试或适配器手工拼模块值。
inline RoundResult makeRoundResultFromPayload(const QString &runId, quint64 roundId,
                                              const QString &flowName, bool algorithmPassed,
                                              bool aborted, const QVariantMap &payload,
                                              const QStringList &diagnostics = {},
                                              const QHash<int, QVariantMap> &moduleVars = {})
{
    RoundResult result;
    result.runId = runId;
    result.roundId = roundId;
    result.executorSequence = roundId;   // 同上：兼容既有纯值调用方，不猜测额外执行器序号
    result.flowName = flowName;
    result.finishedAt = QDateTime::currentDateTimeUtc();
    result.passed = algorithmPassed;
    result.aborted = aborted;
    result.diagnostics = diagnostics;
    result.moduleVars = moduleVars;
    result.configurationVersion =
        payload.value(QStringLiteral("round.configurationVersion")).toULongLong();
    result.triggerId = payload.value(QStringLiteral("round.triggerId")).toULongLong();
    for (auto it = payload.constBegin(); it != payload.constEnd(); ++it) {
        if (!it.value().isValid() || it.value().isNull())
            continue;
        if (it.key() == QStringLiteral("flow.name")
            || it.key() == QStringLiteral("round.sequence")
            || it.key() == QStringLiteral("round.runId")
            || it.key() == QStringLiteral("round.roundId")
            || it.key() == QStringLiteral("round.triggerId")
            || it.key() == QStringLiteral("round.configurationVersion")
            || it.key() == QStringLiteral("round.algorithmPassed"))
            continue;   // 由 machineValues 统一生成，不允许 payload 覆盖轮次元数据
        result.values.insert(it.key(), it.value());
    }
    return result;
}

inline QVariantMap machineValues(const RoundResult &result)
{
    QVariantMap values;
    for (auto it = result.values.constBegin(); it != result.values.constEnd(); ++it)
        values.insert(it.key(), it.value());
    values.insert(QStringLiteral("flow.name"), result.flowName);
    values.insert(QStringLiteral("round.sequence"),
                  QVariant::fromValue(result.executorSequence > 0
                                          ? result.executorSequence : result.roundId));
    values.insert(QStringLiteral("round.algorithmPassed"), result.passed);
    // 配置版本只在真实提供时发布（0 = 旧/手工构造的轮结果，不伪造）。
    if (result.configurationVersion > 0)
        values.insert(QStringLiteral("round.configurationVersion"),
                      QVariant::fromValue<quint64>(result.configurationVersion));
    // 只在真实轮次上下文发布身份；局部/手工执行保持缺键，不伪造空 UUID 或第 0 轮。
    if (!result.runId.isEmpty() && result.roundId > 0) {
        values.insert(QStringLiteral("round.runId"), result.runId);
        values.insert(QStringLiteral("round.roundId"),
                      QVariant::fromValue<quint64>(result.roundId));
    }
    // 外部触发号只在真实提供时发布（0 = 非外部触发/旧调用，不伪造触发号）。
    if (result.triggerId > 0)
        values.insert(QStringLiteral("round.triggerId"),
                      QVariant::fromValue<quint64>(result.triggerId));
    return values;
}

/// 端口只消费冻结的 RoundResult；回执带回 runId/roundId，便于按轮归属发送失败。
inline RoundDispatchSummary dispatchRound(
    const RoundResult &result, const QVector<std::shared_ptr<IRoundOutputPort>> &ports,
    const std::shared_ptr<FlowRunContext> &flow = {})
{
    RoundDispatchSummary summary;
    summary.passed = result.passed;   // 发送失败不得改写工件/算法判定
    for (const auto &port : ports) {
        if (!port) continue;
        try {
            const RoundDelivery delivery = port->deliver(result, flow);
            if (delivery.sendFailed)
                summary.sendFailed = true;
            if (!delivery.accepted) {
                summary.sendFailed = true;
                if (delivery.diagnostic.isEmpty())
                    summary.diagnostics.append(QStringLiteral("轮次输出端口未接受本轮结果"));
            }
            // 只有请求本身带轮次身份时才校验回执身份：局部/手工执行没有轮次，
            // 任何回执都无可比对的期望（与 SendToken::acceptsReceipt 同一口径）。
            const bool hasIdentity = !result.runId.isEmpty() && result.roundId > 0;
            if (hasIdentity && !delivery.runId.isEmpty() && delivery.runId != result.runId) {
                summary.sendFailed = true;
                summary.diagnostics.append(QStringLiteral(
                    "输出回执 runId 与本轮不一致：expected=%1 actual=%2")
                    .arg(result.runId, delivery.runId));
            }
            if (hasIdentity && delivery.roundId != 0 && delivery.roundId != result.roundId) {
                summary.sendFailed = true;
                summary.diagnostics.append(QStringLiteral(
                    "输出回执 roundId 与本轮不一致：expected=%1 actual=%2")
                    .arg(result.roundId).arg(delivery.roundId));
            }
            if (!delivery.diagnostic.isEmpty())
                summary.diagnostics.append(delivery.diagnostic);
        } catch (const std::exception &error) {
            // 一个输出端口故障不能阻断其后的存储/通信端口，也不能逃出 worker 轮末边界。
            summary.sendFailed = true;
            summary.diagnostics.append(QStringLiteral("轮次输出端口异常：%1")
                                           .arg(QString::fromLocal8Bit(error.what())));
        } catch (...) {
            summary.sendFailed = true;
            summary.diagnostics.append(QStringLiteral("轮次输出端口抛出未知异常"));
        }
    }
    return summary;
}

}   // namespace vfp::domain
