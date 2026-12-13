// OP-041：生产 FIFO 纯数据契约。无相机/SDK/UI 依赖。
#include <QtTest/QtTest>

#include "ProductionFrameQueue.h"
#include "LatestFrameQueue.h"

#include <atomic>
#include <thread>

namespace {

ProductionFrame frame(quint64 sequence, quint64 triggerId)
{
    ProductionFrame f;
    f.sequence = sequence;
    f.triggerId = triggerId;
    f.bytes = QByteArray(4, static_cast<char>(sequence));
    f.width = 640;
    f.height = 480;
    f.pixelType = 1;
    f.timestampMs = static_cast<qint64>(sequence) * 10;
    return f;
}

} // namespace

class ProductionFrameQueueTest : public QObject
{
    Q_OBJECT
private slots:
    void fifoOrderAndDepth();
    void fullQueueRejectsWithoutOverwriting();
    void gapsDuplicatesAndSdkLossAreSeparate();
    void capacityIsBoundedAndClearResets();
    void producerConsumerConservation();
    void simulatedAcquisitionKeepsTriggerAssociation();
    void roundHealthForbidsOkOnOverflow();
    void roundHealthRejectsStaleBaselineAfterClear();
    void previewAndProductionAreIndependent();
    void closeDrainsAndRejectsUntilReopen();
    void closeWhileProducerInFlightRejects();
};

void ProductionFrameQueueTest::fifoOrderAndDepth()
{
    ProductionFrameQueue queue(3);
    QCOMPARE(queue.stats().depth, 0);
    QVERIFY(queue.push(frame(1, 101)));
    QVERIFY(queue.push(frame(2, 102)));
    QCOMPARE(queue.stats().depth, 2);

    ProductionFrame out;
    QVERIFY(queue.take(&out));
    QCOMPARE(out.sequence, quint64(1));
    QCOMPARE(out.triggerId, quint64(101));
    QVERIFY(queue.take(&out));
    QCOMPARE(out.sequence, quint64(2));
    QCOMPARE(out.triggerId, quint64(102));
    QVERIFY(!queue.take(&out));
    const ProductionFrameQueue::Stats stats = queue.stats();
    QCOMPARE(stats.pushed, quint64(2));
    QCOMPARE(stats.taken, quint64(2));
    QCOMPARE(stats.rejectedFull, quint64(0));
    QCOMPARE(stats.depth, 0);
}

void ProductionFrameQueueTest::fullQueueRejectsWithoutOverwriting()
{
    ProductionFrameQueue queue(2);
    QVERIFY(queue.push(frame(1, 1)));
    QVERIFY(queue.push(frame(2, 2)));
    QVERIFY(!queue.push(frame(3, 3)));   // 不得覆盖最旧的待处理帧
    QVERIFY(!queue.push(frame(4, 4)));

    ProductionFrame out;
    QVERIFY(queue.take(&out));
    QCOMPARE(out.sequence, quint64(1));
    QVERIFY(queue.take(&out));
    QCOMPARE(out.sequence, quint64(2));
    QVERIFY(!queue.take(&out));
    const ProductionFrameQueue::Stats stats = queue.stats();
    QCOMPARE(stats.pushed, quint64(2));
    QCOMPARE(stats.taken, quint64(2));
    QCOMPARE(stats.rejectedFull, quint64(2));
    // 拒绝后再次入队：3/4 已计入 rejectedFull，不得再算成缺口（同一帧双计）。
    QVERIFY(queue.push(frame(5, 5)));
    QCOMPARE(queue.stats().gaps, quint64(0));
    // 真正的 SDK 前向缺口仍要计数：5 → 7 缺 6。
    QVERIFY(queue.push(frame(7, 6)));
    QCOMPARE(queue.stats().gaps, quint64(1));
}

void ProductionFrameQueueTest::gapsDuplicatesAndSdkLossAreSeparate()
{
    ProductionFrameQueue queue(8);
    QVERIFY(queue.push(frame(10, 1)));
    QVERIFY(queue.push(frame(13, 2)));   // 缺 11、12
    QVERIFY(queue.push(frame(13, 3)));   // 重复帧号仍是独立入队尝试，单独计数
    QVERIFY(queue.push(frame(11, 4)));   // 乱序回退：不得把缺口基线倒回 11
    QVERIFY(queue.push(frame(14, 5)));   // 14 紧接已见最大帧 13 ⇒ 不产生新缺口
    queue.noteSdkLostPackets(7);

    const ProductionFrameQueue::Stats stats = queue.stats();
    QCOMPARE(stats.pushed, quint64(5));
    QCOMPARE(stats.gaps, quint64(2));      // 只有 10→13 的真实缺口
    QCOMPARE(stats.duplicates, quint64(2));
    QCOMPARE(stats.rejectedFull, quint64(0));
    QCOMPARE(stats.sdkLostPackets, quint64(7));
}

