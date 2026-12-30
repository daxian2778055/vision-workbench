#include <QMutex>
#include <QCoreApplication>
#include "FlowExecutor.h"
#include "CommunicationNodeBase.h"   // r19 P1-11：轮级发送失败计数
#include <QJsonDocument>
#include <QJsonObject>
#include <QFile>
#include <QThread>
#include <QTextStream>
#include <QFileInfo>
#include <QDir>
#include "FlowScene.h"
#include "UiEventProfiler.h"   // OP-070：消费者侧事件画像
#include "OpenCvThreadPolicy.h"   // WS-23：按活动流程数分配 OpenCV 线程预算
#include "SessionManager.h"   // 173 行：闸开不发新跑的外部触发 idle 位判定
#include "NodeBase.h"
#include "HalconNode.h"
#include "ConditionalNode.h"
#include "LoopNode.h"
#include "SubFlowNode.h"   // FR15.10 运行期子流程调用点
#include "NodeResultFields.h"   // U-18：判红原因字段的唯一口径（发布侧，作废侧在 HalconNode.cpp 同一个谓词）
#include "DataObject.h"
#include "Connection.h"
#include "PlanNodeFactory.h"
#include "AppLog.h"
#include <QRegularExpression>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QUuid>
#include <QRectF>
#include <limits>
#include <functional>
#include "AppDatabase.h"
#include "DbWriteQueue.h"
#include "ImageSaveQueue.h"
#include "InspectionSpill.h"
#include "GlobalVariableManager.h"
#include "GlobalTriggerManager.h"
#include "CommunicationManager.h"
#include "RoundVariableFeed.h"
#include "RecordNode.h"
#include "OutputImageNode.h"
#include "RoundSummaryRecord.h"
#include "NodeFailureRecord.h"
#include "FlowScene.h"

using namespace MyProject;

std::atomic<FlowExecutor *> FlowExecutor::s_currentInstance{nullptr};
QMutex FlowExecutor::s_currentContextMutex;
std::shared_ptr<FlowRunContext> FlowExecutor::s_currentContext;

// 旧轮节点可能在停止/重启后才返回；工作线程内的控制信号必须使用本轮捕获的会话，
// 不能读取执行器此刻的最新会话。GUI 同步局部执行不设置该值，回退到最新会话。
thread_local quint64 t_workerControlSession = 0;

FlowExecutor::FlowExecutor()
    : QThread(nullptr)
    , m_runContext(std::make_shared<FlowRunContext>())
{
    // 新上下文可能复用刚销毁执行器的地址；先清掉同 key 的遗留诊断/轮次计数。
    // 必须在任何新发送之前完成，且不能在旧执行器析构时清理，否则在途回执会重新建桶。
    CommunicationNodeBase::resetSendWriteFailureCount(m_runContext.get());
    qRegisterMetaType<FlowRoundSnapshot>();
    qRegisterMetaType<QPointer<NodeBase>>("QPointer<NodeBase>");   // AC3：跨线程节点弱句柄
    s_currentInstance = this;
    {
        // 「最近一个执行器」的上下文块：与 s_currentInstance 同样的置位点（构造即置）
        QMutexLocker locker(&s_currentContextMutex);
        s_currentContext = m_runContext;
    }

    // 全局转发连线（CM dataReceived → GTM onDataReceived）已迁到 GlobalTriggerManager 构造里
    // 建立**一次**，不再寄生在"有人建过执行器"上——此前单跑触发用例 / 载入方案后无执行器的
    // 触发路径因链路未建立而整条失效（假阴性 + 负向断言假阳性）。见 GlobalTriggerManager 构造。
    // 本执行器只接自己这一份 triggerFired（按 flowName 过滤，互不干扰）。

    // AH2m：triggerFired 只是"已受理"的通知，不再在这里二次启动。
    // 字符串/事件两条触发路径都已通过 requestExternalRound() 完成"启动或排队"的原子决策；
    // 若这里在 Idle 再 startExecution，一次触发会在补跑队列之外多跑一轮（双跑）。

    // WS-19：后台写库/兜底失败必须让操作员看见（队列连接回主线程再发 executionError）。
    // 会话传 0：晚到的写库失败不属于某一轮控制会话，不能被会话过滤吞掉。
    connect(DbWriteQueue::instance(), &DbWriteQueue::writeFailed, this,
            [this](const QString &message) {
                UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
                emit executionError(message, 0);
            });
}

/// 析构内两段有界等待（毫秒），常量本体在 FlowExecutor.h（腿座钉值可达）。
/// 一段 5s 兜底照旧；二段 15s 与令牌收尾的前置等待同量级——走到析构说明
/// 调用方已经判定线程可回收，这里只是两级兜底，不是常规出口。

std::function<void(const QString &)> FlowExecutor::s_orderlyStopHook = nullptr;

void FlowExecutor::setOrderlyStopHook(std::function<void(const QString &)> hook)
{
    s_orderlyStopHook = std::move(hook);
}

void FlowExecutor::invokeOrderlyStopHook(const QString &why)
{
    if (s_orderlyStopHook) {
        s_orderlyStopHook(why);
    }
}

bool FlowExecutor::joinForDestroy(int timeoutMs)
{
    stopExecution();
    if (!isRunning()) {
        return true;
    }
    return wait(timeoutMs);
}

FlowExecutor::~FlowExecutor()
{
    GlobalTriggerManager::instance()->unregisterExecutor(this);
    if (s_currentInstance.load() == this) {
        s_currentInstance.store(nullptr);
    }
    // U-203 期（终局撤除收尾）：本析构里原有的「两段有界等待（5s + 15s）＋ 硬中止」
    // 整段撤除。理由与新不变量：
    //   · 那段等待是给「绕过令牌直接 delete」兜底的——工作线程还活着就析构，必然
    //     use-after-free（旧实现先中止进程，是把不可逆的时序问题变成一次明确的死）。
    //   · 令牌协议（P3a/P3b）落地后，生产侧删除只经令牌，而令牌只在 join 成功后才
    //     delete 本体 ⇒ 这条兜底路径**不可达**；析构里的中止只剩「不可达兜底」这一层，
    //     而它恰好是全树唯一的硬中止残留。
    //   · 于是把删除权收进类型系统：析构私有（唯一删除者是 FlowExecutorToken）＋
    //     构造不接受父对象（父对象是第二条删除路径）⇒ 「绕过令牌直接 delete」与
    //     「栈上执行器」两种写法在**编译期**就写不出来。
    //   · 收尾语义随之归位：等待与超时处置全在令牌侧（joinForDestroy ＋ 放弃路径），
    //     超时不再中止进程，而是转入可观测终态（P3d）并让线程退出后自删。
    // 本析构因此只做「拆干净」：注销触发登记、清场景归属、清节点侧归属指针。
    disconnectFromScene();
    // S-1（第五轮审核）：本对象一出去，节点里存的归属指针必然是野指针——
    // setFlowScene(nullptr) 刻意不清（见 setFlowScene 里那段注释：节点可能转由别的执行器
    // 接管，清成空反而退回 current() 兜底），但那条理由在"执行器正在销毁"时不成立。
    // 读侧有四处（DelayNode / ScriptNode / SubFlowNode / MvsImageSourceNode），而场景通常
    // 比执行器活得久 ⇒ 这段窗口真实存在。与上面 s_currentInstance 的析构置空同一处理。
    if (FlowScene *s = flowScene()) {
        const QList<NodeBase *> liveNodes = s->nodes();
        for (NodeBase *n : liveNodes) {
            if (!n) {
                continue;
            }
            // P3c：节点侧改持**弱**令牌 ⇒ 令牌正在收尾时 lock 不到本体，不能再用
            //「ownerExecutor() == this」认身份。改用**归属块**：块是每执行器独有的共享件、
            // 节点强持，令牌收尾期间不会失效；已被别的执行器接管的节点持的是别的块，不会误清。
            if (m_runContext && n->ownerContext() == m_runContext) {
                n->setOwnerToken(nullptr);
                n->setOwnerContext(nullptr);
            }
        }
    }
}

FlowExecutor *FlowExecutor::current()
{
    return s_currentInstance;
}

std::shared_ptr<FlowRunContext> FlowExecutor::currentContext()
{
    // 读侧拿**强引用**（调用期间块必存活，读侧无悬垂）；写读用同一把互斥量串起来
    // （块是共享引用计数对象，其引用计数增减不可与写并发）。
    QMutexLocker locker(&s_currentContextMutex);
    return s_currentContext;
}

// ---- 切片 C 段二：执行线程借场景一律经存活控制块（在场借面唯一入口） ----
// 三面合同：① 售票即判走（场景亡/未绑 ⇒ 不借场景指针，票内已置空）；
// ② 票的块读锁跨快照全程 ⇒ 场景析构的 markGone 写锁被挡（析构等在飞快照完成，不并发）；
// ③ 未借到一律返回空句柄，调用方各自走显式退化路径（run 报错＋停轮；UI 路径静默返回）。
static FlowScene::GraphSnapshotGuard captureViaAliveBlock(
    const std::shared_ptr<FlowSceneAliveBlock> &block,
    QList<SubFlowDef> *outSubFlowDefs = nullptr)
{
    std::shared_ptr<FlowSceneAliveBlock> owned = block;   // 增可在任何时机（纯原子加）：
    // 借出的 shared_ptr 拷贝先到手、才碰块——GUI 线程换绑场景时成员可被整体替换，旧块随
    // 最后一个引用收核；票在手上时块必须活着（票持锁 ⇒ 块锁不得悬，否则收核即悬锁）。
    if (!owned) {
        return FlowScene::GraphSnapshotGuard();
    }
    FlowSceneAliveBlock::CaptureTicket ticket = owned->acquireForCapture();
    FlowScene *scene = ticket.scene();
    if (scene == nullptr) {
        return FlowScene::GraphSnapshotGuard();
    }
    // 二读同窗：子流程定义副本与拓扑快照的两笔场景读都放进票的块读锁窗（场所在窗内必活）。
    if (outSubFlowDefs)
        *outSubFlowDefs = scene->subFlows();
    return scene->captureGraphSnapshot();
}

FlowScene *FlowExecutor::flowScene() const
{
    // OP-034：仅 UI 验活/诊断，非运行期依赖。短锁抄块副本后再借票；锁序
    // m_mutex → 块锁（叶子）。外部调用点拿不到私有的 m_mutex，唯一内部调用点在
    // 析构里且此前已释放锁，故不会自锁。
    std::shared_ptr<FlowSceneAliveBlock> block;
    {
        QMutexLocker locker(&m_mutex);
        block = m_aliveBlock;
    }
    if (!block)
        return nullptr;
    FlowSceneAliveBlock::CaptureTicket ticket = block->acquireForCapture();
    return ticket.alive() ? ticket.scene() : nullptr;
}

void FlowExecutor::disconnectFromScene()
{
    QList<QMetaObject::Connection> connections;
    {
        QMutexLocker locker(&m_mutex);
        connections.swap(m_sceneConnections);
    }
    for (const QMetaObject::Connection &connection : connections)
        QObject::disconnect(connection);
}

namespace {
/// 诊断阶段名（下标与 FlowExecutor::m_diagPhase 的写入点一致）
const char *const kWorkerPhaseNames[] = {
    "未设置",                 // 0
    "轮首：取快照前",          // 1
    "轮首：已取快照，进图锁前", // 2
    "图锁：等锁或锁内",        // 3
    "已排序：节点循环前",      // 4
    "节点循环中（执行节点）",  // 5
    "轮末：落库前",            // 6
    "轮末：落库后/统计前",      // 7
    "轮末：统计后/发信号前",    // 8
    "轮末：信号后（节拍/回转）", // 9
};

/// 框架级「模块结果」公共字段：耗时由执行器统一给出（算子不必逐个计时），
/// 矩形 ROI 的检测区域也由执行器按 geometryRoi() 统一回写。
/// 具体算子的 resultDisplayFields() 只声明字段，不负责这些通用值。
void injectCommonResultVars(NodeBase *node, qint64 elapsedMs, QVariantMap *vars)
{
    if (!node || !vars)
        return;
    // 与 NodeBase::execute() 里的「结果显示 → 结果判断」共用同一份字段取值：
    // 否则条件引用的 elapsedMs / roi* 与「当前结果」面板显示的可能不是同一个值
    // （旧实现在这里另算一份，卡尺又自己往 m_params 写了同名 roiCenterX）。
    const QVariantMap common = node->commonResultFields(elapsedMs);
    for (auto it = common.cbegin(); it != common.cend(); ++it)
        vars->insert(it.key(), it.value());
}

/// OP-062 调试链：节点本轮失败原因（供停止流程/错误消息定位）。
/// 优先 lastError；判 NG 但结果有效的算子把原因写在 judgeNote 等 *Note 字段，
/// 这里按 NodeResultFields.h 的同一口径回退取第一条非空原因，消息不再只说「执行失败」。
QString nodeFailureReason(NodeBase *node)
{
    if (!node)
        return QString();
    const QString lastError = node->getParam(QStringLiteral("lastError")).toString().trimmed();
    if (!lastError.isEmpty())
        return lastError;
    const QList<QString> keys = node->getAllParamNames();
    for (const QString &key : keys) {
        if (!isNodeReasonKey(key) || key == QLatin1String("lastError"))
            continue;
        const QString reason = node->getParam(key).toString().trimmed();
        if (!reason.isEmpty())
            return reason;
    }
    return QString();
}
} // namespace

QString FlowExecutor::workerPhaseName() const
{
    const int p = m_diagPhase.load(std::memory_order_relaxed);
    const int nid = m_diagNodeId.load(std::memory_order_relaxed);
    const int count = int(sizeof(kWorkerPhaseNames) / sizeof(kWorkerPhaseNames[0]));
    if (p < 0 || p >= count) {
        return QStringLiteral("未设置");
    }
    QString s = QString::fromUtf8(kWorkerPhaseNames[p]);
    if (nid >= 0) {
        s += QStringLiteral("(节点模块 %1)").arg(nid);
    }
    return s;
}

/// 「输出可复用」标记的只读视图（E2 回归用）。
/// 该标记自增量复用分支回退后**没有任何读者**，故 E2 的不变量（清空输出即撤销标记）
/// 无法从外部行为观察到——没有本 accessor 就只能"改了但钉不住"。不参与任何执行决策。
bool FlowExecutor::isOutputMarkedValid(NodeBase *node) const
{
    QMutexLocker locker(&m_graphCacheMutex);
    return m_validOutputs.value(node, false);
}

/// 「图缓存清空次数」只读视图（段四·U-217 回归用）：慢路径每清一次 +1；
/// 同场景幂等快速路不计入。只供座腿钉「同场景重绑不走慢路径」——不参与任何执行决策。
quint64 FlowExecutor::graphCacheClearCount() const
{
    return m_graphCacheClearCount.load(std::memory_order_relaxed);
}

void FlowExecutor::onSceneNodeRemoved(NodeBase *node)
{
    // S1 Stage 1b 第 2 步定稿：本槽**只登记、不清理**。
    // 历史（留档）：本槽曾长期留空——在 GUI 线程直接改三类缓存会与执行线程的无锁写并发（堆损坏）；
    // 而"恢复立即清理"的首次尝试（Stage 1b 初版）又因 "GUI：场景锁 → 图锁" 与
    // "执行：图锁 → 节点/场景锁" 成**环**而在 ctest 下挂起，整段撤销。
    // 定稿方案 = 登记 + 执行线程安全点消费：
    //   · GUI 侧只向登记账记账（账簿内短取叶子锁，不取图锁、不触碰任何缓存）→ 环无结构位；
    //   · 执行线程在轮首 / 同步执行入口调 applyPendingCachePurgesLocked() 统一清理。
    // 覆盖率说明：登记在"删除/撤销/清空"三条路径都会走到（都经 FlowScene 发 nodeRemoved）。
    requestNodeCachePurge(node);
}

void FlowExecutor::requestNodeCachePurge(NodeBase *node)
{
    if (!node) {
        return;
    }

    // 登记时必须"此刻"取好的两样东西：
    //  · node 指针 —— 之后可能已被析构（FlowScene::removeNode 无存活快照时立即 delete），
    //    故此后按键口径入账（键比较不触内存，不解除引用）；
    //  · moduleId —— 之后无法再从对象上读（同因），而 m_nodeOutputVars 正是按模块号索引。
    const int moduleId = node->moduleId();
    m_purgeLedger.enqueuePurge(node, moduleId);
}

void FlowExecutor::applyPendingCachePurgesLocked()
{
    // 摘账走账簿（叶子锁短窗：账内 swap 摘净），remove 三族在图锁内做（调用方已持本锁）。
    const QList<QPair<NodeBase *, int>> pending = m_purgeLedger.takePending();
    if (pending.isEmpty()) {
        return;
    }

    for (const QPair<NodeBase *, int> &entry : pending) {
        // 两个维度各清一遍（S4）：指针维度（m_nodeData / m_validOutputs）+ 模块号维度（m_nodeOutputVars）。
        // 清不到的后果只是"下一次重新计算"（保守方向）；清多了同理——不会造成读到旧值。
        m_nodeData.remove(entry.first);
        m_validOutputs.remove(entry.first);
        m_nodeOutputVars.remove(entry.second);
    }
}

void FlowExecutor::connectToScene(FlowScene *scene)
{
    if (!scene) {
        return;
    }
    QList<QMetaObject::Connection> added;
    added.append(QObject::connect(scene, &FlowScene::connectionAdded, this,
                                  &FlowExecutor::markGraphStructureDirty, Qt::UniqueConnection));
    added.append(QObject::connect(scene, &FlowScene::connectionRemoved, this,
                                  &FlowExecutor::markGraphStructureDirty, Qt::UniqueConnection));
    added.append(QObject::connect(scene, &FlowScene::nodeAdded, this,
                                  &FlowExecutor::markGraphStructureDirty, Qt::UniqueConnection));
    added.append(QObject::connect(scene, &FlowScene::nodeRemoved, this,
                                  &FlowExecutor::markGraphStructureDirty, Qt::UniqueConnection));
    // 节点被删除/撤销/清空时通知执行器：**登记**该节点的待清理缓存条目（S1 Stage 1b 第 2 步起生效）。
    // 槽体不直接改执行缓存（那正是首次尝试挂起的原因）：GUI 侧只取叶子锁登记，
    // 由执行线程在安全点（轮首 / 同步执行入口）统一清三类缓存 + m_validOutputs.remove。
    // 另有兜底：① 每轮快照 + 墓碑保证本轮不踩悬垂指针；② rebuildIncomingIndex 的懒剪枝
    // 会清掉"已不在场景"的条目（登记丢失也不会长期残留）。
    added.append(QObject::connect(scene, &FlowScene::nodeRemoved, this,
                                  &FlowExecutor::onSceneNodeRemoved, Qt::UniqueConnection));
    {
        QMutexLocker locker(&m_mutex);
        m_sceneConnections.append(added);
    }
}

void FlowExecutor::markGraphStructureDirty()
{
    QMutexLocker locker(&m_graphCacheMutex);
    m_graphStructureDirty = true;
}

void FlowExecutor::setLifetimeToken(const std::shared_ptr<FlowExecutorToken> &token)
{
    // 词条切片 C P3c 期：只存弱引用（本体↔令牌互持会成环，析构永不到）。
    m_lifetimeToken = token;
}

void FlowExecutor::setFlowScene(FlowScene *scene)
{
    // 段四（P1-6 余量，r12 复核）：**同场景幂等快速路**——切回已绑定的同场景页签（executorForScene
    // 复用每场景执行器 ⇒ 绑定内容恒等，见 MainWindow 切页注释）时，慢路径的断/接信号与整块图缓
    // 存清空是**纯盖章**：绑定内容一致无须重建；且运行中的目标执行器（多流程自启后切到其页签）
    // worker 正在轮内无锁读 m_loopBodyNodes/m_subFlowBodyNodes/m_subFlowMembers/m_subFlowIOs/
    // m_subFlowCallStack——慢路径「锁内清」对 worker「无锁读写」＝U-213 收口后残余的混锁竞态源。
    // 快速路保留两项既有切页语义：① 最近激活执行器登记（current()/currentContext）；② 节点归属
    // 刷新（晚到节点的归属只能经 setFlowScene 补挂——撤了就是行为变更）。跳过的：disconnectFromScene、
    // 块重绑、图缓存清空（清空计数器不计入）、connectToScene。判同须在 m_mutex 内（与发布合同同锁）；
    // nullptr 永走慢路（解绑语义包含清缓存，不可并入幂等面）。
    // OP-034：以存活块身份判同（块每场景唯一），不再保留场景裸指针。
    bool sameBinding = false;
    if (scene) {
        const std::shared_ptr<FlowSceneAliveBlock> sceneBlock = scene->aliveBlockShared();
        QMutexLocker locker(&m_mutex);
        sameBinding = m_aliveBlock == sceneBlock;
    }
    if (sameBinding) {
        const QList<NodeBase *> liveNodes = scene->nodes();
        for (NodeBase *n : liveNodes) {
            if (n) {
                n->setOwnerContext(m_runContext);
                n->setOwnerToken(m_lifetimeToken.lock());   // 残余面：仅子流程节点的执行调用需要（见 NodeBase 注释）
            }
        }
        s_currentInstance = this;
        {
            QMutexLocker locker(&s_currentContextMutex);
            s_currentContext = m_runContext;
        }
        return;
    }
    disconnectFromScene();
    // 段二：随场景换绑——取**当值场景自代**的存活块，并把当值场景写进块内（bind：弱侧指针、
    // 清墓碑、换绑计数＋1——块内 m_scene 由 bind 落笔；解绑（nullptr）＝清块持有，回到未借态）。
    // 段三（P1-6，r11 复核）：发布合同两半——bind 先落笔（块写锁短临界、在 m_mutex 外，让在飞
    // 票先完成）；随后与 m_scene 同锁发布：shared_ptr 对象自身的赋值/拷贝竞争，控制块引用计数
    // 的原子性替代不了对象互斥；发布先于可见（m_aliveBlock 换成新块的那一刻块必已绑当值场景，
    // 无「发布了未绑块」窗口）；旧块换出到锁外再释（§13.2 增减不对称：减不落任何锁临界区内；
    // 活票持照拷 ⇒ 活票期间引用计数≥2，此处减不会真析构带票的块）。
    std::shared_ptr<FlowSceneAliveBlock> newBlock = scene ? scene->aliveBlockShared()
                                                          : std::shared_ptr<FlowSceneAliveBlock>();
    if (newBlock)
        newBlock->bind(scene);
    std::shared_ptr<FlowSceneAliveBlock> oldBlock;
    {
        QMutexLocker locker(&m_mutex);
        // 绑定是否真的变化按块身份判定（与旧 m_scene 比较等价：空绑 ↔ 空块）。
        if (m_aliveBlock != newBlock)
            m_sceneBindingGeneration.fetch_add(1, std::memory_order_acq_rel);
        oldBlock.swap(m_aliveBlock);   // 旧块换出到锁外（随后减在锁外做）
        m_aliveBlock = std::move(newBlock);   // 段三：同锁发布（P1-6）
    }
    oldBlock.reset();   // 锁外真减（可能真析构）
    {
        QMutexLocker locker(&m_graphCacheMutex);
        m_graphStructureDirty = true;
        m_graphParameterRevision = 0;
        ++m_graphCacheClearCount;   // 段四：慢路径清空计数（只读视图；同场景幂等快速路不计）
        // 切换场景：立即清空上一场景的图缓存。否则下一次 rebuildIncomingIndex
        // 识别循环体时会误用旧场景的节点（漏识别循环体），若旧场景已销毁还会
        // 解引用已释放的节点指针（P1）
        m_cachedSortedNodes.clear();
        m_incoming.clear();
        m_outgoing.clear();
        m_paramReferenceConsumers.clear();
        m_loopBodyNodes.clear();
        // FR15.10：子流程的轮首收集物同样随场景切换清空（成员指针属于旧场景，悬垂风险同循环体）
        m_subFlowBodyNodes.clear();
        m_subFlowMembers.clear();
        m_subFlowIOs.clear();
        m_subFlowCallStack.clear();
    }
    connectToScene(scene);
    // E3：挂上场景即建立归属——rebuildIncomingIndex 要等"有人驱动一轮/一次改图"才跑，
    // 而"流程从没启动过就去开相机参数面板"正是 E3 残留的原始场景。
    // 归属槽存的是运行上下文块（P2c 期：算子侧改持块，不持执行器裸指针），赋值不取锁
    // （见 NodeBase.h），与 executeNode 里的既有写法同口径；
    // 解绑（scene == nullptr）**不清**归属：节点可能已转由别的执行器接管，清成空反而退回兜底块。
    if (scene) {
        const QList<NodeBase *> liveNodes = scene->nodes();
        for (NodeBase *n : liveNodes) {
            if (n) {
                n->setOwnerContext(m_runContext);
                n->setOwnerToken(m_lifetimeToken.lock());   // 残余面：仅子流程节点的执行调用需要（见 NodeBase 注释）
            }
        }
        // 多流程并发：最近激活的流程执行器作为 current()（供节点查询运行状态）
        s_currentInstance = this;
        {
            QMutexLocker locker(&s_currentContextMutex);
            s_currentContext = m_runContext;
        }
    }
}

bool FlowExecutor::drainDeferredSendBeforeRound(QString *errorMessage)
{
    if (errorMessage)
        errorMessage->clear();
    if (!m_sendFailureBaselineDeferred)
        return true;
    // AH2j：GUI 线程不能同步等待——通信节点的 QueuedConnection 槽也在该线程，
    // 等 2.2s 会把自己要等的槽饿死。GUI 入口只做非阻塞判定，拒绝并交由触发排队/工作线程重试。
    if (QCoreApplication::instance()
        && QThread::currentThread() == QCoreApplication::instance()->thread()) {
        if (CommunicationNodeBase::pendingSendCount(m_runContext.get()) > 0) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("上一轮发送仍未排空，拒绝/跳过新轮以避免错账");
            } else {
                UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
                emit executionError(QStringLiteral("上一轮发送仍未排空，拒绝/跳过新轮以避免错账"),
                                    controlSignalSession());
            }
            return false;
        }
        reconcileSendFailureBaseline(m_sendFailureBaselineDeferred, true,
                                     CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(m_runContext.get()),
                                     &m_sendFailuresAtRoundStart, &m_sendFailureBaselineDeferred);
        return true;
    }
    bool drained = CommunicationNodeBase::waitSendDrain(m_runContext.get(), 200);
    if (!drained)
        drained = CommunicationNodeBase::waitSendDrain(m_runContext.get(), 2000);
    if (!drained) {
        const QString message = QStringLiteral("上一轮发送仍未排空，拒绝/跳过新轮以避免错账");
        if (errorMessage) {
            *errorMessage = message;
        } else {
            UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
            emit executionError(message, controlSignalSession());
        }
        return false;
    }
    reconcileSendFailureBaseline(m_sendFailureBaselineDeferred, drained,
                                 CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(m_runContext.get()),
                                 &m_sendFailuresAtRoundStart, &m_sendFailureBaselineDeferred);
    return true;
}

QString FlowExecutor::lastStartRejectionReason() const
{
    QMutexLocker locker(&m_startRejectionMutex);
    return m_lastStartRejectionReason;
}

FlowExecutor::StartOutcome FlowExecutor::startExecution()
{
    StartOutcome outcome = StartOutcome::DeferredRejected;
    QString errorMessage;
    quint64 errorSession = 0;
    {
        QMutexLocker locker(&m_mutex);
        outcome = startExecutionLocked(&errorMessage);
        errorSession = controlSignalSession();
    }
    // GUI 的 executionError 槽会回调 allowsGraphEditing()；必须在 m_mutex 外发射。
    if (!errorMessage.isEmpty()) {
        UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
        emit executionError(errorMessage, errorSession);
    }
    return outcome;
}

FlowExecutor::StartOutcome FlowExecutor::startSingleRoundExecution()
{
    StartOutcome outcome = StartOutcome::DeferredRejected;
    QString errorMessage;
    quint64 errorSession = 0;
    {
        QMutexLocker locker(&m_mutex);
        outcome = startExecutionLocked(&errorMessage, /*singleRound=*/true,
                                       /*continuousOverride=*/false);
        errorSession = controlSignalSession();
    }
    if (!errorMessage.isEmpty()) {
        UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
        emit executionError(errorMessage, errorSession);
    }
    return outcome;
}

