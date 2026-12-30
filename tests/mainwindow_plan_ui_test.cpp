// OP-024：MainWindow 真实菜单动作、多流程执行器开关与单次发起的 UI 冒烟。
// 使用专用 uiSmoke 构造分支建立 Engineer 内存会话，不读用户表、不弹登录/改密框；
// 不加载真实方案、不连接设备、不写业务 DB，仅创建空场景与执行器。
#include <QtTest>
#include <QAction>
#include <QDockWidget>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QSignalSpy>
#include <QDir>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QPointF>
#include <QPushButton>
#include <QImage>
#include <QScopeGuard>
#include <QPlainTextEdit>
#include <QTimer>
#include <QThread>
#include <QMutex>
#include <QWaitCondition>
#include <atomic>
#include <thread>

#include "MainWindow.h"
#include "MvsImageSourceNode.h"
#include "FlowExecutor.h"
#include "FlowExecutorToken.h"
#include "UiEventProfiler.h"
#include "PerformancePanel.h"
#include "FlowScene.h"
#include "DataObject.h"
#include "FormulaNode.h"
#include "GlobalVariableManager.h"
#include "GlobalTriggerManager.h"
#include "CommunicationNodeBase.h"
#include "HalconWindow.h"
#include "ModuleEditorDialog.h"
#include "RuntimeInterfaceView.h"
#include "RuntimeInterface.h"
#include "ExecutionStatusController.h"
#include "ProjectManager.h"
#include "ProjectPaths.h"
#include "SessionManager.h"
#include "AppDatabase.h"

namespace {

/// 让真实公式算子在求值前停在测试门内：界面可在同一轮执行中改参，
/// 从而确定性验证“本轮冻结、下一轮生效”，不靠固定 sleep 猜时序。
class BlockingFormulaNode final : public FormulaNode
{
public:
    std::atomic<bool> blockArmed{false};
    std::atomic<bool> entered{false};
    std::atomic<bool> releaseRequested{false};
    QMutex gateMutex;
    QWaitCondition gateCondition;
    QString expressionBeforeGate;
    QString expressionAfterGate;
    int previewGateBefore = -1;
    int previewGateAfter = -1;
    std::atomic<bool> gateTimedOut{false};

    void run(bool autoSwitch = true) override
    {
        if (blockArmed.load(std::memory_order_acquire)) {
            expressionBeforeGate = getParam(QStringLiteral("expression")).toString();
            previewGateBefore = getParam(QStringLiteral("previewGate")).toInt();
            entered.store(true, std::memory_order_release);
            QMutexLocker locker(&gateMutex);
            if (!releaseRequested.load(std::memory_order_acquire)) {
                if (!gateCondition.wait(&gateMutex, 15000))
                    gateTimedOut.store(true, std::memory_order_release);
            }
            expressionAfterGate = getParam(QStringLiteral("expression")).toString();
            previewGateAfter = getParam(QStringLiteral("previewGate")).toInt();
        }
        FormulaNode::run(autoSwitch);
    }

    void releaseGate()
    {
        releaseRequested.store(true, std::memory_order_release);
        QMutexLocker locker(&gateMutex);
        gateCondition.wakeAll();
    }
};

BlockingFormulaNode *adoptBlockingFormula(FlowScene *scene, int moduleId, const QString &expression)
{
    if (!scene)
        return nullptr;
    auto *node = new BlockingFormulaNode;
    node->setModuleId(moduleId);
    node->setName(QStringLiteral("同步取消%1").arg(moduleId));
    node->init();
    node->setProperty("vfpNodeTypeId", QStringLiteral("FormulaNode"));
    node->setParam(QStringLiteral("expression"), expression);
    scene->adoptNode(node, QPointF(moduleId % 10 * 160, 80));
    return node;
}

} // namespace

class MainWindowPlanUiTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanup();
    void cleanupTestCase();
    void menuActionTogglesAllExecutorsAndNewFlows();
    void realProjectPlanAndLegacyRoundsProduceSameValues();
    void bundledExampleRunsThroughRealUi();
    void openExampleMenuActionLoadsAndRuns();
    void staleRoundFromPreviousSceneBindingIsRejected();
    void lateRoundFromPreviousGenerationCannotOverwriteNewestRound();
    void lateNodeOutputFromPreviousGenerationCannotOverwriteNewestRound();
    void lateControlStopCannotOverrideNewRun();
    void restartDuringRoundFinalizationStartsNewSessionWithoutIdleTakeover();
    void finalizingRejectsStartWithVisibleReason();
    void startWithPendingSendDoesNotDeadlockOnError();
    void externalTriggerRejectionIsLoggedOnce();
    void backgroundRoundUpdatesSceneResultAndSwitchingRestoresIt();
    void nodeLivenessRequiresExecutorsOwnScene();
    void switchingTabsRestoresEachFlowsLastRound();
    void staleQueuedImagesCannotOverwriteNewerGeneration();
    void continuousEditSavePreviewInterleaveKeepsFrozenRoundAndOriginalText();
    void synchronousUpToCancellationSkipsTargetAndDownstream();
    void synchronousFromCancellationSkipsDownstreamAndNextRoundRecovers();
    void queuedSignalsAfterExecutorDestructionDoNotTouchUi();
    void queuedNodeDestructionIsRejectedBeforeDereference();
    void queuedImageSignalsAfterNodeDestructionCannotTouchNodeOrReplaceFrame();
    void localRunAllImagesHoldsExecutionGate();
    void concurrentOutOfOrderImageGenerationsAreFiltered();
    void realProjectSwitchRejectsStaleRoundAndKeepsNewFlowResult();
    void projectSwitchWithMultipleExecutorsDiscardsAllOldRounds();
    void savedProjectContextMenuRequestsExecuteOnlyRequestedSubgraph();
    void replayInspectionJsonlActionAndOutcomeCounters();
    void uiEventConsumerProfileIsOptInAndMeasuresRealWindowSlots();
    void uiEventConsumerProfileCoversExecutionErrorPath();
    void dockPanelsVisibleEvenWithHiddenSavedLayout();
    void runtimeTriggerNamedFlowStartsTargetExecutor();
    void runtimeActionTableStartsEveryExecRowInOrder();

private:
    // 构造函数是测试私有权限；直接在本友元测试类里 new/delete，避免 make_unique
    // 的 default_delete 不是友元导致访问失败。
    MainWindow *m_window = nullptr;
    std::unique_ptr<QTemporaryDir> m_settingsDir;
};

void MainWindowPlanUiTest::initTestCase()
{
    QCoreApplication::setOrganizationName(QStringLiteral("VisionFlowPlatform-Test"));
    QCoreApplication::setApplicationName(QStringLiteral("MainWindowPlanUiTest"));
    m_settingsDir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_settingsDir->isValid());
    // 所有 QSettings 落到临时 INI，避免污染操作者本机菜单/布局/恢复提示。
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDir->path());
    QSettings().setValue(QStringLiteral("flow/planDriven"), false);
    // 测试结束关闭窗口时不得弹“未保存修改”模态框。
    QSettings().setValue(QStringLiteral("recovery/promptOnClose"), false);
    QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), false);
    QSettings().setValue(QStringLiteral("recovery/autoSaveIntervalSec"), 0);
    QSettings().sync();
}

void MainWindowPlanUiTest::cleanup()
{
    if (m_window) {
        m_window->close();
        delete m_window;
        m_window = nullptr;
    }
    SessionManager::instance()->logout();
}

void MainWindowPlanUiTest::cleanupTestCase()
{
    // 配置目录必须活到所有用例结束：若在 cleanup() 里删除，QSettings 会丢失已写开关，
    // 下一用例重新使用“启动/关窗提示默认开启”，一旦存在恢复文件就会弹出模态框挂死。
    m_settingsDir.reset();
}

void MainWindowPlanUiTest::menuActionTogglesAllExecutorsAndNewFlows()
{
    QSettings().setValue(QStringLiteral("flow/planDriven"), false);
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QCOMPARE(m_window->flowSceneCountForDiagnostics(), 1);
    QVERIFY(m_window->planDrivenActionEnabledForDiagnostics());
    QVERIFY(!m_window->planDrivenActionCheckedForDiagnostics());

    // 首个执行器（可能是占位复用令牌）与新增的第二个流程都必须被菜单覆盖。
    QVERIFY(m_window->addFlowForUiSmoke());
    QCOMPARE(m_window->flowSceneCountForDiagnostics(), 2);
    const QVector<FlowExecutor *> before = m_window->registeredExecutorsForDiagnostics();
    QVERIFY(before.size() >= 2);
    for (FlowExecutor *executor : before)
        QVERIFY(!executor->planDrivenEnabled());

    QVERIFY(m_window->togglePlanDrivenActionForUiSmoke());
    QVERIFY(m_window->planDrivenActionCheckedForDiagnostics());
    QCOMPARE(QSettings().value(QStringLiteral("flow/planDriven")).toBool(), true);
    const QVector<FlowExecutor *> enabled = m_window->registeredExecutorsForDiagnostics();
    for (FlowExecutor *executor : enabled)
        QVERIFY2(executor->planDrivenEnabled(), "菜单开启后仍有执行器未应用计划内核");

    // 新建第三个流程：必须继承当前菜单状态，不能只在 executorForScene 的新令牌分支读取，
    // 也要覆盖“复用占位令牌”的路径（此处至少验证新流程后的全部已登记执行器）。
    QVERIFY(m_window->addFlowForUiSmoke());
    const QVector<FlowExecutor *> afterAdd = m_window->registeredExecutorsForDiagnostics();
    QVERIFY(afterAdd.size() >= 2);
    for (FlowExecutor *executor : afterAdd)
        QVERIFY(executor->planDrivenEnabled());

    QVERIFY(!m_window->togglePlanDrivenActionForUiSmoke());
    QCOMPARE(QSettings().value(QStringLiteral("flow/planDriven")).toBool(), false);
    const QVector<FlowExecutor *> disabled = m_window->registeredExecutorsForDiagnostics();
    for (FlowExecutor *executor : disabled)
        QVERIFY2(!executor->planDrivenEnabled(), "菜单关闭后仍有执行器停留在计划模式");
}

void MainWindowPlanUiTest::uiEventConsumerProfileIsOptInAndMeasuresRealWindowSlots()
{
    // OP-070 消费者侧：默认关闭；开启后真实 MainWindow 槽必须记录 emit→槽入口延迟与槽内处理耗时。
    QVERIFY2(!UiEventProfiler::isEnabled(), "UI 事件画像必须默认关闭");
    UiEventProfiler::reset();
    const auto restoreProfiler = qScopeGuard([] {
        UiEventProfiler::setEnabled(false);
        UiEventProfiler::reset();
    });

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    executor->setPlanDrivenEnabled(false);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);
    // 用本地图像源跑真实一轮：MainWindow 的 nodeExecuted / nodeOutputsUpdated /
    // imageAvailable / imageReady 四个消费者槽都会被队列投递到并计时。
    auto *source = scene->createNodeByTypeIdOrName(
        QStringLiteral("MvsImageSourceNode"), NodeBase::IMAGE_ACQUISITION,
        QStringLiteral("MVS图像源"));
    QVERIFY(source);
    scene->adoptNode(source, QPointF(0, 0));
    auto *imageSource = dynamic_cast<MvsImageSourceNode *>(source);
    QVERIFY(imageSource);
    QTemporaryDir images;
    QVERIFY(images.isValid());
    const QString imageFile = images.filePath(QStringLiteral("profile-frame.png"));
    QImage frame(64, 48, QImage::Format_Grayscale8);
    frame.fill(96);
    QVERIFY(frame.save(imageFile));
    QVERIFY(imageSource->addLocalImageFiles(QStringList{imageFile}));
    // 打开性能面板并绑定执行器，覆盖 nodeExecutionTime 的消费者槽计时接线。
    m_window->onOpenPerformancePanel();
    auto *perfPanel = m_window->findChild<PerformancePanel *>();
    QVERIFY(perfPanel);
    QCOMPARE(perfPanel->boundExecutor(), executor);

    // 关闭画像：真实执行一轮，槽照常处理，但不得留下样本、孤儿或待配对时间戳。
    {
        QSignalSpy offRounds(executor, &FlowExecutor::roundFinished);
        QVERIFY(m_window->triggerSingleShotForUiSmoke());
        QVERIFY(executor->wait(15000));
        QTRY_COMPARE(offRounds.size(), 1);
        QTRY_VERIFY(m_window->lastTypedRoundIdForDiagnostics() != 0);
        QCoreApplication::processEvents();
        const UiEventProfiler::Snapshot snap = UiEventProfiler::snapshot();
        QVERIFY2(snap.handle.isEmpty() && snap.latency.isEmpty() && snap.orphans.isEmpty()
                     && snap.droppedPending == 0,
                 "画像关闭时 MainWindow 槽不得产生任何样本/孤儿/丢弃计数");
    }

    // 开启画像：真实队列投递到 MainWindow 槽，样本按信号种类落到 nodeExecuted/nodeOutputsUpdated。
    UiEventProfiler::setEnabled(true);
    UiEventProfiler::reset();
    {
        QSignalSpy onRounds(executor, &FlowExecutor::roundFinished);
        QVERIFY(m_window->triggerSingleShotForUiSmoke());
        QVERIFY(executor->wait(15000));
        QTRY_COMPARE(onRounds.size(), 1);
        QTRY_VERIFY(!UiEventProfiler::snapshot().handle.isEmpty());
        QCoreApplication::processEvents();
        const UiEventProfiler::Snapshot snap = UiEventProfiler::snapshot();
        for (const char *kindText : {UiEventKinds::NodeExecuted,
                                     UiEventKinds::NodeExecutionTime,
                                     UiEventKinds::NodeOutputsUpdated,
                                     UiEventKinds::ImageAvailable,
                                     UiEventKinds::ImageReady}) {
            const QString kind = QString::fromLatin1(kindText);
            const PhaseProfileSummary handle =
                summarizePhaseProfile(snap.handle.value(kind));
            const PhaseProfileSummary latency =
                summarizePhaseProfile(snap.latency.value(kind));
            QVERIFY2(handle.calls >= 1,
                     qPrintable(QStringLiteral("MainWindow 槽未记录处理段：%1").arg(kind)));
            QVERIFY2(latency.calls == handle.calls,
                     qPrintable(QStringLiteral("延迟样本与槽处理样本数不一致：%1 handle=%2 latency=%3")
                                    .arg(kind).arg(handle.calls).arg(latency.calls)));
            QCOMPARE(snap.orphans.value(kind, quint64(0)), quint64(0));
            QVERIFY2(handle.meanUs >= 0.0 && latency.meanUs >= 0.0,
                     qPrintable(QStringLiteral("样本均值不得为负：%1").arg(kind)));
            qInfo().noquote() << QStringLiteral(
                "UI-PROFILE kind=%1 latency_calls=%2 mean_us=%3 p95_us=%4 max_us=%5 "
                "handle_calls=%6 mean_us=%7 p95_us=%8 max_us=%9")
                .arg(kind).arg(latency.calls).arg(latency.meanUs, 0, 'f', 1)
                .arg(latency.p95Us).arg(latency.maxUs)
                .arg(handle.calls).arg(handle.meanUs, 0, 'f', 1)
                .arg(handle.p95Us).arg(handle.maxUs);
        }
        QCOMPARE(snap.droppedPending, quint64(0));

        // OP-070 离线导出结构：真实 MainWindow 槽样本必须能进入 vfp-ui-profile-v1 JSON，
        // 且临时文件写入→读回解析后与内存对象一致。
        const QJsonObject profileJson = UiEventProfiler::snapshotToJson(snap);
        QCOMPARE(profileJson.value(QStringLiteral("schema")).toString(),
                 QStringLiteral("vfp-ui-profile-v1"));
        const QJsonObject profileKinds =
            profileJson.value(QStringLiteral("kinds")).toObject();
        QCOMPARE(profileKinds.size(), 6);
        const QJsonObject nodeExecutedEntry =
            profileKinds.value(QString::fromLatin1(UiEventKinds::NodeExecuted)).toObject();
        QVERIFY(nodeExecutedEntry.value(QStringLiteral("latency")).toObject()
                    .value(QStringLiteral("calls")).toInteger() >= 1);
        QVERIFY(nodeExecutedEntry.value(QStringLiteral("handle")).toObject()
                    .value(QStringLiteral("calls")).toInteger() >= 1);

        const QByteArray profileBytes =
            QJsonDocument(profileJson).toJson(QJsonDocument::Indented);
        const QString tempProfilePath = images.filePath(QStringLiteral("ui_profile.json"));
        QFile tempFile(tempProfilePath);
        QVERIFY2(tempFile.open(QIODevice::WriteOnly | QIODevice::Truncate),
                 qPrintable(tempFile.errorString()));
        QCOMPARE(tempFile.write(profileBytes), qint64(profileBytes.size()));
        tempFile.close();
        QFile readBack(tempProfilePath);
        QVERIFY2(readBack.open(QIODevice::ReadOnly), qPrintable(readBack.errorString()));
        QJsonParseError exportError{};
        const QJsonDocument exportedDoc =
            QJsonDocument::fromJson(readBack.readAll(), &exportError);
        QCOMPARE(exportError.error, QJsonParseError::NoError);
        QCOMPARE(exportedDoc.object(), profileJson);

        // 可选外部导出：VFP_UI_PROFILE_JSON 指向目标文件时同时落盘（离线可复核）。
        const QString exportPath = qEnvironmentVariable("VFP_UI_PROFILE_JSON");
        if (!exportPath.isEmpty()) {
            QFile exportFile(exportPath);
            QVERIFY2(exportFile.open(QIODevice::WriteOnly | QIODevice::Truncate),
                     qPrintable(QStringLiteral("无法写 UI 画像导出文件 %1：%2")
                                    .arg(exportPath, exportFile.errorString())));
            QCOMPARE(exportFile.write(profileBytes), qint64(profileBytes.size()));
            exportFile.close();
            qInfo().noquote() << QStringLiteral("UI-PROFILE exported=%1 bytes=%2")
                                     .arg(exportPath).arg(profileBytes.size());
        }
    }
}

