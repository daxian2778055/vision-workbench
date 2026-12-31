// 全局相机关闭的消费者闸（2026-10-25 复核 P2-4）。
//
// 缺陷：GlobalCameraManager::closeCamera 无条件拆句柄；消费者账（markCameraUsed /
// isCameraUsed / consumersForCamera）虽在，但查询侧没有任何生产调用点。相机管理对话框是
// 非模态的——运行中可以直接解绑；自动重连也会关掉一台可能被别的节点共享的相机。别的消费者
// 正拿着裸句柄在 MV_CC_GetOneFrameTimeout 里 ⇒ UAF / 驱动崩溃。
//
// 修法：closeCamera(name, force=false) 在仍有消费者时拒绝并返回 false；只有明确知道自己在
// 拆全场（关机清理）或自己是唯一消费者（自动重连）时才 force。
// 本用例不需要真机：闸在"取句柄"之前执行，账目可直接验。
#include "GlobalCameraManager.h"
#include "GlobalCameraDialog.h"
#include "SessionManager.h"
#include <QApplication>
#include <QMessageBox>
#include <QPushButton>
#include <QLabel>
#include <QScopeGuard>
#include <QTimer>
#include <QElapsedTimer>
#include <QMutex>
#include <QSet>
#include <QThread>
#include <atomic>
#include <thread>
#include <vector>

#include <QtTest/QtTest>

class GlobalCameraConsumerGateTest : public QObject
{
    Q_OBJECT
private slots:
    void init();
    void closeRefusedWhileConsumersExist();
    void forceOverridesConsumerGate();
    void closeAllowedAfterLastConsumerLeaves();
    void closeIfSoleConsumerRequiresExactlyOneOwner();
    void concurrentConsumerRegistrationRemainsConsistent();
    // r19 P1-4：同一句柄的 SDK 调用必须串行（并发取图是 UB）
    void sdkMutexIsPerHandle();
    void pixelFormatCacheKeepsOtherParams();   // P5：像素格式回填不得重置曝光/增益/帧率
    void deviceBindingRejectsDuplicate();       // P5：同一物理设备不能被两台相机同时绑定
    // OP-040：共享相机单 owner 采集租约（触发→取帧整段独占）
    void leaseIsSingleOwnerAndReleasesOnDemand();
    void leaseWaitWakesOnReleaseAndHonoursCancel();
    void leaseConcurrentAcquireHasSingleWinner();
    void globalFrameDispatchIsSingleOwnerAndQueuesSecondFrame();
    void unownedFramesWaitForFirstLeaseAndLastOwnerFallback();
    void closeFailureReasonDistinguishesConsumers();
    void configWritesRefusedByGateAndRole();
};

namespace {
// 用管理器构造时自带的默认相机名（Camera1..8 已在 initializeDefaultCameras 注册）；
// 自造的名字会先被"相机不存在"分支拒掉，验不出消费者闸。
const QString kCam = QStringLiteral("Camera1");

struct RecordingSink : IGlobalCameraFrameSink
{
    int count = 0;
    quint64 lastFrame = 0;
    void onGlobalFrame(const QString &, const GlobalCameraFrame &frame) override
    {
        ++count;
        lastFrame = frame.frameNum;
    }
};
}

void GlobalCameraConsumerGateTest::init()
{
    auto *m = GlobalCameraManager::instance();
    // 清干净上一个用例可能留下的账
    for (const QString &c : m->consumersForCamera(kCam))
        m->markCameraUnused(kCam, c);
}

void GlobalCameraConsumerGateTest::closeRefusedWhileConsumersExist()
{
    auto *m = GlobalCameraManager::instance();
    QVERIFY(m->markCameraUsed(kCam, QStringLiteral("consumer-A")));
    QVERIFY(m->markCameraUsed(kCam, QStringLiteral("consumer-B")));
    QCOMPARE(m->consumersForCamera(kCam).size(), 2);

    // 核心断言：还有消费者 ⇒ 拒绝关闭（不得拆句柄）
    QVERIFY2(!m->closeCamera(kCam),
             "仍有消费者时 closeCamera 返回了 true：句柄可能在别人取图时被拆（P2-4）");
    QVERIFY2(m->lastCloseFailure(kCam).contains(QStringLiteral("仍被")),
             "有消费者时关闭失败原因必须写明仍被图像源使用");
}

