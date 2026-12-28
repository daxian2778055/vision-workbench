// DisplayFrameMailboxTest（WS-22）：界面收图“最新一帧”信箱的纯数据契约。
// 钉住：同一节点同一类别只保留最新一帧（旧帧立即释放）、合并唤醒、取走即清空；
// 界面线程卡住期间从工作线程连续投递 500 万像素彩色帧，信箱只留一帧、进程内存不随轮数增长。
#include <QtTest>
#include <QSignalSpy>
#include <QThread>
#include <atomic>

#include "DisplayFrameMailbox.h"
#include "DelayNode.h"
#include "FlowExecutor.h"
#include "ImageFrame.h"
#include "NodeBase.h"

#if defined(Q_OS_WIN)
#  include <windows.h>
#  include <psapi.h>
#endif

namespace {

quint64 processPrivateBytes()
{
#if defined(Q_OS_WIN)
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc), sizeof(pmc))) {
        return static_cast<quint64>(pmc.PrivateUsage);
    }
#endif
    return 0;
}

ImageFrame makeColorFrame(int width, int height, uchar value)
{
    cv::Mat mat(height, width, CV_8UC3, cv::Scalar(value, value, value));
    return ImageFrame(mat);
}

} // namespace

class DisplayFrameMailboxTest : public QObject
{
    Q_OBJECT

private slots:
    void latestFrameWinsPerNodeAndReleasesOld();
    void wakeCoalescesUntilDrained();
    void blockedUiDoesNotGrowMemory();
};

void DisplayFrameMailboxTest::latestFrameWinsPerNodeAndReleasesOld()
{
    DisplayFrameMailbox mailbox;
    DelayNode nodeA;
    DelayNode nodeB;
    const QPointer<NodeBase> guardA(&nodeA);
    const QPointer<NodeBase> guardB(&nodeB);

    cv::Mat matA1(64, 64, CV_8UC1, cv::Scalar(10));
    cv::Mat keepA1 = matA1;   // 同一缓冲的第二个引用，用来观察信箱是否释放旧帧
    mailbox.post(QPointer<FlowExecutor>(), guardA, ImageFrame(matA1), 1, true);
    QCOMPARE(mailbox.pendingCount(), 1);
    QCOMPARE(keepA1.u->refcount, 3);   // matA1 + keepA1 + 信箱
    matA1.release();
    QCOMPARE(keepA1.u->refcount, 2);   // keepA1 + 信箱

    // 同一节点再来一帧：旧帧立即释放，只留最新一帧
    cv::Mat matA2(64, 64, CV_8UC1, cv::Scalar(20));
    mailbox.post(QPointer<FlowExecutor>(), guardA, ImageFrame(matA2), 2, true);
    QCOMPARE(mailbox.pendingCount(), 1);
    QCOMPARE(mailbox.replacedCount(), quint64(1));
    QCOMPARE(keepA1.u->refcount, 1);   // 信箱已释放旧帧，只剩 keepA1

    // 另一节点独立保留；ready 与 available 两类互不覆盖
    cv::Mat matB(64, 64, CV_8UC1, cv::Scalar(30));
    mailbox.post(QPointer<FlowExecutor>(), guardB, ImageFrame(matB), 2, false);
    QCOMPARE(mailbox.pendingCount(), 2);
    mailbox.post(QPointer<FlowExecutor>(), guardA, ImageFrame(matA2), 2, false);
    QCOMPARE(mailbox.pendingCount(), 3);

    const QVector<DisplayFrameMailbox::Frame> frames = mailbox.takeAll();
    QCOMPARE(frames.size(), 3);
    QCOMPARE(mailbox.pendingCount(), 0);
    int readyA = 0;
    int availableA = 0;
    int availableB = 0;
    for (const auto &frame : frames) {
        if (frame.node == guardA && frame.ready) {
            ++readyA;
            QCOMPARE(frame.generation, quint64(2));
            QCOMPARE(frame.image.mat().at<uchar>(0, 0), uchar(20));
        } else if (frame.node == guardA) {
            ++availableA;
        } else if (frame.node == guardB) {
            ++availableB;
        }
    }
    QCOMPARE(readyA, 1);
    QCOMPARE(availableA, 1);
    QCOMPARE(availableB, 1);
}