void MainWindowPlanUiTest::uiEventConsumerProfileCoversExecutionErrorPath()
{
    // OP-070 消费者侧：用真实参数订阅缺失触发 FlowExecutor::timedEmit(ExecutionError)，
    // 验证 MainWindow 的 executionError 消费槽也记录 emit→槽入口延迟与槽内处理耗时。
    QVERIFY2(!UiEventProfiler::isEnabled(), "UI 事件画像必须默认关闭");
    const auto restoreProfiler = qScopeGuard([] {
        UiEventProfiler::setEnabled(false);
        UiEventProfiler::reset();
    });
    UiEventProfiler::setEnabled(false);
    UiEventProfiler::reset();

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);
    auto *node = adoptBlockingFormula(scene, 7721, QStringLiteral("1"));
    QVERIFY(node);
    // 订阅一个不存在的数字模块：executeNode 内走参数订阅校验失败分支并 emit executionError。
    node->setParam(QStringLiteral("__sub__expression"), QStringLiteral("{987654321.value}"));

    UiEventProfiler::setEnabled(true);
    UiEventProfiler::reset();
    QSignalSpy errorSpy(executor, &FlowExecutor::executionError);
    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QVERIFY(executor->wait(15000));
    QTRY_VERIFY(errorSpy.count() >= 1);
    QTRY_VERIFY(UiEventProfiler::snapshot().handle.contains(
        QString::fromLatin1(UiEventKinds::ExecutionError)));
    QCoreApplication::processEvents();

    const UiEventProfiler::Snapshot snap = UiEventProfiler::snapshot();
    const QString kind = QString::fromLatin1(UiEventKinds::ExecutionError);
    const PhaseProfileSummary handle = summarizePhaseProfile(snap.handle.value(kind));
    const PhaseProfileSummary latency = summarizePhaseProfile(snap.latency.value(kind));
    QVERIFY2(handle.calls >= 1, "executionError 消费槽未记录处理段");
    QVERIFY2(latency.calls == handle.calls,
             qPrintable(QStringLiteral("executionError 延迟样本与槽处理样本数不一致：handle=%1 latency=%2")
                            .arg(handle.calls).arg(latency.calls)));
    QCOMPARE(snap.orphans.value(kind, quint64(0)), quint64(0));
    QCOMPARE(snap.droppedPending, quint64(0));
    QVERIFY2(handle.meanUs >= 0.0 && latency.meanUs >= 0.0,
             "executionError 样本均值不得为负");
    qInfo().noquote() << QStringLiteral(
        "UI-PROFILE kind=executionError latency_calls=%1 mean_us=%2 p95_us=%3 max_us=%4 "
        "handle_calls=%5 mean_us=%6 p95_us=%7 max_us=%8")
        .arg(latency.calls).arg(latency.meanUs, 0, 'f', 1)
        .arg(latency.p95Us).arg(latency.maxUs)
        .arg(handle.calls).arg(handle.meanUs, 0, 'f', 1)
        .arg(handle.p95Us).arg(handle.maxUs);
}

void MainWindowPlanUiTest::realProjectPlanAndLegacyRoundsProduceSameValues()
{
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    const QString sourceProject = QFileInfo(QStringLiteral(SRC_DIR),
        QStringLiteral("tests/fixtures/w1/project.vfp")).absoluteFilePath();
    const QString sourceImage = QFileInfo(QStringLiteral(SRC_DIR),
        QStringLiteral("tests/fixtures/w1/input-ok.pgm")).absoluteFilePath();
    const QString project = workspace.filePath(QStringLiteral("project.vfp"));
    const QString image = workspace.filePath(QStringLiteral("input-ok.pgm"));
    QVERIFY(QFile::copy(sourceProject, project));
    QVERIFY(QFile::copy(sourceImage, image));

    const QString previousAnchor = ProjectPaths::currentSchemeFilePath();
    const auto restoreAnchor = qScopeGuard([previousAnchor] {
        ProjectPaths::setCurrentSchemeFilePath(previousAnchor);
    });
    ProjectPaths::setCurrentSchemeFilePath(project);

    // 设置项在用例结束后恢复：否则后续用例隐式继承计划内核，单独运行与整套运行语义不同。
    const QVariant previousPlanDriven = QSettings().value(QStringLiteral("flow/planDriven"));
    const QVariant previousRecoveryPrompt =
        QSettings().value(QStringLiteral("recovery/promptOnStartup"));
    const auto restoreSettings = qScopeGuard([previousPlanDriven, previousRecoveryPrompt] {
        QSettings().setValue(QStringLiteral("flow/planDriven"), previousPlanDriven);
        QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), previousRecoveryPrompt);
    });
    QSettings().setValue(QStringLiteral("flow/planDriven"), true);
    QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), false);
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    // showEvent 的首次启动检查排在事件队列里；先排空，避免恢复模态框与本轮执行交错。
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QVERIFY2(m_window->loadProjectForUiSmoke(project), "UI 加载 W1 工程失败");
    QCOMPARE(m_window->flowSceneCountForDiagnostics(), 1);
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    QVERIFY(executor->planDrivenEnabled());

    QSignalSpy rounds(executor, &FlowExecutor::roundFinished);
    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QVERIFY(executor->wait(15000));
    QTRY_VERIFY(!rounds.isEmpty());
    // roundFinished 到 MainWindow 的排队回调可能晚于 QSignalSpy 被观察到，轮询最终值。
    QTRY_COMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                     .value(QStringLiteral("3.maxBlobArea")).toInt(), 12);
    QCOMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                 .value(QStringLiteral("3.blobCount")).toInt(), 1);
    QVERIFY(m_window->lastTypedRoundAlgorithmPassedForDiagnostics());
    QVERIFY2(m_window->activePlanDiagnosticForDiagnostics()
                 .startsWith(QStringLiteral("planVersion=1")),
             qPrintable(m_window->activePlanDiagnosticForDiagnostics()));

    // 同一真实 UI 动作关闭计划内核，再跑一轮；值必须一致且诊断不再冒充计划编译。
    QVERIFY(!m_window->togglePlanDrivenActionForUiSmoke());
    QVERIFY(!executor->planDrivenEnabled());
    QSignalSpy legacyRounds(executor, &FlowExecutor::roundFinished);
    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QVERIFY(executor->wait(15000));
    QTRY_VERIFY(!legacyRounds.isEmpty());
    QTRY_COMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                     .value(QStringLiteral("3.maxBlobArea")).toInt(), 12);
    QCOMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                 .value(QStringLiteral("3.blobCount")).toInt(), 1);
    QVERIFY(m_window->lastTypedRoundAlgorithmPassedForDiagnostics());
}

// OP-054 示例工程验收（UI 真路径）：examples/ 里的内置示例经真实 MainWindow 加载，
// 在真实执行器上跑一轮；值与图像内容独立复算（16×12 图中央 6×4 白块 = 24 像素、1 个 Blob）。
void MainWindowPlanUiTest::bundledExampleRunsThroughRealUi()
{
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    const QString sourceExample = QFileInfo(QStringLiteral(SRC_DIR),
        QStringLiteral("examples/opencv_basics.vfp")).absoluteFilePath();
    const QString sourceImage = QFileInfo(QStringLiteral(SRC_DIR),
        QStringLiteral("examples/opencv_basics.pgm")).absoluteFilePath();
    QVERIFY2(QFileInfo::exists(sourceExample), qPrintable(sourceExample));
    const QString project = workspace.filePath(QStringLiteral("opencv_basics.vfp"));
    const QString image = workspace.filePath(QStringLiteral("opencv_basics.pgm"));
    QVERIFY(QFile::copy(sourceExample, project));
    QVERIFY(QFile::copy(sourceImage, image));

    const QString previousAnchor = ProjectPaths::currentSchemeFilePath();
    const auto restoreAnchor = qScopeGuard([previousAnchor] {
        ProjectPaths::setCurrentSchemeFilePath(previousAnchor);
    });
    ProjectPaths::setCurrentSchemeFilePath(project);

    const QVariant previousPlanDriven = QSettings().value(QStringLiteral("flow/planDriven"));
    const QVariant previousRecoveryPrompt =
        QSettings().value(QStringLiteral("recovery/promptOnStartup"));
    const auto restoreSettings = qScopeGuard([previousPlanDriven, previousRecoveryPrompt] {
        QSettings().setValue(QStringLiteral("flow/planDriven"), previousPlanDriven);
        QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), previousRecoveryPrompt);
    });
    QSettings().setValue(QStringLiteral("flow/planDriven"), true);
    QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), false);

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QVERIFY2(m_window->loadProjectForUiSmoke(project), "UI 加载示例工程失败");
    QCOMPARE(m_window->flowSceneCountForDiagnostics(), 1);
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);

    QSignalSpy rounds(executor, &FlowExecutor::roundFinished);
    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QVERIFY(executor->wait(15000));
    QTRY_VERIFY(!rounds.isEmpty());
    QTRY_COMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                     .value(QStringLiteral("3.maxBlobArea")).toInt(), 24);
    QCOMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                 .value(QStringLiteral("3.blobCount")).toInt(), 1);
    QVERIFY(m_window->lastTypedRoundAlgorithmPassedForDiagnostics());
}

// OP-054 示例工程验收（菜单真动作）：examples/ 放在当前工作目录下，
// 触发真实「打开示例方案」动作 ⇒ bundledExamplePath() 命中并载入，再跑一轮核对真值。
void MainWindowPlanUiTest::openExampleMenuActionLoadsAndRuns()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("examples")));
    const QStringList names = {QStringLiteral("opencv_basics.vfp"),
                               QStringLiteral("opencv_basics.pgm")};
    for (const QString &name : names) {
        const QString src = QFileInfo(QStringLiteral(SRC_DIR),
            QStringLiteral("examples/") + name).absoluteFilePath();
        QVERIFY2(QFile::copy(src, QDir(dir.path()).filePath(QStringLiteral("examples/") + name)),
                 qPrintable(src));
    }

    const QVariant previousPlanDriven = QSettings().value(QStringLiteral("flow/planDriven"));
    const QVariant previousRecoveryPrompt =
        QSettings().value(QStringLiteral("recovery/promptOnStartup"));
    const auto restoreSettings = qScopeGuard([previousPlanDriven, previousRecoveryPrompt] {
        QSettings().setValue(QStringLiteral("flow/planDriven"), previousPlanDriven);
        QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), previousRecoveryPrompt);
    });
    QSettings().setValue(QStringLiteral("flow/planDriven"), true);
    QSettings().setValue(QStringLiteral("recovery/promptOnStartup"), false);

    // bundledExamplePath() 会查当前目录下的 examples/，而「打开示例」动作的可用性在
    // 建菜单时就要用它判定 ⇒ 必须在构造 MainWindow 之前切到示例目录。触发（含同步载入）
    // 结束后立刻恢复，避免影响其它用例的相对路径解析。
    const QString previousCwd = QDir::currentPath();
    const auto restoreCwd = qScopeGuard([previousCwd] { QDir::setCurrent(previousCwd); });
    QDir::setCurrent(dir.path());

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QCoreApplication::processEvents();
    QTest::qWait(20);

    // uiSmoke 会话若仍用出厂口令会打开写闸，「打开示例」随写操作一起被禁用。
    // 本用例只验示例发现/载入/执行，不动口令，因此显式解闸并在结束时恢复。
    SessionManager *session = SessionManager::instance();
    const bool wasBlocked = session->writesBlocked();
    const auto restoreGate = qScopeGuard([session, wasBlocked] {
        session->setWritesBlocked(wasBlocked);
    });
    session->setWritesBlocked(false);

    QVERIFY2(!m_window->bundledExamplePathForDiagnostics().isEmpty(),
             "示例发现为空：菜单项会置灰");
    QVERIFY2(m_window->triggerOpenExampleForUiSmoke(), "「打开示例方案」动作不可用");
    QDir::setCurrent(previousCwd);

    QCOMPARE(m_window->flowSceneCountForDiagnostics(), 1);
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);

    QSignalSpy rounds(executor, &FlowExecutor::roundFinished);
    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QVERIFY(executor->wait(15000));
    QTRY_VERIFY(!rounds.isEmpty());
    QTRY_COMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                     .value(QStringLiteral("3.maxBlobArea")).toInt(), 24);
    QCOMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                 .value(QStringLiteral("3.blobCount")).toInt(), 1);
    QVERIFY(m_window->lastTypedRoundAlgorithmPassedForDiagnostics());
}

