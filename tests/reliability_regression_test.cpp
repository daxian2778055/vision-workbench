#include <QtTest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QFile>
#include <algorithm>
#include <QSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QTableWidget>
#include <QMessageBox>
#include <QTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QScopeGuard>
#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif
#include <memory>
#include <QUdpSocket>
#include <thread>
#include <atomic>
#include <limits>
#include <stdexcept>
#include "AppDatabase.h"
#include "CommunicationManager.h"
#include "DataObject.h"
#include "DbWriteQueue.h"
#include "FlowExecutor.h"
#include "RoundResult.h"
#include "ProductionCaptureAdapter.h"
#include "ProductionCapturePort.h"
#include "FlowExecutorToken.h"
#include "BlurNode.h"
#include "FlowScene.h"
#include "ProjectManager.h"
#include "BytePackLayout.h"
#include "GlobalCameraManager.h"
#include "HalconNode.h"
#include "OpencvThresholdNode.h"
#include "OpencvBlobNode.h"
#include "OpencvCaliperNode.h"
#include "OpencvUtil.h"
#include "ReceiveDataNode.h"
#include "RecordNode.h"
#include "SessionManager.h"
#include "SendEvent.h"
#include "CameraAcquisitionRestart.h"
#include "CommunicationNodeBase.h"
#include "CommEventEditDialogs.h"
#include "CommunicationManagerDialog.h"

namespace {
struct DeviceCleanup {
    CommunicationManager *cm;
    QString device;
    ~DeviceCleanup() { cm->closeDevice(device); cm->removeDevice(device, true); }
};

class RoundCounterNode final : public HalconNode {
public:
    explicit RoundCounterNode(int offset = 0) : m_offset(offset) {}
    int failOn = 0;
    void init() override { addOutputPort(QStringLiteral("数据"), PortDataType::Number); }
    bool process() override { return processDataOutputs(); }
    void run(bool = true) override {
        ++m_count;
        m_params[QStringLiteral("moduleStatus")] = m_count != failOn;
        m_params[QStringLiteral("result")] = m_offset + m_count;
        if (m_count == failOn) return;
        auto data = QSharedPointer<DataObject>::create();
        data->setData(QVariant(m_offset + m_count));
        setOutputData(0, data);
    }
private:
    int m_count = 0;
    int m_offset;
};

RoundCounterNode *addCounter(FlowScene &scene, int moduleId, int offset = 0)
{
    auto *node = new RoundCounterNode(offset);
    node->setModuleId(moduleId);
    node->setName(QStringLiteral("计数"));
    node->init();
    scene.adoptNode(node, QPointF(moduleId * 100, 0));
    return node;
}

class RoundTextSourceNode final : public HalconNode {
public:
    void init() override { addOutputPort(QStringLiteral("文本"), PortDataType::String); }
    bool process() override { return processDataOutputs(); }
    void run(bool = true) override
    {
        m_params[QStringLiteral("moduleStatus")] = true;
        auto data = QSharedPointer<DataObject>::create(
            DataObject::DataType::String, QVariant(QStringLiteral("record-value")));
        setOutputData(0, data);
    }
};

RoundTextSourceNode *addTextSource(FlowScene &scene, int moduleId)
{
    auto *node = new RoundTextSourceNode;
    node->setModuleId(moduleId);
    node->setName(QStringLiteral("文本源"));
    node->init();
    scene.adoptNode(node, QPointF(moduleId * 100, 0));
    return node;
}

class RoundImageSourceNode final : public HalconNode {
public:
    void init() override { addOutputPort(QStringLiteral("图像"), PortDataType::Image); }
    void run(bool = true) override
    {
        m_params[QStringLiteral("moduleStatus")] = true;
        cv::Mat img(60, 80, CV_8UC1, cv::Scalar(0));
        img(cv::Rect(10, 10, 30, 30)).setTo(200);
        m_outputImage = OpencvUtil::matToImage(img);
    }
};

class SendProbeNode final : public CommunicationNodeBase {
public:
    bool openConnection() override { return true; }
    void closeConnection() override {}
    bool isConnected() const override { return true; }
    bool failWrites = false;
    bool throwWrites = false;
    int writes = 0;
protected:
    void onSendRequested(const QByteArray &) override {
        ++writes;
        if (throwWrites) throw std::runtime_error("simulated write exception");
        if (failWrites) noteSendWriteFailure(QStringLiteral("simulated write failure"));
    }
};

void installRoundReporting(FlowExecutor *ex, CommunicationManager *cm)
{
    ex->setRoundReportHandler([cm](const FlowRoundSnapshot &snapshot,
                                   const std::shared_ptr<FlowRunContext> &flow) {
        return cm->postEnabledSendEvents(vfp::domain::machineValues(snapshot.roundResult),
                                         snapshot.flowName, flow);
    });
}
}

class ReliabilityRegressionTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        QVERIFY(m_tempDir.isValid());
        QVERIFY(AppDatabase::instance()->initialize(m_tempDir.filePath(QStringLiteral("results.db"))));
        SessionManager::instance()->setWritesBlocked(false);
    }
    void cleanupTestCase() { AppDatabase::instance()->initialize(QString()); }
    void roundSummaryGoesThroughInjectedStoragePort();
    void executorCapturePortSettlesEachRound();
    void executorCaptureFailureMakesFinalNg();
    void productionPortHealthyRoundKeepsOk();
    void productionPortOverflowForbidsOk();
    void productionPortMissingFrameForbidsOk();
    void productionPortWrongAssociationForbidsOk();
    void productionPortSkippedCameraRoundKeepsOk();
    void executorCaptureAbortCancelsWithoutFinish();
    void executorCaptureAbandonCancelsWithoutFinish();
    void roundConfigurationVersionIsPublished();
    void executorCaptureBeginFailureSkipsNodes();
    void stopOnFailureErrorCarriesNodeReason();
    void roundStorageFailureSpillsToDisk();
    void roundStorageAndSpillFailureIsReported();
    void corruptDatabaseFileIsRejectedAndSpilled();
    void roundSinkCommitUnknownPersistsOnceAfterSpillAndReplay();
    void readOnlyDatabaseFileIsRejectedAndSpilled();
    void multipleFailedRoundsAccumulateSpillAndReplayAll();
    void spillFileExceedingSizeLimitRotatesOnce();
    void spillRotationFailureReportsReasonAndRefusesOversizedAppend();
    void concurrentSpillWritersPreserveEveryJsonlLine();
    void sqliteWriteLockExhaustsRetriesSpillsAndReplays();
    void sqliteDeferredConstraintCommitFailureSpillsAndReplays();
    void lockedSpillFileReportsSpillFailureAndKeepsPriorContent();
    void runIdentityIsUniqueAcrossRestartsAndKeepsLegacySequence();
    void rejectedPlanDoesNotConsumeRunRoundId();
    void recordNodeDirectWriteUsesCurrentRoundIdentity();
    void recordNodeFailedDirectWriteIsRetriedThroughRoundBatch();
    void queuedRoundsKeepTheirOwnValues();
    void concurrentFlowsKeepTheirOwnVariables();
    void failedRoundDoesNotReportUnexecutedNodes();
    void abortedRoundIsNotPassed();
    void writeGateDuringRoundDoesNotAbortOrDropSink();
    void receiveFreshnessAndConsumption();
    void receiveConfigurationRoundTrip();
    void closedCameraDoesNotCommitRequestedParams();
    void cameraRestartFailures_data();
    void cameraRestartFailures();
    void reportingAndSdkWiringGuards();
    void automaticReportFailureAffectsSameRound_data();
    void automaticReportFailureAffectsSameRound();
    void automaticReportsKeepFlowBindings();
    void abortedRoundDoesNotInvokeReporter();
    void reportHandlerRejectionIsNg();
    void roundOutputPortRejectionIsNg();
    void sendQueueHasBoundedCapacity();
    void sendFailureIsAttributedToFrozenRound();
    void staleRoundSendFailureDoesNotFailNextRound();
    void sendDestructionAttributesDroppedRequestsToFrozenRound();
    void queuedSendIsNotReplayedAfterConnectionReconnect();
    void sendQueueByteBudgetIsReleasedOnDestruction();
    void sendQueueGlobalLimit();
    void sendQueueConcurrentProducers();
    void sendReservationKeepsContextAndCountsPending();
    void nullSendKeyDoesNotFallBackToOtherFlow();
    void sendExceptionsReleasePending();
    void sendBindingRoundTripAndEditor();
    void invalidBytePackDoesNotAllocateOrSend();
    void bytePackNumericTypes_data();
    void bytePackNumericTypes();
    void bytePackIntegerRanges_data();
    void bytePackIntegerRanges();
    void bytePackEditorRejectsInvalidLayoutNumbers_data();
    void bytePackEditorRejectsInvalidLayoutNumbers();
    void bytePackEditorAllowsAutomaticWidth();
    void bytePackEditorValidatesPacketExtent_data();
    void bytePackEditorValidatesPacketExtent();
    void bytePackEditorValidatesFixedRanges_data();
    void bytePackEditorValidatesFixedRanges();
    void bytePackLayoutSurvivesEditorAndReload_data();
    void bytePackLayoutSurvivesEditorAndReload();
    void bytePackLegacyLayoutFixtures_data();
    void offlineW1Workload();
    void flowSceneGraphDocumentProjection();
    void bytePackLegacyLayoutFixtures();
    void bytePackSharedValidation();
    void bytePackEditorCancelPreservesLayout_data();
    void bytePackEditorCancelPreservesLayout();
    void bytePackNewFieldsOfferAllTypes();
    void bytePackEditorCanBindNewFieldAndChangeLayout();
    void bytePackDynamicValues_data();
    void bytePackDynamicValues();
    void automaticByteReportsUseRoundValuesAndRejectBadSources();
    void projectLoadTransactionFixture();   // OP-005：工程加载失败不得半切换
    void bytePackLoadNoteAndMigration();    // OP-010：载入注记与旧布局显式升级
    void thresholdFailureClearsPriorRoundResults();
private:
    QTemporaryDir m_tempDir;
};

void ReliabilityRegressionTest::roundSummaryGoesThroughInjectedStoragePort()
{
    // OP-022：轮末批次必须经唯一存储端口投递；汇总行来自同一份冻结 RoundResult，
    // 且发送/上报失败只影响 finalPassed，不改写 algorithmPassed/passed。
    class CaptureSink final : public vfp::ports::IRoundInspectionSink {
    public:
        bool flushRoundRecords(const vfp::domain::RoundResult &round, const QString &path,
                               const QList<InspectionRecord> &records, QString *) override
        {
            dbPath = path;
            batches.append(records);
            rounds.append(round);
            return true;
        }
        QString dbPath;
        QList<QList<InspectionRecord>> batches;
        QList<vfp::domain::RoundResult> rounds;
    } sink;

    FlowScene scene;
    RoundCounterNode *counter = addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("storage-port"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);
    // 模拟自动上报未入队：algorithmPassed 仍为 true，最终汇总必须为 NG。
    ex->setRoundReportHandler([](const FlowRoundSnapshot &,
                                 const std::shared_ptr<FlowRunContext> &) { return false; });

    // 先验证同步局部执行：没有 RoundResult，就不得借用上一轮或伪造轮次身份。
    CaptureSink localSink;
    ex->setInspectionSink(&localSink);
    ex->executeUpTo(counter);
    QCOMPARE(localSink.batches.size(), 1);
    QCOMPARE(localSink.rounds.size(), 1);
    QVERIFY(localSink.rounds.first().runId.isEmpty());
    QCOMPARE(localSink.rounds.first().roundId, quint64(0));
    QVERIFY(!localSink.batches.first().isEmpty());
    for (const InspectionRecord &record : localSink.batches.first()) {
        QVERIFY(record.runId.isEmpty());
        QCOMPARE(record.roundId, quint64(0));
        QVERIFY(record.nodeName != kRoundSummaryNodeName);
    }
    ex->setInspectionSink(&sink);

    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(rounds.count(), 1);
    QCOMPARE(sink.batches.size(), 1);
    const QList<InspectionRecord> &batch = sink.batches.first();
    QVERIFY(batch.size() >= 2);   // 节点记录 + 整轮汇总
    const InspectionRecord &summary = batch.last();
    QCOMPARE(summary.nodeName, kRoundSummaryNodeName);
    QCOMPARE(summary.flowName, QStringLiteral("storage-port"));
    QVERIFY(!summary.passed);
    QCOMPARE(summary.value, QStringLiteral("NG"));
    QVERIFY(!sink.dbPath.isEmpty());   // 端口收到既有 DB 路径，不新增协议/配置
    // 端口收到的轮次身份与快照同源：同一个 runId/roundId，缺值不回退。
    QCOMPARE(sink.rounds.size(), 1);
    QCOMPARE(sink.rounds.first().flowName, QStringLiteral("storage-port"));
    QVERIFY(!sink.rounds.first().runId.isEmpty());
    QCOMPARE(sink.rounds.first().roundId, quint64(1));
    for (const InspectionRecord &record : batch) {
        QCOMPARE(record.runId, sink.rounds.first().runId);
        QCOMPARE(record.roundId, sink.rounds.first().roundId);
    }

    const auto snapshot = rounds.at(0).at(0).value<FlowRoundSnapshot>();
    QVERIFY(snapshot.algorithmPassed);
    QVERIFY(!snapshot.passed);
    QVERIFY(snapshot.roundResult.passed);
    QVERIFY(!snapshot.roundResult.finalPassed);
    // 轮末存储端口抛异常：不得越过 worker 边界；错误可见且轮次仍能正常收口。
    class ThrowingSink final : public vfp::ports::IRoundInspectionSink {
    public:
        bool flushRoundRecords(const vfp::domain::RoundResult &, const QString &,
                               const QList<InspectionRecord> &, QString *detail) override
        {
            if (detail) *detail = QStringLiteral("sink-boom");
            throw std::runtime_error("sink-boom");
        }
    } throwingSink;
    ex->setInspectionSink(&throwingSink);
    QSignalSpy throwingRounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(throwingRounds.count(), 1);
    const auto throwingSnapshot = throwingRounds.at(0).at(0).value<FlowRoundSnapshot>();
    QVERIFY(throwingSnapshot.algorithmPassed);   // 存储故障不改工件判定

    ex->setInspectionSink(nullptr);
    ex->setFlowScene(nullptr);
}

namespace {
class MemoryRoundSink final : public vfp::ports::IRoundInspectionSink {
public:
    bool flushRoundRecords(const vfp::domain::RoundResult &round, const QString &,
                           const QList<InspectionRecord> &records, QString *) override
    {
        rounds.append(round);
        batches.append(records);
        return true;
    }
    QList<vfp::domain::RoundResult> rounds;
    QList<QList<InspectionRecord>> batches;
};

class SimulatedCapturePort final : public vfp::domain::IRoundCapturePort {
public:
    SimulatedCapturePort(quint64 expectedFrames, quint64 deliveredFrames)
        : m_queue(8), m_adapter(m_queue, QStringLiteral("CAM_EXEC")),
          m_expectedFrames(expectedFrames), m_deliveredFrames(deliveredFrames)
    {
    }

    bool beginCaptureRound(const vfp::domain::RoundCaptureContext &context,
                           QString *detail) override
    {
        begins.append(context);
        vfp::domain::ProductionCaptureAdapter::CaptureContext capture;
        capture.runId = context.runId;
        capture.roundId = context.roundId;
        capture.triggerId = context.roundId * 10;   // 仅模拟触发号，不冒充 GTM/MVS 已分配
        if (!m_adapter.beginRound(capture)) {
            if (detail) *detail = QStringLiteral("模拟采集 begin 失败");
            return false;
        }
        m_adapter.setExpectedFrames(m_expectedFrames);
        for (quint64 i = 0; i < m_deliveredFrames; ++i) {
            ProductionFrame frame;
            frame.sequence = ++m_sequence;
            frame.triggerId = capture.triggerId;
            frame.runId = capture.runId;
            frame.roundId = capture.roundId;
            frame.bytes = QByteArray(4, char(i + 1));
            if (!m_adapter.acceptFrame(frame))
                return false;
        }
        return true;
    }

    bool finishCaptureRound(vfp::domain::RoundResult &result) override
    {
        const auto settlement = m_adapter.finishRound(result);
        finishes.append(settlement);
        return settlement.ok;
    }

    void cancelCaptureRound() override { ++cancels; }

    QList<vfp::domain::RoundCaptureContext> begins;
    QList<vfp::domain::ProductionCaptureAdapter::RoundSettlement> finishes;
    int cancels = 0;

private:
    ProductionFrameQueue m_queue;
    vfp::domain::ProductionCaptureAdapter m_adapter;
    quint64 m_expectedFrames = 1;
    quint64 m_deliveredFrames = 1;
    quint64 m_sequence = 0;
};

/// 模拟相机节点：按真实 MVS 节点的接线方式，在轮内取图前声明应到帧、取图后经采集端口
/// 发布并取回帧（不依赖相机 SDK）。
class SimulatedCameraNode final : public HalconNode {
public:
    struct Behavior {
        int framesPerRound = 1;
        quint64 firstSequence = 1;
        bool skipRound = false;          ///< 本轮不取图（模拟条件分支跳过/节点禁用）
        bool skipPublish = false;        ///< 声明应到帧后不发布（模拟取图失败）
        bool dropIdentity = false;       ///< 发布时清空 runId（模拟错关联）
        bool takeFrames = true;          ///< 发布后立即取回（false 模拟消费滞后）
        bool failOnReject = true;        ///< 入队被拒时算法侧判红（真实 MVS 节点同样 failLocked）
    };

    SimulatedCameraNode(std::shared_ptr<vfp::domain::ProductionCapturePort> port,
                        QString cameraId, Behavior behavior)
        : m_port(std::move(port)), m_cameraId(std::move(cameraId)),
          m_behavior(std::move(behavior)), m_sequence(m_behavior.firstSequence)
    {
    }

    void init() override { addOutputPort(QStringLiteral("图像"), PortDataType::Image); }
    bool process() override { return processDataOutputs(); }
    void run(bool = true) override
    {
        m_rejections.clear();
        if (m_behavior.skipRound) {
            m_params[QStringLiteral("moduleStatus")] = true;
            return;
        }
        const auto ctx = ownerContext();
        const auto identity = ctx ? ctx->roundIdentity() : FlowRunContext::RoundIdentity{};
        bool ok = true;
        for (int i = 0; i < m_behavior.framesPerRound; ++i) {
            m_port->beginCameraFrame(m_cameraId, QStringLiteral("sim-camera"));
            if (m_behavior.skipPublish)
                continue;
            ProductionFrame frame;
            frame.sequence = m_sequence++;
            frame.runId = m_behavior.dropIdentity ? QString() : identity.runId;
            frame.roundId = identity.roundId;
            frame.width = 4;
            frame.height = 2;
            frame.pixelType = 1;
            frame.bytes = QByteArray(8, static_cast<char>(frame.sequence));
            QString why;
            if (!m_port->publishCameraFrame(m_cameraId, frame, &why)) {
                m_rejections.append(why);
                ok = false;
                continue;
            }
            if (!m_behavior.takeFrames)
                continue;
            ProductionFrame taken;
            if (!m_port->takeCameraFrame(m_cameraId, &taken)) {
                m_rejections.append(QStringLiteral("take failed"));
                ok = false;
            }
        }
        m_params[QStringLiteral("moduleStatus")] = ok || !m_behavior.failOnReject;
        auto data = QSharedPointer<DataObject>::create();
        data->setData(QVariant(1));
        setOutputData(0, data);
    }

    QStringList rejections() const { return m_rejections; }
    quint64 sequence() const { return m_sequence; }
    void setBehaviorSkipRound(bool skip) { m_behavior.skipRound = skip; }

private:
    std::shared_ptr<vfp::domain::ProductionCapturePort> m_port;
    QString m_cameraId;
    Behavior m_behavior;
    quint64 m_sequence = 0;
    QStringList m_rejections;
};

SimulatedCameraNode *addSimulatedCamera(FlowScene &scene, int moduleId,
                                        std::shared_ptr<vfp::domain::ProductionCapturePort> port,
                                        const QString &cameraId,
                                        SimulatedCameraNode::Behavior behavior)
{
    auto *node = new SimulatedCameraNode(std::move(port), cameraId, std::move(behavior));
    node->setModuleId(moduleId);
    node->setName(QStringLiteral("模拟相机"));
    node->init();
    scene.adoptNode(node, QPointF(moduleId * 100, 0));
    return node;
}
}

void ReliabilityRegressionTest::executorCapturePortSettlesEachRound()
{
    FlowScene scene;
    RoundCounterNode *counter = addCounter(scene, 41);
    MemoryRoundSink sink;
    auto capture = std::make_shared<SimulatedCapturePort>(1, 1);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("capture-port"));
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);
    ex->setRoundCapturePort(capture);

    for (int round = 1; round <= 2; ++round) {
        QSignalSpy finished(ex, &FlowExecutor::roundFinished);
        QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
        QVERIFY(ex->wait(10000));
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(capture->begins.size(), round);
        QCOMPARE(capture->finishes.size(), round);
        QCOMPARE(capture->begins.last().roundId, quint64(1));   // 每次 startExecution 都是新 run
        QCOMPARE(capture->begins.last().runId, sink.rounds.last().runId);
        QCOMPARE(capture->finishes.last().identityMatched, true);
        QCOMPARE(capture->finishes.last().ok, true);
        const auto snapshot = finished.at(0).at(0).value<FlowRoundSnapshot>();
        QVERIFY(snapshot.algorithmPassed);
        QVERIFY(snapshot.roundResult.finalPassed);
        QCOMPARE(sink.rounds.last().roundId, quint64(1));
        QVERIFY(sink.rounds.last().finalPassed);
        QCOMPARE(sink.batches.last().last().value, QStringLiteral("OK"));
    }
    QCOMPARE(counter->executionSuccess(), true);
    QCOMPARE(capture->cancels, 0);
    ex->setFlowScene(nullptr);
    ex->setRoundCapturePort(nullptr);
    ex->setInspectionSink(nullptr);
}

void ReliabilityRegressionTest::executorCaptureFailureMakesFinalNg()
{
    FlowScene scene;
    addCounter(scene, 43);
    MemoryRoundSink sink;
    auto capture = std::make_shared<SimulatedCapturePort>(2, 1);   // 应到 2，实际 1
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("capture-missing-frame"));
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);
    ex->setRoundCapturePort(capture);

    QSignalSpy finished(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(finished.count(), 1);
    QCOMPARE(capture->finishes.size(), 1);
    QVERIFY(!capture->finishes.first().ok);
    QCOMPARE(capture->finishes.first().missingFrames, quint64(1));

    const auto snapshot = finished.at(0).at(0).value<FlowRoundSnapshot>();
    QVERIFY(snapshot.algorithmPassed);
    QVERIFY(snapshot.roundResult.passed);
    QVERIFY(!snapshot.roundResult.finalPassed);
    QVERIFY(!snapshot.passed);
    QVERIFY(!snapshot.roundResult.diagnostics.filter(QStringLiteral("少收到有效关联帧")).isEmpty());
    QCOMPARE(sink.rounds.size(), 1);
    QVERIFY(sink.rounds.first().passed);   // 采集故障不改写算法/工件判定
    QVERIFY(!sink.rounds.first().finalPassed);
    QCOMPARE(sink.batches.first().last().nodeName, kRoundSummaryNodeName);
    QCOMPARE(sink.batches.first().last().value, QStringLiteral("NG"));

    ex->setFlowScene(nullptr);
    ex->setRoundCapturePort(nullptr);
    ex->setInspectionSink(nullptr);
}

void ReliabilityRegressionTest::productionPortHealthyRoundKeepsOk()
{
    // OP-041 生产 FIFO 接线：模拟相机节点在真实轮次内经采集端口入队/取回，健康轮保持 OK。
    FlowScene scene;
    auto port = std::make_shared<vfp::domain::ProductionCapturePort>(4);
    port->setRequireTriggerAssociation(true);
    SimulatedCameraNode::Behavior behavior;
    behavior.firstSequence = 100;
    SimulatedCameraNode *camera = addSimulatedCamera(scene, 71, port, QStringLiteral("CAM_E2E"),
                                                     behavior);
    MemoryRoundSink sink;
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("production-port-healthy"));
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);
    ex->setRoundCapturePort(port);

    QSignalSpy finished(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(finished.count(), 1);
    const auto snapshot = finished.at(0).at(0).value<FlowRoundSnapshot>();
    QVERIFY(snapshot.algorithmPassed);
    QVERIFY(snapshot.roundResult.passed);
    QVERIFY(snapshot.roundResult.finalPassed);
    QVERIFY(snapshot.passed);
    QVERIFY(snapshot.roundResult.diagnostics.isEmpty());
    QCOMPARE(camera->rejections().size(), 0);
    QCOMPARE(camera->sequence(), quint64(101));
    QCOMPARE(port->channelCount(), 1);
    QCOMPARE(sink.rounds.size(), 1);
    QVERIFY(sink.rounds.first().finalPassed);
    QCOMPARE(sink.batches.first().last().value, QStringLiteral("OK"));

    ex->setFlowScene(nullptr);
    ex->setRoundCapturePort(nullptr);
    ex->setInspectionSink(nullptr);
}

void ReliabilityRegressionTest::productionPortOverflowForbidsOk()
{
    // 容量 1 + 同轮 2 帧且消费滞后：第 2 帧被拒；算法侧仍通过，只靠采集结算禁止 OK。
    FlowScene scene;
    auto port = std::make_shared<vfp::domain::ProductionCapturePort>(1);
    port->setRequireTriggerAssociation(true);
    SimulatedCameraNode::Behavior behavior;
    behavior.framesPerRound = 2;
    behavior.firstSequence = 200;
    behavior.takeFrames = false;
    behavior.failOnReject = false;
    SimulatedCameraNode *camera = addSimulatedCamera(scene, 72, port, QStringLiteral("CAM_OVF"),
                                                     behavior);
    MemoryRoundSink sink;
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("production-port-overflow"));
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);
    ex->setRoundCapturePort(port);

    QSignalSpy finished(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(finished.count(), 1);
    const auto snapshot = finished.at(0).at(0).value<FlowRoundSnapshot>();
    QVERIFY(snapshot.algorithmPassed);
    QVERIFY(snapshot.roundResult.passed);
    QVERIFY(!snapshot.roundResult.finalPassed);
    QVERIFY(!snapshot.passed);
    QVERIFY(!snapshot.roundResult.diagnostics.filter(QStringLiteral("被拒绝")).isEmpty());
    QCOMPARE(camera->rejections().size(), 1);
    QVERIFY(camera->rejections().first().contains(QStringLiteral("已满")));
    QCOMPARE(sink.rounds.size(), 1);
    QVERIFY(sink.rounds.first().passed);
    QVERIFY(!sink.rounds.first().finalPassed);
    QCOMPARE(sink.batches.first().last().value, QStringLiteral("NG"));

    ex->setFlowScene(nullptr);
    ex->setRoundCapturePort(nullptr);
    ex->setInspectionSink(nullptr);
}

