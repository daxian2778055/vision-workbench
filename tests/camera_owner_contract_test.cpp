// OP-040：相机 owner/句柄缓冲生命周期/预览-生产仲裁/关闭排空离线契约与模拟器回归。
// 不连接真实相机/SDK/GUI；故障（断流、在途关闭、旧世代 ticket、缓冲复用）均由契约注入。
#include <QtTest/QtTest>

#include "CameraOwnerContract.h"

#include <atomic>
#include <thread>
#include <vector>

using vfp::domain::CameraConsumerRole;
using vfp::domain::CameraOwnedFrame;
using vfp::domain::CameraOwnerArbiter;
using vfp::domain::SimulatedSdkCamera;

class CameraOwnerContractTest : public QObject
{
    Q_OBJECT
private slots:
    void openRejectsInvalidAndDuplicate();
    void rolesAreMutuallyExclusiveAndReconnectCannotRead();
    void closeStopsInletAndDrainsInFlightReads();
    void closeOnIdleReleasesHandleImmediately();
    void closeCannotDiscardHandleWhileReadInFlight();
    void sdkBufferIsDeepCopiedAndTicketIsOneShot();
    void linkDropRejectsReadsAndRecovers();
    void releaseConsumerRequiresNoInFlightReads();
    void reopenInvalidatesOldGenerationTickets();
    void concurrentCallbacksAndClosePreserveConservation();
};

void CameraOwnerContractTest::openRejectsInvalidAndDuplicate()
{
    CameraOwnerArbiter a(QStringLiteral("CAM_OPEN"));
    QCOMPARE(a.cameraId(), QStringLiteral("CAM_OPEN"));
    QVERIFY(a.state() == CameraOwnerArbiter::State::Closed);

    QVERIFY(!a.open(0));
    QCOMPARE(a.stats().rejectedOpens, quint64(1));
    QVERIFY(a.open(0x1001));
    QVERIFY(a.state() == CameraOwnerArbiter::State::Open);
    QCOMPARE(a.handle(), quintptr(0x1001));
    QCOMPARE(a.generation(), quint64(1));
    QVERIFY(a.isLinkUp());
    QCOMPARE(a.stats().opened, quint64(1));

    // 已打开时重复 open（哪怕新句柄）必须拒绝，不能覆盖当前在会话句柄。
    QVERIFY(!a.open(0x1002));
    QCOMPARE(a.stats().rejectedOpens, quint64(2));
    QCOMPARE(a.handle(), quintptr(0x1001));
    QCOMPARE(a.generation(), quint64(1));
}

void CameraOwnerContractTest::rolesAreMutuallyExclusiveAndReconnectCannotRead()
{
    CameraOwnerArbiter a(QStringLiteral("CAM_ROLE"));
    QVERIFY(a.open(0x2001));

    QVERIFY(!a.acquireConsumer(QString(), CameraConsumerRole::Preview));
    QVERIFY(!a.acquireConsumer(QStringLiteral("empty-role"), CameraConsumerRole::None));
    QVERIFY(a.acquireConsumer(QStringLiteral("preview-ui"), CameraConsumerRole::Preview));
    QVERIFY(a.hasActiveConsumer());
    QCOMPARE(a.activeConsumerId(), QStringLiteral("preview-ui"));
    QVERIFY(a.activeRole() == CameraConsumerRole::Preview);

    // 预览/生产/重连统一仲裁：已有 owner 时其他角色（以及重复申请）拒绝。
    QVERIFY(!a.acquireConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));
    QVERIFY(!a.acquireConsumer(QStringLiteral("preview-ui"), CameraConsumerRole::Preview));
    QVERIFY(!a.acquireConsumer(QStringLiteral("reconnect-1"), CameraConsumerRole::Reconnect));
    QCOMPARE(a.stats().arbitrationRejects, quint64(5));

    // 非当前 owner 或角色不符不能读取。
    const CameraOwnerArbiter::Ticket wrongConsumer =
        a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    const CameraOwnerArbiter::Ticket wrongRole =
        a.beginRead(QStringLiteral("preview-ui"), CameraConsumerRole::Production);
    QVERIFY(!wrongConsumer.isValid());
    QVERIFY(!wrongRole.isValid());
    QCOMPARE(a.stats().rejectedReads, quint64(2));

    // 非 owner 不能代为释放。
    QVERIFY(!a.releaseConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Preview));
    QVERIFY(!a.releaseConsumer(QStringLiteral("preview-ui"), CameraConsumerRole::Production));
    QVERIFY(a.releaseConsumer(QStringLiteral("preview-ui"), CameraConsumerRole::Preview));
    QVERIFY(!a.hasActiveConsumer());
    QVERIFY(a.activeRole() == CameraConsumerRole::None);

    QVERIFY(a.acquireConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));
    QVERIFY(a.releaseConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));

    // 重连角色同样串行化，但不允许读取帧。
    QVERIFY(a.acquireConsumer(QStringLiteral("reconnect-1"), CameraConsumerRole::Reconnect));
    const CameraOwnerArbiter::Ticket reconnectTicket =
        a.beginRead(QStringLiteral("reconnect-1"), CameraConsumerRole::Reconnect);
    QVERIFY(!reconnectTicket.isValid());
    QVERIFY(a.releaseConsumer(QStringLiteral("reconnect-1"), CameraConsumerRole::Reconnect));
    QVERIFY(!a.releaseConsumer(QStringLiteral("reconnect-1"), CameraConsumerRole::Reconnect));
}