FlowExecutor::StartOutcome FlowExecutor::startContinuousExecution()
{
    StartOutcome outcome = StartOutcome::DeferredRejected;
    QString errorMessage;
    quint64 errorSession = 0;
    {
        QMutexLocker locker(&m_mutex);
        outcome = startExecutionLocked(&errorMessage, /*singleRound=*/false,
                                       /*continuousOverride=*/true);
        errorSession = controlSignalSession();
    }
    if (!errorMessage.isEmpty()) {
        UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
        emit executionError(errorMessage, errorSession);
    }
    return outcome;
}

FlowExecutor::StartOutcome FlowExecutor::startExecutionLocked(QString *errorMessage,
                                                              bool singleRound,
                                                              bool continuousOverride)
{
    if (errorMessage)
        errorMessage->clear();
    const auto reject = [this](const QString &reason) {
        QMutexLocker reasonLocker(&m_startRejectionMutex);
        m_lastStartRejectionReason = reason;
        return StartOutcome::DeferredRejected;
    };
    if (m_abandoned.load(std::memory_order_acquire))
        return reject(QStringLiteral("执行器已进入不可恢复的 abandoned 终态，不能重启"));
    if (m_runContext->state() == ExecutionState::Running) {
        return StartOutcome::AlreadyRunning;
    }
    if (m_roundActive.load(std::memory_order_acquire)) {
        // stop 只更新状态，不会立刻终止正在执行的节点；此时启动会清掉旧轮 aborted/failure，
        // 并与旧 worker 的输出/节点状态读写竞争。必须等本轮结算并发完 executionFinished。
        return reject(QStringLiteral("上一轮仍在执行或结算，请等待轮次结束后再启动"));
    }
    if (m_localExecutionCount > 0) {
        // 本地同步/手工单节点/预览执行持有节点执行锁并会写轮级状态：
        // 与轮并发既会竞态，也会在 resetState 取执行锁时形成 ABBA。必须整体互斥。
        return reject(QStringLiteral("本地或手工执行仍在进行，请等待结束后再启动"));
    }
    if (m_workerFinalizing.load(std::memory_order_acquire) && isRunning()) {
        // 最终退出已选择返回，不能再靠 wakeAll 把启动请求交给即将结束的 run()。
        // run() 返回后 isRunning=false，允许正常 start() 新线程，不能让标志永久粘住。
        return reject(QStringLiteral("worker 正在完成最终退出，请在退出后重新启动"));
    }
    // 清掉上一轮/局部执行遗留的轮级标志（P2-1/P2-B 残留）：
    // · m_userStopRequested 两轮之间会悬着（下一轮被误判中止）；
    // · m_roundHadFailure / m_roundAborted 会被**同步局部执行**（executeUpTo/executeFrom）
    //   污染——局部执行失败置了失败位、或触发子流程中止置了中止位，而局部执行没有轮末，
    //   下一次正常生产轮即使全成功，轮末汇总仍写 NG 或干脆跳过。
    m_userStopRequested.store(false, std::memory_order_relaxed);
    m_roundHadFailure = false;
    // AH2h：手动启动 / 空闲外部触发也是起轮入口，必须与连续路径同口径处理 deferred；
    // 旧请求仍未排空时拒绝启动，不能带着旧基线把迟到失败算进新轮。
    if (!drainDeferredSendBeforeRound(errorMessage))
        return reject(QStringLiteral("上一轮通信发送仍未排空，已拒绝新启动以避免错账"));
    const bool startDrained = CommunicationNodeBase::waitSendDrain(m_runContext.get(), 200);
    if (!startDrained && errorMessage) {
        // 只暂存，由 startExecution/requestExternalRound 的最外层在解锁后发射。
        *errorMessage = QStringLiteral("轮首发送排空超时，上一轮可能有未记账的异步写入");
    } else if (!startDrained) {
        UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
        emit executionError(QStringLiteral("轮首发送排空超时，上一轮可能有未记账的异步写入"),
                            controlSignalSession());
    }
    reconcileSendFailureBaseline(m_sendFailureBaselineDeferred, startDrained,
                                 CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(m_runContext.get()),
                                 &m_sendFailuresAtRoundStart, &m_sendFailureBaselineDeferred);
    m_roundAborted = false;
    {
        QMutexLocker reasonLocker(&m_startRejectionMutex);
        m_lastStartRejectionReason.clear();
    }
    const quint64 session =
        m_sessionGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
    Q_UNUSED(session);   // 原子发布；run()/各信号在需要时读取同一会话号。
    // runId 只在启动受理点生成：连续轮次和排队补跑复用，停止后重启得到新 UUID。
    // 不使用流程名/路径/时间戳，避免改名、另存、同秒启动或多实例造成身份碰撞。
    m_activeRunId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_runRoundSequence.store(0, std::memory_order_release);
    m_singleRoundSession.store(singleRound, std::memory_order_release);
    m_continuousOverrideSession.store(continuousOverride, std::memory_order_release);
    setRunState(ExecutionState::Running);
    resetState();
    
    if (!isRunning()) {
        start();
    } else {
        m_waitCondition.wakeAll();
    }
    return StartOutcome::Started;
}

void FlowExecutor::pauseExecution()
{
    // AH8k：同 resume/step，GUI 槽可能同步回锁 m_mutex，emit 必须在锁外。
    bool emitPaused = false;
    {
        QMutexLocker locker(&m_mutex);
        if (m_abandoned.load(std::memory_order_acquire))
            return;
        if (m_runContext->state() == ExecutionState::Running) {
            setRunState(ExecutionState::Paused);
            // 唤醒正在可取消等待中的阻塞节点（延时等），使其停止计时并等待恢复（P5）
            m_waitCondition.wakeAll();
            // 注意：此处只表示"暂停请求已受理"（当前节点可能仍在跑），executionPaused 保持原有语义；
            // "图已停稳"由 worker 在等待点发出的 executionParked 表达（改图判据用它，不能用本信号）。
            emitPaused = true;
        }
    }
    if (emitPaused)
        emit executionPaused(controlSignalSession());
}

void FlowExecutor::parkWhilePausedLocked()
{
    // 须持 m_mutex 调用：先置位并上报"真停稳"，再阻塞等待恢复
    if (!m_workerParked) {
        m_workerParked = true;
        emit executionParked(controlSignalSession());   // 跨线程 → 队列投递到 UI 线程
    }
    while (m_runContext->state() == ExecutionState::Paused) {
        m_waitCondition.wait(&m_mutex);
    }
    m_workerParked = false;       // 已恢复执行，不再处于"停稳可改图"状态
}

bool FlowExecutor::allowsGraphEditing() const
{
    if (m_abandoned.load(std::memory_order_acquire))
        return false;                                   // P3d：已放弃强杀 ⇒ 工作线程可能仍在跑，图必须保持锁定
    QMutexLocker locker(&m_mutex);
    if (m_runContext->state() == ExecutionState::Running)
        return false;                                   // 真在跑：禁止
    if (m_runContext->state() == ExecutionState::Paused && !m_workerParked)
        return false;                                   // 暂停已受理但 worker 还在节点里：禁止（窗口期）
    return true;                                        // Idle/Stopped/已停稳的 Paused：允许
}

void FlowExecutor::resumeExecution()
{
    // AH8k：executionResumed 的 GUI 槽会同步回锁 allowsGraphEditing()（同一把非递归
    // QMutex），持锁 emit 必自死锁。状态变更保持在锁内，信号挪到锁外。
    bool emitResumed = false;
    {
        QMutexLocker locker(&m_mutex);
        if (m_abandoned.load(std::memory_order_acquire))
            return;
        if (m_runContext->state() == ExecutionState::Paused) {
            m_stepMode = false;   // 显式"继续"= 退出单步模式，回到正常连续运行
            setRunState(ExecutionState::Running);
            m_waitCondition.wakeAll();
            emitResumed = true;
        }
    }
    if (emitResumed)
        emit executionResumed(controlSignalSession());
}

void FlowExecutor::stepExecution()
{
    bool emitResumed = false;
    bool startFresh = false;
    {
        QMutexLocker locker(&m_mutex);
        if (m_abandoned.load(std::memory_order_acquire))
            return;   // 与 startExecutionLocked 同口径：放弃后不得继续/重启
        m_stepMode = true;
        if (m_runContext->state() == ExecutionState::Paused) {
            setRunState(ExecutionState::Running);
            m_waitCondition.wakeAll();
            emitResumed = true;
        } else if (m_runContext->state() == ExecutionState::Idle || m_runContext->state() == ExecutionState::Stopped) {
            // 未运行时：从首个节点开始步进
            m_stepMode = true;
            startFresh = true;
        }
    }
    if (emitResumed)
        emit executionResumed(controlSignalSession());
    if (startFresh)
        startExecution();
}

void FlowExecutor::stopExecution()
{
    QMutexLocker locker(&m_mutex);
    // abandoned 是不可恢复的终局位：停止请求可以唤醒等待者，但不能把 Error 覆盖成 Stopped，
    // 否则状态面板/权限层可能把“已放弃强杀、线程仍可能存活”误判为可编辑的普通停止态。
    if (m_abandoned.load(std::memory_order_acquire)) {
        m_waitCondition.wakeAll();
        return;
    }
    // 人为停止标记（2026-10-25 复核 P2-1 残留）：轮末据此判断"这一轮是被用户中止的"。
    // 不能只看状态 Stopped——失败停止（stopOnFailure 的 setRunState(Stopped)）同样是 Stopped，
    // 而且循环体里的算子在被停止时也可能把自己判失败（例如延时段），只看状态会把真失败
    // 当成中止而从良率里抹掉。
    m_userStopRequested.store(true, std::memory_order_relaxed);
    setRunState(ExecutionState::Stopped);
    m_stepMode = false;
    m_pendingExternalRounds = 0;   // S9：停止即放弃待补跑，避免"停止后又自己跑起来"
    m_pendingTriggerIds.clear();   // 待补跑对应的外部触发号一并放弃，不得留给后续手动轮
    m_nextRoundTriggerId = 0;
    m_waitCondition.wakeAll();
}

QString FlowExecutor::lastExternalRoundRejectionReason() const
{
    QMutexLocker locker(&m_externalRejectionMutex);
    return m_lastExternalRejectionReason;
}

bool FlowExecutor::requestExternalRound(QString *rejectionReason)
{
    return requestExternalRound(0, rejectionReason);
}

bool FlowExecutor::requestExternalRound(quint64 triggerId, QString *rejectionReason)
{
    // 启动错误可能在持 m_mutex 时产生，先暂存到函数返回前、解锁后发射。
    QString roundStartError;
    const auto rejectExternal = [this, rejectionReason](const QString &reason) {
        {
            QMutexLocker locker(&m_externalRejectionMutex);
            m_lastExternalRejectionReason = reason;
        }
        // 输出本次调用自己的原因，避免通信线程并发触发覆盖“最近原因”后误记到当前这笔。
        if (rejectionReason)
            *rejectionReason = reason;
        return false;
    };
    const auto acceptExternal = [this, rejectionReason]() {
        {
            QMutexLocker locker(&m_externalRejectionMutex);
            m_lastExternalRejectionReason.clear();
        }
        if (rejectionReason)
            rejectionReason->clear();
        return true;
    };
    {
        QMutexLocker locker(&m_mutex);
        // M-1/F-1：只有软触发模式会在轮末消费补跑（run() 的轮末分支），其余模式排队等于"永远不执行"：
        //  · 硬触发：本就不该受理（canTriggerFromExternal 已挡，这里兜底）；
        //  · 连续：一直在跑，外部触发无实际意义，但排队会让 GTM 计数与 triggerFired 虚高——
        //    现场已按 B 方案"载入即自动连续跑"，若不收口就是全天候幻影计数（统计失真）。
        // 返回 false = "未受理" → GTM 不计数、不发 triggerFired（与"超界丢弃"同一口径，
        // 也与本函数"会不会真的多跑一轮"的语义严格一致）。
        if (m_runContext->flowMode() != FlowMode::SoftwareTrigger
            || m_continuousOverrideSession.load(std::memory_order_acquire)) {
            const FlowMode mode = m_runContext->flowMode();
            locker.unlock();
            VFP_DEBUG << "External round ignored: flow mode is not software-trigger:" << static_cast<int>(mode);
            return rejectExternal(QStringLiteral("流程不是软触发模式，外部触发不受理"));
        }
        if (m_runContext->state() == ExecutionState::Running || m_runContext->state() == ExecutionState::Paused) {
            if (m_pendingExternalRounds < kMaxPendingExternalRounds) {
                ++m_pendingExternalRounds;      // 排队补跑（FIFO 语义，按笔计数）
                // 触发号与待补跑轮次严格一一对应：无号旧调用也入队 0，避免混用时 FIFO 错位。
                m_pendingTriggerIds.enqueue(triggerId);
                m_waitCondition.wakeAll();
            } else {
                // 超界：拒绝本笔（不丢已排队旧笔），并让"拒"可见。
                ++m_droppedExternalRounds;
                const quint64 dropped = m_droppedExternalRounds;
                locker.unlock();
                VFP_RUNTIME_INFO.noquote()
                    << QStringLiteral("警告：外部触发超出排队上限(%1)，已拒绝本笔；累计拒绝=%2")
                           .arg(kMaxPendingExternalRounds).arg(dropped);
                return rejectExternal(QStringLiteral("待补跑队列已满，已拒绝本笔触发（上限 %1）")
                                          .arg(kMaxPendingExternalRounds));
            }
            return acceptExternal();
        }
    }
    // 173 行拍板：闸开不发新跑——外部触发在空闲位起的这一轮也属「新的运行」（软触发的
    // idleness→running 转移）。跑着的照跑不受影响：运行中的排队补跑仍是轮末消费（上面分支）。
    // 引擎侧只判写闸本体（writesBlocked）不判会话：外触引擎发生在任何会话之前也必须有意义，
    // 出厂态的安全由闸本身与 UI 侧的 canRunFlow 分层承担（173 行登记）。
    // AH2p：状态判断、启动与入队全部在同一把锁内完成，不再依赖有限次重试处理状态回转。
    QMutexLocker locker(&m_mutex);
    // 模式可能在两次加锁之间被切换：入队/起轮前按当前值复核一次。
    if (m_runContext->flowMode() != FlowMode::SoftwareTrigger
        || m_continuousOverrideSession.load(std::memory_order_acquire)) {
        locker.unlock();
        return rejectExternal(QStringLiteral("流程不是软触发模式，外部触发不受理"));
    }
    if (SessionManager::instance()->writesBlocked()) {
        VFP_RUNTIME_INFO.noquote()
            << QStringLiteral("写闸开启期间不受理外部触发的新运行（出厂口令未改，改密后恢复）");
        return rejectExternal(QStringLiteral("写闸开启，外部触发不能发起新运行"));
    }
    if (m_runContext->state() == ExecutionState::Running
        || m_runContext->state() == ExecutionState::Paused) {
        // 忙：有界排队补跑；超界丢弃并计数（与函数开头同口径）
        if (m_pendingExternalRounds < kMaxPendingExternalRounds) {
            ++m_pendingExternalRounds;
            m_pendingTriggerIds.enqueue(triggerId);
            m_waitCondition.wakeAll();
            return acceptExternal();
        }
        ++m_droppedExternalRounds;
        const quint64 dropped = m_droppedExternalRounds;
        locker.unlock();
        VFP_RUNTIME_INFO.noquote()
            << QStringLiteral("警告：外部触发超出排队上限(%1)，已拒绝本笔；累计拒绝=%2")
                   .arg(kMaxPendingExternalRounds).arg(dropped);
        return rejectExternal(QStringLiteral("待补跑队列已满，已拒绝本笔触发（上限 %1）")
                                  .arg(kMaxPendingExternalRounds));
    }
    // Idle：在同一个临界区内起轮；成功才受理，deferred 未排空则拒绝（不排队、不计数）。
    // 触发号先写入下一轮槽位再起轮：worker 轮首在同一把 m_mutex 内取走，避免“起轮已读、写入在后”的竞态。
    m_nextRoundTriggerId = triggerId;
    const StartOutcome outcome = startExecutionLocked(&roundStartError);
    // 返回值只取各分支 acceptExternal()/rejectExternal() 的实际结果：
    // AlreadyRunning 且排队已满时必须返回 false，不能因 outcome==AlreadyRunning 误报受理。
    bool accepted = false;
    if (outcome == StartOutcome::Started) {
        accepted = acceptExternal();
    } else if (outcome == StartOutcome::AlreadyRunning) {
        m_nextRoundTriggerId = 0;   // 未额外起轮：不得把触发号留给下一轮
        // 复核发现已在运行：按忙分支同一口径排队补跑，不能静默丢掉已分配的触发号。
        if (m_pendingExternalRounds < kMaxPendingExternalRounds) {
            ++m_pendingExternalRounds;
            m_pendingTriggerIds.enqueue(triggerId);
            m_waitCondition.wakeAll();
            accepted = acceptExternal();
        } else {
            ++m_droppedExternalRounds;
            accepted = rejectExternal(QStringLiteral("待补跑队列已满，已拒绝本笔触发（上限 %1）")
                                          .arg(kMaxPendingExternalRounds));
        }
    } else {
        m_nextRoundTriggerId = 0;
        QString startReason;
        {
            QMutexLocker reasonLocker(&m_startRejectionMutex);
            startReason = m_lastStartRejectionReason;
        }
        accepted = rejectExternal(startReason.isEmpty()
            ? QStringLiteral("执行器未受理新运行") : startReason);
    }
    const quint64 roundStartErrorSession = controlSignalSession();
    locker.unlock();
    // 与手动启动相同：错误信号可能同步回调 UI 并重新取 m_mutex，必须在锁外发射。
    if (!roundStartError.isEmpty()) {
        UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
        emit executionError(roundStartError, roundStartErrorSession);
    }
    return accepted;
}

int FlowExecutor::pendingExternalRounds() const
{
    QMutexLocker locker(&m_mutex);
    return m_pendingExternalRounds;
}

quint64 FlowExecutor::droppedExternalRounds() const
{
    QMutexLocker locker(&m_mutex);
    return m_droppedExternalRounds;
}

void FlowExecutor::exitStepMode()
{
    // 历史缺陷：m_stepMode 只在 stopExecution 里清，单步用过一次后"开始执行"
    // 仍然每节点暂停——单步模式粘住，流程无法回到正常连续运行（单步"一次性失效"）。
    QMutexLocker locker(&m_mutex);
    m_stepMode = false;
}

void FlowExecutor::setRunState(ExecutionState state)
{
    // 写块（块内原子写并唤醒块内等待者）＋唤醒执行器侧等待点（park 等恢复信号）。
    // 与原来的「在主体锁内写状态再 wakeAll」同序同义：状态先落，再唤醒。
    m_runContext->setState(state);
    m_waitCondition.wakeAll();
}

ExecutionState FlowExecutor::getState() const
{
    // 运行态在块内（原子读；块是共享件，故读侧无需再取主体锁）
    if (m_abandoned.load(std::memory_order_acquire))
        return ExecutionState::Error;   // P3d：终态位优先——收尾超时后不得再回落到 Stopped
    return m_runContext->state();
}

void FlowExecutor::markExecutionAbandoned(const QString &reason)
{
    // 顺序：先置终态位（此后读侧恒见 Error），再写块（唤醒块内等待者），最后发信号。
    // 幂等：收尾路径可能被 waitForFinish/析构重复触发，专用信号只允许发一次。
    const bool firstMark = !m_abandoned.exchange(true, std::memory_order_acq_rel);
    m_runContext->setState(ExecutionState::Error);
    m_waitCondition.wakeAll();
    if (firstMark) {
        qCritical().noquote() << reason;
        emit executionAbandoned(reason);
    }
}

void FlowExecutor::setFlowMode(FlowMode mode)
{
    bool changed = false;
    {
        QMutexLocker locker(&m_mutex);
        if (m_runContext->flowMode() != mode) {
            m_runContext->setFlowMode(mode);
            m_stepMode = false;   // 切换运行模式 = 明确要正常跑，退出单步模式
            changed = true;
        }
    }
    if (changed) {
        emit flowModeChanged(static_cast<int>(mode));
    }
}

FlowMode FlowExecutor::getFlowMode() const
{
    // 运行模式同样在块内（原子读）
    return m_runContext->flowMode();
}

quint64 FlowExecutor::controlSignalSession() const
{
    return t_workerControlSession != 0
        ? t_workerControlSession
        : m_sessionGeneration.load(std::memory_order_acquire);
}