void ReliabilityRegressionTest::productionPortMissingFrameForbidsOk()
{
    // 声明应到 1 帧但取图失败未发布：算法侧仍通过，采集结算必须判 NG。
    FlowScene scene;
    auto port = std::make_shared<vfp::domain::ProductionCapturePort>(4);
    port->setRequireTriggerAssociation(true);
    SimulatedCameraNode::Behavior behavior;
    behavior.firstSequence = 300;
    behavior.skipPublish = true;
    addSimulatedCamera(scene, 73, port, QStringLiteral("CAM_MISS"), behavior);
    MemoryRoundSink sink;
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("production-port-missing"));
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);
    ex->setRoundCapturePort(port);

    QSignalSpy finished(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(finished.count(), 1);
    const auto snapshot = finished.at(0).at(0).value<FlowRoundSnapshot>();
    QVERIFY(snapshot.algorithmPassed);
    QVERIFY(snapshot.roundResult.passed);
    QVERIFY(!snapshot.roundResult.finalPassed);
    QVERIFY(!snapshot.passed);
    QVERIFY(!snapshot.roundResult.diagnostics.filter(QStringLiteral("少收到有效关联帧")).isEmpty());
    QCOMPARE(sink.batches.first().last().value, QStringLiteral("NG"));

    ex->setFlowScene(nullptr);
    ex->setRoundCapturePort(nullptr);
    ex->setInspectionSink(nullptr);
}

void ReliabilityRegressionTest::productionPortWrongAssociationForbidsOk()
{
    // 帧缺少轮次身份：按错关联拒绝，算法侧仍通过，采集结算必须判 NG。
    FlowScene scene;
    auto port = std::make_shared<vfp::domain::ProductionCapturePort>(4);
    port->setRequireTriggerAssociation(true);
    SimulatedCameraNode::Behavior behavior;
    behavior.firstSequence = 400;
    behavior.dropIdentity = true;
    behavior.failOnReject = false;
    SimulatedCameraNode *camera = addSimulatedCamera(scene, 74, port, QStringLiteral("CAM_ASSOC"),
                                                     behavior);
    MemoryRoundSink sink;
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("production-port-association"));
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);
    ex->setRoundCapturePort(port);

    QSignalSpy finished(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(finished.count(), 1);
    const auto snapshot = finished.at(0).at(0).value<FlowRoundSnapshot>();
    QVERIFY(snapshot.algorithmPassed);
    QVERIFY(snapshot.roundResult.passed);
    QVERIFY(!snapshot.roundResult.finalPassed);
    QVERIFY(!snapshot.passed);
    QVERIFY(!snapshot.roundResult.diagnostics.filter(QStringLiteral("错关联")).isEmpty());
    QCOMPARE(camera->rejections().size(), 1);
    QVERIFY(camera->rejections().first().contains(QStringLiteral("错关联")));
    QCOMPARE(sink.batches.first().last().value, QStringLiteral("NG"));

    ex->setFlowScene(nullptr);
    ex->setRoundCapturePort(nullptr);
    ex->setInspectionSink(nullptr);
}

void ReliabilityRegressionTest::productionPortSkippedCameraRoundKeepsOk()
{
    // 第二轮相机节点未取图（条件分支跳过）：通道未声明应到帧，不得误报缺帧。
    FlowScene scene;
    auto port = std::make_shared<vfp::domain::ProductionCapturePort>(4);
    port->setRequireTriggerAssociation(true);
    SimulatedCameraNode::Behavior behavior;
    behavior.firstSequence = 500;
    SimulatedCameraNode *camera = addSimulatedCamera(scene, 75, port, QStringLiteral("CAM_SKIP"),
                                                     behavior);
    MemoryRoundSink sink;
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("production-port-skip"));
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);
    ex->setRoundCapturePort(port);

    for (int round = 1; round <= 2; ++round) {
        camera->setBehaviorSkipRound(round == 2);
        QSignalSpy finished(ex, &FlowExecutor::roundFinished);
        QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
        QVERIFY(ex->wait(10000));
        QTRY_COMPARE(finished.count(), 1);
        const auto snapshot = finished.at(0).at(0).value<FlowRoundSnapshot>();
        QVERIFY(snapshot.algorithmPassed);
        QVERIFY(snapshot.roundResult.passed);
        QVERIFY(snapshot.roundResult.finalPassed);
        QVERIFY(snapshot.roundResult.diagnostics.isEmpty());
    }
    QCOMPARE(camera->sequence(), quint64(501));
    QCOMPARE(sink.batches.size(), 2);
    QCOMPARE(sink.batches.first().last().value, QStringLiteral("OK"));
    QCOMPARE(sink.batches.last().last().value, QStringLiteral("OK"));

    ex->setFlowScene(nullptr);
    ex->setRoundCapturePort(nullptr);
    ex->setInspectionSink(nullptr);
}

void ReliabilityRegressionTest::executorCaptureAbortCancelsWithoutFinish()
{
    FlowScene scene;
    addCounter(scene, 44);
    MemoryRoundSink sink;
    auto capture = std::make_shared<SimulatedCapturePort>(1, 1);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("capture-abort"));
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);
    ex->setRoundCapturePort(capture);
    connect(ex, &FlowExecutor::nodeExecutionStarted, ex,
            [ex](NodeBase *) { ex->stopExecution(); }, Qt::DirectConnection);

    QSignalSpy finished(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(finished.count(), 1);
    const auto snapshot = finished.at(0).at(0).value<FlowRoundSnapshot>();
    QVERIFY(snapshot.aborted);
    QVERIFY(!snapshot.passed);
    QCOMPARE(capture->begins.size(), 1);
    QCOMPARE(capture->finishes.size(), 0);   // 半截轮不做缺帧/健康结算
    QCOMPARE(capture->cancels, 1);
    QCOMPARE(sink.rounds.size(), 0);          // 中止轮不写整轮汇总批次
}

void ReliabilityRegressionTest::executorCaptureAbandonCancelsWithoutFinish()
{
    // abandoned（不可恢复终局）与普通停止一样：半截轮只 cancel 采集，不 finish、不写整轮汇总。
    FlowScene scene;
    addCounter(scene, 45);
    MemoryRoundSink sink;
    auto capture = std::make_shared<SimulatedCapturePort>(1, 1);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("capture-abandon"));
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);
    ex->setRoundCapturePort(capture);
    connect(ex, &FlowExecutor::nodeExecutionStarted, ex,
            [ex](NodeBase *) {
                ex->markExecutionAbandoned(QStringLiteral("capture abandon test"));
            }, Qt::DirectConnection);

    QSignalSpy finished(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(finished.count(), 1);
    const auto snapshot = finished.at(0).at(0).value<FlowRoundSnapshot>();
    QVERIFY(snapshot.aborted);
    QVERIFY(!snapshot.passed);
    QCOMPARE(ex->getState(), ExecutionState::Error);
    QCOMPARE(capture->begins.size(), 1);
    QCOMPARE(capture->finishes.size(), 0);   // 半截轮不做缺帧/健康结算
    QCOMPARE(capture->cancels, 1);
    QCOMPARE(sink.rounds.size(), 0);          // 中止轮不写整轮汇总批次
}

void ReliabilityRegressionTest::roundConfigurationVersionIsPublished()
{
    // OP-033：冻结的配置版本随轮结果发布；运行期写回不推进版本，真正改配置才推进。
    FlowScene scene;
    auto *probe = new BlurNode();
    probe->setModuleId(61);
    probe->setName(QStringLiteral("配置版本探针"));
    probe->init();
    scene.adoptNode(probe, QPointF(0, 0));

    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("config-version"));
    ex->setStatsLogIntervalMs(0);
    QSignalSpy finished(ex, &FlowExecutor::roundFinished);

    const auto runOnce = [&]() -> FlowRoundSnapshot {
        finished.clear();
        if (ex->startExecution() != FlowExecutor::StartOutcome::Started)
            return {};
        if (!ex->wait(5000))
            return {};
        for (int i = 0; i < 100 && finished.isEmpty(); ++i)
            QTest::qWait(10);
        return finished.isEmpty() ? FlowRoundSnapshot()
                                  : finished.at(0).at(0).value<FlowRoundSnapshot>();
    };

    const FlowRoundSnapshot first = runOnce();
    const quint64 firstVersion = first.configurationVersion;
    QVERIFY(firstVersion != 0);
    QCOMPARE(first.roundResult.configurationVersion, firstVersion);
    QCOMPARE(vfp::domain::machineValues(first.roundResult)
                 .value(QStringLiteral("round.configurationVersion"))
                 .toULongLong(), firstVersion);

    // 运行期写回（非声明参数）不得推进配置版本。
    probe->setParam(QStringLiteral("moduleStatus"), false);
    const FlowRoundSnapshot second = runOnce();
    QCOMPARE(second.configurationVersion, firstVersion);

    // 真正改配置：版本必须变化，并同步出现在类型化结果里。
    probe->setParam(QStringLiteral("gaussKernelSize"), 5);
    const FlowRoundSnapshot third = runOnce();
    QVERIFY(third.configurationVersion != firstVersion);
    QCOMPARE(third.roundResult.configurationVersion, third.configurationVersion);
    ex->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::executorCaptureBeginFailureSkipsNodes()
{
    class RejectingCapture final : public vfp::domain::IRoundCapturePort {
    public:
        bool beginCaptureRound(const vfp::domain::RoundCaptureContext &,
                               QString *detail) override
        {
            ++begins;
            if (detail) *detail = QStringLiteral("模拟相机未就绪");
            return false;
        }
        bool finishCaptureRound(vfp::domain::RoundResult &) override
        {
            ++finishes;
            return true;
        }
        void cancelCaptureRound() override { ++cancels; }
        int begins = 0;
        int finishes = 0;
        int cancels = 0;
    };

    FlowScene scene;
    RoundCounterNode *counter = addCounter(scene, 42);
    MemoryRoundSink sink;
    auto capture = std::make_shared<RejectingCapture>();
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("capture-begin-fail"));
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);
    ex->setRoundCapturePort(capture);

    QSignalSpy errors(ex, &FlowExecutor::executionError);
    QSignalSpy finished(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_VERIFY(errors.count() >= 1);
    QTRY_COMPARE(finished.count(), 1);   // 半截轮可发中止快照供 UI 收口，但不写整轮汇总
    QVERIFY(finished.at(0).at(0).value<FlowRoundSnapshot>().aborted);
    QCOMPARE(capture->begins, 1);
    QCOMPARE(capture->finishes, 0);
    QCOMPARE(capture->cancels, 0);   // 未成功 begin，不得调用 cancel
    QCOMPARE(sink.rounds.size(), 0);
    QCOMPARE(counter->getParam(QStringLiteral("result")).toInt(), 0);   // 节点未被调度执行
    ex->setFlowScene(nullptr);
    ex->setRoundCapturePort(nullptr);
    ex->setInspectionSink(nullptr);
}

void ReliabilityRegressionTest::stopOnFailureErrorCarriesNodeReason()
{
    // OP-062 调试链：节点失败触发「判 NG/失败时停止流程」时，executionError 必须带上失败原因
    // （lastError 优先，其次任一 *Note 原因字段），不能只说“节点 X 执行失败”让现场无从定位。

    // ① 缺输入图像：HalconNode 失败分支写 lastError，执行错误消息应包含节点名与原因。
    {
        FlowScene scene;
        auto *blob = new OpencvBlobNode;
        blob->setModuleId(1);
        blob->setName(QStringLiteral("Blob分析"));
        blob->init();
        scene.adoptNode(blob, QPointF(0, 0));

        auto token = FlowExecutorToken::create(new FlowExecutor());
        auto *ex = token->executor();
        ex->setFlowScene(&scene);
        ex->setFlowName(QStringLiteral("stop-on-failure-last-error"));
        ex->setStatsLogIntervalMs(0);
        QStringList errors;
        QObject receiver;
        QObject::connect(ex, &FlowExecutor::executionError, &receiver,
                         [&errors](const QString &message) { errors << message; });
        QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
        QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
        QVERIFY(ex->wait(10000));
        QTRY_COMPARE(rounds.count(), 1);
        QCoreApplication::processEvents();
        const QString joined = errors.join(QStringLiteral("\n"));
        QVERIFY2(joined.contains(QStringLiteral("Blob分析")),
                 qPrintable(QStringLiteral("失败消息缺节点名：%1").arg(joined)));
        QVERIFY2(joined.contains(QStringLiteral("算子缺少输入图像")),
                 qPrintable(QStringLiteral("失败消息缺 lastError 原因：%1").arg(joined)));
        ex->setFlowScene(nullptr);
    }

    // ② 判 NG 但结果有效（卡尺结果判断）：原因写在 judgeNote（*Note）而不是 lastError，
    //    执行错误消息同样要带上该原因。
    {
        FlowScene scene;
        auto *src = new RoundImageSourceNode;
        src->setModuleId(1);
        src->setName(QStringLiteral("图像源"));
        src->init();
        scene.adoptNode(src, QPointF(0, 0));

        auto *caliper = new OpencvCaliperNode;
        caliper->setModuleId(2);
        caliper->setName(QStringLiteral("卡尺"));
        caliper->init();
        caliper->setParam(QStringLiteral("edgeMode"), 0);
        caliper->setParam(QStringLiteral("halfWidth"), 5);
        caliper->setParam(QStringLiteral("row1"), 8.0);
        caliper->setParam(QStringLiteral("col1"), 5.0);
        caliper->setParam(QStringLiteral("row2"), 8.0);
        caliper->setParam(QStringLiteral("col2"), 75.0);
        caliper->setParam(QStringLiteral("numLimitEnable"), true);
        caliper->setParam(QStringLiteral("numLimitLow"), 99);
        caliper->setParam(QStringLiteral("numLimitHigh"), 99);
        scene.adoptNode(caliper, QPointF(200, 0));
        QVERIFY(scene.createConnection(src->outputPorts().first(),
                                       caliper->inputPorts().first(), true));

        auto token = FlowExecutorToken::create(new FlowExecutor());
        auto *ex = token->executor();
        ex->setFlowScene(&scene);
        ex->setFlowName(QStringLiteral("stop-on-failure-judge-note"));
        ex->setStatsLogIntervalMs(0);
        QStringList errors;
        QObject receiver;
        QObject::connect(ex, &FlowExecutor::executionError, &receiver,
                         [&errors](const QString &message) { errors << message; });
        QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
        QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
        QVERIFY(ex->wait(10000));
        QTRY_COMPARE(rounds.count(), 1);
        QCoreApplication::processEvents();
        const QString joined = errors.join(QStringLiteral("\n"));
        QVERIFY2(joined.contains(QStringLiteral("数量判断失败")),
                 qPrintable(QStringLiteral("失败消息缺 judgeNote 原因：%1").arg(joined)));
        QVERIFY2(caliper->getParam(QStringLiteral("lastError")).toString().isEmpty(),
                 "卡尺判 NG 的原因应只写在 judgeNote（本用例验证 *Note 回退路径）");
        ex->setFlowScene(nullptr);
    }
}