void CameraOwnerContractTest::closeStopsInletAndDrainsInFlightReads()
{
    CameraOwnerArbiter a(QStringLiteral("CAM_CLOSE_DRAIN"));
    QVERIFY(a.open(0x3001));
    QVERIFY(a.acquireConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));
    const CameraOwnerArbiter::Ticket t1 = a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    const CameraOwnerArbiter::Ticket t2 = a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    QVERIFY(t1.isValid());
    QVERIFY(t2.isValid());
    QCOMPARE(a.inFlightReads(), 2);

    // 有在途读取：只能进入排空，不能释放句柄。
    QVERIFY(a.beginClose() == CameraOwnerArbiter::CloseStatus::DrainPending);
    QVERIFY(a.state() == CameraOwnerArbiter::State::Draining);
    QCOMPARE(a.handle(), quintptr(0x3001));
    QCOMPARE(a.stats().handleReleases, quint64(0));

    // 入口已停止：新 owner/新读取均拒绝。
    QVERIFY(!a.acquireConsumer(QStringLiteral("preview-ui"), CameraConsumerRole::Preview));
    const CameraOwnerArbiter::Ticket rejected =
        a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    QVERIFY(!rejected.isValid());
    QCOMPARE(a.stats().rejectedReads, quint64(1));

    // 排空期间返回的帧必须丢弃并清空输出，但该在途任务算结束。
    CameraOwnedFrame discarded;
    discarded.bytes = QByteArray("stale");
    discarded.sequence = 99;
    const QByteArray sdkFrame("FRAME-1");
    QVERIFY(a.commitRead(t1, sdkFrame, 1, 1000, discarded)
            == CameraOwnerArbiter::CommitStatus::DrainingDiscarded);
    QVERIFY(discarded.bytes.isEmpty());
    QCOMPARE(discarded.sequence, quint64(0));
    QCOMPARE(a.inFlightReads(), 1);

    // 仍有 1 个在途：finishClose 继续返回 DrainPending，句柄保留。
    QVERIFY(a.finishClose() == CameraOwnerArbiter::CloseStatus::DrainPending);
    QVERIFY(a.state() == CameraOwnerArbiter::State::Draining);
    QCOMPARE(a.handle(), quintptr(0x3001));
    QCOMPARE(a.stats().handleReleases, quint64(0));

    QVERIFY(a.abortRead(t2));
    QCOMPARE(a.inFlightReads(), 0);
    QVERIFY(a.finishClose() == CameraOwnerArbiter::CloseStatus::ClosedNow);
    QVERIFY(a.state() == CameraOwnerArbiter::State::Closed);
    QCOMPARE(a.handle(), quintptr(0));
    QCOMPARE(a.stats().handleReleases, quint64(1));
    QCOMPARE(a.stats().closed, quint64(1));
    QVERIFY(!a.hasActiveConsumer());
    QVERIFY(a.finishClose() == CameraOwnerArbiter::CloseStatus::AlreadyClosed);
    QCOMPARE(a.stats().handleReleases, quint64(1));

    // 关闭后旧 ticket 不能再提交/中止。
    CameraOwnedFrame staleOut;
    QVERIFY(a.commitRead(t1, sdkFrame, 1, 1000, staleOut)
            == CameraOwnerArbiter::CommitStatus::StaleTicket);
    QVERIFY(staleOut.bytes.isEmpty());
    QVERIFY(!a.abortRead(t2));
    QCOMPARE(a.stats().discardedDuringDrain, quint64(1));
    QCOMPARE(a.stats().abortedReads, quint64(1));
    QCOMPARE(a.stats().closeDrainPendingPolls, quint64(2));
}

