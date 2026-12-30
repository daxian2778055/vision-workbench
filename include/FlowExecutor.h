#pragma once

#include "InspectionRecord.h"   // 待落库的结果缓冲按值存放（瘦头：不再把 QtSql 牵进执行器）
#include "RoundResult.h"             // OP-022：轮末冻结的纯值结果（vfp_domain，仅 QtCore）
#include "RoundCapturePort.h"        // OP-041：受控采集会话边界
#include "RoundResultOutput.h"  // OP-022：轮末持久化端口

#include <QObject>
#include <QThread>
#include <QMutex>
#include <QWaitCondition>
#include <QMap>
#include <QQueue>
#include <QSharedPointer>
#include <QPointer>   // AC3：跨线程节点信号传弱句柄，节点在事件排队期间被删时自动变空
#include <QSet>
#include <QList>
#include <QPair>   // m_subFlowIOs 的元素类型（不依赖其它头间接引入）
#include <QElapsedTimer>
#include <QDateTime>
#include <QVariantMap>
#include <atomic>
#include <functional>
#include <algorithm>
#include <memory>
#include "ImageFrame.h"
#include "FlowExecutionEnums.h"   // 执行状态与运行模式（切片 C 立项书 P2a 期：自此头拆出的轻头件）
#include "FlowRunContext.h"       // 运行上下文块（切片 C 立项书 P2a 期新增件，P2b 期起承载状态与模式）
#include "FlowSceneAliveBlock.h"   // 切片 C 段二：场景存活控制块（executor 借当值场景自代的块，shared_ptr 持有）
#include "SubFlowDefs.h"   // FR15.10 运行期子流程定义（值类型；段二：collectSubFlowBodies 改吃定义副本）
#include "FlowRuntimeStats.h"
#include "NodeBase.h"   // AC3：QPointer<NodeBase> 信号参数需要完整类型
#include "FlowCachePurgeLedger.h"   // 缓存清理登记账（切片 A 抽出：账叶锁与登记列随账走）

class FlowScene;
class NodeBase;
class DataObject;
class SubFlowNode;

namespace MyProject {
class Connection;
}

using DataObjectPtr = QSharedPointer<DataObject>;
using ConstDataObjectPtr = QSharedPointer<const DataObject>;

/// 轮末值快照：跨线程投递后不再读取节点、UI 缓存或下一轮变量。
struct FlowRoundSnapshot {
    QString flowName;
    /// 执行器生命周期序号，停止后重新启动也不回退；不是 run 内 roundId。
    quint64 sequence = 0;
    /// OP-031：本轮开始时的场景绑定代次；0 表示未记录（仅供旧测试手工构造快照）。
    quint64 sceneBindingGeneration = 0;
    /// OP-033：轮首冻结的配置版本；0 表示旧测试手工快照未提供。
    quint64 configurationVersion = 0;
    /// OP-033：本轮执行代次，与本轮图像信号一致；0 表示旧测试手工快照未提供。
    quint64 executionGeneration = 0;
    /// OP-030：本轮所属启动会话；0 表示旧手工快照未提供。
    quint64 sessionGeneration = 0;
    /// 最终轮次判定：算法失败、上报未入队或发送失败都可能使其为 false。
    /// 仅供运行统计/历史记录；需要 OP-022“纯工件结果”时用 algorithmPassed。
    bool passed = false;
    /// OP-022：仅节点/算法与是否中止的判定，不含上报入队和异步发送回执。
    bool algorithmPassed = false;
    bool aborted = false;
    QDateTime finishedAt;
    QVariantMap payload;
    /// 本轮实际参与结果上报的模块键（成功或结果有效）；与 payload 同源，供 OP-022 适配，
    /// 不含 flow.name/round.* 元数据。失败节点为空表，缺值不会回退上一轮。
    QHash<int, QVariantMap> moduleVars;
    /// OP-022：worker 在轮末冻结的类型化结果，与 payload/moduleVars 同源。
    /// runId 是本次启动会话的 UUID，roundId 为 run 内序号，executorSequence
    /// 与 snapshot.sequence 相同；passed=algorithmPassed，不含上报/发送回执。
    vfp::domain::RoundResult roundResult;
};
Q_DECLARE_METATYPE(FlowRoundSnapshot)

class FlowExecutor : public QThread
{
    Q_OBJECT

public:

    using RoundReportHandler = std::function<bool(const FlowRoundSnapshot &,
                                                 const std::shared_ptr<FlowRunContext> &)>;
    /// 安装应用层上报入口；在 worker 结算本轮之前调用，不依赖 UI 的 roundFinished 消费时机。
    /// 与 setRoundOutputPorts 互斥：端口非空时轮末只走端口，避免双入队。
    void setRoundReportHandler(RoundReportHandler handler) {
        QMutexLocker locker(&m_reportHandlerMutex);
        m_roundReportHandler = std::move(handler);
    }

    /// OP-022：注入轮末输出端口（生产唯一副作用入口）。端口在 worker 轮末消费冻结
    /// RoundResult；非空时优先于 RoundReportHandler 且不并行调用后者。
    void setRoundOutputPorts(QVector<std::shared_ptr<vfp::domain::IRoundOutputPort>> ports) {
        QMutexLocker locker(&m_reportHandlerMutex);
        m_roundOutputPorts = std::move(ports);
    }

    /// OP-022：注入轮末记录持久化端口；空指针恢复默认 AppDatabase 适配器。
    /// 必须在 worker 启动前设置；端口实现由应用层持有，执行器不管理其生命周期。
    void setInspectionSink(vfp::ports::IRoundInspectionSink *sink) { m_inspectionSink = sink; }

    /// OP-041：注入受控采集会话端口；空指针关闭本轮采集结算。必须在 worker 启动前设置，
    /// 端口实现由应用层持有，shared_ptr 仅保证本轮调用期间端口对象存活。
    void setRoundCapturePort(std::shared_ptr<vfp::domain::IRoundCapturePort> port) {
        QMutexLocker locker(&m_capturePortMutex);
        m_roundCapturePort = std::move(port);
    }
    /// OP-041：取当前注入的采集会话端口（强引用，调用期间端口存活）。
    /// 相机节点经它把轮内取到的帧交给生产 FIFO；未注入时返回空。
    std::shared_ptr<vfp::domain::IRoundCapturePort> roundCapturePort() const {
        QMutexLocker locker(&m_capturePortMutex);
        return m_roundCapturePort;
    }

