// OP-041：生产 FIFO 纯数据契约。无相机/SDK/UI 依赖。
#include <QtTest/QtTest>

#include "ProductionFrameQueue.h"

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
    queue.noteSdkLostPackets(7);

    const ProductionFrameQueue::Stats stats = queue.stats();
    QCOMPARE(stats.pushed, quint64(3));
    QCOMPARE(stats.gaps, quint64(2));
    QCOMPARE(stats.duplicates, quint64(1));
    QCOMPARE(stats.rejectedFull, quint64(0));
    QCOMPARE(stats.sdkLostPackets, quint64(7));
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