void GlobalCameraConsumerGateTest::forceOverridesConsumerGate()
{
    auto *m = GlobalCameraManager::instance();
    QVERIFY(m->markCameraUsed(kCam, QStringLiteral("consumer-A")));

    // force：调用方明确知道自己在拆全场（关机清理 / 唯一消费者）。相机本就没打开，
    // 因此这里应返回 true（"未打开"是成功态），而不是被消费者闸拦成 false。
    QVERIFY2(m->closeCamera(kCam, /*force*/ true),
             "force=true 时仍被消费者闸拦住（关机清理会关不掉相机）");
}

void GlobalCameraConsumerGateTest::closeAllowedAfterLastConsumerLeaves()
{
    auto *m = GlobalCameraManager::instance();
    QVERIFY(m->markCameraUsed(kCam, QStringLiteral("consumer-A")));
    QVERIFY(!m->closeCamera(kCam));            // 有消费者 → 拒
    m->markCameraUnused(kCam, QStringLiteral("consumer-A"));
    QVERIFY(m->consumersForCamera(kCam).isEmpty());
    QVERIFY2(m->closeCamera(kCam), "最后一个消费者离开后仍拒绝关闭（闸把相机永久锁死了）");
}

void GlobalCameraConsumerGateTest::closeIfSoleConsumerRequiresExactlyOneOwner()
{
    auto *m = GlobalCameraManager::instance();
    const QString ownerA = QStringLiteral("flow-A/camera-source");
    const QString ownerB = QStringLiteral("flow-B/camera-source");
    QVERIFY(m->markCameraUsed(kCam, ownerA));
    QVERIFY(m->markCameraUsed(kCam, ownerB));

    // 两个流程共享时，任一消费者都不能以“唯一消费者”为理由强拆句柄。
    QVERIFY(!m->closeIfSoleConsumer(kCam, ownerA));
    QVERIFY(!m->closeIfSoleConsumer(kCam, ownerB));
    QCOMPARE(m->consumersForCamera(kCam).size(), 2);

    m->markCameraUnused(kCam, ownerB);
    QCOMPARE(m->consumersForCamera(kCam), QStringList{ownerA});
    // 非登记调用者不能借唯一消费者路径关闭；本人可以关闭未打开的相机（成功态）。
    QVERIFY(!m->closeIfSoleConsumer(kCam, ownerB));
    QVERIFY(m->closeIfSoleConsumer(kCam, ownerA));
    // 关闭仲裁不代替节点析构/改名时的消费者注销；按既有生命周期显式离开。
    m->markCameraUnused(kCam, ownerA);
    QVERIFY(m->consumersForCamera(kCam).isEmpty());
}

void GlobalCameraConsumerGateTest::concurrentConsumerRegistrationRemainsConsistent()
{
    auto *m = GlobalCameraManager::instance();
    constexpr int kFlowCount = 8;
    constexpr int kIterations = 100;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    threads.reserve(kFlowCount);
    for (int flow = 0; flow < kFlowCount; ++flow) {
        threads.emplace_back([m, flow, &failures] {
            const QString consumer = QStringLiteral("flow-%1").arg(flow);
            for (int iteration = 0; iteration < kIterations; ++iteration) {
                if (!m->markCameraUsed(kCam, consumer))
                    failures.fetch_add(1, std::memory_order_relaxed);
                m->markCameraUnused(kCam, consumer);
            }
            if (!m->markCameraUsed(kCam, consumer))
                failures.fetch_add(1, std::memory_order_relaxed);
        });
    }
    for (auto &thread : threads)
        thread.join();
    QCOMPARE(failures.load(std::memory_order_acquire), 0);

    const QStringList consumers = m->consumersForCamera(kCam);
    QCOMPARE(consumers.size(), kFlowCount);
    QCOMPARE(QSet<QString>(consumers.begin(), consumers.end()).size(), kFlowCount);
    for (int flow = 0; flow < kFlowCount; ++flow)
        m->markCameraUnused(kCam, QStringLiteral("flow-%1").arg(flow));
    QVERIFY(m->consumersForCamera(kCam).isEmpty());
}