void ReliabilityRegressionTest::roundStorageFailureSpillsToDisk()
{
    // 真实故障注入：数据库已配置但不可用（路径是目录）⇒ 轮末批次必须落 JSONL
    // 兜底并报错，不能因为 databasePath 非空就静默丢记录。
    QTemporaryDir brokenDir;
    QVERIFY(brokenDir.isValid());
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] {
        db->initialize(originalPath);
    });
    QVERIFY(!db->initialize(brokenDir.path()));   // 目录不能当 SQLite 库

    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("spill-fallback"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    QStringList errors;
    QObject receiver;
    QObject::connect(ex, &FlowExecutor::executionError, &receiver,
                     [&errors](const QString &message) { errors << message; });
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(rounds.count(), 1);

    const QString spill = FlowExecutor::spillFilePath(brokenDir.path());
    QVERIFY2(QFile::exists(spill), qPrintable(spill));
    QFile spillFile(spill);
    QVERIFY(spillFile.open(QIODevice::ReadOnly));
    QVERIFY(!spillFile.readAll().trimmed().isEmpty());
    // executionError 跨线程排队：先排空，否则 roundFinished（QSignalSpy 直连）会先满足断言。
    QCoreApplication::processEvents();
    bool hasSpillError = false;
    for (const QString &e : errors)
        if (e.contains(QStringLiteral("已落到")))
            hasSpillError = true;
    QVERIFY2(hasSpillError, qPrintable(errors.join(QStringLiteral("\n"))));
    ex->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::roundStorageAndSpillFailureIsReported()
{
    // 数据库不可用且兜底目录不存在：必须明确报“落盘兜底也失败”，不能静默丢。
    QTemporaryDir rootDir;
    QVERIFY(rootDir.isValid());
    // 用普通文件占位：spillBatchToDisk 会 mkpath 兜底目录，只有“目录无法创建”才真的写不出去。
    const QString blocker = rootDir.filePath(QStringLiteral("blocker"));
    QFile blockerFile(blocker);
    QVERIFY(blockerFile.open(QIODevice::WriteOnly));
    blockerFile.write("x");
    blockerFile.close();
    const QString brokenDb = blocker + QStringLiteral("/sub/visionflow.db");
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] {
        db->initialize(originalPath);
    });
    QVERIFY(!db->initialize(brokenDb));   // 父目录不存在，SQLite 无法打开

    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("spill-impossible"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    QStringList errors;
    QObject receiver;
    QObject::connect(ex, &FlowExecutor::executionError, &receiver,
                     [&errors](const QString &message) { errors << message; });
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(rounds.count(), 1);
    QCoreApplication::processEvents();

    bool bothFailed = false;
    for (const QString &e : errors)
        if (e.contains(QStringLiteral("落盘兜底也失败")))
            bothFailed = true;
    QVERIFY2(bothFailed, qPrintable(errors.join(QStringLiteral("\n"))));
    QVERIFY(!QFile::exists(FlowExecutor::spillFilePath(brokenDb)));
    ex->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::corruptDatabaseFileIsRejectedAndSpilled()
{
    // 文件损坏：SQLite 能打开文件但建表/查询失败 ⇒ initialize 必须失败，轮末仍落 JSONL。
    QTemporaryDir corruptDir;
    QVERIFY(corruptDir.isValid());
    const QString corruptDb = corruptDir.filePath(QStringLiteral("corrupt.db"));
    {
        QFile file(corruptDb);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(QByteArray(4096, 'x')), qint64(4096));   // 不是 SQLite 头
    }
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] {
        db->initialize(originalPath);
    });
    QVERIFY(!db->initialize(corruptDb));

    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("corrupt-db"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    QStringList errors;
    QObject receiver;
    QObject::connect(ex, &FlowExecutor::executionError, &receiver,
                     [&errors](const QString &message) { errors << message; });
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(rounds.count(), 1);
    QCoreApplication::processEvents();

    QVERIFY(QFile::exists(FlowExecutor::spillFilePath(corruptDb)));
    bool hasSpillError = false;
    for (const QString &e : errors)
        if (e.contains(QStringLiteral("已落到")))
            hasSpillError = true;
    QVERIFY2(hasSpillError, qPrintable(errors.join(QStringLiteral("\n"))));
    ex->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::readOnlyDatabaseFileIsRejectedAndSpilled()
{
    // OP-022 权限故障窗口：数据库文件只读时 initialize 必须失败，轮末仍落 JSONL 兜底并报错，
    // 不得静默算成功或把本轮数据丢掉。
    QTemporaryDir roDir;
    QVERIFY(roDir.isValid());
    const QString roDb = roDir.filePath(QStringLiteral("readonly.db"));
    {
        QFile file(roDb);
        QVERIFY(file.open(QIODevice::WriteOnly));   // 创建空库文件，稍后恢复权限再初始化
    }
    QVERIFY2(QFile::setPermissions(roDb, QFileDevice::ReadOwner),
             "测试前置：应能把临时库文件设为只读");
    QVERIFY2(!(QFileInfo(roDb).permissions() & QFileDevice::WriteOwner),
             "测试前置：只读文件不应保留写权限");

    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath, roDb] {
        QFile::setPermissions(roDb, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        db->initialize(originalPath);
    });
    QVERIFY2(!db->initialize(roDb), "只读数据库文件不得被接受为可写库");
    const QString dbError = db->lastDatabaseError();
    QVERIFY2(!dbError.isEmpty(), "只读库初始化失败必须留下原因");

    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("readonly-db-round"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    QStringList errors;
    QObject receiver;
    QObject::connect(ex, &FlowExecutor::executionError, &receiver,
                     [&errors](const QString &message) { errors << message; });
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(rounds.count(), 1);
    QCoreApplication::processEvents();

    const QString spill = FlowExecutor::spillFilePath(roDb);
    QVERIFY2(QFile::exists(spill), qPrintable(spill));
    int spillLines = 0;
    {
        QFile spillFile(spill);
        QVERIFY(spillFile.open(QIODevice::ReadOnly | QIODevice::Text));
        while (!spillFile.atEnd()) {
            if (!spillFile.readLine().trimmed().isEmpty())
                ++spillLines;
        }
    }
    QVERIFY2(spillLines >= 2, "只读库故障轮必须把节点记录与整轮汇总兜底写到 JSONL");
    bool hasSpillError = false;
    for (const QString &message : errors) {
        if (message.contains(QStringLiteral("已落到")))
            hasSpillError = true;
    }
    QVERIFY2(hasSpillError, qPrintable(errors.join(QStringLiteral("\n"))));

    // 权限恢复后的恢复路径：同一路径初始化为可写库后重放兜底 JSONL，应全部导入且二次重放幂等。
    QVERIFY2(QFile::setPermissions(roDb, QFileDevice::ReadOwner | QFileDevice::WriteOwner),
             "测试后置：应能恢复临时库文件写权限");
    QVERIFY2(db->initialize(roDb), qPrintable(db->lastDatabaseError()));
    int imported = -1;
    int rejected = -1;
    QString replayError;
    QVERIFY2(db->replayInspectionJsonl(spill, &imported, &rejected, &replayError),
             qPrintable(replayError));
    QCOMPARE(imported, spillLines);
    QCOMPARE(rejected, 0);
    QVERIFY2(db->replayInspectionJsonl(spill, &imported, &rejected, &replayError),
             qPrintable(replayError));
    QCOMPARE(imported, 0);
    QCOMPARE(rejected, 0);

    QFile::remove(spill);
    ex->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::multipleFailedRoundsAccumulateSpillAndReplayAll()
{
    // OP-022 连续故障轮：同一执行器两轮写库失败时，兜底 JSONL 必须追加而非覆盖，
    // 保留两轮（不同 roundId）的记录；权限恢复后一次重放应全部导入且二次重放幂等。
    QTemporaryDir roDir;
    QVERIFY(roDir.isValid());
    const QString roDb = roDir.filePath(QStringLiteral("readonly-multi.db"));
    {
        QFile file(roDb);
        QVERIFY(file.open(QIODevice::WriteOnly));
    }
    QVERIFY2(QFile::setPermissions(roDb, QFileDevice::ReadOwner),
             "测试前置：应能把临时库文件设为只读");
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath, roDb] {
        QFile::setPermissions(roDb, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        db->initialize(originalPath);
    });
    QVERIFY2(!db->initialize(roDb), "只读数据库文件不得被接受为可写库");

    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("multi-spill-round"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    QStringList errors;
    QObject receiver;
    QObject::connect(ex, &FlowExecutor::executionError, &receiver,
                     [&errors](const QString &message) { errors << message; });

    const QString spill = FlowExecutor::spillFilePath(roDb);
    QFile::remove(spill);
    auto readSpillLines = [&spill]() {
        QStringList out;
        QFile file(spill);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
            return out;
        while (!file.atEnd()) {
            const QString line = QString::fromUtf8(file.readLine()).trimmed();
            if (!line.isEmpty())
                out << line;
        }
        return out;
    };
    auto runOneRound = [&ex]() {
        QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
        QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
        QVERIFY(ex->wait(10000));
        QTRY_COMPARE(rounds.count(), 1);
        QCoreApplication::processEvents();
    };

    runOneRound();
    const QStringList firstLines = readSpillLines();
    QVERIFY2(firstLines.size() >= 2, "第一轮失败必须写入节点记录与整轮汇总兜底行");
    runOneRound();
    const QStringList bothLines = readSpillLines();
    QCOMPARE(bothLines.size(), firstLines.size() * 2);

    QSet<QString> roundKeys;
    for (const QString &line : bothLines) {
        const QJsonObject obj = QJsonDocument::fromJson(line.toUtf8()).object();
        QVERIFY2(!obj.isEmpty(), qPrintable(QStringLiteral("兜底行不是合法 JSON：%1").arg(line)));
        if (obj.contains(QStringLiteral("roundId"))) {
            roundKeys.insert(obj.value(QStringLiteral("runId")).toString()
                             + QLatin1Char('#')
                             + QString::number(obj.value(QStringLiteral("roundId")).toInt()));
        }
    }
    QVERIFY2(roundKeys.size() == 2,
             qPrintable(QStringLiteral("两轮记录身份应恰好两组，实际=%1")
                            .arg(roundKeys.size())));

    // 权限恢复后回灌：两轮记录全部导入，二次重放幂等
    QVERIFY2(QFile::setPermissions(roDb, QFileDevice::ReadOwner | QFileDevice::WriteOwner),
             "测试后置：应能恢复临时库文件写权限");
    QVERIFY2(db->initialize(roDb), qPrintable(db->lastDatabaseError()));
    int imported = -1;
    int rejected = -1;
    QString replayError;
    QVERIFY2(db->replayInspectionJsonl(spill, &imported, &rejected, &replayError),
             qPrintable(replayError));
    QCOMPARE(imported, bothLines.size());
    QCOMPARE(rejected, 0);
    QVERIFY2(db->replayInspectionJsonl(spill, &imported, &rejected, &replayError),
             qPrintable(replayError));
    QCOMPARE(imported, 0);
    QCOMPARE(rejected, 0);

    QFile::remove(spill);
    ex->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::spillFileExceedingSizeLimitRotatesOnce()
{
    // OP-022 兜底文件上限：超过 64MB 时先轮转为 .1（只留一份旧文件），再追加本轮新记录；
    // 旧 .1 必须被新备份替换，当前文件只含新批次。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dbPath = tmp.filePath(QStringLiteral("db/visionflow.db"));
    const QString spill = FlowExecutor::spillFilePath(dbPath);
    QVERIFY(QDir().mkpath(QFileInfo(spill).absolutePath()));

    const QString backup = spill + QStringLiteral(".1");
    {
        QFile oldBackup(backup);
        QVERIFY(oldBackup.open(QIODevice::WriteOnly));
        oldBackup.write("old-backup");
    }
    constexpr qint64 kOverLimit = 64LL * 1024 * 1024 + 1;
    {
        QFile huge(spill);
        QVERIFY(huge.open(QIODevice::WriteOnly));
        const QByteArray chunk(1024 * 1024, '\0');
        for (int i = 0; i < 64; ++i)
            QVERIFY(huge.write(chunk) == chunk.size());
        QVERIFY(huge.write(QByteArray(1, '\0')) == 1);
        QVERIFY(huge.flush());
    }
    QCOMPARE(QFileInfo(spill).size(), kOverLimit);

    InspectionRecord record;
    record.flowName = QStringLiteral("rotate-flow");
    record.nodeName = QStringLiteral("rotate-node");
    record.passed = true;
    record.value = QStringLiteral("OK");
    QString written;
    QVERIFY2(FlowExecutor::spillBatchToDisk(dbPath, {record}, &written),
             "超限轮转后写入新批次失败");
    QCOMPARE(written, spill);

    QVERIFY2(QFileInfo::exists(backup), "旧兜底文件应轮转为 .1");
    QCOMPARE(QFileInfo(backup).size(), kOverLimit);
    QVERIFY2(QFileInfo(spill).size() < 1024 * 1024,
             "轮转后的当前兜底文件只应包含本轮新批次");
    QFile fresh(spill);
    QVERIFY(fresh.open(QIODevice::ReadOnly | QIODevice::Text));
    const QStringList lines =
        QString::fromUtf8(fresh.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QCOMPARE(lines.size(), 1);
    const QJsonObject obj = QJsonDocument::fromJson(lines.first().toUtf8()).object();
    QCOMPARE(obj.value(QStringLiteral("node")).toString(), record.nodeName);
    QCOMPARE(obj.value(QStringLiteral("flow")).toString(), record.flowName);

    QFile::remove(spill);
    QFile::remove(backup);
}

void ReliabilityRegressionTest::spillRotationFailureReportsReasonAndRefusesOversizedAppend()
{
    // OP-072：兜底 JSONL 超 64MB 需要轮转；旧 .1 备份被占用/无法删除时轮转失败，
    // 必须明确报原因并拒绝继续向已超限文件追加，不能在“轮转没成功”的情况下无限增长。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dbPath = tmp.filePath(QStringLiteral("db/visionflow.db"));
    const QString spill = FlowExecutor::spillFilePath(dbPath);
    QVERIFY(QDir().mkpath(QFileInfo(spill).absolutePath()));

    // 用目录占住 .1 路径：QFile::remove 无法删除非空目录，跨平台稳定注入轮转失败。
    const QString backup = spill + QStringLiteral(".1");
    QVERIFY(QDir().mkpath(backup));
    {
        QFile sentinel(backup + QStringLiteral("/keep"));
        QVERIFY(sentinel.open(QIODevice::WriteOnly));
        sentinel.write("keep");
    }
    constexpr qint64 kOverLimit = 64LL * 1024 * 1024 + 1;
    {
        QFile huge(spill);
        QVERIFY(huge.open(QIODevice::WriteOnly));
        QVERIFY(huge.resize(kOverLimit));
    }
    QCOMPARE(QFileInfo(spill).size(), kOverLimit);

    InspectionRecord record;
    record.flowName = QStringLiteral("rotate-fail-flow");
    record.nodeName = QStringLiteral("rotate-fail-node");
    record.passed = true;
    record.value = QStringLiteral("OK");
    QString written;
    QString error;
    QVERIFY2(!FlowExecutor::spillBatchToDisk(dbPath, {record}, &written, &error),
             "旧备份占位导致轮转失败时仍返回成功");
    QVERIFY2(error.contains(QStringLiteral("轮转失败")), qPrintable(error));
    QVERIFY(written.isEmpty());
    QCOMPARE(QFileInfo(spill).size(), kOverLimit);   // 超限文件不得继续追加变大
    QVERIFY2(QDir(backup).exists(), "轮转失败时旧备份占位应原样保留");

    // 解除占位后恢复：轮转成功、旧的超限文件成为 .1，当前文件只写本轮新批次。
    QVERIFY(QFile::remove(backup + QStringLiteral("/keep")));
    QVERIFY(QDir().rmdir(backup));
    error.clear();
    QVERIFY2(FlowExecutor::spillBatchToDisk(dbPath, {record}, &written, &error),
             qPrintable(error));
    QCOMPARE(written, spill);
    QVERIFY(QFileInfo::exists(backup));
    QCOMPARE(QFileInfo(backup).size(), kOverLimit);
    QVERIFY2(QFileInfo(spill).size() < 1024 * 1024,
             "轮转恢复后当前兜底文件只应包含本轮新批次");
}

void ReliabilityRegressionTest::concurrentSpillWritersPreserveEveryJsonlLine()
{
    // OP-022 并发兜底：多线程同时向同一数据库路径写失败批次，JSONL 行不得交叉损坏或丢失。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dbPath = tmp.filePath(QStringLiteral("db/visionflow.db"));
    const QString spill = FlowExecutor::spillFilePath(dbPath);
    QFile::remove(spill);

    constexpr int kThreads = 4;
    constexpr int kBatchesPerThread = 6;
    constexpr int kRecordsPerBatch = 3;
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&, t]() {
            for (int b = 0; b < kBatchesPerThread; ++b) {
                QList<InspectionRecord> batch;
                for (int r = 0; r < kRecordsPerBatch; ++r) {
                    InspectionRecord rec;
                    rec.flowName = QStringLiteral("并发流程%1").arg(t);
                    rec.nodeName = QStringLiteral("节点%1-%2-%3").arg(t).arg(b).arg(r);
                    rec.passed = (r % 2 == 0);
                    rec.value = QStringLiteral("V-%1").arg(r);
                    rec.runId = QStringLiteral("run-%1").arg(t);
                    rec.roundId = static_cast<quint64>(b + 1);
                    rec.recordId = QStringLiteral("rec-%1-%2-%3").arg(t).arg(b).arg(r);
                    rec.timestamp = QDateTime::currentDateTimeUtc();
                    batch << rec;
                }
                QString written;
                if (!FlowExecutor::spillBatchToDisk(dbPath, batch, &written))
                    ++failures;
            }
        });
    }
    for (auto &worker : workers)
        worker.join();
    QCOMPARE(failures.load(), 0);

    QFile file(spill);
    QVERIFY2(file.open(QIODevice::ReadOnly | QIODevice::Text), qPrintable(spill));
    QSet<QString> recordIds;
    int lineCount = 0;
    while (!file.atEnd()) {
        const QByteArray raw = file.readLine();
        if (raw.trimmed().isEmpty())
            continue;
        ++lineCount;
        QJsonParseError parseError;
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
        QVERIFY2(parseError.error == QJsonParseError::NoError,
                 qPrintable(QStringLiteral("并发写入产生损坏 JSONL：%1").arg(QString::fromUtf8(raw))));
        const QJsonObject obj = doc.object();
        QVERIFY(!obj.isEmpty());
        recordIds.insert(obj.value(QStringLiteral("recordId")).toString());
    }
    const int expectedLines = kThreads * kBatchesPerThread * kRecordsPerBatch;
    QCOMPARE(lineCount, expectedLines);
    QCOMPARE(recordIds.size(), expectedLines);
    QFile::remove(spill);
}

void ReliabilityRegressionTest::sqliteWriteLockExhaustsRetriesSpillsAndReplays()
{
    // OP-022 真实 SQLite 写锁冲突：独立连接持有 BEGIN IMMEDIATE 写锁时，默认 AppDatabase
    // 适配器经三次有界重试仍收到 SQLite 的真实 locked/busy 错误（非注入 sink 伪造），
    // 轮末必须落 JSONL 并向用户报错；释放锁后重放全部导入且二次重放幂等。
    QTemporaryDir busyDir;
    QVERIFY(busyDir.isValid());
    const QString busyDb = busyDir.filePath(QStringLiteral("busy.db"));
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();

    const QString lockConnName = QStringLiteral("op88_sqlite_write_lock");
    QSqlDatabase lockDb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), lockConnName);
    lockDb.setDatabaseName(busyDb);
    const auto releaseLock = [&lockDb]() {
        if (!lockDb.isValid())
            return;
        if (lockDb.isOpen()) {
            QSqlQuery unlock(lockDb);
            unlock.exec(QStringLiteral("ROLLBACK"));
            lockDb.close();
        }
        const QString name = lockDb.connectionName();
        lockDb = QSqlDatabase();
        QSqlDatabase::removeDatabase(name);
    };
    const auto restoreDb = qScopeGuard([db, originalPath, &releaseLock] {
        releaseLock();
        db->initialize(originalPath);
    });

    QVERIFY2(db->initialize(busyDb), qPrintable(db->lastDatabaseError()));
    QVERIFY2(lockDb.open(), qPrintable(lockDb.lastError().text()));
    {
        QSqlQuery setup(lockDb);
        QVERIFY2(setup.exec(QStringLiteral("PRAGMA busy_timeout=0")),
                 qPrintable(setup.lastError().text()));
        QVERIFY2(setup.exec(QStringLiteral("BEGIN IMMEDIATE")),
                 qPrintable(setup.lastError().text()));
    }
    // 前置探针：确认外部写锁确实生效（另一条连接立即写应被拒绝），避免锁未拿住却测了空气。
    {
        const QString probeConn = QStringLiteral("op88_sqlite_write_lock_probe");
        QSqlDatabase probe = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), probeConn);
        probe.setDatabaseName(busyDb);
        QVERIFY2(probe.open(), qPrintable(probe.lastError().text()));
        bool probeBlocked = false;
        {
            QSqlQuery pq(probe);
            pq.exec(QStringLiteral("PRAGMA busy_timeout=0"));
            probeBlocked = !pq.exec(QStringLiteral(
                "INSERT INTO inspection_results (flow_name, node_name, passed) VALUES ('probe', 'probe', 1)"));
        }
        probe.close();
        probe = QSqlDatabase();
        QSqlDatabase::removeDatabase(probeConn);
        QVERIFY2(probeBlocked, "测试前置：外部写锁应先阻止其它连接写入");
    }

    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("sqlite-locked-round"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    QStringList errors;
    QObject receiver;
    QObject::connect(ex, &FlowExecutor::executionError, &receiver,
                     [&errors](const QString &message) { errors << message; });
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    // 默认适配器对 SQLITE_BUSY 有 3 次有界重试（每次 busy_timeout=5000ms），等待须覆盖重试窗口。
    QVERIFY2(ex->wait(40000), "写锁冲突下等待轮次结束超时");
    QTRY_COMPARE_WITH_TIMEOUT(rounds.count(), 1, 40000);
    // WS-19：写库已移到后台队列；三次重试（每次 busy_timeout=5000ms）在后台线程里跑完，
    // 等队列清空后再核对兜底文件与报错（不静默丢）。
    QCOMPARE(DbWriteQueue::instance()->flush(40000), 0);
    QCoreApplication::processEvents();

    const QString dbError = db->lastDatabaseError();
    QVERIFY2(dbError.contains(QStringLiteral("locked"), Qt::CaseInsensitive)
                 || dbError.contains(QStringLiteral("busy"), Qt::CaseInsensitive),
             qPrintable(dbError));

    const QString spill = FlowExecutor::spillFilePath(busyDb);
    QVERIFY2(QFile::exists(spill), qPrintable(spill));
    int spillLines = 0;
    {
        QFile spillFile(spill);
        QVERIFY(spillFile.open(QIODevice::ReadOnly | QIODevice::Text));
        while (!spillFile.atEnd()) {
            if (!spillFile.readLine().trimmed().isEmpty())
                ++spillLines;
        }
    }
    QVERIFY2(spillLines >= 2, "写锁冲突轮必须把节点记录与整轮汇总兜底写到 JSONL");
    bool hasSpillError = false;
    for (const QString &message : errors) {
        if (message.contains(QStringLiteral("已落到")))
            hasSpillError = true;
    }
    QVERIFY2(hasSpillError, qPrintable(errors.join(QStringLiteral("\n"))));

    // 释放外部写锁后回灌兜底文件：全部导入且二次重放幂等。
    releaseLock();
    int imported = -1;
    int rejected = -1;
    QString replayError;
    QVERIFY2(db->replayInspectionJsonl(spill, &imported, &rejected, &replayError),
             qPrintable(replayError));
    QCOMPARE(imported, spillLines);
    QCOMPARE(rejected, 0);
    QVERIFY2(db->replayInspectionJsonl(spill, &imported, &rejected, &replayError),
             qPrintable(replayError));
    QCOMPARE(imported, 0);
    QCOMPARE(rejected, 0);

    QFile::remove(spill);
    ex->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::sqliteDeferredConstraintCommitFailureSpillsAndReplays()
{
    // OP-022 真实 COMMIT 阶段失败：预置带 DEFERRABLE INITIALLY DEFERRED 外键的
    // inspection_results 表，使整批 INSERT 成功但 COMMIT 由 SQLite 返回外键约束错误。
    // 默认适配器必须识别 commit 失败并重试耗尽后落 JSONL 兜底，不得谎报成功或静默丢数；
    // 修复后的正常库重放兜底文件必须全部导入且二次重放幂等。
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString commitDb = tmp.filePath(QStringLiteral("commit-fail.db"));
    const QString replayDb = tmp.filePath(QStringLiteral("commit-replay.db"));
    const QString seedConnName = QStringLiteral("op90_seed_commit_fail");
    {
        QSqlDatabase seed = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), seedConnName);
        seed.setDatabaseName(commitDb);
        QVERIFY2(seed.open(), qPrintable(seed.lastError().text()));
        {
            QSqlQuery q(seed);
            QVERIFY2(q.exec(QStringLiteral("PRAGMA foreign_keys=ON")),
                     qPrintable(q.lastError().text()));
            QVERIFY2(q.exec(QStringLiteral("CREATE TABLE parent (id INTEGER PRIMARY KEY)")),
                     qPrintable(q.lastError().text()));
            QVERIFY2(q.exec(QStringLiteral("INSERT INTO parent (id) VALUES (1)")),
                     qPrintable(q.lastError().text()));
            QVERIFY2(q.exec(QStringLiteral(
                         "CREATE TABLE inspection_results ("
                         " id INTEGER PRIMARY KEY AUTOINCREMENT,"
                         " flow_name TEXT NOT NULL,"
                         " node_name TEXT NOT NULL,"
                         " passed INTEGER NOT NULL,"
                         " value TEXT,"
                         " timestamp DATETIME DEFAULT CURRENT_TIMESTAMP,"
                         " run_id TEXT,"
                         " round_id INTEGER,"
                         " record_id TEXT,"
                         " bad_parent INTEGER DEFAULT 2 REFERENCES parent(id)"
                         "   DEFERRABLE INITIALLY DEFERRED"
                         ")")),
                     qPrintable(q.lastError().text()));
        }
        seed.close();
        seed = QSqlDatabase();
        QSqlDatabase::removeDatabase(seedConnName);
    }

    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath] {
        db->initialize(originalPath);
    });
    QVERIFY2(db->initialize(commitDb), qPrintable(db->lastDatabaseError()));

    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("sqlite-commit-fail-round"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    QStringList errors;
    QObject receiver;
    QObject::connect(ex, &FlowExecutor::executionError, &receiver,
                     [&errors](const QString &message) { errors << message; });
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(15000));
    QTRY_COMPARE(rounds.count(), 1);
    QCoreApplication::processEvents();

    const QString dbError = db->lastDatabaseError();
    QVERIFY2(dbError.contains(QStringLiteral("stage=commit")),
             qPrintable(QStringLiteral("应记录在 commit 阶段失败：%1").arg(dbError)));
    QVERIFY2(dbError.contains(QStringLiteral("FOREIGN KEY"), Qt::CaseInsensitive),
             qPrintable(dbError));

    const QString spill = FlowExecutor::spillFilePath(commitDb);
    QVERIFY2(QFile::exists(spill), qPrintable(spill));
    int spillLines = 0;
    {
        QFile spillFile(spill);
        QVERIFY(spillFile.open(QIODevice::ReadOnly | QIODevice::Text));
        while (!spillFile.atEnd()) {
            if (!spillFile.readLine().trimmed().isEmpty())
                ++spillLines;
        }
    }
    QVERIFY2(spillLines >= 2, "提交失败轮必须把节点记录与整轮汇总兜底写到 JSONL");
    bool hasSpillError = false;
    for (const QString &message : errors) {
        if (message.contains(QStringLiteral("已落到")))
            hasSpillError = true;
    }
    QVERIFY2(hasSpillError, qPrintable(errors.join(QStringLiteral("\n"))));

    // 修复后的正常库重放兜底文件：全部导入且二次重放幂等。
    QVERIFY2(db->initialize(replayDb), qPrintable(db->lastDatabaseError()));
    int imported = -1;
    int rejected = -1;
    QString replayError;
    QVERIFY2(db->replayInspectionJsonl(spill, &imported, &rejected, &replayError),
             qPrintable(replayError));
    QCOMPARE(imported, spillLines);
    QCOMPARE(rejected, 0);
    QVERIFY2(db->replayInspectionJsonl(spill, &imported, &rejected, &replayError),
             qPrintable(replayError));
    QCOMPARE(imported, 0);
    QCOMPARE(rejected, 0);

    QFile::remove(spill);
    ex->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::lockedSpillFileReportsSpillFailureAndKeepsPriorContent()
{
    // OP-022 兜底文件被外部程序独占打开：本轮写库失败后的 JSONL 追加必须失败，并明确报
    // “落盘兜底也失败”（不得谎称已落到），且既有兜底文件中的历史记录不得被截断或改写。
    QTemporaryDir roDir;
    QVERIFY(roDir.isValid());
    const QString roDb = roDir.filePath(QStringLiteral("readonly-locked-spill.db"));
    {
        QFile file(roDb);
        QVERIFY(file.open(QIODevice::WriteOnly));
    }
    QVERIFY2(QFile::setPermissions(roDb, QFileDevice::ReadOwner),
             "测试前置：应能把临时库文件设为只读");
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDb = qScopeGuard([db, originalPath, roDb] {
        QFile::setPermissions(roDb, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        db->initialize(originalPath);
    });
    QVERIFY2(!db->initialize(roDb), "只读数据库文件不得被接受为可写库");

    const QString spill = FlowExecutor::spillFilePath(roDb);
    QVERIFY(QDir().mkpath(QFileInfo(spill).absolutePath()));
    const QByteArray priorLine = QByteArrayLiteral(
        "{\"ts\":\"2026-12-20T01:02:03.000Z\",\"flow\":\"prior-flow\",\"node\":\"prior-node\","
        "\"passed\":true,\"value\":\"ok\",\"runId\":\"prior-run\",\"roundId\":1,"
        "\"recordId\":\"prior-rec\"}");
    {
        QFile file(spill);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(priorLine + '\n'), qint64(priorLine.size() + 1));
    }

#ifdef Q_OS_WIN
    // Windows 独占共享模式 0：其它句柄无法打开/追加同一兜底文件。
    const QString nativeSpill = QDir::toNativeSeparators(spill);
    HANDLE exclusive = CreateFileW(reinterpret_cast<LPCWSTR>(nativeSpill.utf16()),
                                   GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY2(exclusive != INVALID_HANDLE_VALUE,
             qPrintable(QStringLiteral("测试前置：无法独占打开兜底文件 %1").arg(spill)));
    const auto closeExclusive = qScopeGuard([&exclusive] {
        if (exclusive != INVALID_HANDLE_VALUE) {
            CloseHandle(exclusive);
            exclusive = INVALID_HANDLE_VALUE;
        }
    });
#else
    QSKIP("兜底文件独占锁故障注入当前依赖 Windows 文件共享语义");
#endif

    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("locked-spill-round"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    QStringList errors;
    QObject receiver;
    QObject::connect(ex, &FlowExecutor::executionError, &receiver,
                     [&errors](const QString &message) { errors << message; });
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(rounds.count(), 1);
    QCoreApplication::processEvents();

    bool spillFailureReported = false;
    bool spillClaimed = false;
    for (const QString &message : errors) {
        if (message.contains(QStringLiteral("落盘兜底也失败")))
            spillFailureReported = true;
        if (message.contains(QStringLiteral("已落到")))
            spillClaimed = true;
    }
    QVERIFY2(spillFailureReported, qPrintable(errors.join(QStringLiteral("\n"))));
    QVERIFY2(!spillClaimed, "兜底追加失败时不得声称已落到 JSONL");

#ifdef Q_OS_WIN
    // 先解除独占再读取：共享模式 0 期间连读句柄也会被拒绝。
    if (exclusive != INVALID_HANDLE_VALUE) {
        CloseHandle(exclusive);
        exclusive = INVALID_HANDLE_VALUE;
    }
    {
        QFile file(spill);
        QVERIFY2(file.open(QIODevice::ReadOnly), "独占解除后应能读取兜底文件");
        QCOMPARE(file.readAll(), priorLine + '\n');
    }
#endif

    // 恢复后重放既有兜底：原一行必须完好且可导入，二次重放幂等。
    QVERIFY2(QFile::setPermissions(roDb, QFileDevice::ReadOwner | QFileDevice::WriteOwner),
             "测试后置：应能恢复临时库文件写权限");
    QVERIFY2(db->initialize(roDb), qPrintable(db->lastDatabaseError()));
    int imported = -1;
    int rejected = -1;
    QString replayError;
    QVERIFY2(db->replayInspectionJsonl(spill, &imported, &rejected, &replayError),
             qPrintable(replayError));
    QCOMPARE(imported, 1);
    QCOMPARE(rejected, 0);
    QVERIFY2(db->replayInspectionJsonl(spill, &imported, &rejected, &replayError),
             qPrintable(replayError));
    QCOMPARE(imported, 0);
    QCOMPARE(rejected, 0);

    QFile::remove(spill);
    ex->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::roundSinkCommitUnknownPersistsOnceAfterSpillAndReplay()
{
    // OP-022 故障窗口：存储端口实际已把本轮批次提交进库，但调用方收到失败（回执/提交结果未知）。
    // 执行器必须仍落 JSONL 兜底并向用户报错；数据库里该轮只能有一份；重放同一 JSONL 必须幂等（新增 0 行）。
    class CommitThenReportFailureSink final : public vfp::ports::IRoundInspectionSink {
    public:
        bool flushRoundRecords(const vfp::domain::RoundResult &round, const QString &,
                               const QList<InspectionRecord> &records, QString *detail) override
        {
            ++calls;
            wroteOk = AppDatabase::instance()->saveInspectionResults(records);
            lastRound = round;
            lastRecords = records;
            if (detail) {
                *detail = wroteOk ? QStringLiteral("提交回执丢失（结果未知）")
                                  : AppDatabase::instance()->lastDatabaseError();
            }
            return false;   // 无论真实写入是否成功，调用方只收到失败
        }
        int calls = 0;
        bool wroteOk = false;
        vfp::domain::RoundResult lastRound;
        QList<InspectionRecord> lastRecords;
    } sink;

    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("commit-unknown-round"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);

    const QString dbPath = AppDatabase::instance()->databasePath();
    QVERIFY(!dbPath.isEmpty());
    const QString spill = FlowExecutor::spillFilePath(dbPath);
    QFile::remove(spill);
    QFile::remove(spill + QStringLiteral(".1"));

    QStringList errors;
    QObject receiver;
    QObject::connect(ex, &FlowExecutor::executionError, &receiver,
                     [&errors](const QString &message) { errors << message; });
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QTRY_COMPARE(rounds.count(), 1);
    QCoreApplication::processEvents();

    QCOMPARE(sink.calls, 1);
    QVERIFY2(sink.wroteOk, qPrintable(AppDatabase::instance()->lastDatabaseError()));
    const QString runId = sink.lastRound.runId;
    const quint64 roundId = sink.lastRound.roundId;
    QVERIFY(!runId.isEmpty());
    QVERIFY(roundId > 0);
    const int batchSize = sink.lastRecords.size();
    QVERIFY2(batchSize >= 2, "轮末批次至少包含节点记录与整轮汇总");
    QSet<QString> expectedIds;
    for (const InspectionRecord &record : sink.lastRecords) {
        QVERIFY2(!record.recordId.isEmpty(), "轮末批次记录必须携带 recordId");
        QCOMPARE(record.runId, runId);
        QCOMPARE(record.roundId, roundId);
        expectedIds.insert(record.recordId);
    }
    QCOMPARE(expectedIds.size(), batchSize);

    // ① 首次写入实际已提交：库里恰好一份且 recordId 完整
    auto *db = AppDatabase::instance();
    const QList<InspectionRecord> rowsBefore = db->queryRoundResults(runId, roundId);
    QCOMPARE(rowsBefore.size(), batchSize);
    QSet<QString> storedIds;
    bool hasSummaryRow = false;
    for (const InspectionRecord &row : rowsBefore) {
        storedIds.insert(row.recordId);
        if (row.nodeName == kRoundSummaryNodeName)
            hasSummaryRow = true;
    }
    QCOMPARE(storedIds, expectedIds);
    QVERIFY(hasSummaryRow);

    // ② 调用方收到失败：执行器仍必须落 JSONL 兜底并给出包含 detail 的错误
    QVERIFY2(QFile::exists(spill), qPrintable(spill));
    {
        QFile spillFile(spill);
        QVERIFY(spillFile.open(QIODevice::ReadOnly | QIODevice::Text));
        int lines = 0;
        while (!spillFile.atEnd()) {
            if (!spillFile.readLine().trimmed().isEmpty())
                ++lines;
        }
        QCOMPARE(lines, batchSize);
    }
    bool hasSpillError = false;
    for (const QString &message : errors) {
        if (message.contains(QStringLiteral("已落到"))
            && message.contains(QStringLiteral("提交回执丢失"))) {
            hasSpillError = true;
        }
    }
    QVERIFY2(hasSpillError, qPrintable(errors.join(QStringLiteral("\n"))));

    // ③ 重放同一 JSONL：按 recordId 全部识别为重复，导入 0、拒绝 0、总行数不变
    int imported = -1;
    int rejected = -1;
    QString replayError;
    QVERIFY2(db->replayInspectionJsonl(spill, &imported, &rejected, &replayError),
             qPrintable(replayError));
    QCOMPARE(imported, 0);
    QCOMPARE(rejected, 0);
    const QList<InspectionRecord> rowsAfter = db->queryRoundResults(runId, roundId);
    QCOMPARE(rowsAfter.size(), batchSize);
    QSet<QString> afterIds;
    for (const InspectionRecord &row : rowsAfter)
        afterIds.insert(row.recordId);
    QCOMPARE(afterIds, expectedIds);

    QFile::remove(spill);
    ex->setInspectionSink(nullptr);
    ex->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::runIdentityIsUniqueAcrossRestartsAndKeepsLegacySequence()
{
    // 身份有三个不同维度：UUID run、run 内 roundId、执行器生命周期 sequence。
    // 停止再启动必须换 runId 且 roundId 从 1 开始；旧 {round.sequence} 仍全局递增。
    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *executor = token->executor();
    executor->setFlowScene(&scene);
    executor->setFlowName(QStringLiteral("run-id-contract"));
    executor->setFlowMode(FlowMode::SoftwareTrigger);
    executor->setStatsLogIntervalMs(0);

    QList<FlowRoundSnapshot> snapshots;
    QObject snapshotReceiver;   // 断言提前返回时先断开连接，再销毁 snapshots
    connect(executor, &FlowExecutor::roundFinished, &snapshotReceiver,
            [&snapshots](const FlowRoundSnapshot &snapshot) { snapshots.append(snapshot); });
    auto runOneRound = [this, executor] {
        QSignalSpy finished(executor, &FlowExecutor::roundFinished);
        QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::Started);
        QVERIFY(executor->wait(10000));
        QTRY_COMPARE(finished.size(), 1);
    };

    // 同一连续运行的前两轮共享 UUID，roundId=1,2，旧 sequence 也是 1,2。
    executor->setFlowMode(FlowMode::Continuous);
    const QMetaObject::Connection stopAfterTwo = connect(
        executor, &FlowExecutor::roundFinished, executor,
        [executor](const FlowRoundSnapshot &snapshot) {
            if (snapshot.sequence == 2)
                executor->stopExecution();
        }, Qt::DirectConnection);
    QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(executor->wait(10000));
    QTRY_COMPARE(snapshots.size(), 2);
    disconnect(stopAfterTwo);

    // 停止后再次启动是新 run：roundId 重新从 1 开始，旧 sequence 继续为 3。
    executor->setFlowMode(FlowMode::SoftwareTrigger);
    runOneRound();
    QTRY_COMPARE(snapshots.size(), 3);
    const FlowRoundSnapshot &first = snapshots.at(0);
    const FlowRoundSnapshot &second = snapshots.at(1);
    const FlowRoundSnapshot &third = snapshots.at(2);
    QVERIFY(!first.roundResult.runId.isEmpty());
    QCOMPARE(second.roundResult.runId, first.roundResult.runId);
    QVERIFY(third.roundResult.runId != first.roundResult.runId);
    QCOMPARE(first.roundResult.roundId, quint64(1));
    QCOMPARE(second.roundResult.roundId, quint64(2));
    QCOMPARE(third.roundResult.roundId, quint64(1));
    QCOMPARE(first.roundResult.executorSequence, quint64(1));
    QCOMPARE(second.roundResult.executorSequence, quint64(2));
    QCOMPARE(third.roundResult.executorSequence, quint64(3));
    QCOMPARE(first.sequence, quint64(1));
    QCOMPARE(second.sequence, quint64(2));
    QCOMPARE(third.sequence, quint64(3));
    QCOMPARE(first.payload.value(QStringLiteral("round.sequence")).toULongLong(), quint64(1));
    QCOMPARE(second.payload.value(QStringLiteral("round.sequence")).toULongLong(), quint64(2));
    QCOMPARE(vfp::domain::machineValues(third.roundResult)
                 .value(QStringLiteral("round.sequence")).toULongLong(), quint64(3));
    // UUID 是无花括号 canonical 文本；只校验可解析且规范化后一致，不依赖具体随机值。
    const QUuid firstUuid(first.roundResult.runId);
    const QUuid thirdUuid(third.roundResult.runId);
    QVERIFY(!firstUuid.isNull());
    QVERIFY(!thirdUuid.isNull());
    QCOMPARE(firstUuid.toString(QUuid::WithoutBraces), first.roundResult.runId);
    QCOMPARE(thirdUuid.toString(QUuid::WithoutBraces), third.roundResult.runId);

    // 重建执行器模拟应用重启后的新实例：不得复用旧 runId 或继承旧 sequence。
    auto rebuiltToken = FlowExecutorToken::create(new FlowExecutor());
    auto *rebuilt = rebuiltToken->executor();
    rebuilt->setFlowScene(&scene);
    rebuilt->setFlowName(QStringLiteral("run-id-contract"));
    rebuilt->setFlowMode(FlowMode::SoftwareTrigger);
    rebuilt->setStatsLogIntervalMs(0);
    QSignalSpy rebuiltRounds(rebuilt, &FlowExecutor::roundFinished);
    QCOMPARE(rebuilt->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(rebuilt->wait(10000));
    QTRY_COMPARE(rebuiltRounds.size(), 1);
    const auto rebuiltSnapshot = qvariant_cast<FlowRoundSnapshot>(rebuiltRounds.first().at(0));
    QVERIFY(rebuiltSnapshot.roundResult.runId != first.roundResult.runId);
    QVERIFY(rebuiltSnapshot.roundResult.runId != third.roundResult.runId);
    QCOMPARE(rebuiltSnapshot.roundResult.roundId, quint64(1));
    QCOMPARE(rebuiltSnapshot.roundResult.executorSequence, quint64(1));

    executor->setFlowScene(nullptr);
    rebuilt->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::rejectedPlanDoesNotConsumeRunRoundId()
{
    // 计划编译拒绝发生在进入节点调度前：不得消耗 run 内 roundId；
    // 旧 executorSequence 保持历史行为，仍在轮首递增，因此下一次成功轮为 2。
    FlowScene scene;
    auto *first = scene.createNode(NodeBase::LOGIC, QPointF(0, 0), QStringLiteral("Formula"));
    auto *second = scene.createNode(NodeBase::LOGIC, QPointF(180, 0), QStringLiteral("Formula"));
    QVERIFY(first && second);
    first->setParam(QStringLiteral("expression"), QStringLiteral("1"));
    second->setParam(QStringLiteral("expression"), QStringLiteral("2"));
    first->setModuleId(7);
    second->setModuleId(7);   // 重复 moduleId：计划校验稳定拒绝
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *executor = token->executor();
    executor->setFlowScene(&scene);
    executor->setFlowName(QStringLiteral("run-id-rejected-plan"));
    executor->setFlowMode(FlowMode::SoftwareTrigger);
    executor->setStatsLogIntervalMs(0);
    executor->setPlanDrivenEnabled(true);

    QSignalSpy rounds(executor, &FlowExecutor::roundFinished);
    QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(executor->wait(10000));
    QCOMPARE(rounds.size(), 0);

    second->setModuleId(8);   // 消除重复 moduleId，下一次计划可编译
    QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(executor->wait(10000));
    QTRY_COMPARE(rounds.size(), 1);
    const auto snapshot = qvariant_cast<FlowRoundSnapshot>(rounds.first().at(0));
    QCOMPARE(snapshot.roundResult.roundId, quint64(1));
    QCOMPARE(snapshot.roundResult.executorSequence, quint64(2));
    QCOMPARE(snapshot.sequence, quint64(2));

    executor->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::recordNodeDirectWriteUsesCurrentRoundIdentity()
{
    // “数据记录”节点在 execute() 内即时单条写库，不经过 FlowExecutor 的轮末批次。
    // 它必须主动读取当前轮身份；局部执行没有 RoundResult，仍须写 NULL。
    const QString flowName = QStringLiteral("record-round-identity");
    FlowScene scene;
    RoundTextSourceNode *source = addTextSource(scene, 21);
    auto *recorder = new RecordNode;
    recorder->setModuleId(22);
    recorder->setName(QStringLiteral("数据记录"));
    recorder->init();
    recorder->setParam(QStringLiteral("flowName"), flowName);
    recorder->setParam(QStringLiteral("nodeName"), QStringLiteral("record-node"));
    scene.adoptNode(recorder, QPointF(400, 0));
    QVERIFY(scene.createConnection(source->outputPorts().first(),
                                  recorder->inputPorts().first(), true));

    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *executor = token->executor();
    executor->setFlowScene(&scene);
    executor->setFlowName(flowName);
    executor->setFlowMode(FlowMode::SoftwareTrigger);
    executor->setStatsLogIntervalMs(0);

    QSignalSpy rounds(executor, &FlowExecutor::roundFinished);
    QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(executor->wait(10000));
    QTRY_COMPARE(rounds.size(), 1);
    const auto snapshot = qvariant_cast<FlowRoundSnapshot>(rounds.first().at(0));
    QVERIFY(snapshot.passed);

    const QList<InspectionRecord> roundRows = AppDatabase::instance()->queryRoundResults(
        snapshot.roundResult.runId, snapshot.roundResult.roundId, 0);
    bool foundRecorder = false;
    int recorderRows = 0;
    int genericRows = 0;
    for (const InspectionRecord &row : roundRows) {
        if (row.nodeName == recorder->fullName())
            ++genericRows;   // 执行器通用行：RecordNode 自写后不得重复
        if (row.nodeName != QStringLiteral("record-node"))
            continue;
        ++recorderRows;
        foundRecorder = true;
        QCOMPARE(row.value, QStringLiteral("record-value"));
        QCOMPARE(row.runId, snapshot.roundResult.runId);
        QCOMPARE(row.roundId, snapshot.roundResult.roundId);
    }
    QVERIFY2(foundRecorder, "RecordNode 的即时写库行没有关联到当前轮");
    QCOMPARE(recorderRows, 1);   // 一次执行只落一行
    QCOMPARE(genericRows, 0);    // 不再追加执行器通用行

    executor->executeUpTo(recorder);
    const QList<InspectionRecord> recent = AppDatabase::instance()->queryResults(
        QDateTime::currentDateTime().addSecs(-300),
        QDateTime::currentDateTime().addSecs(60), 500, flowName);
    bool foundLocal = false;
    for (const InspectionRecord &row : recent) {
        if (row.nodeName != QStringLiteral("record-node")
            || (row.runId == snapshot.roundResult.runId
                && row.roundId == snapshot.roundResult.roundId)) {
            continue;
        }
        foundLocal = true;
        QVERIFY(row.runId.isEmpty());
        QCOMPARE(row.roundId, quint64(0));
    }
    QVERIFY2(foundLocal, "局部执行后未找到独立的 RecordNode 行");

    executor->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::recordNodeFailedDirectWriteIsRetriedThroughRoundBatch()
{
    // 审查回归：RecordNode 即时写库失败不等于“已经落库”。原始记录必须转入轮末批次，
    // 由存储端口重试/落 JSONL；成功路径仍不得再追加一条 fullName 通用行。
    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    const auto restoreDatabase = qScopeGuard([db, originalPath] {
        db->initialize(originalPath);
    });

    QTemporaryDir blockerDir;
    QVERIFY(blockerDir.isValid());
    const QString blocker = blockerDir.filePath(QStringLiteral("not-a-directory"));
    {
        QFile file(blocker);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write("x") == 1);
    }
    const QString brokenPath = blocker + QStringLiteral("/sub/visionflow.db");
    QVERIFY(!db->initialize(brokenPath));

    class CaptureSink final : public vfp::ports::IRoundInspectionSink {
    public:
        bool flushRoundRecords(const vfp::domain::RoundResult &, const QString &,
                               const QList<InspectionRecord> &records, QString *) override
        {
            batches.append(records);
            return true;
        }
        QList<QList<InspectionRecord>> batches;
    } sink;

    FlowScene scene;
    RoundTextSourceNode *source = addTextSource(scene, 31);
    auto *recorder = new RecordNode;
    recorder->setModuleId(32);
    recorder->setName(QStringLiteral("失败记录"));
    recorder->init();
    recorder->setParam(QStringLiteral("flowName"), QStringLiteral("record-write-failure"));
    recorder->setParam(QStringLiteral("nodeName"), QStringLiteral("record-custom-name"));
    scene.adoptNode(recorder, QPointF(400, 0));
    QVERIFY(scene.createConnection(source->outputPorts().first(),
                                   recorder->inputPorts().first(), true));

    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *executor = token->executor();
    executor->setFlowScene(&scene);
    executor->setFlowName(QStringLiteral("record-write-failure"));
    executor->setFlowMode(FlowMode::SoftwareTrigger);
    executor->setStatsLogIntervalMs(0);
    executor->setInspectionSink(&sink);

    QSignalSpy rounds(executor, &FlowExecutor::roundFinished);
    QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(executor->wait(10000));
    QTRY_COMPARE(rounds.count(), 1);
    QCOMPARE(recorder->directWriteStatus(), RecordNode::DirectWriteStatus::Failed);
    QCOMPARE(sink.batches.size(), 1);

    const QList<InspectionRecord> &batch = sink.batches.first();
    int customRows = 0;
    int genericRows = 0;
    InspectionRecord failedRecord;
    for (const InspectionRecord &record : batch) {
        if (record.nodeName == QStringLiteral("record-custom-name")) {
            ++customRows;
            failedRecord = record;
        } else if (record.nodeName == recorder->fullName()) {
            ++genericRows;
        }
    }
    QCOMPARE(customRows, 1);
    QCOMPARE(genericRows, 0);
    QVERIFY(!failedRecord.recordId.isEmpty());
    QCOMPARE(failedRecord.value, QStringLiteral("record-value"));
    QVERIFY(!failedRecord.runId.isEmpty());
    QVERIFY(failedRecord.roundId > 0);

    // 局部执行没有轮次身份，但失败记录仍须进入同一交付点，不能因 currentRoundIdentity 为空丢失。
    sink.batches.clear();
    executor->executeUpTo(recorder);
    QCOMPARE(sink.batches.size(), 1);
    int localCustomRows = 0;
    for (const InspectionRecord &record : sink.batches.first()) {
        if (record.nodeName == QStringLiteral("record-custom-name")) {
            ++localCustomRows;
            QVERIFY(record.runId.isEmpty());
            QCOMPARE(record.roundId, quint64(0));
            QVERIFY(!record.recordId.isEmpty());
        }
    }
    QCOMPARE(localCustomRows, 1);
    executor->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::queuedRoundsKeepTheirOwnValues()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    const QString device = QStringLiteral("ROUND_SNAPSHOT_TEST");
    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(device, QStringLiteral("TCP"), QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("Client")},
        {QStringLiteral("serverIp"), QStringLiteral("127.0.0.1")},
        {QStringLiteral("port"), server.serverPort()}}));
    DeviceCleanup cleanup{cm, device};
    QVERIFY(cm->openDevice(device));
    QTRY_VERIFY(server.hasPendingConnections());
    auto *peer = server.nextPendingConnection();
    QVERIFY(peer);
    QTRY_VERIFY(cm->deviceInfo(device).isConnected);
    QByteArray bytes;
    connect(peer, &QTcpSocket::readyRead, this, [peer, &bytes] { bytes += peer->readAll(); });
    auto *event = new TextDirectSendEvent(QStringLiteral("ROUND_SNAPSHOT_SEND"), device, cm);
    event->setTemplate(QStringLiteral("{7.result}"));
    event->setSuffix(QStringLiteral("\n"));
    QVERIFY(cm->addSendEvent(event));
    FlowScene scene;
    auto *node = addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("fast"));
    ex->setFlowMode(FlowMode::Continuous);
    QList<FlowRoundSnapshot> received;
    connect(ex, &FlowExecutor::roundFinished, this,
            [&received, cm](const FlowRoundSnapshot &s) {
        received.append(s);
        if (!s.aborted) cm->fireEnabledSendEvents(s.payload);
    }, Qt::QueuedConnection);
    connect(ex, &FlowExecutor::roundFinished, ex, [ex](const FlowRoundSnapshot &s) {
        if (s.sequence == 4) ex->stopExecution();
    }, Qt::DirectConnection);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(15000)); // 故意不处理 UI 事件，四轮都完成后才消费队列
    QVERIFY(received.isEmpty());
    node->setParam(QStringLiteral("result"), 999);
    QTRY_COMPARE(received.size(), 4);
    QTRY_COMPARE(bytes, QByteArray("1\n2\n3\n4\n"));
    for (int i = 0; i < received.size(); ++i) {
        const auto &s = received[i];
        QCOMPARE(s.sequence, quint64(i + 1));
        QCOMPARE(s.flowName, QStringLiteral("fast"));
        QVERIFY(s.passed && !s.aborted && s.finishedAt.isValid());
        QCOMPARE(s.payload.value(QStringLiteral("7.result")).toInt(), i + 1);
        QVERIFY(s.payload.contains(QStringLiteral("7.elapsedMs")));
    }
    ex->resetRuntimeStats();
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(15000));
    QTRY_COMPARE(received.size(), 5);
    QCOMPARE(received.last().sequence, quint64(5));
    QTRY_COMPARE(bytes, QByteArray("1\n2\n3\n4\n5\n"));
}