void MainWindowPlanUiTest::staleRoundFromPreviousSceneBindingIsRejected()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *firstScene = executor->flowScene();
    QVERIFY(firstScene);
    const quint64 firstGeneration = executor->sceneBindingGeneration();
    QVERIFY(firstGeneration > 0);

    FlowRoundSnapshot stale;
    stale.flowName = QStringLiteral("old-project");
    stale.sequence = 41;
    stale.sceneBindingGeneration = firstGeneration;
    stale.algorithmPassed = true;
    stale.passed = true;
    stale.roundResult = vfp::domain::makeRoundResultFromPayload(
        QStringLiteral("old-project#41"), 41, stale.flowName, true, false,
        {{QStringLiteral("3.maxBlobArea"), 999}});
    stale.roundResult.finalPassed = true;

    // 模拟“事件已从 worker 发出，但 GUI 尚未消费；此时已切换/加载另一工程”。
    // 同一场景的重复绑定不递增代次，只有真正改绑才使旧快照失效。
    QCOMPARE(executor->sceneBindingGeneration(), firstGeneration);
    m_window->injectQueuedRoundForUiSmoke(stale);
    QCoreApplication::processEvents();
    QTRY_COMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(41));

    m_window->clearTypedRoundForUiSmoke();
    FlowScene secondScene;
    executor->setFlowScene(&secondScene);
    const quint64 secondGeneration = executor->sceneBindingGeneration();
    QVERIFY(secondGeneration > firstGeneration);
    m_window->injectQueuedRoundForUiSmoke(stale);
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(0));
    QVERIFY(m_window->lastTypedRoundValuesForDiagnostics().isEmpty());

    FlowRoundSnapshot current = stale;
    current.sequence = 42;
    current.sceneBindingGeneration = secondGeneration;
    current.roundResult = vfp::domain::makeRoundResultFromPayload(
        QStringLiteral("new-project#42"), 42, QStringLiteral("new-project"), true, false,
        {{QStringLiteral("3.maxBlobArea"), 12}});
    m_window->injectQueuedRoundForUiSmoke(current);
    QTRY_COMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(42));
    QCOMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                 .value(QStringLiteral("3.maxBlobArea")).toInt(), 12);

    executor->setFlowScene(nullptr);
    m_window->clearTypedRoundForUiSmoke();
    FlowRoundSnapshot unbound = current;
    unbound.sequence = 43;
    unbound.sceneBindingGeneration = executor->sceneBindingGeneration();
    m_window->injectQueuedRoundForUiSmoke(unbound);
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(0));
}

void MainWindowPlanUiTest::lateRoundFromPreviousGenerationCannotOverwriteNewestRound()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);
    auto *node = adoptBlockingFormula(scene, 7641, QStringLiteral("51"));
    QVERIFY(node);

    // 两次同步局部重算推进真实执行代次；这里不启动 worker，避免真实轮末事件干扰
    // “新轮已消费、旧轮后到”的确定性顺序。
    executor->executeUpTo(node);
    const quint64 oldGeneration = executor->executionGeneration();
    QVERIFY(oldGeneration > 0);
    executor->executeUpTo(node);
    const quint64 newGeneration = executor->executionGeneration();
    QVERIFY(newGeneration > oldGeneration);

    const auto makeSnapshot = [executor](quint64 generation, quint64 sequence, double value) {
        FlowRoundSnapshot snapshot;
        snapshot.flowName = QStringLiteral("cross-round");
        snapshot.sequence = sequence;
        snapshot.sceneBindingGeneration = executor->sceneBindingGeneration();
        snapshot.executionGeneration = generation;
        snapshot.passed = true;
        snapshot.algorithmPassed = true;
        snapshot.roundResult = vfp::domain::makeRoundResultFromPayload(
            QStringLiteral("cross-round#%1").arg(sequence), sequence, snapshot.flowName,
            true, false, {{QStringLiteral("7641.value"), value}});
        return snapshot;
    };

    // 按序到达的旧轮可以先显示，随后由新轮覆盖；不能因为 worker 已前进就丢弃
    // 全部积压轮次，否则连续运行时结果面板可能长期不更新。
    m_window->injectQueuedRoundForUiSmoke(makeSnapshot(oldGeneration, 7641, 101.0));
    QTRY_COMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(7641));
    m_window->injectQueuedRoundForUiSmoke(makeSnapshot(newGeneration, 7642, 202.0));
    QTRY_COMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(7642));

    // 同一场景、同一执行代次也不能让上一会话的轮末混入新会话。
    FlowRoundSnapshot oldSession = makeSnapshot(newGeneration, 7646, 206.0);
    oldSession.sessionGeneration = executor->sessionGeneration() + 100;
    m_window->injectQueuedRoundForUiSmoke(oldSession);
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(7642));

    // 新轮已被 UI 接受后，旧轮才到达：连接水位必须拒绝，不能覆盖最近结果。
    const quint64 dropsBefore = m_window->staleRoundEventDroppedForDiagnostics();
    m_window->injectQueuedRoundForUiSmoke(makeSnapshot(oldGeneration, 7644, 104.0));
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(7642));
    QCOMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                 .value(QStringLiteral("7641.value")).toDouble(), 202.0);
    QCOMPARE(m_window->staleRoundEventDroppedForDiagnostics(), dropsBefore + 1);

    // 同一代次可能有多个来源的手工/兼容事件，不能被“已接受代次”误杀；
    // sequence 仅作诊断，不替代执行代次。
    m_window->injectQueuedRoundForUiSmoke(makeSnapshot(newGeneration, 7643, 203.0));
    QTRY_COMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(7643));
    // 0 代次只是旧手工快照的兼容例外，且仅在水位为空时成立：
    // 已接受真实代次后，0 无法证明更新，必须拒绝而不是回盖最新轮。
    const quint64 legacyDropsBefore = m_window->staleRoundEventDroppedForDiagnostics();
    FlowRoundSnapshot legacyZero = makeSnapshot(0, 7640, 100.0);
    m_window->injectQueuedRoundForUiSmoke(legacyZero);
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(7643));
    QCOMPARE(m_window->staleRoundEventDroppedForDiagnostics(), legacyDropsBefore + 1);
}

void MainWindowPlanUiTest::lateNodeOutputFromPreviousGenerationCannotOverwriteNewestRound()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);
    auto *node = adoptBlockingFormula(scene, 7651, QStringLiteral("61"));
    QVERIFY(node);

    executor->executeUpTo(node);
    const quint64 oldGeneration = executor->executionGeneration();
    QSignalSpy outputSpy(executor, &FlowExecutor::nodeOutputsUpdated);
    QSignalSpy executedSpy(executor, &FlowExecutor::nodeExecuted);
    executor->executeUpTo(node);
    const quint64 newGeneration = executor->executionGeneration();
    QVERIFY(oldGeneration > 0);
    QVERIFY(newGeneration > oldGeneration);
    QCOMPARE(outputSpy.size(), 1);
    QCOMPARE(outputSpy.at(0).at(4).toULongLong(), newGeneration);
    QCOMPARE(executedSpy.size(), 1);
    QCOMPARE(executedSpy.at(0).at(2).toULongLong(), newGeneration);

    const auto emitQueuedOutput = [executor, node](quint64 generation, double value) {
        QVariantMap vars;
        vars.insert(QStringLiteral("value"), value);
        return QMetaObject::invokeMethod(
            executor, "nodeOutputsUpdated", Qt::QueuedConnection,
            Q_ARG(QPointer<NodeBase>, QPointer<NodeBase>(node)), Q_ARG(bool, true),
            Q_ARG(qint64, 1), Q_ARG(QVariantMap, vars), Q_ARG(quint64, generation));
    };

    // executeUpTo 在 GUI 线程同步执行，真实新代次反馈已经进入并更新模块变量；
    // 此后旧代次事件才到，必须由连接水位拒绝，不能覆盖新模块变量。
    QCOMPARE(m_window->m_lastModuleVars.value(7651)
                 .value(QStringLiteral("value")).toDouble(), 61.0);
    const quint64 dropsBefore = m_window->staleNodeEventDroppedForDiagnostics();
    QVERIFY(emitQueuedOutput(oldGeneration, 101.0));
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(m_window->m_lastModuleVars.value(7651)
                 .value(QStringLiteral("value")).toDouble(), 61.0);
    QCOMPARE(m_window->staleNodeEventDroppedForDiagnostics(), dropsBefore + 1);

    QVERIFY(emitQueuedOutput(newGeneration, 202.0));
    QTRY_COMPARE(m_window->m_lastModuleVars.value(7651)
                     .value(QStringLiteral("value")).toDouble(), 202.0);
    QVERIFY(emitQueuedOutput(oldGeneration, 101.0));
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(m_window->m_lastModuleVars.value(7651)
                 .value(QStringLiteral("value")).toDouble(), 202.0);
    QCOMPARE(m_window->staleNodeEventDroppedForDiagnostics(), dropsBefore + 2);
}

void MainWindowPlanUiTest::lateControlStopCannotOverrideNewRun()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);
    auto *node = adoptBlockingFormula(scene, 7671, QStringLiteral("71"));
    QVERIFY(node);
    QVERIFY(m_window->m_execStatus);

    QSignalSpy sessionEnded(executor, &FlowExecutor::executionSessionEnded);
    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QVERIFY(executor->wait(15000));
    QTRY_COMPARE(sessionEnded.size(), 1);
    const quint64 currentSession = executor->sessionGeneration();
    QVERIFY(currentSession > 0);
    QCOMPARE(sessionEnded.at(0).at(0).toULongLong(), currentSession);
    // 排空首轮所有 GUI 事件，避免上一轮 finished/sessionEnded 与第二轮启动交错。
    QCoreApplication::processEvents();
    QTest::qWait(30);
    QCoreApplication::processEvents();
    QCOMPARE(m_window->m_execStatus->stateText(), QStringLiteral("状态: 空闲"));

    // 启动第二个真实会话并阻塞在节点内；第一会话的 stopped 此时才排队到达。
    node->blockArmed.store(true, std::memory_order_release);
    // 断言失败时也必须放行 worker，否则析构关闭窗口/场景会与阻塞线程竞态。
    auto releaseGuard = qScopeGuard([node] { node->releaseGate(); });
    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QTRY_VERIFY(node->entered.load(std::memory_order_acquire));
    const quint64 secondSession = executor->sessionGeneration();
    QVERIFY(secondSession > currentSession);
    // worker 进入节点不代表 GUI 已消费排队中的 executionStarted，等待状态栏真正切到运行中再注入旧代次 stopped
    QTRY_COMPARE(m_window->m_execStatus->stateText(), QStringLiteral("状态: 运行中"));
    QMetaObject::invokeMethod(executor, "executionStopped", Qt::QueuedConnection,
                               Q_ARG(quint64, currentSession));
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(m_window->m_execStatus->stateText(), QStringLiteral("状态: 运行中"));
    node->releaseGate();
    releaseGuard.dismiss();
    QVERIFY(executor->wait(15000));
}

void MainWindowPlanUiTest::restartDuringRoundFinalizationStartsNewSessionWithoutIdleTakeover()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);
    auto *node = adoptBlockingFormula(scene, 7681, QStringLiteral("81"));
    QVERIFY(node);

    QMutex gateMutex;
    QWaitCondition gateCondition;
    bool gateReleased = false;
    std::atomic<bool> restartScheduled{false};
    std::atomic<bool> restartAttempted{false};
    std::atomic<bool> restartAccepted{false};
    std::atomic<quint64> secondSession{0};
    quint64 firstSession = 0;
    QSignalSpy roundSpy(executor, &FlowExecutor::roundFinished);

    const auto finishHandle = connect(
        executor, &FlowExecutor::executionFinished, this,
        [&](quint64 session) {
            if (restartScheduled.exchange(true))
                return;
            firstSession = session;
            // worker 停在轮末信号返回后；GUI 事件循环执行 stop+start，再释放此门。
            QTimer::singleShot(0, m_window, [&] {
                executor->stopExecution();
                restartAttempted.store(true);
                restartAccepted.store(m_window->triggerStartActionAndCheckStartedForUiSmoke(),
                                      std::memory_order_release);
                QMutexLocker locker(&gateMutex);
                gateReleased = true;
                gateCondition.wakeAll();
            });
            QMutexLocker locker(&gateMutex);
            if (!gateReleased)
                gateCondition.wait(&gateMutex, 15000);
        }, Qt::DirectConnection);
    const auto releaseFinishGate = qScopeGuard([&] {
        {
            QMutexLocker locker(&gateMutex);
            gateReleased = true;
        }
        gateCondition.wakeAll();
    });

    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QTRY_VERIFY_WITH_TIMEOUT(restartAttempted.load(std::memory_order_acquire), 5000);
    QVERIFY(restartAccepted.load(std::memory_order_acquire));
    QVERIFY(executor->wait(15000));
    QCoreApplication::processEvents();
    QTest::qWait(30);
    QCoreApplication::processEvents();

    QVERIFY(firstSession > 0);
    QVERIFY(executor->sessionGeneration() > firstSession);
    QTRY_VERIFY_WITH_TIMEOUT(roundSpy.count() >= 2, 5000);
    const auto firstRound = qvariant_cast<FlowRoundSnapshot>(roundSpy.at(0).at(0));
    const auto secondRound = qvariant_cast<FlowRoundSnapshot>(roundSpy.at(1).at(0));
    QCOMPARE(firstRound.sessionGeneration, firstSession);
    QVERIFY(secondRound.sessionGeneration > firstSession);
    QCOMPARE(secondRound.sessionGeneration, executor->sessionGeneration());
    secondSession.store(secondRound.sessionGeneration, std::memory_order_release);
    QVERIFY(secondSession.load() > firstSession);
    QCOMPARE(m_window->m_execStatus->stateText(), QStringLiteral("状态: 空闲"));
    QVERIFY2(!m_window->logTextForUiSmoke().contains(QStringLiteral("流程尚未启动")),
             qPrintable(m_window->logTextForUiSmoke()));
    QObject::disconnect(finishHandle);
}

