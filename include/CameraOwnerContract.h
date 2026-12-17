#pragma once

// OP-040：相机 owner / 句柄与缓冲生命周期 / 预览与生产仲裁 / 关闭排空的离线契约与模拟器。
//
// 为什么需要它：MVS 节点当前各自持裸句柄，预览、生产检测与自动重连都可能读取同一相机；
// 关闭时如果未先停止入口并排空在途 SDK 调用就拆句柄，会产生 use-after-free；SDK 回调缓冲
// 在回调返回后即被驱动复用，直接保存其视图会让后续算法读到过期像素。
// 本类把这四条边界收口成可单测的确定性状态机（不访问真实 SDK/GUI/真实设备）：
//   1. 同一相机同一时刻只允许一个 owner 角色（预览/生产/重连统一仲裁）；
//   2. 句柄带会话世代 generation，旧世代 ticket 不得读写新会话；
//   3. beginRead 领取 ticket，commitRead 必须在回调内深拷贝自有缓冲并一次性消费 ticket，
//      abortRead 处理失败/断流；重复提交或过期 ticket 一律拒绝；
//   4. beginClose 先停止新入口与等待者；仍有在途读取时返回 DrainPending 且不释放句柄，
//      只有在途归零后 finishClose 才释放句柄并递增计数（绝不带在途任务拆句柄）。
// 真实 MVS 适配器接入是后续硬件在环步骤；本契约不宣称真机并发/驱动缓冲已验证。

#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QString>

#include <cstdint>

namespace vfp::domain {

enum class CameraConsumerRole {
    None = 0,
    Preview = 1,      ///< 预览/UI 最新帧路径（单消费者）
    Production = 2,   ///< 生产检测/触发路径（单消费者）
    Reconnect = 3     ///< 重连/参数恢复路径：取得同一把仲裁，但不读取帧
};

struct CameraOwnedFrame {
    QByteArray bytes;         ///< 自有帧缓冲；与 SDK 回调缓冲生命周期解耦
    quint64 sequence = 0;     ///< 采集层帧号
    qint64 timestampMs = 0;
    quint64 readId = 0;       ///< 对应 beginRead ticket
    quint64 generation = 0;   ///< 对应会话世代
};

/// 模拟 SDK 设备：仅持有伪句柄与一块可变缓冲，支持“回调返回后驱动复用/释放缓冲”的毒化，
/// 用来验证帧必须在回调内深拷贝，不能保留 SDK 缓冲视图。
class SimulatedSdkCamera
{
public:
    explicit SimulatedSdkCamera(quintptr handle = 1)
        : m_handle(handle) {}

    quintptr handle() const { return m_handle; }
    QByteArray &sdkBuffer() { return m_buffer; }
    const QByteArray &sdkBuffer() const { return m_buffer; }
    void poisonBuffer()
    {
        if (!m_buffer.isEmpty())
            m_buffer.fill('\xEE');
        m_released = true;
    }
    void releaseBuffer()
    {
        QByteArray().swap(m_buffer);
        m_released = true;
    }
    bool released() const { return m_released; }
    void setBuffer(const QByteArray &bytes)
    {
        m_buffer = QByteArray(bytes.constData(), bytes.size());
        m_released = false;
    }

private:
    quintptr m_handle = 0;
    QByteArray m_buffer;
    bool m_released = false;
};

class CameraOwnerArbiter
{
public:
    enum class State { Closed, Open, Draining };
    enum class CloseStatus { ClosedNow, DrainPending, AlreadyClosed, NotDraining };
    enum class CommitStatus {
        Committed,
        StaleTicket,
        DrainingDiscarded,
        LinkDownDiscarded,
        OwnerMismatch,
        EmptyBuffer
    };

    struct Ticket {
        quint64 readId = 0;
        quint64 generation = 0;
        bool isValid() const { return readId != 0 && generation != 0; }
    };

