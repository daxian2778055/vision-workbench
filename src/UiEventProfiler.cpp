#include "UiEventProfiler.h"

#include <QMutex>
#include <QMutexLocker>
#include <QQueue>
#include <QVector>
#include <chrono>
#include <cstring>

namespace {

constexpr int kMaxSamplesPerKind = 200000;
constexpr int kMaxPendingPerKey = 65536;

struct State
{
    QMutex mutex;
    QHash<quint64, QQueue<qint64>> pending;   ///< kind@source -> 未消费的 emit 时间戳
    QHash<QString, PhaseProfile> handle;
    QHash<QString, PhaseProfile> latency;
    QHash<QString, quint64> orphans;
    quint64 droppedPending = 0;
    quint64 session = 0;   ///< 开关切换/复位递增，使旧会话的在途 scope 退出时不写入新会话
};

State &state()
{
    static State s;
    return s;
}

qint64 nowNs()
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

bool isMeasuredKind(const char *kind)
{
    if (!kind)
        return false;
    return std::strcmp(kind, UiEventKinds::NodeExecuted) == 0
        || std::strcmp(kind, UiEventKinds::NodeOutputsUpdated) == 0
        || std::strcmp(kind, UiEventKinds::ImageAvailable) == 0
        || std::strcmp(kind, UiEventKinds::ImageReady) == 0
        || std::strcmp(kind, UiEventKinds::NodeExecutionTime) == 0
        || std::strcmp(kind, UiEventKinds::ExecutionError) == 0;
}

quint64 kindId(const char *kind)
{
    if (std::strcmp(kind, UiEventKinds::NodeExecuted) == 0)
        return 1;
    if (std::strcmp(kind, UiEventKinds::NodeOutputsUpdated) == 0)
        return 2;
    if (std::strcmp(kind, UiEventKinds::ImageAvailable) == 0)
        return 3;
    if (std::strcmp(kind, UiEventKinds::ImageReady) == 0)
        return 4;
    if (std::strcmp(kind, UiEventKinds::NodeExecutionTime) == 0)
        return 5;
    if (std::strcmp(kind, UiEventKinds::ExecutionError) == 0)
        return 6;
    return 0;
}

quint64 pendingKey(const void *source, const char *kind)
{
    return (quint64(reinterpret_cast<quintptr>(source)) << 8) | kindId(kind);
}

QString kindNameFromId(quint64 id)
{
    switch (id) {
    case 1: return QString::fromLatin1(UiEventKinds::NodeExecuted);
    case 2: return QString::fromLatin1(UiEventKinds::NodeOutputsUpdated);
    case 3: return QString::fromLatin1(UiEventKinds::ImageAvailable);
    case 4: return QString::fromLatin1(UiEventKinds::ImageReady);
    case 5: return QString::fromLatin1(UiEventKinds::NodeExecutionTime);
    case 6: return QString::fromLatin1(UiEventKinds::ExecutionError);
    default: return QString();
    }
}

void appendSample(PhaseProfile &profile, const QString &kind, qint64 us)
{
    if (profile.phase.isEmpty())
        profile.phase = kind;
    ++profile.calls;
    profile.totalUs += us;
    if (us > profile.maxUs)
        profile.maxUs = us;
    if (profile.samplesUs.size() < kMaxSamplesPerKind)
        profile.samplesUs.append(us);
    else
        profile.samplesTruncated = true;
}

struct ActiveHandle
{
    QString kind;
    qint64 startNs = 0;
    quint64 session = 0;
};

thread_local QVector<ActiveHandle> t_activeHandles;

} // namespace

void UiEventProfiler::setEnabled(bool enabled)
{
    if (isEnabled() == enabled)
        return;
    State &s = state();
    QMutexLocker<QMutex> locker(&s.mutex);
    if (isEnabled() == enabled)
        return;
    // 开关切换在锁内完成：先丢弃在途时间戳并推进会话世代，再发布启停状态；
    // noteEmit/beginHandle/endHandle 也在同一把锁内复查状态，避免刚入队即被清掉，
    // 旧会话已入栈的 scope 在 endHandle 时因世代不匹配被丢弃。
    s.pending.clear();
    ++s.session;
    s_enabled.store(enabled, std::memory_order_relaxed);
}

void UiEventProfiler::reset()
{
    State &s = state();
    QMutexLocker<QMutex> locker(&s.mutex);
    s.pending.clear();
    s.handle.clear();
    s.latency.clear();
    s.orphans.clear();
    s.droppedPending = 0;
    ++s.session;
    t_activeHandles.clear();
}