void MainWindowPlanUiTest::finalizingRejectsStartWithVisibleReason()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);
    QVERIFY(adoptBlockingFormula(scene, 7691, QStringLiteral("91")));

    std::atomic<bool> finalizingEntered{false};
    std::atomic<bool> releaseFinalizing{false};
    QMutex finalizingMutex;
    QWaitCondition finalizingCondition;
    const auto endedHandle = connect(
        executor, &FlowExecutor::executionSessionEnded, this,
        [&](quint64) {
            finalizingEntered.store(true, std::memory_order_release);
            QMutexLocker locker(&finalizingMutex);
            if (!releaseFinalizing.load(std::memory_order_acquire))
                finalizingCondition.wait(&finalizingMutex, 5000);
        }, Qt::DirectConnection);
    const auto releaseGate = qScopeGuard([&] {
        {
            QMutexLocker locker(&finalizingMutex);
            releaseFinalizing.store(true, std::memory_order_release);
        }
        finalizingCondition.wakeAll();
    });

    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QTRY_VERIFY_WITH_TIMEOUT(finalizingEntered.load(std::memory_order_acquire), 15000);

    // worker 已选择退出但尚未返回：此时启动必须明确拒绝，不能只写内部错误或静默无反应。
    const quint64 before = executor->sessionGeneration();
    m_window->triggerStartActionForUiSmoke();
    QCOMPARE(executor->sessionGeneration(), before);
    QCOMPARE(executor->lastStartRejectionReason(),
             QStringLiteral("worker 正在完成最终退出，请在退出后重新启动"));
    QVERIFY(m_window->logTextForUiSmoke().contains(QStringLiteral("流程尚未启动")));
    QVERIFY(m_window->logTextForUiSmoke().contains(QStringLiteral("最终退出")));

    // 同一 finalizing 窗口的外部触发也必须拿到本次调用的具体原因，不得排队或推进会话。
    QString externalReason;
    QVERIFY(!executor->requestExternalRound(&externalReason));
    QCOMPARE(externalReason, QStringLiteral("worker 正在完成最终退出，请在退出后重新启动"));
    QCOMPARE(executor->lastExternalRoundRejectionReason(), externalReason);
    QCOMPARE(executor->sessionGeneration(), before);

    {
        QMutexLocker locker(&finalizingMutex);
        releaseFinalizing.store(true, std::memory_order_release);
        finalizingCondition.wakeAll();
    }
    QVERIFY(executor->wait(15000));
    QObject::disconnect(endedHandle);

    // run() 返回后必须允许正常重启，不能让 finalizing 标志把后续启动永久拒绝。
    QVERIFY(m_window->triggerStartActionAndCheckStartedForUiSmoke());
    executor->stopExecution();
    QVERIFY(executor->wait(15000));
}

void MainWindowPlanUiTest::startWithPendingSendDoesNotDeadlockOnError()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    executor->setFlowMode(FlowMode::SoftwareTrigger);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);
    NodeBase *delay = scene->createNode(NodeBase::LOGIC, QPointF(80, 80),
                                        QStringLiteral("Delay"));
    QVERIFY(delay);
    delay->setParam(QStringLiteral("delayMs"), 10);
    // 同场景幂等重绑会刷新节点归属；不会重置图或启动执行。
    executor->setFlowScene(scene);
    const auto runContext = delay->ownerContext();
    QVERIFY(runContext);

    // 不经过真实通信设备，只占用本执行器上下文的发送排空计数。
    // guard 必须在执行器/场景销毁前释放，且中途不能用 QVERIFY 直接跳过清理。
    auto pendingSend = CommunicationNodeBase::reserveSend(runContext);
    QVERIFY(pendingSend);
    const auto releaseSend = qScopeGuard([&pendingSend] { pendingSend.reset(); });
    QCOMPARE(CommunicationNodeBase::pendingSendCount(runContext.get()), 1);

    QSignalSpy finishedSpy(executor, &FlowExecutor::executionFinished);
    const quint64 sessionBefore = executor->sessionGeneration();
    QElapsedTimer startTimer;
    startTimer.start();
    m_window->triggerStartActionForUiSmoke();
    QVERIFY2(startTimer.elapsed() < 1000,
             "GUI 启动在轮首排空错误信号中发生锁重入/阻塞");
    // 不假设单节点此刻仍在运行：只判别启动已受理，且超时错误对操作员可见。
    QVERIFY(executor->sessionGeneration() > sessionBefore);
    QVERIFY(m_window->logTextForUiSmoke().contains(QStringLiteral("轮首发送排空超时")));

    // 继续占住发送到轮末：worker 的 2000ms 排空超时会留下 deferred 标记。
    // 此时 GUI 外部触发必须走“拒绝但不得持锁发错误”的同一安全路径。
    QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(executor->getState() == ExecutionState::Idle, 5000);

    QElapsedTimer deferredStartTimer;
    deferredStartTimer.start();
    QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::DeferredRejected);
    QVERIFY2(deferredStartTimer.elapsed() < 1000,
             "GUI 手动启动在 deferred 排空错误信号中发生锁重入/阻塞");
    QVERIFY(executor->lastStartRejectionReason().contains(
        QStringLiteral("上一轮通信发送仍未排空")));

    QString externalReason;
    QElapsedTimer externalTimer;
    externalTimer.start();
    QVERIFY(!executor->requestExternalRound(&externalReason));
    QVERIFY2(externalTimer.elapsed() < 1000,
             "GUI 外部触发在 deferred 排空错误信号中发生锁重入/阻塞");
    QVERIFY(externalReason.contains(QStringLiteral("上一轮通信发送仍未排空")));

    pendingSend->complete();
    pendingSend.reset();
    executor->stopExecution();
    QVERIFY(executor->wait(10000));
}

void MainWindowPlanUiTest::externalTriggerRejectionIsLoggedOnce()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QVERIFY(m_window->addFlowForUiSmoke());   // 第二个执行器不得造成重复日志连接。
    auto *gtm = GlobalTriggerManager::instance();
    QSignalSpy rejectedSpy(gtm, &GlobalTriggerManager::triggerRejected);

    emit gtm->triggerRejected(QStringLiteral("流程A"), QStringLiteral("GO_X"),
                              QStringLiteral("待补跑队列已满"));
    QTRY_COMPARE(rejectedSpy.count(), 1);
    const QString log = m_window->logTextForUiSmoke();
    QCOMPARE(log.count(QStringLiteral("外部触发未受理")), 1);
    QVERIFY(log.contains(QStringLiteral("GO_X")));
    QVERIFY(log.contains(QStringLiteral("流程A")));
    QVERIFY(log.contains(QStringLiteral("待补跑队列已满")));
}

void MainWindowPlanUiTest::backgroundRoundUpdatesSceneResultAndSwitchingRestoresIt()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QVERIFY(m_window->addFlowForUiSmoke());
    QVERIFY(m_window->selectFlowForUiSmoke(0));
    FlowExecutor *first = m_window->activeExecutorForDiagnostics();
    QVERIFY(first);
    FlowScene *firstScene = first->flowScene();
    QVERIFY(firstScene);

    QVERIFY(m_window->selectFlowForUiSmoke(1));
    QCOMPARE(m_window->activeExecutorForDiagnostics() != first, true);
    FlowExecutor *second = m_window->activeExecutorForDiagnostics();
    QVERIFY(second);

    FlowRoundSnapshot background;
    background.flowName = QStringLiteral("background");
    background.sequence = 766;
    background.sceneBindingGeneration = first->sceneBindingGeneration();
    background.executionGeneration = qMax<quint64>(1, first->executionGeneration());
    background.roundResult = vfp::domain::makeRoundResultFromPayload(
        QStringLiteral("background#766"), 766, background.flowName, true, false,
        {{QStringLiteral("7661.value"), 66.0}});
    QMetaObject::invokeMethod(first, "roundFinished", Qt::QueuedConnection,
                              Q_ARG(FlowRoundSnapshot, background));
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCoreApplication::processEvents();

    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(0));
    QVERIFY(m_window->selectFlowForUiSmoke(0));
    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(766));
    QCOMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                 .value(QStringLiteral("7661.value")).toDouble(), 66.0);
    QCOMPARE(m_window->activeExecutorForDiagnostics(), first);
}

void MainWindowPlanUiTest::nodeLivenessRequiresExecutorsOwnScene()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *first = executor->flowScene();
    QVERIFY(first);
    NodeBase *oldNode = first->createNode(NodeBase::LOGIC, QPointF(0, 0),
                                          QStringLiteral("old-scene-node"));
    QVERIFY(oldNode);
    QVERIFY(m_window->isNodeLiveForDiagnostics(oldNode, first));

    // 旧场景仍存活、且可能仍在窗口页签中，但执行器已改绑别的场景：旧节点回调必须失效。
    FlowScene second;
    NodeBase *otherNode = second.createNode(NodeBase::LOGIC, QPointF(0, 0),
                                            QStringLiteral("other-scene-node"));
    QVERIFY(otherNode);
    executor->setFlowScene(&second);
    QVERIFY(!m_window->isNodeLiveForDiagnostics(oldNode, &second));
    QVERIFY(m_window->isNodeLiveForDiagnostics(otherNode, &second));
    QVERIFY(!m_window->isNodeLiveForDiagnostics(nullptr, &second));
    QVERIFY(!m_window->isNodeLiveForDiagnostics(otherNode, nullptr));
    executor->setFlowScene(nullptr);
    QVERIFY(!m_window->isNodeLiveForDiagnostics(otherNode, nullptr));
}

void MainWindowPlanUiTest::switchingTabsRestoresEachFlowsLastRound()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QVERIFY(m_window->addFlowForUiSmoke());
    QCOMPARE(m_window->flowSceneCountForDiagnostics(), 2);
    QVERIFY(m_window->selectFlowForUiSmoke(0));
    FlowExecutor *first = m_window->activeExecutorForDiagnostics();
    QVERIFY(first);
    const quint64 firstGeneration = first->sceneBindingGeneration();

    FlowRoundSnapshot firstRound;
    firstRound.flowName = QStringLiteral("flow-a");
    firstRound.sceneBindingGeneration = firstGeneration;
    firstRound.roundResult = vfp::domain::makeRoundResultFromPayload(
        QStringLiteral("flow-a#7"), 7, firstRound.flowName, true, false,
        {{QStringLiteral("3.maxBlobArea"), 12}});
    m_window->injectQueuedRoundForUiSmoke(firstRound);
    QTRY_COMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(7));

    QVERIFY(m_window->selectFlowForUiSmoke(1));
    // 第二个流程从未产生结果：不能继承 A 的 roundId/数值。
    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(0));
    QVERIFY(m_window->lastTypedRoundValuesForDiagnostics().isEmpty());

    FlowExecutor *second = m_window->activeExecutorForDiagnostics();
    QVERIFY(second);
    FlowRoundSnapshot secondRound;
    secondRound.flowName = QStringLiteral("flow-b");
    secondRound.sceneBindingGeneration = second->sceneBindingGeneration();
    secondRound.roundResult = vfp::domain::makeRoundResultFromPayload(
        QStringLiteral("flow-b#9"), 9, secondRound.flowName, false, false,
        {{QStringLiteral("3.maxBlobArea"), 34}});
    m_window->injectQueuedRoundForUiSmoke(secondRound);
    QTRY_COMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(9));

    QVERIFY(m_window->selectFlowForUiSmoke(0));
    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(7));
    QCOMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                 .value(QStringLiteral("3.maxBlobArea")).toInt(), 12);
    QVERIFY(m_window->lastTypedRoundAlgorithmPassedForDiagnostics());
    QVERIFY(m_window->selectFlowForUiSmoke(1));
    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(9));
    QCOMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                 .value(QStringLiteral("3.maxBlobArea")).toInt(), 34);
    QVERIFY(!m_window->lastTypedRoundAlgorithmPassedForDiagnostics());
}

void MainWindowPlanUiTest::staleQueuedImagesCannotOverwriteNewerGeneration()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);
    NodeBase *node = scene->createNode(NodeBase::LOGIC, QPointF(0, 0),
                                       QStringLiteral("Formula"));
    QVERIFY(node);

    // 两次局部重算均推进执行代次；无需运行真实算子，直接验证代次本身单调。
    executor->executeUpTo(node);
    const quint64 firstGeneration = executor->executionGeneration();
    QVERIFY(firstGeneration > 0);
    executor->executeUpTo(node);
    const quint64 secondGeneration = executor->executionGeneration();
    QVERIFY(secondGeneration > firstGeneration);

    QVERIFY(m_window->m_imageView != nullptr);
    m_window->injectQueuedImageForUiSmoke(secondGeneration, 80, true);
    QCoreApplication::processEvents();
    QTRY_VERIFY(m_window->m_imageView->currentQImage().width() == 80);

    // 旧代次的末端图像与任意节点图像都必须在广播/显示前丢弃。
    m_window->injectQueuedImageForUiSmoke(firstGeneration, 40, true);
    m_window->injectQueuedImageForUiSmoke(firstGeneration, 40, false);
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(m_window->m_imageView->currentQImage().width(), 80);
    QCOMPARE(m_window->staleImageDroppedForDiagnostics(), quint64(2));

    // 同代次的另一帧仍允许显示（同轮可有多个图像出口）。
    m_window->injectQueuedImageForUiSmoke(secondGeneration, 96, false);
    QCoreApplication::processEvents();
    QTest::qWait(20);
    // imageAvailable 只广播运行界面，不直接替换主画布；因此主画面仍应是 80。
    QCOMPARE(m_window->m_imageView->currentQImage().width(), 80);
    QCOMPARE(m_window->staleImageDroppedForDiagnostics(), quint64(2));
    m_window->injectQueuedImageForUiSmoke(secondGeneration, 96, true);
    QCoreApplication::processEvents();
    QTRY_VERIFY(m_window->m_imageView->currentQImage().width() == 96);

    // 即使新一代图像尚未到达，执行器当前代次已推进，也不能让上一代迟到帧回盖画面。
    executor->executeUpTo(node);
    const quint64 thirdGeneration = executor->executionGeneration();
    QVERIFY(thirdGeneration > secondGeneration);
    m_window->injectQueuedImageForUiSmoke(secondGeneration, 48, true);
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(m_window->m_imageView->currentQImage().width(), 96);
    QCOMPARE(m_window->staleImageDroppedForDiagnostics(), quint64(3));

    // 下游重算入口使用同一代次口径，避免两条同步执行路径对旧帧判断不一致。
    executor->executeFrom(node);
    QVERIFY(executor->executionGeneration() > thirdGeneration);
}

