// WS-19：后台存图队列与后台写库队列回归。
//
// 覆盖验收口径：
//  · 存图默认异步：节点线程只入队，后台线程写盘；flush 后文件存在。
//  · 存图队列满：等待超时后节点判红并写原因（不静默丢）。
//  · 存图写失败：报警 + 记到对应轮次（runId/roundId）+ saveFailed 信号。
//  · 同步保存：本轮确认写完，写失败本轮判红。
//  · 写库队列：空闲时合并多轮批次成一次事务；队列满拒绝入队；写失败落 JSONL 并报错；
//    报警写失败落 alarm-spill.jsonl；flush 超时返回剩余；退出兜底 spillRemaining。
//  · 真实流程轮末：记录经后台写库落库（停止/退出时先写完队列）。
#include <QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QUuid>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

#include "AppDatabase.h"
#include "DataObject.h"
#include "DbWriteQueue.h"
#include "FlowExecutor.h"
#include "FlowExecutorToken.h"
#include "FlowScene.h"
#include "HalconNode.h"
#include "ImageSaveQueue.h"
#include "InspectionSpill.h"
#include "OpencvUtil.h"
#include "OutputImageNode.h"

namespace {

QSharedPointer<DataObject> imageObject(const cv::Mat &mat)
{
    auto obj = QSharedPointer<DataObject>::create();
    obj->setImage(OpencvUtil::matToImage(mat));
    return obj;
}

class TestCounterNode final : public HalconNode
{
public:
    TestCounterNode() = default;
    void init() override { addOutputPort(QStringLiteral("数据"), PortDataType::Number); }
    bool process() override { return processDataOutputs(); }
    void run(bool = true) override
    {
        ++m_count;
        m_params[QStringLiteral("moduleStatus")] = true;
        m_params[QStringLiteral("result")] = m_count;
        auto data = QSharedPointer<DataObject>::create();
        data->setData(QVariant(m_count));
        setOutputData(0, data);
    }

private:
    int m_count = 0;
};

InspectionRecord makeRecord(const QString &flow, const QString &node, const QString &runId,
                            quint64 roundId)
{
    InspectionRecord r;
    r.flowName = flow;
    r.nodeName = node;
    r.passed = true;
    r.value = QStringLiteral("OK");
    r.runId = runId;
    r.roundId = roundId;
    r.recordId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    return r;
}

} // namespace

class AsyncWriteQueueTest : public QObject
{
    Q_OBJECT
private slots:
    void init();
    void cleanup();
    void imageQueueAsyncSaveAndFlush();
    void imageQueueFullFailsNodeWithReason();
    void imageQueueWriteFailureReportsAlarmAndRoundRecord();
    void imageQueueFlushTimeoutReportsRemaining();
    void imageQueueDrainForExitWritesQueued();
    void imageQueueSyncSaveWritesInRound();
    void imageQueuePendingPathNotReused();
    void dbQueueMergesBatchesWhenIdle();
    void dbQueueFullRejectsRecords();
    void dbQueueWriteFailureSpillsAndReports();
    void dbQueueAlarmFailureSpillsAndReports();
    void dbQueueFlushTimeoutReturnsPending();
    void dbQueueSpillRemainingWritesQueued();
    void dbQueueSpillRemainingIncludesActiveBatch();
    void dbQueueAlarmQueueFullRejects();
    void roundEndWritesRecordsThroughBackgroundQueue();
};

void AsyncWriteQueueTest::init()
{
    // 每个用例从默认上限/默认写函数/未暂停开始，避免上一个用例的注入残留。
    DbWriteQueue *dbQueue = DbWriteQueue::instance();
    dbQueue->setPausedForTest(false);
    dbQueue->setWritersForTest(nullptr, nullptr);
    dbQueue->setLimitsForTest(DbWriteQueue::kDefaultMaxPendingRecords,
                              DbWriteQueue::kDefaultMaxPendingAlarms);
    dbQueue->flush(5000);
    dbQueue->spillRemaining();
    ImageSaveQueue *imageQueue = ImageSaveQueue::instance();
    imageQueue->setPausedForTest(false);
    imageQueue->setWriterForTest(nullptr);
    imageQueue->setLimitsForTest(ImageSaveQueue::kDefaultMaxImages,
                                 ImageSaveQueue::kDefaultMaxBytes);
    imageQueue->flush(5000);
}