void GlobalCameraConsumerGateTest::sdkMutexIsPerHandle()
{
    // ① 同一句柄 → 同一把锁
    void *h1 = reinterpret_cast<void *>(0x1000);
    void *h2 = reinterpret_cast<void *>(0x2000);
    QVERIFY(&GlobalCameraManager::sdkMutexFor(h1) == &GlobalCameraManager::sdkMutexFor(h1));
    // ② 不同句柄 → 不同锁（一把全局锁会把两台相机也串成一台）
    QVERIFY(&GlobalCameraManager::sdkMutexFor(h1) != &GlobalCameraManager::sdkMutexFor(h2));

    // ③ 两线程抢同一句柄的锁：临界区必须互斥
    std::atomic<int> inside(0);
    std::atomic<int> overlaps(0);
    auto worker = [&]() {
        for (int i = 0; i < 200; ++i) {
            QMutexLocker locker(&GlobalCameraManager::sdkMutexFor(h1));
            if (inside.fetch_add(1) != 0)
                ++overlaps;
            std::this_thread::yield();
            inside.fetch_sub(1);
        }
    };
    std::thread a(worker);
    std::thread b(worker);
    a.join();
    b.join();
    QCOMPARE(int(overlaps), 0);   // 同一句柄的临界区从不重叠
}

void GlobalCameraConsumerGateTest::pixelFormatCacheKeepsOtherParams()
{
    auto *m = GlobalCameraManager::instance();
    // 先造一份"非默认"的参数快照（默认曝光 10000/增益 0/帧率 30）
    CameraParams full;
    full.exposureTime = 4567.0;
    full.gain = 12.5;
    full.frameRate = 60.0;
    full.triggerMode = QStringLiteral("On");
    full.triggerSource = QStringLiteral("Software");
    m->updateCameraCache(kCam, full);

    // P5 修前：MVS 用只填 pixelFormat 的默认 CameraParams 整体覆盖 → 全被重置
    m->updateCameraPixelFormatCache(kCam, QStringLiteral("Mono10Packed"));
    const CameraParams after = m->cameras().value(kCam).params;
    QCOMPARE(after.pixelFormat, QStringLiteral("Mono10Packed"));
    QVERIFY2(qAbs(after.exposureTime - 4567.0) < 1e-6, "像素格式回填把曝光重置了");
    QVERIFY2(qAbs(after.gain - 12.5) < 1e-6, "像素格式回填把增益重置了");
    QVERIFY2(qAbs(after.frameRate - 60.0) < 1e-6, "像素格式回填把帧率重置了");
    QCOMPARE(after.triggerMode, QStringLiteral("On"));
    QCOMPARE(after.triggerSource, QStringLiteral("Software"));
}

void GlobalCameraConsumerGateTest::deviceBindingRejectsDuplicate()
{
    auto *m = GlobalCameraManager::instance();
    // 用两个默认相机（Camera1/Camera2）验证占用闸
    const QString other = QStringLiteral("Camera2");
    const QString dev = QStringLiteral("GigE: TEST-CAM (IP: 192.168.1.99)");
    // 先清掉两相机原有绑定，避免测试间互相污染
    m->setCameraDevice(kCam, QString());
    m->setCameraDevice(other, QString());
    QVERIFY(m->setCameraDevice(kCam, dev));
    QVERIFY2(!m->setCameraDevice(other, dev), "同一物理设备被两台相机绑定，UI 的[已被占用]只是装饰");
    // 同相机重复设同一设备允许（绑定刷新路径）
    QVERIFY(m->setCameraDevice(kCam, dev));
    // 清理
    m->setCameraDevice(kCam, QString());
    m->setCameraDevice(other, QString());
}