void FlowExecutor::run()
{
    OpenCvThreadPolicy::ScopeGuard cvThreadBudget;
    m_workerFinalizing.store(false, std::memory_order_release);
    quint64 workerSession = m_sessionGeneration.load(std::memory_order_acquire);
    emit executionStarted(workerSession);

    // J 复核：外层循环用于收口「退出窗口内又被 startExecution 启动」的情形——
    // startExecution 见线程还活着只 wakeAll，不会另起线程；若此时直接退出 run()，
    // 那一轮启动请求会被无条件 Idle 吞掉（按钮回空闲但什么都没跑）。
    for (;;) {
    // 退出窗口内重启会分配新会话；外层重入必须使用新号，不能继续用 run() 入口旧值。
    workerSession = m_sessionGeneration.load(std::memory_order_acquire);
    t_workerControlSession = workerSession;
    while (true) {
        QMutexLocker locker(&m_mutex);
        const quint64 latestSession = m_sessionGeneration.load(std::memory_order_acquire);
        if (latestSession != workerSession) {
            // 停止后重启可能发生在上一轮结算期间；新一轮的控制信号必须使用新会话。
            workerSession = latestSession;
            t_workerControlSession = workerSession;
            m_roundAborted = false;
            m_roundHadFailure = false;
        }
        
        if (isHaltedExecutionState(m_runContext->state())) {
            // abandoned=Error 是不可恢复终局：只退出 worker，不发 executionStopped。
            // 后者会按“普通停止”解锁画布，与 allowsGraphEditing() 的永久锁定相矛盾。
            if (m_runContext->state() == ExecutionState::Stopped)
                emit executionStopped(workerSession);
            break;
        }
        
        if (m_runContext->state() == ExecutionState::Paused) {
            parkWhilePausedLocked();   // 真停稳才上报 executionParked
            continue;
        }
        
        if (m_runContext->state() != ExecutionState::Running) {
            break;
        }

        // 轮体从此刻起受 m_roundActive 保护（含快照窗口）：startExecutionLocked 在
        // 同一把 m_mutex 下检查，因此 stop+start 落在快照期间也不会吞掉停止或多起一轮。
        // 正常轮末会在 executionFinished 前提前清除；其余 break/continue/异常出口由守卫兜底。
        m_roundActive.store(true, std::memory_order_release);
        const auto roundActiveGuard = qScopeGuard([this] {
            m_roundActive.store(false, std::memory_order_release);
        });
        
        // 段三（P1-6，r11 复核）：轮首仍在 m_mutex 持握内抄块副本——与 setFlowScene 的同锁发布
        // 成对；解锁后 helper 只吃副本（shared_ptr 对象自身的读写在锁内完成，票口锁不管这层）。
        std::shared_ptr<FlowSceneAliveBlock> blockCopy = m_aliveBlock;
        // m_roundActive 已置位，startExecutionLocked 不能在本轮取快照后切换 runId。
        // 本轮即使在结束阶段收到停止后重启，也继续使用这份旧身份完成旧轮交付。
        if (m_activeRunId.isEmpty()) {
            // 兼容直接 QThread::start 的历史调用；正常 startExecutionLocked 已生成。
            m_activeRunId = QUuid::createUuid().toString(QUuid::WithoutBraces);
            m_runRoundSequence.store(0, std::memory_order_release);
        }
        const QString activeRunId = m_activeRunId;
        locker.unlock();

        // AH2d：连续/硬触发轮次与软件触发补跑都回到这里，不经过 startExecution；
        // 若上一轮排空超时 deferred 仍置位，必须在每个新轮开始处理，否则迟到失败会串账。
        // AH2h：连续/硬触发轮次与手动启动共用一个 deferred 收口；未排空则跳过本轮。
        if (!drainDeferredSendBeforeRound()) {
            m_diagPhase.store(2, std::memory_order_relaxed);
            continue;
        }

        // 本轮计时（运行期统计用）
        QElapsedTimer roundTimer;
        roundTimer.start();
        m_queueUiNs = 0;   // OP-070：本轮对外广播耗时从零累计

        // S1：本轮捕获一次拓扑快照（RAII 句柄，随迭代结束 / break / continue 自动释放）。
        // 持快照期间删除节点/连边只做墓碑延迟析构，整轮可安全使用这批裸指针；轮内不再访问场景容器。
        // 段二：借面改走存活控制块——alive 判走与块读锁跨快照均在票内；场景先亡不再
        // 解引用（与"未设场景"同一显式退化路径：报错＋停轮）。
        m_diagPhase.store(1, std::memory_order_relaxed);   // 诊断：轮首/取快照前
        QList<SubFlowDef> subFlowDefs;   // 段二：定义副本在票窗内一并带出（第二轮同窗读）
        FlowScene::GraphSnapshotGuard graphSnapshot = captureViaAliveBlock(blockCopy, &subFlowDefs);
        if (!graphSnapshot.isHeld()) {
            // 轮首致命错误必须先落到 Stopped：否则收尾的“刚被重新启动”分支会把仍为
            // Running 的状态误判为新启动，外层循环立即重入，形成无节点空转。
            {
                QMutexLocker stateLocker(&m_mutex);
                setRunState(ExecutionState::Stopped);
            }
            UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
            emit executionError(tr("Flow scene is not set"), workerSession);
            emit executionStopped(workerSession);   // 终态信号：错误路径不发终态会让界面按钮停在"运行中"
            break;
        }
        m_diagPhase.store(2, std::memory_order_relaxed);   // 诊断：已取快照
        const QList<NodeBase *> nodes = graphSnapshot.snapshot().nodes;
        if (nodes.isEmpty()) {
            {
                QMutexLocker stateLocker(&m_mutex);
                setRunState(ExecutionState::Stopped);
            }
            emit executionStopped(workerSession);   // 空场景同样需要终态信号（历史缺陷：静默退出，UI 卡"运行中"）
            break;
        }
        // OP-033：在任何节点执行/广播前冻结本轮正式配置。运行中改参数只改正式表，
        // 本轮后续节点仍从这份快照取；下一轮在这里重新冻结并计算新版本。
        beginRoundParameterSnapshot(nodes);
        const quint64 configurationVersion = freezeConfigurationVersion(nodes);
        const quint64 executionGeneration =
            m_executionGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;

        // P0 状态位契约：每轮对本轮全部节点复位「判 NG 但结果有效」。
        // executeNode()/NodeBase::execute() 只覆盖真正跑过的节点；禁用、分支跳过、
        // 失败拦停后的后续节点根本不进这两处，上一轮 NG 会跨轮残留并被画布/结果字段读到。
        for (NodeBase *n : nodes)
            if (n) n->resetRoundState();

        m_dispatchedNodes.clear();
        // 保留原执行器生命周期序号的递增位置：计划/拓扑拒绝也按历史行为消耗号码，
        // 避免改变 {round.sequence}、UI 旧轮判断和既有停止条件。
        const quint64 executorSequence = ++m_roundSequence;
        const QString roundFlowName = flowName();
        QList<NodeBase *> sortedNodes;
        const bool planDriven = m_planDriven.load(std::memory_order_relaxed);
        if (planDriven) {
            // 编译会读节点参数/订阅并调用注册表描述，不能在图缓存锁内进行（锁序纪律）。
            // OP-070：计划编译是计划模式每轮固定开销，单独成段；仅画像开启时计时。
            const bool profilePlanCompile = phaseProfilingEnabled();
            QElapsedTimer planCompileTimer;
            if (profilePlanCompile)
                planCompileTimer.start();
            QString planDiagnostic;
            QList<NodeBase *> planOrder;
            const QList<MyProject::Connection *> &planConnections =
                graphSnapshot.snapshot().connections;
            const PlanCompileKey planKey = computePlanCompileKey(nodes, planConnections);
            const bool planCacheHit = m_planCompileCache.valid
                && m_planCompileCache.key == planKey
                && m_planCompileCache.sourceNodes == nodes;
            if (planCacheHit) {
                ++m_planCompileCacheHits;
                if (m_planCompileCache.success) {
                    planOrder = m_planCompileCache.orderedNodes;
                    {
                        QMutexLocker diagnosticLock(&m_planDiagnosticMutex);
                        m_lastPlanDiagnostic = m_planCompileCache.diagnostic;
                    }
                } else {
                    planDiagnostic = m_planCompileCache.diagnostic;
                }
            } else {
                ++m_planCompileBuilds;
                planOrder = compilePlanOrderedNodes(nodes, planConnections, &planDiagnostic);
                m_planCompileCache.valid = true;
                m_planCompileCache.success = !planOrder.isEmpty();
                m_planCompileCache.key = planKey;
                m_planCompileCache.sourceNodes = nodes;
                m_planCompileCache.orderedNodes = planOrder;
                if (m_planCompileCache.success) {
                    m_planCompileCache.diagnostic = lastPlanDiagnostic();
                } else {
                    m_planCompileCache.diagnostic = planDiagnostic;
                }
            }
            if (profilePlanCompile) {
                recordPhaseSample(QStringLiteral("plan_compile"),
                                  planCompileTimer.nsecsElapsed() / 1000);
            }
            if (planOrder.isEmpty()) {
                {
                    QMutexLocker diagnosticLock(&m_planDiagnosticMutex);
                    m_lastPlanDiagnostic = planDiagnostic;
                }
                {
                    QMutexLocker stateLocker(&m_mutex);
                    setRunState(ExecutionState::Stopped);
                }
                UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
                emit executionError(planDiagnostic, workerSession);
                emit executionStopped(workerSession);
                break;
            }
            sortedNodes = planOrder;
        }
        {
            m_diagPhase.store(3, std::memory_order_relaxed);   // 诊断：等图锁 / 图锁内
            QMutexLocker cacheLock(&m_graphCacheMutex);
            // S1 Stage 1b：轮首安全点消费"删节点待清理"登记（GUI 侧只登记、不取本锁）
            applyPendingCachePurgesLocked();
            m_roundModuleVars.clear();
            m_roundReferenceableModules.clear();
            const quint64 parameterRevision = parameterReferenceRevision(nodes);
            const bool referencesChanged = parameterRevision != m_graphParameterRevision;
            const bool needRebuild = planDriven || m_graphStructureDirty || referencesChanged
                || m_cachedSortedNodes.isEmpty() || !cacheMatchesScene(nodes);
            if (needRebuild) {
                rebuildIncomingIndex(nodes, graphSnapshot.snapshot().connections);
                m_graphParameterRevision = parameterRevision;
                if (planDriven) {
                    // 计划已在进入图锁前编译完成；激活集合在下面按源节点/条件结果重建。
                    // 计划序同时作为缓存拓扑序：collectLoopBody 按它给循环体排序，
                    // 不写会让计划模式下的循环体执行顺序退化为 BFS 顺序。
                    m_cachedSortedNodes = sortedNodes;
                    m_graphStructureDirty = false;
                    ++m_planDrivenRounds;
                } else {
                    QList<NodeBase *> topoOut;
                    if (!topologicalSort(nodes, topoOut)) {
                        m_cachedSortedNodes.clear();
                        m_graphStructureDirty = true;
                        cacheLock.unlock();
                        {
                            QMutexLocker stateLocker(&m_mutex);
                            setRunState(ExecutionState::Stopped);
                        }
                        UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
                        emit executionError(tr("流程中存在循环连接，无法确定执行顺序。"),
                                            workerSession);
                        emit executionStopped(workerSession);   // 终态信号：恢复界面按钮状态
                        break;
                    }
                    m_cachedSortedNodes = topoOut;
                    m_graphStructureDirty = false;
                }
            }
            if (!planDriven)
                sortedNodes = m_cachedSortedNodes;
        }
        m_diagPhase.store(4, std::memory_order_relaxed);   // 诊断：已出图锁/节点循环前

        // 计划编译与拓扑检查均已通过：从此进入节点调度才消耗 run 内 roundId。
        // 此后即使立即停止/失败/中止，号码也不回收、不回填。
        const quint64 roundSequence =
            m_runRoundSequence.fetch_add(1, std::memory_order_acq_rel) + 1;
        const QString roundRunId = activeRunId;
        // OP-041/GTM：本轮对应的外部触发号（0 = 非外部触发，由采集端口分配轮级令牌）。
        // 只取“下一轮槽位”：手动/连续轮不得误取待补跑队列里的触发号。
        quint64 roundTriggerId = 0;
        // OP-041/VM 4.4：GTM 单调触发号只由通信/事件匹配触发分配。硬触发轮在轮首
        // 尚未等到相机帧，此时占号会在停止/空转/丢帧时虚增，不能冒充 PLC/Line0 计数；
        // 硬触发轮使用采集端口分配的轮级令牌，真实硬件计数对账须由 PLC 通信触发下发
        // 触发号或现场以 SDK 帧序号/编码器计数为准。
        {
            QMutexLocker triggerLock(&m_mutex);
            roundTriggerId = m_nextRoundTriggerId;
            m_nextRoundTriggerId = 0;
        }
        {
            QMutexLocker identityLock(&m_currentRoundIdentityMutex);
            m_currentRoundRunId = roundRunId;
            m_currentRoundId = roundSequence;
            m_currentRoundThreadId = QThread::currentThreadId();
        }
        // 每轮只保留本轮读取所需的轮次桶；旧轮迟到失败之后若又重建旧键，
        // 由下一轮的清理再次回收，避免按轮哈希随运行轮数无限增长。
        CommunicationNodeBase::resetRoundSendWriteFailures(m_runContext.get());
        // 同一身份发布进运行上下文块：发送路径只持块，即可把失败归属到本轮（OP-042）。
        m_runContext->setRoundIdentity(roundRunId, roundSequence, roundTriggerId);
        m_runContext->setFlowName(roundFlowName);
        const auto clearCurrentRoundIdentity = qScopeGuard([this] {
            m_runContext->setRoundIdentity(QString(), 0, 0);
            m_runContext->setFlowName(QString());
            QMutexLocker identityLock(&m_currentRoundIdentityMutex);
            m_currentRoundRunId.clear();
            m_currentRoundId = 0;
            m_currentRoundThreadId = nullptr;
        });

        std::shared_ptr<vfp::domain::IRoundCapturePort> capturePort;
        {
            QMutexLocker captureLock(&m_capturePortMutex);
            capturePort = m_roundCapturePort;
        }
        bool captureRoundBegun = false;
        bool roundCanExecute = true;
        if (capturePort) {
            vfp::domain::RoundCaptureContext captureContext;
            captureContext.runId = roundRunId;
            captureContext.roundId = roundSequence;
            captureContext.flowName = roundFlowName;
            captureContext.triggerId = roundTriggerId;
            QString captureError;
            bool begun = false;
            try {
                begun = capturePort->beginCaptureRound(captureContext, &captureError);
            } catch (const std::exception &error) {
                captureError = QStringLiteral("采集轮首端口异常：%1")
                                   .arg(QString::fromLocal8Bit(error.what()));
            } catch (...) {
                captureError = QStringLiteral("采集轮首端口抛出未知异常");
            }
            if (!begun) {
                roundCanExecute = false;
                m_roundHadFailure = true;
                m_roundAborted = true;
                if (captureError.isEmpty())
                    captureError = QStringLiteral("采集会话未能建立，本轮不继续执行");
                UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
                emit executionError(QStringLiteral("流程 %1：%2").arg(roundFlowName, captureError),
                                    workerSession);
            } else {
                captureRoundBegun = true;
            }
        }
        const auto captureCancelGuard = qScopeGuard([&] {
            if (captureRoundBegun && capturePort) {
                try { capturePort->cancelCaptureRound(); } catch (...) {}
            }
        });

        VFP_EXEC_DEBUG << "Sorted nodes count:" << sortedNodes.size();

        // 每轮执行前构建激活集合。计划后端只覆盖无分支 DAG，计划中的每个节点都应按拓扑序
        // 执行（禁用节点由 NodeBase::execute 自行跳过算法并透传）；旧后端仍只激活源节点，
        // 条件分支在节点执行后通过 activateDownstream 动态传播。
        {
            QMutexLocker cacheLock(&m_graphCacheMutex);
            m_activeNodes.clear();
            // 计划与旧链使用同一份源节点激活规则：只有无入边的源节点首轮执行，
            // 其余节点由 activateDownstream 按连线/条件结果逐段激活。
            for (NodeBase *n : sortedNodes) {
                const auto incIt = m_incoming.constFind(n);
                const bool hasVisualInput = incIt != m_incoming.cend() && !incIt->isEmpty();
                bool hasConditionalVisualInput = false;
                if (incIt != m_incoming.cend()) {
                    for (MyProject::Connection *connection : *incIt) {
                        if (connection && qobject_cast<ConditionalNode *>(
                                connection->getSourceNode())) {
                            hasConditionalVisualInput = true;
                            break;
                        }
                    }
                }
                bool hasParameterReferenceInput = false;
                for (int sourceModuleId : referencedModuleIds(n)) {
                    if (NodeBase *source = m_nodesByModuleId.value(sourceModuleId, nullptr)) {
                        if (source != n) {
                            hasParameterReferenceInput = true;
                            break;
                        }
                    }
                }
                // 条件画布下游不能因文本引用或“根节点”扫描被无条件激活；
                // 其最终激活由 ConditionalNode 的选中端口决定。
                if (!hasConditionalVisualInput && !hasVisualInput && !hasParameterReferenceInput)
                    m_activeNodes.insert(n);
            }
        }

        // FR15.10 子流程：轮首收集被引用定义的成员/边界（同循环体 P3 模式，worker 线程私有）。
        // 必须在 m_loopBodyNodes 填充之后：与循环体交叉的成员让位给循环体（v1 限制）。
        collectSubFlowBodies(subFlowDefs, nodes);

        // L 复核：isLastNode 必须是"本轮真正执行完的最后一个节点"。原用整图拓扑下标，
        // 若末尾节点是循环体/子流程体成员或未激活分支（主遍历都会 continue），整轮
        // 没有任何 executeNode 拿到 isLastNode=true ⇒ imageReady 永不发出、主预览不刷新。
        // 口径与 executeFrom() 的 lastKept 一致，跳过条件也必须与主遍历完全相同。
        NodeBase *lastExecuted = nullptr;
        for (NodeBase *n : sortedNodes) {
            if (!n || m_loopBodyNodes.contains(n) || m_subFlowBodyNodes.contains(n))
                continue;
            if (!m_activeNodes.contains(n))
                continue;
            lastExecuted = n;
        }

        for (int i = 0; roundCanExecute && i < sortedNodes.size(); i++) {
            NodeBase *node = sortedNodes[i];
            // 循环体节点由所属 LoopNode 统一调度执行，主遍历不再重复执行（P3）
            if (m_loopBodyNodes.contains(node)) {
                // 内联 LoopNode 可能已经执行过该成员。此时外层遍历只能排除重复调度，
                // 不能再发 skipped，否则会把成功结果覆盖为“未执行/中止”。
                if (!m_dispatchedNodes.contains(node))
                    recordNodeSkipped(node, QStringLiteral("循环体由循环节点统一调度"));
                continue;
            }
            // 子流程体节点由调用点（SubFlowNode）内联调度执行，主遍历不再重复执行（FR15.10）
            if (m_subFlowBodyNodes.contains(node)) {
                if (!m_dispatchedNodes.contains(node))
                    recordNodeSkipped(node, QStringLiteral("子流程体由调用点统一调度"));
                continue;
            }
            VFP_EXEC_DEBUG << "Executing node:" << node->fullName();
            locker.relock();
            if (isHaltedExecutionState(m_runContext->state())) {
                // 既有缺陷修复（由新压测段 + 阶段探针定位）：**必须先解锁再 break**。
                // 旧实现在持有 m_mutex 时 break，随后轮末/循环尾的 `QMutexLocker ml(&m_mutex)`
                // 会对同一把**非递归**锁再次加锁 → **自死锁**：worker 永不退出、停止/退出失效。
                // 触发条件：停止请求落在"轮内"（阶段探针实测卡在"轮末·信号后"）。
                locker.unlock();
                if (m_runContext->state() == ExecutionState::Stopped) {
                    m_roundAborted = true;   // 人为中断：本轮只是半截流程，轮末不得写成整轮 OK
                    emit executionStopped(workerSession);
                }
                break;
            }
            
            if (m_runContext->state() == ExecutionState::Paused) {
                parkWhilePausedLocked();   // 真停稳才上报 executionParked
            }
            
            if (isHaltedExecutionState(m_runContext->state())) {
                locker.unlock();   // 同上：持 m_mutex 时 break 会在轮末/循环尾再锁同一把锁 → 自死锁
                if (m_runContext->state() == ExecutionState::Stopped) {
                    m_roundAborted = true;   // 人为中断（含"暂停中被停止"）：轮末不得写成整轮 OK
                    emit executionStopped(workerSession);
                }
                break;
            }
            locker.unlock();

            // 条件分支：未激活节点跳过执行并清空输出，防止下游误用旧数据
            if (!m_activeNodes.contains(node)) {
                VFP_EXEC_DEBUG << "Node skipped (inactive branch):" << node->fullName();
                skipInactiveBranch(node);
                continue;
            }
            
            m_diagPhase.store(5, std::memory_order_relaxed);   // 诊断：节点循环
            m_diagNodeId.store(node->moduleId(), std::memory_order_relaxed);
            executeNode(node, node == lastExecuted, planDriven);
            m_diagNodeId.store(-1, std::memory_order_relaxed);
            // 计划/旧链都按条件结果激活下游；非条件节点激活全部直接后继。
            // 这样计划图里的未选分支会走同一套“清空输出 + nodeSkipped”路径。
            if (!m_lastNodeAborted)
                activateDownstream(node);

            // 循环执行：由 LoopNode 统一调度全部迭代（1..loopCount），主遍历已跳过循环体节点（P3）
            if (LoopNode *loopNode = qobject_cast<LoopNode *>(node)) {
                const int cnt = qMax(1, node->getParam(QStringLiteral("loopCount")).toInt());
                executeLoop(loopNode, cnt);
                if (!m_lastNodeSuccess && m_stopOnFailure) {
                    QMutexLocker fl(&m_mutex);
                    setRunState(ExecutionState::Stopped);
                    break;
                }
            }

            // 失败中断策略：节点失败且开启停止时，立即停止流程（对标 VisionMaster）
            if (!m_lastNodeSuccess && m_stopOnFailure && !m_lastNodeAborted) {
                {
                    QMutexLocker failLocker(&m_mutex);
                    setRunState(ExecutionState::Stopped);
                }
                UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
                QString failMessage = QStringLiteral("节点 %1 执行失败，流程已停止（可在流程标签右键菜单或「设置 → 运行策略」关闭「判 NG/失败时停止流程」）")
                                          .arg(node->fullName());
                const QString failReason = nodeFailureReason(node);
                if (!failReason.isEmpty())
                    failMessage += QStringLiteral("；原因：%1").arg(failReason);
                emit executionError(failMessage, workerSession);
                break;
            }
            // 节点内部取消（例如 DelayNode 的可取消等待返回 false）：即使 stopOnFailure=false
            // 也必须停止调度后续节点；状态已由 stop/abandoned 置位，这里不再重复发停止信号。
            if (m_lastNodeAborted)
                break;

            // 单步模式：每执行完一个节点后暂停，等待下一步命令
            {
                QMutexLocker stepLocker(&m_mutex);
                if (m_stepMode && m_runContext->state() == ExecutionState::Running) {
                    setRunState(ExecutionState::Paused);
                    emit executionPaused(workerSession);
                }
            }
        }
        
        m_diagPhase.store(6, std::memory_order_relaxed);   // 诊断：轮末·落库前
        QElapsedTimer roundEndTimer;
        const bool roundEndProfiling = m_phaseProfiling.load(std::memory_order_relaxed);
        if (roundEndProfiling) roundEndTimer.start();
        // 轮末统一判定"这一轮是不是被人为中止的半截流程"（2026-10-25 复核 P2-1 残留）。
        // 只在主遍历的两个 break 点置位不够：循环体 executeLoop 在多个点直接 return、
        // 子流程 executeSubFlow 遇停止也直接返回——若那条路径恰好是最后一节点，主遍历
        // 自然结束，轮末仍会写 passed=true 的汇总。这里一处兜住所有退出路径。
        if (m_userStopRequested.load(std::memory_order_relaxed)
            || m_runContext->state() == ExecutionState::Error)
            m_roundAborted = true;   // 人为停止或 abandoned 均不得把半截流程写成整轮 OK
        m_userStopRequested.store(false, std::memory_order_relaxed);
        FlowRoundSnapshot snapshot;
        snapshot.flowName = roundFlowName;
        snapshot.sequence = executorSequence;
        snapshot.sceneBindingGeneration = m_sceneBindingGeneration.load(std::memory_order_acquire);
        snapshot.configurationVersion = m_roundConfigurationVersion;
        snapshot.executionGeneration = executionGeneration;
        snapshot.sessionGeneration = workerSession;
        snapshot.aborted = m_roundAborted;
        snapshot.passed = !m_roundHadFailure && !m_roundAborted;
        // 在自动上报与发送排空之前冻结纯算法判定：后续入队/回执失败只能影响最终 passed。
        snapshot.algorithmPassed = snapshot.passed;
        snapshot.finishedAt = QDateTime::currentDateTimeUtc();
        QHash<int, QVariantMap> moduleVars;
        {
            QMutexLocker cacheLock(&m_graphCacheMutex);
            moduleVars = m_roundModuleVars;
        }
        snapshot.moduleVars = moduleVars;
        // OP-022：同一冻结快照可直接转换为类型化 RoundResult。runId 是本次启动会话 UUID，
        // roundId 是 run 内序号；通信字段 round.sequence 另用 executorSequence 保持旧口径。
        snapshot.payload = RoundVariableFeed::roundPayload(
            GlobalVariableManager::instance()->variables(), moduleVars);
        snapshot.payload.insert(QStringLiteral("flow.name"), snapshot.flowName);
        snapshot.payload.insert(QStringLiteral("round.sequence"), QVariant::fromValue(snapshot.sequence));
        // OP-041/GTM：外部触发号随本轮冻结进 payload（0 = 非外部触发，不插入缺省键）。
        if (roundTriggerId > 0)
            snapshot.payload.insert(QStringLiteral("round.triggerId"),
                                    QVariant::fromValue<quint64>(roundTriggerId));
        // OP-033：本轮冻结的配置版本随结果发布，报告/记录可追溯到产生它的配置状态。
        snapshot.payload.insert(QStringLiteral("round.configurationVersion"),
                                QVariant::fromValue<quint64>(snapshot.configurationVersion));
        // 此时尚未发送，报文只能声明算法结果，不能把本地写入或 PLC ACK 提前说成成功。
        snapshot.payload.insert(QStringLiteral("round.algorithmPassed"), snapshot.passed);
        // OP-022：唯一一份在 worker 冻结的类型化结果；自动上报与 UI 只消费它，
        // 不再各自从最终 passed（可能已含发送失败）重新推导。
        snapshot.roundResult = vfp::domain::makeRoundResultFromPayload(
            roundRunId, roundSequence, snapshot.flowName, snapshot.algorithmPassed,
            snapshot.aborted, snapshot.payload, {}, snapshot.moduleVars);
        snapshot.roundResult.executorSequence = executorSequence;
        snapshot.roundResult.triggerId = roundTriggerId;
        if (captureRoundBegun && capturePort) {
            if (m_roundAborted) {
                // 人为停止/abandoned：半截流程不做缺帧结算，也不写整轮 OK 汇总。
                try { capturePort->cancelCaptureRound(); } catch (...) {}
                captureRoundBegun = false;
            } else {
                bool captureHealthy = false;
                try {
                    captureHealthy = capturePort->finishCaptureRound(snapshot.roundResult);
                } catch (const std::exception &error) {
                    snapshot.roundResult.diagnostics.append(
                        QStringLiteral("采集轮末端口异常：%1")
                            .arg(QString::fromLocal8Bit(error.what())));
                } catch (...) {
                    snapshot.roundResult.diagnostics.append(
                        QStringLiteral("采集轮末端口抛出未知异常"));
                }
                if (!captureHealthy) {
                    snapshot.roundResult.finalPassed = false;
                    m_roundHadFailure = true;
                }
                captureRoundBegun = false;   // finish 已结束会话，作用域守卫不得再 cancel
            }
        }
        // 输出端口在发送排空之前消费同一份结果：先给当前执行/采集判定，
        // 轮末发送结算后再用包含通信失败的最终值更新汇总与快照。
        snapshot.roundResult.finalPassed = !m_roundHadFailure && !m_roundAborted;
        RoundReportHandler reportHandler;
        QVector<std::shared_ptr<vfp::domain::IRoundOutputPort>> outputPorts;
        {
            QMutexLocker reportLock(&m_reportHandlerMutex);
            reportHandler = m_roundReportHandler;
            outputPorts = m_roundOutputPorts;
        }
        if (!snapshot.aborted && (!outputPorts.isEmpty() || reportHandler)) {
            if (!outputPorts.isEmpty()) {
                // 端口是生产唯一副作用入口：即使 handler 也被注入也不并行调用，避免双入队。
                if (reportHandler)
                    VFP_EXEC_DEBUG << "round: output ports and report handler both set; ports win";
                const auto summary =
                    vfp::domain::dispatchRound(snapshot.roundResult, outputPorts, m_runContext);
                if (summary.sendFailed) {
                    m_roundHadFailure = true;
                    UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
                    emit executionError(
                        summary.diagnostics.isEmpty()
                            ? QStringLiteral("本轮输出端口未完成交付，本轮判 NG")
                            : QStringLiteral("本轮输出端口失败：%1")
                                  .arg(summary.diagnostics.join(QStringLiteral("；"))),
                        workerSession);
                }
            } else {
                bool accepted = false;
                try {
                    accepted = reportHandler(snapshot, m_runContext);
                } catch (...) {
                    // 应用层异常不能越过轮末收口或导致 worker 退出。
                }
                if (!accepted) {
                    m_roundHadFailure = true;
                    UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
                    emit executionError(QStringLiteral("本轮自动上报未能入队，本轮判 NG"),
                                        workerSession);
                }
            }
        }
        // P1-11 报表：轮末追加一条「整轮汇总」记录（见 InspectionRecord.h 的 kRoundSummaryNodeName）。
        // 为什么在这里做：记录是"每节点一条"且无轮次标识，报表据此只能算节点执行通过率、算不出良率；
        // 本行让"良率/趋势"有可靠口径。此刻 m_roundHadFailure 还没被 recordRoundFinished 复位，取值有效。
        //
        // 中途被停止的一轮**不写汇总行**（2026-10-25 复核 P2-1）：半截流程写 passed=true 会让
        // 良率把一次人为中断记成一件 OK 产品（YieldMonitor 只读这类汇总行）——宁可这一轮不出现在
        // 良率口径里，也不谎报。已执行节点的那几条记录照常落库，追溯不丢。
        // 发送失败计数（2026-10-30 r19 P1-11）：sendData 入队即报成功，真正的写在稍后
        // 执行；写失败原先只进界面日志，本轮仍记「通过」。这里在写结果前拦下。
        // P1 复核：连续模式轮次不经 startExecution，轮首排空不覆盖本轮——
        // 判红取差值前先有界排空，让本轮入队的发送在读取前落地并记账。
        // AH2：在途写入未排空时不得判 OK——否则设备可能没收到指令，记录却是通过；
        // 这是安全侧偏差：宁可本轮 NG，也不把真实失败放行或延迟到下一轮。
        const bool sendDrained = CommunicationNodeBase::waitSendDrain(m_runContext.get(), 2000);
        if (!sendDrained) {
            m_roundHadFailure = true;
            // AH2b：超时不推进基线——迟到失败属于本轮，若推进基线会在下一轮差值里再算一次。
            m_sendFailureBaselineDeferred = true;
            UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
            emit executionError(QStringLiteral("轮末发送排空超时（2000ms），存在未完成的异步写入，本轮判 NG"),
                                workerSession);
        }
        const int roundSendFailures =
            CommunicationNodeBase::sendWriteFailureCountForRound(
                m_runContext.get(), roundRunId, roundSequence);
        // 无身份发送单独累计，只用基线差值统计本轮新增；具名失败严格按本轮身份读取。
        // 不能从包含所有轮次的流程总桶做差值，否则旧轮在新轮途中迟到的失败会串入新轮。
        const int unattributedFailures = qMax(
            0, CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(m_runContext.get())
                   - m_sendFailuresAtRoundStart);
        const int sendFailures = roundSendFailures + unattributedFailures;
        // 排空成功才推进无身份基线；超时保留旧基线并置 deferred，
        // 下一轮启动前必须排空、重取基线，迟到失败因此不会重复计入后续轮。
        if (sendDrained) {
            m_sendFailuresAtRoundStart =
                CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(m_runContext.get());
            m_sendFailureBaselineDeferred = false;
        }

        releaseRoundOutputsOverBudget();   // r19 P2-3：轮末按预算释放图像输出
        if (sendFailures > 0) {
            m_roundHadFailure = true;
            UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
            emit executionError(QStringLiteral("本轮有 %1 次发送失败（PLC/下位机可能没收到），"
                                        "本轮按不通过记账").arg(sendFailures), workerSession);
        }
        if (m_roundAborted) {
            VFP_EXEC_DEBUG << "Round aborted by stop; round-summary row skipped";
        } else {
            // OP-022：汇总行只从冻结的 RoundResult 映射；finalPassed 单独携带
            // 上报/发送结算后的最终判定，不回写 result.passed（工件/算法判定）。
            // 时间戳在结算后刷新：构造快照时尚未做发送排空与落库，不能冒充轮末时间。
            snapshot.roundResult.finishedAt = QDateTime::currentDateTimeUtc();
            snapshot.roundResult.finalPassed = !m_roundHadFailure;
            appendPendingResult(vfp::domain::roundSummaryRecord(snapshot.roundResult));
        }
        // 轮末批量落库：整轮结果一个事务提交。放在统计之前，保证本轮记录已落库。
        deliverPendingResults(snapshot.roundResult);
        {
            // 节点执行期已结束：先撤销当前身份，再发 roundFinished。
            // 防止信号回调里的同步/手工执行被误记到刚结束的一轮；早退路径仍由守卫清理。
            QMutexLocker identityLock(&m_currentRoundIdentityMutex);
            m_currentRoundRunId.clear();
            m_currentRoundId = 0;
            m_currentRoundThreadId = nullptr;
        }
        m_diagPhase.store(7, std::memory_order_relaxed);   // 诊断：轮末·落库后

        // 轮次统计 + 周期性进程资源采样/日志
        const qint64 roundMs = roundTimer.elapsed();
        snapshot.passed = !m_roundHadFailure && !m_roundAborted;
        snapshot.finishedAt = QDateTime::currentDateTimeUtc();
        recordRoundFinished(roundMs);
        // AF1：该信号此前只声明未发射，性能面板的「流程总耗时」永远不更新。
        emit flowExecutionTime(roundMs);
        m_diagPhase.store(8, std::memory_order_relaxed);   // 诊断：轮末·统计后

        emit roundFinished(snapshot);
        // 轮次数据/统计已全部结算；先开放重启，再发 executionFinished。
        // EXEC-09 在该信号回调中 stop+start 的合法快速重启必须继续可用。
        m_roundActive.store(false, std::memory_order_release);
        emit executionFinished(workerSession);
        if (roundEndProfiling) {
            // OP-070 第七段：本轮对外广播（队列/UI 事件投递）累计；轮末三条信号本身仍计入 round_end。
            recordPhaseSample(QStringLiteral("queue_ui"), m_queueUiNs / 1000);
            recordPhaseSample(QStringLiteral("round_end"), roundEndTimer.nsecsElapsed() / 1000);
        }
        m_diagPhase.store(9, std::memory_order_relaxed);   // 诊断：轮末·信号后（接下来是节拍/回转）

        // 连续模式 / 硬触发模式：自动循环执行（硬触发模式由相机触发帧门控每次循环）
        FlowMode currentMode;
        {
            QMutexLocker ml(&m_mutex);
            currentMode = m_runContext->flowMode();
        }
        const bool singleRound = m_singleRoundSession.load(std::memory_order_acquire);
        const bool continuousOverride =
            m_continuousOverrideSession.load(std::memory_order_acquire);
        if (!singleRound
            && (currentMode == FlowMode::Continuous || currentMode == FlowMode::HardwareTrigger
                || continuousOverride)) {
            // 检查是否已被手动停止
            {
                QMutexLocker ml(&m_mutex);
                if (m_runContext->state() != ExecutionState::Running) {
                    break;
                }
            }

            // 硬触发模式：若流程中没有相机图像源，则无从等待触发帧，
            // 不允许无意义地空转，直接结束本轮（等待用户切换模式）
            if (currentMode == FlowMode::HardwareTrigger) {
                bool hasCameraSource = false;
                for (NodeBase *n : sortedNodes) {
                    if (n && n->isCameraSource()) {
                        hasCameraSource = true;
                        break;
                    }
                }
                if (!hasCameraSource) {
                    VFP_DEBUG << "Hardware-trigger flow has no camera source, exiting loop";
                    break;
                }
            }

            // 连续/硬触发：按可配置节拍调度（默认 0，由相机/触发事件驱动），不再固定限速（E6）
            // WS-18：用可取消等待，停止即刻返回（旧写法 QThread::msleep 最长要等满一个间隔）。
            // 返回 false 表示已被停止，下一圈顶部的状态检查会退出循环。
            const int intervalMs = m_loopIntervalMs.load(std::memory_order_relaxed);
            if (intervalMs > 0)
                interruptibleSleep(intervalMs);
            continue;
        }

        // S9：软触发模式下的外部触发排队补跑——本轮结束后逐笔消费待补跑（有界，见 requestExternalRound）。
        // N-1：消费检查与"退出置 Idle"必须同一临界区。否则触发恰落在两次独立加锁之间时
        // （状态仍为 Running）requestExternalRound 会成功排队（GTM 已计数并 triggerFired），
        // 而本线程已决定退出 → 该笔 pending 悬空，下次起轮（含界面手动"开始执行"）白多跑一轮。
        {
            QMutexLocker ml(&m_mutex);
            if (workerSession != m_sessionGeneration.load(std::memory_order_acquire)
                && m_runContext->state() == ExecutionState::Running) {
                // 旧轮结算期间已接受新启动请求：不得写 Idle 或消费新会话的排队触发。
                continue;
            }
            if (!singleRound && currentMode == FlowMode::SoftwareTrigger
                && m_pendingExternalRounds > 0
                && m_runContext->state() == ExecutionState::Running) {
                --m_pendingExternalRounds;
                // 待补跑轮对应的触发号移入下一轮槽位（无触发号的旧调用保持 0）。
                m_nextRoundTriggerId = m_pendingTriggerIds.isEmpty()
                    ? 0 : m_pendingTriggerIds.dequeue();
                continue;
            }
            if (m_runContext->state() != ExecutionState::Error
                && m_runContext->state() != ExecutionState::Stopped) {
                // abandoned 的 Error 必须保留到线程退出；用户停止留下的 Stopped
                // 也不能被软触发收口改写成 Idle，否则界面会以为只是普通跑完。
                setRunState(ExecutionState::Idle);
            }
        }
        break;
    }
    
    QMutexLocker locker(&m_mutex);
    if (m_runContext->state() != ExecutionState::Running)
        m_workerFinalizing.store(true, std::memory_order_release);
    if (m_abandoned.load(std::memory_order_acquire)) {
        // 不可恢复终局：worker 退出也不能把 Error 回落成 Idle/Stopped。
        locker.unlock();
        drainBackgroundWrites();
        emit executionSessionEnded(workerSession);
        t_workerControlSession = 0;
        return;
    }
    if (m_runContext->state() == ExecutionState::Running) {
        // 刚被重新启动：回到主循环执行它，而不是退出线程并把状态覆盖回 Idle。
        // 这是新会话而不是旧会话结束，不能发 sessionEnded 误清运行按钮。
        m_workerFinalizing.store(false, std::memory_order_release);
        locker.unlock();
        continue;
    }
    setRunState(ExecutionState::Idle);
    locker.unlock();
    drainBackgroundWrites();
    emit executionSessionEnded(workerSession);
    t_workerControlSession = 0;
    return;
    }
}