void MainWindowPlanUiTest::continuousEditSavePreviewInterleaveKeepsFrozenRoundAndOriginalText()
{
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());

    auto *globals = GlobalVariableManager::instance();
    const QString variableName = QStringLiteral("op033UiFrozenValue");
    const bool variableExisted = globals->variableExists(variableName);
    const auto previousVariable = globals->variables().value(variableName);
    if (variableExisted) {
        QVERIFY(globals->setVariable(variableName, 11));
    } else {
        QVERIFY(globals->addVariable(variableName, GlobalVariableManager::IntType, 11,
                                     QStringLiteral("OP-033 UI 回归临时变量")));
    }
    const auto restoreGlobals = qScopeGuard([&] {
        if (variableExisted)
            globals->setVariable(variableName, previousVariable.value);
        else
            globals->removeVariable(variableName);
    });
    const QString previousAnchor = ProjectPaths::currentSchemeFilePath();
    const auto restoreAnchor = qScopeGuard([previousAnchor] {
        ProjectPaths::setCurrentSchemeFilePath(previousAnchor);
    });

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    executor->setPlanDrivenEnabled(false);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);

    auto *node = new BlockingFormulaNode;
    node->setModuleId(7301);
    node->setName(QStringLiteral("OP033冻结公式"));
    node->init();
    node->setProperty("vfpNodeTypeId", QStringLiteral("FormulaNode"));
    scene->adoptNode(node, QPointF(40, 40));
    QPointer<BlockingFormulaNode> nodeGuard(node);
    node->registerParam(makeIntParam(QStringLiteral("previewGate"), 0, 0, 100,
                                     QStringLiteral("订阅诊断值")));
    node->setParam(QStringLiteral("expression"), QStringLiteral("{global.op033UiFrozenValue} + 1"));
    node->setParam(QStringLiteral("__sub__previewGate"),
                   QStringLiteral("{global.op033UiFrozenValue}"));
    node->setAutoPreviewEnabled(true);

    const quint64 initialRevision =
        ThreadSafeParams::configurationRevision(node->paramCore());
    QVERIFY(initialRevision > 0);
    node->setParam(QStringLiteral("expression"), QStringLiteral("{global.op033UiFrozenValue} + 1"));
    QCOMPARE(ThreadSafeParams::configurationRevision(node->paramCore()), initialRevision);

    m_window->openModuleEditor(node);
    auto *editor = qobject_cast<ModuleEditorDialog *>(m_window->m_editors.lookup(node));
    QVERIFY(editor);
    QPointer<ModuleEditorDialog> editorGuard(editor);
    auto *expressionEdit = editor->findChild<QPlainTextEdit *>(QStringLiteral("expression"));
    QVERIFY(expressionEdit);
    QCOMPARE(expressionEdit->toPlainText(),
             QStringLiteral("{global.op033UiFrozenValue} + 1"));

    // 先跑一轮无阻塞基线：表达式与订阅都能解析，且保存仍保留两处原文。
    QSignalSpy baselineRounds(executor, &FlowExecutor::roundFinished);
    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QVERIFY(executor->wait(15000));
    QTRY_COMPARE(baselineRounds.size(), 1);
    FlowRoundSnapshot baseline = qvariant_cast<FlowRoundSnapshot>(baselineRounds.at(0).at(0));
    QVERIFY2(baseline.passed, "基线公式轮应成功；请检查全局变量订阅与表达式夹具");
    QCOMPARE(baseline.configurationVersion, executor->lastRoundConfigurationVersion());
    QVERIFY(baseline.configurationVersion != 0);
    QCOMPARE(baseline.roundResult.values.value(QStringLiteral("7301.value")).toDouble(), 12.0);

    ProjectManager projectManager;
    const auto readSavedExpression = [&](const QString &path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return QJsonObject();
        const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
        const QJsonArray scenes = document.object().value(QStringLiteral("scenes")).toArray();
        if (scenes.isEmpty())
            return QJsonObject();
        const QJsonArray nodes = scenes.at(0).toObject().value(QStringLiteral("nodes")).toArray();
        for (const QJsonValue &value : nodes) {
            const QJsonObject object = value.toObject();
            if (object.value(QStringLiteral("moduleId")).toInt() == 7301)
                return object;
        }
        return QJsonObject();
    };

    node->blockArmed.store(true, std::memory_order_release);
    const auto releaseNode = qScopeGuard([&] {
        if (nodeGuard)
            nodeGuard->releaseGate();
    });

    QSignalSpy interleavedRounds(executor, &FlowExecutor::roundFinished);
    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QTRY_VERIFY_WITH_TIMEOUT(node->entered.load(std::memory_order_acquire), 5000);

    // worker 已完成本轮订阅/引用解析并停在 run()：界面连续改参与保存不得改变本轮视图。
    QCoreApplication::processEvents();
    QCOMPARE(node->expressionBeforeGate, QStringLiteral("11 + 1"));
    const QString firstUserText = QStringLiteral("{global.op033UiFrozenValue} + 2");
    expressionEdit->setPlainText(firstUserText);
    QCoreApplication::processEvents();
    QCOMPARE(node->getParam(QStringLiteral("expression")), firstUserText);

    const QString firstProject = workspace.filePath(QStringLiteral("interleave-a.vfp"));
    QVERIFY(projectManager.saveProject(firstProject, {scene}));
    QJsonObject savedNode = readSavedExpression(firstProject);
    QCOMPARE(savedNode.value(QStringLiteral("expression")).toString(), firstUserText);
    QCOMPARE(savedNode.value(QStringLiteral("params")).toObject()
                 .value(QStringLiteral("expression")).toString(), firstUserText);
    QCOMPARE(savedNode.value(QStringLiteral("params")).toObject()
                 .value(QStringLiteral("__sub__previewGate")).toString(),
             QStringLiteral("{global.op033UiFrozenValue}"));

    const QString secondUserText = QStringLiteral("{global.op033UiFrozenValue} + 30");
    expressionEdit->setPlainText(secondUserText);
    QCoreApplication::processEvents();
    const QString secondProject = workspace.filePath(QStringLiteral("interleave-b.vfp"));
    QVERIFY(projectManager.saveProject(secondProject, {scene}));
    savedNode = readSavedExpression(secondProject);
    QCOMPARE(savedNode.value(QStringLiteral("expression")).toString(), secondUserText);
    QCOMPARE(savedNode.value(QStringLiteral("params")).toObject()
                 .value(QStringLiteral("expression")).toString(), secondUserText);

    // 关闭前排队的预览不得在取消/回滚后重新执行；重新打开编辑会话才允许再次触发。
    QSignalSpy previewSpy(node, &HalconNode::previewCompleted);
    auto *previewTimer = node->findChild<QTimer *>();
    QVERIFY(previewTimer);
    node->triggerDelayedPreview();
    QVERIFY(previewTimer->isActive());
    editor->reject();
    QTest::qWait(450);
    QVERIFY(editorGuard.isNull());
    QVERIFY(!previewTimer->isActive());
    QCOMPARE(previewSpy.count(), 0);
    QCOMPARE(node->getParam(QStringLiteral("expression")),
             QStringLiteral("{global.op033UiFrozenValue} + 1"));
    QCOMPARE(node->getParam(QStringLiteral("__sub__previewGate")),
             QStringLiteral("{global.op033UiFrozenValue}"));

    node->releaseGate();
    QVERIFY(executor->wait(15000));
    QTRY_COMPARE(interleavedRounds.size(), 1);
    QVERIFY(!node->gateTimedOut.load(std::memory_order_acquire));
    QCOMPARE(node->expressionAfterGate, QStringLiteral("11 + 1"));
    QCOMPARE(node->previewGateBefore, 11);
    QCOMPARE(node->previewGateAfter, 11);
    QCOMPARE(node->getParam(QStringLiteral("previewGate")).toInt(), 0);
    FlowRoundSnapshot interleaved = qvariant_cast<FlowRoundSnapshot>(interleavedRounds.at(0).at(0));
    QVERIFY2(interleaved.passed, "冻结轮应按进入节点时的表达式成功完成");
    QCOMPARE(interleaved.configurationVersion, baseline.configurationVersion);
    QCOMPARE(interleaved.roundResult.values.value(QStringLiteral("7301.value")).toDouble(), 12.0);

    // 取消后的回滚是一次真实配置写入；下一轮必须读到回滚原文及对应新版本。
    QSignalSpy thirdRounds(executor, &FlowExecutor::roundFinished);
    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QVERIFY(executor->wait(15000));
    QTRY_COMPARE(thirdRounds.size(), 1);
    FlowRoundSnapshot third = qvariant_cast<FlowRoundSnapshot>(thirdRounds.at(0).at(0));
    QVERIFY(third.passed);
    QVERIFY(third.configurationVersion != interleaved.configurationVersion);
    QCOMPARE(third.configurationVersion, executor->lastRoundConfigurationVersion());
    QCOMPARE(third.roundResult.values.value(QStringLiteral("7301.value")).toDouble(), 12.0);

    // 重新打开后恢复编辑能力；确定保留新原文，而不是被取消抑制永久挡住。
    m_window->openModuleEditor(node);
    editor = qobject_cast<ModuleEditorDialog *>(m_window->m_editors.lookup(node));
    QVERIFY(editor);
    editorGuard = editor;
    expressionEdit = editor->findChild<QPlainTextEdit *>(QStringLiteral("expression"));
    QVERIFY(expressionEdit);
    // 重开后、再次关闭前先验证新会话确实解除了旧取消抑制。
    node->triggerDelayedPreview();
    QVERIFY(previewTimer->isActive());
    previewTimer->stop();
    expressionEdit->setPlainText(QStringLiteral("{global.op033UiFrozenValue} + 4"));
    editor->accept();
    QTest::qWait(50);
    QVERIFY(editorGuard.isNull());
    QCOMPARE(node->getParam(QStringLiteral("expression")),
             QStringLiteral("{global.op033UiFrozenValue} + 4"));

    // accept() 与 reject() 一样会取消关闭前预览；关闭后的显式重算不属于延时预览。
    // 因此这里只核对取消计数，不把“确定”误当成恢复编辑会话。
    QCOMPARE(previewSpy.count(), 0);

    // 运行期结果/状态写回不得伪装成用户配置修订。
    const quint64 revisionBeforeResultWrites =
        ThreadSafeParams::configurationRevision(node->paramCore());
    node->setParam(QStringLiteral("moduleStatus"), true);
    node->setParam(QStringLiteral("lastError"), QString());
    QCOMPARE(ThreadSafeParams::configurationRevision(node->paramCore()),
             revisionBeforeResultWrites);
}

void MainWindowPlanUiTest::synchronousUpToCancellationSkipsTargetAndDownstream()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);

    auto *upstream = adoptBlockingFormula(scene, 7401, QStringLiteral("7"));
    auto *target = adoptBlockingFormula(scene, 7402, QStringLiteral("8"));
    auto *downstream = adoptBlockingFormula(scene, 7403, QStringLiteral("9"));
    QVERIFY(upstream && target && downstream);
    QVERIFY(scene->createConnection(upstream->outputPorts().first(),
                                    target->inputPorts().first(), true));
    QVERIFY(scene->createConnection(target->outputPorts().first(),
                                    downstream->inputPorts().first(), true));

    std::atomic<int> targetStarts{0};
    std::atomic<int> downstreamStarts{0};
    const auto connections = qScopeGuard([&] {
        QObject::disconnect(executor, &FlowExecutor::nodeExecutionStarted, this, nullptr);
    });
    connect(executor, &FlowExecutor::nodeExecutionStarted, this,
            [&](NodeBase *node) {
                if (node == target)
                    ++targetStarts;
                else if (node == downstream)
                    ++downstreamStarts;
            }, Qt::DirectConnection);

    upstream->blockArmed.store(true, std::memory_order_release);
    const auto releaseUpstream = qScopeGuard([&] { upstream->releaseGate(); });
    std::atomic<bool> enteredObserved{false};
    std::thread stopper([executor, upstream, &enteredObserved] {
        for (int waitedMs = 0;
             waitedMs < 5000 && !upstream->entered.load(std::memory_order_acquire);
             ++waitedMs) {
            QThread::msleep(1);
        }
        enteredObserved.store(upstream->entered.load(std::memory_order_acquire),
                              std::memory_order_release);
        if (enteredObserved.load(std::memory_order_acquire))
            executor->stopExecution();
        upstream->releaseGate();
    });

    executor->executeUpTo(target);
    if (stopper.joinable())
        stopper.join();

    QVERIFY(enteredObserved.load(std::memory_order_acquire));
    QVERIFY(!upstream->gateTimedOut.load(std::memory_order_acquire));
    QCOMPARE(targetStarts.load(std::memory_order_acquire), 0);
    QCOMPARE(downstreamStarts.load(std::memory_order_acquire), 0);
    QVERIFY(upstream->executionAborted());
    QVERIFY(!upstream->getOutputData(0));
    QCOMPARE(executor->getState(), ExecutionState::Stopped);

    // 停止只中止本次局部执行，不应使执行器永久不可启动。
    upstream->blockArmed.store(false, std::memory_order_release);
    QSignalSpy rounds(executor, &FlowExecutor::roundFinished);
    QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(executor->wait(15000));
    QTRY_COMPARE(rounds.size(), 1);
    const FlowRoundSnapshot recovered = qvariant_cast<FlowRoundSnapshot>(rounds.at(0).at(0));
    QVERIFY2(recovered.passed && !recovered.aborted, "取消后的下一轮应正常完成");
    QCOMPARE(recovered.roundResult.values.value(QStringLiteral("7401.value")).toDouble(), 7.0);
    QCOMPARE(recovered.roundResult.values.value(QStringLiteral("7402.value")).toDouble(), 8.0);
    QCOMPARE(recovered.roundResult.values.value(QStringLiteral("7403.value")).toDouble(), 9.0);
}