void GlobalCameraConsumerGateTest::leaseIsSingleOwnerAndReleasesOnDemand()
{
    auto *m = GlobalCameraManager::instance();
    const QString cam = QStringLiteral("Camera3");
    m->releaseCameraLease(cam, QStringLiteral("owner-A"));
    m->releaseCameraLease(cam, QStringLiteral("owner-B"));
    QVERIFY(m->cameraLeaseOwner(cam).isEmpty());

    // ① 首个 owner 取得租约；同一 owner 重入成功（自动重连递归取图不得自锁）。
    QVERIFY(m->acquireCameraLease(cam, QStringLiteral("owner-A"), 50));
    QVERIFY(m->acquireCameraLease(cam, QStringLiteral("owner-A"), 50));
    QCOMPARE(m->cameraLeaseOwner(cam), QStringLiteral("owner-A"));

    // ② 另一 owner 等待超时：返回 false 且 detail 说明当前持有者与等待时长（可见失败）。
    QString detail;
    QElapsedTimer timer;
    timer.start();
    QVERIFY2(!m->acquireCameraLease(cam, QStringLiteral("owner-B"), 80, &detail),
             "另一流程在租约被占用时仍取得了采集权");
    QVERIFY2(timer.elapsed() >= 60, "租约等待未真正阻塞就超时返回");
    QVERIFY2(detail.contains(QStringLiteral("owner-A")), qPrintable(detail));
    QVERIFY2(detail.contains(QStringLiteral("实际等待")), qPrintable(detail));
    QVERIFY2(detail.contains(QStringLiteral("80")), qPrintable(detail));
    QCOMPARE(m->cameraLeaseOwner(cam), QStringLiteral("owner-A"));

    // ③ 非持有者释放无效：不得抢走别人的租约。
    m->releaseCameraLease(cam, QStringLiteral("owner-B"));
    QCOMPARE(m->cameraLeaseOwner(cam), QStringLiteral("owner-A"));

    // ④ 持有者释放后另一 owner 立即取得。
    m->releaseCameraLease(cam, QStringLiteral("owner-A"));
    QVERIFY(m->cameraLeaseOwner(cam).isEmpty());
    QVERIFY(m->acquireCameraLease(cam, QStringLiteral("owner-B"), 50));
    QCOMPARE(m->cameraLeaseOwner(cam), QStringLiteral("owner-B"));
    m->releaseCameraLease(cam, QStringLiteral("owner-B"));
    QVERIFY(m->cameraLeaseOwner(cam).isEmpty());
}

void GlobalCameraConsumerGateTest::leaseWaitWakesOnReleaseAndHonoursCancel()
{
    auto *m = GlobalCameraManager::instance();
    const QString cam = QStringLiteral("Camera4");
    m->releaseCameraLease(cam, QStringLiteral("owner-A"));
    m->releaseCameraLease(cam, QStringLiteral("owner-B"));
    QVERIFY(m->acquireCameraLease(cam, QStringLiteral("owner-A"), 50));

    // 等待者被 release 唤醒（不是等满超时）。
    std::atomic<bool> acquired{false};
    QElapsedTimer timer;
    timer.start();
    std::thread waiter([&]() {
        acquired.store(m->acquireCameraLease(cam, QStringLiteral("owner-B"), 2000));
    });
    QThread::msleep(40);
    m->releaseCameraLease(cam, QStringLiteral("owner-A"));
    waiter.join();
    QVERIFY2(acquired.load(), "release 未唤醒等待租约的流程");
    QVERIFY2(timer.elapsed() < 1000, "等待者没有在 release 后立即被唤醒");
    QCOMPARE(m->cameraLeaseOwner(cam), QStringLiteral("owner-B"));
    m->releaseCameraLease(cam, QStringLiteral("owner-B"));

    // cancelled 返回 true 时立即放弃等待（流程停止不能卡满超时）。
    QVERIFY(m->acquireCameraLease(cam, QStringLiteral("owner-A"), 50));
    timer.restart();
    QVERIFY(!m->acquireCameraLease(cam, QStringLiteral("owner-B"), 2000, nullptr,
                                   []() { return true; }));
    QVERIFY2(timer.elapsed() < 500, "cancelled 后仍等待超时");
    m->releaseCameraLease(cam, QStringLiteral("owner-A"));
}

