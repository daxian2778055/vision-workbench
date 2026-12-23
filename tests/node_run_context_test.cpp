// NodeRunContextTest（词条切片 C P2c 期：算子侧改持块）——归属接线与读面的真图座。
// 四腿：节点上下文与执行器同源、执行器析构后节点上下文清空、未接管节点归属槽为空、
// 单例兜底（静态当前上下文与执行器同源）。fixture 用真场景与真节点（场景自建节点）。
// 红臂破坏位 = 析构内的归属清空段（移除即已死执行器在节点上留指向）——清空腿当场红，余腿原样绿。
#include <QtTest>
#include "FlowExecutorToken.h"
#include <QPointF>

#include "DataObject.h"
#include "FlowExecutor.h"
#include "FlowScene.h"
#include "HalconNode.h"
#include "NodeBase.h"
#include "OpencvUtil.h"

#include <QMutex>
#include <QWaitCondition>
#include <atomic>
#include <thread>

namespace {

/// 停在 run() 内的真实 HalconNode：用于放大 worker 尚未退出、GUI 又发起预览的窗口。
class PreviewGateNode final : public HalconNode
{
public:
    PreviewGateNode() : HalconNode(nullptr) {}

    using HalconNode::executePreview;

    void setMemberOutputImageForTest(const ImageFrame &image)
    {
        m_outputImage = image;
    }

    void run(bool) override
    {
        ++runCalls;
        const int current = ++activeCalls;
        int observed = maxOverlap.load(std::memory_order_acquire);
        while (current > observed
               && !maxOverlap.compare_exchange_weak(observed, current,
                                                     std::memory_order_acq_rel,
                                                     std::memory_order_acquire)) {
        }
        {
            QMutexLocker locker(&gateMutex);
            if (!release.load(std::memory_order_acquire))
                gateCondition.wait(&gateMutex, 10000);
        }
        m_outputImage = m_inputImage;
        --activeCalls;
    }

    std::atomic<int> runCalls{0};
    std::atomic<int> activeCalls{0};
    std::atomic<int> maxOverlap{0};
    std::atomic<bool> release{false};
    QMutex gateMutex;
    QWaitCondition gateCondition;
};

}   // namespace

class NodeRunContextTest : public QObject
{
    Q_OBJECT

private slots:
    void testNodeContextSameSourceAsExecutor();  // 挂场景后节点上下文与执行器同源
    void testContextClearedOnExecutorDeath();   // 执行器析构后节点上下文清空
    void testNodeWithoutContextHasEmptySlot();  // 未被接管的节点归属槽为空
    void testCurrentContextFallbackHolds();     // 单例兜底：静态当前上下文与执行器同源
    void testPreviewSkipsWhileNodeExecutionIsActive();
    void testImageGettersUseSnapshotsWhileExecutionIsBusy();
};

void NodeRunContextTest::testNodeContextSameSourceAsExecutor()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::LOGIC, QPointF(0, 0), QStringLiteral("ctx_node"));
    QVERIFY(node != nullptr);

    auto executorToken = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor &executor = *executorToken->executor();
    executor.setFlowScene(&scene);

    // 归属上下文已交到节点上，且与执行器同源（同一块 ⇒ 状态读数一致）
    QVERIFY(node->ownerContext() != nullptr);
    QCOMPARE(node->ownerContext()->state(), executor.getState());
    QCOMPARE(node->ownerContext()->flowMode(), executor.getFlowMode());

    // 执行器状态一变，节点侧读面同步（对照断言：块状态＝主体状态）
    executor.stopExecution();
    QCOMPARE(node->ownerContext()->state(), ExecutionState::Stopped);
    QCOMPARE(node->ownerContext()->state(), executor.getState());
}

void NodeRunContextTest::testContextClearedOnExecutorDeath()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::LOGIC, QPointF(0, 0), QStringLiteral("ctx_node"));
    QVERIFY(node != nullptr);
    {
        auto executorToken = FlowExecutorToken::create(new FlowExecutor());
        FlowExecutor &executor = *executorToken->executor();
        executor.setFlowScene(&scene);
        QVERIFY(node->ownerContext() != nullptr);
    }
    // 执行器已死：节点上不得留指向（今天的语义原样）
    QVERIFY(node->ownerContext() == nullptr);
    QVERIFY(node->ownerExecutor() == nullptr);
}

void NodeRunContextTest::testNodeWithoutContextHasEmptySlot()
{
    FlowScene scene;
    NodeBase *node = scene.createNode(NodeBase::LOGIC, QPointF(0, 0), QStringLiteral("lonely"));
    QVERIFY(node != nullptr);
    // 设计期与自检路径：没有执行器上下文 ⇒ 归属槽为空
    QVERIFY(node->ownerContext() == nullptr);
    QVERIFY(node->ownerExecutor() == nullptr);
}

void NodeRunContextTest::testCurrentContextFallbackHolds()
{
    auto executorToken = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor &executor = *executorToken->executor();
    const auto ctx = FlowExecutor::currentContext();
    QVERIFY(ctx != nullptr);
    // 兜底块与执行器同源
    QCOMPARE(ctx->state(), executor.getState());
    QCOMPARE(ctx->flowMode(), executor.getFlowMode());
}

