#include <QElapsedTimer>
#include <QThread>
#include "CommunicationNodeBase.h"
#include "FlowExecutor.h"
#include <atomic>
#include "DataObject.h"
#include <QWidget>
#include <QVBoxLayout>
#include <QLabel>

CommunicationNodeBase::CommunicationNodeBase(QObject *parent)
    : HalconNode(parent)
{
    // 发送请求强制队列投递：SendDataNode 在流程线程调用 sendData，
    // socket/串口 write 必须在节点所属线程（GUI 线程）执行，避免跨线程不安全访问
    connect(this, &CommunicationNodeBase::sendRequested,
            this, &CommunicationNodeBase::handleSendRequested, Qt::QueuedConnection);
    // 关闭代次只识别“已连接请求入队后是否发生断链”。各协议只在真正连接过时发
    // connectionClosed；未连接请求由 CommunicationManager 提前拒绝，不依赖这里。
    // connectionOpened 不递增，避免“已置连接态、尚未发 opened”窗口中的新请求被误伤。
    connect(this, &CommunicationNodeBase::connectionClosed, this, [this] {
        m_connectionGeneration.fetch_add(1, std::memory_order_acq_rel);
    }, Qt::DirectConnection);
}

void CommunicationNodeBase::init()
{
    HalconNode::init();
    setParamDirect(QStringLiteral("connected"), false);
}

NodeDescriptor CommunicationNodeBase::descriptor() const
{
    NodeDescriptor descriptor = HalconNode::descriptor();
    descriptor.executionThread = NodeExecutionThread::GuiThread;
    return descriptor;
}

namespace {

// r19 复核 P1-11：计数必须**按流程**分桶——进程级静态量会让 A 流程的发送失败把 B 流程
// 的轮次一起判 NG。键用 FlowRunContext 裸指针（流程存活期内唯一；流程销毁后条目失效，
// 由 reset 清理）。
QMutex s_failMutex;
QHash<const void *, int> s_sendWriteFailures;
QHash<const void *, int> s_unattributedSendWriteFailures;
QHash<QString, int> s_roundSendWriteFailures;   // key = flow|runId|roundId
// AH1c：同一流程可能有多笔在途发送，按 key 记引用数并持有上下文，防止排队期间被销毁/地址复用。
QMutex s_liveContextMutex;
QHash<const void *, std::shared_ptr<FlowRunContext>> s_liveSendContexts;
QHash<const void *, int> s_liveSendRefs;
namespace {
QHash<const void *, int> s_pendingSends;   // 按流程统计排队中的发送
int s_totalPendingSends = 0;
qsizetype s_pendingSendBytes = 0;
QMutex s_pendingMutex;
QWaitCondition s_pendingDrained;   // AG2：轮末排空改条件等待，不再 2ms 忙轮询
}   // namespace

QString roundFailureKey(const vfp::domain::SendToken &token)
{
    return QStringLiteral("%1|%2|%3")
        .arg(reinterpret_cast<quintptr>(token.flow))
        .arg(token.runId)
        .arg(token.roundId);
}

void bumpTokenFailure(const vfp::domain::SendToken &token)
{
    QMutexLocker<QMutex> locker(&s_failMutex);
    ++s_sendWriteFailures[token.flow];
    if (!token.hasRoundIdentity()) {
        ++s_unattributedSendWriteFailures[token.flow];
        return;   // 局部/手工发送不伪造轮次，只保留流程级与无身份增量计数
    }
    ++s_roundSendWriteFailures[roundFailureKey(token)];
}

}   // namespace

int CommunicationNodeBase::sendWriteFailureCount(const void *flow)
{
    QMutexLocker<QMutex> locker(&s_failMutex);
    return s_sendWriteFailures.value(flow, 0);
}

int CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(const void *flow)
{
    QMutexLocker<QMutex> locker(&s_failMutex);
    return s_unattributedSendWriteFailures.value(flow, 0);
}

