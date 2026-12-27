// OP-041：生产 FIFO 纯数据契约。无相机/SDK/UI 依赖。
#include <QtTest/QtTest>

#include "ProductionCaptureAdapter.h"
#include "ProductionCapturePort.h"
#include "LatestFrameQueue.h"
#include "RoundSummaryRecord.h"

#include <QElapsedTimer>
#include <QThread>

#include <atomic>
#include <thread>
#include <vector>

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
    void closedRejectionForbidsOk();
    void closeReopenInvalidatesPreviousRoundBaseline();
    void captureRoundAssociatesFramesAndKeepsFinalPassed();
    void captureFaultsForbidRoundOk();
    void captureRejectsLateCrossRoundFrames();
    void freeRunningSequenceGapIsNotTriggerLoss();
    void concurrentCallbacksPreserveConservation();
    void closeRacingAtEnqueueIsRejectedWithoutDelivery();
    void captureRoundGuardsRejectInvalidUse();
    void unconsumedFramesDoNotLeakAcrossRounds();
    void productionPortSettlesHealthyRound();
    void productionPortOverflowForbidsOk();
    void productionPortMissingFrameForbidsOk();
    void productionPortWrongAssociationForbidsOk();
    void productionPortRejectsStaleLateFrame();
    void productionPortUnarmedChannelIsNotSettled();
    void productionPortCancelDiscardsPending();
    void productionPortGapRuleFollowsTriggerAssociation();
    void productionPortRejectsPublishOutsideRound();
    void productionPortBeginGuards();
    void productionPortPublishWithoutArmStillSettles();
    void waitTakeWakesOnPushAndTimesOut();
    void waitLatestDeliversNewestAndKeepsConservation();
    void productionPortStampsGtmTriggerId();
    void productionPortNoteDroppedFramesForbidsOk();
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

void ProductionFrameQueueTest::closedRejectionForbidsOk()
{
    // 关闭期间的迟到回调不是“没有帧”：它被拒绝后必须显式失败，不能让旧轮以空队列报 OK。
    ProductionFrameQueue queue(2);
    queue.close();
    const auto before = queue.stats();   // 关闭动作本身另由跨会话用例判定基线失效
    QVERIFY(!queue.push(frame(1, 1)));
    queue.close();   // 重复关闭保持幂等，不得用新纪元掩盖这次关闭期拒绝

    const auto health = queue.roundHealthSince(before);
    QVERIFY(health.baselineValid);
    QVERIFY(!health.ok);
    QCOMPARE(health.rejected, quint64(1));
    QCOMPARE(health.gaps, quint64(0));
    QCOMPARE(health.duplicates, quint64(0));
}

void ProductionFrameQueueTest::closeReopenInvalidatesPreviousRoundBaseline()
{
    // 停止/重开建立新的采集会话。主动关闭本身不伪装成丢件，但旧轮快照不得跨会话
    // 与新统计继续做差；即使关闭期间没有任何迟到帧，也必须判 baselineValid=false。
    ProductionFrameQueue queue(2);
    QVERIFY(queue.push(frame(10, 1)));
    const auto beforeClose = queue.stats();
    const quint64 oldGeneration = beforeClose.generation;

    queue.close();
    QCOMPARE(queue.stats().generation, oldGeneration + 1);
    const auto closedHealth = queue.roundHealthSince(beforeClose);
    QVERIFY(!closedHealth.baselineValid);
    QVERIFY(!closedHealth.ok);

    const auto beforeReopen = queue.stats();
    queue.open();
    QCOMPARE(queue.stats().generation, oldGeneration + 2);
    const auto reopenedHealth = queue.roundHealthSince(beforeReopen);
    QVERIFY(!reopenedHealth.baselineValid);
    QVERIFY(!reopenedHealth.ok);
    queue.open();   // 重复 open 不改变会话纪元，也不让随后的新基线失效
    QCOMPARE(queue.stats().generation, oldGeneration + 2);

    // 新会话只接受新基线；帧号从 100 开始也不得与关闭前的 10 拼成缺口。
    const auto freshBefore = queue.stats();
    QVERIFY(queue.push(frame(100, 2)));
    QCOMPARE(queue.stats().gaps, quint64(0));
    const auto fresh = queue.roundHealthSince(freshBefore);
    QVERIFY(fresh.baselineValid);
    QVERIFY(fresh.ok);
}

void ProductionFrameQueueTest::captureRoundAssociatesFramesAndKeepsFinalPassed()
{
    ProductionFrameQueue queue(4);
    vfp::domain::ProductionCaptureAdapter capture(queue, QStringLiteral("CAM_SIM"));
    vfp::domain::ProductionCaptureAdapter::CaptureContext context;
    context.runId = QStringLiteral("RUN_A");
    context.roundId = 7;
    context.triggerId = 70;
    QVERIFY(capture.beginRound(context));
    capture.setExpectedFrames(2);

    ProductionFrame first = frame(101, 70);
    first.runId = context.runId;
    first.roundId = context.roundId;
    ProductionFrame second = frame(102, 70);
    second.runId = context.runId;
    second.roundId = context.roundId;
    QVERIFY(capture.acceptFrame(first));
    QVERIFY(capture.acceptFrame(second));

    ProductionFrame out;
    QVERIFY(capture.takeFrame(&out));
    QCOMPARE(out.sequence, quint64(101));
    QCOMPARE(out.runId, context.runId);
    QVERIFY(capture.takeFrame(&out));
    QCOMPARE(out.sequence, quint64(102));

    vfp::domain::RoundResult result;
    result.runId = context.runId;
    result.roundId = context.roundId;
    result.passed = true;
    result.finalPassed = true;
    const auto settlement = capture.finishRound(result);
    QVERIFY(settlement.ok);
    QVERIFY(settlement.acceptedBaseline);
    QVERIFY(settlement.identityMatched);
    QCOMPARE(settlement.missingFrames, quint64(0));
    QVERIFY(result.finalPassed);
    QVERIFY(result.diagnostics.isEmpty());
    QCOMPARE(vfp::domain::roundSummaryRecord(result).passed, true);
    QCOMPARE(vfp::domain::roundSummaryRecord(result).value, QStringLiteral("OK"));

    // 工件 NG 不能因采集链正常而被改写为 OK；采集适配器只增加失败，不负责翻盘。
    QVERIFY(capture.beginRound(context));
    result.roundId = context.roundId;
    result.passed = false;
    result.finalPassed = false;
    ProductionFrame next = first;
    next.sequence = 103;   // 同一采集会话跨轮帧号继续递增，不能复用上一轮 101
    capture.setExpectedFrames(1);
    QVERIFY(capture.acceptFrame(next));
    const auto ngSettlement = capture.finishRound(result);
    QVERIFY(ngSettlement.ok);
    QVERIFY(!result.passed);
    QVERIFY(!result.finalPassed);
    QCOMPARE(vfp::domain::roundSummaryRecord(result).value, QStringLiteral("NG"));
}