void GlobalCameraConsumerGateTest::leaseConcurrentAcquireHasSingleWinner()
{
    auto *m = GlobalCameraManager::instance();
    const QString cam = QStringLiteral("Camera5");
    constexpr int kOwners = 8;
    for (int i = 0; i < kOwners; ++i)
        m->releaseCameraLease(cam, QStringLiteral("owner-%1").arg(i));
    std::atomic<int> winners{0};
    std::atomic<int> inside{0};
    std::atomic<int> overlaps{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < kOwners; ++i) {
        threads.emplace_back([&, i]() {
            const QString owner = QStringLiteral("owner-%1").arg(i);
            if (m->acquireCameraLease(cam, owner, 2000)) {
                winners.fetch_add(1);
                if (inside.fetch_add(1) != 0)
                    overlaps.fetch_add(1);
                QThread::msleep(20);
                inside.fetch_sub(1);
                m->releaseCameraLease(cam, owner);
            }
        });
    }
    for (auto &t : threads)
        t.join();
    QCOMPARE(int(overlaps), 0);   // 同一时刻只有一个 owner 在采集临界区
    QCOMPARE(int(winners), kOwners);
    QVERIFY(m->cameraLeaseOwner(cam).isEmpty());
}

void GlobalCameraConsumerGateTest::globalFrameDispatchIsSingleOwnerAndQueuesSecondFrame()
{
    // OP-040/EXEC-204：回调帧单播归属——有租约投持有者，无租约（算法阶段）投给最近
    // 持有者接住第二帧，绝不广播给另一流程造成同一工件重复处理。
    auto *m = GlobalCameraManager::instance();
    const QString cam = QStringLiteral("Camera7");
    RecordingSink sinkA, sinkB;
    m->injectGlobalFrameBindingForTest(cam, QStringLiteral("owner-A"), &sinkA);
    m->injectGlobalFrameBindingForTest(cam, QStringLiteral("owner-B"), &sinkB);

    GlobalCameraFrame frame;
    frame.frameNum = 1;
    QVERIFY(m->acquireCameraLease(cam, QStringLiteral("owner-A"), 50));
    m->dispatchGlobalFrame(cam, frame);
    QCOMPARE(sinkA.count, 1);
    QCOMPARE(sinkA.lastFrame, quint64(1));
    QCOMPARE(sinkB.count, 0);
    m->releaseCameraLease(cam, QStringLiteral("owner-A"));

    // 算法执行期间（无租约）到达的第二帧：必须入队，不得丢、也不得广播给 B。
    frame.frameNum = 2;
    m->dispatchGlobalFrame(cam, frame);
    QCOMPARE(sinkA.count, 2);
    QCOMPARE(sinkA.lastFrame, quint64(2));
    QCOMPARE(sinkB.count, 0);

    // 单消费者且从未有过租约：无租约帧也入队（接住算法期间的第二帧）。
    const QString soloCam = QStringLiteral("Camera8");
    RecordingSink solo;
    m->injectGlobalFrameBindingForTest(soloCam, QStringLiteral("owner-C"), &solo);
    GlobalCameraFrame third;
    third.frameNum = 3;
    m->dispatchGlobalFrame(soloCam, third);
    QCOMPARE(solo.count, 1);
    QCOMPARE(solo.lastFrame, quint64(3));

    m->injectGlobalFrameBindingForTest(cam, QStringLiteral("owner-A"), nullptr);
    m->injectGlobalFrameBindingForTest(cam, QStringLiteral("owner-B"), nullptr);
    m->injectGlobalFrameBindingForTest(soloCam, QStringLiteral("owner-C"), nullptr);
}

void GlobalCameraConsumerGateTest::unownedFramesWaitForFirstLeaseAndLastOwnerFallback()
{
    auto *m = GlobalCameraManager::instance();
    const QString cam = QStringLiteral("Camera6");
    RecordingSink sinkA, sinkB;
    m->injectGlobalFrameBindingForTest(cam, QStringLiteral("owner-A"), &sinkA);
    m->injectGlobalFrameBindingForTest(cam, QStringLiteral("owner-B"), &sinkB);

    GlobalCameraFrame early;
    early.frameNum = 11;
    m->dispatchGlobalFrame(cam, early);
    QCOMPARE(sinkA.count, 0);
    QCOMPARE(sinkB.count, 0);

    QVERIFY(m->acquireCameraLease(cam, QStringLiteral("owner-B"), 50));
    QCOMPARE(sinkA.count, 0);
    QCOMPARE(sinkB.count, 1);
    QCOMPARE(sinkB.lastFrame, quint64(11));
    m->releaseCameraLease(cam, QStringLiteral("owner-B"));

    m->injectGlobalFrameBindingForTest(cam, QStringLiteral("owner-B"), nullptr);
    GlobalCameraFrame afterLeave;
    afterLeave.frameNum = 12;
    m->dispatchGlobalFrame(cam, afterLeave);
    QCOMPARE(sinkA.count, 1);
    QCOMPARE(sinkA.lastFrame, quint64(12));
    QCOMPARE(sinkB.count, 1);

    m->injectGlobalFrameBindingForTest(cam, QStringLiteral("owner-A"), nullptr);
}