void UiEventProfiler::noteEmit(const void *source, const char *kind)
{
    if (!isEnabled() || !source || !kind || !isMeasuredKind(kind))
        return;
    const quint64 key = pendingKey(source, kind);
    State &s = state();
    QMutexLocker<QMutex> locker(&s.mutex);
    if (!isEnabled())
        return;
    const qint64 now = nowNs();
    auto it = s.pending.find(key);
    if (it == s.pending.end())
        it = s.pending.insert(key, QQueue<qint64>());
    if (it->size() >= kMaxPendingPerKey) {
        it->dequeue();
        ++s.droppedPending;
    }
    it->enqueue(now);
}

bool UiEventProfiler::beginHandle(const void *source, const char *kind)
{
    if (!isEnabled() || !kind || !isMeasuredKind(kind))
        return false;
    const quint64 key = pendingKey(source, kind);
    const QString kindText = QString::fromLatin1(kind);
    qint64 now = 0;
    quint64 sessionAtBegin = 0;
    {
        State &s = state();
        QMutexLocker<QMutex> locker(&s.mutex);
        if (!isEnabled())
            return false;
        now = nowNs();
        sessionAtBegin = s.session;
        auto it = s.pending.find(key);
        if (it != s.pending.end() && !it->isEmpty()) {
            const qint64 emitNs = it->dequeue();
            if (it->isEmpty())
                s.pending.erase(it);
            const qint64 latencyUs = qMax<qint64>(0, now - emitNs) / 1000;
            appendSample(s.latency[kindText], kindText, latencyUs);
        } else {
            // 没有发出时间戳（如画像开启前已在途的事件）只计孤儿，不伪造 0 延迟。
            ++s.orphans[kindText];
        }
    }
    ActiveHandle active;
    active.kind = kindText;
    active.startNs = now;
    active.session = sessionAtBegin;
    t_activeHandles.push_back(active);
    return true;
}

void UiEventProfiler::endHandle()
{
    if (t_activeHandles.isEmpty())
        return;
    const ActiveHandle active = t_activeHandles.takeLast();
    const qint64 handleUs = qMax<qint64>(0, nowNs() - active.startNs) / 1000;
    State &s = state();
    QMutexLocker<QMutex> locker(&s.mutex);
    // 处理中途被关闭或开关切换/复位：不再向新会话追加旧会话开始的样本。
    if (!isEnabled() || active.session != s.session)
        return;
    appendSample(s.handle[active.kind], active.kind, handleUs);
}

UiEventProfiler::Snapshot UiEventProfiler::snapshot()
{
    State &s = state();
    QMutexLocker<QMutex> locker(&s.mutex);
    Snapshot snap;
    snap.handle = s.handle;
    snap.latency = s.latency;
    snap.orphans = s.orphans;
    snap.droppedPending = s.droppedPending;
    for (auto it = s.pending.cbegin(); it != s.pending.cend(); ++it) {
        if (it->isEmpty())
            continue;
        const QString kind = kindNameFromId(it.key() & 0xFF);
        if (!kind.isEmpty())
            snap.pending[kind] += quint64(it->size());
    }
    return snap;
}

QJsonObject UiEventProfiler::snapshotToJson(const Snapshot &snapshot)
{
    static const char *const kKinds[] = {
        UiEventKinds::NodeExecuted,
        UiEventKinds::NodeOutputsUpdated,
        UiEventKinds::ImageAvailable,
        UiEventKinds::ImageReady,
        UiEventKinds::NodeExecutionTime,
        UiEventKinds::ExecutionError,
    };
    QJsonObject kindsJson;
    for (const char *kindText : kKinds) {
        const QString kind = QString::fromLatin1(kindText);
        PhaseProfileSummary latencySummary =
            summarizePhaseProfile(snapshot.latency.value(kind));
        latencySummary.phase = kind;
        PhaseProfileSummary handleSummary =
            summarizePhaseProfile(snapshot.handle.value(kind));
        handleSummary.phase = kind;

        QJsonObject entry;
        entry.insert(QStringLiteral("latency"), phaseProfileToJson(latencySummary));
        entry.insert(QStringLiteral("handle"), phaseProfileToJson(handleSummary));
        entry.insert(QStringLiteral("orphans"),
                     qint64(snapshot.orphans.value(kind, quint64(0))));
        entry.insert(QStringLiteral("pending"),
                     qint64(snapshot.pending.value(kind, quint64(0))));
        kindsJson.insert(kind, entry);
    }
    return QJsonObject{
        {QStringLiteral("schema"), QStringLiteral("vfp-ui-profile-v1")},
        {QStringLiteral("dropped_pending"), qint64(snapshot.droppedPending)},
        {QStringLiteral("kinds"), kindsJson},
    };
}