void ProductionFrameQueueTest::captureFaultsForbidRoundOk()
{
    struct FaultCase {
        QString name;
        int expectedFrames;
        QVector<ProductionFrame> frames;
        quint64 sdkLost = 0;
        QString diagnosticPart;
    };

    const auto makeFrame = [](quint64 sequence, quint64 trigger, quint64 round = 7) {
        ProductionFrame f = frame(sequence, trigger);
        f.runId = QStringLiteral("RUN_A");
        f.roundId = round;
        return f;
    };

    QVector<FaultCase> cases;
    cases.push_back({QStringLiteral("missing"), 2, {makeFrame(1, 70)}, 0,
                     QStringLiteral("少收到有效关联帧 1 帧")});
    cases.push_back({QStringLiteral("gap"), 2, {makeFrame(1, 70), makeFrame(3, 70)}, 0,
                     QStringLiteral("前向缺口 1 帧")});
    cases.push_back({QStringLiteral("duplicate"), 2, {makeFrame(1, 70), makeFrame(1, 70)}, 0,
                     QStringLiteral("重复或回退 1 次")});
    cases.push_back({QStringLiteral("wrong-trigger"), 1, {makeFrame(1, 71)}, 0,
                     QStringLiteral("错关联 1 次")});
    cases.push_back({QStringLiteral("sdk-loss"), 1, {makeFrame(1, 70)}, 2,
                     QStringLiteral("SDK 显式丢包 2 帧")});

    for (const FaultCase &testCase : cases) {
        ProductionFrameQueue queue(4);
        vfp::domain::ProductionCaptureAdapter capture(queue, QStringLiteral("CAM_SIM"));
        vfp::domain::ProductionCaptureAdapter::CaptureContext context;
        context.runId = QStringLiteral("RUN_A");
        context.roundId = 7;
        context.triggerId = 70;
        QVERIFY2(capture.beginRound(context), qPrintable(testCase.name));
        capture.setExpectedFrames(quint64(testCase.expectedFrames));
        for (const ProductionFrame &f : testCase.frames)
            capture.acceptFrame(f);
        if (testCase.sdkLost > 0)
            queue.noteSdkLostPackets(testCase.sdkLost);

        vfp::domain::RoundResult result;
        result.runId = context.runId;
        result.roundId = context.roundId;
        result.passed = true;
        result.finalPassed = true;
        const auto settlement = capture.finishRound(result);
        QVERIFY2(!settlement.ok, qPrintable(testCase.name));
        QVERIFY2(!result.finalPassed, qPrintable(testCase.name));
        QVERIFY2(result.passed, qPrintable(testCase.name));   // 采集故障不改写工件算法值
        QVERIFY2(!result.diagnostics.filter(testCase.diagnosticPart).isEmpty(),
                 qPrintable(testCase.name + QStringLiteral(": ")
                            + result.diagnostics.join(QLatin1Char(';'))));
        QCOMPARE(vfp::domain::roundSummaryRecord(result).passed, false);
        QCOMPARE(vfp::domain::roundSummaryRecord(result).value, QStringLiteral("NG"));
    }

    // 容量 1 + 两帧：第二帧满拒绝，不得覆盖第一帧或仍报 OK。
    ProductionFrameQueue fullQueue(1);
    vfp::domain::ProductionCaptureAdapter fullCapture(fullQueue, QStringLiteral("CAM_FULL"));
    vfp::domain::ProductionCaptureAdapter::CaptureContext fullContext;
    fullContext.runId = QStringLiteral("RUN_A");
    fullContext.roundId = 7;
    fullContext.triggerId = 70;
    QVERIFY(fullCapture.beginRound(fullContext));
    fullCapture.setExpectedFrames(2);
    QVERIFY(fullCapture.acceptFrame(makeFrame(1, 70)));
    QVERIFY(!fullCapture.acceptFrame(makeFrame(2, 70)));
    vfp::domain::RoundResult fullResult;
    fullResult.runId = fullContext.runId;
    fullResult.roundId = fullContext.roundId;
    fullResult.passed = true;
    fullResult.finalPassed = true;
    const auto fullSettlement = fullCapture.finishRound(fullResult);
    QVERIFY(!fullSettlement.ok);
    QCOMPARE(fullSettlement.rejected, quint64(1));
    QVERIFY(!fullResult.finalPassed);
    ProductionFrame kept;
    QVERIFY(fullQueue.take(&kept));
    QCOMPARE(kept.sequence, quint64(1));

    // 硬触发后未声明应到帧数：即使队列为空，也不能把“没有帧”当成健康轮。
    ProductionFrameQueue unplannedQueue(2);
    vfp::domain::ProductionCaptureAdapter unplanned(unplannedQueue, QStringLiteral("CAM_PLAN"));
    QVERIFY(unplanned.beginRound(fullContext));
    vfp::domain::RoundResult unplannedResult;
    unplannedResult.runId = fullContext.runId;
    unplannedResult.roundId = fullContext.roundId;
    unplannedResult.finalPassed = true;
    const auto unplannedSettlement = unplanned.finishRound(unplannedResult);
    QVERIFY(!unplannedSettlement.ok);
    QVERIFY(!unplannedResult.finalPassed);
    QVERIFY(!unplannedResult.diagnostics.filter(QStringLiteral("未声明有效的应到帧数")).isEmpty());
}