void AsyncWriteQueueTest::cleanup()
{
    init();
}

void AsyncWriteQueueTest::imageQueueAsyncSaveAndFlush()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    ImageSaveQueue *queue = ImageSaveQueue::instance();
    queue->setPausedForTest(true);
    std::atomic<int> writes{0};
    queue->setWriterForTest([&writes](const QString &path, const cv::Mat &,
                                      const std::vector<int> &, QString *) {
        ++writes;
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly))
            return false;
        return f.write("x") == 1;
    });

    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveDir"), tmp.path());
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("snap"));
    node.setInputData(0, imageObject(cv::Mat(8, 6, CV_8UC3, cv::Scalar(12, 34, 56))));
    QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    QVERIFY(node.getParam(QStringLiteral("moduleStatus")).toBool());
    QCOMPARE(node.getParam(QStringLiteral("saveNote")).toString(), QStringLiteral("已进入存图队列"));
    const QString path = node.getParam(QStringLiteral("lastSavedPath")).toString();
    QVERIFY2(path.endsWith(QStringLiteral("snap_001.png")), qPrintable(path));
    // 后台暂停：节点已返回成功，但文件尚未落盘（证明写盘不在检测线程里）。
    QCOMPARE(writes.load(), 0);
    QVERIFY2(!QFileInfo::exists(path), "后台暂停时文件不应已落盘");
    QVERIFY(queue->isPending(path));
    queue->setPausedForTest(false);
    QVERIFY2(queue->flush(5000) == 0, "存图队列未在 5 秒内写完");
    QCOMPARE(writes.load(), 1);
    QVERIFY(QFileInfo::exists(path));
    QVERIFY(!queue->isPending(path));
}

void AsyncWriteQueueTest::imageQueueFullFailsNodeWithReason()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    ImageSaveQueue *queue = ImageSaveQueue::instance();
    queue->setPausedForTest(true);
    queue->setLimitsForTest(1, ImageSaveQueue::kDefaultMaxBytes);
    queue->setWriterForTest([](const QString &, const cv::Mat &, const std::vector<int> &,
                               QString *) { return true; });

    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveDir"), tmp.path());
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("snap"));
    node.setParam(QStringLiteral("queueWaitMs"), 0);
    node.setInputData(0, imageObject(cv::Mat(8, 6, CV_8UC3, cv::Scalar(1, 2, 3))));
    QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));

    // 第二张：队列已满（上限 1 张），等待 0ms 后判红并写原因。
    node.setInputData(0, imageObject(cv::Mat(8, 6, CV_8UC3, cv::Scalar(4, 5, 6))));
    QVERIFY2(!node.execute(), "队列满必须判红");
    QVERIFY(!node.getParam(QStringLiteral("moduleStatus")).toBool());
    const QString why = node.getParam(QStringLiteral("lastError")).toString();
    QVERIFY2(why.contains(QStringLiteral("存图队列已满")), qPrintable(why));
    QVERIFY(!node.getOutputImage().IsInitialized());
    QVERIFY(node.getParam(QStringLiteral("lastSavedPath")).toString().isEmpty());
    queue->setPausedForTest(false);
    QVERIFY2(queue->flush(5000) == 0, "存图队列未在 5 秒内写完");
}

