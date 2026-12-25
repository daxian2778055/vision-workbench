#pragma once

// OP-041：生产采集端口——把相机节点轮内取到的帧接入 ProductionFrameQueue/Adapter，
// 并经 IRoundCapturePort 在执行器轮首/轮末建立会话与结算。
// 只做数据面与轮次结算：不调用 SDK、不访问 GUI 对象；内部互斥串行化轮次边界与帧发布。
//
// 关联口径：
//  · runId/roundId 由执行器轮首上下文给出；相机节点发布帧时带上自己读到的轮次身份，
//    与端口当前会话不一致即按错关联拒绝（不得把别轮/别流程的帧算进本轮）。
//  · triggerId 优先取执行器轮首上下文里的外部触发号（GlobalTriggerManager 单调序号，
//    用于与 PLC 触发计数对账）；无外部触发号（手动/连续轮）时由端口分配轮级关联令牌。
//    帧入队时由端口盖章，证明帧属于本轮会话。
//  · 应到帧数由相机节点取图前 beginCameraFrame 显式声明（同一消费者同轮重复声明只算一次，
//    取图失败自动重连不重复计数）；本轮未声明的通道不结算，避免条件分支跳过相机节点时误报缺帧。
//  · SDK 回调入口队列（节点侧）在触发模式下丢掉的帧（满拒绝/关闭拒绝/缺口/重复/无效帧）
//    经 noteDroppedFrames 计入该通道 SDK 丢包，轮末结算判红，不得静默报 OK。

#include "ProductionCaptureAdapter.h"
#include "ProductionFrameQueue.h"
#include "RoundCapturePort.h"

#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QString>
#include <QStringList>

#include <memory>
#include <vector>

namespace vfp::domain {

/// 相机节点向当前采集会话发布帧的接口（与 IRoundCapturePort 分开：执行器只看轮次边界，
/// 相机节点只看帧发布面）。
class IProductionFrameSink
{
public:
    virtual ~IProductionFrameSink() = default;

    /// 本轮该相机开始取图：声明应到 1 帧。同一 consumerId 同轮重复调用只声明一次。
    virtual void beginCameraFrame(const QString &cameraId, const QString &consumerId) = 0;

    /// 发布一帧相机图像。frame 的 runId/roundId 由调用方按轮次身份填写，triggerId 由端口盖章。
    /// 返回 false 时 detail 给出可读原因（无活动会话/队列满/错关联/队列关闭），调用方必须判红本轮。
    virtual bool publishCameraFrame(const QString &cameraId, const ProductionFrame &frame,
                                    QString *detail) = 0;

    /// 取回本轮已入队的帧（生产 FIFO 的消费端）；失败表示本轮没有可交付帧。
    virtual bool takeCameraFrame(const QString &cameraId, ProductionFrame *out) = 0;

    /// 上报节点入口队列（SDK 回调→节点）本轮丢掉的帧数：计入该通道 SDK 丢包，轮末判红。
    /// 无活动会话/通道未建立时忽略（局部/手工执行不进入生产结算）。
    virtual void noteDroppedFrames(const QString &cameraId, quint64 count) = 0;
};

class ProductionCapturePort final : public IRoundCapturePort, public IProductionFrameSink
{
public:
    explicit ProductionCapturePort(int queueCapacity = 8)
        : m_queueCapacity(queueCapacity > 0 ? qMin(queueCapacity, 64) : 1)
    {
    }

    /// 触发关联要求：软/硬触发流程为 true（缺帧/缺口/错关联都判红），连续模式为 false
    /// （自由运行帧号跨轮跳号不算缺口）。由应用层按流程运行模式设置。
    void setRequireTriggerAssociation(bool require)
    {
        QMutexLocker locker(&m_mutex);
        m_requireTriggerAssociation = require;
    }
    bool requireTriggerAssociation() const
    {
        QMutexLocker locker(&m_mutex);
        return m_requireTriggerAssociation;
    }

    /// 已登记的相机通道数（诊断/测试用）。
    int channelCount() const
    {
        QMutexLocker locker(&m_mutex);
        return static_cast<int>(m_channels.size());
    }