void ProductionFrameQueueTest::captureRejectsLateCrossRoundFrames()
{
    ProductionFrameQueue queue(4);
    vfp::domain::ProductionCaptureAdapter capture(queue, QStringLiteral("CAM_SIM"));
    vfp::domain::ProductionCaptureAdapter::CaptureContext first;
    first.runId = QStringLiteral("RUN_A");
    first.roundId = 1;
    first.triggerId = 10;
    QVERIFY(capture.beginRound(first));
    capture.setExpectedFrames(1);

    ProductionFrame lateOtherRun = frame(1, 10);
    lateOtherRun.runId = QStringLiteral("RUN_OLD");
    lateOtherRun.roundId = 1;
    ProductionFrame lateOtherRound = lateOtherRun;
    lateOtherRound.runId = first.runId;
    lateOtherRound.roundId = 99;   // 明确属于另一轮，而不是未知 roundId=0
    QVERIFY(!capture.acceptFrame(lateOtherRun));
    QVERIFY(!capture.acceptFrame(lateOtherRound));
    ProductionFrame firstCurrent = frame(1, 10);
    firstCurrent.runId = first.runId;
    firstCurrent.roundId = first.roundId;
    QVERIFY(capture.acceptFrame(firstCurrent));

    vfp::domain::RoundResult firstResult;
    firstResult.runId = first.runId;
    firstResult.roundId = first.roundId;
    firstResult.passed = true;
    firstResult.finalPassed = true;
    const auto firstSettlement = capture.finishRound(firstResult);
    QVERIFY(firstSettlement.ok);   // 已确认属于其他轮的迟到帧不得污染当前轮
    QCOMPARE(firstSettlement.staleLateFrames, quint64(2));
    QCOMPARE(firstSettlement.wrongAssociation, quint64(0));

    vfp::domain::ProductionCaptureAdapter::CaptureContext second = first;
    second.roundId = 2;
    second.triggerId = 20;
    QVERIFY(capture.beginRound(second));
    capture.setExpectedFrames(1);
    ProductionFrame stale = frame(2, 10);
    stale.runId = first.runId;
    stale.roundId = first.roundId;
    QVERIFY(!capture.acceptFrame(stale));   // 上一轮迟到回调不得写入第二轮队列
    ProductionFrame current = frame(3, 20);
    current.runId = second.runId;
    current.roundId = second.roundId;
    QVERIFY(capture.acceptFrame(current));

    vfp::domain::RoundResult secondResult;
    secondResult.runId = second.runId;
    secondResult.roundId = second.roundId;
    secondResult.passed = true;
    secondResult.finalPassed = true;
    const auto secondSettlement = capture.finishRound(secondResult);
    QVERIFY(secondSettlement.ok);   // 上一轮迟到帧被隔离并计数，但不判坏第二轮
    QCOMPARE(secondSettlement.staleLateFrames, quint64(1));
    QCOMPARE(secondSettlement.wrongAssociation, quint64(0));
    QCOMPARE(queue.stats().pushed, quint64(2));

    // 结果身份与采集轮次不一致时，不允许把采集健康结算到另一轮。
    QVERIFY(capture.beginRound(second));
    capture.setExpectedFrames(1);
    vfp::domain::RoundResult mismatched = secondResult;
    mismatched.roundId = 99;
    const auto mismatchSettlement = capture.finishRound(mismatched);
    QVERIFY(!mismatchSettlement.identityMatched);
    QVERIFY(!mismatchSettlement.ok);
    QVERIFY(!mismatched.finalPassed);
}

void ProductionFrameQueueTest::freeRunningSequenceGapIsNotTriggerLoss()
{
    ProductionFrameQueue queue(4);
    vfp::domain::ProductionCaptureAdapter capture(queue, QStringLiteral("CAM_FREE"));
    vfp::domain::ProductionCaptureAdapter::CaptureContext context;
    context.runId = QStringLiteral("RUN_A");
    context.roundId = 3;
    context.requireTriggerAssociation = false;
    QVERIFY(capture.beginRound(context));

    ProductionFrame f1 = frame(50, 0);
    f1.runId = context.runId;
    f1.roundId = context.roundId;
    ProductionFrame f2 = frame(58, 0);   // 自由运行跳号不能直接解释为触发丢件
    f2.runId = context.runId;
    f2.roundId = context.roundId;
    QVERIFY(capture.acceptFrame(f1));
    QVERIFY(capture.acceptFrame(f2));
    QCOMPARE(queue.stats().gaps, quint64(7));

    vfp::domain::RoundResult result;
    result.runId = context.runId;
    result.roundId = context.roundId;
    result.passed = true;
    result.finalPassed = true;
    const auto settlement = capture.finishRound(result);
    QVERIFY(settlement.ok);
    QVERIFY(result.finalPassed);
}

void ProductionFrameQueueTest::concurrentCallbacksPreserveConservation()
{
    constexpr int kProducerCount = 4;
    constexpr int kFramesPerProducer = 250;
    ProductionFrameQueue queue(64);
    vfp::domain::ProductionCaptureAdapter capture(queue, QStringLiteral("CAM_MT"));
    vfp::domain::ProductionCaptureAdapter::CaptureContext context;
    context.runId = QStringLiteral("RUN_MT");
    context.roundId = 1;
    context.triggerId = 1;
    QVERIFY(capture.beginRound(context));
    capture.setExpectedFrames(kProducerCount * kFramesPerProducer);

    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::vector<std::thread> producers;
    for (int producer = 0; producer < kProducerCount; ++producer) {
        producers.emplace_back([&, producer] {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            for (int i = 0; i < kFramesPerProducer; ++i) {
                // 每个生产者使用独立号段，避免把并发乱序误算成缺口/重复；
                // 本用例只验证适配器计数与 FIFO 守恒，不模拟 SDK 全局帧号。
                ProductionFrame f = frame(quint64(producer * 10000 + i + 1), 1);
                f.runId = context.runId;
                f.roundId = context.roundId;
                capture.acceptFrame(f);
            }
        });
    }
    while (ready.load(std::memory_order_acquire) != kProducerCount)
        std::this_thread::yield();
    start.store(true, std::memory_order_release);
    for (auto &producer : producers)
        producer.join();

    vfp::domain::RoundResult result;
    result.runId = context.runId;
    result.roundId = context.roundId;
    result.passed = true;
    result.finalPassed = true;
    const auto settlement = capture.finishRound(result);
    QVERIFY(!settlement.ok);   // 满队列/并发乱序显式判坏，不得因线程安全而吞掉生产异常
    QVERIFY(!result.finalPassed);
    QCOMPARE(settlement.missingFrames, quint64(0));   // 被拒绝帧已经到达，不重复算缺帧
    QCOMPARE(queue.stats().pushed, quint64(64));
    QCOMPARE(queue.stats().rejectedFull,
             quint64(kProducerCount * kFramesPerProducer - 64));
    QCOMPARE(queue.stats().pushed + queue.stats().rejectedFull,
             quint64(kProducerCount * kFramesPerProducer));
    QCOMPARE(queue.stats().depth, 64);   // 容量上限生效，旧帧未被覆盖
}

