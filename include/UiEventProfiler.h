#pragma once

#include "FlowRuntimeStats.h"
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <atomic>

/// OP-070 事件种类常量：生产者（FlowExecutor）与消费者（MainWindow/面板）共用，
/// 避免两端字符串拼写漂移。只登记有消费者计时的种类；nodeExecutionStarted 没有
/// 消费者计时，noteEmit 会忽略它，不会在待配对队列里积压时间戳。
namespace UiEventKinds {
inline constexpr char NodeExecuted[] = "nodeExecuted";
inline constexpr char NodeOutputsUpdated[] = "nodeOutputsUpdated";
inline constexpr char ImageAvailable[] = "imageAvailable";
inline constexpr char ImageReady[] = "imageReady";
inline constexpr char NodeExecutionTime[] = "nodeExecutionTime";
inline constexpr char ExecutionError[] = "executionError";
inline constexpr char NodeExecutionStarted[] = "nodeExecutionStarted";
}

/// OP-070：UI 消费者侧事件画像（默认关闭）。
///
/// 生产者（FlowExecutor，worker 线程）在 emit 前调用 noteEmit(source, kind) 记下单调
/// 时间戳；消费者（MainWindow/面板，GUI 线程）在槽入口构造 UiEventScope，出口析构时记录：
///   - latency：noteEmit → 槽入口（队列等待 + 投递），按 kind 汇总；
///   - handle ：槽入口 → 槽退出（消费者线程真实处理耗时），按 kind 汇总。
/// 没有匹配发出时间戳的消费计入 orphans，不伪造 0 延迟；未消费时间戳超过上限时丢最旧并计
/// droppedPending，避免消费者停摆时长跑内存无界增长。
/// 计时只在 setEnabled(true) 期间进行；默认关闭时热路径只多一次原子读。样本上限与
/// FlowRuntimeStats 同为 200000/阶段。reset()/setEnabled() 递增会话世代：切换或复位前
/// 已在途的 scope 在出口被丢弃，不会写入新会话；reset() 仍建议在消费者排空后调用，
/// 避免复位前已发出的时间戳在复位后被消费而计为 orphan。
///
/// 配对前提（当前生产接线满足）：同一 (source, kind) 只有一个被画像消费者，且该 kind 的
/// emit 投递顺序与 noteEmit 顺序一致（同一发射线程/单一队列）。若后续增加第二个消费槽，
/// 或同一 kind 同时存在 UI 线程直连 emit 与 worker 排队事件，FIFO 时间戳会错配，需改成
/// 按事件身份配对。
/// WS-22：imageReady / imageAvailable 经 DisplayFrameMailbox 合并投递——界面卡住时同一节点
/// 只保留最新一帧，被合并掉的中间帧不会产生独立消费样本（其发出时间戳留在待配对队列里，
/// 由后续消费按 FIFO 配对或计入 droppedPending）；单帧/逐帧消费时配对语义不变。
class UiEventProfiler
{
public:
    struct Snapshot
    {
        QHash<QString, PhaseProfile> handle;   ///< kind -> 消费者处理耗时样本（us）
        QHash<QString, PhaseProfile> latency;  ///< kind -> noteEmit 到槽入口样本（us）
        QHash<QString, quint64> orphans;       ///< kind -> 无匹配发出时间戳的消费次数
        QHash<QString, quint64> pending;       ///< kind -> 当前未消费且未丢弃的发出时间戳数
        quint64 droppedPending = 0;            ///< 待配对时间戳超上限被丢弃的次数
    };

    static void setEnabled(bool enabled);
    static bool isEnabled() { return s_enabled.load(std::memory_order_relaxed); }

    /// 清空样本、待配对时间戳与孤儿/丢弃计数；调用方保证消费者线程已排空。
    static void reset();
    static void noteEmit(const void *source, const char *kind);
    /// 返回 true 表示已入栈，调用方必须在出口配对 endHandle()。
    static bool beginHandle(const void *source, const char *kind);
    static void endHandle();
    static Snapshot snapshot();

    /// OP-070 离线导出结构（schema=vfp-ui-profile-v1）：固定输出 6 个被画像 kind，
    /// 每个 kind 含 latency/handle 汇总（phase/calls/total_us/mean_us/p50_us/p95_us/
    /// p99_us/max_us/samples_truncated）、orphans、pending；顶层含 dropped_pending。
    /// 不依赖 MainWindow，可直接由测试/工具写文件；无样本时字段为 0/空值而非缺键。
    static QJsonObject snapshotToJson(const Snapshot &snapshot);

private:
    static inline std::atomic<bool> s_enabled{false};
};

/// 消费者槽入口 RAII：仅当画像开启时配对时间戳并记录处理耗时；开关关闭时无副作用。
class UiEventScope
{
public:
    UiEventScope(const void *source, const char *kind)
        : m_active(UiEventProfiler::isEnabled() && UiEventProfiler::beginHandle(source, kind))
    {
    }
    ~UiEventScope()
    {
        if (m_active)
            UiEventProfiler::endHandle();
    }
    UiEventScope(const UiEventScope &) = delete;
    UiEventScope &operator=(const UiEventScope &) = delete;

private:
    bool m_active = false;
};