void AsyncWriteQueueTest::imageQueueWriteFailureReportsAlarmAndRoundRecord()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] { db->initialize(originalPath); });
    QVERIFY2(db->initialize(tmp.filePath(QStringLiteral("queue.db"))),
             qPrintable(db->lastDatabaseError()));

    DbWriteQueue *dbQueue = DbWriteQueue::instance();
    dbQueue->setPausedForTest(true);
    QList<InspectionRecord> capturedRecords;
    QList<AlarmRecord> capturedAlarms;
    dbQueue->setWritersForTest(
        [&capturedRecords](const QList<InspectionRecord> &records, QString *) {
            capturedRecords += records;
            return true;
        },
        [&capturedAlarms](const QList<AlarmRecord> &alarms, QString *) {
            capturedAlarms += alarms;
            return true;
        });

    ImageSaveQueue *queue = ImageSaveQueue::instance();
    queue->setWriterForTest([](const QString &, const cv::Mat &, const std::vector<int> &,
                               QString *error) {
        if (error)
            *error = QStringLiteral("磁盘已满（注入）");
        return false;
    });
    std::mutex spyMutex;
    QStringList failedNodes;
    QStringList failedReasons;
    QObject receiver;
    QObject::connect(queue, &ImageSaveQueue::saveFailed, &receiver,
                     [&](const QString &nodeName, const QString &, const QString &reason) {
                         std::lock_guard<std::mutex> lock(spyMutex);
                         failedNodes.append(nodeName);
                         failedReasons.append(reason);
                     },
                     Qt::DirectConnection);

    ImageSaveQueue::Job job;
    job.path = tmp.filePath(QStringLiteral("captures/fail_001.png"));
    job.root = tmp.filePath(QStringLiteral("captures"));
    job.nodeName = QStringLiteral("输出图像 [7]");
    job.flowName = QStringLiteral("存图失败流程");
    job.runId = QStringLiteral("run-1");
    job.roundId = 3;
    job.image = OpencvUtil::matToImage(cv::Mat(8, 6, CV_8UC1, cv::Scalar(9)));
    QString err;
    QVERIFY2(queue->enqueue(job, 0, &err), qPrintable(err));
    QVERIFY2(queue->flush(5000) == 0, "存图队列未在 5 秒内写完");

    {
        std::lock_guard<std::mutex> lock(spyMutex);
        QCOMPARE(failedNodes.size(), 1);
        QCOMPARE(failedNodes.first(), QStringLiteral("输出图像 [7]"));
        QVERIFY2(failedReasons.first().contains(QStringLiteral("磁盘已满")),
                 qPrintable(failedReasons.first()));
    }
    // 失败进后台写库队列：一条报警 + 一条记到对应轮次的 NG 记录。
    dbQueue->setPausedForTest(false);
    QVERIFY2(dbQueue->flush(5000) == 0, "写库队列未在 5 秒内写完");
    QCOMPARE(capturedAlarms.size(), 1);
    QCOMPARE(capturedAlarms.first().module, QStringLiteral("输出图像 [7]"));
    QCOMPARE(capturedAlarms.first().level, QStringLiteral("Error"));
    QVERIFY(capturedAlarms.first().message.contains(QStringLiteral("存图失败")));
    QCOMPARE(capturedRecords.size(), 1);
    QCOMPARE(capturedRecords.first().runId, QStringLiteral("run-1"));
    QCOMPARE(capturedRecords.first().roundId, quint64(3));
    QCOMPARE(capturedRecords.first().flowName, QStringLiteral("存图失败流程"));
    QCOMPARE(capturedRecords.first().nodeName, QStringLiteral("输出图像 [7]"));
    QVERIFY(!capturedRecords.first().passed);
    QVERIFY(capturedRecords.first().value.contains(QStringLiteral("磁盘已满")));
}

void AsyncWriteQueueTest::imageQueueFlushTimeoutReportsRemaining()
{
    ImageSaveQueue *queue = ImageSaveQueue::instance();
    queue->setPausedForTest(true);
    queue->setWriterForTest([](const QString &, const cv::Mat &, const std::vector<int> &,
                               QString *) { return true; });
    ImageSaveQueue::Job job;
    job.path = QStringLiteral("C:/nonexistent/ws19_timeout_1.png");
    job.root = QStringLiteral("C:/nonexistent");
    job.image = OpencvUtil::matToImage(cv::Mat(4, 4, CV_8UC1, cv::Scalar(1)));
    QVERIFY(queue->enqueue(job, 0, nullptr));
    job.path = QStringLiteral("C:/nonexistent/ws19_timeout_2.png");
    QVERIFY(queue->enqueue(job, 0, nullptr));
    QStringList remaining;
    QCOMPARE(queue->flush(50, &remaining), 2);
    QCOMPARE(remaining.size(), 2);
    QVERIFY(remaining.contains(QStringLiteral("C:/nonexistent/ws19_timeout_1.png")));
    QVERIFY(remaining.contains(QStringLiteral("C:/nonexistent/ws19_timeout_2.png")));
    queue->setPausedForTest(false);
    QCOMPARE(queue->flush(5000), 0);
}