void ProductionFrameQueueTest::closeRacingAtEnqueueIsRejectedWithoutDelivery()
{
    class BlockingQueue final : public ProductionFrameQueue {
    public:
        using ProductionFrameQueue::ProductionFrameQueue;
        std::atomic<bool> entered{false};
        std::atomic<bool> release{false};
        bool push(const ProductionFrame &f) override
        {
            entered.store(true, std::memory_order_release);
            while (!release.load(std::memory_order_acquire))
                std::this_thread::yield();
            return ProductionFrameQueue::push(f);
        }
    } queue(4);

    vfp::domain::ProductionCaptureAdapter capture(queue, QStringLiteral("CAM_CLOSE"));
    vfp::domain::ProductionCaptureAdapter::CaptureContext context;
    context.runId = QStringLiteral("RUN_CLOSE");
    context.roundId = 1;
    context.triggerId = 1;
    QVERIFY(capture.beginRound(context));
    ProductionFrame f = frame(1, 1);
    f.runId = context.runId;
    f.roundId = context.roundId;

    std::atomic<bool> accepted{true};
    std::thread callback([&] {
        accepted.store(capture.acceptFrame(f), std::memory_order_release);
    });
    while (!queue.entered.load(std::memory_order_acquire))
        std::this_thread::yield();

    // 回调已通过适配器身份检查并进入入队边界；此时 close 排空并关闭队列。
    queue.close();
    queue.release.store(true, std::memory_order_release);
    callback.join();
    QVERIFY(!accepted.load(std::memory_order_acquire));
    QCOMPARE(queue.stats().depth, 0);
    QCOMPARE(queue.stats().pushed, quint64(0));
    QCOMPARE(queue.stats().rejectedClosed, quint64(1));
    ProductionFrame out;
    QVERIFY(!queue.take(&out));

    vfp::domain::RoundResult result;
    result.runId = context.runId;
    result.roundId = context.roundId;
    result.finalPassed = true;
    const auto settlement = capture.finishRound(result);
    QVERIFY(!settlement.ok);   // close 推进纪元，旧轮基线必须失效，不能假 OK
    QVERIFY(!settlement.acceptedBaseline);
    QVERIFY(!result.finalPassed);
}

void ProductionFrameQueueTest::captureRoundGuardsRejectInvalidUse()
{
    // 适配器的轮次边界：非法上下文、重复 begin、未 begin 就 finish、cancel 后取帧都必须被拒绝。
    ProductionFrameQueue queue;
    vfp::domain::ProductionCaptureAdapter capture(queue, QStringLiteral("CAM_GUARD"));
    vfp::domain::ProductionCaptureAdapter::CaptureContext context;

    QVERIFY(!capture.beginRound(context));          // 空 runId / roundId=0
    context.runId = QStringLiteral("guard-run");
    context.roundId = 1;
    QVERIFY(!capture.beginRound(context));          // 默认要求触发关联，triggerId=0 拒绝
    context.triggerId = 7;
    QVERIFY(capture.beginRound(context));
    QVERIFY(!capture.beginRound(context));          // 重复 begin 拒绝

    // 未 begin 的适配器上结算不得伪造健康结论。
    ProductionFrameQueue otherQueue;
    vfp::domain::ProductionCaptureAdapter other(otherQueue, QStringLiteral("CAM_GUARD2"));
    vfp::domain::RoundResult result;
    const auto settlement = other.finishRound(result);
    QVERIFY(!settlement.ok);
    QVERIFY(!settlement.diagnostics.isEmpty());

    // 显式允许时 triggerId=0 可以开始；cancel 后不得再取帧。
    vfp::domain::ProductionCaptureAdapter freeRun(otherQueue, QStringLiteral("CAM_GUARD3"));
    vfp::domain::ProductionCaptureAdapter::CaptureContext freeContext;
    freeContext.runId = QStringLiteral("guard-run");
    freeContext.roundId = 2;
    freeContext.requireTriggerAssociation = false;
    QVERIFY(freeRun.beginRound(freeContext));
    freeRun.cancelRound();
    ProductionFrame frame;
    QVERIFY(!freeRun.takeFrame(&frame));
}

void ProductionFrameQueueTest::unconsumedFramesDoNotLeakAcrossRounds()
{
    // OP-041：取消轮或正常结算后尚未消费的帧属于旧轮；下一轮 takeFrame 不得取到旧帧当作本轮结果。
    ProductionFrameQueue queue(4);
    vfp::domain::ProductionCaptureAdapter capture(queue, QStringLiteral("CAM_LEAK"));

    vfp::domain::ProductionCaptureAdapter::CaptureContext first;
    first.runId = QStringLiteral("RUN_LEAK");
    first.roundId = 1;
    first.triggerId = 11;
    QVERIFY(capture.beginRound(first));
    capture.setExpectedFrames(1);
    ProductionFrame stale = frame(1, 11);
    stale.runId = first.runId;
    stale.roundId = first.roundId;
    QVERIFY(capture.acceptFrame(stale));   // 入队但不消费
    QCOMPARE(queue.stats().depth, 1);
    capture.cancelRound();
    QCOMPARE(queue.stats().depth, 0);      // 取消必须丢弃未消费帧

    vfp::domain::ProductionCaptureAdapter::CaptureContext second;
    second.runId = first.runId;
    second.roundId = 2;
    second.triggerId = 22;
    QVERIFY(capture.beginRound(second));
    capture.setExpectedFrames(1);
    ProductionFrame out;
    QVERIFY2(!capture.takeFrame(&out), "取消轮未消费帧泄漏进下一轮");
    ProductionFrame current = frame(2, 22);
    current.runId = second.runId;
    current.roundId = second.roundId;
    QVERIFY(capture.acceptFrame(current));
    QVERIFY(capture.takeFrame(&out));
    QCOMPARE(out.roundId, second.roundId);
    QCOMPARE(out.sequence, quint64(2));
    vfp::domain::RoundResult secondResult;
    secondResult.runId = second.runId;
    secondResult.roundId = second.roundId;
    secondResult.passed = true;
    secondResult.finalPassed = true;
    const auto secondSettlement = capture.finishRound(secondResult);
    QVERIFY(secondSettlement.ok);
    QVERIFY(secondResult.finalPassed);

    // 正常结算但帧未被消费：结束时同样丢弃，下一轮不得取到旧帧。
    vfp::domain::ProductionCaptureAdapter::CaptureContext third;
    third.runId = first.runId;
    third.roundId = 3;
    third.triggerId = 33;
    QVERIFY(capture.beginRound(third));
    capture.setExpectedFrames(1);
    ProductionFrame unconsumed = frame(3, 33);
    unconsumed.runId = third.runId;
    unconsumed.roundId = third.roundId;
    QVERIFY(capture.acceptFrame(unconsumed));
    QCOMPARE(queue.stats().depth, 1);
    vfp::domain::RoundResult thirdResult;
    thirdResult.runId = third.runId;
    thirdResult.roundId = third.roundId;
    thirdResult.passed = true;
    thirdResult.finalPassed = true;
    const auto thirdSettlement = capture.finishRound(thirdResult);
    QVERIFY(thirdSettlement.ok);
    QVERIFY(thirdResult.finalPassed);
    // 结算只结束本轮，不改变既有“帧留在队列供核对”的契约；但下一轮开始必须先清掉旧轮残留。
    QCOMPARE(queue.stats().depth, 1);

    vfp::domain::ProductionCaptureAdapter::CaptureContext fourth;
    fourth.runId = first.runId;
    fourth.roundId = 4;
    fourth.triggerId = 44;
    QVERIFY(capture.beginRound(fourth));
    QCOMPARE(queue.stats().depth, 0);
    QVERIFY2(!capture.takeFrame(&out), "上一轮结算后未消费帧泄漏进下一轮");
    capture.cancelRound();
}