bool FlowExecutor::topologicalSort(const QList<NodeBase *> &nodes, QList<NodeBase *> &outSorted)
{
    outSorted.clear();
    QSet<NodeBase *> visited;
    QSet<NodeBase *> tempMarked;

    for (NodeBase *node : nodes) {
        if (!visited.contains(node)) {
            if (!visit(node, visited, tempMarked, outSorted)) {
                outSorted.clear();
                return false;
            }
        }
    }
    return true;
}

bool FlowExecutor::cacheMatchesScene(const QList<NodeBase *> &nodes) const
{
    if (m_cachedSortedNodes.size() != nodes.size()) {
        return false;
    }
    QSet<NodeBase *> ns;
    for (NodeBase *n : nodes) {
        ns.insert(n);
    }
    for (NodeBase *n : m_cachedSortedNodes) {
        if (!n || !ns.contains(n)) {
            return false;
        }
    }
    return true;
}

QString FlowExecutor::lastPlanDiagnostic() const
{
    QMutexLocker locker(&m_planDiagnosticMutex);
    return m_lastPlanDiagnostic;
}

void FlowExecutor::recordPhaseSample(const QString &phase, qint64 elapsedUs)
{
    if (!m_phaseProfiling.load(std::memory_order_relaxed))
        return;
    QMutexLocker statsLocker(&m_statsMutex);
    m_stats.onPhaseSample(phase, elapsedUs);
}

QList<NodeBase *> FlowExecutor::compilePlanOrderedNodes(
    const QList<NodeBase *> &nodes,
    const QList<MyProject::Connection *> &connections,
    QString *diagnostic)
{
    // 计划模式已支持“直线 DAG + 条件分支的运行时激活”：拓扑仍由计划冻结，
    // 条件节点执行后按选中端口激活下游。循环体和子流程有额外调度语义，继续明确拒绝，
    // 不能用普通拓扑顺序替代。
    // 循环体/子流程体都由各自的调用节点统一调度，主遍历按 m_loopBodyNodes /
    // m_subFlowBodyNodes 跳过：计划只需冻结拓扑，迭代与内联语义仍走既有
    // executeLoop / executeSubFlow（与旧链同一实现）。

    vfp::domain::GraphDocument document;
    document.flowName = flowName();
    QHash<QString, NodeBase *> byUid;
    for (NodeBase *node : nodes) {
        if (!node) continue;
        QString uid = node->property("vfpNodeUid").toString();
        if (uid.isEmpty()) {
            uid = vfp::domain::makeNodeUid();
            node->setProperty("vfpNodeUid", uid);
        }
        byUid.insert(uid, node);
        vfp::domain::GraphNode graphNode;
        graphNode.uid = uid;
        graphNode.moduleId = node->moduleId();
        graphNode.typeId = node->property("vfpNodeTypeId").toString();
        graphNode.name = node->name();
        graphNode.enabled = node->isEnabled();
        const QMap<int, NodeBase::InputBinding> subscriptions = node->inputBindings();
        for (auto it = subscriptions.cbegin(); it != subscriptions.cend(); ++it) {
            graphNode.inputBindings.append(QJsonObject{
                {QStringLiteral("slot"), it.key()},
                {QStringLiteral("sourceModuleId"), it.value().sourceModuleId},
                {QStringLiteral("sourcePort"), it.value().sourcePort}});
        }
        // 参数原文从节点快照读取；表达式必须保留，执行期仍由旧参数解析器按轮替换。
        const QList<QString> keys = node->getAllParamNames();
        for (const QString &key : keys)
            graphNode.params.insert(key, QJsonValue::fromVariant(node->getParam(key)));
        document.nodes.append(graphNode);
        document.legacyModuleIds.insert(uid, node->moduleId());
    }
    for (MyProject::Connection *connection : connections) {
        if (!connection) continue;
        NodeBase *from = connection->getSourceNode();
        NodeBase *to = connection->getDestinationNode();
        if (!from || !to) continue;
        vfp::domain::GraphEdge edge;
        edge.uid = connection->property("vfpEdgeUid").toString();
        if (edge.uid.isEmpty()) edge.uid = vfp::domain::makeEdgeUid();
        edge.from = from->property("vfpNodeUid").toString();
        edge.to = to->property("vfpNodeUid").toString();
        edge.fromPort = connection->getSourcePort();
        edge.toPort = connection->getDestinationPort();
        document.edges.append(edge);
    }

    const vfp::domain::ValidateConfig config =
        vfp::domain::makeRegistryValidateConfig(document);
    QString compileError;
    const vfp::domain::ExecutionPlan plan =
        vfp::domain::compilePlan(document, config, &compileError);
    if (!vfp::domain::validatePlan(plan, &compileError)) {
        if (diagnostic) {
            // OP-032：工程级预诊断要把全部引用缺失带出，不能只报第一条——
            // 现场一次改参可能同时打断多个下游引用，逐条修太慢且容易漏。
            QStringList all = vfp::domain::formatValidationIssues(document, plan.diagnostics);
            if (all.isEmpty())
                all.append(compileError);
            *diagnostic = QStringLiteral("计划编译失败（%1 项）：%2")
                              .arg(all.size()).arg(all.join(QStringLiteral("；")));
        }
        return {};
    }
    QList<NodeBase *> ordered;
    for (const auto &planNode : plan.nodes) {
        NodeBase *node = byUid.value(planNode.uid, nullptr);
        if (!node) {
            if (diagnostic) *diagnostic = QStringLiteral("计划节点无法映射回本轮存活场景");
            return {};
        }
        ordered.append(node);
    }
    if (diagnostic) diagnostic->clear();
    {
        QMutexLocker locker(&m_planDiagnosticMutex);
        m_lastPlanDiagnostic = QStringLiteral("planVersion=%1 nodes=%2 bindings=%3 digest=%4")
                                   .arg(plan.planVersion)
                                   .arg(plan.nodes.size())
                                   .arg(plan.bindings.size())
                                   .arg(QString::fromLatin1(plan.graphDigest.toHex().left(12)));
    }
    return ordered;
}

FlowExecutor::PlanCompileKey FlowExecutor::computePlanCompileKey(
    const QList<NodeBase *> &nodes,
    const QList<MyProject::Connection *> &connections) const
{
    // 两路独立混合，覆盖 compilePlanOrderedNodes 读取的全部输入字段；
    // 参数内核修订号变化（编辑参数/表达式）会让键失效，避免读到旧计划。
    quint64 h1 = 1469598103934665603ULL;
    quint64 h2 = 0x9e3779b97f4a7c15ULL;
    auto feed = [&h1, &h2](quint64 value) {
        h1 ^= value + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2);
        h2 = (h2 ^ (value * 0x100000001b3ULL)) + (h2 << 7) + (h2 >> 3);
        h1 ^= h2 >> 31;
    };
    auto feedString = [&feed](const QString &text) {
        feed(static_cast<quint64>(text.size()));
        for (QChar ch : text)
            feed(static_cast<quint64>(ch.unicode()));
    };
    feedString(flowName());
    feed(static_cast<quint64>(nodes.size()));
    for (NodeBase *node : nodes) {
        if (!node) {
            feed(0);
            continue;
        }
        feed(1);
        feed(reinterpret_cast<quintptr>(node));
        feed(static_cast<quint64>(static_cast<qint64>(node->moduleId())));
        feed(node->isEnabled() ? 1 : 0);
        feedString(node->property("vfpNodeUid").toString());
        feedString(node->property("vfpNodeTypeId").toString());
        feedString(node->name());
        feed(ThreadSafeParams::configurationRevision(node->paramCore()));
        const QMap<int, NodeBase::InputBinding> bindings = node->inputBindings();
        feed(static_cast<quint64>(bindings.size()));
        for (auto it = bindings.cbegin(); it != bindings.cend(); ++it) {
            feed(static_cast<quint64>(static_cast<quint32>(it.key())));
            feed(static_cast<quint64>(static_cast<qint64>(it.value().sourceModuleId)));
            feed(static_cast<quint64>(static_cast<quint32>(it.value().sourcePort)));
        }
    }
    feed(static_cast<quint64>(connections.size()));
    for (MyProject::Connection *connection : connections) {
        if (!connection) {
            feed(2);
            continue;
        }
        feed(3);
        feed(reinterpret_cast<quintptr>(connection));
        feedString(connection->property("vfpEdgeUid").toString());
        NodeBase *from = connection->getSourceNode();
        NodeBase *to = connection->getDestinationNode();
        feed(from ? reinterpret_cast<quintptr>(from) : 0);
        feedString(from ? from->property("vfpNodeUid").toString() : QString());
        feed(to ? reinterpret_cast<quintptr>(to) : 0);
        feedString(to ? to->property("vfpNodeUid").toString() : QString());
        feed(static_cast<quint64>(static_cast<quint32>(connection->getSourcePort())));
        feed(static_cast<quint64>(static_cast<quint32>(connection->getDestinationPort())));
    }
    return PlanCompileKey{h1, h2};
}

void FlowExecutor::rebuildIncomingIndex(const QList<NodeBase *> &liveNodes,
                                       const QList<MyProject::Connection *> &connections)
{
    m_incoming.clear();
    m_outgoing.clear();
    m_nodesByModuleId.clear();
    m_paramReferenceConsumers.clear();
    m_incoming.reserve(connections.size());
    m_outgoing.reserve(connections.size());
    for (NodeBase *n : liveNodes) {
        if (n)
            m_nodesByModuleId.insert(n->moduleId(), n);
    }
    for (MyProject::Connection *conn : connections) {
        if (!conn) {
            continue;
        }
        NodeBase *dst = conn->getDestinationNode();
        if (dst) {
            m_incoming[dst].append(conn);
        }
        NodeBase *src = conn->getSourceNode();
        if (src) {
            m_outgoing[src].append(conn);
        }
    }

    // E3（2026-09-25 收口）：建图即建立归属，不再等"该节点被跑过一轮"。
    // 此前 setOwnerExecutor() 全仓只有 executeNode() 一处调用 ⇒ 从未执行过的节点 ownerExecutor() 恒空，
    // MvsImageSourceNode 的两条 UI 触发路径（applyParams 决定要不要写像素格式、refreshPixelFormatEnabled
    // 决定下拉框启用/置灰）只能回落 FlowExecutor::current()＝"最后启动的那条流程"，
    // 双流程下 A 的相机参数面板会按 B 的运行状态被锁或被放行。
    for (NodeBase *n : liveNodes) {
        if (n) {
            n->setOwnerContext(m_runContext);
            n->setOwnerToken(m_lifetimeToken.lock());   // 残余面：仅子流程节点的执行调用需要（见 NodeBase 注释）
        }
    }
    rebuildParamReferenceIndexLocked(liveNodes);

    // 图结构已变化：清掉指向"已不在当前场景中"的节点缓存条目。
    // 撤销 / 删除节点后，旧指针地址与 moduleId 都可能被新节点复用，残留键会让
    // 新节点被误判为"有缓存 / 输出有效"，把上一代节点的数据喂进算子
    // （表面正常、结果错误——工业平台最坏故障）。
    {
        QSet<NodeBase *> liveSet;
        QSet<int> liveIds;
        for (NodeBase *n : liveNodes) {
            if (!n)
                continue;
            liveSet.insert(n);
            liveIds.insert(n->moduleId());
        }
        for (auto it = m_nodeData.begin(); it != m_nodeData.end();) {
            if (!liveSet.contains(it.key()))
                it = m_nodeData.erase(it);
            else
                ++it;
        }
        for (auto it = m_validOutputs.begin(); it != m_validOutputs.end();) {
            if (!liveSet.contains(it.key()))
                it = m_validOutputs.erase(it);
            else
                ++it;
        }
        for (auto it = m_nodeOutputVars.begin(); it != m_nodeOutputVars.end();) {
            if (!liveIds.contains(it.key()))
                it = m_nodeOutputVars.erase(it);
            else
                ++it;
        }
    }

    // 识别全部循环体节点（供主遍历跳过，统一由 LoopNode 调度执行，P3）
    // 注意：必须以当前场景的节点为准。本函数在拓扑排序前调用，m_cachedSortedNodes
    // 可能仍属于上一个场景（切换场景后），用它做种子会漏识别循环体并可能解引用悬垂指针
    m_loopBodyNodes.clear();
    // S1：循环体识别同样以本次快照的活节点表为准（不再回读场景容器）
    const QList<NodeBase *> &bodySeed = liveNodes;
    for (NodeBase *n : bodySeed) {
        if (LoopNode *ln = qobject_cast<LoopNode *>(n)) {
            for (NodeBase *bn : collectLoopBody(ln)) {
                m_loopBodyNodes.insert(bn);
            }
        }
    }
}

void FlowExecutor::activateDownstream(NodeBase *node)
{
    if (!node)
        return;
    ConditionalNode *cond = qobject_cast<ConditionalNode *>(node);
    const bool isCond = (cond != nullptr);
    const bool condResult = cond ? cond->conditionResult() : false;
    const bool evaluated = cond ? cond->hasEvaluated() : true;

    const auto it = m_outgoing.constFind(node);
    if (it != m_outgoing.cend()) {
        for (MyProject::Connection *conn : *it) {
            if (!conn)
                continue;
            NodeBase *dst = conn->getDestinationNode();
            if (!dst)
                continue;
            if (!isCond) {
                m_activeNodes.insert(dst);
                continue;
            }
            // 条件节点：未执行（从未评估）则不激活任何分支。
            if (!evaluated)
                continue;
            const int srcIdx = conn->getSourcePort();
            if (srcIdx == 1) {            // TRUE 分支
                if (condResult) m_activeNodes.insert(dst);
            } else if (srcIdx == 2) {     // FALSE 分支
                if (!condResult) m_activeNodes.insert(dst);
            } else {                      // 端口 0 直连（兼容旧项目连线）：无条件激活
                m_activeNodes.insert(dst);
            }
        }
    }
    // 文本参数引用不是画布边，但源成功执行后同样要激活引用它的节点。
    // 若消费者已经通过画布边挂在某个条件分支上，则仍由上面的端口选择决定，
    // 不能再因文本引用把未选支路激活；完全独立的结果字段引用则允许。
    const auto referenceIt = m_paramReferenceConsumers.constFind(node);
    if (referenceIt != m_paramReferenceConsumers.cend()) {
        for (NodeBase *consumer : *referenceIt) {
            bool conditionWired = false;
            if (isCond) {
                const auto incoming = m_incoming.constFind(consumer);
                if (incoming != m_incoming.cend()) {
                    for (MyProject::Connection *connection : *incoming) {
                        if (connection && qobject_cast<ConditionalNode *>(
                                connection->getSourceNode())) {
                            conditionWired = true;
                            break;
                        }
                    }
                }
            }
            if (!conditionWired)
                m_activeNodes.insert(consumer);
        }
    }
}

void FlowExecutor::activateLocalRoots(const QList<NodeBase *> &sorted,
                                      const QSet<NodeBase *> &keep,
                                      NodeBase *forcedRoot)
{
    m_activeNodes.clear();
    for (NodeBase *node : sorted) {
        if (!node || !keep.contains(node))
            continue;
        if (node == forcedRoot) {
            m_activeNodes.insert(node);
            continue;
        }
        // 局部集合边界：上游不在本次范围内时，沿用其最近一次有效输出作为输入；
        // 节点仍会经 propagateData 显式读取/清空当前输入，不会跳过执行。
        bool hasKeptUpstream = false;
        const auto incomingIt = m_incoming.constFind(node);
        if (incomingIt != m_incoming.cend()) {
            for (MyProject::Connection *connection : *incomingIt) {
                NodeBase *source = connection ? connection->getSourceNode() : nullptr;
                if (source && keep.contains(source)) {
                    hasKeptUpstream = true;
                    break;
                }
            }
        }
        // 只有文本引用、没有画布连线的节点也必须等待引用源先执行；
        // 若它已经是某条件节点的画布下游，则根判定仍交给条件端口激活，
        // 不能仅因另一条文本引用就把它提前标成无条件根。
        bool hasConditionalVisualUpstream = false;
        const auto incomingForCondition = m_incoming.constFind(node);
        if (incomingForCondition != m_incoming.cend()) {
            for (MyProject::Connection *connection : *incomingForCondition) {
                if (connection && qobject_cast<ConditionalNode *>(
                        connection->getSourceNode())) {
                    hasConditionalVisualUpstream = true;
                    break;
                }
            }
        }
        if (!hasKeptUpstream && !hasConditionalVisualUpstream) {
            for (int sourceModuleId : referencedModuleIds(node)) {
                NodeBase *source = m_nodesByModuleId.value(sourceModuleId, nullptr);
                if (source && source != node && keep.contains(source)) {
                    hasKeptUpstream = true;
                    break;
                }
            }
        }
        if (!hasKeptUpstream)
            m_activeNodes.insert(node);
    }
}

bool FlowExecutor::visit(NodeBase *node, QSet<NodeBase*> &visited, QSet<NodeBase*> &tempMarked, QList<NodeBase*> &sortedNodes)
{
    if (tempMarked.contains(node)) {
        // 检测到环
        return false;
    }
    
    if (visited.contains(node)) {
        return true;
    }
    
    tempMarked.insert(node);
    
    const auto incIt = m_incoming.constFind(node);
    if (incIt != m_incoming.cend()) {
        for (MyProject::Connection *conn : *incIt) {
            NodeBase *sourceNode = conn ? conn->getSourceNode() : nullptr;
            if (!sourceNode) {
                continue;
            }
            if (!visit(sourceNode, visited, tempMarked, sortedNodes)) {
                return false;
            }
        }
    }

    // B2：逻辑输入槽的订阅也是拓扑依赖。订阅源必须先于本节点执行，
    // 否则本轮拿到的是上一轮的输出（表现为"偶尔对、偶尔错"的时序故障）。
    const QMap<int, NodeBase::InputBinding> bindings = node->inputBindings();
    for (const auto &binding : bindings) {
        NodeBase *sourceNode = m_nodesByModuleId.value(binding.sourceModuleId, nullptr);
        if (sourceNode && sourceNode != node) {
            if (!visit(sourceNode, visited, tempMarked, sortedNodes)) {
                return false;
            }
        }
    }
    // 文本参数引用同样决定本轮读取的先后顺序。它不是数据连线，
    // 因此只参与依赖排序，不进入 propagateData 的端口传播。
    for (int sourceModuleId : referencedModuleIds(node)) {
        NodeBase *sourceNode = m_nodesByModuleId.value(sourceModuleId, nullptr);
        if (sourceNode && sourceNode != node
            && !visit(sourceNode, visited, tempMarked, sortedNodes)) {
            return false;
        }
    }

    tempMarked.remove(node);
    visited.insert(node);
    sortedNodes.append(node);
    
    return true;
}

namespace {

/// E1：参数引用表达式的还原器，**析构即还原**。
/// 原实现把还原循环写在 `try/catch` 之后，只有两条退出路径能走到它（正常返回、`const std::exception &`）；
/// 其余任何逃出 `try` 的异常都会把整段还原跳过，参数从此永久停在解析出的常量上——存盘即把引用存成常量。
/// `restore()` 可显式提前调用（信号必须看到已还原的表达式），之后析构时列表已空，不会重复写。
class ParamRefRestorer
{
public:
    ParamRefRestorer(NodeBase *node, QList<QPair<QString, QVariant>> *backups)
        : m_core(node ? node->paramCore() : nullptr), m_backups(backups)
    {
    }
    ParamRefRestorer(const ParamRefRestorer &) = delete;
    ParamRefRestorer &operator=(const ParamRefRestorer &) = delete;

    void restore()
    {
        if (!m_core || !m_backups) {
            return;
        }
        // 只还原当前线程的执行视图；正式参数表从未被解析值覆盖，不能在这里
        // 用旧表达式覆盖界面线程刚写入的新配置。
        for (const auto &b : *m_backups) {
            ThreadSafeParams::restoreExecutionValue(m_core, b.first, b.second);
        }
        m_backups->clear();
    }

    ~ParamRefRestorer() { restore(); }

private:
    std::shared_ptr<ThreadSafeParams::Core> m_core;
    QList<QPair<QString, QVariant>> *m_backups;
};

} // namespace

void FlowExecutor::beginRoundParameterSnapshot(const QList<NodeBase *> &nodes)
{
    // 叶子锁：worker 轮首、GUI 局部执行与 invalidateDownstreamOf 三条路径都写这里，
    // 原注释"仅执行线程访问"已不成立；不加锁时 QHash 并发写会破坏容器（审核 R1）。
    QMutexLocker locker(&m_roundParamMutex);
    m_roundParamSnapshots.clear();
    m_roundParamSnapshots.reserve(nodes.size());
    for (NodeBase *node : nodes) {
        if (!node)
            continue;
        const auto core = node->paramCore();
        if (!core)
            continue;
        m_roundParamSnapshots.insert(core.get(), ThreadSafeParams::snapshotFormal(core));
    }
}

quint64 FlowExecutor::freezeConfigurationVersion(const QList<NodeBase *> &nodes)
{
    // 热路径只混合模块号与参数内核修订号，不做 JSON/描述表序列化。
    // 这是进程内轮次版本，不是跨进程持久指纹；计划图仍使用独立 graphDigest。
    quint64 version = 1469598103934665603ULL;   // FNV-1a offset basis
    for (NodeBase *node : nodes) {
        if (!node)
            continue;
        const auto core = node->paramCore();
        const quint64 revision = ThreadSafeParams::configurationRevision(core);
        quint64 item = (static_cast<quint64>(static_cast<quint32>(node->moduleId())) << 32)
            ^ (revision & 0x7fffffffULL)
            ^ (node->isEnabled() ? 0x80000000ULL : 0ULL);
        // splitmix64 finalizer：避免 moduleId/revision 的规律位直接线性叠加。
        item += 0x9e3779b97f4a7c15ULL;
        item = (item ^ (item >> 30)) * 0xbf58476d1ce4e5b9ULL;
        item = (item ^ (item >> 27)) * 0x94d049bb133111ebULL;
        item ^= item >> 31;
        version ^= item + 0x9e3779b97f4a7c15ULL + (version << 6) + (version >> 2);
    }
    m_roundConfigurationVersion = version;
    m_lastRoundConfigurationVersion.store(version, std::memory_order_release);
    return version;
}