void ReliabilityRegressionTest::concurrentFlowsKeepTheirOwnVariables()
{
    FlowScene a, b;
    addCounter(a, 7, 100);
    addCounter(b, 7, 200); // 两流程可有相同模块号
    auto ta = FlowExecutorToken::create(new FlowExecutor());
    auto tb = FlowExecutorToken::create(new FlowExecutor());
    QList<FlowRoundSnapshot> received;
    auto prepare = [this, &received](FlowExecutor *ex, FlowScene *scene, const QString &name) {
        ex->setFlowScene(scene);
        ex->setFlowName(name);
        ex->setFlowMode(FlowMode::Continuous);
        connect(ex, &FlowExecutor::roundFinished, this,
                [&received](const FlowRoundSnapshot &s) { received.append(s); }, Qt::QueuedConnection);
        connect(ex, &FlowExecutor::roundFinished, ex, [ex](const FlowRoundSnapshot &s) {
            if (s.sequence == 3) ex->stopExecution();
        }, Qt::DirectConnection);
    };
    prepare(ta->executor(), &a, QStringLiteral("A"));
    prepare(tb->executor(), &b, QStringLiteral("B"));
    QCOMPARE(ta->executor()->startExecution(), FlowExecutor::StartOutcome::Started);
    QCOMPARE(tb->executor()->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ta->executor()->wait(15000));
    QVERIFY(tb->executor()->wait(15000));
    QTRY_COMPARE(received.size(), 6);
    for (const auto &s : received) {
        const int offset = s.flowName == QStringLiteral("A") ? 100 : 200;
        QCOMPARE(s.payload.value(QStringLiteral("7.result")).toInt(), offset + int(s.sequence));
        QCOMPARE(s.sceneBindingGeneration,
                 s.flowName == QStringLiteral("A")
                     ? ta->executor()->sceneBindingGeneration()
                     : tb->executor()->sceneBindingGeneration());
    }
}

void ReliabilityRegressionTest::failedRoundDoesNotReportUnexecutedNodes()
{
    FlowScene scene;
    auto *first = addCounter(scene, 7);
    auto *second = addCounter(scene, 8);
    second->addInputPort(QStringLiteral("触发"), PortDataType::Any);
    QVERIFY(scene.createConnection(first->outputPorts().first(), second->inputPorts().first(), true));
    first->failOn = 2;
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowMode(FlowMode::Continuous);
    QSignalSpy spy(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(15000));
    QTRY_COMPARE(spy.size(), 2);
    const auto good = qvariant_cast<FlowRoundSnapshot>(spy[0][0]);
    const auto bad = qvariant_cast<FlowRoundSnapshot>(spy[1][0]);
    QVERIFY(good.passed);
    QVERIFY(good.payload.contains(QStringLiteral("8.result")));
    QVERIFY(!bad.passed && !bad.aborted);
    QVERIFY(!bad.payload.contains(QStringLiteral("7.result")));
    QVERIFY(!bad.payload.contains(QStringLiteral("8.result")));
}

void ReliabilityRegressionTest::abortedRoundIsNotPassed()
{
    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    connect(ex, &FlowExecutor::nodeExecutionStarted, ex,
            [ex](NodeBase *) { ex->stopExecution(); }, Qt::DirectConnection);
    QSignalSpy spy(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(15000));
    QTRY_COMPARE(spy.size(), 1);
    const auto s = qvariant_cast<FlowRoundSnapshot>(spy[0][0]);
    QVERIFY(s.aborted && !s.passed);
}

void ReliabilityRegressionTest::writeGateDuringRoundDoesNotAbortOrDropSink()
{
    // OP-030/OP-022：写闸只拦“新运行/配置写入”，不得打断已经开始的轮；
    // 运行中权限收回（writesBlocked 置真）后本轮仍须完成并经存储端口落库。
    class CaptureSink final : public vfp::ports::IRoundInspectionSink {
    public:
        bool flushRoundRecords(const vfp::domain::RoundResult &round, const QString &,
                               const QList<InspectionRecord> &records, QString *) override
        {
            batches.append(records);
            rounds.append(round);
            return true;
        }
        QList<QList<InspectionRecord>> batches;
        QList<vfp::domain::RoundResult> rounds;
    } sink;

    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowName(QStringLiteral("write-gate-running"));
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    ex->setInspectionSink(&sink);

    auto *session = SessionManager::instance();
    session->setWritesBlocked(false);
    const QScopeGuard restoreGate([session] { session->setWritesBlocked(false); });
    bool blockedDuringNode = false;
    connect(ex, &FlowExecutor::nodeExecutionStarted, ex,
            [session, &blockedDuringNode](NodeBase *) {
                if (!blockedDuringNode) {
                    session->setWritesBlocked(true);   // 模拟运行中收回权限
                    blockedDuringNode = true;
                }
            }, Qt::DirectConnection);

    QSignalSpy spy(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(10000));
    QVERIFY2(blockedDuringNode, "节点开始前未触发写闸注入，本腿未覆盖运行中收回");
    QVERIFY2(session->writesBlocked(), "写闸未在轮中生效");
    QTRY_COMPARE(spy.count(), 1);
    const auto snapshot = qvariant_cast<FlowRoundSnapshot>(spy.at(0).at(0));
    QVERIFY2(snapshot.passed && !snapshot.aborted, "写闸中途开启误中止了已开始的轮");
    QVERIFY(snapshot.payload.contains(QStringLiteral("7.result")));
    QCOMPARE(sink.batches.size(), 1);
    QCOMPARE(sink.rounds.size(), 1);
    QVERIFY(sink.rounds.first().passed);
    QVERIFY(!sink.batches.first().isEmpty());
    const InspectionRecord &summary = sink.batches.first().last();
    QCOMPARE(summary.nodeName, kRoundSummaryNodeName);
    QVERIFY(summary.passed);
    QCOMPARE(summary.value, QStringLiteral("OK"));
}

void ReliabilityRegressionTest::receiveFreshnessAndConsumption()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    const QString device = QStringLiteral("FRESHNESS_TEST");
    auto *cm = CommunicationManager::instance();
    QVERIFY(cm->addDevice(device, QStringLiteral("TCP"), QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("Client")},
        {QStringLiteral("serverIp"), QStringLiteral("127.0.0.1")},
        {QStringLiteral("port"), server.serverPort()}}));
    DeviceCleanup cleanup{cm, device};
    QVERIFY(cm->openDevice(device));
    QTRY_VERIFY(server.hasPendingConnections());
    auto *peer = server.nextPendingConnection();
    QVERIFY(peer);
    QTRY_VERIFY(cm->deviceInfo(device).isConnected);
    ReceiveDataNode node;
    node.init();
    node.setParam(QStringLiteral("deviceName"), device);
    QVERIFY(!node.execute());
    QVERIFY(!node.getOutputData(0));
    peer->write("value=42");
    peer->flush();
    QTRY_COMPARE(node.getParam(QStringLiteral("lastData")).toString(), QStringLiteral("value=42"));
    QVERIFY(node.execute());
    QVERIFY(node.execute()); // 默认允许有效期内复用
    node.setParam(QStringLiteral("requireNewData"), true);
    QVERIFY(!node.execute());
    QVERIFY(!node.getOutputData(0));
    peer->write("value=43");
    peer->flush();
    QTRY_COMPARE(node.getParam(QStringLiteral("lastData")).toString(), QStringLiteral("value=43"));
    QVERIFY(node.execute());
    node.setParam(QStringLiteral("requireNewData"), false);
    node.setParam(QStringLiteral("maxDataAgeMs"), 1);
    QTest::qWait(20);
    QVERIFY(!node.execute());
    QVERIFY(!node.getOutputData(0));
    QVERIFY(node.getParam(QStringLiteral("lastDataNote")).toString().contains(QStringLiteral("过期")));
    node.setParam(QStringLiteral("maxDataAgeMs"), 0);
    QVERIFY(node.execute()); // 显式不限时仍受连接/新数据门控
    node.setParam(QStringLiteral("filterPattern"), QStringLiteral("value="));
    QVERIFY(!node.execute()); // 更改过滤规则必须收到新数据
    peer->write("value=44");
    peer->flush();
    QTRY_COMPARE(node.getParam(QStringLiteral("lastData")).toString(), QStringLiteral("44"));
    QVERIFY(node.execute());
    QCOMPARE(node.getOutputData(0)->getData().toString(), QStringLiteral("44"));
    const QJsonObject saved = node.toJson();
    ReceiveDataNode restored;
    restored.init();
    restored.fromJson(saved);
    QVERIFY(!restored.execute()); // 方案中的 lastData 不得冒充本次连接的新报文
    QVERIFY(cm->closeDevice(device));
    QVERIFY(!node.execute());
    QVERIFY(!node.getOutputData(0));
    QVERIFY(!node.getParam(QStringLiteral("moduleStatus")).toBool());
    node.run(); // 直接调试入口同样清输出
    QVERIFY(!node.getOutputData(0));
    QVERIFY(cm->openDevice(device));
    QTRY_VERIFY(server.hasPendingConnections());
    auto *reconnected = server.nextPendingConnection();
    QVERIFY(reconnected);
    QTRY_VERIFY(cm->deviceInfo(device).isConnected);
    QVERIFY(!node.execute()); // 重连不能让旧缓存复活
    reconnected->write("value=45");
    reconnected->flush();
    QTRY_COMPARE(node.getParam(QStringLiteral("lastData")).toString(), QStringLiteral("45"));
    QVERIFY(node.execute());
}