void DisplayFrameMailboxTest::wakeCoalescesUntilDrained()
{
    DisplayFrameMailbox mailbox;
    DelayNode node;
    const QPointer<NodeBase> guard(&node);
    QSignalSpy wakeSpy(&mailbox, &DisplayFrameMailbox::framesPending);
    QVERIFY(wakeSpy.isValid());

    for (int i = 0; i < 5; ++i)
        mailbox.post(QPointer<FlowExecutor>(), guard, makeColorFrame(32, 32, uchar(i)), quint64(i + 1), true);
    QCOMPARE(wakeSpy.count(), 1);   // 未取走前只唤醒一次
    QCOMPARE(mailbox.pendingCount(), 1);
    QCOMPARE(mailbox.replacedCount(), quint64(4));

    const auto frames = mailbox.takeAll();
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.first().generation, quint64(5));
    QCOMPARE(frames.first().image.mat().at<cv::Vec3b>(0, 0)[0], uchar(4));

    mailbox.post(QPointer<FlowExecutor>(), guard, makeColorFrame(32, 32, 9), 6, true);
    QCOMPARE(wakeSpy.count(), 2);   // 取空后下一次投递重新唤醒
}

void DisplayFrameMailboxTest::blockedUiDoesNotGrowMemory()
{
    // 人为卡住界面线程：主线程睡住不取帧，工作线程连续投递 40 帧 500 万像素彩色图
    // （每帧约 15 MB；不合并会堆积约 600 MB）。信箱只留最新一帧，内存不随轮数增长。
    constexpr int kWidth = 2448;
    constexpr int kHeight = 2048;
    constexpr int kFrames = 40;
    DisplayFrameMailbox mailbox;
    DelayNode node;
    const QPointer<NodeBase> guard(&node);

    const quint64 baseline = processPrivateBytes();
    std::atomic<bool> done{false};
    std::atomic<int> posted{0};
    QThread *producer = QThread::create([&]() {
        for (int i = 0; i < kFrames; ++i) {
            mailbox.post(QPointer<FlowExecutor>(), guard,
                         makeColorFrame(kWidth, kHeight, uchar(i)), quint64(i + 1), true);
            posted.fetch_add(1, std::memory_order_release);
        }
        done.store(true, std::memory_order_release);
    });
    producer->start();
    // 主线程（界面线程）被卡住：不处理事件、不取帧，只等待工作线程投完
    QTRY_VERIFY_WITH_TIMEOUT(done.load(std::memory_order_acquire), 30000);
    producer->wait(5000);
    delete producer;

    QCOMPARE(posted.load(), kFrames);
    QCOMPARE(mailbox.pendingCount(), 1);
    QCOMPARE(mailbox.replacedCount(), quint64(kFrames - 1));
    const quint64 after = processPrivateBytes();
    const quint64 growth = after > baseline ? after - baseline : 0;
    qInfo("MAILBOX_MEMORY_BENCH frames=%d frame_bytes=%d baseline=%llu after=%llu growth=%llu",
          kFrames, kWidth * kHeight * 3, static_cast<unsigned long long>(baseline),
          static_cast<unsigned long long>(after), static_cast<unsigned long long>(growth));
    if (baseline > 0) {
        // 一帧 15 MB + 分配器余量；不合并时 40 帧约 600 MB
        QVERIFY2(growth < 120ull * 1024ull * 1024ull,
                 qPrintable(QStringLiteral("界面卡住期间内存增长 %1 MB，超过一帧余量上限（40 帧约 600 MB）")
                                .arg(double(growth) / (1024.0 * 1024.0), 0, 'f', 1)));
    }

    const auto frames = mailbox.takeAll();
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.first().generation, quint64(kFrames));
    QCOMPARE(frames.first().image.mat().at<cv::Vec3b>(0, 0)[0], uchar(kFrames - 1));
}

QTEST_MAIN(DisplayFrameMailboxTest)
#include "display_frame_mailbox_test.moc"