void MainWindowPlanUiTest::synchronousFromCancellationSkipsDownstreamAndNextRoundRecovers()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);

    auto *start = adoptBlockingFormula(scene, 7411, QStringLiteral("11"));
    auto *downstream = adoptBlockingFormula(scene, 7412, QStringLiteral("12"));
    QVERIFY(start && downstream);
    QVERIFY(scene->createConnection(start->outputPorts().first(),
                                    downstream->inputPorts().first(), true));

    std::atomic<int> downstreamStarts{0};
    const auto disconnectStarted = qScopeGuard([&] {
        QObject::disconnect(executor, &FlowExecutor::nodeExecutionStarted, this, nullptr);
    });
    connect(executor, &FlowExecutor::nodeExecutionStarted, this,
            [&](NodeBase *node) {
                if (node == downstream)
                    ++downstreamStarts;
            }, Qt::DirectConnection);

    start->blockArmed.store(true, std::memory_order_release);
    const auto releaseStart = qScopeGuard([&] { start->releaseGate(); });
    std::thread stopper([executor, start] {
        for (int waitedMs = 0;
             waitedMs < 5000 && !start->entered.load(std::memory_order_acquire);
             ++waitedMs) {
            QThread::msleep(1);
        }
        if (start->entered.load(std::memory_order_acquire))
            executor->stopExecution();
        start->releaseGate();
    });

    executor->executeFrom(start);
    if (stopper.joinable())
        stopper.join();

    QVERIFY(!start->gateTimedOut.load(std::memory_order_acquire));
    QCOMPARE(downstreamStarts.load(std::memory_order_acquire), 0);
    QVERIFY(start->executionAborted());
    QVERIFY(!start->getOutputData(0));
    QVERIFY(!downstream->getOutputData(0));

    start->blockArmed.store(false, std::memory_order_release);
    QSignalSpy rounds(executor, &FlowExecutor::roundFinished);
    QCOMPARE(executor->startExecution(), FlowExecutor::StartOutcome::Started);
    QVERIFY(executor->wait(15000));
    QTRY_COMPARE(rounds.size(), 1);
    const FlowRoundSnapshot recovered = qvariant_cast<FlowRoundSnapshot>(rounds.at(0).at(0));
    QVERIFY(recovered.passed && !recovered.aborted);
    QCOMPARE(recovered.roundResult.values.value(QStringLiteral("7411.value")).toDouble(), 11.0);
    QCOMPARE(recovered.roundResult.values.value(QStringLiteral("7412.value")).toDouble(), 12.0);
}

void MainWindowPlanUiTest::queuedSignalsAfterExecutorDestructionDoNotTouchUi()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);
    auto *node = adoptBlockingFormula(scene, 7501, QStringLiteral("41"));
    QVERIFY(node);
    QPointer<FlowExecutor> executorGuard(executor);
    QPointer<NodeBase> nodeGuard(node);

    FlowRoundSnapshot snapshot;
    snapshot.flowName = QStringLiteral("destroyed-executor");
    snapshot.sequence = 75;
    snapshot.sceneBindingGeneration = executor->sceneBindingGeneration();
    snapshot.executionGeneration = executor->executionGeneration() + 100;
    snapshot.passed = true;
    snapshot.algorithmPassed = true;
    snapshot.roundResult = vfp::domain::makeRoundResultFromPayload(
        QStringLiteral("destroyed-executor#75"), 75, snapshot.flowName, true, false,
        {{QStringLiteral("7501.value"), 41.0}});

    // 当前线程在忙等期间不处理 GUI 事件，因此这些信号只会排队，不会提前派发。
    std::atomic<bool> emitted{false};
    std::atomic<bool> invokeFailed{false};
    std::thread producer([executor, node, &snapshot, &emitted, &invokeFailed] {
        const QPointer<NodeBase> nodeGuard(node);
        if (!QMetaObject::invokeMethod(executor, "nodeExecuted", Qt::DirectConnection,
                                       Q_ARG(QPointer<NodeBase>, nodeGuard),
                                       Q_ARG(bool, true), Q_ARG(quint64, 0))) {
            invokeFailed.store(true, std::memory_order_release);
        }
        if (!QMetaObject::invokeMethod(executor, "roundFinished", Qt::DirectConnection,
                                       Q_ARG(FlowRoundSnapshot, snapshot))) {
            invokeFailed.store(true, std::memory_order_release);
        }
        if (!QMetaObject::invokeMethod(executor, "executionFinished", Qt::DirectConnection)) {
            invokeFailed.store(true, std::memory_order_release);
        }
        emitted.store(true, std::memory_order_release);
    });
    while (!emitted.load(std::memory_order_acquire))
        QThread::msleep(1);
    if (producer.joinable())
        producer.join();
    QVERIFY(!invokeFailed.load(std::memory_order_acquire));

    // 已排队的信号尚未派发；销毁执行器后再处理事件，验证 functor 的弱引用守卫。
    QVERIFY(m_window->releaseExecutorForSceneForUiSmoke(scene));
    QVERIFY(executorGuard.isNull());
    QCoreApplication::processEvents();
    QTest::qWait(30);
    QCoreApplication::processEvents();

    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(0));
    QVERIFY(m_window->lastTypedRoundValuesForDiagnostics().isEmpty());
    QCOMPARE(m_window->discardedDestroyedExecutorEventsForDiagnostics(), quint64(1));
    QVERIFY(nodeGuard); // 场景仍由窗口持有；这里只销毁执行器，不删节点。
}

void MainWindowPlanUiTest::queuedNodeDestructionIsRejectedBeforeDereference()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);
    NodeBase *node = adoptBlockingFormula(scene, 7511, QStringLiteral("42"));
    QVERIFY(node);
    QPointer<NodeBase> nodeGuard(node);

    QMetaObject::invokeMethod(executor, "nodeExecuted", Qt::QueuedConnection,
                              Q_ARG(QPointer<NodeBase>, nodeGuard), Q_ARG(bool, true),
                              Q_ARG(quint64, 0));
    QMetaObject::invokeMethod(executor, "nodeOutputsUpdated", Qt::QueuedConnection,
                              Q_ARG(QPointer<NodeBase>, nodeGuard), Q_ARG(bool, true),
                              Q_ARG(qint64, 1), Q_ARG(QVariantMap, QVariantMap()),
                              Q_ARG(quint64, 0));
    scene->removeNode(node);
    QVERIFY(nodeGuard.isNull());
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCoreApplication::processEvents();

    // 空节点在任何 moduleId/fullName/结果表访问之前被验活拒绝；没有崩溃即通过。
    QVERIFY(nodeGuard.isNull());
}

void MainWindowPlanUiTest::queuedImageSignalsAfterNodeDestructionCannotTouchNodeOrReplaceFrame()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);

    BlockingFormulaNode *liveNode = adoptBlockingFormula(scene, 7521, QStringLiteral("80"));
    BlockingFormulaNode *removedNode = adoptBlockingFormula(scene, 7522, QStringLiteral("40"));
    BlockingFormulaNode *retiredNode = adoptBlockingFormula(scene, 7523, QStringLiteral("44"));
    QVERIFY(liveNode);
    QVERIFY(removedNode);
    QVERIFY(retiredNode);
    QPointer<NodeBase> liveGuard(liveNode);
    QPointer<NodeBase> removedGuard(removedNode);
    QPointer<NodeBase> retiredGuard(retiredNode);

    executor->executeUpTo(liveNode);
    const quint64 generation = executor->executionGeneration();
    QVERIFY(generation > 0);

    const ImageFrame validImage(cv::Mat(24, 80, CV_8UC1, cv::Scalar(0)));
    QVERIFY(QMetaObject::invokeMethod(
        executor, "imageReady", Qt::QueuedConnection,
        Q_ARG(QPointer<NodeBase>, liveGuard), Q_ARG(ImageFrame, validImage),
        Q_ARG(quint64, generation)));
    QCoreApplication::processEvents();
    QTRY_VERIFY_WITH_TIMEOUT(m_window->m_imageView
                             && m_window->m_imageView->currentQImage().width() == 80, 2000);

    // 先把两条图像信号排入执行器事件队列，再在 GUI 线程删除节点；期间不处理事件。
    // QPointer 在信号派发时应为空，且节点已不属于执行器场景。连接必须先验活，
    // 不能进入 fullName()/叠加图元/运行界面广播等解引用路径。
    const quint64 staleDropsBefore = m_window->staleImageDroppedForDiagnostics();
    const ImageFrame lateImage(cv::Mat(24, 200, CV_8UC1, cv::Scalar(0)));
    for (const char *signal : {"imageReady", "imageAvailable"}) {
        QVERIFY(QMetaObject::invokeMethod(
            executor, signal, Qt::QueuedConnection,
            Q_ARG(QPointer<NodeBase>, removedGuard), Q_ARG(ImageFrame, lateImage),
            Q_ARG(quint64, generation)));
    }
    scene->removeNode(removedNode);
    QVERIFY(removedGuard.isNull());

    // 第二个节点用执行图快照保留为“已移出场景但尚未析构”的墓碑，
    // 专门验证 QPointer 非空也不能替代场景成员验活。
    auto retiredSnapshot = scene->captureGraphSnapshot();
    QVERIFY(retiredSnapshot.isHeld());
    for (const char *signal : {"imageReady", "imageAvailable"}) {
        QVERIFY(QMetaObject::invokeMethod(
            executor, signal, Qt::QueuedConnection,
            Q_ARG(QPointer<NodeBase>, retiredGuard), Q_ARG(ImageFrame, lateImage),
            Q_ARG(quint64, generation)));
    }
    scene->removeNode(retiredNode);
    QVERIFY(retiredGuard); // 快照仍持有墓碑，不能把“未析构”误当“仍在线”。
    QVERIFY(!scene->nodes().contains(retiredNode));
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCoreApplication::processEvents();

    QVERIFY(liveGuard);
    QVERIFY(removedGuard.isNull());
    QVERIFY(retiredGuard);
    QCOMPARE(m_window->m_imageView->currentQImage().width(), 80);
    // 同代次本应通过图像代次闸；这里计数不变可证明确实由节点验活提前丢弃。
    QCOMPARE(m_window->staleImageDroppedForDiagnostics(), staleDropsBefore);

    retiredSnapshot = FlowScene::GraphSnapshotGuard();
    QCoreApplication::processEvents();
    QTRY_VERIFY_WITH_TIMEOUT(retiredGuard.isNull(), 2000);
}

void MainWindowPlanUiTest::localRunAllImagesHoldsExecutionGate()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);

    auto *source = scene->createNodeByTypeIdOrName(
        QStringLiteral("MvsImageSourceNode"), NodeBase::IMAGE_ACQUISITION,
        QStringLiteral("MVS图像源"));
    QVERIFY(source);
    scene->adoptNode(source, QPointF(0, 0));
    auto *imageSource = dynamic_cast<MvsImageSourceNode *>(source);
    QVERIFY(imageSource);

    QTemporaryDir images;
    QVERIFY(images.isValid());
    QStringList files;
    for (int index = 0; index < 3; ++index) {
        const QString file = images.filePath(QStringLiteral("frame-%1.png").arg(index));
        QImage image(40 + index, 24, QImage::Format_Grayscale8);
        image.fill(30 + index * 40);
        QVERIFY(image.save(file));
        files.append(file);
    }
    QVERIFY(imageSource->addLocalImageFiles(files));
    m_window->refreshLocalImagePanel(imageSource);
    auto *runAll = m_window->findChild<QPushButton *>(QStringLiteral("localRunAllBtn"));
    QVERIFY(runAll);
    QVERIFY(runAll->isVisible());

    // 批量循环每张图后都 processEvents。把启动尝试排在按钮点击之后，
    // 它会在第一张图后的事件处理中执行，从而确定性落在批量执行窗口内。
    FlowExecutor::StartOutcome duringBatch = FlowExecutor::StartOutcome::AlreadyRunning;
    QMetaObject::invokeMethod(runAll, [executor, &duringBatch]() {
        duringBatch = executor->startExecution();
        if (duringBatch == FlowExecutor::StartOutcome::Started) {
            executor->stopExecution();
            executor->wait(5000);
        }
    }, Qt::QueuedConnection);
    runAll->click();

    QCOMPARE(duringBatch, FlowExecutor::StartOutcome::DeferredRejected);
    QCOMPARE(executor->getState(), ExecutionState::Idle);
    QCoreApplication::processEvents();
    QVERIFY(executor->beginLocalExecution());
    executor->endLocalExecution();
}

void MainWindowPlanUiTest::concurrentOutOfOrderImageGenerationsAreFiltered()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(executor);
    FlowScene *scene = executor->flowScene();
    QVERIFY(scene);
    NodeBase *node = scene->createNode(NodeBase::LOGIC, QPointF(0, 0),
                                       QStringLiteral("乱序图像"));
    QVERIFY(node);
    executor->executeUpTo(node);
    executor->executeUpTo(node);
    const quint64 currentGeneration = executor->executionGeneration();
    QVERIFY(currentGeneration >= 2);
    const quint64 staleGeneration = currentGeneration - 1;
    QVERIFY(staleGeneration > 0);

    constexpr int kProducerCount = 4;
    constexpr int kFramesPerProducer = 20;
    std::atomic<int> invokeFailures{0};
    std::vector<std::thread> producers;
    producers.reserve(kProducerCount);
    for (int producerIndex = 0; producerIndex < kProducerCount; ++producerIndex) {
        producers.emplace_back([executor, node, currentGeneration, staleGeneration,
                                &invokeFailures] {
            for (int frame = 0; frame < kFramesPerProducer; ++frame) {
                // 每个生产者都覆盖旧代次与当前代次；图像宽度编码代次，便于确认最终画面。
                const quint64 generation = (frame % 3 == 0)
                    ? staleGeneration : currentGeneration;
                const int width = generation == currentGeneration ? 120 : 60;
                const ImageFrame image(cv::Mat(24, width, CV_8UC1, cv::Scalar(0)));
                if (!QMetaObject::invokeMethod(
                        executor, "imageReady", Qt::QueuedConnection,
                        Q_ARG(QPointer<NodeBase>, QPointer<NodeBase>(node)),
                        Q_ARG(ImageFrame, image),
                        Q_ARG(quint64, generation))) {
                    invokeFailures.fetch_add(1, std::memory_order_relaxed);
                }
                QThread::yieldCurrentThread();
            }
        });
    }
    for (auto &producer : producers)
        producer.join();
    QCOMPARE(invokeFailures.load(std::memory_order_acquire), 0);

    QCoreApplication::processEvents();
    QTest::qWait(50);
    QCoreApplication::processEvents();

    // 当前代次的帧全部可接受，旧代次在到达时因低于 currentGeneration 被丢弃。
    QCOMPARE(m_window->m_imageView->currentQImage().width(), 120);
    QVERIFY(m_window->staleImageDroppedForDiagnostics() > 0);

    // 再推进一代后，并发队列中残留的上一代帧即使晚到也不能回盖。
    executor->executeUpTo(node);
    QVERIFY(executor->executionGeneration() > currentGeneration);
    m_window->injectQueuedImageForUiSmoke(currentGeneration, 72, true);
    QCoreApplication::processEvents();
    QTest::qWait(20);
    QCOMPARE(m_window->m_imageView->currentQImage().width(), 120);
}