    struct Stats {
        quint64 opened = 0;
        quint64 closed = 0;
        quint64 handleReleases = 0;
        quint64 rejectedOpens = 0;
        quint64 arbitrationRejects = 0;
        quint64 leaseReleaseRejects = 0;
        quint64 rejectedReads = 0;
        quint64 readStarts = 0;
        quint64 framesCommitted = 0;
        quint64 discardedDuringDrain = 0;
        quint64 discardedLinkDown = 0;
        quint64 ownerMismatchRejects = 0;
        quint64 emptyBufferRejects = 0;
        quint64 staleTicketRejects = 0;
        quint64 abortedReads = 0;
        quint64 closeDrainPendingPolls = 0;
        quint64 linkDrops = 0;
        quint64 linkRecoveries = 0;
    };

    explicit CameraOwnerArbiter(const QString &cameraId = QString());

    QString cameraId() const;
    /// 仅 Closed 且句柄非 0 允许打开；成功开启新会话世代，旧 ticket 随之失效。
    bool open(quintptr handle);
    /// 停止入口并尝试关闭；在途读取未排空时返回 DrainPending 且保留句柄。
    CloseStatus beginClose();
    /// 排空后在途归零时释放句柄；未进入 Draining 时拒绝并保持状态不变。
    CloseStatus finishClose();
    /// 预览/生产/重连统一仲裁：同一时刻只允许一个角色/消费者持有相机。
    bool acquireConsumer(const QString &consumerId, CameraConsumerRole role);
    /// 释放 owner；仍有在途读取时拒绝（Open 与 Draining 均如此），避免消费者离开后句柄仍被回调使用。
    /// Draining 且在途已归零时允许释放：可先解除 owner 再 finishClose，但不会恢复入口或提前归还句柄。
    bool releaseConsumer(const QString &consumerId, CameraConsumerRole role);
    /// 领取在途读取票据；仅 Open、链路正常、匹配当前可读 owner 时成功。
    Ticket beginRead(const QString &consumerId, CameraConsumerRole role);
    /// 回调内提交帧：一次性消费 ticket 并深拷贝 SDK 缓冲；失败时清空 out，
    /// 关闭排空或断流期间仍消费 ticket 但丢弃帧，保证关闭能继续排空。
    CommitStatus commitRead(const Ticket &ticket, const QByteArray &sdkBuffer,
                            quint64 sequence, qint64 timestampMs,
                            CameraOwnedFrame &out);
    /// 失败/断流回调结束：一次性消费 ticket 并减少在途计数，不交付帧。
    bool abortRead(const Ticket &ticket);
    /// 断流：新读取立即拒绝；在途回调仍须 commit/abort 完成排空。
    bool markLinkDown();
    /// 重连成功：仅在 Open 且链路断开时恢复读取。
    bool markLinkUp();

    State state() const;
    bool isLinkUp() const;
    quintptr handle() const;
    quint64 generation() const;
    bool hasActiveConsumer() const;
    QString activeConsumerId() const;
    CameraConsumerRole activeRole() const;
    int inFlightReads() const;
    Stats stats() const;

private:
    struct OutstandingRead {
        quint64 generation = 0;
        QString consumerId;
        CameraConsumerRole role = CameraConsumerRole::None;
    };

    void closeLocked();