    /// 落库失败兜底（2026-10-30 r19 P1-1）：批次绝不静默丢——重试后仍失败就落 JSONL。
    /// 落盘路径与库同目录（inspection-spill.jsonl），现场可直接发回开发。
    static QString spillFilePath(const QString &dbPath);
    static bool spillBatchToDisk(const QString &dbPath, const QList<InspectionRecord> &batch,
                                 QString *writtenPath = nullptr, QString *error = nullptr);
    /// 构造：**不接受父对象**（U-203 期：删除权归令牌，父对象是第二条删除路径）。
    /// 析构在 C++ 里是隐式 public 的，这里刻意把它收进 private 段——直接 delete 本体的写法
    /// 因此**编译期就写不出来**，不是靠约定。
    FlowExecutor();
    void setFlowScene(FlowScene *scene);
    /// 词条切片 C P3c 期（持有面迁移）：登记本体的**生命周期令牌**。
    /// 只存**弱引用**——令牌拥有本体，令牌若被强持在执行器里就是环（本体↔令牌互等，析构永不到）
    /// ⇒ 执行器借令牌时用 lock()，令牌没了就借不到（此时本执行器已无持有者，是正常的收尾态）。
    void setLifetimeToken(const std::shared_ptr<class FlowExecutorToken> &token);
    /// 起轮结果：区分"已运行"与"deferred 未排空拒绝"，避免外部触发在状态回转窗口被误丢
    enum class StartOutcome { Started, AlreadyRunning, DeferredRejected };
    /// 最近一次 DeferredRejected 的可读原因；仅 GUI 线程读取/展示，不参与执行决策。
    QString lastStartRejectionReason() const;
    /// AH2i/AH2l：外部触发据此决定是否计数/发 triggerFired
    StartOutcome startExecution();
    /// WS-04：静默执行（只跑一轮）——连续/硬触发模式也按单轮收口，软件触发模式同 startExecution。
    StartOutcome startSingleRoundExecution();
    /// WS-04：连续执行——软件触发模式也按连续循环运行（不改流程持久化模式与相机触发模式）。
    StartOutcome startContinuousExecution();
    /// WS-04：当前会话是否为单轮/强制连续（诊断与测试用）。
    bool singleRoundSession() const { return m_singleRoundSession.load(std::memory_order_acquire); }
    bool continuousOverrideSession() const
    {
        return m_continuousOverrideSession.load(std::memory_order_acquire);
    }

    /// 非轮执行（本地同步 executeUpTo/executeFrom、GUI 手工单节点、自动预览）的统一闸门：
    /// 与 worker 轮互斥。返回 false = 当前有轮或其它执行在跑，调用方必须放弃本次执行。
    /// 登记必须先于获取任何节点执行锁，否则持执行锁再取 m_mutex 会与启动侧形成 ABBA。
    bool beginLocalExecution();
    void endLocalExecution();

    /// S9：外部触发受理。空闲→立即起一轮；忙（运行/暂停）→有界排队补跑（上限
    /// kMaxPendingExternalRounds）；超界→拒绝本笔并累计 droppedExternalRounds（"拒"可见，不再静默；
    /// 成员名保留历史拼写，实际不丢弃已入队的触发）。
    /// 返回 true = 这一笔会被执行（已起或已排队）；false = 未受理（模式不符/队列满/启动拒绝）。
    /// rejectionReason 可选：false 时返回本次调用的具体原因，true 时清空；与“最近原因”相比，
    /// 它不会被其他线程的后续触发覆盖，GTM 应优先使用该输出记录诊断。
    /// 说明：只用于"外部触发"（通讯事件/字符串/硬触发帧），界面按钮仍走 startExecution() 原语义。
    bool requestExternalRound(QString *rejectionReason = nullptr);
    /// OP-041/GTM：带外部触发号的外部触发受理（triggerId 来自 GlobalTriggerManager 单调序号，
    /// 随本轮进入 RoundCaptureContext/RoundResult 供与 PLC 计数对账；0 = 无触发号）。
    bool requestExternalRound(quint64 triggerId, QString *rejectionReason = nullptr);
    /// 最近一次外部触发未受理的可读原因；成功受理后清空。与启动拒绝原因分开保存，
    /// 避免外部触发诊断被随后的按钮启动覆盖。仅用于日志/诊断，不参与执行决策。
    QString lastExternalRoundRejectionReason() const;
    /// 待补跑轮数（界面/统计观测用）
    int pendingExternalRounds() const;
    /// 累计因超出排队上限而未受理的触发数（历史成员名，实际为“拒绝本笔”）
    quint64 droppedExternalRounds() const;
    void pauseExecution();
    void resumeExecution();
    /// 单步执行：进入步进模式并推进一个节点（未运行时从首个节点开始）
    void stepExecution();
    /// 退出单步模式（点"开始执行/继续"或切换运行模式时调用；单步入口会重新置位）
    void exitStepMode();
    void stopExecution();
    /// 停止并**在 timeoutMs 内等待工作线程真正退出**（析构与调用方销毁共用的唯一实现）。
    /// 返回 true = 线程已退出，可以安全销毁本对象；
    /// 返回 false = 线程还在跑，此时销毁本对象会让 run() 访问已释放内存（UB），
    /// 调用方必须改走"放弃销毁 / 挂 finished 自删"的泄漏保护路径（见 FlowExecutorToken 的收尾）。
    bool joinForDestroy(int timeoutMs);
    ExecutionState getState() const;

    /// P3d 期（终局撤除）：令牌收尾超时后把本体置入**可观测终态**——进程不中止。
    /// 置终态位（此后 getState 恒 Error、图编辑恒锁）＋ 写 Error ＋ 发 executionAbandoned。
    /// 本体的回收仍由令牌挂的 finished 自删路径接管（线程真退出后才删）。
    void markExecutionAbandoned(const QString &reason);
    bool isAbandoned() const { return m_abandoned.load(std::memory_order_acquire); }

    /// 应用层秩序收尾钩子（178 行软化；U-203 起挂在**令牌的放弃路径**上）：软失败时给 app
    /// 一格收好方案/冲日志，默认空 = 无操作。payload 是终局原因串。
    /// 为什么换挂点：硬中止已随析构的等待一并撤除，而「送别一格」真正该发生的地方
    /// 是放弃路径——进程继续，但这个执行器不会再被接管，方案与日志得先收好。
    static void setOrderlyStopHook(std::function<void(const QString &)> hook);
    static void invokeOrderlyStopHook(const QString &why);

    /// 图当前是否允许编辑（S1 / Phase B 小步）：只有"执行线程真在跑"或"暂停请求已受理但 worker 尚未
    /// 停进等待点"才禁止；Idle/Stopped 与"已停稳的 Paused"都允许（暂停中改图，恢复后下一轮生效）。
    bool allowsGraphEditing() const;

    /// 流程运行模式
    void setFlowMode(FlowMode mode);
    FlowMode getFlowMode() const;