void ProductionFrameQueueTest::producerConsumerConservation()
{
    // 模拟采集适配层：帧号连续推进，每 10 帧显式登记 2 帧 SDK 丢包，
    // 队列容量 2 制造满拒绝，消费者间歇取帧。不变量必须守恒：
    //   尝试入队 = 成功入队 + 满拒绝；取走 + 队列深度 = 成功入队；
    //   缺口只来自显式 SDK 丢包（被拒绝帧不得再算缺口）。
    ProductionFrameQueue queue(2);
    quint64 nextSequence = 1;
    quint64 attempts = 0;
    quint64 sdkLost = 0;
    quint64 observableGaps = 0;
    for (int i = 0; i < 100; ++i) {
        if (i % 10 == 0) {
            nextSequence += 2;   // SDK 丢 2 帧，帧号跳过
            sdkLost += 2;
            // 首跳之前没有任何已见帧，无法被观测为缺口。
            if (i > 0)
                observableGaps += 2;
        }
        const bool accepted = queue.push(frame(nextSequence, static_cast<quint64>(i)));
        ++attempts;
        ++nextSequence;
        if (accepted && i % 3 == 0) {
            ProductionFrame out;
            QVERIFY(queue.take(&out));
        }
    }
    queue.noteSdkLostPackets(sdkLost);

    const ProductionFrameQueue::Stats stats = queue.stats();
    QCOMPARE(stats.pushed + stats.rejectedFull, attempts);
    QCOMPARE(stats.taken + quint64(stats.depth), stats.pushed);
    QCOMPARE(stats.gaps, observableGaps);
    QCOMPARE(stats.sdkLostPackets, sdkLost);
    QCOMPARE(stats.duplicates, quint64(0));
    QVERIFY(stats.rejectedFull > 0);   // 容量 2 必须真的制造过拒绝
}

void ProductionFrameQueueTest::simulatedAcquisitionKeepsTriggerAssociation()
{
    // 模拟采集适配层：帧号全局递增、触发号按轮递增、每轮 1..3 帧。
    // 契约：FIFO 取出时 frameId/triggerId 必须与入队一一对应，不允许跨轮错配；
    // 帧号连续时不得产生缺口/重复。这是离线数据面契约，不代表 MVS 真机时序。
    ProductionFrameQueue queue(16);
    QList<QPair<quint64, quint64>> expected;   // (frameId, triggerId)
    quint64 frameId = 1;
    for (quint64 round = 1; round <= 5; ++round) {
        const int framesThisRound = int(round % 3) + 1;
        for (int k = 0; k < framesThisRound; ++k) {
            ProductionFrame f = frame(frameId, round);
            f.roundId = round;   // 适配层按触发上下文关联轮次
            QVERIFY(queue.push(f));
            expected.append({frameId, round});
            ++frameId;
        }
    }
    ProductionFrame out;
    int taken = 0;
    while (queue.take(&out)) {
        QCOMPARE(out.sequence, expected[taken].first);
        QCOMPARE(out.triggerId, expected[taken].second);
        QCOMPARE(out.roundId, expected[taken].second);   // 轮次关联与触发号同源、不串轮
        ++taken;
    }
    QCOMPARE(taken, expected.size());
    const ProductionFrameQueue::Stats stats = queue.stats();
    QCOMPARE(stats.pushed, quint64(expected.size()));
    QCOMPARE(stats.gaps, quint64(0));        // 帧号连续
    QCOMPARE(stats.duplicates, quint64(0));
}

void ProductionFrameQueueTest::roundHealthForbidsOkOnOverflow()
{
    // 溢出后禁止错报 OK：轮内出现满拒绝/缺口/重复/SDK 丢包，健康谓词必须为 false。
    ProductionFrameQueue queue(2);
    const auto before = queue.stats();
    QVERIFY(queue.push(frame(1, 1)));
    QVERIFY(queue.push(frame(2, 1)));
    QVERIFY(!queue.push(frame(3, 1)));   // 满拒绝
    const auto overflowed = queue.roundHealthSince(before);
    QVERIFY(!overflowed.ok);
    QCOMPARE(overflowed.rejected, quint64(1));

    ProductionFrame out;
    QVERIFY(queue.take(&out));
    QVERIFY(queue.take(&out));
    const auto gapBefore = queue.stats();
    QVERIFY(queue.push(frame(5, 2)));    // 已见帧号 3 → 5，缺 4
    const auto gapped = queue.roundHealthSince(gapBefore);
    QVERIFY(!gapped.ok);
    QCOMPARE(gapped.gaps, quint64(1));

    const auto lostBefore = queue.stats();
    queue.noteSdkLostPackets(1);
    QVERIFY(!queue.roundHealthSince(lostBefore).ok);

    const auto quietBefore = queue.stats();
    const auto quiet = queue.roundHealthSince(quietBefore);
    QVERIFY(quiet.ok);   // 无异常轮才允许判 OK
}