    mutable QMutex m_mutex;
    QString m_cameraId;
    State m_state = State::Closed;
    bool m_linkUp = false;
    quintptr m_handle = 0;
    quint64 m_generation = 0;
    quint64 m_nextReadId = 0;
    QString m_activeConsumer;
    CameraConsumerRole m_activeRole = CameraConsumerRole::None;
    QHash<quint64, OutstandingRead> m_outstanding;
    Stats m_stats;
};

inline CameraOwnerArbiter::CameraOwnerArbiter(const QString &cameraId)
    : m_cameraId(cameraId)
{
}

inline QString CameraOwnerArbiter::cameraId() const
{
    QMutexLocker locker(&m_mutex);
    return m_cameraId;
}

inline bool CameraOwnerArbiter::open(quintptr handle)
{
    QMutexLocker locker(&m_mutex);
    if (handle == 0 || m_state != State::Closed || !m_outstanding.isEmpty()) {
        ++m_stats.rejectedOpens;
        return false;
    }
    m_handle = handle;
    m_state = State::Open;
    m_linkUp = true;
    m_activeConsumer.clear();
    m_activeRole = CameraConsumerRole::None;
    ++m_generation;
    ++m_stats.opened;
    return true;
}

inline CameraOwnerArbiter::CloseStatus CameraOwnerArbiter::beginClose()
{
    QMutexLocker locker(&m_mutex);
    if (m_state == State::Closed)
        return CloseStatus::AlreadyClosed;
    // 先停止新 owner 与新读取入口；在途读取归零前绝不归还句柄。
    m_state = State::Draining;
    if (!m_outstanding.isEmpty()) {
        ++m_stats.closeDrainPendingPolls;
        return CloseStatus::DrainPending;
    }
    closeLocked();
    return CloseStatus::ClosedNow;
}

inline CameraOwnerArbiter::CloseStatus CameraOwnerArbiter::finishClose()
{
    QMutexLocker locker(&m_mutex);
    if (m_state == State::Closed)
        return CloseStatus::AlreadyClosed;
    if (m_state != State::Draining)
        return CloseStatus::NotDraining;
    if (!m_outstanding.isEmpty()) {
        ++m_stats.closeDrainPendingPolls;
        return CloseStatus::DrainPending;
    }
    closeLocked();
    return CloseStatus::ClosedNow;
}

inline bool CameraOwnerArbiter::acquireConsumer(const QString &consumerId, CameraConsumerRole role)
{
    QMutexLocker locker(&m_mutex);
    if (m_state != State::Open || consumerId.isEmpty()
        || role == CameraConsumerRole::None || !m_activeConsumer.isEmpty()) {
        ++m_stats.arbitrationRejects;
        return false;
    }
    m_activeConsumer = consumerId;
    m_activeRole = role;
    return true;
}

inline bool CameraOwnerArbiter::releaseConsumer(const QString &consumerId, CameraConsumerRole role)
{
    QMutexLocker locker(&m_mutex);
    if (m_state == State::Closed || consumerId.isEmpty()
        || m_activeConsumer != consumerId || m_activeRole != role
        || !m_outstanding.isEmpty()) {
        ++m_stats.leaseReleaseRejects;
        return false;
    }
    m_activeConsumer.clear();
    m_activeRole = CameraConsumerRole::None;
    return true;
}

inline CameraOwnerArbiter::Ticket CameraOwnerArbiter::beginRead(const QString &consumerId,
                                                                CameraConsumerRole role)
{
    QMutexLocker locker(&m_mutex);
    const bool readableRole = role == CameraConsumerRole::Preview
        || role == CameraConsumerRole::Production;
    if (m_state != State::Open || !m_linkUp || !readableRole
        || m_activeConsumer.isEmpty() || m_activeRole != role
        || m_activeConsumer != consumerId) {
        ++m_stats.rejectedReads;
        return Ticket();
    }
    const quint64 id = ++m_nextReadId;
    OutstandingRead outstanding;
    outstanding.generation = m_generation;
    outstanding.consumerId = consumerId;
    outstanding.role = role;
    m_outstanding.insert(id, outstanding);
    ++m_stats.readStarts;
    return Ticket{id, m_generation};
}

inline CameraOwnerArbiter::CommitStatus CameraOwnerArbiter::commitRead(
    const Ticket &ticket, const QByteArray &sdkBuffer, quint64 sequence,
    qint64 timestampMs, CameraOwnedFrame &out)
{
    out = CameraOwnedFrame();   // 失败时也不得保留上一帧/未初始化内容
    QMutexLocker locker(&m_mutex);
    auto it = m_outstanding.find(ticket.readId);
    if (ticket.readId == 0 || ticket.generation != m_generation
        || it == m_outstanding.end() || it->generation != ticket.generation) {
        ++m_stats.staleTicketRejects;
        return CommitStatus::StaleTicket;
    }
    const OutstandingRead entry = *it;
    m_outstanding.erase(it);   // 在途任务结束：无论交付还是丢弃都只消费一次
    if (m_state == State::Draining) {
        ++m_stats.discardedDuringDrain;
        return CommitStatus::DrainingDiscarded;
    }
    if (m_state != State::Open) {
        ++m_stats.staleTicketRejects;
        return CommitStatus::StaleTicket;
    }
    if (!m_linkUp) {
        ++m_stats.discardedLinkDown;
        return CommitStatus::LinkDownDiscarded;
    }
    if (m_activeRole == CameraConsumerRole::None || m_activeConsumer != entry.consumerId
        || m_activeRole != entry.role) {
        ++m_stats.ownerMismatchRejects;
        return CommitStatus::OwnerMismatch;
    }
    if (sdkBuffer.isEmpty()) {
        ++m_stats.emptyBufferRejects;
        return CommitStatus::EmptyBuffer;
    }
    // 必须深拷贝：SDK 回调返回后驱动会复用/释放原缓冲，不能保留共享视图。
    out.bytes = QByteArray(sdkBuffer.constData(), sdkBuffer.size());
    out.sequence = sequence;
    out.timestampMs = timestampMs;
    out.readId = ticket.readId;
    out.generation = ticket.generation;
    ++m_stats.framesCommitted;
    return CommitStatus::Committed;
}

inline bool CameraOwnerArbiter::abortRead(const Ticket &ticket)
{
    QMutexLocker locker(&m_mutex);
    auto it = m_outstanding.find(ticket.readId);
    if (ticket.readId == 0 || ticket.generation != m_generation
        || it == m_outstanding.end() || it->generation != ticket.generation) {
        ++m_stats.staleTicketRejects;
        return false;
    }
    m_outstanding.erase(it);
    ++m_stats.abortedReads;
    return true;
}

inline bool CameraOwnerArbiter::markLinkDown()
{
    QMutexLocker locker(&m_mutex);
    if (m_state != State::Open || !m_linkUp)
        return false;
    m_linkUp = false;
    ++m_stats.linkDrops;
    return true;
}

inline bool CameraOwnerArbiter::markLinkUp()
{
    QMutexLocker locker(&m_mutex);
    if (m_state != State::Open || m_linkUp)
        return false;
    m_linkUp = true;
    ++m_stats.linkRecoveries;
    return true;
}

inline CameraOwnerArbiter::State CameraOwnerArbiter::state() const
{
    QMutexLocker locker(&m_mutex);
    return m_state;
}

inline bool CameraOwnerArbiter::isLinkUp() const
{
    QMutexLocker locker(&m_mutex);
    return m_linkUp;
}

inline quintptr CameraOwnerArbiter::handle() const
{
    QMutexLocker locker(&m_mutex);
    return m_handle;
}

inline quint64 CameraOwnerArbiter::generation() const
{
    QMutexLocker locker(&m_mutex);
    return m_generation;
}

inline bool CameraOwnerArbiter::hasActiveConsumer() const
{
    QMutexLocker locker(&m_mutex);
    return !m_activeConsumer.isEmpty();
}

inline QString CameraOwnerArbiter::activeConsumerId() const
{
    QMutexLocker locker(&m_mutex);
    return m_activeConsumer;
}

inline CameraConsumerRole CameraOwnerArbiter::activeRole() const
{
    QMutexLocker locker(&m_mutex);
    return m_activeRole;
}

inline int CameraOwnerArbiter::inFlightReads() const
{
    QMutexLocker locker(&m_mutex);
    return m_outstanding.size();
}

inline CameraOwnerArbiter::Stats CameraOwnerArbiter::stats() const
{
    QMutexLocker locker(&m_mutex);
    return m_stats;
}

inline void CameraOwnerArbiter::closeLocked()
{
    // 仅当在途读取已归零时调用：这里才允许归还 SDK 句柄。
    m_state = State::Closed;
    m_handle = 0;
    m_linkUp = false;
    m_activeConsumer.clear();
    m_activeRole = CameraConsumerRole::None;
    ++m_stats.closed;
    ++m_stats.handleReleases;
}

} // namespace vfp::domain