void CameraOwnerContractTest::closeOnIdleReleasesHandleImmediately()
{
    CameraOwnerArbiter a(QStringLiteral("CAM_IDLE"));
    QVERIFY(a.open(0x4001));

    // 未 beginClose 不得直接 finishClose 释放句柄，状态保持 Open。
    QVERIFY(a.finishClose() == CameraOwnerArbiter::CloseStatus::NotDraining);
    QVERIFY(a.state() == CameraOwnerArbiter::State::Open);
    QCOMPARE(a.handle(), quintptr(0x4001));
    QCOMPARE(a.stats().handleReleases, quint64(0));

    QVERIFY(a.beginClose() == CameraOwnerArbiter::CloseStatus::ClosedNow);
    QVERIFY(a.state() == CameraOwnerArbiter::State::Closed);
    QCOMPARE(a.handle(), quintptr(0));
    QCOMPARE(a.stats().handleReleases, quint64(1));
    QVERIFY(a.beginClose() == CameraOwnerArbiter::CloseStatus::AlreadyClosed);
    QCOMPARE(a.stats().handleReleases, quint64(1));
}

void CameraOwnerContractTest::closeCannotDiscardHandleWhileReadInFlight()
{
    CameraOwnerArbiter a(QStringLiteral("CAM_CLOSE_HOLD"));
    QVERIFY(a.open(0x5001));
    QVERIFY(a.acquireConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));
    const CameraOwnerArbiter::Ticket t =
        a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    QVERIFY(t.isValid());
    QVERIFY(a.beginClose() == CameraOwnerArbiter::CloseStatus::DrainPending);

    // 排空中不得打开新句柄顶替旧会话。
    QVERIFY(!a.open(0x5002));
    QCOMPARE(a.stats().rejectedOpens, quint64(1));
    QCOMPARE(a.handle(), quintptr(0x5001));
    QCOMPARE(a.stats().handleReleases, quint64(0));

    QVERIFY(a.abortRead(t));
    // 在途归零后重复 beginClose 才真正关闭并只释放一次。
    QVERIFY(a.beginClose() == CameraOwnerArbiter::CloseStatus::ClosedNow);
    QCOMPARE(a.stats().handleReleases, quint64(1));
    QVERIFY(a.open(0x5002));
    QCOMPARE(a.generation(), quint64(2));
}