void FlowExecutor::executeNode(NodeBase *node, bool isLastNode, bool planBackend,
                               bool persistResult)
{
    if (!node) {
        return;
    }

    // 从输入传播到输出变量/缓存收集结束，禁止 GUI 预览或同步执行插入同一节点。
    // NodeBase::execute() 内的递归锁与本锁配套；函数所有正常/异常出口均由 RAII 释放。
    QMutexLocker nodeExecutionLocker(&node->executionMutex());
    m_dispatchedNodes.insert(node);
    node->beginExecutionActivity();
    const auto nodeActivityGuard = qScopeGuard([node] { node->endExecutionActivity(); });

    // 多流程隔离：把所属执行器的运行上下文块交给节点，供其查询运行状态（E3，P2c 期：节点持块不持执行器）
    node->setOwnerContext(m_runContext);
    node->setOwnerToken(m_lifetimeToken.lock());   // 残余面：仅子流程节点的执行调用需要（见 NodeBase 注释）

    // 每次 executeNode 调用复位两个节点级标志（P3-1/P3-2）：中止不落 OK 行、异常不重复落库
    m_lastNodeAborted = false;
    m_nodeRecordWritten = false;
    node->setRunAborted(false);   // 第三态复位（2026-10-28 P3-14）
    node->resetRoundState();     // 轮首统一复位（P0 状态位契约，与轮首遍历双保险）

    bool success = false;
    QElapsedTimer nodeTimer;
    nodeTimer.start();
    const bool profiling = m_phaseProfiling.load(std::memory_order_relaxed);
    qint64 propagateNs = 0;
    qint64 resolveNs = 0;
    qint64 executeNs = 0;
    QElapsedTimer phaseTimer;
    // OP-070 第七段「队列/UI 事件」：对外广播（信号投递）在 worker 侧的耗时。
    // 只在分段画像开启时计时；直连槽的槽内耗时也计入（emit 同步调用槽），
    // 队列连接只计投递。消费者线程处理事件的耗时不在本段（worker 不可观测）。
    QElapsedTimer emitTimer;
    // OP-070 消费者侧：UI 画像开启时，在 emit 前记下单调时间戳供消费者槽入口配对；
    // 仅登记有 UI 消费者计时的种类。计时在 queue_ui 窗口之外，避免画像自身污染该段读数。
    const bool uiProfiling = UiEventProfiler::isEnabled();
    const auto timedEmit = [&](const char *kind, auto &&fn) {
        if (uiProfiling)
            UiEventProfiler::noteEmit(this, kind);
        if (!profiling) {
            fn();
            return;
        }
        emitTimer.start();
        fn();
        m_queueUiNs += emitTimer.nsecsElapsed();
    };


    // OP-033：进入节点时冻结正式参数。当前线程后续读取 m_params/getParam 都使用这份
    // 执行视图；界面线程在节点执行期间修改正式表，不会改变本节点本轮行为，也不会被
    // 执行器的表达式解析/结果写回覆盖。作用域覆盖内联子流程，退出即移除线程局部视图。
    const std::shared_ptr<ThreadSafeParams::Core> paramCore = node->paramCore();
    QMap<QString, QVariant> formalParams;
    bool haveRoundSnapshot = false;
    {
        QMutexLocker snapLock(&m_roundParamMutex);
        const auto roundIt = m_roundParamSnapshots.constFind(paramCore.get());
        if (roundIt != m_roundParamSnapshots.cend()) {
            formalParams = roundIt.value();
            haveRoundSnapshot = true;
        }
    }
    if (!haveRoundSnapshot && paramCore) {
        // 单独执行/测试直调 executeNode 的路径：退化为进入节点时冻结。
        formalParams = ThreadSafeParams::snapshotFormal(paramCore);
    }
    ThreadSafeParams::ExecutionViewScope paramView(paramCore, formalParams);

    // 参数引用解析备份只记录“执行视图中被替换的键”。不再写节点的正式参数表；
    // restore() 在对外广播前恢复视图原文，满足旧 E1 的信号时序契约。
    QList<QPair<QString, QVariant>> paramRefBackups;
    ParamRefRestorer paramRefs(node, &paramRefBackups);

    try {
        // 执行当前选中的算子
        // 先传播数据，确保输入数据正确设置
        if (profiling) phaseTimer.start();
        propagateData(node);
        if (profiling) propagateNs = phaseTimer.nsecsElapsed();

        // 参数订阅：__sub__目标键 的原文保留在正式表，每轮从全局/上游输出重新求值，
        // 只覆盖本轮执行视图。原先 MainWindow 在启动前直接 setParam(target,value)，
        // 会把目标键里的表达式永久覆盖成常量，且连续运行/外部触发不经过该入口。
        const QMap<QString, QVariant> formalView = formalParams;
        for (auto it = formalView.cbegin(); it != formalView.cend(); ++it) {
            static const QString subscriptionPrefix = QStringLiteral("__sub__");
            if (!it.key().startsWith(subscriptionPrefix))
                continue;
            const QString targetKey = it.key().mid(subscriptionPrefix.size());
            const QString expression = it.value().toString().trimmed();
            if (targetKey.isEmpty() || expression.isEmpty())
                continue;
            QString reference = expression;
            if (reference.startsWith(QLatin1Char('{')) && reference.endsWith(QLatin1Char('}')))
                reference = reference.mid(1, reference.size() - 2).trimmed();
            QVariant subscribed;
            if (reference.startsWith(QStringLiteral("global."))) {
                auto *globals = GlobalVariableManager::instance();
                const QString name = reference.mid(7).trimmed();
                if (globals && globals->variableExists(name))
                    subscribed = globals->getVariable(name);
            } else if (reference.contains(QLatin1Char('.'))) {
                bool ok = false;
                const int sourceId = reference.section(QLatin1Char('.'), 0, 0).toInt(&ok);
                const QString valueKey = reference.section(QLatin1Char('.'), 1);
                if (ok) {
                    QMutexLocker cacheLock(&m_graphCacheMutex);
                    // m_nodeOutputVars 跨轮保留：只有本轮实际执行过的模块才算“本轮值”。
                    // 未执行（下游/未激活）时不得回退上一轮缓存，宁可显式报缺值。
                    // m_roundModuleVars 每轮清空、每个执行过的模块都会落键（含失败轮空表），
                    // 但失败/跳过时 m_nodeOutputVars 已被清空，因此这里仍需经它读实际值。
                    if (m_roundModuleVars.contains(sourceId))
                        subscribed = m_nodeOutputVars.value(sourceId).value(valueKey);
                }
            } else {
                auto *globals = GlobalVariableManager::instance();
                if (globals && globals->variableExists(reference))
                    subscribed = globals->getVariable(reference);
            }
            if (!subscribed.isValid() || subscribed.isNull()) {
                // 订阅源缺失是配置/数据错误，不能悄悄沿用上一轮值或由类型转换变成 0。
                m_lastNodeAborted = false;
                success = false;
                m_roundHadFailure = true;
                node->setParam(QStringLiteral("lastError"),
                               QStringLiteral("参数订阅 %1 的来源无效或本轮尚无值：%2")
                                   .arg(targetKey, expression));
                timedEmit(UiEventKinds::ExecutionError, [&] {
                    emit executionError(QStringLiteral("节点 %1 的参数订阅无法解析：%2")
                                            .arg(node->fullName(), expression),
                                        controlSignalSession());
                });
                paramRefs.restore();
                clearNodeCachesOnException(node);
                timedEmit(UiEventKinds::NodeExecuted, [&] {
                    emit nodeExecuted(QPointer<NodeBase>(node), false,
                                      m_executionGeneration.load(std::memory_order_acquire));
                });
                m_lastNodeSuccess = false;
                return;
            }
            const ParamSpec *targetSpec = nullptr;
            const NodeDescriptor descriptor = node->descriptor();
            for (const ParamSpec &spec : descriptor.params) {
                if (spec.name == targetKey) {
                    targetSpec = &spec;
                    break;
                }
            }
            if (targetSpec)
                subscribed = normalizeParamValue(*targetSpec, subscribed);
            if (!subscribed.isValid() || subscribed.isNull()) {
                m_roundHadFailure = true;
                node->setParam(QStringLiteral("lastError"),
                               QStringLiteral("参数订阅 %1 的值不符合参数类型/范围：%2")
                                   .arg(targetKey, expression));
                timedEmit(UiEventKinds::ExecutionError, [&] {
                    emit executionError(QStringLiteral("节点 %1 的参数订阅值无效：%2")
                                            .arg(node->fullName(), expression),
                                        controlSignalSession());
                });
                paramRefs.restore();
                clearNodeCachesOnException(node);
                timedEmit(UiEventKinds::NodeExecuted, [&] {
                    emit nodeExecuted(QPointer<NodeBase>(node), false,
                                      m_executionGeneration.load(std::memory_order_acquire));
                });
                m_lastNodeSuccess = false;
                return;
            }
            if (!std::any_of(paramRefBackups.cbegin(), paramRefBackups.cend(),
                             [&targetKey](const auto &backup) {
                                 return backup.first == targetKey;
                             })) {
                paramRefBackups.append(qMakePair(targetKey, node->getParam(targetKey)));
            }
            ThreadSafeParams::setExecutionValue(paramCore, targetKey, subscribed);
        }

        // 在替换成空串之前验证引用源与本轮值；缺失引用是配置/数据错误，
        // 不能让字符串节点把空文本当成合法结果，也不能回退到上一轮输出。
        if (!validateParamReferencesForExecution(node)) {
            m_roundHadFailure = true;
            paramRefs.restore();
            clearNodeCachesOnException(node);
            timedEmit(UiEventKinds::NodeExecuted, [&] {
                emit nodeExecuted(QPointer<NodeBase>(node), false,
                                  m_executionGeneration.load(std::memory_order_acquire));
            });
            m_lastNodeSuccess = false;
            return;
        }

        // 参数引用解析：{模块号.参数名} 引用前级输出（对标 VisionMaster 参数引用）
        if (profiling) phaseTimer.restart();
        const QList<QString> paramKeys = node->getAllParamNames();
        for (const QString &k : paramKeys) {
            if (k.startsWith(QStringLiteral("__sub__")) || isNodeReasonKey(k))
                continue;
            QVariant v = node->getParam(k);
            if (v.typeId() == QMetaType::QString) {
                const QString s = v.toString();
                if (s.contains(QLatin1Char('{')) && s.contains(QLatin1Char('}'))) {
                    if (!std::any_of(paramRefBackups.cbegin(), paramRefBackups.cend(),
                                     [&k](const auto &backup) { return backup.first == k; })) {
                        paramRefBackups.append(qMakePair(k, node->getParam(k)));
                    }
                    ThreadSafeParams::setExecutionValue(paramCore, k, resolveParamRefs(s));
                }
            }
        }
        if (profiling) resolveNs = phaseTimer.nsecsElapsed();

        // 执行前统一清空输出端口：保证本轮下游可见的数据只可能由本轮产生。
        // 否则“无输入/空结果”分支未清输出的节点（如 DelayNode 无输入时直接返回）
        // 会把上一轮输出继续挂在端口上，被当作本轮结果写入缓存（P1）
        //
        // 【待办·增量执行复用】原计划在此处加入"命中 NodeBase::reusesCachedOutput() ∧ 输出仍有效
        // 则跳过 node->execute()"的分支（跳过时端口上保留上一次的输出，后续传播/缓存照常）。
        // 首次实现后回归用例显示复用未生效（readerA 仍被重跑），但同一对象在用例内直接调用
        // reusesCachedOutput() 却返回 true，两者矛盾且未能定位，故先回退该分支，
        // 避免留下"看起来在优化、实际没生效"的代码。NodeBase/ImageReadNode 上的契约声明保留备查。
        // B1：按"逻辑输出"清（含被折叠进唯一端口的子输出），否则上一轮结果会从
        // getOutputData(1..N) 漏给老读取者/叠加层。计划后端的禁用节点例外：0 号输入透传。
        const bool planPassThroughDisabled =
            planBackend && !node->isEnabled()
            && !node->outputPorts().isEmpty();
        for (int p = 0; p < node->logicalOutputPortCount(); ++p) {
            if (planPassThroughDisabled && p == 0)
                node->setOutputData(0, node->getInputData(0));
            else
                node->setOutputData(p, QSharedPointer<DataObject>());
        }

        // 节点即将执行（2026-11-12）：给需要确定性时机的订阅方一个「开始前」钩子。
        // 只传指针；参数此刻仍是本轮解析值，订阅方不应读参数（见头文件声明）。
        // 放在 execute() 之前而非 executeNode() 入口，是为了保证参数解析、输出清空
        // 都已完成，订阅方看到的就是「马上要跑这个节点」。
        timedEmit(UiEventKinds::NodeExecutionStarted, [&] { emit nodeExecutionStarted(QPointer<NodeBase>(node)); });

        if (profiling) phaseTimer.restart();
        success = node->execute();
        if (isHaltedExecutionState(m_runContext->state())
            && (m_userStopRequested.load(std::memory_order_relaxed)
                || m_abandoned.load(std::memory_order_acquire))) {
            // 只有“用户停止/abandoned”才是中止。节点真失败时 stopOnFailure 也会把状态置为
            // Stopped；若仅凭 halted 就清输出，会把失败节点的 NG 结果和汇总一起抹掉。
            // abandoned 没有用户停止位，但 m_abandoned 同样属于不可恢复中止。
            m_lastNodeAborted = true;
            m_roundAborted = true;
            node->setRunAborted(true);
            for (int p = 0; p < node->logicalOutputPortCount(); ++p)
                node->setOutputData(p, QSharedPointer<DataObject>());
            // 本轮实际执行的模块表也必须同步移除中止节点：否则轮末 RoundResult 仍会带上
            // 已清空的输出键，自动通信可能把取消前的旧值当作本轮结果发送。
            QMutexLocker cacheLock(&m_graphCacheMutex);
            m_nodeData[node].clear();
            m_nodeOutputVars[node->moduleId()].clear();
            m_roundModuleVars.remove(node->moduleId());
            m_validOutputs.remove(node);
        }
        if (profiling) executeNs = phaseTimer.nsecsElapsed();
        if (profiling) {
            recordPhaseSample(QStringLiteral("propagate"), propagateNs / 1000);
            recordPhaseSample(QStringLiteral("param_resolve"), resolveNs / 1000);
            recordPhaseSample(QStringLiteral("node_execute"), executeNs / 1000);
            phaseTimer.restart();   // 输出变量/端口缓存收集
        }

        // 「本轮结果可用」：成功，或判 NG 但结果有效（结果判断类算子）。
        // 后者同样要把本轮端口数据刷进缓存/变量/主图，否则下游 propagateData 缓存优先、
        // {模块号.参数名} 引用都会拿到上一轮旧值（P0：判 NG 轮读陈旧数据）。
        const bool resultUsable = !m_lastNodeAborted && (success || node->isResultNg());

        // 收集输出变量（供后级 {模块号.参数名} 引用）
        if (resultUsable) {
            collectNodeOutputVars(node);
        }

        // 为输出数据设置来源信息（仅成功节点写入缓存；失败或本轮无输出时清除缓存，避免下游误用上一轮结果，P2）
        // 顺带把端口 0 的输出指针留在 nodeOut0：后面的数据库记录、全局变量写入与预览推送都要用
        // 同一份，不必各自再 getOutputData(0) 一次（每次都加锁 + 拷贝 QSharedPointer）。
        ConstDataObjectPtr nodeOut0;
        if (resultUsable) {
            // S1 Stage 1（修整）：**临界区内不调用外部代码**——getOutputData()/fullName()
            // 会触及节点 / 数据对象（可能还有场景）的其它锁。
            // （原担心的"GUI 侧 onSceneNodeRemoved 取同一把锁 → 成环"已在 Stage 1b 第 2 步消除：
            //   该槽改为 GUI 只登记、不取图锁；本条纪律仍保留——环没了，纪律仍然是好习惯。）
            // WS-21：来源信息已在发布点（NodeBase::setOutputData）写好，这里只收只读句柄入缓存，
            // 不再对已发布对象调 setSourceInfo（发布后只读）。
            for (int i = 0; i < node->outputPorts().size(); i++) {
                ConstDataObjectPtr outputData = node->getOutputData(i);
                if (outputData) {
                    {
                        QMutexLocker cacheLock(&m_graphCacheMutex);
                        m_nodeData[node][i] = outputData;
                    }
                    if (i == 0) {
                        nodeOut0 = outputData;
                    }
                } else {
                    // 本轮该端口无输出：移除上一轮残留，否则下游会读到旧数据
                    QMutexLocker cacheLock(&m_graphCacheMutex);
                    m_nodeData[node].remove(i);
                }
            }
            {
                // 标记"输出有效"：供局部执行的可复用判定（见 reusesCachedOutput）。
                // 中止不是成功（2026-10-25 复核 P3-2）：被用户中止的调用点输出为空，
                // 不得标"可复用/有效"——否则局部执行的复用判定会把它当成有结果。
                // （画布颜色仍走 nodeExecuted(true)：节点态只有 成功/失败 两色，第三态
                //   需要动结果面板与图元的配色契约，登记为已知项 P3-14。）
                QMutexLocker cacheLock(&m_graphCacheMutex);
                if (m_lastNodeAborted)
                    m_validOutputs.remove(node);
                else
                    m_validOutputs[node] = true;
            }
        } else {
            // 判 NG 但结果有效（结果判断类算子）：保留输出端口与缓存，
            // 让画布/结果面板显示红色结果；异常或执行失败仍按原逻辑清空。
            if (!node->isResultNg()) {
                for (int p = 0; p < node->outputPorts().size(); ++p)
                    node->setOutputData(p, QSharedPointer<DataObject>());
                {
                    // S1 Stage 1：失败/本轮无输出同样要清缓存（避免下游误用上一轮结果），同样入锁
                    //
                    // E2（2026-09-25 收口）：清空的同一处必须撤销 m_validOutputs。不变量（本轮起由
                    // IntegrationTest::testSkippedAndFailedNodesLoseReusableMark 钉住）：
                    // **凡整体清空某节点的输出端口 / 其 m_nodeData 条目，且本轮不再重跑该节点 ⇒ 同步撤销该位**。
                    // 今天无人读它（增量复用分支已回退，见 executeNode 内【待办·增量执行复用】那段注释），故属**潜伏**；
                    // 复用一恢复，陈旧"已有效"位就会让汇合节点原样读回上一件产品的数据。
                    QMutexLocker cacheLock(&m_graphCacheMutex);
                    m_nodeData[node].clear();
                    m_nodeOutputVars[node->moduleId()].clear();
                    m_validOutputs.remove(node);
                }
            }
        }

        // 计算节点执行耗时
        qint64 nodeElapsed = nodeTimer.elapsed();
        if (profiling)
            recordPhaseSample(QStringLiteral("output_collect"), phaseTimer.nsecsElapsed() / 1000);

        // 运行期统计：累计节点执行次数 / 失败次数 / 耗时
        {
            QMutexLocker statsLocker(&m_statsMutex);
            // 中止不是节点质量失败：不得把停止瞬间的在途节点计入 failures，
            // 否则长稳停止后会出现“失败轮次=0、某节点 failures=1”的假红。
            m_stats.onNodeExecuted(node->fullName(), success || m_lastNodeAborted, nodeElapsed);
        }
        // 节点返回后若已停止/放弃，主循环和循环/子流程边界会立即退出；不能再把本次
        // 取消误记成“节点失败”并额外发 executionError，否则 abandoned 后会多一条普通错误。
        if (!success && !m_lastNodeAborted) {
            m_roundHadFailure = true;
        }

        // E1 残留①（2026-09-25 收口）：还原必须**先于任何对外广播**。
        // 下面这五条 emit（nodeExecuted / nodeExecutionTime / nodeOutputsUpdated / imageAvailable /
        // imageReady）原先全部落在"参数仍是本轮解析值"的窗口里，而它们是直连槽（各界面面板、
        // 结果表、以及任何在槽里存盘/快照的代码）读节点参数的时刻——窗口内取到的就是常量。
        // 现在显式还原放在第一条 emit 之前；ParamRefRestorer 的析构继续兜"在这一点之前抛异常"的路径。
        paramRefs.restore();

        // 发出nodeExecuted信号，通知UI更新
        timedEmit(UiEventKinds::NodeExecuted, [&] {
            emit nodeExecuted(QPointer<NodeBase>(node), success || m_lastNodeAborted,
                              m_executionGeneration.load(std::memory_order_acquire));
        });

        // 发出节点执行耗时信号
        timedEmit(UiEventKinds::NodeExecutionTime, [&] {
            emit nodeExecutionTime(node->name(), static_cast<int>(node->type()),
                                   node->moduleId(), nodeElapsed);
        });

        // 输出变量快照 → 结果数据表（成功时带本轮各输出项；失败时带算子本轮写下的「原因」字段）
        {
            const bool varsSuccess = success && !m_lastNodeAborted;
            // 判 NG 但结果有效的节点（如 Blob 超差）仍发布本轮结果字段，允许下游引用；
            // 真正执行失败/异常/中止的节点只发布原因，不能作为参数引用源。
            const bool referenceableRoundResult = !m_lastNodeAborted
                && (varsSuccess || node->isResultNg());
            QVariantMap vars;
            if (varsSuccess) {
                // resetState/局部执行清理会在 GUI 线程清空同一 QHash；写侧虽已持锁，
                // 这里的拷贝也必须持同一把锁，不能只在 collectNodeOutputVars 写入时保护。
                QHash<QString, QVariant> collected;
                {
                    QMutexLocker cacheLock(&m_graphCacheMutex);
                    collected = m_nodeOutputVars.value(node->moduleId());
                }
                for (auto it = collected.cbegin(); it != collected.cend(); ++it)
                    vars.insert(it.key(), it.value());
                // 框架级公共结果：耗时 + 矩形 ROI 检测区域（算子无需逐个重复计时/回写）
                injectCommonResultVars(node, node->lastElapsedMs(), &vars);
            } else {
                // U-18：判红轮把算子本轮写下的原因一起推出；只认口径键（include/NodeResultFields.h），
                // 配置项与内部状态位不得冒充原因。现读节点而不读 m_nodeOutputVars：
                // 上面失败分支已清空该表，读它只会拿到空。
                const QList<QString> names = node->getAllParamNames();
                // 判 NG 但结果有效：结果字段也一并推出（只推 spec 声明的键，配置参数不混入），
                // 面板按「模块结果」口径渲染红色结果；异常/执行失败仍只推原因。
                if (node->isResultNg()) {
                    const QVector<NodeResultField> spec = node->resultDisplayFields();
                    for (const NodeResultField &field : spec) {
                        const QVariant v = node->getParam(field.key);
                        if (v.isValid() && !v.isNull())
                            vars.insert(field.key, v);
                    }
                    // 判 NG 但结果有效：公共结果字段也补上（红色结果里仍能看到耗时/检测区域）
                    injectCommonResultVars(node, node->lastElapsedMs(), &vars);
                }
                for (const QString &k : names) {
                    if (!isNodeReasonKey(k))
                        continue;
                    const QVariant v = node->getParam(k);
                    // 本轮没人写原因（基类守卫那几条不写）⇒ 不推，面板保留占位
                    if (v.toString().isEmpty())
                        continue;
                    vars.insert(k, v);
                }
            }
            {
                QMutexLocker cacheLock(&m_graphCacheMutex);
                m_roundModuleVars.insert(node->moduleId(), vars);
                if (referenceableRoundResult)
                    m_roundReferenceableModules.insert(node->moduleId());
                else
                    m_roundReferenceableModules.remove(node->moduleId());
            }
            timedEmit(UiEventKinds::NodeOutputsUpdated, [&] {
                emit nodeOutputsUpdated(QPointer<NodeBase>(node), varsSuccess, nodeElapsed, vars,
                                        m_executionGeneration.load(std::memory_order_acquire));
            });
        }

        // Phase 4: 保存检测结果到数据库
        // 中止不是成功（2026-10-25 复核 P3-1）：子流程中止返回的调用点不落 OK 行——
        // 输出为空、整轮也不出汇总，节点级通过率若把它算成成功，报表上会多出绿的假成功。
        // 中止时也要把"处置已决定"记上（2026-10-25 复核 P3-1 残留）：否则此后若再抛异常，
        // 异常出口会以为"还没落库"而补一条 NG 行——同轮同节点凭空多一条失败记录。
        if (m_lastNodeAborted)
            m_nodeRecordWritten = true;
        if (persistResult && !m_lastNodeAborted
            && !AppDatabase::instance()->databasePath().isEmpty()) {
            // \u6570\u636E\u5E93\u5DF2\u521D\u59CB\u5316
            // 报表「流程」列必须是可读且跨会话稳定的流程名：此前写的是场景指针的十进制数字
            // （reinterpret_cast<quintptr>(m_scene)），报表里显示内存地址且每次运行都不同。
            const QString flowName = this->flowName().isEmpty() ? QStringLiteral("(未命名流程)") : this->flowName();
            const QString lastError = node->getParam(QStringLiteral("lastError")).toString();
            // 判 NG 但结果有效时也有本轮输出，成功仍记 OK；失败优先写 lastError，避免「值」列空白。
            const QString resultVal = vfp::domain::composeNodeInspectionValue(
                success, static_cast<bool>(nodeOut0), lastError);
            // 不在这里直接落库：按轮缓冲，轮末用**单个事务**批量提交（见 run() 中的轮末刷新）。
            // 连续模式下"每节点一次自动提交"是主要固定开销（40 节点 = 40 次提交/轮）。
            // RecordNode 成功时已即时写库，这里不再追加通用行，否则一次执行落两行。
            // 若即时写入失败，则接管其原始记录到轮末批次；未进入 run() 的失败仍补通用 NG 行。
            if (RecordNode *recordNode = qobject_cast<RecordNode *>(node)) {
                if (recordNode->directWriteStatus() == RecordNode::DirectWriteStatus::Written) {
                    m_nodeRecordWritten = true;   // 已确认由节点自身写入，不追加重复通用行
                } else if (recordNode->directWriteStatus()
                           == RecordNode::DirectWriteStatus::Failed) {
                    // 即时写库失败：原始记录转入唯一轮末批次，复用重试与 JSONL 兜底。
                    // 沿用节点生成的 recordId；若首次请求其实已提交，严格唯一约束会让重试失败，
                    // 随后进入 JSONL 兜底与幂等重放，不会产生重复行。
                    const QList<InspectionRecord> failedRecords =
                        recordNode->failedDirectWriteRecords();
                    for (const InspectionRecord &record : failedRecords)
                        appendPendingResult(record);
                    m_nodeRecordWritten = true;   // 已接管到 pending；异常出口不得再补通用 NG 行
                    if (!success) {
                        enqueueAlarm(node->fullName(), QStringLiteral("Error"),
                            QStringLiteral("\u68C0\u6D4B\u8BB0\u5F55\u5199\u5165\u5931\u8D25: %1")
                                .arg(node->name()));
                    }
                } else {
                    // 未进入 run()（例如必填输入缺失）：没有发生即时写入，按普通失败补通用 NG 行。
                    appendPendingResult(InspectionRecord{
                        0, flowName, node->fullName(), success, resultVal, QDateTime(),
                        QUuid::createUuid().toString(QUuid::WithoutBraces)});
                    m_nodeRecordWritten = true;
                    if (!success) {
                        enqueueAlarm(node->fullName(), QStringLiteral("Error"),
                            vfp::domain::composeNodeFailureAlarm(node->name(), lastError, false));
                    }
                }
            } else {
                // WS-06：输出图像节点本轮实际写入/入队的图片路径随记录落库，便于从不良记录直接找图。
                QString imagePath;
                if (OutputImageNode *outputNode = qobject_cast<OutputImageNode *>(node))
                    imagePath = outputNode->lastSavedImagePath();
                appendPendingResult(InspectionRecord{ 0, flowName, node->fullName(), success,
                                                      resultVal, QDateTime(),
                                                      QUuid::createUuid().toString(QUuid::WithoutBraces),
                                                      QString(), 0, imagePath });
                m_nodeRecordWritten = true;   // 已落库：异常出口据此不重复落库（P3-2）
                if (!success) {
                    enqueueAlarm(node->fullName(), QStringLiteral("Error"),
                        vfp::domain::composeNodeFailureAlarm(node->name(), lastError, false));
                }
            }
        }

        // 运行界面推送：任意节点有图像输出即通知（按节点名查表）。
        // 判 NG 但结果有效时也要推本轮图像，让运行界面看到红色结果那一帧（P0）。
        if (resultUsable) {
            if (nodeOut0) {
                ImageFrame img = nodeOut0->getImage();
                if (img.IsInitialized()) {
                    timedEmit(UiEventKinds::ImageAvailable, [&] {
                        emit imageAvailable(QPointer<NodeBase>(node), img,
                                            m_executionGeneration.load(std::memory_order_acquire));
                    });
                }
            }

            // 全局变量输出链路：节点勾选"保存到全局变量 xxx"后，
            // 把输出端口 0 的值写入全局变量（运行界面数值/状态灯绑定全局变量即反映真实结果）
            {
                auto *gvm = GlobalVariableManager::instance();
                const QList<QString> paramKeys = node->getAllParamNames();
                for (const QString &key : paramKeys) {
                    if (key.startsWith(QStringLiteral("globalVarOutput_"))
                        && node->getParam(key).toBool()) {
                        const QString varName = key.mid(QStringLiteral("globalVarOutput_").size());
                        const ConstDataObjectPtr &out = nodeOut0;
                        if (out) {
                            switch (out->getType()) {
                            case DataObject::DataType::Number:
                                gvm->setVariable(varName, out->getData().toDouble());
                                break;
                            case DataObject::DataType::String:
                                gvm->setVariable(varName, out->getData().toString());
                                break;
                            case DataObject::DataType::Bool:
                                gvm->setVariable(varName, out->getData().toBool());
                                break;
                            case DataObject::DataType::Measure: {
                                // 无效测量不得导出成 0（2026-10-25 复核 P3）：显示层会跳过
                                // 无效结果，而这里直接取 .value——测不到时下游公式拿到 0，
                                // 与"测到 0"无从分辨。导出 NaN，至少 isfinite/比较能识破。
                                const auto mr = out->getMeasureResult();
                                gvm->setVariable(varName, mr.valid
                                     ? mr.value
                                     : std::numeric_limits<double>::quiet_NaN());
                                break;
                            }
                            default:
                                gvm->setVariable(varName, out->getData().toString());
                                break;
                            }
                        }
                    }
                }
            }
        }

        // 仅拓扑末端节点发出 imageReady，避免整链重复刷新预览（与其它节点仍可经 nodeExecuted 更新状态）
        if (resultUsable && isLastNode) {
            if (nodeOut0) {
                ImageFrame image = nodeOut0->getImage();
                if (image.IsInitialized()) {
                    timedEmit(UiEventKinds::ImageReady, [&] {
                        emit imageReady(QPointer<NodeBase>(node), image,
                                        m_executionGeneration.load(std::memory_order_acquire));
                    });
                }
            }
        }
    } catch (const std::exception &e) {
        paramRefs.restore();   // 幂等：正常路径已在第一条 emit 前还原，这里兜"还原之前抛出"的路径
        success = false;        // 见函数尾注释：异常一律按失败收口，不再被 m_lastNodeSuccess 覆盖回 true
        clearNodeCachesOnException(node);   // P2-5：异常出口与正常失败路径同一套收口
        timedEmit(UiEventKinds::ExecutionError, [&] {
            emit executionError(tr("Error executing node %1: %2").arg(node->name()).arg(e.what()),
                                controlSignalSession());
        });
        timedEmit(UiEventKinds::NodeExecuted, [&] {
            emit nodeExecuted(QPointer<NodeBase>(node), false,
                              m_executionGeneration.load(std::memory_order_acquire));
        });
    } catch (...) {
        // E1 残留②：这个 `try` 原来只捕 `const std::exception &`。逃出它的异常会一路离开 executeNode
        // （run() 里没有 catch ⇒ std::terminate），而参数就永久停在解析出的常量上。
        // 触发点不止算子本身：NodeBase::execute() 已经吞掉 process() 的所有异常，真正能逃到这里的是
        // propagateData / 缓存写入 / 落库 / 全局变量，以及**直连槽**——emit 就在这个 try 内。
        paramRefs.restore();
        success = false;
        clearNodeCachesOnException(node);   // P2-5：同上
        timedEmit(UiEventKinds::ExecutionError, [&] {
            emit executionError(tr("算子 %1 执行期间抛出非标准异常（类型未知），本轮按失败处理").arg(node->name()),
                                controlSignalSession());
        });
        timedEmit(UiEventKinds::NodeExecuted, [&] {
            emit nodeExecuted(QPointer<NodeBase>(node), false,
                              m_executionGeneration.load(std::memory_order_acquire));
        });
    }

    // 异常路径已在上面把 success 置假 ⇒ 失败一定拦停（旧写法在 handler 里写 m_lastNodeSuccess=false，
    // 却被这一行的 `success`（异常前可能已是 true）覆盖，等于"报了 executionError 却不拦停"）
    m_lastNodeSuccess = success || m_lastNodeAborted;
}