void AsyncWriteQueueTest::imageQueueDrainForExitWritesQueued()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    ImageSaveQueue *queue = ImageSaveQueue::instance();
    queue->setPausedForTest(true);
    queue->setWriterForTest([](const QString &path, const cv::Mat &,
                               const std::vector<int> &, QString *) {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly))
            return false;
        return f.write("x") == 1;
    });
    ImageSaveQueue::Job job;
    job.root = tmp.path();
    job.nodeName = QStringLiteral("输出图像 [1]");
    job.image = OpencvUtil::matToImage(cv::Mat(4, 4, CV_8UC1, cv::Scalar(1)));
    job.path = tmp.filePath(QStringLiteral("exit_1.png"));
    QVERIFY(queue->enqueue(job, 0, nullptr));
    job.path = tmp.filePath(QStringLiteral("exit_2.png"));
    QVERIFY(queue->enqueue(job, 0, nullptr));
    QStringList remaining;
    // 后台暂停：flush 超时后退出兜底在本线程把排队的图写完，不丢图。
    QCOMPARE(queue->drainForExit(50, &remaining), 0);
    QVERIFY(remaining.isEmpty());
    QVERIFY(QFileInfo::exists(tmp.filePath(QStringLiteral("exit_1.png"))));
    QVERIFY(QFileInfo::exists(tmp.filePath(QStringLiteral("exit_2.png"))));
    queue->setPausedForTest(false);
    QCOMPARE(queue->flush(5000), 0);
}

void AsyncWriteQueueTest::imageQueueSyncSaveWritesInRound()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    OutputImageNode node;
    node.init();
    node.setParam(QStringLiteral("saveDir"), tmp.path());
    node.setParam(QStringLiteral("namePattern"), QStringLiteral("sync"));
    node.setParam(QStringLiteral("syncSave"), true);
    node.setInputData(0, imageObject(cv::Mat(8, 6, CV_8UC3, cv::Scalar(12, 34, 56))));
    QVERIFY2(node.execute(), qPrintable(node.getParam(QStringLiteral("lastError")).toString()));
    const QString path = node.getParam(QStringLiteral("lastSavedPath")).toString();
    QVERIFY2(path.endsWith(QStringLiteral("sync_001.png")), qPrintable(path));
    QVERIFY2(QFileInfo::exists(path), "同步保存必须在本轮写完");
    QVERIFY(node.getParam(QStringLiteral("saveNote")).toString().isEmpty());

    // 同步写失败：本轮判红并写原因（不能只清输出）。
    const QString blocked = tmp.filePath(QStringLiteral("blocked"));
    QFile blocker(blocked);
    QVERIFY(blocker.open(QIODevice::WriteOnly));
    blocker.write("x");
    blocker.close();
    node.setParam(QStringLiteral("saveDir"), blocked);
    node.setInputData(0, imageObject(cv::Mat(8, 6, CV_8UC3, cv::Scalar(12, 34, 56))));
    QVERIFY2(!node.execute(), "同步保存写失败必须判红");
    QVERIFY(!node.getParam(QStringLiteral("lastError")).toString().isEmpty());
}

void AsyncWriteQueueTest::imageQueuePendingPathNotReused()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    ImageSaveQueue *queue = ImageSaveQueue::instance();
    queue->setPausedForTest(true);
    queue->setWriterForTest([](const QString &, const cv::Mat &, const std::vector<int> &,
                               QString *) { return true; });

    OutputImageNode a;
    a.init();
    a.setParam(QStringLiteral("saveDir"), tmp.path());
    a.setParam(QStringLiteral("namePattern"), QStringLiteral("same"));
    a.setInputData(0, imageObject(cv::Mat(4, 4, CV_8UC1, cv::Scalar(1))));
    QVERIFY2(a.execute(), qPrintable(a.getParam(QStringLiteral("lastError")).toString()));
    const QString first = a.getParam(QStringLiteral("lastSavedPath")).toString();
    QVERIFY2(first.endsWith(QStringLiteral("same_001.png")), qPrintable(first));

    // 另一个节点（独立序号表）在同一目录同一命名规则下不得选到排队中的同名路径。
    OutputImageNode b;
    b.init();
    b.setParam(QStringLiteral("saveDir"), tmp.path());
    b.setParam(QStringLiteral("namePattern"), QStringLiteral("same"));
    b.setInputData(0, imageObject(cv::Mat(4, 4, CV_8UC1, cv::Scalar(2))));
    QVERIFY2(b.execute(), qPrintable(b.getParam(QStringLiteral("lastError")).toString()));
    const QString second = b.getParam(QStringLiteral("lastSavedPath")).toString();
    QVERIFY2(second != first, qPrintable(first + QStringLiteral(" vs ") + second));
    QVERIFY2(second.endsWith(QStringLiteral("same_002.png")), qPrintable(second));
    queue->setPausedForTest(false);
    QCOMPARE(queue->flush(5000), 0);
}