    // ---- IRoundCapturePort ----
    bool beginCaptureRound(const RoundCaptureContext &context, QString *detail) override
    {
        QMutexLocker locker(&m_mutex);
        if (m_roundActive) {
            if (detail)
                *detail = QStringLiteral("生产采集轮已在进行中，不能重复开始");
            return false;
        }
        if (context.runId.isEmpty() || context.roundId == 0) {
            if (detail)
                *detail = QStringLiteral("生产采集轮缺少 runId/roundId");
            return false;
        }
        m_context = context;
        // 外部触发号（GTM 单调序号）优先；无外部触发号时由端口分配轮级关联令牌。
        m_triggerId = context.triggerId != 0 ? context.triggerId : ++m_triggerSequence;
        for (auto &channel : m_channels) {
            if (!beginChannelLocked(*channel)) {
                for (auto &begun : m_channels) {
                    if (begun->roundBegun)
                        begun->adapter.cancelRound();
                    begun->roundBegun = false;
                    begun->armedConsumers.clear();
                    begun->expectedFrames = 0;
                }
                if (detail)
                    *detail = QStringLiteral("相机 %1 生产采集轮首失败（队列已关闭或上一轮未结算）")
                                  .arg(channel->cameraId);
                return false;
            }
        }
        m_roundActive = true;
        return true;
    }

    bool finishCaptureRound(RoundResult &result) override
    {
        QMutexLocker locker(&m_mutex);
        if (!m_roundActive) {
            result.finalPassed = false;
            const QString diagnostic = QStringLiteral("生产采集端口：采集轮未开始，无法结算");
            if (!result.diagnostics.contains(diagnostic))
                result.diagnostics.append(diagnostic);
            return false;
        }
        bool allOk = true;
        for (auto &channel : m_channels) {
            if (!channel->roundBegun)
                continue;
            if (channel->armedConsumers.isEmpty()) {
                // 本轮没有相机节点取图（条件分支跳过/节点禁用）：撤销通道会话，不伪造缺帧结论。
                channel->adapter.cancelRound();
                channel->roundBegun = false;
                channel->expectedFrames = 0;
                continue;
            }
            const auto settlement = channel->adapter.finishRound(result);
            if (!settlement.ok) {
                allOk = false;
                result.finalPassed = false;
                for (const QString &diagnostic : settlement.diagnostics) {
                    if (!result.diagnostics.contains(diagnostic))
                        result.diagnostics.append(diagnostic);
                }
            }
            channel->roundBegun = false;
            channel->armedConsumers.clear();
            channel->expectedFrames = 0;
        }
        m_roundActive = false;
        return allOk;
    }

    void cancelCaptureRound() override
    {
        QMutexLocker locker(&m_mutex);
        for (auto &channel : m_channels) {
            if (channel->roundBegun)
                channel->adapter.cancelRound();
            channel->roundBegun = false;
            channel->armedConsumers.clear();
            channel->expectedFrames = 0;
        }
        m_roundActive = false;
    }

    // ---- IProductionFrameSink ----
    void beginCameraFrame(const QString &cameraId, const QString &consumerId) override
    {
        QMutexLocker locker(&m_mutex);
        if (!m_roundActive)
            return;
        Channel *channel = ensureChannelLocked(cameraId);
        if (!channel || !channel->roundBegun)
            return;
        if (channel->armedConsumers.contains(consumerId))
            return;
        channel->armedConsumers.insert(consumerId);
        ++channel->expectedFrames;
        channel->adapter.setExpectedFrames(channel->expectedFrames);
    }