void CameraOwnerContractTest::sdkBufferIsDeepCopiedAndTicketIsOneShot()
{
    SimulatedSdkCamera device(0x6001);
    QCOMPARE(device.handle(), quintptr(0x6001));
    QByteArray payload(64, '\0');
    for (int i = 0; i < payload.size(); ++i)
        payload[i] = static_cast<char>(0x20 + i);
    device.setBuffer(payload);

    CameraOwnerArbiter a(QStringLiteral("CAM_BUF"));
    QVERIFY(a.open(device.handle()));
    QVERIFY(a.acquireConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));
    const CameraOwnerArbiter::Ticket ticket =
        a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    QVERIFY(ticket.isValid());

    CameraOwnedFrame out;
    out.bytes = QByteArray("old");
    QVERIFY(a.commitRead(ticket, device.sdkBuffer(), 42, 123456, out)
            == CameraOwnerArbiter::CommitStatus::Committed);
    QCOMPARE(out.bytes, payload);
    QCOMPARE(out.sequence, quint64(42));
    QCOMPARE(out.timestampMs, qint64(123456));
    QCOMPARE(out.readId, ticket.readId);
    QCOMPARE(out.generation, ticket.generation);
    QVERIFY(out.bytes.constData() != device.sdkBuffer().constData());
    QCOMPARE(a.inFlightReads(), 0);
    QCOMPARE(a.stats().framesCommitted, quint64(1));

    // 模拟回调返回后驱动复用/释放 SDK 缓冲：已交付帧必须保持不变。
    device.poisonBuffer();
    QVERIFY(device.released());
    QCOMPARE(out.bytes, payload);
    device.releaseBuffer();
    QCOMPARE(out.bytes, payload);

    // 同一 ticket 只能提交/中止一次，重复提交不得再次交付或减少在途。
    CameraOwnedFrame replay;
    replay.bytes = QByteArray("stale");
    QVERIFY(a.commitRead(ticket, payload, 42, 123456, replay)
            == CameraOwnerArbiter::CommitStatus::StaleTicket);
    QVERIFY(replay.bytes.isEmpty());
    QVERIFY(!a.abortRead(ticket));
    QCOMPARE(a.stats().framesCommitted, quint64(1));
    QCOMPARE(a.inFlightReads(), 0);

    // 空缓冲 fail-closed：拒绝交付、清空输出，但已结束的在途必须消费。
    const CameraOwnerArbiter::Ticket emptyTicket =
        a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    QVERIFY(emptyTicket.isValid());
    CameraOwnedFrame emptyOut;
    emptyOut.bytes = QByteArray("stale");
    QVERIFY(a.commitRead(emptyTicket, QByteArray(), 7, 77, emptyOut)
            == CameraOwnerArbiter::CommitStatus::EmptyBuffer);
    QVERIFY(emptyOut.bytes.isEmpty());
    QCOMPARE(a.inFlightReads(), 0);
    QCOMPARE(a.stats().emptyBufferRejects, quint64(1));

    // 世代不符的伪造 ticket 拒绝，且不得消费当前真实在途 ticket。
    const CameraOwnerArbiter::Ticket live =
        a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    QVERIFY(live.isValid());
    CameraOwnerArbiter::Ticket forged = live;
    forged.generation = live.generation + 1;
    CameraOwnedFrame forgedOut;
    QVERIFY(a.commitRead(forged, payload, 1, 1, forgedOut)
            == CameraOwnerArbiter::CommitStatus::StaleTicket);
    QCOMPARE(a.inFlightReads(), 1);
    QVERIFY(a.commitRead(live, payload, 2, 2, forgedOut)
            == CameraOwnerArbiter::CommitStatus::Committed);
    QCOMPARE(forgedOut.bytes, payload);
    QCOMPARE(a.stats().staleTicketRejects, quint64(3));
}

void CameraOwnerContractTest::linkDropRejectsReadsAndRecovers()
{
    CameraOwnerArbiter a(QStringLiteral("CAM_LINK"));
    QVERIFY(a.open(0x7001));
    QVERIFY(a.acquireConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));
    const CameraOwnerArbiter::Ticket beforeDrop =
        a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    QVERIFY(beforeDrop.isValid());

    QVERIFY(a.markLinkDown());
    QVERIFY(!a.markLinkDown());   // 重复断流不重复计数
    QVERIFY(!a.isLinkUp());
    const CameraOwnerArbiter::Ticket rejected =
        a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    QVERIFY(!rejected.isValid());
    QCOMPARE(a.stats().rejectedReads, quint64(1));

    // 断流时在途回调仍要结束；提交被丢弃并清空输出，但不得泄漏在途计数。
    CameraOwnedFrame dropped;
    dropped.bytes = QByteArray("stale");
    QVERIFY(a.commitRead(beforeDrop, QByteArray("frame"), 1, 1, dropped)
            == CameraOwnerArbiter::CommitStatus::LinkDownDiscarded);
    QVERIFY(dropped.bytes.isEmpty());
    QCOMPARE(a.inFlightReads(), 0);
    QCOMPARE(a.handle(), quintptr(0x7001));
    QCOMPARE(a.stats().handleReleases, quint64(0));

    QVERIFY(a.markLinkUp());
    QVERIFY(!a.markLinkUp());
    const CameraOwnerArbiter::Ticket recovered =
        a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    QVERIFY(recovered.isValid());
    CameraOwnedFrame out;
    QVERIFY(a.commitRead(recovered, QByteArray("frame-2"), 2, 2, out)
            == CameraOwnerArbiter::CommitStatus::Committed);
    QCOMPARE(out.bytes, QByteArray("frame-2"));
    QCOMPARE(a.stats().linkDrops, quint64(1));
    QCOMPARE(a.stats().linkRecoveries, quint64(1));
    QCOMPARE(a.stats().discardedLinkDown, quint64(1));

    QVERIFY(a.releaseConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));
    QVERIFY(a.beginClose() == CameraOwnerArbiter::CloseStatus::ClosedNow);
}

