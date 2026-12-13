#pragma once

// OP-041：生产触发链使用的有界 FIFO 纯数据面。
// 与 LatestFrameQueue 的“预览只留最新一帧”不同：生产帧不允许被静默覆盖，
// 队列满时必须拒绝并入队失败计数，由上层让本轮判定失败/报警，而不是丢件后仍报 OK。
// 当前不接入 MVS 采图回调；触发号/轮次/SDK 帧号的关联由后续采集适配层负责。

#include <QByteArray>
#include <QMutex>
#include <QMutexLocker>
#include <QVector>

#include <cstdint>

struct ProductionFrame {
    quint64 sequence = 0;      ///< SDK/采集层帧号；0 是否合法由适配层约定，本类只比较顺序
    quint64 triggerId = 0;     ///< 可选触发关联；0 表示尚未关联，不在本类伪造触发号
    quint64 roundId = 0;       ///< 可选轮次关联；0 表示尚未关联，由采集适配层按触发上下文填写
    QByteArray bytes;          ///< 自有帧缓冲，入队时随值移动/复制，不共享 SDK 缓冲所有权
    int width = 0;
    int height = 0;
    int pixelType = 0;
    qint64 timestampMs = 0;
};

class ProductionFrameQueue
{
public:
    struct Stats {
        quint64 pushed = 0;       ///< 成功入队帧数
        quint64 taken = 0;        ///< 成功取出帧数
        quint64 rejectedFull = 0; ///< 队列满而拒绝的新帧数（不得当作已采集待处理）
        quint64 rejectedClosed = 0; ///< 关闭期间拒绝的新帧数（采集已停止，不得静默接受）
        quint64 gaps = 0;         ///< 与上一已见帧号（含被拒绝的）之间的前向缺口，不重复计拒绝帧
        quint64 duplicates = 0;   ///< 重复/回退帧号次数
        quint64 sdkLostPackets = 0;
        int depth = 0;            ///< 当前待处理帧数（快照）
        quint64 generation = 0;   ///< 统计纪元；clear() 递增，用于拒绝跨纪元健康差值
    };

    /// capacity 限制为 1..64，防止误配置导致无界内存；非正值回退 1，超过 64 钳到 64。
    explicit ProductionFrameQueue(int capacity = 8)
        : m_capacity(capacity > 0 ? qMin(capacity, 64) : 1)
    {
        m_frames.reserve(m_capacity);
    }

    /// 满队列返回 false 且不覆盖旧帧；调用方必须把 false 转成显式生产异常。
    bool push(const ProductionFrame &frame)
    {
        QMutexLocker locker(&m_mutex);
        if (m_closed) {
            ++m_stats.rejectedClosed;
            return false;
        }
        // 缺口/重复先按“已见帧号”判定，再决定是否入队：被拒绝的帧同样是已见帧，
        // 既不能事后重复算缺口，也不能让跳变恰好落在拒绝帧上时被吞掉。
        bool forward = true;
        if (m_hasSeen) {
            const qint64 diff = static_cast<qint64>(frame.sequence)
                              - static_cast<qint64>(m_lastSeenSequence);
            if (diff > 1)
                m_stats.gaps += static_cast<quint64>(diff - 1);
            else if (diff <= 0) {
                ++m_stats.duplicates;
                forward = false;   // 重复/回退不得把缺口基线倒回，否则下一帧会误报缺口
            }
        }
        if (forward) {
            m_lastSeenSequence = frame.sequence;
            m_hasSeen = true;
        }
        if (m_frames.size() >= m_capacity) {
            ++m_stats.rejectedFull;
            m_stats.depth = m_frames.size();
            return false;
        }
        m_lastSequence = frame.sequence;
        ++m_stats.pushed;
        m_frames.append(frame);
        m_stats.depth = m_frames.size();
        return true;
    }