void AsyncWriteQueueTest::dbQueueMergesBatchesWhenIdle()
{
    DbWriteQueue *q = DbWriteQueue::instance();
    q->setPausedForTest(true);
    q->resetStatsForTest();
    int calls = 0;
    QList<InspectionRecord> written;
    q->setWritersForTest([&](const QList<InspectionRecord> &records, QString *) {
        ++calls;
        written += records;
        return true;
    }, nullptr);
    for (int i = 0; i < 3; ++i)
        QVERIFY(q->enqueueRecords({makeRecord(QStringLiteral("merge"), QStringLiteral("节点%1").arg(i),
                                              QStringLiteral("run-merge"), quint64(i + 1))}));
    QCOMPARE(q->pendingCount(), 3);
    q->setPausedForTest(false);
    QCOMPARE(q->flush(5000), 0);
    QCOMPARE(calls, 1);   // 空闲时把三轮批次合并成一次事务
    QCOMPARE(written.size(), 3);
    QCOMPARE(q->writeCallsForTest(), 1);
    QCOMPARE(q->mergedBatchesForTest(), 3);
}

void AsyncWriteQueueTest::dbQueueFullRejectsRecords()
{
    DbWriteQueue *q = DbWriteQueue::instance();
    q->setPausedForTest(true);
    q->setLimitsForTest(2, DbWriteQueue::kDefaultMaxPendingAlarms);
    const InspectionRecord r = makeRecord(QStringLiteral("full"), QStringLiteral("n"),
                                          QStringLiteral("run-full"), 1);
    QVERIFY(q->enqueueRecords({r, r}));
    QVERIFY2(!q->enqueueRecords({r}), "队列满必须拒绝入队");
    q->setWritersForTest([](const QList<InspectionRecord> &, QString *) { return true; }, nullptr);
    q->setPausedForTest(false);
    QCOMPARE(q->flush(5000), 0);
}

void AsyncWriteQueueTest::dbQueueWriteFailureSpillsAndReports()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] { db->initialize(originalPath); });
    QVERIFY2(db->initialize(tmp.filePath(QStringLiteral("spill.db"))),
             qPrintable(db->lastDatabaseError()));

    DbWriteQueue *q = DbWriteQueue::instance();
    q->setWritersForTest([](const QList<InspectionRecord> &, QString *error) {
        if (error)
            *error = QStringLiteral("数据库已满（注入）");
        return false;
    }, nullptr);
    std::mutex m;
    QStringList failures;
    QObject receiver;
    QObject::connect(q, &DbWriteQueue::writeFailed, &receiver,
                     [&](const QString &message) {
                         std::lock_guard<std::mutex> lock(m);
                         failures.append(message);
                     },
                     Qt::DirectConnection);
    QVERIFY(q->enqueueRecords({makeRecord(QStringLiteral("spill-flow"), QStringLiteral("节点"),
                                          QStringLiteral("run-spill"), 1)}));
    QCOMPARE(q->flush(5000), 0);
    const QString spill = InspectionSpill::filePath(tmp.filePath(QStringLiteral("spill.db")));
    QVERIFY2(QFile::exists(spill), qPrintable(spill));
    QFile f(spill);
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QByteArray content = f.readAll();
    QVERIFY(content.contains("spill-flow"));
    QVERIFY(content.contains("run-spill"));
    std::lock_guard<std::mutex> lock(m);
    QCOMPARE(failures.size(), 1);
    QVERIFY2(failures.first().contains(QStringLiteral("已落到")), qPrintable(failures.first()));
    QVERIFY2(failures.first().contains(QStringLiteral("数据库已满")), qPrintable(failures.first()));
}