void CommunicationNodeBase::resetSendWriteFailureCount(const void *flow)
{
    {
        QMutexLocker<QMutex> locker(&s_failMutex);
        if (flow) {
            s_sendWriteFailures.remove(flow);
            s_unattributedSendWriteFailures.remove(flow);
        } else {
            s_sendWriteFailures.clear();
            s_unattributedSendWriteFailures.clear();
        }
    }
    // 总计数重置同时意味着测试/执行器隔离：该流程的轮次明细也不能残留。
    resetRoundSendWriteFailures(flow);
}

int CommunicationNodeBase::sendWriteFailureCountForRound(const void *flow, const QString &runId,
                                                         quint64 roundId)
{
    if (runId.isEmpty() || roundId == 0)
        return 0;
    vfp::domain::SendToken token;
    token.flow = flow;
    token.runId = runId;
    token.roundId = roundId;
    QMutexLocker<QMutex> locker(&s_failMutex);
    return s_roundSendWriteFailures.value(roundFailureKey(token), 0);
}

void CommunicationNodeBase::resetRoundSendWriteFailures(const void *flow)
{
    QMutexLocker<QMutex> locker(&s_failMutex);
    if (!flow) {
        s_roundSendWriteFailures.clear();
        return;
    }
    const QString prefix = QString::number(reinterpret_cast<quintptr>(flow)) + QLatin1Char('|');
    for (auto it = s_roundSendWriteFailures.begin(); it != s_roundSendWriteFailures.end();) {
        if (it.key().startsWith(prefix))
            it = s_roundSendWriteFailures.erase(it);
        else
            ++it;
    }
}

void CommunicationNodeBase::recordSendFailure(const vfp::domain::SendToken &token)
{
    bumpTokenFailure(token);
}

std::shared_ptr<CommunicationNodeBase::SendReservation>
CommunicationNodeBase::reserveSend(const std::shared_ptr<FlowRunContext> &flow,
                                   const vfp::domain::SendToken &requestToken)
{
    const vfp::domain::SendToken token = vfp::domain::SendToken::forRequest(flow, requestToken);
    auto guard = std::shared_ptr<SendReservation>(new SendReservation(flow, token));
    if (!tryBumpSendPending(token.flow)) {
        recordSendFailure(token);
        return {};
    }
    guard->m_reserved = true;
    return guard;
}

CommunicationNodeBase::SendReservation::~SendReservation()
{
    if (m_reserved) {
        if (!m_completed)
            recordSendFailure(m_token);
        dropSendPending(m_token.flow);
    }
}

bool CommunicationNodeBase::tryBumpSendPending(const void *flow, qsizetype bytes)
{
    QMutexLocker<QMutex> lock(&s_pendingMutex);
    if (bytes < 0 || bytes > kMaxSendBytes
        || s_pendingSends.value(flow) >= kMaxPendingSendsPerFlow
        || s_totalPendingSends >= kMaxPendingSends
        || bytes > kMaxPendingSendBytes - s_pendingSendBytes)
        return false;
    ++s_pendingSends[flow];
    ++s_totalPendingSends;
    s_pendingSendBytes += bytes;
    return true;
}

void CommunicationNodeBase::dropSendPending(const void *flow, qsizetype bytes)
{
    QMutexLocker<QMutex> lock(&s_pendingMutex);
    auto it = s_pendingSends.find(flow);
    if (it != s_pendingSends.end()) {
        --s_totalPendingSends;
        s_pendingSendBytes -= bytes;
        if (--it.value() <= 0) {
            s_pendingSends.erase(it);
            s_pendingDrained.wakeAll();
        }
    }
}

void CommunicationNodeBase::retainSendContext(const vfp::domain::SendToken &token,
                                              const std::shared_ptr<FlowRunContext> &ctx,
                                              qsizetype bytes, quint64 connectionGeneration)
{
    const void *flow = token.flow;
    // AH1g：无流程上下文的请求（key 为 nullptr）也要计入本地持有表，析构时才能销 pending。
    {
        QMutexLocker heldLocker(&m_heldKeysMutex);
        ++m_heldSendKeys[flow];
        m_heldSendTokens[flow].append(token);
        m_heldSendGenerations[flow].append(connectionGeneration);
        m_heldSendBytes[flow] += bytes;
    }
    if (!flow || !ctx)
        return;
    {
        QMutexLocker locker(&s_liveContextMutex);
        ++s_liveSendRefs[flow];
        s_liveSendContexts[flow] = ctx;
    }
}