void ReliabilityRegressionTest::receiveConfigurationRoundTrip()
{
    ReceiveDataNode node;
    node.init();
    QCOMPARE(node.getParam(QStringLiteral("maxDataAgeMs")).toInt(), 5000);
    QVERIFY(!node.getParam(QStringLiteral("requireNewData")).toBool());
    std::unique_ptr<QWidget> panel(node.createParamPanel());
    auto *age = panel->findChild<QSpinBox *>(QStringLiteral("maxDataAgeMs"));
    auto *fresh = panel->findChild<QCheckBox *>(QStringLiteral("requireNewData"));
    QVERIFY(age && fresh);
    age->setValue(777);
    fresh->setChecked(true);
    QCOMPARE(node.getParam(QStringLiteral("maxDataAgeMs")).toInt(), 777);
    QVERIFY(node.getParam(QStringLiteral("requireNewData")).toBool());
    ReceiveDataNode copy;
    copy.init();
    copy.fromJson(node.toJson());
    QCOMPARE(copy.getParam(QStringLiteral("maxDataAgeMs")).toInt(), 777);
    QVERIFY(copy.getParam(QStringLiteral("requireNewData")).toBool());
    node.setParam(QStringLiteral("maxDataAgeMs"), 1000);
    node.setParam(QStringLiteral("requireNewData"), false);
    node.updateParamPanel(panel.get());
    QCOMPARE(age->value(), 1000);
    QVERIFY(!fresh->isChecked());
    node.setParam(QStringLiteral("maxDataAgeMs"), -1);
    QCOMPARE(node.getParam(QStringLiteral("maxDataAgeMs")).toInt(), 0);
    node.setParam(QStringLiteral("maxDataAgeMs"), 86400001);
    QCOMPARE(node.getParam(QStringLiteral("maxDataAgeMs")).toInt(), 86400000);
    node.setParam(QStringLiteral("maxDataAgeMs"), QStringLiteral("invalid"));
    QCOMPARE(node.getParam(QStringLiteral("maxDataAgeMs")).toInt(), 5000);
}

void ReliabilityRegressionTest::closedCameraDoesNotCommitRequestedParams()
{
    auto *cm = GlobalCameraManager::instance();
    const QString camera = QStringLiteral("Camera1");
    const CameraParams before = cm->getCamera(camera).params;
    CameraParams requested = before;
    requested.exposureTime += 100;
    requested.gain += 1;
    QVERIFY(!cm->setCameraParams(camera, requested));
    QVERIFY(!cm->setCameraParams(camera, 123, 2, 15, QStringLiteral("Mono8")));
    const auto after = cm->getCamera(camera).params;
    QCOMPARE(after.exposureTime, before.exposureTime);
    QCOMPARE(after.gain, before.gain);
    QCOMPARE(after.frameRate, before.frameRate);
    QCOMPARE(after.pixelFormat, before.pixelFormat);
}

void ReliabilityRegressionTest::reportingAndSdkWiringGuards()
{
    QFile main(QStringLiteral(SRC_DIR "/src/MainWindow.cpp"));
    QVERIFY(main.open(QIODevice::ReadOnly));
    const auto mainSource = main.readAll();
    QVERIFY(mainSource.contains("setRoundOutputPorts("));
    // OP-022：端口是生产唯一入队点；MainWindow 不得再同时装 handler（双入队）。
    QVERIFY(!mainSource.contains("setRoundReportHandler("));
    // 机器键仍从同一份冻结 RoundResult 生成，postEnabledSendEvents 仍是唯一入队点。
    QFile outputPort(QStringLiteral(SRC_DIR "/src/CommunicationRoundOutputPort.cpp"));
    QVERIFY(outputPort.open(QIODevice::ReadOnly));
    const auto outputPortSource = outputPort.readAll();
    QVERIFY(outputPortSource.contains("postEnabledSendEvents("));
    QVERIFY(outputPortSource.contains("machineValues(result)"));
    QVERIFY(mainSource.contains("renameSendEventFlow(oldName, name)"));
    QVERIFY(!mainSource.contains("m_sendEventFirePending"));
    QFile executor(QStringLiteral(SRC_DIR "/src/FlowExecutor.cpp"));
    QVERIFY(executor.open(QIODevice::ReadOnly));
    const auto executorSource = executor.readAll();
    const auto reportAt = executorSource.indexOf("accepted = reportHandler(snapshot, m_runContext)");
    const auto portAt = executorSource.indexOf(
        "dispatchRound(snapshot.roundResult, outputPorts, m_runContext)");
    const auto drainAt = executorSource.indexOf("const bool sendDrained =");
    QVERIFY(reportAt > 0 && reportAt < drainAt);
    QVERIFY(portAt > 0 && portAt < drainAt);   // 端口交付同样必须在发送结算之前
    QFile camera(QStringLiteral(SRC_DIR "/src/GlobalCameraManager.cpp"));
    QVERIFY(camera.open(QIODevice::ReadOnly));
    const auto cameraSource = camera.readAll();
    // 无真机环境的接线守卫，物理设备参数支持性仍须现场验证。
    QVERIFY(cameraSource.contains("if (stopRet != MV_OK)"));
    QVERIFY(cameraSource.contains("CameraAcquisitionRestart::apply("));
    QVERIFY(cameraSource.contains("return stopRet == MV_OK"));
    QVERIFY(cameraSource.contains("return setRet == MV_OK"));
    QVERIFY(cameraSource.contains("return startRet == MV_OK"));
    QVERIFY(cameraSource.contains("return applyCameraParams(cameraName, params, false, 0)"));
}

void ReliabilityRegressionTest::cameraRestartFailures_data()
{
    QTest::addColumn<bool>("stopOk");
    QTest::addColumn<bool>("changeOk");
    QTest::addColumn<bool>("startOk");
    for (int bits = 0; bits < 8; ++bits)
        QTest::newRow(qPrintable(QString::number(bits))) << bool(bits & 1) << bool(bits & 2) << bool(bits & 4);
}

void ReliabilityRegressionTest::cameraRestartFailures()
{
    QFETCH(bool, stopOk);
    QFETCH(bool, changeOk);
    QFETCH(bool, startOk);
    QString calls;
    const bool result = CameraAcquisitionRestart::apply(
        [&] { calls += QLatin1Char('S'); return stopOk; },
        [&] { calls += QLatin1Char('C'); return changeOk; },
        [&] { calls += QLatin1Char('R'); return startOk; });
    QCOMPARE(result, stopOk && changeOk && startOk);
    QCOMPARE(calls, stopOk ? QStringLiteral("SCR") : QStringLiteral("S"));
}

void ReliabilityRegressionTest::automaticReportFailureAffectsSameRound_data()
{
    QTest::addColumn<bool>("asyncFailure");
    QTest::newRow("missing-device") << false;
    QTest::newRow("async-invalid-udp-target") << true;
}

void ReliabilityRegressionTest::automaticReportFailureAffectsSameRound()
{
    QFETCH(bool, asyncFailure);
    auto *cm = CommunicationManager::instance();
    const QString device = QStringLiteral("AUTO_REPORT_UDP");
    const QString flowName = asyncFailure ? QStringLiteral("AUTO_ASYNC") : QStringLiteral("AUTO_IMMEDIATE");
    QUdpSocket sink;
    QVERIFY(sink.bind(QHostAddress::LocalHost, 0));
    QVERIFY(cm->addDevice(device, QStringLiteral("UDP"), QJsonObject{
        {QStringLiteral("localPort"), 0}, {QStringLiteral("bindAddress"), QStringLiteral("127.0.0.1")},
        {QStringLiteral("remoteIp"), QStringLiteral("127.0.0.1")},
        {QStringLiteral("remotePort"), asyncFailure ? 99999 : int(sink.localPort())}}));
    DeviceCleanup cleanup{cm, device};
    QVERIFY(cm->openDevice(device));
    auto *event = new TextDirectSendEvent(QStringLiteral("AUTO_REPORT_EVENT"), device, cm);
    event->setFlowName(flowName);
    event->setTemplate(QStringLiteral("{flow.name}:{round.sequence}:{7.result}:{round.algorithmPassed}"));
    QVERIFY(cm->addSendEvent(event));
    if (!asyncFailure) event->setDeviceName(QStringLiteral("NO_SUCH_DEVICE"));
    FlowScene scene;
    auto *node = addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowName(flowName);
    ex->setFlowScene(&scene);
    installRoundReporting(ex, cm);
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    const int globalBefore = CommunicationNodeBase::sendWriteFailureCount();
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QTRY_VERIFY_WITH_TIMEOUT(!ex->isRunning(), 5000);
    QVERIFY(ex->wait(1000));
    QTRY_COMPARE(rounds.size(), 1);
    auto failed = qvariant_cast<FlowRoundSnapshot>(rounds[0][0]);
    QVERIFY(!failed.passed && !failed.aborted);
    QVERIFY(failed.payload.value(QStringLiteral("round.algorithmPassed")).toBool());
    auto ctx = node->ownerContext();
    QVERIFY(ctx);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(ctx.get()), 1);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(), globalBefore);
    QCOMPARE(CommunicationNodeBase::pendingSendCount(ctx.get()), 0);
    QCOMPARE(ex->runtimeStats().failedRounds, quint64(1));

    // 修复设备后下一轮恢复 OK，不得重复消费上一轮失败，也不能全局串桶。
    event->setDeviceName(device);
    cm->deviceNode(device)->setParam(QStringLiteral("remotePort"), int(sink.localPort()));
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QTRY_VERIFY_WITH_TIMEOUT(!ex->isRunning(), 5000);
    QVERIFY(ex->wait(1000));
    QTRY_COMPARE(rounds.size(), 2);
    QVERIFY(qvariant_cast<FlowRoundSnapshot>(rounds[1][0]).passed);
    QCOMPARE(ex->runtimeStats().failedRounds, quint64(1));
    QTRY_VERIFY(sink.hasPendingDatagrams());
    QByteArray bytes(int(sink.pendingDatagramSize()), '\0');
    QCOMPARE(sink.readDatagram(bytes.data(), bytes.size()), qint64(bytes.size()));
    QCOMPARE(bytes, flowName.toUtf8() + QByteArray(":2:2:true\n"));
    int goodRows = 0, badRows = 0;
    for (const auto &row : AppDatabase::instance()->queryResults(
             QDateTime::currentDateTime().addSecs(-60), QDateTime::currentDateTime().addSecs(5), 100, flowName)) {
        if (row.nodeName == kRoundSummaryNodeName) {
            if (row.passed) ++goodRows; else ++badRows;
        }
    }
    QCOMPARE(goodRows, 1);
    QCOMPARE(badRows, 1);

    // 真实 SQLite 端到端：两轮各自的节点记录与汇总必须能用完整轮次身份取回，
    // 不能只在内存 CaptureSink 里看到 runId。limit=0 避免节点数增长截断断言。
    for (int roundIndex = 0; roundIndex < rounds.size(); ++roundIndex) {
        const auto snapshot = qvariant_cast<FlowRoundSnapshot>(rounds.at(roundIndex).at(0));
        const QList<InspectionRecord> roundRows = AppDatabase::instance()->queryRoundResults(
            snapshot.roundResult.runId, snapshot.roundResult.roundId, 0);
        QVERIFY(roundRows.size() >= 2);
        QCOMPARE(roundRows.last().nodeName, kRoundSummaryNodeName);
        for (const InspectionRecord &row : roundRows) {
            QCOMPARE(row.runId, snapshot.roundResult.runId);
            QCOMPARE(row.roundId, snapshot.roundResult.roundId);
            QCOMPARE(row.flowName, flowName);
        }
    }
    CommunicationNodeBase::resetSendWriteFailureCount(ctx.get());
}

void ReliabilityRegressionTest::automaticReportsKeepFlowBindings()
{
    auto *cm = CommunicationManager::instance();
    QUdpSocket sink;
    QVERIFY(sink.bind(QHostAddress::LocalHost, 0));
    const QString device = QStringLiteral("BOUND_REPORT_UDP");
    QVERIFY(cm->addDevice(device, QStringLiteral("UDP"), QJsonObject{
        {QStringLiteral("localPort"), 0}, {QStringLiteral("bindAddress"), QStringLiteral("127.0.0.1")},
        {QStringLiteral("remoteIp"), QStringLiteral("127.0.0.1")}, {QStringLiteral("remotePort"), int(sink.localPort())}}));
    DeviceCleanup cleanup{cm, device};
    QVERIFY(cm->openDevice(device));
    auto addEvent = [&](const QString &id, const QString &binding, const QString &prefix) {
        auto *event = new TextDirectSendEvent(id, device, cm);
        event->setFlowName(binding);
        event->setTemplate(prefix + QStringLiteral(":{flow.name}:{round.sequence}:{7.result}"));
        return cm->addSendEvent(event);
    };
    QVERIFY(addEvent(QStringLiteral("BOUND_A"), QStringLiteral("A"), QStringLiteral("onlyA")));
    QVERIFY(addEvent(QStringLiteral("BOUND_B"), QStringLiteral("B"), QStringLiteral("onlyB")));
    QVERIFY(addEvent(QStringLiteral("BOUND_ALL"), QString(), QStringLiteral("all")));
    FlowScene a, b;
    addCounter(a, 7, 100);
    addCounter(b, 7, 200);
    auto ta = FlowExecutorToken::create(new FlowExecutor());
    auto tb = FlowExecutorToken::create(new FlowExecutor());
    auto setup = [cm](FlowExecutor *ex, FlowScene *scene, const QString &name) {
        ex->setFlowScene(scene);
        ex->setFlowName(name);
        ex->setFlowMode(FlowMode::Continuous);
        installRoundReporting(ex, cm);
        QObject::connect(ex, &FlowExecutor::roundFinished, ex, [ex](const FlowRoundSnapshot &s) {
            if (s.sequence == 3) ex->stopExecution();
        }, Qt::DirectConnection);
    };
    setup(ta->executor(), &a, QStringLiteral("A"));
    setup(tb->executor(), &b, QStringLiteral("B"));
    ta->executor()->startExecution();
    tb->executor()->startExecution();
    QTRY_VERIFY_WITH_TIMEOUT(!ta->executor()->isRunning() && !tb->executor()->isRunning(), 10000);
    QVERIFY(ta->executor()->wait(1000));
    QVERIFY(tb->executor()->wait(1000));
    QStringList packets;
    auto collect = [&] {
        while (sink.hasPendingDatagrams()) {
            QByteArray bytes(int(sink.pendingDatagramSize()), '\0');
            sink.readDatagram(bytes.data(), bytes.size());
            packets.append(QString::fromUtf8(bytes));
        }
        return packets.size();
    };
    QTRY_COMPARE(collect(), 12);
    for (int round = 1; round <= 3; ++round) {
        QCOMPARE(packets.count(QStringLiteral("onlyA:A:%1:%2\n").arg(round).arg(100 + round)), 1);
        QCOMPARE(packets.count(QStringLiteral("onlyB:B:%1:%2\n").arg(round).arg(200 + round)), 1);
        QCOMPARE(packets.count(QStringLiteral("all:A:%1:%2\n").arg(round).arg(100 + round)), 1);
        QCOMPARE(packets.count(QStringLiteral("all:B:%1:%2\n").arg(round).arg(200 + round)), 1);
    }
    QCOMPARE(ta->executor()->runtimeStats().failedRounds, quint64(0));
    QCOMPARE(tb->executor()->runtimeStats().failedRounds, quint64(0));
}

void ReliabilityRegressionTest::abortedRoundDoesNotInvokeReporter()
{
    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    std::atomic<int> reports{0};
    ex->setRoundReportHandler([&](const FlowRoundSnapshot &, const std::shared_ptr<FlowRunContext> &) {
        ++reports;
        return true;
    });
    connect(ex, &FlowExecutor::nodeExecutionStarted, ex, [ex](NodeBase *) { ex->stopExecution(); }, Qt::DirectConnection);
    ex->startExecution();
    QVERIFY(ex->wait(5000));
    QCOMPARE(reports.load(), 0);
}

void ReliabilityRegressionTest::roundOutputPortRejectionIsNg()
{
    // OP-022：生产端口是唯一副作用入口；拒绝只影响最终 passed，不改写算法判定。
    class RejectPort final : public vfp::domain::IRoundOutputPort {
    public:
        vfp::domain::RoundDelivery deliver(const vfp::domain::RoundResult &result,
                                           const std::shared_ptr<FlowRunContext> &) override
        {
            vfp::domain::RoundDelivery delivery;
            delivery.accepted = false;
            delivery.diagnostic = QStringLiteral("port rejected");
            delivery.runId = result.runId;
            delivery.roundId = result.roundId;
            return delivery;
        }
    };
    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setFlowMode(FlowMode::SoftwareTrigger);
    ex->setStatsLogIntervalMs(0);
    ex->setRoundOutputPorts({std::make_shared<RejectPort>()});
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(ex->wait(5000));
    QTRY_COMPARE(rounds.size(), 1);
    const FlowRoundSnapshot snapshot = qvariant_cast<FlowRoundSnapshot>(rounds[0][0]);
    QVERIFY(!snapshot.passed);                 // 端口未交付：最终轮次 NG
    QVERIFY(snapshot.algorithmPassed);         // 纯算法结果仍为 OK
    QCOMPARE(ex->runtimeStats().failedRounds, quint64(1));
    ex->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::reportHandlerRejectionIsNg()
{
    FlowScene scene;
    addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowScene(&scene);
    ex->setRoundReportHandler([](const FlowRoundSnapshot &, const std::shared_ptr<FlowRunContext> &) { return false; });
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    ex->startExecution();
    QVERIFY(ex->wait(5000));
    QTRY_COMPARE(rounds.size(), 1);
    const FlowRoundSnapshot snapshot = qvariant_cast<FlowRoundSnapshot>(rounds[0][0]);
    QVERIFY(!snapshot.passed);                 // 上报未入队：最终轮次 NG
    QVERIFY(snapshot.algorithmPassed);         // 但纯算法结果仍为 OK（OP-022 分离口径）
    QCOMPARE(ex->runtimeStats().failedRounds, quint64(1));
}

void ReliabilityRegressionTest::sendQueueHasBoundedCapacity()
{
    auto a = std::make_shared<FlowRunContext>();
    auto b = std::make_shared<FlowRunContext>();
    SendProbeNode node;
    for (int i = 0; i < CommunicationNodeBase::kMaxPendingSendsPerFlow; ++i)
        QVERIFY(node.requestSend("x", a));
    QVERIFY(!node.requestSend("overflow", a));
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(a.get()), 1);
    QCOMPARE(CommunicationNodeBase::pendingSendCount(a.get()), CommunicationNodeBase::kMaxPendingSendsPerFlow);
    QVERIFY(node.requestSend("other flow", b));
    QTRY_COMPARE(CommunicationNodeBase::pendingSendCount(a.get()), 0);
    QTRY_COMPARE(CommunicationNodeBase::pendingSendCount(b.get()), 0);
    QCOMPARE(node.writes, CommunicationNodeBase::kMaxPendingSendsPerFlow + 1);
    QVERIFY(node.requestSend("capacity recovered", a));
    QTRY_COMPARE(CommunicationNodeBase::pendingSendCount(a.get()), 0);
    CommunicationNodeBase::resetSendWriteFailureCount(a.get());
}

void ReliabilityRegressionTest::sendFailureIsAttributedToFrozenRound()
{
    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    CommunicationNodeBase::resetRoundSendWriteFailures(key);

    vfp::domain::SendToken first;
    first.flow = key;
    first.runId = QStringLiteral("run-A");
    first.roundId = 1;

    SendProbeNode node;
    node.failWrites = true;
    QVERIFY(node.requestSend("first", ctx, first));
    QTRY_COMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, first.runId, 1), 1);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, first.runId, 2), 0);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 0);

    // 模拟 GUI 延迟执行时上下文已切到第二轮：失败仍归请求入队时冻结的第一轮。
    ctx->setRoundIdentity(QStringLiteral("run-A"), 2);
    QVERIFY(node.requestSend("second", ctx, first));
    QTRY_COMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, first.runId, 1), 2);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, first.runId, 2), 0);

    // 无身份请求只进流程总桶，不能伪造到当前轮。
    ctx->setRoundIdentity(QString(), 0);
    QVERIFY(node.requestSend("local", ctx));
    QTRY_COMPARE(CommunicationNodeBase::pendingSendCount(key), 0);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, first.runId, 1), 2);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(key), 3);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 1);

    // 上报预留在入队时冻结第二轮；即使上下文随后进入第三轮，未完成析构也不能记错轮。
    ctx->setRoundIdentity(QStringLiteral("run-A"), 2);
    auto reservation = CommunicationNodeBase::reserveSend(ctx);
    QVERIFY(reservation);
    ctx->setRoundIdentity(QStringLiteral("run-A"), 3);
    reservation.reset();
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, first.runId, 2), 1);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, first.runId, 3), 0);

    CommunicationNodeBase::resetSendWriteFailureCount(key);
    CommunicationNodeBase::resetRoundSendWriteFailures(key);
}

void ReliabilityRegressionTest::staleRoundSendFailureDoesNotFailNextRound()
{
    FlowScene scene;
    addCounter(scene, 9);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    FlowExecutor *executor = token->executor();
    executor->setFlowScene(&scene);
    executor->setFlowName(QStringLiteral("round-send-attribution"));
    executor->setFlowMode(FlowMode::SoftwareTrigger);
    executor->setStatsLogIntervalMs(0);

    QString firstRunId;
    quint64 firstRoundId = 0;
    QString activeInjectionRunId;
    quint64 activeInjectionRoundId = 0;
    int observedRoundIndex = 0;
    const void *contextKey = nullptr;
    QObject::connect(executor, &FlowExecutor::nodeExecuted, executor,
                     [&](NodeBase *, bool, quint64) {
        const auto identity = executor->currentRoundIdentity();
        if (identity.runId.isEmpty() || identity.roundId == 0)
            return;
        const auto context = FlowExecutor::currentContext();
        contextKey = context.get();
        if (activeInjectionRoundId != identity.roundId
            || activeInjectionRunId != identity.runId) {
            activeInjectionRunId = identity.runId;
            activeInjectionRoundId = identity.roundId;
            ++observedRoundIndex;
            if (firstRunId.isEmpty()) {
                firstRunId = identity.runId;
                firstRoundId = identity.roundId;
            } else {
                if (observedRoundIndex == 2) {
                    // 第二轮执行途中才收到第一轮的异步写失败：不得计入第二轮总桶差值。
                    vfp::domain::SendToken oldFailure;
                    oldFailure.flow = contextKey;
                    oldFailure.runId = firstRunId;
                    oldFailure.roundId = firstRoundId;
                    CommunicationNodeBase::recordSendFailure(oldFailure);
                    return;
                }
                vfp::domain::SendToken current;
                current.flow = contextKey;
                current.runId = identity.runId;
                current.roundId = identity.roundId;
                CommunicationNodeBase::recordSendFailure(current);
            }
        }
    }, Qt::DirectConnection);

    QSignalSpy rounds(executor, &FlowExecutor::roundFinished);
    QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(executor->wait(10000));
    QTRY_COMPARE(rounds.count(), 1);
    auto first = qvariant_cast<FlowRoundSnapshot>(rounds.at(0).at(0));
    QVERIFY(first.algorithmPassed);
    QVERIFY(first.passed);   // 失败在第一轮结束后才迟到，不能改写已冻结的首轮快照
    QCOMPARE(first.roundResult.runId, firstRunId);
    QCOMPARE(first.roundResult.roundId, firstRoundId);

    // 模拟第一轮请求在轮末 baseline 推进后才异步失败：身份仍属于第一轮。
    vfp::domain::SendToken lateFirst;
    lateFirst.flow = contextKey;
    lateFirst.runId = firstRunId;
    lateFirst.roundId = firstRoundId;
    CommunicationNodeBase::recordSendFailure(lateFirst);

    QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(executor->wait(10000));
    QTRY_COMPARE(rounds.count(), 2);
    auto second = qvariant_cast<FlowRoundSnapshot>(rounds.at(1).at(0));
    QVERIFY(second.algorithmPassed);
    QVERIFY2(second.passed, "第一轮迟到失败不得在第二轮总桶差值中重复记账");
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                 contextKey, firstRunId, firstRoundId), 1);

    // 第三轮注入本轮自身失败，必须仍判 NG，不能因改为按轮归属而漏报。
    QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(executor->wait(10000));
    QTRY_COMPARE(rounds.count(), 3);
    auto third = qvariant_cast<FlowRoundSnapshot>(rounds.at(2).at(0));
    QVERIFY(third.algorithmPassed);
    QVERIFY(!third.passed);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(
                 contextKey, third.roundResult.runId, third.roundResult.roundId), 1);

    CommunicationNodeBase::resetRoundSendWriteFailures(contextKey);
    CommunicationNodeBase::resetSendWriteFailureCount(contextKey);
    executor->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::sendDestructionAttributesDroppedRequestsToFrozenRound()
{
    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    {
        SendProbeNode node;
        vfp::domain::SendToken first{key, QStringLiteral("destroy-run"), 41};
        vfp::domain::SendToken second{key, QStringLiteral("destroy-run"), 42};
        QVERIFY(node.requestSend("first", ctx, first));
        QVERIFY(node.requestSend("second", ctx, second));
        // 不处理队列事件：节点析构时两笔请求随排队事件丢弃，必须保留各自轮次身份。
    }
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, QStringLiteral("destroy-run"), 41), 1);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, QStringLiteral("destroy-run"), 42), 1);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountWithoutRoundIdentity(key), 0);
    QCOMPARE(CommunicationNodeBase::pendingSendCount(key), 0);
    {
        SendProbeNode completedNode;
        vfp::domain::SendToken completed{key, QStringLiteral("destroy-run"), 43};
        QVERIFY(completedNode.requestSend("completed", ctx, completed));
        QTRY_COMPARE(CommunicationNodeBase::pendingSendCount(key), 0);
    }
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, QStringLiteral("destroy-run"), 43), 0);
    CommunicationNodeBase::resetSendWriteFailureCount(key);
}