void ProductionFrameQueueTest::productionPortSettlesHealthyRound()
{
    // OP-041：真实接线用的采集端口——轮内声明应到帧、发布并取回、轮末健康结算。
    vfp::domain::ProductionCapturePort port(4);
    QVERIFY(port.requireTriggerAssociation());   // 默认按触发流程要求关联
    vfp::domain::RoundCaptureContext context;
    context.runId = QStringLiteral("RUN_PORT");
    context.roundId = 7;
    context.flowName = QStringLiteral("flow");
    QString detail;
    QVERIFY2(port.beginCaptureRound(context, &detail), qPrintable(detail));

    port.beginCameraFrame(QStringLiteral("CAM_A"), QStringLiteral("node-1"));
    port.beginCameraFrame(QStringLiteral("CAM_A"), QStringLiteral("node-1"));   // 同节点同轮重复声明只算一次
    ProductionFrame published = frame(100, 0);
    published.runId = context.runId;
    published.roundId = context.roundId;
    QVERIFY2(port.publishCameraFrame(QStringLiteral("CAM_A"), published, &detail),
             qPrintable(detail));
    ProductionFrame taken;
    QVERIFY(port.takeCameraFrame(QStringLiteral("CAM_A"), &taken));
    QCOMPARE(taken.sequence, quint64(100));
    QVERIFY(taken.triggerId != 0);   // 端口盖章的轮级关联令牌
    QCOMPARE(taken.runId, context.runId);
    QCOMPARE(taken.roundId, context.roundId);
    QCOMPARE(taken.bytes, published.bytes);

    vfp::domain::RoundResult result;
    result.runId = context.runId;
    result.roundId = context.roundId;
    result.passed = true;
    result.finalPassed = true;
    QVERIFY(port.finishCaptureRound(result));
    QVERIFY(result.passed);
    QVERIFY(result.finalPassed);
    QVERIFY(result.diagnostics.isEmpty());
    QCOMPARE(port.channelCount(), 1);
}

void ProductionFrameQueueTest::productionPortOverflowForbidsOk()
{
    // 容量 1：同轮第二帧入队被拒；算法 passed 不被改写，finalPassed 必须判 NG。
    vfp::domain::ProductionCapturePort port(1);
    vfp::domain::RoundCaptureContext context;
    context.runId = QStringLiteral("RUN_OVERFLOW");
    context.roundId = 3;
    QString detail;
    QVERIFY(port.beginCaptureRound(context, &detail));
    port.beginCameraFrame(QStringLiteral("CAM_OVF"), QStringLiteral("node-1"));
    ProductionFrame first = frame(1, 0);
    first.runId = context.runId;
    first.roundId = context.roundId;
    QVERIFY(port.publishCameraFrame(QStringLiteral("CAM_OVF"), first, &detail));
    ProductionFrame second = frame(2, 0);
    second.runId = context.runId;
    second.roundId = context.roundId;
    QVERIFY(!port.publishCameraFrame(QStringLiteral("CAM_OVF"), second, &detail));
    QVERIFY2(detail.contains(QStringLiteral("已满")), qPrintable(detail));

    vfp::domain::RoundResult result;
    result.runId = context.runId;
    result.roundId = context.roundId;
    result.passed = true;
    result.finalPassed = true;
    QVERIFY(!port.finishCaptureRound(result));
    QVERIFY(result.passed);
    QVERIFY(!result.finalPassed);
    QVERIFY(!result.diagnostics.filter(QStringLiteral("被拒绝")).isEmpty());
}

void ProductionFrameQueueTest::productionPortMissingFrameForbidsOk()
{
    // 声明应到 1 帧但本轮没有发布：缺帧必须判 NG。
    vfp::domain::ProductionCapturePort port(4);
    vfp::domain::RoundCaptureContext context;
    context.runId = QStringLiteral("RUN_MISS");
    context.roundId = 2;
    QString detail;
    QVERIFY(port.beginCaptureRound(context, &detail));
    port.beginCameraFrame(QStringLiteral("CAM_MISS"), QStringLiteral("node-1"));
    vfp::domain::RoundResult result;
    result.runId = context.runId;
    result.roundId = context.roundId;
    result.passed = true;
    result.finalPassed = true;
    QVERIFY(!port.finishCaptureRound(result));
    QVERIFY(result.passed);
    QVERIFY(!result.finalPassed);
    QVERIFY(!result.diagnostics.filter(QStringLiteral("少收到有效关联帧")).isEmpty());
}

