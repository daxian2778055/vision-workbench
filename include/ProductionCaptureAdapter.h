#pragma once

// OP-041：模拟/真实采集适配层共用的“触发上下文 → 生产 FIFO → 轮末判定”纯数据契约。
// 不依赖 MVS、相机 SDK、GUI 或 FlowExecutor；同步拉帧路径由 ProductionCapturePort 接入，
// SDK 回调入口队列（节点侧）的丢帧经 IProductionFrameSink::noteDroppedFrames 计入 SDK 丢包。

#include "ProductionFrameQueue.h"
#include "RoundResult.h"

#include <QMutex>
#include <QMutexLocker>
#include <QString>
#include <QStringList>

namespace vfp::domain {

class ProductionCaptureAdapter
{
public:
    struct CaptureContext {
        QString runId;
        quint64 roundId = 0;
        quint64 triggerId = 0;
        /// 0 表示本轮允许尚未关联触发号的模拟帧；真实硬触发应显式要求非 0。
        bool requireTriggerAssociation = true;
    };

    struct RoundSettlement {
        bool acceptedBaseline = false;
        bool identityMatched = false;
        bool ok = false;   ///< 仅采集链健康；算法 NG/发送失败仍由 RoundResult 其他字段表达
        quint64 rejected = 0;
        quint64 gaps = 0;
        quint64 duplicates = 0;
        quint64 sdkLost = 0;
        quint64 wrongAssociation = 0;
        quint64 staleLateFrames = 0;   ///< 其他 run/round 的迟到帧；拒绝但不污染当前轮判定
        quint64 missingFrames = 0;
        QStringList diagnostics;
    };

    ProductionCaptureAdapter(ProductionFrameQueue &queue, QString cameraId)
        : m_queue(queue), m_cameraId(cameraId)
    {
    }

    /// 轮首冻结上下文与队列基线。换轮必须先 finishRound，禁止沿用上一轮基线。
    bool beginRound(const CaptureContext &context)
    {
        QMutexLocker locker(&m_mutex);
        if (context.runId.isEmpty() || context.roundId == 0 || m_roundActive
            || m_queue.isClosed()
            || (context.requireTriggerAssociation && context.triggerId == 0)) {
            return false;
        }
        // OP-041：换轮前清掉任何无主残留帧，保证本轮 takeFrame 只可能拿到本轮 acceptFrame 的帧。
        m_queue.discardPending();
        m_context = context;
        m_baseline = m_queue.beginRoundMeasurement();
        m_roundActive = true;
        m_wrongAssociation = 0;
        m_staleLateFrames = 0;
        m_expectedFrames = 0;
        m_expectedFramesConfigured = false;
        return true;
    }

    /// 声明本轮应到帧数。硬触发轮必须在 finishRound 前显式声明且大于 0，
    /// 否则“触发后一帧未到”会因没有期望值而被静默放过；自由运行可不声明。
    void setExpectedFrames(quint64 count)
    {
        QMutexLocker locker(&m_mutex);
        if (!m_roundActive)
            return;
        m_expectedFrames = count;
        m_expectedFramesConfigured = true;
    }

    /// 采集回调入口：只接受当前 run/round/trigger 的帧；未知或错关联不得进入 FIFO。
    bool acceptFrame(const ProductionFrame &frame)
    {
        QMutexLocker locker(&m_mutex);
        if (!m_roundActive)
            return false;
        const bool otherRun = !frame.runId.isEmpty() && frame.runId != m_context.runId;
        const bool otherRound = frame.roundId != 0 && frame.roundId != m_context.roundId;
        if (otherRun || otherRound) {
            // 已能证明属于旧轮/其他运行会话：拒绝入队，但不把它算作本轮采集故障。
            ++m_staleLateFrames;
            return false;
        }
        const bool wrongIdentity = frame.runId != m_context.runId
            || frame.roundId != m_context.roundId;   // 缺失身份无法证明是旧帧，按当前错关联处理
        const bool wrongTrigger = m_context.requireTriggerAssociation
            && (frame.triggerId == 0 || frame.triggerId != m_context.triggerId);
        if (wrongIdentity || wrongTrigger) {
            ++m_wrongAssociation;
            return false;
        }
        return m_queue.push(frame);
    }

    /// 消费者取出一帧；FIFO 本身保持帧顺序。
    bool takeFrame(ProductionFrame *out)
    {
        QMutexLocker locker(&m_mutex);
        return m_roundActive && m_queue.take(out);
    }

    /// 中止当前采集轮（执行器早退/人为停止）：只结束适配器状态，不伪造轮末健康结算。
    void cancelRound()
    {
        QMutexLocker locker(&m_mutex);
        // 取消轮里已入队但未消费的帧属于旧轮，必须丢弃，不能留给下一轮。
        m_queue.discardPending();
        m_roundActive = false;
        m_wrongAssociation = 0;
        m_staleLateFrames = 0;
        m_expectedFrames = 0;
        m_expectedFramesConfigured = false;
    }