    bool publishCameraFrame(const QString &cameraId, const ProductionFrame &frame,
                            QString *detail) override
    {
        QMutexLocker locker(&m_mutex);
        if (!m_roundActive) {
            if (detail)
                *detail = QStringLiteral("生产采集会话未开始，相机 %1 的帧不能入队").arg(cameraId);
            return false;
        }
        Channel *channel = ensureChannelLocked(cameraId);
        if (!channel || !channel->roundBegun) {
            if (detail)
                *detail = QStringLiteral("相机 %1 生产采集通道未能建立").arg(cameraId);
            return false;
        }
        if (channel->armedConsumers.isEmpty()) {
            // 未显式声明就发布：按本通道本轮已激活处理，避免已入队帧逃过轮末结算。
            channel->armedConsumers.insert(QStringLiteral("publish"));
            channel->expectedFrames = 1;
            channel->adapter.setExpectedFrames(1);
        }
        ProductionFrame stamped = frame;
        stamped.triggerId = m_triggerId;
        const auto before = channel->queue.stats();
        if (channel->adapter.acceptFrame(stamped))
            return true;
        const auto after = channel->queue.stats();
        if (after.rejectedClosed > before.rejectedClosed) {
            if (detail)
                *detail = QStringLiteral("相机 %1 生产帧队列已关闭，帧被拒绝").arg(cameraId);
        } else if (after.rejectedFull > before.rejectedFull) {
            if (detail)
                *detail = QStringLiteral("相机 %1 生产帧队列已满（容量 %2），帧被拒绝")
                              .arg(cameraId)
                              .arg(m_queueCapacity);
        } else if (frame.runId.isEmpty() || frame.roundId == 0) {
            if (detail)
                *detail = QStringLiteral("相机 %1 帧缺少轮次身份（错关联），帧被拒绝")
                              .arg(cameraId);
        } else if (frame.runId != m_context.runId || frame.roundId != m_context.roundId) {
            if (detail)
                *detail = QStringLiteral("相机 %1 帧属于其他运行/轮次（迟到帧），帧被拒绝")
                              .arg(cameraId);
        } else {
            if (detail)
                *detail = QStringLiteral("相机 %1 生产帧被采集会话拒绝").arg(cameraId);
        }
        return false;
    }

    bool takeCameraFrame(const QString &cameraId, ProductionFrame *out) override
    {
        QMutexLocker locker(&m_mutex);
        if (!m_roundActive)
            return false;
        Channel *channel = findChannelLocked(cameraId);
        if (!channel || !channel->roundBegun)
            return false;
        return channel->adapter.takeFrame(out);
    }

    void noteDroppedFrames(const QString &cameraId, quint64 count) override
    {
        if (count == 0)
            return;
        QMutexLocker locker(&m_mutex);
        if (!m_roundActive)
            return;
        Channel *channel = findChannelLocked(cameraId);
        if (!channel || !channel->roundBegun)
            return;
        channel->queue.noteSdkLostPackets(count);
    }

private:
    struct Channel {
        Channel(int capacity, const QString &id)
            : cameraId(id), queue(capacity), adapter(queue, id)
        {
        }
        QString cameraId;
        ProductionFrameQueue queue;
        ProductionCaptureAdapter adapter;
        bool roundBegun = false;
        quint64 expectedFrames = 0;
        QSet<QString> armedConsumers;
    };

    Channel *findChannelLocked(const QString &cameraId) const
    {
        for (const auto &channel : m_channels) {
            if (channel->cameraId == cameraId)
                return channel.get();
        }
        return nullptr;
    }

    Channel *ensureChannelLocked(const QString &cameraId)
    {
        if (Channel *existing = findChannelLocked(cameraId))
            return existing;
        auto channel = std::make_unique<Channel>(m_queueCapacity, cameraId);
        Channel *raw = channel.get();
        m_channels.push_back(std::move(channel));
        if (m_roundActive && !beginChannelLocked(*raw))
            return nullptr;
        return raw;
    }

    bool beginChannelLocked(Channel &channel)
    {
        ProductionCaptureAdapter::CaptureContext capture;
        capture.runId = m_context.runId;
        capture.roundId = m_context.roundId;
        capture.triggerId = m_triggerId;
        capture.requireTriggerAssociation = m_requireTriggerAssociation;
        if (!channel.adapter.beginRound(capture))
            return false;
        channel.roundBegun = true;
        channel.expectedFrames = 0;
        channel.armedConsumers.clear();
        return true;
    }

    mutable QMutex m_mutex;
    int m_queueCapacity = 8;
    bool m_requireTriggerAssociation = true;
    bool m_roundActive = false;
    RoundCaptureContext m_context;
    quint64 m_triggerSequence = 0;
    quint64 m_triggerId = 0;
    std::vector<std::unique_ptr<Channel>> m_channels;
};

} // namespace vfp::domain