void ProductionFrameQueueTest::productionPortWrongAssociationForbidsOk()
{
    // 缺轮次身份的帧无法证明属于本轮：按错关联拒绝并判 NG。
    vfp::domain::ProductionCapturePort port(4);
    vfp::domain::RoundCaptureContext context;
    context.runId = QStringLiteral("RUN_ASSOC");
    context.roundId = 5;
    QString detail;
    QVERIFY(port.beginCaptureRound(context, &detail));
    port.beginCameraFrame(QStringLiteral("CAM_ASSOC"), QStringLiteral("node-1"));
    ProductionFrame missingIdentity = frame(9, 0);
    missingIdentity.runId.clear();
    missingIdentity.roundId = context.roundId;
    QVERIFY(!port.publishCameraFrame(QStringLiteral("CAM_ASSOC"), missingIdentity, &detail));
    QVERIFY2(detail.contains(QStringLiteral("错关联")), qPrintable(detail));

    vfp::domain::RoundResult result;
    result.runId = context.runId;
    result.roundId = context.roundId;
    result.passed = true;
    result.finalPassed = true;
    QVERIFY(!port.finishCaptureRound(result));
    QVERIFY(result.passed);
    QVERIFY(!result.finalPassed);
    QVERIFY(!result.diagnostics.filter(QStringLiteral("错关联")).isEmpty());
}

void ProductionFrameQueueTest::productionPortRejectsStaleLateFrame()
{
    // 其他 run 的迟到帧被拒绝但不计错关联；本轮因缺帧仍判 NG。
    vfp::domain::ProductionCapturePort port(4);
    vfp::domain::RoundCaptureContext context;
    context.runId = QStringLiteral("RUN_STALE");
    context.roundId = 6;
    QString detail;
    QVERIFY(port.beginCaptureRound(context, &detail));
    port.beginCameraFrame(QStringLiteral("CAM_STALE"), QStringLiteral("node-1"));
    ProductionFrame stale = frame(9, 0);
    stale.runId = QStringLiteral("RUN_OLD");
    stale.roundId = context.roundId;
    QVERIFY(!port.publishCameraFrame(QStringLiteral("CAM_STALE"), stale, &detail));
    QVERIFY2(detail.contains(QStringLiteral("迟到帧")), qPrintable(detail));

    vfp::domain::RoundResult result;
    result.runId = context.runId;
    result.roundId = context.roundId;
    result.passed = true;
    result.finalPassed = true;
    QVERIFY(!port.finishCaptureRound(result));
    QVERIFY(!result.finalPassed);
    QVERIFY(result.diagnostics.filter(QStringLiteral("错关联")).isEmpty());
    QVERIFY(!result.diagnostics.filter(QStringLiteral("少收到有效关联帧")).isEmpty());
}

void ProductionFrameQueueTest::productionPortUnarmedChannelIsNotSettled()
{
    // 条件分支跳过相机节点（本轮未声明应到帧）：不得误报缺帧，也不得沿用上一轮会话。
    vfp::domain::ProductionCapturePort port(4);
    vfp::domain::RoundCaptureContext first;
    first.runId = QStringLiteral("RUN_SKIP");
    first.roundId = 1;
    QString detail;
    QVERIFY(port.beginCaptureRound(first, &detail));
    port.beginCameraFrame(QStringLiteral("CAM_SKIP"), QStringLiteral("node-1"));
    ProductionFrame published = frame(1, 0);
    published.runId = first.runId;
    published.roundId = first.roundId;
    QVERIFY(port.publishCameraFrame(QStringLiteral("CAM_SKIP"), published, &detail));
    ProductionFrame taken;
    QVERIFY(port.takeCameraFrame(QStringLiteral("CAM_SKIP"), &taken));
    vfp::domain::RoundResult firstResult;
    firstResult.runId = first.runId;
    firstResult.roundId = first.roundId;
    firstResult.passed = true;
    firstResult.finalPassed = true;
    QVERIFY(port.finishCaptureRound(firstResult));
    QVERIFY(firstResult.finalPassed);

    vfp::domain::RoundCaptureContext second;
    second.runId = first.runId;
    second.roundId = 2;
    QVERIFY(port.beginCaptureRound(second, &detail));
    vfp::domain::RoundResult secondResult;
    secondResult.runId = second.runId;
    secondResult.roundId = second.roundId;
    secondResult.passed = true;
    secondResult.finalPassed = true;
    QVERIFY(port.finishCaptureRound(secondResult));
    QVERIFY(secondResult.finalPassed);
    QVERIFY(secondResult.diagnostics.isEmpty());
}

void ProductionFrameQueueTest::productionPortCancelDiscardsPending()
{
    vfp::domain::ProductionCapturePort port(4);
    vfp::domain::RoundCaptureContext context;
    context.runId = QStringLiteral("RUN_CANCEL");
    context.roundId = 1;
    QString detail;
    QVERIFY(port.beginCaptureRound(context, &detail));
    port.beginCameraFrame(QStringLiteral("CAM_CANCEL"), QStringLiteral("node-1"));
    ProductionFrame published = frame(1, 0);
    published.runId = context.runId;
    published.roundId = context.roundId;
    QVERIFY(port.publishCameraFrame(QStringLiteral("CAM_CANCEL"), published, &detail));
    port.cancelCaptureRound();
    ProductionFrame taken;
    QVERIFY(!port.takeCameraFrame(QStringLiteral("CAM_CANCEL"), &taken));
    vfp::domain::RoundCaptureContext next;
    next.runId = context.runId;
    next.roundId = 2;
    QVERIFY(port.beginCaptureRound(next, &detail));
    QVERIFY2(!port.takeCameraFrame(QStringLiteral("CAM_CANCEL"), &taken),
             "取消轮未消费帧泄漏进下一轮");
    port.cancelCaptureRound();
}

void ProductionFrameQueueTest::productionPortGapRuleFollowsTriggerAssociation()
{
    // 触发流程：同轮帧号跳号按缺口判红；连续模式：自由运行跳号不算缺口。
    auto runGapRound = [](bool requireAssociation) {
        vfp::domain::ProductionCapturePort port(4);
        port.setRequireTriggerAssociation(requireAssociation);
        vfp::domain::RoundCaptureContext context;
        context.runId = QStringLiteral("RUN_GAP");
        context.roundId = 1;
        QString detail;
        vfp::domain::RoundResult result;
        if (!port.beginCaptureRound(context, &detail))
            return result;
        port.beginCameraFrame(QStringLiteral("CAM_GAP"), QStringLiteral("node-1"));
        ProductionFrame first = frame(10, 0);
        first.runId = context.runId;
        first.roundId = context.roundId;
        ProductionFrame second = frame(15, 0);   // 跳号 4 帧
        second.runId = context.runId;
        second.roundId = context.roundId;
        if (!port.publishCameraFrame(QStringLiteral("CAM_GAP"), first, &detail))
            return result;
        if (!port.publishCameraFrame(QStringLiteral("CAM_GAP"), second, &detail))
            return result;
        result.runId = context.runId;
        result.roundId = context.roundId;
        result.passed = true;
        result.finalPassed = true;
        port.finishCaptureRound(result);
        return result;
    };
    const auto triggerResult = runGapRound(true);
    QVERIFY(triggerResult.passed);
    QVERIFY(!triggerResult.finalPassed);
    QVERIFY(!triggerResult.diagnostics.filter(QStringLiteral("缺口")).isEmpty());

    const auto freeResult = runGapRound(false);
    QVERIFY(freeResult.passed);
    QVERIFY(freeResult.finalPassed);
    QVERIFY(freeResult.diagnostics.isEmpty());
}