void CameraOwnerContractTest::releaseConsumerRequiresNoInFlightReads()
{
    CameraOwnerArbiter a(QStringLiteral("CAM_RELEASE"));
    QVERIFY(a.open(0x8001));
    QVERIFY(a.acquireConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));
    const CameraOwnerArbiter::Ticket t =
        a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    QVERIFY(t.isValid());

    // 仍有在途 SDK 调用时，owner 不能先消失。
    QVERIFY(!a.releaseConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));
    QCOMPARE(a.stats().leaseReleaseRejects, quint64(1));
    QVERIFY(a.hasActiveConsumer());

    QVERIFY(a.abortRead(t));
    QVERIFY(a.releaseConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));
    QVERIFY(!a.hasActiveConsumer());
    QVERIFY(a.activeRole() == CameraConsumerRole::None);
    QVERIFY(!a.releaseConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));
    QCOMPARE(a.stats().leaseReleaseRejects, quint64(2));
}

void CameraOwnerContractTest::reopenInvalidatesOldGenerationTickets()
{
    CameraOwnerArbiter a(QStringLiteral("CAM_REOPEN"));
    QVERIFY(a.open(0x9001));
    QCOMPARE(a.generation(), quint64(1));
    QVERIFY(a.acquireConsumer(QStringLiteral("preview-ui"), CameraConsumerRole::Preview));
    const CameraOwnerArbiter::Ticket oldTicket =
        a.beginRead(QStringLiteral("preview-ui"), CameraConsumerRole::Preview);
    QVERIFY(oldTicket.isValid());
    QVERIFY(a.abortRead(oldTicket));
    QVERIFY(a.releaseConsumer(QStringLiteral("preview-ui"), CameraConsumerRole::Preview));
    QVERIFY(a.beginClose() == CameraOwnerArbiter::CloseStatus::ClosedNow);

    QVERIFY(a.open(0x9002));
    QCOMPARE(a.generation(), quint64(2));
    QCOMPARE(a.handle(), quintptr(0x9002));
    QCOMPARE(a.stats().opened, quint64(2));
    QCOMPARE(a.stats().closed, quint64(1));
    QCOMPARE(a.stats().handleReleases, quint64(1));

    QVERIFY(a.acquireConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));
    CameraOwnedFrame staleOut;
    staleOut.bytes = QByteArray("stale");
    QVERIFY(a.commitRead(oldTicket, QByteArray("old-frame"), 1, 1, staleOut)
            == CameraOwnerArbiter::CommitStatus::StaleTicket);
    QVERIFY(staleOut.bytes.isEmpty());
    QVERIFY(!a.abortRead(oldTicket));

    const CameraOwnerArbiter::Ticket newTicket =
        a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
    QVERIFY(newTicket.isValid());
    QCOMPARE(newTicket.generation, quint64(2));
    QVERIFY(newTicket.readId != oldTicket.readId);
    CameraOwnedFrame frame;
    QVERIFY(a.commitRead(newTicket, QByteArray("new-frame"), 2, 2, frame)
            == CameraOwnerArbiter::CommitStatus::Committed);
    QCOMPARE(frame.bytes, QByteArray("new-frame"));
    QCOMPARE(frame.generation, quint64(2));
}