    /// OP-024/032：可切换执行后端。默认 false=旧动态拓扑/激活集合；true=每轮先把场景编译成
    /// ExecutionPlan，按计划 UID 顺序执行，并按条件结果激活分支。循环/子流程仍明确拒绝。
    /// 开关在每轮轮首读取，运行中切换在下一轮生效。
    void setPlanDrivenEnabled(bool enabled) { m_planDriven.store(enabled); }
    bool planDrivenEnabled() const { return m_planDriven.load(); }
    /// 最近一轮计划编译/资格诊断（worker 写、GUI 读；仅用于状态提示与测试）。
    QString lastPlanDiagnostic() const;
    quint64 planDrivenRounds() const { return m_planDrivenRounds.load(); }
    /// OP-070：计划模式实际重建编译次数 / 计划缓存命中次数（内存诊断与测试用）。
    quint64 planCompileBuildCount() const { return m_planCompileBuilds.load(std::memory_order_relaxed); }
    quint64 planCompileCacheHitCount() const { return m_planCompileCacheHits.load(std::memory_order_relaxed); }

    /// OP-033：最近完成轮的配置版本（各参数内核正式修订号的稳定聚合）。
    /// 0 表示尚未执行过轮次；该值只用于内存诊断，不写入工程或数据库。
    quint64 lastRoundConfigurationVersion() const
    {
        return m_lastRoundConfigurationVersion.load(std::memory_order_acquire);
    }
    /// OP-033：最近一次执行代次。连续轮与每次同步局部重算都单调递增；
    /// 图像信号携带该值，供 GUI 丢弃同一执行器上迟到的旧轮/旧重算帧。
    quint64 executionGeneration() const
    {
        return m_executionGeneration.load(std::memory_order_acquire);
    }
    /// OP-030：一次 startExecution 受理对应一个 worker 会话；同一会话内的连续轮次、
    /// 外部触发补跑共享该值。0 表示从未启动，也用于兼容旧的无身份控制信号。
    quint64 sessionGeneration() const
    {
        return m_sessionGeneration.load(std::memory_order_acquire);
    }

    /// 失败中断策略：节点执行失败时是否停止整个流程（默认 true，对标 VisionMaster）
    void setStopOnFailure(bool on) { m_stopOnFailure.store(on, std::memory_order_relaxed); }
    bool stopOnFailure() const { return m_stopOnFailure.load(std::memory_order_relaxed); }

    /// 流程名称（供全局触发识别）
    void setFlowName(const QString &name) { m_flowNameMutex.lock(); m_flowName = name; m_flowNameMutex.unlock(); }
    QString flowName() const { m_flowNameMutex.lock(); const QString n = m_flowName; m_flowNameMutex.unlock(); return n; }

    /// 当前 worker 正在执行的轮次身份，供“数据记录”等直接写库节点关联同一轮。
    /// 仅发布该轮的 worker 线程可读；GUI/其它线程以及同步局部/预览/手工执行
    /// 一律返回空 runId 与 0，避免并发借用别的线程正在跑的轮次。
    vfp::domain::RoundResult currentRoundIdentity() const;

    /// 是否允许被外部触发（通讯/字符串/事件/手动）启动
    /// 硬触发模式下仅允许相机硬件触发帧门控执行，禁止外部触发
    bool canTriggerFromExternal() const
    {
        // 运行模式在块内（原子读；块是共享件，读侧不取主体锁）
        return m_runContext->flowMode() != FlowMode::HardwareTrigger;
    }

    /// 当前绑定场景；解绑后为空。worker 只在轮首图快照窗口内使用场景，UI 回调可据此验活。
    /// OP-034：仅 UI 验活/诊断，不是运行期依赖；实现借存活控制块取当值场景。
    FlowScene *flowScene() const;

    /// OP-031：每次 setFlowScene 慢路径发布递增的绑定代次。
    /// 跨线程轮末快照携带该值，UI 可拒绝“同一执行器对象已改绑新场景”的陈旧信号。
    quint64 sceneBindingGeneration() const { return m_sceneBindingGeneration.load(std::memory_order_acquire); }

    /// 返回全局唯一 FlowExecutor 实例（供各算子检查运行状态）
    static FlowExecutor *current();
    /// 返回全局「最近一个执行器」的运行上下文块（切片 C 立项书 P2c 期：算子侧兜底读面走块，
    /// 不再经执行器裸指针）——返回**一份强引用**（调用期间块必存活，读侧无悬垂）。
    static std::shared_ptr<FlowRunContext> currentContext();

    /// 可取消等待：等待 ms 毫秒，但若流程被停止/暂停会立即唤醒返回（供延时节点等阻塞算子取消等待，E4）
    bool interruptibleSleep(int ms);
    /// 连续/硬触发循环节拍间隔（ms），0 表示无额外限速（按相机/触发事件驱动，E6）
    void setLoopIntervalMs(int ms) { m_loopIntervalMs.store(qMax(0, ms), std::memory_order_relaxed); }

    // ---- 运行期统计（现场长跑诊断：轮次/耗时/失败/句柄/内存）----
    /// 取统计快照（线程安全；返回前会采样一次进程句柄数/内存，故资源字段为查询时刻值）
    FlowRuntimeStats runtimeStats() const;
    /// AH2c：按排空结果决定是否重取失败基线（纯逻辑，供回归单测驱动）
    static void reconcileSendFailureBaseline(bool deferred, bool drained, int currentCount,
                                             int *baseline, bool *deferredOut);

    /// **诊断**：执行线程当前所处阶段（含正在执行的节点模块号），供定位"worker 不退出"类挂起。
    /// 由执行线程在关键点写入两个原子变量、任意线程可读；不参与任何业务逻辑，故可在挂起时安全轮询。
    QString workerPhaseName() const;
    /// 只读查询：该节点当前是否带「输出可复用」标记（`m_validOutputs`）。
    /// 复用分支回退后该位无读者，E2 的不变量（清空输出即撤销标记）只能经此视图钉住。
    bool isOutputMarkedValid(NodeBase *node) const;
    /// 只读查询：慢路径图缓存清空计数（段四·U-217）——同场景幂等快速路不计入。
    /// 不参与任何执行决策；只供回归钉「同场景重绑不走慢路径」（切页对运行中执行器的竞态源）。
    quint64 graphCacheClearCount() const;
    /// 清零统计（例如开始长跑观测前调用）
    void resetRuntimeStats();
    /// 统计日志间隔（ms），0=不输出；默认 60000（首轮立即输出一条便于确认埋点生效）
    void setStatsLogIntervalMs(int ms);

    /// OP-070：分段画像开关。仅基准/诊断时开启；默认 false，避免生产热路径追加样本。
    /// 运行中切换只影响之后的采样；resetRuntimeStats() 会清空已采集样本。
    void setPhaseProfilingEnabled(bool enabled) { m_phaseProfiling.store(enabled); }
    bool phaseProfilingEnabled() const { return m_phaseProfiling.load(); }