void ProductionFrameQueueTest::roundHealthRejectsStaleBaselineAfterClear()
{
    ProductionFrameQueue queue(2);
    QVERIFY(queue.push(frame(1, 1)));
    QVERIFY(queue.push(frame(2, 1)));
    QVERIFY(!queue.push(frame(3, 1)));   // 制造非零 rejectedFull 快照
    const auto before = queue.stats();
    const auto generation = before.generation;
    QCOMPARE(before.rejectedFull, quint64(1));

    queue.clear();
    QCOMPARE(queue.stats().generation, generation + 1);
    const auto stale = queue.roundHealthSince(before);
    QVERIFY(!stale.baselineValid);
    QVERIFY(!stale.ok);   // 基线失效必须显式失败，不能回绕成虚假计数或假 OK
    QCOMPARE(stale.rejected, quint64(0));
    QCOMPARE(stale.gaps, quint64(0));

    const auto freshBefore = queue.stats();
    const auto fresh = queue.roundHealthSince(freshBefore);
    QVERIFY(fresh.baselineValid);
    QVERIFY(fresh.ok);
}

void ProductionFrameQueueTest::previewAndProductionAreIndependent()
{
    // OP-040 契约：同一帧源分流到预览（latest-only）与生产（FIFO），互不影响。
    LatestFrameQueue preview(1);
    ProductionFrameQueue production(2);
    for (quint64 seq = 1; seq <= 10; ++seq) {
        LatestFrame previewFrame;
        previewFrame.sequence = seq;
        previewFrame.bytes = QByteArray(4, static_cast<char>(seq));
        previewFrame.width = 64;
        previewFrame.height = 48;
        preview.push(previewFrame);
        production.push(frame(seq, 1));   // 容量 2：第 3 帧起被拒
    }

    LatestFrame latest;
    QVERIFY(preview.takeLatest(&latest));
    QCOMPARE(latest.sequence, quint64(10));    // 预览只保留最新
    QCOMPARE(preview.stats().consumed, quint64(1));
    QVERIFY(preview.stats().replaced > 0);     // 旧帧被本地覆盖

    ProductionFrame out;
    QList<quint64> taken;
    while (production.take(&out))
        taken.append(out.sequence);
    QCOMPARE(taken, (QList<quint64>{1, 2}));   // 生产 FIFO 不覆盖
    QCOMPARE(production.stats().rejectedFull, quint64(8));  // 容量 2：第 3..10 帧共 8 帧被拒
}

void ProductionFrameQueueTest::closeDrainsAndRejectsUntilReopen()
{
    // OP-040 关闭排空：关闭即清空在途帧，关闭期间不得再入队/取出；重开后基线重置。
    ProductionFrameQueue queue(4);
    QVERIFY(queue.push(frame(1, 1)));
    QVERIFY(queue.push(frame(2, 1)));
    queue.close();
    QVERIFY(queue.isClosed());
    QCOMPARE(queue.stats().depth, 0);   // 关闭即排空

    ProductionFrame out;
    QVERIFY(!queue.take(&out));
    QVERIFY(!queue.push(frame(3, 2)));
    QCOMPARE(queue.stats().rejectedClosed, quint64(1));

    queue.open();
    QVERIFY(!queue.isClosed());
    QVERIFY(queue.push(frame(10, 3)));
    // 新会话基线已重置：2→10 不伪装成缺口。
    QCOMPARE(queue.stats().gaps, quint64(0));
    QVERIFY(queue.take(&out));
    QCOMPARE(out.sequence, quint64(10));
}

void ProductionFrameQueueTest::closeWhileProducerInFlightRejects()
{
    // OP-040 关闭排空：关闭先发生、在途回调随后入队 ⇒ 必须被拒绝，不得交付。
    // 用闩锁保证顺序确定：主线程 close() 完成后才放行生产者。
    ProductionFrameQueue queue(4);
    std::atomic<bool> go{false};
    std::atomic<int> pushResult{-1};
    std::thread producer([&] {
        while (!go.load(std::memory_order_acquire))
            std::this_thread::yield();
        pushResult.store(queue.push(frame(1, 1)) ? 1 : 0, std::memory_order_release);
    });
    queue.close();
    go.store(true, std::memory_order_release);
    producer.join();

    QCOMPARE(pushResult.load(std::memory_order_acquire), 0);
    QCOMPARE(queue.stats().rejectedClosed, quint64(1));
    ProductionFrame out;
    QVERIFY(!queue.take(&out));
}

void ProductionFrameQueueTest::capacityIsBoundedAndClearResets()
{
    ProductionFrameQueue oversized(1000);
    for (int i = 0; i < 64; ++i)
        QVERIFY(oversized.push(frame(static_cast<quint64>(i + 1), 0)));
    QVERIFY(!oversized.push(frame(65, 0)));

    oversized.clear();
    const ProductionFrameQueue::Stats cleared = oversized.stats();
    QCOMPARE(cleared.pushed, quint64(0));
    QCOMPARE(cleared.taken, quint64(0));
    QCOMPARE(cleared.rejectedFull, quint64(0));
    QCOMPARE(cleared.gaps, quint64(0));
    QCOMPARE(cleared.duplicates, quint64(0));
    QCOMPARE(cleared.sdkLostPackets, quint64(0));
    QCOMPARE(cleared.depth, 0);
    QVERIFY(oversized.push(frame(1, 0)));   // clear 后帧号基线也重置
}

QTEST_MAIN(ProductionFrameQueueTest)
#include "production_frame_queue_test.moc"