void ProductionFrameQueueTest::productionPortRejectsPublishOutsideRound()
{
    vfp::domain::ProductionCapturePort port(4);
    ProductionFrame published = frame(1, 0);
    published.runId = QStringLiteral("RUN_NONE");
    published.roundId = 1;
    QString detail;
    QVERIFY(!port.publishCameraFrame(QStringLiteral("CAM_NONE"), published, &detail));
    QVERIFY2(detail.contains(QStringLiteral("未开始")), qPrintable(detail));
    port.beginCameraFrame(QStringLiteral("CAM_NONE"), QStringLiteral("node-1"));
    QCOMPARE(port.channelCount(), 0);   // 无活动轮次不建通道
    vfp::domain::RoundResult result;
    result.runId = published.runId;
    result.roundId = published.roundId;
    result.passed = true;
    result.finalPassed = true;
    QVERIFY(!port.finishCaptureRound(result));   // 未开始就结算不得伪造健康
    QVERIFY(!result.finalPassed);
    QVERIFY(!result.diagnostics.isEmpty());
}

void ProductionFrameQueueTest::productionPortBeginGuards()
{
    vfp::domain::ProductionCapturePort port(4);
    QString detail;
    vfp::domain::RoundCaptureContext empty;
    QVERIFY(!port.beginCaptureRound(empty, &detail));
    QVERIFY(!detail.isEmpty());
    vfp::domain::RoundCaptureContext context;
    context.runId = QStringLiteral("RUN_GUARD");
    context.roundId = 1;
    QVERIFY(port.beginCaptureRound(context, &detail));
    QVERIFY(!port.beginCaptureRound(context, &detail));   // 重复开始拒绝
    port.cancelCaptureRound();
    QVERIFY(port.beginCaptureRound(context, &detail));    // 取消后可重新开始
    port.cancelCaptureRound();
}

void ProductionFrameQueueTest::productionPortPublishWithoutArmStillSettles()
{
    // 未显式声明应到帧就发布：按本通道本轮已激活处理，入队帧不得逃过轮末结算。
    vfp::domain::ProductionCapturePort port(4);
    vfp::domain::RoundCaptureContext context;
    context.runId = QStringLiteral("RUN_AUTO_ARM");
    context.roundId = 1;
    QString detail;
    QVERIFY(port.beginCaptureRound(context, &detail));
    ProductionFrame published = frame(5, 0);
    published.runId = context.runId;
    published.roundId = context.roundId;
    QVERIFY(port.publishCameraFrame(QStringLiteral("CAM_AUTO"), published, &detail));
    vfp::domain::RoundResult result;
    result.runId = context.runId;
    result.roundId = context.roundId;
    result.passed = true;
    result.finalPassed = true;
    QVERIFY(port.finishCaptureRound(result));
    QVERIFY(result.finalPassed);
    QVERIFY(result.diagnostics.isEmpty());
}

void ProductionFrameQueueTest::waitTakeWakesOnPushAndTimesOut()
{
    // OP-040：SDK 回调入口队列的阻塞取帧——超时、取消、关闭都必须显式返回 false。
    ProductionFrameQueue queue(4);
    ProductionFrame out;
    QElapsedTimer timer;
    timer.start();
    QVERIFY2(!queue.waitTake(&out, 60), "空队列等待超时后必须返回 false");
    QVERIFY2(timer.elapsed() >= 40, "waitTake 未真正等待就返回（忙轮询）");

    // 取消回调立即退出（流程停止时不能卡满超时）。
    timer.restart();
    QVERIFY(!queue.waitTake(&out, 2000, []() { return true; }));
    QVERIFY2(timer.elapsed() < 500, "cancelled 返回 true 后仍等待超时");

    // 另一线程 push 唤醒等待者。
    std::thread producer([&queue]() {
        QThread::msleep(30);
        queue.push(frame(1, 7));
    });
    QVERIFY2(queue.waitTake(&out, 2000), "push 未唤醒 waitTake");
    producer.join();
    QCOMPARE(out.sequence, quint64(1));
    QCOMPARE(out.triggerId, quint64(7));
    QCOMPARE(queue.stats().taken, quint64(1));
    QCOMPARE(queue.stats().depth, 0);

    // 关闭后等待者立即返回 false，不再交付。
    queue.push(frame(2, 8));
    queue.close();
    QVERIFY(!queue.waitTake(&out, 2000));
    QCOMPARE(queue.stats().depth, 0);
}

void ProductionFrameQueueTest::waitLatestDeliversNewestAndKeepsConservation()
{
    // 自由运行回调模式：只取最新帧，旧帧被覆盖不算拒绝/缺口，且 taken + depth == pushed。
    ProductionFrameQueue queue(8);
    ProductionFrame out;
    QVERIFY(!queue.waitLatest(&out, 30));
    QVERIFY(queue.push(frame(1, 0)));
    QVERIFY(queue.push(frame(2, 0)));
    QVERIFY(queue.push(frame(3, 0)));
    QVERIFY(queue.waitLatest(&out, 100));
    QCOMPARE(out.sequence, quint64(3));
    auto stats = queue.stats();
    QCOMPARE(stats.pushed, quint64(3));
    QCOMPARE(stats.taken, quint64(3));
    QCOMPARE(stats.depth, 0);
    QCOMPARE(stats.taken + quint64(stats.depth), stats.pushed);
    QCOMPARE(stats.rejectedFull, quint64(0));
    QCOMPARE(stats.gaps, quint64(0));

    // 等待唤醒：空队列时另一线程 push，waitLatest 交付最新帧。
    std::thread producer([&queue]() {
        QThread::msleep(20);
        queue.push(frame(4, 0));
        queue.push(frame(5, 0));
    });
    QVERIFY(queue.waitLatest(&out, 2000));
    producer.join();
    // 两次 push 之间就被唤醒是合法的：此时最新帧确实是 4，5 必须仍在队列里
    if (out.sequence == quint64(4))
        QVERIFY(queue.waitLatest(&out, 100));
    QCOMPARE(out.sequence, quint64(5));
    stats = queue.stats();
    QCOMPARE(stats.taken + quint64(stats.depth), stats.pushed);

    queue.close();
    QVERIFY(!queue.waitLatest(&out, 100));
}