    /// WS-23：每轮耗时样本开关（基准统计多流程节拍波动用）；默认 false，避免生产热路径追加样本。
    void setRoundProfilingEnabled(bool enabled) { m_roundProfiling.store(enabled); }
    bool roundProfilingEnabled() const { return m_roundProfiling.load(); }

    /// 执行从源节点到 endNode（含）的上游链路（空闲时同步执行，供右键调试）
    void executeUpTo(NodeBase *endNode);
    /// 执行从 startNode（含）到末端的下游链路
    void executeFrom(NodeBase *startNode);
    /// 单算子同步执行（GUI「执行算子」/右键「仅执行此算子」）：与 executeNode 同一参数快照、
    /// 参数引用解析、输出清空与节点信号链路，不跑上下游、不写通用检测记录；调用方须已持有
    /// beginLocalExecution() 与节点执行锁（MainWindow::executeNodeOnce 口径）。
    bool executeLocalNode(NodeBase *node);

    /// 作废 node 及其**传递下游**的缓存（输出端口 + m_nodeData + 输出变量表）。
    /// 参数改动后只重算下游时必须先调用：否则下游会读到上一轮的旧值（与 E2/P2 同类问题）。
    /// 仅应在流程空闲（Idle/Stopped）时调用。
    void invalidateDownstreamOf(NodeBase *node);

    /// S1 Stage 1b 第 2 步：删节点时**只登记**待清理的执行缓存条目，**不取图锁**。
    /// 登记账（叶子锁与登记列表）自切片 A 迁入 FlowCachePurgeLedger，锁纪律钉在该头注释；
    /// 此处仍担 moduleId 的"此刻"取值责任（入账动作归账簿）。
    void requestNodeCachePurge(NodeBase *node);

signals:
    void executionStarted(quint64 sessionGeneration = 0);
    void executionPaused(quint64 sessionGeneration = 0);
    void executionResumed(quint64 sessionGeneration = 0);
    /// 执行线程真正停进等待点（暂停请求已受理，且当前节点已跑完）——即"图已停稳、可安全改图"。
    /// 与 executionPaused 的区别：后者在点暂停的瞬间即发（当前节点可能仍在跑），不能作为改图依据。
    void executionParked(quint64 sessionGeneration = 0);
    void executionStopped(quint64 sessionGeneration = 0);
    void executionError(const QString &error, quint64 sessionGeneration = 0);
    /// worker 已确认退出且不再访问节点；与每轮 executionFinished 分开，后者在连续模式每轮发送。
    /// 主窗口只在本信号做最终按钮/超时清理，不增加轮次计数。
    void executionSessionEnded(quint64 sessionGeneration = 0);
    /// P3d 期（终局撤除）：令牌收尾超时——已放弃强杀，执行器进入可观测终态，进程继续。
    /// **不要**用本信号替代 executionStopped：后者会解锁图，而此刻工作线程可能仍在跑。
    void executionAbandoned(const QString &reason);
    /// 节点即将执行：在 node->execute() 之前 emit（参数引用解析与输出清空之后）。
    /// 只传节点指针，供需要「节点确实开始执行」这一**确定性时机**的订阅方使用
    /// （例如中止类回归测试，避免靠 qWait 猜节点是否已进入执行）。
    /// 订阅方不得在此槽内读取节点参数：此刻参数仍是本轮解析值，尚未经
    /// ParamRefRestorer 还原（与 nodeExecuted 的时序约束不同）。
    /// 与 nodeExecuted 的区别：后者在节点执行完、参数还原之后才发。
    // AC3：六个跨线程信号改传 QPointer<NodeBase> 值。节点在事件排队期间被删时
    // 自动变空，订阅方拿到的裸指针为 nullptr，不会再解引用悬垂对象。
    // 现有取 NodeBase* 的槽由 QPointer 的隐式转换继续工作，无需逐个改签名。
    void nodeExecutionStarted(QPointer<NodeBase> node);
    /// executionGeneration 标识本次节点反馈所属轮次/局部重算；0 仅兼容旧手工信号。
    void nodeExecuted(QPointer<NodeBase> node, bool success, quint64 executionGeneration = 0);
    /// 每轮完成（含连续模式）；sessionGeneration 标识所属启动会话，0 为兼容旧手工信号。
    void executionFinished(quint64 sessionGeneration = 0);
    void roundFinished(const FlowRoundSnapshot &snapshot);
    void imageReady(QPointer<NodeBase> node, const ImageFrame &image,
                    quint64 executionGeneration);
    /// 任意节点有图像输出时发出（供运行界面按节点名推送；imageReady 仍保持末端语义）
    void imageAvailable(QPointer<NodeBase> node, const ImageFrame &image,
                        quint64 executionGeneration);
    /// 流程运行模式变更（int 避免 Qt MOC 对 enum class 推导问题）
    void flowModeChanged(int mode);
    /// 单算子执行耗时信号（供性能面板接收）
    /// AH3：跨线程排队只传值，不传裸 NodeBase*；末尾 int 为模块号，供点击定位用。
    void nodeExecutionTime(const QString &nodeName, int nodeType, int moduleId, qint64 elapsedMs);
    /// 节点执行后的输出变量快照（供结果数据表；跨线程排队传递，UI 侧无需加锁读缓存）
    void nodeOutputsUpdated(QPointer<NodeBase> node, bool success, qint64 elapsedMs,
                            const QVariantMap &vars, quint64 executionGeneration = 0);
    /// 节点被跳过（未激活分支 / 循环体由 LoopNode 调度）——三态可视化用，
    /// 结果面板据此把该模块标为"跳过"（灰色），与"失败"区分开。
    /// executionGeneration 与所属轮次一致；0 仅兼容旧手工信号。
    void nodeSkipped(QPointer<NodeBase> node, const QString &reason,
                     quint64 executionGeneration = 0);
    /// 整体流程执行耗时信号
    void flowExecutionTime(qint64 totalMs);

protected:
    void run() override;

public:
    void propagateData(NodeBase *node);