void MainWindowPlanUiTest::realProjectSwitchRejectsStaleRoundAndKeepsNewFlowResult()
{
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    const auto writeFormulaProject = [&](const QString &fileName, int moduleId,
                                         const QString &flowName, int expectedValue) {
        QJsonObject params{{QStringLiteral("expression"), QString::number(expectedValue)}};
        QJsonObject node{
            {QStringLiteral("id"), 0}, {QStringLiteral("moduleId"), moduleId},
            {QStringLiteral("nodeType"), NodeBase::LOGIC},
            {QStringLiteral("nodeName"), flowName},
            {QStringLiteral("typeId"), QStringLiteral("FormulaNode")},
            {QStringLiteral("enabled"), true},
            {QStringLiteral("position"), QJsonObject{{QStringLiteral("x"), 40},
                                                     {QStringLiteral("y"), 40}}},
            {QStringLiteral("params"), params}};
        QJsonObject scene{{QStringLiteral("nodes"), QJsonArray{node}},
                           {QStringLiteral("connections"), QJsonArray{}},
                           {QStringLiteral("flowName"), flowName}};
        QJsonObject root{{QStringLiteral("schemaVersion"), 2},
                         {QStringLiteral("scenes"), QJsonArray{scene}}};
        QFile file(fileName);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
        file.close();
        return file.error() == QFileDevice::NoError;
    };

    const QString projectA = workspace.filePath(QStringLiteral("flow-a.vfp"));
    const QString projectB = workspace.filePath(QStringLiteral("flow-b.vfp"));
    QVERIFY(writeFormulaProject(projectA, 7601, QStringLiteral("切换A"), 101));
    QVERIFY(writeFormulaProject(projectB, 7611, QStringLiteral("切换B"), 202));

    const QString previousAnchor = ProjectPaths::currentSchemeFilePath();
    const auto restoreAnchor = qScopeGuard([previousAnchor] {
        ProjectPaths::setCurrentSchemeFilePath(previousAnchor);
    });

    QSettings().setValue(QStringLiteral("flow/planDriven"), false);
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QCoreApplication::processEvents();
    QVERIFY(m_window->loadProjectForUiSmoke(projectA));
    QCOMPARE(m_window->flowSceneCountForDiagnostics(), 1);
    FlowExecutor *executorA = m_window->activeExecutorForDiagnostics();
    QVERIFY(executorA);
    QPointer<FlowExecutor> executorAGuard(executorA);
    const quint64 generationA = executorA->sceneBindingGeneration();
    QSignalSpy roundsA(executorA, &FlowExecutor::roundFinished);
    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QVERIFY(executorA->wait(15000));
    QTRY_COMPARE(roundsA.size(), 1);
    QTRY_COMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                     .value(QStringLiteral("7601.value")).toDouble(), 101.0);

    // 事件已从 worker 发出但 GUI 尚未消费时切换工程：旧代次/旧场景必须被拒绝。
    FlowRoundSnapshot staleA = qvariant_cast<FlowRoundSnapshot>(roundsA.at(0).at(0));
    staleA.sequence = 7601;
    staleA.roundResult = vfp::domain::makeRoundResultFromPayload(
        QStringLiteral("stale-a#7601"), 7601, QStringLiteral("切换A"), true, false,
        {{QStringLiteral("7601.value"), 999.0}});
    m_window->injectQueuedRoundForUiSmoke(staleA);

    QVERIFY(m_window->loadProjectForUiSmoke(projectB));
    QCOMPARE(m_window->flowSceneCountForDiagnostics(), 1);
    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(0));
    QVERIFY(m_window->lastTypedRoundValuesForDiagnostics().isEmpty());
    QCoreApplication::processEvents();
    QTest::qWait(30);
    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(0));
    QVERIFY(m_window->lastTypedRoundValuesForDiagnostics().isEmpty());

    FlowExecutor *executorB = m_window->activeExecutorForDiagnostics();
    QVERIFY(executorB);
    if (executorB == executorA) {
        QVERIFY(executorB->sceneBindingGeneration() > generationA);
    } else {
        QVERIFY(executorAGuard.isNull());
    }
    QSignalSpy roundsB(executorB, &FlowExecutor::roundFinished);
    QVERIFY(m_window->triggerSingleShotForUiSmoke());
    QVERIFY(executorB->wait(15000));
    QTRY_COMPARE(roundsB.size(), 1);
    QTRY_COMPARE(m_window->lastTypedRoundValuesForDiagnostics()
                     .value(QStringLiteral("7611.value")).toDouble(), 202.0);
    QVERIFY(!m_window->lastTypedRoundValuesForDiagnostics().contains(QStringLiteral("7601.value")));
}

void MainWindowPlanUiTest::projectSwitchWithMultipleExecutorsDiscardsAllOldRounds()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QVERIFY(m_window->addFlowForUiSmoke());
    QCOMPARE(m_window->flowSceneCountForDiagnostics(), 2);
    QVERIFY(m_window->selectFlowForUiSmoke(0));
    FlowExecutor *first = m_window->activeExecutorForDiagnostics();
    QVERIFY(first);
    FlowScene *firstScene = first->flowScene();
    QVERIFY(firstScene);
    auto *firstNode = adoptBlockingFormula(firstScene, 7621, QStringLiteral("21"));
    QVERIFY(firstNode);

    QVERIFY(m_window->selectFlowForUiSmoke(1));
    FlowExecutor *second = m_window->activeExecutorForDiagnostics();
    QVERIFY(second);
    QVERIFY(second != first);
    FlowScene *secondScene = second->flowScene();
    QVERIFY(secondScene);
    auto *secondNode = adoptBlockingFormula(secondScene, 7631, QStringLiteral("31"));
    QVERIFY(secondNode);
    QPointer<FlowExecutor> firstGuard(first);
    QPointer<FlowExecutor> secondGuard(second);

    const auto makeStale = [](FlowExecutor *executor, int sequence, int moduleId,
                              double value) {
        FlowRoundSnapshot snapshot;
        snapshot.flowName = QStringLiteral("old-%1").arg(sequence);
        snapshot.sequence = sequence;
        snapshot.sceneBindingGeneration = executor->sceneBindingGeneration();
        snapshot.executionGeneration = executor->executionGeneration();
        snapshot.passed = true;
        snapshot.algorithmPassed = true;
        snapshot.roundResult = vfp::domain::makeRoundResultFromPayload(
            QStringLiteral("old#%1").arg(sequence), sequence, snapshot.flowName,
            true, false, {{QStringLiteral("%1.value").arg(moduleId), value}});
        return snapshot;
    };
    // 当前激活的是 second：两条事件都先排队，加载工程时的同步解绑/清表先于 GUI 派发。
    m_window->injectQueuedRoundForUiSmoke(makeStale(first, 762, 7621, 21.0));
    m_window->injectQueuedRoundForUiSmoke(makeStale(second, 763, 7631, 31.0));

    // 不加载文件，直接走与“新建方案”相同的解绑/令牌释放核心需要真实文件路径；
    // 因此这里使用已验证的 W1 工程作为切换目标，只关心旧两流程结果是否被清空。
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    const QString target = workspace.filePath(QStringLiteral("target.vfp"));
    QVERIFY(QFile::copy(QFileInfo(QStringLiteral(SRC_DIR),
                                  QStringLiteral("tests/fixtures/w1/project.vfp")).absoluteFilePath(),
                        target));
    const QString image = workspace.filePath(QStringLiteral("input-ok.pgm"));
    QVERIFY(QFile::copy(QFileInfo(QStringLiteral(SRC_DIR),
                                  QStringLiteral("tests/fixtures/w1/input-ok.pgm")).absoluteFilePath(),
                        image));
    const QString previousAnchor = ProjectPaths::currentSchemeFilePath();
    const auto restoreAnchor = qScopeGuard([previousAnchor] {
        ProjectPaths::setCurrentSchemeFilePath(previousAnchor);
    });

    QVERIFY(m_window->loadProjectForUiSmoke(target));
    QCOMPARE(m_window->flowSceneCountForDiagnostics(), 1);
    QCOMPARE(m_window->lastTypedRoundIdForDiagnostics(), quint64(0));
    QVERIFY(m_window->lastTypedRoundValuesForDiagnostics().isEmpty());
    QCoreApplication::processEvents();
    QTest::qWait(30);
    QVERIFY(m_window->lastTypedRoundValuesForDiagnostics().isEmpty());

    // 哈希遍历决定哪个令牌留作占位，不能指定 first/second；恰好一个旧本体可被复用，
    // 且复用者必须已绑定到新场景，另一个专属执行器必须销毁。
    const int survivingOldExecutors = (firstGuard.isNull() ? 0 : 1)
        + (secondGuard.isNull() ? 0 : 1);
    QCOMPARE(survivingOldExecutors, 1);
    FlowExecutor *newExecutor = m_window->activeExecutorForDiagnostics();
    QVERIFY(newExecutor);
    QVERIFY(newExecutor->flowScene());
    if (!firstGuard.isNull())
        QCOMPARE(firstGuard.data(), newExecutor);
    if (!secondGuard.isNull())
        QCOMPARE(secondGuard.data(), newExecutor);
}

void MainWindowPlanUiTest::savedProjectContextMenuRequestsExecuteOnlyRequestedSubgraph()
{
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    const QString projectPath = workspace.filePath(QStringLiteral("context-local.vfp"));

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    FlowScene *scene = m_window->activeExecutorForDiagnostics()->flowScene();
    QVERIFY(scene);
    auto *source = adoptBlockingFormula(scene, 7701, QStringLiteral("2"));
    auto *mid = adoptBlockingFormula(scene, 7702,
                                     QStringLiteral("{%1.value} + 1").arg(7701));
    auto *sink = adoptBlockingFormula(scene, 7703,
                                      QStringLiteral("{%1.value} * 3").arg(7702));
    auto *other = adoptBlockingFormula(scene, 7711, QStringLiteral("40"));
    auto *outside = adoptBlockingFormula(scene, 7712,
                                         QStringLiteral("{%1.value} + 1").arg(7711));
    QVERIFY(source && mid && sink && other && outside);
    QVERIFY(scene->createConnection(source->outputPorts().first(),
                                   mid->inputPorts().first(), true));
    QVERIFY(scene->createConnection(mid->outputPorts().first(),
                                   sink->inputPorts().first(), true));
    QVERIFY(scene->createConnection(other->outputPorts().first(),
                                   outside->inputPorts().first(), true));
    // 文本引用与画布依赖同时存在时只应形成一条逻辑边；保存重载不能丢引用原文。
    ProjectManager manager;
    QVERIFY(manager.saveProject(projectPath, {scene}));
    // 关闭并删除窗口；旧场景指针不得跨重载继续使用。
    cleanup();

    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QCoreApplication::processEvents();
    QVERIFY2(m_window->loadProjectForUiSmoke(projectPath), "保存后的工程重载失败");
    FlowScene *loadedScene = m_window->activeExecutorForDiagnostics()->flowScene();
    FlowExecutor *executor = m_window->activeExecutorForDiagnostics();
    QVERIFY(loadedScene && executor);
    QCOMPARE(m_window->currentFlowScene(), loadedScene);
    QVERIFY2(executor->getState() != ExecutionState::Running
                 && executor->getState() != ExecutionState::Paused,
             qPrintable(QStringLiteral("局部请求前执行器状态=%1")
                            .arg(static_cast<int>(executor->getState()))));
    QStringList localErrors;
    QObject::connect(executor, &FlowExecutor::executionError, m_window,
                     [&localErrors](const QString &message) { localErrors << message; },
                     Qt::DirectConnection);

    QHash<int, NodeBase *> nodes;
    for (int moduleId : {7701, 7702, 7703, 7711, 7712}) {
        NodeBase *node = loadedScene->nodeByModuleId(moduleId);
        QVERIFY2(node, qPrintable(QStringLiteral("重载后缺少模块 %1").arg(moduleId)));
        nodes.insert(moduleId, node);
    }
    QCOMPARE(nodes.value(7702)->getParam(QStringLiteral("expression")).toString(),
             QStringLiteral("{7701.value} + 1"));

    QHash<int, int> successRuns;
    QHash<int, int> attemptedRuns;
    QHash<int, int> skippedNodes;
    const auto connection = QObject::connect(
        executor, &FlowExecutor::nodeExecuted, m_window,
        [&successRuns, &attemptedRuns](QPointer<NodeBase> node, bool ok, quint64) {
            if (!node)
                return;
            ++attemptedRuns.insert(node->moduleId(), 0).value();
            if (ok)
                ++successRuns.insert(node->moduleId(), 0).value();
        }, Qt::DirectConnection);
    const auto skippedConnection = QObject::connect(
        executor, &FlowExecutor::nodeSkipped, m_window,
        [&skippedNodes](QPointer<NodeBase> node, const QString &, quint64) {
            if (node)
                ++skippedNodes.insert(node->moduleId(), 0).value();
        }, Qt::DirectConnection);
    const auto resetRuns = [&] {
        successRuns.clear();
        attemptedRuns.clear();
        skippedNodes.clear();
    };

    // 真实场景请求 → MainWindow::executeToHereRequested → runWithBusyFeedback
    // → executeUpTo。目标 sink 的画布/文本上游必须执行，独立链不得误跑。
    const quint64 generationBeforeRequest = executor->executionGeneration();
    QSignalSpy requestSpy(loadedScene, &FlowScene::executeToHereRequested);
    loadedScene->requestExecuteToHere(nodes.value(7703));
    QCOMPARE(requestSpy.count(), 1);
    QVERIFY2(executor->executionGeneration() > generationBeforeRequest,
             qPrintable(QStringLiteral("局部执行未推进代次；state=%1 errors=%2")
                            .arg(static_cast<int>(executor->getState()))
                            .arg(localErrors.join('|'))));
    QVERIFY2(localErrors.isEmpty(), qPrintable(localErrors.join('\n')));
    QCOMPARE(attemptedRuns.value(7701), 1);
    QCOMPARE(successRuns.value(7701), 1);
    QCOMPARE(successRuns.value(7702), 1);
    QCOMPARE(successRuns.value(7703), 1);
    QCOMPARE(successRuns.value(7711), 0);
    QCOMPARE(successRuns.value(7712), 0);
    QVERIFY(nodes.value(7703)->getOutputData(0));
    QCOMPARE(nodes.value(7703)->getOutputData(0)->getData().toDouble(), 9.0);

    // 从 mid 开始：mid/sink 执行；source 不在下游，独立链仍不执行。
    resetRuns();
    loadedScene->requestExecuteFromHere(nodes.value(7702));
    QCOMPARE(successRuns.value(7701), 0);
    QCOMPARE(successRuns.value(7702), 1);
    QCOMPARE(successRuns.value(7703), 1);
    QCOMPARE(successRuns.value(7711), 0);
    QCOMPARE(successRuns.value(7712), 0);
    QCOMPARE(nodes.value(7703)->getOutputData(0)->getData().toDouble(), 9.0);

    // OP-061/OP-083：右键局部执行/单算子执行同受写闸约束；解闸后单算子请求经主窗统一入口执行。
    SessionManager *session = SessionManager::instance();
    const bool wasBlocked = session->writesBlocked();
    const auto restoreGate = qScopeGuard([session, wasBlocked] {
        session->setWritesBlocked(wasBlocked);
    });
    nodes.value(7702)->setParam(QStringLiteral("expression"), QStringLiteral("{7701.value} + 5"));
    session->setWritesBlocked(true);
    const quint64 generationBeforeGate = executor->executionGeneration();
    resetRuns();
    QSignalSpy singleRequestSpy(loadedScene, &FlowScene::executeNodeRequested);
    loadedScene->requestExecuteToHere(nodes.value(7703));
    loadedScene->requestExecuteFromHere(nodes.value(7702));
    loadedScene->requestExecuteNode(nodes.value(7702));
    QCOMPARE(singleRequestSpy.count(), 1);
    QCOMPARE(executor->executionGeneration(), generationBeforeGate);
    QCOMPARE(attemptedRuns.value(7702), 0);
    QCOMPARE(nodes.value(7702)->getOutputData(0)->getData().toDouble(), 3.0);
    QCOMPARE(nodes.value(7703)->getOutputData(0)->getData().toDouble(), 9.0);

    session->setWritesBlocked(wasBlocked);
    loadedScene->requestExecuteNode(nodes.value(7702));
    QCOMPARE(singleRequestSpy.count(), 2);
    // 单算子执行必须解析文本引用 {7701.value}：上游最近值 2 + 5 = 7（旧直调 node->execute 会失败）。
    QVERIFY2(nodes.value(7702)->getOutputData(0), "单算子执行后应产出输出数据");
    QCOMPARE(nodes.value(7702)->getOutputData(0)->getData().toDouble(), 7.0);
    QCOMPARE(nodes.value(7703)->getOutputData(0)->getData().toDouble(), 9.0);

    QObject::disconnect(connection);
    QObject::disconnect(skippedConnection);
}