void ProductionFrameQueueTest::productionPortStampsGtmTriggerId()
{
    // OP-041/GTM：轮首上下文带外部触发号（GTM 单调序号）时，端口盖章用该触发号，
    // 不再自行分配轮级令牌；无外部触发号时仍由端口分配非 0 令牌。
    vfp::domain::ProductionCapturePort port(4);
    vfp::domain::RoundCaptureContext context;
    context.runId = QStringLiteral("RUN_GTM");
    context.roundId = 1;
    context.triggerId = 42;
    QString detail;
    QVERIFY2(port.beginCaptureRound(context, &detail), qPrintable(detail));
    port.beginCameraFrame(QStringLiteral("CAM_GTM"), QStringLiteral("node-1"));
    ProductionFrame published = frame(10, 0);
    published.runId = context.runId;
    published.roundId = context.roundId;
    QVERIFY2(port.publishCameraFrame(QStringLiteral("CAM_GTM"), published, &detail),
             qPrintable(detail));
    ProductionFrame taken;
    QVERIFY(port.takeCameraFrame(QStringLiteral("CAM_GTM"), &taken));
    QCOMPARE(taken.triggerId, quint64(42));
    vfp::domain::RoundResult result;
    result.runId = context.runId;
    result.roundId = context.roundId;
    result.passed = true;
    result.finalPassed = true;
    QVERIFY(port.finishCaptureRound(result));
    QVERIFY(result.finalPassed);

    // 无外部触发号：端口分配轮级令牌（非 0，且不沿用上一轮的外部触发号）。
    vfp::domain::RoundCaptureContext manual;
    manual.runId = QStringLiteral("RUN_GTM");
    manual.roundId = 2;
    QVERIFY(port.beginCaptureRound(manual, &detail));
    port.beginCameraFrame(QStringLiteral("CAM_GTM"), QStringLiteral("node-1"));
    ProductionFrame second = frame(11, 0);
    second.runId = manual.runId;
    second.roundId = manual.roundId;
    QVERIFY(port.publishCameraFrame(QStringLiteral("CAM_GTM"), second, &detail));
    ProductionFrame takenSecond;
    QVERIFY(port.takeCameraFrame(QStringLiteral("CAM_GTM"), &takenSecond));
    QVERIFY(takenSecond.triggerId != 0);
    QVERIFY(takenSecond.triggerId != 42);
    vfp::domain::RoundResult result2;
    result2.runId = manual.runId;
    result2.roundId = manual.roundId;
    result2.passed = true;
    result2.finalPassed = true;
    QVERIFY(port.finishCaptureRound(result2));
}

void ProductionFrameQueueTest::productionPortNoteDroppedFramesForbidsOk()
{
    // OP-040：SDK 回调入口队列在触发模式下丢帧（满拒绝/缺口/重复/无效帧）经端口上报，
    // 轮末必须判 NG；算法 passed 不被改写，finalPassed 判红并给出诊断。
    vfp::domain::ProductionCapturePort port(4);
    vfp::domain::RoundCaptureContext context;
    context.runId = QStringLiteral("RUN_DROP");
    context.roundId = 1;
    QString detail;
    QVERIFY(port.beginCaptureRound(context, &detail));
    port.beginCameraFrame(QStringLiteral("CAM_DROP"), QStringLiteral("node-1"));
    ProductionFrame published = frame(1, 0);
    published.runId = context.runId;
    published.roundId = context.roundId;
    QVERIFY(port.publishCameraFrame(QStringLiteral("CAM_DROP"), published, &detail));
    ProductionFrame taken;
    QVERIFY(port.takeCameraFrame(QStringLiteral("CAM_DROP"), &taken));
    port.noteDroppedFrames(QStringLiteral("CAM_DROP"), 0);   // 0 帧不上报
    port.noteDroppedFrames(QStringLiteral("CAM_UNKNOWN"), 3); // 未知通道忽略
    port.noteDroppedFrames(QStringLiteral("CAM_DROP"), 2);
    vfp::domain::RoundResult result;
    result.runId = context.runId;
    result.roundId = context.roundId;
    result.passed = true;
    result.finalPassed = true;
    QVERIFY(!port.finishCaptureRound(result));
    QVERIFY2(result.passed, "采集丢帧不得改写算法 passed");
    QVERIFY(!result.finalPassed);
    QVERIFY2(result.diagnostics.join(QStringLiteral(";")).contains(QStringLiteral("SDK 显式丢包 2 帧")),
             qPrintable(result.diagnostics.join(QStringLiteral(";"))));

    // 轮外上报忽略：不得污染下一轮。
    port.noteDroppedFrames(QStringLiteral("CAM_DROP"), 5);
    vfp::domain::RoundCaptureContext next;
    next.runId = context.runId;
    next.roundId = 2;
    QVERIFY(port.beginCaptureRound(next, &detail));
    port.beginCameraFrame(QStringLiteral("CAM_DROP"), QStringLiteral("node-1"));
    ProductionFrame second = frame(2, 0);
    second.runId = next.runId;
    second.roundId = next.roundId;
    QVERIFY(port.publishCameraFrame(QStringLiteral("CAM_DROP"), second, &detail));
    ProductionFrame takenSecond;
    QVERIFY(port.takeCameraFrame(QStringLiteral("CAM_DROP"), &takenSecond));
    vfp::domain::RoundResult result2;
    result2.runId = next.runId;
    result2.roundId = next.roundId;
    result2.passed = true;
    result2.finalPassed = true;
    QVERIFY(port.finishCaptureRound(result2));
    QVERIFY(result2.finalPassed);
}

QTEST_MAIN(ProductionFrameQueueTest)
#include "production_frame_queue_test.moc"