    /// FR15.10 运行期子流程：同线程内联执行 caller 引用的子流程定义
    /// （由 SubFlowNode::process 在执行线程调用）。入口吃 caller 的输入数据、
    /// 出口结果回写 caller 的输出端口 0；成员失败/定义缺失/递归返回 false，
    /// 并 emit executionError 带具体原因（哪个子节点失败/递归链/未定义）。
    bool executeSubFlow(SubFlowNode *caller);

private slots:
    void markGraphStructureDirty();
    /// 节点从场景移除（删除/撤销/清空）时**登记**它在执行缓存里的待清理条目，
    /// 避免"删 A 后新建 B 复用同指针地址/同模块号"让 B 继承 A 的输出变量表（S4）。
    /// S1 Stage 1b 第 2 步：本槽**不取图锁**（只取叶子锁登记），实际清理由执行线程安全点消费
    /// （见 requestNodeCachePurge / applyPendingCachePurgesLocked）。
    void onSceneNodeRemoved(NodeBase *node);
    /// 消费待清理条目（**须在已持 m_graphCacheMutex 时调用**）：摘账走 FlowCachePurgeLedger::
    /// takePending（自带叶子锁短窗），随后 remove 三族在图锁内做。
    void applyPendingCachePurgesLocked();

protected:
    /// 析构收进 protected（U-203 期）：本体的删除权**只经 FlowExecutorToken**。
    /// 理由：析构里的「两段有界等待 + 硬中止」本来是给「绕过令牌直接 delete」兜底的——
    /// 令牌协议下这条路径不可达（令牌只在 join 成功后才 delete 本体），兜底本身就成了
    /// 全树唯一的硬中止残留。把删除权收进类型系统，兜底与中止一并撤除：超时不再中止进程，
    /// 而是走令牌的放弃路径（可观测终态 ＋ 进程继续 ＋ 线程退出后自删）。
    /// 为什么是 protected 而不是 private：private 会让**派生类无法定义**（MSVC C2282：
    /// 派生析构覆盖了不可达的基类析构），而测试侧需要「自造卡死线程」这一机制来钉
    /// joinForDestroy 的超时判定。本体类型本身仍然**从外部不可析构**（直接 delete 编译期就
    /// 写不出来，见测试侧 is_destructible 契约腿）；派生类那条孔洞由「本仓生产侧不存在
    /// 执行器派生类」兜住（普查段点名）。
    ~FlowExecutor();
    friend class FlowExecutorToken;

private:
    /// 轮末按预算释放图像输出（r19 P2-3）：每节点一帧跨轮驻留会到百 MB 级
    void releaseRoundOutputsOverBudget();
    void executeNode(NodeBase *node, bool isLastNode = false, bool planBackend = false,
                     bool persistResult = true);
    /// OP-033：轮首一次性冻结全部节点正式参数；节点执行期间不再回读用户配置。
    void beginRoundParameterSnapshot(const QList<NodeBase *> &nodes);
    /// 计算本轮配置版本（节点稳定模块号 + 参数原文/修订号的确定性哈希）。
    quint64 freezeConfigurationVersion(const QList<NodeBase *> &nodes);
    /// （178 行）应用层收尾钩子的存放位（终局中止前的送别窗，见公共区注）
    static std::function<void(const QString &)> s_orderlyStopHook;
    /// 在等待点调用（须持 m_mutex）：置位并上报 executionParked 后阻塞等待恢复；恢复后清位。
    /// 所有"可作为安全改图点"的等待点都必须走这里，否则 executionParked 会名不副实。
    void parkWhilePausedLocked();
    /// 写运行态（写块）并唤醒等待者（执行器侧的等待点与块内取消等待都走这一条路径）
    void setRunState(ExecutionState state);
    /// 最近一次节点执行是否成功（供主循环失败中断判断）
    bool m_lastNodeSuccess = true;
    /// 收集节点输出变量（供后级参数引用 {模块号.参数名}）
    void collectNodeOutputVars(NodeBase *node);
    /// 替换字符串中的 {模块号} / {模块号.参数名} 引用
    QString resolveParamRefs(const QString &raw) const;
    /// 提取参数原文中的模块引用；只返回当前活节点表内的源，未知/自引用由校验/执行显式处理。
    QSet<int> referencedModuleIds(const NodeBase *node) const;
    /// 执行前验证全部数字模块引用在本轮有可用值；失败时写 lastError/executionError 并返回 false。
    bool validateParamReferencesForExecution(NodeBase *node);
    /// 重建文本参数引用反向索引（调用方持有图缓存锁）。
    void rebuildParamReferenceIndexLocked(const QList<NodeBase *> &liveNodes);
    /// 配置修订签名：表达式变化即使不改连线，也必须使旧链拓扑缓存失效。
    quint64 parameterReferenceRevision(const QList<NodeBase *> &nodes) const;
    quint64 m_graphParameterRevision = 0;
    /// 循环执行：由 LoopNode 统一调度全部迭代（1..loopCount），主遍历已跳过循环体节点（P3）
    void executeLoop(NodeBase *loopNode, int loopCount);
    /// 识别循环体节点（按缓存拓扑序）
    QList<NodeBase *> collectLoopBody(NodeBase *loopNode) const;
    /// FR15.10 子流程：轮首收集"被引用子流程定义"的成员/边界（同循环体 P3 模式；
    /// worker 线程私有，仅执行线程访问。须在 m_loopBodyNodes 填充之后调用）
    void collectSubFlowBodies(const QList<SubFlowDef> &defs, const QList<NodeBase *> &liveNodes);
    /// P2-5：executeNode 异常出口的收口（清三类执行缓存 + 置轮失败位），
    /// 与 try 内失败分支同口径。仅执行线程调用。
    void clearNodeCachesOnException(NodeBase *node);
    /// 把按轮缓冲的节点记录批量落库（单个事务）。轮末与同步局部执行都用它（P2-B）。
    void flushPendingResults();
    /// 经 IRoundInspectionSink 交付本轮批次；失败时保留既有 JSONL 兜底与 executionError。
    void deliverPendingResults(const vfp::domain::RoundResult &round);
    /// WS-19：写库失败/队列满时落 JSONL 兜底并发 executionError（不静默丢）。
    void reportRoundStorageFailure(const QList<InspectionRecord> &batch, const QString &dbPath,
                                   const QString &detail);
    /// WS-19：报警入后台写队列；队列满退回同步写，写失败报错。
    void enqueueAlarm(const QString &module, const QString &level, const QString &message);
    /// WS-19：停止/退出时等待后台存图与写库队列写完（有界等待，超时报错）。
    void drainBackgroundWrites();
    /// 线程安全地追加一条待落库记录（执行线程与局部执行都可能调用）
    void appendPendingResult(const InspectionRecord &record);
    void resetState();
    /// 记录一个节点被跳过（未激活分支 / 循环体由外层调度），并对外发 nodeSkipped
    void recordNodeSkipped(NodeBase *node, const QString &reason);
    /// 未激活分支：清空全部逻辑输出、节点数据/变量缓存和可复用标记，再发跳过信号。
    /// 主图、循环体、子流程成员共用，防止某一调度路径遗漏清值而读到上一轮结果。
    void skipInactiveBranch(NodeBase *node);
    /// 工作线程返回当前轮所属会话；GUI 线程的局部重算/启动前错误读取最新会话。
    quint64 controlSignalSession() const;
    /// 轮次结束：累计轮次统计，并按间隔采样进程资源 + 输出统计日志
    void recordRoundFinished(qint64 roundMs);
    void disconnectFromScene();
    void connectToScene(FlowScene *scene);
    /// 从**图快照**构建「目标节点 -> 入边」索引（配合跨 run 缓存，图未变则跳过）。
    /// S1：改为吃快照的活节点表与连边表，执行期不再访问 FlowScene 的容器。
    void rebuildIncomingIndex(const QList<NodeBase *> &liveNodes,
                              const QList<MyProject::Connection *> &connections);
    /// 执行成功后按分支激活下游节点（条件节点仅激活被选中分支）
    void activateDownstream(NodeBase *node);
    /// 局部执行开始前重建激活集合：集合边界上的根可复用范围外输入，
    /// executeFrom 的起点即使有被排除的上游也必须强制执行。
    void activateLocalRoots(const QList<NodeBase *> &sorted,
                            const QSet<NodeBase *> &keep,
                            NodeBase *forcedRoot);
    /// 在已持有 m_graphCacheMutex 时调用
    bool cacheMatchesScene(const QList<NodeBase *> &nodes) const;
    /// OP-024：从本轮场景快照编译计划并映射回活节点；返回空表示不满足首片范围，
    /// diagnostic 写明应切回旧链的原因。调用方必须持有图快照，节点在本轮保持存活。
    QList<NodeBase *> compilePlanOrderedNodes(
        const QList<NodeBase *> &nodes,
        const QList<MyProject::Connection *> &connections,
        QString *diagnostic);
    /// OP-070：计划编译缓存（worker 线程独占）。键为两路独立指纹，覆盖流程名、节点顺序/指针/元数据、
    /// 参数内核修订号、输入绑定与连线拓扑；命中时复用上一轮顺序与诊断，避免每轮重建 GraphDocument 与 compilePlan。
    struct PlanCompileKey {
        quint64 primary = 0;
        quint64 secondary = 0;
        bool operator==(const PlanCompileKey &other) const
        {
            return primary == other.primary && secondary == other.secondary;
        }
    };
    struct PlanCompileCache {
        bool valid = false;
        bool success = false;
        PlanCompileKey key;
        QList<NodeBase *> sourceNodes;      ///< 命中时逐指针核对当前节点快照，防已删节点裸指针复用
        QList<NodeBase *> orderedNodes;     ///< 编译成功时的计划顺序
        QString diagnostic;                 ///< 成功时为 planVersion 摘要，失败时为完整诊断
    };
    PlanCompileKey computePlanCompileKey(const QList<NodeBase *> &nodes,
                                         const QList<MyProject::Connection *> &connections) const;
    PlanCompileCache m_planCompileCache;
    std::atomic<quint64> m_planCompileBuilds{0};
    std::atomic<quint64> m_planCompileCacheHits{0};
    /// OP-070：profiling 开启时记录一段耗时（微秒）；关闭时不读计时器、不加统计锁。
    void recordPhaseSample(const QString &phase, qint64 elapsedUs);
    /// 拓扑排序；若存在环返回 false，`outSorted` 为空（依赖已构建的 m_incoming）
    bool topologicalSort(const QList<NodeBase *> &nodes, QList<NodeBase *> &outSorted);
    bool visit(NodeBase *node, QSet<NodeBase *> &visited, QSet<NodeBase *> &tempMarked, QList<NodeBase *> &sortedNodes);

private:
    /// OP-034：场景信号连接记录（替代“按 m_scene 反查再断开”）。受 m_mutex 保护。
    QList<QMetaObject::Connection> m_sceneConnections;
    /// 场景慢路径绑定代次：切换/解绑递增，同场景幂等快速路不递增。
    std::atomic<quint64> m_sceneBindingGeneration{0};
    /// 切片 C 段二（立项书 §13.1）：场景存活控制块——随 setFlowScene 取**当值场景自代**的块
    /// （每场景一块；块随执行器的 shared_ptr 拷贝活着 ⇒ 场景先亡后墓碑与运行态仍可读，
    /// 执行线程在飞快照的借面在块读锁内，析构的 markGone 写锁被其互斥）。
    std::shared_ptr<FlowSceneAliveBlock> m_aliveBlock;
    /// 运行上下文块（切片 C 立项书 P2b 期：运行态与运行模式已改走此块）。
    /// 块是**非对象**的共享件（不持任何裸指针、其互斥量为叶子）；算子读面在 P2c 期改持它。
    std::shared_ptr<FlowRunContext> m_runContext;
    /// 词条切片 C P3c 期：本体的生命周期令牌（**弱引用**，避免本体↔令牌互持成环）。
    /// 持有面（触发面绑定、节点残余面）同样只持弱引用；取用方先 lock 出**强**副本再调方法
    /// ⇒ 调用期间本体必存活，而收尾点仍落在界面侧释放最后一个强令牌处。
    std::weak_ptr<class FlowExecutorToken> m_lifetimeToken;
    /// P3d 期（终局撤除）：收尾超时后的终态位。一旦置位不再清除——本体正在放弃路径上自删。
    std::atomic<bool> m_abandoned{false};
    std::atomic<bool> m_stopOnFailure { true };   /// 节点失败时停止流程（对标 VisionMaster 默认行为）
    std::atomic<bool> m_planDriven { false };     /// OP-024 首片：计划驱动顺序执行（默认旧链）
    std::atomic<quint64> m_planDrivenRounds { 0 };
    std::atomic<bool> m_phaseProfiling { false }; /// OP-070：分段计时开关（默认关闭）
    std::atomic<bool> m_roundProfiling { false }; /// WS-23：每轮耗时样本开关（默认关闭）
    qint64 m_queueUiNs = 0;   /// OP-070：本轮对外广播（队列/UI 事件投递）累计纳秒，worker 线程独写
    mutable QMutex m_planDiagnosticMutex;
    QString m_lastPlanDiagnostic;
    bool m_stepMode = false;       /// 单步执行模式（每执行一个节点后暂停）
    std::atomic<int> m_loopIntervalMs { 0 };      /// 连续/硬触发循环节拍间隔（ms），0=无额外限速（E6）
    std::atomic<bool> m_singleRoundSession { false };       /// WS-04：本次会话只跑一轮（静默执行）
    std::atomic<bool> m_continuousOverrideSession { false }; /// WS-04：本次会话强制连续循环（连续执行）
    /// 运行期统计（跨轮累计）
    FlowRuntimeStats m_stats;
    mutable QMutex m_statsMutex;      /// 统计读写锁（执行线程写 / 界面线程读）
    QElapsedTimer m_statsLogTimer;    /// 统计日志节流
    int m_statsLogIntervalMs = 60000; /// 统计日志间隔（ms），0=不输出
    bool m_roundHadFailure = false;
    /// 轮首的“无轮次身份”发送失败计数快照：轮末差值只覆盖局部/手工等无身份请求
    int m_sendFailuresAtRoundStart = 0;   /// 本轮是否出现失败节点（仅执行线程访问）
    /// AH2b：轮末排空超时时不推进基线；迟到失败留在已判 NG 的那一轮，不串到下一轮
    bool m_sendFailureBaselineDeferred = false;
    /// AH2h：起轮前统一处理 deferred（有界排空 + 重取基线）；false 表示旧请求仍未排空，
    /// 调用方必须拒绝/跳过本轮，不能带着旧基线启动。
    /// errorMessage 可选返回本函数产生的执行错误；调用方必须在释放 m_mutex 后发射，
    /// 因为 GUI 的 executionError 槽可能回调 allowsGraphEditing() 再次取锁。
    bool drainDeferredSendBeforeRound(QString *errorMessage = nullptr);
    /// AH2p：startExecution 的无锁包裹版本——调用方必须已持 m_mutex，供外部触发在同一把锁内
    /// 完成"状态判断 + 启动/入队"的原子决策。
    /// errorMessage 同 drainDeferredSendBeforeRound：由最外层调用方在锁外发射。
    StartOutcome startExecutionLocked(QString *errorMessage = nullptr, bool singleRound = false,
                                      bool continuousOverride = false);