void MainWindowPlanUiTest::replayInspectionJsonlActionAndOutcomeCounters()
{
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QAction *action = m_window->findChild<QAction *>(
        QStringLiteral("actionReplayInspectionJsonl"));
    QVERIFY(action);
    QVERIFY(action->isEnabled());

    AppDatabase *db = AppDatabase::instance();
    const QString originalPath = db->databasePath();
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());
    const QString testDb = tempDir.filePath(QStringLiteral("ui-replay.db"));
    QVERIFY2(db->initialize(testDb), qPrintable(db->lastDatabaseError()));
    const auto restoreDb = qScopeGuard([db, originalPath] {
        if (!originalPath.isEmpty())
            db->initialize(originalPath);
    });

    const QString jsonl = tempDir.filePath(QStringLiteral("spill.jsonl"));
    {
        QFile file(jsonl);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        file.write(R"({"flow":"uiReplay","node":"n1","passed":true,"value":"1","runId":"ui-run","roundId":1,"recordId":"ui-rec-1"})");
        file.write("\n");
        file.write(R"({"flow":"uiReplay","node":"n1","passed":false,"value":"2","runId":"ui-run","roundId":1,"recordId":"ui-rec-2"})");
        file.write("\n");
        file.write(R"({"flow":"uiReplay","node":"bad","runId":"half"})");
        file.write("\n");
    }

    auto first = m_window->replayInspectionJsonlForDiagnostics(jsonl);
    QVERIFY(first.attempted);
    QVERIFY2(first.success, qPrintable(first.firstError));
    QCOMPARE(first.imported, 2);
    QCOMPARE(first.rejected, 1);
    QCOMPARE(first.duplicateOrSkipped, 0);

    auto second = m_window->replayInspectionJsonlForDiagnostics(jsonl);
    QVERIFY2(second.success, qPrintable(second.firstError));
    QCOMPARE(second.imported, 0);
    QCOMPARE(second.rejected, 1);
    QCOMPARE(second.duplicateOrSkipped, 2);
    QCOMPARE(db->queryRoundResults(QStringLiteral("ui-run"), 1).size(), 2);

    auto missing = m_window->replayInspectionJsonlForDiagnostics(
        tempDir.filePath(QStringLiteral("missing.jsonl")));
    QVERIFY(missing.attempted);
    QVERIFY(!missing.success);
    QCOMPARE(missing.imported, 0);

    // 权限双闸：Operator 即使直接调用方法也不能补写历史；恢复 Engineer 后不受影响。
    SessionManager::instance()->login(QStringLiteral("operator-ui"), QStringLiteral("Operator"));
    m_window->applyPermissionRestrictions();
    QVERIFY(!action->isEnabled());
    const int beforeDenied = db->queryRoundResults(QStringLiteral("ui-run"), 1).size();
    const auto denied = m_window->replayInspectionJsonlForDiagnostics(jsonl);
    QVERIFY(denied.attempted);
    QVERIFY(!denied.success);
    QCOMPARE(denied.imported, 0);
    QVERIFY(denied.firstError.contains(QStringLiteral("不允许")));
    QCOMPARE(db->queryRoundResults(QStringLiteral("ui-run"), 1).size(), beforeDenied);
    SessionManager::instance()->login(QStringLiteral("engineer-ui"), QStringLiteral("Engineer"));
    m_window->applyPermissionRestrictions();
    QVERIFY(action->isEnabled());
}

// OP-051/OP-054：启动默认必须能看到「工具箱」「图像显示」。
// 旧存档可能是用户关掉面板后的状态：restoreState 会把它们隐藏，启动路径必须强制 show
// 并把「设置→面板显示」的勾选同步回来。
void MainWindowPlanUiTest::dockPanelsVisibleEvenWithHiddenSavedLayout()
{
    QSettings settings;
    settings.remove(QStringLiteral("ui/mainWindowState2"));
    QByteArray hiddenLayout;
    {
        MainWindow *first = new MainWindow(nullptr, false, true);
        auto *tool = first->findChild<QDockWidget *>(QStringLiteral("toolDock"));
        auto *image = first->findChild<QDockWidget *>(QStringLiteral("imageDock"));
        if (tool && image) {
            tool->hide();
            image->hide();
            hiddenLayout = first->saveState();
        }
        first->close();
        delete first;
    }
    QVERIFY2(!hiddenLayout.isEmpty(), "无法构造“面板已关闭”的旧存档");
    settings.setValue(QStringLiteral("ui/mainWindowState2"), hiddenLayout);
    settings.sync();

    m_window = new MainWindow(nullptr, false, true);
    auto *tool = m_window->findChild<QDockWidget *>(QStringLiteral("toolDock"));
    auto *image = m_window->findChild<QDockWidget *>(QStringLiteral("imageDock"));
    auto *toolAct = m_window->findChild<QAction *>(QStringLiteral("actionToggleToolDock"));
    auto *imageAct = m_window->findChild<QAction *>(QStringLiteral("actionToggleImageDock"));
    QVERIFY(tool && image && toolAct && imageAct);
    m_window->show();
    QCoreApplication::processEvents();
    QVERIFY2(tool->isVisible(), "工具箱默认必须显示（不得沿用已关闭的旧存档）");
    QVERIFY2(image->isVisible(),
             qPrintable(QStringLiteral("图像显示默认必须显示 hidden=%1 floating=%2 tabs=%3 checked=%4")
                            .arg(image->isHidden())
                            .arg(image->isFloating())
                            .arg(m_window->tabifiedDockWidgets(image).size())
                            .arg(imageAct->isChecked())));
    QVERIFY2(toolAct->isChecked(), "工具箱菜单勾选必须与显示状态一致");
    QVERIFY2(imageAct->isChecked(), "图像显示菜单勾选必须与显示状态一致");
    settings.remove(QStringLiteral("ui/mainWindowState2"));
}

void MainWindowPlanUiTest::runtimeTriggerNamedFlowStartsTargetExecutor()
{
    QSettings().setValue(QStringLiteral("flow/planDriven"), false);
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QVERIFY(m_window->addFlowForUiSmoke());
    QVERIFY(m_window->selectFlowForUiSmoke(1));
    FlowExecutor *second = m_window->activeExecutorForDiagnostics();
    QVERIFY(second);
    const QString secondName = m_window->activeFlowNameForDiagnostics();
    QVERIFY(!secondName.isEmpty());
    QVERIFY(m_window->selectFlowForUiSmoke(0));
    FlowExecutor *first = m_window->activeExecutorForDiagnostics();
    QVERIFY(first && first != second);
    const QString firstName = m_window->activeFlowNameForDiagnostics();
    QVERIFY(!firstName.isEmpty() && firstName != secondName);
    auto *view = m_window->findChild<RuntimeInterfaceView *>();
    QVERIFY(view);

    first->setFlowMode(FlowMode::SoftwareTrigger);
    second->setFlowMode(FlowMode::SoftwareTrigger);
    const quint64 firstBefore = first->sessionGeneration();
    const quint64 secondBefore = second->sessionGeneration();

    // 指定其他流程名：只起目标流程执行器，当前页签/执行器不受影响。
    view->actionTriggered(QStringLiteral("trigger:") + secondName);
    QVERIFY(second->sessionGeneration() > secondBefore);
    QCOMPARE(first->sessionGeneration(), firstBefore);
    QVERIFY(m_window->logTextForUiSmoke().contains(
        QStringLiteral("运行界面按钮触发: trigger:") + secondName));
    second->stopExecution();
    QVERIFY(second->wait(15000));

    // 指定当前流程名：沿用主窗 onStartExecution 路径。
    const quint64 firstBeforeSelf = first->sessionGeneration();
    view->actionTriggered(QStringLiteral("trigger:") + firstName);
    QVERIFY(first->sessionGeneration() > firstBeforeSelf);
    first->stopExecution();
    QVERIFY(first->wait(15000));

    // 不存在的流程名 / 空流程名：明确拒绝且不得启动任何执行器。
    const quint64 firstBeforeMissing = first->sessionGeneration();
    const quint64 secondBeforeMissing = second->sessionGeneration();
    view->actionTriggered(QStringLiteral("trigger:不存在的流程"));
    QVERIFY(m_window->logTextForUiSmoke().contains(
        QStringLiteral("找不到流程「不存在的流程」")));
    view->actionTriggered(QStringLiteral("trigger:"));
    QVERIFY(m_window->logTextForUiSmoke().contains(
        QStringLiteral("trigger: 后缺少流程名")));
    QCOMPARE(first->sessionGeneration(), firstBeforeMissing);
    QCOMPARE(second->sessionGeneration(), secondBeforeMissing);

    // 目标流程处于硬触发模式：不受理手动触发，不推进会话。
    second->setFlowMode(FlowMode::HardwareTrigger);
    const quint64 secondBeforeHard = second->sessionGeneration();
    view->actionTriggered(QStringLiteral("trigger:") + secondName);
    QVERIFY(m_window->logTextForUiSmoke().contains(
        QStringLiteral("硬触发模式由相机触发，不受理手动触发")));
    QCOMPARE(second->sessionGeneration(), secondBeforeHard);
    QCOMPARE(first->sessionGeneration(), firstBeforeMissing);
}

void MainWindowPlanUiTest::runtimeActionTableStartsEveryExecRowInOrder()
{
    QSettings().setValue(QStringLiteral("flow/planDriven"), false);
    m_window = new MainWindow(nullptr, false, true);
    QVERIFY(m_window->loginAccepted());
    QVERIFY(m_window->addFlowForUiSmoke());
    QVERIFY(m_window->selectFlowForUiSmoke(1));
    FlowExecutor *second = m_window->activeExecutorForDiagnostics();
    QVERIFY(second);
    const QString secondName = m_window->activeFlowNameForDiagnostics();
    QVERIFY(!secondName.isEmpty());
    QVERIFY(m_window->selectFlowForUiSmoke(0));
    FlowExecutor *first = m_window->activeExecutorForDiagnostics();
    QVERIFY(first && first != second);
    const QString firstName = m_window->activeFlowNameForDiagnostics();
    QVERIFY(!firstName.isEmpty() && firstName != secondName);
    auto *view = m_window->findChild<RuntimeInterfaceView *>();
    QVERIFY(view);
    first->setFlowMode(FlowMode::SoftwareTrigger);
    second->setFlowMode(FlowMode::SoftwareTrigger);

    RuntimeInterface layout;
    layout.ensurePage();
    RuntimeControl *c = layout.page(0)->addControl(RuntimeControlType::Button,
                                                   QRect(10, 10, 140, 40));
    QVERIFY(c);
    c->title = QStringLiteral("多行触发");
    RuntimeAction reset;
    reset.commandType = QStringLiteral("reset");
    reset.method = QStringLiteral("counter");
    RuntimeAction execSecond;
    execSecond.commandType = QStringLiteral("exec");
    execSecond.method = QStringLiteral("trigger:") + secondName;
    RuntimeAction execFirst;
    execFirst.commandType = QStringLiteral("exec");
    execFirst.method = QStringLiteral("trigger:") + firstName;
    c->actions = {reset, execSecond, execFirst};
    view->setInterface(layout);
    QPushButton *btn = nullptr;
    for (QPushButton *b : view->findChildren<QPushButton *>()) {
        if (b->text() == QStringLiteral("多行触发")) {
            btn = b;
            break;
        }
    }
    QVERIFY2(btn, "没找到运行视图里的多行动作按钮");
    const quint64 firstBefore = first->sessionGeneration();
    const quint64 secondBefore = second->sessionGeneration();
    btn->click();
    QVERIFY2(second->sessionGeneration() > secondBefore,
             "非 exec 行之后的第一个 exec 行必须触发");
    QVERIFY2(first->sessionGeneration() > firstBefore,
             "后续 exec 行必须按动作表顺序继续触发");
    const QString log = m_window->logTextForUiSmoke();
    const int secondLog = log.indexOf(QStringLiteral("运行界面按钮触发: trigger:") + secondName);
    const int firstLog = log.indexOf(QStringLiteral("运行界面按钮触发: trigger:") + firstName);
    QVERIFY2(secondLog >= 0 && firstLog > secondLog, "动作表 exec 行必须按配置顺序执行");
    second->stopExecution();
    QVERIFY(second->wait(15000));
    first->stopExecution();
    QVERIFY(first->wait(15000));
}

QTEST_MAIN(MainWindowPlanUiTest)
#include "mainwindow_plan_ui_test.moc"