void CommunicationNodeBase::releaseSendContext(const void *flow, qsizetype bytes,
                                               const vfp::domain::SendToken &token,
                                               quint64 connectionGeneration)
{
    {
        QMutexLocker heldLocker(&m_heldKeysMutex);
        auto held = m_heldSendKeys.find(flow);
        if (held == m_heldSendKeys.end())
            return;
        auto tokens = m_heldSendTokens.find(flow);
        if (tokens != m_heldSendTokens.end()) {
            auto generations = m_heldSendGenerations.find(flow);
            for (int i = 0; i < tokens->size(); ++i) {
                const bool generationMatches = generations == m_heldSendGenerations.end()
                    || (i < generations->size() && generations->at(i) == connectionGeneration);
                if (generationMatches && tokens->at(i).flow == flow
                    && tokens->at(i).runId == token.runId
                    && tokens->at(i).roundId == token.roundId) {
                    tokens->removeAt(i);
                    if (generations != m_heldSendGenerations.end() && i < generations->size())
                        generations->removeAt(i);
                    break;
                }
            }
        }
        m_heldSendBytes[flow] -= bytes;
        if (--held.value() <= 0) {
            m_heldSendKeys.erase(held);
            m_heldSendBytes.remove(flow);
            m_heldSendTokens.remove(flow);
            m_heldSendGenerations.remove(flow);
        }
    }
    if (!flow)
        return;   // 空 key 请求只在本地表记账，没有全局上下文引用
    QMutexLocker locker(&s_liveContextMutex);
    auto it = s_liveSendRefs.find(flow);
    if (it == s_liveSendRefs.end())
        return;
    if (--it.value() <= 0) {
        s_liveSendRefs.erase(it);
        s_liveSendContexts.remove(flow);
    }
}

CommunicationNodeBase::~CommunicationNodeBase()
{
    // AH1e：先在同一把锁下取出并清空本地引用表，避免结算线程再写它。
    QHash<const void *, int> held;
    QHash<const void *, qsizetype> heldBytes;
    QHash<const void *, QList<vfp::domain::SendToken>> heldTokens;
    {
        QMutexLocker heldLocker(&m_heldKeysMutex);
        held = m_heldSendKeys;
        m_heldSendKeys.clear();
        heldBytes.swap(m_heldSendBytes);
        heldTokens.swap(m_heldSendTokens);
        m_heldSendGenerations.clear();
    }
    // AH1f：排队事件随接收方销毁而丢弃，槽不会运行——必须替这些请求销掉 pending，
    // 否则相关流程的 waitSendDrain 永远超时、轮次持续判 NG。
    for (auto it = held.constBegin(); it != held.constEnd(); ++it) {
        const QList<vfp::domain::SendToken> tokens = heldTokens.value(it.key());
        for (int i = 0; i < it.value(); ++i) {
            vfp::domain::SendToken token = tokens.value(i);
            token.flow = it.key();
            recordSendFailure(token);
            dropSendPending(it.key(), i == 0 ? heldBytes.value(it.key()) : 0);
        }
        QMutexLocker locker(&s_liveContextMutex);
        auto ref = s_liveSendRefs.find(it.key());
        if (ref == s_liveSendRefs.end())
            continue;
        for (int i = 0; i < it.value() && ref.value() > 0; ++i)
            --ref.value();
        if (ref.value() <= 0) {
            s_liveSendRefs.erase(ref);
            s_liveSendContexts.remove(it.key());
        }
    }
}

int CommunicationNodeBase::pendingSendCount(const void *flow)
{
    QMutexLocker<QMutex> lock(&s_pendingMutex);
    return s_pendingSends.value(flow, 0);
}

bool CommunicationNodeBase::waitSendDrain(const void *flow, int timeoutMs)
{
    // AG2：轮末有界等待改为条件变量——原实现每 2ms 醒来查一次计数，
    // 在 2000ms 上限下最多空转 1000 次；写完即唤醒，既不忙等也不超过上限。
    QMutexLocker<QMutex> lock(&s_pendingMutex);
    QElapsedTimer t;
    t.start();
    while (s_pendingSends.value(flow, 0) > 0) {
        const qint64 remain = qint64(timeoutMs) - t.elapsed();
        if (remain <= 0)
            return false;
        s_pendingDrained.wait(&s_pendingMutex, static_cast<unsigned long>(remain));
    }
    return true;
}