    bool m_roundAborted = false;      /// 本轮是否被中途停止（仅执行线程访问）：半截流程不得计入整轮 OK
    /// 人为停止请求（界面线程置、执行线程读）：轮末据此判"中止"，而不是看 Stopped 状态
    /// ——失败停止同样是 Stopped，且被停止的算子可能自判失败（2026-10-25 复核 P2-1 残留）
    std::atomic<bool> m_userStopRequested{false};
    /// 本次 executeNode 调用是否"因人为中止而收口"（worker 线程私有）：中止不是成功，
    /// 调用点不得落 passed=1 的节点行（2026-10-25 复核 P3-1）
    bool m_lastNodeAborted = false;
    /// 本次 executeNode 是否已写过节点记录（worker 线程私有）：异常若发生在正常落库块之后，
    /// 不得再补一条失败行 —— 否则同轮同节点出现 OK+NG 两条（2026-10-25 复核 P3-2）
    bool m_nodeRecordWritten = false;

    // ---- worker 阶段观测（正式能力）：定位"worker 不退出"类挂起时可在挂起态安全轮询。
    // 执行线程在关键点写、任意线程经 workerPhaseName() 读；relaxed 原子，不参与任何业务逻辑。
    std::atomic<int> m_diagPhase {-1};    /// 当前阶段编号（见 kWorkerPhaseNames）
    std::atomic<int> m_diagNodeId {-1};   /// 正在执行的节点模块号（无则 -1）
    std::atomic<quint64> m_graphCacheClearCount {0};  /// 段四·U-217：慢路径缓存清空次数（只读视图的累加点）