QString FlowExecutor::spillFilePath(const QString &dbPath)
{
    return InspectionSpill::filePath(dbPath);
}

bool FlowExecutor::spillBatchToDisk(const QString &dbPath, const QList<InspectionRecord> &batch,
                                    QString *writtenPath, QString *error)
{
    return InspectionSpill::writeBatch(dbPath, batch, writtenPath, error);
}

void FlowExecutor::releaseRoundOutputsOverBudget()
{
    // J 复核：本函数整段读写 m_nodeData，必须与其它写者同持 m_graphCacheMutex。
    // 此前是头文件钉死的缓存锁纪律的唯一例外：UI 侧 invalidateDownstreamOf /
    // executeUpTo / executeFrom 判到 Idle 后释放 m_mutex、尚未取缓存锁的窗口里，
    // worker 进入这里并发遍历/移除同一 QMap ⇒ Qt 容器结构可被破坏。
    QMutexLocker cacheLock(&m_graphCacheMutex);

    // 每节点每端口只留最后一份（不是泄漏），但「图像节点数 × 单帧大小」会到百 MB 级：
    // 5MP RGB ≈ 15MB，10 个图像节点 ≈ 150MB，在轮与轮之间驻留。
    //
    // ⚠ 边界（2026-11-08 复核，勿误读）：这里只删**执行器侧** m_nodeData 的引用，
    // **不会真正释放图像内存** —— NodeBase::setOutputData 会把同一份 QSharedPointer
    // 存进节点的 m_outputData，节点仍持有一份。
    // 为什么不去清节点那份：ImageDisplayController::displayNodeOutput 的唯一图像来源
    // 就是 node->getOutputData(0)（见 ImageDisplayController.cpp:99-102），清掉它会让
    // 用户切回该节点时看到空白画面。所以本函数的实际作用是「按预算丢掉执行器侧的
    // 冗余引用、缩短下一轮重填前的引用链」，而不是释放内存。
    // 真正回收发生在下一轮节点执行前（run 里 m_nodeData[node].clear()）与节点自身
    // m_outputData.clear()（HalconNode.cpp:774）。
    constexpr qint64 kBudgetBytes = 64LL * 1024 * 1024;
    qint64 total = 0;
    QList<QPair<NodeBase *, int>> images;   // (节点, 端口)
    for (auto it = m_nodeData.constBegin(); it != m_nodeData.constEnd(); ++it) {
        for (auto pit = it.value().constBegin(); pit != it.value().constEnd(); ++pit) {
            const auto obj = pit.value();
            if (!obj)
                continue;
            // 图像只存在节点的 ImageFrame（不写 m_data），预算按 cv::Mat 实际字节数统计。
            const ImageFrame img = obj->getImage();
            if (img.IsInitialized()) {
                try {
                    const cv::Mat &m = img.mat();
                    const qint64 bytes = static_cast<qint64>(m.total())
                                         * static_cast<qint64>(m.elemSize());
                    total += bytes;
                    images.append({it.key(), pit.key()});
                } catch (const std::exception &) {
                    // 取不到尺寸就按 0 计（不影响别的条目）
                }
            }
        }
    }
    if (total <= kBudgetBytes)
        return;
    // 超预算：把这轮所有图像输出放掉（下一轮会重新填；界面已有自己的引用）
    for (const auto &e : images) {
        auto it = m_nodeData.find(e.first);
        if (it != m_nodeData.end())
            it.value().remove(e.second);
    }
    VFP_EXEC_DEBUG << "released round image outputs over budget:" << total << "bytes";
}

void FlowExecutor::appendPendingResult(const InspectionRecord &record)
{
    QMutexLocker locker(&m_pendingResultsMutex);
    m_pendingResults.append(record);
}

namespace {

/// OP-022 默认生产适配器：AppDatabase 仍是唯一 DB 实现，重试与 JSONL 兜底集中在这里。
/// 测试可注入 IRoundInspectionSink 观察“同一冻结轮次的同一批次”，无需真实 SQLite。
class AppDatabaseInspectionSink final : public vfp::ports::IRoundInspectionSink
{
public:
    bool flushRoundRecords(const vfp::domain::RoundResult &round,
                           const QString &databasePath,
                           const QList<InspectionRecord> &batch,
                           QString *detail) override
    {
        Q_UNUSED(round);   // 汇总行已由同一份 RoundResult 映射进 batch；此适配器无需再读
        if (databasePath.isEmpty())
            return true;   // 未启用数据库：执行器已清空批次，不做任何 IO

        // P1：这条返回值原来直接丢掉。连续模式下一旦写库失败（连接没开、表缺失、
        // 库被占用…），每轮的全部检测结果连同「整轮汇总」都会静默消失。
        // 失败必须让操作员当场看见；但不据此停止流程：记录失败不该挡住检测本身。
        // 有界重试（2026-10-30 r19 P1-1）：瞬时 SQLITE_BUSY / 连接未开不该吃掉整轮。
        bool saved = false;
        QString lastError;
        for (int attempt = 0; attempt < 3 && !saved; ++attempt) {
            if (attempt > 0)
                QThread::msleep(attempt == 1 ? 50 : 150);
            saved = AppDatabase::instance()->saveInspectionResults(batch);
            if (!saved)
                lastError = AppDatabase::instance()->lastDatabaseError();
        }
        if (!saved && detail)
            *detail = lastError;
        return saved;
    }
};

} // namespace

vfp::domain::RoundResult FlowExecutor::currentRoundIdentity() const
{
    vfp::domain::RoundResult identity;
    QMutexLocker locker(&m_currentRoundIdentityMutex);
    if (m_currentRoundThreadId != QThread::currentThreadId())
        return identity;
    identity.runId = m_currentRoundRunId;
    identity.roundId = m_currentRoundId;
    return identity;
}

void FlowExecutor::deliverPendingResults(const vfp::domain::RoundResult &round)
{
    // 先在锁内判空：未启用 DB 的常见路径不得构造/调用端口或读取全局数据库路径。
    {
        QMutexLocker locker(&m_pendingResultsMutex);
        if (m_pendingResults.isEmpty())
            return;
    }
    QList<InspectionRecord> batch = [this]() {
        QMutexLocker locker(&m_pendingResultsMutex);
        const QList<InspectionRecord> copy = m_pendingResults;
        m_pendingResults.clear();
        return copy;
    }();
    // 同一轮的所有节点/异常记录在唯一交付点统一盖轮次身份，避免各出口遗漏。
    // 局部执行的 round.runId 为空、roundId=0，不伪造轮次。
    if (!round.runId.isEmpty() && round.roundId > 0) {
        for (InspectionRecord &record : batch) {
            record.runId = round.runId;
            record.roundId = round.roundId;
        }
    }

    const QString dbPath = AppDatabase::instance()->databasePath();
    if (m_inspectionSink) {
        // 注入端口（测试/应用层替换）：保持同步调用与既有端口契约。
        QString detail;
        bool saved = false;
        // 端口实现由应用层注入：异常绝不能越过 worker 轮末边界、更不能跳过 JSONL 兜底。
        // 与 RoundResult::dispatchRound 同一口径（那里保护多端口，这里保护唯一生产交付点）。
        try {
            saved = m_inspectionSink->flushRoundRecords(round, dbPath, batch, &detail);
        } catch (const std::exception &error) {
            detail = QStringLiteral("轮末存储端口异常：%1").arg(QString::fromLocal8Bit(error.what()));
        } catch (...) {
            detail = QStringLiteral("轮末存储端口抛出未知异常");
        }
        if (saved)
            return;
        reportRoundStorageFailure(batch, dbPath, detail);
        return;
    }
    if (dbPath.isEmpty())
        return;   // 未启用数据库：与既有口径一致，不做任何 IO
    // WS-19：生产路径入队后台写库（空闲时合并多轮批次），检测线程不等待 SQLite。
    if (DbWriteQueue::instance()->enqueueRecords(batch))
        return;
    // 队列满：立即落 JSONL 兜底并报错（不静默丢）。
    reportRoundStorageFailure(batch, dbPath, QStringLiteral("后台写库队列已满"));
}

void FlowExecutor::reportRoundStorageFailure(const QList<InspectionRecord> &batch,
                                             const QString &dbPath, const QString &detail)
{
    // 写库失败/队列满：落 JSONL 兜底，**不静默丢**（r19 P1-1）。
    // 自定义端口同样保留这一最后防线；dbPath 为空时没有同目录可落，明确报错。
    QString spilled;
    QString spillError;
    bool spilledOk = false;
    if (dbPath.isEmpty()) {
        spillError = InspectionSpill::missingDbPathReason();
    } else {
        spilledOk = spillBatchToDisk(dbPath, batch, &spilled, &spillError);
    }
    VFP_EXEC_DEBUG << "Round results not saved:" << batch.size() << detail
                   << "spilled=" << spilledOk << spilled << spillError;
    UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
    emit executionError(
        spilledOk
            ? InspectionSpill::recordFailureMessage(static_cast<int>(batch.size()), detail, spilled)
            : InspectionSpill::recordFailureSpillFailedMessage(static_cast<int>(batch.size()),
                                                               detail, spillError),
        controlSignalSession());
}

void FlowExecutor::flushPendingResults()
{
    // 同步局部执行（executeUpTo/executeFrom）没有 RoundResult：仍走同一端口与重试/兜底，
    // 但不伪造轮次 ID 或整轮汇总。未启用数据库时只清缓冲，不做任何 IO。
    // WS-19：生产路径入队后台后立即等待写完，保证局部执行返回时结果已落库/兜底。
    deliverPendingResults(vfp::domain::RoundResult{});
    if (!m_inspectionSink)
        DbWriteQueue::instance()->flush(5000);
}

void FlowExecutor::enqueueAlarm(const QString &module, const QString &level, const QString &message)
{
    // WS-19：报警不再在检测线程里同步写库；队列满时退回同步写（不静默丢），
    // 同步写也失败则报错。
    if (AppDatabase::instance()->databasePath().isEmpty())
        return;
    if (DbWriteQueue::instance()->enqueueAlarm(module, level, message))
        return;
    if (AppDatabase::instance()->addAlarm(module, level, message) < 0) {
        UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
        emit executionError(QStringLiteral("报警写入数据库失败：%1").arg(message), 0);
    }
}

void FlowExecutor::drainBackgroundWrites()
{
    // WS-19：停止/退出时先写完后台队列（有界等待）；超时由调用方报错，不静默丢。
    constexpr int kExitFlushMs = 5000;
    const int pendingDb = DbWriteQueue::instance()->flush(kExitFlushMs);
    if (pendingDb > 0) {
        UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
        emit executionError(QStringLiteral("停止/退出时仍有 %1 条检测记录或报警未在 5 秒内写入数据库（后台线程会继续尝试）")
                                .arg(pendingDb),
                            0);
    }
    QStringList remainingPaths;
    const int pendingImages = ImageSaveQueue::instance()->flush(kExitFlushMs, &remainingPaths);
    if (pendingImages > 0) {
        UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
        emit executionError(QStringLiteral("停止/退出时仍有 %1 张图片未在 5 秒内写完（后台线程会继续写完）：%2")
                                .arg(pendingImages)
                                .arg(remainingPaths.join(QStringLiteral("；"))),
                            0);
    }
}

// P2-5（2026-10-25 复核）：executeNode 的异常出口必须与"正常失败路径"同一套收口。
// try 里的失败分支（清三类执行缓存 / 置 m_roundHadFailure）在异常抛出时会被跳过：
//   · 若异常发生在输出已发布之后，三类缓存里留着失败节点的半成品输出 ⇒ 下游读到脏数据；
//   · m_roundHadFailure 不置位 ⇒ 轮末汇总仍写成 passed=true ⇒ 良率虚高。
// 触发面窄（NodeBase::execute 已吞掉算子自身异常；能逃到这里的多为直连槽、缓存写入、
// 落库、全局变量），但一旦触发就是"报了错却照常算 OK"。
void FlowExecutor::clearNodeCachesOnException(NodeBase *node)
{
    if (!node)
        return;
    // 异常是"执行失败"，不是"判 NG 但结果有效"：标志必须复位，
    // 否则端口已清空、缓存已清，后面却仍按 NG 语义推结果字段 / 保留旧标记。
    node->resetRoundState();
    // ① 清输出端口（与正常失败分支同口径，2026-10-25 复核 P3-1 残留）：只清 m_nodeData
    //    不够——propagateData 在没有缓存条目时会回落到 sourceNode->getOutputData(port)，
    //    于是下游仍能读到失败节点的旧/半成品输出（stopOnFailure=false 时下游会继续跑）。
    for (int i = 0; i < node->logicalOutputPortCount(); ++i)
        node->setOutputData(i, QSharedPointer<DataObject>());
    {
        QMutexLocker cacheLock(&m_graphCacheMutex);
        m_nodeData[node].clear();
        m_nodeOutputVars[node->moduleId()].clear();
        m_roundModuleVars.remove(node->moduleId());
        m_roundReferenceableModules.remove(node->moduleId());
        m_validOutputs.remove(node);
    }
    m_roundHadFailure = true;   // 本轮按失败收口（与 try 内失败分支同口径）

    // ② 失败节点同样落库 + 告警（P3-1 残留）：异常路径此前跳过这一块，追溯只剩一条 NG 汇总，
    //    看不出是哪个算子、什么原因。与正常失败分支同表同字段。
    // 只有"本次执行还没写过节点记录"才补：异常若发生在正常落库块之后（imageAvailable /
    // 全局变量 / imageReady 的直连槽都在其后），try 里已写过成功行，这里再补一行就会
    // 同轮同节点出现 OK+NG 两条（2026-10-25 复核 P3-2）。
    if (!m_nodeRecordWritten && !AppDatabase::instance()->databasePath().isEmpty()) {
        const QString flowName = this->flowName().isEmpty() ? QStringLiteral("(未命名流程)") : this->flowName();
        const QString lastError = node->getParam(QStringLiteral("lastError")).toString();
        appendPendingResult(InspectionRecord{ 0, flowName, node->fullName(), false,
                                              vfp::domain::composeNodeInspectionValue(false, false, lastError),
                                              QDateTime(),
                                              QUuid::createUuid().toString(QUuid::WithoutBraces) });
        enqueueAlarm(node->fullName(), QStringLiteral("Error"),
                                          vfp::domain::composeNodeFailureAlarm(node->name(), lastError, true));
    }
}

void FlowExecutor::collectNodeOutputVars(NodeBase *node)
{
    if (!node) return;
    QHash<QString, QVariant> vars;
    const QList<QString> keys = node->getAllParamNames();
    for (const QString &k : keys) {
        const QVariant v = node->getParam(k);
        if (v.isValid() && !v.isNull())
            vars[k] = v;
    }
    // 主值：统一输出端口（B1）——图像与结果同一个对象，类型看主结果
    ConstDataObjectPtr out0 = node->getOutputData(0);
    const ConstDataObjectPtr out = out0;
    if (out && (out->getType() == DataObject::DataType::Measure || out->hasMeasureResult())) {
        // 同上：无效测量导出 NaN，不冒充 0（2026-10-25 复核 P3）
        const auto mr = out->getMeasureResult();
        vars[QStringLiteral("value")] = mr.valid
            ? mr.value
            : std::numeric_limits<double>::quiet_NaN();
    } else if (out) {
        if (out->getType() == DataObject::DataType::Number)
            vars[QStringLiteral("value")] = out->getData().toDouble();
        else if (out->getType() == DataObject::DataType::String)
            vars[QStringLiteral("value")] = out->getData().toString();
    }
    {
        // S1 Stage 1：输出变量表写入入锁（三类执行缓存统一受 m_graphCacheMutex 保护）
        QMutexLocker cacheLock(&m_graphCacheMutex);
        m_nodeOutputVars[node->moduleId()] = vars;
    }
}

QSet<int> FlowExecutor::referencedModuleIds(const NodeBase *node) const
{
    QSet<int> moduleIds;
    if (!node)
        return moduleIds;
    // 只读轮首冻结的正式参数快照：图重建/拓扑排序可能持有图缓存锁，
    // 不能在这里调用节点虚函数或再取参数锁（ABBA，也会让异常探针逃出执行 try）。
    // 必须把快照拷出来再释放叶子锁：调用方会在锁外遍历它。
    ThreadSafeParams::ParamMap localSnapshot;
    bool haveRoundSnapshot = false;
    {
        QMutexLocker snapLock(&m_roundParamMutex);
        const auto snapshotIt = m_roundParamSnapshots.constFind(node->paramCore().get());
        if (snapshotIt != m_roundParamSnapshots.cend()) {
            localSnapshot = snapshotIt.value();
            haveRoundSnapshot = true;
        }
    }
    ThreadSafeParams::ParamMap *params = nullptr;
    if (haveRoundSnapshot) {
        params = &localSnapshot;
    } else if (node->paramCore()) {
        // invalidateDownstreamOf 等轮外路径尚未建立本轮快照时，直接读参数内核，
        // 仍不经过 getAllParamNames() 虚函数。
        localSnapshot = ThreadSafeParams::snapshotFormal(node->paramCore());
        params = &localSnapshot;
    }
    if (!params)
        return moduleIds;
    // 与 resolveParamRefs 使用同一语法；__sub__ 的值由订阅路径单独求值，
    // 但其文本同样可能包含模块引用，故也必须形成上游依赖。
    static const QRegularExpression referencePattern(
        QStringLiteral(R"(\{(\d+)(?:\.[^{}]+)?\})"));
    for (auto it = params->cbegin(); it != params->cend(); ++it) {
        const QString &key = it.key();
        // 原因/说明字段可能回显解析后的错误原文，不能作为配置依赖再次参与排序。
        if (isNodeReasonKey(key))
            continue;
        const QVariant &value = it.value();
        if (value.typeId() != QMetaType::QString)
            continue;
        auto matches = referencePattern.globalMatch(value.toString());
        while (matches.hasNext()) {
            bool ok = false;
            const int moduleId = matches.next().captured(1).toInt(&ok);
            if (ok && moduleId > 0)
                moduleIds.insert(moduleId);
        }
    }
    return moduleIds;
}

bool FlowExecutor::validateParamReferencesForExecution(NodeBase *node)
{
    if (!node)
        return true;
    static const QRegularExpression pattern(
        QStringLiteral(R"(\{(\d+)(?:\.([^{}]+))?\})"));
    for (const QString &key : node->getAllParamNames()) {
        if (key.startsWith(QStringLiteral("__sub__")) || isNodeReasonKey(key))
            continue;   // 订阅表达式由下面的 __sub__ 路径单独解析/校验。
        const QVariant value = node->getParam(key);
        if (value.typeId() != QMetaType::QString)
            continue;
        auto matches = pattern.globalMatch(value.toString());
        while (matches.hasNext()) {
            const QRegularExpressionMatch match = matches.next();
            bool idOk = false;
            const int sourceModuleId = match.captured(1).toInt(&idOk);
            const QString field = match.captured(2).trimmed().isEmpty()
                ? QStringLiteral("value") : match.captured(2).trimmed();
            NodeBase *source = m_nodesByModuleId.value(sourceModuleId, nullptr);
            QString reason;
            if (!idOk || sourceModuleId <= 0 || !source) {
                reason = QStringLiteral("引用的模块 %1 不存在或已删除")
                             .arg(match.captured(1));
            } else if (source == node) {
                reason = QStringLiteral("节点不能引用自身：%1").arg(match.captured(0));
            } else {
                bool sourceSucceededThisRound = false;
                bool fieldValid = false;
                {
                    QMutexLocker cacheLock(&m_graphCacheMutex);
                    sourceSucceededThisRound =
                        m_roundReferenceableModules.contains(sourceModuleId);
                    // m_roundModuleVars 是节点成功发布的完整本轮变量表：
                    // 既有 expression/loopCount，也有 value、iteration 与 elapsedMs 等
                    // 执行后注入字段。失败/跳过节点已从该表与成功集合移除。
                    fieldValid = m_roundModuleVars.value(sourceModuleId)
                                     .value(field).isValid();
                }
                if (!sourceSucceededThisRound || !fieldValid) {
                    reason = QStringLiteral("引用的模块 %1 本轮尚无有效字段「%2」")
                                 .arg(source->fullName(), field);
                }
            }
            if (!reason.isEmpty()) {
                const QString message = QStringLiteral("节点 %1 的参数 %2 引用无效：%3（原文 %4）")
                                            .arg(node->fullName(), key, reason, match.captured(0));
                node->setParam(QStringLiteral("lastError"), message);
                UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
                emit executionError(message, controlSignalSession());
                return false;
            }
        }
    }
    return true;
}

void FlowExecutor::rebuildParamReferenceIndexLocked(const QList<NodeBase *> &liveNodes)
{
    m_paramReferenceConsumers.clear();
    for (NodeBase *node : liveNodes) {
        if (!node)
            continue;
        const QSet<int> references = referencedModuleIds(node);
        for (int sourceModuleId : references) {
            NodeBase *source = m_nodesByModuleId.value(sourceModuleId, nullptr);
            if (source && source != node)
                m_paramReferenceConsumers[source].insert(node);
        }
    }
}

quint64 FlowExecutor::parameterReferenceRevision(const QList<NodeBase *> &nodes) const
{
    quint64 revision = 1469598103934665603ULL;
    for (NodeBase *node : nodes) {
        if (!node)
            continue;
        // 只混合参数内核修订号，不复制/序列化参数值。任何表达式编辑都会推进修订号；
        // 误触发一次重建比漏掉新依赖导致读到旧值更安全。
        const quint64 nodeRevision =
            ThreadSafeParams::configurationRevision(node->paramCore());
        revision ^= nodeRevision + 0x9e3779b97f4a7c15ULL
            + (revision << 6) + (revision >> 2);
    }
    return revision;
}

QString FlowExecutor::resolveParamRefs(const QString &raw) const
{
    QString out = raw;
    // 1) 全局变量引用 {global.变量名}（变量名可含中文）
    static const QRegularExpression gRe(
        QStringLiteral(R"(\{global\.([^}]+)\})"));
    {
        QList<QPair<QString, QString>> grepl;
        QRegularExpressionMatchIterator git = gRe.globalMatch(raw);
        while (git.hasNext()) {
            const QRegularExpressionMatch m = git.next();
            const QString varName = m.captured(1).trimmed();
            QString val;
            auto *gvm = GlobalVariableManager::instance();
            if (gvm && gvm->variableExists(varName)) {
                const QVariant v = gvm->getVariable(varName);
                if (v.typeId() == QMetaType::Double || v.typeId() == QMetaType::Float)
                    val = QString::number(v.toDouble(), 'g', 10);
                else
                    val = v.toString();
            }
            grepl.append({m.captured(0), val});
        }
        for (const auto &p : grepl)
            out.replace(p.first, p.second);
    }
    // 2) 模块引用 {模块号} / {模块号.参数名}
    static const QRegularExpression re(
        QStringLiteral(R"(\{(\d+)(?:\.([^{}]+))?\})"));
    QList<QPair<QString, QString>> repl;
    QRegularExpressionMatchIterator it = re.globalMatch(out);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const int modId = m.captured(1).toInt();
        const QString key = m.captured(2).isEmpty() ? QStringLiteral("value")
                                                    : m.captured(2);
        QString val;
        // 与 validateParamReferencesForExecution 同一张表：m_roundModuleVars 才是本轮完整快照
        // （含 value/iteration/elapsedMs/roi* 注入字段）。m_nodeOutputVars 只含参数表键，
        // 用它做替换会让通过校验的 {模块.elapsedMs} 之类变成空串（F1）。
        QMutexLocker cacheLock(&m_graphCacheMutex);
        const auto mit = m_roundModuleVars.constFind(modId);
        if (mit != m_roundModuleVars.cend()) {
            const auto &vars = mit.value();
            const auto vit = vars.constFind(key);
            if (vit != vars.cend()) {
                const QVariant &v = vit.value();
                if (v.typeId() == QMetaType::Double || v.typeId() == QMetaType::Float)
                    val = QString::number(v.toDouble(), 'g', 10);
                else
                    val = v.toString();
            }
        }
        repl.append({m.captured(0), val});
    }
    for (const auto &p : repl)
        out.replace(p.first, p.second);
    return out;
}