void NodeRunContextTest::testPreviewSkipsWhileNodeExecutionIsActive()
{
    PreviewGateNode node;
    node.init();
    node.setAutoPreviewEnabled(true);
    const cv::Mat image(32, 32, CV_8UC1, cv::Scalar(96));
    auto input = QSharedPointer<DataObject>::create();
    input->setImage(OpencvUtil::matToImage(image));
    node.setInputData(0, input);

    std::thread worker([&] { node.execute(); });
    QElapsedTimer waitTimer;
    waitTimer.start();
    while (node.activeCalls.load(std::memory_order_acquire) == 0
           && waitTimer.elapsed() < 5000) {
        std::this_thread::yield();
    }
    if (node.activeCalls.load() == 0) {
        node.release.store(true, std::memory_order_release);
        node.gateCondition.wakeAll();
        worker.join();
        QFAIL("worker 未进入门控 run()，无法构造预览并发窗口");
    }

    // 模拟 stop 后旧 worker 仍在节点内：上下文已不是 Running，旧守卫会放行预览。
    auto context = std::make_shared<FlowRunContext>();
    context->setState(ExecutionState::Stopped);
    node.setOwnerContext(context);

    // 旧实现会让 GUI 预览第二次进入门控；释放线程看到第二次调用就立刻放行，
    // 避免测试在 GUI 线程等待门控的 10 秒超时。修复后预览被跳过，由定时器兜底释放。
    std::thread releaser([&] {
        QElapsedTimer releaseTimer;
        releaseTimer.start();
        while (node.runCalls.load(std::memory_order_acquire) < 2
               && releaseTimer.elapsed() < 250) {
            std::this_thread::yield();
        }
        node.release.store(true, std::memory_order_release);
        node.gateCondition.wakeAll();
    });
    node.executePreview();

    releaser.join();
    worker.join();

    QCOMPARE(node.runCalls.load(), 1);
    QCOMPARE(node.maxOverlap.load(), 1);
    QCOMPARE(node.activeCalls.load(), 0);

    // 旧 worker 完全退出后，预览必须恢复，不能被永久抑制。
    node.executePreview();
    QCOMPARE(node.runCalls.load(), 2);
    QCOMPARE(node.maxOverlap.load(), 1);

    // 执行器传播/结果收集段也会持有同一把递归锁并登记活动。模拟尚未进入 run()
    // 的外层执行：预览必须跳过，且不能误清活动计数。
    QVERIFY(node.executionMutex().tryLock());
    node.beginExecutionActivity();
    node.executePreview();
    QCOMPARE(node.runCalls.load(), 2);
    node.endExecutionActivity();
    node.executionMutex().unlock();
    node.executePreview();
    QCOMPARE(node.runCalls.load(), 3);
}

void NodeRunContextTest::testImageGettersUseSnapshotsWhileExecutionIsBusy()
{
    PreviewGateNode node;
    node.init();
    const cv::Mat inputMat(24, 32, CV_8UC1, cv::Scalar(70));
    const ImageFrame inputImage = OpencvUtil::matToImage(inputMat);
    node.setInputImage(inputImage);

    auto inputData = QSharedPointer<DataObject>::create();
    inputData->setImage(inputImage);
    node.setInputData(0, inputData);

    const cv::Mat outputMat(12, 16, CV_8UC1, cv::Scalar(190));
    const ImageFrame outputImage = OpencvUtil::matToImage(outputMat);
    auto outputData = QSharedPointer<DataObject>::create();
    outputData->setImage(outputImage);
    node.setOutputData(0, outputData);
    node.setMemberOutputImageForTest(outputImage);

    // 空闲时读取当前成员；setter/getter 都经过执行锁。
    QVERIFY(node.getInputImage().IsInitialized());
    QVERIFY(node.getOutputImage().IsInitialized());

    QVERIFY(node.executionMutex().tryLock());
    node.beginExecutionActivity();

    // 模拟旧 worker 正在执行：getter 不得阻塞等待执行锁，也不得读取未保护成员。
    QElapsedTimer timer;
    timer.start();
    const ImageFrame busyInput = node.getInputImage();
    const ImageFrame busyOutput = node.getOutputImage();
    QVERIFY(timer.elapsed() < 1000);
    QVERIFY(busyInput.IsInitialized());
    QVERIFY(busyOutput.IsInitialized());

    node.endExecutionActivity();
    node.executionMutex().unlock();

    const cv::Mat inputSnapshot = OpencvUtil::imageToMat(ImageFrame(busyInput));
    const cv::Mat outputSnapshot = OpencvUtil::imageToMat(ImageFrame(busyOutput));
    QCOMPARE(inputSnapshot.size(), inputMat.size());
    QCOMPARE(outputSnapshot.size(), outputMat.size());
    QCOMPARE(inputSnapshot.at<uchar>(0, 0), 70);
    QCOMPARE(outputSnapshot.at<uchar>(0, 0), 190);

    // 跨线程短压力：写侧持有执行锁替换成员，读侧 tryLock 失败时走端口快照。
    std::atomic<bool> stop{false};
    std::atomic<int> readFailures{0};
    std::thread writer([&] {
        for (int i = 0; i < 200; ++i) {
            QMutexLocker locker(&node.executionMutex());
            node.setMemberOutputImageForTest((i % 2) ? outputImage : inputImage);
        }
        stop.store(true, std::memory_order_release);
    });
    std::thread reader([&] {
        while (!stop.load(std::memory_order_acquire)) {
            const ImageFrame input = node.getInputImage();
            const ImageFrame output = node.getOutputImage();
            if (!input.IsInitialized() || !output.IsInitialized())
                ++readFailures;
        }
    });
    writer.join();
    reader.join();
    QCOMPARE(readFailures.load(), 0);
}

QTEST_MAIN(NodeRunContextTest)
#include "node_run_context_test.moc"