void ReliabilityRegressionTest::queuedSendIsNotReplayedAfterConnectionReconnect()
{
    class ControlledConnectionNode final : public CommunicationNodeBase {
    public:
        bool openConnection() override { return true; }
        void closeConnection() override {}
        bool isConnected() const override { return true; }
        int writes = 0;
    protected:
        void onSendRequested(const QByteArray &) override { ++writes; }
    };

    auto ctx = std::make_shared<FlowRunContext>();
    const void *key = ctx.get();
    const QString runId = QStringLiteral("reconnect-run");
    const quint64 roundId = 71;
    const quint64 secondRoundId = 72;
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    ControlledConnectionNode node;

    vfp::domain::SendToken token{key, runId, roundId};
    QVERIFY(node.requestSend("stale-action", ctx, token));
    vfp::domain::SendToken secondToken{key, runId, secondRoundId};
    QVERIFY(node.requestSend("stale-action-2", ctx, secondToken));
    QCOMPARE(CommunicationNodeBase::pendingSendCount(key), 2);
    // 模拟排队期间真实链路断开并完成重连。旧请求尚未写入，不能在新连接上自动重放。
    emit node.connectionClosed();
    emit node.connectionOpened();

    QTRY_COMPARE(CommunicationNodeBase::pendingSendCount(key), 0);
    QCOMPARE(node.writes, 0);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, runId, roundId), 1);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCountForRound(key, runId, secondRoundId), 1);

    // 新连接建立后的新请求仍应正常发送，不能因旧请求被丢弃而永久禁用队列。
    QVERIFY(node.requestSend("fresh-action", ctx));
    QTRY_COMPARE(node.writes, 1);
    QCOMPARE(CommunicationNodeBase::pendingSendCount(key), 0);
    CommunicationNodeBase::resetSendWriteFailureCount(key);
}

void ReliabilityRegressionTest::sendQueueByteBudgetIsReleasedOnDestruction()
{
    auto ctx = std::make_shared<FlowRunContext>();
    const QByteArray payload(CommunicationNodeBase::kMaxSendBytes, 'x');
    const int capacity = int(CommunicationNodeBase::kMaxPendingSendBytes / payload.size());
    for (int pass = 0; pass < 2; ++pass) {
        SendProbeNode node;
        for (int i = 0; i < capacity; ++i) QVERIFY(node.requestSend(payload, ctx));
        QVERIFY(!node.requestSend("byte overflow", ctx));
        QCOMPARE(CommunicationNodeBase::pendingSendCount(ctx.get()), capacity);
        // 不执行 queued slots；析构必须回收整笔字节预算与上下文，丢弃计失败。
    }
    QCOMPARE(CommunicationNodeBase::pendingSendCount(ctx.get()), 0);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(ctx.get()), 2 * (capacity + 1));
    SendProbeNode node;
    QVERIFY(!node.requestSend(QByteArray(CommunicationNodeBase::kMaxSendBytes + 1, 'x'), ctx));
    QCOMPARE(CommunicationNodeBase::pendingSendCount(ctx.get()), 0);
    CommunicationNodeBase::resetSendWriteFailureCount(ctx.get());
}

void ReliabilityRegressionTest::sendQueueGlobalLimit()
{
    SendProbeNode node;
    QList<std::shared_ptr<FlowRunContext>> contexts;
    const int flows = CommunicationNodeBase::kMaxPendingSends / CommunicationNodeBase::kMaxPendingSendsPerFlow;
    for (int i = 0; i <= flows; ++i) contexts.append(std::make_shared<FlowRunContext>());
    for (int i = 0; i < CommunicationNodeBase::kMaxPendingSends; ++i)
        QVERIFY(node.requestSend("x", contexts[i / CommunicationNodeBase::kMaxPendingSendsPerFlow]));
    QVERIFY(!node.requestSend("global overflow", contexts.last()));
    QCOMPARE(CommunicationNodeBase::pendingSendCount(contexts.last().get()), 0);
    QTRY_COMPARE(node.writes, CommunicationNodeBase::kMaxPendingSends);
    for (auto ctx : contexts) {
        QCOMPARE(CommunicationNodeBase::pendingSendCount(ctx.get()), 0);
        CommunicationNodeBase::resetSendWriteFailureCount(ctx.get());
    }
}

void ReliabilityRegressionTest::sendQueueConcurrentProducers()
{
    SendProbeNode node;
    auto ctx = std::make_shared<FlowRunContext>();
    std::atomic<int> accepted{0};
    auto produce = [&] {
        for (int i = 0; i < CommunicationNodeBase::kMaxPendingSendsPerFlow; ++i)
            if (node.requestSend("x", ctx)) ++accepted;
    };
    std::thread a(produce), b(produce), c(produce), d(produce);
    a.join(); b.join(); c.join(); d.join();
    QCOMPARE(accepted.load(), CommunicationNodeBase::kMaxPendingSendsPerFlow);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(ctx.get()), 3 * CommunicationNodeBase::kMaxPendingSendsPerFlow);
    QTRY_COMPARE(CommunicationNodeBase::pendingSendCount(ctx.get()), 0);
    QCOMPARE(node.writes, accepted.load());
    CommunicationNodeBase::resetSendWriteFailureCount(ctx.get());
}

void ReliabilityRegressionTest::sendReservationKeepsContextAndCountsPending()
{
    auto ctx = std::make_shared<FlowRunContext>();
    std::weak_ptr<FlowRunContext> weak = ctx;
    const void *key = ctx.get();
    auto guard = CommunicationNodeBase::reserveSend(ctx);
    QVERIFY(guard);
    ctx.reset();
    QVERIFY(!weak.expired());
    QCOMPARE(CommunicationNodeBase::pendingSendCount(key), 1);
    QVERIFY(!CommunicationNodeBase::waitSendDrain(key, 0));
    guard->complete();
    guard.reset();
    QVERIFY(weak.expired());
    QCOMPARE(CommunicationNodeBase::pendingSendCount(key), 0);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(key), 0);
    // 回调被取消：释放 pending 的同时计一次失败，不能误记本轮成功。
    ctx = std::make_shared<FlowRunContext>();
    key = ctx.get();
    CommunicationNodeBase::resetSendWriteFailureCount(key);
    guard = CommunicationNodeBase::reserveSend(ctx);
    guard.reset();
    QCOMPARE(CommunicationNodeBase::pendingSendCount(key), 0);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(key), 1);
    CommunicationNodeBase::resetSendWriteFailureCount(key);
}

void ReliabilityRegressionTest::nullSendKeyDoesNotFallBackToOtherFlow()
{
    auto other = std::make_shared<FlowRunContext>();
    SendProbeNode node;
    node.failWrites = true;
    const int before = CommunicationNodeBase::sendWriteFailureCount();
    QVERIFY(node.requestSend("no flow", {}));
    node.setSendFlowContext(other);
    QTRY_COMPARE(CommunicationNodeBase::pendingSendCount(), 0);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(), before + 1);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(other.get()), 0);
}

void ReliabilityRegressionTest::sendExceptionsReleasePending()
{
    auto ctx = std::make_shared<FlowRunContext>();
    SendProbeNode node;
    node.throwWrites = true;
    QVERIFY(node.requestSend("throw", ctx));
    QTRY_COMPARE(CommunicationNodeBase::pendingSendCount(ctx.get()), 0);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(ctx.get()), 1);
    CommunicationNodeBase::resetSendWriteFailureCount(ctx.get());
}

void ReliabilityRegressionTest::sendBindingRoundTripAndEditor()
{
    auto *cm = CommunicationManager::instance();
    auto *event = new TextDirectSendEvent(QStringLiteral("BINDING_EDIT"), QStringLiteral("UNUSED"), cm);
    event->setFlowName(QStringLiteral("not yet registered"));
    QVERIFY(cm->addSendEvent(event));
    TextDirectSendEvent copy{QString(), QString()};
    copy.fromJson(event->toJson());
    QCOMPARE(copy.flowName(), event->flowName());
    auto legacy = event->toJson();
    legacy.remove(QStringLiteral("flowName"));
    copy.fromJson(legacy);
    QVERIFY(copy.flowName().isEmpty());
    {
        SendEventEditDialog dialog(event);
        auto *combo = dialog.findChild<QComboBox *>(QStringLiteral("sendEventFlow"));
        QVERIFY(combo);
        QCOMPARE(combo->currentData().toString(), event->flowName());
        QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
        QCOMPARE(event->flowName(), QStringLiteral("not yet registered"));
    }
    cm->renameSendEventFlow(QStringLiteral("not yet registered"), QStringLiteral("renamed"));
    QCOMPARE(event->flowName(), QStringLiteral("renamed"));
    CommunicationManagerDialog managerDialog;
    auto *table = managerDialog.findChild<QTableWidget *>(QStringLiteral("sendEventTable"));
    QVERIFY(table);
    QCOMPARE(table->columnCount(), 5);
    bool displayed = false;
    for (int row = 0; row < table->rowCount(); ++row) {
        if (table->item(row, 0)->text() == event->eventId()) {
            QCOMPARE(table->item(row, 4)->text(), QStringLiteral("renamed"));
            displayed = true;
        }
    }
    QVERIFY(displayed);
    QVERIFY(cm->removeSendEvent(event->eventId()));
}

void ReliabilityRegressionTest::invalidBytePackDoesNotAllocateOrSend()
{
    BytePackSendEvent event(QStringLiteral("invalid pack"), QStringLiteral("unused"));
    BytePackField field;
    field.absoluteOffset = true;
    field.offset = (std::numeric_limits<int>::max)();
    field.length = 2;
    event.addField(field);
    QVERIFY(event.packData(42).isEmpty());
    auto ctx = std::make_shared<FlowRunContext>();
    QVERIFY(!event.send(42, ctx));
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(ctx.get()), 1);
    event.clearFields();
    field.offset = 0;
    field.length = (std::numeric_limits<int>::max)();
    event.addField(field);
    QVERIFY(event.packData(42).isEmpty());
    event.clearFields();
    field.offset = 0;
    field.length = 2;
    field.dataType = QStringLiteral("unsupported");
    event.addField(field);
    QVERIFY(event.packData(42).isEmpty());
    CommunicationNodeBase::resetSendWriteFailureCount(ctx.get());
}

void ReliabilityRegressionTest::bytePackNumericTypes_data()
{
    QTest::addColumn<QString>("type");
    QTest::addColumn<QVariant>("value");
    QTest::addColumn<int>("width");
    QTest::addColumn<QByteArray>("expected");
    QTest::newRow("float32") << QStringLiteral("float") << QVariant(42.5) << 4 << QByteArray::fromHex("00002a42");
    QTest::newRow("float32-natural") << QStringLiteral("float") << QVariant(42.5) << 0 << QByteArray::fromHex("00002a42");
    QTest::newRow("uint32-natural") << QStringLiteral("uint32") << QVariant(quint32(0xf1234567)) << 0 << QByteArray::fromHex("674523f1");
    QTest::newRow("uint32") << QStringLiteral("uint32") << QVariant(quint32(0xf1234567)) << 4 << QByteArray::fromHex("674523f1");
    QTest::newRow("uint16") << QStringLiteral("uint16") << QVariant(65535u) << 2 << QByteArray::fromHex("ffff");
    QTest::newRow("int16") << QStringLiteral("int16") << QVariant(-2) << 2 << QByteArray::fromHex("feff");
    QTest::newRow("int32") << QStringLiteral("int32") << QVariant(-2) << 4 << QByteArray::fromHex("feffffff");
}

void ReliabilityRegressionTest::bytePackNumericTypes()
{
    QFETCH(QString, type);
    QFETCH(QVariant, value);
    QFETCH(int, width);
    QFETCH(QByteArray, expected);
    BytePackSendEvent event(QStringLiteral("numeric pack"), QStringLiteral("unused"));
    BytePackField field;
    field.dataType = type;
    field.length = width;
    field.fixedValue = value;
    event.addField(field);
    QCOMPARE(event.packData({}), expected);
    SendEventEditDialog dialog(&event);
    QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
    QCOMPARE(event.packData({}), expected); // UI 编辑不能把 uint32 大值截成 0
    BytePackSendEvent copy(QStringLiteral("copy"), QStringLiteral("unused"));
    copy.fromJson(event.toJson());
    QCOMPARE(copy.packData({}), expected);
}

void ReliabilityRegressionTest::bytePackIntegerRanges_data()
{
    QTest::addColumn<QString>("type");
    QTest::addColumn<QVariant>("value");
    QTest::addColumn<QByteArray>("expected");
    const auto add = [](const char *name, const char *type, const QVariant &value, const char *hex) {
        QTest::newRow(name) << QString::fromLatin1(type) << value << QByteArray::fromHex(hex);
    };
    add("byte-min", "byte", 0, "00");
    add("byte-max", "byte", 255, "ff");
    add("byte-negative", "byte", -1, "");
    add("byte-overflow", "byte", 256, "");
    add("int16-min", "int16", -32768, "0080");
    add("int16-max", "int16", 32767, "ff7f");
    add("int16-underflow", "int16", -32769, "");
    add("int16-overflow", "int16", 32768, "");
    add("uint16-min", "uint16", 0, "0000");
    add("uint16-max", "uint16", 65535, "ffff");
    add("uint16-negative", "uint16", -1, "");
    add("uint16-overflow", "uint16", 65536, "");
    add("int32-min", "int32", QVariant::fromValue(qint64(-2147483647) - 1), "00000080");
    add("int32-max", "int32", 2147483647, "ffffff7f");
    add("int32-underflow", "int32", QVariant::fromValue(qint64(-2147483647) - 2), "");
    add("int32-overflow", "int32", QVariant::fromValue(qint64(2147483648)), "");
    add("uint32-min", "uint32", 0, "00000000");
    add("uint32-max", "uint32", QVariant::fromValue(quint64(4294967295)), "ffffffff");
    add("uint32-negative", "uint32", -1, "");
    add("uint32-overflow", "uint32", QVariant::fromValue(quint64(4294967296)), "");
    add("uint16-string-max", "uint16", QStringLiteral("65535"), "ffff");
    add("uint16-string-overflow", "uint16", QStringLiteral("65536"), "");
    add("uint16-string-negative", "uint16", QStringLiteral("-1"), "");
    add("int16-double-overflow", "int16", 32768.0, "");
    add("uint16-double-negative", "uint16", -0.1, "");
    add("int16-uint64-wrap", "int16", QVariant::fromValue((std::numeric_limits<quint64>::max)()), "");
    add("uint32-uint64-wrap", "uint32", QVariant::fromValue((std::numeric_limits<quint64>::max)()), "");
    add("int16-infinity", "int16", std::numeric_limits<double>::infinity(), "");
    add("uint16-nan", "uint16", std::numeric_limits<double>::quiet_NaN(), "");
}

void ReliabilityRegressionTest::bytePackIntegerRanges()
{
    QFETCH(QString, type);
    QFETCH(QVariant, value);
    QFETCH(QByteArray, expected);
    // 相同边界同时覆盖固定值、轮末变量和历史标量；出错不能发送已编码的包头。
    for (int sourceMode = 0; sourceMode < 3; ++sourceMode) {
        BytePackSendEvent event(QStringLiteral("integer range"), QStringLiteral("unused"));
        BytePackField header;
        header.dataType = QStringLiteral("byte");
        header.length = 0;
        header.fixedValue = 165;
        event.addField(header);
        BytePackField field;
        field.dataType = type;
        field.length = 0;
        QVariant source = value;
        if (sourceMode == 0) field.fixedValue = value;
        if (sourceMode == 1) {
            field.sourceKey = QStringLiteral("7.result");
            source = QVariantMap{{field.sourceKey, value}};
        }
        event.addField(field);
        const QByteArray packet = expected.isEmpty() ? QByteArray() : QByteArray::fromHex("a5") + expected;
        QCOMPARE(event.packData(source), packet);
        if (expected.isEmpty()) {
            auto ctx = std::make_shared<FlowRunContext>();
            QSignalSpy completed(&event, &SendEvent::sendCompleted);
            QVERIFY(!event.send(source, ctx));
            QCOMPARE(completed.size(), 1);
            QVERIFY(!completed[0][1].toBool());
            QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(ctx.get()), 1);
            CommunicationNodeBase::resetSendWriteFailureCount(ctx.get());
        }
    }
}

void ReliabilityRegressionTest::bytePackEditorRejectsInvalidLayoutNumbers_data()
{
    QTest::addColumn<int>("column");
    QTest::addColumn<QString>("text");
    const QStringList invalid{QString(), QStringLiteral("abc"), QStringLiteral("-1"),
        QStringLiteral("1.5"), QStringLiteral("0x10"), QStringLiteral("2147483648"),
        QString::number(CommunicationNodeBase::kMaxSendBytes + 1)};
    for (int column = 0; column < 2; ++column) {
        for (int i = 0; i < invalid.size(); ++i)
            QTest::newRow(qPrintable(QStringLiteral("column-%1-case-%2").arg(column).arg(i)))
                << column << invalid[i];
    }
}

void ReliabilityRegressionTest::bytePackEditorRejectsInvalidLayoutNumbers()
{
    QFETCH(int, column);
    QFETCH(QString, text);
    BytePackSendEvent event(QStringLiteral("invalid layout edit"), QStringLiteral("unused"));
    BytePackField field;
    field.absoluteOffset = true;
    field.offset = 2;
    field.fixedValue = 42;
    event.addField(field);
    field.offset = 6;
    event.addField(field);
    const QJsonObject original = event.toJson();
    SendEventEditDialog dialog(&event);
    auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("bytePackFields"));
    QVERIFY(table);
    table->item(0, 0)->setText(QStringLiteral("4")); // 第一行有效编辑也不能被部分提交
    table->item(1, column)->setText(text);
    int warnings = 0;
    QTimer closeWarning;
    connect(&closeWarning, &QTimer::timeout, &dialog, [&] {
        for (auto *widget : QApplication::topLevelWidgets()) {
            if (auto *box = qobject_cast<QMessageBox *>(widget)) {
                ++warnings;
                box->accept();
            }
        }
    });
    closeWarning.start(1);
    QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
    QCOMPARE(warnings, 1);
    QVERIFY(dialog.result() != QDialog::Accepted);
    QCOMPARE(event.toJson(), original);
    QVERIFY(QMetaObject::invokeMethod(&dialog, "onAddField", Qt::DirectConnection));
    QCOMPARE(warnings, 2);
    QCOMPARE(table->rowCount(), 2);
    QCOMPARE(event.toJson(), original);
}

void ReliabilityRegressionTest::bytePackEditorAllowsAutomaticWidth()
{
    BytePackSendEvent event(QStringLiteral("automatic width edit"), QStringLiteral("unused"));
    BytePackField field;
    field.absoluteOffset = true;
    field.fixedValue = 42;
    event.addField(field);
    SendEventEditDialog dialog(&event);
    auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("bytePackFields"));
    QVERIFY(table);
    table->item(0, 0)->setText(QStringLiteral(" 0 "));
    table->item(0, 1)->setText(QStringLiteral("0"));
    QVERIFY(QMetaObject::invokeMethod(&dialog, "onAddField", Qt::DirectConnection));
    QCOMPARE(table->item(1, 0)->text(), QStringLiteral("2"));
    table->item(1, 3)->setText(QStringLiteral("17"));
    QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(event.fields()[0].length, 0);
    QCOMPARE(event.packData({}), QByteArray::fromHex("2a001100"));
}

void ReliabilityRegressionTest::bytePackEditorValidatesPacketExtent_data()
{
    QTest::addColumn<QJsonArray>("layout");
    QTest::addColumn<bool>("valid");
    QTest::addColumn<bool>("uiValid");
    QTest::addColumn<int>("size");
    const int limit = int(CommunicationNodeBase::kMaxSendBytes);
    const auto field = [](int offset, int length, const char *type, bool absolute) {
        return QJsonObject{{QStringLiteral("offset"), offset}, {QStringLiteral("length"), length},
            {QStringLiteral("dataType"), QString::fromLatin1(type)}, {QStringLiteral("absoluteOffset"), absolute}};
    };
    QTest::newRow("absolute-at-limit") << QJsonArray{field(limit, 1, "byte", true)} << false << false << 0;
    QTest::newRow("absolute-crosses-limit") << QJsonArray{field(limit - 1, 2, "uint16", true)} << false << false << 0;
    QTest::newRow("absolute-auto-crosses-limit") << QJsonArray{field(limit - 1, 0, "int16", true)} << false << false << 0;
    QTest::newRow("absolute-auto-exact-limit") << QJsonArray{field(limit - 2, 0, "int16", true)} << true << true << limit;
    QTest::newRow("absolute-byte-exact-limit") << QJsonArray{field(limit - 1, 0, "byte", true)} << true << true << limit;
    QTest::newRow("sequential-crosses-limit")
        << QJsonArray{field(0, limit, "byte", false), field(0, 1, "byte", false)} << false << false << 0;
    QTest::newRow("sequential-auto-crosses-limit")
        << QJsonArray{field(0, limit - 1, "byte", false), field(0, 0, "int16", false)} << false << false << 0;
    QTest::newRow("sequential-auto-exact-limit")
        << QJsonArray{field(0, limit - 2, "byte", false), field(0, 0, "int16", false)} << true << true << limit;
    QTest::newRow("mixed-high-water-crosses-limit")
        << QJsonArray{field(limit - 4, 0, "int16", true), field(0, 1, "byte", true), field(0, 0, "uint32", false)}
        << false << false << 0;
    QTest::newRow("mixed-high-water-exact-limit")
        << QJsonArray{field(limit - 4, 0, "int16", true), field(0, 1, "byte", true), field(0, 0, "int16", false)}
        << true << true << limit;
    // VM4.4 口径：运行时仍兼容旧重叠/被忽略 offset（valid=true），新配置编辑必须拒绝（uiValid=false）。
    QTest::newRow("overlapping-absolute-not-summed")
        << QJsonArray{field(limit - 4, 4, "uint32", true), field(limit - 4, 2, "uint16", true)} << true << false << limit;
    QTest::newRow("sequential-ignores-offset") << QJsonArray{field(limit, 1, "byte", false)} << true << false << 1;
    QTest::newRow("one-byte-left-for-default-new-field")
        << QJsonArray{field(0, limit - 1, "byte", true)} << true << true << (limit - 1);
    QTest::newRow("default-new-field-exact-limit")
        << QJsonArray{field(0, limit - 2, "byte", true)} << true << true << (limit - 2);
}

void ReliabilityRegressionTest::bytePackEditorValidatesPacketExtent()
{
    QFETCH(QJsonArray, layout);
    QFETCH(bool, valid);
    QFETCH(bool, uiValid);
    QFETCH(int, size);
    BytePackSendEvent event(QStringLiteral("packet extent edit"), QStringLiteral("unused"));
    for (int i = 0; i < layout.size(); ++i) {
        BytePackField field;
        field.fixedValue = 42;
        event.addField(field);
    }
    const QJsonObject original = event.toJson();
    SendEventEditDialog dialog(&event);
    auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("bytePackFields"));
    QVERIFY(table);
    QJsonArray runtimeFields;
    for (int row = 0; row < layout.size(); ++row) {
        auto field = layout[row].toObject();
        field[QStringLiteral("fixedValue")] = 42;
        runtimeFields.append(field);
        table->item(row, 0)->setText(QString::number(field[QStringLiteral("offset")].toInt()));
        table->item(row, 1)->setText(QString::number(field[QStringLiteral("length")].toInt()));
        auto *type = qobject_cast<QComboBox *>(table->cellWidget(row, 2));
        auto *mode = qobject_cast<QComboBox *>(table->cellWidget(row, 5));
        QVERIFY(type);
        QVERIFY(mode);
        type->setCurrentText(field[QStringLiteral("dataType")].toString());
        mode->setCurrentIndex(mode->findData(field[QStringLiteral("absoluteOffset")].toBool()));
    }
    BytePackSendEvent runtime(QStringLiteral("runtime extent"), QStringLiteral("unused"));
    runtime.fromJson(QJsonObject{{QStringLiteral("fields"), runtimeFields}});
    const auto runtimePacket = runtime.packData({});
    QCOMPARE(!runtimePacket.isEmpty(), valid);
    if (valid) QCOMPARE(runtimePacket.size(), size);
    int warnings = 0;
    QTimer closeWarning;
    connect(&closeWarning, &QTimer::timeout, &dialog, [&] {
        for (auto *widget : QApplication::topLevelWidgets()) {
            if (auto *box = qobject_cast<QMessageBox *>(widget)) { ++warnings; box->accept(); }
        }
    });
    closeWarning.start(1);
    QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
    QCOMPARE(warnings, uiValid ? 0 : 1);
    QCOMPARE(dialog.result() == QDialog::Accepted, uiValid);
    if (uiValid) {
        QCOMPARE(event.packData({}).size(), size);
        QCOMPARE(event.packData({}), runtimePacket);
        BytePackSendEvent copy(QStringLiteral("copy"), QStringLiteral("unused"));
        copy.fromJson(event.toJson());
        QCOMPARE(copy.packData({}), event.packData({}));
    } else {
        QCOMPARE(event.toJson(), original);
    }
    const int warningsBefore = warnings;
    const int rowsBefore = table->rowCount();
    const bool canAdd = uiValid && size <= CommunicationNodeBase::kMaxSendBytes - 2;
    QVERIFY(QMetaObject::invokeMethod(&dialog, "onAddField", Qt::DirectConnection));
    // 已被 Strict 拒绝的配置，onAddField 会先撞同一处布局判据，只弹一次；
    // 未被拒绝但超上限的配置才走固定值/范围弹窗。
    if (!uiValid) {
        // 必须是严格增加：非法配置在 onAddField 至少要弹一次布局/固定值提示，
        // 原来写成 >= warningsBefore 是恒真，等于没有断言。
        QVERIFY2(warnings > warningsBefore, "non-ui-valid row produced no warning");
    } else {
        QCOMPARE(warnings, warningsBefore + (canAdd ? 0 : 1));
    }
    QCOMPARE(table->rowCount(), rowsBefore + (canAdd ? 1 : 0));
    if (canAdd) QCOMPARE(table->item(rowsBefore, 0)->text(), QString::number(size));
    if (!uiValid) QCOMPARE(event.toJson(), original);
}

void ReliabilityRegressionTest::bytePackEditorValidatesFixedRanges_data()
{
    bytePackIntegerRanges_data();
    QTest::newRow("float-valid") << QStringLiteral("float") << QVariant(QStringLiteral("42.5")) << QByteArray::fromHex("00002a42");
    QTest::newRow("float-overflow") << QStringLiteral("float") << QVariant(1e50) << QByteArray();
    QTest::newRow("float-infinite") << QStringLiteral("float") << QVariant(std::numeric_limits<double>::infinity()) << QByteArray();
    QTest::newRow("float-nan") << QStringLiteral("float") << QVariant(std::numeric_limits<double>::quiet_NaN()) << QByteArray();
}