void FlowExecutor::executeLoop(NodeBase *loopNode, int loopCount)
{
    const QList<NodeBase *> body = collectLoopBody(loopNode);
    if (body.isEmpty()) return;

    QSet<NodeBase *> bodySet(body.begin(), body.end());

    // 嵌套循环：循环体内若含 LoopNode，其循环体由内层自行调度，
    // 外层不得再重复执行（否则内层循环次数不生效、或被外层多跑一遍）
    QSet<NodeBase *> nestedBodyNodes;
    for (NodeBase *bn : body) {
        if (LoopNode *inner = qobject_cast<LoopNode *>(bn)) {
            for (NodeBase *ib : collectLoopBody(inner)) {
                nestedBodyNodes.insert(ib);
            }
        }
    }

    // 统一调度全部迭代（1..loopCount），循环体内节点看到的迭代号为 1,2,...,loopCount（P3）
    for (int iter = 1; iter <= loopCount; ++iter) {
        // 迭代变量
        // （循环体内节点可经 {循环模块号.iteration} 引用当前次数）
        loopNode->setParam(QStringLiteral("iteration"), iter);
        {
            // S1 Stage 1b：迭代变量写入入锁（后级 {循环模块号.iteration} 由 resolveParamRefs 读取）
            // 两张表同写：resolveParamRefs 与引用校验统一读 m_roundModuleVars，
            // m_nodeOutputVars 仍保留供 collectNodeOutputVars 之外的既有读取路径。
            QMutexLocker cacheLock(&m_graphCacheMutex);
            m_nodeOutputVars[loopNode->moduleId()][QStringLiteral("iteration")] = iter;
            m_roundModuleVars[loopNode->moduleId()][QStringLiteral("iteration")] = iter;
        }

        // 重新评估循环体激活集合：尊重条件分支，每轮重算（E5/P3）
        for (NodeBase *bn : body) m_activeNodes.remove(bn);
        // 激活入口：循环节点的直接下游，以及由循环体外部输入驱动的节点
        const auto outIt = m_outgoing.constFind(loopNode);
        if (outIt != m_outgoing.cend()) {
            for (MyProject::Connection *c : *outIt) {
                NodeBase *dst = c ? c->getDestinationNode() : nullptr;
                if (dst) m_activeNodes.insert(dst);
            }
        }
        for (NodeBase *bn : body) {
            bool hasExternalInput = false;
            const auto incIt = m_incoming.constFind(bn);
            if (incIt != m_incoming.cend()) {
                for (MyProject::Connection *c : *incIt) {
                    NodeBase *src = c ? c->getSourceNode() : nullptr;
                    if (src && !bodySet.contains(src)) {
                        hasExternalInput = true;
                        break;
                    }
                }
            }
            bool hasInternalReference = false;
            for (int sourceModuleId : referencedModuleIds(bn)) {
                NodeBase *src = m_nodesByModuleId.value(sourceModuleId, nullptr);
                if (!src || src == bn)
                    continue;   // 缺失/自引用由执行前校验显式失败。
                if (bodySet.contains(src))
                    hasInternalReference = true;
                else
                    hasExternalInput = true;
            }
            // 有同体引用时必须等引用源执行后激活；仅有体外输入的边界节点直接放行。
            if (hasExternalInput && !hasInternalReference)
                m_activeNodes.insert(bn);
        }

        // 迭代开始：暂停 / 停止检查（P5 取消语义）
        {
            QMutexLocker l(&m_mutex);
            if (isHaltedExecutionState(m_runContext->state())) return;
            if (m_runContext->state() == ExecutionState::Paused) parkWhilePausedLocked();   // 真停稳才上报
            if (isHaltedExecutionState(m_runContext->state())) return;
        }

        for (NodeBase *bn : body) {
            // 每个循环体节点边界处理暂停（P5）
            {
                QMutexLocker l(&m_mutex);
                if (isHaltedExecutionState(m_runContext->state())) return;
                if (m_runContext->state() == ExecutionState::Paused) parkWhilePausedLocked();   // 真停稳才上报
                if (isHaltedExecutionState(m_runContext->state())) return;
            }
            // 内层循环的循环体由内层 LoopNode 调度，外层跳过（嵌套循环）
            if (nestedBodyNodes.contains(bn)) {
                if (!m_dispatchedNodes.contains(bn))
                    recordNodeSkipped(bn, QStringLiteral("嵌套循环体由内层循环节点调度"));
                continue;
            }

            if (!m_activeNodes.contains(bn)) {
                // 跳过未激活分支：清空输出与缓存，避免下游误用旧数据（E2/E5/P2）
                skipInactiveBranch(bn);
                continue;
            }
            executeNode(bn, false);
            if (!m_lastNodeAborted)
                activateDownstream(bn);
            // 循环体内嵌套的循环节点：递归调度其循环体（迭代号由内层自行维护）
            if (LoopNode *inner = qobject_cast<LoopNode *>(bn)) {
                executeLoop(inner, qMax(1, bn->getParam(QStringLiteral("loopCount")).toInt()));
            }
            {
                QMutexLocker l(&m_mutex);
                if (isHaltedExecutionState(m_runContext->state())) return;
            }
            if (!m_lastNodeSuccess && m_stopOnFailure && !m_lastNodeAborted) {
                {
                    QMutexLocker failLocker(&m_mutex);
                    setRunState(ExecutionState::Stopped);
                }
                UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
                QString loopFailMessage = QStringLiteral("循环体节点 %1 执行失败，流程已停止")
                                              .arg(bn->fullName());
                const QString loopFailReason = nodeFailureReason(bn);
                if (!loopFailReason.isEmpty())
                    loopFailMessage += QStringLiteral("；原因：%1").arg(loopFailReason);
                emit executionError(loopFailMessage, controlSignalSession());
                return;
            }
            if (m_lastNodeAborted)
                return;
        }
    }
}

QList<NodeBase *> FlowExecutor::collectLoopBody(NodeBase *loopNode) const
{
    QList<NodeBase *> body;
    QSet<NodeBase *> visited;
    QQueue<NodeBase *> queue;
    const auto outIt = m_outgoing.constFind(loopNode);
    if (outIt == m_outgoing.cend()) return body;
    for (MyProject::Connection *conn : *outIt) {
        NodeBase *dst = conn->getDestinationNode();
        if (dst && !visited.contains(dst)) { visited.insert(dst); queue.enqueue(dst); }
    }
    while (!queue.isEmpty()) {
        NodeBase *n = queue.dequeue();
        const int inCnt = m_incoming.value(n).size();
        if (inCnt > 1) continue;  // 汇合点（多入边）：不入循环体
        body.append(n);
        const auto it = m_outgoing.constFind(n);
        if (it == m_outgoing.cend()) continue;
        for (MyProject::Connection *conn : *it) {
            NodeBase *dst = conn->getDestinationNode();
            if (dst && !visited.contains(dst)) { visited.insert(dst); queue.enqueue(dst); }
        }
    }
    // 按缓存拓扑序排序，保证循环体内执行顺序
    std::sort(body.begin(), body.end(), [this](NodeBase *a, NodeBase *b) {
        const int ia = m_cachedSortedNodes.indexOf(a);
        const int ib = m_cachedSortedNodes.indexOf(b);
        return ia < ib;
    });
    return body;
}

// ---- FR15.10 运行期子流程 ----

void FlowExecutor::collectSubFlowBodies(const QList<SubFlowDef> &defs, const QList<NodeBase *> &liveNodes)
{
    // worker 线程私有（与 m_loopBodyNodes 同语义）：每轮重收，不做跨轮缓存——
    // 子流程定义可在两次运行之间被增删/改名（不触发图结构脏标记），按轮重收天然一致。
    m_subFlowBodyNodes.clear();
    m_subFlowMembers.clear();
    m_subFlowIOs.clear();
    if (liveNodes.isEmpty())
        return;

    // 只登记"本轮确实被调用点引用"的定义：调用点写了不存在的名字 → 执行时显式报"未定义"
    QSet<QString> referenced;
    for (NodeBase *n : liveNodes) {
        if (qobject_cast<SubFlowNode *>(n)) {
            const QString name =
                n->getParam(QStringLiteral("subFlowName")).toString().trimmed();
            if (!name.isEmpty())
                referenced.insert(name);
        }
    }
    if (referenced.isEmpty())
        return;

    // 段二：定义副本由票口 helper 在同窗第二读带出（此处只吃副本）；成员/出入口解析改从快照
    // 节点本地查（快照列受墓碑机保护 ⇒ 本函数不再解引用场景，nodeByModuleId 的场景依赖归零；
    // 查不到一律 nullptr，与旧 registry 语义等价——调用侧本就按空处理）。
    QMap<int, NodeBase *> nodesById;
    for (NodeBase *n : liveNodes) {
        if (n)
            nodesById.insert(n->moduleId(), n);
    }
    for (const SubFlowDef &def : defs) {
        if (!referenced.contains(def.name))
            continue;

        QList<NodeBase *> members;
        NodeBase *inputNode = nullptr;
        NodeBase *outputNode = nullptr;
        bool broken = false;
        for (int id : def.members) {
            if (NodeBase *m = nodesById.value(id, nullptr))
                members.append(m);
            else {
                broken = true;   // 成员已被删除：登记为"损坏"，执行时可见报错（不静默跑旧逻辑）
                break;
            }
        }
        if (!broken)
            inputNode = def.input >= 0 ? nodesById.value(def.input, nullptr) : nullptr;
        if (!broken)
            outputNode = def.output >= 0 ? nodesById.value(def.output, nullptr) : nullptr;

        if (broken || !inputNode || !outputNode) {
            m_subFlowMembers.insert(def.name, {});
            m_subFlowIOs.insert(def.name, qMakePair(nullptr, nullptr));
            continue;
        }

        // 与**外层**循环体交叉的成员让位给循环体（v1 限制：子流程成员不得同时是别的循环的体）。
        // 注意区分"定义内部的循环"（2026-10-25 复核 P2-A 与 P3-8 的冲突）：成员里的 LoopNode
        // 自己的循环体在成员内属内部结构、必须允许——否则任何嵌套循环的定义都会被判坏。
        //
        // 判据按"体所属的 LoopNode 是否在 members 内"逐节点算（2026-10-25 复核 P3-4）：
        // 先前用「m_loopBodyNodes 命中 且 不在内部体集合里」的并集写法，会把"既是内部循环体、
        // 又是某个外部 LoopNode 的体"的成员误放行——那种节点外层循环与子流程都会调度它。
        QSet<NodeBase *> externalLoopBody;
        for (NodeBase *live : liveNodes) {
            LoopNode *ln = qobject_cast<LoopNode *>(live);
            if (!ln || members.contains(ln))
                continue;   // 定义内部的循环：它的体是内部结构，不算交叉
            for (NodeBase *bn : collectLoopBody(ln))
                externalLoopBody.insert(bn);
        }
        QList<NodeBase *> usable;
        for (NodeBase *m : members) {
            if (!externalLoopBody.contains(m))
                usable.append(m);
        }
        // P0（子流程成员数值传播）：members 的次序来自保存时的选区顺序，不保证拓扑序。
        // 计划模式下集合顺序一经变化，下游成员先执行就会读到入口残留值（m2 拿 p0=入口10，
        // 而不是 m1 的输出20）。按成员间的实际连线做稳定拓扑排序，入口在前、出口在后。
        {
            QSet<NodeBase *> usableSet(usable.begin(), usable.end());
            QHash<NodeBase *, int> indeg;
            QHash<NodeBase *, QList<NodeBase *>> adj;
            for (NodeBase *m : usable) {
                indeg[m] = 0;
                adj[m];
            }
            const auto outIt = m_outgoing.constBegin();
            for (auto it = outIt; it != m_outgoing.constEnd(); ++it) {
                if (!usableSet.contains(it.key()))
                    continue;
                for (MyProject::Connection *c : it.value()) {
                    NodeBase *dst = c ? c->getDestinationNode() : nullptr;
                    if (dst && usableSet.contains(dst) && dst != it.key()) {
                        adj[it.key()].append(dst);
                        ++indeg[dst];
                    }
                }
            }
            // 逻辑输入槽绑定与文本引用都决定本轮数据/参数来源。只加成员之间的边；
            // 外部模块不在本定义内，缺失/自绑定由既有执行校验处理，不能静默忽略。
            QHash<int, NodeBase *> memberByModule;
            for (NodeBase *m : usable)
                memberByModule.insert(m->moduleId(), m);
            for (NodeBase *m : usable) {
                QSet<int> sourceModuleIds = referencedModuleIds(m);
                const QMap<int, NodeBase::InputBinding> bindings = m->inputBindings();
                for (const NodeBase::InputBinding &binding : bindings)
                    sourceModuleIds.insert(binding.sourceModuleId);
                for (int sourceModuleId : sourceModuleIds) {
                    NodeBase *from = memberByModule.value(sourceModuleId, nullptr);
                    if (from && from != m) {
                        adj[from].append(m);
                        ++indeg[m];
                    }
                }
            }
            QList<NodeBase *> ordered;
            QSet<NodeBase *> emitted;
            while (ordered.size() < usable.size()) {
                NodeBase *pick = nullptr;
                for (NodeBase *m : usable) {
                    if (!emitted.contains(m) && indeg.value(m, 0) == 0) {
                        pick = m;
                        break;
                    }
                }
                if (!pick) {
                    // 成员成环（定义期应禁止）：保持原序，由后续执行契约报错处理，不无限循环
                    for (NodeBase *m : usable)
                        if (!emitted.contains(m))
                            ordered.append(m);
                    break;
                }
                emitted.insert(pick);
                ordered.append(pick);
                for (NodeBase *dst : adj.value(pick))
                    --indeg[dst];
            }
            usable = ordered;
        }
        // 任何成员被循环体过滤掉都要判坏（2026-10-25 复核 P3-8 + 残留）：
        // 入口/出口被过滤时会拿错数据；**内部成员**被过滤同样是半截子流程——主遍历跳过它、
        // 调用点又没调度它，它根本不会执行，下游读到的还是上一轮的旧值。v1 不支持成员与
        // 循环体交叉，所以一律显式报"定义损坏"，不静默跑半截。
        if (usable.size() != members.size()
            || !usable.contains(inputNode) || !usable.contains(outputNode)) {
            m_subFlowMembers.insert(def.name, {});
            m_subFlowIOs.insert(def.name, qMakePair(nullptr, nullptr));
            continue;
        }
        m_subFlowMembers.insert(def.name, usable);
        m_subFlowIOs.insert(def.name, qMakePair(inputNode, outputNode));
        for (NodeBase *m : usable)
            m_subFlowBodyNodes.insert(m);
    }
}

bool FlowExecutor::executeSubFlow(SubFlowNode *caller)
{
    auto failWith = [this, caller](const QString &msg) {
        // 调用点同时写 lastError：结果表/面板需要可读原因，不能只在执行日志里留一句。
        if (caller)
            caller->setParam(QStringLiteral("lastError"), msg);
        UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
        emit executionError(msg, controlSignalSession());
        return false;
    };

    if (!caller)
        return false;
    const QString name = caller->getParam(QStringLiteral("subFlowName")).toString().trimmed();
    if (name.isEmpty())
        return failWith(QStringLiteral("子流程算子「%1」未设置要调用的子流程名称")
                            .arg(caller->fullName()));

    const auto memIt = m_subFlowMembers.constFind(name);
    const auto ioIt = m_subFlowIOs.constFind(name);
    if (memIt == m_subFlowMembers.cend() || ioIt == m_subFlowIOs.cend()) {
        return failWith(QStringLiteral("子流程「%1」未定义（可能已被删除或改名，或名字写错）。调用点：%2")
                            .arg(name, caller->fullName()));
    }
    if (memIt->isEmpty() || !ioIt->first || !ioIt->second) {
        return failWith(QStringLiteral("子流程「%1」定义损坏（成员已被删除，或与循环节点体交叉）。调用点：%2")
                            .arg(name, caller->fullName()));
    }

    // 递归保护：调用链上再次出现同名定义 = 环；深度上限兜底（A→B→A / 自调 / 超深嵌套）
    if (m_subFlowCallStack.contains(name)) {
        return failWith(QStringLiteral("检测到子流程递归调用：%1→「%2」，已拒绝。调用点：%3")
                            .arg(m_subFlowCallStack.join(QStringLiteral("→")), name,
                                 caller->fullName()));
    }
    if (m_subFlowCallStack.size() >= kMaxSubFlowDepth) {
        return failWith(QStringLiteral("子流程嵌套深度超过上限（%1）：%2→「%3」。调用点：%4")
                            .arg(kMaxSubFlowDepth)
                            .arg(m_subFlowCallStack.join(QStringLiteral("→")), name,
                                 caller->fullName()));
    }

    NodeBase *inputNode = ioIt->first;
    NodeBase *outputNode = ioIt->second;

    // 入口喂数据：调用点的输入在 executeNode(caller) 的 propagateData 阶段已备好；
    // 入口成员无来自成员外部的入边（定义时校验），内联执行它的 propagateData 不会覆盖这里的写入。
    const ConstDataObjectPtr in = caller->getInputData(0);
    {
        QMutexLocker cacheLock(&m_graphCacheMutex);
        if (in)
            m_nodeData[inputNode][0] = in;
        else {
            m_nodeData[inputNode].remove(0);
            m_validOutputs.remove(inputNode);   // E2：本轮无喂入 ⇒ 撤销"可复用"标记
        }
    }
    inputNode->setInputData(0, in);

    // EXEC-20261207-07：成员内若含 LoopNode，其循环体由该 LoopNode 在下面的成员遍历里
    // 经 executeLoop 调度；若它同时是子流程成员，直接再执行一次就会多跑一遍
    // （实测 loopCount=2 的循环体节点执行 3 次 = 2 次迭代 + 1 次成员直调）。
    // 与 executeLoop 的 nestedBodyNodes 同口径：这里跳过，统一由内层 LoopNode 调度。
    QHash<NodeBase *, QList<LoopNode *>> innerLoopOwners;
    for (NodeBase *m : memIt.value()) {
        if (LoopNode *loop = qobject_cast<LoopNode *>(m)) {
            for (NodeBase *ib : collectLoopBody(loop))
                innerLoopOwners[ib].append(loop);
        }
    }

    // 每次调用都从“仅入口激活”开始：同一执行器连续调用、两个调用点共用同一份
    // 成员定义时，上一轮选中的支路不能继续保持激活。入口数据已在上面喂入。
    for (NodeBase *member : memIt.value())
        m_activeNodes.remove(member);
    m_activeNodes.insert(inputNode);
    QSet<LoopNode *> dispatchedInnerLoops;

    m_subFlowCallStack.append(name);
    bool aborted = false;
    for (NodeBase *bn : memIt.value()) {
        const auto ownerIt = innerLoopOwners.constFind(bn);
        bool alreadyScheduledByLoop = false;
        if (ownerIt != innerLoopOwners.cend()) {
            for (LoopNode *owner : ownerIt.value()) {
                if (dispatchedInnerLoops.contains(owner)) {
                    alreadyScheduledByLoop = true;
                    break;
                }
            }
        }
        if (alreadyScheduledByLoop) {
            // 已由上面的 LoopNode::executeLoop 逐次执行。这里只排除成员遍历的第二次直调，
            // 不能再记一次 nodeSkipped：那会在成功结果之后把 runAborted/结果状态改回“跳过”，
            // 并虚增 skipped 统计、把结果表和画布从成功覆盖成跳过。
            continue;
        }
        if (!m_activeNodes.contains(bn)) {
            // 条件未选中的成员（包括未执行循环的循环体）必须清空旧输出与变量，
            // 不能因为它属于 innerLoopBodies 就静默保留上一轮结果。
            skipInactiveBranch(bn);
            continue;
        }
        // 成员边界处理暂停/停止（P5 同循环体；真停稳才上报 executionParked）
        {
            QMutexLocker l(&m_mutex);
            if (isHaltedExecutionState(m_runContext->state())) {
                aborted = true;
                break;
            }
            if (m_runContext->state() == ExecutionState::Paused)
                parkWhilePausedLocked();
            if (isHaltedExecutionState(m_runContext->state())) {
                aborted = true;
                break;
            }
        }
        // isLastNode=false：子图末节点不得误发 imageReady（图像预览只属于主图末端，同循环体先例）
        executeNode(bn, false);
        if (!m_lastNodeAborted)
            activateDownstream(bn);
        // 成员内的循环节点：其循环体由内层自行调度（嵌套语义同 executeLoop）
        if (LoopNode *inner = qobject_cast<LoopNode *>(bn)) {
            executeLoop(inner, qMax(1, bn->getParam(QStringLiteral("loopCount")).toInt()));
            dispatchedInnerLoops.insert(inner);
        }
        {
            QMutexLocker l(&m_mutex);
            if (isHaltedExecutionState(m_runContext->state())) {
                aborted = true;
                break;
            }
        }
        if (!m_lastNodeSuccess && m_stopOnFailure && !m_lastNodeAborted) {
            m_subFlowCallStack.removeLast();
            return failWith(QStringLiteral("子流程「%1」的算子「%2」执行失败。调用点：%3")
                                .arg(name, bn->fullName(), caller->fullName()));
        }
        if (m_lastNodeAborted) {
            // abandoned 没有 m_userStopRequested，但同样必须按中止上抛，不能落 NG/OK 假记录。
            m_roundAborted = true;
            m_nodeRecordWritten = true;
            caller->setRunAborted(true);
            caller->setOutputData(0, QSharedPointer<DataObject>());
            m_subFlowCallStack.removeLast();
            return true;
        }
    }
    m_subFlowCallStack.removeLast();
    if (aborted) {
        // 只有"用户按了停止"才按中止收口（2026-10-25 复核 P2-A）：循环体/子流程里的**真失败**
        // 同样会让状态走到 Stopped（executeLoop 的失败分支会 setRunState(Stopped)），
        // 无条件按中止收口就把一次真失败记成了中止——调用点变绿、轮末汇总被跳过、
        // 真失败只留下一条 executionError。必须区分：中止只认 m_userStopRequested。
        if (m_userStopRequested.load(std::memory_order_relaxed)) {
            m_roundAborted = true;
            m_lastNodeAborted = true;   // 调用点不落"OK"行（中止不是成功）
            // 画布第三态（2026-10-28 P3-14）：中止的调用点不再显示绿色
            caller->setRunAborted(true);
            // 记录处置就此定死（2026-10-25 复核 P3-1 残留）：此后的 executeNode 还要走
            // collectNodeOutputVars 与 nodeExecuted / nodeOutputsUpdated 的直连槽，任一抛异常
            // 都会进异常出口——那时若还不知道"这条已决定不落库"，就会补一条 NG 行，
            // 与"中止不是失败"自相矛盾。放在这里而不是等 Phase 4 再置位，就是为了盖住这段。
            m_nodeRecordWritten = true;
            caller->setOutputData(0, QSharedPointer<DataObject>());
            return true;
        }
        return false;   // 失败路径接管：调用点判失败、走 m_lastNodeSuccess 的正常收口
    }

    // 出口结果 → 调用点输出端口 0。executeNode(caller) 在 execute() 返回后统一
    // 读取输出端口写缓存/发信号，下游由此拿到数据（与普通算子同一出口，无特殊路径）。
    ConstDataObjectPtr out;
    {
        QMutexLocker cacheLock(&m_graphCacheMutex);
        out = m_nodeData.value(outputNode).value(0);
    }
    if (!out)
        out = outputNode->getOutputData(0);
    caller->setOutputData(0, out);
    return true;
}

void FlowExecutor::propagateData(NodeBase *node)
{
    if (!node) {
        return;
    }

    const auto incIt = m_incoming.constFind(node);
    if (incIt != m_incoming.cend()) {
        for (MyProject::Connection *conn : *incIt) {
            if (!conn) {
                continue;
            }
            NodeBase *sourceNode = conn->getSourceNode();
            if (!sourceNode) {
                continue;
            }
            const int sourcePort = conn->getSourcePort();
            const int destPort = conn->getDestinationPort();

            ConstDataObjectPtr data;
            {
                // S1 Stage 1b：读上游缓存入锁（端口回退取值走端口自身的锁，放在图锁之外）
                QMutexLocker cacheLock(&m_graphCacheMutex);
                if (m_nodeData.contains(sourceNode) && m_nodeData[sourceNode].contains(sourcePort)) {
                    data = m_nodeData[sourceNode][sourcePort];
                }
            }
            if (!data) {
                data = sourceNode->getOutputData(sourcePort);
            }
            // WS-21：不再在传播时改写已发布对象的来源信息（发布点已写好，发布后只读）。
            // 显式传播（含空值）：每轮覆盖下游旧输入，避免上一轮数据进入本轮检测（E2）
            {
                // S1 Stage 1b：写下游缓存入锁（setInputData 走端口自身的锁，放在图锁之外）
                QMutexLocker cacheLock(&m_graphCacheMutex);
                m_nodeData[node][destPort] = data;
            }
            node->setInputData(destPort, data);
        }
    }

    // B2 单输入契约：逻辑输入槽的订阅数据注入。
    // 槽没有画布端口，数据不进连线通道，但仍写同一个 m_inputData 下标，
    // 算子实现（m_inputData[1] 等）不需要知道"连进来的还是订阅来的"。
    const QMap<int, NodeBase::InputBinding> bindings = node->inputBindings();
    // 未订阅的逻辑槽显式清空：界面刚删掉订阅时，上一轮的掩膜/图像2 不能继续留在 m_inputData 里。
    for (int slot = node->inputPorts().size(); slot < node->logicalInputPortCount(); ++slot) {
        if (bindings.contains(slot))
            continue;
        {
            QMutexLocker cacheLock(&m_graphCacheMutex);
            m_nodeData[node][slot] = nullptr;
        }
        node->setInputData(slot, nullptr);
    }
    for (auto it = bindings.constBegin(); it != bindings.constEnd(); ++it) {
        const int slot = it.key();
        const int sourceModuleId = it.value().sourceModuleId;
        const int sourcePort = it.value().sourcePort;
        NodeBase *sourceNode = m_nodesByModuleId.value(sourceModuleId, nullptr);

        ConstDataObjectPtr data;
        if (sourceNode) {
            {
                // 与连线路径同一读法：优先执行器缓存（本轮已执行源的最坏情况也覆盖），
                // 缓存没有时回落到源端口。两段分开取锁，避免在锁内做会再取锁的调用。
                QMutexLocker cacheLock(&m_graphCacheMutex);
                if (m_nodeData.contains(sourceNode) && m_nodeData[sourceNode].contains(sourcePort)) {
                    data = m_nodeData[sourceNode][sourcePort];
                }
            }
            if (!data) {
                data = sourceNode->getOutputData(sourcePort);
            }
        }
        if (!data && sourceNode) {
            VFP_EXEC_DEBUG << "订阅输入为空，节点" << node->name() << "槽" << slot
                           << "源" << sourceNode->name() << "端口" << sourcePort;
        }
        {
            QMutexLocker cacheLock(&m_graphCacheMutex);
            m_nodeData[node][slot] = data;   // 显式覆盖（含空值），杜绝上一轮数据残留
        }
        node->setInputData(slot, data);
    }
}

void FlowExecutor::resetState()
{
    {
        // S1 Stage 1b：重启清空缓存入锁
        //
        // E2（2026-09-25 更正）：原注释写"m_validOutputs 不在清除之列——由轮首剪枝处理"，该说法不成立：
        // rebuildIncomingIndex 的剪枝只摘除"**已不在场景**"的节点条目，仍活着的节点会带着上一轮的
        // "输出有效"位跨过这次重启，而它的 m_nodeData 刚刚被整表清空。整表清空 ⇒ 整表撤销。
        QMutexLocker cacheLock(&m_graphCacheMutex);
        m_nodeData.clear();
        m_validOutputs.clear();
        m_nodeOutputVars.clear();   // 重新启动清空变量缓存，避免引用上一轮数值（P2）
    }
    m_executionQueue.clear();

    // 轮首钩子（2026-10-28）：让"按批次累计"的节点（流水线计数器等）在新一次执行开始时复位。
    // 放在 resetState 里而不是 executeNode 里——后者每帧都调，计数器会被清成 0。
    // OP-034：不读 m_scene，改借存活控制块取当值场景（块锁是叶子锁，锁序 m_mutex → 块锁 →
    // 场景图锁）。调用方 startExecutionLocked 已持 m_mutex，故此处直接读 m_aliveBlock。
    const std::shared_ptr<FlowSceneAliveBlock> block = m_aliveBlock;
    if (block) {
        FlowSceneAliveBlock::CaptureTicket ticket = block->acquireForCapture();
        FlowScene *scene = ticket.alive() ? ticket.scene() : nullptr;
        if (scene) {
            const QList<NodeBase *> all = scene->nodes();
            for (NodeBase *n : all) {
                if (n) {
                    // 启动清零不得与仍在收尾的旧 worker 或 GUI 自动预览重叠。
                    QMutexLocker nodeExecutionLocker(&n->executionMutex());
                    n->onRoundStart();
                    n->resetRoundState();
                }
            }
        }
    }
}

void FlowExecutor::reconcileSendFailureBaseline(bool deferred, bool drained, int currentCount,
                                                 int *baseline, bool *deferredOut)
{
    if (!baseline || !deferredOut)
        return;
    // AH2e：无论是否 deferred/排空成功，轮首必须以当前计数重取基线并清掉 deferred。
    // 沿用旧基线会让上一轮的迟到失败在本轮差值里再算一次；排空超时本轮已有告警。
    // 具名失败已改由按轮身份桶结算；这里的基线只用于无身份的局部/手工发送。
    Q_UNUSED(deferred);
    Q_UNUSED(drained);
    *baseline = currentCount;
    *deferredOut = false;
}

FlowRuntimeStats FlowExecutor::runtimeStats() const
{
    QMutexLocker locker(&m_statsMutex);
    FlowRuntimeStats snapshot = m_stats;
    // 采样放在查询侧：避免每轮都做系统调用，同时保证任何时刻取到的
    // 句柄数/内存都是查询时刻的值（长跑诊断关心的是"现在多少"）
    snapshot.sampleProcessResources();
    return snapshot;
}

void FlowExecutor::resetRuntimeStats()
{
    QMutexLocker locker(&m_statsMutex);
    m_stats.reset();
}

void FlowExecutor::setStatsLogIntervalMs(int ms)
{
    QMutexLocker locker(&m_statsMutex);
    m_statsLogIntervalMs = qMax(0, ms);
}