void GlobalCameraConsumerGateTest::closeFailureReasonDistinguishesConsumers()
{
    auto *m = GlobalCameraManager::instance();
    QVERIFY(m->markCameraUsed(kCam, QStringLiteral("consumer-A")));
    QVERIFY(!m->closeCamera(kCam));
    QVERIFY(m->lastCloseFailure(kCam).contains(QStringLiteral("仍被")));
    m->markCameraUnused(kCam, QStringLiteral("consumer-A"));
    QVERIFY(m->closeCamera(kCam));
    QVERIFY(m->lastCloseFailure(kCam).isEmpty());
}

void GlobalCameraConsumerGateTest::configWritesRefusedByGateAndRole()
{
    // OP-083：相机管理对话框/管理器配置写入口在写闸或已登录 Operator 下拒绝且不改绑定。
    auto *session = SessionManager::instance();
    const QString oldUser = session->currentUser();
    const QString oldRole = session->currentRole();
    const bool oldBlocked = session->writesBlocked();
    session->logout();
    session->setWritesBlocked(false);
    auto *m = GlobalCameraManager::instance();
    const QString cam = QStringLiteral("Camera7");
    const QString cam2 = QStringLiteral("Camera8");
    const QString dev = QStringLiteral("GUARD_CAMERA_DEV");
    const QString oldDev = m->getCamera(cam).deviceName;
    const QString oldDev2 = m->getCamera(cam2).deviceName;
    const auto restore = qScopeGuard([=]() {
        session->logout();
        session->setWritesBlocked(false);
        m->setCameraDevice(cam, oldDev);
        m->setCameraDevice(cam2, oldDev2);
        if (oldUser.isEmpty())
            session->logout();
        else
            session->login(oldUser, oldRole);
        session->setWritesBlocked(oldBlocked);
    });

    m->setCameraDevice(cam, QString());
    m->setCameraDevice(cam2, QString());
    QVERIFY2(m->setCameraDevice(cam, dev), "未登录正常路径应允许绑定相机设备");
    QCOMPARE(m->getCamera(cam).deviceName, dev);
    QVERIFY(GlobalCameraManager::configWriteRefusalReason().isEmpty());

    const auto captureWarnings = [](QObject *target, const char *method, QString *captured) {
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, [captured]() {
            for (QWidget *w : QApplication::topLevelWidgets()) {
                if (auto *mb = qobject_cast<QMessageBox *>(w)) {
                    if (!mb->isVisible())
                        continue;
                    captured->append(mb->text());
                    if (auto *ok = mb->button(QMessageBox::Ok))
                        ok->click();
                    else
                        mb->accept();
                }
            }
        });
        timer.start(80);
        const bool invoked = QMetaObject::invokeMethod(target, method, Qt::DirectConnection);
        timer.stop();
        return invoked;
    };

    GlobalCameraDialog dlg;
    auto *bindBtn = dlg.findChild<QPushButton *>(QStringLiteral("cameraBindButton"));
    auto *unbindBtn = dlg.findChild<QPushButton *>(QStringLiteral("cameraUnbindButton"));
    auto *applyBtn = dlg.findChild<QPushButton *>(QStringLiteral("cameraApplyParamsButton"));
    auto *hint = dlg.findChild<QLabel *>(QStringLiteral("cameraConfigReadOnlyHint"));
    QVERIFY2(bindBtn && unbindBtn && applyBtn && hint, "相机配置对话框缺回归定位控件");
    QVERIFY(bindBtn->isEnabled() && !unbindBtn->isEnabled() && applyBtn->isEnabled());
    QVERIFY(hint->isHidden());
    QVERIFY(GlobalCameraDialog::writeRefusalReason().isEmpty());

    session->setWritesBlocked(true);
    QVERIFY(!GlobalCameraManager::configWriteRefusalReason().isEmpty());
    QVERIFY(!bindBtn->isEnabled() && !unbindBtn->isEnabled() && !applyBtn->isEnabled());
    QVERIFY2(!hint->isHidden() && hint->text().contains(QStringLiteral("只读")), qPrintable(hint->text()));
    QVERIFY2(!m->setCameraDevice(cam2, dev), "写闸下仍能绑定相机设备");
    QVERIFY2(!m->removeCameraDevice(cam), "写闸下仍能解除相机绑定");
    QVERIFY2(!m->setCameraParams(cam, CameraParams(), 0), "写闸下仍能写入相机参数");
    QCOMPARE(m->getCamera(cam).deviceName, dev);
    QVERIFY(m->getCamera(cam2).deviceName.isEmpty());
    {
        QString warn;
        QVERIFY(captureWarnings(&dlg, "onBindDevice", &warn));
        QVERIFY2(warn.contains(QStringLiteral("相机配置操作未执行")), qPrintable(warn));
        warn.clear();
        QVERIFY(captureWarnings(&dlg, "onUnbindDevice", &warn));
        QVERIFY2(warn.contains(QStringLiteral("相机配置操作未执行")), qPrintable(warn));
        QCOMPARE(m->getCamera(cam).deviceName, dev);
        warn.clear();
        QVERIFY(captureWarnings(&dlg, "onApplyParams", &warn));
        QVERIFY2(warn.contains(QStringLiteral("相机配置操作未执行")), qPrintable(warn));
    }

    session->setWritesBlocked(false);
    session->login(QStringLiteral("op"), QStringLiteral("Operator"));
    const QString roleReason = GlobalCameraManager::configWriteRefusalReason();
    QVERIFY2(roleReason.contains(QStringLiteral("当前角色无权修改相机配置")), qPrintable(roleReason));
    QVERIFY(!bindBtn->isEnabled() && !unbindBtn->isEnabled() && !applyBtn->isEnabled());
    QVERIFY2(!hint->isHidden() && hint->text().contains(QStringLiteral("当前角色无权修改相机配置")),
             qPrintable(hint->text()));
    QVERIFY2(!m->setCameraDevice(cam2, dev), "Operator 仍能绑定相机设备");
    QVERIFY2(!m->removeCameraDevice(cam), "Operator 仍能解除相机绑定");
    QVERIFY2(!m->setCameraParams(cam, CameraParams(), 0), "Operator 仍能写入相机参数");
    QCOMPARE(m->getCamera(cam).deviceName, dev);
    {
        QString warn;
        QVERIFY(captureWarnings(&dlg, "onUnbindDevice", &warn));
        QVERIFY2(warn.contains(QStringLiteral("当前角色无权修改相机配置")), qPrintable(warn));
        QCOMPARE(m->getCamera(cam).deviceName, dev);
    }

    session->login(QStringLiteral("eng"), QStringLiteral("Engineer"));
    QVERIFY(GlobalCameraManager::configWriteRefusalReason().isEmpty());
    QVERIFY(bindBtn->isEnabled() && !unbindBtn->isEnabled() && applyBtn->isEnabled());
    QVERIFY(hint->isHidden());
    QVERIFY2(m->setCameraDevice(cam2, QStringLiteral("GUARD_CAMERA_DEV2")),
             "工程师应允许绑定相机设备");
    QCOMPARE(m->getCamera(cam2).deviceName, QStringLiteral("GUARD_CAMERA_DEV2"));
    QVERIFY2(m->removeCameraDevice(cam2), "工程师应允许解除相机绑定");
    QVERIFY(m->getCamera(cam2).deviceName.isEmpty());
}

QTEST_MAIN(GlobalCameraConsumerGateTest)
#include "global_camera_consumer_gate_test.moc"