void ReliabilityRegressionTest::bytePackEditorValidatesFixedRanges()
{
    QFETCH(QString, type);
    QFETCH(QVariant, value);
    QFETCH(QByteArray, expected);
    BytePackSendEvent event(QStringLiteral("fixed range edit"), QStringLiteral("unused"));
    BytePackField header;
    header.dataType = QStringLiteral("byte");
    header.length = 0;
    header.fixedValue = 165;
    event.addField(header);
    BytePackField field;
    field.fixedValue = 42;
    event.addField(field);
    const QJsonObject original = event.toJson();
    SendEventEditDialog dialog(&event);
    auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("bytePackFields"));
    QVERIFY(table);
    table->item(0, 3)->setText(QStringLiteral("17")); // 后一行失败时不能提交前一行
    auto *combo = qobject_cast<QComboBox *>(table->cellWidget(1, 2));
    QVERIFY(combo);
    combo->setCurrentText(type);
    table->item(1, 1)->setText(QStringLiteral("0"));
    table->item(1, 3)->setText(value.toString());
    int warnings = 0;
    QTimer closeWarning;
    connect(&closeWarning, &QTimer::timeout, &dialog, [&] {
        for (auto *widget : QApplication::topLevelWidgets()) {
            if (auto *box = qobject_cast<QMessageBox *>(widget)) { ++warnings; box->accept(); }
        }
    });
    closeWarning.start(1);
    QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
    const bool valid = !expected.isEmpty();
    QCOMPARE(warnings, valid ? 0 : 1);
    QCOMPARE(dialog.result() == QDialog::Accepted, valid);
    if (valid) {
        const QByteArray packet = QByteArray::fromHex("11") + expected;
        QCOMPARE(event.packData({}), packet);
        BytePackSendEvent copy(QStringLiteral("copy"), QStringLiteral("unused"));
        copy.fromJson(event.toJson());
        QCOMPARE(copy.packData({}), packet);
    } else {
        QCOMPARE(event.toJson(), original);
    }
}

void ReliabilityRegressionTest::bytePackLayoutSurvivesEditorAndReload_data()
{
    QTest::addColumn<bool>("absolute");
    QTest::newRow("absolute-with-gaps") << true;
    QTest::newRow("legacy-sequential") << false;
}

void ReliabilityRegressionTest::bytePackLayoutSurvivesEditorAndReload()
{
    QFETCH(bool, absolute);
    BytePackSendEvent event(QStringLiteral("layout"), QStringLiteral("unused"));
    if (!absolute)
        event.setProperty("vfpLayoutVersion", 1); // 顺序偏移用例固定为历史布局语义
    BytePackField first;
    first.offset = 2;
    first.absoluteOffset = absolute;
    first.fixedValue = 0x1234;
    BytePackField second = first;
    second.offset = 6;
    second.fixedValue = 0x5678;
    event.addField(first);
    event.addField(second);
    const QByteArray expected = QByteArray::fromHex(absolute ? "0000341200007856" : "34127856");
    QCOMPARE(event.packData({}), expected);
    auto checkReload = [&expected](const BytePackSendEvent &original) {
        BytePackSendEvent copy(QStringLiteral("copy"), QStringLiteral("unused"));
        copy.fromJson(QJsonDocument::fromJson(QJsonDocument(original.toJson()).toJson()).object());
        return copy.packData({}) == expected;
    };
    QVERIFY(checkReload(event));
    // 本用例钉的是"旧方案无定位标志"的兼容行为，显式标记事件为 Legacy，
    // 避免 Strict 新配置口径把顺序模式下的 offset 判为无效而弹出模态框。
    // 新事件（默认 v2/Strict）的编辑器确认路径由 bytePackNumericTypes 与
    // bytePackEditorValidatesPacketExtent 的 uiValid=true 行覆盖，不靠这里。
    event.setProperty("vfpLayoutVersion", 1);
    SendEventEditDialog dialog(&event);
    QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
    QCOMPARE(event.fields()[0].absoluteOffset, absolute);
    QCOMPARE(event.fields()[1].absoluteOffset, absolute);
    QCOMPARE(event.packData({}), expected);
    QVERIFY(checkReload(event));

    // 旧方案没有定位标志：有 offset 仍按绝对定位，没有 offset 则继续顺序追加。
    auto legacy = event.toJson();
    auto fields = legacy[QStringLiteral("fields")].toArray();
    for (qsizetype i = 0; i < fields.size(); ++i) {
        auto field = fields[i].toObject();
        field.remove(QStringLiteral("absoluteOffset"));
        if (!absolute) field.remove(QStringLiteral("offset"));
        fields[i] = field;
    }
    legacy[QStringLiteral("fields")] = fields;
    BytePackSendEvent copy(QStringLiteral("legacy"), QStringLiteral("unused"));
    copy.fromJson(legacy);
    QCOMPARE(copy.packData({}), expected);
}

void ReliabilityRegressionTest::offlineW1Workload()
{
    const QString previousSchemePath = ProjectPaths::currentSchemeFilePath();
    const auto restoreSchemePath = qScopeGuard([previousSchemePath] {
        ProjectPaths::setCurrentSchemeFilePath(previousSchemePath);
    });
    const QString contractPath = QFINDTESTDATA("fixtures/w1/contract.json");
    QFile contractFile(contractPath);
    QVERIFY(contractFile.open(QIODevice::ReadOnly));
    QJsonParseError error;
    const auto contractDoc = QJsonDocument::fromJson(contractFile.readAll(), &error);
    QCOMPARE(error.error, QJsonParseError::NoError);
    const auto contract = contractDoc.object();
    QCOMPARE(contract.value("version").toInt(), 1);
    const auto cases = contract.value("cases").toArray();
    QCOMPARE(cases.size(), qsizetype(3));
    const QDir fixtureDir = QFileInfo(contractPath).absoluteDir();
    QFile digestFile(fixtureDir.filePath(QStringLiteral("sha256.json")));
    QVERIFY(digestFile.open(QIODevice::ReadOnly));
    const auto digests = QJsonDocument::fromJson(digestFile.readAll(), &error).object();
    QCOMPARE(error.error, QJsonParseError::NoError);
    QCOMPARE(digests.size(), 5);
    for (auto it = digests.constBegin(); it != digests.constEnd(); ++it) {
        QFile input(fixtureDir.filePath(it.key()));
        QVERIFY(input.open(QIODevice::ReadOnly));
        QCOMPARE(QCryptographicHash::hash(input.readAll(), QCryptographicHash::Sha256).toHex(),
                 it.value().toString().toLatin1());
    }
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    for (const auto &entry : cases) {
        const auto row = entry.toObject();
        const QString image = row.value("image").toString();
        QVERIFY(QFile::copy(fixtureDir.filePath(image), workspace.filePath(image)));
    }
    const QString project = workspace.filePath(QStringLiteral("project.vfp"));
    QVERIFY(QFile::copy(fixtureDir.filePath(contract.value("project").toString()), project));
    ProjectManager manager;
    QList<FlowScene *> loaded;
    QVERIFY(manager.loadProject(project, loaded)); // parse scenes only; never commit global devices
    QCOMPARE(loaded.size(), 1);
    std::unique_ptr<FlowScene> scene(loaded.first());
    QCOMPARE(scene->nodes().size(), 4);
    QCOMPARE(scene->connections().size(), 3);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *executor = token->executor();
    executor->setFlowScene(scene.get());
    executor->setFlowName(QStringLiteral("W1-v1"));
    executor->setFlowMode(FlowMode::SoftwareTrigger);
    QList<FlowRoundSnapshot> snapshots;
    QObject snapshotReceiver; // destroyed before the captured list, including assertion failures
    connect(executor, &FlowExecutor::roundFinished, &snapshotReceiver,
            [&snapshots](const FlowRoundSnapshot &snapshot) { snapshots.append(snapshot); });
    BytePackSendEvent event(QStringLiteral("W1-local-encode-only"), QStringLiteral("unused"));
    auto eventJson = event.toJson();
    eventJson[QStringLiteral("fields")] = contract.value("fields");
    event.fromJson(eventJson);
    for (int cycle = 0; cycle < 2; ++cycle) {
        QMap<int, NodeBase *> nodes;
        for (auto *node : scene->nodes()) nodes.insert(node->moduleId(), node);
        QCOMPARE(nodes.size(), 4);
        for (int id = 1; id <= 4; ++id) QVERIFY(nodes.contains(id));
        QCOMPARE(nodes.value(1)->property("vfpNodeTypeId").toString(), QStringLiteral("MvsImageSourceNode"));
        QCOMPARE(nodes.value(2)->property("vfpNodeTypeId").toString(), QStringLiteral("OpencvThresholdNode"));
        QCOMPARE(nodes.value(3)->property("vfpNodeTypeId").toString(), QStringLiteral("OpencvBlobNode"));
        QCOMPARE(nodes.value(4)->property("vfpNodeTypeId").toString(), QStringLiteral("ClassifyNode"));
        for (const auto &entry : cases) {
            const auto row = entry.toObject();
            nodes.value(1)->setParam(QStringLiteral("filePath"), row.value("image").toString());
            const int before = snapshots.size();
            QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::Started);
            if (!executor->wait(10000)) {
                executor->stopExecution();
                QVERIFY2(executor->wait(5000), "W1 worker did not drain after timeout");
                QFAIL("W1 round exceeded the test safety deadline");
            }
            QTRY_COMPARE(snapshots.size(), before + 1);
            const auto snapshot = snapshots.last();
            QVERIFY(snapshot.passed && !snapshot.aborted); // workpiece NG is not a runtime fault
            QCOMPARE(snapshot.sequence, quint64(before + 1));
            QCOMPARE(snapshot.flowName, QStringLiteral("W1-v1"));
            const int area = row.value("area").toInt(-1);
            QCOMPARE(nodes.value(2)->getParam(QStringLiteral("foregroundPixels")).toInt(), area);
            QCOMPARE(snapshot.payload.value(QStringLiteral("3.maxBlobArea")).toDouble(), double(area));
            QCOMPARE(snapshot.payload.value(QStringLiteral("3.blobCount")).toInt(), row.value("count").toInt());
            const auto classification = nodes.value(4)->getOutputData(0);
            QVERIFY(classification);
            QCOMPARE(classification->getData().toString(), row.value("category").toString());
            QCOMPARE(event.packData(snapshot.payload).toHex(), row.value("expectedHex").toString().toLatin1());
        }
        if (cycle == 0) {
            executor->setFlowScene(nullptr);
            const QString saved = workspace.filePath(QStringLiteral("saved.vfp"));
            QVERIFY(manager.saveProject(saved, {scene.get()}));
            QList<FlowScene *> reopened;
            QVERIFY(manager.loadProject(saved, reopened));
            QCOMPARE(reopened.size(), 1);
            scene.reset(reopened.first());
            QCOMPARE(scene->connections().size(), 3);
            executor->setFlowScene(scene.get());
        }
    }
    executor->setFlowScene(nullptr);
}

void ReliabilityRegressionTest::flowSceneGraphDocumentProjection()
{
    const QString fixturePath = QFINDTESTDATA("fixtures/w1/project.vfp");
    QFile fixture(fixturePath);
    QVERIFY(fixture.open(QIODevice::ReadOnly));
    QJsonParseError parseError;
    const QJsonObject root = QJsonDocument::fromJson(fixture.readAll(), &parseError).object();
    QCOMPARE(parseError.error, QJsonParseError::NoError);
    const QJsonObject sourceJson = root.value(QStringLiteral("scenes")).toArray().at(0).toObject();

    ProjectManager manager;
    FlowScene source;
    manager.sceneFromJson(sourceJson, &source);
    QString error;
    const auto document = source.toGraphDocument(&error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(document.nodes.size(), 4);
    QCOMPARE(document.edges.size(), 3);

    QMap<int, QString> expectedNodeUids;
    QMap<QString, QStringList> expectedEdges;
    for (const auto &node : document.nodes) {
        QVERIFY(!node.uid.isEmpty());
        expectedNodeUids.insert(node.moduleId, node.uid);
    }
    for (const auto &edge : document.edges) {
        QVERIFY(!edge.uid.isEmpty());
        expectedEdges.insert(edge.uid,
                             {edge.from, edge.to, QString::number(edge.fromPort),
                              QString::number(edge.toPort)});
    }

    FlowScene restored;
    QVERIFY2(restored.applyGraphDocument(document, &error), qPrintable(error));
    const auto roundTrip = restored.toGraphDocument(&error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(roundTrip.nodes.size(), document.nodes.size());
    QCOMPARE(roundTrip.edges.size(), document.edges.size());
    for (const auto &node : roundTrip.nodes)
        QCOMPARE(node.uid, expectedNodeUids.value(node.moduleId));
    for (const auto &edge : roundTrip.edges) {
        QCOMPARE(expectedEdges.value(edge.uid),
                 QStringList({edge.from, edge.to, QString::number(edge.fromPort),
                              QString::number(edge.toPort)}));
    }

    auto invalid = document;
    invalid.edges[0].to = vfp::domain::makeNodeUid();
    const auto beforeReject = restored.toGraphDocument(&error);
    QVERIFY2(!restored.applyGraphDocument(invalid, &error), "悬空边必须在改动场景前拒绝");
    QVERIFY(!error.isEmpty());
    const auto afterReject = restored.toGraphDocument(&error);
    QCOMPARE(afterReject.nodes.size(), beforeReject.nodes.size());
    for (int i = 0; i < beforeReject.nodes.size(); ++i)
        QCOMPARE(afterReject.nodes[i].uid, beforeReject.nodes[i].uid);

    invalid = document;
    invalid.edges[0].fromPort = 9999;
    QVERIFY2(!restored.applyGraphDocument(invalid, &error),
             "场景投影无法保留的越界端口必须在替换前拒绝");
    const auto afterPortReject = restored.toGraphDocument(&error);
    QCOMPARE(afterPortReject.nodes.size(), beforeReject.nodes.size());
    QCOMPARE(afterPortReject.edges.size(), beforeReject.edges.size());
}

void ReliabilityRegressionTest::bytePackLegacyLayoutFixtures_data()
{
    QTest::addColumn<QJsonArray>("fields");
    QTest::addColumn<QVariantMap>("source");
    QTest::addColumn<QByteArray>("expected");
    QFile input(QFINDTESTDATA("fixtures/bytepack/legacy-layout-v1.json"));
    QVERIFY2(input.open(QIODevice::ReadOnly), qPrintable(input.errorString()));
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(input.readAll(), &error);
    QCOMPARE(error.error, QJsonParseError::NoError);
    QVERIFY(document.isObject());
    QCOMPARE(document.object().value(QStringLiteral("version")).toInt(), 1);
    const auto cases = document.object().value(QStringLiteral("cases")).toArray();
    QCOMPARE(cases.size(), qsizetype(12));
    QSet<QString> ids;
    for (const auto &entry : cases) {
        QVERIFY(entry.isObject());
        const auto object = entry.toObject();
        const QString id = object.value(QStringLiteral("id")).toString();
        QVERIFY(!id.isEmpty() && !ids.contains(id));
        ids.insert(id);
        const auto fields = object.value(QStringLiteral("fields")).toArray();
        QVERIFY(!fields.isEmpty());
        const auto hex = object.value(QStringLiteral("expectedHex")).toString().toLatin1();
        const auto expected = QByteArray::fromHex(hex);
        QVERIFY(!expected.isEmpty());
        QCOMPARE(expected.toHex(), hex); // fromHex must not silently ignore malformed fixture text
        QTest::newRow(qPrintable(id)) << fields
            << object.value(QStringLiteral("source")).toObject().toVariantMap() << expected;
    }
}

void ReliabilityRegressionTest::bytePackLegacyLayoutFixtures()
{
    QFETCH(QJsonArray, fields);
    QFETCH(QVariantMap, source);
    QFETCH(QByteArray, expected);
    // Expectations are literal little-endian bytes in the fixture, not another encoder's output.
    BytePackSendEvent event(QStringLiteral("legacy fixture"), QStringLiteral("unused"));
    auto json = event.toJson();
    json[QStringLiteral("fields")] = fields;
    // 夹具固定的是旧布局语义；去掉版本键使其按 Legacy 载入，Strict 只用于新配置。
    json.remove(QStringLiteral("layoutVersion"));
    event.fromJson(json);
    QCOMPARE(event.packData(source), expected);
    const auto canonical = event.toJson();
    SendEventEditDialog dialog(&event);
    QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(event.toJson(), canonical);
    QCOMPARE(event.packData(source), expected);
    for (int cycle = 0; cycle < 3; ++cycle) {
        BytePackSendEvent reloaded(QStringLiteral("reload"), QStringLiteral("unused"));
        QJsonParseError error;
        const auto saved = QJsonDocument::fromJson(QJsonDocument(event.toJson()).toJson(), &error);
        QCOMPARE(error.error, QJsonParseError::NoError);
        reloaded.fromJson(saved.object());
        QCOMPARE(reloaded.toJson(), canonical);
        QCOMPARE(reloaded.packData(source), expected);
        event.fromJson(reloaded.toJson());
    }
}

void ReliabilityRegressionTest::bytePackEditorCancelPreservesLayout_data()
{
    bytePackLegacyLayoutFixtures_data();
}

void ReliabilityRegressionTest::bytePackEditorCancelPreservesLayout()
{
    QFETCH(QJsonArray, fields);
    QFETCH(QVariantMap, source);
    QFETCH(QByteArray, expected);
    BytePackSendEvent event(QStringLiteral("cancel fixture"), QStringLiteral("unused"));
    auto json = event.toJson();
    json[QStringLiteral("fields")] = fields;
    json.remove(QStringLiteral("layoutVersion"));   // 旧布局夹具按 Legacy 载入
    event.fromJson(json);
    event.setFlowName(QStringLiteral("unregistered fixture flow"));
    const auto original = event.toJson();
    {
        SendEventEditDialog dialog(&event);
        auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("bytePackFields"));
        QVERIFY(table);
        auto *enabled = dialog.findChild<QCheckBox *>();
        auto *flow = dialog.findChild<QComboBox *>(QStringLiteral("sendEventFlow"));
        QVERIFY(enabled && flow);
        enabled->setChecked(!event.enabled());
        QVERIFY(flow->currentIndex() > 0);
        flow->setCurrentIndex(0); // attempt to change a specific flow into the legacy broadcast binding
        table->item(0, 0)->setText(QStringLiteral("19"));
        table->item(0, 1)->setText(QStringLiteral("7"));
        table->item(0, 3)->setText(QStringLiteral("42"));
        table->item(0, 4)->setText(QStringLiteral("changed.source"));
        auto *type = qobject_cast<QComboBox *>(table->cellWidget(0, 2));
        auto *mode = qobject_cast<QComboBox *>(table->cellWidget(0, 5));
        QVERIFY(type && mode);
        type->setCurrentText(QStringLiteral("byte"));
        mode->setCurrentIndex(1 - mode->currentIndex());
        QVERIFY(QMetaObject::invokeMethod(&dialog, "onAddField", Qt::DirectConnection));
        QCOMPARE(table->rowCount(), fields.size() + 1);
        table->setCurrentCell(0, 0);
        QVERIFY(QMetaObject::invokeMethod(&dialog, "onRemoveField", Qt::DirectConnection));
        QCOMPARE(table->rowCount(), fields.size());
        QCOMPARE(event.toJson(), original); // even valid staged edits are not applied eagerly
        auto *buttons = dialog.findChild<QDialogButtonBox *>();
        QVERIFY(buttons);
        auto *cancel = buttons->button(QDialogButtonBox::Cancel);
        QVERIFY(cancel);
        cancel->click();
        QCOMPARE(dialog.result(), int(QDialog::Rejected));
        QCOMPARE(event.toJson(), original);
    }
    QCOMPARE(event.toJson(), original);
    QCOMPARE(event.packData(source), expected);
}

void ReliabilityRegressionTest::bytePackNewFieldsOfferAllTypes()
{
    BytePackSendEvent event(QStringLiteral("new types"), QStringLiteral("unused"));
    SendEventEditDialog dialog(&event);
    auto *table = dialog.findChild<QTableWidget *>();
    QVERIFY(table);
    const QStringList types{QStringLiteral("byte"), QStringLiteral("int16"), QStringLiteral("uint16"),
                            QStringLiteral("int32"), QStringLiteral("uint32"), QStringLiteral("float")};
    for (const auto &type : types) {
        QVERIFY(QMetaObject::invokeMethod(&dialog, "onAddField", Qt::DirectConnection));
        const int row = table->rowCount() - 1;
        auto *combo = qobject_cast<QComboBox *>(table->cellWidget(row, 2));
        QVERIFY(combo);
        for (const auto &offered : types) QVERIFY2(combo->findText(offered) >= 0, qPrintable(offered));
        combo->setCurrentText(type);
        table->item(row, 0)->setText(QString::number(row * 4));
        table->item(row, 1)->setText(type == QStringLiteral("byte") ? QStringLiteral("1")
                                   : type.endsWith(QStringLiteral("16")) ? QStringLiteral("2") : QStringLiteral("4"));
        table->item(row, 3)->setText(type == QStringLiteral("float") ? QStringLiteral("42.5") : QStringLiteral("42"));
    }
    QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
    QCOMPARE(event.fields().size(), types.size());
    for (qsizetype i = 0; i < types.size(); ++i) {
        QCOMPARE(event.fields()[i].dataType, types[i]);
        QVERIFY(event.fields()[i].absoluteOffset);
    }
    const auto expected = QByteArray::fromHex("2a0000002a0000002a0000002a0000002a00000000002a42");
    QCOMPARE(event.packData({}), expected);
    SendEventEditDialog reopened(&event);
    QVERIFY(QMetaObject::invokeMethod(&reopened, "onAccept", Qt::DirectConnection));
    QCOMPARE(event.packData({}), expected);
}

void ReliabilityRegressionTest::bytePackEditorCanBindNewFieldAndChangeLayout()
{
    BytePackSendEvent event(QStringLiteral("new binding"), QStringLiteral("unused"));
    {
        SendEventEditDialog dialog(&event);
        QVERIFY(QMetaObject::invokeMethod(&dialog, "onAddField", Qt::DirectConnection));
        auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("bytePackFields"));
        QVERIFY(table);
        table->item(0, 0)->setText(QStringLiteral("4"));
        table->item(0, 4)->setText(QStringLiteral("7.result"));
        auto *type = qobject_cast<QComboBox *>(table->cellWidget(0, 2));
        QVERIFY(type);
        type->setCurrentText(QStringLiteral("uint16"));
        QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
    }
    QCOMPARE(event.fields()[0].sourceKey, QStringLiteral("7.result"));
    QVERIFY(event.fields()[0].absoluteOffset);
    QCOMPARE(event.packData(QVariantMap{{QStringLiteral("7.result"), 42}}), QByteArray::fromHex("000000002a00"));
    {
        SendEventEditDialog dialog(&event);
        auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("bytePackFields"));
        QVERIFY(table);
        // VM4.4 口径：顺序模式下 offset 必须清空，否则是被忽略的无效配置
        table->item(0, 0)->setText(QStringLiteral("0"));
        table->item(0, 4)->setText(QStringLiteral("global.count"));
        auto *mode = qobject_cast<QComboBox *>(table->cellWidget(0, 5));
        QVERIFY(mode);
        mode->setCurrentIndex(mode->findData(false));
        QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
    }
    QVERIFY(!event.fields()[0].absoluteOffset);
    const QVariantMap values{{QStringLiteral("global.count"), 17}};
    QCOMPARE(event.packData(values), QByteArray::fromHex("1100"));
    BytePackSendEvent copy(QStringLiteral("copy"), QStringLiteral("unused"));
    copy.fromJson(QJsonDocument::fromJson(QJsonDocument(event.toJson()).toJson()).object());
    QCOMPARE(copy.packData(values), QByteArray::fromHex("1100"));
}

void ReliabilityRegressionTest::bytePackDynamicValues_data()
{
    QTest::addColumn<QString>("key");
    QTest::addColumn<QVariant>("source");
    QTest::addColumn<QVariant>("fixed");
    QTest::addColumn<QByteArray>("expected");
    QTest::newRow("legacy-scalar") << QString() << QVariant(42) << QVariant() << QByteArray::fromHex("2a00");
    QTest::newRow("map-requires-key") << QString() << QVariant(QVariantMap{{QStringLiteral("7.result"), 42}})
                                     << QVariant() << QByteArray();
    QTest::newRow("named-module") << QStringLiteral("7.result") << QVariant(QVariantMap{{QStringLiteral("7.result"), 42}})
                                  << QVariant() << QByteArray::fromHex("2a00");
    QTest::newRow("zero-is-valid") << QStringLiteral("global.count") << QVariant(QVariantMap{{QStringLiteral("global.count"), 0}})
                                   << QVariant() << QByteArray::fromHex("0000");
    QTest::newRow("missing-key") << QStringLiteral("missing") << QVariant(QVariantMap{{QStringLiteral("7.result"), 42}})
                                 << QVariant() << QByteArray();
    QTest::newRow("bad-number") << QStringLiteral("7.result") << QVariant(QVariantMap{{QStringLiteral("7.result"), QStringLiteral("bad")}})
                                << QVariant() << QByteArray();
    QTest::newRow("null-value") << QStringLiteral("7.result") << QVariant(QVariantMap{{QStringLiteral("7.result"), QVariant()}})
                                << QVariant() << QByteArray();
    QTest::newRow("key-needs-map") << QStringLiteral("7.result") << QVariant(42) << QVariant() << QByteArray();
    QTest::newRow("fixed-overrides-map") << QStringLiteral("missing") << QVariant(QVariantMap())
                                        << QVariant(17) << QByteArray::fromHex("1100");
    QTest::newRow("bad-scalar") << QString() << QVariant(QStringLiteral("bad")) << QVariant() << QByteArray();
    QTest::newRow("null-scalar") << QString() << QVariant() << QVariant() << QByteArray();
}

void ReliabilityRegressionTest::bytePackDynamicValues()
{
    QFETCH(QString, key);
    QFETCH(QVariant, source);
    QFETCH(QVariant, fixed);
    QFETCH(QByteArray, expected);
    BytePackSendEvent event(QStringLiteral("dynamic"), QStringLiteral("unused"));
    QJsonObject field{{QStringLiteral("offset"), 0}, {QStringLiteral("length"), 2},
                       {QStringLiteral("dataType"), QStringLiteral("int16")}, {QStringLiteral("sourceKey"), key}};
    if (fixed.isValid()) field[QStringLiteral("fixedValue")] = QJsonValue::fromVariant(fixed);
    auto config = event.toJson();
    config[QStringLiteral("fields")] = QJsonArray{field};
    event.fromJson(config);
    QCOMPARE(event.packData(source), expected);
    SendEventEditDialog dialog(&event);
    QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
    QCOMPARE(event.toJson()[QStringLiteral("fields")].toArray()[0].toObject()[QStringLiteral("sourceKey")].toString(), key);
    QCOMPARE(event.packData(source), expected);
    BytePackSendEvent copy(QStringLiteral("copy"), QStringLiteral("unused"));
    copy.fromJson(QJsonDocument::fromJson(QJsonDocument(event.toJson()).toJson()).object());
    QCOMPARE(copy.packData(source), expected);
}