void AsyncWriteQueueTest::dbQueueAlarmFailureSpillsAndReports()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] { db->initialize(originalPath); });
    QVERIFY2(db->initialize(tmp.filePath(QStringLiteral("alarm.db"))),
             qPrintable(db->lastDatabaseError()));

    DbWriteQueue *q = DbWriteQueue::instance();
    q->setWritersForTest(nullptr, [](const QList<AlarmRecord> &, QString *error) {
        if (error)
            *error = QStringLiteral("报警表损坏（注入）");
        return false;
    });
    std::mutex m;
    QStringList failures;
    QObject receiver;
    QObject::connect(q, &DbWriteQueue::writeFailed, &receiver,
                     [&](const QString &message) {
                         std::lock_guard<std::mutex> lock(m);
                         failures.append(message);
                     },
                     Qt::DirectConnection);
    QVERIFY(q->enqueueAlarm(QStringLiteral("模块A"), QStringLiteral("Error"),
                            QStringLiteral("报警内容")));
    QCOMPARE(q->flush(5000), 0);
    const QString spill = InspectionSpill::alarmFilePath(tmp.filePath(QStringLiteral("alarm.db")));
    QVERIFY2(QFile::exists(spill), qPrintable(spill));
    QFile f(spill);
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QByteArray content = f.readAll();
    QVERIFY(content.contains("模块A"));
    QVERIFY(content.contains("报警内容"));
    std::lock_guard<std::mutex> lock(m);
    QCOMPARE(failures.size(), 1);
    QVERIFY2(failures.first().contains(QStringLiteral("已落到")), qPrintable(failures.first()));
}

void AsyncWriteQueueTest::dbQueueFlushTimeoutReturnsPending()
{
    DbWriteQueue *q = DbWriteQueue::instance();
    q->setPausedForTest(true);
    q->setWritersForTest([](const QList<InspectionRecord> &, QString *) { return true; }, nullptr);
    const InspectionRecord r = makeRecord(QStringLiteral("timeout"), QStringLiteral("n"),
                                          QStringLiteral("run-timeout"), 1);
    QVERIFY(q->enqueueRecords({r, r}));
    QVERIFY(q->enqueueAlarm(QStringLiteral("m"), QStringLiteral("Info"), QStringLiteral("msg")));
    QCOMPARE(q->flush(50), 3);
    q->setPausedForTest(false);
    QCOMPARE(q->flush(5000), 0);
}

void AsyncWriteQueueTest::dbQueueSpillRemainingWritesQueued()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] { db->initialize(originalPath); });
    QVERIFY2(db->initialize(tmp.filePath(QStringLiteral("remaining.db"))),
             qPrintable(db->lastDatabaseError()));

    DbWriteQueue *q = DbWriteQueue::instance();
    q->setPausedForTest(true);
    q->setWritersForTest([](const QList<InspectionRecord> &, QString *) { return true; }, nullptr);
    QVERIFY(q->enqueueRecords({makeRecord(QStringLiteral("remaining-flow"), QStringLiteral("节点"),
                                          QStringLiteral("run-remaining"), 2)}));
    QVERIFY(q->enqueueAlarm(QStringLiteral("模块B"), QStringLiteral("Warning"),
                            QStringLiteral("剩余报警")));
    QCOMPARE(q->spillRemaining(), 0);
    QCOMPARE(q->pendingCount(), 0);
    const QString spill = InspectionSpill::filePath(tmp.filePath(QStringLiteral("remaining.db")));
    QVERIFY2(QFile::exists(spill), qPrintable(spill));
    QFile f(spill);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QVERIFY(f.readAll().contains("remaining-flow"));
    const QString alarmSpill =
        InspectionSpill::alarmFilePath(tmp.filePath(QStringLiteral("remaining.db")));
    QVERIFY2(QFile::exists(alarmSpill), qPrintable(alarmSpill));
    QFile af(alarmSpill);
    QVERIFY(af.open(QIODevice::ReadOnly));
    QVERIFY(af.readAll().contains("剩余报警"));
    q->setPausedForTest(false);
    QCOMPARE(q->flush(5000), 0);
}