void FlowExecutor::recordNodeSkipped(NodeBase *node, const QString &reason)
{
    if (!node) {
        return;
    }
    // 被显式跳过即视为“已处置”：主遍历/控制节点边界不再二次记录。
    // 否则未激活分支先由 skipInactiveBranch 记“分支未激活”，主遍历又记
    // “由控制节点调度”，同一节点同一轮收到两条 nodeSkipped 且统计双计。
    m_dispatchedNodes.insert(node);
    {
        QMutexLocker locker(&m_statsMutex);
        m_stats.onNodeSkipped(node->fullName());
    }
    // 三态可视化：把"跳过"从统计数字变成 UI 可消费的事件（跨线程排队到界面线程）
    // 跳过 = 第三态（2026-10-28 P3-14）：画布琥珀表示"本轮未执行"，不是绿（成功）
    node->resetRoundState();   // 本轮跳过：不得沿用上一轮的 NG 态
    node->setRunAborted(true);
    emit nodeSkipped(node, reason,
                     m_executionGeneration.load(std::memory_order_acquire));
}

void FlowExecutor::skipInactiveBranch(NodeBase *node)
{
    if (!node)
        return;
    // 显式传播空值：只清执行器缓存不够，propagateData 在缓存缺项时会回落到端口，
    // 因此所有逻辑输出端口也必须一起清空。
    for (int port = 0; port < node->logicalOutputPortCount(); ++port)
        node->setOutputData(port, QSharedPointer<DataObject>());
    {
        QMutexLocker cacheLock(&m_graphCacheMutex);
        m_nodeData[node].clear();
        m_nodeOutputVars[node->moduleId()].clear();
        m_roundModuleVars.remove(node->moduleId());
        m_roundReferenceableModules.remove(node->moduleId());
        m_validOutputs.remove(node);
    }
    recordNodeSkipped(node, QStringLiteral("分支未激活"));
}

void FlowExecutor::recordRoundFinished(qint64 roundMs)
{
    const bool hadFailure = m_roundHadFailure;
    m_roundHadFailure = false;
    m_roundAborted = false;   // 与 hadFailure 同周期复位（worker 线程私有，仅此处写）

    bool shouldLog = false;
    QString line;
    {
        QMutexLocker locker(&m_statsMutex);
        m_stats.onRoundFinished(roundMs, hadFailure);
        if (m_roundProfiling.load(std::memory_order_relaxed))
            m_stats.onRoundSample(roundMs);
        // 首个轮次立即输出一条（便于确认埋点生效），之后按间隔节流
        if (m_statsLogIntervalMs > 0
            && (!m_statsLogTimer.isValid() || m_statsLogTimer.elapsed() >= m_statsLogIntervalMs)) {
            m_stats.sampleProcessResources();
            m_statsLogTimer.start();
            line = m_stats.summary();
            shouldLog = true;
        }
    }
    if (shouldLog) {
        VFP_RUNTIME_INFO.noquote() << QStringLiteral("runtime stats:") << line;
    }
}

bool FlowExecutor::interruptibleSleep(int ms)
{
    // 可取消等待已收进运行上下文块（P2b 期）：状态与取消信号在块内（块的互斥量是叶子），
    // 语义与原来那段逐式同形——停止即醒并返回未完成；暂停期间不扣延时预算；恢复后继续扣。
    return m_runContext->interruptibleSleep(ms);
}

bool FlowExecutor::beginLocalExecution()
{
    QMutexLocker locker(&m_mutex);
    // 与 startExecutionLocked 的判据对称：任一侧先登记，另一侧随后必然看见。
    if (m_roundActive.load(std::memory_order_acquire)
        || m_runContext->state() == ExecutionState::Running
        || m_runContext->state() == ExecutionState::Paused)
        return false;
    if (m_abandoned.load(std::memory_order_acquire)
        || m_runContext->state() == ExecutionState::Error)
        return false;
    ++m_localExecutionCount;
    return true;
}

void FlowExecutor::endLocalExecution()
{
    QMutexLocker locker(&m_mutex);
    if (m_localExecutionCount > 0)
        --m_localExecutionCount;
}

bool FlowExecutor::executeLocalNode(NodeBase *node)
{
    if (!node)
        return false;
    // 取场景存活快照并重建图索引：单算子可能在本轮/上次局部执行之后首次触发，
    // 参数引用校验与 propagateData 都依赖最新的 m_nodesByModuleId / m_incoming。
    std::shared_ptr<FlowSceneAliveBlock> blockCopy;
    {
        QMutexLocker sceneLock(&m_mutex);
        blockCopy = m_aliveBlock;
    }
    QList<SubFlowDef> subFlowDefs;
    FlowScene::GraphSnapshotGuard graphSnapshot = captureViaAliveBlock(blockCopy, &subFlowDefs);
    if (!graphSnapshot.isHeld())
        return false;
    const QList<NodeBase *> nodes = graphSnapshot.snapshot().nodes;
    if (!nodes.contains(node))
        return false;

    m_dispatchedNodes.clear();
    beginRoundParameterSnapshot(nodes);
    m_executionGeneration.fetch_add(1, std::memory_order_acq_rel);
    {
        QMutexLocker cacheLock(&m_graphCacheMutex);
        applyPendingCachePurgesLocked();
        rebuildIncomingIndex(nodes, graphSnapshot.snapshot().connections);
        m_graphParameterRevision = parameterReferenceRevision(nodes);
        // 只清目标节点自己的“本轮值”，上游保留最近一次有效输出供 {模块号.字段} 引用解析；
        // 目标旧值先摘掉，引用自身或执行失败时不能沿用旧结果。
        m_roundModuleVars.remove(node->moduleId());
        m_roundReferenceableModules.remove(node->moduleId());
    }
    collectSubFlowBodies(subFlowDefs, nodes);

    executeNode(node, /*isLastNode=*/true, /*planBackend=*/false, /*persistResult=*/false);
    m_roundHadFailure = false;
    m_roundAborted = false;
    return m_lastNodeSuccess && !m_lastNodeAborted;
}

void FlowExecutor::executeUpTo(NodeBase *endNode)
{
    if (!endNode)
        return;
    // 暂停中不可再起同步执行：否则与仍在挂起的工作线程并发跑同一批节点（双跑写设备算子）。
    const ExecutionState st = getState();
    if (st == ExecutionState::Running || st == ExecutionState::Paused)
        return;
    // 与 worker 轮/手工执行/预览统一闸门：本地执行期间不得再起轮，反之亦然。
    if (!beginLocalExecution())
        return;
    // 仅“执行到此/从此处执行”需要让循环/子流程内部的 Running/Paused 检查按本次
    // 同步操作工作；预览、单算子和本地全部运行不经过这里，状态语义保持原样。
    const ExecutionState stateBeforeLocal = m_runContext->state();
    const bool restoreIdleOrStopped = stateBeforeLocal == ExecutionState::Idle
        || stateBeforeLocal == ExecutionState::Stopped;
    m_userStopRequested.store(false, std::memory_order_release);
    setRunState(ExecutionState::Running);
    const auto localExecutionGuard = qScopeGuard([this, stateBeforeLocal, restoreIdleOrStopped] {
        if (restoreIdleOrStopped
            && m_runContext->state() == ExecutionState::Running
            && !m_userStopRequested.load(std::memory_order_acquire)) {
            setRunState(stateBeforeLocal);
        }
        endLocalExecution();
    });

    // S1：同步执行同样走快照（UI 线程单发；持快照期间删除走墓碑，函数返回即释放）。
    // 段二：借面改走存活控制块（同族同面）；未借到（亡/未绑）＝与「无起点」同形：静默返回。
    // 段三（P1-6）：副本在 m_mutex 内抄后喂票口（发布/拷贝同锁；直传成员＝锁外读 shared_ptr 对象，
    // 与 setFlowScene 的同锁赋值成竞争面）。
    std::shared_ptr<FlowSceneAliveBlock> blockCopy;
    {
        QMutexLocker sceneLock(&m_mutex);
        blockCopy = m_aliveBlock;
    }
    // I 复核：局部执行也必须取子流程定义副本，否则 SubFlowNode 查不到成员集合，
    // 「执行到此 / 从此重算」含子流程调用点时恒报"未定义"（与 run() 同口径）。
    QList<SubFlowDef> subFlowDefs;
    FlowScene::GraphSnapshotGuard graphSnapshot = captureViaAliveBlock(blockCopy, &subFlowDefs);
    if (!graphSnapshot.isHeld())
        return;
    const QList<NodeBase *> nodes = graphSnapshot.snapshot().nodes;
    m_dispatchedNodes.clear();
    beginRoundParameterSnapshot(nodes);
    m_executionGeneration.fetch_add(1, std::memory_order_acq_rel);
    QList<NodeBase *> sorted;
    QString topologyError;
    {
        QMutexLocker cacheLock(&m_graphCacheMutex);
        applyPendingCachePurgesLocked();   // S1 Stage 1b：同步执行入口同样消费待清理登记
        rebuildIncomingIndex(nodes, graphSnapshot.snapshot().connections);
        m_graphParameterRevision = parameterReferenceRevision(nodes);
        if (!topologicalSort(nodes, sorted))
            topologyError = QStringLiteral(
                "局部执行到此处失败：画布连线、逻辑订阅或文本参数引用形成循环依赖。");
        else {
            m_cachedSortedNodes = sorted;
            m_graphStructureDirty = false;
        }
    }
    if (!topologyError.isEmpty()) {
        qWarning().noquote() << topologyError;
        UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
        emit executionError(topologyError, controlSignalSession());
        m_lastNodeSuccess = false;
        return;
    }
    collectSubFlowBodies(subFlowDefs, nodes);

    QSet<NodeBase *> keep;
    std::function<void(NodeBase *)> walkUp = [&](NodeBase *n) {
        if (!n || keep.contains(n))
            return;
        keep.insert(n);
        // B2：订阅绑定也是上游依赖，局部执行必须把订阅源一起带上，
        // 否则目标节点会拿到订阅源上一轮的输出（看起来"改了没生效"）。
        const QMap<int, NodeBase::InputBinding> bindings = n->inputBindings();
        for (const auto &b : bindings) {
            NodeBase *src = m_nodesByModuleId.value(b.sourceModuleId, nullptr);
            if (src && src != n)
                walkUp(src);
        }
        for (int sourceModuleId : referencedModuleIds(n))
            walkUp(m_nodesByModuleId.value(sourceModuleId, nullptr));
        const auto it = m_incoming.constFind(n);
        if (it == m_incoming.cend())
            return;
        for (MyProject::Connection *c : *it) {
            if (c)
                walkUp(c->getSourceNode());
        }
    };
    walkUp(endNode);
    {
        // 集合内节点必须重新产出本轮值；先撤销上一次局部执行的“本轮已执行”标记，
        // 防止拓扑/激活异常时引用校验把旧值当成本轮值。集合外边界上游不在此列，
        // executeFrom 允许显式复用其最近有效输出。
        QMutexLocker cacheLock(&m_graphCacheMutex);
        for (NodeBase *node : keep) {
            if (node) {
                m_roundModuleVars.remove(node->moduleId());
                m_roundReferenceableModules.remove(node->moduleId());
            }
        }
    }
    activateLocalRoots(sorted, keep, nullptr);

    // 控制节点内联调度的成员不能再被局部拓扑遍历直调一次：
    // executeLoop/executeSubFlow 已按迭代/成员顺序执行它们。这里只登记“所属控制节点
    // 也在本次 keep 中”的成员；若用户从循环体/子流程成员本身开始 executeFrom，
    // 所属 LoopNode/调用点不在 keep，仍按普通起点执行，不被误排除。
    QHash<NodeBase *, QList<NodeBase *>> inlineOwners;
    for (NodeBase *controlNode : keep) {
        if (LoopNode *loopNode = qobject_cast<LoopNode *>(controlNode)) {
            for (NodeBase *bodyNode : collectLoopBody(loopNode))
                inlineOwners[bodyNode].append(loopNode);
        } else if (SubFlowNode *caller = qobject_cast<SubFlowNode *>(controlNode)) {
            const QString name = caller->getParam(QStringLiteral("subFlowName")).toString().trimmed();
            for (NodeBase *member : m_subFlowMembers.value(name))
                inlineOwners[member].append(caller);
        }
    }
    QSet<NodeBase *> dispatchedControls;

    for (NodeBase *node : sorted) {
        if (!keep.contains(node))
            continue;
        const auto ownerIt = inlineOwners.constFind(node);
        if (ownerIt != inlineOwners.cend()) {
            bool ownerWillSchedule = false;
            for (NodeBase *owner : ownerIt.value()) {
                if (dispatchedControls.contains(owner) || m_activeNodes.contains(owner)) {
                    ownerWillSchedule = true;
                    break;
                }
            }
            if (ownerWillSchedule) {
                // 调用点可能排在无连线成员之后：尚未派发不等于不执行，
                // 此时必须留给它稍后内联调度，不能提前清值或记跳过。
                continue;
            }
            // 所属循环/调用点本次未激活（例如条件未选中）：内部成员不能保留旧输出。
            skipInactiveBranch(node);
            continue;
        }
        if (!m_activeNodes.contains(node)) {
            skipInactiveBranch(node);
            continue;
        }
        // keep 已沿画布连线和逻辑订阅展开：若终点是子流程成员，其内部上游也在集合中，
        // 必须按拓扑序一起执行，不能再按“由调用点内联调度”跳过。对外部调用点执行
        // executeUpTo(caller) 时，成员不在 keep 中，仍只执行 caller 并由它内联整段定义。
        // OP-033：停止请求可能在局部执行入口前或上一节点返回后到达。
        // 不能只看 m_lastNodeSuccess——中止时它有意为 true（避免被记成节点失败），
        // 若不单独检查中止位，executeUpTo 会继续执行目标之后的节点。
        if (m_userStopRequested.load(std::memory_order_acquire)
            || m_abandoned.load(std::memory_order_acquire))
            break;
        executeNode(node, node == endNode);
        if (!m_lastNodeAborted)
            activateDownstream(node);
        // 与 worker 主循环一致：LoopNode 只执行一次迭代变量/节点本体，循环体由
        // executeLoop 调度；局部 executeUpTo 也不能只跑 LoopNode 而漏掉 body。
        if (LoopNode *loopNode = qobject_cast<LoopNode *>(node)) {
            executeLoop(loopNode, qMax(1, node->getParam(QStringLiteral("loopCount")).toInt()));
        }
        dispatchedControls.insert(node);
        if (m_lastNodeAborted
            || m_userStopRequested.load(std::memory_order_acquire)
            || m_abandoned.load(std::memory_order_acquire))
            break;
        if (!m_lastNodeSuccess && m_stopOnFailure)
            break;
    }

    // 局部执行不写轮级标志、也不与下一轮混批（P2-B）：
    // · 失败位/中止位只对"轮"有意义，而局部执行没有轮末——留着会让下一轮全绿也写 NG / 跳过汇总；
    // · 节点记录当场刷库，否则会被拖到下一轮一起提交、时间戳被记成下一轮。
    m_roundHadFailure = false;
    m_roundAborted = false;
    // 本次若收到停止，保留请求位供 localExecutionGuard 保持 Stopped；
    // 下一次 startExecution/局部入口会在确认可启动后清除，不会跨轮误中止。
    flushPendingResults();
}

void FlowExecutor::executeFrom(NodeBase *startNode)
{
    if (!startNode)
        return;
    // 暂停中不可再起同步执行：否则与仍在挂起的工作线程并发跑同一批节点（双跑写设备算子）。
    const ExecutionState st = getState();
    if (st == ExecutionState::Running || st == ExecutionState::Paused)
        return;
    // 与 executeUpTo 同一闸门。
    if (!beginLocalExecution())
        return;
    const ExecutionState stateBeforeLocal = m_runContext->state();
    const bool restoreIdleOrStopped = stateBeforeLocal == ExecutionState::Idle
        || stateBeforeLocal == ExecutionState::Stopped;
    m_userStopRequested.store(false, std::memory_order_release);
    setRunState(ExecutionState::Running);
    const auto localExecutionGuard = qScopeGuard([this, stateBeforeLocal, restoreIdleOrStopped] {
        if (restoreIdleOrStopped
            && m_runContext->state() == ExecutionState::Running
            && !m_userStopRequested.load(std::memory_order_acquire)) {
            setRunState(stateBeforeLocal);
        }
        endLocalExecution();
    });

    // S1：同步执行同样走快照（UI 线程单发；持快照期间删除走墓碑，函数返回即释放）。
    // 段二：借面改走存活控制块（同族同面）；未借到（亡/未绑）＝与「无起点」同形：静默返回。
    // 段三（P1-6）：副本在 m_mutex 内抄后喂票口（发布/拷贝同锁；直传成员＝锁外读 shared_ptr 对象，
    // 与 setFlowScene 的同锁赋值成竞争面）。
    std::shared_ptr<FlowSceneAliveBlock> blockCopy;
    {
        QMutexLocker sceneLock(&m_mutex);
        blockCopy = m_aliveBlock;
    }
    // I 复核：局部执行也必须取子流程定义副本，否则 SubFlowNode 查不到成员集合，
    // 「执行到此 / 从此重算」含子流程调用点时恒报"未定义"（与 run() 同口径）。
    QList<SubFlowDef> subFlowDefs;
    FlowScene::GraphSnapshotGuard graphSnapshot = captureViaAliveBlock(blockCopy, &subFlowDefs);
    if (!graphSnapshot.isHeld())
        return;
    const QList<NodeBase *> nodes = graphSnapshot.snapshot().nodes;
    m_dispatchedNodes.clear();
    beginRoundParameterSnapshot(nodes);
    m_executionGeneration.fetch_add(1, std::memory_order_acq_rel);
    QList<NodeBase *> sorted;
    QString topologyError;
    {
        QMutexLocker cacheLock(&m_graphCacheMutex);
        applyPendingCachePurgesLocked();   // S1 Stage 1b：同步执行入口同样消费待清理登记
        rebuildIncomingIndex(nodes, graphSnapshot.snapshot().connections);
        m_graphParameterRevision = parameterReferenceRevision(nodes);
        if (!topologicalSort(nodes, sorted))
            topologyError = QStringLiteral(
                "局部从此处执行失败：画布连线、逻辑订阅或文本参数引用形成循环依赖。");
        else {
            m_cachedSortedNodes = sorted;
            m_graphStructureDirty = false;
        }
    }
    if (!topologyError.isEmpty()) {
        qWarning().noquote() << topologyError;
        UiEventProfiler::noteEmit(this, UiEventKinds::ExecutionError);
        emit executionError(topologyError, controlSignalSession());
        m_lastNodeSuccess = false;
        return;
    }
    collectSubFlowBodies(subFlowDefs, nodes);

    QSet<NodeBase *> keep;
    std::function<void(NodeBase *)> walkDown = [&](NodeBase *n) {
        if (!n || keep.contains(n))
            return;
        keep.insert(n);
        // B2：通过订阅绑定消费本节点输出的下游，也算"下游"，必须一并重算。
        for (NodeBase *candidate : m_nodesByModuleId) {
            if (!candidate || candidate == n)
                continue;
            const QMap<int, NodeBase::InputBinding> bindings = candidate->inputBindings();
            for (const auto &b : bindings) {
                if (b.sourceModuleId == n->moduleId()) {
                    walkDown(candidate);
                    break;
                }
            }
        }
        const auto referenceIt = m_paramReferenceConsumers.constFind(n);
        if (referenceIt != m_paramReferenceConsumers.cend()) {
            for (NodeBase *consumer : *referenceIt)
                walkDown(consumer);
        }
        const auto it = m_outgoing.constFind(n);
        if (it == m_outgoing.cend())
            return;
        for (MyProject::Connection *c : *it) {
            if (c)
                walkDown(c->getDestinationNode());
        }
    };
    walkDown(startNode);
    {
        QMutexLocker cacheLock(&m_graphCacheMutex);
        for (NodeBase *node : keep) {
            if (node) {
                m_roundModuleVars.remove(node->moduleId());
                m_roundReferenceableModules.remove(node->moduleId());
            }
        }
    }
    activateLocalRoots(sorted, keep, startNode);

    // 与 executeUpTo 同口径：仅当控制节点也在本次下游集合中时，其内部成员已由
    // executeLoop/executeSubFlow 内联执行，拓扑遍历不得重复直调。从成员自身开始时
    // 控制节点不在 keep，成员仍由下面的普通局部路径执行。
    QHash<NodeBase *, QList<NodeBase *>> inlineOwners;
    for (NodeBase *controlNode : keep) {
        if (LoopNode *loopNode = qobject_cast<LoopNode *>(controlNode)) {
            for (NodeBase *bodyNode : collectLoopBody(loopNode))
                inlineOwners[bodyNode].append(loopNode);
        } else if (SubFlowNode *caller = qobject_cast<SubFlowNode *>(controlNode)) {
            const QString name = caller->getParam(QStringLiteral("subFlowName")).toString().trimmed();
            for (NodeBase *member : m_subFlowMembers.value(name))
                inlineOwners[member].append(caller);
        }
    }
    QSet<NodeBase *> dispatchedControls;

    // 末节点判定的修正：isLastNode 只用来决定"是否把执行结果推到预览"，
    // 它应当是**本次实际执行的最后一个节点**（keep 集合的末端），而不是整张图的拓扑末端。
    // 此前传 sorted.last()，导致「执行到此/重算下游」这类局部执行永远不满足条件，
    // 结果算完了但预览不刷新（表现为"点了没反应"）。
    NodeBase *lastKept = nullptr;
    for (NodeBase *node : sorted) {
        if (!keep.contains(node) || inlineOwners.contains(node))
            continue;
        lastKept = node;
    }

    for (NodeBase *node : sorted) {
        if (!keep.contains(node))
            continue;
        const auto ownerIt = inlineOwners.constFind(node);
        if (ownerIt != inlineOwners.cend()) {
            bool ownerWillSchedule = false;
            for (NodeBase *owner : ownerIt.value()) {
                if (dispatchedControls.contains(owner) || m_activeNodes.contains(owner)) {
                    ownerWillSchedule = true;
                    break;
                }
            }
            if (ownerWillSchedule)
                continue;
            skipInactiveBranch(node);
            continue;
        }
        if (!m_activeNodes.contains(node)) {
            skipInactiveBranch(node);
            continue;
        }
        // 与 executeUpTo 同口径：startNode 是成员时，keep 已沿内部边/订阅包含其下游，
        // 不能把这些成员留给并不会在本次局部遍历中出现的调用点调度。
        // OP-033：与 executeUpTo 同一中止边界。停止发生在起点或上游节点时，
        // 不得继续把下游节点跑完，更不能把清空的输出重新计算成“本轮结果”。
        if (m_userStopRequested.load(std::memory_order_acquire)
            || m_abandoned.load(std::memory_order_acquire))
            break;
        executeNode(node, node == lastKept);
        if (!m_lastNodeAborted)
            activateDownstream(node);
        // 同 executeUpTo/worker：局部从 LoopNode 或其上游重算也必须执行循环体。
        if (LoopNode *loopNode = qobject_cast<LoopNode *>(node)) {
            executeLoop(loopNode, qMax(1, node->getParam(QStringLiteral("loopCount")).toInt()));
        }
        dispatchedControls.insert(node);
        if (m_lastNodeAborted
            || m_userStopRequested.load(std::memory_order_acquire)
            || m_abandoned.load(std::memory_order_acquire))
            break;
        if (!m_lastNodeSuccess && m_stopOnFailure)
            break;
    }

    // 局部执行不写轮级标志、也不与下一轮混批（P2-B，同 executeUpTo）
    m_roundHadFailure = false;
    m_roundAborted = false;
    // 同 executeUpTo：保留本次停止请求到守卫完成状态恢复。
    flushPendingResults();
}

void FlowExecutor::invalidateDownstreamOf(NodeBase *startNode)
{
    if (!startNode) {
        return;
    }

    // 运行/暂停中不得触碰执行器缓存：缓存由执行线程独占使用，界面线程清空会与之
    // 竞争（QMap/QHash 结构破坏 → 随机崩溃或把旧数据喂给算子）。此场景跳过作废
    // 是安全的：下次 startExecution 的 resetState 会整体清缓存。
    {
        QMutexLocker stateLock(&m_mutex);
        if (m_runContext->state() == ExecutionState::Running || m_runContext->state() == ExecutionState::Paused) {
            VFP_DEBUG << "invalidateDownstreamOf ignored: flow is running/paused";
            return;
        }
    }

    // 沿出边做传递闭包，收集 startNode 自身及其全部下游。
    // m_outgoing 由 rebuildIncomingIndex() 构建，受 m_graphCacheMutex 保护。
    QSet<NodeBase *> affected;
    // S1：本次索引重建 + 下游遍历期间持一份拓扑快照（函数返回即释放），
    // 避免遍历 m_outgoing 时节点/连边被并发析构（删除会走墓碑延迟到快照释放）。
    FlowScene::GraphSnapshotGuard graphSnapshot;
    // 段三（P1-6）：副本在 m_mutex 内抄；但必须在取图缓存锁**之前**抄完。
    // resetState 的既有次序是 m_mutex→m_graphCacheMutex，若这里持图锁再取 m_mutex
    // 会与该次序成 ABBA（启动线程持 m_mutex 等图锁，本线程持图锁等 m_mutex）。
    std::shared_ptr<FlowSceneAliveBlock> blockCopy;
    {
        QMutexLocker sceneLock(&m_mutex);
        blockCopy = m_aliveBlock;
    }
    {
        QMutexLocker graphLocker(&m_graphCacheMutex);
        // 图结构有变更（撤销/删除节点等）时 m_outgoing 可能仍指向已释放的连接/节点，
        // 直接遍历会踩悬垂指针——先按当前场景重建索引（含缓存剪枝），再遍历。
        if (m_graphStructureDirty) {
            // 段二：借面改走存活控制块（同族同面）；未借到走 else 分支＝旧"无场景"行为原样保留
            //（清缓存并标清洁；场景亡后不再重建、留给下次在世重建）。
            graphSnapshot = captureViaAliveBlock(blockCopy);
            if (graphSnapshot.isHeld()) {
                const QList<NodeBase *> &snapNodes = graphSnapshot.snapshot().nodes;
                beginRoundParameterSnapshot(snapNodes);
                rebuildIncomingIndex(snapNodes, graphSnapshot.snapshot().connections);
                QList<NodeBase *> sorted;
                if (topologicalSort(snapNodes, sorted))
                    m_cachedSortedNodes = sorted;
                m_graphStructureDirty = false;
            } else {
                m_incoming.clear();
                m_outgoing.clear();
                m_cachedSortedNodes.clear();
                m_loopBodyNodes.clear();
                m_subFlowBodyNodes.clear();
                m_subFlowMembers.clear();
                m_subFlowIOs.clear();
                m_graphStructureDirty = false;
            }
        }
        QQueue<NodeBase *> queue;
        queue.enqueue(startNode);
        affected.insert(startNode);
        while (!queue.isEmpty()) {
            NodeBase *cur = queue.dequeue();
            const auto it = m_outgoing.constFind(cur);
            if (it == m_outgoing.cend()) {
                continue;
            }
            for (MyProject::Connection *conn : *it) {
                NodeBase *dst = conn ? conn->getDestinationNode() : nullptr;
                if (dst && !affected.contains(dst)) {
                    affected.insert(dst);
                    queue.enqueue(dst);
                }
            }
        }
    }

    // 逐节点清空输出端口数据（节点自身的端口锁，与主遍历清理时同一用法）。
    for (NodeBase *n : affected) {
        if (!n) {
            continue;
        }
        // setOutputData 以「输出端口索引」为参数（与主遍历清理缓存时的用法一致）
        const QList<Port *> outPorts = n->outputPorts();
        for (int i = 0; i < outPorts.size(); ++i) {
            n->setOutputData(i, QSharedPointer<DataObject>());
        }
    }

    // 三类执行缓存统一入锁（2026-10-25 复核 P3-2）：头文件写明 m_nodeData /
    // m_nodeOutputVars / m_validOutputs 受 m_graphCacheMutex 保护，而这里此前在锁外清——
    // 与执行线程的缓存写入不是同一套纪律。状态检查只挡住了 Running/Paused 这个窗口，
    // 纪律仍应一致。
    {
        QMutexLocker cacheLock(&m_graphCacheMutex);
        for (NodeBase *n : affected) {
            if (!n) {
                continue;
            }
            m_nodeData[n].clear();
            m_nodeOutputVars[n->moduleId()].clear();
            // 同时判为失效：否则局部执行会把"已被作废的输出"当成可复用结果（数据其实是空的/旧的）
            m_validOutputs.remove(n);
        }
    }
}