    /// 轮末结算：算法 passed 不被改写，采集异常只合并到 finalPassed 和诊断。
    RoundSettlement finishRound(RoundResult &result)
    {
        QMutexLocker locker(&m_mutex);
        RoundSettlement settlement;
        if (!m_roundActive) {
            settlement.diagnostics.append(QStringLiteral("生产采集轮未开始，无法结算"));
            return settlement;
        }

        auto health = m_queue.roundHealthSince(m_baseline);
        settlement.acceptedBaseline = health.baselineValid;
        settlement.rejected = health.rejected;
        settlement.gaps = health.gaps;
        settlement.duplicates = health.duplicates;
        settlement.sdkLost = health.sdkLost;
        settlement.wrongAssociation = m_wrongAssociation;
        settlement.staleLateFrames = m_staleLateFrames;
        settlement.identityMatched = result.runId == m_context.runId
            && result.roundId == m_context.roundId;

        quint64 arrivedThisRound = 0;
        if (health.baselineValid) {
            const auto current = m_queue.stats();
            // close/clear 可能发生在首次健康快照之后；纪元或累计计数回退说明基线已失效，
            // 不能用新会话的小计数做无符号差值。
            if (current.generation != m_baseline.generation
                || current.pushed < m_baseline.pushed) {
                health.baselineValid = false;
                health.ok = false;
            }
        }
        // 二次校验可能刚把基线判失效，结算回显必须与最终结论一致。
        settlement.acceptedBaseline = health.baselineValid;
        if (health.baselineValid) {
            const auto current = m_queue.stats();
            const quint64 pushed = current.pushed - m_baseline.pushed;
            // 满拒绝表示帧已到达但未被接收；不能再把同一帧重复算成“未到达”。
            arrivedThisRound = pushed + health.rejected;
        }
        if (m_expectedFrames > arrivedThisRound)
            settlement.missingFrames = m_expectedFrames - arrivedThisRound;

        QStringList problems;
        if (!settlement.identityMatched)
            problems.append(QStringLiteral("轮次结果身份与采集上下文不一致"));
        if (!health.baselineValid)
            problems.append(QStringLiteral("队列统计纪元已变化，旧轮健康基线失效"));
        if (m_context.requireTriggerAssociation
            && (!m_expectedFramesConfigured || m_expectedFrames == 0)) {
            problems.append(QStringLiteral("硬触发轮未声明有效的应到帧数"));
        }
        if (health.rejected > 0)
            problems.append(QStringLiteral("生产帧被拒绝 %1 帧").arg(health.rejected));
        if (health.gaps > 0 && m_context.requireTriggerAssociation)
            problems.append(QStringLiteral("触发生产帧号前向缺口 %1 帧").arg(health.gaps));
        if (health.duplicates > 0)
            problems.append(QStringLiteral("生产帧重复或回退 %1 次").arg(health.duplicates));
        if (health.sdkLost > 0)
            problems.append(QStringLiteral("SDK 显式丢包 %1 帧").arg(health.sdkLost));
        if (m_wrongAssociation > 0)
            problems.append(QStringLiteral("帧与当前触发/轮次错关联 %1 次")
                                .arg(m_wrongAssociation));
        if (settlement.missingFrames > 0)
            problems.append(QStringLiteral("本轮少收到有效关联帧 %1 帧")
                                .arg(settlement.missingFrames));

        settlement.ok = settlement.identityMatched && health.baselineValid
            && problems.isEmpty();
        if (!settlement.ok) {
            result.finalPassed = false;
            for (const QString &problem : problems) {
                const QString diagnostic = QStringLiteral("相机 %1：%2")
                                               .arg(m_cameraId, problem);
                if (!result.diagnostics.contains(diagnostic))
                    result.diagnostics.append(diagnostic);
                settlement.diagnostics.append(diagnostic);
            }
        }

        m_roundActive = false;
        m_wrongAssociation = 0;
        m_staleLateFrames = 0;
        m_expectedFrames = 0;
        m_expectedFramesConfigured = false;
        return settlement;
    }

    bool isRoundActive() const
    {
        QMutexLocker locker(&m_mutex);
        return m_roundActive;
    }

private:
    mutable QMutex m_mutex;   ///< 串行化 SDK 并发回调、换轮、取消与结算；队列另有自己的锁
    ProductionFrameQueue &m_queue;
    QString m_cameraId;
    CaptureContext m_context;
    ProductionFrameQueue::Stats m_baseline;
    bool m_roundActive = false;
    quint64 m_wrongAssociation = 0;
    quint64 m_staleLateFrames = 0;
    quint64 m_expectedFrames = 0;
    bool m_expectedFramesConfigured = false;
};

} // namespace vfp::domain