    // ---- S9 外部触发排队（有界 FIFO；忙时不再静默丢弃）----
    static constexpr int kMaxPendingExternalRounds = 3;  /// 待补跑上限：有界，避免越跑越落后腿
    int m_pendingExternalRounds = 0;      /// 待补跑轮数（m_mutex 保护）
    QQueue<quint64> m_pendingTriggerIds;  /// 待补跑轮对应的外部触发号（m_mutex 保护）
    quint64 m_nextRoundTriggerId = 0;     /// 下一轮启动时取走的外部触发号（m_mutex 保护）
    quint64 m_droppedExternalRounds = 0;  /// 累计超界拒绝数（m_mutex 保护；历史成员名）
    QString m_flowName;            /// 流程名称
    mutable QMutex m_flowNameMutex;   /// GUI 改名 / worker 每节点写库读取，必须加锁
    mutable QMutex m_mutex;
    QWaitCondition m_waitCondition;
    bool m_workerParked = false;   /// worker 是否真停进等待点（m_mutex 保护；executionParked 的信号源）

    QMap<NodeBase*, QMap<int, ConstDataObjectPtr>> m_nodeData;
    /// 本轮待落库的检测结果（仅执行线程访问）：按轮缓冲，轮末用**单个事务**批量提交。
    /// 连续模式下"每节点一次自动提交"是主要固定开销（40 节点 = 40 次提交/轮）。
    ///  · m_pendingResults 由本锁保护：轮次追加在执行线程，而 executeUpTo/executeFrom
    ///    在 UI 线程也会 flush，二者在时间窗口内可并发（首检 Running/Paused 后worker才起）。
    mutable QMutex m_pendingResultsMutex;
    QList<InspectionRecord> m_pendingResults;
    /// 输出仍然有效的节点：局部执行（executeUpTo/executeFrom）时，"输出可复用"的节点
    /// （见 NodeBase::reusesCachedOutput）若仍在此集合中，就不必再跑一遍（例如重新读图）。
    /// 参数改动会经 invalidateDownstreamOf 把相关节点移出该集合。
    QHash<NodeBase*, bool> m_validOutputs;
    QQueue<NodeBase*> m_executionQueue;
    /// 执行器侧"图/执行缓存"的统一锁（S1 Stage 1：三类缓存的**全部**访问入锁）。
    /// 纪律（定稿）：
    ///  · 保护对象：m_nodeData / m_validOutputs / m_nodeOutputVars，以及图索引缓存
    ///    （m_graphStructureDirty / m_cachedSortedNodes / m_incoming / m_outgoing）；
    ///  · **锁序**：graphCacheMutex → m_mutex（setFlowScene / invalidateDownstreamOf 即此序），
    ///    严禁反向获取；跨锁调用只允许"graph 锁内取 m_mutex"，不得反过来；
    ///  · **粒度**：只在函数内开短临界区，**绝不跨越**"会再触碰上述缓存的调用"
    ///    （executeNode → propagateData / collectNodeOutputVars 即此类，故各自在自己函数内加锁，
    ///     不使用递归锁）；
    ///  · 不在本锁范围：m_activeNodes / m_loopBodyNodes
    ///    （轮次内执行线程私有；轮首构建时持本锁）、端口数据（节点自身的锁）；
    ///    m_pendingResults 改由 m_pendingResultsMutex 单独保护。
    mutable QMutex m_graphCacheMutex;
    bool m_graphStructureDirty {true};
    QList<NodeBase *> m_cachedSortedNodes;
    QHash<NodeBase *, QList<MyProject::Connection *>> m_incoming;
    QHash<NodeBase *, QList<MyProject::Connection *>> m_outgoing;  /// 源节点 -> 出边（分支激活用）
    /// 模块号 -> 节点：逻辑输入槽的订阅绑定按模块号解析（B2 单输入契约）。
    /// 与 m_incoming 同批重建，只在本轮快照的活节点表内解析。
    QHash<int, NodeBase *> m_nodesByModuleId;
    /// 文本参数引用 {模块号[.字段]} 的反向依赖：源模块 -> 引用它的节点。
    /// 与 m_incoming/m_outgoing 分开保存：引用影响执行顺序和局部重算范围，
    /// 但不是画布连线，不参与端口数据传播。
    QHash<NodeBase *, QSet<NodeBase *>> m_paramReferenceConsumers;
    QSet<NodeBase *> m_activeNodes;                                /// 本轮执行激活集合（条件分支）
    /// 本次遍历已进入 executeNode 的节点（worker 轮或 GUI 局部执行私有）。
    /// 用于避免外层拓扑遍历把已由循环/子流程内联执行过的节点再次标记为“跳过”。
    QSet<NodeBase *> m_dispatchedNodes;
    /// 模块号 -> 输出变量表（供后级参数引用 {模块号.参数名}，跨轮保留最近值）
    QHash<int, QHash<QString, QVariant>> m_nodeOutputVars;
    /// 只含本轮已执行的模块（与参数引用跨轮缓存分离）；受图缓存锁保护。
    QHash<int, QVariantMap> m_roundModuleVars;
    /// 本轮成功产出、可供下游文本参数引用的模块。失败/跳过即使在 m_roundModuleVars
    /// 留下空表或原因字段，也不能用正式参数默认值冒充本轮有效结果。
    QSet<int> m_roundReferenceableModules;
    /// OP-033：本轮参数原文快照，key 为参数内核地址。
    /// 原注释写"仅执行线程访问"已不成立：GUI 的 invalidateDownstreamOf() 也会写。
    /// 由专用叶子锁保护（不嵌套其它锁，避免与 m_mutex/图锁成环）。
    QHash<const ThreadSafeParams::Core *, ThreadSafeParams::ParamMap> m_roundParamSnapshots;
    mutable QMutex m_roundParamMutex;
    quint64 m_roundConfigurationVersion = 0;
    std::atomic<quint64> m_lastRoundConfigurationVersion{0};
    /// worker 轮次与 GUI 同步局部执行都会写；原子值供信号发射与诊断读取。
    std::atomic<quint64> m_executionGeneration{0};
    /// 启动侧在 m_mutex 内分配；worker 与 GUI 信号读取均为原子值。
    std::atomic<quint64> m_sessionGeneration{0};
    /// worker 已在最终退出判定中选择结束；QThread::isRunning() 仍为 true 时拒绝新启动，
    /// 避免 start()/wakeAll 后旧线程直接返回而吞掉请求。run 返回后 isRunning=false 可正常重启。
    std::atomic<bool> m_workerFinalizing{false};
    /// 受 m_mutex 保护：已登记的本地/手工/预览执行数。startExecutionLocked 据此拒绝启动。
    int m_localExecutionCount = 0;
    /// 一轮正在执行或结算（轮首快照后到 executionFinished 前）。与 m_workerFinalizing 不同：
    /// stop 已把状态置 Stopped、但旧节点/轮末尚未结束时也必须拒绝新会话，避免清空旧轮
    /// aborted/failure 标志或并发复位节点。executionFinished 前清除，保留该回调内的快速重启。
    std::atomic<bool> m_roundActive{false};
    mutable QMutex m_startRejectionMutex;
    QString m_lastStartRejectionReason;
    mutable QMutex m_externalRejectionMutex;
    QString m_lastExternalRejectionReason;
    quint64 m_roundSequence = 0;   // 执行器生命周期序号：worker 单写，拒绝路径也保持原消耗语义
    /// 一次 startExecutionLocked 受理对应一个 UUID 与一个新的 run 内计数。
    /// m_activeRunId 受 m_mutex 保护；worker 在会话切换时复制到局部变量。
    QString m_activeRunId;
    std::atomic<quint64> m_runRoundSequence{0};
    /// 当前轮身份：worker 在节点执行前发布，轮末交付后清空。
    /// 互斥保护 QString 与发布线程；只有该 worker 线程读取时才返回身份。
    mutable QMutex m_currentRoundIdentityMutex;
    QString m_currentRoundRunId;
    quint64 m_currentRoundId = 0;
    Qt::HANDLE m_currentRoundThreadId = nullptr;
    QMutex m_reportHandlerMutex;
    mutable QMutex m_capturePortMutex;
    std::shared_ptr<vfp::domain::IRoundCapturePort> m_roundCapturePort;
    RoundReportHandler m_roundReportHandler;
    /// OP-022：轮末输出端口；非空时轮末只走它（与 handler 不并行，单副作用入口）。
    QVector<std::shared_ptr<vfp::domain::IRoundOutputPort>> m_roundOutputPorts;
    /// 默认空 = 使用 FlowExecutor.cpp 内的 AppDatabase 生产适配器。
    vfp::ports::IRoundInspectionSink *m_inspectionSink = nullptr;
    /// 循环体节点集合（由 LoopNode 统一调度，主遍历跳过，P3）
    QSet<NodeBase *> m_loopBodyNodes;
    // ---- FR15.10 运行期子流程（worker 线程私有，语义同 m_loopBodyNodes）----
    QSet<NodeBase *> m_subFlowBodyNodes;                          /// 全部被引用定义的成员（主遍历跳过）
    QHash<QString, QList<NodeBase *>> m_subFlowMembers;           /// 定义名 → 拓扑序成员
    QHash<QString, QPair<NodeBase *, NodeBase *>> m_subFlowIOs;   /// 定义名 → 入口/出口
    QList<QString> m_subFlowCallStack;                            /// 执行中的定义名（递归保护）
    static constexpr int kMaxSubFlowDepth = 8;                    /// 嵌套深度上限
    /// 缓存清理登记账与账长相随成员迁入 FlowCachePurgeLedger（切片 A）；
    /// 纪律条款（叶子无后沿、界侧不进图锁、键用即止）钉在账簿头注释。
    FlowCachePurgeLedger m_purgeLedger;

    /// current() 可能被运行线程/界面线程并发读取，用原子变量避免数据竞争
    static std::atomic<FlowExecutor *> s_currentInstance;
    /// 「最近一个执行器」的运行上下文块（P2c 期）：与 s_currentInstance 同样的两个置位点
    /// （构造与挂场景），读侧拿**强引用**（调用期间块必存活）；写读用一把互斥量串起来
    /// （块是共享引用计数对象，其引用计数增减不可与写并发）。
    static QMutex s_currentContextMutex;
    static std::shared_ptr<FlowRunContext> s_currentContext;
};

Q_DECLARE_METATYPE(QPointer<NodeBase>)   // AC3：跨线程排队所需的元类型