void CommunicationNodeBase::handleSendRequested(const QByteArray &data, const QString &runId,
                                                 quint64 roundId, const void *flowKey,
                                                 quint64 connectionGeneration)
{
    // AH1：入队时冻结的 key 全程随事件走，绝不重读可能被别的流程覆盖的成员。
    m_activeSendFlow.store(flowKey, std::memory_order_release);
    m_activeSendRunId = runId;
    m_activeSendRoundId = roundId;
    m_handlingSend = true;
    const vfp::domain::SendToken requestToken{flowKey, runId, roundId};
    try {
        if (connectionGeneration != m_connectionGeneration.load(std::memory_order_acquire)) {
            // 不做自动重放：请求可能是动作命令，无法确认旧连接是否已收到/执行。
            // 按原轮身份记失败，由上层决定是否在新连接上重新发起业务操作。
            recordSendFailure(requestToken);
            emit communicationError(QStringLiteral(
                "发送期间连接已断开或重建，旧报文已丢弃且未在新连接上重发"));
        } else {
        // Keep the compatibility parameter update on the node's owning thread.
        setParam(QStringLiteral("sendData"), QString::fromLatin1(data));
        onSendRequested(data);                // 子类实现（串口/网络…）
        }
    } catch (...) {
        noteSendWriteFailure(QStringLiteral("异步发送异常，报文未能完成本地写入"));
    }
    m_handlingSend = false;
    m_activeSendFlow.store(nullptr, std::memory_order_release);
    m_activeSendRunId.clear();
    m_activeSendRoundId = 0;
    dropSendPending(flowKey, data.size());     // 无论成败都销入队时的那条
    releaseSendContext(flowKey, data.size(), requestToken, connectionGeneration);  // AH1c：释放排队期间持有的上下文
}

void CommunicationNodeBase::noteSendWriteFailure(const QString &why)
{
    // 异步发送路径用活动 key；同步寄存器写入等没有活动发送时仍走原有归属回退。
    const void *key = activeSendFlow();
    // 排队异步发送的身份随请求冻结；寄存器同步写没有 m_handlingSend 上下文，
    // 必须读取当前流程的 runId/roundId，不能只记流程总桶，否则轮末按轮查询会漏账。
    vfp::domain::SendToken token;
    if (m_handlingSend) {
        token.flow = key;
        token.runId = m_activeSendRunId;
        token.roundId = m_activeSendRoundId;
    } else {
        token = currentSendToken();
    }
    bumpTokenFailure(token);
    emit communicationError(why);
}

void CommunicationNodeBase::noteSendConfigurationError(const QString &why)
{
    // OP-042：配置错误显式上报，但不进入通信失败桶（桶只统计运行期通信拒绝）。
    setParam(QStringLiteral("lastError"), why);
    emit communicationError(why);
}

void CommunicationNodeBase::run(bool /*autoSwitch*/)
{
    // 直接 run() 不走基类清场：先清掉上一轮遗留输出端口，避免无输入图时残留旧图/旧结果。
    clearAllOutputData();
    // Communication nodes don't process images - pass through
    m_outputImage = m_inputImage;

    if (m_outputImage.IsInitialized()) {
        HalconCpp::HImage output(m_outputImage);
        auto outObj = QSharedPointer<DataObject>::create();
        outObj->setHImage(output);
        setOutputData(0, outObj);
    }
    // 直接 run() 不走基类轮首清场：先作废旧原因，再按本轮连接态写状态；
    // 未连接轮必须留下可读原因，不能只把 moduleStatus 置 false（红灯无原因）。
    m_params.remove(QStringLiteral("lastError"));
    const bool connected = m_connected.load();
    m_params[QStringLiteral("moduleStatus")] = connected;
    if (!connected)
        setParamDirect(QStringLiteral("lastError"), QStringLiteral("通信设备未连接"));
}