void CameraOwnerContractTest::concurrentCallbacksAndClosePreserveConservation()
{
    CameraOwnerArbiter a(QStringLiteral("CAM_MT"));
    QVERIFY(a.open(0xC001));
    QVERIFY(a.acquireConsumer(QStringLiteral("flow-A"), CameraConsumerRole::Production));

    // 阶段一：链路正常时并发回调全部交付，计数守恒且互不覆盖。
    constexpr int kOpenTasks = 8;
    std::vector<CameraOwnerArbiter::Ticket> openTickets;
    openTickets.reserve(kOpenTasks);
    for (int i = 0; i < kOpenTasks; ++i) {
        const CameraOwnerArbiter::Ticket t =
            a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
        QVERIFY(t.isValid());
        openTickets.push_back(t);
    }
    QCOMPARE(a.inFlightReads(), kOpenTasks);

    std::atomic<int> ready{0};
    std::atomic<int> committed{0};
    std::atomic<int> failed{0};
    std::vector<std::thread> openWorkers;
    for (int i = 0; i < kOpenTasks; ++i) {
        openWorkers.emplace_back([&, i] {
            CameraOwnedFrame frame;
            const QByteArray payload = QByteArray("MT-") + QByteArray::number(i);
            const auto status = a.commitRead(openTickets[i], payload, quint64(i + 1),
                                             qint64(i), frame);
            if (status == CameraOwnerArbiter::CommitStatus::Committed
                && frame.bytes == payload && frame.sequence == quint64(i + 1))
                committed.fetch_add(1, std::memory_order_relaxed);
            else
                failed.fetch_add(1, std::memory_order_relaxed);
        });
    }
    for (auto &worker : openWorkers)
        worker.join();
    QCOMPARE(failed.load(), 0);
    QCOMPARE(committed.load(), kOpenTasks);
    QCOMPARE(a.inFlightReads(), 0);
    QCOMPARE(a.stats().framesCommitted, quint64(kOpenTasks));

    // 阶段二：先领取全部在途票据，主线程 beginClose 后再放行回调。
    constexpr int kDrainTasks = 8;
    std::vector<CameraOwnerArbiter::Ticket> drainTickets;
    drainTickets.reserve(kDrainTasks);
    for (int i = 0; i < kDrainTasks; ++i) {
        const CameraOwnerArbiter::Ticket t =
            a.beginRead(QStringLiteral("flow-A"), CameraConsumerRole::Production);
        QVERIFY(t.isValid());
        drainTickets.push_back(t);
    }
    QCOMPARE(a.inFlightReads(), kDrainTasks);

    std::atomic<bool> go{false};
    std::atomic<int> discarded{0};
    std::atomic<int> aborted{0};
    std::atomic<int> drainFailed{0};
    std::vector<std::thread> drainWorkers;
    for (int i = 0; i < kDrainTasks; ++i) {
        drainWorkers.emplace_back([&, i] {
            ready.fetch_add(1, std::memory_order_release);
            while (!go.load(std::memory_order_acquire))
                std::this_thread::yield();
            if (i % 2 == 0) {
                CameraOwnedFrame frame;
                const auto status = a.commitRead(drainTickets[i], QByteArray("AFTER-CLOSE"),
                                                 quint64(100 + i), qint64(100 + i), frame);
                if (status == CameraOwnerArbiter::CommitStatus::DrainingDiscarded
                    && frame.bytes.isEmpty())
                    discarded.fetch_add(1, std::memory_order_relaxed);
                else
                    drainFailed.fetch_add(1, std::memory_order_relaxed);
            } else {
                if (a.abortRead(drainTickets[i]))
                    aborted.fetch_add(1, std::memory_order_relaxed);
                else
                    drainFailed.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    while (ready.load(std::memory_order_acquire) != kDrainTasks)
        std::this_thread::yield();
    const auto closeStatus = a.beginClose();
    const bool handleRetained = a.handle() == quintptr(0xC001);
    const quint64 releasesAtDrain = a.stats().handleReleases;
    go.store(true, std::memory_order_release);
    for (auto &worker : drainWorkers)
        worker.join();

    QVERIFY(closeStatus == CameraOwnerArbiter::CloseStatus::DrainPending);
    QVERIFY(handleRetained);
    QCOMPARE(releasesAtDrain, quint64(0));
    QCOMPARE(drainFailed.load(), 0);
    QCOMPARE(discarded.load(), kDrainTasks / 2);
    QCOMPARE(aborted.load(), kDrainTasks / 2);
    QCOMPARE(a.inFlightReads(), 0);
    QCOMPARE(a.stats().framesCommitted, quint64(kOpenTasks));   // 关闭开始后零交付
    QCOMPARE(a.stats().discardedDuringDrain, quint64(kDrainTasks / 2));
    QVERIFY(a.finishClose() == CameraOwnerArbiter::CloseStatus::ClosedNow);
    QCOMPARE(a.stats().handleReleases, quint64(1));
    QCOMPARE(a.handle(), quintptr(0));
}

QTEST_MAIN(CameraOwnerContractTest)
#include "camera_owner_contract_test.moc"