void ReliabilityRegressionTest::automaticByteReportsUseRoundValuesAndRejectBadSources()
{
    auto *cm = CommunicationManager::instance();
    QUdpSocket sink;
    QVERIFY(sink.bind(QHostAddress::LocalHost, 0));
    const QString device = QStringLiteral("DYNAMIC_BYTE_UDP");
    const QString flowName = QStringLiteral("DYNAMIC_BYTE_FLOW");
    QVERIFY(cm->addDevice(device, QStringLiteral("UDP"), QJsonObject{
        {QStringLiteral("localPort"), 0}, {QStringLiteral("bindAddress"), QStringLiteral("127.0.0.1")},
        {QStringLiteral("remoteIp"), QStringLiteral("127.0.0.1")}, {QStringLiteral("remotePort"), int(sink.localPort())}}));
    DeviceCleanup cleanup{cm, device};
    QVERIFY(cm->openDevice(device));
    auto *event = new BytePackSendEvent(QStringLiteral("DYNAMIC_BYTE_EVENT"), device, cm);
    event->setFlowName(flowName);
    auto config = event->toJson();
    QJsonArray fields{
        QJsonObject{{QStringLiteral("offset"), 0}, {QStringLiteral("length"), 1},
                    {QStringLiteral("dataType"), QStringLiteral("byte")}, {QStringLiteral("fixedValue"), 165}},
        QJsonObject{{QStringLiteral("offset"), 3}, {QStringLiteral("length"), 2},
                    {QStringLiteral("dataType"), QStringLiteral("uint16")}, {QStringLiteral("sourceKey"), QStringLiteral("7.result")}},
        QJsonObject{{QStringLiteral("offset"), 5}, {QStringLiteral("length"), 4},
                    {QStringLiteral("dataType"), QStringLiteral("uint32")}, {QStringLiteral("sourceKey"), QStringLiteral("round.sequence")}}};
    config[QStringLiteral("fields")] = fields;
    event->fromJson(config);
    SendEventEditDialog editor(event);
    QVERIFY(QMetaObject::invokeMethod(&editor, "onAccept", Qt::DirectConnection));
    event->fromJson(QJsonDocument::fromJson(QJsonDocument(event->toJson()).toJson()).object());
    QVERIFY(cm->addSendEvent(event));
    FlowScene scene;
    auto *node = addCounter(scene, 7);
    auto token = FlowExecutorToken::create(new FlowExecutor());
    auto *ex = token->executor();
    ex->setFlowName(flowName);
    ex->setFlowScene(&scene);
    installRoundReporting(ex, cm);
    QSignalSpy rounds(ex, &FlowExecutor::roundFinished);
    QSignalSpy sent(cm, &CommunicationManager::dataSent);
    const int globalBefore = CommunicationNodeBase::sendWriteFailureCount();
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QTRY_VERIFY_WITH_TIMEOUT(!ex->isRunning(), 5000);
    QVERIFY(ex->wait(1000));
    QTRY_COMPARE(rounds.size(), 1);
    QVERIFY(qvariant_cast<FlowRoundSnapshot>(rounds[0][0]).passed);
    QTRY_VERIFY(sink.hasPendingDatagrams());
    QByteArray bytes(int(sink.pendingDatagramSize()), '\0');
    QCOMPARE(sink.readDatagram(bytes.data(), bytes.size()), qint64(bytes.size()));
    QCOMPARE(bytes, QByteArray::fromHex("a50000010001000000"));
    QCOMPARE(sent.size(), 1);
    const QStringList badKeys{QString(), QStringLiteral("missing"), QStringLiteral("flow.name")};
    for (const QString &badKey : badKeys) {
        auto badField = fields[1].toObject();
        badField[QStringLiteral("sourceKey")] = badKey;
        fields[1] = badField;
        config[QStringLiteral("fields")] = fields;
        event->fromJson(config);
        QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
        QTRY_VERIFY_WITH_TIMEOUT(!ex->isRunning(), 5000);
        QVERIFY(ex->wait(1000));
        QTRY_COMPARE(rounds.size(), int(ex->runtimeStats().rounds));
        QVERIFY(!qvariant_cast<FlowRoundSnapshot>(rounds.last()[0]).passed);
        QCOMPARE(sent.size(), 1); // 错误包连入队都不允许，更不能把已编码的包头单独发出去
        QVERIFY(!sink.hasPendingDatagrams());
    }
    auto ctx = node->ownerContext();
    QVERIFY(ctx);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(ctx.get()), 3);
    QCOMPARE(CommunicationNodeBase::sendWriteFailureCount(), globalBefore);
    auto goodField = fields[1].toObject();
    goodField[QStringLiteral("sourceKey")] = QStringLiteral("7.result");
    fields[1] = goodField;
    config[QStringLiteral("fields")] = fields;
    event->fromJson(config);
    QCOMPARE(ex->startExecution(), FlowExecutor::StartOutcome::Started);
    QTRY_VERIFY_WITH_TIMEOUT(!ex->isRunning(), 5000);
    QVERIFY(ex->wait(1000));
    QTRY_COMPARE(rounds.size(), 5);
    QVERIFY(qvariant_cast<FlowRoundSnapshot>(rounds.last()[0]).passed);
    QCOMPARE(ex->runtimeStats().failedRounds, quint64(3));
    QTRY_VERIFY(sink.hasPendingDatagrams());
    bytes.resize(int(sink.pendingDatagramSize()));
    QCOMPARE(sink.readDatagram(bytes.data(), bytes.size()), qint64(bytes.size()));
    QCOMPARE(bytes, QByteArray::fromHex("a50000050005000000"));
    QCOMPARE(sent.size(), 2);
    int goodRows = 0, badRows = 0;
    for (const auto &row : AppDatabase::instance()->queryResults(
             QDateTime::currentDateTime().addSecs(-60), QDateTime::currentDateTime().addSecs(5), 100, flowName)) {
        if (row.nodeName == kRoundSummaryNodeName) {
            if (row.passed) ++goodRows; else ++badRows;
        }
    }
    QCOMPARE(goodRows, 2);
    QCOMPARE(badRows, 3);
    CommunicationNodeBase::resetSendWriteFailureCount(ctx.get());
}

void ReliabilityRegressionTest::projectLoadTransactionFixture()
{
    const QString previousAnchor = ProjectPaths::currentSchemeFilePath();
    const auto restoreAnchor = qScopeGuard([previousAnchor] {
        ProjectPaths::setCurrentSchemeFilePath(previousAnchor);
    });
    const QString path = QFINDTESTDATA("fixtures/project/transaction-v1.json");
    QFile file(path);
    QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(path));
    QJsonParseError parseError;
    const auto doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    QCOMPARE(parseError.error, QJsonParseError::NoError);
    const auto root = doc.object();
    QCOMPARE(root.value(QStringLiteral("version")).toInt(), 1);

    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    const auto baseline = root.value(QStringLiteral("baseline")).toObject();
    const QString baselinePath = workspace.filePath(baseline.value(QStringLiteral("file")).toString());
    {
        QFile out(baselinePath);
        QVERIFY(out.open(QIODevice::WriteOnly));
        QJsonObject obj;
        obj[QStringLiteral("schemaVersion")] = baseline.value(QStringLiteral("schemaVersion")).toInt();
        obj[QStringLiteral("scenes")] = baseline.value(QStringLiteral("scenes")).toArray();
        out.write(QJsonDocument(obj).toJson());
    }

    ProjectManager manager;
    QList<FlowScene *> loaded;
    QVERIFY2(manager.loadProject(baselinePath, loaded), "夹具基线工程必须能加载");
    QCOMPARE(loaded.size(), 1);
    std::unique_ptr<FlowScene> keepAlive(loaded.takeFirst());
    const QString savedPath = manager.lastFilePath();
    const bool savedReadonly = manager.isReadonlyLoaded();
    const QString savedNote = manager.lastIntegrityNote();
    const QString savedAnchor = ProjectPaths::currentSchemeFilePath();

    const auto cases = root.value(QStringLiteral("failureCases")).toArray();
    QCOMPARE(cases.size(), qsizetype(2));
    for (const auto &value : cases) {
        const auto row = value.toObject();
        const QString id = row.value(QStringLiteral("id")).toString();
        const QString badPath = workspace.filePath(row.value(QStringLiteral("file")).toString());
        {
            QFile out(badPath);
            QVERIFY(out.open(QIODevice::WriteOnly));
            if (row.contains(QStringLiteral("raw")))
                out.write(row.value(QStringLiteral("raw")).toString().toUtf8());
            else
                out.write(QJsonDocument(row.value(QStringLiteral("json")).toObject()).toJson());
        }
        QList<FlowScene *> attempted;
        const bool ok = manager.loadProject(badPath, attempted);
        QVERIFY2(!ok && !row.value(QStringLiteral("wantLoad")).toBool(),
                 qPrintable(id + QStringLiteral(" 坏工程不得被接受")));
        QVERIFY2(attempted.isEmpty(), qPrintable(id + QStringLiteral(" 失败不得写入调用方场景列表")));
        QCOMPARE(manager.lastFilePath(), savedPath);
        QCOMPARE(manager.isReadonlyLoaded(), savedReadonly);
        QCOMPARE(manager.lastIntegrityNote(), savedNote);
        QCOMPARE(ProjectPaths::currentSchemeFilePath(), savedAnchor);
    }

    QList<FlowScene *> reopened;
    QVERIFY2(manager.loadProject(baselinePath, reopened), "失败后合法工程仍须可加载");
    QCOMPARE(reopened.size(), 1);
    qDeleteAll(reopened);

    const QString schemaFixturePath = QFINDTESTDATA("fixtures/project/schema-compat-v1.json");
    QFile schemaFixture(schemaFixturePath);
    QVERIFY2(schemaFixture.open(QIODevice::ReadOnly), qPrintable(schemaFixturePath));
    const auto schemaFixtureRoot =
        QJsonDocument::fromJson(schemaFixture.readAll(), &parseError).object();
    QCOMPARE(parseError.error, QJsonParseError::NoError);
    QCOMPARE(schemaFixtureRoot.value(QStringLiteral("version")).toInt(), 1);

    const auto stateBeforeMigration = manager.snapshotLoadState();
    const auto legacyCases = schemaFixtureRoot.value(QStringLiteral("legacyCases")).toArray();
    QCOMPARE(legacyCases.size(), qsizetype(2));
    for (const auto &value : legacyCases) {
        const auto row = value.toObject();
        const QString id = row.value(QStringLiteral("id")).toString();
        const QJsonObject legacyRoot = row.value(QStringLiteral("json")).toObject();
        const QString legacyPath = workspace.filePath(id + QStringLiteral(".vfp"));
        QFile out(legacyPath);
        QVERIFY(out.open(QIODevice::WriteOnly));
        const QByteArray originalBytes = QJsonDocument(legacyRoot).toJson();
        QCOMPARE(out.write(originalBytes), qint64(originalBytes.size()));
        out.close();

        QList<FlowScene *> legacyScenes;
        QVERIFY2(manager.loadProject(legacyPath, legacyScenes),
                 qPrintable(id + QStringLiteral(" 旧 schema 必须按兼容路径加载")));
        QCOMPARE(legacyScenes.size(), 1);
        QCOMPARE(legacyScenes.first()->nodes().size(), 1);
        QCOMPARE(manager.lastLoadedRoot(), legacyRoot);
        const QJsonObject migrated = manager.buildProjectJson(legacyScenes);
        QCOMPARE(migrated.value(QStringLiteral("schemaVersion")).toInt(), 2);
        const auto migratedNode = migrated.value(QStringLiteral("scenes")).toArray()
                                      .first().toObject().value(QStringLiteral("nodes")).toArray()
                                      .first().toObject();
        QCOMPARE(migratedNode.value(QStringLiteral("typeId")).toString(),
                 QStringLiteral("OpencvThresholdNode"));
        QCOMPARE(migratedNode.value(QStringLiteral("moduleId")).toInt(),
                 legacyRoot.value(QStringLiteral("scenes")).toArray()
                     .first().toObject().value(QStringLiteral("nodes")).toArray()
                     .first().toObject().value(QStringLiteral("moduleId")).toInt());
        qDeleteAll(legacyScenes);
    }

    const auto acceptedLegacyState = manager.snapshotLoadState();
    QJsonObject globalsBeforeSchemaReject;
    QVERIFY(manager.snapshotGlobals(globalsBeforeSchemaReject));
    const auto schemaFailures =
        schemaFixtureRoot.value(QStringLiteral("failureCases")).toArray();
    QCOMPARE(schemaFailures.size(), qsizetype(3));
    for (const auto &value : schemaFailures) {
        const auto row = value.toObject();
        const QString id = row.value(QStringLiteral("id")).toString();
        const QString badPath = workspace.filePath(id + QStringLiteral(".vfp"));
        QFile out(badPath);
        QVERIFY(out.open(QIODevice::WriteOnly));
        const QByteArray originalBytes =
            QJsonDocument(row.value(QStringLiteral("json")).toObject()).toJson();
        QCOMPARE(out.write(originalBytes), qint64(originalBytes.size()));
        out.close();

        QList<FlowScene *> rejectedScenes;
        QVERIFY2(!manager.loadProject(badPath, rejectedScenes) &&
                     !row.value(QStringLiteral("wantLoad")).toBool(),
                 qPrintable(id + QStringLiteral(" 不支持的 schema 必须明确拒绝")));
        QVERIFY(rejectedScenes.isEmpty());
        QCOMPARE(manager.lastFilePath(), acceptedLegacyState.lastFilePath);
        QCOMPARE(manager.lastIntegrityNote(), acceptedLegacyState.integrityNote);
        QCOMPARE(manager.lastLoadedRoot(), acceptedLegacyState.loadedRoot);
        QCOMPARE(ProjectPaths::currentSchemeFilePath(), acceptedLegacyState.schemeAnchorPath);
        QJsonObject globalsAfterSchemaReject;
        QVERIFY(manager.snapshotGlobals(globalsAfterSchemaReject));
        QCOMPARE(globalsAfterSchemaReject, globalsBeforeSchemaReject);
        QVERIFY(!manager.lastLoadRefusedForOutsidePaths());
        QVERIFY(!manager.lastLoadRefusedForIntegrity());

        QFile unchanged(badPath);
        QVERIFY(unchanged.open(QIODevice::ReadOnly));
        QCOMPARE(unchanged.readAll(), originalBytes);
    }

    manager.restoreLoadState(stateBeforeMigration);
    QCOMPARE(manager.lastFilePath(), stateBeforeMigration.lastFilePath);
    QCOMPARE(manager.lastIntegrityNote(), stateBeforeMigration.integrityNote);
    QCOMPARE(manager.lastLoadedRoot(), stateBeforeMigration.loadedRoot);
    QCOMPARE(ProjectPaths::currentSchemeFilePath(), stateBeforeMigration.schemeAnchorPath);
}

void ReliabilityRegressionTest::bytePackSharedValidation()
{
    const QString path = QFINDTESTDATA("fixtures/bytepack/legacy-layout-v1.json");
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto root = QJsonDocument::fromJson(file.readAll()).object();
    const auto cases = root.value(QStringLiteral("cases")).toArray();

    BytePack::ValidateOptions legacy;
    legacy.policy = BytePack::Policy::Legacy;
    legacy.maxPacketBytes = CommunicationNodeBase::kMaxSendBytes;
    BytePack::ValidateOptions strict = legacy;
    strict.policy = BytePack::Policy::Strict;

    int shortWidth = 0, overlap = 0, implicit = 0;
    for (const auto &value : cases) {
        const auto fields = value.toObject().value(QStringLiteral("fields")).toArray();
        QVERIFY2(BytePack::validateLayout(fields, legacy).ok,
                 qPrintable(value.toObject().value(QStringLiteral("id")).toString()
                            + QStringLiteral(" legacy must stay green")));
        const auto checked = BytePack::validateLayout(fields, strict);
        const QString id = value.toObject().value(QStringLiteral("id")).toString();
        auto hasCode = [&checked](BytePack::ErrorCode code) {
            for (const auto &d : checked.diagnostics)
                if (d.code == code) return true;
            return false;
        };
        if (id == QStringLiteral("uint32-low-byte"))
            QVERIFY2(hasCode(BytePack::ErrorCode::ShortWidthInNewConfig), "strict short width");
        if (id == QStringLiteral("overlap-last-writer-and-append-at-high-water"))
            QVERIFY2(hasCode(BytePack::ErrorCode::OverlapInNewConfig), "strict overlap");
        if (id == QStringLiteral("legacy-offset-presence-means-absolute"))
            QVERIFY2(hasCode(BytePack::ErrorCode::ImplicitModeInNewConfig), "strict implicit mode");
        if (hasCode(BytePack::ErrorCode::ShortWidthInNewConfig)) ++shortWidth;
        if (hasCode(BytePack::ErrorCode::OverlapInNewConfig)) ++overlap;
        if (hasCode(BytePack::ErrorCode::ImplicitModeInNewConfig)) ++implicit;
        // 短/超宽是 VM4.4 显式长度，只提示不拒绝；重叠/隐式模式/被忽略的 offset 才是错误。
        if (hasCode(BytePack::ErrorCode::OverlapInNewConfig)
            || hasCode(BytePack::ErrorCode::ImplicitModeInNewConfig)
            || hasCode(BytePack::ErrorCode::IgnoredOffsetInSequentialMode))
            QVERIFY2(!checked.ok, qPrintable(id + QStringLiteral(" strict must reject")));
        else
            QVERIFY2(checked.ok, qPrintable(id + QStringLiteral(" explicit lengths stay valid")));

        // 运行时 resolveFieldLayout 与纯规则的逐字段位置必须一致
        for (const auto &fv : fields) {
            const auto fObj = fv.toObject();
            BytePackField field;
            field.offset = fObj.value(QStringLiteral("offset")).toInt();
            field.length = fObj.value(QStringLiteral("length")).toInt(2);
            field.dataType = fObj.value(QStringLiteral("dataType")).toString(QStringLiteral("int16"));
            field.absoluteOffset = fObj.value(QStringLiteral("absoluteOffset")).toBool(
                fObj.contains(QStringLiteral("offset")));
            qsizetype posA = 0, wA = 0;
            qsizetype posB = 0, wB = 0;
            QVERIFY(BytePackSendEvent::resolveFieldLayout(field, 0, posA, wA));
            QVERIFY(BytePack::resolvePosition(field.offset, field.length, field.dataType,
                                             field.absoluteOffset, 0, posB, wB, legacy));
            QCOMPARE(posA, posB);
            QCOMPARE(wA, wB);
        }
    }
    QVERIFY(shortWidth > 0 && overlap > 0 && implicit > 0);

    // 旧语义兼容：顺序模式下负 offset 被忽略，按高水位落位，不能让整包失败
    qsizetype legacyPos = -1, legacyWidth = 0;
    QVERIFY(BytePack::resolvePosition(-5, 0, QStringLiteral("byte"), false, 0,
                                      legacyPos, legacyWidth, legacy));
    QCOMPARE(legacyPos, qsizetype(0));
    QCOMPARE(legacyWidth, qsizetype(1));

    // 版本标记成对：程序化新建写 2；无版本的历史 JSON 读回 Legacy
    BytePackSendEvent event(QStringLiteral("LAYOUT_V2"), QStringLiteral("unused"));
    BytePackField f;
    f.dataType = QStringLiteral("byte");
    f.length = 1;
    f.fixedValue = 183;
    event.addField(f);
    QCOMPARE(event.toJson().value(QStringLiteral("layoutVersion")).toInt(), 2);
    BytePackSendEvent legacyEvent(QStringLiteral("LAYOUT_V1"), QStringLiteral("unused"));
    QJsonObject oldJson = event.toJson();
    oldJson.remove(QStringLiteral("layoutVersion"));
    legacyEvent.fromJson(oldJson);
    QCOMPARE(legacyEvent.property("vfpLayoutVersion").toInt(), 1);
}

void ReliabilityRegressionTest::bytePackLoadNoteAndMigration()
{
    CommunicationManager *cm = CommunicationManager::instance();
    const QJsonObject backup = cm->toJson();

    BytePackSendEvent bad(QStringLiteral("OP010_BAD"), QStringLiteral("unused"));
    bad.setProperty("vfpLayoutVersion", 2);
    BytePackField first;
    first.dataType = QStringLiteral("uint32");
    first.length = 0;
    first.offset = 0;
    first.absoluteOffset = true;
    first.fixedValue = 305419896;
    BytePackField overlap = first;
    overlap.dataType = QStringLiteral("byte");
    overlap.length = 1;
    overlap.offset = 0;
    bad.addField(first);
    bad.addField(overlap);           // Strict 下重叠，必须上 SCENE 载入注记
    QVERIFY(bad.packData(QVariant(0)).isEmpty());

    QJsonObject root;
    root[QStringLiteral("schemaVersion")] = 2;
    QJsonArray scenes;
    scenes.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("OP010Load")}});
    root[QStringLiteral("scenes")] = scenes;
    QJsonObject comm;
    // 夹具自洽：事件引用的设备必须在 devices 里声明（载入层做跨引用校验）。
    comm[QStringLiteral("devices")] = QJsonArray{
        QJsonObject{{QStringLiteral("name"), QStringLiteral("unused")},
                    {QStringLiteral("type"), QStringLiteral("TCP")},
                    {QStringLiteral("config"),
                     QJsonObject{{QStringLiteral("serverIp"), QStringLiteral("127.0.0.1")},
                                 {QStringLiteral("port"), 0}}}}};
    comm[QStringLiteral("receiveEvents")] = QJsonArray{};
    comm[QStringLiteral("sendEvents")] = QJsonArray{bad.toJson()};
    root[QStringLiteral("communication")] = comm;

    ProjectManager pm;
    QStringList notes;
    connect(&pm, &ProjectManager::loadNote, this,
            [&notes](const QString &text) { notes.append(text); });
    QList<FlowScene *> loaded;
    QVERIFY(pm.applyProjectJson(root, loaded));
    qDeleteAll(loaded);
    QVERIFY2(!notes.isEmpty(), "字节布局诊断必须走 loadNote");
    QVERIFY2(std::any_of(notes.cbegin(), notes.cend(), [](const QString &text) {
                 return text.contains(QStringLiteral("字节布局"));
             }), "诊断注记须说明是字节布局");
    cm->fromJson(backup);

    // 旧布局：无 version 键 → Legacy；用户在编辑器确认后仍不得把歧义布局升级为 v2
    auto legacyJson = bad.toJson();
    legacyJson.remove(QStringLiteral("layoutVersion"));
    QJsonArray legacyFields = legacyJson.value(QStringLiteral("fields")).toArray();
    QJsonObject legacyOverlap = legacyFields.at(1).toObject();
    legacyOverlap[QStringLiteral("fixedValue")] = 255;
    legacyFields[1] = legacyOverlap;
    legacyJson[QStringLiteral("fields")] = legacyFields;
    BytePackSendEvent legacyPack(QStringLiteral("OP010_LEGACY_PACK"), QStringLiteral("unused"));
    legacyPack.fromJson(legacyJson);
    QVERIFY(!legacyPack.packData(QVariant(0)).isEmpty());

    auto legacyEditJson = bad.toJson();
    legacyEditJson.remove(QStringLiteral("layoutVersion"));
    BytePackSendEvent legacy(QStringLiteral("OP010_LEGACY"), QStringLiteral("unused"));
    legacy.fromJson(legacyEditJson);
    QCOMPARE(legacy.property("vfpLayoutVersion").toInt(), 1);
    {
        SendEventEditDialog dialog(&legacy);
        int warnings = 0;
        QTimer closeWarning;
        connect(&closeWarning, &QTimer::timeout, &dialog, [&] {
            for (auto *widget : QApplication::topLevelWidgets()) {
                if (auto *box = qobject_cast<QMessageBox *>(widget)) { ++warnings; box->accept(); }
            }
        });
        closeWarning.start(1);
        QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
        QVERIFY(warnings > 0);
        QVERIFY(dialog.result() != QDialog::Accepted);
    }
    QCOMPARE(legacy.property("vfpLayoutVersion").toInt(), 1);
    QCOMPARE(legacy.toJson().contains(QStringLiteral("layoutVersion")), false);

    // 合法的新布局：确认后才写 v2
    BytePackSendEvent good(QStringLiteral("OP010_GOOD"), QStringLiteral("unused"));
    good.setProperty("vfpLayoutVersion", 2);
    BytePackField valid;
    valid.dataType = QStringLiteral("uint16");
    valid.length = 0;
    valid.absoluteOffset = true;
    valid.fixedValue = 42;
    good.clearFields();
    good.addField(valid);
    {
        SendEventEditDialog dialog(&good);
        QVERIFY(QMetaObject::invokeMethod(&dialog, "onAccept", Qt::DirectConnection));
        QVERIFY(dialog.result() == QDialog::Accepted);
    }
    QCOMPARE(good.toJson().value(QStringLiteral("layoutVersion")).toInt(), 2);
}

void ReliabilityRegressionTest::thresholdFailureClearsPriorRoundResults()
{
    OpencvThresholdNode node;
    node.init();
    node.setParam(QStringLiteral("binaryType"), 0);
    node.setInputImage(OpencvUtil::matToImage(cv::Mat(16, 16, CV_8UC1, cv::Scalar(200))));
    node.run();
    QVERIFY(node.getOutputImage().IsInitialized());
    QCOMPARE(node.getParam(QStringLiteral("foregroundPixels")).toInt(), 256);
    QVERIFY(node.getOutputData(1));
    QVERIFY(node.getOutputData(2));

    node.setInputImage(ImageFrame());
    node.run();
    QVERIFY(!node.getOutputImage().IsInitialized());
    QVERIFY(!node.getOutputData(0));
    QVERIFY(!node.getOutputData(1));
    QVERIFY(!node.getOutputData(2));
    QCOMPARE(node.getParam(QStringLiteral("foregroundPixels")).toInt(), 0);
    QCOMPARE(node.getParam(QStringLiteral("roiWidth")).toDouble(), 0.0);
    QVERIFY(!node.getParam(QStringLiteral("moduleStatus")).toBool());
    QCOMPARE(node.getParam(QStringLiteral("lastError")).toString(),
             QStringLiteral("二值化：未收到输入图像"));
}

QTEST_MAIN(ReliabilityRegressionTest)
#include "reliability_regression_test.moc"