    bool take(ProductionFrame *out)
    {
        QMutexLocker locker(&m_mutex);
        if (m_closed) {
            m_stats.depth = 0;
            return false;   // 关闭已排空：不得再交付任何在途帧
        }
        if (m_frames.isEmpty()) {
            m_stats.depth = 0;
            return false;
        }
        if (out)
            *out = m_frames.first();
        m_frames.removeFirst();   // 容量最多 64；如后续扩大应改为环形索引避免搬移
        ++m_stats.taken;
        m_stats.depth = m_frames.size();
        return true;
    }

    void noteSdkLostPackets(quint64 count)
    {
        QMutexLocker locker(&m_mutex);
        m_stats.sdkLostPackets += count;
    }

    /// 轮内帧健康：与轮首快照做差。任一满拒绝/缺口/重复/SDK 丢包都不得判 OK。
    /// 供采集适配层在轮末决定本轮判定；本类不接入执行器，也不改写 passed。
    struct RoundFrameHealth {
        /// since 与当前统计是否属于同一纪元。clear() 会归零累计计数，
        /// 旧快照不能继续做无符号差值；失效时 ok 必为 false。
        bool baselineValid = true;
        bool ok = false;
        quint64 rejected = 0;
        quint64 gaps = 0;
        quint64 duplicates = 0;
        quint64 sdkLost = 0;
    };
    RoundFrameHealth roundHealthSince(const Stats &since) const
    {
        QMutexLocker locker(&m_mutex);
        RoundFrameHealth health;
        if (since.generation != m_statsGeneration
            || m_stats.rejectedFull < since.rejectedFull
            || m_stats.gaps < since.gaps
            || m_stats.duplicates < since.duplicates
            || m_stats.sdkLostPackets < since.sdkLostPackets) {
            health.baselineValid = false;
            health.ok = false;
            return health;
        }
        health.rejected = m_stats.rejectedFull - since.rejectedFull;
        health.gaps = m_stats.gaps - since.gaps;
        health.duplicates = m_stats.duplicates - since.duplicates;
        health.sdkLost = m_stats.sdkLostPackets - since.sdkLostPackets;
        health.ok = health.rejected == 0 && health.gaps == 0
            && health.duplicates == 0 && health.sdkLost == 0;
        return health;
    }

    Stats stats() const
    {
        QMutexLocker locker(&m_mutex);
        Stats snapshot = m_stats;
        snapshot.depth = m_frames.size();
        snapshot.generation = m_statsGeneration;
        return snapshot;
    }

    /// 关闭采集：排空待处理帧并拒绝后续入队/取出，直到 open()。
    /// 新会话从 open() 后重新建立帧号基线，不把跨会话帧号差算成缺口。
    void close()
    {
        QMutexLocker locker(&m_mutex);
        m_closed = true;
        m_frames.clear();
        m_lastSequence = 0;
        m_lastSeenSequence = 0;
        m_hasSeen = false;
        m_stats.depth = 0;
    }
    void open()
    {
        QMutexLocker locker(&m_mutex);
        m_closed = false;
    }
    bool isClosed() const
    {
        QMutexLocker locker(&m_mutex);
        return m_closed;
    }

    void clear()
    {
        QMutexLocker locker(&m_mutex);
        m_frames.clear();
        m_lastSequence = 0;
        m_lastSeenSequence = 0;
        m_hasSeen = false;
        m_stats = Stats();
        m_stats.generation = ++m_statsGeneration;
    }

private:
    mutable QMutex m_mutex;
    int m_capacity = 1;
    quint64 m_statsGeneration = 0;   ///< clear() 递增；用于识别跨统计纪元的轮首快照
    quint64 m_lastSequence = 0;
    quint64 m_lastSeenSequence = 0;   ///< 含被拒绝帧的最后帧号（缺口判定用）
    bool m_hasSeen = false;
    bool m_closed = false;
    Stats m_stats;
    QVector<ProductionFrame> m_frames;
};