void AsyncWriteQueueTest::dbQueueSpillRemainingIncludesActiveBatch()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] { db->initialize(originalPath); });
    QVERIFY2(db->initialize(tmp.filePath(QStringLiteral("active.db"))),
             qPrintable(db->lastDatabaseError()));

    DbWriteQueue *q = DbWriteQueue::instance();
    std::mutex gateMutex;
    std::condition_variable gateCv;
    bool entered = false;
    bool release = false;
    q->setWritersForTest([&](const QList<InspectionRecord> &, QString *) {
        std::unique_lock<std::mutex> lock(gateMutex);
        entered = true;
        gateCv.notify_all();
        gateCv.wait(lock, [&] { return release; });
        return true;
    }, nullptr);
    QVERIFY(q->enqueueRecords({makeRecord(QStringLiteral("active-flow"), QStringLiteral("节点"),
                                          QStringLiteral("run-active"), 4)}));
    {
        std::unique_lock<std::mutex> lock(gateMutex);
        QVERIFY2(gateCv.wait_for(lock, std::chrono::seconds(5), [&] { return entered; }),
                 "后台线程未开始写库");
    }
    // 正在写的一批：退出兜底也要落盘（进程退出会中断后台线程）。
    QCOMPARE(q->spillRemaining(), 0);
    const QString spill = InspectionSpill::filePath(tmp.filePath(QStringLiteral("active.db")));
    QVERIFY2(QFile::exists(spill), qPrintable(spill));
    QFile f(spill);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QVERIFY(f.readAll().contains("active-flow"));
    {
        std::lock_guard<std::mutex> lock(gateMutex);
        release = true;
    }
    gateCv.notify_all();
    QCOMPARE(q->flush(5000), 0);
}

void AsyncWriteQueueTest::dbQueueAlarmQueueFullRejects()
{
    DbWriteQueue *q = DbWriteQueue::instance();
    q->setPausedForTest(true);
    q->setLimitsForTest(DbWriteQueue::kDefaultMaxPendingRecords, 1);
    QVERIFY(q->enqueueAlarm(QStringLiteral("m"), QStringLiteral("Info"), QStringLiteral("one")));
    QVERIFY2(!q->enqueueAlarm(QStringLiteral("m"), QStringLiteral("Info"), QStringLiteral("two")),
             "报警队列满必须拒绝");
    q->setWritersForTest(nullptr, [](const QList<AlarmRecord> &, QString *) { return true; });
    q->setPausedForTest(false);
    QCOMPARE(q->flush(5000), 0);
}

void AsyncWriteQueueTest::roundEndWritesRecordsThroughBackgroundQueue()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] { db->initialize(originalPath); });
    QVERIFY2(db->initialize(tmp.filePath(QStringLiteral("round.db"))),
             qPrintable(db->lastDatabaseError()));

    FlowScene scene;
    auto *counter = new TestCounterNode;
    counter->setModuleId(7);
    counter->setName(QStringLiteral("计数"));
    counter->init();
    scene.adoptNode(counter, QPointF(0, 0));
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("后台写库流程"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(rounds.count(), 1);
    // 停止/退出时先写完后台队列：wait() 返回后记录必须已经落库。
    QCOMPARE(DbWriteQueue::instance()->flush(5000), 0);
    const auto snapshot = rounds.at(0).at(0).value<FlowRoundSnapshot>();
    const QString runId = snapshot.roundResult.runId;
    const quint64 roundId = snapshot.roundResult.roundId;
    QVERIFY(!runId.isEmpty());
    QVERIFY(roundId > 0);
    const QList<InspectionRecord> rows = db->queryRoundResults(runId, roundId);
    QVERIFY2(rows.size() >= 2, qPrintable(QStringLiteral("rows=%1").arg(rows.size())));
    bool hasSummary = false;
    for (const InspectionRecord &r : rows) {
        if (r.nodeName == kRoundSummaryNodeName)
            hasSummary = true;
    }
    QVERIFY2(hasSummary, "整轮汇总行必须经后台写库落库");
    ex->setFlowScene(nullptr);
}

QTEST_MAIN(AsyncWriteQueueTest)
#include "async_write_queue_test.moc"
