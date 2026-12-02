#include <thread>
#include "FlowExecutorToken.h"

#include "FlowExecutor.h"

#include <QDebug>
#include <QObject>
#include <QThread>

// 执行器生命周期令牌（词条切片 C P3a 期）
// 收尾两分支与界面侧回收件同口径：等待成功即回收；等待超时绝不强杀（硬杀可能卡在图形栈
// 上下文、数据库线程连接或持锁），改为断开信号 ＋ 解除父子 ＋ 挂 finished 自删。

FlowExecutorToken::FlowExecutorToken(FlowExecutor *executor, Finisher finisher)
    : m_owner(executor)
    , m_finisher(std::move(finisher))
{
    if (m_owner) {
        // 解除父子：删除权归令牌（否则父对象析构会与令牌收尾抢同一个本体）。
        m_owner->setParent(nullptr);
    }
}

std::shared_ptr<FlowExecutorToken> FlowExecutorToken::create(FlowExecutor *executor,
                                                             Finisher finisher)
{
    std::shared_ptr<FlowExecutorToken> token =
        std::make_shared<FlowExecutorToken>(executor, std::move(finisher));
    if (executor) {
        executor->setLifetimeToken(token);   // 本体只存弱引用（强持会成环）
    }
    return token;
}

FlowExecutorToken::~FlowExecutorToken()
{
    if (m_disposed)
        return;
    if (m_teardownStarted) {
        // AC2：即使调用方忘了 wait，析构也做一次有界等待并同步收口；
        // 删除不再投递到可能已经停止的事件循环。
        if (m_finishSem && m_finishSem->tryAcquire(1, 1500))
            finalizeBackground();
        return;
    }
    if (!m_owner)
        return;
    FlowExecutor *ex = m_owner;
    m_owner = nullptr;   // 收尾期间令牌不再借出本体
    constexpr int kFinishTimeoutMs = 15000;

    // ── 注入 finisher（测试钉超时分支）：保持同步，改异步会让断言时序失效 ──
    if (m_finisher) {
        const bool joined = m_finisher(ex, kFinishTimeoutMs);
        if (joined) {
            delete ex;
            return;
        }
        abandonBody(ex, kFinishTimeoutMs);
        return;
    }

    // ── 默认路径（r19 P1-13）：短等待内联、长等待挪出 GUI 线程 ──
    // 此前 GUI 线程最多冻 15 秒（切方案/关流程都走这里）。空闲/已停的执行器 300ms 内
    // 一定能收掉，常规关闭仍是同步语义；收不掉的（长节点/硬件等待）交给后台，界面继续可用。
    constexpr int kInlineWaitMs = 300;
    if (ex->joinForDestroy(kInlineWaitMs)) {
        delete ex;
        return;
    }
    startBackgroundCleanup(ex);
}

void FlowExecutorToken::startBackgroundCleanup(FlowExecutor *ex)
{
    m_teardownStarted.store(true, std::memory_order_release);
    m_pendingEx = ex;
    // The token may be destroyed before the detached join finishes. Keep a
    // completion-owned fallback so the executor is still reclaimed on its
    // affinity thread after the worker exits.
    QObject::connect(ex, &QThread::finished, ex, &QObject::deleteLater);
    // 完成信号（r19 P1-15）：shared_ptr 由线程持一份，令牌先销毁也不悬垂
    m_finishSem = std::make_shared<QSemaphore>();
    m_joined = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<QSemaphore> finishSem = m_finishSem;
    std::shared_ptr<std::atomic<bool>> joined = m_joined;
    std::thread([ex, finishSem, joined]() {
        constexpr int kRestMs = 15000 - 300;
        const bool ok = ex->joinForDestroy(kRestMs);
        // AC2：线程里只保留这一处 ex 解引用；结果发布后立即 release，之后不再碰本体。
        // 删除/abandon 由 GUI 侧 finalizeBackground 同步完成——原实现把 delete 投进
        // ex 的 queued 回调，事件循环一停（MainWindow 析构发生在 a.exec() 之后）就永不执行。
        joined->store(ok, std::memory_order_release);
        finishSem->release();
    }).detach();
}

void FlowExecutorToken::finalizeBackground()
{
    if (m_disposed || !m_pendingEx)
        return;
    m_disposed = true;
    FlowExecutor *ex = m_pendingEx;
    m_pendingEx = nullptr;
    if (m_joined && m_joined->load(std::memory_order_acquire))
        delete ex;
    else
        abandonBody(ex, 15000);   // 绝不硬杀：置终态 + finished 自删
}

bool FlowExecutorToken::waitForFinish(int timeoutMs)
{
    // G/流程域复核：MainWindow 在 token.reset() **之前**调本函数——原实现此时
    // m_finishSem 必空（信号量只在析构的 detach 分支里创建），立即返回 true；随后
    // 析构只等 300ms 就 detach 并返回，调用方紧接着 qDeleteAll(m_flowScenes)，
    // 工作线程仍持裸节点指针 ⇒ UAF。这里让本函数自己驱动收尾，而不是空等一个
    // 还不存在的信号量。
    if (m_teardownStarted) {
        if (m_disposed)
            return true;   // AC2：幂等，重复调用不会吞掉别人的信号量
        if (m_finishSem && m_finishSem->tryAcquire(1, timeoutMs)) {
            finalizeBackground();   // GUI 侧同步删除，返回时本体已收口
            return true;
        }
        return false;
    }
    if (!m_owner)
        return true;   // 已经收干净

    FlowExecutor *ex = m_owner;
    if (m_finisher) {
        const bool joined = m_finisher(ex, timeoutMs);
        m_owner = nullptr;
        if (joined) {
            delete ex;
            return true;
        }
        abandonBody(ex, timeoutMs);
        return false;
    }
    const int inlineMs = qMin(300, timeoutMs);
    if (ex->joinForDestroy(inlineMs)) {
        delete ex;
        m_owner = nullptr;
        return true;
    }
    startBackgroundCleanup(ex);
    m_owner = nullptr;   // 避免随后析构再次启动收尾/重复删除
    const int rest = timeoutMs - inlineMs;
    if (rest > 0 && m_finishSem && m_finishSem->tryAcquire(1, rest)) {
        finalizeBackground();
        return true;
    }
    return false;
}

void FlowExecutorToken::abandonBody(FlowExecutor *ex, int timeoutMs)
{
    // 超时仍未退出——绝不 delete（线程析构会硬杀）。先把本体置入**可观测终态**
    //（Error + executionAbandoned + 关键日志），再断开信号并挂 finished 自删。
    const QString why = QStringLiteral(
        "FlowExecutorToken 收尾：执行器工作线程未在 %1ms 内退出，已放弃强杀并转入可观测终态"
        "（进程继续；线程退出后本体自删）。").arg(timeoutMs);
    FlowExecutor::invokeOrderlyStopHook(why);
    ex->markExecutionAbandoned(why);
    ex->disconnect();
    QObject::connect(ex, &QThread::finished, ex, &QObject::deleteLater);
}

